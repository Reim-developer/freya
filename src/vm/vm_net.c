#define _POSIX_C_SOURCE 200809L

#include "vm/net.h"

#include <stdlib.h>
#include <string.h>

/* Networking std dispatch: capability check and Freya value
   conversion around the transport in src/net/net.c, which
   generated C++ programs link through
   include/freya/cpp_support.h. */

FreyaValue freya_net_err(FreyaVm *vm, size_t enum_index,
                         const char *message) {
    return freya_vm_result_value(
        vm, enum_index, 0,
        freya_value_string(message, strlen(message)));
}

char *freya_net_string_copy(FreyaValue value) {
    char *copy;
    if (value.kind != FREYA_TYPE_STRING ||
        memchr(value.string->data, '\0', value.string->length) !=
            NULL) {
        return NULL;
    }
    copy = (char *)malloc(value.string->length + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, value.string->data, value.string->length);
    copy[value.string->length] = '\0';
    return copy;
}

/* ---------------------------------------------------------------- */
/* Freya std dispatch                                               */

FreyaValue freya_vm_net_call(FreyaVm *vm, FreyaStdFn id,
                             size_t argc, size_t enum_index,
                             FreyaValue *args, FreyaSpan span) {
    freya_net_init();
    if (!freya_vm_has_capability(vm, FREYA_CAP_NET, span,
                                 "std networking")) {
        size_t i;
        for (i = 0; i < argc; i++) {
            freya_value_release(args[i]);
        }
        return freya_value_void();
    }
    switch (id) {
    case FREYA_STD_HTTP_GET:
    case FREYA_STD_HTTPS_GET:
    case FREYA_STD_HTTPS_GET_CA:
    case FREYA_STD_HTTP_REQUEST:
    case FREYA_STD_HTTP_REQUEST_FULL:
        return freya_vm_http_call(vm, id, argc, enum_index, args,
                                  span);
    case FREYA_STD_TCP_CONNECT: {
        char *host = freya_net_string_copy(args[0]);
        int64_t port = args[1].int_value;
        const char *error = NULL;
        int64_t handle = 0;
        int ok;
        freya_value_release(args[0]);
        freya_value_release(args[1]);
        ok = freya_tcp_connect(host, port, &handle, &error);
        free(host);
        if (!ok) return freya_net_err(vm, enum_index, error);
        return freya_vm_result_value(vm, enum_index, 1,
                                     freya_value_int(handle));
    }
    case FREYA_STD_TCP_LISTEN: {
        int64_t port = args[0].int_value;
        const char *error = NULL;
        int64_t handle = 0;
        freya_value_release(args[0]);
        if (!freya_tcp_listen(port, &handle, &error)) {
            return freya_net_err(vm, enum_index, error);
        }
        return freya_vm_result_value(vm, enum_index, 1,
                                     freya_value_int(handle));
    }
    case FREYA_STD_TCP_ACCEPT: {
        int64_t listener = args[0].int_value;
        const char *error = NULL;
        int64_t handle = 0;
        freya_value_release(args[0]);
        if (!freya_tcp_accept(listener, &handle, &error)) {
            return freya_net_err(vm, enum_index, error);
        }
        return freya_vm_result_value(vm, enum_index, 1,
                                     freya_value_int(handle));
    }
    case FREYA_STD_TCP_READ: {
        int64_t handle = args[0].int_value;
        int64_t want = args[1].int_value;
        const char *error = NULL;
        char *buffer = NULL;
        size_t length = 0;
        FreyaValue value;
        freya_value_release(args[0]);
        freya_value_release(args[1]);
        if (!freya_tcp_read(handle, want, &buffer, &length,
                            &error)) {
            return freya_net_err(vm, enum_index, error);
        }
        value = freya_vm_result_value(
            vm, enum_index, 1,
            freya_value_string(buffer, length));
        free(buffer);
        return value;
    }
    case FREYA_STD_TCP_WRITE: {
        int64_t handle = args[0].int_value;
        const char *error = NULL;
        int64_t sent = 0;
        int ok = freya_tcp_write(
            handle, args[1].string->data, args[1].string->length,
            &sent, &error);
        freya_value_release(args[0]);
        freya_value_release(args[1]);
        if (!ok) return freya_net_err(vm, enum_index, error);
        return freya_vm_result_value(vm, enum_index, 1,
                                     freya_value_int(sent));
    }
    case FREYA_STD_TCP_LOCAL_PORT: {
        int64_t listener = args[0].int_value;
        const char *error = NULL;
        int64_t port = 0;
        freya_value_release(args[0]);
        if (!freya_tcp_local_port(listener, &port, &error)) {
            return freya_net_err(vm, enum_index, error);
        }
        return freya_vm_result_value(vm, enum_index, 1,
                                     freya_value_int(port));
    }
    case FREYA_STD_TCP_CLOSE:
        freya_tcp_close(args[0].int_value);
        freya_value_release(args[0]);
        return freya_value_void();
    case FREYA_STD_TLS_LISTEN: {
        /* A PEM text with an embedded NUL copies to NULL,
           which the engine refuses with the explicit-config
           diagnostic, exactly as generated C++ passes it. */
        char *cert_pem = freya_net_string_copy(args[1]);
        char *key_pem = freya_net_string_copy(args[2]);
        int64_t port = args[0].int_value;
        const char *error = NULL;
        int64_t handle = 0;
        int ok;
        freya_value_release(args[0]);
        freya_value_release(args[1]);
        freya_value_release(args[2]);
        ok = freya_tls_listen(port, cert_pem, key_pem, &handle,
                              &error);
        free(cert_pem);
        free(key_pem);
        if (!ok) return freya_net_err(vm, enum_index, error);
        return freya_vm_result_value(vm, enum_index, 1,
                                     freya_value_int(handle));
    }
    case FREYA_STD_TLS_ACCEPT: {
        int64_t listener = args[0].int_value;
        const char *error = NULL;
        int64_t handle = 0;
        freya_value_release(args[0]);
        if (!freya_tls_accept(listener, &handle, &error)) {
            return freya_net_err(vm, enum_index, error);
        }
        return freya_vm_result_value(vm, enum_index, 1,
                                     freya_value_int(handle));
    }
    case FREYA_STD_TLS_READ: {
        int64_t handle = args[0].int_value;
        int64_t want = args[1].int_value;
        const char *error = NULL;
        char *buffer = NULL;
        size_t length = 0;
        FreyaValue value;
        freya_value_release(args[0]);
        freya_value_release(args[1]);
        if (!freya_tls_read(handle, want, &buffer, &length,
                            &error)) {
            return freya_net_err(vm, enum_index, error);
        }
        value = freya_vm_result_value(
            vm, enum_index, 1,
            freya_value_string(buffer, length));
        free(buffer);
        return value;
    }
    case FREYA_STD_TLS_WRITE: {
        int64_t handle = args[0].int_value;
        const char *error = NULL;
        int64_t sent = 0;
        int ok = freya_tls_write(
            handle, args[1].string->data, args[1].string->length,
            &sent, &error);
        freya_value_release(args[0]);
        freya_value_release(args[1]);
        if (!ok) return freya_net_err(vm, enum_index, error);
        return freya_vm_result_value(vm, enum_index, 1,
                                     freya_value_int(sent));
    }
    case FREYA_STD_TLS_LOCAL_PORT: {
        int64_t listener = args[0].int_value;
        const char *error = NULL;
        int64_t port = 0;
        freya_value_release(args[0]);
        if (!freya_tls_local_port(listener, &port, &error)) {
            return freya_net_err(vm, enum_index, error);
        }
        return freya_vm_result_value(vm, enum_index, 1,
                                     freya_value_int(port));
    }
    case FREYA_STD_TLS_CLOSE:
        freya_tls_close(args[0].int_value);
        freya_value_release(args[0]);
        return freya_value_void();
    default:
        freya_vm_runtime_error(vm, span,
            FREYA_DIAG_RUNTIME_INVALID, "invalid std function");
        return freya_value_void();
    }
}
