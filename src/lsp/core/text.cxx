#include "lsp/core/text.hxx"

#include <cctype>

namespace freya::lsp {

std::string lowerAscii(std::string_view text) {
    std::string lowered(text);
    for (char &ch : lowered) {
        ch = static_cast<char>(
            std::tolower(static_cast<unsigned char>(ch)));
    }
    return lowered;
}

bool equalIgnoreCaseAscii(std::string_view left,
                          std::string_view right) {
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t i = 0; i < left.size(); i++) {
        if (std::tolower(static_cast<unsigned char>(left[i])) !=
            std::tolower(static_cast<unsigned char>(right[i]))) {
            return false;
        }
    }
    return true;
}

std::string_view trimHeaderField(std::string_view text) {
    while (!text.empty() &&
           (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1);
    }
    while (!text.empty() &&
           (text.back() == ' ' || text.back() == '\t' ||
            text.back() == '\r' || text.back() == '\n')) {
        text.remove_suffix(1);
    }
    return text;
}

bool stripSuffix(std::string &text, std::string_view suffix) {
    if (!text.ends_with(suffix)) {
        return false;
    }
    text.resize(text.size() - suffix.size());
    return true;
}

} // namespace freya::lsp
