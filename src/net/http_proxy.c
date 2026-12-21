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

void freya_http_proxy_choice_free(ProxyChoice *choice) {
    freya_http_url_free(&choice->proxy);
    free(choice->username);
    free(choice->password);
    free(choice->basic_value);
    memset(choice, 0, sizeof *choice);
}

/* ---------------------------------------------------------------- */
/* Credentials: Basic                                               */

/* Base64 for the Basic credential. This is an encoding, not
   cryptography; the C standard library has no base64 and the
   mbedTLS base64 module is not part of the linked config, so
   the encoder lives here with its alphabet in one place. */
static char *proxy_base64_encode(const char *data, size_t length) {
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
        "0123456789+/";
    size_t out_length = ((length + 2) / 3) * 4;
    char *out = (char *)malloc(out_length + 1);
    size_t i;
    size_t at = 0;
    if (out == NULL) {
        return NULL;
    }
    for (i = 0; i < length; i += 3) {
        size_t remaining = length - i;
        unsigned triple = (unsigned)(unsigned char)data[i] << 16;
        if (remaining > 1) {
            triple |= (unsigned)(unsigned char)data[i + 1] << 8;
        }
        if (remaining > 2) {
            triple |= (unsigned)(unsigned char)data[i + 2];
        }
        out[at++] = alphabet[(triple >> 18) & 63];
        out[at++] = alphabet[(triple >> 12) & 63];
        out[at++] = remaining > 1 ? alphabet[(triple >> 6) & 63]
                                  : '=';
        out[at++] = remaining > 2 ? alphabet[triple & 63] : '=';
    }
    out[at] = '\0';
    return out;
}

char *freya_http_proxy_auth_value(const FreyaHttpRequest *request,
                                  const char **error_out) {
    StrBuf plain;
    char *encoded;
    char *value;
    size_t i;
    if (request->proxy_username == NULL ||
        request->proxy_username[0] == '\0') {
        if (request->proxy_password != NULL &&
            request->proxy_password[0] != '\0') {
            *error_out = "proxy_password requires proxy_username";
            return NULL;
        }
        return NULL;
    }
    for (i = 0; request->proxy_username[i] != '\0'; i++) {
        unsigned char c = (unsigned char)request->proxy_username[i];
        if (c == ':' || c < ' ' || c == 0x7f) {
            *error_out = "proxy_username must not contain ':' or "
                         "control bytes";
            return NULL;
        }
    }
    if (request->proxy_password != NULL) {
        for (i = 0; request->proxy_password[i] != '\0'; i++) {
            unsigned char c =
                (unsigned char)request->proxy_password[i];
            if (c < ' ' || c == 0x7f) {
                *error_out = "proxy_password must not contain "
                             "control bytes";
                return NULL;
            }
        }
    }
    memset(&plain, 0, sizeof plain);
    freya_http_buf_append_text(&plain, request->proxy_username);
    freya_http_buf_append_text(&plain, ":");
    freya_http_buf_append_text(&plain, request->proxy_password == NULL
                                           ? ""
                                           : request->proxy_password);
    if (plain.failed) {
        free(plain.data);
        *error_out = "out of memory";
        return NULL;
    }
    encoded = proxy_base64_encode(plain.data, plain.length);
    free(plain.data);
    if (encoded == NULL) {
        *error_out = "out of memory";
        return NULL;
    }
    value = (char *)malloc(strlen(encoded) + 7);
    if (value == NULL) {
        free(encoded);
        *error_out = "out of memory";
        return NULL;
    }
    snprintf(value, strlen(encoded) + 7, "Basic %s", encoded);
    free(encoded);
    return value;
}

/* ---------------------------------------------------------------- */
/* Proxy address parsing                                            */

/* Parses a proxy address: a URL whose scheme names the wire
   protocol (http, https, socks5, socks5h), or bare host:port
   when allow_bare is set (the environment convention, plain
   HTTP). Userinfo is rejected: credentials are explicit
   fields. A missing port means 8080 for http, 443 for https,
   and 1080 for SOCKS. A path other than "/" is rejected
   rather than ignored. */
