#include "lsp/analysis/analysis_internal.hxx"

#include <algorithm>
#include <cstring>
#include <utility>

namespace freya::lsp::detail {

void walkType(Builder &builder, const FreyaType *type,
              std::size_t scope) {
    if (type == nullptr) {
        return;
    }
    if ((type->kind == FREYA_TYPE_STRUCT ||
         type->kind == FREYA_TYPE_ENUM ||
         type->kind == FREYA_TYPE_DYNAMIC ||
         type->kind == FREYA_TYPE_PARAM) &&
        type->struct_name != nullptr) {
        std::string name = type->struct_name;
        ByteRange range = builder.findName(type->span.offset, name);
        builder.addReference(name, range, ReferenceRole::Type,
                             textOf(type->module_alias), scope);
        if (type->module_alias != nullptr) {
            builder.addReference(
                type->module_alias,
                builder.findName(type->span.offset,
                                 type->module_alias),
                ReferenceRole::Qualified, "", scope);
        }
    }
    walkType(builder, type->elem, scope);
    walkType(builder, type->return_type, scope);
    for (std::size_t i = 0; i < type->type_args.count; i++) {
        walkType(builder, vecPtrAt<FreyaType>(type->type_args, i),
                 scope);
    }
    for (std::size_t i = 0; i < type->params.count; i++) {
        walkType(builder, vecPtrAt<FreyaType>(type->params, i), scope);
    }
}

void walkExpr(Builder &builder, const FreyaExpr *expr,
              std::size_t scope);
void walkStmt(Builder &builder, const FreyaStmt *stmt,
              std::size_t scope, const std::string &container);
void walkPattern(Builder &builder, const FreyaPattern *pattern,
                 std::size_t scope, const std::string &container,
                 const std::string &typeName);

std::string inferType(Builder &builder, const FreyaExpr *expr,
                      std::size_t scope);

const Symbol *findLocal(Builder &builder, const std::string &name,
                        std::size_t scope, std::size_t before) {
    builder.ensureSymbolIndexes();
    for (std::size_t current : builder.scopeChain(scope)) {
        const Symbol *best = nullptr;
        auto found = builder.localsByScopeName.find(
            std::to_string(current) + '\x1f' + name);
        if (found == builder.localsByScopeName.end()) {
            continue;
        }
        for (std::size_t index : found->second) {
            const Symbol &symbol =
                builder.out.file_.symbols[index];
            if ((symbol.visibleFrom == 0
                     ? symbol.nameRange.offset
                     : symbol.visibleFrom) <= before) {
                if (best == nullptr ||
                    symbol.nameRange.offset >
                        best->nameRange.offset) {
                    best = &symbol;
                }
            }
        }
        if (best != nullptr) {
            return best;
        }
    }
    return nullptr;
}

std::string stripReturnMode(std::string type) {
    for (const char *prefix :
         {"IMMUTABLE VALUE ", "IMMUTABLE REFERENCE "}) {
        std::string p = prefix;
        if (type.starts_with(p)) {
            return type.substr(p.size());
        }
    }
    return type;
}

std::string typeArgumentOf(const std::string &type,
                           const std::string &head) {
    std::string prefix = head + " OF ";
    std::string text = type;
    if (text.starts_with("SHARED ")) {
        text = text.substr(7);
    }
    if (!text.starts_with(prefix)) {
        return "";
    }
    std::string rest = text.substr(prefix.size());
    if (rest.starts_with("(") && rest.ends_with(")")) {
        rest = rest.substr(1, rest.size() - 2);
    }
    return rest;
}

std::vector<std::string> splitTypeArgs(const std::string &text) {
    std::vector<std::string> out;
    int depth = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i < text.size(); i++) {
        if (text[i] == '(') depth++;
        if (text[i] == ')') depth--;
        if (depth == 0 && text.compare(i, 5, " AND ") == 0) {
            out.push_back(text.substr(start, i - start));
            i += 4;
            start = i + 1;
        } else if (depth == 0 &&
                   text.compare(i, 4, " TO ") == 0) {
            out.push_back(text.substr(start, i - start));
            i += 3;
            start = i + 1;
        }
    }
    out.push_back(text.substr(start));
    return out;
}

std::string substituteType(
    std::string type,
    const std::vector<std::string> &params,
    const std::vector<std::string> &args) {
    for (std::size_t i = 0; i < params.size() && i < args.size();
         i++) {
        std::string out;
        std::size_t pos = 0;
        while (pos < type.size()) {
            std::size_t found = type.find(params[i], pos);
            if (found == std::string::npos) {
                out += type.substr(pos);
                break;
            }
            bool before = found == 0 ||
                !(std::isalnum((unsigned char)type[found - 1]) ||
                  type[found - 1] == '_');
            std::size_t after = found + params[i].size();
            bool afterOk = after >= type.size() ||
                !(std::isalnum((unsigned char)type[after]) ||
                  type[after] == '_');
            out += type.substr(pos, found - pos);
            out += (before && afterOk) ? args[i] : params[i];
            pos = after;
        }
        type = out;
    }
    return type;
}

std::string coreReturnType(Builder &builder,
                           const std::string &receiver,
                           const std::string &method,
                           const FreyaExpr *call,
                           std::size_t scope);
std::string lambdaSignature(const FreyaFunction *fn,
                            const std::string &name);
void fillCallableFromLambda(Symbol &symbol,
                            const FreyaFunction *fn,
                            const std::string &name);
void fillCallableFromType(Symbol &symbol,
                          const std::string &typeName,
                          const std::string &name);

const Symbol *findTopLevel(Builder &builder, const std::string &name) {
    builder.ensureSymbolIndexes();
    auto found = builder.topLevelByName.find(name);
    if (found == builder.topLevelByName.end()) {
        return nullptr;
    }
    return &builder.out.file_.symbols[found->second];
}


std::string lambdaSignature(const FreyaFunction *fn,
                            const std::string &name) {
    if (fn == nullptr) return "";
    std::string out;
    if (fn->is_async) out += "ASYNCHRONOUS ";
    if (fn->is_generator) out += "GENERATOR ";
    out += "ANONYMOUS FUNCTION";
    if (!name.empty()) out += " " + name;
    if (fn->capture_mode == FREYA_CAPTURE_AUTO) {
        out += " AUTO CAPTURE";
    } else if (fn->declared_captures.count > 0) {
        out += " CAPTURE";
        for (std::size_t i = 0; i < fn->declared_captures.count; i++) {
            const FreyaCaptureDecl *decl =
                vecAt<FreyaCaptureDecl>(fn->declared_captures, i);
            if (i > 0) out += ",";
            out += " " + bindingModeName(decl->is_mutable,
                                          decl->is_reference,
                                          false) +
                   " " + textOf(decl->name);
        }
    }
    out += " (";
    for (std::size_t i = 0; i < fn->params.count; i++) {
        const FreyaParam *param = vecAt<FreyaParam>(fn->params, i);
        if (i > 0) out += ", ";
        out += paramDetail(param);
    }
    out += ") RETURNS ";
    out += fn->return_is_reference ? "IMMUTABLE REFERENCE "
                                   : "IMMUTABLE VALUE ";
    std::string ret = renderType(fn->return_type);
    out += ret.empty() ? "void" : ret;
    return out;
}

void fillCallableFromLambda(Symbol &symbol,
                            const FreyaFunction *fn,
                            const std::string &name) {
    if (fn == nullptr) return;
    symbol.signature = lambdaSignature(fn, name);
    symbol.parameterNames.clear();
    symbol.parameterTypes.clear();
    for (std::size_t i = 0; i < fn->params.count; i++) {
        const FreyaParam *param = vecAt<FreyaParam>(fn->params, i);
        symbol.parameterNames.push_back(textOf(param->name));
        symbol.parameterTypes.push_back(paramDetail(param));
    }
    symbol.returnType = renderType(fn->return_type);
    if (symbol.typeName.empty() ||
        symbol.typeName.starts_with("Function")) {
        std::string type = "Function(";
        for (std::size_t i = 0; i < fn->params.count; i++) {
            const FreyaParam *param =
                vecAt<FreyaParam>(fn->params, i);
            if (i > 0) type += ", ";
            type += bindingModeName(param->is_mutable,
                                    param->is_reference,
                                    param->is_shadow) +
                    " " + renderType(param->type);
        }
        type += ") RETURNS ";
        type += fn->return_is_reference ? "IMMUTABLE REFERENCE "
                                        : "IMMUTABLE VALUE ";
        type += symbol.returnType.empty() ? "void"
                                          : symbol.returnType;
        if (symbol.typeName.empty()) symbol.typeName = type;
    }
    if (symbol.detail.find("ANONYMOUS FUNCTION") ==
        std::string::npos) {
        symbol.detail += "\n" + symbol.signature;
    }
}

