#include "codegen/internal.h"

#include <math.h>

/* Operator and operand lowering: literals, binary and unary operators,
   Option/Result adapters, and iterable conversion. */

static int expr_is_simple(FreyaIrExpr *expr) {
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
char *cpp_gen_operand(Codegen *gen, FreyaIrExpr *expr) {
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
        FreyaIrExpr *arg =
            *(FreyaIrExpr **)freya_vec_get(args, start + i);
        if (i > 0) cpp_buf_puts(&buf, ", ");
        cpp_buf_puts(&buf, cpp_gen_operand(gen, arg));
    }
    result = freya_arena_strndup(gen->arena,
                                 buf.data == NULL ? "" : buf.data,
                                 buf.length);
    cpp_buf_free(&buf);
    return result;
}

char *cpp_float_literal(Codegen *gen, double value, int is_f32) {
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

char *cpp_int_literal(Codegen *gen, FreyaIrExpr *expr) {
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

int cpp_type_is_user(FreyaIrType *type) {
    return type != NULL && (type->kind == FREYA_TYPE_STRUCT ||
                            type->kind == FREYA_TYPE_ENUM);
}

char *cpp_gen_binary(Codegen *gen, FreyaOp op, FreyaIrType *left_type,
                     FreyaIrType *right_type, const char *left,
                     const char *right, FreyaSpan span,
                     const char *resolved_name) {
    FreyaTypeKind kind = left_type->kind;
    if (resolved_name != NULL && cpp_type_is_user(left_type)) {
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
            FreyaIrType *elem = right_type->elem;
            char *elem_temp = cpp_temp(gen, "member");
            cpp_demand_eq(gen, elem);
            {
                int index = cpp_type_list_index(&gen->eq_types,
                                                elem);
                cpp_line(gen, "bool %s = false;", elem_temp);
                cpp_block_begin(gen, "for (const auto& item : *%s.items) {",
                         right);
                if (index >= 0 && cpp_type_is_user(elem)) {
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
                cpp_block_end(gen);
                cpp_block_end(gen);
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

char *cpp_gen_unary(Codegen *gen, FreyaOp op, FreyaIrType *type,
                    const char *operand, FreyaSpan span,
                    const char *resolved_name) {
    if (resolved_name != NULL && cpp_type_is_user(type)) {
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
char *cpp_option_from_optional(Codegen *gen, FreyaIrType *option_type,
                                  const char *optional_temp) {
    return cpp_format(gen, "(%s.has_value() ? %s : %s)",
                      optional_temp,
                      cpp_enum_make(
                          gen, option_type, 0,
                          cpp_format(gen, "*%s", optional_temp)),
                      cpp_enum_make(gen, option_type, 1, ""));
}

/* Converts an IoResult<T> temporary to Result<T, string>. */
char *cpp_result_from_io(Codegen *gen, FreyaIrType *result_type,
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
char *cpp_gen_iterable(Codegen *gen, FreyaIrExpr *expr,
                       FreyaIrExpr *owner) {
    FreyaIrType *type = expr->type;
    char *value;
    if (type->kind == FREYA_TYPE_ITERATOR) {
        return cpp_gen_expr(gen, expr);
    }
    if (type->kind == FREYA_TYPE_DYN) {
        char *temp;
        char *elem_type;
        value = cpp_gen_operand(gen, expr);
        temp = cpp_temp(gen, "dyn_iter");
        elem_type = cpp_type(gen, type->type_args.count > 0
                                      ? *(FreyaIrType **)freya_vec_get(
                                            &type->type_args, 0)
                                      : type->elem);
        cpp_block_begin(gen,
                        "auto %s = frt::make_iter<%s>(%s, "
                        "[](auto& state) mutable {",
                        temp, elem_type, value);
        cpp_line(gen, "auto next = state.vt->m_%zu(state.obj.get(), "
                      "state.aux);",
                 owner->variant_index);
        cpp_block_begin(gen, "if (next.tag == 1) {");
        cpp_line(gen, "return std::optional<%s>();", elem_type);
        cpp_block_end(gen);
        cpp_line(gen, "return std::optional<%s>(std::get<0>("
                      "next.payload));",
                 elem_type);
        cpp_block_end_with(gen, "});");
        return temp;
    }
    value = cpp_gen_operand(gen, expr);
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
        FreyaIrType *elem = NULL;
        if (owner->type != NULL &&
            owner->type->kind == FREYA_TYPE_ITERATOR) {
            elem = owner->type->elem;
        }
        cpp_block_begin(gen,
                        "auto %s = frt::make_iter<%s>(%s, "
                        "[](auto& state) mutable {",
                        temp,
                        elem != NULL ? cpp_type(gen, elem)
                                     : "std::int64_t",
                        value);
        cpp_line(gen, "auto self = state;");
        cpp_line(gen, "auto next = fn_%d(self);", next_index);
        cpp_line(gen, "state = self;");
        cpp_block_begin(gen, "if (next.tag == 1) {");
        cpp_line(gen, "return std::optional<%s>();",
                 elem != NULL ? cpp_type(gen, elem) : "std::int64_t");
        cpp_block_end(gen);
        cpp_line(gen, "return std::optional<%s>(std::get<0>("
                      "next.payload));",
                 elem != NULL ? cpp_type(gen, elem) : "std::int64_t");
        cpp_block_end_with(gen, "});");
        return temp;
    }
    }
}

