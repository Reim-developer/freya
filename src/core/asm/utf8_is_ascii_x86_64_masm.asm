; freya_utf8_is_ascii: whether every byte is below 0x80.
;
; Contract (see src/core/utf8.h): returns 1 when all bytes are
; ASCII, 0 at the first byte with the high bit set. The kernel
; never reads outside data[0..length).
;
; ABI: Microsoft x64. rcx = data, rdx = length, eax = answer.
; Only caller-saved registers (rax, rcx, rdx, r8-r9, xmm0-1)
; are touched; no stack use, no calls. SSE2 only, which is
; part of the x86-64 baseline. This is the MASM twin of
; utf8_is_ascii_x86_64.S; keep the two in step.
;
; Method: 64 bytes per step, OR-ing four SSE2 vectors and
; testing the sign bits once with pmovmskb; a 16-byte step
; and a scalar tail finish the remainder.

.code
freya_utf8_is_ascii PROC
	xor	r8, r8			; offset
	cmp	rdx, 64
	jb	ascii_tail16_entry
ascii_loop64:
	lea	r9, [r8+64]
	cmp	r9, rdx
	ja	ascii_tail16
	movdqu	xmm0, xmmword ptr [rcx+r8]
	movdqu	xmm1, xmmword ptr [rcx+r8+16]
	por	xmm0, xmm1
	movdqu	xmm1, xmmword ptr [rcx+r8+32]
	por	xmm0, xmm1
	movdqu	xmm1, xmmword ptr [rcx+r8+48]
	por	xmm0, xmm1
	pmovmskb r9d, xmm0
	test	r9d, r9d
	jnz	ascii_no
	add	r8, 64
	jmp	ascii_loop64
ascii_tail16_entry:
	cmp	rdx, 16
	jb	ascii_scalar
ascii_tail16:
	lea	r9, [r8+16]
	cmp	r9, rdx
	ja	ascii_scalar
	movdqu	xmm0, xmmword ptr [rcx+r8]
	pmovmskb r9d, xmm0
	test	r9d, r9d
	jnz	ascii_no
	add	r8, 16
	jmp	ascii_tail16
ascii_scalar:
	cmp	r8, rdx
	jae	ascii_yes
	movzx	r9d, byte ptr [rcx+r8]
	test	r9d, 080h
	jnz	ascii_no
	inc	r8
	jmp	ascii_scalar
ascii_yes:
	mov	eax, 1
	ret
ascii_no:
	xor	eax, eax
	ret
freya_utf8_is_ascii ENDP
END
