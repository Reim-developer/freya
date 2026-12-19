#ifndef FREYA_CHECKED_H
#define FREYA_CHECKED_H

#include <stdint.h>

/* Checked int64 arithmetic: returns nonzero on overflow and
   leaves *result unspecified. Uses compiler builtins where
   available (GCC, Clang) and a portable formulation elsewhere
   (MSVC), with identical semantics. */
static inline int freya_add_overflows(int64_t a, int64_t b,
                                      int64_t *result) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_add_overflow(a, b, result);
#else
    if ((b > 0 && a > INT64_MAX - b) ||
        (b < 0 && a < INT64_MIN - b)) {
        return 1;
    }
    *result = a + b;
    return 0;
#endif
}

static inline int freya_sub_overflows(int64_t a, int64_t b,
                                      int64_t *result) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_sub_overflow(a, b, result);
#else
    if ((b < 0 && a > INT64_MAX + b) ||
        (b > 0 && a < INT64_MIN + b)) {
        return 1;
    }
    *result = a - b;
    return 0;
#endif
}

static inline int freya_mul_overflows(int64_t a, int64_t b,
                                      int64_t *result) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_mul_overflow(a, b, result);
#else
    if (a == 0 || b == 0) {
        *result = 0;
        return 0;
    }
    if (a == -1 && b == INT64_MIN) {
        return 1;
    }
    if (b == -1 && a == INT64_MIN) {
        return 1;
    }
    if (a > 0 && b > 0 && a > INT64_MAX / b) {
        return 1;
    }
    if (a > 0 && b < 0 && b < INT64_MIN / a) {
        return 1;
    }
    if (a < 0 && b > 0 && a < INT64_MIN / b) {
        return 1;
    }
    if (a < 0 && b < 0 && a < INT64_MAX / b) {
        return 1;
    }
    *result = a * b;
    return 0;
#endif
}

#endif
