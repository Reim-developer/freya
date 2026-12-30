#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static void test_defaults(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION greet(IMMUTABLE VALUE name: string = \"world\", IMMUTABLE VALUE punct: string = \"!\") RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"hello, \" + name + punct\n"
        "END FUNCTION greet\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(greet())\n"
        "\tprint(greet(\"freya\"))\n"
        "\tprint(greet(\"freya\", \"?\"))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("hello, world!\nhello, freya!\n"
                             "hello, freya?\n",
                             result.output);
}

static void test_named_arguments(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION greet(IMMUTABLE VALUE name: string = \"world\", IMMUTABLE VALUE punct: string = \"!\") RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"hello, \" + name + punct\n"
        "END FUNCTION greet\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(greet(punct: \"?\"))\n"
        "\tprint(greet(punct: \".\", name: \"tuple\"))\n"
        "\tprint(greet(\"freya\", punct: \"...\"))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("hello, world?\nhello, tuple.\n"
                             "hello, freya...\n",
                             result.output);
}

static void test_variadic(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION sum(IMMUTABLE VALUE values: integer...) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE v: integer IN values:\n"
        "\t\tBIND total + v TO total\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION sum\n"
        "PRIVATE FUNCTION join(IMMUTABLE VALUE sep: string, IMMUTABLE VALUE parts: string...) RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN parts.join(sep)\n"
        "END FUNCTION join\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(sum())\n"
        "\tprint(sum(1, 2, 3, 4))\n"
        "\tprint(join(\", \", \"a\", \"b\", \"c\"))\n"
        "\tprint(join(\", \"))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("0\n10\na, b, c\n\n", result.output);
}

static void test_default_and_variadic_and_method(void) {
    RunResult result = run_source(
        "PRIVATE STRUCTURE Acc:\n"
        "\tPUBLIC MUTABLE VALUE FIELD base: integer\n"
        "END STRUCTURE Acc\n"
        "IMPLEMENT Acc:\n"
        "\tPUBLIC FUNCTION add(IMMUTABLE VALUE SELF: Acc, IMMUTABLE VALUE factor: integer = 1, IMMUTABLE VALUE values: integer...) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tMUTABLE VALUE VARIABLE total: integer = SELF.base\n"
        "\t\tFOR IMMUTABLE VALUE v: integer IN values:\n"
        "\t\t\tBIND total + (v * factor) TO total\n"
        "\t\tEND\n"
        "\t\tRETURN total\n"
        "\tEND FUNCTION add\n"
        "END IMPLEMENT Acc\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE acc: Acc = NEW Acc(base: 100)\n"
        "\tprint(acc.add())\n"
        "\tprint(acc.add(2, 3, 4))\n"
        "\tprint(acc.add(factor: 10))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("100\n114\n100\n", result.output);
}

static void test_function_value_arity(void) {
    /* Defaults are not applied through a function value; a variadic
       function value takes the collected array explicitly. */
    RunResult result = run_source(
        "PRIVATE FUNCTION sum(IMMUTABLE VALUE values: integer...) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE v: integer IN values:\n"
        "\t\tBIND total + v TO total\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION sum\n"
        "PRIVATE FUNCTION greet(IMMUTABLE VALUE name: string = \"world\") RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN name\n"
        "END FUNCTION greet\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE ARRAY OF integer) RETURNS IMMUTABLE VALUE integer = sum\n"
        "\tIMMUTABLE VALUE VARIABLE g: Function(IMMUTABLE VALUE string) RETURNS IMMUTABLE VALUE string = greet\n"
        "\tprint(f(ARRAY 5, 6 END))\n"
        "\tprint(g(\"explicit\"))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("11\nexplicit\n", result.output);
}

static void test_generic_with_default_and_variadic(void) {
    RunResult result = run_source(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC FUNCTION count(IMMUTABLE VALUE label: string = \"n\", IMMUTABLE VALUE values: T...) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE integer:\n"
        "\tprint(label)\n"
        "\tRETURN len(values)\n"
        "END FUNCTION count\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(count OF integer())\n"
        "\tprint(count OF string(\"items\", \"a\", \"b\"))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("n\n0\nitems\n2\n", result.output);
}

static void test_named_unknown(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION f(IMMUTABLE VALUE a: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN a\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f(b: 1))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "unknown argument name 'b'"));
}

static void test_named_duplicate(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION f(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN a + b\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f(1, a: 2))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "passed twice"));
}

static void test_positional_after_named(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION f(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN a + b\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f(b: 2, 1))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "positional argument follows"));
}

static void test_default_after_non_default_rejected(void) {
    /* A required parameter after a defaulted one can never be
       omitted, so the declaration itself is rejected. */
    RunResult result = run_source(
        "PRIVATE FUNCTION f(IMMUTABLE VALUE a: integer = 1, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN a + b\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f(1, 2))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "must come last"));
}

static void test_variadic_not_last(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION f(IMMUTABLE VALUE values: integer..., IMMUTABLE VALUE tail: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN tail\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f(1, 2))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "must be the last"));
}

static void test_variadic_named_rejected(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION f(IMMUTABLE VALUE values: integer...) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN len(values)\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f(values: 1))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "cannot be passed "
                                                   "by name"));
}

static void test_missing_and_extra_arguments(void) {
    RunResult missing = run_source(
        "PRIVATE FUNCTION f(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer = 2) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN a + b\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f())\n"
        "END FUNCTION main\n");
    RunResult extra = run_source(
        "PRIVATE FUNCTION f(IMMUTABLE VALUE a: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN a\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f(1, 2))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, missing.status);
    TEST_ASSERT_NOT_NULL(strstr(missing.diagnostics, "missing argument"));
    TEST_ASSERT_EQUAL_INT(1, extra.status);
    TEST_ASSERT_NOT_NULL(strstr(extra.diagnostics, "expects 1 argument"));
}

static void test_default_must_be_literal(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION f(IMMUTABLE VALUE a: integer = 1 + 2) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN a\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f())\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "must be a literal"));
}

static void test_named_builtin_and_value_rejected(void) {
    RunResult builtin = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(value: 1)\n"
        "END FUNCTION main\n");
    RunResult value = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x\n"
        "\tprint(f(x: 1))\n"
        "END FUNCTION main\n");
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