void fillCallableFromType(Symbol &symbol,
                          const std::string &typeName,
                          const std::string &name) {
    if (!typeName.starts_with("Function(")) return;
    std::size_t close = typeName.rfind(") RETURNS ");
    if (close == std::string::npos) return;
    std::string paramsText = typeName.substr(9, close - 9);
    std::string ret = typeName.substr(close + 10);
    symbol.parameterNames.clear();
    symbol.parameterTypes.clear();
    if (!paramsText.empty()) {
        std::vector<std::string> parts;
        int depth = 0;
        std::size_t start = 0;
        for (std::size_t i = 0; i < paramsText.size(); i++) {
            if (paramsText[i] == '(') depth++;
            if (paramsText[i] == ')') depth--;
            if (depth == 0 && paramsText[i] == ',') {
                parts.push_back(paramsText.substr(start, i - start));
                start = i + 2;
                i++;
            }
        }
        parts.push_back(paramsText.substr(start));
        for (std::size_t i = 0; i < parts.size(); i++) {
            std::string pname = "arg" + std::to_string(i + 1);
            symbol.parameterNames.push_back(pname);
            symbol.parameterTypes.push_back(parts[i] + " " + pname);
        }
    }
    symbol.returnType = stripReturnMode(ret);
    symbol.signature = "FUNCTION " + name + "(";
    for (std::size_t i = 0; i < symbol.parameterTypes.size(); i++) {
        if (i > 0) symbol.signature += ", ";
        /* parameterTypes entries are mode + type + name here;
           render as mode name: type when possible. */
        const std::string &entry = symbol.parameterTypes[i];
        std::size_t split = entry.rfind(' ');
        if (split != std::string::npos) {
            std::string modeType = entry.substr(0, split);
            std::size_t modeEnd = modeType.find(" VALUE ");
            std::size_t refEnd = modeType.find(" REFERENCE ");
            std::size_t cut = std::string::npos;
            if (modeEnd != std::string::npos) cut = modeEnd + 7;
            if (refEnd != std::string::npos) cut = refEnd + 11;
            if (cut != std::string::npos) {
                symbol.signature += modeType.substr(0, cut) + " " +
                    entry.substr(split + 1) + ": " +
                    modeType.substr(cut);
            } else {
                symbol.signature += entry;
            }
        } else {
            symbol.signature += entry;
        }
    }
    symbol.signature += ") RETURNS " + ret;
}

std::string coreReturnType(Builder &builder,
                           const std::string &receiver,
                           const std::string &method,
                           const FreyaExpr *call,
                           std::size_t scope) {
    std::string base = baseTypeNameOfRendered(receiver);
    auto elem = [&](const std::string &head) {
        return typeArgumentOf(receiver, head);
    };
    auto argType = [&](std::size_t i) {
        if (call == nullptr || i >= call->args.count) return std::string();
        return inferType(builder,
                         vecPtrAt<FreyaExpr>(call->args, i), scope);
    };
    auto lambdaReturn = [&](std::size_t i) {
        if (call == nullptr || i >= call->args.count) return std::string();
        const FreyaExpr *arg = vecPtrAt<FreyaExpr>(call->args, i);
        if (arg != nullptr && arg->kind == FREYA_EXPR_LAMBDA &&
            arg->lambda != nullptr) {
            return renderType(arg->lambda->return_type);
        }
        std::string t = argType(i);
        std::size_t pos = t.rfind("RETURNS ");
        if (pos != std::string::npos) {
            return stripReturnMode(t.substr(pos + 8));
        }
        return std::string();
    };
    if (base == "Channel") {
        std::string t = elem("Channel");
        if (method == "send") return "boolean";
        if (method == "recv" || method == "try_recv")
            return t.empty() ? "" : "Maybe OF " + t;
        if (method == "close") return "void";
        if (method == "is_closed") return "boolean";
    }
    if (base == "Task") {
        if (method == "cancel" || method == "is_done")
            return "boolean";
    }
    if (base == "Future") {
        if (method == "is_done") return "boolean";
    }
    if (base == "JoinHandle") {
        std::string t = elem("JoinHandle");
        if (method == "join")
            return t.empty() ? "" : "Result OF " + t + " AND string";
    }
    if (base == "Callback") {
        if (method == "release" || method == "is_released")
            return "boolean";
        if (method == "pointer") return "pointer";
    }
    if (base == "Maybe") {
        std::string t = elem("Maybe");
        if (method == "is_some" || method == "is_none")
            return "boolean";
        if (method == "value_or") return t;
        if (method == "map") {
            std::string r = lambdaReturn(0);
            return r.empty() ? "" : "Maybe OF " + r;
        }
        if (method == "and_then") return lambdaReturn(0);
    }
    if (base == "Result") {
        std::vector<std::string> parts =
            splitTypeArgs(elem("Result"));
        std::string t = parts.empty() ? "" : parts[0];
        std::string e = parts.size() > 1 ? parts[1] : "";
        if (method == "is_success" || method == "is_failure")
            return "boolean";
        if (method == "value_or") return t;
        if (method == "map") {
            std::string r = lambdaReturn(0);
            return (r.empty() || e.empty())
                       ? ""
                       : "Result OF " + r + " AND " + e;
        }
        if (method == "and_then") return lambdaReturn(0);
    }
    if (receiver == "string") {
        if (method == "split") return "ARRAY OF string";
        if (method == "trim" || method == "upper" ||
            method == "lower" || method == "replace")
            return "string";
        if (method == "starts_with" || method == "ends_with" ||
            method == "contains")
            return "boolean";
        if (method == "byte_len") return "integer";
        if (method == "bytes") return "ARRAY OF integer";
        if (method == "byte_at") return "Maybe OF integer";
        if (method == "characters") return "ARRAY OF character";
        if (method.starts_with("parse_")) {
            std::string target = method.substr(6);
            return "Result OF " + target + " AND string";
        }
    }
    bool isArray = receiver.starts_with("ARRAY OF ") ||
                   receiver.starts_with("SHARED ARRAY OF ");
    if (isArray) {
        std::string t = elem("ARRAY");
        if (method == "push" || method == "insert" ||
            method == "clear")
            return "void";
        if (method == "pop" || method == "remove")
            return t.empty() ? "" : "Maybe OF " + t;
        if (method == "contains" || method == "is_empty")
            return "boolean";
        if (method == "sort" || method == "reverse" ||
            method == "clone")
            return method == "clone"
                       ? ("ARRAY OF " + t)
                       : receiver;
        if (method == "share") return "SHARED ARRAY OF " + t;
        if (method == "join") return "string";
    }
    if (base == "Map") {
        std::vector<std::string> parts = splitTypeArgs(elem("Map"));
        std::string k = parts.empty() ? "" : parts[0];
        std::string v = parts.size() > 1 ? parts[1] : "";
        if (method == "get" || method == "insert" ||
            method == "remove")
            return v.empty() ? "" : "Maybe OF " + v;
        if (method == "get_or") return v;
        if (method == "contains" || method == "contains_key" ||
            method == "is_empty")
            return "boolean";
        if (method == "keys") return "ARRAY OF " + k;
        if (method == "values") return "ARRAY OF " + v;
        if (method == "entries")
            return "ARRAY OF (" + k + ", " + v + ")";
        if (method == "clear") return "void";
        if (method == "clone")
            return "Map OF " + k + " TO " + v;
        if (method == "share")
            return "SHARED Map OF " + k + " TO " + v;
    }
    if (base == "Set") {
        std::string t = elem("Set");
        if (method == "add" || method == "remove" ||
            method == "contains" || method == "is_empty")
            return "boolean";
        if (method == "elements") return "ARRAY OF " + t;
        if (method == "clear") return "void";
        if (method == "clone") return "Set OF " + t;
        if (method == "share") return "SHARED Set OF " + t;
    }
    /* Iterator / iterable adapters and terminals. */
    std::string iterElem;
    if (base == "Iterator") iterElem = elem("Iterator");
    else if (isArray) iterElem = elem("ARRAY");
    else if (receiver == "string") iterElem = "character";
    else if (receiver == "range") iterElem = "integer";
    else if (base == "Map") {
        std::vector<std::string> parts = splitTypeArgs(elem("Map"));
        if (parts.size() > 1)
            iterElem = "(" + parts[0] + ", " + parts[1] + ")";
    } else if (base == "Set") iterElem = elem("Set");
    if (!iterElem.empty() || base == "Iterator") {
        std::string t = iterElem;
        if (method == "map") {
            std::string r = lambdaReturn(0);
            return r.empty() ? "" : "Iterator OF " + r;
        }
        if (method == "filter" || method == "take" ||
            method == "skip")
            return "Iterator OF " + t;
        if (method == "enumerate")
            return "Iterator OF Pair OF integer AND " + t;
        if (method == "zip") {
            std::string other = argType(0);
            std::string otherElem =
                typeArgumentOf(other, "Iterator");
            if (otherElem.empty())
                otherElem = typeArgumentOf(other, "ARRAY");
            if (other == "string") otherElem = "character";
            if (other == "range") otherElem = "integer";
            return otherElem.empty()
                       ? ""
                       : "Iterator OF Pair OF " + t + " AND " +
                             otherElem;
        }
        if (method == "collect") return "ARRAY OF " + t;
        if (method == "count") return "integer";
        if (method == "sum") return t;
        if (method == "any" || method == "all") return "boolean";
        if (method == "find") return "Maybe OF " + t;
        if (method == "for_each") return "void";
        if (method == "fold" || method == "reduce")
            return argType(0);
        if (method == "next")
            return t.empty() ? "" : "Maybe OF " + t;
    }
    if (base == "integer" || base == "i32" || base == "u32" ||
        base == "u64") {
        if (method == "wrapping_add" ||
            method == "wrapping_sub" ||
            method == "wrapping_mul")
            return base;
    }
    return "";
}

