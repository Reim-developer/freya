#include "unity.h"
#include "test_util.h"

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

static void test_nested_variant_and_guard(void) {
    expect_output(
        "private function classify(value: Option<Option<int>>) -> string:\n"
        "\treturn match value {\n"
        "\t\tSome(Some(0)) => \"zero\",\n"
        "\t\tSome(Some(n)) if n > 10 => \"big\",\n"
        "\t\tSome(Some(n)) => \"small\",\n"
        "\t\tSome(None) => \"inner none\",\n"
        "\t\tNone => \"none\"\n"
        "\t}\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(classify(Some(Some(0))))\n"
        "\tprint(classify(Some(Some(20))))\n"
        "\tprint(classify(Some(Some(3))))\n"
        "\tprint(classify(Some(None)))\n"
        "\tprint(classify(None))\n"
        "end\n",
        "zero\nbig\nsmall\ninner none\nnone\n");
}

static void test_tuple_and_struct_patterns(void) {
    expect_output(
        "private struct Point:\n"
        "\tpublic x: int\n"
        "\tpublic y: int\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar pair: (int, string) = (42, \"freya\")\n"
        "\tprint(match pair { (0, _) => \"zero\", "
        "(n, \"freya\") => \"named\", _ => \"other\" })\n"
        "\tvar nested: ((int, int), int) = ((1, 2), 3)\n"
        "\tprint(match nested { ((a, b), c) => a + b + c })\n"
        "\tvar point: Point = Point { x: 0, y: 7 }\n"
        "\tprint(match point { Point { x: 0, y } => y, "
        "Point { x, .. } => x })\n"
        "\tvar other: Point = Point { x: 5, y: 7 }\n"
        "\tprint(match other { Point { x: 0, y } => y, "
        "Point { x, .. } => x })\n"
        "\tprint(match point { Point { x, y } => x + y })\n"
        "end\n",
        "named\n6\n7\n5\n7\n");
}

static void test_literal_and_range_patterns(void) {
    expect_output(
        "private function main() -> void:\n"
        "\tprint(match 5 { 0 => \"zero\", 1..5 => \"low\", "
        "5..=10 => \"mid\", _ => \"high\" })\n"
        "\tprint(match -3 { ..0 => \"negative\", 0 => \"zero\", "
        "_ => \"positive\" })\n"
        "\tprint(match 100 { ..=10 => \"small\", 11.. => \"big\" })\n"
        "\tprint(match \"freya\" { \"freya\" => 1, other => 2 })\n"
        "\tprint(match \"other\" { \"freya\" => 1, other => 2 })\n"
        "\tprint(match true { true => \"yes\", false => \"no\" })\n"
        "\tprint(match 2.5 { 2.5 => \"two half\", _ => \"other\" })\n"
        "\tprint(match -2.5 { -2.5 => \"negative\", _ => \"other\" })\n"
        "end\n",
        "mid\nnegative\nbig\n1\n2\nyes\ntwo half\nnegative\n");
}

static void test_binding_and_at_patterns(void) {
    expect_output(
        "private function main() -> void:\n"
        "\tvar whole: Option<int> = Some(9)\n"
        "\tprint(match whole { value @ Some(n) => "
        "n + value.unwrap_or(0), None => 0 })\n"
        "\tprint(match 7 { n => n * 2 })\n"
        "\tvar values: int[] = [1, 2, 3]\n"
        "\tprint(match values { xs => len(xs) })\n"
        "end\n",
        "18\n14\n3\n");
}

static void test_match_statement_guard_and_return(void) {
    expect_output(
        "private struct Point:\n"
        "\tpublic x: int\n"
        "\tpublic y: int\n"
        "end\n"
        "private function describe(point: Point) -> string:\n"
        "\tmatch point:\n"
        "\t\tPoint { x: 0, y } if y > 5:\n"
        "\t\t\treturn \"guarded\"\n"
        "\t\tend\n"
        "\t\tPoint { x: 0, .. }:\n"
        "\t\t\treturn \"axis\"\n"
        "\t\tend\n"
        "\t\t_:\n"
        "\t\t\treturn \"other\"\n"
        "\t\tend\n"
        "\tend\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(describe(Point { x: 0, y: 7 }))\n"
        "\tprint(describe(Point { x: 0, y: 1 }))\n"
        "\tprint(describe(Point { x: 2, y: 1 }))\n"
        "end\n",
        "guarded\naxis\nother\n");
}

