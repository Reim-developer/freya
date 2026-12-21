#include "codegen/internal.h"

#include <math.h>

/* Expression lowering. gen_expr returns a C++ expression string
   and may emit preceding statements into the current buffer, so
   match, ?, await, writeback and conditional branches lower to
   real statements in the enclosing function. Subexpressions with
   observable effects are materialized into temporaries in source
   order, because C++ operand and argument order is unspecified. */

static int expr_is_simple(FreyaExpr *expr) {
    switch (expr->kind) {
    case FREYA_EXPR_INT:
    case FREYA_EXPR_FLOAT:
    case FREYA_EXPR_BOOL:
    case FREYA_EXPR_STRING:
    case FREYA_EXPR_NAME:
        return 1;
    case FREYA_EXPR_FIELD:
        return expr_is_simple(expr->left);
    case FREYA_EXPR_ENUM_VARIANT:
        return expr->args.count == 0;
    default:
        return 0;
    }
}

/* Generates expr, materializing it into a temporary when it is
   not a simple side-effect-free form. */
static char *gen_operand(Codegen *gen, FreyaExpr *expr) {
    char *value = cpp_gen_expr(gen, expr);
    char *temp;
    if (expr_is_simple(expr)) return value;
    temp = cpp_temp(gen, "operand");
    cpp_line(gen, "auto %s = %s;", temp, value);
    return temp;
}

char *cpp_gen_args(Codegen *gen, FreyaVec *args, size_t start,
                   size_t count) {
    CppBuf buf;
    size_t i;
    char *result;
    cpp_buf_init(&buf);
    for (i = 0; i < count; i++) {
        FreyaExpr *arg =
            *(FreyaExpr **)freya_vec_get(args, start + i);
        if (i > 0) cpp_buf_puts(&buf, ", ");
        cpp_buf_puts(&buf, gen_operand(gen, arg));
    }
    result = freya_arena_strndup(gen->arena,
                                 buf.data == NULL ? "" : buf.data,
                                 buf.length);
    cpp_buf_free(&buf);
    return result;
}

static char *float_literal(Codegen *gen, double value, int is_f32) {
    char buffer[64];
    if (isnan(value)) {
        return freya_arena_strdup(
            gen->arena,
            is_f32 ? "std::numeric_limits<float>::quiet_NaN()"
                   : "std::numeric_limits<double>::quiet_NaN()");
    }
    if (isinf(value)) {
        return cpp_format(
            gen, "%sstd::numeric_limits<%s>::infinity()",
            value < 0 ? "-" : "", is_f32 ? "float" : "double");
    }
    snprintf(buffer, sizeof buffer, "%.17g", value);
    if (strchr(buffer, '.') == NULL && strchr(buffer, 'e') == NULL &&
        strchr(buffer, 'n') == NULL) {
        strncat(buffer, ".0", sizeof buffer - strlen(buffer) - 1);
    }
    if (is_f32) {
        return cpp_format(gen, "float(%s)", buffer);
    }
    return freya_arena_strdup(gen->arena, buffer);
}

static char *int_literal(Codegen *gen, FreyaExpr *expr) {
    switch (expr->literal_kind) {
    case FREYA_TYPE_CHAR:
        return cpp_format(gen, "char32_t(%lld)",
                          (long long)expr->int_value);
    case FREYA_TYPE_I32:
        return cpp_format(gen, "std::int32_t(%lld)",
                          (long long)expr->int_value);
    case FREYA_TYPE_U32:
        return cpp_format(gen, "std::uint32_t(%lluu)",
                          (unsigned long long)expr->uint_value);
    case FREYA_TYPE_U64:
        return cpp_format(gen, "std::uint64_t(%lluull)",
                          (unsigned long long)expr->uint_value);
    default:
        if (expr->int_value == INT64_MIN) {
            return freya_arena_strdup(
                gen->arena,
                "std::numeric_limits<std::int64_t>::min()");
        }
        return cpp_format(gen, "std::int64_t(%lld)",
                          (long long)expr->int_value);
    }
}

static int type_is_user(FreyaType *type) {
    return type != NULL && (type->kind == FREYA_TYPE_STRUCT ||
                            type->kind == FREYA_TYPE_ENUM);
}

char *cpp_gen_binary(Codegen *gen, FreyaOp op, FreyaType *left_type,
                     FreyaType *right_type, const char *left,
                     const char *right, FreyaSpan span,
                     const char *resolved_name) {
    FreyaTypeKind kind = left_type->kind;
    if (resolved_name != NULL && type_is_user(left_type)) {
        int index = cpp_find_function(gen, resolved_name);
        if (index >= 0) {
            if (op == FREYA_OP_NE) {
                return cpp_format(gen, "(!fn_%d(%s, %s))", index,
                                  left, right);
            }
            if (op == FREYA_OP_LT || op == FREYA_OP_LE ||
                op == FREYA_OP_GT || op == FREYA_OP_GE) {
                const char *cmp = op == FREYA_OP_LT   ? "<"
                                  : op == FREYA_OP_LE ? "<="
                                  : op == FREYA_OP_GT ? ">"
                                                      : ">=";
                return cpp_format(gen, "(fn_%d(%s, %s) %s 0)", index,
                                  left, right, cmp);
            }
            return cpp_format(gen, "fn_%d(%s, %s)", index, left,
                              right);
        }
    }
    switch (op) {
    case FREYA_OP_ADD:
        if (kind == FREYA_TYPE_STRING || kind == FREYA_TYPE_CHAR) {
            return cpp_format(gen, "frt::concat(%s, %s)", left,
                              right);
        }
        if (freya_kind_is_float(kind)) {
            return cpp_format(gen, "(%s + %s)", left, right);
        }
        return cpp_format(gen, "frt::checked_add(%s, %s, %s)", left,
                          right, cpp_span(gen, span));
    case FREYA_OP_SUB:
        if (freya_kind_is_float(kind)) {
            return cpp_format(gen, "(%s - %s)", left, right);
        }
        return cpp_format(gen, "frt::checked_sub(%s, %s, %s)", left,
                          right, cpp_span(gen, span));
    case FREYA_OP_MUL:
        if (kind == FREYA_TYPE_STRING) {
            return cpp_format(gen, "frt::string_repeat(%s, %s, %s)",
                              left, right, cpp_span(gen, span));
        }
        if (right_type->kind == FREYA_TYPE_STRING) {
            return cpp_format(gen, "frt::string_repeat(%s, %s, %s)",
                              right, left, cpp_span(gen, span));
        }
        if (freya_kind_is_float(kind)) {
            return cpp_format(gen, "(%s * %s)", left, right);
        }
        return cpp_format(gen, "frt::checked_mul(%s, %s, %s)", left,
                          right, cpp_span(gen, span));
    case FREYA_OP_DIV:
        if (freya_kind_is_float(kind)) {
            return cpp_format(gen, "frt::checked_float_div(%s, %s, %s)",
                              left, right, cpp_span(gen, span));
        }
        return cpp_format(gen, "frt::checked_div(%s, %s, %s)", left,
                          right, cpp_span(gen, span));
    case FREYA_OP_MOD:
        if (freya_kind_is_float(kind)) {
            return cpp_format(gen, "std::fmod(%s, %s)", left, right);
        }
        return cpp_format(gen, "frt::checked_mod(%s, %s, %s)", left,
                          right, cpp_span(gen, span));
    case FREYA_OP_FLOOR_DIV:
        if (freya_kind_is_float(kind)) {
            return cpp_format(
                gen, "frt::checked_float_floor_div(%s, %s, %s)", left,
                right, cpp_span(gen, span));
        }
        return cpp_format(gen, "frt::checked_floor_div(%s, %s, %s)",
                          left, right, cpp_span(gen, span));
    case FREYA_OP_POW:
        if (kind == FREYA_TYPE_FLOAT) {
            return cpp_format(gen, "std::pow(%s, %s)", left, right);
        }
        if (kind == FREYA_TYPE_F32) {
            return cpp_format(gen, "std::pow(%s, %s)", left, right);
        }
        return cpp_format(gen, "frt::checked_pow(%s, %s, %s)", left,
                          right, cpp_span(gen, span));
    case FREYA_OP_BIT_AND:
        return cpp_format(gen, "%s(%s & %s)", cpp_type(gen, left_type),
                          left, right);
    case FREYA_OP_BIT_OR:
        return cpp_format(gen, "%s(%s | %s)", cpp_type(gen, left_type),
                          left, right);
    case FREYA_OP_BIT_XOR:
        return cpp_format(gen, "%s(%s ^ %s)", cpp_type(gen, left_type),
                          left, right);
    case FREYA_OP_SHL:
        return cpp_format(gen, "frt::checked_shift_left(%s, %s, %s)",
                          left, right, cpp_span(gen, span));
    case FREYA_OP_SHR:
        return cpp_format(gen, "frt::checked_shift_right(%s, %s, %s)",
                          left, right, cpp_span(gen, span));
    case FREYA_OP_EQ:
    case FREYA_OP_NE: {
        char *equal;
        if (kind == FREYA_TYPE_MAP || kind == FREYA_TYPE_SET ||
            kind == FREYA_TYPE_ENUM || kind == FREYA_TYPE_TUPLE) {
            int index;
            cpp_demand_eq(gen, left_type);
            index = cpp_type_list_index(&gen->eq_types, left_type);
            equal = cpp_format(gen, "eq_%d(%s, %s, 0)", index, left,
                               right);
        } else {
            equal = cpp_format(gen, "(%s == %s)", left, right);
        }
        return op == FREYA_OP_EQ
                   ? equal
                   : cpp_format(gen, "(!%s)", equal);
    }
    case FREYA_OP_LT:
        return cpp_format(gen, "(%s < %s)", left, right);
    case FREYA_OP_LE:
        return cpp_format(gen, "(%s <= %s)", left, right);
    case FREYA_OP_GT:
        return cpp_format(gen, "(%s > %s)", left, right);
    case FREYA_OP_GE:
        return cpp_format(gen, "(%s >= %s)", left, right);
    case FREYA_OP_IN:
    case FREYA_OP_NOT_IN: {
        char *contains;
        if (right_type->kind == FREYA_TYPE_STRING) {
            contains = cpp_format(
                gen, "(%s.find(%s) != std::string::npos)", right,
                left);
        } else if (right_type->kind == FREYA_TYPE_MAP ||
                   right_type->kind == FREYA_TYPE_SET) {
            contains = cpp_format(gen, "%s.contains(%s)", right,
                                  left);
        } else if (right_type->kind == FREYA_TYPE_RANGE) {
            contains = cpp_format(gen, "%s.contains(%s)", right,
                                  left);
        } else {
            /* Array membership by scalar equality. */
            FreyaType *elem = right_type->elem;
            char *elem_temp = cpp_temp(gen, "member");
            cpp_demand_eq(gen, elem);
            {
                int index = cpp_type_list_index(&gen->eq_types,
                                                elem);
                cpp_line(gen, "bool %s = false;", elem_temp);
                cpp_line(gen, "for (const auto& item : *%s.items) {",
                         right);
                gen->indent++;
                if (index >= 0 && type_is_user(elem)) {
                    cpp_line(gen, "if (eq_%d(item, %s, 0)) {", index,
                             left);
                } else if (elem->kind == FREYA_TYPE_TUPLE ||
                           elem->kind == FREYA_TYPE_ENUM ||
                           elem->kind == FREYA_TYPE_RANGE) {
                    cpp_line(gen, "if (eq_%d(item, %s, 0)) {", index,
                             left);
                } else {
                    cpp_line(gen, "if (item == %s) {", left);
                }
                gen->indent++;
                cpp_line(gen, "%s = true;", elem_temp);
                cpp_line(gen, "break;");
                gen->indent--;
                cpp_line(gen, "}");
                gen->indent--;
                cpp_line(gen, "}");
            }
            contains = elem_temp;
        }
        return op == FREYA_OP_IN
                   ? contains
                   : cpp_format(gen, "(!%s)", contains);
    }
    default:
        cpp_error(gen, span,
                  "C++ code generation does not support this "
                  "operator");
        return freya_arena_strdup(gen->arena, "0");
    }
}

char *cpp_gen_unary(Codegen *gen, FreyaOp op, FreyaType *type,
                    const char *operand, FreyaSpan span,
                    const char *resolved_name) {
    if (resolved_name != NULL && type_is_user(type)) {
        int index = cpp_find_function(gen, resolved_name);
        if (index >= 0) {
            return cpp_format(gen, "fn_%d(%s)", index, operand);
        }
    }
    switch (op) {
    case FREYA_OP_NEG:
        if (freya_kind_is_float(type->kind)) {
            return cpp_format(gen, "(-%s)", operand);
        }
        return cpp_format(gen, "frt::checked_neg(%s, %s)", operand,
                          cpp_span(gen, span));
    case FREYA_OP_NOT:
        return cpp_format(gen, "(!%s)", operand);
    case FREYA_OP_BIT_NOT:
        return cpp_format(gen, "%s(~%s)", cpp_type(gen, type),
                          operand);
    case FREYA_OP_POS:
        return freya_arena_strdup(gen->arena, operand);
    default:
        cpp_error(gen, span,
                  "C++ code generation does not support this "
                  "unary operator");
        return freya_arena_strdup(gen->arena, "0");
    }
}

/* Converts an optional<T> runtime result to the Freya Option<T>
   enum value. */
static char *option_from_optional(Codegen *gen, FreyaType *option_type,
                                  const char *optional_temp) {
    return cpp_format(gen, "(%s.has_value() ? %s : %s)",
                      optional_temp,
                      cpp_enum_make(
                          gen, option_type, 0,
                          cpp_format(gen, "*%s", optional_temp)),
                      cpp_enum_make(gen, option_type, 1, ""));
}

