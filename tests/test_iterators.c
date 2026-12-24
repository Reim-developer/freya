#include "freya/value.h"
#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void expect_output(const char *source, const char *expected) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, result.output);
}

static void expect_error(const char *source, const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.diagnostics, needle),
                                 result.diagnostics);
}

static void expect_no_leak(const char *source, const char *expected) {
    size_t baseline = freya_runtime_live_objects();
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, result.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline, freya_runtime_live_objects(),
                                   "heap objects leaked");
}

static const char *COUNTER =
    "private struct Counter:\n"
    "\tpublic current: int\n"
    "\tpublic limit: int\n"
    "end\n"
    "impl Iterator<int> for Counter:\n"
    "\tpublic function next(mutable var self: Counter) -> Option<int>:\n"
    "\t\tif self.current >= self.limit:\n"
    "\t\t\treturn None\n"
    "\t\tend\n"
    "\t\tvar value: int = self.current\n"
    "\t\tself.current += 1\n"
    "\t\treturn Some(value)\n"
    "\tend\n"
    "end\n";

static void test_enum_and_match(void) {
    expect_output(
        "private enum Shape:\n"
        "\tCircle(float)\n"
        "\tRect(float)\n"
        "\tPoint\n"
        "end\n"
        "private function describe(shape: Shape) -> string:\n"
        "\tmatch shape:\n"
        "\t\tShape::Circle(radius):\n"
        "\t\t\treturn \"circle\"\n"
        "\t\tend\n"
        "\t\t_:\n"
        "\t\t\treturn \"other\"\n"
        "\t\tend\n"
        "\tend\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar shape: Shape = Shape::Circle(2.0)\n"
        "\tprint(describe(shape))\n"
        "\tprint(describe(Shape::Point))\n"
        "\tvar area: float = match shape { Circle(r) => r * r, "
        "Rect(w) => w, Point => 0.0 }\n"
        "\tprint(area)\n"
        "\tprint(shape == Shape::Circle(2.0))\n"
        "\tprint(shape != Shape::Point)\n"
        "end\n",
        "circle\nother\n4\ntrue\ntrue\n");
    expect_error("private enum Shape:\n"
                 "\tCircle(float)\n"
                 "\tPoint\n"
                 "end\n"
                 "private function main() -> void:\n"
                 "\tvar shape: Shape = Shape::Point\n"
                 "\tvar x: int = match shape { Circle(r) => 1 }\n"
                 "\tprint(x)\n"
                 "end\n",
                 "not exhaustive");
    expect_error("private enum Shape:\n"
                 "\tCircle(float)\n"
                 "\tPoint\n"
                 "end\n"
                 "private function main() -> void:\n"
                 "\tvar shape: Shape = Shape::Point\n"
                 "\tvar x: int = match shape { Point => 1, Point => 2, "
                 "_ => 3 }\n"
                 "\tprint(x)\n"
                 "end\n",
                 "unreachable");
}

static void test_option_and_generic_enum(void) {
    expect_output(
        "private function main() -> void:\n"
        "\tvar maybe: Option<int> = Some(41)\n"
        "\tvar none: Option<int> = None\n"
        "\tvar explicit: Option<string> = Some<string>(\"x\")\n"
        "\tprint(match maybe { Some(v) => v + 1, None => 0 })\n"
        "\tprint(match none { Some(v) => v, None => -1 })\n"
        "\tprint(match explicit { Some(v) => v, None => \"\" })\n"
        "\tvar result: Result<int, string> = Result<int, string>::Ok(7)\n"
        "\tprint(match result { Ok(v) => v, Err(message) => -1 })\n"
        "end\n",
        "42\n-1\nx\n7\n");
    expect_error("private function main() -> void:\n"
                 "\tvar maybe: Option<int> = Some(\"x\")\n"
                 "end\n",
                 "variant payload type mismatch");
}

