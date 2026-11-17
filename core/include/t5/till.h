// Market stall till: takes Lightning (via NWC) and Cashu ecash, signs receipts.
//
// Everything the till stores (wallet connection, ecash, sales) is encrypted with
// a key derived from the nsec, so it only opens while the device is unlocked.
// Methods that talk to the network block; call them from a worker thread.
#pragma once
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "t5/cashu.h"
#include "t5/nwc.h"
#include "t5/signer.h"
#include "t5/storage.h"

namespace t5 {

struct Sale {
    std::string id;  // receipt event id
    int64_t at = 0;
    uint64_t sats = 0;
    std::string method;  // "lightning" or "ecash"
    std::string fiat;    // e.g. "£2.50", may be empty
    std::string note;
    std::string receipt;  // signed Nostr event JSON
};

struct TillSettings {
    std::string stall_name = "Market stall";
    std::string currency = "GBP";  // "" = sats only
    std::string nwc_uri;
    std::set<std::string> trusted_mints;
};

struct ExportedToken {
    int64_t at = 0;
    std::string mint, token;
    uint64_t sats = 0;
    bool claimed = false;
};

class Till {
   public:
    Till(Storage& st, Signer& signer);
    ~Till();
    // Opens the encrypted till data. Needs the signer unlocked.
    bool open(std::string& err);
    void close();
    bool is_open() const;

    TillSettings settings() const;
    bool save_settings(const TillSettings& s, std::string& err);
    // Connects to the stall's wallet. Blocking (checks with get_info).
    bool connect_wallet(const std::string& nwc_uri, std::string& alias, std::string& err);
    bool wallet_connected() const;
    NwcClient& nwc() { return nwc_; }

    // ---- ecash ----
    uint64_t ecash_balance() const;
    std::map<std::string, uint64_t> ecash_by_mint() const;
    bool mint_trusted(const std::string& mint) const;
    void trust_mint(const std::string& mint);
    // Swaps the customer's token for fresh ecash. `received` is after mint fees.
    bool receive_token(const cashu::Token& t, uint64_t& received, std::string& err);
    // Finishes a swap that was cut off (call after a failure or on start).
    bool recover_pending(uint64_t& received, std::string& err);
    bool has_pending() const;
    // Moves all ecash from one mint into a token for the stall holder's wallet.
    bool export_mint(const std::string& mint, std::string& token, std::string& err);
    std::vector<ExportedToken> exported() const;
    // Asks mints whether exported tokens were claimed.
    void refresh_exported();

    // ---- sales ----
    // Signs a receipt with the user's key and stores the sale.
    bool record_sale(uint64_t sats, const std::string& method, const std::string& fiat, const std::string& ref,
                     Sale& out, std::string& err);
    std::vector<Sale> sales() const;  // newest first
    uint64_t takings_today() const;

    // Price of 1 BTC in `currency` from mempool.space (blocking). Cached 5 min.
    bool btc_price(const std::string& currency, double& price, std::string& err);

   private:
    bool load(const std::string& key, std::string& out);
    bool store(const std::string& key, const std::string& plain);
    void save_wallet();
    void save_sales();
    void save_exported();
    Storage& st_;
    Signer& signer_;
    mutable std::recursive_mutex mu_;
    bool open_ = false;
    Key32 key_{};
    TillSettings cfg_;
    std::map<std::string, std::vector<cashu::Proof>> wallet_;  // mint -> proofs
    std::vector<Sale> sales_;
    std::vector<ExportedToken> exported_;
    NwcClient nwc_;
    std::map<std::string, std::pair<double, uint64_t>> price_cache_;
};

// "2,100 sats"
std::string format_sats(uint64_t sats);
// "£2.50" for GBP, "€", "$" else "2.50 CHF"
std::string format_fiat(double amount, const std::string& currency);

}  // namespace t5
