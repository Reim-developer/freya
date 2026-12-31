#include "checker/internal.h"

/* Builtin core methods and iterator adapters: the receiver
   methods the language defines on arrays, strings, maps,
   iterators, Maybe, and Result, checked by core method id
   shape rather than by implement lookup. Method dispatch enters
   through freya_checker_check_core_method in
   checker_method.c. */

static int scalar_equality(FreyaType *type) {
    size_t i;
    if (type->kind == FREYA_TYPE_ARRAY) {
        return type->elem != NULL && scalar_equality(type->elem);
    }
    if (type->kind == FREYA_TYPE_MAP ||
        type->kind == FREYA_TYPE_SET) {
        for (i = 0; i < type->type_args.count; i++) {
            if (!scalar_equality(
                    *(FreyaType **)freya_vec_get(&type->type_args, i))) {
                return 0;
            }
        }
        return type->type_args.count > 0;
    }
    if (type->kind == FREYA_TYPE_TUPLE) {
        for (i = 0; i < type->params.count; i++) {
            if (!scalar_equality(
                    *(FreyaType **)freya_vec_get(&type->params, i))) {
                return 0;
            }
        }
        return 1;
    }
    return freya_kind_is_numeric(type->kind) ||
           type->kind == FREYA_TYPE_BOOLEAN || type->kind == FREYA_TYPE_STRING ||
           type->kind == FREYA_TYPE_CHARACTER ||
           type->kind == FREYA_TYPE_RANGE || type->kind == FREYA_TYPE_ENUM;
}

/* Element type of an iterable receiver. For a user iterator (an
   Iterator OF Item implement, or an abstract parameter bounded by one)
   this also records the next method on expr for the compiler. */
int freya_checker_iterable_elem(FreyaChecker *checker, FreyaExpr *expr,
                                FreyaType *receiver, FreyaType **elem_out) {
    FreyaTraitMethodMatch tmatch;
    size_t i;
    int container = receiver->kind == FREYA_TYPE_ARRAY ||
                    receiver->kind == FREYA_TYPE_MAP ||
                    receiver->kind == FREYA_TYPE_SET;
    if (container &&
        freya_checker_find_trait_method_in(checker, receiver,
                                           "Iterator", "next",
                                           &tmatch) &&
        tmatch.trait_args.count == 1) {
        /* An exact-form Iterator implement supplies the
           adapter elements: the element type is the
           implement Item, and next runs on the value the
           adapter owns. Builtin container iteration below
           is only the fallback for a form with no
           implement, so a bare implement never captures a
           SHARED adapter and the reverse. */
        goto trait_iterator;
    }
    if (receiver->kind == FREYA_TYPE_ARRAY ||
        receiver->kind == FREYA_TYPE_ITERATOR) {
        *elem_out = receiver->elem;
        return 1;
    }
    if (receiver->kind == FREYA_TYPE_STRING) {
        *elem_out = make_kind(checker, FREYA_TYPE_CHARACTER, expr->span);
        return 1;
    }
    if (receiver->kind == FREYA_TYPE_MAP &&
        receiver->type_args.count == 2) {
        FreyaType *tuple = make_kind(checker, FREYA_TYPE_TUPLE,
                                     expr->span);
        FREYA_VEC_PUSH(checker->arena, &tuple->params, FreyaType *,
                       *(FreyaType **)freya_vec_get(
                           &receiver->type_args, 0));
        FREYA_VEC_PUSH(checker->arena, &tuple->params, FreyaType *,
                       *(FreyaType **)freya_vec_get(
                           &receiver->type_args, 1));
        *elem_out = tuple;
        return 1;
    }
    if (receiver->kind == FREYA_TYPE_SET &&
        receiver->type_args.count == 1) {
        *elem_out = *(FreyaType **)freya_vec_get(&receiver->type_args,
                                                 0);
        return 1;
    }
    if (receiver->kind == FREYA_TYPE_RANGE) {
        *elem_out = make_kind(checker, FREYA_TYPE_INTEGER, expr->span);
        return 1;
    }
    if (receiver->kind == FREYA_TYPE_DYNAMIC) {
        return freya_checker_dynamic_iterator_elem(
            checker, receiver, elem_out, &expr->variant_index);
    }
    if (!freya_checker_find_trait_method_in(checker, receiver,
                                            "Iterator", "next",
                                            &tmatch) ||
        tmatch.trait_args.count != 1) {
        return 0;
    }
trait_iterator:
    expr->trait_name = "Iterator";
    if (tmatch.implement != NULL) {
        char receiver_name[512];
        char buffer[768];
        freya_type_mangled_name(tmatch.implement->receiver, receiver_name,
                                sizeof receiver_name);
        snprintf(buffer, sizeof buffer, "%s.Iterator.next",
                 receiver_name);
        expr->resolved_name = freya_arena_strdup(checker->arena, buffer);
        expr->type_args.count = 0;
        for (i = 0; i < tmatch.implement_args.count; i++) {
            FREYA_VEC_PUSH(
                checker->arena, &expr->type_args, FreyaType *,
                *(FreyaType **)freya_vec_get(&tmatch.implement_args,
                                             i));
        }
        if (tmatch.implement->type_params.count > 0) {
            freya_checker_check_bounds(checker,
                                       &tmatch.implement->type_params,
                                       &expr->type_args, expr->span,
                                       receiver_name);
        }
    } else {
        expr->resolved_name = NULL;
        expr->type_args.count = 0;
    }
    *elem_out = *(FreyaType **)freya_vec_get(&tmatch.trait_args, 0);
    return 1;
}

