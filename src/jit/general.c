#include "freya/jit.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "core/utf8.h"
#include "jit/emit_state.h"
#include "jit/internal.h"

/* General-path x86-64 emission (ARM64: general_arm64.c). Registers:
   rbx = JIT context, r13 = FreyaJitFrame, r14 = frame slots base
   (locals, then operand stack), r12 = operand-stack top. Slots are
   32-byte FreyaValues in heap memory shared with the VM value stack;
   it may move when a helper grows the stack, so reload r14 and r12
   from the frame after every helper call and never hold a slot pointer
   across one. Simple operations emit natively with inline
   retain/release fast paths; struct, tuple, and slotted enum copies
   use the retain helper; complex opcodes call per-category helpers
   with packed-immediate operands. Eligibility proved operand depth per
   instruction, so the synchronized stack count is an immediate and
   error exits restore r12 to the exact owned top. System V passes
   context and frame in rdi/rsi; Windows x64 in rcx/rdx, with
   rcx/rdx/r8/r9 helper arguments and the 32-byte shadow space inside
   the 48-byte stack adjustment. rsp is 16-byte aligned at helper
   calls; rbx/r12/r13/r14/rbp are callee-saved on both conventions, and
   Windows also saves rsi, used as scratch. */

#if FREYA_JIT_X86_64

typedef FreyaJitEmit Gen;

#define EMIT(gen, ...) FREYA_JIT_EMIT(gen, __VA_ARGS__)

static size_t emit_jcc(Gen *gen, uint8_t cc) {
    size_t pos;
    EMIT(gen, 0x0f, cc);
    pos = gen->code.count;
    freya_emit_u32(&gen->code, 0);
    return pos;
}

static size_t emit_jmp(Gen *gen) {
    size_t pos;
    EMIT(gen, 0xe9);
    pos = gen->code.count;
    freya_emit_u32(&gen->code, 0);
    return pos;
}

static void patch_here(Gen *gen, size_t pos) {
    freya_emit_patch_rel32(&gen->code, pos, gen->code.count);
}

static void emit_call_rax(Gen *gen, uintptr_t target) {
    freya_jit_emit_mov_rax_imm64(gen, (uint64_t)target);
    EMIT(gen, 0xff, 0xd0); /* call rax */
}

/* Error exit: record the diagnostic fields, restore r12 to the
   owned operand top at this instruction, return -1. */
static void emit_error_stub(Gen *gen, FreyaJitError error,
                            size_t bc_offset, size_t locals,
                            long depth) {
    uint32_t error_function;
    uint32_t error_offset;
    freya_jit_error_site(gen, bc_offset, &error_function,
                         &error_offset);
    EMIT(gen, 0xc7, 0x43, 0x0c); /* mov [rbx+12], func */
    freya_emit_u32(&gen->code, error_function);
    EMIT(gen, 0xc7, 0x43, 0x10); /* mov [rbx+16], offset */
    freya_emit_u32(&gen->code, error_offset);
    EMIT(gen, 0xc7, 0x43, 0x08); /* mov [rbx+8], code */
    freya_emit_u32(&gen->code, (uint32_t)error);
    EMIT(gen, 0x4d, 0x8d, 0xa6); /* lea r12, [r14+disp32] */
    freya_emit_u32(&gen->code,
                   (uint32_t)((locals + (size_t)depth) * 32));
    EMIT(gen, 0xb8, 0xff, 0xff, 0xff, 0xff); /* mov eax, -1 */
    EMIT(gen, 0xe9);
    freya_jit_emit_jump_to(gen, SIZE_MAX);
}

static void emit_cond_error(Gen *gen, uint8_t cc, FreyaJitError error,
                            size_t bc_offset, size_t locals, long depth) {
    size_t cond_pos = emit_jcc(gen, cc);
    size_t over_pos = emit_jmp(gen);
    patch_here(gen, cond_pos);
    emit_error_stub(gen, error, bc_offset, locals, depth);
    patch_here(gen, over_pos);
}

/* Helper call with baked operands: synchronize the VM stack count,
   call, reload the possibly moved frame base and top, and exit on
   failure with the exact owned stack the helper restored. */
static void emit_helper_call(Gen *gen, uintptr_t helper,
                             uint64_t packed, size_t bc_offset,
                             size_t locals, long depth) {
    uint32_t error_function;
    uint32_t error_offset;
    freya_jit_error_site(gen, bc_offset, &error_function,
                         &error_offset);
    /* Attribute the helper's span and chunk operands to
       the function the instruction came from: an inlined
       callee by index plus one in the frame field at 144,
       the frame's own function as zero. The store is
       unconditional because a helper that reads no span -
       the finalizer drain at a splice entry, a yield -
       leaves the field as it found it, and a stale callee
       attribution would pair the next caller helper with
       the callee chunk at a caller offset. */
    EMIT(gen, 0x49, 0xc7, 0x85); /* mov qword [r13+144], imm32 */
    freya_emit_u32(&gen->code, 144);
    freya_emit_u32(&gen->code,
                   error_function != gen->function_index
                       ? error_function + 1
                       : 0);
    bc_offset = error_offset;
    EMIT(gen, 0x49, 0x8b, 0x45, 0x58); /* mov rax, [r13+88] */
    EMIT(gen, 0x48, 0xc7, 0x00);       /* mov qword [rax], count */
    freya_emit_u32(&gen->code,
                   (uint32_t)(locals + (size_t)depth));
#if FREYA_JIT_WINDOWS
    EMIT(gen, 0x48, 0x89, 0xd9);       /* mov rcx, rbx */
    EMIT(gen, 0x4c, 0x89, 0xea);       /* mov rdx, r13 */
    EMIT(gen, 0x49, 0xb8);             /* mov r8, packed */
    freya_emit_u64(&gen->code, packed);
    EMIT(gen, 0x41, 0xb9);             /* mov r9d, offset */
    freya_emit_u32(&gen->code, (uint32_t)bc_offset);
#else
    EMIT(gen, 0x48, 0x89, 0xdf);       /* mov rdi, rbx */
    EMIT(gen, 0x4c, 0x89, 0xee);       /* mov rsi, r13 */
    EMIT(gen, 0x48, 0xba);             /* mov rdx, packed */
    freya_emit_u64(&gen->code, packed);
    EMIT(gen, 0xb9);                   /* mov ecx, offset */
    freya_emit_u32(&gen->code, (uint32_t)bc_offset);
#endif
    emit_call_rax(gen, helper);
    EMIT(gen, 0x4d, 0x8b, 0x75, 0x00); /* mov r14, [r13] */
    EMIT(gen, 0x4d, 0x8b, 0x65, 0x08); /* mov r12, [r13+8] */
    EMIT(gen, 0x85, 0xc0);             /* test eax, eax */
    EMIT(gen, 0x0f, 0x85);             /* jne epilogue */
    freya_jit_emit_jump_to(gen, SIZE_MAX);
}

static uint64_t pack_op(FreyaOpcode opcode, uint16_t first,
                        uint16_t second, uint16_t third) {
    return (uint64_t)opcode | ((uint64_t)first << 16) |
           ((uint64_t)second << 32) | ((uint64_t)third << 48);
}

/* Follow capture and reference cells from the slot in rsi to
   the pointee slot, exactly as the VM deref_slot does; a
   captured mutable reference nests both. */
static void emit_deref_rsi(Gen *gen) {
    size_t loop = gen->code.count;
    size_t deref;
    size_t have;
    size_t back;
    EMIT(gen, 0x83, 0x3e, FREYA_TYPE_CELL); /* cmp dword [rsi], cell */
    deref = emit_jcc(gen, 0x84);            /* je deref */
    EMIT(gen, 0x83, 0x3e, FREYA_TYPE_REFERENCE);
    have = emit_jcc(gen, 0x85);             /* jne have */
    patch_here(gen, deref);
    EMIT(gen, 0x48, 0x8b, 0x76, 0x08);      /* mov rsi, [rsi+8] */
    EMIT(gen, 0x48, 0x83, 0xc6, 0x28);      /* add rsi, 40 (items) */
    back = emit_jmp(gen);
    freya_emit_patch_rel32(&gen->code, back, loop);
    patch_here(gen, have);
}

/* The same walk with the slot in rcx, for path stores. */
static void emit_deref_rcx(Gen *gen) {
    size_t loop = gen->code.count;
    size_t deref;
    size_t have;
    size_t back;
    EMIT(gen, 0x83, 0x39, FREYA_TYPE_CELL); /* cmp dword [rcx], cell */
    deref = emit_jcc(gen, 0x84);            /* je deref */
    EMIT(gen, 0x83, 0x39, FREYA_TYPE_REFERENCE);
    have = emit_jcc(gen, 0x85);             /* jne have */
    patch_here(gen, deref);
    EMIT(gen, 0x48, 0x8b, 0x49, 0x08);      /* mov rcx, [rcx+8] */
    EMIT(gen, 0x48, 0x83, 0xc1, 0x28);      /* add rcx, 40 (items) */
    back = emit_jmp(gen);
    freya_emit_patch_rel32(&gen->code, back, loop);
    patch_here(gen, have);
}

/* Decode the inline payload kind from the marker in eax:
   the kind is the marker minus one masked to five bits,
   the bit above them naming a SHARED payload form. A
   slotted marker decodes past every kind and a fused
   marker to 30, so classification checks that run on a
   marker they have not proved inline still fall back. */
static void emit_marker_kind_eax(Gen *gen) {
    EMIT(gen, 0xff, 0xc8);       /* dec eax */
    EMIT(gen, 0x83, 0xe0, 0x1f); /* and eax, 31 (payload kind) */
}

/* Retain the inline enumeration payload whose marker sits
   at [r12+marker_disp] and whose word sits at
   [r12+bits_disp]: a scalar, range, or ptr payload retains
   as the no-op it is, and a heap payload increments its
   refcount unless the count is immortal. The caller has
   already proved the marker is nonzero. Clobbers rax and
   rcx. */
static void emit_retain_inline_payload(Gen *gen, int marker_disp,
                                       int bits_disp) {
    size_t done[4];
    size_t i;
    EMIT(gen, 0x41, 0x8b, 0x44, 0x24, (uint8_t)marker_disp);
    /* mov eax, [r12+marker_disp] */
    emit_marker_kind_eax(gen);
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_STRING);
    done[0] = emit_jcc(gen, 0x82); /* jb done (scalar) */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_RANGE);
    done[1] = emit_jcc(gen, 0x84); /* je done */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_PTR);
    done[2] = emit_jcc(gen, 0x84); /* je done */
    EMIT(gen, 0x49, 0x8b, 0x4c, 0x24, (uint8_t)bits_disp);
    /* mov rcx, [r12+bits_disp] (payload object) */
    EMIT(gen, 0x48, 0x83, 0x39, 0x00); /* cmp qword [rcx], 0 */
    done[3] = emit_jcc(gen, 0x88);     /* js done (immortal) */
    EMIT(gen, 0x48, 0xff, 0x01);       /* inc qword [rcx] */
    for (i = 0; i < 4; i++) {
        patch_here(gen, done[i]);
    }
}

/* Check that releasing the value whose kind (or, when
   kind_is_marker, an inline enumeration marker naming the
   payload kind) sits at [r12+kind_disp] and whose object
   word sits at [r12+bits_disp] finishes inline exactly as
   freya_value_release would: a scalar, range, or ptr
   releases as a no-op, a string decrements a count that
   stays positive, and an array-like value does the same
   while already a buffered purple collector root, so the
   skipped decrement hook only delays a collection trigger.
   Every other shape branches to the caller's fallback with
   the operands untouched; nothing is decremented here, so
   a caller that must mutate before releasing checks first
   and decrements through emit_release_easy_dec once the
   mutation has committed. Clobbers rax and rcx. */
static void emit_release_easy_check(Gen *gen, int kind_disp,
                                    int bits_disp,
                                    int kind_is_marker,
                                    size_t *fallback,
                                    size_t *fallback_count) {
    size_t done[4];
    size_t dec_path;
    size_t i;
    EMIT(gen, 0x41, 0x8b, 0x44, 0x24, (uint8_t)kind_disp);
    /* mov eax, [r12+kind_disp] */
    if (kind_is_marker) {
        emit_marker_kind_eax(gen);
    }
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_STRING);
    done[0] = emit_jcc(gen, 0x82); /* jb done (scalar) */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_RANGE);
    done[1] = emit_jcc(gen, 0x84); /* je done */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_PTR);
    done[2] = emit_jcc(gen, 0x84); /* je done */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_REFERENCE);
    fallback[(*fallback_count)++] = emit_jcc(gen, 0x87);
    /* ja fallback */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_PARAM);
    fallback[(*fallback_count)++] = emit_jcc(gen, 0x84);
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_STRUCT);
    fallback[(*fallback_count)++] = emit_jcc(gen, 0x84);
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_TUPLE);
    fallback[(*fallback_count)++] = emit_jcc(gen, 0x84);
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_ENUM);
    fallback[(*fallback_count)++] = emit_jcc(gen, 0x84);
    EMIT(gen, 0x49, 0x8b, 0x4c, 0x24, (uint8_t)bits_disp);
    /* mov rcx, [r12+bits_disp] (heap object) */
    EMIT(gen, 0x48, 0x83, 0x39, 0x00); /* cmp qword [rcx], 0 */
    done[3] = emit_jcc(gen, 0x88);     /* js done (immortal) */
    EMIT(gen, 0x48, 0x83, 0x39, 0x01); /* cmp qword [rcx], 1 */
    fallback[(*fallback_count)++] = emit_jcc(gen, 0x86);
    /* jbe fallback (release would free it) */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_STRING);
    dec_path = emit_jcc(gen, 0x84); /* je done (string) */
    EMIT(gen, 0x83, 0x79, 0x1c, 0x00);
    /* cmp dword [rcx+28], 0 (gc_buffered) */
    fallback[(*fallback_count)++] = emit_jcc(gen, 0x84);
    EMIT(gen, 0x83, 0x79, 0x18, FREYA_GC_PURPLE);
    /* cmp dword [rcx+24], purple (gc_color) */
    fallback[(*fallback_count)++] = emit_jcc(gen, 0x85);
    patch_here(gen, dec_path);
    for (i = 0; i < 4; i++) {
        patch_here(gen, done[i]);
    }
}

/* The decrement half of emit_release_easy_check: the caller
   has already proved the release finishes inline, so a
   scalar, range, ptr, or immortal count does nothing and
   every other shape decrements the object count, which
   stays positive. Clobbers rax and rcx. */
static void emit_release_easy_dec(Gen *gen, int kind_disp,
                                  int bits_disp,
                                  int kind_is_marker) {
    size_t done[4];
    size_t i;
    EMIT(gen, 0x41, 0x8b, 0x44, 0x24, (uint8_t)kind_disp);
    /* mov eax, [r12+kind_disp] */
    if (kind_is_marker) {
        emit_marker_kind_eax(gen);
    }
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_STRING);
    done[0] = emit_jcc(gen, 0x82); /* jb done (scalar) */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_RANGE);
    done[1] = emit_jcc(gen, 0x84); /* je done */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_PTR);
    done[2] = emit_jcc(gen, 0x84); /* je done */
    EMIT(gen, 0x49, 0x8b, 0x4c, 0x24, (uint8_t)bits_disp);
    /* mov rcx, [r12+bits_disp] (heap object) */
    EMIT(gen, 0x48, 0x83, 0x39, 0x00); /* cmp qword [rcx], 0 */
    done[3] = emit_jcc(gen, 0x88);     /* js done (immortal) */
    EMIT(gen, 0x48, 0xff, 0x09);       /* dec qword [rcx] */
    for (i = 0; i < 4; i++) {
        patch_here(gen, done[i]);
    }
}

/* Release the value at [r12+kind_disp] inline when the
   release finishes there, exactly as
   emit_release_easy_check describes; every other shape
   branches to the caller's fallback with the operands
   untouched, before anything is decremented. Clobbers rax
   and rcx. */
static void emit_release_easy(Gen *gen, int kind_disp, int bits_disp,
                              int kind_is_marker, size_t *fallback,
                              size_t *fallback_count) {
    emit_release_easy_check(gen, kind_disp, bits_disp,
                            kind_is_marker, fallback,
                            fallback_count);
    emit_release_easy_dec(gen, kind_disp, bits_disp,
                          kind_is_marker);
}

/* Copy the 32-byte value at rsi to the operand top and retain it.
   Struct, tuple, and slotted enum values copy through the
   helper; an inline enum copies plainly and retains its
   payload in place; strings and array-like values retain by
   incrementing the refcount inline. */
static void emit_load_retain(Gen *gen, int deref_cell) {
    size_t slow[4];
    size_t done;
    size_t enum_done;
    size_t range_done;
    size_t next;
    size_t i;
    if (deref_cell) {
        emit_deref_rsi(gen);
    }
    /* Copy [rsi] to [r12] first, then classify the copied kind:
       scalars (the common case) need one comparison, strings and
       array-like values retain by incrementing the refcount, and
       struct/tuple/enum copies go through the helper, which
       overwrites the speculative copy. */
    EMIT(gen, 0x48, 0x8b, 0x06);
    EMIT(gen, 0x49, 0x89, 0x04, 0x24);
    EMIT(gen, 0x48, 0x8b, 0x46, 0x08);
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0x08);
    EMIT(gen, 0x48, 0x8b, 0x46, 0x10);
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0x10);
    EMIT(gen, 0x48, 0x8b, 0x46, 0x18);
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0x18);
    EMIT(gen, 0x41, 0x8b, 0x04, 0x24);         /* mov eax, [r12] */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_STRING);  /* cmp eax, string */
    done = emit_jcc(gen, 0x82);                /* jb done (scalar) */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_STRUCT);
    slow[0] = emit_jcc(gen, 0x84);
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_ENUM);
    {
        size_t not_enum = emit_jcc(gen, 0x85); /* jne not_enum */
        EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0x04, 0x00);
        /* cmp dword [r12+4], 0 (inline payload marker) */
        slow[1] = emit_jcc(gen, 0x84); /* je slow (slotted) */
        EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0x04, 0xff);
        /* cmp dword [r12+4], -1 (fused payload marker) */
        slow[3] = emit_jcc(gen, 0x84); /* je slow (fused) */
        emit_retain_inline_payload(gen, 4, 24);
        enum_done = emit_jmp(gen);
        patch_here(gen, not_enum);
    }
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_TUPLE);
    slow[2] = emit_jcc(gen, 0x84);
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_RANGE);
    range_done = emit_jcc(gen, 0x84);
    /* ptr is a scalar above the heap kinds: its payload is a
       raw C address, and retaining must not touch *payload. */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_PTR);
    {
        size_t ptr_done = emit_jcc(gen, 0x84);
        size_t immortal_done;
        EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0x08);
        /* mov rax, [r12+8] */
        /* Immortal refcounts (string literals after the first
           thread_spawn) carry the top bit and are never
           incremented: the constant pool is shared by every
           thread VM, so its counts must not be touched. */
        EMIT(gen, 0x48, 0x83, 0x38, 0x00); /* cmp qword [rax], 0 */
        immortal_done = emit_jcc(gen, 0x88); /* js immortal */
        EMIT(gen, 0x48, 0xff, 0x00); /* inc qword [rax] */
        patch_here(gen, immortal_done);
        patch_here(gen, ptr_done);
    }
    patch_here(gen, range_done);
    patch_here(gen, done);
    patch_here(gen, enum_done);
    EMIT(gen, 0x49, 0x83, 0xc4, 0x20);         /* add r12, 32 */
    next = emit_jmp(gen);
    for (i = 0; i < 4; i++) {
        patch_here(gen, slow[i]);
    }
#if FREYA_JIT_WINDOWS
    EMIT(gen, 0x4c, 0x89, 0xe1); /* mov rcx, r12 */
    EMIT(gen, 0x48, 0x89, 0xf2); /* mov rdx, rsi */
#else
    EMIT(gen, 0x4c, 0x89, 0xe7); /* mov rdi, r12 */
#endif
    emit_call_rax(gen, (uintptr_t)&freya_jit_retain_into);
    EMIT(gen, 0x49, 0x83, 0xc4, 0x20);
    patch_here(gen, next);
}

/* A kind whose retain and release are no-ops: the scalars
   below string, plus range and ptr, whose payloads own
   nothing. */
static int kind_is_scalar(uint8_t kind) {
    return kind < FREYA_TYPE_STRING || kind == FREYA_TYPE_RANGE ||
           kind == FREYA_TYPE_PTR;
}

/* Copy the 32-byte value at rsi to the operand top and retain
   it, with the kind proven by slot kind inference: no cell
   dereference and no classification chain. Scalars copy
   plainly, strings and array-like values increment the
   refcount inline (never an immortal count), struct and
   tuple copies go straight to the retain helper, and an
   enum copy checks the inline marker first: an inline
   payload copies plainly and retains in place, a slotted
   payload takes the helper. */
static void emit_load_retain_kind(Gen *gen, uint8_t kind) {
    EMIT(gen, 0x48, 0x8b, 0x06);
    EMIT(gen, 0x49, 0x89, 0x04, 0x24);
    EMIT(gen, 0x48, 0x8b, 0x46, 0x08);
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0x08);
    EMIT(gen, 0x48, 0x8b, 0x46, 0x10);
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0x10);
    EMIT(gen, 0x48, 0x8b, 0x46, 0x18);
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0x18);
    if (kind == FREYA_TYPE_STRUCT || kind == FREYA_TYPE_TUPLE ||
        kind == FREYA_TYPE_ENUM) {
        size_t inline_done = 0;
        size_t call_path = 0;
        size_t fused_path = 0;
        if (kind == FREYA_TYPE_ENUM) {
            EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0x04, 0x00);
            /* cmp dword [r12+4], 0 (inline payload marker) */
            call_path = emit_jcc(gen, 0x84); /* je helper */
            EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0x04, 0xff);
            /* cmp dword [r12+4], -1 (fused payload marker) */
            fused_path = emit_jcc(gen, 0x84); /* je helper */
            emit_retain_inline_payload(gen, 4, 24);
            inline_done = emit_jmp(gen);
            patch_here(gen, call_path);
            patch_here(gen, fused_path);
        }
#if FREYA_JIT_WINDOWS
        EMIT(gen, 0x4c, 0x89, 0xe1); /* mov rcx, r12 */
        EMIT(gen, 0x48, 0x89, 0xf2); /* mov rdx, rsi */
#else
        EMIT(gen, 0x4c, 0x89, 0xe7); /* mov rdi, r12 */
#endif
        emit_call_rax(gen, (uintptr_t)&freya_jit_retain_into);
        if (kind == FREYA_TYPE_ENUM) {
            patch_here(gen, inline_done);
        }
    } else if (!kind_is_scalar(kind)) {
        size_t immortal_done;
        EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0x08);
        /* mov rax, [r12+8] */
        EMIT(gen, 0x48, 0x83, 0x38, 0x00); /* cmp qword [rax], 0 */
        immortal_done = emit_jcc(gen, 0x88); /* js immortal */
        EMIT(gen, 0x48, 0xff, 0x00); /* inc qword [rax] */
        patch_here(gen, immortal_done);
    }
    EMIT(gen, 0x49, 0x83, 0xc4, 0x20); /* add r12, 32 */
}

/* TAKE_LOCAL: move the 32-byte value at rsi to the operand
   top and zero the slot, with no retain. A slot holding a
   capture or reference cell is shared with closures or
   aliases, so that case retains a copy of the pointee and
   leaves the cell in place, exactly as LOAD_LOCAL does; a
   proven plain kind cannot be a cell, so it moves
   unconditionally. This is the method receiver moving
   into the call and the splice writeback moving self
   back to the caller slot, neither copying. */
static void emit_take_local(Gen *gen, uint8_t slot_kind) {
    size_t copy_path[2];
    size_t done;
    size_t i;
    if (!freya_jit_kind_is_proven(slot_kind)) {
        EMIT(gen, 0x83, 0x3e, FREYA_TYPE_CELL);
        /* cmp dword [rsi], cell */
        copy_path[0] = emit_jcc(gen, 0x84); /* je copy */
        EMIT(gen, 0x83, 0x3e, FREYA_TYPE_REFERENCE);
        copy_path[1] = emit_jcc(gen, 0x84); /* je copy */
    }
    EMIT(gen, 0x48, 0x8b, 0x06);
    EMIT(gen, 0x49, 0x89, 0x04, 0x24);
    EMIT(gen, 0x48, 0x8b, 0x46, 0x08);
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0x08);
    EMIT(gen, 0x48, 0x8b, 0x46, 0x10);
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0x10);
    EMIT(gen, 0x48, 0x8b, 0x46, 0x18);
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0x18);
    EMIT(gen, 0x31, 0xc0);       /* xor eax, eax */
    EMIT(gen, 0x48, 0x89, 0x06); /* mov [rsi], rax */
    EMIT(gen, 0x48, 0x89, 0x46, 0x08);
    EMIT(gen, 0x48, 0x89, 0x46, 0x10);
    EMIT(gen, 0x48, 0x89, 0x46, 0x18);
    EMIT(gen, 0x49, 0x83, 0xc4, 0x20); /* add r12, 32 */
    if (freya_jit_kind_is_proven(slot_kind)) {
        return;
    }
    done = emit_jmp(gen);
    for (i = 0; i < 2; i++) {
        patch_here(gen, copy_path[i]);
    }
    emit_load_retain(gen, 1);
    patch_here(gen, done);
}

/* Release the owned value in the slot in rcx and zero the
   slot, mirroring freya_value_release exactly. Scalars,
   range, ptr, and inline enums with a scalar payload zero
   inline; an inline heap payload rewrites the slot as the
   payload value and joins the heap decrement below, so the
   restore and helper paths release exactly that payload. A
   string
   or array-like value decrements its count inline when the
   count stays positive; an array-like decrement also skips
   the collector hook only when the object is already a
   buffered purple root and no collection is due, which is
   exactly when freya_gc_on_array_decrement would do
   nothing. Every other shape - struct, tuple, slotted
   enum, a count reaching zero, an unbuffered object, a due
   collection - restores the count and takes the release
   helper, so collection timing and finalizer order are the
   VM's. Clobbers rax, rdx, and rsi; rcx survives for the
   helper argument. */
static void emit_release_slot_rcx(Gen *gen) {
    size_t zero[9];
    size_t helper[10];
    size_t restore[6];
    size_t heap_path;
    size_t done;
    size_t i;
    EMIT(gen, 0x8b, 0x01); /* mov eax, [rcx] */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_STRING);
    zero[0] = emit_jcc(gen, 0x82); /* jb zero (scalar) */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_RANGE);
    zero[1] = emit_jcc(gen, 0x84); /* je zero */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_PTR);
    zero[2] = emit_jcc(gen, 0x84); /* je zero */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_REFERENCE);
    helper[0] = emit_jcc(gen, 0x87); /* ja helper */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_PARAM);
    helper[1] = emit_jcc(gen, 0x84); /* je helper */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_STRUCT);
    helper[2] = emit_jcc(gen, 0x84); /* je helper */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_TUPLE);
    helper[3] = emit_jcc(gen, 0x84); /* je helper */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_ENUM);
    {
        size_t heap = emit_jcc(gen, 0x85); /* jne heap */
        EMIT(gen, 0x8b, 0x41, 0x04); /* mov eax, [rcx+4] */
        EMIT(gen, 0x85, 0xc0);       /* test eax, eax */
        helper[4] = emit_jcc(gen, 0x84); /* je helper (slotted) */
        EMIT(gen, 0x89, 0xc6);       /* mov esi, eax (marker) */
        EMIT(gen, 0xff, 0xce);       /* dec esi */
        EMIT(gen, 0xc1, 0xee, 0x05); /* shr esi, 5 (SHARED form) */
        emit_marker_kind_eax(gen);
        EMIT(gen, 0x83, 0xf8, FREYA_TYPE_STRING);
        zero[3] = emit_jcc(gen, 0x82); /* jb zero (scalar) */
        EMIT(gen, 0x83, 0xf8, FREYA_TYPE_RANGE);
        zero[7] = emit_jcc(gen, 0x84); /* je zero */
        EMIT(gen, 0x83, 0xf8, FREYA_TYPE_PTR);
        zero[8] = emit_jcc(gen, 0x84); /* je zero */
        EMIT(gen, 0x83, 0xf8, FREYA_TYPE_REFERENCE);
        helper[5] = emit_jcc(gen, 0x87); /* ja helper */
        EMIT(gen, 0x83, 0xf8, FREYA_TYPE_PARAM);
        helper[6] = emit_jcc(gen, 0x84); /* je helper */
        EMIT(gen, 0x83, 0xf8, FREYA_TYPE_STRUCT);
        helper[7] = emit_jcc(gen, 0x84); /* je helper */
        EMIT(gen, 0x83, 0xf8, FREYA_TYPE_TUPLE);
        helper[8] = emit_jcc(gen, 0x84); /* je helper */
        EMIT(gen, 0x83, 0xf8, FREYA_TYPE_ENUM);
        helper[9] = emit_jcc(gen, 0x84); /* je helper */
        /* Rewrite the slot as the payload value: the heap
           decrement, its restore, and the release helper
           then all act on the payload alone, and the slot
           is zeroed or voided before any collection can
           observe it. */
        EMIT(gen, 0x48, 0x8b, 0x51, 0x18);
        /* mov rdx, [rcx+24] (payload object) */
        EMIT(gen, 0x48, 0x89, 0x51, 0x08);
        /* mov [rcx+8], rdx */
        EMIT(gen, 0x89, 0x01); /* mov [rcx], eax (payload kind) */
        EMIT(gen, 0x89, 0x71, 0x04);
        /* mov [rcx+4], esi (SHARED form) */
        EMIT(gen, 0x31, 0xc0);             /* xor eax, eax */
        EMIT(gen, 0x48, 0x89, 0x41, 0x10); /* mov [rcx+16], rax */
        EMIT(gen, 0x48, 0x89, 0x41, 0x18); /* mov [rcx+24], rax */
        heap_path = emit_jmp(gen);
        patch_here(gen, heap);
        /* The heap decrement below is the join point; the
           rewritten slot arrives through heap_path. */
        patch_here(gen, heap_path);
    }
    EMIT(gen, 0x48, 0x8b, 0x41, 0x08); /* mov rax, [rcx+8] */
    EMIT(gen, 0x48, 0x83, 0x38, 0x00); /* cmp qword [rax], 0 */
    zero[4] = emit_jcc(gen, 0x88);     /* js zero (immortal) */
    EMIT(gen, 0x48, 0xff, 0x08);       /* dec qword [rax] */
    restore[0] = emit_jcc(gen, 0x84);  /* je restore (zero) */
    EMIT(gen, 0x83, 0x39, FREYA_TYPE_STRING);
    zero[5] = emit_jcc(gen, 0x84); /* je zero (string) */
    EMIT(gen, 0x83, 0x78, 0x1c, 0x00);
    /* cmp dword [rax+28], 0 (gc_buffered) */
    restore[1] = emit_jcc(gen, 0x84); /* je restore */
    EMIT(gen, 0x83, 0x78, 0x18, FREYA_GC_PURPLE);
    /* cmp dword [rax+24], purple (gc_color) */
    restore[2] = emit_jcc(gen, 0x85); /* jne restore */
    EMIT(gen, 0x48, 0x8b, 0x53, 0x48);
    /* mov rdx, [rbx+72] (threshold pointer) */
    EMIT(gen, 0x48, 0x85, 0xd2); /* test rdx, rdx */
    restore[3] = emit_jcc(gen, 0x84); /* je restore */
    EMIT(gen, 0x48, 0x8b, 0x12);      /* mov rdx, [rdx] */
    EMIT(gen, 0x48, 0x85, 0xd2);      /* test rdx, rdx */
    {
        /* Threshold zero disables automatic collection, so
           the hook would do nothing: zero the slot. */
        size_t due = emit_jcc(gen, 0x85); /* jne due check */
        size_t skip = emit_jmp(gen);
        patch_here(gen, due);
        /* Land the disabled-threshold jump on the zero block
           by chaining it through the string zero jump's
           target below. */
        zero[6] = skip;
    }
    EMIT(gen, 0x48, 0x8b, 0x73, 0x40);
    /* mov rsi, [rbx+64] (roots pointer) */
    EMIT(gen, 0x48, 0x85, 0xf6); /* test rsi, rsi */
    restore[4] = emit_jcc(gen, 0x84); /* je restore */
    EMIT(gen, 0x48, 0x8b, 0x36);      /* mov rsi, [rsi] */
    EMIT(gen, 0x48, 0x39, 0xd6);      /* cmp rsi, rdx */
    restore[5] = emit_jcc(gen, 0x83); /* jae restore (due) */
    /* Zero the slot. */
    for (i = 0; i < 9; i++) {
        patch_here(gen, zero[i]);
    }
    EMIT(gen, 0x31, 0xc0);             /* xor eax, eax */
    EMIT(gen, 0x48, 0x89, 0x01);       /* mov [rcx], rax */
    EMIT(gen, 0x48, 0x89, 0x41, 0x08); /* mov [rcx+8], rax */
    EMIT(gen, 0x48, 0x89, 0x41, 0x10); /* mov [rcx+16], rax */
    EMIT(gen, 0x48, 0x89, 0x41, 0x18); /* mov [rcx+24], rax */
    done = emit_jmp(gen);
    for (i = 0; i < 6; i++) {
        patch_here(gen, restore[i]);
    }
    EMIT(gen, 0x48, 0xff, 0x00); /* inc qword [rax] */
    for (i = 0; i < 10; i++) {
        patch_here(gen, helper[i]);
    }
#if !FREYA_JIT_WINDOWS
    EMIT(gen, 0x48, 0x89, 0xcf); /* mov rdi, rcx */
#endif
    emit_call_rax(gen, (uintptr_t)&freya_jit_release_slot);
    patch_here(gen, done);
}

/* Guarded closure splice entry at a flagged CALL_VALUE: drain
   queued finalizers, check the closure operand really is the
   candidate function with the candidate capture count, check
   the shared depth limit, then bind the arguments (ownership
   transfers from the operand stack) and the captures
   (retained copies, exactly as a frame entry binds them)
   into the inline locals and release the closure operand.
   The spliced body follows with the operand top below where
   the closure sat. A guard miss takes the shared CALL_VALUE
   helper with the operand stack untouched - a rebound
   closure, a generator, an async function - and lands past
   the splice exit with the result where the body would have
   left it. The inline slots are void here (fresh frame, or
   released at the previous splice exit), so the plain copies
   cannot write through a stale reference cell. */
static void emit_closure_inline(Gen *gen, const FreyaChunk *chunk,
                                size_t offset, size_t locals,
                                long depth,
                                const FreyaJitInlined *inlined) {
    const FreyaJitInlineSite *site = &inlined->sites[offset];
    uint16_t argc = freya_jit_read_u16(chunk, offset + 1);
    size_t closure_slot = locals + (size_t)depth - argc - 1;
    size_t miss[3];
    size_t done;
    size_t i;
    int word;
    {
        size_t skip_drain;
        EMIT(gen, 0x48, 0x8b, 0x43, 0x38);
        /* mov rax, [rbx+56] (finalizers pointer) */
        EMIT(gen, 0x48, 0x83, 0x38, 0x00);
        /* cmp qword [rax], 0 */
        skip_drain = emit_jcc(gen, 0x84); /* je skip */
        emit_helper_call(gen, (uintptr_t)&freya_jit_op_drain, 0,
                         offset, locals, depth);
        patch_here(gen, skip_drain);
    }
    EMIT(gen, 0x49, 0x8d, 0x8e); /* lea rcx, [r14+closure*32] */
    freya_emit_u32(&gen->code, (uint32_t)(closure_slot * 32));
    EMIT(gen, 0x83, 0x39, FREYA_TYPE_FUNCTION);
    /* cmp dword [rcx], function */
    miss[0] = emit_jcc(gen, 0x85); /* jne miss */
    EMIT(gen, 0x48, 0x8b, 0x41, 0x08); /* mov rax, [rcx+8] */
    EMIT(gen, 0x48, 0x83, 0x78, 0x08,
         (uint8_t)(site->captures + 1));
    /* cmp qword [rax+8], captures + 1 (length) */
    miss[1] = emit_jcc(gen, 0x85); /* jne miss */
    EMIT(gen, 0xba);               /* mov edx, candidate */
    freya_emit_u32(&gen->code, (uint32_t)site->candidate);
    EMIT(gen, 0x48, 0x39, 0x50, 0x30);
    /* cmp [rax+48], rdx (items[0] function index) */
    miss[2] = emit_jcc(gen, 0x85); /* jne miss */
    EMIT(gen, 0x48, 0x8b, 0x43, 0x18);
    /* mov rax, [rbx+24] (depth pointer) */
    EMIT(gen, 0x48, 0x81, 0x38); /* cmp qword [rax], 256 */
    freya_emit_u32(&gen->code, 256);
    emit_cond_error(gen, 0x83, FREYA_JIT_ERROR_RECURSION_LIMIT,
                    offset, locals, depth);
    if (site->nested) {
        /* The body contains a splice of its own: count this
           frame in the shared depth while it runs, so the
           nested guard and guard-miss helper see the depth
           a real frame would have. The exit decrement
           restores it; a guard miss never increments. */
        EMIT(gen, 0x48, 0xff, 0x00); /* inc qword [rax] */
    }
    for (i = 0; i < argc; i++) {
        size_t from = closure_slot + 1 + i;
        size_t to = site->base + i;
        for (word = 0; word < 4; word++) {
            EMIT(gen, 0x49, 0x8b, 0x86); /* mov rax, [r14+disp] */
            freya_emit_u32(
                &gen->code,
                (uint32_t)(from * 32 + (size_t)word * 8));
            EMIT(gen, 0x49, 0x89, 0x86); /* mov [r14+disp], rax */
            freya_emit_u32(&gen->code,
                           (uint32_t)(to * 32 + (size_t)word * 8));
        }
    }
    for (i = 0; i < site->captures; i++) {
        EMIT(gen, 0x49, 0x8b, 0x86); /* mov rax, [r14+disp] */
        freya_emit_u32(&gen->code,
                       (uint32_t)(closure_slot * 32 + 8));
        EMIT(gen, 0x48, 0x8d, 0xb0); /* lea rsi, [rax+disp] */
        freya_emit_u32(&gen->code,
                       (uint32_t)(40 + (i + 1) * 32));
        EMIT(gen, 0x4d, 0x8d, 0xa6); /* lea r12, [r14+disp] */
        freya_emit_u32(
            &gen->code,
            (uint32_t)((site->base + argc + i) * 32));
        emit_load_retain(gen, 0);
    }
    EMIT(gen, 0x49, 0x8d, 0x8e); /* lea rcx, [r14+closure*32] */
    freya_emit_u32(&gen->code, (uint32_t)(closure_slot * 32));
    emit_release_slot_rcx(gen);
    EMIT(gen, 0x4d, 0x8d, 0xa6); /* lea r12, [r14+disp] */
    freya_emit_u32(&gen->code, (uint32_t)(closure_slot * 32));
    done = emit_jmp(gen);
    for (i = 0; i < 3; i++) {
        patch_here(gen, miss[i]);
    }
    if (site->miss_offset != 0) {
        /* Not the last candidate: try the next guard
           with the operand stack untouched. */
        EMIT(gen, 0xe9);
        freya_jit_emit_jump_to(gen, site->miss_offset);
    } else {
        emit_helper_call(gen, (uintptr_t)&freya_jit_op_call_value,
                         argc, offset, locals, depth);
        EMIT(gen, 0xe9);
        freya_jit_emit_jump_to(gen, site->end_offset);
    }
    patch_here(gen, done);
}

