#include "freya/freya.h"

#include <stdlib.h>
#include <string.h>

#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/core.h"
#include "freya/jit.h"
#include "freya/loader.h"
#include "freya/parser.h"
#include "freya/value.h"
#include "freya/vm.h"

/* Embedding implementation. See freya/freya.h for the contract.
 *
 * Native registrations become is_host function declarations
 * appended to the loaded program before checking, so Freya
 * calls them by name with full type checking; the VM dispatches
 * to the host table built here. The memory-cap handler longjmps
 * to the call boundary and poisons the VM: the heap may be
 * mid-update when the cap fires, so no further call is safe. */

typedef struct {
    char *name;
    FreyaEmbedKind *param_kinds;
    size_t param_count;
    FreyaEmbedKind return_kind;
    FreyaEmbedNative callback;
    void *userdata;
} NativeRegistration;

struct FreyaEmbedVm {
    FreyaEmbedConfig config;
    int has_config;
    NativeRegistration *natives;
    size_t native_count;
    size_t native_capacity;
    FreyaArena *arena;
    FreyaCompiledProgram *compiled;
    char *source_name;
    char *source_text; /* retained for eval */
    char error[1024];
    char *result_string;
    int poisoned;
};

static char *duplicate_text(const char *text) {
    size_t length = strlen(text) + 1;
    char *copy = (char *)malloc(length);
    if (copy == NULL) {
        exit(1); /* allocation failure, as elsewhere */
    }
    memcpy(copy, text, length);
    return copy;
}

static FreyaEmbedStatus set_error(FreyaEmbedVm *vm,
                                  const char *message) {
    snprintf(vm->error, sizeof vm->error, "%s", message);
    return FREYA_EMBED_ERROR;
}

static FreyaEmbedStatus set_diag_error(FreyaEmbedVm *vm,
                                       FreyaDiagList *diags,
                                       const char *fallback) {
    if (diags->items.count > 0) {
        FreyaDiag *diag = (FreyaDiag *)freya_vec_get(
            &diags->items, diags->items.count - 1);
        if (diag->file != NULL) {
            snprintf(vm->error, sizeof vm->error, "%s:%zu:%zu: %s",
                     diag->file, diag->span.line, diag->span.column,
                     diag->message);
        } else {
            snprintf(vm->error, sizeof vm->error, "%zu:%zu: %s",
                     diag->span.line, diag->span.column,
                     diag->message);
        }
    } else {
        snprintf(vm->error, sizeof vm->error, "%s", fallback);
    }
    return FREYA_EMBED_ERROR;
}

FreyaEmbedVm *freya_embed_create(const FreyaEmbedConfig *config) {
    FreyaEmbedVm *vm = (FreyaEmbedVm *)calloc(1, sizeof *vm);
    if (vm == NULL) {
        return NULL;
    }
    if (config != NULL) {
        vm->config = *config;
        vm->has_config = 1;
    } else {
        vm->config.capabilities = FREYA_EMBED_CAP_ALL;
        vm->config.jit_enabled = 1;
    }
    return vm;
}

void freya_embed_destroy(FreyaEmbedVm *vm) {
    size_t i;
    if (vm == NULL) {
        return;
    }
    if (vm->compiled != NULL) {
        freya_compiled_program_free(vm->compiled);
    }
    if (vm->arena != NULL) {
        freya_arena_free(vm->arena);
    }
    for (i = 0; i < vm->native_count; i++) {
        free(vm->natives[i].name);
        free(vm->natives[i].param_kinds);
    }
    free(vm->natives);
    free(vm->source_name);
    free(vm->source_text);
    free(vm->result_string);
    free(vm);
}

const char *freya_embed_last_error(const FreyaEmbedVm *vm) {
    return vm == NULL ? "" : vm->error;
}

