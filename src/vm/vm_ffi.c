#include "vm/platform.h"
#include "vm/internal.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/alloc.h"
#include "freya/c_layout.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#ifndef RTLD_DEFAULT
/* glibc hides it without _GNU_SOURCE; the value is NULL. */
#define RTLD_DEFAULT ((void *)0)
#endif
#endif

/* The FFI boundary.
 *
 * An extern declaration is a typed claim about a C symbol: the
 * checker validates that every parameter and the result has a
 * C ABI mapping, call sites sit inside an unsafe expression,
 * and the runtime converts values with no implicit conversions
 * beyond the declared widths. The signature itself is trusted,
 * never verified against the library; a wrong declaration is
 * undefined behavior at the unsafe boundary, exactly as in C.
 *
 * Ownership: string arguments are borrowed NUL-terminated
 * buffers valid for the call; string results are copied and
 * the C side keeps ownership (Freya never frees them). ptr is
 * an opaque void*: allocating, freeing, and dereferencing
 * through ffi.* is the program's responsibility inside
 * unsafe. Callbacks are valid only for the duration of the
 * extern call that receives them; storing one for later (for
 * example with atexit) is undefined behavior.
 *
 * Dispatch covers up to 12 parameters with at most 8
 * integer-class and 8 float-class parameters, plus variadic
 * extern declarations, through generated cases (see
 * tools/gen_ffi_dispatch.py). Variadic arguments follow C
 * default promotions: f32 promotes to double, narrower
 * integers travel in a 64-bit slot.
 */

#include "vm/vm_ffi_dispatch.inc"


/* The static C library registry.
 *
 * LIBRARY "c" promises the process C library, but a static
 * binary (musl or glibc tier 2) has no dynamic symbol table
 * for dlsym to search: dlopen(NULL) fails or resolves
 * nothing the linker did not export. The registry is the
 * finite, documented set of C library symbols that resolve
 * in every build, static or dynamic: each entry is an
 * explicit reference, so the linker retains the symbol in a
 * static binary instead of garbage-collecting it. Lookup
 * consults the registry before the platform loader for
 * LIBRARY "c" and LIBRARY "m"; any other symbol still
 * resolves through the loader where one exists, and in a
 * static build fails with a plain error naming this limit.
 * The documented list lives in docs/guide/ffi-and-embedding.md
 * and must match this table. */
typedef struct {
    const char *name;
    void *address;
} FfiRegistryEntry;

#define FREYA_FFI_REGISTRY_ENTRY(symbol) \
    {#symbol, (void *)(uintptr_t) & (symbol)}

#if defined(_MSC_VER)
/* The CRT functions are dllimport on Windows; taking their
   address in a static initializer is the registry's whole
   point, and identity of the pointer is never compared. */
#pragma warning(push)
#pragma warning(disable : 4232)
#endif
static const FfiRegistryEntry ffi_c_registry[] = {
    FREYA_FFI_REGISTRY_ENTRY(abs),
    FREYA_FFI_REGISTRY_ENTRY(labs),
    FREYA_FFI_REGISTRY_ENTRY(llabs),
    FREYA_FFI_REGISTRY_ENTRY(div),
    FREYA_FFI_REGISTRY_ENTRY(ldiv),
    FREYA_FFI_REGISTRY_ENTRY(atoi),
    FREYA_FFI_REGISTRY_ENTRY(atof),
    FREYA_FFI_REGISTRY_ENTRY(strtol),
    FREYA_FFI_REGISTRY_ENTRY(strtoll),
    FREYA_FFI_REGISTRY_ENTRY(strtod),
    FREYA_FFI_REGISTRY_ENTRY(malloc),
    FREYA_FFI_REGISTRY_ENTRY(calloc),
    FREYA_FFI_REGISTRY_ENTRY(realloc),
    FREYA_FFI_REGISTRY_ENTRY(free),
    FREYA_FFI_REGISTRY_ENTRY(qsort),
    FREYA_FFI_REGISTRY_ENTRY(bsearch),
    FREYA_FFI_REGISTRY_ENTRY(rand),
    FREYA_FFI_REGISTRY_ENTRY(srand),
    FREYA_FFI_REGISTRY_ENTRY(getenv),
    FREYA_FFI_REGISTRY_ENTRY(strlen),
    FREYA_FFI_REGISTRY_ENTRY(strcmp),
    FREYA_FFI_REGISTRY_ENTRY(strncmp),
    FREYA_FFI_REGISTRY_ENTRY(strcpy),
    FREYA_FFI_REGISTRY_ENTRY(strncpy),
    FREYA_FFI_REGISTRY_ENTRY(strcat),
    FREYA_FFI_REGISTRY_ENTRY(strchr),
    FREYA_FFI_REGISTRY_ENTRY(strrchr),
    FREYA_FFI_REGISTRY_ENTRY(strstr),
    FREYA_FFI_REGISTRY_ENTRY(memcpy),
    FREYA_FFI_REGISTRY_ENTRY(memmove),
    FREYA_FFI_REGISTRY_ENTRY(memset),
    FREYA_FFI_REGISTRY_ENTRY(memcmp),
    FREYA_FFI_REGISTRY_ENTRY(memchr),
    FREYA_FFI_REGISTRY_ENTRY(sqrt),
    FREYA_FFI_REGISTRY_ENTRY(fabs),
    FREYA_FFI_REGISTRY_ENTRY(floor),
    FREYA_FFI_REGISTRY_ENTRY(ceil),
    FREYA_FFI_REGISTRY_ENTRY(round),
    FREYA_FFI_REGISTRY_ENTRY(trunc),
    FREYA_FFI_REGISTRY_ENTRY(exp),
    FREYA_FFI_REGISTRY_ENTRY(log),
    FREYA_FFI_REGISTRY_ENTRY(log10),
    FREYA_FFI_REGISTRY_ENTRY(pow),
    FREYA_FFI_REGISTRY_ENTRY(sin),
    FREYA_FFI_REGISTRY_ENTRY(cos),
    FREYA_FFI_REGISTRY_ENTRY(tan),
    FREYA_FFI_REGISTRY_ENTRY(asin),
    FREYA_FFI_REGISTRY_ENTRY(acos),
    FREYA_FFI_REGISTRY_ENTRY(atan),
    FREYA_FFI_REGISTRY_ENTRY(atan2),
    FREYA_FFI_REGISTRY_ENTRY(sinh),
    FREYA_FFI_REGISTRY_ENTRY(cosh),
    FREYA_FFI_REGISTRY_ENTRY(tanh),
    FREYA_FFI_REGISTRY_ENTRY(fmod),
    FREYA_FFI_REGISTRY_ENTRY(hypot),
#if !defined(_WIN32)
    /* The MSVC runtime inlines the stdio entry points over
       __stdio_common_* and exports no linkable sprintf-class
       symbol; on Windows they resolve through the CRT DLL
       search in ffi_lookup instead. */
    FREYA_FFI_REGISTRY_ENTRY(sprintf),
    FREYA_FFI_REGISTRY_ENTRY(snprintf),
    FREYA_FFI_REGISTRY_ENTRY(printf),
    FREYA_FFI_REGISTRY_ENTRY(fprintf),
    FREYA_FFI_REGISTRY_ENTRY(puts),
    FREYA_FFI_REGISTRY_ENTRY(putchar),
#endif
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

static void *ffi_registry_lookup(const char *library,
                                 const char *symbol) {
    size_t i;
    if (strcmp(library, "c") != 0 && strcmp(library, "m") != 0) {
        return NULL;
    }
    for (i = 0;
         i < sizeof ffi_c_registry / sizeof ffi_c_registry[0];
         i++) {
        if (strcmp(ffi_c_registry[i].name, symbol) == 0) {
            return ffi_c_registry[i].address;
        }
    }
    return NULL;
}

static void *ffi_open_library(FreyaVm *vm, const char *name,
                              FreyaSpan span) {
    size_t i;
    void *handle = NULL;
    for (i = 0; i < vm->ffi_count; i++) {
        if (strcmp(vm->ffi_names[i], name) == 0) {
            return vm->ffi_handles[i];
        }
    }
#if defined(_WIN32)
    if (strcmp(name, "c") == 0 || strcmp(name, "m") == 0) {
        handle = (void *)GetModuleHandleA("ucrtbase.dll");
        if (handle == NULL) {
            handle = (void *)GetModuleHandleA("msvcrt.dll");
        }
        if (handle == NULL) {
            handle = (void *)LoadLibraryA("ucrtbase.dll");
        }
    } else {
        handle = (void *)LoadLibraryA(name);
    }
#else
    if (strcmp(name, "c") == 0 || strcmp(name, "m") == 0) {
        /* Both names mean the process image: the math
           library is linked into it where it is separate. */
        handle = dlopen(NULL, RTLD_NOW | RTLD_LOCAL);
        if (handle == NULL) {
            /* Static binaries (musl) cannot dlopen the main
               program; the static registry still
               resolves its documented symbols, and
               RTLD_DEFAULT lookup resolves process symbols
               where the platform supports it. The sentinel
               distinguishes this from failure and is never
               dlclosed. */
            handle = (void *)(uintptr_t)1;
        }
    } else {
        handle = dlopen(name, RTLD_NOW | RTLD_LOCAL);
    }
#endif
    if (handle == NULL) {
        char message[256];
        snprintf(message, sizeof message,
                 "FFI: cannot load library '%s'", name);
        freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_NATIVE, message);
        return NULL;
    }
    if (vm->ffi_count == vm->ffi_capacity) {
        vm->ffi_capacity =
            vm->ffi_capacity == 0 ? 4 : vm->ffi_capacity * 2;
        vm->ffi_handles = (void **)freya_vm_xrealloc(
            vm->ffi_handles, vm->ffi_capacity * sizeof *vm->ffi_handles);
        vm->ffi_names = (char **)freya_vm_xrealloc(
            vm->ffi_names, vm->ffi_capacity * sizeof *vm->ffi_names);
    }
    {
        size_t length = strlen(name) + 1;
        char *copy = (char *)freya_vm_xrealloc(NULL, length);
        memcpy(copy, name, length);
        vm->ffi_names[vm->ffi_count] = copy;
    }
    vm->ffi_handles[vm->ffi_count] = handle;
    vm->ffi_count++;
    return handle;
}

void freya_vm_invalidate_callbacks(FreyaVm *vm);

void freya_vm_ffi_finish(FreyaVm *vm) {
    freya_vm_invalidate_callbacks(vm);
    size_t i;
    for (i = 0; i < vm->ffi_count; i++) {
#if defined(_WIN32)
        FreeLibrary((HMODULE)vm->ffi_handles[i]);
#else
        if (vm->ffi_handles[i] != (void *)(uintptr_t)1) {
            dlclose(vm->ffi_handles[i]);
        }
#endif
        free(vm->ffi_names[i]);
    }
    free(vm->ffi_handles);
    free(vm->ffi_names);
    vm->ffi_handles = NULL;
    vm->ffi_names = NULL;
    vm->ffi_count = 0;
    vm->ffi_capacity = 0;
}

static void *ffi_lookup(FreyaVm *vm, void *handle, const char *library,
                        const char *symbol, FreyaSpan span) {
    void *address = ffi_registry_lookup(library, symbol);
    if (address != NULL) {
        return address;
    }
#if defined(_WIN32)
    address = (void *)GetProcAddress((HMODULE)handle, symbol);
    if (address == NULL && strcmp(library, "c") == 0) {
        /* Some C library symbols (sprintf and the other stdio
           entry points MSVC inlines over __stdio_common_*)
           are not exported by ucrtbase.dll; the legacy system
           CRT still exports them. Search the process, the
           universal CRT, then msvcrt, in that order. */
        static const char *const modules[] = {
            NULL, "ucrtbase.dll", "msvcrt.dll"
        };
        size_t i;
        for (i = 0; i < sizeof modules / sizeof modules[0] && address == NULL; i++) {
            HMODULE module = modules[i] == NULL
                                 ? GetModuleHandleA(NULL)
                                 : GetModuleHandleA(modules[i]);
            if (module == NULL && modules[i] != NULL) {
                module = LoadLibraryA(modules[i]);
            }
            if (module != NULL) {
                address = (void *)GetProcAddress(module, symbol);
            }
        }
    }
#else
    address = dlsym(handle == (void *)(uintptr_t)1
                        ? RTLD_DEFAULT
                        : handle,
                    symbol);
#endif
    if (address == NULL) {
        char message[512];
        if (strcmp(library, "c") == 0 ||
            strcmp(library, "m") == 0) {
            snprintf(message, sizeof message,
                     "FFI: library '%s' has no symbol '%s'; in a "
                     "static build only the documented C library "
                     "registry resolves for LIBRARY \"c\" and "
                     "\"m\"",
                     library, symbol);
        } else {
            snprintf(message, sizeof message,
                     "FFI: library '%s' has no symbol '%s'",
                     library, symbol);
        }
        freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_NATIVE, message);
    }
    return address;
}

