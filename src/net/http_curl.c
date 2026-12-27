#define _POSIX_C_SOURCE 200809L

#include "net/http_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincrypt.h>
#endif

#include "curl/curl.h"

#if defined(_MSC_VER)
/* mbedTLS PSA headers use a zero-sized array member, which
   MSVC reports as C4200 under /W4; the warning is in the
   third-party header, not in this file. */
#pragma warning(push)
#pragma warning(disable : 4200)
#endif
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/pk.h"
#include "mbedtls/x509_crt.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

/* The libcurl wrapper. libcurl owns HTTP transfer
 * semantics end to end: HTTP/1.1 and HTTP/2 framing,
 * redirect following and method rewriting, the cookie
 * engine, proxy tunnels and SOCKS5, proxy authentication
 * (Basic, Digest, NTLMv2 under the explicit opt-in),
 * NO_PROXY matching, content-encoding decoding over zlib
 * and brotli, URL parsing, and TLS through the mbedTLS
 * backend (selected in .bazelrc, so the client shares one
 * TLS stack with the std/tls server). None of it is
 * hand-rolled, and there is no parallel fallback path.
 *
 * Freya owns the API shape and the explicit policy, mapped
 * to libcurl options here: the redirect budget and the
 * https-downgrade rule, which proxy (if any) is named and
 * whether the environment may name one, the cookie jar
 * opt-in and its entry format, the accepted content
 * codings, CA policy, timeouts, response caps, and error
 * mapping into the established vocabulary.
 *
 * A prepared transfer runs on the multi interface either
 * synchronously in the calling thread (the sync surface,
 * polling the multi handle so read inactivity and the
 * total deadline are enforced at millisecond precision,
 * not by curl's coarse low-speed window) or asynchronously
 * on the VM reactor's multi handle through the socket and
 * timer callbacks in http_internal.h, where cancellation
 * removes the easy handle for real. Both drives share the
 * prepare and finish paths, so policy, caps, and error
 * mapping cannot drift between them. */

#define FREYA_HTTP_MAX_RESPONSE_HEADERS 1024u
#define FREYA_HTTP_MAX_INTERIM_RESPONSES 16

static FreyaNetLock curl_init_lock = FREYA_NET_LOCK_INIT;
static int curl_ready = 0;
static int curl_failed = 0;

static int ensure_curl(void) {
    int ready;
    freya_net_lock(&curl_init_lock);
    if (!curl_ready && !curl_failed) {
        /* Pin the backend so one TLS stack serves every
           platform and PEM client certificates and CA blobs
           behave identically everywhere. A backend that
           cannot be selected is a setup failure, never a
           silent switch to another TLS stack. */
        if (curl_global_sslset(CURLSSLBACKEND_MBEDTLS, NULL,
                               NULL) != CURLSSLSET_OK) {
            curl_failed = 1;
        } else if (curl_global_init(CURL_GLOBAL_DEFAULT) ==
                   CURLE_OK) {
            curl_ready = 1;
        } else {
            curl_failed = 1;
        }
    }
    ready = curl_ready;
    freya_net_unlock(&curl_init_lock);
    return ready;
}


/* Trust roots, in the order the client has always used: an
   explicit CA bundle in PEM form, the file named by
   SSL_CERT_FILE, then the platform root store. Exactly one
   of blob/file is set on success. On Windows the ROOT store
   is rendered to a PEM blob for the mbedTLS backend; on
   other platforms the first readable candidate bundle is
   named. Loading failure is an error, never a fallback to
   unverified TLS. */
typedef struct {
    char *blob; /* malloc'd PEM, or NULL */
    const char *file; /* borrowed path, or NULL */
} TrustRoots;

static void trust_roots_free(TrustRoots *roots) {
    free(roots->blob);
    roots->blob = NULL;
    roots->file = NULL;
}

static int load_trust_roots(const char *ca_pem, TrustRoots *roots,
                            char **error_out) {
    const char *cert_file;
    memset(roots, 0, sizeof *roots);
    if (ca_pem != NULL && ca_pem[0] != '\0') {
        roots->blob = freya_http_dup_text(ca_pem);
        if (roots->blob == NULL) {
            *error_out = freya_http_dup_error("out of memory");
            return 0;
        }
        return 1;
    }
    cert_file = getenv("SSL_CERT_FILE");
    if (cert_file != NULL && cert_file[0] != '\0') {
        roots->file = cert_file;
        return 1;
    }
#if defined(_WIN32)
    {
        HCERTSTORE store = CertOpenSystemStoreW(0, L"ROOT");
        PCCERT_CONTEXT context = NULL;
        StrBuf pem;
        int loaded = 0;
        if (store == NULL) {
            /* No platform roots: proceed with none.
               Verification stays on, so the handshake
               rejects every certificate instead of trusting
               it, and a proxy refusal or timeout still
               surfaces as itself. */
            return 1;
        }
        memset(&pem, 0, sizeof pem);
        while ((context = CertEnumCertificatesInStore(
                    store, context)) != NULL) {
            /* CryptBinaryToString renders one certificate
               as PEM; the encoding is the platform API's,
               not hand-rolled. */
            DWORD encoded_length = 0;
            char *encoded;
            if (!CryptBinaryToStringA(
                    context->pbCertEncoded,
                    context->cbCertEncoded,
                    CRYPT_STRING_BASE64HEADER, NULL,
                    &encoded_length) ||
                encoded_length == 0) {
                pem.failed = 1;
                break;
            }
            encoded = (char *)malloc(encoded_length);
            if (encoded == NULL ||
                !CryptBinaryToStringA(
                    context->pbCertEncoded,
                    context->cbCertEncoded,
                    CRYPT_STRING_BASE64HEADER, encoded,
                    &encoded_length)) {
                free(encoded);
                pem.failed = 1;
                break;
            }
            freya_http_buf_append(&pem, encoded,
                                  strlen(encoded));
            free(encoded);
            loaded++;
        }
        CertCloseStore(store, 0);
        if (pem.failed) {
            free(pem.data);
            *error_out = freya_http_dup_error("out of memory");
            return 0;
        }
        if (loaded == 0) {
            free(pem.data);
            return 1;
        }
        roots->blob = pem.data;
        return 1;
    }
#else
    {
        static const char *const candidates[] = {
            "/etc/ssl/certs/ca-certificates.crt", /* Debian, Ubuntu */
            "/etc/pki/tls/certs/ca-bundle.crt",   /* Fedora, RHEL */
            "/etc/ssl/cert.pem", /* macOS, OpenBSD, FreeBSD */
            "/etc/pki/tls/cert.pem",
            "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",
            "/usr/local/share/certs/ca-root-nss.crt", /* FreeBSD */
            "/usr/local/etc/ssl/cert.pem", /* FreeBSD ports */
            "/usr/local/etc/openssl@3/cert.pem", /* Homebrew */
            "/opt/homebrew/etc/ca-certificates/cert.pem",
        };
        size_t i;
        for (i = 0; i < sizeof candidates / sizeof candidates[0];
             i++) {
            FILE *probe = fopen(candidates[i], "rb");
            if (probe != NULL) {
                fclose(probe);
                roots->file = candidates[i];
                return 1;
            }
        }
        /* No platform bundle installed (a bare FreeBSD VM
           has none): proceed with no roots. Verification
           stays on, so the handshake rejects every
           certificate instead of trusting it, and a proxy
           refusal or timeout still surfaces as itself
           instead of a roots error before any socket. */
        (void)error_out;
        return 1;
    }
#endif
}

static void apply_trust_roots(CURL *curl, const TrustRoots *roots,
                              int proxy) {
    if (roots->blob != NULL) {
        struct curl_blob blob;
        blob.data = roots->blob;
        blob.len = strlen(roots->blob);
        blob.flags = CURL_BLOB_COPY;
        (void)curl_easy_setopt(
            curl,
            proxy ? CURLOPT_PROXY_CAINFO_BLOB : CURLOPT_CAINFO_BLOB,
            &blob);
    } else if (roots->file != NULL) {
        (void)curl_easy_setopt(
            curl, proxy ? CURLOPT_PROXY_CAINFO : CURLOPT_CAINFO,
            roots->file);
    }
}

/* ---------------------------------------------------------------- */
/* URL and proxy validation, through libcurl's URL parser            */

static int text_has_whitespace_or_control(const char *text) {
    size_t i;
    for (i = 0; text[i] != '\0'; i++) {
        unsigned char c = (unsigned char)text[i];
        if (c <= ' ' || c == 0x7f) {
            return 1;
        }
    }
    return 0;
}

int freya_http_check_url(const char *text, int *is_https_out,
                         char **host_out, int *port_out,
                         const char **error_out) {
    CURLU *url;
    char *host = NULL;
    char *port_text = NULL;
    char *user = NULL;
    CURLUcode code;
    *is_https_out = 0;
    *host_out = NULL;
    *port_out = 0;
    *error_out = NULL;
    if (text == NULL ||
        !((strlen(text) >= 7 &&
           freya_http_range_equal_ci(text, 7, "http://")) ||
          (strlen(text) >= 8 &&
           freya_http_range_equal_ci(text, 8, "https://")))) {
        *error_out = "URL must start with http:// or https://";
        return 0;
    }
    *is_https_out =
        freya_http_range_equal_ci(text, 8, "https://");
    if (text_has_whitespace_or_control(text)) {
        *error_out = "URL contains whitespace or control bytes";
        return 0;
    }
    if (!ensure_curl()) {
        *error_out = "https setup failed";
        return 0;
    }
    url = curl_url();
    if (url == NULL) {
        *error_out = "out of memory";
        return 0;
    }
    code = curl_url_set(url, CURLUPART_URL, text, 0);
    if (code == CURLUE_OK) {
        if (curl_url_get(url, CURLUPART_USER, &user, 0) ==
                CURLUE_OK &&
            user != NULL && user[0] != '\0') {
            *error_out = "URL userinfo is not supported";
        } else if (curl_url_get(url, CURLUPART_HOST, &host, 0) !=
                       CURLUE_OK ||
                   host == NULL || host[0] == '\0') {
            *error_out = "URL has no host";
        }
    } else if (code == CURLUE_BAD_PORT_NUMBER) {
        *error_out = "URL port is out of range";
    } else if (code == CURLUE_NO_HOST ||
               code == CURLUE_MALFORMED_INPUT) {
        /* Distinguish the established messages where the
           shape is unambiguous; libcurl owns the parse. */
        const char *authority = strstr(text, "://");
        authority = authority == NULL ? text : authority + 3;
        if (authority[0] == '\0' || authority[0] == '/' ||
            authority[0] == '?' || authority[0] == '#') {
            *error_out = "URL has no host";
        } else if (strchr(authority, '@') != NULL &&
                   strchr(authority, '@') <
                       authority + strcspn(authority, "/?#")) {
            *error_out = "URL userinfo is not supported";
        } else if (authority[0] == '[') {
            *error_out = "URL has a malformed IPv6 host";
        } else {
            *error_out = "URL is malformed";
        }
    } else {
        *error_out = "URL is malformed";
    }
    if (*error_out == NULL) {
        *port_out = *is_https_out ? 443 : 80;
        if (curl_url_get(url, CURLUPART_PORT, &port_text, 0) ==
                CURLUE_OK &&
            port_text != NULL && port_text[0] != '\0') {
            long port = strtol(port_text, NULL, 10);
            if (port < 1 || port > 65535) {
                *error_out = "URL port is out of range";
            } else {
                *port_out = (int)port;
            }
        }
    }
    curl_free(user);
    curl_free(port_text);
    curl_url_cleanup(url);
    if (*error_out != NULL) {
        curl_free(host);
        return 0;
    }
    *host_out = freya_http_dup_text(host);
    curl_free(host);
    if (*host_out == NULL) {
        *error_out = "out of memory";
        return 0;
    }
    return 1;
}

