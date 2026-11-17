#include "file_storage.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>

#include "t5/crypto.h"
#include "t5/platform.h"

namespace t5 {

FileStorage::FileStorage(std::string dir) : dir_(std::move(dir)) { mkdir(dir_.c_str(), 0700); }

std::string FileStorage::path(const std::string& key) const {
    std::string safe;
    for (char c : key) safe += (isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '_') ? c : '_';
    return dir_ + "/" + safe;
}

bool FileStorage::get(const std::string& key, Bytes& out) {
    FILE* f = fopen(path(key).c_str(), "rb");
    if (!f) return false;
    out.clear();
    uint8_t b[4096];
    size_t n;
    while ((n = fread(b, 1, sizeof b, f)) > 0) out.insert(out.end(), b, b + n);
    fclose(f);
    return true;
}

bool FileStorage::put(const std::string& key, const Bytes& v) {
    std::string p = path(key), tmp = p + ".tmp";
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return false;
    bool ok = write(fd, v.data(), v.size()) == ssize_t(v.size()) && fsync(fd) == 0;
    close(fd);
    return ok && rename(tmp.c_str(), p.c_str()) == 0;
}

bool FileStorage::erase(const std::string& key) { return unlink(path(key).c_str()) == 0; }

FileDeviceSecret::FileDeviceSecret(const std::string& p) {
    FILE* f = fopen(p.c_str(), "rb");
    if (f && fread(key_.data(), 1, 32, f) == 32) {
        fclose(f);
        return;
    }
    if (f) fclose(f);
    platform_random(key_.data(), 32);
    int fd = open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) {
        if (write(fd, key_.data(), 32) != 32) T5LOG("sim", "could not save device secret");
        close(fd);
    }
}

FileDeviceSecret::~FileDeviceSecret() { secure_zero(key_.data(), 32); }

bool FileDeviceSecret::hmac(const uint8_t* msg, size_t n, Key32& out) {
    out = hmac_sha256(key_.data(), 32, msg, n);
    return true;
}

}  // namespace t5
