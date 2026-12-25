#ifndef FREYA_CORE_HEX_H
#define FREYA_CORE_HEX_H

#include <stddef.h>

/* The one lowercase hex table and digit parser, header-only
   because the generated-program support library
   (freya_cpp_support) is deliberately standalone and must
   not link the compiler core for a 16-byte table. Every
   other user reaches these through core/util.h. */

static inline char freya_hex_digit(unsigned value) {
    static const char digits[] = "0123456789abcdef";
    return digits[value & 15];
}

/* Writes 2*length digits and a NUL terminator into out,
   which must hold 2*length + 1 bytes. */
static inline void freya_hex_encode(const unsigned char *bytes,
                                    size_t length, char *out) {
    size_t i;
    for (i = 0; i < length; i++) {
        out[i * 2] = freya_hex_digit(bytes[i] >> 4);
        out[i * 2 + 1] = freya_hex_digit(bytes[i]);
    }
    out[length * 2] = '\0';
}

/* 0..15 for 0-9, a-f, and A-F; -1 otherwise. */
static inline int freya_hex_digit_value(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

#endif
