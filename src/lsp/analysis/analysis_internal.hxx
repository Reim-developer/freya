#ifndef FREYA_LSP_ANALYSIS_INTERNAL_HXX
#define FREYA_LSP_ANALYSIS_INTERNAL_HXX

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include "freya/ast.h"
#include "freya/lexer.h"
#include "lsp/analysis/analysis.hxx"

namespace freya::lsp::detail {

inline std::string textOf(const char *value) {
    return value == nullptr ? std::string() : std::string(value);
}

inline ByteRange rangeOf(FreyaSpan span, std::size_t fallbackLength = 1) {
    return {span.offset,
            span.length == 0 ? fallbackLength : span.length};
}

template <typename T>
const T *vecAt(const FreyaVec &vec, std::size_t index) {
    return static_cast<const T *>(freya_vec_get(&vec, index));
}

template <typename T>
T *vecPtrAt(const FreyaVec &vec, std::size_t index) {
    return *static_cast<T *const *>(freya_vec_get(&vec, index));
}

std::string renderType(const FreyaType *type);
std::string renderArgType(const FreyaType *type);
std::string baseTypeName(const FreyaType *type);
std::string baseTypeNameOfRendered(const std::string &rendered);

/* Canonical declaration rendering shared by every symbol
   surface: hover, completion detail, signature help, and
   document symbols all read the same detail string, so a
   bound or mode dropped here is dropped everywhere. The
   rendering mirrors the written header: visibility tier,
   GENERIC marker, binding modes, WHERE bounds in full
   (including typing::AnyType and closed-set members the
   checker guaranteed-bounds list omits), and the RETURNS
   mode. */
inline const char *visibilityName(int tier) {
    return tier >= 2 ? "EXPORT" : tier == 1 ? "PUBLIC" : "PRIVATE";
}

inline std::string bindingModeName(bool isMutable, bool isReference,
                                   bool isShadow = false) {
    std::string result = isMutable ? "MUTABLE " : "IMMUTABLE ";
    result += isReference ? "REFERENCE" : "VALUE";
    if (isShadow) {
        result += " SHADOW";
    }
    return result;
}

inline std::string renderBound(const FreyaBound &bound) {
    std::string result;
    if (bound.module_alias != nullptr) {
        result += bound.module_alias;
        result += "::";
    }
    result += textOf(bound.trait_name);
    if (bound.type_args.count > 0) {
        result += " OF ";
        for (std::size_t i = 0; i < bound.type_args.count; i++) {
            if (i > 0) {
                result += " AND ";
            }
            result += renderArgType(
                vecPtrAt<FreyaType>(bound.type_args, i));
        }
    }
    return result;
}

inline std::string renderBoundExpr(const FreyaBoundExpr *expr,
                                   int parentKind = -1) {
    if (expr == nullptr) {
        return "";
    }
    switch (expr->kind) {
    case FREYA_BOUND_EXPR_TRAIT:
        return renderBound(expr->bound);
    case FREYA_BOUND_EXPR_TYPE:
        return renderType(expr->type);
    case FREYA_BOUND_EXPR_AND:
    case FREYA_BOUND_EXPR_OR: {
        std::string result =
            renderBoundExpr(expr->left, expr->kind) +
            (expr->kind == FREYA_BOUND_EXPR_AND ? " AND " : " OR ") +
            renderBoundExpr(expr->right, expr->kind);
        /* Mixing AND and OR requires parentheses in the
           source; keep them so the rendered bound groups
           the way it was written. */
        if (parentKind >= 0 && parentKind != expr->kind) {
            return "(" + result + ")";
        }
        return result;
    }
    }
    return "";
}

inline std::string whereClause(const FreyaVec &typeParams) {
    if (typeParams.count == 0) {
        return "";
    }
    std::string result = " WHERE ";
    for (std::size_t i = 0; i < typeParams.count; i++) {
        const FreyaTypeParam *param =
            vecAt<FreyaTypeParam>(typeParams, i);
        if (i > 0) {
            result += ", ";
        }
        result += textOf(param->name);
        result += ": ";
        if (param->bound_expr != nullptr) {
            result += renderBoundExpr(param->bound_expr);
        } else if (param->bounds.count > 0) {
            for (std::size_t j = 0; j < param->bounds.count; j++) {
                if (j > 0) {
                    result += " AND ";
                }
                result += renderBound(
                    *vecAt<FreyaBound>(param->bounds, j));
            }
        } else {
            result += "?";
        }
    }
    return result;
}

inline std::string genericPrefix(const FreyaVec &typeParams) {
    return typeParams.count > 0 ? "GENERIC " : "";
}

/* A literal default or constant value as written. */
inline std::string literalText(const FreyaExpr *expr) {
    if (expr == nullptr) {
        return "";
    }
    switch (expr->kind) {
    case FREYA_EXPR_INTEGER: {
        if (expr->literal_kind == FREYA_TYPE_CHARACTER) {
            return "'" +
                   std::string(1, static_cast<char>(
                                      expr->integer_value)) +
                   "'";
        }
        std::string result = std::to_string(expr->integer_value);
        if (expr->literal_kind == FREYA_TYPE_I32) {
            result += "i32";
        } else if (expr->literal_kind == FREYA_TYPE_U32) {
            result += "u32";
        } else if (expr->literal_kind == FREYA_TYPE_U64) {
            result = std::to_string(expr->uint_value) + "u64";
        }
        return result;
    }
    case FREYA_EXPR_FLOAT: {
        char buffer[64];
        std::snprintf(buffer, sizeof buffer, "%g",
                      expr->float_value);
        std::string result = buffer;
        if (result.find_first_of(".eE") == std::string::npos) {
            result += ".0";
        }
        if (expr->literal_kind == FREYA_TYPE_F32) {
            result += "f32";
        }
        return result;
    }
    case FREYA_EXPR_BOOLEAN:
        return expr->boolean_value ? "TRUE" : "FALSE";
    case FREYA_EXPR_STRING: {
        std::string result = "\"";
        std::string body = expr->text == nullptr
                               ? ""
                               : std::string(expr->text,
                                             expr->text_length);
        for (char ch : body) {
            if (ch == '"' || ch == '\\') {
                result += '\\';
            }
            result += ch;
        }
        return result + "\"";
    }
    case FREYA_EXPR_UNARY:
        return "-" + literalText(expr->left);
    default:
        return "";
    }
}

/* One parameter as written: mode, name, type, variadic
   marker, literal default. */
inline std::string paramDetail(const FreyaParam *param) {
    std::string result =
        bindingModeName(param->is_mutable != 0,
                        param->is_reference != 0,
                        param->is_shadow != 0) +
        " " + textOf(param->name) + ": " + renderType(param->type);
    if (param->is_variadic) {
        result += "...";
    }
    if (param->default_value != nullptr) {
        std::string value = literalText(param->default_value);
        if (!value.empty()) {
            result += " = " + value;
        }
    }
    return result;
}

struct Builder;

struct Builder {
    ParsedAst &out;
    std::vector<FreyaToken> tokens;
    std::vector<std::string> tokenTexts;
    /* Symbol indexes, extended lazily as symbols are
       appended. Resolution used to scan every symbol in
       the file per reference, quadratic in a generated
       file with tens of thousands of declarations: a
       parameter named x in every function made each use
       walk all of them. Indexes store positions, not
       pointers, because the symbol vector reallocates. */
    std::unordered_map<std::string, std::size_t> topLevelByName;
    std::unordered_map<std::string, std::vector<std::size_t>>
        localsByScopeName;
    std::unordered_map<std::string, std::size_t>
        fieldByContainerName;
    std::unordered_map<std::string, std::size_t> variantByName;
    std::unordered_map<std::string, std::size_t>
        variantByContainerName;
    std::unordered_map<std::string, std::size_t>
        methodByContainerName;
    std::size_t indexedSymbols = 0;
    std::size_t nextSyntheticScope = 0;
    std::vector<std::size_t> newlineOffsets;
    bool newlineOffsetsBuilt = false;
    /* Indices of COMMENT block tokens in source order,
       built once: finding the block before a declaration
       used to scan the token stream backwards from the end
       of the file per declaration, quadratic in a file
       with no comment blocks at all. */
    mutable std::vector<std::size_t> commentTokens;
    mutable bool commentTokensBuilt = false;

