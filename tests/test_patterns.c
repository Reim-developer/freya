#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static void test_nested_variant_and_guard(void) {
    expect_output(
        "PRIVATE FUNCTION classify(IMMUTABLE VALUE value: Maybe OF (Maybe OF integer)) RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN MATCH value {\n"
        "\t\tCASE Some(Some(0)) THEN \"zero\",\n"
        "\t\tCASE Some(Some(IMMUTABLE VALUE n)) IF n GREATER THAN 10 THEN \"big\",\n"
        "\t\tCASE Some(Some(IMMUTABLE VALUE n)) THEN \"small\",\n"
        "\t\tCASE Some(None) THEN \"inner none\",\n"
        "\t\tCASE None THEN \"none\"\n"
        "\t}\n"
        "END FUNCTION classify\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(classify(Some(Some(0))))\n"
        "\tprint(classify(Some(Some(20))))\n"
        "\tprint(classify(Some(Some(3))))\n"
        "\tprint(classify(Some(None)))\n"
        "\tprint(classify(None))\n"
        "END FUNCTION main\n",
        "zero\nbig\nsmall\ninner none\nnone\n");
}

static void test_tuple_and_struct_patterns(void) {
    expect_output(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE pair: (integer, string) = (42, \"freya\")\n"
        "\tprint(MATCH pair { CASE (0, _) THEN \"zero\", CASE (IMMUTABLE VALUE n, \"freya\") THEN \"named\", CASE _ THEN \"other\" })\n"
        "\tIMMUTABLE VALUE VARIABLE nested: ((integer, integer), integer) = ((1, 2), 3)\n"
        "\tprint(MATCH nested { CASE ((IMMUTABLE VALUE a, IMMUTABLE VALUE b), IMMUTABLE VALUE c) THEN a + b + c })\n"
        "\tIMMUTABLE VALUE VARIABLE point: Point = NEW Point(x: 0, y: 7)\n"
        "\tprint(MATCH point { CASE Point { x: 0, y: IMMUTABLE VALUE y } THEN y, CASE Point { x: IMMUTABLE VALUE x, .. } THEN x })\n"
        "\tIMMUTABLE VALUE VARIABLE other: Point = NEW Point(x: 5, y: 7)\n"
        "\tprint(MATCH other { CASE Point { x: 0, y: IMMUTABLE VALUE y } THEN y, CASE Point { x: IMMUTABLE VALUE x, .. } THEN x })\n"
        "\tprint(MATCH point { CASE Point { x: IMMUTABLE VALUE x, y: IMMUTABLE VALUE y } THEN x + y })\n"
        "END FUNCTION main\n",
        "named\n6\n7\n5\n7\n");
}

static void test_literal_and_range_patterns(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(MATCH 5 { CASE 0 THEN \"zero\", CASE 1..5 THEN \"low\", CASE 5..=10 THEN \"mid\", CASE _ THEN \"high\" })\n"
        "\tprint(MATCH -3 { CASE ..0 THEN \"negative\", CASE 0 THEN \"zero\", CASE _ THEN \"positive\" })\n"
        "\tprint(MATCH 100 { CASE ..=10 THEN \"small\", CASE 11.. THEN \"big\" })\n"
        "\tprint(MATCH \"freya\" { CASE \"freya\" THEN 1, CASE IMMUTABLE VALUE other THEN 2 })\n"
        "\tprint(MATCH \"other\" { CASE \"freya\" THEN 1, CASE IMMUTABLE VALUE other THEN 2 })\n"
        "\tprint(MATCH TRUE { CASE TRUE THEN \"yes\", CASE FALSE THEN \"no\" })\n"
        "\tprint(MATCH 2.5 { CASE 2.5 THEN \"two half\", CASE _ THEN \"other\" })\n"
        "\tprint(MATCH -2.5 { CASE -2.5 THEN \"negative\", CASE _ THEN \"other\" })\n"
        "END FUNCTION main\n",
        "mid\nnegative\nbig\n1\n2\nyes\ntwo half\nnegative\n");
}

static void test_binding_and_at_patterns(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE whole: Maybe OF integer = Some(9)\n"
        "\tprint(MATCH whole { CASE IMMUTABLE VALUE value @ Some(IMMUTABLE VALUE n) THEN n + value.value_or(0), CASE None THEN 0 })\n"
        "\tprint(MATCH 7 { CASE IMMUTABLE VALUE n THEN n * 2 })\n"
        "\tIMMUTABLE VALUE VARIABLE values: ARRAY OF integer = ARRAY 1, 2, 3 END\n"
        "\tprint(MATCH values { CASE IMMUTABLE VALUE xs THEN len(xs) })\n"
        "END FUNCTION main\n",
        "18\n14\n3\n");
}

static void test_match_statement_guard_and_return(void) {
    expect_output(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION describe(IMMUTABLE VALUE point: Point) RETURNS IMMUTABLE VALUE string:\n"
        "\tMATCH point:\n"
        "\t\tCASE Point { x: 0, y: IMMUTABLE VALUE y } IF y GREATER THAN 5:\n"
        "\t\t\tRETURN \"guarded\"\n"
        "\t\tEND\n"
        "\t\tCASE Point { x: 0, .. }:\n"
        "\t\t\tRETURN \"axis\"\n"
        "\t\tEND\n"
        "\t\tCASE _:\n"
        "\t\t\tRETURN \"other\"\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION describe\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(describe(NEW Point(x: 0, y: 7)))\n"
        "\tprint(describe(NEW Point(x: 0, y: 1)))\n"
        "\tprint(describe(NEW Point(x: 2, y: 1)))\n"
        "END FUNCTION main\n",
        "guarded\naxis\nother\n");
}

static void test_guard_fallthrough_releases_bindings(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 1000:\n"
        "\t\tIMMUTABLE VALUE VARIABLE value: Maybe OF string = Some(\"freya\")\n"
        "\t\tBIND total + (MATCH value {\n"
        "\t\t\tCASE Some(IMMUTABLE VALUE text) IF len(text) GREATER THAN 100 THEN 1,\n"
        "\t\t\tCASE Some(IMMUTABLE VALUE text) THEN len(text),\n"
        "\t\t\tCASE None THEN 0\n"
        "\t\t}) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("5000\n", result.output);
}

static void test_non_exhaustive_nested(void) {
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE value: Maybe OF (Maybe OF integer) = Some(None)\n"
        "\tprint(MATCH value { CASE Some(Some(IMMUTABLE VALUE n)) THEN n, CASE None THEN 0 })\n"
        "END FUNCTION main\n",
        "not exhaustive: pattern `Some(None)`");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(MATCH 5 { CASE 0 THEN 1, CASE 1..10 THEN 2 })\n"
        "END FUNCTION main\n",
        "not exhaustive");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(MATCH TRUE { CASE TRUE THEN 1 })\n"
        "END FUNCTION main\n",
        "not exhaustive: pattern `FALSE`");
    /* A guard does not contribute coverage. */
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE value: Maybe OF integer = Some(1)\n"
        "\tprint(MATCH value { CASE Some(IMMUTABLE VALUE n) IF n GREATER THAN 0 THEN n, CASE None THEN 0 })\n"
        "END FUNCTION main\n",
        "not exhaustive");
}

