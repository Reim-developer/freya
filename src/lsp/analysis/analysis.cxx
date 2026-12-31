#include "lsp/analysis/analysis.hxx"

#include <algorithm>
#include <cstring>
#include <set>
#include <unordered_map>
#include <utility>

#include "freya/checker.h"
#include "freya/lexer.h"
#include "freya/loader.h"
#include "freya/parser.h"
#include "lsp/core/uri.hxx"

#include "lsp/analysis/analysis_internal.hxx"

namespace freya::lsp {
namespace {

struct Arena {
    Arena() = default;
    FreyaArena *value = freya_arena_new();
    ~Arena() { freya_arena_free(value); }
    FreyaArena *release() {
        FreyaArena *released = value;
        value = nullptr;
        return released;
    }
    Arena(const Arena &) = delete;
    Arena &operator=(const Arena &) = delete;
};

bool isKeyword(FreyaTokenKind kind) {
    return kind >= FREYA_TOK_FUNCTION && kind <= FREYA_TOK_SHARED;
}

TokenClass tokenClass(FreyaTokenKind kind) {
    if (isKeyword(kind)) {
        return TokenClass::Keyword;
    }
    switch (kind) {
    case FREYA_TOK_COMMENT_BLOCK:
        return TokenClass::Comment;
    case FREYA_TOK_IDENT:
        return TokenClass::Identifier;
    case FREYA_TOK_INTEGER:
    case FREYA_TOK_FLOAT:
    case FREYA_TOK_CHARACTER:
        return TokenClass::Number;
    case FREYA_TOK_STRING:
    case FREYA_TOK_INTERP_START:
    case FREYA_TOK_INTERP_MID:
    case FREYA_TOK_INTERP_END:
        return TokenClass::String;
    default:
        return TokenClass::Operator;
    }
}

} // namespace

namespace detail {

std::string annotationArgText(const FreyaAnnotationArg *arg) {
    std::string result;
    if (arg->name != nullptr) {
        result += textOf(arg->name);
        result += " = ";
    }
    switch (arg->kind) {
    case FREYA_ANNOTATION_CONST_STRING:
        result += "\"";
        result.append(arg->text == nullptr ? "" : arg->text,
                      arg->text_length);
        result += "\"";
        break;
    case FREYA_ANNOTATION_CONST_INTEGER:
        result += std::to_string(arg->integer_value);
        break;
    case FREYA_ANNOTATION_CONST_FLOAT: {
        char buffer[64];
        std::snprintf(buffer, sizeof buffer, "%g", arg->float_value);
        result += buffer;
        break;
    }
    case FREYA_ANNOTATION_CONST_BOOLEAN:
        result += arg->boolean_value ? "TRUE" : "FALSE";
        break;
    case FREYA_ANNOTATION_CONST_NAME:
        result.append(arg->text == nullptr ? "" : arg->text,
                      arg->text_length);
        break;
    }
    return result;
}

std::string annotationText(const FreyaAnnotation *annotation) {
    std::string result;
    result += textOf(annotation->name);
    if (true) {
        result += "(";
        for (std::size_t i = 0; i < annotation->args.count; i++) {
            if (i > 0) {
                result += ", ";
            }
            result += annotationArgText(
                vecAt<FreyaAnnotationArg>(annotation->args, i));
        }
        result += ")";
    }
    return result;
}

/* Hover prefix: the ANNOTATIONS block as written. */
std::string annotationPrefix(const FreyaVec &annotations) {
    if (annotations.count == 0) {
        return "";
    }
    std::string result = "ANNOTATIONS\n";
    for (std::size_t i = 0; i < annotations.count; i++) {
        result += "\t";
        if (i > 0) {
            result += "AND ";
        }
        result += annotationText(
            vecAt<FreyaAnnotation>(annotations, i));
        result += "\n";
    }
    result += "END\n";
    return result;
}

void annotationReferences(Builder &builder,
                          const FreyaVec &annotations) {
    for (std::size_t i = 0; i < annotations.count; i++) {
        const FreyaAnnotation *annotation =
            vecAt<FreyaAnnotation>(annotations, i);
        std::string written = textOf(annotation->name);
        std::size_t cut = written.rfind("::");
        std::string leaf = cut == std::string::npos
                               ? written
                               : written.substr(cut + 2);
        std::string qualifier = cut == std::string::npos
                                    ? ""
                                    : written.substr(0, cut);
        /* The span starts at the entry name. For a qualified
           name the reference points at the leaf. */
        std::size_t offset = annotation->span.offset +
                             (cut == std::string::npos ? 0 : cut + 2);
        if (!qualifier.empty()) {
            builder.addReference(
                qualifier,
                {annotation->span.offset, qualifier.size()},
                ReferenceRole::Qualified, "", 0);
        }
        builder.addReference(leaf, {offset, leaf.size()},
                             ReferenceRole::Type, qualifier, 0);
    }
}

void walkBound(Builder &builder, const FreyaBound &bound,
               std::size_t scope) {
    std::string alias = textOf(bound.module_alias);
    std::string trait = textOf(bound.trait_name);
    if (!alias.empty()) {
        builder.addReference(
            alias, builder.findName(bound.span.offset, alias),
            ReferenceRole::Qualified, "", scope);
    }
    if (!trait.empty()) {
        std::size_t from = bound.span.offset +
                           (alias.empty() ? 0 : alias.size());
        builder.addReference(trait, builder.findName(from, trait),
                             ReferenceRole::Type, alias, scope);
    }
    for (std::size_t i = 0; i < bound.type_args.count; i++) {
        walkType(builder, vecPtrAt<FreyaType>(bound.type_args, i),
                 scope);
    }
}

void walkBoundExpr(Builder &builder, const FreyaBoundExpr *expr,
                   std::size_t scope) {
    if (expr == nullptr) {
        return;
    }
    switch (expr->kind) {
    case FREYA_BOUND_EXPR_TRAIT:
        walkBound(builder, expr->bound, scope);
        break;
    case FREYA_BOUND_EXPR_TYPE:
        walkType(builder, expr->type, scope);
        break;
    case FREYA_BOUND_EXPR_AND:
    case FREYA_BOUND_EXPR_OR:
        walkBoundExpr(builder, expr->left, scope);
        walkBoundExpr(builder, expr->right, scope);
        break;
    }
}

void extractTypeParams(Builder &builder, const FreyaVec &typeParams,
                       const std::string &container,
                       std::size_t parentOffset, std::size_t scope) {
    for (std::size_t i = 0; i < typeParams.count; i++) {
        const FreyaTypeParam *param =
            vecAt<FreyaTypeParam>(typeParams, i);
        Symbol symbol;
        symbol.name = textOf(param->name);
        symbol.kind = SymbolKind::TypeParameter;
        symbol.uri = builder.out.uri_;
        symbol.nameRange = rangeOf(param->span, symbol.name.size());
        symbol.fullRange = symbol.nameRange;
        symbol.detail = "WHERE " + symbol.name + ": ";
        if (param->bound_expr != nullptr) {
            symbol.detail += renderBoundExpr(param->bound_expr);
        } else if (param->bounds.count > 0) {
            for (std::size_t j = 0; j < param->bounds.count; j++) {
                if (j > 0) {
                    symbol.detail += " AND ";
                }
                symbol.detail +=
                    renderBound(*vecAt<FreyaBound>(param->bounds, j));
            }
        } else {
            symbol.detail += "typing::AnyType";
        }
        symbol.container = container;
        symbol.parentOffset = parentOffset;
        symbol.scopeOffset = scope;
        builder.out.file_.symbols.push_back(symbol);
        if (param->bound_expr != nullptr) {
            walkBoundExpr(builder, param->bound_expr, scope);
        } else {
            for (std::size_t j = 0; j < param->bounds.count; j++) {
                walkBound(builder,
                          *vecAt<FreyaBound>(param->bounds, j), scope);
            }
        }
    }
}

} // namespace detail

namespace {

using namespace detail;

/* End of one logical declaration line: parentheses may
   wrap, a trailing comma continues, and a WHERE, RETURNS,
   FROM LIBRARY, or SYMBOL clause may start the next line. */
std::size_t logicalEnd(Builder &builder, std::size_t start) {
    const std::string &source = builder.text();
    int depth = 0;
    bool inString = false;
    bool escaped = false;
    for (std::size_t i = start; i < source.size(); i++) {
        char ch = source[i];
        if (inString) {
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                inString = false;
            }
            continue;
        }
        if (ch == '"') {
            inString = true;
        } else if (ch == '(' || ch == '[') {
            depth++;
        } else if (ch == ')' || ch == ']') {
            if (depth > 0) {
                depth--;
            }
        } else if (ch == '\n' && depth == 0) {
            std::size_t prev = i;
            while (prev > start &&
                   (source[prev - 1] == ' ' ||
                    source[prev - 1] == '\t' ||
                    source[prev - 1] == '\r')) {
                prev--;
            }
            if (prev > start && source[prev - 1] == ',') {
                continue;
            }
            std::size_t next = i + 1;
            while (next < source.size() &&
                   (source[next] == ' ' || source[next] == '\t' ||
                    source[next] == '\r' || source[next] == '\n')) {
                next++;
            }
            std::string rest = source.substr(next, 16);
            if (rest.starts_with("WHERE ") ||
                rest.starts_with("RETURNS ") ||
                rest.starts_with("FROM LIBRARY") ||
                rest.starts_with("SYMBOL ")) {
                continue;
            }
            return i;
        }
    }
    return source.size();
}

std::string paramsText(const FreyaFunction *fn,
                       bool includeAnnotations, bool skipSelf) {
    std::string result;
    bool first = true;
    for (std::size_t i = 0; i < fn->params.count; i++) {
        const FreyaParam *param = vecAt<FreyaParam>(fn->params, i);
        if (skipSelf && textOf(param->name) == "SELF") {
            continue;
        }
        if (!first) {
            result += ", ";
        }
        first = false;
        if (includeAnnotations) {
            result += annotationPrefix(param->annotations);
        }
        result += paramDetail(param);
        if (fn->is_foreign_variadic &&
            i + 1 == fn->params.count) {
            result += ", ...";
        }
    }
    if (fn->is_foreign_variadic && fn->params.count == 0) {
        result += "...";
    }
    return result;
}

std::string displayName(const FreyaFunction *fn) {
    if (fn->is_constructor) {
        return "CONSTRUCTOR";
    }
    std::string name = textOf(fn->name);
    if (fn->is_property_setter && name.starts_with("$set$")) {
        return name.substr(5);
    }
    return name;
}

/* The declaration line as written, without the enclosing
   header: visibility tier, GENERIC marker, modifiers in
   source order, every parameter with its binding mode
   (SELF included), the full WHERE bounds, and the RETURNS
   mode. */
std::string functionLine(const FreyaFunction *fn,
                         bool includeAnnotations) {
    std::string result = visibilityName(fn->is_pub);
    result += " ";
    if (fn->is_constructor) {
        result += "CONSTRUCTOR(" +
                  paramsText(fn, includeAnnotations, false) + ")";
        return result;
    }
    if (fn->is_property) {
        result += "PROPERTY " + displayName(fn);
        if (fn->is_property_setter) {
            result += " SET(" +
                      paramsText(fn, includeAnnotations, true) + ")";
        } else {
            result += ": IMMUTABLE " +
                      std::string(fn->return_is_reference
                                      ? "REFERENCE "
                                      : "VALUE ") +
                      renderType(fn->return_type);
        }
        return result;
    }
    result += genericPrefix(fn->type_params);
    if (fn->is_static) {
        result += "STATIC ";
    }
    if (fn->is_overload) {
        result += "OVERLOAD ";
    }
    if (fn->is_async) {
        result += "ASYNCHRONOUS ";
    }
    if (fn->is_generator) {
        result += "GENERATOR ";
    }
    if (fn->is_unsafe || fn->is_foreign) {
        result += "UNSAFE ";
    }
    if (fn->is_foreign) {
        result += "FOREIGN ";
    }
    if (fn->is_native) {
        result += "NATIVE ";
    }
    result += "FUNCTION " + displayName(fn) + "(" +
              paramsText(fn, includeAnnotations, false) + ")" +
              whereClause(fn->type_params) +
              " RETURNS IMMUTABLE " +
              (fn->return_is_reference ? "REFERENCE " : "VALUE ") +
              renderType(fn->return_type);
    if (fn->is_foreign) {
        result += " FROM LIBRARY \"" +
                  textOf(fn->foreign_library) + "\"";
        if (fn->foreign_symbol != nullptr &&
            textOf(fn->foreign_symbol) != displayName(fn)) {
            result += " SYMBOL \"" + textOf(fn->foreign_symbol) +
                      "\"";
        }
    }
    return result;
}

std::string structHeader(const FreyaStructDecl *decl) {
    return std::string(visibilityName(decl->is_pub)) + " " +
           genericPrefix(decl->type_params) +
           (decl->is_class ? "CLASS " : "STRUCTURE ") +
           textOf(decl->name) + whereClause(decl->type_params);
}

std::string enumHeader(const FreyaEnumDecl *decl) {
    return std::string(visibilityName(decl->is_pub)) + " " +
           genericPrefix(decl->type_params) + "ENUMERATION " +
           textOf(decl->name) + whereClause(decl->type_params);
}

std::string traitHeader(const FreyaTraitDecl *decl) {
    std::string result = std::string(visibilityName(decl->is_pub)) +
                         " " + genericPrefix(decl->type_params) +
                         "TRAIT " + textOf(decl->name) +
                         whereClause(decl->type_params);
    if (decl->supertraits.count > 0) {
        result += ": ";
        for (std::size_t i = 0; i < decl->supertraits.count; i++) {
            if (i > 0) {
                result += " + ";
            }
            result += renderBound(
                *vecAt<FreyaBound>(decl->supertraits, i));
        }
    }
    return result;
}

std::string implementHeader(const FreyaImplementDecl *implement) {
    std::string result = genericPrefix(implement->type_params) +
                         "IMPLEMENT ";
    if (implement->trait_name != nullptr) {
        FreyaBound bound;
        bound.trait_name = implement->trait_name;
        bound.module_alias = implement->trait_module_alias;
        bound.type_args = implement->trait_args;
        bound.span = implement->span;
        result += renderBound(bound) + " FOR ";
    }
    result += renderType(implement->receiver) +
              whereClause(implement->type_params);
    return result;
}

std::string genericForm(const std::string &name,
                        const FreyaVec &typeParams) {
    std::string result = name;
    if (typeParams.count > 0) {
        result += " OF ";
        for (std::size_t i = 0; i < typeParams.count; i++) {
            if (i > 0) {
                result += " AND ";
            }
            result += textOf(
                vecAt<FreyaTypeParam>(typeParams, i)->name);
        }
    }
    return result;
}

void addNamedEndReference(Builder &builder, const std::string &name,
                          ByteRange range, ReferenceRole role,
                          std::size_t scope,
                          std::size_t targetOffset) {
    builder.addReference(name, range, role, "", scope);
    if (!builder.out.file_.references.empty() &&
        builder.lastReference().range.offset == range.offset) {
        builder.lastReference().targetOffset = targetOffset;
    }
}

Symbol functionSymbol(Builder &builder, const FreyaFunction *fn,
                      SymbolKind kind, const std::string &container,
                      const std::string &receiverType,
                      const std::string &contextHeader = "",
                      std::size_t parentOffset = 0) {
    Symbol symbol;
    symbol.name = displayName(fn);
    symbol.kind = fn->is_property ? SymbolKind::Property : kind;
    symbol.uri = builder.out.uri_;
    symbol.nameRange = fn->is_constructor
                           ? ByteRange{fn->span.offset, 11}
                           : builder.findName(fn->span.offset,
                                              symbol.name);
    std::size_t start = builder.declarationStart(fn->span.offset);
    std::size_t end = logicalEnd(builder, fn->span.offset);
    ByteRange endName;
    if (fn->has_body) {
        std::string endKind = fn->is_constructor
                                  ? "CONSTRUCTOR"
                                  : fn->is_property ? "PROPERTY"
                                                    : "FUNCTION";
        std::string endNameText =
            fn->is_constructor ? "" : symbol.name;
        std::size_t named = builder.namedEnd(
            fn->span.offset, endKind, endNameText, endName);
        if (named != 0) {
            end = named;
            if (!endNameText.empty()) {
                addNamedEndReference(
                    builder, endNameText, endName,
                    fn->is_property ? ReferenceRole::Method
                                    : ReferenceRole::Call,
                    fn->span.offset, symbol.nameRange.offset);
            }
        }
    }
    symbol.fullRange = {start, end > start ? end - start : 1};
    auto qualifyLine = [&](std::string line) {
        if (!container.empty() && !fn->is_constructor &&
            !fn->is_property) {
            std::string needle = "FUNCTION " + symbol.name + "(";
            std::size_t at = line.find(needle);
            if (at != std::string::npos) {
                std::string receiver =
                    receiverType.empty() ? container : receiverType;
                line.replace(at, needle.size(),
                             "FUNCTION " + receiver + "::" +
                                 symbol.name + "(");
            }
        }
        return line;
    };
    symbol.detail = annotationPrefix(fn->annotations);
    if (!contextHeader.empty()) {
        symbol.detail += contextHeader + "\n";
    }
    symbol.detail += qualifyLine(functionLine(fn, true));
    if (fn->is_property && !fn->is_property_setter) {
        symbol.signature = "";
    } else if (fn->is_constructor) {
        symbol.signature = functionLine(fn, false) +
                           " RETURNS IMMUTABLE VALUE " +
                           receiverType;
    } else {
        symbol.signature = qualifyLine(functionLine(fn, false));
    }
    if (!contextHeader.empty() && !symbol.signature.empty()) {
        symbol.signature = contextHeader + "\n" + symbol.signature;
    }
    annotationReferences(builder, fn->annotations);
    symbol.documentation = builder.docComment(fn->span.offset);
    symbol.container = container;
    symbol.parentOffset = parentOffset;
    symbol.typeName = receiverType;
    symbol.visibility = fn->is_pub;
    symbol.isPublic = fn->is_pub != 0;
    symbol.hasBody = fn->has_body != 0;
    symbol.isStatic = fn->is_static != 0;
    symbol.isAsync = fn->is_async != 0;
    symbol.isOverload = fn->is_overload != 0;
    symbol.returnType =
        std::string("IMMUTABLE ") +
        (fn->return_is_reference ? "REFERENCE " : "VALUE ") +
        renderType(fn->return_type);
    for (std::size_t i = 0; i < fn->params.count; i++) {
        const FreyaParam *param = vecAt<FreyaParam>(fn->params, i);
        symbol.parameterNames.push_back(textOf(param->name));
        symbol.parameterTypes.push_back(paramDetail(param));
        if (textOf(param->name) == "SELF") {
            symbol.isMutable = param->is_mutable != 0;
            symbol.isReference = param->is_reference != 0;
        }
    }
    return symbol;
}

void extractFunctionBody(Builder &builder, const FreyaFunction *fn,
                         const std::string &container,
                         std::size_t parentScope = 0) {
    std::size_t scope = builder.addScope(
        fn->span.offset, parentScope,
        builder.declarationStart(fn->span.offset));
    std::size_t ownerOffset =
        fn->is_constructor
            ? fn->span.offset
            : builder.findName(fn->span.offset, displayName(fn))
                  .offset;
    extractTypeParams(builder, fn->type_params, displayName(fn),
                      ownerOffset, scope);
    for (std::size_t i = 0; i < fn->params.count; i++) {
        const FreyaParam *param = vecAt<FreyaParam>(fn->params, i);
        Symbol symbol;
        symbol.name = textOf(param->name);
        symbol.kind = SymbolKind::Parameter;
        symbol.uri = builder.out.uri_;
        symbol.nameRange = rangeOf(param->span, symbol.name.size());
        symbol.fullRange = symbol.nameRange;
        symbol.typeName = renderType(param->type);
        symbol.detail = annotationPrefix(param->annotations) +
                        paramDetail(param);
        annotationReferences(builder, param->annotations);
        symbol.container = container;
        symbol.parentOffset = ownerOffset;
        symbol.isMutable = param->is_mutable != 0;
        symbol.isReference = param->is_reference != 0;
        symbol.scopeOffset = scope;
        builder.out.file_.symbols.push_back(symbol);
        walkType(builder, param->type, scope);
        walkExpr(builder, param->default_value, scope);
    }
    walkType(builder, fn->return_type, scope);
    walkBlock(builder, fn->body, scope, container);
    ByteRange endName;
    std::size_t end = 0;
    if (fn->has_body) {
        end = builder.namedEnd(
            fn->span.offset,
            fn->is_constructor
                ? "CONSTRUCTOR"
                : (fn->is_property ? "PROPERTY" : "FUNCTION"),
            fn->is_constructor ? "" : displayName(fn), endName);
    }
    if (end == 0) end = logicalEnd(builder, fn->span.offset);
    builder.setScopeEnd(scope, end);
}

} // namespace

