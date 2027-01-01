#ifndef FREYA_JIT_ARM64_H
#define FREYA_JIT_ARM64_H

#include <stddef.h>
#include <stdint.h>

#include "jit/emit_state.h"

/* AArch64 instruction encoders for the baseline JIT emitters
   (scalar_arm64.c, general_arm64.c). One calling convention shape
   covers all three operating systems: arguments in x0-x7, result
   in x0, x19-x28 and d8-d15 callee-saved, 16-byte stack alignment
   at calls (AAPCS64 on Linux and macOS, the Windows ARM64 ABI;
   neither uses shadow space). Generated code never touches x18,
   which macOS and Windows reserve for the platform. Every
   encoding here is a fixed template with register and immediate
   fields filled in. */

enum {
    FREYA_A64_EQ = 0,
    FREYA_A64_NE = 1,
    FREYA_A64_HS = 2, /* unsigned >= */
    FREYA_A64_LO = 3, /* unsigned < */
    FREYA_A64_MI = 4, /* negative */
    FREYA_A64_VS = 6, /* overflow */
    FREYA_A64_HI = 8, /* unsigned > */
    FREYA_A64_LS = 9, /* unsigned <= */
    FREYA_A64_GE = 10,
    FREYA_A64_LT = 11,
    FREYA_A64_GT = 12,
    FREYA_A64_LE = 13
};

static inline void freya_a64_insn(FreyaJitEmit *gen, uint32_t word) {
    freya_emit_u32(&gen->code, word);
}

static inline void freya_a64_mov_imm64(FreyaJitEmit *gen, int rd,
                                       uint64_t value) {
    int shift;
    freya_a64_insn(gen, UINT32_C(0xd2800000) |
                            ((uint32_t)(value & 0xffff) << 5) |
                            (uint32_t)rd);
    for (shift = 16; shift < 64; shift += 16) {
        uint32_t chunk = (uint32_t)((value >> shift) & 0xffff);
        if (chunk != 0) {
            freya_a64_insn(gen, UINT32_C(0xf2800000) |
                                    ((uint32_t)(shift / 16) << 21) |
                                    (chunk << 5) | (uint32_t)rd);
        }
    }
}

/* mov w<rd>, #value; writing a W register zeroes the top half. */
static inline void freya_a64_mov_imm32(FreyaJitEmit *gen, int rd,
                                       uint32_t value) {
    freya_a64_insn(gen, UINT32_C(0x52800000) |
                            ((value & 0xffff) << 5) | (uint32_t)rd);
    if ((value >> 16) != 0) {
        freya_a64_insn(gen, UINT32_C(0x72800000) | (1u << 21) |
                                ((value >> 16) << 5) | (uint32_t)rd);
    }
}

static inline void freya_a64_mov_reg(FreyaJitEmit *gen, int rd,
                                     int rm) {
    freya_a64_insn(gen, UINT32_C(0xaa0003e0) | ((uint32_t)rm << 16) |
                            (uint32_t)rd);
}

/* add/sub with an immediate of any size; scratch must differ from
   rd and rn when the immediate does not fit in 12 bits. */
static inline void freya_a64_add_imm(FreyaJitEmit *gen, int rd,
                                     int rn, uint64_t imm, int scratch) {
    if (imm <= 4095) {
        freya_a64_insn(gen, UINT32_C(0x91000000) |
                                ((uint32_t)imm << 10) |
                                ((uint32_t)rn << 5) | (uint32_t)rd);
    } else {
        freya_a64_mov_imm64(gen, scratch, imm);
        freya_a64_insn(gen, UINT32_C(0x8b000000) |
                                ((uint32_t)scratch << 16) |
                                ((uint32_t)rn << 5) | (uint32_t)rd);
    }
}

static inline void freya_a64_sub_imm(FreyaJitEmit *gen, int rd,
                                     int rn, uint64_t imm, int scratch) {
    if (imm <= 4095) {
        freya_a64_insn(gen, UINT32_C(0xd1000000) |
                                ((uint32_t)imm << 10) |
                                ((uint32_t)rn << 5) | (uint32_t)rd);
    } else {
        freya_a64_mov_imm64(gen, scratch, imm);
        freya_a64_insn(gen, UINT32_C(0xcb000000) |
                                ((uint32_t)scratch << 16) |
                                ((uint32_t)rn << 5) | (uint32_t)rd);
    }
}