static void check_args(FreyaChecker *checker, FreyaExpr *expr) {
    size_t i;
    for (i = 0; i < expr->args.count; i++) {
        freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
    }
}

static int arity(FreyaChecker *checker, FreyaExpr *expr, size_t expected) {
    if (expr->args.count != expected) {
        freya_checker_diag(checker, expr->span, FREYA_DIAG_ARG_COUNT,
                           "method '%s' expects %zu argument(s), found %zu",
                           expr->text, expected, expr->args.count);
        check_args(checker, expr);
        return 0;
    }
    return 1;
}

static FreyaType *arg_type(FreyaChecker *checker, FreyaExpr *expr, size_t i,
                           FreyaType *expected) {
    FreyaExpr *arg = *(FreyaExpr **)freya_vec_get(&expr->args, i);
    FreyaType *actual = freya_checker_check_expr(checker, arg, expected);
    if (expected != NULL) {
        freya_checker_expect_type(checker, arg->span, expected, actual,
                                  "argument type mismatch");
    }
    return actual;
}

static FreyaType *closure_arg(FreyaChecker *checker, FreyaExpr *expr,
                              FreyaType *param, FreyaType *returned,
                              const char *what) {
    FreyaType *expected_fn = make_kind(checker, FREYA_TYPE_FUNCTION,
                                       expr->span);
    FreyaType *actual;
    FREYA_VEC_PUSH(checker->arena, &expected_fn->params, FreyaType *,
                   param);
    /* A NULL returned type means the closure return is
       inferred from its body (map): pass an error-kind
       placeholder as the expected return and skip the
       equality check arg_type would run. */
    expected_fn->return_type =
        returned != NULL
            ? returned
            : freya_checker_error_type(checker, expr->span);
    actual = returned != NULL
                 ? arg_type(checker, expr, 0, expected_fn)
                 : freya_checker_check_expr(
                       checker,
                       *(FreyaExpr **)freya_vec_get(&expr->args, 0),
                       expected_fn);
    char name_buffer[160];
    if (actual->kind != FREYA_TYPE_FUNCTION) {
        freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
                           "%s expects a function argument, found %s", what,
                           freya_type_name(actual, name_buffer,
                                           sizeof name_buffer));
        return actual;
    }
    if (actual->params.count != 1 ||
        (*(FreyaType **)freya_vec_get(&actual->params, 0))
            ->binding_is_reference ||
        actual->return_type->binding_is_reference ||
        !freya_type_equal(*(FreyaType **)freya_vec_get(&actual->params, 0),
                          param) ||
        (returned != NULL &&
         !freya_type_equal(actual->return_type, returned))) {
        char param_buffer[160];
        char returned_buffer[160];
        freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
                           "%s expects Function(IMMUTABLE VALUE %s) returns %s, found %s", what,
                           freya_type_name(param, param_buffer,
                                           sizeof param_buffer),
                           returned == NULL
                               ? "?"
                               : freya_type_name(returned,
                                                 returned_buffer,
                                                 sizeof returned_buffer),
                           freya_type_name(actual, name_buffer,
                                           sizeof name_buffer));
    }
    return actual;
}

/* A mutating container method. A SHARED receiver mutates
   through its shell and rebinds no place, so it follows
   the map and set rule of today: an immutable binding, a
   field, an element, and a temporary all mutate the one
   shared value. A bare receiver copy-on-writes and the
   updated spine stores back into the receiver place, so
   that place must be assignable exactly as a BIND target:
   a mutable or reference root, no immutable value field
   on the path, and array elements only. */
static int mutable_receiver(FreyaChecker *checker, FreyaExpr *expr,
                            FreyaType *receiver) {
    FreyaExpr *root = expr->left;
    FreyaExpr *steps[128];
    size_t step_count = 0;
    size_t i;
    const FreyaCheckerSymbol *symbol;
    int capability;
    int blocked_by_immutable_field = 0;
    int final_is_reference_field = 0;
    if (receiver != NULL && receiver->is_shared) {
        return 1;
    }
    if (expr->left->kind == FREYA_EXPR_FIELD &&
        freya_checker_expr_is_reference_place(checker,
                                              expr->left)) {
        expr->receiver_is_reference = 1;
        expr->left->is_reference_context = 1;
        expr->left->reference_wrap = 0;
        return 1;
    }
    while (root->kind == FREYA_EXPR_FIELD ||
           root->kind == FREYA_EXPR_INDEX) {
        if (step_count < sizeof steps / sizeof steps[0]) {
            steps[step_count++] = root;
        }
        root = root->left;
        if (root == NULL) break;
    }
    if (root == NULL || root->kind != FREYA_EXPR_NAME ||
        root->text == NULL) {
        freya_checker_diag(checker, expr->span,
                           FREYA_DIAG_MUTABILITY_RECEIVER,
                           "method '%s' mutates its receiver and must be "
                           "called on a mutable variable, a reference "
                           "binding, or a reference field",
                           expr->text);
        return 0;
    }
    symbol = freya_checker_lookup_symbol(checker, root->text,
                                         root->span);
    if (symbol == NULL) {
        return 1;
    }
    capability = symbol->mutable || symbol->is_reference;
    for (i = step_count; i-- > 0;) {
        FreyaExpr *step = steps[i];
        int is_final = i == 0;
        if (step->kind == FREYA_EXPR_INDEX) {
            const FreyaType *base =
                step->left != NULL ? step->left->type : NULL;
            if (base == NULL || base->kind != FREYA_TYPE_ARRAY) {
                freya_checker_diag(
                    checker, expr->span,
                    FREYA_DIAG_MUTABILITY_RECEIVER,
                    "method '%s' mutates its receiver and must be "
                    "called on a mutable variable, a reference "
                    "binding, or a reference field",
                    expr->text);
                return 0;
            }
            continue;
        }
        if (step->text != NULL && step->left != NULL &&
            step->left->type != NULL &&
            step->left->type->kind == FREYA_TYPE_STRUCT) {
            const FreyaStructDecl *decl =
                freya_checker_find_struct(
                    checker, step->left->type->struct_name);
            size_t f;
            if (decl != NULL) {
                for (f = 0; f < decl->fields.count; f++) {
                    const FreyaStructField *field =
                        (const FreyaStructField *)freya_vec_get(
                            &decl->fields, f);
                    if (strcmp(field->name, step->text) != 0) {
                        continue;
                    }
                    if (field->is_reference) {
                        if (is_final) {
                            final_is_reference_field = 1;
                        } else {
                            capability = 1;
                            blocked_by_immutable_field = 0;
                        }
                    } else if (!field->is_mutable) {
                        blocked_by_immutable_field = 1;
                    }
                    break;
                }
            }
        }
    }
    if (blocked_by_immutable_field &&
        !final_is_reference_field) {
        freya_checker_diag(
            checker, expr->span, FREYA_DIAG_MUTABILITY_IMMUTABLE,
            "method '%s' cannot mutate through an immutable "
            "value field",
            expr->text);
        return 0;
    }
    if (!capability && !final_is_reference_field) {
        freya_checker_diag_immutable(
            checker, expr->span, root->text,
            "method '%s' mutates '%s' but it is immutable",
            expr->text, root->text);
        return 0;
    }
    return 1;
}