namespace detail {

void extractProgram(Builder &builder, const FreyaProgram &program) {
    FileSymbols &file = builder.out.file_;
    for (std::size_t i = 0; i < program.imports.count; i++) {
        const FreyaImport *import =
            vecAt<FreyaImport>(program.imports, i);
        Import entry;
        entry.path = textOf(import->from_path);
        entry.crateName = textOf(import->crate_name);
        entry.itemName = textOf(import->item_name);
        entry.alias = textOf(import->alias);
        entry.isPublic = import->is_pub != 0;
        entry.visibility = import->is_pub;
        entry.synthetic = import->is_synthetic != 0;
        entry.range = {import->alias_span.offset,
                       import->alias_span.length};
        file.imports.push_back(entry);
        if (entry.synthetic || entry.path.empty() ||
            entry.itemName.empty()) {
            continue;
        }
        std::size_t start =
            builder.declarationStart(import->statement_span.offset);
        std::size_t lineEnd =
            logicalEnd(builder, import->statement_span.offset);
        Symbol symbol;
        symbol.name = entry.alias;
        symbol.kind = SymbolKind::Module;
        symbol.uri = builder.out.uri_;
        symbol.nameRange = entry.range;
        symbol.fullRange = {start, lineEnd - start};
        symbol.detail = std::string(import->is_pub == 2
                                        ? "EXPORT "
                                        : import->is_pub == 1
                                              ? "PUBLIC "
                                              : "") +
                        "FROM " + entry.path + " IMPORT " +
                        entry.itemName;
        if (entry.alias != entry.itemName) {
            symbol.detail += " AS " + entry.alias;
        }
        symbol.visibility = import->is_pub;
        symbol.isPublic = entry.isPublic;
        file.symbols.push_back(symbol);
    }
    for (std::size_t i = 0; i < program.uses.count; i++) {
        const FreyaUse *use = vecAt<FreyaUse>(program.uses, i);
        FileSymbols::Use entry;
        entry.fromPath = textOf(use->from_path);
        entry.name = textOf(use->name);
        entry.asName = textOf(use->as_name);
        entry.moduleAlias = entry.asName;
        entry.isPublic = use->is_pub != 0;
        entry.visibility = use->is_pub;
        entry.range = {use->alias_span.offset,
                       use->alias_span.length};
        file.uses.push_back(entry);
        if (!entry.name.empty()) {
            builder.addReference(
                entry.name,
                ByteRange{use->span.offset, use->span.length},
                ReferenceRole::Qualified, entry.asName, 0);
        }
    }

    struct Body {
        const FreyaFunction *fn;
        std::string container;
        std::size_t parentScope;
    };
    std::vector<Body> bodies;
    struct ClassInfo {
        std::size_t offset;
        std::size_t scope;
        std::string header;
        std::string form;
    };
    std::unordered_map<std::size_t, ClassInfo> classesBySpan;

    for (std::size_t i = 0; i < program.functions.count; i++) {
        const FreyaFunction *fn =
            vecAt<FreyaFunction>(program.functions, i);
        if (fn->is_comment_example) {
            continue;
        }
        if (fn->is_test || fn->is_setup || fn->is_teardown) {
            bodies.push_back({fn, "", 0});
            continue;
        }
        file.symbols.push_back(functionSymbol(
            builder, fn, SymbolKind::Function, "", ""));
        bodies.push_back({fn, displayName(fn), 0});
    }
    for (std::size_t i = 0; i < program.structs.count; i++) {
        const FreyaStructDecl *decl =
            vecAt<FreyaStructDecl>(program.structs, i);
        if (decl->is_builtin) {
            continue;
        }
        std::string header = structHeader(decl);
        std::size_t scope = builder.addScope(
            decl->span.offset, 0,
            builder.declarationStart(decl->span.offset));
        Symbol symbol;
        symbol.name = textOf(decl->name);
        symbol.kind = decl->is_class ? SymbolKind::Class
                                     : SymbolKind::Struct;
        symbol.uri = builder.out.uri_;
        symbol.nameRange =
            builder.findName(decl->span.offset, symbol.name);
        std::size_t start =
            builder.declarationStart(decl->span.offset);
        ByteRange endName;
        std::size_t end = builder.namedEnd(
            decl->span.offset,
            decl->is_class ? "CLASS" : "STRUCTURE", symbol.name,
            endName);
        if (end == 0) {
            end = logicalEnd(builder, decl->span.offset);
        } else {
            addNamedEndReference(builder, symbol.name, endName,
                                 ReferenceRole::Type, scope,
                                 symbol.nameRange.offset);
        }
        symbol.fullRange = {start, end - start};
        builder.setScopeEnd(scope, end);
        symbol.detail = annotationPrefix(decl->annotations) + header;
        symbol.typeName = genericForm(symbol.name, decl->type_params);
        annotationReferences(builder, decl->annotations);
        symbol.documentation = builder.docComment(decl->span.offset);
        symbol.visibility = decl->is_pub;
        symbol.isPublic = decl->is_pub != 0;
        file.symbols.push_back(symbol);
        if (decl->is_class) {
            classesBySpan[decl->span.offset] = {
                symbol.nameRange.offset, scope, header,
                symbol.typeName};
        }
        extractTypeParams(builder, decl->type_params, symbol.name,
                          symbol.nameRange.offset, scope);
        for (std::size_t j = 0; j < decl->fields.count; j++) {
            const FreyaStructField *field =
                vecAt<FreyaStructField>(decl->fields, j);
            Symbol member;
            member.name = textOf(field->name);
            member.kind = SymbolKind::Field;
            member.uri = builder.out.uri_;
            member.nameRange =
                rangeOf(field->span, member.name.size());
            std::size_t memberStart =
                builder.declarationStart(field->span.offset);
            std::size_t memberEnd =
                logicalEnd(builder, field->span.offset);
            member.fullRange = {memberStart,
                                memberEnd - memberStart};
            member.typeName = renderType(field->type);
            member.detail = annotationPrefix(field->annotations) +
                            header + "\n" +
                            visibilityName(field->is_pub) + " " +
                            bindingModeName(field->is_mutable != 0,
                                            field->is_reference != 0) +
                            " FIELD " + member.name + ": " +
                            member.typeName;
            if (field->initializer != nullptr) {
                const std::string &source = builder.text();
                std::size_t begin = field->initializer->span.offset;
                if (begin < source.size()) {
                    std::size_t finish = source.find('\n', begin);
                    if (finish == std::string::npos) {
                        finish = source.size();
                    }
                    while (finish > begin &&
                           (source[finish - 1] == ' ' ||
                            source[finish - 1] == '\t' ||
                            source[finish - 1] == '\r')) {
                        finish--;
                    }
                    member.detail +=
                        " = " + source.substr(begin, finish - begin);
                }
            }
            annotationReferences(builder, field->annotations);
            member.documentation =
                builder.docComment(field->span.offset);
            member.container = symbol.name;
            member.parentOffset = symbol.nameRange.offset;
            member.visibility = field->is_pub;
            member.isPublic = field->is_pub != 0;
            member.isReference = field->is_reference != 0;
            member.isMutable = field->is_mutable != 0;
            file.symbols.push_back(member);
            walkType(builder, field->type, scope);
            if (field->initializer != nullptr) {
                walkExpr(builder, field->initializer, scope);
            }
        }
    }
    for (std::size_t i = 0; i < program.enums.count; i++) {
        const FreyaEnumDecl *decl =
            vecAt<FreyaEnumDecl>(program.enums, i);
        if (decl->is_builtin) {
            continue;
        }
        std::string header = enumHeader(decl);
        std::size_t scope = builder.addScope(
            decl->span.offset, 0,
            builder.declarationStart(decl->span.offset));
        Symbol symbol;
        symbol.name = textOf(decl->name);
        symbol.kind = SymbolKind::Enum;
        symbol.uri = builder.out.uri_;
        symbol.nameRange =
            builder.findName(decl->span.offset, symbol.name);
        std::size_t start =
            builder.declarationStart(decl->span.offset);
        ByteRange endName;
        std::size_t end = builder.namedEnd(
            decl->span.offset, "ENUMERATION", symbol.name, endName);
        if (end == 0) {
            end = logicalEnd(builder, decl->span.offset);
        } else {
            addNamedEndReference(builder, symbol.name, endName,
                                 ReferenceRole::Type, scope,
                                 symbol.nameRange.offset);
        }
        symbol.fullRange = {start, end - start};
        builder.setScopeEnd(scope, end);
        symbol.detail = annotationPrefix(decl->annotations) + header;
        symbol.typeName = genericForm(symbol.name, decl->type_params);
        annotationReferences(builder, decl->annotations);
        symbol.documentation = builder.docComment(decl->span.offset);
        symbol.visibility = decl->is_pub;
        symbol.isPublic = decl->is_pub != 0;
        file.symbols.push_back(symbol);
        extractTypeParams(builder, decl->type_params, symbol.name,
                          symbol.nameRange.offset, scope);
        for (std::size_t j = 0; j < decl->variants.count; j++) {
            const FreyaEnumVariant *variant =
                vecAt<FreyaEnumVariant>(decl->variants, j);
            Symbol member;
            member.name = textOf(variant->name);
            member.kind = SymbolKind::EnumVariant;
            member.uri = builder.out.uri_;
            member.nameRange =
                rangeOf(variant->span, member.name.size());
            std::size_t memberStart =
                builder.declarationStart(variant->span.offset);
            std::size_t memberEnd =
                logicalEnd(builder, variant->span.offset);
            member.fullRange = {memberStart,
                                memberEnd - memberStart};
            member.typeName = symbol.typeName;
            member.detail = annotationPrefix(variant->annotations) +
                            header + "\n" + symbol.name + "::" +
                            member.name;
            annotationReferences(builder, variant->annotations);
            member.returnType =
                "IMMUTABLE VALUE " + symbol.typeName;
            if (variant->payload != nullptr) {
                std::string payload = renderType(variant->payload);
                member.detail += "(" + payload + ")";
                member.signature = symbol.name + "::" + member.name +
                                   "(IMMUTABLE VALUE value: " +
                                   payload +
                                   ") RETURNS IMMUTABLE VALUE " +
                                   symbol.typeName;
                member.parameterNames.push_back("value");
                member.parameterTypes.push_back(
                    "IMMUTABLE VALUE value: " + payload);
                walkType(builder, variant->payload, scope);
            } else {
                member.signature = symbol.name + "::" + member.name +
                                   " RETURNS IMMUTABLE VALUE " +
                                   symbol.typeName;
            }
            member.documentation =
                builder.docComment(variant->span.offset);
            member.container = symbol.name;
            member.parentOffset = symbol.nameRange.offset;
            member.visibility = decl->is_pub;
            member.isPublic = symbol.isPublic;
            file.symbols.push_back(member);
        }
    }
    for (std::size_t i = 0; i < program.traits.count; i++) {
        const FreyaTraitDecl *decl =
            vecAt<FreyaTraitDecl>(program.traits, i);
        if (decl->is_builtin) {
            continue;
        }
        std::string header = traitHeader(decl);
        std::size_t scope = builder.addScope(
            decl->span.offset, 0,
            builder.declarationStart(decl->span.offset));
        Symbol symbol;
        symbol.name = textOf(decl->name);
        symbol.kind = SymbolKind::Trait;
        symbol.uri = builder.out.uri_;
        symbol.nameRange =
            builder.findName(decl->span.offset, symbol.name);
        std::size_t start =
            builder.declarationStart(decl->span.offset);
        ByteRange endName;
        std::size_t end = builder.namedEnd(
            decl->span.offset, "TRAIT", symbol.name, endName);
        if (end == 0) {
            end = logicalEnd(builder, decl->span.offset);
        } else {
            addNamedEndReference(builder, symbol.name, endName,
                                 ReferenceRole::Type, scope,
                                 symbol.nameRange.offset);
        }
        symbol.fullRange = {start, end - start};
        builder.setScopeEnd(scope, end);
        symbol.detail = annotationPrefix(decl->annotations) + header;
        symbol.typeName = genericForm(symbol.name, decl->type_params);
        annotationReferences(builder, decl->annotations);
        symbol.documentation = builder.docComment(decl->span.offset);
        symbol.visibility = decl->is_pub;
        symbol.isPublic = decl->is_pub != 0;
        file.symbols.push_back(symbol);
        extractTypeParams(builder, decl->type_params, symbol.name,
                          symbol.nameRange.offset, scope);
        for (std::size_t j = 0; j < decl->supertraits.count; j++) {
            walkBound(builder,
                      *vecAt<FreyaBound>(decl->supertraits, j), scope);
        }
        for (std::size_t j = 0; j < decl->methods.count; j++) {
            const FreyaFunction *fn =
                vecAt<FreyaFunction>(decl->methods, j);
            file.symbols.push_back(functionSymbol(
                builder, fn, SymbolKind::Method, symbol.name,
                symbol.typeName, header, symbol.nameRange.offset));
            bodies.push_back({fn, symbol.name, scope});
        }
    }
    for (std::size_t i = 0; i < program.implement_blocks.count; i++) {
        const FreyaImplementDecl *implement =
            vecAt<FreyaImplementDecl>(program.implement_blocks, i);
        std::string receiver = baseTypeName(implement->receiver);
        std::string receiverPattern =
            renderType(implement->receiver);
        if (receiver.empty()) {
            receiver = baseTypeNameOfRendered(receiverPattern);
        }
        if (receiver.empty()) {
            receiver = receiverPattern;
        }
        std::string header = implementHeader(implement);
        std::size_t parentOffset = 0;
        std::size_t parentScope = 0;
        std::string context = header;
        auto classInfo = classesBySpan.find(implement->span.offset);
        bool classBody = implement->is_class_body != 0 &&
                         classInfo != classesBySpan.end();
        if (classBody) {
            parentOffset = classInfo->second.offset;
            parentScope = classInfo->second.scope;
            context = classInfo->second.header;
            receiverPattern = classInfo->second.form;
        } else {
            std::size_t scope = builder.addScope(
                implement->span.offset, 0,
                builder.declarationStart(implement->span.offset));
            parentScope = scope;
            Symbol symbol;
            symbol.name = header;
            symbol.kind = SymbolKind::Implement;
            symbol.uri = builder.out.uri_;
            symbol.nameRange = {implement->span.offset, 9};
            std::size_t start =
                builder.declarationStart(implement->span.offset);
            ByteRange endName;
            std::size_t end = builder.namedEnd(
                implement->span.offset, "IMPLEMENT", receiver,
                endName);
            if (end == 0) {
                end = logicalEnd(builder, implement->span.offset);
            } else {
                addNamedEndReference(builder, receiver, endName,
                                     ReferenceRole::Type, scope,
                                     symbol.nameRange.offset);
            }
            symbol.fullRange = {start, end - start};
            builder.setScopeEnd(scope, end);
            symbol.detail = header;
            symbol.container = textOf(implement->trait_name);
            symbol.typeName = receiverPattern;
            symbol.receiverPattern = receiverPattern;
            for (std::size_t k = 0;
                 k < implement->type_params.count; k++) {
                symbol.receiverTypeParams.push_back(textOf(
                    vecAt<FreyaTypeParam>(implement->type_params, k)
                        ->name));
            }
            symbol.isPublic = true;
            file.symbols.push_back(symbol);
            parentOffset = symbol.nameRange.offset;
            extractTypeParams(builder, implement->type_params,
                              receiver, parentOffset, scope);
            walkType(builder, implement->receiver, scope);
            if (implement->trait_name != nullptr) {
                FreyaBound bound;
                bound.trait_name = implement->trait_name;
                bound.module_alias = implement->trait_module_alias;
                bound.type_args = implement->trait_args;
                bound.span = implement->span;
                walkBound(builder, bound, scope);
            }
        }
        for (std::size_t j = 0; j < implement->methods.count; j++) {
            const FreyaFunction *fn =
                vecAt<FreyaFunction>(implement->methods, j);
            Symbol symbol = functionSymbol(
                builder, fn, SymbolKind::Method, receiverPattern,
                receiverPattern, context, parentOffset);
            symbol.receiverPattern = receiverPattern;
            for (std::size_t k = 0;
                 k < implement->type_params.count; k++) {
                symbol.receiverTypeParams.push_back(textOf(
                    vecAt<FreyaTypeParam>(implement->type_params, k)
                        ->name));
            }
            file.symbols.push_back(symbol);
            bodies.push_back({fn, receiverPattern, parentScope});
        }
    }
    for (std::size_t i = 0; i < program.aliases.count; i++) {
        const FreyaAliasDecl *decl =
            vecAt<FreyaAliasDecl>(program.aliases, i);
        Symbol symbol;
        symbol.name = textOf(decl->name);
        symbol.kind = SymbolKind::Alias;
        symbol.uri = builder.out.uri_;
        symbol.nameRange =
            builder.findName(decl->span.offset, symbol.name);
        std::size_t start =
            builder.declarationStart(decl->span.offset);
        std::size_t end = logicalEnd(builder, decl->span.offset);
        symbol.fullRange = {start, end - start};
        symbol.typeName = renderType(decl->type);
        symbol.detail = annotationPrefix(decl->annotations) +
                        visibilityName(decl->is_pub) + " TYPE " +
                        symbol.name + " = " + symbol.typeName;
        annotationReferences(builder, decl->annotations);
        symbol.documentation = builder.docComment(decl->span.offset);
        symbol.visibility = decl->is_pub;
        symbol.isPublic = decl->is_pub != 0;
        file.symbols.push_back(symbol);
        walkType(builder, decl->type, 0);
    }
    for (std::size_t i = 0; i < program.constants.count; i++) {
        const FreyaConstantDecl *decl =
            vecAt<FreyaConstantDecl>(program.constants, i);
        Symbol symbol;
        symbol.name = textOf(decl->name);
        symbol.kind = SymbolKind::Constant;
        symbol.uri = builder.out.uri_;
        symbol.nameRange =
            decl->name_span.length > 0
                ? rangeOf(decl->name_span, symbol.name.size())
                : builder.findName(decl->span.offset, symbol.name);
        std::size_t start =
            builder.declarationStart(decl->span.offset);
        std::size_t end = logicalEnd(builder, decl->span.offset);
        symbol.fullRange = {start, end - start};
        symbol.typeName =
            decl->type == nullptr ? "" : renderType(decl->type);
        symbol.detail = annotationPrefix(decl->annotations) +
                        visibilityName(decl->is_pub) + " " +
                        bindingModeName(decl->is_mutable != 0,
                                        decl->is_reference != 0) +
                        " CONSTANT " + symbol.name;
        if (!symbol.typeName.empty()) {
            symbol.detail += ": " + symbol.typeName;
        }
        if (decl->value != nullptr) {
            std::string value = literalText(decl->value);
            if (value.empty()) {
                const std::string &source = builder.text();
                std::size_t begin = decl->value->span.offset;
                std::size_t finish = logicalEnd(builder, begin);
                if (begin < source.size() && finish > begin) {
                    value = source.substr(begin, finish - begin);
                }
            }
            if (!value.empty()) {
                symbol.detail += " = " + value;
            }
        }
        annotationReferences(builder, decl->annotations);
        symbol.documentation = builder.docComment(decl->span.offset);
        symbol.visibility = decl->is_pub;
        symbol.isPublic = decl->is_pub != 0;
        symbol.isMutable = decl->is_mutable != 0;
        symbol.isReference = decl->is_reference != 0;
        file.symbols.push_back(symbol);
        walkType(builder, decl->type, 0);
        walkExpr(builder, decl->value, 0);
    }
    for (std::size_t i = 0; i < program.annotation_decls.count;
         i++) {
        const FreyaAnnotationDecl *decl =
            vecAt<FreyaAnnotationDecl>(program.annotation_decls, i);
        std::size_t scope = builder.addScope(
            decl->span.offset, 0,
            builder.declarationStart(decl->span.offset));
        Symbol symbol;
        symbol.name = textOf(decl->name);
        symbol.kind = SymbolKind::Annotation;
        symbol.uri = builder.out.uri_;
        symbol.nameRange =
            builder.findName(decl->span.offset, symbol.name);
        std::size_t start =
            builder.declarationStart(decl->span.offset);
        ByteRange endName;
        std::size_t end = builder.namedEnd(
            decl->span.offset, "ANNOTATION", symbol.name, endName);
        if (end == 0) {
            end = logicalEnd(builder, decl->span.offset);
        } else {
            addNamedEndReference(builder, symbol.name, endName,
                                 ReferenceRole::Type, scope,
                                 symbol.nameRange.offset);
        }
        symbol.fullRange = {start, end - start};
        builder.setScopeEnd(scope, end);
        std::vector<std::string> targets;
        const struct {
            int bit;
            const char *name;
        } targetNames[] = {
            {FREYA_ANNOTATION_TARGET_FUNCTION, "FUNCTION"},
            {FREYA_ANNOTATION_TARGET_METHOD, "METHOD"},
            {FREYA_ANNOTATION_TARGET_TYPE, "TYPE"},
            {FREYA_ANNOTATION_TARGET_FIELD, "FIELD"},
            {FREYA_ANNOTATION_TARGET_PARAMETER, "PARAMETER"},
            {FREYA_ANNOTATION_TARGET_VARIANT, "VARIANT"},
            {FREYA_ANNOTATION_TARGET_CONSTANT, "CONSTANT"},
        };
        for (const auto &target : targetNames) {
            if ((decl->targets & target.bit) != 0) {
                targets.push_back(target.name);
            }
        }
        std::vector<std::string> options;
        if (!targets.empty()) {
            std::string option = "target = ";
            if (targets.size() > 1) {
                option += "ARRAY ";
                for (std::size_t j = 0; j < targets.size(); j++) {
                    if (j > 0) {
                        option += ", ";
                    }
                    option += targets[j];
                }
                option += " END";
            } else {
                option += targets.front();
            }
            options.push_back(option);
        }
        if (decl->retention_runtime >= 0) {
            options.push_back(std::string("retention = ") +
                              (decl->retention_runtime
                                   ? "runtime"
                                   : "source"));
        }
        if (decl->repeatable >= 0) {
            options.push_back(std::string("repeatable = ") +
                              (decl->repeatable ? "TRUE" : "FALSE"));
        }
        symbol.detail = std::string(visibilityName(decl->is_pub)) +
                        " ANNOTATION " + symbol.name;
        if (!options.empty()) {
            symbol.detail += "(";
            for (std::size_t j = 0; j < options.size(); j++) {
                if (j > 0) {
                    symbol.detail += ", ";
                }
                symbol.detail += options[j];
            }
            symbol.detail += ")";
        }
        symbol.detail += ":";
        for (std::size_t j = 0; j < decl->params.count; j++) {
            const FreyaAnnotationParam *param =
                vecAt<FreyaAnnotationParam>(decl->params, j);
            std::string line =
                bindingModeName(param->is_mutable != 0,
                                param->is_reference != 0) +
                " " + textOf(param->name) + ": " +
                textOf(param->type_name);
            if (param->has_default) {
                FreyaAnnotationArg value = param->default_value;
                value.name = nullptr;
                line += " = " + annotationArgText(&value);
            }
            symbol.detail += "\n\t" + line;
            Symbol member;
            member.name = textOf(param->name);
            member.kind = SymbolKind::Parameter;
            member.uri = builder.out.uri_;
            member.nameRange =
                rangeOf(param->span, member.name.size());
            member.fullRange = member.nameRange;
            member.detail = line;
            member.typeName = textOf(param->type_name);
            member.container = symbol.name;
            member.parentOffset = symbol.nameRange.offset;
            member.isMutable = param->is_mutable != 0;
            member.isReference = param->is_reference != 0;
            member.scopeOffset = scope;
            file.symbols.push_back(member);
        }
        symbol.documentation = builder.docComment(decl->span.offset);
        symbol.visibility = decl->is_pub;
        symbol.isPublic = decl->is_pub != 0;
        file.symbols.push_back(symbol);
    }

    for (const Body &body : bodies) {
        extractFunctionBody(builder, body.fn, body.container,
                            body.parentScope);
    }
    builder.closeAllScopes();
}

} // namespace detail

