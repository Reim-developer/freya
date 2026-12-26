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


/* Digest proxy authentication (RFC 7616): challenge
 * parsing and the Authorization value. Proxy selection
 * lives in http_proxy.c. */

/* ---------------------------------------------------------------- */
/* Credentials: Digest (RFC 7616)                                   */

typedef struct {
    char *realm;
    char *nonce;
    char *qop;
    char *algorithm;
    char *opaque;
    int stale;
} DigestChallenge;

static void digest_challenge_free(DigestChallenge *challenge) {
    free(challenge->realm);
    free(challenge->nonce);
    free(challenge->qop);
    free(challenge->algorithm);
    free(challenge->opaque);
    memset(challenge, 0, sizeof *challenge);
}

static int digest_value_ok(const char *value) {
    size_t i;
    for (i = 0; value[i] != '\0'; i++) {
        unsigned char c = (unsigned char)value[i];
        if (c < ' ' || c == 0x7f) {
            return 0;
        }
    }
    return 1;
}

/* Parses one Digest challenge: "Digest" followed by
   comma-separated name=value pairs, values quoted or token.
   Unknown parameters are ignored, as RFC 7616 requires;
   malformed syntax and control bytes are rejected, so a
   hostile proxy cannot inject a second header through a
   realm or nonce echoed back in the response. */
static int parse_digest_challenge(const char *text,
                                  DigestChallenge *out) {
    const char *cursor = text;
    memset(out, 0, sizeof *out);
    if (!freya_http_range_equal_ci(cursor, 6, "Digest") ||
        (cursor[6] != ' ' && cursor[6] != '\t')) {
        return 0;
    }
    cursor += 6;
    for (;;) {
        const char *name;
        size_t name_length;
        char *value;
        while (*cursor == ' ' || *cursor == '\t' || *cursor == ',') {
            cursor++;
        }
        if (*cursor == '\0') {
            break;
        }
        name = cursor;
        while (*cursor != '\0' && *cursor != '=' &&
               *cursor != ' ' && *cursor != '\t') {
            cursor++;
        }
        name_length = (size_t)(cursor - name);
        while (*cursor == ' ' || *cursor == '\t') {
            cursor++;
        }
        if (name_length == 0 || *cursor != '=') {
            goto fail;
        }
        cursor++;
        while (*cursor == ' ' || *cursor == '\t') {
            cursor++;
        }
        if (*cursor == '"') {
            StrBuf buf;
            memset(&buf, 0, sizeof buf);
            cursor++;
            while (*cursor != '\0' && *cursor != '"') {
                if (*cursor == '\\' && cursor[1] != '\0') {
                    cursor++;
                }
                freya_http_buf_append(&buf, cursor, 1);
                cursor++;
            }
            if (*cursor != '"' || buf.failed) {
                free(buf.data);
                goto fail;
            }
            cursor++;
            value = buf.data == NULL ? freya_http_dup_text("")
                                     : buf.data;
        } else {
            const char *start = cursor;
            while (*cursor != '\0' && *cursor != ',' &&
                   *cursor != ' ' && *cursor != '\t') {
                cursor++;
            }
            value = freya_http_copy_range(
                start, (size_t)(cursor - start));
        }
        if (value == NULL || !digest_value_ok(value)) {
            free(value);
            goto fail;
        }
        if (freya_http_range_equal_ci(name, name_length, "realm")) {
            free(out->realm);
            out->realm = value;
        } else if (freya_http_range_equal_ci(name, name_length,
                                             "nonce")) {
            free(out->nonce);
            out->nonce = value;
        } else if (freya_http_range_equal_ci(name, name_length,
                                             "qop")) {
            free(out->qop);
            out->qop = value;
        } else if (freya_http_range_equal_ci(name, name_length,
                                             "algorithm")) {
            free(out->algorithm);
            out->algorithm = value;
        } else if (freya_http_range_equal_ci(name, name_length,
                                             "opaque")) {
            free(out->opaque);
            out->opaque = value;
        } else if (freya_http_range_equal_ci(name, name_length,
                                             "stale")) {
            out->stale =
                freya_http_text_equal_ci(value, "true");
            free(value);
        } else {
            free(value);
        }
    }
    return out->realm != NULL && out->nonce != NULL;
fail:
    digest_challenge_free(out);
    return 0;
}

