#include "lsp/transport.hxx"

#include <cctype>

namespace freya::lsp {
namespace {

std::string_view trim(std::string_view text) {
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

bool iequals(std::string_view left, std::string_view right) {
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

} // namespace

std::optional<std::string> Transport::readLine(bool &tooLong) {
    tooLong = false;
    std::string line;
    int ch = 0;
    while ((ch = std::fgetc(in_)) != EOF) {
        if (ch == '\n') {
            return line;
        }
        if (line.size() >= kMaxHeaderLineBytes) {
            tooLong = true;
            return line;
        }
        line.push_back(static_cast<char>(ch));
    }
    if (line.empty()) {
        return std::nullopt;
    }
    return line;
}

Transport::Frame Transport::read() {
    std::optional<std::size_t> contentLength;
    for (std::size_t header = 0;; header++) {
        bool tooLong = false;
        std::optional<std::string> line = readLine(tooLong);
        if (!line.has_value()) {
            if (header == 0) {
                return {Status::EndOfStream, "", ""};
            }
            return {Status::ProtocolError, "",
                    "end of stream inside message headers"};
        }
        if (tooLong) {
            return {Status::ProtocolError, "", "header line too long"};
        }
        std::string_view view = trim(*line);
        if (view.empty()) {
            break;
        }
        if (header >= kMaxHeaders) {
            return {Status::ProtocolError, "", "too many headers"};
        }
        std::size_t colon = view.find(':');
        if (colon == std::string_view::npos) {
            return {Status::ProtocolError, "",
                    "malformed header line"};
        }
        std::string_view name = trim(view.substr(0, colon));
        std::string_view value = trim(view.substr(colon + 1));
        if (iequals(name, "Content-Length")) {
            if (contentLength.has_value()) {
                return {Status::ProtocolError, "",
                        "duplicate Content-Length header"};
            }
            if (value.empty()) {
                return {Status::ProtocolError, "",
                        "empty Content-Length header"};
            }
            std::size_t length = 0;
            for (char digit : value) {
                if (digit < '0' || digit > '9') {
                    return {Status::ProtocolError, "",
                            "Content-Length is not a decimal number"};
                }
                length = length * 10 + static_cast<std::size_t>(digit - '0');
                if (length > kMaxMessageBytes) {
                    return {Status::ProtocolError, "",
                            "message exceeds the size limit"};
                }
            }
            contentLength = length;
        }
        /* Content-Type and unknown headers are ignored, as
           the base protocol allows extension headers. */
    }
    if (!contentLength.has_value()) {
        return {Status::ProtocolError, "",
                "missing Content-Length header"};
    }
    std::string body(*contentLength, '\0');
    if (*contentLength > 0 &&
        std::fread(body.data(), 1, *contentLength, in_) !=
            *contentLength) {
        return {Status::ProtocolError, "",
                "end of stream inside message body"};
    }
    return {Status::Message, std::move(body), ""};
}

bool Transport::write(std::string_view body) {
    if (std::fprintf(out_, "Content-Length: %zu\r\n\r\n",
                     body.size()) < 0) {
        return false;
    }
    if (!body.empty() &&
        std::fwrite(body.data(), 1, body.size(), out_) != body.size()) {
        return false;
    }
    return std::fflush(out_) == 0;
}

} // namespace freya::lsp
