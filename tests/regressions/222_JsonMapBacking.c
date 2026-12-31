#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/value.h"
#include "vm/internal.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a JSON object map allocated three heap objects,
   the shell, an entries array, and a buckets array, so parsing
   an array of 5000 empty objects allocated over 15000 objects
   before any payload existed. Entries and buckets now share
   one backing allocation behind the stable shell, exactly
   sized to the object, so the same parse allocates two heap
   objects per object plus the outer array. The teeth are
   that allocation bound, which the three-object layout
   cannot meet, and exact behavior through the new backing:
   duplicate keys keep the first position with the last
   value, an alias observes growth past the exact size,
   remove and clear, and equality stays order-insensitive. */

typedef struct {
    FreyaVm vm;
    FreyaCompiledProgram program;
} BackingVm;

static FreyaIrEnumDecl backing_json_decl;
static FreyaIrEnumDecl backing_result_decl;
static const FreyaIrEnumDecl *backing_decls[2];

static void backing_init(BackingVm *backing) {
    memset(backing, 0, sizeof *backing);
    memset(&backing_json_decl, 0, sizeof backing_json_decl);
    memset(&backing_result_decl, 0, sizeof backing_result_decl);
    backing_json_decl.name = "JsonValue";
    backing_result_decl.name = "Result";
    backing_decls[0] = &backing_json_decl;
    backing_decls[1] = &backing_result_decl;
    backing->program.enums = backing_decls;
    backing->program.enum_count = 2;
    backing->vm.program = &backing->program;
}

void test_regression_222_json_map_backing(void) {
    size_t baseline = freya_runtime_live_objects();
    RunResult jit = run_source_options(
        "FROM std IMPORT json\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMATCH json::parse("
        "\"{{\\\"a\\\":1,\\\"b\\\":2,\\\"a\\\":3}\"):\n"
        "\t\tCASE Success(IMMUTABLE VALUE value):\n"
        "\t\t\tprint(json::stringify(value))\n"
        "\t\t\tMATCH value:\n"
        "\t\t\t\tCASE JsonValue::Object(IMMUTABLE VALUE fields):\n"
        "\t\t\t\t\tIMMUTABLE VALUE VARIABLE alias: SHARED Map OF string TO "
        "JsonValue = fields.share()\n"
        "\t\t\t\t\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\t\t\t\t\tWHILE i LESS THAN 200:\n"
        "\t\t\t\t\t\talias.insert(\"k{i}\", "
        "JsonValue::Number(1.5))\n"
        "\t\t\t\t\t\tBIND i + 1 TO i\n"
        "\t\t\t\t\tEND\n"
        "\t\t\t\t\tprint(len(alias))\n"
        "\t\t\t\t\talias.remove(\"a\")\n"
        "\t\t\t\t\tprint(len(alias))\n"
        "\t\t\t\t\tprint(alias.contains(\"a\"))\n"
        "\t\t\t\t\tprint(alias.contains(\"k199\"))\n"
        "\t\t\t\t\talias.clear()\n"
        "\t\t\t\t\tprint(len(alias))\n"
        "\t\t\t\t\talias.insert(\"z\", "
        "JsonValue::Boolean(TRUE))\n"
        "\t\t\t\t\tprint(json::stringify("
        "JsonValue::Object(alias AS Map OF string TO JsonValue)))\n"
        "\t\t\t\tEND\n"
        "\t\t\t\tCASE _:\n"
        "\t\t\t\t\tprint(\"not object\")\n"
        "\t\t\t\tEND\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE m1: Map OF string TO integer = "
        "Map OF string TO integer { \"x\": 1, \"y\": 2 }\n"
        "\tIMMUTABLE VALUE VARIABLE m2: Map OF string TO integer = "
        "Map OF string TO integer { \"y\": 2, \"x\": 1 }\n"
        "\tprint(m1 EQUAL m2)\n"
        "\tprint(m1.keys().join(\",\"))\n"
        "END FUNCTION main\n",
        1, 1);
    BackingVm backing;
    char *document;
    size_t at = 0;
    size_t i;

    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "{\"a\":3,\"b\":2}\n"
        "202\n"
        "201\n"
        "false\n"
        "true\n"
        "0\n"
        "{\"z\":true}\n"
        "true\n"
        "x,y\n",
        jit.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");

    backing_init(&backing);
    document = (char *)malloc(5000 * 3 + 2);
    document[at++] = '[';
    for (i = 0; i < 5000; i++) {
        if (i > 0) {
            document[at++] = ',';
        }
        document[at++] = '{';
        document[at++] = '}';
    }
    document[at++] = ']';
    {
        size_t allocations_before =
            freya_runtime_total_allocations();
        FreyaValue parsed = freya_vm_json_parse(
            &backing.vm, 1, freya_value_string(document, at));
        size_t allocations = freya_runtime_total_allocations() -
                             allocations_before;
        char message[128];
        TEST_ASSERT_EQUAL_UINT(0, parsed.enum_variant);
        snprintf(message, sizeof message,
                 "5000 empty objects allocated %zu objects",
                 allocations);
        /* Two per object (shell and backing) plus the outer
           array and the input string; the old shell, entries,
           and buckets layout allocated over 15000. */
        TEST_ASSERT_TRUE_MESSAGE(allocations <= 11000, message);
        freya_value_release(parsed);
    }
    free(document);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
