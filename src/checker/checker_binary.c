#include "checker/internal.h"

/* Binary operator checking: the builtin scalar, string, and
   range result rules, plus operator-trait dispatch for struct,
   enum, and abstract receivers. The expression dispatch in
   checker_expr.c calls freya_checker_check_binary; the result
   rules alone are freya_checker_binary_result_type, shared with
   compile-time evaluation. */

static int scalar_equality_type_seen(FreyaChecker *checker,
                                     const FreyaType *type,
                                     FreyaVec *seen_enums) {
    size_t i;
    if (freya_kind_is_numeric(type->kind) ||
        type->kind == FREYA_TYPE_BOOLEAN || type->kind == FREYA_TYPE_STRING ||
        type->kind == FREYA_TYPE_CHARACTER ||
        type->kind == FREYA_TYPE_RANGE) {
        return 1;
    }
    if (type->kind == FREYA_TYPE_ARRAY) {
        return type->elem != NULL &&
               scalar_equality_type_seen(checker, type->elem, seen_enums);
    }
    if (type->kind == FREYA_TYPE_MAP) {
        return type->type_args.count == 2 &&
               scalar_equality_type_seen(
                   checker,
                   *(FreyaType *const *)freya_vec_get(
                       &type->type_args, 1),
                   seen_enums);
    }
    if (type->kind == FREYA_TYPE_SET) {
        return type->type_args.count == 1 &&
               scalar_equality_type_seen(
                   checker,
                   *(FreyaType *const *)freya_vec_get(
                       &type->type_args, 0),
                   seen_enums);
    }
    if (type->kind == FREYA_TYPE_TUPLE) {
        for (i = 0; i < type->params.count; i++) {
            if (!scalar_equality_type_seen(
                    checker,
                    *(FreyaType *const *)freya_vec_get(&type->params, i),
                    seen_enums)) {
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
        /* A recursive enumeration payload (a SHARED Map of
           Node inside Node) is coinductively comparable:
           re-entering the same declaration on this path is
           not new evidence against equality. */
        for (i = 0; i < seen_enums->count; i++) {
            if (strcmp(*(const char *const *)freya_vec_get(
                           seen_enums, i),
                       decl->name) == 0) {
                return 1;
            }
        }
        FREYA_VEC_PUSH(checker->arena, seen_enums, const char *,
                       decl->name);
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
                if (!scalar_equality_type_seen(checker, payload,
                                               seen_enums)) {
                    return 0;
                }
            }
        }
        return 1;
    }
    return 0;
}

static int scalar_equality_type(FreyaChecker *checker,
                                const FreyaType *type) {
    FreyaVec seen_enums;
    freya_vec_init(&seen_enums, sizeof(const char *));
    return scalar_equality_type_seen(checker, type, &seen_enums);
}

static void clear_shared_form(FreyaType *type) {
    size_t i;
    if (type == NULL) return;
    type->is_shared = 0;
    clear_shared_form(type->elem);
    clear_shared_form(type->return_type);
    for (i = 0; i < type->type_args.count; i++) {
        clear_shared_form(
            *(FreyaType **)freya_vec_get(&type->type_args, i));
    }
    for (i = 0; i < type->params.count; i++) {
        clear_shared_form(
            *(FreyaType **)freya_vec_get(&type->params, i));
    }
}

/* Contents equality compares across the bare and SHARED
   forms at every nesting level: the form states sharing,
   not contents, so a SHARED array equals a bare array with
   the same elements. */
