#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/value.h"
#include "vm/internal.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: JSON conversion paid full ownership costs per
   node. Every Null and Boolean allocated an enum payload slot
   (a 60000-scalar document allocated and released 60000 slots,
   most through malloc/free past the 64-entry pool), every
   object key was hashed twice (once for the intern cache
   under one seed, once for the map under another) and its
   bucket chain probed twice (once to find, once to place),
   and a small object zeroed 16 buckets whatever its size.
   Conversion now carries Null, Boolean, and Number payloads
   inline in the enum value, hashes each key once
   with the map's own string hash and hands that hash to a
   single-probe insert, and presizes the map exactly to the
   object's entry count.
   The teeth are counters, not clocks: total allocations over
   a 1000-scalar parse, the string-key hash count over a
   2000-key object (exactly one per key occurrence), and the
   bucket probe count over the same object (one chain walk
   per insert; the old find-then-place walk examines roughly
   twice as many slots and cannot meet the bound). The cases
   around them lock what the inline payload must not change: duplicate
   and escaped keys, mutation independence between values
   and between parses, retain/release of an inline payload,
   materializing a private slot before a write, an inline
   payload inside a collected cycle, and cleanup of a
   partial conversion past the depth cap. */

static const char *SOURCE =
    "FROM std IMPORT json\n"
    "PRIVATE FUNCTION show(IMMUTABLE VALUE text: string) RETURNS IMMUTABLE VALUE void:\n"
    "\tMATCH json::parse(text):\n"
    "\t\tCASE Success(IMMUTABLE VALUE value):\n"
    "\t\t\tprint(json::stringify(value))\n"
    "\t\tEND\n"
    "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
    "\t\t\tprint(message)\n"
    "\t\tEND\n"
    "\tEND\n"
    "END FUNCTION show\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    /* Duplicate keys, one escaped: last value, first
       position, among inline scalars. */
    "\tshow(\"{{\\\"a\\\": true, \\\"b\\\": null, "
    "\\\"\\\\u0061\\\": false}\")\n"
    /* Mutation independence: two parses of one document,
       one mutated through its array, the other untouched;
       the same for an object mutated through its map. */
    "\tIMMUTABLE VALUE VARIABLE first: JsonValue = "
    "json::parse(\"[true,false,null,true]\") OTHERWISE ERROR\n"
    "\tIMMUTABLE VALUE VARIABLE second: JsonValue = "
    "json::parse(\"[true,false,null,true]\") OTHERWISE ERROR\n"
    "\tMATCH first:\n"
    "\t\tCASE JsonValue::Array(IMMUTABLE VALUE items):\n"
    "\t\t\tMUTABLE VALUE VARIABLE mutable_items: "
    "ARRAY OF JsonValue = items\n"
    "\t\t\tBIND JsonValue::Boolean(FALSE) "
    "TO mutable_items AT 0\n"
    "\t\t\tBIND JsonValue::Number(7.0) "
    "TO mutable_items AT 3\n"
    "\t\t\tprint(json::stringify("
    "JsonValue::Array(mutable_items)))\n"
    "\t\tEND\n"
    "\t\tCASE _:\n"
    "\t\t\tprint(\"not array\")\n"
    "\t\tEND\n"
    "\tEND\n"
    "\tprint(json::stringify(second))\n"
    "\tIMMUTABLE VALUE VARIABLE object: JsonValue = json::parse("
    "\"{{\\\"a\\\":true,\\\"b\\\":true}\") OTHERWISE ERROR\n"
    "\tMATCH object:\n"
    "\t\tCASE JsonValue::Object(IMMUTABLE VALUE fields):\n"
    "\t\t\tMUTABLE VALUE VARIABLE mutable_fields: "
    "Map OF string TO JsonValue = fields\n"
    "\t\t\tmutable_fields.insert(\"a\", "
    "JsonValue::Boolean(FALSE))\n"
    "\t\t\tmutable_fields.insert(\"c\", JsonValue::Null)\n"
    "\t\t\tprint(json::stringify("
    "JsonValue::Object(mutable_fields)))\n"
    "\t\tEND\n"
    "\t\tCASE _:\n"
    "\t\t\tprint(\"not object\")\n"
    "\t\tEND\n"
    "\tEND\n"
    /* A parsed Boolean inside a reference cycle: the
       collector must reclaim the cycle without pooling
       the inline payload bits. */
    "\tIMMUTABLE VALUE VARIABLE parsed: JsonValue = json::parse("
    "\"{{\\\"flag\\\":true,\\\"off\\\":false,"
    "\\\"none\\\":null}\") OTHERWISE ERROR\n"
    "\tMATCH parsed:\n"
    "\t\tCASE JsonValue::Object(IMMUTABLE VALUE fields):\n"
    "\t\t\tMUTABLE VALUE VARIABLE cycle: "
    "Map OF string TO JsonValue = fields\n"
    "\t\t\tcycle.insert(\"self\", "
    "JsonValue::Object(cycle))\n"
    "\t\t\tprint(\"cycle built\")\n"
    "\t\tEND\n"
    "\t\tCASE _:\n"
    "\t\t\tprint(\"not object\")\n"
    "\t\tEND\n"
    "\tEND\n"
    /* Repeated parses stay independent and identical. */
    "\tMUTABLE VALUE VARIABLE round: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tWHILE round LESS THAN 100:\n"
    "\t\tIMMUTABLE VALUE VARIABLE value: JsonValue = json::parse("
    "\"[true,null,{{\\\"k\\\":false}]\") OTHERWISE ERROR\n"
    "\t\tBIND total + len(json::stringify(value)) TO total\n"
    "\t\tBIND round + 1 TO round\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

