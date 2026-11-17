// Nostr Wallet Connect (NIP-47) client: the till asks the trader's own wallet
// (Alby Hub, Zeus, a Cashu NWC wallet, ...) for invoices and checks if they are paid.
// The till never holds Lightning funds.
#pragma once
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "t5/bytes.h"
#include "t5/relay.h"

namespace t5 {

struct NwcUri {
    Key32 wallet_pubkey{};
    std::vector<std::string> relays;
    Secret32 secret;
    std::string lud16;
};
bool parse_nwc_uri(const std::string& s, NwcUri& out, std::string& err);

struct Invoice {
    std::string bolt11, payment_hash;
    uint64_t amount_msat = 0;
    bool settled = false;
};

class NwcClient {
   public:
    using InvoiceFn = std::function<void(bool ok, const Invoice& inv, const std::string& err)>;

    NwcClient();
    ~NwcClient();

    bool configure(const std::string& uri, std::string& err);
    void clear();
    bool configured() const;
    std::string relay_host() const;
    bool connected() const;

    // Callbacks run on a relay thread; post to the UI thread yourself.
    void make_invoice(uint64_t amount_msat, const std::string& description, InvoiceFn fn);
    void lookup_invoice(const std::string& payment_hash, InvoiceFn fn);
    void tick();  // expires requests with no answer

   private:
    struct Pending {
        InvoiceFn fn;
        uint64_t expires_ms;
    };
    void request(const std::string& method, cJSON* params, InvoiceFn fn);
    void handle(const Event& e);

    mutable std::mutex mu_;
    std::unique_ptr<RelayPool> pool_;
    bool configured_ = false;
    Key32 wallet_{};
    Secret32 sk_;
    Key32 pub_{};
    std::string relay_;
    std::map<std::string, Pending> pending_;  // request event id -> callback
};

}  // namespace t5
