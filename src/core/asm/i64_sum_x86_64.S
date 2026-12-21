/* freya_asm_sum_i64: wrapping sum of data[0..length).
 *
 * Contract (see src/machine/machine.h): the caller proves the
 * bounded-sum obligation first, so the reassociated vector
 * sum equals the checked scalar sum and wrapping never
 * occurs. Never reads outside the length-bounded buffer.
 *
 * ABI: System V AMD64 (Linux, macOS). rdi = data,
 * rsi = length, rax = sum. Only caller-saved registers
 * (rax, rcx, xmm0-1) are touched; no stack use, no calls.
 * SSE2 only, part of the x86-64 baseline.
 */
#if defined(__APPLE__)
#define FREYA_SYMBOL(name) _##name
#else
#define FREYA_SYMBOL(name) name
#endif

	.text
	.globl	FREYA_SYMBOL(freya_asm_sum_i64)
#if !defined(__APPLE__)
	.type	freya_asm_sum_i64, @function
#endif
FREYA_SYMBOL(freya_asm_sum_i64):
	pxor	%xmm0, %xmm0
	pxor	%xmm1, %xmm1
	xor	%rcx, %rcx		/* offset */
	cmp	$4, %rsi
	jb	.Ltail
.Lloop4:
	lea	4(%rcx), %rax
	cmp	%rsi, %rax
	ja	.Ltail
	movdqu	(%rdi,%rcx,8), %xmm0
	paddq	16(%rdi,%rcx,8), %xmm0
	paddq	%xmm0, %xmm1
	add	$4, %rcx
	jmp	.Lloop4
.Ltail:
	movdqa	%xmm1, %xmm0
	psrldq	$8, %xmm0
	paddq	%xmm1, %xmm0
	movq	%xmm0, %rax
.Lscalar:
	cmp	%rsi, %rcx
	jae	.Ldone
	add	(%rdi,%rcx,8), %rax
	inc	%rcx
	jmp	.Lscalar
.Ldone:
	ret
#if !defined(__APPLE__)
	.size	freya_asm_sum_i64, .-freya_asm_sum_i64
	.section .note.GNU-stack,"",@progbits
#endif
