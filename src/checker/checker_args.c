#include "checker/internal.h"

/* Call argument resolution: named arguments, literal defaults, and
   variadic packing for named functions and impl methods.
 *
 * Normalization rewrites a checked call into positional form:
 * expr->args becomes the fixed arguments in parameter order (named
 * arguments moved to their parameter, omitted defaults inserted as
 * literal clones) followed by the variadic elements, with
 * pack_variadic/variadic_count telling the compiler to pack the
 * trailing elements into one array argument. Evaluation order is
 * therefore parameter order, regardless of the order named
 * arguments were written in. */

static FreyaType *expected_param_type(FreyaChecker *checker,
                                      const FreyaParam *param,
                                      const FreyaVec *type_params,
                                      const FreyaVec *type_args) {
    if (type_params != NULL && type_args != NULL &&
        type_params->count > 0 &&
        type_args->count == type_params->count) {
        return freya_checker_substitute_type(checker, param->type,
                                             type_params, type_args);
    }
    return param->type;
}

static void check_one_arg(FreyaChecker *checker, FreyaExpr *arg,
                          FreyaType *expected) {
    FreyaType *actual = freya_checker_check_expr(checker, arg, expected);
    freya_checker_expect_type(checker, arg->span, expected, actual,
                              "argument type mismatch");
}

/* Diags once when any argument is named. For callees without
   parameter names: builtins, function values, core methods, and
   enum variants. */
void freya_checker_reject_named_args(FreyaChecker *checker,
                                     FreyaExpr *expr, const char *what) {
    size_t i;
    for (i = 0; i < expr->arg_names.count; i++) {
        const char *name =
            *(const char **)freya_vec_get(&expr->arg_names, i);
        if (name != NULL) {
            freya_checker_diag(
                checker, expr->span,
                "named argument '%s' is not supported for %s; pass "
                "arguments positionally",
                name, what);
            return;
        }
    }
}

void freya_checker_normalize_args(FreyaChecker *checker, FreyaExpr *expr,
                                  const FreyaVec *params, size_t offset,
                                  const FreyaVec *type_params,
                                  const FreyaVec *type_args,
                                  const char *callee_kind,
                                  const char *callee_name) {
    size_t total = params->count - offset;
    const FreyaParam *last = total == 0
                                 ? NULL
                                 : (const FreyaParam *)freya_vec_get(
                                       params, params->count - 1);
    int variadic = last != NULL && last->is_variadic;
    size_t fixed = variadic ? total - 1 : total;
    FreyaExpr **slots = (FreyaExpr **)freya_arena_alloc(
        checker->arena, (fixed == 0 ? 1 : fixed) * sizeof *slots);
    FreyaVec variadic_args;
    size_t positional = 0;
    int seen_named = 0;
    int too_many_reported = 0;
    size_t i;
    freya_vec_init(&variadic_args, sizeof(FreyaExpr *));
    for (i = 0; i < fixed; i++) {
        slots[i] = NULL;
    }
    for (i = 0; i < expr->args.count; i++) {
        FreyaExpr *arg = *(FreyaExpr **)freya_vec_get(&expr->args, i);
        const char *name = i < expr->arg_names.count
                               ? *(const char **)freya_vec_get(
                                     &expr->arg_names, i)
                               : NULL;
        if (name != NULL) {
            size_t j;
            int placed = 0;
            seen_named = 1;
            if (variadic && strcmp(name, last->name) == 0) {
                freya_checker_diag(
                    checker, arg->span,
                    "variadic parameter '%s' of %s '%s' cannot be "
                    "passed by name; pass its elements positionally",
                    name, callee_kind, callee_name);
                freya_checker_check_expr(checker, arg, NULL);
                continue;
            }
            for (j = 0; j < fixed; j++) {
                const FreyaParam *param = (const FreyaParam *)freya_vec_get(
                    params, offset + j);
                if (strcmp(param->name, name) != 0) {
                    continue;
                }
                if (slots[j] != NULL) {
                    freya_checker_diag(
                        checker, arg->span,
                        "argument '%s' of %s '%s' is passed twice",
                        name, callee_kind, callee_name);
                    freya_checker_check_expr(checker, arg, NULL);
                } else {
                    slots[j] = arg;
                }
                placed = 1;
                break;
            }
            if (!placed) {
                freya_checker_diag(
                    checker, arg->span,
                    "unknown argument name '%s' for %s '%s'", name,
                    callee_kind, callee_name);
                freya_checker_check_expr(checker, arg, NULL);
            }
            continue;
        }
        if (seen_named) {
            freya_checker_diag(
                checker, arg->span,
                "positional argument follows a named argument in "
                "call to %s '%s'; named arguments must come last",
                callee_kind, callee_name);
        }
        if (positional < fixed) {
            if (slots[positional] != NULL) {
                const FreyaParam *param = (const FreyaParam *)freya_vec_get(
                    params, offset + positional);
                freya_checker_diag(
                    checker, arg->span,
                    "argument '%s' of %s '%s' is passed twice",
                    param->name, callee_kind, callee_name);
                freya_checker_check_expr(checker, arg, NULL);
            } else {
                slots[positional] = arg;
            }
            positional++;
        } else if (variadic) {
            FREYA_VEC_PUSH(checker->arena, &variadic_args, FreyaExpr *,
                           arg);
        } else {
            if (!too_many_reported) {
                freya_checker_diag(
                    checker, expr->span,
                    "%s '%s' expects %zu argument(s), found %zu",
                    callee_kind, callee_name, fixed, expr->args.count);
                too_many_reported = 1;
            }
            freya_checker_check_expr(checker, arg, NULL);
        }
    }
    for (i = 0; i < fixed; i++) {
        const FreyaParam *param =
            (const FreyaParam *)freya_vec_get(params, offset + i);
        if (slots[i] == NULL) {
            if (param->default_value != NULL) {
                /* Insert a clone of the literal default; the
                   declaration node itself is never compiled. */
                FreyaExpr *clone = (FreyaExpr *)freya_arena_alloc(
                    checker->arena, sizeof *clone);
                *clone = *param->default_value;
                clone->type = NULL;
                slots[i] = clone;
            } else {
                freya_checker_diag(
                    checker, expr->span,
                    "missing argument for parameter '%s' of %s '%s'",
                    param->name, callee_kind, callee_name);
                continue;
            }
        }
        check_one_arg(checker, slots[i],
                      expected_param_type(checker, param, type_params,
                                          type_args));
    }
    if (variadic) {
        FreyaType *elem = expected_param_type(checker, last, type_params,
                                              type_args);
        for (i = 0; i < variadic_args.count; i++) {
            check_one_arg(
                checker,
                *(FreyaExpr **)freya_vec_get(&variadic_args, i), elem);
        }
    }
    expr->args.count = 0;
    expr->arg_names.count = 0;
    for (i = 0; i < fixed; i++) {
        if (slots[i] != NULL) {
            FREYA_VEC_PUSH(checker->arena, &expr->args, FreyaExpr *,
                           slots[i]);
        }
    }
    for (i = 0; i < variadic_args.count; i++) {
        FREYA_VEC_PUSH(checker->arena, &expr->args, FreyaExpr *,
                       *(FreyaExpr **)freya_vec_get(&variadic_args, i));
    }
    expr->pack_variadic = variadic;
    expr->variadic_count = variadic_args.count;
}
