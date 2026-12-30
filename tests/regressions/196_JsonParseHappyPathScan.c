#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/value.h"
#include "vm/internal.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: json::parse scanned the whole input twice
   before parsing, once for UTF-8 validity and once for the
   nesting cap, so every successful parse paid both scans on
   top of yyjson and conversion. yyjson now parses first: it
   validates UTF-8 in strings strictly and rejects
   non-ASCII bytes outside strings, so a successful parse is
   valid UTF-8 throughout, and conversion tracks container
   depth itself and stops past the cap. The two scans run
   only after a yyjson failure or a document nested past the
   cap, where they reproduce the exact byte offsets,
   messages, and precedence of the pre-scan order: invalid
   UTF-8 outranks every other failure, and the depth cap
   outranks a yyjson failure at or after the first bracket
   past the cap, while an earlier syntax error or number
   overflow still wins.
   The teeth are the scan count, not a clock:
   FreyaVmStats.json_input_scans counts each whole-input
   scan, so re-enabling either pre-scan puts scans back on
   every successful parse below and fails the zero bound on
   any machine. The direct calls at the end feed byte
   strings no Freya string can hold (invalid UTF-8 is
   unreachable through the safe surface) to lock the
   precedence the scans exist to preserve. */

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
    "\tshow(\"{{bad\")\n"
    "\tshow(\"[1,2] trailing\")\n"
    "\tshow(EMPTY STRING)\n"
    "\tshow(\"   \")\n"
    "\tshow(\"1e999\")\n"
    "\tshow(\"-1e999\")\n"
    "\tshow(\"1e-999\")\n"
    /* The cap boundary in both directions. */
    "\tshow(\"[\" * 129 + \"]\" * 129)\n"
    "\tshow(\"[\" * 128 + \"1\" + \"]\" * 128)\n"
    "\tshow(\"{{\\\"a\\\":\" * 129 + \"1\" + \"}\" * 129)\n"
    /* Precedence: an earlier syntax error or overflow wins
       over the cap; the cap wins over an overflow or
       trailing content at or after the bracket past it. */
    "\tshow(\"[,\" + \"[\" * 200)\n"
    "\tshow(\"[\" * 10000)\n"
    "\tshow(\"[\" * 129 + \"1e999\" + \"]\" * 129)\n"
    "\tshow(\"[1e999,\" + \"[\" * 200)\n"
    "\tshow(\"[\" * 129 + \"]\" * 129 + \" trailing\")\n"
    /* Escapes, surrogates, and embedded NUL. */
    "\tshow(\"\\\"lone \\\\ud800\\\"\")\n"
    "\tshow(\"\\\"lone \\\\udc00\\\"\")\n"
    "\tshow(\"\\\"pair \\\\ud83d\\\\ude00\\\"\")\n"
    "\tshow(\"\\\"nul \\\\u0000 end\\\"\")\n"
    /* Duplicate keys, one spelled escaped: last value,
       first position. */
    "\tshow(\"{{\\\"a\\\": 1, \\\"a\\\": 2, "
    "\\\"\\\\u0061\\\": 3}\")\n"
    /* Brackets inside strings are not nesting. */
    "\tshow(\"\\\"brackets [[[[ {{{{ in string\\\"\")\n"
    "\tshow(\"[\" * 127 + \"\\\"[[[\\\"\" + \"]\" * 127)\n"
    "\tshow(\"tru\")\n"
    "\tshow(\"[1,]\")\n"
    "\tshow(\"01\")\n"
    "\tshow(\"\\\"unterminated\")\n"
    "\tshow(\"  [ true , false , null ]  \")\n"
    "END FUNCTION main\n";

/* Successful parses only, over shapes whose scans cost the
   most: unicode strings (the UTF-8 scan fell back to a byte
   loop after the first non-ASCII byte), wide objects, deep
   nesting at the cap, and many scalars. */
static const char *HAPPY_SOURCE =
    "FROM std IMPORT json\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE round: integer = 0\n"
    "\tWHILE round LESS THAN 50:\n"
    "\t\tMATCH json::parse(\"{{\\\"name\\\": \\\"caf\xc3\xa9 "
    "\xf0\x9f\x98\x80\\\", \\\"tags\\\": [1, 2.5, true, null], "
    "\\\"nested\\\": {{\\\"a\\\": [{{\\\"b\\\": \\\"x\\\"}]}}\"):\n"
    "\t\t\tCASE Success(IMMUTABLE VALUE value):\n"
    "\t\t\t\tBIND total + len(json::stringify(value)) "
    "TO total\n"
    "\t\t\tEND\n"
    "\t\t\tCASE Failure(IMMUTABLE VALUE message):\n"
    "\t\t\t\tprint(message)\n"
    "\t\t\tEND\n"
    "\t\tEND\n"
    "\t\tMATCH json::parse(\"[\" * 128 + \"1\" + \"]\" * 128):\n"
    "\t\t\tCASE Success(IMMUTABLE VALUE value):\n"
    "\t\t\t\tBIND total + len(json::stringify(value)) "
    "TO total\n"
    "\t\t\tEND\n"
    "\t\t\tCASE Failure(IMMUTABLE VALUE message):\n"
    "\t\t\t\tprint(message)\n"
    "\t\t\tEND\n"
    "\t\tEND\n"
    "\t\tBIND round + 1 TO round\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