/* Callback trampolines. C receives a plain function pointer;
   the slot index is baked into which trampoline is handed out,
   so no closure pointer travels through C. Slots are global:
   a persistent Callback handle outlives the extern call that
   first receives it, until release() or VM teardown. A
   call-scoped closure takes a slot for one extern call.
   Invocation on a thread other than the owning VM thread, or
   after release, returns zero and records the error in the
   slot; it never touches a foreign heap. */
#define FREYA_FFI_CALLBACK_SLOTS 32

typedef struct {
    FreyaVm *vm;
    FreyaValue closure;
    FreyaTypeKind param_kinds[6];
    size_t param_count;
    FreyaTypeKind return_kind;
    FreyaSpan span;
    int in_use;
    int persistent;
    int has_error;
    char error[512];
    char *string_result;
#if defined(_WIN32)
    DWORD owner_thread;
#else
    pthread_t owner_thread;
#endif
} CallbackSlot;

static CallbackSlot callback_slots[FREYA_FFI_CALLBACK_SLOTS];
#if defined(_WIN32)
static SRWLOCK callback_lock = SRWLOCK_INIT;
#define CALLBACK_LOCK() AcquireSRWLockExclusive(&callback_lock)
#define CALLBACK_UNLOCK() ReleaseSRWLockExclusive(&callback_lock)
#else
static pthread_mutex_t callback_lock = PTHREAD_MUTEX_INITIALIZER;
#define CALLBACK_LOCK() pthread_mutex_lock(&callback_lock)
#define CALLBACK_UNLOCK() pthread_mutex_unlock(&callback_lock)
#endif

static int callback_on_owner_thread(const CallbackSlot *slot) {
#if defined(_WIN32)
    return slot->owner_thread == GetCurrentThreadId();
#else
    return pthread_equal(slot->owner_thread, pthread_self());
#endif
}