std::string inferType(Builder &builder, const FreyaExpr *expr,
                      std::size_t scope) {
    if (expr == nullptr) {
        return "";
    }
    switch (expr->kind) {
    case FREYA_EXPR_INTEGER:
        return expr->literal_kind == FREYA_TYPE_CHARACTER ? "character"
               : expr->literal_kind == FREYA_TYPE_I32 ? "i32"
               : expr->literal_kind == FREYA_TYPE_U32 ? "u32"
               : expr->literal_kind == FREYA_TYPE_U64 ? "u64"
                                                      : "integer";
    case FREYA_EXPR_FLOAT:
        return expr->literal_kind == FREYA_TYPE_F32 ? "f32" : "float";
    case FREYA_EXPR_BOOLEAN:
        return "boolean";
    case FREYA_EXPR_STRING:
    case FREYA_EXPR_INTERPOLATE:
        return "string";
    case FREYA_EXPR_NAME: {
        const Symbol *local =
            findLocal(builder, textOf(expr->text), scope,
                      expr->span.offset);
        if (local != nullptr && !local->typeName.empty()) {
            return local->typeName;
        }
        const Symbol *top = findTopLevel(builder, textOf(expr->text));
        if (top != nullptr && top->kind == SymbolKind::Constant) {
            return top->typeName;
        }
        return "";
    }
    case FREYA_EXPR_CONSTRUCTION: {
        std::string name = expr->is_new_expr
                               ? textOf(expr->resolved_name)
                               : textOf(expr->text);
        if (name.empty()) name = textOf(expr->text);
        if (expr->type_args.count == 0) return name;
        std::string out = name + " OF ";
        for (std::size_t i = 0; i < expr->type_args.count; i++) {
            if (i > 0) out += (name == "Map" && i == 1) ? " TO " : " AND ";
            out += renderArgType(
                vecPtrAt<FreyaType>(expr->type_args, i));
        }
        return out;
    }
    case FREYA_EXPR_ENUM_VARIANT: {
        std::string member = textOf(expr->text);
        std::string qualifier = textOf(expr->resolved_name);
        std::string arg;
        if (expr->args.count > 0) {
            arg = inferType(builder,
                            vecPtrAt<FreyaExpr>(expr->args, 0),
                            scope);
        }
        if (qualifier == "Maybe" || member == "Some" ||
            member == "None") {
            return arg.empty() ? "Maybe OF ?" : "Maybe OF " + arg;
        }
        if (qualifier == "Result" || member == "Success" ||
            member == "Failure") {
            if (member == "Failure")
                return arg.empty() ? "Result OF ? AND ?"
                                   : "Result OF ? AND " + arg;
            return arg.empty() ? "Result OF ? AND ?"
                               : "Result OF " + arg + " AND ?";
        }
        if (qualifier == "JsonValue") return "JsonValue";
        if (!qualifier.empty() && expr->type_args.count > 0) {
            std::string out = qualifier + " OF ";
            for (std::size_t i = 0; i < expr->type_args.count; i++) {
                if (i > 0) out += " AND ";
                out += renderArgType(
                    vecPtrAt<FreyaType>(expr->type_args, i));
            }
            return out;
        }
        return qualifier;
    }
    case FREYA_EXPR_CALL: {
        const FreyaExpr *callee = expr->left;
        if (callee != nullptr &&
            callee->kind == FREYA_EXPR_FIELD) {
            std::string receiver =
                inferType(builder, callee->left, scope);
            std::string core = coreReturnType(
                builder, receiver, textOf(callee->text), expr,
                scope);
            if (!core.empty()) return core;
            std::string base = baseTypeNameOfRendered(receiver);
            builder.ensureSymbolIndexes();
            auto found = builder.methodByContainerName.find(
                base + '\x1f' + textOf(callee->text));
            if (found != builder.methodByContainerName.end()) {
                const Symbol &m =
                    builder.out.file_.symbols[found->second];
                std::vector<std::string> args;
                std::string argText = typeArgumentOf(receiver, base);
                if (!argText.empty()) args = splitTypeArgs(argText);
                return substituteType(stripReturnMode(m.returnType),
                                      m.receiverTypeParams, args);
            }
            return "";
        }
        if (callee != nullptr && callee->kind == FREYA_EXPR_NAME) {
            std::string name = textOf(callee->text);
            const Symbol *local =
                findLocal(builder, name, scope, callee->span.offset);
            if (local != nullptr && !local->returnType.empty()) {
                return stripReturnMode(local->returnType);
            }
            if (local != nullptr &&
                local->typeName.starts_with("Function(")) {
                std::size_t pos = local->typeName.rfind("RETURNS ");
                if (pos != std::string::npos)
                    return stripReturnMode(
                        local->typeName.substr(pos + 8));
            }
            const Symbol *fn = findTopLevel(builder, name);
            if (fn != nullptr &&
                (fn->kind == SymbolKind::Function ||
                 fn->kind == SymbolKind::Method)) {
                std::vector<std::string> args;
                for (std::size_t i = 0; i < expr->type_args.count;
                     i++) {
                    args.push_back(renderType(
                        vecPtrAt<FreyaType>(expr->type_args, i)));
                }
                if (args.empty()) {
                    for (std::size_t i = 0;
                         i < fn->parameterNames.size() &&
                         i < expr->args.count;
                         i++) {
                        std::string pt =
                            i < fn->parameterTypes.size()
                                ? fn->parameterTypes[i]
                                : "";
                        for (const std::string &tp :
                             fn->receiverTypeParams) {
                            if (pt.find(": " + tp) !=
                                std::string::npos) {
                                while (args.size() <
                                       fn->receiverTypeParams.size())
                                    args.push_back("");
                                for (std::size_t j = 0;
                                     j < fn->receiverTypeParams
                                             .size();
                                     j++) {
                                    if (fn->receiverTypeParams[j] ==
                                        tp) {
                                        args[j] = inferType(
                                            builder,
                                            vecPtrAt<FreyaExpr>(
                                                expr->args, i),
                                            scope);
                                    }
                                }
                            }
                        }
                    }
                }
                return substituteType(stripReturnMode(fn->returnType),
                                      fn->receiverTypeParams, args);
            }
            if (fn != nullptr &&
                (fn->kind == SymbolKind::Struct ||
                 fn->kind == SymbolKind::Class ||
                 fn->kind == SymbolKind::Enum)) {
                if (expr->type_args.count == 0) return fn->name;
                std::string out = fn->name + " OF ";
                for (std::size_t i = 0; i < expr->type_args.count;
                     i++) {
                    if (i > 0) out += " AND ";
                    out += renderArgType(
                        vecPtrAt<FreyaType>(expr->type_args, i));
                }
                return out;
            }
            if (name == "len") return "integer";
            if (name == "args") return "ARRAY OF string";
            if (name == "env") return "Maybe OF string";
            if (name == "exit" || name == "print" ||
                name == "assert" || name == "assert_eq" ||
                name == "assert_ne" || name == "assert_true" ||
                name == "assert_false")
                return "void";
            if (name == "abs" || name == "sqrt" ||
                name == "floor" || name == "ceil" ||
                name == "min" || name == "max" || name == "pow") {
                return expr->args.count > 0
                           ? inferType(builder,
                                       vecPtrAt<FreyaExpr>(
                                           expr->args, 0),
                                       scope)
                           : "";
            }
            if (name == "integer" || name == "float" ||
                name == "i32" || name == "u32" || name == "u64" ||
                name == "f32" || name == "character")
                return name;
            if (name == "thread_spawn") return "JoinHandle OF void";
        }
        return "";
    }
    case FREYA_EXPR_METHOD_CALL: {
        std::string receiver = inferType(builder, expr->left, scope);
        std::string core = coreReturnType(
            builder, receiver, textOf(expr->text), expr, scope);
        if (!core.empty()) return core;
        std::string base = baseTypeNameOfRendered(receiver);
        builder.ensureSymbolIndexes();
        auto found = builder.methodByContainerName.find(
            base + '\x1f' + textOf(expr->text));
        if (found != builder.methodByContainerName.end()) {
            const Symbol &m =
                builder.out.file_.symbols[found->second];
            std::vector<std::string> args;
            std::string argText = typeArgumentOf(receiver, base);
            if (!argText.empty()) args = splitTypeArgs(argText);
            return substituteType(stripReturnMode(m.returnType),
                                  m.receiverTypeParams, args);
        }
        return "";
    }
    case FREYA_EXPR_LAMBDA: {
        if (expr->lambda == nullptr) return "";
        Symbol tmp;
        fillCallableFromLambda(tmp, expr->lambda, "");
        return tmp.typeName;
    }
    case FREYA_EXPR_FUNCTION_REF: {
        const Symbol *fn = findTopLevel(builder, textOf(expr->text));
        if (fn != nullptr) return fn->typeName;
        return "";
    }
    case FREYA_EXPR_COLLECTION_LITERAL: {
        std::string name = textOf(expr->text);
        if (expr->type_args.count == 0) return name;
        std::string out = name + " OF ";
        for (std::size_t i = 0; i < expr->type_args.count; i++) {
            if (i > 0) out += (name == "Map" && i == 1) ? " TO " : " AND ";
            out += renderArgType(
                vecPtrAt<FreyaType>(expr->type_args, i));
        }
        return out;
    }
    case FREYA_EXPR_AWAIT: {
        std::string inner = inferType(builder, expr->left, scope);
        std::string base = baseTypeNameOfRendered(inner);
        if (base == "Future" || base == "Task")
            return typeArgumentOf(inner, base);
        return inner;
    }
    case FREYA_EXPR_INDEX: {
        std::string receiver = inferType(builder, expr->left, scope);
        if (receiver == "string") return "character";
        std::string elem = typeArgumentOf(receiver, "ARRAY");
        if (!elem.empty()) return elem;
        if (baseTypeNameOfRendered(receiver) == "Map") {
            std::vector<std::string> parts =
                splitTypeArgs(typeArgumentOf(receiver, "Map"));
            if (parts.size() > 1) return parts[1];
        }
        return "";
    }
    case FREYA_EXPR_TUPLE: {
        std::string out = "(";
        for (std::size_t i = 0; i < expr->args.count; i++) {
            if (i > 0) out += ", ";
            out += inferType(builder,
                             vecPtrAt<FreyaExpr>(expr->args, i),
                             scope);
        }
        out += ")";
        return out;
    }
    case FREYA_EXPR_ARRAY_LITERAL: {
        if (expr->args.count == 0) {
            return "";
        }
        std::string elem = inferType(
            builder, vecPtrAt<FreyaExpr>(expr->args, 0), scope);
        return elem.empty() ? ""
                            : "ARRAY OF " +
                                  (elem.starts_with("ARRAY OF ") ||
                                           elem.starts_with("SHARED ")
                                       ? "(" + elem + ")"
                                       : elem);
    }
    case FREYA_EXPR_RANGE:
        return "range";
    case FREYA_EXPR_CONVERT:
        return expr->convert_type != nullptr
                   ? renderType(expr->convert_type)
                   : "";
    case FREYA_EXPR_BINARY: {
        if (expr->op == FREYA_OP_EQ || expr->op == FREYA_OP_NE ||
            expr->op == FREYA_OP_LT || expr->op == FREYA_OP_LE ||
            expr->op == FREYA_OP_GT || expr->op == FREYA_OP_GE ||
            expr->op == FREYA_OP_AND || expr->op == FREYA_OP_OR ||
            expr->op == FREYA_OP_IN || expr->op == FREYA_OP_NOT_IN) {
            return "boolean";
        }
        std::string left = inferType(builder, expr->left, scope);
        if (!left.empty()) {
            return left;
        }
        return inferType(builder, expr->right, scope);
    }
    case FREYA_EXPR_UNARY:
        if (expr->op == FREYA_OP_NOT) {
            return "boolean";
        }
        return inferType(builder, expr->left, scope);
    case FREYA_EXPR_CONDITIONAL: {
        std::string then = inferType(builder, expr->left, scope);
        if (!then.empty()) {
            return then;
        }
        return inferType(builder, expr->right, scope);
    }
    case FREYA_EXPR_FIELD: {
        std::string receiver = inferType(builder, expr->left, scope);
        std::string field = textOf(expr->text);
        if (baseTypeNameOfRendered(receiver) == "Pair") {
            std::vector<std::string> parts =
                splitTypeArgs(typeArgumentOf(receiver, "Pair"));
            if (field == "first" && !parts.empty()) return parts[0];
            if (field == "second" && parts.size() > 1)
                return parts[1];
        }
        if (receiver.starts_with("(") && receiver.ends_with(")") &&
            !field.empty() &&
            std::isdigit((unsigned char)field[0])) {
            std::vector<std::string> parts = splitTypeArgs(
                receiver.substr(1, receiver.size() - 2));
            /* tuple separator is comma; split manually */
            parts.clear();
            std::string inner =
                receiver.substr(1, receiver.size() - 2);
            int depth = 0;
            std::size_t start = 0;
            for (std::size_t i = 0; i < inner.size(); i++) {
                if (inner[i] == '(') depth++;
                if (inner[i] == ')') depth--;
                if (depth == 0 && inner[i] == ',') {
                    parts.push_back(inner.substr(start, i - start));
                    start = i + 2;
                    i++;
                }
            }
            parts.push_back(inner.substr(start));
            std::size_t idx = std::stoul(field);
            if (idx < parts.size()) return parts[idx];
        }
        std::string base = baseTypeNameOfRendered(receiver);
        builder.ensureSymbolIndexes();
        auto found = builder.fieldByContainerName.find(
            base + '\x1f' + textOf(expr->text));
        if (found != builder.fieldByContainerName.end()) {
            return builder.out.file_.symbols[found->second]
                .typeName;
        }
        return "";
    }
    default:
        return "";
    }
}

