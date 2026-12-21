#ifndef FREYA_VM_NET_H
#define FREYA_VM_NET_H

#include "vm/internal.h"
#include "net/net_internal.h"

/* Networking std dispatch. The transport engine lives in
   src/net/ behind include/freya/cpp_support.h, shared with
   generated C++ programs; this header is only the VM edge:
   capability checks and Freya value conversion.
 *
 * Ownership: freya_vm_net_call consumes the owned args it is
 * given (argc of them, in declaration order) and returns an
 * owned Result value, or void after recording a capability
 * error. Callers must not release the args again. */

/* Err variant of the Result enum at enum_index. */
FreyaValue freya_net_err(FreyaVm *vm, size_t enum_index,
                         const char *message);

/* NUL-terminated copy of a Freya string; embedded NUL bytes
   make it NULL, since a host or URL with one is never valid
   here. The caller frees the copy. */
char *freya_net_string_copy(FreyaValue value);

/* Converts https.request arguments (argc of them, in the
   documented order) into an owned request. Does not consume
   the values. Returns 1 on success; on failure returns 0
   with a static message in *error_out and the request left
   clean. */
int freya_http_request_from_values(FreyaValue *args, size_t argc,
                                   FreyaHttpRequest *out,
                                   const char **error_out);

/* Converts a finished result into the Freya Result value:
   Ok(body), or Ok((status, headers, body, cookies, version))
   when full is set (https.request_full), and
   Err(message) on failure. Consumes the result fields
   either way. */
FreyaValue freya_http_result_value(FreyaVm *vm, size_t enum_index,
                                   FreyaHttpResult *result,
                                   int full);

/* HTTP std dispatch (vm_http.c): consumes args like
   freya_vm_net_call. */
FreyaValue freya_vm_http_call(FreyaVm *vm, FreyaStdFn id,
                              size_t argc, size_t enum_index,
                              FreyaValue *args, FreyaSpan span);

FreyaValue freya_vm_net_call(FreyaVm *vm, FreyaStdFn id,
                             size_t argc, size_t enum_index,
                             FreyaValue *args, FreyaSpan span);

#endif
