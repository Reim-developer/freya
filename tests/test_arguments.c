#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static void test_defaults(void) {
    RunResult result = run_source(
        "private function greet(name: string = \"world\", "
        "punct: string = \"!\") returns string:\n"
        "\treturn \"hello, \" + name + punct\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(greet())\n"
        "\tprint(greet(\"freya\"))\n"
        "\tprint(greet(\"freya\", \"?\"))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("hello, world!\nhello, freya!\n"
                             "hello, freya?\n",
                             result.output);
}

static void test_named_arguments(void) {
    RunResult result = run_source(
        "private function greet(name: string = \"world\", "
        "punct: string = \"!\") returns string:\n"
        "\treturn \"hello, \" + name + punct\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(greet(punct: \"?\"))\n"
        "\tprint(greet(punct: \".\", name: \"tuple\"))\n"
        "\tprint(greet(\"freya\", punct: \"...\"))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("hello, world?\nhello, tuple.\n"
                             "hello, freya...\n",
                             result.output);
}

static void test_variadic(void) {
    RunResult result = run_source(
        "private function sum(values: integer...) returns integer:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor v: integer in values:\n"
        "\t\ttotal += v\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function join(sep: string, parts: string...) returns string:\n"
        "\treturn parts.join(sep)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(sum())\n"
        "\tprint(sum(1, 2, 3, 4))\n"
        "\tprint(join(\", \", \"a\", \"b\", \"c\"))\n"
        "\tprint(join(\", \"))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("0\n10\na, b, c\n\n", result.output);
}

static void test_default_and_variadic_and_method(void) {
    RunResult result = run_source(
        "private structure Acc:\n"
        "\tpublic field base: integer\n"
        "end\n"
        "implement Acc:\n"
        "\tpublic function add(self: Acc, factor: integer = 1, "
        "values: integer...) returns integer:\n"
        "\t\tmutable variable total: integer = self.base\n"
        "\t\tfor v: integer in values:\n"
        "\t\t\ttotal += v * factor\n"
        "\t\tend\n"
        "\t\treturn total\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable acc: Acc = new Acc(base: 100)\n"
        "\tprint(acc.add())\n"
        "\tprint(acc.add(2, 3, 4))\n"
        "\tprint(acc.add(factor: 10))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("100\n114\n100\n", result.output);
}

static void test_function_value_arity(void) {
    /* Defaults are not applied through a function value; a variadic
       function value takes the collected array explicitly. */
    RunResult result = run_source(
        "private function sum(values: integer...) returns integer:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor v: integer in values:\n"
        "\t\ttotal += v\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function greet(name: string = \"world\") returns string:\n"
        "\treturn name\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable f: Function(integer[]) returns integer = sum\n"
        "\tvariable g: Function(string) returns string = greet\n"
        "\tprint(f([5, 6]))\n"
        "\tprint(g(\"explicit\"))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("11\nexplicit\n", result.output);
}

static void test_generic_with_default_and_variadic(void) {
    RunResult result = run_source(
        "import std::typing from std as typing\n"
        "private generic function count(label: string = \"n\", values: T...) where T: typing::AnyType returns integer:\n"
        "\tprint(label)\n"
        "\treturn len(values)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(count<integer>())\n"
        "\tprint(count<string>(\"items\", \"a\", \"b\"))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("n\n0\nitems\n2\n", result.output);
}

static void test_named_unknown(void) {
    RunResult result = run_source(
        "private function f(a: integer) returns integer:\n"
        "\treturn a\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(b: 1))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "unknown argument name 'b'"));
}

static void test_named_duplicate(void) {
    RunResult result = run_source(
        "private function f(a: integer, b: integer) returns integer:\n"
        "\treturn a + b\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(1, a: 2))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "passed twice"));
}

static void test_positional_after_named(void) {
    RunResult result = run_source(
        "private function f(a: integer, b: integer) returns integer:\n"
        "\treturn a + b\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(b: 2, 1))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "positional argument follows"));
}

static void test_default_after_non_default_rejected(void) {
    /* A required parameter after a defaulted one can never be
       omitted, so the declaration itself is rejected. */
    RunResult result = run_source(
        "private function f(a: integer = 1, b: integer) returns integer:\n"
        "\treturn a + b\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(1, 2))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "must come last"));
}

static void test_variadic_not_last(void) {
    RunResult result = run_source(
        "private function f(values: integer..., tail: integer) returns integer:\n"
        "\treturn tail\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(1, 2))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "must be the last"));
}

static void test_variadic_named_rejected(void) {
    RunResult result = run_source(
        "private function f(values: integer...) returns integer:\n"
        "\treturn len(values)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(values: 1))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "cannot be passed "
                                                   "by name"));
}

static void test_missing_and_extra_arguments(void) {
    RunResult missing = run_source(
        "private function f(a: integer, b: integer = 2) returns integer:\n"
        "\treturn a + b\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f())\n"
        "end\n");
    RunResult extra = run_source(
        "private function f(a: integer) returns integer:\n"
        "\treturn a\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(1, 2))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, missing.status);
    TEST_ASSERT_NOT_NULL(strstr(missing.diagnostics, "missing argument"));
    TEST_ASSERT_EQUAL_INT(1, extra.status);
    TEST_ASSERT_NOT_NULL(strstr(extra.diagnostics, "expects 1 argument"));
}

static void test_default_must_be_literal(void) {
    RunResult result = run_source(
        "private function f(a: integer = 1 + 2) returns integer:\n"
        "\treturn a\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "must be a literal"));
}

static void test_named_builtin_and_value_rejected(void) {
    RunResult builtin = run_source(
        "private function main() returns void:\n"
        "\tprint(value: 1)\n"
        "end\n");
    RunResult value = run_source(
        "private function main() returns void:\n"
        "\tvariable f: Function(integer) returns integer = anonymous function (x: integer) returns integer => x\n"
        "\tprint(f(x: 1))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, builtin.status);
    TEST_ASSERT_NOT_NULL(strstr(builtin.diagnostics, "not supported"));
    TEST_ASSERT_EQUAL_INT(1, value.status);
    TEST_ASSERT_NOT_NULL(strstr(value.diagnostics, "not supported"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_defaults);
    RUN_TEST(test_named_arguments);
    RUN_TEST(test_variadic);
    RUN_TEST(test_default_and_variadic_and_method);
    RUN_TEST(test_function_value_arity);
    RUN_TEST(test_generic_with_default_and_variadic);
    RUN_TEST(test_named_unknown);
    RUN_TEST(test_named_duplicate);
    RUN_TEST(test_positional_after_named);
    RUN_TEST(test_default_after_non_default_rejected);
    RUN_TEST(test_variadic_not_last);
    RUN_TEST(test_variadic_named_rejected);
    RUN_TEST(test_missing_and_extra_arguments);
    RUN_TEST(test_default_must_be_literal);
    RUN_TEST(test_named_builtin_and_value_rejected);
    return UNITY_END();
}