int freya_http_parse_proxy(const char *text, int allow_bare,
                           FreyaProxyKind *kind_out, FreyaUrl *out,
                           const char **error_out) {
    static const struct {
        const char *scheme;
        FreyaProxyKind kind;
        int default_port;
    } schemes[] = {
        {"http://", FREYA_PROXY_HTTP, 8080},
        {"https://", FREYA_PROXY_HTTPS, 443},
        {"socks5h://", FREYA_PROXY_SOCKS5H, 1080},
        {"socks5://", FREYA_PROXY_SOCKS5, 1080},
    };
    char *with_scheme = NULL;
    const char *url_text = text;
    size_t i;
    *kind_out = FREYA_PROXY_NONE;
    memset(out, 0, sizeof *out);
    for (i = 0; i < sizeof schemes / sizeof schemes[0]; i++) {
        size_t length = strlen(schemes[i].scheme);
        if (strlen(text) >= length &&
            freya_http_range_equal_ci(text, length,
                                      schemes[i].scheme)) {
            *kind_out = schemes[i].kind;
            break;
        }
    }
    if (*kind_out == FREYA_PROXY_NONE) {
        if (strstr(text, "://") != NULL || !allow_bare) {
            *error_out = "proxy_url must start with http://, "
                         "https://, socks5://, or socks5h://";
            return 0;
        }
        *kind_out = FREYA_PROXY_HTTP;
        with_scheme = (char *)malloc(strlen(text) + 8);
        if (with_scheme == NULL) {
            *error_out = "out of memory";
            return 0;
        }
        snprintf(with_scheme, strlen(text) + 8, "http://%s", text);
        url_text = with_scheme;
    } else if (*kind_out == FREYA_PROXY_SOCKS5 ||
               *kind_out == FREYA_PROXY_SOCKS5H) {
        /* parse_url only knows http/https; rewrite the scheme
           so host, port, and path validation is shared. The
           authority that follows is identical in shape. */
        const char *authority = strstr(text, "://") + 3;
        with_scheme = (char *)malloc(strlen(authority) + 8);
        if (with_scheme == NULL) {
            *error_out = "out of memory";
            return 0;
        }
        snprintf(with_scheme, strlen(authority) + 8, "http://%s",
                 authority);
        url_text = with_scheme;
    }
    if (!freya_http_parse_url(url_text, out, error_out)) {
        free(with_scheme);
        if (strcmp(*error_out, "URL userinfo is not supported") ==
            0) {
            *error_out = "proxy credentials must be passed "
                         "explicitly, not in the proxy URL";
        }
        *kind_out = FREYA_PROXY_NONE;
        return 0;
    }
    free(with_scheme);
    if (strcmp(out->path, "/") != 0) {
        freya_http_url_free(out);
        *kind_out = FREYA_PROXY_NONE;
        *error_out = "proxy_url must not contain a path or query";
        return 0;
    }
    if (!out->port_explicit) {
        for (i = 0; i < sizeof schemes / sizeof schemes[0]; i++) {
            if (schemes[i].kind == *kind_out) {
                out->port = schemes[i].default_port;
            }
        }
    }
    return 1;
}

/* ---------------------------------------------------------------- */
/* IP literals and NO_PROXY                                         */

/* Parses dotted IPv4 into four octets. Returns 0 when text
   is not exactly that shape. */
