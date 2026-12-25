#ifndef FREYA_RUNTIME_GC_INTERNAL_H
#define FREYA_RUNTIME_GC_INTERNAL_H

#include <stddef.h>

/* Internal to the runtime and the VM dispatch loop: the
   per-thread count of queued generator-drop finalizers
   (gc.c owns it). The VM checks it inline after every
   bytecode instruction and only calls the drain when a
   finalizer is actually pending; before this, every
   instruction paid two cross-TU calls (drain, then the
   queue scan) to learn the queue was empty. The count is
   the queue length itself, not a mirror flag, so it cannot
   drift from the queue: enqueue, take, and discard all
   update it in gc.c. A nonzero count for another program
   still routes through the drain, which filters by program
   exactly as before. */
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