    void ensureSymbolIndexes() {
        while (indexedSymbols < out.file_.symbols.size()) {
            const Symbol &symbol =
                out.file_.symbols[indexedSymbols];
            if (symbol.scopeOffset == 0 &&
                symbol.container.empty()) {
                topLevelByName.emplace(symbol.name,
                                       indexedSymbols);
            }
            if (symbol.kind == SymbolKind::Variable ||
                symbol.kind == SymbolKind::Parameter ||
                symbol.kind == SymbolKind::TypeParameter) {
                localsByScopeName[std::to_string(
                                      symbol.scopeOffset) +
                                  '\x1f' + symbol.name]
                    .push_back(indexedSymbols);
            }
            if (symbol.kind == SymbolKind::Field) {
                fieldByContainerName.emplace(
                    symbol.container + '\x1f' + symbol.name,
                    indexedSymbols);
            }
            if (symbol.kind == SymbolKind::EnumVariant) {
                variantByName.emplace(symbol.name,
                                      indexedSymbols);
                variantByContainerName.emplace(
                    symbol.container + '\x1f' + symbol.name,
                    indexedSymbols);
            }
            if (symbol.kind == SymbolKind::Method ||
                symbol.kind == SymbolKind::Function) {
                std::string base = symbol.container;
                std::size_t of = base.find(" OF ");
                if (of != std::string::npos)
                    base = base.substr(0, of);
                if (base.starts_with("SHARED "))
                    base = base.substr(7);
                if (!base.empty())
                    methodByContainerName.emplace(
                        base + '\x1f' + symbol.name,
                        indexedSymbols);
            }
            indexedSymbols++;
        }
    }

