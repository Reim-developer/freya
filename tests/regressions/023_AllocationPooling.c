#include "unity.h"
#include "../test_util.h"

#include "freya/gc.h"
#include "freya/value.h"

/* Regression: small short-lived heap objects (enum payloads,
   struct and tuple field arrays, array-like objects including
   maps and generator state, small strings) are pooled in bounded
   free lists per size class and reused instead of returning to
   malloc every iteration. Pooling must be invisible: pooled
   storage holds no owned references, headers and GC state are
   reinitialized on reuse, the live-object count returns to
   baseline, and objects above the largest pool class, growth
   out of a pooled object (string append, array reserve, map
   insert), and cycle collection into the pools all behave
   exactly as unpooled allocation did. */

static void expect_pooled(const char *source, const char *output) {
    size_t baseline = freya_runtime_live_objects();
    RunResult jit =
        run_source_options(source, 1, FREYA_JIT_DEFAULT_THRESHOLD);
    RunResult plain = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, jit.output);
    TEST_ASSERT_EQUAL_INT(plain.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(plain.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(plain.diagnostics, jit.diagnostics);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked through allocation pools");
}

void test_regression_023_allocation_pooling(void) {
    /* Churn every pooled shape in one loop, then reuse the same
       pools in a second run of the same program shape. */
    expect_pooled(
        "PRIVATE ENUMERATION Shape:\n"
        "\tCircle(integer)\n"
        "\tSquare(integer)\n"
        "END ENUMERATION Shape\n"
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC FIELD x: integer\n"
        "\tPUBLIC FIELD y: integer\n"
        "\tPUBLIC FIELD name: string\n"
        "END STRUCTURE Point\n"
        "PRIVATE GENERATOR FUNCTION gen(n: integer) RETURNS Iterator OF integer:\n"
        "\tFOR i: integer IN 0..n:\n"
        "\t\tYIELD i % 7\n"
        "\tEND\n"
        "END FUNCTION gen\n"
        "PRIVATE FUNCTION helper() RETURNS integer:\n"
        "\tMUTABLE VARIABLE total: integer = 0\n"
        "\tFOR i: integer IN 0..20000:\n"
        "\t\tVARIABLE s: Shape = CHOOSE Shape::Circle(i % 5) WHEN i % 2 EQUAL 0 OTHERWISE Shape::Square(i % 3)\n"
        "\t\tBIND total + (MATCH s { CASE Circle(r) THEN r, CASE Square(q) THEN q }) TO total\n"
        "\t\tVARIABLE p: Point = NEW Point(x: i % 7, y: i % 11, name: \"pt\")\n"
        "\t\tVARIABLE q: Point = p\n"
        "\t\tBIND total + (q.x + q.y + len(q.name)) TO total\n"
        "\t\tVARIABLE t: (integer, string) = (i % 13, \"tu\")\n"
        "\t\tBIND total + (t.0 + len(t.1)) TO total\n"
        "\t\tMUTABLE VARIABLE m: Map OF string TO integer = Map OF string TO integer { \"a\": i % 7 }\n"
        "\t\tm.insert(\"b\", i % 11)\n"
        "\t\tBIND total + (m.get(\"a\").value_or(0) + m.get(\"b\").value_or(0)) TO total\n"
        "\t\tVARIABLE text: string = \"fre\" + \"ya\"\n"
        "\t\tBIND total + len(text) TO total\n"
        "\t\tFOR v: integer IN gen(3):\n"
        "\t\t\tBIND total + v TO total\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION helper\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(helper())\n"
        "END FUNCTION main\n",
        "709955\n");

    /* Growth out of pooled storage: a pooled small string
       appended past its class, a pooled array reserved past its
       class, and a pooled map grown by inserts. The grown
       objects are then dropped and smaller ones allocated again,
       so stale capacity or contents would show. */
    expect_pooled(
        "PRIVATE FUNCTION helper() RETURNS integer:\n"
        "\tMUTABLE VARIABLE total: integer = 0\n"
        "\tFOR i: integer IN 0..2000:\n"
        "\t\tMUTABLE VARIABLE s: string = \"x\"\n"
        "\t\tFOR j: integer IN 0..300:\n"
        "\t\t\tBIND s + \"y\" TO s\n"
        "\t\tEND\n"
        "\t\tBIND total + len(s) TO total\n"
        "\t\tMUTABLE VARIABLE xs: ARRAY OF integer = ARRAY 1 END\n"
        "\t\tFOR j: integer IN 0..200:\n"
        "\t\t\txs.push(j)\n"
        "\t\tEND\n"
        "\t\tBIND total + (len(xs) + xs AT 200) TO total\n"
        "\t\tMUTABLE VARIABLE m: Map OF integer TO integer = Map OF integer TO integer {}\n"
        "\t\tFOR j: integer IN 0..100:\n"
        "\t\t\tm.insert(j, j * 2)\n"
        "\t\tEND\n"
        "\t\tBIND total + (len(m) + m.get(99).value_or(0)) TO total\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION helper\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(helper())\n"
        "END FUNCTION main\n",
        "1998000\n");

    /* Objects above the largest pool class take the malloc path
       and still return the live count to baseline. */
    expect_pooled(
        "PRIVATE STRUCTURE Wide:\n"
        "\tPUBLIC FIELD a: integer\n"
        "\tPUBLIC FIELD b: integer\n"
        "\tPUBLIC FIELD c: integer\n"
        "\tPUBLIC FIELD d: integer\n"
        "\tPUBLIC FIELD e: integer\n"
        "\tPUBLIC FIELD f: integer\n"
        "\tPUBLIC FIELD g: integer\n"
        "\tPUBLIC FIELD h: integer\n"
        "\tPUBLIC FIELD i: integer\n"
        "\tPUBLIC FIELD j: integer\n"
        "\tPUBLIC FIELD k: integer\n"
        "\tPUBLIC FIELD l: integer\n"
        "\tPUBLIC FIELD m: integer\n"
        "\tPUBLIC FIELD n: integer\n"
        "\tPUBLIC FIELD o: integer\n"
        "\tPUBLIC FIELD p: integer\n"
        "\tPUBLIC FIELD q: integer\n"
        "END STRUCTURE Wide\n"
        "PRIVATE FUNCTION helper() RETURNS integer:\n"
        "\tMUTABLE VARIABLE total: integer = 0\n"
        "\tFOR i: integer IN 0..5000:\n"
        "\t\tVARIABLE w: Wide = NEW Wide(a: 1, b: 2, c: 3, d: 4, e: 5, f: 6, g: 7, h: 8, i: 9, j: 10, k: 11, l: 12, m: 13, n: 14, o: 15, p: 16, q: i % 7)\n"
        "\t\tMUTABLE VARIABLE xs: ARRAY OF integer = ARRAY END\n"
        "\t\tFOR j: integer IN 0..100:\n"
        "\t\t\txs.push(j)\n"
        "\t\tEND\n"
        "\t\tMUTABLE VARIABLE s: string = EMPTY STRING\n"
        "\t\tFOR j: integer IN 0..40:\n"
        "\t\t\tBIND s + \"0123456789\" TO s\n"
        "\t\tEND\n"
        "\t\tBIND total + (w.q + len(xs) + len(s)) TO total\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION helper\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(helper())\n"
        "END FUNCTION main\n",
        "2514995\n");

    /* Cycle collection into the pools under aggressive GC:
       collected arrays and field storage are pooled and reused
       by later iterations, reachable cycles survive, and the
       live count returns to baseline. */
    {
        const char *source =
            "PRIVATE STRUCTURE Node:\n"
            "\tPUBLIC FIELD items: ARRAY OF Node\n"
            "\tPUBLIC FIELD value: integer\n"
            "END STRUCTURE Node\n"
            "PRIVATE FUNCTION helper() RETURNS integer:\n"
            "\tMUTABLE VARIABLE keep: ARRAY OF Node = ARRAY NEW Node(items: ARRAY END, value: 7) END\n"
            "\tBIND keep TO keep AT 0.items\n"
            "\tMUTABLE VARIABLE total: integer = 0\n"
            "\tFOR i: integer IN 0..5000:\n"
            "\t\tMUTABLE VARIABLE nodes: ARRAY OF Node = ARRAY NEW Node(items: ARRAY END, value: i) END\n"
            "\t\tBIND nodes TO nodes AT 0.items\n"
            "\t\tBIND total + nodes AT 0.items AT 0.value TO total\n"
            "\tEND\n"
            "\tRETURN total + keep AT 0.items AT 0.value\n"
            "END FUNCTION helper\n"
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tprint(helper())\n"
            "END FUNCTION main\n";
        size_t baseline = freya_runtime_live_objects();
        size_t previous = freya_gc_set_root_threshold(1);
        RunResult jit =
            run_source_options(source, 1, FREYA_JIT_DEFAULT_THRESHOLD);
        freya_gc_set_root_threshold(previous);
        RunResult plain = run_source_options(source, 0, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
        TEST_ASSERT_EQUAL_STRING("12497507\n", jit.output);
        TEST_ASSERT_EQUAL_STRING(plain.output, jit.output);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked through GC pooling");
    }
}