/* Converts an IoResult<T> temporary to Result<T, string>. */
static char *result_from_io(Codegen *gen, FreyaType *result_type,
                            const char *io_temp) {
    return cpp_format(
        gen, "(%s.ok ? %s : %s)", io_temp,
        cpp_enum_make(gen, result_type, 0,
                      cpp_format(gen, "%s.value", io_temp)),
        cpp_enum_make(gen, result_type, 1,
                      cpp_format(gen, "%s.error", io_temp)));
}

/* Wraps an iterable value as frt::Iter<T>. The owner expression
   carries the checker resolution for user and dyn iterators. */
char *cpp_gen_iterable(Codegen *gen, FreyaExpr *expr,
                       FreyaExpr *owner) {
    FreyaType *type = expr->type;
    char *value;
    if (type->kind == FREYA_TYPE_ITERATOR) {
        return cpp_gen_expr(gen, expr);
    }
    if (type->kind == FREYA_TYPE_DYN) {
        char *temp;
        char *elem_type;
        value = gen_operand(gen, expr);
        temp = cpp_temp(gen, "dyn_iter");
        elem_type = cpp_type(gen, type->type_args.count > 0
                                      ? *(FreyaType **)freya_vec_get(
                                            &type->type_args, 0)
                                      : type->elem);
        cpp_line(gen, "auto %s = frt::make_iter<%s>([%s]() mutable {",
                 temp, elem_type, value);
        gen->indent++;
        cpp_line(gen, "auto next = %s.vt->m_%zu(%s.obj.get(), "
                      "%s.aux);",
                 value, owner->variant_index, value, value);
        cpp_line(gen, "if (next.tag == 1) {");
        gen->indent++;
        cpp_line(gen, "return std::optional<%s>();", elem_type);
        gen->indent--;
        cpp_line(gen, "}");
        cpp_line(gen, "return std::optional<%s>(std::get<0>("
                      "next.payload));",
                 elem_type);
        gen->indent--;
        cpp_line(gen, "});");
        return temp;
    }
    value = gen_operand(gen, expr);
    switch (type->kind) {
    case FREYA_TYPE_ARRAY:
        return cpp_format(gen, "frt::array_iter(%s)", value);
    case FREYA_TYPE_STRING:
        return cpp_format(gen, "frt::string_iter(%s)", value);
    case FREYA_TYPE_RANGE:
        return cpp_format(gen, "frt::range_iter(%s)", value);
    case FREYA_TYPE_MAP:
        return cpp_format(gen, "frt::map_iter(%s)", value);
    case FREYA_TYPE_SET:
        return cpp_format(gen, "frt::set_iter(%s)", value);
    default: {
        /* User iterator: the state is copied into the adapter;
           advancing it does not write back to the source. */
        int next_index = cpp_find_function(
            gen, owner->resolved_name != NULL ? owner->resolved_name
                                              : expr->resolved_name);
        char *temp = cpp_temp(gen, "user_iter");
        FreyaType *elem = NULL;
        if (owner->type != NULL &&
            owner->type->kind == FREYA_TYPE_ITERATOR) {
            elem = owner->type->elem;
        }
        cpp_line(gen, "auto %s = frt::make_iter<%s>([state = %s]() "
                      "mutable {",
                 temp,
                 elem != NULL ? cpp_type(gen, elem) : "std::int64_t",
                 value);
        gen->indent++;
        cpp_line(gen, "auto self = state;");
        cpp_line(gen, "auto next = fn_%d(self);", next_index);
        cpp_line(gen, "state = self;");
        cpp_line(gen, "if (next.tag == 1) {");
        gen->indent++;
        cpp_line(gen, "return std::optional<%s>();",
                 elem != NULL ? cpp_type(gen, elem) : "std::int64_t");
        gen->indent--;
        cpp_line(gen, "}");
        cpp_line(gen, "return std::optional<%s>(std::get<0>("
                      "next.payload));",
                 elem != NULL ? cpp_type(gen, elem) : "std::int64_t");
        gen->indent--;
        cpp_line(gen, "});");
        return temp;
    }
    }
}

static char *literal_pattern_value(Codegen *gen,
                                   FreyaPattern *pattern) {
    switch (pattern->literal_kind) {
    case FREYA_TYPE_FLOAT:
        return float_literal(gen, pattern->float_value, 0);
    case FREYA_TYPE_F32:
        return float_literal(gen, pattern->float_value, 1);
    case FREYA_TYPE_BOOL:
        return freya_arena_strdup(gen->arena,
                                  pattern->bool_value ? "true"
                                                      : "false");
    case FREYA_TYPE_STRING:
        return cpp_format(
            gen, "std::string(%s, %zu)",
            cpp_escape_string(gen, pattern->text,
                              pattern->text_length),
            pattern->text_length);
    case FREYA_TYPE_CHAR:
        return cpp_format(gen, "char32_t(%lld)",
                          (long long)pattern->int_value);
    case FREYA_TYPE_I32:
        return cpp_format(gen, "std::int32_t(%lld)",
                          (long long)pattern->int_value);
    case FREYA_TYPE_U32:
        return cpp_format(gen, "std::uint32_t(%lluu)",
                          (unsigned long long)pattern->uint_value);
    case FREYA_TYPE_U64:
        return cpp_format(gen, "std::uint64_t(%lluull)",
                          (unsigned long long)pattern->uint_value);
    default:
        if (pattern->int_value == INT64_MIN) {
            return freya_arena_strdup(
                gen->arena,
                "std::numeric_limits<std::int64_t>::min()");
        }
        return cpp_format(gen, "std::int64_t(%lld)",
                          (long long)pattern->int_value);
    }
}

char *cpp_pattern_test(Codegen *gen, FreyaPattern *pattern,
                       const char *path, FreyaType *type) {
    size_t i;
    CppBuf buf;
    char *result;
    switch (pattern->kind) {
    case FREYA_PATTERN_WILDCARD:
    case FREYA_PATTERN_BINDING:
        return freya_arena_strdup(gen->arena, "true");
    case FREYA_PATTERN_NAME:
        /* Resolved by the checker to a variant or binding; a
           variant carries variant_index and a qualifier. */
        if (pattern->qualifier != NULL && type != NULL &&
            type->kind == FREYA_TYPE_ENUM) {
            return cpp_format(gen, "(%s.tag == %zu)", path,
                              pattern->variant_index);
        }
        return freya_arena_strdup(gen->arena, "true");
    case FREYA_PATTERN_LITERAL:
        return cpp_format(gen, "(%s == %s)", path,
                          literal_pattern_value(gen, pattern));
    case FREYA_PATTERN_RANGE: {
        cpp_buf_init(&buf);
        cpp_buf_puts(&buf, "(");
        if (pattern->has_lo) {
            cpp_buf_printf(&buf, "%s >= %s", path,
                           cpp_format(gen, "std::int64_t(%lld)",
                                      (long long)pattern->lo));
        } else {
            cpp_buf_puts(&buf, "true");
        }
        if (pattern->has_hi) {
            cpp_buf_printf(&buf, " && %s %s %s", path,
                           pattern->inclusive ? "<=" : "<",
                           cpp_format(gen, "std::int64_t(%lld)",
                                      (long long)pattern->hi));
        }
        cpp_buf_puts(&buf, ")");
        result = freya_arena_strndup(gen->arena, buf.data, buf.length);
        cpp_buf_free(&buf);
        return result;
    }
    case FREYA_PATTERN_VARIANT: {
        char *test = cpp_format(gen, "(%s.tag == %zu)", path,
                                pattern->variant_index);
        if (pattern->sub != NULL) {
            FreyaType *payload_type = NULL;
            if (type != NULL && type->kind == FREYA_TYPE_ENUM) {
                int index = cpp_find_enum_type(gen, type);
                if (index >= 0) {
                    FreyaEnumVariant *variant =
                        (FreyaEnumVariant *)freya_vec_get(
                            &cpp_enum_at(gen, index)->variants,
                            pattern->variant_index);
                    payload_type = variant->payload;
                }
            }
            test = cpp_format(
                gen, "(%s && %s)", test,
                cpp_pattern_test(
                    gen, pattern->sub,
                    cpp_format(gen, "std::get<%zu>(%s.payload)",
                               pattern->variant_index, path),
                    payload_type));
        }
        return test;
    }
    case FREYA_PATTERN_STRUCT: {
        cpp_buf_init(&buf);
        cpp_buf_puts(&buf, "(");
        if (pattern->fields.count == 0) cpp_buf_puts(&buf, "true");
        for (i = 0; i < pattern->fields.count; i++) {
            FreyaPatternField *field =
                (FreyaPatternField *)freya_vec_get(&pattern->fields,
                                                   i);
            FreyaType *field_type = NULL;
            if (type != NULL && type->kind == FREYA_TYPE_STRUCT) {
                int index = cpp_find_struct_type(gen, type);
                if (index >= 0) {
                    FreyaStructField *decl_field =
                        (FreyaStructField *)freya_vec_get(
                            &cpp_struct_at(gen, index)->fields,
                            field->field_index);
                    field_type = decl_field->type;
                }
            }
            if (i > 0) cpp_buf_puts(&buf, " && ");
            cpp_buf_puts(&buf,
                         cpp_pattern_test(
                             gen, field->pattern,
                             cpp_format(gen, "%s.f_%s", path,
                                        field->name),
                             field_type));
        }
        cpp_buf_puts(&buf, ")");
        result = freya_arena_strndup(gen->arena, buf.data, buf.length);
        cpp_buf_free(&buf);
        return result;
    }
    case FREYA_PATTERN_TUPLE: {
        cpp_buf_init(&buf);
        cpp_buf_puts(&buf, "(");
        if (pattern->elems.count == 0) cpp_buf_puts(&buf, "true");
        for (i = 0; i < pattern->elems.count; i++) {
            FreyaType *elem_type = NULL;
            if (type != NULL && type->kind == FREYA_TYPE_TUPLE &&
                i < type->params.count) {
                elem_type = *(FreyaType **)freya_vec_get(
                    &type->params, i);
            }
            if (i > 0) cpp_buf_puts(&buf, " && ");
            cpp_buf_puts(&buf,
                         cpp_pattern_test(
                             gen,
                             *(FreyaPattern **)freya_vec_get(
                                 &pattern->elems, i),
                             cpp_format(gen, "std::get<%zu>(%s)", i,
                                        path),
                             elem_type));
        }
        cpp_buf_puts(&buf, ")");
        result = freya_arena_strndup(gen->arena, buf.data, buf.length);
        cpp_buf_free(&buf);
        return result;
    }
    case FREYA_PATTERN_AT:
        return cpp_pattern_test(gen, pattern->sub, path, type);
    default:
        cpp_error(gen, pattern->span,
                  "C++ code generation does not support this "
                  "pattern");
        return freya_arena_strdup(gen->arena, "false");
    }
}

void cpp_pattern_bind(Codegen *gen, FreyaPattern *pattern,
                      const char *path, FreyaType *type) {
    size_t i;
    switch (pattern->kind) {
    case FREYA_PATTERN_BINDING: {
        char *cpp_name = cpp_declare_local(gen, pattern->name,
                                           pattern->type, 0);
        cpp_line(gen, "%s %s = %s;",
                 cpp_type(gen, pattern->type), cpp_name, path);
        break;
    }
    case FREYA_PATTERN_NAME:
        if (pattern->qualifier == NULL) {
            char *cpp_name = cpp_declare_local(gen, pattern->name,
                                               pattern->type, 0);
            cpp_line(gen, "%s %s = %s;",
                     cpp_type(gen, pattern->type), cpp_name, path);
        }
        break;
    case FREYA_PATTERN_VARIANT:
        if (pattern->sub != NULL) {
            FreyaType *payload_type = NULL;
            if (type != NULL && type->kind == FREYA_TYPE_ENUM) {
                int index = cpp_find_enum_type(gen, type);
                if (index >= 0) {
                    FreyaEnumVariant *variant =
                        (FreyaEnumVariant *)freya_vec_get(
                            &cpp_enum_at(gen, index)->variants,
                            pattern->variant_index);
                    payload_type = variant->payload;
                }
            }
            cpp_pattern_bind(
                gen, pattern->sub,
                cpp_format(gen, "std::get<%zu>(%s.payload)",
                           pattern->variant_index, path),
                payload_type);
        }
        break;
    case FREYA_PATTERN_STRUCT:
        for (i = 0; i < pattern->fields.count; i++) {
            FreyaPatternField *field =
                (FreyaPatternField *)freya_vec_get(&pattern->fields,
                                                   i);
            FreyaType *field_type = NULL;
            if (type != NULL && type->kind == FREYA_TYPE_STRUCT) {
                int index = cpp_find_struct_type(gen, type);
                if (index >= 0) {
                    FreyaStructField *decl_field =
                        (FreyaStructField *)freya_vec_get(
                            &cpp_struct_at(gen, index)->fields,
                            field->field_index);
                    field_type = decl_field->type;
                }
            }
            cpp_pattern_bind(gen, field->pattern,
                             cpp_format(gen, "%s.f_%s", path,
                                        field->name),
                             field_type);
        }
        break;
    case FREYA_PATTERN_TUPLE:
        for (i = 0; i < pattern->elems.count; i++) {
            FreyaType *elem_type = NULL;
            if (type != NULL && type->kind == FREYA_TYPE_TUPLE &&
                i < type->params.count) {
                elem_type = *(FreyaType **)freya_vec_get(
                    &type->params, i);
            }
            cpp_pattern_bind(
                gen, *(FreyaPattern **)freya_vec_get(&pattern->elems,
                                                     i),
                cpp_format(gen, "std::get<%zu>(%s)", i, path),
                elem_type);
        }
        break;
    case FREYA_PATTERN_AT: {
        char *cpp_name = cpp_declare_local(gen, pattern->name,
                                           pattern->type, 0);
        cpp_line(gen, "%s %s = %s;", cpp_type(gen, pattern->type),
                 cpp_name, path);
        cpp_pattern_bind(gen, pattern->sub, path, type);
        break;
    }
    default:
        break;
    }
}

