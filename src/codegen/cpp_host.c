#include "codegen/internal.h"

/* Host function emission: a reachable function registered
   through the embedding API lowers to a wrapper with the
   same signature as any generated function, plus a leading
   call-site span so callback failures report where the VM
   reports them. The wrapper converts arguments to the
   embedding value tree, calls the callback the host program
   registered by name with freya_cpp_register_host, and
   converts the result tree back. Converters are demanded
   per concrete type, like the equality and deep-copy
   helpers, so a recursive struct converts through named
   functions instead of unbounded inline expansion. */

static int host_type_supported(Codegen *gen, FreyaIrType *type,
                               FreyaSpan span) {
    switch (type->kind) {
    case FREYA_TYPE_VOID:
    case FREYA_TYPE_INT:
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
    case FREYA_TYPE_U64:
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_F32:
    case FREYA_TYPE_BOOL:
    case FREYA_TYPE_CHAR:
    case FREYA_TYPE_STRING:
    case FREYA_TYPE_ARRAY:
    case FREYA_TYPE_MAP:
    case FREYA_TYPE_STRUCT:
    case FREYA_TYPE_TUPLE:
        return 1;
    default: {
        char name[256];
        freya_ir_type_name(type, name, sizeof name);
        cpp_error(gen, span,
                  "C++ code generation does not support the "
                  "host function type '%s': host values cross "
                  "as void, int, float, bool, string, array, "
                  "map, struct, or tuple trees",
                  name);
        return 0;
    }
    }
}

void cpp_demand_host(Codegen *gen, FreyaIrType *type,
                     FreyaSpan span) {
    size_t i;
    if (type == NULL) return;
    if (!host_type_supported(gen, type, span)) return;
    if (cpp_type_list_index(&gen->host_types, type) >= 0) {
        return; /* demanded; recursion through this type ends */
    }
    cpp_type_list_add(gen, &gen->host_types, type);
    switch (type->kind) {
    case FREYA_TYPE_ARRAY:
        cpp_demand_host(gen, type->elem, span);
        break;
    case FREYA_TYPE_MAP:
        for (i = 0; i < type->type_args.count; i++) {
            cpp_demand_host(gen,
                            *(FreyaIrType **)freya_vec_get(
                                &type->type_args, i),
                            span);
        }
        break;
    case FREYA_TYPE_TUPLE:
        for (i = 0; i < type->params.count; i++) {
            cpp_demand_host(gen,
                            *(FreyaIrType **)freya_vec_get(
                                &type->params, i),
                            span);
        }
        break;
    case FREYA_TYPE_STRUCT: {
        int index = cpp_find_struct_type(gen, type);
        FreyaIrStructDecl *decl;
        if (index < 0) {
            host_type_supported(gen, type, span);
            cpp_error(gen, span,
                      "C++ code generation cannot find the "
                      "host struct type '%s'",
                      type->struct_name);
            return;
        }
        decl = cpp_struct_at(gen, index);
        for (i = 0; i < decl->fields.count; i++) {
            FreyaIrStructField *field =
                (FreyaIrStructField *)freya_vec_get(&decl->fields,
                                                   i);
            cpp_demand_host(gen, field->type, span);
        }
        break;
    }
    default:
        break;
    }
}

static int host_index(Codegen *gen, FreyaIrType *type) {
    return cpp_type_list_index(&gen->host_types, type);
}

/* The registration table and the extern "C" registration
   entry point. Emitted outside frt_gen, after the runtime
   templates: the table is plain zero-initialized storage so
   host static initializers can register in any order. */
