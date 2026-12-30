#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: JSON conversion allocated a fresh Freya string
   for every object key, so a document of repeated-shape
   objects (the API-response shape) paid one allocation and
   copy per key per object even though every "id" is the same
   bytes. Conversion now interns keys in a per-parse cache
   keyed by the decoded key bytes: the first occurrence
   allocates, later occurrences retain the shared string, and
   the cache releases its references when the parse ends.
   The cases below lock what interning must not change:
   duplicate keys still take the last value at the first
   position, including when one spelling is escaped and the
   other is literal UTF-8; unicode and embedded-NUL keys
   round-trip; error offsets and the depth cap are the
   pre-interning ones. The allocation bound is the teeth:
   without interning, 200 objects with five keys allocate
   1000 key strings and cannot meet it. */

static const char *SHOW =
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
    "END FUNCTION show\n";

static const char *SEMANTICS_TAIL =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    /* Repeated shape across objects, with a duplicate inside
       one object: last value, first position. */
    "\tshow(\"[{{\\\"id\\\": 1, \\\"name\\\": \\\"a\\\"}, "
    "{{\\\"id\\\": 2, \\\"id\\\": 3, \\\"name\\\": \\\"b\\\"}]\")\n"
    /* Escaped and literal spellings of one key collide. */
    "\tshow(\"{{\\\"\\\\u0061\\\": 1, \\\"a\\\": 2}\")\n"
    /* Unicode: escaped e-acute against literal UTF-8 bytes,
       and a surrogate pair against literal UTF-8 bytes. */
    "\tshow(\"{{\\\"caf\\\\u00e9\\\": 1, \\\"caf\xc3\xa9\\\": 2}\")\n"
    "\tshow(\"{{\\\"\\\\ud83d\\\\ude00\\\": 1, "
    "\\\"\xf0\x9f\x98\x80\\\": 2}\")\n"
    /* Embedded NUL and empty keys are distinct keys. */
    "\tshow(\"{{\\\"a\\\\u0000b\\\": 1, \\\"\\\": 2, "
    "\\\"a\\\\u0000b\\\": 3}\")\n"
    /* Error offsets are unchanged. */
    "\tshow(\"[{{\\\"a\\\": 1},]\")\n"
    "\tshow(\"{{\\\"a\\\": tru}}\")\n"
    /* The depth cap still names the first bracket past it. */
    "\tshow(\"{{\\\"a\\\":\" * 129 + \"1\" + \"}\" * 129)\n"
    "END FUNCTION main\n";

static const char *LOOP_SOURCE =
    "FROM std IMPORT json\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE parts: ARRAY OF string = ARRAY END\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 200:\n"
    "\t\tparts.push(\"{{\\\"id\\\": {i}, \\\"name\\\": "
    "\\\"item-{i}\\\", \\\"price\\\": {i}.5, \\\"tags\\\": "
    "[\\\"a\\\", \\\"b\\\"], \\\"active\\\": true}\")\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tIMMUTABLE VALUE VARIABLE payload: string = \"[\" + parts.join(\",\") + \"]\"\n"
    "\tMATCH json::parse(payload):\n"
    "\t\tCASE Success(IMMUTABLE VALUE value):\n"
    "\t\t\tprint(len(json::stringify(value)))\n"
    "\t\tEND\n"
    "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
    "\t\t\tprint(message)\n"
    "\t\tEND\n"
    "\tEND\n"
    "END FUNCTION main\n";

/* More distinct keys than the stack slots hold, repeated in a
   second object: the cache grows to the heap and still
   releases every reference it owns. */
static const char *DISTINCT_SOURCE =
    "FROM std IMPORT json\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE parts: ARRAY OF string = ARRAY END\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 100:\n"
    "\t\tparts.push(\"\\\"k{i}\\\": {i}\")\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tIMMUTABLE VALUE VARIABLE object: string = \"{{\" + parts.join(\",\") + \"}\"\n"
    "\tIMMUTABLE VALUE VARIABLE payload: string = \"[\" + object + \",\" + object + \"]\"\n"
    "\tMATCH json::parse(payload):\n"
    "\t\tCASE Success(IMMUTABLE VALUE value):\n"
    "\t\t\tprint(len(json::stringify(value)))\n"
    "\t\tEND\n"
    "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
    "\t\t\tprint(message)\n"
    "\t\tEND\n"
    "\tEND\n"
    "END FUNCTION main\n";

void test_regression_192_json_key_interning(void) {
    char source[8192];
    size_t baseline = freya_runtime_live_objects();
    RunResult jit;
    RunResult vm;
    snprintf(source, sizeof source, "%s%s", SHOW, SEMANTICS_TAIL);
    jit = run_source_options(source, 1, 1);
    vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "[{\"id\":1,\"name\":\"a\"},{\"id\":3,\"name\":\"b\"}]\n"
        "{\"a\":2}\n"
        "{\"caf\xc3\xa9\":2}\n"
        "{\"\xf0\x9f\x98\x80\":2}\n"
        "{\"a\\u0000b\":3,\"\":2}\n"
        "invalid JSON at byte 9: trailing comma is not "
        "allowed\n"
        "invalid JSON at byte 6: invalid literal, expected a "
        "valid literal such as 'true'\n"
        "invalid JSON at byte 640: JSON nesting is deeper "
        "than 128\n",
        jit.output);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "interned keys leaked");

    /* One allocation per distinct key, not per occurrence:
       200 objects share five keys. */
    {
        size_t before = freya_runtime_total_allocations();
        RunResult loop = run_source_options(LOOP_SOURCE, 1, 1);
        size_t allocations =
            freya_runtime_total_allocations() - before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("14471\n", loop.output);
        TEST_ASSERT_TRUE_MESSAGE(
            allocations < 3700,
            "JSON parse allocated a string per repeated key");
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "interned keys leaked after the loop");

    {
        RunResult distinct =
            run_source_options(DISTINCT_SOURCE, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, distinct.status,
                                      distinct.diagnostics);
        TEST_ASSERT_EQUAL_STRING("1765\n", distinct.output);
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "grown key cache leaked");
}