void cpp_gen_match_arms(Codegen *gen, const char *scrutinee_temp,
                        FreyaType *scrutinee_type, FreyaVec *arms,
                        const char *result_temp,
                        FreyaType *result_type, FreyaSpan span) {
    size_t i;
    char *matched = cpp_temp(gen, "match_done");
    (void)span;
    (void)result_type;
    cpp_line(gen, "bool %s = false;", matched);
    for (i = 0; i < arms->count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(arms, i);
        char *test = cpp_pattern_test(gen, arm->pattern,
                                      scrutinee_temp,
                                      scrutinee_type);
        size_t mark = cpp_scope_mark(gen);
        cpp_line(gen, "if (!%s && %s) {", matched, test);
        gen->indent++;
        cpp_pattern_bind(gen, arm->pattern, scrutinee_temp,
                         scrutinee_type);
        if (arm->guard != NULL) {
            char *guard = cpp_gen_expr(gen, arm->guard);
            cpp_line(gen, "if (%s) {", guard);
            gen->indent++;
        }
        if (result_temp != NULL) {
            char *value = cpp_gen_expr(gen, arm->value);
            cpp_line(gen, "%s = %s;", result_temp, value);
        } else {
            cpp_gen_block(gen, &arm->body);
        }
        cpp_line(gen, "%s = true;", matched);
        if (arm->guard != NULL) {
            gen->indent--;
            cpp_line(gen, "}");
        }
        gen->indent--;
        cpp_line(gen, "}");
        cpp_scope_leave(gen, mark);
    }
}

/* Closure creation: captures bind to the lowered lambda function,
   which takes parameters then captures. Mutable captures travel
   as the shared cell; immutable captures copy the current value. */
static char *gen_closure(Codegen *gen, FreyaExpr *expr,
                         int function_index) {
    FreyaFunction *function = cpp_function_at(gen, function_index);
    FreyaType *fn_type = expr->type;
    CppBuf captures;
    CppBuf params;
    CppBuf call_args;
    size_t i;
    char *result;
    cpp_buf_init(&captures);
    cpp_buf_init(&params);
    cpp_buf_init(&call_args);
    for (i = 0; i < expr->captures.count; i++) {
        FreyaCapture *capture =
            (FreyaCapture *)freya_vec_get(&expr->captures, i);
        CppLocal *local = cpp_lookup_local(gen, capture->name);
        if (i > 0) cpp_buf_puts(&captures, ", ");
        if (local == NULL) {
            cpp_error(gen, expr->span,
                      "C++ code generation does not support the "
                      "unknown capture '%s'",
                      capture->name);
            cpp_buf_puts(&captures, "0");
        } else if (capture->mutable) {
            cpp_buf_printf(&captures, "%s", local->cpp);
        } else if (local->cell) {
            cpp_buf_printf(&captures, "capture_%zu = *%s", i,
                           local->cpp);
        } else {
            cpp_buf_printf(&captures, "%s", local->cpp);
        }
    }
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        if (i > 0) {
            cpp_buf_puts(&params, ", ");
            cpp_buf_puts(&call_args, ", ");
        }
        if (param->is_variadic) {
            cpp_buf_printf(&params, "frt::Array<%s> p%zu",
                           cpp_type(gen, param->type), i);
        } else {
            cpp_buf_printf(&params, "%s p%zu",
                           cpp_type(gen, param->type), i);
        }
        cpp_buf_printf(&call_args, "p%zu", i);
    }
    for (i = 0; i < expr->captures.count; i++) {
        FreyaCapture *capture =
            (FreyaCapture *)freya_vec_get(&expr->captures, i);
        CppLocal *local = cpp_lookup_local(gen, capture->name);
        if (function->params.count + i > 0) {
            cpp_buf_puts(&call_args, ", ");
        }
        if (local != NULL && !capture->mutable && local->cell) {
            cpp_buf_printf(&call_args, "capture_%zu", i);
        } else if (local != NULL) {
            cpp_buf_puts(&call_args, local->cpp);
        } else {
            cpp_buf_puts(&call_args, "0");
        }
    }
    result = cpp_format(
        gen, "%s{[%s](%s) -> %s { %sfn_%d(%s); }}",
        cpp_type(gen, fn_type), captures.data, params.data,
        cpp_type(gen, fn_type->return_type),
        fn_type->return_type->kind == FREYA_TYPE_VOID ? "" : "return ",
        function_index, call_args.data);
    cpp_buf_free(&captures);
    cpp_buf_free(&params);
    cpp_buf_free(&call_args);
    return result;
}

static char *gen_function_ref(Codegen *gen, FreyaExpr *expr,
                              int function_index) {
    FreyaFunction *function = cpp_function_at(gen, function_index);
    FreyaType *fn_type = expr->type;
    CppBuf params;
    CppBuf call_args;
    size_t i;
    char *result;
    cpp_buf_init(&params);
    cpp_buf_init(&call_args);
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        if (i > 0) {
            cpp_buf_puts(&params, ", ");
            cpp_buf_puts(&call_args, ", ");
        }
        if (param->is_variadic) {
            cpp_buf_printf(&params, "frt::Array<%s> p%zu",
                           cpp_type(gen, param->type), i);
        } else {
            cpp_buf_printf(&params, "%s p%zu",
                           cpp_type(gen, param->type), i);
        }
        cpp_buf_printf(&call_args, "p%zu", i);
    }
    result = cpp_format(
        gen, "%s{[](%s) -> %s { %sfn_%d(%s); }}",
        cpp_type(gen, fn_type), params.data,
        cpp_type(gen, fn_type->return_type),
        fn_type->return_type->kind == FREYA_TYPE_VOID ? "" : "return ",
        function_index, call_args.data);
    cpp_buf_free(&params);
    cpp_buf_free(&call_args);
    return result;
}

/* Dyn coercion: the concrete value moves into a shared box; the
   vtable thunks copy it out, call the impl function, and write
   back, so var self mutation lands in the shared value. */
static char *gen_dyn_coerce(Codegen *gen, FreyaExpr *expr) {
    FreyaType *dyn_type = expr->type;
    int dyn_index = cpp_dyn_index(gen, dyn_type);
    char *value = gen_operand(gen, expr->left);
    char *temp = cpp_temp(gen, "dyn_value");
    CppDynMethod *methods = NULL;
    size_t count = cpp_dyn_methods(gen, dyn_type, &methods);
    size_t i;
    cpp_line(gen, "dyn_%d %s;", dyn_index, temp);
    if (expr->dyn_mode == FREYA_DYN_UPCAST) {
        int source_index = cpp_dyn_index(gen, expr->left->type);
        cpp_line(gen, "%s.obj = %s.obj;", temp, value);
        cpp_line(gen, "%s.concrete_name = %s.concrete_name;", temp,
                 value);
        cpp_line(gen, "{");
        gen->indent++;
        cpp_line(gen, "struct AuxPair { const void* vt; "
                      "const void* aux; };");
        cpp_line(gen, "auto pair = std::make_shared<AuxPair>("
                      "AuxPair{%s.vt, %s.aux});",
                 value, value);
        cpp_line(gen, "%s.aux = pair.get();", temp);
        cpp_line(gen, "%s.aux_owner = pair;", temp);
        gen->indent--;
        cpp_line(gen, "}");
        cpp_line(gen, "static const dyn_%d::VTable vt_%s = {",
                 dyn_index, temp);
        gen->indent++;
        for (i = 0; i < count; i++) {
            FreyaDynVtableEntry *entry =
                (FreyaDynVtableEntry *)freya_vec_get(
                    &expr->dyn_vtable, i);
            CppBuf params;
            CppBuf args;
            size_t p;
            cpp_buf_init(&params);
            cpp_buf_init(&args);
            cpp_buf_puts(&params, "void* obj, const void* aux");
            for (p = 0; p < methods[i].param_count; p++) {
                cpp_buf_printf(&params, ", %s a%zu",
                               cpp_type(gen,
                                        methods[i].param_types[p]),
                               p);
                cpp_buf_printf(&args, ", a%zu", p);
            }
            cpp_line(gen, "[](%s) -> %s {", params.data,
                     cpp_type(gen, methods[i].return_type));
            gen->indent++;
            cpp_line(gen, "struct AuxPair { const void* vt; "
                          "const void* aux; };");
            cpp_line(gen, "const auto* pair = "
                          "static_cast<const AuxPair*>(aux);");
            cpp_line(gen, "const auto* source = static_cast<const "
                          "dyn_%d::VTable*>(pair->vt);",
                     source_index);
            cpp_line(gen, "%ssource->m_%d(obj, pair->aux%s);",
                     methods[i].return_type->kind == FREYA_TYPE_VOID
                         ? ""
                         : "return ",
                     entry->slot, args.data);
            gen->indent--;
            cpp_line(gen, "},");
            cpp_buf_free(&params);
            cpp_buf_free(&args);
        }
        cpp_line(gen, "[](const dyn_%d& value, frt::DeepCopy& ctx, "
                      "frt::Span span) -> dyn_%d {",
                 dyn_index, dyn_index);
        gen->indent++;
        cpp_line(gen, "struct AuxPair { const void* vt; "
                      "const void* aux; };");
        cpp_line(gen, "const auto* pair = static_cast<const "
                      "AuxPair*>(value.aux);");
        cpp_line(gen, "const auto* source = static_cast<const "
                      "dyn_%d::VTable*>(pair->vt);",
                 source_index);
        cpp_line(gen, "dyn_%d source_value;", source_index);
        cpp_line(gen, "source_value.obj = value.obj;");
        cpp_line(gen, "source_value.aux = pair->aux;");
        cpp_line(gen, "source_value.aux_owner = value.aux_owner;");
        cpp_line(gen, "source_value.concrete_name = "
                      "value.concrete_name;");
        cpp_line(gen, "source_value.vt = source;");
        cpp_line(gen, "dyn_%d copied_source = source->clone("
                      "source_value, ctx, span);",
                 source_index);
        cpp_line(gen, "dyn_%d out;", dyn_index);
        cpp_line(gen, "out.obj = copied_source.obj;");
        cpp_line(gen, "out.concrete_name = "
                      "copied_source.concrete_name;");
        cpp_line(gen, "{");
        gen->indent++;
        cpp_line(gen, "auto new_pair = std::make_shared<AuxPair>("
                      "AuxPair{source, copied_source.aux});");
        cpp_line(gen, "out.aux = new_pair.get();");
        cpp_line(gen, "out.aux_owner = new_pair;");
        gen->indent--;
        cpp_line(gen, "}");
        cpp_line(gen, "out.vt = value.vt;");
        cpp_line(gen, "return out;");
        gen->indent--;
        cpp_line(gen, "},");
        cpp_line(gen, "[](void* obj, const void* aux, int depth) "
                      "-> frt::JsonOutcome {");
        gen->indent++;
        cpp_line(gen, "struct AuxPair { const void* vt; "
                      "const void* aux; };");
        cpp_line(gen, "const auto* pair = static_cast<const "
                      "AuxPair*>(aux);");
        cpp_line(gen, "const auto* source = static_cast<const "
                      "dyn_%d::VTable*>(pair->vt);",
                 source_index);
        cpp_line(gen, "return source->to_json(obj, pair->aux, "
                      "depth);");
        gen->indent--;
        cpp_line(gen, "}");
        gen->indent--;
        cpp_line(gen, "};");
        cpp_line(gen, "%s.vt = &vt_%s;", temp, temp);
        free(methods);
        return temp;
    }
    if (expr->dyn_mode == FREYA_DYN_ITERATOR) {
        FreyaType *elem = *(FreyaType **)freya_vec_get(
            &dyn_type->type_args, 0);
        char *iterable = cpp_gen_iterable(gen, expr->left, expr);
        char *option_name;
        FreyaType option_type;
        memset(&option_type, 0, sizeof option_type);
        option_type.kind = FREYA_TYPE_ENUM;
        {
            char mangled[512];
            freya_type_mangled_name(elem, mangled, sizeof mangled);
            option_name = cpp_format(gen, "Option<%s>", mangled);
        }
        option_type.struct_name = option_name;
        cpp_line(gen, "%s.obj = std::make_shared<frt::Iter<%s>>(%s);",
                 temp, cpp_type(gen, elem), iterable);
        cpp_line(gen, "%s.concrete_name = \"Iterator\";", temp);
        cpp_line(gen, "static const dyn_%d::VTable vt_%s = {",
                 dyn_index, temp);
        gen->indent++;
        for (i = 0; i < count; i++) {
            cpp_line(gen, "[](void* obj, const void*) -> %s {",
                     cpp_type(gen, methods[i].return_type));
            gen->indent++;
            cpp_line(gen, "auto& iter = *static_cast<frt::Iter<%s>*"
                          ">(obj);",
                     cpp_type(gen, elem));
            cpp_line(gen, "auto next = iter.next(frt::Span{});");
            cpp_line(gen, "if (!next.has_value()) {");
            gen->indent++;
            cpp_line(gen, "return %s;",
                     cpp_enum_make(gen, &option_type, 1, ""));
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "return %s;",
                     cpp_enum_make(gen, &option_type, 0, "*next"));
            gen->indent--;
            cpp_line(gen, "},");
        }
        cpp_line(gen, "[](const dyn_%d&, frt::DeepCopy&, "
                      "frt::Span span) -> dyn_%d {",
                 dyn_index, dyn_index);
        gen->indent++;
        cpp_line(gen, "frt::fail(span, \"a iterator value cannot "
                      "be sent between threads; send data, "
                      "strings, closures, or channels instead\");");
        gen->indent--;
        cpp_line(gen, "},");
        cpp_line(gen, "[](void*, const void*, int) -> "
                      "frt::JsonOutcome {");
        gen->indent++;
        cpp_line(gen, "frt::JsonOutcome out;");
        cpp_line(gen, "out.error = \"function, iterator, and cell "
                      "values cannot be reflected to JSON\";");
        cpp_line(gen, "return out;");
        gen->indent--;
        cpp_line(gen, "}");
        gen->indent--;
        cpp_line(gen, "};");
        cpp_line(gen, "%s.vt = &vt_%s;", temp, temp);
        free(methods);
        return temp;
    }
    /* Concrete and abstract modes: entries name impl functions. */
    {
        FreyaType *concrete = expr->left->type;
        char *concrete_cpp = cpp_type(gen, concrete);
        const char *concrete_name =
            concrete->kind == FREYA_TYPE_STRUCT ||
                    concrete->kind == FREYA_TYPE_ENUM
                ? concrete->struct_name
                : "value";
        cpp_demand_deepcopy(gen, concrete);
        cpp_demand_tojson(gen, concrete);
        cpp_line(gen, "%s.obj = std::make_shared<%s>(%s);", temp,
                 concrete_cpp, value);
        cpp_line(gen, "%s.concrete_name = %s;", temp,
                 cpp_escape_string(gen, concrete_name,
                                   strlen(concrete_name)));
        cpp_line(gen, "static const dyn_%d::VTable vt_%s = {",
                 dyn_index, temp);
        gen->indent++;
        for (i = 0; i < count; i++) {
            FreyaDynVtableEntry *entry =
                (FreyaDynVtableEntry *)freya_vec_get(
                    &expr->dyn_vtable, i);
            int fn_index = cpp_find_function(gen, entry->name);
            CppBuf params;
            CppBuf args;
            size_t p;
            cpp_buf_init(&params);
            cpp_buf_init(&args);
            cpp_buf_puts(&params, "void* obj, const void*");
            for (p = 0; p < methods[i].param_count; p++) {
                cpp_buf_printf(&params, ", %s a%zu",
                               cpp_type(gen,
                                        methods[i].param_types[p]),
                               p);
                cpp_buf_printf(&args, ", a%zu", p);
            }
            cpp_line(gen, "[](%s) -> %s {", params.data,
                     cpp_type(gen, methods[i].return_type));
            gen->indent++;
            cpp_line(gen, "%s& self = *static_cast<%s*>(obj);",
                     concrete_cpp, concrete_cpp);
            cpp_line(gen, "%s copy = self;", concrete_cpp);
            if (methods[i].return_type->kind == FREYA_TYPE_VOID) {
                cpp_line(gen, "fn_%d(copy%s);", fn_index, args.data);
                cpp_line(gen, "self = copy;");
            } else {
                cpp_line(gen, "auto result = fn_%d(copy%s);",
                         fn_index, args.data);
                cpp_line(gen, "self = copy;");
                cpp_line(gen, "return result;");
            }
            gen->indent--;
            cpp_line(gen, "},");
            cpp_buf_free(&params);
            cpp_buf_free(&args);
        }
        {
            int copy_index = cpp_type_list_index(
                &gen->deepcopy_types, concrete);
            int tojson_index = cpp_type_list_index(
                &gen->tojson_types, concrete);
            cpp_line(gen, "[](const dyn_%d& value, "
                          "frt::DeepCopy& ctx, frt::Span span) -> "
                          "dyn_%d {",
                     dyn_index, dyn_index);
            gen->indent++;
            cpp_line(gen, "dyn_%d out;", dyn_index);
            cpp_line(gen, "out.concrete_name = value.concrete_name;");
            cpp_line(gen, "out.vt = value.vt;");
            cpp_line(gen, "if (auto found = ctx.lookup(value.obj)) "
                          "{");
            gen->indent++;
            cpp_line(gen, "out.obj = found;");
            cpp_line(gen, "return out;");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "auto copied = std::make_shared<%s>("
                          "copy_%d(*static_cast<const %s*>("
                          "value.obj.get()), ctx, span));",
                     concrete_cpp, copy_index, concrete_cpp);
            cpp_line(gen, "ctx.remember(value.obj, "
                          "std::static_pointer_cast<void>(copied));");
            cpp_line(gen, "out.obj = copied;");
            cpp_line(gen, "return out;");
            gen->indent--;
            cpp_line(gen, "},");
            cpp_line(gen, "[](void* obj, const void*, int depth) "
                          "-> frt::JsonOutcome {");
            gen->indent++;
            cpp_line(gen, "return tojson_%d(*static_cast<const %s*>"
                          "(obj), depth);",
                     tojson_index, concrete_cpp);
            gen->indent--;
            cpp_line(gen, "}");
        }
        gen->indent--;
        cpp_line(gen, "};");
        cpp_line(gen, "%s.vt = &vt_%s;", temp, temp);
    }
    free(methods);
    return temp;
}

