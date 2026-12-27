#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static void test_nested_variant_and_guard(void) {
    expect_output(
        "private function classify(value: Option<Option<integer>>) returns string:\n"
        "\treturn match value {\n"
        "\t\tcase Some(Some(0)) => \"zero\",\n"
        "\t\tcase Some(Some(n)) if n > 10 => \"big\",\n"
        "\t\tcase Some(Some(n)) => \"small\",\n"
        "\t\tcase Some(None) => \"inner none\",\n"
        "\t\tcase None => \"none\"\n"
        "\t}\n"
        "end\n"
        "private function main() returns void:\n"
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
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "\tpublic field y: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable pair: (integer, string) = (42, \"freya\")\n"
        "\tprint(match pair { case (0, _) => \"zero\", "
        "case (n, \"freya\") => \"named\", case _ => \"other\" })\n"
        "\tvariable nested: ((integer, integer), integer) = ((1, 2), 3)\n"
        "\tprint(match nested { case ((a, b), c) => a + b + c })\n"
        "\tvariable point: Point = new Point(x: 0, y: 7)\n"
        "\tprint(match point { case Point { x: 0, y } => y, "
        "case Point { x, .. } => x })\n"
        "\tvariable other: Point = new Point(x: 5, y: 7)\n"
        "\tprint(match other { case Point { x: 0, y } => y, "
        "case Point { x, .. } => x })\n"
        "\tprint(match point { case Point { x, y } => x + y })\n"
        "end\n",
        "named\n6\n7\n5\n7\n");
}

static void test_literal_and_range_patterns(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tprint(match 5 { case 0 => \"zero\", case 1..5 => \"low\", "
        "case 5..=10 => \"mid\", case _ => \"high\" })\n"
        "\tprint(match -3 { case ..0 => \"negative\", case 0 => \"zero\", "
        "case _ => \"positive\" })\n"
        "\tprint(match 100 { case ..=10 => \"small\", case 11.. => \"big\" })\n"
        "\tprint(match \"freya\" { case \"freya\" => 1, case other => 2 })\n"
        "\tprint(match \"other\" { case \"freya\" => 1, case other => 2 })\n"
        "\tprint(match true { case true => \"yes\", case false => \"no\" })\n"
        "\tprint(match 2.5 { case 2.5 => \"two half\", case _ => \"other\" })\n"
        "\tprint(match -2.5 { case -2.5 => \"negative\", case _ => \"other\" })\n"
        "end\n",
        "mid\nnegative\nbig\n1\n2\nyes\ntwo half\nnegative\n");
}

static void test_binding_and_at_patterns(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tvariable whole: Option<integer> = Some(9)\n"
        "\tprint(match whole { case value @ Some(n) => "
        "n + value.value_or(0), case None => 0 })\n"
        "\tprint(match 7 { case n => n * 2 })\n"
        "\tvariable values: integer[] = [1, 2, 3]\n"
        "\tprint(match values { case xs => len(xs) })\n"
        "end\n",
        "18\n14\n3\n");
}

static void test_match_statement_guard_and_return(void) {
    expect_output(
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "\tpublic field y: integer\n"
        "end\n"
        "private function describe(point: Point) returns string:\n"
        "\tmatch point:\n"
        "\t\tcase Point { x: 0, y } if y > 5:\n"
        "\t\t\treturn \"guarded\"\n"
        "\t\tend\n"
        "\t\tcase Point { x: 0, .. }:\n"
        "\t\t\treturn \"axis\"\n"
        "\t\tend\n"
        "\t\tcase _:\n"
        "\t\t\treturn \"other\"\n"
        "\t\tend\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(describe(new Point(x: 0, y: 7)))\n"
        "\tprint(describe(new Point(x: 0, y: 1)))\n"
        "\tprint(describe(new Point(x: 2, y: 1)))\n"
        "end\n",
        "guarded\naxis\nother\n");
}

