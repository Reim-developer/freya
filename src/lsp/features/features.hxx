#ifndef FREYA_LSP_FEATURES_HXX
#define FREYA_LSP_FEATURES_HXX

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "lsp/core/document.hxx"
#include "lsp/index/index.hxx"
#include "lsp/core/json.hxx"

namespace freya::lsp {

namespace detail {
struct FeatureResolver;
} // namespace detail


struct ServerOptions {
    bool backgroundIndex = true;
    bool inlayParameterNames = true;
    bool inlayTypeHints = true;
};

/* Editor features over analysis snapshots and the merged
   index: hover, definition, references, rename, symbols,
   completion, signature help, semantic tokens, inlay hints,
   code actions, formatting. Every method takes the snapshot
   pinned for the request and a byte offset; protocol shapes
   (positions, ranges, JSON) are produced here so the server
   stays a dispatcher. Resolution is semantic: references
   resolve through scopes, imports, and containers, never by
   text search, so rename cannot touch a comment, a string,
   or a shadowed binding. */
class Features {
public:
    Features(Index &index, PositionEncoding encoding,
             ServerOptions options)
        : index_(index), encoding_(encoding), options_(options) {}

    void setEncoding(PositionEncoding encoding) {
        encoding_ = encoding;
    }
    void setOptions(ServerOptions options) { options_ = options; }

    JsonBuilder::Value hover(
        JsonBuilder &json,
        const std::shared_ptr<const ParsedAst> &snapshot,
        std::size_t offset);
    JsonBuilder::Value definition(
        JsonBuilder &json,
        const std::shared_ptr<const ParsedAst> &snapshot,
        std::size_t offset);
    JsonBuilder::Value references(
        JsonBuilder &json,
        const std::shared_ptr<const ParsedAst> &snapshot,
        std::size_t offset, bool includeDeclaration);
    JsonBuilder::Value documentHighlight(
        JsonBuilder &json,
        const std::shared_ptr<const ParsedAst> &snapshot,
        std::size_t offset);
    /* Returns an error message instead of a value when the
       position cannot be renamed. */
    std::optional<std::string> prepareRename(
        JsonBuilder &json,
        const std::shared_ptr<const ParsedAst> &snapshot,
        std::size_t offset, JsonBuilder::Value &result);
    std::optional<std::string> rename(
        JsonBuilder &json,
        const std::shared_ptr<const ParsedAst> &snapshot,
        std::size_t offset, const std::string &newName,
        JsonBuilder::Value &result);
    JsonBuilder::Value documentSymbols(
        JsonBuilder &json,
        const std::shared_ptr<const ParsedAst> &snapshot,
        bool hierarchical);
    JsonBuilder::Value workspaceSymbols(JsonBuilder &json,
                                        const std::string &query);
    JsonBuilder::Value completion(
        JsonBuilder &json,
        const std::shared_ptr<const ParsedAst> &snapshot,
        std::size_t offset);
    JsonBuilder::Value signatureHelp(
        JsonBuilder &json,
        const std::shared_ptr<const ParsedAst> &snapshot,
        std::size_t offset);
    JsonBuilder::Value semanticTokens(
        JsonBuilder &json,
        const std::shared_ptr<const ParsedAst> &snapshot,
        std::optional<Range> range);
    JsonBuilder::Value inlayHints(
        JsonBuilder &json,
        const std::shared_ptr<const ParsedAst> &snapshot,
        Range range);
    JsonBuilder::Value codeActions(
        JsonBuilder &json,
        const std::shared_ptr<const ParsedAst> &snapshot,
        Range range, const std::vector<Diagnostic> &diagnostics);
    JsonBuilder::Value formatting(
        JsonBuilder &json,
        const std::shared_ptr<const ParsedAst> &snapshot);
    /* On-type indent: typing the colon of ELSE, CASE, or
       DEFAULT, or the D completing END, dedents the line
       to its opener, which declarative editor rules cannot
       do while typing. */
    JsonBuilder::Value onTypeFormatting(
        JsonBuilder &json,
        const std::shared_ptr<const ParsedAst> &snapshot,
        std::size_t offset, const std::string &character);

    /* Shared JSON shapes. */
    JsonBuilder::Value positionJson(JsonBuilder &json,
                                    Position position);
    JsonBuilder::Value rangeJson(JsonBuilder &json, Range range);
    JsonBuilder::Value locationJson(
        JsonBuilder &json, const std::string &uri,
        const std::string &text, ByteRange range);

    static const std::vector<std::string> &semanticTokenTypes();
    static const std::vector<std::string> &semanticTokenModifiers();

    /* Completion item-list cache work bound: a repeated
       request whose candidate sequence is unchanged --
       including after a body edit that moved no candidate
       -- is a hit and rebuilds no item objects. */
    struct CompletionCacheStats {
        std::size_t hits = 0;
        std::size_t misses = 0;
        std::size_t entries = 0;
    };
    CompletionCacheStats completionCacheStats() const {
        return {completionCacheHits_, completionCacheMisses_,
                completionCache_.size()};
    }

private:
    /* One cached completion item list: the exact candidate
       sequence it was built from, kept for byte-exact
       comparison on a fingerprint match, and the
       serialized items array with sentinel range numbers
       the caller splices the real edit range over. The
       items are a deterministic function of the candidate
       sequence and the range, so an exact sequence match
       can never serve a stale label, detail, or document. */
    struct CachedCompletion {
        struct Candidate {
            std::string label;
            int kind = 0;
            std::string detail;
            std::string documentation;
        };
        std::uint64_t fingerprint = 0;
        std::vector<Candidate> candidates;
        std::string fragment;
    };
    std::deque<CachedCompletion> completionCache_;
    std::size_t completionCacheHits_ = 0;
    std::size_t completionCacheMisses_ = 0;

    Index &index_;
    PositionEncoding encoding_;
    ServerOptions options_;
    friend struct detail::FeatureResolver;
};

bool isValidIdentifier(const std::string &name);
bool isKeywordName(const std::string &name);

} // namespace freya::lsp

#endif
