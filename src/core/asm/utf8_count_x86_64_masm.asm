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

.const
align 16
freya_utf8_mask db 16 dup(0C0h)
freya_utf8_cont db 16 dup(080h)

.code
freya_utf8_count PROC
	xor	rax, rax		; count
	xor	r8, r8			; offset
	cmp	rdx, 16
	jb	tail
	movdqa	xmm2, xmmword ptr [freya_utf8_mask]
	movdqa	xmm3, xmmword ptr [freya_utf8_cont]
loop16:
	movdqu	xmm0, xmmword ptr [rcx+r8]
	pand	xmm0, xmm2
	pcmpeqb	xmm0, xmm3		; 0ffh per continuation byte
	pmovmskb r9d, xmm0
	; SWAR popcount of the 16-bit mask in r9d.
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
	lea	r9, [r8+16]
	cmp	r9, rdx
	jbe	loop16
tail:
	cmp	r8, rdx
	jae	done
	movzx	r9d, byte ptr [rcx+r8]
	and	r9d, 0C0h
	cmp	r9d, 080h
	je	skip
	inc	rax
skip:
	inc	r8
	jmp	tail
done:
	ret
freya_utf8_count ENDP
END
