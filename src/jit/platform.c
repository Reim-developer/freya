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
 * read-execute, FlushInstructionCache. No unwind (.pdata) info is
 * registered for generated code; see docs/advanced/jit.md for exactly what
 * that means for SEH.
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

FreyaJitCode *freya_jit_code_from_buffer(FreyaEmitBuffer *buffer,
                                         FreyaJitKind kind,
                                         size_t max_stack) {
    FreyaJitCode *code = (FreyaJitCode *)calloc(1, sizeof *code);
    void *base;
    DWORD previous = 0;
    if (code == NULL) {
        return NULL;
    }
    base = VirtualAlloc(NULL, buffer->count, MEM_RESERVE | MEM_COMMIT,
                        PAGE_READWRITE);
    if (base == NULL) {
        free(code);
        return NULL;
    }
    memcpy(base, buffer->bytes, buffer->count);
    if (!VirtualProtect(base, buffer->count, PAGE_EXECUTE_READ,
                        &previous)) {
        VirtualFree(base, 0, MEM_RELEASE);
        free(code);
        return NULL;
    }
    FlushInstructionCache(GetCurrentProcess(), base, buffer->count);
    code->base = base;
    code->size = buffer->count;
    code->kind = kind;
    code->max_stack = max_stack;
    memcpy(&code->entry, &base, sizeof code->entry);
    memcpy(&code->general_entry, &base, sizeof code->general_entry);
    return code;
}

void freya_jit_code_release_mapping(FreyaJitCode *code) {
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
                                         size_t max_stack) {
    FreyaJitCode *code = (FreyaJitCode *)calloc(1, sizeof *code);
    long page_size;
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
        /* W^X: map writable, copy, then flip to read-execute. The
           pages are never writable and executable at the same
           time. */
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
                                         size_t max_stack) {
    (void)buffer;
    (void)kind;
    (void)max_stack;
    return NULL;
}

void freya_jit_code_release_mapping(FreyaJitCode *code) {
    (void)code;
}

#endif