void recordArguments(Builder &builder, Reference &ref,
                     const FreyaExpr *call) {
    for (std::size_t i = 0; i < call->args.count; i++) {
        const FreyaExpr *arg = vecPtrAt<FreyaExpr>(call->args, i);
        ref.argumentRanges.push_back(
            rangeOf(arg->span, arg->kind == FREYA_EXPR_NAME
                                   ? std::strlen(textOf(arg->text).c_str())
                                   : 1));
        ref.argumentNames.push_back(
            arg->kind == FREYA_EXPR_NAME ? textOf(arg->text) : "");
        const char *named = nullptr;
        if (i < call->arg_names.count) {
            named = *static_cast<const char *const *>(
                freya_vec_get(&call->arg_names, i));
        }
        ref.argumentNamed.push_back(named != nullptr);
    }
    (void)builder;
}

void walkCallArguments(Builder &builder, const FreyaExpr *expr,
                       std::size_t scope) {
    for (std::size_t i = 0; i < expr->type_args.count; i++) {
        walkType(builder, vecPtrAt<FreyaType>(expr->type_args, i),
                 scope);
    }
    for (std::size_t i = 0; i < expr->args.count; i++) {
        walkExpr(builder, vecPtrAt<FreyaExpr>(expr->args, i), scope);
    }
}

