#include "checker/internal.h"
#include "freya/c_layout.h"

/* Function checking: signature validation (type parameters,
   extern C ABI mapping, duplicate parameters) and the body
   check that sets up return, yield, and async context.
   Whole-program orchestration in checker_program.c calls
   both for every declared function and method. */

/* C ABI mapping for extern signatures. Scalars map to the C
   types of the same width (integer is int64_t, float is double,
   boolean is _Bool, character is uint32_t), string is a borrowed
   NUL-terminated const char*, ptr is void*, and a callback
   Function type is a C function pointer whose parameters
   and result are integer-class, string, or ptr
   (floating-point callback arguments have no portable
   trampoline and are rejected). */

/* A structure crossing a FOREIGN boundary must declare its
   layout with REPRESENTATION(C), REPRESENTATION(PACKED), or
   REPRESENTATION(TRANSPARENT), and every nested structure
   field reachable from the boundary must declare its own.
   The walk validates the concrete field types: a generic
   structure is checked at its monomorphized instantiation,
   so Wrapper OF string is rejected even though Wrapper OF
   integer crosses. Fields are scalar, pointer, or nested
   represented structures only; heap, reference, dynamic,
   class, string, container, function, and callback fields
   have no declared foreign layout and are rejected. */
typedef struct {
    size_t size;
    size_t align;
    /* Leaves when every leaf is the same float kind (a
       homogeneous float aggregate), else 0. */
    size_t float_leaves;
    FreyaTypeKind float_kind;
} ForeignStructInfo;

static const char *foreign_short_name(const char *name) {
    const char *dot = name != NULL ? strrchr(name, '.') : NULL;
    return dot != NULL ? dot + 1 : (name != NULL ? name : "?");
}

/* Returns 1 when the type has a declared foreign layout.
   With emit set, each rejection is diagnosed once at the
   boundary span; without it, the walk only measures, for
   slot accounting after validation already spoke. */
