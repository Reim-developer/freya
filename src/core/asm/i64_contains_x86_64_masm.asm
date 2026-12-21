; freya_asm_contains_i64: whether value occurs in data.
;
; Contract (see src/machine/machine.h): returns 1 when any of
; data[0..length) equals value, else 0. Never reads outside
; the length-bounded buffer.
;
; ABI: Microsoft x64. rcx = data, rdx = length, r8 = value,
; eax = answer. Only caller-saved registers (rax, rcx, rdx,
; r8-r11, xmm0-2) are touched; xmm6 and above are callee-saved
; on Windows and stay untouched. No stack use, no calls.
; SSE2 only, part of the x86-64 baseline: 64-bit compare is
; SSE4.1, so 32-bit halves compare and AND. This is the MASM
; twin of i64_contains_x86_64.S; keep contract and method in
; step.

.code
freya_asm_contains_i64 PROC
	movq	xmm2, r8
	pshufd	xmm2, xmm2, 44h		; broadcast value
	xor	r9, r9			; offset
	cmp	rdx, 8
	jb	contains_tail
contains_loop8:
	lea	rax, [r9+8]
	cmp	rax, rdx
	ja	contains_tail
	xor	r10d, r10d
	movdqu	xmm0, xmmword ptr [rcx+r9*8]
	pcmpeqd	xmm0, xmm2
	movdqa	xmm1, xmm0
	pshufd	xmm1, xmm1, 0B1h
	pand	xmm0, xmm1
	pmovmskb eax, xmm0
	or	r10d, eax
	movdqu	xmm0, xmmword ptr [rcx+r9*8+16]
	pcmpeqd	xmm0, xmm2
	movdqa	xmm1, xmm0
	pshufd	xmm1, xmm1, 0B1h
	pand	xmm0, xmm1
	pmovmskb eax, xmm0
	or	r10d, eax
	movdqu	xmm0, xmmword ptr [rcx+r9*8+32]
	pcmpeqd	xmm0, xmm2
	movdqa	xmm1, xmm0
	pshufd	xmm1, xmm1, 0B1h
	pand	xmm0, xmm1
	pmovmskb eax, xmm0
	or	r10d, eax
	movdqu	xmm0, xmmword ptr [rcx+r9*8+48]
	pcmpeqd	xmm0, xmm2
	movdqa	xmm1, xmm0
	pshufd	xmm1, xmm1, 0B1h
	pand	xmm0, xmm1
	pmovmskb eax, xmm0
	or	r10d, eax
	test	r10d, r10d
	jnz	contains_yes
	add	r9, 8
	jmp	contains_loop8
contains_tail:
	cmp	r9, rdx
	jae	contains_no
	cmp	r8, qword ptr [rcx+r9*8]
	je	contains_yes
	inc	r9
	jmp	contains_tail
contains_yes:
	mov	eax, 1
	ret
contains_no:
	xor	eax, eax
	ret
freya_asm_contains_i64 ENDP
END
