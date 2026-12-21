; freya_asm_sum_i64: wrapping sum of data[0..length).
;
; Contract (see src/machine/machine.h): the caller proves the
; bounded-sum obligation first, so the reassociated vector
; sum equals the checked scalar sum and wrapping never
; occurs. Never reads outside the length-bounded buffer.
;
; ABI: Microsoft x64. rcx = data, rdx = length, rax = sum.
; Only caller-saved registers (rax, rcx, rdx, r8, xmm0-1)
; are touched; xmm6 and above are callee-saved on Windows
; and stay untouched. No stack use, no calls. SSE2 only,
; part of the x86-64 baseline. This is the MASM twin of
; i64_sum_x86_64.S; keep contract and method in step.

.code
freya_asm_sum_i64 PROC
	pxor	xmm0, xmm0
	pxor	xmm1, xmm1
	xor	r8, r8			; offset
	cmp	rdx, 4
	jb	sum_tail
sum_loop4:
	lea	rax, [r8+4]
	cmp	rax, rdx
	ja	sum_tail
	movdqu	xmm0, xmmword ptr [rcx+r8*8]
	paddq	xmm0, xmmword ptr [rcx+r8*8+16]
	paddq	xmm1, xmm0
	add	r8, 4
	jmp	sum_loop4
sum_tail:
	movdqa	xmm0, xmm1
	psrldq	xmm0, 8
	paddq	xmm0, xmm1
	movq	rax, xmm0
sum_scalar:
	cmp	r8, rdx
	jae	sum_done
	add	rax, qword ptr [rcx+r8*8]
	inc	r8
	jmp	sum_scalar
sum_done:
	ret
freya_asm_sum_i64 ENDP
END
