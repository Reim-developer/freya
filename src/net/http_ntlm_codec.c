#define _POSIX_C_SOURCE 200809L

#include "net/http_internal.h"
#include "net/http_ntlm_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_MSC_VER)
/* mbedTLS PSA headers use a zero-sized array member, which
   MSVC reports as C4200 under /W4; the warning is in the
   third-party header, not in this file. */
#pragma warning(push)
#pragma warning(disable : 4200)
#endif
#include "mbedtls/md.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

/* The NTLM wire codec: little-endian fields and security
   buffers, strict base64 for the challenge token, UTF-8 /
   UTF-16LE transcoding for the names and credentials NTLM
   hashes, and HMAC-MD5 from mbedTLS. Message construction
   and the handshake live in http_ntlm.c; no legacy
   cryptography is hand-written in either file. */

void freya_ntlm_put16(unsigned char *at, unsigned value) {
    at[0] = (unsigned char)(value & 0xFFu);
    at[1] = (unsigned char)((value >> 8) & 0xFFu);
}

void freya_ntlm_put32(unsigned char *at, uint32_t value) {
    at[0] = (unsigned char)(value & 0xFFu);
    at[1] = (unsigned char)((value >> 8) & 0xFFu);
    at[2] = (unsigned char)((value >> 16) & 0xFFu);
    at[3] = (unsigned char)((value >> 24) & 0xFFu);
}

unsigned freya_ntlm_get16(const unsigned char *at) {
    return (unsigned)at[0] | ((unsigned)at[1] << 8);
}

uint32_t freya_ntlm_get32(const unsigned char *at) {
    return (uint32_t)at[0] | ((uint32_t)at[1] << 8) |
           ((uint32_t)at[2] << 16) | ((uint32_t)at[3] << 24);
}

/* One security buffer field: length, capacity, offset. */
void freya_ntlm_put_secbuf(unsigned char *at, size_t length,
                            size_t offset) {
    freya_ntlm_put16(at, (unsigned)length);
    freya_ntlm_put16(at + 2, (unsigned)length);
    freya_ntlm_put32(at + 4, (uint32_t)offset);
}

int freya_ntlm_secbuf_range(const unsigned char *message,
                             size_t message_length, size_t field_at,
                             const unsigned char **data_out,
                             size_t *length_out) {
    size_t length;
    size_t offset;
    if (field_at + 8 > message_length) {
        return 0;
    }
    length = freya_ntlm_get16(message + field_at);
    offset = freya_ntlm_get32(message + field_at + 4);
    if (offset > message_length || length > message_length - offset) {
        return 0;
    }
    *data_out = message + offset;
    *length_out = length;
    return 1;
}

static int base64_value(char c) {
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    if (c == '+') {
        return 62;
    }
    if (c == '/') {
        return 63;
    }
    return -1;
}

/* Strict base64 decode for a challenge token: the token is
   one header value with no whitespace, and a hostile proxy
   gets no lenient parsing to hide a second meaning in. */
unsigned char *freya_ntlm_base64_decode(const char *text, size_t length,
                                    size_t *length_out) {
    unsigned char *out;
    size_t at = 0;
    size_t i;
    if (length == 0 || length % 4 != 0) {
        return NULL;
    }
    out = (unsigned char *)malloc((length / 4) * 3 + 1);
    if (out == NULL) {
        return NULL;
    }
    for (i = 0; i < length; i += 4) {
        int last = i + 4 == length;
        int pad = 0;
        int values[4];
        int j;
        for (j = 0; j < 4; j++) {
            char c = text[i + (size_t)j];
            if (c == '=') {
                if (!last || j < 2) {
                    free(out);
                    return NULL;
                }
                pad++;
                values[j] = 0;
            } else {
                if (pad > 0 || base64_value(c) < 0) {
                    free(out);
                    return NULL;
                }
                values[j] = base64_value(c);
            }
        }
        if (pad > 2) {
            free(out);
            return NULL;
        }
        out[at++] = (unsigned char)((values[0] << 2) |
                                    (values[1] >> 4));
        if (pad < 2) {
            out[at++] = (unsigned char)(((values[1] & 0xF) << 4) |
                                        (values[2] >> 2));
        }
        if (pad < 1) {
            out[at++] = (unsigned char)(((values[2] & 0x3) << 6) |
                                        values[3]);
        }
    }
    *length_out = at;
    return out;
}

/* UTF-8 to UTF-16LE, the encoding NTLM hashes and carries.
   Invalid UTF-8, overlong forms, and surrogates are
   rejected: a credential that cannot be represented
   exactly must fail, not hash to a different password. */
