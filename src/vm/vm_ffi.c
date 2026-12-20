#include "vm/internal.h"

#include <stdlib.h>
#include <string.h>

#include "core/alloc.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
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
 * through std.ffi_* is the program's responsibility inside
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
    if (strcmp(name, "c") == 0) {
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
    if (strcmp(name, "c") == 0) {
        handle = dlopen(NULL, RTLD_NOW | RTLD_LOCAL);
    } else {
        handle = dlopen(name, RTLD_NOW | RTLD_LOCAL);
    }
#endif
    if (handle == NULL) {
        char message[256];
        snprintf(message, sizeof message,
                 "FFI: cannot load library '%s'", name);
        freya_vm_runtime_error(vm, span, message);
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

void freya_vm_ffi_finish(FreyaVm *vm) {
    size_t i;
    for (i = 0; i < vm->ffi_count; i++) {
#if defined(_WIN32)
        FreeLibrary((HMODULE)vm->ffi_handles[i]);
#else
        dlclose(vm->ffi_handles[i]);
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
    void *address;
#if defined(_WIN32)
    address = (void *)GetProcAddress((HMODULE)handle, symbol);
#else
    address = dlsym(handle, symbol);
#endif
    if (address == NULL) {
        char message[256];
        snprintf(message, sizeof message,
                 "FFI: library '%s' has no symbol '%s'", library,
                 symbol);
        freya_vm_runtime_error(vm, span, message);
    }
    return address;
}

/* Callback trampolines. C receives a plain function pointer;
   the slot index is baked into which trampoline is handed out,
   so no closure pointer travels through C. Slots are
   thread-local because a callback runs on the thread that made
   the extern call, and each thread owns its VM heap. A slot is
   held for one extern call; nested extern calls from inside a
   callback take further slots. */
#define FREYA_FFI_CALLBACK_SLOTS 32

typedef struct {
    FreyaVm *vm;
    FreyaValue closure;
    const FreyaType *type;
    FreyaSpan span;
    int in_use;
    int has_error;
    char error[512];
    char *string_result;
} CallbackSlot;

#if defined(_MSC_VER)
static __declspec(thread) CallbackSlot callback_slots[FREYA_FFI_CALLBACK_SLOTS];
#else
static __thread CallbackSlot callback_slots[FREYA_FFI_CALLBACK_SLOTS];
#endif

static int64_t callback_invoke(size_t slot_index, int64_t a0,
                               int64_t a1, int64_t a2, int64_t a3,
                               int64_t a4, int64_t a5) {
    CallbackSlot *slot = &callback_slots[slot_index];
    int64_t raw[6];
    FreyaValue args[6];
    size_t i;
    size_t diags_before;
    FreyaValue result;
    raw[0] = a0;
    raw[1] = a1;
    raw[2] = a2;
    raw[3] = a3;
    raw[4] = a4;
    raw[5] = a5;
    if (!slot->in_use || slot->vm == NULL) {
        return 0;
    }
    for (i = 0; i < slot->type->params.count; i++) {
        const FreyaType *param = *(FreyaType *const *)freya_vec_get(
            &slot->type->params, i);
        switch (param->kind) {
        case FREYA_TYPE_I32:
            args[i] = freya_value_sized_int(FREYA_TYPE_I32, (int32_t)raw[i]);
            break;
        case FREYA_TYPE_U32:
            args[i] = freya_value_sized_int(FREYA_TYPE_U32, (int64_t)(uint32_t)raw[i]);
            break;
        case FREYA_TYPE_U64:
            args[i] = freya_value_u64((uint64_t)raw[i]);
            break;
        case FREYA_TYPE_BOOL:
            args[i] = freya_value_bool(raw[i] != 0);
            break;
        case FREYA_TYPE_CHAR:
            args[i] = freya_value_char((uint32_t)raw[i]);
            break;
        case FREYA_TYPE_STRING: {
            const char *text = (const char *)(uintptr_t)raw[i];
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
                return 0;
            }
            args[i] = freya_value_string(text, strlen(text));
            break;
        }
        case FREYA_TYPE_PTR:
            args[i] = freya_value_ptr((void *)(uintptr_t)raw[i]);
            break;
        default:
            args[i] = freya_value_int(raw[i]);
            break;
        }
    }
    diags_before = slot->vm->diags->items.count;
    result = freya_vm_call_closure_sync(
        slot->vm, slot->closure, args, slot->type->params.count,
        slot->span);
    for (i = 0; i < slot->type->params.count; i++) {
        freya_value_release(args[i]);
    }
    if (slot->vm->failed) {
        if (!slot->has_error) {
            slot->has_error = 1;
            snprintf(slot->error, sizeof slot->error,
                     "FFI callback failed");
            if (slot->vm->diags->items.count > diags_before) {
                FreyaDiag *diag = (FreyaDiag *)freya_vec_get(
                    &slot->vm->diags->items,
                    slot->vm->diags->items.count - 1);
                snprintf(slot->error, sizeof slot->error, "%s",
                         diag->message);
                slot->vm->diags->items.count = diags_before;
            }
        }
        slot->vm->failed = 0;
        freya_value_release(result);
        return 0;
    }
    switch (slot->type->return_type->kind) {
    case FREYA_TYPE_VOID:
        freya_value_release(result);
        return 0;
    case FREYA_TYPE_I32: {
        int32_t value = (int32_t)result.int_value;
        freya_value_release(result);
        return value;
    }
    case FREYA_TYPE_U32: {
        uint32_t value = (uint32_t)result.int_value;
        freya_value_release(result);
        return (int64_t)value;
    }
    case FREYA_TYPE_U64: {
        uint64_t value = result.uint_value;
        freya_value_release(result);
        return (int64_t)value;
    }
    case FREYA_TYPE_BOOL: {
        int value = result.bool_value;
        freya_value_release(result);
        return value;
    }
    case FREYA_TYPE_CHAR: {
        uint32_t value = (uint32_t)result.int_value;
        freya_value_release(result);
        return (int64_t)value;
    }
    case FREYA_TYPE_STRING: {
        /* The buffer lives in the slot until the extern call
           ends or the callback returns another string. */
        free(slot->string_result);
        slot->string_result =
            (char *)freya_xrealloc(NULL, result.string->length + 1);
        memcpy(slot->string_result, result.string->data,
               result.string->length + 1);
        freya_value_release(result);
        return (int64_t)(uintptr_t)slot->string_result;
    }
    case FREYA_TYPE_PTR: {
        void *value = freya_value_as_ptr(result);
        freya_value_release(result);
        return (int64_t)(uintptr_t)value;
    }
    default: {
        int64_t value = result.int_value;
        freya_value_release(result);
        return value;
    }
    }
}

#define FREYA_CALLBACK_TRAMPOLINE(n)                                   \
    static int64_t callback_trampoline_##n(                            \
        int64_t a0, int64_t a1, int64_t a2, int64_t a3, int64_t a4,    \
        int64_t a5) {                                                 \
        return callback_invoke(n, a0, a1, a2, a3, a4, a5);             \
    }

FREYA_CALLBACK_TRAMPOLINE(0)
FREYA_CALLBACK_TRAMPOLINE(1)
FREYA_CALLBACK_TRAMPOLINE(2)
FREYA_CALLBACK_TRAMPOLINE(3)
FREYA_CALLBACK_TRAMPOLINE(4)
FREYA_CALLBACK_TRAMPOLINE(5)
FREYA_CALLBACK_TRAMPOLINE(6)
FREYA_CALLBACK_TRAMPOLINE(7)
FREYA_CALLBACK_TRAMPOLINE(8)
FREYA_CALLBACK_TRAMPOLINE(9)
FREYA_CALLBACK_TRAMPOLINE(10)
FREYA_CALLBACK_TRAMPOLINE(11)
FREYA_CALLBACK_TRAMPOLINE(12)
FREYA_CALLBACK_TRAMPOLINE(13)
FREYA_CALLBACK_TRAMPOLINE(14)
FREYA_CALLBACK_TRAMPOLINE(15)
FREYA_CALLBACK_TRAMPOLINE(16)
FREYA_CALLBACK_TRAMPOLINE(17)
FREYA_CALLBACK_TRAMPOLINE(18)
FREYA_CALLBACK_TRAMPOLINE(19)
FREYA_CALLBACK_TRAMPOLINE(20)
FREYA_CALLBACK_TRAMPOLINE(21)
FREYA_CALLBACK_TRAMPOLINE(22)
FREYA_CALLBACK_TRAMPOLINE(23)
FREYA_CALLBACK_TRAMPOLINE(24)
FREYA_CALLBACK_TRAMPOLINE(25)
FREYA_CALLBACK_TRAMPOLINE(26)
FREYA_CALLBACK_TRAMPOLINE(27)
FREYA_CALLBACK_TRAMPOLINE(28)
FREYA_CALLBACK_TRAMPOLINE(29)
FREYA_CALLBACK_TRAMPOLINE(30)
FREYA_CALLBACK_TRAMPOLINE(31)

typedef int64_t (*CallbackTrampoline)(int64_t, int64_t, int64_t,
                                      int64_t, int64_t, int64_t);

static CallbackTrampoline callback_trampolines[FREYA_FFI_CALLBACK_SLOTS] = {
    callback_trampoline_0,  callback_trampoline_1,
    callback_trampoline_2,  callback_trampoline_3,
    callback_trampoline_4,  callback_trampoline_5,
    callback_trampoline_6,  callback_trampoline_7,
    callback_trampoline_8,  callback_trampoline_9,
    callback_trampoline_10, callback_trampoline_11,
    callback_trampoline_12, callback_trampoline_13,
    callback_trampoline_14, callback_trampoline_15,
    callback_trampoline_16, callback_trampoline_17,
    callback_trampoline_18, callback_trampoline_19,
    callback_trampoline_20, callback_trampoline_21,
    callback_trampoline_22, callback_trampoline_23,
    callback_trampoline_24, callback_trampoline_25,
    callback_trampoline_26, callback_trampoline_27,
    callback_trampoline_28, callback_trampoline_29,
    callback_trampoline_30, callback_trampoline_31};

void freya_vm_call_extern(FreyaVm *vm, size_t index, size_t argc,
                          FreyaSpan span) {
    const FreyaCompiledFunction *function = &vm->program->functions[index];
    const FreyaFunction *decl = function->decl;
    FreyaValue args[12];
    FreyaFfiSlot slots[12];
    FreyaFfiSlot result;
    char pattern[13];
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
    memset(slots, 0, sizeof slots);
    memset(&result, 0, sizeof result);

    if (!freya_vm_has_capability(vm, FREYA_CAP_FFI, span,
                                 "FFI extern call")) {
        failed = 1;
    }
    handle = failed ? NULL
                    : ffi_open_library(vm, decl->extern_library, span);
    address = handle == NULL
                  ? NULL
                  : ffi_lookup(vm, handle, decl->extern_library,
                               decl->extern_symbol, span);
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
        case FREYA_TYPE_INT:
            pattern[i] = 'I';
            slots[i].i = args[i].int_value;
            break;
        case FREYA_TYPE_I32:
            pattern[i] = 'I';
            slots[i].i = (int32_t)args[i].int_value;
            break;
        case FREYA_TYPE_U32:
            pattern[i] = 'I';
            slots[i].i = (int64_t)(uint32_t)args[i].int_value;
            break;
        case FREYA_TYPE_U64:
            pattern[i] = 'I';
            slots[i].i = (int64_t)args[i].uint_value;
            break;
        case FREYA_TYPE_BOOL:
            pattern[i] = 'I';
            slots[i].i = args[i].bool_value ? 1 : 0;
            break;
        case FREYA_TYPE_CHAR:
            pattern[i] = 'I';
            slots[i].i = (int64_t)(uint32_t)args[i].int_value;
            break;
        case FREYA_TYPE_FLOAT:
            pattern[i] = 'D';
            slots[i].d = args[i].float_value;
            break;
        case FREYA_TYPE_F32: {
            float value = (float)args[i].float_value;
            pattern[i] = 'D';
            slots[i].d = 0;
            memcpy(&slots[i].f, &value, sizeof value);
            break;
        }
        case FREYA_TYPE_STRING:
            pattern[i] = 'I';
            if (memchr(args[i].string->data, '\0',
                       args[i].string->length) != NULL) {
                freya_vm_runtime_error(
                    vm, span,
                    "FFI: string argument contains a NUL byte and "
                    "cannot cross as a C string");
                failed = 1;
            } else {
                slots[i].i = (int64_t)(uintptr_t)args[i].string->data;
            }
            break;
        case FREYA_TYPE_PTR:
            pattern[i] = 'I';
            slots[i].i =
                (int64_t)(uintptr_t)freya_value_as_ptr(args[i]);
            break;
        case FREYA_TYPE_FUNCTION: {
            size_t slot_index;
            pattern[i] = 'I';
            for (slot_index = 0; slot_index < FREYA_FFI_CALLBACK_SLOTS;
                 slot_index++) {
                if (!callback_slots[slot_index].in_use) {
                    break;
                }
            }
            if (slot_index == FREYA_FFI_CALLBACK_SLOTS) {
                freya_vm_runtime_error(
                    vm, span,
                    "FFI: too many nested callbacks in flight");
                failed = 1;
                break;
            }
            callback_slots[slot_index].vm = vm;
            callback_slots[slot_index].closure =
                freya_value_retain(args[i]);
            callback_slots[slot_index].type = param->type;
            callback_slots[slot_index].span = span;
            callback_slots[slot_index].in_use = 1;
            callback_slots[slot_index].has_error = 0;
            callback_slots[slot_index].string_result = NULL;
            callback_slots_used[callback_count++] = slot_index;
            slots[i].i =
                (int64_t)(uintptr_t)callback_trampolines[slot_index];
            break;
        }
        default:
            freya_vm_runtime_error(vm, span,
                                   "FFI: unsupported parameter type");
            failed = 1;
            break;
        }
    }
    pattern[argc] = '\0';
    switch (decl->return_type->kind) {
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_F32:
        return_class = 'D';
        break;
    case FREYA_TYPE_VOID:
        return_class = 'V';
        break;
    default:
        return_class = 'I';
        break;
    }

    if (!failed &&
        !ffi_dispatch(address, pattern, argc,
                      (int)decl->params.count,
                      decl->is_extern_variadic, return_class, slots,
                      &result)) {
        freya_vm_runtime_error(vm, span,
                               "FFI: unsupported signature pattern");
        failed = 1;
    }

    for (i = 0; i < callback_count; i++) {
        CallbackSlot *slot = &callback_slots[callback_slots_used[i]];
        if (!failed && slot->has_error) {
            char message[512];
            snprintf(message, sizeof message, "%s", slot->error);
            freya_vm_runtime_error(vm, span, message);
            failed = 1;
        }
        freya_value_release(slot->closure);
        free(slot->string_result);
        slot->string_result = NULL;
        slot->vm = NULL;
        slot->in_use = 0;
    }
    for (i = 0; i < argc; i++) {
        freya_value_release(args[i]);
    }
    if (failed) {
        freya_vm_push(vm, freya_value_void());
        return;
    }
    switch (decl->return_type->kind) {
    case FREYA_TYPE_VOID:
        freya_vm_push(vm, freya_value_void());
        break;
    case FREYA_TYPE_INT:
        freya_vm_push(vm, freya_value_int(result.i));
        break;
    case FREYA_TYPE_I32:
        freya_vm_push(vm, freya_value_sized_int(FREYA_TYPE_I32, (int32_t)result.i));
        break;
    case FREYA_TYPE_U32:
        freya_vm_push(vm, freya_value_sized_int(FREYA_TYPE_U32, (int64_t)(uint32_t)result.i));
        break;
    case FREYA_TYPE_U64:
        freya_vm_push(vm, freya_value_u64((uint64_t)result.i));
        break;
    case FREYA_TYPE_BOOL:
        freya_vm_push(vm, freya_value_bool(result.i != 0));
        break;
    case FREYA_TYPE_CHAR:
        freya_vm_push(vm, freya_value_char((uint32_t)result.i));
        break;
    case FREYA_TYPE_FLOAT:
        freya_vm_push(vm, freya_value_float(result.d));
        break;
    case FREYA_TYPE_F32:
        freya_vm_push(vm, freya_value_f32(result.f));
        break;
    case FREYA_TYPE_STRING: {
        const char *text = (const char *)(uintptr_t)result.i;
        if (text == NULL) {
            freya_vm_runtime_error(
                vm, span, "FFI: C function returned a null string");
            freya_vm_push(vm, freya_value_void());
        } else {
            freya_vm_push(vm,
                          freya_value_string(text, strlen(text)));
        }
        break;
    }
    case FREYA_TYPE_PTR:
        freya_vm_push(vm,
                      freya_value_ptr((void *)(uintptr_t)result.i));
        break;
    default:
        freya_vm_push(vm, freya_value_void());
        break;
    }
}

