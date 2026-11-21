#include "t5/wireguard.h"

#include <mbedtls/ecp.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

#include "t5/crypto.h"
#include "t5/json.h"
#include "t5/platform.h"

namespace t5 {

// ------------------------------------------------------------ text helpers

static std::string trim(std::string s) {
    while (!s.empty() && std::isspace((unsigned char)s.back())) s.pop_back();
    size_t i = 0;
    while (i < s.size() && std::isspace((unsigned char)s[i])) i++;
    return s.substr(i);
}

static std::string lower(std::string s) {
    for (auto& ch : s) ch = (char)std::tolower((unsigned char)ch);
    return s;
}

static std::vector<std::string> split_list(const std::string& v) {
    std::vector<std::string> out;
    size_t a = 0;
    while (a <= v.size()) {
        size_t b = v.find(',', a);
        if (b == std::string::npos) b = v.size();
        std::string t = trim(v.substr(a, b - a));
        if (!t.empty()) out.push_back(t);
        a = b + 1;
    }
    return out;
}

// "a.b.c.d" -> host-order uint32.
static bool ip4(const std::string& s, uint32_t& out) {
    unsigned a, b, c, d;
    char extra;
    if (std::sscanf(s.c_str(), "%u.%u.%u.%u%c", &a, &b, &c, &d, &extra) != 4) return false;
    if (a > 255 || b > 255 || c > 255 || d > 255) return false;
    out = (a << 24) | (b << 16) | (c << 8) | d;
    return true;
}

// "a.b.c.d[/n]" (n defaults to 32).
static bool cidr4(const std::string& s, uint32_t& ip, int& prefix) {
    size_t slash = s.find('/');
    prefix = 32;
    if (slash != std::string::npos) {
        std::string p = s.substr(slash + 1);
        if (p.empty() || p.size() > 2 || !std::all_of(p.begin(), p.end(), ::isdigit)) return false;
        prefix = std::stoi(p);
        if (prefix > 32) return false;
    }
    return ip4(s.substr(0, slash), ip);
}

static uint32_t mask_of(int prefix) { return prefix == 0 ? 0 : 0xFFFFFFFFu << (32 - prefix); }

static std::string ip_str(uint32_t v) {
    char b[16];
    std::snprintf(b, sizeof b, "%u.%u.%u.%u", unsigned(v >> 24), unsigned((v >> 16) & 255), unsigned((v >> 8) & 255),
                  unsigned(v & 255));
    return b;
}

static bool is_v6(const std::string& s) { return s.find(':') != std::string::npos; }

// ------------------------------------------------------------------ parse

bool wg_parse(const std::string& text, WgConfig& out, std::string& err) {
    WgConfig c;
    c.allowed_ips.clear();
    enum { None, Iface, Peer } sec = None;
    int peers = 0;
    bool saw_iface = false, saw_endpoint = false;
    size_t a = 0;
    while (a < text.size()) {
        size_t b = text.find('\n', a);
        if (b == std::string::npos) b = text.size();
        std::string line = text.substr(a, b - a);
        a = b + 1;
        size_t hash = line.find('#');
        if (hash != std::string::npos) line.erase(hash);
        line = trim(line);
        if (line.empty()) continue;
        if (line.front() == '[') {
            std::string name = lower(line);
            if (name == "[interface]") {
                sec = Iface;
                saw_iface = true;
            } else if (name == "[peer]") {
                sec = Peer;
                if (++peers > 1) {
                    err = "Only one [Peer] is supported";
                    return false;
                }
            } else {
                err = "Unknown section " + line;
                return false;
            }
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos || sec == None) {
            err = "Not a WireGuard config";
            return false;
        }
        std::string k = lower(trim(line.substr(0, eq)));
        std::string v = trim(line.substr(eq + 1));
        if (sec == Iface) {
            if (k == "privatekey") {
                c.private_key = v;
            } else if (k == "address") {
                for (auto& x : split_list(v))
                    if (!is_v6(x) && c.address.empty()) c.address = x;
            } else if (k == "dns") {
                uint32_t ip;
                for (auto& x : split_list(v))
                    if (c.dns.empty() && ip4(x, ip)) c.dns = x;
            }
        } else {
            if (k == "publickey") {
                c.peer_key = v;
            } else if (k == "presharedkey") {
                c.preshared_key = v;
            } else if (k == "endpoint") {
                saw_endpoint = true;
                std::string host, port;
                if (!v.empty() && v.front() == '[') {
                    size_t close = v.find(']');
                    if (close == std::string::npos) {
                        err = "Bad Endpoint";
                        return false;
                    }
                    host = v.substr(1, close - 1);
                    if (close + 1 < v.size() && v[close + 1] == ':') port = v.substr(close + 2);
                } else {
                    size_t colon = v.rfind(':');
                    host = colon == std::string::npos ? v : v.substr(0, colon);
                    if (colon != std::string::npos) port = v.substr(colon + 1);
                }
                if (host.empty() || (!port.empty() && !std::all_of(port.begin(), port.end(), ::isdigit))) {
                    err = "Bad Endpoint";
                    return false;
                }
                c.host = host;
                c.port = port.empty() ? 51820 : std::atoi(port.c_str());
            } else if (k == "allowedips") {
                for (auto& x : split_list(v))
                    if (!is_v6(x)) c.allowed_ips.push_back(x);
            } else if (k == "persistentkeepalive") {
                c.keepalive = lower(v) == "off" ? 0 : std::atoi(v.c_str());
            }
        }
    }
    if (!saw_iface || peers == 0) {
        err = "Not a WireGuard config";
        return false;
    }
    if (!saw_endpoint) {
        err = "The [Peer] needs an Endpoint";
        return false;
    }
    if (c.allowed_ips.empty()) c.allowed_ips.push_back("0.0.0.0/0");
    out = c;
    return true;
}

bool wg_key_ok(const std::string& b64) {
    Bytes b;
    bool ok = b64.size() == 44 && base64_decode(b64, b) && b.size() == 32;
    secure_zero(b.data(), b.size());
    return ok;
}

bool wg_valid(const WgConfig& c, std::string& err) {
    uint32_t ip;
    int p;
    if (!wg_key_ok(c.private_key)) err = "The private key is missing or wrong";
    else if (!wg_key_ok(c.peer_key)) err = "The server's public key is missing or wrong";
    else if (!c.preshared_key.empty() && !wg_key_ok(c.preshared_key)) err = "The preshared key is wrong";
    else if (c.address.empty() || !cidr4(c.address, ip, p)) err = "The tunnel needs an IPv4 Address";
    else if (c.host.empty()) err = "The server address is missing";
    else if (c.port < 1 || c.port > 65535) err = "The server port is wrong";
    else if (c.keepalive < 0 || c.keepalive > 65535) err = "PersistentKeepalive is wrong";
    else if (!c.dns.empty() && !ip4(c.dns, ip)) err = "DNS must be an IPv4 address";
    else {
        for (auto& r : c.allowed_ips)
            if (!cidr4(r, ip, p)) {
                err = "Bad AllowedIPs: " + r;
                return false;
            }
        return true;
    }
    return false;
}

bool wg_full_tunnel(const WgConfig& c) {
    for (auto& r : c.allowed_ips) {
        uint32_t ip;
        int p;
        if (cidr4(r, ip, p) && p == 0) return true;
    }
    return false;
}

bool wg_interface(const WgConfig& c, std::string& ip_out, std::string& mask_out) {
    uint32_t ip;
    int prefix;
    if (!cidr4(c.address, ip, prefix)) return false;
    if (!wg_full_tunnel(c)) {
        for (auto& r : c.allowed_ips) {
            uint32_t net;
            int p;
            if (cidr4(r, net, p) && p < prefix && (ip & mask_of(p)) == (net & mask_of(p))) prefix = p;
        }
    }
    ip_out = ip_str(ip);
    mask_out = ip_str(mask_of(prefix));
    return true;
}

std::vector<std::string> wg_unrouted(const WgConfig& c) {
    std::vector<std::string> out;
    if (wg_full_tunnel(c)) return out;
    std::string ips, masks;
    uint32_t ip, mask;
    if (!wg_interface(c, ips, masks) || !ip4(ips, ip) || !ip4(masks, mask)) return c.allowed_ips;
    for (auto& r : c.allowed_ips) {
        uint32_t net;
        int p;
        bool inside = cidr4(r, net, p) && mask_of(p) >= mask && (net & mask) == (ip & mask);
        if (!inside) out.push_back(r);
    }
    return out;
}

// ------------------------------------------------------------------- keys

static int rng(void*, unsigned char* out, size_t n) {
    platform_random(out, n);
    return 0;
}

static bool x25519_base(const uint8_t sk[32], uint8_t pk[32]) {
    uint8_t k[32];
    std::memcpy(k, sk, 32);
    k[0] &= 248;
    k[31] &= 127;
    k[31] |= 64;
    mbedtls_ecp_group grp;
    mbedtls_ecp_point q;
    mbedtls_mpi d;
    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&q);
    mbedtls_mpi_init(&d);
    size_t olen = 0;
    bool ok = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_CURVE25519) == 0 &&
              mbedtls_mpi_read_binary_le(&d, k, 32) == 0 && mbedtls_ecp_mul(&grp, &q, &d, &grp.G, rng, nullptr) == 0 &&
              mbedtls_ecp_point_write_binary(&grp, &q, MBEDTLS_ECP_PF_UNCOMPRESSED, &olen, pk, 32) == 0 &&
              olen == 32;
    mbedtls_mpi_free(&d);
    mbedtls_ecp_point_free(&q);
    mbedtls_ecp_group_free(&grp);
    secure_zero(k, sizeof k);
    return ok;
}

