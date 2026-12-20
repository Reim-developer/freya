/* freya_utf8_is_ascii: whether every byte is below 0x80.
 *
 * Contract (see src/core/utf8.h): returns 1 when all bytes are
 * ASCII, 0 at the first byte with the high bit set. The kernel
 * never reads outside data[0..length).
 *
 * ABI: System V AMD64 (Linux, macOS). rdi = data, rsi = length,
 * eax = answer. Only caller-saved registers (rax, rcx, rdx,
 * xmm0-1) are touched; no stack use, no calls. SSE2 only, which
 * is part of the x86-64 baseline.
 *
 * Method: 64 bytes per step, OR-ing four SSE2 vectors and
 * testing the sign bits once with pmovmskb; a 16-byte step and
 * a scalar tail finish the remainder.
 */
#if defined(__APPLE__)
#define FREYA_SYMBOL(name) _##name
#else
#define FREYA_SYMBOL(name) name
#endif

	.text
	.globl	FREYA_SYMBOL(freya_utf8_is_ascii)
#if !defined(__APPLE__)
	.type	freya_utf8_is_ascii, @function
#endif
FREYA_SYMBOL(freya_utf8_is_ascii):
	xor	%rcx, %rcx		/* offset */
	cmp	$64, %rsi
	jb	.Ltail16_entry
.Lloop64:
	lea	64(%rcx), %rdx
	cmp	%rsi, %rdx
	ja	.Ltail16
	movdqu	(%rdi,%rcx), %xmm0
	movdqu	16(%rdi,%rcx), %xmm1
	por	%xmm1, %xmm0
	movdqu	32(%rdi,%rcx), %xmm1
	por	%xmm1, %xmm0
	movdqu	48(%rdi,%rcx), %xmm1
	por	%xmm1, %xmm0
	pmovmskb %xmm0, %edx
	test	%edx, %edx
	jnz	.Lno
	add	$64, %rcx
	jmp	.Lloop64
.Ltail16_entry:
	cmp	$16, %rsi
	jb	.Lscalar
.Ltail16:
	lea	16(%rcx), %rdx
	cmp	%rsi, %rdx
	ja	.Lscalar
	movdqu	(%rdi,%rcx), %xmm0
	pmovmskb %xmm0, %edx
	test	%edx, %edx
	jnz	.Lno
	add	$16, %rcx
	jmp	.Ltail16
.Lscalar:
	cmp	%rsi, %rcx
	jae	.Lyes
	movzbq	(%rdi,%rcx), %rdx
	test	$0x80, %rdx
	jnz	.Lno
	inc	%rcx
	jmp	.Lscalar
.Lyes:
	mov	$1, %eax
	ret
.Lno:
	xor	%eax, %eax
	ret
#if !defined(__APPLE__)
	.size	freya_utf8_is_ascii, .-freya_utf8_is_ascii
	.section .note.GNU-stack,"",@progbits
#endif
