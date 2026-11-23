# libsrtp (vendored)

- Upstream: https://github.com/cisco/libsrtp (BSD-3-Clause, see `LICENSE`)
- Version: v2.6.0 (fd08747)
- Copied: `srtp/`, `include/`, `crypto/include/` and only the mbedTLS crypto
  back ends (`aes_icm_mbedtls.c`, `aes_gcm_mbedtls.c`, `hmac_mbedtls.c`) plus
  the null cipher/auth and kernel files. No OpenSSL, NSS or assembly.
- `config.h` is ours (laptop and ESP32-P4); `shim/srtp2/` lets libpeer include
  `<srtp2/srtp.h>`.

## T5 patches

- `srtp_remove_stream()` is defined with `unsigned int ssrc`, as `srtp.h`
  declares it (they differ where `uint32_t` is `unsigned long`, as on the
  ESP32-P4). Marked `T5:`.
