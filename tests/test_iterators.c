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
    "PRIVATE STRUCTURE Counter:\n"
    "\tPUBLIC MUTABLE VALUE FIELD current: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD limit: integer\n"
    "END STRUCTURE Counter\n"
    "IMPLEMENT Iterator OF integer FOR Counter:\n"
    "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: Counter) RETURNS IMMUTABLE VALUE Maybe OF integer:\n"
    "\t\tIF SELF.current GREATER THAN OR EQUAL SELF.limit:\n"
    "\t\t\tRETURN None\n"
    "\t\tEND\n"
    "\t\tIMMUTABLE VALUE VARIABLE value: integer = SELF.current\n"
    "\t\tBIND SELF.current + 1 TO SELF.current\n"
    "\t\tRETURN Some(value)\n"
    "\tEND FUNCTION next\n"
    "END IMPLEMENT Counter\n";

static void test_enum_and_match(void) {
    expect_output(
        "PRIVATE ENUMERATION Shape:\n"
        "\tCircle(float)\n"
        "\tRect(float)\n"
        "\tPoint\n"
        "END ENUMERATION Shape\n"
        "PRIVATE FUNCTION describe(IMMUTABLE VALUE shape: Shape) RETURNS IMMUTABLE VALUE string:\n"
        "\tMATCH shape:\n"
        "\t\tCASE Shape::Circle(IMMUTABLE VALUE radius):\n"
        "\t\t\tRETURN \"circle\"\n"
        "\t\tEND\n"
        "\t\tCASE _:\n"
        "\t\t\tRETURN \"other\"\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION describe\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE shape: Shape = Shape::Circle(2.0)\n"
        "\tprint(describe(shape))\n"
        "\tprint(describe(Shape::Point))\n"
        "\tIMMUTABLE VALUE VARIABLE area: float = MATCH shape { CASE Circle(IMMUTABLE VALUE r) THEN r * r, CASE Rect(IMMUTABLE VALUE w) THEN w, CASE Point THEN 0.0 }\n"
        "\tprint(area)\n"
        "\tprint(shape EQUAL Shape::Circle(2.0))\n"
        "\tprint(shape NOT EQUAL Shape::Point)\n"
        "END FUNCTION main\n",
        "circle\nother\n4\ntrue\ntrue\n");
    expect_error("PRIVATE ENUMERATION Shape:\n"
    	"\tCircle(float)\n"
    	"\tPoint\n"
    	"END ENUMERATION Shape\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE shape: Shape = Shape::Point\n"
    	"\tIMMUTABLE VALUE VARIABLE x: integer = MATCH shape { CASE Circle(IMMUTABLE VALUE r) THEN 1 }\n"
    	"\tprint(x)\n"
    	"END FUNCTION main\n",
                 "not exhaustive");
    expect_error("PRIVATE ENUMERATION Shape:\n"
    	"\tCircle(float)\n"
    	"\tPoint\n"
    	"END ENUMERATION Shape\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE shape: Shape = Shape::Point\n"
    	"\tIMMUTABLE VALUE VARIABLE x: integer = MATCH shape { CASE Point THEN 1, CASE Point THEN 2, CASE _ THEN 3 }\n"
    	"\tprint(x)\n"
    	"END FUNCTION main\n",
                 "unreachable");
}

static void test_option_and_generic_enum(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE maybe: Maybe OF integer = Some(41)\n"
        "\tIMMUTABLE VALUE VARIABLE none: Maybe OF integer = None\n"
        "\tIMMUTABLE VALUE VARIABLE explicit: Maybe OF string = Some OF string(\"x\")\n"
        "\tprint(MATCH maybe { CASE Some(IMMUTABLE VALUE v) THEN v + 1, CASE None THEN 0 })\n"
        "\tprint(MATCH none { CASE Some(IMMUTABLE VALUE v) THEN v, CASE None THEN -1 })\n"
        "\tprint(MATCH explicit { CASE Some(IMMUTABLE VALUE v) THEN v, CASE None THEN EMPTY STRING })\n"
        "\tIMMUTABLE VALUE VARIABLE result: Result OF integer AND string = Result::Success OF integer AND string(7)\n"
        "\tprint(MATCH result { CASE Success(IMMUTABLE VALUE v) THEN v, CASE Failure(IMMUTABLE VALUE message) THEN -1 })\n"
        "END FUNCTION main\n",
        "42\n-1\nx\n7\n");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE maybe: Maybe OF integer = Some(\"x\")\n"
    	"END FUNCTION main\n",
                 "variant payload type mismatch");
}

static void test_builtin_iterators(void) {
    expect_output("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tMUTABLE VALUE VARIABLE xs: SHARED ARRAY OF integer = ARRAY 1, 2, 3 END AS SHARED ARRAY OF integer\n"
    	"\tFOR IMMUTABLE VALUE x: integer IN xs:\n"
    	"\t\tprint(x)\n"
    	"\t\tBIND 99 TO xs AT 1\n"
    	"\tEND\n"
    	"\tFOR IMMUTABLE VALUE c: character IN \"ab\":\n"
    	"\t\tprint(c)\n"
    	"\tEND\n"
    	"\tFOR IMMUTABLE VALUE i: integer IN 0..3:\n"
    	"\t\tprint(i)\n"
    	"\tEND\n"
    	"\tFOR IMMUTABLE VALUE i: integer IN 0..=2:\n"
    	"\t\tprint(i)\n"
    	"\tEND\n"
    	"\tFOR IMMUTABLE VALUE i: integer IN 5..2:\n"
    	"\t\tprint(i)\n"
    	"\tEND\n"
    	"\tFOR IMMUTABLE VALUE i: integer IN 9223372036854775806..=9223372036854775807:\n"
    	"\t\tprint(i)\n"
    	"\tEND\n"
    	"END FUNCTION main\n",
                  "1\n99\n3\na\nb\n0\n1\n2\n0\n1\n2\n"
                  "9223372036854775806\n9223372036854775807\n");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tFOR IMMUTABLE VALUE x: string IN ARRAY 1, 2 END:\n"
    	"\t\tprint(x)\n"
    	"\tEND\n"
    	"END FUNCTION main\n",
                 "loop variable type mismatch");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tFOR IMMUTABLE VALUE x: integer IN 42:\n"
    	"\t\tprint(x)\n"
    	"\tEND\n"
    	"END FUNCTION main\n",
                 "for loop requires");
}

