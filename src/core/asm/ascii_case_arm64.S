/* freya_ascii_case: ASCII case mapping with an all-ASCII proof.
 *
 * Contract (see src/core/bytes.h): writes the case-mapped bytes
 * to out[0..length) and returns 1 when every input byte is
 * ASCII. When any byte is non-ASCII it returns 0 and the output
 * is unspecified; the caller redoes the mapping on the
 * codepoint path. The kernel never reads or writes outside the
 * two length-bounded buffers. The buffers may be identical
 * (each block is loaded before it is stored) but must not
 * partially overlap.
 *
 * ABI: AAPCS64 (Linux, macOS). x0 = data, x1 = out,
 * x2 = length, w3 = upper (nonzero maps a-z up, zero maps
 * A-Z down), w0 = all-ASCII flag on return. Only caller-saved
 * registers (x0-x6, w7, v0-v6) are touched; no stack use, no
 * calls. NEON is part of the ARM64 baseline on both operating
 * systems.
 *
 * Method: a lane is a letter of the selected case when
 * (byte - lo) saturating-subtracted by 25 reaches zero, where
 * lo is 'a' or 'A'; one unsigned range test covers
 * both bounds, non-ASCII bytes included. Selected lanes
 * subtract the delta (+32 to upper, -32 to lower). Every loaded
 * block ORs into an accumulator, so the all-ASCII answer costs
 * no second pass.
 */
#if defined(__APPLE__)
#define FREYA_SYMBOL(name) _##name
#else
#define FREYA_SYMBOL(name) name
#endif

	.text
	.globl	FREYA_SYMBOL(freya_ascii_case)
#if !defined(__APPLE__)
	.type	freya_ascii_case, %function
#endif
FREYA_SYMBOL(freya_ascii_case):
	mov	x4, #0			/* offset */
	cbnz	w3, .Lupper
	mov	w7, #0x41		/* 'A' */
	dup	v4.16b, w7
	mov	w7, #-32
	dup	v5.16b, w7		/* delta */
	b	.Lready
.Lupper:
	mov	w7, #0x61		/* 'a' */
	dup	v4.16b, w7
	mov	w7, #32
	dup	v5.16b, w7
.Lready:
	mov	w7, #25
	dup	v6.16b, w7		/* range lanes */
	movi	v3.16b, #0		/* high-bit accumulator */
	mov	w6, #0			/* scalar high bits */
	cmp	x2, #32
	b.lo	.Ltail
.Lloop32:
	add	x5, x4, #32
	cmp	x5, x2
	b.hi	.Ltail
	add	x5, x0, x4
	ld1	{v0.16b, v1.16b}, [x5]
	orr	v3.16b, v3.16b, v0.16b
	orr	v3.16b, v3.16b, v1.16b
	sub	v2.16b, v0.16b, v4.16b
	uqsub	v2.16b, v2.16b, v6.16b
	cmeq	v2.16b, v2.16b, #0	/* 0xff per letter */
	and	v2.16b, v2.16b, v5.16b
	sub	v0.16b, v0.16b, v2.16b
	sub	v2.16b, v1.16b, v4.16b
	uqsub	v2.16b, v2.16b, v6.16b
	cmeq	v2.16b, v2.16b, #0
	and	v2.16b, v2.16b, v5.16b
	sub	v1.16b, v1.16b, v2.16b
	add	x5, x1, x4
	st1	{v0.16b, v1.16b}, [x5]
	add	x4, x4, #32
	b	.Lloop32
.Ltail:
	cmp	x4, x2
	b.hs	.Ldone
	ldrb	w5, [x0, x4]
	orr	w6, w6, w5
	cbnz	w3, .Ltail_upper
	sub	w7, w5, #65
	cmp	w7, #25
	b.hi	.Lstore
	add	w5, w5, #32
	b	.Lstore
.Ltail_upper:
	sub	w7, w5, #97
	cmp	w7, #25
	b.hi	.Lstore
	sub	w5, w5, #32
.Lstore:
	strb	w5, [x1, x4]
	add	x4, x4, #1
	b	.Ltail
.Ldone:
	/* Any high bit in the accumulator or the scalar tail? */
	mov	w7, #0x80
	dup	v4.16b, w7
	and	v3.16b, v3.16b, v4.16b
	umaxv	b3, v3.16b
	umov	w5, v3.b[0]
	orr	w5, w5, w6
	tst	w5, #0x80
	cset	w0, eq
	ret
#if !defined(__APPLE__)
	.size	freya_ascii_case, .-freya_ascii_case
	.section .note.GNU-stack,"",@progbits
#endif
