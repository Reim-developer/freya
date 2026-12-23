#include "checker/internal.h"
#include "freya/c_layout.h"

/* Declaration and whole-program checking: signatures, struct
   cycles, extern layout, and the freya_check entry points. */
static int struct_cycle(FreyaChecker *checker, const FreyaStructDecl *decl,
                        FreyaVec *stack);

/* By-value containment through struct fields and tuple elements.
   Arrays, enums (heap payload), and function values break the
   chain: their storage is not inline. */
static int type_contains_struct(FreyaChecker *checker, const FreyaType *type,
                                FreyaVec *stack) {
    size_t i;
    if (type == NULL) {
        return 0;
    }
    if (type->kind == FREYA_TYPE_TUPLE) {
        for (i = 0; i < type->params.count; i++) {
            if (type_contains_struct(
                    checker,
                    *(FreyaType *const *)freya_vec_get(&type->params, i),
                    stack)) {
                return 1;
            }
        }
        return 0;
    }
    if (type->kind == FREYA_TYPE_STRUCT) {
        const FreyaStructDecl *inner =
            freya_checker_find_struct(checker, type->struct_name);
        return inner != NULL && struct_cycle(checker, inner, stack);
    }
    return 0;
}

/* Detects struct types that contain themselves by value. */
static int struct_cycle(FreyaChecker *checker, const FreyaStructDecl *decl,
                        FreyaVec *stack) {
    size_t i;
    for (i = 0; i < stack->count; i++) {
        if (*(const FreyaStructDecl **)freya_vec_get(stack, i) == decl) {
            return 1;
        }
    }
    FREYA_VEC_PUSH(checker->arena, stack, const FreyaStructDecl *, decl);
    for (i = 0; i < decl->fields.count; i++) {
        const FreyaStructField *field =
            (const FreyaStructField *)freya_vec_get(&decl->fields, i);
        if (type_contains_struct(checker, field->type, stack)) {
            stack->count--;
            return 1;
        }
    }
    stack->count--;
    return 0;
}

static void validate_type_params(FreyaChecker *checker, const FreyaVec *params,
                                 const char *owner) {
    size_t i;
    size_t j;
    for (i = 0; i < params->count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(params, i);
        if (param->span.length == 0) {
            /* Synthetic builtin declaration (Option, Pair, builtin
               traits): its parameter names never shadow user code. */
            continue;
        }
        if (freya_checker_is_builtin_name(param->name) ||
            strcmp(param->name, "Function") == 0 ||
            strcmp(param->name, "void") == 0 ||
            strcmp(param->name, "bool") == 0 ||
            strcmp(param->name, "string") == 0 ||
            strcmp(param->name, "char") == 0) {
            freya_checker_diag(checker, param->span, FREYA_DIAG_NAME_DUPLICATE,
                 "type parameter '%s' in %s shadows a builtin type",
                 param->name, owner);
        }
        if (freya_checker_find_struct(checker, param->name) != NULL) {
            freya_checker_diag(checker, param->span, FREYA_DIAG_NAME_DUPLICATE,
                 "type parameter '%s' in %s shadows a struct type",
                 param->name, owner);
        }
        if (freya_checker_find_enum(checker, param->name) != NULL) {
            freya_checker_diag(checker, param->span, FREYA_DIAG_NAME_DUPLICATE,
                 "type parameter '%s' in %s shadows an enum type",
                 param->name, owner);
        }
        if (freya_checker_find_trait(checker, param->name) != NULL) {
            freya_checker_diag(checker, param->span, FREYA_DIAG_NAME_DUPLICATE,
                 "type parameter '%s' in %s shadows a trait",
                 param->name, owner);
        }
        for (j = 0; j < i; j++) {
            const FreyaTypeParam *other =
                (const FreyaTypeParam *)freya_vec_get(params, j);
            if (strcmp(param->name, other->name) == 0) {
                freya_checker_diag(checker, param->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "type parameter '%s' is declared twice in %s",
                     param->name, owner);
            }
        }
    }
}


/* C ABI mapping for extern signatures. Scalars map to the C
   types of the same width (int is int64_t, float is double,
   bool is _Bool, char is uint32_t), string is a borrowed
   NUL-terminated const char*, ptr is void*, and a callback
   Function type is a C function pointer whose parameters
   and result are integer-class, string, or ptr
   (floating-point callback arguments have no portable
   trampoline and are rejected). */

static const FreyaStructDecl *checker_struct_lookup(
    const void *context, const char *name) {
    return freya_checker_find_struct((const FreyaChecker *)context,
                                     name);
}

/* A repr(c) struct of at most 16 bytes passes by value. */
static int extern_struct_ok(FreyaChecker *checker,
                            const FreyaType *type) {
    const FreyaStructDecl *decl;
    size_t size;
    if (type == NULL || type->kind != FREYA_TYPE_STRUCT ||
        type->type_args.count > 0) {
        return 0;
    }
    decl = freya_checker_find_struct(checker, type->struct_name);
    if (decl == NULL || !decl->is_repr_c) {
        return 0;
    }
    size = freya_c_struct_layout(decl, checker_struct_lookup,
                                 checker, NULL, NULL, 0);
    return size > 0 && size <= 16;
}

int freya_checker_extern_type_ok(const FreyaType *type, int is_return) {
    size_t i;
    if (type == NULL) {
        return 0;
    }
    switch (type->kind) {
    case FREYA_TYPE_INT:
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
    case FREYA_TYPE_U64:
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_F32:
    case FREYA_TYPE_BOOL:
    case FREYA_TYPE_CHAR:
    case FREYA_TYPE_STRING:
    case FREYA_TYPE_PTR:
        return 1;
    case FREYA_TYPE_VOID:
        return is_return;
    case FREYA_TYPE_FUNCTION:
        if (is_return || type->params.count > 6) {
            return 0;
        }
        for (i = 0; i < type->params.count; i++) {
            const FreyaType *param = *(FreyaType *const *)freya_vec_get(
                &type->params, i);
            if (!freya_checker_extern_type_ok(param, 0) ||
                param->kind == FREYA_TYPE_FUNCTION) {
                return 0;
            }
        }
        return freya_checker_extern_type_ok(type->return_type, 1) &&
               type->return_type->kind != FREYA_TYPE_FUNCTION;
    default:
        return 0;
    }
}

