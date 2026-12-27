#define _POSIX_C_SOURCE 200809L

#include "vm/net.h"

#include <stdlib.h>
#include <string.h>

#include "core/alloc.h"
#include "freya/gc.h"

/* Async HTTPS: get_async, get_ca_async, request_async, and
 * request_full_async on the libcurl multi handle behind
 * the reactor (vm_reactor_curl.c owns readiness;
 * http_curl.c owns libcurl and the transfer policy), with
 * the synchronous std/https Result contract unchanged:
 * same validation, redirect budget and downgrade rule,
 * proxy and cookie policy, response caps, timeouts, and
 * error text, because prepare and finish are shared with
 * the synchronous drive. The transfer never queues on
 * the libuv threadpool, so a saturated pool cannot delay
 * it and concurrent transfers are bounded by sockets.
 *
 * The operation is a primitive future; its first poll
 * converts the arguments, prepares the transfer, and adds
 * it to the reactor's multi handle, and later polls take
 * the result once the reactor enqueues the future at
 * completion. Cancellation removes the easy handle from
 * the multi handle mid-transfer for real, and VM destroy
 * detaches the state while the heap is whole. Everything
 * runs on the loop thread: no callback runs Freya code,
 * so exactly one of completion and cancellation wins by
 * scheduler poll order.
 */

enum {
    SLOT_AUX = FREYA_FUT_SLOT_AUX,
    SLOT_ENUM_INDEX = 9
};

typedef struct {
    FreyaVm *vm;
    FreyaValue future; /* not owned; the wait retains it */
    size_t enum_index;
    int full; /* Success((status, headers, body, cookies,
                 version)) */
    FreyaHttpRequest request; /* borrowed by the transfer
                                 until it ends */
    FreyaHttpsWait *wait;
} HttpsState;

static void https_state_free(HttpsState *state) {
    freya_http_request_free(&state->request);
    free(state);
}

/* Detach at VM destroy: the reactor already removed the
   transfer, so the request borrow ended; void the slot
   and drop the state while the heap is whole. */
static void https_state_detach(void *argument) {
    HttpsState *state = (HttpsState *)argument;
    state->future.array->items[SLOT_AUX] = freya_value_void();
    https_state_free(state);
}

static int https_complete(HttpsState *state,
                          FreyaHttpResult *result) {
    FreyaVm *vm = state->vm;
    FreyaValue future = state->future;
    FreyaValue value = freya_http_result_value(
        vm, state->enum_index, result, state->full);
    future.array->items[SLOT_AUX] = freya_value_void();
    https_state_free(state);
    freya_vm_future_complete(vm, future, value);
    return 1;
}

static int https_complete_failure(HttpsState *state,
                                  const char *message) {
    FreyaVm *vm = state->vm;
    FreyaValue future = state->future;
    FreyaValue value =
        freya_net_err(vm, state->enum_index, message);
    future.array->items[SLOT_AUX] = freya_value_void();
    https_state_free(state);
    freya_vm_future_complete(vm, future, value);
    return 1;
}

/* Builds the request from the primitive aux: [url, ca]
   for the legacy GET forms (an empty ca string means
   system roots), the twenty-one http_request arguments,
   or those twenty-one plus a trailing full-result flag.
   Returns 1 with the state ready to start, 0 with the
   future already completed as a Failure. */
static int https_state_build(FreyaVm *vm, FreyaValue future,
                             FreyaValue aux, HttpsState *state) {
    const char *error = NULL;
    state->vm = vm;
    state->future = future;
    state->enum_index =
        (size_t)future.array->items[SLOT_ENUM_INDEX]
            .integer_value;
    if (aux.array->length == 2) {
        FreyaValue url = aux.array->items[0];
        FreyaValue ca = aux.array->items[1];
        /* The legacy async forms are https-only, like
           their synchronous counterparts. */
        if (url.string->length < 8 ||
            memcmp(url.string->data, "https://", 8) != 0) {
            https_complete_failure(
                state,
                "https_get requires an https:// URL; "
                "use https::get_any_scheme for plain HTTP");
            return 0;
        }
        state->request.method =
            (char *)freya_xrealloc(NULL, 4);
        memcpy(state->request.method, "GET", 4);
        state->request.url = (char *)freya_xrealloc(
            NULL, url.string->length + 1);
        memcpy(state->request.url, url.string->data,
               url.string->length + 1);
        state->request.body = (char *)freya_xrealloc(NULL, 1);
        state->request.body[0] = '\0';
        state->request.accept_encoding =
            (char *)freya_xrealloc(
                NULL, sizeof "gzip, deflate, br");
        memcpy(state->request.accept_encoding,
               "gzip, deflate, br", sizeof "gzip, deflate, br");
        if (ca.string->length > 0) {
            state->request.ca_pem = (char *)freya_xrealloc(
                NULL, ca.string->length + 1);
            memcpy(state->request.ca_pem, ca.string->data,
                   ca.string->length + 1);
        }
    } else if (!freya_http_request_from_values(
                   aux.array->items,
                   aux.array->length == 22 ? 21
                                           : aux.array->length,
                   &state->request, &error)) {
        https_complete_failure(state, error);
        return 0;
    }
    state->full = aux.array->length == 22;
    return 1;
}

int freya_vm_https_async_poll(FreyaVm *vm, FreyaValue future) {
    FreyaValue aux = future.array->items[SLOT_AUX];
    HttpsState *state;
    if (aux.kind == FREYA_TYPE_ARRAY) {
        FreyaHttpResult early;
        const char *error = NULL;
        int started;
        state = (HttpsState *)freya_xrealloc(NULL, sizeof *state);
        memset(state, 0, sizeof *state);
        if (!https_state_build(vm, future, aux, state)) {
            freya_value_release(aux);
            return 1;
        }
        future.array->items[SLOT_AUX] =
            freya_value_ptr(state);
        freya_value_release(aux);
        started = freya_vm_reactor_https_start(
            vm, future, &state->request, state,
            https_state_detach, &state->wait, &early, &error);
        if (started == 0) {
            return https_complete(state, &early);
        }
        if (started < 0) {
            return https_complete_failure(state, error);
        }
        if (!freya_vm_reactor_https_is_done(state->wait)) {
            return 0;
        }
        /* Finished during the kick: take the result in
           this same poll instead of waiting a turn. */
    } else {
        state = (HttpsState *)freya_value_as_ptr(aux);
        if (!freya_vm_reactor_https_is_done(state->wait)) {
            return 0;
        }
    }
    {
        FreyaHttpResult result;
        freya_vm_reactor_https_take_result(state->wait,
                                           &result);
        state->wait = NULL;
        return https_complete(state, &result);
    }
}

void freya_vm_https_async_cancel(FreyaVm *vm, FreyaValue future) {
    FreyaValue aux = future.array->items[SLOT_AUX];
    if (aux.kind == FREYA_TYPE_PTR) {
        HttpsState *state = (HttpsState *)freya_value_as_ptr(aux);
        future.array->items[SLOT_AUX] = freya_value_void();
        if (state->wait != NULL) {
            freya_vm_reactor_https_cancel(state->wait);
            state->wait = NULL;
        }
        https_state_free(state);
    } else {
        future.array->items[SLOT_AUX] = freya_value_void();
        freya_value_release(aux);
    }
    freya_vm_future_fail(vm, future, "task cancelled", 1);
}
