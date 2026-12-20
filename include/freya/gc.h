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
