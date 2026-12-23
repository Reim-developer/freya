#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "net/http_internal.h"

/* HTTP framing fuzzing: hostile bytes as a complete raw
   response (status line, headers, chunked or length
   framing, trailers, interim 1xx responses), as a URL, and
   as a proxy string. A server is untrusted input with a
   socket; framing confusion here is request smuggling
   there. The parsers are the internal ones the client
   itself calls, not a reimplementation. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    char *response = (char *)malloc(size + 1);
    char *text = (char *)malloc(size + 1);
    if (response == NULL || text == NULL) {
        free(response);
        free(text);
        return 0;
    }
    memcpy(response, data, size);
    response[size] = '\0';
    memcpy(text, data, size);
    text[size] = '\0';
    {
        HopResult hop;
        memset(&hop, 0, sizeof hop);
        /* Takes ownership of response. */
        freya_http_parse_response(response, size, "GET", &hop);
        freya_http_hop_free(&hop);
    }
    {
        FreyaUrl url;
        const char *error = NULL;
        memset(&url, 0, sizeof url);
        if (freya_http_parse_url(text, &url, &error)) {
            freya_http_url_free(&url);
        }
    }
    {
        FreyaProxyKind kind;
        FreyaUrl url;
        const char *error = NULL;
        memset(&url, 0, sizeof url);
        if (freya_http_parse_proxy(text, 1, &kind, &url,
                                   &error)) {
            freya_http_url_free(&url);
        }
    }
    free(text);
    return 0;
}
