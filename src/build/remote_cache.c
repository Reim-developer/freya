#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "build/declared_internal.h"
#include "build/native_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/cpp_support.h"

/* Remote action cache client: the HTTP half of the native
   executor's cache, and nothing else.
   The protocol is content-addressed by action key. For a
   declared base URL <base>, the entry for key <key> lives
   at <base>/freya-cache/v1/<key>: GET fetches it (404 is
   a miss), PUT stores it. The body is the text bundle the
   executor assembles and verifies (see
   std/build_executor); this file moves bytes and reports
   outcomes, it never decides whether an entry is trusted.

   The trust model is a trusted cache, stated plainly:
   the bundle hashes are unkeyed and travel inside the
   bundle, so they detect corruption and inconsistent
   entries, not a writer who assembles a self-consistent
   bundle for a key. Whoever can write the cache, and
   the cache service itself, are therefore trusted for
   the provenance of restored outputs, exactly as a
   writer of the local cache directory is. Signing
   entries against an untrusted cache is a design
   decision that has not been taken; until it is, the
   transport is the boundary this file enforces:
   plaintext http:// is refused to any non-loopback
   host, with or without a token, so neither entries
   nor the bearer token cross a network unencrypted
   where an intermediary could read or replace them.
   Every transport or HTTP failure is reported as an
   error the executor turns into a diagnostic plus a
   local build: the remote cache fails open, never
   silently.
   Authentication is explicit opt-in: the build declares
   the name of an environment variable, and only then is
   its value read here and sent as a bearer token. The
   value never enters the graph, an action key, a log, or
   a diagnostic. Redirects are not followed, so a token
   cannot be carried to another origin, and no proxy is
   taken from the environment.
   This is a cache, not remote execution: actions restore
   from a verified entry or execute, locally or on a
   declared remote worker (remote_exec.c).
   */

static void set_error(char *error, size_t capacity,
                      const char *message) {
    if (error == NULL || capacity == 0) return;
    snprintf(error, capacity, "%s", message);
}

int freya_remote_cache_validate(const char *url,
                                const char *auth_env,
                                char *error,
                                size_t error_capacity) {
    const char *authority;
    const char *at;
    size_t authority_length;
    int plaintext;
    if (auth_env != NULL && auth_env[0] != '\0' &&
        !freya_remote_auth_env_name_valid(auth_env)) {
        set_error(error, error_capacity,
                  "remote cache auth environment variable "
                  "name is not a valid variable name");
        return 0;
    }
    if (url == NULL || url[0] == '\0') {
        if (auth_env != NULL && auth_env[0] != '\0') {
            set_error(error, error_capacity,
                      "remote cache auth environment "
                      "variable is declared without a "
                      "remote cache URL to send it to");
            return 0;
        }
        return 1;
    }
    if (strncmp(url, "http://", 7) == 0) {
        authority = url + 7;
        plaintext = 1;
    } else if (strncmp(url, "https://", 8) == 0) {
        authority = url + 8;
        plaintext = 0;
    } else {
        set_error(error, error_capacity,
                  "remote cache URL must start with "
                  "http:// or https://");
        return 0;
    }
    for (at = url; *at != '\0'; at++) {
        unsigned char c = (unsigned char)*at;
        if (c <= 0x20 || c == 0x7f || c == '"' ||
            c == '\\' || c == '?' || c == '#') {
            set_error(error, error_capacity,
                      "remote cache URL contains a "
                      "whitespace, control, query, or "
                      "fragment character");
            return 0;
        }
    }
    authority_length = strcspn(authority, "/");
    if (authority_length == 0) {
        set_error(error, error_capacity,
                  "remote cache URL names no host");
        return 0;
    }
    for (at = authority;
         at < authority + authority_length; at++) {
        if (*at == '@') {
            set_error(error, error_capacity,
                      "remote cache URL must not carry "
                      "userinfo credentials; declare the "
                      "auth environment variable instead");
            return 0;
        }
    }
    /* A port, when present after the host, is digits. An
       IPv6 literal keeps its colons inside brackets. */
    {
        const char *colon = NULL;
        const char *scan;
        int bracketed = authority[0] == '[';
        for (scan = authority;
             scan < authority + authority_length; scan++) {
            if (*scan == ']' && bracketed) {
                bracketed = 0;
                continue;
            }
            if (*scan == ':' && !bracketed) colon = scan;
        }
        if (colon != NULL) {
            const char *digit;
            if (colon + 1 >= authority + authority_length) {
                set_error(error, error_capacity,
                          "remote cache URL port is empty");
                return 0;
            }
            for (digit = colon + 1;
                 digit < authority + authority_length;
                 digit++) {
                if (!isdigit((unsigned char)*digit)) {
                    set_error(error, error_capacity,
                              "remote cache URL port is "
                              "not a number");
                    return 0;
                }
            }
        }
    }
    if (plaintext) {
        /* Plaintext is a loopback-only spelling: beyond
           loopback an intermediary could read the bearer
           token and replace entries with self-consistent
           bundles the unkeyed hashes cannot distinguish
           from a trusted writer's. The host is the
           authority without its port; a bracketed IPv6
           literal keeps its colons. */
        char host[256];
        size_t host_length;
        if (authority[0] == '[') {
            const char *close =
                memchr(authority, ']', authority_length);
            host_length =
                close == NULL
                    ? authority_length
                    : (size_t)(close - authority - 1);
            if (host_length >= sizeof host) {
                host_length = sizeof host - 1;
            }
            memcpy(host, authority + 1, host_length);
        } else {
            host_length = strcspn(authority, ":/");
            if (host_length > authority_length) {
                host_length = authority_length;
            }
            if (host_length >= sizeof host) {
                host_length = sizeof host - 1;
            }
            memcpy(host, authority, host_length);
        }
        host[host_length] = '\0';
        if (!freya_remote_host_is_loopback(host)) {
            set_error(error, error_capacity,
                      "remote cache URL uses plaintext "
                      "http:// to a non-loopback host; use "
                      "https:// for a remote cache "
                      "(http:// is accepted only on "
                      "loopback, such as "
                      "http://127.0.0.1:4711), so cache "
                      "entries and the bearer token never "
                      "cross a network unencrypted");
            return 0;
        }
    }
    return 1;
}

