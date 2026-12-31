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
    return kind >= FREYA_TOK_FUNCTION && kind <= FREYA_TOK_MUTABLE;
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

using namespace detail;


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
    case FREYA_ANNOTATION_CONST_FLOAT:
        result += std::to_string(arg->float_value);
        break;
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
        builder.addReference(leaf, {offset, leaf.size()},
                             ReferenceRole::Type, qualifier, 0);
    }
}

std::string functionDetail(const FreyaFunction *fn,
                           const std::string &container) {
    std::string result = annotationPrefix(fn->annotations);
    result += fn->is_pub ? "PUBLIC " : "PRIVATE ";
    if (fn->is_constructor) {
        result += "CONSTRUCTOR(";
        bool first = true;
        for (std::size_t i = 0; i < fn->params.count; i++) {
            const FreyaParam *param =
                vecAt<FreyaParam>(fn->params, i);
            if (!first) {
                result += ", ";
            }
            first = false;
            result += param->is_mutable ? "MUTABLE " : "IMMUTABLE ";
            result += param->is_reference ? "REFERENCE " : "VALUE ";
            if (param->is_shadow) {
                result += "SHADOW ";
            }
            result += textOf(param->name);
            result += ": ";
            result += renderType(param->type);
            if (param->is_variadic) {
                result += "...";
            }
        }
        result += ")";
        return result;
    }
    if (fn->is_static && fn->is_class_member) {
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
    /* A foreign declaration is written UNSAFE FOREIGN; the
       parser records the boundary in is_foreign, so render
       the marker from either flag. */
    if (fn->is_unsafe || fn->is_foreign) {
        result += "UNSAFE ";
    }
    if (fn->is_foreign) {
        result += "FOREIGN ";
    }
    if (fn->is_native) {
        result += "NATIVE ";
    }
    result += "FUNCTION ";
    if (!container.empty()) {
        result += container + "::";
    }
    result += textOf(fn->name);
    if (fn->type_params.count > 0) {
        result += " OF ";
        for (std::size_t i = 0; i < fn->type_params.count; i++) {
            if (i > 0) {
                result += " AND ";
            }
            result += textOf(
                vecAt<FreyaTypeParam>(fn->type_params, i)->name);
        }
    }
    result += "(";
    bool first = true;
    for (std::size_t i = 0; i < fn->params.count; i++) {
        const FreyaParam *param = vecAt<FreyaParam>(fn->params, i);
        if (std::string(textOf(param->name)) == "SELF" &&
            fn->is_class_member) {
            continue;
        }
        if (!first) {
            result += ", ";
        }
        first = false;
        result += param->is_mutable ? "MUTABLE " : "IMMUTABLE ";
        result += param->is_reference ? "REFERENCE " : "VALUE ";
        if (param->is_shadow) {
            result += "SHADOW ";
        }
        result += textOf(param->name);
        result += ": ";
        result += renderType(param->type);
        if (param->is_variadic) {
            result += "...";
        }
    }
    result += ") RETURNS IMMUTABLE ";
    result += fn->return_is_reference ? "REFERENCE " : "VALUE ";
    result += renderType(fn->return_type);
    return result;
}

Symbol functionSymbol(Builder &builder, const FreyaFunction *fn,
                      SymbolKind kind, const std::string &container,
                      const std::string &receiverType) {
    Symbol symbol;
    symbol.name =
        fn->is_constructor ? "CONSTRUCTOR" : textOf(fn->name);
    if (fn->is_property_setter &&
        symbol.name.starts_with("$set$")) {
        symbol.name = symbol.name.substr(5);
    }
    symbol.kind = fn->is_property ? SymbolKind::Property : kind;
    symbol.uri = builder.out.uri_;
    symbol.nameRange = builder.findName(fn->span.offset, symbol.name);
    if (fn->is_constructor) {
        symbol.nameRange = {fn->span.offset, 11}; /* constructor */
    }
    symbol.fullRange = {fn->span.offset, symbol.nameRange.length};
    symbol.detail = functionDetail(fn, container);
    annotationReferences(builder, fn->annotations);
    symbol.documentation = builder.docComment(fn->span.offset);
    symbol.container = container;
    symbol.typeName = receiverType;
    symbol.isPublic = fn->is_pub != 0;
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
        symbol.parameterTypes.push_back(
            std::string(param->is_mutable ? "MUTABLE " : "IMMUTABLE ") +
            (param->is_reference ? "REFERENCE " : "VALUE ") +
            (param->is_shadow ? "SHADOW " : "") +
            renderType(param->type));
    }
    return symbol;
}

