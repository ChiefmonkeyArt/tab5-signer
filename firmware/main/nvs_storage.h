// Storage in the "signer" NVS partition, and the device-bound secret.
#pragma once
#include <nvs.h>

#include "t5/storage.h"

namespace t5 {

class NvsStorage : public Storage {
   public:
    bool begin();  // mounts the partition (encrypted if NVS encryption is on)
    bool get(const std::string& key, Bytes& out) override;
    bool put(const std::string& key, const Bytes& value) override;
    bool erase(const std::string& key) override;
    bool encrypted() const { return encrypted_; }

   private:
    nvs_handle_t h_ = 0;
    bool encrypted_ = false;
};

// Uses an eFuse HMAC key if one has been burned for this purpose (stage 6).
// Until then falls back to a random key in NVS, which only helps once flash
// encryption is on. `hardware()` says which one is in use.
class TabDeviceSecret : public DeviceSecret {
   public:
    explicit TabDeviceSecret(NvsStorage& st) : st_(st) {}
    bool hmac(const uint8_t* msg, size_t n, Key32& out) override;
    bool hardware();

   private:
    NvsStorage& st_;
};

}  // namespace t5
