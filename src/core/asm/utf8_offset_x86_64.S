/* freya_utf8_offset: byte offset of the index-th codepoint.
 *
 * Contract (see src/core/utf8.h): input is valid UTF-8, as every
 * Freya string is. Returns the offset of the index-th codepoint,
 * length when index is the codepoint count, and (size_t)-1 when
 * index is past the count. The kernel never reads outside
 * data[0..length).
 *
 * ABI: System V AMD64 (Linux, macOS). rdi = data, rsi = length,
 * rdx = index, rax = offset. Only caller-saved registers (rax,
 * rcx, r8-r10, xmm0-3) are touched; no stack use, no calls.
 * SSE2 only, which is part of the x86-64 baseline; the bit count
 * is a SWAR sequence because POPCNT is not.
 *
 * Method: a codepoint starts at every byte whose top two bits
 * are not 10. Each 32-byte block counts its start bytes with two
 * SSE2 compares and a SWAR popcount of the combined mask; the
 * block that crosses the index finishes with a scalar walk, so
 * the exact offset is never approximated.
 */
#if defined(__APPLE__)
#define FREYA_SYMBOL(name) _##name
#else
#define FREYA_SYMBOL(name) name
#endif

	.text
	.globl	FREYA_SYMBOL(freya_utf8_offset)
#if !defined(__APPLE__)
	.type	freya_utf8_offset, @function
#endif
FREYA_SYMBOL(freya_utf8_offset):
	xor	%rax, %rax		/* offset */
	xor	%rcx, %rcx		/* codepoints seen */
	cmp	$32, %rsi
	jb	.Ltail_entry
	movdqa	.Lmask(%rip), %xmm2	/* 0xc0 lanes */
	movdqa	.Lcont(%rip), %xmm3	/* 0x80 lanes */
.Lloop32:
	lea	32(%rax), %r8
	cmp	%rsi, %r8
	ja	.Ltail16
	movdqu	(%rdi,%rax), %xmm0
	movdqu	16(%rdi,%rax), %xmm1
	pand	%xmm2, %xmm0
	pand	%xmm2, %xmm1
	pcmpeqb	%xmm3, %xmm0		/* 0xff per continuation byte */
	pcmpeqb	%xmm3, %xmm1
	pmovmskb %xmm0, %r9d
	pmovmskb %xmm1, %r10d
	shl	$16, %r10d
	or	%r10d, %r9d
	not	%r9d			/* start-byte mask, 32 bits */
	/* SWAR popcount of the mask in r9d. */
	mov	%r9d, %r10d
	shr	$1, %r10d
	and	$0x55555555, %r10d
	sub	%r10d, %r9d
	mov	%r9d, %r10d
	and	$0x33333333, %r9d
	shr	$2, %r10d
	and	$0x33333333, %r10d
	add	%r10d, %r9d
	mov	%r9d, %r10d
	shr	$4, %r10d
	add	%r10d, %r9d
	and	$0x0f0f0f0f, %r9d
	imul	$0x01010101, %r9d, %r9d
	shr	$24, %r9d		/* starts in this block */
	lea	(%rcx,%r9), %r10
	cmp	%rdx, %r10
	ja	.Lscalar		/* crossing inside: walk it */
	mov	%r10, %rcx
	add	$32, %rax
	jmp	.Lloop32
.Ltail_entry:
	cmp	$16, %rsi
	jb	.Lscalar
	movdqa	.Lmask(%rip), %xmm2
	movdqa	.Lcont(%rip), %xmm3
	jmp	.Lstep16
.Ltail16:
	lea	16(%rax), %r8
	cmp	%rsi, %r8
	ja	.Lscalar
.Lstep16:
	movdqu	(%rdi,%rax), %xmm0
	pand	%xmm2, %xmm0
	pcmpeqb	%xmm3, %xmm0
	pmovmskb %xmm0, %r9d
	not	%r9d
	and	$0xffff, %r9d
	mov	%r9d, %r10d
	shr	$1, %r10d
	and	$0x5555, %r10d
	sub	%r10d, %r9d
	mov	%r9d, %r10d
	and	$0x3333, %r9d
	shr	$2, %r10d
	and	$0x3333, %r10d
	add	%r10d, %r9d
	mov	%r9d, %r10d
	shr	$4, %r10d
	add	%r10d, %r9d
	and	$0x0f0f, %r9d
	mov	%r9d, %r10d
	shr	$8, %r10d
	add	%r10d, %r9d
	and	$0x1f, %r9d
	lea	(%rcx,%r9), %r10
	cmp	%rdx, %r10
	ja	.Lscalar
	mov	%r10, %rcx
	add	$16, %rax
.Lscalar:
	cmp	%rsi, %rax
	jae	.Lend
	movzbq	(%rdi,%rax), %r8
	and	$0xc0, %r8
	cmp	$0x80, %r8
	je	.Lskip
	cmp	%rdx, %rcx
	je	.Ldone
	inc	%rcx
.Lskip:
	inc	%rax
	jmp	.Lscalar
.Lend:
	cmp	%rdx, %rcx
	je	.Ldone
	mov	$-1, %rax
.Ldone:
	ret
#if !defined(__APPLE__)
	.size	freya_utf8_offset, .-freya_utf8_offset
	.section .note.GNU-stack,"",@progbits
#endif
#if defined(__APPLE__)
	.section __TEXT,__const
#else
	.section .rodata
#endif
	.p2align 4
.Lmask:	.fill	16, 1, 0xc0
.Lcont:	.fill	16, 1, 0x80