std::string wg_new_private_key() {
    Bytes k = random_bytes(32);
    k[0] &= 248;
    k[31] &= 127;
    k[31] |= 64;
    std::string s = base64_encode(k);
    secure_zero(k.data(), k.size());
    return s;
}

std::string wg_public_key(const std::string& private_b64) {
    Bytes sk;
    if (!base64_decode(private_b64, sk) || sk.size() != 32) return "";
    uint8_t pk[32];
    bool ok = x25519_base(sk.data(), pk);
    secure_zero(sk.data(), sk.size());
    return ok ? base64_encode(pk, 32) : "";
}

// ---------------------------------------------------------------- storage

static const char kAad[] = "t5-wg-v1";

bool wg_seal(const Key32& key, const WgConfig& c, std::string& blob) {
    Json o(cJSON_CreateObject());
    cJSON* j = o.get();
    cJSON_AddStringToObject(j, "sk", c.private_key.c_str());
    cJSON_AddStringToObject(j, "addr", c.address.c_str());
    cJSON_AddStringToObject(j, "dns", c.dns.c_str());
    cJSON_AddStringToObject(j, "peer", c.peer_key.c_str());
    cJSON_AddStringToObject(j, "psk", c.preshared_key.c_str());
    cJSON_AddStringToObject(j, "host", c.host.c_str());
    cJSON_AddNumberToObject(j, "port", c.port);
    cJSON* a = cJSON_AddArrayToObject(j, "allowed");
    for (auto& r : c.allowed_ips) cJSON_AddItemToArray(a, cJSON_CreateString(r.c_str()));
    cJSON_AddNumberToObject(j, "ka", c.keepalive);
    cJSON_AddBoolToObject(j, "on", c.enabled);
    cJSON_AddBoolToObject(j, "block", c.block_if_down);
    std::string js = json_print(j);
    Bytes plain(js.begin(), js.end()), cipher;
    secure_zero(&js[0], js.size());
    Bytes iv = random_bytes(12);
    uint8_t tag[16];
    bool ok = aes256_gcm_encrypt(key.data(), iv.data(), (const uint8_t*)kAad, sizeof kAad - 1, plain, cipher, tag);
    secure_zero(plain.data(), plain.size());
    if (!ok) return false;
    Bytes all(iv);
    all.insert(all.end(), tag, tag + 16);
    all.insert(all.end(), cipher.begin(), cipher.end());
    blob = to_hex(all);
    return true;
}

