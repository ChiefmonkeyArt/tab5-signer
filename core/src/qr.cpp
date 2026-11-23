#include "t5/qr.h"

#include <cstring>

extern "C" {
#include "quirc.h"
}

namespace t5 {

QrReader::QrReader() : q_(quirc_new()) {}
QrReader::~QrReader() {
    if (q_) quirc_destroy(q_);
}

std::vector<std::string> QrReader::decode(const uint8_t* gray, int w, int h, int* seen) {
    std::vector<std::string> out;
    if (!q_) return out;
    if (w != w_ || h != h_) {
        if (quirc_resize(q_, w, h) < 0) return out;
        w_ = w;
        h_ = h;
    }
    uint8_t* buf = quirc_begin(q_, nullptr, nullptr);
    std::memcpy(buf, gray, size_t(w) * h);
    quirc_end(q_);
    int n = quirc_count(q_);
    if (seen) *seen = n;
    for (int i = 0; i < n; i++) {
        struct quirc_code code;
        struct quirc_data data;
        quirc_extract(q_, i, &code);
        quirc_decode_error_t err = quirc_decode(&code, &data);
        if (err == QUIRC_ERROR_DATA_ECC) {  // seen through a mirror (front camera)
            quirc_flip(&code);
            err = quirc_decode(&code, &data);
        }
        if (err == QUIRC_SUCCESS) out.emplace_back(reinterpret_cast<char*>(data.payload), size_t(data.payload_len));
    }
    return out;
}

void rgb565_to_gray(const uint16_t* src, int w, int h, int step, uint8_t* dst) {
    int ow = w / step, oh = h / step;
    for (int y = 0; y < oh; y++) {
        const uint16_t* row = src + size_t(y) * step * w;
        for (int x = 0; x < ow; x++) {
            uint16_t p = row[x * step];
            int r = (p >> 11) & 0x1f, g = (p >> 5) & 0x3f, b = p & 0x1f;
            int r8 = (r << 3) | (r >> 2), g8 = (g << 2) | (g >> 4), b8 = (b << 3) | (b >> 2);
            dst[size_t(y) * ow + x] = uint8_t((77 * r8 + 150 * g8 + 29 * b8) >> 8);
        }
    }
}

}  // namespace t5
