// Market-stall till: sales history, signed receipts, trusted mints and the
// ecash this device holds. Wallet secrets and ecash are encrypted to the
// device's own Nostr key, so they can only be read while it is unlocked.
#pragma once
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "t5/cashu.h"
#include "t5/event.h"
#include "t5/signer.h"
#include "t5/storage.h"

namespace t5 {

struct Sale {
    std::string id;       // 16 hex chars
    int64_t at = 0;       // unix time
    uint64_t sats = 0;    // amount received
    uint64_t asked = 0;   // amount charged
    std::string method;   // "lightning" or "ecash"
    std::string ref;      // payment hash or mint URL
    std::string receipt;  // signed receipt event JSON
};

class Till {
   public:
    Till(Storage& st, Signer& signer);

    // Call after unlock / before lock.
    bool load();
    void unload();
    bool loaded() const;

    std::vector<Sale> sales() const;  // newest first
    uint64_t total_since(int64_t since) const;
    Sale record(uint64_t sats, uint64_t asked, const std::string& method, const std::string& ref);

    std::string nwc_uri() const;
    bool set_nwc_uri(const std::string& uri);

    std::set<std::string> trusted_mints() const;
    void trust_mint(const std::string& url, bool on);

    uint64_t ecash_balance() const;
    std::map<std::string, uint64_t> ecash_by_mint() const;
    bool add_ecash(const std::string& mint, const std::vector<cashu::Proof>& proofs);
    cashu::Token ecash_token(const std::string& mint) const;  // everything held for one mint
    bool drop_ecash(const std::string& mint);                 // after moving it to a wallet

   private:
    bool save_secure();
    void save_sales();

    Storage& st_;
    Signer& signer_;
    mutable std::mutex mu_;
    bool loaded_ = false;
    std::vector<Sale> sales_;
    std::set<std::string> mints_;
    std::string nwc_;
    std::map<std::string, std::vector<cashu::Proof>> ecash_;
};

}  // namespace t5
