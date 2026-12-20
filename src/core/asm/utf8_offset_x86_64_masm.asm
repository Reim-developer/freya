; freya_utf8_offset: byte offset of the index-th codepoint.
;
; Contract (see src/core/utf8.h): input is valid UTF-8, as every
; Freya string is. Returns the offset of the index-th codepoint,
; length when index is the codepoint count, and (size_t)-1 when
; index is past the count. The kernel never reads outside
; data[0..length).
;
; ABI: Microsoft x64. rcx = data, rdx = length, r8 = index,
; rax = offset. Only caller-saved registers (rax, rcx, rdx,
; r8-r11, xmm0-3) are touched; no stack use, no calls. SSE2
; only, part of the x86-64 baseline; the bit count is a SWAR
; sequence because POPCNT is not. This is the MASM twin of
; utf8_offset_x86_64.S; keep the two in step.

.const
; Constant vectors load with movdqu: with several kernel
; objects linked, a .const contribution is not guaranteed
; 16-byte placement, and movdqa would fault on the merge.
align 16
freya_offset_mask db 16 dup(0C0h)
freya_offset_cont db 16 dup(080h)

.code
freya_utf8_offset PROC
	xor	r9, r9			; offset
	xor	r10, r10		; codepoints seen
	cmp	rdx, 32
	jb	offset_tail_entry
	movdqu	xmm2, xmmword ptr [freya_offset_mask]
	movdqu	xmm3, xmmword ptr [freya_offset_cont]
offset_loop32:
	lea	r11, [r9+32]
	cmp	r11, rdx
	ja	offset_tail16
	movdqu	xmm0, xmmword ptr [rcx+r9]
	movdqu	xmm1, xmmword ptr [rcx+r9+16]
	pand	xmm0, xmm2
	pand	xmm1, xmm2
	pcmpeqb	xmm0, xmm3		; 0ffh per continuation byte
	pcmpeqb	xmm1, xmm3
	pmovmskb eax, xmm0
	pmovmskb r11d, xmm1
	shl	r11d, 16
	or	eax, r11d
	not	eax			; start-byte mask, 32 bits
	; SWAR popcount of the mask in eax.
	mov	r11d, eax
	shr	r11d, 1
	and	r11d, 055555555h
	sub	eax, r11d
	mov	r11d, eax
	and	eax, 033333333h
	shr	r11d, 2
	and	r11d, 033333333h
	add	eax, r11d
	mov	r11d, eax
	shr	r11d, 4
	add	eax, r11d
	and	eax, 00f0f0f0fh
	imul	eax, eax, 01010101h
	shr	eax, 24			; starts in this block
	lea	r11, [r10+rax]
	cmp	r11, r8
	ja	offset_scalar			; crossing inside: walk it
	mov	r10, r11
	add	r9, 32
	jmp	offset_loop32
offset_tail_entry:
	cmp	rdx, 16
	jb	offset_scalar
	movdqu	xmm2, xmmword ptr [freya_offset_mask]
	movdqu	xmm3, xmmword ptr [freya_offset_cont]
	jmp	offset_step16
offset_tail16:
	lea	r11, [r9+16]
	cmp	r11, rdx
	ja	offset_scalar
offset_step16:
	movdqu	xmm0, xmmword ptr [rcx+r9]
	pand	xmm0, xmm2
	pcmpeqb	xmm0, xmm3
	pmovmskb eax, xmm0
	not	eax
	and	eax, 0ffffh
	mov	r11d, eax
	shr	r11d, 1
	and	r11d, 05555h
	sub	eax, r11d
	mov	r11d, eax
	and	eax, 03333h
	shr	r11d, 2
	and	r11d, 03333h
	add	eax, r11d
	mov	r11d, eax
	shr	r11d, 4
	add	eax, r11d
	and	eax, 00f0fh
	mov	r11d, eax
	shr	r11d, 8
	add	eax, r11d
	and	eax, 01fh
	lea	r11, [r10+rax]
	cmp	r11, r8
	ja	offset_scalar
	mov	r10, r11
	add	r9, 16
offset_scalar:
	cmp	r9, rdx
	jae	offset_end_of_data
	movzx	eax, byte ptr [rcx+r9]
	and	eax, 0C0h
	cmp	eax, 080h
	je	offset_skip
	cmp	r10, r8
	je	offset_done
	inc	r10
offset_skip:
	inc	r9
	jmp	offset_scalar
offset_end_of_data:
	cmp	r10, r8
	je	offset_done
	mov	rax, -1
	ret
offset_done:
	mov	rax, r9
	ret
freya_utf8_offset ENDP
END
