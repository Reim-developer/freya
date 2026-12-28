#include "checker/internal.h"

/* Construction checking: new Type(args) field and channel
   constructors, enum variant construction, and the zero value
   an omitted constructor field takes. The expression dispatch
   in checker_expr.c enters through
   freya_checker_check_enum_variant. */

/* Whether a field omitted from a constructor takes a defined
   zero value: numeric/boolean/character zero, empty string/array/map/set,
   0..0 range, tuple of zeros, struct of zeros, Maybe None, and
   an enum whose first variant is unit or carries a zero payload.
   dynamic, function, Iterator, Result, and bare type parameter fields
   have no zero; the constructor must take a matching parameter.
   Recursive declarations terminate through the seen list: a type
   already being expanded is not zeroable by recursion alone,
   except through Maybe, which is None without expanding. */
int freya_checker_type_has_zero(FreyaChecker *checker, const FreyaType *type,
                         const char *const *seen, size_t seen_count) {
    size_t i;
    if (type == NULL) {
        return 0;
    }
    switch (type->kind) {
    case FREYA_TYPE_INTEGER:
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
    case FREYA_TYPE_U64:
    case FREYA_TYPE_F32:
    case FREYA_TYPE_CHARACTER:
    case FREYA_TYPE_BOOLEAN:
    case FREYA_TYPE_STRING:
    case FREYA_TYPE_ARRAY:
    case FREYA_TYPE_MAP:
    case FREYA_TYPE_SET:
    case FREYA_TYPE_RANGE:
        return 1;
    case FREYA_TYPE_TUPLE:
        for (i = 0; i < type->params.count; i++) {
            if (!freya_checker_type_has_zero(
                    checker,
                    *(FreyaType *const *)freya_vec_get(&type->params, i),
                    seen, seen_count)) {
                return 0;
            }
        }
        return 1;
    case FREYA_TYPE_STRUCT: {
        const FreyaStructDecl *decl =
            freya_checker_find_struct(checker, type->struct_name);
        const char *seen_next[32];
        if (decl == NULL || seen_count >= 32) {
            return 0;
        }
        for (i = 0; i < seen_count; i++) {
            if (strcmp(seen[i], decl->name) == 0) {
                return 0;
            }
        }
        for (i = 0; i < seen_count; i++) {
            seen_next[i] = seen[i];
        }
        seen_next[seen_count] = decl->name;
        for (i = 0; i < decl->fields.count; i++) {
            const FreyaStructField *field =
                (const FreyaStructField *)freya_vec_get(&decl->fields, i);
            FreyaType *field_type = field->type;
            if (decl->type_params.count > 0 &&
                type->type_args.count == decl->type_params.count) {
                field_type = freya_checker_substitute_type(
                    checker, field_type, &decl->type_params,
                    &type->type_args);
            }
            if (!freya_checker_type_has_zero(checker, field_type, seen_next,
                               seen_count + 1)) {
                return 0;
            }
        }
        return 1;
    }
    case FREYA_TYPE_ENUM: {
        const FreyaEnumDecl *decl =
            freya_checker_find_enum(checker, type->struct_name);
        const FreyaEnumVariant *variant;
        const char *seen_next[32];
        if (decl == NULL || decl->variants.count == 0 ||
            seen_count >= 32) {
            return 0;
        }
        if (strcmp(decl->name, "Maybe") == 0) {
            return 1;
        }
        if (strcmp(decl->name, "Result") == 0) {
            return 0;
        }
        for (i = 0; i < seen_count; i++) {
            if (strcmp(seen[i], decl->name) == 0) {
                return 0;
            }
        }
        for (i = 0; i < seen_count; i++) {
            seen_next[i] = seen[i];
        }
        seen_next[seen_count] = decl->name;
        variant = (const FreyaEnumVariant *)freya_vec_get(
            &decl->variants, 0);
        if (variant->payload == NULL) {
            return 1;
        }
        {
            FreyaType *payload = variant->payload;
            if (decl->type_params.count > 0 &&
                type->type_args.count == decl->type_params.count) {
                payload = freya_checker_substitute_type(
                    checker, payload, &decl->type_params,
                    &type->type_args);
            }
            return freya_checker_type_has_zero(checker, payload, seen_next,
                                 seen_count + 1);
        }
    }
    default:
        return 0;
    }
}


/* Whether the class declares a constructor at all. A
   constructor lookup can fail on a wrong type-argument
   count even though one exists; falling back to field
   construction then re-diagnoses the same root error as a
   field construction and invents a private-fields error. */
