#include "t5/bytes.h"

#include <cstring>

namespace t5 {

std::string to_hex(const uint8_t* p, size_t n) {
    static const char* d = "0123456789abcdef";
    std::string s;
    s.resize(n * 2);
    for (size_t i = 0; i < n; i++) {
        s[2 * i] = d[p[i] >> 4];
        s[2 * i + 1] = d[p[i] & 15];
    }
    return s;
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool from_hex(const std::string& s, Bytes& out) {
    if (s.size() % 2) return false;
    out.resize(s.size() / 2);
    for (size_t i = 0; i < out.size(); i++) {
        int a = hexval(s[2 * i]), b = hexval(s[2 * i + 1]);
        if (a < 0 || b < 0) return false;
        out[i] = uint8_t(a << 4 | b);
    }
    return true;
}

bool from_hex32(const std::string& s, Key32& out) {
    Bytes b;
    if (s.size() != 64 || !from_hex(s, b)) return false;
    std::memcpy(out.data(), b.data(), 32);
    secure_zero(b.data(), b.size());
    return true;
}

static const char* B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64_encode(const uint8_t* p, size_t n) {
    std::string o;
    o.reserve((n + 2) / 3 * 4);
    size_t i = 0;
    for (; i + 2 < n; i += 3) {
        uint32_t v = p[i] << 16 | p[i + 1] << 8 | p[i + 2];
        o += B64[v >> 18];
        o += B64[(v >> 12) & 63];
        o += B64[(v >> 6) & 63];
        o += B64[v & 63];
    }
    if (n - i == 1) {
        uint32_t v = p[i] << 16;
        o += B64[v >> 18];
        o += B64[(v >> 12) & 63];
        o += "==";
    } else if (n - i == 2) {
        uint32_t v = p[i] << 16 | p[i + 1] << 8;
        o += B64[v >> 18];
        o += B64[(v >> 12) & 63];
        o += B64[(v >> 6) & 63];
        o += '=';
    }
    return o;
}

bool base64_decode(const std::string& s, Bytes& out) {
    out.clear();
    if (s.size() % 4) return false;
    uint32_t v = 0;
    int bits = 0;
    size_t pad = 0;
    for (size_t i = 0; i < s.size(); i++) {
        char c = s[i];
        int x;
        if (c == '=') {
            if (i < s.size() - 2) return false;
            pad++;
            continue;
        }
        if (pad) return false;
        const char* f = std::strchr(B64, c);
        if (!f || !c) return false;
        x = int(f - B64);
        v = v << 6 | uint32_t(x);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(uint8_t(v >> bits));
        }
    }
    return pad <= 2;
}

void secure_zero(void* p, size_t n) {
    volatile uint8_t* v = static_cast<volatile uint8_t*>(p);
    while (n--) *v++ = 0;
}

bool ct_equal(const uint8_t* a, const uint8_t* b, size_t n) {
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= a[i] ^ b[i];
    return d == 0;
}

}  // namespace t5