/* The proxy named by policy for one transfer. kind is a
   CURLPROXY_* value or -1 for a direct connection; text is
   the normalized proxy URL libcurl is given (default port
   filled in, because the policy defaults are 8080 for
   http, 443 for https, and 1080 for SOCKS, not libcurl's
   single default); no_proxy is the NO_PROXY value libcurl
   matches against, only for an environment-selected proxy:
   an explicit proxy_url is never bypassed. */
typedef struct {
    int kind;
    int is_https;
    char *text;
    const char *no_proxy;
} ProxyChoice;

static void proxy_choice_free(ProxyChoice *choice) {
    free(choice->text);
    memset(choice, 0, sizeof *choice);
    choice->kind = -1;
}

static int check_proxy_text(const char *text, int allow_bare,
                            ProxyChoice *choice,
                            const char **error_out) {
    static const struct {
        const char *scheme;
        int kind;
        int default_port;
    } schemes[] = {
        {"http://", CURLPROXY_HTTP, 8080},
        {"https://", CURLPROXY_HTTPS, 443},
        {"socks5h://", CURLPROXY_SOCKS5_HOSTNAME, 1080},
        {"socks5://", CURLPROXY_SOCKS5, 1080},
    };
    const char *url_text = text;
    char *with_scheme = NULL;
    CURLU *url = NULL;
    char *host = NULL;
    char *port_text = NULL;
    char *path = NULL;
    char *query = NULL;
    char *user = NULL;
    size_t i;
    int matched = 0;
    memset(choice, 0, sizeof *choice);
    choice->kind = -1;
    *error_out = NULL;
    if (text_has_whitespace_or_control(text)) {
        *error_out = "proxy_url contains whitespace or "
                     "control bytes";
        return 0;
    }
    for (i = 0; i < sizeof schemes / sizeof schemes[0]; i++) {
        size_t length = strlen(schemes[i].scheme);
        if (strlen(text) >= length &&
            freya_http_range_equal_ci(text, length,
                                      schemes[i].scheme)) {
            choice->kind = schemes[i].kind;
            choice->is_https =
                schemes[i].kind == CURLPROXY_HTTPS;
            matched = 1;
            break;
        }
    }
    if (!matched) {
        if (strstr(text, "://") != NULL || !allow_bare) {
            *error_out = "proxy_url must start with http://, "
                         "https://, socks5://, or socks5h://";
            return 0;
        }
        choice->kind = CURLPROXY_HTTP;
        with_scheme = (char *)malloc(strlen(text) + 8);
        if (with_scheme == NULL) {
            *error_out = "out of memory";
            return 0;
        }
        snprintf(with_scheme, strlen(text) + 8, "http://%s",
                 text);
        url_text = with_scheme;
    }
    if (!ensure_curl()) {
        *error_out = "https setup failed";
        goto fail;
    }
    url = curl_url();
    if (url == NULL) {
        *error_out = "out of memory";
        goto fail;
    }
    /* libcurl's URL parser does not know the socks schemes;
       parse the authority under http, which has the same
       shape, and keep the named scheme for the transfer. */
    if (choice->kind == CURLPROXY_SOCKS5 ||
        choice->kind == CURLPROXY_SOCKS5_HOSTNAME) {
        const char *authority = strstr(url_text, "://") + 3;
        char *rewritten =
            (char *)malloc(strlen(authority) + 8);
        if (rewritten == NULL) {
            *error_out = "out of memory";
            goto fail;
        }
        snprintf(rewritten, strlen(authority) + 8, "http://%s",
                 authority);
        free(with_scheme);
        with_scheme = rewritten;
        url_text = with_scheme;
    }
    if (curl_url_set(url, CURLUPART_URL, url_text, 0) !=
        CURLUE_OK) {
        *error_out = "proxy_url is malformed";
        goto fail;
    }
    if (curl_url_get(url, CURLUPART_USER, &user, 0) ==
            CURLUE_OK &&
        user != NULL && user[0] != '\0') {
        *error_out = "proxy credentials must be passed "
                     "explicitly, not in the proxy URL";
        goto fail;
    }
    if (curl_url_get(url, CURLUPART_HOST, &host, 0) !=
            CURLUE_OK ||
        host == NULL || host[0] == '\0') {
        *error_out = "proxy_url has no host";
        goto fail;
    }
    (void)curl_url_get(url, CURLUPART_PATH, &path, 0);
    (void)curl_url_get(url, CURLUPART_QUERY, &query, 0);
    if ((path != NULL && path[0] != '\0' &&
         strcmp(path, "/") != 0) ||
        (query != NULL && query[0] != '\0')) {
        *error_out = "proxy_url must not contain a path or "
                     "query";
        goto fail;
    }
    (void)curl_url_get(url, CURLUPART_PORT, &port_text, 0);
    {
        StrBuf buf;
        const char *scheme =
            choice->kind == CURLPROXY_HTTPS ? "https"
            : choice->kind == CURLPROXY_SOCKS5 ? "socks5"
            : choice->kind == CURLPROXY_SOCKS5_HOSTNAME
                ? "socks5h"
                : "http";
        int default_port = 8080;
        memset(&buf, 0, sizeof buf);
        for (i = 0; i < sizeof schemes / sizeof schemes[0];
             i++) {
            if (schemes[i].kind == choice->kind) {
                default_port = schemes[i].default_port;
            }
        }
        freya_http_buf_append_text(&buf, scheme);
        freya_http_buf_append_text(&buf, "://");
        if (strchr(host, ':') != NULL) {
            freya_http_buf_append_text(&buf, "[");
            freya_http_buf_append_text(&buf, host);
            freya_http_buf_append_text(&buf, "]");
        } else {
            freya_http_buf_append_text(&buf, host);
        }
        freya_http_buf_append_text(&buf, ":");
        if (port_text != NULL && port_text[0] != '\0') {
            freya_http_buf_append_text(&buf, port_text);
        } else {
            freya_http_buf_append_integer(&buf, default_port);
        }
        if (buf.failed) {
            free(buf.data);
            *error_out = "out of memory";
            goto fail;
        }
        choice->text = buf.data;
    }
    curl_free(host);
    curl_free(port_text);
    curl_free(path);
    curl_free(query);
    curl_free(user);
    curl_url_cleanup(url);
    free(with_scheme);
    return 1;
fail:
    curl_free(host);
    curl_free(port_text);
    curl_free(path);
    curl_free(query);
    curl_free(user);
    if (url != NULL) {
        curl_url_cleanup(url);
    }
    free(with_scheme);
    proxy_choice_free(choice);
    return 0;
}

