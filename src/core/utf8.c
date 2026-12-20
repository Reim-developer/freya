#include <stdint.h>
#include <string.h>

#include "core/utf8.h"

/* Portable UTF-8 codepoint count. A codepoint starts at every
   byte whose top two bits are not 10, so counting is length minus
   continuation bytes; the word-at-a-time loop finds continuation
   bytes with the classic zero-byte test applied to
   (word & 0xc0..) ^ 0x80... This is the fallback on platforms
   without an assembly kernel and the differential reference for
   the kernels in src/core/asm/. */
size_t freya_utf8_count_fallback(const char *data, size_t length) {
    size_t at = 0;
    size_t count = 0;
    while (at + 8 <= length) {
        uint64_t word;
        uint64_t marked;
        uint64_t zero;
        memcpy(&word, data + at, 8);
        marked = (word & UINT64_C(0xC0C0C0C0C0C0C0C0)) ^
                 UINT64_C(0x8080808080808080);
        /* 0x80 in each byte lane that was a continuation byte. */
        zero = (marked - UINT64_C(0x0101010101010101)) & ~marked &
               UINT64_C(0x8080808080808080);
        /* Horizontal sum of the lane markers. */
        zero = (zero >> 7) & UINT64_C(0x0101010101010101);
        count += 8 - (size_t)((zero * UINT64_C(0x0101010101010101)) >>
                              56);
        at += 8;
    }
    while (at < length) {
        if (((unsigned char)data[at] & 0xC0) != 0x80) {
            count++;
        }
        at++;
    }
    return count;
}

int freya_utf8_is_ascii_fallback(const char *data,
                                 size_t length) {
    size_t at = 0;
    while (at + 8 <= length) {
        uint64_t word;
        memcpy(&word, data + at, sizeof word);
        if ((word & UINT64_C(0x8080808080808080)) != 0) {
            return 0;
        }
        at += 8;
    }
    while (at < length) {
        if ((unsigned char)data[at] >= 0x80) {
            return 0;
        }
        at++;
    }
    return 1;
}

size_t freya_utf8_invalid_offset(const char *data, size_t length) {
    size_t at = 0;
    /* ASCII fast path: OR whole words; a word with no high bit
       set is eight valid one-byte encodings. The first word with
       a high bit falls into the exact decoder below, starting at
       that word, so the reported offset is unchanged. */
    while (at + 8 <= length) {
        uint64_t word;
        memcpy(&word, data + at, sizeof word);
        if ((word & UINT64_C(0x8080808080808080)) != 0) {
            break;
        }
        at += 8;
    }
    while (at < length) {
        uint32_t codepoint;
        size_t step =
            freya_utf8_decode(data + at, length - at, &codepoint);
        if (step == 0) {
            return at;
        }
        at += step;
    }
    return (size_t)-1;
}

/* Portable codepoint offset: count start bytes a word at a
   time until the word that crosses the index, then walk bytes.
   A start byte is any byte whose top two bits are not 10. */
size_t freya_utf8_offset_fallback(const char *data, size_t length,
                                  size_t index) {
    size_t at = 0;
    size_t seen = 0;
    while (at + 8 <= length && seen < index) {
        uint64_t word;
        uint64_t marked;
        uint64_t zero;
        size_t starts;
        memcpy(&word, data + at, sizeof word);
        marked = (word & UINT64_C(0xC0C0C0C0C0C0C0C0)) ^
                 UINT64_C(0x8080808080808080);
        zero = (marked - UINT64_C(0x0101010101010101)) & ~marked &
               UINT64_C(0x8080808080808080);
        zero = (zero >> 7) & UINT64_C(0x0101010101010101);
        starts = 8 - (size_t)((zero * UINT64_C(0x0101010101010101)) >>
                              56);
        if (seen + starts > index) {
            break;
        }
        seen += starts;
        at += 8;
    }
    while (at < length) {
        if (((unsigned char)data[at] & 0xC0) != 0x80) {
            if (seen == index) {
                return at;
            }
            seen++;
        }
        at++;
    }
    return seen == index ? length : (size_t)-1;
}

#ifndef FREYA_ASM_KERNELS
int freya_utf8_is_ascii(const char *data, size_t length) {
    return freya_utf8_is_ascii_fallback(data, length);
}

size_t freya_utf8_count(const char *data, size_t length) {
    return freya_utf8_count_fallback(data, length);
}

size_t freya_utf8_offset(const char *data, size_t length,
                         size_t index) {
    return freya_utf8_offset_fallback(data, length, index);
}
#endif
