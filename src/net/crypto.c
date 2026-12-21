#include "net/net_internal.h"

#include "mbedtls/md.h"
#include "mbedtls/sha256.h"

/* SHA-256 and HMAC-SHA-256 through mbedTLS, the same ecosystem
   library that provides TLS. Cryptography is never
   hand-rolled. */

static void hex_encode(const unsigned char *bytes, size_t length,
                       char *out_hex) {
    static const char digits[] = "0123456789abcdef";
    size_t i;
    for (i = 0; i < length; i++) {
        out_hex[i * 2] = digits[bytes[i] >> 4];
        out_hex[i * 2 + 1] = digits[bytes[i] & 15];
    }
    out_hex[length * 2] = '\0';
}

void freya_crypto_sha256_hex(const unsigned char *data,
                             size_t length, char out_hex[65]) {
    unsigned char digest[32];
    mbedtls_sha256(data, length, digest, 0);
    hex_encode(digest, sizeof digest, out_hex);
}

int freya_crypto_hmac_sha256_hex(const unsigned char *key,
                                 size_t key_length,
                                 const unsigned char *data,
                                 size_t length, char out_hex[65]) {
    unsigned char digest[32];
    int ok = mbedtls_md_hmac(
                 mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
                 key, key_length, data, length, digest) == 0;
    if (!ok) return 0;
    hex_encode(digest, sizeof digest, out_hex);
    return 1;
}
