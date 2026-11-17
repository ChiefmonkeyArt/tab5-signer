// Small byte helpers shared by the whole core.
#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace t5 {

using Bytes = std::vector<uint8_t>;
using Key32 = std::array<uint8_t, 32>;

std::string to_hex(const uint8_t* p, size_t n);
inline std::string to_hex(const Bytes& b) { return to_hex(b.data(), b.size()); }
inline std::string to_hex(const Key32& k) { return to_hex(k.data(), k.size()); }

// Returns false on odd length or non-hex characters.
bool from_hex(const std::string& s, Bytes& out);
bool from_hex32(const std::string& s, Key32& out);

std::string base64_encode(const uint8_t* p, size_t n);
inline std::string base64_encode(const Bytes& b) { return base64_encode(b.data(), b.size()); }
bool base64_decode(const std::string& s, Bytes& out);

// Overwrites memory in a way the compiler will not optimise away.
void secure_zero(void* p, size_t n);

// Constant-time comparison.
bool ct_equal(const uint8_t* a, const uint8_t* b, size_t n);

// Holder for a 32-byte secret that wipes itself.
struct Secret32 {
    Key32 k{};
    Secret32() = default;
    Secret32(const Secret32&) = default;
    Secret32& operator=(const Secret32&) = default;
    ~Secret32() { secure_zero(k.data(), k.size()); }
    uint8_t* data() { return k.data(); }
    const uint8_t* data() const { return k.data(); }
};

}  // namespace t5
