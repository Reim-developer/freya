/* freya_utf8_count: count codepoints in valid UTF-8.
 *
 * Contract (see src/core/utf8.h): a codepoint starts at every byte
 * whose top two bits are not 10, so the count is the length minus
 * the number of continuation bytes. Input is valid UTF-8, as every
 * Freya string is; the kernel never reads outside data[0..length).
 *
 * ABI: AAPCS64 (Linux, macOS). x0 = data, x1 = length,
 * x0 = count on return. Only caller-saved registers (x0-x5, w6,
 * v0-v3) are touched; no stack use, no calls. NEON is part of
 * the ARM64 baseline on both operating systems.
 *
 * Method: 32 bytes per step. Two NEON compares mark the
 * continuation bytes and lane sums count them; a scalar tail
 * finishes the remainder.
 */
#if defined(__APPLE__)
#define FREYA_SYMBOL(name) _##name
#else
#define FREYA_SYMBOL(name) name
#endif

	.text
	.globl	FREYA_SYMBOL(freya_utf8_count)
#if !defined(__APPLE__)
	.type	freya_utf8_count, %function
#endif
FREYA_SYMBOL(freya_utf8_count):
	mov	x2, #0			/* count */
	mov	x3, #0			/* offset */
	cmp	x1, #32
	b.lo	.Lscalar
	mov	w6, #0xc0
	dup	v2.16b, w6		/* mask lanes */
	mov	w6, #0x80
	dup	v3.16b, w6		/* continuation lanes */
.Lloop32:
	add	x4, x3, #32
	cmp	x4, x1
	b.hi	.Lscalar
	add	x4, x0, x3
	ld1	{v0.16b, v1.16b}, [x4]
	and	v0.16b, v0.16b, v2.16b
	and	v1.16b, v1.16b, v2.16b
	cmeq	v0.16b, v0.16b, v3.16b	/* 0xff per continuation */
	cmeq	v1.16b, v1.16b, v3.16b
	ushr	v0.16b, v0.16b, #7
	ushr	v1.16b, v1.16b, #7
	addv	b0, v0.16b
	addv	b1, v1.16b
	umov	w4, v0.b[0]
	umov	w5, v1.b[0]
	add	x2, x2, #32
	sub	x2, x2, x4
	sub	x2, x2, x5
	add	x3, x3, #32
	b	.Lloop32
.Lscalar:
	cmp	x3, x1
	b.hs	.Ldone
	ldrb	w4, [x0, x3]
	and	w4, w4, #0xc0
	cmp	w4, #0x80
	b.eq	.Lskip
	add	x2, x2, #1
.Lskip:
	add	x3, x3, #1
	b	.Lscalar
.Ldone:
	mov	x0, x2
	ret
#if !defined(__APPLE__)
	.size	freya_utf8_count, .-freya_utf8_count
	.section .note.GNU-stack,"",@progbits
#endif