/* Three-register data processing: opcode is the full base word. */
static inline void freya_a64_alu_reg(FreyaJitEmit *gen,
                                     uint32_t opcode, int rd, int rn,
                                     int rm) {
    freya_a64_insn(gen, opcode | ((uint32_t)rm << 16) |
                            ((uint32_t)rn << 5) | (uint32_t)rd);
}

#define FREYA_A64_ADD 0x8b000000u
#define FREYA_A64_SUB 0xcb000000u
#define FREYA_A64_ADDS 0xab000000u
#define FREYA_A64_SUBS 0xeb000000u
#define FREYA_A64_AND 0x8a000000u
#define FREYA_A64_ORR 0xaa000000u
#define FREYA_A64_EOR 0xca000000u
#define FREYA_A64_LSLV 0x9ac02000u
#define FREYA_A64_ASRV 0x9ac02800u
#define FREYA_A64_MUL 0x9b007c00u   /* madd rd, rn, rm, xzr */
#define FREYA_A64_SMULH 0x9b407c00u
#define FREYA_A64_SDIV 0x9ac00c00u
#define FREYA_A64_ORN 0xaa200000u /* mvn rd, rm is orn rd, xzr, rm */

/* msub rd, rn, rm, ra: rd = ra - rn * rm */
static inline void freya_a64_msub(FreyaJitEmit *gen, int rd, int rn,
                                  int rm, int ra) {
    freya_a64_insn(gen, UINT32_C(0x9b008000) | ((uint32_t)rm << 16) |
                            ((uint32_t)ra << 10) |
                            ((uint32_t)rn << 5) | (uint32_t)rd);
}

static inline void freya_a64_cmp_reg(FreyaJitEmit *gen, int rn,
                                     int rm) {
    freya_a64_alu_reg(gen, FREYA_A64_SUBS, 31, rn, rm);
}

static inline void freya_a64_cmp_imm(FreyaJitEmit *gen, int rn,
                                     uint32_t imm) {
    freya_a64_insn(gen, UINT32_C(0xf100001f) | (imm << 10) |
                            ((uint32_t)rn << 5));
}

/* adds/subs rd, rn, #imm (imm12), setting the condition flags. */
static inline void freya_a64_adds_imm(FreyaJitEmit *gen, int rd,
                                      int rn, uint32_t imm) {
    freya_a64_insn(gen, UINT32_C(0xb1000000) | (imm << 10) |
                            ((uint32_t)rn << 5) | (uint32_t)rd);
}

static inline void freya_a64_subs_imm(FreyaJitEmit *gen, int rd,
                                      int rn, uint32_t imm) {
    freya_a64_insn(gen, UINT32_C(0xf1000000) | (imm << 10) |
                            ((uint32_t)rn << 5) | (uint32_t)rd);
}

/* lsl rd, rn, #shift (ubfm) and asr rd, rn, #shift (sbfm). */
static inline void freya_a64_lsl_imm(FreyaJitEmit *gen, int rd,
                                     int rn, int shift) {
    freya_a64_insn(gen, UINT32_C(0xd3400000) |
                            ((uint32_t)((64 - shift) & 63) << 16) |
                            ((uint32_t)(63 - shift) << 10) |
                            ((uint32_t)rn << 5) | (uint32_t)rd);
}

static inline void freya_a64_asr_imm(FreyaJitEmit *gen, int rd,
                                     int rn, int shift) {
    freya_a64_insn(gen, UINT32_C(0x93400000) |
                            ((uint32_t)shift << 16) |
                            (63u << 10) | ((uint32_t)rn << 5) |
                            (uint32_t)rd);
}

/* cmn rn, #imm: compares rn against -imm. */
static inline void freya_a64_cmn_imm(FreyaJitEmit *gen, int rn,
                                     uint32_t imm) {
    freya_a64_insn(gen, UINT32_C(0xb100001f) | (imm << 10) |
                            ((uint32_t)rn << 5));
}