    explicit Builder(ParsedAst &parsed) : out(parsed) {}

    const std::string &text() const { return out.text_; }

    /* First identifier token with this text at or after
       offset, within a bounded window. Declaration spans
       point at the keyword, so the name is the next such
       token; member spans point at the receiver, so the
       field is the next such token after the dot. */
    ByteRange findName(std::size_t offset, const std::string &name,
                       std::size_t window = 4096) const {
        /* Tokens are in source order; starting the scan at
           the first token at or after offset keeps this
           logarithmic plus the bounded window instead of
           rescanning the file prefix per declaration. */
        auto first = std::lower_bound(
            tokens.begin(), tokens.end(), offset,
            [](const FreyaToken &token, std::size_t value) {
                return token.span.offset < value;
            });
        for (std::size_t i =
                 static_cast<std::size_t>(first - tokens.begin());
             i < tokens.size(); i++) {
            const FreyaToken &token = tokens[i];
            if (token.span.offset > offset + window) {
                break;
            }
            if (token.kind == FREYA_TOK_IDENT &&
                tokenTexts[i] == name) {
                return rangeOf(token.span, name.size());
            }
        }
        return {offset, name.size()};
    }

    std::string lineAt(std::size_t offset) const {
        const std::string &source = text();
        if (offset > source.size()) {
            return "";
        }
        std::size_t start = source.rfind('\n', offset == 0 ? 0 : offset - 1);
        start = start == std::string::npos ? 0 : start + 1;
        std::size_t end = source.find('\n', offset);
        if (end == std::string::npos) {
            end = source.size();
        }
        std::string line = source.substr(start, end - start);
        std::size_t first = line.find_first_not_of(" \t\r");
        std::size_t last = line.find_last_not_of(" \t\r");
        if (first == std::string::npos) {
            return "";
        }
        return line.substr(first, last - first + 1);
    }

