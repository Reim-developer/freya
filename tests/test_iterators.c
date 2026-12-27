#include "freya/value.h"
#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void expect_no_leak(const char *source, const char *expected) {
    size_t baseline = freya_runtime_live_objects();
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, result.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline, freya_runtime_live_objects(),
                                   "heap objects leaked");
}

static const char *COUNTER =
    "private structure Counter:\n"
    "\tpublic field current: integer\n"
    "\tpublic field limit: integer\n"
    "end\n"
    "implement Iterator<integer> for Counter:\n"
    "\tpublic function next(mutable variable self: Counter) returns Option<integer>:\n"
    "\t\tif self.current >= self.limit:\n"
    "\t\t\treturn None\n"
    "\t\tend\n"
    "\t\tvariable value: integer = self.current\n"
    "\t\tself.current += 1\n"
    "\t\treturn Some(value)\n"
    "\tend\n"
    "end\n";

static void test_enum_and_match(void) {
    expect_output(
        "private enumeration Shape:\n"
        "\tCircle(float)\n"
        "\tRect(float)\n"
        "\tPoint\n"
        "end\n"
        "private function describe(shape: Shape) returns string:\n"
        "\tmatch shape:\n"
        "\t\tcase Shape::Circle(radius):\n"
        "\t\t\treturn \"circle\"\n"
        "\t\tend\n"
        "\t\tcase _:\n"
        "\t\t\treturn \"other\"\n"
        "\t\tend\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable shape: Shape = Shape::Circle(2.0)\n"
        "\tprint(describe(shape))\n"
        "\tprint(describe(Shape::Point))\n"
        "\tvariable area: float = match shape { case Circle(r) => r * r, "
        "case Rect(w) => w, case Point => 0.0 }\n"
        "\tprint(area)\n"
        "\tprint(shape == Shape::Circle(2.0))\n"
        "\tprint(shape != Shape::Point)\n"
        "end\n",
        "circle\nother\n4\ntrue\ntrue\n");
    expect_error("private enumeration Shape:\n"
                 "\tCircle(float)\n"
                 "\tPoint\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tvariable shape: Shape = Shape::Point\n"
                 "\tvariable x: integer = match shape { case Circle(r) => 1 }\n"
                 "\tprint(x)\n"
                 "end\n",
                 "not exhaustive");
    expect_error("private enumeration Shape:\n"
                 "\tCircle(float)\n"
                 "\tPoint\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tvariable shape: Shape = Shape::Point\n"
                 "\tvariable x: integer = match shape { case Point => 1, case Point => 2, "
                 "case _ => 3 }\n"
                 "\tprint(x)\n"
                 "end\n",
                 "unreachable");
}

static void test_option_and_generic_enum(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tvariable maybe: Option<integer> = Some(41)\n"
        "\tvariable none: Option<integer> = None\n"
        "\tvariable explicit: Option<string> = Some<string>(\"x\")\n"
        "\tprint(match maybe { case Some(v) => v + 1, case None => 0 })\n"
        "\tprint(match none { case Some(v) => v, case None => -1 })\n"
        "\tprint(match explicit { case Some(v) => v, case None => \"\" })\n"
        "\tvariable result: Result<integer, string> = Result<integer, string>::Success(7)\n"
        "\tprint(match result { case Success(v) => v, case Failure(message) => -1 })\n"
        "end\n",
        "42\n-1\nx\n7\n");
    expect_error("private function main() returns void:\n"
                 "\tvariable maybe: Option<integer> = Some(\"x\")\n"
                 "end\n",
                 "variant payload type mismatch");
}

static void test_builtin_iterators(void) {
    expect_output("private function main() returns void:\n"
                  "\tmutable variable xs: integer[] = [1, 2, 3]\n"
                  "\tfor x: integer in xs:\n"
                  "\t\tprint(x)\n"
                  "\t\txs[1] = 99\n"
                  "\tend\n"
                  "\tfor c: character in \"ab\":\n"
                  "\t\tprint(c)\n"
                  "\tend\n"
                  "\tfor i: integer in 0..3:\n"
                  "\t\tprint(i)\n"
                  "\tend\n"
                  "\tfor i: integer in 0..=2:\n"
                  "\t\tprint(i)\n"
                  "\tend\n"
                  "\tfor i: integer in 5..2:\n"
                  "\t\tprint(i)\n"
                  "\tend\n"
                  "\tfor i: integer in 9223372036854775806..="
                  "9223372036854775807:\n"
                  "\t\tprint(i)\n"
                  "\tend\n"
                  "end\n",
                  "1\n99\n3\na\nb\n0\n1\n2\n0\n1\n2\n"
                  "9223372036854775806\n9223372036854775807\n");
    expect_error("private function main() returns void:\n"
                 "\tfor x: string in [1, 2]:\n"
                 "\t\tprint(x)\n"
                 "\tend\n"
                 "end\n",
                 "loop variable type mismatch");
    expect_error("private function main() returns void:\n"
                 "\tfor x: integer in 42:\n"
                 "\t\tprint(x)\n"
                 "\tend\n"
                 "end\n",
                 "for loop requires");
}

