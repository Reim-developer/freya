#include "vm/internal.h"

#include "core/alloc.h"
#include "core/utf8.h"
#include "yyjson.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* JSON in std: json.parse(text) returns Result OF JsonValue AND string and
   json.stringify(value) returns string over the builtin JsonValue
   enum (Null, Boolean, Number(float), String, Array, Object with a
   Map OF string AND JsonValue payload, insertion-ordered).

   Parsing and writing are yyjson (a Bzlmod dependency, never
   copied source); this file is the thin wrapper that preserves
   Freya semantics around it:

   - Nesting is capped at 128 in both directions, so hostile
     input, hand-built deep values, and cyclic objects (a map
     containing itself through JsonValue::Object) fail explicitly
     instead of overflowing the C stack or looping forever.
     yyjson itself accepts far deeper input, so conversion
     tracks the container depth, stops past the cap, and only
     then does the wrapper scan for the first bracket past
     the cap and report its byte offset; a syntax error
     before that offset still wins.
   - Duplicate object keys take the last value at the first
     position, because conversion inserts into the Freya map.
   - Object keys are interned in a per-parse cache keyed by
     the decoded key bytes: a repeated-shape document (an
     array of API objects) allocates one string per distinct
     key, and every later occurrence retains that shared
     string instead of allocating and copying its own. The
     cache holds one reference per distinct key and releases
     them all when the parse ends, so nothing outlives the
     parse except the keys the result itself holds. Escaped
     and literal spellings of one key decode to the same
     bytes and therefore intern to the same string.
   - Numbers are float: integers above 2^53 lose precision, a
     number that overflows float is a Failure, -0 keeps its sign,
     and stringifying a non-finite number is a runtime error
     rather than a fabricated null. Integral numbers stringify as
     integers and other numbers with %.15g, exactly as before;
     the formatted text is handed to yyjson as a raw value.
   - Invalid UTF-8 is an explicit Failure naming the byte offset,
     and it outranks every other failure. Freya strings are
     valid UTF-8 by construction, so this is defense in depth
     at the native boundary. yyjson parses first: it validates
     UTF-8 in strings strictly (overlong forms, encoded
     surrogates, and values past U+10FFFF are all rejected)
     and rejects non-ASCII bytes outside strings, so a
     successful parse is valid UTF-8 throughout and needs no
     scan. The wrapper scans the input only after a yyjson
     failure or a document nested past the cap, where the
     scans recover the exact offsets and precedence the
     pre-scan order produced.
   - Parse failures are Failure values in the form
     "invalid JSON at byte N: <message>", never runtime errors.
     The message is yyjson's diagnostic, except where the wrapper
     owns the rule (depth, UTF-8, float range, trailing content,
     empty input) and names it in Freya's words. */

#define FREYA_JSON_MAX_DEPTH 128

enum {
    JSON_NULL = 0,
    JSON_BOOLEAN = 1,
    JSON_NUMBER = 2,
    JSON_STRING = 3,
    JSON_ARRAY = 4,
    JSON_OBJECT = 5
};

static const FreyaIrEnumDecl *json_decl(FreyaVm *vm) {
    size_t i;
    for (i = 0; i < vm->program->enum_count; i++) {
        if (strcmp(vm->program->enums[i]->name, "JsonValue") == 0) {
            return vm->program->enums[i];
        }
    }
    return NULL;
}

/* The JsonValue declaration is resolved once per parse and
   threaded through conversion: resolving it per value scanned
   every enum declaration with strcmp for every scalar in the
   document. */
static FreyaValue json_value(const FreyaIrEnumDecl *decl, size_t variant,
                             FreyaValue payload) {
    return freya_value_enum(decl, variant, payload);
}

/* Per-parse object-key cache: open addressing over the decoded
   key bytes, linear probing, grown at load factor 0.7 like the
   map itself. The first 32 slots live on the stack, so the
   common repeated-shape document never allocates the table;
   only a document with more distinct keys moves it to the
   heap. An entry owns one reference to its key string; a hit
   returns a retained reference to that shared string. */
#define JSON_KEY_CACHE_STACK_SLOTS 32

typedef struct {
    uint64_t hash;
    FreyaValue key; /* string, or void for an empty slot */
} JsonKeyCacheEntry;

