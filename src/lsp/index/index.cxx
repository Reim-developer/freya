#include "lsp/index/index.hxx"
#include "lsp/core/text.hxx"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <utility>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif
#if defined(__linux__)
#include <limits.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#elif defined(__FreeBSD__)
#include <sys/sysctl.h>
#include <sys/types.h>
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "freya/build_file.h"
#include "freya/package_store.h"
#include "lsp/core/uri.hxx"

namespace freya::lsp {
namespace {

bool readFile(const std::string &path, std::string &text,
              std::size_t limit) {
    std::error_code error;
    std::uintmax_t size = std::filesystem::file_size(path, error);
    if (error || size > limit) {
        return false;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return false;
    }
    text.assign(std::istreambuf_iterator<char>(input),
                std::istreambuf_iterator<char>());
    return input.good() || input.eof();
}

bool skippedDirectory(const std::string &name) {
    return name == ".git" || name == ".cache" ||
           name == "node_modules" || name == "target" ||
           name.starts_with("bazel-") || name == ".bazel" ||
           name.starts_with("freya-regression-");
}

std::string executableDir() {
#if defined(__linux__)
    char buffer[PATH_MAX];
    ssize_t length = readlink("/proc/self/exe", buffer,
                              sizeof buffer - 1);
    if (length > 0) {
        buffer[length] = '\0';
        return parentPath(buffer);
    }
#elif defined(__APPLE__)
    char buffer[4096];
    std::uint32_t size = sizeof buffer;
    if (_NSGetExecutablePath(buffer, &size) == 0) {
        return parentPath(buffer);
    }
#elif defined(_WIN32)
    char buffer[MAX_PATH];
    DWORD length = GetModuleFileNameA(nullptr, buffer, MAX_PATH);
    if (length > 0 && length < MAX_PATH) {
        return parentPath(buffer);
    }
#elif defined(__FreeBSD__)
    char buffer[4096];
    std::size_t size = sizeof buffer;
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1};
    if (sysctl(mib, 4, buffer, &size, nullptr, 0) == 0 &&
        size > 0 && size <= sizeof buffer) {
        buffer[sizeof buffer - 1] = '\0';
        return parentPath(buffer);
    }
#endif
    return "";
}

bool exists(const std::string &path) {
    std::error_code error;
    return std::filesystem::is_regular_file(path, error);
}

std::string projectRootFor(const std::string &path) {
    if (path.empty()) {
        return "";
    }
    std::string dir = parentPath(path);
    for (int depth = 0; depth < 64 && !dir.empty(); depth++) {
        if (exists(joinPath(dir, "build.frey"))) {
            return dir;
        }
        std::string parent = parentPath(dir);
        if (parent == dir) {
            break;
        }
        dir = parent;
    }
    return "";
}


/* Literal string arguments of one call in a declaration
   file, starting just after its opening parenthesis:
   the first two string literals before the closing
   parenthesis at the same nesting. Declaration files
   (build.frey trees, deps.frey manifests) are read
   literally by the loader, and the index mirrors that
   reading for navigation; analysis validates the same
   declarations in the sandbox. */
bool literalCallArgs(const std::string &text, std::size_t at,
                     std::string &first, std::string &second) {
    int depth = 1;
    int found = 0;
    while (at < text.size() && depth > 0) {
        char c = text[at];
        if (c == '"') {
            std::string value;
            at++;
            while (at < text.size() && text[at] != '"') {
                if (text[at] == '\\' && at + 1 < text.size()) {
                    at++;
                }
                value += text[at++];
            }
            if (at >= text.size()) {
                return false;
            }
            at++;
            if (found == 0) {
                first = value;
            } else if (found == 1) {
                second = value;
            }
            found++;
            continue;
        }
        if (c == '(') depth++;
        if (c == ')') depth--;
        at++;
    }
    return found >= 2;
}

/* Finds a literal declaration call `.<method>("a", "b")`
   whose first argument equals name, returning the second
   argument and the method that matched. */
bool findLiteralDecl(const std::string &text,
                     const std::vector<std::string> &methods,
                     const std::string &name,
                     std::string &methodOut,
                     std::string &valueOut) {
    for (const std::string &method : methods) {
        std::string needle = "." + method + "(";
        std::size_t at = 0;
        while ((at = text.find(needle, at)) !=
               std::string::npos) {
            std::string first;
            std::string second;
            if (literalCallArgs(text, at + needle.size(), first,
                                second) &&
                first == name) {
                methodOut = method;
                valueOut = second;
                return true;
            }
            at += needle.size();
        }
    }
    return false;
}

/* Nearest ancestor directory of path holding fileName,
   stopping after the first directory holding build.frey
   (a package or project root declares its own manifest;
   declarations do not inherit past it). Empty when none. */
std::string governingDirFor(const std::string &path,
                            const std::string &fileName) {
    std::string dir = parentPath(path);
    for (int depth = 0; depth < 64 && !dir.empty(); depth++) {
        if (exists(joinPath(dir, fileName))) {
            return dir;
        }
        if (exists(joinPath(dir, "build.frey"))) {
            return "";
        }
        std::string parent = parentPath(dir);
        if (parent == dir) {
            break;
        }
        dir = parent;
    }
    return "";
}

/* Records path and its current stamp as a resolution
   guard, once per path. The stamp is taken before the
   answer it guards is computed wherever the caller can
   arrange it, so a file changing mid-resolution moves
   the stamp the next verification sees and the answer is
   recomputed instead of trusted. */
void addGuard(
    std::vector<std::pair<std::string, FileStamp>> &guards,
    const std::string &path, const FileStamp &stamp) {
    for (const auto &guard : guards) {
        if (guard.first == path) {
            return;
        }
    }
    guards.emplace_back(path, stamp);
}

} // namespace

