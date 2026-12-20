#ifndef FREYA_VM_NET_H
#define FREYA_VM_NET_H

#include "vm/internal.h"

/* Networking primitives (vm_net.c): TCP handles and the
   HTTP/HTTPS GET client behind std.tcp_*, std.http_get,
   std.https_get, and std.https_get_ca.

   Ownership: freya_vm_net_call consumes the owned args it is
   given (argc of them, in declaration order) and returns an
   owned Result value, or void after recording a capability
   error. Callers must not release the args again.

   TLS is mbedTLS, never hand-rolled. Certificate verification
   is always required: there is no insecure mode. The trust
   roots are, in order, an explicit CA bundle in PEM form when
   the caller passes one, the file named by SSL_CERT_FILE when
   set, and the platform root store. When no roots can be
   loaded the request fails instead of falling back. */

/* One HTTP(S) GET, transport only: no Freya values cross this
   boundary, so the async worker thread can run it off the
   event loop. Exactly one of body/error is non-NULL on return;
   both are malloc'd and owned by the caller. ca_pem is NULL
   for system roots and is only consulted for https URLs. */
typedef struct {
    char *body;
    size_t body_length;
    char *error;
} FreyaHttpResult;

void freya_vm_http_get_url(const char *url, const char *ca_pem,
                           FreyaHttpResult *result_out);

FreyaValue freya_vm_net_call(FreyaVm *vm, FreyaStdFn id,
                             size_t enum_index, FreyaValue *args,
                             FreyaSpan span);

#endif