static int class_has_constructor(FreyaChecker *checker,
                                 const char *class_name) {
    size_t i;
    size_t j;
    for (i = 0; i < checker->program->implement_blocks.count; i++) {
        const FreyaImplementDecl *implement =
            (const FreyaImplementDecl *)freya_vec_get(
                &checker->program->implement_blocks, i);
        if (!implement->is_class_body ||
            implement->receiver->struct_name == NULL ||
            strcmp(implement->receiver->struct_name, class_name) != 0) {
            continue;
        }
        for (j = 0; j < implement->methods.count; j++) {
            const FreyaFunction *method =
                (const FreyaFunction *)freya_vec_get(
                    &implement->methods, j);
            if (method->is_constructor) {
                return 1;
            }
        }
    }
    return 0;
}

static void check_constructor_args(FreyaChecker *checker,
                                   FreyaExpr *expr) {
    size_t i;
    for (i = 0; i < expr->args.count; i++) {
        freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, i),
            NULL);
    }
}

/* new Type(args) on a struct, or on a class with no public
   constructor(): positional arguments fill fields in
   declaration order and named arguments fill fields by name.
   The node becomes the construction the rest of the
   pipeline already checks, keeping is_new_expr so the
   construction path can phrase the private-field diagnostic
   for a class with no constructor. */
static FreyaType *check_field_constructor(
    FreyaChecker *checker, FreyaExpr *expr,
    const FreyaStructDecl *decl) {
    size_t i;
    size_t positional = 0;
    FreyaVec fields;
    freya_checker_annotation_use_site(
        checker, expr->span, &decl->annotations, "TYPE",
        decl->name, decl->name);
    freya_vec_init(&fields, sizeof(FreyaFieldInit));
    for (i = 0; i < expr->args.count; i++) {
        FreyaExpr *arg =
            *(FreyaExpr **)freya_vec_get(&expr->args, i);
        const char *arg_name =
            i < expr->arg_names.count
                ? *(const char *const *)freya_vec_get(
                      &expr->arg_names, i)
                : NULL;
        FreyaFieldInit init;
        memset(&init, 0, sizeof init);
        init.span = arg->span;
        init.value = arg;
        if (arg_name != NULL) {
            init.name = arg_name;
        } else if (positional < decl->fields.count) {
            const FreyaStructField *field =
                (const FreyaStructField *)freya_vec_get(
                    &decl->fields, positional);
            init.name = field->name;
            positional++;
        } else {
            char help[256];
            snprintf(help, sizeof help,
                     "'%s' has %zu field(s); remove the extra "
                     "argument or name the field it sets",
                     decl->name, decl->fields.count);
            freya_checker_diag_ex(
                checker, arg->span,
                    FREYA_DIAG_CONSTRUCTOR_INVALID, "unexpected argument", help,
                "too many arguments to constructor of '%s': "
                "expected at most %zu field argument(s), found %zu",
                decl->name, decl->fields.count, expr->args.count);
            freya_checker_check_expr(checker, arg, NULL);
            continue;
        }
        FREYA_VEC_PUSH(checker->arena, &fields, FreyaFieldInit,
                       init);
    }
    expr->kind = FREYA_EXPR_CONSTRUCTION;
    expr->text = decl->name;
    expr->fields = fields;
    expr->args.count = 0;
    expr->arg_names.count = 0;
    return freya_checker_check_expr(checker, expr, NULL);
}


/* Channel construction: NEW Channel OF T(capacity: value)
   with the capacity written explicitly as a named argument:
   unbounded for an unbounded queue, 0 for a rendezvous
   channel, a positive capacity bounds the queue. The node
   becomes the internal channel primitive call carrying the
   capacity (a distinct primitive for unbounded, so no written
   capacity value can spell it); the node text marks the
   synthesized call so the primitive checker can tell it from a
   written builtin::channel(...). */
