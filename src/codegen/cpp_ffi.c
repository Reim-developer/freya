#include "codegen/internal.h"

/* FFI emission: extern wrappers with lazy symbol loading and callback
   trampoline bridges. */

static char *c_type(Codegen *gen, FreyaIrType *type) {
    switch (type->kind) {
    case FREYA_TYPE_VOID:
        return freya_arena_strdup(gen->arena, "void");
    case FREYA_TYPE_INT:
        return freya_arena_strdup(gen->arena, "std::int64_t");
    case FREYA_TYPE_I32:
        return freya_arena_strdup(gen->arena, "std::int32_t");
    case FREYA_TYPE_U32:
        return freya_arena_strdup(gen->arena, "std::uint32_t");
    case FREYA_TYPE_U64:
        return freya_arena_strdup(gen->arena, "std::uint64_t");
    case FREYA_TYPE_FLOAT:
        return freya_arena_strdup(gen->arena, "double");
    case FREYA_TYPE_F32:
        return freya_arena_strdup(gen->arena, "float");
    case FREYA_TYPE_BOOL:
        return freya_arena_strdup(gen->arena, "bool");
    case FREYA_TYPE_CHAR:
        return freya_arena_strdup(gen->arena, "std::uint32_t");
    case FREYA_TYPE_STRING:
        return freya_arena_strdup(gen->arena, "const char*");
    case FREYA_TYPE_PTR:
        return freya_arena_strdup(gen->arena, "void*");
    case FREYA_TYPE_STRUCT:
        return cpp_type(gen, type);
    case FREYA_TYPE_FUNCTION: {
        CppBuf buf;
        size_t i;
        char *result;
        cpp_buf_init(&buf);
        cpp_buf_printf(&buf, "%s (*)(", c_type(gen, type->return_type));
        for (i = 0; i < type->params.count; i++) {
            if (i > 0) cpp_buf_puts(&buf, ", ");
            cpp_buf_puts(&buf, c_type(gen, *(FreyaIrType **)freya_vec_get(
                                               &type->params, i)));
        }
        cpp_buf_puts(&buf, ")");
        result = freya_arena_strndup(gen->arena, buf.data, buf.length);
        cpp_buf_free(&buf);
        return result;
    }
    default: {
        char name[256];
        freya_ir_type_name(type, name, sizeof name);
        cpp_error(gen, type->span,
                  "C++ code generation does not support the FFI "
                  "type '%s'",
                  name);
        return freya_arena_strdup(gen->arena, "void*");
    }
    }
}

/* Converts a C value expression to the Freya type. */
static char *c_to_freya(Codegen *gen, FreyaIrType *type,
                        const char *value, FreyaSpan span) {
    switch (type->kind) {
    case FREYA_TYPE_STRING:
        return cpp_format(gen, "frt::ffi_string(%s, %s)", value,
                          cpp_span(gen, span));
    case FREYA_TYPE_CHAR:
        return cpp_format(gen, "char32_t(%s)", value);
    case FREYA_TYPE_VOID:
        return freya_arena_strdup(gen->arena, value);
    default:
        return cpp_format(gen, "%s(%s)", cpp_type(gen, type), value);
    }
}

static char *c_default(Codegen *gen, FreyaIrType *type) {
    switch (type->kind) {
    case FREYA_TYPE_STRING:
    case FREYA_TYPE_PTR:
        return freya_arena_strdup(gen->arena, "nullptr");
    case FREYA_TYPE_BOOL:
        return freya_arena_strdup(gen->arena, "false");
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_F32:
        return freya_arena_strdup(gen->arena, "0.0");
    case FREYA_TYPE_STRUCT:
        return cpp_format(gen, "%s{}", cpp_type(gen, type));
    default:
        return freya_arena_strdup(gen->arena, "0");
    }
}

/* Calls the Freya closure and converts its result to the C
   return type. A string result is parked in the bridge
   thread_local so the borrowed const char* stays valid until
   the next callback on this thread. */