/* Proven-local cleanup registration at a flagged
   MAKE_CLOSURE (inline_check 14, proof in inline.c): the
   captures stand on the operand stack in capture order
   and move into the defer record inline, so no closure
   allocates and no helper registers the cleanup. The
   record fields are the segment push helper's: the
   watermark operand of the DEFER_PUSH after the creation,
   the segment end the site names, the operand base below
   the captures, and the frame count as owner. A queued
   finalizer or a full record array takes the shared
   registration helper, which drains and grows exactly as
   the closure creation and push helpers did; its failure
   leaves the captures on the operand stack unregistered.
   The flagged DEFER_PUSH after the creation emits
   nothing. */
static void emit_defer_register(Gen *gen, const FreyaChunk *chunk,
                                size_t offset, size_t locals,
                                long depth,
                                const FreyaJitInlined *inlined) {
    const FreyaJitInlineSite *site = &inlined->sites[offset];
    uint16_t watermark = freya_jit_read_u16(chunk, offset + 6);
    size_t segment_end = site->base + site->aux;
    size_t operand_base = locals + (size_t)depth - site->captures;
    size_t helper[2];
    size_t done;
    size_t i;
    int word;
    EMIT(gen, 0x48, 0x8b, 0x43, 0x38);
    /* mov rax, [rbx+56] (finalizers pointer) */
    EMIT(gen, 0x48, 0x83, 0x38, 0x00);
    /* cmp qword [rax], 0 */
    helper[0] = emit_jcc(gen, 0x85); /* jne helper */
    EMIT(gen, 0x48, 0x8b, 0x43, 0x60);
    /* mov rax, [rbx+96] (defer count pointer) */
    EMIT(gen, 0x48, 0x8b, 0x08); /* mov rcx, [rax] */
    EMIT(gen, 0x48, 0x8b, 0x43, 0x68);
    /* mov rax, [rbx+104] (defer capacity pointer) */
    EMIT(gen, 0x48, 0x3b, 0x08); /* cmp rcx, [rax] */
    helper[1] = emit_jcc(gen, 0x83); /* jae helper (full) */
    EMIT(gen, 0x48, 0x8b, 0x43, 0x58);
    /* mov rax, [rbx+88] (defers pointer) */
    EMIT(gen, 0x48, 0x8b, 0x00); /* mov rax, [rax] */
    EMIT(gen, 0x48, 0x69, 0xc9); /* imul rcx, rcx, record */
    freya_emit_u32(&gen->code, FREYA_JIT_DEFER_RECORD_SIZE);
    EMIT(gen, 0x48, 0x8d, 0x14, 0x08);
    /* lea rdx, [rax+rcx] (the new record) */
    EMIT(gen, 0x31, 0xc0); /* xor eax, eax */
    EMIT(gen, 0x48, 0x89, 0x02);       /* mov [rdx], rax */
    EMIT(gen, 0x48, 0x89, 0x42, 0x08); /* mov [rdx+8], rax */
    EMIT(gen, 0x48, 0x89, 0x42, 0x10); /* mov [rdx+16], rax */
    EMIT(gen, 0x48, 0x89, 0x42, 0x18); /* mov [rdx+24], rax */
    EMIT(gen, 0x48, 0xc7, 0x42,
         FREYA_JIT_DEFER_WATERMARK_OFFSET);
    freya_emit_u32(&gen->code, watermark);
    EMIT(gen, 0x48, 0xc7, 0x42,
         FREYA_JIT_DEFER_LOCALS_END_OFFSET);
    freya_emit_u32(&gen->code, (uint32_t)segment_end);
    EMIT(gen, 0x48, 0xc7, 0x42,
         FREYA_JIT_DEFER_OPERAND_BASE_OFFSET);
    freya_emit_u32(&gen->code, (uint32_t)operand_base);
    EMIT(gen, 0x48, 0x8b, 0x43, 0x70);
    /* mov rax, [rbx+112] (frame count pointer) */
    EMIT(gen, 0x48, 0x8b, 0x00); /* mov rax, [rax] */
    EMIT(gen, 0x48, 0x89, 0x42, FREYA_JIT_DEFER_OWNER_OFFSET);
    /* mov [rdx+56], rax */
    EMIT(gen, 0xc7, 0x42, FREYA_JIT_DEFER_CLEANUP_OFFSET);
    freya_emit_u32(&gen->code, (uint32_t)site->candidate);
    EMIT(gen, 0xc7, 0x42, FREYA_JIT_DEFER_CAPTURE_COUNT_OFFSET);
    freya_emit_u32(&gen->code, site->captures);
    for (i = 0; i < site->captures; i++) {
        for (word = 0; word < 4; word++) {
            EMIT(gen, 0x49, 0x8b, 0x84, 0x24);
            /* mov rax, [r12+disp] */
            freya_emit_u32(
                &gen->code,
                (uint32_t)(0 - (int32_t)((site->captures - i) *
                                         32) +
                           word * 8));
            EMIT(gen, 0x48, 0x89, 0x82);
            /* mov [rdx+disp], rax */
            freya_emit_u32(
                &gen->code,
                (uint32_t)(FREYA_JIT_DEFER_CAPTURES_OFFSET +
                           i * 32 + (size_t)word * 8));
        }
    }
    EMIT(gen, 0x48, 0x8b, 0x43, 0x60);
    /* mov rax, [rbx+96] (defer count pointer) */
    EMIT(gen, 0x48, 0xff, 0x00); /* inc qword [rax] */
    if (site->captures > 0) {
        EMIT(gen, 0x49, 0x81, 0xec); /* sub r12, captures */
        freya_emit_u32(&gen->code, site->captures * 32);
    }
    done = emit_jmp(gen);
    patch_here(gen, helper[0]);
    patch_here(gen, helper[1]);
    emit_helper_call(
        gen, (uintptr_t)&freya_jit_op_defer_register,
        (uint64_t)(uint32_t)site->candidate |
            ((uint64_t)site->captures << 16) |
            ((uint64_t)watermark << 32) |
            ((uint64_t)segment_end << 48),
        offset, locals, depth);
    patch_here(gen, done);
}

/* The popped top defer record's address in rcx (or rsi
   when to_rsi), recomputed from the context each time so
   no record pointer rides across a retain or release
   call: the count already names the record's index. */
static void emit_defer_record_ptr(Gen *gen, int to_rsi,
                                  size_t disp) {
    EMIT(gen, 0x48, 0x8b, 0x43, 0x58);
    /* mov rax, [rbx+88] (defers pointer) */
    EMIT(gen, 0x48, 0x8b, 0x00); /* mov rax, [rax] */
    if (to_rsi) {
        EMIT(gen, 0x48, 0x89, 0xc6); /* mov rsi, rax */
        EMIT(gen, 0x48, 0x8b, 0x43, 0x60);
        /* mov rax, [rbx+96] (defer count pointer) */
        EMIT(gen, 0x48, 0x8b, 0x00); /* mov rax, [rax] */
        EMIT(gen, 0x48, 0x69, 0xc0); /* imul rax, rax, record */
        freya_emit_u32(&gen->code, FREYA_JIT_DEFER_RECORD_SIZE);
        EMIT(gen, 0x48, 0x8d, 0xb4, 0x06);
        /* lea rsi, [rsi+rax+disp] */
        freya_emit_u32(&gen->code, (uint32_t)disp);
    } else {
        EMIT(gen, 0x48, 0x89, 0xc1); /* mov rcx, rax */
        EMIT(gen, 0x48, 0x8b, 0x43, 0x60);
        /* mov rax, [rbx+96] (defer count pointer) */
        EMIT(gen, 0x48, 0x8b, 0x00); /* mov rax, [rax] */
        EMIT(gen, 0x48, 0x69, 0xc0); /* imul rax, rax, record */
        freya_emit_u32(&gen->code, FREYA_JIT_DEFER_RECORD_SIZE);
        EMIT(gen, 0x48, 0x8d, 0x8c, 0x01);
        /* lea rcx, [rcx+rax+disp] */
        freya_emit_u32(&gen->code, (uint32_t)disp);
    }
}

/* Deferred cleanup discard at a generated DEFER_RUN
   (inline_check 13, proof in inline.c): drain queued
   finalizers first, exactly as the discard helper did,
   so a drain failure leaves the record registered for
   the error unwind. Then pop the top record: an inline
   record binds its captures as retained copies into the
   cleanup locals and releases the record captures,
   exactly the binding and closure release the guarded
   splice performs, checks the shared depth limit, counts
   the body in the depth when nested, and lands past the
   flagged call on the cleanup body; a closure record
   puts its closure on the operand stack and falls into
   the flagged guarded splice after the discard, whose
   guard miss calls it through the shared helper. */
static void emit_defer_discard(Gen *gen, size_t offset,
                               size_t locals, long depth,
                               const FreyaJitInlined *inlined) {
    const FreyaJitInlineSite *site = &inlined->sites[offset];
    size_t closure_form;
    size_t i;
    int word;
    {
        size_t skip_drain;
        EMIT(gen, 0x48, 0x8b, 0x43, 0x38);
        /* mov rax, [rbx+56] (finalizers pointer) */
        EMIT(gen, 0x48, 0x83, 0x38, 0x00);
        /* cmp qword [rax], 0 */
        skip_drain = emit_jcc(gen, 0x84); /* je skip */
        emit_helper_call(gen, (uintptr_t)&freya_jit_op_drain, 0,
                         offset, locals, depth);
        patch_here(gen, skip_drain);
    }
    EMIT(gen, 0x48, 0x8b, 0x43, 0x60);
    /* mov rax, [rbx+96] (defer count pointer) */
    EMIT(gen, 0x48, 0x8b, 0x08); /* mov rcx, [rax] */
    EMIT(gen, 0x48, 0xff, 0xc9); /* dec rcx */
    EMIT(gen, 0x48, 0x89, 0x08); /* mov [rax], rcx */
    emit_defer_record_ptr(gen, 0, 0);
    EMIT(gen, 0x83, 0x79, FREYA_JIT_DEFER_CLEANUP_OFFSET, 0x00);
    /* cmp dword [rcx+64], 0 */
    closure_form = emit_jcc(gen, 0x8c); /* jl closure form */
    for (i = 0; i < site->captures; i++) {
        emit_defer_record_ptr(
            gen, 1, FREYA_JIT_DEFER_CAPTURES_OFFSET + i * 32);
        EMIT(gen, 0x4d, 0x8d, 0xa6); /* lea r12, [r14+disp] */
        freya_emit_u32(&gen->code,
                       (uint32_t)((site->base + i) * 32));
        emit_load_retain(gen, 0);
    }
    for (i = 0; i < site->captures; i++) {
        emit_defer_record_ptr(
            gen, 0, FREYA_JIT_DEFER_CAPTURES_OFFSET + i * 32);
        emit_release_slot_rcx(gen);
    }
    EMIT(gen, 0x48, 0x8b, 0x43, 0x18);
    /* mov rax, [rbx+24] (depth pointer) */
    EMIT(gen, 0x48, 0x81, 0x38); /* cmp qword [rax], 256 */
    freya_emit_u32(&gen->code, 256);
    emit_cond_error(gen, 0x83, FREYA_JIT_ERROR_RECURSION_LIMIT,
                    offset, locals, depth);
    if (site->nested) {
        EMIT(gen, 0x48, 0xff, 0x00); /* inc qword [rax] */
    }
    EMIT(gen, 0x4d, 0x8d, 0xa6); /* lea r12, [r14+disp] */
    freya_emit_u32(&gen->code,
                   (uint32_t)((locals + (size_t)depth) * 32));
    EMIT(gen, 0xe9); /* jmp past the flagged call */
    freya_jit_emit_jump_to(gen, offset + 6);
    patch_here(gen, closure_form);
    EMIT(gen, 0x4d, 0x8d, 0xa6); /* lea r12, [r14+disp] */
    freya_emit_u32(&gen->code,
                   (uint32_t)((locals + (size_t)depth) * 32));
    for (word = 0; word < 4; word++) {
        EMIT(gen, 0x48, 0x8b, 0x41, (uint8_t)(word * 8));
        /* mov rax, [rcx+word] */
        EMIT(gen, 0x49, 0x89, 0x44, 0x24, (uint8_t)(word * 8));
        /* mov [r12+word], rax */
    }
    EMIT(gen, 0x49, 0x83, 0xc4, 0x20); /* add r12, 32 */
}

static size_t emit_sort_guard_active_jcc(Gen *gen);
static void emit_store_top_rcx(Gen *gen);

/* Map or and_then splice entry at a flagged
   CALL_CORE_METHOD (inline_check 10, proof in inline.c):
   fall through into the generated variant branch only
   with no finalizer queued, no sort comparator guard
   active, an enumeration receiver, and a function
   callback, the operands untouched for the scratch
   stores. Every other shape takes the shared core-method
   helper, which drains before and after exactly as the
   unrewritten instruction did, and lands past the
   generated sequence with the result where the sequence
   leaves it. */
static void emit_core_map_entry(Gen *gen, const FreyaChunk *chunk,
                                size_t offset, size_t locals,
                                long depth,
                                const FreyaJitInlined *inlined) {
    const FreyaJitInlineSite *site = &inlined->sites[offset];
    uint16_t method = freya_jit_read_u16(chunk, offset + 1);
    uint16_t argc = freya_jit_read_u16(chunk, offset + 3);
    uint16_t writeback = freya_jit_read_u16(chunk, offset + 5);
    uint16_t aux = freya_jit_read_u16(chunk, offset + 7);
    size_t miss[4];
    size_t done;
    size_t i;
    EMIT(gen, 0x48, 0x8b, 0x43, 0x38);
    /* mov rax, [rbx+56] (finalizers pointer) */
    EMIT(gen, 0x48, 0x83, 0x38, 0x00);
    /* cmp qword [rax], 0 */
    miss[0] = emit_jcc(gen, 0x85); /* jne helper */
    miss[1] = emit_sort_guard_active_jcc(gen);
    EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xc0, FREYA_TYPE_ENUM);
    /* cmp dword [r12-64], enumeration (receiver kind) */
    miss[2] = emit_jcc(gen, 0x85); /* jne helper */
    EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe0, FREYA_TYPE_FUNCTION);
    /* cmp dword [r12-32], function (callback kind) */
    miss[3] = emit_jcc(gen, 0x85); /* jne helper */
    done = emit_jmp(gen);
    for (i = 0; i < 4; i++) {
        patch_here(gen, miss[i]);
    }
    emit_helper_call(
        gen, (uintptr_t)&freya_jit_op_core_method,
        (uint64_t)method | ((uint64_t)argc << 16) |
            ((uint64_t)writeback << 32) | ((uint64_t)aux << 48),
        offset, locals, depth);
    EMIT(gen, 0xe9);
    freya_jit_emit_jump_to(gen, site->end_offset);
    patch_here(gen, done);
}

/* Snapshot-retain the heap fields of a borrowed concrete
   self (proof in inline.c) into the inline locals right
   after the self slot, in field order, exactly the
   retains the retained copy took. The self slot already
   holds the moved concrete value; each snapshot copies
   the field value and increments its object count unless
   immortal. A field slot promoted to a reference cell
   snapshots the cell the same way, as the copy shared
   it. Clobbers rax and rsi. */
static void emit_borrow_snapshots(Gen *gen,
                                  const FreyaJitInlineSite *site) {
    const FreyaIrStructDecl *decl = site->borrow_decl;
    size_t snapshot = 0;
    size_t field;
    int word;
    if (decl == NULL) {
        return;
    }
    for (field = 0; field < decl->fields.count; field++) {
        const FreyaIrStructField *entry =
            (const FreyaIrStructField *)freya_vec_get(
                &decl->fields, field);
        size_t slot;
        size_t skip;
        if (entry == NULL || entry->type == NULL ||
            !freya_jit_borrow_heap_kind(entry->type->kind)) {
            continue;
        }
        slot = site->base + 1 + snapshot;
        EMIT(gen, 0x49, 0x8b, 0xb6);
        /* mov rsi, [r14+base*32+16] (struct_fields) */
        freya_emit_u32(&gen->code,
                       (uint32_t)(site->base * 32 + 16));
        for (word = 0; word < 4; word++) {
            EMIT(gen, 0x48, 0x8b, 0x86);
            /* mov rax, [rsi+field*32+disp] */
            freya_emit_u32(
                &gen->code,
                (uint32_t)(field * 32 + (size_t)word * 8));
            EMIT(gen, 0x49, 0x89, 0x86);
            /* mov [r14+slot*32+disp], rax */
            freya_emit_u32(
                &gen->code,
                (uint32_t)(slot * 32 + (size_t)word * 8));
        }
        EMIT(gen, 0x49, 0x8b, 0x86);
        /* mov rax, [r14+slot*32+8] (object) */
        freya_emit_u32(&gen->code, (uint32_t)(slot * 32 + 8));
        EMIT(gen, 0x48, 0x83, 0x38, 0x00);
        /* cmp qword [rax], 0 */
        skip = emit_jcc(gen, 0x88); /* js immortal */
        EMIT(gen, 0x48, 0xff, 0x00); /* inc qword [rax] */
        patch_here(gen, skip);
        snapshot++;
    }
}

/* Release the heap field snapshots of a borrowed splice
   in reverse field order, exactly the old concrete
   release the writeback performed, voiding each slot. */
static void emit_borrow_snapshot_releases(
    Gen *gen, const FreyaJitInlineSite *site) {
    const FreyaIrStructDecl *decl = site->borrow_decl;
    size_t remaining = freya_jit_borrow_snapshot_count(decl);
    size_t field;
    if (decl == NULL) {
        return;
    }
    field = decl->fields.count;
    while (field > 0) {
        const FreyaIrStructField *entry;
        field--;
        entry = (const FreyaIrStructField *)freya_vec_get(
            &decl->fields, field);
        if (entry == NULL || entry->type == NULL ||
            !freya_jit_borrow_heap_kind(entry->type->kind)) {
            continue;
        }
        remaining--;
        EMIT(gen, 0x49, 0x8d, 0x8e);
        /* lea rcx, [r14+slot*32] */
        freya_emit_u32(
            &gen->code,
            (uint32_t)((site->base + 1 + remaining) * 32));
        emit_release_slot_rcx(gen);
    }
}

/* Guarded dynamic splice entry at a flagged CALL_DYNAMIC:
   drain queued finalizers, check the dynamic operand
   really is a trait object whose vtable slot holds the
   candidate method and whose concrete value is not an
   iterator dynamic (whose vtable entry is an enumeration
   index, not a method), check the shared depth limit,
   then bind the retained concrete self and the arguments
   into the inline locals. An immutable self releases the
   dynamic operand; a mutable self moves it into the aux
   inline local for the exit writeback. A borrowed self
   (inline_check 8, proof in inline.c) additionally checks
   the concrete value is the candidate structure with no
   fused payload tail and no sort comparator guard active,
   then moves the concrete value itself into the inline
   self slot, snapshot-retains its heap fields into the
   locals after self, and tags the kept dynamic value
   with the borrow marker naming that slot, so the exit
   and the error cleanup move it back instead of writing
   back a retained copy. The spliced body
   follows with the operand top below where the dynamic
   value sat. A guard miss takes the shared CALL_DYNAMIC
   helper with the operand stack untouched and lands past
   the splice exit with the result where the body would
   have left it. */
static void emit_dynamic_inline(Gen *gen, const FreyaChunk *chunk,
                                size_t offset, size_t locals,
                                long depth,
                                const FreyaJitInlined *inlined) {
    const FreyaJitInlineSite *site = &inlined->sites[offset];
    uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
    uint16_t argc = freya_jit_read_u16(chunk, offset + 3);
    int borrow = inlined->inline_check[offset] == 8;
    int mutable_self =
        inlined->inline_check[offset] == 4 || borrow;
    size_t dynamic_slot = locals + (size_t)depth - argc - 1;
    size_t miss[11];
    size_t miss_count = 7;
    size_t done;
    size_t i;
    int word;
    {
        size_t skip_drain;
        EMIT(gen, 0x48, 0x8b, 0x43, 0x38);
        /* mov rax, [rbx+56] (finalizers pointer) */
        EMIT(gen, 0x48, 0x83, 0x38, 0x00);
        /* cmp qword [rax], 0 */
        skip_drain = emit_jcc(gen, 0x84); /* je skip */
        emit_helper_call(gen, (uintptr_t)&freya_jit_op_drain, 0,
                         offset, locals, depth);
        patch_here(gen, skip_drain);
    }
    EMIT(gen, 0x49, 0x8d, 0x8e); /* lea rcx, [r14+dynamic*32] */
    freya_emit_u32(&gen->code, (uint32_t)(dynamic_slot * 32));
    EMIT(gen, 0x83, 0x39, FREYA_TYPE_DYNAMIC);
    /* cmp dword [rcx], dynamic */
    miss[0] = emit_jcc(gen, 0x85); /* jne miss */
    EMIT(gen, 0x48, 0x8b, 0x41, 0x08); /* mov rax, [rcx+8] */
    EMIT(gen, 0x48, 0x81, 0x78, 0x08);
    freya_emit_u32(&gen->code, (uint32_t)slot + 4);
    /* cmp qword [rax+8], slot + 4 (length) */
    miss[1] = emit_jcc(gen, 0x82); /* jb miss */
    EMIT(gen, 0x83, 0x78, 0x28, FREYA_TYPE_ITERATOR);
    /* cmp dword [rax+40], iterator (items[0] kind) */
    miss[2] = emit_jcc(gen, 0x84); /* je miss */
    /* A concrete value behind a capture or reference cell
       writes back through the cell on the shared path; the
       splice exit stores into items[0] itself, so it takes
       the shared path instead. */
    EMIT(gen, 0x83, 0x78, 0x28, FREYA_TYPE_CELL);
    miss[5] = emit_jcc(gen, 0x84); /* je miss */
    EMIT(gen, 0x83, 0x78, 0x28, FREYA_TYPE_REFERENCE);
    miss[6] = emit_jcc(gen, 0x84); /* je miss */
    EMIT(gen, 0x83, 0xb8); /* cmp dword [rax+disp], integer */
    freya_emit_u32(&gen->code,
                   (uint32_t)(40 + ((size_t)slot + 3) * 32));
    EMIT(gen, FREYA_TYPE_INTEGER);
    miss[3] = emit_jcc(gen, 0x85); /* jne miss */
    EMIT(gen, 0xba); /* mov edx, candidate */
    freya_emit_u32(&gen->code, (uint32_t)site->candidate);
    EMIT(gen, 0x48, 0x39, 0x90); /* cmp [rax+disp], rdx */
    freya_emit_u32(&gen->code,
                   (uint32_t)(48 + ((size_t)slot + 3) * 32));
    miss[4] = emit_jcc(gen, 0x85); /* jne miss */
    if (borrow) {
        /* The concrete value must be the candidate
           structure itself, with no fused payload tail,
           and no sort comparator guard may be active: the
           borrowed body mutates the concrete fields in
           place, where the shared writeback would abandon
           the mutation with the sort diagnostic. */
        EMIT(gen, 0x83, 0x78, 0x28, FREYA_TYPE_STRUCT);
        /* cmp dword [rax+40], struct (items[0] kind) */
        miss[7] = emit_jcc(gen, 0x85); /* jne miss */
        EMIT(gen, 0x83, 0x78, 0x2c, 0x00);
        /* cmp dword [rax+44], 0 (items[0] value_aux) */
        miss[8] = emit_jcc(gen, 0x85); /* jne miss */
        EMIT(gen, 0x48, 0xba); /* mov rdx, borrow_decl */
        freya_emit_u64(&gen->code,
                       (uint64_t)(uintptr_t)site->borrow_decl);
        EMIT(gen, 0x48, 0x39, 0x50, 0x30);
        /* cmp [rax+48], rdx (items[0] struct_decl) */
        miss[9] = emit_jcc(gen, 0x85); /* jne miss */
        miss[10] = emit_sort_guard_active_jcc(gen);
        miss_count = 11;
    }
    EMIT(gen, 0x48, 0x8b, 0x43, 0x18);
    /* mov rax, [rbx+24] (depth pointer) */
    EMIT(gen, 0x48, 0x81, 0x38); /* cmp qword [rax], 256 */
    freya_emit_u32(&gen->code, 256);
    emit_cond_error(gen, 0x83, FREYA_JIT_ERROR_RECURSION_LIMIT,
                    offset, locals, depth);
    if (site->nested) {
        /* The body contains a splice of its own: count this
           frame in the shared depth while it runs, so the
           nested guard and guard-miss helper see the depth
           a real frame would have. The exit decrement
           restores it; a guard miss never increments. */
        EMIT(gen, 0x48, 0xff, 0x00); /* inc qword [rax] */
    }
    /* Bind self: retain the concrete value into the first
       inline local, exactly as a frame entry binds it. A
       borrowed self moves instead: the concrete value
       transfers into the inline local and its slot in the
       dynamic value voids until the exit moves it back. */
    EMIT(gen, 0x49, 0x8d, 0x8e); /* lea rcx, [r14+dynamic*32] */
    freya_emit_u32(&gen->code, (uint32_t)(dynamic_slot * 32));
    EMIT(gen, 0x48, 0x8b, 0x71, 0x08); /* mov rsi, [rcx+8] */
    EMIT(gen, 0x48, 0x83, 0xc6, 0x28); /* add rsi, 40 (items) */
    if (borrow) {
        for (word = 0; word < 4; word++) {
            EMIT(gen, 0x48, 0x8b, 0x46,
                 (uint8_t)(word * 8)); /* mov rax, [rsi+disp] */
            EMIT(gen, 0x49, 0x89, 0x86);
            /* mov [r14+base*32+disp], rax */
            freya_emit_u32(
                &gen->code,
                (uint32_t)(site->base * 32 + (size_t)word * 8));
        }
        EMIT(gen, 0x31, 0xc0); /* xor eax, eax */
        for (word = 0; word < 4; word++) {
            EMIT(gen, 0x48, 0x89, 0x46,
                 (uint8_t)(word * 8)); /* mov [rsi+disp], rax */
        }
        emit_borrow_snapshots(gen, site);
    } else {
        EMIT(gen, 0x4d, 0x8d, 0xa6);
        /* lea r12, [r14+base*32] */
        freya_emit_u32(&gen->code, (uint32_t)(site->base * 32));
        emit_load_retain(gen, 0);
    }
    for (i = 0; i < argc; i++) {
        size_t from = dynamic_slot + 1 + i;
        size_t to = site->base + 1 +
                    (borrow ? freya_jit_borrow_snapshot_count(
                                  site->borrow_decl)
                            : 0) +
                    i;
        for (word = 0; word < 4; word++) {
            EMIT(gen, 0x49, 0x8b, 0x86); /* mov rax, [r14+disp] */
            freya_emit_u32(
                &gen->code,
                (uint32_t)(from * 32 + (size_t)word * 8));
            EMIT(gen, 0x49, 0x89, 0x86); /* mov [r14+disp], rax */
            freya_emit_u32(&gen->code,
                           (uint32_t)(to * 32 + (size_t)word * 8));
        }
    }
    if (mutable_self) {
        size_t to = site->base + site->aux;
        for (word = 0; word < 4; word++) {
            EMIT(gen, 0x49, 0x8b, 0x86); /* mov rax, [r14+disp] */
            freya_emit_u32(&gen->code,
                           (uint32_t)(dynamic_slot * 32 +
                                      (size_t)word * 8));
            EMIT(gen, 0x49, 0x89, 0x86); /* mov [r14+disp], rax */
            freya_emit_u32(&gen->code,
                           (uint32_t)(to * 32 + (size_t)word * 8));
        }
        EMIT(gen, 0x31, 0xc0); /* xor eax, eax */
        for (word = 0; word < 4; word++) {
            EMIT(gen, 0x49, 0x89, 0x86); /* mov [r14+disp], rax */
            freya_emit_u32(&gen->code,
                           (uint32_t)(dynamic_slot * 32 +
                                      (size_t)word * 8));
        }
        if (borrow) {
            /* Tag the kept dynamic value with the borrow
               marker naming the self slot, so an error
               cleanup moves self back before releasing. */
            EMIT(gen, 0x41, 0xc7, 0x86);
            /* mov dword [r14+aux*32+4], tag | base */
            freya_emit_u32(&gen->code,
                           (uint32_t)(to * 32 + 4));
            freya_emit_u32(&gen->code,
                           FREYA_JIT_DYNAMIC_BORROW_TAG |
                               site->base);
        }
    } else {
        EMIT(gen, 0x49, 0x8d, 0x8e);
        /* lea rcx, [r14+dynamic*32] */
        freya_emit_u32(&gen->code, (uint32_t)(dynamic_slot * 32));
        emit_release_slot_rcx(gen);
    }
    EMIT(gen, 0x4d, 0x8d, 0xa6); /* lea r12, [r14+disp] */
    freya_emit_u32(&gen->code, (uint32_t)(dynamic_slot * 32));
    done = emit_jmp(gen);
    for (i = 0; i < miss_count; i++) {
        patch_here(gen, miss[i]);
    }
    if (site->miss_offset != 0) {
        EMIT(gen, 0xe9);
        freya_jit_emit_jump_to(gen, site->miss_offset);
    } else {
        emit_helper_call(gen, (uintptr_t)&freya_jit_op_unary,
                         pack_op(FREYA_OPCODE_CALL_DYNAMIC, slot,
                                 argc, chunk->code[offset + 5]),
                         offset, locals, depth);
        EMIT(gen, 0xe9);
        freya_jit_emit_jump_to(gen, site->end_offset);
    }
    patch_here(gen, done);
}

/* Dynamic splice exit at a flagged CALL_DYNAMIC: write
   self back into the dynamic value the entry kept in the
   aux inline local, then release that value, leaving the
   result on the operand stack. The move is TAKE_LOCAL
   plus the ordinary store into items[0], exactly the
   shared writeback: a plain self slot transfers with no
   retain copy, a self slot shared through a capture or
   reference cell retains a copy of the pointee and keeps
   the cell for the local releases, and the old concrete
   value releases after the store. While a sort comparator
   guard is active the shared writeback helper is the
   authority, because it abandons the writeback with the
   sort diagnostic. The take uses one scratch slot above
   the result, which the inline stack budget reserves. */
static void emit_dynamic_exit(Gen *gen, size_t offset,
                              size_t locals, long depth,
                              const FreyaJitInlined *inlined) {
    const FreyaJitInlineSite *site = &inlined->sites[offset];
    size_t helper;
    if (inlined->inline_check[offset] == 9) {
        /* Borrowed exit: move self back into the void
           concrete slot, release the heap field snapshots
           in reverse field order where the writeback
           released the old concrete value, restore the
           shared marker, and release the kept dynamic
           value. The entry proved no sort guard active
           and the leaf body cannot activate one, so no
           writeback abandonment check is owed here. */
        int word;
        EMIT(gen, 0x49, 0x8d, 0x8e);
        /* lea rcx, [r14+aux*32] */
        freya_emit_u32(
            &gen->code,
            (uint32_t)((site->base + site->aux) * 32));
        EMIT(gen, 0x48, 0x8b, 0x51, 0x08);
        /* mov rdx, [rcx+8] */
        EMIT(gen, 0x48, 0x83, 0xc2, 0x28);
        /* add rdx, 40 (items) */
        for (word = 0; word < 4; word++) {
            EMIT(gen, 0x49, 0x8b, 0x86);
            /* mov rax, [r14+base*32+disp] */
            freya_emit_u32(
                &gen->code,
                (uint32_t)(site->base * 32 + (size_t)word * 8));
            EMIT(gen, 0x48, 0x89, 0x42,
                 (uint8_t)(word * 8)); /* mov [rdx+disp], rax */
        }
        EMIT(gen, 0x31, 0xc0); /* xor eax, eax */
        for (word = 0; word < 4; word++) {
            EMIT(gen, 0x49, 0x89, 0x86);
            /* mov [r14+base*32+disp], rax */
            freya_emit_u32(
                &gen->code,
                (uint32_t)(site->base * 32 + (size_t)word * 8));
        }
        emit_borrow_snapshot_releases(gen, site);
        EMIT(gen, 0x49, 0x8d, 0x8e);
        /* lea rcx, [r14+aux*32] */
        freya_emit_u32(
            &gen->code,
            (uint32_t)((site->base + site->aux) * 32));
        EMIT(gen, 0xc7, 0x41, 0x04);
        /* mov dword [rcx+4], shared marker */
        freya_emit_u32(&gen->code, FREYA_VALUE_SHARED);
        emit_release_slot_rcx(gen);
        return;
    }
    helper = emit_sort_guard_active_jcc(gen);
    size_t next;
    EMIT(gen, 0x49, 0x8d, 0xb6); /* lea rsi, [r14+base*32] */
    freya_emit_u32(&gen->code, (uint32_t)(site->base * 32));
    emit_take_local(gen, FREYA_JIT_KIND_UNKNOWN);
    EMIT(gen, 0x49, 0x8d, 0x8e); /* lea rcx, [r14+aux*32] */
    freya_emit_u32(&gen->code,
                   (uint32_t)((site->base + site->aux) * 32));
    EMIT(gen, 0x48, 0x8b, 0x49, 0x08); /* mov rcx, [rcx+8] */
    EMIT(gen, 0x48, 0x83, 0xc1, 0x28); /* add rcx, 40 (items) */
    emit_store_top_rcx(gen);
    EMIT(gen, 0x49, 0x8d, 0x8e); /* lea rcx, [r14+aux*32] */
    freya_emit_u32(&gen->code,
                   (uint32_t)((site->base + site->aux) * 32));
    emit_release_slot_rcx(gen);
    next = emit_jmp(gen);
    patch_here(gen, helper);
    emit_helper_call(gen, (uintptr_t)&freya_jit_op_dynamic_writeback,
                     (uint64_t)site->base |
                         ((uint64_t)(site->base + site->aux) << 16),
                     offset, locals, depth);
    patch_here(gen, next);
}

/* Store the value at [r12+value_disp] into the slot in rcx
   and pop pop_bytes of operands. A scalar, range, or
   inline enum with a scalar payload as the old value is
   overwritten inline; a heap old value, including an
   inline heap payload, goes through the
   store helper, which stores before it releases so a
   synchronous collection cannot subtract the heap edge
   twice. Shared by STORE_LOCAL, the one-step field store
   (value on top), and the one-step array store (value below
   the index operand). Ownership of the stored value
   transfers; no retain is taken. */
static void emit_store_value_rcx(Gen *gen, int value_disp,
                                 int pop_bytes) {
    size_t slow;
    size_t slow2;
    size_t slow3;
    size_t inline_old;
    size_t inline_old2;
    size_t inline_old3;
    size_t next;
    EMIT(gen, 0x83, 0x39, FREYA_TYPE_STRING);
    inline_old = emit_jcc(gen, 0x82); /* jb inline (scalar old) */
    EMIT(gen, 0x83, 0x39, FREYA_TYPE_RANGE);
    inline_old2 = emit_jcc(gen, 0x84); /* je inline */
    EMIT(gen, 0x83, 0x39, FREYA_TYPE_ENUM);
    slow = emit_jcc(gen, 0x85); /* jne slow (heap old value) */
    EMIT(gen, 0x8b, 0x41, 0x04); /* mov eax, [rcx+4] (marker) */
    EMIT(gen, 0x85, 0xc0);       /* test eax, eax */
    slow2 = emit_jcc(gen, 0x84); /* je slow (slotted payload) */
    emit_marker_kind_eax(gen);
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_STRING);
    inline_old3 = emit_jcc(gen, 0x82); /* jb inline (scalar) */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_PTR);
    slow3 = emit_jcc(gen, 0x85); /* jne slow (heap payload) */
    patch_here(gen, inline_old);
    patch_here(gen, inline_old2);
    patch_here(gen, inline_old3);
    /* Copy the value to [rcx]; ownership transfers. */
    EMIT(gen, 0x49, 0x8b, 0x44, 0x24, (uint8_t)value_disp);
    EMIT(gen, 0x48, 0x89, 0x01);
    EMIT(gen, 0x49, 0x8b, 0x44, 0x24,
         (uint8_t)(value_disp + 8));
    EMIT(gen, 0x48, 0x89, 0x41, 0x08);
    EMIT(gen, 0x49, 0x8b, 0x44, 0x24,
         (uint8_t)(value_disp + 16));
    EMIT(gen, 0x48, 0x89, 0x41, 0x10);
    EMIT(gen, 0x49, 0x8b, 0x44, 0x24,
         (uint8_t)(value_disp + 24));
    EMIT(gen, 0x48, 0x89, 0x41, 0x18);
    EMIT(gen, 0x49, 0x83, 0xec, (uint8_t)pop_bytes);
    next = emit_jmp(gen);
    patch_here(gen, slow);
    patch_here(gen, slow2);
    patch_here(gen, slow3);
