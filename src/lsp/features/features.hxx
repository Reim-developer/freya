#ifndef FREYA_LSP_FEATURES_HXX
#define FREYA_LSP_FEATURES_HXX

#include <cstddef>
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

    /* Shared JSON shapes. */
    JsonBuilder::Value positionJson(JsonBuilder &json,
                                    Position position);
    JsonBuilder::Value rangeJson(JsonBuilder &json, Range range);
    JsonBuilder::Value locationJson(
        JsonBuilder &json, const std::string &uri,
        const std::string &text, ByteRange range);

    static const std::vector<std::string> &semanticTokenTypes();
    static const std::vector<std::string> &semanticTokenModifiers();

private:
    Index &index_;
    PositionEncoding encoding_;
    ServerOptions options_;
    friend struct detail::FeatureResolver;
};

bool isValidIdentifier(const std::string &name);
bool isKeywordName(const std::string &name);

} // namespace freya::lsp

#endif