static void emit_callback_call(Codegen *gen, FreyaIrType *fn_type,
                               const char *callee,
                               const char *call_args) {
    switch (fn_type->return_type->kind) {
    case FREYA_TYPE_VOID:
        cpp_line(gen, "%s(%s);", callee, call_args);
        cpp_line(gen, "return;");
        break;
    case FREYA_TYPE_STRING:
        cpp_line(gen, "string_result = %s(%s);", callee, call_args);
        cpp_line(gen, "return string_result.c_str();");
        break;
    default:
        cpp_line(gen, "return %s(%s(%s));",
                 c_type(gen, fn_type->return_type), callee,
                 call_args);
        break;
    }
}

void cpp_emit_callback_bridges(Codegen *gen) {
    size_t n;
    for (n = 0; n < gen->callback_types.count; n++) {
        FreyaIrType *fn_type = gen->callback_types.items[n];
        size_t i;
        CppBuf c_params;
        CppBuf call_args;
        cpp_buf_init(&c_params);
        cpp_buf_init(&call_args);
        for (i = 0; i < fn_type->params.count; i++) {
            FreyaIrType *param =
                *(FreyaIrType **)freya_vec_get(&fn_type->params, i);
            if (i > 0) {
                cpp_buf_puts(&c_params, ", ");
                cpp_buf_puts(&call_args, ", ");
            }
            cpp_buf_printf(&c_params, "%s a%zu", c_type(gen, param),
                           i);
            cpp_buf_puts(&call_args,
                         c_to_freya(gen, param,
                                    cpp_format(gen, "a%zu", i),
                                    fn_type->span));
        }
        cpp_block_begin(gen, "struct CallbackBridge_%zu {", n);
        cpp_line(gen, "using Fn = %s;", cpp_type(gen, fn_type));
        cpp_line(gen, "static inline thread_local Fn* current = "
                      "nullptr;");
        cpp_line(gen, "static inline thread_local "
                      "std::exception_ptr* error = nullptr;");
        cpp_line(gen, "static inline thread_local std::string "
                      "string_result;");
        cpp_block_begin(gen, "static %s trampoline(%s) {",
                 c_type(gen, fn_type->return_type), c_params.data);
        cpp_block_begin(gen, "try {");
        emit_callback_call(gen, fn_type, "(*current)",
                           call_args.data);
        cpp_block_reopen(gen, "} catch (...) {");
        cpp_block_begin(gen, "if (error != nullptr && !*error) {");
        cpp_line(gen, "*error = std::current_exception();");
        cpp_block_end(gen);
        if (fn_type->return_type->kind != FREYA_TYPE_VOID) {
            cpp_line(gen, "return %s;",
                     c_default(gen, fn_type->return_type));
        }
        cpp_block_end(gen);
        cpp_block_end(gen);
        cpp_line(gen, "static inline std::array<frt::Shared<"
                      "frt::Callback<Fn>::State>, 32> slots;");
        cpp_line(gen, "static inline std::mutex mutex;");
        cpp_line(gen, "template <int Slot>");
        cpp_block_begin(gen, "static %s slot_trampoline(%s) {",
                 c_type(gen, fn_type->return_type), c_params.data);
        cpp_line(gen, "auto state = slots[Slot];");
        cpp_block_begin(gen, "if (state == nullptr || state->released) {");
        if (fn_type->return_type->kind == FREYA_TYPE_VOID) {
            cpp_line(gen, "return;");
        } else {
            cpp_line(gen, "return %s;",
                     c_default(gen, fn_type->return_type));
        }
        cpp_block_end(gen);
        cpp_block_begin(gen, "try {");
        emit_callback_call(gen, fn_type, "state->fn",
                           call_args.data);
        cpp_block_reopen(gen, "} catch (...) {");
        if (fn_type->return_type->kind != FREYA_TYPE_VOID) {
            cpp_line(gen, "return %s;",
                     c_default(gen, fn_type->return_type));
        }
        cpp_block_end(gen);
        cpp_block_end(gen);
        cpp_block_begin(gen, "static frt::Callback<Fn> make(Fn fn, "
                      "frt::Span span) {");
        cpp_block_begin(gen, "static void* table[32] = {");
        for (i = 0; i < 32; i++) {
            cpp_line(gen,
                     "reinterpret_cast<void*>(&slot_trampoline<%zu>),",
                     i);
        }
        cpp_block_end_with(gen, "};");
        cpp_line(gen, "std::lock_guard<std::mutex> lock(mutex);");
        cpp_block_begin(gen, "for (int slot = 0; slot < 32; slot++) {");
        cpp_block_begin(gen, "if (slots[slot] == nullptr) {");
        cpp_line(gen, "auto state = frt::make_shared_node<"
                      "frt::Callback<Fn>::State>();");
        cpp_line(gen, "state->fn = std::move(fn);");
        cpp_line(gen, "state->pointer = table[slot];");
        cpp_line(gen, "state->slot = slot;");
        cpp_block_begin(gen, "state->on_release = [slot]() {");
        cpp_line(gen, "std::lock_guard<std::mutex> inner(mutex);");
        cpp_line(gen, "slots[slot].reset();");
        cpp_block_end_with(gen, "};");
        cpp_line(gen, "slots[slot] = state;");
        cpp_line(gen, "return frt::Callback<Fn>(state);");
        cpp_block_end(gen);
        cpp_block_end(gen);
        cpp_line(gen, "frt::fail(span, \"FFI: too many callbacks "
                      "in flight\");");
        cpp_block_end(gen);
        cpp_block_end_with(gen, "};");
        cpp_buf_free(&c_params);
        cpp_buf_free(&call_args);
    }
}

