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
 * ABI: System V AMD64 (Linux, macOS). rdi = data, rsi = out,
 * rdx = length, ecx = upper (nonzero maps a-z up, zero maps
 * A-Z down), eax = all-ASCII flag. Only caller-saved registers
 * (rax, rcx, r8-r10, xmm0-6) are touched; no stack use, no
 * calls. SSE2 only, part of the x86-64 baseline.
 *
 * Method: a lane is a letter of the selected case when
 * (byte - lo) saturating-subtracted by 25 reaches zero, where
 * lo is 'a' or 'A'; bytes below the range wrap to
 * large unsigned values and bytes above it stay positive, so
 * one unsigned range test covers both bounds, non-ASCII bytes
 * included. Selected lanes subtract the delta (+32 to upper,
 * -32 to lower, so one subtract serves both). The high bits of
 * every loaded block accumulate into a mask, so the all-ASCII
 * answer costs no second pass.
 */
#if defined(__APPLE__)
#define FREYA_SYMBOL(name) _##name
#else
#define FREYA_SYMBOL(name) name
#endif

	.text
	.globl	FREYA_SYMBOL(freya_ascii_case)
#if !defined(__APPLE__)
	.type	freya_ascii_case, @function
#endif
FREYA_SYMBOL(freya_ascii_case):
	mov	%ecx, %r9d		/* upper flag for the tail */
	xor	%rcx, %rcx		/* offset */
	test	%r9d, %r9d
	jz	.Llower
	movdqa	.Lupper_lo(%rip), %xmm2	/* 'a' */
	movdqa	.Lupper_delta(%rip), %xmm4 /* +32 */
	jmp	.Lready
.Llower:
	movdqa	.Llower_lo(%rip), %xmm2	/* 'A' */
	movdqa	.Llower_delta(%rip), %xmm4 /* -32 */
.Lready:
	movdqa	.Lrange(%rip), %xmm3	/* 25 lanes */
	pxor	%xmm5, %xmm5		/* zero lanes */
	xor	%r8d, %r8d		/* accumulated high bits */
	cmp	$32, %rdx
	jb	.Ltail
.Lloop32:
	lea	32(%rcx), %rax
	cmp	%rdx, %rax
	ja	.Ltail
	movdqu	(%rdi,%rcx), %xmm0
	movdqu	16(%rdi,%rcx), %xmm1
	pmovmskb %xmm0, %eax
	or	%eax, %r8d
	pmovmskb %xmm1, %eax
	or	%eax, %r8d
	movdqa	%xmm0, %xmm6
	psubb	%xmm2, %xmm6
	psubusb	%xmm3, %xmm6
	pcmpeqb	%xmm5, %xmm6		/* 0xff per letter */
	pand	%xmm4, %xmm6
	psubb	%xmm6, %xmm0
	movdqu	%xmm0, (%rsi,%rcx)
	movdqa	%xmm1, %xmm6
	psubb	%xmm2, %xmm6
	psubusb	%xmm3, %xmm6
	pcmpeqb	%xmm5, %xmm6
	pand	%xmm4, %xmm6
	psubb	%xmm6, %xmm1
	movdqu	%xmm1, 16(%rsi,%rcx)
	add	$32, %rcx
	jmp	.Lloop32
.Ltail:
	cmp	%rdx, %rcx
	jae	.Ldone
	movzbq	(%rdi,%rcx), %rax
	test	$0x80, %al
	jz	.Lascii_byte
	or	$1, %r8d
.Lascii_byte:
	test	%r9d, %r9d
	jz	.Ltail_lower
	lea	-97(%rax), %r10
	cmp	$25, %r10
	ja	.Lstore
	sub	$32, %rax
	jmp	.Lstore
.Ltail_lower:
	lea	-65(%rax), %r10
	cmp	$25, %r10
	ja	.Lstore
	add	$32, %rax
.Lstore:
	mov	%al, (%rsi,%rcx)
	inc	%rcx
	jmp	.Ltail
.Ldone:
	xor	%rax, %rax
	test	%r8d, %r8d
	sete	%al
	ret
#if !defined(__APPLE__)
	.size	freya_ascii_case, .-freya_ascii_case
	.section .note.GNU-stack,"",@progbits
#endif
#if defined(__APPLE__)
	.section __TEXT,__const
#else
	.section .rodata
#endif
	.p2align 4
.Lupper_lo:	.fill	16, 1, 0x61
.Llower_lo:	.fill	16, 1, 0x41
.Lupper_delta:	.fill	16, 1, 0x20
.Llower_delta:	.fill	16, 1, 0xe0
.Lrange:	.fill	16, 1, 25
