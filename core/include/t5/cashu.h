// Cashu ecash (NUT-00, NUT-01, NUT-02, NUT-03): read tokens, blind/unblind,
// and swap a customer's token for fresh proofs only this device knows.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "t5/bytes.h"

namespace t5 {
namespace cashu {

struct Proof {
    uint64_t amount = 0;
    std::string id;      // keyset id, hex
    std::string secret;  // usually 64 hex chars
    std::string C;       // compressed point, hex
};

struct Token {
    std::string mint, unit = "sat", memo;
    std::vector<Proof> proofs;
    uint64_t total() const;
};

// Accepts "cashuA..." (JSON) and "cashuB..." (CBOR), with or without a "cashu:" prefix.
bool decode_token(const std::string& s, Token& out, std::string& err);
// Encodes as "cashuB..." for moving ecash to a phone wallet.
bool encode_token_v4(const Token& t, std::string& out);

// NUT-00 crypto. Points are 33-byte compressed public keys.
bool hash_to_curve(const uint8_t* msg, size_t n, Bytes& point);
bool blind(const uint8_t* secret, size_t n, const Key32& r, Bytes& B_);
bool unblind(const Bytes& C_, const Key32& r, const Bytes& K, Bytes& C);
bool sign_blinded(const Bytes& B_, const Key32& k, Bytes& C_);  // mint side, for tests

// Split into powers of two, largest first.
std::vector<uint64_t> split_amount(uint64_t amount);

// Normalises a mint URL: https only (http on the local network), no trailing slash.
bool normalize_mint_url(const std::string& in, std::string& out, std::string& err);

// Swaps every proof in `t` at its mint. On success `fresh` holds new proofs worth
// t.total() minus the mint's input fee. Blocks for a few seconds; call off the UI thread.
bool receive(const Token& t, std::vector<Proof>& fresh, uint64_t& fee, std::string& err);

}  // namespace cashu
}  // namespace t5
