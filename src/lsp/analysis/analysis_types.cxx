#include "lsp/analysis/analysis_internal.hxx"

namespace freya::lsp::detail {

std::string renderTypeList(const FreyaVec &types,
                           const char *open, const char *close) {
    std::string result = open;
    for (std::size_t i = 0; i < types.count; i++) {
        if (i > 0) {
            result += ", ";
        }
        result += renderType(vecPtrAt<FreyaType>(types, i));
    }
    result += close;
    return result;
}

std::string renderType(const FreyaType *type) {
    if (type == nullptr) {
        return "?";
    }
    switch (type->kind) {
    case FREYA_TYPE_VOID: return "void";
    case FREYA_TYPE_INTEGER: return "integer";
    case FREYA_TYPE_FLOAT: return "float";
    case FREYA_TYPE_I32: return "i32";
    case FREYA_TYPE_U32: return "u32";
    case FREYA_TYPE_U64: return "u64";
    case FREYA_TYPE_F32: return "f32";
    case FREYA_TYPE_CHARACTER: return "character";
    case FREYA_TYPE_BOOLEAN: return "boolean";
    case FREYA_TYPE_STRING: return "string";
    case FREYA_TYPE_RANGE: return "range";
    case FREYA_TYPE_PTR: return "pointer";
    case FREYA_TYPE_ARRAY:
        return renderType(type->elem) + "[]";
    case FREYA_TYPE_ITERATOR:
        return "Iterator<" + renderType(type->elem) + ">";
    case FREYA_TYPE_FUTURE:
        return "Future<" + renderType(type->elem) + ">";
    case FREYA_TYPE_TASK:
        return "Task<" + renderType(type->elem) + ">";
    case FREYA_TYPE_CHANNEL:
        return "Channel<" + renderType(type->elem) + ">";
    case FREYA_TYPE_JOIN_HANDLE:
        return "JoinHandle<" + renderType(type->elem) + ">";
    case FREYA_TYPE_CELL:
        return renderType(type->elem);
    case FREYA_TYPE_CALLBACK:
        return "Callback<" + renderType(type->elem) + ">";
    case FREYA_TYPE_TUPLE:
        return renderTypeList(type->params, "(", ")");
    case FREYA_TYPE_FUNCTION: {
        std::string result = "Function" + renderTypeList(type->params, "(", ")");
        result += " returns " + renderType(type->return_type);
        return result;
    }
    case FREYA_TYPE_MAP:
        return "Map" + renderTypeList(type->type_args, "<", ">");
    case FREYA_TYPE_SET:
        return "Set" + renderTypeList(type->type_args, "<", ">");
    case FREYA_TYPE_DYNAMIC: {
        std::string result = "dynamic ";
        if (type->module_alias != nullptr) {
            result += type->module_alias;
            result += "::";
        }
        result += textOf(type->struct_name);
        if (type->type_args.count > 0) {
            result += renderTypeList(type->type_args, "<", ">");
        }
        return result;
    }
    case FREYA_TYPE_STRUCT:
    case FREYA_TYPE_ENUM:
    case FREYA_TYPE_PARAM: {
        std::string result;
        if (type->module_alias != nullptr) {
            result += type->module_alias;
            result += "::";
        }
        result += textOf(type->struct_name);
        if (result.empty()) {
            result = "?";
        }
        if (type->type_args.count > 0) {
            result += renderTypeList(type->type_args, "<", ">");
        }
        return result;
    }
    case FREYA_TYPE_MACRO:
        return textOf(type->macro_name) + "!(...)";
    case FREYA_TYPE_REFERENCE:
    case FREYA_TYPE_ERROR:
        return "?";
    }
    return "?";
}

/* Base type name without arguments or qualifiers, for member
   lookup: "containers::Box<integer>" -> "Box", "integer[]" -> "". */
std::string baseTypeName(const FreyaType *type) {
    if (type == nullptr) {
        return "";
    }
    if (type->kind == FREYA_TYPE_STRUCT ||
        type->kind == FREYA_TYPE_ENUM ||
        type->kind == FREYA_TYPE_DYNAMIC) {
        return textOf(type->struct_name);
    }
    return "";
}

std::string baseTypeNameOfRendered(const std::string &rendered) {
    std::string name = rendered;
    std::size_t cut = name.find_first_of("<[(");
    if (cut != std::string::npos) {
        name = name.substr(0, cut);
    }
    std::size_t colon = name.rfind("::");
    if (colon != std::string::npos) {
        name = name.substr(colon + 2);
    }
    if (name.starts_with("dynamic ")) {
        name = name.substr(4);
    }
    return name;
}

} // namespace freya::lsp::detail
