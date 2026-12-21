/* freya_asm_sum_i64: wrapping sum of data[0..length).
 *
 * Contract (see src/machine/machine.h): the caller proves the
 * bounded-sum obligation first, so the reassociated vector
 * sum equals the checked scalar sum and wrapping never
 * occurs. Never reads outside the length-bounded buffer.
 *
 * ABI: AAPCS64 (Linux, macOS). x0 = data, x1 = length,
 * x0 = sum. Only caller-saved registers (x0-x4, v0-v2) are
 * touched; no stack use, no calls. NEON is part of the
 * ARM64 baseline.
 */
#if defined(__APPLE__)
#define FREYA_SYMBOL(name) _##name
#else
#define FREYA_SYMBOL(name) name
#endif

	.text
	.globl	FREYA_SYMBOL(freya_asm_sum_i64)
#if !defined(__APPLE__)
	.type	freya_asm_sum_i64, %function
#endif
FREYA_SYMBOL(freya_asm_sum_i64):
	movi	v0.2d, #0
	movi	v1.2d, #0
	mov	x2, #0			/* offset */
	cmp	x1, #4
	b.lo	.Ltail
.Lloop4:
	add	x3, x2, #4
	cmp	x3, x1
	b.hi	.Ltail
	add	x4, x0, x2, lsl #3
	ld1	{v2.2d}, [x4], #16
	add	v0.2d, v0.2d, v2.2d
	ld1	{v2.2d}, [x4]
	add	v1.2d, v1.2d, v2.2d
	add	x2, x2, #4
	b	.Lloop4
.Ltail:
	add	v0.2d, v0.2d, v1.2d
	umov	x3, v0.d[0]
	umov	x4, v0.d[1]
	add	x3, x3, x4
.Lscalar:
	cmp	x2, x1
	b.hs	.Ldone
	ldr	x4, [x0, x2, lsl #3]
	add	x3, x3, x4
	add	x2, x2, #1
	b	.Lscalar
.Ldone:
	mov	x0, x3
	ret
#if !defined(__APPLE__)
	.size	freya_asm_sum_i64, .-freya_asm_sum_i64
	.section .note.GNU-stack,"",@progbits
#endif