static void test_user_iterator(void) {
    char source[4096];
    snprintf(source, sizeof source,
             "%sPRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tMUTABLE VALUE VARIABLE counter: Counter = NEW Counter( current: 0, limit: 3 )\n"
             "\tFOR IMMUTABLE VALUE n: integer IN counter:\n"
             "\t\tprint(n)\n"
             "\tEND\n"
             "\tprint(counter.current)\n"
             "\tMUTABLE VALUE VARIABLE second: Counter = NEW Counter( current: 10, limit: 13 )\n"
             "\tFOR IMMUTABLE VALUE n: integer IN second:\n"
             "\t\tIF n EQUAL 11:\n"
             "\t\t\tCONTINUE\n"
             "\t\tEND\n"
             "\t\tprint(n)\n"
             "\t\tIF n EQUAL 12:\n"
             "\t\t\tBREAK\n"
             "\t\tEND\n"
             "\tEND\n"
             "\tprint(second.current)\n"
             "END FUNCTION main\n",
             COUNTER);
    expect_no_leak(source, "0\n1\n2\n3\n10\n12\n13\n");
}

static void test_generic_iterator_and_method(void) {
    expect_output(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC STRUCTURE Repeat WHERE T: typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "\tPUBLIC MUTABLE VALUE FIELD remaining: integer\n"
        "END STRUCTURE Repeat\n"
        "GENERIC IMPLEMENT Iterator OF T FOR Repeat OF T WHERE T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: Repeat OF T) RETURNS IMMUTABLE VALUE Maybe OF T:\n"
        "\t\tIF SELF.remaining LESS THAN OR EQUAL 0:\n"
        "\t\t\tRETURN None\n"
        "\t\tEND\n"
        "\t\tBIND SELF.remaining - 1 TO SELF.remaining\n"
        "\t\tRETURN Some(SELF.value)\n"
        "\tEND FUNCTION next\n"
        "END IMPLEMENT Repeat\n"
        "GENERIC IMPLEMENT Repeat OF T WHERE T: typing::AnyType:\n"
        "\tPUBLIC GENERIC FUNCTION peek(IMMUTABLE VALUE SELF: Repeat OF T, IMMUTABLE VALUE fallback: U) WHERE U: typing::AnyType RETURNS IMMUTABLE VALUE U:\n"
        "\t\tRETURN fallback\n"
        "\tEND FUNCTION peek\n"
        "END IMPLEMENT Repeat\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE repeat: Repeat OF string = NEW Repeat OF string( value: \"go\", remaining: 2 )\n"
        "\tprint(repeat.peek OF string AND integer(7))\n"
        "\tFOR IMMUTABLE VALUE word: string IN repeat:\n"
        "\t\tprint(word)\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "7\ngo\ngo\n");
}

static void test_iterator_errors(void) {
    char source[4096];
    snprintf(source, sizeof source,
             "%sPRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tIMMUTABLE VALUE VARIABLE counter: Counter = NEW Counter( current: 0, limit: 3 )\n"
             "\tFOR IMMUTABLE VALUE n: integer IN counter:\n"
             "\t\tprint(n)\n"
             "\tEND\n"
             "END FUNCTION main\n",
             COUNTER);
    expect_error(source, "immutable");
    expect_error("PRIVATE STRUCTURE Plain:\n"
    	"\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
    	"END STRUCTURE Plain\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tMUTABLE VALUE VARIABLE plain: Plain = NEW Plain(value: 1)\n"
    	"\tFOR IMMUTABLE VALUE x: integer IN plain:\n"
    	"\t\tprint(x)\n"
    	"\tEND\n"
    	"END FUNCTION main\n",
                 "not iterable");
}

static void test_enum_cycle_collected(void) {
    expect_no_leak(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE ENUMERATION Wrap:\n"
        "\tNode(Node)\n"
        "\tEmpty\n"
        "END ENUMERATION Wrap\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..100:\n"
        "\t\tMUTABLE VALUE VARIABLE nodes: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: i) END AS SHARED ARRAY OF Node\n"
        "\t\tBIND nodes TO nodes AT 0.items\n"
        "\t\tMUTABLE VALUE VARIABLE wraps: ARRAY OF Wrap = ARRAY Wrap::Node(nodes AT 0) END\n"
        "\t\tBIND total + (MATCH wraps AT 0 { CASE Node(IMMUTABLE VALUE node) THEN node.value, CASE Empty THEN 0 }) TO total\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "4950\n");
}

static void test_iterator_return_release(void) {
    char source[4096];
    snprintf(source, sizeof source,
             "%sPRIVATE FUNCTION first() RETURNS IMMUTABLE VALUE integer:\n"
             "\tMUTABLE VALUE VARIABLE counter: Counter = NEW Counter( current: 5, limit: 9 )\n"
             "\tFOR IMMUTABLE VALUE n: integer IN counter:\n"
             "\t\tRETURN n\n"
             "\tEND\n"
             "\tRETURN -1\n"
             "END FUNCTION first\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tprint(first())\n"
             "END FUNCTION main\n",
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
