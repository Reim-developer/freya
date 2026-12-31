#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/value.h"
#include "vm/internal.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a map or set allocated two heap objects, the
   stable shell aliases share plus a backing array for the
   entries and buckets, so parsing 5000 empty JSON objects
   allocated over 10000 objects before any payload existed.
   Entries and packed buckets now live inline in the shell
   allocation itself, exactly sized where the count is known
   (JSON objects, literals), and growth past that allocation
   moves the regions into a backing array named by the shell,
   so aliases still observe every mutation and the shell
   identity never moves. The teeth are the allocation bounds
   the two-object layout cannot meet, plus exact behavior
   across the inline-to-backed transition: duplicate keys
   keep the first position with the last value, an alias
   observes growth, remove, and clear, set growth, equality
   stays order-insensitive, and a cycle through a grown map
   is still collected. */

typedef struct {
    FreyaVm vm;
    FreyaCompiledProgram program;
} ShellVm;

static FreyaIrEnumDecl shell_json_decl;
static FreyaIrEnumDecl shell_result_decl;
static const FreyaIrEnumDecl *shell_decls[2];

static void shell_init(ShellVm *shell) {
    memset(shell, 0, sizeof *shell);
    memset(&shell_json_decl, 0, sizeof shell_json_decl);
    memset(&shell_result_decl, 0, sizeof shell_result_decl);
    shell_json_decl.name = "JsonValue";
    shell_result_decl.name = "Result";
    shell_decls[0] = &shell_json_decl;
    shell_decls[1] = &shell_result_decl;
    shell->program.enums = shell_decls;
    shell->program.enum_count = 2;
    shell->vm.program = &shell->program;
}

static size_t shell_parse_allocations(ShellVm *shell,
                                      const char *object,
                                      size_t objects) {
    size_t object_length = strlen(object);
    size_t at = 0;
    size_t i;
    size_t allocations_before;
    size_t allocations;
    FreyaValue parsed;
    char *document =
        (char *)malloc(objects * (object_length + 1) + 2);
    document[at++] = '[';
    for (i = 0; i < objects; i++) {
        if (i > 0) {
            document[at++] = ',';
        }
        memcpy(document + at, object, object_length);
        at += object_length;
    }
    document[at++] = ']';
    allocations_before = freya_runtime_total_allocations();
    parsed = freya_vm_json_parse(
        &shell->vm, 1, freya_value_string(document, at));
    allocations =
        freya_runtime_total_allocations() - allocations_before;
    TEST_ASSERT_EQUAL_UINT(0, parsed.enum_variant);
    freya_value_release(parsed);
    free(document);
    return allocations;
}

void test_regression_227_map_shell_inline(void) {
    size_t baseline = freya_runtime_live_objects();
    RunResult jit = run_source_options(
        "FROM std IMPORT json\n"
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD kids: SHARED Map OF string TO Node\n"
        "END STRUCTURE Node\n"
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
        "\tIMMUTABLE VALUE VARIABLE seen: SHARED Set OF integer = "
        "Set OF integer { 3, 1, 3 } AS SHARED Set OF integer\n"
        "\tIMMUTABLE VALUE VARIABLE seen_alias: SHARED Set OF integer = seen\n"
        "\tMUTABLE VALUE VARIABLE j: integer = 0\n"
        "\tWHILE j LESS THAN 200:\n"
        "\t\tseen.add(j)\n"
        "\t\tBIND j + 1 TO j\n"
        "\tEND\n"
        "\tprint(len(seen_alias))\n"
        "\tseen.remove(3)\n"
        "\tprint(seen_alias.contains(3))\n"
        "\tprint(seen_alias.contains(199))\n"
        "\tIMMUTABLE VALUE VARIABLE m1: Map OF string TO integer = "
        "Map OF string TO integer { \"x\": 1, \"y\": 2 }\n"
        "\tIMMUTABLE VALUE VARIABLE m2: Map OF string TO integer = "
        "Map OF string TO integer { \"y\": 2, \"x\": 1 }\n"
        "\tprint(m1 EQUAL m2)\n"
        "\tprint(m1.keys().join(\",\"))\n"
        "\tMUTABLE VALUE VARIABLE round: integer = 0\n"
        "\tWHILE round LESS THAN 200:\n"
        "\t\tIMMUTABLE VALUE VARIABLE node: Node = "
        "NEW Node(kids: Map OF string TO Node {} AS SHARED Map OF string TO Node)\n"
        "\t\tMUTABLE VALUE VARIABLE k: integer = 0\n"
        "\t\tWHILE k LESS THAN 50:\n"
        "\t\t\tnode.kids.insert(\"k{k}\", node)\n"
        "\t\t\tBIND k + 1 TO k\n"
        "\t\tEND\n"
        "\t\tBIND round + 1 TO round\n"
        "\tEND\n"
        "\tprint(round)\n"
        "END FUNCTION main\n",
        1, 1);
    ShellVm shell;
    size_t allocations;
    char message[128];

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
        "200\n"
        "false\n"
        "true\n"
        "true\n"
        "x,y\n"
        "200\n",
        jit.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");

    /* One heap object per JSON object map, plus the outer
       array and the input string; the shell-plus-backing
       layout allocated two per object. */
    shell_init(&shell);
    allocations = shell_parse_allocations(&shell, "{}", 5000);
    snprintf(message, sizeof message,
             "5000 empty objects allocated %zu objects",
             allocations);
    TEST_ASSERT_TRUE_MESSAGE(allocations <= 5600, message);
    allocations = shell_parse_allocations(
        &shell, "{\"a\":1,\"b\":2,\"c\":3}", 5000);
    snprintf(message, sizeof message,
             "5000 three-key objects allocated %zu objects",
             allocations);
    TEST_ASSERT_TRUE_MESSAGE(allocations <= 6200, message);

    /* An exactly sized map or set is one allocation until it
       outgrows that allocation. */
    {
        size_t before = freya_runtime_total_allocations();
        FreyaValue map = freya_vm_map_new_sized(3);
        FreyaValue set = freya_vm_set_new_sized(3);
        int64_t i;
        for (i = 0; i < 3; i++) {
            freya_vm_map_insert_owned(&map, freya_value_integer(i),
                                      freya_value_integer(i * 10));
            freya_vm_set_insert_owned(&set, freya_value_integer(i));
        }
        TEST_ASSERT_EQUAL_UINT(
            2, freya_runtime_total_allocations() - before);
        TEST_ASSERT_EQUAL_UINT(3, freya_vm_map_count(&map));
        TEST_ASSERT_EQUAL_UINT(3, freya_vm_map_count(&set));
        for (i = 3; i < 200; i++) {
            freya_vm_map_insert_owned(&map, freya_value_integer(i),
                                      freya_value_integer(i * 10));
            freya_vm_set_insert_owned(&set, freya_value_integer(i));
        }
        TEST_ASSERT_EQUAL_UINT(200, freya_vm_map_count(&map));
        TEST_ASSERT_EQUAL_UINT(200, freya_vm_map_count(&set));
        freya_value_release(map);
        freya_value_release(set);
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