void cpp_emit_host_slots(Codegen *gen) {
    size_t i;
    if (!gen->uses_host) return;
    cpp_line(gen, "namespace frt {");
    cpp_block_begin(gen, "HostSlot* host_slots() {");
    cpp_block_begin(gen, "static HostSlot slots[] = {");
    for (i = 0; i < gen->program->functions.count; i++) {
        FreyaIrFunction *function = cpp_function_at(gen, (int)i);
        if (!gen->function_reachable[i] || !function->is_host) {
            continue;
        }
        cpp_line(gen, "{%s, nullptr, nullptr},",
                 cpp_escape_string(gen, function->name,
                                   strlen(function->name)));
    }
    cpp_block_end_with(gen, "};");
    cpp_return(gen, "slots");
    cpp_block_end(gen);
    cpp_block_begin(gen, "std::size_t host_slot_count() {");
    cpp_return(gen, cpp_format(gen, "%zu", gen->host_slot_count));
    cpp_block_end(gen);
    cpp_line(gen, "} // namespace frt");
    cpp_block_begin(
        gen,
        "extern \"C\" int freya_cpp_register_host("
        "const char* name, FreyaCppHostCallback callback, "
        "void* userdata) {");
    cpp_if_return(gen, "callback == nullptr", "3");
    cpp_if_return(gen, "name == nullptr", "1");
    cpp_block_begin(
        gen,
        "for (std::size_t i = 0; i < frt::host_slot_count(); "
        "i++) {");
    cpp_block_begin(
        gen,
        "if (std::strcmp(frt::host_slots()[i].name, name) "
        "== 0) {");
    cpp_if_return(gen, "frt::host_slots()[i].callback != nullptr",
                  "2");
    cpp_assign(gen, "frt::host_slots()[i].callback", "callback");
    cpp_assign(gen, "frt::host_slots()[i].userdata", "userdata");
    cpp_return(gen, "0");
    cpp_block_end(gen);
    cpp_block_end(gen);
    cpp_return(gen, "1");
    cpp_block_end(gen);
}

void cpp_emit_host_converter_declarations(Codegen *gen) {
    size_t n;
    for (n = 0; n < gen->host_types.count; n++) {
        FreyaIrType *type = gen->host_types.items[n];
        cpp_line(gen,
                 "FreyaCppHostValue host_to_tree_%zu("
                 "const %s& value, int depth, frt::Span span);",
                 n, cpp_storage_type(gen, type));
        cpp_line(gen,
                 "%s host_from_tree_%zu("
                 "const FreyaCppHostValue& tree, int depth, "
                 "frt::Span span);",
                 cpp_storage_type(gen, type), n);
    }
}

static void emit_to_tree(Codegen *gen, FreyaIrType *type) {
    size_t i;
    cpp_expr_stmt(gen, "frt::host_check_depth(depth, span, true)");
    switch (type->kind) {
    case FREYA_TYPE_VOID:
        cpp_return(gen, "frt::host_value(FREYA_CPP_HOST_VOID)");
        break;
    case FREYA_TYPE_INT:
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
    case FREYA_TYPE_CHAR:
        cpp_return(gen,
                   "frt::host_int(static_cast<std::int64_t>(value))");
        break;
    case FREYA_TYPE_U64:
        cpp_return(gen, "frt::host_int(static_cast<std::int64_t>("
                        "value))");
        break;
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_F32:
        cpp_return(gen,
                   "frt::host_float(static_cast<double>(value))");
        break;
    case FREYA_TYPE_BOOL:
        cpp_return(gen, "frt::host_bool(value)");
        break;
    case FREYA_TYPE_STRING:
        cpp_return(gen, "frt::host_string(value)");
        break;
    case FREYA_TYPE_ARRAY: {
        int elem = host_index(gen, type->elem);
        cpp_decl(gen, "FreyaCppHostValue", "out",
                 "frt::host_items(FREYA_CPP_HOST_ARRAY, "
                 "value.items->size())");
        cpp_block_begin(
            gen,
            "for (std::size_t i = 0; i < value.items->size(); "
            "i++) {");
        cpp_assign(gen, "out.items[i]",
                   cpp_format(gen,
                              "host_to_tree_%d((*value.items)[i], "
                              "depth + 1, span)",
                              elem));
        cpp_block_end(gen);
        cpp_return(gen, "out");
        break;
    }
    case FREYA_TYPE_TUPLE:
        cpp_decl(gen, "FreyaCppHostValue", "out",
                 cpp_format(gen,
                            "frt::host_items(FREYA_CPP_HOST_TUPLE, "
                            "%zu)",
                            type->params.count));
        for (i = 0; i < type->params.count; i++) {
            FreyaIrType *elem = *(FreyaIrType **)freya_vec_get(
                &type->params, i);
            cpp_assign(gen, cpp_format(gen, "out.items[%zu]", i),
                       cpp_format(gen,
                                  "host_to_tree_%d("
                                  "std::get<%zu>(value), "
                                  "depth + 1, span)",
                                  host_index(gen, elem), i));
        }
        cpp_return(gen, "out");
        break;
    case FREYA_TYPE_MAP: {
        FreyaIrType *key = *(FreyaIrType **)freya_vec_get(
            &type->type_args, 0);
        FreyaIrType *value_type = *(FreyaIrType **)freya_vec_get(
            &type->type_args, 1);
        cpp_decl(gen, "FreyaCppHostValue", "out",
                 "frt::host_map(value.impl->entries.size())");
        cpp_block_begin(
            gen,
            "for (std::size_t i = 0; "
            "i < value.impl->entries.size(); i++) {");
        cpp_assign(gen, "out.keys[i]",
                   cpp_format(gen,
                              "host_to_tree_%d("
                              "value.impl->entries[i].first, "
                              "depth + 1, span)",
                              host_index(gen, key)));
        cpp_assign(gen, "out.items[i]",
                   cpp_format(gen,
                              "host_to_tree_%d("
                              "value.impl->entries[i].second, "
                              "depth + 1, span)",
                              host_index(gen, value_type)));
        cpp_block_end(gen);
        cpp_return(gen, "out");
        break;
    }
    case FREYA_TYPE_STRUCT: {
        int index = cpp_find_struct_type(gen, type);
        FreyaIrStructDecl *decl = cpp_struct_at(gen, index);
        cpp_decl(gen, "FreyaCppHostValue", "out",
                 cpp_format(gen, "frt::host_struct(%s, %zu)",
                            cpp_escape_string(
                                gen, decl->name,
                                strlen(decl->name)),
                            decl->fields.count));
        for (i = 0; i < decl->fields.count; i++) {
            FreyaIrStructField *field =
                (FreyaIrStructField *)freya_vec_get(&decl->fields,
                                                   i);
            if (decl->fields.count > 0) {
                cpp_assign(gen,
                           cpp_format(gen, "out.field_names[%zu]",
                                      i),
                           cpp_format(gen,
                                      "frt::host_duplicate(%s)",
                                      cpp_escape_string(
                                          gen, field->name,
                                          strlen(field->name))));
            }
            cpp_assign(gen, cpp_format(gen, "out.items[%zu]", i),
                       cpp_format(gen,
                                  "host_to_tree_%d(value.f_%s, "
                                  "depth + 1, span)",
                                  host_index(gen, field->type),
                                  field->name));
        }
        cpp_return(gen, "out");
        break;
    }
    default:
        cpp_return(gen, "frt::host_value(FREYA_CPP_HOST_VOID)");
        break;
    }
}

