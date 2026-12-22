#ifndef FREYA_LSP_CORE_TEXT_HXX
#define FREYA_LSP_CORE_TEXT_HXX

#include <string>
#include <string_view>

namespace freya::lsp {

/* Small text helpers shared by every FreyaLSP module, kept
   in core so feature modules never grow their own copies. */

/* ASCII-only lowercase copy; identifiers and header names
   are ASCII by construction. */
std::string lowerAscii(std::string_view text);

bool equalIgnoreCaseAscii(std::string_view left,
                          std::string_view right);

/* Trims spaces and tabs on the left and spaces, tabs, CR,
   and LF on the right: the shape of an HTTP-style header
   field the transport parses. */
std::string_view trimHeaderField(std::string_view text);

/* Removes suffix when present, in place. Returns whether
   anything was removed. */
bool stripSuffix(std::string &text, std::string_view suffix);

} // namespace freya::lsp

#endif
