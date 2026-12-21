# Machine description and SIMD kernels

Freya describes each target declaratively: its registers, its
calling convention, its SIMD width and baseline features, and
the instruction-selection patterns the backends may lower to
SIMD or assembly kernels. One table per target (x86-64, ARM64,
and a portable description with no patterns) is the source
the kernel dispatch, the JIT, and the C++ code generator
consult, so a pattern exists in exactly one place.

## Patterns

A pattern is listed only with a kernel whose result is
identical to the scalar semantics for every input, including
overflow and NaN behavior, and only above the minimum length
where A/B measurement against the scalar path shows a gain.
Below that length, dispatch selects the scalar path, because
vector setup costs more than it saves.

| Pattern | Lowering | Minimum length |
| --- | --- | --- |
| `i64_contains` | array `contains` over `int` | 16 (AVX2), 8 (baseline) |
| `f64_contains` | array `contains` over `float` | 16 (AVX2), 8 (baseline) |
| `i64_sum_bounded` | iterator `sum` over an `int` array | 16 (AVX2), 8 (baseline) |
| `ascii_case` | string `upper` / `lower` | 32 |
| `find_pair` | substring search candidate filter | 32 |

The sum pattern carries a proof obligation: the kernel first
proves every element satisfies `|value| <= bound` with
`length * bound <= INT64_MAX`, so no prefix sum can overflow
and the reassociated vector sum equals the checked scalar
sum. When the proof does not hold, the checked scalar loop
runs and reports the overflow the scalar semantics require.
Float contains uses ordered equality, so NaN never matches,
including itself.

## Dispatch

SSE2 on x86-64 and NEON on ARM64 are architectural baselines
and need no check. AVX2 is runtime-checked: the CPUID bit,
OSXSAVE, and the XCR0 YMM state the operating system saves,
because the CPUID bit alone faults on systems that do not
save YMM registers. A generated C++ program re-checks on the
machine it runs on, which may differ from the machine that
generated it.

The baseline kernels are hand-written assembly (GNU syntax
for Linux and macOS on both architectures, MASM twins for
Windows x86-64) with portable C fallbacks elsewhere; the
AVX2 kernels are intrinsics behind the runtime check. Every
kernel touches only caller-saved registers, never reads or
writes outside its length-bounded buffers, and is
differential-tested against its portable fallback over
hostile lengths and values. Windows ARM64 takes the portable
fallback, because its toolchain has no assembler rule for
the kernel sources.

## Calling conventions

The description names the argument registers each emitter
follows: System V AMD64 (`rdi`, `rsi`, `rdx`, `rcx`, `r8`,
`r9`) and Windows x64 (`rcx`, `rdx`, `r8`, `r9` with 32-byte
shadow space) on x86-64; AAPCS64 and Windows ARM64 share
`x0` through `x7`, and generated code never touches `x18`,
which macOS and Windows reserve. The JIT reads the
description for the target it emits for and stays on the VM
if the description ever disagrees with the compiled target.

## Platform tiers

Tier 1 cells build and test the full suite: Linux, macOS,
and Windows on x86-64 and ARM64. Tier 2 cells cross-compile
a test subset and run it under emulation or a virtual
machine: Linux armv7, Linux riscv64, Linux x86-64 and ARM64
with musl (statically linked, verified to carry no ELF
interpreter), and FreeBSD x86-64. Targets without a machine
description (riscv64 today) use the portable description:
scalar kernels, no pattern selection, VM fallback for the
JIT, and identical semantics.

---

Previous: [C++ code generation](cpp-codegen.md)
