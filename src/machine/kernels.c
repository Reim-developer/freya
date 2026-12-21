#include "machine/machine.h"

#include <string.h>

/* SIMD kernels selected through the machine description.
   The portable fallbacks are the reference semantics; the
   vector paths must match them for every input, and the
   differential test checks that over hostile lengths and
   values. Assembly twins of the baseline kernels live in
   src/core/asm/ (i64_contains, i64_sum_bounded) for the
   targets that assemble them; the intrinsics here cover the
   runtime-dispatched AVX2 path and every other target. */

int freya_kernel_contains_i64_fallback(const int64_t *data,
                                       size_t length,
                                       int64_t value) {
    size_t i;
    for (i = 0; i < length; i++) {
        if (data[i] == value) return 1;
    }
    return 0;
}

int freya_kernel_contains_f64_fallback(const double *data,
                                       size_t length,
                                       double value) {
    size_t i;
    for (i = 0; i < length; i++) {
        if (data[i] == value) return 1;
    }
    return 0;
}

static int sum_proof_holds(const int64_t *data, size_t length,
                           int64_t bound) {
    size_t i;
    if (bound < 0) return 0;
    if (bound > 0 && length > (size_t)(INT64_MAX / bound)) {
        return 0;
    }
    for (i = 0; i < length; i++) {
        if (data[i] > bound || data[i] < -bound) return 0;
    }
    return 1;
}

int freya_kernel_sum_i64_bounded_fallback(const int64_t *data,
                                          size_t length,
                                          int64_t bound,
                                          int64_t *out) {
    int64_t total = 0;
    size_t i;
    if (!sum_proof_holds(data, length, bound)) return 0;
    for (i = 0; i < length; i++) {
        total += data[i];
    }
    *out = total;
    return 1;
}

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>

#if defined(__GNUC__) || defined(__clang__)
#define FREYA_TARGET_AVX2 __attribute__((target("avx2")))
#else
#define FREYA_TARGET_AVX2
#endif

FREYA_TARGET_AVX2
static int contains_i64_avx2(const int64_t *data, size_t length,
                             int64_t value) {
    __m256i needle = _mm256_set1_epi64x(value);
    size_t i = 0;
    for (; i + 16 <= length; i += 16) {
        __m256i eq0 = _mm256_cmpeq_epi64(
            _mm256_loadu_si256((const __m256i *)(data + i)),
            needle);
        __m256i eq1 = _mm256_cmpeq_epi64(
            _mm256_loadu_si256((const __m256i *)(data + i + 4)),
            needle);
        __m256i eq2 = _mm256_cmpeq_epi64(
            _mm256_loadu_si256((const __m256i *)(data + i + 8)),
            needle);
        __m256i eq3 = _mm256_cmpeq_epi64(
            _mm256_loadu_si256((const __m256i *)(data + i + 12)),
            needle);
        if (_mm256_movemask_epi8(_mm256_or_si256(
                _mm256_or_si256(eq0, eq1),
                _mm256_or_si256(eq2, eq3)))) {
            return 1;
        }
    }
    for (; i + 4 <= length; i += 4) {
        if (_mm256_movemask_epi8(_mm256_cmpeq_epi64(
                _mm256_loadu_si256((const __m256i *)(data + i)),
                needle))) {
            return 1;
        }
    }
    return freya_kernel_contains_i64_fallback(data + i,
                                              length - i, value);
}

FREYA_TARGET_AVX2
static int contains_f64_avx2(const double *data, size_t length,
                             double value) {
    __m256d needle = _mm256_set1_pd(value);
    size_t i = 0;
    for (; i + 4 <= length; i += 4) {
        /* Ordered equal: NaN lanes compare false, matching
           the scalar == semantics exactly. */
        if (_mm256_movemask_pd(_mm256_cmp_pd(
                _mm256_loadu_pd(data + i), needle,
                _CMP_EQ_OQ))) {
            return 1;
        }
    }
    return freya_kernel_contains_f64_fallback(data + i,
                                              length - i, value);
}