static void emit_kind_check(Codegen *gen, const char *kind) {
    cpp_block_begin(gen, "if (tree.kind != %s) {", kind);
    cpp_expr_stmt(gen, "frt::host_kind_mismatch(span)");
    cpp_block_end(gen);
}

static void emit_from_tree(Codegen *gen, FreyaIrType *type) {
    size_t i;
    cpp_expr_stmt(gen,
                  "frt::host_check_depth(depth, span, false)");
    switch (type->kind) {
    case FREYA_TYPE_VOID:
        /* The VM accepts any tree for a void result. */
        cpp_return(gen, "frt::Unit{}");
        break;
    case FREYA_TYPE_INT:
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
    case FREYA_TYPE_U64:
    case FREYA_TYPE_CHAR:
        emit_kind_check(gen, "FREYA_CPP_HOST_INT");
        cpp_return(gen, cpp_format(gen, "%s(tree.int_value)",
                                   cpp_type(gen, type)));
        break;
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_F32:
        emit_kind_check(gen, "FREYA_CPP_HOST_FLOAT");
        cpp_return(gen, cpp_format(gen, "%s(tree.float_value)",
                                   cpp_type(gen, type)));
        break;
    case FREYA_TYPE_BOOL:
        emit_kind_check(gen, "FREYA_CPP_HOST_BOOL");
        cpp_return(gen, "tree.bool_value != 0");
        break;
    case FREYA_TYPE_STRING:
        emit_kind_check(gen, "FREYA_CPP_HOST_STRING");
        cpp_return(gen, "std::string(tree.string_value == nullptr "
                        "? \"\" : tree.string_value)");
        break;
    case FREYA_TYPE_ARRAY: {
        int elem = host_index(gen, type->elem);
        emit_kind_check(gen, "FREYA_CPP_HOST_ARRAY");
        cpp_decl(gen, cpp_type(gen, type), "out", NULL);
        cpp_expr_stmt(gen, "out.items->reserve(tree.count)");
        cpp_block_begin(
            gen, "for (std::size_t i = 0; i < tree.count; i++) {");
        cpp_expr_stmt(
            gen, cpp_format(gen,
                            "out.items->push_back("
                            "host_from_tree_%d(tree.items[i], "
                            "depth + 1, span))",
                            elem));
        cpp_block_end(gen);
        cpp_return(gen, "out");
        break;
    }
    case FREYA_TYPE_TUPLE: {
        CppBuf args;
        emit_kind_check(gen, "FREYA_CPP_HOST_TUPLE");
        cpp_block_begin(gen, "if (tree.count != %zu) {",
                        type->params.count);
        cpp_expr_stmt(gen, "frt::host_kind_mismatch(span)");
        cpp_block_end(gen);
        cpp_buf_init(&args);
        for (i = 0; i < type->params.count; i++) {
            FreyaIrType *elem = *(FreyaIrType **)freya_vec_get(
                &type->params, i);
            if (i > 0) cpp_buf_puts(&args, ", ");
            cpp_buf_printf(&args,
                           "host_from_tree_%d(tree.items[%zu], "
                           "depth + 1, span)",
                           host_index(gen, elem), i);
        }
        cpp_return(gen, cpp_format(gen, "%s{%s}",
                                   cpp_type(gen, type), args.data));
        cpp_buf_free(&args);
        break;
    }
    case FREYA_TYPE_MAP: {
        FreyaIrType *key = *(FreyaIrType **)freya_vec_get(
            &type->type_args, 0);
        FreyaIrType *value_type = *(FreyaIrType **)freya_vec_get(
            &type->type_args, 1);
        emit_kind_check(gen, "FREYA_CPP_HOST_MAP");
        cpp_decl(gen, cpp_type(gen, type), "out", NULL);
        cpp_block_begin(
            gen, "for (std::size_t i = 0; i < tree.count; i++) {");
        cpp_expr_stmt(
            gen,
            cpp_format(gen,
                       "out.insert(host_from_tree_%d(tree.keys[i], "
                       "depth + 1, span), "
                       "host_from_tree_%d(tree.items[i], "
                       "depth + 1, span))",
                       host_index(gen, key),
                       host_index(gen, value_type)));
        cpp_block_end(gen);
        cpp_return(gen, "out");
        break;
    }
    case FREYA_TYPE_STRUCT: {
        int index = cpp_find_struct_type(gen, type);
        FreyaIrStructDecl *decl = cpp_struct_at(gen, index);
        emit_kind_check(gen, "FREYA_CPP_HOST_STRUCT");
        cpp_block_begin(gen, "if (tree.count != %zu) {",
                        decl->fields.count);
        cpp_expr_stmt(gen, "frt::host_kind_mismatch(span)");
        cpp_block_end(gen);
        cpp_decl(gen, cpp_type(gen, type), "out", NULL);
        for (i = 0; i < decl->fields.count; i++) {
            FreyaIrStructField *field =
                (FreyaIrStructField *)freya_vec_get(&decl->fields,
                                                   i);
            char *at = cpp_format(gen, "at_%zu", i);
            cpp_decl(gen, "std::size_t", at,
                     cpp_format(gen, "%zu", i));
            cpp_block_begin(gen, "if (tree.field_names != nullptr) {");
            cpp_assign(gen, at, "tree.count");
            cpp_block_begin(
                gen,
                "for (std::size_t j = 0; j < tree.count; j++) {");
            cpp_block_begin(
                gen,
                "if (tree.field_names[j] != nullptr && "
                "std::strcmp(tree.field_names[j], %s) == 0) {",
                cpp_escape_string(gen, field->name,
                                  strlen(field->name)));
            cpp_assign(gen, at, "j");
            cpp_break_stmt(gen);
            cpp_block_end(gen);
            cpp_block_end(gen);
            cpp_block_begin(gen, "if (%s == tree.count) {", at);
            cpp_line(gen,
                     "frt::fail(span, \"embed struct is missing "
                     "a field\");");
            cpp_block_end(gen);
            cpp_block_end(gen);
            cpp_assign(gen, cpp_format(gen, "out.f_%s", field->name),
                       cpp_format(gen,
                                  "host_from_tree_%d("
                                  "tree.items[%s], depth + 1, "
                                  "span)",
                                  host_index(gen, field->type),
                                  at));
        }
        cpp_return(gen, "out");
        break;
    }
    default:
        cpp_return(gen, cpp_format(gen, "%s{}",
                                   cpp_storage_type(gen, type)));
        break;
    }
}

