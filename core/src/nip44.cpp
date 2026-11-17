#include "t5/nip44.h"

#include <cstring>

#include "t5/crypto.h"
#include "t5/keys.h"
#include "t5/platform.h"

namespace t5 {
namespace nip44 {

static const char SALT[] = "nip44-v2";

bool conversation_key(const Key32& sk, const Key32& peer, Key32& out) {
    Key32 shared;
    if (!ecdh_shared_x(sk, peer, shared)) return false;
    out = hkdf_extract(reinterpret_cast<const uint8_t*>(SALT), 8, shared.data(), 32);
    secure_zero(shared.data(), 32);
    return true;
}

size_t padded_len(size_t len) {
    if (len <= 32) return 32;
    size_t next_power = size_t(1) << (32 - __builtin_clz(uint32_t(len - 1)));
    size_t chunk = next_power <= 256 ? 32 : next_power / 8;
    return chunk * ((len - 1) / chunk + 1);
}

struct MsgKeys {
    uint8_t chacha_key[32], chacha_nonce[12], hmac_key[32];
    ~MsgKeys() { secure_zero(this, sizeof *this); }
};

static bool message_keys(const Key32& ck, const uint8_t nonce[32], MsgKeys& k) {
    uint8_t buf[76];
    if (!hkdf_expand(ck.data(), 32, nonce, 32, buf, 76)) return false;
    std::memcpy(k.chacha_key, buf, 32);
    std::memcpy(k.chacha_nonce, buf + 32, 12);
    std::memcpy(k.hmac_key, buf + 44, 32);
    secure_zero(buf, sizeof buf);
    return true;
}

static Key32 mac(const MsgKeys& k, const uint8_t nonce[32], const uint8_t* ct, size_t n) {
    Bytes aad(nonce, nonce + 32);
    aad.insert(aad.end(), ct, ct + n);
    return hmac_sha256(k.hmac_key, 32, aad.data(), aad.size());
}

bool encrypt(const Key32& ck, const std::string& pt, std::string& payload, const uint8_t* nonce_in) {
    size_t n = pt.size();
    if (n < 1 || n > 65535) return false;
    uint8_t nonce[32];
    if (nonce_in)
        std::memcpy(nonce, nonce_in, 32);
    else
        platform_random(nonce, 32);
    MsgKeys k;
    if (!message_keys(ck, nonce, k)) return false;
    size_t pl = padded_len(n);
    Bytes padded(2 + pl, 0);
    padded[0] = uint8_t(n >> 8);
    padded[1] = uint8_t(n);
    std::memcpy(padded.data() + 2, pt.data(), n);
    Bytes ct(padded.size());
    if (!chacha20(k.chacha_key, k.chacha_nonce, padded.data(), padded.size(), ct.data())) return false;
    secure_zero(padded.data(), padded.size());
    Key32 m = mac(k, nonce, ct.data(), ct.size());
    Bytes out;
    out.reserve(1 + 32 + ct.size() + 32);
    out.push_back(2);
    out.insert(out.end(), nonce, nonce + 32);
    out.insert(out.end(), ct.begin(), ct.end());
    out.insert(out.end(), m.begin(), m.end());
    payload = base64_encode(out);
    return true;
}

bool decrypt(const Key32& ck, const std::string& payload, std::string& pt) {
    if (payload.empty() || payload[0] == '#') return false;
    if (payload.size() < 132 || payload.size() > 87472) return false;
    Bytes d;
    if (!base64_decode(payload, d)) return false;
    if (d.size() < 99 || d.size() > 65603 || d[0] != 2) return false;
    const uint8_t* nonce = d.data() + 1;
    const uint8_t* ct = d.data() + 33;
    size_t ctlen = d.size() - 33 - 32;
    const uint8_t* m = d.data() + d.size() - 32;
    MsgKeys k;
    if (!message_keys(ck, nonce, k)) return false;
    Key32 want = mac(k, nonce, ct, ctlen);
    if (!ct_equal(want.data(), m, 32)) return false;
    Bytes padded(ctlen);
    if (!chacha20(k.chacha_key, k.chacha_nonce, ct, ctlen, padded.data())) return false;
    size_t n = size_t(padded[0]) << 8 | padded[1];
    if (n < 1 || n > 65535 || padded.size() != 2 + padded_len(n)) return false;
    pt.assign(reinterpret_cast<const char*>(padded.data() + 2), n);
    secure_zero(padded.data(), padded.size());
    return true;
}

}  // namespace nip44

namespace nip04 {

bool encrypt(const Key32& sk, const Key32& peer, const std::string& pt, std::string& out) {
    Key32 shared;
    if (!ecdh_shared_x(sk, peer, shared)) return false;
    uint8_t iv[16];
    platform_random(iv, 16);
    Bytes c;
    bool ok = aes256_cbc_encrypt(shared.data(), iv, Bytes(pt.begin(), pt.end()), c);
    secure_zero(shared.data(), 32);
    if (!ok) return false;
    out = base64_encode(c) + "?iv=" + base64_encode(iv, 16);
    return true;
}

bool decrypt(const Key32& sk, const Key32& peer, const std::string& payload, std::string& out) {
    size_t p = payload.find("?iv=");
    if (p == std::string::npos) return false;
    Bytes c, iv;
    if (!base64_decode(payload.substr(0, p), c) || !base64_decode(payload.substr(p + 4), iv) || iv.size() != 16)
        return false;
    Key32 shared;
    if (!ecdh_shared_x(sk, peer, shared)) return false;
    Bytes pt;
    bool ok = aes256_cbc_decrypt(shared.data(), iv.data(), c, pt);
    secure_zero(shared.data(), 32);
    if (!ok) return false;
    out.assign(pt.begin(), pt.end());
    secure_zero(pt.data(), pt.size());
    return true;
}

}  // namespace nip04
}  // namespace t5
