#include "codegen/internal.h"

/* Generated per-type helpers: structural equality, display, hash, and
   deep copy. */

int cpp_json_value_enum_index(Codegen *gen) {
    return cpp_find_enum(gen, "JsonValue");
}

void cpp_emit_helper_declarations(Codegen *gen) {
    size_t i;
    for (i = 0; i < gen->eq_types.count; i++) {
        cpp_line(gen, "bool eq_%zu(const %s& a, const %s& b, "
                      "int depth);",
                 i, cpp_type(gen, gen->eq_types.items[i]),
                 cpp_type(gen, gen->eq_types.items[i]));
    }
    for (i = 0; i < gen->display_types.count; i++) {
        cpp_line(gen, "void display_%zu(frt::Display& out, "
                      "const %s& value, int depth);",
                 i, cpp_type(gen, gen->display_types.items[i]));
    }
    for (i = 0; i < gen->deepcopy_types.count; i++) {
        cpp_line(gen, "%s copy_%zu(const %s& value, "
                      "frt::DeepCopy& ctx, frt::Span span);",
                 cpp_type(gen, gen->deepcopy_types.items[i]), i,
                 cpp_type(gen, gen->deepcopy_types.items[i]));
    }
    for (i = 0; i < gen->tojson_types.count; i++) {
        cpp_line(gen, "frt::JsonOutcome tojson_%zu(const %s& value, "
                      "int depth);",
                 i, cpp_type(gen, gen->tojson_types.items[i]));
    }
    for (i = 0; i < gen->fromjson_types.count; i++) {
        cpp_line(gen, "bool fromjson_%zu(const frt::Json& json, "
                      "%s& out, int depth, std::string& error);",
                 i, cpp_storage_type(gen, gen->fromjson_types.items[i]));
    }
    for (i = 0; i < gen->getfield_types.count; i++) {
        cpp_line(gen, "frt::JsonOutcome getfield_%zu(const %s& "
                      "value, const std::string& name);",
                 i, cpp_type(gen, gen->getfield_types.items[i]));
    }
    for (i = 0; i < gen->calldyn_types.count; i++) {
        int json_index = cpp_json_value_enum_index(gen);
        cpp_line(gen, "frt::JsonOutcome calldyn_%zu(%s& value, "
                      "const std::string& name, "
                      "const frt::Array<en_%d>& args, "
                      "frt::Span span);",
                 i, cpp_type(gen, gen->calldyn_types.items[i]),
                 json_index);
    }
    if (gen->uses_json_converters) {
        int json_index = cpp_json_value_enum_index(gen);
        cpp_line(gen, "en_%d json_to_value(const frt::Json& json);",
                 json_index);
        cpp_line(gen, "frt::Json value_to_json(const en_%d& value, "
                      "int depth, frt::Span span);",
                 json_index);
    }
    if (gen->uses_reflect_registry) {
        cpp_line(gen, "frt::Array<std::string> "
                      "reflect_type_names();");
        cpp_line(gen, "frt::Json reflect_type_info(const "
                      "std::string& name);");
    }
}

static char *eq_call(Codegen *gen, FreyaIrType *type, const char *a,
                     const char *b) {
    int index = cpp_type_list_index(&gen->eq_types, type);
    if (index < 0) {
        return cpp_format(gen, "(%s == %s)", a, b);
    }
    return cpp_format(gen, "eq_%d(%s, %s, depth + 1)", index, a, b);
}

