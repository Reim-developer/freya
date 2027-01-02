#ifndef FREYA_RUNTIME_GC_INTERNAL_H
#define FREYA_RUNTIME_GC_INTERNAL_H

#include <stddef.h>

/* Internal to the runtime and the VM dispatch loop: the per-thread
   count of queued generator-drop finalizers (gc.c owns it). The VM
   checks it inline after every bytecode instruction and calls the
   drain only when a finalizer is pending. The count is the queue
   length itself, not a mirror flag: enqueue, take, and discard all
   update it in gc.c. A nonzero count for another program still routes
   through the drain, which filters by program. */
#if defined(_MSC_VER)
#define FREYA_GC_INTERNAL_TLS __declspec(thread)
#else
#define FREYA_GC_INTERNAL_TLS __thread
#endif
extern FREYA_GC_INTERNAL_TLS size_t freya_gc_finalizer_pending;

static inline int freya_gc_finalizers_pending(void) {
    return freya_gc_finalizer_pending != 0;
}

#endif