#if FREYA_JIT_WINDOWS
    /* target is already in rcx, the first argument */
    EMIT(gen, 0x49, 0x8d, 0x54, 0x24,
         (uint8_t)value_disp); /* lea rdx, [r12+disp] */
#else
    EMIT(gen, 0x48, 0x89, 0xcf); /* mov rdi, rcx */
    EMIT(gen, 0x49, 0x8d, 0x74, 0x24,
         (uint8_t)value_disp); /* lea rsi, [r12+disp] */
#endif
    emit_call_rax(gen, (uintptr_t)&freya_jit_store_slot);
    EMIT(gen, 0x49, 0x83, 0xec, (uint8_t)pop_bytes);
    patch_here(gen, next);
}

static void emit_store_top_rcx(Gen *gen) {
    emit_store_value_rcx(gen, -32, 32);
}

/* LOAD_PATH inline: a short mixed walk of field, index, and
   enum payload steps, borrowing every intermediate slot from
   the root local and retaining only the final value, by
   emit_load_retain, which also dereferences a reference or
   capture cell in the final slot. Structure and tuple field
   arrays both sit at offset 16 of the value, the enum payload
   slot or inline payload bits at offset 24 with the inline
   marker at offset 4, and array items at offset 40 of the
   array object. A payload step that ends the walk decodes an
   inline payload straight into the result slot; an inline
   payload in an intermediate step takes the helper, as a
   scalar has no place to walk into. Each step checks the
   kind it steps into and an index
   step checks the index kind and bounds; any failed check
   leaves the index operands on the stack for the shared
   handler, which records the exact diagnostic at the exact
   span. Longer walks take the helper.
   A following ENUM_TAG, ENUM_PAYLOAD, or FIELD_LOAD that is
   not a jump target fuses into the walk, and ENUM_TAG_PATH
   is that tag fusion as its own instruction (tag_path):
   the tag reads the variant from the borrowed slot with
   no enum copy at all,
   and the payload and field forms append their step to the
   walk. A final inline payload decodes into the result
   slot and retains a heap payload there, because the root
   local keeps its enumeration. The fused success path
   jumps over the consumed
   instruction; the helper fallback falls through to it with
   the loaded value on the stack, exactly as the unfused
   sequence would. The tag_path form instead calls the
   shared tag handler on a failed check and falls through
   to the next instruction with the tag on the stack.
   Returns 1 when emitted. */
static int emit_load_path(Gen *gen, const FreyaChunk *chunk,
                          size_t offset, size_t locals, long depth,
                          int fusion, uint16_t fusion_field,
                          size_t after_fusion, int tag_path) {
    uint16_t root = freya_jit_read_u16(chunk, offset + 1);
    uint16_t steps = freya_jit_read_u16(chunk, offset + 3);
    uint16_t i;
    uint16_t indexes = 0;
    uint16_t index_pos = 0;
    /* Eight index steps branch to the helper four times
       each (kind, SHARED form, index kind, bounds), plus
       one fused tag, payload, or field check. A SHARED
       array declines: its shell length is not the element
       length, so the helper resolves the backing. */
    size_t helper[40];
    size_t helper_count = 0;
    size_t inline_done = 0;
    size_t next;
    if (steps > 8) {
        return 0;
    }
    for (i = 0; i < steps; i++) {
        if (chunk->code[offset + 5 + i * 3] == 3) {
            return 0; /* map entry step: shared handler */
        }
        if (chunk->code[offset + 5 + i * 3] == 1) {
            indexes++;
        }
    }
    EMIT(gen, 0x49, 0x8d, 0xb6); /* lea rsi, [r14+root*32] */
    freya_emit_u32(&gen->code, (uint32_t)(root * 32));
    for (i = 0; i <= steps; i++) {
        uint8_t kind;
        uint16_t field = 0;
        if (i < steps) {
            kind = chunk->code[offset + 5 + i * 3];
            field = freya_jit_read_u16(chunk, offset + 6 + i * 3);
        } else if (fusion == FREYA_OPCODE_ENUM_PAYLOAD) {
            kind = 2;
        } else if (fusion == FREYA_OPCODE_FIELD_LOAD) {
            kind = 0;
            field = fusion_field;
        } else {
            break;
        }
        emit_deref_rsi(gen);
        if (kind == 0) {
            size_t have;
            EMIT(gen, 0x83, 0x3e, FREYA_TYPE_STRUCT);
            /* cmp dword [rsi], struct */
            have = emit_jcc(gen, 0x84); /* je have */
            EMIT(gen, 0x83, 0x3e, FREYA_TYPE_TUPLE);
            helper[helper_count++] = emit_jcc(gen, 0x85);
            /* jne helper */
            patch_here(gen, have);
            EMIT(gen, 0x48, 0x8b, 0x76, 0x10);
            /* mov rsi, [rsi+16] (field array) */
            EMIT(gen, 0x48, 0x8d, 0xb6);
            /* lea rsi, [rsi+field*32] */
            freya_emit_u32(&gen->code, (uint32_t)(field * 32));
        } else if (kind == 2) {
            int final_payload =
                (fusion == FREYA_OPCODE_ENUM_PAYLOAD &&
                 i == steps) ||
                (fusion < 0 && i + 1 == steps);
            EMIT(gen, 0x83, 0x3e, FREYA_TYPE_ENUM);
            /* cmp dword [rsi], enum */
            helper[helper_count++] = emit_jcc(gen, 0x85);
            /* jne helper */
            EMIT(gen, 0x83, 0x7e, 0x04, 0x00);
            /* cmp dword [rsi+4], 0 (inline payload marker) */
            if (!final_payload) {
                /* A slotted or fused payload is a real slot
                   the walk steps into; only an inline
                   intermediate payload takes the helper. */
                size_t slot_step = emit_jcc(gen, 0x84);
                /* je slot_step (slotted payload) */
                EMIT(gen, 0x83, 0x7e, 0x04, 0xff);
                /* cmp dword [rsi+4], -1 (fused payload) */
                helper[helper_count++] = emit_jcc(gen, 0x85);
                /* jne helper (inline intermediate payload) */
                patch_here(gen, slot_step);
                EMIT(gen, 0x48, 0x8b, 0x76, 0x18);
                /* mov rsi, [rsi+24] (payload slot) */
            } else {
                size_t slot_path = emit_jcc(gen, 0x84);
                size_t fused_path;
                /* je slot_path */
                EMIT(gen, 0x83, 0x7e, 0x04, 0xff);
                /* cmp dword [rsi+4], -1 (fused payload) */
                fused_path = emit_jcc(gen, 0x84);
                /* je slot_path (fused slot is real) */
                /* Decode the inline payload into the result
                   slot, over the index operands the walk has
                   consumed: kind from the marker, bits from
                   offset 24, the rest zero. The root local
                   keeps its enum, so a heap payload retains
                   here and a scalar payload retains as the
                   no-op it is. */
                EMIT(gen, 0x8b, 0x46, 0x04);
                /* mov eax, [rsi+4] (marker) */
                EMIT(gen, 0x41, 0x89, 0xc0);
                /* mov r8d, eax (marker) */
                EMIT(gen, 0x41, 0xff, 0xc8); /* dec r8d */
                EMIT(gen, 0x41, 0xc1, 0xe8, 0x05);
                /* shr r8d, 5 (SHARED form) */
                emit_marker_kind_eax(gen);
                EMIT(gen, 0x48, 0x8b, 0x56, 0x18);
                /* mov rdx, [rsi+24] (payload bits) */
                EMIT(gen, 0x49, 0x8d, 0x8c, 0x24);
                /* lea rcx, [r12-indexes*32] (result slot) */
                freya_emit_u32(
                    &gen->code,
                    (uint32_t)(-(int32_t)indexes * 32));
                EMIT(gen, 0x89, 0x01); /* mov [rcx], eax */
                EMIT(gen, 0x44, 0x89, 0x41, 0x04);
                /* mov [rcx+4], r8d (SHARED form) */
                EMIT(gen, 0x48, 0x89, 0x51, 0x08);
                /* mov [rcx+8], rdx */
                {
                    size_t retain_done[4];
                    size_t r;
                    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_STRING);
                    retain_done[0] = emit_jcc(gen, 0x82);
                    /* jb done (scalar payload) */
                    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_RANGE);
                    retain_done[1] = emit_jcc(gen, 0x84);
                    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_PTR);
                    retain_done[2] = emit_jcc(gen, 0x84);
                    EMIT(gen, 0x48, 0x8b, 0x41, 0x08);
                    /* mov rax, [rcx+8] (payload object) */
                    EMIT(gen, 0x48, 0x83, 0x38, 0x00);
                    /* cmp qword [rax], 0 */
                    retain_done[3] = emit_jcc(gen, 0x88);
                    /* js done (immortal) */
                    EMIT(gen, 0x48, 0xff, 0x00);
                    /* inc qword [rax] */
                    for (r = 0; r < 4; r++) {
                        patch_here(gen, retain_done[r]);
                    }
                }
                EMIT(gen, 0x31, 0xc0); /* xor eax, eax */
                EMIT(gen, 0x48, 0x89, 0x41, 0x10);
                EMIT(gen, 0x48, 0x89, 0x41, 0x18);
                EMIT(gen, 0x4c, 0x8d, 0x61, 0x20);
                /* lea r12, [rcx+32] */
                if (fusion >= 0) {
                    EMIT(gen, 0xe9);
                    freya_jit_emit_jump_to(gen, after_fusion);
                } else {
                    inline_done = emit_jmp(gen);
                }
                patch_here(gen, slot_path);
                patch_here(gen, fused_path);
                EMIT(gen, 0x48, 0x8b, 0x76, 0x18);
                /* mov rsi, [rsi+24] (payload slot) */
            }
        } else {
            int32_t slot_disp =
                -(int32_t)(indexes - index_pos) * 32;
            EMIT(gen, 0x83, 0x3e, FREYA_TYPE_ARRAY);
            /* cmp dword [rsi], array */
            helper[helper_count++] = emit_jcc(gen, 0x85);
            /* jne helper */
            EMIT(gen, 0x83, 0x7e, 0x04, 0x01);
            /* cmp dword [rsi+4], SHARED */
            helper[helper_count++] = emit_jcc(gen, 0x84);
            /* je helper */
            EMIT(gen, 0x41, 0x83, 0xbc, 0x24);
            /* cmp dword [r12+slot_disp], integer */
            freya_emit_u32(&gen->code, (uint32_t)slot_disp);
            EMIT(gen, FREYA_TYPE_INTEGER);
            helper[helper_count++] = emit_jcc(gen, 0x85);
            /* jne helper */
            EMIT(gen, 0x48, 0x8b, 0x46, 0x08);
            /* mov rax, [rsi+8] (array object) */
            EMIT(gen, 0x49, 0x8b, 0x8c, 0x24);
            /* mov rcx, [r12+slot_disp+8] (index payload) */
            freya_emit_u32(&gen->code,
                           (uint32_t)(slot_disp + 8));
            EMIT(gen, 0x48, 0x3b, 0x48, 0x08);
            /* cmp rcx, [rax+8] (length) */
            helper[helper_count++] = emit_jcc(gen, 0x83);
            /* jae helper */
            EMIT(gen, 0x48, 0x8d, 0x70, 0x28);
            /* lea rsi, [rax+40] (items) */
            EMIT(gen, 0x48, 0xc1, 0xe1, 0x05); /* shl rcx, 5 */
            EMIT(gen, 0x48, 0x01, 0xce);       /* add rsi, rcx */
            index_pos++;
        }
    }
    if (fusion == FREYA_OPCODE_ENUM_TAG) {
        /* Check before popping the index operands, so a
           non-enum still reaches the helper with the stack
           intact and falls through to the tag instruction. */
        emit_deref_rsi(gen);
        EMIT(gen, 0x83, 0x3e, FREYA_TYPE_ENUM);
        /* cmp dword [rsi], enum */
        helper[helper_count++] = emit_jcc(gen, 0x85);
        /* jne helper */
    }
    if (indexes > 0) {
        EMIT(gen, 0x49, 0x81, 0xec); /* sub r12, indexes*32 */
        freya_emit_u32(&gen->code, (uint32_t)indexes * 32);
    }
    if (fusion == FREYA_OPCODE_ENUM_TAG) {
        EMIT(gen, 0x48, 0x8b, 0x46, 0x10);
        /* mov rax, [rsi+16] (variant) */
        EMIT(gen, 0x41, 0xc7, 0x04, 0x24);
        /* mov dword [r12], integer */
        freya_emit_u32(&gen->code, FREYA_TYPE_INTEGER);
        EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0x08);
        /* mov [r12+8], rax */
        EMIT(gen, 0x31, 0xc0); /* xor eax, eax */
        EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0x10);
        EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0x18);
        EMIT(gen, 0x49, 0x83, 0xc4, 0x20); /* add r12, 32 */
    } else {
        emit_load_retain(gen, 1);
    }
    if (fusion >= 0) {
        EMIT(gen, 0xe9); /* jmp after the fused instruction */
        freya_jit_emit_jump_to(gen, after_fusion);
        next = 0;
    } else {
        next = emit_jmp(gen);
    }
    for (i = 0; i < helper_count; i++) {
        patch_here(gen, helper[i]);
    }
    emit_helper_call(
        gen, (uintptr_t)&freya_jit_op_build,
        pack_op(tag_path ? FREYA_OPCODE_ENUM_TAG_PATH
                         : FREYA_OPCODE_LOAD_PATH,
                root, steps, 0),
        offset, locals, depth);
    if (fusion < 0) {
        patch_here(gen, next);
        if (inline_done != 0) {
            patch_here(gen, inline_done);
        }
    }
    return 1;
}

/* Field and payload walk shared by TAKE_PATH and the
   promoted LOAD_REFERENCE_PATH, borrowing every
   intermediate slot from the root local exactly as
   emit_load_path does and leaving the destination slot in
   rsi. The take form branches to the shared handler on a
   capture or reference cell at any place on the walk or
   at the destination, because that place is shared and
   the handler keeps the retained copy there. The
   reference form dereferences cells on the way in, as
   the shared handler's mutating walk does, and leaves
   the destination for the caller to prove already
   promoted. An inline payload, a kind the walk does not
   step into, an index step, and a longer walk take the
   handler with the operands intact; the index and length
   declines return 0 before anything is emitted. The
   helper list holds at most two cell checks per place
   plus two step checks per step, 34 at eight steps. */
static int emit_field_payload_walk(Gen *gen,
                                   const FreyaChunk *chunk,
                                   size_t offset, int reference,
                                   size_t *helper,
                                   size_t *helper_count) {
    uint16_t root = freya_jit_read_u16(chunk, offset + 1);
    uint16_t steps = freya_jit_read_u16(chunk, offset + 3);
    uint16_t i;
    if (steps > 8) {
        return 0;
    }
    for (i = 0; i < steps; i++) {
        if (chunk->code[offset + 5 + i * 3] == 1) {
            return 0; /* index step: shared element place */
        }
    }
    EMIT(gen, 0x49, 0x8d, 0xb6); /* lea rsi, [r14+root*32] */
    freya_emit_u32(&gen->code, (uint32_t)(root * 32));
    for (i = 0; i <= steps; i++) {
        uint8_t kind;
        uint16_t field = 0;
        if (reference) {
            if (i < steps) {
                emit_deref_rsi(gen);
            }
        } else {
            EMIT(gen, 0x83, 0x3e, FREYA_TYPE_CELL);
            /* cmp dword [rsi], cell */
            helper[(*helper_count)++] = emit_jcc(gen, 0x84);
            EMIT(gen, 0x83, 0x3e, FREYA_TYPE_REFERENCE);
            helper[(*helper_count)++] = emit_jcc(gen, 0x84);
        }
        if (i == steps) {
            break;
        }
        kind = chunk->code[offset + 5 + i * 3];
        field = freya_jit_read_u16(chunk, offset + 6 + i * 3);
        if (kind == 0) {
            size_t have;
            EMIT(gen, 0x83, 0x3e, FREYA_TYPE_STRUCT);
            /* cmp dword [rsi], struct */
            have = emit_jcc(gen, 0x84); /* je have */
            EMIT(gen, 0x83, 0x3e, FREYA_TYPE_TUPLE);
            helper[(*helper_count)++] = emit_jcc(gen, 0x85);
            /* jne helper */
            patch_here(gen, have);
            EMIT(gen, 0x48, 0x8b, 0x76, 0x10);
            /* mov rsi, [rsi+16] (field array) */
            EMIT(gen, 0x48, 0x8d, 0xb6);
            /* lea rsi, [rsi+field*32] */
            freya_emit_u32(&gen->code, (uint32_t)(field * 32));
        } else {
            EMIT(gen, 0x83, 0x3e, FREYA_TYPE_ENUM);
            /* cmp dword [rsi], enum */
            helper[(*helper_count)++] = emit_jcc(gen, 0x85);
            /* jne helper */
            EMIT(gen, 0x83, 0x7e, 0x04, 0x00);
            /* cmp dword [rsi+4], 0 (inline payload marker) */
            {
                /* A slotted or fused payload is a real slot
                   the walk steps into; only an inline
                   payload takes the helper. */
                size_t slot_step = emit_jcc(gen, 0x84);
                /* je slot_step (slotted payload) */
                EMIT(gen, 0x83, 0x7e, 0x04, 0xff);
                /* cmp dword [rsi+4], -1 (fused payload) */
                helper[(*helper_count)++] = emit_jcc(gen, 0x85);
                /* jne helper (inline payload) */
                patch_here(gen, slot_step);
            }
            EMIT(gen, 0x48, 0x8b, 0x76, 0x18);
            /* mov rsi, [rsi+24] (payload slot) */
        }
    }
    return 1;
}

/* TAKE_PATH inline: move the final value to the operand
   top and zero its place instead of retaining a copy.
   Returns 1 when emitted. */
static int emit_take_path(Gen *gen, const FreyaChunk *chunk,
                          size_t offset, size_t locals,
                          long depth) {
    uint16_t root = freya_jit_read_u16(chunk, offset + 1);
    uint16_t steps = freya_jit_read_u16(chunk, offset + 3);
    size_t helper[40];
    size_t helper_count = 0;
    size_t next;
    size_t i;
    if (!emit_field_payload_walk(gen, chunk, offset, 0, helper,
                                 &helper_count)) {
        return 0;
    }
    /* A fused enum destination escapes its containing
       structure: the shared handler materializes a private
       payload slot before the move. */
    EMIT(gen, 0x83, 0x3e, FREYA_TYPE_ENUM);
    /* cmp dword [rsi], enum */
    {
        size_t move_path = emit_jcc(gen, 0x85); /* jne move */
        EMIT(gen, 0x83, 0x7e, 0x04, 0xff);
        /* cmp dword [rsi+4], -1 (fused payload marker) */
        helper[helper_count++] = emit_jcc(gen, 0x84);
        /* je helper (fused) */
        patch_here(gen, move_path);
    }
    /* Copy [rsi] to [r12], zero [rsi], push: the value
       moves with no retain and the place left behind
       releases as void. */
    EMIT(gen, 0x48, 0x8b, 0x06);
    EMIT(gen, 0x49, 0x89, 0x04, 0x24);
    EMIT(gen, 0x48, 0x8b, 0x46, 0x08);
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0x08);
    EMIT(gen, 0x48, 0x8b, 0x46, 0x10);
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0x10);
    EMIT(gen, 0x48, 0x8b, 0x46, 0x18);
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0x18);
    EMIT(gen, 0x31, 0xc0); /* xor eax, eax */
    EMIT(gen, 0x48, 0x89, 0x06);
    EMIT(gen, 0x48, 0x89, 0x46, 0x08);
    EMIT(gen, 0x48, 0x89, 0x46, 0x10);
    EMIT(gen, 0x48, 0x89, 0x46, 0x18);
    EMIT(gen, 0x49, 0x83, 0xc4, 0x20); /* add r12, 32 */
    next = emit_jmp(gen);
    for (i = 0; i < helper_count; i++) {
        patch_here(gen, helper[i]);
    }
    emit_helper_call(
        gen, (uintptr_t)&freya_jit_op_build,
        pack_op(FREYA_OPCODE_TAKE_PATH, root, steps, 0), offset,
        locals, depth);
    patch_here(gen, next);
    return 1;
}

/* LOAD_REFERENCE_PATH inline for an already promoted
   place: walk field and payload steps to the destination
   and push a retained copy of the reference cell it
   already holds, unwrapping one capture cell exactly as
   the shared handler does. A destination not yet
   promoted, an inline payload the handler would
   materialize before promoting, an index step, and a
   longer walk take the handler with the operands intact,
   so promotion itself and every diagnostic keep the one
   shared implementation. This is the per-trip cost of a
   non-elidable REFERENCE pattern binding over a prebuilt
   scrutinee, whose payload place the first match already
   promoted. Returns 1 when emitted. */
static int emit_load_reference_path(Gen *gen,
                                    const FreyaChunk *chunk,
                                    size_t offset, size_t locals,
                                    long depth) {
    uint16_t root = freya_jit_read_u16(chunk, offset + 1);
    uint16_t steps = freya_jit_read_u16(chunk, offset + 3);
    size_t helper[40];
    size_t helper_count = 0;
    size_t not_cell;
    size_t next;
    size_t i;
    if (!emit_field_payload_walk(gen, chunk, offset, 1, helper,
                                 &helper_count)) {
        return 0;
    }
    EMIT(gen, 0x83, 0x3e, FREYA_TYPE_CELL);
    /* cmp dword [rsi], cell */
    not_cell = emit_jcc(gen, 0x85); /* jne not_cell */
    EMIT(gen, 0x48, 0x8b, 0x76, 0x08);
    /* mov rsi, [rsi+8] (capture cell object) */
    EMIT(gen, 0x48, 0x83, 0xc6, 0x28);
    /* add rsi, 40 (items) */
    patch_here(gen, not_cell);
    EMIT(gen, 0x83, 0x3e, FREYA_TYPE_REFERENCE);
    /* cmp dword [rsi], reference */
    helper[helper_count++] = emit_jcc(gen, 0x85);
    /* jne helper (not yet promoted) */
    emit_load_retain(gen, 0);
    next = emit_jmp(gen);
    for (i = 0; i < helper_count; i++) {
        patch_here(gen, helper[i]);
    }
    emit_helper_call(
        gen, (uintptr_t)&freya_jit_op_build,
        pack_op(FREYA_OPCODE_LOAD_REFERENCE_PATH, root, steps, 0),
        offset, locals, depth);
    patch_here(gen, next);
    return 1;
}

/* One-step store inline. A field step walks from the root
   local to the field slot and stores the operand top into
   it. An index step borrows the root array (the root local
   keeps it alive, so no refcount is touched, unlike
   INDEX_LOAD which consumes its base), checks the root and
   index kinds and the bounds exactly as the INDEX_LOAD fast
   path does, and stores the value below the index operand;
   any failed check leaves both operands on the stack for
   the shared handler, which records the exact diagnostic.
   Both write through a reference or capture cell in the
   final slot unless the store is raw (a mutable reference
   rebind replaces the slot itself), and a heap old value
   releases through the store helper after the new value is
   in place, exactly as the shared store_path handler does.
   Longer or mixed paths take the helper. Returns 1 when
   emitted. */
/* Jump to the shared handler while a sort comparator guard
   is active: an inline store could land in the array being
   sorted, which the handler rejects as a runtime error.
   Returns the jump position to patch at the helper. */
static size_t emit_sort_guard_active_jcc(Gen *gen) {
    EMIT(gen, 0x48, 0x8b, 0x43, 0x50);
    /* mov rax, [rbx+80] (sort guard pointer) */
    EMIT(gen, 0x48, 0x83, 0x38, 0x00);
    /* cmp qword [rax], 0 */
    return emit_jcc(gen, 0x85); /* jne helper */
}

static int emit_store_path(Gen *gen, const FreyaChunk *chunk,
                           size_t offset, FreyaOpcode opcode,
                           size_t locals, long depth) {
    uint16_t root = freya_jit_read_u16(chunk, offset + 1);
    uint16_t steps = freya_jit_read_u16(chunk, offset + 3);
    if (steps != 1) {
        return 0;
    }
    if (chunk->code[offset + 5] == 0) {
        uint16_t field = freya_jit_read_u16(chunk, offset + 6);
        size_t helper = emit_sort_guard_active_jcc(gen);
        size_t next;
        EMIT(gen, 0x49, 0x8d, 0x8e); /* lea rcx, [r14+root*32] */
        freya_emit_u32(&gen->code, (uint32_t)(root * 32));
        emit_deref_rcx(gen);
        EMIT(gen, 0x48, 0x8b, 0x49, 0x10);
        /* mov rcx, [rcx+16] (field array) */
        EMIT(gen, 0x48, 0x8d, 0x89);
        /* lea rcx, [rcx+field*32] */
        freya_emit_u32(&gen->code, (uint32_t)(field * 32));
        if (opcode != FREYA_OPCODE_STORE_PATH_RAW) {
            emit_deref_rcx(gen);
        }
        emit_store_top_rcx(gen);
        next = emit_jmp(gen);
        patch_here(gen, helper);
        emit_helper_call(
            gen, (uintptr_t)&freya_jit_op_build,
            pack_op(opcode, root, steps, 0), offset, locals,
            depth);
        patch_here(gen, next);
        return 1;
    }
    if (chunk->code[offset + 5] == 1) {
        size_t helper[6];
        size_t next;
        size_t i;
        helper[5] = emit_sort_guard_active_jcc(gen);
        EMIT(gen, 0x49, 0x8d, 0x8e); /* lea rcx, [r14+root*32] */
        freya_emit_u32(&gen->code, (uint32_t)(root * 32));
        emit_deref_rcx(gen);
        EMIT(gen, 0x83, 0x39, FREYA_TYPE_ARRAY);
        helper[0] = emit_jcc(gen, 0x85); /* jne helper */
        EMIT(gen, 0x83, 0x79, 0x04, 0x01);
        /* cmp dword [rcx+4], SHARED: the helper copy-on-writes
           a bare spine and writes through a shared shell. */
        helper[3] = emit_jcc(gen, 0x84); /* je helper */
        EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe0,
             FREYA_TYPE_INTEGER); /* cmp [r12-32], integer */
        helper[1] = emit_jcc(gen, 0x85); /* jne helper */
        EMIT(gen, 0x48, 0x8b, 0x41, 0x08);
        /* mov rax, [rcx+8] (array object) */
        EMIT(gen, 0x48, 0x83, 0x38, 0x01);
        /* cmp qword [rax], 1 (refcount): an aliased bare
           spine copy-on-writes in the helper, never here. */
        helper[4] = emit_jcc(gen, 0x85); /* jne helper */
        EMIT(gen, 0x49, 0x8b, 0x54, 0x24, 0xe8);
        /* mov rdx, [r12-24] (index payload) */
        EMIT(gen, 0x48, 0x3b, 0x50, 0x08);
        /* cmp rdx, [rax+8] (length) */
        helper[2] = emit_jcc(gen, 0x83); /* jae helper */
        EMIT(gen, 0x48, 0x8d, 0x48, 0x28);
        /* lea rcx, [rax+40] (items) */
        EMIT(gen, 0x48, 0xc1, 0xe2, 0x05); /* shl rdx, 5 */
        EMIT(gen, 0x48, 0x01, 0xd1);       /* add rcx, rdx */
        if (opcode != FREYA_OPCODE_STORE_PATH_RAW) {
            emit_deref_rcx(gen);
        }
        emit_store_value_rcx(gen, -64, 64);
        next = emit_jmp(gen);
        for (i = 0; i < 6; i++) {
            patch_here(gen, helper[i]);
        }
        emit_helper_call(
            gen, (uintptr_t)&freya_jit_op_build,
            pack_op(opcode, root, steps, 0), offset, locals,
            depth);
        patch_here(gen, next);
        return 1;
    }
    return 0;
}

static void emit_push_scalar(Gen *gen, FreyaTypeKind kind,
                             int64_t payload) {
    EMIT(gen, 0x31, 0xc0);                   /* xor eax, eax */
    EMIT(gen, 0x49, 0x89, 0x04, 0x24);       /* mov [r12], rax */
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0x10);
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0x18);
    EMIT(gen, 0x41, 0xc7, 0x04, 0x24);       /* mov dword [r12], kind */
    freya_emit_u32(&gen->code, (uint32_t)kind);
    EMIT(gen, 0x49, 0xc7, 0x44, 0x24, 0x08); /* mov [r12+8], payload */
    freya_emit_u32(&gen->code, (uint32_t)payload);
    EMIT(gen, 0x49, 0x83, 0xc4, 0x20);       /* add r12, 32 */
}

/* Store rax as the result in the left operand slot after a binary
   operation: pop one slot, write kind and payload, zero the rest. */
static void emit_binary_result(Gen *gen, FreyaTypeKind kind) {
    EMIT(gen, 0x49, 0x83, 0xec, 0x20);       /* sub r12, 32 */
    EMIT(gen, 0x41, 0xc7, 0x44, 0x24, 0xe0); /* mov dword [r12-32], kind */
    freya_emit_u32(&gen->code, (uint32_t)kind);
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xe8); /* mov [r12-24], rax */
    EMIT(gen, 0x31, 0xd2);                   /* xor edx, edx */
    EMIT(gen, 0x49, 0x89, 0x54, 0x24, 0xf0);
    EMIT(gen, 0x49, 0x89, 0x54, 0x24, 0xf8);
}


/* Peephole fusions, mirroring the scalar emitters. The fused
   sequence checks the operand kind at runtime and jumps to the
   unfused instruction emission when the check fails, so sized
   numerics and every other kind keep the shared helper semantics
   and diagnostics. Fused paths jump over the consumed
   instructions; none of them may be a jump target. A fused
   sequence never materializes the constant (or the loaded
   local) as an operand slot, so its error stub reports the
   depth at the first fused instruction: that is the exact
   owned top the wrapper releases, and claiming one more slot
   would release uninitialized or stale buffer contents. */
static int next_is(const FreyaChunk *chunk, size_t ip,
                   const uint8_t *is_target, FreyaOpcode opcode) {
    return ip < chunk->count && !is_target[ip] &&
           (FreyaOpcode)chunk->code[ip] == opcode;
}

/* CONST k; integer binary-op or comparison, with the left operand
   already on the stack. ip points at the operation. */
static int try_const_fusion(Gen *gen, const FreyaChunk *chunk,
                            size_t ip, const uint8_t *is_target,
                            size_t locals, long depth,
                            FreyaValue constant,
                            int left_proven_integer) {
    int64_t bits = freya_jit_value_bits(constant);
    FreyaOpcode opcode;
    size_t normal;
    if (constant.kind != FREYA_TYPE_INTEGER || bits < INT32_MIN ||
        bits > INT32_MAX || ip + 1 >= chunk->count ||
        is_target[ip]) {
        return 0;
    }
    opcode = (FreyaOpcode)chunk->code[ip];
    if (!freya_jit_is_integer_compare(opcode) &&
        opcode != FREYA_OPCODE_ADD_INTEGER &&
        opcode != FREYA_OPCODE_SUB_INTEGER &&
        opcode != FREYA_OPCODE_MUL_INTEGER &&
        opcode != FREYA_OPCODE_DIV_INTEGER &&
        opcode != FREYA_OPCODE_MOD_INTEGER &&
        opcode != FREYA_OPCODE_BIT_AND_INTEGER &&
        opcode != FREYA_OPCODE_BIT_OR_INTEGER &&
        opcode != FREYA_OPCODE_BIT_XOR_INTEGER &&
        opcode != FREYA_OPCODE_SHL_INTEGER &&
        opcode != FREYA_OPCODE_SHR_INTEGER) {
        return 0;
    }
    if ((opcode == FREYA_OPCODE_DIV_INTEGER ||
         opcode == FREYA_OPCODE_MOD_INTEGER) &&
        (bits == 0 || bits == -1)) {
        return 0;
    }
    if ((opcode == FREYA_OPCODE_SHL_INTEGER ||
         opcode == FREYA_OPCODE_SHR_INTEGER) &&
        (bits < 0 || bits >= 64)) {
        return 0;
    }
    if (opcode == FREYA_OPCODE_EQ_BOOLEAN ||
        opcode == FREYA_OPCODE_NE_BOOLEAN) {
        return 0;
    }
    normal = 0;
    if (!left_proven_integer) {
        EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe0,
             FREYA_TYPE_INTEGER);
        normal = emit_jcc(gen, 0x85); /* jne normal */
    }
    if (freya_jit_is_integer_compare(opcode)) {
        EMIT(gen, 0x49, 0x81, 0x7c, 0x24, 0xe8);   /* cmp [r12-24], imm32 */
        freya_emit_u32(&gen->code, (uint32_t)bits);
        if (next_is(chunk, ip + 1, is_target,
                    FREYA_OPCODE_JUMP_IF_FALSE) &&
            ip + 6 < chunk->count) {
            int64_t target = (int64_t)ip + 6 +
                             freya_jit_read_i32(chunk, ip + 2);
            EMIT(gen, 0x4d, 0x8d, 0x64, 0x24, 0xe0); /* lea r12, [r12-32] */
            EMIT(gen, 0x0f, freya_jit_x86_compare_inverse_jcc(opcode));
            freya_jit_emit_jump_to(gen, (size_t)target);
            EMIT(gen, 0xe9);                       /* jmp after jump */
            freya_jit_emit_jump_to(gen, ip + 6);
        } else {
            EMIT(gen, 0x0f, freya_jit_x86_compare_setcc(opcode), 0xc0);
            EMIT(gen, 0x0f, 0xb6, 0xc0);           /* movzx eax, al */
            EMIT(gen, 0x41, 0xc7, 0x44, 0x24, 0xe0);
            freya_emit_u32(&gen->code, FREYA_TYPE_BOOLEAN);
            EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xe8);
            EMIT(gen, 0x31, 0xd2);                 /* xor edx, edx */
            EMIT(gen, 0x49, 0x89, 0x54, 0x24, 0xf0);
            EMIT(gen, 0x49, 0x89, 0x54, 0x24, 0xf8);
            EMIT(gen, 0xe9);                       /* jmp after op */
            freya_jit_emit_jump_to(gen, ip + 1);
        }
    } else if (opcode == FREYA_OPCODE_ADD_INTEGER ||
               opcode == FREYA_OPCODE_SUB_INTEGER ||
               opcode == FREYA_OPCODE_BIT_AND_INTEGER ||
               opcode == FREYA_OPCODE_BIT_OR_INTEGER ||
               opcode == FREYA_OPCODE_BIT_XOR_INTEGER) {
        uint8_t modrm = opcode == FREYA_OPCODE_ADD_INTEGER     ? 0x44
                        : opcode == FREYA_OPCODE_SUB_INTEGER   ? 0x6c
                        : opcode == FREYA_OPCODE_BIT_AND_INTEGER ? 0x64
                        : opcode == FREYA_OPCODE_BIT_OR_INTEGER  ? 0x4c
                                                             : 0x74;
        EMIT(gen, 0x49, 0x81, modrm, 0x24, 0xe8);  /* op [r12-24], imm32 */
        freya_emit_u32(&gen->code, (uint32_t)bits);
        if (opcode == FREYA_OPCODE_ADD_INTEGER ||
            opcode == FREYA_OPCODE_SUB_INTEGER) {
            emit_cond_error(gen, 0x80, FREYA_JIT_ERROR_OVERFLOW, ip,
                            locals, depth);
        }
        EMIT(gen, 0xe9);
        freya_jit_emit_jump_to(gen, ip + 1);
    } else if (opcode == FREYA_OPCODE_MUL_INTEGER) {
        EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xe8);   /* mov rax, [r12-24] */
        EMIT(gen, 0x48, 0x69, 0xc0);               /* imul rax, rax, imm32 */
        freya_emit_u32(&gen->code, (uint32_t)bits);
        emit_cond_error(gen, 0x80, FREYA_JIT_ERROR_OVERFLOW, ip,
                        locals, depth);
        EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xe8);
        EMIT(gen, 0xe9);
        freya_jit_emit_jump_to(gen, ip + 1);
    } else if (opcode == FREYA_OPCODE_DIV_INTEGER ||
               opcode == FREYA_OPCODE_MOD_INTEGER) {
        EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xe8);
        EMIT(gen, 0x48, 0xc7, 0xc1);               /* mov rcx, imm32 */
        freya_emit_u32(&gen->code, (uint32_t)bits);
        EMIT(gen, 0x48, 0x99);                     /* cqo */
        EMIT(gen, 0x48, 0xf7, 0xf9);               /* idiv rcx */
        if (opcode == FREYA_OPCODE_MOD_INTEGER) {
            EMIT(gen, 0x48, 0x89, 0xd0);           /* mov rax, rdx */
        }
        EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xe8);
        EMIT(gen, 0xe9);
        freya_jit_emit_jump_to(gen, ip + 1);
    } else {                                       /* shifts */
        EMIT(gen, 0x49, 0xc1,
             opcode == FREYA_OPCODE_SHL_INTEGER ? 0x64 : 0x7c, 0x24,
             0xe8, (uint8_t)bits);                 /* shl/sar [r12-24], imm8 */
        EMIT(gen, 0xe9);
        freya_jit_emit_jump_to(gen, ip + 1);
    }
    if (!left_proven_integer) {
        patch_here(gen, normal);
        emit_push_scalar(gen, FREYA_TYPE_INTEGER, bits);
        EMIT(gen, 0xe9); /* jmp operation */
        freya_jit_emit_jump_to(gen, ip);
    }
    return 1;
}

/* LOAD_LOCAL x; CONST k; ADD/SUB; STORE_LOCAL x: update the
   local payload in place when it holds a plain integer. ip points at
   the CONST. Returns 1 when emitted; the unfused instructions
   are still emitted by the loop for the kind-check failure. */
