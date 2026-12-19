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
    /* slots is arena memory, which is zero-initialized: every
       slot starts NULL. */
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

/* Core stdlib: std.name(args), resolved by the loader into a call
   with module_alias "std". Signatures are fixed; file errors are
   Result values, never runtime errors. std.exit diverges: its type
   is the expected type when one is known, void otherwise. */
typedef struct {
    const char *name;
    FreyaStdFn id;
    size_t argc;
    FreyaTypeKind params[3];
    unsigned any_mask; /* bit i: parameter i accepts any type */
} StdSignature;

static const StdSignature STD_SIGNATURES[] = {
    {"read_file", FREYA_STD_READ_FILE, 1, {FREYA_TYPE_STRING, 0, 0}, 0},
    {"write_file", FREYA_STD_WRITE_FILE, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, 0}, 0},
    {"read_line", FREYA_STD_READ_LINE, 0, {0, 0, 0}, 0},
    {"args", FREYA_STD_ARGS, 0, {0, 0, 0}, 0},
    {"env", FREYA_STD_ENV, 1, {FREYA_TYPE_STRING, 0, 0}, 0},
    {"time_now", FREYA_STD_TIME_NOW, 0, {0, 0, 0}, 0},
    {"sleep_ms", FREYA_STD_SLEEP_MS, 1, {FREYA_TYPE_INT, 0, 0}, 0},
    {"random_seed", FREYA_STD_RANDOM_SEED, 1, {FREYA_TYPE_INT, 0, 0}, 0},
    {"random_int", FREYA_STD_RANDOM_INT, 2,
     {FREYA_TYPE_INT, FREYA_TYPE_INT, 0}, 0},
    {"exit", FREYA_STD_EXIT, 1, {FREYA_TYPE_INT, 0, 0}, 0},
    {"string_from_bytes", FREYA_STD_STRING_FROM_BYTES, 1,
     {FREYA_TYPE_ARRAY, 0, 0}, 0},
    {"json_parse", FREYA_STD_JSON_PARSE, 1, {FREYA_TYPE_STRING, 0, 0}, 0},
    {"json_stringify", FREYA_STD_JSON_STRINGIFY, 1,
     {FREYA_TYPE_ENUM, 0, 0}, 0},
    {"read_text_file", FREYA_STD_READ_TEXT_FILE, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0},
    {"write_text_file", FREYA_STD_WRITE_TEXT_FILE, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, 0}, 0},
    {"reflect_type_names", FREYA_STD_REFLECT_TYPE_NAMES, 0,
     {0, 0, 0}, 0},
    {"reflect_type_info", FREYA_STD_REFLECT_TYPE_INFO, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0},
    {"reflect_type_name", FREYA_STD_REFLECT_TYPE_NAME, 1,
     {0, 0, 0}, 1},
    {"reflect_get_field", FREYA_STD_REFLECT_GET_FIELD, 2,
     {0, FREYA_TYPE_STRING, 0}, 1},
    {"reflect_call_dyn", FREYA_STD_REFLECT_CALL_DYN, 3,
     {0, FREYA_TYPE_STRING, FREYA_TYPE_ARRAY}, 1},
    {"reflect_to_json", FREYA_STD_REFLECT_TO_JSON, 1, {0, 0, 0}, 1},
    {"reflect_from_json", FREYA_STD_REFLECT_FROM_JSON, 1,
     {FREYA_TYPE_ENUM, 0, 0}, 0},
};

static FreyaType *std_enum_type(FreyaChecker *checker, const char *name,
                                FreyaTypeKind first,
                                FreyaTypeKind second, FreyaSpan span) {
    FreyaType *type =
        freya_checker_make_type(checker, FREYA_TYPE_ENUM, span);
    type->struct_name = name;
    FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                   freya_checker_make_type(checker, first, span));
    if (second != FREYA_TYPE_ERROR) {
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                       freya_checker_make_type(checker, second, span));
    }
    return type;
}