FREYA_TARGET_AVX2
static int64_t sum_i64_avx2(const int64_t *data, size_t length) {
    __m256i acc0 = _mm256_setzero_si256();
    __m256i acc1 = _mm256_setzero_si256();
    __m256i acc2 = _mm256_setzero_si256();
    __m256i acc3 = _mm256_setzero_si256();
    int64_t lanes[4];
    int64_t total;
    size_t i = 0;
    for (; i + 16 <= length; i += 16) {
        acc0 = _mm256_add_epi64(
            acc0, _mm256_loadu_si256((const __m256i *)(data + i)));
        acc1 = _mm256_add_epi64(acc1, _mm256_loadu_si256(
                                          (const __m256i *)(data +
                                                            i + 4)));
        acc2 = _mm256_add_epi64(acc2, _mm256_loadu_si256(
                                          (const __m256i *)(data +
                                                            i + 8)));
        acc3 = _mm256_add_epi64(acc3, _mm256_loadu_si256(
                                          (const __m256i *)(data +
                                                            i + 12)));
    }
    for (; i + 4 <= length; i += 4) {
        acc0 = _mm256_add_epi64(
            acc0, _mm256_loadu_si256((const __m256i *)(data + i)));
    }
    _mm256_storeu_si256(
        (__m256i *)lanes,
        _mm256_add_epi64(_mm256_add_epi64(acc0, acc1),
                         _mm256_add_epi64(acc2, acc3)));
    total = lanes[0] + lanes[1] + lanes[2] + lanes[3];
    for (; i < length; i++) {
        total += data[i];
    }
    return total;
}

#if !defined(FREYA_ASM_KERNELS)
static int contains_i64_sse2(const int64_t *data, size_t length,
                             int64_t value) {
    __m128i needle = _mm_set1_epi64x(value);
    size_t i = 0;
    for (; i + 2 <= length; i += 2) {
        /* SSE2 has no 64-bit compare (that is SSE4.1): compare
           32-bit halves and AND each pair together. */
        __m128i eq32 = _mm_cmpeq_epi32(
            _mm_loadu_si128((const __m128i *)(data + i)), needle);
        __m128i both = _mm_and_si128(
            eq32, _mm_shuffle_epi32(eq32, _MM_SHUFFLE(2, 3, 0, 1)));
        if (_mm_movemask_epi8(both)) {
            return 1;
        }
    }
    return freya_kernel_contains_i64_fallback(data + i,
                                              length - i, value);
}

#endif
static int contains_f64_sse2(const double *data, size_t length,
                             double value) {
    __m128d needle = _mm_set1_pd(value);
    size_t i = 0;
    for (; i + 2 <= length; i += 2) {
        if (_mm_movemask_pd(_mm_cmpeq_pd(
                _mm_loadu_pd(data + i), needle))) {
            return 1;
        }
    }
    return freya_kernel_contains_f64_fallback(data + i,
                                              length - i, value);
}

#if !defined(FREYA_ASM_KERNELS)
static int64_t sum_i64_sse2(const int64_t *data, size_t length) {
    __m128i acc0 = _mm_setzero_si128();
    __m128i acc1 = _mm_setzero_si128();
    int64_t lanes[2];
    int64_t total;
    size_t i = 0;
    for (; i + 4 <= length; i += 4) {
        acc0 = _mm_add_epi64(
            acc0, _mm_loadu_si128((const __m128i *)(data + i)));
        acc1 = _mm_add_epi64(acc1, _mm_loadu_si128(
                                       (const __m128i *)(data +
                                                         i + 2)));
    }
    for (; i + 2 <= length; i += 2) {
        acc0 = _mm_add_epi64(
            acc0, _mm_loadu_si128((const __m128i *)(data + i)));
    }
    _mm_storeu_si128((__m128i *)lanes, _mm_add_epi64(acc0, acc1));
    total = lanes[0] + lanes[1];
    for (; i < length; i++) {
        total += data[i];
    }
    return total;
}
#endif
#endif /* x86-64 */

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>

#if !defined(FREYA_ASM_KERNELS)
static int contains_i64_neon(const int64_t *data, size_t length,
                             int64_t value) {
    int64x2_t needle = vdupq_n_s64(value);
    size_t i = 0;
    for (; i + 2 <= length; i += 2) {
        uint64x2_t eq = vceqq_s64(vld1q_s64(data + i), needle);
        if (vgetq_lane_u64(eq, 0) | vgetq_lane_u64(eq, 1)) {
            return 1;
        }
    }
    return freya_kernel_contains_i64_fallback(data + i,
                                              length - i, value);
}

#endif
static int contains_f64_neon(const double *data, size_t length,
                             double value) {
    float64x2_t needle = vdupq_n_f64(value);
    size_t i = 0;
    for (; i + 2 <= length; i += 2) {
        uint64x2_t eq = vceqq_f64(vld1q_f64(data + i), needle);
        if (vgetq_lane_u64(eq, 0) | vgetq_lane_u64(eq, 1)) {
            return 1;
        }
    }
    return freya_kernel_contains_f64_fallback(data + i,
                                              length - i, value);
}

