#include "lsp/server/server.hxx"

#include <algorithm>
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
    : transport_(in, out), err_(err),
      features_(index_, encoding_, options_) {}

void Server::log(const std::string &message) {
    if (err_ != nullptr) {
        std::fprintf(err_, "freya-lsp: %s\n", message.c_str());
        std::fflush(err_);
    }
}

void Server::send(JsonBuilder &json, JsonBuilder::Value root) {
    json.setRoot(root);
    if (!transport_.write(json.serialize())) {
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

int Server::run() {
#if defined(_WIN32)
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    while (!exitRequested_) {
        Transport::Frame frame = transport_.read();
        if (frame.status == Transport::Status::EndOfStream) {
            break;
        }
        if (frame.status == Transport::Status::ProtocolError) {
            log("protocol error: " + frame.error);
            index_.stopBackground();
            return 1;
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
    return state_ == State::Shutdown ? 0 : 1;
}

std::shared_ptr<const ParsedAst> Server::snapshotFor(
    const std::string &uri) {
    if (auto snapshot = index_.findByUri(uri)) {
        return snapshot;
    }
    if (auto document = store_.find(uri)) {
        auto snapshot = ParsedAst::build(
            uri, uriToPath(uri).value_or(""), document->text(),
            document->version(), true);
        index_.updateDynamic(snapshot);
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
    const std::shared_ptr<const ParsedAst> &snapshot) {
    lastDiagnostics_[snapshot->uri()] = snapshot->diagnostics();
    JsonBuilder json;
    JsonBuilder::Value params = json.object();
    json.add(params, "uri", json.string(snapshot->uri()));
    json.add(params, "version", json.integer(snapshot->version()));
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
        if (!diagnostic.label.empty() &&
            message.find(diagnostic.label) == std::string::npos) {
            message += " (" + diagnostic.label + ")";
        }
        if (!diagnostic.help.empty() &&
            message.find(diagnostic.help) == std::string::npos) {
            message += "\nhelp: " + diagnostic.help;
        }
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

void Server::analyzeAndPublish(
    const std::shared_ptr<Document> &document) {
    auto snapshot = ParsedAst::build(
        document->uri(), uriToPath(document->uri()).value_or(""),
        document->text(), document->version(), true);
    index_.updateDynamic(snapshot);
    publishDiagnostics(snapshot);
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

void Server::handleDidChange(Json params) {
    Json textDocument = params.get("textDocument");
    auto uri = textDocument.get("uri").asString();
    auto version = textDocument.get("version").asInt();
    Json changes = params.get("contentChanges");
    if (!uri.has_value() || !changes.isArray()) {
        log("didChange without uri or contentChanges");
        return;
    }
    auto current = store_.find(std::string(*uri));
    if (current == nullptr) {
        log("didChange for a document that is not open: " +
            std::string(*uri));
        return;
    }
    /* Apply to a copy first: a hostile or out-of-sync change
       set must not leave the document half-edited. */
    Document next(current->uri(), current->text(),
                  current->version());
    for (Json change : changes.items()) {
        auto text = change.get("text").asString();
        if (!text.has_value()) {
            log("didChange entry without text");
            return;
        }
        std::optional<Range> range;
        if (change.get("range").valid()) {
            range = parseRange(change.get("range"));
            if (!range.has_value()) {
                log("didChange entry with an invalid range");
                return;
            }
        }
        if (!next.applyChange(range, *text, encoding_)) {
            log("didChange range outside the document");
            return;
        }
    }
    auto document = store_.open(
        next.uri(), next.text(),
        version.has_value() ? *version : current->version() + 1);
    if (document != nullptr) {
        analyzeAndPublish(document);
    }
}

void Server::handleDidClose(Json params) {
    std::string uri = uriOf(params);
    if (uri.empty()) {
        return;
    }
    store_.close(uri);
    index_.removeDynamic(uri);
    clearDiagnostics(uri);
    /* The background layer takes over again with the text on
       disk, which may differ from the last edited buffer. */
    if (auto path = uriToPath(uri)) {
        index_.removeBackground(uri);
        index_.loadPath(*path);
    }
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
    if (options_.backgroundIndex) {
        index_.startBackground(workspaceRoots_);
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
            if (options_.backgroundIndex) {
                index_.startBackground(workspaceRoots_);
            }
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
                if (*type == 3) {
                    index_.removeBackground(std::string(*uri));
                } else if (auto path = uriToPath(*uri)) {
                    index_.removeBackground(std::string(*uri));
                    index_.loadPath(*path);
                }
            }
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
        method == "textDocument/signatureHelp";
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