void freya_vm_call_host(FreyaVm *vm, size_t index, size_t argc,
                        FreyaSpan span) {
    const FreyaCompiledFunction *function = &vm->program->functions[index];
    const FreyaFunction *decl = function->decl;
    FreyaValue args[16];
    FreyaValue result = freya_value_void();
    char error[512];
    size_t i;
    int failed;
    for (i = 0; i < argc && i < 16; i++) {
        args[i] = vm->stack[vm->stack_count - argc + i];
    }
    vm->stack_count -= argc;
    error[0] = '\0';
    if (decl->host_index >= vm->options.host_function_count ||
        vm->options.host_functions[decl->host_index].callback == NULL) {
        freya_vm_runtime_error(vm, span,
                               "host function is not registered");
        failed = 1;
    } else {
        const FreyaHostFunction *host =
            &vm->options.host_functions[decl->host_index];
        /* Callback contract: 0 is success, nonzero with a
           message in error is a runtime error. */
        failed = host->callback(host->userdata, args, argc, &result,
                                error, sizeof error);
    }
    for (i = 0; i < argc && i < 16; i++) {
        freya_value_release(args[i]);
    }
    if (failed) {
        freya_value_release(result);
        freya_vm_runtime_error(
            vm, span,
            error[0] != '\0' ? error : "host function failed");
        freya_vm_push(vm, freya_value_void());
        return;
    }
    freya_vm_push(vm, result);
}

