#include "codegen/internal.h"

/* Generated per-type JSON conversion helpers. */

char *cpp_tojson_call(Codegen *gen, FreyaIrType *type,
                         const char *value) {
    int index = cpp_type_list_index(&gen->tojson_types, type);
    if (index < 0) {
        return cpp_format(gen,
                          "frt::JsonOutcome{false, frt::Json{}, "
                          "\"function, iterator, and cell values "
                          "cannot be reflected to JSON\"}");
    }
    (void)value;
    return cpp_format(gen, "tojson_%d(%s, depth + 1)", index, value);
}

void cpp_emit_tojson_definitions(Codegen *gen) {
    size_t n;
    for (n = 0; n < gen->tojson_types.count; n++) {
        FreyaIrType *type = gen->tojson_types.items[n];
        size_t i;
        cpp_block_begin(gen, "frt::JsonOutcome tojson_%zu(const %s& value, "
                      "int depth) {",
                 n, cpp_type(gen, type));
        cpp_line(gen, "frt::JsonOutcome out;");
        cpp_block_begin(gen, "if (depth > 128) {");
        cpp_line(gen, "out.error = \"value is nested deeper than "
                      "128 (or cyclic) and cannot be reflected to "
                      "JSON\";");
        cpp_line(gen, "return out;");
        cpp_block_end(gen);
        switch (type->kind) {
        case FREYA_TYPE_VOID:
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "return out;");
            break;
        case FREYA_TYPE_BOOL:
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "out.value = frt::Json::make_bool(value);");
            cpp_line(gen, "return out;");
            break;
        case FREYA_TYPE_INT:
        case FREYA_TYPE_I32:
        case FREYA_TYPE_U32:
        case FREYA_TYPE_U64:
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "out.value = frt::Json::make_number("
                          "static_cast<double>(value));");
            cpp_line(gen, "return out;");
            break;
        case FREYA_TYPE_FLOAT:
        case FREYA_TYPE_F32:
            cpp_block_begin(gen, "if (!std::isfinite(static_cast<double>("
                          "value))) {");
            cpp_line(gen, "out.error = \"non-finite float cannot be "
                          "reflected to JSON\";");
            cpp_line(gen, "return out;");
            cpp_block_end(gen);
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "out.value = frt::Json::make_number("
                          "static_cast<double>(value));");
            cpp_line(gen, "return out;");
            break;
        case FREYA_TYPE_CHAR:
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "out.value = frt::Json::make_string("
                          "frt::char_string(value));");
            cpp_line(gen, "return out;");
            break;
        case FREYA_TYPE_STRING:
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "out.value = "
                          "frt::Json::make_string(value);");
            cpp_line(gen, "return out;");
            break;
        case FREYA_TYPE_RANGE:
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "out.value.kind = frt::Json::Kind::Object;");
            cpp_line(gen, "out.value.put(\"start\", "
                          "frt::Json::make_number(static_cast<double>("
                          "value.start)));");
            cpp_line(gen, "out.value.put(\"end\", "
                          "frt::Json::make_number(static_cast<double>("
                          "value.end)));");
            cpp_line(gen, "out.value.put(\"inclusive\", "
                          "frt::Json::make_bool(value.inclusive));");
            cpp_line(gen, "return out;");
            break;
        case FREYA_TYPE_ARRAY:
            cpp_line(gen, "out.value.kind = frt::Json::Kind::Array;");
            cpp_block_begin(gen, "for (const auto& item : *value.items) {");
            cpp_line(gen, "auto converted = %s;",
                     cpp_tojson_call(gen, type->elem, "item"));
            cpp_line(gen, "if (!converted.ok) return converted;");
            cpp_line(gen, "out.value.items.push_back("
                          "std::move(converted.value));");
            cpp_block_end(gen);
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "return out;");
            break;
        case FREYA_TYPE_TUPLE:
            cpp_line(gen, "out.value.kind = frt::Json::Kind::Array;");
            for (i = 0; i < type->params.count; i++) {
                cpp_block_begin(gen, "{");
                cpp_line(gen, "auto converted = %s;",
                         cpp_tojson_call(
                             gen,
                             *(FreyaIrType **)freya_vec_get(
                                 &type->params, i),
                             cpp_format(gen, "std::get<%zu>(value)",
                                        i)));
                cpp_line(gen, "if (!converted.ok) return converted;");
                cpp_line(gen, "out.value.items.push_back("
                              "std::move(converted.value));");
                cpp_block_end(gen);
            }
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "return out;");
            break;
        case FREYA_TYPE_STRUCT: {
            int index = cpp_find_struct_type(gen, type);
            FreyaIrStructDecl *decl = cpp_struct_at(gen, index);
            cpp_line(gen, "out.value.kind = frt::Json::Kind::Object;");
            for (i = 0; i < decl->fields.count; i++) {
                FreyaIrStructField *field =
                    (FreyaIrStructField *)freya_vec_get(&decl->fields,
                                                      i);
                if (!field->is_pub) continue;
                cpp_block_begin(gen, "{");
                cpp_line(gen, "auto converted = %s;",
                         cpp_tojson_call(gen, field->type,
                                     cpp_format(gen, "value.f_%s",
                                                field->name)));
                cpp_line(gen, "if (!converted.ok) return converted;");
                cpp_line(gen, "out.value.put(\"%s\", "
                              "std::move(converted.value));",
                         field->name);
                cpp_block_end(gen);
            }
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "return out;");
            break;
        }
        case FREYA_TYPE_ENUM: {
            int index = cpp_find_enum_type(gen, type);
            FreyaIrEnumDecl *decl = cpp_enum_at(gen, index);
            if (cpp_type_is_option(type)) {
                cpp_block_begin(gen, "if (value.tag == 1) {");
                cpp_line(gen, "out.ok = true;");
                cpp_line(gen, "return out;");
                cpp_block_end(gen);
                FreyaIrEnumVariant *some =
                    (FreyaIrEnumVariant *)freya_vec_get(&decl->variants,
                                                      0);
                if (some->payload == NULL ||
                    some->payload->kind == FREYA_TYPE_VOID) {
                    cpp_line(gen, "out.ok = true;");
                    cpp_line(gen, "return out;");
                } else {
                    cpp_line(gen, "return %s;",
                             cpp_tojson_call(gen, some->payload,
                                         "std::get<0>(value.payload)"));
                }
                break;
            }
            cpp_line(gen, "out.value.kind = frt::Json::Kind::Object;");
            cpp_line(gen, "switch (value.tag) {");
            for (i = 0; i < decl->variants.count; i++) {
                FreyaIrEnumVariant *variant =
                    (FreyaIrEnumVariant *)freya_vec_get(&decl->variants,
                                                      i);
                cpp_block_begin(gen, "case %zu:", i);
                cpp_line(gen, "out.value.put(\"variant\", "
                              "frt::Json::make_string(\"%s\"));",
                         variant->name);
                if (variant->payload != NULL &&
                    variant->payload->kind != FREYA_TYPE_VOID) {
                    cpp_block_begin(gen, "{");
                    cpp_line(gen, "auto converted = %s;",
                             cpp_tojson_call(
                                 gen, variant->payload,
                                 cpp_format(gen,
                                            "std::get<%zu>("
                                            "value.payload)",
                                            i)));
                    cpp_line(gen,
                             "if (!converted.ok) return converted;");
                    cpp_line(gen, "out.value.put(\"payload\", "
                                  "std::move(converted.value));");
                    cpp_block_end(gen);
                }
                cpp_line(gen, "break;");
                gen->indent--;
            }
            cpp_line(gen, "default: break;");
            cpp_line(gen, "}");
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "return out;");
            break;
        }
        case FREYA_TYPE_MAP: {
            FreyaIrType *key =
                *(FreyaIrType **)freya_vec_get(&type->type_args, 0);
            FreyaIrType *value_type =
                *(FreyaIrType **)freya_vec_get(&type->type_args, 1);
            if (key->kind != FREYA_TYPE_STRING) {
                cpp_line(gen, "out.error = \"only Map<string, V> "
                              "reflects to a JSON object\";");
                cpp_line(gen, "return out;");
                break;
            }
            cpp_line(gen, "out.value.kind = frt::Json::Kind::Object;");
            cpp_block_begin(gen, "for (const auto& entry : "
                          "value.impl->entries) {");
            cpp_line(gen, "auto converted = %s;",
                     cpp_tojson_call(gen, value_type, "entry.second"));
            cpp_line(gen, "if (!converted.ok) return converted;");
            cpp_line(gen, "out.value.put(entry.first, "
                          "std::move(converted.value));");
            cpp_block_end(gen);
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "return out;");
            break;
        }
        case FREYA_TYPE_SET: {
            FreyaIrType *elem =
                *(FreyaIrType **)freya_vec_get(&type->type_args, 0);
            cpp_line(gen, "out.value.kind = frt::Json::Kind::Array;");
            cpp_block_begin(gen, "for (const auto& entry : "
                          "value.impl->entries) {");
            cpp_line(gen, "auto converted = %s;",
                     cpp_tojson_call(gen, elem, "entry"));
            cpp_line(gen, "if (!converted.ok) return converted;");
            cpp_line(gen, "out.value.items.push_back("
                          "std::move(converted.value));");
            cpp_block_end(gen);
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "return out;");
            break;
        }
        case FREYA_TYPE_DYN:
            cpp_block_begin(gen, "if (value.vt == nullptr) {");
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "return out;");
            cpp_block_end(gen);
            cpp_line(gen, "return value.vt->to_json(value.obj.get(), "
                          "value.aux, depth + 1);");
            break;
        default:
            cpp_line(gen, "out.error = \"function, iterator, and "
                          "cell values cannot be reflected to "
                          "JSON\";");
            cpp_line(gen, "return out;");
            break;
        }
        cpp_block_end(gen);
    }
}

