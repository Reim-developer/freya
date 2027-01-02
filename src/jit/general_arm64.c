#include "freya/jit.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "core/utf8.h"
#include "jit/arm64.h"
#include "jit/emit_state.h"
#include "jit/internal.h"

/* General-path ARM64 emission, mirroring general.c over the same frame
   model and runtime helpers. Registers: x19 = JIT context, x20 =
   operand-stack top, x21 = FreyaJitFrame, x22 = frame slots base
   (locals, then operand stack). Slots are 32-byte FreyaValues in heap
   memory shared with the VM value stack; it may move when a helper
   grows the stack, so reload x22 and x20 from the frame after every
   helper call and never hold a slot pointer across one. Simple
   operations emit natively with inline retain/release fast paths;
   struct, tuple, and slotted enum copies use the retain helper;
   complex opcodes call per-category helpers with packed-immediate
   operands. Eligibility proved operand depth per instruction, so the
   synchronized stack count is an immediate and error exits restore x20
   to the exact owned top. The entry signature (context, frame) arrives
   in x0/x1, the int result returns in w0, and helper arguments go in
   x0-x3, on AAPCS64 and Windows ARM64 alike. */

#if FREYA_JIT_ARM64

typedef FreyaJitEmit Gen;

#define CTX 19
#define TOP 20
#define FRAME 21
#define SLOTS 22
#define SP 31

static void emit_call(Gen *gen, uintptr_t target) {
    freya_a64_mov_imm64(gen, 9, (uint64_t)target);
    freya_a64_blr(gen, 9);
}

/* Branch when the marker in reg is the fused payload
   marker, mirroring the cmp -1 checks in general.c.
   Clobbers x17. */
static size_t emit_fused_marker_branch(Gen *gen, int reg) {
    freya_a64_mov_imm32(gen, 17, FREYA_ENUM_FUSED_PAYLOAD);
    freya_a64_cmp_reg(gen, reg, 17);
    return freya_a64_b_cond(gen, FREYA_A64_EQ);
}

/* Error exit: record the diagnostic fields, restore x20 to the
   owned operand top at this instruction, return -1. */
static void emit_error_stub(Gen *gen, FreyaJitError error,
                            size_t bc_offset, size_t locals,
                            long depth) {
    uint32_t error_function;
    uint32_t error_offset;
    freya_jit_error_site(gen, bc_offset, &error_function,
                         &error_offset);
    freya_a64_mov_imm32(gen, 10, error_function);
    freya_a64_str_w(gen, 10, CTX, 12);
    freya_a64_mov_imm32(gen, 10, error_offset);
    freya_a64_str_w(gen, 10, CTX, 16);
    freya_a64_mov_imm32(gen, 10, (uint32_t)error);
    freya_a64_str_w(gen, 10, CTX, 8);
    freya_a64_add_imm(gen, TOP, SLOTS,
                      (locals + (size_t)depth) * 32, 9);
    freya_a64_mov_imm32(gen, 0, UINT32_C(0xffffffff));
    freya_a64_b_to(gen, SIZE_MAX);
}

static void emit_cond_error(Gen *gen, int cond, FreyaJitError error,
                            size_t bc_offset, size_t locals, long depth) {
    size_t cond_pos = freya_a64_b_cond(gen, cond);
    size_t over_pos = freya_a64_b_local(gen);
    freya_a64_patch_here(gen, cond_pos);
    emit_error_stub(gen, error, bc_offset, locals, depth);
    freya_a64_patch_here(gen, over_pos);
}

/* Helper call with baked operands: synchronize the VM stack
   count, call, reload the possibly moved frame base and top, and
   exit on failure with the exact owned stack the helper
   restored. */
static void emit_helper_call(Gen *gen, uintptr_t helper,
                             uint64_t packed, size_t bc_offset,
                             size_t locals, long depth) {
    size_t ok_pos;
    uint32_t error_function;
    uint32_t error_offset;
    freya_jit_error_site(gen, bc_offset, &error_function,
                         &error_offset);
    /* Attribute the helper's span and chunk operands to
       the function the instruction came from, mirroring
       emit_helper_call in general.c: an inlined callee by
       index plus one in the frame field at 144, the
       frame's own function as zero, stored
       unconditionally so a spanless helper cannot leave
       a stale callee attribution for the next caller
       helper. */
    freya_a64_mov_imm64(gen, 10,
                        error_function != gen->function_index
                            ? error_function + 1
                            : 0);
    freya_a64_str(gen, 10, FRAME, 144);
    bc_offset = error_offset;
    freya_a64_ldr(gen, 9, FRAME, 88);
    freya_a64_mov_imm64(gen, 10, locals + (size_t)depth);
    freya_a64_str(gen, 10, 9, 0);
    freya_a64_mov_reg(gen, 0, CTX);
    freya_a64_mov_reg(gen, 1, FRAME);
    freya_a64_mov_imm64(gen, 2, packed);
    freya_a64_mov_imm32(gen, 3, (uint32_t)bc_offset);
    emit_call(gen, helper);
    freya_a64_ldr(gen, SLOTS, FRAME, 0);
    freya_a64_ldr(gen, TOP, FRAME, 8);
    ok_pos = freya_a64_cbz_w(gen, 0);
    freya_a64_b_to(gen, SIZE_MAX);
    freya_a64_patch_here(gen, ok_pos);
}

static uint64_t pack_op(FreyaOpcode opcode, uint16_t first,
                        uint16_t second, uint16_t third) {
    return (uint64_t)opcode | ((uint64_t)first << 16) |
           ((uint64_t)second << 32) | ((uint64_t)third << 48);
}

/* Patches a local unconditional branch at pos to land on the
   native offset target, for the backward edge of a dereference
   loop. Forward local branches use freya_a64_patch_here. */
static void emit_branch_back(Gen *gen, size_t pos, size_t target) {
    int64_t delta = ((int64_t)target - (int64_t)pos) / 4;
    uint32_t word = UINT32_C(0x14000000) |
                    ((uint32_t)delta & UINT32_C(0x03ffffff));
    int byte;
    for (byte = 0; byte < 4; byte++) {
        gen->code.bytes[pos + (size_t)byte] =
            (uint8_t)(word >> (byte * 8));
    }
}

/* Follow capture and reference cells from the slot in x9 to
   the pointee slot, mirroring emit_deref_rsi in general.c. */
static void emit_deref_x9(Gen *gen) {
    size_t loop = gen->code.count;
    size_t deref;
    size_t have;
    size_t back;
    freya_a64_ldr_w(gen, 10, 9, 0);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_CELL);
    deref = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_REFERENCE);
    have = freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_patch_here(gen, deref);
    freya_a64_ldr(gen, 9, 9, 8);
    freya_a64_add_imm(gen, 9, 9, 40, 17); /* items offset */
    back = freya_a64_b_local(gen);
    emit_branch_back(gen, back, loop);
    freya_a64_patch_here(gen, have);
}

/* Decode the inline payload kind from the marker in x10,
   mirroring emit_marker_kind_eax in general.c. */
static void emit_marker_kind_x10(Gen *gen) {
    freya_a64_sub_imm(gen, 10, 10, 1, 17);
    freya_a64_mask_kind(gen, 10, 10); /* payload kind */
}

/* Retain the inline enumeration payload whose marker sits
   at [x20+marker_disp] and whose word sits at
   [x20+bits_disp], mirroring emit_retain_inline_payload in
   general.c: a scalar, range, or ptr payload retains as
   the no-op it is, and a heap payload increments its
   refcount unless the count is immortal. The caller has
   already proved the marker is nonzero. Clobbers x10-x12. */
static void emit_retain_inline_payload(Gen *gen, int marker_disp,
                                       int bits_disp) {
    size_t done[4];
    size_t i;
    freya_a64_ldur_w(gen, 10, TOP, marker_disp);
    emit_marker_kind_x10(gen);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_STRING);
    done[0] = freya_a64_b_cond(gen, FREYA_A64_LO);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_RANGE);
    done[1] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_PTR);
    done[2] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_ldur(gen, 11, TOP, bits_disp); /* payload object */
    freya_a64_ldr(gen, 12, 11, 0);           /* refcount */
    freya_a64_cmp_reg(gen, 12, 31);
    done[3] = freya_a64_b_cond(gen, FREYA_A64_LT); /* immortal */
    freya_a64_add_imm(gen, 12, 12, 1, 17);
    freya_a64_str(gen, 12, 11, 0);
    for (i = 0; i < 4; i++) {
        freya_a64_patch_here(gen, done[i]);
    }
}

/* Check that releasing the value whose kind (or, when
   kind_is_marker, an inline enumeration marker naming the
   payload kind) sits at [x20+kind_disp] and whose object
   word sits at [x20+bits_disp] finishes inline exactly as
   freya_value_release would, mirroring
   emit_release_easy_check in general.c. Every other shape
   branches to the caller's fallback with the operands
   untouched; nothing is decremented here. Clobbers
   x10-x12. */
static void emit_release_easy_check(Gen *gen, int kind_disp,
                                    int bits_disp,
                                    int kind_is_marker,
                                    size_t *fallback,
                                    size_t *fallback_count) {
    size_t done[4];
    size_t dec_path;
    size_t i;
    freya_a64_ldur_w(gen, 10, TOP, kind_disp);
    if (kind_is_marker) {
        emit_marker_kind_x10(gen);
    }
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_STRING);
    done[0] = freya_a64_b_cond(gen, FREYA_A64_LO);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_RANGE);
    done[1] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_PTR);
    done[2] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_REFERENCE);
    fallback[(*fallback_count)++] =
        freya_a64_b_cond(gen, FREYA_A64_HI);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_PARAM);
    fallback[(*fallback_count)++] =
        freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_STRUCT);
    fallback[(*fallback_count)++] =
        freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_TUPLE);
    fallback[(*fallback_count)++] =
        freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ENUM);
    fallback[(*fallback_count)++] =
        freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_ldur(gen, 11, TOP, bits_disp); /* heap object */
    freya_a64_ldr(gen, 12, 11, 0);           /* refcount */
    freya_a64_cmp_reg(gen, 12, 31);
    done[3] = freya_a64_b_cond(gen, FREYA_A64_LT); /* immortal */
    freya_a64_cmp_imm(gen, 12, 1);
    fallback[(*fallback_count)++] =
        freya_a64_b_cond(gen, FREYA_A64_LS);
    /* release would free it */
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_STRING);
    dec_path = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_ldr_w(gen, 12, 11, 28); /* gc_buffered */
    fallback[(*fallback_count)++] = freya_a64_cbz_w(gen, 12);
    freya_a64_ldr_w(gen, 12, 11, 24); /* gc_color */
    freya_a64_cmp_imm(gen, 12, FREYA_GC_PURPLE);
    fallback[(*fallback_count)++] =
        freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_patch_here(gen, dec_path);
    for (i = 0; i < 4; i++) {
        freya_a64_patch_here(gen, done[i]);
    }
}

/* The decrement half of emit_release_easy_check, mirroring
   emit_release_easy_dec in general.c: the caller has
   already proved the release finishes inline. Clobbers
   x10-x12. */
static void emit_release_easy_dec(Gen *gen, int kind_disp,
                                  int bits_disp,
                                  int kind_is_marker) {
    size_t done[4];
    size_t i;
    freya_a64_ldur_w(gen, 10, TOP, kind_disp);
    if (kind_is_marker) {
        emit_marker_kind_x10(gen);
    }
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_STRING);
    done[0] = freya_a64_b_cond(gen, FREYA_A64_LO);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_RANGE);
    done[1] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_PTR);
    done[2] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_ldur(gen, 11, TOP, bits_disp);
    freya_a64_ldr(gen, 12, 11, 0);
    freya_a64_cmp_reg(gen, 12, 31);
    done[3] = freya_a64_b_cond(gen, FREYA_A64_LT);
    freya_a64_sub_imm(gen, 12, 12, 1, 17);
    freya_a64_str(gen, 12, 11, 0);
    for (i = 0; i < 4; i++) {
        freya_a64_patch_here(gen, done[i]);
    }
}

/* Release the value at [x20+kind_disp] inline when the
   release finishes there, mirroring emit_release_easy in
   general.c. Clobbers x10-x12. */
static void emit_release_easy(Gen *gen, int kind_disp, int bits_disp,
                              int kind_is_marker, size_t *fallback,
                              size_t *fallback_count) {
    emit_release_easy_check(gen, kind_disp, bits_disp,
                            kind_is_marker, fallback,
                            fallback_count);
    emit_release_easy_dec(gen, kind_disp, bits_disp,
                          kind_is_marker);
}

/* Copy the 32-byte value at x9 to the operand top and retain it.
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
        emit_deref_x9(gen);
    }
    /* Copy [x9] to [x20] first, then classify the copied kind,
       mirroring the x86-64 emitter. */
    freya_a64_ldp(gen, 10, 11, 9, 0);
    freya_a64_stp(gen, 10, 11, TOP, 0);
    freya_a64_ldp(gen, 10, 11, 9, 16);
    freya_a64_stp(gen, 10, 11, TOP, 16);
    freya_a64_ldr_w(gen, 10, TOP, 0);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_STRING);
    done = freya_a64_b_cond(gen, FREYA_A64_LO);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_STRUCT);
    slow[0] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ENUM);
    {
        size_t not_enum = freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_ldr_w(gen, 11, TOP, 4); /* inline marker */
        slow[1] = freya_a64_cbz_w(gen, 11); /* slotted */
        slow[3] = emit_fused_marker_branch(gen, 11); /* fused */
        emit_retain_inline_payload(gen, 4, 24);
        enum_done = freya_a64_b_local(gen);
        freya_a64_patch_here(gen, not_enum);
    }
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_TUPLE);
    slow[2] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_RANGE);
    range_done = freya_a64_b_cond(gen, FREYA_A64_EQ);
    /* ptr is a scalar above the heap kinds: retaining must
       not touch the raw C address in the payload. */
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_PTR);
    {
        size_t ptr_done = freya_a64_b_cond(gen, FREYA_A64_EQ);
        size_t immortal_done;
        freya_a64_ldr(gen, 10, TOP, 8);
        freya_a64_ldr(gen, 11, 10, 0);
        /* Immortal refcounts (string literals after the first
           thread_spawn) carry the top bit and are never
           incremented: the constant pool is shared by every
           thread VM, so its counts must not be touched. */
        freya_a64_cmp_reg(gen, 11, 31);
        immortal_done = freya_a64_b_cond(gen, FREYA_A64_LT);
        freya_a64_add_imm(gen, 11, 11, 1, 17);
        freya_a64_str(gen, 11, 10, 0);
        freya_a64_patch_here(gen, immortal_done);
        freya_a64_patch_here(gen, ptr_done);
    }
    freya_a64_patch_here(gen, range_done);
    freya_a64_patch_here(gen, done);
    freya_a64_patch_here(gen, enum_done);
    freya_a64_add_imm(gen, TOP, TOP, 32, 17);
    next = freya_a64_b_local(gen);
    for (i = 0; i < 4; i++) {
        freya_a64_patch_here(gen, slow[i]);
    }
    freya_a64_mov_reg(gen, 0, TOP);
    freya_a64_mov_reg(gen, 1, 9);
    emit_call(gen, (uintptr_t)&freya_jit_retain_into);
    freya_a64_add_imm(gen, TOP, TOP, 32, 17);
    freya_a64_patch_here(gen, next);
}

/* A kind whose retain and release are no-ops, mirroring
   general.c. */
static int kind_is_scalar(uint8_t kind) {
    return kind < FREYA_TYPE_STRING || kind == FREYA_TYPE_RANGE ||
           kind == FREYA_TYPE_PTR;
}

/* Copy the 32-byte value at x9 to the operand top and retain
   it, with the kind proven by slot kind inference, mirroring
   emit_load_retain_kind in general.c. */
static void emit_load_retain_kind(Gen *gen, uint8_t kind) {
    freya_a64_ldp(gen, 10, 11, 9, 0);
    freya_a64_stp(gen, 10, 11, TOP, 0);
    freya_a64_ldp(gen, 10, 11, 9, 16);
    freya_a64_stp(gen, 10, 11, TOP, 16);
    if (kind == FREYA_TYPE_STRUCT || kind == FREYA_TYPE_TUPLE ||
        kind == FREYA_TYPE_ENUM) {
        size_t inline_done = 0;
        size_t call_path = 0;
        size_t fused_path = 0;
        if (kind == FREYA_TYPE_ENUM) {
            freya_a64_ldr_w(gen, 10, TOP, 4); /* inline marker */
            call_path = freya_a64_cbz_w(gen, 10); /* slotted */
            fused_path = emit_fused_marker_branch(gen, 10);
            emit_retain_inline_payload(gen, 4, 24);
            inline_done = freya_a64_b_local(gen);
            freya_a64_patch_here(gen, call_path);
            freya_a64_patch_here(gen, fused_path);
        }
        freya_a64_mov_reg(gen, 0, TOP);
        freya_a64_mov_reg(gen, 1, 9);
        emit_call(gen, (uintptr_t)&freya_jit_retain_into);
        if (kind == FREYA_TYPE_ENUM) {
            freya_a64_patch_here(gen, inline_done);
        }
    } else if (!kind_is_scalar(kind)) {
        size_t immortal_done;
        freya_a64_ldr(gen, 10, TOP, 8);
        freya_a64_ldr(gen, 11, 10, 0);
        freya_a64_cmp_reg(gen, 11, 31);
        immortal_done = freya_a64_b_cond(gen, FREYA_A64_LT);
        freya_a64_add_imm(gen, 11, 11, 1, 17);
        freya_a64_str(gen, 11, 10, 0);
        freya_a64_patch_here(gen, immortal_done);
    }
    freya_a64_add_imm(gen, TOP, TOP, 32, 17);
}

/* TAKE_LOCAL: move the 32-byte value at x9 to the operand
   top and zero the slot, with no retain, mirroring
   emit_take_local in general.c. A slot holding a capture
   or reference cell retains a copy of the pointee and
   leaves the cell in place, exactly as LOAD_LOCAL does; a
   proven plain kind moves unconditionally. */
static void emit_take_local(Gen *gen, uint8_t slot_kind) {
    size_t copy_path[2];
    size_t done;
    size_t i;
    if (!freya_jit_kind_is_proven(slot_kind)) {
        freya_a64_ldr_w(gen, 10, 9, 0);
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_CELL);
        copy_path[0] = freya_a64_b_cond(gen, FREYA_A64_EQ);
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_REFERENCE);
        copy_path[1] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    }
    freya_a64_ldp(gen, 10, 11, 9, 0);
    freya_a64_stp(gen, 10, 11, TOP, 0);
    freya_a64_ldp(gen, 10, 11, 9, 16);
    freya_a64_stp(gen, 10, 11, TOP, 16);
    freya_a64_stp(gen, 31, 31, 9, 0);
    freya_a64_stp(gen, 31, 31, 9, 16);
    freya_a64_add_imm(gen, TOP, TOP, 32, 17);
    if (freya_jit_kind_is_proven(slot_kind)) {
        return;
    }
    done = freya_a64_b_local(gen);
    for (i = 0; i < 2; i++) {
        freya_a64_patch_here(gen, copy_path[i]);
    }
    emit_load_retain(gen, 1);
    freya_a64_patch_here(gen, done);
}

/* Release the owned value in the slot in x9 and zero the
   slot, mirroring emit_release_slot_rcx in general.c: inline
   decrement for a string or array-like count staying
   positive, the collector hook skipped only for an
   already-buffered purple root with no collection due, and
   the release helper (count restored) for every other
   shape. Clobbers x10-x12; x9 survives for the helper
   argument. */
static void emit_release_slot_x9(Gen *gen) {
    size_t zero[9];
    size_t helper[10];
    size_t restore[6];
    size_t heap_path;
    size_t done;
    size_t i;
    freya_a64_ldr_w(gen, 10, 9, 0);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_STRING);
    zero[0] = freya_a64_b_cond(gen, FREYA_A64_LO);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_RANGE);
    zero[1] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_PTR);
    zero[2] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_REFERENCE);
    helper[0] = freya_a64_b_cond(gen, FREYA_A64_HI);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_PARAM);
    helper[1] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_STRUCT);
    helper[2] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_TUPLE);
    helper[3] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ENUM);
    {
        size_t heap = freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_ldr_w(gen, 10, 9, 4); /* inline marker */
        helper[4] = freya_a64_cbz_w(gen, 10); /* slotted */
        freya_a64_sub_imm(gen, 12, 10, 1, 17);
        freya_a64_lsr_imm(gen, 12, 12, 5); /* SHARED form */
        emit_marker_kind_x10(gen);
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_STRING);
        zero[3] = freya_a64_b_cond(gen, FREYA_A64_LO);
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_RANGE);
        zero[7] = freya_a64_b_cond(gen, FREYA_A64_EQ);
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_PTR);
        zero[8] = freya_a64_b_cond(gen, FREYA_A64_EQ);
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_REFERENCE);
        helper[5] = freya_a64_b_cond(gen, FREYA_A64_HI);
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_PARAM);
        helper[6] = freya_a64_b_cond(gen, FREYA_A64_EQ);
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_STRUCT);
        helper[7] = freya_a64_b_cond(gen, FREYA_A64_EQ);
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_TUPLE);
        helper[8] = freya_a64_b_cond(gen, FREYA_A64_EQ);
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ENUM);
        helper[9] = freya_a64_b_cond(gen, FREYA_A64_EQ);
        /* Rewrite the slot as the payload value, mirroring
           general.c: the heap decrement, its restore, and
           the release helper then all act on the payload
           alone. */
        freya_a64_ldr(gen, 11, 9, 24); /* payload object */
        freya_a64_str(gen, 11, 9, 8);
        freya_a64_str_w(gen, 10, 9, 0);
        freya_a64_str_w(gen, 12, 9, 4); /* SHARED form */
        freya_a64_stp(gen, 31, 31, 9, 16);
        heap_path = freya_a64_b_local(gen);
        freya_a64_patch_here(gen, heap);
        freya_a64_patch_here(gen, heap_path);
    }
    freya_a64_ldr(gen, 10, 9, 8);  /* heap object */
    freya_a64_ldr(gen, 11, 10, 0); /* refcount */
    freya_a64_cmp_reg(gen, 11, 31);
    zero[4] = freya_a64_b_cond(gen, FREYA_A64_LT);
    freya_a64_sub_imm(gen, 11, 11, 1, 17);
    freya_a64_str(gen, 11, 10, 0);
    restore[0] = freya_a64_cbz(gen, 11);
    freya_a64_ldr_w(gen, 11, 9, 0);
    freya_a64_cmp_imm(gen, 11, FREYA_TYPE_STRING);
    zero[5] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_ldr_w(gen, 11, 10, 28); /* gc_buffered */
    restore[1] = freya_a64_cbz_w(gen, 11);
    freya_a64_ldr_w(gen, 11, 10, 24); /* gc_color */
    freya_a64_cmp_imm(gen, 11, FREYA_GC_PURPLE);
    restore[2] = freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_ldr(gen, 11, CTX, 72); /* threshold pointer */
    restore[3] = freya_a64_cbz(gen, 11);
    freya_a64_ldr(gen, 11, 11, 0); /* threshold */
    {
        size_t due = freya_a64_cbnz(gen, 11);
        zero[6] = freya_a64_b_local(gen);
        freya_a64_patch_here(gen, due);
    }
    freya_a64_ldr(gen, 12, CTX, 64); /* roots pointer */
    restore[4] = freya_a64_cbz(gen, 12);
    freya_a64_ldr(gen, 12, 12, 0); /* roots count */
    freya_a64_cmp_reg(gen, 12, 11);
    restore[5] = freya_a64_b_cond(gen, FREYA_A64_HS);
    for (i = 0; i < 9; i++) {
        freya_a64_patch_here(gen, zero[i]);
    }
    freya_a64_stp(gen, 31, 31, 9, 0);
    freya_a64_stp(gen, 31, 31, 9, 16);
    done = freya_a64_b_local(gen);
    for (i = 0; i < 6; i++) {
        freya_a64_patch_here(gen, restore[i]);
    }
    freya_a64_ldr(gen, 11, 10, 0);
    freya_a64_add_imm(gen, 11, 11, 1, 17);
    freya_a64_str(gen, 11, 10, 0);
    for (i = 0; i < 10; i++) {
        freya_a64_patch_here(gen, helper[i]);
    }
    freya_a64_mov_reg(gen, 0, 9);
    emit_call(gen, (uintptr_t)&freya_jit_release_slot);
    freya_a64_patch_here(gen, done);
}

