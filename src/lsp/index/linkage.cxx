#include "lsp/index/index.hxx"

#include <algorithm>
#include <filesystem>
#include <set>
#include <system_error>
#include <utility>

#include "freya/build_file.h"
#include "lsp/core/uri.hxx"

namespace freya::lsp {
namespace {

bool exists(const std::string &path) {
    std::error_code error;
    return std::filesystem::is_regular_file(path, error);
}

bool underRoot(const std::string &path, const std::string &root) {
    std::string base = normalizePath(root);
    return path == base || path.starts_with(base + "/");
}

bool hasMain(const ParsedAst &snapshot) {
    for (const Symbol &symbol : snapshot.file().symbols) {
        if (symbol.name == "main" &&
            symbol.kind == SymbolKind::Function &&
            symbol.container.empty() && symbol.scopeOffset == 0) {
            return true;
        }
    }
    return false;
}

/* Nearest ancestor directory holding a build.frey, or empty.
   The declared graph in that file is the module tree's
   definition: target entries are roots, everything they
   transitively import is in the tree, and a workspace file
   outside it is detached, exactly as a Rust file outside
   every crate's mod tree is. */
std::string projectRootFor(const std::string &path) {
    std::string dir = parentPath(path);
    for (int depth = 0; depth < 64; depth++) {
        if (exists(joinPath(dir, "build.frey"))) {
            return dir;
        }
        std::string parent = parentPath(dir);
        if (parent == dir || parent.empty()) {
            return "";
        }
        dir = parent;
    }
    return "";
}

} // namespace

void Index::setWorkspaceRoots(std::vector<std::string> roots) {
    std::lock_guard<std::mutex> lock(linkageMutex_);
    workspaceRoots_.clear();
    for (const std::string &root : roots) {
        workspaceRoots_.push_back(normalizePath(root));
    }
    reachableRevision_ = 0;
}

std::vector<std::shared_ptr<const ParsedAst>> Index::allFilesRaw()
    const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::shared_ptr<const ParsedAst>> result = dynamic_;
    for (const auto &entry : background_) {
        bool shadowed = false;
        for (const auto &open : dynamic_) {
            if (open->uri() == entry->uri() ||
                (!open->path().empty() &&
                 normalizePath(open->path()) ==
                     normalizePath(entry->path()))) {
                shadowed = true;
                break;
            }
        }
        if (!shadowed) {
            result.push_back(entry);
        }
    }
    std::sort(result.begin(), result.end(),
              [](const auto &left, const auto &right) {
                  return left->uri() < right->uri();
              });
    return result;
}

std::vector<std::shared_ptr<const ParsedAst>> Index::allFiles() {
    /* Detached files are refused services, including being
       offered to other files' references, rename, and
       workspace search. Unknown linkage (scan still running,
       no project) keeps the file: refusal needs proof. */
    std::vector<std::shared_ptr<const ParsedAst>> result;
    for (const auto &file : allFilesRaw()) {
        if (!file->path().empty() &&
            linkage(file->path()) == Linkage::Unlinked) {
            continue;
        }
        result.push_back(file);
    }
    return result;
}

