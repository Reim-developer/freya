/* Real C counterpart for regression 194: the structures a
   Freya REPRESENTATION declaration mirrors, compiled by the
   platform C compiler so the offsets, padding, and ABI the
   test observes are the C compiler's, not Freya's claim. */
#include <stddef.h>
#include <stdint.h>

#if defined(_MSC_VER)
#define FREYA_HELPER_EXPORT __declspec(dllexport)
#else
#define FREYA_HELPER_EXPORT __attribute__((visibility("default")))
#endif

struct C24 {
    _Bool a;
    int64_t b;
    _Bool c;
};

#if defined(_MSC_VER)
#pragma pack(push, 1)
struct P10 {
    _Bool a;
    int64_t b;
    _Bool c;
};
struct PackedOuter {
    _Bool tag;
    int32_t x;
    int32_t y;
    _Bool tail;
};
struct PackedFloat {
    _Bool tag;
    float value;
};
#pragma pack(pop)
#else
struct __attribute__((packed)) P10 {
    _Bool a;
    int64_t b;
    _Bool c;
};
struct __attribute__((packed)) PackedOuter {
    _Bool tag;
    int32_t x;
    int32_t y;
    _Bool tail;
};
struct __attribute__((packed)) PackedFloat {
    _Bool tag;
    float value;
};
#endif

struct Inner {
    int32_t x;
    int32_t y;
};

struct Outer {
    _Bool tag;
    struct Inner inner;
    int64_t tail;
};

struct OuterPackedInner {
    _Bool tag;
    struct P10 inner;
    int64_t tail;
};

struct FloatPair {
    float a;
    float b;
};

FREYA_HELPER_EXPORT int64_t freya_repr_c24_offsets(void) {
    return (int64_t)offsetof(struct C24, b) * 100 +
           (int64_t)offsetof(struct C24, c) * 10 +
           (int64_t)sizeof(struct C24);
}

FREYA_HELPER_EXPORT int64_t freya_repr_c24_sum(struct C24 value) {
    return value.a * 100000 + value.b + value.c * 1000;
}

FREYA_HELPER_EXPORT struct C24 freya_repr_c24_make(int64_t b) {
    struct C24 value = {1, b, 1};
    return value;
}

FREYA_HELPER_EXPORT int64_t freya_repr_p10_offsets(void) {
    return (int64_t)offsetof(struct P10, b) * 100 +
           (int64_t)offsetof(struct P10, c) * 10 +
           (int64_t)sizeof(struct P10);
}

FREYA_HELPER_EXPORT int64_t freya_repr_p10_sum(struct P10 value) {
    return value.a * 100000 + value.b + value.c * 1000;
}

FREYA_HELPER_EXPORT struct P10 freya_repr_p10_make(int64_t b) {
    struct P10 value = {1, b, 0};
    return value;
}

FREYA_HELPER_EXPORT double freya_repr_transparent_double(double x) {
    return x * 2.0;
}

FREYA_HELPER_EXPORT float freya_repr_transparent_float(float x) {
    return x + 0.5f;
}

FREYA_HELPER_EXPORT int64_t freya_repr_transparent_int(int64_t x) {
    return x + 1;
}

FREYA_HELPER_EXPORT int64_t freya_repr_inner_sum(struct Inner value) {
    return value.x * 100 + value.y;
}

FREYA_HELPER_EXPORT int64_t freya_repr_outer_sum(struct Outer value) {
    return value.tag * 100000 + value.inner.x * 100 +
           value.inner.y + value.tail +
           (int64_t)sizeof(struct Outer);
}

FREYA_HELPER_EXPORT struct Outer freya_repr_outer_make(int64_t tail) {
    struct Outer value = {1, {3, 4}, tail};
    return value;
}

FREYA_HELPER_EXPORT int64_t
freya_repr_packed_outer_sum(struct PackedOuter value) {
    return value.tag * 100000 + value.x * 100 + value.y +
           value.tail * 1000 + (int64_t)sizeof(struct PackedOuter);
}

FREYA_HELPER_EXPORT int64_t freya_repr_outer_packed_inner_sum(
    struct OuterPackedInner value) {
    return value.tag * 100000 + value.inner.a * 10000 +
           value.inner.b + value.inner.c * 1000 + value.tail +
           (int64_t)sizeof(struct OuterPackedInner);
}

FREYA_HELPER_EXPORT double
freya_repr_packed_float_sum(struct PackedFloat value) {
    return value.tag + value.value + (double)sizeof(struct PackedFloat);
}

FREYA_HELPER_EXPORT struct PackedFloat
freya_repr_packed_float_make(float x) {
    struct PackedFloat value = {1, x};
    return value;
}

FREYA_HELPER_EXPORT double
freya_repr_float_pair_sum(struct FloatPair value) {
    return value.a + value.b;
}

FREYA_HELPER_EXPORT struct FloatPair
freya_repr_float_pair_make(float x) {
    struct FloatPair value = {x, x + 1.0f};
    return value;
}

FREYA_HELPER_EXPORT int64_t freya_repr_wrapper_int(int64_t x) {
    return x * 3;
}

FREYA_HELPER_EXPORT double freya_repr_wrapper_double(double x) {
    return x * 3.0;
}

FREYA_HELPER_EXPORT int64_t freya_repr_spill_packed(
    int64_t a, int64_t b, int64_t c, int64_t d, int64_t e,
    int64_t f, int64_t g, int64_t h, struct P10 value,
    _Bool flag, int64_t tail) {
    return a + b + c + d + e + f + g + h + value.b +
           flag * 1000 + tail;
}

FREYA_HELPER_EXPORT double freya_repr_spill_float_pair(
    double a, double b, double c, double d, double e, double f,
    struct FloatPair value) {
    return a + b + c + d + e + f + value.a + value.b;
}

#if defined(_MSC_VER)
#include <stdarg.h>
FREYA_HELPER_EXPORT int64_t freya_repr_variadic_packed(
    struct P10 value, ...) {
    va_list args;
    int number;
    double real;
    va_start(args, value);
    number = va_arg(args, int);
    real = va_arg(args, double);
    va_end(args);
    return value.b + number + (int64_t)real;
}
#else
FREYA_HELPER_EXPORT int64_t freya_repr_variadic_packed(
    struct P10 value, ...) {
    __builtin_va_list args;
    int number;
    double real;
    __builtin_va_start(args, value);
    number = __builtin_va_arg(args, int);
    real = __builtin_va_arg(args, double);
    __builtin_va_end(args);
    return value.b + number + (int64_t)real;
}
#endif
