#ifndef FREYA_LSP_DOCUMENT_HXX
#define FREYA_LSP_DOCUMENT_HXX

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace freya::lsp {

/* LSP positions. character counts UTF-16 code units unless
   the client offered and the server selected utf-8, in
   which case it counts bytes. Conversion lives here and
   nowhere else: every feature works in byte offsets into
   the document text, the same offsets FreyaSpan carries. */
enum class PositionEncoding { Utf16, Utf8 };

struct Position {
    std::int64_t line = 0;
    std::int64_t character = 0;
};

struct Range {
    Position start;
    Position end;
};

/* One open document: text, client version, and a line index
   updated incrementally on every change. Line terminators
   may be LF, CRLF, or CR, mixed, as the language reference
   allows.

   UTF-16 conversion on a long line uses checkpoints: every
   256 bytes or so of a line longer than that, the byte
   offset within the line and its UTF-16 column. Without
   them, converting each semantic token on one generated
   line rescanned the line prefix per token, quadratic in
   the line length. Checkpoints build lazily on first
   UTF-16 conversion after a change, under a mutex, so
   concurrent const conversions are safe; mutation racing
   a conversion remains the caller's error, as it is for
   the text itself. */
class Document {
public:
    Document(std::string uri, std::string text, std::int64_t version);

    const std::string &uri() const { return uri_; }
    const std::string &text() const { return text_; }
    std::int64_t version() const { return version_; }
    std::size_t lineCount() const { return lineStarts_.size(); }

    /* Byte offset of a client position. A character past the
       end of its line clamps to the line end, per LSP. A line
       past the end of the document is absent. */
    std::optional<std::size_t> offsetAt(Position position,
                                        PositionEncoding encoding) const;
    Position positionAt(std::size_t offset, PositionEncoding encoding) const;
    Range rangeOf(std::size_t offset, std::size_t length,
                  PositionEncoding encoding) const;

    /* Applies one incremental change. Returns false and
       leaves the document unchanged when the range is
       invalid; the caller then keeps the last good text. */
    bool applyChange(std::optional<Range> range, std::string_view newText,
                     PositionEncoding encoding);
    void setVersion(std::int64_t version) { version_ = version; }

    std::string_view lineText(std::size_t line) const;

private:
    struct Checkpoint {
        std::size_t line;
        std::size_t within; /* byte offset within the line */
        std::size_t utf16;  /* UTF-16 column at within */
    };
    void rebuildLineIndex();
    void ensureCheckpoints() const;
    /* The checkpoint at or before (line, within), or
       nullptr when the line has none that early. Caller
       must have ensured checkpoints. */
    const Checkpoint *checkpointAt(std::size_t line,
                                   std::size_t within) const;
    const Checkpoint *checkpointForColumn(std::size_t line,
                                          std::size_t column) const;
    std::string uri_;
    std::string text_;
    std::int64_t version_ = 0;
    std::vector<std::size_t> lineStarts_;
    std::vector<std::size_t> lineEnds_; /* excluding terminator */
    mutable std::mutex checkpointMutex_;
    mutable std::vector<Checkpoint> checkpoints_;
    mutable bool checkpointsDirty_ = true;
};

/* The document store: clangd's file tracking, scaled down.
   Documents are shared so an analysis snapshot can pin the
   exact text and version it was built from while the store
   moves on. The count is bounded; an editor that opens
   more than the cap gets diagnostics for the excess file
   refused explicitly on stderr, never silent corruption. */
class DocumentStore {
public:
    static constexpr std::size_t kMaxDocuments = 512;

    std::shared_ptr<Document> open(std::string uri, std::string text,
                                   std::int64_t version);
    std::shared_ptr<Document> find(const std::string &uri) const;
    bool close(const std::string &uri);
    std::vector<std::shared_ptr<Document>> all() const;
    std::size_t size() const { return documents_.size(); }

private:
    std::map<std::string, std::shared_ptr<Document>> documents_;
};

/* UTF-8 helpers shared by position conversion and semantic
   token lengths. Invalid bytes count as one unit each; the
   lexer already diagnoses them in source. */
std::size_t utf16Length(std::string_view text);
std::size_t offsetForUtf16Column(std::string_view line, std::size_t column);

} // namespace freya::lsp

#endif