    /* Renders one COMMENT block token as Markdown: the
       DESCRIPTION prose, the EXAMPLE as a fenced code
       block, its OUTPUT under its label, and the RETURNS prose under its label. A member block is indented
       with its member; the section headers carry that
       indent, and it is stripped from every line. */
    static std::string renderCommentBlock(const std::string &block) {
        std::vector<std::string> lines;
        std::size_t pos = 0;
        while (pos <= block.size()) {
            std::size_t end = block.find('\n', pos);
            if (end == std::string::npos) {
                end = block.size();
            }
            std::string line = block.substr(pos, end - pos);
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            lines.push_back(line);
            if (end == block.size()) {
                break;
            }
            pos = end + 1;
        }
        auto trimmed = [](const std::string &line) {
            std::size_t first = line.find_first_not_of(" \t\r");
            if (first == std::string::npos) {
                return std::string();
            }
            std::size_t last = line.find_last_not_of(" \t\r");
            return line.substr(first, last - first + 1);
        };
        std::string indent;
        for (std::size_t i = 1; i < lines.size(); i++) {
            std::string word = trimmed(lines[i]);
            if (word == "DESCRIPTION" || word == "EXAMPLE" ||
                word == "OUTPUT" ||
                word == "OUTPUT WITHOUT TRAILING NEWLINE" ||
                word == "RETURNS") {
                std::size_t first =
                    lines[i].find_first_not_of(" \t");
                indent = first == std::string::npos
                             ? std::string()
                             : lines[i].substr(0, first);
                break;
            }
        }
        if (!indent.empty()) {
            for (std::string &line : lines) {
                if (line.rfind(indent, 0) == 0) {
                    line.erase(0, indent.size());
                }
            }
        }
        std::string description;
        std::string example;
        std::string output;
        std::string returns;
        bool outputWithoutTrailingNewline = false;
        std::string *section = nullptr;
        for (std::size_t i = 1; i < lines.size(); i++) {
            std::string word = trimmed(lines[i]);
            if (word == "END COMMENT") {
                break;
            }
            if (word == "DESCRIPTION") {
                section = &description;
                continue;
            }
            if (word == "EXAMPLE") {
                section = &example;
                continue;
            }
            if (word == "OUTPUT") {
                section = &output;
                continue;
            }
            if (word == "OUTPUT WITHOUT TRAILING NEWLINE") {
                section = &output;
                outputWithoutTrailingNewline = true;
                continue;
            }
            if (word == "RETURNS") {
                section = &returns;
                continue;
            }
            if (word.rfind("END ", 0) == 0) {
                section = nullptr;
                continue;
            }
            if (section != nullptr) {
                if (!section->empty()) {
                    section->push_back('\n');
                }
                *section += lines[i];
            }
        }
        auto strip = [](std::string value) {
            while (!value.empty() &&
                   (value.back() == '\n' || value.back() == ' ' ||
                    value.back() == '\t' || value.back() == '\r')) {
                value.pop_back();
            }
            std::size_t first = value.find_first_not_of("\n");
            return first == std::string::npos
                       ? std::string()
                       : value.substr(first);
        };
        description = strip(description);
        example = strip(example);
        output = strip(output);
        returns = strip(returns);
        std::string result = description;
        if (!example.empty()) {
            if (!result.empty()) {
                result += "\n\n";
            }
            result += "```freya\n" + example + "\n```";
        }
        if (!output.empty()) {
            if (!result.empty()) {
                result += "\n\n";
            }
            result += outputWithoutTrailingNewline
                          ? "Output (without trailing "
                            "newline):\n\n```text\n"
                          : "Output:\n\n```text\n";
            result += output + "\n```";
        }
        if (!returns.empty()) {
            if (!result.empty()) {
                result += "\n\n";
            }
            result += "**Returns:** " + returns;
        }
        return result;
    }

