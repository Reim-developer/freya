#include <string.h>

#include "freya/bytecode.h"
#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/jit.h"
#include "freya/lexer.h"
#include "freya/parser.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: reading one field copied the whole structure.
   LOAD_LOCAL retained a structure by allocating a fresh field
   array and retaining every field, FIELD_LOAD then retained
   the one field wanted and released the copy, so a hot
   p.x + p.y loop paid two structure copies and two helper
   calls per iteration. A field or index path rooted at a
   local now compiles to one borrowed LOAD_PATH walk that
   retains only the final value, emitted inline on the general
   JIT path for field walks and a single index step, with a
   one-step field store inline beside it. The opcode counts
   are the teeth: without the borrowed load main is full of
   FIELD_LOAD copies again. Semantics are locked beside them:
   a reference field reads and writes through its cell, an
   alias observes the same place, a copy does not, a computed
   index still observes the snapshot the load-then-step
   sequence took (swap replaces the array, the read still sees
   the old first element), pattern and tuple extraction borrow
   through payload and field steps, and a bounds error keeps
   its exact diagnostic in both engines. */

static const char *LOAD_PATH_SOURCE =
    "PRIVATE STRUCTURE Inner:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD name: string\n"
    "END STRUCTURE Inner\n"
    "PRIVATE STRUCTURE Outer:\n"
    "\tPUBLIC MUTABLE VALUE FIELD inner: Inner\n"
    "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF integer\n"
    "\tPUBLIC MUTABLE REFERENCE FIELD link: Inner\n"
    "\tPUBLIC MUTABLE VALUE FIELD count: integer\n"
    "END STRUCTURE Outer\n"
    "PRIVATE FUNCTION swap(IMMUTABLE REFERENCE outer: Outer) RETURNS IMMUTABLE VALUE integer:\n"
    "\tBIND ARRAY 100, 200 END TO outer.items\n"
    "\tRETURN 0\n"
    "END FUNCTION swap\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE inner: Inner = NEW Inner(x: 10, name: \"a\")\n"
    "\tMUTABLE VALUE VARIABLE outer: Outer = NEW Outer(inner: inner, items: ARRAY 5, 6, 7 END, link: inner, count: 3)\n"
    "\tIMMUTABLE REFERENCE VARIABLE alias: Outer = outer\n"
    "\tprint(outer.inner.x)\n"
    "\tprint(alias.inner.name)\n"
    "\tprint(outer.link.x)\n"
    "\tBIND 99 TO outer.link.x\n"
    "\tprint(inner.x)\n"
    "\tprint(outer.inner.x)\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 1\n"
    "\tprint(outer.items AT i)\n"
    "\tprint(outer.items AT swap(outer))\n"
    "\tprint(outer.items AT 1)\n"
    "\tMUTABLE VALUE VARIABLE points: ARRAY OF Inner = ARRAY NEW Inner(x: 1, name: \"p\"), NEW Inner(x: 2, name: \"q\") END\n"
    "\tprint((points AT i).x)\n"
    "\tprint((points AT 0).name)\n"
    "\tMUTABLE VALUE VARIABLE pair: (Inner, integer) = (NEW Inner(x: 7, name: \"t\"), 8)\n"
    "\tprint(pair.0.x + pair.1)\n"
    "\tMUTABLE VALUE VARIABLE maybe: Maybe OF Inner = Some(NEW Inner(x: 9, name: \"m\"))\n"
    "\tMATCH maybe:\n"
    "\t\tCASE Some(IMMUTABLE VALUE found):\n"
    "\t\t\tprint(found.x)\n"
    "\t\tEND\n"
    "\t\tCASE None:\n"
    "\t\t\tprint(0)\n"
    "\t\tEND\n"
    "\tEND\n"
    "\tBIND \"b\" TO outer.inner.name\n"
    "\tprint(outer.inner.name)\n"
    "\tprint(inner.name)\n"
    "\tMUTABLE VALUE VARIABLE copy: Outer = outer\n"
    "\tBIND 123 TO copy.inner.x\n"
    "\tprint(outer.inner.x)\n"
    "\tprint(copy.inner.x)\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tFOR IMMUTABLE VALUE n: integer IN 0..1000:\n"
    "\t\tBIND outer.inner.x + 1 TO outer.inner.x\n"
    "\t\tBIND total + outer.inner.x + alias.count TO total\n"
    "\tEND\n"
    "\tprint(total)\n"
    "\tprint(outer.inner.x)\n"
    "END FUNCTION main\n";