/* Guarded closure splice entry at a flagged CALL_VALUE,
   mirroring emit_closure_inline in general.c: drain, guard
   the closure operand against the candidate function and
   capture count, depth check, bind arguments and retained
   captures into the inline locals, release the closure
   operand, and fall into the spliced body; a guard miss
   takes the shared CALL_VALUE helper with the operand stack
   untouched and lands past the splice exit. */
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
    {
        size_t skip_drain;
        freya_a64_ldr(gen, 9, CTX, 56);
        freya_a64_ldr(gen, 10, 9, 0);
        skip_drain = freya_a64_cbz(gen, 10);
        emit_helper_call(gen, (uintptr_t)&freya_jit_op_drain, 0,
                         offset, locals, depth);
        freya_a64_patch_here(gen, skip_drain);
    }
    freya_a64_add_imm(gen, 9, SLOTS, closure_slot * 32, 17);
    freya_a64_ldr_w(gen, 10, 9, 0);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_FUNCTION);
    miss[0] = freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_ldr(gen, 9, 9, 8); /* closure array */
    freya_a64_ldr(gen, 10, 9, 8);
    freya_a64_cmp_imm(gen, 10, site->captures + 1);
    miss[1] = freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_ldr(gen, 10, 9, 48); /* items[0] index */
    freya_a64_mov_imm64(gen, 11, (uint64_t)site->candidate);
    freya_a64_cmp_reg(gen, 10, 11);
    miss[2] = freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_ldr(gen, 9, CTX, 24);
    freya_a64_ldr(gen, 10, 9, 0);
    freya_a64_cmp_imm(gen, 10, 256);
    emit_cond_error(gen, FREYA_A64_HS,
                    FREYA_JIT_ERROR_RECURSION_LIMIT, offset,
                    locals, depth);
    if (site->nested) {
        /* Count this frame in the shared depth while the
           nested body runs, mirroring general.c. */
        freya_a64_add_imm(gen, 10, 10, 1, 17);
        freya_a64_str(gen, 10, 9, 0);
    }
    for (i = 0; i < argc; i++) {
        freya_a64_add_imm(gen, 9, SLOTS,
                          (closure_slot + 1 + i) * 32, 17);
        freya_a64_add_imm(gen, 12, SLOTS,
                          (site->base + i) * 32, 17);
        freya_a64_ldp(gen, 10, 11, 9, 0);
        freya_a64_stp(gen, 10, 11, 12, 0);
        freya_a64_ldp(gen, 10, 11, 9, 16);
        freya_a64_stp(gen, 10, 11, 12, 16);
    }
    for (i = 0; i < site->captures; i++) {
        freya_a64_add_imm(gen, 9, SLOTS, closure_slot * 32, 17);
        freya_a64_ldr(gen, 9, 9, 8);
        freya_a64_add_imm(gen, 9, 9, 40 + (i + 1) * 32, 17);
        freya_a64_add_imm(gen, TOP, SLOTS,
                          (site->base + argc + i) * 32, 17);
        emit_load_retain(gen, 0);
    }
    freya_a64_add_imm(gen, 9, SLOTS, closure_slot * 32, 17);
    emit_release_slot_x9(gen);
    freya_a64_add_imm(gen, TOP, SLOTS, closure_slot * 32, 17);
    done = freya_a64_b_local(gen);
    for (i = 0; i < 3; i++) {
        freya_a64_patch_here(gen, miss[i]);
    }
    if (site->miss_offset != 0) {
        freya_a64_b_to(gen, site->miss_offset);
    } else {
        emit_helper_call(gen, (uintptr_t)&freya_jit_op_call_value,
                         argc, offset, locals, depth);
        freya_a64_b_to(gen, site->end_offset);
    }
    freya_a64_patch_here(gen, done);
}

/* Proven-local cleanup registration at a flagged
   MAKE_CLOSURE, mirroring emit_defer_register in
   general.c: the captures move into the defer record
   inline, and a queued finalizer or a full record array
   takes the shared registration helper. */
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
    freya_a64_ldr(gen, 9, CTX, 56); /* finalizers pointer */
    freya_a64_ldr(gen, 10, 9, 0);
    helper[0] = freya_a64_cbnz(gen, 10);
    freya_a64_ldr(gen, 9, CTX, 96); /* defer count pointer */
    freya_a64_ldr(gen, 10, 9, 0);
    freya_a64_ldr(gen, 9, CTX, 104); /* defer capacity pointer */
    freya_a64_ldr(gen, 11, 9, 0);
    freya_a64_cmp_reg(gen, 10, 11);
    helper[1] = freya_a64_b_cond(gen, FREYA_A64_HS);
    freya_a64_ldr(gen, 9, CTX, 88); /* defers pointer */
    freya_a64_ldr(gen, 9, 9, 0);
    freya_a64_mov_imm64(gen, 11, FREYA_JIT_DEFER_RECORD_SIZE);
    freya_a64_alu_reg(gen, FREYA_A64_MUL, 10, 10, 11);
    freya_a64_alu_reg(gen, FREYA_A64_ADD, 9, 9, 10);
    freya_a64_stp(gen, 31, 31, 9, 0);
    freya_a64_stp(gen, 31, 31, 9, 16);
    freya_a64_mov_imm64(gen, 10, watermark);
    freya_a64_str(gen, 10, 9, FREYA_JIT_DEFER_WATERMARK_OFFSET);
    freya_a64_mov_imm64(gen, 10, segment_end);
    freya_a64_str(gen, 10, 9, FREYA_JIT_DEFER_LOCALS_END_OFFSET);
    freya_a64_mov_imm64(gen, 10, operand_base);
    freya_a64_str(gen, 10, 9,
                  FREYA_JIT_DEFER_OPERAND_BASE_OFFSET);
    freya_a64_ldr(gen, 10, CTX, 112); /* frame count pointer */
    freya_a64_ldr(gen, 10, 10, 0);
    freya_a64_str(gen, 10, 9, FREYA_JIT_DEFER_OWNER_OFFSET);
    freya_a64_mov_imm32(gen, 10, (uint32_t)site->candidate);
    freya_a64_str_w(gen, 10, 9, FREYA_JIT_DEFER_CLEANUP_OFFSET);
    freya_a64_mov_imm32(gen, 10, site->captures);
    freya_a64_str_w(gen, 10, 9,
                    FREYA_JIT_DEFER_CAPTURE_COUNT_OFFSET);
    for (i = 0; i < site->captures; i++) {
        int from = -(int)((site->captures - i) * 32);
        int to = (int)(FREYA_JIT_DEFER_CAPTURES_OFFSET + i * 32);
        freya_a64_ldp(gen, 10, 11, TOP, from);
        freya_a64_stp(gen, 10, 11, 9, to);
        freya_a64_ldp(gen, 10, 11, TOP, from + 16);
        freya_a64_stp(gen, 10, 11, 9, to + 16);
    }
    freya_a64_ldr(gen, 9, CTX, 96); /* defer count pointer */
    freya_a64_ldr(gen, 10, 9, 0);
    freya_a64_add_imm(gen, 10, 10, 1, 17);
    freya_a64_str(gen, 10, 9, 0);
    if (site->captures > 0) {
        freya_a64_sub_imm(gen, TOP, TOP, site->captures * 32, 17);
    }
    done = freya_a64_b_local(gen);
    freya_a64_patch_here(gen, helper[0]);
    freya_a64_patch_here(gen, helper[1]);
    emit_helper_call(
        gen, (uintptr_t)&freya_jit_op_defer_register,
        (uint64_t)(uint32_t)site->candidate |
            ((uint64_t)site->captures << 16) |
            ((uint64_t)watermark << 32) |
            ((uint64_t)segment_end << 48),
        offset, locals, depth);
    freya_a64_patch_here(gen, done);
}

/* The popped top defer record's address plus disp in x9,
   recomputed from the context each time, mirroring
   emit_defer_record_ptr in general.c. */
static void emit_defer_record_ptr(Gen *gen, size_t disp) {
    freya_a64_ldr(gen, 9, CTX, 88); /* defers pointer */
    freya_a64_ldr(gen, 9, 9, 0);
    freya_a64_ldr(gen, 10, CTX, 96); /* defer count pointer */
    freya_a64_ldr(gen, 10, 10, 0);
    freya_a64_mov_imm64(gen, 11, FREYA_JIT_DEFER_RECORD_SIZE);
    freya_a64_alu_reg(gen, FREYA_A64_MUL, 10, 10, 11);
    freya_a64_alu_reg(gen, FREYA_A64_ADD, 9, 9, 10);
    if (disp > 0) {
        freya_a64_add_imm(gen, 9, 9, disp, 17);
    }
}

/* Deferred cleanup discard at a generated DEFER_RUN,
   mirroring emit_defer_discard in general.c: drain, pop
   the top record, bind an inline record's captures and
   land past the flagged call, or put a closure record's
   closure on the operand stack for the guarded splice. */
static void emit_defer_discard(Gen *gen, size_t offset,
                               size_t locals, long depth,
                               const FreyaJitInlined *inlined) {
    const FreyaJitInlineSite *site = &inlined->sites[offset];
    size_t closure_form;
    size_t i;
    {
        size_t skip_drain;
        freya_a64_ldr(gen, 9, CTX, 56);
        freya_a64_ldr(gen, 10, 9, 0);
        skip_drain = freya_a64_cbz(gen, 10);
        emit_helper_call(gen, (uintptr_t)&freya_jit_op_drain, 0,
                         offset, locals, depth);
        freya_a64_patch_here(gen, skip_drain);
    }
    freya_a64_ldr(gen, 9, CTX, 96); /* defer count pointer */
    freya_a64_ldr(gen, 10, 9, 0);
    freya_a64_sub_imm(gen, 10, 10, 1, 17);
    freya_a64_str(gen, 10, 9, 0);
    emit_defer_record_ptr(gen, 0);
    freya_a64_ldr_w(gen, 10, 9, FREYA_JIT_DEFER_CLEANUP_OFFSET);
    freya_a64_sxtw(gen, 10, 10);
    freya_a64_cmp_imm(gen, 10, 0);
    closure_form = freya_a64_b_cond(gen, FREYA_A64_LT);
    for (i = 0; i < site->captures; i++) {
        emit_defer_record_ptr(
            gen, FREYA_JIT_DEFER_CAPTURES_OFFSET + i * 32);
        freya_a64_add_imm(gen, TOP, SLOTS, (site->base + i) * 32,
                          17);
        emit_load_retain(gen, 0);
    }
    for (i = 0; i < site->captures; i++) {
        emit_defer_record_ptr(
            gen, FREYA_JIT_DEFER_CAPTURES_OFFSET + i * 32);
        emit_release_slot_x9(gen);
    }
    freya_a64_ldr(gen, 9, CTX, 24); /* depth pointer */
    freya_a64_ldr(gen, 10, 9, 0);
    freya_a64_cmp_imm(gen, 10, 256);
    emit_cond_error(gen, FREYA_A64_HS,
                    FREYA_JIT_ERROR_RECURSION_LIMIT, offset,
                    locals, depth);
    if (site->nested) {
        freya_a64_add_imm(gen, 10, 10, 1, 17);
        freya_a64_str(gen, 10, 9, 0);
    }
    freya_a64_add_imm(gen, TOP, SLOTS,
                      (locals + (size_t)depth) * 32, 17);
    freya_a64_b_to(gen, offset + 6);
    freya_a64_patch_here(gen, closure_form);
    freya_a64_add_imm(gen, TOP, SLOTS,
                      (locals + (size_t)depth) * 32, 17);
    freya_a64_ldp(gen, 10, 11, 9, 0);
    freya_a64_stp(gen, 10, 11, TOP, 0);
    freya_a64_ldp(gen, 10, 11, 9, 16);
    freya_a64_stp(gen, 10, 11, TOP, 16);
    freya_a64_add_imm(gen, TOP, TOP, 32, 17);
}

/* Store the value at [x20+value_disp] into the slot in x9
   and pop pop_bytes of operands, mirroring
   emit_store_value_rcx in general.c. */
static void emit_store_value_x9(Gen *gen, int value_disp,
                                int pop_bytes) {
    size_t slow;
    size_t slow2;
    size_t slow3;
    size_t inline_old;
    size_t inline_old2;
    size_t inline_old3;
    size_t next;
    freya_a64_ldr_w(gen, 10, 9, 0);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_STRING);
    inline_old = freya_a64_b_cond(gen, FREYA_A64_LO);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_RANGE);
    inline_old2 = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ENUM);
    slow = freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_ldr_w(gen, 10, 9, 4); /* inline marker */
    slow2 = freya_a64_cbz_w(gen, 10); /* slotted */
    emit_marker_kind_x10(gen);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_STRING);
    inline_old3 = freya_a64_b_cond(gen, FREYA_A64_LO);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_PTR);
    slow3 = freya_a64_b_cond(gen, FREYA_A64_NE);
    /* heap payload */
    freya_a64_patch_here(gen, inline_old);
    freya_a64_patch_here(gen, inline_old2);
    freya_a64_patch_here(gen, inline_old3);
    /* Copy the value to [x9]; ownership transfers. */
    freya_a64_ldp(gen, 10, 11, TOP, value_disp);
    freya_a64_stp(gen, 10, 11, 9, 0);
    freya_a64_ldp(gen, 10, 11, TOP, value_disp + 16);
    freya_a64_stp(gen, 10, 11, 9, 16);
    freya_a64_sub_imm(gen, TOP, TOP, (uint64_t)pop_bytes, 17);
    next = freya_a64_b_local(gen);
    freya_a64_patch_here(gen, slow);
    freya_a64_patch_here(gen, slow2);
    freya_a64_patch_here(gen, slow3);
    freya_a64_mov_reg(gen, 0, 9);
    freya_a64_sub_imm(gen, 1, TOP, (uint64_t)-value_disp, 17);
    emit_call(gen, (uintptr_t)&freya_jit_store_slot);
    freya_a64_sub_imm(gen, TOP, TOP, (uint64_t)pop_bytes, 17);
    freya_a64_patch_here(gen, next);
}

static void emit_store_top_x9(Gen *gen) {
    emit_store_value_x9(gen, -32, 32);
}

static size_t emit_sort_guard_active_cbnz(Gen *gen);

/* Map or and_then splice entry at a flagged
   CALL_CORE_METHOD, mirroring emit_core_map_entry in
   general.c: fall through into the generated variant
   branch only with no finalizer queued, no sort
   comparator guard active, an enumeration receiver, and
   a function callback; every other shape takes the
   shared core-method helper with the operands untouched
   and lands past the generated sequence. */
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
    freya_a64_ldr(gen, 9, CTX, 56); /* finalizers pointer */
    freya_a64_ldr(gen, 10, 9, 0);
    miss[0] = freya_a64_cbnz(gen, 10);
    miss[1] = emit_sort_guard_active_cbnz(gen);
    freya_a64_ldur_w(gen, 10, TOP, -64); /* receiver kind */
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ENUM);
    miss[2] = freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_ldur_w(gen, 10, TOP, -32); /* callback kind */
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_FUNCTION);
    miss[3] = freya_a64_b_cond(gen, FREYA_A64_NE);
    done = freya_a64_b_local(gen);
    for (i = 0; i < 4; i++) {
        freya_a64_patch_here(gen, miss[i]);
    }
    emit_helper_call(
        gen, (uintptr_t)&freya_jit_op_core_method,
        (uint64_t)method | ((uint64_t)argc << 16) |
            ((uint64_t)writeback << 32) | ((uint64_t)aux << 48),
        offset, locals, depth);
    freya_a64_b_to(gen, site->end_offset);
    freya_a64_patch_here(gen, done);
}

/* Snapshot-retain the heap fields of a borrowed concrete
   self into the inline locals right after the self slot,
   mirroring emit_borrow_snapshots in general.c. Clobbers
   x9-x13 and x17. */
static void emit_borrow_snapshots(Gen *gen,
                                  const FreyaJitInlineSite *site) {
    const FreyaIrStructDecl *decl = site->borrow_decl;
    size_t snapshot = 0;
    size_t field;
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
        freya_a64_add_imm(gen, 12, SLOTS,
                          (uint64_t)site->base * 32 + 16, 17);
        freya_a64_ldr(gen, 9, 12, 0); /* struct_fields */
        freya_a64_add_imm(gen, 9, 9, (uint64_t)field * 32,
                          17);
        freya_a64_add_imm(gen, 12, SLOTS,
                          (uint64_t)slot * 32, 17);
        freya_a64_ldp(gen, 10, 11, 9, 0);
        freya_a64_stp(gen, 10, 11, 12, 0);
        freya_a64_ldp(gen, 10, 11, 9, 16);
        freya_a64_stp(gen, 10, 11, 12, 16);
        freya_a64_ldr(gen, 13, 12, 8); /* object */
        freya_a64_ldr(gen, 10, 13, 0); /* refcount */
        freya_a64_cmp_reg(gen, 10, 31);
        skip = freya_a64_b_cond(gen, FREYA_A64_LT);
        /* immortal */
        freya_a64_add_imm(gen, 10, 10, 1, 17);
        freya_a64_str(gen, 10, 13, 0);
        freya_a64_patch_here(gen, skip);
        snapshot++;
    }
}

/* Release the heap field snapshots of a borrowed splice
   in reverse field order, mirroring general.c. */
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
        freya_a64_add_imm(
            gen, 9, SLOTS,
            (uint64_t)(site->base + 1 + remaining) * 32, 17);
        emit_release_slot_x9(gen);
    }
}

/* Guarded dynamic splice entry at a flagged CALL_DYNAMIC,
   mirroring emit_dynamic_inline in general.c: drain, guard
   the dynamic operand against the candidate vtable method
   and a non-iterator concrete value, depth check, bind the
   retained concrete self and the arguments into the inline
   locals, keep or release the dynamic operand by self
   mutability, and fall into the spliced body; a guard miss
   takes the shared CALL_DYNAMIC helper with the operand
   stack untouched and lands past the splice exit. */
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
    {
        size_t skip_drain;
        freya_a64_ldr(gen, 9, CTX, 56);
        freya_a64_ldr(gen, 10, 9, 0);
        skip_drain = freya_a64_cbz(gen, 10);
        emit_helper_call(gen, (uintptr_t)&freya_jit_op_drain, 0,
                         offset, locals, depth);
        freya_a64_patch_here(gen, skip_drain);
    }
    freya_a64_add_imm(gen, 9, SLOTS, dynamic_slot * 32, 17);
    freya_a64_ldr_w(gen, 10, 9, 0);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_DYNAMIC);
    miss[0] = freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_ldr(gen, 9, 9, 8); /* dynamic array */
    freya_a64_ldr(gen, 10, 9, 8);
    freya_a64_mov_imm64(gen, 11, (uint64_t)slot + 4);
    freya_a64_cmp_reg(gen, 10, 11);
    miss[1] = freya_a64_b_cond(gen, FREYA_A64_LO);
    freya_a64_ldr_w(gen, 10, 9, 40); /* items[0] kind */
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ITERATOR);
    miss[2] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    /* A concrete value behind a cell writes back through
       it on the shared path; see general.c. */
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_CELL);
    miss[5] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_REFERENCE);
    miss[6] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_add_imm(gen, 11, 9,
                      40 + ((size_t)slot + 3) * 32, 17);
    freya_a64_ldr_w(gen, 10, 11, 0);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_INTEGER);
    miss[3] = freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_ldr(gen, 10, 11, 8); /* vtable method index */
    freya_a64_mov_imm64(gen, 11, (uint64_t)site->candidate);
    freya_a64_cmp_reg(gen, 10, 11);
    miss[4] = freya_a64_b_cond(gen, FREYA_A64_NE);
    if (borrow) {
        /* Borrowed self checks, mirroring general.c: the
           concrete value is the candidate structure with
           no fused payload tail, and no sort comparator
           guard is active. x9 still holds the dynamic
           array here. */
        freya_a64_ldr_w(gen, 10, 9, 40); /* items[0] kind */
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_STRUCT);
        miss[7] = freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_ldr_w(gen, 10, 9, 44);
        /* items[0] value_aux */
        miss[8] = freya_a64_cbnz_w(gen, 10);
        freya_a64_ldr(gen, 10, 9, 48);
        /* items[0] struct_decl */
        freya_a64_mov_imm64(
            gen, 11, (uint64_t)(uintptr_t)site->borrow_decl);
        freya_a64_cmp_reg(gen, 10, 11);
        miss[9] = freya_a64_b_cond(gen, FREYA_A64_NE);
        miss[10] = emit_sort_guard_active_cbnz(gen);
        miss_count = 11;
    }
    freya_a64_ldr(gen, 9, CTX, 24);
    freya_a64_ldr(gen, 10, 9, 0);
    freya_a64_cmp_imm(gen, 10, 256);
    emit_cond_error(gen, FREYA_A64_HS,
                    FREYA_JIT_ERROR_RECURSION_LIMIT, offset,
                    locals, depth);
    if (site->nested) {
        /* Count this frame in the shared depth while the
           nested body runs, mirroring general.c. */
        freya_a64_add_imm(gen, 10, 10, 1, 17);
        freya_a64_str(gen, 10, 9, 0);
    }
    freya_a64_add_imm(gen, 9, SLOTS, dynamic_slot * 32, 17);
    freya_a64_ldr(gen, 9, 9, 8);
    freya_a64_add_imm(gen, 9, 9, 40, 17); /* items[0] self */
    if (borrow) {
        /* Move the concrete value into the inline self
           slot and void its dynamic slot, mirroring
           general.c. */
        freya_a64_add_imm(gen, 12, SLOTS,
                          (size_t)site->base * 32, 17);
        freya_a64_ldp(gen, 10, 11, 9, 0);
        freya_a64_stp(gen, 10, 11, 12, 0);
        freya_a64_ldp(gen, 10, 11, 9, 16);
        freya_a64_stp(gen, 10, 11, 12, 16);
        freya_a64_stp(gen, 31, 31, 9, 0);
        freya_a64_stp(gen, 31, 31, 9, 16);
        emit_borrow_snapshots(gen, site);
    } else {
        freya_a64_add_imm(gen, TOP, SLOTS,
                          (size_t)site->base * 32, 17);
        emit_load_retain(gen, 0);
    }
    for (i = 0; i < argc; i++) {
        freya_a64_add_imm(gen, 9, SLOTS,
                          (dynamic_slot + 1 + i) * 32, 17);
        freya_a64_add_imm(
            gen, 12, SLOTS,
            (site->base + 1 +
             (borrow ? freya_jit_borrow_snapshot_count(
                           site->borrow_decl)
                     : 0) +
             i) *
                32,
            17);
        freya_a64_ldp(gen, 10, 11, 9, 0);
        freya_a64_stp(gen, 10, 11, 12, 0);
        freya_a64_ldp(gen, 10, 11, 9, 16);
        freya_a64_stp(gen, 10, 11, 12, 16);
    }
    if (mutable_self) {
        freya_a64_add_imm(gen, 9, SLOTS, dynamic_slot * 32, 17);
        freya_a64_add_imm(gen, 12, SLOTS,
                          (site->base + site->aux) * 32, 17);
        freya_a64_ldp(gen, 10, 11, 9, 0);
        freya_a64_stp(gen, 10, 11, 12, 0);
        freya_a64_ldp(gen, 10, 11, 9, 16);
        freya_a64_stp(gen, 10, 11, 12, 16);
        freya_a64_stp(gen, 31, 31, 9, 0);
        freya_a64_stp(gen, 31, 31, 9, 16);
        if (borrow) {
            /* Tag the kept dynamic value with the borrow
               marker naming the self slot. */
            freya_a64_mov_imm32(
                gen, 10,
                FREYA_JIT_DYNAMIC_BORROW_TAG | site->base);
            freya_a64_str_w(gen, 10, 12, 4);
        }
    } else {
        freya_a64_add_imm(gen, 9, SLOTS, dynamic_slot * 32, 17);
        emit_release_slot_x9(gen);
    }
    freya_a64_add_imm(gen, TOP, SLOTS, dynamic_slot * 32, 17);
    done = freya_a64_b_local(gen);
    for (i = 0; i < miss_count; i++) {
        freya_a64_patch_here(gen, miss[i]);
    }
    if (site->miss_offset != 0) {
        freya_a64_b_to(gen, site->miss_offset);
    } else {
        emit_helper_call(gen, (uintptr_t)&freya_jit_op_unary,
                         pack_op(FREYA_OPCODE_CALL_DYNAMIC, slot,
                                 argc, chunk->code[offset + 5]),
                         offset, locals, depth);
        freya_a64_b_to(gen, site->end_offset);
    }
    freya_a64_patch_here(gen, done);
}