typedef struct {
    JsonKeyCacheEntry *entries;
    JsonKeyCacheEntry stack_entries[JSON_KEY_CACHE_STACK_SLOTS];
    size_t capacity;
    size_t count;
} JsonKeyCache;

static uint64_t json_key_hash_mix(uint64_t hash) {
    hash ^= hash >> 30;
    hash *= UINT64_C(0xBF58476D1CE4E5B9);
    hash ^= hash >> 27;
    hash *= UINT64_C(0x94D049BB133111EB);
    hash ^= hash >> 31;
    return hash;
}

/* Word-at-a-time hash of the key bytes, in the same shape as
   the map hash in vm_collection.c: overlapping head and tail
   loads cover short keys without reading outside
   data[0..length), and the splitmix64 finalizer avalanches
   the low bits the slot mask consumes. */
static uint64_t json_key_hash(const char *data, size_t length) {
    uint64_t hash = UINT64_C(0xCBF29CE484222325) ^
                    (uint64_t)length *
                        UINT64_C(0x9E3779B97F4A7C15);
    if (length >= 16) {
        size_t at = 0;
        while (at + 16 <= length) {
            uint64_t head;
            uint64_t tail;
            memcpy(&head, data + at, sizeof head);
            memcpy(&tail, data + at + 8, sizeof tail);
            hash = json_key_hash_mix(hash ^ head);
            hash ^= tail;
            at += 16;
        }
        if (at < length) {
            uint64_t tail;
            memcpy(&tail, data + length - 8, sizeof tail);
            hash ^= tail;
        }
    } else if (length >= 8) {
        uint64_t head;
        uint64_t tail;
        memcpy(&head, data, sizeof head);
        memcpy(&tail, data + length - 8, sizeof tail);
        hash = json_key_hash_mix(hash ^ head);
        hash ^= tail;
    } else if (length >= 4) {
        uint32_t head;
        uint32_t tail;
        memcpy(&head, data, sizeof head);
        memcpy(&tail, data + length - 4, sizeof tail);
        hash ^= ((uint64_t)head << 32) | (uint64_t)tail;
    } else if (length > 0) {
        hash ^= ((uint64_t)(unsigned char)data[0] << 16) |
                ((uint64_t)(unsigned char)data[length / 2] << 8) |
                (uint64_t)(unsigned char)data[length - 1];
    }
    return json_key_hash_mix(hash);
}

static void json_key_cache_init(JsonKeyCache *cache) {
    memset(cache->stack_entries, 0, sizeof cache->stack_entries);
    cache->entries = cache->stack_entries;
    cache->capacity = JSON_KEY_CACHE_STACK_SLOTS;
    cache->count = 0;
}

static void json_key_cache_grow(JsonKeyCache *cache) {
    size_t capacity = cache->capacity * 2;
    JsonKeyCacheEntry *entries = (JsonKeyCacheEntry *)freya_xmalloc(
        capacity * sizeof *entries);
    size_t mask = capacity - 1;
    size_t i;
    memset(entries, 0, capacity * sizeof *entries);
    for (i = 0; i < cache->capacity; i++) {
        JsonKeyCacheEntry entry = cache->entries[i];
        size_t at;
        if (entry.key.kind == FREYA_TYPE_VOID) {
            continue;
        }
        at = (size_t)entry.hash & mask;
        while (entries[at].key.kind != FREYA_TYPE_VOID) {
            at = (at + 1) & mask;
        }
        entries[at] = entry;
    }
    if (cache->entries != cache->stack_entries) {
        free(cache->entries);
    }
    cache->entries = entries;
    cache->capacity = capacity;
}

/* The interned key for these bytes as an owned reference: the
   shared string retained on a hit, a fresh string the cache
   also retains on a miss. */
static FreyaValue json_intern_key(JsonKeyCache *cache,
                                  const char *data, size_t length) {
    uint64_t hash;
    size_t mask;
    size_t at;
    if ((cache->count + 1) * 10 > cache->capacity * 7) {
        json_key_cache_grow(cache);
    }
    hash = json_key_hash(data, length);
    mask = cache->capacity - 1;
    at = (size_t)hash & mask;
    for (;;) {
        JsonKeyCacheEntry *entry = &cache->entries[at];
        if (entry->key.kind == FREYA_TYPE_VOID) {
            entry->hash = hash;
            entry->key = freya_value_string(data, length);
            cache->count++;
            return freya_value_retain(entry->key);
        }
        if (entry->hash == hash &&
            entry->key.string->length == length &&
            memcmp(entry->key.string->data, data, length) == 0) {
            return freya_value_retain(entry->key);
        }
        at = (at + 1) & mask;
    }
}

