#ifndef FREYA_LSP_JSON_HXX
#define FREYA_LSP_JSON_HXX

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct yyjson_doc;
struct yyjson_mut_doc;
struct yyjson_mut_val;
struct yyjson_val;

namespace freya::lsp {

/* A borrowed view of one JSON value inside a JsonDocument.
   The view is valid only while its document lives. Accessors
   never throw and never coerce: a value of the wrong kind
   reads as absent, which is how hostile client params are
   handled everywhere above this layer. */
class Json {
public:
    Json() = default;
    explicit Json(yyjson_val *value) : value_(value) {}

    bool valid() const { return value_ != nullptr; }
    bool isNull() const;
    bool isBool() const;
    bool isInt() const;
    bool isNumber() const;
    bool isString() const;
    bool isArray() const;
    bool isObject() const;

    bool asBool(bool fallback = false) const;
    std::optional<std::int64_t> asInt() const;
    std::optional<double> asDouble() const;
    std::optional<std::string_view> asString() const;

    /* Object member by key, or an invalid Json. */
    Json get(std::string_view key) const;
    /* Array element by index, or an invalid Json. */
    Json at(std::size_t index) const;
    std::size_t size() const;
    std::vector<Json> items() const;
    /* Object keys in document order. */
    std::vector<std::string_view> keys() const;

    yyjson_val *rawForCopy() const { return value_; }

private:
    yyjson_val *value_ = nullptr;
};

/* One parsed JSON document (yyjson, the parser already linked
   for std/json). Parsing is strict: no comments, no trailing
   commas, no invalid unicode, no trailing content. */
class JsonDocument {
public:
    JsonDocument() = default;
    ~JsonDocument();
    JsonDocument(const JsonDocument &) = delete;
    JsonDocument &operator=(const JsonDocument &) = delete;
    JsonDocument(JsonDocument &&other) noexcept;
    JsonDocument &operator=(JsonDocument &&other) noexcept;

    static std::optional<JsonDocument> parse(std::string_view text);
    Json root() const;

private:
    explicit JsonDocument(yyjson_doc *doc) : doc_(doc) {}
    yyjson_doc *doc_ = nullptr;
};

/* Builder for one outgoing JSON document. Values are handles
   into the builder arena; strings are copied, so callers may
   pass views into documents that die before serialization.
   Serialization is compact and escapes per RFC 8259. */
class JsonBuilder {
public:
    class Value {
    public:
        Value() = default;
        explicit Value(yyjson_mut_val *value) : value_(value) {}
        bool valid() const { return value_ != nullptr; }
        yyjson_mut_val *raw() const { return value_; }

    private:
        yyjson_mut_val *value_ = nullptr;
    };

    JsonBuilder();
    ~JsonBuilder();
    JsonBuilder(const JsonBuilder &) = delete;
    JsonBuilder &operator=(const JsonBuilder &) = delete;

    Value null();
    Value boolean(bool value);
    Value integer(std::int64_t value);
    Value number(double value);
    Value string(std::string_view value);
    /* A pre-serialized JSON fragment, inserted verbatim.
       The caller owns its validity: the completion cache
       stores a serialized item list and splices the edit
       range into it per request instead of rebuilding
       thousands of item objects. */
    Value raw(std::string_view fragment);
    Value array();
    Value object();

    /* Deep copy of a borrowed input value (request ids). */
    Value copy(Json value);

    void add(Value object, std::string_view key, Value child);
    void push(Value array, Value child);
    void setRoot(Value root);
    std::string serialize() const;

private:
    yyjson_mut_doc *doc_ = nullptr;
};

} // namespace freya::lsp

#endif
