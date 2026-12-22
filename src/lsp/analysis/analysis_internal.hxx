#ifndef FREYA_LSP_ANALYSIS_INTERNAL_HXX
#define FREYA_LSP_ANALYSIS_INTERNAL_HXX

#include <cstddef>
#include <cstring>
#include <string>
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

    explicit Builder(ParsedAst &parsed) : out(parsed) {}

    const std::string &text() const { return out.text_; }

    /* First identifier token with this text at or after
       offset, within a bounded window. Declaration spans
       point at the keyword, so the name is the next such
       token; member spans point at the receiver, so the
       field is the next such token after the dot. */
    ByteRange findName(std::size_t offset, const std::string &name,
                       std::size_t window = 4096) const {
        for (std::size_t i = 0; i < tokens.size(); i++) {
            const FreyaToken &token = tokens[i];
            if (token.span.offset < offset) {
                continue;
            }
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

    /* Contiguous // lines directly above offset. */
    std::string docComment(std::size_t offset) const {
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

    std::size_t statementEnd(std::size_t offset) const {
        for (const FreyaToken &token : tokens) {
            if (token.span.offset >= offset &&
                token.kind == FREYA_TOK_NEWLINE) {
                return token.span.offset;
            }
        }
        return text().size();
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
