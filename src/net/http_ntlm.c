#define _POSIX_C_SOURCE 200809L

#include "net/http_internal.h"

#include <ctype.h>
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
#include "mbedtls/entropy.h"
#include "mbedtls/md.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

/* Proxy selection and proxy authentication. A proxy is used
 * only when the caller passes proxy_url or opts into the
 * environment with use_env_proxy; credentials come only from
 * the explicit username and password fields, never from a
 * URL. The proxy scheme names the wire protocol explicitly:
 * http://, https:// (TLS to the proxy), socks5:// (local
 * DNS), or socks5h:// (remote DNS). */


/* NTLMv2 proxy authentication (MS-NLMP), explicit opt-in
 * only. Proxy selection lives in http_proxy.c. */

/* ---------------------------------------------------------------- */
/* Credentials: NTLMv2 (MS-NLMP), explicit opt-in only              */

/* NTLM is connection-oriented and legacy: it is answered
   only when the caller set allow_ntlm_proxy_auth, only in
   its v2 form (extended session security with target
   information), and never by downgrading to NTLMv1. The one
   legacy primitive v2 needs is MD4 for the NT hash; MD4
   comes from LibTomCrypt through Bzlmod because mbedTLS 3
   removed it, and HMAC-MD5 and the random source come from
   mbedTLS. No legacy cryptography is hand-written here:
   this section is message framing, base64, and UTF-16
   transcoding around library primitives. Key exchange is
   not offered, so no RC4 session-key wrapping is needed,
   and signing/sealing are not offered: the proxy
   connection itself is the security boundary, exactly as
   with Basic and Digest over a plain proxy. */

#include <stdint.h>
#include <time.h>

#include "mbedtls/platform_util.h"
#include "tomcrypt.h"

#define NTLM_FLAG_UNICODE 0x00000001u
#define NTLM_FLAG_REQUEST_TARGET 0x00000004u
#define NTLM_FLAG_NTLM 0x00000200u
#define NTLM_FLAG_ALWAYS_SIGN 0x00008000u
#define NTLM_FLAG_EXTENDED_SESSION_SECURITY 0x00080000u
#define NTLM_FLAG_TARGET_INFO 0x00800000u
#define NTLM_FLAG_VERSION 0x02000000u
#define NTLM_FLAG_128 0x20000000u
#define NTLM_FLAG_56 0x80000000u
#define NTLM_CLIENT_FLAGS                                              \
    (NTLM_FLAG_UNICODE | NTLM_FLAG_REQUEST_TARGET | NTLM_FLAG_NTLM |   \
     NTLM_FLAG_ALWAYS_SIGN | NTLM_FLAG_EXTENDED_SESSION_SECURITY |     \
     NTLM_FLAG_TARGET_INFO | NTLM_FLAG_VERSION | NTLM_FLAG_128 |       \
     NTLM_FLAG_56)

static void ntlm_put16(unsigned char *at, unsigned value) {
    at[0] = (unsigned char)(value & 0xFFu);
    at[1] = (unsigned char)((value >> 8) & 0xFFu);
}

static void ntlm_put32(unsigned char *at, uint32_t value) {
    at[0] = (unsigned char)(value & 0xFFu);
    at[1] = (unsigned char)((value >> 8) & 0xFFu);
    at[2] = (unsigned char)((value >> 16) & 0xFFu);
    at[3] = (unsigned char)((value >> 24) & 0xFFu);
}

static unsigned ntlm_get16(const unsigned char *at) {
    return (unsigned)at[0] | ((unsigned)at[1] << 8);
}

static uint32_t ntlm_get32(const unsigned char *at) {
    return (uint32_t)at[0] | ((uint32_t)at[1] << 8) |
           ((uint32_t)at[2] << 16) | ((uint32_t)at[3] << 24);
}

/* One security buffer field: length, capacity, offset. */
static void ntlm_put_secbuf(unsigned char *at, size_t length,
                            size_t offset) {
    ntlm_put16(at, (unsigned)length);
    ntlm_put16(at + 2, (unsigned)length);
    ntlm_put32(at + 4, (uint32_t)offset);
}