void walkExpr(Builder &builder, const FreyaExpr *expr,
              std::size_t scope) {
    if (expr == nullptr) {
        return;
    }
    switch (expr->kind) {
    case FREYA_EXPR_NAME: {
        std::string alias = textOf(expr->module_alias);
        if (!alias.empty()) {
            builder.addReference(alias, rangeOf(expr->span, alias.size()),
                                 ReferenceRole::Qualified, "", scope);
            builder.addReference(
                textOf(expr->text),
                builder.findName(expr->span.offset + alias.size(),
                                 textOf(expr->text)),
                ReferenceRole::Name, alias, scope);
        } else {
            builder.addReference(textOf(expr->text),
                                 rangeOf(expr->span,
                                         std::strlen(textOf(expr->text).c_str())),
                                 ReferenceRole::Name, "", scope);
        }
        break;
    }
    case FREYA_EXPR_CALL: {
        const FreyaExpr *callee = expr->left;
        if (callee != nullptr && callee->kind == FREYA_EXPR_NAME) {
            std::string alias = textOf(callee->module_alias);
            if (!alias.empty()) {
                builder.addReference(alias, rangeOf(callee->span, alias.size()),
                                     ReferenceRole::Qualified, "", scope);
                builder.addReference(
                    textOf(callee->text),
                    builder.findName(callee->span.offset + alias.size(),
                                     textOf(callee->text)),
                    ReferenceRole::Call, alias, scope);
            } else {
                builder.addReference(
                    textOf(callee->text),
                    rangeOf(callee->span,
                            std::strlen(textOf(callee->text).c_str())),
                    ReferenceRole::Call, "", scope);
            }
            recordArguments(builder, builder.lastReference(), expr);
        } else if (callee != nullptr &&
                   callee->kind == FREYA_EXPR_FIELD &&
                   callee->text != nullptr) {
            std::string receiver;
            if (callee->left != nullptr &&
                callee->left->kind == FREYA_EXPR_NAME) {
                receiver = textOf(callee->left->text);
            }
            builder.addReference(
                textOf(callee->text),
                builder.findName(callee->span.offset,
                                 textOf(callee->text)),
                ReferenceRole::Method, receiver, scope);
            builder.lastReference().receiverType =
                inferType(builder, callee->left, scope);
            recordArguments(builder, builder.lastReference(), expr);
            walkExpr(builder, callee->left, scope);
        } else {
            walkExpr(builder, callee, scope);
        }
        walkCallArguments(builder, expr, scope);
        break;
    }
    case FREYA_EXPR_METHOD_CALL: {
        std::string receiver;
        if (expr->left != nullptr &&
            expr->left->kind == FREYA_EXPR_NAME) {
            receiver = textOf(expr->left->text);
        }
        builder.addReference(
            textOf(expr->text),
            builder.findName(expr->span.offset, textOf(expr->text)),
            ReferenceRole::Method, receiver, scope);
        builder.lastReference().receiverType =
            inferType(builder, expr->left, scope);
        recordArguments(builder, builder.lastReference(), expr);
        walkExpr(builder, expr->left, scope);
        walkCallArguments(builder, expr, scope);
        break;
    }
    case FREYA_EXPR_FIELD:
        if (expr->text != nullptr) {
            std::string receiver;
            if (expr->left != nullptr &&
                expr->left->kind == FREYA_EXPR_NAME) {
                receiver = textOf(expr->left->text);
            }
            builder.addReference(
                textOf(expr->text),
                builder.findName(expr->span.offset,
                                 textOf(expr->text)),
                ReferenceRole::Field, receiver, scope);
            builder.lastReference().receiverType =
                inferType(builder, expr->left, scope);
        }
        walkExpr(builder, expr->left, scope);
        break;
    case FREYA_EXPR_ENUM_VARIANT: {
        std::string qualifier = textOf(expr->resolved_name);
        std::string alias = textOf(expr->module_alias);
        std::string member = textOf(expr->text);
        if (!alias.empty()) {
            builder.addReference(
                alias, builder.findName(expr->span.offset, alias),
                ReferenceRole::Qualified, "", scope);
            builder.addReference(
                qualifier,
                builder.findName(expr->span.offset + alias.size(),
                                 qualifier),
                ReferenceRole::Qualified, alias, scope);
            builder.addReference(
                member,
                builder.findName(expr->span.offset + alias.size() +
                                     qualifier.size(),
                                 member),
                expr->qualified_call ? ReferenceRole::Call
                                     : ReferenceRole::Variant,
                qualifier, scope);
        } else if (expr->bare_builtin_variant) {
            builder.addReference(member,
                                 rangeOf(expr->span, member.size()),
                                 expr->qualified_call
                                     ? ReferenceRole::Call
                                     : ReferenceRole::Variant,
                                 qualifier, scope);
        } else if (!qualifier.empty() && qualifier != member) {
            builder.addReference(
                qualifier, rangeOf(expr->span, qualifier.size()),
                ReferenceRole::Qualified, "", scope);
            builder.addReference(
                member,
                builder.findName(expr->span.offset + qualifier.size(),
                                 member),
                expr->qualified_call ? ReferenceRole::Call
                                     : ReferenceRole::Variant,
                qualifier, scope);
        } else {
            builder.addReference(member,
                                 rangeOf(expr->span, member.size()),
                                 ReferenceRole::Variant, qualifier,
                                 scope);
        }
        if (expr->qualified_call || expr->args.count > 0) {
            recordArguments(builder, builder.lastReference(), expr);
        }
        walkCallArguments(builder, expr, scope);
        break;
    }
    case FREYA_EXPR_CONSTRUCTION: {
        std::string name = expr->is_new_expr
                               ? textOf(expr->resolved_name)
                               : textOf(expr->text);
        if (name.empty()) name = textOf(expr->text);
        std::string alias = textOf(expr->module_alias);
        if (!alias.empty()) {
            builder.addReference(
                alias, rangeOf(expr->span, alias.size()),
                ReferenceRole::Qualified, "", scope);
            builder.addReference(
                name,
                builder.findName(expr->span.offset + alias.size(),
                                 name),
                ReferenceRole::Type, alias, scope);
        } else if (expr->is_new_expr) {
            builder.addReference(
                name,
                builder.findName(expr->span.offset, name),
                ReferenceRole::Call, "", scope);
            recordArguments(builder, builder.lastReference(), expr);
        } else {
            builder.addReference(name, rangeOf(expr->span, name.size()),
                                 ReferenceRole::Type, "", scope);
        }
        for (std::size_t i = 0; i < expr->type_args.count; i++) {
            walkType(builder, vecPtrAt<FreyaType>(expr->type_args, i),
                     scope);
        }
        for (std::size_t i = 0; i < expr->fields.count; i++) {
            const FreyaFieldInit *field =
                vecAt<FreyaFieldInit>(expr->fields, i);
            builder.addReference(textOf(field->name),
                                 rangeOf(field->span,
                                         std::strlen(textOf(field->name).c_str())),
                                 ReferenceRole::Field, name, scope);
            builder.lastReference().receiverType = name;
            walkExpr(builder, field->value, scope);
        }
        break;
    }
    case FREYA_EXPR_LAMBDA:
        if (expr->lambda != nullptr) {
            for (std::size_t i = 0;
                 i < expr->lambda->declared_captures.count; i++) {
                const FreyaCaptureDecl *decl =
                    vecAt<FreyaCaptureDecl>(
                        expr->lambda->declared_captures, i);
                builder.addReference(
                    textOf(decl->name),
                    rangeOf(decl->span,
                            std::strlen(textOf(decl->name).c_str())),
                    ReferenceRole::Name, "", scope);
            }
            std::size_t lambdaScope = builder.childScope(
                expr->span.offset, scope);
            std::size_t symbolsBefore =
                builder.out.file_.symbols.size();
            std::size_t referencesBefore =
                builder.out.file_.references.size();
            for (std::size_t i = 0; i < expr->lambda->params.count;
                 i++) {
                const FreyaParam *param =
                    vecAt<FreyaParam>(expr->lambda->params, i);
                Symbol symbol;
                symbol.name = textOf(param->name);
                symbol.kind = SymbolKind::Parameter;
                symbol.uri = builder.out.uri_;
                symbol.nameRange =
                    rangeOf(param->span, symbol.name.size());
                symbol.fullRange = symbol.nameRange;
                symbol.typeName = renderType(param->type);
                symbol.detail = paramDetail(param);
                symbol.isMutable = param->is_mutable;
                symbol.isReference = param->is_reference;
                symbol.scopeOffset = lambdaScope;
                symbol.container = "ANONYMOUS FUNCTION";
                builder.out.file_.symbols.push_back(symbol);
                walkType(builder, param->type, lambdaScope);
            }
            for (std::size_t i = 0; i < expr->lambda->body.count;
                 i++) {
                walkStmt(builder,
                         vecPtrAt<FreyaStmt>(expr->lambda->body, i),
                         lambdaScope, "");
            }
            builder.setScopeEnd(lambdaScope,
                                builder.blockEnd(expr->span.offset));
            if (expr->lambda->capture_mode == FREYA_CAPTURE_AUTO) {
                /* Name what AUTO CAPTURE captured: free
                   variables of the body that resolve to a
                   binding declared before this anonymous
                   function, in first-use order. Globals,
                   functions, and constants are not captures. */
                std::vector<std::string> captured;
                for (std::size_t i = referencesBefore;
                     i < builder.out.file_.references.size(); i++) {
                    const Reference &ref =
                        builder.out.file_.references[i];
                    if (ref.role != ReferenceRole::Name &&
                        ref.role != ReferenceRole::Call) {
                        continue;
                    }
                    bool shadowed = false;
                    for (std::size_t j = symbolsBefore;
                         j < builder.out.file_.symbols.size();
                         j++) {
                        const Symbol &inner =
                            builder.out.file_.symbols[j];
                        if (inner.name == ref.name &&
                            (inner.kind == SymbolKind::Variable ||
                             inner.kind ==
                                 SymbolKind::Parameter) &&
                            inner.nameRange.offset <
                                ref.range.offset) {
                            shadowed = true;
                        }
                    }
                    if (shadowed) {
                        continue;
                    }
                    const Symbol *outer = nullptr;
                    for (std::size_t j = 0; j < symbolsBefore;
                         j++) {
                        const Symbol &candidate =
                            builder.out.file_.symbols[j];
                        if (candidate.name == ref.name &&
                            builder.scopeChain(scope).size() > 0 &&
                            std::find(builder.scopeChain(scope).begin(),
                                      builder.scopeChain(scope).end(),
                                      candidate.scopeOffset) !=
                                builder.scopeChain(scope).end() &&
                            (candidate.kind ==
                                 SymbolKind::Variable ||
                             candidate.kind ==
                                 SymbolKind::Parameter) &&
                            (candidate.visibleFrom == 0
                                 ? candidate.nameRange.offset
                                 : candidate.visibleFrom) <=
                                expr->span.offset) {
                            outer = &candidate;
                        }
                    }
                    if (outer == nullptr) {
                        continue;
                    }
                    std::string entry = ref.name;
                    if (outer->isMutable) {
                        entry += " (shared cell)";
                    }
                    bool seen = false;
                    for (const std::string &existing : captured) {
                        if (existing == entry) {
                            seen = true;
                        }
                    }
                    if (!seen) {
                        captured.push_back(entry);
                    }
                }
                FileSymbols::CaptureHint hint;
                hint.offset = expr->lambda->capture_list_span.offset +
                              expr->lambda->capture_list_span.length;
                hint.label = "captures ";
                if (captured.empty()) {
                    hint.label += "nothing";
                } else {
                    for (std::size_t i = 0; i < captured.size();
                         i++) {
                        if (i > 0) {
                            hint.label += ", ";
                        }
                        hint.label += captured[i];
                    }
                }
                builder.out.file_.captureHints.push_back(hint);
            }
        }
        break;
    case FREYA_EXPR_MATCH: {
        walkExpr(builder, expr->left, scope);
        std::string scrutinee = inferType(builder, expr->left, scope);
        for (std::size_t i = 0; i < expr->arms.count; i++) {
            const FreyaMatchArm *arm =
                vecAt<FreyaMatchArm>(expr->arms, i);
            std::size_t armScope = builder.childScope(
                arm->pattern != nullptr ? arm->pattern->span.offset
                                        : expr->span.offset + i + 1,
                scope);
            walkPattern(builder, arm->pattern, armScope, "",
                        scrutinee);
            walkExpr(builder, arm->guard, armScope);
            walkExpr(builder, arm->value, armScope);
            builder.setScopeEnd(
                armScope,
                i + 1 < expr->arms.count
                    ? vecAt<FreyaMatchArm>(expr->arms, i + 1)
                          ->pattern->span.offset
                    : builder.blockEnd(expr->span.offset));
        }
        break;
    }
    case FREYA_EXPR_FUNCTION_REF: {
        std::string alias = textOf(expr->module_alias);
        if (!alias.empty()) {
            builder.addReference(alias, rangeOf(expr->span, alias.size()),
                                 ReferenceRole::Qualified, "", scope);
            builder.addReference(
                textOf(expr->text),
                builder.findName(expr->span.offset + alias.size(),
                                 textOf(expr->text)),
                ReferenceRole::Name, alias, scope);
        } else {
            builder.addReference(
                textOf(expr->text),
                rangeOf(expr->span,
                        std::strlen(textOf(expr->text).c_str())),
                ReferenceRole::Name, "", scope);
        }
        for (std::size_t i = 0; i < expr->type_args.count; i++) {
            walkType(builder, vecPtrAt<FreyaType>(expr->type_args, i),
                     scope);
        }
        break;
    }
    case FREYA_EXPR_COLLECTION_LITERAL: {
        std::string name = textOf(expr->text);
        std::string alias = textOf(expr->module_alias);
        if (!alias.empty()) {
            builder.addReference(alias, rangeOf(expr->span, alias.size()),
                                 ReferenceRole::Qualified, "", scope);
            builder.addReference(
                name,
                builder.findName(expr->span.offset + alias.size(), name),
                ReferenceRole::Type, alias, scope);
        } else if (!name.empty()) {
            builder.addReference(name, rangeOf(expr->span, name.size()),
                                 ReferenceRole::Type, "", scope);
        }
        for (std::size_t i = 0; i < expr->type_args.count; i++) {
            walkType(builder, vecPtrAt<FreyaType>(expr->type_args, i),
                     scope);
        }
        for (std::size_t i = 0; i < expr->args.count; i++) {
            walkExpr(builder, vecPtrAt<FreyaExpr>(expr->args, i), scope);
        }
        for (std::size_t i = 0; i < expr->fields.count; i++) {
            const FreyaFieldInit *field =
                vecAt<FreyaFieldInit>(expr->fields, i);
            walkExpr(builder, field->value, scope);
        }
        break;
    }
    default:
        walkExpr(builder, expr->left, scope);
        walkExpr(builder, expr->right, scope);
        for (std::size_t i = 0; i < expr->args.count; i++) {
            walkExpr(builder, vecPtrAt<FreyaExpr>(expr->args, i),
                     scope);
        }
        for (std::size_t i = 0; i < expr->fields.count; i++) {
            const FreyaFieldInit *field =
                vecAt<FreyaFieldInit>(expr->fields, i);
            walkExpr(builder, field->value, scope);
        }
        for (std::size_t i = 0; i < expr->type_args.count; i++) {
            walkType(builder, vecPtrAt<FreyaType>(expr->type_args, i),
                     scope);
        }
        /* An AS target is a written type: hover, references,
           and semantic tokens cover it, including a SHARED
           DYNAMIC trait. */
        walkType(builder, expr->convert_type, scope);
        break;
    }
}