namespace {

void collectDiagnostics(ParsedAst &out, const FreyaDiagList &diags,
                        const std::string &entryPath) {
    std::set<std::string> seen;
    const std::string normalizedEntry = normalizePath(entryPath);
    for (std::size_t i = 0; i < diags.items.count; i++) {
        const FreyaDiag *diag = vecAt<FreyaDiag>(diags.items, i);
        /* Diagnostics in imported files belong to those
           files; publishing them against this URI would put
           squiggles on the wrong lines. A missing import is
           diagnosed in the importing file, so nothing the
           user can fix here is hidden. */
        if (diag->file != nullptr && !entryPath.empty() &&
            normalizePath(diag->file) != normalizedEntry) {
            continue;
        }
        Diagnostic entry;
        entry.range = rangeOf(diag->span);
        entry.message = textOf(diag->message);
        entry.code = textOf(diag->code_name);
        entry.label = textOf(diag->label);
        entry.help = textOf(diag->help);
        entry.severity = diag->is_warning ? 2 : 1;
        entry.expected = textOf(diag->expected);
        entry.found = textOf(diag->found);
        entry.note = textOf(diag->note);
        std::string key = std::to_string(entry.range.offset) + ":" +
                          entry.message;
        if (seen.insert(key).second) {
            out.diagnostics_.push_back(std::move(entry));
        }
    }
}

} // namespace

