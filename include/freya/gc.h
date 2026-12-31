#ifndef FREYA_GC_H
#define FREYA_GC_H

#include <stddef.h>
#include <stdint.h>

#include "freya/value.h"

/* Automatic cycle collection on top of reference counting.
 *
 * The collector is Bacon-Rajan trial deletion (Bacon & Rajan,
 * "Concurrent Cycle Collection in Reference Counted Systems", 2001),
 * specialized to Freya's heap: arrays are the only objects that can
 * participate in a reference cycle, because strings are leaves and
 * struct values are copied by value (a struct field can point back
 * to an array, but the struct storage itself is owned exclusively by
 * its containing value). Edges therefore run from an array through
 * its elements, descending into struct fields, to other arrays.
 *
 * When an array's reference count is decremented but does not reach
 * zero it becomes a possible root and is buffered. Collection trial-
 * deletes the subgraph reachable from the buffered roots: each gray
 * object's trial count starts at its reference count and is
 * decremented once per internal edge. A gray object whose trial
 * count stays above zero has a reference from outside the subgraph
 * (a variable, frame, temporary, or another live object) and it and
 * its descendants are live. Gray objects left at zero are reachable
 * only from each other and are collected.
 *
 * Because every owned reference contributes to the reference count,
 * temporaries alive mid-expression are external references and
 * survive collection. Acyclic objects are still freed immediately
 * when their count reaches zero, without waiting for collection.
 *
 * That accounting holds only while the heap graph matches the
 * counts: every heap slot must hold exactly the owned reference it
 * contributes. Collection can run synchronously inside a release,
 * so overwriting a heap slot must store the new value (or void)
 * before releasing the old one. Releasing first leaves a stale
 * edge that trial deletion subtracts a second time, collecting a
 * cycle that is still live through another reference.
 *
 * Dead storage may be pooled for reuse (see value.c). A pooled
 * array is never a possible root and carries no color or trial
 * state into its next life: the release path removes it from
 * the roots buffer before pooling, collected white arrays were
 * removed when the collector took its snapshot, and reuse
 * reinitializes every header field. No allocation runs inside a
 * collection, so pooled storage is never handed out while the
 * collector still walks the subgraph it came from.
 *
 * Collection runs automatically when the possible-roots buffer
 * reaches the root threshold (default 256), or after an
 * allocation interval while roots are pending (4096 allocations,
 * scaling with half the live heap so collection stays amortized
 * against large live collections), and once at program exit.
 * Single-threaded: no atomic counts, no concurrent collection. */

/* Suspended generator state layout, shared by the VM (which
   creates and resumes it) and the collector (which must
   recognize it in the heap graph to run deferred cleanups when
   the iterator is dropped). The tag distinguishes a generator
   state from every other iterator state array; the program
   pointer identifies which compiled program's function indices
   the deferred closures name, so a finalizer only ever runs on
   a VM for that program. */
enum {
    FREYA_GEN_SLOT_KIND = 0,
    FREYA_GEN_SLOT_STACK = 1,
    FREYA_GEN_SLOT_STACK_COUNT = 2,
    FREYA_GEN_SLOT_FUNCTION = 3,
    FREYA_GEN_SLOT_IP = 4,
    FREYA_GEN_SLOT_STATE = 5,
    FREYA_GEN_SLOT_DEFERS = 6,
    FREYA_GEN_SLOT_PROGRAM = 7,
    FREYA_GEN_SLOT_TAG = 8,
    FREYA_GEN_SLOTS = 9
};
#define FREYA_GENERATOR_STATE_TAG INT64_C(0x465245594147454e)
/* FREYA_ITER_GENERATOR in freya/bytecode.h; duplicated here so
   the runtime layer does not depend on the bytecode header.
   vm_generator.c static-asserts the two agree. */
#define FREYA_GENERATOR_ITERATOR_KIND 10

/* Suspended future state slots the collector needs; the full
   layout is in vm_async.c. A dropped pending frame future is
   cancelled and its deferred cleanups run, like a dropped
   generator. */
