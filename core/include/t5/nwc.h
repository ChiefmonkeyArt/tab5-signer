// Nostr Wallet Connect (NIP-47) client, used by the till to create Lightning
// invoices on the stall holder's own wallet (Alby Hub, LNbits, Coinos, ...).
//
// Give the till a receive-only connection (make_invoice + lookup_invoice): the
// connection secret then cannot spend from the wallet.
#pragma once
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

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

struct NwcInvoice {
    std::string bolt11, payment_hash;
    uint64_t amount_msat = 0;
    bool paid = false;
    std::string preimage;
};

class NwcClient {
   public:
    NwcClient();
    ~NwcClient();
    bool configure(const std::string& uri, std::string& err);
    bool configured() const;
    void stop();
    // All calls block (up to `timeout_ms`); run them off the UI thread.
    bool get_info(std::string& alias, std::vector<std::string>& methods, std::string& err, int timeout_ms = 15000);
    bool make_invoice(uint64_t amount_msat, const std::string& description, NwcInvoice& out, std::string& err,
                      int timeout_ms = 20000);
    bool lookup_invoice(const std::string& payment_hash, NwcInvoice& out, std::string& err, int timeout_ms = 15000);

   private:
    bool call(const std::string& method, cJSON* params, std::string& result_json, std::string& err, int timeout_ms);
    void on_event(const Event& e);
    void detect_encryption(int timeout_ms);
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::unique_ptr<RelayPool> pool_;
    NwcUri uri_;
    Key32 client_pub_{};
    bool configured_ = false;
    int enc_ = 0;  // 0 unknown, 4 = nip04, 44 = nip44_v2
    std::map<std::string, std::string> replies_;  // request id -> decrypted content
};

}  // namespace t5