FreyaType *freya_checker_check_std_call(FreyaChecker *checker,
                                        FreyaExpr *expr,
                                        FreyaType *expected) {
    const char *name = expr->left->text;
    const StdSignature *signature = NULL;
    size_t i;
    for (i = 0; i < sizeof STD_SIGNATURES / sizeof STD_SIGNATURES[0];
         i++) {
        if (strcmp(STD_SIGNATURES[i].name, name) == 0) {
            signature = &STD_SIGNATURES[i];
            break;
        }
    }
    freya_checker_reject_named_args(checker, expr, "a std function");
    if (expr->type_args.count > 0 &&
        !(signature != NULL &&
          signature->id == FREYA_STD_REFLECT_FROM_JSON)) {
        freya_checker_diag(checker, expr->span,
                           "std function '%s' is not generic", name);
    }
    if (signature == NULL) {
        freya_checker_diag(checker, expr->span,
                           "unknown std function 'std.%s'", name);
        for (i = 0; i < expr->args.count; i++) {
            freya_checker_check_expr(
                checker, *(FreyaExpr **)freya_vec_get(&expr->args, i),
                NULL);
        }
        return freya_checker_make_type(checker, FREYA_TYPE_ERROR,
                                       expr->span);
    }
    expr->std_id = signature->id;
    if (expr->args.count != signature->argc) {
        freya_checker_diag(checker, expr->span,
                           "std.%s expects %zu argument(s), found %zu",
                           name, signature->argc, expr->args.count);
    }
    for (i = 0; i < expr->args.count; i++) {
        FreyaType *param = NULL;
        FreyaType *actual;
        if (i < signature->argc &&
            (signature->any_mask & (1u << i)) == 0) {
            param = freya_checker_make_type(
                checker, signature->params[i], expr->span);
            if (signature->id == FREYA_STD_STRING_FROM_BYTES) {
                param->elem = freya_checker_make_type(
                    checker, FREYA_TYPE_INT, expr->span);
            }
            if (signature->id == FREYA_STD_JSON_STRINGIFY ||
                signature->id == FREYA_STD_REFLECT_FROM_JSON) {
                param->struct_name = "JsonValue";
            }
            if (signature->id == FREYA_STD_REFLECT_CALL_DYN && i == 2) {
                param->elem = freya_checker_make_type(
                    checker, FREYA_TYPE_ENUM, expr->span);
                param->elem->struct_name = "JsonValue";
            }
        }
        actual = freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, i), param);
        if (param != NULL) {
            freya_checker_expect_type(
                checker,
                (*(FreyaExpr **)freya_vec_get(&expr->args, i))->span,
                param, actual, "argument type mismatch");
        }
    }
    switch (signature->id) {
    case FREYA_STD_READ_FILE:
    case FREYA_STD_READ_TEXT_FILE:
    case FREYA_STD_STRING_FROM_BYTES:
        return std_enum_type(checker, "Result", FREYA_TYPE_STRING,
                             FREYA_TYPE_STRING, expr->span);
    case FREYA_STD_WRITE_FILE:
    case FREYA_STD_WRITE_TEXT_FILE:
        return std_enum_type(checker, "Result", FREYA_TYPE_INT,
                             FREYA_TYPE_STRING, expr->span);
    case FREYA_STD_READ_LINE:
    case FREYA_STD_ENV:
        return std_enum_type(checker, "Option", FREYA_TYPE_STRING,
                             FREYA_TYPE_ERROR, expr->span);
    case FREYA_STD_ARGS: {
        FreyaType *type =
            freya_checker_make_type(checker, FREYA_TYPE_ARRAY, expr->span);
        type->elem =
            freya_checker_make_type(checker, FREYA_TYPE_STRING, expr->span);
        return type;
    }
    case FREYA_STD_JSON_PARSE: {
        FreyaType *type =
            freya_checker_make_type(checker, FREYA_TYPE_ENUM, expr->span);
        FreyaType *json =
            freya_checker_make_type(checker, FREYA_TYPE_ENUM, expr->span);
        type->struct_name = "Result";
        json->struct_name = "JsonValue";
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                       json);
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                       freya_checker_make_type(checker,
                                               FREYA_TYPE_STRING,
                                               expr->span));
        return type;
    }
    case FREYA_STD_JSON_STRINGIFY:
        return freya_checker_make_type(checker, FREYA_TYPE_STRING,
                                       expr->span);
    case FREYA_STD_REFLECT_TYPE_NAMES: {
        FreyaType *type =
            freya_checker_make_type(checker, FREYA_TYPE_ARRAY, expr->span);
        type->elem =
            freya_checker_make_type(checker, FREYA_TYPE_STRING, expr->span);
        return type;
    }
    case FREYA_STD_REFLECT_TYPE_INFO: {
        FreyaType *type =
            freya_checker_make_type(checker, FREYA_TYPE_ENUM, expr->span);
        type->struct_name = "JsonValue";
        return type;
    }
    case FREYA_STD_REFLECT_TYPE_NAME:
        return freya_checker_make_type(checker, FREYA_TYPE_STRING,
                                       expr->span);
    case FREYA_STD_REFLECT_GET_FIELD:
    case FREYA_STD_REFLECT_CALL_DYN:
    case FREYA_STD_REFLECT_TO_JSON: {
        FreyaType *type =
            freya_checker_make_type(checker, FREYA_TYPE_ENUM, expr->span);
        FreyaType *json =
            freya_checker_make_type(checker, FREYA_TYPE_ENUM, expr->span);
        type->struct_name = "Result";
        json->struct_name = "JsonValue";
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                       json);
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                       freya_checker_make_type(checker,
                                               FREYA_TYPE_STRING,
                                               expr->span));
        return type;
    }
    case FREYA_STD_REFLECT_FROM_JSON: {
        FreyaType *type =
            freya_checker_make_type(checker, FREYA_TYPE_ENUM, expr->span);
        FreyaType *target;
        type->struct_name = "Result";
        if (expr->type_args.count != 1) {
            freya_checker_diag(
                checker, expr->span,
                "std.reflect_from_json expects exactly one type "
                "argument, as in std.reflect_from_json<Point>(value)");
            target = freya_checker_make_type(checker, FREYA_TYPE_ERROR,
                                             expr->span);
        } else {
            target = freya_checker_clone_type(
                checker,
                *(FreyaType **)freya_vec_get(&expr->type_args, 0));
            freya_checker_validate_type(checker, target, 0,
                                        "a reflection target type");
        }
        expr->reflect_type = freya_checker_clone_type(checker, target);
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                       target);
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                       freya_checker_make_type(checker,
                                               FREYA_TYPE_STRING,
                                               expr->span));
        return type;
    }
    case FREYA_STD_TIME_NOW:
        return freya_checker_make_type(checker, FREYA_TYPE_FLOAT,
                                       expr->span);
    case FREYA_STD_RANDOM_INT:
        return freya_checker_make_type(checker, FREYA_TYPE_INT, expr->span);
    case FREYA_STD_EXIT:
        return expected != NULL
                   ? freya_checker_clone_type(checker, expected)
                   : freya_checker_make_type(checker, FREYA_TYPE_VOID,
                                             expr->span);
    default:
        return freya_checker_make_type(checker, FREYA_TYPE_VOID,
                                       expr->span);
    }
}
