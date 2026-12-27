#define _POSIX_C_SOURCE 200809L

#include "net/http_curl_internal.h"

#include <stdlib.h>
#include <string.h>

/* The libcurl multi handle and transfer lifecycle: socket
 * and timer callback forwarding to the reactor, add and
 * remove (removal is the real cancellation), completion
 * draining, Freya policy deadline expiry, and transfer
 * free. Policy mapping and result shape live in
 * http_curl.c; this file owns only driving. */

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
    if (!freya_http_ensure_curl()) {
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
void freya_http_multi_drain_done(FreyaHttpMulti *multi) {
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
    freya_http_proxy_choice_free(&transfer->proxy);
    freya_http_trust_roots_free(&transfer->roots);
    free(transfer->host);
    free(transfer->accepted_encoding);
    free(transfer->body.data);
    free(transfer->policy_error);
    freya_http_transfer_clear_headers(transfer);
    freya_http_result_free(&transfer->result);
    free(transfer);
}

