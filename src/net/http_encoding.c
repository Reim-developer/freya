#define _POSIX_C_SOURCE 200809L

#include "net/http_internal.h"

#include <stdlib.h>
#include <string.h>

#include <brotli/decode.h>
#include <zlib.h>

/* HTTP content-encoding: gzip and deflate through zlib,
 * brotli through the brotli decoder. Compression is never
 * hand-rolled. The caller lists the codings it accepts;
 * a response coding outside that list, an unknown coding,
 * or a corrupt or truncated body is an error, never a
 * partially decoded body. The decoded body is capped at
 * the same 64 MiB as a plain response, so a compression
 * bomb fails instead of expanding without bound. */

#define FREYA_ENCODING_GZIP 1
#define FREYA_ENCODING_DEFLATE 2
#define FREYA_ENCODING_BR 4

int freya_http_parse_accept_encoding(const char *text, int *mask_out,
                                     const char **error_out) {
    const char *at = text;
    *mask_out = 0;
    *error_out = NULL;
    if (text == NULL) {
        return 1;
    }
    while (*at != '\0') {
        const char *comma = strchr(at, ',');
        size_t length = comma == NULL ? strlen(at)
                                      : (size_t)(comma - at);
        while (length > 0 && (at[0] == ' ' || at[0] == '\t')) {
            at++;
            length--;
        }
        while (length > 0 &&
               (at[length - 1] == ' ' || at[length - 1] == '\t')) {
            length--;
        }
        if (length > 0) {
            if (freya_http_range_equal_ci(at, length, "gzip") ||
                freya_http_range_equal_ci(at, length, "x-gzip")) {
                *mask_out |= FREYA_ENCODING_GZIP;
            } else if (freya_http_range_equal_ci(at, length,
                                                 "deflate")) {
                *mask_out |= FREYA_ENCODING_DEFLATE;
            } else if (freya_http_range_equal_ci(at, length, "br")) {
                *mask_out |= FREYA_ENCODING_BR;
            } else if (freya_http_range_equal_ci(at, length,
                                                 "identity")) {
                /* Always acceptable; adds no header token
                   beyond what the caller wrote. */
            } else {
                *error_out =
                    "accept_encoding must list gzip, deflate, "
                    "br, or identity";
                return 0;
            }
        }
        if (comma == NULL) {
            break;
        }
        at = comma + 1;
    }
    return 1;
}

/* Inflates one gzip or deflate body through zlib. Deflate
   is the zlib wrapper per RFC 9110; some servers send the
   raw stream instead, so a header error retries raw.
   Returns the decoded buffer or NULL. */
static char *inflate_body(const char *data, size_t length,
                          int window_bits, size_t *length_out) {
    z_stream stream;
    char *out = NULL;
    size_t capacity = 0;
    size_t used = 0;
    int code;
    memset(&stream, 0, sizeof stream);
    if (inflateInit2(&stream, window_bits) != Z_OK) {
        return NULL;
    }
    stream.next_in = (Bytef *)data;
    stream.avail_in = (uInt)length;
    for (;;) {
        if (used == capacity) {
            size_t next = capacity == 0 ? 8192 : capacity * 2;
            char *grown;
            if (next > FREYA_HTTP_RESPONSE_LIMIT + 1) {
                next = FREYA_HTTP_RESPONSE_LIMIT + 1;
            }
            if (next == capacity) {
                inflateEnd(&stream);
                free(out);
                return NULL;
            }
            grown = (char *)realloc(out, next);
            if (grown == NULL) {
                inflateEnd(&stream);
                free(out);
                return NULL;
            }
            out = grown;
            capacity = next;
        }
        stream.next_out = (Bytef *)(out + used);
        stream.avail_out = (uInt)(capacity - used);
        code = inflate(&stream, Z_NO_FLUSH);
        used = capacity - stream.avail_out;
        if (code == Z_STREAM_END) {
            break;
        }
        if (code != Z_OK && code != Z_BUF_ERROR) {
            inflateEnd(&stream);
            free(out);
            return NULL;
        }
        if (code == Z_BUF_ERROR && stream.avail_in == 0) {
            /* Truncated: input ended before the stream did. */
            inflateEnd(&stream);
            free(out);
            return NULL;
        }
        if (used > FREYA_HTTP_RESPONSE_LIMIT) {
            inflateEnd(&stream);
            free(out);
            return NULL;
        }
    }
    /* Trailing bytes after the compressed stream are
       corruption, not padding to ignore. */
    if (stream.avail_in != 0) {
        inflateEnd(&stream);
        free(out);
        return NULL;
    }
    inflateEnd(&stream);
    if (used > FREYA_HTTP_RESPONSE_LIMIT) {
        free(out);
        return NULL;
    }
    out[used] = '\0';
    *length_out = used;
    return out;
}