enum {
    FREYA_FUT_SLOT_STATE = 0,
    FREYA_FUT_SLOT_STACK = 1,
    FREYA_FUT_SLOT_STACK_COUNT = 2,
    FREYA_FUT_SLOT_FUNCTION = 3,
    FREYA_FUT_SLOT_WAITING_ON = 6,
    FREYA_FUT_SLOT_PRIMITIVE = 7,
    FREYA_FUT_SLOT_AUX = 8,
    FREYA_FUT_SLOT_DEFERS = 14,
    FREYA_FUT_SLOT_PROGRAM = 15,
    FREYA_FUT_SLOT_TAG = 16,
    /* Task ownership state and completion order, appended
       after the tag so existing slot indices keep their
       meaning; see vm_async.c. */
    FREYA_FUT_SLOT_OWNERSHIP = 17,
    FREYA_FUT_SLOT_COMPLETED_AT = 18,
    FREYA_FUT_SLOTS = 19
};
#define FREYA_FUTURE_STATE_TAG INT64_C(0x4652455941465554)

/* One queued suspended-frame finalizer: the generator or
   future state (already marked done or cancelled, so a
   resurrected iterator pulls as exhausted and a resurrected
   task awaits as cancelled), its suspended stack, the future
   it was waiting on, and its deferred cleanup records. All
   values are owned by the queue record. */
typedef struct {
    FreyaValue state;
    FreyaValue stack;
    size_t stack_count;
    FreyaValue waiting;
    FreyaValue defers;
    const void *program;
    /* Enqueue order on this thread, from one. The VM drain
       uses it to run finalizers in queue order without
       nesting a finalizer that was already queued when the
       running cleanup started inside that cleanup. */
    uint64_t sequence;
} FreyaGeneratorFinalizer;

/* Deterministic drop: called by the value layer when an
   array-like object's reference count reaches zero, before its
   elements release. Returns 1 when the object is a suspended
   generator with deferred cleanups: its stack and cleanups
   move to the finalizer queue, the state survives with one
   queue-owned reference (so cleanup may resurrect it), and the
   caller must not release its elements or pool it. */
int freya_gc_extract_generator_drop(FreyaArray *array,
                                    FreyaTypeKind kind);
/* Takes the oldest queued finalizer for program, if any. */
int freya_gc_take_generator_finalizer(
    const void *program, FreyaGeneratorFinalizer *out);
/* Takes the oldest queued finalizer for program whose
   sequence is greater than after_sequence: the finalizers
   queued since a drain floor was taken. */
int freya_gc_take_generator_finalizer_after(
    const void *program, uint64_t after_sequence,
    FreyaGeneratorFinalizer *out);
/* The last sequence this thread assigned, or zero when no
   finalizer has ever queued. A drain floor is this value
   taken when a cleanup starts running. */
uint64_t freya_gc_finalizer_sequence(void);
int freya_gc_has_generator_finalizer(const void *program);
/* Address of this thread's queued-finalizer count, for the JIT
   context's pending check. Valid on the calling thread, which
   is the thread the VM run executes on. */
size_t *freya_gc_finalizer_pending_count(void);
/* Addresses of this thread's possible-roots count and root
   threshold, for the JIT context's inline release check: a
   decrement that leaves an already-buffered purple object
   below the threshold needs no collector hook call, and the
   generated code proves exactly that before skipping it. */
size_t *freya_gc_roots_count(void);
size_t *freya_gc_root_threshold(void);
/* Releases queued finalizers for program without running
   them. Only for memory-cap recovery, where the embedding VM
   is poisoned and cleanup allocation could breach again. */
void freya_gc_discard_generator_finalizers(const void *program);

/* Hooks called by the value layer. */
void freya_gc_on_array_decrement(FreyaArray *array);
void freya_gc_on_array_free(FreyaArray *array);
/* A uniquely owned array grew and moved; retarget its possible-
   root buffer entry, if any, from the old address to the new.
   The old address travels as an integer because the realloc may
   already have freed it: forming or passing the stale pointer
   is exactly what the sanitizers and newer GCC warn about. */
void freya_gc_on_array_move(uintptr_t from_address, FreyaArray *to);
void freya_gc_on_allocation(void);

/* Collect unreachable cycles now. Safe to call at any point where
   owned references are counted and every heap slot holds exactly
   the reference it contributes, including mid-expression; see the
   stale-edge invariant above. */
void freya_gc_collect(void);
/* Collects and frees this thread's collector state; worker
   threads call it before exiting. */
void freya_gc_thread_cleanup(void);

/* Test/diagnostic counters and controls, never shown in program
   output. A root threshold of 0 disables automatic collection
   (explicit freya_gc_collect still works); returns the previous
   threshold so tests can restore it. */
size_t freya_gc_collections(void);
size_t freya_gc_cycle_objects_collected(void);
size_t freya_gc_set_root_threshold(size_t threshold);

#endif
