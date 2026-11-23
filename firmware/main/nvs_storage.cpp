#include "nvs_storage.h"

#include <esp_efuse.h>
#include <esp_hmac.h>
#include <esp_log.h>
#include <esp_random.h>
#include <nvs_flash.h>

#include "flash_guard.h"
#include "t5/crypto.h"

namespace t5 {

static const char* TAG = "storage";
static const char* PART = "signer";

// NVS keys are limited to 15 characters; longer ones are hashed.
static std::string nvs_key(const std::string& k) {
    if (k.size() <= 15) return k;
    Key32 d = sha256(reinterpret_cast<const uint8_t*>(k.data()), k.size());
    return "h" + to_hex(d.data(), 7);
}

bool NvsStorage::begin() {
    esp_err_t err;
#if CONFIG_NVS_ENCRYPTION
    // Same keys as the main NVS partition, from whichever scheme is configured
    // (eFuse HMAC in sdkconfig.hardening, or the nvs_keys partition).
    nvs_sec_cfg_t cfg = {};
    nvs_sec_scheme_t* scheme = nvs_flash_get_default_security_scheme();
    err = scheme ? nvs_flash_read_security_cfg_v2(scheme, &cfg) : ESP_ERR_NOT_FOUND;
    if (err != ESP_OK && scheme) err = nvs_flash_generate_keys_v2(scheme, &cfg);
    if (err == ESP_OK) err = nvs_flash_secure_init_partition(PART, &cfg);
    encrypted_ = err == ESP_OK;
#else
    err = nvs_flash_init_partition(PART);
#endif
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGE(TAG, "signer partition unreadable (%s); not erasing automatically", esp_err_to_name(err));
        return false;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "init failed: %s", esp_err_to_name(err));
        return false;
    }
    return nvs_open_from_partition(PART, "t5", NVS_READWRITE, &h_) == ESP_OK;
}

// Called from threads with PSRAM stacks too; flash access has to run on an internal-RAM stack.
bool NvsStorage::get(const std::string& key, Bytes& out) {
    std::string k = nvs_key(key);
    bool ok = false;
    on_internal_stack([&] {
        size_t len = 0;
        if (nvs_get_blob(h_, k.c_str(), nullptr, &len) != ESP_OK) return;
        out.resize(len);
        ok = nvs_get_blob(h_, k.c_str(), out.data(), &len) == ESP_OK;
    });
    return ok;
}

bool NvsStorage::put(const std::string& key, const Bytes& v) {
    std::string k = nvs_key(key);
    bool ok = false;
    on_internal_stack([&] { ok = nvs_set_blob(h_, k.c_str(), v.data(), v.size()) == ESP_OK && nvs_commit(h_) == ESP_OK; });
    return ok;
}

bool NvsStorage::erase(const std::string& key) {
    std::string k = nvs_key(key);
    esp_err_t e = ESP_OK;
    on_internal_stack([&] {
        e = nvs_erase_key(h_, k.c_str());
        nvs_commit(h_);
    });
    return e == ESP_OK || e == ESP_ERR_NVS_NOT_FOUND;
}

static int hmac_block() {
    esp_efuse_block_t blk;
    if (esp_efuse_find_purpose(ESP_EFUSE_KEY_PURPOSE_HMAC_UP, &blk)) return int(blk - EFUSE_BLK_KEY0);
    return -1;
}

bool TabDeviceSecret::hardware() { return hmac_block() >= 0; }

bool TabDeviceSecret::hmac(const uint8_t* msg, size_t n, Key32& out) {
    int b = hmac_block();
    if (b >= 0) return esp_hmac_calculate(hmac_key_id_t(HMAC_KEY0 + b), msg, n, out.data()) == ESP_OK;
    Bytes key;
    if (!st_.get("dev.key", key) || key.size() != 32) {
        key.resize(32);
        esp_fill_random(key.data(), 32);
        if (!st_.put("dev.key", key)) return false;
    }
    out = hmac_sha256(key.data(), key.size(), msg, n);
    secure_zero(key.data(), key.size());
    return true;
}

}  // namespace t5