FreyaEmbedStatus freya_embed_register_native(
    FreyaEmbedVm *vm, const char *name,
    const FreyaEmbedKind *param_kinds, size_t param_count,
    FreyaEmbedKind return_kind, FreyaEmbedNative callback,
    void *userdata) {
    NativeRegistration *registration;
    size_t i;
    if (vm == NULL || name == NULL || callback == NULL ||
        param_count > 16) {
        return FREYA_EMBED_ERROR;
    }
    if (vm->compiled != NULL) {
        return set_error(vm, "register native functions before "
                             "loading source");
    }
    for (i = 0; i < vm->native_count; i++) {
        if (strcmp(vm->natives[i].name, name) == 0) {
            return set_error(vm, "native function name is already "
                                 "registered");
        }
    }
    if (vm->native_count == vm->native_capacity) {
        vm->native_capacity =
            vm->native_capacity == 0 ? 8 : vm->native_capacity * 2;
        vm->natives = (NativeRegistration *)realloc(
            vm->natives, vm->native_capacity * sizeof *vm->natives);
        if (vm->natives == NULL) {
            exit(1);
        }
    }
    registration = &vm->natives[vm->native_count++];
    registration->name = duplicate_text(name);
    registration->param_count = param_count;
    registration->param_kinds = NULL;
    if (param_count > 0) {
        registration->param_kinds = (FreyaEmbedKind *)malloc(
            param_count * sizeof *registration->param_kinds);
        if (registration->param_kinds == NULL) {
            exit(1);
        }
        memcpy(registration->param_kinds, param_kinds,
               param_count * sizeof *registration->param_kinds);
    }
    registration->return_kind = return_kind;
    registration->callback = callback;
    registration->userdata = userdata;
    return FREYA_EMBED_OK;
}

static FreyaTypeKind embed_kind_to_type(FreyaEmbedKind kind) {
    switch (kind) {
    case FREYA_EMBED_INT:
        return FREYA_TYPE_INT;
    case FREYA_EMBED_FLOAT:
        return FREYA_TYPE_FLOAT;
    case FREYA_EMBED_BOOL:
        return FREYA_TYPE_BOOL;
    case FREYA_EMBED_STRING:
        return FREYA_TYPE_STRING;
    default:
        return FREYA_TYPE_VOID;
    }
}

static FreyaType *make_type(FreyaArena *arena, FreyaEmbedKind kind) {
    FreyaType *type =
        (FreyaType *)freya_arena_alloc(arena, sizeof *type);
    memset(type, 0, sizeof *type);
    type->kind = embed_kind_to_type(kind);
    type->span = freya_span_make(0, 0, 1, 1);
    freya_vec_init(&type->type_args, sizeof(FreyaType *));
    freya_vec_init(&type->params, sizeof(FreyaType *));
    return type;
}

/* Appends one is_host declaration per registration. */
static void synthesize_host_decls(FreyaEmbedVm *vm,
                                  FreyaArena *arena,
                                  FreyaProgram *program) {
    size_t i;
    size_t j;
    for (i = 0; i < vm->native_count; i++) {
        NativeRegistration *registration = &vm->natives[i];
        FreyaFunction function;
        memset(&function, 0, sizeof function);
        function.name = registration->name;
        function.span = freya_span_make(0, 0, 1, 1);
        function.is_pub = 1;
        function.is_host = 1;
        function.host_index = i;
        function.has_body = 0;
        function.return_type =
            make_type(arena, registration->return_kind);
        freya_vec_init(&function.type_params,
                       sizeof(FreyaTypeParam));
        freya_vec_init(&function.params, sizeof(FreyaParam));
        freya_vec_init(&function.captures, sizeof(FreyaCapture));
        freya_vec_init(&function.body, sizeof(FreyaStmt *));
        for (j = 0; j < registration->param_count; j++) {
            FreyaParam param;
            char name_buffer[32];
            memset(&param, 0, sizeof param);
            snprintf(name_buffer, sizeof name_buffer, "arg%zu", j);
            param.name = freya_arena_strdup(arena, name_buffer);
            param.span = function.span;
            param.type =
                make_type(arena, registration->param_kinds[j]);
            FREYA_VEC_PUSH(arena, &function.params, FreyaParam,
                           param);
        }
        FREYA_VEC_PUSH(arena, &program->functions, FreyaFunction,
                       function);
    }
}

/* Host callback trampoline: converts borrowed FreyaValues to
   embed values and the result back. The registration travels
   as userdata. */
