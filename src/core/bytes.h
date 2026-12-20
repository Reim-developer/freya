#ifndef FREYA_BYTES_H
#define FREYA_BYTES_H

#include <stddef.h>

/* Byte-string kernels shared by the VM string methods. Each is
   implemented by a hand-written assembly kernel on x86-64 and
   ARM64 (src/core/asm/, SSE2 and NEON respectively, both
   baseline instruction sets; MASM twins for Windows x86-64)
   and by the portable fallback elsewhere. The kernels and
   fallbacks are differential-tested against each other; the
   fallback symbols are exposed for that test. No kernel reads
   or writes outside its length-bounded buffers, and each
   touches only caller-saved registers. */

/* Case-maps data[0..length) into out and returns 1 when every
   byte is ASCII: upper maps a-z to A-Z, otherwise A-Z maps to
   a-z, and every other byte is unchanged. When any byte is
   non-ASCII the return is 0 and out is unspecified, so the
   caller redoes the mapping on the codepoint path. The buffers
   may be identical but must not partially overlap. */
int freya_ascii_case(const char *data, char *out, size_t length,
                     int upper);
int freya_ascii_case_fallback(const char *data, char *out,
                              size_t length, int upper);

/* Smallest position at or after from with
   data[position] == first and data[position + gap] == last,
   where pair packs first | last << 8 and gap is at least 1.
   Returns (size_t)-1 when there is no such position. This is
   the candidate filter for substring search when the needle's
   first byte is frequent but its first/last pair is rare. */
size_t freya_find_pair(const char *data, size_t length,
                       unsigned pair, size_t from, size_t gap);
size_t freya_find_pair_fallback(const char *data, size_t length,
                                unsigned pair, size_t from,
                                size_t gap);

#endif