static void validate_function_signature(FreyaChecker *checker,
                                        FreyaFunction *function) {
    size_t j;
    validate_type_params(checker, &function->type_params, function->name);
    freya_checker_validate_bounds(checker, &function->type_params);
    if (function->name != NULL &&
        (freya_checker_is_builtin_name(function->name) ||
         strcmp(function->name, "Some") == 0 ||
         strcmp(function->name, "None") == 0 ||
         strcmp(function->name, "Ok") == 0 ||
         strcmp(function->name, "Err") == 0 ||
         strcmp(function->name, "Option") == 0 ||
         strcmp(function->name, "Map") == 0 ||
         strcmp(function->name, "Set") == 0 ||
         strcmp(function->name, "Result") == 0 ||
         strcmp(function->name, "Pair") == 0 ||
         strcmp(function->name, "JsonValue") == 0 ||
         strcmp(function->name, "Iterator") == 0 ||
         strcmp(function->name, "Future") == 0 ||
         strcmp(function->name, "Task") == 0 ||
         strcmp(function->name, "Channel") == 0 ||
         strcmp(function->name, "JoinHandle") == 0 ||
         strcmp(function->name, "Function") == 0 ||
         freya_checker_is_builtin_trait_name(function->name))) {
        freya_checker_diag(checker, function->span, FREYA_DIAG_NAME_DUPLICATE,
             "'%s' is a builtin and cannot be redeclared",
             function->name);
    }
    if (!function->return_inferred) {
        freya_checker_validate_type(checker, function->return_type, 1, "a return type");
    }
    if (function->return_annotation_missing &&
        !function->is_constructor) {
        char what[256];
        char prefix[256];
        snprintf(what, sizeof what, "return value of '%s'",
                 function->name == NULL ? "function"
                                        : function->name);
        snprintf(prefix, sizeof prefix, "function %s(...) ->",
                 function->name == NULL ? "name" : function->name);
        /* The example reads "function f(...) ->: type"; trim
           the colon the generic helper inserts by using a
           dedicated diagnostic instead. */
        {
            char help[768];
            snprintf(help, sizeof help,
                     "write '%s type:' after the parameter list, "
                     "as in 'function %s(...) -> int:'; return "
                     "annotations are required outside concise "
                     "mode",
                     prefix,
                     function->name == NULL ? "name"
                                            : function->name);
            freya_checker_diag_ex(
                checker, function->span,
                    FREYA_DIAG_TYPE_MISSING_ANNOTATION,
                    "missing type annotation",
                help,
                "missing return type annotation for %s: expected "
                "an explicit '-> type' annotation, found none",
                what);
        }
    }
    if (function->is_generator && !function->return_inferred &&
        function->return_type->kind != FREYA_TYPE_ITERATOR) {
        char name_buffer[160];
        freya_checker_diag(
            checker, function->span, FREYA_DIAG_TYPE_MISMATCH,
            "generator function '%s' must return Iterator<T>, found %s",
            function->name,
            freya_type_name(function->return_type, name_buffer,
                            sizeof name_buffer));
    }
    if (function->is_async && !function->return_inferred &&
        function->return_type->kind != FREYA_TYPE_FUTURE) {
        char name_buffer[160];
        freya_checker_diag(
            checker, function->span, FREYA_DIAG_CONCURRENCY_ASYNC,
            "async function '%s' must return Future<T>, found %s",
            function->name,
            freya_type_name(function->return_type, name_buffer,
                            sizeof name_buffer));
    }
    if (function->is_extern) {
        size_t e;
        if (function->type_params.count > 0) {
            freya_checker_diag(
                checker, function->span, FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                "extern function '%s' cannot be generic; the C ABI "
                "has one concrete signature",
                function->name);
        }
        if (function->params.count > 12) {
            freya_checker_diag(
                checker, function->span, FREYA_DIAG_FFI_SIGNATURE,
                "extern function '%s' has %zu parameters; the FFI "
                "supports at most 12",
                function->name, function->params.count);
        }
        if (function->is_extern_variadic &&
            function->params.count == 0) {
            freya_checker_diag(
                checker, function->span, FREYA_DIAG_FFI_SIGNATURE,
                "variadic extern function '%s' needs at least "
                "one fixed parameter, as in C",
                function->name);
        }
        if (function->is_extern_variadic &&
            function->params.count > 6) {
            freya_checker_diag(
                checker, function->span, FREYA_DIAG_FFI_SIGNATURE,
                "variadic extern function '%s' has %zu fixed "
                "parameters; the FFI supports at most 6",
                function->name, function->params.count);
        }
        {
            size_t float_params = 0;
            size_t int_params = 0;
            for (e = 0; e < function->params.count; e++) {
                const FreyaParam *param =
                    (const FreyaParam *)freya_vec_get(
                        &function->params, e);
                if (param->type != NULL &&
                    (param->type->kind == FREYA_TYPE_FLOAT ||
                     param->type->kind == FREYA_TYPE_F32)) {
                    float_params++;
                } else {
                    int_params++;
                }
            }
            if (float_params > 8 || int_params > 12) {
                freya_checker_diag(
                    checker, function->span, FREYA_DIAG_FFI_SIGNATURE,
                    "extern function '%s' has %zu integer-class "
                    "and %zu float-class parameters; the FFI "
                    "supports at most 12 integer-class "
                    "and 8 float-class",
                    function->name, int_params, float_params);
            }
        }
        for (e = 0; e < function->params.count; e++) {
            const FreyaParam *param = (const FreyaParam *)freya_vec_get(
                &function->params, e);
            if (param->is_variadic || param->default_value != NULL ||
                param->is_mutable) {
                freya_checker_diag(
                    checker, param->span, FREYA_DIAG_FFI_SIGNATURE,
                    "extern parameter '%s' cannot be variadic, "
                    "defaulted, or mutable var; write a trailing ... for "
                    "a variadic C function",
                    param->name);
            }
            if (!freya_checker_extern_type_ok(param->type, 0) &&
                !extern_struct_ok(checker, param->type)) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, param->span, FREYA_DIAG_FFI_SIGNATURE,
                    "extern parameter '%s' has type %s, which has "
                    "no C ABI mapping; use int, i32, u32, u64, "
                    "float, f32, bool, char, string, ptr, a "
                    "repr(c) struct of at most 16 bytes, or a "
                    "callback Function type",
                    param->name,
                    freya_type_name(param->type, name_buffer,
                                    sizeof name_buffer));
            }
        }
        if (!freya_checker_extern_type_ok(function->return_type, 1) &&
            !extern_struct_ok(checker, function->return_type)) {
            char name_buffer[160];
            freya_checker_diag(
                checker, function->span, FREYA_DIAG_FFI_SIGNATURE,
                "extern function '%s' returns %s, which has no C "
                "ABI mapping; use void, int, i32, u32, u64, float, "
                "f32, bool, char, string, ptr, or a repr(c) "
                "struct of at most 16 bytes",
                function->name,
                freya_type_name(function->return_type, name_buffer,
                                sizeof name_buffer));
        }
        if (function->extern_library == NULL ||
            function->extern_library[0] == '\0' ||
            function->extern_symbol == NULL ||
            function->extern_symbol[0] == '\0') {
            freya_checker_diag(
                checker, function->span, FREYA_DIAG_FFI_SIGNATURE,
                "extern function '%s' needs a non-empty library "
                "and symbol",
                function->name);
        }
    }
    if (function->is_host) {
        size_t h;
        if (function->type_params.count > 0) {
            freya_checker_diag(
                checker, function->span, FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                "host function '%s' cannot be generic; the host "
                "callback has one concrete signature",
                function->host_name != NULL ? function->host_name
                                            : function->name);
        }
        for (h = 0; h < function->params.count; h++) {
            const FreyaParam *param =
                (const FreyaParam *)freya_vec_get(
                    &function->params, h);
            if (param->is_variadic || param->default_value != NULL ||
                param->is_mutable) {
                freya_checker_diag(
                    checker, param->span, FREYA_DIAG_FFI_SIGNATURE,
                    "host parameter '%s' cannot be variadic, "
                    "defaulted, or mutable var; the host callback "
                    "receives exactly the declared parameters",
                    param->name);
            }
        }
    }
    {
        int seen_default = 0;
        for (j = 0; j < function->params.count; j++) {
            FreyaParam *param =
                (FreyaParam *)freya_vec_get(&function->params, j);
            if (param->is_variadic &&
                j + 1 != function->params.count) {
                freya_checker_diag(
                    checker, param->span, FREYA_DIAG_TYPE_MISMATCH,
                    "variadic parameter '%s' must be the last "
                    "parameter of '%s'",
                    param->name, function->name);
            }
            if (param->is_variadic && param->default_value != NULL) {
                freya_checker_diag(
                    checker, param->span, FREYA_DIAG_TYPE_INVALID,
                    "variadic parameter '%s' cannot have a default "
                    "value",
                    param->name);
            }
            if (param->default_value != NULL) {
                seen_default = 1;
            } else if (!param->is_variadic && seen_default) {
                freya_checker_diag(
                    checker, param->span, FREYA_DIAG_TYPE_INVALID,
                    "parameter '%s' without a default follows a "
                    "parameter with a default in '%s'; parameters "
                    "with defaults must come last",
                    param->name, function->name);
            }
        }
    }
    for (j = 0; j < function->params.count; j++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, j);
        size_t k;
        if (param->type == NULL) {
            if (param->annotation_missing) {
                char what[192];
                char prefix[224];
                snprintf(what, sizeof what, "parameter '%s'",
                         param->name);
                snprintf(prefix, sizeof prefix, "%s%s",
                         param->is_mutable ? "mutable var " : "",
                         param->name);
                freya_checker_diag_missing_annotation(
                    checker, param->span, what, NULL, prefix, "");
            } else {
                freya_checker_diag_ex(
                    checker, param->span,
                        FREYA_DIAG_TYPE_MISSING_ANNOTATION,
                        "missing type annotation",
                    "annotate it, as in 'name: int'",
                    "cannot infer the type of parameter '%s'; "
                    "annotate it, as in '%s: int'",
                    param->name, param->name);
            }
            param->type = freya_checker_make_type(
                checker, FREYA_TYPE_INT, param->span);
        }
        freya_checker_validate_type(checker, param->type, 0, "a parameter");
        if (param->default_value != NULL) {
            FreyaExpr *value = param->default_value;
            FreyaTypeKind literal_kind = FREYA_TYPE_ERROR;
            if (value->kind == FREYA_EXPR_INT) {
                literal_kind = value->literal_kind;
            } else if (value->kind == FREYA_EXPR_FLOAT) {
                literal_kind = value->literal_kind;
            } else if (value->kind == FREYA_EXPR_BOOL) {
                literal_kind = FREYA_TYPE_BOOL;
            } else if (value->kind == FREYA_EXPR_STRING) {
                literal_kind = FREYA_TYPE_STRING;
            } else if (value->kind == FREYA_EXPR_ARRAY_LITERAL &&
                       value->args.count == 0) {
                /* The empty array is the one collection
                   literal allowed as a default: it is
                   immutable by construction, unlike a
                   shared non-empty default. */
                literal_kind = FREYA_TYPE_ARRAY;
            } else if (value->kind == FREYA_EXPR_UNARY &&
                       value->op == FREYA_OP_NEG &&
                       value->left->kind == FREYA_EXPR_INT) {
                literal_kind = FREYA_TYPE_INT;
            } else if (value->kind == FREYA_EXPR_UNARY &&
                       value->op == FREYA_OP_NEG &&
                       value->left->kind == FREYA_EXPR_FLOAT) {
                literal_kind = FREYA_TYPE_FLOAT;
            }
            if (literal_kind == FREYA_TYPE_ERROR) {
                freya_checker_diag(
                    checker, value->span, FREYA_DIAG_TYPE_MISMATCH,
                    "default value for parameter '%s' must be a "
                    "literal (numeric, bool, string, or [])",
                    param->name);
            } else if (param->type->kind != literal_kind) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, value->span, FREYA_DIAG_TYPE_INVALID,
                    "default value for parameter '%s' has the wrong "
                    "type: parameter is %s",
                    param->name,
                    freya_type_name(param->type, name_buffer,
                                    sizeof name_buffer));
            }
        }
        for (k = 0; k < j; k++) {
            FreyaParam *other =
                (FreyaParam *)freya_vec_get(&function->params, k);
            if (strcmp(param->name, other->name) == 0) {
                freya_checker_diag(checker, param->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "parameter '%s' is declared twice", param->name);
            }
        }
    }
}

