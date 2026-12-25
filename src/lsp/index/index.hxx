#ifndef FREYA_LSP_INDEX_HXX
#define FREYA_LSP_INDEX_HXX

#include <atomic>
#include <cstddef>
#include <set>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "lsp/analysis/analysis.hxx"
#include "lsp/query/query.hxx"

namespace freya::lsp {

/* The merged symbol index, after clangd: a dynamic layer of
   open documents (always fresh, shadows everything) over a
   background layer built by scanning the workspace on a
   thread pool. Features query one merged view and never
   learn which layer answered. Background files are analyzed
   syntax-only through the query database, so a rescan of
   unchanged files reuses memos instead of reparsing, and
   each file is published as soon as it is indexed rather
   than when the whole scan lands. Opening a file replaces
   its background entry with the checked snapshot. The index
   owns the database: it is the one component every layer
   already reaches. */
/* Whether a file belongs to a module tree: reachable from
   a declared target entry in build.frey, or, without a
   project, from a workspace file declaring main. Unknown
   means detachment cannot be proved yet -- the background
   scan is still running, is disabled, or the build file
   does not analyze -- and services proceed. Unlinked is
   proof, and services are refused, as rust-analyzer
   refuses detached files outside every mod tree. */
enum class Linkage { Linked, Unlinked, Unknown };

class Index {
public:
    static constexpr std::size_t kMaxBackgroundFiles = 20000;
    static constexpr std::size_t kMaxBackgroundFileBytes =
        4u * 1024u * 1024u;

    Index() = default;
    ~Index();
    Index(const Index &) = delete;
    Index &operator=(const Index &) = delete;

    void updateDynamic(std::shared_ptr<const ParsedAst> snapshot);
    void removeDynamic(const std::string &uri);
    void updateBackground(std::shared_ptr<const ParsedAst> snapshot);
    void removeBackground(const std::string &uri);

    /* Starts (or restarts) the background scan of the given
       workspace roots. Safe to call again when folders
       change; the previous scan is cancelled and joined. */
    void startBackground(std::vector<std::string> roots);
    void stopBackground();
    bool backgroundReady() const { return backgroundDone_.load(); }
    std::size_t backgroundFileCount() const;

    /* Merged snapshot for one URI or path, dynamic first. */
    std::shared_ptr<const ParsedAst> findByUri(
        const std::string &uri) const;
    std::shared_ptr<const ParsedAst> findByPath(
        const std::string &path) const;
    /* Merged view with detached files removed: an unlinked
       file is not offered to references, rename, or
       workspace search either. */
    std::vector<std::shared_ptr<const ParsedAst>> allFiles();

    void setWorkspaceRoots(std::vector<std::string> roots);
    Linkage linkage(const std::string &path);

    /* Resolves a crate-qualified import path written in
       fromPath to a file on disk, following the loader:
       std::<module> against FREYA_STD or a std directory
       beside the workspace, every other crate only through
       the module tree declared in the nearest build.frey.
       Nothing resolves beside the importer or by directory
       guessing. Returns an empty string when undeclared. */
    std::string resolveImport(const std::string &fromPath,
                              const std::string &importPath) const;
    /* The declared crate-qualified path naming filePath in
       the tree governing fromPath, or empty when no
       declaration names it. */
    std::string importPathForFile(const std::string &fromPath,
                                  const std::string &filePath) const;

    /* Snapshot for a path, analyzing it on demand when the
       background scan has not reached it. This is how
       definition jumps into a file nobody opened. The file
       is re-read and hash-checked on every call, so an edit
       on disk is seen without a watcher event, while an
       unchanged file costs one read and no reparse. */
    std::shared_ptr<const ParsedAst> loadPath(
        const std::string &path);

    void setStdRoots(std::vector<std::string> roots) {
        stdRoots_ = std::move(roots);
    }

    Database &database() { return database_; }

    /* Standard library and installed package files change rarely and
       are High durability inputs; everything else is Low. */
    Durability durabilityFor(const std::string &path) const;

private:
    void scan(std::vector<std::string> roots);
    std::vector<std::shared_ptr<const ParsedAst>> allFilesRaw()
        const;
    /* Reachable module paths for the tree governing
       forPath; known=false when no tree can be proved. */
    /* Shared, never copied per caller: allFiles() asks
       linkage for every indexed file, and copying the whole
       reachable set per file made workspace search quadratic
       in project size. Nullptr with known=false when no
       tree can be proved. */
    std::shared_ptr<const std::set<std::string>> reachablePaths(
        const std::string &forPath, bool &known);
    /* Declared module tree governing forPath: crate-qualified
       path to absolute file, from the nearest build.frey.
       Cached against the build file text. */
    std::vector<std::pair<std::string, std::string>>
    declaredModules(const std::string &forPath) const;
    Database database_;
    std::mutex linkageMutex_;
    std::vector<std::string> workspaceRoots_;
    std::shared_ptr<const std::set<std::string>>
        reachableCache_;
    std::string reachableKey_;
    Revision reachableRevision_ = 0;
    bool reachableKnown_ = false;
    mutable std::mutex declaredMutex_;
    mutable std::string declaredKey_;
    mutable std::vector<std::pair<std::string, std::string>>
        declaredCache_;
    mutable std::mutex mutex_;
    std::vector<std::shared_ptr<const ParsedAst>> dynamic_;
    std::vector<std::shared_ptr<const ParsedAst>> background_;
    std::vector<std::string> stdRoots_;
    std::thread worker_;
    std::atomic<bool> cancelled_{false};
    std::atomic<bool> backgroundDone_{false};
};

} // namespace freya::lsp

#endif
