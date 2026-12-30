#include <string.h>

#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/jit.h"
#include "freya/lexer.h"
#include "freya/parser.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a scalar function using print, assert, abs, min,
   max, sqrt, floor, or ceil fell to the general JIT path
   because CALL_BUILTIN was not in the scalar subset, so a hot
   main whose only non-scalar operation was printing its result
   paid boxed helper calls for its whole loop. The scalar path
   now emits those builtins on x86-64 and ARM64 once operand
   kind inference proves the operand kind by dataflow over
   locals and the operand stack: the builtin id alone does not
   state it (print also takes string, character, and sized
   numerics; abs and min/max share ids with the sized
   numerics; sqrt, floor, and ceil share theirs with f32; an
   assert message is a string). The kind assertions are the
   teeth: without the scalar builtin allowance main and step
   analyze as general and this test fails. Semantics stay the
   VM semantics exactly: print formats and flushes through the
   shared handler, a failed assert reports at its own span,
   abs of INT64_MIN overflows, min and max take the second
   operand unless the first strictly wins (NaN on either side
   and equal signed zeros yield the second operand), sqrt of
   a negative float is a runtime error while sqrt of NaN is
   NaN, and floor and ceil preserve NaN, infinities, and
   signed zeros. */

static FreyaJitKind analyze_named(const char *source,
                                  const char *name) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult lexed;
    FreyaParseResult parsed;
    FreyaCompiledProgram *compiled;
    FreyaJitKind kind = FREYA_JIT_NONE;
    size_t i;
    freya_diag_init(&diags);
    lexed = freya_lex(arena, source, strlen(source), &diags);
    parsed = freya_parse(arena, &lexed, &diags);
    TEST_ASSERT_TRUE(freya_check(arena, &parsed.program, &diags));
    compiled = freya_compile(arena, &parsed.program, &diags);
    TEST_ASSERT_NOT_NULL(compiled);
    for (i = 0; i < compiled->function_count; i++) {
        if (strcmp(compiled->functions[i].name, name) == 0) {
            if (!freya_jit_analyze(compiled, i, &kind, NULL,
                                   NULL)) {
                kind = FREYA_JIT_NONE;
            }
        }
    }
    freya_compiled_program_free(compiled);
    freya_arena_free(arena);
    return kind;
}

static void assert_same_as_vm(const char *source, int status) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT(status, jit.status);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
}

static const char *BUILTIN_SOURCE =
    "PRIVATE FUNCTION step(IMMUTABLE VALUE x: integer, IMMUTABLE VALUE y: float) RETURNS IMMUTABLE VALUE float:\n"
    "\tIMMUTABLE VALUE VARIABLE a: integer = abs(x)\n"
    "\tIMMUTABLE VALUE VARIABLE b: integer = min(a, 1000000)\n"
    "\tIMMUTABLE VALUE VARIABLE c: integer = max(b, 3)\n"
    "\tIMMUTABLE VALUE VARIABLE d: float = min(y, 4.0)\n"
    "\tIMMUTABLE VALUE VARIABLE e: float = max(d, 1.0)\n"
    "\tRETURN sqrt(e) + floor(2.7) + ceil(2.1) + "
    "sqrt(abs(y - 3.0))\n"
    "END FUNCTION step\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE total: float = 0.0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 100:\n"
    "\t\tBIND total + step(0 - i, 2.0) TO total\n"
    "\t\tassert(total GREATER THAN 0.0)\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "\tprint(TRUE)\n"
    "\tprint(42)\n"
    "\tIMMUTABLE VALUE VARIABLE inf: float = 1.0e308 * 10.0\n"
    "\tIMMUTABLE VALUE VARIABLE nan: float = inf - inf\n"
    "\tprint(min(nan, 1.0))\n"
    "\tprint(max(nan, 1.0))\n"
    "\tprint(min(0.0 * (0.0 - 1.0), 0.0))\n"
    "\tprint(max(0.0, 0.0 * (0.0 - 1.0)))\n"
    "\tprint(sqrt(nan))\n"
    "\tprint(floor(0.0 - 2.1))\n"
    "\tprint(ceil(0.0 - 2.7))\n"
    "\tprint(floor(0.0 - 0.5))\n"
    "\tprint(ceil(0.0 - 0.5))\n"
    "\tprint(floor(inf))\n"
    "\tprint(ceil(0.0 - inf))\n"
    "\tprint(floor(nan))\n"
    "\tprint(abs(0 - 5) + min(3, 7) + max(3, 7))\n"
    "\tprint(abs(0.0 - 2.5))\n"
    "END FUNCTION main\n";

