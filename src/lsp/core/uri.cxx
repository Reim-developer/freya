#include "lsp/core/uri.hxx"

#include <cctype>
#include <vector>

namespace freya::lsp {
namespace {

int hexValue(char ch) {
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'F') {
        return ch - 'A' + 10;
    }
    return -1;
}

std::optional<std::string> percentDecode(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); i++) {
        if (text[i] == '%') {
            if (i + 2 >= text.size()) {
                return std::nullopt;
            }
            int high = hexValue(text[i + 1]);
            int low = hexValue(text[i + 2]);
            if (high < 0 || low < 0) {
                return std::nullopt;
            }
            char decoded = static_cast<char>(high * 16 + low);
            if (decoded == '\0') {
                return std::nullopt;
            }
            result.push_back(decoded);
            i += 2;
        } else {
            result.push_back(text[i]);
        }
    }
    return result;
}

bool isDrivePath(std::string_view path) {
    return path.size() >= 2 && std::isalpha(
               static_cast<unsigned char>(path[0])) &&
           path[1] == ':';
}

} // namespace

bool isFileUri(std::string_view uri) {
    return uri.starts_with("file://") || uri.starts_with("file:");
}

std::optional<std::string> uriToPath(std::string_view uri) {
    if (!isFileUri(uri)) {
        return std::nullopt;
    }
    std::string_view rest = uri.substr(5);
    if (rest.starts_with("//")) {
        rest.remove_prefix(2);
        std::size_t slash = rest.find('/');
        std::string_view authority =
            slash == std::string_view::npos ? rest : rest.substr(0, slash);
        if (!authority.empty() && authority != "localhost") {
            return std::nullopt;
        }
        rest = slash == std::string_view::npos ? "" : rest.substr(slash);
    }
    std::size_t fragment = rest.find_first_of("#?");
    if (fragment != std::string_view::npos) {
        rest = rest.substr(0, fragment);
    }
    std::optional<std::string> decoded = percentDecode(rest);
    if (!decoded.has_value() || decoded->empty()) {
        return std::nullopt;
    }
    std::string path = *decoded;
    for (char &ch : path) {
        if (ch == '\\') {
            ch = '/';
        }
    }
    /* file:///C:/x names C:/x on Windows. */
    if (path.size() >= 3 && path[0] == '/' && isDrivePath(
            std::string_view(path).substr(1))) {
        path.erase(0, 1);
    }
    return normalizePath(path);
}

std::string pathToUri(std::string_view path) {
    std::string normalized = normalizePath(path);
    std::string result = "file://";
    if (!normalized.starts_with("/")) {
        result.push_back('/');
    }
    static constexpr char kHex[] = "0123456789ABCDEF";
    for (unsigned char ch : normalized) {
        bool unreserved =
            std::isalnum(ch) || ch == '/' || ch == ':' || ch == '-' ||
            ch == '.' || ch == '_' || ch == '~';
        if (unreserved) {
            result.push_back(static_cast<char>(ch));
        } else {
            result.push_back('%');
            result.push_back(kHex[ch >> 4]);
            result.push_back(kHex[ch & 15]);
        }
    }
    return result;
}

std::string normalizePath(std::string_view path) {
    std::string text(path);
    for (char &ch : text) {
        if (ch == '\\') {
            ch = '/';
        }
    }
    bool absolute = text.starts_with("/");
    std::string prefix;
    std::string_view rest = text;
    if (isDrivePath(rest)) {
        prefix = std::string(rest.substr(0, 2));
        rest.remove_prefix(2);
        absolute = true;
    }
    std::vector<std::string_view> parts;
    std::size_t at = 0;
    while (at <= rest.size()) {
        std::size_t slash = rest.find('/', at);
        std::string_view part = rest.substr(
            at, slash == std::string_view::npos ? std::string_view::npos
                                                : slash - at);
        if (part == "..") {
            if (!parts.empty() && parts.back() != "..") {
                parts.pop_back();
            } else if (!absolute) {
                parts.push_back(part);
            }
        } else if (!part.empty() && part != ".") {
            parts.push_back(part);
        }
        if (slash == std::string_view::npos) {
            break;
        }
        at = slash + 1;
    }
    std::string result = prefix;
    if (absolute) {
        result.push_back('/');
    }
    for (std::size_t i = 0; i < parts.size(); i++) {
        if (i > 0) {
            result.push_back('/');
        }
        result += parts[i];
    }
    if (result.empty()) {
        result = absolute ? "/" : ".";
    }
    return result;
}

std::string parentPath(std::string_view path) {
    std::string normalized = normalizePath(path);
    std::size_t slash = normalized.rfind('/');
    if (slash == std::string::npos) {
        return ".";
    }
    if (slash == 0) {
        return "/";
    }
    return normalized.substr(0, slash);
}

std::string baseName(std::string_view path) {
    std::string normalized = normalizePath(path);
    std::size_t slash = normalized.rfind('/');
    return slash == std::string::npos ? normalized
                                      : normalized.substr(slash + 1);
}

std::string joinPath(std::string_view dir, std::string_view name) {
    if (name.starts_with("/") || isDrivePath(name)) {
        return normalizePath(name);
    }
    std::string joined(dir);
    if (!joined.empty() && joined.back() != '/') {
        joined.push_back('/');
    }
    joined += name;
    return normalizePath(joined);
}

bool pathHasSuffix(std::string_view path, std::string_view suffix) {
    return path.size() >= suffix.size() &&
           path.substr(path.size() - suffix.size()) == suffix;
}

} // namespace freya::lsp