    /* The COMMENT block documenting the declaration or
       member declaration at offset, when only blank lines,
       an ANNOTATIONS block, visibility, and declaration-
       prefix words stand between the block and it. A
       complete declaration line between the block and the
       offset means the block documents that declaration,
       not this one: an undocumented field or variant after
       a documented one inherits nothing. Empty when there
       is none. */
    std::string commentBlockDoc(std::size_t offset) const {
        if (!commentTokensBuilt) {
            for (std::size_t i = 0; i < tokens.size(); i++) {
                if (tokens[i].kind ==
                    FREYA_TOK_COMMENT_BLOCK) {
                    commentTokens.push_back(i);
                }
            }
            commentTokensBuilt = true;
        }
        /* The nearest comment block before the declaration,
           exactly the one the backward scan found first. */
        std::size_t lo = 0;
        std::size_t hi = commentTokens.size();
        while (lo < hi) {
            std::size_t mid = lo + (hi - lo) / 2;
            if (tokens[commentTokens[mid]].span.offset <
                offset) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }
        if (lo == 0) {
            return std::string();
        }
        {
            std::size_t i = commentTokens[lo - 1];
            bool seenPrefix = false;
            bool inAnnotations = false;
            bool afterAnnotations = false;
            for (std::size_t j = i + 1; j < tokens.size(); j++) {
                const FreyaToken &between = tokens[j];
                if (between.span.offset >= offset) {
                    break;
                }
                if (inAnnotations) {
                    /* The closing END stands alone on its
                       line; an ARRAY ... END target list
                       inside the block is followed by a
                       comma or a closing parenthesis. */
                    if (between.kind == FREYA_TOK_END &&
                        j + 1 < tokens.size() &&
                        tokens[j + 1].kind ==
                            FREYA_TOK_NEWLINE) {
                        inAnnotations = false;
                        afterAnnotations = true;
                    }
                    continue;
                }
                if (between.kind == FREYA_TOK_NEWLINE) {
                    if (seenPrefix && !afterAnnotations) {
                        /* The prefix line ended. Only blank
                           lines may follow before the
                           declaration itself; any further
                           token is another declaration. */
                        for (std::size_t k = j + 1;
                             k < tokens.size() &&
                             tokens[k].span.offset < offset;
                             k++) {
                            if (tokens[k].kind !=
                                FREYA_TOK_NEWLINE) {
                                return std::string();
                            }
                        }
                        break;
                    }
                    continue;
                }
                if (between.kind == FREYA_TOK_ANNOTATIONS) {
                    inAnnotations = true;
                    seenPrefix = true;
                    afterAnnotations = false;
                    continue;
                }
                switch (between.kind) {
                case FREYA_TOK_PUBLIC:
                case FREYA_TOK_PRIVATE:
                case FREYA_TOK_EXPORT:
                case FREYA_TOK_ASYNC:
                case FREYA_TOK_GENERATOR:
                case FREYA_TOK_UNSAFE:
                case FREYA_TOK_MUTABLE:
                case FREYA_TOK_LPAREN:
                case FREYA_TOK_RPAREN:
                    seenPrefix = true;
                    afterAnnotations = false;
                    break;
                case FREYA_TOK_IDENT: {
                    /* Only the contextual declaration-prefix
                       words may stand here. Any other
                       identifier is a declaration the block
                       already documents: a variant name, a
                       field name, a container name. */
                    const std::string &word = tokenTexts[j];
                    if (word != "FIELD" && word != "GENERIC" &&
                        word != "OVERLOAD" && word != "STATIC" &&
                        word != "REFERENCE" && word != "IMMUTABLE" &&
                        word != "VALUE" && word != "SHADOW" &&
                        word != "VARIABLE" && word != "CONSTANT" &&
                        word != "NATIVE" && word != "FOREIGN" &&
                        word != "CLASS") {
                        return std::string();
                    }
                    seenPrefix = true;
                    afterAnnotations = false;
                    break;
                }
                default:
                    return std::string();
                }
            }
            if (inAnnotations) {
                return std::string();
            }
            return renderCommentBlock(tokenTexts[i]);
        }
    }

    /* Contiguous // lines directly above offset, or the
       structured COMMENT block before the declaration. */
    std::string docComment(std::size_t offset) const {
        std::string block = commentBlockDoc(offset);
        if (!block.empty()) {
            return block;
        }
        const std::string &source = text();
        std::size_t lineStart = source.rfind(
            '\n', offset == 0 ? 0 : offset - 1);
        lineStart = lineStart == std::string::npos ? 0 : lineStart + 1;
        std::vector<std::string> lines;
        while (lineStart > 0) {
            std::size_t prevEnd = lineStart - 1;
            std::size_t prevStart = source.rfind(
                '\n', prevEnd == 0 ? 0 : prevEnd - 1);
            prevStart =
                prevStart == std::string::npos ? 0 : prevStart + 1;
            std::string line =
                source.substr(prevStart, prevEnd - prevStart);
            std::size_t first = line.find_first_not_of(" \t\r");
            if (first == std::string::npos ||
                line.compare(first, 2, "//") != 0) {
                break;
            }
            std::string body = line.substr(first + 2);
            if (!body.empty() && body.front() == ' ') {
                body.erase(0, 1);
            }
            lines.push_back(body);
            lineStart = prevStart;
        }
        std::string result;
        for (std::size_t i = lines.size(); i-- > 0;) {
            if (!result.empty()) {
                result += "\n";
            }
            result += lines[i];
        }
        return result;
    }