static void json_key_cache_release(JsonKeyCache *cache) {
    size_t i;
    for (i = 0; i < cache->capacity; i++) {
        if (cache->entries[i].key.kind != FREYA_TYPE_VOID) {
            freya_value_release(cache->entries[i].key);
        }
    }
    if (cache->entries != cache->stack_entries) {
        free(cache->entries);
    }
}

static FreyaValue parse_error(FreyaVm *vm, size_t result_enum_index,
                              size_t offset, const char *message) {
    char text[256];
    snprintf(text, sizeof text, "invalid JSON at byte %zu: %s",
             offset, message);
    return freya_value_enum(vm->program->enums[result_enum_index], 1,
                            freya_value_string(text, strlen(text)));
}

/* The two whole-input classification scans. Each counts
   itself in the VM stats, so a test can prove the happy path
   runs neither without measuring time. */
static void count_input_scan(FreyaVm *vm) {
    if (vm->stats != NULL) {
        vm->stats->json_input_scans++;
    }
}

static size_t utf8_invalid_offset(FreyaVm *vm, const char *data,
                                  size_t length) {
    count_input_scan(vm);
    return freya_utf8_invalid_offset(data, length);
}

/* Byte offset of the first '[' or '{' that nests deeper than the
   cap, ignoring brackets inside strings, or (size_t)-1. The scan
   is purely lexical: it does not judge whether the brackets are
   otherwise well-formed, which is yyjson's job. */
static size_t depth_exceeded_offset(FreyaVm *vm, const char *data,
                                   size_t length) {
    count_input_scan(vm);
    size_t depth = 0;
    size_t i;
    int in_string = 0;
    int escaped = 0;
    for (i = 0; i < length; i++) {
        char c = data[i];
        if (in_string) {
            if (escaped) {
                escaped = 0;
            } else if (c == '\\') {
                escaped = 1;
            } else if (c == '"') {
                in_string = 0;
            }
            continue;
        }
        if (c == '"') {
            in_string = 1;
        } else if (c == '[' || c == '{') {
            depth++;
            if (depth > FREYA_JSON_MAX_DEPTH) {
                return i;
            }
        } else if ((c == ']' || c == '}') && depth > 0) {
            depth--;
        }
    }
    return (size_t)-1;
}

/* Converts one yyjson value. Depth is the number of
   containers enclosing the value; a container at depth 128
   would nest to 129, past the cap, so conversion stops
   there, sets *too_deep, and returns a placeholder the
   caller releases with the partial result. Sibling
   conversion stops at the same point, so the partial result
   is always a well-formed value that releases normally:
   unfilled array slots are void and uninserted object
   entries never entered the map. */
static FreyaValue convert_value(const FreyaIrEnumDecl *decl,
                                JsonKeyCache *keys,
                                yyjson_val *value, size_t depth,
                                int *too_deep) {
    if (yyjson_is_null(value)) {
        return json_value(decl, JSON_NULL, freya_value_void());
    }
    if (yyjson_is_bool(value)) {
        return json_value(decl, JSON_BOOLEAN,
                          freya_value_boolean(yyjson_get_bool(value)));
    }
    if (yyjson_is_num(value)) {
        double number = yyjson_get_num(value);
        /* yyjson reads -0 as a signed zero integer; get_num drops
           the sign, so restore it. */
        if (number == 0.0 && yyjson_is_sint(value) &&
            yyjson_get_sint(value) == 0) {
            number = -0.0;
        }
        return json_value(decl, JSON_NUMBER, freya_value_float(number));
    }
    if (yyjson_is_str(value)) {
        return json_value(
            decl, JSON_STRING,
            freya_value_string(yyjson_get_str(value),
                               yyjson_get_len(value)));
    }
    if (depth >= FREYA_JSON_MAX_DEPTH) {
        /* Only containers reach this check with depth at the
           cap in a document yyjson accepted; scalars return
           above at any depth their containers allowed. */
        *too_deep = 1;
        return json_value(decl, JSON_NULL, freya_value_void());
    }
    if (yyjson_is_arr(value)) {
        size_t count = yyjson_arr_size(value);
        FreyaValue array = freya_value_array(count);
        size_t index;
        size_t max;
        yyjson_val *element;
        yyjson_arr_foreach(value, index, max, element) {
            array.array->items[index] = convert_value(
                decl, keys, element, depth + 1, too_deep);
            if (*too_deep) {
                break;
            }
        }
        return json_value(decl, JSON_ARRAY, array);
    }
    /* Object: insertion into the Freya map gives duplicate keys
       the last value at the first position. */
    {
        FreyaValue map =
            freya_vm_map_new_sized(yyjson_obj_size(value));
        size_t index;
        size_t max;
        yyjson_val *key;
        yyjson_val *element;
        yyjson_obj_foreach(value, index, max, key, element) {
            FreyaValue converted = convert_value(
                decl, keys, element, depth + 1, too_deep);
            if (*too_deep) {
                freya_value_release(converted);
                break;
            }
            freya_vm_map_insert_owned(
                &map,
                json_intern_key(keys, yyjson_get_str(key),
                                yyjson_get_len(key)),
                converted);
        }
        return json_value(decl, JSON_OBJECT, map);
    }
}