Index::~Index() { stopBackground(); }

FileStamp Index::stampOf(const std::string &path) const {
    FileStamp stamp;
#if defined(_WIN32)
    /* The handle form reports the file index -- the inode
       -- beside size and the write time; the attribute
       form alone cannot name the file. Share everything:
       an editor holding the file open must not make it
       look absent. A path that cannot be opened stamps
       absent, which only ever costs a re-read. */
    HANDLE handle = CreateFileA(
        path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS,
        nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return stamp;
    }
    BY_HANDLE_FILE_INFORMATION info;
    BOOL ok = GetFileInformationByHandle(handle, &info);
    CloseHandle(handle);
    if (!ok ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) !=
            0) {
        return stamp;
    }
    ULARGE_INTEGER ticks;
    ticks.LowPart = info.ftLastWriteTime.dwLowDateTime;
    ticks.HighPart = info.ftLastWriteTime.dwHighDateTime;
    /* FILETIME counts 100ns ticks from 1601; split into
       the same seconds and nanoseconds POSIX reports. */
    std::uint64_t unixTicks =
        ticks.QuadPart >= 116444736000000000ull
            ? ticks.QuadPart - 116444736000000000ull
            : 0;
    stamp.present = true;
    stamp.mtimeSeconds =
        static_cast<std::int64_t>(unixTicks / 10000000ull);
    stamp.mtimeNanoseconds = static_cast<std::int64_t>(
        (unixTicks % 10000000ull) * 100ull);
    stamp.size =
        (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) |
        info.nFileSizeLow;
    stamp.inode =
        (static_cast<std::uint64_t>(info.nFileIndexHigh) << 32) |
        info.nFileIndexLow;
    stamp.device = info.dwVolumeSerialNumber;
#else
    struct stat info;
    if (::stat(path.c_str(), &info) != 0 ||
        !S_ISREG(info.st_mode)) {
        return stamp;
    }
    stamp.present = true;
#if defined(__APPLE__)
    stamp.mtimeSeconds = info.st_mtimespec.tv_sec;
    stamp.mtimeNanoseconds = info.st_mtimespec.tv_nsec;
#else
    stamp.mtimeSeconds = info.st_mtim.tv_sec;
    stamp.mtimeNanoseconds = info.st_mtim.tv_nsec;
#endif
    stamp.size = static_cast<std::uint64_t>(info.st_size);
    stamp.inode = static_cast<std::uint64_t>(info.st_ino);
    stamp.device = static_cast<std::uint64_t>(info.st_dev);
#endif
    return stamp;
}

