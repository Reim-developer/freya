#include "checker/internal.h"

/* Expression checking: operators, enum construction, and the
   check_expr dispatch. Calls live in checker_call.c, methods
   in checker_method.c, statements in checker_stmt.c. */

static int scalar_equality_type(FreyaChecker *checker, const FreyaType *type) {
    size_t i;
    if (freya_kind_is_numeric(type->kind) ||
        type->kind == FREYA_TYPE_BOOL || type->kind == FREYA_TYPE_STRING ||
        type->kind == FREYA_TYPE_CHAR ||
        type->kind == FREYA_TYPE_RANGE) {
        return 1;
    }
    if (type->kind == FREYA_TYPE_TUPLE) {
        for (i = 0; i < type->params.count; i++) {
            if (!scalar_equality_type(
                    checker,
                    *(FreyaType *const *)freya_vec_get(&type->params, i))) {
                return 0;
            }
        }
        return 1;
    }
    if (type->kind == FREYA_TYPE_ENUM) {
        const FreyaEnumDecl *decl = freya_checker_find_enum(checker, type->struct_name);
        if (decl == NULL) {
            return 0;
        }
        for (i = 0; i < decl->variants.count; i++) {
            const FreyaEnumVariant *variant =
                (const FreyaEnumVariant *)freya_vec_get(&decl->variants, i);
            if (variant->payload != NULL) {
                FreyaType *payload = variant->payload;
                if (decl->type_params.count > 0 &&
                    type->type_args.count == decl->type_params.count) {
                    payload = freya_checker_substitute_type(checker, payload,
                                              &decl->type_params,
                                              &type->type_args);
                }
                if (!scalar_equality_type(checker, payload)) {
                    return 0;
                }
            }
        }
        return 1;
    }
    return 0;
}

/* Result type of a binary operator on already-checked operands, or
   an error type with a diagnostic. Shared by binary expressions and
   compound assignment. */
