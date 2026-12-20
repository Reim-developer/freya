#include <string.h>

#include "core/bytes.h"

/* Portable fallbacks for the byte kernels in src/core/asm/.
   These run on platforms without a kernel and serve as the
   differential reference for the kernels. */

int freya_ascii_case_fallback(const char *data, char *out,
                              size_t length, int upper) {
    size_t at;
    for (at = 0; at < length; at++) {
        unsigned char c = (unsigned char)data[at];
        if (c >= 0x80) {
            return 0;
        }
        if (upper) {
            out[at] = (char)(c >= 'a' && c <= 'z' ? c - 32 : c);
        } else {
            out[at] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c);
        }
    }
    return 1;
}

size_t freya_find_pair_fallback(const char *data, size_t length,
                                unsigned pair, size_t from,
                                size_t gap) {
    unsigned char first = (unsigned char)pair;
    unsigned char last = (unsigned char)(pair >> 8);
    size_t pos = from;
    if (gap >= length) {
        return (size_t)-1;
    }
    while (pos + gap < length) {
        const char *hit =
            (const char *)memchr(data + pos, first, length - gap - pos);
        if (hit == NULL) {
            return (size_t)-1;
        }
        pos = (size_t)(hit - data);
        if ((unsigned char)data[pos + gap] == last) {
            return pos;
        }
        pos++;
    }
    return (size_t)-1;
}

#ifndef FREYA_ASM_KERNELS
int freya_ascii_case(const char *data, char *out, size_t length,
                     int upper) {
    return freya_ascii_case_fallback(data, out, length, upper);
}

size_t freya_find_pair(const char *data, size_t length,
                       unsigned pair, size_t from, size_t gap) {
    return freya_find_pair_fallback(data, length, pair, from, gap);
}
#endif