static int foreign_struct_info(FreyaChecker *checker,
                               const FreyaType *type,
                               FreyaSpan span, const char *path,
                               int depth, int emit,
                               ForeignStructInfo *info) {
    const FreyaStructDecl *decl;
    size_t offset = 0;
    size_t align = 1;
    size_t i;
    int ok = 1;
    memset(info, 0, sizeof *info);
    info->align = 1;
    info->float_kind = FREYA_TYPE_VOID;
    if (type == NULL || type->kind != FREYA_TYPE_STRUCT ||
        depth > 32) {
        if (emit && depth > 32) {
            freya_checker_diag(
                checker, span, FREYA_DIAG_FFI_SIGNATURE,
                "structure nesting at %s is too deep to cross "
                "a FOREIGN boundary",
                path);
        }
        return 0;
    }
    decl = freya_checker_find_struct(checker, type->struct_name);
    if (decl == NULL) {
        if (emit) {
            char name_buffer[160];
            freya_checker_diag(
                checker, span, FREYA_DIAG_FFI_SIGNATURE,
                "%s has type %s, which has no C ABI mapping",
                path,
                freya_type_name(type, name_buffer,
                                sizeof name_buffer));
        }
        return 0;
    }
    if (decl->is_class) {
        if (emit) {
            freya_checker_diag(
                checker, span, FREYA_DIAG_FFI_SIGNATURE,
                "class '%s' at %s cannot cross a FOREIGN "
                "boundary; a class has no declared layout",
                foreign_short_name(decl->name), path);
        }
        return 0;
    }
    if (decl->representation == FREYA_REPR_NONE) {
        if (emit &&
            freya_annotation_find(&decl->annotations,
                                  "REPRESENTATION") == NULL) {
            freya_checker_diag(
                checker, span, FREYA_DIAG_FFI_SIGNATURE,
                "structure '%s' at %s crosses a FOREIGN "
                "boundary but declares no REPRESENTATION "
                "layout",
                foreign_short_name(decl->name), path);
        }
        return 0;
    }
    if (decl->representation == FREYA_REPR_TRANSPARENT &&
        decl->fields.count != 1) {
        /* The annotation validation names the arity. */
        return 0;
    }
    if (type->type_args.count != decl->type_params.count) {
        return 0;
    }
    for (i = 0; i < decl->fields.count; i++) {
        const FreyaStructField *field =
            (const FreyaStructField *)freya_vec_get(
                &decl->fields, i);
        FreyaType *field_type = field->type;
        size_t field_size;
        size_t field_align;
        size_t field_leaves = 0;
        FreyaTypeKind field_float_kind = FREYA_TYPE_VOID;
        char field_path[256];
        if (decl->type_params.count > 0) {
            field_type = freya_checker_substitute_type(
                checker, field->type, &decl->type_params,
                &type->type_args);
        }
        snprintf(field_path, sizeof field_path,
                 "field '%s' of structure '%s'", field->name,
                 foreign_short_name(decl->name));
        if (field->is_reference) {
            if (emit) {
                freya_checker_diag(
                    checker, span, FREYA_DIAG_FFI_SIGNATURE,
                    "%s is a reference field; a reference has "
                    "no foreign layout",
                    field_path);
            }
            ok = 0;
            continue;
        }
        if (field_type->kind == FREYA_TYPE_STRUCT) {
            ForeignStructInfo nested;
            if (!foreign_struct_info(checker, field_type, span,
                                     field_path, depth + 1,
                                     emit, &nested)) {
                ok = 0;
                continue;
            }
            field_size = nested.size;
            field_align = nested.align;
            field_leaves = nested.float_leaves;
            field_float_kind = nested.float_kind;
        } else {
            field_size = freya_c_scalar_size(field_type->kind);
            if (field_size == 0) {
                if (emit) {
                    char name_buffer[160];
                    freya_checker_diag(
                        checker, span, FREYA_DIAG_FFI_SIGNATURE,
                        "%s has type %s, which has no foreign "
                        "layout; fields crossing a FOREIGN "
                        "boundary are scalar, pointer, or a "
                        "nested represented structure",
                        field_path,
                        freya_type_name(field_type, name_buffer,
                                        sizeof name_buffer));
                }
                ok = 0;
                continue;
            }
            field_align = field_size;
            if (field_type->kind == FREYA_TYPE_FLOAT ||
                field_type->kind == FREYA_TYPE_F32) {
                field_leaves = 1;
                field_float_kind = field_type->kind;
            }
        }
        if (decl->representation == FREYA_REPR_C) {
            offset = (offset + field_align - 1) / field_align *
                     field_align;
            if (field_align > align) {
                align = field_align;
            }
        } else if (decl->representation ==
                   FREYA_REPR_TRANSPARENT) {
            align = field_align;
        }
        offset += field_size;
        if (offset > 4096) {
            if (emit) {
                freya_checker_diag(
                    checker, span, FREYA_DIAG_FFI_SIGNATURE,
                    "structure '%s' at %s is larger than %d "
                    "bytes and cannot cross a FOREIGN boundary",
                    foreign_short_name(decl->name), path,
                    FREYA_FOREIGN_STRUCT_MAX_BYTES);
            }
            return 0;
        }
        if (field_leaves == 0) {
            info->float_leaves = 0;
            info->float_kind = FREYA_TYPE_VOID;
        } else if (i == 0 || info->float_kind ==
                                 FREYA_TYPE_VOID) {
            if (i == 0) {
                info->float_leaves = field_leaves;
                info->float_kind = field_float_kind;
            } else if (info->float_leaves != 0) {
                info->float_leaves = 0;
                info->float_kind = FREYA_TYPE_VOID;
            }
        } else if (info->float_kind == field_float_kind &&
                   info->float_leaves != 0) {
            info->float_leaves += field_leaves;
        } else {
            info->float_leaves = 0;
            info->float_kind = FREYA_TYPE_VOID;
        }
    }
    if (!ok) {
        return 0;
    }
    info->align = align;
    info->size = decl->representation == FREYA_REPR_C
                     ? (offset + align - 1) / align * align
                     : offset;
    if (depth == 0 &&
        info->size > FREYA_FOREIGN_STRUCT_MAX_BYTES) {
        if (emit) {
            freya_checker_diag(
                checker, span, FREYA_DIAG_FFI_SIGNATURE,
                "structure '%s' at %s is %zu bytes; a "
                "structure crossing a FOREIGN boundary is at "
                "most %d bytes",
                foreign_short_name(decl->name), path, info->size,
                FREYA_FOREIGN_STRUCT_MAX_BYTES);
        }
        return 0;
    }
    return 1;
}

/* Register slots one foreign parameter occupies, for the
   signature limits: a homogeneous float aggregate takes one
   float slot per leaf, any other structure takes one
   integer slot per eight bytes up to two, and a larger
   structure travels by pointer or on the stack as one
   integer slot at the boundary. */
