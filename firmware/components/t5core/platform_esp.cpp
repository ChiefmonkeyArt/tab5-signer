// ESP-IDF platform hooks for the Tab5.
#include <esp_crt_bundle.h>
#include <esp_log.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <mbedtls/ssl.h>
#include <sys/time.h>

#include <cstdarg>
#include <cstdio>

#include "t5/platform.h"

namespace t5 {

// esp_fill_random uses the hardware RNG. Wi-Fi (on the C6) is not the entropy
// source on the P4; the RNG is seeded from SAR ADC noise at boot and stays
// cryptographically secure once the bootloader has run.
void platform_random(uint8_t* out, size_t n) { esp_fill_random(out, n); }

int64_t platform_unix_time() {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    return tv.tv_sec;
}

uint64_t platform_millis() { return uint64_t(esp_timer_get_time() / 1000); }

void platform_sleep_ms(uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms ? ms : 1)); }

void platform_log(const char* tag, const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    ESP_LOGI(tag, "%s", buf);
}

bool platform_tls_configure(void* conf) {
    return esp_crt_bundle_attach(conf) == ESP_OK;
}

}  // namespace t5
