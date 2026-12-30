#ifndef FREYA_LSP_ANALYSIS_HXX
#define FREYA_LSP_ANALYSIS_HXX

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "freya/loader.h"
#include "lsp/core/symbol.hxx"

namespace freya::lsp {

struct Diagnostic {
    ByteRange range;
    std::string message;
    std::string code;
    std::string label;
    std::string help;
    std::string expected;
    std::string found;
    std::string note;
    int severity = 1; /* LSP DiagnosticSeverity.Error */
};

enum class TokenClass {
    Keyword,
    Identifier,
    Number,
    String,
    Operator,
    Comment,
};

struct TokenInfo {
    TokenClass kind = TokenClass::Identifier;
    ByteRange range;
    std::string text;
};

/* One immutable analysis snapshot of one document version:
   clangd's ParsedAST, scaled to Freya. It owns the text it
   was built from, the extracted symbols and references, the
   token stream for semantic highlighting, and the checker
   diagnostics for exactly that version. No compiler pointer
   escapes: the arena that held the AST is freed before the
   snapshot is published, so a stale snapshot can be read by
   any feature while a newer version is analyzed.
   This class is the only LSP consumer of the compiler's
   internal headers; everything above it speaks Symbol,
   Reference, and Diagnostic. */
class ParsedAst {
public:
    /* check=true runs the loader and checker (open documents,
       for diagnostics). check=false is syntax only: lex,
       parse, extract (background index files, where running
       the whole-program checker per file would be waste). */
    /* Source overlay for imports: given a normalized path,
       the current in-memory text for it (an open buffer), or
       nothing to fall through to disk. Checking an importer
       must see unsaved edits in the files it imports, the
       same text the editor shows. */
    using Overlay = std::function<std::optional<std::string>(
        const std::string &path)>;

    /* A checked build may reuse the syntax snapshot of the
       same text instead of lexing, parsing, and extracting
       the entry file a second time, and may load through
       the module cache so imported modules serve their
       pristine parse and skip bodies already checked clean
       against the same import closure. Both are pure
       reuse: diagnostics, symbols, and tokens are exactly
       what an uncached build of the same text produces. */
    /* retainEntryParse keeps the clean entry parse alive in
       the snapshot so the checked build of the same text can
       hand it to the loader instead of lexing and parsing
       the entry file a second time. Only open documents
       retain: a background snapshot of every workspace file
       holding its AST arena would trade the edit latency
       for index memory. A parse with diagnostics never
       retains; the checked build then parses fresh and
       reports them exactly as an uncached load does. */
    static std::shared_ptr<const ParsedAst> build(
        std::string uri, std::string path, std::string text,
        std::int64_t version, bool check,
        const Overlay &overlay = {},
        FreyaModuleCache *cache = nullptr,
        const ParsedAst *syntax = nullptr,
        bool retainEntryParse = false);

    bool hasEntryParse() const {
        return entryArena_ != nullptr;
    }
    /* The retained parse as the loader consumes it, valid
       while this snapshot lives. Absent when nothing was
       retained. */
    std::optional<FreyaEntryParse> entryParse() const {
        if (entryArena_ == nullptr) {
            return std::nullopt;
        }
        return FreyaEntryParse{&entryProgram_, text_.data(),
                               text_.size()};
    }

    const std::string &uri() const { return uri_; }
    const std::string &path() const { return path_; }
    const std::string &text() const { return text_; }
    std::int64_t version() const { return version_; }
    const FileSymbols &file() const { return file_; }
    const std::vector<Diagnostic> &diagnostics() const {
        return diagnostics_;
    }
    const std::vector<TokenInfo> &tokens() const { return tokens_; }

    /* Written only by build(), before publication as
       shared_ptr<const ParsedAst>. */
    std::string uri_;
    std::string path_;
    std::string text_;
    std::int64_t version_ = 0;
    FileSymbols file_;
    std::vector<Diagnostic> diagnostics_;
    std::vector<TokenInfo> tokens_;
    /* The retained entry parse and the arena owning it.
       The checked snapshot never copies these: it borrows
       the syntax snapshot's parse during its build only,
       so a published checked snapshot references no arena
       a later edit can free. */
    std::shared_ptr<void> entryArena_;
    FreyaProgram entryProgram_{};
};

} // namespace freya::lsp

#endif
