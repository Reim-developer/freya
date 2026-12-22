#include "lsp/core/document.hxx"

#include <algorithm>
#include <utility>

namespace freya::lsp {
namespace {

/* Decodes one UTF-8 code point. Returns its byte length and
   sets units to its UTF-16 length. Invalid bytes decode as
   one byte, one unit, so conversion never stalls. */
std::size_t decodeUtf8(std::string_view text, std::size_t at,
                       std::size_t &units) {
    unsigned char first = static_cast<unsigned char>(text[at]);
    if (first < 0x80) {
        units = 1;
        return 1;
    }
    std::size_t length = 0;
    std::uint32_t point = 0;
    if ((first & 0xE0) == 0xC0) {
        length = 2;
        point = first & 0x1F;
    } else if ((first & 0xF0) == 0xE0) {
        length = 3;
        point = first & 0x0F;
    } else if ((first & 0xF8) == 0xF0) {
        length = 4;
        point = first & 0x07;
    } else {
        units = 1;
        return 1;
    }
    if (at + length > text.size()) {
        units = 1;
        return 1;
    }
    for (std::size_t i = 1; i < length; i++) {
        unsigned char next = static_cast<unsigned char>(text[at + i]);
        if ((next & 0xC0) != 0x80) {
            units = 1;
            return 1;
        }
        point = (point << 6) | (next & 0x3F);
    }
    units = point >= 0x10000 ? 2 : 1;
    return length;
}

} // namespace

std::size_t utf16Length(std::string_view text) {
    std::size_t units = 0;
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t width = 0;
        at += decodeUtf8(text, at, width);
        units += width;
    }
    return units;
}

std::size_t offsetForUtf16Column(std::string_view line,
                                 std::size_t column) {
    std::size_t units = 0;
    std::size_t at = 0;
    while (at < line.size() && units < column) {
        std::size_t width = 0;
        std::size_t length = decodeUtf8(line, at, width);
        if (units + width > column) {
            /* Column lands inside a surrogate pair: clamp to
               the start of the code point. */
            break;
        }
        units += width;
        at += length;
    }
    return at;
}

Document::Document(std::string uri, std::string text,
                   std::int64_t version)
    : uri_(std::move(uri)), text_(std::move(text)), version_(version) {
    rebuildLineIndex();
}

void Document::rebuildLineIndex() {
    lineStarts_.clear();
    lineEnds_.clear();
    std::size_t start = 0;
    std::size_t at = 0;
    while (at < text_.size()) {
        char ch = text_[at];
        if (ch == '\n' || ch == '\r') {
            lineStarts_.push_back(start);
            lineEnds_.push_back(at);
            if (ch == '\r' && at + 1 < text_.size() &&
                text_[at + 1] == '\n') {
                at++;
            }
            at++;
            start = at;
        } else {
            at++;
        }
    }
    lineStarts_.push_back(start);
    lineEnds_.push_back(text_.size());
}

std::string_view Document::lineText(std::size_t line) const {
    if (line >= lineStarts_.size()) {
        return {};
    }
    return std::string_view(text_).substr(
        lineStarts_[line], lineEnds_[line] - lineStarts_[line]);
}

std::optional<std::size_t> Document::offsetAt(
    Position position, PositionEncoding encoding) const {
    if (position.line < 0 || position.character < 0 ||
        static_cast<std::size_t>(position.line) >= lineStarts_.size()) {
        return std::nullopt;
    }
    std::size_t line = static_cast<std::size_t>(position.line);
    std::string_view text = lineText(line);
    std::size_t column = static_cast<std::size_t>(position.character);
    std::size_t within = 0;
    if (encoding == PositionEncoding::Utf8) {
        within = std::min(column, text.size());
        /* Do not split a code point: back off continuation
           bytes. */
        while (within > 0 && within < text.size() &&
               (static_cast<unsigned char>(text[within]) & 0xC0) ==
                   0x80) {
            within--;
        }
    } else {
        within = offsetForUtf16Column(text, column);
    }
    return lineStarts_[line] + within;
}

Position Document::positionAt(std::size_t offset,
                              PositionEncoding encoding) const {
    offset = std::min(offset, text_.size());
    std::size_t line = static_cast<std::size_t>(
        std::upper_bound(lineStarts_.begin(), lineStarts_.end(), offset) -
        lineStarts_.begin());
    line = line == 0 ? 0 : line - 1;
    std::size_t within = std::min(offset, lineEnds_[line]) -
                         lineStarts_[line];
    std::string_view text = lineText(line);
    std::int64_t character = 0;
    if (encoding == PositionEncoding::Utf8) {
        character = static_cast<std::int64_t>(within);
    } else {
        character = static_cast<std::int64_t>(
            utf16Length(text.substr(0, within)));
    }
    return {static_cast<std::int64_t>(line), character};
}

Range Document::rangeOf(std::size_t offset, std::size_t length,
                        PositionEncoding encoding) const {
    return {positionAt(offset, encoding),
            positionAt(offset + length, encoding)};
}

bool Document::applyChange(std::optional<Range> range,
                           std::string_view newText,
                           PositionEncoding encoding) {
    if (!range.has_value()) {
        text_ = std::string(newText);
        rebuildLineIndex();
        return true;
    }
    std::optional<std::size_t> start = offsetAt(range->start, encoding);
    std::optional<std::size_t> end = offsetAt(range->end, encoding);
    if (!start.has_value() || !end.has_value() || *end < *start) {
        return false;
    }
    text_.replace(*start, *end - *start, newText);
    rebuildLineIndex();
    return true;
}

std::shared_ptr<Document> DocumentStore::open(std::string uri,
                                              std::string text,
                                              std::int64_t version) {
    auto found = documents_.find(uri);
    if (found == documents_.end() &&
        documents_.size() >= kMaxDocuments) {
        return nullptr;
    }
    auto document =
        std::make_shared<Document>(uri, std::move(text), version);
    documents_[uri] = document;
    return document;
}

std::shared_ptr<Document> DocumentStore::find(
    const std::string &uri) const {
    auto found = documents_.find(uri);
    return found == documents_.end() ? nullptr : found->second;
}

bool DocumentStore::close(const std::string &uri) {
    return documents_.erase(uri) > 0;
}

std::vector<std::shared_ptr<Document>> DocumentStore::all() const {
    std::vector<std::shared_ptr<Document>> result;
    result.reserve(documents_.size());
    for (const auto &[uri, document] : documents_) {
        (void)uri;
        result.push_back(document);
    }
    return result;
}

} // namespace freya::lsp
