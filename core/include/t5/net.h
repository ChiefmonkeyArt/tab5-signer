// TCP + verified TLS connections and a tiny HTTPS client.
// Shared by the WebSocket client (relays) and HTTP calls (Cashu mints, prices).
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace t5 {

class NetConn {
   public:
    NetConn();
    ~NetConn();
    // TLS certificates are always verified. Plain TCP only for local hosts.
    bool connect(const std::string& host, int port, bool tls, int timeout_ms, std::string& err);
    // Writes everything; false on error.
    bool write_all(const uint8_t* b, size_t n);
    // Bytes read, 0 on timeout, -1 on error or close.
    int read(uint8_t* b, size_t n, int timeout_ms);
    void close();
    bool is_open() const;

   private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

struct HttpResponse {
    int status = 0;
    std::string body;
};

// https:// (or http:// on the local network). `body` empty means GET unless
// method is given. Follows no redirects. Body capped at 1 MB.
bool http_request(const std::string& method, const std::string& url, const std::string& body,
                  const std::string& content_type, int timeout_ms, HttpResponse& out, std::string& err);
// Same, with extra request headers (e.g. Authorization) and a custom reply cap.
using HttpHeaders = std::vector<std::pair<std::string, std::string>>;
bool http_request_ex(const std::string& method, const std::string& url, const std::string& body,
                     const HttpHeaders& headers, int timeout_ms, size_t max_reply, HttpResponse& out,
                     std::string& err);
inline bool http_get(const std::string& url, int timeout_ms, HttpResponse& out, std::string& err) {
    return http_request("GET", url, "", "", timeout_ms, out, err);
}
inline bool http_post_json(const std::string& url, const std::string& json, int timeout_ms, HttpResponse& out,
                           std::string& err) {
    return http_request("POST", url, json, "application/json", timeout_ms, out, err);
}

// Optional check before every connection to a public host (local-network
// hosts are not checked). The firmware's WireGuard "block if the tunnel
// drops" uses it so relays, mints and the AI gateway wait for the tunnel,
// DNS lookups included. Returning false fails the connection with `why`.
void net_set_gate(std::function<bool(std::string& why)> gate);

// Splits http(s)://host[:port]/path. Refuses plain http to public hosts.
bool parse_http_url(const std::string& url, bool& tls, std::string& host, int& port, std::string& path,
                    std::string& err);

}  // namespace t5