static FreyaType *check_channel_construction(
    FreyaChecker *checker, FreyaExpr *expr, FreyaType *expected) {
    FreyaExpr *name_expr;
    FreyaExpr *capacity = NULL;
    int unbounded = 0;
    if (expr->type_args.count != 1) {
        freya_checker_diag_ex(
            checker, expr->span, FREYA_DIAG_TYPE_ARGUMENT_COUNT,
            "channel element type is explicit",
            "write 'NEW Channel OF integer(capacity: unbounded)' "
            "with the element type",
            "channel construction expects exactly one element "
            "type argument, found %zu",
            expr->type_args.count);
    }
    if (expr->args.count == 1 && expr->arg_names.count == 1) {
        const char *arg_name =
            *(const char *const *)freya_vec_get(&expr->arg_names, 0);
        if (arg_name != NULL && strcmp(arg_name, "capacity") == 0) {
            capacity = *(FreyaExpr **)freya_vec_get(&expr->args, 0);
        }
    }
    if (capacity == NULL) {
        freya_checker_diag_ex(
            checker, expr->span, FREYA_DIAG_ARG_COUNT,
            "channel capacity is explicit",
            "write 'NEW Channel OF T(capacity: unbounded)', "
            "'NEW Channel OF T(capacity: 0)' for a rendezvous "
            "channel, or 'NEW Channel OF T(capacity: 16)' for a "
            "bounded channel",
            "NEW Channel OF T expects exactly one named argument "
            "'capacity', found %zu arguments",
            expr->args.count);
        check_constructor_args(checker, expr);
        return freya_checker_error_type(checker, expr->span);
    }
    if (capacity->kind == FREYA_EXPR_NAME && capacity->text != NULL &&
        strcmp(capacity->text, "unbounded") == 0 &&
        freya_checker_find_symbol(checker, "unbounded") == NULL) {
        unbounded = 1;
        expr->args.count = 0;
        expr->arg_names.count = 0;
    } else {
        expr->arg_names.count = 0;
    }
    name_expr = (FreyaExpr *)freya_arena_alloc(checker->arena,
                                               sizeof *name_expr);
    memset(name_expr, 0, sizeof *name_expr);
    name_expr->kind = FREYA_EXPR_NAME;
    name_expr->span = expr->span;
    name_expr->text = unbounded ? "channel_unbounded"
                                : "channel";
    name_expr->core_method = -1;
    name_expr->variant_index = (size_t)-1;
    freya_vec_init(&name_expr->args, sizeof(FreyaExpr *));
    freya_vec_init(&name_expr->fields, sizeof(FreyaFieldInit));
    freya_vec_init(&name_expr->type_args, sizeof(FreyaType *));
    freya_vec_init(&name_expr->arms, sizeof(FreyaMatchArm));
    freya_vec_init(&name_expr->captures, sizeof(FreyaCapture));
    freya_vec_init(&name_expr->arg_names, sizeof(const char *));
    freya_vec_init(&name_expr->interp_parts,
                   sizeof(FreyaInterpPart));
    freya_vec_init(&name_expr->dynamic_vtable,
                   sizeof(FreyaDynamicVtableEntry));
    expr->kind = FREYA_EXPR_CALL;
    expr->left = name_expr;
    expr->module_alias = "builtin";
    expr->resolved_name = NULL;
    expr->text = "channel";
    expr->is_new_expr = 0;
    return freya_checker_check_std_call(checker, expr, expected);
}