std::size_t addLocal(Builder &builder, const std::string &name,
              ByteRange range, const std::string &typeName,
              bool inferred, bool isMutable, std::size_t scope,
              const std::string &container,
              std::size_t visibleFrom = 0,
              const std::string &detailPrefix = "") {
    if (name.empty() || name == "_") {
        return static_cast<std::size_t>(-1);
    }
    Symbol symbol;
    symbol.name = name;
    symbol.kind = SymbolKind::Variable;
    symbol.uri = builder.out.uri_;
    symbol.nameRange = range;
    symbol.fullRange = range;
    symbol.typeName = typeName;
    symbol.typeIsInferred = inferred;
    symbol.isMutable = isMutable;
    symbol.container = container;
    symbol.scopeOffset = scope;
    symbol.visibleFrom = visibleFrom;
    symbol.isReference =
        detailPrefix.find("REFERENCE") != std::string::npos;
    symbol.detail =
        (detailPrefix.empty()
             ? std::string(isMutable ? "MUTABLE VALUE "
                                     : "IMMUTABLE VALUE ")
             : detailPrefix) +
        name + (typeName.empty() ? "" : ": " + typeName);
    builder.out.file_.symbols.push_back(std::move(symbol));
    return builder.out.file_.symbols.size() - 1;
}