static FreyaFfiSlot callback_invoke(size_t slot_index,
                                    const int64_t *integer_raw,
                                    const double *float_raw) {
    CallbackSlot *slot = &callback_slots[slot_index];
    FreyaFfiSlot out;
    FreyaValue args[6];
    size_t i;
#if !defined(_WIN32)
    size_t integer_index = 0;
    size_t float_index = 0;
#endif
    FreyaDiagMark diags_before;
    FreyaValue result;
    memset(&out, 0, sizeof out);
    if (!slot->in_use || slot->vm == NULL) {
        return out;
    }
    if (!callback_on_owner_thread(slot)) {
        if (!slot->has_error) {
            slot->has_error = 1;
            snprintf(slot->error, sizeof slot->error,
                     "FFI callback invoked on a thread other "
                     "than its owning VM thread");
        }
        return out;
    }
    for (i = 0; i < slot->param_count; i++) {
        FreyaTypeKind param_kind = slot->param_kinds[i];
        int64_t raw;
        double raw_float;
#if defined(_WIN32)
        /* Win64 first four positions are positional; stack
           slots carry float bits in the integer slot. */
        if (i < 4) {
            raw = integer_raw[i];
            raw_float = float_raw[i];
        } else {
            raw = integer_raw[i];
            memcpy(&raw_float, &raw, sizeof raw_float);
        }
#else
        /* SysV and AAPCS64 assign integer and float registers
           from separate banks. */
        raw = integer_raw[integer_index];
        raw_float = float_raw[float_index];
        if (param_kind == FREYA_TYPE_FLOAT ||
            param_kind == FREYA_TYPE_F32) {
            float_index++;
        } else {
            integer_index++;
        }
#endif
        switch (param_kind) {
        case FREYA_TYPE_FLOAT:
            args[i] = freya_value_float(raw_float);
            break;
        case FREYA_TYPE_F32: {
            float value;
            memcpy(&value, &raw_float, sizeof value);
            args[i] = freya_value_f32(value);
            break;
        }
        case FREYA_TYPE_I32:
            args[i] = freya_value_sized_integer(FREYA_TYPE_I32,
                                            (int32_t)raw);
            break;
        case FREYA_TYPE_U32:
            args[i] = freya_value_sized_integer(
                FREYA_TYPE_U32, (int64_t)(uint32_t)raw);
            break;
        case FREYA_TYPE_U64:
            args[i] = freya_value_u64((uint64_t)raw);
            break;
        case FREYA_TYPE_BOOLEAN:
            args[i] = freya_value_boolean(raw != 0);
            break;
        case FREYA_TYPE_CHARACTER:
            args[i] = freya_value_character((uint32_t)raw);
            break;
        case FREYA_TYPE_STRING: {
            const char *text = (const char *)(uintptr_t)raw;
            if (text == NULL) {
                size_t j;
                for (j = 0; j < i; j++) {
                    freya_value_release(args[j]);
                }
                if (!slot->has_error) {
                    slot->has_error = 1;
                    snprintf(slot->error, sizeof slot->error,
                             "FFI callback received a null string");
                }
                return out;
            }
            args[i] = freya_value_string(text, strlen(text));
            break;
        }
        case FREYA_TYPE_PTR:
            args[i] = freya_value_ptr((void *)(uintptr_t)raw);
            break;
        default:
            args[i] = freya_value_integer(raw);
            break;
        }
    }
    diags_before = freya_diag_mark(slot->vm->diags);
    result = freya_vm_call_closure_sync(
        slot->vm, slot->closure, args, slot->param_count,
        slot->span);
    for (i = 0; i < slot->param_count; i++) {
        freya_value_release(args[i]);
    }
    if (slot->vm->failed || slot->vm->exited) {
        if (!slot->has_error) {
            slot->has_error = 1;
            snprintf(slot->error, sizeof slot->error,
                     "FFI callback failed");
            if (slot->vm->diags->items.count >
                diags_before.items_count) {
                FreyaDiag *diag = (FreyaDiag *)freya_vec_get(
                    &slot->vm->diags->items,
                    slot->vm->diags->items.count - 1);
                snprintf(slot->error, sizeof slot->error, "%s",
                         diag->message);
            }
        }
        /* Every invocation's diagnostics are captured into the
           slot, not only the first: C may call the callback
           again after an error, and the extern call reports
           the first failure once at its own span. Exit inside
           a callback likewise becomes that extern-call error,
           never a process exit from inside C. */
        freya_diag_rollback(slot->vm->arena,
                            slot->vm->diags, diags_before);
        slot->vm->failed = 0;
        slot->vm->exited = 0;
        slot->vm->exit_code = 0;
        freya_value_release(result);
        return out;
    }
    switch (slot->return_kind) {
    case FREYA_TYPE_VOID:
        freya_value_release(result);
        return out;
    case FREYA_TYPE_FLOAT:
        out.d = result.float_value;
        freya_value_release(result);
        return out;
    case FREYA_TYPE_F32: {
        float value = (float)result.float_value;
        memcpy(&out.f, &value, sizeof value);
        freya_value_release(result);
        return out;
    }
    case FREYA_TYPE_I32:
        out.i = (int32_t)result.integer_value;
        freya_value_release(result);
        return out;
    case FREYA_TYPE_U32:
        out.i = (int64_t)(uint32_t)result.integer_value;
        freya_value_release(result);
        return out;
    case FREYA_TYPE_U64:
        out.i = (int64_t)result.uint_value;
        freya_value_release(result);
        return out;
    case FREYA_TYPE_BOOLEAN:
        out.i = result.boolean_value ? 1 : 0;
        freya_value_release(result);
        return out;
    case FREYA_TYPE_CHARACTER:
        out.i = (int64_t)(uint32_t)result.integer_value;
        freya_value_release(result);
        return out;
    case FREYA_TYPE_STRING:
        /* The buffer lives in the slot until release or the
           callback returns another string. */
        free(slot->string_result);
        slot->string_result =
            (char *)freya_xrealloc(NULL, result.string->length + 1);
        memcpy(slot->string_result, result.string->data,
               result.string->length);
        slot->string_result[result.string->length] = '\0';
        freya_value_release(result);
        out.i = (int64_t)(uintptr_t)slot->string_result;
        return out;
    case FREYA_TYPE_PTR:
        out.i = (int64_t)(uintptr_t)freya_value_as_ptr(result);
        freya_value_release(result);
        return out;
    default:
        out.i = result.integer_value;
        freya_value_release(result);
        return out;
    }
}

#if defined(_WIN32)
/* Win64 positional trampolines for the first four slots:
   pattern bits name the class of each of the first four
   positions (I integer, D double); positions five and six
   are stack slots. Two return kinds. Slots past the first
   eight share the integer-only trampolines of their pattern
   only when no float parameter is present; the allocator
   keeps float callbacks in the first eight slots. */
#define CB_I int64_t
#define CB_D double
#define FREYA_CB_TRAMP(n, p0, p1, p2, p3)                                 \
    static int64_t cb_i_##n##_##p0##p1##p2##p3(CB_##p0 t0, CB_##p1 t1,        \
                                        CB_##p2 t2, CB_##p3 t3,        \
                                        int64_t t4, int64_t t5) {   \
        int64_t ir[6] = {0, 0, 0, 0, t4, t5};                        \
        double fr[6] = {0, 0, 0, 0, 0, 0};                           \
        memcpy(&ir[0], &t0, 8); memcpy(&fr[0], &t0, 8);                     \
        memcpy(&ir[1], &t1, 8); memcpy(&fr[1], &t1, 8);                     \
        memcpy(&ir[2], &t2, 8); memcpy(&fr[2], &t2, 8);                     \
        memcpy(&ir[3], &t3, 8); memcpy(&fr[3], &t3, 8);                     \
        return callback_invoke(n, ir, fr).i;                         \
    }                                                                \
    static double cb_d_##n##_##p0##p1##p2##p3(CB_##p0 t0, CB_##p1 t1,         \
                                       CB_##p2 t2, CB_##p3 t3,         \
                                       int64_t t4, int64_t t5) {    \
        int64_t ir[6] = {0, 0, 0, 0, t4, t5};                        \
        double fr[6] = {0, 0, 0, 0, 0, 0};                           \
        memcpy(&ir[0], &t0, 8); memcpy(&fr[0], &t0, 8);                     \
        memcpy(&ir[1], &t1, 8); memcpy(&fr[1], &t1, 8);                     \
        memcpy(&ir[2], &t2, 8); memcpy(&fr[2], &t2, 8);                     \
        memcpy(&ir[3], &t3, 8); memcpy(&fr[3], &t3, 8);                     \
        return callback_invoke(n, ir, fr).d;                         \
    }
#define FREYA_CB_SLOT(n)                                             \
    FREYA_CB_TRAMP(n, I, I, I, I) FREYA_CB_TRAMP(n, I, I, I, D)      \
    FREYA_CB_TRAMP(n, I, I, D, I) FREYA_CB_TRAMP(n, I, I, D, D)      \
    FREYA_CB_TRAMP(n, I, D, I, I) FREYA_CB_TRAMP(n, I, D, I, D)      \
    FREYA_CB_TRAMP(n, I, D, D, I) FREYA_CB_TRAMP(n, I, D, D, D)      \
    FREYA_CB_TRAMP(n, D, I, I, I) FREYA_CB_TRAMP(n, D, I, I, D)      \
    FREYA_CB_TRAMP(n, D, I, D, I) FREYA_CB_TRAMP(n, D, I, D, D)      \
    FREYA_CB_TRAMP(n, D, D, I, I) FREYA_CB_TRAMP(n, D, D, I, D)      \
    FREYA_CB_TRAMP(n, D, D, D, I) FREYA_CB_TRAMP(n, D, D, D, D)