FreyaValue freya_vm_json_parse(FreyaVm *vm, size_t result_enum_index,
                               FreyaValue text) {
    const char *data = text.string->data;
    size_t length = text.string->length;
    yyjson_read_err error;
    yyjson_doc *doc;
    FreyaValue result;
    /* yyjson parses first. The UTF-8 and depth scans run only
       on the failure paths below, where they reproduce the
       offsets and precedence of scanning before the parse:
       invalid UTF-8 outranks every other failure, and the
       depth cap outranks a yyjson failure at or after the
       first bracket past the cap. A successful parse is
       valid UTF-8 throughout (yyjson validates strings and
       rejects non-ASCII bytes elsewhere), and conversion
       itself detects nesting past the cap, so the happy path
       scans nothing. */
    memset(&error, 0, sizeof error);
    doc = yyjson_read_opts((char *)data, length, 0, NULL, &error);
    if (doc == NULL) {
        const char *message = error.msg;
        size_t offset = error.pos;
        size_t utf8_offset = utf8_invalid_offset(vm, data, length);
        size_t depth_offset;
        size_t i;
        int empty = 1;
        if (utf8_offset != (size_t)-1) {
            result = parse_error(
                vm, result_enum_index, utf8_offset,
                "invalid UTF-8 encoding in JSON input");
            freya_value_release(text);
            return result;
        }
        depth_offset = depth_exceeded_offset(vm, data, length);
        for (i = 0; i < length; i++) {
            if (data[i] != ' ' && data[i] != '\t' && data[i] != '\n' &&
                data[i] != '\r') {
                empty = 0;
                break;
            }
        }
        if (depth_offset != (size_t)-1 && offset >= depth_offset) {
            offset = depth_offset;
            message = "JSON nesting is deeper than 128";
        } else if (empty) {
            offset = length;
            message = "unexpected end of JSON input";
        } else if (error.code == YYJSON_READ_ERROR_INVALID_NUMBER &&
                   message != NULL &&
                   strstr(message, "infinity") != NULL) {
            message = "number is out of float range";
        } else if (error.code ==
                   YYJSON_READ_ERROR_UNEXPECTED_CONTENT) {
            message = "trailing characters after the JSON value";
        }
        result = parse_error(vm, result_enum_index, offset,
                             message == NULL ? "parse error" : message);
        freya_value_release(text);
        return result;
    }
    {
        JsonKeyCache keys;
        FreyaValue converted;
        int too_deep = 0;
        json_key_cache_init(&keys);
        converted = convert_value(json_decl(vm), &keys,
                                  yyjson_doc_get_root(doc), 0,
                                  &too_deep);
        json_key_cache_release(&keys);
        if (too_deep) {
            /* The document parsed but nests past the cap.
               Invalid UTF-8 still outranks the depth cap, and
               the depth scan names the first bracket past it;
               that bracket exists because conversion met the
               container it opens. */
            size_t utf8_offset =
                utf8_invalid_offset(vm, data, length);
            size_t depth_offset;
            freya_value_release(converted);
            yyjson_doc_free(doc);
            if (utf8_offset != (size_t)-1) {
                result = parse_error(
                    vm, result_enum_index, utf8_offset,
                    "invalid UTF-8 encoding in JSON input");
                freya_value_release(text);
                return result;
            }
            depth_offset = depth_exceeded_offset(vm, data, length);
            result = parse_error(
                vm, result_enum_index,
                depth_offset == (size_t)-1 ? 0 : depth_offset,
                "JSON nesting is deeper than 128");
            freya_value_release(text);
            return result;
        }
        result = freya_value_enum(
            vm->program->enums[result_enum_index], 0, converted);
    }
    yyjson_doc_free(doc);
    freya_value_release(text);
    return result;
}