#if !defined(FREYA_ASM_KERNELS)
static int64_t sum_i64_neon(const int64_t *data, size_t length) {
    int64x2_t acc0 = vdupq_n_s64(0);
    int64x2_t acc1 = vdupq_n_s64(0);
    int64_t total;
    size_t i = 0;
    for (; i + 4 <= length; i += 4) {
        acc0 = vaddq_s64(acc0, vld1q_s64(data + i));
        acc1 = vaddq_s64(acc1, vld1q_s64(data + i + 2));
    }
    for (; i + 2 <= length; i += 2) {
        acc0 = vaddq_s64(acc0, vld1q_s64(data + i));
    }
    total = vgetq_lane_s64(acc0, 0) + vgetq_lane_s64(acc0, 1) +
            vgetq_lane_s64(acc1, 0) + vgetq_lane_s64(acc1, 1);
    for (; i < length; i++) {
        total += data[i];
    }
    return total;
}
#endif
#endif /* ARM64 */

#if defined(FREYA_ASM_KERNELS)
/* Baseline assembly twins (src/core/asm/), selected by the
   build on the targets that assemble them. */
int freya_asm_contains_i64(const int64_t *data, size_t length,
                           int64_t value);
int64_t freya_asm_sum_i64(const int64_t *data, size_t length);
#endif

int freya_kernel_contains_i64(const int64_t *data, size_t length,
                              int64_t value) {
    const FreyaMachinePattern *pattern =
        freya_machine_select(FREYA_MACHINE_PATTERN_I64_CONTAINS, length);
    if (pattern == NULL) {
        return freya_kernel_contains_i64_fallback(data, length,
                                                  value);
    }
#if defined(__x86_64__) || defined(_M_X64)
    if (pattern->simd_width_bits >= 256) {
        return contains_i64_avx2(data, length, value);
    }
#if defined(FREYA_ASM_KERNELS)
    return freya_asm_contains_i64(data, length, value);
#else
    return contains_i64_sse2(data, length, value);
#endif
#elif defined(__aarch64__) || defined(_M_ARM64)
#if defined(FREYA_ASM_KERNELS)
    return freya_asm_contains_i64(data, length, value);
#else
    return contains_i64_neon(data, length, value);
#endif
#else
    return freya_kernel_contains_i64_fallback(data, length, value);
#endif
}

int freya_kernel_contains_f64(const double *data, size_t length,
                              double value) {
    const FreyaMachinePattern *pattern =
        freya_machine_select(FREYA_MACHINE_PATTERN_F64_CONTAINS, length);
    if (pattern == NULL) {
        return freya_kernel_contains_f64_fallback(data, length,
                                                  value);
    }
#if defined(__x86_64__) || defined(_M_X64)
    if (pattern->simd_width_bits >= 256) {
        return contains_f64_avx2(data, length, value);
    }
    return contains_f64_sse2(data, length, value);
#elif defined(__aarch64__) || defined(_M_ARM64)
    return contains_f64_neon(data, length, value);
#else
    return freya_kernel_contains_f64_fallback(data, length, value);
#endif
}

int freya_kernel_sum_i64_bounded(const int64_t *data, size_t length,
                                 int64_t bound, int64_t *out) {
    const FreyaMachinePattern *pattern = freya_machine_select(
        FREYA_MACHINE_PATTERN_I64_SUM_BOUNDED, length);
    if (!sum_proof_holds(data, length, bound)) return 0;
    if (pattern == NULL) {
        return freya_kernel_sum_i64_bounded_fallback(data, length,
                                                     bound, out);
    }
#if defined(__x86_64__) || defined(_M_X64)
    if (pattern->simd_width_bits >= 256) {
        *out = sum_i64_avx2(data, length);
    } else {
#if defined(FREYA_ASM_KERNELS)
        *out = freya_asm_sum_i64(data, length);
#else
        *out = sum_i64_sse2(data, length);
#endif
    }
#elif defined(__aarch64__) || defined(_M_ARM64)
#if defined(FREYA_ASM_KERNELS)
    *out = freya_asm_sum_i64(data, length);
#else
    *out = sum_i64_neon(data, length);
#endif
#else
    return freya_kernel_sum_i64_bounded_fallback(data, length,
                                                 bound, out);
#endif
    return 1;
}
