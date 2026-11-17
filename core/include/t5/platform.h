// Hooks each platform (laptop simulator or Tab5 firmware) must provide.
#pragma once
#include <cstddef>
#include <cstdint>

namespace t5 {

// Cryptographically secure random bytes. Must never fail silently; abort instead.
void platform_random(uint8_t* out, size_t n);

// Unix time in seconds (wall clock, used for Nostr created_at).
int64_t platform_unix_time();

// Monotonic milliseconds (for timeouts and backoff).
uint64_t platform_millis();

void platform_sleep_ms(uint32_t ms);

// printf-style logging. Never pass secrets to this.
void platform_log(const char* tag, const char* fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

// Sets up certificate verification on a TLS config (an mbedtls_ssl_config*).
// Simulator: loads the system CA bundle. Tab5: attaches the ESP-IDF bundle.
// Must return false if verification cannot be enabled; the caller then refuses
// to connect rather than falling back to an unverified connection.
bool platform_tls_configure(void* mbedtls_ssl_config);

}  // namespace t5

#define T5LOG(tag, ...) ::t5::platform_log(tag, __VA_ARGS__)