void cpp_emit_eq_definitions(Codegen *gen) {
    size_t n;
    for (n = 0; n < gen->eq_types.count; n++) {
        FreyaIrType *type = gen->eq_types.items[n];
        size_t i;
        cpp_block_begin(gen, "bool eq_%zu(const %s& a, const %s& b, "
                      "int depth) {",
                 n, cpp_type(gen, type), cpp_type(gen, type));
        cpp_line(gen, "if (depth > 64) return false;");
        switch (type->kind) {
        case FREYA_TYPE_ARRAY:
            cpp_line(gen, "if (a.size() != b.size()) return false;");
            cpp_block_begin(gen, "for (std::size_t i = 0; i < "
                          "a.items->size(); i++) {");
            cpp_line(gen, "if (!%s) return false;",
                     eq_call(gen, type->elem, "(*a.items)[i]",
                             "(*b.items)[i]"));
            cpp_block_end(gen);
            cpp_line(gen, "return true;");
            break;
        case FREYA_TYPE_TUPLE: {
            CppBuf cond;
            cpp_buf_init(&cond);
            cpp_buf_puts(&cond, "return ");
            if (type->params.count == 0) cpp_buf_puts(&cond, "true");
            for (i = 0; i < type->params.count; i++) {
                if (i > 0) cpp_buf_puts(&cond, " && ");
                cpp_buf_puts(
                    &cond,
                    eq_call(gen,
                            *(FreyaIrType **)freya_vec_get(
                                &type->params, i),
                            cpp_format(gen, "std::get<%zu>(a)", i),
                            cpp_format(gen, "std::get<%zu>(b)", i)));
            }
            cpp_buf_puts(&cond, ";");
            cpp_line(gen, "%s", cond.data);
            cpp_buf_free(&cond);
            break;
        }
        case FREYA_TYPE_STRUCT: {
            int index = cpp_find_struct_type(gen, type);
            FreyaIrStructDecl *decl = cpp_struct_at(gen, index);
            CppBuf cond;
            cpp_buf_init(&cond);
            cpp_buf_puts(&cond, "return ");
            if (decl->fields.count == 0) cpp_buf_puts(&cond, "true");
            for (i = 0; i < decl->fields.count; i++) {
                FreyaIrStructField *field =
                    (FreyaIrStructField *)freya_vec_get(&decl->fields,
                                                      i);
                if (i > 0) cpp_buf_puts(&cond, " && ");
                cpp_buf_puts(&cond,
                             eq_call(gen, field->type,
                                     cpp_format(gen, "a.f_%s",
                                                field->name),
                                     cpp_format(gen, "b.f_%s",
                                                field->name)));
            }
            cpp_buf_puts(&cond, ";");
            cpp_line(gen, "%s", cond.data);
            cpp_buf_free(&cond);
            break;
        }
        case FREYA_TYPE_ENUM: {
            int index = cpp_find_enum_type(gen, type);
            FreyaIrEnumDecl *decl = cpp_enum_at(gen, index);
            cpp_line(gen, "if (a.tag != b.tag) return false;");
            cpp_line(gen, "switch (a.tag) {");
            for (i = 0; i < decl->variants.count; i++) {
                FreyaIrEnumVariant *variant =
                    (FreyaIrEnumVariant *)freya_vec_get(&decl->variants,
                                                      i);
                if (variant->payload == NULL ||
                    variant->payload->kind == FREYA_TYPE_VOID) {
                    cpp_line(gen, "case %zu: return true;", i);
                } else {
                    cpp_line(gen, "case %zu: return %s;", i,
                             eq_call(gen, variant->payload,
                                     cpp_format(gen,
                                                "std::get<%zu>("
                                                "a.payload)",
                                                i),
                                     cpp_format(gen,
                                                "std::get<%zu>("
                                                "b.payload)",
                                                i)));
                }
            }
            cpp_line(gen, "default: return false;");
            cpp_line(gen, "}");
            break;
        }
        case FREYA_TYPE_MAP: {
            FreyaIrType *value =
                *(FreyaIrType **)freya_vec_get(&type->type_args, 1);
            cpp_line(gen, "if (a.size() != b.size()) return false;");
            cpp_block_begin(gen, "for (const auto& entry : "
                          "a.impl->entries) {");
            cpp_line(gen, "auto found = b.get(entry.first);");
            cpp_block_begin(gen, "if (!found.has_value() || !%s) {",
                     eq_call(gen, value, "entry.second", "*found"));
            cpp_line(gen, "return false;");
            cpp_block_end(gen);
            cpp_block_end(gen);
            cpp_line(gen, "return true;");
            break;
        }
        case FREYA_TYPE_SET:
            cpp_line(gen, "if (a.size() != b.size()) return false;");
            cpp_block_begin(gen, "for (const auto& entry : "
                          "a.impl->entries) {");
            cpp_line(gen, "if (!b.contains(entry)) return false;");
            cpp_block_end(gen);
            cpp_line(gen, "return true;");
            break;
        case FREYA_TYPE_VOID:
            cpp_line(gen, "return true;");
            break;
        default:
            cpp_line(gen, "return a == b;");
            break;
        }
        cpp_block_end(gen);
    }
}