static void test_guard_fallthrough_releases_bindings(void) {
    RunResult result = run_source(
        "private function main() -> void:\n"
        "\tmutable var total: int = 0\n"
        "\tmutable var i: int = 0\n"
        "\twhile i < 1000:\n"
        "\t\tvar value: Option<string> = Some(\"freya\")\n"
        "\t\ttotal += match value {\n"
        "\t\t\tSome(text) if len(text) > 100 => 1,\n"
        "\t\t\tSome(text) => len(text),\n"
        "\t\t\tNone => 0\n"
        "\t\t}\n"
        "\t\ti += 1\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("5000\n", result.output);
}

static void test_non_exhaustive_nested(void) {
    expect_error(
        "private function main() -> void:\n"
        "\tvar value: Option<Option<int>> = Some(None)\n"
        "\tprint(match value { Some(Some(n)) => n, None => 0 })\n"
        "end\n",
        "not exhaustive: pattern `Some(None)`");
    expect_error(
        "private function main() -> void:\n"
        "\tprint(match 5 { 0 => 1, 1..10 => 2 })\n"
        "end\n",
        "not exhaustive");
    expect_error(
        "private function main() -> void:\n"
        "\tprint(match true { true => 1 })\n"
        "end\n",
        "not exhaustive: pattern `false`");
    /* A guard does not contribute coverage. */
    expect_error(
        "private function main() -> void:\n"
        "\tvar value: Option<int> = Some(1)\n"
        "\tprint(match value { Some(n) if n > 0 => n, None => 0 })\n"
        "end\n",
        "not exhaustive");
}

static void test_unreachable_arms(void) {
    expect_error(
        "private function main() -> void:\n"
        "\tprint(match 5 { _ => 1, 5 => 2 })\n"
        "end\n",
        "unreachable");
    expect_error(
        "private function main() -> void:\n"
        "\tprint(match 5 { 0..10 => 1, 3..5 => 2, _ => 0 })\n"
        "end\n",
        "unreachable");
    expect_error(
        "private function main() -> void:\n"
        "\tvar value: Option<int> = Some(1)\n"
        "\tprint(match value { Some(_) => 1, Some(0) => 2, "
        "None => 0 })\n"
        "end\n",
        "unreachable");
    /* A guarded arm covered by earlier unguarded arms is still
       unreachable. */
    expect_error(
        "private function main() -> void:\n"
        "\tprint(match 5 { _ => 1, n if n > 0 => 2 })\n"
        "end\n",
        "unreachable");
}

static void test_guard_type_error(void) {
    expect_error(
        "private function main() -> void:\n"
        "\tprint(match 5 { n if n => 1, _ => 0 })\n"
        "end\n",
        "match guard must be bool");
}

static void test_pattern_errors(void) {
    expect_error(
        "private struct Point:\n"
        "\tpublic x: int\n"
        "\tpublic y: int\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar point: Point = Point { x: 1, y: 2 }\n"
        "\tprint(match point { Point { x } => x })\n"
        "end\n",
        "does not match field 'y'");
    expect_error(
        "private struct Point:\n"
        "\tpublic x: int\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar point: Point = Point { x: 1 }\n"
        "\tprint(match point { Point { z, .. } => 1, _ => 0 })\n"
        "end\n",
        "has no field 'z'");
    expect_error(
        "private function main() -> void:\n"
        "\tvar pair: (int, int) = (1, 2)\n"
        "\tprint(match pair { (a, b, c) => a, _ => 0 })\n"
        "end\n",
        "tuple pattern has 3 element(s)");
    expect_error(
        "private function main() -> void:\n"
        "\tprint(match 5 { 5..5 => 1, _ => 0 })\n"
        "end\n",
        "range pattern is empty");
    expect_error(
        "private function main() -> void:\n"
        "\tvar value: Option<int> = Some(1)\n"
        "\tprint(match value { 42 => 1, _ => 0 })\n"
        "end\n",
        "literal pattern does not match");
    expect_error(
        "private function main() -> void:\n"
        "\tvar pair: (int, int) = (1, 2)\n"
        "\tprint(match pair { (n, n) => n })\n"
        "end\n",
        "already declared");
    expect_error(
        "private function main() -> void:\n"
        "\tvar value: Option<int> = Some(1)\n"
        "\tprint(match value { Some(n) => n, Missing => 0, "
        "_ => 1 })\n"
        "end\n",
        "unreachable");
}

static void test_generic_match(void) {
    expect_output(
        "private function unwrap_or<T>(value: Option<T>, fallback: T) -> T:\n"
        "\treturn match value { Some(inner) => inner, "
        "None => fallback }\n"
        "end\n"
        "private function describe<T>(value: T) -> string:\n"
        "\treturn match value { _ => \"anything\" }\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(unwrap_or<string>(Some(\"freya\"), \"none\"))\n"
        "\tprint(unwrap_or<int>(None, 42))\n"
        "\tprint(describe<int>(1))\n"
        "end\n",
        "freya\n42\nanything\n");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_nested_variant_and_guard);
    RUN_TEST(test_tuple_and_struct_patterns);
    RUN_TEST(test_literal_and_range_patterns);
    RUN_TEST(test_binding_and_at_patterns);
    RUN_TEST(test_match_statement_guard_and_return);
    RUN_TEST(test_guard_fallthrough_releases_bindings);
    RUN_TEST(test_non_exhaustive_nested);
    RUN_TEST(test_unreachable_arms);
    RUN_TEST(test_guard_type_error);
    RUN_TEST(test_pattern_errors);
    RUN_TEST(test_generic_match);
    return UNITY_END();
}