static void test_guard_fallthrough_releases_bindings(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tmutable variable total: integer = 0\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < 1000:\n"
        "\t\tvariable value: Option<string> = Some(\"freya\")\n"
        "\t\ttotal += match value {\n"
        "\t\t\tcase Some(text) if len(text) > 100 => 1,\n"
        "\t\t\tcase Some(text) => len(text),\n"
        "\t\t\tcase None => 0\n"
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
        "private function main() returns void:\n"
        "\tvariable value: Option<Option<integer>> = Some(None)\n"
        "\tprint(match value { case Some(Some(n)) => n, case None => 0 })\n"
        "end\n",
        "not exhaustive: pattern `Some(None)`");
    expect_error(
        "private function main() returns void:\n"
        "\tprint(match 5 { case 0 => 1, case 1..10 => 2 })\n"
        "end\n",
        "not exhaustive");
    expect_error(
        "private function main() returns void:\n"
        "\tprint(match true { case true => 1 })\n"
        "end\n",
        "not exhaustive: pattern `false`");
    /* A guard does not contribute coverage. */
    expect_error(
        "private function main() returns void:\n"
        "\tvariable value: Option<integer> = Some(1)\n"
        "\tprint(match value { case Some(n) if n > 0 => n, case None => 0 })\n"
        "end\n",
        "not exhaustive");
}

static void test_unreachable_arms(void) {
    expect_error(
        "private function main() returns void:\n"
        "\tprint(match 5 { case _ => 1, case 5 => 2 })\n"
        "end\n",
        "unreachable");
    expect_error(
        "private function main() returns void:\n"
        "\tprint(match 5 { case 0..10 => 1, case 3..5 => 2, case _ => 0 })\n"
        "end\n",
        "unreachable");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable value: Option<integer> = Some(1)\n"
        "\tprint(match value { case Some(_) => 1, case Some(0) => 2, "
        "case None => 0 })\n"
        "end\n",
        "unreachable");
    /* A guarded arm covered by earlier unguarded arms is still
       unreachable. */
    expect_error(
        "private function main() returns void:\n"
        "\tprint(match 5 { case _ => 1, case n if n > 0 => 2 })\n"
        "end\n",
        "unreachable");
}

static void test_guard_type_error(void) {
    expect_error(
        "private function main() returns void:\n"
        "\tprint(match 5 { case n if n => 1, case _ => 0 })\n"
        "end\n",
        "match guard must be boolean");
}

static void test_pattern_errors(void) {
    expect_error(
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "\tpublic field y: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable point: Point = new Point(x: 1, y: 2)\n"
        "\tprint(match point { case Point { x } => x })\n"
        "end\n",
        "does not match field 'y'");
    expect_error(
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable point: Point = new Point(x: 1)\n"
        "\tprint(match point { case Point { z, .. } => 1, case _ => 0 })\n"
        "end\n",
        "has no field 'z'");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable pair: (integer, integer) = (1, 2)\n"
        "\tprint(match pair { case (a, b, c) => a, case _ => 0 })\n"
        "end\n",
        "tuple pattern has 3 element(s)");
    expect_error(
        "private function main() returns void:\n"
        "\tprint(match 5 { case 5..5 => 1, case _ => 0 })\n"
        "end\n",
        "range pattern is empty");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable value: Option<integer> = Some(1)\n"
        "\tprint(match value { case 42 => 1, case _ => 0 })\n"
        "end\n",
        "literal pattern does not match");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable pair: (integer, integer) = (1, 2)\n"
        "\tprint(match pair { case (n, n) => n })\n"
        "end\n",
        "already declared");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable value: Option<integer> = Some(1)\n"
        "\tprint(match value { case Some(n) => n, case Missing => 0, "
        "case _ => 1 })\n"
        "end\n",
        "unreachable");
}

static void test_generic_match(void) {
    expect_output(
        "import std::typing from std as typing\n" "private generic function value_or(value: Option<T>, fallback: T) where T: typing::AnyType returns T:\n"
        "\treturn match value { case Some(inner) => inner, "
        "case None => fallback }\n"
        "end\n"
        "private generic function describe(value: T) where T: typing::AnyType returns string:\n"
        "\treturn match value { case _ => \"anything\" }\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(value_or<string>(Some(\"freya\"), \"none\"))\n"
        "\tprint(value_or<integer>(None, 42))\n"
        "\tprint(describe<integer>(1))\n"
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
