/* freya_utf8_count: count codepoints in valid UTF-8.
 *
 * Contract (see src/core/utf8.h): a codepoint starts at every byte
 * whose top two bits are not 10, so the count is the length minus
 * the number of continuation bytes. Input is valid UTF-8, as every
 * Freya string is; the kernel never reads outside data[0..length).
 *
 * ABI: System V AMD64 (Linux, macOS). rdi = data, rsi = length,
 * rax = count. Only caller-saved registers (rax, rcx, rdx, r8,
 * xmm0-3)
 * are touched; no stack use, no calls. SSE2 only, which is part of
 * the x86-64 baseline; the bit count is a SWAR sequence because
 * POPCNT is not.
 */
#if defined(__APPLE__)
#define FREYA_SYMBOL(name) _##name
#else
#define FREYA_SYMBOL(name) name
#endif

	.text
	.globl	FREYA_SYMBOL(freya_utf8_count)
#if !defined(__APPLE__)
	.type	freya_utf8_count, @function
#endif
FREYA_SYMBOL(freya_utf8_count):
	xor	%rax, %rax		/* count */
	xor	%rcx, %rcx		/* offset */
	cmp	$16, %rsi
	jb	.Ltail
	movdqa	.Lmask(%rip), %xmm2	/* 0xc0 lanes */
	movdqa	.Lcont(%rip), %xmm3	/* 0x80 lanes */
.Lloop:
	movdqu	(%rdi,%rcx), %xmm0
	pand	%xmm2, %xmm0
	pcmpeqb	%xmm3, %xmm0		/* 0xff per continuation byte */
	pmovmskb %xmm0, %edx
	/* SWAR popcount of the 16-bit mask in edx. */
	mov	%edx, %r8d
	shr	$1, %r8d
	and	$0x5555, %r8d
	sub	%r8d, %edx
	mov	%edx, %r8d
	and	$0x3333, %edx
	shr	$2, %r8d
	and	$0x3333, %r8d
	add	%r8d, %edx
	mov	%edx, %r8d
	shr	$4, %r8d
	add	%r8d, %edx
	and	$0x0f0f, %edx
	mov	%edx, %r8d
	shr	$8, %r8d
	add	%r8d, %edx
	and	$0x1f, %edx
	add	$16, %rax
	sub	%rdx, %rax
	add	$16, %rcx
	lea	16(%rcx), %rdx
	cmp	%rsi, %rdx
	jbe	.Lloop
.Ltail:
	cmp	%rsi, %rcx
	jae	.Ldone
	movzbq	(%rdi,%rcx), %rdx
	and	$0xc0, %rdx
	cmp	$0x80, %rdx
	je	.Lskip
	inc	%rax
.Lskip:
	inc	%rcx
	jmp	.Ltail
.Ldone:
	ret
#if !defined(__APPLE__)
	.size	freya_utf8_count, .-freya_utf8_count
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
