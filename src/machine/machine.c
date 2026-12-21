#include "machine/machine.h"

#include <string.h>

#if defined(__x86_64__) || defined(_M_X64)
#define FREYA_MACHINE_X86_64 1
#else
#define FREYA_MACHINE_X86_64 0
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
#define FREYA_MACHINE_ARM64 1
#else
#define FREYA_MACHINE_ARM64 0
#endif

/* The pattern tables. Minimum lengths come from A/B
   measurement against the scalar paths (see
   docs/advanced/machine.md): below them the vector setup and
   dispatch cost more than the scalar loop. */
static const FreyaMachinePattern X86_64_PATTERNS[] = {
    {FREYA_MACHINE_PATTERN_I64_CONTAINS, "i64_contains", 16,
     FREYA_FEATURE_AVX2, 256},
    {FREYA_MACHINE_PATTERN_I64_CONTAINS, "i64_contains", 8,
     FREYA_FEATURE_NONE, 128},
    {FREYA_MACHINE_PATTERN_F64_CONTAINS, "f64_contains", 16,
     FREYA_FEATURE_AVX2, 256},
    {FREYA_MACHINE_PATTERN_F64_CONTAINS, "f64_contains", 8,
     FREYA_FEATURE_NONE, 128},
    {FREYA_MACHINE_PATTERN_I64_SUM_BOUNDED, "i64_sum_bounded", 16,
     FREYA_FEATURE_AVX2, 256},
    {FREYA_MACHINE_PATTERN_I64_SUM_BOUNDED, "i64_sum_bounded", 8,
     FREYA_FEATURE_NONE, 128},
    {FREYA_MACHINE_PATTERN_ASCII_CASE, "ascii_case", 32,
     FREYA_FEATURE_NONE, 128},
    {FREYA_MACHINE_PATTERN_FIND_PAIR, "find_pair", 32,
     FREYA_FEATURE_NONE, 128},
};

static const FreyaMachinePattern ARM64_PATTERNS[] = {
    {FREYA_MACHINE_PATTERN_I64_CONTAINS, "i64_contains", 8,
     FREYA_FEATURE_NONE, 128},
    {FREYA_MACHINE_PATTERN_F64_CONTAINS, "f64_contains", 8,
     FREYA_FEATURE_NONE, 128},
    {FREYA_MACHINE_PATTERN_I64_SUM_BOUNDED, "i64_sum_bounded", 8,
     FREYA_FEATURE_NONE, 128},
    {FREYA_MACHINE_PATTERN_ASCII_CASE, "ascii_case", 32,
     FREYA_FEATURE_NONE, 128},
    {FREYA_MACHINE_PATTERN_FIND_PAIR, "find_pair", 32,
     FREYA_FEATURE_NONE, 128},
};

static const char *const X86_64_REGISTERS[] = {
    "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rbp", "rsp",
    "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15",
    "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6",
    "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12",
    "xmm13", "xmm14", "xmm15",
};
/* System V AMD64: rdi, rsi, rdx, rcx, r8, r9; Windows x64:
   rcx, rdx, r8, r9 with 32-byte shadow space. The JIT
   emitters and the assembly kernels follow exactly these. */
static const char *const X86_64_ARGS_SYSV[] = {
    "rdi", "rsi", "rdx", "rcx", "r8", "r9",
};
static const char *const X86_64_ARGS_WINDOWS[] = {
    "rcx", "rdx", "r8", "r9",
};

static const char *const ARM64_REGISTERS[] = {
    "x0",  "x1",  "x2",  "x3",  "x4",  "x5",  "x6",  "x7",
    "x8",  "x9",  "x10", "x11", "x12", "x13", "x14", "x15",
    "x16", "x17", "x19", "x20", "x21", "x22", "x23", "x24",
    "x25", "x26", "x27", "x28", "x29", "x30", "sp",
    "v0",  "v1",  "v2",  "v3",  "v4",  "v5",  "v6",  "v7",
    "v8",  "v9",  "v10", "v11", "v12", "v13", "v14", "v15",
    "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23",
    "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31",
};
/* AAPCS64 and Windows ARM64 share the argument registers;
   x18 is reserved on macOS and Windows and never appears. */
static const char *const ARM64_ARGS[] = {
    "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7",
};

static const FreyaMachineDesc X86_64_DESC = {
    "x86_64",
    X86_64_REGISTERS,
    sizeof X86_64_REGISTERS / sizeof X86_64_REGISTERS[0],
    X86_64_ARGS_SYSV,
    X86_64_ARGS_WINDOWS,
    6,
    "rsp",
    "rbp",
    128,
    FREYA_FEATURE_SSE2,
    X86_64_PATTERNS,
    sizeof X86_64_PATTERNS / sizeof X86_64_PATTERNS[0],
};