static char *display_call(Codegen *gen, FreyaIrType *type,
                          const char *value) {
    int index = cpp_type_list_index(&gen->display_types, type);
    if (index < 0) {
        return cpp_format(gen, "out.append(frt::format_scalar(%s))",
                          value);
    }
    return cpp_format(gen, "display_%d(out, %s, depth + 1)", index,
                      value);
}

void cpp_emit_display_definitions(Codegen *gen) {
    size_t n;
    for (n = 0; n < gen->display_types.count; n++) {
        FreyaIrType *type = gen->display_types.items[n];
        size_t i;
        cpp_block_begin(gen, "void display_%zu(frt::Display& out, "
                      "const %s& value, int depth) {",
                 n, cpp_type(gen, type));
        cpp_line(gen, "if (out.truncated) return;");
        cpp_block_begin(gen, "if (depth > 16) {");
        cpp_line(gen, "out.append(\"...\");");
        cpp_line(gen, "return;");
        cpp_block_end(gen);
        switch (type->kind) {
        case FREYA_TYPE_STRING:
            cpp_line(gen, "out.quoted(value);");
            break;
        case FREYA_TYPE_CHAR:
            cpp_line(gen, "out.append(\"'\");");
            cpp_line(gen, "out.append(frt::char_string(value));");
            cpp_line(gen, "out.append(\"'\");");
            break;
        case FREYA_TYPE_RANGE:
            cpp_line(gen, "out.append(std::to_string(value.start) + "
                          "(value.inclusive ? \"..=\" : \"..\") + "
                          "std::to_string(value.end));");
            break;
        case FREYA_TYPE_ARRAY:
            cpp_line(gen, "out.append(\"[\");");
            cpp_block_begin(gen, "for (std::size_t i = 0; i < "
                          "value.items->size(); i++) {");
            cpp_line(gen, "if (i > 0) out.append(\", \");");
            cpp_line(gen, "%s;",
                     display_call(gen, type->elem,
                                  "(*value.items)[i]"));
            cpp_line(gen, "if (out.truncated) return;");
            cpp_block_end(gen);
            cpp_line(gen, "out.append(\"]\");");
            break;
        case FREYA_TYPE_TUPLE:
            cpp_line(gen, "out.append(\"(\");");
            for (i = 0; i < type->params.count; i++) {
                if (i > 0) cpp_line(gen, "out.append(\", \");");
                cpp_line(gen, "%s;",
                         display_call(
                             gen,
                             *(FreyaIrType **)freya_vec_get(
                                 &type->params, i),
                             cpp_format(gen, "std::get<%zu>(value)",
                                        i)));
            }
            if (type->params.count == 1) {
                cpp_line(gen, "out.append(\",\");");
            }
            cpp_line(gen, "out.append(\")\");");
            break;
        case FREYA_TYPE_STRUCT: {
            int index = cpp_find_struct_type(gen, type);
            FreyaIrStructDecl *decl = cpp_struct_at(gen, index);
            const char *name = decl->name;
            const char *dot = strrchr(name, '.');
            cpp_line(gen, "out.append(%s);",
                     cpp_escape_string(gen,
                                       dot != NULL ? dot + 1 : name,
                                       strlen(dot != NULL ? dot + 1
                                                          : name)));
            cpp_line(gen, "out.append(\" { \");");
            for (i = 0; i < decl->fields.count; i++) {
                FreyaIrStructField *field =
                    (FreyaIrStructField *)freya_vec_get(&decl->fields,
                                                      i);
                if (i > 0) cpp_line(gen, "out.append(\", \");");
                cpp_line(gen, "out.append(\"%s: \");", field->name);
                cpp_line(gen, "%s;",
                         display_call(gen, field->type,
                                      cpp_format(gen, "value.f_%s",
                                                 field->name)));
            }
            cpp_line(gen, "out.append(\" }\");");
            break;
        }
        case FREYA_TYPE_ENUM: {
            int index = cpp_find_enum_type(gen, type);
            FreyaIrEnumDecl *decl = cpp_enum_at(gen, index);
            cpp_line(gen, "switch (value.tag) {");
            for (i = 0; i < decl->variants.count; i++) {
                FreyaIrEnumVariant *variant =
                    (FreyaIrEnumVariant *)freya_vec_get(&decl->variants,
                                                      i);
                cpp_block_begin(gen, "case %zu:", i);
                cpp_line(gen, "out.append(\"%s\");", variant->name);
                if (variant->payload != NULL &&
                    variant->payload->kind != FREYA_TYPE_VOID) {
                    cpp_line(gen, "out.append(\"(\");");
                    cpp_line(gen, "%s;",
                             display_call(
                                 gen, variant->payload,
                                 cpp_format(gen,
                                            "std::get<%zu>("
                                            "value.payload)",
                                            i)));
                    cpp_line(gen, "out.append(\")\");");
                }
                cpp_line(gen, "break;");
                gen->indent--;
            }
            cpp_line(gen, "default: break;");
            cpp_line(gen, "}");
            break;
        }
        case FREYA_TYPE_MAP: {
            FreyaIrType *key =
                *(FreyaIrType **)freya_vec_get(&type->type_args, 0);
            FreyaIrType *value_type =
                *(FreyaIrType **)freya_vec_get(&type->type_args, 1);
            cpp_line(gen, "out.append(\"{\");");
            cpp_block_begin(gen, "for (std::size_t i = 0; i < "
                          "value.impl->entries.size(); i++) {");
            cpp_line(gen, "if (i > 0) out.append(\", \");");
            cpp_line(gen, "%s;",
                     display_call(gen, key,
                                  "value.impl->entries[i].first"));
            cpp_line(gen, "out.append(\": \");");
            cpp_line(gen, "%s;",
                     display_call(gen, value_type,
                                  "value.impl->entries[i].second"));
            cpp_line(gen, "if (out.truncated) return;");
            cpp_block_end(gen);
            cpp_line(gen, "out.append(\"}\");");
            break;
        }
        case FREYA_TYPE_SET: {
            FreyaIrType *elem =
                *(FreyaIrType **)freya_vec_get(&type->type_args, 0);
            cpp_line(gen, "out.append(\"{\");");
            cpp_block_begin(gen, "for (std::size_t i = 0; i < "
                          "value.impl->entries.size(); i++) {");
            cpp_line(gen, "if (i > 0) out.append(\", \");");
            cpp_line(gen, "%s;",
                     display_call(gen, elem,
                                  "value.impl->entries[i]"));
            cpp_line(gen, "if (out.truncated) return;");
            cpp_block_end(gen);
            cpp_line(gen, "out.append(\"}\");");
            break;
        }
        case FREYA_TYPE_VOID:
            cpp_line(gen, "out.append(\"void\");");
            break;
        default:
            cpp_line(gen, "out.append(frt::format_scalar(value));");
            break;
        }
        cpp_block_end(gen);
    }
}

