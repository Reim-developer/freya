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
   this file is message construction around library
   primitives, and the wire codec (base64, UTF-16
   transcoding, HMAC-MD5) lives in http_ntlm_codec.c. Key exchange is
   not offered, so no RC4 session-key wrapping is needed,
   and signing/sealing are not offered: the proxy
   connection itself is the security boundary, exactly as
   with Basic and Digest over a plain proxy. */

#include <stdint.h>
#include <time.h>

#include "mbedtls/platform_util.h"
#include "tomcrypt.h"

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
    freya_ntlm_put32(message + 8, 1);
    freya_ntlm_put32(message + 12, NTLM_CLIENT_FLAGS);
    /* Domain and workstation security buffers stay empty:
       the workstation name is never disclosed, and the
       domain travels in Type 3 where it is hashed. */
    freya_ntlm_put_secbuf(message + 16, 0, 40);
    freya_ntlm_put_secbuf(message + 24, 0, 40);
    memcpy(message + 32, version, 8);
    handshake->type1 = message;
    handshake->type1_length = 40;
    value = freya_ntlm_auth_value(message, 40);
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
        id = freya_ntlm_get16(info + at);
        value_length = freya_ntlm_get16(info + at + 2);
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
        freya_ntlm_get32(type2 + 8) != 2) {
        *error_out = "proxy NTLM challenge is malformed";
        return NULL;
    }
    server_flags = freya_ntlm_get32(type2 + 20);
    if ((server_flags & NTLM_FLAG_UNICODE) == 0 ||
        (server_flags & NTLM_FLAG_EXTENDED_SESSION_SECURITY) == 0 ||
        (server_flags & NTLM_FLAG_TARGET_INFO) == 0 ||
        !freya_ntlm_secbuf_range(type2, type2_length, 40, &target_info,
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
                ? freya_ntlm_utf16le_to_utf8(av_value, av_length)
                : freya_http_dup_text("");
    }
    if (effective_domain == NULL) {
        *error_out = "out of memory";
        goto fail;
    }
    password16 = freya_ntlm_utf8_to_utf16le(password == NULL ? "" : password,
                                 &password16_length);
    user16 = freya_ntlm_utf8_to_utf16le(username, &user16_length);
    domain16 = freya_ntlm_utf8_to_utf16le(domain == NULL ? "" : domain,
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
        effective16 = freya_ntlm_utf8_to_utf16le(effective_domain,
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
        if (!freya_ntlm_hmac_md5(nt_hash, 16, material, material_length,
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
            id = freya_ntlm_get16(target_info + in_at);
            value_length = freya_ntlm_get16(target_info + in_at + 2);
            if (value_length >
                target_info_length - in_at - 4) {
                *error_out = "proxy NTLM challenge is malformed";
                goto fail;
            }
            if (id == 0) {
                if (!flags_seen) {
                    freya_ntlm_put16(target_info_out +
                                   target_info_out_length,
                               6);
                    freya_ntlm_put16(target_info_out +
                                   target_info_out_length + 2,
                               4);
                    freya_ntlm_put32(target_info_out +
                                   target_info_out_length + 4,
                               0x00000002u);
                    target_info_out_length += 8;
                }
                freya_ntlm_put16(target_info_out +
                               target_info_out_length,
                           0);
                freya_ntlm_put16(target_info_out +
                               target_info_out_length + 2,
                           0);
                target_info_out_length += 4;
                break;
            }
            memcpy(target_info_out + target_info_out_length,
                   target_info + in_at, 4 + value_length);
            if (id == 6 && value_length == 4) {
                uint32_t flags = freya_ntlm_get32(
                    target_info_out + target_info_out_length + 4);
                freya_ntlm_put32(target_info_out +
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
        if (!freya_ntlm_hmac_md5(ntowfv2, 16, material, 8 + blob_length,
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
        if (!freya_ntlm_hmac_md5(ntowfv2, 16, material, 16, lm_response) ||
            !freya_ntlm_hmac_md5(ntowfv2, 16, nt_proof, 16,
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
    freya_ntlm_put32(message + 8, 3);
    at = 88;
    freya_ntlm_put_secbuf(message + 12, 24, at);
    memcpy(message + at, lm_response, 24);
    at += 24;
    freya_ntlm_put_secbuf(message + 20, 16 + blob_length, at);
    memcpy(message + at, nt_proof, 16);
    memcpy(message + at + 16, blob, blob_length);
    at += 16 + blob_length;
    freya_ntlm_put_secbuf(message + 28, domain16_length, at);
    memcpy(message + at, domain16, domain16_length);
    at += domain16_length;
    freya_ntlm_put_secbuf(message + 36, user16_length, at);
    memcpy(message + at, user16, user16_length);
    at += user16_length;
    freya_ntlm_put_secbuf(message + 44, 0, at);
    freya_ntlm_put_secbuf(message + 52, 0, at);
    freya_ntlm_put32(message + 60, NTLM_CLIENT_FLAGS);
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
    type2 = freya_ntlm_base64_decode(token, strlen(token), &type2_length);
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
    value = freya_ntlm_auth_value(message, message_length);
    mbedtls_platform_zeroize(message, message_length);
    free(message);
    if (value == NULL) {
        *error_out = "out of memory";
    }
    return value;
}