void test_regression_186_jit_scalar_builtin(void) {
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_EQUAL_INT(FREYA_JIT_SCALAR,
                          analyze_named(BUILTIN_SOURCE, "step"));
    TEST_ASSERT_EQUAL_INT(FREYA_JIT_SCALAR,
                          analyze_named(BUILTIN_SOURCE, "main"));
#else
    TEST_ASSERT_EQUAL_INT(FREYA_JIT_NONE,
                          analyze_named(BUILTIN_SOURCE, "main"));
#endif
    assert_same_as_vm(BUILTIN_SOURCE, 0);
    {
        RunResult jit = run_source_options(BUILTIN_SOURCE, 1, 1);
        TEST_ASSERT_NOT_NULL(strstr(jit.output, "true\n42\n"));
        TEST_ASSERT_NOT_NULL(
            strstr(jit.output, "1\n1\n0\n-0\n"));
        TEST_ASSERT_NOT_NULL(strstr(
            jit.output, "-3\n-2\n-1\n-0\ninf\n-inf\n"));
        TEST_ASSERT_NOT_NULL(strstr(jit.output, "15\n2.5\n"));
    }

    /* abs of INT64_MIN overflows exactly as on the VM, after
       enough calls that the helper is native. */
    assert_same_as_vm(
        "PRIVATE FUNCTION magnitude(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN abs(x)\n"
        "END FUNCTION magnitude\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tBIND total + magnitude(0 - i) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(magnitude(0 - 9223372036854775807 - 1))\n"
        "END FUNCTION main\n",
        1);

    /* sqrt of a negative float is the same runtime error. */
    assert_same_as_vm(
        "PRIVATE FUNCTION root(IMMUTABLE VALUE x: float) RETURNS IMMUTABLE VALUE float:\n"
        "\tRETURN sqrt(x)\n"
        "END FUNCTION root\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE total: float = 0.0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tBIND total + root(2.0) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(root(0.0 - 1.0))\n"
        "END FUNCTION main\n",
        1);

    /* A failed assert in a hot scalar loop reports the same
       diagnostic at the same span, after the same output. */
    assert_same_as_vm(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tassert(i LESS THAN 50)\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(i)\n"
        "END FUNCTION main\n",
        1);

    /* print and assert inside a small leaf inlined into a
       scalar caller: the operand kind is proven through the
       splice stores, and a failed assert reports the callee
       span. */
    assert_same_as_vm(
        "PRIVATE FUNCTION show(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(x)\n"
        "END FUNCTION show\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 5:\n"
        "\t\tshow(i)\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "END FUNCTION main\n",
        0);
    assert_same_as_vm(
        "PRIVATE FUNCTION check(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE void:\n"
        "\tassert(x LESS THAN 3)\n"
        "END FUNCTION check\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tcheck(i)\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "END FUNCTION main\n",
        1);

    /* The declines: a string print, a sized numeric print, an
       assert message, and f32 and i32 math keep main on the
       general path, where the shared handler owns the kind. */
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_EQUAL_INT(
        FREYA_JIT_GENERAL,
        analyze_named(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 3:\n"
            "\t\tprint(\"tick\")\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "END FUNCTION main\n",
            "main"));
    TEST_ASSERT_EQUAL_INT(
        FREYA_JIT_GENERAL,
        analyze_named(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE answer: i32 = 40i32 + 2i32\n"
            "\tprint(answer)\n"
            "\tprint(abs(answer))\n"
            "END FUNCTION main\n",
            "main"));
    TEST_ASSERT_EQUAL_INT(
        FREYA_JIT_GENERAL,
        analyze_named(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tassert(TRUE, \"ready\")\n"
            "\tprint(floor(2.7f32))\n"
            "END FUNCTION main\n",
            "main"));
#endif
    assert_same_as_vm(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE answer: i32 = 40i32 + 2i32\n"
        "\tprint(answer)\n"
        "\tprint(abs(0i32 - answer))\n"
        "\tprint(floor(2.7f32))\n"
        "\tassert(TRUE, \"ready\")\n"
        "END FUNCTION main\n",
        0);
}