void extractFunctionBody(Builder &builder, const FreyaFunction *fn,
                         const std::string &container) {
    std::size_t scope = fn->span.offset == 0 ? 1 : fn->span.offset;
    for (std::size_t i = 0; i < fn->type_params.count; i++) {
        const FreyaTypeParam *param =
            vecAt<FreyaTypeParam>(fn->type_params, i);
        Symbol symbol;
        symbol.name = textOf(param->name);
        symbol.kind = SymbolKind::TypeParameter;
        symbol.uri = builder.out.uri_;
        symbol.nameRange = rangeOf(param->span, symbol.name.size());
        symbol.fullRange = symbol.nameRange;
        symbol.detail = "type parameter " + symbol.name;
        symbol.container = container;
        symbol.scopeOffset = scope;
        builder.out.file_.symbols.push_back(symbol);
        for (std::size_t j = 0; j < param->bounds.count; j++) {
            const FreyaBound *bound =
                vecAt<FreyaBound>(param->bounds, j);
            builder.addReference(
                textOf(bound->trait_name),
                rangeOf(bound->span,
                        std::strlen(textOf(bound->trait_name).c_str())),
                ReferenceRole::Type, textOf(bound->module_alias),
                scope);
        }
    }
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
                        (param->is_mutable ? "MUTABLE " : "IMMUTABLE ") +
                        (param->is_reference ? "REFERENCE " : "VALUE ") +
                        (param->is_shadow ? "SHADOW " : "") +
                        symbol.name + ": " + symbol.typeName;
        annotationReferences(builder, param->annotations);
        symbol.container = container;
        symbol.isMutable = param->is_mutable != 0;
        symbol.isReference = param->is_reference != 0;
        symbol.scopeOffset = scope;
        builder.out.file_.symbols.push_back(symbol);
        walkType(builder, param->type, scope);
        walkExpr(builder, param->default_value, scope);
    }
    walkType(builder, fn->return_type, scope);
    walkBlock(builder, fn->body, scope, container);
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
        entry.synthetic = import->is_synthetic != 0;
        entry.range = {import->alias_span.offset,
                       import->alias_span.length};
        file.imports.push_back(entry);
        if (entry.synthetic || entry.path.empty() ||
            entry.itemName.empty()) {
            continue;
        }
        std::size_t lineEnd =
            builder.statementEnd(import->statement_span.offset);
        Symbol symbol;
        symbol.name = entry.alias;
        symbol.kind = SymbolKind::Module;
        symbol.uri = builder.out.uri_;
        symbol.nameRange = entry.range;
        symbol.fullRange = {import->statement_span.offset,
                            lineEnd -
                                import->statement_span.offset};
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
        entry.range = {use->alias_span.offset,
                       use->alias_span.length};
        file.uses.push_back(entry);
        /* The item name references the declaration or module
           it binds, reached through the bound name. */
        builder.addReference(
            entry.name,
            ByteRange{use->span.offset, use->span.length},
            ReferenceRole::Qualified, entry.asName, 0);
    }

    /* Pass one: declaration signatures, so bodies resolve
       against the whole file regardless of order. */
    struct Body {
        const FreyaFunction *fn;
        std::string container;
    };
    std::vector<Body> bodies;
    for (std::size_t i = 0; i < program.functions.count; i++) {
        const FreyaFunction *fn =
            vecAt<FreyaFunction>(program.functions, i);
        if (fn->is_comment_example) {
            /* Documentation text, not navigable code: no
               symbol and no references from the example. */
            continue;
        }
        if (fn->is_test || fn->is_setup || fn->is_teardown) {
            bodies.push_back({fn, ""});
            continue;
        }
        file.symbols.push_back(functionSymbol(
            builder, fn, SymbolKind::Function, "", ""));
        bodies.push_back({fn, textOf(fn->name)});
    }
    for (std::size_t i = 0; i < program.structs.count; i++) {
        const FreyaStructDecl *decl =
            vecAt<FreyaStructDecl>(program.structs, i);
        if (decl->is_builtin) {
            continue;
        }
        Symbol symbol;
        symbol.name = textOf(decl->name);
        symbol.kind = decl->is_class ? SymbolKind::Class
                                     : SymbolKind::Struct;
        symbol.uri = builder.out.uri_;
        symbol.nameRange =
            builder.findName(decl->span.offset, symbol.name);
        symbol.fullRange = {decl->span.offset, symbol.name.size()};
        symbol.detail = annotationPrefix(decl->annotations) +
                        std::string(decl->is_pub ? "PUBLIC " : "PRIVATE ") +
                        (decl->is_class ? "CLASS " : "STRUCTURE ") +
                        symbol.name;
        annotationReferences(builder, decl->annotations);
        symbol.documentation = builder.docComment(decl->span.offset);
        symbol.isPublic = decl->is_pub != 0;
        file.symbols.push_back(symbol);
        for (std::size_t j = 0; j < decl->type_params.count; j++) {
            const FreyaTypeParam *param =
                vecAt<FreyaTypeParam>(decl->type_params, j);
            Symbol typeParam;
            typeParam.name = textOf(param->name);
            typeParam.kind = SymbolKind::TypeParameter;
            typeParam.uri = builder.out.uri_;
            typeParam.nameRange =
                rangeOf(param->span, typeParam.name.size());
            typeParam.fullRange = typeParam.nameRange;
            typeParam.detail = "type parameter " + typeParam.name;
            typeParam.container = symbol.name;
            typeParam.scopeOffset = decl->span.offset == 0
                                        ? 1
                                        : decl->span.offset;
            file.symbols.push_back(typeParam);
        }
        for (std::size_t j = 0; j < decl->fields.count; j++) {
            const FreyaStructField *field =
                vecAt<FreyaStructField>(decl->fields, j);
            Symbol member;
            member.name = textOf(field->name);
            member.kind = SymbolKind::Field;
            member.uri = builder.out.uri_;
            member.nameRange =
                rangeOf(field->span, member.name.size());
            member.fullRange = member.nameRange;
            member.typeName = renderType(field->type);
            member.detail = annotationPrefix(field->annotations) +
                            (field->is_pub ? "PUBLIC " : "PRIVATE ") +
                            (field->is_mutable ? "MUTABLE " : "IMMUTABLE ") +
                            (field->is_reference ? "REFERENCE " : "VALUE ") +
                            "FIELD " + member.name +
                            ": " + member.typeName;
            if (field->initializer != nullptr) {
                /* The initializer as written, to the end of
                   its first line: hover states the explicit
                   default every construction evaluates. */
                const std::string &source = builder.text();
                std::size_t begin = field->initializer->span.offset;
                if (begin < source.size()) {
                    std::size_t end = source.find('\n', begin);
                    if (end == std::string::npos) {
                        end = source.size();
                    }
                    while (end > begin &&
                           (source[end - 1] == ' ' ||
                            source[end - 1] == '\t' ||
                            source[end - 1] == '\r')) {
                        end--;
                    }
                    member.detail += " = " +
                                     source.substr(begin, end - begin);
                }
            }
            annotationReferences(builder, field->annotations);
            member.documentation =
                builder.docComment(field->span.offset);
            member.container = symbol.name;
            member.isPublic = field->is_pub != 0;
            member.isReference = field->is_reference != 0;
            member.isMutable = field->is_mutable != 0;
            file.symbols.push_back(member);
            walkType(builder, field->type, 0);
            if (field->initializer != nullptr) {
                walkExpr(builder, field->initializer, 0);
            }
        }
    }
    for (std::size_t i = 0; i < program.enums.count; i++) {
        const FreyaEnumDecl *decl =
            vecAt<FreyaEnumDecl>(program.enums, i);
        if (decl->is_builtin) {
            continue;
        }
        Symbol symbol;
        symbol.name = textOf(decl->name);
        symbol.kind = SymbolKind::Enum;
        symbol.uri = builder.out.uri_;
        symbol.nameRange =
            builder.findName(decl->span.offset, symbol.name);
        symbol.fullRange = {decl->span.offset, symbol.name.size()};
        symbol.detail = annotationPrefix(decl->annotations) +
                        std::string(decl->is_pub ? "PUBLIC " : "PRIVATE ") +
                        "ENUMERATION " + symbol.name;
        annotationReferences(builder, decl->annotations);
        symbol.documentation = builder.docComment(decl->span.offset);
        symbol.isPublic = decl->is_pub != 0;
        file.symbols.push_back(symbol);
        for (std::size_t j = 0; j < decl->variants.count; j++) {
            const FreyaEnumVariant *variant =
                vecAt<FreyaEnumVariant>(decl->variants, j);
            Symbol member;
            member.name = textOf(variant->name);
            member.kind = SymbolKind::EnumVariant;
            member.uri = builder.out.uri_;
            member.nameRange =
                rangeOf(variant->span, member.name.size());
            member.fullRange = member.nameRange;
            member.typeName = symbol.name;
            member.detail = annotationPrefix(variant->annotations) +
                            symbol.name + "::" + member.name;
            annotationReferences(builder, variant->annotations);
            if (variant->payload != nullptr) {
                member.detail +=
                    "(" + renderType(variant->payload) + ")";
                walkType(builder, variant->payload, 0);
            }
            member.documentation =
                builder.docComment(variant->span.offset);
            member.container = symbol.name;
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
        Symbol symbol;
        symbol.name = textOf(decl->name);
        symbol.kind = SymbolKind::Trait;
        symbol.uri = builder.out.uri_;
        symbol.nameRange =
            builder.findName(decl->span.offset, symbol.name);
        symbol.fullRange = {decl->span.offset, symbol.name.size()};
        symbol.detail = annotationPrefix(decl->annotations) +
                        std::string(decl->is_pub ? "PUBLIC " : "PRIVATE ") +
                        "TRAIT " + symbol.name;
        annotationReferences(builder, decl->annotations);
        symbol.documentation = builder.docComment(decl->span.offset);
        symbol.isPublic = decl->is_pub != 0;
        file.symbols.push_back(symbol);
        for (std::size_t j = 0; j < decl->methods.count; j++) {
            const FreyaFunction *fn =
                vecAt<FreyaFunction>(decl->methods, j);
            file.symbols.push_back(functionSymbol(
                builder, fn, SymbolKind::Method, symbol.name,
                symbol.name));
            bodies.push_back({fn, symbol.name});
        }
    }
    for (std::size_t i = 0; i < program.implement_blocks.count; i++) {
        const FreyaImplementDecl *implement =
            vecAt<FreyaImplementDecl>(program.implement_blocks, i);
        std::string receiver = baseTypeName(implement->receiver);
        std::string receiverPattern =
            renderType(implement->receiver);
        if (receiver.empty()) {
            receiver = receiverPattern;
        }
        walkType(builder, implement->receiver, 0);
        if (implement->trait_name != nullptr) {
            builder.addReference(
                textOf(implement->trait_name),
                builder.findName(implement->span.offset,
                                 textOf(implement->trait_name)),
                ReferenceRole::Type,
                textOf(implement->trait_module_alias), 0);
        }
        for (std::size_t j = 0; j < implement->methods.count; j++) {
            const FreyaFunction *fn =
                vecAt<FreyaFunction>(implement->methods, j);
            Symbol symbol = functionSymbol(
                builder, fn, SymbolKind::Method, receiver,
                receiverPattern);
            symbol.receiverPattern = receiverPattern;
            for (std::size_t k = 0;
                 k < implement->type_params.count; k++) {
                symbol.receiverTypeParams.push_back(textOf(
                    vecAt<FreyaTypeParam>(implement->type_params, k)
                        ->name));
            }
            file.symbols.push_back(symbol);
            bodies.push_back({fn, receiver});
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
        symbol.fullRange = {decl->span.offset, symbol.name.size()};
        symbol.typeName = renderType(decl->type);
        symbol.detail = annotationPrefix(decl->annotations) +
                        std::string(decl->is_pub ? "PUBLIC " : "PRIVATE ") +
                        "TYPE " + symbol.name + " = " +
                        symbol.typeName;
        annotationReferences(builder, decl->annotations);
        symbol.documentation = builder.docComment(decl->span.offset);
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
            builder.findName(decl->span.offset, symbol.name);
        symbol.fullRange = {decl->span.offset, symbol.name.size()};
        symbol.typeName = renderType(decl->type);
        symbol.detail = annotationPrefix(decl->annotations) +
                        std::string(decl->is_pub ? "PUBLIC " : "PRIVATE ") +
                        "CONSTANT " + symbol.name + ": " +
                        symbol.typeName;
        annotationReferences(builder, decl->annotations);
        symbol.documentation = builder.docComment(decl->span.offset);
        symbol.isPublic = decl->is_pub != 0;
        file.symbols.push_back(symbol);
        walkType(builder, decl->type, 0);
        walkExpr(builder, decl->value, 0);
    }
    for (std::size_t i = 0; i < program.annotation_decls.count;
         i++) {
        const FreyaAnnotationDecl *decl =
            vecAt<FreyaAnnotationDecl>(program.annotation_decls, i);
        Symbol symbol;
        symbol.name = textOf(decl->name);
        symbol.kind = SymbolKind::Annotation;
        symbol.uri = builder.out.uri_;
        symbol.nameRange =
            builder.findName(decl->span.offset, symbol.name);
        symbol.fullRange = {decl->span.offset, symbol.name.size()};
        symbol.detail = std::string(decl->is_pub ? "PUBLIC " : "PRIVATE ") +
                        "ANNOTATION " + symbol.name;
        if (decl->params.count > 0) {
            symbol.detail += "(";
            for (std::size_t j = 0; j < decl->params.count; j++) {
                const FreyaAnnotationParam *param =
                    vecAt<FreyaAnnotationParam>(decl->params, j);
                if (j > 0) {
                    symbol.detail += ", ";
                }
                symbol.detail += textOf(param->name);
                symbol.detail += ": ";
                symbol.detail += textOf(param->type_name);
                if (param->has_default) {
                    symbol.detail += " = ";
                    FreyaAnnotationArg value = param->default_value;
                    value.name = nullptr;
                    symbol.detail += annotationArgText(&value);
                }
            }
            symbol.detail += ")";
        }
        symbol.detail += decl->retention_runtime
                             ? " retention=runtime"
                             : " retention=source";
        symbol.documentation = builder.docComment(decl->span.offset);
        symbol.isPublic = decl->is_pub != 0;
        file.symbols.push_back(symbol);
    }

    /* Pass two: bodies, with every signature known. */
    for (const Body &body : bodies) {
        extractFunctionBody(builder, body.fn, body.container);
    }

    /* Full ranges: a top-level declaration runs until the
       next top-level declaration. Members run until the next
       member of the same container. This bounds document
       symbols and scope queries without inventing spans the
       AST does not carry. */
    std::vector<Symbol *> ordered;
    for (Symbol &symbol : file.symbols) {
        if (symbol.scopeOffset == 0) {
            ordered.push_back(&symbol);
        }
    }
    std::sort(ordered.begin(), ordered.end(),
              [](const Symbol *left, const Symbol *right) {
                  return left->fullRange.offset <
                         right->fullRange.offset;
              });
    for (std::size_t i = 0; i < ordered.size(); i++) {
        std::size_t end = builder.text().size();
        for (std::size_t j = i + 1; j < ordered.size(); j++) {
            if (ordered[j]->container == ordered[i]->container ||
                ordered[i]->container.empty()) {
                end = ordered[j]->fullRange.offset;
                break;
            }
        }
        if (end > ordered[i]->fullRange.offset) {
            ordered[i]->fullRange.length =
                end - ordered[i]->fullRange.offset;
        }
    }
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