static int host_trampoline(void *userdata, const FreyaValue *args,
                           size_t argc, FreyaValue *result,
                           char *error, size_t error_capacity) {
    NativeRegistration *registration =
        (NativeRegistration *)userdata;
    FreyaEmbedValue embed_args[16];
    FreyaEmbedValue embed_result = freya_embed_void();
    size_t i;
    int status;
    for (i = 0; i < argc && i < 16; i++) {
        embed_args[i] = freya_embed_void();
        switch (args[i].kind) {
        case FREYA_TYPE_INT:
            embed_args[i] = freya_embed_int(args[i].int_value);
            break;
        case FREYA_TYPE_FLOAT:
            embed_args[i] = freya_embed_float(args[i].float_value);
            break;
        case FREYA_TYPE_BOOL:
            embed_args[i] = freya_embed_bool(args[i].bool_value);
            break;
        case FREYA_TYPE_STRING:
            embed_args[i] =
                freya_embed_string(args[i].string->data);
            break;
        default:
            break;
        }
    }
    status = registration->callback(registration->userdata,
                                    embed_args, argc,
                                    &embed_result, error,
                                    error_capacity);
    if (status != 0) {
        return status;
    }
    switch (registration->return_kind) {
    case FREYA_EMBED_INT:
        *result = freya_value_int(embed_result.int_value);
        break;
    case FREYA_EMBED_FLOAT:
        *result = freya_value_float(embed_result.float_value);
        break;
    case FREYA_EMBED_BOOL:
        *result = freya_value_bool(embed_result.bool_value);
        break;
    case FREYA_EMBED_STRING:
        *result = freya_value_string(
            embed_result.string_value == NULL
                ? ""
                : embed_result.string_value,
            embed_result.string_value == NULL
                ? 0
                : strlen(embed_result.string_value));
        break;
    default:
        *result = freya_value_void();
        break;
    }
    return 0;
}

static FreyaVmOptions embed_vm_options(FreyaEmbedVm *vm,
                                       FreyaHostFunction *host_table) {
    FreyaVmOptions options;
    size_t i;
    memset(&options, 0, sizeof options);
    options.jit_enabled = vm->config.jit_enabled;
    options.jit_threshold = 32;
    options.jit = vm->config.jit_enabled ? freya_jit_interface()
                                         : NULL;
    options.instruction_budget = vm->config.instruction_budget;
    options.memory_cap = vm->config.memory_cap;
    /* The VM treats a zero mask as all capabilities; the
       embedding mask is explicit, so a sentinel bit keeps an
       empty mask empty. */
    options.capabilities = vm->config.capabilities | (1u << 31);
    for (i = 0; i < vm->native_count; i++) {
        host_table[i].name = vm->natives[i].name;
        host_table[i].callback = host_trampoline;
        host_table[i].userdata = &vm->natives[i];
    }
    options.host_functions = host_table;
    options.host_function_count = vm->native_count;
    return options;
}

/* Runs one compiled function under the sandbox. A memory-cap
   breach is recovered inside freya_vm_call_function, which
   unwinds and finishes the VM; here it poisons the embed VM
   and reports as an error value. */
static FreyaEmbedStatus run_function(FreyaEmbedVm *vm,
                                     size_t function_index,
                                     FreyaValue *args, size_t argc,
                                     FreyaValue *result_out,
                                     int *exit_code_out) {
    FreyaHostFunction *host_table = NULL;
    FreyaVmOptions options;
    FreyaDiagList diags;
    FreyaValue result = freya_value_void();
    int status;
    size_t i;
    if (vm->poisoned) {
        for (i = 0; i < argc; i++) {
            freya_value_release(args[i]);
        }
        return set_error(vm, "VM was poisoned by a memory-cap "
                             "breach; destroy and recreate it");
    }
    if (vm->native_count > 0) {
        host_table = (FreyaHostFunction *)malloc(
            vm->native_count * sizeof *host_table);
        if (host_table == NULL) {
            exit(1);
        }
    }
    options = embed_vm_options(vm, host_table);
    {
        jmp_buf cap_jump;
        int cap_exceeded = 0;
        options.memory_cap_jump = &cap_jump;
        options.memory_cap_exceeded = &cap_exceeded;
        freya_diag_init(&diags);
        status = freya_vm_call_function(
            vm->arena, vm->compiled, &diags,
            vm->config.output == NULL ? stdout : vm->config.output,
            options, function_index, args, argc, &result);
        free(host_table);
        if (cap_exceeded) {
            vm->poisoned = 1;
            return set_error(vm, "memory cap exceeded; VM "
                                 "poisoned, destroy and "
                                 "recreate it");
        }
    }
    if (status == 0) {
        *result_out = result;
        return FREYA_EMBED_OK;
    }
    freya_value_release(result);
    if (diags.items.count == 0) {
        /* No diagnostic means std.exit carried the status. */
        if (exit_code_out != NULL) {
            *exit_code_out = status;
        }
        return FREYA_EMBED_EXITED;
    }
    return set_diag_error(vm, &diags, "runtime error");
}