unsigned char *freya_ntlm_utf8_to_utf16le(const char *text,
                                      size_t *length_out) {
    size_t text_length = strlen(text);
    unsigned char *out =
        (unsigned char *)malloc(text_length * 4 + 2);
    size_t at = 0;
    size_t i = 0;
    if (out == NULL) {
        return NULL;
    }
    while (i < text_length) {
        unsigned char lead = (unsigned char)text[i];
        uint32_t codepoint;
        size_t extra;
        size_t j;
        if (lead < 0x80) {
            codepoint = lead;
            extra = 0;
        } else if ((lead & 0xE0) == 0xC0) {
            codepoint = lead & 0x1F;
            extra = 1;
            if (codepoint < 2) {
                free(out);
                return NULL;
            }
        } else if ((lead & 0xF0) == 0xE0) {
            codepoint = lead & 0x0F;
            extra = 2;
        } else if ((lead & 0xF8) == 0xF0) {
            codepoint = lead & 0x07;
            extra = 3;
        } else {
            free(out);
            return NULL;
        }
        if (i + extra >= text_length && extra > 0) {
            if (i + extra > text_length - 1) {
                free(out);
                return NULL;
            }
        }
        for (j = 1; j <= extra; j++) {
            unsigned char next = (unsigned char)text[i + j];
            if ((next & 0xC0) != 0x80) {
                free(out);
                return NULL;
            }
            codepoint = (codepoint << 6) | (next & 0x3F);
        }
        if ((extra == 2 && codepoint < 0x800) ||
            (extra == 3 && codepoint < 0x10000) ||
            codepoint > 0x10FFFF ||
            (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
            free(out);
            return NULL;
        }
        i += extra + 1;
        if (codepoint < 0x10000) {
            freya_ntlm_put16(out + at, codepoint);
            at += 2;
        } else {
            uint32_t rest = codepoint - 0x10000;
            freya_ntlm_put16(out + at, 0xD800 + (rest >> 10));
            freya_ntlm_put16(out + at + 2, 0xDC00 + (rest & 0x3FF));
            at += 4;
        }
    }
    *length_out = at;
    return out;
}

/* UTF-16LE to UTF-8 for names the server sends (target
   name, domain AV pairs). Lone surrogates are rejected. */
char *freya_ntlm_utf16le_to_utf8(const unsigned char *data, size_t length) {
    char *out;
    size_t at = 0;
    size_t i = 0;
    if (length % 2 != 0) {
        return NULL;
    }
    out = (char *)malloc(length * 2 + 1);
    if (out == NULL) {
        return NULL;
    }
    while (i < length) {
        uint32_t codepoint = freya_ntlm_get16(data + i);
        i += 2;
        if (codepoint >= 0xD800 && codepoint <= 0xDBFF) {
            uint32_t low;
            if (i + 2 > length) {
                free(out);
                return NULL;
            }
            low = freya_ntlm_get16(data + i);
            if (low < 0xDC00 || low > 0xDFFF) {
                free(out);
                return NULL;
            }
            i += 2;
            codepoint = 0x10000 + ((codepoint - 0xD800) << 10) +
                        (low - 0xDC00);
        } else if (codepoint >= 0xDC00 && codepoint <= 0xDFFF) {
            free(out);
            return NULL;
        }
        if (codepoint < 0x80) {
            out[at++] = (char)codepoint;
        } else if (codepoint < 0x800) {
            out[at++] = (char)(0xC0 | (codepoint >> 6));
            out[at++] = (char)(0x80 | (codepoint & 0x3F));
        } else if (codepoint < 0x10000) {
            out[at++] = (char)(0xE0 | (codepoint >> 12));
            out[at++] = (char)(0x80 | ((codepoint >> 6) & 0x3F));
            out[at++] = (char)(0x80 | (codepoint & 0x3F));
        } else {
            out[at++] = (char)(0xF0 | (codepoint >> 18));
            out[at++] = (char)(0x80 | ((codepoint >> 12) & 0x3F));
            out[at++] = (char)(0x80 | ((codepoint >> 6) & 0x3F));
            out[at++] = (char)(0x80 | (codepoint & 0x3F));
        }
    }
    out[at] = '\0';
    return out;
}

int freya_ntlm_hmac_md5(const unsigned char *key, size_t key_length,
                    const unsigned char *data, size_t data_length,
                    unsigned char out[16]) {
    mbedtls_md_context_t ctx;
    const mbedtls_md_info_t *info =
        mbedtls_md_info_from_type(MBEDTLS_MD_MD5);
    int ok;
    mbedtls_md_init(&ctx);
    ok = mbedtls_md_setup(&ctx, info, 1) == 0 &&
         mbedtls_md_hmac_starts(&ctx, key, key_length) == 0 &&
         mbedtls_md_hmac_update(&ctx, data, data_length) == 0 &&
         mbedtls_md_hmac_finish(&ctx, out) == 0;
    mbedtls_md_free(&ctx);
    return ok;
}

char *freya_ntlm_auth_value(const unsigned char *message,
                             size_t length) {
    char *encoded = freya_http_proxy_base64_encode((const char *)message, length);
    char *value;
    if (encoded == NULL) {
        return NULL;
    }
    value = (char *)malloc(strlen(encoded) + 6);
    if (value == NULL) {
        free(encoded);
        return NULL;
    }
    snprintf(value, strlen(encoded) + 6, "NTLM %s", encoded);
    free(encoded);
    return value;
}