static void test_user_iterator(void) {
    char source[4096];
    snprintf(source, sizeof source,
             "%s"
             "private function main() returns void:\n"
             "\tmutable variable counter: Counter = new Counter( current: 0, "
             "limit: 3 )\n"
             "\tfor n: integer in counter:\n"
             "\t\tprint(n)\n"
             "\tend\n"
             "\tprint(counter.current)\n"
             "\tmutable variable second: Counter = new Counter( current: 10, "
             "limit: 13 )\n"
             "\tfor n: integer in second:\n"
             "\t\tif n == 11:\n"
             "\t\t\tcontinue\n"
             "\t\tend\n"
             "\t\tprint(n)\n"
             "\t\tif n == 12:\n"
             "\t\t\tbreak\n"
             "\t\tend\n"
             "\tend\n"
             "\tprint(second.current)\n"
             "end\n",
             COUNTER);
    expect_no_leak(source, "0\n1\n2\n3\n10\n12\n13\n");
}

static void test_generic_iterator_and_method(void) {
    expect_output(
        "import std::typing from std as typing\n" "private generic structure Repeat where T: typing::AnyType:\n"
        "\tpublic field value: T\n"
        "\tpublic field remaining: integer\n"
        "end\n"
        "generic implement Iterator<T> for Repeat<T> where T: typing::AnyType:\n"
        "\tpublic function next(mutable variable self: Repeat<T>) returns Option<T>:\n"
        "\t\tif self.remaining <= 0:\n"
        "\t\t\treturn None\n"
        "\t\tend\n"
        "\t\tself.remaining -= 1\n"
        "\t\treturn Some(self.value)\n"
        "\tend\n"
        "end\n"
        "generic implement Repeat<T> where T: typing::AnyType:\n"
        "\tpublic generic function peek(self: Repeat<T>, fallback: U) where U: typing::AnyType returns U:\n"
        "\t\treturn fallback\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable repeat: Repeat<string> = new Repeat<string>( value: "
        "\"go\", remaining: 2 )\n"
        "\tprint(repeat.peek<string, integer>(7))\n"
        "\tfor word: string in repeat:\n"
        "\t\tprint(word)\n"
        "\tend\n"
        "end\n",
        "7\ngo\ngo\n");
}

static void test_iterator_errors(void) {
    char source[4096];
    snprintf(source, sizeof source,
             "%s"
             "private function main() returns void:\n"
             "\tvariable counter: Counter = new Counter( current: 0, "
             "limit: 3 )\n"
             "\tfor n: integer in counter:\n"
             "\t\tprint(n)\n"
             "\tend\n"
             "end\n",
             COUNTER);
    expect_error(source, "immutable");
    expect_error("private structure Plain:\n"
                 "\tpublic field value: integer\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tmutable variable plain: Plain = new Plain(value: 1)\n"
                 "\tfor x: integer in plain:\n"
                 "\t\tprint(x)\n"
                 "\tend\n"
                 "end\n",
                 "not iterable");
}

static void test_enum_cycle_collected(void) {
    expect_no_leak(
        "private structure Node:\n"
        "\tpublic field items: Node[]\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private enumeration Wrap:\n"
        "\tNode(Node)\n"
        "\tEmpty\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..100:\n"
        "\t\tmutable variable nodes: Node[] = [new Node(items: [], value: i)]\n"
        "\t\tnodes[0].items = nodes\n"
        "\t\tmutable variable wraps: Wrap[] = [Wrap::Node(nodes[0])]\n"
        "\t\ttotal += match wraps[0] { case Node(node) => node.value, "
        "case Empty => 0 }\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n",
        "4950\n");
}

static void test_iterator_return_release(void) {
    char source[4096];
    snprintf(source, sizeof source,
             "%s"
             "private function first() returns integer:\n"
             "\tmutable variable counter: Counter = new Counter( current: 5, "
             "limit: 9 )\n"
             "\tfor n: integer in counter:\n"
             "\t\treturn n\n"
             "\tend\n"
             "\treturn -1\n"
             "end\n"
             "private function main() returns void:\n"
             "\tprint(first())\n"
             "end\n",
             COUNTER);
    expect_no_leak(source, "5\n");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_enum_and_match);
    RUN_TEST(test_option_and_generic_enum);
    RUN_TEST(test_builtin_iterators);
    RUN_TEST(test_user_iterator);
    RUN_TEST(test_generic_iterator_and_method);
    RUN_TEST(test_iterator_errors);
    RUN_TEST(test_enum_cycle_collected);
    RUN_TEST(test_iterator_return_release);
    return UNITY_END();
}
