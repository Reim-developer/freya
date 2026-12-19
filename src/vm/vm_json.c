#include "vm/internal.h"

#include "core/utf8.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* JSON in std: std.json_parse(text) -> Result<JsonValue, string> and
   std.json_stringify(value) -> string over the builtin JsonValue
   enum (Null, Bool, Number(float), String, Array, Object with a
   Map<string, JsonValue> payload, insertion-ordered).
   Parse failures are Err values naming the byte offset, never
   runtime errors. Nesting is capped at 128 in both directions, so
   hostile input, hand-built deep values, and cyclic objects (a map
   containing itself through JsonValue::Object) fail explicitly
   instead of overflowing the C stack or looping forever. Numbers
   are float: integers above 2^53 lose precision, a number that
   overflows float is an Err, and stringifying a non-finite number
   is a runtime error rather than a fabricated null. */

#define FREYA_JSON_MAX_DEPTH 128

enum {
    JSON_NULL = 0,
    JSON_BOOL = 1,
    JSON_NUMBER = 2,
    JSON_STRING = 3,
    JSON_ARRAY = 4,
    JSON_OBJECT = 5
};

static const FreyaEnumDecl *json_decl(FreyaVm *vm) {
    size_t i;
    for (i = 0; i < vm->program->enum_count; i++) {
        if (strcmp(vm->program->enums[i]->name, "JsonValue") == 0) {
            return vm->program->enums[i];
        }
    }
    return NULL;
}

static FreyaValue json_value(FreyaVm *vm, size_t variant,
                             FreyaValue payload) {
    return freya_value_enum(json_decl(vm), variant, payload);
}

/* Growable byte buffer for decoded strings and stringify output. */
typedef struct {
    char *data;
    size_t length;
    size_t capacity;
} Buffer;

static void buffer_push(Buffer *buffer, const char *data, size_t length) {
    if (buffer->length + length > buffer->capacity) {
        size_t capacity = buffer->capacity == 0 ? 64 : buffer->capacity;
        while (capacity < buffer->length + length) {
            capacity *= 2;
        }
        buffer->data =
            (char *)freya_vm_xrealloc(buffer->data, capacity);
        buffer->capacity = capacity;
    }
    memcpy(buffer->data + buffer->length, data, length);
    buffer->length += length;
}

static void buffer_push_char(Buffer *buffer, char c) {
    buffer_push(buffer, &c, 1);
}

typedef struct {
    FreyaVm *vm;
    const char *data;
    size_t length;
    size_t pos;
    const char *error; /* static message, NULL while ok */
    size_t error_pos;
} Parser;

static int parse_fail(Parser *parser, const char *message) {
    if (parser->error == NULL) {
        parser->error = message;
        parser->error_pos = parser->pos;
    }
    return 0;
}

static void skip_space(Parser *parser) {
    while (parser->pos < parser->length) {
        char c = parser->data[parser->pos];
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
            break;
        }
        parser->pos++;
    }
}

