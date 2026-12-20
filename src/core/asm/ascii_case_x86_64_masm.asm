; freya_ascii_case: ASCII case mapping with an all-ASCII proof.
;
; Contract (see src/core/bytes.h): writes the case-mapped bytes
; to out[0..length) and returns 1 when every input byte is
; ASCII. When any byte is non-ASCII it returns 0 and the output
; is unspecified; the caller redoes the mapping on the
; codepoint path. The kernel never reads or writes outside the
; two length-bounded buffers. The buffers may be identical
; (each block is loaded before it is stored) but must not
; partially overlap.
;
; ABI: Microsoft x64. rcx = data, rdx = out, r8 = length,
; r9d = upper (nonzero maps a-z up, zero maps A-Z down),
; eax = all-ASCII flag. Only caller-saved registers (rax, rcx,
; rdx, r8-r11, xmm0-5) are touched; xmm6 and above are
; callee-saved on Windows and stay untouched. No stack use, no
; calls. SSE2 only, part of the x86-64 baseline. This is the
; MASM twin of ascii_case_x86_64.S, at 16 bytes per step
; because the 32-byte form needs a sixth vector register;
; keep the contract and method in step.
;
; Method: a lane is a letter of the selected case when
; (byte - lo) saturating-subtracted by 25 reaches zero, where
; lo is 'a' or 'A'; one unsigned range test covers
; both bounds, non-ASCII bytes included. Selected lanes
; subtract the delta (+32 to upper, -32 to lower). The high
; bits of every loaded block accumulate into a mask, so the
; all-ASCII answer costs no second pass.

.const
; Constant vectors load with movdqu: with several kernel
; objects linked, a .const contribution is not guaranteed
; 16-byte placement, and movdqa would fault on the merge.
align 16
freya_case_upper_lo db 16 dup(061h)
freya_case_lower_lo db 16 dup(041h)
freya_case_upper_delta db 16 dup(020h)
freya_case_lower_delta db 16 dup(0E0h)
freya_case_range db 16 dup(25)

.code
freya_ascii_case PROC
	xor	r10, r10		; offset
	test	r9d, r9d
	jz	case_lower
	movdqu	xmm2, xmmword ptr [freya_case_upper_lo]
	movdqu	xmm4, xmmword ptr [freya_case_upper_delta]
	jmp	case_ready
case_lower:
	movdqu	xmm2, xmmword ptr [freya_case_lower_lo]
	movdqu	xmm4, xmmword ptr [freya_case_lower_delta]
case_ready:
	movdqu	xmm3, xmmword ptr [freya_case_range]
	pxor	xmm5, xmm5		; zero lanes
	xor	r11d, r11d		; accumulated high bits
	cmp	r8, 16
	jb	case_tail
case_loop16:
	lea	rax, [r10+16]
	cmp	rax, r8
	ja	case_tail
	movdqu	xmm0, xmmword ptr [rcx+r10]
	pmovmskb eax, xmm0
	or	r11d, eax
	movdqa	xmm1, xmm0
	psubb	xmm1, xmm2
	psubusb	xmm1, xmm3
	pcmpeqb	xmm1, xmm5		; 0ffh per letter
	pand	xmm1, xmm4
	psubb	xmm0, xmm1
	movdqu	xmmword ptr [rdx+r10], xmm0
	add	r10, 16
	jmp	case_loop16
case_tail:
	cmp	r10, r8
	jae	case_done
	movzx	eax, byte ptr [rcx+r10]
	test	al, 080h
	jz	case_ascii_byte
	or	r11d, 1
case_ascii_byte:
	test	r9d, r9d
	jz	case_tail_lower
	lea	rax, [rax-97]
	cmp	rax, 25
	ja	case_store_back
	movzx	eax, byte ptr [rcx+r10]
	sub	eax, 32
	jmp	case_store
case_tail_lower:
	lea	rax, [rax-65]
	cmp	rax, 25
	ja	case_store_back
	movzx	eax, byte ptr [rcx+r10]
	add	eax, 32
	jmp	case_store
case_store_back:
	movzx	eax, byte ptr [rcx+r10]
case_store:
	mov	byte ptr [rdx+r10], al
	inc	r10
	jmp	case_tail
case_done:
	xor	eax, eax
	test	r11d, r11d
	sete	al
	ret
freya_ascii_case ENDP
END