FREYA_CB_SLOT(0)
FREYA_CB_SLOT(1)
FREYA_CB_SLOT(2)
FREYA_CB_SLOT(3)
FREYA_CB_SLOT(4)
FREYA_CB_SLOT(5)
FREYA_CB_SLOT(6)
FREYA_CB_SLOT(7)
#define FREYA_CB_ENTRY(n)                                            \
    {(void *)cb_i_##n##_IIII, (void *)cb_i_##n##_IIID, (void *)cb_i_##n##_IIDI, (void *)cb_i_##n##_IIDD,  \
     (void *)cb_i_##n##_IDII, (void *)cb_i_##n##_IDID, (void *)cb_i_##n##_IDDI, (void *)cb_i_##n##_IDDD,  \
     (void *)cb_i_##n##_DIII, (void *)cb_i_##n##_DIID, (void *)cb_i_##n##_DIDI, (void *)cb_i_##n##_DIDD,  \
     (void *)cb_i_##n##_DDII, (void *)cb_i_##n##_DDID, (void *)cb_i_##n##_DDDI, (void *)cb_i_##n##_DDDD}, \
    {(void *)cb_d_##n##_IIII, (void *)cb_d_##n##_IIID, (void *)cb_d_##n##_IIDI, (void *)cb_d_##n##_IIDD,  \
     (void *)cb_d_##n##_IDII, (void *)cb_d_##n##_IDID, (void *)cb_d_##n##_IDDI, (void *)cb_d_##n##_IDDD,  \
     (void *)cb_d_##n##_DIII, (void *)cb_d_##n##_DIID, (void *)cb_d_##n##_DIDI, (void *)cb_d_##n##_DIDD,  \
     (void *)cb_d_##n##_DDII, (void *)cb_d_##n##_DDID, (void *)cb_d_##n##_DDDI, (void *)cb_d_##n##_DDDD}
static void *callback_trampolines_win[16][16] = {
    FREYA_CB_ENTRY(0), FREYA_CB_ENTRY(1), FREYA_CB_ENTRY(2),
    FREYA_CB_ENTRY(3), FREYA_CB_ENTRY(4), FREYA_CB_ENTRY(5),
    FREYA_CB_ENTRY(6), FREYA_CB_ENTRY(7)};
#else
#define FREYA_CB_TRAMP(n)                                            \
    static int64_t cb_i_##n(int64_t a0, int64_t a1, int64_t a2,      \
                            int64_t a3, int64_t a4, int64_t a5,      \
                            double f0, double f1, double f2,         \
                            double f3, double f4, double f5) {       \
        int64_t ir[6] = {a0, a1, a2, a3, a4, a5};                    \
        double fr[6] = {f0, f1, f2, f3, f4, f5};                     \
        return callback_invoke(n, ir, fr).i;                         \
    }                                                                \
    static double cb_d_##n(int64_t a0, int64_t a1, int64_t a2,       \
                           int64_t a3, int64_t a4, int64_t a5,       \
                           double f0, double f1, double f2,          \
                           double f3, double f4, double f5) {        \
        int64_t ir[6] = {a0, a1, a2, a3, a4, a5};                    \
        double fr[6] = {f0, f1, f2, f3, f4, f5};                     \
        return callback_invoke(n, ir, fr).d;                         \
    }
FREYA_CB_TRAMP(0)
FREYA_CB_TRAMP(1)
FREYA_CB_TRAMP(2)
FREYA_CB_TRAMP(3)
FREYA_CB_TRAMP(4)
FREYA_CB_TRAMP(5)
FREYA_CB_TRAMP(6)
FREYA_CB_TRAMP(7)
FREYA_CB_TRAMP(8)
FREYA_CB_TRAMP(9)
FREYA_CB_TRAMP(10)
FREYA_CB_TRAMP(11)
FREYA_CB_TRAMP(12)
FREYA_CB_TRAMP(13)
FREYA_CB_TRAMP(14)
FREYA_CB_TRAMP(15)
FREYA_CB_TRAMP(16)
FREYA_CB_TRAMP(17)
FREYA_CB_TRAMP(18)
FREYA_CB_TRAMP(19)
FREYA_CB_TRAMP(20)
FREYA_CB_TRAMP(21)
FREYA_CB_TRAMP(22)
FREYA_CB_TRAMP(23)
FREYA_CB_TRAMP(24)
FREYA_CB_TRAMP(25)
FREYA_CB_TRAMP(26)
FREYA_CB_TRAMP(27)
FREYA_CB_TRAMP(28)
FREYA_CB_TRAMP(29)
FREYA_CB_TRAMP(30)
FREYA_CB_TRAMP(31)
typedef int64_t (*CallbackFnI)(int64_t, int64_t, int64_t, int64_t,
                               int64_t, int64_t, double, double,
                               double, double, double, double);
typedef double (*CallbackFnD)(int64_t, int64_t, int64_t, int64_t,
                              int64_t, int64_t, double, double,
                              double, double, double, double);
static CallbackFnI callback_trampolines_i[FREYA_FFI_CALLBACK_SLOTS] = {
    cb_i_0,  cb_i_1,  cb_i_2,  cb_i_3,  cb_i_4,  cb_i_5,  cb_i_6,
    cb_i_7,  cb_i_8,  cb_i_9,  cb_i_10, cb_i_11, cb_i_12, cb_i_13,
    cb_i_14, cb_i_15, cb_i_16, cb_i_17, cb_i_18, cb_i_19, cb_i_20,
    cb_i_21, cb_i_22, cb_i_23, cb_i_24, cb_i_25, cb_i_26, cb_i_27,
    cb_i_28, cb_i_29, cb_i_30, cb_i_31};
static CallbackFnD callback_trampolines_d[FREYA_FFI_CALLBACK_SLOTS] = {
    cb_d_0,  cb_d_1,  cb_d_2,  cb_d_3,  cb_d_4,  cb_d_5,  cb_d_6,
    cb_d_7,  cb_d_8,  cb_d_9,  cb_d_10, cb_d_11, cb_d_12, cb_d_13,
    cb_d_14, cb_d_15, cb_d_16, cb_d_17, cb_d_18, cb_d_19, cb_d_20,
    cb_d_21, cb_d_22, cb_d_23, cb_d_24, cb_d_25, cb_d_26, cb_d_27,
    cb_d_28, cb_d_29, cb_d_30, cb_d_31};
#endif

static void *callback_trampoline_for(size_t slot_index) {
    const CallbackSlot *slot = &callback_slots[slot_index];
    int float_return = slot->return_kind == FREYA_TYPE_FLOAT ||
                       slot->return_kind == FREYA_TYPE_F32;
#if defined(_WIN32)
    size_t pattern = 0;
    size_t i;
    for (i = 0; i < slot->param_count && i < 4; i++) {
        pattern = pattern * 2 +
                  (slot->param_kinds[i] == FREYA_TYPE_FLOAT ||
                           slot->param_kinds[i] == FREYA_TYPE_F32
                       ? 1
                       : 0);
    }
    pattern <<= (4 - (slot->param_count < 4 ? slot->param_count
                                            : 4));
    return callback_trampolines_win[slot_index * 2 + float_return]
                                   [pattern];
#else
    {
        void *address;
        if (float_return) {
            CallbackFnD fn = callback_trampolines_d[slot_index];
            memcpy(&address, &fn, sizeof address);
        } else {
            CallbackFnI fn = callback_trampolines_i[slot_index];
            memcpy(&address, &fn, sizeof address);
        }
        return address;
    }
#endif
}

/* Allocate a slot. On Win64 a float callback must land in
   the first eight slots, which carry pattern trampolines. */
static int callback_slot_alloc(FreyaVm *vm, FreyaValue closure,
                               const FreyaTypeKind *param_kinds,
                               size_t param_count,
                               FreyaTypeKind return_kind,
                               FreyaSpan span, int persistent,
                               size_t *out) {
    size_t limit = FREYA_FFI_CALLBACK_SLOTS;
    size_t i;
#if defined(_WIN32)
    if (return_kind == FREYA_TYPE_FLOAT ||
        return_kind == FREYA_TYPE_F32) {
        limit = 8;
    }
    for (i = 0; i < param_count; i++) {
        if (param_kinds[i] == FREYA_TYPE_FLOAT ||
            param_kinds[i] == FREYA_TYPE_F32) {
            limit = 8;
        }
    }
#endif
    CALLBACK_LOCK();
    for (i = 0; i < limit; i++) {
        if (!callback_slots[i].in_use) {
            break;
        }
    }
    if (i == limit) {
        CALLBACK_UNLOCK();
        return 0;
    }
    callback_slots[i].vm = vm;
    callback_slots[i].closure = freya_value_retain(closure);
    memcpy(callback_slots[i].param_kinds, param_kinds,
           param_count * sizeof *param_kinds);
    callback_slots[i].param_count = param_count;
    callback_slots[i].return_kind = return_kind;
    callback_slots[i].span = span;
    callback_slots[i].in_use = 1;
    callback_slots[i].persistent = persistent;
    callback_slots[i].has_error = 0;
    callback_slots[i].string_result = NULL;
#if defined(_WIN32)
    callback_slots[i].owner_thread = GetCurrentThreadId();
#else
    callback_slots[i].owner_thread = pthread_self();
#endif
    CALLBACK_UNLOCK();
    *out = i;
    return 1;
}