/* cmp rn, rm, asr #shift */
static inline void freya_a64_cmp_asr(FreyaJitEmit *gen, int rn,
                                     int rm, int shift) {
    freya_a64_insn(gen, UINT32_C(0xeb00001f) | (2u << 22) |
                            ((uint32_t)rm << 16) |
                            ((uint32_t)shift << 10) |
                            ((uint32_t)rn << 5));
}

static inline void freya_a64_cset(FreyaJitEmit *gen, int rd,
                                  int cond) {
    /* csinc rd, xzr, xzr, invert(cond) */
    freya_a64_insn(gen, UINT32_C(0x9a9f07e0) |
                            ((uint32_t)(cond ^ 1) << 12) | (uint32_t)rd);
}

/* lsr rd, rn, #shift (ubfm) and eor rd, rn, rm, lsr
   #shift, for the splitmix64 finalizer the collection
   probe hash runs. */
static inline void freya_a64_lsr_imm(FreyaJitEmit *gen, int rd,
                                     int rn, int shift) {
    freya_a64_insn(gen, UINT32_C(0xd3400000) |
                            ((uint32_t)shift << 16) | (63u << 10) |
                            ((uint32_t)rn << 5) | (uint32_t)rd);
}

static inline void freya_a64_eor_lsr(FreyaJitEmit *gen, int rd,
                                     int rn, int rm, int shift) {
    freya_a64_insn(gen, UINT32_C(0xca400000) |
                            ((uint32_t)rm << 16) |
                            ((uint32_t)shift << 10) |
                            ((uint32_t)rn << 5) | (uint32_t)rd);
}

/* cmp wn, wm, sxtw xd, wn, and mov wd, wm (zero-extending
   the word), for payload kind and normalization work. */
static inline void freya_a64_cmp_w_reg(FreyaJitEmit *gen, int rn,
                                       int rm) {
    freya_a64_insn(gen, UINT32_C(0x6b00001f) |
                            ((uint32_t)rm << 16) |
                            ((uint32_t)rn << 5));
}

static inline void freya_a64_sxtw(FreyaJitEmit *gen, int rd,
                                  int rn) {
    freya_a64_insn(gen, UINT32_C(0x93407c00) |
                            ((uint32_t)rn << 5) | (uint32_t)rd);
}

static inline void freya_a64_mov_w_reg(FreyaJitEmit *gen, int rd,
                                       int rm) {
    freya_a64_insn(gen, UINT32_C(0x2a0003e0) |
                            ((uint32_t)rm << 16) | (uint32_t)rd);
}

/* and rd, rn, #31 (ubfm rd, rn, #0, #4): the inline
   payload kind out of its marker, whose bit above the
   five kind bits names a SHARED payload form. */
static inline void freya_a64_mask_kind(FreyaJitEmit *gen, int rd,
                                       int rn) {
    freya_a64_insn(gen, UINT32_C(0xd3401000) |
                            ((uint32_t)rn << 5) | (uint32_t)rd);
}

/* Loads and stores. The scaled forms take a non-negative offset
   that is a multiple of the access size; the unscaled forms take
   a signed byte offset in [-256, 255]. */
static inline void freya_a64_ldr(FreyaJitEmit *gen, int rt, int rn,
                                 uint32_t offset) {
    freya_a64_insn(gen, UINT32_C(0xf9400000) | ((offset / 8) << 10) |
                            ((uint32_t)rn << 5) | (uint32_t)rt);
}

static inline void freya_a64_str(FreyaJitEmit *gen, int rt, int rn,
                                 uint32_t offset) {
    freya_a64_insn(gen, UINT32_C(0xf9000000) | ((offset / 8) << 10) |
                            ((uint32_t)rn << 5) | (uint32_t)rt);
}

static inline void freya_a64_ldr_w(FreyaJitEmit *gen, int rt, int rn,
                                   uint32_t offset) {
    freya_a64_insn(gen, UINT32_C(0xb9400000) | ((offset / 4) << 10) |
                            ((uint32_t)rn << 5) | (uint32_t)rt);
}