static char *gen_core_method(Codegen *gen, FreyaExpr *expr) {
    FreyaExpr *receiver_expr = expr->left;
    FreyaType *receiver_type = receiver_expr->type;
    FreyaCoreMethod method = expr->core_method;
    char *span = cpp_span(gen, expr->span);
    char *named_cpp = NULL;
    int named_cell = 0;
    /* Iterator adapters and terminals consume an iterable. */
    switch (method) {
    case FREYA_CORE_ITER_MAP:
    case FREYA_CORE_ITER_FILTER:
    case FREYA_CORE_ITER_TAKE:
    case FREYA_CORE_ITER_SKIP:
    case FREYA_CORE_ITER_ENUMERATE:
    case FREYA_CORE_ITER_ZIP:
    case FREYA_CORE_ITER_COLLECT:
    case FREYA_CORE_ITER_COUNT:
    case FREYA_CORE_ITER_SUM_INT:
    case FREYA_CORE_ITER_SUM_FLOAT:
    case FREYA_CORE_ITER_ANY:
    case FREYA_CORE_ITER_ALL:
    case FREYA_CORE_ITER_FIND:
    case FREYA_CORE_ITER_FOR_EACH:
    case FREYA_CORE_ITER_FOLD: {
        char *iterable = cpp_gen_iterable(gen, receiver_expr, expr);
        char *args;
        switch (method) {
        case FREYA_CORE_ITER_MAP:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(gen, "frt::iter_map<%s>(%s, %s)",
                              cpp_type(gen, expr->type->elem),
                              iterable, args);
        case FREYA_CORE_ITER_FILTER:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(gen, "frt::iter_filter(%s, %s)",
                              iterable, args);
        case FREYA_CORE_ITER_TAKE:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(gen, "frt::iter_take(%s, %s)",
                              iterable, args);
        case FREYA_CORE_ITER_SKIP:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(gen, "frt::iter_skip(%s, %s)",
                              iterable, args);
        case FREYA_CORE_ITER_ENUMERATE:
            return cpp_format(gen, "frt::iter_enumerate<%s>(%s)",
                              cpp_type(gen, expr->type->elem),
                              iterable);
        case FREYA_CORE_ITER_ZIP: {
            FreyaExpr *other =
                *(FreyaExpr **)freya_vec_get(&expr->args, 0);
            char *other_iter = cpp_gen_iterable(gen, other, other);
            return cpp_format(gen, "frt::iter_zip<%s>(%s, %s)",
                              cpp_type(gen, expr->type->elem),
                              iterable, other_iter);
        }
        case FREYA_CORE_ITER_COLLECT:
            return cpp_format(gen, "frt::iter_collect(%s, %s)",
                              iterable, span);
        case FREYA_CORE_ITER_COUNT:
            return cpp_format(gen, "frt::iter_count(%s, %s)",
                              iterable, span);
        case FREYA_CORE_ITER_SUM_INT:
    case FREYA_CORE_ITER_SUM_FLOAT:
            return cpp_format(gen, "frt::iter_sum(%s, %s)",
                              iterable, span);
        case FREYA_CORE_ITER_ANY:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(gen, "frt::iter_any(%s, %s, %s)",
                              iterable, args, span);
        case FREYA_CORE_ITER_ALL:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(gen, "frt::iter_all(%s, %s, %s)",
                              iterable, args, span);
        case FREYA_CORE_ITER_FIND: {
            char *temp = cpp_temp(gen, "found");
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            cpp_line(gen, "auto %s = frt::iter_find(%s, %s, %s);",
                     temp, iterable, args, span);
            return option_from_optional(gen, expr->type, temp);
        }
        case FREYA_CORE_ITER_FOR_EACH:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(gen, "frt::iter_for_each(%s, %s, %s)",
                              iterable, args, span);
        default:
            args = cpp_gen_args(gen, &expr->args, 0,
                                expr->args.count);
            return cpp_format(gen, "frt::iter_fold(%s, %s, %s)",
                              iterable, args, span);
        }
    }
    default:
        break;
    }
    {
        char *receiver = gen_operand(gen, receiver_expr);
        char *args;
        char *temp;
        switch (method) {
        case FREYA_CORE_OPTION_IS_SOME:
            return cpp_format(gen, "(%s.tag == 0)", receiver);
        case FREYA_CORE_OPTION_IS_NONE:
            return cpp_format(gen, "(%s.tag == 1)", receiver);
        case FREYA_CORE_RESULT_IS_OK:
            return cpp_format(gen, "(%s.tag == 0)", receiver);
        case FREYA_CORE_RESULT_IS_ERR:
            return cpp_format(gen, "(%s.tag == 1)", receiver);
        case FREYA_CORE_OPTION_UNWRAP_OR:
        case FREYA_CORE_RESULT_UNWRAP_OR:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(
                gen, "(%s.tag == 0 ? std::get<0>(%s.payload) : %s)",
                receiver, receiver, args);
        case FREYA_CORE_OPTION_EXPECT:
        case FREYA_CORE_RESULT_EXPECT:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            temp = cpp_temp(gen, "expected");
            cpp_line(gen, "%s %s;", cpp_type(gen, expr->type),
                     temp);
            cpp_line(gen, "if (%s.tag == 0) {", receiver);
            gen->indent++;
            cpp_line(gen, "%s = std::get<0>(%s.payload);", temp,
                     receiver);
            gen->indent--;
            cpp_line(gen, "} else {");
            gen->indent++;
            cpp_line(gen, "frt::fail(%s, frt::truncate_message(%s, "
                          "511));",
                     span, args);
            gen->indent--;
            cpp_line(gen, "}");
            return temp;
        case FREYA_CORE_OPTION_MAP: {
            FreyaType *result_type = expr->type;
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            temp = cpp_temp(gen, "mapped");
            cpp_line(gen, "%s %s;", cpp_type(gen, result_type),
                     temp);
            cpp_line(gen, "if (%s.tag == 0) {", receiver);
            gen->indent++;
            cpp_line(gen, "%s = %s;", temp,
                     cpp_enum_make(
                         gen, result_type, 0,
                         cpp_format(gen, "%s(std::get<0>(%s.payload))",
                                    args, receiver)));
            gen->indent--;
            cpp_line(gen, "} else {");
            gen->indent++;
            cpp_line(gen, "%s = %s;", temp,
                     cpp_enum_make(gen, result_type, 1, ""));
            gen->indent--;
            cpp_line(gen, "}");
            return temp;
        }
        case FREYA_CORE_RESULT_MAP: {
            FreyaType *result_type = expr->type;
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            temp = cpp_temp(gen, "mapped");
            cpp_line(gen, "%s %s;", cpp_type(gen, result_type),
                     temp);
            cpp_line(gen, "if (%s.tag == 0) {", receiver);
            gen->indent++;
            cpp_line(gen, "%s = %s;", temp,
                     cpp_enum_make(
                         gen, result_type, 0,
                         cpp_format(gen, "%s(std::get<0>(%s.payload))",
                                    args, receiver)));
            gen->indent--;
            cpp_line(gen, "} else {");
            gen->indent++;
            cpp_line(gen, "%s = %s;", temp,
                     cpp_enum_make(
                         gen, result_type, 1,
                         cpp_format(gen,
                                    "std::get<1>(%s.payload)",
                                    receiver)));
            gen->indent--;
            cpp_line(gen, "}");
            return temp;
        }
        case FREYA_CORE_OPTION_AND_THEN:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(
                gen, "(%s.tag == 0 ? %s(std::get<0>(%s.payload)) "
                     ": %s)",
                receiver, args, receiver,
                cpp_enum_make(gen, expr->type, 1, ""));
        case FREYA_CORE_RESULT_AND_THEN:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(
                gen, "(%s.tag == 0 ? %s(std::get<0>(%s.payload)) "
                     ": %s)",
                receiver, args, receiver,
                cpp_enum_make(
                    gen, expr->type, 1,
                    cpp_format(gen, "std::get<1>(%s.payload)",
                               receiver)));
        case FREYA_CORE_ARRAY_PUSH: {
            char *target = receiver;
            if (cpp_expr_is_name(gen, receiver_expr, &named_cpp, &named_cell)) {
                CppLocal *local =
                    cpp_lookup_local(gen, receiver_expr->text);
                target = local->cell
                             ? cpp_format(gen, "(*%s)", local->cpp)
                             : local->cpp;
            }
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(gen, "frt::array_push(%s, %s)",
                              target, args);
        }
        case FREYA_CORE_ARRAY_POP: {
            char *target = receiver;
            if (cpp_expr_is_name(gen, receiver_expr, &named_cpp, &named_cell)) {
                CppLocal *local =
                    cpp_lookup_local(gen, receiver_expr->text);
                target = local->cell
                             ? cpp_format(gen, "(*%s)", local->cpp)
                             : local->cpp;
            }
            temp = cpp_temp(gen, "popped");
            cpp_line(gen, "auto %s = frt::array_pop(%s);", temp,
                     target);
            return option_from_optional(gen, expr->type, temp);
        }
        case FREYA_CORE_ARRAY_INSERT:
        case FREYA_CORE_MAP_INSERT:
            if (receiver_type->kind == FREYA_TYPE_ARRAY) {
                char *target = receiver;
                if (cpp_expr_is_name(gen, receiver_expr, &named_cpp, &named_cell)) {
                    CppLocal *local =
                        cpp_lookup_local(gen, receiver_expr->text);
                    target = local->cell
                                 ? cpp_format(gen, "(*%s)",
                                              local->cpp)
                                 : local->cpp;
                }
                args = cpp_gen_args(gen, &expr->args, 0, 2);
                return cpp_format(
                    gen, "frt::array_insert(%s, %s, %s)", target,
                    args, span);
            }
            args = cpp_gen_args(gen, &expr->args, 0, 2);
            temp = cpp_temp(gen, "previous");
            cpp_line(gen, "auto %s = %s.insert(%s);", temp,
                     receiver, args);
            return option_from_optional(gen, expr->type, temp);
        case FREYA_CORE_ARRAY_REMOVE:
        case FREYA_CORE_MAP_REMOVE:
        case FREYA_CORE_SET_REMOVE:
            if (receiver_type->kind == FREYA_TYPE_ARRAY) {
                char *target = receiver;
                if (cpp_expr_is_name(gen, receiver_expr, &named_cpp, &named_cell)) {
                    CppLocal *local =
                        cpp_lookup_local(gen, receiver_expr->text);
                    target = local->cell
                                 ? cpp_format(gen, "(*%s)",
                                              local->cpp)
                                 : local->cpp;
                }
                args = cpp_gen_args(gen, &expr->args, 0, 1);
                temp = cpp_temp(gen, "removed");
                cpp_line(gen, "auto %s = frt::array_remove(%s, %s);",
                         temp, target, args);
                return option_from_optional(gen, expr->type, temp);
            }
            if (receiver_type->kind == FREYA_TYPE_MAP) {
                args = cpp_gen_args(gen, &expr->args, 0, 1);
                temp = cpp_temp(gen, "removed");
                cpp_line(gen, "auto %s = %s.remove(%s);", temp,
                         receiver, args);
                return option_from_optional(gen, expr->type, temp);
            }
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(gen, "%s.remove(%s)", receiver, args);
        case FREYA_CORE_ARRAY_SORT: {
            char *target = receiver;
            if (cpp_expr_is_name(gen, receiver_expr, &named_cpp, &named_cell)) {
                CppLocal *local =
                    cpp_lookup_local(gen, receiver_expr->text);
                target = local->cell
                             ? cpp_format(gen, "(*%s)", local->cpp)
                             : local->cpp;
            }
            if (expr->args.count == 0) {
                return cpp_format(gen, "frt::array_sort(%s)", target);
            }
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(gen, "frt::array_sort_by(%s, %s, %s)",
                              target, args, span);
        }
        case FREYA_CORE_ARRAY_REVERSE: {
            char *target = receiver;
            if (cpp_expr_is_name(gen, receiver_expr, &named_cpp, &named_cell)) {
                CppLocal *local =
                    cpp_lookup_local(gen, receiver_expr->text);
                target = local->cell
                             ? cpp_format(gen, "(*%s)", local->cpp)
                             : local->cpp;
            }
            return cpp_format(gen, "frt::array_reverse(%s)", target);
        }
        case FREYA_CORE_ARRAY_CONTAINS:
        case FREYA_CORE_STRING_CONTAINS:
        case FREYA_CORE_SET_CONTAINS:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            if (receiver_type->kind == FREYA_TYPE_ARRAY) {
                cpp_demand_eq(gen, receiver_type->elem);
                {
                    int index = cpp_type_list_index(
                        &gen->eq_types, receiver_type->elem);
                    if (index >= 0) {
                        return cpp_format(
                            gen,
                            "frt::array_contains(%s, %s, [](const "
                            "auto& a, const auto& b) { return "
                            "eq_%d(a, b, 0); })",
                            receiver, args, index);
                    }
                }
                return cpp_format(gen, "frt::array_contains(%s, %s)",
                                  receiver, args);
            }
            if (receiver_type->kind == FREYA_TYPE_STRING) {
                return cpp_format(
                    gen, "(%s.find(%s) != std::string::npos)",
                    receiver, args);
            }
            return cpp_format(gen, "%s.contains(%s)", receiver,
                              args);
        case FREYA_CORE_ARRAY_JOIN:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(gen, "frt::array_join(%s, %s)",
                              receiver, args);
        case FREYA_CORE_STRING_SPLIT:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(gen, "frt::string_split(%s, %s)",
                              receiver, args);
        case FREYA_CORE_STRING_TRIM:
            return cpp_format(gen, "frt::string_trim(%s)", receiver);
        case FREYA_CORE_STRING_STARTS_WITH:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(gen, "frt::string_starts_with(%s, %s)",
                              receiver, args);
        case FREYA_CORE_STRING_ENDS_WITH:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(gen, "frt::string_ends_with(%s, %s)",
                              receiver, args);
        case FREYA_CORE_STRING_REPLACE:
            args = cpp_gen_args(gen, &expr->args, 0, 2);
            return cpp_format(gen, "frt::string_replace(%s, %s)",
                              receiver, args);
        case FREYA_CORE_STRING_UPPER:
            return cpp_format(gen, "frt::string_upper(%s)",
                              receiver);
        case FREYA_CORE_STRING_LOWER:
            return cpp_format(gen, "frt::string_lower(%s)",
                              receiver);
        case FREYA_CORE_STRING_PARSE_INT:
        case FREYA_CORE_STRING_PARSE_FLOAT:
        case FREYA_CORE_STRING_PARSE_I32:
        case FREYA_CORE_STRING_PARSE_U32:
        case FREYA_CORE_STRING_PARSE_U64:
        case FREYA_CORE_STRING_PARSE_F32: {
            const char *fn =
                method == FREYA_CORE_STRING_PARSE_FLOAT ? "frt::parse_float"
                : method == FREYA_CORE_STRING_PARSE_F32 ? "frt::parse_float"
                                                 : "frt::parse_int";
            temp = cpp_temp(gen, "parsed");
            cpp_line(gen, "auto %s = %s<%s>(%s);", temp, fn,
                     cpp_type(gen, *(FreyaType **)freya_vec_get(
                              &expr->type->type_args, 0)),
                     receiver);
            return cpp_format(
                gen, "(%s.ok ? %s : %s)", temp,
                cpp_enum_make(gen, expr->type, 0,
                              cpp_format(gen, "%s.value", temp)),
                cpp_enum_make(gen, expr->type, 1,
                              cpp_format(gen, "std::string(%s)",
                                         method == FREYA_CORE_STRING_PARSE_FLOAT ||
                                                 method == FREYA_CORE_STRING_PARSE_F32
                                             ? "\"invalid float\""
                                             : "\"invalid int\"")));
        }
        case FREYA_CORE_WRAPPING_ADD:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(gen, "%s(%s + %s)",
                              cpp_type(gen, receiver_type),
                              receiver, args);
        case FREYA_CORE_WRAPPING_SUB:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(gen, "%s(%s - %s)",
                              cpp_type(gen, receiver_type),
                              receiver, args);
        case FREYA_CORE_WRAPPING_MUL:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(gen, "%s(%s * %s)",
                              cpp_type(gen, receiver_type),
                              receiver, args);
        case FREYA_CORE_STRING_BYTE_LEN:
            return cpp_format(gen, "std::int64_t(%s.size())",
                              receiver);
        case FREYA_CORE_STRING_BYTES:
            return cpp_format(gen, "frt::string_bytes(%s)",
                              receiver);
        case FREYA_CORE_STRING_BYTE_AT:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(gen, "frt::string_byte_at(%s, %s, %s)",
                              receiver, args, span);
        case FREYA_CORE_STRING_CHARS:
            return cpp_format(gen, "frt::string_chars(%s)",
                              receiver);
        case FREYA_CORE_MAP_GET:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            temp = cpp_temp(gen, "got");
            cpp_line(gen, "auto %s = %s.get(%s);", temp, receiver,
                     args);
            return option_from_optional(gen, expr->type, temp);
        case FREYA_CORE_MAP_CONTAINS:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(gen, "%s.contains(%s)", receiver,
                              args);
        case FREYA_CORE_MAP_KEYS:
            return cpp_format(gen, "%s.keys()", receiver);
        case FREYA_CORE_MAP_VALUES:
            return cpp_format(gen, "%s.values()", receiver);
        case FREYA_CORE_MAP_ENTRIES:
            return cpp_format(gen, "%s.entries()", receiver);
        case FREYA_CORE_SET_ADD:
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            return cpp_format(gen, "%s.add(%s)", receiver, args);
        case FREYA_CORE_SET_ELEMENTS:
            return cpp_format(gen, "%s.elements()", receiver);
        case FREYA_CORE_COLLECTION_IS_EMPTY:
            return cpp_format(gen, "%s.is_empty()", receiver);
        case FREYA_CORE_COLLECTION_CLEAR:
            return cpp_format(gen, "%s.clear()", receiver);
        case FREYA_CORE_TASK_CANCEL:
            return cpp_format(gen, "%s.cancel()", receiver);
        case FREYA_CORE_TASK_IS_DONE:
        case FREYA_CORE_FUTURE_IS_DONE:
            return cpp_format(gen, "%s.is_done()", receiver);
        case FREYA_CORE_CHANNEL_SEND: {
            FreyaType *message_type =
                (*(FreyaExpr **)freya_vec_get(&expr->args, 0))->type;
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            cpp_demand_deepcopy(gen, message_type);
            {
                int index = cpp_type_list_index(
                    &gen->deepcopy_types, message_type);
                char *ctx = cpp_temp(gen, "copy_ctx");
                cpp_line(gen, "frt::DeepCopy %s;", ctx);
                return cpp_format(
                    gen, "%s.send(copy_%d(%s, %s, %s))", receiver,
                    index, args, ctx, span);
            }
        }
        case FREYA_CORE_CHANNEL_RECV:
            temp = cpp_temp(gen, "received");
            cpp_line(gen, "auto %s = %s.recv();", temp, receiver);
            return option_from_optional(gen, expr->type, temp);
        case FREYA_CORE_CHANNEL_TRY_RECV:
            temp = cpp_temp(gen, "received");
            cpp_line(gen, "auto %s = %s.try_recv();", temp,
                     receiver);
            return option_from_optional(gen, expr->type, temp);
        case FREYA_CORE_CHANNEL_CLOSE:
            return cpp_format(gen, "%s.close()", receiver);
        case FREYA_CORE_CHANNEL_IS_CLOSED:
            return cpp_format(gen, "%s.is_closed()", receiver);
        case FREYA_CORE_JOIN_HANDLE_JOIN: {
            FreyaType *value_type = *(FreyaType **)freya_vec_get(
                &expr->type->type_args, 0);
            temp = cpp_temp(gen, "joined");
            cpp_line(gen, "auto %s = frt::join_thread(%s);", temp,
                     receiver);
            cpp_demand_deepcopy(gen, value_type);
            {
                int index = cpp_type_list_index(
                    &gen->deepcopy_types, value_type);
                char *join_ctx = cpp_temp(gen, "copy_ctx");
                cpp_line(gen, "frt::DeepCopy %s;", join_ctx);
                return cpp_format(
                    gen, "(%s.ok ? %s : %s)", temp,
                    cpp_enum_make(
                        gen, expr->type, 0,
                        cpp_format(gen,
                                   "copy_%d(%s.value, %s, %s)",
                                   index, temp, join_ctx, span)),
                    cpp_enum_make(
                        gen, expr->type, 1,
                        cpp_format(gen, "%s.error", temp)));
            }
        }
        case FREYA_CORE_CALLBACK_RELEASE:
            return cpp_format(gen, "%s.release()", receiver);
        case FREYA_CORE_CALLBACK_IS_RELEASED:
            return cpp_format(gen, "%s.is_released()", receiver);
        case FREYA_CORE_CALLBACK_PTR:
            return cpp_format(gen, "%s.ptr(%s)", receiver, span);
        default:
            cpp_error(gen, expr->span,
                      "C++ code generation does not support this "
                      "core method");
            return freya_arena_strdup(gen->arena, "0");
        }
    }
}

