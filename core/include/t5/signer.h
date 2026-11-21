// NIP-46 remote signer.
//
// Apps connect with a bunker:// code shown on screen, or by the Tab5 scanning
// the app's nostrconnect:// QR code. Every request that uses the key needs a
// tap on the screen unless the user chose "always allow" for that app and
// event kind. Sensitive kinds (profile, follows, zaps, wallet) always ask.
#pragma once
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "t5/bytes.h"
#include "t5/event.h"
#include "t5/relay.h"
#include "t5/storage.h"
#include "t5/uri.h"
#include "t5/vault.h"

namespace t5 {

struct ClientApp {
    std::string pubkey;  // hex
    std::string name, url;
    std::vector<std::string> relays;
    std::set<std::string> always_methods;  // "nip44_encrypt", ...
    std::set<int> always_kinds;            // sign_event kinds
    int64_t connected_at = 0, last_seen = 0;
    uint32_t signed_count = 0;
};

enum class Decision { Allow, AllowAlways, Deny };

struct PendingRequest {
    uint32_t local_id = 0;
    std::string client_pubkey, client_name;
    std::string method;
    std::string rpc_id;
    Event unsigned_event;  // for sign_event
    std::string peer;      // for encrypt/decrypt
    std::string text;      // plaintext/ciphertext for encrypt/decrypt
    bool used_nip04 = false;
    uint64_t expires_ms = 0;
    bool can_always = true;
    std::string summary() const;  // one line for the screen
};

struct SignerConfig {
    std::vector<std::string> relays;  // the signer's own relays for bunker://
    uint32_t request_timeout_ms = 60000;
    size_t max_pending = 16;
};

class Signer {
   public:
    Signer(Storage& st, RelayPool& pool, SignerConfig cfg);
    ~Signer();

    // Loads keys and starts listening. Keys stay in RAM only while unlocked.
    void unlock(const VaultSecrets& s);
    // Wipes keys from RAM and stops answering.
    void lock();
    bool unlocked() const;

    Key32 user_pubkey() const;
    Key32 transport_pubkey() const;

    // bunker:// code for the screen. The secret works once.
    std::string bunker_uri();
    void rotate_bunker_secret();

    // Called after scanning an app's QR code.
    bool connect_nostrconnect(const std::string& uri, std::string& err);

    std::vector<ClientApp> clients() const;
    void forget_client(const std::string& pubkey);
    void set_always(const std::string& pubkey, int kind, bool on);

    std::vector<PendingRequest> pending() const;
    void decide(uint32_t local_id, Decision d);
    // Drops timed-out requests (answers them with an error). Call often.
    void tick();

    // Fired when pending requests or clients change (from any thread).
    std::function<void()> on_change;
    // Fired after a request was answered: method, client name, ok.
    std::function<void(const std::string&, const std::string&, bool)> on_activity;

    // Sign with the user key directly (used by the till and messenger).
    bool sign_local(Event& e);
    bool nip44_encrypt_local(const Key32& peer, const std::string& pt, std::string& out);
    bool nip44_decrypt_local(const Key32& peer, const std::string& ct, std::string& out);
    // App storage key derived from the nsec: HMAC-SHA256(nsec, "t5-app-key:" + label).
    // Lets the till and messenger encrypt their data so it only opens after unlock.
    bool derive_app_key(const std::string& label, Key32& out);
    // The user key itself, for the FIPS node: a FIPS address is derived
    // from the same secp256k1 key, so other people reach this device by its
    // npub. Only the FIPS node may use this; wipe `out` after handing it on.
    bool fips_identity(Key32& out);
    // A key for one local purpose (e.g. "t5-wg-v1" seals the WireGuard
    // settings), derived from the nsec with HKDF. False while locked.
    bool local_key(const std::string& purpose, Key32& out);

   private:
    void handle(const Event& e);
    void reply(const std::string& client_hex, const std::string& rpc_id, const std::string& result,
               const std::string& error, bool nip04);
    bool execute(PendingRequest& r, std::string& result, std::string& error);
    bool allowed_without_asking(const ClientApp& c, const PendingRequest& r) const;
    void load_clients();
    void save_clients();
    void refresh_relays();
    void notify();

    Storage& st_;
    RelayPool& pool_;
    SignerConfig cfg_;
    mutable std::recursive_mutex mu_;
    bool unlocked_ = false;
    Secret32 user_sk_, transport_sk_;
    Key32 user_pub_{}, transport_pub_{};
    std::string bunker_secret_;
    std::map<std::string, ClientApp> clients_;
    std::vector<PendingRequest> pending_;
    uint32_t next_id_ = 1;
    std::map<std::string, std::string> nostrconnect_secrets_;  // client -> secret awaiting first use
};

}  // namespace t5
