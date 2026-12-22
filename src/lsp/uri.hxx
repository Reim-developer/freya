#ifndef FREYA_LSP_URI_HXX
#define FREYA_LSP_URI_HXX

#include <optional>
#include <string>
#include <string_view>

namespace freya::lsp {

/* file: URI conversion. Only the file scheme names a path
   the server may read; other schemes (untitled:, git:,
   vscode-notebook:) are tracked as documents but never
   touch the filesystem. Percent escapes are decoded once,
   a Windows drive letter loses its leading slash, and a
   non-local authority is rejected. */
std::optional<std::string> uriToPath(std::string_view uri);
std::string pathToUri(std::string_view path);
bool isFileUri(std::string_view uri);

/* Lexical path normalization: forward slashes, "." and ".."
   resolved without touching the filesystem, no trailing
   slash except the root. Used to match a diagnostic file,
   an index entry, and an open document that spell the same
   file three ways. */
std::string normalizePath(std::string_view path);
std::string parentPath(std::string_view path);
std::string baseName(std::string_view path);
std::string joinPath(std::string_view dir, std::string_view name);
bool pathHasSuffix(std::string_view path, std::string_view suffix);

} // namespace freya::lsp

#endif
