/* MAP_ANONYMOUS is a BSD/glibc extension: strict C11 hides it
   on older glibc headers unless a feature-test macro asks. */
#define _DEFAULT_SOURCE 1

#include "jit/internal.h"

#include <stdlib.h>
#include <string.h>

/* Executable-memory allocation for compiled code, per operating
   system. The contract on every platform: memory is writable
   while filled, executable while run, never both at once from the
   running thread's point of view (W^X), the instruction cache is
   flushed before first execution, and any failure returns NULL so
   the caller falls back to the VM instead of crashing.
 *
 * Windows: VirtualAlloc read-write, copy, VirtualProtect to
 * read-execute, FlushInstructionCache, and register unwind
 * (.pdata/.xdata) information for the generated frame with
 * RtlAddFunctionTable, deregistered before the mapping is
 * released. The table and its .xdata live inside the code
 * mapping after the code bytes, because RUNTIME_FUNCTION fields
 * are RVAs relative to the registered base address. See
 * docs/advanced/jit.md for what this does and does not cover.
 *
 * Linux and macOS x86-64: mmap read-write, copy, mprotect to
 * read-execute.
 *
 * macOS ARM64: MAP_JIT mapping with the per-thread write-protect
 * toggle (pthread_jit_write_protect_np) around the copy, then
 * sys_icache_invalidate. This is the mechanism Apple requires on
 * Apple Silicon; under the hardened runtime it additionally needs
 * the com.apple.security.cs.allow-jit entitlement, without which
 * the mmap fails and compilation falls back to the VM. If MAP_JIT
 * is unavailable, a plain mmap/mprotect mapping is tried before
 * giving up. */

#if FREYA_JIT_SUPPORTED && defined(_WIN32)

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

/* Windows unwind information for generated code.
 *
 * x86-64 prologues actually emitted (general.c, jit.c):
 *   general: push rbp; mov rbp,rsp; push rbx; push r12;
 *     push r13; push r14; push rsi; sub rsp,56   (16 bytes)
 *   scalar:  push rbp; mov rbp,rsp; push rbx; push r12;
 *     push r13; push r14; push r15; sub rsp,frame (20 bytes)
 * No frame register is declared: the UWOP_PUSH_NONVOL codes
 * restore rbp along with the other saved registers, and the
 * epilogues (lea rsp,[rbp-40]; pops in reverse push order;
 * pop rbp; ret) are the canonical form the unwinder recognizes.
 * Unwind codes are in descending prologue-offset order, each
 * offset naming the byte just after the instruction it undoes.
 *
 * ARM64 prologues actually emitted (general_arm64.c,
 * scalar_arm64.c), saves in reverse epilogue order:
 *   general: sub sp,sp,48; stp x21,x22,[sp,32];
 *     stp x19,x20,[sp,16]; stp x29,x30,[sp,0]
 *   scalar:  sub sp,sp,frame; stp x23,x24,[sp,48];
 *     stp x21,x22,[sp,32]; stp x19,x20,[sp,16];
 *     stp x29,x30,[sp,0]
 * with epilogues loading the pairs in the opposite order, then
 * add sp,sp,frame; ret. The unwind code sequence is the
 * epilogue order (save_fplr, save_regp..., alloc, end), which
 * maps 1:1 onto both prologue and epilogue instructions, so a
 * partially executed prologue or epilogue also unwinds exactly.
 * A scalar frame over 4095 bytes materializes the size in x9
 * first (movz/movk, then sub/add sp,sp,x9); those extra
 * instructions map to nop codes before the alloc code. x29 is
 * saved and restored but never set to sp, so no set_fp code is
 * emitted; the return address is restored from the stack. */

#if FREYA_JIT_ARCH_X86_64
static void put_u16(uint8_t *out, size_t *pos, uint16_t value) {
    out[(*pos)++] = (uint8_t)value;
    out[(*pos)++] = (uint8_t)(value >> 8);
}
#endif

static void put_u32(uint8_t *out, size_t *pos, uint32_t value) {
    out[(*pos)++] = (uint8_t)value;
    out[(*pos)++] = (uint8_t)(value >> 8);
    out[(*pos)++] = (uint8_t)(value >> 16);
    out[(*pos)++] = (uint8_t)(value >> 24);
}

#if FREYA_JIT_ARCH_X86_64

