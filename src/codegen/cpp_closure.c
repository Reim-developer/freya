#include "codegen/internal.h"

/* Closure, function reference, and dyn coercion lowering. */

char *cpp_gen_closure(Codegen *gen, FreyaIrExpr *expr,
                         int function_index) {
    FreyaIrFunction *function = cpp_function_at(gen, function_index);
    FreyaIrType *fn_type = expr->type;
    CppBuf captures;
    CppBuf params;
    CppBuf call_args;
    CppBuf clone_args;
    size_t i;
    char *result;
    cpp_buf_init(&captures);
    cpp_buf_init(&params);
    cpp_buf_init(&call_args);
    cpp_buf_init(&clone_args);
    for (i = 0; i < expr->captures.count; i++) {
        FreyaIrCapture *capture =
            (FreyaIrCapture *)freya_vec_get(&expr->captures, i);
        CppLocal *local = cpp_lookup_local(gen, capture->name);
        if (i > 0) cpp_buf_puts(&captures, ", ");
        if (local == NULL) {
            cpp_error(gen, expr->span, FREYA_DIAG_CODEGEN_UNSUPPORTED,
                      "C++ code generation does not support the "
                      "unknown capture '%s'",
                      capture->name);
            cpp_buf_puts(&captures, "0");
        } else if (capture->is_mutable) {
            /* The cell itself: shared with the enclosing
               scope, traced as one edge. */
            cpp_buf_printf(&captures, "%s", local->cpp);
        } else if (local->cell) {
            cpp_buf_printf(&captures, "*%s", local->cpp);
        } else {
            cpp_buf_printf(&captures, "%s", local->cpp);
        }
        /* The capture-clone callable: deep-copies each capture
           through its generated copy function, mutable cells
           through clone_cell, all in the one DeepCopy context
           of the crossing so sharing between captures and
           recursive closures copy as one graph. */
        if (i > 0) cpp_buf_puts(&clone_args, ", ");
        cpp_demand_deepcopy(gen, capture->type);
        {
            int copy_index = cpp_type_list_index(
                &gen->deepcopy_types, capture->type);
            if (capture->is_mutable) {
                cpp_buf_printf(
                    &clone_args,
                    "frt::clone_cell(std::get<%zu>(caps), ctx, "
                    "span, [](%s value, "
                    "frt::DeepCopy& ctx, frt::Span span) { "
                    "return copy_%d(value, ctx, span); })",
                    i, cpp_const_ref_type(gen, capture->type), copy_index);
            } else {
                cpp_buf_printf(
                    &clone_args,
                    "copy_%d(std::get<%zu>(caps), ctx, span)",
                    copy_index, i);
            }
        }
    }
    for (i = 0; i < function->params.count; i++) {
        FreyaIrParam *param =
            (FreyaIrParam *)freya_vec_get(&function->params, i);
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
        FreyaIrCapture *capture =
            (FreyaIrCapture *)freya_vec_get(&expr->captures, i);
        CppLocal *local = cpp_lookup_local(gen, capture->name);
        if (function->params.count + i > 0) {
            cpp_buf_puts(&call_args, ", ");
        }
        (void)capture;
        (void)local;
        cpp_buf_printf(&call_args, "std::get<%zu>(caps)", i);
    }
    {
        /* The signature inside frt::Function<...>: return type
           plus parameter types, variadic as an array. */
        CppBuf signature;
        cpp_buf_init(&signature);
        cpp_buf_printf(&signature, "%s(",
                       cpp_type(gen, fn_type->return_type));
        for (i = 0; i < function->params.count; i++) {
            FreyaIrParam *param =
                (FreyaIrParam *)freya_vec_get(&function->params, i);
            if (i > 0) cpp_buf_puts(&signature, ", ");
            if (param->is_variadic) {
                cpp_buf_printf(&signature, "frt::Array<%s>",
                               cpp_type(gen, param->type));
            } else {
                cpp_buf_puts(&signature,
                             cpp_type(gen, param->type));
            }
        }
        cpp_buf_puts(&signature, ")");
        result = cpp_format(
            gen,
            "frt::make_closure<%s>(std::tuple{%s}, "
            "[](auto& caps%s%s) -> %s { (void)caps; %sfn_%d(%s); }, "
            "[](const auto& caps, frt::DeepCopy& ctx, "
            "frt::Span span) { (void)caps; (void)ctx; "
            "(void)span; return std::tuple{%s}; })",
            signature.data, captures.data,
            params.length > 0 ? ", " : "", params.data,
            cpp_type(gen, fn_type->return_type),
            fn_type->return_type->kind == FREYA_TYPE_VOID
                ? ""
                : "return ",
            function_index, call_args.data, clone_args.data);
        cpp_buf_free(&signature);
    }
    cpp_buf_free(&captures);
    cpp_buf_free(&params);
    cpp_buf_free(&call_args);
    cpp_buf_free(&clone_args);
    return result;
}

