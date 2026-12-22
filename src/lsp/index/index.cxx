#include "lsp/index/index.hxx"
#include "lsp/core/text.hxx"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <utility>

#if defined(__linux__)
#include <limits.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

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
    return name == ".git" || name == ".cache" || name == "vendor" ||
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
#endif
    return "";
}

bool exists(const std::string &path) {
    std::error_code error;
    return std::filesystem::is_regular_file(path, error);
}

} // namespace

Index::~Index() { stopBackground(); }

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

void Index::scan(std::vector<std::string> roots) {
    std::vector<std::shared_ptr<const ParsedAst>> found;
    for (const std::string &root : roots) {
        if (cancelled_.load()) {
            break;
        }
        std::error_code error;
        if (std::filesystem::is_regular_file(root, error)) {
            if (pathHasSuffix(root, ".frey")) {
                std::string text;
                if (readFile(root, text, kMaxBackgroundFileBytes)) {
                    found.push_back(ParsedAst::build(
                        pathToUri(root), normalizePath(root),
                        std::move(text), 0, false));
                }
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
                found.size() >= kMaxBackgroundFiles) {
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
            if (!pathHasSuffix(path, ".frey")) {
                continue;
            }
            std::string text;
            if (!readFile(path, text, kMaxBackgroundFileBytes)) {
                continue;
            }
            std::string normalized = normalizePath(path);
            found.push_back(ParsedAst::build(
                pathToUri(normalized), normalized, std::move(text),
                0, false));
        }
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        background_ = std::move(found);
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

std::vector<std::shared_ptr<const ParsedAst>> Index::allFiles()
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
    return result;
}

std::string Index::resolveImport(const std::string &fromPath,
                                 const std::string &importPath)
    const {
    std::string name = importPath;
    if (name.ends_with(".frey")) {
        name = name.substr(0, name.size() - 5);
    }
    if (name.starts_with("std/")) {
        std::string leaf = name.substr(4);
        std::vector<std::string> roots = stdRoots_;
        if (const char *env = std::getenv("FREYA_STD");
            env != nullptr && *env != '\0') {
            roots.push_back(env);
        }
        roots.push_back("std");
        std::string exeDir = executableDir();
        if (!exeDir.empty()) {
            roots.push_back(joinPath(exeDir, "../share/freya/std"));
            roots.push_back(joinPath(exeDir, "std"));
            roots.push_back(joinPath(exeDir, "../std"));
            /* Bazel runfiles layout: <bin>.runfiles/_main/std
               beside the binary's runfiles tree. */
            roots.push_back(joinPath(exeDir, "freya.runfiles/_main/std"));
            roots.push_back(
                joinPath(exeDir, "freya-lsp.runfiles/_main/std"));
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
        for (const std::string &root : roots) {
            std::string candidate =
                joinPath(root, leaf + ".frey");
            if (exists(candidate)) {
                return candidate;
            }
            std::string typed =
                joinPath(root, leaf + ".typed.frey");
            if (exists(typed)) {
                return typed;
            }
        }
        return "";
    }
    if (fromPath.empty()) {
        return "";
    }
    std::string dir = parentPath(fromPath);
    for (int depth = 0; depth < 32; depth++) {
        std::string base = depth == 0 ? dir : joinPath(dir, "vendor");
        std::string file = joinPath(base, name + ".frey");
        if (exists(file)) {
            return file;
        }
        std::string module = joinPath(base, name + "/lib.frey");
        if (exists(module)) {
            return module;
        }
        std::string parent = parentPath(dir);
        if (parent == dir) {
            break;
        }
        dir = parent;
    }
    return "";
}

std::shared_ptr<const ParsedAst> Index::loadPath(
    const std::string &path) {
    if (auto found = findByPath(path)) {
        return found;
    }
    std::string text;
    if (!readFile(path, text, kMaxBackgroundFileBytes)) {
        return nullptr;
    }
    std::string normalized = normalizePath(path);
    auto snapshot = ParsedAst::build(pathToUri(normalized),
                                     normalized, std::move(text),
                                     0, false);
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto &entry : background_) {
        if (normalizePath(entry->path()) == normalized) {
            return entry;
        }
    }
    background_.push_back(snapshot);
    return snapshot;
}

} // namespace freya::lsp