static int try_local_update(Gen *gen, const FreyaChunk *chunk,
                            size_t ip, const uint8_t *is_target,
                            size_t locals, long depth,
                            uint16_t slot,
                            int slot_proven_integer) {
    FreyaValue constant;
    int64_t bits;
    FreyaOpcode opcode;
    size_t normal;
    if (!next_is(chunk, ip, is_target, FREYA_OPCODE_CONST)) {
        return 0;
    }
    constant = chunk->constants[freya_jit_read_u16(chunk, ip + 1)];
    bits = freya_jit_value_bits(constant);
    if (constant.kind != FREYA_TYPE_INTEGER || bits < INT32_MIN ||
        bits > INT32_MAX || ip + 3 >= chunk->count ||
        is_target[ip + 3]) {
        return 0;
    }
    opcode = (FreyaOpcode)chunk->code[ip + 3];
    if (opcode != FREYA_OPCODE_ADD_INTEGER &&
        opcode != FREYA_OPCODE_SUB_INTEGER) {
        return 0;
    }
    if (!next_is(chunk, ip + 4, is_target,
                 FREYA_OPCODE_STORE_LOCAL) ||
        freya_jit_read_u16(chunk, ip + 5) != slot ||
        ip + 7 >= chunk->count) {
        return 0;
    }
    EMIT(gen, 0x49, 0x8d, 0x8e); /* lea rcx, [r14+slot*32] */
    freya_emit_u32(&gen->code, (uint32_t)slot * 32);
    normal = 0;
    if (!slot_proven_integer) {
        EMIT(gen, 0x83, 0x39, FREYA_TYPE_INTEGER);
        /* cmp [rcx], integer */
        normal = emit_jcc(gen, 0x85); /* jne normal */
    }
    EMIT(gen, 0x48, 0x81,
         opcode == FREYA_OPCODE_ADD_INTEGER ? 0x41 : 0x69, 0x08);
    freya_emit_u32(&gen->code, (uint32_t)bits);    /* op [rcx+8], imm32 */
    emit_cond_error(gen, 0x80, FREYA_JIT_ERROR_OVERFLOW, ip + 3,
                    locals, depth);
    EMIT(gen, 0xe9); /* jmp after store */
    freya_jit_emit_jump_to(gen, ip + 7);
    if (!slot_proven_integer) {
        patch_here(gen, normal);
    }
    return 1;
}


/* Specialized stack-top helper calls (see jit.h): the operand
   top in the first argument register, baked operands after it,
   no stack synchronization or reload. */
static void emit_sp_arg(Gen *gen) {
#if FREYA_JIT_WINDOWS
    EMIT(gen, 0x4c, 0x89, 0xe1);               /* mov rcx, r12 */
#else
    EMIT(gen, 0x4c, 0x89, 0xe7);               /* mov rdi, r12 */
#endif
}

static void emit_sp_call_imm(Gen *gen, uintptr_t helper,
                             uint32_t operand) {
    emit_sp_arg(gen);
#if FREYA_JIT_WINDOWS
    EMIT(gen, 0xba);                           /* mov edx, operand */
#else
    EMIT(gen, 0xbe);                           /* mov esi, operand */
#endif
    freya_emit_u32(&gen->code, operand);
    emit_call_rax(gen, helper);
}

static void emit_sp_call_none(Gen *gen, uintptr_t helper) {
    emit_sp_arg(gen);
    emit_call_rax(gen, helper);
}

/* Helper(sp, &local[slot]): the store-back concat needs the
   target slot address, computed from the frame base at call
   time so a moved stack buffer cannot stale it. */
static void emit_sp_call_slot(Gen *gen, uintptr_t helper,
                              uint16_t slot) {
    emit_sp_arg(gen);
#if FREYA_JIT_WINDOWS
    EMIT(gen, 0x49, 0x8d, 0x96); /* lea rdx, [r14+slot*32] */
#else
    EMIT(gen, 0x49, 0x8d, 0xb6); /* lea rsi, [r14+slot*32] */
#endif
    freya_emit_u32(&gen->code, (uint32_t)(slot * 32));
    emit_call_rax(gen, helper);
}

static void emit_sp_call_ptr_imm(Gen *gen, uintptr_t helper,
                                 uintptr_t pointer, uint32_t operand) {
    emit_sp_arg(gen);
#if FREYA_JIT_WINDOWS
    EMIT(gen, 0x48, 0xba);                     /* mov rdx, pointer */
    freya_emit_u64(&gen->code, (uint64_t)pointer);
    EMIT(gen, 0x41, 0xb8);                     /* mov r8d, operand */
#else
    EMIT(gen, 0x48, 0xbe);                     /* mov rsi, pointer */
    freya_emit_u64(&gen->code, (uint64_t)pointer);
    EMIT(gen, 0xba);                           /* mov edx, operand */
#endif
    freya_emit_u32(&gen->code, operand);
    emit_call_rax(gen, helper);
}

static void emit_sp_call_struct(Gen *gen, uintptr_t helper,
                                uintptr_t decl, uintptr_t fields,
                                uint32_t count) {
    emit_sp_arg(gen);
#if FREYA_JIT_WINDOWS
    EMIT(gen, 0x48, 0xba);                     /* mov rdx, decl */
    freya_emit_u64(&gen->code, (uint64_t)decl);
    EMIT(gen, 0x49, 0xb8);                     /* mov r8, fields */
    freya_emit_u64(&gen->code, (uint64_t)fields);
    EMIT(gen, 0x41, 0xb9);                     /* mov r9d, count */
#else
    EMIT(gen, 0x48, 0xbe);                     /* mov rsi, decl */
    freya_emit_u64(&gen->code, (uint64_t)decl);
    EMIT(gen, 0x48, 0xba);                     /* mov rdx, fields */
    freya_emit_u64(&gen->code, (uint64_t)fields);
    EMIT(gen, 0xb9);                           /* mov ecx, count */
#endif
    freya_emit_u32(&gen->code, count);
    emit_call_rax(gen, helper);
}

/* Inline ENUM_TAG, ENUM_PAYLOAD, and FIELD_LOAD on the owned
   operand top. The kind check keeps every other shape on the
   specialized helper, which keeps the exact semantics. The
   extracted value is retained before the base is released, as
   the shared handlers do, so a payload or field that cycles
   back to the base stays alive. The base copy rides the
   native stack above the Windows shadow space while the
   result is retained into the operand slot itself. */
static void emit_release_native_temp(Gen *gen) {
#if FREYA_JIT_WINDOWS
    EMIT(gen, 0x48, 0x8d, 0x4c, 0x24, 0x20);
    /* lea rcx, [rsp+32] */
#else
    EMIT(gen, 0x48, 0x8d, 0x7c, 0x24, 0x20);
    /* lea rdi, [rsp+32] */
#endif
    emit_call_rax(gen, (uintptr_t)&freya_jit_release_slot);
    EMIT(gen, 0x48, 0x83, 0xc4, 0x40); /* add rsp, 64 */
}

static void emit_copy_top_to_native_temp(Gen *gen) {
    EMIT(gen, 0x48, 0x83, 0xec, 0x40); /* sub rsp, 64 */
    EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xe0);
    /* mov rax, [r12-32] */
    EMIT(gen, 0x48, 0x89, 0x44, 0x24, 0x20);
    /* mov [rsp+32], rax */
    EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xe8);
    EMIT(gen, 0x48, 0x89, 0x44, 0x24, 0x28);
    EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xf0);
    EMIT(gen, 0x48, 0x89, 0x44, 0x24, 0x30);
    EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xf8);
    EMIT(gen, 0x48, 0x89, 0x44, 0x24, 0x38);
}

static void emit_enum_tag_inline(Gen *gen) {
    size_t helper;
    size_t next;
    size_t release_path;
    size_t fallback[8];
    size_t fallback_count = 0;
    size_t f;
    EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe0, FREYA_TYPE_ENUM);
    /* cmp dword [r12-32], enum */
    helper = emit_jcc(gen, 0x85); /* jne helper */
    EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe4, 0x00);
    /* cmp dword [r12-28], 0 (inline payload marker) */
    release_path = emit_jcc(gen, 0x84); /* je release_path */
    /* Inline payload: release it in place when that
       finishes inline, then the tag replaces the enum with
       no call. A payload whose release would free it or run
       the collector hook takes the release path below with
       the enum intact. */
    emit_release_easy(gen, -28, -8, 1, fallback, &fallback_count);
    EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xf0);
    /* mov rax, [r12-16] (variant) */
    EMIT(gen, 0x41, 0xc7, 0x44, 0x24, 0xe0);
    freya_emit_u32(&gen->code, FREYA_TYPE_INTEGER);
    EMIT(gen, 0x41, 0xc7, 0x44, 0x24, 0xe4);
    freya_emit_u32(&gen->code, 0);
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xe8);
    EMIT(gen, 0x31, 0xc0); /* xor eax, eax */
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xf0);
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xf8);
    next = emit_jmp(gen);
    patch_here(gen, release_path);
    for (f = 0; f < fallback_count; f++) {
        patch_here(gen, fallback[f]);
    }
    /* One 80-byte native frame: shadow space, the variant at
       [rsp+40], and the base copy at [rsp+48] for the release,
       so the variant survives the release call. */
    EMIT(gen, 0x48, 0x83, 0xec, 0x50); /* sub rsp, 80 */
    EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xf0);
    /* mov rax, [r12-16] (variant) */
    EMIT(gen, 0x48, 0x89, 0x44, 0x24, 0x28);
    /* mov [rsp+40], rax */
    EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xe0);
    EMIT(gen, 0x48, 0x89, 0x44, 0x24, 0x30);
    EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xe8);
    EMIT(gen, 0x48, 0x89, 0x44, 0x24, 0x38);
    EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xf0);
    EMIT(gen, 0x48, 0x89, 0x44, 0x24, 0x40);
    EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xf8);
    EMIT(gen, 0x48, 0x89, 0x44, 0x24, 0x48);
#if FREYA_JIT_WINDOWS
    EMIT(gen, 0x48, 0x8d, 0x4c, 0x24, 0x30);
    /* lea rcx, [rsp+48] */
#else
    EMIT(gen, 0x48, 0x8d, 0x7c, 0x24, 0x30);
    /* lea rdi, [rsp+48] */
#endif
    emit_call_rax(gen, (uintptr_t)&freya_jit_release_slot);
    EMIT(gen, 0x48, 0x8b, 0x44, 0x24, 0x28);
    /* mov rax, [rsp+40] (variant) */
    EMIT(gen, 0x48, 0x83, 0xc4, 0x50); /* add rsp, 80 */
    EMIT(gen, 0x41, 0xc7, 0x44, 0x24, 0xe0);
    /* mov dword [r12-32], integer */
    freya_emit_u32(&gen->code, FREYA_TYPE_INTEGER);
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xe8);
    /* mov [r12-24], rax */
    EMIT(gen, 0x31, 0xc0); /* xor eax, eax */
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xf0);
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xf8);
    {
        size_t next2 = emit_jmp(gen);
        patch_here(gen, helper);
        emit_sp_call_none(gen, (uintptr_t)&freya_jit_enum_tag);
        patch_here(gen, next2);
    }
    patch_here(gen, next);
}

/* Shared tail of ENUM_PAYLOAD and FIELD_LOAD: rsi already
   points at the borrowed payload or field slot inside the
   owned top value. Copy the base to the native stack, retain
   the borrowed value into the operand slot, then release the
   base copy. */
static void emit_extract_top_inline(Gen *gen) {
    emit_copy_top_to_native_temp(gen);
    EMIT(gen, 0x49, 0x83, 0xec, 0x20); /* sub r12, 32 */
    emit_load_retain(gen, 1);
    emit_release_native_temp(gen);
}

static void emit_enum_payload_inline(Gen *gen) {
    size_t helper;
    size_t next;
    size_t slot_path;
    size_t fused_path;
    EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe0, FREYA_TYPE_ENUM);
    /* cmp dword [r12-32], enum */
    helper = emit_jcc(gen, 0x85); /* jne helper */
    EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe4, 0x00);
    /* cmp dword [r12-28], 0 (inline payload marker) */
    slot_path = emit_jcc(gen, 0x84); /* je slot_path */
    EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe4, 0xff);
    /* cmp dword [r12-28], -1 (fused payload marker) */
    fused_path = emit_jcc(gen, 0x84); /* je slot_path */
    /* Decode the inline payload in place: kind from the
       marker, bits from offset 24, the rest zero. */
    EMIT(gen, 0x41, 0x8b, 0x44, 0x24, 0xe4);
    /* mov eax, [r12-28] (marker) */
    EMIT(gen, 0x89, 0xc2);       /* mov edx, eax (marker) */
    EMIT(gen, 0xff, 0xca);       /* dec edx */
    EMIT(gen, 0xc1, 0xea, 0x05); /* shr edx, 5 (SHARED form) */
    emit_marker_kind_eax(gen);
    EMIT(gen, 0x49, 0x8b, 0x4c, 0x24, 0xf8);
    /* mov rcx, [r12-8] (payload bits) */
    EMIT(gen, 0x41, 0x89, 0x44, 0x24, 0xe0);
    /* mov [r12-32], eax */
    EMIT(gen, 0x41, 0x89, 0x54, 0x24, 0xe4);
    /* mov [r12-28], edx (SHARED form) */
    EMIT(gen, 0x49, 0x89, 0x4c, 0x24, 0xe8);
    /* mov [r12-24], rcx */
    EMIT(gen, 0x31, 0xc0); /* xor eax, eax */
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xf0);
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xf8);
    next = emit_jmp(gen);
    patch_here(gen, slot_path);
    patch_here(gen, fused_path);
    EMIT(gen, 0x49, 0x8b, 0x74, 0x24, 0xf8);
    /* mov rsi, [r12-8] (payload slot) */
    emit_extract_top_inline(gen);
    {
        size_t next2 = emit_jmp(gen);
        patch_here(gen, helper);
        emit_sp_call_none(gen, (uintptr_t)&freya_jit_enum_payload);
        patch_here(gen, next2);
    }
    patch_here(gen, next);
}

/* Inline BUILD_ENUM for a single-word payload: transform
   the operand top in place into the enum, with the payload
   kind plus one (plus the SHARED offset for a SHARED
   container or dynamic) in the marker word and the
   normalized payload word at offset 24. A wider payload -
   structure, tuple, nested enum, or range - and a
   reference payload take the specialized helper, which
   builds the owned slot exactly as the VM handler does. */
static void emit_build_enum_inline(Gen *gen, uintptr_t decl,
                                   uint16_t variant) {
    size_t helper[2];
    size_t inline_path[4];
    size_t next;
    size_t not_bool;
    size_t not_i32;
    size_t not_u32;
    size_t not_char;
    size_t not_void;
    size_t i;
    /* The single-word kinds: every kind up to array,
       function, iterator through ptr, and callback. */
    EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe0, FREYA_TYPE_ARRAY);
    /* cmp dword [r12-32], array (last contiguous kind) */
    inline_path[0] = emit_jcc(gen, 0x86); /* jbe inline */
    EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe0, FREYA_TYPE_FUNCTION);
    inline_path[1] = emit_jcc(gen, 0x84); /* je inline */
    EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe0, FREYA_TYPE_ITERATOR);
    helper[0] = emit_jcc(gen, 0x82);
    /* jb helper (struct, enum, range, tuple) */
    EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe0, FREYA_TYPE_PTR);
    inline_path[2] = emit_jcc(gen, 0x86); /* jbe inline */
    EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe0, FREYA_TYPE_CALLBACK);
    inline_path[3] = emit_jcc(gen, 0x84); /* je inline */
    helper[1] = emit_jmp(gen);
    for (i = 0; i < 4; i++) {
        patch_here(gen, inline_path[i]);
    }
    EMIT(gen, 0x41, 0x8b, 0x44, 0x24, 0xe0);
    /* mov eax, [r12-32] (payload kind) */
    EMIT(gen, 0x49, 0x8b, 0x4c, 0x24, 0xe8);
    /* mov rcx, [r12-24] (payload word) */
    /* Normalize the bits exactly as freya_value_enum does,
       so a producer that left the upper word unspecified
       still reconstructs the same payload. */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_BOOLEAN);
    not_bool = emit_jcc(gen, 0x85);
    EMIT(gen, 0x48, 0x85, 0xc9); /* test rcx, rcx */
    EMIT(gen, 0xb9);
    freya_emit_u32(&gen->code, 0); /* mov ecx, 0 */
    EMIT(gen, 0x0f, 0x95, 0xc1);   /* setne cl */
    patch_here(gen, not_bool);
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_I32);
    not_i32 = emit_jcc(gen, 0x85);
    EMIT(gen, 0x48, 0x63, 0xc9); /* movsxd rcx, ecx */
    patch_here(gen, not_i32);
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_U32);
    not_u32 = emit_jcc(gen, 0x85);
    EMIT(gen, 0x89, 0xc9); /* mov ecx, ecx */
    patch_here(gen, not_u32);
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_CHARACTER);
    not_char = emit_jcc(gen, 0x85);
    EMIT(gen, 0x89, 0xc9); /* mov ecx, ecx */
    patch_here(gen, not_char);
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_VOID);
    not_void = emit_jcc(gen, 0x85);
    EMIT(gen, 0x31, 0xc9); /* xor ecx, ecx */
    patch_here(gen, not_void);
    /* A SHARED array, map, set, or dynamic payload adds
       the marker offset, exactly as freya_value_enum
       encodes it; the form word is read before the marker
       overwrites it. */
    {
        size_t shared[3];
        size_t marker;
        size_t s;
        EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe4, 0x01);
        /* cmp dword [r12-28], SHARED */
        marker = emit_jcc(gen, 0x85); /* jne marker */
        EMIT(gen, 0x83, 0xf8, FREYA_TYPE_ARRAY);
        shared[0] = emit_jcc(gen, 0x84);
        EMIT(gen, 0x83, 0xf8, FREYA_TYPE_MAP);
        shared[1] = emit_jcc(gen, 0x84);
        EMIT(gen, 0x83, 0xf8, FREYA_TYPE_SET);
        shared[2] = emit_jcc(gen, 0x84);
        EMIT(gen, 0x83, 0xf8, FREYA_TYPE_DYNAMIC);
        {
            size_t not_shared = emit_jcc(gen, 0x85);
            for (s = 0; s < 3; s++) {
                patch_here(gen, shared[s]);
            }
            EMIT(gen, 0x83, 0xc0, FREYA_ENUM_INLINE_SHARED);
            /* add eax, SHARED offset */
            patch_here(gen, not_shared);
        }
        patch_here(gen, marker);
    }
    /* The marker goes down before rax takes the decl
       pointer, which would clobber the payload kind. */
    EMIT(gen, 0xff, 0xc0); /* inc eax */
    EMIT(gen, 0x41, 0x89, 0x44, 0x24, 0xe4);
    /* mov [r12-28], eax (marker) */
    EMIT(gen, 0x48, 0xb8); /* mov rax, decl */
    freya_emit_u64(&gen->code, (uint64_t)decl);
    EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xe8);
    /* mov [r12-24], rax */
    EMIT(gen, 0x49, 0xc7, 0x44, 0x24, 0xf0);
    freya_emit_u32(&gen->code, variant);
    /* mov qword [r12-16], variant */
    EMIT(gen, 0x49, 0x89, 0x4c, 0x24, 0xf8);
    /* mov [r12-8], rcx (payload word) */
    EMIT(gen, 0x41, 0xc7, 0x44, 0x24, 0xe0);
    freya_emit_u32(&gen->code, FREYA_TYPE_ENUM);
    next = emit_jmp(gen);
    patch_here(gen, helper[0]);
    patch_here(gen, helper[1]);
    emit_sp_call_ptr_imm(gen, (uintptr_t)&freya_jit_build_enum,
                         decl, variant);
    patch_here(gen, next);
}

static void emit_field_load_inline(Gen *gen, uint16_t field) {
    size_t helper[1];
    size_t have;
    size_t next;
    EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe0, FREYA_TYPE_STRUCT);
    /* cmp dword [r12-32], struct */
    have = emit_jcc(gen, 0x84); /* je have */
    EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe0, FREYA_TYPE_TUPLE);
    helper[0] = emit_jcc(gen, 0x85); /* jne helper */
    patch_here(gen, have);
    EMIT(gen, 0x49, 0x8b, 0x74, 0x24, 0xf0);
    /* mov rsi, [r12-16] (field array) */
    EMIT(gen, 0x48, 0x8d, 0xb6); /* lea rsi, [rsi+field*32] */
    freya_emit_u32(&gen->code, (uint32_t)(field * 32));
    emit_extract_top_inline(gen);
    next = emit_jmp(gen);
    patch_here(gen, helper[0]);
    emit_sp_call_imm(gen, (uintptr_t)&freya_jit_field_load, field);
    patch_here(gen, next);
}

/* Adjust the operand top by a signed number of slots. */
static void emit_top_adjust(Gen *gen, long slots) {
    if (slots > 0) {
        EMIT(gen, 0x49, 0x81, 0xec);           /* sub r12, slots*32 */
        freya_emit_u32(&gen->code, (uint32_t)slots * 32);
    } else if (slots < 0) {
        EMIT(gen, 0x49, 0x81, 0xc4);           /* add r12, -slots*32 */
        freya_emit_u32(&gen->code, (uint32_t)-slots * 32);
    }
}

/* Inline array push for the uniquely owned receiver with
   spare capacity: the writeback slot and the receiver
   operand are the array's two owners, exactly the
   copy-on-write uniqueness proof the VM handler makes, so
   the value operand moves into the spare slot, the length
   grows, and the receiver operand stays as the result the
   writeback and the following pop account for. Every other
   shape - a queued finalizer, a shared receiver, a full
   array that must grow, a writeback slot naming another
   array - takes the general helper with the operands
   intact, keeping the exact semantics and diagnostics.
   Returns 1 when emitted. */
static int emit_core_method_push_inline(Gen *gen,
                                        const FreyaChunk *chunk,
                                        size_t offset,
                                        size_t locals, long depth) {
    uint16_t method = freya_jit_read_u16(chunk, offset + 1);
    uint16_t argc = freya_jit_read_u16(chunk, offset + 3);
    uint16_t writeback = freya_jit_read_u16(chunk, offset + 5);
    size_t helper[8];
    size_t helper_count = 0;
    size_t next;
    size_t i;
    if (method != FREYA_CORE_ARRAY_PUSH || argc != 2 ||
        writeback == 0xFFFFu) {
        return 0;
    }
    EMIT(gen, 0x48, 0x8b, 0x43, 0x38);
    /* mov rax, [rbx+56] (finalizers pointer) */
    EMIT(gen, 0x48, 0x83, 0x38, 0x00);
    /* cmp qword [rax], 0 */
    helper[helper_count++] = emit_jcc(gen, 0x85); /* jne helper */
    helper[helper_count++] = emit_sort_guard_active_jcc(gen);
    EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xc0, FREYA_TYPE_ARRAY);
    /* cmp dword [r12-64], array (receiver) */
    helper[helper_count++] = emit_jcc(gen, 0x85);
    EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xc4, 0x00);
    /* cmp dword [r12-60], 0 (SHARED shell or fused tail:
       the spare slots are not all usable, helper) */
    helper[helper_count++] = emit_jcc(gen, 0x85);
    EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xc8);
    /* mov rax, [r12-56] (array object) */
    EMIT(gen, 0x48, 0x83, 0x38, 0x02);
    /* cmp qword [rax], 2 (refcount) */
    helper[helper_count++] = emit_jcc(gen, 0x85);
    EMIT(gen, 0x49, 0x8d, 0x8e); /* lea rcx, [r14+writeback*32] */
    freya_emit_u32(&gen->code, (uint32_t)(writeback * 32));
    EMIT(gen, 0x83, 0x39, FREYA_TYPE_ARRAY);
    /* cmp dword [rcx], array */
    helper[helper_count++] = emit_jcc(gen, 0x85);
    EMIT(gen, 0x48, 0x3b, 0x41, 0x08);
    /* cmp rax, [rcx+8] (same array object) */
    helper[helper_count++] = emit_jcc(gen, 0x85);
    EMIT(gen, 0x48, 0x8b, 0x50, 0x08);
    /* mov rdx, [rax+8] (length) */
    EMIT(gen, 0x48, 0x3b, 0x50, 0x20);
    /* cmp rdx, [rax+32] (capacity) */
    helper[helper_count++] = emit_jcc(gen, 0x83);
    /* jae helper (full: growth takes the helper) */
    EMIT(gen, 0x48, 0x8d, 0x48, 0x28);
    /* lea rcx, [rax+40] (items) */
    EMIT(gen, 0x48, 0xc1, 0xe2, 0x05); /* shl rdx, 5 */
    EMIT(gen, 0x48, 0x01, 0xd1);       /* add rcx, rdx */
    EMIT(gen, 0x41, 0x0f, 0x10, 0x44, 0x24, 0xe0);
    /* movups xmm0, [r12-32] (value operand, moved) */
    EMIT(gen, 0x0f, 0x11, 0x01);
    /* movups [rcx], xmm0 */
    EMIT(gen, 0x41, 0x0f, 0x10, 0x44, 0x24, 0xf0);
    /* movups xmm0, [r12-16] */
    EMIT(gen, 0x0f, 0x11, 0x41, 0x10);
    /* movups [rcx+16], xmm0 */
    EMIT(gen, 0x48, 0xff, 0x40, 0x08);
    /* inc qword [rax+8] (length) */
    EMIT(gen, 0x49, 0x83, 0xec, 0x20); /* sub r12, 32 */
    next = emit_jmp(gen);
    for (i = 0; i < helper_count; i++) {
        patch_here(gen, helper[i]);
    }
    emit_helper_call(
        gen, (uintptr_t)&freya_jit_op_core_method,
        (uint64_t)method | ((uint64_t)argc << 16) |
            ((uint64_t)writeback << 32) |
            ((uint64_t)freya_jit_read_u16(chunk, offset + 7)
             << 48),
        offset, locals, depth);
    patch_here(gen, next);
    return 1;
}

/* Inline value_or and the is_some/is_none/is_success/
   is_failure tests for an enum receiver. The general
   core-method helper is a finalizer safepoint, so the
   inline form runs only when no finalizer is queued. The
   winning value transfers to the result slot and the loser
   releases in place. A slotted (wider) payload takes the
   specialized stack-top helper, which transfers the
   winning payload or default out of the owned receiver
   instead of retaining a second copy, and generated code
   then drains any finalizer the loser release queued
   before the next instruction. Every other shape - a
   loser whose release would free it or run the collector
   hook on the inline path, a writeback receiver, a queued
   finalizer - takes the general helper with the operands
   intact, keeping the exact semantics and diagnostics.
   Returns 1 when emitted. */
static int emit_core_method_enum_inline(Gen *gen,
                                        const FreyaChunk *chunk,
                                        size_t offset,
                                        size_t locals, long depth) {
    uint16_t method = freya_jit_read_u16(chunk, offset + 1);
    uint16_t argc = freya_jit_read_u16(chunk, offset + 3);
    uint16_t writeback = freya_jit_read_u16(chunk, offset + 5);
    int value_or = method == FREYA_CORE_OPTION_VALUE_OR ||
                   method == FREYA_CORE_RESULT_VALUE_OR;
    int variant_zero = method == FREYA_CORE_OPTION_IS_SOME ||
                       method == FREYA_CORE_RESULT_IS_SUCCESS;
    size_t helper[24];
    size_t helper_count = 0;
    size_t slotted;
    size_t fused_slotted = 0;
    size_t next;
    size_t i;
    if (writeback != 0xFFFFu ||
        (value_or && argc != 2) ||
        (!value_or && !variant_zero &&
         method != FREYA_CORE_OPTION_IS_NONE &&
         method != FREYA_CORE_RESULT_IS_FAILURE) ||
        (!value_or && argc != 1)) {
        return 0;
    }
    EMIT(gen, 0x48, 0x8b, 0x43, 0x38);
    /* mov rax, [rbx+56] (finalizers pointer) */
    EMIT(gen, 0x48, 0x83, 0x38, 0x00);
    /* cmp qword [rax], 0 */
    helper[helper_count++] = emit_jcc(gen, 0x85); /* jne helper */
    if (value_or) {
        size_t use_default;
        size_t done;
        EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xc0, FREYA_TYPE_ENUM);
        /* cmp dword [r12-64], enum (receiver) */
        helper[helper_count++] = emit_jcc(gen, 0x85);
        EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xc4, 0x00);
        /* cmp dword [r12-60], 0 (inline marker) */
        slotted = emit_jcc(gen, 0x84); /* je slotted */
        EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xc4, 0xff);
        /* cmp dword [r12-60], -1 (fused payload marker) */
        fused_slotted = emit_jcc(gen, 0x84); /* je slotted */
        EMIT(gen, 0x49, 0x83, 0x7c, 0x24, 0xd0, 0x00);
        /* cmp qword [r12-48], 0 (variant) */
        use_default = emit_jcc(gen, 0x85); /* jne use_default */
        /* The payload wins and transfers; the default is
           the loser and releases in place. */
        emit_release_easy(gen, -32, -24, 0, helper,
                          &helper_count);
        EMIT(gen, 0x41, 0x8b, 0x44, 0x24, 0xc4);
        /* mov eax, [r12-60] (marker) */
        EMIT(gen, 0x89, 0xc2); /* mov edx, eax (marker) */
        EMIT(gen, 0xff, 0xca); /* dec edx */
        EMIT(gen, 0xc1, 0xea, 0x05);
        /* shr edx, 5 (SHARED form) */
        emit_marker_kind_eax(gen);
        EMIT(gen, 0x49, 0x8b, 0x4c, 0x24, 0xd8);
        /* mov rcx, [r12-40] (payload word) */
        EMIT(gen, 0x41, 0x89, 0x44, 0x24, 0xc0);
        EMIT(gen, 0x41, 0x89, 0x54, 0x24, 0xc4);
        /* mov [r12-60], edx (SHARED form) */
        EMIT(gen, 0x49, 0x89, 0x4c, 0x24, 0xc8);
        EMIT(gen, 0x31, 0xc0); /* xor eax, eax */
        EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xd0);
        EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xd8);
        done = emit_jmp(gen);
        patch_here(gen, use_default);
        /* The default wins and transfers; the payload is
           the loser and releases in place. */
        emit_release_easy(gen, -60, -40, 1, helper,
                          &helper_count);
        EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xe0);
        EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xc0);
        EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xe8);
        EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xc8);
        EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xf0);
        EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xd0);
        EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xf8);
        EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xd8);
        patch_here(gen, done);
        EMIT(gen, 0x49, 0x83, 0xec, 0x20); /* sub r12, 32 */
    } else {
        EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe0, FREYA_TYPE_ENUM);
        /* cmp dword [r12-32], enum (receiver) */
        helper[helper_count++] = emit_jcc(gen, 0x85);
        EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe4, 0x00);
        /* cmp dword [r12-28], 0 (inline marker) */
        slotted = emit_jcc(gen, 0x84); /* je slotted */
        EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe4, 0xff);
        /* cmp dword [r12-28], -1 (fused payload marker) */
        fused_slotted = emit_jcc(gen, 0x84); /* je slotted */
        /* The payload is the loser and releases in place
           before the boolean replaces the receiver. */
        emit_release_easy(gen, -28, -8, 1, helper,
                          &helper_count);
        EMIT(gen, 0x49, 0x83, 0x7c, 0x24, 0xf0, 0x00);
        /* cmp qword [r12-16], 0 (variant) */
        EMIT(gen, 0x0f, variant_zero ? 0x94 : 0x95, 0xc0);
        /* sete/setne al */
        EMIT(gen, 0x0f, 0xb6, 0xc0); /* movzx eax, al */
        EMIT(gen, 0x41, 0xc7, 0x44, 0x24, 0xe0);
        freya_emit_u32(&gen->code, FREYA_TYPE_BOOLEAN);
        EMIT(gen, 0x41, 0xc7, 0x44, 0x24, 0xe4);
        freya_emit_u32(&gen->code, 0);
        EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xe8);
        EMIT(gen, 0x31, 0xc0); /* xor eax, eax */
        EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xf0);
        EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xf8);
    }
    next = emit_jmp(gen);
    patch_here(gen, slotted);
    patch_here(gen, fused_slotted);
    if (value_or) {
        emit_sp_call_none(
            gen, (uintptr_t)&freya_jit_enum_value_or_slotted);
        EMIT(gen, 0x49, 0x83, 0xec, 0x20); /* sub r12, 32 */
    } else {
        emit_sp_call_imm(gen,
                         (uintptr_t)&freya_jit_enum_is_slotted,
                         variant_zero ? 1 : 0);
    }
    {
        /* The loser release may have queued a generator-drop
           finalizer; drain it before the next instruction
           observes the program, exactly as the general
           helper's finish drain would. The operand depth
           after the operation is what the drain syncs. */
        size_t skip_drain;
        EMIT(gen, 0x48, 0x8b, 0x43, 0x38);
        /* mov rax, [rbx+56] (finalizers pointer) */
        EMIT(gen, 0x48, 0x83, 0x38, 0x00);
        /* cmp qword [rax], 0 */
        skip_drain = emit_jcc(gen, 0x84); /* je skip */
        emit_helper_call(gen, (uintptr_t)&freya_jit_op_drain, 0,
                         offset, locals,
                         depth - (value_or ? 1 : 0));
        patch_here(gen, skip_drain);
    }
    {
        size_t slotted_next = emit_jmp(gen);
        for (i = 0; i < helper_count; i++) {
            patch_here(gen, helper[i]);
        }
        emit_helper_call(
            gen, (uintptr_t)&freya_jit_op_core_method,
            (uint64_t)method | ((uint64_t)argc << 16) |
                ((uint64_t)writeback << 32) |
                ((uint64_t)freya_jit_read_u16(chunk, offset + 7)
                 << 48),
            offset, locals, depth);
        patch_here(gen, slotted_next);
    }
    patch_here(gen, next);
    return 1;
}

/* Inline the map get_or select: the probed value at
   [r12-64] wins when it is not the void missing marker,
   and the fallback at [r12-32] releases in place; a void
   probe takes the fallback, which copies down over the
   marker. The general helper is a finalizer safepoint, so
   the inline form runs only when no finalizer is queued,
   and a fallback whose release cannot finish inline takes
   the helper with the operands intact. Returns 1 when
   emitted. */
static int emit_map_get_or_select_inline(Gen *gen, size_t offset,
                                         size_t locals,
                                         long depth) {
    size_t helper[10];
    size_t helper_count = 0;
    size_t use_fallback;
    size_t next;
    size_t i;
    EMIT(gen, 0x48, 0x8b, 0x43, 0x38);
    /* mov rax, [rbx+56] (finalizers pointer) */
    EMIT(gen, 0x48, 0x83, 0x38, 0x00);
    /* cmp qword [rax], 0 */
    helper[helper_count++] = emit_jcc(gen, 0x85); /* jne helper */
    EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xc0, FREYA_TYPE_VOID);
    /* cmp dword [r12-64], void (missing marker) */
    use_fallback = emit_jcc(gen, 0x84); /* je use_fallback */
    emit_release_easy(gen, -32, -24, 0, helper, &helper_count);
    EMIT(gen, 0x49, 0x83, 0xec, 0x20); /* sub r12, 32 */
    next = emit_jmp(gen);
    patch_here(gen, use_fallback);
    EMIT(gen, 0x41, 0x0f, 0x10, 0x44, 0x24, 0xe0);
    /* movups xmm0, [r12-32] (fallback) */
    EMIT(gen, 0x41, 0x0f, 0x11, 0x44, 0x24, 0xc0);
    /* movups [r12-64], xmm0 */
    EMIT(gen, 0x41, 0x0f, 0x10, 0x44, 0x24, 0xf0);
    /* movups xmm0, [r12-16] */
    EMIT(gen, 0x41, 0x0f, 0x11, 0x44, 0x24, 0xd0);
    /* movups [r12-48], xmm0 */
    EMIT(gen, 0x49, 0x83, 0xec, 0x20); /* sub r12, 32 */
    {
        size_t done = emit_jmp(gen);
        for (i = 0; i < helper_count; i++) {
            patch_here(gen, helper[i]);
        }
        emit_helper_call(gen, (uintptr_t)&freya_jit_op_binary,
                         (uint64_t)FREYA_OPCODE_MAP_GET_OR_SELECT,
                         offset, locals, depth);
        patch_here(gen, done);
    }
    patch_here(gen, next);
    return 1;
}

/* The splitmix64 finalizer hash_mix in vm_collection.c
   applies to a flat key hash, on rax, clobbering rcx. */
static void emit_hash_mix_rax(Gen *gen) {
    static const uint64_t multipliers[2] = {
        UINT64_C(0xBF58476D1CE4E5B9),
        UINT64_C(0x94D049BB133111EB)};
    static const uint8_t shifts[3] = {30, 27, 31};
    int i;
    for (i = 0; i < 3; i++) {
        EMIT(gen, 0x48, 0x89, 0xc1); /* mov rcx, rax */
        EMIT(gen, 0x48, 0xc1, 0xe9, shifts[i]);
        /* shr rcx, shift */
        EMIT(gen, 0x48, 0x31, 0xc8); /* xor rax, rcx */
        if (i < 2) {
            EMIT(gen, 0x48, 0xb9); /* movabs rcx, multiplier */
            freya_emit_u64(&gen->code, multipliers[i]);
            EMIT(gen, 0x48, 0x0f, 0xaf, 0xc1);
            /* imul rax, rcx */
        }
    }
}

/* Check that the value at rax rides the option inline word
   exactly as freya_value_enum_inline decides: a single-word
   kind, a SHARED container or dynamic among them. The
   value kind lands in ecx and the SHARED marker offset
   (zero for a bare payload) in edx, which the retain and
   normalize steps preserve for the option store. A wider
   payload branches to the caller's wide list when it
   passes one (the get and get_or result helper), and to
   the general helper otherwise. Clobbers rcx and rdx. */