/* Builtin lowering, dispatched by name through one table.
   Simple builtins are a format over the generated arguments
   (and span); the rest name a handler below. is_builtin_name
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

static char *gen_builtin(Codegen *gen, FreyaExpr *expr,
                         const char *name) {
    char *span = cpp_span(gen, expr->span);
    char *args;
    const BuiltinSpec *spec = builtin_spec(name);
    FreyaExpr *first = expr->args.count > 0
                           ? *(FreyaExpr **)freya_vec_get(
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
        char *condition = gen_operand(gen, first);
        char *message = NULL;
        if (expr->args.count > 1) {
            message = gen_operand(
                gen, *(FreyaExpr **)freya_vec_get(&expr->args, 1));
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
        FreyaExpr *second =
            *(FreyaExpr **)freya_vec_get(&expr->args, 1);
        char *actual = gen_operand(gen, first);
        char *expected = gen_operand(gen, second);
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
            message = gen_operand(
                gen, *(FreyaExpr **)freya_vec_get(&expr->args, 2));
        }
        cpp_line(gen, "bool %s = eq_%d(%s, %s, 0);", temp, eq_index,
                 actual, expected);
        cpp_line(gen, "if (%s%s) {", temp,
                 strcmp(name, "assert_eq") == 0 ? " == false"
                                                 : " == true");
        gen->indent++;
        cpp_line(gen, "frt::Display actual_display;");
        cpp_line(gen, "display_%d(actual_display, %s, 0);",
                 display_index, actual);
        if (strcmp(name, "assert_eq") == 0) {
            cpp_line(gen, "frt::Display expected_display;");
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
        gen->indent--;
        cpp_line(gen, "}");
        return freya_arena_strdup(gen->arena, "frt::Unit{}");
    }
    return NULL;
}

static int is_builtin_name(const char *name) {
    return builtin_spec(name) != NULL;
}

static char *gen_std_call(Codegen *gen, FreyaExpr *expr) {
    char *span = cpp_span(gen, expr->span);
    char *args;
    char *temp;
    switch (expr->std_id) {
    case FREYA_STD_READ_FILE:
    case FREYA_STD_READ_TEXT_FILE:
    case FREYA_STD_WRITE_FILE:
    case FREYA_STD_WRITE_TEXT_FILE: {
        const char *fn =
            expr->std_id == FREYA_STD_READ_FILE ? "frt::read_file"
            : expr->std_id == FREYA_STD_READ_TEXT_FILE
                ? "frt::read_text_file"
            : expr->std_id == FREYA_STD_WRITE_FILE
                ? "frt::write_file"
                : "frt::write_text_file";
        args = cpp_gen_args(gen, &expr->args, 0, expr->args.count);
        temp = cpp_temp(gen, "io");
        cpp_line(gen, "auto %s = %s(%s);", temp, fn, args);
        return result_from_io(gen, expr->type, temp);
    }
    case FREYA_STD_READ_LINE:
        temp = cpp_temp(gen, "line");
        cpp_line(gen, "auto %s = frt::read_line(%s);", temp, span);
        return option_from_optional(gen, expr->type, temp);
    case FREYA_STD_ARGS:
        return cpp_format(gen, "frt::std_args(%s)", span);
    case FREYA_STD_ENV:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        temp = cpp_temp(gen, "env_value");
        cpp_line(gen, "auto %s = frt::std_env(%s, %s);", temp,
                 args, span);
        return option_from_optional(gen, expr->type, temp);
    case FREYA_STD_ENV_SET:
        args = cpp_gen_args(gen, &expr->args, 0, 2);
        return cpp_format(gen, "frt::std_env_set(%s)", args);
    case FREYA_STD_TIME_NOW:
        return freya_arena_strdup(gen->arena, "frt::time_now()");
    case FREYA_STD_SLEEP_MS:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::sleep_ms(%s, %s)", args, span);
    case FREYA_STD_RANDOM_SEED:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::random_seed(%s)", args);
    case FREYA_STD_RANDOM_INT:
        args = cpp_gen_args(gen, &expr->args, 0, 2);
        return cpp_format(gen, "frt::random_int(%s, %s)", args,
                          span);
    case FREYA_STD_EXIT:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::exit_program(%s)", args);
    case FREYA_STD_STRING_FROM_BYTES:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        temp = cpp_temp(gen, "decoded");
        cpp_line(gen, "auto %s = frt::string_from_bytes(%s);", temp,
                 args);
        return result_from_io(gen, expr->type, temp);
    case FREYA_STD_STRING_REVERSE:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::string_reverse(%s)", args);
    case FREYA_STD_STRING_COUNT:
        args = cpp_gen_args(gen, &expr->args, 0, 2);
        return cpp_format(gen, "frt::string_count(%s)", args);
    case FREYA_STD_JSON_PARSE:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        temp = cpp_temp(gen, "parsed_json");
        cpp_line(gen, "auto %s = frt::json_parse(%s);", temp, args);
        return cpp_format(
            gen, "(%s.ok ? %s : %s)", temp,
            cpp_enum_make(gen, expr->type, 0,
                          cpp_format(gen, "json_to_value(%s.value)",
                                     temp)),
            cpp_enum_make(gen, expr->type, 1,
                          cpp_format(gen, "%s.error", temp)));
    case FREYA_STD_JSON_STRINGIFY:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(
            gen, "frt::json_stringify(value_to_json(%s, 0, %s), %s)",
            args, span, span);
    case FREYA_STD_REFLECT_TYPE_NAMES:
        return freya_arena_strdup(gen->arena,
                                  "reflect_type_names()");
    case FREYA_STD_REFLECT_TYPE_INFO:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "json_to_value(reflect_type_info(%s))",
                          args);
    case FREYA_STD_REFLECT_TYPE_NAME: {
        FreyaExpr *value =
            *(FreyaExpr **)freya_vec_get(&expr->args, 0);
        char *operand = gen_operand(gen, value);
        if (value->type->kind == FREYA_TYPE_DYN) {
            return cpp_format(gen,
                              "std::string(%s.concrete_name)",
                              operand);
        }
        {
            char buffer[512];
            freya_type_name(value->type, buffer,
                                    sizeof buffer);
            return cpp_format(gen, "(%s, std::string(%s))", operand,
                              cpp_escape_string(gen, buffer,
                                                strlen(buffer)));
        }
    }
    case FREYA_STD_REFLECT_GET_FIELD: {
        FreyaExpr *value =
            *(FreyaExpr **)freya_vec_get(&expr->args, 0);
        char *operand = gen_operand(gen, value);
        char *field = gen_operand(
            gen, *(FreyaExpr **)freya_vec_get(&expr->args, 1));
        int index;
        cpp_demand_getfield(gen, value->type);
        index = cpp_type_list_index(&gen->getfield_types,
                                    value->type);
        temp = cpp_temp(gen, "field_outcome");
        cpp_line(gen, "auto %s = getfield_%d(%s, %s);", temp, index,
                 operand, field);
        return cpp_format(
            gen, "(%s.ok ? %s : %s)", temp,
            cpp_enum_make(gen, expr->type, 0,
                          cpp_format(gen, "json_to_value(%s.value)",
                                     temp)),
            cpp_enum_make(gen, expr->type, 1,
                          cpp_format(gen, "%s.error", temp)));
    }
    case FREYA_STD_REFLECT_CALL_DYN: {
        FreyaExpr *value =
            *(FreyaExpr **)freya_vec_get(&expr->args, 0);
        char *operand = gen_operand(gen, value);
        char *method = gen_operand(
            gen, *(FreyaExpr **)freya_vec_get(&expr->args, 1));
        char *call_args = gen_operand(
            gen, *(FreyaExpr **)freya_vec_get(&expr->args, 2));
        int index;
        cpp_demand_calldyn(gen, value->type);
        index = cpp_type_list_index(&gen->calldyn_types,
                                    value->type);
        temp = cpp_temp(gen, "call_outcome");
        cpp_line(gen, "auto %s = calldyn_%d(%s, %s, %s, %s);",
                 temp, index, operand, method, call_args, span);
        return cpp_format(
            gen, "(%s.ok ? %s : %s)", temp,
            cpp_enum_make(gen, expr->type, 0,
                          cpp_format(gen, "json_to_value(%s.value)",
                                     temp)),
            cpp_enum_make(gen, expr->type, 1,
                          cpp_format(gen, "%s.error", temp)));
    }
    case FREYA_STD_REFLECT_TO_JSON: {
        FreyaExpr *value =
            *(FreyaExpr **)freya_vec_get(&expr->args, 0);
        char *operand = gen_operand(gen, value);
        int index;
        cpp_demand_tojson(gen, value->type);
        index = cpp_type_list_index(&gen->tojson_types, value->type);
        temp = cpp_temp(gen, "json_outcome");
        cpp_line(gen, "auto %s = tojson_%d(%s, 0);", temp, index,
                 operand);
        return cpp_format(
            gen, "(%s.ok ? %s : %s)", temp,
            cpp_enum_make(gen, expr->type, 0,
                          cpp_format(gen, "json_to_value(%s.value)",
                                     temp)),
            cpp_enum_make(gen, expr->type, 1,
                          cpp_format(gen, "%s.error", temp)));
    }
    case FREYA_STD_REFLECT_FROM_JSON: {
        FreyaExpr *value =
            *(FreyaExpr **)freya_vec_get(&expr->args, 0);
        char *operand = gen_operand(gen, value);
        int index;
        char *out_temp = cpp_temp(gen, "from_value");
        char *error_temp = cpp_temp(gen, "from_error");
        char *ok_temp = cpp_temp(gen, "from_ok");
        cpp_demand_fromjson(gen, expr->reflect_type);
        index = cpp_type_list_index(&gen->fromjson_types,
                                    expr->reflect_type);
        cpp_line(gen, "%s %s{};",
                 cpp_storage_type(gen, expr->reflect_type), out_temp);
        cpp_line(gen, "std::string %s;", error_temp);
        cpp_line(gen, "bool %s = fromjson_%d(value_to_json(%s, 0, "
                      "%s), %s, 0, %s);",
                 ok_temp, index, operand, span, out_temp,
                 error_temp);
        return cpp_format(
            gen, "(%s ? %s : %s)", ok_temp,
            cpp_enum_make(gen, expr->type, 0, out_temp),
            cpp_enum_make(gen, expr->type, 1, error_temp));
    }
    case FREYA_STD_ASYNC_SLEEP:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::async_sleep(%s, %s)", args,
                          span);
    case FREYA_STD_ASYNC_YIELD:
        return cpp_format(gen, "frt::YieldAwaiter{%s}", span);
    case FREYA_STD_SPAWN:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::spawn_task(%s)", args);
    case FREYA_STD_BLOCK_ON:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::block_on(%s, %s)", args, span);
    case FREYA_STD_CHANNEL:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::make_channel<%s>(%s, %s)",
                          cpp_type(gen, expr->type->elem), args,
                          span);
    case FREYA_STD_THREAD_SPAWN: {
        FreyaExpr *closure =
            *(FreyaExpr **)freya_vec_get(&expr->args, 0);
        char *operand;
        if (closure->kind == FREYA_EXPR_LAMBDA) {
            /* Captures deep-copy into the worker at spawn. */
            int index = cpp_find_function(gen,
                                          closure->resolved_name);
            FreyaFunction *function = cpp_function_at(gen, index);
            CppBuf captures;
            CppBuf call_args;
            size_t i;
            cpp_buf_init(&captures);
            cpp_buf_init(&call_args);
            for (i = 0; i < closure->captures.count; i++) {
                FreyaCapture *capture = (FreyaCapture *)freya_vec_get(
                    &closure->captures, i);
                CppLocal *local =
                    cpp_lookup_local(gen, capture->name);
                char *ctx = cpp_temp(gen, "copy_ctx");
                int copy_index;
                cpp_demand_deepcopy(gen, capture->type);
                copy_index = cpp_type_list_index(
                    &gen->deepcopy_types, capture->type);
                cpp_line(gen, "frt::DeepCopy %s;", ctx);
                if (i > 0) cpp_buf_puts(&captures, ", ");
                if (capture->mutable) {
                    cpp_buf_printf(
                        &captures,
                        "capture_%zu = std::make_shared<%s>("
                        "copy_%d(*%s, %s, %s))",
                        i, cpp_type(gen, capture->type), copy_index,
                        local->cpp, ctx, span);
                    cpp_buf_printf(&call_args, "%scapture_%zu",
                                   i > 0 ? ", " : "", i);
                } else {
                    cpp_buf_printf(
                        &captures,
                        "capture_%zu = copy_%d(%s%s, %s, %s)", i,
                        copy_index, local->cell ? "*" : "",
                        local->cpp, ctx, span);
                    cpp_buf_printf(&call_args, "%scapture_%zu",
                                   i > 0 ? ", " : "", i);
                }
            }
            (void)function;
            operand = cpp_format(
                gen,
                "std::function<%s()>{[%s]() -> %s { %sfn_%d(%s); }}",
                cpp_type(gen, expr->type->elem), captures.data,
                cpp_type(gen, expr->type->elem),
                expr->type->elem->kind == FREYA_TYPE_VOID
                    ? ""
                    : "return ",
                index, call_args.data);
            cpp_buf_free(&captures);
            cpp_buf_free(&call_args);
        } else {
            operand = gen_operand(gen, closure);
        }
        return cpp_format(gen, "frt::thread_spawn<%s>(%s)",
                          cpp_type(gen, expr->type->elem), operand);
    }
    case FREYA_STD_ASYNC_RECV:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(
            gen,
            "frt::map_future(%s.async_recv(), [](auto received) "
            "{ return %s; }, %s)",
            args,
            option_from_optional(gen, expr->type->elem, "received"),
            span);
    case FREYA_STD_ASYNC_SEND: {
        FreyaExpr *channel =
            *(FreyaExpr **)freya_vec_get(&expr->args, 0);
        FreyaExpr *message =
            *(FreyaExpr **)freya_vec_get(&expr->args, 1);
        char *channel_value = gen_operand(gen, channel);
        char *message_value = gen_operand(gen, message);
        char *ctx = cpp_temp(gen, "copy_ctx");
        int index;
        cpp_demand_deepcopy(gen, message->type);
        index = cpp_type_list_index(&gen->deepcopy_types,
                                    message->type);
        cpp_line(gen, "frt::DeepCopy %s;", ctx);
        return cpp_format(gen, "%s.async_send(copy_%d(%s, %s, %s))",
                          channel_value, index, message_value, ctx,
                          span);
    }
    case FREYA_STD_ASYNC_READ_FILE:
    case FREYA_STD_ASYNC_WRITE_FILE: {
        const char *fn = expr->std_id == FREYA_STD_ASYNC_READ_FILE
                             ? "frt::async_read_file"
                             : "frt::async_write_file";
        args = cpp_gen_args(gen, &expr->args, 0, expr->args.count);
        temp = cpp_temp(gen, "async_io");
        cpp_line(gen, "auto %s = %s(%s);", temp, fn, args);
        return cpp_format(
            gen,
            "frt::map_future(%s, [](auto io) { return %s; }, %s)",
            temp, result_from_io(gen, expr->type->elem, "io"),
            span);
    }
    case FREYA_STD_FFI_NULL:
        return freya_arena_strdup(gen->arena, "nullptr");
    case FREYA_STD_FFI_ALLOC:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::ffi_alloc(%s, %s)", args,
                          span);
    case FREYA_STD_FFI_FREE:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::ffi_free(%s)", args);
    case FREYA_STD_FFI_PTR_ADD:
        args = cpp_gen_args(gen, &expr->args, 0, 2);
        return cpp_format(gen, "frt::ffi_ptr_add(%s, %s)", args,
                          span);
    case FREYA_STD_FFI_READ_INT:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::ffi_read_int(%s, %s)", args,
                          span);
    case FREYA_STD_FFI_WRITE_INT:
        args = cpp_gen_args(gen, &expr->args, 0, 2);
        return cpp_format(gen, "frt::ffi_write_int(%s, %s)", args,
                          span);
    case FREYA_STD_FFI_READ_FLOAT:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::ffi_read_float(%s, %s)", args,
                          span);
    case FREYA_STD_FFI_WRITE_FLOAT:
        args = cpp_gen_args(gen, &expr->args, 0, 2);
        return cpp_format(gen, "frt::ffi_write_float(%s, %s)",
                          args, span);
    case FREYA_STD_FFI_READ_BYTE:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::ffi_read_byte(%s, %s)", args,
                          span);
    case FREYA_STD_FFI_WRITE_BYTE:
        args = cpp_gen_args(gen, &expr->args, 0, 2);
        return cpp_format(gen, "frt::ffi_write_byte(%s, %s)",
                          args, span);
    case FREYA_STD_FFI_IS_NULL:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "(%s == nullptr)", args);
    case FREYA_STD_FFI_CALLBACK: {
        FreyaExpr *closure =
            *(FreyaExpr **)freya_vec_get(&expr->args, 0);
        char *operand = gen_operand(gen, closure);
        int index;
        cpp_demand_callback(gen, closure->type);
        index = cpp_type_list_index(&gen->callback_types,
                                    closure->type);
        return cpp_format(gen, "callback_%d::make(%s, %s)", index,
                          operand, span);
    }
    case FREYA_STD_FS_EXISTS:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::fs_exists(%s)", args);
    case FREYA_STD_FS_REMOVE:
    case FREYA_STD_FS_MKDIR: {
        const char *fn = expr->std_id == FREYA_STD_FS_REMOVE
                             ? "frt::fs_remove"
                             : "frt::fs_mkdir";
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        temp = cpp_temp(gen, "fs_outcome");
        cpp_line(gen, "auto %s = %s(%s);", temp, fn, args);
        return result_from_io(gen, expr->type, temp);
    }
    case FREYA_STD_FS_READ_DIR:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        temp = cpp_temp(gen, "dir_outcome");
        cpp_line(gen, "auto %s = frt::fs_read_dir(%s);", temp,
                 args);
        return result_from_io(gen, expr->type, temp);
    case FREYA_STD_PROCESS_RUN:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        temp = cpp_temp(gen, "process_outcome");
        cpp_line(gen, "auto %s = frt::process_run(%s);", temp,
                 args);
        return result_from_io(gen, expr->type, temp);
    case FREYA_STD_RANDOM_BYTES:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::random_bytes_hex(%s, %s)",
                          args, span);
    default:
        cpp_error(gen, expr->span,
                  "C++ code generation does not support this "
                  "standard library primitive");
        return freya_arena_strdup(gen->arena, "frt::Unit{}");
    }
}

