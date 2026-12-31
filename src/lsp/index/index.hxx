#ifndef FREYA_LSP_INDEX_HXX
#define FREYA_LSP_INDEX_HXX

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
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

/* Identity of one regular file on disk at one moment:
   modification time at nanosecond resolution (100ns ticks
   on Windows, the finest the filesystem reports), size,
   and the inode and device naming it. Two stamps that
   compare equal name the same file with the same size
   last written at the same instant, so cached content
   keyed by a stamp is re-read and re-hashed only when the
   stamp moves. An edit that preserves size, inode, and
   the exact modification instant is indistinguishable by
   construction; a watched-files event for the path forces
   a recheck through invalidatePath, which is what the
   protocol provides for exactly that case. */
struct FileStamp {
    bool present = false;
    std::int64_t mtimeSeconds = 0;
    std::int64_t mtimeNanoseconds = 0;
    std::uint64_t size = 0;
    std::uint64_t inode = 0;
    std::uint64_t device = 0;
    bool operator==(const FileStamp &other) const {
        return present == other.present &&
               mtimeSeconds == other.mtimeSeconds &&
               mtimeNanoseconds == other.mtimeNanoseconds &&
               size == other.size && inode == other.inode &&
               device == other.device;
    }
};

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
    /* Every indexed file, detached included: an import
       quickfix offers declared crates nobody imports yet,
       which linkage correctly calls detached until the
       import lands. Callers must still prove a declared
       import path before offering a file. */
    std::vector<std::shared_ptr<const ParsedAst>>
    allFilesIncludingDetached() const {
        return allFilesRaw();
    }

    void setWorkspaceRoots(std::vector<std::string> roots);
    Linkage linkage(const std::string &path);

    /* Resolves a crate-qualified import path written in
       fromPath to a file on disk, following the loader:
       std::<module> against FREYA_STD or a std directory
       beside the workspace, every other crate only through
       the module tree declared in the nearest build.frey.
       Nothing resolves beside the importer or by directory
       guessing. Returns an empty string when undeclared.
       The answer is memoized by (fromPath, importPath)
       under the stamps of the files that decided it -- the
       resolved std file, or the build.frey, deps.frey, and
       freya.lock that governed a declared or dependency
       answer -- and re-probed only when a guard stamp
       moves or a watched create or delete invalidates
       resolution. */
    std::string resolveImport(const std::string &fromPath,
                              const std::string &importPath) const;
    /* The declared crate-qualified path naming filePath in
       the tree governing fromPath, or empty when no
       declaration names it. */
    std::string importPathForFile(const std::string &fromPath,
                                  const std::string &filePath) const;

    /* Snapshot for a path, analyzing it on demand when the
       background scan has not reached it. This is how
       definition jumps into a file nobody opened. The
       snapshot is cached by normalized path under the
       file's stamp: an unchanged stamp returns the cached
       snapshot for the cost of one stat, and a moved stamp
       re-reads and hash-checks through the database, so an
       edit on disk is seen without a watcher event. An
       open buffer shadows the disk, as everywhere. */
    std::shared_ptr<const ParsedAst> loadPath(
        const std::string &path);

    /* The stamp of one path right now; absent when the
       path is not a regular file. */
    FileStamp stampOf(const std::string &path) const;

    /* Drops every cached answer that read the file at
       path: its loaded snapshot, the declared tree when it
       is a build file, and import resolutions guarded by
       it. A watched-files event calls this so the event
       forces a recheck even when the stamp did not move. */
    void invalidatePath(const std::string &path);
    /* Drops every memoized import resolution and declared
       tree. A watched create or delete can change which
       file an import names without moving any stamp the
       memo recorded, so creation and deletion invalidate
       resolution wholesale; both are rare beside requests. */
    void invalidateResolution();

    /* The files whose stamps decide import resolution for
       a file at fromPath: the nearest build.frey, the
       governing deps.frey, and the governing freya.lock,
       each with its current stamp, for callers memoizing
       over a whole import closure. */
    std::vector<std::pair<std::string, FileStamp>>
    resolutionGuards(const std::string &fromPath) const;

    void setStdRoots(std::vector<std::string> roots) {
        stdRoots_ = std::move(roots);
        /* The roots are part of every std resolution. */
        invalidateResolution();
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
       One shared immutable result per build file, cached
       against the build file stamp and handed out by
       pointer, never copied per caller. */
    std::shared_ptr<const std::vector<
        std::pair<std::string, std::string>>>
    declaredModules(const std::string &forPath) const;
    /* One memoized resolution and the guard stamps that
       decided it, verified before the answer is reused. */
    struct ResolveEntry {
        std::string result;
        std::vector<std::pair<std::string, FileStamp>> guards;
    };
    /* Resolution without the memo, recording into guards
       every stamp the answer depended on. */
    std::string resolveImportUncached(
        const std::string &fromPath,
        const std::string &importPath,
        std::vector<std::pair<std::string, FileStamp>> &guards)
        const;
    Database database_;
    std::mutex linkageMutex_;
    std::vector<std::string> workspaceRoots_;
    std::shared_ptr<const std::set<std::string>>
        reachableCache_;
    std::string reachableKey_;
    Revision reachableRevision_ = 0;
    bool reachableKnown_ = false;
    mutable std::mutex declaredMutex_;
    mutable std::map<std::string,
                     std::pair<FileStamp,
                               std::shared_ptr<const std::vector<
                                   std::pair<std::string,
                                             std::string>>>>>
        declaredCache_;
    mutable std::mutex resolveMutex_;
    mutable std::map<std::pair<std::string, std::string>,
                     ResolveEntry>
        resolveCache_;
    /* Loaded snapshots by normalized path, each under the
       stamp its text was read at and the hash of that text,
       so a cache hit can prove the database input still
       holds the same text without re-hashing it. */
    struct LoadEntry {
        FileStamp stamp;
        std::uint64_t textHash = 0;
        std::shared_ptr<const ParsedAst> snapshot;
    };
    std::mutex loadMutex_;
    std::map<std::string, LoadEntry> loadCache_;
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
