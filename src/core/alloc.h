#ifndef FREYA_ALLOC_H
#define FREYA_ALLOC_H

#include <stddef.h>

/* Fatal allocation helpers, internal to the implementation. Out of
   memory is not recoverable: allocation failure, or a size overflowing
   size_t arithmetic (checked by callers before allocating), prints the
   catalog E1008 line and exits with status 2. Every fatal allocation
   failure goes through these functions so the message and status stay
   identical; a caller that must clean up or return a status prints the
   same line with freya_oom_report and then does so. Recoverable out-
   of-memory error values are not this behavior and stay literal at
   their call sites. A size of 0 allocates 1 byte, so the result is
   never NULL. */
void freya_oom(void);
void freya_oom_report(void);
void *freya_xmalloc(size_t size);
void *freya_xrealloc(void *ptr, size_t size);

#endif
