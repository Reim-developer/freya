#ifndef FREYA_LSP_INDEX_HXX
#define FREYA_LSP_INDEX_HXX

#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "lsp/analysis/analysis.hxx"

namespace freya::lsp {

/* The merged symbol index, after clangd: a dynamic layer of
   open documents (always fresh, shadows everything) over a
   background layer built by scanning the workspace on a
   worker thread. Features query one merged view and never
   learn which layer answered. Background files are analyzed
   syntax-only; opening a file replaces its background entry
   with the checked snapshot. */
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
    std::vector<std::shared_ptr<const ParsedAst>> allFiles() const;

    /* Resolves an import written in fromPath to a file on
       disk, following the loader rules that matter here:
       beside the importer, directory modules, vendor
       ancestors, and std/ against FREYA_STD or a std
       directory beside the workspace. Returns an empty
       string when nothing exists. */
    std::string resolveImport(const std::string &fromPath,
                              const std::string &importPath) const;

    /* Snapshot for a path, analyzing it on demand when the
       background scan has not reached it. This is how
       definition jumps into a file nobody opened. */
    std::shared_ptr<const ParsedAst> loadPath(
        const std::string &path);

    void setStdRoots(std::vector<std::string> roots) {
        stdRoots_ = std::move(roots);
    }

private:
    void scan(std::vector<std::string> roots);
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