/* Dynamic splice exit at a flagged CALL_DYNAMIC, mirroring
   emit_dynamic_exit in general.c: TAKE_LOCAL self plus the
   ordinary store into items[0] of the kept dynamic value,
   then release it, with the shared writeback helper as the
   authority while a sort comparator guard is active. */
static void emit_dynamic_exit(Gen *gen, size_t offset,
                              size_t locals, long depth,
                              const FreyaJitInlined *inlined) {
    const FreyaJitInlineSite *site = &inlined->sites[offset];
    size_t helper;
    if (inlined->inline_check[offset] == 9) {
        /* Borrowed exit, mirroring general.c: move self
           back into the void concrete slot, release the
           heap field snapshots in reverse field order,
           restore the shared marker, release the kept
           dynamic value. */
        freya_a64_add_imm(gen, 9, SLOTS,
                          (site->base + site->aux) * 32, 17);
        freya_a64_ldr(gen, 10, 9, 8);
        freya_a64_add_imm(gen, 10, 10, 40, 17);
        /* items[0] */
        freya_a64_add_imm(gen, 12, SLOTS,
                          (size_t)site->base * 32, 17);
        freya_a64_ldp(gen, 13, 14, 12, 0);
        freya_a64_stp(gen, 13, 14, 10, 0);
        freya_a64_ldp(gen, 13, 14, 12, 16);
        freya_a64_stp(gen, 13, 14, 10, 16);
        freya_a64_stp(gen, 31, 31, 12, 0);
        freya_a64_stp(gen, 31, 31, 12, 16);
        emit_borrow_snapshot_releases(gen, site);
        freya_a64_add_imm(gen, 9, SLOTS,
                          (site->base + site->aux) * 32, 17);
        freya_a64_mov_imm32(gen, 10, FREYA_VALUE_SHARED);
        freya_a64_str_w(gen, 10, 9, 4);
        emit_release_slot_x9(gen);
        return;
    }
    helper = emit_sort_guard_active_cbnz(gen);
    size_t next;
    freya_a64_add_imm(gen, 9, SLOTS, (size_t)site->base * 32,
                      17);
    emit_take_local(gen, FREYA_JIT_KIND_UNKNOWN);
    freya_a64_add_imm(gen, 9, SLOTS,
                      (site->base + site->aux) * 32, 17);
    freya_a64_ldr(gen, 9, 9, 8);
    freya_a64_add_imm(gen, 9, 9, 40, 17); /* items[0] */
    emit_store_top_x9(gen);
    freya_a64_add_imm(gen, 9, SLOTS,
                      (site->base + site->aux) * 32, 17);
    emit_release_slot_x9(gen);
    next = freya_a64_b_local(gen);
    freya_a64_patch_here(gen, helper);
    emit_helper_call(gen, (uintptr_t)&freya_jit_op_dynamic_writeback,
                     (uint64_t)site->base |
                         ((uint64_t)(site->base + site->aux) << 16),
                     offset, locals, depth);
    freya_a64_patch_here(gen, next);
}

/* LOAD_PATH inline, mirroring emit_load_path in general.c: a
   short mixed field/index/payload walk borrowing intermediates
   from the root local, retaining only the final value, with
   kind and bounds checks falling back to the shared handler
   with the index operands intact. A following ENUM_TAG,
   ENUM_PAYLOAD, or FIELD_LOAD that is not a jump target fuses
   into the walk; the helper fallback falls through to it.
   ENUM_TAG_PATH is the tag fusion as its own instruction:
   its helper fallback calls the shared tag handler and
   falls through to the next instruction. */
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
       array declines to the helper, which resolves the
       backing behind the shell. */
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
    freya_a64_add_imm(gen, 9, SLOTS, (uint64_t)root * 32, 17);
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
        emit_deref_x9(gen);
        if (kind == 0) {
            size_t have;
            freya_a64_ldr_w(gen, 10, 9, 0);
            freya_a64_cmp_imm(gen, 10, FREYA_TYPE_STRUCT);
            have = freya_a64_b_cond(gen, FREYA_A64_EQ);
            freya_a64_cmp_imm(gen, 10, FREYA_TYPE_TUPLE);
            helper[helper_count++] =
                freya_a64_b_cond(gen, FREYA_A64_NE);
            freya_a64_patch_here(gen, have);
            freya_a64_ldr(gen, 9, 9, 16); /* field array */
            freya_a64_add_imm(gen, 9, 9, (uint64_t)field * 32,
                              17);
        } else if (kind == 2) {
            int final_payload =
                (fusion == FREYA_OPCODE_ENUM_PAYLOAD &&
                 i == steps) ||
                (fusion < 0 && i + 1 == steps);
            freya_a64_ldr_w(gen, 10, 9, 0);
            freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ENUM);
            helper[helper_count++] =
                freya_a64_b_cond(gen, FREYA_A64_NE);
            freya_a64_ldr_w(gen, 10, 9, 4); /* inline marker */
            if (!final_payload) {
                /* A slotted or fused payload is a real slot
                   the walk steps into; only an inline
                   intermediate payload takes the helper. */
                size_t slot_step = freya_a64_cbz_w(gen, 10);
                size_t fused_step =
                    emit_fused_marker_branch(gen, 10);
                helper[helper_count++] = freya_a64_b_local(gen);
                freya_a64_patch_here(gen, slot_step);
                freya_a64_patch_here(gen, fused_step);
                freya_a64_ldr(gen, 9, 9, 24); /* payload slot */
            } else {
                size_t slot_path = freya_a64_cbz_w(gen, 10);
                size_t fused_path =
                    emit_fused_marker_branch(gen, 10);
                /* Decode the inline payload into the result
                   slot over the consumed index operands.
                   The root local keeps its enumeration, so a
                   heap payload retains here. */
                freya_a64_ldr_w(gen, 10, 9, 4);
                freya_a64_sub_imm(gen, 13, 10, 1, 17);
                freya_a64_lsr_imm(gen, 13, 13, 5);
                /* SHARED form */
                emit_marker_kind_x10(gen);
                freya_a64_ldr(gen, 11, 9, 24); /* payload word */
                freya_a64_sub_imm(gen, 12, TOP,
                                  (uint64_t)indexes * 32, 17);
                freya_a64_str_w(gen, 10, 12, 0);
                freya_a64_str_w(gen, 13, 12, 4); /* SHARED form */
                freya_a64_str(gen, 11, 12, 8);
                {
                    size_t retain_done[4];
                    size_t r;
                    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_STRING);
                    retain_done[0] =
                        freya_a64_b_cond(gen, FREYA_A64_LO);
                    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_RANGE);
                    retain_done[1] =
                        freya_a64_b_cond(gen, FREYA_A64_EQ);
                    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_PTR);
                    retain_done[2] =
                        freya_a64_b_cond(gen, FREYA_A64_EQ);
                    freya_a64_ldr(gen, 10, 11, 0); /* refcount */
                    freya_a64_cmp_reg(gen, 10, 31);
                    retain_done[3] =
                        freya_a64_b_cond(gen, FREYA_A64_LT);
                    freya_a64_add_imm(gen, 10, 10, 1, 17);
                    freya_a64_str(gen, 10, 11, 0);
                    for (r = 0; r < 4; r++) {
                        freya_a64_patch_here(gen, retain_done[r]);
                    }
                }
                freya_a64_stp(gen, 31, 31, 12, 16);
                freya_a64_add_imm(gen, TOP, 12, 32, 17);
                if (fusion >= 0) {
                    freya_a64_b_to(gen, after_fusion);
                } else {
                    inline_done = freya_a64_b_local(gen);
                }
                freya_a64_patch_here(gen, slot_path);
                freya_a64_patch_here(gen, fused_path);
                freya_a64_ldr(gen, 9, 9, 24); /* payload slot */
            }
        } else {
            int slot_disp = -(int)(indexes - index_pos) * 32;
            freya_a64_ldr_w(gen, 10, 9, 0);
            freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ARRAY);
            helper[helper_count++] =
                freya_a64_b_cond(gen, FREYA_A64_NE);
            freya_a64_ldr_w(gen, 10, 9, 4); /* SHARED form */
            freya_a64_cmp_imm(gen, 10, 1);
            helper[helper_count++] =
                freya_a64_b_cond(gen, FREYA_A64_EQ);
            freya_a64_ldur_w(gen, 10, TOP, slot_disp);
            freya_a64_cmp_imm(gen, 10, FREYA_TYPE_INTEGER);
            helper[helper_count++] =
                freya_a64_b_cond(gen, FREYA_A64_NE);
            freya_a64_ldr(gen, 10, 9, 8); /* array object */
            freya_a64_ldur(gen, 11, TOP, slot_disp + 8);
            freya_a64_ldr(gen, 12, 10, 8); /* length */
            freya_a64_cmp_reg(gen, 11, 12);
            helper[helper_count++] =
                freya_a64_b_cond(gen, FREYA_A64_HS);
            freya_a64_add_imm(gen, 9, 10, 40, 17); /* items */
            freya_a64_lsl_imm(gen, 11, 11, 5);
            freya_a64_alu_reg(gen, FREYA_A64_ADD, 9, 9, 11);
            index_pos++;
        }
    }
    if (fusion == FREYA_OPCODE_ENUM_TAG) {
        emit_deref_x9(gen);
        freya_a64_ldr_w(gen, 10, 9, 0);
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ENUM);
        helper[helper_count++] =
            freya_a64_b_cond(gen, FREYA_A64_NE);
    }
    if (indexes > 0) {
        freya_a64_sub_imm(gen, TOP, TOP,
                          (uint64_t)indexes * 32, 17);
    }
    if (fusion == FREYA_OPCODE_ENUM_TAG) {
        freya_a64_ldr(gen, 11, 9, 16); /* variant */
        freya_a64_mov_imm32(gen, 10, FREYA_TYPE_INTEGER);
        freya_a64_str_w(gen, 10, TOP, 0);
        freya_a64_str(gen, 11, TOP, 8);
        freya_a64_stp(gen, 31, 31, TOP, 16);
        freya_a64_add_imm(gen, TOP, TOP, 32, 17);
    } else {
        emit_load_retain(gen, 1);
    }
    if (fusion >= 0) {
        freya_a64_b_to(gen, after_fusion);
        next = 0;
    } else {
        next = freya_a64_b_local(gen);
    }
    for (i = 0; i < helper_count; i++) {
        freya_a64_patch_here(gen, helper[i]);
    }
    emit_helper_call(
        gen, (uintptr_t)&freya_jit_op_build,
        pack_op(tag_path ? FREYA_OPCODE_ENUM_TAG_PATH
                         : FREYA_OPCODE_LOAD_PATH,
                root, steps, 0),
        offset, locals, depth);
    if (fusion < 0) {
        freya_a64_patch_here(gen, next);
        if (inline_done != 0) {
            freya_a64_patch_here(gen, inline_done);
        }
    }
    return 1;
}

/* Field and payload walk shared by TAKE_PATH and the
   promoted LOAD_REFERENCE_PATH, mirroring
   emit_field_payload_walk in general.c: borrow every
   intermediate slot from the root local and leave the
   destination slot in x9. The take form branches to the
   shared handler on a capture or reference cell at any
   place; the reference form dereferences cells on the
   way in and leaves the destination for the caller to
   prove already promoted. An inline payload, a kind the
   walk does not step into, an index step, and a longer
   walk take the handler with the operands intact. The
   helper list holds at most 34 branches at eight steps. */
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
    freya_a64_add_imm(gen, 9, SLOTS, (uint64_t)root * 32, 17);
    for (i = 0; i <= steps; i++) {
        uint8_t kind;
        uint16_t field = 0;
        if (reference) {
            if (i < steps) {
                emit_deref_x9(gen);
            }
        } else {
            freya_a64_ldr_w(gen, 10, 9, 0);
            freya_a64_cmp_imm(gen, 10, FREYA_TYPE_CELL);
            helper[(*helper_count)++] =
                freya_a64_b_cond(gen, FREYA_A64_EQ);
            freya_a64_cmp_imm(gen, 10, FREYA_TYPE_REFERENCE);
            helper[(*helper_count)++] =
                freya_a64_b_cond(gen, FREYA_A64_EQ);
        }
        if (i == steps) {
            break;
        }
        kind = chunk->code[offset + 5 + i * 3];
        field = freya_jit_read_u16(chunk, offset + 6 + i * 3);
        if (reference) {
            freya_a64_ldr_w(gen, 10, 9, 0);
        }
        if (kind == 0) {
            size_t have;
            freya_a64_cmp_imm(gen, 10, FREYA_TYPE_STRUCT);
            have = freya_a64_b_cond(gen, FREYA_A64_EQ);
            freya_a64_cmp_imm(gen, 10, FREYA_TYPE_TUPLE);
            helper[(*helper_count)++] =
                freya_a64_b_cond(gen, FREYA_A64_NE);
            freya_a64_patch_here(gen, have);
            freya_a64_ldr(gen, 9, 9, 16); /* field array */
            freya_a64_add_imm(gen, 9, 9, (uint64_t)field * 32,
                              17);
        } else {
            freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ENUM);
            helper[(*helper_count)++] =
                freya_a64_b_cond(gen, FREYA_A64_NE);
            freya_a64_ldr_w(gen, 10, 9, 4); /* inline marker */
            {
                /* A slotted or fused payload is a real slot
                   the walk steps into; only an inline
                   payload takes the helper. */
                size_t slot_step = freya_a64_cbz_w(gen, 10);
                size_t fused_step =
                    emit_fused_marker_branch(gen, 10);
                helper[(*helper_count)++] =
                    freya_a64_b_local(gen);
                freya_a64_patch_here(gen, slot_step);
                freya_a64_patch_here(gen, fused_step);
            }
            freya_a64_ldr(gen, 9, 9, 24); /* payload slot */
        }
    }
    return 1;
}

/* TAKE_PATH inline, mirroring emit_take_path in
   general.c: move the final value to the operand top and
   zero its place. Returns 1 when emitted. */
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
    freya_a64_ldr_w(gen, 10, 9, 0);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ENUM);
    {
        size_t move_path = freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_ldr_w(gen, 10, 9, 4); /* inline marker */
        helper[helper_count++] =
            emit_fused_marker_branch(gen, 10);
        freya_a64_patch_here(gen, move_path);
    }
    freya_a64_ldp(gen, 10, 11, 9, 0);
    freya_a64_stp(gen, 10, 11, TOP, 0);
    freya_a64_ldp(gen, 10, 11, 9, 16);
    freya_a64_stp(gen, 10, 11, TOP, 16);
    freya_a64_stp(gen, 31, 31, 9, 0);
    freya_a64_stp(gen, 31, 31, 9, 16);
    freya_a64_add_imm(gen, TOP, TOP, 32, 17);
    next = freya_a64_b_local(gen);
    for (i = 0; i < helper_count; i++) {
        freya_a64_patch_here(gen, helper[i]);
    }
    emit_helper_call(
        gen, (uintptr_t)&freya_jit_op_build,
        pack_op(FREYA_OPCODE_TAKE_PATH, root, steps, 0), offset,
        locals, depth);
    freya_a64_patch_here(gen, next);
    return 1;
}

/* LOAD_REFERENCE_PATH inline for an already promoted
   place, mirroring emit_load_reference_path in
   general.c: walk to the destination, unwrap one
   capture cell as the shared handler does, and push a
   retained copy of the reference cell it already holds.
   A destination not yet promoted, an inline payload, an
   index step, and a longer walk take the handler with
   the operands intact. Returns 1 when emitted. */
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
    freya_a64_ldr_w(gen, 10, 9, 0);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_CELL);
    not_cell = freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_ldr(gen, 9, 9, 8); /* capture cell object */
    freya_a64_add_imm(gen, 9, 9, 40, 17); /* items */
    freya_a64_patch_here(gen, not_cell);
    freya_a64_ldr_w(gen, 10, 9, 0);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_REFERENCE);
    helper[helper_count++] =
        freya_a64_b_cond(gen, FREYA_A64_NE);
    emit_load_retain(gen, 0);
    next = freya_a64_b_local(gen);
    for (i = 0; i < helper_count; i++) {
        freya_a64_patch_here(gen, helper[i]);
    }
    emit_helper_call(
        gen, (uintptr_t)&freya_jit_op_build,
        pack_op(FREYA_OPCODE_LOAD_REFERENCE_PATH, root, steps, 0),
        offset, locals, depth);
    freya_a64_patch_here(gen, next);
    return 1;
}

/* Jump to the shared handler while a sort comparator guard
   is active, mirroring emit_sort_guard_active_jcc in
   general.c. Returns the jump position to patch. */
static size_t emit_sort_guard_active_cbnz(Gen *gen) {
    freya_a64_ldr(gen, 9, CTX, 80); /* sort guard pointer */
    freya_a64_ldr(gen, 10, 9, 0);
    return freya_a64_cbnz(gen, 10);
}

/* One-step store inline, mirroring emit_store_path in
   general.c: a field step stores the operand top, an index
   step checks the root and index kinds and the bounds and
   stores the value below the index, with the shared handler
   as the fallback for any failed check. */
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
        size_t helper = emit_sort_guard_active_cbnz(gen);
        size_t next;
        freya_a64_add_imm(gen, 9, SLOTS, (uint64_t)root * 32,
                          17);
        emit_deref_x9(gen);
        freya_a64_ldr(gen, 9, 9, 16); /* field array */
        freya_a64_add_imm(gen, 9, 9, (uint64_t)field * 32, 17);
        if (opcode != FREYA_OPCODE_STORE_PATH_RAW) {
            emit_deref_x9(gen);
        }
        emit_store_top_x9(gen);
        next = freya_a64_b_local(gen);
        freya_a64_patch_here(gen, helper);
        emit_helper_call(
            gen, (uintptr_t)&freya_jit_op_build,
            pack_op(opcode, root, steps, 0), offset, locals,
            depth);
        freya_a64_patch_here(gen, next);
        return 1;
    }
    if (chunk->code[offset + 5] == 1) {
        size_t helper[6];
        size_t next;
        size_t i;
        helper[5] = emit_sort_guard_active_cbnz(gen);
        freya_a64_add_imm(gen, 9, SLOTS, (uint64_t)root * 32,
                          17);
        emit_deref_x9(gen);
        freya_a64_ldr_w(gen, 10, 9, 0); /* root kind */
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ARRAY);
        helper[0] = freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_ldr_w(gen, 10, 9, 4); /* SHARED form */
        freya_a64_cmp_imm(gen, 10, 1);
        helper[3] = freya_a64_b_cond(gen, FREYA_A64_EQ);
        freya_a64_ldur_w(gen, 10, TOP, -32); /* index kind */
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_INTEGER);
        helper[1] = freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_ldr(gen, 10, 9, 8);       /* array object */
        freya_a64_ldr(gen, 12, 10, 0);      /* refcount */
        freya_a64_cmp_imm(gen, 12, 1);
        helper[4] = freya_a64_b_cond(gen, FREYA_A64_NE);
        /* An aliased bare spine copy-on-writes in the
           helper, never here. */
        freya_a64_ldur(gen, 11, TOP, -24);  /* index payload */
        freya_a64_ldr(gen, 12, 10, 8);      /* length */
        freya_a64_cmp_reg(gen, 11, 12);
        helper[2] = freya_a64_b_cond(gen, FREYA_A64_HS);
        freya_a64_add_imm(gen, 9, 10, 40, 17); /* items */
        freya_a64_lsl_imm(gen, 11, 11, 5);
        freya_a64_alu_reg(gen, FREYA_A64_ADD, 9, 9, 11);
        if (opcode != FREYA_OPCODE_STORE_PATH_RAW) {
            emit_deref_x9(gen);
        }
        emit_store_value_x9(gen, -64, 64);
        next = freya_a64_b_local(gen);
        for (i = 0; i < 6; i++) {
            freya_a64_patch_here(gen, helper[i]);
        }
        emit_helper_call(
            gen, (uintptr_t)&freya_jit_op_build,
            pack_op(opcode, root, steps, 0), offset, locals,
            depth);
        freya_a64_patch_here(gen, next);
        return 1;
    }
    return 0;
}

static void emit_push_scalar(Gen *gen, FreyaTypeKind kind,
                             int64_t payload) {
    freya_a64_stp(gen, 31, 31, TOP, 0);
    freya_a64_stp(gen, 31, 31, TOP, 16);
    freya_a64_mov_imm32(gen, 9, (uint32_t)kind);
    freya_a64_str_w(gen, 9, TOP, 0);
    freya_a64_mov_imm64(gen, 9, (uint64_t)payload);
    freya_a64_str(gen, 9, TOP, 8);
    freya_a64_add_imm(gen, TOP, TOP, 32, 17);
}

/* Store x9 as the result in the left operand slot after a binary
   operation: pop one slot, write kind and payload, zero the
   rest. */
static void emit_binary_result(Gen *gen, FreyaTypeKind kind) {
    freya_a64_sub_imm(gen, TOP, TOP, 32, 17);
    freya_a64_mov_imm32(gen, 11, (uint32_t)kind);
    freya_a64_stur_w(gen, 11, TOP, -32);
    freya_a64_stur(gen, 9, TOP, -24);
    freya_a64_stur(gen, 31, TOP, -16);
    freya_a64_stur(gen, 31, TOP, -8);
}

/* Address of local slot into x9. */
static void emit_local_addr(Gen *gen, uint16_t slot) {
    freya_a64_add_imm(gen, 9, SLOTS, (uint64_t)slot * 32, 17);
}


/* Peephole fusions, mirroring the x86-64 general emitter: the
   fused sequence checks the operand kind at runtime and jumps
   to the unfused instruction emission when the check fails. */
static int next_is(const FreyaChunk *chunk, size_t ip,
                   const uint8_t *is_target, FreyaOpcode opcode) {
    return ip < chunk->count && !is_target[ip] &&
           (FreyaOpcode)chunk->code[ip] == opcode;
}

static int integer_compare_cond(FreyaOpcode opcode) {
    switch (opcode) {
    case FREYA_OPCODE_EQ_INTEGER:
    case FREYA_OPCODE_EQ_BOOLEAN: return FREYA_A64_EQ;
    case FREYA_OPCODE_NE_INTEGER:
    case FREYA_OPCODE_NE_BOOLEAN: return FREYA_A64_NE;
    case FREYA_OPCODE_LT_INTEGER: return FREYA_A64_LT;
    case FREYA_OPCODE_LE_INTEGER: return FREYA_A64_LE;
    case FREYA_OPCODE_GT_INTEGER: return FREYA_A64_GT;
    default: return FREYA_A64_GE;
    }
}

