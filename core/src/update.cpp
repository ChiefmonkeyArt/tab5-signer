#include "t5/update.h"

#include <mbedtls/sha256.h>

#include <cctype>
#include <cstdlib>
#include <cstring>

#include "t5/bytes.h"
#include "t5/net.h"
#include "t5/platform.h"
#include "t5/query.h"

namespace t5 {

const char* const kReleaseTopic = "torii-companion-firmware";

bool parse_version(const std::string& s, int out[3]) {
    size_t pos = 0;
    for (int i = 0; i < 3; i++) {
        if (pos >= s.size() || !isdigit(static_cast<unsigned char>(s[pos]))) return false;
        long v = 0;
        size_t start = pos;
        while (pos < s.size() && isdigit(static_cast<unsigned char>(s[pos]))) {
            v = v * 10 + (s[pos] - '0');
            if (v > 99999 || pos - start > 5) return false;
            pos++;
        }
        out[i] = int(v);
        if (i < 2) {
            if (pos >= s.size() || s[pos] != '.') return false;
            pos++;
        }
    }
    return pos == s.size();
}

int compare_versions(const std::string& a, const std::string& b) {
    int x[3], y[3];
    bool ga = parse_version(a, x), gb = parse_version(b, y);
    if (!ga || !gb) return ga == gb ? 0 : (ga ? 1 : -1);
    for (int i = 0; i < 3; i++)
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}

static bool is_hex64(const std::string& s) {
    if (s.size() != 64) return false;
    for (char c : s)
        if (!isxdigit(static_cast<unsigned char>(c)) || isupper(static_cast<unsigned char>(c))) return false;
    return true;
}

static bool has_tag(const Event& ev, const char* name, const std::string& value) {
    for (auto& t : ev.tags)
        if (t.size() >= 2 && t[0] == name && t[1] == value) return true;
    return false;
}

bool release_from_event(const Event& ev, const UpdateConfig& cfg, Release& out, std::string& err) {
    if (ev.kind != kReleaseKind) {
        err = "not a release";
        return false;
    }
    bool trusted = false;
    for (auto& p : cfg.publishers)
        if (p == ev.pubkey) trusted = true;
    if (!trusted) {
        err = "not signed by the trusted publisher";
        return false;
    }
    if (!ev.verify()) {
        err = "bad signature";
        return false;
    }
    if (!has_tag(ev, "t", kReleaseTopic) || !has_tag(ev, "target", cfg.target)) {
        err = "release is for a different device";
        return false;
    }
    Release r;
    r.version = ev.tag_value("version");
    r.url = ev.tag_value("url");
    r.sha256 = ev.tag_value("x");
    r.summary = ev.tag_value("summary");
    r.notes = ev.content;
    r.created_at = ev.created_at;
    r.id = ev.id;
    r.pubkey = ev.pubkey;
    int v[3];
    if (!parse_version(r.version, v)) {
        err = "bad version";
        return false;
    }
    if (!is_hex64(r.sha256)) {
        err = "bad file hash";
        return false;
    }
    std::string sz = ev.tag_value("size");
    char* end = nullptr;
    unsigned long long n = std::strtoull(sz.c_str(), &end, 10);
    if (sz.empty() || !end || *end || n == 0 || n > cfg.max_size) {
        err = "bad file size";
        return false;
    }
    r.size = size_t(n);
    bool tls;
    std::string host, path;
    int port;
    if (!parse_http_url(r.url, tls, host, port, path, err)) return false;
    out = r;
    return true;
}

bool pick_update(const std::vector<Event>& evs, const UpdateConfig& cfg, const std::string& current, Release& out,
                 std::string& err) {
    err.clear();
    bool found = false;
    for (auto& ev : evs) {
        Release r;
        std::string e;
        if (!release_from_event(ev, cfg, r, e)) continue;
        if (compare_versions(r.version, current) <= 0) continue;
        if (!found || compare_versions(r.version, out.version) > 0 ||
            (compare_versions(r.version, out.version) == 0 && r.created_at > out.created_at)) {
            out = r;
            found = true;
        }
    }
    return found;
}

bool find_update(const UpdateConfig& cfg, const std::string& current, Release& out, std::string& err) {
    err.clear();
    if (cfg.publishers.empty()) {
        err = "no update publisher is set in this build";
        return false;
    }
    std::string f = "{\"kinds\":[" + std::to_string(kReleaseKind) + "],\"authors\":[";
    for (size_t i = 0; i < cfg.publishers.size(); i++) f += (i ? ",\"" : "\"") + cfg.publishers[i] + "\"";
    f += "],\"#t\":[\"" + std::string(kReleaseTopic) + "\"],\"limit\":20}";
    auto evs = fetch_events(cfg.relays, f, 8000);
    if (evs.empty()) {
        // Either no release yet or no relay answered; both mean "nothing to do".
        return false;
    }
    return pick_update(evs, cfg, current, out, err);
}

// ---------------------------------------------------------------- download

namespace {

struct Sha {
    mbedtls_sha256_context c;
    Sha() {
        mbedtls_sha256_init(&c);
        mbedtls_sha256_starts(&c, 0);
    }
    ~Sha() { mbedtls_sha256_free(&c); }
    void add(const uint8_t* p, size_t n) { mbedtls_sha256_update(&c, p, n); }
    std::string hex() {
        uint8_t o[32];
        mbedtls_sha256_finish(&c, o);
        return to_hex(o, 32);
    }
};

std::string lower(std::string s) {
    for (auto& c : s) c = char(tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string header_value(const std::string& head_lower, const std::string& head_raw, const char* name) {
    std::string key = std::string("\r\n") + name + ":";
    size_t p = head_lower.find(key);
    if (p == std::string::npos) return "";
    p += key.size();
    size_t e = head_raw.find("\r\n", p);
    std::string v = head_raw.substr(p, e == std::string::npos ? std::string::npos : e - p);
    size_t a = v.find_first_not_of(" \t");
    size_t b = v.find_last_not_of(" \t");
    return a == std::string::npos ? "" : v.substr(a, b - a + 1);
}

}  // namespace

bool install_update(const Release& r, UpdateSink& sink, const std::function<void(size_t, size_t)>& progress,
                    std::string& err, const std::atomic<bool>* cancel) {
    std::string url = r.url;
    for (int hop = 0; hop < 4; hop++) {
        bool tls;
        std::string host, path;
        int port;
        if (!parse_http_url(url, tls, host, port, path, err)) return false;
        NetConn c;
        if (!c.connect(host, port, tls, 15000, err)) return false;
        std::string hosthdr = host.find(':') != std::string::npos ? "[" + host + "]" : host;
        if ((tls && port != 443) || (!tls && port != 80)) hosthdr += ":" + std::to_string(port);
        std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + hosthdr +
                          "\r\nUser-Agent: torii-companion\r\nAccept: */*\r\nAccept-Encoding: identity\r\n"
                          "Connection: close\r\n\r\n";
        if (!c.write_all(reinterpret_cast<const uint8_t*>(req.data()), req.size())) {
            err = "server closed the connection";
            return false;
        }
        // Headers
        std::string head;
        std::string rest;
        uint8_t buf[4096];
        for (;;) {
            int n = c.read(buf, sizeof buf, 15000);
            if (n <= 0) {
                err = n == 0 ? "server timed out" : "no reply from server";
                return false;
            }
            head.append(reinterpret_cast<char*>(buf), size_t(n));
            size_t e = head.find("\r\n\r\n");
            if (e != std::string::npos) {
                rest = head.substr(e + 4);
                head.resize(e + 2);  // keep the last CRLF so header lookups work
                break;
            }
            if (head.size() > 16384) {
                err = "bad reply from server";
                return false;
            }
        }
        std::string hl = lower(head);
        if (hl.compare(0, 5, "http/") != 0) {
            err = "bad reply from server";
            return false;
        }
        int status = std::atoi(hl.c_str() + hl.find(' ') + 1);
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            std::string loc = header_value(hl, head, "location");
            if (loc.empty()) {
                err = "redirect without an address";
                return false;
            }
            if (loc[0] == '/') loc = std::string(tls ? "https://" : "http://") + hosthdr + loc;
            // Never downgrade from https to plain http.
            if (tls && loc.compare(0, 8, "https://") != 0) {
                err = "redirect to an unencrypted address refused";
                return false;
            }
            url = loc;
            continue;
        }
        if (status != 200) {
            err = "download failed (HTTP " + std::to_string(status) + ")";
            return false;
        }
        if (hl.find("\r\ntransfer-encoding:") != std::string::npos) {
            err = "server must send the file with a Content-Length";
            return false;
        }
        std::string cl = header_value(hl, head, "content-length");
        if (cl.empty() || std::strtoull(cl.c_str(), nullptr, 10) != r.size) {
            err = "file size doesn't match the release";
            return false;
        }
        // Body
        if (!sink.begin(r.size, err)) return false;
        Sha sha;
        size_t done = 0;
        auto feed = [&](const uint8_t* p, size_t n) -> bool {
            if (done + n > r.size) {
                err = "file is larger than the release says";
                return false;
            }
            sha.add(p, n);
            if (!sink.write(p, n, err)) return false;
            done += n;
            if (progress) progress(done, r.size);
            return true;
        };
        if (!rest.empty() && !feed(reinterpret_cast<const uint8_t*>(rest.data()), rest.size())) {
            sink.abort();
            return false;
        }
        while (done < r.size) {
            if (cancel && cancel->load()) {
                sink.abort();
                err = "cancelled";
                return false;
            }
            int n = c.read(buf, sizeof buf, 20000);
            if (n <= 0) {
                sink.abort();
                err = n == 0 ? "download stalled" : "download cut off";
                return false;
            }
            if (!feed(buf, size_t(n))) {
                sink.abort();
                return false;
            }
        }
        std::string got = sha.hex();
        if (!ct_equal(reinterpret_cast<const uint8_t*>(got.data()),
                      reinterpret_cast<const uint8_t*>(r.sha256.data()), 64)) {
            sink.abort();
            err = "file doesn't match the signed release; nothing was changed";
            return false;
        }
        if (!sink.finish(err)) return false;
        T5LOG("update", "installed %s (%zu bytes)", r.version.c_str(), r.size);
        return true;
    }
    err = "too many redirects";
    return false;
}

}  // namespace t5
