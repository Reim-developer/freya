#include "codegen/internal.h"

/* Generated reflection helpers: field lookup, dynamic calls, JSON
   converters, and the type registry. */

static const char *value_type_name(Codegen *gen, FreyaIrType *type) {
    switch (type->kind) {
    case FREYA_TYPE_VOID: return "void";
    case FREYA_TYPE_INT: return "int";
    case FREYA_TYPE_FLOAT: return "float";
    case FREYA_TYPE_I32: return "i32";
    case FREYA_TYPE_U32: return "u32";
    case FREYA_TYPE_U64: return "u64";
    case FREYA_TYPE_F32: return "f32";
    case FREYA_TYPE_CHAR: return "char";
    case FREYA_TYPE_BOOL: return "bool";
    case FREYA_TYPE_STRING: return "string";
    case FREYA_TYPE_ARRAY: return "array";
    case FREYA_TYPE_STRUCT:
    case FREYA_TYPE_ENUM:
        return type->struct_name;
    case FREYA_TYPE_RANGE: return "range";
    case FREYA_TYPE_FUNCTION: return "function";
    case FREYA_TYPE_TUPLE: return "tuple";
    case FREYA_TYPE_ITERATOR: return "Iterator";
    case FREYA_TYPE_MAP: return "Map";
    case FREYA_TYPE_SET: return "Set";
    case FREYA_TYPE_DYN:
        return cpp_format(gen, "dyn %s", type->struct_name);
    default: return "unknown";
    }
}

void cpp_emit_getfield_definitions(Codegen *gen) {
    size_t n;
    for (n = 0; n < gen->getfield_types.count; n++) {
        FreyaIrType *type = gen->getfield_types.items[n];
        size_t i;
        cpp_block_begin(gen, "frt::JsonOutcome getfield_%zu(%s "
                      "value, const std::string& name) {",
                 n, cpp_const_ref_type(gen, type));
        cpp_expr_stmt(gen, "frt::JsonOutcome out");
        cpp_decl(gen, "int", "depth", "-1");
        if (type->kind == FREYA_TYPE_DYN) {
            cpp_assign(gen, "out.error", "\"dyn values expose trait methods only; fields are not reflected\"");
            cpp_return(gen, "out");
        } else if (type->kind != FREYA_TYPE_STRUCT) {
            cpp_assignf(gen, "out.error", "\"value of type %s has no reflected fields\"", value_type_name(gen, type));
            cpp_return(gen, "out");
        } else {
            int index = cpp_find_struct_type(gen, type);
            FreyaIrStructDecl *decl = cpp_struct_at(gen, index);
            for (i = 0; i < decl->fields.count; i++) {
                FreyaIrStructField *field =
                    (FreyaIrStructField *)freya_vec_get(&decl->fields,
                                                      i);
                cpp_block_begin(gen, "if (name == \"%s\") {", field->name);
                if (!field->is_pub) {
                    cpp_assignf(gen, "out.error", "\"field '%s' of class %s is private; reflection does not bypass visibility\"", field->name, decl->name);
                    cpp_return(gen, "out");
                } else {
                    cpp_demand_tojson(gen, field->type);
                    cpp_return(gen, cpp_tojson_call(
                                 gen, field->type,
                                 cpp_format(gen, "value.f_%s",
                                            field->name)));
                }
                cpp_block_end(gen);
            }
            cpp_assignf(gen, "out.error", "\"type %s has no field '\" + name + \"'\"", decl->name);
            cpp_return(gen, "out");
        }
        cpp_block_end(gen);
    }
}

