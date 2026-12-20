/* freya_find_pair: first position matching a byte pair.
 *
 * Contract (see src/core/bytes.h): returns the smallest
 * position at or after from with data[position] == first and
 * data[position + gap] == last, or (size_t)-1 when there is
 * none. gap is at least 1. The kernel never reads outside
 * data[0..length).
 *
 * ABI: AAPCS64 (Linux, macOS). x0 = data, x1 = length,
 * w2 = first | last << 8, x3 = from, x4 = gap, x0 = position
 * on return. Only caller-saved registers (x0-x6, w7, v0-v3)
 * are touched; no stack use, no calls. NEON is part of the
 * ARM64 baseline on both operating systems.
 *
 * Method: broadcast both bytes and compare a 16-byte window at
 * the position and at position + gap. A block with any match
 * finishes with a scalar walk of that block, which keeps the
 * exact first position without a movemask sequence NEON does
 * not have.
 */
#if defined(__APPLE__)
#define FREYA_SYMBOL(name) _##name
#else
#define FREYA_SYMBOL(name) name
#endif

	.text
	.globl	FREYA_SYMBOL(freya_find_pair)
#if !defined(__APPLE__)
	.type	freya_find_pair, %function
#endif
FREYA_SYMBOL(freya_find_pair):
	and	w7, w2, #0xff
	dup	v2.16b, w7		/* first lanes */
	lsr	w7, w2, #8
	and	w7, w7, #0xff
	dup	v3.16b, w7		/* last lanes */
	cmp	x1, #16
	b.lo	.Lscalar
.Lloop16:
	add	x5, x3, x4
	add	x5, x5, #16
	cmp	x5, x1
	b.hi	.Lscalar
	add	x5, x0, x3
	ld1	{v0.16b}, [x5]
	add	x5, x5, x4
	ld1	{v1.16b}, [x5]
	cmeq	v0.16b, v0.16b, v2.16b
	cmeq	v1.16b, v1.16b, v3.16b
	and	v0.16b, v0.16b, v1.16b
	umaxv	b0, v0.16b
	umov	w5, v0.b[0]
	cbnz	w5, .Lscalar		/* match in this block: walk it */
	add	x3, x3, #16
	b	.Lloop16
.Lscalar:
	add	x5, x3, x4
	cmp	x5, x1
	b.hs	.Lnone
	ldrb	w5, [x0, x3]
	and	w7, w2, #0xff
	cmp	w5, w7
	b.ne	.Lnext
	add	x5, x3, x4
	ldrb	w5, [x0, x5]
	lsr	w7, w2, #8
	and	w7, w7, #0xff
	cmp	w5, w7
	b.eq	.Ldone
.Lnext:
	add	x3, x3, #1
	b	.Lscalar
.Lnone:
	mov	x0, #-1
	ret
.Ldone:
	mov	x0, x3
	ret
#if !defined(__APPLE__)
	.size	freya_find_pair, .-freya_find_pair
	.section .note.GNU-stack,"",@progbits
#endif