bool wg_open(const Key32& key, const std::string& blob, WgConfig& c) {
    Bytes all, plain;
    if (!from_hex(blob, all) || all.size() < 28) return false;
    Bytes cipher(all.begin() + 28, all.end());
    if (!aes256_gcm_decrypt(key.data(), all.data(), (const uint8_t*)kAad, sizeof kAad - 1, cipher, all.data() + 12,
                            plain))
        return false;
    Json o = json_parse(std::string(plain.begin(), plain.end()));
    secure_zero(plain.data(), plain.size());
    if (!o) return false;
    const cJSON* j = o.get();
    WgConfig n;
    n.private_key = json_str(j, "sk");
    n.address = json_str(j, "addr");
    n.dns = json_str(j, "dns");
    n.peer_key = json_str(j, "peer");
    n.preshared_key = json_str(j, "psk");
    n.host = json_str(j, "host");
    n.port = (int)json_num(j, "port", 51820);
    n.allowed_ips.clear();
    const cJSON* a = cJSON_GetObjectItemCaseSensitive(j, "allowed");
    const cJSON* it;
    cJSON_ArrayForEach(it, a) if (cJSON_IsString(it)) n.allowed_ips.push_back(it->valuestring);
    n.keepalive = (int)json_num(j, "ka", 25);
    n.enabled = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j, "on"));
    n.block_if_down = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j, "block"));
    c = n;
    // cJSON's copy of the key goes with `o`; it was never printed.
    return true;
}

}  // namespace t5
