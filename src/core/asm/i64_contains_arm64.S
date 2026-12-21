/* freya_asm_contains_i64: whether value occurs in data.
 *
 * Contract (see src/machine/machine.h): returns 1 when any of
 * data[0..length) equals value, else 0. Never reads outside
 * the length-bounded buffer.
 *
 * ABI: AAPCS64 (Linux, macOS). x0 = data, x1 = length,
 * x2 = value, w0 = answer. Only caller-saved registers
 * (x0-x5, v0-v2) are touched; no stack use, no calls. NEON
 * is part of the ARM64 baseline.
 */
#if defined(__APPLE__)
#define FREYA_SYMBOL(name) _##name
#else
#define FREYA_SYMBOL(name) name
#endif

	.text
	.globl	FREYA_SYMBOL(freya_asm_contains_i64)
#if !defined(__APPLE__)
	.type	freya_asm_contains_i64, %function
#endif
FREYA_SYMBOL(freya_asm_contains_i64):
	dup	v2.2d, x2
	mov	x3, #0			/* offset */
	cmp	x1, #8
	b.lo	.Ltail
.Lloop8:
	add	x4, x3, #8
	cmp	x4, x1
	b.hi	.Ltail
	add	x5, x0, x3, lsl #3
	ld1	{v0.2d, v1.2d}, [x5], #32
	cmeq	v0.2d, v0.2d, v2.2d
	cmeq	v1.2d, v1.2d, v2.2d
	orr	v0.16b, v0.16b, v1.16b
	ld1	{v1.2d}, [x5], #16
	cmeq	v1.2d, v1.2d, v2.2d
	orr	v0.16b, v0.16b, v1.16b
	ld1	{v1.2d}, [x5]
	cmeq	v1.2d, v1.2d, v2.2d
	orr	v0.16b, v0.16b, v1.16b
	umaxv	b0, v0.16b
	umov	w4, v0.b[0]
	cbnz	w4, .Lyes
	add	x3, x3, #8
	b	.Lloop8
.Ltail:
	cmp	x3, x1
	b.hs	.Lno
	ldr	x4, [x0, x3, lsl #3]
	cmp	x4, x2
	b.eq	.Lyes
	add	x3, x3, #1
	b	.Ltail
.Lyes:
	mov	w0, #1
	ret
.Lno:
	mov	w0, #0
	ret
#if !defined(__APPLE__)
	.size	freya_asm_contains_i64, .-freya_asm_contains_i64
	.section .note.GNU-stack,"",@progbits
#endif