static int check_iterator_method(FreyaChecker *checker, FreyaExpr *expr,
                                 FreyaType *receiver, FreyaType *elem,
                                 FreyaType **result_out) {
    const char *name = expr->text;
    FreyaType *boolean_type = make_kind(checker, FREYA_TYPE_BOOLEAN, expr->span);
    FreyaType *integer_type = make_kind(checker, FREYA_TYPE_INTEGER, expr->span);
    FreyaType *void_type = make_kind(checker, FREYA_TYPE_VOID, expr->span);
    if (strcmp(name, "map") == 0) {
        FreyaType *closure;
        if (!arity(checker, expr, 1)) return 1;
        closure = closure_arg(checker, expr, elem, NULL, "map");
        expr->core_method = FREYA_CORE_ITER_MAP;
        *result_out = freya_checker_iterator_of(
            checker,
            closure->kind == FREYA_TYPE_FUNCTION ? closure->return_type : elem,
            expr->span);
        return 1;
    }
    if (strcmp(name, "filter") == 0) {
        if (!arity(checker, expr, 1)) return 1;
        closure_arg(checker, expr, elem, boolean_type, "filter");
        expr->core_method = FREYA_CORE_ITER_FILTER;
        *result_out = freya_checker_iterator_of(checker, elem, expr->span);
        return 1;
    }
    if (strcmp(name, "take") == 0 || strcmp(name, "skip") == 0) {
        if (!arity(checker, expr, 1)) return 1;
        arg_type(checker, expr, 0, integer_type);
        expr->core_method = strcmp(name, "take") == 0 ? FREYA_CORE_ITER_TAKE
                                                       : FREYA_CORE_ITER_SKIP;
        *result_out = freya_checker_iterator_of(checker, elem, expr->span);
        return 1;
    }
    if (strcmp(name, "enumerate") == 0) {
        if (!arity(checker, expr, 0)) return 1;
        expr->core_method = FREYA_CORE_ITER_ENUMERATE;
        *result_out = freya_checker_iterator_of(
            checker,
            freya_checker_pair_of(checker, integer_type, elem,
                                  expr->span),
            expr->span);
        return 1;
    }
    if (strcmp(name, "zip") == 0) {
        FreyaType *other;
        FreyaType *other_elem = NULL;
        FreyaExpr *arg;
        if (!arity(checker, expr, 1)) return 1;
        arg = *(FreyaExpr **)freya_vec_get(&expr->args, 0);
        other = freya_checker_check_expr(checker, arg, NULL);
        if (!freya_checker_iterable_elem(checker, arg, other, &other_elem)) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_INVALID,
                               "zip expects an iterable argument");
            other_elem = elem;
        }
        expr->core_method = FREYA_CORE_ITER_ZIP;
        *result_out = freya_checker_iterator_of(
            checker,
            freya_checker_pair_of(checker, elem, other_elem,
                                  expr->span),
            expr->span);
        return 1;
    }
    if (strcmp(name, "collect") == 0) {
        if (!arity(checker, expr, 0)) return 1;
        expr->core_method = FREYA_CORE_ITER_COLLECT;
        *result_out = freya_checker_array_of(checker, elem, expr->span);
        return 1;
    }
    if (strcmp(name, "count") == 0) {
        if (!arity(checker, expr, 0)) return 1;
        expr->core_method = FREYA_CORE_ITER_COUNT;
        *result_out = integer_type;
        return 1;
    }
    if (strcmp(name, "sum") == 0) {
        if (!arity(checker, expr, 0)) return 1;
        if (!freya_kind_is_numeric(elem->kind)) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_OPERATOR,
                               "sum requires numeric elements");
        }
        expr->core_method = freya_kind_is_float(elem->kind)
                                ? FREYA_CORE_ITER_SUM_FLOAT
                                : FREYA_CORE_ITER_SUM_INTEGER;
        *result_out = elem;
        return 1;
    }
    if (strcmp(name, "any") == 0 || strcmp(name, "all") == 0) {
        if (!arity(checker, expr, 1)) return 1;
        closure_arg(checker, expr, elem, boolean_type, name);
        expr->core_method =
            strcmp(name, "any") == 0 ? FREYA_CORE_ITER_ANY : FREYA_CORE_ITER_ALL;
        *result_out = boolean_type;
        return 1;
    }
    if (strcmp(name, "find") == 0) {
        if (!arity(checker, expr, 1)) return 1;
        closure_arg(checker, expr, elem, boolean_type, "find");
        expr->core_method = FREYA_CORE_ITER_FIND;
        *result_out = freya_checker_option_of(checker, elem, expr->span);
        return 1;
    }
    if (strcmp(name, "for_each") == 0) {
        if (!arity(checker, expr, 1)) return 1;
        closure_arg(checker, expr, elem, void_type, "for_each");
        expr->core_method = FREYA_CORE_ITER_FOR_EACH;
        *result_out = void_type;
        return 1;
    }
    if (strcmp(name, "fold") == 0 || strcmp(name, "reduce") == 0) {
        FreyaType *init;
        FreyaType *closure;
        if (!arity(checker, expr, 2)) return 1;
        init = arg_type(checker, expr, 0, NULL);
        {
            FreyaType *expected_fn = make_kind(
                checker, FREYA_TYPE_FUNCTION, expr->span);
            FREYA_VEC_PUSH(checker->arena, &expected_fn->params,
                           FreyaType *, init);
            FREYA_VEC_PUSH(checker->arena, &expected_fn->params,
                           FreyaType *, elem);
            expected_fn->return_type = init;
            closure = arg_type(checker, expr, 1, expected_fn);
        }
        if (closure->kind != FREYA_TYPE_FUNCTION ||
            closure->params.count != 2 ||
            !freya_type_equal(*(FreyaType **)freya_vec_get(&closure->params, 0),
                              init) ||
            !freya_type_equal(*(FreyaType **)freya_vec_get(&closure->params, 1),
                              elem) ||
            !freya_type_equal(closure->return_type, init)) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_INVALID,
                               "fold expects an initial value and "
                               "Function(IMMUTABLE VALUE accumulator, IMMUTABLE VALUE element) returns accumulator");
        }
        expr->core_method = FREYA_CORE_ITER_FOLD;
        *result_out = init;
        return 1;
    }
    (void)receiver;
    return 0;
}

