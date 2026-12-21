#include "codegen/internal.h"

/* Builtin function lowering, dispatched by the builtin specification
   table. */

/* Builtin lowering, dispatched by name through one table.
   Simple builtins are a format over the generated arguments
   (and span); the rest name a handler below. cpp_is_builtin_name
   reads the same table, so the two cannot drift. */
enum BuiltinKind {
    BUILTIN_SIMPLE,
    BUILTIN_LEN,
    BUILTIN_CONVERT,
    BUILTIN_POW,
    BUILTIN_ASSERT,
    BUILTIN_ASSERT_EQ
};

typedef struct {
    const char *name;
    enum BuiltinKind kind;
    size_t argc;
    const char *format; /* %s args, then %s span when used */
    int uses_span;
} BuiltinSpec;


static const BuiltinSpec builtin_specs[] = {
    {"print", BUILTIN_SIMPLE, 1, "frt::print_value(%s)", 0},
    {"len", BUILTIN_LEN, 1, NULL, 0},
    {"int", BUILTIN_CONVERT, 1, NULL, 0},
    {"i32", BUILTIN_CONVERT, 1, NULL, 0},
    {"u32", BUILTIN_CONVERT, 1, NULL, 0},
    {"u64", BUILTIN_CONVERT, 1, NULL, 0},
    {"float", BUILTIN_CONVERT, 1, NULL, 0},
    {"f32", BUILTIN_CONVERT, 1, NULL, 0},
    {"char", BUILTIN_CONVERT, 1, NULL, 0},
    {"abs", BUILTIN_SIMPLE, 1, "frt::builtin_abs(%s, %s)", 1},
    {"min", BUILTIN_SIMPLE, 2, "frt::min_value(%s)", 0},
    {"max", BUILTIN_SIMPLE, 2, "frt::max_value(%s)", 0},
    {"sqrt", BUILTIN_SIMPLE, 1, "frt::builtin_sqrt(%s, %s)", 1},
    {"floor", BUILTIN_SIMPLE, 1, "std::floor(%s)", 0},
    {"ceil", BUILTIN_SIMPLE, 1, "std::ceil(%s)", 0},
    {"pow", BUILTIN_POW, 2, NULL, 0},
    {"assert", BUILTIN_ASSERT, 0, NULL, 0},
    {"assert_true", BUILTIN_ASSERT, 0, NULL, 0},
    {"assert_false", BUILTIN_ASSERT, 0, NULL, 0},
    {"assert_eq", BUILTIN_ASSERT_EQ, 0, NULL, 0},
    {"assert_ne", BUILTIN_ASSERT_EQ, 0, NULL, 0},
};

static const BuiltinSpec *builtin_spec(const char *name) {
    size_t i;
    for (i = 0; i < sizeof builtin_specs / sizeof builtin_specs[0];
         i++) {
        if (strcmp(name, builtin_specs[i].name) == 0) {
            return &builtin_specs[i];
        }
    }
    return NULL;
}

