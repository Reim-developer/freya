#define _POSIX_C_SOURCE 200809L

#include "net/http_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
char *freya_http_proxy_base64_encode(const char *data, size_t length) {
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
    encoded = freya_http_proxy_base64_encode(plain.data, plain.length);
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
int freya_http_freya_http_parse_ipv4(const char *text, size_t length,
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
int freya_http_freya_http_parse_ipv6(const char *text, size_t length,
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
                !freya_http_parse_ipv4(text + group_start, length - group_start,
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
            !freya_http_parse_ipv6(entry + 1,
                        (size_t)(close_bracket - entry - 1),
                        entry_bytes) ||
            !freya_http_parse_ipv6(host, strlen(host), host_bytes)) {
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
        if (freya_http_parse_ipv4(entry, (size_t)(slash - entry), network) &&
            freya_http_parse_ipv4(host, strlen(host), target)) {
            return parse_prefix(slash + 1, end, 32, &prefix) &&
                   cidr_matches(network, target, prefix);
        }
        if (freya_http_parse_ipv6(entry, (size_t)(slash - entry), network) &&
            freya_http_parse_ipv6(host, strlen(host), target)) {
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
        if (freya_http_parse_ipv4(entry, entry_length, octets)) {
            unsigned char host_octets[4];
            return freya_http_parse_ipv4(host, host_length, host_octets) &&
                   memcmp(octets, host_octets, 4) == 0;
        }
        if (memchr(entry, ':', entry_length) != NULL) {
            return freya_http_parse_ipv6(entry, entry_length, entry_bytes) &&
                   freya_http_parse_ipv6(host, host_length, host_bytes) &&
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