static void foreign_param_slots(FreyaChecker *checker,
                                const FreyaType *type,
                                size_t *integer_slots,
                                size_t *float_slots) {
    ForeignStructInfo info;
    if (type == NULL) {
        (*integer_slots)++;
        return;
    }
    if (type->kind == FREYA_TYPE_FLOAT ||
        type->kind == FREYA_TYPE_F32) {
        (*float_slots)++;
        return;
    }
    if (type->kind == FREYA_TYPE_STRUCT &&
        foreign_struct_info(checker, type, type->span, "a "
                            "foreign parameter", 0, 0, &info)) {
        if (info.float_leaves >= 1 && info.float_leaves <= 4) {
            *float_slots += info.float_leaves;
        } else if (info.size > 16) {
            (*integer_slots)++;
        } else {
            *integer_slots += (info.size + 7) / 8;
        }
        return;
    }
    (*integer_slots)++;
}

int freya_checker_extern_type_ok(const FreyaType *type, int is_return) {
    size_t i;
    if (type == NULL) {
        return 0;
    }
    switch (type->kind) {
    case FREYA_TYPE_INTEGER:
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
    case FREYA_TYPE_U64:
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_F32:
    case FREYA_TYPE_BOOLEAN:
    case FREYA_TYPE_CHARACTER:
    case FREYA_TYPE_STRING:
    case FREYA_TYPE_PTR:
        return 1;
    case FREYA_TYPE_VOID:
        return is_return;
    case FREYA_TYPE_FUNCTION:
        if (is_return || type->params.count > 6 ||
            type->return_type->binding_is_reference) {
            return 0;
        }
        for (i = 0; i < type->params.count; i++) {
            const FreyaType *param = *(FreyaType *const *)freya_vec_get(
                &type->params, i);
            if (param->binding_is_reference ||
                !freya_checker_extern_type_ok(param, 0) ||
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

void freya_checker_validate_function_signature(FreyaChecker *checker,
                                        FreyaFunction *function) {
    size_t j;
    freya_checker_validate_type_params(checker, &function->type_params, function->name);
    freya_checker_validate_bounds(checker, &function->type_params);
    {
        FreyaVec types;
        size_t t;
        freya_vec_init(&types, sizeof(FreyaType *));
        for (t = 0; t < function->params.count; t++) {
            const FreyaParam *param = (const FreyaParam *)
                freya_vec_get(&function->params, t);
            if (param->type != NULL) {
                FREYA_VEC_PUSH(checker->arena, &types, FreyaType *,
                               param->type);
            }
        }
        if (function->return_type != NULL) {
            FREYA_VEC_PUSH(checker->arena, &types, FreyaType *,
                           function->return_type);
        }
        freya_checker_check_unused_type_params(
            checker, &function->type_params, function->name, &types);
    }
    if (function->name != NULL &&
        (freya_checker_is_builtin_name(function->name) ||
         strcmp(function->name, "Some") == 0 ||
         strcmp(function->name, "None") == 0 ||
         strcmp(function->name, "Success") == 0 ||
         strcmp(function->name, "Failure") == 0 ||
         strcmp(function->name, "Maybe") == 0 ||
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
    freya_checker_validate_type(checker, function->return_type, 1, "a return type");
    if (function->return_annotation_missing &&
        !function->is_constructor) {
        char what[256];
        char prefix[256];
        snprintf(what, sizeof what, "return value of '%s'",
                 function->name == NULL ? "FUNCTION"
                                        : function->name);
        snprintf(prefix, sizeof prefix, "FUNCTION %s(...) RETURNS",
                 function->name == NULL ? "name" : function->name);
        /* The example reads "function f(...) returns: type"; trim
           the colon the generic helper inserts by using a
           dedicated diagnostic instead. */
        {
            char help[768];
            snprintf(help, sizeof help,
                     "write '%s TYPE:' after the parameter list, "
                     "as in 'FUNCTION %s(...) RETURNS IMMUTABLE VALUE integer:'; return "
                     "annotations are required",
                     prefix,
                     function->name == NULL ? "name"
                                            : function->name);
            freya_checker_diag_ex(
                checker, function->span,
                    FREYA_DIAG_TYPE_MISSING_ANNOTATION,
                    "missing type annotation",
                help,
                "missing return type annotation for %s: expected "
                "an explicit 'RETURNS IMMUTABLE VALUE TYPE' annotation, found none",
                what);
        }
    }
    if (function->is_generator &&
        function->return_type->kind != FREYA_TYPE_ITERATOR) {
        char name_buffer[160];
        freya_checker_diag(
            checker, function->span, FREYA_DIAG_TYPE_MISMATCH,
            "generator function '%s' must return Iterator OF T, found %s",
            function->name,
            freya_type_name(function->return_type, name_buffer,
                            sizeof name_buffer));
    }
    if (function->is_async &&
        function->return_type->kind != FREYA_TYPE_FUTURE) {
        char name_buffer[160];
        freya_checker_diag(
            checker, function->span, FREYA_DIAG_CONCURRENCY_ASYNC,
            "asynchronous function '%s' must return Future OF T, found %s",
            function->name,
            freya_type_name(function->return_type, name_buffer,
                            sizeof name_buffer));
    }
    if (function->return_is_reference) {
        freya_checker_reference_kind_allowed(
            checker, function->return_type, function->span,
            "a reference return");
        if (function->is_async) {
            freya_checker_diag(
                checker, function->span,
                FREYA_DIAG_CONCURRENCY_ASYNC,
                "asynchronous function '%s' cannot return a reference; "
                "the place cannot cross the suspension boundary "
                "as a Future element",
                function->name);
        }
        if (function->is_generator) {
            freya_checker_diag(
                checker, function->span, FREYA_DIAG_TYPE_INVALID,
                "generator function '%s' cannot return a "
                "reference; yield values, not places",
                function->name);
        }
        if (function->is_foreign) {
            freya_checker_diag(
                checker, function->span, FREYA_DIAG_FFI_SIGNATURE,
                "foreign function '%s' cannot return a reference; "
                "a reference has no C ABI mapping and is not a "
                "pointer",
                function->name);
        }
        if (function->is_native) {
            freya_checker_diag(
                checker, function->span,
                FREYA_DIAG_FFI_NATIVE_DECLARATION,
                "native function '%s' cannot return a reference; "
                "the native boundary passes values",
                function->name);
        }
        if (function->is_constructor) {
            freya_checker_diag(
                checker, function->span, FREYA_DIAG_TYPE_INVALID,
                "a constructor cannot return a reference; it "
                "returns the new instance",
                function->name);
        }
    }
    /* Parameter types are validated, and type aliases
       expanded, before the reference and FOREIGN checks
       below: an alias for a SHARED container, a callback
       containing one, or any other type without a C ABI
       mapping is rejected at the declaration in its expanded
       exact form. */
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
                snprintf(prefix, sizeof prefix, "%s %s %s%s",
                         param->is_mutable ? "MUTABLE" : "IMMUTABLE",
                         param->is_reference ? "REFERENCE" : "VALUE",
                         param->is_shadow ? "SHADOW " : "",
                         param->name);
                freya_checker_diag_missing_annotation(
                    checker, param->span, what, NULL, prefix, "");
            } else {
                freya_checker_diag_ex(
                    checker, param->span,
                        FREYA_DIAG_TYPE_MISSING_ANNOTATION,
                        "missing type annotation",
                    "annotate it, as in 'name: integer'",
                    "cannot infer the type of parameter '%s'; "
                    "annotate it, as in '%s: integer'",
                    param->name, param->name);
            }
            param->type = freya_checker_make_type(
                checker, FREYA_TYPE_INTEGER, param->span);
        }
        freya_checker_validate_type(checker, param->type, 0, "a parameter");
        if (param->default_value != NULL) {
            FreyaExpr *value = param->default_value;
            FreyaTypeKind literal_kind = FREYA_TYPE_ERROR;
            if (value->kind == FREYA_EXPR_INTEGER) {
                literal_kind = value->literal_kind;
            } else if (value->kind == FREYA_EXPR_FLOAT) {
                literal_kind = value->literal_kind;
            } else if (value->kind == FREYA_EXPR_BOOLEAN) {
                literal_kind = FREYA_TYPE_BOOLEAN;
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
                       value->left->kind == FREYA_EXPR_INTEGER) {
                literal_kind = FREYA_TYPE_INTEGER;
            } else if (value->kind == FREYA_EXPR_UNARY &&
                       value->op == FREYA_OP_NEG &&
                       value->left->kind == FREYA_EXPR_FLOAT) {
                literal_kind = FREYA_TYPE_FLOAT;
            }
            if (literal_kind == FREYA_TYPE_ERROR) {
                freya_checker_diag(
                    checker, value->span, FREYA_DIAG_TYPE_MISMATCH,
                    "default value for parameter '%s' must be a "
                    "literal (numeric, boolean, string, or [])",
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
    {
        size_t r;
        for (r = 0; r < function->params.count; r++) {
            const FreyaParam *param = (const FreyaParam *)
                freya_vec_get(&function->params, r);
            if (!param->is_reference) {
                continue;
            }
            freya_checker_reference_kind_allowed(
                checker, param->type, param->span,
                "a reference parameter");
            if (param->default_value != NULL) {
                freya_checker_diag(
                    checker, param->span, FREYA_DIAG_TYPE_INVALID,
                    "reference parameter '%s' cannot have a "
                    "default value; a default is a temporary, "
                    "not a place",
                    param->name);
            }
            if (param->is_variadic) {
                freya_checker_diag(
                    checker, param->span, FREYA_DIAG_TYPE_INVALID,
                    "reference parameter '%s' cannot be variadic; "
                    "the collected array holds values, not places",
                    param->name);
            }
            if (function->is_foreign) {
                freya_checker_diag(
                    checker, param->span, FREYA_DIAG_FFI_SIGNATURE,
                    "foreign parameter '%s' cannot be a reference; "
                    "a reference has no C ABI mapping and is not "
                    "a pointer (use pointer for foreign memory)",
                    param->name);
            }
            if (function->is_native) {
                freya_checker_diag(
                    checker, param->span,
                    FREYA_DIAG_FFI_NATIVE_DECLARATION,
                    "native parameter '%s' cannot be a reference; "
                    "the native boundary passes values",
                    param->name);
            }
            if (r == 0 && param->is_mutable &&
                strcmp(param->name, "SELF") == 0) {
                freya_checker_diag(
                    checker, param->span, FREYA_DIAG_TYPE_INVALID,
                    "mutable reference self is meaningless: "
                    "reference self already allows mutation, and "
                    "the receiver binding is the caller's, not "
                    "the method's to rebind");
            }
        }
    }
    if (function->is_foreign) {
        size_t e;
        if (function->type_params.count > 0) {
            freya_checker_diag(
                checker, function->span, FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                "foreign function '%s' cannot be generic; the C ABI "
                "has one concrete signature",
                function->name);
        }
        if (function->params.count > 12) {
            freya_checker_diag(
                checker, function->span, FREYA_DIAG_FFI_SIGNATURE,
                "foreign function '%s' has %zu parameters; the FFI "
                "supports at most 12",
                function->name, function->params.count);
        }
        if (function->is_foreign_variadic &&
            function->params.count == 0) {
            freya_checker_diag(
                checker, function->span, FREYA_DIAG_FFI_SIGNATURE,
                "variadic foreign function '%s' needs at least "
                "one fixed parameter, as in C",
                function->name);
        }
        if (function->is_foreign_variadic &&
            function->params.count > 6) {
            freya_checker_diag(
                checker, function->span, FREYA_DIAG_FFI_SIGNATURE,
                "variadic foreign function '%s' has %zu fixed "
                "parameters; the FFI supports at most 6",
                function->name, function->params.count);
        }
        {
            size_t float_params = 0;
            size_t integer_params = 0;
            for (e = 0; e < function->params.count; e++) {
                const FreyaParam *param =
                    (const FreyaParam *)freya_vec_get(
                        &function->params, e);
                foreign_param_slots(checker, param->type,
                                    &integer_params,
                                    &float_params);
            }
            if (float_params > 8 || integer_params > 12) {
                freya_checker_diag(
                    checker, function->span, FREYA_DIAG_FFI_SIGNATURE,
                    "foreign function '%s' has %zu integer-class "
                    "and %zu float-class parameters; the FFI "
                    "supports at most 12 integer-class "
                    "and 8 float-class",
                    function->name, integer_params, float_params);
            }
        }
        for (e = 0; e < function->params.count; e++) {
            const FreyaParam *param = (const FreyaParam *)freya_vec_get(
                &function->params, e);
            if (param->is_variadic || param->default_value != NULL ||
                param->is_mutable) {
                freya_checker_diag(
                    checker, param->span, FREYA_DIAG_FFI_SIGNATURE,
                    "foreign parameter '%s' cannot be variadic, "
                    "defaulted, or mutable variable; write a trailing ... for "
                    "a variadic C function",
                    param->name);
            }
            if (param->type != NULL &&
                param->type->kind == FREYA_TYPE_STRUCT) {
                char path[256];
                ForeignStructInfo info;
                snprintf(path, sizeof path,
                         "foreign parameter '%s'", param->name);
                (void)foreign_struct_info(
                    checker, param->type, param->span, path, 0,
                    1, &info);
            } else if (!freya_checker_extern_type_ok(
                           param->type, 0)) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, param->span, FREYA_DIAG_FFI_SIGNATURE,
                    "foreign parameter '%s' has type %s, which has "
                    "no C ABI mapping; use integer, i32, u32, u64, "
                    "float, f32, boolean, character, string, pointer, a "
                    "structure declaring a REPRESENTATION layout, "
                    "or a callback Function type",
                    param->name,
                    freya_type_name(param->type, name_buffer,
                                    sizeof name_buffer));
            }
        }
        if (function->return_type != NULL &&
            function->return_type->kind == FREYA_TYPE_STRUCT) {
            char path[256];
            ForeignStructInfo info;
            snprintf(path, sizeof path,
                     "the return type of foreign function '%s'",
                     function->name);
            (void)foreign_struct_info(
                checker, function->return_type, function->span,
                path, 0, 1, &info);
#if defined(_WIN32) && defined(_M_ARM64)
            /* MSVC on ARM64 has no inline assembly for the
               indirect-result register, so a structure
               returned by hidden pointer is a plain error on
               this platform instead of a wrong call. */
            if (info.size > 16) {
                freya_checker_diag(
                    checker, function->span,
                    FREYA_DIAG_FFI_SIGNATURE,
                    "foreign function '%s' returns a %zu-byte "
                    "structure; on Windows ARM64 a returned "
                    "structure is at most 16 bytes",
                    function->name, info.size);
            }
#endif
        } else if (!freya_checker_extern_type_ok(
                       function->return_type, 1)) {
            char name_buffer[160];
            freya_checker_diag(
                checker, function->span, FREYA_DIAG_FFI_SIGNATURE,
                "foreign function '%s' returns %s, which has no C "
                "ABI mapping; use void, integer, i32, u32, u64, float, "
                "f32, boolean, character, string, pointer, or a "
                "structure declaring a REPRESENTATION layout",
                function->name,
                freya_type_name(function->return_type, name_buffer,
                                sizeof name_buffer));
        }
        if (function->foreign_library == NULL ||
            function->foreign_library[0] == '\0' ||
            function->foreign_symbol == NULL ||
            function->foreign_symbol[0] == '\0') {
            freya_checker_diag(
                checker, function->span, FREYA_DIAG_FFI_SIGNATURE,
                "foreign function '%s' needs a non-empty library "
                "and symbol",
                function->name);
        }
    }
    if (function->is_native) {
        size_t h;
        if (function->type_params.count > 0) {
            freya_checker_diag(
                checker, function->span, FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                "native function '%s' cannot be generic; the native "
                "callback has one concrete signature",
                function->native_name != NULL ? function->native_name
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
                    "native parameter '%s' cannot be variadic, "
                    "defaulted, or mutable variable; the native callback "
                    "receives exactly the declared parameters",
                    param->name);
            }
        }
    }
}

void freya_checker_check_function_body(FreyaChecker *checker,
                                FreyaFunction *function) {
    size_t j;
    size_t mark;
    int definitely_returns;
    /* Inside an async body, return produces the Future element;
       the declared Future OF T is the call-site type. */
    checker->return_type =
        function->is_async &&
                function->return_type->kind == FREYA_TYPE_FUTURE
            ? function->return_type->elem
            : function->return_type;
    checker->yield_type =
        function->is_generator &&
                function->return_type->kind == FREYA_TYPE_ITERATOR
            ? function->return_type->elem
            : NULL;
    checker->return_is_reference = function->return_is_reference;
    checker->in_async = function->is_async;
    checker->in_unsafe = 0;
    checker->in_stdlib_module = function->in_stdlib_module;
    checker->function_name = function->name;
    checker->current_file = function->file;
    checker->current_package = function->package_root;
    checker->current_module = function->module_name;
    checker->type_params = &function->type_params;
    checker->diags->current_file = function->file;
    freya_checker_symbols_truncate(checker, 0);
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
        freya_checker_declare_symbol_shadow(
            checker, param->name, local_type, param->is_mutable,
            param->is_reference, param->is_shadow, param->span,
            &param->is_captured, NULL);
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
        freya_checker_constructor_begin(checker, function);
        {
            int written_returns =
                freya_checker_check_block(checker, &written);
            freya_checker_constructor_end(checker, function,
                                          written_returns);
        }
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
    freya_checker_check_ownership(checker, function);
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