static void hash_hex(mbedtls_md_type_t type, const char *text,
                     char *out) {
    unsigned char digest[32];
    size_t length = mbedtls_md_get_size(
        mbedtls_md_info_from_type(type));
    size_t i;
    mbedtls_md(mbedtls_md_info_from_type(type),
               (const unsigned char *)text, strlen(text), digest);
    for (i = 0; i < length; i++) {
        snprintf(out + i * 2, 3, "%02x", digest[i]);
    }
    out[length * 2] = '\0';
}

static void buf_append_quoted(StrBuf *buf, const char *value) {
    size_t i;
    freya_http_buf_append_text(buf, "\"");
    for (i = 0; value[i] != '\0'; i++) {
        if (value[i] == '"' || value[i] == '\\') {
            freya_http_buf_append_text(buf, "\\");
        }
        freya_http_buf_append(buf, value + i, 1);
    }
    freya_http_buf_append_text(buf, "\"");
}

char *freya_http_digest_auth_value(const ProxyChoice *choice,
                                   const char *method,
                                   const char *uri,
                                   const char *challenge_text,
                                   int *stale_out,
                                   const char **error_out) {
    DigestChallenge challenge;
    mbedtls_md_type_t md_type;
    const char *algorithm_name;
    int sess;
    int use_qop = 0;
    char ha1[65];
    char ha2[65];
    char response[65];
    char cnonce[17];
    StrBuf buf;
    StrBuf material;
    *stale_out = 0;
    if (choice->username == NULL) {
        *error_out = "proxy authentication required (407)";
        return NULL;
    }
    if (!parse_digest_challenge(challenge_text, &challenge)) {
        /* A Basic-only challenge after Basic was already sent
           means the credentials were rejected; name the 407,
           not the challenge shape. */
        *error_out =
            freya_http_range_equal_ci(challenge_text, 6, "Digest")
                ? "proxy Digest challenge is malformed"
                : "proxy authentication required (407)";
        return NULL;
    }
    *stale_out = challenge.stale;
    if (challenge.algorithm == NULL ||
        freya_http_text_equal_ci(challenge.algorithm, "MD5")) {
        md_type = MBEDTLS_MD_MD5;
        algorithm_name = "MD5";
        sess = 0;
    } else if (freya_http_text_equal_ci(challenge.algorithm,
                                        "MD5-sess")) {
        md_type = MBEDTLS_MD_MD5;
        algorithm_name = "MD5-sess";
        sess = 1;
    } else if (freya_http_text_equal_ci(challenge.algorithm,
                                        "SHA-256")) {
        md_type = MBEDTLS_MD_SHA256;
        algorithm_name = "SHA-256";
        sess = 0;
    } else if (freya_http_text_equal_ci(challenge.algorithm,
                                        "SHA-256-sess")) {
        md_type = MBEDTLS_MD_SHA256;
        algorithm_name = "SHA-256-sess";
        sess = 1;
    } else {
        digest_challenge_free(&challenge);
        *error_out = "proxy Digest algorithm is not supported";
        return NULL;
    }
    if (challenge.qop != NULL) {
        /* qop is a comma-separated list; only "auth" is
           answered. auth-integer would hash the body, which a
           CONNECT hop does not have. */
        const char *cursor = challenge.qop;
        for (;;) {
            const char *start;
            while (*cursor == ' ' || *cursor == '\t' ||
                   *cursor == ',') {
                cursor++;
            }
            if (*cursor == '\0') {
                break;
            }
            start = cursor;
            while (*cursor != '\0' && *cursor != ',' &&
                   *cursor != ' ' && *cursor != '\t') {
                cursor++;
            }
            if (freya_http_range_equal_ci(
                    start, (size_t)(cursor - start), "auth")) {
                use_qop = 1;
            }
        }
        if (!use_qop) {
            digest_challenge_free(&challenge);
            *error_out = "proxy Digest qop is not supported";
            return NULL;
        }
    }
    {
        unsigned char random_bytes[8];
        mbedtls_entropy_context entropy;
        size_t i;
        mbedtls_entropy_init(&entropy);
        if (mbedtls_entropy_func(&entropy, random_bytes,
                                 sizeof random_bytes) != 0) {
            mbedtls_entropy_free(&entropy);
            digest_challenge_free(&challenge);
            *error_out = "proxy Digest nonce generation failed";
            return NULL;
        }
        mbedtls_entropy_free(&entropy);
        for (i = 0; i < sizeof random_bytes; i++) {
            snprintf(cnonce + i * 2, 3, "%02x", random_bytes[i]);
        }
        cnonce[16] = '\0';
    }
    memset(&material, 0, sizeof material);
    freya_http_buf_append_text(&material, choice->username);
    freya_http_buf_append_text(&material, ":");
    freya_http_buf_append_text(&material, challenge.realm);
    freya_http_buf_append_text(&material, ":");
    freya_http_buf_append_text(&material, choice->password == NULL
                                              ? ""
                                              : choice->password);
    if (material.failed) {
        free(material.data);
        digest_challenge_free(&challenge);
        *error_out = "out of memory";
        return NULL;
    }
    hash_hex(md_type, material.data, ha1);
    free(material.data);
    if (sess) {
        memset(&material, 0, sizeof material);
        freya_http_buf_append_text(&material, ha1);
        freya_http_buf_append_text(&material, ":");
        freya_http_buf_append_text(&material, challenge.nonce);
        freya_http_buf_append_text(&material, ":");
        freya_http_buf_append_text(&material, cnonce);
        if (material.failed) {
            free(material.data);
            digest_challenge_free(&challenge);
            *error_out = "out of memory";
            return NULL;
        }
        hash_hex(md_type, material.data, ha1);
        free(material.data);
    }
    memset(&material, 0, sizeof material);
    freya_http_buf_append_text(&material, method);
    freya_http_buf_append_text(&material, ":");
    freya_http_buf_append_text(&material, uri);
    if (material.failed) {
        free(material.data);
        digest_challenge_free(&challenge);
        *error_out = "out of memory";
        return NULL;
    }
    hash_hex(md_type, material.data, ha2);
    free(material.data);
    memset(&material, 0, sizeof material);
    freya_http_buf_append_text(&material, ha1);
    freya_http_buf_append_text(&material, ":");
    freya_http_buf_append_text(&material, challenge.nonce);
    freya_http_buf_append_text(&material, ":");
    if (use_qop) {
        freya_http_buf_append_text(&material, "00000001:");
        freya_http_buf_append_text(&material, cnonce);
        freya_http_buf_append_text(&material, ":auth:");
    }
    freya_http_buf_append_text(&material, ha2);
    if (material.failed) {
        free(material.data);
        digest_challenge_free(&challenge);
        *error_out = "out of memory";
        return NULL;
    }
    hash_hex(md_type, material.data, response);
    free(material.data);

    memset(&buf, 0, sizeof buf);
    freya_http_buf_append_text(&buf, "Digest username=");
    buf_append_quoted(&buf, choice->username);
    freya_http_buf_append_text(&buf, ", realm=");
    buf_append_quoted(&buf, challenge.realm);
    freya_http_buf_append_text(&buf, ", nonce=");
    buf_append_quoted(&buf, challenge.nonce);
    freya_http_buf_append_text(&buf, ", uri=");
    buf_append_quoted(&buf, uri);
    freya_http_buf_append_text(&buf, ", response=");
    buf_append_quoted(&buf, response);
    freya_http_buf_append_text(&buf, ", algorithm=");
    freya_http_buf_append_text(&buf, algorithm_name);
    if (use_qop) {
        freya_http_buf_append_text(&buf, ", qop=auth, nc=00000001, "
                                         "cnonce=");
        buf_append_quoted(&buf, cnonce);
    }
    if (challenge.opaque != NULL) {
        freya_http_buf_append_text(&buf, ", opaque=");
        buf_append_quoted(&buf, challenge.opaque);
    }
    digest_challenge_free(&challenge);
    if (buf.failed) {
        free(buf.data);
        *error_out = "out of memory";
        return NULL;
    }
    return buf.data;
}