int freya_http_check_proxy(const char *text, int allow_bare,
                           int *kind_out,
                           int *is_https_proxy_out,
                           const char **error_out) {
    ProxyChoice choice;
    if (!check_proxy_text(text, allow_bare, &choice,
                          error_out)) {
        return 0;
    }
    *kind_out = choice.kind;
    *is_https_proxy_out = choice.is_https;
    proxy_choice_free(&choice);
    return 1;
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

/* Chooses the proxy policy names: an explicit proxy_url
   wins over the environment and is never bypassed; the
   environment is read only under use_env_proxy, the
   scheme-specific variable before ALL_PROXY, uppercase
   first, empty treated as unset. NO_PROXY matching itself
   is libcurl's, per hop, through CURLOPT_NOPROXY. */
static int choose_proxy(const FreyaHttpRequest *request,
                        int target_is_https, ProxyChoice *choice,
                        const char **error_out) {
    memset(choice, 0, sizeof *choice);
    choice->kind = -1;
    *error_out = NULL;
    if (request->proxy_url != NULL &&
        request->proxy_url[0] != '\0') {
        return check_proxy_text(request->proxy_url, 0, choice,
                                error_out);
    }
    if (!request->use_env_proxy) {
        return 1;
    }
    {
        const char *value =
            target_is_https
                ? env_first_set("HTTPS_PROXY", "https_proxy")
                : env_first_set("HTTP_PROXY", "http_proxy");
        if (value == NULL) {
            value = env_first_set("ALL_PROXY", "all_proxy");
        }
        if (value == NULL) {
            return 1;
        }
        if (!check_proxy_text(value, 1, choice, error_out)) {
            return 0;
        }
        choice->no_proxy = env_first_set("NO_PROXY", "no_proxy");
        return 1;
    }
}

/* ---------------------------------------------------------------- */
/* Transfer state and callbacks                                     */

/* Headers are reset at every status line, so interim 1xx
   responses, redirect hops, and a CONNECT response never
   leak into the final response headers; duplicates and
   wire order are preserved, values trimmed. The body
   callback enforces the response cap on the decoded body
   libcurl delivers. */
struct FreyaHttpMulti {
    CURLM *multi;
    FreyaHttpSocketFn socket_fn;
    FreyaHttpTimerFn timer_fn;
    void *context;
    FreyaHttpTransfer *transfers; /* added, not yet removed */
};

struct FreyaHttpTransfer {
    CURL *curl;
    FreyaHttpMulti *multi; /* NULL when not added */
    FreyaHttpTransfer *next_in_multi;
    const FreyaHttpRequest *request; /* borrowed until free */
    HttpTiming timing;
    ProxyChoice proxy;
    struct curl_slist *header_list;
    TrustRoots roots;
    int have_roots;
    char *host;
    int port;
    char *accepted_encoding; /* owned copy */
    char error_buffer[CURL_ERROR_SIZE];
    CURLcode code;
    int done;
    int connected_seen;
    int timed_out_kind; /* 1 read inactivity, 2 total */
    int dns_phase;
    int64_t started_ms;
    FreyaHttpResult result;
    StrBuf body;
    int status;
    int interim_count;
    int header_overflow;
    int body_overflow;
    int allow_https_downgrade;
    int current_https;
    char *policy_error;
    char *content_encoding;
    const char *upload_data;
    size_t upload_length;
    size_t upload_sent;
    int64_t last_activity_ms;
    curl_off_t last_downloaded;
    curl_off_t last_uploaded;
};

static void transfer_clear_headers(FreyaHttpTransfer *transfer) {
    size_t i;
    for (i = 0; i < transfer->result.header_count; i++) {
        free(transfer->result.headers[i]);
    }
    free(transfer->result.headers);
    transfer->result.headers = NULL;
    transfer->result.header_count = 0;
    free(transfer->content_encoding);
    transfer->content_encoding = NULL;
}

/* Redirect policy libcurl cannot name as an option: an
   https hop must not redirect to plain http unless the
   caller opted in, and a redirect to a non-http(s) scheme
   is rejected. libcurl resolves and follows the Location;
   this only refuses the two shapes policy forbids, from
   the header libcurl is already delivering. */
static void check_redirect_location(FreyaHttpTransfer *transfer,
                                    const char *value,
                                    size_t length) {
    /* The current scheme is tracked from the initial URL
       and each absolute Location, never queried from
       libcurl inside the header callback: getinfo during a
       callback is not a documented re-entrant call, and it
       crashed the Windows build and hung FreeBSD. Relative
       and scheme-relative Locations keep the scheme. */
    if (transfer->policy_error != NULL || length == 0) {
        return;
    }
    if (length >= 7 &&
        freya_http_range_equal_ci(value, 7, "http://")) {
        if (transfer->current_https &&
            !transfer->allow_https_downgrade) {
            transfer->policy_error = freya_http_dup_error(
                "redirect from https to http is rejected; "
                "pass allow_https_downgrade to opt in");
            return;
        }
        transfer->current_https = 0;
        return;
    }
    if (length >= 8 &&
        freya_http_range_equal_ci(value, 8, "https://")) {
        transfer->current_https = 1;
        return;
    }
    {
        /* An absolute URI with another scheme: a colon
           before any '/', '?', or '#'. Relative and
           scheme-relative values keep the current scheme
           inside libcurl. */
        size_t i;
        for (i = 0; i < length; i++) {
            if (value[i] == ':') {
                if (i > 0) {
                    transfer->policy_error =
                        freya_http_dup_error(
                            "redirect to a non-http(s) URL "
                            "is rejected");
                }
                return;
            }
            if (value[i] == '/' || value[i] == '?' ||
                value[i] == '#') {
                return;
            }
        }
    }
}

static size_t header_callback(char *data, size_t size,
                              size_t count, void *context) {
    FreyaHttpTransfer *transfer = (FreyaHttpTransfer *)context;
    size_t length = size * count;
    const char *line = data;
    size_t line_length = length;
    transfer->last_activity_ms = freya_net_now_ms();
    while (line_length > 0 &&
           (line[line_length - 1] == '\r' ||
            line[line_length - 1] == '\n')) {
        line_length--;
    }
    if (line_length >= 5 && memcmp(line, "HTTP/", 5) == 0) {
        const char *space =
            (const char *)memchr(line, ' ', line_length);
        int status = 0;
        if (space != NULL &&
            (size_t)(space - line) + 3 < line_length &&
            isdigit((unsigned char)space[1]) &&
            isdigit((unsigned char)space[2]) &&
            isdigit((unsigned char)space[3])) {
            status = (space[1] - '0') * 100 +
                     (space[2] - '0') * 10 + (space[3] - '0');
        }
        if (status >= 100 && status < 200 && status != 101) {
            transfer->interim_count++;
            if (transfer->interim_count >
                FREYA_HTTP_MAX_INTERIM_RESPONSES) {
                transfer->policy_error = freya_http_dup_error(
                    "too many interim responses");
                return 0;
            }
        }
        transfer->status = status;
        transfer_clear_headers(transfer);
        return length;
    }
    if (line_length == 0) {
        return length;
    }
    {
        const char *colon =
            (const char *)memchr(line, ':', line_length);
        const char *value;
        const char *value_end;
        char *rendered;
        char **grown;
        if (colon == NULL || colon == line) {
            return length;
        }
        if (transfer->result.header_count >=
            FREYA_HTTP_MAX_RESPONSE_HEADERS) {
            transfer->header_overflow = 1;
            return 0;
        }
        value = colon + 1;
        value_end = line + line_length;
        while (value < value_end &&
               (*value == ' ' || *value == '\t')) {
            value++;
        }
        while (value_end > value &&
               (value_end[-1] == ' ' || value_end[-1] == '\t')) {
            value_end--;
        }
        rendered = (char *)malloc((size_t)(colon - line) + 2 +
                                  (size_t)(value_end - value) +
                                  1);
        if (rendered == NULL) {
            transfer->header_overflow = 1;
            return 0;
        }
        memcpy(rendered, line, (size_t)(colon - line));
        rendered[colon - line] = ':';
        rendered[colon - line + 1] = ' ';
        memcpy(rendered + (colon - line) + 2, value,
               (size_t)(value_end - value));
        rendered[(colon - line) + 2 + (value_end - value)] =
            '\0';
        grown = (char **)realloc(
            transfer->result.headers,
            (transfer->result.header_count + 1) * sizeof *grown);
        if (grown == NULL) {
            free(rendered);
            transfer->header_overflow = 1;
            return 0;
        }
        transfer->result.headers = grown;
        transfer->result.headers[transfer->result.header_count++] =
            rendered;
        if (freya_http_range_equal_ci(
                line, (size_t)(colon - line), "location") &&
            (transfer->status == 301 ||
             transfer->status == 302 ||
             transfer->status == 303 ||
             transfer->status == 307 ||
             transfer->status == 308)) {
            check_redirect_location(
                transfer, value, (size_t)(value_end - value));
            if (transfer->policy_error != NULL) {
                return 0;
            }
        }
        if (freya_http_range_equal_ci(
                line, (size_t)(colon - line),
                "content-encoding")) {
            free(transfer->content_encoding);
            transfer->content_encoding = freya_http_copy_range(
                value, (size_t)(value_end - value));
        }
    }
    return length;
}

static size_t body_callback(char *data, size_t size,
                            size_t count, void *context) {
    FreyaHttpTransfer *transfer = (FreyaHttpTransfer *)context;
    size_t length = size * count;
    transfer->last_activity_ms = freya_net_now_ms();
    if (transfer->body.length + length >
        FREYA_HTTP_RESPONSE_LIMIT) {
        transfer->body_overflow = 1;
        return 0;
    }
    freya_http_buf_append(&transfer->body, data, length);
    if (transfer->body.failed) {
        transfer->body_overflow = 1;
        return 0;
    }
    return length;
}

static size_t read_callback(char *buffer, size_t size,
                            size_t count, void *context) {
    FreyaHttpTransfer *transfer = (FreyaHttpTransfer *)context;
    size_t room = size * count;
    size_t remaining =
        transfer->upload_length - transfer->upload_sent;
    if (remaining > room) {
        remaining = room;
    }
    memcpy(buffer, transfer->upload_data + transfer->upload_sent,
           remaining);
    transfer->upload_sent += remaining;
    return remaining;
}

static int seek_callback(void *context, curl_off_t offset,
                         int origin) {
    FreyaHttpTransfer *transfer = (FreyaHttpTransfer *)context;
    (void)origin;
    if (offset < 0 ||
        (size_t)offset > transfer->upload_length) {
        return CURL_SEEKFUNC_FAIL;
    }
    transfer->upload_sent = (size_t)offset;
    return CURL_SEEKFUNC_OK;
}

static int progress_callback(void *context,
                             curl_off_t download_total,
                             curl_off_t downloaded,
                             curl_off_t upload_total,
                             curl_off_t uploaded) {
    FreyaHttpTransfer *transfer = (FreyaHttpTransfer *)context;
    (void)download_total;
    (void)upload_total;
    if (downloaded != transfer->last_downloaded ||
        uploaded != transfer->last_uploaded) {
        transfer->last_downloaded = downloaded;
        transfer->last_uploaded = uploaded;
        transfer->last_activity_ms = freya_net_now_ms();
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* Cookie jar entry format mapping                                  */

/* The jar entry format is Freya's API shape; matching,
   storage, expiry, and replacement are libcurl's cookie
   engine. Entries convert to and from the Netscape cookie
   file shape libcurl imports and exports. */

static char *trimmed_range(const char *start, size_t length) {
    while (length > 0 && (start[0] == ' ' || start[0] == '\t')) {
        start++;
        length--;
    }
    while (length > 0 &&
           (start[length - 1] == ' ' ||
            start[length - 1] == '\t')) {
        length--;
    }
    return freya_http_copy_range(start, length);
}

/* Converts one jar entry to a Netscape cookie line for
   CURLOPT_COOKIELIST, or NULL with *error_out set. */
static char *cookie_entry_to_netscape(const char *entry,
                                      const char **error_out) {
    char *name = NULL;
    char *value = NULL;
    char *domain = NULL;
    char *path = NULL;
    long long expires = 0;
    int secure = 0;
    int http_only = 0;
    int host_only = 0;
    const char *cursor = entry;
    StrBuf buf;
    memset(&buf, 0, sizeof buf);
    *error_out = NULL;
    if (entry == NULL || strlen(entry) > 8192) {
        *error_out = "cookie jar entry is malformed";
        return NULL;
    }
    while (*cursor != '\0') {
        const char *semi = strchr(cursor, ';');
        size_t length = semi == NULL ? strlen(cursor)
                                     : (size_t)(semi - cursor);
        const char *equals =
            (const char *)memchr(cursor, '=', length);
        if (name == NULL) {
            if (equals == NULL || equals == cursor) {
                *error_out = "cookie jar entry is malformed";
                goto fail;
            }
            name = trimmed_range(cursor,
                                 (size_t)(equals - cursor));
            value = trimmed_range(
                equals + 1,
                length - (size_t)(equals - cursor) - 1);
            if (name == NULL || value == NULL ||
                name[0] == '\0') {
                *error_out = "cookie jar entry is malformed";
                goto fail;
            }
        } else if (equals != NULL) {
            char *attr = trimmed_range(
                cursor, (size_t)(equals - cursor));
            char *attr_value = trimmed_range(
                equals + 1,
                length - (size_t)(equals - cursor) - 1);
            if (attr == NULL || attr_value == NULL) {
                free(attr);
                free(attr_value);
                *error_out = "out of memory";
                goto fail;
            }
            if (freya_http_text_equal_ci(attr, "domain")) {
                free(domain);
                domain = attr_value;
                attr_value = NULL;
            } else if (freya_http_text_equal_ci(attr, "path")) {
                free(path);
                path = attr_value;
                attr_value = NULL;
            } else if (freya_http_text_equal_ci(attr,
                                                "expires")) {
                expires = strtoll(attr_value, NULL, 10);
            } else if (freya_http_text_equal_ci(attr,
                                                "max-age")) {
                long long max_age =
                    strtoll(attr_value, NULL, 10);
                expires = max_age <= 0
                              ? 1
                              : (long long)time(NULL) + max_age;
            }
            free(attr);
            free(attr_value);
        } else {
            char *attr = trimmed_range(cursor, length);
            if (attr != NULL) {
                if (freya_http_text_equal_ci(attr, "secure")) {
                    secure = 1;
                } else if (freya_http_text_equal_ci(attr,
                                                    "httponly")) {
                    http_only = 1;
                } else if (freya_http_text_equal_ci(attr,
                                                    "hostonly")) {
                    host_only = 1;
                }
            }
            free(attr);
        }
        if (semi == NULL) {
            break;
        }
        cursor = semi + 1;
    }
    if (name == NULL || domain == NULL || domain[0] == '\0' ||
        path == NULL || path[0] == '\0') {
        *error_out =
            "cookie jar entry must carry Domain and Path";
        goto fail;
    }
    if (http_only) {
        freya_http_buf_append_text(&buf, "#HttpOnly_");
    }
    freya_http_buf_append_text(&buf, domain);
    freya_http_buf_append_text(&buf, host_only ? "\tFALSE\t"
                                               : "\tTRUE\t");
    freya_http_buf_append_text(&buf, path);
    freya_http_buf_append_text(&buf, secure ? "\tTRUE\t"
                                            : "\tFALSE\t");
    freya_http_buf_append_integer(&buf, expires);
    freya_http_buf_append_text(&buf, "\t");
    freya_http_buf_append_text(&buf, name);
    freya_http_buf_append_text(&buf, "\t");
    freya_http_buf_append_text(&buf, value);
    free(name);
    free(value);
    free(domain);
    free(path);
    if (buf.failed) {
        free(buf.data);
        *error_out = "out of memory";
        return NULL;
    }
    return buf.data;
fail:
    free(name);
    free(value);
    free(domain);
    free(path);
    free(buf.data);
    return NULL;
}

/* Converts one Netscape cookie line from
   CURLINFO_COOKIELIST back to a jar entry, or NULL for a
   line that does not parse. */
static char *netscape_to_cookie_entry(const char *line) {
    const char *fields[7];
    size_t lengths[7];
    const char *cursor = line;
    int http_only = 0;
    int i;
    StrBuf buf;
    if (strncmp(cursor, "#HttpOnly_", 10) == 0) {
        http_only = 1;
        cursor += 10;
    }
    for (i = 0; i < 7; i++) {
        const char *tab = strchr(cursor, '\t');
        if (i < 6 && tab == NULL) {
            return NULL;
        }
        fields[i] = cursor;
        lengths[i] = tab == NULL ? strlen(cursor)
                                 : (size_t)(tab - cursor);
        cursor = tab == NULL ? cursor + lengths[i] : tab + 1;
    }
    memset(&buf, 0, sizeof buf);
    freya_http_buf_append(&buf, fields[5], lengths[5]);
    freya_http_buf_append_text(&buf, "=");
    freya_http_buf_append(&buf, fields[6], lengths[6]);
    freya_http_buf_append_text(&buf, "; Domain=");
    freya_http_buf_append(&buf, fields[0], lengths[0]);
    freya_http_buf_append_text(&buf, "; Path=");
    freya_http_buf_append(&buf, fields[2], lengths[2]);
    if (!(lengths[4] == 1 && fields[4][0] == '0')) {
        freya_http_buf_append_text(&buf, "; Expires=");
        freya_http_buf_append(&buf, fields[4], lengths[4]);
    }
    if (freya_http_range_equal_ci(fields[3], lengths[3],
                                  "TRUE")) {
        freya_http_buf_append_text(&buf, "; Secure");
    }
    if (http_only) {
        freya_http_buf_append_text(&buf, "; HttpOnly");
    }
    if (freya_http_range_equal_ci(fields[1], lengths[1],
                                  "FALSE")) {
        freya_http_buf_append_text(&buf, "; HostOnly");
    }
    if (buf.failed) {
        free(buf.data);
        return NULL;
    }
    return buf.data;
}

/* ---------------------------------------------------------------- */
/* Content-encoding policy                                          */

/* Decoding is libcurl's. Policy only names which codings
   the caller accepted: a final response coding outside
   that list, or one the client cannot decode, is an error
   even though libcurl delivered a body. Returns a malloc'd
   error or NULL. */
static char *content_encoding_policy_error(
    const char *accepted, const char *content_encoding) {
    const char *cursor;
    if (content_encoding == NULL) {
        return NULL;
    }
    cursor = content_encoding;
    while (*cursor != '\0') {
        const char *comma = strchr(cursor, ',');
        size_t length = comma == NULL ? strlen(cursor)
                                      : (size_t)(comma - cursor);
        char *token = trimmed_range(cursor, length);
        int known;
        int is_accepted = 0;
        if (token == NULL) {
            return freya_http_dup_error("out of memory");
        }
        known = freya_http_text_equal_ci(token, "gzip") ||
                freya_http_text_equal_ci(token, "x-gzip") ||
                freya_http_text_equal_ci(token, "deflate") ||
                freya_http_text_equal_ci(token, "br") ||
                freya_http_text_equal_ci(token, "identity");
        if (token[0] != '\0' && !known) {
            free(token);
            return freya_http_dup_error(
                "response content-encoding is not supported");
        }
        if (token[0] != '\0' &&
            !freya_http_text_equal_ci(token, "identity")) {
            const char *at = accepted;
            while (at != NULL && *at != '\0' && !is_accepted) {
                const char *next = strchr(at, ',');
                size_t item_length =
                    next == NULL ? strlen(at)
                                 : (size_t)(next - at);
                char *item = trimmed_range(at, item_length);
                if (item != NULL &&
                    (freya_http_text_equal_ci(item, token) ||
                     (freya_http_text_equal_ci(item, "gzip") &&
                      freya_http_text_equal_ci(token,
                                               "x-gzip")) ||
                     (freya_http_text_equal_ci(item, "x-gzip") &&
                      freya_http_text_equal_ci(token,
                                               "gzip")))) {
                    is_accepted = 1;
                }
                free(item);
                at = next == NULL ? NULL : next + 1;
            }
            if (!is_accepted) {
                StrBuf message;
                memset(&message, 0, sizeof message);
                freya_http_buf_append_text(
                    &message, "response content-encoding ");
                freya_http_buf_append_text(&message, token);
                freya_http_buf_append_text(&message,
                                           " was not accepted");
                free(token);
                if (message.failed) {
                    free(message.data);
                    return freya_http_dup_error(
                        "out of memory");
                }
                return message.data;
            }
        }
        free(token);
        if (comma == NULL) {
            break;
        }
        cursor = comma + 1;
    }
    return NULL;
}

/* ---------------------------------------------------------------- */
/* Error mapping                                                    */

/* Maps a libcurl failure to the error vocabulary the
   client has always returned. timed_out_kind is 1 when the
   read inactivity deadline fired in the poll loop, 2 for
   the total deadline; dns_phase names a connect timeout
   that expired before name resolution finished. */
static char *map_curl_error(CURLcode code,
                            const char *error_buffer,
                            const char *host, int port,
                            int timed_out_kind, int dns_phase,
                            int proxy_kind,
                            int64_t max_redirects) {
    StrBuf message;
    memset(&message, 0, sizeof message);
    if ((proxy_kind == CURLPROXY_SOCKS5 ||
         proxy_kind == CURLPROXY_SOCKS5_HOSTNAME) &&
        code != CURLE_OPERATION_TIMEDOUT &&
        error_buffer != NULL && error_buffer[0] != '\0') {
        if (strstr(error_buffer, "No authentication method") !=
                NULL ||
            strstr(error_buffer,
                   "no acceptable authentication") != NULL) {
            return freya_http_dup_error(
                "SOCKS5 proxy requires authentication; pass "
                "proxy_username and proxy_password");
        }
        if (strstr(error_buffer, "authentication") != NULL ||
            strstr(error_buffer, "rejected by the SOCKS5") !=
                NULL ||
            code == CURLE_LOGIN_DENIED) {
            return freya_http_dup_error(
                "SOCKS5 proxy authentication failed");
        }
        if (strstr(error_buffer, "refused") != NULL ||
            strstr(error_buffer, "SOCKS5 connection") != NULL) {
            static const char *const replies[] = {
                "general SOCKS server failure",
                "connection not allowed by ruleset",
                "network unreachable",
                "host unreachable",
                "connection refused",
                "TTL expired",
                "command not supported",
                "address type not supported",
            };
            const char *paren = strrchr(error_buffer, '(');
            long reply =
                paren == NULL ? 0 : strtol(paren + 1, NULL, 10);
            StrBuf text;
            memset(&text, 0, sizeof text);
            freya_http_buf_append_text(
                &text, "SOCKS5 proxy CONNECT failed: ");
            if (reply >= 1 && reply <= 8) {
                freya_http_buf_append_text(&text,
                                           replies[reply - 1]);
            } else {
                freya_http_buf_append_text(&text, error_buffer);
            }
            if (text.data != NULL && !text.failed) {
                return text.data;
            }
            free(text.data);
            return freya_http_dup_error("out of memory");
        }
    }
    switch (code) {
    case CURLE_OPERATION_TIMEDOUT:
        if (timed_out_kind == 2) {
            return freya_http_dup_error(
                "total timeout exceeded");
        }
        if (timed_out_kind == 1) {
            return freya_http_dup_error(
                "read timeout exceeded");
        }
        if (dns_phase) {
            return freya_http_dup_error(
                "dns resolution timeout exceeded");
        }
        return freya_http_dup_error("connect timeout exceeded");
    case CURLE_TOO_MANY_REDIRECTS:
        freya_http_buf_append_text(&message,
                                   "too many redirects (max ");
        freya_http_buf_append_integer(&message, max_redirects);
        freya_http_buf_append_text(&message, ")");
        break;
    case CURLE_BAD_CONTENT_ENCODING:
        return freya_http_dup_error(
            "response content-encoding body is corrupt");
    case CURLE_COULDNT_RESOLVE_HOST:
    case CURLE_COULDNT_RESOLVE_PROXY:
        freya_http_buf_append_text(&message,
                                   "cannot resolve host '");
        freya_http_buf_append_text(&message, host);
        freya_http_buf_append_text(&message, "'");
        break;
    case CURLE_COULDNT_CONNECT:
        freya_http_buf_append_text(&message,
                                   "cannot connect to ");
        freya_http_buf_append_text(&message, host);
        freya_http_buf_append_text(&message, ":");
        freya_http_buf_append_integer(&message, port);
        break;
    case CURLE_PEER_FAILED_VERIFICATION:
        return freya_http_dup_error(
            "https certificate verification failed");
    case CURLE_SSL_CONNECT_ERROR:
    case CURLE_SSL_CERTPROBLEM:
    case CURLE_SSL_CIPHER:
    case CURLE_SSL_CACERT_BADFILE:
    case CURLE_SSL_CRL_BADFILE:
    case CURLE_SSL_ISSUER_ERROR:
        freya_http_buf_append_text(&message,
                                   "https handshake failed");
        if (error_buffer != NULL && error_buffer[0] != '\0') {
            freya_http_buf_append_text(&message, ": ");
            freya_http_buf_append_text(&message, error_buffer);
        }
        break;
    case CURLE_LOGIN_DENIED:
        if (proxy_kind == CURLPROXY_SOCKS5 ||
            proxy_kind == CURLPROXY_SOCKS5_HOSTNAME) {
            return freya_http_dup_error(
                "SOCKS5 proxy authentication failed");
        }
        return freya_http_dup_error(
            "proxy authentication required (407)");
    case CURLE_RECV_ERROR:
    case CURLE_GOT_NOTHING:
        return freya_http_dup_error("http read failed");
    case CURLE_SEND_ERROR:
        return freya_http_dup_error("http send failed");
    case CURLE_PARTIAL_FILE:
        return freya_http_dup_error("response body is truncated");
    case CURLE_HTTP2:
    case CURLE_HTTP2_STREAM:
        return freya_http_dup_error("http/2 protocol error");
    case CURLE_OUT_OF_MEMORY:
        return freya_http_dup_error("out of memory");
    case CURLE_URL_MALFORMAT:
        return freya_http_dup_error(
            "URL must start with http:// or https://");
    default:
        if (error_buffer != NULL && error_buffer[0] != '\0') {
            return freya_http_dup_error(error_buffer);
        }
        return freya_http_dup_error(curl_easy_strerror(code));
    }
    if (message.data != NULL && !message.failed) {
        return message.data;
    }
    free(message.data);
    return freya_http_dup_error("out of memory");
}

static int set_option(CURL *curl, CURLoption option, long value) {
    return curl_easy_setopt(curl, option, value) == CURLE_OK;
}

static int set_option_text(CURL *curl, CURLoption option,
                           const char *value) {
    return curl_easy_setopt(curl, option, value) == CURLE_OK;
}

/* ---------------------------------------------------------------- */
/* Multi handle and transfer lifecycle                              */

/* The socket callback libcurl calls when its interest in
   a socket changes. It only forwards to the reactor,
   which arms or stops the uv_poll for that socket; it
   never runs Freya code. */
static int multi_socket_callback(CURL *curl, curl_socket_t socket,
                                 int what, void *context,
                                 void *socket_data) {
    FreyaHttpMulti *multi = (FreyaHttpMulti *)context;
    int events;
    (void)curl;
    switch (what) {
    case CURL_POLL_IN:
        events = 1;
        break;
    case CURL_POLL_OUT:
        events = 2;
        break;
    case CURL_POLL_INOUT:
        events = 3;
        break;
    default: /* CURL_POLL_REMOVE */
        events = 0;
        break;
    }
    if (multi->socket_fn == NULL) {
        return 0;
    }
    {
        /* The caller's per-socket slot is associated with
           the socket through curl_multi_assign, the only
           way libcurl hands it back on later callbacks. */
        void *data = socket_data;
        int ok = multi->socket_fn(
            multi->context, (uint64_t)(uintptr_t)socket,
            events, &data);
        if (data != socket_data) {
            (void)curl_multi_assign(multi->multi, socket, data);
        }
        return ok ? 0 : -1;
    }
}

/* The timer callback libcurl calls when its next timeout
   changes. The reactor arms its one uv_timer at the
   earliest of this and the transfers' policy deadlines. */
static int multi_timer_callback(CURLM *handle, long timeout_ms,
                                void *context) {
    FreyaHttpMulti *multi = (FreyaHttpMulti *)context;
    (void)handle;
    if (multi->timer_fn == NULL) {
        return 0;
    }
    return multi->timer_fn(multi->context, (int64_t)timeout_ms)
               ? 0
               : -1;
}

FreyaHttpMulti *freya_http_multi_new(FreyaHttpSocketFn socket_fn,
                                     FreyaHttpTimerFn timer_fn,
                                     void *context) {
    FreyaHttpMulti *multi;
    if (!ensure_curl()) {
        return NULL;
    }
    multi = (FreyaHttpMulti *)calloc(1, sizeof *multi);
    if (multi == NULL) {
        return NULL;
    }
    multi->multi = curl_multi_init();
    if (multi->multi == NULL) {
        free(multi);
        return NULL;
    }
    multi->socket_fn = socket_fn;
    multi->timer_fn = timer_fn;
    multi->context = context;
    if (socket_fn != NULL &&
        (curl_multi_setopt(multi->multi,
                           CURLMOPT_SOCKETFUNCTION,
                           multi_socket_callback) != CURLM_OK ||
         curl_multi_setopt(multi->multi, CURLMOPT_SOCKETDATA,
                           multi) != CURLM_OK)) {
        curl_multi_cleanup(multi->multi);
        free(multi);
        return NULL;
    }
    if (timer_fn != NULL &&
        (curl_multi_setopt(multi->multi,
                           CURLMOPT_TIMERFUNCTION,
                           multi_timer_callback) != CURLM_OK ||
         curl_multi_setopt(multi->multi, CURLMOPT_TIMERDATA,
                           multi) != CURLM_OK)) {
        curl_multi_cleanup(multi->multi);
        free(multi);
        return NULL;
    }
    return multi;
}

void freya_http_multi_free(FreyaHttpMulti *multi) {
    if (multi == NULL) {
        return;
    }
    /* Every transfer is removed before the handle dies:
       removal is what closes its sockets, and a transfer
       left added would outlive the handle it names. */
    while (multi->transfers != NULL) {
        freya_http_multi_remove(multi, multi->transfers);
    }
    curl_multi_cleanup(multi->multi);
    free(multi);
}

int freya_http_multi_add(FreyaHttpMulti *multi,
                         FreyaHttpTransfer *transfer) {
    if (curl_multi_add_handle(multi->multi, transfer->curl) !=
        CURLM_OK) {
        return 0;
    }
    transfer->multi = multi;
    transfer->next_in_multi = multi->transfers;
    multi->transfers = transfer;
    return 1;
}

void freya_http_multi_remove(FreyaHttpMulti *multi,
                             FreyaHttpTransfer *transfer) {
    FreyaHttpTransfer **link;
    if (multi == NULL || transfer->multi != multi) {
        return;
    }
    for (link = &multi->transfers; *link != NULL;
         link = &(*link)->next_in_multi) {
        if (*link == transfer) {
            *link = transfer->next_in_multi;
            break;
        }
    }
    transfer->next_in_multi = NULL;
    transfer->multi = NULL;
    /* The real cancellation: libcurl closes the sockets,
       fires the socket callback with remove interest, and
       no callback for this transfer fires again. */
    (void)curl_multi_remove_handle(multi->multi, transfer->curl);
}

/* Marks every transfer libcurl finished since the last
   drive as done with its result code. The transfer stays
   added until the caller removes it before finishing. */
static void freya_http_multi_drain_done(FreyaHttpMulti *multi) {
    CURLMsg *message;
    int queued = 0;
    while ((message =
                curl_multi_info_read(multi->multi, &queued)) !=
           NULL) {
        FreyaHttpTransfer *transfer = NULL;
        if (message->msg != CURLMSG_DONE) {
            continue;
        }
        if (curl_easy_getinfo(message->easy_handle,
                              CURLINFO_PRIVATE,
                              (char **)&transfer) == CURLE_OK &&
            transfer != NULL) {
            transfer->code = message->data.result;
            transfer->done = 1;
        }
    }
}

/* A multi drive failure is a setup failure for every
   transfer still on the handle, never a silent hang. */
static void multi_fail_all(FreyaHttpMulti *multi) {
    FreyaHttpTransfer *transfer;
    for (transfer = multi->transfers; transfer != NULL;
         transfer = transfer->next_in_multi) {
        if (!transfer->done) {
            transfer->code = CURLE_FAILED_INIT;
            transfer->done = 1;
        }
    }
}

void freya_http_multi_socket_action(FreyaHttpMulti *multi,
                                    uint64_t socket_value,
                                    int events) {
    int running = 0;
    int bitmask = 0;
    if (events & 1) {
        bitmask |= CURL_CSELECT_IN;
    }
    if (events & 2) {
        bitmask |= CURL_CSELECT_OUT;
    }
    if (curl_multi_socket_action(
            multi->multi, (curl_socket_t)(uintptr_t)socket_value,
            bitmask, &running) != CURLM_OK) {
        multi_fail_all(multi);
        return;
    }
    freya_http_multi_drain_done(multi);
}

void freya_http_multi_timer_action(FreyaHttpMulti *multi) {
    int running = 0;
    if (curl_multi_socket_action(multi->multi,
                                 CURL_SOCKET_TIMEOUT, 0,
                                 &running) != CURLM_OK) {
        multi_fail_all(multi);
        return;
    }
    freya_http_multi_drain_done(multi);
}

int freya_http_transfer_is_done(
    const FreyaHttpTransfer *transfer) {
    return transfer->done;
}

/* Observes connection establishment for the inactivity
   bound, exactly as the synchronous poll loop does: read
   inactivity counts from the last byte or header once
   connected; before that the connect budget governs
   resolution and connection. */
static void transfer_observe_connected(
    FreyaHttpTransfer *transfer) {
    curl_off_t connect_time = 0;
    if (transfer->connected_seen || transfer->curl == NULL) {
        return;
    }
    if (curl_easy_getinfo(transfer->curl,
                          CURLINFO_CONNECT_TIME_T,
                          &connect_time) == CURLE_OK &&
        connect_time > 0) {
        transfer->connected_seen = 1;
        if (transfer->last_activity_ms < transfer->started_ms) {
            transfer->last_activity_ms = freya_net_now_ms();
        }
    }
}

int64_t freya_http_transfer_policy_deadline_ms(
    FreyaHttpTransfer *transfer) {
    int64_t deadline = 0;
    if (transfer->done) {
        return 0;
    }
    transfer_observe_connected(transfer);
    if (transfer->connected_seen) {
        deadline = transfer->last_activity_ms +
                   transfer->timing.read_timeout_ms;
    }
    if (transfer->timing.deadline_ms > 0 &&
        (deadline == 0 ||
         transfer->timing.deadline_ms < deadline)) {
        deadline = transfer->timing.deadline_ms;
    }
    return deadline;
}

int freya_http_transfer_check_deadline(
    FreyaHttpTransfer *transfer, int64_t now_ms) {
    if (transfer->done) {
        return 0;
    }
    transfer_observe_connected(transfer);
    if (transfer->timing.deadline_ms > 0 &&
        now_ms >= transfer->timing.deadline_ms) {
        transfer->timed_out_kind = 2;
        transfer->code = CURLE_OPERATION_TIMEDOUT;
        transfer->done = 1;
        return 1;
    }
    if (transfer->connected_seen &&
        now_ms >= transfer->last_activity_ms +
                      transfer->timing.read_timeout_ms) {
        transfer->timed_out_kind = 1;
        transfer->code = CURLE_OPERATION_TIMEDOUT;
        transfer->done = 1;
        return 1;
    }
    return 0;
}

/* Discards a transfer and everything it owns. On the
   success path the result moved to the caller and
   transfer->result is zeroed, so this releases only the
   content-encoding note; on failure it also releases the
   unsurfaced headers. */
void freya_http_transfer_free(FreyaHttpTransfer *transfer) {
    if (transfer == NULL) {
        return;
    }
    if (transfer->multi != NULL) {
        freya_http_multi_remove(transfer->multi, transfer);
    }
    if (transfer->curl != NULL) {
        curl_easy_cleanup(transfer->curl);
    }
    curl_slist_free_all(transfer->header_list);
    proxy_choice_free(&transfer->proxy);
    trust_roots_free(&transfer->roots);
    free(transfer->host);
    free(transfer->accepted_encoding);
    free(transfer->body.data);
    free(transfer->policy_error);
    transfer_clear_headers(transfer);
    freya_http_result_free(&transfer->result);
    free(transfer);
}

/* Prepares one transfer: every policy decision mapped to
   libcurl options, no socket opened yet. Returns 1 with
   the transfer ready to add to a multi handle, or 0 with
   result holding the final Failure. */
int freya_http_transfer_prepare(const FreyaHttpRequest *request,
                                const HttpTiming *timing,
                                const HeaderList *headers,
                                FreyaHttpTransfer **transfer_out,
                                FreyaHttpResult *result) {
    FreyaHttpTransfer *transfer;
    CURL *curl = NULL;
    int is_https = 0;
    const char *error = NULL;
    const char *accepted_encoding = request->accept_encoding;
    size_t i;

    *transfer_out = NULL;
    memset(result, 0, sizeof *result);
    transfer = (FreyaHttpTransfer *)calloc(1, sizeof *transfer);
    if (transfer == NULL) {
        result->error = freya_http_dup_error("out of memory");
        return 0;
    }
    transfer->request = request;
    transfer->timing = *timing;
    transfer->proxy.kind = -1;
    transfer->started_ms = freya_net_now_ms();
    transfer->last_activity_ms = transfer->started_ms;
    transfer->allow_https_downgrade =
        request->allow_https_downgrade;

    if (!freya_http_check_url(request->url, &is_https, &transfer->host,
                              &transfer->port, &error)) {
        result->error = freya_http_dup_error(error);
        goto fail;
    }
    transfer->current_https = is_https;
    if (request->client_cert_pem != NULL &&
        request->client_cert_pem[0] != '\0' && !is_https) {
        result->error = freya_http_dup_error(
            "a client certificate requires an https:// URL");
        goto fail;
    }
    if (!choose_proxy(request, is_https, &transfer->proxy, &error)) {
        result->error = freya_http_dup_error(error);
        goto fail;
    }
    if (transfer->proxy.kind == CURLPROXY_SOCKS5 ||
        transfer->proxy.kind == CURLPROXY_SOCKS5_HOSTNAME) {
        if (request->allow_ntlm_proxy_auth) {
            result->error = freya_http_dup_error(
                "allow_ntlm_proxy_auth requires an http:// or "
                "https:// proxy");
            goto fail;
        }
        if ((request->proxy_username != NULL &&
             strlen(request->proxy_username) > 255) ||
            (request->proxy_password != NULL &&
             strlen(request->proxy_password) > 255)) {
            result->error = freya_http_dup_error(
                "proxy credentials are too long for SOCKS5");
            goto fail;
        }
    }
    if (request->http_version == FREYA_HTTP_VERSION_2 &&
        (transfer->proxy.kind == CURLPROXY_HTTP ||
         transfer->proxy.kind == CURLPROXY_HTTPS) &&
        !is_https) {
        /* A plain HTTP proxy speaks HTTP/1.1 absolute-form;
           requiring HTTP/2 there cannot be honored, and
           silently downgrading would break the explicit
           policy. Tunnel proxies (CONNECT, SOCKS) carry h2c
           or origin TLS and are unaffected. */
        result->error = freya_http_dup_error(
            "http_version 2 is not available through a plain "
            "http proxy");
        goto fail;
    }
    if (!ensure_curl()) {
        result->error = freya_http_dup_error("https setup failed");
        goto fail;
    }
    curl = curl_easy_init();
    if (curl == NULL) {
        result->error = freya_http_dup_error("out of memory");
        goto fail;
    }
    transfer->curl = curl;

    /* Trust roots: loaded before any socket opens when a
       TLS layer will run. For a plain http start that may
       redirect to https, roots are applied when they load;
       an explicit bundle or SSL_CERT_FILE always applies,
       so an upgrade hop verifies against the named roots. */
    if (is_https || transfer->proxy.is_https ||
        (request->ca_pem != NULL &&
         request->ca_pem[0] != '\0') ||
        getenv("SSL_CERT_FILE") != NULL) {
        if (!load_trust_roots(request->ca_pem, &transfer->roots,
                              &result->error)) {
            goto fail;
        }
        transfer->have_roots = 1;
    } else {
        char *ignored = NULL;
        if (load_trust_roots(request->ca_pem, &transfer->roots, &ignored)) {
            transfer->have_roots = 1;
        }
        free(ignored);
    }

    if (!set_option_text(curl, CURLOPT_URL, request->url) ||
        !set_option(curl, CURLOPT_NOSIGNAL, 1L) ||
        !set_option(curl, CURLOPT_NOPROGRESS, 0L) ||
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION,
                         progress_callback) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA,
                         transfer) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,
                         body_callback) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, transfer) !=
            CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION,
                         header_callback) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, transfer) !=
            CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_ERRORBUFFER,
                         transfer->error_buffer) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_PRIVATE, transfer) !=
            CURLE_OK) {
        result->error = freya_http_dup_error("https setup failed");
        goto fail;
    }

    /* Redirects are libcurl's: following, Location
       resolution, method rewriting, and credential-header
       stripping on a cross-host hop. Policy names the
       budget and the scheme rules. A budget of 0 is the
       explicit do-not-follow policy: the 3xx body returns
       like any other. */
    (void)set_option_text(curl, CURLOPT_PROTOCOLS_STR,
                          "http,https");
    if (request->max_redirects > 0) {
        (void)set_option(curl, CURLOPT_FOLLOWLOCATION, 1L);
        (void)set_option(curl, CURLOPT_MAXREDIRS,
                         (long)request->max_redirects);
        (void)set_option_text(
            curl, CURLOPT_REDIR_PROTOCOLS_STR,
            is_https && !request->allow_https_downgrade
                ? "https"
                : "http,https");
    } else {
        (void)set_option(curl, CURLOPT_FOLLOWLOCATION, 0L);
    }

    /* HTTP version policy: auto negotiates HTTP/2 over ALPN
       for https and speaks HTTP/1.1 for plain http; 1.1
       pins HTTP/1.1; 2 requires HTTP/2 (ALPN for https,
       prior knowledge for plain http) and is checked after
       the transfer rather than silently downgrading. */
    {
        long version = CURL_HTTP_VERSION_1_1;
        if (request->http_version == FREYA_HTTP_VERSION_AUTO &&
            is_https) {
            version = CURL_HTTP_VERSION_2TLS;
        } else if (request->http_version ==
                       FREYA_HTTP_VERSION_2 &&
                   is_https) {
            version = CURL_HTTP_VERSION_2TLS;
        } else if (request->http_version ==
                   FREYA_HTTP_VERSION_2) {
            version = CURL_HTTP_VERSION_2_PRIOR_KNOWLEDGE;
        }
        (void)set_option(curl, CURLOPT_HTTP_VERSION, version);
    }

    /* Content encoding is libcurl's decoding over zlib and
       brotli. A caller Accept-Encoding header overrides the
       argument, so it maps to the same option and is not
       also sent as a custom header. An empty list sends no
       header and decodes nothing; the policy check after
       the transfer rejects an encoded response then. */
    for (i = 0; i < headers->count; i++) {
        if (freya_http_text_equal_ci(headers->items[i].name,
                                     "accept-encoding")) {
            accepted_encoding = headers->items[i].value;
        }
    }
    if (accepted_encoding != NULL) {
        /* The caller's header list dies with prepare; the
           finish path still needs the accepted list for
           the content-encoding policy check. */
        transfer->accepted_encoding =
            freya_http_dup_text(accepted_encoding);
        if (transfer->accepted_encoding == NULL) {
            result->error =
                freya_http_dup_error("out of memory");
            goto fail;
        }
    }
    if (transfer->accepted_encoding != NULL &&
        transfer->accepted_encoding[0] != '\0') {
        (void)set_option_text(curl, CURLOPT_ACCEPT_ENCODING,
                              transfer->accepted_encoding);
    }

    /* Headers: the caller's, plus the Accept default the
       client has always sent. Expect and Content-Type are
       suppressed when the caller did not name them, so
       libcurl adds neither 100-continue nor a form content
       type the previous client never sent. An empty caller
       value is sent empty ("Name;"), not treated as header
       removal. A caller Cookie header goes through
       CURLOPT_COOKIE when the jar is opted in, so libcurl
       extends it with matching jar cookies instead of the
       custom header replacing them. */
    if (!freya_http_headers_has(headers, "accept")) {
        transfer->header_list =
            curl_slist_append(transfer->header_list, "Accept: */*");
    }
    if (!freya_http_headers_has(headers, "expect")) {
        transfer->header_list = curl_slist_append(transfer->header_list, "Expect:");
    }
    if (!freya_http_headers_has(headers, "content-type")) {
        transfer->header_list =
            curl_slist_append(transfer->header_list, "Content-Type:");
    }
    if (transfer->accepted_encoding == NULL ||
        transfer->accepted_encoding[0] == '\0') {
        /* No accepted codings: no header, no decoding. An
           empty CURLOPT_ACCEPT_ENCODING would instead ask
           libcurl to advertise every coding it supports. */
        transfer->header_list =
            curl_slist_append(transfer->header_list, "Accept-Encoding:");
    }
    for (i = 0; i < headers->count; i++) {
        StrBuf line;
        if (freya_http_text_equal_ci(headers->items[i].name,
                                     "accept-encoding")) {
            continue;
        }
        if (request->use_cookie_jar &&
            freya_http_text_equal_ci(headers->items[i].name,
                                     "cookie")) {
            (void)set_option_text(curl, CURLOPT_COOKIE,
                                  headers->items[i].value);
            continue;
        }
        memset(&line, 0, sizeof line);
        freya_http_buf_append_text(&line, headers->items[i].name);
        if (headers->items[i].value[0] == '\0') {
            freya_http_buf_append_text(&line, ";");
        } else {
            freya_http_buf_append_text(&line, ": ");
            freya_http_buf_append_text(&line,
                                       headers->items[i].value);
        }
        if (!line.failed) {
            transfer->header_list = curl_slist_append(transfer->header_list, line.data);
        }
        free(line.data);
    }
    if (transfer->header_list != NULL) {
        (void)curl_easy_setopt(curl, CURLOPT_HTTPHEADER,
                               transfer->header_list);
    }

    /* Method and body, in the shapes libcurl rewrites on
       redirect exactly as policy requires: POST and PUT are
       native (301/302 turn POST into GET, 303 turns both
       into GET, 307/308 preserve), HEAD is native, GET is
       native, and any other method is a custom request
       whose body libcurl drops when a redirect rewrites. */
    if (freya_http_text_equal_ci(request->method, "HEAD")) {
        (void)set_option(curl, CURLOPT_NOBODY, 1L);
    } else if (freya_http_text_equal_ci(request->method,
                                        "POST")) {
        (void)set_option(curl, CURLOPT_POST, 1L);
        (void)curl_easy_setopt(
            curl, CURLOPT_POSTFIELDS,
            request->body == NULL ? "" : request->body);
        (void)curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE,
                               (curl_off_t)request->body_length);
    } else if (freya_http_text_equal_ci(request->method,
                                        "PUT")) {
        transfer->upload_data =
            request->body == NULL ? "" : request->body;
        transfer->upload_length = request->body_length;
        (void)set_option(curl, CURLOPT_UPLOAD, 1L);
        (void)curl_easy_setopt(curl, CURLOPT_READFUNCTION,
                               read_callback);
        (void)curl_easy_setopt(curl, CURLOPT_READDATA, transfer);
        (void)curl_easy_setopt(curl, CURLOPT_SEEKFUNCTION,
                               seek_callback);
        (void)curl_easy_setopt(curl, CURLOPT_SEEKDATA, transfer);
        (void)curl_easy_setopt(curl, CURLOPT_INFILESIZE_LARGE,
                               (curl_off_t)request->body_length);
    } else if (freya_http_text_equal_ci(request->method,
                                        "GET") &&
               request->body_length == 0) {
        /* Native GET. */
    } else {
        (void)set_option_text(curl, CURLOPT_CUSTOMREQUEST,
                              request->method);
        if (request->body_length > 0 ||
            freya_http_text_equal_ci(request->method, "PATCH")) {
            (void)curl_easy_setopt(
                curl, CURLOPT_POSTFIELDS,
                request->body == NULL ? "" : request->body);
            (void)curl_easy_setopt(
                curl, CURLOPT_POSTFIELDSIZE_LARGE,
                (curl_off_t)request->body_length);
        }
    }

    /* Cookies are libcurl's engine, explicit opt-in only:
       entries in, updated entries out, nothing persisted. */
    if (request->use_cookie_jar) {
        (void)set_option_text(curl, CURLOPT_COOKIEFILE, "");
        for (i = 0; i < request->cookie_jar_count; i++) {
            char *line = cookie_entry_to_netscape(
                request->cookie_jar[i], &error);
            if (line == NULL) {
                result->error = freya_http_dup_error(error);
                goto fail;
            }
            (void)set_option_text(curl, CURLOPT_COOKIELIST, line);
            free(line);
        }
    }

    /* Proxy: exactly the one policy named, or explicitly
       none. Setting CURLOPT_PROXY to "" disables libcurl's
       own environment reading; the environment was already
       consulted, under the caller's opt-in only, above.
       NO_PROXY matching is libcurl's, per hop. */
    if (transfer->proxy.kind < 0) {
        (void)set_option_text(curl, CURLOPT_PROXY, "");
        (void)set_option_text(curl, CURLOPT_NOPROXY, "");
    } else {
        (void)set_option_text(curl, CURLOPT_PROXY, transfer->proxy.text);
        (void)set_option(curl, CURLOPT_PROXYTYPE, transfer->proxy.kind);
        (void)set_option_text(curl, CURLOPT_NOPROXY,
                              transfer->proxy.no_proxy == NULL
                                  ? ""
                                  : transfer->proxy.no_proxy);
        if (transfer->proxy.kind == CURLPROXY_SOCKS5 ||
            transfer->proxy.kind == CURLPROXY_SOCKS5_HOSTNAME) {
            /* Username/password is the only method offered
               when credentials are set, so an authenticated
               request never silently downgrades to no-auth;
               without credentials only no-auth is offered. */
            (void)curl_easy_setopt(
                curl, CURLOPT_SOCKS5_AUTH,
                request->proxy_username != NULL &&
                        request->proxy_username[0] != '\0'
                    ? (CURLAUTH_BASIC | CURLAUTH_ONLY)
                    : CURLAUTH_NONE);
        }
        if (request->proxy_username != NULL &&
            request->proxy_username[0] != '\0') {
            unsigned long auth;
            (void)set_option_text(curl, CURLOPT_PROXYUSERNAME,
                                  request->proxy_username);
            (void)set_option_text(
                curl, CURLOPT_PROXYPASSWORD,
                request->proxy_password == NULL
                    ? ""
                    : request->proxy_password);
            /* Proxy authentication is libcurl's challenge
               response: Digest before NTLM before Basic,
               NTLM only under the explicit opt-in. No
               credential is sent preemptively. */
            if (transfer->proxy.kind == CURLPROXY_SOCKS5 ||
                transfer->proxy.kind == CURLPROXY_SOCKS5_HOSTNAME) {
                auth = CURLAUTH_BASIC;
            } else if (request->allow_ntlm_proxy_auth) {
                auth = CURLAUTH_DIGEST | CURLAUTH_NTLM |
                       CURLAUTH_BASIC;
            } else {
                auth = CURLAUTH_DIGEST | CURLAUTH_BASIC;
            }
            (void)curl_easy_setopt(curl, CURLOPT_PROXYAUTH, auth);
        }
        if (transfer->proxy.is_https) {
            (void)set_option(curl, CURLOPT_PROXY_SSL_VERIFYPEER,
                             1L);
            (void)set_option(curl, CURLOPT_PROXY_SSL_VERIFYHOST,
                             2L);
            (void)set_option(curl, CURLOPT_PROXY_SSLVERSION,
                             CURL_SSLVERSION_TLSv1_2);
            if (transfer->have_roots) {
                apply_trust_roots(curl, &transfer->roots, 1);
            }
        }
    }

    /* Origin TLS: verification always required, TLS 1.2
       floor, client certificate presented to the origin
       only (never set on the proxy options above). The
       options are set even for a plain http start so a
       redirect upgrade verifies the same way. */
    (void)set_option(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    (void)set_option(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    (void)set_option(curl, CURLOPT_SSLVERSION,
                     CURL_SSLVERSION_TLSv1_2);
    if (transfer->have_roots) {
        apply_trust_roots(curl, &transfer->roots, 0);
    }
    if (request->client_cert_pem != NULL &&
        request->client_cert_pem[0] != '\0') {
        /* Parse first so a malformed certificate or key, or
           a mismatched pair, is the established error before
           any socket opens, not a handshake failure. Parsing
           is mbedTLS; the handshake is libcurl's. */
        mbedtls_x509_crt client_cert;
        mbedtls_pk_context client_key;
        mbedtls_entropy_context entropy;
        mbedtls_ctr_drbg_context drbg;
        const char *parse_error = NULL;
        mbedtls_x509_crt_init(&client_cert);
        mbedtls_pk_init(&client_key);
        mbedtls_entropy_init(&entropy);
        mbedtls_ctr_drbg_init(&drbg);
        (void)mbedtls_ctr_drbg_seed(
            &drbg, mbedtls_entropy_func, &entropy,
            (const unsigned char *)"freya-https", 11);
        if (mbedtls_x509_crt_parse(
                &client_cert,
                (const unsigned char *)request->client_cert_pem,
                strlen(request->client_cert_pem) + 1) != 0) {
            parse_error = "client certificate did not parse";
        } else if (mbedtls_pk_parse_key(
                       &client_key,
                       (const unsigned char *)
                           request->client_key_pem,
                       strlen(request->client_key_pem) + 1, NULL,
                       0, mbedtls_ctr_drbg_random, &drbg) != 0) {
            parse_error = "client key did not parse";
        } else if (mbedtls_pk_check_pair(&client_cert.pk,
                                         &client_key,
                                         mbedtls_ctr_drbg_random,
                                         &drbg) != 0) {
            parse_error =
                "client certificate and key do not match";
        }
        mbedtls_x509_crt_free(&client_cert);
        mbedtls_pk_free(&client_key);
        mbedtls_ctr_drbg_free(&drbg);
        mbedtls_entropy_free(&entropy);
        if (parse_error != NULL) {
            result->error = freya_http_dup_error(parse_error);
            goto fail;
        }
        {
            struct curl_blob cert;
            struct curl_blob key;
            cert.data = request->client_cert_pem;
            cert.len = strlen(request->client_cert_pem);
            cert.flags = CURL_BLOB_COPY;
            key.data = request->client_key_pem;
            key.len = strlen(request->client_key_pem);
            key.flags = CURL_BLOB_COPY;
            (void)set_option_text(curl, CURLOPT_SSLCERTTYPE,
                                  "PEM");
            (void)set_option_text(curl, CURLOPT_SSLKEYTYPE,
                                  "PEM");
            if (curl_easy_setopt(curl, CURLOPT_SSLCERT_BLOB,
                                 &cert) != CURLE_OK ||
                curl_easy_setopt(curl, CURLOPT_SSLKEY_BLOB,
                                 &key) != CURLE_OK) {
                result->error = freya_http_dup_error(
                    "client certificate did not parse");
                goto fail;
            }
        }
    }

    /* Timeouts: connect bounds resolution and connection
       establishment per connection; the drive below
       bounds read inactivity and the total deadline. */
    (void)curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS,
                           (long)transfer->timing.connect_timeout_ms);
    if (transfer->timing.deadline_ms > 0) {
        int64_t remaining = transfer->timing.deadline_ms - transfer->started_ms;
        if (remaining <= 0) {
            result->error =
                freya_http_dup_error("total timeout exceeded");
            goto fail;
        }
        (void)curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS,
                               (long)remaining);
    }

    *transfer_out = transfer;
    return 1;