void Index::invalidatePath(const std::string &path) {
    std::string normalized = normalizePath(path);
    {
        std::lock_guard<std::mutex> lock(loadMutex_);
        loadCache_.erase(normalized);
    }
    {
        std::lock_guard<std::mutex> lock(declaredMutex_);
        declaredCache_.erase(normalized);
    }
    std::lock_guard<std::mutex> lock(resolveMutex_);
    std::erase_if(resolveCache_, [&](const auto &entry) {
        if (normalizePath(entry.second.result) == normalized) {
            return true;
        }
        for (const auto &guard : entry.second.guards) {
            if (normalizePath(guard.first) == normalized) {
                return true;
            }
        }
        return false;
    });
}

void Index::invalidateResolution() {
    {
        std::lock_guard<std::mutex> lock(declaredMutex_);
        declaredCache_.clear();
    }
    std::lock_guard<std::mutex> lock(resolveMutex_);
    resolveCache_.clear();
    /* Resolution answers feed the reachable set, so a
       wholesale resolution invalidation -- a created or
       deleted file, a build or manifest edit, new roots --
       advances the linkage revision with them. */
    database_.invalidateLinkage();
}

std::vector<std::pair<std::string, FileStamp>>
Index::resolutionGuards(const std::string &fromPath) const {
    std::vector<std::pair<std::string, FileStamp>> guards;
    std::string root = projectRootFor(fromPath);
    if (!root.empty()) {
        std::string buildFile = joinPath(root, "build.frey");
        addGuard(guards, buildFile, stampOf(buildFile));
    }
    std::string depsDir = governingDirFor(fromPath, "deps.frey");
    if (!depsDir.empty()) {
        std::string depsFile = joinPath(depsDir, "deps.frey");
        addGuard(guards, depsFile, stampOf(depsFile));
    }
    std::string lockDir = governingDirFor(fromPath, "freya.lock");
    if (lockDir.empty() && !depsDir.empty() &&
        exists(joinPath(depsDir, "freya.lock"))) {
        lockDir = depsDir;
    }
    if (!lockDir.empty()) {
        std::string lockFile = joinPath(lockDir, "freya.lock");
        addGuard(guards, lockFile, stampOf(lockFile));
    }
    return guards;
}

void Index::updateDynamic(std::shared_ptr<const ParsedAst> snapshot) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto &entry : dynamic_) {
        if (entry->uri() == snapshot->uri()) {
            entry = std::move(snapshot);
            return;
        }
    }
    dynamic_.push_back(std::move(snapshot));
}

void Index::removeDynamic(const std::string &uri) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::erase_if(dynamic_, [&uri](const auto &entry) {
        return entry->uri() == uri;
    });
}

void Index::updateBackground(
    std::shared_ptr<const ParsedAst> snapshot) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto &entry : background_) {
        if (entry->uri() == snapshot->uri()) {
            entry = std::move(snapshot);
            return;
        }
    }
    background_.push_back(std::move(snapshot));
}

void Index::removeBackground(const std::string &uri) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::erase_if(background_, [&uri](const auto &entry) {
        return entry->uri() == uri;
    });
}

void Index::startBackground(std::vector<std::string> roots) {
    stopBackground();
    cancelled_.store(false);
    backgroundDone_.store(false);
    if (roots.empty()) {
        backgroundDone_.store(true);
        return;
    }
    try {
        worker_ = std::thread([this, roots = std::move(roots)]() {
            scan(roots);
        });
    } catch (...) {
        /* No thread, no background index: features still work
           from open documents and on-demand loading. */
        backgroundDone_.store(true);
    }
}

void Index::stopBackground() {
    cancelled_.store(true);
    if (worker_.joinable()) {
        worker_.join();
    }
}

std::size_t Index::backgroundFileCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return background_.size();
}

Durability Index::durabilityFor(const std::string &path) const {
    std::string normalized = normalizePath(path);
    for (const std::string &root : stdRoots_) {
        std::string base = normalizePath(root);
        if (normalized == base ||
            normalized.starts_with(base + "/")) {
            return Durability::High;
        }
    }
    {
        char store[2048];
        if (freya_package_store_root(store, sizeof store)) {
            std::string base = normalizePath(store);
            if (normalized == base ||
                normalized.starts_with(base + "/")) {
                /* Installed store entries are read-only. */
                return Durability::High;
            }
        }
    }
    if (normalized.find("/std/") != std::string::npos) {
        return Durability::High;
    }
    return Durability::Low;
}

