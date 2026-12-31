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

bool needsOfParens(const FreyaType *type) {
    if (type == nullptr) return false;
    if (type->is_shared) return true;
    switch (type->kind) {
    case FREYA_TYPE_ARRAY:
    case FREYA_TYPE_ITERATOR:
    case FREYA_TYPE_FUTURE:
    case FREYA_TYPE_TASK:
    case FREYA_TYPE_CHANNEL:
    case FREYA_TYPE_CALLBACK:
    case FREYA_TYPE_JOIN_HANDLE:
    case FREYA_TYPE_MAP:
    case FREYA_TYPE_SET:
        return true;
    case FREYA_TYPE_DYNAMIC:
    case FREYA_TYPE_STRUCT:
    case FREYA_TYPE_ENUM:
        return type->type_args.count > 0;
    default:
        return false;
    }
}

std::string renderArgType(const FreyaType *type) {
    std::string inner = renderType(type);
    return needsOfParens(type) ? "(" + inner + ")" : inner;
}

std::string renderOfArgs(const FreyaVec &types, bool map) {
    std::string result = " OF ";
    for (std::size_t i = 0; i < types.count; i++) {
        if (i > 0) {
            result += (map && i == 1) ? " TO " : " AND ";
        }
        result += renderArgType(vecPtrAt<FreyaType>(types, i));
    }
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
        return std::string(type->is_shared ? "SHARED " : "") +
               "ARRAY OF " + renderArgType(type->elem);
    case FREYA_TYPE_ITERATOR:
        return "Iterator OF " + renderArgType(type->elem);
    case FREYA_TYPE_FUTURE:
        return "Future OF " + renderArgType(type->elem);
    case FREYA_TYPE_TASK:
        return "Task OF " + renderArgType(type->elem);
    case FREYA_TYPE_CHANNEL:
        return "Channel OF " + renderArgType(type->elem);
    case FREYA_TYPE_JOIN_HANDLE:
        return "JoinHandle OF " + renderArgType(type->elem);
    case FREYA_TYPE_CELL:
        return renderType(type->elem);
    case FREYA_TYPE_CALLBACK:
        return "Callback OF " + renderArgType(type->elem);
    case FREYA_TYPE_TUPLE:
        return renderTypeList(type->params, "(", ")");
    case FREYA_TYPE_FUNCTION: {
        std::string result = "Function(";
        for (std::size_t i = 0; i < type->params.count; i++) {
            const FreyaType *param = vecPtrAt<FreyaType>(type->params, i);
            if (i > 0) {
                result += ", ";
            }
            result += param->binding_is_mutable ? "MUTABLE " : "IMMUTABLE ";
            result += param->binding_is_reference ? "REFERENCE " : "VALUE ";
            result += renderType(param);
        }
        result += ") RETURNS IMMUTABLE ";
        result += type->return_type != nullptr &&
                          type->return_type->binding_is_reference
                      ? "REFERENCE "
                      : "VALUE ";
        result += renderType(type->return_type);
        return result;
    }
    case FREYA_TYPE_MAP:
        return std::string(type->is_shared ? "SHARED " : "") +
               "Map" + renderOfArgs(type->type_args, true);
    case FREYA_TYPE_SET:
        return std::string(type->is_shared ? "SHARED " : "") +
               "Set" + renderOfArgs(type->type_args, false);
    case FREYA_TYPE_DYNAMIC: {
        std::string result = "SHARED DYNAMIC ";
        if (type->module_alias != nullptr) {
            result += type->module_alias;
            result += "::";
        }
        result += textOf(type->struct_name);
        if (type->type_args.count > 0) {
            result += renderOfArgs(type->type_args, false);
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
            result += renderOfArgs(type->type_args, false);
        }
        return result;
    }
    case FREYA_TYPE_REFERENCE:
    case FREYA_TYPE_ERROR:
        return "?";
    }
    return "?";
}

/* Base type name without arguments or qualifiers, for member
   lookup: "containers::Box OF integer" -> "Box". */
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
    if (name.starts_with("SHARED DYNAMIC ")) {
        name = name.substr(15);
    } else if (name.starts_with("SHARED ")) {
        name = name.substr(7);
    }
    std::size_t cut = name.find_first_of(" (");
    if (cut != std::string::npos) {
        name = name.substr(0, cut);
    }
    std::size_t colon = name.rfind("::");
    if (colon != std::string::npos) {
        name = name.substr(colon + 2);
    }
    return name;
}

} // namespace freya::lsp::detail
