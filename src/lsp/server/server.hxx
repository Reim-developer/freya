#ifndef FREYA_LSP_SERVER_HXX
#define FREYA_LSP_SERVER_HXX

#include <cstdio>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "lsp/core/document.hxx"
#include "lsp/features/features.hxx"
#include "lsp/index/index.hxx"
#include "lsp/core/json.hxx"
#include "lsp/core/transport.hxx"

namespace freya::lsp {

/* The LSP server: clangd's ClangdLSPServer plus the binding
   layer of ClangdServer, scaled to one process. It owns the
   transport, the document store, the merged index, and the
   lifecycle state machine. Requests are dispatched in
   arrival order on the main thread; the only other thread
   is the background index scan, so a request always sees
   the latest document version and diagnostics are never
   stale. Cancellation is honored for requests that arrive
   after their $/cancelRequest, which is the pipelined case
   an editor actually produces. */
class Server {
public:
    Server(std::FILE *in, std::FILE *out, std::FILE *err);
    int run();

private:
    enum class State { Uninitialized, Running, Shutdown };

    void send(JsonBuilder &json, JsonBuilder::Value root);
    void sendResult(Json id, JsonBuilder &json,
                    JsonBuilder::Value result);
    void sendError(Json id, int code, const std::string &message);
    void sendNotification(const std::string &method,
                          JsonBuilder &json,
                          JsonBuilder::Value params);
    void log(const std::string &message);

    void handle(Json root);
    void handleInitialize(Json id, Json params);
    void handleDidOpen(Json params);
    void handleDidChange(Json params);
    void handleDidClose(Json params);
    void analyzeAndPublish(
        const std::shared_ptr<Document> &document);
    void publishDiagnostics(
        const std::shared_ptr<const ParsedAst> &snapshot);
    void clearDiagnostics(const std::string &uri);

    std::shared_ptr<const ParsedAst> snapshotFor(
        const std::string &uri);
    bool positionParams(Json params, std::string &uri,
                        std::size_t &offset,
                        std::shared_ptr<const ParsedAst> &snapshot);
    bool rangeParams(Json params, Range &range);

    Transport transport_;
    std::FILE *err_;
    DocumentStore store_;
    Index index_;
    /* Declared before features_, which holds references to
       both: member initialization follows declaration order. */
    PositionEncoding encoding_ = PositionEncoding::Utf16;
    ServerOptions options_;
    Features features_;
    State state_ = State::Uninitialized;
    bool exitRequested_ = false;
    std::vector<std::string> workspaceRoots_;
    std::set<std::string> cancelledIds_;
    std::map<std::string, std::vector<Diagnostic>>
        lastDiagnostics_;
};

} // namespace freya::lsp

#endif