namespace {

/* The checker configuration every checked snapshot uses,
   as the module cache options key: a body recorded clean
   under one configuration is never skipped under another. */
constexpr std::uint64_t kCheckOptionsKey =
    (1ull << 0) /* include_tests */ |
    (1ull << 1) /* entry_tests_only */;
    /* require_main is 0. */

/* Marks bodies the module cache has already seen check
   clean against this exact import closure. Declaration
   validation still runs over every declaration; only the
   body walk is skipped, and only for imported files. */
void markCheckedBodies(FreyaModuleCache *cache,
                       const FreyaLoadInfo &info,
                       FreyaProgram &program) {
    std::unordered_map<std::string, const FreyaLoadedFile *>
        byPath;
    for (std::size_t i = 0; i < info.files.count; i++) {
        const FreyaLoadedFile *file =
            vecAt<FreyaLoadedFile>(info.files, i);
        byPath[normalizePath(file->path)] = file;
    }
    /* One verdict per defining file, memoized by the file
       string as written: normalizing the path and scanning
       the checked record per function made marking quadratic
       in a file with thousands of functions over a wide
       import closure. */
    std::unordered_map<std::string, bool> verdicts;
    auto mark = [&](FreyaFunction *function,
                    const char *fallbackFile) {
        const char *file = function->file != nullptr
                               ? function->file
                               : fallbackFile;
        if (file == nullptr) {
            return;
        }
        auto known = verdicts.find(file);
        bool checked;
        if (known != verdicts.end()) {
            checked = known->second;
        } else {
            auto found = byPath.find(normalizePath(file));
            checked = found != byPath.end() &&
                      freya_module_cache_body_checked(
                          cache, found->second,
                          kCheckOptionsKey);
            verdicts.emplace(file, checked);
        }
        if (checked) {
            function->body_checked = 1;
        }
    };
    for (std::size_t i = 0; i < program.functions.count; i++) {
        mark(static_cast<FreyaFunction *>(
                 freya_vec_get(&program.functions, i)),
             nullptr);
    }
    for (std::size_t i = 0;
         i < program.implement_blocks.count; i++) {
        const FreyaImplementDecl *implement =
            vecAt<FreyaImplementDecl>(program.implement_blocks,
                                      i);
        for (std::size_t j = 0; j < implement->methods.count;
             j++) {
            mark(static_cast<FreyaFunction *>(freya_vec_get(
                     &implement->methods, j)),
                 implement->file);
        }
    }
    for (std::size_t i = 0; i < program.traits.count; i++) {
        const FreyaTraitDecl *decl =
            vecAt<FreyaTraitDecl>(program.traits, i);
        for (std::size_t j = 0; j < decl->methods.count; j++) {
            mark(static_cast<FreyaFunction *>(
                     freya_vec_get(&decl->methods, j)),
                 decl->file);
        }
    }
}

/* Records every imported file that produced no diagnostic
   in this load and check. A diagnostic with no file is
   unattributable, so it records nothing: the next load
   rechecks bodies rather than trusting a guess. */
void recordCheckedFiles(FreyaModuleCache *cache,
                        const FreyaLoadInfo &info,
                        const FreyaDiagList &diags) {
    std::set<std::string> dirty;
    for (std::size_t i = 0; i < diags.items.count; i++) {
        const FreyaDiag *diag =
            vecAt<FreyaDiag>(diags.items, i);
        if (diag->file == nullptr) {
            return;
        }
        dirty.insert(normalizePath(diag->file));
    }
    if (diags.suppressed_errors > 0 ||
        diags.suppressed_warnings > 0) {
        return;
    }
    for (std::size_t i = 0; i < info.files.count; i++) {
        const FreyaLoadedFile *file =
            vecAt<FreyaLoadedFile>(info.files, i);
        if (!file->in_entry_module &&
            dirty.count(normalizePath(file->path)) == 0) {
            freya_module_cache_record_checked(
                cache, file, kCheckOptionsKey);
        }
    }
}

} // namespace

