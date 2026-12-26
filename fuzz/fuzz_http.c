#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "net/http_internal.h"

/* HTTP policy-input fuzzing: hostile bytes as a URL and
   as a proxy string, through the wrapper's validation
   entry points. URL parsing itself is libcurl's and is
   fuzzed upstream; what is fuzzed here is the explicit
   policy mapping around it, before any socket opens. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    char *text = (char *)malloc(size + 1);
    if (text == NULL) {
        return 0;
    }
    memcpy(text, data, size);
    text[size] = '\0';
    {
        int is_https = 0;
        char *host = NULL;
        int port = 0;
        const char *error = NULL;
        if (freya_http_check_url(text, &is_https, &host, &port,
                                 &error)) {
            free(host);
        }
    }
    {
        int kind = -1;
        int is_https_proxy = 0;
        const char *error = NULL;
        (void)freya_http_check_proxy(text, 1, &kind,
                                     &is_https_proxy, &error);
    }
    free(text);
    return 0;
}
