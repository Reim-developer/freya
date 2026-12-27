#define _POSIX_C_SOURCE 200809L

#include "vm/net.h"
#include "net/http_internal.h"

#include <stdlib.h>
#include <string.h>

/* HTTP std dispatch: converts Freya values to the transport
   request the support library executes (src/net/http.c) and the
   result back to Freya values. The engine itself never sees a
   Freya value; the VM reaches the engine through
   include/freya/support.h. */

/* Argument order, shared by https.request and
   https::request_async and documented in
   docs/stdlib/https.md:
     0 method, 1 url, 2 headers (ARRAY OF string), 3 body,
     4 max_redirects, 5 allow_https_downgrade, 6 ca_pem,
     7 proxy_url, 8 proxy_username, 9 proxy_password,
     10 use_env_proxy, 11 connect_timeout_ms,
     12 read_timeout_ms, 13 total_timeout_ms,
     14 http_version ("auto", "1.1", or "2"),
     15 accept_encoding, 16 client_cert_pem,
     17 client_key_pem, 18 use_cookie_jar,
     19 cookie_jar (ARRAY OF string), 20 allow_ntlm_proxy_auth. */
#define FREYA_HTTP_REQUEST_ARGC 21

static int copy_string_array(FreyaValue value, char ***out,
                             size_t *count_out,
                             const char **error_out) {
    size_t i;
    *out = NULL;
    *count_out = 0;
    if (value.kind != FREYA_TYPE_ARRAY) {
        *error_out = "http_request argument is not valid text";
        return 0;
    }
    *count_out = value.array->length;
    if (*count_out == 0) {
        return 1;
    }
    *out = (char **)calloc(*count_out, sizeof **out);
    if (*out == NULL) {
        *error_out = "out of memory";
        return 0;
    }
    for (i = 0; i < *count_out; i++) {
        (*out)[i] = freya_net_string_copy(value.array->items[i]);
        if ((*out)[i] == NULL) {
            *error_out = "http_request argument is not valid text";
            return 0;
        }
    }
    return 1;
}

int freya_http_request_from_values(FreyaValue *args, size_t argc,
                                   FreyaHttpRequest *out,
                                   const char **error_out) {
    char *version = NULL;
    memset(out, 0, sizeof *out);
    *error_out = NULL;
    if (argc != FREYA_HTTP_REQUEST_ARGC) {
        *error_out = "http_request argument count is invalid";
        return 0;
    }
    out->method = freya_net_string_copy(args[0]);
    out->url = freya_net_string_copy(args[1]);
    if (!copy_string_array(args[2], &out->headers,
                           &out->header_count, error_out)) {
        goto fail;
    }
    if (args[3].kind == FREYA_TYPE_STRING) {
        /* The body is bytes: embedded NULs are data here,
           unlike every other field. */
        out->body = freya_http_copy_range(args[3].string->data,
                               args[3].string->length);
        out->body_length = args[3].string->length;
    }
    out->max_redirects = args[4].integer_value;
    out->allow_https_downgrade = args[5].boolean_value;
    out->ca_pem = freya_net_string_copy(args[6]);
    out->proxy_url = freya_net_string_copy(args[7]);
    out->proxy_username = freya_net_string_copy(args[8]);
    out->proxy_password = freya_net_string_copy(args[9]);
    out->use_env_proxy = args[10].boolean_value;
    out->connect_timeout_ms = args[11].integer_value;
    out->read_timeout_ms = args[12].integer_value;
    out->total_timeout_ms = args[13].integer_value;
    version = freya_net_string_copy(args[14]);
    out->accept_encoding = freya_net_string_copy(args[15]);
    out->client_cert_pem = freya_net_string_copy(args[16]);
    out->client_key_pem = freya_net_string_copy(args[17]);
    out->use_cookie_jar = args[18].boolean_value;
    if (!copy_string_array(args[19], &out->cookie_jar,
                           &out->cookie_jar_count, error_out)) {
        goto fail;
    }
    out->allow_ntlm_proxy_auth = args[20].boolean_value;
    if (out->method == NULL || out->url == NULL ||
        out->body == NULL || version == NULL ||
        out->ca_pem == NULL ||
        out->proxy_url == NULL || out->proxy_username == NULL ||
        out->proxy_password == NULL || version == NULL ||
        out->accept_encoding == NULL ||
        out->client_cert_pem == NULL ||
        out->client_key_pem == NULL) {
        *error_out = "http_request argument is not valid text";
        goto fail;
    }
    if (strcmp(version, "auto") == 0 || version[0] == '\0') {
        out->http_version = FREYA_HTTP_VERSION_AUTO;
    } else if (strcmp(version, "1.1") == 0) {
        out->http_version = FREYA_HTTP_VERSION_11;
    } else if (strcmp(version, "2") == 0) {
        out->http_version = FREYA_HTTP_VERSION_2;
    } else {
        *error_out = "http_version must be \"auto\", \"1.1\", "
                     "or \"2\"";
        goto fail;
    }
    free(version);
    return 1;
fail:
    free(version);
    freya_http_request_free(out);
    return 0;
}