static FreyaEmbedStatus load_common(FreyaEmbedVm *vm,
                                    const char *name,
                                    const char *source,
                                    int require_main,
                                    FreyaCompiledProgram **compiled_out,
                                    FreyaArena **arena_out) {
    FreyaArena *arena = freya_arena_new();
    FreyaProgram program;
    FreyaDiagList diags;
    FreyaCheckOptions check_options;
    FreyaCompileOptions compile_options;
    FreyaCompiledProgram *compiled;
    int status;
    freya_diag_init(&diags);
    status = freya_load_program_source(arena, name, source,
                                       strlen(source), &program,
                                       &diags);
    if (status != 0) {
        FreyaEmbedStatus result =
            set_diag_error(vm, &diags, "could not load program");
        freya_arena_free(arena);
        return result;
    }
    synthesize_host_decls(vm, arena, &program);
    memset(&check_options, 0, sizeof check_options);
    check_options.require_main = require_main;
    if (!freya_check_with_options(arena, &program, &diags,
                                  check_options)) {
        FreyaEmbedStatus result =
            set_diag_error(vm, &diags, "type check failed");
        freya_arena_free(arena);
        return result;
    }
    memset(&compile_options, 0, sizeof compile_options);
    compiled = freya_compile_with_options(arena, &program, &diags,
                                          compile_options);
    if (compiled == NULL) {
        FreyaEmbedStatus result =
            set_diag_error(vm, &diags, "compilation failed");
        freya_arena_free(arena);
        return result;
    }
    *compiled_out = compiled;
    *arena_out = arena;
    return FREYA_EMBED_OK;
}

FreyaEmbedStatus freya_embed_load_source(FreyaEmbedVm *vm,
                                         const char *name,
                                         const char *source) {
    FreyaCompiledProgram *compiled = NULL;
    FreyaArena *arena = NULL;
    FreyaEmbedStatus status;
    if (vm == NULL || name == NULL || source == NULL) {
        return FREYA_EMBED_ERROR;
    }
    if (vm->poisoned) {
        return set_error(vm, "VM was poisoned by a memory-cap "
                             "breach; destroy and recreate it");
    }
    status = load_common(vm, name, source, 0, &compiled, &arena);
    if (status != FREYA_EMBED_OK) {
        return status;
    }
    if (vm->compiled != NULL) {
        freya_compiled_program_free(vm->compiled);
    }
    if (vm->arena != NULL) {
        freya_arena_free(vm->arena);
    }
    vm->compiled = compiled;
    vm->arena = arena;
    free(vm->source_name);
    free(vm->source_text);
    vm->source_name = duplicate_text(name);
    vm->source_text = duplicate_text(source);
    vm->error[0] = '\0';
    return FREYA_EMBED_OK;
}

FreyaEmbedStatus freya_embed_load_file(FreyaEmbedVm *vm,
                                       const char *path) {
    FILE *file;
    char *source;
    size_t length = 0;
    size_t capacity = 8192;
    FreyaEmbedStatus status;
    if (vm == NULL || path == NULL) {
        return FREYA_EMBED_ERROR;
    }
    file = fopen(path, "rb");
    if (file == NULL) {
        return set_error(vm, "could not open file");
    }
    source = (char *)malloc(capacity);
    if (source == NULL) {
        fclose(file);
        exit(1);
    }
    for (;;) {
        size_t got;
        if (length + 1 >= capacity) {
            capacity *= 2;
            source = (char *)realloc(source, capacity);
            if (source == NULL) {
                fclose(file);
                exit(1);
            }
        }
        got = fread(source + length, 1, capacity - length - 1, file);
        length += got;
        if (got == 0) {
            break;
        }
    }
    fclose(file);
    source[length] = '\0';
    status = freya_embed_load_source(vm, path, source);
    free(source);
    return status;
}