void cpp_emit_calldyn_definitions(Codegen *gen) {
    size_t n;
    int json_index = cpp_json_value_enum_index(gen);
    for (n = 0; n < gen->calldyn_types.count; n++) {
        FreyaIrType *type = gen->calldyn_types.items[n];
        CppDynMethod *methods = NULL;
        size_t count = 0;
        size_t i;
        if (type->kind == FREYA_TYPE_DYN) {
            count = cpp_dyn_methods(gen, type, &methods);
        }
        cpp_block_begin(gen, "frt::JsonOutcome calldyn_%zu(%s& value, "
                      "const std::string& name, "
                      "const frt::Array<en_%d>& args, "
                      "frt::Span span) {",
                 n, cpp_type(gen, type), json_index);
        cpp_expr_stmt(gen, "frt::JsonOutcome out");
        cpp_expr_stmt(gen, "(void)span");
        if (type->kind != FREYA_TYPE_DYN) {
            cpp_assign(gen, "out.error", "\"reflect_call_dyn expects a dyn trait object as its first argument\"");
            cpp_return(gen, "out");
        } else {
            for (i = 0; i < count; i++) {
                size_t p;
                cpp_block_begin(gen, "if (name == \"%s\") {",
                         methods[i].method->name);
                cpp_block_begin(gen, "if (args.size() != %zu) {",
                         methods[i].param_count);
                cpp_assignf(gen, "out.error", "\"method '%s' expects %zu argument(s), found \" + std::to_string(args.size())", methods[i].method->name, methods[i].param_count);
                cpp_return(gen, "out");
                cpp_block_end(gen);
                for (p = 0; p < methods[i].param_count; p++) {
                    cpp_demand_fromjson(gen,
                                        methods[i].param_types[p]);
                    cpp_line(gen, "%s arg_%zu{};",
                             cpp_storage_type(
                                 gen, methods[i].param_types[p]),
                             p);
                    cpp_block_begin(gen, "{");
                    cpp_expr_stmt(gen, "std::string error");
                    cpp_decl(gen, "int", "depth", "-1");
                    cpp_block_begin(gen,
                             "if (!%s) {",
                             cpp_fromjson_call(
                                 gen, methods[i].param_types[p],
                                 cpp_format(
                                     gen,
                                     "value_to_json((*args.items)"
                                     "[%zu], 0, span)",
                                     p),
                                 cpp_format(gen, "arg_%zu", p)));
                    cpp_assign(gen, "out.error", "error");
                    cpp_return(gen, "out");
                    cpp_block_end(gen);
                    cpp_block_end(gen);
                }
                cpp_block_begin(gen, "try {");
                {
                    CppBuf call;
                    cpp_buf_init(&call);
                    cpp_buf_printf(&call,
                                   "value.vt->m_%zu(value.obj.get()"
                                   ", value.aux",
                                   i);
                    for (p = 0; p < methods[i].param_count; p++) {
                        cpp_buf_printf(&call, ", arg_%zu", p);
                    }
                    cpp_buf_puts(&call, ")");
                    if (methods[i].return_type->kind ==
                        FREYA_TYPE_VOID) {
                        cpp_expr_stmt(gen, call.data);
                        cpp_assign(gen, "out.ok", "true");
                        cpp_return(gen, "out");
                    } else {
                        cpp_demand_tojson(gen,
                                          methods[i].return_type);
                        cpp_expr_stmtf(gen, "auto result = %s", call.data);
                        cpp_decl(gen, "int", "depth", "-1");
                        cpp_return(gen, cpp_tojson_call(
                                     gen, methods[i].return_type,
                                     "result"));
                    }
                    cpp_buf_free(&call);
                }
                cpp_block_reopen(gen, "} catch (const frt::Exit&) {");
                cpp_expr_stmt(gen, "throw");
                cpp_block_reopen(gen, "} catch (const frt::Error&) {");
                cpp_assign(gen, "out.error", "\"dyn method call failed\"");
                cpp_return(gen, "out");
                cpp_block_end(gen);
                cpp_block_end(gen);
            }
            cpp_assignf(gen, "out.error", "\"trait %s has no method '\" + name + \"' to call by name\"", type->struct_name);
            cpp_return(gen, "out");
        }
        cpp_block_end(gen);
        free(methods);
    }
}