static int parse_ipv4(const char *text, size_t length,
                      unsigned char octets[4]) {
    size_t at = 0;
    int part;
    for (part = 0; part < 4; part++) {
        unsigned value = 0;
        int digits = 0;
        while (at < length && isdigit((unsigned char)text[at])) {
            value = value * 10 + (unsigned)(text[at] - '0');
            if (value > 255) {
                return 0;
            }
            at++;
            digits++;
        }
        if (digits == 0 || digits > 3) {
            return 0;
        }
        octets[part] = (unsigned char)value;
        if (part < 3) {
            if (at >= length || text[at] != '.') {
                return 0;
            }
            at++;
        }
    }
    return at == length;
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/* Parses an IPv6 literal into 16 bytes, including "::"
   compression and an embedded IPv4 tail. A zone identifier
   ("%eth0") is not part of the address and is rejected, so
   a scoped entry never silently matches an unscoped host. */
static int parse_ipv6(const char *text, size_t length,
                      unsigned char bytes[16]) {
    unsigned groups[8];
    size_t at = 0;
    int count = 0;
    int compress_at = -1;
    memset(groups, 0, sizeof groups);
    memset(bytes, 0, 16);
    if (length == 0) {
        return 0;
    }
    if (text[0] == ':') {
        if (length < 2 || text[1] != ':') {
            return 0;
        }
        compress_at = 0;
        at = 2;
        if (at == length) {
            return 1; /* "::" */
        }
    }
    while (at < length) {
        size_t group_start = at;
        unsigned value = 0;
        int digits = 0;
        if (count == 8) {
            return 0;
        }
        while (at < length && hex_digit(text[at]) >= 0) {
            value = value * 16 + (unsigned)hex_digit(text[at]);
            if (value > 0xFFFF) {
                return 0;
            }
            at++;
            digits++;
        }
        if (digits == 0) {
            return 0;
        }
        if (at < length && text[at] == '.') {
            /* Embedded IPv4 tail fills the last two groups. */
            unsigned char octets[4];
            if (count > 6 ||
                !parse_ipv4(text + group_start, length - group_start,
                            octets)) {
                return 0;
            }
            groups[count++] =
                ((unsigned)octets[0] << 8) | octets[1];
            groups[count++] =
                ((unsigned)octets[2] << 8) | octets[3];
            at = length;
            break;
        }
        groups[count++] = value;
        if (at == length) {
            break;
        }
        if (text[at] != ':') {
            return 0;
        }
        at++;
        if (at < length && text[at] == ':') {
            if (compress_at >= 0) {
                return 0;
            }
            compress_at = count;
            at++;
            if (at == length) {
                break;
            }
        } else if (at == length) {
            return 0; /* trailing single colon */
        }
    }
    if (compress_at < 0) {
        if (count != 8) {
            return 0;
        }
    } else {
        int tail = count - compress_at;
        int i;
        if (count >= 8) {
            return 0;
        }
        for (i = 0; i < tail; i++) {
            groups[8 - tail + i] = groups[compress_at + i];
        }
        for (i = compress_at; i < 8 - tail; i++) {
            groups[i] = 0;
        }
    }
    {
        int i;
        for (i = 0; i < 8; i++) {
            bytes[i * 2] = (unsigned char)(groups[i] >> 8);
            bytes[i * 2 + 1] = (unsigned char)groups[i];
        }
    }
    return 1;
}

/* CIDR match for one family: network and target are the
   family's address bytes, prefix is 0..32 or 0..128. */
static int cidr_matches(const unsigned char *network,
                        const unsigned char *target, long prefix) {
    size_t whole = (size_t)prefix / 8;
    int bits = (int)(prefix % 8);
    if (whole > 0 && memcmp(network, target, whole) != 0) {
        return 0;
    }
    if (bits == 0) {
        return 1;
    }
    {
        unsigned char mask =
            (unsigned char)(0xFFu << (8 - bits));
        return (network[whole] & mask) == (target[whole] & mask);
    }
}

static int parse_prefix(const char *digits, const char *end,
                        long maximum, long *out) {
    long value = 0;
    if (digits == end) {
        return 0;
    }
    for (; digits < end; digits++) {
        if (!isdigit((unsigned char)*digits)) {
            return 0;
        }
        value = value * 10 + (*digits - '0');
        if (value > maximum) {
            return 0;
        }
    }
    *out = value;
    return 1;
}

/* One NO_PROXY entry against a target host and port. Rules,
   matching the curl and Go conventions: matching is
   case-insensitive; "*" matches everything; a domain entry,
   with or without a leading dot, matches the host itself and
   any subdomain; an IP literal entry matches only itself
   (by address, so "::1" matches "0:0::1"); an IPv4 or IPv6
   CIDR entry matches hosts inside the range; and an entry
   with ":port" matches only that port. IPv6 entries may be
   bracketed, with the port or prefix after the bracket. */
static int no_proxy_entry_matches(const char *entry, size_t length,
                                  const char *host, int port) {
    const char *end = entry + length;
    const char *slash;
    if (length == 1 && entry[0] == '*') {
        return 1;
    }
    /* A bracketed IPv6 entry loses its brackets; what follows
       is ":port", "/prefix", or nothing. */
    if (entry[0] == '[') {
        const char *close_bracket =
            (const char *)memchr(entry, ']', length);
        unsigned char entry_bytes[16];
        unsigned char host_bytes[16];
        if (close_bracket == NULL ||
            !parse_ipv6(entry + 1,
                        (size_t)(close_bracket - entry - 1),
                        entry_bytes) ||
            !parse_ipv6(host, strlen(host), host_bytes)) {
            return 0;
        }
        if (close_bracket + 1 == end) {
            return memcmp(entry_bytes, host_bytes, 16) == 0;
        }
        if (close_bracket[1] == '/') {
            long prefix;
            return parse_prefix(close_bracket + 2, end, 128,
                                &prefix) &&
                   cidr_matches(entry_bytes, host_bytes, prefix);
        }
        if (close_bracket[1] == ':') {
            long entry_port;
            return parse_prefix(close_bracket + 2, end, 65535,
                                &entry_port) &&
                   entry_port == port &&
                   memcmp(entry_bytes, host_bytes, 16) == 0;
        }
        return 0;
    }
    slash = (const char *)memchr(entry, '/', length);
    if (slash != NULL) {
        long prefix;
        unsigned char network[16];
        unsigned char target[16];
        if (parse_ipv4(entry, (size_t)(slash - entry), network) &&
            parse_ipv4(host, strlen(host), target)) {
            return parse_prefix(slash + 1, end, 32, &prefix) &&
                   cidr_matches(network, target, prefix);
        }
        if (parse_ipv6(entry, (size_t)(slash - entry), network) &&
            parse_ipv6(host, strlen(host), target)) {
            return parse_prefix(slash + 1, end, 128, &prefix) &&
                   cidr_matches(network, target, prefix);
        }
        return 0;
    }
    {
        size_t host_length = strlen(host);
        size_t entry_length = length;
        unsigned char octets[4];
        unsigned char entry_bytes[16];
        unsigned char host_bytes[16];
        const char *colon =
            (const char *)memchr(entry, ':', length);
        const char *second =
            colon == NULL
                ? NULL
                : (const char *)memchr(
                      colon + 1, ':',
                      length - (size_t)(colon + 1 - entry));
        if (colon != NULL && second == NULL) {
            long entry_port;
            if (!parse_prefix(colon + 1, end, 65535, &entry_port) ||
                entry_port != port) {
                return 0;
            }
            entry_length = (size_t)(colon - entry);
        }
        if (entry_length > 0 && entry[0] == '.') {
            entry++;
            entry_length--;
        }
        if (entry_length == 0) {
            return 0;
        }
        /* IP literals match by address, never by suffix. */
        if (parse_ipv4(entry, entry_length, octets)) {
            unsigned char host_octets[4];
            return parse_ipv4(host, host_length, host_octets) &&
                   memcmp(octets, host_octets, 4) == 0;
        }
        if (memchr(entry, ':', entry_length) != NULL) {
            return parse_ipv6(entry, entry_length, entry_bytes) &&
                   parse_ipv6(host, host_length, host_bytes) &&
                   memcmp(entry_bytes, host_bytes, 16) == 0;
        }
        if (freya_http_range_equal_ci(entry, entry_length, host)) {
            return 1;
        }
        if (host_length <= entry_length ||
            host[host_length - entry_length - 1] != '.') {
            return 0;
        }
        {
            const char *suffix = host + host_length - entry_length;
            size_t i;
            for (i = 0; i < entry_length; i++) {
                if (tolower((unsigned char)suffix[i]) !=
                    tolower((unsigned char)entry[i])) {
                    return 0;
                }
            }
            return 1;
        }
    }
}

static int no_proxy_matches(const char *list, const char *host,
                            int port) {
    const char *cursor = list;
    while (*cursor != '\0') {
        const char *start;
        const char *end;
        while (*cursor == ',' || *cursor == ' ' || *cursor == '\t') {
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
        end = cursor;
        if (no_proxy_entry_matches(start, (size_t)(end - start),
                                   host, port)) {
            return 1;
        }
    }
    return 0;
}

static const char *env_first_set(const char *upper,
                                 const char *lower) {
    const char *value = getenv(upper);
    if (value != NULL && value[0] != '\0') {
        return value;
    }
    value = getenv(lower);
    if (value != NULL && value[0] != '\0') {
        return value;
    }
    return NULL;
}

/* SOCKS5 username/password authentication (RFC 1929)
   carries each credential in one length byte. */
static int credentials_fit_socks(const ProxyChoice *choice,
                                 const char **error_out) {
    if (choice->kind != FREYA_PROXY_SOCKS5 &&
        choice->kind != FREYA_PROXY_SOCKS5H) {
        return 1;
    }
    if (choice->allow_ntlm) {
        *error_out = "allow_ntlm_proxy_auth requires an http:// "
                     "or https:// proxy";
        return 0;
    }
    if (choice->username != NULL && strlen(choice->username) > 255) {
        *error_out = "proxy_username is too long for SOCKS5";
        return 0;
    }
    if (choice->password != NULL && strlen(choice->password) > 255) {
        *error_out = "proxy_password is too long for SOCKS5";
        return 0;
    }
    return 1;
}

/* Chooses the proxy for one hop. An explicit proxy_url wins
   over the environment and is never bypassed by NO_PROXY:
   naming a proxy is the instruction. The environment is read
   only under use_env_proxy, per hop, because a redirect can
   change the scheme and host the variables apply to. The
   scheme-specific variable wins over ALL_PROXY, matching the
   curl convention. */
int freya_http_choose_proxy(const FreyaHttpRequest *request,
                            const FreyaUrl *target, ProxyChoice *out,
                            const char **error_out) {
    memset(out, 0, sizeof *out);
    out->allow_ntlm = request->allow_ntlm_proxy_auth;
    out->basic_value =
        freya_http_proxy_auth_value(request, error_out);
    if (*error_out != NULL) {
        return 0;
    }
    if (request->proxy_username != NULL &&
        request->proxy_username[0] != '\0') {
        out->username = freya_http_dup_text(request->proxy_username);
        if (request->proxy_password != NULL &&
            request->proxy_password[0] != '\0') {
            out->password =
                freya_http_dup_text(request->proxy_password);
        }
        if (out->username == NULL ||
            (request->proxy_password != NULL &&
             request->proxy_password[0] != '\0' &&
             out->password == NULL)) {
            freya_http_proxy_choice_free(out);
            *error_out = "out of memory";
            return 0;
        }
    }
    if (request->proxy_url != NULL &&
        request->proxy_url[0] != '\0') {
        if (!freya_http_parse_proxy(request->proxy_url, 0, &out->kind,
                                    &out->proxy, error_out) ||
            !credentials_fit_socks(out, error_out)) {
            freya_http_proxy_choice_free(out);
            return 0;
        }
        return 1;
    }
    if (!request->use_env_proxy) {
        freya_http_proxy_choice_free(out);
        return 1;
    }
    {
        const char *no_proxy = env_first_set("NO_PROXY", "no_proxy");
        const char *value;
        if (no_proxy != NULL &&
            no_proxy_matches(no_proxy, target->host, target->port)) {
            freya_http_proxy_choice_free(out);
            return 1;
        }
        value = target->is_https
                    ? env_first_set("HTTPS_PROXY", "https_proxy")
                    : env_first_set("HTTP_PROXY", "http_proxy");
        if (value == NULL) {
            value = env_first_set("ALL_PROXY", "all_proxy");
        }
        if (value == NULL) {
            freya_http_proxy_choice_free(out);
            return 1;
        }
        if (!freya_http_parse_proxy(value, 1, &out->kind, &out->proxy,
                                    error_out) ||
            !credentials_fit_socks(out, error_out)) {
            freya_http_proxy_choice_free(out);
            return 0;
        }
        return 1;
    }
}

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
           answered. auth-int would hash the body, which a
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
    char *encoded = proxy_base64_encode((const char *)message, length);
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

/* ---------------------------------------------------------------- */
/* SOCKS5 (RFC 1928, RFC 1929)                                      */

static int conn_recv_exact(Conn *conn, unsigned char *data,
                           size_t length) {
    size_t got = 0;
    while (got < length) {
        int chunk = freya_http_conn_recv(
            conn, (char *)data + got, length - got);
        if (chunk <= 0) {
            return 0;
        }
        got += (size_t)chunk;
    }
    return 1;
}

int freya_http_socks5_connect(Conn *conn, const FreyaUrl *target,
                              const ProxyChoice *choice,
                              char **error_out) {
    unsigned char greeting[3];
    unsigned char reply[4];
    unsigned char request[4 + 1 + 255 + 2];
    size_t request_length;
    int want_auth = choice->username != NULL;
    /* Offer exactly one method: username/password when
       credentials were given, no-auth otherwise. Offering
       both would let the proxy silently downgrade an
       authenticated request to an unauthenticated one. */
    greeting[0] = 5;
    greeting[1] = 1;
    greeting[2] = want_auth ? 2 : 0;
    if (!freya_http_conn_send_all(conn, (const char *)greeting, 3) ||
        !conn_recv_exact(conn, reply, 2)) {
        *error_out = freya_http_dup_error("SOCKS5 proxy handshake "
                                          "failed");
        return 0;
    }
    if (reply[0] != 5) {
        *error_out = freya_http_dup_error("proxy is not SOCKS5");
        return 0;
    }
    if (reply[1] != greeting[2]) {
        *error_out = freya_http_dup_error(
            reply[1] == 0xFF
                ? (want_auth ? "SOCKS5 proxy rejected "
                               "username/password authentication"
                             : "SOCKS5 proxy requires "
                               "authentication; pass proxy_username "
                               "and proxy_password")
                : "SOCKS5 proxy selected an authentication "
                  "method that was not offered");
        return 0;
    }
    if (want_auth) {
        unsigned char auth[1 + 1 + 255 + 1 + 255];
        size_t user_length = strlen(choice->username);
        size_t pass_length = choice->password == NULL
                                 ? 0
                                 : strlen(choice->password);
        size_t at = 0;
        auth[at++] = 1;
        auth[at++] = (unsigned char)user_length;
        memcpy(auth + at, choice->username, user_length);
        at += user_length;
        auth[at++] = (unsigned char)pass_length;
        if (pass_length > 0) {
            memcpy(auth + at, choice->password, pass_length);
            at += pass_length;
        }
        if (!freya_http_conn_send_all(conn, (const char *)auth, at) ||
            !conn_recv_exact(conn, reply, 2)) {
            *error_out = freya_http_dup_error(
                "SOCKS5 proxy authentication failed");
            return 0;
        }
        if (reply[0] != 1 || reply[1] != 0) {
            *error_out = freya_http_dup_error(
                "SOCKS5 proxy authentication failed");
            return 0;
        }
    }
    request[0] = 5;
    request[1] = 1; /* CONNECT */
    request[2] = 0;
    {
        unsigned char octets[4];
        unsigned char bytes[16];
        if (parse_ipv4(target->host, strlen(target->host), octets)) {
            request[3] = 1;
            memcpy(request + 4, octets, 4);
            request_length = 8;
        } else if (parse_ipv6(target->host, strlen(target->host),
                              bytes)) {
            request[3] = 4;
            memcpy(request + 4, bytes, 16);
            request_length = 20;
        } else if (choice->kind == FREYA_PROXY_SOCKS5H) {
            size_t host_length = strlen(target->host);
            if (host_length > 255) {
                *error_out = freya_http_dup_error(
                    "host name is too long for SOCKS5 remote DNS");
                return 0;
            }
            request[3] = 3;
            request[4] = (unsigned char)host_length;
            memcpy(request + 5, target->host, host_length);
            request_length = 5 + host_length;
        } else {
            /* socks5:// is the explicit local-DNS choice: the
               name is resolved here and only the address
               crosses to the proxy. */
            unsigned char addr[16];
            int is_ipv6 = 0;
            const char *resolve_error = NULL;
            int resolve_timed_out = 0;
            if (!freya_net_resolve_timeout(
                    target->host, addr, &is_ipv6,
                    conn->timing.connect_timeout_ms,
                    conn->timing.deadline_ms, &resolve_error,
                    &resolve_timed_out)) {
                StrBuf message;
                memset(&message, 0, sizeof message);
                freya_http_buf_append_text(
                    &message, "SOCKS5 local DNS resolution failed: ");
                freya_http_buf_append_text(&message, resolve_error);
                *error_out = message.failed
                                 ? freya_http_dup_error(
                                       "out of memory")
                                 : message.data;
                return 0;
            }
            if (is_ipv6) {
                request[3] = 4;
                memcpy(request + 4, addr, 16);
                request_length = 20;
            } else {
                request[3] = 1;
                memcpy(request + 4, addr, 4);
                request_length = 8;
            }
        }
    }
    request[request_length++] =
        (unsigned char)((target->port >> 8) & 0xFF);
    request[request_length++] =
        (unsigned char)(target->port & 0xFF);
    if (!freya_http_conn_send_all(conn, (const char *)request,
                                  request_length) ||
        !conn_recv_exact(conn, reply, 4)) {
        *error_out = freya_http_dup_error("SOCKS5 proxy CONNECT "
                                          "failed");
        return 0;
    }
    if (reply[0] != 5) {
        *error_out = freya_http_dup_error("proxy is not SOCKS5");
        return 0;
    }
    if (reply[1] != 0) {
        static const char *const reasons[] = {
            "general SOCKS server failure",
            "connection not allowed by ruleset",
            "network unreachable",
            "host unreachable",
            "connection refused",
            "TTL expired",
            "command not supported",
            "address type not supported",
        };
        StrBuf message;
        memset(&message, 0, sizeof message);
        freya_http_buf_append_text(&message,
                                   "SOCKS5 proxy CONNECT failed: ");
        if (reply[1] >= 1 && reply[1] <= 8) {
            freya_http_buf_append_text(&message,
                                       reasons[reply[1] - 1]);
        } else {
            freya_http_buf_append_text(&message, "reply code ");
            freya_http_buf_append_int(&message, reply[1]);
        }
        *error_out = message.failed
                         ? freya_http_dup_error("out of memory")
                         : message.data;
        return 0;
    }
    /* Bound address and port: read and discard exactly, so
       the tunnel stream starts at the next byte. */
    {
        unsigned char bound[1 + 255 + 2];
        size_t bound_length;
        if (reply[3] == 1) {
            bound_length = 4 + 2;
        } else if (reply[3] == 4) {
            bound_length = 16 + 2;
        } else if (reply[3] == 3) {
            if (!conn_recv_exact(conn, bound, 1)) {
                *error_out = freya_http_dup_error(
                    "SOCKS5 proxy CONNECT failed");
                return 0;
            }
            bound_length = bound[0] + 2;
            if (!conn_recv_exact(conn, bound, bound_length)) {
                *error_out = freya_http_dup_error(
                    "SOCKS5 proxy CONNECT failed");
                return 0;
            }
            return 1;
        } else {
            *error_out = freya_http_dup_error(
                "SOCKS5 proxy reply has an unknown address type");
            return 0;
        }
        if (!conn_recv_exact(conn, bound, bound_length)) {
            *error_out = freya_http_dup_error(
                "SOCKS5 proxy CONNECT failed");
            return 0;
        }
    }
    return 1;
}
