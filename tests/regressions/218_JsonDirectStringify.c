#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/value.h"
#include "vm/internal.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: stringify built a second yyjson mutable tree
   before writing: one mutable value per node, a copy of
   every key and string into the document, a second
   traversal to write it, and a final copy into the result
   string. It now walks the JsonValue once into a plain
   growable buffer. The teeth are an allocation bound on a
   direct stringify of a 1000-object document (the result
   string is the only heap allocation) and byte-exact
   escape output: C0 controls in short or \u00XX form,
   quote and backslash escaped, DEL, slash, and non-ASCII
   bytes raw, exactly as the yyjson writer produced. */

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

void test_regression_218_json_direct_stringify(void) {
    size_t baseline = freya_runtime_live_objects();
    RunResult jit = run_source_options(
        "FROM std IMPORT json\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE raw: string = "
        "\"a\\u{1}b\\u{8}c\\u{b}d\\u{c}e\\u{1f}f\\ng\\th"
        "\\u{7f}i/j\\u{e9}k\\\"l\\\\m\\u{0}n\"\n"
        "\tprint(json::stringify(JsonValue::String(raw)))\n"
        "\tprint(json::stringify(JsonValue::Number(-0.0)))\n"
        "\tprint(json::stringify("
        "JsonValue::Number(9007199254740992.0)))\n"
        "\tprint(json::stringify(JsonValue::Number(0.1)))\n"
        "END FUNCTION main\n",
        1, 1);
    DirectVm direct;
    char *document;
    size_t at = 0;
    size_t i;

    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "\"a\\u0001b\\bc\\u000Bd\\fe\\u001Ff\\ng\\th"
        "\x7f"
        "i/j\xc3\xa9"
        "k\\\"l\\\\m\\u0000n\"\n"
        "-0\n"
        "9007199254740992\n"
        "0.1\n",
        jit.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");

    direct_init(&direct);
    document = (char *)malloc(1000 * 64);
    document[at++] = '[';
    for (i = 0; i < 1000; i++) {
        at += (size_t)snprintf(
            document + at, 64,
            "%s{\"id\":%zu,\"name\":\"item-%zu\","
            "\"tags\":[\"a\",\"b\"],\"active\":true}",
            i == 0 ? "" : ",", i, i);
    }
    document[at++] = ']';
    {
        FreyaValue parsed = freya_vm_json_parse(
            &direct.vm, 1, freya_value_string(document, at));
        FreyaValue value =
            freya_value_enum_payload_borrowed(&parsed);
        size_t allocations_before;
        size_t allocations;
        FreyaValue text;
        char message[128];
        FreyaSpan span;
        memset(&span, 0, sizeof span);
        TEST_ASSERT_EQUAL_UINT(0, parsed.enum_variant);
        allocations_before = freya_runtime_total_allocations();
        text = freya_vm_json_stringify(
            &direct.vm, freya_value_retain(value), span);
        allocations = freya_runtime_total_allocations() -
                      allocations_before;
        snprintf(message, sizeof message,
                 "1000-object stringify allocated %zu objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= 2, message);
        TEST_ASSERT_TRUE_MESSAGE(
            direct.stats.json_writer_growths <= 20,
            "stringify buffer grew per node");
        TEST_ASSERT_EQUAL_UINT(at, text.string->length);
        TEST_ASSERT_EQUAL_INT(
            0, memcmp(text.string->data, document, at));
        freya_value_release(text);
        freya_value_release(parsed);
    }
    free(document);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
