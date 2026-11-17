#include "t5/crypto.h"

#include <mbedtls/aes.h>
#include <mbedtls/chacha20.h>
#include <mbedtls/gcm.h>
#include <mbedtls/hkdf.h>
#include <mbedtls/md.h>
#include <mbedtls/pkcs5.h>
#include <mbedtls/sha256.h>

#include <cstring>

#include "t5/platform.h"

namespace t5 {

Key32 sha256(const uint8_t* p, size_t n) {
    Key32 o{};
    mbedtls_sha256(p, n, o.data(), 0);
    return o;
}

Key32 hmac_sha256(const uint8_t* key, size_t klen, const uint8_t* msg, size_t mlen) {
    Key32 o{};
    mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), key, klen, msg, mlen, o.data());
    return o;
}

Key32 hkdf_extract(const uint8_t* salt, size_t slen, const uint8_t* ikm, size_t ilen) {
    Key32 o{};
    mbedtls_hkdf_extract(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), salt, slen, ikm, ilen, o.data());
    return o;
}

bool hkdf_expand(const uint8_t* prk, size_t plen, const uint8_t* info, size_t ilen, uint8_t* out, size_t olen) {
    return mbedtls_hkdf_expand(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), prk, plen, info, ilen, out, olen) == 0;
}

bool chacha20(const uint8_t key[32], const uint8_t nonce[12], const uint8_t* in, size_t n, uint8_t* out) {
    return mbedtls_chacha20_crypt(key, nonce, 0, n, in, out) == 0;
}

bool aes256_cbc_encrypt(const uint8_t key[32], const uint8_t iv_in[16], const Bytes& plain, Bytes& out) {
    size_t pad = 16 - plain.size() % 16;
    Bytes buf = plain;
    buf.insert(buf.end(), pad, uint8_t(pad));
    out.resize(buf.size());
    uint8_t iv[16];
    std::memcpy(iv, iv_in, 16);
    mbedtls_aes_context c;
    mbedtls_aes_init(&c);
    bool ok = mbedtls_aes_setkey_enc(&c, key, 256) == 0 &&
              mbedtls_aes_crypt_cbc(&c, MBEDTLS_AES_ENCRYPT, buf.size(), iv, buf.data(), out.data()) == 0;
    mbedtls_aes_free(&c);
    secure_zero(buf.data(), buf.size());
    return ok;
}

bool aes256_cbc_decrypt(const uint8_t key[32], const uint8_t iv_in[16], const Bytes& cipher, Bytes& out) {
    if (cipher.empty() || cipher.size() % 16) return false;
    out.resize(cipher.size());
    uint8_t iv[16];
    std::memcpy(iv, iv_in, 16);
    mbedtls_aes_context c;
    mbedtls_aes_init(&c);
    bool ok = mbedtls_aes_setkey_dec(&c, key, 256) == 0 &&
              mbedtls_aes_crypt_cbc(&c, MBEDTLS_AES_DECRYPT, cipher.size(), iv, cipher.data(), out.data()) == 0;
    mbedtls_aes_free(&c);
    if (!ok) return false;
    uint8_t pad = out.back();
    if (pad == 0 || pad > 16 || pad > out.size()) return false;
    for (size_t i = out.size() - pad; i < out.size(); i++)
        if (out[i] != pad) return false;
    out.resize(out.size() - pad);
    return true;
}

bool aes256_gcm_encrypt(const uint8_t key[32], const uint8_t iv[12], const uint8_t* aad, size_t alen,
                        const Bytes& plain, Bytes& cipher, uint8_t tag[16]) {
    mbedtls_gcm_context g;
    mbedtls_gcm_init(&g);
    cipher.resize(plain.size());
    bool ok = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, key, 256) == 0 &&
              mbedtls_gcm_crypt_and_tag(&g, MBEDTLS_GCM_ENCRYPT, plain.size(), iv, 12, aad, alen, plain.data(),
                                        cipher.data(), 16, tag) == 0;
    mbedtls_gcm_free(&g);
    return ok;
}

bool aes256_gcm_decrypt(const uint8_t key[32], const uint8_t iv[12], const uint8_t* aad, size_t alen,
                        const Bytes& cipher, const uint8_t tag[16], Bytes& plain) {
    mbedtls_gcm_context g;
    mbedtls_gcm_init(&g);
    plain.resize(cipher.size());
    bool ok = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, key, 256) == 0 &&
              mbedtls_gcm_auth_decrypt(&g, cipher.size(), iv, 12, aad, alen, tag, 16, cipher.data(),
                                       plain.data()) == 0;
    mbedtls_gcm_free(&g);
    if (!ok) {
        secure_zero(plain.data(), plain.size());
        plain.clear();
    }
    return ok;
}

bool pbkdf2_sha256(const uint8_t* pw, size_t pwlen, const uint8_t* salt, size_t slen, uint32_t iters,
                   uint8_t* out, size_t olen) {
    return mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, pw, pwlen, salt, slen, iters, uint32_t(olen), out) == 0;
}

Bytes random_bytes(size_t n) {
    Bytes b(n);
    platform_random(b.data(), n);
    return b;
}

}  // namespace t5
