#ifndef FREYA_LSP_SERVER_HXX
#define FREYA_LSP_SERVER_HXX

#include <condition_variable>
#include <cstdio>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "lsp/core/document.hxx"
#include "lsp/features/features.hxx"
#include "lsp/index/index.hxx"
#include "lsp/core/json.hxx"
#include "lsp/core/transport.hxx"

namespace freya::lsp {

/* The LSP server: clangd's ClangdLSPServer plus the binding
   layer of ClangdServer, scaled to one process. It owns the
   transport, the document store, the merged index with its
   query database, and the lifecycle state machine.

   Scheduling follows clangd's TUScheduler in miniature. A
   reader thread frames messages into an inbox so the main
   thread can see pipelined work: consecutive didChange
   writes for one file that are already queued coalesce into
   a single analysis of the latest version, superseded
   writes never build a snapshot, and a $/cancelRequest that
   arrives before its request answers that request with the
   cancellation error. Reads are dispatched in arrival order
   after the writes issued before them, so a request always
   sees the latest document version and diagnostics are
   never stale. Analysis itself is demand-driven through
   the query database: an edit recomputes its own file, and
   importers recompute only when the edited file's public
   signature actually changed. A file outside every module
   tree -- not reachable from a declared target entry, and
   without a project not reachable from a workspace main --
   is detached: it gets one diagnostic saying so and every
   service request for it is refused, until an edit links
   it into a tree. */
class Server {
public:
    Server(std::FILE *in, std::FILE *out, std::FILE *err);
    int run();

private:
    enum class State { Uninitialized, Running, Shutdown };

    /* Framed messages from the reader thread. Shared with
       that thread so it can outlive run() when the client
       sends exit and keeps stdin open: the reader stays
       blocked on the stream while the process winds down,
       holding only this inbox and the transport. */
    struct Inbox {
        std::mutex mutex;
        std::condition_variable ready;
        std::deque<Transport::Frame> frames;
    };

    void send(JsonBuilder &json, JsonBuilder::Value root);
    void sendResult(Json id, JsonBuilder &json,
                    JsonBuilder::Value result);
    void sendError(Json id, int code, const std::string &message);
    void sendNotification(const std::string &method,
                          JsonBuilder &json,
                          JsonBuilder::Value params);
    void log(const std::string &message);

    Transport::Frame nextFrame();
    /* Next frame if one arrives within the grace window;
       used only to spot pipelined writes worth coalescing. */
    std::optional<Transport::Frame> tryNextFrame();

    void handle(Json root);
    void handleInitialize(Json id, Json params);
    void handleDidOpen(Json params);
    void handleDidChange(Json params);
    void handleDidClose(Json params);
    /* Applies one didChange to the store without analyzing;
       nullptr when the change set was rejected whole. */
    std::shared_ptr<Document> applyDidChange(Json params);
    void analyzeAndPublish(
        const std::shared_ptr<Document> &document);
    /* Re-analyzes open documents that transitively import
       the changed file. Called only when its public
       signature moved; body edits never reach here. */
    void recheckDependents(const std::string &changedUri);
    /* Current signature stamps of everything the snapshot
       transitively imports, for the checked query. The
       closure is memoized per document: a warm request
       verifies the root import list, the identity of every
       dependency snapshot through the stamp cache, and the
       build, manifest, and lock stamps that governed
       resolution, instead of walking the transitive graph
       and re-resolving every import edge per request. */
    std::vector<Dependency> dependenciesOf(
        const std::shared_ptr<const ParsedAst> &snapshot);
    struct DependencyMemo {
        std::string rootPath;
        std::uint64_t importsHash = 0;
        std::vector<Dependency> dependencies;
        /* Resolved path and the snapshot it loaded when the
           closure was computed. Identity is the proof: the
           stamp cache returns the same snapshot object for
           an unmoved file and an open buffer replaces its
           snapshot on edit, so a different object means the
           text, signature, or imports may have moved. */
        std::vector<std::pair<
            std::string, std::shared_ptr<const ParsedAst>>>
            files;
        /* Imports that resolved nowhere when the closure was
           computed, re-resolved on verification so creating
           the module is seen; resolved paths that failed to
           load ride in files with a null snapshot. */
        std::vector<std::pair<std::string, std::string>>
            unresolved;
        std::vector<std::pair<std::string, FileStamp>> guards;
    };
    void publishDiagnostics(
        const std::shared_ptr<const ParsedAst> &snapshot,
        std::int64_t version);
    void clearDiagnostics(const std::string &uri);
    /* Module-tree linkage for one URI, and the refusal
       surface built on it. */
    Linkage linkageOf(const std::string &uri);
    void publishUnlinked(
        const std::shared_ptr<Document> &document,
        const std::shared_ptr<const ParsedAst> &syntax);
    /* Re-analyzes open documents whose linkage changed
       since they were last published: an import added or
       removed elsewhere, a build file edited, the
       background scan settling. */
    void refreshLinkage();
    bool refuseUnlinked(Json id, const std::string &method,
                        Json params);

    std::shared_ptr<const ParsedAst> snapshotFor(
        const std::string &uri);
    bool positionParams(Json params, std::string &uri,
                        std::size_t &offset,
                        std::shared_ptr<const ParsedAst> &snapshot);
    bool rangeParams(Json params, Range &range);

    std::shared_ptr<Transport> transport_;
    std::shared_ptr<Inbox> inbox_ = std::make_shared<Inbox>();
    std::deque<Transport::Frame> pending_;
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
    std::map<std::string, Linkage> linkageState_;
    bool refreshingLinkage_ = false;
    bool scanSettled_ = true;
    std::map<std::string, std::vector<Diagnostic>>
        lastDiagnostics_;
    std::map<std::string, DependencyMemo> dependencyMemos_;
};

} // namespace freya::lsp

#endif
