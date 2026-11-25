#include "t5/net.h"

#include <mutex>

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ssl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstring>

#include "t5/bytes.h"
#include "t5/crypto.h"
#include "t5/platform.h"
#include "t5/ws.h"
#include <cstdlib>

namespace t5 {

struct NetConn::Impl {
    int fd = -1;
    bool tls = false;
    bool open = false;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context ent;
    bool tls_init = false;

    static int bio_send(void* ctx, const unsigned char* b, size_t n) {
        int fd = *static_cast<int*>(ctx);
        ssize_t r = ::send(fd, b, n, 0);
        if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_WANT_WRITE : -1;
        return int(r);
    }
    static int bio_recv(void* ctx, unsigned char* b, size_t n) {
        int fd = *static_cast<int*>(ctx);
        ssize_t r = ::recv(fd, b, n, 0);
        if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_WANT_READ : -1;
        if (r == 0) return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
        return int(r);
    }

    bool wait_fd(bool write, int timeout_ms) {
        fd_set s;
        FD_ZERO(&s);
        FD_SET(fd, &s);
        timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
        return select(fd + 1, write ? nullptr : &s, write ? &s : nullptr, nullptr, &tv) > 0;
    }

    // Returns bytes written/read, 0 on timeout (read only), -1 on error.
    int raw_write(const uint8_t* b, size_t n) {
        size_t off = 0;
        while (off < n) {
            int r;
            if (tls) {
                r = mbedtls_ssl_write(&ssl, b + off, n - off);
                if (r == MBEDTLS_ERR_SSL_WANT_WRITE || r == MBEDTLS_ERR_SSL_WANT_READ) {
                    wait_fd(r == MBEDTLS_ERR_SSL_WANT_WRITE, 1000);
                    continue;
                }
            } else {
                r = int(::send(fd, b + off, n - off, 0));
                if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                    wait_fd(true, 1000);
                    continue;
                }
            }
            if (r <= 0) return -1;
            off += size_t(r);
        }
        return int(n);
    }