static void callback_slot_free(size_t slot_index) {
    CallbackSlot *slot = &callback_slots[slot_index];
    CALLBACK_LOCK();
    if (slot->in_use) {
        freya_value_release(slot->closure);
        free(slot->string_result);
        slot->string_result = NULL;
        slot->vm = NULL;
        slot->in_use = 0;
        slot->persistent = 0;
    }
    CALLBACK_UNLOCK();
}

FreyaValue freya_vm_callback_method(FreyaVm *vm, int method,
                                    FreyaValue receiver,
                                    FreyaSpan span) {
    size_t slot_index;
    (void)vm;
    (void)span;
    if (receiver.kind != FREYA_TYPE_CALLBACK ||
        receiver.array->length < 1) {
        return freya_value_boolean(0);
    }
    slot_index = (size_t)receiver.array->items[0].integer_value;
    if (slot_index >= FREYA_FFI_CALLBACK_SLOTS) {
        return freya_value_boolean(method != FREYA_CORE_CALLBACK_PTR);
    }
    switch (method) {
    case FREYA_CORE_CALLBACK_RELEASE: {
        int was = callback_slots[slot_index].in_use;
        if (was) {
            callback_slot_free(slot_index);
        }
        return freya_value_boolean(was);
    }
    case FREYA_CORE_CALLBACK_IS_RELEASED:
        return freya_value_boolean(!callback_slots[slot_index].in_use);
    case FREYA_CORE_CALLBACK_PTR:
        if (!callback_slots[slot_index].in_use) {
            return freya_value_ptr(NULL);
        }
        return freya_value_ptr(
            callback_trampoline_for(slot_index));
    default:
        return freya_value_void();
    }
}

/* VM teardown: persistent callbacks belonging to this VM are
   invalidated so a trampoline invoked afterwards returns
   zero instead of touching a dead heap. */
void freya_vm_invalidate_callbacks(FreyaVm *vm) {
    size_t i;
    for (i = 0; i < FREYA_FFI_CALLBACK_SLOTS; i++) {
        if (callback_slots[i].in_use && callback_slots[i].vm == vm) {
            callback_slot_free(i);
        }
    }
}

/* repr(c) struct marshaling. A struct of at most 16 bytes
   travels in one or two 64-bit slots (four for an AAPCS64
   homogeneous float aggregate), classified per ABI:
   SysV eightbytes are SSE only when every field in the
   eightbyte is float-class; AAPCS64 uses vector registers
   for homogeneous float aggregates and integer registers
   otherwise; Win64 passes 1/2/4/8-byte structs by value and
   larger ones by pointer to a copy, returning through a
   hidden first pointer argument. */
static const FreyaIrStructDecl *ffi_struct_lookup(const void *context,
                                                const char *name) {
    const FreyaVm *vm = (const FreyaVm *)context;
    size_t i;
    for (i = 0; i < vm->program->struct_count; i++) {
        if (strcmp(vm->program->structs[i]->name, name) == 0) {
            return vm->program->structs[i];
        }
    }
    return NULL;
}

static void ffi_write_scalar(unsigned char *buffer, FreyaTypeKind kind,
                             FreyaValue value) {
    switch (kind) {
    case FREYA_TYPE_INTEGER: {
        int64_t v = value.integer_value;
        memcpy(buffer, &v, sizeof v);
        break;
    }
    case FREYA_TYPE_U64: {
        uint64_t v = value.uint_value;
        memcpy(buffer, &v, sizeof v);
        break;
    }
    case FREYA_TYPE_I32: {
        int32_t v = (int32_t)value.integer_value;
        memcpy(buffer, &v, sizeof v);
        break;
    }
    case FREYA_TYPE_U32:
    case FREYA_TYPE_CHARACTER: {
        uint32_t v = (uint32_t)value.integer_value;
        memcpy(buffer, &v, sizeof v);
        break;
    }
    case FREYA_TYPE_FLOAT: {
        double v = value.float_value;
        memcpy(buffer, &v, sizeof v);
        break;
    }
    case FREYA_TYPE_F32: {
        float v = (float)value.float_value;
        memcpy(buffer, &v, sizeof v);
        break;
    }
    case FREYA_TYPE_BOOLEAN:
        buffer[0] = value.boolean_value ? 1 : 0;
        break;
    case FREYA_TYPE_PTR: {
        void *v = freya_value_as_ptr(value);
        memcpy(buffer, &v, sizeof v);
        break;
    }
    default:
        break;
    }
}

static FreyaValue ffi_read_scalar(const unsigned char *buffer,
                                  FreyaTypeKind kind) {
    switch (kind) {
    case FREYA_TYPE_INTEGER: {
        int64_t v;
        memcpy(&v, buffer, sizeof v);
        return freya_value_integer(v);
    }
    case FREYA_TYPE_U64: {
        uint64_t v;
        memcpy(&v, buffer, sizeof v);
        return freya_value_u64(v);
    }
    case FREYA_TYPE_I32: {
        int32_t v;
        memcpy(&v, buffer, sizeof v);
        return freya_value_sized_integer(FREYA_TYPE_I32, v);
    }
    case FREYA_TYPE_U32: {
        uint32_t v;
        memcpy(&v, buffer, sizeof v);
        return freya_value_sized_integer(FREYA_TYPE_U32, (int64_t)v);
    }
    case FREYA_TYPE_CHARACTER: {
        uint32_t v;
        memcpy(&v, buffer, sizeof v);
        return freya_value_character(v);
    }
    case FREYA_TYPE_FLOAT: {
        double v;
        memcpy(&v, buffer, sizeof v);
        return freya_value_float(v);
    }
    case FREYA_TYPE_F32: {
        float v;
        memcpy(&v, buffer, sizeof v);
        return freya_value_f32(v);
    }
    case FREYA_TYPE_BOOLEAN:
        return freya_value_boolean(buffer[0] != 0);
    case FREYA_TYPE_PTR: {
        void *v;
        memcpy(&v, buffer, sizeof v);
        return freya_value_ptr(v);
    }
    default:
        return freya_value_void();
    }
}

static void ffi_marshal_struct(FreyaVm *vm, const FreyaIrStructDecl *decl,
                               FreyaValue value,
                               unsigned char *buffer) {
    size_t offsets[32];
    size_t i;
    freya_ir_c_struct_layout(decl, ffi_struct_lookup, vm, NULL, offsets,
                          0);
    for (i = 0; i < decl->fields.count; i++) {
        const FreyaIrStructField *field =
            (const FreyaIrStructField *)freya_vec_get(&decl->fields, i);
        if (field->type->kind == FREYA_TYPE_STRUCT) {
            ffi_marshal_struct(
                vm,
                ffi_struct_lookup(vm, field->type->struct_name),
                value.struct_fields[i], buffer + offsets[i]);
        } else {
            ffi_write_scalar(buffer + offsets[i], field->type->kind,
                             value.struct_fields[i]);
        }
    }
}

static FreyaValue ffi_unmarshal_struct(FreyaVm *vm,
                                       const FreyaIrStructDecl *decl,
                                       const unsigned char *buffer) {
    size_t offsets[32];
    size_t i;
    FreyaValue value = freya_value_struct(decl);
    freya_ir_c_struct_layout(decl, ffi_struct_lookup, vm, NULL, offsets,
                          0);
    for (i = 0; i < decl->fields.count; i++) {
        const FreyaIrStructField *field =
            (const FreyaIrStructField *)freya_vec_get(&decl->fields, i);
        if (field->type->kind == FREYA_TYPE_STRUCT) {
            value.struct_fields[i] = ffi_unmarshal_struct(
                vm, ffi_struct_lookup(vm, field->type->struct_name),
                buffer + offsets[i]);
        } else {
            value.struct_fields[i] =
                ffi_read_scalar(buffer + offsets[i],
                                field->type->kind);
        }
    }
    return value;
}

#if defined(__aarch64__)
/* Flattened float leaves: count and kind when every leaf is
   the same float kind, else 0. */