static void emit_option_payload_check(Gen *gen, size_t *helper,
                                      size_t *helper_count,
                                      size_t *wide,
                                      size_t *wide_count) {
    size_t shared[3];
    size_t shared_kind[3];
    size_t ok;
    size_t i;
    EMIT(gen, 0x8b, 0x08); /* mov ecx, [rax] (kind) */
    EMIT(gen, 0x83, 0xf9, FREYA_TYPE_ARRAY);
    shared[0] = emit_jcc(gen, 0x86); /* jbe shared check */
    EMIT(gen, 0x83, 0xf9, FREYA_TYPE_FUNCTION);
    shared[1] = emit_jcc(gen, 0x84); /* je shared check */
    EMIT(gen, 0x83, 0xf9, FREYA_TYPE_ITERATOR);
    if (wide != NULL) {
        wide[(*wide_count)++] = emit_jcc(gen, 0x82);
    } else {
        helper[(*helper_count)++] = emit_jcc(gen, 0x82);
    }
    /* jb wide/helper (struct, enum, range, tuple) */
    EMIT(gen, 0x83, 0xf9, FREYA_TYPE_PTR);
    shared[2] = emit_jcc(gen, 0x86); /* jbe shared check */
    EMIT(gen, 0x83, 0xf9, FREYA_TYPE_CALLBACK);
    helper[(*helper_count)++] = emit_jcc(gen, 0x85);
    /* jne helper (param, reference, error) */
    for (i = 0; i < 3; i++) {
        patch_here(gen, shared[i]);
    }
    EMIT(gen, 0x31, 0xd2); /* xor edx, edx (bare form) */
    EMIT(gen, 0x83, 0x78, 0x04, 0x01);
    /* cmp dword [rax+4], SHARED */
    ok = emit_jcc(gen, 0x85); /* jne ok */
    EMIT(gen, 0x83, 0xf9, FREYA_TYPE_ARRAY);
    shared_kind[0] = emit_jcc(gen, 0x84);
    EMIT(gen, 0x83, 0xf9, FREYA_TYPE_MAP);
    shared_kind[1] = emit_jcc(gen, 0x84);
    EMIT(gen, 0x83, 0xf9, FREYA_TYPE_SET);
    shared_kind[2] = emit_jcc(gen, 0x84);
    EMIT(gen, 0x83, 0xf9, FREYA_TYPE_DYNAMIC);
    {
        size_t not_shared = emit_jcc(gen, 0x85);
        for (i = 0; i < 3; i++) {
            patch_here(gen, shared_kind[i]);
        }
        EMIT(gen, 0xba); /* mov edx, SHARED offset */
        freya_emit_u32(&gen->code, FREYA_ENUM_INLINE_SHARED);
        patch_here(gen, not_shared);
    }
    patch_here(gen, ok);
}

/* Retain the single-word payload at rax whose kind is in
   ecx, exactly as freya_value_retain does: a scalar or ptr
   retains as a no-op and a heap payload increments its
   count unless the count is immortal. Clobbers rcx. */
static void emit_option_payload_retain(Gen *gen) {
    size_t done[3];
    size_t i;
    EMIT(gen, 0x83, 0xf9, FREYA_TYPE_STRING);
    done[0] = emit_jcc(gen, 0x82); /* jb done (scalar) */
    EMIT(gen, 0x83, 0xf9, FREYA_TYPE_PTR);
    done[1] = emit_jcc(gen, 0x84); /* je done */
    EMIT(gen, 0x48, 0x8b, 0x48, 0x08);
    /* mov rcx, [rax+8] (payload object) */
    EMIT(gen, 0x48, 0x83, 0x39, 0x00); /* cmp qword [rcx], 0 */
    done[2] = emit_jcc(gen, 0x88);     /* js done (immortal) */
    EMIT(gen, 0x48, 0xff, 0x01);       /* inc qword [rcx] */
    for (i = 0; i < 3; i++) {
        patch_here(gen, done[i]);
    }
}

/* Load the payload at rax as the option inline word:
   the kind in eax and the normalized bits in r8, exactly
   as freya_value_enum_inline normalizes them. */
static void emit_option_payload_normalize(Gen *gen) {
    size_t next[3];
    size_t zero_extend[2];
    size_t done[4];
    size_t i;
    EMIT(gen, 0x4c, 0x8b, 0x40, 0x08); /* mov r8, [rax+8] */
    EMIT(gen, 0x8b, 0x00);             /* mov eax, [rax] */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_BOOLEAN);
    next[0] = emit_jcc(gen, 0x85); /* jne next */
    EMIT(gen, 0x4d, 0x85, 0xc0);   /* test r8, r8 */
    EMIT(gen, 0x41, 0x0f, 0x95, 0xc0);
    /* setne r8b */
    EMIT(gen, 0x4d, 0x0f, 0xb6, 0xc0);
    /* movzx r8, r8b */
    done[0] = emit_jmp(gen);
    patch_here(gen, next[0]);
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_I32);
    next[1] = emit_jcc(gen, 0x85); /* jne next */
    EMIT(gen, 0x4d, 0x63, 0xc0);   /* movsxd r8, r8d */
    done[1] = emit_jmp(gen);
    patch_here(gen, next[1]);
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_U32);
    zero_extend[0] = emit_jcc(gen, 0x84); /* je zero_extend */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_CHARACTER);
    zero_extend[1] = emit_jcc(gen, 0x84); /* je zero_extend */
    EMIT(gen, 0x83, 0xf8, FREYA_TYPE_VOID);
    done[2] = emit_jcc(gen, 0x85); /* jne done */
    EMIT(gen, 0x45, 0x31, 0xc0);   /* xor r8d, r8d */
    done[3] = emit_jmp(gen);
    patch_here(gen, zero_extend[0]);
    patch_here(gen, zero_extend[1]);
    EMIT(gen, 0x45, 0x89, 0xc0); /* mov r8d, r8d */
    for (i = 0; i < 4; i++) {
        patch_here(gen, done[i]);
    }
}

/* Store the option result in the receiver slot at
   [r12+result_disp]: the payload kind in eax, its
   normalized bits in r8, the declaration and variant
   baked in, exactly the value option_result builds for a
   single-word payload. Clobbers rax. */
static void emit_option_store(Gen *gen, uintptr_t decl,
                              uint32_t variant, int result_disp) {
    EMIT(gen, 0xff, 0xc0); /* inc eax (payload marker) */
    EMIT(gen, 0x41, 0x89, 0x44, 0x24,
         (uint8_t)(result_disp + 4));
    /* mov [r12+result_disp+4], eax */
    EMIT(gen, 0x41, 0xc7, 0x44, 0x24, (uint8_t)result_disp);
    freya_emit_u32(&gen->code, FREYA_TYPE_ENUM);
    /* mov dword [r12+result_disp], enum */
    freya_jit_emit_mov_rax_imm64(gen, (uint64_t)decl);
    EMIT(gen, 0x49, 0x89, 0x44, 0x24,
         (uint8_t)(result_disp + 8));
    /* mov [r12+result_disp+8], rax (declaration) */
    EMIT(gen, 0x49, 0xc7, 0x44, 0x24,
         (uint8_t)(result_disp + 16));
    freya_emit_u32(&gen->code, variant);
    /* mov qword [r12+result_disp+16], variant */
    EMIT(gen, 0x4d, 0x89, 0x44, 0x24,
         (uint8_t)(result_disp + 24));
    /* mov [r12+result_disp+24], r8 (payload bits) */
}

/* Store a boolean result in the receiver slot at
   [r12+result_disp]. Clobbers rax. */
static void emit_boolean_store(Gen *gen, uint32_t value,
                               int result_disp) {
    EMIT(gen, 0x41, 0xc7, 0x44, 0x24, (uint8_t)result_disp);
    freya_emit_u32(&gen->code, FREYA_TYPE_BOOLEAN);
    EMIT(gen, 0x41, 0xc7, 0x44, 0x24,
         (uint8_t)(result_disp + 4));
    freya_emit_u32(&gen->code, 0);
    EMIT(gen, 0x49, 0xc7, 0x44, 0x24,
         (uint8_t)(result_disp + 8));
    freya_emit_u32(&gen->code, value);
    EMIT(gen, 0x31, 0xc0); /* xor eax, eax */
    EMIT(gen, 0x49, 0x89, 0x44, 0x24,
         (uint8_t)(result_disp + 16));
    EMIT(gen, 0x49, 0x89, 0x44, 0x24,
         (uint8_t)(result_disp + 24));
}

/* Check that a found remove stays clear of the
   compaction trigger collection_maybe_compact applies:
   past the used floor, tombstones after this remove
   must not outnumber the live entries before it.
   Branches to the caller's fallback with the operands
   intact; clobbers rax and rcx. */
static void emit_remove_compact_check(Gen *gen, int result_disp,
                                      size_t *fallback,
                                      size_t *fallback_count) {
    size_t compact_ok;
    EMIT(gen, 0x49, 0x8b, 0x44, 0x24,
         (uint8_t)(result_disp + 8));
    /* mov rax, [r12+result_disp+8] (shell) */
    EMIT(gen, 0x48, 0x8b, 0x48, 0x70);
    /* mov rcx, [rax+112] (counts) */
    EMIT(gen, 0x48, 0x89, 0xc8);       /* mov rax, rcx */
    EMIT(gen, 0x48, 0xc1, 0xe8, 0x20); /* shr rax, 32 */
    EMIT(gen, 0x48, 0x83, 0xf8, 0x40);
    /* cmp rax, 64 (used) */
    compact_ok = emit_jcc(gen, 0x82);
    /* jb compact_ok (below the compaction floor) */
    EMIT(gen, 0x89, 0xc9);       /* mov ecx, ecx (live) */
    EMIT(gen, 0x48, 0x8d, 0x0c, 0x09);
    /* lea rcx, [rcx+rcx] (twice live) */
    EMIT(gen, 0x48, 0x8d, 0x40, 0x02);
    /* lea rax, [rax+2] (used + 2) */
    EMIT(gen, 0x48, 0x39, 0xc8); /* cmp rax, rcx */
    fallback[(*fallback_count)++] = emit_jcc(gen, 0x87);
    /* ja fallback (tombstones would outnumber live
       entries and compact in the helper) */
    patch_here(gen, compact_ok);
}

/* Check that releasing the removed entry key, whose kind
   is in r10d and word in r11, finishes inline: a string
   key must stay alive past both its own decrement and
   the key operand's, which the same string object would
   take together. Branches to the caller's fallback with
   the operands intact. */
static void emit_removed_key_easy_check(Gen *gen, int key_disp,
                                        size_t *fallback,
                                        size_t *fallback_count) {
    size_t removed_ok;
    EMIT(gen, 0x41, 0x83, 0xfa, FREYA_TYPE_STRING);
    /* cmp r10d, string */
    removed_ok = emit_jcc(gen, 0x85); /* jne removed_ok */
    EMIT(gen, 0x49, 0x83, 0x3b, 0x01);
    /* cmp qword [r11], 1 (removed key refcount) */
    fallback[(*fallback_count)++] = emit_jcc(gen, 0x86);
    /* jbe fallback (the removed key would free) */
    EMIT(gen, 0x49, 0x3b, 0x5c, 0x24,
         (uint8_t)(key_disp + 8));
    /* cmp r11, [r12+key_disp+8] (same string object) */
    fallback[(*fallback_count)++] = emit_jcc(gen, 0x84);
    /* je fallback (both releases together could reach
       zero and free, which only the helper does) */
    patch_here(gen, removed_ok);
}

/* Inline the hot collection probe: map get, insert,
   remove, and contains, set add, remove, and contains, and
   the map get_or probe (method -1) run their bucket walk
   in native code instead of one helper call per operation.
   The walk mirrors collection_find_hash and
   collection_insert_hashed in vm_collection.c exactly:
   triangular probing over the packed bucket slots, a
   bucket tombstone stepped over and remembered for
   placement, the stored hash bits compared before the key,
   a flat key hashed inline (a string from its header
   cache or, uncached, through string_bytes_hash's exact
   arithmetic into the cache - the overlapping head and
   tail loads at 16 bytes or fewer, the 16-byte fold loop
   and tail load past them - an integer-payload or u64
   key through the same splitmix64 arithmetic), and a
   candidate key compared by identity, length, and bytes
   for a string (byte loads under 4 bytes, the overlapping
   loads to 16 bytes, then 8-byte chunks under the same
   final overlapping pair) or by payload for an integer
   key.
   A new entry appends at the used end with the counts,
   live length, and bucket slot the C insert writes, in
   insertion order;
   a remove leaves the entry and bucket tombstones the C
   remove leaves, with the compaction trigger checked
   before anything mutates.
 *
   Every shape the inline walk cannot finish with the
   helper's exact semantics branches to the general helper
   with the operands intact, before any mutation: a queued
   finalizer or an active sort comparator (the helper is
   the safepoint and the mutation guard), a key whose hash
   is not flat, a candidate of another kind, a
   mutating receiver that is neither SHARED nor the
   writeback slot's own object at refcount two (the
   copy-on-write clone is the helper's), a release that
   cannot finish inline (a sole-owner key, receiver, or
   removed key frees in the helper, with its collector
   hook, finalizer queue, and pool accounting), an insert
   that must grow, and a remove that must compact. A SHARED
   payload rides the option inline word with its form in
   the marker offset. A wider payload the walk found
   takes a specialized result helper with the entry
   already located instead of the general helper
   re-probing the map: a get or get_or retains the stored
   value and builds the option result for a get, an
   insert releases the key, moves the new value into the
   entry, and wraps the transferred previous value, and
   a remove - its compaction trigger proved clear in
   generated code before the payload check, so the
   helper never compacts - tombstones the entry and
   bucket, releases the removed key, and wraps the
   transferred previous value, each releasing the
   receiver and key operands in the VM's order; a wide
   insert or remove therefore also finishes a sole-owner
   key or removed key release the inline form branches
   away from. Generated code then drains any finalizer
   its allocations or releases queued, as the general
   helper's finish would. The inline form itself allocates nothing and decrements
   only counts that stay positive, so no memory-cap
   recovery can trigger inside it and no operand needs
   cap-root registration, exactly as the array push
   inline form relies on; a capped run stays on the VM.
   Returns 1 when emitted. */
