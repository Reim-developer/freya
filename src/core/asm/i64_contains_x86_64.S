/* freya_asm_contains_i64: whether value occurs in data.
 *
 * Contract (see src/machine/machine.h): returns 1 when any of
 * data[0..length) equals value, else 0. Never reads outside
 * the length-bounded buffer.
 *
 * ABI: System V AMD64 (Linux, macOS). rdi = data,
 * rsi = length, rdx = value, eax = answer. Only caller-saved
 * registers (rax, rcx, r8, xmm0-2) are touched; no stack use,
 * no calls. SSE2 only, part of the x86-64 baseline: 64-bit
 * compare is SSE4.1, so 32-bit halves compare and AND.
 */
#if defined(__APPLE__)
#define FREYA_SYMBOL(name) _##name
#else
#define FREYA_SYMBOL(name) name
#endif

	.text
	.globl	FREYA_SYMBOL(freya_asm_contains_i64)
#if !defined(__APPLE__)
	.type	freya_asm_contains_i64, @function
#endif
FREYA_SYMBOL(freya_asm_contains_i64):
	movq	%rdx, %xmm2
	pshufd	$0x44, %xmm2, %xmm2	/* broadcast value */
	xor	%rcx, %rcx		/* offset */
	cmp	$8, %rsi
	jb	.Ltail
.Lloop8:
	lea	8(%rcx), %rax
	cmp	%rsi, %rax
	ja	.Ltail
	xor	%r8d, %r8d
	movdqu	(%rdi,%rcx,8), %xmm0
	pcmpeqd	%xmm2, %xmm0
	movdqa	%xmm0, %xmm1
	pshufd	$0xB1, %xmm1, %xmm1
	pand	%xmm1, %xmm0
	pmovmskb %xmm0, %eax
	or	%eax, %r8d
	movdqu	16(%rdi,%rcx,8), %xmm0
	pcmpeqd	%xmm2, %xmm0
	movdqa	%xmm0, %xmm1
	pshufd	$0xB1, %xmm1, %xmm1
	pand	%xmm1, %xmm0
	pmovmskb %xmm0, %eax
	or	%eax, %r8d
	movdqu	32(%rdi,%rcx,8), %xmm0
	pcmpeqd	%xmm2, %xmm0
	movdqa	%xmm0, %xmm1
	pshufd	$0xB1, %xmm1, %xmm1
	pand	%xmm1, %xmm0
	pmovmskb %xmm0, %eax
	or	%eax, %r8d
	movdqu	48(%rdi,%rcx,8), %xmm0
	pcmpeqd	%xmm2, %xmm0
	movdqa	%xmm0, %xmm1
	pshufd	$0xB1, %xmm1, %xmm1
	pand	%xmm1, %xmm0
	pmovmskb %xmm0, %eax
	or	%eax, %r8d
	test	%r8d, %r8d
	jnz	.Lyes
	add	$8, %rcx
	jmp	.Lloop8
.Ltail:
	cmp	%rsi, %rcx
	jae	.Lno
	cmp	%rdx, (%rdi,%rcx,8)
	je	.Lyes
	inc	%rcx
	jmp	.Ltail
.Lyes:
	mov	$1, %eax
	ret
.Lno:
	xor	%eax, %eax
	ret
#if !defined(__APPLE__)
	.size	freya_asm_contains_i64, .-freya_asm_contains_i64
	.section .note.GNU-stack,"",@progbits
#endif