static int parse_hex4(Parser *parser, uint32_t *out) {
    uint32_t value = 0;
    int i;
    for (i = 0; i < 4; i++) {
        char c;
        unsigned digit;
        if (parser->pos >= parser->length) {
            return parse_fail(parser, "truncated \\u escape");
        }
        c = parser->data[parser->pos++];
        if (c >= '0' && c <= '9') {
            digit = (unsigned)(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = (unsigned)(c - 'a') + 10;
        } else if (c >= 'A' && c <= 'F') {
            digit = (unsigned)(c - 'A') + 10;
        } else {
            return parse_fail(parser, "invalid hex digit in \\u escape");
        }
        value = value * 16 + digit;
    }
    *out = value;
    return 1;
}

/* Parses a JSON string starting at the opening quote. On success
   returns an owned Freya string value. */
static int parse_string(Parser *parser, FreyaValue *out) {
    Buffer buffer;
    memset(&buffer, 0, sizeof buffer);
    parser->pos++; /* opening quote */
    for (;;) {
        unsigned char c;
        if (parser->pos >= parser->length) {
            free(buffer.data);
            return parse_fail(parser, "unterminated string");
        }
        c = (unsigned char)parser->data[parser->pos++];
        if (c == '"') {
            break;
        }
        if (c < 0x20) {
            free(buffer.data);
            parser->pos--;
            return parse_fail(parser,
                              "unescaped control character in string");
        }
        if (c != '\\') {
            buffer_push_char(&buffer, (char)c);
            continue;
        }
        if (parser->pos >= parser->length) {
            free(buffer.data);
            return parse_fail(parser, "unterminated escape");
        }
        c = (unsigned char)parser->data[parser->pos++];
        switch (c) {
        case '"': buffer_push_char(&buffer, '"'); break;
        case '\\': buffer_push_char(&buffer, '\\'); break;
        case '/': buffer_push_char(&buffer, '/'); break;
        case 'b': buffer_push_char(&buffer, '\b'); break;
        case 'f': buffer_push_char(&buffer, '\f'); break;
        case 'n': buffer_push_char(&buffer, '\n'); break;
        case 'r': buffer_push_char(&buffer, '\r'); break;
        case 't': buffer_push_char(&buffer, '\t'); break;
        case 'u': {
            uint32_t codepoint;
            char encoded[4];
            size_t step;
            if (!parse_hex4(parser, &codepoint)) {
                free(buffer.data);
                return 0;
            }
            if (codepoint >= 0xD800 && codepoint <= 0xDBFF) {
                uint32_t low;
                if (parser->pos + 1 >= parser->length ||
                    parser->data[parser->pos] != '\\' ||
                    parser->data[parser->pos + 1] != 'u') {
                    free(buffer.data);
                    return parse_fail(parser,
                                      "lone high surrogate in "
                                      "\\u escape");
                }
                parser->pos += 2;
                if (!parse_hex4(parser, &low)) {
                    free(buffer.data);
                    return 0;
                }
                if (low < 0xDC00 || low > 0xDFFF) {
                    free(buffer.data);
                    return parse_fail(parser,
                                      "high surrogate not followed "
                                      "by a low surrogate");
                }
                codepoint = 0x10000 + ((codepoint - 0xD800) << 10) +
                            (low - 0xDC00);
            } else if (codepoint >= 0xDC00 && codepoint <= 0xDFFF) {
                free(buffer.data);
                return parse_fail(parser,
                                  "lone low surrogate in \\u escape");
            }
            step = freya_utf8_encode(codepoint, encoded);
            buffer_push(&buffer, encoded, step);
            break;
        }
        default:
            free(buffer.data);
            parser->pos--;
            return parse_fail(parser, "invalid escape in string");
        }
    }
    *out = freya_value_string(buffer.data == NULL ? "" : buffer.data,
                              buffer.length);
    free(buffer.data);
    return 1;
}

static int parse_value(Parser *parser, size_t depth, FreyaValue *out);

static int parse_literal(Parser *parser, const char *word,
                         FreyaValue value, FreyaValue *out) {
    size_t length = strlen(word);
    if (parser->length - parser->pos < length ||
        memcmp(parser->data + parser->pos, word, length) != 0) {
        freya_value_release(value);
        return parse_fail(parser, "invalid literal");
    }
    parser->pos += length;
    *out = value;
    return 1;
}

static int parse_number(Parser *parser, FreyaValue *out) {
    size_t start = parser->pos;
    char *token;
    char *end = NULL;
    double number;
    if (parser->pos < parser->length &&
        parser->data[parser->pos] == '-') {
        parser->pos++;
    }
    if (parser->pos >= parser->length) {
        return parse_fail(parser, "invalid number");
    }
    if (parser->data[parser->pos] == '0') {
        parser->pos++;
    } else if (parser->data[parser->pos] >= '1' &&
               parser->data[parser->pos] <= '9') {
        while (parser->pos < parser->length &&
               parser->data[parser->pos] >= '0' &&
               parser->data[parser->pos] <= '9') {
            parser->pos++;
        }
    } else {
        return parse_fail(parser, "invalid number");
    }
    if (parser->pos < parser->length &&
        parser->data[parser->pos] == '.') {
        parser->pos++;
        if (parser->pos >= parser->length ||
            parser->data[parser->pos] < '0' ||
            parser->data[parser->pos] > '9') {
            return parse_fail(parser,
                              "invalid number: digit required after "
                              "decimal point");
        }
        while (parser->pos < parser->length &&
               parser->data[parser->pos] >= '0' &&
               parser->data[parser->pos] <= '9') {
            parser->pos++;
        }
    }
    if (parser->pos < parser->length &&
        (parser->data[parser->pos] == 'e' ||
         parser->data[parser->pos] == 'E')) {
        parser->pos++;
        if (parser->pos < parser->length &&
            (parser->data[parser->pos] == '+' ||
             parser->data[parser->pos] == '-')) {
            parser->pos++;
        }
        if (parser->pos >= parser->length ||
            parser->data[parser->pos] < '0' ||
            parser->data[parser->pos] > '9') {
            return parse_fail(parser,
                              "invalid number: digit required in "
                              "exponent");
        }
        while (parser->pos < parser->length &&
               parser->data[parser->pos] >= '0' &&
               parser->data[parser->pos] <= '9') {
            parser->pos++;
        }
    }
    token = (char *)freya_vm_xrealloc(NULL, parser->pos - start + 1);
    memcpy(token, parser->data + start, parser->pos - start);
    token[parser->pos - start] = '\0';
    number = strtod(token, &end);
    {
        int valid = end != NULL && *end == '\0' && isfinite(number);
        free(token);
        if (!valid) {
            parser->pos = start;
            return parse_fail(parser, "number is out of float range");
        }
    }
    *out = json_value(parser->vm, JSON_NUMBER,
                      freya_value_float(number));
    return 1;
}

static int parse_array(Parser *parser, size_t depth, FreyaValue *out) {
    FreyaValue *items = NULL;
    size_t count = 0;
    size_t capacity = 0;
    FreyaValue array;
    size_t i;
    parser->pos++; /* [ */
    skip_space(parser);
    if (parser->pos < parser->length &&
        parser->data[parser->pos] == ']') {
        parser->pos++;
        *out = json_value(parser->vm, JSON_ARRAY, freya_value_array(0));
        return 1;
    }
    for (;;) {
        FreyaValue element;
        if (!parse_value(parser, depth + 1, &element)) {
            for (i = 0; i < count; i++) {
                freya_value_release(items[i]);
            }
            free(items);
            return 0;
        }
        if (count == capacity) {
            capacity = capacity == 0 ? 8 : capacity * 2;
            items = (FreyaValue *)freya_vm_xrealloc(
                items, capacity * sizeof *items);
        }
        items[count++] = element;
        skip_space(parser);
        if (parser->pos < parser->length &&
            parser->data[parser->pos] == ',') {
            parser->pos++;
            continue;
        }
        if (parser->pos < parser->length &&
            parser->data[parser->pos] == ']') {
            parser->pos++;
            break;
        }
        for (i = 0; i < count; i++) {
            freya_value_release(items[i]);
        }
        free(items);
        return parse_fail(parser, "expected ',' or ']' in array");
    }
    array = freya_value_array(count);
    for (i = 0; i < count; i++) {
        array.array->items[i] = items[i];
    }
    free(items);
    *out = json_value(parser->vm, JSON_ARRAY, array);
    return 1;
}

static int parse_object(Parser *parser, size_t depth, FreyaValue *out) {
    FreyaValue map = freya_vm_map_new();
    parser->pos++; /* { */
    skip_space(parser);
    if (parser->pos < parser->length &&
        parser->data[parser->pos] == '}') {
        parser->pos++;
        *out = json_value(parser->vm, JSON_OBJECT, map);
        return 1;
    }
    for (;;) {
        FreyaValue key;
        FreyaValue value;
        skip_space(parser);
        if (parser->pos >= parser->length ||
            parser->data[parser->pos] != '"') {
            freya_value_release(map);
            return parse_fail(parser,
                              "expected a string key in object");
        }
        if (!parse_string(parser, &key)) {
            freya_value_release(map);
            return 0;
        }
        skip_space(parser);
        if (parser->pos >= parser->length ||
            parser->data[parser->pos] != ':') {
            freya_value_release(key);
            freya_value_release(map);
            return parse_fail(parser, "expected ':' in object");
        }
        parser->pos++;
        if (!parse_value(parser, depth + 1, &value)) {
            freya_value_release(key);
            freya_value_release(map);
            return 0;
        }
        freya_vm_map_insert_owned(&map, key, value);
        skip_space(parser);
        if (parser->pos < parser->length &&
            parser->data[parser->pos] == ',') {
            parser->pos++;
            continue;
        }
        if (parser->pos < parser->length &&
            parser->data[parser->pos] == '}') {
            parser->pos++;
            break;
        }
        freya_value_release(map);
        return parse_fail(parser, "expected ',' or '}' in object");
    }
    *out = json_value(parser->vm, JSON_OBJECT, map);
    return 1;
}

static int parse_value(Parser *parser, size_t depth, FreyaValue *out) {
    char c;
    skip_space(parser);
    if (parser->pos >= parser->length) {
        return parse_fail(parser, "unexpected end of JSON input");
    }
    c = parser->data[parser->pos];
    if ((c == '{' || c == '[') && depth >= FREYA_JSON_MAX_DEPTH) {
        return parse_fail(parser, "JSON nesting is deeper than 128");
    }
    if (c == '{') {
        return parse_object(parser, depth, out);
    }
    if (c == '[') {
        return parse_array(parser, depth, out);
    }
    if (c == '"') {
        FreyaValue text;
        if (!parse_string(parser, &text)) {
            return 0;
        }
        *out = json_value(parser->vm, JSON_STRING, text);
        return 1;
    }
    if (c == 't') {
        return parse_literal(
            parser, "true",
            json_value(parser->vm, JSON_BOOL, freya_value_bool(1)), out);
    }
    if (c == 'f') {
        return parse_literal(
            parser, "false",
            json_value(parser->vm, JSON_BOOL, freya_value_bool(0)), out);
    }
    if (c == 'n') {
        return parse_literal(parser, "null",
                             json_value(parser->vm, JSON_NULL,
                                        freya_value_void()),
                             out);
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        return parse_number(parser, out);
    }
    return parse_fail(parser, "unexpected character in JSON input");
}

FreyaValue freya_vm_json_parse(FreyaVm *vm, size_t result_enum_index,
                               FreyaValue text) {
    Parser parser;
    FreyaValue value;
    FreyaValue result;
    parser.vm = vm;
    parser.data = text.string->data;
    parser.length = text.string->length;
    parser.pos = 0;
    parser.error = NULL;
    parser.error_pos = 0;
    if (parse_value(&parser, 0, &value)) {
        skip_space(&parser);
        if (parser.pos != parser.length) {
            freya_value_release(value);
            parse_fail(&parser,
                       "trailing characters after the JSON value");
        } else {
            result = freya_value_enum(
                vm->program->enums[result_enum_index], 0, value);
            freya_value_release(text);
            return result;
        }
    }
    {
        char message[192];
        snprintf(message, sizeof message,
                 "invalid JSON at byte %zu: %s", parser.error_pos,
                 parser.error == NULL ? "parse error" : parser.error);
        result = freya_value_enum(
            vm->program->enums[result_enum_index], 1,
            freya_value_string(message, strlen(message)));
    }
    freya_value_release(text);
    return result;
}

static int stringify_value(FreyaVm *vm, const FreyaValue *value,
                           size_t depth, Buffer *out, FreyaSpan span);

static void stringify_string(const FreyaValue *value, Buffer *out) {
    size_t i;
    buffer_push_char(out, '"');
    for (i = 0; i < value->string->length; i++) {
        unsigned char c = (unsigned char)value->string->data[i];
        switch (c) {
        case '"': buffer_push(out, "\\\"", 2); break;
        case '\\': buffer_push(out, "\\\\", 2); break;
        case '\b': buffer_push(out, "\\b", 2); break;
        case '\f': buffer_push(out, "\\f", 2); break;
        case '\n': buffer_push(out, "\\n", 2); break;
        case '\r': buffer_push(out, "\\r", 2); break;
        case '\t': buffer_push(out, "\\t", 2); break;
        default:
            if (c < 0x20) {
                char escape[8];
                snprintf(escape, sizeof escape, "\\u%04x", c);
                buffer_push(out, escape, 6);
            } else {
                buffer_push_char(out, (char)c);
            }
            break;
        }
    }
    buffer_push_char(out, '"');
}

static int stringify_value(FreyaVm *vm, const FreyaValue *value,
                           size_t depth, Buffer *out, FreyaSpan span) {
    const FreyaValue *payload = value->enum_payload;
    size_t i;
    if ((value->enum_variant == JSON_ARRAY ||
         value->enum_variant == JSON_OBJECT) &&
        depth >= FREYA_JSON_MAX_DEPTH) {
        freya_vm_runtime_error(
            vm, span,
            "JSON value is nested deeper than 128 (or cyclic) and "
            "cannot be stringified");
        return 0;
    }
    switch (value->enum_variant) {
    case JSON_NULL:
        buffer_push(out, "null", 4);
        return 1;
    case JSON_BOOL:
        if (payload->bool_value) {
            buffer_push(out, "true", 4);
        } else {
            buffer_push(out, "false", 5);
        }
        return 1;
    case JSON_NUMBER: {
        char number[64];
        if (!isfinite(payload->float_value)) {
            freya_vm_runtime_error(
                vm, span,
                "cannot stringify a non-finite JSON number");
            return 0;
        }
        if (payload->float_value == trunc(payload->float_value) &&
            fabs(payload->float_value) <= 9007199254740992.0) {
            /* Integral values print as integers, exactly. */
            snprintf(number, sizeof number, "%.0f",
                     payload->float_value);
        } else {
            snprintf(number, sizeof number, "%.15g",
                     payload->float_value);
        }
        buffer_push(out, number, strlen(number));
        return 1;
    }
    case JSON_STRING:
        stringify_string(payload, out);
        return 1;
    case JSON_ARRAY:
        buffer_push_char(out, '[');
        for (i = 0; i < payload->array->length; i++) {
            if (i > 0) {
                buffer_push_char(out, ',');
            }
            if (!stringify_value(vm, &payload->array->items[i],
                                 depth + 1, out, span)) {
                return 0;
            }
        }
        buffer_push_char(out, ']');
        return 1;
    case JSON_OBJECT: {
        size_t count = freya_vm_map_count(payload);
        const FreyaValue *entries = freya_vm_map_entries(payload);
        buffer_push_char(out, '{');
        for (i = 0; i < count; i++) {
            if (i > 0) {
                buffer_push_char(out, ',');
            }
            stringify_string(&entries[i * 2], out);
            buffer_push_char(out, ':');
            if (!stringify_value(vm, &entries[i * 2 + 1], depth + 1,
                                 out, span)) {
                return 0;
            }
        }
        buffer_push_char(out, '}');
        return 1;
    }
    default:
        freya_vm_runtime_error(vm, span, "invalid JsonValue variant");
        return 0;
    }
}

FreyaValue freya_vm_json_stringify(FreyaVm *vm, FreyaValue value,
                                   FreyaSpan span) {
    Buffer out;
    FreyaValue result;
    memset(&out, 0, sizeof out);
    if (!stringify_value(vm, &value, 0, &out, span)) {
        free(out.data);
        freya_value_release(value);
        return freya_value_string("", 0);
    }
    result = freya_value_string(out.data == NULL ? "" : out.data,
                                out.length);
    free(out.data);
    freya_value_release(value);
    return result;
}