static int emit_collection_probe_inline(
    Gen *gen, const FreyaCompiledProgram *program,
    const FreyaChunk *chunk, size_t offset, size_t locals,
    long depth, int method) {
    uint16_t argc = method < 0
                        ? 2
                        : freya_jit_read_u16(chunk, offset + 3);
    uint16_t writeback =
        method < 0 ? 0xFFFFu
                   : freya_jit_read_u16(chunk, offset + 5);
    uint16_t aux = method < 0
                       ? 0
                       : freya_jit_read_u16(chunk, offset + 7);
    int is_map = method < 0 || method == FREYA_CORE_MAP_GET ||
                 method == FREYA_CORE_MAP_INSERT ||
                 method == FREYA_CORE_MAP_REMOVE ||
                 method == FREYA_CORE_MAP_CONTAINS;
    int mutating = method == FREYA_CORE_MAP_INSERT ||
                   method == FREYA_CORE_MAP_REMOVE ||
                   method == FREYA_CORE_SET_ADD ||
                   method == FREYA_CORE_SET_REMOVE;
    int option_result = method == FREYA_CORE_MAP_GET ||
                        method == FREYA_CORE_MAP_INSERT ||
                        method == FREYA_CORE_MAP_REMOVE;
    uintptr_t decl = 0;
    int result_disp;
    int key_disp;
    int value_disp;
    size_t helper[64];
    size_t helper_count = 0;
    size_t wide[2];
    size_t wide_count = 0;
    size_t found[8];
    size_t found_count = 0;
    size_t cont[16];
    size_t cont_count = 0;
    size_t next[4];
    size_t next_count = 0;
    size_t not_found;
    size_t loop_head;
    size_t i;
    if (method >= 0 &&
        method != FREYA_CORE_MAP_GET &&
        method != FREYA_CORE_MAP_INSERT &&
        method != FREYA_CORE_MAP_REMOVE &&
        method != FREYA_CORE_MAP_CONTAINS &&
        method != FREYA_CORE_SET_ADD &&
        method != FREYA_CORE_SET_REMOVE &&
        method != FREYA_CORE_SET_CONTAINS) {
        return 0;
    }
    if (argc != (method == FREYA_CORE_MAP_INSERT ? 3 : 2) ||
        (mutating && writeback == 0xFFFFu) ||
        (!mutating && writeback != 0xFFFFu)) {
        return 0;
    }
    if (option_result) {
        if (aux >= program->enum_count) {
            return 0;
        }
        decl = (uintptr_t)program->enums[aux];
    }
    result_disp = -(int)argc * 32;
    key_disp = result_disp + 32;
    value_disp = result_disp + 64;
    EMIT(gen, 0x48, 0x8b, 0x43, 0x38);
    /* mov rax, [rbx+56] (finalizers pointer) */
    EMIT(gen, 0x48, 0x83, 0x38, 0x00);
    /* cmp qword [rax], 0 */
    helper[helper_count++] = emit_jcc(gen, 0x85); /* jne helper */
    helper[helper_count++] = emit_sort_guard_active_jcc(gen);
    EMIT(gen, 0x41, 0x83, 0x7c, 0x24, (uint8_t)result_disp,
         is_map ? FREYA_TYPE_MAP : FREYA_TYPE_SET);
    /* cmp dword [r12+result_disp], receiver kind */
    helper[helper_count++] = emit_jcc(gen, 0x85); /* jne helper */
    if (mutating) {
        size_t shared_ok;
        EMIT(gen, 0x49, 0x8d, 0x8e); /* lea rcx, [r14+wb*32] */
        freya_emit_u32(&gen->code, (uint32_t)writeback * 32);
        EMIT(gen, 0x83, 0x39,
             is_map ? FREYA_TYPE_MAP : FREYA_TYPE_SET);
        /* cmp dword [rcx], receiver kind */
        helper[helper_count++] = emit_jcc(gen, 0x85);
        EMIT(gen, 0x41, 0x8b, 0x44, 0x24,
             (uint8_t)(result_disp + 4));
        /* mov eax, [r12+result_disp+4] (form) */
        EMIT(gen, 0x3b, 0x41, 0x04); /* cmp eax, [rcx+4] */
        helper[helper_count++] = emit_jcc(gen, 0x85);
        EMIT(gen, 0x49, 0x8b, 0x44, 0x24,
             (uint8_t)(result_disp + 8));
        /* mov rax, [r12+result_disp+8] (shell) */
        EMIT(gen, 0x48, 0x3b, 0x41, 0x08);
        /* cmp rax, [rcx+8] (same shell) */
        helper[helper_count++] = emit_jcc(gen, 0x85);
        EMIT(gen, 0x41, 0x83, 0x7c, 0x24,
             (uint8_t)(result_disp + 4), 0x01);
        /* cmp dword [r12+result_disp+4], SHARED */
        shared_ok = emit_jcc(gen, 0x84); /* je shared_ok */
        EMIT(gen, 0x48, 0x83, 0x38, 0x02);
        /* cmp qword [rax], 2 (writeback slot and operand) */
        helper[helper_count++] = emit_jcc(gen, 0x85);
        patch_here(gen, shared_ok);
        emit_release_easy_check(gen, result_disp,
                                result_disp + 8, 0, helper,
                                &helper_count);
    } else {
        emit_release_easy_check(gen, result_disp,
                                result_disp + 8, 0, helper,
                                &helper_count);
        emit_release_easy_check(gen, key_disp, key_disp + 8, 0,
                                helper, &helper_count);
    }
    /* The key hash in r11: a string from its header cache,
       an integer-payload or u64 key through hash_flat's
       arithmetic. Every other key takes the helper. */
    {
        size_t string_key;
        size_t int_key[5];
        size_t setup;
        EMIT(gen, 0x41, 0x8b, 0x44, 0x24, (uint8_t)key_disp);
        /* mov eax, [r12+key_disp] (key kind) */
        EMIT(gen, 0x83, 0xf8, FREYA_TYPE_STRING);
        string_key = emit_jcc(gen, 0x84); /* je string_key */
        EMIT(gen, 0x83, 0xf8, FREYA_TYPE_INTEGER);
        int_key[0] = emit_jcc(gen, 0x84);
        EMIT(gen, 0x83, 0xf8, FREYA_TYPE_I32);
        int_key[1] = emit_jcc(gen, 0x84);
        EMIT(gen, 0x83, 0xf8, FREYA_TYPE_U32);
        int_key[2] = emit_jcc(gen, 0x84);
        EMIT(gen, 0x83, 0xf8, FREYA_TYPE_CHARACTER);
        int_key[3] = emit_jcc(gen, 0x84);
        EMIT(gen, 0x83, 0xf8, FREYA_TYPE_U64);
        int_key[4] = emit_jcc(gen, 0x84);
        helper[helper_count++] = emit_jmp(gen);
        patch_here(gen, string_key);
        EMIT(gen, 0x49, 0x8b, 0x44, 0x24,
             (uint8_t)(key_disp + 8));
        /* mov rax, [r12+key_disp+8] (key string) */
        EMIT(gen, 0x4c, 0x8b, 0x58, 0x18);
        /* mov r11, [rax+24] (cached hash) */
        EMIT(gen, 0x4d, 0x85, 0xdb); /* test r11, r11 */
        {
            size_t cached = emit_jcc(gen, 0x85);
            /* jne cached */
            size_t finish[5];
            size_t len8;
            size_t len4;
            size_t len16;
            size_t finish_count = 0;
            /* An uncached string hashes inline with
               string_bytes_hash's exact arithmetic and
               lands in the header cache, unless the string
               is immortal. The key string rides r8 and its
               length r9, both free until the probe layout;
               the fold loop past 16 bytes rides rsi as its
               offset, free for the same reason. */
            EMIT(gen, 0x49, 0x89, 0xc0);
            /* mov r8, rax (key string) */
            EMIT(gen, 0x4d, 0x8b, 0x48, 0x08);
            /* mov r9, [r8+8] (length) */
            EMIT(gen, 0x48, 0xb8); /* movabs rax, hash seed */
            freya_emit_u64(&gen->code,
                           UINT64_C(0xCBF29CE484222325));
            EMIT(gen, 0x48, 0x83, 0xf0, FREYA_TYPE_STRING);
            /* xor rax, string kind */
            emit_hash_mix_rax(gen);
            EMIT(gen, 0x49, 0x89, 0xc3); /* mov r11, rax */
            EMIT(gen, 0x4c, 0x89, 0xc8); /* mov rax, r9 */
            EMIT(gen, 0x48, 0xb9);
            /* movabs rcx, length multiplier */
            freya_emit_u64(&gen->code,
                           UINT64_C(0x9E3779B97F4A7C15));
            EMIT(gen, 0x48, 0x0f, 0xaf, 0xc1);
            /* imul rax, rcx */
            EMIT(gen, 0x49, 0x31, 0xc3); /* xor r11, rax */
            EMIT(gen, 0x49, 0x83, 0xf9, 0x10);
            /* cmp r9, 16 */
            len16 = emit_jcc(gen, 0x87); /* ja len16 */
            EMIT(gen, 0x49, 0x83, 0xf9, 0x08);
            /* cmp r9, 8 */
            len8 = emit_jcc(gen, 0x83); /* jae len8 */
            EMIT(gen, 0x49, 0x83, 0xf9, 0x04);
            /* cmp r9, 4 */
            len4 = emit_jcc(gen, 0x83); /* jae len4 */
            EMIT(gen, 0x4d, 0x85, 0xc9); /* test r9, r9 */
            finish[finish_count++] = emit_jcc(gen, 0x84);
            /* je finish (empty string) */
            EMIT(gen, 0x41, 0x0f, 0xb6, 0x40, 0x20);
            /* movzx eax, byte [r8+32] (first) */
            EMIT(gen, 0x48, 0xc1, 0xe0, 0x10);
            /* shl rax, 16 */
            EMIT(gen, 0x4c, 0x89, 0xc9); /* mov rcx, r9 */
            EMIT(gen, 0x48, 0xd1, 0xe9); /* shr rcx, 1 */
            EMIT(gen, 0x41, 0x0f, 0xb6, 0x4c, 0x08, 0x20);
            /* movzx ecx, byte [r8+rcx+32] (middle) */
            EMIT(gen, 0x48, 0xc1, 0xe1, 0x08);
            /* shl rcx, 8 */
            EMIT(gen, 0x48, 0x09, 0xc8); /* or rax, rcx */
            EMIT(gen, 0x43, 0x0f, 0xb6, 0x4c, 0x08, 0x1f);
            /* movzx ecx, byte [r8+r9+31] (last) */
            EMIT(gen, 0x48, 0x09, 0xc8); /* or rax, rcx */
            EMIT(gen, 0x49, 0x31, 0xc3); /* xor r11, rax */
            finish[finish_count++] = emit_jmp(gen);
            patch_here(gen, len4);
            EMIT(gen, 0x41, 0x8b, 0x40, 0x20);
            /* mov eax, [r8+32] (head) */
            EMIT(gen, 0x48, 0xc1, 0xe0, 0x20);
            /* shl rax, 32 */
            EMIT(gen, 0x43, 0x8b, 0x4c, 0x08, 0x1c);
            /* mov ecx, [r8+r9+28] (tail) */
            EMIT(gen, 0x48, 0x09, 0xc8); /* or rax, rcx */
            EMIT(gen, 0x49, 0x31, 0xc3); /* xor r11, rax */
            finish[finish_count++] = emit_jmp(gen);
            patch_here(gen, len8);
            /* 8 to 16 bytes: the overlapping head and tail
               loads. At exactly 16 the tail load is the
               second word, which is what hash_bytes' fold
               loop folds there, so both spellings land on
               the same hash and the loop below only runs
               past 16. */
            EMIT(gen, 0x4c, 0x89, 0xd8); /* mov rax, r11 */
            EMIT(gen, 0x49, 0x33, 0x40, 0x20);
            /* xor rax, [r8+32] (head) */
            emit_hash_mix_rax(gen);
            EMIT(gen, 0x4b, 0x33, 0x44, 0x08, 0x18);
            /* xor rax, [r8+r9+24] (tail) */
            EMIT(gen, 0x49, 0x89, 0xc3); /* mov r11, rax */
            finish[finish_count++] = emit_jmp(gen);
            patch_here(gen, len16);
            {
                /* Past 16 bytes, hash_bytes' fold loop
                   exactly: mix the accumulator with each
                   16-byte step's first word, fold the
                   second word in plain, and fold the
                   overlapping tail word when a remainder
                   is left. Every load stays inside
                   data[0..length). */
                size_t loop_head_hash;
                size_t tail_check;
                size_t tail_done;
                EMIT(gen, 0x31, 0xf6); /* xor esi, esi */
                loop_head_hash = gen->code.count;
                EMIT(gen, 0x48, 0x8d, 0x46, 0x10);
                /* lea rax, [rsi+16] */
                EMIT(gen, 0x4c, 0x39, 0xc8);
                /* cmp rax, r9 */
                tail_check = emit_jcc(gen, 0x87);
                /* ja tail_check */
                EMIT(gen, 0x4c, 0x89, 0xd8);
                /* mov rax, r11 */
                EMIT(gen, 0x49, 0x33, 0x44, 0x30, 0x20);
                /* xor rax, [r8+rsi+32] */
                emit_hash_mix_rax(gen);
                EMIT(gen, 0x49, 0x33, 0x44, 0x30, 0x28);
                /* xor rax, [r8+rsi+40] */
                EMIT(gen, 0x49, 0x89, 0xc3);
                /* mov r11, rax */
                EMIT(gen, 0x48, 0x83, 0xc6, 0x10);
                /* add rsi, 16 */
                {
                    size_t back = emit_jmp(gen);
                    freya_emit_patch_rel32(
                        &gen->code, back, loop_head_hash);
                }
                patch_here(gen, tail_check);
                EMIT(gen, 0x4c, 0x39, 0xce);
                /* cmp rsi, r9 */
                tail_done = emit_jcc(gen, 0x83);
                /* jae finish (no remainder) */
                EMIT(gen, 0x4b, 0x8b, 0x44, 0x08, 0x18);
                /* mov rax, [r8+r9+24] (tail) */
                EMIT(gen, 0x49, 0x31, 0xc3);
                /* xor r11, rax */
                patch_here(gen, tail_done);
            }
            finish[finish_count++] = emit_jmp(gen);
            {
                size_t f;
                for (f = 0; f < finish_count; f++) {
                    patch_here(gen, finish[f]);
                }
            }
            EMIT(gen, 0x4c, 0x89, 0xd8); /* mov rax, r11 */
            emit_hash_mix_rax(gen);
            EMIT(gen, 0x49, 0x89, 0xc3); /* mov r11, rax */
            EMIT(gen, 0x49, 0x83, 0x38, 0x00);
            /* cmp qword [r8], 0 (refcount) */
            {
                size_t immortal = emit_jcc(gen, 0x88);
                /* js immortal (never write the cache) */
                EMIT(gen, 0x4d, 0x89, 0x58, 0x18);
                /* mov [r8+24], r11 (cache the hash) */
                patch_here(gen, immortal);
            }
            patch_here(gen, cached);
        }
        setup = emit_jmp(gen);
        for (i = 0; i < 5; i++) {
            patch_here(gen, int_key[i]);
        }
        EMIT(gen, 0x48, 0xb9); /* movabs rcx, hash seed */
        freya_emit_u64(&gen->code,
                       UINT64_C(0xCBF29CE484222325));
        EMIT(gen, 0x48, 0x31, 0xc1); /* xor rcx, rax (kind) */
        EMIT(gen, 0x48, 0x89, 0xc8); /* mov rax, rcx */
        emit_hash_mix_rax(gen);
        EMIT(gen, 0x49, 0x33, 0x44, 0x24,
             (uint8_t)(key_disp + 8));
        /* xor rax, [r12+key_disp+8] (payload) */
        emit_hash_mix_rax(gen);
        EMIT(gen, 0x49, 0x89, 0xc3); /* mov r11, rax (hash) */
        patch_here(gen, setup);
    }
    /* The probe layout: entries in r9, buckets in r10, the
       bucket index in rdx, the triangular step in rsi, and
       the remembered tombstone bucket in r8. The shell
       header slots sit at items offsets 40 (backing), 72
       (shape), and 104 (counts), payloads 8 bytes in. */
    EMIT(gen, 0x49, 0x8b, 0x44, 0x24,
         (uint8_t)(result_disp + 8));
    /* mov rax, [r12+result_disp+8] (shell) */
    EMIT(gen, 0x48, 0x8b, 0x48, 0x50);
    /* mov rcx, [rax+80] (shape) */
    EMIT(gen, 0x49, 0x89, 0xca);       /* mov r10, rcx */
    EMIT(gen, 0x49, 0xc1, 0xea, 0x20); /* shr r10, 32 */
    EMIT(gen, 0x49, 0xc1, 0xe2, 0x05);
    /* shl r10, 5 (entries capacity bytes) */
    EMIT(gen, 0x83, 0x78, 0x28, 0x00);
    /* cmp dword [rax+40], void (inline regions) */
    {
        size_t inline_entries = emit_jcc(gen, 0x84);
        size_t entries_done;
        EMIT(gen, 0x48, 0x8b, 0x48, 0x30);
        /* mov rcx, [rax+48] (backing array) */
        EMIT(gen, 0x4c, 0x8d, 0x49, 0x28);
        /* lea r9, [rcx+40] (backing items) */
        entries_done = emit_jmp(gen);
        patch_here(gen, inline_entries);
        EMIT(gen, 0x4c, 0x8d, 0x88);
        freya_emit_u32(&gen->code, 136);
        /* lea r9, [rax+136] (inline entries) */
        patch_here(gen, entries_done);
    }
    EMIT(gen, 0x4d, 0x01, 0xca); /* add r10, r9 (buckets) */
    EMIT(gen, 0x4c, 0x89, 0xda); /* mov rdx, r11 (hash) */
    EMIT(gen, 0x8b, 0x48, 0x50);
    /* mov ecx, [rax+80] (bucket count) */
    EMIT(gen, 0x48, 0xff, 0xc9); /* dec rcx (mask) */
    EMIT(gen, 0x48, 0x21, 0xca); /* and rdx, rcx */
    EMIT(gen, 0x45, 0x89, 0xdb); /* mov r11d, r11d (hash bits) */
    EMIT(gen, 0xbe, 0x01, 0x00, 0x00, 0x00);
    /* mov esi, 1 (step) */
    EMIT(gen, 0x49, 0xc7, 0xc0, 0xff, 0xff, 0xff, 0xff);
    /* mov r8, -1 (no tombstone remembered) */
    loop_head = gen->code.count;
    EMIT(gen, 0x49, 0x8b, 0x04, 0xd2);
    /* mov rax, [r10+rdx*8] (bucket slot) */
    EMIT(gen, 0x48, 0x85, 0xc0); /* test rax, rax */
    not_found = emit_jcc(gen, 0x84); /* je not_found */
    EMIT(gen, 0x85, 0xc0);           /* test eax, eax */
    {
        size_t tombstone = emit_jcc(gen, 0x84);
        size_t string_eq;
        EMIT(gen, 0x50);                   /* push rax */
        EMIT(gen, 0x48, 0xc1, 0xe8, 0x20); /* shr rax, 32 */
        EMIT(gen, 0x4c, 0x39, 0xd8); /* cmp rax, r11 */
        EMIT(gen, 0x58);             /* pop rax */
        cont[cont_count++] = emit_jcc(gen, 0x85);
        /* jne continue (hash bits differ) */
        EMIT(gen, 0x89, 0xc0);       /* mov eax, eax */
        EMIT(gen, 0x48, 0xff, 0xc8); /* dec rax (position) */
        EMIT(gen, 0x48, 0xc1, 0xe0, is_map ? 6 : 5);
        /* shl rax, stride shift */
        EMIT(gen, 0x4c, 0x01, 0xc8); /* add rax, r9 (entry) */
        EMIT(gen, 0x8b, 0x08);       /* mov ecx, [rax] */
        EMIT(gen, 0x41, 0x3b, 0x4c, 0x24, (uint8_t)key_disp);
        /* cmp ecx, [r12+key_disp] (entry kind) */
        helper[helper_count++] = emit_jcc(gen, 0x85);
        /* jne helper (another kind may still compare equal
           through a reference; the helper judges it) */
        EMIT(gen, 0x83, 0xf9, FREYA_TYPE_STRING);
        string_eq = emit_jcc(gen, 0x84); /* je string_eq */
        EMIT(gen, 0x48, 0x8b, 0x48, 0x08);
        /* mov rcx, [rax+8] (entry payload) */
        EMIT(gen, 0x49, 0x3b, 0x4c, 0x24,
             (uint8_t)(key_disp + 8));
        /* cmp rcx, [r12+key_disp+8] (key payload) */
        cont[cont_count++] = emit_jcc(gen, 0x85);
        /* jne continue */
        found[found_count++] = emit_jmp(gen);
        patch_here(gen, tombstone);
        EMIT(gen, 0x49, 0x83, 0xf8, 0xff);
        /* cmp r8, -1 */
        cont[cont_count++] = emit_jcc(gen, 0x85);
        /* jne continue (tombstone already remembered) */
        EMIT(gen, 0x49, 0x89, 0xd0); /* mov r8, rdx */
        cont[cont_count++] = emit_jmp(gen);
        patch_here(gen, string_eq);
        /* String candidate: identity, then length, then the
           bytes - byte loads under 4 bytes, the overlapping
           head and tail loads string_bytes_equal makes for
           4 to 16 bytes, and past 16 the chunk loop below
           under the same final overlapping pair. The entry
           pointer and the remembered tombstone ride the
           stack while rax,
           rcx, and r8 compare; every exit restores them
           before branching, so the helper still sees the
           operands and a balanced stack. */
        EMIT(gen, 0x50);       /* push rax (entry) */
        EMIT(gen, 0x41, 0x50); /* push r8 (tombstone) */
        EMIT(gen, 0x48, 0x8b, 0x40, 0x08);
        /* mov rax, [rax+8] (entry string) */
        EMIT(gen, 0x49, 0x8b, 0x4c, 0x24,
             (uint8_t)(key_disp + 8));
        /* mov rcx, [r12+key_disp+8] (key string) */
        EMIT(gen, 0x48, 0x39, 0xc8); /* cmp rax, rcx */
        {
            size_t found2[2];
            size_t cont2;
            size_t long_eq;
            size_t cont2_target;
            size_t found2_target;
            size_t eq8;
            size_t cont3[2];
            size_t found3;
            found2[0] = emit_jcc(gen, 0x84); /* je found2 */
            EMIT(gen, 0x4c, 0x8b, 0x40, 0x08);
            /* mov r8, [rax+8] (entry length) */
            EMIT(gen, 0x4c, 0x3b, 0x41, 0x08);
            /* cmp r8, [rcx+8] (key length) */
            cont2 = emit_jcc(gen, 0x85); /* jne cont2 */
            EMIT(gen, 0x49, 0x83, 0xf8, 0x10);
            /* cmp r8, 16 */
            long_eq = emit_jcc(gen, 0x87);
            /* ja long_eq (chunked byte compare below) */
            EMIT(gen, 0x49, 0x83, 0xf8, 0x08);
            /* cmp r8, 8 */
            eq8 = emit_jcc(gen, 0x83); /* jae eq8 */
            EMIT(gen, 0x49, 0x83, 0xf8, 0x04);
            /* cmp r8, 4 */
            {
                size_t short_eq = emit_jcc(gen, 0x82);
                /* jb short_eq (under 4 bytes compare by
                   byte loads below) */
                EMIT(gen, 0x50); /* push rax (entry string) */
                EMIT(gen, 0x8b, 0x40, 0x20);
                /* mov eax, [rax+32] (head) */
                EMIT(gen, 0x3b, 0x41, 0x20);
                /* cmp eax, [rcx+32] */
                cont3[0] = emit_jcc(gen, 0x85); /* jne cont3 */
                EMIT(gen, 0x48, 0x8b, 0x04, 0x24);
                /* mov rax, [rsp] (entry string) */
                EMIT(gen, 0x42, 0x8b, 0x44, 0x00, 0x1c);
                /* mov eax, [rax+r8+28] (tail) */
                EMIT(gen, 0x42, 0x3b, 0x44, 0x01, 0x1c);
                /* cmp eax, [rcx+r8+28] */
                cont3[1] = emit_jcc(gen, 0x85); /* jne cont3 */
                found3 = emit_jmp(gen);
                patch_here(gen, short_eq);
                /* Under 4 bytes at equal length: the first
                   byte, the last byte past one, and the
                   middle byte at three compare every byte
                   with no load leaving the string, where an
                   overlapping word load would read past
                   the end. The exits restore the tombstone
                   and entry exactly as the found2 and cont2
                   cleanups below do. */
                {
                    size_t short_found[3];
                    size_t short_cont[3];
                    size_t short_i;
                    /* The byte loads land in eax, so the
                       entry string rides the stack and
                       reloads before each load past the
                       first, as in the 4-to-7 path. */
                    EMIT(gen, 0x50); /* push rax (entry string) */
                    EMIT(gen, 0x4d, 0x85, 0xc0);
                    /* test r8, r8 */
                    short_found[0] = emit_jcc(gen, 0x84);
                    /* je short_found (empty) */
                    EMIT(gen, 0x0f, 0xb6, 0x40, 0x20);
                    /* movzx eax, byte [rax+32] */
                    EMIT(gen, 0x3a, 0x41, 0x20);
                    /* cmp al, [rcx+32] */
                    short_cont[0] = emit_jcc(gen, 0x85);
                    /* jne short_cont */
                    EMIT(gen, 0x49, 0x83, 0xf8, 0x02);
                    /* cmp r8, 2 */
                    short_found[1] = emit_jcc(gen, 0x82);
                    /* jb short_found (one byte) */
                    EMIT(gen, 0x48, 0x8b, 0x04, 0x24);
                    /* mov rax, [rsp] (entry string) */
                    EMIT(gen, 0x42, 0x0f, 0xb6, 0x44, 0x00,
                         0x1f);
                    /* movzx eax, byte [rax+r8+31] */
                    EMIT(gen, 0x42, 0x3a, 0x44, 0x01, 0x1f);
                    /* cmp al, [rcx+r8+31] */
                    short_cont[1] = emit_jcc(gen, 0x85);
                    /* jne short_cont */
                    EMIT(gen, 0x49, 0x83, 0xf8, 0x03);
                    /* cmp r8, 3 */
                    short_found[2] = emit_jcc(gen, 0x82);
                    /* jb short_found (two bytes) */
                    EMIT(gen, 0x48, 0x8b, 0x04, 0x24);
                    /* mov rax, [rsp] (entry string) */
                    EMIT(gen, 0x0f, 0xb6, 0x40, 0x21);
                    /* movzx eax, byte [rax+33] */
                    EMIT(gen, 0x3a, 0x41, 0x21);
                    /* cmp al, [rcx+33] */
                    short_cont[2] = emit_jcc(gen, 0x85);
                    /* jne short_cont */
                    for (short_i = 0; short_i < 3; short_i++) {
                        patch_here(gen, short_found[short_i]);
                    }
                    EMIT(gen, 0x48, 0x83, 0xc4, 0x08);
                    /* add rsp, 8 (drop entry string) */
                    EMIT(gen, 0x41, 0x58); /* pop r8 */
                    EMIT(gen, 0x58);       /* pop rax */
                    found[found_count++] = emit_jmp(gen);
                    for (short_i = 0; short_i < 3; short_i++) {
                        patch_here(gen, short_cont[short_i]);
                    }
                    EMIT(gen, 0x48, 0x83, 0xc4, 0x08);
                    EMIT(gen, 0x41, 0x58); /* pop r8 */
                    EMIT(gen, 0x58);       /* pop rax */
                    cont[cont_count++] = emit_jmp(gen);
                }
            }
            patch_here(gen, eq8);
            EMIT(gen, 0x50); /* push rax (entry string) */
            EMIT(gen, 0x48, 0x8b, 0x40, 0x20);
            /* mov rax, [rax+32] (head) */
            EMIT(gen, 0x48, 0x3b, 0x41, 0x20);
            /* cmp rax, [rcx+32] */
            {
                size_t cont3b = emit_jcc(gen, 0x85);
                size_t found3b;
                EMIT(gen, 0x48, 0x8b, 0x04, 0x24);
                /* mov rax, [rsp] (entry string) */
                EMIT(gen, 0x4a, 0x8b, 0x44, 0x00, 0x18);
                /* mov rax, [rax+r8+24] (tail) */
                EMIT(gen, 0x4a, 0x3b, 0x44, 0x01, 0x18);
                /* cmp rax, [rcx+r8+24] */
                {
                    size_t cont3c = emit_jcc(gen, 0x85);
                    found3b = emit_jmp(gen);
                    patch_here(gen, cont3b);
                    patch_here(gen, cont3c);
                }
                /* cont3: drop the entry string, restore the
                   tombstone and entry, and continue. */
                EMIT(gen, 0x48, 0x83, 0xc4, 0x08);
                /* add rsp, 8 */
                EMIT(gen, 0x41, 0x58); /* pop r8 */
                EMIT(gen, 0x58);       /* pop rax */
                cont[cont_count++] = emit_jmp(gen);
                patch_here(gen, cont3[0]);
                patch_here(gen, cont3[1]);
                EMIT(gen, 0x48, 0x83, 0xc4, 0x08);
                EMIT(gen, 0x41, 0x58);
                EMIT(gen, 0x58);
                cont[cont_count++] = emit_jmp(gen);
                patch_here(gen, found3);
                patch_here(gen, found3b);
                EMIT(gen, 0x48, 0x83, 0xc4, 0x08);
                found2_target = gen->code.count;
                patch_here(gen, found2[0]);
                EMIT(gen, 0x41, 0x58); /* pop r8 */
                EMIT(gen, 0x58);       /* pop rax (entry) */
                found[found_count++] = emit_jmp(gen);
                cont2_target = gen->code.count;
                patch_here(gen, cont2);
                EMIT(gen, 0x41, 0x58);
                EMIT(gen, 0x58);
                cont[cont_count++] = emit_jmp(gen);
                patch_here(gen, long_eq);
                {
                    /* Past 16 bytes: 8-byte chunks while
                       more than 16 remain, then the same
                       overlapping head and tail pair the
                       8-to-16 path makes over the last 9
                       to 16 bytes, so every byte compares
                       and no load leaves the string. The
                       entry and key pointers advance in
                       rax and rcx and the remaining length
                       counts down in r8; the entry pointer
                       rides the stack across each load,
                       and every exit lands on the cont2 or
                       found2 cleanup above with the stack
                       as those paths left it. */
                    size_t loop_head_eq = gen->code.count;
                    size_t final_pair;
                    size_t back;
                    EMIT(gen, 0x49, 0x83, 0xf8, 0x10);
                    /* cmp r8, 16 */
                    final_pair = emit_jcc(gen, 0x86);
                    /* jbe final_pair */
                    EMIT(gen, 0x50); /* push rax */
                    EMIT(gen, 0x48, 0x8b, 0x40, 0x20);
                    /* mov rax, [rax+32] (chunk) */
                    EMIT(gen, 0x48, 0x3b, 0x41, 0x20);
                    /* cmp rax, [rcx+32] */
                    EMIT(gen, 0x58); /* pop rax */
                    freya_emit_patch_rel32(
                        &gen->code, emit_jcc(gen, 0x85),
                        cont2_target);
                    /* jne cont2 */
                    EMIT(gen, 0x48, 0x83, 0xc0, 0x08);
                    /* add rax, 8 */
                    EMIT(gen, 0x48, 0x83, 0xc1, 0x08);
                    /* add rcx, 8 */
                    EMIT(gen, 0x49, 0x83, 0xe8, 0x08);
                    /* sub r8, 8 */
                    back = emit_jmp(gen);
                    freya_emit_patch_rel32(
                        &gen->code, back, loop_head_eq);
                    patch_here(gen, final_pair);
                    EMIT(gen, 0x50); /* push rax */
                    EMIT(gen, 0x48, 0x8b, 0x40, 0x20);
                    /* mov rax, [rax+32] (head) */
                    EMIT(gen, 0x48, 0x3b, 0x41, 0x20);
                    /* cmp rax, [rcx+32] */
                    EMIT(gen, 0x58); /* pop rax */
                    freya_emit_patch_rel32(
                        &gen->code, emit_jcc(gen, 0x85),
                        cont2_target);
                    /* jne cont2 */
                    EMIT(gen, 0x50); /* push rax */
                    EMIT(gen, 0x4a, 0x8b, 0x44, 0x00, 0x18);
                    /* mov rax, [rax+r8+24] (tail) */
                    EMIT(gen, 0x4a, 0x3b, 0x44, 0x01, 0x18);
                    /* cmp rax, [rcx+r8+24] */
                    EMIT(gen, 0x58); /* pop rax */
                    freya_emit_patch_rel32(
                        &gen->code, emit_jcc(gen, 0x85),
                        cont2_target);
                    /* jne cont2 */
                    freya_emit_patch_rel32(
                        &gen->code, emit_jmp(gen),
                        found2_target);
                    /* jmp found2 */
                }
            }
        }
    }
    for (i = 0; i < cont_count; i++) {
        patch_here(gen, cont[i]);
    }
    EMIT(gen, 0x48, 0x01, 0xf2); /* add rdx, rsi (step) */
    EMIT(gen, 0x49, 0x8b, 0x4c, 0x24,
         (uint8_t)(result_disp + 8));
    /* mov rcx, [r12+result_disp+8] (shell) */
    EMIT(gen, 0x8b, 0x49, 0x50);
    /* mov ecx, [rcx+80] (bucket count) */
    EMIT(gen, 0x48, 0xff, 0xc9); /* dec rcx (mask) */
    EMIT(gen, 0x48, 0x21, 0xca); /* and rdx, rcx */
    EMIT(gen, 0x48, 0xff, 0xc6); /* inc rsi (step) */
    {
        size_t back = emit_jmp(gen);
        freya_emit_patch_rel32(&gen->code, back, loop_head);
    }
    patch_here(gen, not_found);
    if (method == FREYA_CORE_MAP_INSERT ||
        method == FREYA_CORE_SET_ADD) {
        size_t backed_length;
        size_t length_done;
        EMIT(gen, 0x49, 0x83, 0xf8, 0xff);
        /* cmp r8, -1 */
        EMIT(gen, 0x49, 0x0f, 0x45, 0xd0);
        /* cmovne rdx, r8 (placement bucket) */
        EMIT(gen, 0x49, 0x8b, 0x44, 0x24,
             (uint8_t)(result_disp + 8));
        /* mov rax, [r12+result_disp+8] (shell) */
        EMIT(gen, 0x48, 0x8b, 0x48, 0x70);
        /* mov rcx, [rax+112] (counts) */
        EMIT(gen, 0x48, 0x89, 0xce);       /* mov rsi, rcx */
        EMIT(gen, 0x48, 0xc1, 0xee, 0x20); /* shr rsi, 32 */
        EMIT(gen, 0x89, 0xc9); /* mov ecx, ecx (live) */
        EMIT(gen, 0x51);       /* push rcx (live) */
        EMIT(gen, 0x48, 0x89, 0xf1); /* mov rcx, rsi */
        EMIT(gen, 0x48, 0xff, 0xc1); /* inc rcx (used + 1) */
        EMIT(gen, 0x48, 0x6b, 0xc9, 0x0a);
        /* imul rcx, rcx, 10 */
        EMIT(gen, 0x8b, 0x40, 0x50);
        /* mov eax, [rax+80] (bucket count) */
        EMIT(gen, 0x48, 0x6b, 0xc0, 0x07);
        /* imul rax, rax, 7 */
        EMIT(gen, 0x48, 0x39, 0xc1); /* cmp rcx, rax */
        EMIT(gen, 0x59);             /* pop rcx (live) */
        helper[helper_count++] = emit_jcc(gen, 0x87);
        /* ja helper (growth rehashes in the helper) */
        EMIT(gen, 0x49, 0x8b, 0x44, 0x24,
             (uint8_t)(result_disp + 8));
        EMIT(gen, 0x8b, 0x40, 0x54);
        /* mov eax, [rax+84] (entries capacity) */
        if (is_map) {
            EMIT(gen, 0x51);             /* push rcx */
            EMIT(gen, 0x48, 0x89, 0xf1); /* mov rcx, rsi */
            EMIT(gen, 0x48, 0xd1, 0xe1); /* shl rcx, 1 */
            EMIT(gen, 0x48, 0x39, 0xc1); /* cmp rcx, rax */
            EMIT(gen, 0x59);             /* pop rcx */
        } else {
            EMIT(gen, 0x48, 0x39, 0xc6); /* cmp rsi, rax */
        }
        helper[helper_count++] = emit_jcc(gen, 0x83);
        /* jae helper (entries region must grow) */
        EMIT(gen, 0x48, 0x89, 0xf0); /* mov rax, rsi (used) */
        EMIT(gen, 0x48, 0xc1, 0xe0, is_map ? 6 : 5);
        EMIT(gen, 0x4c, 0x01, 0xc8); /* add rax, r9 (append) */
        EMIT(gen, 0x41, 0x0f, 0x10, 0x44, 0x24,
             (uint8_t)key_disp);
        /* movups xmm0, [r12+key_disp] (key) */
        EMIT(gen, 0x0f, 0x11, 0x00); /* movups [rax], xmm0 */
        EMIT(gen, 0x41, 0x0f, 0x10, 0x44, 0x24,
             (uint8_t)(key_disp + 16));
        EMIT(gen, 0x0f, 0x11, 0x40, 0x10);
        /* movups [rax+16], xmm0 */
        if (is_map) {
            EMIT(gen, 0x41, 0x0f, 0x10, 0x44, 0x24,
                 (uint8_t)value_disp);
            /* movups xmm0, [r12+value_disp] (value) */
            EMIT(gen, 0x0f, 0x11, 0x40, 0x20);
            /* movups [rax+32], xmm0 */
            EMIT(gen, 0x41, 0x0f, 0x10, 0x44, 0x24,
                 (uint8_t)(value_disp + 16));
            EMIT(gen, 0x0f, 0x11, 0x40, 0x30);
            /* movups [rax+48], xmm0 */
        }
        EMIT(gen, 0x48, 0xff, 0xc6); /* inc rsi (used + 1) */
        EMIT(gen, 0x48, 0x89, 0xf0); /* mov rax, rsi */
        EMIT(gen, 0x48, 0xc1, 0xe0, 0x20); /* shl rax, 32 */
        EMIT(gen, 0xff, 0xc1);             /* inc ecx (live) */
        EMIT(gen, 0x48, 0x09, 0xc8);       /* or rax, rcx */
        EMIT(gen, 0x49, 0x8b, 0x4c, 0x24,
             (uint8_t)(result_disp + 8));
        /* mov rcx, [r12+result_disp+8] (shell) */
        EMIT(gen, 0x48, 0x89, 0x41, 0x70);
        /* mov [rcx+112], rax (counts) */
        EMIT(gen, 0x83, 0x79, 0x28, 0x00);
        /* cmp dword [rcx+40], void (inline regions) */
        backed_length = emit_jcc(gen, 0x85); /* jne backed */
        if (is_map) {
            EMIT(gen, 0x48, 0x8d, 0x44, 0x36, 0x03);
            /* lea rax, [rsi+rsi+3] (shell length) */
        } else {
            EMIT(gen, 0x48, 0x8d, 0x46, 0x03);
            /* lea rax, [rsi+3] (shell length) */
        }
        EMIT(gen, 0x48, 0x89, 0x41, 0x08);
        /* mov [rcx+8], rax (length) */
        length_done = emit_jmp(gen);
        patch_here(gen, backed_length);
        EMIT(gen, 0x48, 0x8b, 0x41, 0x30);
        /* mov rax, [rcx+48] (backing array) */
        if (is_map) {
            EMIT(gen, 0x48, 0x8d, 0x0c, 0x36);
            /* lea rcx, [rsi+rsi] (backing length) */
        } else {
            EMIT(gen, 0x48, 0x89, 0xf1);
            /* mov rcx, rsi (backing length) */
        }
        EMIT(gen, 0x48, 0x89, 0x48, 0x08);
        /* mov [rax+8], rcx (length) */
        patch_here(gen, length_done);
        EMIT(gen, 0x4c, 0x89, 0xd8);       /* mov rax, r11 */
        EMIT(gen, 0x48, 0xc1, 0xe0, 0x20); /* shl rax, 32 */
        EMIT(gen, 0x48, 0x8d, 0x04, 0x30);
        /* lea rax, [rax+rsi] (packed bucket slot) */
        EMIT(gen, 0x49, 0x89, 0x04, 0xd2);
        /* mov [r10+rdx*8], rax */
        emit_release_easy_dec(gen, result_disp,
                              result_disp + 8, 0);
        if (is_map) {
            EMIT(gen, 0x31, 0xc0);       /* xor eax, eax */
            EMIT(gen, 0x45, 0x31, 0xc0); /* xor r8d, r8d */
            emit_option_store(gen, decl, 1, result_disp);
        } else {
            emit_boolean_store(gen, 1, result_disp);
        }
    } else if (method == FREYA_CORE_MAP_REMOVE ||
               method == FREYA_CORE_SET_REMOVE) {
        emit_release_easy_dec(gen, key_disp, key_disp + 8, 0);
        emit_release_easy_dec(gen, result_disp,
                              result_disp + 8, 0);
        if (is_map) {
            EMIT(gen, 0x31, 0xc0);
            EMIT(gen, 0x45, 0x31, 0xc0);
            emit_option_store(gen, decl, 1, result_disp);
        } else {
            emit_boolean_store(gen, 0, result_disp);
        }
    } else {
        emit_release_easy_dec(gen, result_disp,
                              result_disp + 8, 0);
        emit_release_easy_dec(gen, key_disp, key_disp + 8, 0);
        if (method == FREYA_CORE_MAP_GET) {
            EMIT(gen, 0x31, 0xc0);
            EMIT(gen, 0x45, 0x31, 0xc0);
            emit_option_store(gen, decl, 1, result_disp);
        } else if (method < 0) {
            EMIT(gen, 0x31, 0xc0); /* xor eax, eax (void) */
            EMIT(gen, 0x49, 0x89, 0x44, 0x24,
                 (uint8_t)result_disp);
            EMIT(gen, 0x49, 0x89, 0x44, 0x24,
                 (uint8_t)(result_disp + 8));
            EMIT(gen, 0x49, 0x89, 0x44, 0x24,
                 (uint8_t)(result_disp + 16));
            EMIT(gen, 0x49, 0x89, 0x44, 0x24,
                 (uint8_t)(result_disp + 24));
        } else {
            emit_boolean_store(gen, 0, result_disp);
        }
    }
    EMIT(gen, 0x49, 0x83, 0xec, (uint8_t)(argc * 32 - 32));
    /* sub r12, operands - result */
    next[next_count++] = emit_jmp(gen);
    for (i = 0; i < found_count; i++) {
        patch_here(gen, found[i]);
    }
    if (method == FREYA_CORE_MAP_GET || method < 0) {
        EMIT(gen, 0x49, 0x89, 0xc0); /* mov r8, rax (entry) */
        EMIT(gen, 0x49, 0x8d, 0x40, 0x20);
        /* lea rax, [r8+32] (stored value) */
        emit_option_payload_check(gen, helper, &helper_count,
                                  wide, &wide_count);
        emit_option_payload_retain(gen);
        if (method == FREYA_CORE_MAP_GET) {
            emit_option_payload_normalize(gen);
            EMIT(gen, 0x01, 0xd0);
            /* add eax, edx (kind plus SHARED offset) */
            EMIT(gen, 0x89, 0xc2); /* mov edx, eax */
        }
        emit_release_easy_dec(gen, result_disp,
                              result_disp + 8, 0);
        emit_release_easy_dec(gen, key_disp, key_disp + 8, 0);
        if (method == FREYA_CORE_MAP_GET) {
            EMIT(gen, 0x89, 0xd0); /* mov eax, edx */
            emit_option_store(gen, decl, 0, result_disp);
        } else {
            EMIT(gen, 0x41, 0x0f, 0x10, 0x40, 0x20);
            /* movups xmm0, [r8+32] (stored value) */
            EMIT(gen, 0x41, 0x0f, 0x11, 0x44, 0x24,
                 (uint8_t)result_disp);
            EMIT(gen, 0x41, 0x0f, 0x10, 0x40, 0x30);
            EMIT(gen, 0x41, 0x0f, 0x11, 0x44, 0x24,
                 (uint8_t)(result_disp + 16));
        }
    } else if (method == FREYA_CORE_MAP_CONTAINS ||
               method == FREYA_CORE_SET_CONTAINS) {
        emit_release_easy_dec(gen, result_disp,
                              result_disp + 8, 0);
        emit_release_easy_dec(gen, key_disp, key_disp + 8, 0);
        emit_boolean_store(gen, 1, result_disp);
    } else if (method == FREYA_CORE_MAP_INSERT) {
        EMIT(gen, 0x48, 0x89, 0xc6); /* mov rsi, rax (entry) */
        EMIT(gen, 0x48, 0x8d, 0x46, 0x20);
        /* lea rax, [rsi+32] (previous value) */
        emit_option_payload_check(gen, helper, &helper_count,
                                  wide, &wide_count);
        emit_option_payload_normalize(gen);
        EMIT(gen, 0x01, 0xd0);
        /* add eax, edx (kind plus SHARED offset) */
        EMIT(gen, 0x89, 0xc2); /* mov edx, eax */
        emit_release_easy_check(gen, key_disp, key_disp + 8, 0,
                                helper, &helper_count);
        EMIT(gen, 0x41, 0x0f, 0x10, 0x44, 0x24,
             (uint8_t)value_disp);
        /* movups xmm0, [r12+value_disp] (new value) */
        EMIT(gen, 0x0f, 0x11, 0x46, 0x20);
        /* movups [rsi+32], xmm0 */
        EMIT(gen, 0x41, 0x0f, 0x10, 0x44, 0x24,
             (uint8_t)(value_disp + 16));
        EMIT(gen, 0x0f, 0x11, 0x46, 0x30);
        /* movups [rsi+48], xmm0 */
        emit_release_easy_dec(gen, key_disp, key_disp + 8, 0);
        emit_release_easy_dec(gen, result_disp,
                              result_disp + 8, 0);
        EMIT(gen, 0x89, 0xd0); /* mov eax, edx */
        emit_option_store(gen, decl, 0, result_disp);
    } else if (method == FREYA_CORE_SET_ADD) {
        emit_release_easy_check(gen, key_disp, key_disp + 8, 0,
                                helper, &helper_count);
        emit_release_easy_dec(gen, key_disp, key_disp + 8, 0);
        emit_release_easy_dec(gen, result_disp,
                              result_disp + 8, 0);
        emit_boolean_store(gen, 0, result_disp);
    } else { /* map or set remove, found */
        EMIT(gen, 0x48, 0x89, 0xc6); /* mov rsi, rax (entry) */
        EMIT(gen, 0x4d, 0x8d, 0x0c, 0xd2);
        /* lea r9, [r10+rdx*8] (bucket slot) */
        EMIT(gen, 0x44, 0x8b, 0x16);
        /* mov r10d, [rsi] (removed key kind) */
        EMIT(gen, 0x4c, 0x8b, 0x5e, 0x08);
        /* mov r11, [rsi+8] (removed key word) */
        if (is_map) {
            /* The compaction trigger is proved clear
               before the payload check, so a wider
               previous value takes the specialized
               remove helper, which never compacts and
               finishes a removed key release the inline
               form branches away from; the removed key
               check below then guards only the inline
               decrement. */
            emit_remove_compact_check(gen, result_disp, helper,
                                      &helper_count);
            EMIT(gen, 0x48, 0x8d, 0x46, 0x20);
            /* lea rax, [rsi+32] (previous value) */
            emit_option_payload_check(gen, helper,
                                      &helper_count, wide,
                                      &wide_count);
            emit_option_payload_normalize(gen);
            EMIT(gen, 0x01, 0xd0);
            /* add eax, edx (kind plus SHARED offset) */
            EMIT(gen, 0x89, 0xc2); /* mov edx, eax */
            emit_removed_key_easy_check(gen, key_disp, helper,
                                        &helper_count);
        } else {
            emit_removed_key_easy_check(gen, key_disp, helper,
                                        &helper_count);
            emit_remove_compact_check(gen, result_disp, helper,
                                      &helper_count);
        }
        EMIT(gen, 0xc7, 0x06);
        freya_emit_u32(&gen->code, FREYA_TYPE_ERROR);
        /* mov dword [rsi], error (entry tombstone) */
        EMIT(gen, 0xc7, 0x46, 0x04, 0xff, 0xff, 0xff, 0xff);
        /* mov dword [rsi+4], -1 */
        EMIT(gen, 0x31, 0xc0);             /* xor eax, eax */
        EMIT(gen, 0x48, 0x89, 0x46, 0x08); /* mov [rsi+8], rax */
        EMIT(gen, 0x48, 0x89, 0x46, 0x10);
        EMIT(gen, 0x48, 0x89, 0x46, 0x18);
        if (is_map) {
            EMIT(gen, 0x48, 0x89, 0x46, 0x20);
            /* mov [rsi+32], rax (value voided) */
            EMIT(gen, 0x48, 0x89, 0x46, 0x28);
            EMIT(gen, 0x48, 0x89, 0x46, 0x30);
            EMIT(gen, 0x48, 0x89, 0x46, 0x38);
        }
        EMIT(gen, 0x48, 0xb8); /* movabs rax, bucket tombstone */
        freya_emit_u64(&gen->code,
                       UINT64_C(0xFFFFFFFF00000000));
        EMIT(gen, 0x49, 0x89, 0x01); /* mov [r9], rax */
        EMIT(gen, 0x49, 0x8b, 0x44, 0x24,
             (uint8_t)(result_disp + 8));
        EMIT(gen, 0x48, 0x8b, 0x48, 0x70);
        /* mov rcx, [rax+112] (counts) */
        EMIT(gen, 0x48, 0xff, 0xc9); /* dec rcx (live - 1) */
        EMIT(gen, 0x48, 0x89, 0x48, 0x70);
        /* mov [rax+112], rcx (counts) */
        {
            size_t dec_done[2];
            EMIT(gen, 0x41, 0x83, 0xfa, FREYA_TYPE_STRING);
            /* cmp r10d, string */
            dec_done[0] = emit_jcc(gen, 0x85); /* jne done */
            EMIT(gen, 0x49, 0x83, 0x3b, 0x00);
            /* cmp qword [r11], 0 */
            dec_done[1] = emit_jcc(gen, 0x88);
            /* js done (immortal) */
            EMIT(gen, 0x49, 0xff, 0x0b);
            /* dec qword [r11] (removed key) */
            patch_here(gen, dec_done[0]);
            patch_here(gen, dec_done[1]);
        }
        emit_release_easy_dec(gen, key_disp, key_disp + 8, 0);
        emit_release_easy_dec(gen, result_disp,
                              result_disp + 8, 0);
        if (is_map) {
            EMIT(gen, 0x89, 0xd0); /* mov eax, edx */
            emit_option_store(gen, decl, 0, result_disp);
        } else {
            emit_boolean_store(gen, 1, result_disp);
        }
    }
    EMIT(gen, 0x49, 0x83, 0xec, (uint8_t)(argc * 32 - 32));
    /* sub r12, operands - result */
    next[next_count++] = emit_jmp(gen);
    if (wide_count > 0) {
        size_t skip_drain;
        for (i = 0; i < wide_count; i++) {
            patch_here(gen, wide[i]);
        }
        /* rax names the wider value in the entry the
           walk found and the operands are intact in
           their slots; an insert or remove also holds
           the entry in rsi, a remove its bucket slot in
           r9. The specialized helper finishes the
           operation in the VM's transfer and release
           order and lands the result in the receiver
           slot. */
        if (method == FREYA_CORE_MAP_INSERT) {
#if FREYA_JIT_WINDOWS
            EMIT(gen, 0x49, 0x8d, 0x4c, 0x24,
                 (uint8_t)result_disp);
            /* lea rcx, [r12+result_disp] (operand slots) */
            EMIT(gen, 0x48, 0x89, 0xf2);
            /* mov rdx, rsi (entry) */
            EMIT(gen, 0x49, 0xb8); /* mov r8, decl */
            freya_emit_u64(&gen->code, (uint64_t)decl);
#else
            EMIT(gen, 0x49, 0x8d, 0x7c, 0x24,
                 (uint8_t)result_disp);
            /* lea rdi, [r12+result_disp] (operand slots);
               rsi already holds the entry */
            EMIT(gen, 0x48, 0xba); /* mov rdx, decl */
            freya_emit_u64(&gen->code, (uint64_t)decl);
#endif
            emit_call_rax(gen,
                          (uintptr_t)&freya_jit_map_insert_wide);
        } else if (method == FREYA_CORE_MAP_REMOVE) {
#if FREYA_JIT_WINDOWS
            EMIT(gen, 0x49, 0x8d, 0x4c, 0x24,
                 (uint8_t)result_disp);
            /* lea rcx, [r12+result_disp] (operand slots) */
            EMIT(gen, 0x48, 0x89, 0xf2);
            /* mov rdx, rsi (entry) */
            EMIT(gen, 0x4d, 0x89, 0xc8);
            /* mov r8, r9 (bucket slot) */
            EMIT(gen, 0x49, 0xb9); /* mov r9, decl */
            freya_emit_u64(&gen->code, (uint64_t)decl);
#else
            EMIT(gen, 0x49, 0x8d, 0x7c, 0x24,
                 (uint8_t)result_disp);
            /* lea rdi, [r12+result_disp] (operand slots);
               rsi already holds the entry */
            EMIT(gen, 0x4c, 0x89, 0xca);
            /* mov rdx, r9 (bucket slot) */
            EMIT(gen, 0x48, 0xb9); /* mov rcx, decl */
            freya_emit_u64(&gen->code, (uint64_t)decl);
#endif
            emit_call_rax(gen,
                          (uintptr_t)&freya_jit_map_remove_wide);
        } else {
#if FREYA_JIT_WINDOWS
            EMIT(gen, 0x49, 0x8d, 0x4c, 0x24,
                 (uint8_t)result_disp);
            /* lea rcx, [r12+result_disp] (operand slots) */
            EMIT(gen, 0x48, 0x89, 0xc2);
            /* mov rdx, rax (stored) */
            EMIT(gen, 0x49, 0xb8); /* mov r8, decl */
            freya_emit_u64(&gen->code,
                           method < 0 ? 0 : (uint64_t)decl);
#else
            EMIT(gen, 0x49, 0x8d, 0x7c, 0x24,
                 (uint8_t)result_disp);
            /* lea rdi, [r12+result_disp] (operand slots) */
            EMIT(gen, 0x48, 0x89, 0xc6);
            /* mov rsi, rax (stored) */
            EMIT(gen, 0x48, 0xba); /* mov rdx, decl */
            freya_emit_u64(&gen->code,
                           method < 0 ? 0 : (uint64_t)decl);
#endif
            emit_call_rax(gen, (uintptr_t)&freya_jit_option_wide);
        }
        EMIT(gen, 0x49, 0x83, 0xec, (uint8_t)(argc * 32 - 32));
        /* sub r12, operands - result */
        /* The allocation or a release may have queued a
           generator-drop finalizer; drain it before the
           next instruction observes the program, exactly
           as the general helper's finish drain would. */
        EMIT(gen, 0x48, 0x8b, 0x43, 0x38);
        /* mov rax, [rbx+56] (finalizers pointer) */
        EMIT(gen, 0x48, 0x83, 0x38, 0x00);
        /* cmp qword [rax], 0 */
        skip_drain = emit_jcc(gen, 0x84); /* je skip */
        emit_helper_call(gen, (uintptr_t)&freya_jit_op_drain, 0,
                         offset, locals, depth - (argc - 1));
        patch_here(gen, skip_drain);
        next[next_count++] = emit_jmp(gen);
    }
    for (i = 0; i < helper_count; i++) {
        patch_here(gen, helper[i]);
    }
    if (method < 0) {
        emit_helper_call(gen, (uintptr_t)&freya_jit_op_binary,
                         (uint64_t)FREYA_OPCODE_MAP_GET_OR_PROBE,
                         offset, locals, depth);
    } else {
        emit_helper_call(
            gen, (uintptr_t)&freya_jit_op_core_method,
            (uint64_t)method | ((uint64_t)argc << 16) |
                ((uint64_t)writeback << 32) |
                ((uint64_t)aux << 48),
            offset, locals, depth);
    }
    for (i = 0; i < next_count; i++) {
        patch_here(gen, next[i]);
    }
    return 1;
}

/* Inline the cold collection methods that need no walk:
   is_empty reads the live count word, and a clear of a
   collection with no used entries is already in its cleared
   state - counts and live length settled, buckets zero -
   so only the receiver temporary's ownership ends and the
   void result lands. Every other shape branches to the
   general helper with the operand intact, before any
   mutation: a queued finalizer or an active sort comparator
   (the helper is the safepoint and the mutation guard), a
   receiver that is neither map nor set, a clear whose
   writeback slot does not hold the receiver's own shell at
   refcount two or SHARED (the copy-on-write empty clone is
   the helper's, and its identity differs), a receiver
   release that cannot finish inline, and a clear with used
   entries, whose releases the helper walks. The inline
   form allocates nothing and decrements only a count that
   stays positive, so no memory-cap recovery can trigger
   inside it. Returns 1 when emitted. */
static int emit_collection_cold_inline(Gen *gen,
                                       const FreyaChunk *chunk,
                                       size_t offset,
                                       size_t locals, long depth,
                                       int method) {
    uint16_t argc = freya_jit_read_u16(chunk, offset + 3);
    uint16_t writeback = freya_jit_read_u16(chunk, offset + 5);
    uint16_t aux = freya_jit_read_u16(chunk, offset + 7);
    int mutating = method == FREYA_CORE_COLLECTION_CLEAR;
    size_t helper[16];
    size_t helper_count = 0;
    size_t kind_ok;
    size_t next;
    size_t i;
    if (method != FREYA_CORE_COLLECTION_IS_EMPTY && !mutating) {
        return 0;
    }
    if (argc != 1 ||
        (mutating && writeback == 0xFFFFu) ||
        (!mutating && writeback != 0xFFFFu)) {
        return 0;
    }
    EMIT(gen, 0x48, 0x8b, 0x43, 0x38);
    /* mov rax, [rbx+56] (finalizers pointer) */
    EMIT(gen, 0x48, 0x83, 0x38, 0x00);
    /* cmp qword [rax], 0 */
    helper[helper_count++] = emit_jcc(gen, 0x85); /* jne helper */
    helper[helper_count++] = emit_sort_guard_active_jcc(gen);
    EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe0, FREYA_TYPE_MAP);
    /* cmp dword [r12-32], map */
    kind_ok = emit_jcc(gen, 0x84); /* je kind_ok */
    EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe0, FREYA_TYPE_SET);
    /* cmp dword [r12-32], set */
    helper[helper_count++] = emit_jcc(gen, 0x85); /* jne helper */
    patch_here(gen, kind_ok);
    if (mutating) {
        size_t shared_ok;
        EMIT(gen, 0x49, 0x8d, 0x8e); /* lea rcx, [r14+wb*32] */
        freya_emit_u32(&gen->code, (uint32_t)writeback * 32);
        EMIT(gen, 0x41, 0x8b, 0x44, 0x24, 0xe0);
        /* mov eax, [r12-32] (receiver kind) */
        EMIT(gen, 0x3b, 0x01); /* cmp eax, [rcx] */
        helper[helper_count++] = emit_jcc(gen, 0x85);
        EMIT(gen, 0x41, 0x8b, 0x44, 0x24, 0xe4);
        /* mov eax, [r12-28] (form) */
        EMIT(gen, 0x3b, 0x41, 0x04); /* cmp eax, [rcx+4] */
        helper[helper_count++] = emit_jcc(gen, 0x85);
        EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xe8);
        /* mov rax, [r12-24] (shell) */
        EMIT(gen, 0x48, 0x3b, 0x41, 0x08);
        /* cmp rax, [rcx+8] (same shell) */
        helper[helper_count++] = emit_jcc(gen, 0x85);
        EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe4, 0x01);
        /* cmp dword [r12-28], SHARED */
        shared_ok = emit_jcc(gen, 0x84); /* je shared_ok */
        EMIT(gen, 0x48, 0x83, 0x38, 0x02);
        /* cmp qword [rax], 2 (writeback slot and operand) */
        helper[helper_count++] = emit_jcc(gen, 0x85);
        patch_here(gen, shared_ok);
    }
    emit_release_easy_check(gen, -32, -24, 0, helper,
                            &helper_count);
    EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xe8);
    /* mov rax, [r12-24] (shell) */
    if (mutating) {
        EMIT(gen, 0x48, 0x83, 0x78, 0x70, 0x00);
        /* cmp qword [rax+112], 0 (counts: live and used) */
        helper[helper_count++] = emit_jcc(gen, 0x85);
        /* jne helper (entries release in the helper) */
        emit_release_easy_dec(gen, -32, -24, 0);
        EMIT(gen, 0x31, 0xc0); /* xor eax, eax (void) */
        EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xe0);
        EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xe8);
        EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xf0);
        EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xf8);
    } else {
        EMIT(gen, 0x8b, 0x48, 0x70);
        /* mov ecx, [rax+112] (live count) */
        EMIT(gen, 0x45, 0x31, 0xc0); /* xor r8d, r8d */
        EMIT(gen, 0x85, 0xc9);       /* test ecx, ecx */
        EMIT(gen, 0x41, 0x0f, 0x94, 0xc0);
        /* sete r8b (empty) */
        emit_release_easy_dec(gen, -32, -24, 0);
        EMIT(gen, 0x41, 0xc7, 0x44, 0x24, 0xe0);
        freya_emit_u32(&gen->code, FREYA_TYPE_BOOLEAN);
        /* mov dword [r12-32], boolean */
        EMIT(gen, 0x41, 0xc7, 0x44, 0x24, 0xe4);
        freya_emit_u32(&gen->code, 0);
        /* mov dword [r12-28], 0 */
        EMIT(gen, 0x4d, 0x89, 0x44, 0x24, 0xe8);
        /* mov [r12-24], r8 (payload) */
        EMIT(gen, 0x31, 0xc0); /* xor eax, eax */
        EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xf0);
        EMIT(gen, 0x49, 0x89, 0x44, 0x24, 0xf8);
    }
    next = emit_jmp(gen);
    for (i = 0; i < helper_count; i++) {
        patch_here(gen, helper[i]);
    }
    emit_helper_call(
        gen, (uintptr_t)&freya_jit_op_core_method,
        (uint64_t)method | ((uint64_t)argc << 16) |
            ((uint64_t)writeback << 32) |
            ((uint64_t)aux << 48),
        offset, locals, depth);
    patch_here(gen, next);
    return 1;
}

