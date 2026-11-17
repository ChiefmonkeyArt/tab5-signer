#include "t5/nip19.h"

#include <cstring>

#include "t5/keys.h"

namespace t5 {

static const char* CHARSET = "qpzry9x8gf2tvdw0s3jn54khce6mua7l";

static uint32_t polymod(const Bytes& v) {
    static const uint32_t G[5] = {0x3b6a57b2, 0x26508e6d, 0x1ea119fa, 0x3d4233dd, 0x2a1462b3};
    uint32_t chk = 1;
    for (uint8_t x : v) {
        uint8_t b = chk >> 25;
        chk = (chk & 0x1ffffff) << 5 ^ x;
        for (int i = 0; i < 5; i++)
            if ((b >> i) & 1) chk ^= G[i];
    }
    return chk;
}

static Bytes hrp_expand(const std::string& hrp) {
    Bytes r;
    for (char c : hrp) r.push_back(uint8_t(c) >> 5);
    r.push_back(0);
    for (char c : hrp) r.push_back(uint8_t(c) & 31);
    return r;
}

static bool convert_bits(const uint8_t* in, size_t n, int from, int to, bool pad, Bytes& out) {
    uint32_t acc = 0;
    int bits = 0;
    uint32_t maxv = (1u << to) - 1;
    for (size_t i = 0; i < n; i++) {
        if (in[i] >> from) return false;
        acc = acc << from | in[i];
        bits += from;
        while (bits >= to) {
            bits -= to;
            out.push_back(uint8_t((acc >> bits) & maxv));
        }
    }
    if (pad) {
        if (bits) out.push_back(uint8_t((acc << (to - bits)) & maxv));
    } else if (bits >= from || ((acc << (to - bits)) & maxv)) {
        return false;
    }
    return true;
}

std::string bech32_encode(const std::string& hrp, const uint8_t* data, size_t n) {
    Bytes d5;
    convert_bits(data, n, 8, 5, true, d5);
    Bytes v = hrp_expand(hrp);
    v.insert(v.end(), d5.begin(), d5.end());
    v.insert(v.end(), 6, 0);
    uint32_t mod = polymod(v) ^ 1;
    std::string s = hrp + "1";
    for (uint8_t x : d5) s += CHARSET[x];
    for (int i = 0; i < 6; i++) s += CHARSET[(mod >> (5 * (5 - i))) & 31];
    return s;
}

bool bech32_decode(const std::string& in, std::string& hrp, Bytes& data) {
    std::string s;
    bool lower = false, upper = false;
    for (char c : in) {
        if (c >= 'a' && c <= 'z') lower = true;
        if (c >= 'A' && c <= 'Z') {
            upper = true;
            c = char(c - 'A' + 'a');
        }
        s += c;
    }
    if (lower && upper) return false;
    size_t pos = s.rfind('1');
    if (pos == std::string::npos || pos < 1 || pos + 7 > s.size()) return false;
    hrp = s.substr(0, pos);
    Bytes d5;
    for (size_t i = pos + 1; i < s.size(); i++) {
        const char* f = std::strchr(CHARSET, s[i]);
        if (!f || !s[i]) return false;
        d5.push_back(uint8_t(f - CHARSET));
    }
    Bytes v = hrp_expand(hrp);
    v.insert(v.end(), d5.begin(), d5.end());
    if (polymod(v) != 1) return false;
    d5.resize(d5.size() - 6);
    data.clear();
    return convert_bits(d5.data(), d5.size(), 5, 8, false, data);
}

std::string npub_encode(const Key32& pub) { return bech32_encode("npub", pub.data(), 32); }
std::string nsec_encode(const Key32& sk) { return bech32_encode("nsec", sk.data(), 32); }

static bool decode32(const std::string& s, const char* want, Key32& out) {
    std::string hrp;
    Bytes d;
    if (!bech32_decode(s, hrp, d) || hrp != want || d.size() != 32) return false;
    std::memcpy(out.data(), d.data(), 32);
    secure_zero(d.data(), d.size());
    return true;
}

bool npub_decode(const std::string& s, Key32& pub) { return decode32(s, "npub", pub) && xonly_valid(pub); }
bool nsec_decode(const std::string& s, Key32& sk) { return decode32(s, "nsec", sk) && seckey_valid(sk); }

bool parse_pubkey(const std::string& s, Key32& pub) {
    if (s.rfind("npub1", 0) == 0) return npub_decode(s, pub);
    return from_hex32(s, pub) && xonly_valid(pub);
}

std::string short_npub(const Key32& pub) {
    std::string n = npub_encode(pub);
    return n.substr(0, 10) + "\xE2\x80\xA6" + n.substr(n.size() - 6);
}

}  // namespace t5