void cpp_emit_json_converters(Codegen *gen) {
    int index = cpp_json_value_enum_index(gen);
    if (!gen->uses_json_converters || index < 0) return;
    cpp_block_begin(gen, "en_%d json_to_value(const frt::Json& json) {",
             index);
    cpp_line(gen, "switch (json.kind) {");
    cpp_block_begin(gen, "case frt::Json::Kind::Null:");
    cpp_returnf(gen, "en_%d{0, std::monostate{}}", index);
    gen->indent--;
    cpp_block_begin(gen, "case frt::Json::Kind::Bool:");
    cpp_returnf(gen, "en_%d{1, typename en_%d::Payload(std::in_place_index<1>, json.boolean)}", index, index);
    gen->indent--;
    cpp_block_begin(gen, "case frt::Json::Kind::Number:");
    cpp_returnf(gen, "en_%d{2, typename en_%d::Payload(std::in_place_index<2>, json.number)}", index, index);
    gen->indent--;
    cpp_block_begin(gen, "case frt::Json::Kind::String:");
    cpp_returnf(gen, "en_%d{3, typename en_%d::Payload(std::in_place_index<3>, json.text)}", index, index);
    gen->indent--;
    cpp_block_begin(gen, "case frt::Json::Kind::Array: {");
    cpp_expr_stmtf(gen, "frt::Array<en_%d> items", index);
    cpp_expr_stmt(gen, "items.items->reserve(json.items.size())");
    cpp_block_begin(gen, "for (const auto& item : json.items) {");
    cpp_expr_stmt(gen, "items.items->push_back(json_to_value(item))");
    cpp_block_end(gen);
    cpp_returnf(gen, "en_%d{4, typename en_%d::Payload(std::in_place_index<4>, std::move(items))}", index, index);
    cpp_block_end(gen);
    cpp_block_begin(gen, "case frt::Json::Kind::Object: {");
    cpp_expr_stmtf(gen, "frt::Map<std::string, en_%d> object", index);
    cpp_block_begin(gen, "for (const auto& entry : json.entries) {");
    cpp_expr_stmt(gen, "object.insert(entry.first, json_to_value(entry.second))");
    cpp_block_end(gen);
    cpp_returnf(gen, "en_%d{5, typename en_%d::Payload(std::in_place_index<5>, std::move(object))}", index, index);
    cpp_block_end(gen);
    cpp_line(gen, "}");
    cpp_returnf(gen, "en_%d{0, std::monostate{}}", index);
    cpp_block_end(gen);
    cpp_block_begin(gen, "frt::Json value_to_json(const en_%d& value, "
                  "int depth, frt::Span span) {",
             index);
    cpp_block_begin(gen, "if (depth > 128) {");
    cpp_expr_stmt(gen, "frt::fail(span, \"E1005\", \"JSON value is nested deeper than 128 (or cyclic) and cannot be stringified\")");
    cpp_block_end(gen);
    cpp_line(gen, "switch (value.tag) {");
    cpp_line(gen, "case 0: return frt::Json{};");
    cpp_expr_stmt(gen, "case 1: return frt::Json::make_bool(std::get<1>(value.payload))");
    cpp_expr_stmt(gen, "case 2: return frt::Json::make_number(std::get<2>(value.payload))");
    cpp_expr_stmt(gen, "case 3: return frt::Json::make_string(std::get<3>(value.payload))");
    cpp_block_begin(gen, "case 4: {");
    cpp_expr_stmt(gen, "frt::Json out");
    cpp_assign(gen, "out.kind", "frt::Json::Kind::Array");
    cpp_block_begin(gen, "for (const auto& item : "
                  "*std::get<4>(value.payload).items) {");
    cpp_expr_stmt(gen, "out.items.push_back(value_to_json(item, depth + 1, span))");
    cpp_block_end(gen);
    cpp_return(gen, "out");
    cpp_block_end(gen);
    cpp_block_begin(gen, "case 5: {");
    cpp_expr_stmt(gen, "frt::Json out");
    cpp_assign(gen, "out.kind", "frt::Json::Kind::Object");
    cpp_block_begin(gen, "for (const auto& entry : "
                  "std::get<5>(value.payload).impl->entries) {");
    cpp_expr_stmt(gen, "out.put(entry.first, value_to_json(entry.second, depth + 1, span))");
    cpp_block_end(gen);
    cpp_return(gen, "out");
    cpp_block_end(gen);
    cpp_default_return(gen, cpp_format(gen, "frt::Json{}"));
    cpp_line(gen, "}");
    cpp_block_end(gen);
}

static char *json_string_literal(Codegen *gen, const char *text) {
    if (text == NULL) return freya_arena_strdup(gen->arena, "frt::Json{}");
    return cpp_format(gen, "frt::Json::make_string(%s)",
                      cpp_escape_string(gen, text, strlen(text)));
}


/* Emits `target.put("annotations", ...)` for one registry
   entry, matching the VM type_info JSON shape exactly. */
