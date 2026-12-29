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
   Conversion now shares the runtime's immutable void/boolean
   payload slots for Null and Boolean, hashes each key once
   with the map's own string hash and hands that hash to a
   single-probe insert, and presizes the map exactly to the
   object's entry count.
   The teeth are counters, not clocks: total allocations over
   a 1000-scalar parse, the string-key hash count over a
   2000-key object (exactly one per key occurrence), and the
   bucket probe count over the same object (one chain walk
   per insert; the old find-then-place walk examines roughly
   twice as many slots and cannot meet the bound). The cases
   around them lock what sharing must not change: duplicate
   and escaped keys, mutation independence between values
   and between parses, retain/release of a shared payload,
   materializing a private slot before a write, a shared
   payload inside a collected cycle, and cleanup of a
   partial conversion past the depth cap. */

static const char *SOURCE =
    "IMPORT std::json FROM std AS json\n"
    "PRIVATE FUNCTION show(text: string) RETURNS void:\n"
    "\tMATCH json::parse(text):\n"
    "\t\tCASE Success(value):\n"
    "\t\t\tprint(json::stringify(value))\n"
    "\t\tEND\n"
    "\t\tCASE Failure(message):\n"
    "\t\t\tprint(message)\n"
    "\t\tEND\n"
    "\tEND\n"
    "END FUNCTION show\n"
    "PRIVATE FUNCTION main() RETURNS void:\n"
    /* Duplicate keys, one escaped: last value, first
       position, among shared scalars. */
    "\tshow(\"{{\\\"a\\\": true, \\\"b\\\": null, "
    "\\\"\\\\u0061\\\": false}\")\n"
    /* Mutation independence: two parses of one document,
       one mutated through its array, the other untouched;
       the same for an object mutated through its map. */
    "\tVARIABLE first: JsonValue = "
    "json::parse(\"[true,false,null,true]\") OTHERWISE ERROR\n"
    "\tVARIABLE second: JsonValue = "
    "json::parse(\"[true,false,null,true]\") OTHERWISE ERROR\n"
    "\tMATCH first:\n"
    "\t\tCASE JsonValue::Array(items):\n"
    "\t\t\tMUTABLE VARIABLE mutable_items: "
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
    "\tVARIABLE object: JsonValue = json::parse("
    "\"{{\\\"a\\\":true,\\\"b\\\":true}\") OTHERWISE ERROR\n"
    "\tMATCH object:\n"
    "\t\tCASE JsonValue::Object(fields):\n"
    "\t\t\tMUTABLE VARIABLE mutable_fields: "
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
       collector must reclaim the cycle without freeing the
       shared payload slot. */
    "\tVARIABLE parsed: JsonValue = json::parse("
    "\"{{\\\"flag\\\":true,\\\"off\\\":false,"
    "\\\"none\\\":null}\") OTHERWISE ERROR\n"
    "\tMATCH parsed:\n"
    "\t\tCASE JsonValue::Object(fields):\n"
    "\t\t\tMUTABLE VARIABLE cycle: "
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
    "\tMUTABLE VARIABLE round: integer = 0\n"
    "\tMUTABLE VARIABLE total: integer = 0\n"
    "\tWHILE round LESS THAN 100:\n"
    "\t\tVARIABLE value: JsonValue = json::parse("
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

    /* Singleton identity: equal scalars share one payload
       slot, distinct scalars do not, and retaining a shared
       enum allocates nothing and shares the slot. Releasing
       the retained copy leaves the original intact, and
       materializing a private slot before a write leaves
       every other alias unchanged. */
    {
        FreyaValue result = direct_parse(
            &direct, "[true,true,false,null]", 22);
        FreyaValue array;
        FreyaValue retained;
        FreyaValue materialized;
        TEST_ASSERT_EQUAL_UINT(0, result.enum_variant);
        array = *result.enum_payload->enum_payload;
        TEST_ASSERT_EQUAL_UINT(4, array.array->length);
        TEST_ASSERT_TRUE(freya_value_enum_payload_is_shared(
            array.array->items[0].enum_payload));
        TEST_ASSERT_EQUAL_PTR(
            array.array->items[0].enum_payload,
            array.array->items[1].enum_payload);
        TEST_ASSERT_TRUE(array.array->items[0].enum_payload !=
                         array.array->items[2].enum_payload);
        TEST_ASSERT_TRUE(array.array->items[0].enum_payload !=
                         array.array->items[3].enum_payload);
        retained = freya_value_retain(array.array->items[0]);
        TEST_ASSERT_EQUAL_PTR(array.array->items[0].enum_payload,
                              retained.enum_payload);
        freya_value_release(retained);
        TEST_ASSERT_EQUAL_INT(
            1, array.array->items[0].enum_payload->boolean_value);
        materialized = freya_value_retain(array.array->items[0]);
        freya_value_enum_materialize_payload(&materialized);
        TEST_ASSERT_FALSE(freya_value_enum_payload_is_shared(
            materialized.enum_payload));
        materialized.enum_payload->boolean_value = 0;
        TEST_ASSERT_EQUAL_INT(
            1, array.array->items[0].enum_payload->boolean_value);
        TEST_ASSERT_EQUAL_INT(
            1, array.array->items[1].enum_payload->boolean_value);
        freya_value_release(materialized);
        freya_value_release(result);
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");

    /* Allocation bound: 1000 shared scalars allocate the
       input string, the result payload, the array payload,
       and the array object, and nothing per scalar. Without
       sharing this is 1000 payload slots over the bound. */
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
        TEST_ASSERT_EQUAL_UINT(
            2000,
            freya_vm_map_count(result.enum_payload->enum_payload));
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
        TEST_ASSERT_EQUAL_UINT(
            2, freya_vm_map_count(result.enum_payload->enum_payload));
        entries =
            freya_vm_map_entries(result.enum_payload->enum_payload);
        TEST_ASSERT_EQUAL_STRING("a", entries[0].string->data);
        TEST_ASSERT_TRUE(
            entries[1].enum_payload->float_value == 3.0);
        TEST_ASSERT_EQUAL_STRING("b", entries[2].string->data);
        freya_value_release(result);
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");

    /* A shared payload inside a collected cycle, built
       directly: the collector reclaims the map cycle and
       must not pool or free the shared slot. A parse after
       the collection still yields the same shared true. */
    {
        FreyaValue map = freya_vm_map_new();
        FreyaValue flag = freya_value_enum_shared_payload(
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
            "cycle with a shared payload leaked");
        {
            FreyaValue result =
                direct_parse(&direct, "[true]", 6);
            TEST_ASSERT_EQUAL_INT(
                1, result.enum_payload->enum_payload->array
                       ->items[0]
                       .enum_payload->boolean_value);
            freya_value_release(result);
        }
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");

    /* Partial conversion past the depth cap releases the
       converted prefix, shared scalars and interned keys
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
            strstr(result.enum_payload->string->data,
                   "JSON nesting is deeper than 128") != NULL,
            result.enum_payload->string->data);
        freya_value_release(result);
    }
    free(document);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