void walkPattern(Builder &builder, const FreyaPattern *pattern,
                 std::size_t scope, const std::string &container,
                 const std::string &typeName) {
    if (pattern == nullptr) {
        return;
    }
    switch (pattern->kind) {
    case FREYA_PATTERN_BINDING:
    case FREYA_PATTERN_NAME:
        /* A name pattern may be a unit variant; analysis
           cannot tell without the checker, so it records a
           binding only when no enum variant of that name is
           declared in this file. */
        if (pattern->kind == FREYA_PATTERN_BINDING ||
            findTopLevel(builder, textOf(pattern->name)) == nullptr) {
            builder.ensureSymbolIndexes();
            bool variant =
                builder.variantByName.count(
                    textOf(pattern->name)) != 0;
            if (!variant) {
                addLocal(builder, textOf(pattern->name),
                         rangeOf(pattern->span,
                                 std::strlen(textOf(pattern->name).c_str())),
                         typeName, !typeName.empty(),
                         pattern->is_mutable, scope, container, 0,
                         std::string(pattern->is_mutable ? "MUTABLE "
                                                          : "IMMUTABLE ") +
                             (pattern->is_reference ? "REFERENCE "
                                                    : "VALUE ") +
                             (pattern->is_shadow ? "SHADOW " : ""));
            } else {
                builder.addReference(
                    textOf(pattern->name),
                    rangeOf(pattern->span,
                            std::strlen(textOf(pattern->name).c_str())),
                    ReferenceRole::Variant, "", scope);
            }
        }
        break;
    case FREYA_PATTERN_VARIANT: {
        std::string qualifier = textOf(pattern->qualifier);
        std::string name = textOf(pattern->name);
        if (!qualifier.empty()) {
            builder.addReference(
                qualifier, rangeOf(pattern->span, qualifier.size()),
                ReferenceRole::Qualified,
                textOf(pattern->module_alias), scope);
            builder.addReference(
                name,
                builder.findName(pattern->span.offset +
                                     qualifier.size(),
                                 name),
                ReferenceRole::Variant, qualifier, scope);
        } else {
            builder.addReference(name, rangeOf(pattern->span, name.size()),
                                 ReferenceRole::Variant, "", scope);
        }
        std::string payload;
        if (qualifier == "Maybe" &&
            (name == "Some" || name == "None")) {
            payload = typeArgumentOf(typeName, "Maybe");
        } else if (qualifier == "Result" &&
                   (name == "Success" || name == "Failure")) {
            std::vector<std::string> parts =
                splitTypeArgs(typeArgumentOf(typeName, "Result"));
            if (name == "Success" && !parts.empty())
                payload = parts[0];
            if (name == "Failure" && parts.size() > 1)
                payload = parts[1];
        } else if (qualifier == "JsonValue") {
            if (name == "Boolean") payload = "boolean";
            else if (name == "Number") payload = "float";
            else if (name == "String") payload = "string";
            else if (name == "Array") payload = "ARRAY OF JsonValue";
            else if (name == "Object")
                payload = "Map OF string TO JsonValue";
        } else if (!qualifier.empty()) {
            builder.ensureSymbolIndexes();
            auto found = builder.variantByContainerName.find(
                qualifier + '\x1f' + name);
            if (found != builder.variantByContainerName.end()) {
                const Symbol &variant =
                    builder.out.file_.symbols[found->second];
                if (!variant.parameterTypes.empty()) {
                    std::string entry = variant.parameterTypes[0];
                    std::size_t colon = entry.find(": ");
                    payload = colon == std::string::npos
                                  ? entry
                                  : entry.substr(colon + 2);
                    std::vector<std::string> args = splitTypeArgs(
                        typeArgumentOf(typeName, qualifier));
                    payload = substituteType(
                        payload, variant.receiverTypeParams, args);
                }
            }
        }
        walkPattern(builder, pattern->sub, scope, container, payload);
        break;
    }
    case FREYA_PATTERN_STRUCT: {
        std::string name = textOf(pattern->name);
        if (!name.empty()) {
            builder.addReference(name, rangeOf(pattern->span, name.size()),
                                 ReferenceRole::Type,
                                 textOf(pattern->module_alias), scope);
        }
        for (std::size_t i = 0; i < pattern->fields.count; i++) {
            const FreyaPatternField *field =
                vecAt<FreyaPatternField>(pattern->fields, i);
            builder.addReference(
                textOf(field->name),
                rangeOf(field->span,
                        std::strlen(textOf(field->name).c_str())),
                ReferenceRole::Field, name, scope);
            builder.lastReference().receiverType =
                typeName.empty() ? name : typeName;
            std::string fieldType;
            builder.ensureSymbolIndexes();
            auto found = builder.fieldByContainerName.find(
                name + '\x1f' + textOf(field->name));
            if (found != builder.fieldByContainerName.end()) {
                fieldType =
                    builder.out.file_.symbols[found->second].typeName;
            }
            walkPattern(builder, field->pattern, scope, container,
                        fieldType);
        }
        break;
    }
    case FREYA_PATTERN_TUPLE: {
        std::vector<std::string> parts;
        if (typeName.starts_with("(") && typeName.ends_with(")")) {
            std::string inner =
                typeName.substr(1, typeName.size() - 2);
            int depth = 0;
            std::size_t start = 0;
            for (std::size_t i = 0; i < inner.size(); i++) {
                if (inner[i] == '(') depth++;
                if (inner[i] == ')') depth--;
                if (depth == 0 && inner[i] == ',') {
                    parts.push_back(inner.substr(start, i - start));
                    start = i + 2;
                    i++;
                }
            }
            parts.push_back(inner.substr(start));
        }
        for (std::size_t i = 0; i < pattern->elems.count; i++) {
            walkPattern(builder,
                        vecPtrAt<FreyaPattern>(pattern->elems, i),
                        scope, container,
                        i < parts.size() ? parts[i] : "");
        }
        break;
    }
    case FREYA_PATTERN_AT:
        addLocal(builder, textOf(pattern->name),
                 rangeOf(pattern->span,
                         std::strlen(textOf(pattern->name).c_str())),
                 typeName, !typeName.empty(), pattern->is_mutable,
                 scope, container, 0,
                 std::string(pattern->is_mutable ? "MUTABLE "
                                                  : "IMMUTABLE ") +
                     (pattern->is_reference ? "REFERENCE " : "VALUE ") +
                     (pattern->is_shadow ? "SHADOW " : ""));
        walkPattern(builder, pattern->sub, scope, container, typeName);
        break;
    default:
        walkPattern(builder, pattern->sub, scope, container, typeName);
        break;
    }
}

void walkBlock(Builder &builder, const FreyaVec &body,
               std::size_t scope, const std::string &container) {
    for (std::size_t i = 0; i < body.count; i++) {
        walkStmt(builder, vecPtrAt<FreyaStmt>(body, i), scope,
                 container);
    }
}