static void emit_branch_if_false(Gen *gen, int cond, size_t target) {
    size_t over_pos = freya_a64_b_cond(gen, cond);
    freya_a64_b_to(gen, target);
    freya_a64_patch_here(gen, over_pos);
}

static void emit_cmp_const(Gen *gen, int reg, int64_t bits) {
    if (bits >= 0 && bits <= 4095) {
        freya_a64_cmp_imm(gen, reg, (uint32_t)bits);
    } else if (bits < 0 && bits >= -4095) {
        freya_a64_cmn_imm(gen, reg, (uint32_t)-bits);
    } else {
        freya_a64_mov_imm64(gen, 10, (uint64_t)bits);
        freya_a64_cmp_reg(gen, reg, 10);
    }
}

/* adds/subs reg, reg, bits with overflow flags set. */
static void emit_add_const(Gen *gen, int reg, int64_t bits,
                           int subtract) {
    if (bits >= 0 && bits <= 4095) {
        if (subtract) {
            freya_a64_subs_imm(gen, reg, reg, (uint32_t)bits);
        } else {
            freya_a64_adds_imm(gen, reg, reg, (uint32_t)bits);
        }
    } else if (bits < 0 && bits >= -4095) {
        if (subtract) {
            freya_a64_adds_imm(gen, reg, reg, (uint32_t)-bits);
        } else {
            freya_a64_subs_imm(gen, reg, reg, (uint32_t)-bits);
        }
    } else {
        freya_a64_mov_imm64(gen, 10, (uint64_t)bits);
        freya_a64_alu_reg(gen,
                          subtract ? FREYA_A64_SUBS : FREYA_A64_ADDS,
                          reg, reg, 10);
    }
}

/* CONST k; integer binary-op or comparison. ip points at the
   operation, whose unfused emission follows in the loop. The
   fused sequence never materializes the constant as an operand
   slot, so its error stub reports the depth at the CONST: that
   is the exact owned top the wrapper releases, and claiming
   one more slot would release uninitialized or stale buffer
   contents. The local-update fusion below follows the same
   rule at its LOAD_LOCAL. */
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
        freya_a64_ldur_w(gen, 10, TOP, -32);
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_INTEGER);
        normal = freya_a64_b_cond(gen, FREYA_A64_NE);
    }
    freya_a64_ldur(gen, 9, TOP, -24);              /* left payload */
    if (freya_jit_is_integer_compare(opcode)) {
        emit_cmp_const(gen, 9, bits);
        if (next_is(chunk, ip + 1, is_target,
                    FREYA_OPCODE_JUMP_IF_FALSE) &&
            ip + 6 < chunk->count) {
            int64_t target = (int64_t)ip + 6 +
                             freya_jit_read_i32(chunk, ip + 2);
            freya_a64_sub_imm(gen, TOP, TOP, 32, 17);
            emit_branch_if_false(gen, integer_compare_cond(opcode),
                                 (size_t)target);
            freya_a64_b_to(gen, ip + 6);
        } else {
            freya_a64_cset(gen, 9, integer_compare_cond(opcode));
            freya_a64_mov_imm32(gen, 11, FREYA_TYPE_BOOLEAN);
            freya_a64_stur_w(gen, 11, TOP, -32);
            freya_a64_stur(gen, 9, TOP, -24);
            freya_a64_stur(gen, 31, TOP, -16);
            freya_a64_stur(gen, 31, TOP, -8);
            freya_a64_b_to(gen, ip + 1);
        }
    } else if (opcode == FREYA_OPCODE_ADD_INTEGER ||
               opcode == FREYA_OPCODE_SUB_INTEGER) {
        emit_add_const(gen, 9, bits,
                       opcode == FREYA_OPCODE_SUB_INTEGER);
        emit_cond_error(gen, FREYA_A64_VS, FREYA_JIT_ERROR_OVERFLOW,
                        ip, locals, depth);
        freya_a64_stur(gen, 9, TOP, -24);
        freya_a64_b_to(gen, ip + 1);
    } else if (opcode == FREYA_OPCODE_MUL_INTEGER) {
        freya_a64_mov_imm64(gen, 10, (uint64_t)bits);
        freya_a64_alu_reg(gen, FREYA_A64_MUL, 12, 9, 10);
        freya_a64_alu_reg(gen, FREYA_A64_SMULH, 11, 9, 10);
        freya_a64_cmp_asr(gen, 11, 12, 63);
        emit_cond_error(gen, FREYA_A64_NE, FREYA_JIT_ERROR_OVERFLOW,
                        ip, locals, depth);
        freya_a64_stur(gen, 12, TOP, -24);
        freya_a64_b_to(gen, ip + 1);
    } else if (opcode == FREYA_OPCODE_BIT_AND_INTEGER ||
               opcode == FREYA_OPCODE_BIT_OR_INTEGER ||
               opcode == FREYA_OPCODE_BIT_XOR_INTEGER) {
        freya_a64_mov_imm64(gen, 10, (uint64_t)bits);
        freya_a64_alu_reg(gen,
                          opcode == FREYA_OPCODE_BIT_AND_INTEGER
                              ? FREYA_A64_AND
                              : opcode == FREYA_OPCODE_BIT_OR_INTEGER
                                    ? FREYA_A64_ORR
                                    : FREYA_A64_EOR,
                          9, 9, 10);
        freya_a64_stur(gen, 9, TOP, -24);
        freya_a64_b_to(gen, ip + 1);
    } else if (opcode == FREYA_OPCODE_DIV_INTEGER ||
               opcode == FREYA_OPCODE_MOD_INTEGER) {
        freya_a64_mov_imm64(gen, 10, (uint64_t)bits);
        if (opcode == FREYA_OPCODE_DIV_INTEGER) {
            freya_a64_alu_reg(gen, FREYA_A64_SDIV, 9, 9, 10);
        } else {
            freya_a64_alu_reg(gen, FREYA_A64_SDIV, 11, 9, 10);
            freya_a64_msub(gen, 9, 11, 10, 9);
        }
        freya_a64_stur(gen, 9, TOP, -24);
        freya_a64_b_to(gen, ip + 1);
    } else {                                       /* shifts */
        if (opcode == FREYA_OPCODE_SHL_INTEGER) {
            freya_a64_lsl_imm(gen, 9, 9, (int)bits);
        } else {
            freya_a64_asr_imm(gen, 9, 9, (int)bits);
        }
        freya_a64_stur(gen, 9, TOP, -24);
        freya_a64_b_to(gen, ip + 1);
    }
    if (!left_proven_integer) {
        freya_a64_patch_here(gen, normal);
        emit_push_scalar(gen, FREYA_TYPE_INTEGER, bits);
        freya_a64_b_to(gen, ip); /* unfused op */
    }
    return 1;
}

/* LOAD_LOCAL x; CONST k; ADD/SUB; STORE_LOCAL x. ip points at
   the CONST. */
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
    emit_local_addr(gen, slot); /* x9 = &local */
    normal = 0;
    if (!slot_proven_integer) {
        freya_a64_ldr_w(gen, 10, 9, 0);
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_INTEGER);
        normal = freya_a64_b_cond(gen, FREYA_A64_NE);
    }
    freya_a64_ldr(gen, 11, 9, 8);                  /* payload */
    emit_add_const(gen, 11, bits, opcode == FREYA_OPCODE_SUB_INTEGER);
    emit_cond_error(gen, FREYA_A64_VS, FREYA_JIT_ERROR_OVERFLOW,
                    ip + 3, locals, depth);
    freya_a64_str(gen, 11, 9, 8);
    freya_a64_b_to(gen, ip + 7); /* after store */
    if (!slot_proven_integer) {
        freya_a64_patch_here(gen, normal);
    }
    return 1;
}


/* Specialized stack-top helper calls, mirroring the x86-64
   general emitter. */
static void emit_sp_call_imm(Gen *gen, uintptr_t helper,
                             uint32_t operand) {
    freya_a64_mov_reg(gen, 0, TOP);
    freya_a64_mov_imm32(gen, 1, operand);
    emit_call(gen, helper);
}

static void emit_sp_call_none(Gen *gen, uintptr_t helper) {
    freya_a64_mov_reg(gen, 0, TOP);
    emit_call(gen, helper);
}

/* Helper(sp, &local[slot]), mirroring the x86-64 emitter. */
static void emit_sp_call_slot(Gen *gen, uintptr_t helper,
                              uint16_t slot) {
    freya_a64_mov_reg(gen, 0, TOP);
    freya_a64_add_imm(gen, 1, SLOTS, (uint64_t)slot * 32, 17);
    emit_call(gen, helper);
}

static void emit_sp_call_ptr_imm(Gen *gen, uintptr_t helper,
                                 uintptr_t pointer, uint32_t operand) {
    freya_a64_mov_reg(gen, 0, TOP);
    freya_a64_mov_imm64(gen, 1, (uint64_t)pointer);
    freya_a64_mov_imm32(gen, 2, operand);
    emit_call(gen, helper);
}

static void emit_sp_call_struct(Gen *gen, uintptr_t helper,
                                uintptr_t decl, uintptr_t fields,
                                uint32_t count) {
    freya_a64_mov_reg(gen, 0, TOP);
    freya_a64_mov_imm64(gen, 1, (uint64_t)decl);
    freya_a64_mov_imm64(gen, 2, (uint64_t)fields);
    freya_a64_mov_imm32(gen, 3, count);
    emit_call(gen, helper);
}

/* Inline ENUM_TAG, ENUM_PAYLOAD, and FIELD_LOAD on the owned
   operand top, mirroring general.c: kind check with the
   specialized helper as fallback, retain the extracted value
   before releasing the base copy held on the native stack. */
static void emit_copy_top_to_native_temp(Gen *gen) {
    freya_a64_sub_imm(gen, SP, SP, 32, 17);
    freya_a64_ldp(gen, 10, 11, TOP, -32);
    freya_a64_stp(gen, 10, 11, SP, 0);
    freya_a64_ldp(gen, 10, 11, TOP, -16);
    freya_a64_stp(gen, 10, 11, SP, 16);
}

static void emit_release_native_temp(Gen *gen) {
    freya_a64_add_imm(gen, 0, SP, 0, 17); /* mov x0, sp */
    emit_call(gen, (uintptr_t)&freya_jit_release_slot);
    freya_a64_add_imm(gen, SP, SP, 32, 17);
}

static void emit_enum_tag_inline(Gen *gen) {
    size_t helper;
    size_t next;
    size_t release_path;
    size_t fallback[8];
    size_t fallback_count = 0;
    size_t f;
    freya_a64_ldur_w(gen, 10, TOP, -32);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ENUM);
    helper = freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_ldur_w(gen, 10, TOP, -28); /* inline marker */
    release_path = freya_a64_cbz_w(gen, 10);
    /* Inline payload: release it in place when that
       finishes inline, mirroring general.c; otherwise the
       release path below takes the enum intact. */
    emit_release_easy(gen, -28, -8, 1, fallback, &fallback_count);
    freya_a64_ldur(gen, 11, TOP, -16); /* variant */
    freya_a64_mov_imm32(gen, 10, FREYA_TYPE_INTEGER);
    freya_a64_stur_w(gen, 10, TOP, -32);
    freya_a64_stur_w(gen, 31, TOP, -28);
    freya_a64_stur(gen, 11, TOP, -24);
    freya_a64_stp(gen, 31, 31, TOP, -16);
    next = freya_a64_b_local(gen);
    freya_a64_patch_here(gen, release_path);
    for (f = 0; f < fallback_count; f++) {
        freya_a64_patch_here(gen, fallback[f]);
    }
    freya_a64_sub_imm(gen, SP, SP, 48, 17);
    freya_a64_ldur(gen, 10, TOP, -16); /* variant */
    freya_a64_str(gen, 10, SP, 32);
    freya_a64_ldp(gen, 10, 11, TOP, -32);
    freya_a64_stp(gen, 10, 11, SP, 0);
    freya_a64_ldp(gen, 10, 11, TOP, -16);
    freya_a64_stp(gen, 10, 11, SP, 16);
    freya_a64_add_imm(gen, 0, SP, 0, 17); /* mov x0, sp */
    emit_call(gen, (uintptr_t)&freya_jit_release_slot);
    freya_a64_ldr(gen, 11, SP, 32); /* variant */
    freya_a64_add_imm(gen, SP, SP, 48, 17);
    freya_a64_mov_imm32(gen, 10, FREYA_TYPE_INTEGER);
    freya_a64_stur_w(gen, 10, TOP, -32);
    freya_a64_stur(gen, 11, TOP, -24);
    freya_a64_stp(gen, 31, 31, TOP, -16);
    {
        size_t next2 = freya_a64_b_local(gen);
        freya_a64_patch_here(gen, helper);
        emit_sp_call_none(gen, (uintptr_t)&freya_jit_enum_tag);
        freya_a64_patch_here(gen, next2);
    }
    freya_a64_patch_here(gen, next);
}

static void emit_extract_top_inline(Gen *gen) {
    emit_copy_top_to_native_temp(gen);
    freya_a64_sub_imm(gen, TOP, TOP, 32, 17);
    emit_load_retain(gen, 1);
    emit_release_native_temp(gen);
}

static void emit_enum_payload_inline(Gen *gen) {
    size_t helper;
    size_t next;
    size_t slot_path;
    size_t fused_path;
    freya_a64_ldur_w(gen, 10, TOP, -32);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ENUM);
    helper = freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_ldur_w(gen, 10, TOP, -28); /* inline marker */
    slot_path = freya_a64_cbz_w(gen, 10);
    fused_path = emit_fused_marker_branch(gen, 10);
    /* Decode the inline payload in place. */
    freya_a64_ldur_w(gen, 10, TOP, -28);
    freya_a64_sub_imm(gen, 12, 10, 1, 17);
    freya_a64_lsr_imm(gen, 12, 12, 5); /* SHARED form */
    emit_marker_kind_x10(gen);
    freya_a64_ldur(gen, 11, TOP, -8); /* payload bits */
    freya_a64_stur_w(gen, 10, TOP, -32);
    freya_a64_stur_w(gen, 12, TOP, -28); /* SHARED form */
    freya_a64_stur(gen, 11, TOP, -24);
    freya_a64_stp(gen, 31, 31, TOP, -16);
    next = freya_a64_b_local(gen);
    freya_a64_patch_here(gen, slot_path);
    freya_a64_patch_here(gen, fused_path);
    freya_a64_ldur(gen, 9, TOP, -8); /* payload slot */
    emit_extract_top_inline(gen);
    {
        size_t next2 = freya_a64_b_local(gen);
        freya_a64_patch_here(gen, helper);
        emit_sp_call_none(gen, (uintptr_t)&freya_jit_enum_payload);
        freya_a64_patch_here(gen, next2);
    }
    freya_a64_patch_here(gen, next);
}

/* Inline BUILD_ENUM for a single-word payload, mirroring
   emit_build_enum_inline in general.c. */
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
    freya_a64_ldur_w(gen, 10, TOP, -32); /* payload kind */
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ARRAY);
    inline_path[0] = freya_a64_b_cond(gen, FREYA_A64_LS);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_FUNCTION);
    inline_path[1] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ITERATOR);
    helper[0] = freya_a64_b_cond(gen, FREYA_A64_LO);
    /* struct, enum, range, tuple */
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_PTR);
    inline_path[2] = freya_a64_b_cond(gen, FREYA_A64_LS);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_CALLBACK);
    inline_path[3] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    helper[1] = freya_a64_b_local(gen);
    for (i = 0; i < 4; i++) {
        freya_a64_patch_here(gen, inline_path[i]);
    }
    freya_a64_ldur(gen, 11, TOP, -24); /* payload word */
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_BOOLEAN);
    not_bool = freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_cmp_reg(gen, 11, 31);
    freya_a64_cset(gen, 11, FREYA_A64_NE);
    freya_a64_patch_here(gen, not_bool);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_I32);
    not_i32 = freya_a64_b_cond(gen, FREYA_A64_NE);
    /* sxtw x11, w11 */
    freya_a64_insn(gen, UINT32_C(0x93407c00) | (11u << 5) | 11u);
    freya_a64_patch_here(gen, not_i32);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_U32);
    not_u32 = freya_a64_b_cond(gen, FREYA_A64_NE);
    /* uxtw x11, w11 */
    freya_a64_insn(gen, UINT32_C(0xd3407c00) | (11u << 5) | 11u);
    freya_a64_patch_here(gen, not_u32);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_CHARACTER);
    not_char = freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_insn(gen, UINT32_C(0xd3407c00) | (11u << 5) | 11u);
    freya_a64_patch_here(gen, not_char);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_VOID);
    not_void = freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_mov_reg(gen, 11, 31);
    freya_a64_patch_here(gen, not_void);
    /* A SHARED array, map, set, or dynamic payload adds
       the marker offset, mirroring general.c; the form
       word is read before the marker overwrites it. */
    {
        size_t shared[3];
        size_t marker;
        size_t not_shared;
        size_t s;
        freya_a64_ldur_w(gen, 12, TOP, -28); /* SHARED form */
        freya_a64_cmp_imm(gen, 12, 1);
        marker = freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ARRAY);
        shared[0] = freya_a64_b_cond(gen, FREYA_A64_EQ);
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_MAP);
        shared[1] = freya_a64_b_cond(gen, FREYA_A64_EQ);
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_SET);
        shared[2] = freya_a64_b_cond(gen, FREYA_A64_EQ);
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_DYNAMIC);
        not_shared = freya_a64_b_cond(gen, FREYA_A64_NE);
        for (s = 0; s < 3; s++) {
            freya_a64_patch_here(gen, shared[s]);
        }
        freya_a64_add_imm(gen, 10, 10, FREYA_ENUM_INLINE_SHARED,
                          17);
        freya_a64_patch_here(gen, not_shared);
        freya_a64_patch_here(gen, marker);
    }
    freya_a64_add_imm(gen, 10, 10, 1, 17);
    freya_a64_stur_w(gen, 10, TOP, -28); /* marker */
    freya_a64_mov_imm64(gen, 10, (uint64_t)decl);
    freya_a64_stur(gen, 10, TOP, -24);
    freya_a64_mov_imm64(gen, 10, variant);
    freya_a64_stur(gen, 10, TOP, -16);
    freya_a64_stur(gen, 11, TOP, -8); /* payload word */
    freya_a64_mov_imm32(gen, 10, FREYA_TYPE_ENUM);
    freya_a64_stur_w(gen, 10, TOP, -32);
    next = freya_a64_b_local(gen);
    freya_a64_patch_here(gen, helper[0]);
    freya_a64_patch_here(gen, helper[1]);
    emit_sp_call_ptr_imm(gen, (uintptr_t)&freya_jit_build_enum,
                         decl, variant);
    freya_a64_patch_here(gen, next);
}

static void emit_field_load_inline(Gen *gen, uint16_t field) {
    size_t helper;
    size_t have;
    size_t next;
    freya_a64_ldur_w(gen, 10, TOP, -32);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_STRUCT);
    have = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_TUPLE);
    helper = freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_patch_here(gen, have);
    freya_a64_ldur(gen, 9, TOP, -16); /* field array */
    freya_a64_add_imm(gen, 9, 9, (uint64_t)field * 32, 17);
    emit_extract_top_inline(gen);
    next = freya_a64_b_local(gen);
    freya_a64_patch_here(gen, helper);
    emit_sp_call_imm(gen, (uintptr_t)&freya_jit_field_load, field);
    freya_a64_patch_here(gen, next);
}

static void emit_top_adjust(Gen *gen, long slots) {
    if (slots > 0) {
        freya_a64_sub_imm(gen, TOP, TOP, (uint64_t)slots * 32, 17);
    } else if (slots < 0) {
        freya_a64_add_imm(gen, TOP, TOP, (uint64_t)-slots * 32, 17);
    }
}

/* Inline array push for the uniquely owned receiver with
   spare capacity, mirroring emit_core_method_push_inline in
   general.c: the writeback slot and the receiver operand
   are the array's two owners, so the value operand moves
   into the spare slot and the receiver operand stays as
   the result. Every other shape takes the general helper
   with the operands intact. */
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
    freya_a64_ldr(gen, 9, CTX, 56); /* finalizers pointer */
    freya_a64_ldr(gen, 10, 9, 0);
    helper[helper_count++] = freya_a64_cbnz(gen, 10);
    helper[helper_count++] = emit_sort_guard_active_cbnz(gen);
    freya_a64_ldur_w(gen, 10, TOP, -64); /* receiver kind */
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ARRAY);
    helper[helper_count++] =
        freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_ldur_w(gen, 10, TOP, -60);
    /* SHARED form or fused tail: helper */
    freya_a64_cmp_imm(gen, 10, 0);
    helper[helper_count++] =
        freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_ldur(gen, 9, TOP, -56); /* array object */
    freya_a64_ldr(gen, 10, 9, 0);     /* refcount */
    freya_a64_cmp_imm(gen, 10, 2);
    helper[helper_count++] =
        freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_add_imm(gen, 12, SLOTS,
                      (uint64_t)writeback * 32, 17);
    freya_a64_ldr_w(gen, 10, 12, 0); /* writeback kind */
    freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ARRAY);
    helper[helper_count++] =
        freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_ldr(gen, 10, 12, 8); /* writeback array */
    freya_a64_cmp_reg(gen, 9, 10);
    helper[helper_count++] =
        freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_ldr(gen, 11, 9, 8);  /* length */
    freya_a64_ldr(gen, 10, 9, 32); /* capacity */
    freya_a64_cmp_reg(gen, 11, 10);
    helper[helper_count++] =
        freya_a64_b_cond(gen, FREYA_A64_HS);
    freya_a64_add_imm(gen, 12, 9, 40, 17); /* items */
    freya_a64_lsl_imm(gen, 10, 11, 5);
    freya_a64_alu_reg(gen, FREYA_A64_ADD, 12, 12, 10);
    freya_a64_ldp(gen, 10, 13, TOP, -32);
    freya_a64_stp(gen, 10, 13, 12, 0);
    freya_a64_ldp(gen, 10, 13, TOP, -16);
    freya_a64_stp(gen, 10, 13, 12, 16);
    freya_a64_add_imm(gen, 11, 11, 1, 17);
    freya_a64_str(gen, 11, 9, 8); /* length */
    freya_a64_sub_imm(gen, TOP, TOP, 32, 17);
    next = freya_a64_b_local(gen);
    for (i = 0; i < helper_count; i++) {
        freya_a64_patch_here(gen, helper[i]);
    }
    emit_helper_call(
        gen, (uintptr_t)&freya_jit_op_core_method,
        (uint64_t)method | ((uint64_t)argc << 16) |
            ((uint64_t)writeback << 32) |
            ((uint64_t)freya_jit_read_u16(chunk, offset + 7)
             << 48),
        offset, locals, depth);
    freya_a64_patch_here(gen, next);
    return 1;
}