static size_t ffi_float_leaves(FreyaVm *vm,
                               const FreyaIrStructDecl *decl,
                               FreyaTypeKind *kind) {
    size_t total = 0;
    size_t i;
    for (i = 0; i < decl->fields.count; i++) {
        const FreyaIrStructField *field =
            (const FreyaIrStructField *)freya_vec_get(&decl->fields, i);
        if (field->type->kind == FREYA_TYPE_STRUCT) {
            size_t nested = ffi_float_leaves(
                vm, ffi_struct_lookup(vm, field->type->struct_name),
                kind);
            if (nested == 0) {
                return 0;
            }
            total += nested;
        } else if (field->type->kind == FREYA_TYPE_FLOAT ||
                   field->type->kind == FREYA_TYPE_F32) {
            if (*kind == FREYA_TYPE_VOID) {
                *kind = field->type->kind;
            } else if (*kind != field->type->kind) {
                return 0;
            }
            total++;
        } else {
            return 0;
        }
    }
    return total;
}

#endif

#if !defined(_WIN32) && !defined(__aarch64__)
/* SysV eightbyte class: D only when every leaf overlapping
   the eightbyte is float-class. */
static int ffi_eightbyte_float(FreyaVm *vm,
                               const FreyaIrStructDecl *decl,
                               size_t base, size_t chunk) {
    size_t offsets[32];
    size_t i;
    int saw = 0;
    freya_ir_c_struct_layout(decl, ffi_struct_lookup, vm, NULL, offsets,
                          0);
    for (i = 0; i < decl->fields.count; i++) {
        const FreyaIrStructField *field =
            (const FreyaIrStructField *)freya_vec_get(&decl->fields, i);
        size_t start = base + offsets[i];
        size_t size = field->type->kind == FREYA_TYPE_STRUCT
                          ? freya_ir_c_struct_layout(
                                ffi_struct_lookup(
                                    vm, field->type->struct_name),
                                ffi_struct_lookup, vm, NULL, NULL, 0)
                          : freya_c_scalar_size(field->type->kind);
        if (start + size <= chunk * 8 || start >= chunk * 8 + 8) {
            continue;
        }
        saw = 1;
        if (field->type->kind == FREYA_TYPE_STRUCT) {
            if (!ffi_eightbyte_float(
                    vm,
                    ffi_struct_lookup(vm, field->type->struct_name),
                    start, chunk)) {
                return 0;
            }
        } else if (field->type->kind != FREYA_TYPE_FLOAT &&
                   field->type->kind != FREYA_TYPE_F32) {
            return 0;
        }
    }
    return saw;
}
#endif

/* Slot classes for one struct argument or result. Returns the
   slot count, or 0 for the Win64 by-pointer form. */
static size_t ffi_struct_slots(FreyaVm *vm,
                               const FreyaIrStructDecl *decl,
                               char *classes) {
    size_t size = freya_ir_c_struct_layout(decl, ffi_struct_lookup, vm,
                                        NULL, NULL, 0);
#if defined(_WIN32)
    (void)vm;
    if (size == 1 || size == 2 || size == 4 || size == 8) {
        classes[0] = 'I';
        return 1;
    }
    return 0;
#elif defined(__aarch64__)
    {
        FreyaTypeKind kind = FREYA_TYPE_VOID;
        size_t leaves = ffi_float_leaves(vm, decl, &kind);
        size_t i;
        if (leaves >= 1 && leaves <= 4) {
            for (i = 0; i < leaves; i++) {
                classes[i] = 'D';
            }
            return leaves;
        }
        classes[0] = 'I';
        if (size > 8) {
            classes[1] = 'I';
            return 2;
        }
        return 1;
    }
#else
    classes[0] = ffi_eightbyte_float(vm, decl, 0, 0) ? 'D' : 'I';
    if (size > 8) {
        classes[1] = ffi_eightbyte_float(vm, decl, 0, 1) ? 'D' : 'I';
        return 2;
    }
    return 1;
#endif
}