/* Inline len for a proven operand kind: array length at
   offset 8 of the array object, map and set count in
   items[2] (payload at object offset 112), string codepoint
   count through freya_utf8_count, and the range length with
   the VM handler's empty and saturating cases. The operand
   is consumed exactly as the handler consumes it. Every
   case the inline sequence cannot finish with the handler's
   exact semantics falls back to the handler with the operand
   still intact: a queued finalizer (the handler drains
   before the builtin observes state), a sole-owner array,
   map, or set whose release would free it and run the
   collector hook, an array-like object that is not already
   a buffered purple root (the decrement hook would buffer
   it or trigger a collection), and a sole-owner string
   whose release would free it. An immortal refcount is
   never decremented. Returns 1 when emitted. */
static int emit_len_inline(Gen *gen, uint8_t kind, size_t offset,
                           size_t locals, long depth) {
    size_t helper[6];
    size_t helper_count = 0;
    size_t done;
    size_t next;
    size_t i;
    if (kind != FREYA_TYPE_ARRAY && kind != FREYA_TYPE_MAP &&
        kind != FREYA_TYPE_SET && kind != FREYA_TYPE_STRING &&
        kind != FREYA_TYPE_RANGE) {
        return 0;
    }
    EMIT(gen, 0x48, 0x8b, 0x43, 0x38);
    /* mov rax, [rbx+56] (finalizers pointer) */
    EMIT(gen, 0x48, 0x83, 0x38, 0x00); /* cmp qword [rax], 0 */
    helper[helper_count++] = emit_jcc(gen, 0x85); /* jne helper */
    if (kind == FREYA_TYPE_RANGE) {
        size_t zero[2];
        size_t compute;
        size_t saturated;
        size_t over;
        EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xe8);
        /* mov rax, [r12-24] (start) */
        EMIT(gen, 0x49, 0x8b, 0x4c, 0x24, 0xf0);
        /* mov rcx, [r12-16] (end) */
        EMIT(gen, 0x48, 0x39, 0xc1);   /* cmp rcx, rax */
        zero[0] = emit_jcc(gen, 0x8c); /* jl zero (end < start) */
        compute = emit_jcc(gen, 0x85); /* jne compute */
        EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xf8, 0x00);
        /* cmp dword [r12-8], 0 (inclusive) */
        zero[1] = emit_jcc(gen, 0x84); /* je zero */
        patch_here(gen, compute);
        EMIT(gen, 0x48, 0x29, 0xc1); /* sub rcx, rax */
        EMIT(gen, 0x41, 0x8b, 0x44, 0x24, 0xf8);
        /* mov eax, [r12-8] (inclusive) */
        EMIT(gen, 0x48, 0x01, 0xc1); /* add rcx, rax */
        freya_jit_emit_mov_rax_imm64(gen, (uint64_t)INT64_MAX);
        EMIT(gen, 0x48, 0x39, 0xc1);    /* cmp rcx, rax */
        saturated = emit_jcc(gen, 0x86); /* jbe done */
        EMIT(gen, 0x48, 0x89, 0xc1);    /* mov rcx, rax */
        over = emit_jmp(gen);
        patch_here(gen, zero[0]);
        patch_here(gen, zero[1]);
        EMIT(gen, 0x31, 0xc9); /* xor ecx, ecx */
        patch_here(gen, saturated);
        patch_here(gen, over);
    } else if (kind == FREYA_TYPE_STRING) {
        EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xe8);
        /* mov rax, [r12-24] (string object) */
        EMIT(gen, 0x48, 0x83, 0x38, 0x01);
        /* cmp qword [rax], 1 (refcount) */
        helper[helper_count++] = emit_jcc(gen, 0x84); /* je helper */
#if FREYA_JIT_WINDOWS
        EMIT(gen, 0x48, 0x8d, 0x48, 0x20); /* lea rcx, [rax+32] */
        EMIT(gen, 0x48, 0x8b, 0x50, 0x08); /* mov rdx, [rax+8] */
#else
        EMIT(gen, 0x48, 0x8d, 0x78, 0x20); /* lea rdi, [rax+32] */
        EMIT(gen, 0x48, 0x8b, 0x70, 0x08); /* mov rsi, [rax+8] */
#endif
        emit_call_rax(gen, (uintptr_t)&freya_utf8_count);
        EMIT(gen, 0x48, 0x89, 0xc1); /* mov rcx, rax (count) */
        EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xe8);
        /* mov rax, [r12-24] */
        EMIT(gen, 0x48, 0x83, 0x38, 0x00); /* cmp qword [rax], 0 */
        done = emit_jcc(gen, 0x88);        /* js done (immortal) */
        EMIT(gen, 0x48, 0xff, 0x08);       /* dec qword [rax] */
        patch_here(gen, done);
    } else {
        if (kind == FREYA_TYPE_ARRAY) {
            EMIT(gen, 0x41, 0x83, 0x7c, 0x24, 0xe4, 0x01);
            /* cmp dword [r12-28], SHARED (shell length) */
            helper[helper_count++] = emit_jcc(gen, 0x84);
            /* je helper */
        }
        EMIT(gen, 0x49, 0x8b, 0x44, 0x24, 0xe8);
        /* mov rax, [r12-24] (array object) */
        if (kind == FREYA_TYPE_ARRAY) {
            EMIT(gen, 0x48, 0x8b, 0x48, 0x08);
            /* mov rcx, [rax+8] (length) */
        } else {
            EMIT(gen, 0x8b, 0x88);
            /* mov ecx, [rax+112] (items[2] payload low word:
               the live count; the high word is the used
               count, tombstones included) */
            freya_emit_u32(&gen->code, 112);
        }
        EMIT(gen, 0x48, 0x83, 0x38, 0x00); /* cmp qword [rax], 0 */
        done = emit_jcc(gen, 0x88);        /* js done (immortal) */
        EMIT(gen, 0x48, 0x83, 0x38, 0x01);
        /* cmp qword [rax], 1 (refcount) */
        helper[helper_count++] = emit_jcc(gen, 0x86);
        /* jbe helper */
        EMIT(gen, 0x83, 0x78, 0x18, 0x03);
        /* cmp dword [rax+24], purple */
        helper[helper_count++] = emit_jcc(gen, 0x85);
        /* jne helper */
        EMIT(gen, 0x83, 0x78, 0x1c, 0x00);
        /* cmp dword [rax+28], 0 (buffered) */
        helper[helper_count++] = emit_jcc(gen, 0x84);
        /* je helper */
        EMIT(gen, 0x48, 0xff, 0x08); /* dec qword [rax] */
        patch_here(gen, done);
    }
    /* Write the integer result over the operand slot. */
    EMIT(gen, 0x41, 0xc7, 0x44, 0x24, 0xe0);
    freya_emit_u32(&gen->code, FREYA_TYPE_INTEGER);
    EMIT(gen, 0x49, 0x89, 0x4c, 0x24, 0xe8); /* mov [r12-24], rcx */
    EMIT(gen, 0x31, 0xd2);                   /* xor edx, edx */
    EMIT(gen, 0x49, 0x89, 0x54, 0x24, 0xf0);
    EMIT(gen, 0x49, 0x89, 0x54, 0x24, 0xf8);
    next = emit_jmp(gen);
    for (i = 0; i < helper_count; i++) {
        patch_here(gen, helper[i]);
    }
    emit_helper_call(gen, (uintptr_t)&freya_jit_op_unary,
                     pack_op(FREYA_OPCODE_CALL_BUILTIN,
                             FREYA_BUILTIN_LEN, 1, 0),
                     offset, locals, depth);
    patch_here(gen, next);
    return 1;
}

