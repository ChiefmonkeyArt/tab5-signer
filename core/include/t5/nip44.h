// NIP-44 v2 and legacy NIP-04 encryption.
#pragma once
#include <string>

#include "t5/bytes.h"

namespace t5 {
namespace nip44 {

bool conversation_key(const Key32& sk, const Key32& peer_xonly, Key32& out);
size_t padded_len(size_t unpadded);
// `nonce` may be null to pick a random one (tests pass a fixed nonce).
bool encrypt(const Key32& conv_key, const std::string& plaintext, std::string& payload,
             const uint8_t* nonce = nullptr);
bool decrypt(const Key32& conv_key, const std::string& payload, std::string& plaintext);

}  // namespace nip44

namespace nip04 {
bool encrypt(const Key32& sk, const Key32& peer_xonly, const std::string& plaintext, std::string& out);
bool decrypt(const Key32& sk, const Key32& peer_xonly, const std::string& payload, std::string& out);
// NIP-04 payloads contain "?iv="; NIP-44 payloads never do.
inline bool looks_like(const std::string& payload) { return payload.find("?iv=") != std::string::npos; }
}  // namespace nip04

}  // namespace t5
