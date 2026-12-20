; freya_find_pair: first position matching a byte pair.
;
; Contract (see src/core/bytes.h): returns the smallest
; position at or after from with data[position] == first and
; data[position + gap] == last, or (size_t)-1 when there is
; none. gap is at least 1. The kernel never reads outside
; data[0..length).
;
; ABI: Microsoft x64. rcx = data, rdx = length,
; r8d = first | last << 8, r9 = from, gap is the fifth
; argument on the stack at [rsp+40] (return address plus the
; 32-byte shadow space). rax = position. Only caller-saved
; registers (rax, rcx, rdx, r8-r11, xmm0-3) are touched; no
; stack use beyond reading the argument, no calls. SSE2 only,
; part of the x86-64 baseline. This is the MASM twin of
; find_pair_x86_64.S; keep the two in step.
;
; Method: broadcast both bytes, compare a 32-byte window at the
; position and at position + gap, and take the lowest set bit
; of the combined mask.

.code
freya_find_pair PROC
	mov	r10, qword ptr [rsp+40]	; gap
	mov	r11, r9			; position
	; Broadcast first into xmm2 and last into xmm3.
	movd	xmm2, r8d
	pshufd	xmm2, xmm2, 0
	punpcklbw xmm2, xmm2
	punpcklwd xmm2, xmm2
	pshufd	xmm2, xmm2, 0
	movd	xmm3, r8d
	psrld	xmm3, 8
	pshufd	xmm3, xmm3, 0
	punpcklbw xmm3, xmm3
	punpcklwd xmm3, xmm3
	pshufd	xmm3, xmm3, 0
	cmp	rdx, 32
	jb	pair_scalar
pair_loop32:
	lea	rax, [r11+r10+32]
	cmp	rax, rdx
	ja	pair_scalar
	movdqu	xmm0, xmmword ptr [rcx+r11]
	lea	rax, [rcx+r10]
	movdqu	xmm1, xmmword ptr [rax+r11]
	pcmpeqb	xmm0, xmm2
	pcmpeqb	xmm1, xmm3
	pand	xmm0, xmm1
	pmovmskb r9d, xmm0
	test	r9d, r9d
	jnz	pair_hit16
	movdqu	xmm0, xmmword ptr [rcx+r11+16]
	movdqu	xmm1, xmmword ptr [rax+r11+16]
	pcmpeqb	xmm0, xmm2
	pcmpeqb	xmm1, xmm3
	pand	xmm0, xmm1
	pmovmskb r9d, xmm0
	test	r9d, r9d
	jnz	pair_hit32
	add	r11, 32
	jmp	pair_loop32
pair_hit32:
	add	r11, 16
pair_hit16:
	bsf	eax, r9d
	add	rax, r11
	ret
pair_scalar:
	lea	rax, [r11+r10]
	cmp	rax, rdx
	jae	pair_none
	movzx	eax, byte ptr [rcx+r11]
	cmp	al, r8b
	jne	pair_next
	lea	rax, [r11+r10]
	movzx	eax, byte ptr [rcx+rax]
	mov	r9d, r8d
	shr	r9d, 8
	cmp	al, r9b
	je	pair_done
pair_next:
	inc	r11
	jmp	pair_scalar
pair_none:
	mov	rax, -1
	ret
pair_done:
	mov	rax, r11
	ret
freya_find_pair ENDP
END
