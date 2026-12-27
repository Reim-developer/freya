#ifndef FREYA_HTTP_CURL_INTERNAL_H
#define FREYA_HTTP_CURL_INTERNAL_H

#include "net/http_internal.h"

#include "curl/curl.h"

/* Shared internals of the libcurl wrapper, split by
 * responsibility so no file owns the whole client:
 *
 *   http_curl.c   policy mapping: URL and proxy
 *                 validation, trust roots, transfer
 *                 prepare, the synchronous drive, and
 *                 finish (error mapping and result
 *                 shape).
 *   http_multi.c  the multi handle and transfer
 *                 lifecycle: socket and timer callback
 *                 forwarding, add and remove, deadline
 *                 expiry, and transfer free.
 *
 * This header is the only place the transfer layout is
 * named; http_internal.h keeps both handles opaque to
 * the reactor. */

typedef struct {
    char *blob; /* malloc'd PEM, or NULL */
    const char *file; /* borrowed path, or NULL */
} TrustRoots;

typedef struct {
    int kind; /* CURLPROXY_* value, or -1 for direct */
    int is_https;
    char *text; /* normalized proxy URL */
    const char *no_proxy; /* borrowed, env-selected only */
} ProxyChoice;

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

/* One-time libcurl global setup with the mbedTLS backend
   pinned; 0 is a setup failure, never a silent switch. */
int freya_http_ensure_curl(void);
void freya_http_trust_roots_free(TrustRoots *roots);
void freya_http_proxy_choice_free(ProxyChoice *choice);
void freya_http_transfer_clear_headers(
    FreyaHttpTransfer *transfer);
/* Marks transfers libcurl finished as done; the
   synchronous drive and the socket/timer actions share
   it. Defined in http_multi.c. */
void freya_http_multi_drain_done(FreyaHttpMulti *multi);

#endif
