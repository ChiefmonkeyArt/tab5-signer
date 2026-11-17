// secp256k1 keys, BIP-340 Schnorr signatures and ECDH for Nostr.
#pragma once
#include <string>

#include "t5/bytes.h"

namespace t5 {

bool seckey_valid(const Key32& sk);
Secret32 generate_seckey();

// x-only public key (32 bytes), as used by Nostr.
bool xonly_pubkey(const Key32& sk, Key32& pub);
bool xonly_valid(const Key32& pub);

// BIP-340 sign a 32-byte message hash.
bool schnorr_sign(const Key32& sk, const Key32& msg, uint8_t sig[64]);
bool schnorr_verify(const Key32& pub, const Key32& msg, const uint8_t sig[64]);

// Shared x coordinate of sk * P where P is the even-y lift of an x-only key.
// Used by NIP-04 (AES key) and NIP-44 (HKDF input).
bool ecdh_shared_x(const Key32& sk, const Key32& xonly_peer, Key32& shared_x);

}  // namespace t5
