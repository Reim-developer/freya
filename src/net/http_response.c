#define _POSIX_C_SOURCE 200809L

#include "net/http_internal.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* HTTP response parsing: status line, headers, chunked
 * decoding, and the hop outcome the redirect policy reads.
 * Connection opening lives in http_conn.c, framed proxy
 * responses in http_framed.c, and request execution in
 * http.c. */

/* ---------------------------------------------------------------- */
/* HTTP response                                                    */

/* Finds a header value in the header block [headers, end).
   Returns 1 and the trimmed value range when present. Header
   names match case-insensitively, per RFC 9110. */
int freya_http_find_header(const char *headers, const char *end,
                       const char *name, const char **value_out,
                       size_t *length_out) {
    size_t name_length = strlen(name);
    const char *line = headers;
    while (line < end) {
        const char *line_end = line;
        const char *colon;
        size_t i;
        int matches;
        /* The block end is the CR of the final CRLFCRLF, so
           the last header line has no CRLF inside the block:
           scan to the block end or an interior CRLF. Stopping
           one byte early truncates the last header's value. */
        while (line_end < end &&
               !(line_end + 1 < end && line_end[0] == '\r' &&
                 line_end[1] == '\n')) {
            line_end++;
        }
        colon = (const char *)memchr(line, ':',
                                     (size_t)(line_end - line));
        matches = colon != NULL &&
                  (size_t)(colon - line) == name_length;
        for (i = 0; matches && i < name_length; i++) {
            if (tolower((unsigned char)line[i]) !=
                tolower((unsigned char)name[i])) {
                matches = 0;
            }
        }
        if (matches) {
            const char *value = colon + 1;
            const char *value_end = line_end;
            while (value < value_end &&
                   (*value == ' ' || *value == '\t')) {
                value++;
            }
            while (value_end > value &&
                   (value_end[-1] == ' ' || value_end[-1] == '\t')) {
                value_end--;
            }
            *value_out = value;
            *length_out = (size_t)(value_end - value);
            return 1;
        }
        line = line_end + 2;
    }
    return 0;
}

int freya_http_value_contains_token(const char *value, size_t length,
                                const char *token) {
    size_t token_length = strlen(token);
    size_t i;
    if (length < token_length) {
        return 0;
    }
    for (i = 0; i + token_length <= length; i++) {
        size_t j;
        int matches = 1;
        for (j = 0; j < token_length; j++) {
            if (tolower((unsigned char)value[i + j]) !=
                tolower((unsigned char)token[j])) {
                matches = 0;
                break;
            }
        }
        if (matches) {
            return 1;
        }
    }
    return 0;
}

/* Decodes a chunked body in place. Returns the decoded
   length, or (size_t)-1 on a malformed chunk stream. Chunk
   extensions are skipped; trailers after the zero chunk are
   ignored. */
static size_t decode_chunked(char *data, size_t length) {
    size_t read_at = 0;
    size_t written = 0;
    for (;;) {
        size_t chunk_size = 0;
        int saw_digit = 0;
        while (read_at < length) {
            char c = data[read_at];
            int digit;
            if (c >= '0' && c <= '9') {
                digit = c - '0';
            } else if (c >= 'a' && c <= 'f') {
                digit = c - 'a' + 10;
            } else if (c >= 'A' && c <= 'F') {
                digit = c - 'A' + 10;
            } else {
                break;
            }
            chunk_size = chunk_size * 16 + (size_t)digit;
            if (chunk_size > FREYA_HTTP_RESPONSE_LIMIT) {
                return (size_t)-1;
            }
            saw_digit = 1;
            read_at++;
        }
        if (!saw_digit) {
            return (size_t)-1;
        }
        while (read_at < length && data[read_at] != '\n') {
            read_at++; /* chunk extensions up to the line end */
        }
        if (read_at >= length) {
            return (size_t)-1;
        }
        read_at++; /* the LF */
        if (chunk_size == 0) {
            return written;
        }
        if (chunk_size > length - read_at) {
            return (size_t)-1;
        }
        memmove(data + written, data + read_at, chunk_size);
        written += chunk_size;
        read_at += chunk_size;
        if (read_at + 1 < length && data[read_at] == '\r' &&
            data[read_at + 1] == '\n') {
            read_at += 2;
        } else if (read_at < length && data[read_at] == '\n') {
            read_at++;
        } else {
            return (size_t)-1;
        }
    }
}

/* One hop outcome: status and Location for the redirect
   policy, body or error for the caller. Exactly one of
   result.body/result.error is set. */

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

int freya_http_deadline_passed(const HttpTiming *timing) {
    return timing->deadline_ms > 0 &&
           freya_net_now_ms() >= timing->deadline_ms;
}

