#define _POSIX_C_SOURCE 200809L

#include "net/http_internal.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Cookie jar, explicit opt-in only. The caller passes jar
 * entries in and receives the updated entries back; nothing
 * is persisted to disk or kept between requests implicitly.
 *
 * One entry is one string in Set-Cookie shape:
 *   name=value; Domain=example.com; Path=/app;
 *   Expires=1893456000; Secure; HttpOnly; HostOnly
 * Expires is unix seconds in entries (the wire Expires date
 * is converted on receipt); HostOnly marks a cookie set
 * without a Domain attribute, sent only to the exact host.
 * Session cookies carry no Expires and stay in the returned
 * jar until the caller drops them.
 *
 * Matching follows RFC 6265: domain suffix matching with
 * host-only and IP-literal rules, path matching, Secure
 * only over https, Max-Age taking precedence over Expires,
 * and replacement by name, domain, and path. SameSite does
 * not apply to a non-browser client making the request
 * itself and is not stored. */

typedef struct {
    char *name;
    char *value;
    char *domain;
    char *path;
    int host_only;
    int secure;
    int http_only;
    int64_t expires; /* unix seconds, 0 for a session cookie */
    size_t order;
} Cookie;

struct FreyaCookieJar {
    Cookie *items;
    size_t count;
    size_t capacity;
    size_t next_order;
};

#define FREYA_COOKIE_MAX_ENTRIES 256u
#define FREYA_COOKIE_MAX_ENTRY_LENGTH 8192u

static char *copy_range_trimmed(const char *start, size_t length) {
    while (length > 0 && (start[0] == ' ' || start[0] == '\t')) {
        start++;
        length--;
    }
    while (length > 0 &&
           (start[length - 1] == ' ' || start[length - 1] == '\t')) {
        length--;
    }
    return freya_http_copy_range(start, length);
}

static void cookie_clear(Cookie *cookie) {
    free(cookie->name);
    free(cookie->value);
    free(cookie->domain);
    free(cookie->path);
    memset(cookie, 0, sizeof *cookie);
}

void freya_http_cookie_jar_free(FreyaCookieJar *jar) {
    size_t i;
    if (jar == NULL) {
        return;
    }
    for (i = 0; i < jar->count; i++) {
        cookie_clear(&jar->items[i]);
    }
    free(jar->items);
    free(jar);
}

static int host_is_ip(const char *host) {
    size_t i;
    int dots = 0;
    if (strchr(host, ':') != NULL) {
        return 1; /* IPv6 literal, brackets already stripped */
    }
    for (i = 0; host[i] != '\0'; i++) {
        if (host[i] == '.') {
            dots++;
        } else if (!isdigit((unsigned char)host[i])) {
            return 0;
        }
    }
    return dots == 3;
}

static int domain_matches(const char *host, const char *domain,
                          int host_only) {
    size_t host_length = strlen(host);
    size_t domain_length = strlen(domain);
    if (freya_http_text_equal_ci(host, domain)) {
        return 1;
    }
    if (host_only || host_is_ip(host) ||
        host_length <= domain_length) {
        return 0;
    }
    return host[host_length - domain_length - 1] == '.' &&
           freya_http_range_equal_ci(
               host + host_length - domain_length, domain_length,
               domain);
}

static int path_matches(const char *request_path,
                        const char *cookie_path) {
    size_t cookie_length = strlen(cookie_path);
    size_t request_length = strlen(request_path);
    if (request_length < cookie_length ||
        memcmp(request_path, cookie_path, cookie_length) != 0) {
        return 0;
    }
    if (request_length == cookie_length ||
        cookie_path[cookie_length - 1] == '/') {
        return 1;
    }
    return request_path[cookie_length] == '/';
}

/* Days from civil date, Howard Hinnant's algorithm, for
   Expires dates without depending on timegm portability. */
