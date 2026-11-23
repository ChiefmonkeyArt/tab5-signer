#include "utils.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "mbedtls/md.h"
#include "mbedtls/version.h"
#if MBEDTLS_VERSION_NUMBER >= 0x04000000
#include "psa/crypto.h"
#endif

// T5: ICE credentials and STUN transaction ids need real randomness, not
// srand(time)/rand(). Uses the platform's cryptographic generator.
#if defined(ESP_PLATFORM)
#include "esp_random.h"
void utils_random_bytes(uint8_t* buf, size_t len) { esp_fill_random(buf, len); }
#else
#include <sys/random.h>
void utils_random_bytes(uint8_t* buf, size_t len) {
  size_t got = 0;
  while (got < len) {
    ssize_t n = getrandom(buf + got, len - got, 0);
    if (n <= 0) abort();
    got += (size_t)n;
  }
}
#endif

void utils_random_string(char* s, const int len) {
  static const char alphanum[] =
      "0123456789"
      "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
      "abcdefghijklmnopqrstuvwxyz+/";  // 64 symbols: no modulo bias
  uint8_t r[64];
  for (int i = 0; i < len; i += (int)sizeof(r)) {
    int n = len - i < (int)sizeof(r) ? len - i : (int)sizeof(r);
    utils_random_bytes(r, (size_t)n);
    for (int j = 0; j < n; j++) s[i + j] = alphanum[r[j] & 63];
  }
}

void utils_get_hmac_sha1(const char* input, size_t input_len, const char* key, size_t key_len, unsigned char* output) {
  memset(output, 0, 20);
#if MBEDTLS_VERSION_NUMBER >= 0x04000000
  psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
  mbedtls_svc_key_id_t key_id = MBEDTLS_SVC_KEY_ID_INIT;
  size_t out_len = 0;

  psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_MESSAGE);
  psa_set_key_algorithm(&attr, PSA_ALG_HMAC(PSA_ALG_SHA_1));
  psa_set_key_type(&attr, PSA_KEY_TYPE_HMAC);
  psa_set_key_bits(&attr, key_len * 8);

  if (psa_crypto_init() == PSA_SUCCESS &&
      psa_import_key(&attr, (const uint8_t*)key, key_len, &key_id) == PSA_SUCCESS) {
    if (psa_mac_compute(key_id, PSA_ALG_HMAC(PSA_ALG_SHA_1),
                        (const uint8_t*)input, input_len, output, 20, &out_len) != PSA_SUCCESS ||
        out_len != 20) {
      memset(output, 0, 20);
    }
    psa_destroy_key(key_id);
  }
  psa_reset_key_attributes(&attr);
#else
  const mbedtls_md_info_t* md_info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
  if (md_info != NULL) {
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    if (mbedtls_md_setup(&ctx, md_info, 1) == 0) {
      mbedtls_md_hmac_starts(&ctx, (const unsigned char*)key, key_len);
      mbedtls_md_hmac_update(&ctx, (const unsigned char*)input, input_len);
      mbedtls_md_hmac_finish(&ctx, output);
    }
    mbedtls_md_free(&ctx);
  }
#endif
}

void utils_get_md5(const char* input, size_t input_len, unsigned char* output) {
  const mbedtls_md_info_t* md_info = mbedtls_md_info_from_type(MBEDTLS_MD_MD5);
  if (md_info != NULL) {
    mbedtls_md(md_info, (const unsigned char*)input, input_len, output);
  }
}