void walkStmt(Builder &builder, const FreyaStmt *stmt,
              std::size_t scope, const std::string &container) {
    if (stmt == nullptr) {
        return;
    }
    switch (stmt->kind) {
    case FREYA_STMT_VARIABLE: {
        walkExpr(builder, stmt->expr, scope);
        walkType(builder, stmt->declared, scope);
        std::string typeName = renderType(stmt->declared);
        bool inferred = false;
        if (stmt->declared == nullptr) {
            typeName = inferType(builder, stmt->expr, scope);
            inferred = !typeName.empty();
        }
        if (stmt->name != nullptr) {
            std::size_t idx = addLocal(
                builder, stmt->name,
                builder.findName(stmt->span.offset, stmt->name),
                typeName, inferred, stmt->is_mutable, scope,
                container, builder.statementEnd(stmt->span.offset),
                std::string(stmt->is_mutable ? "MUTABLE "
                                              : "IMMUTABLE ") +
                    (stmt->is_reference ? "REFERENCE " : "VALUE ") +
                    (stmt->is_shadow ? "SHADOW " : "") + "VARIABLE ");
            if (idx != static_cast<std::size_t>(-1)) {
                Symbol &symbol = builder.out.file_.symbols[idx];
                if (stmt->expr != nullptr &&
                    stmt->expr->kind == FREYA_EXPR_LAMBDA) {
                    fillCallableFromLambda(symbol,
                                           stmt->expr->lambda,
                                           stmt->name);
                } else if (typeName.starts_with("Function(")) {
                    fillCallableFromType(symbol, typeName,
                                         stmt->name);
                }
            }
        }
        for (std::size_t i = 0; i < stmt->bindings.count; i++) {
            const FreyaBinding *binding =
                vecAt<FreyaBinding>(stmt->bindings, i);
            if (binding->name != nullptr) {
                addLocal(builder, binding->name,
                         rangeOf(binding->span,
                                 std::strlen(binding->name)),
                         renderType(binding->type), false,
                         binding->is_mutable,
                         scope, container, 0,
                         std::string(binding->is_mutable ? "MUTABLE "
                                                          : "IMMUTABLE ") +
                             (binding->is_reference ? "REFERENCE "
                                                    : "VALUE ") +
                             (binding->is_shadow ? "SHADOW " : ""));
            }
        }
        break;
    }
    case FREYA_STMT_FOR: {
        walkExpr(builder, stmt->expr, scope);
        walkExpr(builder, stmt->range_end, scope);
        walkType(builder, stmt->declared, scope);
        std::string typeName = renderType(stmt->declared);
        bool inferred = false;
        if (stmt->declared == nullptr) {
            std::string iterable = inferType(builder, stmt->expr, scope);
            if (iterable == "range") {
                typeName = "integer";
                inferred = true;
            } else if (iterable.starts_with("ARRAY OF ") ||
                       iterable.starts_with("SHARED ARRAY OF ")) {
                typeName = iterable.substr(
                    iterable.starts_with("SHARED ") ? 16 : 9);
                if (typeName.starts_with("(") &&
                    typeName.ends_with(")")) {
                    typeName =
                        typeName.substr(1, typeName.size() - 2);
                }
                inferred = true;
            } else if (iterable == "string") {
                typeName = "character";
                inferred = true;
            } else if (baseTypeNameOfRendered(iterable) ==
                       "Iterator") {
                typeName = typeArgumentOf(iterable, "Iterator");
                inferred = !typeName.empty();
            } else if (baseTypeNameOfRendered(iterable) == "Set") {
                typeName = typeArgumentOf(iterable, "Set");
                inferred = !typeName.empty();
            } else if (baseTypeNameOfRendered(iterable) == "Map") {
                std::vector<std::string> parts = splitTypeArgs(
                    typeArgumentOf(iterable, "Map"));
                if (parts.size() > 1) {
                    typeName = "(" + parts[0] + ", " + parts[1] + ")";
                    inferred = true;
                }
            }
        }
        std::size_t forScope =
            builder.childScope(stmt->span.offset, scope);
        if (stmt->name != nullptr) {
            addLocal(builder, stmt->name,
                     builder.findName(stmt->span.offset, stmt->name),
                     typeName, inferred, stmt->is_mutable, forScope,
                     container, 0,
                     std::string(stmt->is_mutable ? "MUTABLE "
                                                   : "IMMUTABLE ") +
                         (stmt->is_reference ? "REFERENCE " : "VALUE ") +
                         (stmt->is_shadow ? "SHADOW " : ""));
        }
        for (std::size_t i = 0; i < stmt->bindings.count; i++) {
            const FreyaBinding *binding =
                vecAt<FreyaBinding>(stmt->bindings, i);
            if (binding->name != nullptr) {
                addLocal(builder, binding->name,
                         rangeOf(binding->span,
                                 std::strlen(binding->name)),
                         renderType(binding->type), false,
                         binding->is_mutable, scope, container, 0,
                         std::string(binding->is_mutable ? "MUTABLE "
                                                          : "IMMUTABLE ") +
                             (binding->is_reference ? "REFERENCE "
                                                    : "VALUE ") +
                             (binding->is_shadow ? "SHADOW " : ""));
            }
        }
        walkBlock(builder, stmt->body, forScope, container);
        builder.setScopeEnd(forScope,
                            builder.blockEnd(stmt->span.offset));
        break;
    }
    case FREYA_STMT_USING: {
        std::size_t usingScope =
            builder.childScope(stmt->span.offset, scope);
        walkExpr(builder, stmt->expr, scope);
        walkType(builder, stmt->declared, scope);
        if (stmt->name != nullptr) {
            addLocal(builder, stmt->name,
                     builder.findName(stmt->span.offset, stmt->name),
                     renderType(stmt->declared), false, stmt->is_mutable,
                     usingScope, container, 0,
                     std::string(stmt->is_mutable ? "MUTABLE "
                                                   : "IMMUTABLE ") +
                         (stmt->is_reference ? "REFERENCE " : "VALUE ") +
                         (stmt->is_shadow ? "SHADOW " : ""));
        }
        walkBlock(builder, stmt->body, usingScope, container);
        builder.setScopeEnd(usingScope,
                            builder.blockEnd(stmt->span.offset));
        if (stmt->target != nullptr)
            walkExpr(builder, stmt->target, scope);
        break;
    }
    case FREYA_STMT_IF:
        for (std::size_t i = 0; i < stmt->branches.count; i++) {
            const FreyaBranch *branch =
                vecAt<FreyaBranch>(stmt->branches, i);
            walkExpr(builder, branch->condition, scope);
            std::size_t branchScope = builder.childScope(
                branch->condition != nullptr
                    ? branch->condition->span.offset
                    : stmt->span.offset + i + 1,
                scope);
            walkBlock(builder, branch->body, branchScope, container);
            builder.setScopeEnd(
                branchScope, builder.blockEnd(stmt->span.offset));
        }
        break;
    case FREYA_STMT_WHILE:
        walkExpr(builder, stmt->expr, scope);
        {
            std::size_t whileScope =
                builder.childScope(stmt->span.offset, scope);
            walkBlock(builder, stmt->body, whileScope, container);
            builder.setScopeEnd(
                whileScope, builder.blockEnd(stmt->span.offset));
        }
        break;
    case FREYA_STMT_MATCH: {
        walkExpr(builder, stmt->expr, scope);
        std::string scrutinee = inferType(builder, stmt->expr, scope);
        for (std::size_t i = 0; i < stmt->arms.count; i++) {
            const FreyaMatchArm *arm = vecAt<FreyaMatchArm>(stmt->arms, i);
            std::size_t armScope = builder.childScope(
                arm->pattern != nullptr ? arm->pattern->span.offset
                                        : stmt->span.offset + i + 1,
                scope);
            walkPattern(builder, arm->pattern, armScope, container,
                        scrutinee);
            walkExpr(builder, arm->guard, armScope);
            walkBlock(builder, arm->body, armScope, container);
            builder.setScopeEnd(
                armScope,
                i + 1 < stmt->arms.count
                    ? vecAt<FreyaMatchArm>(stmt->arms, i + 1)
                          ->pattern->span.offset
                    : builder.blockEnd(stmt->span.offset));
        }
        break;
    }
    case FREYA_STMT_SELECT:
        for (std::size_t i = 0; i < stmt->select_arms.count; i++) {
            const FreyaSelectArm *arm =
                vecAt<FreyaSelectArm>(stmt->select_arms, i);
            walkExpr(builder, arm->channel, scope);
            walkExpr(builder, arm->value, scope);
            std::size_t armScope =
                builder.childScope(arm->span.offset, scope);
            if (arm->binding != nullptr) {
                std::string typeName = renderType(arm->binding_type);
                if (typeName == "?") typeName.clear();
                bool inferred = false;
                if (typeName.empty()) {
                    std::string channelResult =
                        inferType(builder, arm->channel, scope);
                    if (channelResult == "boolean" ||
                        channelResult.starts_with("Maybe OF ")) {
                        typeName = channelResult;
                        inferred = true;
                    } else if (arm->kind == FREYA_SELECT_SEND) {
                        typeName = "boolean";
                        inferred = true;
                    } else if (arm->kind == FREYA_SELECT_RECV) {
                        std::string channel =
                            inferType(builder, arm->channel, scope);
                        std::string elem =
                            typeArgumentOf(channel, "Channel");
                        if (!elem.empty()) {
                            typeName = "Maybe OF " + elem;
                            inferred = true;
                        }
                    }
                }
                addLocal(builder, arm->binding,
                         rangeOf(arm->binding_span,
                                 std::strlen(arm->binding)),
                         typeName, inferred,
                         arm->binding_is_mutable, armScope,
                         container, 0,
                         std::string(arm->binding_is_mutable
                                         ? "MUTABLE "
                                         : "IMMUTABLE ") +
                             (arm->binding_is_reference
                                  ? "REFERENCE "
                                  : "VALUE ") +
                             (arm->binding_is_shadow ? "SHADOW "
                                                     : ""));
            }
            walkBlock(builder, arm->body, armScope, container);
            builder.setScopeEnd(
                armScope,
                i + 1 < stmt->select_arms.count
                    ? vecAt<FreyaSelectArm>(stmt->select_arms, i + 1)
                          ->span.offset
                    : builder.blockEnd(stmt->span.offset));
        }
        break;
    case FREYA_STMT_DO_NOTHING:
        break;
    default:
        walkExpr(builder, stmt->target, scope);
        walkExpr(builder, stmt->expr, scope);
        walkBlock(builder, stmt->body, scope, container);
        break;
    }
}

} // namespace freya::lsp::detail