/* The bare or SHARED form of a container receiver type:
   clone() returns the bare shallow clone, share() the
   SHARED form. Elements keep their own form. */
static FreyaType *container_form_type(FreyaChecker *checker,
                                      FreyaType *receiver,
                                      int shared, FreyaSpan span) {
    FreyaType *result = freya_checker_clone_type(checker, receiver);
    result->is_shared = shared;
    result->binding_is_mutable = 0;
    result->binding_is_reference = 0;
    result->span = span;
    return result;
}

static int check_container_form_method(FreyaChecker *checker,
                                       FreyaExpr *expr,
                                       FreyaType *receiver,
                                       FreyaType **result_out) {
    if (strcmp(expr->text, "clone") != 0 &&
        strcmp(expr->text, "share") != 0) {
        return 0;
    }
    if (!arity(checker, expr, 0)) return 1;
    expr->core_method = strcmp(expr->text, "clone") == 0
                            ? FREYA_CORE_CONTAINER_CLONE
                            : FREYA_CORE_CONTAINER_SHARE;
    *result_out = container_form_type(
        checker, receiver,
        expr->core_method == FREYA_CORE_CONTAINER_SHARE, expr->span);
    return 1;
}

static int is_enum_named(FreyaType *type, const char *name) {
    return type->kind == FREYA_TYPE_ENUM && type->struct_name != NULL &&
           strcmp(type->struct_name, name) == 0;
}

/* The iterator adapter and terminal names. Only these
   probe the receiver for an Iterator implement: probing
   for every core name would record trait dispatch on a
   plain container method call such as push. */