static int64_t days_from_civil(int year, int month, int day) {
    int64_t y = year - (month <= 2);
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t mp = (month + 9) % 12;
    int64_t doy = (153 * mp + 2) / 5 + day - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static int month_from_name(const char *text, size_t length) {
    static const char *const names[] = {
        "jan", "feb", "mar", "apr", "may", "jun",
        "jul", "aug", "sep", "oct", "nov", "dec",
    };
    size_t i;
    if (length < 3) {
        return 0;
    }
    for (i = 0; i < 12; i++) {
        if (freya_http_range_equal_ci(text, 3, names[i])) {
            return (int)i + 1;
        }
    }
    return 0;
}

/* Parses an Expires date in IMF-fixdate, RFC 850, or
   asctime form by scanning for the day, month name, year,
   and time fields in whatever order they appear. Returns
   unix seconds or -1. */
static int64_t parse_cookie_date(const char *text) {
    int day = 0;
    int month = 0;
    int year = 0;
    int hour = -1;
    int minute = 0;
    int second = 0;
    const char *at = text;
    while (*at != '\0') {
        if (isdigit((unsigned char)*at)) {
            char *end = NULL;
            long value = strtol(at, &end, 10);
            if (end != NULL && *end == ':' && hour < 0) {
                hour = (int)value;
                minute = (int)strtol(end + 1, &end, 10);
                if (end != NULL && *end == ':') {
                    second = (int)strtol(end + 1, &end, 10);
                }
            } else if (value >= 1601 && value <= 9999 &&
                       year == 0) {
                year = (int)value;
            } else if (value >= 0 && value <= 99 && year == 0 &&
                       day != 0 && month != 0) {
                year = value < 70 ? 2000 + (int)value
                                  : 1900 + (int)value;
            } else if (value >= 1 && value <= 31 && day == 0) {
                day = (int)value;
            }
            at = end == NULL || end == at ? at + 1 : end;
        } else if (isalpha((unsigned char)*at)) {
            const char *start = at;
            int found;
            while (isalpha((unsigned char)*at)) {
                at++;
            }
            found = month_from_name(start, (size_t)(at - start));
            if (found != 0 && month == 0) {
                month = found;
            }
        } else {
            at++;
        }
    }
    if (day == 0 || month == 0 || year == 0 || hour < 0 ||
        hour > 23 || minute > 59 || second > 60) {
        return -1;
    }
    return days_from_civil(year, month, day) * 86400 +
           hour * 3600 + minute * 60 + second;
}

static char *default_path(const char *request_path) {
    const char *query = strchr(request_path, '?');
    size_t length = query == NULL ? strlen(request_path)
                                  : (size_t)(query - request_path);
    size_t i;
    if (length == 0 || request_path[0] != '/') {
        return freya_http_dup_text("/");
    }
    for (i = length; i > 0; i--) {
        if (request_path[i - 1] == '/') {
            if (i == 1) {
                return freya_http_dup_text("/");
            }
            return freya_http_copy_range(request_path, i - 1);
        }
    }
    return freya_http_dup_text("/");
}

static int valid_cookie_name(const char *name) {
    return name[0] != '\0' &&
           freya_http_is_token(name, strlen(name));
}

static int valid_cookie_value(const char *value) {
    size_t i;
    for (i = 0; value[i] != '\0'; i++) {
        unsigned char c = (unsigned char)value[i];
        if (c < 0x21 || c == 0x7F || c == ';' || c == ',') {
            return 0;
        }
    }
    return 1;
}

/* Parses the attribute tail shared by jar entries and
   Set-Cookie headers. wire is set for Set-Cookie, where
   Expires is a date and Max-Age applies; jar entries carry
   Expires as unix seconds and an explicit HostOnly flag. */
static int parse_cookie_attributes(Cookie *cookie, const char *at,
                                   int wire, int64_t now,
                                   int *saw_domain, int *saw_path,
                                   int *expired) {
    int64_t max_age = -2; /* -2 unset */
    *saw_domain = 0;
    *saw_path = 0;
    *expired = 0;
    while (*at != '\0') {
        const char *semi = strchr(at, ';');
        size_t length = semi == NULL ? strlen(at)
                                     : (size_t)(semi - at);
        const char *equals = (const char *)memchr(at, '=', length);
        char *name = copy_range_trimmed(
            at, equals == NULL ? length
                               : (size_t)(equals - at));
        char *value = equals == NULL
                          ? freya_http_dup_text("")
                          : copy_range_trimmed(
                                equals + 1,
                                length -
                                    (size_t)(equals + 1 - at));
        if (name == NULL || value == NULL) {
            free(name);
            free(value);
            return 0;
        }
        if (freya_http_text_equal_ci(name, "domain") &&
            value[0] != '\0') {
            const char *domain = value;
            size_t i;
            if (domain[0] == '.') {
                domain++;
            }
            free(cookie->domain);
            cookie->domain = freya_http_dup_text(domain);
            if (cookie->domain != NULL) {
                for (i = 0; cookie->domain[i] != '\0'; i++) {
                    cookie->domain[i] = (char)tolower(
                        (unsigned char)cookie->domain[i]);
                }
            }
            *saw_domain = 1;
        } else if (freya_http_text_equal_ci(name, "path") &&
                   value[0] == '/') {
            free(cookie->path);
            cookie->path = freya_http_dup_text(value);
            *saw_path = 1;
        } else if (freya_http_text_equal_ci(name, "secure")) {
            cookie->secure = 1;
        } else if (freya_http_text_equal_ci(name, "httponly")) {
            cookie->http_only = 1;
        } else if (freya_http_text_equal_ci(name, "hostonly") &&
                   !wire) {
            cookie->host_only = 1;
        } else if (freya_http_text_equal_ci(name, "max-age") &&
                   wire) {
            char *end = NULL;
            long parsed = strtol(value, &end, 10);
            if (end != value && end != NULL && *end == '\0') {
                max_age = parsed;
            }
        } else if (freya_http_text_equal_ci(name, "expires")) {
            if (wire) {
                int64_t when = parse_cookie_date(value);
                if (when >= 0) {
                    cookie->expires = when;
                }
            } else {
                char *end = NULL;
                long long parsed = strtoll(value, &end, 10);
                if (end != value && end != NULL && *end == '\0') {
                    cookie->expires = (int64_t)parsed;
                }
            }
        }
        /* SameSite, Partitioned, and unknown attributes do
           not change this client's behavior and are ignored,
           per RFC 6265 attribute handling. */
        free(name);
        free(value);
        if (semi == NULL) {
            break;
        }
        at = semi + 1;
    }
    if (max_age != -2) {
        cookie->expires = max_age <= 0 ? 1 : now + max_age;
    }
    if (cookie->expires != 0 && cookie->expires <= now) {
        *expired = 1;
    }
    return 1;
}

/* Parses "name=value" plus attributes into cookie. Returns
   0 on a malformed pair. */
static int parse_cookie_pair(Cookie *cookie, const char *text,
                             const char **tail_out) {
    const char *semi = strchr(text, ';');
    size_t length = semi == NULL ? strlen(text)
                                 : (size_t)(semi - text);
    const char *equals = (const char *)memchr(text, '=', length);
    char *value;
    size_t value_length;
    memset(cookie, 0, sizeof *cookie);
    if (equals == NULL || equals == text) {
        return 0;
    }
    cookie->name = copy_range_trimmed(text,
                                      (size_t)(equals - text));
    value = copy_range_trimmed(equals + 1,
                               length - (size_t)(equals + 1 - text));
    if (cookie->name == NULL || value == NULL ||
        !valid_cookie_name(cookie->name)) {
        free(cookie->name);
        free(value);
        cookie->name = NULL;
        return 0;
    }
    value_length = strlen(value);
    if (value_length >= 2 && value[0] == '"' &&
        value[value_length - 1] == '"') {
        memmove(value, value + 1, value_length - 2);
        value[value_length - 2] = '\0';
    }
    if (!valid_cookie_value(value)) {
        free(cookie->name);
        free(value);
        cookie->name = NULL;
        return 0;
    }
    cookie->value = value;
    *tail_out = semi == NULL ? text + length : semi + 1;
    return 1;
}

static int jar_store(FreyaCookieJar *jar, Cookie *cookie,
                     int expired) {
    size_t i;
    for (i = 0; i < jar->count; i++) {
        Cookie *held = &jar->items[i];
        if (strcmp(held->name, cookie->name) == 0 &&
            freya_http_text_equal_ci(held->domain, cookie->domain) &&
            strcmp(held->path, cookie->path) == 0) {
            size_t order = held->order;
            cookie_clear(held);
            if (expired) {
                memmove(&jar->items[i], &jar->items[i + 1],
                        (jar->count - i - 1) * sizeof *jar->items);
                jar->count--;
                cookie_clear(cookie);
                return 1;
            }
            *held = *cookie;
            held->order = order; /* creation order is kept */
            memset(cookie, 0, sizeof *cookie);
            return 1;
        }
    }
    if (expired) {
        cookie_clear(cookie);
        return 1;
    }
    if (jar->count >= FREYA_COOKIE_MAX_ENTRIES) {
        cookie_clear(cookie);
        return 1; /* jar full: new cookies are dropped */
    }
    if (jar->count == jar->capacity) {
        size_t next = jar->capacity == 0 ? 16 : jar->capacity * 2;
        Cookie *grown =
            (Cookie *)realloc(jar->items, next * sizeof *grown);
        if (grown == NULL) {
            cookie_clear(cookie);
            return 0;
        }
        jar->items = grown;
        jar->capacity = next;
    }
    cookie->order = jar->next_order++;
    jar->items[jar->count++] = *cookie;
    memset(cookie, 0, sizeof *cookie);
    return 1;
}

FreyaCookieJar *freya_http_cookie_jar_new(char **entries,
                                          size_t entry_count,
                                          const char **error_out) {
    FreyaCookieJar *jar =
        (FreyaCookieJar *)calloc(1, sizeof *jar);
    int64_t now = (int64_t)time(NULL);
    size_t i;
    *error_out = NULL;
    if (jar == NULL) {
        *error_out = "out of memory";
        return NULL;
    }
    if (entry_count > FREYA_COOKIE_MAX_ENTRIES) {
        *error_out = "cookie jar has too many entries";
        free(jar);
        return NULL;
    }
    for (i = 0; i < entry_count; i++) {
        Cookie cookie;
        const char *tail = NULL;
        int saw_domain;
        int saw_path;
        int expired;
        if (entries[i] == NULL ||
            strlen(entries[i]) > FREYA_COOKIE_MAX_ENTRY_LENGTH ||
            !parse_cookie_pair(&cookie, entries[i], &tail) ||
            !parse_cookie_attributes(&cookie, tail, 0, now,
                                     &saw_domain, &saw_path,
                                     &expired)) {
            cookie_clear(&cookie);
            freya_http_cookie_jar_free(jar);
            *error_out = "cookie jar entry is malformed";
            return NULL;
        }
        if (!saw_domain || !saw_path || cookie.domain == NULL ||
            cookie.path == NULL) {
            cookie_clear(&cookie);
            freya_http_cookie_jar_free(jar);
            *error_out =
                "cookie jar entry must carry Domain and Path";
            return NULL;
        }
        if (!jar_store(jar, &cookie, expired)) {
            freya_http_cookie_jar_free(jar);
            *error_out = "out of memory";
            return NULL;
        }
    }
    return jar;
}

void freya_http_cookie_jar_store_response(FreyaCookieJar *jar,
                                          const FreyaUrl *url,
                                          char **headers,
                                          size_t header_count) {
    int64_t now = (int64_t)time(NULL);
    size_t i;
    for (i = 0; i < header_count; i++) {
        const char *line = headers[i];
        const char *colon = strchr(line, ':');
        Cookie cookie;
        const char *tail = NULL;
        int saw_domain;
        int saw_path;
        int expired;
        if (colon == NULL ||
            !freya_http_range_equal_ci(
                line, (size_t)(colon - line), "set-cookie")) {
            continue;
        }
        if (!parse_cookie_pair(&cookie, colon + 1, &tail)) {
            continue; /* a malformed Set-Cookie is ignored */
        }
        if (!parse_cookie_attributes(&cookie, tail, 1, now,
                                     &saw_domain, &saw_path,
                                     &expired)) {
            cookie_clear(&cookie);
            continue;
        }
        if (saw_domain) {
            /* The Domain attribute must domain-match the
               request host, or any site could set cookies
               for another. */
            if (cookie.domain == NULL || cookie.domain[0] == '\0' ||
                !domain_matches(url->host, cookie.domain, 0)) {
                cookie_clear(&cookie);
                continue;
            }
            cookie.host_only = 0;
        } else {
            cookie.domain = freya_http_dup_text(url->host);
            cookie.host_only = 1;
        }
        if (!saw_path) {
            cookie.path = default_path(url->path);
        }
        if (cookie.domain == NULL || cookie.path == NULL) {
            cookie_clear(&cookie);
            continue;
        }
        jar_store(jar, &cookie, expired);
    }
}

char *freya_http_cookie_jar_header(FreyaCookieJar *jar,
                                   const FreyaUrl *url) {
    int64_t now = (int64_t)time(NULL);
    const char *query = strchr(url->path, '?');
    size_t path_length = query == NULL
                             ? strlen(url->path)
                             : (size_t)(query - url->path);
    char *request_path =
        freya_http_copy_range(url->path, path_length);
    const Cookie *matches[FREYA_COOKIE_MAX_ENTRIES];
    size_t match_count = 0;
    size_t i;
    StrBuf buf;
    if (request_path == NULL) {
        return NULL;
    }
    for (i = 0; i < jar->count; i++) {
        const Cookie *cookie = &jar->items[i];
        if (cookie->expires != 0 && cookie->expires <= now) {
            continue;
        }
        if (cookie->secure && !url->is_https) {
            continue;
        }
        if (!domain_matches(url->host, cookie->domain,
                            cookie->host_only)) {
            continue;
        }
        if (!path_matches(request_path, cookie->path)) {
            continue;
        }
        matches[match_count++] = cookie;
    }
    free(request_path);
    if (match_count == 0) {
        return NULL;
    }
    /* Longer paths first, then creation order (RFC 6265
       section 5.4). Insertion sort: jars are small. */
    for (i = 1; i < match_count; i++) {
        const Cookie *held = matches[i];
        size_t j = i;
        while (j > 0 &&
               (strlen(matches[j - 1]->path) <
                    strlen(held->path) ||
                (strlen(matches[j - 1]->path) ==
                     strlen(held->path) &&
                 matches[j - 1]->order > held->order))) {
            matches[j] = matches[j - 1];
            j--;
        }
        matches[j] = held;
    }
    memset(&buf, 0, sizeof buf);
    for (i = 0; i < match_count; i++) {
        if (i > 0) {
            freya_http_buf_append_text(&buf, "; ");
        }
        freya_http_buf_append_text(&buf, matches[i]->name);
        freya_http_buf_append_text(&buf, "=");
        freya_http_buf_append_text(&buf, matches[i]->value);
    }
    if (buf.failed) {
        free(buf.data);
        return NULL;
    }
    return buf.data;
}

char **freya_http_cookie_jar_entries(FreyaCookieJar *jar,
                                     size_t *count_out) {
    int64_t now = (int64_t)time(NULL);
    char **entries = NULL;
    size_t count = 0;
    size_t i;
    *count_out = 0;
    for (i = 0; i < jar->count; i++) {
        const Cookie *cookie = &jar->items[i];
        StrBuf buf;
        char **grown;
        if (cookie->expires != 0 && cookie->expires <= now) {
            continue;
        }
        memset(&buf, 0, sizeof buf);
        freya_http_buf_append_text(&buf, cookie->name);
        freya_http_buf_append_text(&buf, "=");
        freya_http_buf_append_text(&buf, cookie->value);
        freya_http_buf_append_text(&buf, "; Domain=");
        freya_http_buf_append_text(&buf, cookie->domain);
        freya_http_buf_append_text(&buf, "; Path=");
        freya_http_buf_append_text(&buf, cookie->path);
        if (cookie->expires != 0) {
            freya_http_buf_append_text(&buf, "; Expires=");
            freya_http_buf_append_integer(&buf,
                                      (long long)cookie->expires);
        }
        if (cookie->secure) {
            freya_http_buf_append_text(&buf, "; Secure");
        }
        if (cookie->http_only) {
            freya_http_buf_append_text(&buf, "; HttpOnly");
        }
        if (cookie->host_only) {
            freya_http_buf_append_text(&buf, "; HostOnly");
        }
        if (buf.failed) {
            free(buf.data);
            for (i = 0; i < count; i++) {
                free(entries[i]);
            }
            free(entries);
            return NULL;
        }
        grown = (char **)realloc(entries,
                                 (count + 1) * sizeof *grown);
        if (grown == NULL) {
            size_t j;
            free(buf.data);
            for (j = 0; j < count; j++) {
                free(entries[j]);
            }
            free(entries);
            return NULL;
        }
        entries = grown;
        entries[count++] = buf.data;
    }
    *count_out = count;
    return entries;
}