static const char *BOUNDS_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 10, 20 END\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 5\n"
    "\tprint(xs AT i)\n"
    "END FUNCTION main\n";

/* Counts one opcode in the named function of the compiled
   source, walking instruction boundaries with the shared
   decoding so operand bytes never count as opcodes. */
static size_t count_opcode(const char *source, const char *name,
                           FreyaOpcode wanted) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult lexed;
    FreyaParseResult parsed;
    FreyaCompiledProgram *compiled;
    size_t count = 0;
    size_t i;
    freya_diag_init(&diags);
    lexed = freya_lex(arena, source, strlen(source), &diags);
    parsed = freya_parse(arena, &lexed, &diags);
    TEST_ASSERT_TRUE(freya_check(arena, &parsed.program, &diags));
    compiled = freya_compile(arena, &parsed.program, &diags);
    TEST_ASSERT_NOT_NULL(compiled);
    for (i = 0; i < compiled->function_count; i++) {
        const FreyaChunk *chunk = &compiled->functions[i].chunk;
        size_t offset = 0;
        if (strcmp(compiled->functions[i].name, name) != 0) {
            continue;
        }
        while (offset < chunk->count) {
            size_t length = freya_bytecode_instruction_length(
                chunk, offset);
            TEST_ASSERT_TRUE(length > 0);
            if ((FreyaOpcode)chunk->code[offset] == wanted) {
                count++;
            }
            offset += length;
        }
    }
    freya_compiled_program_free(compiled);
    freya_arena_free(arena);
    return count;
}

void test_regression_187_jit_load_path(void) {
    RunResult jit = run_source_options(LOAD_PATH_SOURCE, 1, 1);
    RunResult vm = run_source_options(LOAD_PATH_SOURCE, 0, 1);
    RunResult bounds_jit = run_source_options(BOUNDS_SOURCE, 1, 1);
    RunResult bounds_vm = run_source_options(BOUNDS_SOURCE, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "10\na\n10\n99\n10\n6\n5\n200\n2\np\n15\n9\nb\na\n"
        "10\n123\n513500\n1010\n",
        jit.output);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
    /* The borrowed walk replaced every field copy in main;
       the one remaining INDEX_LOAD is the computed-index
       snapshot read. */
    TEST_ASSERT_TRUE(count_opcode(LOAD_PATH_SOURCE, "main",
                                  FREYA_OPCODE_LOAD_PATH) >= 20);
    TEST_ASSERT_EQUAL_UINT(
        0, count_opcode(LOAD_PATH_SOURCE, "main",
                        FREYA_OPCODE_FIELD_LOAD));
    TEST_ASSERT_EQUAL_UINT(
        1, count_opcode(LOAD_PATH_SOURCE, "main",
                        FREYA_OPCODE_INDEX_LOAD));
    TEST_ASSERT_TRUE(count_opcode(LOAD_PATH_SOURCE, "main",
                                  FREYA_OPCODE_STORE_PATH) >= 1);
    TEST_ASSERT_EQUAL_INT(1, bounds_jit.status);
    TEST_ASSERT_EQUAL_INT(bounds_vm.status, bounds_jit.status);
    TEST_ASSERT_EQUAL_STRING(bounds_vm.output, bounds_jit.output);
    TEST_ASSERT_EQUAL_STRING(bounds_vm.diagnostics,
                             bounds_jit.diagnostics);
    TEST_ASSERT_NOT_NULL(strstr(
        bounds_jit.diagnostics,
        "array index 5 is out of bounds for length 2"));
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 1,
                             "load path function did not compile");
    TEST_ASSERT_TRUE(jit.stats.jit_calls >= 1);
#endif
}
