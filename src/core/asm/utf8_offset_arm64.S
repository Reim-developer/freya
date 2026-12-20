/* freya_utf8_offset: byte offset of the index-th codepoint.
 *
 * Contract (see src/core/utf8.h): input is valid UTF-8, as every
 * Freya string is. Returns the offset of the index-th codepoint,
 * length when index is the codepoint count, and (size_t)-1 when
 * index is past the count. The kernel never reads outside
 * data[0..length).
 *
 * ABI: AAPCS64 (Linux, macOS). x0 = data, x1 = length,
 * x2 = index, x0 = offset on return. Only caller-saved registers
 * (x0-x6, w7, v0-v5) are touched; no stack use, no calls. NEON
 * is part of the ARM64 baseline on both operating systems.
 *
 * Method: a codepoint starts at every byte whose top two bits
 * are not 10. Each 32-byte block counts its continuation bytes
 * with two NEON compares and lane sums; the block that crosses
 * the index finishes with a scalar walk.
 */
#if defined(__APPLE__)
#define FREYA_SYMBOL(name) _##name
#else
#define FREYA_SYMBOL(name) name
#endif

	.text
	.globl	FREYA_SYMBOL(freya_utf8_offset)
#if !defined(__APPLE__)
	.type	freya_utf8_offset, %function
#endif
FREYA_SYMBOL(freya_utf8_offset):
	mov	x3, #0			/* offset */
	mov	x4, #0			/* codepoints seen */
	cmp	x1, #32
	b.lo	.Lscalar
	mov	w7, #0xc0
	dup	v4.16b, w7		/* mask lanes */
	mov	w7, #0x80
	dup	v5.16b, w7		/* continuation lanes */
.Lloop32:
	add	x5, x3, #32
	cmp	x5, x1
	b.hi	.Lscalar
	add	x5, x0, x3
	ld1	{v0.16b, v1.16b}, [x5]
	and	v0.16b, v0.16b, v4.16b
	and	v1.16b, v1.16b, v4.16b
	cmeq	v0.16b, v0.16b, v5.16b	/* 0xff per continuation */
	cmeq	v1.16b, v1.16b, v5.16b
	ushr	v0.16b, v0.16b, #7
	ushr	v1.16b, v1.16b, #7
	addv	b0, v0.16b
	addv	b1, v1.16b
	umov	w5, v0.b[0]
	umov	w6, v1.b[0]
	add	x5, x5, x6		/* continuation bytes */
	mov	x6, #32
	sub	x6, x6, x5		/* starts in this block */
	add	x5, x4, x6
	cmp	x5, x2
	b.hi	.Lscalar		/* crossing inside: walk it */
	mov	x4, x5
	add	x3, x3, #32
	b	.Lloop32
.Lscalar:
	cmp	x3, x1
	b.hs	.Lend
	ldrb	w5, [x0, x3]
	and	w5, w5, #0xc0
	cmp	w5, #0x80
	b.eq	.Lskip
	cmp	x4, x2
	b.eq	.Ldone
	add	x4, x4, #1
.Lskip:
	add	x3, x3, #1
	b	.Lscalar
.Lend:
	cmp	x4, x2
	b.eq	.Ldone
	mov	x0, #-1
	ret
.Ldone:
	mov	x0, x3
	ret
#if !defined(__APPLE__)
	.size	freya_utf8_offset, .-freya_utf8_offset
	.section .note.GNU-stack,"",@progbits
#endif