static int is_iterator_method_name(const char *name) {
    static const char *const names[] = {
        "map", "filter", "take", "skip", "enumerate", "zip",
        "collect", "count", "sum", "any", "all", "find",
        "for_each", "fold", "reduce",
    };
    size_t i;
    for (i = 0; i < sizeof names / sizeof names[0]; i++) {
        if (strcmp(name, names[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

int freya_checker_check_core_method(FreyaChecker *checker, FreyaExpr *expr,
                                    FreyaType *receiver,
                                    FreyaType **result_out) {
    const char *name = expr->text;
    FreyaType *boolean_type = make_kind(checker, FREYA_TYPE_BOOLEAN, expr->span);
    FreyaType *integer_type = make_kind(checker, FREYA_TYPE_INTEGER, expr->span);
    FreyaType *string_type = make_kind(checker, FREYA_TYPE_STRING, expr->span);
    FreyaType *void_type = make_kind(checker, FREYA_TYPE_VOID, expr->span);
    FreyaType *elem = NULL;
    size_t user_type_args = expr->type_args.count;
    if (expr->type_args.count > 0) {
        /* Core methods infer from receiver and closure types. */
        size_t i;
        for (i = 0; i < expr->type_args.count; i++) {
            freya_checker_validate_type(
                checker, *(FreyaType **)freya_vec_get(&expr->type_args, i), 0,
                "a type argument");
        }
    }
    if (is_iterator_method_name(name) &&
        freya_checker_iterable_elem(checker, expr, receiver, &elem)) {
        if (check_iterator_method(checker, expr, receiver, elem, result_out)) {
            if (user_type_args > 0) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                                   "core method '%s' takes no explicit "
                                   "type arguments",
                                   name);
            }
            return 1;
        }
    }
    if (receiver->kind == FREYA_TYPE_CALLBACK) {
        if (strcmp(name, "release") == 0 ||
            strcmp(name, "is_released") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = strcmp(name, "release") == 0
                                    ? FREYA_CORE_CALLBACK_RELEASE
                                    : FREYA_CORE_CALLBACK_IS_RELEASED;
            *result_out = boolean_type;
            return 1;
        }
        if (strcmp(name, "pointer") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            if (!checker->in_unsafe) {
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_FFI_UNSAFE_REQUIRED,
                    "Callback.pointer exposes a raw C function pointer "
                    "and must be inside an unsafe expression");
            }
            expr->core_method = FREYA_CORE_CALLBACK_PTR;
            *result_out = make_kind(checker, FREYA_TYPE_PTR,
                                    expr->span);
            return 1;
        }
        return 0;
    }
    if (is_enum_named(receiver, "Maybe") && receiver->type_args.count == 1) {
        FreyaType *inner = *(FreyaType **)freya_vec_get(&receiver->type_args, 0);
        if (strcmp(name, "is_some") == 0 || strcmp(name, "is_none") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = strcmp(name, "is_some") == 0
                                    ? FREYA_CORE_OPTION_IS_SOME
                                    : FREYA_CORE_OPTION_IS_NONE;
            *result_out = boolean_type;
            return 1;
        }
        if (strcmp(name, "value_or") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, inner);
            expr->core_method = FREYA_CORE_OPTION_VALUE_OR;
            *result_out = inner;
            return 1;
        }
        if (strcmp(name, "map") == 0) {
            FreyaType *closure;
            if (!arity(checker, expr, 1)) return 1;
            closure = closure_arg(checker, expr, inner, NULL, "Maybe.map");
            expr->core_method = FREYA_CORE_OPTION_MAP;
            *result_out = freya_checker_option_of(
                checker,
                closure->kind == FREYA_TYPE_FUNCTION ? closure->return_type
                                                     : inner,
                expr->span);
            return 1;
        }
        if (strcmp(name, "and_then") == 0) {
            FreyaType *closure;
            if (!arity(checker, expr, 1)) return 1;
            closure = closure_arg(checker, expr, inner, NULL, "Maybe.and_then");
            if (closure->kind == FREYA_TYPE_FUNCTION &&
                !is_enum_named(closure->return_type, "Maybe")) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_MISMATCH,
                                   "Maybe.and_then closure must return "
                                   "Maybe OF U");
            }
            expr->core_method = FREYA_CORE_OPTION_AND_THEN;
            *result_out = closure->kind == FREYA_TYPE_FUNCTION
                              ? closure->return_type
                              : receiver;
            return 1;
        }
        return 0;
    }
    if (is_enum_named(receiver, "Result") && receiver->type_args.count == 2) {
        FreyaType *inner = *(FreyaType **)freya_vec_get(&receiver->type_args, 0);
        FreyaType *error = *(FreyaType **)freya_vec_get(&receiver->type_args, 1);
        if (strcmp(name, "is_success") == 0 || strcmp(name, "is_failure") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = strcmp(name, "is_success") == 0
                                    ? FREYA_CORE_RESULT_IS_SUCCESS
                                    : FREYA_CORE_RESULT_IS_FAILURE;
            *result_out = boolean_type;
            return 1;
        }
        if (strcmp(name, "value_or") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, inner);
            expr->core_method = FREYA_CORE_RESULT_VALUE_OR;
            *result_out = inner;
            return 1;
        }
        if (strcmp(name, "map") == 0) {
            FreyaType *closure;
            if (!arity(checker, expr, 1)) return 1;
            closure = closure_arg(checker, expr, inner, NULL, "Result.map");
            expr->core_method = FREYA_CORE_RESULT_MAP;
            *result_out = freya_checker_generic_of(
                checker, FREYA_TYPE_ENUM, "Result",
                closure->kind == FREYA_TYPE_FUNCTION ? closure->return_type
                                                     : inner,
                error, expr->span);
            return 1;
        }
        if (strcmp(name, "and_then") == 0) {
            FreyaType *closure;
            if (!arity(checker, expr, 1)) return 1;
            closure = closure_arg(checker, expr, inner, NULL, "Result.and_then");
            if (closure->kind == FREYA_TYPE_FUNCTION &&
                (!is_enum_named(closure->return_type, "Result") ||
                 closure->return_type->type_args.count != 2 ||
                 !freya_type_equal(
                     *(FreyaType **)freya_vec_get(
                         &closure->return_type->type_args, 1),
                     error))) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_MISMATCH,
                                   "Result.and_then closure must return "
                                   "Result OF U AND E with the same E");
            }
            expr->core_method = FREYA_CORE_RESULT_AND_THEN;
            *result_out = closure->kind == FREYA_TYPE_FUNCTION
                              ? closure->return_type
                              : receiver;
            return 1;
        }
        return 0;
    }
    if (receiver->kind == FREYA_TYPE_ARRAY) {
        FreyaType *inner = receiver->elem;
        if (strcmp(name, "push") == 0) {
            mutable_receiver(checker, expr, receiver);
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, inner);
            expr->core_method = FREYA_CORE_ARRAY_PUSH;
            *result_out = void_type;
            return 1;
        }
        if (strcmp(name, "pop") == 0) {
            mutable_receiver(checker, expr, receiver);
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_ARRAY_POP;
            *result_out = freya_checker_option_of(checker, inner, expr->span);
            return 1;
        }
        if (strcmp(name, "insert") == 0) {
            mutable_receiver(checker, expr, receiver);
            if (!arity(checker, expr, 2)) return 1;
            arg_type(checker, expr, 0, integer_type);
            arg_type(checker, expr, 1, inner);
            expr->core_method = FREYA_CORE_ARRAY_INSERT;
            *result_out = void_type;
            return 1;
        }
        if (strcmp(name, "remove") == 0) {
            mutable_receiver(checker, expr, receiver);
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, integer_type);
            expr->core_method = FREYA_CORE_ARRAY_REMOVE;
            *result_out = freya_checker_option_of(checker, inner, expr->span);
            return 1;
        }
        if (strcmp(name, "contains") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            if (!scalar_equality(inner)) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_REQUIREMENT,
                                   "contains requires contents-comparable elements");
            }
            arg_type(checker, expr, 0, inner);
            expr->core_method = FREYA_CORE_ARRAY_CONTAINS;
            *result_out = boolean_type;
            return 1;
        }
        if (strcmp(name, "sort") == 0) {
            mutable_receiver(checker, expr, receiver);
            if (expr->args.count == 0) {
                if (!freya_kind_is_numeric(inner->kind) &&
                    inner->kind != FREYA_TYPE_STRING &&
                    inner->kind != FREYA_TYPE_CHARACTER) {
                    freya_checker_diag(checker, expr->span,
                        FREYA_DIAG_TYPE_REQUIREMENT,
                                       "sort without a comparator requires "
                                       "numeric, character, or string elements");
                }
            } else if (expr->args.count == 1) {
                FreyaType *closure = arg_type(checker, expr, 0, NULL);
                if (closure->kind != FREYA_TYPE_FUNCTION ||
                    closure->params.count != 2 ||
                    (*(FreyaType **)freya_vec_get(&closure->params, 0))
                        ->binding_is_reference ||
                    (*(FreyaType **)freya_vec_get(&closure->params, 1))
                        ->binding_is_reference ||
                    closure->return_type->binding_is_reference ||
                    !freya_type_equal(
                        *(FreyaType **)freya_vec_get(&closure->params, 0),
                        inner) ||
                    !freya_type_equal(
                        *(FreyaType **)freya_vec_get(&closure->params, 1),
                        inner) ||
                    closure->return_type->kind != FREYA_TYPE_INTEGER) {
                    freya_checker_diag(checker, expr->span,
                        FREYA_DIAG_TYPE_MISMATCH,
                                       "sort comparator must be "
                                       "Function(IMMUTABLE VALUE element, IMMUTABLE VALUE element) returns integer");
                }
            } else {
                arity(checker, expr, 1);
                return 1;
            }
            expr->core_method = FREYA_CORE_ARRAY_SORT;
            *result_out = receiver;
            return 1;
        }
        if (strcmp(name, "reverse") == 0) {
            mutable_receiver(checker, expr, receiver);
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_ARRAY_REVERSE;
            *result_out = receiver;
            return 1;
        }
        if (strcmp(name, "clear") == 0) {
            mutable_receiver(checker, expr, receiver);
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_ARRAY_CLEAR;
            *result_out = void_type;
            return 1;
        }
        if (strcmp(name, "join") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            if (inner->kind != FREYA_TYPE_STRING) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_REQUIREMENT,
                                   "join requires a string array");
            }
            arg_type(checker, expr, 0, string_type);
            expr->core_method = FREYA_CORE_ARRAY_JOIN;
            *result_out = string_type;
            return 1;
        }
        if (check_container_form_method(checker, expr, receiver,
                                        result_out)) {
            return 1;
        }
        return 0;
    }
    if (receiver->kind == FREYA_TYPE_STRING) {
        if (strcmp(name, "split") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, string_type);
            expr->core_method = FREYA_CORE_STRING_SPLIT;
            *result_out = freya_checker_array_of(
                checker, string_type, expr->span);
            return 1;
        }
        if (strcmp(name, "trim") == 0 || strcmp(name, "upper") == 0 ||
            strcmp(name, "lower") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = strcmp(name, "trim") == 0
                                    ? FREYA_CORE_STRING_TRIM
                                    : strcmp(name, "upper") == 0
                                          ? FREYA_CORE_STRING_UPPER
                                          : FREYA_CORE_STRING_LOWER;
            *result_out = string_type;
            return 1;
        }
        if (strcmp(name, "starts_with") == 0 ||
            strcmp(name, "ends_with") == 0 ||
            strcmp(name, "contains") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, string_type);
            expr->core_method = strcmp(name, "starts_with") == 0
                                    ? FREYA_CORE_STRING_STARTS_WITH
                                    : strcmp(name, "ends_with") == 0
                                          ? FREYA_CORE_STRING_ENDS_WITH
                                          : FREYA_CORE_STRING_CONTAINS;
            *result_out = boolean_type;
            return 1;
        }
        if (strcmp(name, "replace") == 0) {
            if (!arity(checker, expr, 2)) return 1;
            arg_type(checker, expr, 0, string_type);
            arg_type(checker, expr, 1, string_type);
            expr->core_method = FREYA_CORE_STRING_REPLACE;
            *result_out = string_type;
            return 1;
        }
        if (strcmp(name, "byte_len") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_STRING_BYTE_LEN;
            *result_out = make_kind(checker, FREYA_TYPE_INTEGER, expr->span);
            return 1;
        }
        if (strcmp(name, "bytes") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_STRING_BYTES;
            *result_out = freya_checker_array_of(
                checker, make_kind(checker, FREYA_TYPE_INTEGER, expr->span),
                expr->span);
            return 1;
        }
        if (strcmp(name, "byte_at") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0,
                     make_kind(checker, FREYA_TYPE_INTEGER, expr->span));
            expr->core_method = FREYA_CORE_STRING_BYTE_AT;
            *result_out = make_kind(checker, FREYA_TYPE_INTEGER, expr->span);
            return 1;
        }
        if (strcmp(name, "characters") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_STRING_CHARS;
            *result_out = freya_checker_array_of(
                checker, make_kind(checker, FREYA_TYPE_CHARACTER, expr->span),
                expr->span);
            return 1;
        }
        if (strcmp(name, "parse_integer") == 0 ||
            strcmp(name, "parse_float") == 0 ||
            strcmp(name, "parse_i32") == 0 ||
            strcmp(name, "parse_u32") == 0 ||
            strcmp(name, "parse_u64") == 0 ||
            strcmp(name, "parse_f32") == 0) {
            FreyaTypeKind target =
                strcmp(name, "parse_integer") == 0     ? FREYA_TYPE_INTEGER
                : strcmp(name, "parse_float") == 0 ? FREYA_TYPE_FLOAT
                : strcmp(name, "parse_i32") == 0   ? FREYA_TYPE_I32
                : strcmp(name, "parse_u32") == 0   ? FREYA_TYPE_U32
                : strcmp(name, "parse_u64") == 0   ? FREYA_TYPE_U64
                                                   : FREYA_TYPE_F32;
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method =
                target == FREYA_TYPE_INTEGER     ? FREYA_CORE_STRING_PARSE_INTEGER
                : target == FREYA_TYPE_FLOAT ? FREYA_CORE_STRING_PARSE_FLOAT
                : target == FREYA_TYPE_I32   ? FREYA_CORE_STRING_PARSE_I32
                : target == FREYA_TYPE_U32   ? FREYA_CORE_STRING_PARSE_U32
                : target == FREYA_TYPE_U64   ? FREYA_CORE_STRING_PARSE_U64
                                             : FREYA_CORE_STRING_PARSE_F32;
            *result_out = freya_checker_generic_of(
                checker, FREYA_TYPE_ENUM, "Result",
                                     make_kind(checker, target, expr->span),
                                     string_type, expr->span);
            return 1;
        }
        return 0;
    }
    if (receiver->kind == FREYA_TYPE_MAP &&
        receiver->type_args.count == 2) {
        FreyaType *key =
            *(FreyaType **)freya_vec_get(&receiver->type_args, 0);
        FreyaType *value =
            *(FreyaType **)freya_vec_get(&receiver->type_args, 1);
        if (strcmp(name, "get") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, key);
            expr->core_method = FREYA_CORE_MAP_GET;
            *result_out = freya_checker_option_of(checker, value, expr->span);
            return 1;
        }
        if (strcmp(name, "get_or") == 0) {
            if (!arity(checker, expr, 2)) return 1;
            arg_type(checker, expr, 0, key);
            arg_type(checker, expr, 1, value);
            expr->core_method = FREYA_CORE_MAP_GET_OR;
            *result_out = value;
            return 1;
        }
        if (strcmp(name, "insert") == 0) {
            mutable_receiver(checker, expr, receiver);
            if (!arity(checker, expr, 2)) return 1;
            arg_type(checker, expr, 0, key);
            arg_type(checker, expr, 1, value);
            expr->core_method = FREYA_CORE_MAP_INSERT;
            *result_out = freya_checker_option_of(checker, value, expr->span);
            return 1;
        }
        if (strcmp(name, "remove") == 0) {
            mutable_receiver(checker, expr, receiver);
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, key);
            expr->core_method = FREYA_CORE_MAP_REMOVE;
            *result_out = freya_checker_option_of(checker, value, expr->span);
            return 1;
        }
        if (strcmp(name, "contains") == 0 ||
            strcmp(name, "contains_key") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, key);
            expr->core_method = FREYA_CORE_MAP_CONTAINS;
            *result_out = boolean_type;
            return 1;
        }
        if (strcmp(name, "keys") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_MAP_KEYS;
            *result_out = freya_checker_array_of(checker, key, expr->span);
            return 1;
        }
        if (strcmp(name, "values") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_MAP_VALUES;
            *result_out = freya_checker_array_of(checker, value, expr->span);
            return 1;
        }
        if (strcmp(name, "entries") == 0) {
            FreyaType *tuple = make_kind(checker, FREYA_TYPE_TUPLE,
                                         expr->span);
            if (!arity(checker, expr, 0)) return 1;
            FREYA_VEC_PUSH(checker->arena, &tuple->params, FreyaType *,
                           key);
            FREYA_VEC_PUSH(checker->arena, &tuple->params, FreyaType *,
                           value);
            expr->core_method = FREYA_CORE_MAP_ENTRIES;
            *result_out = freya_checker_array_of(checker, tuple, expr->span);
            return 1;
        }
        if (strcmp(name, "is_empty") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_COLLECTION_IS_EMPTY;
            *result_out = boolean_type;
            return 1;
        }
        if (strcmp(name, "clear") == 0) {
            mutable_receiver(checker, expr, receiver);
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_COLLECTION_CLEAR;
            *result_out = void_type;
            return 1;
        }
        if (check_container_form_method(checker, expr, receiver,
                                        result_out)) {
            return 1;
        }
        return 0;
    }
    if (receiver->kind == FREYA_TYPE_SET &&
        receiver->type_args.count == 1) {
        FreyaType *element =
            *(FreyaType **)freya_vec_get(&receiver->type_args, 0);
        if (strcmp(name, "add") == 0) {
            mutable_receiver(checker, expr, receiver);
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, element);
            expr->core_method = FREYA_CORE_SET_ADD;
            *result_out = boolean_type;
            return 1;
        }
        if (strcmp(name, "remove") == 0) {
            mutable_receiver(checker, expr, receiver);
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, element);
            expr->core_method = FREYA_CORE_SET_REMOVE;
            *result_out = boolean_type;
            return 1;
        }
        if (strcmp(name, "contains") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, element);
            expr->core_method = FREYA_CORE_SET_CONTAINS;
            *result_out = boolean_type;
            return 1;
        }
        if (strcmp(name, "elements") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_SET_ELEMENTS;
            *result_out = freya_checker_array_of(checker, element, expr->span);
            return 1;
        }
        if (strcmp(name, "is_empty") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_COLLECTION_IS_EMPTY;
            *result_out = boolean_type;
            return 1;
        }
        if (strcmp(name, "clear") == 0) {
            mutable_receiver(checker, expr, receiver);
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_COLLECTION_CLEAR;
            *result_out = void_type;
            return 1;
        }
        if (check_container_form_method(checker, expr, receiver,
                                        result_out)) {
            return 1;
        }
        return 0;
    }
    if (receiver->kind == FREYA_TYPE_TASK) {
        if (strcmp(name, "cancel") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_TASK_CANCEL;
            *result_out = boolean_type;
            return 1;
        }
        if (strcmp(name, "is_done") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_TASK_IS_DONE;
            *result_out = boolean_type;
            return 1;
        }
        return 0;
    }
    if (receiver->kind == FREYA_TYPE_FUTURE) {
        if (strcmp(name, "is_done") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_FUTURE_IS_DONE;
            *result_out = boolean_type;
            return 1;
        }
        return 0;
    }
    if (receiver->kind == FREYA_TYPE_CHANNEL) {
        FreyaType *inner = receiver->elem;
        if (strcmp(name, "send") == 0) {
            const char *blocked;
            if (!arity(checker, expr, 1)) return 1;
            blocked = freya_checker_nontransferable_kind(checker, inner);
            if (blocked != NULL) {
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_CONCURRENCY_SEND,
                    "a %s value cannot be sent between threads; "
                    "it names suspended execution in one heap - "
                    "send data, a closure, a channel, or a join "
                    "handle instead",
                    blocked);
            }
            arg_type(checker, expr, 0, inner);
            expr->core_method = FREYA_CORE_CHANNEL_SEND;
            *result_out = boolean_type;
            return 1;
        }
        if (strcmp(name, "recv") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_CHANNEL_RECV;
            *result_out = freya_checker_option_of(checker, inner, expr->span);
            return 1;
        }
        if (strcmp(name, "try_recv") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_CHANNEL_TRY_RECV;
            *result_out = freya_checker_option_of(checker, inner, expr->span);
            return 1;
        }
        if (strcmp(name, "close") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_CHANNEL_CLOSE;
            *result_out = void_type;
            return 1;
        }
        if (strcmp(name, "is_closed") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_CHANNEL_IS_CLOSED;
            *result_out = boolean_type;
            return 1;
        }
        return 0;
    }
    if (receiver->kind == FREYA_TYPE_JOIN_HANDLE) {
        if (strcmp(name, "join") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_JOIN_HANDLE_JOIN;
            *result_out = freya_checker_generic_of(
                checker, FREYA_TYPE_ENUM, "Result",
                                     receiver->elem, string_type,
                                     expr->span);
            return 1;
        }
        return 0;
    }
    if (freya_kind_is_integer(receiver->kind) &&
        (strcmp(name, "wrapping_add") == 0 ||
         strcmp(name, "wrapping_sub") == 0 ||
         strcmp(name, "wrapping_mul") == 0)) {
        if (!arity(checker, expr, 1)) return 1;
        arg_type(checker, expr, 0, receiver);
        expr->core_method = strcmp(name, "wrapping_add") == 0
                                ? FREYA_CORE_WRAPPING_ADD
                                : strcmp(name, "wrapping_sub") == 0
                                      ? FREYA_CORE_WRAPPING_SUB
                                      : FREYA_CORE_WRAPPING_MUL;
        *result_out = receiver;
        return 1;
    }
    return 0;
}