static yyjson_mut_val *build_value(FreyaVm *vm, yyjson_mut_doc *doc,
                                   const FreyaValue *value, size_t depth,
                                   FreyaSpan span) {
    const FreyaValue *payload = value->enum_payload;
    size_t i;
    if ((value->enum_variant == JSON_ARRAY ||
         value->enum_variant == JSON_OBJECT) &&
        depth >= FREYA_JSON_MAX_DEPTH) {
        freya_vm_runtime_error(
            vm, span, FREYA_DIAG_RUNTIME_CONVERSION,
            "JSON value is nested deeper than 128 (or cyclic) and "
            "cannot be stringified");
        return NULL;
    }
    switch (value->enum_variant) {
    case JSON_NULL:
        return yyjson_mut_null(doc);
    case JSON_BOOLEAN:
        return yyjson_mut_bool(doc, payload->boolean_value != 0);
    case JSON_NUMBER: {
        char number[64];
        if (!isfinite(payload->float_value)) {
            freya_vm_runtime_error(
                vm, span, FREYA_DIAG_RUNTIME_CONVERSION,
                "cannot stringify a non-finite JSON number");
            return NULL;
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
        return yyjson_mut_rawncpy(doc, number, strlen(number));
    }
    case JSON_STRING:
        return yyjson_mut_strncpy(doc, payload->string->data,
                                  payload->string->length);
    case JSON_ARRAY: {
        yyjson_mut_val *array = yyjson_mut_arr(doc);
        for (i = 0; i < payload->array->length; i++) {
            yyjson_mut_val *element = build_value(
                vm, doc, &payload->array->items[i], depth + 1, span);
            if (element == NULL ||
                !yyjson_mut_arr_add_val(array, element)) {
                return NULL;
            }
        }
        return array;
    }
    case JSON_OBJECT: {
        yyjson_mut_val *object = yyjson_mut_obj(doc);
        size_t count = freya_vm_map_count(payload);
        const FreyaValue *entries = freya_vm_map_entries(payload);
        for (i = 0; i < count; i++) {
            yyjson_mut_val *key = yyjson_mut_strncpy(
                doc, entries[i * 2].string->data,
                entries[i * 2].string->length);
            yyjson_mut_val *element = build_value(
                vm, doc, &entries[i * 2 + 1], depth + 1, span);
            if (key == NULL || element == NULL ||
                !yyjson_mut_obj_add(object, key, element)) {
                return NULL;
            }
        }
        return object;
    }
    default:
        freya_vm_runtime_error(vm, span,
            FREYA_DIAG_RUNTIME_INVALID, "invalid JsonValue variant");
        return NULL;
    }
}

FreyaValue freya_vm_json_stringify(FreyaVm *vm, FreyaValue value,
                                   FreyaSpan span) {
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root;
    yyjson_write_err error;
    size_t length = 0;
    char *text;
    FreyaValue result;
    if (doc == NULL) {
        freya_vm_runtime_error(vm, span,
            FREYA_DIAG_RUNTIME_RESOURCE, "out of memory");
        freya_value_release(value);
        return freya_value_string("", 0);
    }
    root = build_value(vm, doc, &value, 0, span);
    if (root == NULL) {
        yyjson_mut_doc_free(doc);
        freya_value_release(value);
        return freya_value_string("", 0);
    }
    yyjson_mut_doc_set_root(doc, root);
    memset(&error, 0, sizeof error);
    text = yyjson_mut_write_opts(doc, 0, NULL, &length, &error);
    yyjson_mut_doc_free(doc);
    if (text == NULL) {
        freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_CONVERSION,
                               "cannot stringify JSON value");
        freya_value_release(value);
        return freya_value_string("", 0);
    }
    result = freya_value_string(text, length);
    free(text);
    freya_value_release(value);
    return result;
}