void Index::scan(std::vector<std::string> roots) {
    /* Collect first, then index on a bounded pool the way
       clangd's BackgroundIndex does: walking is serial and
       cheap, parsing is the parallel part. Each file is
       published into the background layer as soon as it is
       indexed, so workspace features gain coverage during
       the scan instead of after it. */
    std::vector<std::string> paths;
    for (const std::string &root : roots) {
        if (cancelled_.load()) {
            break;
        }
        std::error_code error;
        if (std::filesystem::is_regular_file(root, error)) {
            if (pathHasSuffix(root, ".frey")) {
                paths.push_back(normalizePath(root));
            }
            continue;
        }
        std::filesystem::recursive_directory_iterator it(
            root, std::filesystem::directory_options::
                      skip_permission_denied,
            error);
        if (error) {
            continue;
        }
        for (const auto &entry : it) {
            if (cancelled_.load() ||
                paths.size() >= kMaxBackgroundFiles) {
                break;
            }
            std::error_code entryError;
            if (entry.is_directory(entryError)) {
                if (skippedDirectory(
                        entry.path().filename().string())) {
                    it.disable_recursion_pending();
                }
                continue;
            }
            if (!entry.is_regular_file(entryError)) {
                continue;
            }
            std::string path = entry.path().string();
            if (pathHasSuffix(path, ".frey")) {
                paths.push_back(normalizePath(path));
            }
        }
    }
    std::sort(paths.begin(), paths.end());
    paths.erase(std::unique(paths.begin(), paths.end()),
                paths.end());
    if (paths.size() > kMaxBackgroundFiles) {
        paths.resize(kMaxBackgroundFiles);
    }
    std::atomic<std::size_t> next{0};
    auto work = [this, &paths, &next]() {
        for (;;) {
            if (cancelled_.load()) {
                return;
            }
            std::size_t at = next.fetch_add(1);
            if (at >= paths.size()) {
                return;
            }
            const std::string &path = paths[at];
            FileStamp stamp = stampOf(path);
            std::string text;
            if (!readFile(path, text, kMaxBackgroundFileBytes)) {
                continue;
            }
            std::uint64_t textHash = Database::hashText(text);
            std::string uri = pathToUri(path);
            {
                /* An open buffer owns its input; the scan must
                   never overwrite unsaved text with disk text. */
                std::lock_guard<std::mutex> lock(mutex_);
                bool open = std::any_of(
                    dynamic_.begin(), dynamic_.end(),
                    [&uri](const auto &entry) {
                        return entry->uri() == uri;
                    });
                if (open) {
                    continue;
                }
            }
            database_.setInput(uri, path, std::move(text), 0,
                               durabilityFor(path));
            if (auto snapshot = database_.syntax(uri)) {
                updateBackground(snapshot);
                /* Seed the stamp cache with the text just
                   read, so the first request after the scan
                   verifies stamps instead of re-reading the
                   workspace the scan already read. */
                if (stamp.present && stampOf(path) == stamp) {
                    std::lock_guard<std::mutex> lock(loadMutex_);
                    loadCache_[path] = {stamp, textHash,
                                        snapshot};
                }
            }
        }
    };
    unsigned hardware = std::thread::hardware_concurrency();
    std::size_t workers = std::clamp<std::size_t>(
        hardware == 0 ? 2 : hardware, 1, 8);
    workers = std::min(workers, std::max<std::size_t>(paths.size(), 1));
    std::vector<std::thread> pool;
    try {
        for (std::size_t i = 1; i < workers; i++) {
            pool.emplace_back(work);
        }
    } catch (...) {
        /* Fewer workers than planned is fine; the scan still
           completes on the threads that started. */
    }
    work();
    for (std::thread &thread : pool) {
        thread.join();
    }
    if (!cancelled_.load()) {
        /* Prune background entries under the scanned roots
           that no longer exist on disk. Entries outside the
           roots (standard library files loaded on demand)
           are not the scan's to remove. */
        std::vector<std::string> keep;
        keep.reserve(paths.size());
        for (const std::string &path : paths) {
            keep.push_back(pathToUri(path));
        }
        std::sort(keep.begin(), keep.end());
        std::lock_guard<std::mutex> lock(mutex_);
        std::erase_if(background_, [&](const auto &entry) {
            if (std::binary_search(keep.begin(), keep.end(),
                                   entry->uri())) {
                return false;
            }
            for (const std::string &root : roots) {
                std::string base = normalizePath(root);
                if (entry->path() == base ||
                    entry->path().starts_with(base + "/")) {
                    return true;
                }
            }
            return false;
        });
    }
    backgroundDone_.store(true);
}