void freya_vm_call_extern(FreyaVm *vm, size_t index, size_t argc,
                          FreyaSpan span) {
    const FreyaCompiledFunction *function = &vm->program->functions[index];
    const FreyaIrFunction *decl = function->decl;
    FreyaValue args[12];
    FreyaFfiSlot slots[16];
    FreyaFfiSlot result_slots[4];
    unsigned char struct_buffers[12][16];
    unsigned char return_buffer[16];
    const FreyaIrStructDecl *return_decl = NULL;
    size_t slot_count = 0;
    size_t fixed_slots;
    int sret = 0;
    char pattern[17];
    char return_class;
    void *handle;
    void *address;
    size_t i;
    size_t callback_slots_used[12];
    size_t callback_count = 0;
    int failed = 0;

    for (i = 0; i < argc; i++) {
        args[i] = vm->stack[vm->stack_count - argc + i];
    }
    vm->stack_count -= argc;
#if UINTPTR_MAX < UINT64_MAX
    /* The dispatch slots are 64-bit. On a 32-bit platform a
       scalar signature still calls correctly when the
       declared widths match the C function, but a structure
       by value (hidden result pointer, composite argument
       placement) and a variadic tail (default promotions at
       32-bit widths) do not travel in 64-bit slots. Refuse
       those shapes with a plain error instead of crashing
       inside the callee. */
    if (decl->return_type->kind == FREYA_TYPE_STRUCT ||
        decl->is_foreign_variadic) {
        freya_vm_runtime_error(
            vm, span, FREYA_DIAG_RUNTIME_NATIVE,
            "FFI: structure and variadic foreign calls are "
            "not supported on 32-bit platforms");
        for (i = 0; i < argc; i++) {
            freya_value_release(args[i]);
        }
        freya_vm_push(vm, freya_value_void());
        return;
    }
    for (i = 0; i < decl->params.count; i++) {
        const FreyaParam *param =
            (const FreyaParam *)freya_vec_get(&decl->params, i);
        if (param->type->kind == FREYA_TYPE_STRUCT) {
            freya_vm_runtime_error(
                vm, span, FREYA_DIAG_RUNTIME_NATIVE,
                "FFI: structure and variadic foreign calls "
                "are not supported on 32-bit platforms");
            for (i = 0; i < argc; i++) {
                freya_value_release(args[i]);
            }
            freya_vm_push(vm, freya_value_void());
            return;
        }
    }
#endif
    memset(slots, 0, sizeof slots);
    memset(result_slots, 0, sizeof result_slots);
    memset(struct_buffers, 0, sizeof struct_buffers);
    memset(return_buffer, 0, sizeof return_buffer);
    if (decl->return_type->kind == FREYA_TYPE_STRUCT) {
        char classes[4];
        return_decl = ffi_struct_lookup(
            vm, decl->return_type->struct_name);
        if (return_decl != NULL &&
            ffi_struct_slots(vm, return_decl, classes) == 0) {
            /* Win64 large struct return: hidden pointer first. */
            sret = 1;
            pattern[slot_count] = 'I';
            slots[slot_count].i =
                (int64_t)(uintptr_t)return_buffer;
            slot_count++;
        }
    }

    if (!freya_vm_has_capability(vm, FREYA_CAP_FFI, span,
                                 "FFI foreign call")) {
        failed = 1;
    }
    handle = failed ? NULL
                    : ffi_open_library(vm, decl->foreign_library, span);
    address = handle == NULL
                  ? NULL
                  : ffi_lookup(vm, handle, decl->foreign_library,
                               decl->foreign_symbol, span);
    if (address == NULL) {
        failed = 1;
    }

    for (i = 0; !failed && i < argc; i++) {
        const FreyaParam *param =
            i < decl->params.count
                ? (const FreyaParam *)freya_vec_get(&decl->params, i)
                : NULL;
        /* A variadic tail argument takes its class from the
           value itself, with C default promotions applied by
           the checker (f32 arrives as a float value). */
        FreyaTypeKind kind =
            param != NULL ? param->type->kind : args[i].kind;
        switch (kind) {
        case FREYA_TYPE_INTEGER:
            pattern[slot_count] = 'I';
            slots[slot_count].i = args[i].integer_value;
            break;
        case FREYA_TYPE_I32:
            pattern[slot_count] = 'I';
            slots[slot_count].i = (int32_t)args[i].integer_value;
            break;
        case FREYA_TYPE_U32:
            pattern[slot_count] = 'I';
            slots[slot_count].i = (int64_t)(uint32_t)args[i].integer_value;
            break;
        case FREYA_TYPE_U64:
            pattern[slot_count] = 'I';
            slots[slot_count].i = (int64_t)args[i].uint_value;
            break;
        case FREYA_TYPE_BOOLEAN:
            pattern[slot_count] = 'I';
            slots[slot_count].i = args[i].boolean_value ? 1 : 0;
            break;
        case FREYA_TYPE_CHARACTER:
            pattern[slot_count] = 'I';
            slots[slot_count].i = (int64_t)(uint32_t)args[i].integer_value;
            break;
        case FREYA_TYPE_FLOAT:
            pattern[slot_count] = 'D';
            slots[slot_count].d = args[i].float_value;
            break;
        case FREYA_TYPE_F32: {
            float value = (float)args[i].float_value;
            pattern[slot_count] = 'D';
            slots[slot_count].d = 0;
            memcpy(&slots[slot_count].f, &value, sizeof value);
            break;
        }
        case FREYA_TYPE_STRING:
            pattern[slot_count] = 'I';
            if (memchr(args[i].string->data, '\0',
                       args[i].string->length) != NULL) {
                freya_vm_runtime_error(
                    vm, span, FREYA_DIAG_RUNTIME_NATIVE,
                    "FFI: string argument contains a NUL byte and "
                    "cannot cross as a C string");
                failed = 1;
            } else {
                slots[slot_count].i = (int64_t)(uintptr_t)args[i].string->data;
            }
            break;
        case FREYA_TYPE_PTR:
            pattern[slot_count] = 'I';
            slots[slot_count].i =
                (int64_t)(uintptr_t)freya_value_as_ptr(args[i]);
            break;
        case FREYA_TYPE_FUNCTION: {
            size_t slot_index;
            pattern[slot_count] = 'I';
            if (args[i].kind == FREYA_TYPE_CALLBACK) {
                /* Persistent handle: its slot and lifetime are
                   the handle's, not this call's. */
                slot_index = (size_t)args[i].array->items[0].integer_value;
                if (slot_index >= FREYA_FFI_CALLBACK_SLOTS ||
                    !callback_slots[slot_index].in_use) {
                    freya_vm_runtime_error(
                        vm, span, FREYA_DIAG_RUNTIME_NATIVE,
                        "FFI: callback handle was released");
                    failed = 1;
                    break;
                }
                slots[slot_count].i = (int64_t)(uintptr_t)
                    callback_trampoline_for(slot_index);
                break;
            }
            {
                FreyaTypeKind kinds[6];
                size_t k;
                for (k = 0; k < param->type->params.count; k++) {
                    kinds[k] = (*(FreyaType *const *)freya_vec_get(
                                    &param->type->params, k))
                                   ->kind;
                }
                if (!callback_slot_alloc(
                        vm, args[i], kinds,
                        param->type->params.count,
                        param->type->return_type->kind, span, 0,
                        &slot_index)) {
                freya_vm_runtime_error(
                    vm, span, FREYA_DIAG_RUNTIME_NATIVE,
                    "FFI: too many nested callbacks in flight");
                    failed = 1;
                    break;
                }
            }
            callback_slots_used[callback_count++] = slot_index;
            slots[slot_count].i = (int64_t)(uintptr_t)
                callback_trampoline_for(slot_index);
            break;
        }
        case FREYA_TYPE_STRUCT: {
            const FreyaIrStructDecl *struct_decl =
                ffi_struct_lookup(vm, param->type->struct_name);
            char classes[4];
            size_t count;
            size_t k;
            if (struct_decl == NULL) {
                freya_vm_runtime_error(
                    vm, span,
                        FREYA_DIAG_RUNTIME_NATIVE, "FFI: unknown repr(c) structure");
                failed = 1;
                break;
            }
            ffi_marshal_struct(vm, struct_decl, args[i],
                               struct_buffers[i]);
            count = ffi_struct_slots(vm, struct_decl, classes);
            if (count == 0) {
                pattern[slot_count] = 'I';
                slots[slot_count].i =
                    (int64_t)(uintptr_t)struct_buffers[i];
                slot_count++;
            } else {
                for (k = 0; k < count; k++) {
                    pattern[slot_count] = classes[k];
                    memcpy(&slots[slot_count],
                           struct_buffers[i] + k * 8, 8);
                    slot_count++;
                }
            }
            continue;
        }
        default:
            freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_NATIVE,
                                   "FFI: unsupported parameter type");
            failed = 1;
            break;
        }
        slot_count++;
    }
    pattern[slot_count] = '\0';
    fixed_slots = slot_count - (argc - decl->params.count);
    switch (decl->return_type->kind) {
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_F32:
        return_class = 'D';
        break;
    case FREYA_TYPE_VOID:
        return_class = 'V';
        break;
    case FREYA_TYPE_STRUCT: {
        char classes[4];
        size_t count = return_decl == NULL
                           ? 0
                           : ffi_struct_slots(vm, return_decl,
                                              classes);
        if (sret) {
            return_class = 'V';
        } else if (count == 1) {
            return_class = classes[0];
        } else if (count == 2) {
            return_class = classes[0] == 'I'
                               ? (classes[1] == 'I' ? 'P' : 'Q')
                               : (classes[1] == 'I' ? 'R' : 'S');
        } else if (count == 3) {
            return_class = 'T';
        } else {
            return_class = 'U';
        }
        break;
    }
    default:
        return_class = 'I';
        break;
    }

    if (!failed &&
        !ffi_dispatch(address, pattern, slot_count,
                      (int)fixed_slots,
                      decl->is_foreign_variadic, return_class, slots,
                      result_slots)) {
        freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_NATIVE,
                               "FFI: unsupported signature pattern");
        failed = 1;
    }

    for (i = 0; i < callback_count; i++) {
        CallbackSlot *slot = &callback_slots[callback_slots_used[i]];
        if (!failed && slot->has_error) {
            char message[512];
            snprintf(message, sizeof message, "%s", slot->error);
            freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_NATIVE, message);
            failed = 1;
        }
    }
    if (failed) {
        for (i = 0; i < callback_count; i++) {
            callback_slot_free(callback_slots_used[i]);
        }
        for (i = 0; i < argc; i++) {
            freya_value_release(args[i]);
        }
        freya_vm_push(vm, freya_value_void());
        return;
    }
    /* Convert the result before freeing temporary callback
       slots or releasing arguments: C may return the borrowed
       string a callback produced or a string argument it was
       handed, and both buffers die with the slot or argument. */
    switch (decl->return_type->kind) {
    case FREYA_TYPE_VOID:
        freya_vm_push(vm, freya_value_void());
        break;
    case FREYA_TYPE_INTEGER:
        freya_vm_push(vm, freya_value_integer(result_slots[0].i));
        break;
    case FREYA_TYPE_I32:
        freya_vm_push(vm, freya_value_sized_integer(FREYA_TYPE_I32, (int32_t)result_slots[0].i));
        break;
    case FREYA_TYPE_U32:
        freya_vm_push(vm, freya_value_sized_integer(FREYA_TYPE_U32, (int64_t)(uint32_t)result_slots[0].i));
        break;
    case FREYA_TYPE_U64:
        freya_vm_push(vm, freya_value_u64((uint64_t)result_slots[0].i));
        break;
    case FREYA_TYPE_BOOLEAN:
        freya_vm_push(vm, freya_value_boolean(result_slots[0].i != 0));
        break;
    case FREYA_TYPE_CHARACTER:
        freya_vm_push(vm, freya_value_character((uint32_t)result_slots[0].i));
        break;
    case FREYA_TYPE_FLOAT:
        freya_vm_push(vm, freya_value_float(result_slots[0].d));
        break;
    case FREYA_TYPE_F32:
        freya_vm_push(vm, freya_value_f32(result_slots[0].f));
        break;
    case FREYA_TYPE_STRING: {
        const char *text = (const char *)(uintptr_t)result_slots[0].i;
        if (text == NULL) {
            freya_vm_runtime_error(
                vm, span,
                    FREYA_DIAG_RUNTIME_NATIVE,
                    "FFI: C function returned a null string");
            freya_vm_push(vm, freya_value_void());
        } else {
            freya_vm_push(vm,
                          freya_value_string(text, strlen(text)));
        }
        break;
    }
    case FREYA_TYPE_PTR:
        freya_vm_push(vm,
                      freya_value_ptr((void *)(uintptr_t)result_slots[0].i));
        break;
    case FREYA_TYPE_STRUCT: {
        if (!sret) {
            char classes[4];
            size_t count =
                ffi_struct_slots(vm, return_decl, classes);
            size_t k;
            memset(return_buffer, 0, sizeof return_buffer);
            for (k = 0; k < count; k++) {
                memcpy(return_buffer + k * 8, &result_slots[k], 8);
            }
        }
        freya_vm_push(
            vm, ffi_unmarshal_struct(vm, return_decl,
                                     return_buffer));
        break;
    }
    default:
        freya_vm_push(vm, freya_value_void());
        break;
    }
    for (i = 0; i < callback_count; i++) {
        callback_slot_free(callback_slots_used[i]);
    }
    for (i = 0; i < argc; i++) {
        freya_value_release(args[i]);
    }
}