/* Direct calls with a minimal VM, as in regression 196: the
   parse entry point reads only the program enum table and
   the stats pointer. */
typedef struct {
    FreyaVm vm;
    FreyaCompiledProgram program;
    FreyaVmStats stats;
} DirectVm;

static FreyaIrEnumDecl direct_json_decl;
static FreyaIrEnumDecl direct_result_decl;
static const FreyaIrEnumDecl *direct_decls[2];

static void direct_init(DirectVm *direct) {
    memset(direct, 0, sizeof *direct);
    memset(&direct_json_decl, 0, sizeof direct_json_decl);
    memset(&direct_result_decl, 0, sizeof direct_result_decl);
    direct_json_decl.name = "JsonValue";
    direct_result_decl.name = "Result";
    direct_decls[0] = &direct_json_decl;
    direct_decls[1] = &direct_result_decl;
    direct->program.enums = direct_decls;
    direct->program.enum_count = 2;
    direct->vm.program = &direct->program;
    direct->vm.stats = &direct->stats;
}

static FreyaValue direct_parse(DirectVm *direct, const char *data,
                               size_t length) {
    return freya_vm_json_parse(&direct->vm, 1,
                               freya_value_string(data, length));
}

/* The borrowed payload of a direct enum value. */
static FreyaValue direct_payload(FreyaValue value) {
    return freya_value_enum_payload_borrowed(&value);
}