static inline void freya_a64_str_w(FreyaJitEmit *gen, int rt, int rn,
                                   uint32_t offset) {
    freya_a64_insn(gen, UINT32_C(0xb9000000) | ((offset / 4) << 10) |
                            ((uint32_t)rn << 5) | (uint32_t)rt);
}

static inline void freya_a64_ldur(FreyaJitEmit *gen, int rt, int rn,
                                  int offset) {
    freya_a64_insn(gen, UINT32_C(0xf8400000) |
                            (((uint32_t)offset & 0x1ff) << 12) |
                            ((uint32_t)rn << 5) | (uint32_t)rt);
}

static inline void freya_a64_stur(FreyaJitEmit *gen, int rt, int rn,
                                  int offset) {
    freya_a64_insn(gen, UINT32_C(0xf8000000) |
                            (((uint32_t)offset & 0x1ff) << 12) |
                            ((uint32_t)rn << 5) | (uint32_t)rt);
}

static inline void freya_a64_ldur_w(FreyaJitEmit *gen, int rt,
                                    int rn, int offset) {
    freya_a64_insn(gen, UINT32_C(0xb8400000) |
                            (((uint32_t)offset & 0x1ff) << 12) |
                            ((uint32_t)rn << 5) | (uint32_t)rt);
}

static inline void freya_a64_stur_w(FreyaJitEmit *gen, int rt,
                                    int rn, int offset) {
    freya_a64_insn(gen, UINT32_C(0xb8000000) |
                            (((uint32_t)offset & 0x1ff) << 12) |
                            ((uint32_t)rn << 5) | (uint32_t)rt);
}

/* ldr rt, [rn, #offset]! and str rt, [rn], #offset */
static inline void freya_a64_ldr_pre(FreyaJitEmit *gen, int rt,
                                     int rn, int offset) {
    freya_a64_insn(gen, UINT32_C(0xf8400c00) |
                            (((uint32_t)offset & 0x1ff) << 12) |
                            ((uint32_t)rn << 5) | (uint32_t)rt);
}

static inline void freya_a64_str_post(FreyaJitEmit *gen, int rt,
                                      int rn, int offset) {
    freya_a64_insn(gen, UINT32_C(0xf8000400) |
                            (((uint32_t)offset & 0x1ff) << 12) |
                            ((uint32_t)rn << 5) | (uint32_t)rt);
}

static inline void freya_a64_ldp(FreyaJitEmit *gen, int rt, int rt2,
                                 int rn, int offset) {
    freya_a64_insn(gen, UINT32_C(0xa9400000) |
                            (((uint32_t)(offset / 8) & 0x7f) << 15) |
                            ((uint32_t)rt2 << 10) |
                            ((uint32_t)rn << 5) | (uint32_t)rt);
}

static inline void freya_a64_stp(FreyaJitEmit *gen, int rt, int rt2,
                                 int rn, int offset) {
    freya_a64_insn(gen, UINT32_C(0xa9000000) |
                            (((uint32_t)(offset / 8) & 0x7f) << 15) |
                            ((uint32_t)rt2 << 10) |
                            ((uint32_t)rn << 5) | (uint32_t)rt);
}

/* Register-offset loads and stores: ldr/str rt, [rn, rm]
   and the lsl #3 scaled forms the bucket walk indexes
   with, plus the word and byte loads key comparison
   reads. */
static inline void freya_a64_ldr_reg(FreyaJitEmit *gen, int rt,
                                     int rn, int rm) {
    freya_a64_insn(gen, UINT32_C(0xf8606800) |
                            ((uint32_t)rm << 16) |
                            ((uint32_t)rn << 5) | (uint32_t)rt);
}

static inline void freya_a64_ldr_reg_lsl3(FreyaJitEmit *gen,
                                          int rt, int rn, int rm) {
    freya_a64_insn(gen, UINT32_C(0xf8607800) |
                            ((uint32_t)rm << 16) |
                            ((uint32_t)rn << 5) | (uint32_t)rt);
}

