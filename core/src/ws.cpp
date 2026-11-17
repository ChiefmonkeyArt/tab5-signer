#include "t5/ws.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/sha1.h>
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

namespace t5 {

bool Url::parse(const std::string& s, Url& u, std::string& err) {
    std::string rest;
    if (s.rfind("wss://", 0) == 0) {
        u.tls = true;
        u.port = 443;
        rest = s.substr(6);
    } else if (s.rfind("ws://", 0) == 0) {
        u.tls = false;
        u.port = 80;
        rest = s.substr(5);
    } else {
        err = "relay URL must start with wss://";
        return false;
    }
    size_t slash = rest.find('/');
    std::string hostport = rest.substr(0, slash);
    u.path = slash == std::string::npos ? "/" : rest.substr(slash);
    if (hostport.empty()) {
        err = "relay URL has no host";
        return false;
    }
    if (hostport[0] == '[') {
        size_t e = hostport.find(']');
        if (e == std::string::npos) {
            err = "bad IPv6 address";
            return false;
        }
        u.host = hostport.substr(1, e - 1);
        if (e + 1 < hostport.size() && hostport[e + 1] == ':') u.port = std::atoi(hostport.c_str() + e + 2);
    } else {
        size_t c = hostport.rfind(':');
        u.host = hostport.substr(0, c);
        if (c != std::string::npos) u.port = std::atoi(hostport.c_str() + c + 1);
    }
    if (u.port <= 0 || u.port > 65535) {
        err = "bad port";
        return false;
    }
    if (!u.tls && !host_is_local(u.host)) {
        err = "plain ws:// is only allowed on your local network";
        return false;
    }
    return true;
}

bool host_is_local(const std::string& h) {
    if (h == "localhost" || h == "::1") return true;
    if (h.size() > 6 && h.compare(h.size() - 6, 6, ".local") == 0) return true;
    in_addr a;
    if (inet_pton(AF_INET, h.c_str(), &a) == 1) {
        uint32_t ip = ntohl(a.s_addr);
        return (ip >> 24) == 127 || (ip >> 24) == 10 || (ip >> 20) == (172 << 4 | 1) || (ip >> 16) == (192 << 8 | 168);
    }
    // FIPS mesh addresses (fd00::/8) are end-to-end encrypted by FIPS itself.
    in6_addr a6;
    if (inet_pton(AF_INET6, h.c_str(), &a6) == 1) return a6.s6_addr[0] == 0xfd || a6.s6_addr[0] == 0xfc;
    return false;
}

struct WsClient::Impl {
    int fd = -1;
    bool tls = false;
    bool open = false;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context ent;
    bool tls_init = false;
    std::string rbuf;      // raw bytes received but not yet parsed
    std::string fragment;  // partial message across continuation frames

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

    bool send_frame(uint8_t opcode, const uint8_t* data, size_t n) {
        Bytes f;
        f.push_back(0x80 | opcode);
        if (n < 126) {
            f.push_back(0x80 | uint8_t(n));
        } else if (n < 65536) {
            f.push_back(0x80 | 126);
            f.push_back(uint8_t(n >> 8));
            f.push_back(uint8_t(n));
        } else {
            f.push_back(0x80 | 127);
            for (int i = 7; i >= 0; i--) f.push_back(uint8_t(uint64_t(n) >> (8 * i)));
        }
        uint8_t mask[4];
        platform_random(mask, 4);
        f.insert(f.end(), mask, mask + 4);
        size_t start = f.size();
        f.insert(f.end(), data, data + n);
        for (size_t i = 0; i < n; i++) f[start + i] ^= mask[i & 3];
        return raw_write(f.data(), f.size()) == int(f.size());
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
        rbuf.clear();
        fragment.clear();
    }
};

WsClient::WsClient() : p_(new Impl) {}
WsClient::~WsClient() { close(); }
bool WsClient::is_open() const { return p_->open; }
void WsClient::close() { p_->shutdown(); }

bool WsClient::connect(const std::string& url, int timeout_ms, std::string& err) {
    close();
    Url u;
    if (!Url::parse(url, u, err)) return false;
    Impl& p = *p_;

    addrinfo hints{}, *res = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    std::string port = std::to_string(u.port);
    if (getaddrinfo(u.host.c_str(), port.c_str(), &hints, &res) != 0 || !res) {
        err = "could not look up " + u.host;
        return false;
    }
    for (addrinfo* a = res; a; a = a->ai_next) {
        p.fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (p.fd < 0) continue;
        int fl = fcntl(p.fd, F_GETFL, 0);
        fcntl(p.fd, F_SETFL, fl | O_NONBLOCK);
        int r = ::connect(p.fd, a->ai_addr, a->ai_addrlen);
        if (r == 0 || (errno == EINPROGRESS && p.wait_fd(true, timeout_ms))) {
            int e = 0;
            socklen_t el = sizeof e;
            getsockopt(p.fd, SOL_SOCKET, SO_ERROR, &e, &el);
            if (e == 0) break;
        }
        ::close(p.fd);
        p.fd = -1;
    }
    freeaddrinfo(res);
    if (p.fd < 0) {
        err = "could not connect to " + u.host;
        return false;
    }
    int one = 1;
    setsockopt(p.fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);

    p.tls = u.tls;
    if (u.tls) {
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
        if (mbedtls_ssl_setup(&p.ssl, &p.conf) != 0 || mbedtls_ssl_set_hostname(&p.ssl, u.host.c_str()) != 0) {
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
                err = flags ? "relay certificate is not trusted" : "TLS handshake failed";
                close();
                return false;
            }
            p.wait_fd(r == MBEDTLS_ERR_SSL_WANT_WRITE, 200);
        }
    }