void test_regression_198_json_conversion_ownership(void) {
    size_t baseline = freya_runtime_live_objects();
    RunResult jit = run_source_options(SOURCE, 1, 1);
    RunResult vm = run_source_options(SOURCE, 0, 1);
    DirectVm direct;
    char *document;
    size_t at;
    size_t i;

    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(
        "{\"a\":false,\"b\":null}\n"
        "[false,false,null,7]\n"
        "[true,false,null,true]\n"
        "{\"a\":false,\"b\":true,\"c\":null}\n"
        "cycle built\n"
        "2300\n",
        jit.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");

    direct_init(&direct);

    /* Inline identity: scalar payloads ride inside the enum
       value with no slot to share, retaining one allocates
       nothing and copies the bits, and releasing the copy
       leaves the original intact. Materializing a private
       slot before a write leaves every other value
       unchanged. */
    {
        FreyaValue result = direct_parse(
            &direct, "[true,true,false,null]", 22);
        FreyaValue array;
        FreyaValue retained;
        FreyaValue materialized;
        size_t allocations_before;
        TEST_ASSERT_EQUAL_UINT(0, result.enum_variant);
        array = direct_payload(direct_payload(result));
        TEST_ASSERT_EQUAL_UINT(4, array.array->length);
        TEST_ASSERT_TRUE(freya_value_enum_is_inline(
            &array.array->items[0]));
        TEST_ASSERT_TRUE(freya_value_enum_is_inline(
            &array.array->items[2]));
        TEST_ASSERT_TRUE(freya_value_enum_is_inline(
            &array.array->items[3]));
        TEST_ASSERT_EQUAL_INT(
            1, direct_payload(array.array->items[0])
                   .boolean_value);
        TEST_ASSERT_EQUAL_INT(
            0, direct_payload(array.array->items[2])
                   .boolean_value);
        TEST_ASSERT_EQUAL_INT(
            FREYA_TYPE_VOID,
            direct_payload(array.array->items[3]).kind);
        allocations_before = freya_runtime_total_allocations();
        retained = freya_value_retain(array.array->items[0]);
        TEST_ASSERT_EQUAL_UINT(
            allocations_before,
            freya_runtime_total_allocations());
        TEST_ASSERT_TRUE(freya_value_enum_is_inline(&retained));
        freya_value_release(retained);
        TEST_ASSERT_EQUAL_INT(
            1, direct_payload(array.array->items[0])
                   .boolean_value);
        materialized = freya_value_retain(array.array->items[0]);
        freya_value_enum_materialize_payload(&materialized);
        TEST_ASSERT_FALSE(freya_value_enum_is_inline(&materialized));
        materialized.enum_payload->boolean_value = 0;
        TEST_ASSERT_EQUAL_INT(
            1, direct_payload(array.array->items[0])
                   .boolean_value);
        TEST_ASSERT_EQUAL_INT(
            1, direct_payload(array.array->items[1])
                   .boolean_value);
        freya_value_release(materialized);
        freya_value_release(result);
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");

    /* Allocation bound: 1000 inline scalars allocate the
       input string, the result payload, the array payload,
       and the array object, and nothing per scalar. Without
       the inline payload this is 1000 payload slots over
       the bound. */
    document = (char *)malloc(8192);
    TEST_ASSERT_NOT_NULL(document);
    at = 0;
    document[at++] = '[';
    for (i = 0; i < 1000; i++) {
        const char *scalar =
            i % 3 == 0 ? "true" : i % 3 == 1 ? "false" : "null";
        size_t length = strlen(scalar);
        if (i > 0) {
            document[at++] = ',';
        }
        memcpy(document + at, scalar, length);
        at += length;
    }
    document[at++] = ']';
    {
        size_t allocations_before =
            freya_runtime_total_allocations();
        FreyaValue result = direct_parse(&direct, document, at);
        size_t allocations =
            freya_runtime_total_allocations() - allocations_before;
        char message[128];
        TEST_ASSERT_EQUAL_UINT(0, result.enum_variant);
        snprintf(message, sizeof message,
                 "1000-scalar parse allocated %zu objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= 8, message);
        freya_value_release(result);
    }
    free(document);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");

    /* Hash and probe bounds: a 2000-distinct-key object
       hashes each key exactly once and probes each bucket
       chain once per insert. Hashing again for the map
       doubles the hash count; probing again to place the
       slot roughly doubles the probe count past the bound.
       Duplicate occurrences hash once each too, and still
       take the last value at the first position. */
    document = (char *)malloc(65536);
    TEST_ASSERT_NOT_NULL(document);
    at = 0;
    document[at++] = '{';
    for (i = 0; i < 2000; i++) {
        at += (size_t)snprintf(document + at, 65536 - at,
                               "%s\"key%zu\":true",
                               i > 0 ? "," : "", i);
    }
    document[at++] = '}';
    {
        size_t hashes_before = freya_vm_string_key_hashes();
        size_t probes_before = freya_vm_collection_probes();
        FreyaValue result = direct_parse(&direct, document, at);
        size_t hashes = freya_vm_string_key_hashes() - hashes_before;
        size_t probes =
            freya_vm_collection_probes() - probes_before;
        char message[128];
        TEST_ASSERT_EQUAL_UINT(0, result.enum_variant);
        snprintf(message, sizeof message,
                 "2000-key parse hashed %zu times", hashes);
        TEST_ASSERT_TRUE_MESSAGE(hashes == 2000, message);
        snprintf(message, sizeof message,
                 "2000-key parse probed %zu bucket slots",
                 probes);
        TEST_ASSERT_TRUE_MESSAGE(probes <= 3200, message);
        {
            FreyaValue object =
                direct_payload(direct_payload(result));
            TEST_ASSERT_EQUAL_UINT(
                2000, freya_vm_map_count(&object));
        }
        freya_value_release(result);
    }
    free(document);
    {
        size_t hashes_before = freya_vm_string_key_hashes();
        FreyaValue result = direct_parse(
            &direct, "{\"a\":1,\"b\":2,\"\\u0061\":3}", 24);
        const FreyaValue *entries;
        TEST_ASSERT_EQUAL_UINT(0, result.enum_variant);
        TEST_ASSERT_EQUAL_UINT(
            3, freya_vm_string_key_hashes() - hashes_before);
        {
            FreyaValue object =
                direct_payload(direct_payload(result));
            TEST_ASSERT_EQUAL_UINT(
                2, freya_vm_map_count(&object));
            entries = freya_vm_map_entries(&object);
        }
        TEST_ASSERT_EQUAL_STRING("a", entries[0].string->data);
        TEST_ASSERT_TRUE(
            direct_payload(entries[1]).float_value == 3.0);
        TEST_ASSERT_EQUAL_STRING("b", entries[2].string->data);
        freya_value_release(result);
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");

    /* An inline payload inside a collected cycle, built
       directly: the collector reclaims the map cycle and
       must not pool the payload bits as a slot. A parse
       after the collection still yields the same true. */
    {
        FreyaValue map = freya_vm_map_new();
        FreyaValue flag = freya_value_enum(
            &direct_json_decl, 1, freya_value_boolean(1));
        freya_vm_map_insert_owned(
            &map, freya_value_string("flag", 4), flag);
        freya_vm_map_insert_owned(
            &map, freya_value_string("self", 4),
            freya_value_enum(&direct_json_decl, 5,
                             freya_value_retain(map)));
        freya_value_release(map);
        freya_gc_collect();
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "cycle with an inline payload leaked");
        {
            FreyaValue result =
                direct_parse(&direct, "[true]", 6);
            TEST_ASSERT_EQUAL_INT(
                1,
                direct_payload(
                    direct_payload(direct_payload(result))
                        .array->items[0])
                    .boolean_value);
            freya_value_release(result);
        }
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");

    /* Partial conversion past the depth cap releases the
       converted prefix, inline scalars and interned keys
       included, and names the bracket past the cap. */
    document = (char *)malloc(8192);
    TEST_ASSERT_NOT_NULL(document);
    at = 0;
    for (i = 0; i < 129; i++) {
        at += (size_t)snprintf(document + at, 8192 - at,
                               "{\"flag\":true,\"next\":");
    }
    at += (size_t)snprintf(document + at, 8192 - at, "null");
    for (i = 0; i < 129; i++) {
        document[at++] = '}';
    }
    {
        FreyaValue result = direct_parse(&direct, document, at);
        TEST_ASSERT_EQUAL_UINT(1, result.enum_variant);
        TEST_ASSERT_TRUE_MESSAGE(
            strstr(direct_payload(result).string->data,
                   "JSON nesting is deeper than 128") != NULL,
            direct_payload(result).string->data);
        freya_value_release(result);
    }
    free(document);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