static inline void freya_a64_str_reg(FreyaJitEmit *gen, int rt,
                                     int rn, int rm) {
    freya_a64_insn(gen, UINT32_C(0xf8206800) |
                            ((uint32_t)rm << 16) |
                            ((uint32_t)rn << 5) | (uint32_t)rt);
}

static inline void freya_a64_str_reg_lsl3(FreyaJitEmit *gen,
                                          int rt, int rn, int rm) {
    freya_a64_insn(gen, UINT32_C(0xf8207800) |
                            ((uint32_t)rm << 16) |
                            ((uint32_t)rn << 5) | (uint32_t)rt);
}

static inline void freya_a64_ldr_w_reg(FreyaJitEmit *gen, int rt,
                                       int rn, int rm) {
    freya_a64_insn(gen, UINT32_C(0xb8606800) |
                            ((uint32_t)rm << 16) |
                            ((uint32_t)rn << 5) | (uint32_t)rt);
}

static inline void freya_a64_ldrb_reg(FreyaJitEmit *gen, int rt,
                                      int rn, int rm) {
    freya_a64_insn(gen, UINT32_C(0x38606800) |
                            ((uint32_t)rm << 16) |
                            ((uint32_t)rn << 5) | (uint32_t)rt);
}

/* Branch to a bytecode target (or the epilogue for SIZE_MAX);
   patched after emission, imm26 range covers any function this
   compiler can produce. */
static inline void freya_a64_b_to(FreyaJitEmit *gen,
                                  size_t target_bc) {
    freya_jit_add_patch_b(gen, gen->code.count, target_bc);
    freya_a64_insn(gen, UINT32_C(0x14000000));
}

/* Local conditional branches (b.cond, cbz, cbnz) to a stub a few
   instructions away: emit, remember the position, patch to here. */
static inline size_t freya_a64_b_cond(FreyaJitEmit *gen, int cond) {
    size_t pos = gen->code.count;
    freya_a64_insn(gen, UINT32_C(0x54000000) | (uint32_t)cond);
    return pos;
}

static inline size_t freya_a64_cbz(FreyaJitEmit *gen, int rt) {
    size_t pos = gen->code.count;
    freya_a64_insn(gen, UINT32_C(0xb4000000) | (uint32_t)rt);
    return pos;
}

static inline size_t freya_a64_cbnz(FreyaJitEmit *gen, int rt) {
    size_t pos = gen->code.count;
    freya_a64_insn(gen, UINT32_C(0xb5000000) | (uint32_t)rt);
    return pos;
}

static inline size_t freya_a64_cbz_w(FreyaJitEmit *gen, int rt) {
    size_t pos = gen->code.count;
    freya_a64_insn(gen, UINT32_C(0x34000000) | (uint32_t)rt);
    return pos;
}

static inline size_t freya_a64_cbnz_w(FreyaJitEmit *gen, int rt) {
    size_t pos = gen->code.count;
    freya_a64_insn(gen, UINT32_C(0x35000000) | (uint32_t)rt);
    return pos;
}

static inline size_t freya_a64_b_local(FreyaJitEmit *gen) {
    size_t pos = gen->code.count;
    freya_a64_insn(gen, UINT32_C(0x14000000));
    return pos;
}

/* Patches a local imm19 branch (b.cond/cbz/cbnz) or imm26 branch
   (b) at pos to land on the next instruction emitted. */
static inline void freya_a64_patch_here(FreyaJitEmit *gen, size_t pos) {
    int64_t delta = ((int64_t)gen->code.count - (int64_t)pos) / 4;
    uint32_t word = 0;
    int byte;
    for (byte = 0; byte < 4; byte++) {
        word |= (uint32_t)gen->code.bytes[pos + (size_t)byte]
                << (byte * 8);
    }
    if ((word & UINT32_C(0x7c000000)) == UINT32_C(0x14000000)) {
        word = (word & UINT32_C(0xfc000000)) |
               ((uint32_t)delta & UINT32_C(0x03ffffff));
    } else {
        word = (word & ~UINT32_C(0x00ffffe0)) |
               (((uint32_t)delta & 0x7ffff) << 5);
    }
    for (byte = 0; byte < 4; byte++) {
        gen->code.bytes[pos + (size_t)byte] =
            (uint8_t)(word >> (byte * 8));
    }
}

