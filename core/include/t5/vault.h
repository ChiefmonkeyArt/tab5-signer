// PIN-protected vault for the nsec.
//
// Fixes the LNbits signer's gaps: the key is never stored in plain text, there
// is no default PIN, and repeated wrong PINs wipe the key.
//
//   kek = HKDF(PBKDF2-SHA256(pin, salt, iters) || HMAC_device(salt), "t5-vault-v1")
//   blob = AES-256-GCM(kek, iv, aad="t5-vault-v1", secrets-json)
#pragma once
#include <functional>
#include <string>

#include "t5/bytes.h"
#include "t5/storage.h"

namespace t5 {

struct VaultSecrets {
    Secret32 user_sk;       // the nsec
    Secret32 transport_sk;  // separate NIP-46 transport key
};

class Vault {
   public:
    static constexpr int kMinPinLen = 6;
    static constexpr int kMaxPinLen = 12;
    static constexpr int kMaxAttempts = 10;

    Vault(Storage& s, DeviceSecret& d, uint32_t pbkdf2_iters) : st_(s), dev_(d), iters_(pbkdf2_iters) {}

    bool exists();
    // First-time setup. Generates a new nsec if `import_nsec` is empty.
    bool create(const std::string& pin, const std::string& import_nsec, std::string& err);
    // Returns true and fills `out` if the PIN is right. Counts failures and wipes
    // after kMaxAttempts. `attempts_left` is filled either way.
    bool unlock(const std::string& pin, VaultSecrets& out, int& attempts_left, std::string& err);
    bool change_pin(const std::string& old_pin, const std::string& new_pin, std::string& err);
    void wipe();
    int failed_attempts();

    static bool pin_acceptable(const std::string& pin, std::string& err);

    // Optional hook, called when the vault is wiped after too many attempts.
    std::function<void()> on_wiped;

   private:
    bool derive_kek(const std::string& pin, const Bytes& salt, Key32& kek);
    bool seal(const std::string& pin, const VaultSecrets& s);
    Storage& st_;
    DeviceSecret& dev_;
    uint32_t iters_;
};

}  // namespace t5