static char *gen_method_call(Codegen *gen, FreyaExpr *expr) {
    FreyaExpr *receiver_expr = expr->left;
    char *span = cpp_span(gen, expr->span);
    char *named_cpp = NULL;
    int named_cell = 0;
    if (expr->core_method >= 0) {
        return gen_core_method(gen, expr);
    }
    if (receiver_expr->type->kind == FREYA_TYPE_DYN) {
        char *receiver = gen_operand(gen, receiver_expr);
        char *args = cpp_gen_args(gen, &expr->args, 0,
                                  expr->args.count);
        return cpp_format(gen, "%s.vt->m_%zu(%s.obj.get(), %s.aux%s%s)",
                          receiver, expr->variant_index, receiver,
                          receiver, expr->args.count > 0 ? ", " : "",
                          args);
    }
    if (expr->resolved_name != NULL &&
        !type_is_user(receiver_expr->type) &&
        receiver_expr->type->kind != FREYA_TYPE_DYN) {
        /* Primitive trait methods lower to the operator itself. */
        const char *method = expr->text;
        char *receiver = gen_operand(gen, receiver_expr);
        if (strcmp(method, "neg") == 0) {
            return cpp_gen_unary(gen, FREYA_OP_NEG,
                                 receiver_expr->type, receiver,
                                 expr->span, NULL);
        }
        {
            char *arg = gen_operand(
                gen, *(FreyaExpr **)freya_vec_get(&expr->args, 0));
            FreyaExpr *arg_expr =
                *(FreyaExpr **)freya_vec_get(&expr->args, 0);
            if (strcmp(method, "cmp") == 0) {
                return cpp_format(
                    gen, "(%s < %s ? std::int64_t(-1) : %s > %s ? "
                         "std::int64_t(1) : std::int64_t(0))",
                    receiver, arg, receiver, arg);
            }
            {
                static const struct {
                    const char *method;
                    FreyaOp op;
                } trait_ops[] = {
                    {"add", FREYA_OP_ADD}, {"sub", FREYA_OP_SUB},
                    {"mul", FREYA_OP_MUL}, {"div", FREYA_OP_DIV},
                    {"mod", FREYA_OP_MOD},
                };
                FreyaOp op = FREYA_OP_EQ;
                size_t i;
                for (i = 0;
                     i < sizeof trait_ops / sizeof trait_ops[0];
                     i++) {
                    if (strcmp(method, trait_ops[i].method) == 0) {
                        op = trait_ops[i].op;
                        break;
                    }
                }
                return cpp_gen_binary(gen, op, receiver_expr->type,
                                      arg_expr->type, receiver, arg,
                                      expr->span, NULL);
            }
        }
    }
    if (expr->resolved_name == NULL) {
        /* Function-typed field call. */
        char *receiver = gen_operand(gen, receiver_expr);
        char *field = cpp_format(gen, "%s.f_%s", receiver,
                                 expr->text);
        char *args = cpp_gen_args(gen, &expr->args, 0,
                                  expr->args.count);
        return cpp_format(gen, "%s(%s)", field, args);
    }
    {
        int index = cpp_find_function(gen, expr->resolved_name);
        FreyaFunction *function = cpp_function_at(gen, index);
        char *self_temp = cpp_temp(gen, "self");
        char *receiver = cpp_gen_expr(gen, receiver_expr);
        char *args;
        cpp_line(gen, "auto %s = %s;", self_temp, receiver);
        args = cpp_gen_args(gen, &expr->args, 0, expr->args.count);
        if (expr->type->kind == FREYA_TYPE_VOID) {
            cpp_line(gen, "frt::check_call_depth(%s);", span);
            cpp_line(gen, "fn_%d(%s%s%s);", index, self_temp,
                     expr->args.count > 0 ? ", " : "", args);
        } else {
            char *result = cpp_temp(gen, "method_result");
            cpp_line(gen, "frt::check_call_depth(%s);", span);
            cpp_line(gen, "auto %s = fn_%d(%s%s%s);", result, index,
                     self_temp, expr->args.count > 0 ? ", " : "",
                     args);
            if (cpp_expr_is_name(gen, receiver_expr, &named_cpp, &named_cell) &&
                function->is_method && !function->is_async &&
                !function->is_generator) {
                CppLocal *local =
                    cpp_lookup_local(gen, receiver_expr->text);
                if (local != NULL) {
                    cpp_line(gen, "%s%s = %s;",
                             local->cell ? "*" : "", local->cpp,
                             self_temp);
                }
            }
            (void)span;
            return result;
        }
        if (cpp_expr_is_name(gen, receiver_expr, &named_cpp, &named_cell) && function->is_method &&
            !function->is_async && !function->is_generator) {
            CppLocal *local =
                cpp_lookup_local(gen, receiver_expr->text);
            if (local != NULL) {
                cpp_line(gen, "%s%s = %s;", local->cell ? "*" : "",
                         local->cpp, self_temp);
            }
        }
        return freya_arena_strdup(gen->arena, "frt::Unit{}");
    }
}