void cpp_emit_extern_wrapper(Codegen *gen, int index) {
    FreyaIrFunction *function = cpp_function_at(gen, index);
    size_t i;
    CppBuf params;
    CppBuf c_params;
    CppBuf call_args;
    const char *saved_file = gen->current_file;
    gen->current_file = function->file;
    cpp_buf_init(&params);
    cpp_buf_init(&c_params);
    cpp_buf_init(&call_args);
    for (i = 0; i < function->params.count; i++) {
        FreyaIrParam *param =
            (FreyaIrParam *)freya_vec_get(&function->params, i);
        if (i > 0) {
            cpp_buf_puts(&params, ", ");
            cpp_buf_puts(&c_params, ", ");
            cpp_buf_puts(&call_args, ", ");
        }
        cpp_buf_printf(&params, "%s a%zu", cpp_type(gen, param->type),
                       i);
        cpp_buf_puts(&c_params, c_type(gen, param->type));
        if (param->type->kind == FREYA_TYPE_STRING) {
            cpp_buf_printf(&call_args, "c_a%zu", i);
        } else if (param->type->kind == FREYA_TYPE_FUNCTION) {
            int bridge = cpp_type_list_index(&gen->callback_types,
                                             param->type);
            cpp_buf_printf(&call_args,
                           "&CallbackBridge_%d::trampoline", bridge);
        } else if (param->type->kind == FREYA_TYPE_CHAR) {
            cpp_buf_printf(&call_args, "std::uint32_t(a%zu)", i);
        } else {
            cpp_buf_printf(&call_args, "%s(a%zu)",
                           c_type(gen, param->type), i);
        }
    }
    if (function->is_extern_variadic) {
        cpp_line(gen, "template <typename... Rest>");
        cpp_line(gen, "%s fn_%d(%s%sRest... rest) { // %s",
                 cpp_type(gen, function->return_type), index,
                 params.data,
                 function->params.count > 0 ? ", " : "",
                 function->name);
    } else {
        cpp_line(gen, "%s fn_%d(%s) { // %s",
                 cpp_type(gen, function->return_type), index,
                 params.data, function->name);
    }
    gen->indent++;
    cpp_line(gen, "frt::DepthGuard depth_guard(%s);",
             cpp_span(gen, function->span));
    cpp_line(gen,
             "static void* symbol = frt::ffi_symbol(%s, %s, %s);",
             cpp_escape_string(gen, function->extern_library,
                               strlen(function->extern_library)),
             cpp_escape_string(gen, function->extern_symbol,
                               strlen(function->extern_symbol)),
             cpp_span(gen, function->span));
    cpp_line(gen, "using FnPtr = %s (*)(%s%s);",
             c_type(gen, function->return_type), c_params.data,
             function->is_extern_variadic
                 ? (function->params.count > 0 ? ", ..." : "...")
                 : "");
    cpp_line(gen, "auto* fn = reinterpret_cast<FnPtr>(symbol);");
    for (i = 0; i < function->params.count; i++) {
        FreyaIrParam *param =
            (FreyaIrParam *)freya_vec_get(&function->params, i);
        if (param->type->kind == FREYA_TYPE_STRING) {
            cpp_line(gen, "const char* c_a%zu = frt::ffi_cstring("
                          "a%zu, %s);",
                     i, i, cpp_span(gen, function->span));
        }
        if (param->type->kind == FREYA_TYPE_FUNCTION) {
            int bridge = cpp_type_list_index(&gen->callback_types,
                                             param->type);
            cpp_line(gen, "std::exception_ptr callback_error_%zu;", i);
            cpp_line(gen,
                     "auto* saved_current_%zu = "
                     "CallbackBridge_%d::current;",
                     i, bridge);
            cpp_line(gen,
                     "auto* saved_error_%zu = "
                     "CallbackBridge_%d::error;",
                     i, bridge);
            cpp_line(gen, "CallbackBridge_%d::current = &a%zu;",
                     bridge, i);
            cpp_line(gen,
                     "CallbackBridge_%d::error = "
                     "&callback_error_%zu;",
                     bridge, i);
        }
    }
    if (function->return_type->kind == FREYA_TYPE_VOID) {
        cpp_line(gen, "fn(%s%s%s);", call_args.data,
                 function->is_extern_variadic
                     ? (function->params.count > 0 ? ", rest..."
                                                   : "rest...")
                     : "",
                 "");
    } else {
        cpp_line(gen, "auto result = fn(%s%s);", call_args.data,
                 function->is_extern_variadic
                     ? (function->params.count > 0 ? ", rest..."
                                                   : "rest...")
                     : "");
    }
    for (i = 0; i < function->params.count; i++) {
        FreyaIrParam *param =
            (FreyaIrParam *)freya_vec_get(&function->params, i);
        if (param->type->kind == FREYA_TYPE_FUNCTION) {
            int bridge = cpp_type_list_index(&gen->callback_types,
                                             param->type);
            cpp_line(gen, "CallbackBridge_%d::current = "
                          "saved_current_%zu;",
                     bridge, i);
            cpp_line(gen, "CallbackBridge_%d::error = "
                          "saved_error_%zu;",
                     bridge, i);
            cpp_block_begin(gen, "if (callback_error_%zu) {", i);
            cpp_line(gen,
                     "std::rethrow_exception(callback_error_%zu);",
                     i);
            cpp_block_end(gen);
        }
    }
    if (function->return_type->kind != FREYA_TYPE_VOID) {
        cpp_line(gen, "return %s;",
                 c_to_freya(gen, function->return_type, "result",
                            function->span));
    }
    cpp_block_end(gen);
    cpp_buf_free(&params);
    cpp_buf_free(&c_params);
    cpp_buf_free(&call_args);
    gen->current_file = saved_file;
}

/* ----------------------------------------------------------------
   Generated helpers, demanded per concrete type: structural
   equality and display for assertions, hash/eq for map and set
   keys, deep copy for thread boundaries, and JSON reflection
   conversion. Declared before function bodies, defined after.
   ---------------------------------------------------------------- */

