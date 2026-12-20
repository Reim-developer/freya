; freya_utf8_count: count codepoints in valid UTF-8.
;
; Contract (see src/core/utf8.h): a codepoint starts at every byte
; whose top two bits are not 10, so the count is the length minus
; the number of continuation bytes. Input is valid UTF-8, as every
; Freya string is; the kernel never reads outside data[0..length).
;
; ABI: Microsoft x64. rcx = data, rdx = length, rax = count.
; Only caller-saved registers (rax, rcx, rdx, r8-r10, xmm0-3) are
; touched; no stack use, no calls. SSE2 only, which is part of
; the x86-64 baseline; the bit count is a SWAR sequence because
; POPCNT is not. This is the MASM twin of utf8_count_x86_64.S;
; keep the two in step.
;
; Method: 32 bytes per step. Two SSE2 compares mark the
; continuation bytes, their movemasks combine into one 32-bit
; mask, and a SWAR popcount counts it; a 16-byte step and a
; scalar tail finish the remainder.

.const
; Constant vectors load with movdqu: with several kernel
; objects linked, a .const contribution is not guaranteed
; 16-byte placement, and movdqa would fault on the merge.
align 16
freya_utf8_mask db 16 dup(0C0h)
freya_utf8_cont db 16 dup(080h)

.code
freya_utf8_count PROC
	xor	rax, rax		; count
	xor	r8, r8			; offset
	cmp	rdx, 32
	jb	count_tail_entry
	movdqu	xmm2, xmmword ptr [freya_utf8_mask]
	movdqu	xmm3, xmmword ptr [freya_utf8_cont]
count_loop32:
	lea	r9, [r8+32]
	cmp	r9, rdx
	ja	count_tail16
	movdqu	xmm0, xmmword ptr [rcx+r8]
	movdqu	xmm1, xmmword ptr [rcx+r8+16]
	pand	xmm0, xmm2
	pand	xmm1, xmm2
	pcmpeqb	xmm0, xmm3		; 0ffh per continuation byte
	pcmpeqb	xmm1, xmm3
	pmovmskb r9d, xmm0
	pmovmskb r10d, xmm1
	shl	r10d, 16
	or	r9d, r10d		; continuation mask, 32 bits
	; SWAR popcount of the mask in r9d.
	mov	r10d, r9d
	shr	r10d, 1
	and	r10d, 055555555h
	sub	r9d, r10d
	mov	r10d, r9d
	and	r9d, 033333333h
	shr	r10d, 2
	and	r10d, 033333333h
	add	r9d, r10d
	mov	r10d, r9d
	shr	r10d, 4
	add	r9d, r10d
	and	r9d, 00f0f0f0fh
	imul	r9d, r9d, 01010101h
	shr	r9d, 24
	add	rax, 32
	sub	rax, r9
	add	r8, 32
	jmp	count_loop32
count_tail_entry:
	cmp	rdx, 16
	jb	count_scalar
	movdqu	xmm2, xmmword ptr [freya_utf8_mask]
	movdqu	xmm3, xmmword ptr [freya_utf8_cont]
	jmp	count_step16
count_tail16:
	lea	r9, [r8+16]
	cmp	r9, rdx
	ja	count_scalar
count_step16:
	movdqu	xmm0, xmmword ptr [rcx+r8]
	pand	xmm0, xmm2
	pcmpeqb	xmm0, xmm3
	pmovmskb r9d, xmm0
	mov	r10d, r9d
	shr	r10d, 1
	and	r10d, 05555h
	sub	r9d, r10d
	mov	r10d, r9d
	and	r9d, 03333h
	shr	r10d, 2
	and	r10d, 03333h
	add	r9d, r10d
	mov	r10d, r9d
	shr	r10d, 4
	add	r9d, r10d
	and	r9d, 00f0fh
	mov	r10d, r9d
	shr	r10d, 8
	add	r9d, r10d
	and	r9d, 01fh
	add	rax, 16
	sub	rax, r9
	add	r8, 16
count_scalar:
	cmp	r8, rdx
	jae	count_done
	movzx	r9d, byte ptr [rcx+r8]
	and	r9d, 0C0h
	cmp	r9d, 080h
	je	count_skip
	inc	rax
count_skip:
	inc	r8
	jmp	count_scalar
count_done:
	ret
freya_utf8_count ENDP
END