static const FreyaMachineDesc ARM64_DESC = {
    "arm64",
    ARM64_REGISTERS,
    sizeof ARM64_REGISTERS / sizeof ARM64_REGISTERS[0],
    ARM64_ARGS,
    ARM64_ARGS,
    8,
    "sp",
    "x29",
    128,
    FREYA_FEATURE_NEON,
    ARM64_PATTERNS,
    sizeof ARM64_PATTERNS / sizeof ARM64_PATTERNS[0],
};

static const FreyaMachineDesc PORTABLE_DESC = {
    "portable", NULL, 0, NULL, NULL, 0, NULL, NULL, 0,
    FREYA_FEATURE_NONE, NULL, 0,
};

const FreyaMachineDesc *freya_machine_desc_named(const char *name) {
    if (name == NULL) return NULL;
    if (strcmp(name, "x86_64") == 0) return &X86_64_DESC;
    if (strcmp(name, "arm64") == 0) return &ARM64_DESC;
    if (strcmp(name, "portable") == 0) return &PORTABLE_DESC;
    return NULL;
}

const FreyaMachineDesc *freya_machine_desc(void) {
#if FREYA_MACHINE_X86_64
    return &X86_64_DESC;
#elif FREYA_MACHINE_ARM64
    return &ARM64_DESC;
#else
    return &PORTABLE_DESC;
#endif
}

#if FREYA_MACHINE_X86_64 && (defined(__GNUC__) || defined(__clang__))
#include <cpuid.h>
static FreyaFeature detect_features(void) {
    FreyaFeature features = FREYA_FEATURE_SSE2;
    unsigned int eax, ebx, ecx, edx;
    if (__get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx) &&
        (ebx & bit_AVX2)) {
        unsigned int xcr0_lo, xcr0_hi;
        /* AVX2 needs OSXSAVE plus XCR0 XMM+YMM state enabled
           by the OS; the CPUID bit alone segfaults on systems
           that do not save YMM registers. */
        if (__get_cpuid(1, &eax, &ebx, &ecx, &edx) &&
            (ecx & bit_OSXSAVE) && (ecx & bit_AVX)) {
            __asm__ volatile("xgetbv" : "=a"(xcr0_lo), "=d"(xcr0_hi)
                             : "c"(0));
            if ((xcr0_lo & 0x6) == 0x6) {
                features |= FREYA_FEATURE_AVX2;
            }
        }
    }
    return features;
}
#elif FREYA_MACHINE_X86_64 && defined(_MSC_VER)
#include <intrin.h>
static FreyaFeature detect_features(void) {
    FreyaFeature features = FREYA_FEATURE_SSE2;
    int regs[4];
    __cpuid(regs, 1);
    if ((regs[2] & (1 << 27)) && (regs[2] & (1 << 28))) {
        unsigned long long xcr0 = _xgetbv(0);
        if ((xcr0 & 0x6) == 0x6) {
            __cpuidex(regs, 7, 0);
            if (regs[1] & (1 << 5)) {
                features |= FREYA_FEATURE_AVX2;
            }
        }
    }
    return features;
}
#elif FREYA_MACHINE_ARM64
static FreyaFeature detect_features(void) {
    /* NEON (Advanced SIMD) is part of the ARM64 baseline on
       every supported operating system. */
    return FREYA_FEATURE_NEON;
}
#else
static FreyaFeature detect_features(void) {
    return FREYA_FEATURE_NONE;
}
#endif

FreyaFeature freya_machine_features(void) {
    static FreyaFeature cached;
    static int ready;
    if (!ready) {
        cached = detect_features();
        ready = 1;
    }
    return cached;
}

const FreyaMachinePattern *freya_machine_select(FreyaMachinePatternId id,
                                         size_t length) {
    const FreyaMachineDesc *desc = freya_machine_desc();
    FreyaFeature features = freya_machine_features();
    const FreyaMachinePattern *best = NULL;
    size_t i;
    for (i = 0; i < desc->pattern_count; i++) {
        const FreyaMachinePattern *pattern = &desc->patterns[i];
        if (pattern->id != id || length < pattern->min_length) {
            continue;
        }
        if (pattern->feature != FREYA_FEATURE_NONE &&
            (features & pattern->feature) == 0) {
            continue;
        }
        if (best == NULL ||
            pattern->simd_width_bits > best->simd_width_bits) {
            best = pattern;
        }
    }
    return best;
}
