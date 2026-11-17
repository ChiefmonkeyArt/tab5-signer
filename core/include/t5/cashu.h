// Cashu ecash (NUT-00/01/02/03): tokens, blind signatures and swapping at a mint.
//
// The till receives a customer's token, swaps it at the mint for fresh proofs
// only the till knows (so the customer cannot spend it twice), and later hands
// the balance over as a new token to the stall holder's own wallet.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "t5/bytes.h"
#include "t5/json.h"

namespace t5 {
namespace cashu {

struct Proof {
    uint64_t amount = 0;
    std::string id;      // keyset id (hex)
    std::string secret;  // usually 64 hex chars
    std::string C;       // compressed point (hex)
};

struct Token {
    std::string mint;
    std::string unit = "sat";
    std::string memo;
    std::vector<Proof> proofs;
    uint64_t total() const;
};

// Accepts cashuA (v3 JSON) and cashuB (v4 CBOR), with or without "cashu:".
// Multi-mint v3 tokens are refused.
bool decode_token(const std::string& s, Token& out, std::string& err);
// Encodes as cashuB (v4). v2 keyset ids are shortened to 8 bytes, as NUT-02 asks.
std::string encode_token(const Token& t);
// True if the text looks like a Cashu token.
bool looks_like_token(const std::string& s);

// ---- BDHKE (NUT-00) ----
// Y = hash_to_curve(msg), 33-byte compressed point.
bool hash_to_curve(const uint8_t* msg, size_t n, Bytes& Y);
// B_ = Y + rG for a secret and blinding factor r.
bool blind(const std::string& secret, const Key32& r, Bytes& B_);
// C = C_ - rK.
bool unblind(const Bytes& C_, const Key32& r, const Bytes& K, Bytes& C);

// Splits an amount into powers of two (largest first).
std::vector<uint64_t> split_amount(uint64_t amount);

struct Keyset {
    std::string id, unit;
    bool active = false;
    uint64_t input_fee_ppk = 0;
};

// Outputs prepared for a swap. Saved before talking to the mint so that a lost
// reply can be recovered with NUT-09 restore.
struct PendingSwap {
    std::string mint;
    std::string keyset_id;
    std::vector<Proof> inputs;
    struct Out {
        uint64_t amount = 0;
        std::string secret;
        std::string r;   // hex blinding factor
        std::string B_;  // hex
    };
    std::vector<Out> outputs;
    std::string to_json() const;
    static bool from_json(const std::string& s, PendingSwap& out);
};

// ---- Mint calls over HTTPS ----
class MintClient {
   public:
    explicit MintClient(std::string url);
    bool keysets(std::vector<Keyset>& out, std::string& err);
    bool keys(const std::string& keyset_id, std::map<uint64_t, Bytes>& out, std::string& err);
    // NUT-03 swap: send `inputs`, receive new proofs worth `amounts` (after fees).
    // The amounts must add up to inputs minus the input fee.
    bool swap(const std::vector<Proof>& inputs, const std::vector<uint64_t>& amounts, std::vector<Proof>& out,
              std::string& err);
    // The same in two steps, so the caller can save `ps` in between.
    bool prepare_swap(const std::vector<Proof>& inputs, const std::vector<uint64_t>& amounts, PendingSwap& ps,
                      std::string& err);
    bool send_swap(const PendingSwap& ps, std::vector<Proof>& out, std::string& err);
    // NUT-09: ask the mint for signatures on outputs it already signed.
    // Returns true with an empty `out` if the mint never saw them.
    bool restore(const PendingSwap& ps, std::vector<Proof>& out, std::string& err);
    // NUT-07: true for each proof the mint reports as already spent.
    bool spent(const std::vector<Proof>& proofs, std::vector<bool>& out, std::string& err);
    // Fee in sats for spending these proofs (NUT-02).
    bool fee_for(const std::vector<Proof>& inputs, uint64_t& fee, std::string& err);
    const std::string& url() const { return url_; }

    // Tokens carry short (8-byte) ids for v2 keysets; expand them to the mint's full ids.
    bool resolve_ids(std::vector<Proof>& proofs, std::string& err);

   private:
    bool finish(const PendingSwap& ps, const cJSON* sigs, std::vector<Proof>& out, std::string& err);
    bool load_keysets(std::string& err);
    std::string url_;
    std::vector<Keyset> keysets_;
    std::map<std::string, std::map<uint64_t, Bytes>> keys_;
};

// Normalises a mint URL (lowercase scheme/host, no trailing slash).
std::string normalize_mint_url(const std::string& url);

}  // namespace cashu
}  // namespace t5