static int ntlm_secbuf_range(const unsigned char *message,
                             size_t message_length, size_t field_at,
                             const unsigned char **data_out,
                             size_t *length_out) {
    size_t length;
    size_t offset;
    if (field_at + 8 > message_length) {
        return 0;
    }
    length = ntlm_get16(message + field_at);
    offset = ntlm_get32(message + field_at + 4);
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
static unsigned char *proxy_base64_decode(const char *text, size_t length,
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
static unsigned char *utf8_to_utf16le(const char *text,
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
            ntlm_put16(out + at, codepoint);
            at += 2;
        } else {
            uint32_t rest = codepoint - 0x10000;
            ntlm_put16(out + at, 0xD800 + (rest >> 10));
            ntlm_put16(out + at + 2, 0xDC00 + (rest & 0x3FF));
            at += 4;
        }
    }
    *length_out = at;
    return out;
}

/* UTF-16LE to UTF-8 for names the server sends (target
   name, domain AV pairs). Lone surrogates are rejected. */
static char *utf16le_to_utf8(const unsigned char *data, size_t length) {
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
        uint32_t codepoint = ntlm_get16(data + i);
        i += 2;
        if (codepoint >= 0xD800 && codepoint <= 0xDBFF) {
            uint32_t low;
            if (i + 2 > length) {
                free(out);
                return NULL;
            }
            low = ntlm_get16(data + i);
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

static int hmac_md5(const unsigned char *key, size_t key_length,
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

static char *ntlm_auth_value(const unsigned char *message,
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

void freya_http_ntlm_handshake_free(FreyaNtlmHandshake *handshake) {
    if (handshake->type1 != NULL) {
        mbedtls_platform_zeroize(handshake->type1,
                                 handshake->type1_length);
        free(handshake->type1);
    }
    memset(handshake, 0, sizeof *handshake);
}

char *freya_http_ntlm_type1_value(FreyaNtlmHandshake *handshake,
                                  const char **error_out) {
    static const unsigned char version[8] = {
        6, 1, 0xB1, 0x1D, 0, 0, 0, 15};
    unsigned char *message =
        (unsigned char *)calloc(40, 1);
    char *value;
    memset(handshake, 0, sizeof *handshake);
    if (message == NULL) {
        *error_out = "out of memory";
        return NULL;
    }
    memcpy(message, "NTLMSSP\0", 8);
    ntlm_put32(message + 8, 1);
    ntlm_put32(message + 12, NTLM_CLIENT_FLAGS);
    /* Domain and workstation security buffers stay empty:
       the workstation name is never disclosed, and the
       domain travels in Type 3 where it is hashed. */
    ntlm_put_secbuf(message + 16, 0, 40);
    ntlm_put_secbuf(message + 24, 0, 40);
    memcpy(message + 32, version, 8);
    handshake->type1 = message;
    handshake->type1_length = 40;
    value = ntlm_auth_value(message, 40);
    if (value == NULL) {
        freya_http_ntlm_handshake_free(handshake);
        *error_out = "out of memory";
    }
    return value;
}

/* Finds one AV pair value in target information. Returns 1
   and the value range, 0 when absent, -1 when the pair
   list is malformed (truncated, or no end-of-list pair). */
static int ntlm_av_find(const unsigned char *info, size_t length,
                        unsigned wanted,
                        const unsigned char **value_out,
                        size_t *value_length_out) {
    size_t at = 0;
    for (;;) {
        unsigned id;
        size_t value_length;
        if (at + 4 > length) {
            return -1;
        }
        id = ntlm_get16(info + at);
        value_length = ntlm_get16(info + at + 2);
        at += 4;
        if (value_length > length - at) {
            return -1;
        }
        if (id == 0) {
            return 0;
        }
        if (id == wanted) {
            *value_out = info + at;
            *value_length_out = value_length;
            return 1;
        }
        at += value_length;
    }
}

unsigned char *freya_http_ntlm_type3_message(
    const char *username, const char *domain,
    const char *password, const unsigned char *type1,
    size_t type1_length, const unsigned char *type2,
    size_t type2_length, const unsigned char client_challenge[8],
    uint64_t timestamp_filetime, size_t *length_out,
    const char **error_out) {
    static const unsigned char version[8] = {
        6, 1, 0xB1, 0x1D, 0, 0, 0, 15};
    const unsigned char *target_info = NULL;
    size_t target_info_length = 0;
    const unsigned char *av_value = NULL;
    size_t av_length = 0;
    uint32_t server_flags;
    unsigned char server_challenge[8];
    unsigned char *password16 = NULL;
    size_t password16_length = 0;
    unsigned char *user16 = NULL;
    size_t user16_length = 0;
    unsigned char *domain16 = NULL;
    size_t domain16_length = 0;
    char *effective_domain = NULL;
    unsigned char nt_hash[16];
    unsigned char ntowfv2[16];
    unsigned char *blob = NULL;
    size_t blob_length = 0;
    unsigned char *target_info_out = NULL;
    size_t target_info_out_length = 0;
    unsigned char nt_proof[16];
    unsigned char lm_response[24];
    unsigned char session_base_key[16];
    unsigned char *message = NULL;
    size_t message_length = 0;
    size_t at;
    int av_status;
    int mic_wanted = 1;

    *length_out = 0;
    if (type2_length < 48 || memcmp(type2, "NTLMSSP\0", 8) != 0 ||
        ntlm_get32(type2 + 8) != 2) {
        *error_out = "proxy NTLM challenge is malformed";
        return NULL;
    }
    server_flags = ntlm_get32(type2 + 20);
    if ((server_flags & NTLM_FLAG_UNICODE) == 0 ||
        (server_flags & NTLM_FLAG_EXTENDED_SESSION_SECURITY) == 0 ||
        (server_flags & NTLM_FLAG_TARGET_INFO) == 0 ||
        !ntlm_secbuf_range(type2, type2_length, 40, &target_info,
                           &target_info_length) ||
        target_info_length == 0) {
        *error_out = "proxy NTLM challenge does not offer "
                     "NTLMv2; NTLMv1 is not supported";
        return NULL;
    }
    memcpy(server_challenge, type2 + 24, 8);
    /* The server timestamp, when offered, is the one the
       blob must carry; the caller's clock is only the
       fallback. */
    av_status = ntlm_av_find(target_info, target_info_length, 7,
                             &av_value, &av_length);
    if (av_status < 0) {
        *error_out = "proxy NTLM challenge is malformed";
        return NULL;
    }
    if (av_status == 1 && av_length == 8) {
        int i;
        timestamp_filetime = 0;
        for (i = 7; i >= 0; i--) {
            timestamp_filetime =
                (timestamp_filetime << 8) | av_value[i];
        }
    }
    /* Effective domain for the v2 hash: the caller's domain
       when named, else the server's NetBIOS domain, else
       its DNS domain, else empty (the UPN form). The domain
       field sent in Type 3 stays the caller's. */
    if (domain != NULL && domain[0] != '\0') {
        effective_domain = freya_http_dup_text(domain);
    } else {
        av_status = ntlm_av_find(target_info, target_info_length, 2,
                                 &av_value, &av_length);
        if (av_status == 0) {
            av_status = ntlm_av_find(target_info,
                                     target_info_length, 4,
                                     &av_value, &av_length);
        }
        if (av_status < 0) {
            *error_out = "proxy NTLM challenge is malformed";
            return NULL;
        }
        effective_domain =
            av_status == 1
                ? utf16le_to_utf8(av_value, av_length)
                : freya_http_dup_text("");
    }
    if (effective_domain == NULL) {
        *error_out = "out of memory";
        goto fail;
    }
    password16 = utf8_to_utf16le(password == NULL ? "" : password,
                                 &password16_length);
    user16 = utf8_to_utf16le(username, &user16_length);
    domain16 = utf8_to_utf16le(domain == NULL ? "" : domain,
                               &domain16_length);
    if (password16 == NULL || user16 == NULL || domain16 == NULL) {
        *error_out = "proxy credentials are not valid UTF-8";
        goto fail;
    }
    /* NT hash: MD4 of the UTF-16LE password, from
       LibTomCrypt. */
    {
        hash_state md4;
        md4_init(&md4);
        md4_process(&md4, password16,
                    (unsigned long)password16_length);
        md4_done(&md4, nt_hash);
    }
    mbedtls_platform_zeroize(password16, password16_length);
    {
        /* NTOWFv2 input: UTF-16LE of the upper-cased user
           name followed by the effective domain. Uppercase
           is ASCII: account names outside ASCII keep their
           case, which is the documented limit. */
        unsigned char *effective16 = NULL;
        size_t effective16_length = 0;
        unsigned char *material;
        size_t material_length;
        size_t i;
        effective16 = utf8_to_utf16le(effective_domain,
                                      &effective16_length);
        if (effective16 == NULL) {
            *error_out = "proxy NTLM challenge is malformed";
            goto fail;
        }
        material_length = user16_length + effective16_length;
        material = (unsigned char *)malloc(material_length + 1);
        if (material == NULL) {
            free(effective16);
            *error_out = "out of memory";
            goto fail;
        }
        memcpy(material, user16, user16_length);
        for (i = 0; i + 1 < user16_length; i += 2) {
            if (material[i + 1] == 0 && material[i] >= 'a' &&
                material[i] <= 'z') {
                material[i] =
                    (unsigned char)(material[i] - 'a' + 'A');
            }
        }
        memcpy(material + user16_length, effective16,
               effective16_length);
        free(effective16);
        if (!hmac_md5(nt_hash, 16, material, material_length,
                      ntowfv2)) {
            free(material);
            *error_out = "proxy NTLM computation failed";
            goto fail;
        }
        mbedtls_platform_zeroize(material, material_length);
        free(material);
    }
    mbedtls_platform_zeroize(nt_hash, sizeof nt_hash);
    /* Target information for the blob: the server's pairs,
       with the MIC flag set in MsvAvFlags (inserted when
       absent), end-of-list pair last. */
    {
        size_t in_at = 0;
        int flags_seen = 0;
        target_info_out = (unsigned char *)malloc(
            target_info_length + 8);
        if (target_info_out == NULL) {
            *error_out = "out of memory";
            goto fail;
        }
        for (;;) {
            unsigned id;
            size_t value_length;
            if (in_at + 4 > target_info_length) {
                *error_out = "proxy NTLM challenge is malformed";
                goto fail;
            }
            id = ntlm_get16(target_info + in_at);
            value_length = ntlm_get16(target_info + in_at + 2);
            if (value_length >
                target_info_length - in_at - 4) {
                *error_out = "proxy NTLM challenge is malformed";
                goto fail;
            }
            if (id == 0) {
                if (!flags_seen) {
                    ntlm_put16(target_info_out +
                                   target_info_out_length,
                               6);
                    ntlm_put16(target_info_out +
                                   target_info_out_length + 2,
                               4);
                    ntlm_put32(target_info_out +
                                   target_info_out_length + 4,
                               0x00000002u);
                    target_info_out_length += 8;
                }
                ntlm_put16(target_info_out +
                               target_info_out_length,
                           0);
                ntlm_put16(target_info_out +
                               target_info_out_length + 2,
                           0);
                target_info_out_length += 4;
                break;
            }
            memcpy(target_info_out + target_info_out_length,
                   target_info + in_at, 4 + value_length);
            if (id == 6 && value_length == 4) {
                uint32_t flags = ntlm_get32(
                    target_info_out + target_info_out_length + 4);
                ntlm_put32(target_info_out +
                               target_info_out_length + 4,
                           flags | 0x00000002u);
                flags_seen = 1;
            }
            target_info_out_length += 4 + value_length;
            in_at += 4 + value_length;
        }
    }
    /* Client challenge blob. */
    blob_length = 28 + target_info_out_length + 4;
    blob = (unsigned char *)calloc(blob_length, 1);
    if (blob == NULL) {
        *error_out = "out of memory";
        goto fail;
    }
    blob[0] = 1;
    blob[1] = 1;
    {
        int i;
        for (i = 0; i < 8; i++) {
            blob[8 + i] =
                (unsigned char)(timestamp_filetime >> (8 * i));
        }
    }
    memcpy(blob + 16, client_challenge, 8);
    memcpy(blob + 28, target_info_out, target_info_out_length);
    {
        unsigned char *material =
            (unsigned char *)malloc(8 + blob_length);
        if (material == NULL) {
            *error_out = "out of memory";
            goto fail;
        }
        memcpy(material, server_challenge, 8);
        memcpy(material + 8, blob, blob_length);
        if (!hmac_md5(ntowfv2, 16, material, 8 + blob_length,
                      nt_proof)) {
            free(material);
            *error_out = "proxy NTLM computation failed";
            goto fail;
        }
        free(material);
    }
    {
        unsigned char material[16];
        memcpy(material, server_challenge, 8);
        memcpy(material + 8, client_challenge, 8);
        if (!hmac_md5(ntowfv2, 16, material, 16, lm_response) ||
            !hmac_md5(ntowfv2, 16, nt_proof, 16,
                      session_base_key)) {
            *error_out = "proxy NTLM computation failed";
            goto fail;
        }
        memcpy(lm_response + 16, client_challenge, 8);
    }
    mbedtls_platform_zeroize(ntowfv2, sizeof ntowfv2);
    /* Type 3 message: 88-byte header with version and MIC,
       then LM response, NT response, domain, user. The
       workstation and encrypted session key stay empty:
       no workstation disclosure, no key exchange. */
    message_length = 88 + 24 + 16 + blob_length +
                     domain16_length + user16_length;
    if (message_length > 0xFFFFu) {
        *error_out = "proxy credentials are too long for NTLM";
        goto fail;
    }
    message = (unsigned char *)calloc(message_length, 1);
    if (message == NULL) {
        *error_out = "out of memory";
        goto fail;
    }
    memcpy(message, "NTLMSSP\0", 8);
    ntlm_put32(message + 8, 3);
    at = 88;
    ntlm_put_secbuf(message + 12, 24, at);
    memcpy(message + at, lm_response, 24);
    at += 24;
    ntlm_put_secbuf(message + 20, 16 + blob_length, at);
    memcpy(message + at, nt_proof, 16);
    memcpy(message + at + 16, blob, blob_length);
    at += 16 + blob_length;
    ntlm_put_secbuf(message + 28, domain16_length, at);
    memcpy(message + at, domain16, domain16_length);
    at += domain16_length;
    ntlm_put_secbuf(message + 36, user16_length, at);
    memcpy(message + at, user16, user16_length);
    at += user16_length;
    ntlm_put_secbuf(message + 44, 0, at);
    ntlm_put_secbuf(message + 52, 0, at);
    ntlm_put32(message + 60, NTLM_CLIENT_FLAGS);
    memcpy(message + 64, version, 8);
    /* MIC at offset 72, computed over the three messages
       with the MIC field zeroed, keyed by the session base
       key. */
    if (mic_wanted) {
        mbedtls_md_context_t ctx;
        const mbedtls_md_info_t *info =
            mbedtls_md_info_from_type(MBEDTLS_MD_MD5);
        int ok;
        mbedtls_md_init(&ctx);
        ok = mbedtls_md_setup(&ctx, info, 1) == 0 &&
             mbedtls_md_hmac_starts(&ctx, session_base_key, 16) ==
                 0 &&
             mbedtls_md_hmac_update(&ctx, type1, type1_length) ==
                 0 &&
             mbedtls_md_hmac_update(&ctx, type2, type2_length) ==
                 0 &&
             mbedtls_md_hmac_update(&ctx, message,
                                    message_length) == 0 &&
             mbedtls_md_hmac_finish(&ctx, message + 72) == 0;
        mbedtls_md_free(&ctx);
        if (!ok) {
            *error_out = "proxy NTLM computation failed";
            goto fail;
        }
    }
    mbedtls_platform_zeroize(session_base_key,
                             sizeof session_base_key);
    *length_out = message_length;
    free(password16);
    free(user16);
    free(domain16);
    free(effective_domain);
    free(blob);
    free(target_info_out);
    return message;
fail:
    if (password16 != NULL) {
        mbedtls_platform_zeroize(password16, password16_length);
    }
    free(password16);
    free(user16);
    free(domain16);
    free(effective_domain);
    free(blob);
    free(target_info_out);
    if (message != NULL) {
        mbedtls_platform_zeroize(message, message_length);
        free(message);
    }
    mbedtls_platform_zeroize(nt_hash, sizeof nt_hash);
    mbedtls_platform_zeroize(ntowfv2, sizeof ntowfv2);
    mbedtls_platform_zeroize(session_base_key,
                             sizeof session_base_key);
    return NULL;
}

char *freya_http_ntlm_type3_value(const ProxyChoice *choice,
                                  FreyaNtlmHandshake *handshake,
                                  const char *challenge,
                                  const char **error_out) {
    const char *token = challenge;
    unsigned char *type2 = NULL;
    size_t type2_length = 0;
    unsigned char *message = NULL;
    size_t message_length = 0;
    unsigned char client_challenge[8];
    uint64_t timestamp_filetime;
    const char *username = choice->username;
    const char *domain = "";
    char *domain_copy = NULL;
    char *value = NULL;
    if (username == NULL || handshake->type1 == NULL) {
        *error_out = "proxy authentication required (407)";
        return NULL;
    }
    if (!freya_http_range_equal_ci(token, 4, "NTLM") ||
        (token[4] != ' ' && token[4] != '\t')) {
        *error_out = "proxy authentication required (407)";
        return NULL;
    }
    token += 4;
    while (*token == ' ' || *token == '\t') {
        token++;
    }
    type2 = proxy_base64_decode(token, strlen(token), &type2_length);
    if (type2 == NULL) {
        *error_out = "proxy NTLM challenge is malformed";
        return NULL;
    }
    /* DOMAIN\user names the domain explicitly; a UPN
       (user@domain) keeps the whole name as the user and
       leaves the domain to the server target information. */
    {
        const char *slash = strchr(username, '\\');
        if (slash != NULL) {
            domain_copy = freya_http_copy_range(
                username, (size_t)(slash - username));
            if (domain_copy == NULL) {
                free(type2);
                *error_out = "out of memory";
                return NULL;
            }
            domain = domain_copy;
            username = slash + 1;
            if (username[0] == '\0') {
                free(domain_copy);
                free(type2);
                *error_out = "proxy_username must name a user "
                             "after the domain";
                return NULL;
            }
        }
    }
    {
        mbedtls_entropy_context entropy;
        mbedtls_entropy_init(&entropy);
        if (mbedtls_entropy_func(&entropy, client_challenge,
                                 sizeof client_challenge) != 0) {
            mbedtls_entropy_free(&entropy);
            free(domain_copy);
            free(type2);
            *error_out = "proxy NTLM nonce generation failed";
            return NULL;
        }
        mbedtls_entropy_free(&entropy);
    }
    timestamp_filetime =
        ((uint64_t)time(NULL) + 11644473600ull) * 10000000ull;
    message = freya_http_ntlm_type3_message(
        username, domain, choice->password, handshake->type1,
        handshake->type1_length, type2, type2_length,
        client_challenge, timestamp_filetime, &message_length,
        error_out);
    free(domain_copy);
    free(type2);
    if (message == NULL) {
        return NULL;
    }
    value = ntlm_auth_value(message, message_length);
    mbedtls_platform_zeroize(message, message_length);
    free(message);
    if (value == NULL) {
        *error_out = "out of memory";
    }
    return value;
}