static char *gen_call(Codegen *gen, FreyaExpr *expr) {
    char *span = cpp_span(gen, expr->span);
    if (expr->std_id != FREYA_STD_NONE) {
        return gen_std_call(gen, expr);
    }
    if (expr->left->kind == FREYA_EXPR_NAME &&
        is_builtin_name(expr->left->text) &&
        cpp_find_function(gen, expr->left->text) < 0) {
        char *result = gen_builtin(gen, expr, expr->left->text);
        if (result != NULL) return result;
    }
    if (expr->left->kind == FREYA_EXPR_NAME) {
        int index = cpp_find_function(gen, expr->left->text);
        if (index >= 0) {
            FreyaFunction *function = cpp_function_at(gen, index);
            CppBuf args;
            size_t i;
            char *result;
            cpp_buf_init(&args);
            if (function->is_extern && function->is_extern_variadic) {
                size_t named = function->params.count;
                for (i = 0; i < expr->args.count; i++) {
                    FreyaExpr *arg = *(FreyaExpr **)freya_vec_get(
                        &expr->args, i);
                    char *value = gen_operand(gen, arg);
                    if (i > 0) cpp_buf_puts(&args, ", ");
                    if (i < named) {
                        cpp_buf_puts(&args, value);
                    } else if (arg->type->kind ==
                               FREYA_TYPE_STRING) {
                        cpp_buf_printf(
                            &args, "frt::ffi_cstring(%s, %s)", value,
                            cpp_span(gen, expr->span));
                    } else if (arg->type->kind == FREYA_TYPE_F32) {
                        cpp_buf_printf(&args, "double(%s)", value);
                    } else if (arg->type->kind == FREYA_TYPE_I32 ||
                               arg->type->kind == FREYA_TYPE_U32 ||
                               arg->type->kind == FREYA_TYPE_BOOL ||
                               arg->type->kind == FREYA_TYPE_CHAR) {
                        cpp_buf_printf(&args,
                                       "std::int64_t(%s)", value);
                    } else {
                        cpp_buf_puts(&args, value);
                    }
                }
            } else if (expr->pack_variadic) {
                size_t fixed = expr->args.count -
                               expr->variadic_count;
                FreyaParam *variadic = (FreyaParam *)freya_vec_get(
                    &function->params, function->params.count - 1);
                for (i = 0; i < fixed; i++) {
                    if (i > 0) cpp_buf_puts(&args, ", ");
                    cpp_buf_puts(&args,
                                 gen_operand(
                                     gen, *(FreyaExpr **)
                                              freya_vec_get(
                                                  &expr->args, i)));
                }
                if (fixed > 0) cpp_buf_puts(&args, ", ");
                cpp_buf_printf(&args, "frt::Array<%s>{",
                               cpp_type(gen, variadic->type));
                for (i = 0; i < expr->variadic_count; i++) {
                    if (i > 0) cpp_buf_puts(&args, ", ");
                    cpp_buf_puts(
                        &args,
                        gen_operand(gen, *(FreyaExpr **)freya_vec_get(
                                             &expr->args,
                                             fixed + i)));
                }
                cpp_buf_puts(&args, "}");
            } else {
                char *plain = cpp_gen_args(gen, &expr->args, 0,
                                           expr->args.count);
                cpp_buf_puts(&args, plain);
            }
            result = cpp_format(
                gen, "(frt::check_call_depth(%s), fn_%d(%s))",
                cpp_span(gen, expr->span), index, args.data);
            cpp_buf_free(&args);
            return result;
        }
    }
    {
        char *callee = gen_operand(gen, expr->left);
        char *args = cpp_gen_args(gen, &expr->args, 0,
                                  expr->args.count);
        return cpp_format(
            gen, "(frt::check_call_depth(%s), %s(%s))", span,
            callee, args);
    }
}