const char *freya_checker_nontransferable_kind(
    const FreyaChecker *checker, const FreyaType *type) {
    size_t i;
    const char *found;
    if (type == NULL) {
        return NULL;
    }
    if (freya_checker_type_is_task_group(checker, type)) {
        return "TaskGroup";
    }
    switch (type->kind) {
    case FREYA_TYPE_FUTURE:
        return "Future";
    case FREYA_TYPE_TASK:
        return "Task";
    case FREYA_TYPE_ITERATOR:
        return "Iterator";
    case FREYA_TYPE_CALLBACK:
        return "Callback";
    default:
        break;
    }
    if (type->elem != NULL) {
        found = freya_checker_nontransferable_kind(checker, type->elem);
        if (found != NULL) {
            return found;
        }
    }
    if (type->return_type != NULL &&
        type->kind != FREYA_TYPE_FUNCTION) {
        found = freya_checker_nontransferable_kind(checker,
                                                  type->return_type);
        if (found != NULL) {
            return found;
        }
    }
    for (i = 0; i < type->type_args.count; i++) {
        found = freya_checker_nontransferable_kind(
            checker,
            *(FreyaType *const *)freya_vec_get(&type->type_args, i));
        if (found != NULL) {
            return found;
        }
    }
    return NULL;
}