std::shared_ptr<const ParsedAst> Index::findByUri(
    const std::string &uri) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto &entry : dynamic_) {
        if (entry->uri() == uri) {
            return entry;
        }
    }
    for (const auto &entry : background_) {
        if (entry->uri() == uri) {
            return entry;
        }
    }
    return nullptr;
}

std::shared_ptr<const ParsedAst> Index::findByPath(
    const std::string &path) const {
    std::string normalized = normalizePath(path);
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto &entry : dynamic_) {
        if (!entry->path().empty() &&
            normalizePath(entry->path()) == normalized) {
            return entry;
        }
    }
    for (const auto &entry : background_) {
        if (normalizePath(entry->path()) == normalized) {
            return entry;
        }
    }
    return nullptr;
}

std::shared_ptr<const std::vector<
    std::pair<std::string, std::string>>>
Index::declaredModules(const std::string &forPath) const {
    static const auto kEmpty = std::make_shared<
        const std::vector<std::pair<std::string, std::string>>>();
    std::string root = projectRootFor(forPath);
    if (root.empty()) {
        return kEmpty;
    }
    std::string buildFile = joinPath(root, "build.frey");
    /* Stamp before reading: a build file edited during the
       analysis then carries a stamp the next call sees as
       moved, never a fresh stamp over a stale tree. The
       analysis is a pure function of the build file text,
       so an unmoved stamp is the same tree. */
    FileStamp stamp = stampOf(buildFile);
    if (!stamp.present) {
        return kEmpty;
    }
    {
        std::lock_guard<std::mutex> lock(declaredMutex_);
        auto found = declaredCache_.find(buildFile);
        if (found != declaredCache_.end() &&
            found->second.first == stamp) {
            return found->second.second;
        }
    }
    std::string text;
    if (!readFile(buildFile, text, kMaxBackgroundFileBytes)) {
        return kEmpty;
    }
    std::vector<std::pair<std::string, std::string>> result;
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    freya_diag_init(&diags);
    FreyaDeclaredGraph graph;
    int status = freya_analyze_build_file(
        arena, buildFile.c_str(), &graph, &diags);
    if (status == 0) {
        for (std::size_t i = 0; i < graph.modules.count; i++) {
            /* "EXPORT\t<path>\t<file>...", "PUBLIC\t<path>\t<file>...", or
               "mod\t<path>\t<file>...": one pair per file
               of the module, so every file of a multi-file
               module is linked and names its module. The
               first pair is the file an import resolves
               to. */
            std::string entry = graph.modules.items[i];
            std::size_t first = entry.find('\t');
            std::size_t second =
                first == std::string::npos
                    ? std::string::npos
                    : entry.find('\t', first + 1);
            if (second == std::string::npos) {
                continue;
            }
            std::string path =
                entry.substr(first + 1, second - first - 1);
            std::size_t at = second + 1;
            while (at < entry.size()) {
                std::size_t tab = entry.find('\t', at);
                std::string file = entry.substr(
                    at, tab == std::string::npos
                            ? std::string::npos
                            : tab - at);
                if (!file.empty()) {
                    result.emplace_back(
                        path,
                        normalizePath(joinPath(root, file)));
                }
                if (tab == std::string::npos) {
                    break;
                }
                at = tab + 1;
            }
        }
    }
    freya_declared_graph_free(&graph);
    freya_arena_free(arena);
    auto shared = std::make_shared<
        const std::vector<std::pair<std::string, std::string>>>(
        std::move(result));
    if (stampOf(buildFile) == stamp) {
        std::lock_guard<std::mutex> lock(declaredMutex_);
        declaredCache_[buildFile] = {stamp, shared};
    }
    return shared;
}