static void check_function_body(FreyaChecker *checker,
                                FreyaFunction *function) {
    size_t j;
    size_t mark;
    int definitely_returns;
    /* Inside an async body, return produces the Future element;
       the declared Future<T> is the call-site type. */
    checker->inferred_return = NULL;
    checker->return_type =
        function->return_inferred
            ? NULL
            : function->is_async &&
                      function->return_type->kind ==
                          FREYA_TYPE_FUTURE
                  ? function->return_type->elem
                  : function->return_type;
    checker->yield_type =
        function->is_generator && !function->return_inferred &&
                function->return_type->kind == FREYA_TYPE_ITERATOR
            ? function->return_type->elem
            : NULL;
    checker->in_async = function->is_async;
    checker->in_unsafe = 0;
    checker->in_stdlib_module = function->in_stdlib_module;
    checker->function_name = function->name;
    checker->current_file = function->file;
    checker->type_params = &function->type_params;
    checker->diags->current_file = function->file;
    checker->symbols.count = 0;
    checker->scope_depth = 0;
    checker->loop_depth = 0;
    for (j = 0; j < function->params.count; j++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, j);
        FreyaType *local_type = param->type;
        if (param->is_variadic) {
            /* Inside the body the variadic parameter is the
               collected array. */
            local_type = freya_checker_make_type(checker, FREYA_TYPE_ARRAY,
                                                 param->span);
            local_type->elem = param->type;
        }
        freya_checker_declare_symbol_flag(checker, param->name, local_type,
                                          param->is_mutable, param->span,
                                          &param->is_captured);
    }
    mark = freya_checker_scope_enter(checker);
    if (function->is_constructor && function->body.count > 0) {
        /* Written body first with returns rejected, then the
           synthesized return self with the flag cleared. */
        FreyaVec written = function->body;
        FreyaVec epilogue;
        written.count = function->body.count - 1;
        freya_vec_init(&epilogue, sizeof(FreyaStmt *));
        FREYA_VEC_PUSH(checker->arena, &epilogue, FreyaStmt *,
                       *(FreyaStmt **)freya_vec_get(
                           &function->body, function->body.count - 1));
        checker->current_is_constructor = 1;
        freya_checker_check_block(checker, &written);
        checker->current_is_constructor = 0;
        definitely_returns =
            freya_checker_check_block(checker, &epilogue);
    } else {
        checker->current_is_constructor = function->is_constructor;
        definitely_returns =
            freya_checker_check_block(checker, &function->body);
        checker->current_is_constructor = 0;
    }
    freya_checker_scope_leave(checker, mark);
    if (function->return_inferred) {
        function->return_type =
            checker->inferred_return != NULL
                ? checker->inferred_return
                : freya_checker_make_type(checker, FREYA_TYPE_VOID,
                                          function->span);
        function->return_inferred = 0;
        checker->return_type = function->return_type;
    }
    if (!function->is_generator &&
        checker->return_type->kind != FREYA_TYPE_VOID &&
        !definitely_returns) {
        char name_buffer[160];
        freya_checker_diag(checker, function->span,
            FREYA_DIAG_TYPE_MISSING_RETURN,
             "function '%s' may finish without returning %s",
             function->name,
             freya_type_name(checker->return_type, name_buffer,
                             sizeof name_buffer));
    }
}

static int test_block_included(const FreyaChecker *checker,
                               const FreyaFunction *function) {
    if (!function->is_test && !function->is_setup &&
        !function->is_teardown) {
        return 1;
    }
    if (!checker->options.include_tests) {
        return 0;
    }
    return !checker->options.entry_tests_only ||
           function->in_entry_module;
}

/* Source host declarations carry no index until here. Assign
   each one past every index a synthesized declaration already
   owns (embedding registrations, macro host functions), so an
   unregistered declaration selects no callback and the VM
   reports it at the call site, and a registered declaration
   the embedding layer already matched keeps its index. */
static void assign_host_indices(FreyaProgram *program) {
    size_t next = 0;
    size_t i;
    for (i = 0; i < program->functions.count; i++) {
        const FreyaFunction *function =
            (const FreyaFunction *)freya_vec_get(
                &program->functions, i);
        if (function->is_host &&
            function->host_index != (size_t)-1 &&
            function->host_index >= next) {
            next = function->host_index + 1;
        }
    }
    for (i = 0; i < program->functions.count; i++) {
        FreyaFunction *function =
            (FreyaFunction *)freya_vec_get(&program->functions, i);
        if (function->is_host &&
            function->host_index == (size_t)-1) {
            function->host_index = next++;
        }
    }
}