static char *hash_call(Codegen *gen, FreyaIrType *type,
                       const char *value) {
    int index = cpp_type_list_index(&gen->hash_types, type);
    if (index < 0) {
        return cpp_format(gen, "frt::hash_scalar(%s)", value);
    }
    return cpp_format(gen, "hash_%d{}(%s)", index, value);
}

void cpp_emit_hash_definitions(Codegen *gen) {
    size_t n;
    for (n = 0; n < gen->hash_types.count; n++) {
        FreyaIrType *type = gen->hash_types.items[n];
        size_t i;
        cpp_block_begin(gen, "std::size_t hash_%zu::operator()(const %s& "
                      "value) const {",
                 n, cpp_type(gen, type));
        switch (type->kind) {
        case FREYA_TYPE_RANGE:
            cpp_line(gen, "return frt::hash_scalar(value);");
            break;
        case FREYA_TYPE_TUPLE: {
            cpp_line(gen, "std::size_t seed = 0;");
            for (i = 0; i < type->params.count; i++) {
                cpp_line(gen, "seed = frt::hash_combine(seed, %s);",
                         hash_call(
                             gen,
                             *(FreyaIrType **)freya_vec_get(
                                 &type->params, i),
                             cpp_format(gen, "std::get<%zu>(value)",
                                        i)));
            }
            cpp_line(gen, "return seed;");
            break;
        }
        case FREYA_TYPE_ENUM: {
            int index = cpp_find_enum_type(gen, type);
            FreyaIrEnumDecl *decl = cpp_enum_at(gen, index);
            cpp_line(gen, "std::size_t seed = frt::hash_scalar("
                          "value.tag);");
            cpp_line(gen, "switch (value.tag) {");
            for (i = 0; i < decl->variants.count; i++) {
                FreyaIrEnumVariant *variant =
                    (FreyaIrEnumVariant *)freya_vec_get(&decl->variants,
                                                      i);
                if (variant->payload == NULL ||
                    variant->payload->kind == FREYA_TYPE_VOID) {
                    cpp_line(gen, "case %zu: break;", i);
                } else {
                    cpp_line(gen,
                             "case %zu: seed = frt::hash_combine("
                             "seed, %s); break;",
                             i,
                             hash_call(gen, variant->payload,
                                       cpp_format(
                                           gen,
                                           "std::get<%zu>("
                                           "value.payload)",
                                           i)));
                }
            }
            cpp_line(gen, "default: break;");
            cpp_line(gen, "}");
            cpp_line(gen, "return seed;");
            break;
        }
        default:
            cpp_line(gen, "return frt::hash_scalar(value);");
            break;
        }
        cpp_block_end(gen);
        cpp_block_begin(gen, "bool eqh_%zu::operator()(const %s& a, "
                      "const %s& b) const {",
                 n, cpp_type(gen, type), cpp_type(gen, type));
        {
            int eq_index = cpp_type_list_index(&gen->eq_types, type);
            if (eq_index >= 0) {
                cpp_line(gen, "return eq_%d(a, b, 0);", eq_index);
            } else {
                cpp_line(gen, "return a == b;");
            }
        }
        cpp_block_end(gen);
    }
}