static void test_builtin_iterators(void) {
    expect_output("private function main() -> void:\n"
                  "\tmutable var xs: int[] = [1, 2, 3]\n"
                  "\tfor x: int in xs:\n"
                  "\t\tprint(x)\n"
                  "\t\txs[1] = 99\n"
                  "\tend\n"
                  "\tfor c: char in \"ab\":\n"
                  "\t\tprint(c)\n"
                  "\tend\n"
                  "\tfor i: int in 0..3:\n"
                  "\t\tprint(i)\n"
                  "\tend\n"
                  "\tfor i: int in 0..=2:\n"
                  "\t\tprint(i)\n"
                  "\tend\n"
                  "\tfor i: int in 5..2:\n"
                  "\t\tprint(i)\n"
                  "\tend\n"
                  "\tfor i: int in 9223372036854775806..="
                  "9223372036854775807:\n"
                  "\t\tprint(i)\n"
                  "\tend\n"
                  "end\n",
                  "1\n99\n3\na\nb\n0\n1\n2\n0\n1\n2\n"
                  "9223372036854775806\n9223372036854775807\n");
    expect_error("private function main() -> void:\n"
                 "\tfor x: string in [1, 2]:\n"
                 "\t\tprint(x)\n"
                 "\tend\n"
                 "end\n",
                 "loop variable type mismatch");
    expect_error("private function main() -> void:\n"
                 "\tfor x: int in 42:\n"
                 "\t\tprint(x)\n"
                 "\tend\n"
                 "end\n",
                 "for loop requires");
}

static void test_user_iterator(void) {
    char source[4096];
    snprintf(source, sizeof source,
             "%s"
             "private function main() -> void:\n"
             "\tmutable var counter: Counter = Counter { current: 0, "
             "limit: 3 }\n"
             "\tfor n: int in counter:\n"
             "\t\tprint(n)\n"
             "\tend\n"
             "\tprint(counter.current)\n"
             "\tmutable var second: Counter = Counter { current: 10, "
             "limit: 13 }\n"
             "\tfor n: int in second:\n"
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
        "private struct Repeat<T>:\n"
        "\tpublic value: T\n"
        "\tpublic remaining: int\n"
        "end\n"
        "impl<T> Iterator<T> for Repeat<T>:\n"
        "\tpublic function next(mutable var self: Repeat<T>) -> Option<T>:\n"
        "\t\tif self.remaining <= 0:\n"
        "\t\t\treturn None\n"
        "\t\tend\n"
        "\t\tself.remaining -= 1\n"
        "\t\treturn Some(self.value)\n"
        "\tend\n"
        "end\n"
        "impl<T> Repeat<T>:\n"
        "\tpublic function peek<U>(self: Repeat<T>, fallback: U) -> U:\n"
        "\t\treturn fallback\n"
        "\tend\n"
        "end\n"
        "private function main() -> void:\n"
        "\tmutable var repeat: Repeat<string> = Repeat<string> { value: "
        "\"go\", remaining: 2 }\n"
        "\tprint(repeat.peek<string, int>(7))\n"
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
             "private function main() -> void:\n"
             "\tvar counter: Counter = Counter { current: 0, "
             "limit: 3 }\n"
             "\tfor n: int in counter:\n"
             "\t\tprint(n)\n"
             "\tend\n"
             "end\n",
             COUNTER);
    expect_error(source, "immutable");
    expect_error("private struct Plain:\n"
                 "\tpublic value: int\n"
                 "end\n"
                 "private function main() -> void:\n"
                 "\tmutable var plain: Plain = Plain { value: 1 }\n"
                 "\tfor x: int in plain:\n"
                 "\t\tprint(x)\n"
                 "\tend\n"
                 "end\n",
                 "not iterable");
}

static void test_enum_cycle_collected(void) {
    expect_no_leak(
        "private struct Node:\n"
        "\tpublic items: Node[]\n"
        "\tpublic value: int\n"
        "end\n"
        "private enum Wrap:\n"
        "\tNode(Node)\n"
        "\tEmpty\n"
        "end\n"
        "private function main() -> void:\n"
        "\tmutable var total: int = 0\n"
        "\tfor i: int in 0..100:\n"
        "\t\tmutable var nodes: Node[] = [Node { items: [], value: i }]\n"
        "\t\tnodes[0].items = nodes\n"
        "\t\tmutable var wraps: Wrap[] = [Wrap::Node(nodes[0])]\n"
        "\t\ttotal += match wraps[0] { Node(node) => node.value, "
        "Empty => 0 }\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n",
        "4950\n");
}

static void test_iterator_return_release(void) {
    char source[4096];
    snprintf(source, sizeof source,
             "%s"
             "private function first() -> int:\n"
             "\tmutable var counter: Counter = Counter { current: 5, "
             "limit: 9 }\n"
             "\tfor n: int in counter:\n"
             "\t\treturn n\n"
             "\tend\n"
             "\treturn -1\n"
             "end\n"
             "private function main() -> void:\n"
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