std::shared_ptr<const ParsedAst> ParsedAst::build(
    std::string uri, std::string path, std::string text,
    std::int64_t version, bool check, const Overlay &overlay,
    FreyaModuleCache *cache, const ParsedAst *syntax,
    bool retainEntryParse) {
    auto parsed = std::make_shared<ParsedAst>();
    parsed->uri_ = uri;
    parsed->path_ = path;
    parsed->text_ = text;
    parsed->version_ = version;
    parsed->file_.uri = uri;
    parsed->file_.path = path;

    Builder builder(*parsed);
    if (check && syntax != nullptr &&
        syntax->text_ == parsed->text_ &&
        syntax->uri_ == parsed->uri_) {
        /* The syntax snapshot of this exact text already
           carries the symbols, references, and tokens; a
           checked build adds only loader and checker
           diagnostics. Lexing, parsing, and extracting the
           entry file again was the largest repeated cost of
           every edit. */
        parsed->file_ = syntax->file_;
        parsed->tokens_ = syntax->tokens_;
    } else {
        Arena arena;
        FreyaDiagList diags;
        freya_diag_init(&diags);
        FreyaLexResult lexed = freya_lex(
            arena.value, parsed->text_.data(), parsed->text_.size(),
            &diags);
        for (std::size_t i = 0; i < lexed.tokens.count; i++) {
            const FreyaToken *token =
                vecAt<FreyaToken>(lexed.tokens, i);
            builder.tokens.push_back(*token);
            /* Identifier tokens carry interned text with no
               length; the source slice is authoritative for
               every token except string literals, whose text
               is decoded. */
            if (token->kind == FREYA_TOK_STRING ||
                token->kind == FREYA_TOK_CHARACTER ||
                token->kind == FREYA_TOK_INTERP_START ||
                token->kind == FREYA_TOK_INTERP_MID ||
                token->kind == FREYA_TOK_INTERP_END) {
                builder.tokenTexts.push_back(
                    token->text == nullptr
                        ? std::string()
                        : std::string(token->text,
                                      token->text_length));
            } else {
                builder.tokenTexts.push_back(
                    parsed->text_.substr(token->span.offset,
                                         token->span.length));
            }
            if (token->kind != FREYA_TOK_EOF &&
                token->kind != FREYA_TOK_NEWLINE) {
                TokenInfo info;
                info.kind = tokenClass(token->kind);
                info.range = rangeOf(token->span);
                info.text = builder.tokenTexts.back();
                parsed->tokens_.push_back(std::move(info));
            }
        }
        FreyaParseResult result =
            freya_parse(arena.value, &lexed, &diags);
        extractProgram(builder, result.program);
        if (retainEntryParse && !check &&
            diags.items.count == 0 &&
            diags.suppressed_errors == 0 &&
            diags.suppressed_warnings == 0) {
            /* Clean parse of an open document: keep the tree
               for the checked build of this same text. */
            parsed->entryProgram_ = result.program;
            parsed->entryArena_ = std::shared_ptr<void>(
                arena.release(), &freya_arena_free);
        }
        if (!check) {
            collectDiagnostics(*parsed, diags, path);
        }
    }
    if (check) {
        Arena arena;
        FreyaDiagList diags;
        freya_diag_init(&diags);
        FreyaProgram program;
        std::string name = path.empty() ? uri : path;
        /* The overlay callback returns a pointer the loader
           copies immediately; the optional it came from lives
           in this frame until the load returns. */
        std::optional<std::string> overlayText;
        struct OverlayContext {
            const Overlay *overlay;
            std::optional<std::string> *text;
        } context{&overlay, &overlayText};
        FreyaSourceOverlay sourceOverlay{
            [](void *raw, const char *overlayPath,
               std::size_t *lengthOut) -> const char * {
                auto *ctx =
                    static_cast<OverlayContext *>(raw);
                if (!*ctx->overlay) {
                    return nullptr;
                }
                *ctx->text = (*ctx->overlay)(overlayPath);
                if (!ctx->text->has_value()) {
                    return nullptr;
                }
                *lengthOut = (*ctx->text)->size();
                return (*ctx->text)->data();
            },
            &context};
        FreyaLoadInfo info;
        /* The syntax snapshot of this exact text may carry
           its clean entry parse; the loader copies that tree
           instead of lexing and parsing the entry again.
           The loader compares the supplied source byte for
           byte, so a parse from a previous version can never
           be checked by mistake. */
        std::optional<FreyaEntryParse> entryParse;
        if (syntax != nullptr &&
            syntax->text_ == parsed->text_ &&
            syntax->uri_ == parsed->uri_) {
            entryParse = syntax->entryParse();
        }
        int status =
            freya_load_program_source_overlay_cached_with_entry_parse(
                arena.value, name.c_str(), parsed->text_.data(),
                parsed->text_.size(),
                overlay ? &sourceOverlay : nullptr, cache,
                entryParse.has_value() ? &*entryParse : nullptr,
                &program, &diags,
                cache != nullptr ? &info : nullptr);
        if (status == 0) {
            if (cache != nullptr) {
                markCheckedBodies(cache, info, program);
            }
            FreyaCheckOptions options;
            options.include_tests = 1;
            options.entry_tests_only = 1;
            /* A module file is not required to declare main;
               the old server flagged every library file. */
            options.require_main = 0;
            freya_check_with_options(arena.value, &program, &diags,
                                     options);
            if (cache != nullptr) {
                recordCheckedFiles(cache, info, diags);
            }
        }
        collectDiagnostics(*parsed, diags, path);
    }
    std::sort(parsed->diagnostics_.begin(),
              parsed->diagnostics_.end(),
              [](const Diagnostic &left, const Diagnostic &right) {
                  return left.range.offset < right.range.offset;
              });
    return parsed;
}

} // namespace freya::lsp