char *cpp_gen_expr(Codegen *gen, FreyaExpr *expr) {
    char *span = cpp_span(gen, expr->span);
    size_t i;
    switch (expr->kind) {
    case FREYA_EXPR_INT:
        return int_literal(gen, expr);
    case FREYA_EXPR_FLOAT:
        return float_literal(gen, expr->float_value,
                             expr->literal_kind == FREYA_TYPE_F32);
    case FREYA_EXPR_BOOL:
        return freya_arena_strdup(gen->arena,
                                  expr->bool_value ? "true"
                                                   : "false");
    case FREYA_EXPR_STRING:
        return cpp_format(
            gen, "std::string(%s, %zu)",
            cpp_escape_string(gen, expr->text, expr->text_length),
            expr->text_length);
    case FREYA_EXPR_NAME: {
        CppLocal *local = cpp_lookup_local(gen, expr->text);
        const FreyaConstDecl *constant;
        if (local != NULL) {
            return local->cell
                       ? cpp_format(gen, "(*%s)", local->cpp)
                       : local->cpp;
        }
        constant = cpp_find_constant(
            gen, expr->resolved_name != NULL ? expr->resolved_name
                                             : expr->text);
        if (constant != NULL) {
            return cpp_gen_expr(gen, constant->value);
        }
        cpp_error(gen, expr->span,
                  "C++ code generation does not support the "
                  "unknown name '%s'",
                  expr->text);
        return freya_arena_strdup(gen->arena, "0");
    }
    case FREYA_EXPR_FIELD: {
        char *receiver = cpp_gen_expr(gen, expr->left);
        if (expr->left->type->kind == FREYA_TYPE_TUPLE) {
            return cpp_format(gen, "std::get<%zu>(%s)",
                              expr->variant_index, receiver);
        }
        return cpp_format(gen, "%s.f_%s", receiver, expr->text);
    }
    case FREYA_EXPR_INDEX: {
        char *receiver = gen_operand(gen, expr->left);
        char *index = gen_operand(gen, expr->right);
        switch (expr->left->type->kind) {
        case FREYA_TYPE_ARRAY:
            return cpp_format(gen, "frt::array_index(%s, %s, %s)",
                              receiver, index, span);
        case FREYA_TYPE_STRING:
            return cpp_format(gen, "frt::string_index(%s, %s, %s)",
                              receiver, index, span);
        case FREYA_TYPE_MAP:
            return cpp_format(gen, "%s.index_or_fail(%s, %s)",
                              receiver, index, span);
        default:
            cpp_error(gen, expr->span,
                      "C++ code generation does not support "
                      "indexing this value");
            return freya_arena_strdup(gen->arena, "0");
        }
    }
    case FREYA_EXPR_SLICE: {
        char *receiver = gen_operand(gen, expr->left);
        char *lo = expr->has_start
                       ? gen_operand(gen, *(FreyaExpr **)
                                              freya_vec_get(
                                                  &expr->args, 0))
                       : "std::int64_t(0)";
        char *hi;
        if (expr->has_end) {
            hi = gen_operand(gen, expr->right);
        } else if (expr->left->type->kind == FREYA_TYPE_STRING) {
            hi = cpp_format(gen, "frt::string_len(%s)", receiver);
        } else {
            hi = cpp_format(gen, "std::int64_t(%s.items->size())",
                            receiver);
        }
        if (expr->left->type->kind == FREYA_TYPE_STRING) {
            return cpp_format(gen, "frt::string_slice(%s, %s, %s, %s)",
                              receiver, lo, hi, span);
        }
        return cpp_format(gen, "frt::array_slice(%s, %s, %s, %s)",
                          receiver, lo, hi, span);
    }
    case FREYA_EXPR_RANGE: {
        char *lo = gen_operand(gen, expr->left);
        char *hi = gen_operand(gen, expr->right);
        return cpp_format(gen, "frt::Range{%s, %s, %s}", lo, hi,
                          expr->inclusive ? "true" : "false");
    }
    case FREYA_EXPR_TUPLE: {
        char *args = cpp_gen_args(gen, &expr->args, 0,
                                  expr->args.count);
        return cpp_format(gen, "%s{%s}", cpp_type(gen, expr->type),
                          args);
    }
    case FREYA_EXPR_ARRAY_LITERAL: {
        char *args = cpp_gen_args(gen, &expr->args, 0,
                                  expr->args.count);
        return cpp_format(gen, "frt::Array<%s>{%s}",
                          cpp_type(gen, expr->type->elem), args);
    }
    case FREYA_EXPR_COLLECTION_LITERAL: {
        char *temp = cpp_temp(gen, "collection");
        cpp_line(gen, "%s %s;", cpp_type(gen, expr->type), temp);
        if (expr->type->kind == FREYA_TYPE_MAP) {
            for (i = 0; i + 1 < expr->args.count; i += 2) {
                char *key = gen_operand(
                    gen, *(FreyaExpr **)freya_vec_get(&expr->args,
                                                      i));
                char *value = gen_operand(
                    gen, *(FreyaExpr **)freya_vec_get(&expr->args,
                                                      i + 1));
                cpp_line(gen, "%s.insert(%s, %s);", temp, key,
                         value);
            }
        } else {
            for (i = 0; i < expr->args.count; i++) {
                char *value = gen_operand(
                    gen, *(FreyaExpr **)freya_vec_get(&expr->args,
                                                      i));
                cpp_line(gen, "%s.add(%s);", temp, value);
            }
        }
        return temp;
    }
    case FREYA_EXPR_STRUCT_LITERAL: {
        int index = cpp_find_struct(
            gen, expr->resolved_name != NULL
                     ? expr->resolved_name
                     : expr->type->struct_name);
        FreyaStructDecl *decl = cpp_struct_at(gen, index);
        CppBuf init;
        char **values = (char **)freya_arena_alloc(
            gen->arena, sizeof(char *) *
                            (decl->fields.count > 0
                                 ? decl->fields.count
                                 : 1));
        char *result;
        size_t f;
        for (i = 0; i < decl->fields.count; i++) values[i] = NULL;
        for (i = 0; i < expr->fields.count; i++) {
            FreyaFieldInit *init_field =
                (FreyaFieldInit *)freya_vec_get(&expr->fields, i);
            char *value = gen_operand(gen, init_field->value);
            for (f = 0; f < decl->fields.count; f++) {
                FreyaStructField *field =
                    (FreyaStructField *)freya_vec_get(&decl->fields,
                                                      f);
                if (strcmp(field->name, init_field->name) == 0) {
                    values[f] = value;
                    break;
                }
            }
        }
        cpp_buf_init(&init);
        cpp_buf_printf(&init, "st_%d{", index);
        for (i = 0; i < decl->fields.count; i++) {
            FreyaStructField *field =
                (FreyaStructField *)freya_vec_get(&decl->fields, i);
            if (i > 0) cpp_buf_puts(&init, ", ");
            cpp_buf_printf(&init, ".f_%s = %s", field->name,
                           values[i] != NULL ? values[i] : "{}");
        }
        cpp_buf_puts(&init, "}");
        result = freya_arena_strndup(gen->arena, init.data,
                                     init.length);
        cpp_buf_free(&init);
        return result;
    }
    case FREYA_EXPR_ENUM_VARIANT: {
        if (expr->args.count == 0) {
            return cpp_enum_make(gen, expr->type,
                                 expr->variant_index, "");
        }
        {
            char *payload = gen_operand(
                gen, *(FreyaExpr **)freya_vec_get(&expr->args, 0));
            return cpp_enum_make(gen, expr->type,
                                 expr->variant_index, payload);
        }
    }
    case FREYA_EXPR_INTERPOLATE: {
        CppBuf buf;
        char *result;
        cpp_buf_init(&buf);
        cpp_buf_puts(&buf, "std::string()");
        for (i = 0; i < expr->interp_parts.count; i++) {
            FreyaInterpPart *part = (FreyaInterpPart *)freya_vec_get(
                &expr->interp_parts, i);
            if (part->length > 0) {
                cpp_buf_printf(
                    &buf, " + std::string(%s, %zu)",
                    cpp_escape_string(gen, part->text, part->length),
                    part->length);
            }
            if (i < expr->args.count) {
                FreyaExpr *value = *(FreyaExpr **)freya_vec_get(
                    &expr->args, i);
                char *operand = gen_operand(gen, value);
                cpp_buf_printf(
                    &buf, " + frt::format_value(%s, %d, %d)",
                    operand, part->format_width,
                    part->format_precision);
            }
        }
        result = freya_arena_strndup(gen->arena, buf.data,
                                     buf.length);
        cpp_buf_free(&buf);
        return result;
    }
    case FREYA_EXPR_BINARY: {
        if (expr->op == FREYA_OP_AND || expr->op == FREYA_OP_OR) {
            char *left = gen_operand(gen, expr->left);
            char *temp = cpp_temp(gen, "logic");
            cpp_line(gen, "bool %s = %s;", temp, left);
            cpp_line(gen, "if (%s%s) {", temp,
                     expr->op == FREYA_OP_AND ? "" : " == false");
            gen->indent++;
            {
                char *right = cpp_gen_expr(gen, expr->right);
                cpp_line(gen, "%s = %s;", temp, right);
            }
            gen->indent--;
            cpp_line(gen, "}");
            return temp;
        }
        {
            char *left = gen_operand(gen, expr->left);
            char *right = gen_operand(gen, expr->right);
            return cpp_gen_binary(gen, expr->op, expr->left->type,
                                  expr->right->type, left, right,
                                  expr->span, expr->resolved_name);
        }
    }
    case FREYA_EXPR_UNARY: {
        char *operand = gen_operand(gen, expr->left);
        return cpp_gen_unary(gen, expr->op, expr->left->type,
                             operand, expr->span,
                             expr->resolved_name);
    }
    case FREYA_EXPR_CALL:
        return gen_call(gen, expr);
    case FREYA_EXPR_METHOD_CALL:
        return gen_method_call(gen, expr);
    case FREYA_EXPR_LAMBDA: {
        int index = cpp_find_function(gen, expr->resolved_name);
        return gen_closure(gen, expr, index);
    }
    case FREYA_EXPR_FUNCTION_REF: {
        int index = cpp_find_function(gen, expr->resolved_name);
        return gen_function_ref(gen, expr, index);
    }
    case FREYA_EXPR_DYN_COERCE:
        return gen_dyn_coerce(gen, expr);
    case FREYA_EXPR_AWAIT: {
        if (expr->left->kind == FREYA_EXPR_CALL &&
            expr->left->std_id == FREYA_STD_ASYNC_YIELD) {
            return cpp_format(gen, "co_await frt::YieldAwaiter{%s}",
                              span);
        }
        {
            char *operand = gen_operand(gen, expr->left);
            if (expr->left->type->kind == FREYA_TYPE_TASK) {
                return cpp_format(
                    gen, "co_await frt::await_task(%s, %s)", operand,
                    span);
            }
            return cpp_format(
                gen, "co_await frt::await_future(%s, %s)", operand,
                span);
        }
    }
    case FREYA_EXPR_TRY: {
        char *operand = gen_operand(gen, expr->left);
        char *temp = cpp_temp(gen, "tried");
        int is_result = expr->try_is_result;
        cpp_line(gen, "if (%s.tag == 1) {", operand);
        gen->indent++;
        if (gen->current_function != NULL &&
            gen->current_function->is_async) {
            cpp_line(gen, "co_return %s;",
                     cpp_enum_make(
                         gen, expr->try_return, 1,
                         is_result
                             ? cpp_format(gen,
                                          "std::get<1>(%s.payload)",
                                          operand)
                             : ""));
        } else {
            cpp_line(gen, "return %s;",
                     cpp_enum_make(
                         gen, expr->try_return, 1,
                         is_result
                             ? cpp_format(gen,
                                          "std::get<1>(%s.payload)",
                                          operand)
                             : ""));
        }
        gen->indent--;
        cpp_line(gen, "}");
        cpp_line(gen, "auto %s = std::get<0>(%s.payload);", temp,
                 operand);
        return temp;
    }
    case FREYA_EXPR_UNSAFE:
        return cpp_gen_expr(gen, expr->left);
    case FREYA_EXPR_TERNARY: {
        char *condition = gen_operand(gen, expr->left);
        char *temp = cpp_temp(gen, "choice");
        cpp_line(gen, "%s %s;", cpp_storage_type(gen, expr->type),
                 temp);
        cpp_line(gen, "if (%s) {", condition);
        gen->indent++;
        {
            char *value = cpp_gen_expr(
                gen, *(FreyaExpr **)freya_vec_get(&expr->args, 0));
            cpp_line(gen, "%s = %s;", temp, value);
        }
        gen->indent--;
        cpp_line(gen, "} else {");
        gen->indent++;
        {
            char *value = cpp_gen_expr(
                gen, *(FreyaExpr **)freya_vec_get(&expr->args, 1));
            cpp_line(gen, "%s = %s;", temp, value);
        }
        gen->indent--;
        cpp_line(gen, "}");
        return temp;
    }
    case FREYA_EXPR_MATCH: {
        char *scrutinee = gen_operand(gen, expr->left);
        char *temp = cpp_temp(gen, "match_result");
        cpp_line(gen, "%s %s;", cpp_storage_type(gen, expr->type),
                 temp);
        cpp_gen_match_arms(gen, scrutinee, expr->left->type,
                           &expr->arms, temp, expr->type,
                           expr->span);
        return temp;
    }
    case FREYA_EXPR_MACRO_CALL:
        cpp_error(gen, expr->span,
                  "C++ code generation does not support the "
                  "unexpanded macro '%s'",
                  expr->text);
        return freya_arena_strdup(gen->arena, "0");
    default:
        cpp_error(gen, expr->span,
                  "C++ code generation does not support this "
                  "expression");
        return freya_arena_strdup(gen->arena, "0");
    }
}
