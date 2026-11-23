/* libsrtp build settings for Torii Companion (laptop and ESP32-P4).
 * Crypto comes from mbedTLS; no OpenSSL, no assembly. */
#define PACKAGE_VERSION "2.6.0"
#define PACKAGE_STRING "libsrtp2 2.6.0"
#define MBEDTLS 1
#define GCM 1
#if defined(__x86_64__) || defined(__i386__)
#define CPU_CISC 1
#else
#define CPU_RISC 1
#endif
#define HAVE_INTTYPES_H 1
#define HAVE_NETINET_IN_H 1
#define HAVE_ARPA_INET_H 1
#define HAVE_STDINT_H 1
#define HAVE_STDLIB_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_UNISTD_H 1
#define HAVE_UINT8_T 1
#define HAVE_UINT16_T 1
#define HAVE_UINT32_T 1
#define HAVE_UINT64_T 1
#define HAVE_INT32_T 1
#define SIZEOF_UNSIGNED_LONG __SIZEOF_LONG__
#define SIZEOF_UNSIGNED_LONG_LONG 8
#define HAVE_INLINE 1
