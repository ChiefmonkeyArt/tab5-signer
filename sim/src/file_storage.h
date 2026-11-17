// Simulator storage: one file per key in a private folder (mode 0700).
#pragma once
#include <string>

#include "t5/storage.h"

namespace t5 {

class FileStorage : public Storage {
   public:
    explicit FileStorage(std::string dir);
    bool get(const std::string& key, Bytes& out) override;
    bool put(const std::string& key, const Bytes& value) override;
    bool erase(const std::string& key) override;

   private:
    std::string path(const std::string& key) const;
    std::string dir_;
};

// Stands in for the Tab5's eFuse HMAC key: a random key in a 0600 file.
class FileDeviceSecret : public DeviceSecret {
   public:
    explicit FileDeviceSecret(const std::string& path);
    ~FileDeviceSecret() override;
    bool hmac(const uint8_t* msg, size_t n, Key32& out) override;

   private:
    Key32 key_{};
};

}  // namespace t5
