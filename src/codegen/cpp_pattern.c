#include "codegen/internal.h"

/* Pattern lowering: pattern tests, bindings, and match arm emission. */

static char *literal_pattern_value(Codegen *gen,
                                   FreyaIrPattern *pattern) {
    switch (pattern->literal_kind) {
    case FREYA_TYPE_FLOAT:
        return cpp_float_literal(gen, pattern->float_value, 0);
    case FREYA_TYPE_F32:
        return cpp_float_literal(gen, pattern->float_value, 1);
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

char *cpp_pattern_test(Codegen *gen, FreyaIrPattern *pattern,
                       const char *path, FreyaIrType *type) {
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
            FreyaIrType *payload_type = NULL;
            if (type != NULL && type->kind == FREYA_TYPE_ENUM) {
                int index = cpp_find_enum_type(gen, type);
                if (index >= 0) {
                    FreyaIrEnumVariant *variant =
                        (FreyaIrEnumVariant *)freya_vec_get(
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
            FreyaIrPatternField *field =
                (FreyaIrPatternField *)freya_vec_get(&pattern->fields,
                                                   i);
            FreyaIrType *field_type = NULL;
            if (type != NULL && type->kind == FREYA_TYPE_STRUCT) {
                int index = cpp_find_struct_type(gen, type);
                if (index >= 0) {
                    FreyaIrStructField *decl_field =
                        (FreyaIrStructField *)freya_vec_get(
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
            FreyaIrType *elem_type = NULL;
            if (type != NULL && type->kind == FREYA_TYPE_TUPLE &&
                i < type->params.count) {
                elem_type = *(FreyaIrType **)freya_vec_get(
                    &type->params, i);
            }
            if (i > 0) cpp_buf_puts(&buf, " && ");
            cpp_buf_puts(&buf,
                         cpp_pattern_test(
                             gen,
                             *(FreyaIrPattern **)freya_vec_get(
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
        cpp_error(gen, pattern->span, FREYA_DIAG_CODEGEN_UNSUPPORTED,
                  "C++ code generation does not support this "
                  "pattern");
        return freya_arena_strdup(gen->arena, "false");
    }
}

/* Declares one pattern binding. A void payload (the Ok of
   JoinHandle<void>.join()) is stored as std::monostate in
   the enum and has no value to bind: the binding holds
   the unit value instead of declaring a void variable. */
static void pattern_bind_decl(Codegen *gen, FreyaIrPattern *pattern,
                              const char *path) {
    char *cpp_name = cpp_declare_local(gen, pattern->name,
                                       pattern->type, 0);
    if (pattern->type != NULL &&
        pattern->type->kind == FREYA_TYPE_VOID) {
        cpp_decl(gen, "frt::Unit", cpp_name, "frt::Unit{}");
    } else {
        cpp_decl(gen, cpp_type(gen, pattern->type), cpp_name, path);
    }
    cpp_emit_frame_slot(gen, cpp_name, pattern->type);
}

void cpp_pattern_bind(Codegen *gen, FreyaIrPattern *pattern,
                      const char *path, FreyaIrType *type) {
    size_t i;
    switch (pattern->kind) {
    case FREYA_PATTERN_BINDING:
        pattern_bind_decl(gen, pattern, path);
        break;
    case FREYA_PATTERN_NAME:
        if (pattern->qualifier == NULL) {
            pattern_bind_decl(gen, pattern, path);
        }
        break;
    case FREYA_PATTERN_VARIANT:
        if (pattern->sub != NULL) {
            FreyaIrType *payload_type = NULL;
            if (type != NULL && type->kind == FREYA_TYPE_ENUM) {
                int index = cpp_find_enum_type(gen, type);
                if (index >= 0) {
                    FreyaIrEnumVariant *variant =
                        (FreyaIrEnumVariant *)freya_vec_get(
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
            FreyaIrPatternField *field =
                (FreyaIrPatternField *)freya_vec_get(&pattern->fields,
                                                   i);
            FreyaIrType *field_type = NULL;
            if (type != NULL && type->kind == FREYA_TYPE_STRUCT) {
                int index = cpp_find_struct_type(gen, type);
                if (index >= 0) {
                    FreyaIrStructField *decl_field =
                        (FreyaIrStructField *)freya_vec_get(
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
            FreyaIrType *elem_type = NULL;
            if (type != NULL && type->kind == FREYA_TYPE_TUPLE &&
                i < type->params.count) {
                elem_type = *(FreyaIrType **)freya_vec_get(
                    &type->params, i);
            }
            cpp_pattern_bind(
                gen, *(FreyaIrPattern **)freya_vec_get(&pattern->elems,
                                                     i),
                cpp_format(gen, "std::get<%zu>(%s)", i, path),
                elem_type);
        }
        break;
    case FREYA_PATTERN_AT:
        pattern_bind_decl(gen, pattern, path);
        cpp_pattern_bind(gen, pattern->sub, path, type);
        break;
    default:
        break;
    }
}

void cpp_gen_match_arms(Codegen *gen, const char *scrutinee_temp,
                        FreyaIrType *scrutinee_type, FreyaVec *arms,
                        const char *result_temp,
                        FreyaIrType *result_type, FreyaSpan span) {
    size_t i;
    char *matched = cpp_temp(gen, "match_done");
    (void)span;
    (void)result_type;
    cpp_expr_stmtf(gen, "bool %s = false", matched);
    for (i = 0; i < arms->count; i++) {
        FreyaIrMatchArm *arm =
            (FreyaIrMatchArm *)freya_vec_get(arms, i);
        char *test = cpp_pattern_test(gen, arm->pattern,
                                      scrutinee_temp,
                                      scrutinee_type);
        size_t mark = cpp_scope_mark(gen);
        cpp_block_begin(gen, "if (!%s && %s) {", matched, test);
        cpp_pattern_bind(gen, arm->pattern, scrutinee_temp,
                         scrutinee_type);
        if (arm->guard != NULL) {
            char *guard = cpp_gen_expr(gen, arm->guard);
            cpp_block_begin(gen, "if (%s) {", guard);
        }
        if (result_temp != NULL) {
            char *value = cpp_gen_expr(gen, arm->value);
            cpp_assign(gen, result_temp, value);
        } else {
            cpp_gen_block(gen, &arm->body);
        }
        cpp_assign(gen, matched, "true");
        if (arm->guard != NULL) {
            cpp_block_end(gen);
        }
        cpp_block_end(gen);
        cpp_scope_leave(gen, mark);
    }
}

/* Closure creation: captures bind to the lowered lambda function,
   which takes parameters then captures. Mutable captures travel
   as the shared cell; immutable captures copy the current value. */