char *cpp_gen_function_ref(Codegen *gen, FreyaIrExpr *expr,
                              int function_index) {
    FreyaIrFunction *function = cpp_function_at(gen, function_index);
    FreyaIrType *fn_type = expr->type;
    CppBuf params;
    CppBuf call_args;
    size_t i;
    char *result;
    cpp_buf_init(&params);
    cpp_buf_init(&call_args);
    if (function->is_host) {
        /* A host function reference reports callback
           failures at the reference site; a direct call
           reports its own call site. */
        cpp_buf_puts(&call_args, cpp_span(gen, expr->span));
    }
    for (i = 0; i < function->params.count; i++) {
        FreyaIrParam *param =
            (FreyaIrParam *)freya_vec_get(&function->params, i);
        if (i > 0) {
            cpp_buf_puts(&params, ", ");
        }
        if (i > 0 || function->is_host) {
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
    {
        CppBuf signature;
        cpp_buf_init(&signature);
        cpp_buf_printf(&signature, "%s(",
                       cpp_type(gen, fn_type->return_type));
        for (i = 0; i < function->params.count; i++) {
            FreyaIrParam *param =
                (FreyaIrParam *)freya_vec_get(&function->params, i);
            if (i > 0) cpp_buf_puts(&signature, ", ");
            if (param->is_variadic) {
                cpp_buf_printf(&signature, "frt::Array<%s>",
                               cpp_type(gen, param->type));
            } else {
                cpp_buf_puts(&signature,
                             cpp_type(gen, param->type));
            }
        }
        cpp_buf_puts(&signature, ")");
        result = cpp_format(
            gen,
            "frt::make_closure<%s>(std::tuple{}, "
            "[](auto& caps%s%s) -> %s { (void)caps; %sfn_%d(%s); }, "
            "[](const auto& caps, frt::DeepCopy& ctx, "
            "frt::Span span) { (void)caps; (void)ctx; "
            "(void)span; return std::tuple{}; })",
            signature.data, params.length > 0 ? ", " : "",
            params.data, cpp_type(gen, fn_type->return_type),
            fn_type->return_type->kind == FREYA_TYPE_VOID
                ? ""
                : "return ",
            function_index, call_args.data);
        cpp_buf_free(&signature);
    }
    cpp_buf_free(&params);
    cpp_buf_free(&call_args);
    return result;
}

/* Dyn coercion: the concrete value moves into a shared box; the
   vtable thunks copy it out, call the impl function, and write
   back, so mutable var self mutation lands in the shared value. */
char *cpp_gen_dyn_coerce(Codegen *gen, FreyaIrExpr *expr) {
    FreyaIrType *dyn_type = expr->type;
    int dyn_index = cpp_dyn_index(gen, dyn_type);
    char *value = cpp_gen_operand(gen, expr->left);
    char *temp = cpp_temp(gen, "dyn_value");
    CppDynMethod *methods = NULL;
    size_t count = cpp_dyn_methods(gen, dyn_type, &methods);
    size_t i;
    cpp_expr_stmtf(gen, "dyn_%d %s", dyn_index, temp);
    cpp_emit_frame_slot(gen, temp, dyn_type);
    if (expr->dyn_mode == FREYA_DYN_UPCAST) {
        int source_index = cpp_dyn_index(gen, expr->left->type);
        cpp_assignf(gen, cpp_format(gen, "%s.obj", temp), "%s.obj", value);
        cpp_assignf(gen, cpp_format(gen, "%s.concrete_name", temp), "%s.concrete_name", value);
        cpp_block_begin(gen, "{");
        cpp_line(gen, "struct AuxPair { const void* vt; "
                      "const void* aux; };");
        cpp_expr_stmtf(gen, "auto pair = frt::make_shared_node<AuxPair>(AuxPair{%s.vt, %s.aux})", value, value);
        cpp_assign(gen, cpp_format(gen, "%s.aux", temp), "pair.get()");
        cpp_assign(gen, cpp_format(gen, "%s.aux_owner", temp), "pair");
        cpp_block_end(gen);
        cpp_block_begin(gen, "static const dyn_%d::VTable vt_%s = {",
                 dyn_index, temp);
        for (i = 0; i < count; i++) {
            FreyaIrDynVtableEntry *entry =
                (FreyaIrDynVtableEntry *)freya_vec_get(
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
            cpp_block_begin(gen, "[](%s) -> %s {", params.data,
                     cpp_type(gen, methods[i].return_type));
            cpp_line(gen, "struct AuxPair { const void* vt; "
                          "const void* aux; };");
            cpp_expr_stmt(gen, "const auto* pair = static_cast<const AuxPair*>(aux)");
            cpp_expr_stmtf(gen, "const auto* source = static_cast<const dyn_%d::VTable*>(pair->vt)", source_index);
            cpp_expr_stmtf(gen, "%ssource->m_%d(obj, pair->aux%s)", methods[i].return_type->kind == FREYA_TYPE_VOID
                         ? ""
                         : "return ", entry->slot, args.data);
            cpp_block_end_with(gen, "},");
            cpp_buf_free(&params);
            cpp_buf_free(&args);
        }
        cpp_block_begin(gen, "[](const dyn_%d& value, frt::DeepCopy& ctx, "
                      "frt::Span span) -> dyn_%d {",
                 dyn_index, dyn_index);
        cpp_line(gen, "struct AuxPair { const void* vt; "
                      "const void* aux; };");
        cpp_expr_stmt(gen, "const auto* pair = static_cast<const AuxPair*>(value.aux)");
        cpp_expr_stmtf(gen, "const auto* source = static_cast<const dyn_%d::VTable*>(pair->vt)", source_index);
        cpp_expr_stmtf(gen, "dyn_%d source_value", source_index);
        cpp_assign(gen, "source_value.obj", "value.obj");
        cpp_assign(gen, "source_value.aux", "pair->aux");
        cpp_assign(gen, "source_value.aux_owner", "value.aux_owner");
        cpp_assign(gen, "source_value.concrete_name", "value.concrete_name");
        cpp_assign(gen, "source_value.vt", "source");
        cpp_assign(gen, cpp_format(gen, "dyn_%d copied_source", source_index), "source->clone(source_value, ctx, span)");
        cpp_expr_stmtf(gen, "dyn_%d out", dyn_index);
        cpp_assign(gen, "out.obj", "copied_source.obj");
        cpp_assign(gen, "out.concrete_name", "copied_source.concrete_name");
        cpp_block_begin(gen, "{");
        cpp_expr_stmt(gen, "auto new_pair = frt::make_shared_node<AuxPair>(AuxPair{source, copied_source.aux})");
        cpp_assign(gen, "out.aux", "new_pair.get()");
        cpp_assign(gen, "out.aux_owner", "new_pair");
        cpp_block_end(gen);
        cpp_assign(gen, "out.vt", "value.vt");
        cpp_return(gen, "out");
        cpp_block_end_with(gen, "},");
        cpp_block_begin(gen, "[](void* obj, const void* aux, int depth) "
                      "-> frt::JsonOutcome {");
        cpp_line(gen, "struct AuxPair { const void* vt; "
                      "const void* aux; };");
        cpp_expr_stmt(gen, "const auto* pair = static_cast<const AuxPair*>(aux)");
        cpp_expr_stmtf(gen, "const auto* source = static_cast<const dyn_%d::VTable*>(pair->vt)", source_index);
        cpp_return(gen, "source->to_json(obj, pair->aux, depth)");
        cpp_block_end(gen);
        cpp_block_end_with(gen, "};");
        cpp_assignf(gen, cpp_format(gen, "%s.vt", temp), "&vt_%s", temp);
        free(methods);
        return temp;
    }
    if (expr->dyn_mode == FREYA_DYN_ITERATOR) {
        FreyaIrType *elem = *(FreyaIrType **)freya_vec_get(
            &dyn_type->type_args, 0);
        char *iterable = cpp_gen_iterable(gen, expr->left, expr);
        char *option_name;
        FreyaIrType option_type;
        memset(&option_type, 0, sizeof option_type);
        option_type.kind = FREYA_TYPE_ENUM;
        {
            char mangled[512];
            freya_ir_type_mangled_name(elem, mangled, sizeof mangled);
            option_name = cpp_format(gen, "Option<%s>", mangled);
        }
        option_type.struct_name = option_name;
        cpp_assignf(gen, cpp_format(gen, "%s.obj", temp), "frt::make_shared_node<frt::Iter<%s>>(%s)", cpp_type(gen, elem), iterable);
        cpp_assign(gen, cpp_format(gen, "%s.concrete_name", temp), "\"Iterator\"");
        cpp_block_begin(gen, "static const dyn_%d::VTable vt_%s = {",
                 dyn_index, temp);
        for (i = 0; i < count; i++) {
            cpp_block_begin(gen, "[](void* obj, const void*) -> %s {",
                     cpp_type(gen, methods[i].return_type));
            cpp_expr_stmtf(gen, "auto& iter = *static_cast<frt::Iter<%s>*>(obj)", cpp_type(gen, elem));
            cpp_expr_stmt(gen, "auto next = iter.next(frt::Span{})");
            cpp_block_begin(gen, "if (!next.has_value()) {");
            cpp_return(gen, cpp_enum_make(gen, &option_type, 1, ""));
            cpp_block_end(gen);
            cpp_return(gen, cpp_enum_make(gen, &option_type, 0, "*next"));
            cpp_block_end_with(gen, "},");
        }
        cpp_block_begin(gen, "[](const dyn_%d&, frt::DeepCopy&, "
                      "frt::Span span) -> dyn_%d {",
                 dyn_index, dyn_index);
        cpp_expr_stmt(gen, "frt::fail(span, \"E1601\", \"a iterator value cannot be sent between threads; send data, strings, closures, or channels instead\")");
        cpp_block_end_with(gen, "},");
        cpp_block_begin(gen, "[](void*, const void*, int) -> "
                      "frt::JsonOutcome {");
        cpp_expr_stmt(gen, "frt::JsonOutcome out");
        cpp_assign(gen, "out.error", "\"function, iterator, and cell values cannot be reflected to JSON\"");
        cpp_return(gen, "out");
        cpp_block_end(gen);
        cpp_block_end_with(gen, "};");
        cpp_assignf(gen, cpp_format(gen, "%s.vt", temp), "&vt_%s", temp);
        free(methods);
        return temp;
    }
    /* Concrete and abstract modes: entries name impl functions. */
    {
        FreyaIrType *concrete = expr->left->type;
        char *concrete_cpp = cpp_type(gen, concrete);
        const char *concrete_name =
            concrete->kind == FREYA_TYPE_STRUCT ||
                    concrete->kind == FREYA_TYPE_ENUM
                ? concrete->struct_name
                : "value";
        cpp_demand_deepcopy(gen, concrete);
        cpp_demand_tojson(gen, concrete);
        cpp_assignf(gen, cpp_format(gen, "%s.obj", temp), "frt::make_shared_node<%s>(%s)", concrete_cpp, value);
        cpp_assign(gen, cpp_format(gen, "%s.concrete_name", temp), cpp_escape_string(gen, concrete_name,
                                   strlen(concrete_name)));
        cpp_block_begin(gen, "static const dyn_%d::VTable vt_%s = {",
                 dyn_index, temp);
        for (i = 0; i < count; i++) {
            FreyaIrDynVtableEntry *entry =
                (FreyaIrDynVtableEntry *)freya_vec_get(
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
            cpp_block_begin(gen, "[](%s) -> %s {", params.data,
                     cpp_type(gen, methods[i].return_type));
            cpp_expr_stmtf(gen, "%s& self = *static_cast<%s*>(obj)", concrete_cpp, concrete_cpp);
            cpp_assign(gen, cpp_format(gen, "%s copy", concrete_cpp), "self");
            if (methods[i].return_type->kind == FREYA_TYPE_VOID) {
                cpp_expr_stmtf(gen, "fn_%d(copy%s)", fn_index, args.data);
                cpp_assign(gen, "self", "copy");
            } else {
                cpp_expr_stmtf(gen, "auto result = fn_%d(copy%s)", fn_index, args.data);
                cpp_assign(gen, "self", "copy");
                cpp_return(gen, "result");
            }
            cpp_block_end_with(gen, "},");
            cpp_buf_free(&params);
            cpp_buf_free(&args);
        }
        {
            int copy_index = cpp_type_list_index(
                &gen->deepcopy_types, concrete);
            int tojson_index = cpp_type_list_index(
                &gen->tojson_types, concrete);
            cpp_block_begin(gen, "[](const dyn_%d& value, "
                          "frt::DeepCopy& ctx, frt::Span span) -> "
                          "dyn_%d {",
                     dyn_index, dyn_index);
            cpp_expr_stmtf(gen, "dyn_%d out", dyn_index);
            cpp_assign(gen, "out.concrete_name", "value.concrete_name");
            cpp_assign(gen, "out.vt", "value.vt");
            cpp_block_begin(gen, "if (auto found = ctx.lookup(value.obj)) "
                          "{");
            cpp_assign(gen, "out.obj", "found");
            cpp_return(gen, "out");
            cpp_block_end(gen);
            cpp_expr_stmtf(gen, "auto copied = frt::make_shared_node<%s>(copy_%d(*static_cast<const %s*>(value.obj.get()), ctx, span))", concrete_cpp, copy_index, concrete_cpp);
            cpp_expr_stmt(gen, "ctx.remember(value.obj, frt::static_pointer_cast<void>(copied))");
            cpp_assign(gen, "out.obj", "copied");
            cpp_return(gen, "out");
            cpp_block_end_with(gen, "},");
            cpp_block_begin(gen, "[](void* obj, const void*, int depth) "
                          "-> frt::JsonOutcome {");
            cpp_returnf(gen, "tojson_%d(*static_cast<const %s*>(obj), depth)", tojson_index, concrete_cpp);
            cpp_block_end(gen);
        }
        cpp_block_end_with(gen, "};");
        cpp_assignf(gen, cpp_format(gen, "%s.vt", temp), "&vt_%s", temp);
    }
    free(methods);
    return temp;
}