char *cpp_fromjson_call(Codegen *gen, FreyaIrType *type,
                           const char *json, const char *out) {
    int index = cpp_type_list_index(&gen->fromjson_types, type);
    if (index < 0) {
        return cpp_format(gen, "false");
    }
    return cpp_format(gen, "fromjson_%d(%s, %s, depth + 1, error)",
                      index, json, out);
}

static void emit_shape_fail(Codegen *gen, const char *expected) {
    cpp_line(gen, "error = \"JSON value does not match the "
                  "reflected type: expected %s\";",
             expected);
    cpp_line(gen, "return false;");
}

void cpp_emit_fromjson_definitions(Codegen *gen) {
    size_t n;
    for (n = 0; n < gen->fromjson_types.count; n++) {
        FreyaIrType *type = gen->fromjson_types.items[n];
        size_t i;
        cpp_block_begin(gen, "bool fromjson_%zu(const frt::Json& json, "
                      "%s& out, int depth, std::string& error) {",
                 n, cpp_storage_type(gen, type));
        cpp_block_begin(gen, "if (depth > 128) {");
        cpp_line(gen, "error = \"JSON value is nested deeper than "
                      "128\";");
        cpp_line(gen, "return false;");
        cpp_block_end(gen);
        switch (type->kind) {
        case FREYA_TYPE_VOID:
            cpp_block_begin(gen, "if (json.kind != frt::Json::Kind::Null) {");
            emit_shape_fail(gen, "null");
            cpp_block_end(gen);
            cpp_line(gen, "out = frt::Unit{};");
            cpp_line(gen, "return true;");
            break;
        case FREYA_TYPE_BOOL:
            cpp_block_begin(gen, "if (json.kind != frt::Json::Kind::Bool) {");
            emit_shape_fail(gen, "bool");
            cpp_block_end(gen);
            cpp_line(gen, "out = json.boolean;");
            cpp_line(gen, "return true;");
            break;
        case FREYA_TYPE_INT:
        case FREYA_TYPE_I32:
        case FREYA_TYPE_U32:
        case FREYA_TYPE_U64: {
            const char *range_name =
                type->kind == FREYA_TYPE_INT   ? "int in range"
                : type->kind == FREYA_TYPE_I32 ? "i32 in range"
                : type->kind == FREYA_TYPE_U32 ? "u32 in range"
                                               : "u64 in range";
            const char *lo = type->kind == FREYA_TYPE_INT
                                 ? "-9223372036854775808.0"
                             : type->kind == FREYA_TYPE_I32
                                 ? "-2147483648.0"
                                 : "0.0";
            const char *hi = type->kind == FREYA_TYPE_INT
                                 ? "9223372036854775808.0"
                             : type->kind == FREYA_TYPE_I32
                                 ? "2147483648.0"
                             : type->kind == FREYA_TYPE_U32
                                 ? "4294967296.0"
                                 : "18446744073709551616.0";
            cpp_block_begin(gen, "if (json.kind != "
                          "frt::Json::Kind::Number) {");
            emit_shape_fail(gen, "number");
            cpp_block_end(gen);
            cpp_block_begin(gen, "if (!std::isfinite(json.number) || "
                          "std::floor(json.number) != json.number) {");
            emit_shape_fail(gen, "integral number");
            cpp_block_end(gen);
            if (type->kind == FREYA_TYPE_I32 ||
                type->kind == FREYA_TYPE_U32) {
                /* The VM admits the exact maximum for 32-bit
                   targets. */
                cpp_line(gen, "if (json.number < %s || json.number > "
                              "%s) {",
                         lo,
                         type->kind == FREYA_TYPE_I32
                             ? "2147483647.0"
                             : "4294967295.0");
            } else {
                cpp_line(gen, "if (json.number < %s || json.number >= "
                              "%s) {",
                         lo, hi);
            }
            gen->indent++;
            emit_shape_fail(gen, range_name);
            cpp_block_end(gen);
            cpp_line(gen, "out = %s(json.number);",
                     cpp_type(gen, type));
            cpp_line(gen, "return true;");
            break;
        }
        case FREYA_TYPE_FLOAT:
        case FREYA_TYPE_F32:
            cpp_block_begin(gen, "if (json.kind != "
                          "frt::Json::Kind::Number) {");
            emit_shape_fail(gen, "number");
            cpp_block_end(gen);
            cpp_line(gen, "out = %s(json.number);",
                     cpp_type(gen, type));
            cpp_line(gen, "return true;");
            break;
        case FREYA_TYPE_CHAR:
            cpp_block_begin(gen, "if (json.kind != "
                          "frt::Json::Kind::String) {");
            emit_shape_fail(gen, "one-character string");
            cpp_block_end(gen);
            cpp_block_begin(gen, "{");
            cpp_line(gen, "char32_t cp = 0;");
            cpp_line(gen, "std::size_t step = frt::utf8_decode("
                          "json.text, 0, cp);");
            cpp_block_begin(gen, "if (step == 0 || step != "
                          "json.text.size()) {");
            emit_shape_fail(gen, "one-character string");
            cpp_block_end(gen);
            cpp_line(gen, "out = cp;");
            cpp_block_end(gen);
            cpp_line(gen, "return true;");
            break;
        case FREYA_TYPE_STRING:
            cpp_block_begin(gen, "if (json.kind != "
                          "frt::Json::Kind::String) {");
            emit_shape_fail(gen, "string");
            cpp_block_end(gen);
            cpp_line(gen, "out = json.text;");
            cpp_line(gen, "return true;");
            break;
        case FREYA_TYPE_RANGE:
            cpp_block_begin(gen, "{");
            cpp_line(gen, "const frt::Json* start = "
                          "json.find(\"start\");");
            cpp_line(gen, "const frt::Json* end = json.find(\"end\");");
            cpp_line(gen, "const frt::Json* inclusive = "
                          "json.find(\"inclusive\");");
            cpp_block_begin(gen, "if (start == nullptr || end == nullptr || "
                          "inclusive == nullptr || start->kind != "
                          "frt::Json::Kind::Number || end->kind != "
                          "frt::Json::Kind::Number || "
                          "inclusive->kind != "
                          "frt::Json::Kind::Bool) {");
            emit_shape_fail(gen, "range object {start, end, "
                                 "inclusive}");
            cpp_block_end(gen);
            cpp_line(gen, "out = frt::Range{"
                          "static_cast<std::int64_t>(start->number), "
                          "static_cast<std::int64_t>(end->number), "
                          "inclusive->boolean};");
            cpp_block_end(gen);
            cpp_line(gen, "return true;");
            break;
        case FREYA_TYPE_ARRAY:
            cpp_block_begin(gen, "if (json.kind != "
                          "frt::Json::Kind::Array) {");
            emit_shape_fail(gen, "array");
            cpp_block_end(gen);
            cpp_line(gen, "out = %s{};", cpp_type(gen, type));
            cpp_block_begin(gen, "for (const auto& item : json.items) {");
            cpp_line(gen, "%s element{};",
                     cpp_storage_type(gen, type->elem));
            cpp_line(gen, "if (!%s) return false;",
                     cpp_fromjson_call(gen, type->elem, "item",
                                   "element"));
            cpp_line(gen, "out.items->push_back(std::move(element));");
            cpp_block_end(gen);
            cpp_line(gen, "return true;");
            break;
        case FREYA_TYPE_TUPLE:
            cpp_block_begin(gen, "if (json.kind != frt::Json::Kind::Array "
                          "|| json.items.size() != %zu) {",
                     type->params.count);
            emit_shape_fail(gen, "tuple array of exact length");
            cpp_block_end(gen);
            for (i = 0; i < type->params.count; i++) {
                cpp_line(gen, "if (!%s) return false;",
                         cpp_fromjson_call(
                             gen,
                             *(FreyaIrType **)freya_vec_get(
                                 &type->params, i),
                             cpp_format(gen, "json.items[%zu]", i),
                             cpp_format(gen, "std::get<%zu>(out)",
                                        i)));
            }
            cpp_line(gen, "return true;");
            break;
        case FREYA_TYPE_STRUCT: {
            int index = cpp_find_struct_type(gen, type);
            FreyaIrStructDecl *decl = cpp_struct_at(gen, index);
            int has_private = 0;
            for (i = 0; i < decl->fields.count; i++) {
                FreyaIrStructField *field =
                    (FreyaIrStructField *)freya_vec_get(&decl->fields,
                                                      i);
                if (!field->is_pub) has_private = 1;
            }
            cpp_block_begin(gen, "if (json.kind != "
                          "frt::Json::Kind::Object) {");
            emit_shape_fail(gen, "object");
            cpp_block_end(gen);
            if (has_private) {
                for (i = 0; i < decl->fields.count; i++) {
                    FreyaIrStructField *field =
                        (FreyaIrStructField *)freya_vec_get(
                            &decl->fields, i);
                    if (!field->is_pub) {
                        cpp_line(gen,
                                 "error = \"class %s has private "
                                 "field '%s' and cannot be "
                                 "deserialized by reflection\";",
                                 decl->name, field->name);
                        cpp_line(gen, "return false;");
                        break;
                    }
                }
                break;
            }
            cpp_block_begin(gen, "for (const auto& entry : json.entries) {");
            {
                CppBuf cond;
                cpp_buf_init(&cond);
                cpp_buf_puts(&cond, "if (!(");
                if (decl->fields.count == 0) {
                    cpp_buf_puts(&cond, "false");
                }
                for (i = 0; i < decl->fields.count; i++) {
                    FreyaIrStructField *field =
                        (FreyaIrStructField *)freya_vec_get(
                            &decl->fields, i);
                    if (i > 0) cpp_buf_puts(&cond, " || ");
                    cpp_buf_printf(&cond, "entry.first == \"%s\"",
                                   field->name);
                }
                cpp_buf_puts(&cond, ")) {");
                cpp_line(gen, "%s", cond.data);
                cpp_buf_free(&cond);
            }
            gen->indent++;
            emit_shape_fail(gen, "object with only declared fields");
            cpp_block_end(gen);
            cpp_block_end(gen);
            for (i = 0; i < decl->fields.count; i++) {
                FreyaIrStructField *field =
                    (FreyaIrStructField *)freya_vec_get(&decl->fields,
                                                      i);
                cpp_block_begin(gen, "{");
                cpp_line(gen, "const frt::Json* found = "
                              "json.find(\"%s\");",
                         field->name);
                cpp_block_begin(gen, "if (found == nullptr) {");
                emit_shape_fail(gen,
                                "object with every declared field");
                cpp_block_end(gen);
                cpp_line(gen, "if (!%s) return false;",
                         cpp_fromjson_call(
                             gen, field->type, "*found",
                             cpp_format(gen, "out.f_%s",
                                        field->name)));
                cpp_block_end(gen);
            }
            cpp_line(gen, "return true;");
            break;
        }
        case FREYA_TYPE_ENUM: {
            int index = cpp_find_enum_type(gen, type);
            FreyaIrEnumDecl *decl = cpp_enum_at(gen, index);
            if (cpp_type_is_option(type)) {
                FreyaIrEnumVariant *some =
                    (FreyaIrEnumVariant *)freya_vec_get(&decl->variants,
                                                      0);
                cpp_block_begin(gen, "if (json.kind == "
                              "frt::Json::Kind::Null) {");
                cpp_line(gen, "out = %s;",
                         cpp_enum_make(gen, type, 1, ""));
                cpp_line(gen, "return true;");
                cpp_block_end(gen);
                if (some->payload == NULL ||
                    some->payload->kind == FREYA_TYPE_VOID) {
                    emit_shape_fail(gen, "Option payload");
                    break;
                }
                cpp_block_begin(gen, "{");
                cpp_line(gen, "%s payload{};",
                         cpp_storage_type(gen, some->payload));
                cpp_line(gen, "if (!%s) return false;",
                         cpp_fromjson_call(gen, some->payload, "json",
                                       "payload"));
                cpp_line(gen, "out = %s;",
                         cpp_enum_make(gen, type, 0, "payload"));
                cpp_block_end(gen);
                cpp_line(gen, "return true;");
                break;
            }
            cpp_block_begin(gen, "{");
            cpp_line(gen, "const frt::Json* variant = "
                          "json.find(\"variant\");");
            cpp_block_begin(gen, "if (variant == nullptr || variant->kind "
                          "!= frt::Json::Kind::String) {");
            emit_shape_fail(gen, "enum object {variant, payload}");
            cpp_block_end(gen);
            for (i = 0; i < decl->variants.count; i++) {
                FreyaIrEnumVariant *variant =
                    (FreyaIrEnumVariant *)freya_vec_get(&decl->variants,
                                                      i);
                cpp_block_begin(gen, "if (variant->text == \"%s\") {",
                         variant->name);
                if (variant->payload == NULL ||
                    variant->payload->kind == FREYA_TYPE_VOID) {
                    cpp_block_begin(gen, "if (json.find(\"payload\") != "
                                  "nullptr) {");
                    emit_shape_fail(gen,
                                    "unit variant without payload");
                    cpp_block_end(gen);
                    cpp_line(gen, "out = %s;",
                             cpp_enum_make(gen, type, i, ""));
                    cpp_line(gen, "return true;");
                } else {
                    cpp_line(gen, "const frt::Json* payload = "
                                  "json.find(\"payload\");");
                    cpp_block_begin(gen, "if (payload == nullptr) {");
                    emit_shape_fail(gen, "enum payload");
                    cpp_block_end(gen);
                    cpp_line(gen, "%s converted{};",
                             cpp_storage_type(gen, variant->payload));
                    cpp_line(gen, "if (!%s) return false;",
                             cpp_fromjson_call(gen, variant->payload,
                                           "*payload", "converted"));
                    cpp_line(gen, "out = %s;",
                             cpp_enum_make(gen, type, i,
                                           "converted"));
                    cpp_line(gen, "return true;");
                }
                cpp_block_end(gen);
            }
            emit_shape_fail(gen, "declared enum variant");
            cpp_block_end(gen);
            break;
        }
        case FREYA_TYPE_MAP: {
            FreyaIrType *key =
                *(FreyaIrType **)freya_vec_get(&type->type_args, 0);
            FreyaIrType *value_type =
                *(FreyaIrType **)freya_vec_get(&type->type_args, 1);
            if (key->kind != FREYA_TYPE_STRING) {
                cpp_line(gen, "error = \"only Map<string, V> "
                              "deserializes from a JSON object\";");
                cpp_line(gen, "return false;");
                break;
            }
            cpp_block_begin(gen, "if (json.kind != "
                          "frt::Json::Kind::Object) {");
            emit_shape_fail(gen, "object");
            cpp_block_end(gen);
            cpp_line(gen, "out = %s{};", cpp_type(gen, type));
            cpp_block_begin(gen, "for (const auto& entry : json.entries) {");
            cpp_line(gen, "%s converted{};",
                     cpp_storage_type(gen, value_type));
            cpp_line(gen, "if (!%s) return false;",
                     cpp_fromjson_call(gen, value_type, "entry.second",
                                   "converted"));
            cpp_line(gen, "out.insert(entry.first, "
                          "std::move(converted));");
            cpp_block_end(gen);
            cpp_line(gen, "return true;");
            break;
        }
        case FREYA_TYPE_SET: {
            FreyaIrType *elem =
                *(FreyaIrType **)freya_vec_get(&type->type_args, 0);
            cpp_block_begin(gen, "if (json.kind != "
                          "frt::Json::Kind::Array) {");
            emit_shape_fail(gen, "array");
            cpp_block_end(gen);
            cpp_line(gen, "out = %s{};", cpp_type(gen, type));
            cpp_block_begin(gen, "for (const auto& item : json.items) {");
            cpp_line(gen, "%s converted{};",
                     cpp_storage_type(gen, elem));
            cpp_line(gen, "if (!%s) return false;",
                     cpp_fromjson_call(gen, elem, "item", "converted"));
            cpp_line(gen, "out.add(std::move(converted));");
            cpp_block_end(gen);
            cpp_line(gen, "return true;");
            break;
        }
        default:
            cpp_line(gen, "error = \"dyn, function, iterator, and "
                          "type parameter values cannot be "
                          "deserialized by reflection\";");
            cpp_line(gen, "return false;");
            break;
        }
        cpp_block_end(gen);
    }
}