const char *freya_http_timeout_message(int kind) {
    return kind == 2 ? "total timeout exceeded"
                     : "read timeout exceeded";
}

void freya_http_hop_free(HopResult *hop) {
    free(hop->location);
    free(hop->proxy_authenticate);
    freya_http_result_free(&hop->result);
    memset(hop, 0, sizeof *hop);
}

/* Collects the response headers in [headers, end) as
   "Name: value" lines in wire order, duplicates preserved,
   and picks the Proxy-Authenticate challenge to answer: a
   Digest challenge when one is offered, else an NTLM
   challenge, else the first challenge. Digest outranks
   NTLM because it needs no connection-oriented handshake
   and no legacy hash; whether NTLM is answered at all is
   the caller's explicit opt-in, checked later. The status line is skipped. Returns 0 on
   allocation failure or past the header line cap, which
   bounds a hostile peer's header flood. */
#define FREYA_HTTP_MAX_RESPONSE_HEADERS 1024u

static int collect_response_headers(const char *headers,
                                    const char *end,
                                    HopResult *hop) {
    const char *line = headers;
    /* Skip the status line. */
    while (line + 1 < end &&
           !(line[0] == '\r' && line[1] == '\n')) {
        line++;
    }
    line = line + 1 < end ? line + 2 : end;
    while (line < end) {
        const char *line_end = line;
        const char *colon;
        const char *value;
        const char *value_end;
        char *rendered;
        char **grown;
        while (line_end < end &&
               !(line_end + 1 < end && line_end[0] == '\r' &&
                 line_end[1] == '\n')) {
            line_end++;
        }
        colon = (const char *)memchr(line, ':',
                                     (size_t)(line_end - line));
        if (colon != NULL && colon > line) {
            value = colon + 1;
            value_end = line_end;
            while (value < value_end &&
                   (*value == ' ' || *value == '\t')) {
                value++;
            }
            while (value_end > value &&
                   (value_end[-1] == ' ' || value_end[-1] == '\t')) {
                value_end--;
            }
            if (hop->result.header_count >=
                FREYA_HTTP_MAX_RESPONSE_HEADERS) {
                return 0;
            }
            rendered = (char *)malloc(
                (size_t)(colon - line) + 2 +
                (size_t)(value_end - value) + 1);
            if (rendered == NULL) {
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
                hop->result.headers,
                (hop->result.header_count + 1) * sizeof *grown);
            if (grown == NULL) {
                free(rendered);
                return 0;
            }
            hop->result.headers = grown;
            hop->result.headers[hop->result.header_count++] =
                rendered;
            if (freya_http_range_equal_ci(
                    line, (size_t)(colon - line),
                    "proxy-authenticate")) {
                int rank =
                    (size_t)(value_end - value) >= 6 &&
                            freya_http_range_equal_ci(value, 6,
                                                      "Digest")
                        ? 2
                        : (size_t)(value_end - value) >= 4 &&
                                  freya_http_range_equal_ci(
                                      value, 4, "NTLM")
                              ? 1
                              : 0;
                int held_rank =
                    hop->proxy_authenticate == NULL
                        ? -1
                        : strlen(hop->proxy_authenticate) >= 6 &&
                                  freya_http_range_equal_ci(
                                      hop->proxy_authenticate, 6,
                                      "Digest")
                              ? 2
                              : strlen(hop->proxy_authenticate) >=
                                            4 &&
                                        freya_http_range_equal_ci(
                                            hop->proxy_authenticate,
                                            4, "NTLM")
                                    ? 1
                                    : 0;
                if (rank > held_rank) {
                    char *challenge = freya_http_copy_range(
                        value, (size_t)(value_end - value));
                    if (challenge == NULL) {
                        return 0;
                    }
                    free(hop->proxy_authenticate);
                    hop->proxy_authenticate = challenge;
                }
            }
        }
        line = line_end + 2;
    }
    return 1;
}

/* Turns a complete raw response into a hop outcome. Takes
   ownership of response in all cases. Interim 1xx responses
   (100 Continue, 103 Early Hints) are skipped, up to
   FREYA_HTTP_MAX_INTERIM_RESPONSES: they carry no body and
   the final response follows in the same buffer. HEAD, 204, and 304 responses have no body by
   definition, whatever their headers claim. */
