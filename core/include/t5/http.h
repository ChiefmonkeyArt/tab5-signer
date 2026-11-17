// Small blocking HTTPS client for Cashu mints (JSON GET/POST).
// Certificates are always verified. Plain http:// is only allowed on the local network.
#pragma once
#include <string>

namespace t5 {

struct HttpResponse {
    int status = 0;
    std::string body;
};

// `url` is https://host[:port]/path. `body` empty means GET, otherwise POST with JSON.
bool http_request(const std::string& url, const std::string& body, HttpResponse& out, std::string& err,
                  int timeout_ms = 15000);

}  // namespace t5