/* Builds the x64 UNWIND_INFO into out (at most 24 bytes) and
   returns its length. Register numbers: rbx 3, rbp 5, rsi 6,
   r12-r15 12-15. */
static size_t build_x64_xdata(FreyaJitUnwind unwind, uint8_t *out) {
    /* (code offset, op, op info) slots in unwind order. */
    static const uint8_t general_codes[][3] = {
        {16, 2, 6},  /* UWOP_ALLOC_SMALL 56 */
        {12, 0, 6},  /* push rsi */
        {11, 0, 14}, /* push r14 */
        {9, 0, 13},  /* push r13 */
        {7, 0, 12},  /* push r12 */
        {5, 0, 3},   /* push rbx */
        {1, 0, 5},   /* push rbp */
    };
    static const uint8_t scalar_pushes[][3] = {
        {13, 0, 15}, {11, 0, 14}, {9, 0, 13},
        {7, 0, 12},  {5, 0, 3},   {1, 0, 5},
    };
    size_t pos = 0;
    size_t i;
    size_t count;
    int scalar = unwind.kind == FREYA_JIT_UNWIND_X64_SCALAR;
    out[pos++] = 1; /* version 1, no handler flags */
    out[pos++] = (uint8_t)(scalar ? 20 : 16); /* size of prolog */
    count = scalar ? 9 : 7; /* slots, padding slot excluded */
    out[pos++] = (uint8_t)count;
    out[pos++] = 0; /* no frame register */
    if (scalar) {
        /* UWOP_ALLOC_LARGE, op info 1: size in the next two
           slots as a 32-bit value. */
        put_u16(out, &pos, (uint16_t)(20 | ((1 | (1 << 4)) << 8)));
        put_u16(out, &pos, (uint16_t)unwind.frame_bytes);
        put_u16(out, &pos, (uint16_t)(unwind.frame_bytes >> 16));
        for (i = 0; i < 6; i++) {
            put_u16(out, &pos,
                    (uint16_t)(scalar_pushes[i][0] |
                               ((scalar_pushes[i][1] |
                                 (scalar_pushes[i][2] << 4))
                                << 8)));
        }
    } else {
        for (i = 0; i < 7; i++) {
            put_u16(out, &pos,
                    (uint16_t)(general_codes[i][0] |
                               ((general_codes[i][1] |
                                 (general_codes[i][2] << 4))
                                << 8)));
        }
    }
    if (count % 2 != 0) {
        put_u16(out, &pos, 0); /* padding slot */
    }
    return pos;
}

#else /* ARM64 */

/* Number of movz/movk instructions freya_a64_mov_imm64 emits
   for value, mirroring arm64.h. */
static size_t arm64_mov_count(size_t value) {
    size_t count = 1;
    int shift;
    for (shift = 16; shift < 64; shift += 16) {
        if (((value >> shift) & 0xffff) != 0) {
            count++;
        }
    }
    return count;
}

/* Builds the ARM64 .xdata record (header, one epilogue scope,
   unwind codes) into out (at most 32 bytes) and returns its
   length, or 0 when the function is too large to describe
   (over the 18-bit instruction-count field). */