std::string Index::resolveImport(const std::string &fromPath,
                                 const std::string &importPath)
    const {
    std::pair<std::string, std::string> key{fromPath, importPath};
    {
        std::lock_guard<std::mutex> lock(resolveMutex_);
        auto found = resolveCache_.find(key);
        if (found != resolveCache_.end()) {
            bool fresh = true;
            for (const auto &guard : found->second.guards) {
                if (!(stampOf(guard.first) == guard.second)) {
                    fresh = false;
                    break;
                }
            }
            if (fresh) {
                return found->second.result;
            }
            resolveCache_.erase(found);
        }
    }
    std::vector<std::pair<std::string, FileStamp>> guards;
    std::string result =
        resolveImportUncached(fromPath, importPath, guards);
    std::lock_guard<std::mutex> lock(resolveMutex_);
    resolveCache_[key] = {result, std::move(guards)};
    return result;
}

std::string Index::resolveImportUncached(
    const std::string &fromPath, const std::string &importPath,
    std::vector<std::pair<std::string, FileStamp>> &guards)
    const {
    if (importPath.starts_with("std::")) {
        std::string leaf = importPath.substr(5);
        std::size_t at = 0;
        while ((at = leaf.find("::", at)) != std::string::npos) {
            leaf.replace(at, 2, "/");
            at++;
        }
        if (leaf.empty() || leaf.starts_with("/") ||
            leaf.ends_with("/") ||
            leaf.find("..") != std::string::npos) {
            return "";
        }
        const char *env = std::getenv("FREYA_STD");
        const bool explicitStd =
            env != nullptr && *env != '\0';
        std::vector<std::string> roots;
        if (explicitStd) {
            /* Explicit override: the only root, exactly
               as the loader resolves it. Indexing the
               installed library behind an invalid
               FREYA_STD would offer symbols from a tree
               the checker refuses to load. */
            roots.push_back(env);
        } else {
            roots = stdRoots_;
            roots.push_back("std");
            std::string exeDir = executableDir();
            if (!exeDir.empty()) {
                /* The executable directory and its
                   ancestors, each probed for std/ then
                   share/freya/std/: the MSI layout (exe
                   in the install folder, share/freya/std
                   beside it), the archive layout (bin/
                   below share/), and a source checkout.
                   Mirrors the loader std search. */
                std::string ancestor = exeDir;
                for (int level = 0;
                     level < 4 && !ancestor.empty();
                     level++) {
                    roots.push_back(
                        joinPath(ancestor, "std"));
                    roots.push_back(joinPath(
                        ancestor, "share/freya/std"));
                    std::string parent =
                        parentPath(ancestor);
                    if (parent == ancestor) {
                        break;
                    }
                    ancestor = parent;
                }
                /* Bazel runfiles layout:
                   <bin>.runfiles/_main/std beside the
                   binary's runfiles tree. */
                roots.push_back(joinPath(
                    exeDir, "freya.runfiles/_main/std"));
                roots.push_back(joinPath(
                    exeDir,
                    "freya-lsp.runfiles/_main/std"));
            }
            if (!fromPath.empty()) {
                std::string dir = parentPath(fromPath);
                for (int i = 0; i < 6; i++) {
                    roots.push_back(joinPath(dir, "std"));
                    std::string parent = parentPath(dir);
                    if (parent == dir) {
                        break;
                    }
                    dir = parent;
                }
            }
        }
        for (const std::string &root : roots) {
            std::string candidate =
                joinPath(root, leaf + ".frey");
            FileStamp stamp = stampOf(candidate);
            if (stamp.present) {
                /* The resolved file's stamp alone guards a
                   positive answer: deleting or replacing it
                   moves the stamp and re-probes every root.
                   A new file shadowing it from an earlier
                   root is a create, and watched creates
                   invalidate resolution wholesale. */
                guards.clear();
                addGuard(guards, candidate, stamp);
                return candidate;
            }
            /* A negative answer is guarded by every absent
               candidate, so creating the module anywhere it
               was probed for is seen without an event. */
            addGuard(guards, candidate, stamp);
            std::string typed =
                joinPath(root, leaf + ".typed.frey");
            FileStamp typedStamp = stampOf(typed);
            if (typedStamp.present) {
                guards.clear();
                addGuard(guards, typed, typedStamp);
                return typed;
            }
            addGuard(guards, typed, typedStamp);
        }
        return "";
    }
    if (importPath.empty() || importPath == "std") {
        return "";
    }
    /* The nearest build file decides the declared tree
       before any dependency is consulted, so its stamp
       guards both a declared hit and the fallthrough: a
       module declared there tomorrow moves the stamp and
       outranks the dependency answer memoized today. */
    {
        std::string root = projectRootFor(fromPath);
        if (!root.empty()) {
            std::string buildFile =
                joinPath(root, "build.frey");
            addGuard(guards, buildFile, stampOf(buildFile));
        }
    }
    for (const auto &declared : *declaredModules(fromPath)) {
        if (declared.first == importPath) {
            return declared.second;
        }
    }
    /* Declared dependency: the governing deps.frey names
       the crate, the consumer freya.lock pins its version,
       and the sources are the in-place path directory or
       the FreyaPackages store entry. The store is never
       scanned by name, mirroring the loader. */
    {
        std::size_t split = importPath.find("::");
        std::string crate = importPath.substr(0, split);
        std::string governing =
            governingDirFor(fromPath, "deps.frey");
        if (!governing.empty()) {
            std::string depsFile =
                joinPath(governing, "deps.frey");
            addGuard(guards, depsFile, stampOf(depsFile));
        }
        std::string depsText;
        std::string kind;
        std::string value;
        if (governing.empty() ||
            !readFile(joinPath(governing, "deps.frey"), depsText,
                      kMaxBackgroundFileBytes) ||
            !findLiteralDecl(depsText,
                             {"path", "git", "registry"}, crate,
                             kind, value)) {
            return "";
        }
        std::string lockDir =
            governingDirFor(fromPath, "freya.lock");
        if (lockDir.empty() &&
            exists(joinPath(governing, "freya.lock"))) {
            lockDir = governing;
        }
        if (lockDir.empty()) {
            /* Guard the absent lock beside the manifest, so
               installing the dependency is seen on the next
               request even without a watched event. */
            std::string lockPath =
                joinPath(governing, "freya.lock");
            addGuard(guards, lockPath, stampOf(lockPath));
            return "";
        }
        FreyaPackageLockEntry *entries = nullptr;
        std::size_t count = 0;
        std::string lockPath = joinPath(lockDir, "freya.lock");
        addGuard(guards, lockPath, stampOf(lockPath));
        if (freya_package_lock_read(lockPath.c_str(), &entries,
                                    &count) != 1) {
            return "";
        }
        const FreyaPackageLockEntry *locked =
            freya_package_lock_find(entries, count, crate.c_str());
        std::string packageDir;
        if (locked != nullptr) {
            if (kind == "path" && governing == lockDir) {
                packageDir =
                    normalizePath(joinPath(governing, value));
            } else {
                char entry[2600];
                if (freya_package_store_entry(
                        entry, sizeof entry, locked->name,
                        locked->version)) {
                    packageDir = normalizePath(entry);
                }
            }
        }
        freya_package_lock_free(entries, count);
        if (packageDir.empty()) {
            return "";
        }
        std::string buildFile = joinPath(packageDir, "build.frey");
        /* The package build file, present or absent, decides
           between a declared module file and the mod.frey
           fallback; guard its stamp either way. */
        addGuard(guards, buildFile, stampOf(buildFile));
        std::string buildText;
        if (readFile(buildFile, buildText,
                     kMaxBackgroundFileBytes)) {
            std::string method;
            std::string file;
            if (findLiteralDecl(
                    buildText,
                    {"crate", "public_module", "module"},
                    importPath, method, file)) {
                return normalizePath(joinPath(packageDir, file));
            }
            return "";
        }
        if (importPath == crate) {
            std::string modFile =
                joinPath(packageDir, "mod.frey");
            FileStamp modStamp = stampOf(modFile);
            addGuard(guards, modFile, modStamp);
            if (modStamp.present) {
                return modFile;
            }
        }
        return "";
    }
}

