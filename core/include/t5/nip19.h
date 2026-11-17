// NIP-19 bech32 encoding for npub and nsec.
#pragma once
#include <string>

#include "t5/bytes.h"

namespace t5 {

std::string bech32_encode(const std::string& hrp, const uint8_t* data, size_t n);
// Decodes a bech32 string with the given hrp into 8-bit bytes.
bool bech32_decode(const std::string& s, std::string& hrp, Bytes& data);

std::string npub_encode(const Key32& pub);
std::string nsec_encode(const Key32& sk);
bool npub_decode(const std::string& s, Key32& pub);
bool nsec_decode(const std::string& s, Key32& sk);

// Accepts npub1..., or 64-char hex.
bool parse_pubkey(const std::string& s, Key32& pub);

// Short display form: npub1abcd...wxyz
std::string short_npub(const Key32& pub);

}  // namespace t5