FreyaType *freya_checker_binary_result_type(FreyaChecker *checker, FreyaOp op,
                                     FreyaType *left, FreyaType *right,
                                     FreyaSpan span) {
    char left_name[160];
    char right_name[160];
    if (left->kind == FREYA_TYPE_ERROR || right->kind == FREYA_TYPE_ERROR) {
        return freya_checker_error_type(checker, span);
    }
    switch (op) {
    case FREYA_OP_AND:
    case FREYA_OP_OR:
        if (left->kind != FREYA_TYPE_BOOL ||
            right->kind != FREYA_TYPE_BOOL) {
            freya_checker_diag(checker, span, FREYA_DIAG_TYPE_OPERATOR,
                 "logical operators require bool operands, found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
        }
        return freya_checker_make_type(checker, FREYA_TYPE_BOOL, span);
    case FREYA_OP_EQ:
    case FREYA_OP_NE:
        if (freya_type_equal(left, right) &&
            (left->kind == FREYA_TYPE_MAP ||
             left->kind == FREYA_TYPE_SET) &&
            left->type_args.count > 0 &&
            (left->kind == FREYA_TYPE_SET ||
             (left->type_args.count == 2 &&
              scalar_equality_type(
                  checker,
                  *(FreyaType **)freya_vec_get(&left->type_args,
                                               1))))) {
            return freya_checker_make_type(checker, FREYA_TYPE_BOOL,
                                           span);
        }
        if (!freya_type_equal(left, right) ||
            !scalar_equality_type(checker, left)) {
            freya_checker_diag(checker, span, FREYA_DIAG_TYPE_OPERATOR,
                 "equality requires two values of the same scalar, "
                 "range, or scalar-payload enum type, found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
        }
        return freya_checker_make_type(checker, FREYA_TYPE_BOOL, span);
    case FREYA_OP_LT:
    case FREYA_OP_LE:
    case FREYA_OP_GT:
    case FREYA_OP_GE:
        if (!freya_type_equal(left, right) ||
            (!freya_kind_is_numeric(left->kind) &&
             left->kind != FREYA_TYPE_STRING &&
             left->kind != FREYA_TYPE_CHAR)) {
            freya_checker_diag(checker, span, FREYA_DIAG_TYPE_OPERATOR,
                 "comparison requires two numeric operands of the "
                 "same type or two strings, found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
        }
        return freya_checker_make_type(checker, FREYA_TYPE_BOOL, span);
    case FREYA_OP_IN:
    case FREYA_OP_NOT_IN:
        if (right->kind == FREYA_TYPE_ARRAY) {
            if (!freya_type_equal(left, right->elem) ||
                !scalar_equality_type(checker, left)) {
                freya_checker_diag(checker, span, FREYA_DIAG_TYPE_OPERATOR,
                     "membership in an array requires an element of the "
                     "array element type with scalar equality, found %s "
                     "in %s",
                     freya_type_name(left, left_name, sizeof left_name),
                     freya_type_name(right, right_name, sizeof right_name));
            }
        } else if (right->kind == FREYA_TYPE_STRING) {
            if (left->kind != FREYA_TYPE_STRING &&
                left->kind != FREYA_TYPE_CHAR) {
                freya_checker_diag(checker, span, FREYA_DIAG_TYPE_OPERATOR,
                     "membership in a string requires a string "
                     "substring or a char, found %s",
                     freya_type_name(left, left_name, sizeof left_name));
            }
        } else if (right->kind == FREYA_TYPE_MAP ||
                   right->kind == FREYA_TYPE_SET) {
            FreyaType *key = right->type_args.count > 0
                                 ? *(FreyaType **)freya_vec_get(
                                       &right->type_args, 0)
                                 : NULL;
            if (key == NULL || !freya_type_equal(left, key)) {
                freya_checker_diag(
                    checker, span, FREYA_DIAG_TYPE_OPERATOR,
                    "membership in a %s requires a %s, found %s",
                    right->kind == FREYA_TYPE_MAP ? "map" : "set",
                    right->kind == FREYA_TYPE_MAP ? "key" : "element",
                    freya_type_name(left, left_name,
                                    sizeof left_name));
            }
        } else if (right->kind == FREYA_TYPE_RANGE) {
            if (left->kind != FREYA_TYPE_INT) {
                freya_checker_diag(checker, span, FREYA_DIAG_TYPE_OPERATOR,
                     "membership in a range requires an int, found %s",
                     freya_type_name(left, left_name, sizeof left_name));
            }
        } else {
            freya_checker_diag(checker, span, FREYA_DIAG_TYPE_OPERATOR,
                 "membership requires an array, string, range, map, "
                 "or set on the right, found %s",
                 freya_type_name(right, right_name, sizeof right_name));
        }
        return freya_checker_make_type(checker, FREYA_TYPE_BOOL, span);
    case FREYA_OP_BIT_AND:
    case FREYA_OP_BIT_OR:
    case FREYA_OP_BIT_XOR:
        if (!freya_kind_is_integer(left->kind) ||
            !freya_type_equal(left, right)) {
            freya_checker_diag(checker, span, FREYA_DIAG_TYPE_OPERATOR,
                 "bitwise operators require two integer operands of "
                 "the same type, found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
            return freya_checker_error_type(checker, span);
        }
        return left;
    case FREYA_OP_SHL:
    case FREYA_OP_SHR:
        /* The shift count is an int or the shifted type itself. */
        if (!freya_kind_is_integer(left->kind) ||
            (right->kind != FREYA_TYPE_INT &&
             !freya_type_equal(left, right))) {
            freya_checker_diag(checker, span, FREYA_DIAG_TYPE_OPERATOR,
                 "shift requires an integer value and an int or "
                 "same-type count, found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
            return freya_checker_error_type(checker, span);
        }
        return left;
    case FREYA_OP_ADD:
        if ((left->kind == FREYA_TYPE_STRING ||
             left->kind == FREYA_TYPE_CHAR) &&
            (right->kind == FREYA_TYPE_STRING ||
             right->kind == FREYA_TYPE_CHAR) &&
            (left->kind == FREYA_TYPE_STRING ||
             right->kind == FREYA_TYPE_STRING)) {
            return freya_checker_make_type(checker, FREYA_TYPE_STRING, span);
        }
        /* fall through */
    case FREYA_OP_SUB:
    case FREYA_OP_DIV:
    case FREYA_OP_POW:
    case FREYA_OP_FLOOR_DIV:
        if (!freya_type_equal(left, right) ||
            !freya_kind_is_numeric(left->kind)) {
            freya_checker_diag(checker, span, FREYA_DIAG_TYPE_OPERATOR,
                 "arithmetic requires two numeric operands of the "
                 "same type (no implicit conversion), found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
            return freya_checker_error_type(checker, span);
        }
        return left;
    case FREYA_OP_MUL:
        if ((left->kind == FREYA_TYPE_STRING &&
             right->kind == FREYA_TYPE_INT) ||
            (left->kind == FREYA_TYPE_INT &&
             right->kind == FREYA_TYPE_STRING)) {
            return freya_checker_make_type(checker, FREYA_TYPE_STRING, span);
        }
        if (!freya_type_equal(left, right) ||
            !freya_kind_is_numeric(left->kind)) {
            freya_checker_diag(checker, span, FREYA_DIAG_TYPE_OPERATOR,
                 "multiplication requires two numeric operands of "
                 "the same type, or a string and an int repeat "
                 "count, found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
            return freya_checker_error_type(checker, span);
        }
        return left;
    case FREYA_OP_MOD:
        if (!freya_kind_is_integer(left->kind) ||
            !freya_type_equal(left, right)) {
            freya_checker_diag(checker, span, FREYA_DIAG_TYPE_OPERATOR,
                 "%% requires two integer operands of the same "
                 "type, found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
            return freya_checker_error_type(checker, span);
        }
        return left;
    default:
        return freya_checker_error_type(checker, span);
    }
}

static FreyaType *check_binary(FreyaChecker *checker, FreyaExpr *expr) {
    FreyaType *left = freya_checker_check_expr(checker, expr->left, NULL);
    FreyaType *right = freya_checker_check_expr(checker, expr->right, NULL);
    const char *trait_name = NULL;
    const char *method_name = NULL;
    FreyaTraitMethodMatch tmatch;
    /* Operator overloading through the builtin traits. Builtin
       scalar/string/range semantics keep precedence because trait
       dispatch only applies to struct, enum, and abstract
       receivers; an Eq impl on a scalar-payload enum therefore
       wins over builtin enum equality. */
    if ((left->kind == FREYA_TYPE_STRUCT ||
         left->kind == FREYA_TYPE_ENUM ||
         left->kind == FREYA_TYPE_PARAM) &&
        freya_type_equal(left, right) &&
        freya_checker_operator_trait(expr->op, &trait_name,
                                     &method_name) &&
        freya_checker_find_trait_method_in(checker, left, trait_name,
                                           method_name, &tmatch)) {
        freya_checker_annotate_trait_dispatch(checker, expr, &tmatch,
                                              left, method_name);
        if (expr->op == FREYA_OP_EQ || expr->op == FREYA_OP_NE ||
            expr->op == FREYA_OP_LT || expr->op == FREYA_OP_LE ||
            expr->op == FREYA_OP_GT || expr->op == FREYA_OP_GE) {
            return freya_checker_make_type(checker, FREYA_TYPE_BOOL,
                                           expr->span);
        }
        return left;
    }
    return freya_checker_binary_result_type(checker, expr->op, left, right, expr->span);
}


int freya_checker_check_block(FreyaChecker *checker, FreyaVec *body);


/* Whether a field omitted from a constructor takes a defined
   zero value: numeric/bool/char zero, empty string/array/map/set,
   0..0 range, tuple of zeros, struct of zeros, Option None, and
   an enum whose first variant is unit or carries a zero payload.
   dyn, function, Iterator, Result, and bare type parameter fields
   have no zero; the constructor must take a matching parameter.
   Recursive declarations terminate through the seen list: a type
   already being expanded is not zeroable by recursion alone,
   except through Option, which is None without expanding. */
static int type_has_zero(FreyaChecker *checker, const FreyaType *type,
                         const char *const *seen, size_t seen_count) {
    size_t i;
    if (type == NULL) {
        return 0;
    }
    switch (type->kind) {
    case FREYA_TYPE_INT:
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
    case FREYA_TYPE_U64:
    case FREYA_TYPE_F32:
    case FREYA_TYPE_CHAR:
    case FREYA_TYPE_BOOL:
    case FREYA_TYPE_STRING:
    case FREYA_TYPE_ARRAY:
    case FREYA_TYPE_MAP:
    case FREYA_TYPE_SET:
    case FREYA_TYPE_RANGE:
        return 1;
    case FREYA_TYPE_TUPLE:
        for (i = 0; i < type->params.count; i++) {
            if (!type_has_zero(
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
            if (!type_has_zero(checker, field_type, seen_next,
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
        if (strcmp(decl->name, "Option") == 0) {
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
            return type_has_zero(checker, payload, seen_next,
                                 seen_count + 1);
        }
    }
    default:
        return 0;
    }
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

/* new Type(args) on a struct, or on a class without init:
   positional arguments fill fields in declaration order and
   named arguments fill fields by name. The node becomes the
   struct literal the rest of the pipeline already checks,
   keeping is_new_expr so the literal path can phrase the
   private-field diagnostic for a class with no constructor. */
static FreyaType *check_field_constructor(
    FreyaChecker *checker, FreyaExpr *expr,
    const FreyaStructDecl *decl) {
    size_t i;
    size_t positional = 0;
    FreyaVec fields;
    freya_checker_annotation_use_site(
        checker, expr->span, &decl->annotations, "type",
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
    expr->kind = FREYA_EXPR_STRUCT_LITERAL;
    expr->text = decl->name;
    expr->fields = fields;
    expr->args.count = 0;
    expr->arg_names.count = 0;
    return freya_checker_check_expr(checker, expr, NULL);
}


/* Channel construction: new Channel<T>(capacity) with the
   capacity written explicitly (0 is a rendezvous channel, a
   positive capacity bounds the queue), or
   Channel<T>::unbounded() for an unbounded queue. The node
   becomes the internal channel primitive call carrying the
   capacity (a distinct primitive for unbounded, so no written
   capacity value can spell it); the node text marks the
   synthesized call so the primitive checker can tell it from a
   written builtin::channel(...). */
static FreyaType *check_channel_construction(
    FreyaChecker *checker, FreyaExpr *expr, FreyaType *expected,
    int unbounded) {
    FreyaExpr *name_expr;
    size_t i;
    if (expr->type_args.count == 0 && unbounded &&
        expected != NULL && expected->kind == FREYA_TYPE_CHANNEL &&
        expected->elem != NULL) {
        FREYA_VEC_PUSH(checker->arena, &expr->type_args, FreyaType *,
                       freya_checker_clone_type(checker,
                                                expected->elem));
    }
    if (expr->type_args.count != 1) {
        freya_checker_diag_ex(
            checker, expr->span, FREYA_DIAG_TYPE_ARGUMENT_COUNT,
            "channel element type is explicit",
            unbounded ? "write 'Channel<int>::unbounded()' with the "
                        "element type, or annotate the binding as "
                        "Channel<int>"
                      : "write 'new Channel<int>(capacity)' with "
                        "the element type",
            "channel construction expects exactly one element "
            "type argument, found %zu",
            expr->type_args.count);
    }
    for (i = 0; i < expr->arg_names.count; i++) {
        if (*(const char *const *)freya_vec_get(&expr->arg_names,
                                                i) != NULL) {
            freya_checker_diag(checker, expr->span,
                               FREYA_DIAG_ARG_NAMED,
                               "channel construction takes no named "
                               "arguments");
            break;
        }
    }
    if (unbounded) {
        if (expr->args.count != 0) {
            freya_checker_diag_ex(
                checker, expr->span, FREYA_DIAG_ARG_COUNT,
                "unbounded takes no capacity",
                "write 'new Channel<T>(capacity)' for a bounded "
                "or rendezvous channel",
                "Channel::unbounded() takes no arguments, found "
                "%zu",
                expr->args.count);
            check_constructor_args(checker, expr);
        }
        expr->args.count = 0;
        expr->arg_names.count = 0;
    } else if (expr->args.count != 1) {
        freya_checker_diag_ex(
            checker, expr->span, FREYA_DIAG_ARG_COUNT,
            "channel capacity is explicit",
            "write 'new Channel<T>(0)' for a rendezvous channel, "
            "'new Channel<T>(capacity)' for a bounded channel, "
            "or 'Channel<T>::unbounded()' for an unbounded one",
            "new Channel<T>(capacity) expects exactly one "
            "capacity argument, found %zu",
            expr->args.count);
        check_constructor_args(checker, expr);
        return freya_checker_error_type(checker, expr->span);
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
    freya_vec_init(&name_expr->dyn_vtable,
                   sizeof(FreyaDynVtableEntry));
    expr->kind = FREYA_EXPR_CALL;
    expr->left = name_expr;
    expr->module_alias = "builtin";
    expr->resolved_name = NULL;
    expr->text = "channel";
    expr->is_new_expr = 0;
    return freya_checker_check_std_call(checker, expr, expected);
}

static FreyaType *check_enum_variant(FreyaChecker *checker, FreyaExpr *expr,
                                     FreyaType *expected) {
    const FreyaStructDecl *class_decl =
        freya_checker_find_struct(checker, expr->resolved_name);
    if (class_decl == NULL && expr->text != NULL &&
        strcmp(expr->text, "new") == 0 &&
        expr->resolved_name != NULL) {
        /* A type alias to a struct or class constructs the
           aliased type: new Alias(...) is new Target(...). */
        size_t a;
        for (a = 0; a < checker->program->aliases.count; a++) {
            const FreyaAliasDecl *alias =
                (const FreyaAliasDecl *)freya_vec_get(
                    &checker->program->aliases, a);
            if (alias->name != NULL &&
                strcmp(alias->name, expr->resolved_name) == 0 &&
                alias->type != NULL &&
                alias->type->kind == FREYA_TYPE_STRUCT &&
                alias->type->struct_name != NULL) {
                class_decl = freya_checker_find_struct(
                    checker, alias->type->struct_name);
                if (class_decl != NULL) {
                    expr->resolved_name = class_decl->name;
                    if (expr->type_args.count == 0) {
                        expr->type_args = alias->type->type_args;
                    }
                }
                break;
            }
        }
    }
    int is_constructor = expr->text != NULL &&
                         strcmp(expr->text, "new") == 0;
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
                 "write 'new %s(...)' instead of '%s::new(...)'",
                 short_name, short_name);
        freya_checker_diag_ex(
            checker, expr->span,
                FREYA_DIAG_PARSE_REMOVED_SPELLING,
                "removed constructor spelling",
            help,
            "the '%s::new(...)' constructor spelling was removed; "
            "constructors are written 'new %s(...)'",
            short_name, short_name);
        expr->is_new_expr = 1;
    }
    if (class_decl == NULL && expr->module_alias == NULL &&
        expr->resolved_name != NULL &&
        strcmp(expr->resolved_name, "Channel") == 0 &&
        (is_constructor ||
         (expr->text != NULL &&
          strcmp(expr->text, "unbounded") == 0))) {
        return check_channel_construction(checker, expr, expected,
                                          !is_constructor);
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
                         "construct it with 'new %s(...)' or a "
                         "struct literal '%s { field: value }'",
                         class_decl->name, class_decl->name);
                freya_checker_diag_ex(
                    checker, expr->span,
                        FREYA_DIAG_CONSTRUCTOR_INVALID, "not a class", help,
                    "'%s' is a struct, not a class or enum; :: "
                    "calls are enum variants or class static "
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
                checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
                "generic class '%s' requires %zu explicit type "
                "argument(s), as in new %s<int>(...), found %zu",
                class_decl->name, class_decl->type_params.count,
                class_decl->name, expr->type_args.count);
        }
        for (i = 0; i < expr->type_args.count; i++) {
            freya_checker_validate_type(
                checker,
                *(FreyaType **)freya_vec_get(&expr->type_args, i), 0,
                "a type argument");
        }
        freya_checker_check_bounds(checker, &class_decl->type_params,
                                   &expr->type_args, expr->span,
                                   class_decl->name);
        if (!freya_checker_find_method(checker, receiver, expr->text,
                                       &match)) {
            if (is_constructor) {
                /* A class without init is constructed from its
                   fields, like a struct. */
                return check_field_constructor(checker, expr,
                                               class_decl);
            }
            {
                char help[256];
                snprintf(help, sizeof help,
                         "construct it with 'new %s(...)' or call "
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
        if (!freya_checker_method_accessible(checker, match.impl,
                                             match.method,
                                             class_decl->name)) {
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
            is_constructor ? "constructor" : "method",
            is_constructor ? class_decl->name : expr->text,
            internal_name);
        freya_checker_annotation_use_site(
            checker, expr->span, &class_decl->annotations,
            "type", class_decl->name, class_decl->name);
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
        freya_vec_init(&name_expr->dyn_vtable,
                       sizeof(FreyaDynVtableEntry));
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
                "import the module first, as in 'import "
                "path as alias'",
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
                    FREYA_DIAG_CONSTRUCTOR_INVALID, "enum has no constructor",
                help,
                "'%s' is an enum and has no constructor; expected "
                "a struct or class after 'new', found an enum",
                name);
        } else if (freya_checker_is_type_param(checker, name)) {
            freya_checker_diag_ex(
                checker, expr->span, FREYA_DIAG_TYPE_MISMATCH, "type parameter",
                "construct a concrete struct or class type, or "
                "pass a factory function that builds the value",
                "cannot construct type parameter '%s' with 'new'; "
                "expected a concrete struct or class type",
                name);
        } else {
            const char *suggestion =
                freya_checker_suggest_type(checker, name);
            char help[256];
            if (suggestion != NULL) {
                snprintf(help, sizeof help,
                         "did you mean 'new %s(...)'?",
                         suggestion);
            } else {
                snprintf(help, sizeof help,
                         "declare a struct or class named '%s' or "
                         "import the module that declares it",
                         name);
            }
            freya_checker_diag_ex(
                checker, expr->span,
                    FREYA_DIAG_CONSTRUCTOR_INVALID, "unknown type", help,
                "unknown type '%s' in constructor expression; "
                "expected a struct or class after 'new'",
                name);
        }
        check_constructor_args(checker, expr);
        return freya_checker_error_type(checker, expr->span);
    }
    freya_checker_reject_named_args(checker, expr, "an enum variant");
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
            FREYA_DIAG_NAME_UNKNOWN_TYPE, "unknown enum '%s'",
             expr->resolved_name == NULL ? "?" : expr->resolved_name);
        for (i = 0; i < expr->args.count; i++) {
            freya_checker_check_expr(checker,
                       *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
        }
        return freya_checker_error_type(checker, expr->span);
    }
    /* Context inference: Some(x)/None against an annotated
       Option<T> takes T from the annotation. Explicit type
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
       payload is exactly that parameter: Some(2) is Option<int>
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
            "enum '%s' is not generic", decl->name);
    }
    if (decl->type_params.count > 0 &&
        expr->type_args.count != decl->type_params.count) {
        freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
             "generic enum '%s' requires %zu explicit type "
             "argument(s) or an annotated context, found %zu",
             decl->name, decl->type_params.count, expr->type_args.count);
    }
    for (i = 0; i < expr->type_args.count; i++) {
        freya_checker_validate_type(checker,
                      *(FreyaType **)freya_vec_get(&expr->type_args, i), 0,
                      "a type argument");
    }
    freya_checker_check_bounds(checker, &decl->type_params,
                               &expr->type_args, expr->span, decl->name);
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
            "variant", variant->name, NULL);
        freya_checker_annotation_use_site(
            checker, expr->span, &decl->annotations, "type",
            decl->name, decl->name);
    }
    if (variant == NULL) {
        const char *names[64];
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
                "enum '%s' has no variant '%s'; did you mean "
                "'%s'?",
                decl->name, expr->text, suggestion);
        } else {
            freya_checker_diag_ex(
                checker, expr->span,
                    FREYA_DIAG_NAME_UNKNOWN_MEMBER, "no such variant", NULL,
                "enum '%s' has no variant '%s'", decl->name,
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
        }
        if (expr->args.count != 1) {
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
    result = freya_checker_make_type(checker, FREYA_TYPE_ENUM, expr->span);
    result->struct_name = decl->name;
    for (i = 0; i < expr->type_args.count; i++) {
        FREYA_VEC_PUSH(checker->arena, &result->type_args, FreyaType *,
                       *(FreyaType **)freya_vec_get(&expr->type_args, i));
    }
    expr->resolved_name = decl->name;
    return result;
}

/* Finds an impl method for a receiver type. A generic impl matches
   a concrete receiver of the same declaration; the caller supplies
   explicit type arguments for impl plus method parameters. */
static FreyaType *check_expr_inner(FreyaChecker *checker, FreyaExpr *expr,
                                   FreyaType *expected) {
    FreyaType *result;
    size_t i;
    switch (expr->kind) {
    case FREYA_EXPR_INT:
        if ((expr->literal_kind == FREYA_TYPE_INT &&
             expr->int_value >= 0 &&
             expr->uint_value > (uint64_t)INT64_MAX) ||
            (expr->literal_kind == FREYA_TYPE_I32 &&
             expr->int_value > INT32_MAX)) {
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_TYPE_INVALID,
                "integer literal is too large for its type; the "
                "minimum value is written with a leading '-'");
        }
        result = freya_checker_make_type(
            checker,
            expr->literal_kind == FREYA_TYPE_VOID ? FREYA_TYPE_INT
                                                  : expr->literal_kind,
            expr->span);
        break;
    case FREYA_EXPR_FLOAT:
        result = freya_checker_make_type(
            checker,
            expr->literal_kind == FREYA_TYPE_VOID ? FREYA_TYPE_FLOAT
                                                  : expr->literal_kind,
            expr->span);
        break;
    case FREYA_EXPR_BOOL:
        result = freya_checker_make_type(checker, FREYA_TYPE_BOOL, expr->span);
        break;
    case FREYA_EXPR_STRING:
        result = freya_checker_make_type(checker, FREYA_TYPE_STRING, expr->span);
        break;
    case FREYA_EXPR_NAME: {
        const FreyaCheckerSymbol *symbol =
            freya_checker_lookup_symbol(checker, expr->text, expr->span);
        if (symbol != NULL) {
            result = symbol->type;
        } else if (freya_checker_find_const(checker, expr->text) != NULL) {
            const FreyaConstDecl *decl =
                freya_checker_find_const(checker, expr->text);
            expr->resolved_name = decl->name;
            freya_checker_annotation_use_site(
                checker, expr->span, &decl->annotations,
                "constant", expr->text, decl->name);
            result = decl->type;
        } else if (freya_checker_find_function(checker, expr->text) != NULL) {
            expr->kind = FREYA_EXPR_FUNCTION_REF;
            result = freya_checker_check_function_ref(checker, expr);
        } else {
            {
                const char *suggestion =
                    freya_checker_suggest_name(checker, expr->text);
                if (suggestion != NULL) {
                    char help[192];
                    snprintf(help, sizeof help,
                             "did you mean '%s'?", suggestion);
                    freya_checker_diag_ex(
                        checker, expr->span, FREYA_DIAG_NAME_UNKNOWN_VARIABLE,
                        "not found in this scope", help,
                        "unknown variable '%s'; did you mean "
                        "'%s'?",
                        expr->text, suggestion);
                } else {
                    freya_checker_diag_ex(
                        checker, expr->span, FREYA_DIAG_NAME_UNKNOWN_VARIABLE,
                        "not found in this scope", NULL,
                        "unknown variable '%s'", expr->text);
                }
            }
            result = freya_checker_error_type(checker, expr->span);
        }
        break;
    }
    case FREYA_EXPR_LAMBDA:
        result = freya_checker_check_lambda(checker, expr, expected);
        break;
    case FREYA_EXPR_AWAIT: {
        FreyaType *operand =
            freya_checker_check_expr(checker, expr->left, NULL);
        if (!checker->in_async) {
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_CONCURRENCY_ASYNC,
                "await outside an async function or async anonymous function; "
                "declare it with 'async function' (or 'async anonymous function') "
                "returning Future<T>, or drive the future with "
                "block_on");
        }
        if (operand->kind == FREYA_TYPE_FUTURE ||
            operand->kind == FREYA_TYPE_TASK) {
            result = operand->elem;
        } else {
            if (operand->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_CONCURRENCY_ASYNC,
                    "await requires a Future<T> or Task<T> operand, "
                    "found %s",
                    freya_type_name(operand, name_buffer,
                                    sizeof name_buffer));
            }
            result = freya_checker_error_type(checker, expr->span);
        }
        break;
    }
    case FREYA_EXPR_MACRO_CALL:
        freya_checker_diag(checker, expr->span, FREYA_DIAG_MACRO_EXPANSION,
                           "macro invocation was not expanded");
        result = freya_checker_error_type(checker, expr->span);
        break;
    case FREYA_EXPR_UNSAFE: {
        int saved_unsafe = checker->in_unsafe;
        checker->in_unsafe = 1;
        result = freya_checker_check_expr(checker, expr->left, expected);
        checker->in_unsafe = saved_unsafe;
        break;
    }
    case FREYA_EXPR_FUNCTION_REF:
        result = freya_checker_check_function_ref(checker, expr);
        break;
    case FREYA_EXPR_UNARY: {
        FreyaType *operand = freya_checker_check_expr(checker, expr->left, NULL);
        if (expr->op == FREYA_OP_NOT) {
            if (operand->kind != FREYA_TYPE_BOOL &&
                operand->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_OPERATOR, "not requires a bool operand");
            }
            result = freya_checker_make_type(checker, FREYA_TYPE_BOOL, expr->span);
        } else if (expr->op == FREYA_OP_BIT_NOT) {
            if (!freya_kind_is_integer(operand->kind) &&
                operand->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_OPERATOR,
                                   "~ requires an integer operand");
                result = freya_checker_error_type(checker, expr->span);
            } else {
                result = operand;
            }
        } else {
            FreyaTraitMethodMatch tmatch;
            if (expr->op == FREYA_OP_NEG &&
                (operand->kind == FREYA_TYPE_STRUCT ||
                 operand->kind == FREYA_TYPE_ENUM ||
                 operand->kind == FREYA_TYPE_PARAM) &&
                freya_checker_find_trait_method_in(
                    checker, operand, "Neg", "neg", &tmatch)) {
                freya_checker_annotate_trait_dispatch(
                    checker, expr, &tmatch, operand, "neg");
                result = operand;
            } else if ((expr->op == FREYA_OP_NEG &&
                        !freya_kind_is_signed_integer(operand->kind) &&
                        !freya_kind_is_float(operand->kind)) ||
                       (expr->op == FREYA_OP_POS &&
                        !freya_kind_is_numeric(operand->kind))) {
                if (operand->kind != FREYA_TYPE_ERROR) {
                    freya_checker_diag(
                        checker, expr->span, FREYA_DIAG_TYPE_OPERATOR,
                        expr->op == FREYA_OP_NEG
                            ? "unary - requires a signed numeric operand "
                              "(int, i32, float, or f32), or a Neg impl "
                              "for a user type; unsigned values have "
                              "no negation"
                            : "unary + requires a numeric operand");
                }
                result = freya_checker_error_type(checker, expr->span);
            } else {
                result = operand;
            }
        }
        break;
    }
    case FREYA_EXPR_BINARY:
        result = check_binary(checker, expr);
        break;
    case FREYA_EXPR_CALL:
        result = freya_checker_check_call(checker, expr, expected);
        break;
    case FREYA_EXPR_INDEX: {
        FreyaType *base = freya_checker_check_expr(checker, expr->left, NULL);
        FreyaType *index = freya_checker_check_expr(
            checker, expr->right,
            base->kind == FREYA_TYPE_MAP && base->type_args.count == 2
                ? *(FreyaType **)freya_vec_get(&base->type_args, 0)
                : NULL);
        if (base->kind == FREYA_TYPE_MAP &&
            base->type_args.count == 2) {
            FreyaType *key =
                *(FreyaType **)freya_vec_get(&base->type_args, 0);
            if (!freya_type_equal(index, key) &&
                index->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                char key_buffer[160];
                freya_checker_diag(
                    checker, expr->right->span, FREYA_DIAG_TYPE_MISMATCH,
                    "map index must be %s, found %s",
                    freya_type_name(key, key_buffer,
                                    sizeof key_buffer),
                    freya_type_name(index, name_buffer,
                                    sizeof name_buffer));
            }
            result = *(FreyaType **)freya_vec_get(&base->type_args, 1);
        } else {
            if (index->kind != FREYA_TYPE_INT &&
                index->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->right->span,
                    FREYA_DIAG_TYPE_MISMATCH,
                     "index must be int");
            }
            if (base->kind == FREYA_TYPE_ARRAY) {
                result = base->elem;
            } else if (base->kind == FREYA_TYPE_STRING) {
                result = freya_checker_make_type(checker, FREYA_TYPE_CHAR, expr->span);
            } else {
                if (base->kind != FREYA_TYPE_ERROR) {
                    char name_buffer[160];
                    freya_checker_diag(checker, expr->span,
                        FREYA_DIAG_TYPE_INVALID,
                        "cannot index a value of type %s",
                         freya_type_name(base, name_buffer, sizeof name_buffer));
                }
                result = freya_checker_error_type(checker, expr->span);
            }
        }
        break;
    }
    case FREYA_EXPR_FIELD: {
        FreyaType *base = freya_checker_check_expr(checker, expr->left, NULL);
        result = freya_checker_error_type(checker, expr->span);
        if (base->kind == FREYA_TYPE_TUPLE) {
            if (expr->text != NULL) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_NAME_UNKNOWN_MEMBER,
                    "tuple %s has no field '%s'; use a numeric index "
                    "such as .0",
                    freya_type_name(base, name_buffer,
                                    sizeof name_buffer),
                    expr->text);
            } else if (expr->variant_index >= base->params.count) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_TYPE_INVALID,
                    "tuple index %zu is out of range for %s",
                    expr->variant_index,
                    freya_type_name(base, name_buffer,
                                    sizeof name_buffer));
            } else {
                result = *(FreyaType **)freya_vec_get(
                    &base->params, expr->variant_index);
            }
        } else if (expr->text == NULL &&
                   base->kind != FREYA_TYPE_ERROR) {
            char name_buffer[160];
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
                "numeric index .%zu requires a tuple, found %s",
                expr->variant_index,
                freya_type_name(base, name_buffer, sizeof name_buffer));
        } else if (base->kind == FREYA_TYPE_STRUCT) {
            const FreyaStructDecl *decl =
                freya_checker_find_struct(checker, base->struct_name);
            int found = 0;
            if (decl != NULL) {
                for (i = 0; i < decl->fields.count; i++) {
                    const FreyaStructField *field =
                        (const FreyaStructField *)freya_vec_get(
                            &decl->fields, i);
                    if (strcmp(field->name, expr->text) == 0) {
                        freya_checker_annotation_use_site(
                            checker, expr->span,
                            &field->annotations, "field",
                            field->name, NULL);
                        if (!freya_checker_field_accessible(
                                checker, decl, field->is_pub)) {
                            freya_checker_diag_private_member(
                                checker, expr->span, "field",
                                decl->name, field->name,
                                decl->is_class);
                        }
                        result = field->type;
                        if (decl->type_params.count > 0 &&
                            base->type_args.count ==
                                decl->type_params.count) {
                            result = freya_checker_substitute_type(
                                checker, result, &decl->type_params,
                                &base->type_args);
                        }
                        found = 1;
                        break;
                    }
                }
            }
            if (!found && decl != NULL && decl->is_class) {
                /* Property access desugars to the getter method
                   call in place; the receiver type arguments become
                   the method type arguments. */
                FreyaMethodMatch match;
                if (freya_checker_find_method(checker, base, expr->text,
                                              &match) &&
                    match.method->is_property &&
                    !match.method->is_property_setter) {
                    size_t k;
                    expr->kind = FREYA_EXPR_METHOD_CALL;
                    expr->type_args.count = 0;
                    for (k = 0; k < base->type_args.count; k++) {
                        FREYA_VEC_PUSH(
                            checker->arena, &expr->type_args,
                            FreyaType *,
                            *(FreyaType **)freya_vec_get(
                                &base->type_args, k));
                    }
                    result = freya_checker_check_method_call_receiver(
                        checker, expr, base);
                    found = 1;
                } else {
                    char setter_name[256];
                    snprintf(setter_name, sizeof setter_name,
                             "$set$%s", expr->text);
                    if (freya_checker_find_method(
                            checker, base, setter_name, &match) &&
                        match.method->is_property_setter) {
                        freya_checker_diag(
                            checker, expr->span, FREYA_DIAG_CONSTRUCTOR_FIELDS,
                            "property '%s' of class '%s' is "
                            "write-only; it declares a setter but "
                            "no getter",
                            expr->text, decl->name);
                        found = 1;
                    }
                }
            }
            if (!found) {
                const char *names[64];
                size_t name_count = 0;
                const char *suggestion = NULL;
                if (decl != NULL) {
                    size_t k;
                    name_count = decl->fields.count < 64
                                     ? decl->fields.count
                                     : 64;
                    for (k = 0; k < name_count; k++) {
                        names[k] =
                            ((const FreyaStructField *)
                                 freya_vec_get(&decl->fields, k))
                                ->name;
                    }
                    suggestion = freya_checker_suggest_candidate(
                        expr->text, names, name_count);
                }
                if (suggestion != NULL) {
                    char help[192];
                    snprintf(help, sizeof help,
                             "did you mean '%s'?", suggestion);
                    freya_checker_diag_ex(
                        checker, expr->span,
                            FREYA_DIAG_NAME_UNKNOWN_MEMBER,
                            "no such field", help,
                        "struct '%s' has no field '%s'; did you "
                        "mean '%s'?",
                        base->struct_name, expr->text, suggestion);
                } else {
                    freya_checker_diag_ex(
                        checker, expr->span,
                            FREYA_DIAG_NAME_UNKNOWN_MEMBER,
                            "no such field", NULL,
                        "struct '%s' has no field '%s'",
                        base->struct_name, expr->text);
                }
            }
        } else if (base->kind == FREYA_TYPE_DYN) {
            char name_buffer[160];
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_NAME_UNKNOWN_MEMBER,
                "trait object %s has no field '%s'; only trait "
                "methods are accessible through a dyn value",
                freya_type_name(base, name_buffer, sizeof name_buffer),
                expr->text == NULL ? "?" : expr->text);
        } else if (base->kind != FREYA_TYPE_ERROR) {
            char name_buffer[160];
            freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
                 "field access requires a struct, found %s",
                 freya_type_name(base, name_buffer, sizeof name_buffer));
        }
        break;
    }
    case FREYA_EXPR_ARRAY_LITERAL: {
        FreyaType *elem_expected =
            expected != NULL && expected->kind == FREYA_TYPE_ARRAY
                ? expected->elem
                : NULL;
        FreyaType *elem = elem_expected;
        if (expr->args.count == 0 && elem == NULL) {
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_TYPE_CANNOT_INFER,
                 "cannot infer the element type of an empty array literal; "
                 "annotate the declaration");
            result = freya_checker_error_type(checker, expr->span);
            break;
        }
        for (i = 0; i < expr->args.count; i++) {
            FreyaExpr *element =
                *(FreyaExpr **)freya_vec_get(&expr->args, i);
            FreyaType *element_type = freya_checker_check_expr(checker, element, elem);
            if (elem == NULL) {
                elem = element_type;
            } else {
                freya_checker_expect_type(checker, element->span, elem, element_type,
                            "array element type mismatch");
            }
        }
        result = freya_checker_make_type(checker, FREYA_TYPE_ARRAY, expr->span);
        result->elem = elem;
        break;
    }
    case FREYA_EXPR_COLLECTION_LITERAL: {
        int is_map = strcmp(expr->text, "Map") == 0;
        FreyaType *type = freya_checker_make_type(
            checker, is_map ? FREYA_TYPE_MAP : FREYA_TYPE_SET,
            expr->span);
        type->struct_name = expr->text;
        type->type_args = expr->type_args;
        freya_checker_validate_type(checker, type, 0,
                                    "a collection literal");
        if (type->type_args.count == (is_map ? 2u : 1u)) {
            FreyaType *key =
                *(FreyaType **)freya_vec_get(&type->type_args, 0);
            FreyaType *value = is_map
                                   ? *(FreyaType **)freya_vec_get(
                                         &type->type_args, 1)
                                   : NULL;
            for (i = 0; i < expr->args.count; i++) {
                FreyaExpr *entry =
                    *(FreyaExpr **)freya_vec_get(&expr->args, i);
                FreyaType *want = is_map && (i % 2 == 1) ? value : key;
                FreyaType *got = freya_checker_check_expr(
                    checker, entry, want);
                freya_checker_expect_type(
                    checker, entry->span, want, got,
                    is_map ? (i % 2 == 1 ? "map value type mismatch"
                                          : "map key type mismatch")
                           : "set element type mismatch");
            }
        } else {
            for (i = 0; i < expr->args.count; i++) {
                freya_checker_check_expr(
                    checker,
                    *(FreyaExpr **)freya_vec_get(&expr->args, i),
                    NULL);
            }
        }
        result = type;
        break;
    }
    case FREYA_EXPR_STRUCT_LITERAL: {
        const FreyaStructDecl *decl = freya_checker_find_struct(checker, expr->text);
        if (decl == NULL) {
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_NAME_UNKNOWN_TYPE,
                "unknown struct '%s'", expr->text);
            for (i = 0; i < expr->fields.count; i++) {
                freya_checker_check_expr(checker,
                           ((FreyaFieldInit *)freya_vec_get(&expr->fields, i))
                               ->value,
                           NULL);
            }
            result = freya_checker_error_type(checker, expr->span);
            break;
        }
        if (expr->module_alias != NULL) {
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_MODULE_NOT_FOUND, "unknown module '%s'",
                 expr->module_alias);
        }
        if (decl->type_params.count == 0 && expr->type_args.count > 0) {
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_TYPE_ARGUMENT_COUNT, "struct '%s' is not generic",
                 decl->name);
        }
        if (decl->type_params.count > 0 &&
            expr->type_args.count != decl->type_params.count) {
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                 "generic struct '%s' requires %zu explicit type "
                 "argument(s), found %zu",
                 decl->name, decl->type_params.count,
                 expr->type_args.count);
        }
        for (i = 0; i < expr->type_args.count; i++) {
            freya_checker_validate_type(
                checker,
                *(FreyaType **)freya_vec_get(&expr->type_args, i), 0,
                "a type argument");
        }
        freya_checker_check_bounds(checker, &decl->type_params,
                                   &expr->type_args, expr->span,
                                   decl->name);
        if (!expr->is_constructor_literal) {
            for (i = 0; i < decl->fields.count; i++) {
                const FreyaStructField *field =
                    (const FreyaStructField *)freya_vec_get(
                        &decl->fields, i);
                if (!freya_checker_field_accessible(checker, decl,
                                                    field->is_pub)) {
                    if (decl->is_class && expr->is_new_expr) {
                        freya_checker_diag_ex(
                            checker, expr->span,
                                FREYA_DIAG_PRIVACY_PRIVATE, "private fields",
                            "declare a 'public constructor' in the "
                            "class, or make the fields 'public'",
                            "class '%s' has private fields and no "
                            "constructor, so it cannot be "
                            "constructed outside the class body",
                            decl->name);
                    } else if (decl->is_class) {
                        char help[256];
                        snprintf(help, sizeof help,
                                 "use its constructor, as in "
                                 "'new %s(...)'",
                                 decl->name);
                        freya_checker_diag_ex(
                            checker, expr->span,
                                FREYA_DIAG_PRIVACY_PRIVATE, "private fields",
                            help,
                            "class '%s' has private fields and "
                            "cannot be built with a struct literal "
                            "outside the class body",
                            decl->name);
                    } else {
                        freya_checker_diag_ex(
                            checker, expr->span,
                                FREYA_DIAG_PRIVACY_PRIVATE, "private fields",
                            "declare the fields 'public', or "
                            "construct it inside the declaring "
                            "module behind a public function",
                            "struct '%s' has private fields, so it "
                            "cannot be constructed outside the "
                            "declaring module",
                            decl->name);
                    }
                    break;
                }
            }
        }
        for (i = 0; i < decl->fields.count; i++) {
            const FreyaStructField *field =
                (const FreyaStructField *)freya_vec_get(&decl->fields, i);
            FreyaType *field_type = field->type;
            size_t j;
            int found = 0;
            if (decl->type_params.count > 0 &&
                expr->type_args.count == decl->type_params.count) {
                field_type = freya_checker_substitute_type(checker, field_type,
                                             &decl->type_params,
                                             &expr->type_args);
            }
            for (j = 0; j < expr->fields.count; j++) {
                FreyaFieldInit *init =
                    (FreyaFieldInit *)freya_vec_get(&expr->fields, j);
                if (strcmp(init->name, field->name) == 0) {
                    FreyaType *actual =
                        freya_checker_check_expr(checker, init->value, field_type);
                    freya_checker_expect_type(checker, init->value->span, field_type,
                                actual, "field type mismatch");
                    found = 1;
                }
            }
            if (!found && expr->is_constructor_literal) {
                if (!type_has_zero(checker, field_type, NULL, 0)) {
                    char name_buffer[160];
                    freya_checker_diag(
                        checker, expr->span, FREYA_DIAG_CONSTRUCTOR_INVALID,
                        "field '%s' of type %s has no zero value; "
                        "the constructor must take a parameter "
                        "named '%s' or assign self.%s in its body "
                        "after taking one",
                        field->name,
                        freya_type_name(field_type, name_buffer,
                                        sizeof name_buffer),
                        field->name, field->name);
                }
            } else if (!found) {
                {
                    char help[256];
                    snprintf(help, sizeof help,
                             "add '%s: value' to the literal, or "
                             "construct with 'new %s(...)'",
                             field->name, decl->name);
                    freya_checker_diag_ex(
                        checker, expr->span,
                            FREYA_DIAG_TYPE_MISMATCH, "missing field", help,
                        "struct literal is missing field '%s': "
                        "expected every field of '%s' to be set",
                        field->name, decl->name);
                }
            }
        }
        for (i = 0; i < expr->fields.count; i++) {
            FreyaFieldInit *init =
                (FreyaFieldInit *)freya_vec_get(&expr->fields, i);
            size_t j;
            int known = 0;
            int duplicate = 0;
            for (j = 0; j < decl->fields.count; j++) {
                if (strcmp(((const FreyaStructField *)freya_vec_get(
                                &decl->fields, j))
                               ->name,
                           init->name) == 0) {
                    known = 1;
                }
            }
            for (j = 0; j < i; j++) {
                if (strcmp(((FreyaFieldInit *)freya_vec_get(&expr->fields,
                                                            j))
                               ->name,
                           init->name) == 0) {
                    duplicate = 1;
                }
            }
            if (!known) {
                freya_checker_diag(checker, init->span,
                    FREYA_DIAG_NAME_UNKNOWN_MEMBER,
                    "struct '%s' has no field '%s'",
                     decl->name, init->name);
                freya_checker_check_expr(checker, init->value, NULL);
            }
            if (duplicate) {
                freya_checker_diag(checker, init->span,
                    FREYA_DIAG_CONSTRUCTOR_FIELDS, "field '%s' is set twice",
                     init->name);
            }
        }
        result = freya_checker_make_type(checker, FREYA_TYPE_STRUCT, expr->span);
        result->struct_name = decl->name;
        for (i = 0; i < expr->type_args.count; i++) {
            FREYA_VEC_PUSH(checker->arena, &result->type_args, FreyaType *,
                           *(FreyaType **)freya_vec_get(&expr->type_args,
                                                        i));
        }
        break;
    }
    case FREYA_EXPR_TUPLE: {
        result = freya_checker_make_type(checker, FREYA_TYPE_TUPLE,
                                         expr->span);
        for (i = 0; i < expr->args.count; i++) {
            FreyaExpr *elem =
                *(FreyaExpr **)freya_vec_get(&expr->args, i);
            FreyaType *elem_expected =
                expected != NULL && expected->kind == FREYA_TYPE_TUPLE &&
                        expected->params.count == expr->args.count
                    ? *(FreyaType **)freya_vec_get(&expected->params, i)
                    : NULL;
            FreyaType *elem_type =
                freya_checker_check_expr(checker, elem, elem_expected);
            FREYA_VEC_PUSH(checker->arena, &result->params, FreyaType *,
                           elem_type);
        }
        break;
    }
    case FREYA_EXPR_TERNARY: {
        FreyaType *condition = freya_checker_check_expr(checker, expr->left, NULL);
        FreyaType *then_type;
        FreyaType *else_type;
        if (condition->kind != FREYA_TYPE_BOOL &&
            condition->kind != FREYA_TYPE_ERROR) {
            freya_checker_diag(checker, expr->left->span,
                FREYA_DIAG_TYPE_MISMATCH,
                 "conditional condition must be bool");
        }
        then_type = freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 0),
            expected);
        else_type = freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 1),
            expected != NULL ? expected : then_type);
        freya_checker_expect_type(checker,
                    (*(FreyaExpr **)freya_vec_get(&expr->args, 1))->span,
                    then_type, else_type,
                    "conditional branch type mismatch");
        result = then_type;
        break;
    }
    case FREYA_EXPR_RANGE: {
        FreyaType *start = freya_checker_check_expr(checker, expr->left, NULL);
        FreyaType *end = freya_checker_check_expr(checker, expr->right, NULL);
        if ((start->kind != FREYA_TYPE_INT &&
             start->kind != FREYA_TYPE_ERROR) ||
            (end->kind != FREYA_TYPE_INT &&
             end->kind != FREYA_TYPE_ERROR)) {
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_TYPE_BOUND, "range bounds must be int");
        }
        result = freya_checker_make_type(checker, FREYA_TYPE_RANGE, expr->span);
        break;
    }
    case FREYA_EXPR_SLICE: {
        FreyaType *base = freya_checker_check_expr(checker, expr->left, NULL);
        if (expr->has_start) {
            FreyaType *bound = freya_checker_check_expr(
                checker, *(FreyaExpr **)freya_vec_get(&expr->args, 0),
                NULL);
            if (bound->kind != FREYA_TYPE_INT &&
                bound->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_BOUND, "slice bounds must be int");
            }
        }
        if (expr->has_end) {
            FreyaType *bound = freya_checker_check_expr(checker, expr->right, NULL);
            if (bound->kind != FREYA_TYPE_INT &&
                bound->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_BOUND, "slice bounds must be int");
            }
        }
        if (base->kind == FREYA_TYPE_ARRAY ||
            base->kind == FREYA_TYPE_STRING) {
            result = base;
        } else {
            if (base->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_INVALID,
                     "cannot slice a value of type %s",
                     freya_type_name(base, name_buffer,
                                     sizeof name_buffer));
            }
            result = freya_checker_error_type(checker, expr->span);
        }
        break;
    }
    case FREYA_EXPR_ENUM_VARIANT:
        result = check_enum_variant(checker, expr, expected);
        break;
    case FREYA_EXPR_MATCH: {
        FreyaType *scrutinee = freya_checker_check_expr(checker, expr->left, NULL);
        result = freya_checker_check_match_arms(checker, scrutinee, &expr->arms,
                                  expected, 1, expr->span, NULL);
        break;
    }
    case FREYA_EXPR_TRY: {
        FreyaType *operand = freya_checker_check_expr(checker, expr->left, NULL);
        int is_option = (operand->kind == FREYA_TYPE_ENUM ||
                         operand->kind == FREYA_TYPE_STRUCT) &&
                        operand->struct_name != NULL &&
                        strcmp(operand->struct_name, "Option") == 0 &&
                        operand->type_args.count == 1;
        int is_result = (operand->kind == FREYA_TYPE_ENUM ||
                         operand->kind == FREYA_TYPE_STRUCT) &&
                        operand->struct_name != NULL &&
                        strcmp(operand->struct_name, "Result") == 0 &&
                        operand->type_args.count == 2;
        result = freya_checker_error_type(checker, expr->span);
        if (!is_option && !is_result) {
            if (operand->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_TYPE_OPERATOR,
                    "the ? operator requires an Option or Result "
                    "operand, found %s",
                    freya_type_name(operand, name_buffer,
                                    sizeof name_buffer));
            }
            break;
        }
        expr->try_is_result = is_result;
        expr->variant_index = 1; /* None / Err */
        if (checker->return_type == NULL) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_OPERATOR,
                               "the ? operator is only valid inside a "
                               "function");
            break;
        }
        {
            FreyaType *returned = checker->return_type;
            int return_option =
                (returned->kind == FREYA_TYPE_ENUM ||
                 returned->kind == FREYA_TYPE_STRUCT) &&
                returned->struct_name != NULL &&
                strcmp(returned->struct_name, "Option") == 0 &&
                returned->type_args.count == 1;
            int return_result =
                (returned->kind == FREYA_TYPE_ENUM ||
                 returned->kind == FREYA_TYPE_STRUCT) &&
                returned->struct_name != NULL &&
                strcmp(returned->struct_name, "Result") == 0 &&
                returned->type_args.count == 2;
            char operand_name[160];
            char return_name[160];
            if (is_option && !return_option) {
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
                    "? on %s requires the enclosing function to return "
                    "Option<T>, but '%s' returns %s",
                    freya_type_name(operand, operand_name,
                                    sizeof operand_name),
                    checker->function_name == NULL
                        ? "?"
                        : checker->function_name,
                    freya_type_name(returned, return_name,
                                    sizeof return_name));
                break;
            }
            if (is_result && !return_result) {
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
                    "? on %s requires the enclosing function to return "
                    "Result<T, E> with the same error type, but '%s' "
                    "returns %s",
                    freya_type_name(operand, operand_name,
                                    sizeof operand_name),
                    checker->function_name == NULL
                        ? "?"
                        : checker->function_name,
                    freya_type_name(returned, return_name,
                                    sizeof return_name));
                break;
            }
            if (is_result &&
                !freya_type_equal(
                    *(FreyaType **)freya_vec_get(&operand->type_args, 1),
                    *(FreyaType **)freya_vec_get(&returned->type_args,
                                                 1))) {
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
                    "? error type mismatch: operand %s cannot "
                    "propagate from a function returning %s",
                    freya_type_name(operand, operand_name,
                                    sizeof operand_name),
                    freya_type_name(returned, return_name,
                                    sizeof return_name));
                break;
            }
            expr->try_return =
                freya_checker_clone_type(checker, returned);
            if (expr->try_return->kind == FREYA_TYPE_STRUCT) {
                expr->try_return->kind = FREYA_TYPE_ENUM;
            }
            result = *(FreyaType **)freya_vec_get(&operand->type_args, 0);
        }
        break;
    }
    case FREYA_EXPR_INTERPOLATE: {
        for (i = 0; i < expr->args.count; i++) {
            FreyaExpr *inner =
                *(FreyaExpr **)freya_vec_get(&expr->args, i);
            FreyaInterpPart *part = (FreyaInterpPart *)freya_vec_get(
                &expr->interp_parts, i);
            FreyaType *inner_type =
                freya_checker_check_expr(checker, inner, NULL);
            if (!freya_kind_is_numeric(inner_type->kind) &&
                inner_type->kind != FREYA_TYPE_BOOL &&
                inner_type->kind != FREYA_TYPE_STRING &&
                inner_type->kind != FREYA_TYPE_CHAR &&
                inner_type->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, inner->span, FREYA_DIAG_TYPE_INVALID,
                    "cannot interpolate a value of type %s; only "
                    "numeric, bool, char, and string values "
                    "interpolate",
                    freya_type_name(inner_type, name_buffer,
                                    sizeof name_buffer));
            }
            if (part->format_width > 1000 ||
                part->format_precision > 1000) {
                freya_checker_diag(
                    checker, inner->span, FREYA_DIAG_TYPE_MISMATCH,
                    "format width and precision must be at most 1000");
            }
            if (part->format_precision >= 0 &&
                !freya_kind_is_float(inner_type->kind) &&
                inner_type->kind != FREYA_TYPE_STRING &&
                inner_type->kind != FREYA_TYPE_CHAR &&
                inner_type->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(
                    checker, inner->span, FREYA_DIAG_TYPE_INVALID,
                    "format precision applies to float, f32, string, "
                    "and char values");
            }
        }
        result = freya_checker_make_type(checker, FREYA_TYPE_STRING,
                                         expr->span);
        break;
    }
    case FREYA_EXPR_METHOD_CALL: {
        if (expr->left != NULL && expr->left->kind == FREYA_EXPR_NAME &&
            strcmp(expr->left->text, "std") == 0 &&
            freya_checker_lookup_symbol(checker, "std", expr->span) == NULL) {
            size_t arg_index;
            freya_checker_diag_removed_std(checker, expr->span,
                                           expr->text);
            for (arg_index = 0; arg_index < expr->args.count;
                 arg_index++) {
                freya_checker_check_expr(
                    checker,
                    *(FreyaExpr **)freya_vec_get(&expr->args,
                                                 arg_index),
                    NULL);
            }
            result = freya_checker_error_type(checker, expr->span);
            break;
        }
        result = freya_checker_check_method_call(checker, expr);
        break;
    }
    default:
        result = freya_checker_error_type(checker, expr->span);
        break;
    }
    expr->type = result;
    return result;
}

/* Every checked expression passes the dyn coercion boundary: when
   the expected type is a trait object and the value coerces, the
   expression is wrapped in place. This one boundary covers var
   and var initializers, assignments, returns, call arguments,
   struct fields, array and tuple elements, ternary branches,
   match arms, and enum payloads, because all of them thread an
   expected type through here. */
FreyaType *freya_checker_check_expr(FreyaChecker *checker, FreyaExpr *expr,
                                    FreyaType *expected) {
    FreyaType *result = check_expr_inner(checker, expr, expected);
    result = freya_checker_maybe_coerce_dyn(checker, expr, expected,
                                            result);
    expr->type = result;
    return result;
}

