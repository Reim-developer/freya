#include "lsp/analysis/analysis_internal.hxx"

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
    const Symbol *best = nullptr;
    builder.ensureSymbolIndexes();
    auto found = builder.localsByScopeName.find(
        std::to_string(scope) + '\x1f' + name);
    if (found == builder.localsByScopeName.end()) {
        return nullptr;
    }
    for (std::size_t index : found->second) {
        const Symbol &symbol = builder.out.file_.symbols[index];
        if ((symbol.visibleFrom == 0 ? symbol.nameRange.offset
                                     : symbol.visibleFrom) <=
            before) {
            if (best == nullptr ||
                symbol.nameRange.offset > best->nameRange.offset) {
                best = &symbol;
            }
        }
    }
    return best;
}

const Symbol *findTopLevel(Builder &builder, const std::string &name) {
    builder.ensureSymbolIndexes();
    auto found = builder.topLevelByName.find(name);
    if (found == builder.topLevelByName.end()) {
        return nullptr;
    }
    return &builder.out.file_.symbols[found->second];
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
    case FREYA_EXPR_CONSTRUCTION:
        return textOf(expr->text);
    case FREYA_EXPR_ENUM_VARIANT: {
        std::string member = textOf(expr->text);
        if (member == "Some" || member == "None") {
            return "Maybe";
        }
        if (member == "Success" || member == "Failure") {
            return "Result";
        }
        return textOf(expr->resolved_name);
    }
    case FREYA_EXPR_CALL: {
        if (expr->left != nullptr &&
            expr->left->kind == FREYA_EXPR_NAME) {
            const Symbol *fn =
                findTopLevel(builder, textOf(expr->left->text));
            if (fn != nullptr &&
                (fn->kind == SymbolKind::Function ||
                 fn->kind == SymbolKind::Method)) {
                return fn->returnType;
            }
            if (fn != nullptr &&
                (fn->kind == SymbolKind::Struct ||
                 fn->kind == SymbolKind::Class)) {
                return fn->name;
            }
            std::string callee = textOf(expr->left->text);
            if (callee == "len") {
                return "integer";
            }
            if (callee == "args") {
                return "ARRAY OF string";
            }
        }
        return "";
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
    case FREYA_EXPR_NAME:
        builder.addReference(textOf(expr->text),
                             rangeOf(expr->span,
                                     std::strlen(textOf(expr->text).c_str())),
                             ReferenceRole::Name,
                             textOf(expr->module_alias), scope);
        break;
    case FREYA_EXPR_CALL: {
        const FreyaExpr *callee = expr->left;
        if (callee != nullptr && callee->kind == FREYA_EXPR_NAME) {
            builder.addReference(
                textOf(callee->text),
                rangeOf(callee->span,
                        std::strlen(textOf(callee->text).c_str())),
                ReferenceRole::Call, textOf(callee->module_alias),
                scope);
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
        if (expr->qualified_call) {
            recordArguments(builder, builder.lastReference(), expr);
        }
        walkCallArguments(builder, expr, scope);
        break;
    }
    case FREYA_EXPR_CONSTRUCTION: {
        std::string name = textOf(expr->text);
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
                symbol.detail = symbol.name + ": " + symbol.typeName;
                symbol.scopeOffset = scope;
                builder.out.file_.symbols.push_back(symbol);
                walkType(builder, param->type, scope);
            }
            for (std::size_t i = 0; i < expr->lambda->body.count;
                 i++) {
                walkStmt(builder,
                         vecPtrAt<FreyaStmt>(expr->lambda->body, i),
                         scope, "");
            }
            if (expr->lambda->capture_mode == FREYA_CAPTURE_AUTO) {
                /* Name what [auto capture] captured: free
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
                            candidate.scopeOffset == scope &&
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
    case FREYA_EXPR_MATCH:
        walkExpr(builder, expr->left, scope);
        for (std::size_t i = 0; i < expr->arms.count; i++) {
            const FreyaMatchArm *arm =
                vecAt<FreyaMatchArm>(expr->arms, i);
            walkPattern(builder, arm->pattern, scope, "", "");
            walkExpr(builder, arm->guard, scope);
            walkExpr(builder, arm->value, scope);
        }
        break;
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

void addLocal(Builder &builder, const std::string &name,
              ByteRange range, const std::string &typeName,
              bool inferred, bool isMutable, std::size_t scope,
              const std::string &container,
              std::size_t visibleFrom = 0,
              const std::string &detailPrefix = "") {
    if (name.empty() || name == "_") {
        return;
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
        walkPattern(builder, pattern->sub, scope, container, "");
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
            walkPattern(builder, field->pattern, scope, container, "");
        }
        break;
    }
    case FREYA_PATTERN_TUPLE:
        for (std::size_t i = 0; i < pattern->elems.count; i++) {
            walkPattern(builder,
                        vecPtrAt<FreyaPattern>(pattern->elems, i),
                        scope, container, "");
        }
        break;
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
            addLocal(builder, stmt->name,
                     builder.findName(stmt->span.offset, stmt->name),
                     typeName, inferred,
                     stmt->is_mutable, scope, container,
                     builder.statementEnd(stmt->span.offset),
                     std::string(stmt->is_mutable ? "MUTABLE "
                                                   : "IMMUTABLE ") +
                         (stmt->is_reference ? "REFERENCE " : "VALUE ") +
                         (stmt->is_shadow ? "SHADOW " : "") + "VARIABLE ");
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
            }
        }
        if (stmt->name != nullptr) {
            addLocal(builder, stmt->name,
                     builder.findName(stmt->span.offset, stmt->name),
                     typeName, inferred, stmt->is_mutable, scope,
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
        walkBlock(builder, stmt->body, scope, container);
        break;
    }
    case FREYA_STMT_USING:
        walkExpr(builder, stmt->expr, scope);
        walkType(builder, stmt->declared, scope);
        if (stmt->name != nullptr) {
            addLocal(builder, stmt->name,
                     builder.findName(stmt->span.offset, stmt->name),
                     renderType(stmt->declared), false, stmt->is_mutable,
                     scope, container, 0,
                     std::string(stmt->is_mutable ? "MUTABLE "
                                                   : "IMMUTABLE ") +
                         (stmt->is_reference ? "REFERENCE " : "VALUE ") +
                         (stmt->is_shadow ? "SHADOW " : ""));
        }
        walkBlock(builder, stmt->body, scope, container);
        break;
    case FREYA_STMT_IF:
        for (std::size_t i = 0; i < stmt->branches.count; i++) {
            const FreyaBranch *branch =
                vecAt<FreyaBranch>(stmt->branches, i);
            walkExpr(builder, branch->condition, scope);
            walkBlock(builder, branch->body, scope, container);
        }
        break;
    case FREYA_STMT_WHILE:
        walkExpr(builder, stmt->expr, scope);
        walkBlock(builder, stmt->body, scope, container);
        break;
    case FREYA_STMT_MATCH:
        walkExpr(builder, stmt->expr, scope);
        for (std::size_t i = 0; i < stmt->arms.count; i++) {
            const FreyaMatchArm *arm = vecAt<FreyaMatchArm>(stmt->arms, i);
            walkPattern(builder, arm->pattern, scope, container, "");
            walkExpr(builder, arm->guard, scope);
            walkBlock(builder, arm->body, scope, container);
        }
        break;
    case FREYA_STMT_SELECT:
        for (std::size_t i = 0; i < stmt->select_arms.count; i++) {
            const FreyaSelectArm *arm =
                vecAt<FreyaSelectArm>(stmt->select_arms, i);
            walkExpr(builder, arm->channel, scope);
            walkExpr(builder, arm->value, scope);
            if (arm->binding != nullptr) {
                addLocal(builder, arm->binding,
                         rangeOf(arm->binding_span,
                                 std::strlen(arm->binding)),
                         renderType(arm->binding_type), false,
                         false, scope, container);
            }
            walkBlock(builder, arm->body, scope, container);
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