void cpp_emit_host_converter_definitions(Codegen *gen) {
    size_t n;
    for (n = 0; n < gen->host_types.count; n++) {
        FreyaIrType *type = gen->host_types.items[n];
        char name[256];
        freya_ir_type_name(type, name, sizeof name);
        cpp_block_begin(
            gen,
            "FreyaCppHostValue host_to_tree_%zu("
            "const %s& value, int depth, frt::Span span) { "
            "// %s",
            n, cpp_storage_type(gen, type), name);
        emit_to_tree(gen, type);
        cpp_block_end(gen);
        cpp_block_begin(
            gen,
            "%s host_from_tree_%zu("
            "const FreyaCppHostValue& tree, int depth, "
            "frt::Span span) { // %s",
            cpp_storage_type(gen, type), n, name);
        emit_from_tree(gen, type);
        cpp_block_end(gen);
    }
}

void cpp_emit_host_wrapper(Codegen *gen, int index) {
    FreyaIrFunction *function = cpp_function_at(gen, index);
    size_t i;
    size_t slot = 0;
    CppBuf params;
    const char *saved_file = gen->current_file;
    gen->current_file = function->file;
    for (i = 0; i < (size_t)index; i++) {
        FreyaIrFunction *other = cpp_function_at(gen, (int)i);
        if (gen->function_reachable[i] && other->is_host) {
            slot++;
        }
    }
    cpp_buf_init(&params);
    cpp_buf_puts(&params, "frt::Span span");
    for (i = 0; i < function->params.count; i++) {
        FreyaIrParam *param =
            (FreyaIrParam *)freya_vec_get(&function->params, i);
        cpp_buf_printf(&params, ", %s a%zu",
                       cpp_param_type(gen, function, i, param), i);
    }
    cpp_block_begin(gen, "%s fn_%d(%s) { // %s",
                    cpp_type(gen, function->return_type), index,
                    params.data, function->name);
    cpp_buf_free(&params);
    cpp_line(gen, "frt::DepthGuard depth_guard(span);");
    cpp_decl(gen, "frt::HostSlot&", "slot",
             cpp_format(gen, "frt::host_slots()[%zu]", slot));
    cpp_block_begin(gen, "if (slot.callback == nullptr) {");
    cpp_line(gen,
             "frt::fail(span, \"host function is not "
             "registered\");");
    cpp_block_end(gen);
    if (function->params.count > 0) {
        cpp_line(gen, "FreyaCppHostValue args[%zu]{};",
                 function->params.count);
        for (i = 0; i < function->params.count; i++) {
            FreyaIrParam *param =
                (FreyaIrParam *)freya_vec_get(&function->params, i);
            cpp_assign(gen, cpp_format(gen, "args[%zu]", i),
                       cpp_format(gen,
                                  "host_to_tree_%d(a%zu, 0, span)",
                                  host_index(gen, param->type), i));
            cpp_line(gen, "frt::HostTreeGuard guard_%zu(&args[%zu]);",
                     i, i);
        }
    }
    cpp_line(gen, "FreyaCppHostValue result{};");
    cpp_line(gen, "frt::HostTreeGuard result_guard(&result);");
    cpp_line(gen, "char error[512]{};");
    cpp_decl(gen, "int", "status",
             cpp_format(gen,
                        "slot.callback(slot.userdata, %s, %zu, "
                        "&result, error, sizeof error)",
                        function->params.count > 0 ? "args" : "nullptr",
                        function->params.count));
    cpp_block_begin(gen, "if (status != 0) {");
    cpp_line(gen,
             "frt::fail(span, error[0] != '\\0' ? error : "
             "\"host function failed\");");
    cpp_block_end(gen);
    if (function->return_type->kind == FREYA_TYPE_VOID) {
        cpp_expr_stmt(
            gen, cpp_format(gen,
                            "host_from_tree_%d(result, 0, span)",
                            host_index(gen,
                                       function->return_type)));
        cpp_return(gen, NULL);
    } else {
        cpp_return(gen,
                   cpp_format(gen,
                              "host_from_tree_%d(result, 0, span)",
                              host_index(gen,
                                         function->return_type)));
    }
    cpp_block_end(gen);
    gen->current_file = saved_file;
}
