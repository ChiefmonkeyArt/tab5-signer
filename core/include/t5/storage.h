// Key/value blob storage. Simulator: files on disk. Tab5: encrypted NVS.
#pragma once
#include <string>

#include "t5/bytes.h"

namespace t5 {

class Storage {
   public:
    virtual ~Storage() = default;
    virtual bool get(const std::string& key, Bytes& out) = 0;
    virtual bool put(const std::string& key, const Bytes& value) = 0;
    virtual bool erase(const std::string& key) = 0;

    bool get_str(const std::string& key, std::string& out) {
        Bytes b;
        if (!get(key, b)) return false;
        out.assign(b.begin(), b.end());
        return true;
    }
    bool put_str(const std::string& key, const std::string& v) { return put(key, Bytes(v.begin(), v.end())); }
};

// Device-bound secret mixed into the PIN key so a copied flash image alone
// cannot be brute-forced off-device. On the Tab5 this comes from the eFuse
// HMAC key (readable only by hardware); in the simulator from a local file.
class DeviceSecret {
   public:
    virtual ~DeviceSecret() = default;
    // out = HMAC(device_key, msg)
    virtual bool hmac(const uint8_t* msg, size_t n, Key32& out) = 0;
};

}  // namespace t5
