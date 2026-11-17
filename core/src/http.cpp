#include "t5/http.h"

#include <errno.h>
#include <fcntl.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ssl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>

#include "t5/platform.h"
#include "t5/ws.h"

namespace t5 {

namespace {

struct Conn {
    int fd = -1;
    bool tls = false, tls_init = false;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context ent;

    ~Conn() {
        if (tls_init) {
            mbedtls_ssl_free(&ssl);
            mbedtls_ssl_config_free(&conf);
            mbedtls_ctr_drbg_free(&drbg);
            mbedtls_entropy_free(&ent);
        }
        if (fd >= 0) ::close(fd);
    }
    static int bio_send(void* ctx, const unsigned char* b, size_t n) {
        ssize_t r = ::send(*static_cast<int*>(ctx), b, n, 0);
        if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_WANT_WRITE : -1;
        return int(r);
    }
    static int bio_recv(void* ctx, unsigned char* b, size_t n) {
        ssize_t r = ::recv(*static_cast<int*>(ctx), b, n, 0);
        if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_WANT_READ : -1;
        if (r == 0) return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
        return int(r);
    }
    bool wait_fd(bool write, int ms) {
        fd_set s;
        FD_ZERO(&s);
        FD_SET(fd, &s);
        timeval tv{ms / 1000, (ms % 1000) * 1000};
        return select(fd + 1, write ? nullptr : &s, write ? &s : nullptr, nullptr, &tv) > 0;
    }
    bool write_all(const std::string& d, uint64_t deadline) {
        size_t off = 0;
        while (off < d.size()) {
            if (platform_millis() > deadline) return false;
            const uint8_t* p = reinterpret_cast<const uint8_t*>(d.data()) + off;
            int r = tls ? mbedtls_ssl_write(&ssl, p, d.size() - off) : int(::send(fd, p, d.size() - off, 0));
            if ((tls && (r == MBEDTLS_ERR_SSL_WANT_WRITE || r == MBEDTLS_ERR_SSL_WANT_READ)) ||
                (!tls && r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))) {
                wait_fd(true, 200);
                continue;
            }
            if (r <= 0) return false;
            off += size_t(r);
        }
        return true;
    }
    // Reads until the peer closes. Returns false on error/timeout.
    bool read_all(std::string& out, uint64_t deadline, size_t limit) {
        uint8_t b[2048];
        for (;;) {
            if (platform_millis() > deadline || out.size() > limit) return false;
            if (!(tls && mbedtls_ssl_get_bytes_avail(&ssl)) && !wait_fd(false, 200)) continue;
            int r = tls ? mbedtls_ssl_read(&ssl, b, sizeof b) : int(::recv(fd, b, sizeof b, 0));
            if (tls && (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE ||
                        r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET))
                continue;
            if (!tls && r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
            if (r == 0 || (tls && r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)) return true;
            if (r < 0) return !out.empty();  // some servers reset after the body
            out.append(reinterpret_cast<char*>(b), size_t(r));
        }
    }
};

bool parse_http_url(const std::string& s, bool& tls, std::string& host, int& port, std::string& path,
                    std::string& err) {
    std::string rest;
    if (s.rfind("https://", 0) == 0) {
        tls = true;
        port = 443;
        rest = s.substr(8);
    } else if (s.rfind("http://", 0) == 0) {
        tls = false;
        port = 80;
        rest = s.substr(7);
    } else {
        err = "mint URL must start with https://";
        return false;
    }
    size_t slash = rest.find('/');
    std::string hp = rest.substr(0, slash);
    path = slash == std::string::npos ? "/" : rest.substr(slash);
    size_t c = hp.rfind(':');
    if (!hp.empty() && hp[0] == '[') {
        size_t e = hp.find(']');
        host = hp.substr(1, e - 1);
        if (e + 1 < hp.size() && hp[e + 1] == ':') port = std::atoi(hp.c_str() + e + 2);
    } else {
        host = hp.substr(0, c);
        if (c != std::string::npos) port = std::atoi(hp.c_str() + c + 1);
    }
    if (host.empty() || port <= 0 || port > 65535) {
        err = "bad mint URL";
        return false;
    }
    if (!tls && !host_is_local(host)) {
        err = "plain http:// is only allowed on your local network";
        return false;
    }
    return true;
}

bool dechunk(const std::string& in, std::string& out) {
    out.clear();
    size_t p = 0;
    for (;;) {
        size_t e = in.find("\r\n", p);
        if (e == std::string::npos) return false;
        unsigned long n = std::strtoul(in.substr(p, e - p).c_str(), nullptr, 16);
        p = e + 2;
        if (n == 0) return true;
        if (p + n > in.size()) return false;
        out.append(in, p, n);
        p += n + 2;
    }
}

}  // namespace

bool http_request(const std::string& url, const std::string& body, HttpResponse& out, std::string& err,
                  int timeout_ms) {
    bool tls;
    std::string host, path;
    int port;
    if (!parse_http_url(url, tls, host, port, path, err)) return false;
    uint64_t deadline = platform_millis() + uint64_t(timeout_ms);

    Conn c;
    addrinfo hints{}, *res = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    std::string ps = std::to_string(port);
    if (getaddrinfo(host.c_str(), ps.c_str(), &hints, &res) != 0 || !res) {
        err = "could not look up " + host;
        return false;
    }
    for (addrinfo* a = res; a; a = a->ai_next) {
        c.fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (c.fd < 0) continue;
        fcntl(c.fd, F_SETFL, fcntl(c.fd, F_GETFL, 0) | O_NONBLOCK);
        int r = ::connect(c.fd, a->ai_addr, a->ai_addrlen);
        if (r == 0 || (errno == EINPROGRESS && c.wait_fd(true, timeout_ms))) {
            int e = 0;
            socklen_t el = sizeof e;
            getsockopt(c.fd, SOL_SOCKET, SO_ERROR, &e, &el);
            if (e == 0) break;
        }
        ::close(c.fd);
        c.fd = -1;
    }
    freeaddrinfo(res);
    if (c.fd < 0) {
        err = "could not connect to " + host;
        return false;
    }
    c.tls = tls;
    if (tls) {
        mbedtls_ssl_init(&c.ssl);
        mbedtls_ssl_config_init(&c.conf);
        mbedtls_ctr_drbg_init(&c.drbg);
        mbedtls_entropy_init(&c.ent);
        c.tls_init = true;
        if (mbedtls_ctr_drbg_seed(&c.drbg, mbedtls_entropy_func, &c.ent, nullptr, 0) != 0 ||
            mbedtls_ssl_config_defaults(&c.conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
            err = "TLS setup failed";
            return false;
        }
        mbedtls_ssl_conf_rng(&c.conf, mbedtls_ctr_drbg_random, &c.drbg);
        mbedtls_ssl_conf_authmode(&c.conf, MBEDTLS_SSL_VERIFY_REQUIRED);
        if (!platform_tls_configure(&c.conf)) {
            err = "no trusted certificates available";
            return false;
        }
        if (mbedtls_ssl_setup(&c.ssl, &c.conf) != 0 || mbedtls_ssl_set_hostname(&c.ssl, host.c_str()) != 0) {
            err = "TLS setup failed";
            return false;
        }
        mbedtls_ssl_set_bio(&c.ssl, &c.fd, Conn::bio_send, Conn::bio_recv, nullptr);
        int r;
        while ((r = mbedtls_ssl_handshake(&c.ssl)) != 0) {
            if ((r != MBEDTLS_ERR_SSL_WANT_READ && r != MBEDTLS_ERR_SSL_WANT_WRITE) || platform_millis() > deadline) {
                err = mbedtls_ssl_get_verify_result(&c.ssl) ? "mint certificate is not trusted" : "TLS handshake failed";
                return false;
            }
            c.wait_fd(r == MBEDTLS_ERR_SSL_WANT_WRITE, 200);
        }
    }

    std::string hosthdr = host;
    if ((tls && port != 443) || (!tls && port != 80)) hosthdr += ":" + ps;
    std::string req = std::string(body.empty() ? "GET " : "POST ") + path + " HTTP/1.1\r\nHost: " + hosthdr +
                      "\r\nUser-Agent: tab5-signer\r\nAccept: application/json\r\nConnection: close\r\n";
    if (!body.empty())
        req += "Content-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
    req += "\r\n" + body;
    if (!c.write_all(req, deadline)) {
        err = "mint closed the connection";
        return false;
    }
    std::string raw;
    if (!c.read_all(raw, deadline, 1 << 20)) {
        err = "mint did not answer in time";
        return false;
    }
    size_t he = raw.find("\r\n\r\n");
    if (raw.rfind("HTTP/1.", 0) != 0 || he == std::string::npos) {
        err = "mint sent a bad reply";
        return false;
    }
    out.status = std::atoi(raw.c_str() + 9);
    std::string head = raw.substr(0, he);
    for (auto& ch : head) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    std::string b = raw.substr(he + 4);
    if (head.find("transfer-encoding: chunked") != std::string::npos) {
        if (!dechunk(b, out.body)) {
            err = "mint sent a bad reply";
            return false;
        }
    } else {
        out.body = std::move(b);
    }
    return true;
}

}  // namespace t5