static void test_unreachable_arms(void) {
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(MATCH 5 { CASE _ THEN 1, CASE 5 THEN 2 })\n"
        "END FUNCTION main\n",
        "unreachable");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(MATCH 5 { CASE 0..10 THEN 1, CASE 3..5 THEN 2, CASE _ THEN 0 })\n"
        "END FUNCTION main\n",
        "unreachable");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE value: Maybe OF integer = Some(1)\n"
        "\tprint(MATCH value { CASE Some(_) THEN 1, CASE Some(0) THEN 2, CASE None THEN 0 })\n"
        "END FUNCTION main\n",
        "unreachable");
    /* A guarded arm covered by earlier unguarded arms is still
       unreachable. */
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(MATCH 5 { CASE _ THEN 1, CASE IMMUTABLE VALUE n IF n GREATER THAN 0 THEN 2 })\n"
        "END FUNCTION main\n",
        "unreachable");
}

static void test_guard_type_error(void) {
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(MATCH 5 { CASE IMMUTABLE VALUE n IF n THEN 1, CASE _ THEN 0 })\n"
        "END FUNCTION main\n",
        "match guard must be boolean");
}

static void test_pattern_errors(void) {
    expect_error(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE point: Point = NEW Point(x: 1, y: 2)\n"
        "\tprint(MATCH point { CASE Point { x: IMMUTABLE VALUE x } THEN x })\n"
        "END FUNCTION main\n",
        "does not match field 'y'");
    expect_error(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE point: Point = NEW Point(x: 1)\n"
        "\tprint(MATCH point { CASE Point { z: IMMUTABLE VALUE z, .. } THEN 1, CASE _ THEN 0 })\n"
        "END FUNCTION main\n",
        "has no field 'z'");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE pair: (integer, integer) = (1, 2)\n"
        "\tprint(MATCH pair { CASE (IMMUTABLE VALUE a, IMMUTABLE VALUE b, IMMUTABLE VALUE c) THEN a, CASE _ THEN 0 })\n"
        "END FUNCTION main\n",
        "tuple pattern has 3 element(s)");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(MATCH 5 { CASE 5..5 THEN 1, CASE _ THEN 0 })\n"
        "END FUNCTION main\n",
        "range pattern is empty");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE value: Maybe OF integer = Some(1)\n"
        "\tprint(MATCH value { CASE 42 THEN 1, CASE _ THEN 0 })\n"
        "END FUNCTION main\n",
        "literal pattern does not match");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE pair: (integer, integer) = (1, 2)\n"
        "\tprint(MATCH pair { CASE (IMMUTABLE VALUE n, IMMUTABLE VALUE n) THEN n })\n"
        "END FUNCTION main\n",
        "already declared");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE value: Maybe OF integer = Some(1)\n"
        "\tprint(MATCH value { CASE Some(IMMUTABLE VALUE n) THEN n, CASE IMMUTABLE VALUE missing THEN 0, CASE _ THEN 1 })\n"
        "END FUNCTION main\n",
        "unreachable");
}

static void test_generic_match(void) {
    expect_output(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC FUNCTION value_or(IMMUTABLE VALUE value: Maybe OF T, IMMUTABLE VALUE fallback: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN MATCH value { CASE Some(IMMUTABLE VALUE inner) THEN inner, CASE None THEN fallback }\n"
        "END FUNCTION value_or\n"
        "PRIVATE GENERIC FUNCTION describe(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN MATCH value { CASE _ THEN \"anything\" }\n"
        "END FUNCTION describe\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(value_or OF string(Some(\"freya\"), \"none\"))\n"
        "\tprint(value_or OF integer(None, 42))\n"
        "\tprint(describe OF integer(1))\n"
        "END FUNCTION main\n",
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