int freya_check_with_options(FreyaArena *arena, FreyaProgram *program,
                             FreyaDiagList *diags,
                             FreyaCheckOptions options) {
    FreyaChecker checker;
    size_t i;
    size_t j;
    const FreyaFunction *main_function;
    checker.arena = arena;
    checker.program = program;
    checker.diags = diags;
    checker.scope_depth = 0;
    checker.loop_depth = 0;
    checker.return_type = NULL;
    checker.yield_type = NULL;
    checker.function_name = NULL;
    checker.type_params = NULL;
    checker.extra_type_params = NULL;
    checker.current_class_name = NULL;
    checker.current_is_constructor = 0;
    checker.current_file = NULL;
    checker.in_stdlib_module = 0;
    checker.options = options;
    freya_vec_init(&checker.symbols, sizeof(FreyaCheckerSymbol));
    freya_vec_init(&checker.lambdas, sizeof(FreyaExpr *));
    freya_vec_init(&checker.alias_stack, sizeof(const char *));
    assign_host_indices(program);
    freya_checker_validate_annotations(&checker);

    for (i = 0; i < program->structs.count; i++) {
        FreyaStructDecl *decl =
            (FreyaStructDecl *)freya_vec_get(&program->structs, i);
        diags->current_file = decl->file;
        checker.type_params = &decl->type_params;
        checker.extra_type_params = NULL;
        validate_type_params(&checker, &decl->type_params, decl->name);
        freya_checker_validate_bounds(&checker, &decl->type_params);
        for (j = 0; j < i; j++) {
            FreyaStructDecl *other =
                (FreyaStructDecl *)freya_vec_get(&program->structs, j);
            if (decl->name != NULL && other->name != NULL &&
                strcmp(decl->name, other->name) == 0) {
                freya_checker_diag(&checker, decl->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                    "struct '%s' is already declared",
                     decl->name);
            }
        }
        if (!decl->is_builtin && decl->name != NULL &&
            (strcmp(decl->name, "Option") == 0 ||
                 strcmp(decl->name, "Map") == 0 ||
                 strcmp(decl->name, "Set") == 0 ||
             strcmp(decl->name, "Map") == 0 ||
             strcmp(decl->name, "Set") == 0 ||
             strcmp(decl->name, "Result") == 0 ||
             strcmp(decl->name, "Pair") == 0 ||
             strcmp(decl->name, "JsonValue") == 0 ||
             strcmp(decl->name, "Function") == 0 ||
             strcmp(decl->name, "Iterator") == 0 ||
             strcmp(decl->name, "Some") == 0 ||
             strcmp(decl->name, "None") == 0 ||
             strcmp(decl->name, "Ok") == 0 ||
             strcmp(decl->name, "Err") == 0 ||
             freya_checker_is_builtin_trait_name(decl->name) ||
             freya_checker_find_trait(&checker, decl->name) != NULL ||
             freya_checker_find_enum(&checker, decl->name) != NULL)) {
            freya_checker_diag(&checker, decl->span, FREYA_DIAG_NAME_DUPLICATE,
                 "struct name '%s' collides with an enum, trait, or "
                 "builtin type",
                 decl->name);
        }
        if (decl->fields.count == 0 && !decl->is_class) {
            freya_checker_diag(&checker, decl->span, FREYA_DIAG_TYPE_INVALID,
                 "struct '%s' must declare at least one field", decl->name);
        }
        for (j = 0; j < decl->fields.count; j++) {
            FreyaStructField *field =
                (FreyaStructField *)freya_vec_get(&decl->fields, j);
            size_t k;
            freya_checker_validate_type(&checker, field->type, 0, "a struct field");
            for (k = 0; k < j; k++) {
                FreyaStructField *other =
                    (FreyaStructField *)freya_vec_get(&decl->fields, k);
                if (strcmp(field->name, other->name) == 0) {
                    freya_checker_diag(&checker, field->span,
                        FREYA_DIAG_NAME_DUPLICATE,
                         "field '%s' is declared twice in struct '%s'",
                         field->name, decl->name);
                }
            }
        }
        if (decl->is_class) {
            /* Property names share the member namespace with
               fields, and a getter/setter pair must agree on the
               property type. */
            size_t a;
            for (a = 0; a < program->impls.count; a++) {
                const FreyaImplDecl *impl =
                    (const FreyaImplDecl *)freya_vec_get(
                        &program->impls, a);
                size_t b;
                if (!impl->is_class_body ||
                    impl->receiver->struct_name == NULL ||
                    strcmp(impl->receiver->struct_name, decl->name) !=
                        0) {
                    continue;
                }
                for (b = 0; b < impl->methods.count; b++) {
                    const FreyaFunction *method =
                        (const FreyaFunction *)freya_vec_get(
                            &impl->methods, b);
                    const char *prop;
                    size_t f;
                    if (!method->is_property) {
                        continue;
                    }
                    prop = method->is_property_setter
                               ? method->name + 5
                               : method->name;
                    for (f = 0; f < decl->fields.count; f++) {
                        const FreyaStructField *field =
                            (const FreyaStructField *)freya_vec_get(
                                &decl->fields, f);
                        if (strcmp(field->name, prop) == 0) {
                            freya_checker_diag(
                                &checker, method->span,
                                    FREYA_DIAG_NAME_DUPLICATE,
                                "property '%s' collides with the "
                                "field of the same name in class "
                                "'%s'",
                                prop, decl->name);
                        }
                    }
                    if (method->is_property_setter &&
                        method->params.count == 2) {
                        size_t g;
                        for (g = 0; g < impl->methods.count; g++) {
                            const FreyaFunction *getter =
                                (const FreyaFunction *)freya_vec_get(
                                    &impl->methods, g);
                            if (getter->is_property &&
                                !getter->is_property_setter &&
                                strcmp(getter->name, prop) == 0) {
                                const FreyaParam *value =
                                    (const FreyaParam *)freya_vec_get(
                                        &method->params, 1);
                                if (!freya_type_equal(
                                        getter->return_type,
                                        value->type)) {
                                    char expected[160];
                                    char actual[160];
                                    freya_checker_diag(
                                        &checker, value->span,
                                            FREYA_DIAG_TYPE_MISMATCH,
                                        "property '%s' setter value "
                                        "type %s does not match the "
                                        "getter type %s",
                                        prop,
                                        freya_type_name(
                                            value->type, actual,
                                            sizeof actual),
                                        freya_type_name(
                                            getter->return_type,
                                            expected,
                                            sizeof expected));
                                }
                            }
                        }
                    }
                }
            }
        }
        {
            FreyaVec stack;
            freya_vec_init(&stack, sizeof(const FreyaStructDecl *));
            if (struct_cycle(&checker, decl, &stack)) {
                freya_checker_diag(&checker, decl->span,
                    FREYA_DIAG_TYPE_RECURSIVE,
                     "struct '%s' contains itself by value", decl->name);
            }
        }
    }

    for (i = 0; i < program->enums.count; i++) {
        FreyaEnumDecl *decl =
            (FreyaEnumDecl *)freya_vec_get(&program->enums, i);
        diags->current_file = decl->file;
        checker.type_params = &decl->type_params;
        checker.extra_type_params = NULL;
        validate_type_params(&checker, &decl->type_params, decl->name);
        freya_checker_validate_bounds(&checker, &decl->type_params);
        for (j = 0; j < i; j++) {
            FreyaEnumDecl *other =
                (FreyaEnumDecl *)freya_vec_get(&program->enums, j);
            if (decl->name != NULL && other->name != NULL &&
                strcmp(decl->name, other->name) == 0) {
                freya_checker_diag(&checker, decl->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "enum '%s' is already declared", decl->name);
            }
        }
        if (!decl->is_builtin && decl->name != NULL &&
            (strcmp(decl->name, "Some") == 0 ||
             strcmp(decl->name, "None") == 0 ||
             strcmp(decl->name, "Ok") == 0 ||
             strcmp(decl->name, "Err") == 0 ||
             strcmp(decl->name, "Option") == 0 ||
                 strcmp(decl->name, "Map") == 0 ||
                 strcmp(decl->name, "Set") == 0 ||
             strcmp(decl->name, "Result") == 0 ||
             strcmp(decl->name, "Pair") == 0 ||
             strcmp(decl->name, "JsonValue") == 0 ||
             strcmp(decl->name, "Function") == 0 ||
             freya_checker_is_builtin_trait_name(decl->name) ||
             freya_checker_find_trait(&checker, decl->name) != NULL ||
             strcmp(decl->name, "Iterator") == 0)) {
            freya_checker_diag(&checker, decl->span, FREYA_DIAG_TYPE_INVALID,
                 "enum name '%s' is reserved for a builtin type, trait, "
                 "or variant",
                 decl->name);
        }
        if (decl->variants.count == 0) {
            freya_checker_diag(&checker, decl->span, FREYA_DIAG_TYPE_INVALID,
                 "enum '%s' must declare at least one variant",
                 decl->name);
        }
        for (j = 0; j < decl->variants.count; j++) {
            FreyaEnumVariant *variant =
                (FreyaEnumVariant *)freya_vec_get(&decl->variants, j);
            size_t k;
            if (variant->payload != NULL) {
                freya_checker_validate_type(&checker, variant->payload, 0,
                              "a variant payload");
            }
            for (k = 0; k < j; k++) {
                FreyaEnumVariant *other = (FreyaEnumVariant *)freya_vec_get(
                    &decl->variants, k);
                if (strcmp(variant->name, other->name) == 0) {
                    freya_checker_diag(&checker, variant->span,
                        FREYA_DIAG_NAME_DUPLICATE,
                         "variant '%s' is declared twice in enum '%s'",
                         variant->name, decl->name);
                }
            }
        }
    }

    for (i = 0; i < program->aliases.count; i++) {
        FreyaAliasDecl *decl =
            (FreyaAliasDecl *)freya_vec_get(&program->aliases, i);
        diags->current_file = decl->file;
        checker.type_params = NULL;
        checker.extra_type_params = NULL;
        for (j = 0; j < i; j++) {
            FreyaAliasDecl *other =
                (FreyaAliasDecl *)freya_vec_get(&program->aliases, j);
            if (strcmp(decl->name, other->name) == 0) {
                freya_checker_diag(&checker, decl->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "type alias '%s' is already declared", decl->name);
            }
        }
        if (freya_checker_find_struct(&checker, decl->name) != NULL ||
            freya_checker_find_enum(&checker, decl->name) != NULL ||
            freya_checker_find_trait(&checker, decl->name) != NULL ||
            freya_checker_is_builtin_name(decl->name)) {
            freya_checker_diag(&checker, decl->span, FREYA_DIAG_NAME_DUPLICATE,
                 "type alias '%s' collides with a declared type", decl->name);
        }
        {
            FreyaType *probe = freya_checker_make_type(
                &checker, FREYA_TYPE_STRUCT, decl->span);
            probe->struct_name = decl->name;
            freya_checker_validate_type(&checker, probe, 0, "a type alias");
        }
    }
    for (i = 0; i < program->constants.count; i++) {
        FreyaConstDecl *decl =
            (FreyaConstDecl *)freya_vec_get(&program->constants, i);
        FreyaType *actual;
        diags->current_file = decl->file;
        checker.type_params = NULL;
        checker.extra_type_params = NULL;
        for (j = 0; j < i; j++) {
            FreyaConstDecl *other =
                (FreyaConstDecl *)freya_vec_get(&program->constants, j);
            if (strcmp(decl->name, other->name) == 0) {
                freya_checker_diag(&checker, decl->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "constant '%s' is already declared", decl->name);
            }
        }
        if (freya_checker_find_function(&checker, decl->name) != NULL ||
            freya_checker_is_builtin_name(decl->name)) {
            freya_checker_diag(&checker, decl->span, FREYA_DIAG_NAME_DUPLICATE,
                 "constant '%s' collides with a function or builtin",
                 decl->name);
        }
        if (decl->type == NULL) {
            checker.symbols.count = 0;
            checker.scope_depth = 0;
            checker.lambdas.count = 0;
            actual = freya_checker_check_expr(&checker, decl->value,
                                              NULL);
            decl->type = actual;
            if (decl->annotation_missing) {
                char what[192];
                char prefix[224];
                snprintf(what, sizeof what, "constant '%s'",
                         decl->name);
                snprintf(prefix, sizeof prefix, "const %s",
                         decl->name);
                freya_checker_diag_missing_annotation(
                    &checker, decl->name_span, what, actual, prefix,
                    " = value");
            }
        }
        freya_checker_validate_type(&checker, decl->type, 0, "a constant");
        if (!freya_kind_is_numeric(decl->type->kind) &&
            decl->type->kind != FREYA_TYPE_BOOL &&
            decl->type->kind != FREYA_TYPE_CHAR &&
            decl->type->kind != FREYA_TYPE_STRING) {
            freya_checker_diag(&checker, decl->span, FREYA_DIAG_TYPE_MISMATCH,
                 "constants must have a numeric, bool, char, or "
                 "string type");
        }
        if (!((decl->value->kind == FREYA_EXPR_INT ||
               decl->value->kind == FREYA_EXPR_FLOAT ||
               decl->value->kind == FREYA_EXPR_BOOL ||
               decl->value->kind == FREYA_EXPR_STRING) ||
              (decl->value->kind == FREYA_EXPR_UNARY &&
               decl->value->op == FREYA_OP_NEG &&
               (decl->value->left->kind == FREYA_EXPR_INT ||
                decl->value->left->kind == FREYA_EXPR_FLOAT)))) {
            freya_checker_diag(&checker, decl->value->span,
                FREYA_DIAG_TYPE_MISMATCH,
                 "constant value must be a literal");
        }
        if (!decl->annotation_missing) {
            checker.symbols.count = 0;
            checker.scope_depth = 0;
            checker.lambdas.count = 0;
            actual = freya_checker_check_expr(&checker, decl->value, decl->type);
            freya_checker_expect_type(&checker, decl->value->span, decl->type,
                                      actual, "constant type mismatch");
        }
    }

    for (i = 0; i < program->traits.count; i++) {
        FreyaTraitDecl *decl =
            (FreyaTraitDecl *)freya_vec_get(&program->traits, i);
        FreyaVec *context;
        diags->current_file = decl->file;
        context = freya_checker_trait_context(&checker, decl);
        checker.type_params = context;
        checker.extra_type_params = NULL;
        validate_type_params(&checker, &decl->type_params, decl->name);
        freya_checker_validate_bounds(&checker, &decl->type_params);
        if (!decl->is_builtin) {
            freya_checker_validate_supertraits(&checker, decl);
        }
        if (!decl->is_builtin) {
            for (j = 0; j < i; j++) {
                FreyaTraitDecl *other = (FreyaTraitDecl *)freya_vec_get(
                    &program->traits, j);
                if (!other->is_builtin && decl->name != NULL &&
                    other->name != NULL &&
                    strcmp(decl->name, other->name) == 0) {
                    freya_checker_diag(&checker, decl->span,
                        FREYA_DIAG_NAME_DUPLICATE,
                         "trait '%s' is already declared", decl->name);
                }
            }
            if (decl->name != NULL &&
                (freya_checker_is_builtin_trait_name(decl->name) ||
                 strcmp(decl->name, "Option") == 0 ||
                 strcmp(decl->name, "Map") == 0 ||
                 strcmp(decl->name, "Set") == 0 ||
                 strcmp(decl->name, "Result") == 0 ||
                 strcmp(decl->name, "Pair") == 0 ||
             strcmp(decl->name, "JsonValue") == 0 ||
             strcmp(decl->name, "Function") == 0 ||
                 strcmp(decl->name, "Some") == 0 ||
                 strcmp(decl->name, "None") == 0 ||
                 strcmp(decl->name, "Ok") == 0 ||
                 strcmp(decl->name, "Err") == 0 ||
                 freya_checker_find_struct(&checker, decl->name) != NULL ||
                 freya_checker_find_enum(&checker, decl->name) != NULL ||
                 freya_checker_find_function(&checker, decl->name) !=
                     NULL)) {
                freya_checker_diag(&checker, decl->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "trait name '%s' collides with a builtin trait or "
                     "a declared type or function",
                     decl->name);
            }
        }
        for (j = 0; j < decl->methods.count; j++) {
            FreyaFunction *method =
                (FreyaFunction *)freya_vec_get(&decl->methods, j);
            size_t k;
            diags->current_file = method->file;
            checker.type_params = context;
            checker.extra_type_params = NULL;
            if (method->type_params.count > 0) {
                freya_checker_diag(&checker, method->span,
                    FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                     "trait method '%s' must not declare its own type "
                     "parameters",
                     method->name);
            }
            for (k = 0; k < j; k++) {
                FreyaFunction *other = (FreyaFunction *)freya_vec_get(
                    &decl->methods, k);
                if (strcmp(method->name, other->name) == 0) {
                    freya_checker_diag(&checker, method->span,
                        FREYA_DIAG_NAME_DUPLICATE,
                         "method '%s' is declared twice in trait '%s'",
                         method->name, decl->name);
                }
            }
            freya_checker_validate_type(&checker, method->return_type, 1,
                                        "a return type");
            if (method->params.count == 0) {
                freya_checker_diag(&checker, method->span,
                    FREYA_DIAG_TYPE_MISMATCH,
                     "trait method '%s' must take self as its first "
                     "parameter",
                     method->name);
            }
            for (k = 0; k < method->params.count; k++) {
                FreyaParam *param =
                    (FreyaParam *)freya_vec_get(&method->params, k);
                freya_checker_validate_type(&checker, param->type, 0,
                                            "a parameter");
                if (param->default_value != NULL || param->is_variadic) {
                    freya_checker_diag(&checker, param->span,
                        FREYA_DIAG_TYPE_INVALID,
                         "trait method parameter '%s' cannot have a "
                         "default value or be variadic",
                         param->name);
                }
                if (k == 0 &&
                    (strcmp(param->name, "self") != 0 ||
                     param->type->kind != FREYA_TYPE_PARAM ||
                     param->type->struct_name == NULL ||
                     strcmp(param->type->struct_name, "Self") != 0)) {
                    freya_checker_diag(&checker, param->span,
                        FREYA_DIAG_TYPE_MISMATCH,
                         "the first parameter of trait method '%s' "
                         "must be self: Self (or mutable var self: Self)",
                         method->name);
                }
            }
        }
    }

    for (i = 0; i < program->impls.count; i++) {
        FreyaImplDecl *impl =
            (FreyaImplDecl *)freya_vec_get(&program->impls, i);
        const FreyaTraitDecl *trait = NULL;
        diags->current_file = impl->file;
        checker.type_params = &impl->type_params;
        checker.extra_type_params = NULL;
        validate_type_params(&checker, &impl->type_params, "impl");
        freya_checker_validate_bounds(&checker, &impl->type_params);
        freya_checker_validate_type(&checker, impl->receiver, 0,
                                    "an impl receiver");
        if (impl->receiver->kind != FREYA_TYPE_STRUCT &&
            impl->receiver->kind != FREYA_TYPE_ENUM &&
            impl->receiver->kind != FREYA_TYPE_ERROR) {
            freya_checker_diag(&checker, impl->span, FREYA_DIAG_TYPE_MISMATCH,
                 "impl receiver must be a struct or enum type");
        }
        if (impl->type_params.count > 0 &&
            (impl->receiver->kind == FREYA_TYPE_STRUCT ||
             impl->receiver->kind == FREYA_TYPE_ENUM)) {
            size_t k;
            int in_order =
                impl->receiver->type_args.count ==
                impl->type_params.count;
            for (k = 0; in_order && k < impl->type_params.count; k++) {
                const FreyaTypeParam *param =
                    (const FreyaTypeParam *)freya_vec_get(
                        &impl->type_params, k);
                const FreyaType *arg = *(FreyaType *const *)freya_vec_get(
                    &impl->receiver->type_args, k);
                if (arg->kind != FREYA_TYPE_PARAM ||
                    arg->struct_name == NULL ||
                    strcmp(arg->struct_name, param->name) != 0) {
                    in_order = 0;
                }
            }
            if (!in_order) {
                freya_checker_diag(&checker, impl->span,
                    FREYA_DIAG_TYPE_INVALID,
                     "generic impl receiver must apply the impl type "
                     "parameters in order, as in impl<T> Box<T>: or "
                     "impl<T> Show for Box<T>:");
            }
        }
        if (impl->trait_name != NULL) {
            size_t k;
            if (impl->trait_module_alias != NULL) {
                freya_checker_diag(&checker, impl->span,
                    FREYA_DIAG_MODULE_NOT_FOUND,
                     "unknown module '%s'", impl->trait_module_alias);
            }
            trait = freya_checker_find_trait(&checker, impl->trait_name);
            if (strcmp(impl->trait_name, "Hash") == 0) {
                freya_checker_diag(
                    &checker, impl->span, FREYA_DIAG_TYPE_BOUND,
                    "Hash is a builtin marker bound and cannot be "
                    "implemented; hashable types are fixed");
            }
            if (strcmp(impl->trait_name, "Function") == 0) {
                freya_checker_diag(
                    &checker, impl->span,
                    FREYA_DIAG_PARSE_INVALID_DECLARATION,
                    "'Function' is reserved for the function type "
                    "Function(A) -> B and cannot name a trait");
            } else if (trait == NULL) {
                freya_checker_diag(&checker, impl->span,
                    FREYA_DIAG_NAME_UNKNOWN_TYPE,
                     "unknown trait '%s' in impl", impl->trait_name);
            } else {
                if (impl->trait_args.count !=
                    trait->type_params.count) {
                    freya_checker_diag(&checker, impl->span,
                        FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                         "trait '%s' requires %zu type argument(s) in "
                         "an impl, found %zu",
                         trait->name, trait->type_params.count,
                         impl->trait_args.count);
                }
                for (k = 0; k < impl->trait_args.count; k++) {
                    freya_checker_validate_type(
                        &checker,
                        *(FreyaType **)freya_vec_get(&impl->trait_args,
                                                     k),
                        0, "a trait type argument");
                }
                freya_checker_check_bounds(&checker,
                                           &trait->type_params,
                                           &impl->trait_args, impl->span,
                                           trait->name);
                freya_checker_check_impl_supertraits(&checker, impl,
                                                     trait);
            }
            for (k = 0; k < i; k++) {
                FreyaImplDecl *other = (FreyaImplDecl *)freya_vec_get(
                    &program->impls, k);
                if (other->trait_name != NULL &&
                    strcmp(other->trait_name, impl->trait_name) == 0 &&
                    other->receiver->kind == impl->receiver->kind &&
                    other->receiver->struct_name != NULL &&
                    impl->receiver->struct_name != NULL &&
                    strcmp(other->receiver->struct_name,
                           impl->receiver->struct_name) == 0) {
                    char name_buffer[160];
                    freya_checker_diag(&checker, impl->span,
                        FREYA_DIAG_NAME_DUPLICATE,
                         "duplicate impl of trait '%s' for type %s; a "
                         "type implements a trait at most once",
                         impl->trait_name,
                         freya_type_name(impl->receiver, name_buffer,
                                         sizeof name_buffer));
                }
            }
        } else if (impl->methods.count == 0) {
            freya_checker_diag(&checker, impl->span, FREYA_DIAG_TYPE_INVALID,
                 "impl block must declare at least one method");
        }
        for (j = 0; j < impl->methods.count; j++) {
            FreyaFunction *method =
                (FreyaFunction *)freya_vec_get(&impl->methods, j);
            size_t a;
            size_t b;
            checker.type_params = &method->type_params;
            checker.extra_type_params = &impl->type_params;
            diags->current_file = method->file;
            validate_function_signature(&checker, method);
            if (method->is_static) {
                size_t k;
                if (method->type_params.count > 0) {
                    freya_checker_diag(
                        &checker, method->span, FREYA_DIAG_TYPE_MISMATCH,
                        "static method '%s' must not declare its own "
                        "type parameters; the class type parameters "
                        "are supplied as in new Point<int>(...)",
                        method->name, method->name);
                }
                for (k = 0; k < method->params.count; k++) {
                    FreyaParam *param = (FreyaParam *)freya_vec_get(
                        &method->params, k);
                    if (strcmp(param->name, "self") == 0) {
                        freya_checker_diag(
                            &checker, param->span,
                                FREYA_DIAG_CONSTRUCTOR_INVALID,
                            method->is_constructor
                                ? "a constructor must not declare a "
                                  "self parameter; self is the value "
                                  "being initialized"
                                : "static method '%s' must not declare "
                                  "a self parameter",
                            method->name);
                    }
                    if (method->is_constructor && param->is_variadic) {
                        const FreyaStructDecl *decl =
                            freya_checker_find_struct(
                                &checker, impl->receiver->struct_name);
                        size_t f;
                        if (decl != NULL) {
                            for (f = 0; f < decl->fields.count; f++) {
                                const FreyaStructField *field =
                                    (const FreyaStructField *)
                                        freya_vec_get(&decl->fields, f);
                                if (strcmp(field->name, param->name) ==
                                    0) {
                                    freya_checker_diag(
                                        &checker, param->span,
                                            FREYA_DIAG_CONSTRUCTOR_INVALID,
                                        "constructor parameter '%s' "
                                        "matches a field and cannot "
                                        "be variadic",
                                        param->name);
                                }
                            }
                        }
                    }
                }
            } else if (method->params.count == 0) {
                freya_checker_diag(&checker, method->span,
                    FREYA_DIAG_TYPE_MISMATCH,
                     "method '%s' must take self as its first "
                     "parameter",
                     method->name);
            } else {
                FreyaParam *self_param =
                    (FreyaParam *)freya_vec_get(&method->params, 0);
                if (self_param->default_value != NULL ||
                    self_param->is_variadic) {
                    freya_checker_diag(
                        &checker, self_param->span, FREYA_DIAG_TYPE_INVALID,
                        "self cannot have a default value or be "
                        "variadic");
                }
                if (strcmp(self_param->name, "self") != 0) {
                    freya_checker_diag(&checker, self_param->span,
                        FREYA_DIAG_TYPE_MISMATCH,
                         "the first parameter of method '%s' must be "
                         "named self",
                         method->name);
                }
                if (!freya_type_equal(self_param->type, impl->receiver)) {
                    char expected[160];
                    char actual[160];
                    freya_checker_diag(&checker, self_param->span,
                        FREYA_DIAG_TYPE_MISMATCH,
                         "self type of method '%s' must be %s, found %s",
                         method->name,
                         freya_type_name(impl->receiver, expected,
                                         sizeof expected),
                         freya_type_name(self_param->type, actual,
                                         sizeof actual));
                }
            }
            if (method->is_property && !method->is_property_setter &&
                method->params.count != 1) {
                freya_checker_diag(
                    &checker, method->span, FREYA_DIAG_CONSTRUCTOR_FIELDS,
                    "property '%s' getter takes only self",
                    method->name);
            }
            if (method->is_property_setter) {
                const char *prop = method->name + 5; /* $set$ */
                if (method->params.count != 2) {
                    freya_checker_diag(
                        &checker, method->span, FREYA_DIAG_CONSTRUCTOR_FIELDS,
                        "property '%s' setter takes exactly one "
                        "value parameter",
                        prop);
                } else {
                    FreyaParam *value = (FreyaParam *)freya_vec_get(
                        &method->params, 1);
                    if (value->default_value != NULL ||
                        value->is_variadic || value->is_mutable) {
                        freya_checker_diag(
                            &checker, value->span, FREYA_DIAG_TYPE_MISMATCH,
                            "property '%s' setter value cannot be "
                            "mutable var, variadic, or have a default",
                            prop);
                    }
                }
            }
            if (trait != NULL) {
                const FreyaFunction *trait_method = NULL;
                size_t k;
                if (method->type_params.count > 0) {
                    freya_checker_diag(&checker, method->span,
                        FREYA_DIAG_TYPE_MISMATCH,
                         "trait impl method '%s' must not declare its "
                         "own type parameters",
                         method->name);
                }
                for (k = 0; k < method->params.count; k++) {
                    FreyaParam *param = (FreyaParam *)freya_vec_get(
                        &method->params, k);
                    if (param->default_value != NULL ||
                        param->is_variadic) {
                        freya_checker_diag(&checker, param->span,
                            FREYA_DIAG_TYPE_INVALID,
                             "trait impl method parameter '%s' cannot "
                             "have a default value or be variadic",
                             param->name);
                    }
                }
                for (k = 0; k < trait->methods.count; k++) {
                    const FreyaFunction *candidate =
                        (const FreyaFunction *)freya_vec_get(
                            &trait->methods, k);
                    if (strcmp(candidate->name, method->name) == 0) {
                        trait_method = candidate;
                    }
                }
                if (trait_method == NULL) {
                    freya_checker_diag(&checker, method->span,
                        FREYA_DIAG_NAME_UNKNOWN_MEMBER,
                         "method '%s' is not declared in trait '%s'",
                         method->name, trait->name);
                } else {
                    FreyaTraitMethodMatch match;
                    FreyaVec expected_params;
                    FreyaType *expected_return;
                    int matches = 1;
                    memset(&match, 0, sizeof match);
                    match.trait = trait;
                    match.impl = impl;
                    match.method = trait_method;
                    match.impl_method = method;
                    match.trait_args = impl->trait_args;
                    expected_params =
                        freya_checker_trait_signature_params(
                            &checker, &match, impl->receiver);
                    expected_return =
                        freya_checker_substitute_trait_type(
                            &checker, &match, impl->receiver,
                            trait_method->return_type);
                    if (expected_params.count != method->params.count ||
                        !freya_type_equal(expected_return,
                                          method->return_type)) {
                        matches = 0;
                    }
                    for (k = 0; matches &&
                                k < expected_params.count;
                         k++) {
                        const FreyaParam *expected =
                            (const FreyaParam *)freya_vec_get(
                                &expected_params, k);
                        const FreyaParam *actual =
                            (const FreyaParam *)freya_vec_get(
                                &method->params, k);
                        if (expected->is_mutable != actual->is_mutable ||
                            !freya_type_equal(expected->type,
                                              actual->type)) {
                            matches = 0;
                        }
                    }
                    if (!matches) {
                        freya_checker_diag(&checker, method->span,
                            FREYA_DIAG_TYPE_MISMATCH,
                             "method '%s' does not match the signature "
                             "declared in trait '%s'",
                             method->name, trait->name);
                    }
                }
            }
            for (a = 0; a < program->impls.count; a++) {
                FreyaImplDecl *other_impl =
                    (FreyaImplDecl *)freya_vec_get(&program->impls, a);
                char left_name[512];
                char right_name[512];
                freya_type_mangled_name(impl->receiver, left_name,
                                        sizeof left_name);
                freya_type_mangled_name(other_impl->receiver, right_name,
                                        sizeof right_name);
                if (strcmp(left_name, right_name) != 0) {
                    continue;
                }
                for (b = 0; b < other_impl->methods.count; b++) {
                    FreyaFunction *other = (FreyaFunction *)freya_vec_get(
                        &other_impl->methods, b);
                    int same_category =
                        (impl->trait_name == NULL &&
                         other_impl->trait_name == NULL) ||
                        a == i;
                    if (other != method && same_category &&
                        strcmp(other->name, method->name) == 0 &&
                        (a < i || (a == i && b < j))) {
                        freya_checker_diag(&checker, method->span,
                            FREYA_DIAG_NAME_DUPLICATE,
                             "method '%s' is already declared for "
                             "type %s",
                             method->name, left_name);
                    }
                }
            }
        }
        if (trait != NULL) {
            size_t k;
            for (k = 0; k < trait->methods.count; k++) {
                const FreyaFunction *trait_method =
                    (const FreyaFunction *)freya_vec_get(&trait->methods,
                                                         k);
                int provided = 0;
                if (trait_method->has_body) {
                    continue;
                }
                for (j = 0; j < impl->methods.count; j++) {
                    FreyaFunction *method = (FreyaFunction *)freya_vec_get(
                        &impl->methods, j);
                    if (strcmp(method->name, trait_method->name) == 0) {
                        provided = 1;
                    }
                }
                if (!provided) {
                    char name_buffer[160];
                    freya_checker_diag(&checker, impl->span,
                        FREYA_DIAG_TYPE_BOUND,
                         "impl of trait '%s' for type %s is missing "
                         "method '%s'",
                         trait->name,
                         freya_type_name(impl->receiver, name_buffer,
                                         sizeof name_buffer),
                         trait_method->name);
                }
            }
        }
    }

    checker.extra_type_params = NULL;

    for (i = 0; i < program->functions.count; i++) {
        FreyaFunction *function =
            (FreyaFunction *)freya_vec_get(&program->functions, i);
        diags->current_file = function->file;
        checker.type_params = &function->type_params;
        checker.extra_type_params = NULL;
        if (!test_block_included(&checker, function)) {
            continue;
        }
        validate_function_signature(&checker, function);
        if (function->is_test &&
            (function->test_name == NULL ||
             function->test_name[0] == '\0' ||
             strchr(function->test_name, '\n') != NULL ||
             strchr(function->test_name, '\r') != NULL)) {
            freya_checker_diag(&checker, function->span,
                FREYA_DIAG_TYPE_MISMATCH,
                 "test name must be non-empty and contain no newline");
        }
        for (j = 0; j < i; j++) {
            FreyaFunction *other =
                (FreyaFunction *)freya_vec_get(&program->functions, j);
            int same_file =
                (function->file == NULL && other->file == NULL) ||
                (function->file != NULL && other->file != NULL &&
                 strcmp(function->file, other->file) == 0);
            if (!test_block_included(&checker, other)) {
                continue;
            }
            if (same_file && function->is_test && other->is_test &&
                function->test_name != NULL &&
                other->test_name != NULL &&
                strcmp(function->test_name, other->test_name) == 0) {
                freya_checker_diag(&checker, function->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "test '%s' is already declared in this file",
                     function->test_name);
            }
            if (same_file &&
                ((function->is_setup && other->is_setup) ||
                 (function->is_teardown && other->is_teardown))) {
                freya_checker_diag(&checker, function->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "only one %s block is allowed per file",
                     function->is_setup ? "setup" : "teardown");
            }
            if (function->name != NULL && other->name != NULL &&
                strcmp(function->name, other->name) == 0) {
                freya_checker_diag(&checker, function->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "function '%s' is already declared", function->name);
            } else if (function->is_host && other->is_host &&
                       function->host_name != NULL &&
                       other->host_name != NULL &&
                       strcmp(function->host_name,
                              other->host_name) == 0) {
                /* Registration is by declared name, in every
                   backend, so the name is global across modules:
                   two declarations would compete for one host
                   callback. Declare it once and import it. */
                freya_checker_diag(
                    &checker, function->span, FREYA_DIAG_NAME_DUPLICATE,
                    "host function '%s' is already declared; "
                    "host registration names are global, so "
                    "declare it in one module and import it",
                    function->host_name);
            }
        }
    }

    checker.type_params = NULL;
    main_function = freya_checker_find_function(&checker, "main");
    if (main_function == NULL && !options.require_main) {
        /* freya test: no main required, and none is run. */
    } else if (main_function == NULL) {
        freya_checker_diag(&checker, freya_span_make(0, 0, 1, 1),
            FREYA_DIAG_NAME_UNKNOWN_FUNCTION,
             "program has no main function; declare "
             "private function main() -> void: or private function main() -> int:");
    } else {
        diags->current_file = main_function->file;
        if (main_function->type_params.count != 0) {
            freya_checker_diag(&checker, main_function->span,
                FREYA_DIAG_TYPE_MISMATCH,
                 "main must not be generic");
        }
        if (main_function->params.count != 0) {
            freya_checker_diag(&checker, main_function->span,
                FREYA_DIAG_TYPE_MISMATCH,
                 "main must take no parameters");
        }
        if (main_function->is_generator) {
            freya_checker_diag(&checker, main_function->span,
                FREYA_DIAG_TYPE_MISMATCH,
                 "main cannot be a generator function");
        }
        if (main_function->is_async) {
            freya_checker_diag(&checker, main_function->span,
                FREYA_DIAG_CONCURRENCY_ASYNC,
                 "main cannot be an async function; run the future "
                 "explicitly with block_on");
        }
        if (main_function->is_extern || main_function->is_host) {
            freya_checker_diag(&checker, main_function->span,
                FREYA_DIAG_FFI_HOST_DECLARATION,
                 "main cannot be an extern or host function");
        }
        if (main_function->return_type->kind != FREYA_TYPE_VOID &&
            main_function->return_type->kind != FREYA_TYPE_INT) {
            freya_checker_diag(&checker, main_function->span,
                FREYA_DIAG_TYPE_MISMATCH,
                 "main must return void or int");
        }
    }

    /* Concise inferred-return bodies check first, so every
       call site sees the concrete return type. */
    {
        int pass;
        for (pass = 0; pass < 2; pass++) {
            for (i = 0; i < program->functions.count; i++) {
                FreyaFunction *function =
                    (FreyaFunction *)freya_vec_get(
                        &program->functions, i);
                if (!test_block_included(&checker, function)) {
                    continue;
                }
                if (function->body_checked ||
                    (pass == 0) != (function->return_inferred != 0)) {
                    continue;
                }
                function->body_checked = 1;
                checker.extra_type_params = NULL;
                checker.current_class_name = NULL;
                if (!function->is_extern && !function->is_host) {
                    check_function_body(&checker, function);
                }
            }
            for (i = 0; i < program->impls.count; i++) {
                FreyaImplDecl *impl =
                    (FreyaImplDecl *)freya_vec_get(&program->impls, i);
                for (j = 0; j < impl->methods.count; j++) {
                    FreyaFunction *method =
                        (FreyaFunction *)freya_vec_get(
                            &impl->methods, j);
                    if (method->body_checked ||
                        (pass == 0) !=
                            (method->return_inferred != 0)) {
                        continue;
                    }
                    method->body_checked = 1;
                    checker.extra_type_params = &impl->type_params;
                    checker.current_class_name =
                        impl->is_class_body
                            ? impl->receiver->struct_name
                            : NULL;
                    check_function_body(&checker, method);
                }
            }
        }
    }
    checker.current_class_name = NULL;
    checker.extra_type_params = NULL;
    for (i = 0; i < program->traits.count; i++) {
        FreyaTraitDecl *decl =
            (FreyaTraitDecl *)freya_vec_get(&program->traits, i);
        if (decl->is_builtin) {
            continue;
        }
        for (j = 0; j < decl->methods.count; j++) {
            FreyaFunction *method =
                (FreyaFunction *)freya_vec_get(&decl->methods, j);
            FreyaVec saved_params;
            if (!method->has_body) {
                continue;
            }
            /* Default bodies are checked once, abstractly, with
               Self bounded by the trait itself. */
            saved_params = method->type_params;
            method->type_params =
                *freya_checker_trait_context(&checker, decl);
            checker.extra_type_params = NULL;
            check_function_body(&checker, method);
            method->type_params = saved_params;
        }
    }
    checker.extra_type_params = NULL;

    checker.type_params = NULL;
    diags->current_file = NULL;
    return !freya_diag_has_errors(diags);
}

int freya_check(FreyaArena *arena, FreyaProgram *program,
                FreyaDiagList *diags) {
    FreyaCheckOptions options;
    options.include_tests = 0;
    options.entry_tests_only = 0;
    options.require_main = 1;
    return freya_check_with_options(arena, program, diags, options);
}
