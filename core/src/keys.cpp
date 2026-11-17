#include "t5/keys.h"

#include <secp256k1.h>
#include <secp256k1_ecdh.h>
#include <secp256k1_extrakeys.h>
#include <secp256k1_schnorrsig.h>

#include <cstring>
#include <mutex>

#include "t5/crypto.h"
#include "t5/platform.h"

namespace t5 {

static secp256k1_context* ctx() {
    static secp256k1_context* c = nullptr;
    static std::once_flag once;
    std::call_once(once, [] {
        c = secp256k1_context_create(SECP256K1_CONTEXT_NONE);
        // Randomise the context to harden against side-channel attacks.
        uint8_t seed[32];
        platform_random(seed, 32);
        if (!secp256k1_context_randomize(c, seed)) abort();
        secure_zero(seed, 32);
    });
    return c;
}

bool seckey_valid(const Key32& sk) { return secp256k1_ec_seckey_verify(ctx(), sk.data()) == 1; }

Secret32 generate_seckey() {
    Secret32 s;
    do {
        platform_random(s.data(), 32);
    } while (!seckey_valid(s.k));
    return s;
}

bool xonly_pubkey(const Key32& sk, Key32& pub) {
    secp256k1_keypair kp;
    secp256k1_xonly_pubkey xp;
    bool ok = secp256k1_keypair_create(ctx(), &kp, sk.data()) == 1 &&
              secp256k1_keypair_xonly_pub(ctx(), &xp, nullptr, &kp) == 1 &&
              secp256k1_xonly_pubkey_serialize(ctx(), pub.data(), &xp) == 1;
    secure_zero(&kp, sizeof kp);
    return ok;
}

bool xonly_valid(const Key32& pub) {
    secp256k1_xonly_pubkey xp;
    return secp256k1_xonly_pubkey_parse(ctx(), &xp, pub.data()) == 1;
}

bool schnorr_sign(const Key32& sk, const Key32& msg, uint8_t sig[64]) {
    secp256k1_keypair kp;
    if (secp256k1_keypair_create(ctx(), &kp, sk.data()) != 1) return false;
    uint8_t aux[32];
    platform_random(aux, 32);
    bool ok = secp256k1_schnorrsig_sign32(ctx(), sig, msg.data(), &kp, aux) == 1;
    secure_zero(&kp, sizeof kp);
    if (!ok) return false;
    // Verify before releasing, guarding against fault attacks.
    Key32 pub;
    return xonly_pubkey(sk, pub) && schnorr_verify(pub, msg, sig);
}

bool schnorr_verify(const Key32& pub, const Key32& msg, const uint8_t sig[64]) {
    secp256k1_xonly_pubkey xp;
    if (secp256k1_xonly_pubkey_parse(ctx(), &xp, pub.data()) != 1) return false;
    return secp256k1_schnorrsig_verify(ctx(), sig, msg.data(), 32, &xp) == 1;
}

static int copy_x(unsigned char* out, const unsigned char* x32, const unsigned char*, void*) {
    std::memcpy(out, x32, 32);
    return 1;
}

bool ecdh_shared_x(const Key32& sk, const Key32& xonly_peer, Key32& shared_x) {
    uint8_t comp[33];
    comp[0] = 0x02;
    std::memcpy(comp + 1, xonly_peer.data(), 32);
    secp256k1_pubkey pk;
    if (secp256k1_ec_pubkey_parse(ctx(), &pk, comp, 33) != 1) return false;
    return secp256k1_ecdh(ctx(), shared_x.data(), &pk, sk.data(), copy_x, nullptr) == 1;
}

}  // namespace t5

namespace t5 {
// Shared, randomised context for other modules (Cashu blinding).
secp256k1_context* secp_context() { return ctx(); }
}  // namespace t5