char *cpp_gen_builtin(Codegen *gen, FreyaIrExpr *expr,
                         const char *name) {
    char *span = cpp_span(gen, expr->span);
    char *args;
    const BuiltinSpec *spec = builtin_spec(name);
    FreyaIrExpr *first = expr->args.count > 0
                           ? *(FreyaIrExpr **)freya_vec_get(
                                 &expr->args, 0)
                           : NULL;
    if (spec == NULL) return NULL;
    switch (spec->kind) {
    case BUILTIN_SIMPLE:
        args = cpp_gen_args(gen, &expr->args, 0, spec->argc);
        return spec->uses_span
                   ? cpp_format(gen, spec->format, args, span)
                   : cpp_format(gen, spec->format, args);
    case BUILTIN_LEN:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        switch (first->type->kind) {
        case FREYA_TYPE_STRING:
            return cpp_format(gen, "frt::string_len(%s)", args);
        case FREYA_TYPE_ARRAY:
            return cpp_format(gen, "std::int64_t(%s.items->size())",
                              args);
        case FREYA_TYPE_RANGE:
            return cpp_format(gen, "%s.length()", args);
        default:
            return cpp_format(gen, "std::int64_t(%s.size())", args);
        }
    case BUILTIN_CONVERT:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::convert_number<%s>(%s, %s)",
                          cpp_type(gen, expr->type), args, span);
    case BUILTIN_POW:
        args = cpp_gen_args(gen, &expr->args, 0, 2);
        if (freya_kind_is_float(expr->type->kind)) {
            return cpp_format(gen, "std::pow(%s)", args);
        }
        return cpp_format(gen, "frt::checked_pow(%s, %s)", args,
                          span);
    case BUILTIN_ASSERT:
    case BUILTIN_ASSERT_EQ:
        break;
    }
    if (spec->kind == BUILTIN_ASSERT) {
        char *condition = cpp_gen_operand(gen, first);
        char *message = NULL;
        if (expr->args.count > 1) {
            message = cpp_gen_operand(
                gen, *(FreyaIrExpr **)freya_vec_get(&expr->args, 1));
        }
        if (strcmp(name, "assert") == 0) {
            return cpp_format(
                gen, "frt::assert_plain(%s, %s, %s)", condition,
                span,
                message != NULL
                    ? cpp_format(gen,
                                 "std::optional<std::string>(%s)",
                                 message)
                    : "std::optional<std::string>()");
        }
        return cpp_format(
            gen, "frt::assert_bool(%s, %s, \"%s\", %s)", condition,
            message != NULL
                ? cpp_format(gen,
                             "std::optional<std::string>(%s)",
                             message)
                : "std::optional<std::string>()",
            name, span);
    }
    if (spec->kind == BUILTIN_ASSERT_EQ) {
        FreyaIrExpr *second =
            *(FreyaIrExpr **)freya_vec_get(&expr->args, 1);
        char *actual = cpp_gen_operand(gen, first);
        char *expected = cpp_gen_operand(gen, second);
        char *message = NULL;
        int eq_index;
        int display_index;
        char *temp = cpp_temp(gen, "asserted");
        cpp_demand_eq(gen, first->type);
        cpp_demand_display(gen, first->type);
        eq_index = cpp_type_list_index(&gen->eq_types, first->type);
        display_index = cpp_type_list_index(&gen->display_types,
                                            first->type);
        if (expr->args.count > 2) {
            message = cpp_gen_operand(
                gen, *(FreyaIrExpr **)freya_vec_get(&expr->args, 2));
        }
        cpp_line(gen, "bool %s = eq_%d(%s, %s, 0);", temp, eq_index,
                 actual, expected);
        cpp_block_begin(gen, "if (%s%s) {", temp,
                 strcmp(name, "assert_eq") == 0 ? " == false"
                                                 : " == true");
        cpp_expr_stmt(gen, "frt::Display actual_display");
        cpp_line(gen, "display_%d(actual_display, %s, 0);",
                 display_index, actual);
        if (strcmp(name, "assert_eq") == 0) {
            cpp_expr_stmt(gen, "frt::Display expected_display");
            cpp_line(gen, "display_%d(expected_display, %s, 0);",
                     display_index, expected);
            cpp_line(gen,
                     "frt::fail(%s, \"assert_eq failed: expected \" "
                     "+ expected_display.buffer + \", got \" + "
                     "actual_display.buffer%s);",
                     span,
                     message != NULL
                         ? cpp_format(gen,
                                      " + frt::"
                                      "assert_message_suffix(%s)",
                                      message)
                         : "");
        } else {
            cpp_line(gen,
                     "frt::fail(%s, \"assert_ne failed: both "
                     "values are \" + actual_display.buffer%s);",
                     span,
                     message != NULL
                         ? cpp_format(gen,
                                      " + frt::"
                                      "assert_message_suffix(%s)",
                                      message)
                         : "");
        }
        cpp_block_end(gen);
        return freya_arena_strdup(gen->arena, "frt::Unit{}");
    }
    return NULL;
}

int cpp_is_builtin_name(const char *name) {
    return builtin_spec(name) != NULL;
}

