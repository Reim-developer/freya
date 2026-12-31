#include "lsp/server/server.hxx"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <utility>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

#include "lsp/core/uri.hxx"

#ifndef FREYA_VERSION
#define FREYA_VERSION 0.0.0
#endif
#define FREYA_LSP_STRINGIFY_(value) #value
#define FREYA_LSP_STRINGIFY(value) FREYA_LSP_STRINGIFY_(value)

namespace freya::lsp {
namespace {

std::string idKey(Json id) {
    if (auto text = id.asString()) {
        return "s:" + std::string(*text);
    }
    if (auto number = id.asInt()) {
        return "i:" + std::to_string(*number);
    }
    return "";
}

bool validId(Json id) {
    return id.isNull() || id.isString() || id.isInt();
}

std::optional<Position> parsePosition(Json value) {
    auto line = value.get("line").asInt();
    auto character = value.get("character").asInt();
    if (!line.has_value() || !character.has_value() || *line < 0 ||
        *character < 0) {
        return std::nullopt;
    }
    return Position{*line, *character};
}

std::optional<Range> parseRange(Json value) {
    auto start = parsePosition(value.get("start"));
    auto end = parsePosition(value.get("end"));
    if (!start.has_value() || !end.has_value()) {
        return std::nullopt;
    }
    return Range{*start, *end};
}

std::string uriOf(Json params) {
    auto uri = params.get("textDocument").get("uri").asString();
    return uri.has_value() ? std::string(*uri) : std::string();
}

} // namespace

Server::Server(std::FILE *in, std::FILE *out, std::FILE *err)
    : transport_(std::make_shared<Transport>(in, out)), err_(err),
      features_(index_, encoding_, options_) {}

void Server::log(const std::string &message) {
    if (err_ != nullptr) {
        std::fprintf(err_, "freya-lsp: %s\n", message.c_str());
        std::fflush(err_);
    }
}

void Server::send(JsonBuilder &json, JsonBuilder::Value root) {
    json.setRoot(root);
    if (!transport_->write(json.serialize())) {
        exitRequested_ = true;
    }
}

void Server::sendResult(Json id, JsonBuilder &json,
                        JsonBuilder::Value result) {
    JsonBuilder::Value root = json.object();
    json.add(root, "jsonrpc", json.string("2.0"));
    json.add(root, "id", json.copy(id));
    json.add(root, "result", result);
    send(json, root);
}

void Server::sendError(Json id, int code,
                       const std::string &message) {
    JsonBuilder json;
    JsonBuilder::Value root = json.object();
    json.add(root, "jsonrpc", json.string("2.0"));
    json.add(root, "id", json.copy(id));
    JsonBuilder::Value error = json.object();
    json.add(error, "code", json.integer(code));
    json.add(error, "message", json.string(message));
    json.add(root, "error", error);
    send(json, root);
}

void Server::sendNotification(const std::string &method,
                              JsonBuilder &json,
                              JsonBuilder::Value params) {
    JsonBuilder::Value root = json.object();
    json.add(root, "jsonrpc", json.string("2.0"));
    json.add(root, "method", json.string(method));
    json.add(root, "params", params);
    send(json, root);
}

Transport::Frame Server::nextFrame() {
    if (!pending_.empty()) {
        Transport::Frame frame = std::move(pending_.front());
        pending_.pop_front();
        return frame;
    }
    std::unique_lock<std::mutex> lock(inbox_->mutex);
    inbox_->ready.wait(lock,
                       [this]() { return !inbox_->frames.empty(); });
    Transport::Frame frame = std::move(inbox_->frames.front());
    inbox_->frames.pop_front();
    return frame;
}

std::optional<Transport::Frame> Server::tryNextFrame() {
    if (!pending_.empty()) {
        Transport::Frame frame = std::move(pending_.front());
        pending_.pop_front();
        return frame;
    }
    std::unique_lock<std::mutex> lock(inbox_->mutex);
    /* A pipelined write is already in the pipe; give the
       reader a brief grace window to frame it before
       deciding this write stands alone. Five milliseconds
       is far below typing cadence and far above framing
       time, so coalescing is deterministic in practice
       without debouncing real keystrokes. */
    inbox_->ready.wait_for(
        lock, std::chrono::milliseconds(5),
        [this]() { return !inbox_->frames.empty(); });
    if (inbox_->frames.empty()) {
        return std::nullopt;
    }
    Transport::Frame frame = std::move(inbox_->frames.front());
    inbox_->frames.pop_front();
    return frame;
}

int Server::run() {
#if defined(_WIN32)
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    /* The reader thread only frames bytes; all dispatch,
       analysis, and writing stay on this thread, so no
       feature ever races another. Its one job is making
       pipelined writes visible for coalescing. */
    std::thread reader([transport = transport_,
                        inbox = inbox_]() {
        for (;;) {
            Transport::Frame frame = transport->read();
            bool terminal =
                frame.status != Transport::Status::Message;
            {
                std::lock_guard<std::mutex> lock(inbox->mutex);
                inbox->frames.push_back(std::move(frame));
            }
            inbox->ready.notify_one();
            if (terminal) {
                return;
            }
        }
    });
    int status = 0;
    bool readerFinished = false;
    while (!exitRequested_) {
        Transport::Frame frame = nextFrame();
        if (frame.status == Transport::Status::EndOfStream) {
            readerFinished = true;
            break;
        }
        if (frame.status == Transport::Status::ProtocolError) {
            log("protocol error: " + frame.error);
            readerFinished = true;
            status = 1;
            break;
        }
        std::optional<JsonDocument> document =
            JsonDocument::parse(frame.body);
        if (!document.has_value()) {
            sendError(Json(), -32700, "parse error");
            continue;
        }
        try {
            handle(document->root());
        } catch (const std::exception &error) {
            log(std::string("internal error: ") + error.what());
            Json id = document->root().get("id");
            if (id.valid() && validId(id)) {
                sendError(id, -32603, "internal error");
            }
        } catch (...) {
            log("internal error");
        }
    }
    index_.stopBackground();
    if (status != 0) {
        reader.join();
        return status;
    }
    int code = state_ == State::Shutdown ? 0 : 1;
    if (!readerFinished) {
        /* The exit frame can win the race against the
           reader framing the end of stream behind it: a
           client that closed stdin, and every embedded
           caller feeding a finite stream, has a terminal
           frame on its way. Give it a brief grace window
           so run() returns to its caller instead of ending
           the process under it. */
        std::unique_lock<std::mutex> lock(inbox_->mutex);
        inbox_->ready.wait_for(
            lock, std::chrono::milliseconds(250), [this]() {
                return !inbox_->frames.empty() &&
                       inbox_->frames.front().status !=
                           Transport::Status::Message;
            });
        readerFinished =
            !inbox_->frames.empty() &&
            inbox_->frames.front().status !=
                Transport::Status::Message;
    }
    if (readerFinished) {
        reader.join();
        return code;
    }
    /* The client sent exit and kept stdin open, so the
       reader is blocked inside the stream holding its lock;
       returning through exit() would deadlock flushing it.
       The protocol's exit is a process exit: flush what we
       owe the client and leave. */
    transport_->flush();
    if (err_ != nullptr) {
        std::fflush(err_);
    }
    reader.detach();
    std::_Exit(code);
}

std::vector<Dependency> Server::dependenciesOf(
    const std::shared_ptr<const ParsedAst> &snapshot) {
    /* Transitive imports: a re-export chain means a change
       two modules away can move this file's diagnostics,
       and the checked query must record every signature it
       implicitly read. Resolution follows the index rules;
       unresolvable imports record nothing, matching the
       loader diagnostic the checker already reports. */
    std::uint64_t rootImports = Database::importsHashOf(*snapshot);
    auto memo = dependencyMemos_.find(snapshot->uri());
    if (memo != dependencyMemos_.end() &&
        memo->second.rootPath == snapshot->path() &&
        memo->second.importsHash == rootImports) {
        bool fresh = true;
        for (const auto &guard : memo->second.guards) {
            if (!(index_.stampOf(guard.first) == guard.second)) {
                fresh = false;
                break;
            }
        }
        /* Every dependency snapshot must still be the
           object the closure recorded. loadPath verifies
           the file stamp, or returns the open buffer's
           current snapshot, so identity proves the text
           and signature behind the recorded dependency
           have not moved. A dependency that stopped
           loading, or a root import that now resolves
           elsewhere under moved guards, recomputes. */
        for (const auto &file : memo->second.files) {
            if (!fresh) {
                break;
            }
            if (index_.loadPath(file.first) != file.second) {
                fresh = false;
            }
        }
        for (const auto &edge : memo->second.unresolved) {
            if (!fresh) {
                break;
            }
            if (!index_.resolveImport(edge.first, edge.second)
                     .empty()) {
                fresh = false;
            }
        }
        if (fresh) {
            return memo->second.dependencies;
        }
        dependencyMemos_.erase(memo);
    }
    DependencyMemo computed;
    computed.rootPath = snapshot->path();
    computed.importsHash = rootImports;
    std::set<std::string> visited{snapshot->uri()};
    std::set<std::string> visitedPaths;
    std::set<std::string> guardedDirs;
    std::vector<std::shared_ptr<const ParsedAst>> frontier{
        snapshot};
    Database &database = index_.database();
    while (!frontier.empty()) {
        auto current = frontier.back();
        frontier.pop_back();
        /* Resolution for imports written in one directory
           is governed by one build, manifest, and lock;
           record their stamps once per directory so a
           build file edit anywhere in the closure misses
           the memo instead of serving the old tree. */
        std::string dir = parentPath(current->path());
        if (guardedDirs.insert(dir).second) {
            for (auto &guard :
                 index_.resolutionGuards(current->path())) {
                bool known = false;
                for (const auto &held : computed.guards) {
                    if (held.first == guard.first) {
                        known = true;
                        break;
                    }
                }
                if (!known) {
                    computed.guards.push_back(std::move(guard));
                }
            }
        }
        for (const Import &import : current->file().imports) {
            std::string path = index_.resolveImport(
                current->path(), import.path);
            if (path.empty()) {
                computed.unresolved.emplace_back(
                    current->path(), import.path);
                continue;
            }
            if (!visitedPaths.insert(normalizePath(path))
                     .second) {
                continue;
            }
            auto target = index_.loadPath(path);
            if (target == nullptr) {
                computed.files.emplace_back(path, nullptr);
                continue;
            }
            if (!visited.insert(target->uri()).second) {
                continue;
            }
            computed.dependencies.push_back(
                {target->uri(), database.signature(target->uri())});
            computed.files.emplace_back(path, target);
            frontier.push_back(target);
        }
    }
    std::vector<Dependency> dependencies =
        computed.dependencies;
    dependencyMemos_[snapshot->uri()] = std::move(computed);
    return dependencies;
}

std::shared_ptr<const ParsedAst> Server::snapshotFor(
    const std::string &uri) {
    if (auto document = store_.find(uri)) {
        Database &database = index_.database();
        database.setInput(uri, uriToPath(uri).value_or(""),
                          document->text(), document->version(),
                          Durability::Low);
        auto syntax = database.syntax(uri, true);
        if (syntax == nullptr) {
            return nullptr;
        }
        auto snapshot =
            database.checked(uri, dependenciesOf(syntax));
        index_.updateDynamic(snapshot);
        return snapshot;
    }
    if (auto snapshot = index_.findByUri(uri)) {
        return snapshot;
    }
    if (auto path = uriToPath(uri)) {
        return index_.loadPath(*path);
    }
    return nullptr;
}

bool Server::positionParams(
    Json params, std::string &uri, std::size_t &offset,
    std::shared_ptr<const ParsedAst> &snapshot) {
    uri = uriOf(params);
    auto position = parsePosition(params.get("position"));
    if (uri.empty() || !position.has_value()) {
        return false;
    }
    snapshot = snapshotFor(uri);
    if (snapshot == nullptr) {
        return false;
    }
    Document document(uri, snapshot->text(), snapshot->version());
    auto found = document.offsetAt(*position, encoding_);
    if (!found.has_value()) {
        return false;
    }
    offset = *found;
    return true;
}

bool Server::rangeParams(Json params, Range &range) {
    auto parsed = parseRange(params.get("range"));
    if (!parsed.has_value()) {
        return false;
    }
    range = *parsed;
    return true;
}

void Server::publishDiagnostics(
    const std::shared_ptr<const ParsedAst> &snapshot,
    std::int64_t version) {
    lastDiagnostics_[snapshot->uri()] = snapshot->diagnostics();
    JsonBuilder json;
    JsonBuilder::Value params = json.object();
    json.add(params, "uri", json.string(snapshot->uri()));
    /* The client's version, not the snapshot's: a memo
       reused for identical text carries the version it was
       built at, and diagnostics must name the version the
       client thinks it sent. */
    json.add(params, "version", json.integer(version));
    JsonBuilder::Value items = json.array();
    Document document(snapshot->uri(), snapshot->text(),
                      snapshot->version());
    for (const Diagnostic &diagnostic : snapshot->diagnostics()) {
        JsonBuilder::Value item = json.object();
        json.add(item, "range",
                 features_.rangeJson(
                     json, document.rangeOf(diagnostic.range.offset,
                                            diagnostic.range.length,
                                            encoding_)));
        json.add(item, "severity", json.integer(diagnostic.severity));
        if (!diagnostic.code.empty()) {
            json.add(item, "code", json.string(diagnostic.code));
        }
        json.add(item, "source", json.string("freya"));
        std::string message = diagnostic.message;
        /* Append each structured part once: a part the
           headline already carries (a did-you-mean repeated
           in the help) must not triplicate in the editor. */
        auto appendOnce = [&message](const std::string &prefix,
                                     const std::string &part) {
            if (!part.empty() &&
                message.find(part) == std::string::npos) {
                message += prefix + part;
            }
        };
        if (!diagnostic.label.empty() &&
            message.find(diagnostic.label) ==
                std::string::npos) {
            message += " (" + diagnostic.label + ")";
        }
        appendOnce("\nexpected: ", diagnostic.expected);
        appendOnce("\nfound: ", diagnostic.found);
        appendOnce("\nhelp: ", diagnostic.help);
        appendOnce("\nnote: ", diagnostic.note);
        json.add(item, "message", json.string(message));
        json.push(items, item);
    }
    json.add(params, "diagnostics", items);
    sendNotification("textDocument/publishDiagnostics", json,
                     params);
}

void Server::clearDiagnostics(const std::string &uri) {
    lastDiagnostics_.erase(uri);
    JsonBuilder json;
    JsonBuilder::Value params = json.object();
    json.add(params, "uri", json.string(uri));
    json.add(params, "diagnostics", json.array());
    sendNotification("textDocument/publishDiagnostics", json,
                     params);
}

void Server::recheckDependents(const std::string &changedUri) {
    for (const auto &document : store_.all()) {
        if (document->uri() == changedUri) {
            continue;
        }
        auto syntax = index_.database().syntax(document->uri());
        if (syntax == nullptr) {
            continue;
        }
        bool depends = false;
        for (const Dependency &dependency :
             dependenciesOf(syntax)) {
            if (dependency.uri == changedUri) {
                depends = true;
                break;
            }
        }
        if (depends) {
            /* The dependent's own text is unchanged; its
               checked query recomputes because a recorded
               dependency signature moved. Its signature
               cannot move in turn -- signatures are syntax
               only -- so one pass settles the graph. */
            analyzeAndPublish(document);
        }
    }
}

Linkage Server::linkageOf(const std::string &uri) {
    auto path = uriToPath(uri);
    if (!path.has_value()) {
        return Linkage::Linked;
    }
    return index_.linkage(*path);
}

void Server::publishUnlinked(
    const std::shared_ptr<Document> &document,
    const std::shared_ptr<const ParsedAst> &syntax) {
    auto snapshot = std::make_shared<ParsedAst>(*syntax);
    Diagnostic diagnostic;
    diagnostic.range = {0, document->text().empty()
                                   ? std::size_t{0}
                                   : std::size_t{1}};
    diagnostic.code = "E1901";
    diagnostic.label = "file outside the module tree";
    diagnostic.message =
        "this file is not part of any module tree: no "
        "declared target entry imports it, so FreyaLSP "
        "cannot offer services for it";
    diagnostic.help =
        "FROM a IMPORT it target entry module, declare it as a target entry in build.frey, or give it a main function";
    diagnostic.severity = 1;
    snapshot->diagnostics_ = {diagnostic};
    publishDiagnostics(snapshot, document->version());
}

void Server::refreshLinkage() {
    if (refreshingLinkage_) {
        return;
    }
    refreshingLinkage_ = true;
    for (const auto &document : store_.all()) {
        auto known = linkageState_.find(document->uri());
        if (known == linkageState_.end()) {
            continue;
        }
        Linkage now = linkageOf(document->uri());
        if ((now == Linkage::Unlinked) !=
            (known->second == Linkage::Unlinked)) {
            analyzeAndPublish(document);
        } else {
            /* Unknown resolving to Linked changes nothing the
               client was told; republishing would only queue
               a stale duplicate diagnostics notification. */
            known->second = now;
        }
    }
    refreshingLinkage_ = false;
}

bool Server::refuseUnlinked(Json id, const std::string &method,
                            Json params) {
    std::string uri = uriOf(params);
    if (uri.empty() || linkageOf(uri) != Linkage::Unlinked) {
        return false;
    }
    JsonBuilder json;
    if (method == "textDocument/rename" ||
        method == "textDocument/prepareRename") {
        sendError(id, -32602,
                  "file is not part of any module tree");
    } else if (method == "textDocument/completion") {
        JsonBuilder::Value result = json.object();
        json.add(result, "isIncomplete", json.boolean(false));
        json.add(result, "items", json.array());
        sendResult(id, json, result);
    } else if (method == "textDocument/references" ||
               method == "textDocument/documentHighlight" ||
               method == "textDocument/documentSymbol" ||
               method == "textDocument/formatting" ||
               method == "textDocument/onTypeFormatting" ||
               method == "textDocument/codeAction" ||
               method == "textDocument/inlayHint") {
        sendResult(id, json, json.array());
    } else if (method == "textDocument/semanticTokens/full" ||
               method == "textDocument/semanticTokens/range") {
        JsonBuilder::Value result = json.object();
        json.add(result, "data", json.array());
        sendResult(id, json, result);
    } else {
        /* hover, definition, declaration, signature help */
        sendResult(id, json, json.null());
    }
    return true;
}

void Server::analyzeAndPublish(
    const std::shared_ptr<Document> &document) {
    Database &database = index_.database();
    const std::string &uri = document->uri();
    std::uint64_t oldSignature =
        database.hasInput(uri) ? database.signature(uri) : 0;
    database.setInput(uri, uriToPath(uri).value_or(""),
                      document->text(), document->version(),
                      Durability::Low);
    auto syntax = database.syntax(uri, true);
    if (syntax == nullptr) {
        return;
    }
    Linkage linkage = linkageOf(uri);
    linkageState_[uri] = linkage;
    if (linkage == Linkage::Unlinked) {
        /* Detached from every module tree: one diagnostic,
           no checker run, no services. The syntax snapshot
           stays indexed so an edit that links the file --
           here or in an importer -- is seen immediately. */
        index_.updateDynamic(syntax);
        publishUnlinked(document, syntax);
        refreshLinkage();
        return;
    }
    auto snapshot = database.checked(uri, dependenciesOf(syntax));
    index_.updateDynamic(snapshot);
    publishDiagnostics(snapshot, document->version());
    /* The signature firewall: importers are rechecked only
       when the public surface moved. An edit inside a body,
       a comment, or a private helper republishes nothing
       beyond this file. */
    if (oldSignature != 0 &&
        database.signature(uri) != oldSignature) {
        recheckDependents(uri);
    }
    /* This edit may have linked or detached another open
       file by adding or removing its only import. */
    refreshLinkage();
}

void Server::handleDidOpen(Json params) {
    Json textDocument = params.get("textDocument");
    auto uri = textDocument.get("uri").asString();
    auto text = textDocument.get("text").asString();
    auto version = textDocument.get("version").asInt();
    if (!uri.has_value() || !text.has_value()) {
        log("didOpen without uri or text");
        return;
    }
    auto document = store_.open(std::string(*uri),
                                std::string(*text),
                                version.value_or(0));
    if (document == nullptr) {
        log("document limit reached; refusing " +
            std::string(*uri));
        return;
    }
    analyzeAndPublish(document);
}

std::shared_ptr<Document> Server::applyDidChange(Json params) {
    Json textDocument = params.get("textDocument");
    auto uri = textDocument.get("uri").asString();
    auto version = textDocument.get("version").asInt();
    Json changes = params.get("contentChanges");
    if (!uri.has_value() || !changes.isArray()) {
        log("didChange without uri or contentChanges");
        return nullptr;
    }
    auto current = store_.find(std::string(*uri));
    if (current == nullptr) {
        log("didChange for a document that is not open: " +
            std::string(*uri));
        return nullptr;
    }
    /* Apply to a copy first: a hostile or out-of-sync change
       set must not leave the document half-edited. */
    Document next(current->uri(), current->text(),
                  current->version());
    for (Json change : changes.items()) {
        auto text = change.get("text").asString();
        if (!text.has_value()) {
            log("didChange entry without text");
            return nullptr;
        }
        std::optional<Range> range;
        if (change.get("range").valid()) {
            range = parseRange(change.get("range"));
            if (!range.has_value()) {
                log("didChange entry with an invalid range");
                return nullptr;
            }
        }
        if (!next.applyChange(range, *text, encoding_)) {
            log("didChange range outside the document");
            return nullptr;
        }
    }
    return store_.open(
        next.uri(), next.text(),
        version.has_value() ? *version : current->version() + 1);
}

void Server::handleDidChange(Json params) {
    auto document = applyDidChange(params);
    if (document == nullptr) {
        return;
    }
    /* Coalesce pipelined writes, clangd's dropped superseded
       updates: while the inbox already holds another
       didChange for this file, apply it to the store and
       analyze only the latest version. The first frame that
       is anything else -- a read, another file's write, a
       cancellation -- stops coalescing and is handled next,
       in arrival order. */
    for (;;) {
        std::optional<Transport::Frame> frame = tryNextFrame();
        if (!frame.has_value()) {
            break;
        }
        bool consumed = false;
        if (frame->status == Transport::Status::Message) {
            if (auto next = JsonDocument::parse(frame->body)) {
                Json root = next->root();
                auto method = root.get("method").asString();
                if (method.has_value() &&
                    *method == "textDocument/didChange" &&
                    !root.get("id").valid() &&
                    uriOf(root.get("params")) == document->uri()) {
                    if (auto applied =
                            applyDidChange(root.get("params"))) {
                        document = applied;
                    }
                    consumed = true;
                }
            }
        }
        if (!consumed) {
            pending_.push_front(std::move(*frame));
            break;
        }
    }
    analyzeAndPublish(document);
}

void Server::handleDidClose(Json params) {
    std::string uri = uriOf(params);
    if (uri.empty()) {
        return;
    }
    Database &database = index_.database();
    std::uint64_t oldSignature =
        database.hasInput(uri) ? database.signature(uri) : 0;
    store_.close(uri);
    index_.removeDynamic(uri);
    clearDiagnostics(uri);
    /* The background layer takes over again with the text on
       disk, which may differ from the last edited buffer.
       loadPath verifies the disk stamp and restores the
       disk text as the database input, so closing an
       unmodified buffer invalidates nothing and closing a
       modified one leaves no unsaved text behind. */
    bool loaded = false;
    if (auto path = uriToPath(uri)) {
        loaded = index_.loadPath(*path) != nullptr;
    }
    if (!loaded) {
        index_.removeBackground(uri);
        database.removeInput(uri);
    }
    if (oldSignature != 0 &&
        database.signature(uri) != oldSignature) {
        recheckDependents(uri);
    }
    linkageState_.erase(uri);
    refreshLinkage();
}

namespace {

bool readOptions(Json options, ServerOptions &out) {
    if (!options.isObject()) {
        return false;
    }
    if (options.get("backgroundIndex").isBool()) {
        out.backgroundIndex =
            options.get("backgroundIndex").asBool(true);
    }
    Json inlay = options.get("inlayHints");
    if (inlay.isObject()) {
        if (inlay.get("parameterNames").isBool()) {
            out.inlayParameterNames =
                inlay.get("parameterNames").asBool(true);
        }
        if (inlay.get("typeHints").isBool()) {
            out.inlayTypeHints = inlay.get("typeHints").asBool(true);
        }
    }
    return true;
}

} // namespace

void Server::handleInitialize(Json id, Json params) {
    /* Position encoding: utf-8 when the client offers it
       (byte columns, no conversion), else the LSP default
       utf-16. */
    Json encodings = params.get("capabilities")
                         .get("general")
                         .get("positionEncodings");
    for (Json encoding : encodings.items()) {
        if (encoding.asString() == "utf-8") {
            encoding_ = PositionEncoding::Utf8;
        }
    }
    features_.setEncoding(encoding_);
    readOptions(params.get("initializationOptions"), options_);
    features_.setOptions(options_);

    workspaceRoots_.clear();
    for (Json folder : params.get("workspaceFolders").items()) {
        if (auto uri = folder.get("uri").asString()) {
            if (auto path = uriToPath(*uri)) {
                workspaceRoots_.push_back(*path);
            }
        }
    }
    if (workspaceRoots_.empty()) {
        if (auto rootUri = params.get("rootUri").asString()) {
            if (auto path = uriToPath(*rootUri)) {
                workspaceRoots_.push_back(*path);
            }
        } else if (auto rootPath = params.get("rootPath").asString()) {
            workspaceRoots_.push_back(normalizePath(*rootPath));
        }
    }
    std::vector<std::string> stdRoots;
    for (const std::string &root : workspaceRoots_) {
        stdRoots.push_back(joinPath(root, "std"));
    }
    index_.setStdRoots(stdRoots);
    index_.setWorkspaceRoots(workspaceRoots_);
    if (options_.backgroundIndex) {
        index_.startBackground(workspaceRoots_);
        scanSettled_ = false;
    }
    state_ = State::Running;

    JsonBuilder json;
    JsonBuilder::Value result = json.object();
    JsonBuilder::Value caps = json.object();
    json.add(caps, "positionEncoding",
             json.string(encoding_ == PositionEncoding::Utf8
                             ? "utf-8"
                             : "utf-16"));
    {
        JsonBuilder::Value sync = json.object();
        json.add(sync, "openClose", json.boolean(true));
        json.add(sync, "change", json.integer(2));
        JsonBuilder::Value save = json.object();
        json.add(save, "includeText", json.boolean(false));
        json.add(sync, "save", save);
        json.add(caps, "textDocumentSync", sync);
    }
    json.add(caps, "hoverProvider", json.boolean(true));
    json.add(caps, "definitionProvider", json.boolean(true));
    json.add(caps, "referencesProvider", json.boolean(true));
    json.add(caps, "documentHighlightProvider",
             json.boolean(true));
    {
        JsonBuilder::Value rename = json.object();
        json.add(rename, "prepareProvider", json.boolean(true));
        json.add(caps, "renameProvider", rename);
    }
    json.add(caps, "documentSymbolProvider", json.boolean(true));
    json.add(caps, "workspaceSymbolProvider", json.boolean(true));
    {
        JsonBuilder::Value completion = json.object();
        JsonBuilder::Value triggers = json.array();
        json.push(triggers, json.string("."));
        json.push(triggers, json.string(":"));
        json.add(completion, "triggerCharacters", triggers);
        json.add(completion, "resolveProvider",
                 json.boolean(false));
        json.add(caps, "completionProvider", completion);
    }
    {
        JsonBuilder::Value signature = json.object();
        JsonBuilder::Value triggers = json.array();
        json.push(triggers, json.string("("));
        json.push(triggers, json.string(","));
        json.add(signature, "triggerCharacters", triggers);
        json.add(caps, "signatureHelpProvider", signature);
    }
    json.add(caps, "documentFormattingProvider",
             json.boolean(true));
    {
        JsonBuilder::Value onType = json.object();
        json.add(onType, "firstTriggerCharacter",
                 json.string(":"));
        JsonBuilder::Value more = json.array();
        json.push(more, json.string("D"));
        json.add(onType, "moreTriggerCharacter", more);
        json.add(caps, "documentOnTypeFormattingProvider",
                 onType);
    }
    {
        JsonBuilder::Value semantic = json.object();
        JsonBuilder::Value legend = json.object();
        JsonBuilder::Value types = json.array();
        for (const std::string &type :
             Features::semanticTokenTypes()) {
            json.push(types, json.string(type));
        }
        JsonBuilder::Value modifiers = json.array();
        for (const std::string &modifier :
             Features::semanticTokenModifiers()) {
            json.push(modifiers, json.string(modifier));
        }
        json.add(legend, "tokenTypes", types);
        json.add(legend, "tokenModifiers", modifiers);
        json.add(semantic, "legend", legend);
        json.add(semantic, "full", json.boolean(true));
        json.add(semantic, "range", json.boolean(true));
        json.add(caps, "semanticTokensProvider", semantic);
    }
    json.add(caps, "inlayHintProvider", json.boolean(true));
    {
        JsonBuilder::Value action = json.object();
        JsonBuilder::Value kinds = json.array();
        json.push(kinds, json.string("quickfix"));
        json.add(action, "codeActionKinds", kinds);
        json.add(caps, "codeActionProvider", action);
    }
    {
        JsonBuilder::Value workspace = json.object();
        JsonBuilder::Value folders = json.object();
        json.add(folders, "supported", json.boolean(true));
        json.add(folders, "changeNotifications",
                 json.boolean(true));
        json.add(workspace, "workspaceFolders", folders);
        json.add(caps, "workspace", workspace);
    }
    json.add(result, "capabilities", caps);
    JsonBuilder::Value info = json.object();
    json.add(info, "name", json.string("freya-lsp"));
    json.add(info, "version",
             json.string(FREYA_LSP_STRINGIFY(FREYA_VERSION)));
    json.add(result, "serverInfo", info);
    sendResult(id, json, result);
}

void Server::handle(Json root) {
    if (!root.isObject()) {
        sendError(Json(), -32600, "invalid request: not an object");
        return;
    }
    Json id = root.get("id");
    bool isRequest = id.valid();
    if (isRequest && !validId(id)) {
        sendError(Json(), -32600, "invalid request: bad id");
        return;
    }
    auto methodText = root.get("method").asString();
    if (!methodText.has_value()) {
        if (isRequest && (root.get("result").valid() ||
                          root.get("error").valid())) {
            return; /* a response to a server request: none sent */
        }
        if (isRequest) {
            sendError(id, -32600, "invalid request: no method");
        }
        return;
    }
    std::string method(*methodText);
    Json params = root.get("params");

    if (method == "exit") {
        exitRequested_ = true;
        return;
    }
    if (method == "$/cancelRequest") {
        std::string key = idKey(params.get("id"));
        if (!key.empty() && cancelledIds_.size() < 4096) {
            cancelledIds_.insert(key);
        }
        return;
    }
    if (state_ == State::Uninitialized) {
        if (method == "initialize" && isRequest) {
            handleInitialize(id, params);
        } else if (isRequest) {
            sendError(id, -32002, "server not initialized");
        }
        return;
    }
    if (state_ == State::Shutdown) {
        if (isRequest) {
            sendError(id, -32600, "server is shut down");
        }
        return;
    }
    if (isRequest) {
        std::string key = idKey(id);
        if (!key.empty() && cancelledIds_.erase(key) > 0) {
            sendError(id, -32800, "request cancelled");
            return;
        }
    }
    if (!scanSettled_ && index_.backgroundReady()) {
        /* The scan finishing can prove an open file detached
           (or linked) for the first time. */
        scanSettled_ = true;
        refreshLinkage();
    }
    if (isRequest && refuseUnlinked(id, method, params)) {
        return;
    }

    /* Notifications. */
    if (!isRequest) {
        if (method == "initialized" || method == "$/setTrace" ||
            method == "workspace/didChangeConfiguration") {
            if (method == "workspace/didChangeConfiguration") {
                Json settings = params.get("settings");
                if (readOptions(settings.get("freyaLsp"), options_) ||
                    readOptions(settings.get("freya"), options_)) {
                    features_.setOptions(options_);
                }
            }
            return;
        }
        if (method == "textDocument/didOpen") {
            handleDidOpen(params);
        } else if (method == "textDocument/didChange") {
            handleDidChange(params);
        } else if (method == "textDocument/didClose") {
            handleDidClose(params);
        } else if (method == "textDocument/didSave") {
            /* Diagnostics already track the buffer; saving
               changes nothing the server models. */
        } else if (method ==
                   "workspace/didChangeWorkspaceFolders") {
            Json event = params.get("event");
            for (Json folder : event.get("added").items()) {
                if (auto uri = folder.get("uri").asString()) {
                    if (auto path = uriToPath(*uri)) {
                        workspaceRoots_.push_back(*path);
                    }
                }
            }
            for (Json folder : event.get("removed").items()) {
                if (auto uri = folder.get("uri").asString()) {
                    if (auto path = uriToPath(*uri)) {
                        std::erase(workspaceRoots_, *path);
                    }
                }
            }
            index_.setWorkspaceRoots(workspaceRoots_);
            /* Roots feed std resolution and linkage; drop
               the memos that recorded the old roots. */
            index_.invalidateResolution();
            dependencyMemos_.clear();
            if (options_.backgroundIndex) {
                index_.startBackground(workspaceRoots_);
                scanSettled_ = false;
            }
            refreshLinkage();
        } else if (method == "workspace/didChangeWatchedFiles") {
            for (Json change : params.get("changes").items()) {
                auto uri = change.get("uri").asString();
                auto type = change.get("type").asInt();
                if (!uri.has_value() || !type.has_value()) {
                    continue;
                }
                if (store_.find(std::string(*uri)) != nullptr) {
                    continue; /* open buffer wins */
                }
                Database &database = index_.database();
                std::uint64_t oldSignature =
                    database.hasInput(std::string(*uri))
                        ? database.signature(std::string(*uri))
                        : 0;
                auto path = uriToPath(*uri);
                if (*type == 3) {
                    index_.removeBackground(std::string(*uri));
                    database.removeInput(std::string(*uri));
                }
                if (path.has_value()) {
                    /* The event forces a recheck: drop the
                       stamp caches for this path before
                       reloading, so an edit that preserved
                       size and modification instant is still
                       re-read and hash-checked. An event for
                       unchanged content then invalidates
                       nothing downstream, because the input
                       hash does not move. Creation and
                       deletion can also change which file an
                       import names without moving any stamp
                       a memo recorded, so resolution and the
                       dependency closures drop wholesale. */
                    index_.invalidatePath(*path);
                    std::string base = baseName(*path);
                    if (*type == 1 || *type == 3 ||
                        base == "build.frey" ||
                        base == "deps.frey" ||
                        base == "freya.lock") {
                        index_.invalidateResolution();
                        dependencyMemos_.clear();
                    }
                    if (*type != 3) {
                        index_.loadPath(*path);
                    }
                }
                if (oldSignature != 0 &&
                    database.signature(std::string(*uri)) !=
                        oldSignature) {
                    recheckDependents(std::string(*uri));
                }
            }
            /* A build.frey edit or a new entry file on disk
               can link or detach open files. */
            refreshLinkage();
        }
        return;
    }

    /* Requests. */
    if (method == "shutdown") {
        state_ = State::Shutdown;
        JsonBuilder json;
        sendResult(id, json, json.null());
        return;
    }
    if (method == "initialize") {
        sendError(id, -32600, "already initialized");
        return;
    }

    JsonBuilder json;
    auto invalidParams = [&]() {
        sendError(id, -32602, "invalid params for " + method);
    };

    if (method == "workspace/symbol") {
        auto query = params.get("query").asString();
        sendResult(id, json,
                   features_.workspaceSymbols(
                       json, query.has_value() ? std::string(*query)
                                               : std::string()));
        return;
    }

    std::string uri;
    std::size_t offset = 0;
    std::shared_ptr<const ParsedAst> snapshot;
    bool needsPosition =
        method == "textDocument/hover" ||
        method == "textDocument/definition" ||
        method == "textDocument/declaration" ||
        method == "textDocument/references" ||
        method == "textDocument/documentHighlight" ||
        method == "textDocument/prepareRename" ||
        method == "textDocument/rename" ||
        method == "textDocument/completion" ||
        method == "textDocument/signatureHelp" ||
        method == "textDocument/onTypeFormatting";
    if (needsPosition &&
        !positionParams(params, uri, offset, snapshot)) {
        /* A position in a document the server does not know
           is an empty result, not a protocol failure. */
        if (uriOf(params).empty() ||
            !parsePosition(params.get("position")).has_value()) {
            invalidParams();
        } else {
            sendResult(id, json, json.null());
        }
        return;
    }

    if (method == "textDocument/hover") {
        sendResult(id, json, features_.hover(json, snapshot, offset));
    } else if (method == "textDocument/definition" ||
               method == "textDocument/declaration") {
        sendResult(id, json,
                   features_.definition(json, snapshot, offset));
    } else if (method == "textDocument/references") {
        bool include = params.get("context")
                           .get("includeDeclaration")
                           .asBool(false);
        sendResult(id, json,
                   features_.references(json, snapshot, offset,
                                        include));
    } else if (method == "textDocument/documentHighlight") {
        sendResult(id, json, features_.documentHighlight(
                                 json, snapshot, offset));
    } else if (method == "textDocument/prepareRename") {
        JsonBuilder::Value result;
        if (auto error = features_.prepareRename(json, snapshot,
                                                 offset, result)) {
            sendError(id, -32602, *error);
        } else {
            sendResult(id, json, result);
        }
    } else if (method == "textDocument/rename") {
        auto newName = params.get("newName").asString();
        if (!newName.has_value()) {
            invalidParams();
            return;
        }
        JsonBuilder::Value result;
        if (auto error = features_.rename(
                json, snapshot, offset, std::string(*newName),
                result)) {
            sendError(id, -32602, *error);
        } else {
            sendResult(id, json, result);
        }
    } else if (method == "textDocument/completion") {
        sendResult(id, json,
                   features_.completion(json, snapshot, offset));
    } else if (method == "textDocument/signatureHelp") {
        sendResult(id, json, features_.signatureHelp(json, snapshot,
                                                     offset));
    } else if (method == "textDocument/onTypeFormatting") {
        auto character = params.get("ch").asString();
        sendResult(id, json,
                   features_.onTypeFormatting(
                       json, snapshot, offset,
                       character.has_value()
                           ? std::string(*character)
                           : std::string()));
    } else if (method == "textDocument/documentSymbol" ||
               method == "textDocument/formatting" ||
               method == "textDocument/semanticTokens/full" ||
               method == "textDocument/semanticTokens/range" ||
               method == "textDocument/inlayHint" ||
               method == "textDocument/codeAction") {
        uri = uriOf(params);
        snapshot = uri.empty() ? nullptr : snapshotFor(uri);
        if (snapshot == nullptr) {
            if (uri.empty()) {
                invalidParams();
            } else {
                sendResult(id, json, json.array());
            }
            return;
        }
        if (method == "textDocument/documentSymbol") {
            sendResult(id, json,
                       features_.documentSymbols(json, snapshot,
                                                 true));
        } else if (method == "textDocument/formatting") {
            sendResult(id, json,
                       features_.formatting(json, snapshot));
        } else if (method ==
                   "textDocument/semanticTokens/full") {
            sendResult(id, json, features_.semanticTokens(
                                     json, snapshot, std::nullopt));
        } else if (method ==
                   "textDocument/semanticTokens/range") {
            Range range;
            if (!rangeParams(params, range)) {
                invalidParams();
                return;
            }
            sendResult(id, json,
                       features_.semanticTokens(json, snapshot,
                                                range));
        } else if (method == "textDocument/inlayHint") {
            Range range;
            if (!rangeParams(params, range)) {
                invalidParams();
                return;
            }
            sendResult(id, json,
                       features_.inlayHints(json, snapshot, range));
        } else {
            Range range;
            if (!rangeParams(params, range)) {
                invalidParams();
                return;
            }
            sendResult(id, json,
                       features_.codeActions(
                           json, snapshot, range,
                           lastDiagnostics_[uri]));
        }
    } else {
        sendError(id, -32601, "method not found: " + method);
    }
}

} // namespace freya::lsp

extern "C" int freya_lsp_command(FILE *in, FILE *out, FILE *err) {
    freya::lsp::Server server(in, out, err);
    return server.run();
}
