#ifndef FREYA_GC_H
#define FREYA_GC_H

#include <stddef.h>

#include "runtime/value.h"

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
 * Collection runs automatically when the possible-roots buffer
 * reaches the root threshold (default 256), or after an
 * allocation interval while roots are pending (4096 allocations,
 * scaling with half the live heap so collection stays amortized
 * against large live collections), and once at program exit.
 * Single-threaded: no atomic counts, no concurrent collection. */

/* Hooks called by the value layer. */
void freya_gc_on_array_decrement(FreyaArray *array);
void freya_gc_on_array_free(FreyaArray *array);
void freya_gc_on_allocation(void);

/* Collect unreachable cycles now. Safe to call at any point where
   owned references are counted, including mid-expression. */
void freya_gc_collect(void);

/* Test/diagnostic counters and controls, never shown in program
   output. A root threshold of 0 disables automatic collection
   (explicit freya_gc_collect still works); returns the previous
   threshold so tests can restore it. */
size_t freya_gc_collections(void);
size_t freya_gc_cycle_objects_collected(void);
size_t freya_gc_set_root_threshold(size_t threshold);

#endif