void freya_http_parse_response(char *response, size_t length,
                           const char *method, HopResult *hop) {
    size_t offset = 0;
    int interim = 0;
    memset(hop, 0, sizeof *hop);
    for (;;) {
        char *headers_end = NULL;
        const char *value;
        size_t value_length;
        size_t i;
        int status;
        if (length - offset < 12 ||
            memcmp(response + offset, "HTTP/", 5) != 0) {
            free(response);
            hop->result.error = freya_http_dup_error("response is not HTTP");
            return;
        }
        /* Status line: HTTP/x.y SP ddd. */
        {
            const char *space =
                (const char *)memchr(response + offset, ' ',
                                     length - offset);
            if (space == NULL || space + 3 >= response + length ||
                !isdigit((unsigned char)space[1]) ||
                !isdigit((unsigned char)space[2]) ||
                !isdigit((unsigned char)space[3])) {
                free(response);
                hop->result.error =
                    freya_http_dup_error("response status line is malformed");
                return;
            }
            status = (space[1] - '0') * 100 + (space[2] - '0') * 10 +
                     (space[3] - '0');
        }
        for (i = offset; i + 3 < length; i++) {
            if (memcmp(response + i, "\r\n\r\n", 4) == 0) {
                headers_end = response + i;
                break;
            }
        }
        if (headers_end == NULL) {
            free(response);
            hop->result.error =
                freya_http_dup_error("response headers are incomplete");
            return;
        }
        if (status >= 100 && status < 200 && status != 101) {
            if (++interim > FREYA_HTTP_MAX_INTERIM_RESPONSES) {
                free(response);
                hop->result.error = freya_http_dup_error(
                    "too many interim responses");
                return;
            }
            offset = (size_t)(headers_end + 4 - response);
            continue;
        }
        hop->status = status;
        hop->result.status = status;
        hop->result.version = freya_http_dup_text(
            memcmp(response + offset, "HTTP/1.0", 8) == 0
                ? "HTTP/1.0"
                : "HTTP/1.1");
        if (hop->result.version == NULL) {
            free(response);
            hop->result.error = freya_http_dup_error("out of memory");
            return;
        }
        if (!collect_response_headers(response + offset,
                                      headers_end, hop)) {
            free(response);
            freya_http_result_free(&hop->result);
            free(hop->proxy_authenticate);
            hop->proxy_authenticate = NULL;
            hop->result.error = freya_http_dup_error(
                "response has too many headers");
            return;
        }
        if (freya_http_find_header(response + offset, headers_end, "location",
                        &value, &value_length) &&
            value_length > 0) {
            hop->location = freya_http_copy_range(value, value_length);
            if (hop->location == NULL) {
                free(response);
                hop->result.error = freya_http_dup_error("out of memory");
                return;
            }
        }
        {
            char *body = headers_end + 4;
            size_t body_length = length - (size_t)(body - response);
            if (freya_http_text_equal_ci(method, "HEAD") || status == 204 ||
                status == 304) {
                body_length = 0;
            } else if (freya_http_find_header(response + offset, headers_end,
                                   "transfer-encoding", &value,
                                   &value_length) &&
                       freya_http_value_contains_token(value, value_length,
                                            "chunked")) {
                body_length = decode_chunked(body, body_length);
                if (body_length == (size_t)-1) {
                    free(response);
                    free(hop->location);
                    hop->location = NULL;
                    hop->result.error = freya_http_dup_error(
                        "response chunked body is malformed");
                    return;
                }
            } else if (freya_http_find_header(response + offset, headers_end,
                                   "content-length", &value,
                                   &value_length)) {
                size_t declared = 0;
                int valid = value_length > 0;
                for (i = 0; valid && i < value_length; i++) {
                    if (!isdigit((unsigned char)value[i])) {
                        valid = 0;
                        break;
                    }
                    declared = declared * 10 + (size_t)(value[i] - '0');
                    if (declared > FREYA_HTTP_RESPONSE_LIMIT) {
                        valid = 0;
                    }
                }
                if (!valid) {
                    free(response);
                    free(hop->location);
                    hop->location = NULL;
                    hop->result.error = freya_http_dup_error(
                        "response Content-Length is invalid");
                    return;
                }
                if (declared < body_length) {
                    body_length = declared;
                }
            }
            memmove(response, body, body_length);
            response[body_length] = '\0';
            hop->result.body = response;
            hop->result.body_length = body_length;
            return;
        }
    }
}

/* Grows *buffer so it can hold length + extra + 1 bytes.
   Returns 0 on allocation failure or past the response
   cap. */
int freya_http_response_reserve(char **buffer, size_t *capacity,
                            size_t length, size_t extra) {
    size_t needed = length + extra + 1;
    size_t next;
    char *grown;
    if (needed <= *capacity) {
        return 1;
    }
    if (needed > FREYA_HTTP_RESPONSE_LIMIT + 65536u) {
        return 0;
    }
    next = *capacity == 0 ? 8192 : *capacity;
    while (next < needed) {
        next *= 2;
    }
    grown = (char *)realloc(*buffer, next);
    if (grown == NULL) {
        return 0;
    }
    *buffer = grown;
    *capacity = next;
    return 1;
}