FreyaValue freya_http_result_value(FreyaVm *vm, size_t enum_index,
                                   FreyaHttpResult *result,
                                   int full) {
    FreyaValue value;
    if (result->error != NULL) {
        value = freya_net_err(vm, enum_index, result->error);
        freya_http_result_free(result);
        return value;
    }
    if (!full) {
        value = freya_vm_result_value(
            vm, enum_index, 1,
            freya_value_string(result->body, result->body_length));
        freya_http_result_free(result);
        return value;
    }
    {
        /* Success((status, headers, body, cookies, version)):
           headers are "Name: value" lines in wire order,
           cookies the updated jar entries, version the
           negotiated protocol. */
        FreyaValue tuple = freya_value_tuple(5);
        FreyaValue headers =
            freya_value_array(result->header_count);
        FreyaValue cookies =
            freya_value_array(result->cookie_count);
        size_t i;
        for (i = 0; i < result->header_count; i++) {
            headers.array->items[i] = freya_value_string(
                result->headers[i], strlen(result->headers[i]));
        }
        for (i = 0; i < result->cookie_count; i++) {
            cookies.array->items[i] = freya_value_string(
                result->cookies[i], strlen(result->cookies[i]));
        }
        tuple.tuple_fields[0] = freya_value_integer(result->status);
        tuple.tuple_fields[1] = headers;
        tuple.tuple_fields[2] =
            freya_value_string(result->body, result->body_length);
        tuple.tuple_fields[3] = cookies;
        tuple.tuple_fields[4] = freya_value_string(
            result->version == NULL ? "HTTP/1.1" : result->version,
            strlen(result->version == NULL ? "HTTP/1.1"
                                           : result->version));
        value = freya_vm_result_value(vm, enum_index, 1, tuple);
        freya_http_result_free(result);
        return value;
    }
}

FreyaValue freya_vm_http_call(FreyaVm *vm, FreyaStdFn id,
                              size_t argc, size_t enum_index,
                              FreyaValue *args, FreyaSpan span) {
    size_t i;
    (void)span;
    if (id == FREYA_STD_HTTP_REQUEST ||
        id == FREYA_STD_HTTP_REQUEST_FULL) {
        FreyaHttpRequest request;
        FreyaHttpResult result;
        const char *error = NULL;
        int converted =
            freya_http_request_from_values(args, argc, &request,
                                          &error);
        for (i = 0; i < argc; i++) {
            freya_value_release(args[i]);
        }
        if (!converted) {
            return freya_net_err(vm, enum_index, error);
        }
        freya_http_request_execute(&request, &result);
        freya_http_request_free(&request);
        return freya_http_result_value(
            vm, enum_index, &result,
            id == FREYA_STD_HTTP_REQUEST_FULL);
    }
    {
        FreyaHttpResult result;
        const char *url = args[0].string->data;
        size_t url_length = args[0].string->length;
        const char *ca = id == FREYA_STD_HTTPS_GET_CA
                             ? args[1].string->data
                             : NULL;
        size_t ca_length = id == FREYA_STD_HTTPS_GET_CA
                               ? args[1].string->length
                               : 0;
        /* The legacy GET semantics, including the URL text and
           scheme checks, live in the support library so the VM
           and generated programs cannot drift. The argument
           strings are borrowed for the call. */
        freya_http_legacy_get(url, url_length, ca, ca_length,
                              id == FREYA_STD_HTTPS_GET_CA,
                              id != FREYA_STD_HTTP_GET, 0,
                              &result);
        for (i = 0; i < argc; i++) {
            freya_value_release(args[i]);
        }
        return freya_http_result_value(vm, enum_index, &result, 0);
    }
}