    std::size_t statementEnd(std::size_t offset) {
        if (!newlineOffsetsBuilt) {
            for (const FreyaToken &token : tokens) {
                if (token.kind == FREYA_TOK_NEWLINE) {
                    newlineOffsets.push_back(token.span.offset);
                }
            }
            newlineOffsetsBuilt = true;
        }
        auto at = std::lower_bound(newlineOffsets.begin(),
                                   newlineOffsets.end(), offset);
        return at == newlineOffsets.end() ? text().size() : *at;
    }

    /* Lexical scopes. A function scope id is the function
       declaration offset; a child scope id is its construct
       offset when that is unique, else a synthetic id past
       the end of the text. Ends are filled when the next
       sibling statement at a shallower depth begins, and
       for anything still open at the end of extraction. */
    FileSymbols::Scope *scopeById(std::size_t id) {
        for (FileSymbols::Scope &scope : out.file_.scopes) {
            if (scope.id == id) {
                return &scope;
            }
        }
        return nullptr;
    }
    int scopeDepth(std::size_t id) {
        FileSymbols::Scope *scope = scopeById(id);
        return scope == nullptr ? 0 : scope->depth;
    }
    std::size_t addScope(std::size_t id, std::size_t parent,
                         std::size_t start) {
        if (id == 0) {
            id = text().size() + 1 + nextSyntheticScope++;
        }
        if (FileSymbols::Scope *existing = scopeById(id)) {
            if (existing->parent == parent &&
                existing->start == start) {
                return id;
            }
            id = text().size() + 1 + nextSyntheticScope++;
            while (scopeById(id) != nullptr) {
                id = text().size() + 1 + nextSyntheticScope++;
            }
        }
        FileSymbols::Scope scope;
        scope.id = id;
        scope.parent = parent;
        scope.start = start;
        scope.end = 0;
        scope.depth = parent == 0 ? 0 : scopeDepth(parent) + 1;
        out.file_.scopes.push_back(scope);
        return id;
    }
    std::size_t childScope(std::size_t start, std::size_t parent) {
        return addScope(start, parent, start);
    }
    void closeScopesDeeperThan(int depth, std::size_t at) {
        for (FileSymbols::Scope &scope : out.file_.scopes) {
            if (scope.depth > depth && scope.end == 0 &&
                scope.start < at) {
                scope.end = at;
            }
        }
    }
    void setScopeEnd(std::size_t id, std::size_t end) {
        if (FileSymbols::Scope *scope = scopeById(id)) {
            if (end > scope->start) scope->end = end;
        }
    }
    std::size_t blockEnd(std::size_t start) const {
        const std::string &source = text();
        if (start >= source.size()) return source.size();
        std::size_t lineStart = source.rfind(
            '\n', start == 0 ? 0 : start - 1);
        lineStart = lineStart == std::string::npos ? 0 : lineStart + 1;
        std::size_t indent = 0;
        while (lineStart + indent < source.size() &&
               (source[lineStart + indent] == ' ' ||
                source[lineStart + indent] == '\t')) {
            indent++;
        }
        std::size_t at = source.find('\n', start);
        while (at != std::string::npos) {
            std::size_t next = at + 1;
            std::size_t end = source.find('\n', next);
            if (end == std::string::npos) end = source.size();
            std::size_t first = next;
            while (first < end &&
                   (source[first] == ' ' || source[first] == '\t'))
                first++;
            if (first - next <= indent &&
                source.compare(first, 3, "END") == 0 &&
                (first + 3 >= end ||
                 !(std::isalnum((unsigned char)source[first + 3]) ||
                   source[first + 3] == '_'))) {
                return end;
            }
            at = end == source.size() ? std::string::npos : end;
        }
        return source.size();
    }
    void closeAllScopes() {
        for (FileSymbols::Scope &scope : out.file_.scopes) {
            if (scope.end == 0) {
                std::size_t end = scope.start;
                for (const Symbol &symbol : out.file_.symbols) {
                    if (symbol.scopeOffset == scope.id) {
                        end = std::max(
                            end, symbol.nameRange.offset +
                                     symbol.nameRange.length);
                    }
                }
                for (const Reference &ref :
                     out.file_.references) {
                    if (ref.scopeOffset == scope.id) {
                        end = std::max(end, ref.range.offset +
                                                ref.range.length);
                    }
                }
                scope.end = end;
            }
        }
    }
    /* Scope chain from innermost to outermost, for local
       lookup in analysis (inference, captures). */
    std::vector<std::size_t> scopeChain(std::size_t scope) {
        std::vector<std::size_t> chain;
        std::size_t at = scope;
        while (at != 0 && chain.size() < 256) {
            chain.push_back(at);
            FileSymbols::Scope *found = scopeById(at);
            if (found == nullptr) {
                break;
            }
            at = found->parent;
        }
        if (chain.empty()) {
            chain.push_back(0);
        }
        return chain;
    }