static char *copy_call(Codegen *gen, FreyaIrType *type,
                       const char *value) {
    int index = cpp_type_list_index(&gen->deepcopy_types, type);
    if (index < 0) return freya_arena_strdup(gen->arena, value);
    return cpp_format(gen, "copy_%d(%s, ctx, span)", index, value);
}

void cpp_emit_deepcopy_definitions(Codegen *gen) {
    size_t n;
    for (n = 0; n < gen->deepcopy_types.count; n++) {
        FreyaIrType *type = gen->deepcopy_types.items[n];
        size_t i;
        cpp_block_begin(gen, "%s copy_%zu(const %s& value, "
                      "frt::DeepCopy& ctx, frt::Span span) {",
                 cpp_type(gen, type), n, cpp_type(gen, type));
        switch (type->kind) {
        case FREYA_TYPE_ARRAY:
            cpp_block_begin(gen, "if (auto found = ctx.lookup(value.items)) "
                          "{");
            cpp_line(gen, "%s out;", cpp_type(gen, type));
            cpp_line(gen, "out.items = found;");
            cpp_line(gen, "return out;");
            cpp_block_end(gen);
            cpp_line(gen, "%s out;", cpp_type(gen, type));
            cpp_line(gen, "ctx.remember(value.items, out.items);");
            cpp_line(gen, "out.items->reserve(value.items->size());");
            cpp_block_begin(gen, "for (const auto& item : *value.items) {");
            cpp_line(gen, "out.items->push_back(%s);",
                     copy_call(gen, type->elem, "item"));
            cpp_block_end(gen);
            cpp_line(gen, "return out;");
            break;
        case FREYA_TYPE_MAP: {
            FreyaIrType *key =
                *(FreyaIrType **)freya_vec_get(&type->type_args, 0);
            FreyaIrType *value_type =
                *(FreyaIrType **)freya_vec_get(&type->type_args, 1);
            cpp_block_begin(gen, "if (auto found = ctx.lookup(value.impl)) "
                          "{");
            cpp_line(gen, "%s out;", cpp_type(gen, type));
            cpp_line(gen, "out.impl = found;");
            cpp_line(gen, "return out;");
            cpp_block_end(gen);
            cpp_line(gen, "%s out;", cpp_type(gen, type));
            cpp_line(gen, "ctx.remember(value.impl, out.impl);");
            cpp_block_begin(gen, "for (const auto& entry : "
                          "value.impl->entries) {");
            cpp_line(gen, "out.insert(%s, %s);",
                     copy_call(gen, key, "entry.first"),
                     copy_call(gen, value_type, "entry.second"));
            cpp_block_end(gen);
            cpp_line(gen, "return out;");
            break;
        }
        case FREYA_TYPE_SET: {
            FreyaIrType *elem =
                *(FreyaIrType **)freya_vec_get(&type->type_args, 0);
            cpp_block_begin(gen, "if (auto found = ctx.lookup(value.impl)) "
                          "{");
            cpp_line(gen, "%s out;", cpp_type(gen, type));
            cpp_line(gen, "out.impl = found;");
            cpp_line(gen, "return out;");
            cpp_block_end(gen);
            cpp_line(gen, "%s out;", cpp_type(gen, type));
            cpp_line(gen, "ctx.remember(value.impl, out.impl);");
            cpp_block_begin(gen, "for (const auto& entry : "
                          "value.impl->entries) {");
            cpp_line(gen, "out.add(%s);",
                     copy_call(gen, elem, "entry"));
            cpp_block_end(gen);
            cpp_line(gen, "return out;");
            break;
        }
        case FREYA_TYPE_TUPLE: {
            CppBuf args;
            cpp_buf_init(&args);
            for (i = 0; i < type->params.count; i++) {
                if (i > 0) cpp_buf_puts(&args, ", ");
                cpp_buf_puts(
                    &args,
                    copy_call(gen,
                              *(FreyaIrType **)freya_vec_get(
                                  &type->params, i),
                              cpp_format(gen, "std::get<%zu>(value)",
                                         i)));
            }
            cpp_line(gen, "return %s{%s};", cpp_type(gen, type),
                     args.data);
            cpp_buf_free(&args);
            break;
        }
        case FREYA_TYPE_STRUCT: {
            int index = cpp_find_struct_type(gen, type);
            FreyaIrStructDecl *decl = cpp_struct_at(gen, index);
            cpp_line(gen, "%s out;", cpp_type(gen, type));
            for (i = 0; i < decl->fields.count; i++) {
                FreyaIrStructField *field =
                    (FreyaIrStructField *)freya_vec_get(&decl->fields,
                                                      i);
                cpp_line(gen, "out.f_%s = %s;", field->name,
                         copy_call(gen, field->type,
                                   cpp_format(gen, "value.f_%s",
                                              field->name)));
            }
            cpp_line(gen, "return out;");
            break;
        }
        case FREYA_TYPE_ENUM: {
            int index = cpp_find_enum_type(gen, type);
            FreyaIrEnumDecl *decl = cpp_enum_at(gen, index);
            cpp_line(gen, "switch (value.tag) {");
            for (i = 0; i < decl->variants.count; i++) {
                FreyaIrEnumVariant *variant =
                    (FreyaIrEnumVariant *)freya_vec_get(&decl->variants,
                                                      i);
                if (variant->payload == NULL ||
                    variant->payload->kind == FREYA_TYPE_VOID) {
                    cpp_line(gen, "case %zu: return %s;", i,
                             cpp_enum_make(gen, type, i, ""));
                } else {
                    cpp_line(
                        gen, "case %zu: return %s;", i,
                        cpp_enum_make(
                            gen, type, i,
                            copy_call(gen, variant->payload,
                                      cpp_format(gen,
                                                 "std::get<%zu>("
                                                 "value.payload)",
                                                 i))));
                }
            }
            cpp_line(gen, "default: return value;");
            cpp_line(gen, "}");
            break;
        }
        case FREYA_TYPE_DYN:
            cpp_line(gen, "if (value.vt == nullptr) return value;");
            cpp_line(gen, "return value.vt->clone(value, ctx, span);");
            break;
        case FREYA_TYPE_ITERATOR:
        case FREYA_TYPE_FUTURE:
        case FREYA_TYPE_TASK:
        case FREYA_TYPE_CALLBACK: {
            const char *kind_name =
                type->kind == FREYA_TYPE_FUTURE   ? "Future"
                : type->kind == FREYA_TYPE_TASK   ? "Task"
                : type->kind == FREYA_TYPE_CALLBACK
                    ? "Callback"
                    : "iterator";
            cpp_line(gen,
                     "frt::fail(span, \"a %s value cannot be sent "
                     "between threads; send data, strings, "
                     "closures, or channels instead\");",
                     kind_name);
            break;
        }
        case FREYA_TYPE_CELL:
            cpp_line(gen, "if (value == nullptr) return value;");
            cpp_block_begin(gen, "if (auto found = ctx.lookup(value)) {");
            cpp_line(gen, "return found;");
            cpp_block_end(gen);
            cpp_line(gen, "auto out = frt::make_shared_node<%s>();",
                     cpp_type(gen, type->elem));
            cpp_line(gen, "ctx.remember(value, out);");
            cpp_line(gen, "*out = %s;",
                     copy_call(gen, type->elem, "*value"));
            cpp_line(gen, "return out;");
            break;
        default:
            cpp_line(gen, "return value;");
            break;
        }
        cpp_block_end(gen);
    }
}