static int valid_action_key(const char *key) {
    size_t i;
    if (key == NULL || strlen(key) != 64) return 0;
    for (i = 0; i < 64; i++) {
        if (!isxdigit((unsigned char)key[i]) ||
            (key[i] >= 'A' && key[i] <= 'F')) {
            return 0;
        }
    }
    return 1;
}

/* One outcome line for the executor: "miss", "stored",
   "error\t<message>", or "hit\n<body>". Messages are
   flattened to one line and never carry credentials. */
static char *outcome(const char *kind, const char *message) {
    FreyaNativeText text;
    memset(&text, 0, sizeof text);
    freya_native_text_puts(&text, kind);
    if (message != NULL) {
        const char *at;
        freya_native_text_puts(&text, "\t");
        for (at = message; *at != '\0'; at++) {
            char c = *at;
            if (c == '\t' || c == '\n' || c == '\r') c = ' ';
            freya_native_text_putn(&text, &c, 1);
        }
    }
    if (text.data == NULL) return freya_native_copy_string(kind);
    return text.data;
}

static char *entry_url(const char *base, const char *key) {
    FreyaNativeText text;
    size_t length = strlen(base);
    memset(&text, 0, sizeof text);
    while (length > 0 && base[length - 1] == '/') length--;
    freya_native_text_putn(&text, base, length);
    freya_native_text_puts(&text, "/freya-cache/v1/");
    freya_native_text_puts(&text, key);
    return text.data;
}

static char *dup_or_empty(const char *value) {
    return freya_native_copy_string(value == NULL ? "" : value);
}

/* Runs one GET or PUT. Returns the outcome string the
   executor consumes; the caller owns it. */
