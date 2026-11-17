// Thin wrappers over mbedTLS (available both on Linux and in ESP-IDF).
#pragma once
#include "t5/bytes.h"

namespace t5 {

Key32 sha256(const uint8_t* p, size_t n);
inline Key32 sha256(const Bytes& b) { return sha256(b.data(), b.size()); }
inline Key32 sha256(const std::string& s) { return sha256(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }

Key32 hmac_sha256(const uint8_t* key, size_t klen, const uint8_t* msg, size_t mlen);

// HKDF (RFC 5869) with SHA-256.
Key32 hkdf_extract(const uint8_t* salt, size_t slen, const uint8_t* ikm, size_t ilen);
bool hkdf_expand(const uint8_t* prk, size_t plen, const uint8_t* info, size_t ilen, uint8_t* out, size_t olen);

// Raw ChaCha20 (RFC 8439, counter starts at 0) used by NIP-44.
bool chacha20(const uint8_t key[32], const uint8_t nonce[12], const uint8_t* in, size_t n, uint8_t* out);

// AES-256-CBC with PKCS#7 padding, used by legacy NIP-04.
bool aes256_cbc_encrypt(const uint8_t key[32], const uint8_t iv[16], const Bytes& plain, Bytes& out);
bool aes256_cbc_decrypt(const uint8_t key[32], const uint8_t iv[16], const Bytes& cipher, Bytes& out);

// AES-256-GCM, used by the PIN vault. Tag is 16 bytes.
bool aes256_gcm_encrypt(const uint8_t key[32], const uint8_t iv[12], const uint8_t* aad, size_t alen,
                        const Bytes& plain, Bytes& cipher, uint8_t tag[16]);
bool aes256_gcm_decrypt(const uint8_t key[32], const uint8_t iv[12], const uint8_t* aad, size_t alen,
                        const Bytes& cipher, const uint8_t tag[16], Bytes& plain);

bool pbkdf2_sha256(const uint8_t* pw, size_t pwlen, const uint8_t* salt, size_t slen, uint32_t iters,
                   uint8_t* out, size_t olen);

Bytes random_bytes(size_t n);

}  // namespace t5
