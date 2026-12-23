#include "codegen/internal.h"

/* FFI emission: extern wrappers with lazy symbol loading and
   callback trampoline bridges. A closure argument and a
   persistent Callback<F> handle both fill an extern Function
   parameter: the wrapper takes a variant of the two, a closure
   gets a temporary trampoline slot for the call, and a handle
   contributes its own slot pointer so C may keep it. */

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
        cpp_error(gen, type->span, FREYA_DIAG_CODEGEN_UNSUPPORTED,
                  "C++ code generation does not support the FFI "
                  "type '%s'",
                  name);
        return freya_arena_strdup(gen->arena, "void*");
    }
    }
}

/* Converts a C value expression to the Freya type. In a
   callback trampoline a null string is the callback error,
   reported at the extern call span the state carries. */
static char *c_to_freya(Codegen *gen, FreyaIrType *type,
                        const char *value, const char *span,
                        int in_callback) {
    switch (type->kind) {
    case FREYA_TYPE_STRING:
        return cpp_format(gen, "frt::%s(%s, %s)",
                          in_callback ? "ffi_callback_string"
                                      : "ffi_string",
                          value, span);
    case FREYA_TYPE_CHAR:
        return cpp_format(gen, "char32_t(%s)", value);
    case FREYA_TYPE_VOID:
    case FREYA_TYPE_PTR:
    case FREYA_TYPE_STRUCT:
        return freya_arena_strdup(gen->arena, value);
    default:
        return cpp_format(gen, "static_cast<%s>(%s)",
                          cpp_type(gen, type), value);
    }
}

/* Converts a Freya value expression to the C type. String and
   callback parameters are prepared by the wrapper instead. */