static char *remote_request(const char *method,
                            const char *base_url,
                            const char *auth_env,
                            const char *key,
                            const char *body,
                            size_t body_length) {
    char error[256];
    char *url;
    char *auth_header = NULL;
    char *headers[2];
    size_t header_count = 0;
    FreyaHttpRequest request;
    FreyaHttpResult result;
    char *answer;
    if (!freya_remote_cache_validate(base_url, auth_env,
                                     error, sizeof error)) {
        return outcome("error", error);
    }
    if (!valid_action_key(key)) {
        return outcome("error",
                       "remote cache action key is not a "
                       "SHA-256 hex digest");
    }
    if (auth_env != NULL && auth_env[0] != '\0') {
        const char *token = getenv(auth_env);
        const char *at;
        FreyaNativeText header;
        if (token == NULL || token[0] == '\0') {
            char message[256];
            snprintf(message, sizeof message,
                     "remote cache auth environment "
                     "variable %s is not set; the remote "
                     "cache is skipped",
                     auth_env);
            return outcome("error", message);
        }
        for (at = token; *at != '\0'; at++) {
            unsigned char c = (unsigned char)*at;
            if (c <= 0x20 || c == 0x7f) {
                return outcome(
                    "error",
                    "remote cache auth token contains "
                    "whitespace or control bytes; the "
                    "remote cache is skipped");
            }
        }
        memset(&header, 0, sizeof header);
        freya_native_text_puts(&header,
                               "Authorization: Bearer ");
        freya_native_text_puts(&header, token);
        auth_header = header.data;
        headers[header_count++] = auth_header;
    }
    headers[header_count++] =
        (char *)"Content-Type: application/vnd.freya.cache";
    url = entry_url(base_url, key);
    memset(&request, 0, sizeof request);
    request.method = dup_or_empty(method);
    request.url = url;
    request.headers = headers;
    request.header_count = header_count;
    request.body = (char *)(body == NULL ? "" : body);
    request.body_length = body_length;
    request.max_redirects = 0;
    request.ca_pem = dup_or_empty("");
    request.proxy_url = dup_or_empty("");
    request.proxy_username = dup_or_empty("");
    request.proxy_password = dup_or_empty("");
    request.use_env_proxy = 0;
    request.connect_timeout_ms = 5000;
    request.read_timeout_ms = 30000;
    request.total_timeout_ms = 60000;
    request.http_version = FREYA_HTTP_VERSION_AUTO;
    request.accept_encoding = dup_or_empty("");
    request.client_cert_pem = dup_or_empty("");
    request.client_key_pem = dup_or_empty("");
    memset(&result, 0, sizeof result);
    freya_http_request_execute(&request, &result);
    free(request.method);
    free(request.url);
    free(request.ca_pem);
    free(request.proxy_url);
    free(request.proxy_username);
    free(request.proxy_password);
    free(request.accept_encoding);
    free(request.client_cert_pem);
    free(request.client_key_pem);
    free(auth_header);
    if (result.error != NULL) {
        char message[512];
        snprintf(message, sizeof message,
                 "remote cache %s failed: %s", method,
                 result.error);
        answer = outcome("error", message);
        freya_http_result_free(&result);
        return answer;
    }
    if (strcmp(method, "GET") == 0 && result.status == 404) {
        freya_http_result_free(&result);
        return outcome("miss", NULL);
    }
    if (strcmp(method, "GET") == 0 && result.status == 200) {
        FreyaNativeText text;
        memset(&text, 0, sizeof text);
        freya_native_text_puts(&text, "hit\n");
        if (result.body != NULL && result.body_length > 0) {
            freya_native_text_putn(&text, result.body,
                                   result.body_length);
        }
        freya_http_result_free(&result);
        if (text.data == NULL) {
            return outcome("error",
                           "remote cache GET returned an "
                           "empty entry");
        }
        return text.data;
    }
    if (strcmp(method, "PUT") == 0 &&
        (result.status == 200 || result.status == 201 ||
         result.status == 204)) {
        freya_http_result_free(&result);
        return outcome("stored", NULL);
    }
    {
        char message[256];
        snprintf(message, sizeof message,
                 "remote cache %s returned HTTP %d; the "
                 "remote cache is skipped for this action",
                 method, result.status);
        answer = outcome("error", message);
    }
    freya_http_result_free(&result);
    return answer;
}

char *freya_remote_cache_get(const char *base_url,
                             const char *auth_env,
                             const char *key) {
    return remote_request("GET", base_url, auth_env, key,
                          NULL, 0);
}