void freya_vm_call_native(FreyaVm *vm, size_t index, size_t argc,
                        FreyaSpan span) {
    const FreyaCompiledFunction *function = &vm->program->functions[index];
    const FreyaIrFunction *decl = function->decl;
    FreyaValue args_buffer[16] = {{0}};
    FreyaValue *args = args_buffer;
    FreyaValue result = freya_value_void();
    char error[512];
    size_t i;
    int failed;
    if (argc > 16) {
        args = (FreyaValue *)freya_vm_xrealloc(
            NULL, argc * sizeof *args);
    }
    for (i = 0; i < argc; i++) {
        args[i] = vm->stack[vm->stack_count - argc + i];
    }
    vm->stack_count -= argc;
    error[0] = '\0';
    if (decl->native_index >= vm->options.native_function_count ||
        vm->options.native_functions[decl->native_index].callback == NULL) {
        char message[256];
        snprintf(message, sizeof message,
                 "native function '%s' is not registered",
                 decl->name == NULL ? "?" : decl->name);
        freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_NATIVE,
                               message);
        failed = 1;
    } else {
        const FreyaNativeFunction *host =
            &vm->options.native_functions[decl->native_index];
        /* Callback contract: 0 is success, nonzero with a
           message in error is a runtime error. */
        failed = host->callback(host->userdata, args, argc, &result,
                                error, sizeof error);
    }
    for (i = 0; i < argc; i++) {
        freya_value_release(args[i]);
    }
    if (args != args_buffer) {
        free(args);
    }
    if (failed) {
        freya_value_release(result);
        freya_vm_runtime_error(
            vm, span, FREYA_DIAG_RUNTIME_NATIVE,
            error[0] != '\0' ? error : "native function failed");
        freya_vm_push(vm, freya_value_void());
        return;
    }
    freya_vm_push(vm, result);
}

/* ffi.* pointer primitives. Every operation except null
   and is_null is an unsafe-boundary operation: the checker
   requires an unsafe expression and the capability sandbox
   can disable the whole surface. Null dereference and absurd
   allocation sizes are runtime errors, never crashes; a wild
   non-null pointer remains the program's responsibility. */
FreyaValue freya_vm_ffi_primitive(FreyaVm *vm, FreyaStdFn fn,
                                  size_t descriptor_index,
                                  FreyaValue *args, FreyaSpan span) {
    switch (fn) {
    case FREYA_STD_FFI_NULL:
        return freya_value_ptr(NULL);
    case FREYA_STD_FFI_CALLBACK: {
        /* Type was validated by the checker; the closure value
           carries its function type through the call. The
           handle value holds the slot index. */
        const FreyaReflectDescriptor *descriptor =
            descriptor_index < vm->program->reflect_descriptor_count
                ? vm->program->reflect_descriptors[descriptor_index]
                : NULL;
        FreyaTypeKind kinds[6];
        size_t k;
        size_t slot_index;
        FreyaValue handle;
        if (!freya_vm_has_capability(vm, FREYA_CAP_FFI, span,
                                     "ffi::callback")) {
            return freya_value_void();
        }
        if (descriptor == NULL || descriptor->arg_count > 6) {
            freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_NATIVE,
                                   "FFI: callback type missing");
            return freya_value_void();
        }
        for (k = 0; k < descriptor->arg_count; k++) {
            kinds[k] = descriptor->args[k]->kind;
        }
        if (!callback_slot_alloc(
                vm, args[0], kinds, descriptor->arg_count,
                descriptor->return_type->kind, span, 1,
                &slot_index)) {
            freya_vm_runtime_error(
                vm, span,
                    FREYA_DIAG_RUNTIME_NATIVE,
                    "FFI: too many callbacks in flight");
            return freya_value_void();
        }
        handle = freya_value_heap(FREYA_TYPE_CALLBACK, 1);
        handle.array->items[0] = freya_value_integer((int64_t)slot_index);
        return handle;
    }
    case FREYA_STD_FFI_IS_NULL:
        return freya_value_boolean(freya_value_as_ptr(args[0]) == NULL);
    default:
        break;
    }
    if (!freya_vm_has_capability(vm, FREYA_CAP_FFI, span,
                                 "FFI pointer operation")) {
        return freya_value_void();
    }
    switch (fn) {
    case FREYA_STD_FFI_ALLOC: {
        int64_t size = args[0].integer_value;
        void *memory;
        if (size <= 0 || size > (int64_t)256 * 1024 * 1024) {
            freya_vm_runtime_error(
                vm, span, FREYA_DIAG_RUNTIME_NATIVE,
                "ffi::alloc size must be between 1 and "
                "268435456 bytes");
            return freya_value_void();
        }
        memory = malloc((size_t)size);
        if (memory == NULL) {
            freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_NATIVE,
                                   "ffi::alloc out of memory");
            return freya_value_void();
        }
        memset(memory, 0, (size_t)size);
        return freya_value_ptr(memory);
    }
    case FREYA_STD_FFI_FREE:
        free(freya_value_as_ptr(args[0]));
        return freya_value_void();
    case FREYA_STD_FFI_PTR_ADD: {
        char *base = (char *)freya_value_as_ptr(args[0]);
        if (base == NULL) {
            freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_NATIVE,
                                   "ffi::pointer_add on a null pointer");
            return freya_value_void();
        }
        return freya_value_ptr(base + args[1].integer_value);
    }
    case FREYA_STD_FFI_READ_INTEGER: {
        int64_t value;
        if (freya_value_as_ptr(args[0]) == NULL) {
            freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_NATIVE,
                                   "ffi::read_integer on a null pointer");
            return freya_value_void();
        }
        memcpy(&value, freya_value_as_ptr(args[0]), sizeof value);
        return freya_value_integer(value);
    }
    case FREYA_STD_FFI_WRITE_INTEGER: {
        int64_t value = args[1].integer_value;
        if (freya_value_as_ptr(args[0]) == NULL) {
            freya_vm_runtime_error(
                vm, span,
                    FREYA_DIAG_RUNTIME_NATIVE,
                    "ffi::write_integer on a null pointer");
            return freya_value_void();
        }
        memcpy(freya_value_as_ptr(args[0]), &value, sizeof value);
        return freya_value_void();
    }
    case FREYA_STD_FFI_READ_FLOAT: {
        double value;
        if (freya_value_as_ptr(args[0]) == NULL) {
            freya_vm_runtime_error(
                vm, span,
                    FREYA_DIAG_RUNTIME_NATIVE,
                    "ffi::read_float on a null pointer");
            return freya_value_void();
        }
        memcpy(&value, freya_value_as_ptr(args[0]), sizeof value);
        return freya_value_float(value);
    }
    case FREYA_STD_FFI_WRITE_FLOAT: {
        double value = args[1].float_value;
        if (freya_value_as_ptr(args[0]) == NULL) {
            freya_vm_runtime_error(
                vm, span,
                    FREYA_DIAG_RUNTIME_NATIVE,
                    "ffi::write_float on a null pointer");
            return freya_value_void();
        }
        memcpy(freya_value_as_ptr(args[0]), &value, sizeof value);
        return freya_value_void();
    }
    case FREYA_STD_FFI_READ_BYTE: {
        unsigned char value;
        if (freya_value_as_ptr(args[0]) == NULL) {
            freya_vm_runtime_error(
                vm, span,
                    FREYA_DIAG_RUNTIME_NATIVE,
                    "ffi::read_byte on a null pointer");
            return freya_value_void();
        }
        memcpy(&value, freya_value_as_ptr(args[0]), sizeof value);
        return freya_value_integer(value);
    }
    case FREYA_STD_FFI_WRITE_BYTE: {
        unsigned char value = (unsigned char)args[1].integer_value;
        if (freya_value_as_ptr(args[0]) == NULL) {
            freya_vm_runtime_error(
                vm, span,
                    FREYA_DIAG_RUNTIME_NATIVE,
                    "ffi::write_byte on a null pointer");
            return freya_value_void();
        }
        memcpy(freya_value_as_ptr(args[0]), &value, sizeof value);
        return freya_value_void();
    }
    default:
        freya_vm_runtime_error(vm, span,
            FREYA_DIAG_RUNTIME_NATIVE, "unknown FFI primitive");
        return freya_value_void();
    }
}