FreyaType *freya_checker_check_enum_variant(FreyaChecker *checker, FreyaExpr *expr,
                                     FreyaType *expected) {
    /* A binding that shadows a builtin variant with SHADOW
       reads as the binding: the parser cannot tell Some the
       binding from Some the variant, so a live scoped symbol
       of that name wins here, bare as a name and with
       parentheses as a call of the binding. The variant
       stays available qualified, as Maybe::Some. */
    if (expr->bare_builtin_variant &&
        expr->module_alias == NULL && expr->text != NULL &&
        expr->resolved_name != NULL &&
        ((strcmp(expr->resolved_name, "Maybe") == 0 &&
          (strcmp(expr->text, "Some") == 0 ||
           strcmp(expr->text, "None") == 0)) ||
         (strcmp(expr->resolved_name, "Result") == 0 &&
          (strcmp(expr->text, "Success") == 0 ||
           strcmp(expr->text, "Failure") == 0))) &&
        freya_checker_find_symbol(checker, expr->text) != NULL) {
        if (expr->qualified_call || expr->type_args.count > 0) {
            FreyaExpr *name_expr =
                (FreyaExpr *)freya_arena_alloc(
                    checker->arena, sizeof *name_expr);
            memset(name_expr, 0, sizeof *name_expr);
            name_expr->kind = FREYA_EXPR_NAME;
            name_expr->span = expr->span;
            name_expr->text = expr->text;
            name_expr->core_method = -1;
            name_expr->variant_index = (size_t)-1;
            freya_vec_init(&name_expr->args,
                           sizeof(FreyaExpr *));
            freya_vec_init(&name_expr->fields,
                           sizeof(FreyaFieldInit));
            freya_vec_init(&name_expr->type_args,
                           sizeof(FreyaType *));
            freya_vec_init(&name_expr->arms,
                           sizeof(FreyaMatchArm));
            freya_vec_init(&name_expr->captures,
                           sizeof(FreyaCapture));
            freya_vec_init(&name_expr->arg_names,
                           sizeof(const char *));
            freya_vec_init(&name_expr->interp_parts,
                           sizeof(FreyaInterpPart));
            freya_vec_init(&name_expr->dynamic_vtable,
                           sizeof(FreyaDynamicVtableEntry));
            expr->kind = FREYA_EXPR_CALL;
            expr->left = name_expr;
            expr->resolved_name = NULL;
            expr->qualified_call = 0;
        } else {
            expr->kind = FREYA_EXPR_NAME;
            expr->resolved_name = NULL;
        }
        return freya_checker_check_expr(checker, expr, expected);
    }
    const FreyaStructDecl *class_decl =
        freya_checker_find_struct(checker, expr->resolved_name);
    if (class_decl == NULL && expr->text != NULL &&
        strcmp(expr->text, "NEW") == 0 &&
        expr->resolved_name != NULL) {
        /* A type alias to a struct or class constructs the
           aliased type: new Alias(...) is new Target(...). */
        const FreyaAliasDecl *alias =
            (const FreyaAliasDecl *)freya_checker_find_decl(
                &checker->alias_index, &checker->program->aliases,
                expr->resolved_name);
        if (alias != NULL && alias->type != NULL &&
            alias->type->kind == FREYA_TYPE_STRUCT &&
            alias->type->struct_name != NULL) {
            {
                class_decl = freya_checker_find_struct(
                    checker, alias->type->struct_name);
                if (class_decl != NULL) {
                    expr->resolved_name = class_decl->name;
                    if (expr->type_args.count == 0) {
                        expr->type_args = alias->type->type_args;
                    }
                }
            }
        }
    }
    int is_constructor = expr->text != NULL &&
                         strcmp(expr->text, "NEW") == 0;
    if (is_constructor && !expr->is_new_expr) {
        const char *short_name = expr->resolved_name == NULL
                                     ? "Type"
                                     : expr->resolved_name;
        const char *dot = strrchr(short_name, '.');
        char help[256];
        if (dot != NULL) {
            short_name = dot + 1;
        }
        snprintf(help, sizeof help,
                 "compare with the grammar in the language "
                 "reference");
        freya_checker_diag_ex(
            checker, expr->span,
                FREYA_DIAG_PARSE_UNEXPECTED,
                "not a constructor expression",
            help,
            "'%s::NEW(...)' is not a constructor expression",
            short_name);
        expr->is_new_expr = 1;
    }
    if (class_decl == NULL && expr->module_alias == NULL &&
        expr->resolved_name != NULL &&
        strcmp(expr->resolved_name, "Channel") == 0 &&
        is_constructor) {
        return check_channel_construction(checker, expr, expected);
    }
    if (class_decl != NULL) {
        /* Type::name(...) on a struct/class: a static method call
           for classes, diagnosed otherwise. Transforms in place
           to an ordinary call of the lowered Receiver.name
           function, keeping the class type arguments for the
           monomorphizer. */
        FreyaType *receiver;
        FreyaMethodMatch match;
        FreyaVec params;
        const char *internal_name = NULL;
        FreyaExpr *name_expr;
        size_t i;
        if (expr->module_alias != NULL) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_MODULE_NOT_FOUND,
                               "unknown module '%s'",
                               expr->module_alias);
        }
        if (!class_decl->is_class) {
            if (is_constructor) {
                return check_field_constructor(checker, expr,
                                               class_decl);
            }
            {
                char help[256];
                snprintf(help, sizeof help,
                         "construct it with 'NEW %s(...)'",
                         class_decl->name);
                freya_checker_diag_ex(
                    checker, expr->span,
                        FREYA_DIAG_CONSTRUCTOR_INVALID, "not a class", help,
                    "'%s' is a structure, not a class or enumeration; :: "
                    "calls are enumeration variants or class static "
                    "methods",
                    class_decl->name);
            }
            check_constructor_args(checker, expr);
            return freya_checker_error_type(checker, expr->span);
        }
        receiver = freya_checker_make_type(checker, FREYA_TYPE_STRUCT,
                                           expr->span);
        receiver->struct_name = class_decl->name;
        receiver->type_args = expr->type_args;
        if (class_decl->type_params.count == 0 &&
            expr->type_args.count > 0) {
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                               "class '%s' is not generic",
                               class_decl->name);
        }
        if (class_decl->type_params.count > 0 &&
            expr->type_args.count != class_decl->type_params.count) {
            freya_checker_diag(
                checker, expr->span,
                FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                "generic class '%s' requires %zu explicit type argument(s), as in NEW %s OF integer(...), found %zu",
                class_decl->name, class_decl->type_params.count,
                class_decl->name, expr->type_args.count);
        }
        for (i = 0; i < expr->type_args.count; i++) {
            freya_checker_validate_type(
                checker,
                *(FreyaType **)freya_vec_get(&expr->type_args, i), 0,
                "a type argument");
        }
        if (expr->type_args.count ==
            class_decl->type_params.count) {
            freya_checker_check_bounds(
                checker, &class_decl->type_params,
                &expr->type_args, expr->span, class_decl->name);
        }
        {
            FreyaVec overload_candidates;
            if (!is_constructor &&
                freya_checker_method_overload_candidates(
                    checker, receiver, expr->text, 1,
                    &overload_candidates) > 0) {
                const FreyaOverloadCandidate *chosen =
                    freya_checker_resolve_overload(
                        checker, expr, &overload_candidates,
                        expr->text, receiver, 1);
                if (chosen == NULL) {
                    return freya_checker_error_type(checker,
                                                    expr->span);
                }
                match.implement = chosen->implement;
                match.method = chosen->function;
                if (!freya_checker_method_accessible(
                        checker, match.implement, match.method,
                        class_decl->name)) {
                    freya_checker_diag_private_member(
                        checker, expr->span, "static method",
                        class_decl->name, expr->text,
                        match.method->is_class_member);
                }
                freya_checker_method_signature(
                    checker, &match, &params, &internal_name);
                expr->callee_function = match.method;
        expr->is_reference_result = match.method->return_is_reference;
                expr->is_reference_result =
                    match.method->return_is_reference;
                freya_checker_annotation_use_site(
                    checker, expr->span,
                    &match.method->annotations, "METHOD",
                    expr->text, internal_name);
                name_expr = (FreyaExpr *)freya_arena_alloc(
                    checker->arena, sizeof *name_expr);
                memset(name_expr, 0, sizeof *name_expr);
                name_expr->kind = FREYA_EXPR_NAME;
                name_expr->span = expr->span;
                name_expr->text = internal_name;
                freya_vec_init(&name_expr->args,
                               sizeof(FreyaExpr *));
                freya_vec_init(&name_expr->fields,
                               sizeof(FreyaFieldInit));
                freya_vec_init(&name_expr->type_args,
                               sizeof(FreyaType *));
                freya_vec_init(&name_expr->arms,
                               sizeof(FreyaMatchArm));
                freya_vec_init(&name_expr->captures,
                               sizeof(FreyaCapture));
                freya_vec_init(&name_expr->arg_names,
                               sizeof(const char *));
                freya_vec_init(&name_expr->interp_parts,
                               sizeof(FreyaInterpPart));
                freya_vec_init(&name_expr->dynamic_vtable,
                               sizeof(FreyaDynamicVtableEntry));
                name_expr->core_method = -1;
                name_expr->variant_index = (size_t)-1;
                expr->kind = FREYA_EXPR_CALL;
                expr->is_new_expr = 0;
                expr->left = name_expr;
                expr->module_alias = NULL;
                expr->resolved_name = internal_name;
                /* The class type arguments stay: they
                   instantiate the chosen member. */
                return freya_checker_overload_substituted(
                    checker, chosen, match.method->return_type);
            }
        }
        if (!freya_checker_find_method(checker, receiver, expr->text,
                                       &match)) {
            if (is_constructor &&
                class_has_constructor(checker, class_decl->name)) {
                /* A constructor exists but did not match
                   (the wrong type-argument count above is
                   the known cause, already reported):
                   field construction would only cascade. */
                check_constructor_args(checker, expr);
                return freya_checker_error_type(checker,
                                                expr->span);
            }
            if (is_constructor) {
                /* A class with no public constructor() is
                   constructed from its fields, like a
                   struct. */
                return check_field_constructor(checker, expr,
                                               class_decl);
            }
            {
                char help[256];
                snprintf(help, sizeof help,
                         "construct it with 'NEW %s(...)' or call "
                         "an instance method on a value",
                         class_decl->name);
                freya_checker_diag_ex(
                    checker, expr->span,
                        FREYA_DIAG_CONSTRUCTOR_INVALID, "no such static method",
                    help, "class '%s' has no static method '%s'",
                    class_decl->name, expr->text);
            }
            check_constructor_args(checker, expr);
            return freya_checker_error_type(checker, expr->span);
        }
        if (!match.method->is_static) {
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_CONSTRUCTOR_INVALID,
                "method '%s' of class '%s' is not static; call it "
                "on a value, as in value.%s(...)",
                expr->text, class_decl->name, expr->text);
            for (i = 0; i < expr->args.count; i++) {
                freya_checker_check_expr(
                    checker,
                    *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
            }
            return freya_checker_error_type(checker, expr->span);
        }
        if (!freya_checker_method_accessible(checker, match.implement,
                                             match.method,
                                             class_decl->name) &&
            !(is_constructor && checker->in_stdlib_module &&
              match.method->in_stdlib_module)) {
            /* A private constructor is factory-only for user
               code. Inside std, a sibling class must build
               the handle types its operations return
               (TcpListener::accept builds a TcpStream,
               Command::spawn builds a Child) and those
               constructors are private so an arbitrary integer
               is never a socket or a child; std modules
               already carry the builtin:: privilege, and
               this is the same boundary. A user module is
               never stamped in_stdlib_module, so it cannot
               reach this arm. */
            freya_checker_diag_private_member(
                checker, expr->span,
                match.method->is_constructor ? "constructor"
                                             : "static method",
                class_decl->name,
                match.method->is_constructor ? "constructor"
                                             : expr->text,
                match.method->is_class_member);
        }
        freya_checker_method_signature(checker, &match, &params,
                                       &internal_name);
        expr->callee_function = match.method;
        freya_checker_annotation_use_site(
            checker, expr->span, &match.method->annotations,
            is_constructor ? "CONSTRUCTOR" : "METHOD",
            is_constructor ? class_decl->name : expr->text,
            internal_name);
        freya_checker_annotation_use_site(
            checker, expr->span, &class_decl->annotations,
            "TYPE", class_decl->name, class_decl->name);
        freya_checker_normalize_args(checker, expr, &match.method->params,
                                     0, &class_decl->type_params,
                                     &expr->type_args,
                                     is_constructor ? "constructor"
                                                    : "static method",
                                     expr->text, 0);
        name_expr = (FreyaExpr *)freya_arena_alloc(checker->arena,
                                                   sizeof *name_expr);
        memset(name_expr, 0, sizeof *name_expr);
        name_expr->kind = FREYA_EXPR_NAME;
        name_expr->span = expr->span;
        name_expr->text = internal_name;
        freya_vec_init(&name_expr->args, sizeof(FreyaExpr *));
        freya_vec_init(&name_expr->fields, sizeof(FreyaFieldInit));
        freya_vec_init(&name_expr->type_args, sizeof(FreyaType *));
        freya_vec_init(&name_expr->arms, sizeof(FreyaMatchArm));
        freya_vec_init(&name_expr->captures, sizeof(FreyaCapture));
        freya_vec_init(&name_expr->arg_names, sizeof(const char *));
        freya_vec_init(&name_expr->interp_parts,
                       sizeof(FreyaInterpPart));
        freya_vec_init(&name_expr->dynamic_vtable,
                       sizeof(FreyaDynamicVtableEntry));
        name_expr->core_method = -1;
        name_expr->variant_index = (size_t)-1;
        expr->kind = FREYA_EXPR_CALL;
        expr->is_new_expr = 0;
        expr->left = name_expr;
        expr->module_alias = NULL;
        expr->resolved_name = internal_name;
        if (class_decl->type_params.count > 0 &&
            expr->type_args.count == class_decl->type_params.count) {
            return freya_checker_substitute_type(
                checker, match.method->return_type,
                &class_decl->type_params, &expr->type_args);
        }
        if (class_decl->type_params.count > 0) {
            return freya_checker_error_type(checker, expr->span);
        }
        return match.method->return_type;
    }
    if (is_constructor) {
        const FreyaEnumDecl *enum_decl =
            freya_checker_find_enum(checker, expr->resolved_name);
        const char *name = expr->resolved_name == NULL
                               ? "?"
                               : expr->resolved_name;
        if (expr->module_alias != NULL) {
            freya_checker_diag_ex(
                checker, expr->span,
                    FREYA_DIAG_MODULE_NOT_FOUND, "unknown module",
                "import the module first, as in 'IMPORT std::strings FROM std AS strings'",
                "unknown module '%s'", expr->module_alias);
        }
        if (enum_decl != NULL) {
            char help[256];
            const char *variant = "Variant";
            if (enum_decl->variants.count > 0) {
                variant = ((const FreyaEnumVariant *)
                               freya_vec_get(&enum_decl->variants, 0))
                              ->name;
            }
            snprintf(help, sizeof help,
                     "construct a variant instead, as in "
                     "'%s::%s(...)'",
                     name, variant);
            freya_checker_diag_ex(
                checker, expr->span,
                    FREYA_DIAG_CONSTRUCTOR_INVALID, "enumeration has no constructor",
                help,
                "'%s' is an enumeration and has no constructor; expected "
                "a structure or class after 'NEW', found an enumeration",
                name);
        } else if (freya_checker_is_type_param(checker, name)) {
            freya_checker_diag_ex(
                checker, expr->span, FREYA_DIAG_TYPE_MISMATCH, "type parameter",
                "construct a concrete structure or class type, or "
                "pass a factory function that builds the value",
                "cannot construct type parameter '%s' with 'NEW'; "
                "expected a concrete structure or class type",
                name);
        } else {
            const char *suggestion =
                freya_checker_suggest_type(checker, name);
            char help[256];
            if (suggestion != NULL) {
                snprintf(help, sizeof help,
                         "did you mean 'NEW %s(...)'?",
                         suggestion);
            } else {
                snprintf(help, sizeof help,
                         "declare a structure or class named '%s' or "
                         "import the module that declares it",
                         name);
            }
            freya_checker_diag_ex(
                checker, expr->span,
                    FREYA_DIAG_CONSTRUCTOR_INVALID, "unknown type", help,
                "unknown type '%s' in constructor expression; "
                "expected a structure or class after 'NEW'",
                name);
        }
        check_constructor_args(checker, expr);
        return freya_checker_error_type(checker, expr->span);
    }
    freya_checker_reject_named_args(checker, expr, "an enumeration variant");
    const FreyaEnumDecl *decl;
    const FreyaEnumVariant *variant = NULL;
    FreyaType *result;
    FreyaType *prechecked_payload = NULL;
    size_t i;
    if (expr->module_alias != NULL) {
        freya_checker_diag(checker, expr->span,
            FREYA_DIAG_MODULE_NOT_FOUND, "unknown module '%s'",
             expr->module_alias);
    }
    decl = freya_checker_find_enum(checker, expr->resolved_name);
    if (decl == NULL) {
        freya_checker_diag(checker, expr->span,
            FREYA_DIAG_NAME_UNKNOWN_TYPE, "unknown enumeration '%s'",
             expr->resolved_name == NULL ? "?" : expr->resolved_name);
        for (i = 0; i < expr->args.count; i++) {
            freya_checker_check_expr(checker,
                       *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
        }
        return freya_checker_error_type(checker, expr->span);
    }
    /* Context inference: Some(x)/None against an annotated
       Maybe OF T takes T from the annotation. Explicit type
       arguments always win and are checked against the context by
       the caller. */
    if (expr->type_args.count == 0 && decl->type_params.count > 0 &&
        expected != NULL && expected->kind == FREYA_TYPE_ENUM &&
        expected->struct_name != NULL &&
        strcmp(expected->struct_name, decl->name) == 0 &&
        expected->type_args.count == decl->type_params.count) {
        for (i = 0; i < expected->type_args.count; i++) {
            FREYA_VEC_PUSH(checker->arena, &expr->type_args, FreyaType *,
                           *(FreyaType **)freya_vec_get(
                               &expected->type_args, i));
        }
    }
    /* Payload inference for a one-parameter enum whose variant
       payload is exactly that parameter: Some(2) is Maybe OF integer
       even without an annotated context. */
    if (expr->type_args.count == 0 && decl->type_params.count == 1 &&
        expr->args.count == 1) {
        const char *param = *(const char *const *)freya_vec_get(
            &decl->type_params, 0);
        for (i = 0; i < decl->variants.count; i++) {
            const FreyaEnumVariant *candidate =
                (const FreyaEnumVariant *)freya_vec_get(&decl->variants, i);
            if (strcmp(candidate->name, expr->text) == 0 &&
                candidate->payload != NULL &&
                candidate->payload->kind == FREYA_TYPE_PARAM &&
                candidate->payload->struct_name != NULL &&
                strcmp(candidate->payload->struct_name, param) == 0) {
                FreyaExpr *arg =
                    *(FreyaExpr **)freya_vec_get(&expr->args, 0);
                prechecked_payload =
                    freya_checker_check_expr(checker, arg, NULL);
                FREYA_VEC_PUSH(checker->arena, &expr->type_args, FreyaType *,
                               prechecked_payload);
                break;
            }
        }
    }
    if (decl->type_params.count == 0 && expr->type_args.count > 0) {
        freya_checker_diag(checker, expr->span,
            FREYA_DIAG_TYPE_ARGUMENT_COUNT,
            "enumeration '%s' is not generic", decl->name);
    }
    if (decl->type_params.count > 0 &&
        expr->type_args.count != decl->type_params.count) {
        freya_checker_diag(checker, expr->span,
             FREYA_DIAG_TYPE_ARGUMENT_COUNT,
             "generic enumeration '%s' requires %zu explicit type argument(s) or an annotated context, found %zu",
             decl->name, decl->type_params.count, expr->type_args.count);
    }
    for (i = 0; i < expr->type_args.count; i++) {
        freya_checker_validate_type(
            checker,
            *(FreyaType **)freya_vec_get(&expr->type_args, i),
            decl->is_builtin && i == 0 &&
                strcmp(decl->name, "Result") == 0,
            "a type argument");
    }
    if (expr->type_args.count == decl->type_params.count) {
        freya_checker_check_bounds(checker, &decl->type_params,
                                   &expr->type_args, expr->span,
                                   decl->name);
    }
    for (i = 0; i < decl->variants.count; i++) {
        const FreyaEnumVariant *candidate =
            (const FreyaEnumVariant *)freya_vec_get(&decl->variants, i);
        if (strcmp(candidate->name, expr->text) == 0) {
            variant = candidate;
            expr->variant_index = i;
            break;
        }
    }
    if (variant != NULL) {
        freya_checker_annotation_use_site(
            checker, expr->span, &variant->annotations,
            "VARIANT", variant->name, NULL);
        freya_checker_annotation_use_site(
            checker, expr->span, &decl->annotations, "TYPE",
            decl->name, decl->name);
    }
    if (variant == NULL) {
        const char *names[64];
        char display_name[160];
        size_t name_count = decl->variants.count < 64
                                ? decl->variants.count
                                : 64;
        const char *suggestion;
        size_t k;
        for (k = 0; k < name_count; k++) {
            names[k] = ((const FreyaEnumVariant *)freya_vec_get(
                            &decl->variants, k))
                           ->name;
        }
        suggestion = freya_checker_suggest_candidate(
            expr->text, names, name_count);
        if (suggestion != NULL) {
            char help[192];
            snprintf(help, sizeof help, "did you mean '%s'?",
                     suggestion);
            freya_checker_diag_ex(
                checker, expr->span,
                    FREYA_DIAG_NAME_UNKNOWN_MEMBER, "no such variant", help,
                "enumeration '%s' has no variant '%s'",
                freya_display_qualified_name(
                    decl->name, display_name,
                    sizeof display_name),
                expr->text);
        } else {
            freya_checker_diag_ex(
                checker, expr->span,
                    FREYA_DIAG_NAME_UNKNOWN_MEMBER, "no such variant", NULL,
                "enumeration '%s' has no variant '%s'",
                freya_display_qualified_name(
                    decl->name, display_name,
                    sizeof display_name),
                expr->text);
        }
        for (i = 0; i < expr->args.count; i++) {
            freya_checker_check_expr(checker,
                       *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
        }
        return freya_checker_error_type(checker, expr->span);
    }
    if (variant->payload == NULL) {
        if (expr->args.count != 0) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_ARG_COUNT,
                 "variant '%s' takes no payload, found %zu argument(s)",
                 expr->text, expr->args.count);
        }
        for (i = 0; i < expr->args.count; i++) {
            freya_checker_check_expr(checker,
                       *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
        }
    } else {
        FreyaType *payload = variant->payload;
        if (decl->type_params.count > 0 &&
            expr->type_args.count == decl->type_params.count) {
            payload = freya_checker_substitute_type(checker, payload,
                                      &decl->type_params,
                                      &expr->type_args);
        } else if (decl->type_params.count > 0) {
            payload =
                freya_checker_error_type(checker, expr->span);
        }
        if (expr->args.count == 0 && payload->kind == FREYA_TYPE_VOID) {
            /* A void payload is written with no argument:
               Success() is the Result OF void AND E success value,
               as None is the absent Maybe value. A void
               expression argument is also accepted, so generic
               code constructing Success(value) keeps working
               when the success type is void. */
        } else if (expr->args.count != 1) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_ARG_COUNT,
                 "variant '%s' takes one payload argument, found %zu",
                 expr->text, expr->args.count);
            for (i = 0; i < expr->args.count; i++) {
                freya_checker_check_expr(checker,
                           *(FreyaExpr **)freya_vec_get(&expr->args, i),
                           NULL);
            }
        } else {
            FreyaExpr *arg =
                *(FreyaExpr **)freya_vec_get(&expr->args, 0);
            FreyaType *actual = prechecked_payload != NULL
                                    ? prechecked_payload
                                    : freya_checker_check_expr(checker, arg,
                                                               payload);
            freya_checker_expect_type(checker, arg->span, payload, actual,
                        "variant payload type mismatch");
        }
    }
    if (decl->type_params.count > 0 &&
        expr->type_args.count != decl->type_params.count) {
        expr->resolved_name = decl->name;
        return freya_checker_error_type(checker, expr->span);
    }
    result = freya_checker_make_type(checker, FREYA_TYPE_ENUM, expr->span);
    result->struct_name = decl->name;
    for (i = 0; i < expr->type_args.count &&
                i < decl->type_params.count;
         i++) {
        FREYA_VEC_PUSH(checker->arena, &result->type_args, FreyaType *,
                       *(FreyaType **)freya_vec_get(&expr->type_args, i));
    }
    expr->resolved_name = decl->name;
    return result;
}