char *freya_remote_cache_put(const char *base_url,
                             const char *auth_env,
                             const char *key,
                             const char *body,
                             size_t body_length) {
    return remote_request("PUT", base_url, auth_env, key,
                          body, body_length);
}

/* ---- Base64, the bundle's binary spelling ----
   Outputs are arbitrary bytes; the bundle is text so the
   executor can assemble and verify it as a string. The
   decoder is strict: a character outside the alphabet,
   bad padding, or a length that is not a multiple of
   four is a verification failure, never a best effort. */

static const char base64_alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
    "abcdefghijklmnopqrstuvwxyz"
    "0123456789+/";

char *freya_remote_cache_read_base64(const char *path) {
    FILE *file = fopen(path, "rb");
    unsigned char *data = NULL;
    size_t length = 0;
    size_t capacity = 0;
    FreyaNativeText text;
    size_t i;
    if (file == NULL) return NULL;
    for (;;) {
        size_t read;
        if (length + 65536 > capacity) {
            capacity = capacity == 0 ? 131072 : capacity * 2;
            data = (unsigned char *)realloc(data, capacity);
            if (data == NULL) freya_declared_oom();
        }
        read = fread(data + length, 1, 65536, file);
        length += read;
        if (read < 65536) {
            if (ferror(file)) {
                fclose(file);
                free(data);
                return NULL;
            }
            break;
        }
    }
    fclose(file);
    memset(&text, 0, sizeof text);
    for (i = 0; i < length; i += 3) {
        size_t remaining = length - i;
        unsigned value = (unsigned)data[i] << 16;
        char encoded[4];
        if (remaining > 1) value |= (unsigned)data[i + 1] << 8;
        if (remaining > 2) value |= data[i + 2];
        encoded[0] = base64_alphabet[(value >> 18) & 63];
        encoded[1] = base64_alphabet[(value >> 12) & 63];
        encoded[2] = remaining > 1
                         ? base64_alphabet[(value >> 6) & 63]
                         : '=';
        encoded[3] =
            remaining > 2 ? base64_alphabet[value & 63] : '=';
        freya_native_text_putn(&text, encoded, 4);
    }
    free(data);
    if (text.data == NULL) return freya_native_copy_string("");
    return text.data;
}

static int base64_value(char c) {
    const char *found = strchr(base64_alphabet, c);
    if (found == NULL) return -1;
    return (int)(found - base64_alphabet);
}

int freya_remote_cache_write_base64(const char *path,
                                    const char *encoded,
                                    size_t length) {
    unsigned char *data;
    size_t out_length = 0;
    size_t i;
    FILE *file;
    int ok;
    if (length % 4 != 0) return 0;
    data = (unsigned char *)malloc(length / 4 * 3 + 3);
    if (data == NULL) freya_declared_oom();
    for (i = 0; i < length; i += 4) {
        int values[4];
        int padding = 0;
        int m;
        for (m = 0; m < 4; m++) {
            char c = encoded[i + (size_t)m];
            if (c == '=') {
                values[m] = 0;
                padding++;
            } else {
                if (padding > 0) {
                    free(data);
                    return 0;
                }
                values[m] = base64_value(c);
                if (values[m] < 0) {
                    free(data);
                    return 0;
                }
            }
        }
        if (padding > 2 ||
            (padding > 0 && i + 4 != length)) {
            free(data);
            return 0;
        }
        data[out_length++] = (unsigned char)(
            (values[0] << 2) | (values[1] >> 4));
        if (padding < 2) {
            data[out_length++] = (unsigned char)(
                ((values[1] & 15) << 4) | (values[2] >> 2));
        }
        if (padding < 1) {
            data[out_length++] = (unsigned char)(
                ((values[2] & 3) << 6) | values[3]);
        }
    }
    if (!freya_build_make_parent_directories(path)) {
        free(data);
        return 0;
    }
    file = fopen(path, "wb");
    if (file == NULL) {
        free(data);
        return 0;
    }
    ok = out_length == 0 ||
         fwrite(data, 1, out_length, file) == out_length;
    ok = fclose(file) == 0 && ok;
    free(data);
    return ok;
}