static char *freya_to_c(Codegen *gen, FreyaIrType *type,
                        const char *value) {
    switch (type->kind) {
    case FREYA_TYPE_PTR:
    case FREYA_TYPE_STRUCT:
        return freya_arena_strdup(gen->arena, value);
    default:
        return cpp_format(gen, "static_cast<%s>(%s)",
                          c_type(gen, type), value);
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
                               const char *call_args) {
    switch (fn_type->return_type->kind) {
    case FREYA_TYPE_VOID:
        cpp_expr_stmtf(gen, "fn(%s)", call_args);
        cpp_return(gen, NULL);
        break;
    case FREYA_TYPE_STRING:
        cpp_assignf(gen, "string_result", "fn(%s)", call_args);
        cpp_return(gen, "string_result.c_str()");
        break;
    case FREYA_TYPE_PTR:
        cpp_returnf(gen, "fn(%s)", call_args);
        break;
    default:
        cpp_returnf(gen, "static_cast<%s>(fn(%s))",
                    c_type(gen, fn_type->return_type), call_args);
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
                                    "call_span", 1));
        }
        cpp_block_begin(gen, "struct CallbackBridge_%zu {", n);
        cpp_assign(gen, "using Fn", cpp_type(gen, fn_type));
        cpp_expr_stmt(gen, "static inline thread_local std::string string_result");
        cpp_expr_stmt(gen, "static inline std::array<frt::Shared<frt::Callback<Fn>::State>, 32> slots");
        cpp_expr_stmt(gen, "static inline std::mutex mutex");
        cpp_line(gen, "template <int Slot>");
        cpp_block_begin(gen, "static %s slot_trampoline(%s) {",
                 c_type(gen, fn_type->return_type), c_params.data);
        cpp_expr_stmt(gen, "frt::Shared<frt::Callback<Fn>::State> state");
        cpp_block_begin(gen, "{");
        cpp_expr_stmt(gen, "std::lock_guard<std::mutex> lock(mutex)");
        cpp_assign(gen, "state", "slots[Slot]");
        cpp_block_end(gen);
        cpp_block_begin(gen, "if (state == nullptr || state->released.load()) {");
        if (fn_type->return_type->kind == FREYA_TYPE_VOID) {
            cpp_return(gen, NULL);
        } else {
            cpp_return(gen, c_default(gen, fn_type->return_type));
        }
        cpp_block_end(gen);
        cpp_expr_stmt(gen, "Fn fn");
        cpp_expr_stmt(gen, "std::exception_ptr* error = nullptr");
        cpp_expr_stmt(gen, "frt::Span call_span{}");
        cpp_expr_stmt(gen, "std::thread::id owner{}");
        cpp_block_begin(gen, "{");
        cpp_expr_stmt(gen, "std::lock_guard<std::mutex> lock(state->mutex)");
        cpp_assign(gen, "fn", "state->fn");
        cpp_assign(gen, "error", "state->error");
        cpp_assign(gen, "call_span", "state->call_span");
        cpp_assign(gen, "owner", "state->owner");
        cpp_block_end(gen);
        cpp_block_begin(gen, "if (owner != std::this_thread::get_id() || !fn) {");
        cpp_block_begin(gen, "if (error != nullptr && !*error) {");
        cpp_assign(gen, "*error",
                   "std::make_exception_ptr(frt::Error(\"E1006\", \"FFI callback invoked on a thread other than its owning VM thread\", call_span))");
        cpp_block_end(gen);
        if (fn_type->return_type->kind == FREYA_TYPE_VOID) {
            cpp_return(gen, NULL);
        } else {
            cpp_return(gen, c_default(gen, fn_type->return_type));
        }
        cpp_block_end(gen);
        cpp_expr_stmt(gen, "frt::MutatorScope mutator_scope");
        cpp_block_begin(gen, "try {");
        emit_callback_call(gen, fn_type, call_args.data);
        cpp_block_reopen(gen, "} catch (...) {");
        cpp_block_begin(gen, "if (error != nullptr && !*error) {");
        cpp_assign(gen, "*error", "std::current_exception()");
        cpp_block_end(gen);
        if (fn_type->return_type->kind != FREYA_TYPE_VOID) {
            cpp_return(gen, c_default(gen, fn_type->return_type));
        }
        cpp_block_end(gen);
        cpp_block_end(gen);
        cpp_block_begin(gen, "static frt::Callback<Fn> make_common(Fn fn, "
                      "frt::Span span, std::exception_ptr* error, "
                      "const char* limit_message) {");
        cpp_block_begin(gen, "static void* table[32] = {");
        for (i = 0; i < 32; i++) {
            cpp_line(gen,
                     "reinterpret_cast<void*>(&slot_trampoline<%zu>),",
                     i);
        }
        cpp_block_end_with(gen, "};");
        cpp_block_begin(gen, "if (!frt::callback_budget_acquire()) {");
        cpp_expr_stmt(gen, "frt::fail(span, \"E1008\", limit_message)");
        cpp_block_end(gen);
        cpp_expr_stmt(gen, "std::lock_guard<std::mutex> lock(mutex)");
        cpp_block_begin(gen, "for (int slot = 0; slot < 32; slot++) {");
        cpp_block_begin(gen, "if (slots[slot] == nullptr) {");
        cpp_expr_stmt(gen, "auto state = frt::make_shared_node<frt::Callback<Fn>::State>()");
        cpp_assign(gen, "state->fn", "std::move(fn)");
        cpp_assign(gen, "state->pointer", "table[slot]");
        cpp_assign(gen, "state->slot", "slot");
        cpp_assign(gen, "state->owner", "std::this_thread::get_id()");
        cpp_assign(gen, "state->error", "error");
        cpp_assign(gen, "state->call_span", "span");
        cpp_block_begin(gen, "state->on_release = [slot]() {");
        cpp_expr_stmt(gen, "std::lock_guard<std::mutex> inner(mutex)");
        cpp_expr_stmt(gen, "slots[slot].reset()");
        cpp_expr_stmt(gen, "frt::callback_budget_release()");
        cpp_block_end_with(gen, "};");
        cpp_assign(gen, "slots[slot]", "state");
        cpp_return(gen, "frt::Callback<Fn>(state)");
        cpp_block_end(gen);
        cpp_block_end(gen);
        cpp_expr_stmt(gen, "frt::callback_budget_release()");
        cpp_expr_stmt(gen, "frt::fail(span, \"E1006\", limit_message)");
        cpp_block_end(gen);
        cpp_block_begin(gen, "static frt::Callback<Fn> make(Fn fn, "
                      "frt::Span span) {");
        cpp_return(gen, "make_common(std::move(fn), span, nullptr, \"FFI: too many callbacks in flight\")");
        cpp_block_end(gen);
        /* A temporary callback for one extern call; the guard
           releases its slot on every wrapper exit path. */
        cpp_block_begin(gen, "struct Temporary {");
        cpp_expr_stmt(gen, "frt::Callback<Fn> handle");
        cpp_expr_stmt(gen, "Temporary() = default");
        cpp_expr_stmt(gen, "explicit Temporary(frt::Callback<Fn> h) : handle(std::move(h)) {}");
        cpp_expr_stmt(gen, "Temporary(const Temporary&) = delete");
        cpp_expr_stmt(gen, "Temporary& operator=(const Temporary&) = delete");
        cpp_expr_stmt(gen, "Temporary(Temporary&& other) noexcept : handle(std::move(other.handle)) { other.handle.state.reset(); }");
        cpp_block_begin(gen, "Temporary& operator=(Temporary&& other) noexcept {");
        cpp_block_begin(gen, "if (this != &other) {");
        cpp_expr_stmt(gen, "handle.release()");
        cpp_assign(gen, "handle", "std::move(other.handle)");
        cpp_expr_stmt(gen, "other.handle.state.reset()");
        cpp_block_end(gen);
        cpp_return(gen, "*this");
        cpp_block_end(gen);
        cpp_expr_stmt(gen, "~Temporary() { handle.release(); }");
        cpp_block_end_with(gen, "};");
        cpp_block_begin(gen, "static Temporary make_temporary(Fn fn, "
                      "frt::Span span, std::exception_ptr* error) {");
        cpp_return(gen, "Temporary{make_common(std::move(fn), span, error, \"FFI: too many nested callbacks in flight\")}");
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
        if (param->type->kind == FREYA_TYPE_FUNCTION) {
            cpp_buf_printf(
                &params,
                "std::variant<%s, frt::Callback<%s>> a%zu",
                cpp_type(gen, param->type),
                cpp_type(gen, param->type), i);
            cpp_buf_printf(&call_args, "c_a%zu", i);
        } else {
            cpp_buf_printf(&params, "%s a%zu",
                           cpp_type(gen, param->type), i);
            if (param->type->kind == FREYA_TYPE_STRING) {
                cpp_buf_printf(&call_args, "c_a%zu", i);
            } else {
                cpp_buf_puts(
                    &call_args,
                    freya_to_c(gen, param->type,
                               cpp_format(gen, "a%zu", i)));
            }
        }
        cpp_buf_puts(&c_params, c_type(gen, param->type));
    }
    if (function->is_extern_variadic) {
        cpp_line(gen, "template <typename... Rest>");
        cpp_line(gen, "%s fn_%d(frt::Span span%s%s, Rest... rest) { // %s",
                 cpp_type(gen, function->return_type), index,
                 function->params.count > 0 ? ", " : "",
                 params.data, function->name);
    } else {
        cpp_line(gen, "%s fn_%d(frt::Span span%s%s) { // %s",
                 cpp_type(gen, function->return_type), index,
                 function->params.count > 0 ? ", " : "",
                 params.data, function->name);
    }
    gen->indent++;
    cpp_expr_stmt(gen, "frt::DepthGuard depth_guard(span)");
    cpp_expr_stmtf(gen, "static void* symbol = frt::ffi_symbol(%s, %s, span)", cpp_escape_string(gen, function->extern_library,
                               strlen(function->extern_library)), cpp_escape_string(gen, function->extern_symbol,
                               strlen(function->extern_symbol)));
    cpp_assignf(gen, "using FnPtr", "%s (*)(%s%s)", c_type(gen, function->return_type), c_params.data, function->is_extern_variadic
                 ? (function->params.count > 0 ? ", ..." : "...")
                 : "");
    cpp_expr_stmt(gen, "auto* fn = reinterpret_cast<FnPtr>(symbol)");
    for (i = 0; i < function->params.count; i++) {
        FreyaIrParam *param =
            (FreyaIrParam *)freya_vec_get(&function->params, i);
        if (param->type->kind == FREYA_TYPE_STRING) {
            cpp_expr_stmtf(gen, "const char* c_a%zu = frt::ffi_cstring(a%zu, span)", i, i);
        }
    }
    for (i = 0; i < function->params.count; i++) {
        FreyaIrParam *param =
            (FreyaIrParam *)freya_vec_get(&function->params, i);
        if (param->type->kind == FREYA_TYPE_FUNCTION) {
            int bridge = cpp_type_list_index(&gen->callback_types,
                                             param->type);
            char *fn_type = cpp_type(gen, param->type);
            cpp_expr_stmtf(gen, "std::exception_ptr callback_error_%zu", i);
            cpp_expr_stmtf(gen, "CallbackBridge_%d::Temporary temporary_%zu", bridge, i);
            cpp_expr_stmtf(gen, "auto c_a%zu = static_cast<%s>(nullptr)", i, c_type(gen, param->type));
            cpp_block_begin(gen, "if (std::holds_alternative<frt::Callback<%s>>(a%zu)) {", fn_type, i);
            cpp_expr_stmtf(gen, "auto& handle_%zu = std::get<frt::Callback<%s>>(a%zu)", i, fn_type, i);
            cpp_block_begin(gen, "if (handle_%zu.is_released()) {", i);
            cpp_expr_stmt(gen, "frt::fail(span, \"E1006\", \"FFI: callback handle was released\")");
            cpp_block_end(gen);
            cpp_assignf(gen, cpp_format(gen, "c_a%zu", i),
                        "reinterpret_cast<%s>(handle_%zu.ptr(span))",
                        c_type(gen, param->type), i);
            cpp_block_reopen(gen, "} else {");
            cpp_assignf(gen, cpp_format(gen, "temporary_%zu", i),
                        "CallbackBridge_%d::make_temporary(std::get<%s>(a%zu), span, &callback_error_%zu)",
                        bridge, fn_type, i, i);
            cpp_assignf(gen, cpp_format(gen, "c_a%zu", i),
                        "reinterpret_cast<%s>(temporary_%zu.handle.ptr(span))",
                        c_type(gen, param->type), i);
            cpp_block_end(gen);
        }
    }
    cpp_expr_stmt(gen, "frt::SafeRegion safe_region");
    if (function->return_type->kind == FREYA_TYPE_VOID) {
        cpp_expr_stmtf(gen, "fn(%s%s%s)", call_args.data,
                       function->is_extern_variadic
                           ? (function->params.count > 0
                                  ? ", rest..."
                                  : "rest...")
                           : "",
                       "");
    } else {
        cpp_expr_stmtf(gen, "auto result = fn(%s%s)", call_args.data,
                       function->is_extern_variadic
                           ? (function->params.count > 0
                                  ? ", rest..."
                                  : "rest...")
                           : "");
    }
    /* A temporary callback failure propagates as the extern
       call's error at the call span, matching the VM: the
       inner message survives, an exit inside the callback
       becomes the generic callback failure. Every temporary
       slot is released before the first failure throws. */
    cpp_expr_stmt(gen, "std::exception_ptr callback_failure");
    for (i = 0; i < function->params.count; i++) {
        FreyaIrParam *param =
            (FreyaIrParam *)freya_vec_get(&function->params, i);
        if (param->type->kind == FREYA_TYPE_FUNCTION) {
            cpp_expr_stmtf(gen, "temporary_%zu.handle.release()", i);
            cpp_block_begin(gen, "if (!callback_failure && callback_error_%zu) {", i);
            cpp_assignf(gen, "callback_failure",
                        "callback_error_%zu", i);
            cpp_block_end(gen);
        }
    }
    cpp_block_begin(gen, "if (callback_failure) {");
    cpp_block_begin(gen, "try {");
    cpp_expr_stmt(gen, "std::rethrow_exception(callback_failure)");
    cpp_block_reopen(gen, "} catch (const frt::Error& error) {");
    cpp_expr_stmt(gen, "frt::fail(span, \"E1006\", error.message)");
    cpp_block_reopen(gen, "} catch (...) {");
    cpp_expr_stmt(gen, "frt::fail(span, \"E1006\", \"FFI callback failed\")");
    cpp_block_end(gen);
    cpp_block_end(gen);
    if (function->return_type->kind != FREYA_TYPE_VOID) {
        cpp_return(gen, c_to_freya(gen, function->return_type,
                                   "result", "span", 0));
    }
    cpp_block_end(gen);
    cpp_buf_free(&params);
    cpp_buf_free(&c_params);
    cpp_buf_free(&call_args);
    gen->current_file = saved_file;
}