static int type_equal_ignoring_shared(FreyaChecker *checker,
                                      const FreyaType *left,
                                      const FreyaType *right) {
    FreyaType *left_copy = freya_checker_clone_type(checker, left);
    FreyaType *right_copy = freya_checker_clone_type(checker, right);
    clear_shared_form(left_copy);
    clear_shared_form(right_copy);
    return freya_type_equal(left_copy, right_copy);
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
        if (left->kind != FREYA_TYPE_BOOLEAN ||
            right->kind != FREYA_TYPE_BOOLEAN) {
            freya_checker_diag(checker, span, FREYA_DIAG_TYPE_OPERATOR,
                 "logical operators require boolean operands, found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
        }
        return freya_checker_make_type(checker, FREYA_TYPE_BOOLEAN, span);
    case FREYA_OP_EQ:
    case FREYA_OP_NE:
        if (!type_equal_ignoring_shared(checker, left, right) ||
            !scalar_equality_type(checker, left)) {
            freya_checker_diag(checker, span, FREYA_DIAG_TYPE_OPERATOR,
                 "equality requires two values of the same "
                 "contents-comparable type, found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
        }
        return freya_checker_make_type(checker, FREYA_TYPE_BOOLEAN, span);
    case FREYA_OP_LT:
    case FREYA_OP_LE:
    case FREYA_OP_GT:
    case FREYA_OP_GE:
        if (!freya_type_equal(left, right) ||
            (!freya_kind_is_numeric(left->kind) &&
             left->kind != FREYA_TYPE_STRING &&
             left->kind != FREYA_TYPE_CHARACTER)) {
            freya_checker_diag(checker, span, FREYA_DIAG_TYPE_OPERATOR,
                 "comparison requires two numeric operands of the "
                 "same type or two strings, found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
        }
        return freya_checker_make_type(checker, FREYA_TYPE_BOOLEAN, span);
    case FREYA_OP_IN:
    case FREYA_OP_NOT_IN:
        if (right->kind == FREYA_TYPE_ARRAY) {
            if (!type_equal_ignoring_shared(checker, left,
                                            right->elem) ||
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
                left->kind != FREYA_TYPE_CHARACTER) {
                freya_checker_diag(checker, span, FREYA_DIAG_TYPE_OPERATOR,
                     "membership in a string requires a string "
                     "substring or a character, found %s",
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
                    right->kind == FREYA_TYPE_MAP ? "map" : "SET",
                    right->kind == FREYA_TYPE_MAP ? "key" : "element",
                    freya_type_name(left, left_name,
                                    sizeof left_name));
            }
        } else if (right->kind == FREYA_TYPE_RANGE) {
            if (left->kind != FREYA_TYPE_INTEGER) {
                freya_checker_diag(checker, span, FREYA_DIAG_TYPE_OPERATOR,
                     "membership in a range requires an integer, found %s",
                     freya_type_name(left, left_name, sizeof left_name));
            }
        } else {
            freya_checker_diag(checker, span, FREYA_DIAG_TYPE_OPERATOR,
                 "membership requires an array, string, range, map, "
                 "or set on the right, found %s",
                 freya_type_name(right, right_name, sizeof right_name));
        }
        return freya_checker_make_type(checker, FREYA_TYPE_BOOLEAN, span);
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
        /* The shift count is an integer or the shifted type itself. */
        if (!freya_kind_is_integer(left->kind) ||
            (right->kind != FREYA_TYPE_INTEGER &&
             !freya_type_equal(left, right))) {
            freya_checker_diag(checker, span, FREYA_DIAG_TYPE_OPERATOR,
                 "shift requires an integer value and an integer or "
                 "same-type count, found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
            return freya_checker_error_type(checker, span);
        }
        return left;
    case FREYA_OP_ADD:
        if ((left->kind == FREYA_TYPE_STRING ||
             left->kind == FREYA_TYPE_CHARACTER) &&
            (right->kind == FREYA_TYPE_STRING ||
             right->kind == FREYA_TYPE_CHARACTER) &&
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
             right->kind == FREYA_TYPE_INTEGER) ||
            (left->kind == FREYA_TYPE_INTEGER &&
             right->kind == FREYA_TYPE_STRING)) {
            return freya_checker_make_type(checker, FREYA_TYPE_STRING, span);
        }
        if (!freya_type_equal(left, right) ||
            !freya_kind_is_numeric(left->kind)) {
            freya_checker_diag(checker, span, FREYA_DIAG_TYPE_OPERATOR,
                 "multiplication requires two numeric operands of "
                 "the same type, or a string and an integer repeat "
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

FreyaType *freya_checker_check_binary(FreyaChecker *checker, FreyaExpr *expr) {
    FreyaType *left = freya_checker_check_expr(checker, expr->left, NULL);
    FreyaType *right = freya_checker_check_expr(checker, expr->right, NULL);
    if (expr->op == FREYA_OP_IDENTICAL ||
        expr->op == FREYA_OP_NOT_IDENTICAL) {
        /* Identity comparison: IDENTICAL TO compares places,
           not values, and wins over an Eq implement. At least
           one operand must be a reference place; the other
           must also be a place of the same type and is
           promoted. EQUAL always compares values. */
        if (!freya_checker_expr_is_reference_place(checker,
                                                   expr->left) &&
            !freya_checker_expr_is_reference_place(checker,
                                                   expr->right) &&
            left->kind != FREYA_TYPE_ERROR &&
            right->kind != FREYA_TYPE_ERROR) {
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_TYPE_OPERATOR,
                "identical to requires a reference place on at "
                "least one side; use equal for value comparison");
        }
        if (!freya_type_equal(left, right) &&
            left->kind != FREYA_TYPE_ERROR &&
            right->kind != FREYA_TYPE_ERROR) {
            char left_name[160];
            char right_name[160];
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_TYPE_OPERATOR,
                "identity equality requires two places of the "
                "same type, found %s and %s",
                freya_type_name(left, left_name, sizeof left_name),
                freya_type_name(right, right_name,
                                sizeof right_name));
        }
        freya_checker_mark_reference_place(
            checker, expr->left, left, 0, "identity equality");
        freya_checker_mark_reference_place(
            checker, expr->right, right, 0, "identity equality");
        expr->identity_equality = 1;
        return freya_checker_make_type(checker, FREYA_TYPE_BOOLEAN,
                                       expr->span);
    }
    const char *trait_name = NULL;
    const char *method_name = NULL;
    FreyaTraitMethodMatch tmatch;
    /* Operator overloading through the builtin traits. Builtin
       scalar/string/range semantics keep precedence because trait
       dispatch only applies to structure, enumeration, exact-form
       container, and abstract receivers with an implement; an Eq
       implement on a scalar-payload enum therefore wins over
       builtin enum equality. Cross-form container equality has
       different operand types and remains contents equality. */
    if ((freya_checker_is_trait_receiver_type(left) ||
         left->kind == FREYA_TYPE_PARAM) &&
        freya_type_equal(left, right) &&
        freya_checker_operator_trait(expr->op, &trait_name,
                                     &method_name) &&
        freya_checker_find_trait_method_in(checker, left, trait_name,
                                           method_name, &tmatch) &&
        (tmatch.implement != NULL ||
         left->kind == FREYA_TYPE_PARAM)) {
        freya_checker_annotate_trait_dispatch(checker, expr, &tmatch,
                                              left, method_name);
        if (expr->op == FREYA_OP_EQ || expr->op == FREYA_OP_NE ||
            expr->op == FREYA_OP_LT || expr->op == FREYA_OP_LE ||
            expr->op == FREYA_OP_GT || expr->op == FREYA_OP_GE) {
            return freya_checker_make_type(checker, FREYA_TYPE_BOOLEAN,
                                           expr->span);
        }
        return left;
    }
    return freya_checker_binary_result_type(checker, expr->op, left, right, expr->span);
}