std::shared_ptr<const std::set<std::string>>
Index::reachablePaths(const std::string &forPath, bool &known) {
    known = false;
    std::string projectRoot = projectRootFor(forPath);
    std::string key;
    std::vector<std::string> roots;
    /* The cache check runs before any build-file analysis:
       it used to run after freya_analyze_build_file, so
       every linkage query -- one per indexed file in
       allFiles() -- re-analyzed the whole declared graph
       and then threw the result away on a cache hit. The
       key carries the build file stamp, so an external
       edit misses and re-analyzes for the cost of one stat
       instead of a full read and hash. The revision in the
       key is the linkage revision, not the database
       revision: it advances only when a file's imports or
       main declaration moves, an input appears or leaves,
       or resolution is invalidated wholesale, so a body
       edit keeps the reachable set cached instead of
       re-walking the import graph on every keystroke. The
       set is trusted only while every input's imports are
       known; an unsettled input forces the walk, which
       builds the syntax that settles it. */
    auto cached = [&]() -> std::shared_ptr<
        const std::set<std::string>> {
        Revision revision = database_.linkageRevision();
        std::lock_guard<std::mutex> lock(linkageMutex_);
        if (reachableKnown_ && reachableKey_ == key &&
            reachableRevision_ == revision &&
            database_.linkageSettled()) {
            known = true;
            return reachableCache_;
        }
        return nullptr;
    };
    if (!projectRoot.empty()) {
        std::string buildFile = joinPath(projectRoot, "build.frey");
        FileStamp stamp = stampOf(buildFile);
        key = "project:" + projectRoot + ":" +
              std::to_string(stamp.mtimeSeconds) + "." +
              std::to_string(stamp.mtimeNanoseconds) + ":" +
              std::to_string(stamp.size) + ":" +
              std::to_string(stamp.inode) + ":" +
              std::to_string(stamp.device);
        if (auto hit = cached()) {
            return hit;
        }
        FreyaArena *arena = freya_arena_new();
        FreyaDiagList diags;
        freya_diag_init(&diags);
        FreyaDeclaredGraph graph;
        int status = freya_analyze_build_file(
            arena, buildFile.c_str(), &graph, &diags);
        if (status != 0) {
            /* A broken build file is its own diagnostic; it
               does not detach every file in the project. */
            freya_declared_graph_free(&graph);
            freya_arena_free(arena);
            return nullptr;
        }
        for (std::size_t i = 0; i < graph.target_count; i++) {
            const FreyaDeclaredTarget &target = graph.targets[i];
            if (target.entry != nullptr) {
                roots.push_back(
                    joinPath(projectRoot, target.entry));
            }
        }
        /* With no test target to root the tree, every
           declared module file is a linkage root, so a
           crate-only project still links. When targets
           exist, their entries root the tree and an
           unimported declared module stays detached. */
        for (std::size_t i = 0;
             graph.target_count == 0 &&
             i < graph.modules.count;
             i++) {
            /* "EXPORT\t<path>\t<file>...", "PUBLIC\t<path>\t<file>...", or
               "mod\t<path>\t<file>...". */
            std::string entry = graph.modules.items[i];
            std::size_t first = entry.find('\t');
            std::size_t second =
                first == std::string::npos
                    ? std::string::npos
                    : entry.find('\t', first + 1);
            if (second == std::string::npos) {
                continue;
            }
            std::size_t at = second + 1;
            while (at < entry.size()) {
                std::size_t tab = entry.find('\t', at);
                std::string file = entry.substr(
                    at, tab == std::string::npos
                            ? std::string::npos
                            : tab - at);
                if (!file.empty()) {
                    roots.push_back(
                        joinPath(projectRoot, file));
                }
                if (tab == std::string::npos) {
                    break;
                }
                at = tab + 1;
            }
        }
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        known = true;
    } else {
        bool inWorkspace = false;
        {
            std::lock_guard<std::mutex> lock(linkageMutex_);
            for (const std::string &root : workspaceRoots_) {
                if (underRoot(forPath, root)) {
                    inWorkspace = true;
                    key += root + ";";
                }
            }
        }
        if (!inWorkspace || !backgroundReady()) {
            /* No declared tree, and the scan that would prove
               detachment has not finished (or is disabled):
               linkage is unknown and services proceed. */
            return nullptr;
        }
        key = "workspace:" + key;
        if (auto hit = cached()) {
            return hit;
        }
        for (const auto &file : allFilesRaw()) {
            if (!file->path().empty() && hasMain(*file)) {
                roots.push_back(normalizePath(file->path()));
            }
        }
        known = true;
    }
    std::set<std::string> reachable;
    std::vector<std::string> frontier;
    auto addRoot = [&](const std::string &path) {
        std::string normalized = normalizePath(path);
        std::vector<std::string> files = {normalized};
        /* Every file of a multi-file module is part of the
           tree when any one of them is: an import resolves
           to the first file, and its sibling files are the
           same module. */
        std::string modulePath;
        /* One declaredModules call for the shared tree. */
        auto declared = declaredModules(normalized);
        for (const auto &entry : *declared) {
            if (entry.second == normalized) {
                modulePath = entry.first;
                break;
            }
        }
        if (!modulePath.empty()) {
            for (const auto &entry : *declared) {
                if (entry.first == modulePath) {
                    files.push_back(entry.second);
                }
            }
        }
        for (const std::string &file : files) {
            if (reachable.insert(file).second) {
                frontier.push_back(file);
            }
            /* A typed companion is part of its module. */
            if (pathHasSuffix(file, ".frey") &&
                !pathHasSuffix(file, ".typed.frey")) {
                std::string companion =
                    file.substr(0, file.size() - 5) +
                    ".typed.frey";
                reachable.insert(companion);
            }
        }
    };
    for (const std::string &root : roots) {
        addRoot(root);
    }
    while (!frontier.empty()) {
        std::string current = frontier.back();
        frontier.pop_back();
        /* The database input is the latest text of an open
           buffer; the dynamic snapshot lags it until the
           edit that changed it finishes publishing, and
           linkage must already see the new imports. */
        std::shared_ptr<const ParsedAst> snapshot;
        std::string uri = pathToUri(current);
        if (database_.hasInput(uri)) {
            snapshot = database_.syntax(uri);
        }
        if (snapshot == nullptr) {
            snapshot = loadPath(current);
        }
        if (snapshot == nullptr) {
            if (auto found = findByPath(current)) {
                snapshot = found;
            } else {
                continue;
            }
        }
        for (const Import &import : snapshot->file().imports) {
            std::string target =
                resolveImport(current, import.path);
            if (!target.empty()) {
                addRoot(target);
            }
            target = resolveImport(
                current, import.path + "::" + import.itemName);
            if (!target.empty()) {
                addRoot(target);
            }
        }
    }
    auto shared =
        std::make_shared<const std::set<std::string>>(
            std::move(reachable));
    {
        std::lock_guard<std::mutex> lock(linkageMutex_);
        reachableCache_ = shared;
        reachableKey_ = key;
        reachableKnown_ = true;
        /* Loading may have advanced the linkage revision;
           cache against the settled one. */
        reachableRevision_ = database_.linkageRevision();
    }
    return shared;
}

Linkage Index::linkage(const std::string &path) {
    if (path.empty() || !pathHasSuffix(path, ".frey")) {
        return Linkage::Linked;
    }
    std::string normalized = normalizePath(path);
    if (baseName(normalized) == "build.frey" ||
        durabilityFor(normalized) == Durability::High) {
        /* The build file defines the tree; standard library
           and installed package modules belong to theirs. */
        return Linkage::Linked;
    }
    /* Without a declared project, a file declaring main is
       its own tree root, including an unsaved buffer the
       index has not published yet. Inside a project only
       target entries are roots: a stray main does not link
       a file the graph never declared. */
    std::string uri = pathToUri(normalized);
    if (projectRootFor(normalized).empty() &&
        database_.hasInput(uri)) {
        if (auto syntax = database_.syntax(uri)) {
            if (hasMain(*syntax)) {
                return Linkage::Linked;
            }
        }
    }
    bool known = false;
    std::shared_ptr<const std::set<std::string>> reachable =
        reachablePaths(normalized, known);
    if (!known || reachable == nullptr) {
        return Linkage::Unknown;
    }
    return reachable->count(normalized) > 0 ? Linkage::Linked
                                            : Linkage::Unlinked;
}

} // namespace freya::lsp
