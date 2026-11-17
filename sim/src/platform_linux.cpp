// Linux platform hooks for the laptop simulator and tests.
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <sys/random.h>

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>

#include "t5/platform.h"

namespace t5 {

void platform_random(uint8_t* out, size_t n) {
    size_t off = 0;
    while (off < n) {
        ssize_t r = getrandom(out + off, n - off, 0);
        if (r <= 0) abort();
        off += size_t(r);
    }
}

int64_t platform_unix_time() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

uint64_t platform_millis() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count());
}

void platform_sleep_ms(uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

static std::mutex log_mu;
void platform_log(const char* tag, const char* fmt, ...) {
    if (getenv("T5_QUIET")) return;
    std::lock_guard<std::mutex> l(log_mu);
    std::fprintf(stderr, "[%s] ", tag);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
}

bool platform_tls_configure(void* conf) {
    static mbedtls_x509_crt ca;
    static bool loaded = false;
    static std::once_flag once;
    std::call_once(once, [] {
        mbedtls_x509_crt_init(&ca);
        const char* paths[] = {getenv("T5_CA_BUNDLE"), "/etc/ssl/certs/ca-certificates.crt",
                               "/etc/pki/tls/certs/ca-bundle.crt", "/etc/ssl/cert.pem"};
        for (const char* p : paths)
            if (p && mbedtls_x509_crt_parse_file(&ca, p) >= 0 && ca.version) {
                loaded = true;
                break;
            }
    });
    if (!loaded) return false;
    mbedtls_ssl_conf_ca_chain(static_cast<mbedtls_ssl_config*>(conf), &ca, nullptr);
    return true;
}

}  // namespace t5
