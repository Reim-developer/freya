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
        "private enumeration Shape:\n"
        "\tCircle(integer)\n"
        "\tSquare(integer)\n"
        "end\n"
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "\tpublic field y: integer\n"
        "\tpublic field name: string\n"
        "end\n"
        "private generator function gen(n: integer) returns Iterator<integer>:\n"
        "\tfor i: integer in 0..n:\n"
        "\t\tyield i % 7\n"
        "\tend\n"
        "end\n"
        "private function helper() returns integer:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..20000:\n"
        "\t\tvariable s: Shape = i % 2 == 0 ? Shape::Circle(i % 5) : Shape::Square(i % 3)\n"
        "\t\ttotal += match s { case Circle(r) => r, case Square(q) => q }\n"
        "\t\tvariable p: Point = new Point(x: i % 7, y: i % 11, name: \"pt\")\n"
        "\t\tvariable q: Point = p\n"
        "\t\ttotal += q.x + q.y + len(q.name)\n"
        "\t\tvariable t: (integer, string) = (i % 13, \"tu\")\n"
        "\t\ttotal += t.0 + len(t.1)\n"
        "\t\tmutable variable m: Map<string, integer> = Map<string, integer> { \"a\": i % 7 }\n"
        "\t\tm.insert(\"b\", i % 11)\n"
        "\t\ttotal += m.get(\"a\").value_or(0) + m.get(\"b\").value_or(0)\n"
        "\t\tvariable text: string = \"fre\" + \"ya\"\n"
        "\t\ttotal += len(text)\n"
        "\t\tfor v: integer in gen(3):\n"
        "\t\t\ttotal += v\n"
        "\t\tend\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(helper())\n"
        "end\n",
        "709955\n");

    /* Growth out of pooled storage: a pooled small string
       appended past its class, a pooled array reserved past its
       class, and a pooled map grown by inserts. The grown
       objects are then dropped and smaller ones allocated again,
       so stale capacity or contents would show. */
    expect_pooled(
        "private function helper() returns integer:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..2000:\n"
        "\t\tmutable variable s: string = \"x\"\n"
        "\t\tfor j: integer in 0..300:\n"
        "\t\t\ts += \"y\"\n"
        "\t\tend\n"
        "\t\ttotal += len(s)\n"
        "\t\tmutable variable xs: integer[] = [1]\n"
        "\t\tfor j: integer in 0..200:\n"
        "\t\t\txs.push(j)\n"
        "\t\tend\n"
        "\t\ttotal += len(xs) + xs[200]\n"
        "\t\tmutable variable m: Map<integer, integer> = Map<integer, integer> {}\n"
        "\t\tfor j: integer in 0..100:\n"
        "\t\t\tm.insert(j, j * 2)\n"
        "\t\tend\n"
        "\t\ttotal += len(m) + m.get(99).value_or(0)\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(helper())\n"
        "end\n",
        "1998000\n");

    /* Objects above the largest pool class take the malloc path
       and still return the live count to baseline. */
    expect_pooled(
        "private structure Wide:\n"
        "\tpublic field a: integer\n"
        "\tpublic field b: integer\n"
        "\tpublic field c: integer\n"
        "\tpublic field d: integer\n"
        "\tpublic field e: integer\n"
        "\tpublic field f: integer\n"
        "\tpublic field g: integer\n"
        "\tpublic field h: integer\n"
        "\tpublic field i: integer\n"
        "\tpublic field j: integer\n"
        "\tpublic field k: integer\n"
        "\tpublic field l: integer\n"
        "\tpublic field m: integer\n"
        "\tpublic field n: integer\n"
        "\tpublic field o: integer\n"
        "\tpublic field p: integer\n"
        "\tpublic field q: integer\n"
        "end\n"
        "private function helper() returns integer:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..5000:\n"
        "\t\tvariable w: Wide = new Wide(a: 1, b: 2, c: 3, d: 4, e: 5, f: 6, g: 7, h: 8, i: 9, j: 10, k: 11, l: 12, m: 13, n: 14, o: 15, p: 16, q: i % 7)\n"
        "\t\tmutable variable xs: integer[] = []\n"
        "\t\tfor j: integer in 0..100:\n"
        "\t\t\txs.push(j)\n"
        "\t\tend\n"
        "\t\tmutable variable s: string = \"\"\n"
        "\t\tfor j: integer in 0..40:\n"
        "\t\t\ts += \"0123456789\"\n"
        "\t\tend\n"
        "\t\ttotal += w.q + len(xs) + len(s)\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(helper())\n"
        "end\n",
        "2514995\n");

    /* Cycle collection into the pools under aggressive GC:
       collected arrays and field storage are pooled and reused
       by later iterations, reachable cycles survive, and the
       live count returns to baseline. */
    {
        const char *source =
            "private structure Node:\n"
            "\tpublic field items: Node[]\n"
            "\tpublic field value: integer\n"
            "end\n"
            "private function helper() returns integer:\n"
            "\tmutable variable keep: Node[] = [new Node(items: [], value: 7)]\n"
            "\tkeep[0].items = keep\n"
            "\tmutable variable total: integer = 0\n"
            "\tfor i: integer in 0..5000:\n"
            "\t\tmutable variable nodes: Node[] = [new Node(items: [], value: i)]\n"
            "\t\tnodes[0].items = nodes\n"
            "\t\ttotal += nodes[0].items[0].value\n"
            "\tend\n"
            "\treturn total + keep[0].items[0].value\n"
            "end\n"
            "private function main() returns void:\n"
            "\tprint(helper())\n"
            "end\n";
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