static int find_function(FreyaEmbedVm *vm, const char *name,
                         size_t *index_out) {
    size_t i;
    for (i = 0; i < vm->compiled->function_count; i++) {
        const FreyaCompiledFunction *function =
            &vm->compiled->functions[i];
        if (function->name != NULL &&
            strcmp(function->name, name) == 0 &&
            function->capture_count == 0) {
            *index_out = i;
            return 1;
        }
    }
    return 0;
}

static FreyaEmbedStatus convert_result(FreyaEmbedVm *vm,
                                       FreyaValue value,
                                       FreyaEmbedValue *result_out) {
    FreyaEmbedValue result = freya_embed_void();
    switch (value.kind) {
    case FREYA_TYPE_VOID:
        break;
    case FREYA_TYPE_INT:
        result = freya_embed_int(value.int_value);
        break;
    case FREYA_TYPE_FLOAT:
        result = freya_embed_float(value.float_value);
        break;
    case FREYA_TYPE_BOOL:
        result = freya_embed_bool(value.bool_value);
        break;
    case FREYA_TYPE_STRING:
        free(vm->result_string);
        vm->result_string =
            (char *)malloc(value.string->length + 1);
        if (vm->result_string == NULL) {
            exit(1);
        }
        memcpy(vm->result_string, value.string->data,
               value.string->length + 1);
        result = freya_embed_string(vm->result_string);
        break;
    default:
        freya_value_release(value);
        return set_error(vm, "result is not a scalar embed value "
                             "(void, int, float, bool, string)");
    }
    freya_value_release(value);
    if (result_out != NULL) {
        *result_out = result;
    }
    return FREYA_EMBED_OK;
}

FreyaEmbedStatus freya_embed_call(FreyaEmbedVm *vm, const char *name,
                                  const FreyaEmbedValue *args,
                                  size_t argc,
                                  FreyaEmbedValue *result_out,
                                  int *exit_code_out) {
    size_t index;
    const FreyaCompiledFunction *function;
    FreyaValue values[16];
    FreyaValue result;
    FreyaEmbedStatus status;
    size_t i;
    if (vm == NULL || name == NULL || vm->compiled == NULL) {
        if (vm != NULL) {
            set_error(vm, "no program loaded");
        }
        return FREYA_EMBED_ERROR;
    }
    if (!find_function(vm, name, &index)) {
        char message[256];
        snprintf(message, sizeof message, "no function '%s'", name);
        return set_error(vm, message);
    }
    function = &vm->compiled->functions[index];
    if (function->is_async || function->is_generator ||
        function->is_extern || function->is_host) {
        return set_error(vm, "function is async, a generator, "
                             "extern, or native; call a plain "
                             "Freya function (block_on inside "
                             "Freya for async)");
    }
    if (argc != function->arity || argc > 16) {
        return set_error(vm, "argument count does not match the "
                             "function");
    }
    for (i = 0; i < argc; i++) {
        FreyaTypeKind want = function->param_kinds[i];
        FreyaEmbedKind got = args[i].kind;
        int matches =
            (want == FREYA_TYPE_INT && got == FREYA_EMBED_INT) ||
            (want == FREYA_TYPE_FLOAT && got == FREYA_EMBED_FLOAT) ||
            (want == FREYA_TYPE_BOOL && got == FREYA_EMBED_BOOL) ||
            (want == FREYA_TYPE_STRING && got == FREYA_EMBED_STRING);
        if (!matches) {
            size_t j;
            for (j = 0; j < i; j++) {
                freya_value_release(values[j]);
            }
            return set_error(vm, "argument kind does not match "
                                 "the parameter type");
        }
        switch (got) {
        case FREYA_EMBED_INT:
            values[i] = freya_value_int(args[i].int_value);
            break;
        case FREYA_EMBED_FLOAT:
            values[i] = freya_value_float(args[i].float_value);
            break;
        case FREYA_EMBED_BOOL:
            values[i] = freya_value_bool(args[i].bool_value);
            break;
        case FREYA_EMBED_STRING:
            values[i] = freya_value_string(
                args[i].string_value == NULL
                    ? ""
                    : args[i].string_value,
                args[i].string_value == NULL
                    ? 0
                    : strlen(args[i].string_value));
            break;
        default:
            values[i] = freya_value_void();
            break;
        }
    }
    status = run_function(vm, index, values, argc, &result,
                          exit_code_out);
    if (status != FREYA_EMBED_OK) {
        return status;
    }
    return convert_result(vm, result, result_out);
}