fail:
    freya_http_transfer_free(transfer);
    return 0;
}

/* The synchronous drive: its own callback-free multi
   handle, performed and polled in the calling thread so
   read inactivity and the total deadline keep their
   millisecond precision. Consumes the transfer. */
void freya_http_transfer_run_sync(FreyaHttpTransfer *transfer,
                                  FreyaHttpResult *result) {
    FreyaHttpMulti *multi =
        freya_http_multi_new(NULL, NULL, NULL);
    memset(result, 0, sizeof *result);
    if (multi == NULL ||
        !freya_http_multi_add(multi, transfer)) {
        freya_http_multi_free(multi);
        result->error = freya_http_dup_error("out of memory");
        freya_http_transfer_free(transfer);
        return;
    }
    {
        int running = 1;
        while (running > 0) {
            CURLMcode multi_code =
                curl_multi_perform(multi->multi, &running);
            int64_t now;
            int64_t wait_ms;
            int64_t deadline;
            if (multi_code != CURLM_OK) {
                transfer->code = CURLE_FAILED_INIT;
                break;
            }
            if (running == 0) {
                break;
            }
            now = freya_net_now_ms();
            if (freya_http_transfer_check_deadline(transfer,
                                                   now)) {
                break;
            }
            deadline =
                freya_http_transfer_policy_deadline_ms(transfer);
            wait_ms = 100;
            if (deadline > 0 && deadline - now < wait_ms) {
                wait_ms = deadline - now;
            }
            if (wait_ms < 0) {
                wait_ms = 0;
            }
            (void)curl_multi_poll(multi->multi, NULL, 0,
                                  (int)wait_ms, NULL);
        }
    }
    freya_http_multi_drain_done(multi);
    freya_http_multi_remove(multi, transfer);
    freya_http_multi_free(multi);
    freya_http_transfer_finish(transfer, result);
}

