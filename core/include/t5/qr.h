// QR code reading from a grayscale camera frame (quirc).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct quirc;

namespace t5 {

class QrReader {
   public:
    QrReader();
    ~QrReader();
    // Finds QR codes in an 8-bit grayscale image. Mirrored codes are tried too.
    // `seen` (optional) gets how many QR-like shapes were found, readable or not.
    std::vector<std::string> decode(const uint8_t* gray, int w, int h, int* seen = nullptr);

   private:
    ::quirc* q_ = nullptr;
    int w_ = 0, h_ = 0;
};

// RGB565 (little endian) to grayscale, shrinking by `step` in both directions.
void rgb565_to_gray(const uint16_t* src, int w, int h, int step, uint8_t* dst, bool swap_bytes = false);
// Mean absolute difference between neighbouring pixels on a few rows: real
// pictures are smooth, so the right RGB565 byte order gives the lower value.
int rgb565_roughness(const uint16_t* src, int w, int h, bool swap_bytes);

}  // namespace t5
