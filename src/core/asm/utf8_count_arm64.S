/* freya_utf8_count: count codepoints in valid UTF-8.
 *
 * Contract (see src/core/utf8.h): a codepoint starts at every byte
 * whose top two bits are not 10, so the count is the length minus
 * the number of continuation bytes. Input is valid UTF-8, as every
 * Freya string is; the kernel never reads outside data[0..length).
 *
 * ABI: AAPCS64 (Linux, macOS). x0 = data, x1 = length,
 * x0 = count on return. Only caller-saved registers (x0-x4, w5,
 * v0-v3) are touched; no stack use, no calls. NEON is part of the
 * ARM64 baseline on both operating systems.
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
	cmp	x1, #16
	b.lo	.Ltail
	mov	w5, #0xc0
	dup	v2.16b, w5		/* mask lanes */
	mov	w5, #0x80
	dup	v3.16b, w5		/* continuation lanes */
.Lloop:
	add	x4, x0, x3
	ld1	{v0.16b}, [x4]
	and	v1.16b, v0.16b, v2.16b
	cmeq	v1.16b, v1.16b, v3.16b	/* 0xff per continuation */
	/* Sum the lanes: shift right by 7 turns 0xff into 1. */
	ushr	v1.16b, v1.16b, #7
	addv	b4, v1.16b
	umov	w4, v4.b[0]
	add	x2, x2, #16
	sub	x2, x2, x4
	add	x3, x3, #16
	add	x4, x3, #16
	cmp	x4, x1
	b.ls	.Lloop
.Ltail:
	cmp	x3, x1
	b.hs	.Ldone
	ldrb	w4, [x0, x3]
	and	w4, w4, #0xc0
	cmp	w4, #0x80
	b.eq	.Lskip
	add	x2, x2, #1
.Lskip:
	add	x3, x3, #1
	b	.Ltail
.Ldone:
	mov	x0, x2
	ret
#if !defined(__APPLE__)
	.size	freya_utf8_count, .-freya_utf8_count
	.section .note.GNU-stack,"",@progbits
#endif