    Bytes keyb = random_bytes(16);
    std::string key = base64_encode(keyb);
    std::string hosthdr = u.host;
    if ((u.tls && u.port != 443) || (!u.tls && u.port != 80)) hosthdr += ":" + std::to_string(u.port);
    std::string req = "GET " + u.path + " HTTP/1.1\r\nHost: " + hosthdr +
                      "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " + key +
                      "\r\nSec-WebSocket-Version: 13\r\nUser-Agent: tab5-signer\r\n\r\n";
    if (p.raw_write(reinterpret_cast<const uint8_t*>(req.data()), req.size()) < 0) {
        err = "relay closed the connection";
        close();
        return false;
    }
    std::string resp;
    uint64_t deadline = platform_millis() + uint64_t(timeout_ms);
    while (resp.find("\r\n\r\n") == std::string::npos) {
        uint8_t b[512];
        int r = p.raw_read(b, sizeof b, 500);
        if (r < 0 || platform_millis() > deadline || resp.size() > 16384) {
            err = "relay did not accept the WebSocket";
            close();
            return false;
        }
        resp.append(reinterpret_cast<char*>(b), size_t(r));
    }
    if (resp.compare(0, 12, "HTTP/1.1 101") != 0) {
        err = "relay refused: " + resp.substr(0, resp.find("\r\n"));
        close();
        return false;
    }
    std::string magic = key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    uint8_t sha1[20];
    // SHA-1 only for the handshake check (required by RFC 6455).
    mbedtls_sha1(reinterpret_cast<const uint8_t*>(magic.data()), magic.size(), sha1);
    std::string accept = base64_encode(sha1, 20);
    std::string lower = resp;
    for (auto& c : lower) c = char(tolower(c));
    size_t ap = lower.find("sec-websocket-accept:");
    if (ap == std::string::npos) {
        err = "relay sent a bad handshake";
        close();
        return false;
    }
    size_t vs = resp.find_first_not_of(' ', ap + 21), ve = resp.find("\r\n", vs);
    if (resp.substr(vs, ve - vs) != accept) {
        err = "relay sent a bad handshake";
        close();
        return false;
    }
    p.rbuf = resp.substr(resp.find("\r\n\r\n") + 4);
    p.open = true;
    return true;
}

bool WsClient::send_text(const std::string& m) {
    if (!p_->open) return false;
    if (!p_->send_frame(0x1, reinterpret_cast<const uint8_t*>(m.data()), m.size())) {
        close();
        return false;
    }
    return true;
}

int WsClient::recv_text(std::string& out, int timeout_ms) {
    Impl& p = *p_;
    if (!p.open) return -1;
    uint64_t deadline = platform_millis() + uint64_t(timeout_ms);
    for (;;) {
        // Try to parse one frame from rbuf.
        if (p.rbuf.size() >= 2) {
            const uint8_t* b = reinterpret_cast<const uint8_t*>(p.rbuf.data());
            bool fin = b[0] & 0x80;
            uint8_t op = b[0] & 0x0f;
            bool masked = b[1] & 0x80;
            uint64_t len = b[1] & 0x7f;
            size_t hdr = 2;
            if (len == 126) {
                if (p.rbuf.size() < 4) goto need;
                len = uint64_t(b[2]) << 8 | b[3];
                hdr = 4;
            } else if (len == 127) {
                if (p.rbuf.size() < 10) goto need;
                len = 0;
                for (int i = 0; i < 8; i++) len = len << 8 | b[2 + i];
                hdr = 10;
            }
            if (len > 1024 * 1024) {  // refuse giant frames
                close();
                return -1;
            }
            size_t mk = masked ? 4 : 0;
            if (p.rbuf.size() < hdr + mk + len) goto need;
            std::string payload = p.rbuf.substr(hdr + mk, size_t(len));
            if (masked)
                for (size_t i = 0; i < payload.size(); i++) payload[i] ^= p.rbuf[hdr + (i & 3)];
            p.rbuf.erase(0, hdr + mk + size_t(len));
            if (op == 0x8) {
                p.send_frame(0x8, nullptr, 0);
                close();
                return -1;
            }
            if (op == 0x9) {
                p.send_frame(0xA, reinterpret_cast<const uint8_t*>(payload.data()), payload.size());
                continue;
            }
            if (op == 0xA) continue;
            if (op == 0x1 || op == 0x2 || op == 0x0) {
                p.fragment += payload;
                if (fin) {
                    out.swap(p.fragment);
                    p.fragment.clear();
                    return 1;
                }
                continue;
            }
            continue;
        }
    need:
        int64_t left = int64_t(deadline) - int64_t(platform_millis());
        if (left <= 0) return 0;
        uint8_t buf[4096];
        int r = p.raw_read(buf, sizeof buf, int(left));
        if (r < 0) {
            close();
            return -1;
        }
        if (r == 0) return 0;
        p.rbuf.append(reinterpret_cast<char*>(buf), size_t(r));
    }
}

}  // namespace t5