static inline void freya_a64_blr(FreyaJitEmit *gen, int rn) {
    freya_a64_insn(gen, UINT32_C(0xd63f0000) | ((uint32_t)rn << 5));
}

static inline void freya_a64_ret(FreyaJitEmit *gen) {
    freya_a64_insn(gen, UINT32_C(0xd65f03c0));
}

/* Double-precision helpers; d0 and d1 are caller-saved on every
   ARM64 ABI, so no FP state needs saving. */
static inline void freya_a64_fmov_d_x(FreyaJitEmit *gen, int dd,
                                      int xn) {
    freya_a64_insn(gen, UINT32_C(0x9e670000) | ((uint32_t)xn << 5) |
                            (uint32_t)dd);
}

static inline void freya_a64_fmov_x_d(FreyaJitEmit *gen, int xd,
                                      int dn) {
    freya_a64_insn(gen, UINT32_C(0x9e660000) | ((uint32_t)dn << 5) |
                            (uint32_t)xd);
}

static inline void freya_a64_falu(FreyaJitEmit *gen, uint32_t opcode,
                                  int rd, int rn, int rm) {
    freya_a64_insn(gen, opcode | ((uint32_t)rm << 16) |
                            ((uint32_t)rn << 5) | (uint32_t)rd);
}

#define FREYA_A64_FADD 0x1e602800u
#define FREYA_A64_FSUB 0x1e603800u
#define FREYA_A64_FMUL 0x1e600800u
#define FREYA_A64_FDIV 0x1e601800u

static inline void freya_a64_fcmp(FreyaJitEmit *gen, int rn, int rm) {
    freya_a64_insn(gen, UINT32_C(0x1e602000) | ((uint32_t)rm << 16) |
                            ((uint32_t)rn << 5));
}

static inline void freya_a64_fcmp_zero(FreyaJitEmit *gen, int rn) {
    freya_a64_insn(gen, UINT32_C(0x1e602008) | ((uint32_t)rn << 5));
}

/* csel rd, rn, rm, cond: rd is rn when cond holds, else rm. */
static inline void freya_a64_csel(FreyaJitEmit *gen, int rd, int rn,
                                  int rm, int cond) {
    freya_a64_insn(gen, UINT32_C(0x9a800000) | ((uint32_t)rm << 16) |
                            ((uint32_t)cond << 12) |
                            ((uint32_t)rn << 5) | (uint32_t)rd);
}

/* fcsel rd, rn, rm, cond, the double-precision form. */
static inline void freya_a64_fcsel(FreyaJitEmit *gen, int rd, int rn,
                                   int rm, int cond) {
    freya_a64_insn(gen, UINT32_C(0x1e600c00) | ((uint32_t)rm << 16) |
                            ((uint32_t)cond << 12) |
                            ((uint32_t)rn << 5) | (uint32_t)rd);
}

static inline void freya_a64_fabs(FreyaJitEmit *gen, int rd, int rn) {
    freya_a64_insn(gen, UINT32_C(0x1e60c000) | ((uint32_t)rn << 5) |
                            (uint32_t)rd);
}

static inline void freya_a64_fsqrt(FreyaJitEmit *gen, int rd, int rn) {
    freya_a64_insn(gen, UINT32_C(0x1e61c000) | ((uint32_t)rn << 5) |
                            (uint32_t)rd);
}

/* frintm and frintp, the double-precision round toward
   negative and positive infinity forms. */
static inline void freya_a64_frintm(FreyaJitEmit *gen, int rd,
                                    int rn) {
    freya_a64_insn(gen, UINT32_C(0x1e654000) | ((uint32_t)rn << 5) |
                            (uint32_t)rd);
}

static inline void freya_a64_frintp(FreyaJitEmit *gen, int rd,
                                    int rn) {
    freya_a64_insn(gen, UINT32_C(0x1e64c000) | ((uint32_t)rn << 5) |
                            (uint32_t)rd);
}

#endif
