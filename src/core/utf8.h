#ifndef FREYA_UTF8_H
#define FREYA_UTF8_H

#include <stddef.h>
#include <stdint.h>

/* UTF-8 helpers shared by the lexer, checker, VM, and stdlib.
   Freya strings are always valid UTF-8: every value entering the
   program is validated, so decode functions may assume validity.
   A character is one Unicode scalar value (a codepoint, not a grapheme
   cluster). */

static inline int freya_utf8_is_scalar(uint32_t codepoint) {
    return codepoint <= 0x10FFFF &&
           !(codepoint >= 0xD800 && codepoint <= 0xDFFF);
}

/* Decode the codepoint at data[0..length). Returns its byte length,
   or 0 when the bytes are not one valid scalar encoding. */
static inline size_t freya_utf8_decode(const char *data, size_t length,
                                       uint32_t *codepoint_out) {
    unsigned char first;
    size_t extra;
    uint32_t codepoint;
    size_t i;
    if (length == 0) return 0;
    first = (unsigned char)data[0];
    if (first < 0x80) {
        *codepoint_out = first;
        return 1;
    }
    if ((first & 0xE0) == 0xC0) {
        extra = 1;
        codepoint = first & 0x1F;
        if (codepoint < 2) return 0; /* overlong */
    } else if ((first & 0xF0) == 0xE0) {
        extra = 2;
        codepoint = first & 0x0F;
    } else if ((first & 0xF8) == 0xF0) {
        extra = 3;
        codepoint = first & 0x07;
    } else {
        return 0;
    }
    if (length <= extra) return 0;
    for (i = 1; i <= extra; i++) {
        unsigned char next = (unsigned char)data[i];
        if ((next & 0xC0) != 0x80) return 0;
        codepoint = (codepoint << 6) | (next & 0x3F);
    }
    if ((extra == 2 && codepoint < 0x800) ||
        (extra == 3 && codepoint < 0x10000) ||
        !freya_utf8_is_scalar(codepoint)) {
        return 0;
    }
    *codepoint_out = codepoint;
    return extra + 1;
}

/* Byte offset of the first invalid encoding, or (size_t)-1.
   Defined in utf8.c: an all-ASCII input (the common case at the
   JSON and file boundaries) is proven a word at a time instead
   of decoding every byte. */
size_t freya_utf8_invalid_offset(const char *data, size_t length);

/* Whether every byte is ASCII. Case mapping and reverse take
   byte loops on ASCII input and the codepoint path otherwise.
   Implemented by a hand-written assembly kernel on x86-64 and
   ARM64 (src/core/asm/, SSE2 and NEON respectively) and by the
   portable fallback elsewhere; the two are
   differential-tested. The kernel never reads outside
   data[0..length) and touches only caller-saved registers. */
int freya_utf8_is_ascii(const char *data, size_t length);
int freya_utf8_is_ascii_fallback(const char *data, size_t length);

static inline int freya_utf8_is_valid(const char *data, size_t length) {
    return freya_utf8_invalid_offset(data, length) == (size_t)-1;
}

/* Encode a scalar into out[4]; returns the byte length. */
static inline size_t freya_utf8_encode(uint32_t codepoint, char *out) {
    if (codepoint < 0x80) {
        out[0] = (char)codepoint;
        return 1;
    }
    if (codepoint < 0x800) {
        out[0] = (char)(0xC0 | (codepoint >> 6));
        out[1] = (char)(0x80 | (codepoint & 0x3F));
        return 2;
    }
    if (codepoint < 0x10000) {
        out[0] = (char)(0xE0 | (codepoint >> 12));
        out[1] = (char)(0x80 | ((codepoint >> 6) & 0x3F));
        out[2] = (char)(0x80 | (codepoint & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (codepoint >> 18));
    out[1] = (char)(0x80 | ((codepoint >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((codepoint >> 6) & 0x3F));
    out[3] = (char)(0x80 | (codepoint & 0x3F));
    return 4;
}

/* Counts codepoints in valid UTF-8: one per byte whose top two
   bits are not 10 (a continuation byte). Implemented by a
   hand-written assembly kernel on x86-64 and ARM64 (src/core/asm/,
   SSE2 and NEON respectively, both baseline instruction sets)
   and by the portable fallback elsewhere; the two are
   differential-tested against each other. The kernel never reads
   outside data[0..length) and touches only caller-saved
   registers. freya_utf8_count_fallback is the portable
   implementation, exposed for that test. */
size_t freya_utf8_count(const char *data, size_t length);
size_t freya_utf8_count_fallback(const char *data, size_t length);

/* Byte offset of the index-th codepoint, or length when index
   is the codepoint count. Returns (size_t)-1 when index is past
   the count. Input is valid UTF-8. Implemented by the assembly
   kernels in src/core/asm/ where available and by the portable
   fallback elsewhere; the two are differential-tested. */
size_t freya_utf8_offset(const char *data, size_t length,
                         size_t index);
size_t freya_utf8_offset_fallback(const char *data, size_t length,
                                  size_t index);

/* Unicode whitespace (the White_Space property): the Zs, Zl,
   and Zp categories plus the ASCII controls U+0009..U+000D and
   U+0085. Backed by utf8proc categories in utf8.c; the tables
   are library-owned, never hand-rolled. */
int freya_utf8_is_space(uint32_t codepoint);

/* Terminal cell width of one codepoint (utf8proc_charwidth):
   2 for wide (East Asian Wide/Fullwidth and most emoji), 0 for
   combining marks, format controls, and other non-printables,
   1 otherwise. */
int freya_utf8_char_width(uint32_t codepoint);

/* Full Unicode case mapping (the Unicode Default Case
   Conversion, locale-independent) of data[0..length): returns
   a malloc'd buffer the caller frees, with the byte length in
   *length_out. Mappings may change the codepoint count (sharp
   s uppercases to "SS", U+0130 lowercases to "i" plus U+0307)
   and lowercasing applies the Final_Sigma context rule.
   Simple mappings, categories, and width come from utf8proc
   (Unicode 18.0.0); utf8proc exposes no full upper/lower API
   (only simple one-to-one mapping and case folding, which is
   not lowercasing: it folds sharp s to "ss"), so the
   unconditional multi-codepoint mappings are the
   SpecialCasing.txt delta table in utf8.c. Input is valid
   UTF-8 by the string invariant; an invalid byte is copied
   verbatim so the function is total and never crashes on
   hostile bytes. */
char *freya_utf8_case_map(const char *data, size_t length,
                          int upper, size_t *length_out);

#endif