    int raw_read(uint8_t* b, size_t n, int timeout_ms) {
        if (tls && mbedtls_ssl_get_bytes_avail(&ssl) == 0 && !wait_fd(false, timeout_ms)) return 0;
        if (!tls && !wait_fd(false, timeout_ms)) return 0;
        for (int tries = 0; tries < 50; tries++) {
            int r = tls ? mbedtls_ssl_read(&ssl, b, n) : int(::recv(fd, b, n, 0));
            if (tls && (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE)) {
                if (!wait_fd(r == MBEDTLS_ERR_SSL_WANT_WRITE, timeout_ms)) return 0;
                continue;
            }
            if (!tls && r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
            if (tls && r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;
            return r > 0 ? r : -1;
        }
        return 0;
    }

    void shutdown() {
        if (tls_init) {
            if (open) mbedtls_ssl_close_notify(&ssl);
            mbedtls_ssl_free(&ssl);
            mbedtls_ssl_config_free(&conf);
            mbedtls_ctr_drbg_free(&drbg);
            mbedtls_entropy_free(&ent);
            tls_init = false;
        }
        if (fd >= 0) ::close(fd);
        fd = -1;
        open = false;
    }
};

NetConn::NetConn() : p_(new Impl) {}
NetConn::~NetConn() { close(); }
void NetConn::close() { p_->shutdown(); }
bool NetConn::is_open() const { return p_->open; }
bool NetConn::write_all(const uint8_t* b, size_t n) { return p_->open && p_->raw_write(b, n) == int(n); }
int NetConn::read(uint8_t* b, size_t n, int timeout_ms) { return p_->open ? p_->raw_read(b, n, timeout_ms) : -1; }

static std::mutex gate_mu;
static std::function<bool(std::string&)> gate_fn;

void net_set_gate(std::function<bool(std::string& why)> gate) {
    std::lock_guard<std::mutex> l(gate_mu);
    gate_fn = std::move(gate);
}

bool NetConn::connect(const std::string& host, int port, bool tls, int timeout_ms, std::string& err) {
    close();
    if (!tls && !host_is_local(host)) {
        err = "unencrypted connections are only allowed on your local network";
        return false;
    }
    if (!host_is_local(host)) {
        std::function<bool(std::string&)> g;
        {
            std::lock_guard<std::mutex> l(gate_mu);
            g = gate_fn;
        }
        if (g && !g(err)) return false;
    }
    Impl& p = *p_;
    addrinfo hints{}, *res = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    std::string portstr = std::to_string(port);
    if (getaddrinfo(host.c_str(), portstr.c_str(), &hints, &res) != 0 || !res) {
        err = "could not look up " + host;
        return false;
    }
    std::string why = "no address";
    for (addrinfo* a = res; a; a = a->ai_next) {
        char ip[64] = "?";
        if (a->ai_family == AF_INET)
            inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(a->ai_addr)->sin_addr, ip, sizeof ip);
        else if (a->ai_family == AF_INET6)
            inet_ntop(AF_INET6, &reinterpret_cast<sockaddr_in6*>(a->ai_addr)->sin6_addr, ip, sizeof ip);
        std::string fam = std::string(a->ai_family == AF_INET6 ? "IPv6 " : "IPv4 ") + ip;
        p.fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (p.fd < 0) {
            why = fam + " socket: " + strerror(errno);
            continue;
        }
        int fl = fcntl(p.fd, F_GETFL, 0);
        fcntl(p.fd, F_SETFL, fl | O_NONBLOCK);
        int r = ::connect(p.fd, a->ai_addr, a->ai_addrlen);
        if (r == 0 || (errno == EINPROGRESS && p.wait_fd(true, timeout_ms))) {
            int e = 0;
            socklen_t el = sizeof e;
            getsockopt(p.fd, SOL_SOCKET, SO_ERROR, &e, &el);
            if (e == 0) break;
            why = fam + ": " + strerror(e);
        } else {
            why = fam + ": " + (r < 0 && errno != EINPROGRESS ? strerror(errno) : "timed out");
        }
        ::close(p.fd);
        p.fd = -1;
    }
    freeaddrinfo(res);
    if (p.fd < 0) {
        err = "could not connect to " + host + " (" + why + ")";
        return false;
    }
    int one = 1;
    setsockopt(p.fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);

    p.tls = tls;
    if (tls) {
        mbedtls_ssl_init(&p.ssl);
        mbedtls_ssl_config_init(&p.conf);
        mbedtls_ctr_drbg_init(&p.drbg);
        mbedtls_entropy_init(&p.ent);
        p.tls_init = true;
        if (mbedtls_ctr_drbg_seed(&p.drbg, mbedtls_entropy_func, &p.ent, nullptr, 0) != 0 ||
            mbedtls_ssl_config_defaults(&p.conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
            err = "TLS setup failed";
            close();
            return false;
        }
        mbedtls_ssl_conf_rng(&p.conf, mbedtls_ctr_drbg_random, &p.drbg);
        mbedtls_ssl_conf_authmode(&p.conf, MBEDTLS_SSL_VERIFY_REQUIRED);
        if (!platform_tls_configure(&p.conf)) {
            err = "no trusted certificates available; refusing to connect";
            close();
            return false;
        }
        if (mbedtls_ssl_setup(&p.ssl, &p.conf) != 0 || mbedtls_ssl_set_hostname(&p.ssl, host.c_str()) != 0) {
            err = "TLS setup failed";
            close();
            return false;
        }
        mbedtls_ssl_set_bio(&p.ssl, &p.fd, Impl::bio_send, Impl::bio_recv, nullptr);
        uint64_t deadline = platform_millis() + uint64_t(timeout_ms);
        int r;
        while ((r = mbedtls_ssl_handshake(&p.ssl)) != 0) {
            if ((r != MBEDTLS_ERR_SSL_WANT_READ && r != MBEDTLS_ERR_SSL_WANT_WRITE) || platform_millis() > deadline) {
                uint32_t flags = mbedtls_ssl_get_verify_result(&p.ssl);
                err = flags ? "server certificate is not trusted" : "TLS handshake failed";
                close();
                return false;
            }
            p.wait_fd(r == MBEDTLS_ERR_SSL_WANT_WRITE, 200);
        }
    }

    p.open = true;
    return true;
}

bool parse_http_url(const std::string& url, bool& tls, std::string& host, int& port, std::string& path,
                    std::string& err) {
    std::string rest;
    if (url.rfind("https://", 0) == 0) {
        tls = true;
        port = 443;
        rest = url.substr(8);
    } else if (url.rfind("http://", 0) == 0) {
        tls = false;
        port = 80;
        rest = url.substr(7);
    } else {
        err = "address must start with https://";
        return false;
    }
    size_t slash = rest.find('/');
    std::string hp = rest.substr(0, slash);
    path = slash == std::string::npos ? "/" : rest.substr(slash);
    if (hp.empty()) {
        err = "address has no host";
        return false;
    }
    if (hp[0] == '[') {
        size_t e = hp.find(']');
        if (e == std::string::npos) {
            err = "bad IPv6 address";
            return false;
        }
        host = hp.substr(1, e - 1);
        if (e + 1 < hp.size() && hp[e + 1] == ':') port = std::atoi(hp.c_str() + e + 2);
    } else {
        size_t c = hp.rfind(':');
        host = hp.substr(0, c);
        if (c != std::string::npos) port = std::atoi(hp.c_str() + c + 1);
    }
    if (port <= 0 || port > 65535 || host.empty()) {
        err = "bad address";
        return false;
    }
    if (!tls && !host_is_local(host)) {
        err = "plain http:// is only allowed on your local network";
        return false;
    }
    return true;
}

static std::string lower(std::string s) {
    for (auto& c : s) c = char(tolower(c));
    return s;
}

bool http_request(const std::string& method, const std::string& url, const std::string& body,
                  const std::string& content_type, int timeout_ms, HttpResponse& out, std::string& err) {
    HttpHeaders h;
    if (!body.empty() || method == "POST")
        h.push_back({"Content-Type", content_type.empty() ? std::string("application/json") : content_type});
    return http_request_ex(method, url, body, h, timeout_ms, 1u << 20, out, err);
}

bool http_request_ex(const std::string& method, const std::string& url, const std::string& body,
                     const HttpHeaders& headers, int timeout_ms, size_t max_reply, HttpResponse& out,
                     std::string& err) {
    bool tls;
    std::string host, path;
    int port;
    if (!parse_http_url(url, tls, host, port, path, err)) return false;
    NetConn c;
    if (!c.connect(host, port, tls, timeout_ms, err)) return false;
    std::string hosthdr = host.find(':') != std::string::npos ? "[" + host + "]" : host;
    if ((tls && port != 443) || (!tls && port != 80)) hosthdr += ":" + std::to_string(port);
    std::string req = method + " " + path + " HTTP/1.1\r\nHost: " + hosthdr +
                      "\r\nUser-Agent: torii-companion\r\nConnection: close\r\n";
    bool accept = false;
    for (auto& kv : headers) {
        // No header injection: names and values are single lines.
        if (kv.first.find_first_of("\r\n:") != std::string::npos ||
            kv.second.find_first_of("\r\n") != std::string::npos) {
            err = "bad header";
            return false;
        }
        if (lower(kv.first) == "accept") accept = true;
        req += kv.first + ": " + kv.second + "\r\n";
    }
    if (!accept) req += "Accept: application/json\r\n";
    if (!body.empty() || method == "POST") req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    req += "\r\n" + body;
    if (!c.write_all(reinterpret_cast<const uint8_t*>(req.data()), req.size())) {
        err = "server closed the connection";
        return false;
    }
    std::string raw;
    uint64_t deadline = platform_millis() + uint64_t(timeout_ms);
    size_t hdr_end = std::string::npos;
    long content_len = -1;
    bool chunked = false;
    for (;;) {
        if (hdr_end == std::string::npos) {
            hdr_end = raw.find("\r\n\r\n");
            if (hdr_end != std::string::npos) {
                std::string h = lower(raw.substr(0, hdr_end));
                if (h.compare(0, 5, "http/") != 0) {
                    err = "bad reply from server";
                    return false;
                }
                out.status = std::atoi(h.c_str() + h.find(' ') + 1);
                size_t cl = h.find("\r\ncontent-length:");
                if (cl != std::string::npos) content_len = std::atol(h.c_str() + cl + 17);
                chunked = h.find("\r\ntransfer-encoding: chunked") != std::string::npos;
            }
        }
        if (hdr_end != std::string::npos && content_len >= 0 && !chunked &&
            raw.size() >= hdr_end + 4 + size_t(content_len))
            break;
        if (raw.size() > max_reply + 16384) {
            err = "reply too large";
            return false;
        }
        int64_t left = int64_t(deadline) - int64_t(platform_millis());
        if (left <= 0) {
            err = "server timed out";
            return false;
        }
        uint8_t buf[4096];
        int r = c.read(buf, sizeof buf, int(left));
        if (r < 0) break;  // closed (Connection: close)
        raw.append(reinterpret_cast<char*>(buf), size_t(r));
    }
    if (hdr_end == std::string::npos) {
        err = "no reply from server";
        return false;
    }
    std::string b = raw.substr(hdr_end + 4);
    if (chunked) {
        std::string d;
        size_t pos = 0;
        for (;;) {
            size_t e = b.find("\r\n", pos);
            if (e == std::string::npos) break;
            unsigned long n = std::strtoul(b.substr(pos, e - pos).c_str(), nullptr, 16);
            if (n == 0 || e + 2 + n > b.size()) break;
            d.append(b, e + 2, n);
            pos = e + 2 + n + 2;
        }
        b.swap(d);
    } else if (content_len >= 0 && b.size() > size_t(content_len)) {
        b.resize(size_t(content_len));
    }
    out.body.swap(b);
    return true;
}

}  // namespace t5
