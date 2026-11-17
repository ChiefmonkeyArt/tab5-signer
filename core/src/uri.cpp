#include "t5/uri.h"

#include <cstdio>

#include "t5/nip19.h"
#include "t5/ws.h"

namespace t5 {

std::string url_decode(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size()) {
            Bytes b;
            if (from_hex(s.substr(i + 1, 2), b)) {
                o += char(b[0]);
                i += 2;
                continue;
            }
        }
        o += s[i] == '+' ? ' ' : s[i];
    }
    return o;
}

std::string url_encode(const std::string& s) {
    std::string o;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            o += char(c);
        } else {
            char b[4];
            std::snprintf(b, sizeof b, "%%%02X", c);
            o += b;
        }
    }
    return o;
}

std::vector<std::string> ParsedUri::all(const std::string& k) const {
    std::vector<std::string> v;
    auto r = query.equal_range(k);
    for (auto it = r.first; it != r.second; ++it) v.push_back(it->second);
    return v;
}

std::string ParsedUri::first(const std::string& k) const {
    auto it = query.find(k);
    return it == query.end() ? "" : it->second;
}

bool parse_uri(const std::string& in, ParsedUri& u) {
    std::string s = in;
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    size_t c = s.find(':');
    if (c == std::string::npos || c == 0) return false;
    u.scheme = s.substr(0, c);
    for (auto& ch : u.scheme) ch = char(tolower(ch));
    std::string rest = s.substr(c + 1);
    if (rest.rfind("//", 0) == 0) rest = rest.substr(2);
    size_t q = rest.find('?');
    u.authority = rest.substr(0, q);
    while (!u.authority.empty() && u.authority.back() == '/') u.authority.pop_back();
    u.query.clear();
    if (q == std::string::npos) return true;
    std::string qs = rest.substr(q + 1);
    size_t p = 0;
    while (p <= qs.size()) {
        size_t a = qs.find('&', p);
        std::string kv = qs.substr(p, a == std::string::npos ? std::string::npos : a - p);
        if (!kv.empty()) {
            size_t e = kv.find('=');
            u.query.emplace(url_decode(kv.substr(0, e)), e == std::string::npos ? "" : url_decode(kv.substr(e + 1)));
        }
        if (a == std::string::npos) break;
        p = a + 1;
    }
    return true;
}

static std::vector<std::string> split(const std::string& s, char d) {
    std::vector<std::string> v;
    size_t p = 0;
    while (p <= s.size()) {
        size_t a = s.find(d, p);
        std::string x = s.substr(p, a == std::string::npos ? std::string::npos : a - p);
        if (!x.empty()) v.push_back(x);
        if (a == std::string::npos) break;
        p = a + 1;
    }
    return v;
}

bool parse_nostrconnect(const std::string& s, NostrConnectUri& out, std::string& err) {
    ParsedUri u;
    if (!parse_uri(s, u) || u.scheme != "nostrconnect") {
        err = "Not a nostrconnect:// code";
        return false;
    }
    if (!parse_pubkey(u.authority, out.client_pubkey)) {
        err = "The code has a bad app key";
        return false;
    }
    for (auto& r : u.all("relay")) {
        Url parsed;
        std::string e;
        if (Url::parse(r, parsed, e)) out.relays.push_back(r);
    }
    if (out.relays.empty()) {
        err = "The code has no usable relay";
        return false;
    }
    out.secret = u.first("secret");
    if (out.secret.empty()) {
        err = "The code has no secret";
        return false;
    }
    out.perms = split(u.first("perms"), ',');
    out.name = u.first("name");
    out.url = u.first("url");
    out.image = u.first("image");
    // Older apps put name/url in a JSON "metadata" param.
    if (out.name.empty()) {
        std::string m = u.first("metadata");
        size_t p = m.find("\"name\"");
        if (p != std::string::npos) {
            size_t a = m.find('"', m.find(':', p) + 1), b = m.find('"', a + 1);
            if (a != std::string::npos && b != std::string::npos) out.name = m.substr(a + 1, b - a - 1);
        }
    }
    if (out.name.size() > 64) out.name.resize(64);
    return true;
}

std::string make_bunker_uri(const Key32& pub, const std::vector<std::string>& relays, const std::string& secret) {
    std::string s = "bunker://" + to_hex(pub) + "?";
    for (auto& r : relays) s += "relay=" + url_encode(r) + "&";
    s += "secret=" + url_encode(secret);
    return s;
}

}  // namespace t5
