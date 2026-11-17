// Minimal blocking WebSocket client (RFC 6455) over POSIX sockets + mbedTLS.
// The same code runs on Linux and on ESP-IDF (lwIP sockets).
//
// TLS certificates are always verified (fixes the LNbits signer's setInsecure).
// Plain ws:// is only allowed to loopback and private LAN addresses.
#pragma once
#include <memory>
#include <string>

namespace t5 {

struct Url {
    bool tls = true;
    std::string host;
    int port = 443;
    std::string path = "/";
    static bool parse(const std::string& s, Url& out, std::string& err);
};

bool host_is_local(const std::string& host);

class WsClient {
   public:
    WsClient();
    ~WsClient();
    bool connect(const std::string& url, int timeout_ms, std::string& err);
    bool send_text(const std::string& msg);
    // 1 = got a message, 0 = timeout, -1 = closed/error.
    int recv_text(std::string& out, int timeout_ms);
    void close();
    bool is_open() const;

   private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace t5