/* Maps a finished transfer to the API result, consuming
   it: policy errors and caps first, then the libcurl code
   through the established error vocabulary, then the
   success shape with cookies and negotiated version. The
   synchronous and asynchronous drives both end here. */
void freya_http_transfer_finish(FreyaHttpTransfer *transfer,
                                FreyaHttpResult *result) {
    memset(result, 0, sizeof *result);
    if (transfer->code == CURLE_OPERATION_TIMEDOUT &&
        transfer->timed_out_kind == 0) {
        curl_off_t lookup_time = 0;
        curl_off_t connect_time = 0;
        (void)curl_easy_getinfo(transfer->curl,
                                CURLINFO_NAMELOOKUP_TIME_T,
                                &lookup_time);
        (void)curl_easy_getinfo(transfer->curl,
                                CURLINFO_CONNECT_TIME_T,
                                &connect_time);
        if (transfer->timing.deadline_ms > 0 &&
            freya_net_now_ms() >= transfer->timing.deadline_ms) {
            transfer->timed_out_kind = 2;
        } else if (lookup_time == 0 && connect_time == 0) {
            transfer->dns_phase = 1;
        } else if (connect_time == 0) {
            transfer->dns_phase = 0;
        } else {
            transfer->timed_out_kind = 1;
        }
    }
    if (transfer->policy_error != NULL) {
        result->error = transfer->policy_error;
        transfer->policy_error = NULL;
        goto out;
    }
    if (transfer->header_overflow) {
        result->error = freya_http_dup_error(
            "response has too many headers");
        goto out;
    }
    if (transfer->body_overflow) {
        result->error =
            freya_http_dup_error("response is too large");
        goto out;
    }
    {
        long status = 0;
        long connect_status = 0;
        long version = 0;
        (void)curl_easy_getinfo(transfer->curl, CURLINFO_RESPONSE_CODE,
                                &status);
        (void)curl_easy_getinfo(transfer->curl, CURLINFO_HTTP_CONNECTCODE,
                                &connect_status);
        (void)curl_easy_getinfo(transfer->curl, CURLINFO_HTTP_VERSION,
                                &version);
        transfer->result.status = (int)status;
        if (transfer->code != CURLE_OK) {
            /* A content-encoding policy rejection names the
               coding even when libcurl also failed decoding
               it; a corrupt accepted coding is libcurl's
               error, mapped below. */
            char *encoding_error = NULL;
            if (transfer->code == CURLE_BAD_CONTENT_ENCODING) {
                encoding_error = content_encoding_policy_error(
                    transfer->accepted_encoding,
                    transfer->content_encoding);
            }
            if (encoding_error != NULL) {
                result->error = encoding_error;
            } else if (status == 407 && transfer->proxy.kind >= 0 &&
                       transfer->proxy.kind != CURLPROXY_SOCKS5 &&
                       transfer->proxy.kind !=
                           CURLPROXY_SOCKS5_HOSTNAME) {
                result->error = freya_http_dup_error(
                    "proxy authentication required (407)");
            } else if (connect_status != 0 &&
                       connect_status != 200 &&
                       (transfer->proxy.kind == CURLPROXY_HTTP ||
                        transfer->proxy.kind == CURLPROXY_HTTPS)) {
                /* The proxy refused the CONNECT tunnel
                   itself; name its status, as the client
                   always has. */
                StrBuf text;
                memset(&text, 0, sizeof text);
                freya_http_buf_append_text(
                    &text, "proxy CONNECT failed with status ");
                freya_http_buf_append_integer(&text,
                                              connect_status);
                result->error =
                    text.data != NULL && !text.failed
                        ? text.data
                        : freya_http_dup_error("out of memory");
                if (result->error != text.data) {
                    free(text.data);
                }
            } else {
                result->error = map_curl_error(
                    transfer->code, transfer->error_buffer, transfer->host, transfer->port,
                    transfer->timed_out_kind, transfer->dns_phase, transfer->proxy.kind,
                    transfer->request->max_redirects);
            }
            goto out;
        }
        if (status == 407 && transfer->proxy.kind >= 0 &&
            transfer->proxy.kind != CURLPROXY_SOCKS5 &&
            transfer->proxy.kind != CURLPROXY_SOCKS5_HOSTNAME) {
            /* A 407 the proxy authentication could not answer
               is an error, never a body. */
            result->error = freya_http_dup_error(
                "proxy authentication required (407)");
            goto out;
        }
        if (!freya_http_text_equal_ci(transfer->request->method, "HEAD") &&
            status != 204 && status != 304) {
            char *encoding_error = content_encoding_policy_error(
                transfer->accepted_encoding, transfer->content_encoding);
            if (encoding_error != NULL) {
                result->error = encoding_error;
                goto out;
            }
        }
        if (transfer->request->http_version == FREYA_HTTP_VERSION_2 &&
            version != CURL_HTTP_VERSION_2_0) {
            result->error = freya_http_dup_error(
                "server did not negotiate http/2");
            goto out;
        }
        transfer->result.version = freya_http_dup_text(
            version == CURL_HTTP_VERSION_2_0
                ? "HTTP/2"
                : version == CURL_HTTP_VERSION_1_0
                      ? "HTTP/1.0"
                      : "HTTP/1.1");
        if (transfer->result.version == NULL) {
            result->error = freya_http_dup_error("out of memory");
            goto out;
        }
    }
    transfer->result.body =
        transfer->body.data == NULL
            ? freya_http_copy_range("", 0)
            : transfer->body.data;
    transfer->result.body_length = transfer->body.length;
    transfer->body.data = NULL;
    transfer->body.length = 0;
    transfer->body.capacity = 0;
    if (transfer->result.body == NULL) {
        result->error = freya_http_dup_error("out of memory");
        goto out;
    }
    if (transfer->request->use_cookie_jar) {
        struct curl_slist *cookies = NULL;
        struct curl_slist *at;
        if (curl_easy_getinfo(transfer->curl, CURLINFO_COOKIELIST,
                              &cookies) == CURLE_OK) {
            for (at = cookies; at != NULL; at = at->next) {
                char *entry =
                    netscape_to_cookie_entry(at->data);
                char **grown;
                if (entry == NULL) {
                    continue;
                }
                grown = (char **)realloc(
                    transfer->result.cookies,
                    (transfer->result.cookie_count + 1) *
                        sizeof *grown);
                if (grown == NULL) {
                    free(entry);
                    break;
                }
                transfer->result.cookies = grown;
                transfer->result
                    .cookies[transfer->result.cookie_count++] =
                    entry;
            }
            curl_slist_free_all(cookies);
        }
    }
    *result = transfer->result;
    memset(&transfer->result, 0, sizeof transfer->result);

out:
    freya_http_transfer_free(transfer);
}

void freya_http_result_free(FreyaHttpResult *result) {
    size_t i;
    for (i = 0; i < result->header_count; i++) {
        free(result->headers[i]);
    }
    free(result->headers);
    for (i = 0; i < result->cookie_count; i++) {
        free(result->cookies[i]);
    }
    free(result->cookies);
    free(result->version);
    free(result->body);
    free(result->error);
    memset(result, 0, sizeof *result);
}