/* Inline value_or and the is_some/is_none/is_success/
   is_failure tests for an enum receiver, mirroring
   emit_core_method_enum_inline in general.c: the general
   helper is a finalizer safepoint, so the inline form runs
   only when no finalizer is queued, the winning value
   transfers to the result slot, and the loser releases in
   place. A slotted (wider) payload takes the specialized
   stack-top helper, which transfers the winner out of the
   owned receiver instead of retaining a second copy, and
   generated code then drains any finalizer the loser
   release queued before the next instruction. Every other
   shape takes the general helper with the operands
   intact. */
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
    if (writeback != 0xFFFFu || (value_or && argc != 2) ||
        (!value_or && !variant_zero &&
         method != FREYA_CORE_OPTION_IS_NONE &&
         method != FREYA_CORE_RESULT_IS_FAILURE) ||
        (!value_or && argc != 1)) {
        return 0;
    }
    freya_a64_ldr(gen, 9, CTX, 56); /* finalizers pointer */
    freya_a64_ldr(gen, 10, 9, 0);
    helper[helper_count++] = freya_a64_cbnz(gen, 10);
    if (value_or) {
        size_t use_default;
        size_t done;
        freya_a64_ldur_w(gen, 10, TOP, -64); /* receiver kind */
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ENUM);
        helper[helper_count++] =
            freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_ldur_w(gen, 10, TOP, -60); /* inline marker */
        slotted = freya_a64_cbz_w(gen, 10);
        fused_slotted = emit_fused_marker_branch(gen, 10);
        freya_a64_ldur(gen, 10, TOP, -48); /* variant */
        use_default = freya_a64_cbnz(gen, 10);
        /* The payload wins and transfers; the default is
           the loser and releases in place. */
        emit_release_easy(gen, -32, -24, 0, helper,
                          &helper_count);
        freya_a64_ldur_w(gen, 10, TOP, -60); /* marker */
        freya_a64_sub_imm(gen, 12, 10, 1, 17);
        freya_a64_lsr_imm(gen, 12, 12, 5); /* SHARED form */
        emit_marker_kind_x10(gen);
        freya_a64_ldur(gen, 11, TOP, -40); /* payload word */
        freya_a64_stur_w(gen, 10, TOP, -64);
        freya_a64_stur_w(gen, 12, TOP, -60); /* SHARED form */
        freya_a64_stur(gen, 11, TOP, -56);
        freya_a64_stp(gen, 31, 31, TOP, -48);
        done = freya_a64_b_local(gen);
        freya_a64_patch_here(gen, use_default);
        /* The default wins and transfers; the payload is
           the loser and releases in place. */
        emit_release_easy(gen, -60, -40, 1, helper,
                          &helper_count);
        freya_a64_ldp(gen, 10, 11, TOP, -32);
        freya_a64_stp(gen, 10, 11, TOP, -64);
        freya_a64_ldp(gen, 10, 11, TOP, -16);
        freya_a64_stp(gen, 10, 11, TOP, -48);
        freya_a64_patch_here(gen, done);
        freya_a64_sub_imm(gen, TOP, TOP, 32, 17);
    } else {
        freya_a64_ldur_w(gen, 10, TOP, -32); /* receiver kind */
        freya_a64_cmp_imm(gen, 10, FREYA_TYPE_ENUM);
        helper[helper_count++] =
            freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_ldur_w(gen, 10, TOP, -28); /* inline marker */
        slotted = freya_a64_cbz_w(gen, 10);
        fused_slotted = emit_fused_marker_branch(gen, 10);
        /* The payload is the loser and releases in place
           before the boolean replaces the receiver. */
        emit_release_easy(gen, -28, -8, 1, helper,
                          &helper_count);
        freya_a64_ldur(gen, 10, TOP, -16); /* variant */
        freya_a64_cmp_reg(gen, 10, 31);
        freya_a64_cset(gen, 10,
                       variant_zero ? FREYA_A64_EQ : FREYA_A64_NE);
        freya_a64_mov_imm32(gen, 11, FREYA_TYPE_BOOLEAN);
        freya_a64_stur_w(gen, 11, TOP, -32);
        freya_a64_stur_w(gen, 31, TOP, -28);
        freya_a64_stur(gen, 10, TOP, -24);
        freya_a64_stp(gen, 31, 31, TOP, -16);
    }
    next = freya_a64_b_local(gen);
    freya_a64_patch_here(gen, slotted);
    freya_a64_patch_here(gen, fused_slotted);
    if (value_or) {
        emit_sp_call_none(
            gen, (uintptr_t)&freya_jit_enum_value_or_slotted);
        freya_a64_sub_imm(gen, TOP, TOP, 32, 17);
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
        freya_a64_ldr(gen, 9, CTX, 56); /* finalizers pointer */
        freya_a64_ldr(gen, 10, 9, 0);
        skip_drain = freya_a64_cbz(gen, 10);
        emit_helper_call(gen, (uintptr_t)&freya_jit_op_drain, 0,
                         offset, locals,
                         depth - (value_or ? 1 : 0));
        freya_a64_patch_here(gen, skip_drain);
    }
    {
        size_t slotted_next = freya_a64_b_local(gen);
        for (i = 0; i < helper_count; i++) {
            freya_a64_patch_here(gen, helper[i]);
        }
        emit_helper_call(
            gen, (uintptr_t)&freya_jit_op_core_method,
            (uint64_t)method | ((uint64_t)argc << 16) |
                ((uint64_t)writeback << 32) |
                ((uint64_t)freya_jit_read_u16(chunk, offset + 7)
                 << 48),
            offset, locals, depth);
        freya_a64_patch_here(gen, slotted_next);
    }
    freya_a64_patch_here(gen, next);
    return 1;
}

/* Inline the map get_or select, mirroring
   emit_map_get_or_select_inline in general.c: the probed
   value at [x20-64] wins when it is not the void missing
   marker and the fallback at [x20-32] releases in place; a
   void probe copies the fallback down over the marker.
   The inline form runs only when no finalizer is queued,
   and a fallback whose release cannot finish inline takes
   the helper with the operands intact. */
static int emit_map_get_or_select_inline(Gen *gen, size_t offset,
                                         size_t locals,
                                         long depth) {
    size_t helper[10];
    size_t helper_count = 0;
    size_t use_fallback;
    size_t next;
    size_t i;
    freya_a64_ldr(gen, 9, CTX, 56); /* finalizers pointer */
    freya_a64_ldr(gen, 10, 9, 0);
    helper[helper_count++] = freya_a64_cbnz(gen, 10);
    freya_a64_ldur_w(gen, 10, TOP, -64); /* probed kind */
    use_fallback = freya_a64_cbz_w(gen, 10); /* void marker */
    emit_release_easy(gen, -32, -24, 0, helper, &helper_count);
    freya_a64_sub_imm(gen, TOP, TOP, 32, 17);
    next = freya_a64_b_local(gen);
    freya_a64_patch_here(gen, use_fallback);
    freya_a64_ldp(gen, 10, 13, TOP, -32); /* fallback */
    freya_a64_stp(gen, 10, 13, TOP, -64);
    freya_a64_ldp(gen, 10, 13, TOP, -16);
    freya_a64_stp(gen, 10, 13, TOP, -48);
    freya_a64_sub_imm(gen, TOP, TOP, 32, 17);
    {
        size_t done = freya_a64_b_local(gen);
        for (i = 0; i < helper_count; i++) {
            freya_a64_patch_here(gen, helper[i]);
        }
        emit_helper_call(gen, (uintptr_t)&freya_jit_op_binary,
                         (uint64_t)FREYA_OPCODE_MAP_GET_OR_SELECT,
                         offset, locals, depth);
        freya_a64_patch_here(gen, done);
    }
    freya_a64_patch_here(gen, next);
    return 1;
}

/* The splitmix64 finalizer on x0, mirroring
   emit_hash_mix_rax in general.c. Clobbers x1. */
static void emit_hash_mix_x0(Gen *gen) {
    static const uint64_t multipliers[2] = {
        UINT64_C(0xBF58476D1CE4E5B9),
        UINT64_C(0x94D049BB133111EB)};
    static const int shifts[3] = {30, 27, 31};
    int i;
    for (i = 0; i < 3; i++) {
        freya_a64_eor_lsr(gen, 0, 0, 0, shifts[i]);
        if (i < 2) {
            freya_a64_mov_imm64(gen, 1, multipliers[i]);
            freya_a64_alu_reg(gen, FREYA_A64_MUL, 0, 0, 1);
        }
    }
}

/* Check that the value at x0 rides the option inline word,
   mirroring emit_option_payload_check in general.c. The
   value kind lands in w1 and the SHARED marker offset in
   x4, which the retain and normalize steps preserve. */
static void emit_option_payload_check(Gen *gen, size_t *helper,
                                      size_t *helper_count,
                                      size_t *wide,
                                      size_t *wide_count) {
    size_t shared[3];
    size_t shared_kind[3];
    size_t ok;
    size_t not_shared;
    size_t i;
    freya_a64_ldr_w(gen, 1, 0, 0); /* kind */
    freya_a64_cmp_imm(gen, 1, FREYA_TYPE_ARRAY);
    shared[0] = freya_a64_b_cond(gen, FREYA_A64_LS);
    freya_a64_cmp_imm(gen, 1, FREYA_TYPE_FUNCTION);
    shared[1] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 1, FREYA_TYPE_ITERATOR);
    if (wide != NULL) {
        wide[(*wide_count)++] =
            freya_a64_b_cond(gen, FREYA_A64_LO);
    } else {
        helper[(*helper_count)++] =
            freya_a64_b_cond(gen, FREYA_A64_LO);
    }
    freya_a64_cmp_imm(gen, 1, FREYA_TYPE_PTR);
    shared[2] = freya_a64_b_cond(gen, FREYA_A64_LS);
    freya_a64_cmp_imm(gen, 1, FREYA_TYPE_CALLBACK);
    helper[(*helper_count)++] =
        freya_a64_b_cond(gen, FREYA_A64_NE);
    for (i = 0; i < 3; i++) {
        freya_a64_patch_here(gen, shared[i]);
    }
    freya_a64_mov_reg(gen, 4, 31); /* bare form */
    freya_a64_ldr_w(gen, 2, 0, 4); /* form */
    freya_a64_cmp_imm(gen, 2, 1);
    ok = freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_cmp_imm(gen, 1, FREYA_TYPE_ARRAY);
    shared_kind[0] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 1, FREYA_TYPE_MAP);
    shared_kind[1] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 1, FREYA_TYPE_SET);
    shared_kind[2] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 1, FREYA_TYPE_DYNAMIC);
    not_shared = freya_a64_b_cond(gen, FREYA_A64_NE);
    for (i = 0; i < 3; i++) {
        freya_a64_patch_here(gen, shared_kind[i]);
    }
    freya_a64_mov_imm32(gen, 4, FREYA_ENUM_INLINE_SHARED);
    freya_a64_patch_here(gen, not_shared);
    freya_a64_patch_here(gen, ok);
}

/* Retain the single-word payload at x0 whose kind is in
   w1, mirroring emit_option_payload_retain in general.c.
   Clobbers x2 and x3. */
static void emit_option_payload_retain(Gen *gen) {
    size_t done[3];
    size_t i;
    freya_a64_cmp_imm(gen, 1, FREYA_TYPE_STRING);
    done[0] = freya_a64_b_cond(gen, FREYA_A64_LO);
    freya_a64_cmp_imm(gen, 1, FREYA_TYPE_PTR);
    done[1] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_ldr(gen, 2, 0, 8); /* payload object */
    freya_a64_ldr(gen, 3, 2, 0); /* refcount */
    freya_a64_cmp_reg(gen, 3, 31);
    done[2] = freya_a64_b_cond(gen, FREYA_A64_LT);
    freya_a64_add_imm(gen, 3, 3, 1, 17);
    freya_a64_str(gen, 3, 2, 0);
    for (i = 0; i < 3; i++) {
        freya_a64_patch_here(gen, done[i]);
    }
}

/* Load the payload at x0 as the option inline word: the
   kind in w0 and the normalized bits in x8, mirroring
   emit_option_payload_normalize in general.c. */
static void emit_option_payload_normalize(Gen *gen) {
    size_t next[3];
    size_t zero_extend[2];
    size_t done[4];
    size_t i;
    freya_a64_ldr(gen, 8, 0, 8);   /* payload word */
    freya_a64_ldr_w(gen, 0, 0, 0); /* kind */
    freya_a64_cmp_imm(gen, 0, FREYA_TYPE_BOOLEAN);
    next[0] = freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_cmp_reg(gen, 8, 31);
    freya_a64_cset(gen, 8, FREYA_A64_NE);
    done[0] = freya_a64_b_local(gen);
    freya_a64_patch_here(gen, next[0]);
    freya_a64_cmp_imm(gen, 0, FREYA_TYPE_I32);
    next[1] = freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_sxtw(gen, 8, 8);
    done[1] = freya_a64_b_local(gen);
    freya_a64_patch_here(gen, next[1]);
    freya_a64_cmp_imm(gen, 0, FREYA_TYPE_U32);
    zero_extend[0] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 0, FREYA_TYPE_CHARACTER);
    zero_extend[1] = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 0, FREYA_TYPE_VOID);
    done[2] = freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_mov_imm32(gen, 8, 0);
    done[3] = freya_a64_b_local(gen);
    freya_a64_patch_here(gen, zero_extend[0]);
    freya_a64_patch_here(gen, zero_extend[1]);
    freya_a64_mov_w_reg(gen, 8, 8);
    for (i = 0; i < 4; i++) {
        freya_a64_patch_here(gen, done[i]);
    }
}

/* Store the option result in the receiver slot at
   [x20+result_disp], mirroring emit_option_store in
   general.c: the payload kind in w0, its normalized bits
   in x8. Clobbers x0 and x1. */
static void emit_option_store(Gen *gen, uintptr_t decl,
                              uint32_t variant, int result_disp) {
    freya_a64_add_imm(gen, 0, 0, 1, 17); /* payload marker */
    freya_a64_stur_w(gen, 0, TOP, result_disp + 4);
    freya_a64_mov_imm32(gen, 1, FREYA_TYPE_ENUM);
    freya_a64_stur_w(gen, 1, TOP, result_disp);
    freya_a64_mov_imm64(gen, 1, (uint64_t)decl);
    freya_a64_stur(gen, 1, TOP, result_disp + 8);
    freya_a64_mov_imm64(gen, 1, variant);
    freya_a64_stur(gen, 1, TOP, result_disp + 16);
    freya_a64_stur(gen, 8, TOP, result_disp + 24);
}

/* Store a boolean result in the receiver slot at
   [x20+result_disp]. Clobbers x0. */
static void emit_boolean_store(Gen *gen, uint32_t value,
                               int result_disp) {
    freya_a64_mov_imm32(gen, 0, FREYA_TYPE_BOOLEAN);
    freya_a64_stur_w(gen, 0, TOP, result_disp);
    freya_a64_stur_w(gen, 31, TOP, result_disp + 4);
    freya_a64_mov_imm32(gen, 0, value);
    freya_a64_stur(gen, 0, TOP, result_disp + 8);
    freya_a64_stp(gen, 31, 31, TOP, result_disp + 16);
}

/* Check that a found remove stays clear of the
   compaction trigger, mirroring
   emit_remove_compact_check in general.c. Clobbers x0,
   x1, and x2. */
static void emit_remove_compact_check(Gen *gen, int result_disp,
                                      size_t *fallback,
                                      size_t *fallback_count) {
    size_t compact_ok;
    freya_a64_ldur(gen, 0, TOP, result_disp + 8);
    freya_a64_ldr(gen, 1, 0, 112); /* counts */
    freya_a64_lsr_imm(gen, 2, 1, 32);
    freya_a64_cmp_imm(gen, 2, 64);
    compact_ok = freya_a64_b_cond(gen, FREYA_A64_LO);
    freya_a64_mov_w_reg(gen, 1, 1); /* live */
    freya_a64_alu_reg(gen, FREYA_A64_ADD, 1, 1, 1);
    freya_a64_add_imm(gen, 2, 2, 2, 17);
    freya_a64_cmp_reg(gen, 2, 1);
    fallback[(*fallback_count)++] =
        freya_a64_b_cond(gen, FREYA_A64_HI);
    freya_a64_patch_here(gen, compact_ok);
}

/* Check that releasing the removed entry key, whose kind
   is in w14 and word in x15, finishes inline, mirroring
   emit_removed_key_easy_check in general.c. Clobbers
   x0. */
static void emit_removed_key_easy_check(Gen *gen, int key_disp,
                                        size_t *fallback,
                                        size_t *fallback_count) {
    size_t removed_ok;
    freya_a64_cmp_imm(gen, 14, FREYA_TYPE_STRING);
    removed_ok = freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_ldr(gen, 0, 15, 0);
    freya_a64_cmp_imm(gen, 0, 1);
    fallback[(*fallback_count)++] =
        freya_a64_b_cond(gen, FREYA_A64_LS);
    freya_a64_ldur(gen, 0, TOP, key_disp + 8);
    freya_a64_cmp_reg(gen, 15, 0);
    fallback[(*fallback_count)++] =
        freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_patch_here(gen, removed_ok);
}

