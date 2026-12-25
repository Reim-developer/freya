#ifndef FREYA_ALLOC_H
#define FREYA_ALLOC_H

#include <stddef.h>

/* Fatal allocation helpers, internal to the implementation.
 *
 * Out of memory is not recoverable in Freya: the arena, the
 * runtime heap, and the compiler/VM buffers have no failure
 * channel, so allocation failure (or a size that overflows
 * size_t arithmetic, which callers check before allocating)
 * prints the catalog E1008 line ("freya: error[E1008]: out
 * of memory", with the code spelled by the diagnostic
 * catalog, not by a literal here) and exits the process
 * with status 2. Every fatal allocation failure goes
 * through these functions so the message and status stay
 * identical everywhere; a caller that must clean up or
 * return a status instead prints the same line with
 * freya_oom_report and then does so. Recoverable "out of
 * memory" error values (Result channels, error_out
 * strings) are not this behavior and stay literal at
 * their call sites. A size of 0 allocates 1 byte, so the
 * result is never NULL. */
void freya_oom(void);
void freya_oom_report(void);
void *freya_xmalloc(size_t size);
void *freya_xrealloc(void *ptr, size_t size);

#endif