static void emit_annotations(Codegen *gen, const char *target,
                             const FreyaReflectAnnotation *annotations,
                             size_t count) {
    size_t i;
    cpp_block_begin(gen, "{");
    cpp_expr_stmt(gen, "frt::Json list");
    cpp_assign(gen, "list.kind", "frt::Json::Kind::Array");
    for (i = 0; i < count; i++) {
        size_t a;
        cpp_block_begin(gen, "{");
        cpp_expr_stmt(gen, "frt::Json entry");
        cpp_assign(gen, "entry.kind", "frt::Json::Kind::Object");
        cpp_expr_stmtf(gen, "entry.put(\"name\", %s)",
                       json_string_literal(gen, annotations[i].name));
        cpp_block_begin(gen, "{");
        cpp_expr_stmt(gen, "frt::Json arguments");
        cpp_assign(gen, "arguments.kind",
                   "frt::Json::Kind::Object");
        for (a = 0; a < annotations[i].arg_count; a++) {
            const FreyaReflectAnnotationArg *arg =
                &annotations[i].args[a];
            char *value;
            switch ((FreyaAnnotationConstKind)arg->kind) {
            case FREYA_ANNOTATION_CONST_STRING:
            case FREYA_ANNOTATION_CONST_NAME:
                value = json_string_literal(
                    gen, arg->text == NULL ? "" : arg->text);
                break;
            case FREYA_ANNOTATION_CONST_INT:
                value = cpp_format(
                    gen, "frt::Json::make_number(%lld.0)",
                    (long long)arg->int_value);
                break;
            case FREYA_ANNOTATION_CONST_FLOAT:
                value = cpp_format(
                    gen, "frt::Json::make_number(%.17g)",
                    arg->float_value);
                break;
            case FREYA_ANNOTATION_CONST_BOOL:
                value = cpp_format(
                    gen, "frt::Json::make_bool(%s)",
                    arg->bool_value ? "true" : "false");
                break;
            default:
                value = freya_arena_strdup(gen->arena, "frt::Json{}");
                break;
            }
            cpp_expr_stmtf(gen, "arguments.put(\"%s\", %s)",
                           arg->name, value);
        }
        cpp_expr_stmt(gen,
                      "entry.put(\"arguments\", "
                      "std::move(arguments))");
        cpp_block_end(gen);
        cpp_expr_stmt(gen, "list.items.push_back(std::move(entry))");
        cpp_block_end(gen);
    }
    cpp_expr_stmtf(gen, "%s.put(\"annotations\", std::move(list))",
                   target);
    cpp_block_end(gen);
}