/* Inline the hot collection probe, mirroring
   emit_collection_probe_inline in general.c instruction
   for instruction: the same bucket walk, guards, and
   helper fallback with the operands intact. Registers:
   entries x10, buckets x11, hash bits x12, bucket index
   x13, triangular step x14, remembered tombstone x15,
   mask x16. Returns 1 when emitted. */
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
    size_t found[12];
    size_t found_count = 0;
    size_t cont[16];
    size_t cont_count = 0;
    size_t next[4];
    size_t next_count = 0;
    size_t not_found;
    size_t loop_head;
    size_t i;
    if (method >= 0 && method != FREYA_CORE_MAP_GET &&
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
    freya_a64_ldr(gen, 9, CTX, 56); /* finalizers pointer */
    freya_a64_ldr(gen, 10, 9, 0);
    helper[helper_count++] = freya_a64_cbnz(gen, 10);
    helper[helper_count++] = emit_sort_guard_active_cbnz(gen);
    freya_a64_ldur_w(gen, 0, TOP, result_disp);
    freya_a64_cmp_imm(gen, 0,
                      is_map ? FREYA_TYPE_MAP : FREYA_TYPE_SET);
    helper[helper_count++] =
        freya_a64_b_cond(gen, FREYA_A64_NE);
    if (mutating) {
        size_t shared_ok;
        freya_a64_add_imm(gen, 0, SLOTS,
                          (uint64_t)writeback * 32, 17);
        freya_a64_ldr_w(gen, 1, 0, 0);
        freya_a64_cmp_imm(
            gen, 1, is_map ? FREYA_TYPE_MAP : FREYA_TYPE_SET);
        helper[helper_count++] =
            freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_ldur_w(gen, 1, TOP, result_disp + 4);
        freya_a64_ldr_w(gen, 2, 0, 4);
        freya_a64_cmp_w_reg(gen, 1, 2);
        helper[helper_count++] =
            freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_ldur(gen, 1, TOP, result_disp + 8);
        freya_a64_ldr(gen, 2, 0, 8);
        freya_a64_cmp_reg(gen, 1, 2);
        helper[helper_count++] =
            freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_ldur_w(gen, 1, TOP, result_disp + 4);
        freya_a64_cmp_imm(gen, 1, 1); /* SHARED */
        shared_ok = freya_a64_b_cond(gen, FREYA_A64_EQ);
        freya_a64_ldur(gen, 1, TOP, result_disp + 8);
        freya_a64_ldr(gen, 2, 1, 0); /* refcount */
        freya_a64_cmp_imm(gen, 2, 2);
        helper[helper_count++] =
            freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_patch_here(gen, shared_ok);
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
    {
        size_t string_key;
        size_t int_key[5];
        size_t setup;
        freya_a64_ldur_w(gen, 0, TOP, key_disp);
        freya_a64_cmp_imm(gen, 0, FREYA_TYPE_STRING);
        string_key = freya_a64_b_cond(gen, FREYA_A64_EQ);
        freya_a64_cmp_imm(gen, 0, FREYA_TYPE_INTEGER);
        int_key[0] = freya_a64_b_cond(gen, FREYA_A64_EQ);
        freya_a64_cmp_imm(gen, 0, FREYA_TYPE_I32);
        int_key[1] = freya_a64_b_cond(gen, FREYA_A64_EQ);
        freya_a64_cmp_imm(gen, 0, FREYA_TYPE_U32);
        int_key[2] = freya_a64_b_cond(gen, FREYA_A64_EQ);
        freya_a64_cmp_imm(gen, 0, FREYA_TYPE_CHARACTER);
        int_key[3] = freya_a64_b_cond(gen, FREYA_A64_EQ);
        freya_a64_cmp_imm(gen, 0, FREYA_TYPE_U64);
        int_key[4] = freya_a64_b_cond(gen, FREYA_A64_EQ);
        helper[helper_count++] = freya_a64_b_local(gen);
        freya_a64_patch_here(gen, string_key);
        freya_a64_ldur(gen, 0, TOP, key_disp + 8);
        freya_a64_ldr(gen, 12, 0, 24); /* cached hash */
        {
            size_t cached = freya_a64_cbnz(gen, 12);
            size_t finish[5];
            size_t len8;
            size_t len4;
            size_t len16;
            size_t finish_count = 0;
            freya_a64_mov_reg(gen, 3, 0); /* key string */
            freya_a64_ldr(gen, 4, 3, 8);  /* length */
            freya_a64_mov_imm64(
                gen, 0, UINT64_C(0xCBF29CE484222325));
            freya_a64_mov_imm32(gen, 1, FREYA_TYPE_STRING);
            freya_a64_alu_reg(gen, FREYA_A64_EOR, 0, 0, 1);
            emit_hash_mix_x0(gen);
            freya_a64_mov_reg(gen, 12, 0);
            freya_a64_mov_imm64(
                gen, 1, UINT64_C(0x9E3779B97F4A7C15));
            freya_a64_alu_reg(gen, FREYA_A64_MUL, 0, 4, 1);
            freya_a64_alu_reg(gen, FREYA_A64_EOR, 12, 12, 0);
            freya_a64_cmp_imm(gen, 4, 16);
            len16 = freya_a64_b_cond(gen, FREYA_A64_HI);
            freya_a64_cmp_imm(gen, 4, 8);
            len8 = freya_a64_b_cond(gen, FREYA_A64_HS);
            freya_a64_cmp_imm(gen, 4, 4);
            len4 = freya_a64_b_cond(gen, FREYA_A64_HS);
            finish[finish_count++] = freya_a64_cbz(gen, 4);
            freya_a64_add_imm(gen, 5, 3, 32, 17); /* data */
            freya_a64_ldrb_reg(gen, 0, 5, 31);
            freya_a64_lsl_imm(gen, 0, 0, 16);
            freya_a64_lsr_imm(gen, 1, 4, 1);
            freya_a64_ldrb_reg(gen, 2, 5, 1);
            freya_a64_lsl_imm(gen, 2, 2, 8);
            freya_a64_alu_reg(gen, FREYA_A64_ORR, 0, 0, 2);
            freya_a64_sub_imm(gen, 1, 4, 1, 17);
            freya_a64_ldrb_reg(gen, 2, 5, 1);
            freya_a64_alu_reg(gen, FREYA_A64_ORR, 0, 0, 2);
            freya_a64_alu_reg(gen, FREYA_A64_EOR, 12, 12, 0);
            finish[finish_count++] = freya_a64_b_local(gen);
            freya_a64_patch_here(gen, len4);
            freya_a64_add_imm(gen, 5, 3, 32, 17);
            freya_a64_ldr_w(gen, 0, 5, 0);
            freya_a64_lsl_imm(gen, 0, 0, 32);
            freya_a64_sub_imm(gen, 1, 4, 4, 17);
            freya_a64_alu_reg(gen, FREYA_A64_ADD, 5, 5, 1);
            freya_a64_ldr_w(gen, 2, 5, 0);
            freya_a64_alu_reg(gen, FREYA_A64_ORR, 0, 0, 2);
            freya_a64_alu_reg(gen, FREYA_A64_EOR, 12, 12, 0);
            finish[finish_count++] = freya_a64_b_local(gen);
            freya_a64_patch_here(gen, len8);
            /* 8 to 16 bytes: the overlapping head and tail
               loads, landing on hash_bytes' hash at
               exactly 16 as in general.c. */
            freya_a64_mov_reg(gen, 0, 12);
            freya_a64_ldr(gen, 1, 3, 32);
            freya_a64_alu_reg(gen, FREYA_A64_EOR, 0, 0, 1);
            emit_hash_mix_x0(gen);
            freya_a64_sub_imm(gen, 1, 4, 8, 17);
            freya_a64_add_imm(gen, 5, 3, 32, 17);
            freya_a64_alu_reg(gen, FREYA_A64_ADD, 5, 5, 1);
            freya_a64_ldr(gen, 1, 5, 0);
            freya_a64_alu_reg(gen, FREYA_A64_EOR, 0, 0, 1);
            freya_a64_mov_reg(gen, 12, 0);
            finish[finish_count++] = freya_a64_b_local(gen);
            freya_a64_patch_here(gen, len16);
            {
                /* Past 16 bytes, hash_bytes' fold loop
                   exactly, as in general.c: the data base
                   in x5, the offset in x6. */
                size_t loop_head_hash;
                size_t tail_check;
                size_t tail_done;
                freya_a64_add_imm(gen, 5, 3, 32, 17);
                freya_a64_mov_imm32(gen, 6, 0);
                loop_head_hash = gen->code.count;
                freya_a64_add_imm(gen, 0, 6, 16, 17);
                freya_a64_cmp_reg(gen, 0, 4);
                tail_check =
                    freya_a64_b_cond(gen, FREYA_A64_HI);
                freya_a64_ldr_reg(gen, 1, 5, 6);
                freya_a64_mov_reg(gen, 0, 12);
                freya_a64_alu_reg(gen, FREYA_A64_EOR, 0, 0, 1);
                emit_hash_mix_x0(gen);
                freya_a64_add_imm(gen, 1, 6, 8, 17);
                freya_a64_ldr_reg(gen, 1, 5, 1);
                freya_a64_alu_reg(gen, FREYA_A64_EOR, 0, 0, 1);
                freya_a64_mov_reg(gen, 12, 0);
                freya_a64_add_imm(gen, 6, 6, 16, 17);
                {
                    size_t back = freya_a64_b_local(gen);
                    emit_branch_back(gen, back,
                                     loop_head_hash);
                }
                freya_a64_patch_here(gen, tail_check);
                freya_a64_cmp_reg(gen, 6, 4);
                tail_done =
                    freya_a64_b_cond(gen, FREYA_A64_HS);
                freya_a64_sub_imm(gen, 1, 4, 8, 17);
                freya_a64_ldr_reg(gen, 1, 5, 1);
                freya_a64_alu_reg(gen, FREYA_A64_EOR, 12, 12,
                                  1);
                freya_a64_patch_here(gen, tail_done);
            }
            finish[finish_count++] = freya_a64_b_local(gen);
            for (i = 0; i < finish_count; i++) {
                freya_a64_patch_here(gen, finish[i]);
            }
            freya_a64_mov_reg(gen, 0, 12);
            emit_hash_mix_x0(gen);
            freya_a64_mov_reg(gen, 12, 0);
            freya_a64_ldr(gen, 0, 3, 0); /* refcount */
            freya_a64_cmp_reg(gen, 0, 31);
            {
                size_t immortal =
                    freya_a64_b_cond(gen, FREYA_A64_LT);
                freya_a64_str(gen, 12, 3, 24);
                freya_a64_patch_here(gen, immortal);
            }
            freya_a64_patch_here(gen, cached);
        }
        setup = freya_a64_b_local(gen);
        for (i = 0; i < 5; i++) {
            freya_a64_patch_here(gen, int_key[i]);
        }
        freya_a64_mov_imm64(gen, 1,
                            UINT64_C(0xCBF29CE484222325));
        freya_a64_alu_reg(gen, FREYA_A64_EOR, 0, 1, 0);
        emit_hash_mix_x0(gen);
        freya_a64_ldur(gen, 1, TOP, key_disp + 8);
        freya_a64_alu_reg(gen, FREYA_A64_EOR, 0, 0, 1);
        emit_hash_mix_x0(gen);
        freya_a64_mov_reg(gen, 12, 0);
        freya_a64_patch_here(gen, setup);
    }
    freya_a64_ldur(gen, 9, TOP, result_disp + 8);
    freya_a64_ldr(gen, 0, 9, 80); /* shape */
    freya_a64_lsr_imm(gen, 11, 0, 32);
    freya_a64_lsl_imm(gen, 11, 11, 5);
    freya_a64_ldr_w(gen, 1, 9, 40); /* backing kind */
    {
        size_t backed = freya_a64_cbnz_w(gen, 1);
        size_t entries_done;
        freya_a64_add_imm(gen, 10, 9, 136, 17);
        entries_done = freya_a64_b_local(gen);
        freya_a64_patch_here(gen, backed);
        freya_a64_ldr(gen, 10, 9, 48);
        freya_a64_add_imm(gen, 10, 10, 40, 17);
        freya_a64_patch_here(gen, entries_done);
    }
    freya_a64_alu_reg(gen, FREYA_A64_ADD, 11, 11, 10);
    freya_a64_mov_w_reg(gen, 16, 0);
    freya_a64_sub_imm(gen, 16, 16, 1, 17); /* mask */
    freya_a64_alu_reg(gen, FREYA_A64_AND, 13, 12, 16);
    freya_a64_mov_w_reg(gen, 12, 12); /* hash bits */
    freya_a64_mov_imm32(gen, 14, 1);  /* step */
    freya_a64_mov_imm64(gen, 15, UINT64_MAX);
    loop_head = gen->code.count;
    freya_a64_ldr_reg_lsl3(gen, 0, 11, 13);
    not_found = freya_a64_cbz(gen, 0);
    freya_a64_mov_w_reg(gen, 1, 0);
    {
        size_t tombstone = freya_a64_cbz_w(gen, 1);
        size_t string_eq;
        size_t long_eq;
        freya_a64_lsr_imm(gen, 1, 0, 32);
        freya_a64_cmp_reg(gen, 1, 12);
        cont[cont_count++] =
            freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_mov_w_reg(gen, 0, 0);
        freya_a64_sub_imm(gen, 0, 0, 1, 17);
        freya_a64_lsl_imm(gen, 0, 0, is_map ? 6 : 5);
        freya_a64_alu_reg(gen, FREYA_A64_ADD, 0, 10, 0);
        freya_a64_ldr_w(gen, 1, 0, 0);
        freya_a64_ldur_w(gen, 2, TOP, key_disp);
        freya_a64_cmp_w_reg(gen, 1, 2);
        helper[helper_count++] =
            freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_cmp_imm(gen, 1, FREYA_TYPE_STRING);
        string_eq = freya_a64_b_cond(gen, FREYA_A64_EQ);
        freya_a64_ldr(gen, 1, 0, 8);
        freya_a64_ldur(gen, 2, TOP, key_disp + 8);
        freya_a64_cmp_reg(gen, 1, 2);
        cont[cont_count++] =
            freya_a64_b_cond(gen, FREYA_A64_NE);
        found[found_count++] = freya_a64_b_local(gen);
        freya_a64_patch_here(gen, tombstone);
        freya_a64_cmn_imm(gen, 15, 1);
        cont[cont_count++] =
            freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_mov_reg(gen, 15, 13);
        cont[cont_count++] = freya_a64_b_local(gen);
        freya_a64_patch_here(gen, string_eq);
        freya_a64_ldr(gen, 1, 0, 8); /* entry string */
        freya_a64_ldur(gen, 2, TOP, key_disp + 8);
        freya_a64_cmp_reg(gen, 1, 2);
        found[found_count++] =
            freya_a64_b_cond(gen, FREYA_A64_EQ);
        freya_a64_ldr(gen, 3, 1, 8); /* entry length */
        freya_a64_ldr(gen, 17, 2, 8);
        freya_a64_cmp_reg(gen, 3, 17);
        cont[cont_count++] =
            freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_cmp_imm(gen, 3, 16);
        long_eq = freya_a64_b_cond(gen, FREYA_A64_HI);
        freya_a64_cmp_imm(gen, 3, 8);
        {
            size_t eq8 = freya_a64_b_cond(gen, FREYA_A64_HS);
            size_t short_eq;
            freya_a64_cmp_imm(gen, 3, 4);
            short_eq = freya_a64_b_cond(gen, FREYA_A64_LO);
            freya_a64_add_imm(gen, 1, 1, 32, 17);
            freya_a64_add_imm(gen, 2, 2, 32, 17);
            freya_a64_ldr_w(gen, 4, 1, 0);
            freya_a64_ldr_w(gen, 5, 2, 0);
            freya_a64_cmp_w_reg(gen, 4, 5);
            cont[cont_count++] =
                freya_a64_b_cond(gen, FREYA_A64_NE);
            freya_a64_sub_imm(gen, 3, 3, 4, 17);
            freya_a64_alu_reg(gen, FREYA_A64_ADD, 1, 1, 3);
            freya_a64_alu_reg(gen, FREYA_A64_ADD, 2, 2, 3);
            freya_a64_ldr_w(gen, 4, 1, 0);
            freya_a64_ldr_w(gen, 5, 2, 0);
            freya_a64_cmp_w_reg(gen, 4, 5);
            cont[cont_count++] =
                freya_a64_b_cond(gen, FREYA_A64_NE);
            found[found_count++] = freya_a64_b_local(gen);
            freya_a64_patch_here(gen, short_eq);
            /* Under 4 bytes at equal length, as in
               general.c: the first byte, the last byte
               past one, and the middle byte at three
               compare every byte with no load leaving
               the string. The entry pointer in x0 is
               untouched. */
            found[found_count++] = freya_a64_cbz(gen, 3);
            freya_a64_add_imm(gen, 1, 1, 32, 17);
            freya_a64_add_imm(gen, 2, 2, 32, 17);
            freya_a64_ldrb_reg(gen, 4, 1, 31);
            freya_a64_ldrb_reg(gen, 5, 2, 31);
            freya_a64_cmp_w_reg(gen, 4, 5);
            cont[cont_count++] =
                freya_a64_b_cond(gen, FREYA_A64_NE);
            freya_a64_cmp_imm(gen, 3, 2);
            found[found_count++] =
                freya_a64_b_cond(gen, FREYA_A64_LO);
            freya_a64_sub_imm(gen, 17, 3, 1, 17);
            freya_a64_ldrb_reg(gen, 4, 1, 17);
            freya_a64_ldrb_reg(gen, 5, 2, 17);
            freya_a64_cmp_w_reg(gen, 4, 5);
            cont[cont_count++] =
                freya_a64_b_cond(gen, FREYA_A64_NE);
            freya_a64_cmp_imm(gen, 3, 3);
            found[found_count++] =
                freya_a64_b_cond(gen, FREYA_A64_LO);
            freya_a64_mov_imm32(gen, 17, 1);
            freya_a64_ldrb_reg(gen, 4, 1, 17);
            freya_a64_ldrb_reg(gen, 5, 2, 17);
            freya_a64_cmp_w_reg(gen, 4, 5);
            cont[cont_count++] =
                freya_a64_b_cond(gen, FREYA_A64_NE);
            found[found_count++] = freya_a64_b_local(gen);
            freya_a64_patch_here(gen, eq8);
            freya_a64_add_imm(gen, 1, 1, 32, 17);
            freya_a64_add_imm(gen, 2, 2, 32, 17);
            freya_a64_ldr(gen, 4, 1, 0);
            freya_a64_ldr(gen, 5, 2, 0);
            freya_a64_cmp_reg(gen, 4, 5);
            cont[cont_count++] =
                freya_a64_b_cond(gen, FREYA_A64_NE);
            freya_a64_sub_imm(gen, 3, 3, 8, 17);
            freya_a64_alu_reg(gen, FREYA_A64_ADD, 1, 1, 3);
            freya_a64_alu_reg(gen, FREYA_A64_ADD, 2, 2, 3);
            freya_a64_ldr(gen, 4, 1, 0);
            freya_a64_ldr(gen, 5, 2, 0);
            freya_a64_cmp_reg(gen, 4, 5);
            cont[cont_count++] =
                freya_a64_b_cond(gen, FREYA_A64_NE);
            found[found_count++] = freya_a64_b_local(gen);
        }
        freya_a64_patch_here(gen, long_eq);
        {
            /* Past 16 bytes, as in general.c: 8-byte
               chunks while more than 16 remain, then the
               overlapping head and tail pair over the
               last 9 to 16 bytes. The data pointers
               advance in x1 and x2 and the remaining
               length counts down in x3; the entry
               pointer in x0 is untouched. */
            size_t loop_head_eq;
            size_t final_pair;
            freya_a64_add_imm(gen, 1, 1, 32, 17);
            freya_a64_add_imm(gen, 2, 2, 32, 17);
            loop_head_eq = gen->code.count;
            freya_a64_cmp_imm(gen, 3, 16);
            final_pair =
                freya_a64_b_cond(gen, FREYA_A64_LS);
            freya_a64_ldr(gen, 4, 1, 0);
            freya_a64_ldr(gen, 5, 2, 0);
            freya_a64_cmp_reg(gen, 4, 5);
            cont[cont_count++] =
                freya_a64_b_cond(gen, FREYA_A64_NE);
            freya_a64_add_imm(gen, 1, 1, 8, 17);
            freya_a64_add_imm(gen, 2, 2, 8, 17);
            freya_a64_sub_imm(gen, 3, 3, 8, 17);
            {
                size_t back = freya_a64_b_local(gen);
                emit_branch_back(gen, back, loop_head_eq);
            }
            freya_a64_patch_here(gen, final_pair);
            freya_a64_ldr(gen, 4, 1, 0);
            freya_a64_ldr(gen, 5, 2, 0);
            freya_a64_cmp_reg(gen, 4, 5);
            cont[cont_count++] =
                freya_a64_b_cond(gen, FREYA_A64_NE);
            freya_a64_sub_imm(gen, 3, 3, 8, 17);
            freya_a64_alu_reg(gen, FREYA_A64_ADD, 1, 1, 3);
            freya_a64_alu_reg(gen, FREYA_A64_ADD, 2, 2, 3);
            freya_a64_ldr(gen, 4, 1, 0);
            freya_a64_ldr(gen, 5, 2, 0);
            freya_a64_cmp_reg(gen, 4, 5);
            cont[cont_count++] =
                freya_a64_b_cond(gen, FREYA_A64_NE);
            found[found_count++] = freya_a64_b_local(gen);
        }
    }
    for (i = 0; i < cont_count; i++) {
        freya_a64_patch_here(gen, cont[i]);
    }
    freya_a64_alu_reg(gen, FREYA_A64_ADD, 13, 13, 14);
    freya_a64_alu_reg(gen, FREYA_A64_AND, 13, 13, 16);
    freya_a64_add_imm(gen, 14, 14, 1, 17);
    {
        size_t back = freya_a64_b_local(gen);
        emit_branch_back(gen, back, loop_head);
    }
    freya_a64_patch_here(gen, not_found);
    if (method == FREYA_CORE_MAP_INSERT ||
        method == FREYA_CORE_SET_ADD) {
        size_t backed_length;
        size_t length_done;
        freya_a64_cmn_imm(gen, 15, 1);
        freya_a64_csel(gen, 13, 15, 13, FREYA_A64_NE);
        freya_a64_ldur(gen, 9, TOP, result_disp + 8);
        freya_a64_ldr(gen, 0, 9, 112); /* counts */
        freya_a64_lsr_imm(gen, 14, 0, 32);
        freya_a64_mov_w_reg(gen, 1, 0); /* live */
        freya_a64_add_imm(gen, 2, 14, 1, 17);
        freya_a64_mov_imm32(gen, 3, 10);
        freya_a64_alu_reg(gen, FREYA_A64_MUL, 2, 2, 3);
        freya_a64_ldr_w(gen, 3, 9, 80); /* bucket count */
        freya_a64_mov_imm32(gen, 17, 7);
        freya_a64_alu_reg(gen, FREYA_A64_MUL, 3, 3, 17);
        freya_a64_cmp_reg(gen, 2, 3);
        helper[helper_count++] =
            freya_a64_b_cond(gen, FREYA_A64_HI);
        freya_a64_ldr_w(gen, 3, 9, 84); /* entries capacity */
        if (is_map) {
            freya_a64_lsl_imm(gen, 2, 14, 1);
            freya_a64_cmp_reg(gen, 2, 3);
        } else {
            freya_a64_cmp_reg(gen, 14, 3);
        }
        helper[helper_count++] =
            freya_a64_b_cond(gen, FREYA_A64_HS);
        freya_a64_lsl_imm(gen, 0, 14, is_map ? 6 : 5);
        freya_a64_alu_reg(gen, FREYA_A64_ADD, 0, 10, 0);
        freya_a64_ldp(gen, 2, 3, TOP, key_disp);
        freya_a64_stp(gen, 2, 3, 0, 0);
        freya_a64_ldp(gen, 2, 3, TOP, key_disp + 16);
        freya_a64_stp(gen, 2, 3, 0, 16);
        if (is_map) {
            freya_a64_ldp(gen, 2, 3, TOP, value_disp);
            freya_a64_stp(gen, 2, 3, 0, 32);
            freya_a64_ldp(gen, 2, 3, TOP, value_disp + 16);
            freya_a64_stp(gen, 2, 3, 0, 48);
        }
        freya_a64_add_imm(gen, 14, 14, 1, 17);
        freya_a64_lsl_imm(gen, 0, 14, 32);
        freya_a64_add_imm(gen, 1, 1, 1, 17);
        freya_a64_alu_reg(gen, FREYA_A64_ORR, 0, 0, 1);
        freya_a64_str(gen, 0, 9, 112); /* counts */
        freya_a64_ldr_w(gen, 1, 9, 40);
        backed_length = freya_a64_cbnz_w(gen, 1);
        if (is_map) {
            freya_a64_alu_reg(gen, FREYA_A64_ADD, 0, 14, 14);
            freya_a64_add_imm(gen, 0, 0, 3, 17);
        } else {
            freya_a64_add_imm(gen, 0, 14, 3, 17);
        }
        freya_a64_str(gen, 0, 9, 8); /* shell length */
        length_done = freya_a64_b_local(gen);
        freya_a64_patch_here(gen, backed_length);
        freya_a64_ldr(gen, 0, 9, 48);
        if (is_map) {
            freya_a64_alu_reg(gen, FREYA_A64_ADD, 1, 14, 14);
        } else {
            freya_a64_mov_reg(gen, 1, 14);
        }
        freya_a64_str(gen, 1, 0, 8); /* backing length */
        freya_a64_patch_here(gen, length_done);
        freya_a64_lsl_imm(gen, 0, 12, 32);
        freya_a64_alu_reg(gen, FREYA_A64_ADD, 0, 0, 14);
        freya_a64_str_reg_lsl3(gen, 0, 11, 13);
        emit_release_easy_dec(gen, result_disp,
                              result_disp + 8, 0);
        if (is_map) {
            freya_a64_mov_imm32(gen, 0, 0);
            freya_a64_mov_imm32(gen, 8, 0);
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
            freya_a64_mov_imm32(gen, 0, 0);
            freya_a64_mov_imm32(gen, 8, 0);
            emit_option_store(gen, decl, 1, result_disp);
        } else {
            emit_boolean_store(gen, 0, result_disp);
        }
    } else {
        emit_release_easy_dec(gen, result_disp,
                              result_disp + 8, 0);
        emit_release_easy_dec(gen, key_disp, key_disp + 8, 0);
        if (method == FREYA_CORE_MAP_GET) {
            freya_a64_mov_imm32(gen, 0, 0);
            freya_a64_mov_imm32(gen, 8, 0);
            emit_option_store(gen, decl, 1, result_disp);
        } else if (method < 0) {
            freya_a64_stp(gen, 31, 31, TOP, result_disp);
            freya_a64_stp(gen, 31, 31, TOP, result_disp + 16);
        } else {
            emit_boolean_store(gen, 0, result_disp);
        }
    }
    freya_a64_sub_imm(gen, TOP, TOP, (uint64_t)argc * 32 - 32,
                      17);
    next[next_count++] = freya_a64_b_local(gen);
    for (i = 0; i < found_count; i++) {
        freya_a64_patch_here(gen, found[i]);
    }
    if (method == FREYA_CORE_MAP_GET || method < 0) {
        freya_a64_mov_reg(gen, 9, 0); /* entry */
        freya_a64_add_imm(gen, 0, 9, 32, 17);
        emit_option_payload_check(gen, helper, &helper_count,
                                  wide, &wide_count);
        emit_option_payload_retain(gen);
        if (method == FREYA_CORE_MAP_GET) {
            emit_option_payload_normalize(gen);
            freya_a64_alu_reg(gen, FREYA_A64_ADD, 0, 0, 4);
            /* kind plus SHARED offset */
            freya_a64_mov_reg(gen, 16, 0);
        }
        emit_release_easy_dec(gen, result_disp,
                              result_disp + 8, 0);
        emit_release_easy_dec(gen, key_disp, key_disp + 8, 0);
        if (method == FREYA_CORE_MAP_GET) {
            freya_a64_mov_reg(gen, 0, 16);
            emit_option_store(gen, decl, 0, result_disp);
        } else {
            freya_a64_ldp(gen, 0, 1, 9, 32);
            freya_a64_stp(gen, 0, 1, TOP, result_disp);
            freya_a64_ldp(gen, 0, 1, 9, 48);
            freya_a64_stp(gen, 0, 1, TOP, result_disp + 16);
        }
    } else if (method == FREYA_CORE_MAP_CONTAINS ||
               method == FREYA_CORE_SET_CONTAINS) {
        emit_release_easy_dec(gen, result_disp,
                              result_disp + 8, 0);
        emit_release_easy_dec(gen, key_disp, key_disp + 8, 0);
        emit_boolean_store(gen, 1, result_disp);
    } else if (method == FREYA_CORE_MAP_INSERT) {
        freya_a64_mov_reg(gen, 9, 0); /* entry */
        freya_a64_add_imm(gen, 0, 9, 32, 17);
        emit_option_payload_check(gen, helper, &helper_count,
                                  wide, &wide_count);
        emit_option_payload_normalize(gen);
        freya_a64_alu_reg(gen, FREYA_A64_ADD, 0, 0, 4);
        /* kind plus SHARED offset */
        freya_a64_mov_reg(gen, 16, 0);
        emit_release_easy_check(gen, key_disp, key_disp + 8, 0,
                                helper, &helper_count);
        freya_a64_ldp(gen, 0, 1, TOP, value_disp);
        freya_a64_stp(gen, 0, 1, 9, 32);
        freya_a64_ldp(gen, 0, 1, TOP, value_disp + 16);
        freya_a64_stp(gen, 0, 1, 9, 48);
        emit_release_easy_dec(gen, key_disp, key_disp + 8, 0);
        emit_release_easy_dec(gen, result_disp,
                              result_disp + 8, 0);
        freya_a64_mov_reg(gen, 0, 16);
        emit_option_store(gen, decl, 0, result_disp);
    } else if (method == FREYA_CORE_SET_ADD) {
        emit_release_easy_check(gen, key_disp, key_disp + 8, 0,
                                helper, &helper_count);
        emit_release_easy_dec(gen, key_disp, key_disp + 8, 0);
        emit_release_easy_dec(gen, result_disp,
                              result_disp + 8, 0);
        emit_boolean_store(gen, 0, result_disp);
    } else { /* map or set remove, found */
        freya_a64_mov_reg(gen, 9, 0); /* entry */
        freya_a64_lsl_imm(gen, 13, 13, 3);
        freya_a64_alu_reg(gen, FREYA_A64_ADD, 13, 11, 13);
        freya_a64_ldr_w(gen, 14, 9, 0);
        freya_a64_ldr(gen, 15, 9, 8);
        if (is_map) {
            /* The compaction trigger is proved clear
               before the payload check, mirroring
               general.c: a wider previous value takes
               the specialized remove helper, which never
               compacts and finishes a removed key
               release the inline form branches away
               from. */
            emit_remove_compact_check(gen, result_disp, helper,
                                      &helper_count);
            freya_a64_add_imm(gen, 0, 9, 32, 17);
            emit_option_payload_check(gen, helper,
                                      &helper_count, wide,
                                      &wide_count);
            emit_option_payload_normalize(gen);
            freya_a64_alu_reg(gen, FREYA_A64_ADD, 0, 0, 4);
            /* kind plus SHARED offset */
            freya_a64_mov_reg(gen, 16, 0);
            emit_removed_key_easy_check(gen, key_disp, helper,
                                        &helper_count);
        } else {
            emit_removed_key_easy_check(gen, key_disp, helper,
                                        &helper_count);
            emit_remove_compact_check(gen, result_disp, helper,
                                      &helper_count);
        }
        freya_a64_mov_imm32(gen, 0, FREYA_TYPE_ERROR);
        freya_a64_str_w(gen, 0, 9, 0);
        freya_a64_mov_imm32(gen, 0, UINT32_MAX);
        freya_a64_str_w(gen, 0, 9, 4);
        freya_a64_stp(gen, 31, 31, 9, 8);
        freya_a64_str(gen, 31, 9, 24);
        if (is_map) {
            freya_a64_stp(gen, 31, 31, 9, 32);
            freya_a64_stp(gen, 31, 31, 9, 48);
        }
        freya_a64_mov_imm64(
            gen, 0, UINT64_C(0xFFFFFFFF00000000));
        freya_a64_str(gen, 0, 13, 0);
        freya_a64_ldur(gen, 0, TOP, result_disp + 8);
        freya_a64_ldr(gen, 1, 0, 112);
        freya_a64_sub_imm(gen, 1, 1, 1, 17);
        freya_a64_str(gen, 1, 0, 112);
        {
            size_t dec_done[2];
            freya_a64_cmp_imm(gen, 14, FREYA_TYPE_STRING);
            dec_done[0] = freya_a64_b_cond(gen, FREYA_A64_NE);
            freya_a64_ldr(gen, 0, 15, 0);
            freya_a64_cmp_reg(gen, 0, 31);
            dec_done[1] = freya_a64_b_cond(gen, FREYA_A64_LT);
            freya_a64_sub_imm(gen, 0, 0, 1, 17);
            freya_a64_str(gen, 0, 15, 0);
            freya_a64_patch_here(gen, dec_done[0]);
            freya_a64_patch_here(gen, dec_done[1]);
        }
        emit_release_easy_dec(gen, key_disp, key_disp + 8, 0);
        emit_release_easy_dec(gen, result_disp,
                              result_disp + 8, 0);
        if (is_map) {
            freya_a64_mov_reg(gen, 0, 16);
            emit_option_store(gen, decl, 0, result_disp);
        } else {
            emit_boolean_store(gen, 1, result_disp);
        }
    }
    freya_a64_sub_imm(gen, TOP, TOP, (uint64_t)argc * 32 - 32,
                      17);
    next[next_count++] = freya_a64_b_local(gen);
    if (wide_count > 0) {
        size_t skip_drain;
        for (i = 0; i < wide_count; i++) {
            freya_a64_patch_here(gen, wide[i]);
        }
        /* x0 names the wider value in the entry the
           walk found; an insert or remove also holds
           the entry in x9, a remove its bucket slot in
           x13. The specialized helper finishes the
           operation in the VM's transfer and release
           order, mirroring general.c. The entry moves
           to x1 before emit_call takes x9 for the
           target. */
        if (method == FREYA_CORE_MAP_INSERT) {
            freya_a64_mov_reg(gen, 1, 9); /* entry */
            freya_a64_sub_imm(gen, 0, TOP,
                              (uint64_t)-result_disp, 17);
            /* operand slots */
            freya_a64_mov_imm64(gen, 2, (uint64_t)decl);
            emit_call(gen,
                      (uintptr_t)&freya_jit_map_insert_wide);
        } else if (method == FREYA_CORE_MAP_REMOVE) {
            freya_a64_mov_reg(gen, 1, 9);  /* entry */
            freya_a64_mov_reg(gen, 2, 13); /* bucket slot */
            freya_a64_sub_imm(gen, 0, TOP,
                              (uint64_t)-result_disp, 17);
            /* operand slots */
            freya_a64_mov_imm64(gen, 3, (uint64_t)decl);
            emit_call(gen,
                      (uintptr_t)&freya_jit_map_remove_wide);
        } else {
            freya_a64_mov_reg(gen, 1, 0); /* stored */
            freya_a64_sub_imm(gen, 0, TOP,
                              (uint64_t)-result_disp, 17);
            /* operand slots */
            freya_a64_mov_imm64(gen, 2,
                                method < 0 ? 0 : (uint64_t)decl);
            emit_call(gen, (uintptr_t)&freya_jit_option_wide);
        }
        freya_a64_sub_imm(gen, TOP, TOP,
                          (uint64_t)argc * 32 - 32, 17);
        freya_a64_ldr(gen, 9, CTX, 56); /* finalizers pointer */
        freya_a64_ldr(gen, 10, 9, 0);
        skip_drain = freya_a64_cbz(gen, 10);
        emit_helper_call(gen, (uintptr_t)&freya_jit_op_drain, 0,
                         offset, locals, depth - (argc - 1));
        freya_a64_patch_here(gen, skip_drain);
        next[next_count++] = freya_a64_b_local(gen);
    }
    for (i = 0; i < helper_count; i++) {
        freya_a64_patch_here(gen, helper[i]);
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
        freya_a64_patch_here(gen, next[i]);
    }
    return 1;
}

/* Inline the cold collection methods that need no walk,
   mirroring emit_collection_cold_inline in general.c: the
   same is_empty count read, the same already-cleared clear,
   the same guards, and the helper fallback with the operand
   intact. Returns 1 when emitted. */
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
    freya_a64_ldr(gen, 9, CTX, 56); /* finalizers pointer */
    freya_a64_ldr(gen, 10, 9, 0);
    helper[helper_count++] = freya_a64_cbnz(gen, 10);
    helper[helper_count++] = emit_sort_guard_active_cbnz(gen);
    freya_a64_ldur_w(gen, 0, TOP, -32);
    freya_a64_cmp_imm(gen, 0, FREYA_TYPE_MAP);
    kind_ok = freya_a64_b_cond(gen, FREYA_A64_EQ);
    freya_a64_cmp_imm(gen, 0, FREYA_TYPE_SET);
    helper[helper_count++] =
        freya_a64_b_cond(gen, FREYA_A64_NE);
    freya_a64_patch_here(gen, kind_ok);
    if (mutating) {
        size_t shared_ok;
        freya_a64_add_imm(gen, 0, SLOTS,
                          (uint64_t)writeback * 32, 17);
        freya_a64_ldur_w(gen, 1, TOP, -32);
        freya_a64_ldr_w(gen, 2, 0, 0);
        freya_a64_cmp_w_reg(gen, 1, 2);
        helper[helper_count++] =
            freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_ldur_w(gen, 1, TOP, -28);
        freya_a64_ldr_w(gen, 2, 0, 4);
        freya_a64_cmp_w_reg(gen, 1, 2);
        helper[helper_count++] =
            freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_ldur(gen, 1, TOP, -24);
        freya_a64_ldr(gen, 2, 0, 8);
        freya_a64_cmp_reg(gen, 1, 2);
        helper[helper_count++] =
            freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_ldur_w(gen, 1, TOP, -28);
        freya_a64_cmp_imm(gen, 1, 1); /* SHARED */
        shared_ok = freya_a64_b_cond(gen, FREYA_A64_EQ);
        freya_a64_ldur(gen, 1, TOP, -24);
        freya_a64_ldr(gen, 2, 1, 0); /* refcount */
        freya_a64_cmp_imm(gen, 2, 2);
        helper[helper_count++] =
            freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_patch_here(gen, shared_ok);
    }
    emit_release_easy_check(gen, -32, -24, 0, helper,
                            &helper_count);
    freya_a64_ldur(gen, 0, TOP, -24); /* shell */
    if (mutating) {
        freya_a64_ldr(gen, 1, 0, 112); /* counts */
        helper[helper_count++] = freya_a64_cbnz(gen, 1);
        /* entries release in the helper */
        emit_release_easy_dec(gen, -32, -24, 0);
        freya_a64_stp(gen, 31, 31, TOP, -32);
        freya_a64_stp(gen, 31, 31, TOP, -16);
    } else {
        freya_a64_ldr_w(gen, 1, 0, 112); /* live count */
        freya_a64_cmp_imm(gen, 1, 0);
        freya_a64_cset(gen, 8, FREYA_A64_EQ);
        emit_release_easy_dec(gen, -32, -24, 0);
        freya_a64_mov_imm32(gen, 0, FREYA_TYPE_BOOLEAN);
        freya_a64_stur_w(gen, 0, TOP, -32);
        freya_a64_stur_w(gen, 31, TOP, -28);
        freya_a64_stur(gen, 8, TOP, -24);
        freya_a64_stp(gen, 31, 31, TOP, -16);
    }
    next = freya_a64_b_local(gen);
    for (i = 0; i < helper_count; i++) {
        freya_a64_patch_here(gen, helper[i]);
    }
    emit_helper_call(
        gen, (uintptr_t)&freya_jit_op_core_method,
        (uint64_t)method | ((uint64_t)argc << 16) |
            ((uint64_t)writeback << 32) |
            ((uint64_t)aux << 48),
        offset, locals, depth);
    freya_a64_patch_here(gen, next);
    return 1;
}

