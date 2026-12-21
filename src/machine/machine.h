#ifndef FREYA_MACHINE_H
#define FREYA_MACHINE_H

#include <stddef.h>
#include <stdint.h>

/* Declarative machine description: one table per target naming
   the registers, the calling convention, the SIMD width and
   feature set, and the instruction-selection patterns the
   backends may lower to SIMD or assembly kernels.

   Consumers:
   - Kernel dispatch (kernels.c) selects a pattern only when
     the runtime feature check passes and the input reaches
     the pattern's minimum length; below it the portable
     scalar path runs, because dispatch and vector setup cost
     more than they save.
   - The C++ code generator recognizes the same patterns in
     IR (array contains, iterator sum over an array) and emits
     the runtime-template kernel calls; the generated program
     re-checks CPU features at run time, since it may run on a
     different machine than it was generated on.
   - The JIT reads the description for the target it emits
     for: register names, argument registers, and the SIMD
     baseline its emitters may assume without a feature check.

   Invariants: a pattern is listed only with a kernel whose
   result is identical to the scalar semantics for every
   input, including overflow and NaN behavior; a kernel that
   cannot prove that carries its proof obligation in its
   contract (see the bounded sum below). Kernels touch only
   caller-saved registers, never read or write outside their
   length-bounded buffers, and preserve the ABI stack
   alignment they are entered with. */

typedef enum {
    FREYA_FEATURE_NONE = 0,
    FREYA_FEATURE_SSE2 = 1u << 0, /* x86-64 baseline */
    FREYA_FEATURE_AVX2 = 1u << 1, /* runtime-checked */
    FREYA_FEATURE_NEON = 1u << 2  /* ARM64 baseline */
} FreyaFeature;

typedef enum {
    FREYA_MACHINE_PATTERN_I64_CONTAINS,
    FREYA_MACHINE_PATTERN_F64_CONTAINS,
    FREYA_MACHINE_PATTERN_I64_SUM_BOUNDED,
    FREYA_MACHINE_PATTERN_ASCII_CASE,
    FREYA_MACHINE_PATTERN_FIND_PAIR,
    FREYA_MACHINE_PATTERN_COUNT
} FreyaMachinePatternId;

typedef struct {
    FreyaMachinePatternId id;
    const char *name;
    /* Minimum input length where the kernel beats scalar in
       A/B measurement; below it dispatch selects scalar. */
    size_t min_length;
    /* Feature the kernel requires beyond the baseline, or
       FREYA_FEATURE_NONE for the baseline kernel. */
    FreyaFeature feature;
    /* Vector width in bits the kernel processes per step. */
    int simd_width_bits;
} FreyaMachinePattern;

typedef struct {
    const char *name;          /* "x86_64", "arm64", "portable" */
    const char *const *registers;
    size_t register_count;
    /* Integer argument registers in order, per ABI. */
    const char *const *arg_registers_sysv;
    const char *const *arg_registers_windows;
    size_t arg_register_count;
    const char *stack_pointer;
    const char *frame_pointer;
    /* Baseline SIMD width every target of this kind has. */
    int simd_width_bits;
    FreyaFeature baseline_features;
    const FreyaMachinePattern *patterns;
    size_t pattern_count;
} FreyaMachineDesc;

/* The description for the target this binary was built for. */
const FreyaMachineDesc *freya_machine_desc(void);
/* Descriptions by name, for tests and documentation checks;
   NULL for an unknown name. */
const FreyaMachineDesc *freya_machine_desc_named(const char *name);
/* Runtime CPU features: baseline plus whatever the processor
   and OS actually support (AVX2 needs OSXSAVE and XCR0 YMM
   state, not just the CPUID bit). Cached after first call. */
FreyaFeature freya_machine_features(void);
/* The pattern to use for id at this length on this machine,
   or NULL when scalar is selected. */
const FreyaMachinePattern *freya_machine_select(FreyaMachinePatternId id,
                                         size_t length);

/* Kernels. Each has a portable fallback with identical
   semantics, exposed for differential tests. */

/* 1 when value occurs in data[0..length). Exact for every
   input; NaN never matches, including itself. */
int freya_kernel_contains_i64(const int64_t *data, size_t length,
                              int64_t value);
int freya_kernel_contains_i64_fallback(const int64_t *data,
                                       size_t length, int64_t value);
int freya_kernel_contains_f64(const double *data, size_t length,
                              double value);
int freya_kernel_contains_f64_fallback(const double *data,
                                       size_t length, double value);

/* Sum of data[0..length) when the bounded proof holds: every
   |value| <= bound and length * bound <= INT64_MAX, so no
   prefix sum can overflow and the reassociated vector sum
   equals the checked scalar sum. Returns 1 and stores the
   sum, or 0 when the proof does not hold and the caller must
   run the checked scalar loop (which reports the overflow
   the scalar semantics require). */
int freya_kernel_sum_i64_bounded(const int64_t *data, size_t length,
                                 int64_t bound, int64_t *out);
int freya_kernel_sum_i64_bounded_fallback(const int64_t *data,
                                          size_t length,
                                          int64_t bound,
                                          int64_t *out);

#endif
