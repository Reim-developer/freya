#include "codegen/internal.h"

/* Core method lowering: iterator adapters, Option and Result
   combinators, and collection and string methods, dispatched by core
   method id. */

char *cpp_gen_core_method(Codegen *gen, FreyaIrExpr *expr) {
    FreyaIrExpr *receiver_expr = expr->left;
    FreyaIrType *receiver_type = receiver_expr->type;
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
        char *iterable;
        /* Pattern recognition (machine description):
           i64_sum_bounded over a contiguous int array lowers
           to the SIMD kernel, which proves its bound at run
           time and falls back to the checked scalar loop. */
        if (method == FREYA_CORE_ITER_SUM_INT &&
            receiver_type->kind == FREYA_TYPE_ARRAY &&
            receiver_type->elem != NULL &&
            receiver_type->elem->kind == FREYA_TYPE_INT &&
            freya_machine_select(FREYA_MACHINE_PATTERN_I64_SUM_BOUNDED,
                                 (size_t)-1) != NULL) {
            char *array_receiver =
                cpp_gen_operand(gen, receiver_expr);
            return cpp_format(gen, "frt::simd_sum_i64(%s, %s)",
                              array_receiver, span);
        }
        iterable = cpp_gen_iterable(gen, receiver_expr, expr);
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
            FreyaIrExpr *other =
                *(FreyaIrExpr **)freya_vec_get(&expr->args, 0);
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
            cpp_expr_stmtf(gen, "auto %s = frt::iter_find(%s, %s, %s)", temp, iterable, args, span);
            return cpp_option_from_optional(gen, expr->type, temp);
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
        char *receiver = cpp_gen_operand(gen, receiver_expr);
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
            cpp_decl(gen, cpp_type(gen, expr->type), temp, NULL);
            cpp_block_begin(gen, "if (%s.tag == 0) {", receiver);
            cpp_assignf(gen, temp, "std::get<0>(%s.payload)", receiver);
            cpp_block_reopen(gen, "} else {");
            cpp_expr_stmtf(gen,
                "frt::fail_ex(%s, \"E1003\", "
                "frt::truncate_message(%s, 511), %s, %s)",
                span, args,
                method == FREYA_CORE_OPTION_EXPECT
                    ? "\"expect called on None\""
                    : "\"expect called on Err\"",
                method == FREYA_CORE_OPTION_EXPECT
                    ? "\"handle the None case with match or "
                      "unwrap_or, or provide a value before "
                      "calling expect\""
                    : "\"handle the Err case with match or "
                      "unwrap_or, or propagate it with ? "
                      "instead of calling expect\"");
            cpp_block_end(gen);
            return temp;
        case FREYA_CORE_OPTION_MAP: {
            FreyaIrType *result_type = expr->type;
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            temp = cpp_temp(gen, "mapped");
            cpp_decl(gen, cpp_type(gen, result_type), temp, NULL);
            cpp_block_begin(gen, "if (%s.tag == 0) {", receiver);
            cpp_assign(gen, temp, cpp_enum_make(
                         gen, result_type, 0,
                         cpp_format(gen, "%s(std::get<0>(%s.payload))",
                                    args, receiver)));
            cpp_block_reopen(gen, "} else {");
            cpp_assign(gen, temp, cpp_enum_make(gen, result_type, 1, ""));
            cpp_block_end(gen);
            return temp;
        }
        case FREYA_CORE_RESULT_MAP: {
            FreyaIrType *result_type = expr->type;
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            temp = cpp_temp(gen, "mapped");
            cpp_decl(gen, cpp_type(gen, result_type), temp, NULL);
            cpp_block_begin(gen, "if (%s.tag == 0) {", receiver);
            cpp_assign(gen, temp, cpp_enum_make(
                         gen, result_type, 0,
                         cpp_format(gen, "%s(std::get<0>(%s.payload))",
                                    args, receiver)));
            cpp_block_reopen(gen, "} else {");
            cpp_assign(gen, temp, cpp_enum_make(
                         gen, result_type, 1,
                         cpp_format(gen,
                                    "std::get<1>(%s.payload)",
                                    receiver)));
            cpp_block_end(gen);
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
            cpp_expr_stmtf(gen, "auto %s = frt::array_pop(%s)", temp, target);
            return cpp_option_from_optional(gen, expr->type, temp);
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
            cpp_expr_stmtf(gen, "auto %s = %s.insert(%s)", temp, receiver, args);
            return cpp_option_from_optional(gen, expr->type, temp);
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
                cpp_expr_stmtf(gen, "auto %s = frt::array_remove(%s, %s)", temp, target, args);
                return cpp_option_from_optional(gen, expr->type, temp);
            }
            if (receiver_type->kind == FREYA_TYPE_MAP) {
                args = cpp_gen_args(gen, &expr->args, 0, 1);
                temp = cpp_temp(gen, "removed");
                cpp_expr_stmtf(gen, "auto %s = %s.remove(%s)", temp, receiver, args);
                return cpp_option_from_optional(gen, expr->type, temp);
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
                /* Pattern recognition (machine description):
                   i64_contains / f64_contains over a contiguous
                   array lowers to the SIMD kernel. */
                if (receiver_type->elem != NULL &&
                    receiver_type->elem->kind == FREYA_TYPE_INT &&
                    freya_machine_select(
                        FREYA_MACHINE_PATTERN_I64_CONTAINS,
                        (size_t)-1) != NULL) {
                    char *array_receiver =
                        cpp_gen_operand(gen, receiver_expr);
                    return cpp_format(
                        gen, "frt::simd_contains_i64(%s, %s)",
                        array_receiver, args);
                }
                if (receiver_type->elem != NULL &&
                    receiver_type->elem->kind == FREYA_TYPE_FLOAT &&
                    freya_machine_select(
                        FREYA_MACHINE_PATTERN_F64_CONTAINS,
                        (size_t)-1) != NULL) {
                    char *array_receiver =
                        cpp_gen_operand(gen, receiver_expr);
                    return cpp_format(
                        gen, "frt::simd_contains_f64(%s, %s)",
                        array_receiver, args);
                }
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
            cpp_expr_stmtf(gen, "auto %s = %s<%s>(%s)", temp, fn, cpp_type(gen, *(FreyaIrType **)freya_vec_get(
                              &expr->type->type_args, 0)), receiver);
            return cpp_format(
                gen, "(%s.ok ? %s : %s)", temp,
                cpp_enum_make(gen, expr->type, 0,
                              cpp_format(gen, "%s.value", temp)),
                cpp_enum_make(gen, expr->type, 1,
                              cpp_format(gen, "%s.error", temp)));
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
            cpp_expr_stmtf(gen, "auto %s = %s.get(%s)", temp, receiver, args);
            return cpp_option_from_optional(gen, expr->type, temp);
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
            FreyaIrType *message_type =
                (*(FreyaIrExpr **)freya_vec_get(&expr->args, 0))->type;
            args = cpp_gen_args(gen, &expr->args, 0, 1);
            cpp_demand_deepcopy(gen, message_type);
            {
                int index = cpp_type_list_index(
                    &gen->deepcopy_types, message_type);
                char *ctx = cpp_temp(gen, "copy_ctx");
                cpp_expr_stmtf(gen, "frt::DeepCopy %s", ctx);
                return cpp_format(
                    gen, "%s.send(copy_%d(%s, %s, %s))", receiver,
                    index, args, ctx, span);
            }
        }
        case FREYA_CORE_CHANNEL_RECV:
            temp = cpp_temp(gen, "received");
            cpp_expr_stmtf(gen, "auto %s = %s.recv()", temp, receiver);
            return cpp_option_from_optional(gen, expr->type, temp);
        case FREYA_CORE_CHANNEL_TRY_RECV:
            temp = cpp_temp(gen, "received");
            cpp_expr_stmtf(gen, "auto %s = %s.try_recv()", temp, receiver);
            return cpp_option_from_optional(gen, expr->type, temp);
        case FREYA_CORE_CHANNEL_CLOSE:
            return cpp_format(gen, "%s.close()", receiver);
        case FREYA_CORE_CHANNEL_IS_CLOSED:
            return cpp_format(gen, "%s.is_closed()", receiver);
        case FREYA_CORE_JOIN_HANDLE_JOIN: {
            FreyaIrType *value_type = *(FreyaIrType **)freya_vec_get(
                &expr->type->type_args, 0);
            temp = cpp_temp(gen, "joined");
            cpp_expr_stmtf(gen, "auto %s = frt::join_thread(%s)", temp, receiver);
            if (value_type->kind == FREYA_TYPE_VOID) {
                /* JoinHandle<void>: the Ok payload is the
                   unit value, stored as std::monostate.
                   There is no void value to deep-copy, and
                   demanding one generated a copy helper
                   taking const void&. */
                return cpp_format(
                    gen, "(%s.ok ? %s : %s)", temp,
                    cpp_enum_make(gen, expr->type, 0,
                                  "std::monostate{}"),
                    cpp_enum_make(
                        gen, expr->type, 1,
                        cpp_format(gen, "%s.error", temp)));
            }
            cpp_demand_deepcopy(gen, value_type);
            {
                int index = cpp_type_list_index(
                    &gen->deepcopy_types, value_type);
                char *join_ctx = cpp_temp(gen, "copy_ctx");
                cpp_expr_stmtf(gen, "frt::DeepCopy %s", join_ctx);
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
            cpp_error(gen, expr->span, FREYA_DIAG_CODEGEN_UNSUPPORTED,
                      "C++ code generation does not support this "
                      "core method");
            return freya_arena_strdup(gen->arena, "0");
        }
    }
}

