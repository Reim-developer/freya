#include "codegen/internal.h"

/* Expression lowering entry point: dispatch by expression kind to the
   per-family lowering files. */

char *cpp_gen_expr(Codegen *gen, FreyaIrExpr *expr) {
    char *span = cpp_span(gen, expr->span);
    size_t i;
    switch (expr->kind) {
    case FREYA_EXPR_INT:
        return cpp_int_literal(gen, expr);
    case FREYA_EXPR_FLOAT:
        return cpp_float_literal(gen, expr->float_value,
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
        const FreyaIrConstDecl *constant;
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
        cpp_error(gen, expr->span, FREYA_DIAG_CODEGEN_UNSUPPORTED,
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
        char *receiver = cpp_gen_operand(gen, expr->left);
        char *index = cpp_gen_operand(gen, expr->right);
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
            cpp_error(gen, expr->span, FREYA_DIAG_CODEGEN_UNSUPPORTED,
                      "C++ code generation does not support "
                      "indexing this value");
            return freya_arena_strdup(gen->arena, "0");
        }
    }
    case FREYA_EXPR_SLICE: {
        char *receiver = cpp_gen_operand(gen, expr->left);
        char *lo = expr->has_start
                       ? cpp_gen_operand(gen, *(FreyaIrExpr **)
                                              freya_vec_get(
                                                  &expr->args, 0))
                       : "std::int64_t(0)";
        char *hi;
        if (expr->has_end) {
            hi = cpp_gen_operand(gen, expr->right);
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
        char *lo = cpp_gen_operand(gen, expr->left);
        char *hi = cpp_gen_operand(gen, expr->right);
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
        cpp_decl(gen, cpp_type(gen, expr->type), temp, NULL);
        cpp_emit_frame_slot(gen, temp, expr->type);
        if (expr->type->kind == FREYA_TYPE_MAP) {
            for (i = 0; i + 1 < expr->args.count; i += 2) {
                char *key = cpp_gen_operand(
                    gen, *(FreyaIrExpr **)freya_vec_get(&expr->args,
                                                      i));
                char *value = cpp_gen_operand(
                    gen, *(FreyaIrExpr **)freya_vec_get(&expr->args,
                                                      i + 1));
                cpp_expr_stmtf(gen, "%s.insert(%s, %s)", temp, key, value);
            }
        } else {
            for (i = 0; i < expr->args.count; i++) {
                char *value = cpp_gen_operand(
                    gen, *(FreyaIrExpr **)freya_vec_get(&expr->args,
                                                      i));
                cpp_expr_stmtf(gen, "%s.add(%s)", temp, value);
            }
        }
        return temp;
    }
    case FREYA_EXPR_STRUCT_LITERAL: {
        int index = cpp_find_struct(
            gen, expr->resolved_name != NULL
                     ? expr->resolved_name
                     : expr->type->struct_name);
        FreyaIrStructDecl *decl = cpp_struct_at(gen, index);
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
            FreyaIrFieldInit *init_field =
                (FreyaIrFieldInit *)freya_vec_get(&expr->fields, i);
            char *value = cpp_gen_operand(gen, init_field->value);
            for (f = 0; f < decl->fields.count; f++) {
                FreyaIrStructField *field =
                    (FreyaIrStructField *)freya_vec_get(&decl->fields,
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
            FreyaIrStructField *field =
                (FreyaIrStructField *)freya_vec_get(&decl->fields, i);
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
            char *payload = cpp_gen_operand(
                gen, *(FreyaIrExpr **)freya_vec_get(&expr->args, 0));
            return cpp_enum_make(gen, expr->type,
                                 expr->variant_index, payload);
        }
    }
    case FREYA_EXPR_INTERPOLATE: {
        CppBuf buf;
        char *result;
        cpp_buf_init(&buf);
        cpp_buf_puts(&buf, "frt::concat_parts({");
        for (i = 0; i < expr->interp_parts.count; i++) {
            FreyaIrInterpPart *part = (FreyaIrInterpPart *)freya_vec_get(
                &expr->interp_parts, i);
            if (part->length > 0) {
                cpp_buf_printf(
                    &buf, "std::string_view(%s, %zu), ",
                    cpp_escape_string(gen, part->text, part->length),
                    part->length);
            }
            if (i < expr->args.count) {
                FreyaIrExpr *value = *(FreyaIrExpr **)freya_vec_get(
                    &expr->args, i);
                char *operand = cpp_gen_operand(gen, value);
                cpp_buf_printf(
                    &buf, "frt::format_value(%s, %d, %d), ",
                    operand, part->format_width,
                    part->format_precision);
            }
        }
        cpp_buf_puts(&buf, "})");
        result = freya_arena_strndup(gen->arena, buf.data,
                                     buf.length);
        cpp_buf_free(&buf);
        return result;
    }
    case FREYA_EXPR_BINARY: {
        if (expr->op == FREYA_OP_AND || expr->op == FREYA_OP_OR) {
            char *left = cpp_gen_operand(gen, expr->left);
            char *temp = cpp_temp(gen, "logic");
            cpp_expr_stmtf(gen, "bool %s = %s", temp, left);
            cpp_block_begin(gen, "if (%s%s) {", temp,
                     expr->op == FREYA_OP_AND ? "" : " == false");
            {
                char *right = cpp_gen_expr(gen, expr->right);
                cpp_assign(gen, temp, right);
            }
            cpp_block_end(gen);
            return temp;
        }
        {
            char *left = cpp_gen_operand(gen, expr->left);
            char *right = cpp_gen_operand(gen, expr->right);
            return cpp_gen_binary(gen, expr->op, expr->left->type,
                                  expr->right->type, left, right,
                                  expr->span, expr->resolved_name);
        }
    }
    case FREYA_EXPR_UNARY: {
        char *operand = cpp_gen_operand(gen, expr->left);
        return cpp_gen_unary(gen, expr->op, expr->left->type,
                             operand, expr->span,
                             expr->resolved_name);
    }
    case FREYA_EXPR_CALL:
        return cpp_gen_call(gen, expr);
    case FREYA_EXPR_METHOD_CALL:
        return cpp_gen_method_call(gen, expr);
    case FREYA_EXPR_LAMBDA: {
        int index = cpp_find_function(gen, expr->resolved_name);
        return cpp_gen_closure(gen, expr, index);
    }
    case FREYA_EXPR_FUNCTION_REF: {
        int index = cpp_find_function(gen, expr->resolved_name);
        return cpp_gen_function_ref(gen, expr, index);
    }
    case FREYA_EXPR_DYN_COERCE:
        return cpp_gen_dyn_coerce(gen, expr);
    case FREYA_EXPR_AWAIT: {
        if (expr->left->kind == FREYA_EXPR_CALL &&
            expr->left->std_id == FREYA_STD_ASYNC_YIELD) {
            return cpp_format(gen, "co_await frt::YieldAwaiter{%s}",
                              span);
        }
        {
            char *operand = cpp_gen_operand(gen, expr->left);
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
        char *operand = cpp_gen_operand(gen, expr->left);
        char *temp = cpp_temp(gen, "tried");
        int is_result = expr->try_is_result;
        cpp_block_begin(gen, "if (%s.tag == 1) {", operand);
        if (gen->current_function != NULL &&
            gen->current_function->is_async) {
            cpp_expr_stmtf(gen, "co_return %s", cpp_enum_make(
                         gen, expr->try_return, 1,
                         is_result
                             ? cpp_format(gen,
                                          "std::get<1>(%s.payload)",
                                          operand)
                             : ""));
        } else {
            cpp_return(gen, cpp_enum_make(
                         gen, expr->try_return, 1,
                         is_result
                             ? cpp_format(gen,
                                          "std::get<1>(%s.payload)",
                                          operand)
                             : ""));
        }
        cpp_block_end(gen);
        cpp_expr_stmtf(gen, "auto %s = std::get<0>(%s.payload)", temp, operand);
        cpp_emit_frame_slot(gen, temp, expr->type);
        return temp;
    }
    case FREYA_EXPR_UNSAFE:
        return cpp_gen_expr(gen, expr->left);
    case FREYA_EXPR_TERNARY: {
        char *condition = cpp_gen_operand(gen, expr->left);
        char *temp = cpp_temp(gen, "choice");
        cpp_decl(gen, cpp_storage_type(gen, expr->type), temp, NULL);
        cpp_emit_frame_slot(gen, temp, expr->type);
        cpp_block_begin(gen, "if (%s) {", condition);
        {
            char *value = cpp_gen_expr(
                gen, *(FreyaIrExpr **)freya_vec_get(&expr->args, 0));
            cpp_assign(gen, temp, value);
        }
        cpp_block_reopen(gen, "} else {");
        {
            char *value = cpp_gen_expr(
                gen, *(FreyaIrExpr **)freya_vec_get(&expr->args, 1));
            cpp_assign(gen, temp, value);
        }
        cpp_block_end(gen);
        return temp;
    }
    case FREYA_EXPR_MATCH: {
        char *scrutinee = cpp_gen_operand(gen, expr->left);
        char *temp = cpp_temp(gen, "match_result");
        cpp_decl(gen, cpp_storage_type(gen, expr->type), temp, NULL);
        cpp_emit_frame_slot(gen, temp, expr->type);
        cpp_gen_match_arms(gen, scrutinee, expr->left->type,
                           &expr->arms, temp, expr->type,
                           expr->span);
        return temp;
    }
    case FREYA_EXPR_MACRO_CALL:
        cpp_error(gen, expr->span, FREYA_DIAG_CODEGEN_UNSUPPORTED,
                  "C++ code generation does not support the "
                  "unexpanded macro '%s'",
                  expr->text);
        return freya_arena_strdup(gen->arena, "0");
    default:
        cpp_error(gen, expr->span, FREYA_DIAG_CODEGEN_UNSUPPORTED,
                  "C++ code generation does not support this "
                  "expression");
        return freya_arena_strdup(gen->arena, "0");
    }
}