/* std.ffi_* pointer primitives. Every operation except null
   and is_null is an unsafe-boundary operation: the checker
   requires an unsafe expression and the capability sandbox
   can disable the whole surface. Null dereference and absurd
   allocation sizes are runtime errors, never crashes; a wild
   non-null pointer remains the program's responsibility. */
FreyaValue freya_vm_ffi_primitive(FreyaVm *vm, FreyaStdFn fn,
                                  FreyaValue *args, FreyaSpan span) {
    switch (fn) {
    case FREYA_STD_FFI_NULL:
        return freya_value_ptr(NULL);
    case FREYA_STD_FFI_IS_NULL:
        return freya_value_bool(freya_value_as_ptr(args[0]) == NULL);
    default:
        break;
    }
    if (!freya_vm_has_capability(vm, FREYA_CAP_FFI, span,
                                 "FFI pointer operation")) {
        return freya_value_void();
    }
    switch (fn) {
    case FREYA_STD_FFI_ALLOC: {
        int64_t size = args[0].int_value;
        void *memory;
        if (size <= 0 || size > (int64_t)256 * 1024 * 1024) {
            freya_vm_runtime_error(
                vm, span,
                "std.ffi_alloc size must be between 1 and "
                "268435456 bytes");
            return freya_value_void();
        }
        memory = malloc((size_t)size);
        if (memory == NULL) {
            freya_vm_runtime_error(vm, span,
                                   "std.ffi_alloc out of memory");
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
            freya_vm_runtime_error(vm, span,
                                   "std.ffi_ptr_add on a null pointer");
            return freya_value_void();
        }
        return freya_value_ptr(base + args[1].int_value);
    }
    case FREYA_STD_FFI_READ_INT: {
        int64_t value;
        if (freya_value_as_ptr(args[0]) == NULL) {
            freya_vm_runtime_error(vm, span,
                                   "std.ffi_read_int on a null pointer");
            return freya_value_void();
        }
        memcpy(&value, freya_value_as_ptr(args[0]), sizeof value);
        return freya_value_int(value);
    }
    case FREYA_STD_FFI_WRITE_INT: {
        int64_t value = args[1].int_value;
        if (freya_value_as_ptr(args[0]) == NULL) {
            freya_vm_runtime_error(
                vm, span, "std.ffi_write_int on a null pointer");
            return freya_value_void();
        }
        memcpy(freya_value_as_ptr(args[0]), &value, sizeof value);
        return freya_value_void();
    }
    case FREYA_STD_FFI_READ_FLOAT: {
        double value;
        if (freya_value_as_ptr(args[0]) == NULL) {
            freya_vm_runtime_error(
                vm, span, "std.ffi_read_float on a null pointer");
            return freya_value_void();
        }
        memcpy(&value, freya_value_as_ptr(args[0]), sizeof value);
        return freya_value_float(value);
    }
    case FREYA_STD_FFI_WRITE_FLOAT: {
        double value = args[1].float_value;
        if (freya_value_as_ptr(args[0]) == NULL) {
            freya_vm_runtime_error(
                vm, span, "std.ffi_write_float on a null pointer");
            return freya_value_void();
        }
        memcpy(freya_value_as_ptr(args[0]), &value, sizeof value);
        return freya_value_void();
    }
    case FREYA_STD_FFI_READ_BYTE: {
        unsigned char value;
        if (freya_value_as_ptr(args[0]) == NULL) {
            freya_vm_runtime_error(
                vm, span, "std.ffi_read_byte on a null pointer");
            return freya_value_void();
        }
        memcpy(&value, freya_value_as_ptr(args[0]), sizeof value);
        return freya_value_int(value);
    }
    case FREYA_STD_FFI_WRITE_BYTE: {
        unsigned char value = (unsigned char)args[1].int_value;
        if (freya_value_as_ptr(args[0]) == NULL) {
            freya_vm_runtime_error(
                vm, span, "std.ffi_write_byte on a null pointer");
            return freya_value_void();
        }
        memcpy(freya_value_as_ptr(args[0]), &value, sizeof value);
        return freya_value_void();
    }
    default:
        freya_vm_runtime_error(vm, span, "unknown FFI primitive");
        return freya_value_void();
    }
}