static size_t build_arm64_xdata(FreyaJitUnwind unwind,
                                size_t code_len, uint8_t *out) {
    uint8_t codes[16];
    size_t code_count = 0;
    size_t pos = 0;
    size_t i;
    int scalar = unwind.kind == FREYA_JIT_UNWIND_ARM64_SCALAR;
    size_t frame = unwind.frame_bytes;
    if (code_len / 4 > 0x3ffff || unwind.epilog_offset / 4 > 0x3ffff) {
        return 0;
    }
    /* save_fplr at [sp,0] */
    codes[code_count++] = 0x40;
    /* save_regp x19,x20 at [sp,16]; x21,x22 at [sp,32];
       scalar also x23,x24 at [sp,48]. Encoding
       110010xx'xxzzzzzz with X = first reg - 19, Z = offset/8,
       stored big-endian. */
    codes[code_count++] = 0xc8;
    codes[code_count++] = 0x02;
    codes[code_count++] = 0xc8;
    codes[code_count++] = (uint8_t)((2 << 6) | 4);
    if (scalar) {
        /* X = 4 splits across the byte boundary: 11001001
           00000110. */
        codes[code_count++] = 0xc9;
        codes[code_count++] = 0x06;
    }
    if (frame > 4095) {
        /* The size materialization before sub/add sp,sp,x9. */
        size_t nops = arm64_mov_count(frame);
        for (i = 0; i < nops; i++) {
            codes[code_count++] = 0xe3; /* nop */
        }
    }
    if (frame < 512) {
        codes[code_count++] = (uint8_t)(frame / 16); /* alloc_s */
    } else if (frame < 32768) {
        uint16_t value = (uint16_t)(0xc000 | (frame / 16));
        codes[code_count++] = (uint8_t)(value >> 8); /* alloc_m */
        codes[code_count++] = (uint8_t)value;
    } else {
        size_t units = frame / 16; /* alloc_l */
        codes[code_count++] = 0xe0;
        codes[code_count++] = (uint8_t)(units >> 16);
        codes[code_count++] = (uint8_t)(units >> 8);
        codes[code_count++] = (uint8_t)units;
    }
    codes[code_count++] = 0xe4; /* end */
    while (code_count % 4 != 0) {
        codes[code_count++] = 0xe3; /* pad to a full word */
    }
    /* Header: function length in instructions, version 0, no
       exception data, epilogue scopes follow (E=0), one scope,
       code words. */
    put_u32(out, &pos,
            (uint32_t)(code_len / 4) | (1u << 22) |
                ((uint32_t)(code_count / 4) << 27));
    /* Epilogue scope: start offset in instructions, start
       index 0 (the epilogue shares the prologue sequence). */
    put_u32(out, &pos, (uint32_t)(unwind.epilog_offset / 4));
    memcpy(out + pos, codes, code_count);
    return pos + code_count;
}

#endif

FreyaJitCode *freya_jit_code_from_buffer(FreyaEmitBuffer *buffer,
                                         FreyaJitKind kind,
                                         size_t max_stack,
                                         FreyaJitUnwind unwind) {
    FreyaJitCode *code = (FreyaJitCode *)calloc(1, sizeof *code);
    uint8_t xdata[32];
    size_t xdata_len;
    size_t table_offset;
    size_t total;
    uint8_t *base;
    DWORD previous = 0;
    if (code == NULL) {
        return NULL;
    }
#if FREYA_JIT_ARCH_X86_64
    xdata_len = build_x64_xdata(unwind, xdata);
#else
    xdata_len = build_arm64_xdata(unwind, buffer->count, xdata);
    if (xdata_len == 0) {
        /* Too large to describe: stay on the VM rather than run
           native code the OS cannot unwind. */
        free(code);
        return NULL;
    }
#endif
    /* Layout: code, padding to 8, RUNTIME_FUNCTION, .xdata.
       The table fields are RVAs from the mapping base. */
    table_offset = (buffer->count + 7) & ~(size_t)7;
#if FREYA_JIT_ARCH_X86_64
    total = table_offset + 12 + xdata_len;
#else
    total = table_offset + 8 + xdata_len;
#endif
    base = (uint8_t *)VirtualAlloc(NULL, total,
                                   MEM_RESERVE | MEM_COMMIT,
                                   PAGE_READWRITE);
    if (base == NULL) {
        free(code);
        return NULL;
    }
    memcpy(base, buffer->bytes, buffer->count);
    {
        size_t pos = table_offset;
        put_u32(base, &pos, 0); /* BeginAddress */
#if FREYA_JIT_ARCH_X86_64
        put_u32(base, &pos, (uint32_t)buffer->count); /* EndAddress */
        put_u32(base, &pos, (uint32_t)(table_offset + 12));
#else
        put_u32(base, &pos, (uint32_t)(table_offset + 8));
#endif
        memcpy(base + pos, xdata, xdata_len);
    }
    if (!VirtualProtect(base, total, PAGE_EXECUTE_READ, &previous)) {
        VirtualFree(base, 0, MEM_RELEASE);
        free(code);
        return NULL;
    }
    FlushInstructionCache(GetCurrentProcess(), base, buffer->count);
    if (!RtlAddFunctionTable(
            (PRUNTIME_FUNCTION)(base + table_offset), 1,
            (DWORD64)(uintptr_t)base)) {
        VirtualFree(base, 0, MEM_RELEASE);
        free(code);
        return NULL;
    }
    code->base = base;
    code->size = total;
    code->kind = kind;
    code->max_stack = max_stack;
    code->unwind_table = base + table_offset;
    memcpy(&code->entry, &base, sizeof code->entry);
    memcpy(&code->general_entry, &base, sizeof code->general_entry);
    return code;
}

