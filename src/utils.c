#include "utils.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "config.h"
#if CONFIG_USE_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincrypt.h>
#pragma comment(lib, "advapi32.lib")
#endif
#include "mbedtls/md.h"
#include "mbedtls/version.h"
#if MBEDTLS_VERSION_NUMBER >= 0x04000000
#include "psa/crypto.h"
#endif

void utils_random_string(char* s, const int len) {
  int i;

  static const char alphanum[] =
      "0123456789"
      "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
      "abcdefghijklmnopqrstuvwxyz";

  /*
   * ICE ufrag/pwd are the short-term credentials that authenticate STUN, so they
   * have to come from a real random source. The previous implementation seeded
   * rand() with time(NULL) on every call, which made credentials predictable and
   * repeat within the same second. Use the platform CSPRNG, falling back to a
   * seeded PRNG only if it is unavailable.
   */
  {
    unsigned char raw[64];
    int have_random = 0;

    if (len <= (int)sizeof(raw)) {
#if CONFIG_USE_WINDOWS
      HCRYPTPROV provider = 0;
      if (CryptAcquireContext(&provider, NULL, NULL, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT)) {
        if (CryptGenRandom(provider, (DWORD)len, raw)) {
          have_random = 1;
        }
        CryptReleaseContext(provider, 0);
      }
#else
      FILE* fp = fopen("/dev/urandom", "rb");
      if (fp != NULL) {
        if (fread(raw, 1, (size_t)len, fp) == (size_t)len) {
          have_random = 1;
        }
        fclose(fp);
      }
#endif
    }

    if (have_random) {
      for (i = 0; i < len; ++i) {
        s[i] = alphanum[raw[i] % (sizeof(alphanum) - 1)];
      }
      s[len] = '\0';
      return;
    }
  }

  for (i = 0; i < len; ++i) {
    s[i] = alphanum[rand() % (sizeof(alphanum) - 1)];
  }

  s[len] = '\0';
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
