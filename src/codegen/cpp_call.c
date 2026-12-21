#include "codegen/internal.h"

/* Method call and function call lowering. */

char *cpp_gen_method_call(Codegen *gen, FreyaIrExpr *expr) {
    FreyaIrExpr *receiver_expr = expr->left;
    char *span = cpp_span(gen, expr->span);
    char *named_cpp = NULL;
    int named_cell = 0;
    if (expr->core_method >= 0) {
        return cpp_gen_core_method(gen, expr);
    }
    if (receiver_expr->type->kind == FREYA_TYPE_DYN) {
        char *receiver = cpp_gen_operand(gen, receiver_expr);
        char *args = cpp_gen_args(gen, &expr->args, 0,
                                  expr->args.count);
        return cpp_format(gen, "%s.vt->m_%zu(%s.obj.get(), %s.aux%s%s)",
                          receiver, expr->variant_index, receiver,
                          receiver, expr->args.count > 0 ? ", " : "",
                          args);
    }
    if (expr->resolved_name != NULL &&
        !cpp_type_is_user(receiver_expr->type) &&
        receiver_expr->type->kind != FREYA_TYPE_DYN) {
        /* Primitive trait methods lower to the operator itself. */
        const char *method = expr->text;
        char *receiver = cpp_gen_operand(gen, receiver_expr);
        if (strcmp(method, "neg") == 0) {
            return cpp_gen_unary(gen, FREYA_OP_NEG,
                                 receiver_expr->type, receiver,
                                 expr->span, NULL);
        }
        {
            char *arg = cpp_gen_operand(
                gen, *(FreyaIrExpr **)freya_vec_get(&expr->args, 0));
            FreyaIrExpr *arg_expr =
                *(FreyaIrExpr **)freya_vec_get(&expr->args, 0);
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
        char *receiver = cpp_gen_operand(gen, receiver_expr);
        char *field = cpp_format(gen, "%s.f_%s", receiver,
                                 expr->text);
        char *args = cpp_gen_args(gen, &expr->args, 0,
                                  expr->args.count);
        return cpp_format(gen, "%s(%s)", field, args);
    }
    {
        int index = cpp_find_function(gen, expr->resolved_name);
        FreyaIrFunction *function = cpp_function_at(gen, index);
        char *self_temp = cpp_temp(gen, "self");
        char *receiver = cpp_gen_expr(gen, receiver_expr);
        char *args;
        cpp_decl(gen, "auto", self_temp, receiver);
        cpp_emit_frame_slot(gen, self_temp, receiver_expr->type);
        args = cpp_gen_args(gen, &expr->args, 0, expr->args.count);
        if (expr->type->kind == FREYA_TYPE_VOID) {
            cpp_expr_stmtf(gen, "frt::check_call_depth(%s)", span);
            cpp_expr_stmtf(gen, "fn_%d(%s%s%s)", index, self_temp, expr->args.count > 0 ? ", " : "", args);
        } else {
            char *result = cpp_temp(gen, "method_result");
            cpp_expr_stmtf(gen, "frt::check_call_depth(%s)", span);
            cpp_expr_stmtf(gen, "auto %s = fn_%d(%s%s%s)", result, index, self_temp, expr->args.count > 0 ? ", " : "", args);
            cpp_emit_frame_slot(gen, result, expr->type);
            if (cpp_expr_is_name(gen, receiver_expr, &named_cpp, &named_cell) &&
                function->is_method && !function->is_async &&
                !function->is_generator) {
                CppLocal *local =
                    cpp_lookup_local(gen, receiver_expr->text);
                if (local != NULL) {
                    cpp_assign(gen, cpp_format(gen, "%s%s", local->cell ? "*" : "", local->cpp), self_temp);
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
                cpp_assign(gen, cpp_format(gen, "%s%s", local->cell ? "*" : "", local->cpp), self_temp);
            }
        }
        return freya_arena_strdup(gen->arena, "frt::Unit{}");
    }
}

char *cpp_gen_call(Codegen *gen, FreyaIrExpr *expr) {
    char *span = cpp_span(gen, expr->span);
    if (expr->std_id != FREYA_STD_NONE) {
        return cpp_gen_std_call(gen, expr);
    }
    if (expr->left->kind == FREYA_EXPR_NAME &&
        cpp_is_builtin_name(expr->left->text) &&
        cpp_find_function(gen, expr->left->text) < 0) {
        char *result = cpp_gen_builtin(gen, expr, expr->left->text);
        if (result != NULL) return result;
    }
    if (expr->left->kind == FREYA_EXPR_NAME) {
        int index = cpp_find_function(gen, expr->left->text);
        if (index >= 0) {
            FreyaIrFunction *function = cpp_function_at(gen, index);
            CppBuf args;
            size_t i;
            char *result;
            cpp_buf_init(&args);
            if (function->is_extern && function->is_extern_variadic) {
                size_t named = function->params.count;
                for (i = 0; i < expr->args.count; i++) {
                    FreyaIrExpr *arg = *(FreyaIrExpr **)freya_vec_get(
                        &expr->args, i);
                    char *value = cpp_gen_operand(gen, arg);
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
                FreyaIrParam *variadic = (FreyaIrParam *)freya_vec_get(
                    &function->params, function->params.count - 1);
                for (i = 0; i < fixed; i++) {
                    if (i > 0) cpp_buf_puts(&args, ", ");
                    cpp_buf_puts(&args,
                                 cpp_gen_operand(
                                     gen, *(FreyaIrExpr **)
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
                        cpp_gen_operand(gen, *(FreyaIrExpr **)freya_vec_get(
                                             &expr->args,
                                             fixed + i)));
                }
                cpp_buf_puts(&args, "}");
            } else {
                char *plain = cpp_gen_args(gen, &expr->args, 0,
                                           expr->args.count);
                cpp_buf_puts(&args, plain);
            }
            if (function->is_host || function->is_extern) {
                result = cpp_format(
                    gen,
                    "(frt::check_call_depth(%s), "
                    "fn_%d(%s%s%s))",
                    cpp_span(gen, expr->span), index,
                    cpp_span(gen, expr->span),
                    args.data[0] != '\0' ? ", " : "", args.data);
            } else {
                result = cpp_format(
                    gen, "(frt::check_call_depth(%s), fn_%d(%s))",
                    cpp_span(gen, expr->span), index, args.data);
            }
            cpp_buf_free(&args);
            return result;
        }
    }
    {
        char *callee = cpp_gen_operand(gen, expr->left);
        char *args = cpp_gen_args(gen, &expr->args, 0,
                                  expr->args.count);
        return cpp_format(
            gen, "(frt::check_call_depth(%s), %s(%s))", span,
            callee, args);
    }
}

