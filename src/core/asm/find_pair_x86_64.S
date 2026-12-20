/* freya_find_pair: first position matching a byte pair.
 *
 * Contract (see src/core/bytes.h): returns the smallest
 * position at or after from with data[position] == first and
 * data[position + gap] == last, or (size_t)-1 when there is
 * none. gap is at least 1. The kernel never reads outside
 * data[0..length).
 *
 * ABI: System V AMD64 (Linux, macOS). rdi = data, rsi = length,
 * edx = first | last << 8, rcx = from, r8 = gap, rax =
 * position. Only caller-saved registers (rax, rcx, rdx, r8-r10,
 * xmm0-3) are touched; no stack use, no calls. SSE2 only, part
 * of the x86-64 baseline.
 *
 * Method: broadcast both bytes, compare a 32-byte window at the
 * position and at position + gap, and take the lowest set bit
 * of the combined mask. This is the candidate filter for
 * substring search when the needle's first byte is frequent:
 * the first/last pair is rare even when each byte alone is not.
 */
#if defined(__APPLE__)
#define FREYA_SYMBOL(name) _##name
#else
#define FREYA_SYMBOL(name) name
#endif

	.text
	.globl	FREYA_SYMBOL(freya_find_pair)
#if !defined(__APPLE__)
	.type	freya_find_pair, @function
#endif
FREYA_SYMBOL(freya_find_pair):
	mov	%rcx, %rax		/* position */
	/* Broadcast first into xmm2 and last into xmm3. */
	movd	%edx, %xmm2
	pshufd	$0, %xmm2, %xmm2
	punpcklbw %xmm2, %xmm2
	punpcklwd %xmm2, %xmm2
	pshufd	$0, %xmm2, %xmm2
	movd	%edx, %xmm3
	psrld	$8, %xmm3
	pshufd	$0, %xmm3, %xmm3
	punpcklbw %xmm3, %xmm3
	punpcklwd %xmm3, %xmm3
	pshufd	$0, %xmm3, %xmm3
	cmp	$32, %rsi
	jb	.Lscalar
.Lloop32:
	lea	32(%rax,%r8), %r10
	cmp	%rsi, %r10
	ja	.Lscalar
	movdqu	(%rdi,%rax), %xmm0
	lea	(%rdi,%r8), %r10
	movdqu	(%r10,%rax), %xmm1
	pcmpeqb	%xmm2, %xmm0
	pcmpeqb	%xmm3, %xmm1
	pand	%xmm1, %xmm0
	pmovmskb %xmm0, %r9d
	test	%r9d, %r9d
	jnz	.Lhit16
	movdqu	16(%rdi,%rax), %xmm0
	movdqu	16(%r10,%rax), %xmm1
	pcmpeqb	%xmm2, %xmm0
	pcmpeqb	%xmm3, %xmm1
	pand	%xmm1, %xmm0
	pmovmskb %xmm0, %r9d
	test	%r9d, %r9d
	jnz	.Lhit32
	add	$32, %rax
	jmp	.Lloop32
.Lhit32:
	add	$16, %rax
.Lhit16:
	bsf	%r9d, %r9d
	add	%r9, %rax
	ret
.Lscalar:
	lea	(%rax,%r8), %r10
	cmp	%rsi, %r10
	jae	.Lnone
	movzbq	(%rdi,%rax), %r9
	cmp	%dl, %r9b
	jne	.Lnext
	movzbq	(%rdi,%r10), %r9
	mov	%edx, %r10d
	shr	$8, %r10d
	cmp	%r10b, %r9b
	je	.Ldone
.Lnext:
	inc	%rax
	jmp	.Lscalar
.Lnone:
	mov	$-1, %rax
.Ldone:
	ret
#if !defined(__APPLE__)
	.size	freya_find_pair, .-freya_find_pair
	.section .note.GNU-stack,"",@progbits
#endif