FreyaJitCode *freya_jit_compile_general(
    const FreyaCompiledProgram *program, size_t function_index,
    size_t max_stack, const int32_t *depths,
    const FreyaJitInlined *inlined) {
    const FreyaCompiledFunction *function =
        inlined != NULL ? &inlined->function
                        : &program->functions[function_index];
    const FreyaChunk *chunk = &function->chunk;
    size_t locals = function->max_locals;
    if (inlined != NULL) {
        depths = inlined->depths;
        max_stack = inlined->max_stack;
    }
    Gen gen;
    size_t ip = 0;
    FreyaJitCode *code;
    uint8_t *is_target =
        (uint8_t *)malloc(chunk->count == 0 ? 1 : chunk->count);
    if (is_target == NULL) {
        return NULL;
    }
    freya_jit_jump_targets(chunk, is_target);
    if (!freya_jit_emit_init(&gen, chunk->count, function_index)) {
        free(is_target);
        return NULL;
    }
    if (inlined != NULL) {
        gen.error_function = inlined->error_function;
        gen.error_offset = inlined->error_offset;
    }
    /* Proven slot kinds, or NULL when inference proves
       nothing and every runtime check stays. */
    uint8_t *kind_states = freya_jit_general_kind_states(
        program, function, inlined, depths,
        max_stack);
    size_t kind_width = locals + max_stack;
    /* Prologue. */
    EMIT(&gen, 0x55);             /* push rbp */
    EMIT(&gen, 0x48, 0x89, 0xe5); /* mov rbp, rsp */
    EMIT(&gen, 0x53);             /* push rbx */
    EMIT(&gen, 0x41, 0x54);       /* push r12 */
    EMIT(&gen, 0x41, 0x55);       /* push r13 */
    EMIT(&gen, 0x41, 0x56);       /* push r14 */
#if FREYA_JIT_WINDOWS
    EMIT(&gen, 0x56);             /* push rsi (callee-saved there) */
    EMIT(&gen, 0x48, 0x83, 0xec, 0x38); /* sub rsp, 56 */
#else
    EMIT(&gen, 0x48, 0x83, 0xec, 0x30); /* sub rsp, 48 */
#endif
#if FREYA_JIT_WINDOWS
    EMIT(&gen, 0x48, 0x89, 0xcb);       /* mov rbx, rcx */
    EMIT(&gen, 0x49, 0x89, 0xd5);       /* mov r13, rdx */
#else
    EMIT(&gen, 0x48, 0x89, 0xfb);       /* mov rbx, rdi */
    EMIT(&gen, 0x49, 0x89, 0xf5);       /* mov r13, rsi */
#endif
    EMIT(&gen, 0x4d, 0x8b, 0x75, 0x00); /* mov r14, [r13] */
    EMIT(&gen, 0x4d, 0x8b, 0x65, 0x08); /* mov r12, [r13+8] */
    {
        /* Resume dispatch: entry at a bytecode offset other than
           0. A suspended generator re-enters with resume_offset
           set to the instruction after the YIELD that suspended
           it, and an on-stack replacement transfer enters at a
           loop head (a backward-jump target) with the live VM
           frame copied into the heap slots. An ordinary call and
           a generator's first pull have offset 0 and fall
           through; a loop head at offset 0 needs no dispatch
           entry for the same reason. Invariant: the VM only ever
           passes 0, a post-YIELD offset, or a loop head here, and
           the slots below sp hold the locals and operand stack
           at exactly the proven depth of that offset, as owned
           references. */
        /* With inlined callees the VM still passes original
           caller offsets, so the dispatch scans the original
           chunk and jumps through the entry map. */
        const FreyaChunk *entry_chunk =
            &program->functions[function_index].chunk;
        uint8_t *is_head = (uint8_t *)malloc(
            entry_chunk->count == 0 ? 1 : entry_chunk->count);
        size_t scan = 0;
        if (is_head == NULL) {
            free(is_target);
            free(kind_states);
            freya_jit_emit_free(&gen);
            return NULL;
        }
        freya_jit_back_edge_targets(entry_chunk, is_head);
        while (scan < entry_chunk->count) {
            /* Two entry kinds share the dispatch: a loop head at
               scan, and a generator resume at scan + 1 after a
               YIELD at scan. They are distinct offsets, so each
               gets its own comparison. */
            size_t resumes[2];
            size_t resume_count = 0;
            size_t r;
            if (scan > 0 && is_head[scan]) {
                resumes[resume_count++] = scan;
            }
            if (((function->is_generator &&
                  (FreyaOpcode)entry_chunk->code[scan] ==
                      FREYA_OPCODE_YIELD) ||
                 (function->is_async &&
                  (FreyaOpcode)entry_chunk->code[scan] ==
                      FREYA_OPCODE_AWAIT)) &&
                scan + 1 < entry_chunk->count) {
                resumes[resume_count++] = scan + 1;
            }
            for (r = 0; r < resume_count; r++) {
                size_t resume = resumes[r];
                EMIT(&gen, 0x49, 0x81, 0x7d, 0x60);
                /* cmp qword [r13+96], resume */
                freya_emit_u32(&gen.code, (uint32_t)resume);
                EMIT(&gen, 0x0f, 0x84); /* je resume */
                freya_jit_emit_jump_to(
                    &gen, inlined != NULL
                              ? inlined->entry_map[resume]
                              : resume);
            }
            scan +=
                freya_bytecode_instruction_length(entry_chunk, scan);
        }
        free(is_head);
    }

    while (ip < chunk->count) {
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[ip];
        size_t offset = ip;
        long depth = depths[offset] < 0 ? 0 : depths[offset];
        gen.native_offsets[ip] = (int64_t)gen.code.count;
        ip += freya_bytecode_instruction_length(chunk, ip);
        switch (opcode) {
        case FREYA_OPCODE_CONST: {
            uint16_t index = freya_jit_read_u16(chunk, offset + 1);
            FreyaValue constant = chunk->constants[index];
            int64_t bits = freya_jit_value_bits(constant);
            if (try_const_fusion(
                    &gen, chunk, ip, is_target, locals, depth,
                    constant,
                    depth >= 1 &&
                        freya_jit_slot_kind(
                            kind_states, kind_width, offset,
                            locals + (size_t)depth - 1) ==
                            FREYA_TYPE_INTEGER)) {
                break;
            }
            if ((constant.kind == FREYA_TYPE_INTEGER ||
                 constant.kind == FREYA_TYPE_BOOLEAN ||
                 constant.kind == FREYA_TYPE_VOID) &&
                bits >= INT32_MIN && bits <= INT32_MAX) {
                emit_push_scalar(&gen, constant.kind, bits);
            } else {
                EMIT(&gen, 0x48, 0xbe); /* mov rsi, &constant */
                freya_emit_u64(
                    &gen.code,
                    (uint64_t)(uintptr_t)(inlined != NULL
                                              ? inlined->constant_ptrs[index]
                                              : &chunk->constants[index]));
                emit_load_retain(&gen, 0);
            }
            break;
        }
        case FREYA_OPCODE_VOID:
            if (inlined != NULL &&
                inlined->inline_check[offset] == 6) {
                /* Nested splice exit: restore the call depth
                   the flagged entry incremented. */
                EMIT(&gen, 0x48, 0x8b, 0x43, 0x18);
                /* mov rax, [rbx+24] (depth pointer) */
                EMIT(&gen, 0x48, 0xff, 0x08);
                /* dec qword [rax] */
                break;
            }
            if (inlined != NULL &&
                inlined->inline_check[offset] == 11) {
                /* Map or and_then splice join: drain any
                   finalizer the scratch releases queued
                   before the next instruction observes the
                   program, exactly as the core-method
                   helper finish drain would. The result
                   stays on the operand stack. */
                size_t skip_drain;
                EMIT(&gen, 0x48, 0x8b, 0x43, 0x38);
                /* mov rax, [rbx+56] (finalizers pointer) */
                EMIT(&gen, 0x48, 0x83, 0x38, 0x00);
                /* cmp qword [rax], 0 */
                skip_drain = emit_jcc(&gen, 0x84); /* je skip */
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_drain, 0,
                    offset, locals, depth);
                patch_here(&gen, skip_drain);
                break;
            }
            emit_push_scalar(&gen, FREYA_TYPE_VOID, 0);
            break;
        case FREYA_OPCODE_TRUE:
            emit_push_scalar(&gen, FREYA_TYPE_BOOLEAN, 1);
            break;
        case FREYA_OPCODE_FALSE:
            emit_push_scalar(&gen, FREYA_TYPE_BOOLEAN, 0);
            break;
        case FREYA_OPCODE_LOAD_LOCAL:
        case FREYA_OPCODE_LOAD_RAW_LOCAL: {
            uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
            uint8_t slot_kind = freya_jit_slot_kind(
                kind_states, kind_width, offset, slot);
            if (opcode == FREYA_OPCODE_LOAD_LOCAL) {
                try_local_update(&gen, chunk, ip, is_target,
                                 locals, depth, slot,
                                 slot_kind == FREYA_TYPE_INTEGER);
            }
            EMIT(&gen, 0x49, 0x8d, 0xb6); /* lea rsi, [r14+slot*32] */
            freya_emit_u32(&gen.code, (uint32_t)(slot * 32));
            if (freya_jit_kind_is_proven(slot_kind)) {
                emit_load_retain_kind(&gen, slot_kind);
            } else {
                emit_load_retain(
                    &gen, opcode == FREYA_OPCODE_LOAD_LOCAL);
            }
            break;
        }
        case FREYA_OPCODE_TAKE_LOCAL: {
            uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
            uint8_t slot_kind = freya_jit_slot_kind(
                kind_states, kind_width, offset, slot);
            EMIT(&gen, 0x49, 0x8d, 0xb6); /* lea rsi, [r14+slot*32] */
            freya_emit_u32(&gen.code, (uint32_t)(slot * 32));
            emit_take_local(&gen, slot_kind);
            break;
        }
        case FREYA_OPCODE_DUP: {
            uint8_t top_kind =
                depth >= 1
                    ? freya_jit_slot_kind(
                          kind_states, kind_width, offset,
                          locals + (size_t)depth - 1)
                    : (uint8_t)FREYA_JIT_KIND_UNKNOWN;
            EMIT(&gen, 0x49, 0x8d, 0x74, 0x24, 0xe0);
            /* lea rsi, [r12-32] */
            if (freya_jit_kind_is_proven(top_kind)) {
                emit_load_retain_kind(&gen, top_kind);
            } else {
                emit_load_retain(&gen, 0);
            }
            break;
        }
        case FREYA_OPCODE_STORE_LOCAL: {
            uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
            uint8_t slot_kind = freya_jit_slot_kind(
                kind_states, kind_width, offset, slot);
            size_t plain;
            size_t helper = 0;
            size_t next;
            EMIT(&gen, 0x49, 0x8d, 0x8e); /* lea rcx, [r14+slot*32] */
            freya_emit_u32(&gen.code, (uint32_t)(slot * 32));
            if (freya_jit_kind_is_proven(slot_kind)) {
                /* The slot is plain, so no cell write-through
                   is possible; a scalar old value is overwritten
                   inline and a heap old value releases through
                   the store helper. */
                if (kind_is_scalar(slot_kind)) {
                    EMIT(&gen, 0x49, 0x8b, 0x44, 0x24, 0xe0);
                    EMIT(&gen, 0x48, 0x89, 0x01);
                    EMIT(&gen, 0x49, 0x8b, 0x44, 0x24, 0xe8);
                    EMIT(&gen, 0x48, 0x89, 0x41, 0x08);
                    EMIT(&gen, 0x49, 0x8b, 0x44, 0x24, 0xf0);
                    EMIT(&gen, 0x48, 0x89, 0x41, 0x10);
                    EMIT(&gen, 0x49, 0x8b, 0x44, 0x24, 0xf8);
                    EMIT(&gen, 0x48, 0x89, 0x41, 0x18);
                    EMIT(&gen, 0x49, 0x83, 0xec, 0x20);
                } else {
                    emit_store_top_rcx(&gen);
                }
                break;
            }
            {
                /* An ordinary store writes through capture and
                   reference cells while the stored value is not
                   a cell of the same kind, mirroring the VM
                   STORE_LOCAL handler. While a sort comparator
                   guard is active the shared handler decides,
                   so a store into the sorted place errors. */
                size_t loop;
                helper = emit_sort_guard_active_jcc(&gen);
                loop = gen.code.count;
                size_t maybe;
                size_t plain2;
                size_t back;
                EMIT(&gen, 0x8b, 0x01);       /* mov eax, [rcx] */
                EMIT(&gen, 0x83, 0xf8, FREYA_TYPE_CELL);
                maybe = emit_jcc(&gen, 0x84); /* je maybe */
                EMIT(&gen, 0x83, 0xf8, FREYA_TYPE_REFERENCE);
                plain = emit_jcc(&gen, 0x85); /* jne plain */
                patch_here(&gen, maybe);
                EMIT(&gen, 0x41, 0x3b, 0x44, 0x24, 0xe0);
                /* cmp eax, dword [r12-32] (stored kind) */
                plain2 = emit_jcc(&gen, 0x84); /* je plain */
                EMIT(&gen, 0x48, 0x8b, 0x49, 0x08); /* mov rcx, [rcx+8] */
                EMIT(&gen, 0x48, 0x83, 0xc1, 0x28); /* add rcx, 40 */
                back = emit_jmp(&gen);
                freya_emit_patch_rel32(&gen.code, back, loop);
                patch_here(&gen, plain2);
            }
            patch_here(&gen, plain);
            emit_store_top_rcx(&gen);
            next = emit_jmp(&gen);
            patch_here(&gen, helper);
            emit_helper_call(
                &gen, (uintptr_t)&freya_jit_op_build,
                pack_op(FREYA_OPCODE_STORE_LOCAL, slot, 0, 0),
                offset, locals, depth);
            patch_here(&gen, next);
            break;
        }
        case FREYA_OPCODE_STORE_RAW_LOCAL: {
            /* Rebind a mutable reference: replace the cell in
               the binding slot, inside its capture cell when
               captured, never the pointee, mirroring the VM
               handler. The store helper stores before it
               releases the old cell. */
            uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
            size_t plain;
            size_t helper = emit_sort_guard_active_jcc(&gen);
            size_t next;
            EMIT(&gen, 0x49, 0x8d, 0x8e); /* lea rcx, [r14+slot*32] */
            freya_emit_u32(&gen.code, (uint32_t)(slot * 32));
            EMIT(&gen, 0x83, 0x39, FREYA_TYPE_CELL);
            plain = emit_jcc(&gen, 0x85); /* jne plain */
            EMIT(&gen, 0x48, 0x8b, 0x49, 0x08); /* mov rcx, [rcx+8] */
            EMIT(&gen, 0x48, 0x83, 0xc1, 0x28); /* add rcx, 40 */
            patch_here(&gen, plain);
            emit_store_top_rcx(&gen);
            next = emit_jmp(&gen);
            patch_here(&gen, helper);
            emit_helper_call(
                &gen, (uintptr_t)&freya_jit_op_build,
                pack_op(FREYA_OPCODE_STORE_RAW_LOCAL, slot, 0, 0),
                offset, locals, depth);
            patch_here(&gen, next);
            break;
        }
        case FREYA_OPCODE_RELEASE_LOCAL: {
            uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
            uint8_t slot_kind = freya_jit_slot_kind(
                kind_states, kind_width, offset, slot);
            EMIT(&gen, 0x49, 0x8d, 0x8e); /* lea rcx, [r14+slot*32] */
            freya_emit_u32(&gen.code, (uint32_t)(slot * 32));
            if (freya_jit_kind_is_proven(slot_kind) &&
                kind_is_scalar(slot_kind)) {
                EMIT(&gen, 0x31, 0xc0);
                EMIT(&gen, 0x48, 0x89, 0x01);
                EMIT(&gen, 0x48, 0x89, 0x41, 0x08);
                EMIT(&gen, 0x48, 0x89, 0x41, 0x10);
                EMIT(&gen, 0x48, 0x89, 0x41, 0x18);
                break;
            }
            emit_release_slot_rcx(&gen);
            break;
        }
        case FREYA_OPCODE_INC_LOCAL: {
            uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
            if (freya_jit_slot_kind(kind_states, kind_width,
                                    offset, slot) ==
                FREYA_TYPE_INTEGER) {
                EMIT(&gen, 0x49, 0x8d, 0x8e);
                freya_emit_u32(&gen.code, (uint32_t)(slot * 32));
                EMIT(&gen, 0x48, 0xff, 0x41, 0x08);
                /* inc qword [rcx+8] */
                break;
            }
            size_t loop;
            size_t deref;
            size_t plain;
            size_t back;
            EMIT(&gen, 0x49, 0x8d, 0x8e);
            freya_emit_u32(&gen.code, (uint32_t)(slot * 32));
            loop = gen.code.count;
            EMIT(&gen, 0x83, 0x39, FREYA_TYPE_CELL);
            deref = emit_jcc(&gen, 0x84); /* je deref */
            EMIT(&gen, 0x83, 0x39, FREYA_TYPE_REFERENCE);
            plain = emit_jcc(&gen, 0x85); /* jne plain */
            patch_here(&gen, deref);
            EMIT(&gen, 0x48, 0x8b, 0x49, 0x08);
            EMIT(&gen, 0x48, 0x83, 0xc1, 0x28);   /* add rcx, 40 (items) */
            back = emit_jmp(&gen);
            freya_emit_patch_rel32(&gen.code, back, loop);
            patch_here(&gen, plain);
            EMIT(&gen, 0x48, 0xff, 0x41, 0x08); /* inc qword [rcx+8] */
            break;
        }
        case FREYA_OPCODE_POP: {
            uint8_t top_kind =
                depth >= 1
                    ? freya_jit_slot_kind(
                          kind_states, kind_width, offset,
                          locals + (size_t)depth - 1)
                    : (uint8_t)FREYA_JIT_KIND_UNKNOWN;
            if (freya_jit_kind_is_proven(top_kind) &&
                kind_is_scalar(top_kind)) {
                EMIT(&gen, 0x49, 0x83, 0xec, 0x20);
                break;
            }
            EMIT(&gen, 0x49, 0x8d, 0x4c, 0x24, 0xe0);
            /* lea rcx, [r12-32] */
            emit_release_slot_rcx(&gen);
            EMIT(&gen, 0x49, 0x83, 0xec, 0x20);
            break;
        }
        case FREYA_OPCODE_NOT:
            EMIT(&gen, 0x49, 0x8b, 0x44, 0x24, 0xe8); /* mov rax, [r12-24] */
            EMIT(&gen, 0x48, 0x85, 0xc0);
            EMIT(&gen, 0x0f, 0x94, 0xc0);
            EMIT(&gen, 0x0f, 0xb6, 0xc0);
            EMIT(&gen, 0x49, 0x89, 0x44, 0x24, 0xe8);
            break;
        case FREYA_OPCODE_JUMP: {
            int64_t target = (int64_t)offset + 5 +
                             freya_jit_read_i32(chunk, offset + 1);
            EMIT(&gen, 0xe9);
            freya_jit_emit_jump_to(&gen, (size_t)target);
            break;
        }
        case FREYA_OPCODE_JUMP_IF_FALSE:
        case FREYA_OPCODE_JUMP_IF_FALSE_KEEP:
        case FREYA_OPCODE_JUMP_IF_TRUE_KEEP: {
            int64_t target = (int64_t)offset + 5 +
                             freya_jit_read_i32(chunk, offset + 1);
            EMIT(&gen, 0x49, 0x8b, 0x44, 0x24, 0xe8);
            if (opcode == FREYA_OPCODE_JUMP_IF_FALSE) {
                EMIT(&gen, 0x49, 0x83, 0xec, 0x20);
            }
            EMIT(&gen, 0x48, 0x85, 0xc0);
            EMIT(&gen, 0x0f,
                 opcode == FREYA_OPCODE_JUMP_IF_TRUE_KEEP ? 0x85 : 0x84);
            freya_jit_emit_jump_to(&gen, (size_t)target);
            break;
        }
        case FREYA_OPCODE_BUILD_RANGE: {
            uint8_t inclusive = chunk->code[offset + 1];
            EMIT(&gen, 0x49, 0x8b, 0x44, 0x24, 0xc8); /* start payload */
            EMIT(&gen, 0x49, 0x8b, 0x4c, 0x24, 0xe8); /* end payload */
            EMIT(&gen, 0x49, 0x83, 0xec, 0x20);
            EMIT(&gen, 0x41, 0xc7, 0x44, 0x24, 0xe0);
            freya_emit_u32(&gen.code, FREYA_TYPE_RANGE);
            EMIT(&gen, 0x49, 0x89, 0x44, 0x24, 0xe8);
            EMIT(&gen, 0x49, 0x89, 0x4c, 0x24, 0xf0);
            EMIT(&gen, 0x41, 0xc7, 0x44, 0x24, 0xf8);
            freya_emit_u32(&gen.code, inclusive);
            break;
        }
        case FREYA_OPCODE_RANGE_START:
        case FREYA_OPCODE_RANGE_END:
        case FREYA_OPCODE_RANGE_INCLUSIVE: {
            uint8_t disp = opcode == FREYA_OPCODE_RANGE_START  ? 0xe8
                           : opcode == FREYA_OPCODE_RANGE_END ? 0xf0
                                                              : 0xf8;
            EMIT(&gen, 0x49, 0x8b, 0x44, 0x24, disp);
            EMIT(&gen, 0x41, 0xc7, 0x44, 0x24, 0xe0);
            freya_emit_u32(&gen.code,
                           opcode == FREYA_OPCODE_RANGE_INCLUSIVE
                               ? FREYA_TYPE_BOOLEAN
                               : FREYA_TYPE_INTEGER);
            EMIT(&gen, 0x49, 0x89, 0x44, 0x24, 0xe8);
            EMIT(&gen, 0x31, 0xd2);
            EMIT(&gen, 0x49, 0x89, 0x54, 0x24, 0xf0);
            EMIT(&gen, 0x49, 0x89, 0x54, 0x24, 0xf8);
            break;
        }
        case FREYA_OPCODE_ADD_INTEGER:
        case FREYA_OPCODE_SUB_INTEGER:
        case FREYA_OPCODE_MUL_INTEGER:
        case FREYA_OPCODE_DIV_INTEGER:
        case FREYA_OPCODE_MOD_INTEGER:
        case FREYA_OPCODE_BIT_AND_INTEGER:
        case FREYA_OPCODE_BIT_OR_INTEGER:
        case FREYA_OPCODE_BIT_XOR_INTEGER:
        case FREYA_OPCODE_SHL_INTEGER:
        case FREYA_OPCODE_SHR_INTEGER:
        case FREYA_OPCODE_EQ_INTEGER:
        case FREYA_OPCODE_NE_INTEGER:
        case FREYA_OPCODE_LT_INTEGER:
        case FREYA_OPCODE_LE_INTEGER:
        case FREYA_OPCODE_GT_INTEGER:
        case FREYA_OPCODE_GE_INTEGER:
        case FREYA_OPCODE_EQ_BOOLEAN:
        case FREYA_OPCODE_NE_BOOLEAN: {
            int is_compare =
                (opcode >= FREYA_OPCODE_EQ_INTEGER &&
                 opcode <= FREYA_OPCODE_GE_INTEGER) ||
                opcode == FREYA_OPCODE_EQ_BOOLEAN ||
                opcode == FREYA_OPCODE_NE_BOOLEAN;
            FreyaTypeKind operand_kind =
                opcode == FREYA_OPCODE_EQ_BOOLEAN ||
                        opcode == FREYA_OPCODE_NE_BOOLEAN
                    ? FREYA_TYPE_BOOLEAN
                    : FREYA_TYPE_INTEGER;
            size_t helper[2];
            size_t helper_count = 0;
            size_t next;
            size_t hi;
            if (depth < 2 ||
                freya_jit_slot_kind(kind_states, kind_width,
                                    offset,
                                    locals + (size_t)depth - 2) !=
                    (uint8_t)operand_kind) {
                EMIT(&gen, 0x41, 0x83, 0x7c, 0x24, 0xc0,
                     (uint8_t)operand_kind);
                helper[helper_count++] = emit_jcc(&gen, 0x85);
            }
            if (depth < 1 ||
                freya_jit_slot_kind(kind_states, kind_width,
                                    offset,
                                    locals + (size_t)depth - 1) !=
                    (uint8_t)operand_kind) {
                EMIT(&gen, 0x41, 0x83, 0x7c, 0x24, 0xe0,
                     (uint8_t)operand_kind);
                helper[helper_count++] = emit_jcc(&gen, 0x85);
            }
            {
                EMIT(&gen, 0x49, 0x8b, 0x44, 0x24, 0xc8); /* left */
                EMIT(&gen, 0x49, 0x8b, 0x4c, 0x24, 0xe8); /* right */
                if (is_compare) {
                    EMIT(&gen, 0x48, 0x39, 0xc8); /* cmp rax, rcx */
                    if (next_is(chunk, ip, is_target,
                                FREYA_OPCODE_JUMP_IF_FALSE) &&
                        ip + 5 < chunk->count) {
                        int64_t target = (int64_t)ip + 5 +
                                         freya_jit_read_i32(chunk,
                                                            ip + 1);
                        EMIT(&gen, 0x4d, 0x8d, 0x64, 0x24, 0xc0);
                        EMIT(&gen, 0x0f,
                             freya_jit_x86_compare_inverse_jcc(opcode));
                        freya_jit_emit_jump_to(&gen, (size_t)target);
                        EMIT(&gen, 0xe9); /* jmp after jump */
                        freya_jit_emit_jump_to(&gen, ip + 5);
                    }
                    EMIT(&gen, 0x0f, freya_jit_x86_compare_setcc(opcode), 0xc0);
                    EMIT(&gen, 0x0f, 0xb6, 0xc0);
                } else if (opcode == FREYA_OPCODE_ADD_INTEGER ||
                           opcode == FREYA_OPCODE_SUB_INTEGER ||
                           opcode == FREYA_OPCODE_MUL_INTEGER) {
                    if (opcode == FREYA_OPCODE_ADD_INTEGER) {
                        EMIT(&gen, 0x48, 0x01, 0xc8);
                    } else if (opcode == FREYA_OPCODE_SUB_INTEGER) {
                        EMIT(&gen, 0x48, 0x29, 0xc8);
                    } else {
                        EMIT(&gen, 0x48, 0x0f, 0xaf, 0xc1);
                    }
                    emit_cond_error(&gen, 0x80,
                                    FREYA_JIT_ERROR_OVERFLOW, offset,
                                    locals, depth);
                } else if (opcode == FREYA_OPCODE_DIV_INTEGER ||
                           opcode == FREYA_OPCODE_MOD_INTEGER) {
                    size_t jne1;
                    size_t jne2;
                    size_t done_pos = 0;
                    EMIT(&gen, 0x48, 0x85, 0xc9);
                    emit_cond_error(
                        &gen, 0x84,
                        opcode == FREYA_OPCODE_DIV_INTEGER
                            ? FREYA_JIT_ERROR_DIVISION_BY_ZERO
                            : FREYA_JIT_ERROR_MODULO_BY_ZERO,
                        offset, locals, depth);
                    EMIT(&gen, 0x48, 0xba);
                    freya_emit_u64(&gen.code, (uint64_t)INT64_MIN);
                    EMIT(&gen, 0x48, 0x39, 0xd0);
                    jne1 = emit_jcc(&gen, 0x85);
                    EMIT(&gen, 0x48, 0x83, 0xf9, 0xff);
                    jne2 = emit_jcc(&gen, 0x85);
                    if (opcode == FREYA_OPCODE_DIV_INTEGER) {
                        emit_error_stub(&gen,
                                        FREYA_JIT_ERROR_OVERFLOW,
                                        offset, locals, depth);
                    } else {
                        EMIT(&gen, 0x31, 0xc0);
                        done_pos = emit_jmp(&gen);
                    }
                    patch_here(&gen, jne1);
                    patch_here(&gen, jne2);
                    EMIT(&gen, 0x48, 0x99);
                    EMIT(&gen, 0x48, 0xf7, 0xf9);
                    if (opcode == FREYA_OPCODE_MOD_INTEGER) {
                        EMIT(&gen, 0x48, 0x89, 0xd0);
                        patch_here(&gen, done_pos);
                    }
                } else if (opcode == FREYA_OPCODE_SHL_INTEGER ||
                           opcode == FREYA_OPCODE_SHR_INTEGER) {
                    EMIT(&gen, 0x48, 0x83, 0xf9, 0x40);
                    emit_cond_error(&gen, 0x83, FREYA_JIT_ERROR_SHIFT,
                                    offset, locals, depth);
                    EMIT(&gen, 0x48, 0xd3,
                         opcode == FREYA_OPCODE_SHL_INTEGER ? 0xe0 : 0xf8);
                } else if (opcode == FREYA_OPCODE_BIT_AND_INTEGER) {
                    EMIT(&gen, 0x48, 0x21, 0xc8);
                } else if (opcode == FREYA_OPCODE_BIT_OR_INTEGER) {
                    EMIT(&gen, 0x48, 0x09, 0xc8);
                } else {
                    EMIT(&gen, 0x48, 0x31, 0xc8);
                }
                emit_binary_result(&gen, is_compare ? FREYA_TYPE_BOOLEAN
                                                    : FREYA_TYPE_INTEGER);
            }
            if (helper_count > 0) {
                next = emit_jmp(&gen);
                for (hi = 0; hi < helper_count; hi++) {
                    patch_here(&gen, helper[hi]);
                }
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_binary,
                    (uint64_t)opcode, offset, locals, depth);
                patch_here(&gen, next);
            }
            break;
        }
        case FREYA_OPCODE_ADD_FLOAT:
        case FREYA_OPCODE_SUB_FLOAT:
        case FREYA_OPCODE_MUL_FLOAT:
        case FREYA_OPCODE_DIV_FLOAT:
        case FREYA_OPCODE_EQ_FLOAT:
        case FREYA_OPCODE_NE_FLOAT:
        case FREYA_OPCODE_LT_FLOAT:
        case FREYA_OPCODE_LE_FLOAT:
        case FREYA_OPCODE_GT_FLOAT:
        case FREYA_OPCODE_GE_FLOAT: {
            int is_compare = opcode >= FREYA_OPCODE_EQ_FLOAT;
            size_t helper[2];
            size_t helper_count = 0;
            size_t next;
            size_t hi;
            if (depth < 2 ||
                freya_jit_slot_kind(kind_states, kind_width,
                                    offset,
                                    locals + (size_t)depth - 2) !=
                    FREYA_TYPE_FLOAT) {
                EMIT(&gen, 0x41, 0x83, 0x7c, 0x24, 0xc0,
                     FREYA_TYPE_FLOAT);
                helper[helper_count++] = emit_jcc(&gen, 0x85);
            }
            if (depth < 1 ||
                freya_jit_slot_kind(kind_states, kind_width,
                                    offset,
                                    locals + (size_t)depth - 1) !=
                    FREYA_TYPE_FLOAT) {
                EMIT(&gen, 0x41, 0x83, 0x7c, 0x24, 0xe0,
                     FREYA_TYPE_FLOAT);
                helper[helper_count++] = emit_jcc(&gen, 0x85);
            }
            {
                EMIT(&gen, 0x49, 0x8b, 0x44, 0x24, 0xc8);
                EMIT(&gen, 0x49, 0x8b, 0x4c, 0x24, 0xe8);
                EMIT(&gen, 0x66, 0x48, 0x0f, 0x6e, 0xc9);
                EMIT(&gen, 0x66, 0x48, 0x0f, 0x6e, 0xc0);
                if (is_compare) {
                    uint8_t cc = 0x94;
                    EMIT(&gen, 0x66, 0x0f, 0x2e, 0xc1); /* ucomisd */
                    if (next_is(chunk, ip, is_target,
                                FREYA_OPCODE_JUMP_IF_FALSE) &&
                        ip + 5 < chunk->count) {
                        int64_t target = (int64_t)ip + 5 +
                                         freya_jit_read_i32(chunk,
                                                            ip + 1);
                        EMIT(&gen, 0x4d, 0x8d, 0x64, 0x24, 0xc0);
                        switch (opcode) {
                        case FREYA_OPCODE_EQ_FLOAT:
                            EMIT(&gen, 0x0f, 0x8a);
                            freya_jit_emit_jump_to(&gen,
                                                   (size_t)target);
                            EMIT(&gen, 0x0f, 0x85);
                            freya_jit_emit_jump_to(&gen,
                                                   (size_t)target);
                            break;
                        case FREYA_OPCODE_NE_FLOAT: {
                            size_t over_pos;
                            EMIT(&gen, 0x0f, 0x8a);
                            over_pos = gen.code.count;
                            freya_emit_u32(&gen.code, 0);
                            EMIT(&gen, 0x0f, 0x84);
                            freya_jit_emit_jump_to(&gen,
                                                   (size_t)target);
                            patch_here(&gen, over_pos);
                            break;
                        }
                        case FREYA_OPCODE_LT_FLOAT:
                            EMIT(&gen, 0x0f, 0x8a);
                            freya_jit_emit_jump_to(&gen,
                                                   (size_t)target);
                            EMIT(&gen, 0x0f, 0x83);
                            freya_jit_emit_jump_to(&gen,
                                                   (size_t)target);
                            break;
                        case FREYA_OPCODE_LE_FLOAT:
                            EMIT(&gen, 0x0f, 0x8a);
                            freya_jit_emit_jump_to(&gen,
                                                   (size_t)target);
                            EMIT(&gen, 0x0f, 0x87);
                            freya_jit_emit_jump_to(&gen,
                                                   (size_t)target);
                            break;
                        case FREYA_OPCODE_GT_FLOAT:
                            EMIT(&gen, 0x0f, 0x86);
                            freya_jit_emit_jump_to(&gen,
                                                   (size_t)target);
                            break;
                        default:
                            EMIT(&gen, 0x0f, 0x82);
                            freya_jit_emit_jump_to(&gen,
                                                   (size_t)target);
                            break;
                        }
                        EMIT(&gen, 0xe9); /* jmp after jump */
                        freya_jit_emit_jump_to(&gen, ip + 5);
                    }
                    switch (opcode) {
                    case FREYA_OPCODE_EQ_FLOAT: cc = 0x94; break;
                    case FREYA_OPCODE_NE_FLOAT: cc = 0x95; break;
                    case FREYA_OPCODE_LT_FLOAT: cc = 0x92; break;
                    case FREYA_OPCODE_LE_FLOAT: cc = 0x96; break;
                    case FREYA_OPCODE_GT_FLOAT: cc = 0x97; break;
                    default: cc = 0x93; break;
                    }
                    EMIT(&gen, 0x0f, cc, 0xc0);
                    if (opcode == FREYA_OPCODE_NE_FLOAT) {
                        EMIT(&gen, 0x0f, 0x9a, 0xc1);
                        EMIT(&gen, 0x08, 0xc8);
                    } else if (opcode != FREYA_OPCODE_GT_FLOAT) {
                        EMIT(&gen, 0x0f, 0x9b, 0xc1);
                        EMIT(&gen, 0x20, 0xc8);
                    }
                    EMIT(&gen, 0x0f, 0xb6, 0xc0);
                    emit_binary_result(&gen, FREYA_TYPE_BOOLEAN);
                } else {
                    if (opcode == FREYA_OPCODE_DIV_FLOAT) {
                        size_t jp_pos;
                        EMIT(&gen, 0x0f, 0x57, 0xd2);
                        EMIT(&gen, 0x66, 0x0f, 0x2e, 0xca);
                        jp_pos = emit_jcc(&gen, 0x8a);
                        emit_cond_error(
                            &gen, 0x84,
                            FREYA_JIT_ERROR_DIVISION_BY_ZERO, offset,
                            locals, depth);
                        patch_here(&gen, jp_pos);
                    }
                    if (opcode == FREYA_OPCODE_ADD_FLOAT) {
                        EMIT(&gen, 0xf2, 0x0f, 0x58, 0xc1);
                    } else if (opcode == FREYA_OPCODE_SUB_FLOAT) {
                        EMIT(&gen, 0xf2, 0x0f, 0x5c, 0xc1);
                    } else if (opcode == FREYA_OPCODE_MUL_FLOAT) {
                        EMIT(&gen, 0xf2, 0x0f, 0x59, 0xc1);
                    } else {
                        EMIT(&gen, 0xf2, 0x0f, 0x5e, 0xc1);
                    }
                    EMIT(&gen, 0x66, 0x48, 0x0f, 0x7e, 0xc0);
                    emit_binary_result(&gen, FREYA_TYPE_FLOAT);
                }
            }
            if (helper_count > 0) {
                next = emit_jmp(&gen);
                for (hi = 0; hi < helper_count; hi++) {
                    patch_here(&gen, helper[hi]);
                }
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_binary,
                    (uint64_t)opcode, offset, locals, depth);
                patch_here(&gen, next);
            }
            break;
        }
        case FREYA_OPCODE_NEG_INTEGER:
        case FREYA_OPCODE_BIT_NOT_INTEGER:
        case FREYA_OPCODE_NEG_FLOAT: {
            FreyaTypeKind operand_kind =
                opcode == FREYA_OPCODE_NEG_FLOAT ? FREYA_TYPE_FLOAT
                                                 : FREYA_TYPE_INTEGER;
            size_t helper = 0;
            size_t next;
            int proven =
                depth >= 1 &&
                freya_jit_slot_kind(kind_states, kind_width,
                                    offset,
                                    locals + (size_t)depth - 1) ==
                    (uint8_t)operand_kind;
            if (!proven) {
                EMIT(&gen, 0x41, 0x83, 0x7c, 0x24, 0xe0,
                     (uint8_t)operand_kind);
                helper = emit_jcc(&gen, 0x85);
            }
            EMIT(&gen, 0x49, 0x8b, 0x44, 0x24, 0xe8);
            if (opcode == FREYA_OPCODE_NEG_INTEGER) {
                size_t jne_pos;
                EMIT(&gen, 0x48, 0xba);
                freya_emit_u64(&gen.code, (uint64_t)INT64_MIN);
                EMIT(&gen, 0x48, 0x39, 0xd0);
                jne_pos = emit_jcc(&gen, 0x85);
                emit_error_stub(&gen, FREYA_JIT_ERROR_OVERFLOW,
                                offset, locals, depth);
                patch_here(&gen, jne_pos);
                EMIT(&gen, 0x48, 0xf7, 0xd8);
            } else if (opcode == FREYA_OPCODE_BIT_NOT_INTEGER) {
                EMIT(&gen, 0x48, 0xf7, 0xd0);
            } else {
                freya_jit_emit_mov_rcx_imm64(
                    &gen, UINT64_C(0x8000000000000000));
                EMIT(&gen, 0x48, 0x31, 0xc8);
            }
            EMIT(&gen, 0x49, 0x89, 0x44, 0x24, 0xe8);
            if (!proven) {
                next = emit_jmp(&gen);
                patch_here(&gen, helper);
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_unary,
                    pack_op(opcode, 0, 0, 0), offset, locals,
                    depth);
                patch_here(&gen, next);
            }
            break;
        }
        case FREYA_OPCODE_RETURN:
            emit_helper_call(&gen, (uintptr_t)&freya_jit_op_return,
                             0, offset, locals, depth);
            EMIT(&gen, 0xe9);
            freya_jit_emit_jump_to(&gen, SIZE_MAX);
            break;
        case FREYA_OPCODE_DEFER_PUSH:
        case FREYA_OPCODE_DEFER_RUN: {
            /* A spliced body's push is flagged (inline_check
               12) with its segment base and locals count in
               the site; the watermark operand already names
               the rebased slot. The caller body's own push
               names its segment end directly. */
            uint16_t operand =
                freya_jit_read_u16(chunk, offset + 1);
            uint16_t segment_end =
                opcode == FREYA_OPCODE_DEFER_RUN
                    ? 0
                    : inlined != NULL &&
                              inlined->inline_check[offset] == 12
                          ? (uint16_t)(inlined->sites[offset].base +
                                       inlined->sites[offset].aux)
                          : (uint16_t)program
                                ->functions[function_index]
                                .max_locals;
            if (opcode == FREYA_OPCODE_DEFER_PUSH &&
                inlined != NULL &&
                inlined->inline_check[offset] == 15) {
                /* The flagged registration at the creation
                   before this push already wrote the
                   record; the push emits nothing. */
            } else if (opcode == FREYA_OPCODE_DEFER_RUN &&
                       inlined != NULL &&
                       inlined->inline_check[offset] == 13) {
                /* Inline cleanup: discard the record,
                   binding its inline captures or putting
                   its closure on the operand stack for the
                   guarded splice after it. */
                emit_defer_discard(&gen, offset, locals, depth,
                                   inlined);
            } else {
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_defer,
                    pack_op(opcode, operand, segment_end, 0),
                    offset, locals, depth);
            }
            break;
        }
        case FREYA_OPCODE_YIELD:
            /* Suspend: the helper moves the yielded value into
               the frame and records the resume offset; exit
               through the epilogue, leaving locals and operand
               slots owned in the heap buffer for the next pull. */
            emit_helper_call(&gen, (uintptr_t)&freya_jit_op_yield,
                             (uint64_t)(offset + 1), offset, locals,
                             depth);
            EMIT(&gen, 0xe9);
            freya_jit_emit_jump_to(&gen, SIZE_MAX);
            break;
        case FREYA_OPCODE_AWAIT:
            /* A ready future pushes its result and execution
               continues; a pending one suspends through the
               helper's nonzero return, exactly like a failure
               exit but with the frame state recorded. */
            emit_helper_call(&gen, (uintptr_t)&freya_jit_op_await,
                             (uint64_t)(offset + 1), offset, locals,
                             depth);
            break;
        case FREYA_OPCODE_CALL:
        case FREYA_OPCODE_CALL_METHOD: {
            uint16_t callee;
            if (inlined != NULL && inlined->inline_check[offset]) {
                /* Inlined leaf callee: drain queued finalizers
                   and check the shared depth limit, exactly as
                   entering a real frame would; the body follows
                   inline and the arguments stay on the stack
                   for its argument stores. */
                {
                    size_t skip_drain;
                    EMIT(&gen, 0x48, 0x8b, 0x43, 0x38);
                    /* mov rax, [rbx+56] (finalizers pointer) */
                    EMIT(&gen, 0x48, 0x83, 0x38, 0x00);
                    /* cmp qword [rax], 0 */
                    skip_drain = emit_jcc(&gen, 0x84); /* je skip */
                    emit_helper_call(&gen,
                                     (uintptr_t)&freya_jit_op_drain,
                                     0, offset, locals, depth);
                    patch_here(&gen, skip_drain);
                }
                EMIT(&gen, 0x48, 0x8b, 0x43, 0x18);
                /* mov rax, [rbx+24] (depth pointer) */
                EMIT(&gen, 0x48, 0x81, 0x38);
                /* cmp qword [rax], 256 */
                freya_emit_u32(&gen.code, 256);
                emit_cond_error(&gen, 0x83,
                                FREYA_JIT_ERROR_RECURSION_LIMIT,
                                offset, locals, depth);
                if (inlined->sites[offset].nested) {
                    EMIT(&gen, 0x48, 0xff, 0x00);
                    /* inc qword [rax] (nested splice body) */
                }
                break;
            }
            callee = freya_jit_read_u16(chunk, offset + 1);
            uint16_t argc = freya_jit_read_u16(chunk, offset + 3);
            uint16_t writeback =
                opcode == FREYA_OPCODE_CALL_METHOD
                    ? freya_jit_read_u16(chunk, offset + 5)
                    : 0xFFFFu;
            emit_helper_call(
                &gen, (uintptr_t)&freya_jit_op_call,
                (uint64_t)callee | ((uint64_t)argc << 16) |
                    ((uint64_t)writeback << 32),
                offset, locals, depth);
            break;
        }
        case FREYA_OPCODE_CALL_VALUE:
            if (inlined != NULL &&
                inlined->inline_check[offset] == 2) {
                emit_closure_inline(&gen, chunk, offset, locals,
                                    depth, inlined);
            } else {
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_call_value,
                    freya_jit_read_u16(chunk, offset + 1), offset,
                    locals, depth);
            }
            break;
        case FREYA_OPCODE_CALL_CORE_METHOD:
            if (inlined != NULL &&
                inlined->inline_check[offset] == 10) {
                emit_core_map_entry(&gen, chunk, offset, locals,
                                    depth, inlined);
            } else if (!emit_collection_probe_inline(
                    &gen, program, chunk, offset, locals, depth,
                    (int)freya_jit_read_u16(chunk, offset + 1)) &&
                !emit_collection_cold_inline(
                    &gen, chunk, offset, locals, depth,
                    (int)freya_jit_read_u16(chunk, offset + 1)) &&
                !emit_core_method_push_inline(&gen, chunk, offset,
                                              locals, depth) &&
                !emit_core_method_enum_inline(&gen, chunk, offset,
                                              locals, depth)) {
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_core_method,
                    (uint64_t)freya_jit_read_u16(chunk, offset + 1) |
                        ((uint64_t)freya_jit_read_u16(chunk,
                                                      offset + 3)
                         << 16) |
                        ((uint64_t)freya_jit_read_u16(chunk,
                                                      offset + 5)
                         << 32) |
                        ((uint64_t)freya_jit_read_u16(chunk,
                                                      offset + 7)
                         << 48),
                    offset, locals, depth);
            }
            break;
        case FREYA_OPCODE_BUILD_ARRAY:
        case FREYA_OPCODE_BUILD_TUPLE: {
            uint16_t count = freya_jit_read_u16(chunk, offset + 1);
            emit_sp_call_imm(
                &gen,
                (uintptr_t)(opcode == FREYA_OPCODE_BUILD_ARRAY
                                ? &freya_jit_build_array
                                : &freya_jit_build_tuple),
                count);
            emit_top_adjust(&gen, (long)count - 1);
            break;
        }
        case FREYA_OPCODE_BUILD_STRUCT:
        case FREYA_OPCODE_BUILD_STRUCT_FUSED: {
            uint16_t index = freya_jit_read_u16(chunk, offset + 1);
            uint16_t count = freya_jit_read_u16(chunk, offset + 3);
            if (inlined != NULL) {
                /* The field list pointer would name the
                   transformed chunk, which is freed after
                   compilation; the build helper reads it from
                   the attributed original chunk instead. */
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_build,
                    pack_op(opcode, index, count, 0), offset,
                    locals, depth);
            } else if (opcode == FREYA_OPCODE_BUILD_STRUCT_FUSED) {
                /* The fused helper resolves the structure and
                   enum declarations through the program and
                   reads the whole operand list. */
                emit_sp_call_struct(
                    &gen, (uintptr_t)&freya_jit_build_struct_fused,
                    (uintptr_t)program,
                    (uintptr_t)(chunk->code + offset + 1), count);
                emit_top_adjust(&gen, (long)count - 1);
            } else {
                emit_sp_call_struct(
                    &gen, (uintptr_t)&freya_jit_build_struct,
                    (uintptr_t)program->structs[index],
                    (uintptr_t)(chunk->code + offset + 5), count);
                emit_top_adjust(&gen, (long)count - 1);
            }
            break;
        }
        case FREYA_OPCODE_BUILD_TUPLE_FUSED:
        case FREYA_OPCODE_BUILD_ARRAY_FUSED:
        case FREYA_OPCODE_BUILD_ENUM_FUSED: {
            int tuple = opcode != FREYA_OPCODE_BUILD_ENUM_FUSED;
            uint16_t count = freya_jit_read_u16(
                chunk, offset + (tuple ? 1 : 7));
            if (inlined != NULL) {
                /* The operand list pointer would name the
                   transformed chunk, which is freed after
                   compilation; the build helper reads it
                   from the attributed original chunk
                   instead. */
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_build,
                    tuple ? pack_op(opcode, count, 0, 0)
                          : pack_op(
                                opcode,
                                freya_jit_read_u16(chunk,
                                                   offset + 1),
                                freya_jit_read_u16(chunk,
                                                   offset + 3),
                                0),
                    offset, locals, depth);
            } else {
                /* The fused helper resolves the enum and
                   structure declarations through the
                   program and reads the whole operand
                   list. */
                emit_sp_call_struct(
                    &gen,
                    (uintptr_t)(opcode ==
                                        FREYA_OPCODE_BUILD_ARRAY_FUSED
                                    ? &freya_jit_build_array_fused
                                : tuple
                                    ? &freya_jit_build_tuple_fused
                                    : &freya_jit_build_enum_fused),
                    (uintptr_t)program,
                    (uintptr_t)(chunk->code + offset + 1),
                    count);
                emit_top_adjust(&gen, (long)count - 1);
            }
            break;
        }
        case FREYA_OPCODE_STORE_PATH:
        case FREYA_OPCODE_STORE_PATH_RAW:
            if (!emit_store_path(&gen, chunk, offset, opcode,
                                 locals, depth)) {
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_build,
                    pack_op(opcode,
                            freya_jit_read_u16(chunk, offset + 1),
                            freya_jit_read_u16(chunk, offset + 3), 0),
                    offset, locals, depth);
            }
            break;
        case FREYA_OPCODE_LOAD_PATH:
        case FREYA_OPCODE_ENUM_TAG_PATH: {
            /* ENUM_TAG_PATH is the tag fusion as its own
               instruction: success jumps to the next
               instruction and the helper fallback calls the
               shared tag handler, then falls through there. */
            int tag_path =
                opcode == FREYA_OPCODE_ENUM_TAG_PATH;
            int fusion = tag_path ? FREYA_OPCODE_ENUM_TAG : -1;
            uint16_t fusion_field = 0;
            size_t after_fusion = ip;
            if (!tag_path && ip < chunk->count &&
                !is_target[ip] &&
                ((FreyaOpcode)chunk->code[ip] ==
                     FREYA_OPCODE_ENUM_TAG ||
                 (FreyaOpcode)chunk->code[ip] ==
                     FREYA_OPCODE_ENUM_PAYLOAD ||
                 (FreyaOpcode)chunk->code[ip] ==
                     FREYA_OPCODE_FIELD_LOAD)) {
                fusion = chunk->code[ip];
                if (fusion == FREYA_OPCODE_FIELD_LOAD) {
                    fusion_field =
                        freya_jit_read_u16(chunk, ip + 1);
                }
                after_fusion =
                    ip + freya_bytecode_instruction_length(chunk,
                                                           ip);
            }
            if (!emit_load_path(&gen, chunk, offset, locals,
                                depth, fusion, fusion_field,
                                after_fusion, tag_path)) {
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_build,
                    pack_op(opcode,
                            freya_jit_read_u16(chunk, offset + 1),
                            freya_jit_read_u16(chunk, offset + 3), 0),
                    offset, locals, depth);
            }
            break;
        }
        case FREYA_OPCODE_TAKE_PATH:
            if (!emit_take_path(&gen, chunk, offset, locals,
                                depth)) {
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_build,
                    pack_op(opcode,
                            freya_jit_read_u16(chunk, offset + 1),
                            freya_jit_read_u16(chunk, offset + 3), 0),
                    offset, locals, depth);
            }
            break;
        case FREYA_OPCODE_LOAD_REFERENCE_PATH:
            if (!emit_load_reference_path(&gen, chunk, offset,
                                          locals, depth)) {
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_build,
                    pack_op(opcode,
                            freya_jit_read_u16(chunk, offset + 1),
                            freya_jit_read_u16(chunk, offset + 3), 0),
                    offset, locals, depth);
            }
            break;
        case FREYA_OPCODE_BUILD_COLLECTION:
            emit_helper_call(
                &gen, (uintptr_t)&freya_jit_op_build,
                pack_op(opcode, chunk->code[offset + 1],
                        freya_jit_read_u16(chunk, offset + 2), 0),
                offset, locals, depth);
            break;
        case FREYA_OPCODE_BUILD_STRING:
            emit_helper_call(
                &gen, (uintptr_t)&freya_jit_op_build,
                pack_op(opcode,
                        freya_jit_read_u16(chunk, offset + 1), 0, 0),
                offset, locals, depth);
            break;
        case FREYA_OPCODE_MAKE_DYNAMIC:
            emit_helper_call(
                &gen, (uintptr_t)&freya_jit_op_build,
                pack_op(opcode, chunk->code[offset + 1],
                        freya_jit_read_u16(chunk, offset + 2), 0),
                offset, locals, depth);
            break;
        case FREYA_OPCODE_CALL_DYNAMIC:
            if (inlined != NULL &&
                (inlined->inline_check[offset] == 3 ||
                 inlined->inline_check[offset] == 4 ||
                 inlined->inline_check[offset] == 8)) {
                emit_dynamic_inline(&gen, chunk, offset, locals,
                                    depth, inlined);
            } else if (inlined != NULL &&
                       (inlined->inline_check[offset] == 5 ||
                       inlined->inline_check[offset] == 9)) {
                emit_dynamic_exit(&gen, offset, locals, depth,
                                  inlined);
            } else {
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_unary,
                    pack_op(opcode,
                            freya_jit_read_u16(chunk, offset + 1),
                            freya_jit_read_u16(chunk, offset + 3),
                            chunk->code[offset + 5]),
                    offset, locals, depth);
            }
            break;
        case FREYA_OPCODE_BUILD_ENUM: {
            uint16_t index = freya_jit_read_u16(chunk, offset + 1);
            uint16_t variant = freya_jit_read_u16(chunk, offset + 3);
            emit_build_enum_inline(
                &gen, (uintptr_t)program->enums[index], variant);
            break;
        }
        case FREYA_OPCODE_FORMAT_VALUE:
        case FREYA_OPCODE_MAKE_CLOSURE:
            if (opcode == FREYA_OPCODE_MAKE_CLOSURE &&
                inlined != NULL &&
                inlined->inline_check[offset] == 14) {
                /* Proven-local cleanup registration: the
                   captures move into the defer record
                   inline and no closure allocates. */
                emit_defer_register(&gen, chunk, offset, locals,
                                    depth, inlined);
            } else {
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_unary,
                    pack_op(opcode,
                            freya_jit_read_u16(chunk, offset + 1),
                            freya_jit_read_u16(chunk, offset + 3),
                            0),
                    offset, locals, depth);
            }
            break;
        case FREYA_OPCODE_FIELD_LOAD:
            emit_field_load_inline(
                &gen, freya_jit_read_u16(chunk, offset + 1));
            break;
        case FREYA_OPCODE_ENUM_TAG:
            emit_enum_tag_inline(&gen);
            break;
        case FREYA_OPCODE_ENUM_PAYLOAD:
            emit_enum_payload_inline(&gen);
            break;
        case FREYA_OPCODE_MAKE_CELL:
            emit_sp_call_none(&gen, (uintptr_t)&freya_jit_make_cell);
            break;
        case FREYA_OPCODE_MAKE_REFERENCE:
        case FREYA_OPCODE_DEREF_REFERENCE:
            emit_helper_call(
                &gen, (uintptr_t)&freya_jit_op_unary,
                pack_op(opcode, 0, 0, 0), offset, locals, depth);
            break;
        case FREYA_OPCODE_MAP_GET_OR_SELECT:
            emit_map_get_or_select_inline(&gen, offset, locals,
                                          depth);
            break;
        case FREYA_OPCODE_MAP_GET_OR_PROBE:
            emit_collection_probe_inline(&gen, program, chunk,
                                         offset, locals, depth,
                                         -1);
            break;
        case FREYA_OPCODE_EQ_IDENTITY:
        case FREYA_OPCODE_NE_IDENTITY:
            emit_helper_call(&gen, (uintptr_t)&freya_jit_op_binary,
                             (uint64_t)opcode, offset, locals, depth);
            break;
        case FREYA_OPCODE_CONCAT:
            /* s += chunk / s = s + chunk: CONCAT directly
               followed by STORE_LOCAL takes the store-back
               helper, which applies the VM's refcount-2
               same-slot check before appending in place.
               Jumping straight to the store is unaffected:
               the check runs only on this fallthrough. */
            if (ip + 2 < chunk->count &&
                chunk->code[ip] == FREYA_OPCODE_STORE_LOCAL) {
                emit_sp_call_slot(
                    &gen, (uintptr_t)&freya_jit_concat_storeback,
                    freya_jit_read_u16(chunk, ip + 1));
            } else {
                emit_sp_call_none(&gen,
                                  (uintptr_t)&freya_jit_concat);
            }
            emit_top_adjust(&gen, 1);
            break;
        case FREYA_OPCODE_ITER_NEXT:
            emit_helper_call(
                &gen, (uintptr_t)&freya_jit_op_unary,
                pack_op(opcode, freya_jit_read_u16(chunk, offset + 1),
                        0, 0),
                offset, locals, depth);
            break;
        case FREYA_OPCODE_SLICE_ARRAY:
        case FREYA_OPCODE_SLICE_STRING:
            emit_helper_call(
                &gen, (uintptr_t)&freya_jit_op_unary,
                pack_op(opcode, chunk->code[offset + 1], 0, 0), offset,
                locals, depth);
            break;
        case FREYA_OPCODE_MAKE_ITERATOR:
            emit_helper_call(
                &gen, (uintptr_t)&freya_jit_op_unary,
                pack_op(opcode, chunk->code[offset + 1],
                        freya_jit_read_u16(chunk, offset + 2), 0),
                offset, locals, depth);
            break;
        case FREYA_OPCODE_CALL_BUILTIN:
            if (chunk->code[offset + 1] != FREYA_BUILTIN_LEN ||
                chunk->code[offset + 2] != 1 || depth < 1 ||
                !emit_len_inline(
                    &gen,
                    freya_jit_slot_kind(
                        kind_states, kind_width, offset,
                        locals + (size_t)depth - 1),
                    offset, locals, depth)) {
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_unary,
                    pack_op(opcode, chunk->code[offset + 1],
                            chunk->code[offset + 2], 0),
                    offset, locals, depth);
            }
            break;
        case FREYA_OPCODE_CALL_STD:
            emit_helper_call(
                &gen, (uintptr_t)&freya_jit_op_unary,
                pack_op(opcode, chunk->code[offset + 1],
                        chunk->code[offset + 2],
                        freya_jit_read_u16(chunk, offset + 3)),
                offset, locals, depth);
            break;
        case FREYA_OPCODE_INDEX_LOAD: {
            /* Array fast path: in-bounds integer index into an array
               whose base release cannot free it (refcount above
               one) and whose cycle-collector decrement hook is a
               no-op apart from a possible collection trigger (the
               array is already a buffered purple root; delaying
               that trigger is unobservable, collection still runs
               on later decrements, allocations, and at exit).
               Everything else -- maps, strings, out-of-bounds,
               struct/tuple/slotted-enum elements -- takes the
               helper, which keeps the exact diagnostics. An
               inline enum element copies plainly and retains
               its payload in place. */
            size_t helper[12];
            size_t done;
            size_t range_done;
            size_t next;
            size_t i;
            EMIT(&gen, 0x41, 0x83, 0x7c, 0x24, 0xc0,
                 FREYA_TYPE_ARRAY);            /* cmp [r12-64], array */
            helper[0] = emit_jcc(&gen, 0x85);
            EMIT(&gen, 0x41, 0x83, 0x7c, 0x24, 0xc4, 0x01);
            /* cmp dword [r12-60], SHARED */
            helper[11] = emit_jcc(&gen, 0x84); /* je helper */
            EMIT(&gen, 0x41, 0x83, 0x7c, 0x24, 0xe0,
                 FREYA_TYPE_INTEGER);              /* cmp [r12-32], integer */
            helper[1] = emit_jcc(&gen, 0x85);
            EMIT(&gen, 0x49, 0x8b, 0x44, 0x24, 0xe8); /* mov rax, [r12-24] */
            EMIT(&gen, 0x49, 0x8b, 0x4c, 0x24, 0xc8); /* mov rcx, [r12-56] */
            EMIT(&gen, 0x48, 0x3b, 0x41, 0x08);       /* cmp rax, [rcx+8] */
            helper[2] = emit_jcc(&gen, 0x83);         /* jae helper */
            EMIT(&gen, 0x48, 0x83, 0x39, 0x01);       /* cmp qword [rcx], 1 */
            helper[3] = emit_jcc(&gen, 0x86);         /* jbe helper */
            EMIT(&gen, 0x83, 0x79, 0x18, 3);          /* cmp [rcx+24], purple */
            helper[4] = emit_jcc(&gen, 0x85);
            EMIT(&gen, 0x83, 0x79, 0x1c, 0x00);       /* cmp [rcx+28], 0 */
            helper[5] = emit_jcc(&gen, 0x84);         /* je helper */
            EMIT(&gen, 0x48, 0xc1, 0xe0, 0x05);       /* shl rax, 5 */
            EMIT(&gen, 0x48, 0x8d, 0x74, 0x01, 0x28); /* lea rsi, [rcx+rax+40] */
            EMIT(&gen, 0x83, 0x3e, FREYA_TYPE_STRUCT);
            helper[6] = emit_jcc(&gen, 0x84);
            EMIT(&gen, 0x83, 0x3e, FREYA_TYPE_ENUM);
            {
                size_t not_enum = emit_jcc(&gen, 0x85);
                size_t inline_element;
                EMIT(&gen, 0x83, 0x7e, 0x04, 0x00);
                /* cmp dword [rsi+4], 0 (inline marker) */
                helper[7] = emit_jcc(&gen, 0x84);
                /* je helper (slotted payload) */
                EMIT(&gen, 0x83, 0x7e, 0x04, 0xff);
                /* cmp dword [rsi+4], -1 (fused marker) */
                helper[10] = emit_jcc(&gen, 0x84);
                /* je helper (fused payload) */
                inline_element = emit_jmp(&gen);
                patch_here(&gen, not_enum);
                EMIT(&gen, 0x83, 0x3e, FREYA_TYPE_TUPLE);
                helper[8] = emit_jcc(&gen, 0x84);
                EMIT(&gen, 0x83, 0x3e, FREYA_TYPE_REFERENCE);
                helper[9] = emit_jcc(&gen, 0x84);
                patch_here(&gen, inline_element);
            }
            EMIT(&gen, 0x48, 0xff, 0x09);             /* dec qword [rcx] */
            EMIT(&gen, 0x48, 0x8b, 0x06);             /* copy element */
            EMIT(&gen, 0x49, 0x89, 0x44, 0x24, 0xc0);
            EMIT(&gen, 0x48, 0x8b, 0x46, 0x08);
            EMIT(&gen, 0x49, 0x89, 0x44, 0x24, 0xc8);
            EMIT(&gen, 0x48, 0x8b, 0x46, 0x10);
            EMIT(&gen, 0x49, 0x89, 0x44, 0x24, 0xd0);
            EMIT(&gen, 0x48, 0x8b, 0x46, 0x18);
            EMIT(&gen, 0x49, 0x89, 0x44, 0x24, 0xd8);
            EMIT(&gen, 0x41, 0x83, 0x7c, 0x24, 0xc0,
                 FREYA_TYPE_STRING);
            done = emit_jcc(&gen, 0x82);              /* jb done */
            EMIT(&gen, 0x41, 0x83, 0x7c, 0x24, 0xc0,
                 FREYA_TYPE_RANGE);
            range_done = emit_jcc(&gen, 0x84);
            {
                size_t retain_ptr;
                size_t enum_done;
                EMIT(&gen, 0x41, 0x83, 0x7c, 0x24, 0xc0,
                     FREYA_TYPE_ENUM);
                retain_ptr = emit_jcc(&gen, 0x85);
                /* jne retain_ptr */
                EMIT(&gen, 0x41, 0x83, 0x7c, 0x24, 0xc4, 0x00);
                /* cmp dword [r12-60], 0 (inline marker) */
                enum_done = emit_jcc(&gen, 0x84);
                /* je done: a slotted element never reaches
                   here; the element check sent it to the
                   helper. An inline payload retains in
                   place. */
                emit_retain_inline_payload(&gen, -60, -40);
                {
                    size_t retained = emit_jmp(&gen);
                    patch_here(&gen, retain_ptr);
                    retain_ptr = retained;
                }
                /* retain_ptr now jumps past the plain heap
                   retain below, which the non-enum path
                   falls into. */
                EMIT(&gen, 0x49, 0x8b, 0x44, 0x24, 0xc8);
                /* mov rax, [r12-56] */
                EMIT(&gen, 0x48, 0x83, 0x38, 0x00);
                {
                    size_t immortal_done =
                        emit_jcc(&gen, 0x88); /* js */
                    EMIT(&gen, 0x48, 0xff, 0x00);
                    /* inc qword [rax] */
                    patch_here(&gen, immortal_done);
                }
                patch_here(&gen, retain_ptr);
                patch_here(&gen, enum_done);
                patch_here(&gen, range_done);
                patch_here(&gen, done);
                EMIT(&gen, 0x49, 0x83, 0xec, 0x20);
                /* sub r12, 32 */
                next = emit_jmp(&gen);
            }
            for (i = 0; i < 12; i++) {
                patch_here(&gen, helper[i]);
            }
            emit_helper_call(&gen, (uintptr_t)&freya_jit_op_binary,
                             (uint64_t)opcode, offset, locals, depth);
            patch_here(&gen, next);
            break;
        }
        default:
            /* Remaining opcodes are the binary handler
               operations and the TO_STRING unary operations.
               The reference opcodes are named cases above and
               never reach this default. */
            if (opcode == FREYA_OPCODE_TO_STRING_INTEGER ||
                opcode == FREYA_OPCODE_TO_STRING_FLOAT ||
                opcode == FREYA_OPCODE_TO_STRING_BOOLEAN ||
                opcode == FREYA_OPCODE_TO_STRING_CHARACTER) {
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_unary,
                    pack_op(opcode, 0, 0, 0), offset, locals, depth);
            } else {
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_binary,
                    (uint64_t)opcode, offset, locals, depth);
            }
            break;
        }
    }
    /* Unreachable fallthrough guard, then the epilogue. */
    EMIT(&gen, 0xb8, 0xff, 0xff, 0xff, 0xff); /* mov eax, -1 */
    {
        size_t epilogue = gen.code.count;
        EMIT(&gen, 0x4d, 0x89, 0x65, 0x08); /* mov [r13+8], r12 */
#if FREYA_JIT_WINDOWS
        EMIT(&gen, 0x48, 0x8d, 0x65, 0xd8); /* lea rsp, [rbp-40] */
        EMIT(&gen, 0x5e);                   /* pop rsi */
#else
        EMIT(&gen, 0x48, 0x8d, 0x65, 0xe0); /* lea rsp, [rbp-32] */
#endif
        EMIT(&gen, 0x41, 0x5e);             /* pop r14 */
        EMIT(&gen, 0x41, 0x5d);             /* pop r13 */
        EMIT(&gen, 0x41, 0x5c);             /* pop r12 */
        EMIT(&gen, 0x5b);                   /* pop rbx */
        EMIT(&gen, 0x5d);                   /* pop rbp */
        EMIT(&gen, 0xc3);                   /* ret */
        freya_jit_emit_patch(&gen, epilogue);
    }
    {
        FreyaJitUnwind unwind = {FREYA_JIT_UNWIND_X64_GENERAL, 56, 0};
        code = freya_jit_code_from_buffer(&gen.code,
                                          FREYA_JIT_GENERAL,
                                          max_stack, unwind);
    }
    freya_jit_emit_free(&gen);
    free(is_target);
    free(kind_states);
    return code;
}

#endif