FreyaEmbedStatus freya_embed_run_main(FreyaEmbedVm *vm,
                                      int *exit_code_out) {
    FreyaValue result;
    FreyaEmbedStatus status;
    if (vm == NULL || vm->compiled == NULL) {
        if (vm != NULL) {
            set_error(vm, "no program loaded");
        }
        return FREYA_EMBED_ERROR;
    }
    if (vm->compiled->main_index < 0) {
        return set_error(vm, "program has no main function");
    }
    status = run_function(vm, (size_t)vm->compiled->main_index,
                          NULL, 0, &result, exit_code_out);
    if (status != FREYA_EMBED_OK) {
        return status;
    }
    if (result.kind == FREYA_TYPE_INT && exit_code_out != NULL) {
        *exit_code_out = (int)result.int_value;
    }
    freya_value_release(result);
    return FREYA_EMBED_OK;
}

FreyaEmbedStatus freya_embed_eval(FreyaEmbedVm *vm,
                                  const char *expression,
                                  FreyaEmbedValue *result_out,
                                  int *exit_code_out) {
    static const char *const type_names[5] = {"int", "float",
                                              "bool", "string",
                                              "void"};
    size_t attempt;
    if (vm == NULL || expression == NULL) {
        return FREYA_EMBED_ERROR;
    }
    if (vm->poisoned) {
        return set_error(vm, "VM was poisoned by a memory-cap "
                             "breach; destroy and recreate it");
    }
    for (attempt = 0; attempt < 5; attempt++) {
        size_t capacity = (vm->source_text == NULL
                               ? 0
                               : strlen(vm->source_text)) +
                          strlen(expression) + 256;
        char *source = (char *)malloc(capacity);
        FreyaCompiledProgram *compiled = NULL;
        FreyaArena *arena = NULL;
        FreyaEmbedStatus status;
        if (source == NULL) {
            exit(1);
        }
        snprintf(source, capacity,
                 "%s\nfunction __freya_embed_eval() -> %s:\n"
                 "\treturn %s\nend\n",
                 vm->source_text == NULL ? "" : vm->source_text,
                 type_names[attempt], expression);
        if (attempt == 4) {
            /* void: the expression is a statement. */
            snprintf(source, capacity,
                     "%s\nfunction __freya_embed_eval() -> void:\n"
                     "\t%s\nend\n",
                     vm->source_text == NULL ? ""
                                             : vm->source_text,
                     expression);
        }
        status = load_common(
            vm,
            vm->source_name == NULL ? "<eval>" : vm->source_name,
            source, 0, &compiled, &arena);
        free(source);
        if (status != FREYA_EMBED_OK) {
            continue;
        }
        {
            FreyaCompiledProgram *saved_compiled = vm->compiled;
            FreyaArena *saved_arena = vm->arena;
            size_t index;
            FreyaValue result;
            vm->compiled = compiled;
            vm->arena = arena;
            if (!find_function(vm, "__freya_embed_eval", &index)) {
                vm->compiled = saved_compiled;
                vm->arena = saved_arena;
                freya_compiled_program_free(compiled);
                freya_arena_free(arena);
                return set_error(vm, "eval wrapper missing");
            }
            status = run_function(vm, index, NULL, 0, &result,
                                  exit_code_out);
            vm->compiled = saved_compiled;
            vm->arena = saved_arena;
            freya_compiled_program_free(compiled);
            freya_arena_free(arena);
            if (status != FREYA_EMBED_OK) {
                return status;
            }
            return convert_result(vm, result, result_out);
        }
    }
    return set_error(vm, "expression does not check as int, "
                         "float, bool, string, or void");
}
