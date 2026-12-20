/* freya_utf8_is_ascii: whether every byte is below 0x80.
 *
 * Contract (see src/core/utf8.h): returns 1 when all bytes are
 * ASCII, 0 at the first byte with the high bit set. The kernel
 * never reads outside data[0..length).
 *
 * ABI: AAPCS64 (Linux, macOS). x0 = data, x1 = length,
 * w0 = answer. Only caller-saved registers (x0-x4, w5, v0-v1)
 * are touched; no stack use, no calls. NEON is part of the
 * ARM64 baseline on both operating systems.
 *
 * Method: 64 bytes per step, OR-ing four NEON vectors and
 * testing the lane maximum once; a 16-byte step and a scalar
 * tail finish the remainder.
 */
#if defined(__APPLE__)
#define FREYA_SYMBOL(name) _##name
#else
#define FREYA_SYMBOL(name) name
#endif

	.text
	.globl	FREYA_SYMBOL(freya_utf8_is_ascii)
#if !defined(__APPLE__)
	.type	freya_utf8_is_ascii, %function
#endif
FREYA_SYMBOL(freya_utf8_is_ascii):
	mov	x2, #0			/* offset */
	cmp	x1, #64
	b.lo	.Ltail16_entry
.Lloop64:
	add	x3, x2, #64
	cmp	x3, x1
	b.hi	.Ltail16
	add	x3, x0, x2
	ld1	{v0.16b, v1.16b}, [x3], #32
	orr	v0.16b, v0.16b, v1.16b
	ld1	{v1.16b}, [x3], #16
	orr	v0.16b, v0.16b, v1.16b
	ld1	{v1.16b}, [x3]
	orr	v0.16b, v0.16b, v1.16b
	umaxv	b0, v0.16b
	umov	w4, v0.b[0]
	tst	w4, #0x80
	b.ne	.Lno
	add	x2, x2, #64
	b	.Lloop64
.Ltail16_entry:
	cmp	x1, #16
	b.lo	.Lscalar
.Ltail16:
	add	x3, x2, #16
	cmp	x3, x1
	b.hi	.Lscalar
	add	x3, x0, x2
	ld1	{v0.16b}, [x3]
	umaxv	b0, v0.16b
	umov	w4, v0.b[0]
	tst	w4, #0x80
	b.ne	.Lno
	add	x2, x2, #16
	b	.Ltail16
.Lscalar:
	cmp	x2, x1
	b.hs	.Lyes
	ldrb	w4, [x0, x2]
	tst	w4, #0x80
	b.ne	.Lno
	add	x2, x2, #1
	b	.Lscalar
.Lyes:
	mov	w0, #1
	ret
.Lno:
	mov	w0, #0
	ret
#if !defined(__APPLE__)
	.size	freya_utf8_is_ascii, .-freya_utf8_is_ascii
	.section .note.GNU-stack,"",@progbits
#endif