void cpp_emit_reflect_registry(Codegen *gen) {
    size_t i;
    if (!gen->uses_reflect_registry) return;
    cpp_block_begin(gen, "frt::Array<std::string> reflect_type_names() {");
    cpp_decl(gen, "frt::Array<std::string>", "names", NULL);
    for (i = 0; i < gen->registry.count; i++) {
        cpp_expr_stmtf(gen, "names.items->push_back(%s)", cpp_escape_string(gen, gen->registry.types[i].name,
                                   strlen(gen->registry.types[i]
                                              .name)));
    }
    cpp_return(gen, "names");
    cpp_block_end(gen);
    cpp_block_begin(gen, "frt::Json reflect_type_info(const std::string& "
                  "name) {");
    /* Exact name first, then a unique unqualified name, matching
       the VM registry lookup. */
    cpp_decl(gen, "int", "found", "-1");
    cpp_decl(gen, "int", "unqualified", "-1");
    cpp_decl(gen, "int", "unqualified_count", "0");
    cpp_block_begin(gen, "static const char* names[] = {");
    for (i = 0; i < gen->registry.count; i++) {
        cpp_line(gen, "%s,",
                 cpp_escape_string(gen, gen->registry.types[i].name,
                                   strlen(gen->registry.types[i]
                                              .name)));
    }
    if (gen->registry.count == 0) cpp_line(gen, "\"\",");
    cpp_block_end_with(gen, "};");
    cpp_block_begin(gen, "for (int i = 0; i < %zu; i++) {",
             gen->registry.count);
    cpp_expr_stmt(gen, "if (name == names[i]) found = i");
    cpp_expr_stmt(gen, "std::string full = names[i]");
    cpp_expr_stmt(gen, "std::size_t dot = full.rfind('.')");
    cpp_expr_stmt(gen, "std::string bare = dot == std::string::npos ? full : full.substr(dot + 1)");
    cpp_block_begin(gen, "if (name == bare) {");
    cpp_assign(gen, "unqualified", "i");
    cpp_expr_stmt(gen, "unqualified_count++");
    cpp_block_end(gen);
    cpp_block_end(gen);
    cpp_block_begin(gen, "if (found < 0 && unqualified_count == 1) {");
    cpp_assign(gen, "found", "unqualified");
    cpp_block_end(gen);
    cpp_expr_stmt(gen, "frt::Json out");
    cpp_line(gen, "switch (found) {");
    for (i = 0; i < gen->registry.count; i++) {
        FreyaReflectType *type = &gen->registry.types[i];
        size_t j;
        cpp_block_begin(gen, "case %zu: {", i);
        cpp_assign(gen, "out.kind", "frt::Json::Kind::Object");
        cpp_expr_stmtf(gen, "out.put(\"name\", %s)", json_string_literal(gen, type->name));
        cpp_expr_stmtf(gen, "out.put(\"kind\", %s)", json_string_literal(gen, type->kind));
        cpp_expr_stmtf(gen, "out.put(\"is_public\", frt::Json::make_bool(%s))", type->is_pub ? "true" : "false");
        cpp_block_begin(gen, "{");
        cpp_expr_stmt(gen, "frt::Json list");
        cpp_assign(gen, "list.kind", "frt::Json::Kind::Array");
        for (j = 0; j < type->type_param_count; j++) {
            cpp_expr_stmtf(gen, "list.items.push_back(%s)", json_string_literal(gen,
                                         type->type_params[j]));
        }
        cpp_expr_stmt(gen, "out.put(\"type_params\", std::move(list))");
        cpp_block_end(gen);
        cpp_block_begin(gen, "{");
        cpp_expr_stmt(gen, "frt::Json list");
        cpp_assign(gen, "list.kind", "frt::Json::Kind::Array");
        for (j = 0; j < type->field_count; j++) {
            cpp_block_begin(gen, "{");
            cpp_expr_stmt(gen, "frt::Json entry");
            cpp_assign(gen, "entry.kind", "frt::Json::Kind::Object");
            cpp_expr_stmtf(gen, "entry.put(\"name\", %s)", json_string_literal(gen, type->fields[j].name));
            cpp_expr_stmtf(gen, "entry.put(\"type_name\", %s)", json_string_literal(
                         gen, type->fields[j].type_name));
            cpp_expr_stmtf(gen, "entry.put(\"is_public\", frt::Json::make_bool(%s))", type->fields[j].is_pub ? "true" : "false");
            emit_annotations(gen, "entry", type->fields[j].annotations,
                             type->fields[j].annotation_count);
            cpp_expr_stmt(gen, "list.items.push_back(std::move(entry))");
            cpp_block_end(gen);
        }
        cpp_expr_stmt(gen, "out.put(\"fields\", std::move(list))");
        cpp_block_end(gen);
        cpp_block_begin(gen, "{");
        cpp_expr_stmt(gen, "frt::Json list");
        cpp_assign(gen, "list.kind", "frt::Json::Kind::Array");
        for (j = 0; j < type->method_count; j++) {
            FreyaReflectMethod *method = &type->methods[j];
            size_t p;
            cpp_block_begin(gen, "{");
            cpp_expr_stmt(gen, "frt::Json entry");
            cpp_assign(gen, "entry.kind", "frt::Json::Kind::Object");
            cpp_expr_stmtf(gen, "entry.put(\"name\", %s)", json_string_literal(gen, method->name));
            cpp_expr_stmtf(gen, "entry.put(\"signature\", %s)", json_string_literal(gen, method->signature));
            cpp_expr_stmtf(gen, "entry.put(\"declaring_trait\", %s)", json_string_literal(gen,
                                         method->declaring_trait));
            cpp_block_begin(gen, "{");
            cpp_expr_stmt(gen, "frt::Json params");
            cpp_assign(gen, "params.kind", "frt::Json::Kind::Array");
            for (p = 0; p < method->param_count; p++) {
                cpp_expr_stmtf(gen, "params.items.push_back(%s)", json_string_literal(
                             gen, method->param_type_names[p]));
            }
            cpp_expr_stmt(gen, "entry.put(\"param_type_names\", std::move(params))");
            cpp_block_end(gen);
            cpp_expr_stmtf(gen, "entry.put(\"return_type_name\", %s)", json_string_literal(
                         gen, method->return_type_name));
            cpp_expr_stmtf(gen, "entry.put(\"is_public\", frt::Json::make_bool(%s))", method->is_pub ? "true" : "false");
            cpp_expr_stmtf(gen, "entry.put(\"is_static\", frt::Json::make_bool(%s))", method->is_static ? "true" : "false");
            cpp_expr_stmtf(gen, "entry.put(\"is_property\", frt::Json::make_bool(%s))", method->is_property ? "true" : "false");
            cpp_expr_stmtf(gen, "entry.put(\"is_property_setter\", frt::Json::make_bool(%s))", method->is_property_setter ? "true" : "false");
            cpp_expr_stmtf(gen, "entry.put(\"is_constructor\", frt::Json::make_bool(%s))", method->is_constructor ? "true" : "false");
            cpp_expr_stmtf(gen, "entry.put(\"mutable_self\", frt::Json::make_bool(%s))", method->mutable_self ? "true" : "false");
            cpp_expr_stmtf(gen, "entry.put(\"has_default\", frt::Json::make_bool(%s))", method->has_default ? "true" : "false");
            emit_annotations(gen, "entry", method->annotations,
                             method->annotation_count);
            cpp_expr_stmt(gen, "list.items.push_back(std::move(entry))");
            cpp_block_end(gen);
        }
        cpp_expr_stmt(gen, "out.put(\"methods\", std::move(list))");
        cpp_block_end(gen);
        cpp_block_begin(gen, "{");
        cpp_expr_stmt(gen, "frt::Json list");
        cpp_assign(gen, "list.kind", "frt::Json::Kind::Array");
        for (j = 0; j < type->variant_count; j++) {
            cpp_block_begin(gen, "{");
            cpp_expr_stmt(gen, "frt::Json entry");
            cpp_assign(gen, "entry.kind", "frt::Json::Kind::Object");
            cpp_expr_stmtf(gen, "entry.put(\"name\", %s)", json_string_literal(gen,
                                         type->variants[j].name));
            cpp_expr_stmtf(gen, "entry.put(\"payload_type_name\", %s)", json_string_literal(
                         gen, type->variants[j].payload_type_name));
            emit_annotations(gen, "entry",
                             type->variants[j].annotations,
                             type->variants[j].annotation_count);
            cpp_expr_stmt(gen, "list.items.push_back(std::move(entry))");
            cpp_block_end(gen);
        }
        cpp_expr_stmt(gen, "out.put(\"variants\", std::move(list))");
        cpp_block_end(gen);
        cpp_block_begin(gen, "{");
        cpp_expr_stmt(gen, "frt::Json list");
        cpp_assign(gen, "list.kind", "frt::Json::Kind::Array");
        for (j = 0; j < type->supertrait_count; j++) {
            cpp_expr_stmtf(gen, "list.items.push_back(%s)", json_string_literal(gen,
                                         type->supertraits[j]));
        }
        cpp_expr_stmt(gen, "out.put(\"supertraits\", std::move(list))");
        cpp_block_end(gen);
        cpp_block_begin(gen, "{");
        cpp_expr_stmt(gen, "frt::Json list");
        cpp_assign(gen, "list.kind", "frt::Json::Kind::Array");
        for (j = 0; j < type->implemented_trait_count; j++) {
            cpp_expr_stmtf(gen, "list.items.push_back(%s)", json_string_literal(
                         gen, type->implemented_traits[j]));
        }
        cpp_expr_stmt(gen, "out.put(\"implemented_traits\", std::move(list))");
        cpp_block_end(gen);
        emit_annotations(gen, "out", type->annotations,
                         type->annotation_count);
        cpp_break_stmt(gen);
        cpp_block_end(gen);
    }
    cpp_expr_stmt(gen, "default: break");
    cpp_line(gen, "}");
    cpp_return(gen, "out");
    cpp_block_end(gen);
}

/* ----------------------------------------------------------------
   Function bodies and program assembly. Bodies are generated
   first into their own buffers so helper demand discovered while
   lowering is known before declarations are emitted.
   ---------------------------------------------------------------- */

