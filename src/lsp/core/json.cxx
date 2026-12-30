#include "lsp/core/json.hxx"

#include <cstdlib>
#include <utility>

#include "yyjson.h"

namespace freya::lsp {

bool Json::isNull() const { return yyjson_is_null(value_); }
bool Json::isBool() const { return yyjson_is_bool(value_); }
bool Json::isInt() const { return yyjson_is_int(value_); }
bool Json::isNumber() const { return yyjson_is_num(value_); }
bool Json::isString() const { return yyjson_is_str(value_); }
bool Json::isArray() const { return yyjson_is_arr(value_); }
bool Json::isObject() const { return yyjson_is_obj(value_); }

bool Json::asBool(bool fallback) const {
    return isBool() ? yyjson_get_bool(value_) : fallback;
}

std::optional<std::int64_t> Json::asInt() const {
    if (!yyjson_is_int(value_)) {
        return std::nullopt;
    }
    if (yyjson_is_uint(value_) &&
        yyjson_get_uint(value_) >
            static_cast<std::uint64_t>(INT64_MAX)) {
        return std::nullopt;
    }
    return yyjson_get_sint(value_);
}

std::optional<double> Json::asDouble() const {
    if (!yyjson_is_num(value_)) {
        return std::nullopt;
    }
    return yyjson_get_num(value_);
}

std::optional<std::string_view> Json::asString() const {
    if (!yyjson_is_str(value_)) {
        return std::nullopt;
    }
    return std::string_view(yyjson_get_str(value_),
                            yyjson_get_len(value_));
}

Json Json::get(std::string_view key) const {
    if (!yyjson_is_obj(value_)) {
        return Json();
    }
    return Json(yyjson_obj_getn(value_, key.data(), key.size()));
}

Json Json::at(std::size_t index) const {
    if (!yyjson_is_arr(value_)) {
        return Json();
    }
    return Json(yyjson_arr_get(value_, index));
}

std::size_t Json::size() const {
    if (yyjson_is_arr(value_)) {
        return yyjson_arr_size(value_);
    }
    if (yyjson_is_obj(value_)) {
        return yyjson_obj_size(value_);
    }
    return 0;
}

std::vector<Json> Json::items() const {
    std::vector<Json> result;
    if (!yyjson_is_arr(value_)) {
        return result;
    }
    result.reserve(yyjson_arr_size(value_));
    yyjson_val *item = nullptr;
    std::size_t index = 0;
    std::size_t max = 0;
    yyjson_arr_foreach(value_, index, max, item) {
        result.emplace_back(item);
    }
    return result;
}

std::vector<std::string_view> Json::keys() const {
    std::vector<std::string_view> result;
    if (!yyjson_is_obj(value_)) {
        return result;
    }
    result.reserve(yyjson_obj_size(value_));
    yyjson_val *key = nullptr;
    yyjson_val *value = nullptr;
    std::size_t index = 0;
    std::size_t max = 0;
    yyjson_obj_foreach(value_, index, max, key, value) {
        result.emplace_back(yyjson_get_str(key), yyjson_get_len(key));
    }
    return result;
}

JsonDocument::~JsonDocument() { yyjson_doc_free(doc_); }

JsonDocument::JsonDocument(JsonDocument &&other) noexcept
    : doc_(std::exchange(other.doc_, nullptr)) {}

JsonDocument &JsonDocument::operator=(JsonDocument &&other) noexcept {
    if (this != &other) {
        yyjson_doc_free(doc_);
        doc_ = std::exchange(other.doc_, nullptr);
    }
    return *this;
}

std::optional<JsonDocument> JsonDocument::parse(std::string_view text) {
    yyjson_doc *doc = yyjson_read(text.data(), text.size(), 0);
    if (doc == nullptr) {
        return std::nullopt;
    }
    return JsonDocument(doc);
}

Json JsonDocument::root() const {
    return Json(doc_ == nullptr ? nullptr : yyjson_doc_get_root(doc_));
}

JsonBuilder::JsonBuilder() : doc_(yyjson_mut_doc_new(nullptr)) {}

JsonBuilder::~JsonBuilder() { yyjson_mut_doc_free(doc_); }

JsonBuilder::Value JsonBuilder::null() {
    return Value(yyjson_mut_null(doc_));
}

JsonBuilder::Value JsonBuilder::boolean(bool value) {
    return Value(yyjson_mut_bool(doc_, value));
}

JsonBuilder::Value JsonBuilder::integer(std::int64_t value) {
    return Value(yyjson_mut_int(doc_, value));
}

JsonBuilder::Value JsonBuilder::number(double value) {
    return Value(yyjson_mut_real(doc_, value));
}

JsonBuilder::Value JsonBuilder::string(std::string_view value) {
    return Value(yyjson_mut_strncpy(doc_, value.data(), value.size()));
}

JsonBuilder::Value JsonBuilder::raw(std::string_view fragment) {
    return Value(
        yyjson_mut_rawncpy(doc_, fragment.data(), fragment.size()));
}

JsonBuilder::Value JsonBuilder::array() {
    return Value(yyjson_mut_arr(doc_));
}

JsonBuilder::Value JsonBuilder::object() {
    return Value(yyjson_mut_obj(doc_));
}

JsonBuilder::Value JsonBuilder::copy(Json value) {
    if (!value.valid()) {
        return null();
    }
    return Value(yyjson_val_mut_copy(doc_, value.rawForCopy()));
}

void JsonBuilder::add(Value object, std::string_view key, Value child) {
    yyjson_mut_val *keyValue =
        yyjson_mut_strncpy(doc_, key.data(), key.size());
    yyjson_mut_obj_add(object.raw(), keyValue, child.raw());
}

void JsonBuilder::push(Value array, Value child) {
    yyjson_mut_arr_add_val(array.raw(), child.raw());
}

void JsonBuilder::setRoot(Value root) {
    yyjson_mut_doc_set_root(doc_, root.raw());
}

std::string JsonBuilder::serialize() const {
    std::size_t length = 0;
    char *text = yyjson_mut_write(doc_, 0, &length);
    if (text == nullptr) {
        return "{}";
    }
    std::string result(text, length);
    std::free(text);
    return result;
}

} // namespace freya::lsp