/* Direct calls with a minimal VM: the parse entry point
   reads only the program enum table and the stats pointer,
   so invalid-UTF-8 byte strings can be fed exactly. */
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

/* Parses data[0..length), asserts the Result variant, the
   Failure message when one is given, and the exact number
   of input scans the parse ran. */
static void expect_direct(DirectVm *direct, const char *data,
                          size_t length, size_t variant,
                          const char *message, size_t scans) {
    size_t before = direct->stats.json_input_scans;
    FreyaValue result = freya_vm_json_parse(
        &direct->vm, 1, freya_value_string(data, length));
    TEST_ASSERT_EQUAL_UINT(variant, result.enum_variant);
    if (message != NULL) {
        TEST_ASSERT_EQUAL_STRING(
            message,
            freya_value_enum_payload_borrowed(&result).string->data);
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        scans, direct->stats.json_input_scans - before,
        "input scan count changed");
    freya_value_release(result);
}

#define EXPECT_LITERAL(direct, literal, variant, message, scans) \
    expect_direct(direct, literal, sizeof(literal) - 1, variant, \
                  message, scans)

void test_regression_196_json_parse_happy_path_scan(void) {
    char source[8192];
    size_t baseline = freya_runtime_live_objects();
    RunResult jit;
    RunResult vm;
    RunResult happy;
    DirectVm direct;
    char deep[1024];
    char expected[256];
    size_t at;

    snprintf(source, sizeof source, "%s%s", SHOW, SEMANTICS_TAIL);
    jit = run_source_options(source, 1, 1);
    vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_TRUE_MESSAGE(
        strstr(jit.output,
               "invalid JSON at byte 1: unexpected character, "
               "expected a string for object key\n"
               "invalid JSON at byte 6: trailing characters "
               "after the JSON value\n"
               "invalid JSON at byte 0: unexpected end of JSON "
               "input\n"
               "invalid JSON at byte 3: unexpected end of JSON "
               "input\n"
               "invalid JSON at byte 0: number is out of float "
               "range\n"
               "invalid JSON at byte 0: number is out of float "
               "range\n"
               "0\n"
               "invalid JSON at byte 128: JSON nesting is "
               "deeper than 128\n") == jit.output,
        jit.output);
    TEST_ASSERT_TRUE_MESSAGE(
        strstr(jit.output,
               "invalid JSON at byte 640: JSON nesting is "
               "deeper than 128\n"
               "invalid JSON at byte 1: unexpected character, "
               "expected a valid JSON value\n"
               "invalid JSON at byte 128: JSON nesting is "
               "deeper than 128\n"
               "invalid JSON at byte 128: JSON nesting is "
               "deeper than 128\n"
               "invalid JSON at byte 1: number is out of float "
               "range\n"
               "invalid JSON at byte 128: JSON nesting is "
               "deeper than 128\n"
               "invalid JSON at byte 12: no low surrogate in "
               "string\n"
               "invalid JSON at byte 6: invalid high surrogate "
               "in string\n") != NULL,
        jit.output);
    TEST_ASSERT_TRUE_MESSAGE(
        strstr(jit.output,
               "{\"a\":3}\n"
               "\"brackets [[[[ {{ in string\"\n") != NULL,
        jit.output);
    TEST_ASSERT_TRUE_MESSAGE(
        strstr(jit.output,
               "invalid JSON at byte 3: unexpected end of "
               "data\n"
               "invalid JSON at byte 2: trailing comma is not "
               "allowed\n"
               "invalid JSON at byte 0: number with leading "
               "zero is not allowed\n"
               "invalid JSON at byte 13: unexpected end of "
               "data\n"
               "[true,false,null]\n") != NULL,
        jit.output);

    /* The teeth: one hundred successful parses, zero scans.
       Either pre-scan re-enabled counts at least one scan
       per parse and cannot meet this. */
    happy = run_source_options(HAPPY_SOURCE, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, happy.status,
                                  happy.diagnostics);
    TEST_ASSERT_EQUAL_STRING("16300\n", happy.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        0, happy.stats.json_input_scans,
        "successful json::parse scanned its input");

    direct_init(&direct);
    /* Successful parses scan nothing, including unicode, a
       BOM inside a string, escapes, and duplicate keys. */
    EXPECT_LITERAL(&direct, "\"caf\xc3\xa9 \xf0\x9f\x98\x80\"",
                   0, NULL, 0);
    EXPECT_LITERAL(&direct, "\"\xef\xbb\xbf\"", 0, NULL, 0);
    EXPECT_LITERAL(&direct, "{\"a\":1,\"a\":2,\"\\u0061\":3}",
                   0, NULL, 0);
    EXPECT_LITERAL(&direct, "{\"a\\u0000b\":\"c\\u0000d\"}",
                   0, NULL, 0);
    /* Invalid UTF-8 outranks syntax, trailing content,
       overflow, and the depth cap; the UTF-8 scan alone
       classifies it, so exactly one scan runs. */
    EXPECT_LITERAL(&direct, "\"\xc0\xaf\"", 1,
                   "invalid JSON at byte 1: invalid UTF-8 "
                   "encoding in JSON input",
                   1);
    EXPECT_LITERAL(&direct, "\"\xed\xa0\x80\"", 1,
                   "invalid JSON at byte 1: invalid UTF-8 "
                   "encoding in JSON input",
                   1);
    EXPECT_LITERAL(&direct, "{bad \xff", 1,
                   "invalid JSON at byte 5: invalid UTF-8 "
                   "encoding in JSON input",
                   1);
    EXPECT_LITERAL(&direct, "[1] \xff", 1,
                   "invalid JSON at byte 4: invalid UTF-8 "
                   "encoding in JSON input",
                   1);
    EXPECT_LITERAL(&direct, "[1e999,\xff]", 1,
                   "invalid JSON at byte 7: invalid UTF-8 "
                   "encoding in JSON input",
                   1);
    EXPECT_LITERAL(&direct, "\xff", 1,
                   "invalid JSON at byte 0: invalid UTF-8 "
                   "encoding in JSON input",
                   1);
    /* A BOM before the value is yyjson's diagnostic, kept. */
    EXPECT_LITERAL(&direct, "\xef\xbb\xbf[1]", 1,
                   "invalid JSON at byte 0: byte order mark "
                   "(BOM) is not supported",
                   2);
    /* Empty, trailing, and overflow keep their messages;
       both scans run to classify a yyjson failure. */
    EXPECT_LITERAL(&direct, "", 1,
                   "invalid JSON at byte 0: unexpected end of "
                   "JSON input",
                   2);
    EXPECT_LITERAL(&direct, " \t\n", 1,
                   "invalid JSON at byte 3: unexpected end of "
                   "JSON input",
                   2);
    EXPECT_LITERAL(&direct, "[1] extra", 1,
                   "invalid JSON at byte 4: trailing characters "
                   "after the JSON value",
                   2);
    EXPECT_LITERAL(&direct, "1e999", 1,
                   "invalid JSON at byte 0: number is out of "
                   "float range",
                   2);

    /* Nesting at the cap succeeds with no scan; one past it
       fails at the bracket past the cap, classified by the
       two scans after conversion stops. Mixed containers
       count together, and a deep branch after a converted
       sibling still names its own bracket. */
    memset(deep, '[', 128);
    deep[128] = '1';
    memset(deep + 129, ']', 128);
    expect_direct(&direct, deep, 257, 0, NULL, 0);
    memset(deep, '[', 129);
    deep[129] = '1';
    memset(deep + 130, ']', 129);
    expect_direct(&direct, deep, 259, 1,
                  "invalid JSON at byte 128: JSON nesting is "
                  "deeper than 128",
                  2);
    at = 0;
    for (at = 0; at < 64; at++) {
        memcpy(deep + at * 6, "[{\"a\":", 6);
    }
    deep[384] = '1';
    for (at = 0; at < 64; at++) {
        memcpy(deep + 385 + at * 2, "}]", 2);
    }
    expect_direct(&direct, deep, 513, 0, NULL, 0);
    memcpy(deep, "[{\"a\":", 6);
    for (at = 0; at < 64; at++) {
        memcpy(deep + 6 + at * 6, "[{\"a\":", 6);
    }
    deep[390] = '1';
    for (at = 0; at < 65; at++) {
        memcpy(deep + 391 + at * 2, "}]", 2);
    }
    snprintf(expected, sizeof expected,
             "invalid JSON at byte %zu: JSON nesting is "
             "deeper than 128",
             (size_t)384);
    expect_direct(&direct, deep, 521, 1, expected, 2);
    /* A converted sibling before the deep branch: the
       partial result releases and the offset is the deep
       bracket, not the sibling. */
    memcpy(deep, "[\"sibling\",", 11);
    memset(deep + 11, '[', 129);
    deep[140] = '1';
    memset(deep + 141, ']', 129);
    deep[270] = ']';
    snprintf(expected, sizeof expected,
             "invalid JSON at byte %zu: JSON nesting is "
             "deeper than 128",
             (size_t)(11 + 127));
    expect_direct(&direct, deep, 271, 1, expected, 2);
    /* Invalid UTF-8 inside a too-deep document still wins. */
    memset(deep, '[', 129);
    memcpy(deep + 129, "\"\xff\"", 3);
    memset(deep + 132, ']', 129);
    expect_direct(&direct, deep, 261, 1,
                  "invalid JSON at byte 130: invalid UTF-8 "
                  "encoding in JSON input",
                  1);

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
