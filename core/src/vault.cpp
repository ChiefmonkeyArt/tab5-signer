#include "t5/vault.h"

#include <cstring>

#include "t5/crypto.h"
#include "t5/json.h"
#include "t5/keys.h"
#include "t5/nip19.h"
#include "t5/platform.h"

namespace t5 {

static const char* K_BLOB = "vault.blob";
static const char* K_FAILS = "vault.fails";
static const char AAD[] = "t5-vault-v1";

bool Vault::pin_acceptable(const std::string& pin, std::string& err) {
    if (pin.size() < size_t(kMinPinLen) || pin.size() > size_t(kMaxPinLen)) {
        err = "PIN must be 6 to 12 digits";
        return false;
    }
    for (char c : pin)
        if (c < '0' || c > '9') {
            err = "PIN must be digits only";
            return false;
        }
    bool same = true, up = true, down = true;
    for (size_t i = 1; i < pin.size(); i++) {
        same &= pin[i] == pin[0];
        up &= pin[i] == pin[i - 1] + 1;
        down &= pin[i] == pin[i - 1] - 1;
    }
    if (same || up || down) {
        err = "PIN is too easy to guess";
        return false;
    }
    return true;
}

bool Vault::exists() {
    Bytes b;
    return st_.get(K_BLOB, b) && !b.empty();
}

int Vault::failed_attempts() {
    Bytes b;
    if (!st_.get(K_FAILS, b) || b.size() != 1) return 0;
    return b[0];
}

bool Vault::derive_kek(const std::string& pin, const Bytes& salt, Key32& kek) {
    uint8_t ikm[64];
    if (!pbkdf2_sha256(reinterpret_cast<const uint8_t*>(pin.data()), pin.size(), salt.data(), salt.size(), iters_,
                       ikm, 32))
        return false;
    Key32 dev;
    if (!dev_.hmac(salt.data(), salt.size(), dev)) return false;
    std::memcpy(ikm + 32, dev.data(), 32);
    secure_zero(dev.data(), 32);
    Key32 prk = hkdf_extract(reinterpret_cast<const uint8_t*>(AAD), sizeof AAD - 1, ikm, 64);
    secure_zero(ikm, 64);
    bool ok = hkdf_expand(prk.data(), 32, reinterpret_cast<const uint8_t*>("kek"), 3, kek.data(), 32);
    secure_zero(prk.data(), 32);
    return ok;
}

bool Vault::seal(const std::string& pin, const VaultSecrets& s) {
    Bytes salt = random_bytes(16), iv = random_bytes(12);
    Key32 kek;
    if (!derive_kek(pin, salt, kek)) return false;
    std::string body = "{\"u\":\"" + to_hex(s.user_sk.k) + "\",\"t\":\"" + to_hex(s.transport_sk.k) + "\"}";
    Bytes plain(body.begin(), body.end());
    secure_zero(&body[0], body.size());
    Bytes ct;
    uint8_t tag[16];
    bool ok = aes256_gcm_encrypt(kek.data(), iv.data(), reinterpret_cast<const uint8_t*>(AAD), sizeof AAD - 1, plain,
                                 ct, tag);
    secure_zero(plain.data(), plain.size());
    secure_zero(kek.data(), 32);
    if (!ok) return false;
    // blob = ver(1) | iters(4) | salt(16) | iv(12) | tag(16) | ct
    Bytes blob;
    blob.push_back(1);
    for (int i = 3; i >= 0; i--) blob.push_back(uint8_t(iters_ >> (8 * i)));
    blob.insert(blob.end(), salt.begin(), salt.end());
    blob.insert(blob.end(), iv.begin(), iv.end());
    blob.insert(blob.end(), tag, tag + 16);
    blob.insert(blob.end(), ct.begin(), ct.end());
    return st_.put(K_BLOB, blob) && st_.put(K_FAILS, Bytes{0});
}

bool Vault::create(const std::string& pin, const std::string& import_nsec, std::string& err) {
    if (!pin_acceptable(pin, err)) return false;
    VaultSecrets s;
    if (import_nsec.empty()) {
        s.user_sk = generate_seckey();
    } else if (!nsec_decode(import_nsec, s.user_sk.k)) {
        err = "That nsec is not valid";
        return false;
    }
    s.transport_sk = generate_seckey();
    if (!seal(pin, s)) {
        err = "Could not save the key";
        return false;
    }
    return true;
}

bool Vault::unlock(const std::string& pin, VaultSecrets& out, int& left, std::string& err) {
    Bytes blob;
    if (!st_.get(K_BLOB, blob) || blob.size() < 1 + 4 + 16 + 12 + 16 + 1 || blob[0] != 1) {
        err = "No key stored";
        left = 0;
        return false;
    }
    int fails = failed_attempts();
    if (fails >= kMaxAttempts) {
        wipe();
        err = "Too many wrong PINs. Key wiped";
        left = 0;
        return false;
    }
    // Count the attempt before trying, so pulling power mid-check still counts.
    st_.put(K_FAILS, Bytes{uint8_t(fails + 1)});
    uint32_t it = uint32_t(blob[1]) << 24 | uint32_t(blob[2]) << 16 | uint32_t(blob[3]) << 8 | blob[4];
    Bytes salt(blob.begin() + 5, blob.begin() + 21);
    const uint8_t* iv = blob.data() + 21;
    const uint8_t* tag = blob.data() + 33;
    Bytes ct(blob.begin() + 49, blob.end());
    uint32_t saved = iters_;
    iters_ = it;
    Key32 kek;
    bool ok = derive_kek(pin, salt, kek);
    iters_ = saved;
    Bytes plain;
    ok = ok && aes256_gcm_decrypt(kek.data(), iv, reinterpret_cast<const uint8_t*>(AAD), sizeof AAD - 1, ct, tag,
                                  plain);
    secure_zero(kek.data(), 32);
    if (!ok) {
        left = kMaxAttempts - (fails + 1);
        if (left <= 0) {
            wipe();
            err = "Too many wrong PINs. Key wiped";
        } else {
            err = "Wrong PIN";
        }
        return false;
    }
    std::string body(plain.begin(), plain.end());
    secure_zero(plain.data(), plain.size());
    Json j = json_parse(body);
    secure_zero(&body[0], body.size());
    std::string u = j ? json_str(j.get(), "u") : "", t = j ? json_str(j.get(), "t") : "";
    if (j) {
        // Wipe the parsed copies held by cJSON.
        cJSON* a = cJSON_GetObjectItem(j.get(), "u");
        cJSON* b = cJSON_GetObjectItem(j.get(), "t");
        if (a && a->valuestring) secure_zero(a->valuestring, std::strlen(a->valuestring));
        if (b && b->valuestring) secure_zero(b->valuestring, std::strlen(b->valuestring));
    }
    bool parsed = from_hex32(u, out.user_sk.k) && from_hex32(t, out.transport_sk.k);
    if (!u.empty()) secure_zero(&u[0], u.size());
    if (!t.empty()) secure_zero(&t[0], t.size());
    if (!parsed) {
        err = "Stored key is damaged";
        return false;
    }
    st_.put(K_FAILS, Bytes{0});
    left = kMaxAttempts;
    return true;
}

bool Vault::change_pin(const std::string& old_pin, const std::string& new_pin, std::string& err) {
    if (!pin_acceptable(new_pin, err)) return false;
    VaultSecrets s;
    int left;
    if (!unlock(old_pin, s, left, err)) return false;
    if (!seal(new_pin, s)) {
        err = "Could not save the key";
        return false;
    }
    return true;
}

void Vault::wipe() {
    Bytes blob;
    if (st_.get(K_BLOB, blob)) {
        // Overwrite before erasing, so the old blob is not left behind.
        Bytes zeros(blob.size(), 0);
        st_.put(K_BLOB, zeros);
    }
    st_.erase(K_BLOB);
    st_.erase(K_FAILS);
    if (on_wiped) on_wiped();
}

}  // namespace t5