void freya_jit_code_release_mapping(FreyaJitCode *code) {
    if (code->unwind_table != NULL) {
        RtlDeleteFunctionTable(
            (PRUNTIME_FUNCTION)code->unwind_table);
        code->unwind_table = NULL;
    }
    if (code->base != NULL) {
        VirtualFree(code->base, 0, MEM_RELEASE);
        code->base = NULL;
    }
}

#elif FREYA_JIT_SUPPORTED

#include <sys/mman.h>
#include <unistd.h>

#if defined(__APPLE__) && FREYA_JIT_ARCH_ARM64
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#ifndef MAP_JIT
#define MAP_JIT 0x0800
#endif
#endif

FreyaJitCode *freya_jit_code_from_buffer(FreyaEmitBuffer *buffer,
                                         FreyaJitKind kind,
                                         size_t max_stack,
                                         FreyaJitUnwind unwind) {
    FreyaJitCode *code = (FreyaJitCode *)calloc(1, sizeof *code);
    long page_size;
    (void)unwind; /* unwind registration is Windows-only */
    size_t map_size;
    void *base = MAP_FAILED;
    if (code == NULL) {
        return NULL;
    }
    page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0) {
        page_size = 4096;
    }
    map_size = (buffer->count + (size_t)page_size - 1) &
               ~((size_t)page_size - 1);
#if defined(__APPLE__) && FREYA_JIT_ARCH_ARM64
    /* Apple Silicon W^X: MAP_JIT pages flip between writable and
       executable per thread. The mapping is requested read-write-
       execute, but the hardware write-protect toggle means this
       thread can write only while write protection is off, and
       can execute only while it is on. */
    base = mmap(NULL, map_size, PROT_READ | PROT_WRITE | PROT_EXEC,
                MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT, -1, 0);
    if (base != MAP_FAILED) {
        pthread_jit_write_protect_np(0);
        memcpy(base, buffer->bytes, buffer->count);
        pthread_jit_write_protect_np(1);
        sys_icache_invalidate(base, buffer->count);
    }
#endif
    if (base == MAP_FAILED) {
        /* Explicit fallback, still W^X: MAP_JIT was unavailable
           or refused (for example a hardened-runtime process
           without the allow-jit entitlement), so try a plain
           mapping: writable, copy, then flip to read-execute.
           The pages are never writable and executable at the
           same time. Under the hardened runtime this path needs
           the allow-unsigned-executable-memory entitlement; if
           it also fails, compilation falls back to the VM. See
           packaging/macos/freya.entitlements. */
        base = mmap(NULL, map_size, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (base == MAP_FAILED) {
            free(code);
            return NULL;
        }
        memcpy(base, buffer->bytes, buffer->count);
        if (mprotect(base, map_size, PROT_READ | PROT_EXEC) != 0) {
            munmap(base, map_size);
            free(code);
            return NULL;
        }
#if defined(__APPLE__) && FREYA_JIT_ARCH_ARM64
        sys_icache_invalidate(base, buffer->count);
#else
        __builtin___clear_cache((char *)base,
                                (char *)base + buffer->count);
#endif
    }
    code->base = base;
    code->size = map_size;
    code->kind = kind;
    code->max_stack = max_stack;
    memcpy(&code->entry, &base, sizeof code->entry);
    memcpy(&code->general_entry, &base, sizeof code->general_entry);
    return code;
}

void freya_jit_code_release_mapping(FreyaJitCode *code) {
    if (code->base != NULL) {
        munmap(code->base, code->size);
        code->base = NULL;
    }
}

#else

FreyaJitCode *freya_jit_code_from_buffer(FreyaEmitBuffer *buffer,
                                         FreyaJitKind kind,
                                         size_t max_stack,
                                         FreyaJitUnwind unwind) {
    (void)buffer;
    (void)kind;
    (void)max_stack;
    (void)unwind;
    return NULL;
}

void freya_jit_code_release_mapping(FreyaJitCode *code) {
    (void)code;
}

#endif