static char *brotli_body(const char *data, size_t length,
                         size_t *length_out) {
    BrotliDecoderState *state =
        BrotliDecoderCreateInstance(NULL, NULL, NULL);
    char *out = NULL;
    size_t capacity = 0;
    size_t used = 0;
    const uint8_t *next_in = (const uint8_t *)data;
    size_t available_in = length;
    if (state == NULL) {
        return NULL;
    }
    for (;;) {
        uint8_t *next_out;
        size_t available_out;
        BrotliDecoderResult code;
        if (used == capacity) {
            size_t next = capacity == 0 ? 8192 : capacity * 2;
            char *grown;
            if (next > FREYA_HTTP_RESPONSE_LIMIT + 1) {
                next = FREYA_HTTP_RESPONSE_LIMIT + 1;
            }
            if (next == capacity) {
                BrotliDecoderDestroyInstance(state);
                free(out);
                return NULL;
            }
            grown = (char *)realloc(out, next);
            if (grown == NULL) {
                BrotliDecoderDestroyInstance(state);
                free(out);
                return NULL;
            }
            out = grown;
            capacity = next;
        }
        next_out = (uint8_t *)(out + used);
        available_out = capacity - used;
        code = BrotliDecoderDecompressStream(
            state, &available_in, &next_in, &available_out,
            &next_out, NULL);
        used = capacity - available_out;
        if (code == BROTLI_DECODER_RESULT_SUCCESS) {
            break;
        }
        if (code != BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT) {
            /* Corrupt, truncated, or trailing garbage. */
            BrotliDecoderDestroyInstance(state);
            free(out);
            return NULL;
        }
        if (used > FREYA_HTTP_RESPONSE_LIMIT) {
            BrotliDecoderDestroyInstance(state);
            free(out);
            return NULL;
        }
    }
    BrotliDecoderDestroyInstance(state);
    if (available_in != 0 || used > FREYA_HTTP_RESPONSE_LIMIT) {
        free(out);
        return NULL;
    }
    out[used] = '\0';
    *length_out = used;
    return out;
}

/* Decodes one coding layer. Returns the new buffer or NULL
   with a static message in *error_out. */
static char *decode_one(const char *coding, size_t coding_length,
                        int accepted_mask, char *body,
                        size_t body_length, size_t *length_out,
                        const char **error_out) {
    char *decoded = NULL;
    if (freya_http_range_equal_ci(coding, coding_length,
                                  "identity")) {
        *length_out = body_length;
        return body;
    }
    if (freya_http_range_equal_ci(coding, coding_length, "gzip") ||
        freya_http_range_equal_ci(coding, coding_length, "x-gzip")) {
        if ((accepted_mask & FREYA_ENCODING_GZIP) == 0) {
            *error_out =
                "response content-encoding gzip was not accepted";
            return NULL;
        }
        decoded = inflate_body(body, body_length, 15 + 16,
                               length_out);
    } else if (freya_http_range_equal_ci(coding, coding_length,
                                         "deflate")) {
        if ((accepted_mask & FREYA_ENCODING_DEFLATE) == 0) {
            *error_out =
                "response content-encoding deflate was not "
                "accepted";
            return NULL;
        }
        decoded = inflate_body(body, body_length, 15, length_out);
        if (decoded == NULL) {
            decoded = inflate_body(body, body_length, -15,
                                   length_out);
        }
    } else if (freya_http_range_equal_ci(coding, coding_length,
                                         "br")) {
        if ((accepted_mask & FREYA_ENCODING_BR) == 0) {
            *error_out =
                "response content-encoding br was not accepted";
            return NULL;
        }
        decoded = brotli_body(body, body_length, length_out);
    } else {
        *error_out = "response content-encoding is not supported";
        return NULL;
    }
    if (decoded == NULL) {
        *error_out = "response content-encoding body is corrupt";
        return NULL;
    }
    free(body);
    return decoded;
}

int freya_http_decode_body(char **headers, size_t header_count,
                           int accepted_mask, char **body_io,
                           size_t *length_io,
                           const char **error_out) {
    /* Collect the coding list across every Content-Encoding
       header in wire order. Codings were applied in listed
       order, so decoding runs in reverse. */
    const char *codings[16];
    size_t coding_lengths[16];
    size_t coding_count = 0;
    size_t i;
    *error_out = NULL;
    for (i = 0; i < header_count; i++) {
        const char *line = headers[i];
        const char *colon = strchr(line, ':');
        const char *at;
        if (colon == NULL ||
            !freya_http_range_equal_ci(
                line, (size_t)(colon - line), "content-encoding")) {
            continue;
        }
        at = colon + 1;
        while (*at != '\0') {
            const char *comma = strchr(at, ',');
            size_t length = comma == NULL
                                ? strlen(at)
                                : (size_t)(comma - at);
            while (length > 0 && (at[0] == ' ' || at[0] == '\t')) {
                at++;
                length--;
            }
            while (length > 0 &&
                   (at[length - 1] == ' ' ||
                    at[length - 1] == '\t')) {
                length--;
            }
            if (length > 0) {
                if (coding_count >= 16) {
                    *error_out =
                        "response has too many content codings";
                    return 0;
                }
                codings[coding_count] = at;
                coding_lengths[coding_count] = length;
                coding_count++;
            }
            if (comma == NULL) {
                break;
            }
            at = comma + 1;
        }
    }
    for (i = coding_count; i > 0; i--) {
        char *decoded = decode_one(
            codings[i - 1], coding_lengths[i - 1], accepted_mask,
            *body_io, *length_io, length_io, error_out);
        if (decoded == NULL) {
            return 0;
        }
        *body_io = decoded;
    }
    return 1;
}