    /* Start of the declaration whose keyword or name sits
       at offset: same-line prefix words (visibility,
       GENERIC, OVERLOAD, STATIC, ASYNCHRONOUS, GENERATOR,
       UNSAFE, FOREIGN, NATIVE, binding modes, FIELD) and
       an ANNOTATIONS block directly above, in either
       order. The AST span points at the declaration
       keyword, so without this a document symbol range
       starts after EXPORT GENERIC. */
    std::size_t declarationStart(std::size_t offset) const {
        static const char *const prefixWords[] = {
            "PRIVATE", "PUBLIC", "EXPORT", "GENERIC",
            "OVERLOAD", "STATIC", "ASYNCHRONOUS", "GENERATOR",
            "UNSAFE", "FOREIGN", "NATIVE", "MUTABLE",
            "IMMUTABLE", "VALUE", "REFERENCE", "SHADOW",
            "FIELD",
        };
        const std::string &source = text();
        std::size_t start = offset;
        for (int round = 0; round < 4; round++) {
            bool moved = false;
            for (;;) {
                std::size_t lineStart = source.rfind(
                    '\n', start == 0 ? 0 : start - 1);
                lineStart =
                    lineStart == std::string::npos ? 0 : lineStart + 1;
                if (start <= lineStart) {
                    break;
                }
                std::size_t end = start;
                while (end > lineStart &&
                       (source[end - 1] == ' ' ||
                        source[end - 1] == '\t')) {
                    end--;
                }
                std::size_t wordStart = end;
                while (wordStart > lineStart &&
                       ((source[wordStart - 1] >= 'A' &&
                         source[wordStart - 1] <= 'Z') ||
                        source[wordStart - 1] == '_')) {
                    wordStart--;
                }
                if (wordStart == end) {
                    break;
                }
                std::string word =
                    source.substr(wordStart, end - wordStart);
                bool prefix = false;
                for (const char *candidate : prefixWords) {
                    if (word == candidate) {
                        prefix = true;
                        break;
                    }
                }
                if (!prefix) {
                    break;
                }
                start = wordStart;
                moved = true;
            }
            /* An ANNOTATIONS block directly above: a line
               holding only END, entry lines, and a line
               holding only ANNOTATIONS. */
            std::size_t lineStart = source.rfind(
                '\n', start == 0 ? 0 : start - 1);
            lineStart =
                lineStart == std::string::npos ? 0 : lineStart + 1;
            std::size_t cursor = lineStart;
            auto previousLine = [&](std::size_t &lineBegin,
                                    std::string &trimmed) {
                if (cursor == 0) {
                    return false;
                }
                std::size_t prevEnd = cursor - 1;
                std::size_t prevStart = source.rfind(
                    '\n', prevEnd == 0 ? 0 : prevEnd - 1);
                prevStart = prevStart == std::string::npos
                                ? 0
                                : prevStart + 1;
                std::string line =
                    source.substr(prevStart, prevEnd - prevStart);
                std::size_t first =
                    line.find_first_not_of(" \t\r");
                std::size_t last =
                    line.find_last_not_of(" \t\r");
                trimmed = first == std::string::npos
                              ? ""
                              : line.substr(first,
                                            last - first + 1);
                lineBegin = prevStart;
                cursor = prevStart;
                return true;
            };
            std::size_t lineBegin = 0;
            std::string trimmed;
            bool sawEnd = false;
            for (int scanned = 0; scanned < 66; scanned++) {
                if (!previousLine(lineBegin, trimmed)) {
                    break;
                }
                if (trimmed.empty()) {
                    if (sawEnd) {
                        break;
                    }
                    continue;
                }
                if (!sawEnd) {
                    if (trimmed != "END") {
                        break;
                    }
                    sawEnd = true;
                    continue;
                }
                if (trimmed == "ANNOTATIONS") {
                    std::size_t first = source.find_first_not_of(
                        " \t", lineBegin);
                    if (first < start) {
                        start = first;
                        moved = true;
                    }
                    break;
                }
            }
            if (!moved) {
                break;
            }
        }
        return start;
    }

