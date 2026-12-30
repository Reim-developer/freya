#ifndef FREYA_LSP_ANALYSIS_INTERNAL_HXX
#define FREYA_LSP_ANALYSIS_INTERNAL_HXX

#include <algorithm>
#include <cstddef>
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
std::string baseTypeName(const FreyaType *type);
std::string baseTypeNameOfRendered(const std::string &rendered);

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
    std::size_t indexedSymbols = 0;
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
                symbol.kind == SymbolKind::Parameter) {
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

void walkType(Builder &builder, const FreyaType *type, std::size_t scope);
void walkExpr(Builder &builder, const FreyaExpr *expr, std::size_t scope);
void walkStmt(Builder &builder, const FreyaStmt *stmt, std::size_t scope,
              const std::string &container);
void walkBlock(Builder &builder, const FreyaVec &body, std::size_t scope,
               const std::string &container);
void extractProgram(Builder &builder, const FreyaProgram &program);

} // namespace freya::lsp::detail

#endif