/* Inline len for a proven operand kind, mirroring
   emit_len_inline in general.c: the same lengths, the same
   exact release and finalizer conditions, and the shared
   handler as the fallback with the operand intact. */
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
    freya_a64_ldr(gen, 9, CTX, 56); /* finalizers pointer */
    freya_a64_ldr(gen, 10, 9, 0);
    helper[helper_count++] = freya_a64_cbnz(gen, 10);
    if (kind == FREYA_TYPE_RANGE) {
        size_t zero[2];
        size_t compute;
        size_t saturated;
        size_t over;
        freya_a64_ldur(gen, 9, TOP, -24);  /* start */
        freya_a64_ldur(gen, 10, TOP, -16); /* end */
        freya_a64_cmp_reg(gen, 10, 9);
        zero[0] = freya_a64_b_cond(gen, FREYA_A64_LT);
        compute = freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_ldur_w(gen, 11, TOP, -8); /* inclusive */
        zero[1] = freya_a64_cbz_w(gen, 11);
        freya_a64_patch_here(gen, compute);
        freya_a64_alu_reg(gen, FREYA_A64_SUB, 10, 10, 9);
        freya_a64_ldur_w(gen, 11, TOP, -8);
        freya_a64_alu_reg(gen, FREYA_A64_ADD, 10, 10, 11);
        freya_a64_mov_imm64(gen, 11, (uint64_t)INT64_MAX);
        freya_a64_cmp_reg(gen, 10, 11);
        saturated = freya_a64_b_cond(gen, FREYA_A64_LS);
        freya_a64_mov_reg(gen, 10, 11);
        over = freya_a64_b_local(gen);
        freya_a64_patch_here(gen, zero[0]);
        freya_a64_patch_here(gen, zero[1]);
        freya_a64_mov_imm64(gen, 10, 0);
        freya_a64_patch_here(gen, saturated);
        freya_a64_patch_here(gen, over);
    } else if (kind == FREYA_TYPE_STRING) {
        freya_a64_ldur(gen, 9, TOP, -24); /* string object */
        freya_a64_ldr(gen, 10, 9, 0);     /* refcount */
        freya_a64_cmp_imm(gen, 10, 1);
        helper[helper_count++] =
            freya_a64_b_cond(gen, FREYA_A64_EQ);
        freya_a64_add_imm(gen, 0, 9, 32, 17); /* data */
        freya_a64_ldr(gen, 1, 9, 8);          /* byte length */
        emit_call(gen, (uintptr_t)&freya_utf8_count);
        freya_a64_mov_reg(gen, 10, 0); /* codepoint count */
        freya_a64_ldur(gen, 9, TOP, -24);
        freya_a64_ldr(gen, 11, 9, 0);
        freya_a64_cmp_reg(gen, 11, 31);
        done = freya_a64_b_cond(gen, FREYA_A64_LT);
        freya_a64_sub_imm(gen, 11, 11, 1, 17);
        freya_a64_str(gen, 11, 9, 0);
        freya_a64_patch_here(gen, done);
    } else {
        if (kind == FREYA_TYPE_ARRAY) {
            freya_a64_ldur_w(gen, 10, TOP, -28); /* SHARED */
            freya_a64_cmp_imm(gen, 10, 1);
            helper[helper_count++] =
                freya_a64_b_cond(gen, FREYA_A64_EQ);
        }
        freya_a64_ldur(gen, 9, TOP, -24); /* array object */
        if (kind == FREYA_TYPE_ARRAY) {
            freya_a64_ldr(gen, 10, 9, 8); /* length */
        } else {
            /* items[2] payload low word: the live count; the
               high word is the used count, tombstones
               included. */
            freya_a64_ldr_w(gen, 10, 9, 112);
        }
        freya_a64_ldr(gen, 11, 9, 0); /* refcount */
        freya_a64_cmp_reg(gen, 11, 31);
        done = freya_a64_b_cond(gen, FREYA_A64_LT);
        freya_a64_cmp_imm(gen, 11, 1);
        helper[helper_count++] =
            freya_a64_b_cond(gen, FREYA_A64_LS);
        freya_a64_ldr_w(gen, 11, 9, 24); /* gc_color */
        freya_a64_cmp_imm(gen, 11, 3);   /* purple */
        helper[helper_count++] =
            freya_a64_b_cond(gen, FREYA_A64_NE);
        freya_a64_ldr_w(gen, 11, 9, 28); /* gc_buffered */
        helper[helper_count++] = freya_a64_cbz_w(gen, 11);
        freya_a64_ldr(gen, 11, 9, 0);
        freya_a64_sub_imm(gen, 11, 11, 1, 17);
        freya_a64_str(gen, 11, 9, 0);
        freya_a64_patch_here(gen, done);
    }
    /* Write the integer result over the operand slot. */
    freya_a64_mov_imm32(gen, 11, FREYA_TYPE_INTEGER);
    freya_a64_stur_w(gen, 11, TOP, -32);
    freya_a64_stur(gen, 10, TOP, -24);
    freya_a64_stur(gen, 31, TOP, -16);
    freya_a64_stur(gen, 31, TOP, -8);
    next = freya_a64_b_local(gen);
    for (i = 0; i < helper_count; i++) {
        freya_a64_patch_here(gen, helper[i]);
    }
    emit_helper_call(gen, (uintptr_t)&freya_jit_op_unary,
                     pack_op(FREYA_OPCODE_CALL_BUILTIN,
                             FREYA_BUILTIN_LEN, 1, 0),
                     offset, locals, depth);
    freya_a64_patch_here(gen, next);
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
    /* Prologue. Register saves are in reverse epilogue order so
       the Windows ARM64 unwind codes, which map 1:1 onto prologue
       and epilogue instructions, also describe a partially
       executed prologue exactly (see platform.c). */
    freya_a64_sub_imm(&gen, SP, SP, 48, 9);
    freya_a64_stp(&gen, 21, 22, SP, 32);
    freya_a64_stp(&gen, 19, 20, SP, 16);
    freya_a64_stp(&gen, 29, 30, SP, 0);
    freya_a64_mov_reg(&gen, CTX, 0);
    freya_a64_mov_reg(&gen, FRAME, 1);
    freya_a64_ldr(&gen, SLOTS, FRAME, 0);
    freya_a64_ldr(&gen, TOP, FRAME, 8);
    {
        /* Resume dispatch, mirroring general.c: a suspended
           generator re-enters with resume_offset set to the
           instruction after the suspending YIELD, and an
           on-stack replacement transfer enters at a loop head
           (a backward-jump target) with the live VM frame copied
           into the heap slots. Offset 0 (ordinary call, first
           pull, or a loop head at 0) falls through. The slots
           below the top hold the locals and operand stack at
           exactly the proven depth of the entry offset, as owned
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
        freya_a64_ldr(&gen, 9, FRAME, 96);
        while (scan < entry_chunk->count) {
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
                size_t over;
                freya_a64_mov_imm64(&gen, 10, resumes[r]);
                freya_a64_cmp_reg(&gen, 9, 10);
                over = freya_a64_b_cond(&gen, FREYA_A64_NE);
                freya_a64_b_to(&gen, inlined != NULL
                                         ? inlined->entry_map[resumes[r]]
                                         : resumes[r]);
                freya_a64_patch_here(&gen, over);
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
                freya_a64_mov_imm64(
                    &gen, 9,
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
                /* Nested splice exit depth decrement,
                   mirroring general.c. */
                freya_a64_ldr(&gen, 9, CTX, 24);
                freya_a64_ldr(&gen, 10, 9, 0);
                freya_a64_sub_imm(&gen, 10, 10, 1, 17);
                freya_a64_str(&gen, 10, 9, 0);
                break;
            }
            if (inlined != NULL &&
                inlined->inline_check[offset] == 11) {
                /* Map or and_then splice join finalizer
                   drain check, mirroring general.c. */
                size_t skip_drain;
                freya_a64_ldr(&gen, 9, CTX, 56);
                freya_a64_ldr(&gen, 10, 9, 0);
                skip_drain = freya_a64_cbz(&gen, 10);
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_drain, 0,
                    offset, locals, depth);
                freya_a64_patch_here(&gen, skip_drain);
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
            emit_local_addr(&gen, slot);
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
            emit_local_addr(&gen, slot);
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
            freya_a64_sub_imm(&gen, 9, TOP, 32, 17);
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
            size_t plain2;
            size_t helper;
            size_t next;
            if (freya_jit_kind_is_proven(slot_kind)) {
                emit_local_addr(&gen, slot);
                if (kind_is_scalar(slot_kind)) {
                    freya_a64_ldp(&gen, 10, 11, TOP, -32);
                    freya_a64_stp(&gen, 10, 11, 9, 0);
                    freya_a64_ldp(&gen, 10, 11, TOP, -16);
                    freya_a64_stp(&gen, 10, 11, 9, 16);
                    freya_a64_sub_imm(&gen, TOP, TOP, 32, 17);
                } else {
                    emit_store_top_x9(&gen);
                }
                break;
            }
            {
                /* Write through capture and reference cells
                   while the stored value is not a cell of the
                   same kind, mirroring general.c. While a sort
                   comparator guard is active the shared
                   handler decides. */
                size_t loop;
                size_t maybe;
                size_t back;
                helper = emit_sort_guard_active_cbnz(&gen);
                emit_local_addr(&gen, slot);
                loop = gen.code.count;
                freya_a64_ldur_w(&gen, 11, TOP, -32); /* stored kind */
                freya_a64_ldr_w(&gen, 10, 9, 0);
                freya_a64_cmp_imm(&gen, 10, FREYA_TYPE_CELL);
                maybe = freya_a64_b_cond(&gen, FREYA_A64_EQ);
                freya_a64_cmp_imm(&gen, 10, FREYA_TYPE_REFERENCE);
                plain = freya_a64_b_cond(&gen, FREYA_A64_NE);
                freya_a64_patch_here(&gen, maybe);
                freya_a64_cmp_reg(&gen, 10, 11);
                plain2 = freya_a64_b_cond(&gen, FREYA_A64_EQ);
                freya_a64_ldr(&gen, 9, 9, 8);
                freya_a64_add_imm(&gen, 9, 9, 40, 17); /* items */
                back = freya_a64_b_local(&gen);
                emit_branch_back(&gen, back, loop);
                freya_a64_patch_here(&gen, plain2);
            }
            freya_a64_patch_here(&gen, plain);
            emit_store_top_x9(&gen);
            next = freya_a64_b_local(&gen);
            freya_a64_patch_here(&gen, helper);
            emit_helper_call(
                &gen, (uintptr_t)&freya_jit_op_build,
                pack_op(FREYA_OPCODE_STORE_LOCAL, slot, 0, 0),
                offset, locals, depth);
            freya_a64_patch_here(&gen, next);
            break;
        }
        case FREYA_OPCODE_STORE_RAW_LOCAL: {
            /* Rebind a mutable reference, mirroring general.c:
               replace the cell in the binding slot, inside its
               capture cell when captured. */
            uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
            size_t plain;
            size_t helper = emit_sort_guard_active_cbnz(&gen);
            size_t next;
            emit_local_addr(&gen, slot);
            freya_a64_ldr_w(&gen, 10, 9, 0);
            freya_a64_cmp_imm(&gen, 10, FREYA_TYPE_CELL);
            plain = freya_a64_b_cond(&gen, FREYA_A64_NE);
            freya_a64_ldr(&gen, 9, 9, 8);
            freya_a64_add_imm(&gen, 9, 9, 40, 17); /* items */
            freya_a64_patch_here(&gen, plain);
            emit_store_top_x9(&gen);
            next = freya_a64_b_local(&gen);
            freya_a64_patch_here(&gen, helper);
            emit_helper_call(
                &gen, (uintptr_t)&freya_jit_op_build,
                pack_op(FREYA_OPCODE_STORE_RAW_LOCAL, slot, 0, 0),
                offset, locals, depth);
            freya_a64_patch_here(&gen, next);
            break;
        }
        case FREYA_OPCODE_RELEASE_LOCAL: {
            uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
            uint8_t slot_kind = freya_jit_slot_kind(
                kind_states, kind_width, offset, slot);
            emit_local_addr(&gen, slot);
            if (freya_jit_kind_is_proven(slot_kind) &&
                kind_is_scalar(slot_kind)) {
                freya_a64_stp(&gen, 31, 31, 9, 0);
                freya_a64_stp(&gen, 31, 31, 9, 16);
                break;
            }
            emit_release_slot_x9(&gen);
            break;
        }
        case FREYA_OPCODE_INC_LOCAL: {
            uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
            if (freya_jit_slot_kind(kind_states, kind_width,
                                    offset, slot) ==
                FREYA_TYPE_INTEGER) {
                emit_local_addr(&gen, slot);
                freya_a64_ldr(&gen, 10, 9, 8);
                freya_a64_add_imm(&gen, 10, 10, 1, 17);
                freya_a64_str(&gen, 10, 9, 8);
                break;
            }
            size_t loop;
            size_t deref;
            size_t plain;
            size_t back;
            emit_local_addr(&gen,
                            freya_jit_read_u16(chunk, offset + 1));
            loop = gen.code.count;
            freya_a64_ldr_w(&gen, 10, 9, 0);
            freya_a64_cmp_imm(&gen, 10, FREYA_TYPE_CELL);
            deref = freya_a64_b_cond(&gen, FREYA_A64_EQ);
            freya_a64_cmp_imm(&gen, 10, FREYA_TYPE_REFERENCE);
            plain = freya_a64_b_cond(&gen, FREYA_A64_NE);
            freya_a64_patch_here(&gen, deref);
            freya_a64_ldr(&gen, 9, 9, 8);
            freya_a64_add_imm(&gen, 9, 9, 40, 17); /* items offset */
            back = freya_a64_b_local(&gen);
            emit_branch_back(&gen, back, loop);
            freya_a64_patch_here(&gen, plain);
            freya_a64_ldr(&gen, 10, 9, 8);
            freya_a64_add_imm(&gen, 10, 10, 1, 17);
            freya_a64_str(&gen, 10, 9, 8);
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
                freya_a64_sub_imm(&gen, TOP, TOP, 32, 17);
                break;
            }
            freya_a64_sub_imm(&gen, 9, TOP, 32, 17);
            emit_release_slot_x9(&gen);
            freya_a64_sub_imm(&gen, TOP, TOP, 32, 17);
            break;
        }
        case FREYA_OPCODE_NOT:
            freya_a64_ldur(&gen, 9, TOP, -24);
            freya_a64_cmp_imm(&gen, 9, 0);
            freya_a64_cset(&gen, 9, FREYA_A64_EQ);
            freya_a64_stur(&gen, 9, TOP, -24);
            break;
        case FREYA_OPCODE_JUMP: {
            int64_t target = (int64_t)offset + 5 +
                             freya_jit_read_i32(chunk, offset + 1);
            freya_a64_b_to(&gen, (size_t)target);
            break;
        }
        case FREYA_OPCODE_JUMP_IF_FALSE:
        case FREYA_OPCODE_JUMP_IF_FALSE_KEEP:
        case FREYA_OPCODE_JUMP_IF_TRUE_KEEP: {
            int64_t target = (int64_t)offset + 5 +
                             freya_jit_read_i32(chunk, offset + 1);
            size_t skip;
            freya_a64_ldur(&gen, 9, TOP, -24);
            if (opcode == FREYA_OPCODE_JUMP_IF_FALSE) {
                freya_a64_sub_imm(&gen, TOP, TOP, 32, 17);
            }
            skip = opcode == FREYA_OPCODE_JUMP_IF_TRUE_KEEP
                       ? freya_a64_cbz(&gen, 9)
                       : freya_a64_cbnz(&gen, 9);
            freya_a64_b_to(&gen, (size_t)target);
            freya_a64_patch_here(&gen, skip);
            break;
        }
        case FREYA_OPCODE_BUILD_RANGE: {
            uint8_t inclusive = chunk->code[offset + 1];
            freya_a64_ldur(&gen, 9, TOP, -56);  /* start payload */
            freya_a64_ldur(&gen, 10, TOP, -24); /* end payload */
            freya_a64_sub_imm(&gen, TOP, TOP, 32, 17);
            freya_a64_mov_imm32(&gen, 11, FREYA_TYPE_RANGE);
            freya_a64_stur_w(&gen, 11, TOP, -32);
            freya_a64_stur(&gen, 9, TOP, -24);
            freya_a64_stur(&gen, 10, TOP, -16);
            freya_a64_mov_imm32(&gen, 11, inclusive);
            freya_a64_stur_w(&gen, 11, TOP, -8);
            break;
        }
        case FREYA_OPCODE_RANGE_START:
        case FREYA_OPCODE_RANGE_END:
        case FREYA_OPCODE_RANGE_INCLUSIVE: {
            int disp = opcode == FREYA_OPCODE_RANGE_START  ? -24
                       : opcode == FREYA_OPCODE_RANGE_END ? -16
                                                          : -8;
            freya_a64_ldur(&gen, 9, TOP, disp);
            freya_a64_mov_imm32(&gen, 11,
                                opcode == FREYA_OPCODE_RANGE_INCLUSIVE
                                    ? FREYA_TYPE_BOOLEAN
                                    : FREYA_TYPE_INTEGER);
            freya_a64_stur_w(&gen, 11, TOP, -32);
            freya_a64_stur(&gen, 9, TOP, -24);
            freya_a64_stur(&gen, 31, TOP, -16);
            freya_a64_stur(&gen, 31, TOP, -8);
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
                freya_a64_ldur_w(&gen, 10, TOP, -64);
                freya_a64_cmp_imm(&gen, 10,
                                  (uint32_t)operand_kind);
                helper[helper_count++] =
                    freya_a64_b_cond(&gen, FREYA_A64_NE);
            }
            if (depth < 1 ||
                freya_jit_slot_kind(kind_states, kind_width,
                                    offset,
                                    locals + (size_t)depth - 1) !=
                    (uint8_t)operand_kind) {
                freya_a64_ldur_w(&gen, 10, TOP, -32);
                freya_a64_cmp_imm(&gen, 10,
                                  (uint32_t)operand_kind);
                helper[helper_count++] =
                    freya_a64_b_cond(&gen, FREYA_A64_NE);
            }
            freya_a64_ldur(&gen, 9, TOP, -56);  /* left */
            freya_a64_ldur(&gen, 10, TOP, -24); /* right */
            if (is_compare) {
                freya_a64_cmp_reg(&gen, 9, 10);
                if (next_is(chunk, ip, is_target,
                            FREYA_OPCODE_JUMP_IF_FALSE) &&
                    ip + 5 < chunk->count) {
                    int64_t target = (int64_t)ip + 5 +
                                     freya_jit_read_i32(chunk, ip + 1);
                    freya_a64_sub_imm(&gen, TOP, TOP, 64, 17);
                    emit_branch_if_false(
                        &gen, integer_compare_cond(opcode),
                        (size_t)target);
                    freya_a64_b_to(&gen, ip + 5);
                }
                freya_a64_cset(&gen, 9, integer_compare_cond(opcode));
            } else if (opcode == FREYA_OPCODE_ADD_INTEGER ||
                       opcode == FREYA_OPCODE_SUB_INTEGER ||
                       opcode == FREYA_OPCODE_MUL_INTEGER) {
                if (opcode == FREYA_OPCODE_MUL_INTEGER) {
                    freya_a64_alu_reg(&gen, FREYA_A64_MUL, 12, 9, 10);
                    freya_a64_alu_reg(&gen, FREYA_A64_SMULH, 11, 9,
                                      10);
                    freya_a64_cmp_asr(&gen, 11, 12, 63);
                    emit_cond_error(&gen, FREYA_A64_NE,
                                    FREYA_JIT_ERROR_OVERFLOW, offset,
                                    locals, depth);
                    freya_a64_mov_reg(&gen, 9, 12);
                } else {
                    freya_a64_alu_reg(&gen,
                                      opcode == FREYA_OPCODE_ADD_INTEGER
                                          ? FREYA_A64_ADDS
                                          : FREYA_A64_SUBS,
                                      9, 9, 10);
                    emit_cond_error(&gen, FREYA_A64_VS,
                                    FREYA_JIT_ERROR_OVERFLOW, offset,
                                    locals, depth);
                }
            } else if (opcode == FREYA_OPCODE_DIV_INTEGER ||
                       opcode == FREYA_OPCODE_MOD_INTEGER) {
                size_t ok1;
                size_t ok2;
                size_t done_pos = 0;
                freya_a64_cmp_imm(&gen, 10, 0);
                emit_cond_error(
                    &gen, FREYA_A64_EQ,
                    opcode == FREYA_OPCODE_DIV_INTEGER
                        ? FREYA_JIT_ERROR_DIVISION_BY_ZERO
                        : FREYA_JIT_ERROR_MODULO_BY_ZERO,
                    offset, locals, depth);
                freya_a64_mov_imm64(&gen, 11, (uint64_t)INT64_MIN);
                freya_a64_cmp_reg(&gen, 9, 11);
                ok1 = freya_a64_b_cond(&gen, FREYA_A64_NE);
                freya_a64_cmn_imm(&gen, 10, 1);
                ok2 = freya_a64_b_cond(&gen, FREYA_A64_NE);
                if (opcode == FREYA_OPCODE_DIV_INTEGER) {
                    emit_error_stub(&gen, FREYA_JIT_ERROR_OVERFLOW,
                                    offset, locals, depth);
                } else {
                    freya_a64_mov_imm64(&gen, 9, 0);
                    done_pos = freya_a64_b_local(&gen);
                }
                freya_a64_patch_here(&gen, ok1);
                freya_a64_patch_here(&gen, ok2);
                if (opcode == FREYA_OPCODE_DIV_INTEGER) {
                    freya_a64_alu_reg(&gen, FREYA_A64_SDIV, 9, 9, 10);
                } else {
                    freya_a64_alu_reg(&gen, FREYA_A64_SDIV, 11, 9,
                                      10);
                    freya_a64_msub(&gen, 9, 11, 10, 9);
                    freya_a64_patch_here(&gen, done_pos);
                }
            } else if (opcode == FREYA_OPCODE_SHL_INTEGER ||
                       opcode == FREYA_OPCODE_SHR_INTEGER) {
                freya_a64_cmp_imm(&gen, 10, 64);
                emit_cond_error(&gen, FREYA_A64_HS,
                                FREYA_JIT_ERROR_SHIFT, offset, locals,
                                depth);
                freya_a64_alu_reg(&gen,
                                  opcode == FREYA_OPCODE_SHL_INTEGER
                                      ? FREYA_A64_LSLV
                                      : FREYA_A64_ASRV,
                                  9, 9, 10);
            } else if (opcode == FREYA_OPCODE_BIT_AND_INTEGER) {
                freya_a64_alu_reg(&gen, FREYA_A64_AND, 9, 9, 10);
            } else if (opcode == FREYA_OPCODE_BIT_OR_INTEGER) {
                freya_a64_alu_reg(&gen, FREYA_A64_ORR, 9, 9, 10);
            } else {
                freya_a64_alu_reg(&gen, FREYA_A64_EOR, 9, 9, 10);
            }
            emit_binary_result(&gen, is_compare ? FREYA_TYPE_BOOLEAN
                                                : FREYA_TYPE_INTEGER);
            if (helper_count > 0) {
                next = freya_a64_b_local(&gen);
                for (hi = 0; hi < helper_count; hi++) {
                    freya_a64_patch_here(&gen, helper[hi]);
                }
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_binary,
                    (uint64_t)opcode, offset, locals, depth);
                freya_a64_patch_here(&gen, next);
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
                freya_a64_ldur_w(&gen, 10, TOP, -64);
                freya_a64_cmp_imm(&gen, 10, FREYA_TYPE_FLOAT);
                helper[helper_count++] =
                    freya_a64_b_cond(&gen, FREYA_A64_NE);
            }
            if (depth < 1 ||
                freya_jit_slot_kind(kind_states, kind_width,
                                    offset,
                                    locals + (size_t)depth - 1) !=
                    FREYA_TYPE_FLOAT) {
                freya_a64_ldur_w(&gen, 10, TOP, -32);
                freya_a64_cmp_imm(&gen, 10, FREYA_TYPE_FLOAT);
                helper[helper_count++] =
                    freya_a64_b_cond(&gen, FREYA_A64_NE);
            }
            freya_a64_ldur(&gen, 9, TOP, -56);
            freya_a64_ldur(&gen, 10, TOP, -24);
            freya_a64_fmov_d_x(&gen, 0, 9);
            freya_a64_fmov_d_x(&gen, 1, 10);
            if (is_compare) {
                int cond = FREYA_A64_EQ;
                freya_a64_fcmp(&gen, 0, 1);
                switch (opcode) {
                case FREYA_OPCODE_EQ_FLOAT: cond = FREYA_A64_EQ; break;
                case FREYA_OPCODE_NE_FLOAT: cond = FREYA_A64_NE; break;
                case FREYA_OPCODE_LT_FLOAT: cond = FREYA_A64_LO; break;
                case FREYA_OPCODE_LE_FLOAT: cond = FREYA_A64_LS; break;
                case FREYA_OPCODE_GT_FLOAT: cond = FREYA_A64_GT; break;
                default: cond = FREYA_A64_GE; break;
                }
                if (next_is(chunk, ip, is_target,
                            FREYA_OPCODE_JUMP_IF_FALSE) &&
                    ip + 5 < chunk->count) {
                    int64_t target = (int64_t)ip + 5 +
                                     freya_jit_read_i32(chunk, ip + 1);
                    freya_a64_sub_imm(&gen, TOP, TOP, 64, 17);
                    emit_branch_if_false(&gen, cond, (size_t)target);
                    freya_a64_b_to(&gen, ip + 5);
                }
                freya_a64_cset(&gen, 9, cond);
                emit_binary_result(&gen, FREYA_TYPE_BOOLEAN);
            } else {
                if (opcode == FREYA_OPCODE_DIV_FLOAT) {
                    freya_a64_fcmp_zero(&gen, 1);
                    emit_cond_error(
                        &gen, FREYA_A64_EQ,
                        FREYA_JIT_ERROR_DIVISION_BY_ZERO, offset,
                        locals, depth);
                }
                freya_a64_falu(&gen,
                               opcode == FREYA_OPCODE_ADD_FLOAT
                                   ? FREYA_A64_FADD
                                   : opcode == FREYA_OPCODE_SUB_FLOAT
                                         ? FREYA_A64_FSUB
                                         : opcode ==
                                                   FREYA_OPCODE_MUL_FLOAT
                                               ? FREYA_A64_FMUL
                                               : FREYA_A64_FDIV,
                               0, 0, 1);
                freya_a64_fmov_x_d(&gen, 9, 0);
                emit_binary_result(&gen, FREYA_TYPE_FLOAT);
            }
            if (helper_count > 0) {
                next = freya_a64_b_local(&gen);
                for (hi = 0; hi < helper_count; hi++) {
                    freya_a64_patch_here(&gen, helper[hi]);
                }
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_binary,
                    (uint64_t)opcode, offset, locals, depth);
                freya_a64_patch_here(&gen, next);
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
                freya_a64_ldur_w(&gen, 10, TOP, -32);
                freya_a64_cmp_imm(&gen, 10,
                                  (uint32_t)operand_kind);
                helper = freya_a64_b_cond(&gen, FREYA_A64_NE);
            }
            freya_a64_ldur(&gen, 9, TOP, -24);
            if (opcode == FREYA_OPCODE_NEG_INTEGER) {
                size_t ok;
                freya_a64_mov_imm64(&gen, 11, (uint64_t)INT64_MIN);
                freya_a64_cmp_reg(&gen, 9, 11);
                ok = freya_a64_b_cond(&gen, FREYA_A64_NE);
                emit_error_stub(&gen, FREYA_JIT_ERROR_OVERFLOW,
                                offset, locals, depth);
                freya_a64_patch_here(&gen, ok);
                freya_a64_alu_reg(&gen, FREYA_A64_SUB, 9, 31, 9);
            } else if (opcode == FREYA_OPCODE_BIT_NOT_INTEGER) {
                freya_a64_alu_reg(&gen, FREYA_A64_ORN, 9, 31, 9);
            } else {
                freya_a64_mov_imm64(&gen, 10,
                                    UINT64_C(0x8000000000000000));
                freya_a64_alu_reg(&gen, FREYA_A64_EOR, 9, 9, 10);
            }
            freya_a64_stur(&gen, 9, TOP, -24);
            if (!proven) {
                next = freya_a64_b_local(&gen);
                freya_a64_patch_here(&gen, helper);
                emit_helper_call(
                    &gen, (uintptr_t)&freya_jit_op_unary,
                    pack_op(opcode, 0, 0, 0), offset, locals,
                    depth);
                freya_a64_patch_here(&gen, next);
            }
            break;
        }
        case FREYA_OPCODE_RETURN:
            emit_helper_call(&gen, (uintptr_t)&freya_jit_op_return, 0,
                             offset, locals, depth);
            freya_a64_b_to(&gen, SIZE_MAX);
            break;
        case FREYA_OPCODE_DEFER_PUSH:
        case FREYA_OPCODE_DEFER_RUN: {
            /* Segment bound as in general.c: a flagged
               spliced push names it through its site, the
               caller body's own push through the function. */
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
                /* The flagged registration already wrote
                   the record; the push emits nothing. */
            } else if (opcode == FREYA_OPCODE_DEFER_RUN &&
                       inlined != NULL &&
                       inlined->inline_check[offset] == 13) {
                /* Inline cleanup discard, mirroring
                   general.c. */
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
            /* Suspend, mirroring general.c. */
            emit_helper_call(&gen, (uintptr_t)&freya_jit_op_yield,
                             (uint64_t)(offset + 1), offset, locals,
                             depth);
            freya_a64_b_to(&gen, SIZE_MAX);
            break;
        case FREYA_OPCODE_AWAIT:
            /* Ready continues, pending suspends; see general.c. */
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
                    freya_a64_ldr(&gen, 9, CTX, 56);
                    freya_a64_ldr(&gen, 10, 9, 0);
                    skip_drain = freya_a64_cbz(&gen, 10);
                    emit_helper_call(&gen,
                                     (uintptr_t)&freya_jit_op_drain,
                                     0, offset, locals, depth);
                    freya_a64_patch_here(&gen, skip_drain);
                }
                freya_a64_ldr(&gen, 9, CTX, 24);
                freya_a64_ldr(&gen, 10, 9, 0);
                freya_a64_cmp_imm(&gen, 10, 256);
                emit_cond_error(&gen, FREYA_A64_HS,
                                FREYA_JIT_ERROR_RECURSION_LIMIT,
                                offset, locals, depth);
                if (inlined->sites[offset].nested) {
                    freya_a64_add_imm(&gen, 10, 10, 1, 17);
                    freya_a64_str(&gen, 10, 9, 0);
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
            } else if (opcode ==
                       FREYA_OPCODE_BUILD_STRUCT_FUSED) {
                emit_sp_call_struct(
                    &gen,
                    (uintptr_t)&freya_jit_build_struct_fused,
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
            /* Store-back concat, mirroring general.c: the
               helper applies the VM refcount-2 same-slot
               check so s += chunk grows in place. */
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
            /* Array fast path, mirroring the x86-64 emitter:
               in-bounds integer index, base refcount above one, and
               the array already a buffered purple GC root so the
               skipped decrement hook only delays a collection
               trigger. Everything else takes the helper. */
            size_t helper[12];
            size_t done;
            size_t range_done;
            size_t next;
            size_t i;
            freya_a64_ldur_w(&gen, 10, TOP, -64);
            freya_a64_cmp_imm(&gen, 10, FREYA_TYPE_ARRAY);
            helper[0] = freya_a64_b_cond(&gen, FREYA_A64_NE);
            freya_a64_ldur_w(&gen, 10, TOP, -60); /* SHARED */
            freya_a64_cmp_imm(&gen, 10, 1);
            helper[11] = freya_a64_b_cond(&gen, FREYA_A64_EQ);
            freya_a64_ldur_w(&gen, 10, TOP, -32);
            freya_a64_cmp_imm(&gen, 10, FREYA_TYPE_INTEGER);
            helper[1] = freya_a64_b_cond(&gen, FREYA_A64_NE);
            freya_a64_ldur(&gen, 9, TOP, -24);        /* index */
            freya_a64_ldur(&gen, 10, TOP, -56);       /* array */
            freya_a64_ldr(&gen, 11, 10, 8);           /* length */
            freya_a64_cmp_reg(&gen, 9, 11);
            helper[2] = freya_a64_b_cond(&gen, FREYA_A64_HS);
            freya_a64_ldr(&gen, 11, 10, 0);           /* refcount */
            freya_a64_cmp_imm(&gen, 11, 1);
            helper[3] = freya_a64_b_cond(&gen, FREYA_A64_LS);
            freya_a64_ldr_w(&gen, 11, 10, 24);        /* gc_color */
            freya_a64_cmp_imm(&gen, 11, 3);           /* purple */
            helper[4] = freya_a64_b_cond(&gen, FREYA_A64_NE);
            freya_a64_ldr_w(&gen, 11, 10, 28);        /* gc_buffered */
            helper[5] = freya_a64_cbz_w(&gen, 11);
            freya_a64_lsl_imm(&gen, 9, 9, 5);
            freya_a64_alu_reg(&gen, FREYA_A64_ADD, 9, 9, 10);
            freya_a64_add_imm(&gen, 9, 9, 40, 17);   /* element */
            freya_a64_ldr_w(&gen, 11, 9, 0);
            freya_a64_cmp_imm(&gen, 11, FREYA_TYPE_STRUCT);
            helper[6] = freya_a64_b_cond(&gen, FREYA_A64_EQ);
            freya_a64_cmp_imm(&gen, 11, FREYA_TYPE_ENUM);
            {
                size_t not_enum =
                    freya_a64_b_cond(&gen, FREYA_A64_NE);
                size_t inline_element;
                freya_a64_ldr_w(&gen, 11, 9, 4);
                /* inline marker */
                helper[7] = freya_a64_cbz_w(&gen, 11);
                helper[10] = emit_fused_marker_branch(&gen, 11);
                inline_element = freya_a64_b_local(&gen);
                freya_a64_patch_here(&gen, not_enum);
                freya_a64_ldr_w(&gen, 11, 9, 0);
                freya_a64_cmp_imm(&gen, 11, FREYA_TYPE_TUPLE);
                helper[8] = freya_a64_b_cond(&gen, FREYA_A64_EQ);
                freya_a64_cmp_imm(&gen, 11, FREYA_TYPE_REFERENCE);
                helper[9] = freya_a64_b_cond(&gen, FREYA_A64_EQ);
                freya_a64_patch_here(&gen, inline_element);
            }
            freya_a64_ldr(&gen, 11, 10, 0);
            freya_a64_sub_imm(&gen, 11, 11, 1, 17);
            freya_a64_str(&gen, 11, 10, 0);           /* release base */
            freya_a64_ldp(&gen, 11, 12, 9, 0);
            freya_a64_stp(&gen, 11, 12, TOP, -64);
            freya_a64_ldp(&gen, 11, 12, 9, 16);
            freya_a64_stp(&gen, 11, 12, TOP, -48);
            freya_a64_ldur_w(&gen, 11, TOP, -64);
            freya_a64_cmp_imm(&gen, 11, FREYA_TYPE_STRING);
            done = freya_a64_b_cond(&gen, FREYA_A64_LO);
            freya_a64_cmp_imm(&gen, 11, FREYA_TYPE_RANGE);
            range_done = freya_a64_b_cond(&gen, FREYA_A64_EQ);
            {
                size_t retain_ptr;
                size_t enum_done;
                freya_a64_cmp_imm(&gen, 11, FREYA_TYPE_ENUM);
                retain_ptr = freya_a64_b_cond(&gen, FREYA_A64_NE);
                freya_a64_ldur_w(&gen, 11, TOP, -60);
                /* inline marker */
                enum_done = freya_a64_cbz_w(&gen, 11);
                /* A slotted element never reaches here; the
                   element check sent it to the helper. An
                   inline payload retains in place. */
                emit_retain_inline_payload(&gen, -60, -40);
                {
                    size_t retained = freya_a64_b_local(&gen);
                    freya_a64_patch_here(&gen, retain_ptr);
                    retain_ptr = retained;
                }
                freya_a64_ldur(&gen, 11, TOP, -56);
                freya_a64_ldr(&gen, 12, 11, 0);
                freya_a64_cmp_reg(&gen, 12, 31);
                {
                    size_t immortal_done =
                        freya_a64_b_cond(&gen, FREYA_A64_LT);
                    freya_a64_add_imm(&gen, 12, 12, 1, 17);
                    freya_a64_str(&gen, 12, 11, 0);
                    freya_a64_patch_here(&gen, immortal_done);
                }
                freya_a64_patch_here(&gen, retain_ptr);
                freya_a64_patch_here(&gen, enum_done);
                freya_a64_patch_here(&gen, range_done);
                freya_a64_patch_here(&gen, done);
                freya_a64_sub_imm(&gen, TOP, TOP, 32, 17);
                next = freya_a64_b_local(&gen);
            }
            for (i = 0; i < 12; i++) {
                freya_a64_patch_here(&gen, helper[i]);
            }
            emit_helper_call(&gen, (uintptr_t)&freya_jit_op_binary,
                             (uint64_t)opcode, offset, locals, depth);
            freya_a64_patch_here(&gen, next);
            break;
        }
        default:
            /* Remaining opcodes are the binary handler
               operations and the TO_STRING unary operations.
               The reference opcodes are named cases above and
               never reach this default, mirroring general.c. */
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
    freya_a64_mov_imm32(&gen, 0, UINT32_C(0xffffffff));
    {
        size_t epilogue = gen.code.count;
        FreyaJitUnwind unwind;
        freya_a64_str(&gen, TOP, FRAME, 8);
        freya_a64_ldp(&gen, 29, 30, SP, 0);
        freya_a64_ldp(&gen, 19, 20, SP, 16);
        freya_a64_ldp(&gen, 21, 22, SP, 32);
        freya_a64_add_imm(&gen, SP, SP, 48, 9);
        freya_a64_ret(&gen);
        freya_jit_emit_patch(&gen, epilogue);
        /* The epilogue scope starts at the first register
           restore, after the operand-top store. */
        unwind.kind = FREYA_JIT_UNWIND_ARM64_GENERAL;
        unwind.frame_bytes = 48;
        unwind.epilog_offset = epilogue + 4;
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