    /* The named END closing a declaration: searches from
       `from` for END KIND name (or END KIND alone when
       name is empty, the constructor form) at a word
       boundary. Returns the offset just past the name and
       fills nameRange; 0 when there is none. */
    std::size_t namedEnd(std::size_t from, const std::string &kind,
                         const std::string &name,
                         ByteRange &nameRange) const {
        const std::string &source = text();
        std::string needle = "END " + kind;
        if (!name.empty()) {
            needle += " " + name;
        }
        std::size_t at = from;
        while ((at = source.find(needle, at)) !=
               std::string::npos) {
            std::size_t after = at + needle.size();
            bool beforeOk =
                at == 0 ||
                !(std::isalnum(static_cast<unsigned char>(
                      source[at - 1])) ||
                  source[at - 1] == '_');
            bool afterOk =
                after >= source.size() ||
                !(std::isalnum(static_cast<unsigned char>(
                      source[after])) ||
                  source[after] == '_');
            if (beforeOk && afterOk) {
                nameRange = name.empty()
                                ? ByteRange{at + 4, kind.size()}
                                : ByteRange{after - name.size(),
                                            name.size()};
                return after;
            }
            at = after;
        }
        return 0;
    }

    void addReference(std::string name, ByteRange range,
                      ReferenceRole role, std::string qualifier,
                      std::size_t scope) {
        if (name.empty() || range.length == 0) {
            return;
        }
        Reference ref;
        ref.name = std::move(name);
        ref.uri = out.uri_;
        ref.range = range;
        ref.role = role;
        ref.qualifier = std::move(qualifier);
        ref.scopeOffset = scope;
        out.file_.references.push_back(std::move(ref));
    }

    Reference &lastReference() {
        return out.file_.references.back();
    }
};

std::string annotationPrefix(const FreyaVec &annotations);
void annotationReferences(Builder &builder,
                          const FreyaVec &annotations);
void walkBound(Builder &builder, const FreyaBound &bound,
               std::size_t scope);
void walkBoundExpr(Builder &builder, const FreyaBoundExpr *expr,
                   std::size_t scope);
/* Type parameter symbols for one declaration, with bound
   references. parentOffset is the enclosing declaration;
   scope is the scope body references use (the function
   scope, or the declaration offset for type declarations,
   whose members resolve through containment). */
void extractTypeParams(Builder &builder, const FreyaVec &typeParams,
                       const std::string &container,
                       std::size_t parentOffset, std::size_t scope);
void walkType(Builder &builder, const FreyaType *type, std::size_t scope);
void walkExpr(Builder &builder, const FreyaExpr *expr, std::size_t scope);
void walkStmt(Builder &builder, const FreyaStmt *stmt, std::size_t scope,
              const std::string &container);
void walkBlock(Builder &builder, const FreyaVec &body, std::size_t scope,
               const std::string &container);
void extractProgram(Builder &builder, const FreyaProgram &program);

} // namespace freya::lsp::detail

#endif