std::string Index::importPathForFile(
    const std::string &fromPath,
    const std::string &filePath) const {
    std::string target = normalizePath(filePath);
    for (const auto &declared : *declaredModules(fromPath)) {
        if (declared.second == target) {
            return declared.first;
        }
    }
    /* A declared crate or module nobody imports yet is
       exactly what an import quickfix offers: the declared
       graph only carries reachable modules, so also read
       the literal declarations in build.frey. */
    std::string root = projectRootFor(fromPath);
    if (root.empty()) return "";
    std::string buildText;
    if (!readFile(joinPath(root, "build.frey"), buildText,
                  kMaxBackgroundFileBytes)) {
        return "";
    }
    for (const char *method : {"crate", "public_module", "module"}) {
        std::string needle = std::string(".") + method + "(";
        std::size_t at = 0;
        while ((at = buildText.find(needle, at)) !=
               std::string::npos) {
            std::string name;
            std::string file;
            if (literalCallArgs(buildText, at + needle.size(),
                                name, file) &&
                normalizePath(joinPath(root, file)) == target) {
                return name;
            }
            at += needle.size();
        }
    }
    return "";
}

std::shared_ptr<const ParsedAst> Index::loadPath(
    const std::string &path) {
    std::string normalized = normalizePath(path);
    std::string uri = pathToUri(normalized);
    {
        /* An open buffer shadows the disk, as everywhere. */
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto &entry : dynamic_) {
            if (entry->uri() == uri ||
                (!entry->path().empty() &&
                 normalizePath(entry->path()) == normalized)) {
                return entry;
            }
        }
    }
    /* Stamp before reading, rechecked after: the cached
       snapshot is stored only under a stamp that held for
       the whole read, so a file changing mid-read is
       re-read next call instead of trusted. */
    FileStamp stamp = stampOf(normalized);
    if (stamp.present) {
        std::shared_ptr<const ParsedAst> cached;
        std::uint64_t textHash = 0;
        {
            std::lock_guard<std::mutex> lock(loadMutex_);
            auto found = loadCache_.find(normalized);
            if (found != loadCache_.end() &&
                found->second.stamp == stamp) {
                cached = found->second.snapshot;
                textHash = found->second.textHash;
            }
        }
        if (cached != nullptr) {
            /* The database input is the overlay every
               checked build reads imports through. It can
               hold other text than the disk -- an unsaved
               buffer that just closed, an input a watched
               delete removed -- and a stamp hit must not
               leave that text in place. The stored hash
               proves sameness without re-hashing; only a
               transition pays the setInput. */
            if (database_.inputHash(uri) != textHash) {
                database_.setInput(uri, normalized,
                                   cached->text(), 0,
                                   durabilityFor(normalized));
                /* Settle the linkage surface of the restored
                   disk text now; leaving it unknown would
                   keep every reachable set untrusted until
                   some later query built this syntax. */
                database_.syntax(uri);
                updateBackground(cached);
            }
            return cached;
        }
    }
    std::string text;
    if (!readFile(normalized, text, kMaxBackgroundFileBytes)) {
        std::lock_guard<std::mutex> lock(loadMutex_);
        loadCache_.erase(normalized);
        return nullptr;
    }
    std::uint64_t textHash = Database::hashText(text);
    /* Hash-checked input: unchanged text verifies green and
       reuses the memo; an edit on disk advances the revision
       and the syntax query recomputes. No stale cache. */
    database_.setInput(uri, normalized, std::move(text), 0,
                       durabilityFor(normalized));
    auto snapshot = database_.syntax(uri);
    if (snapshot != nullptr) {
        updateBackground(snapshot);
        if (stamp.present && stampOf(normalized) == stamp) {
            std::lock_guard<std::mutex> lock(loadMutex_);
            loadCache_[normalized] = {stamp, textHash, snapshot};
        }
    }
    return snapshot;
}

} // namespace freya::lsp
