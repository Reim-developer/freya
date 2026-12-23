#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void expect_output(const char *source, const char *output) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, result.output);
}

static void expect_error(const char *source, const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.diagnostics, needle),
                                 result.diagnostics);
}

static void test_expression_macro(void) {
    expect_output(
        "private macro_rules! twice:\n"
        "\t($e:expr) => { $e + $e }\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(twice!(21))\n"
        "\tprint(twice![1 + 2])\n"
        "end\n",
        "42\n6\n");
}

static void test_repetition_and_recursion(void) {
    expect_output(
        "private macro_rules! sum:\n"
        "\t() => { 0 }\n"
        "\t($first:expr $(, $rest:expr)*) => { $first + "
        "sum!($($rest),*) }\n"
        "end\n"
        "private macro_rules! count:\n"
        "\t($($e:expr),*) => { len([$($e),*]) }\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(sum!(1, 2, 3, 4))\n"
        "\tprint(sum!())\n"
        "\tprint(count!(9, 8, 7))\n"
        "end\n",
        "10\n0\n3\n");
}

static void test_nested_repetition(void) {
    /* Regression: repetition pattern depth must not conflate
       with iteration recursion depth. */
    expect_output(
        "private macro_rules! grid:\n"
        "\t($([$($e:expr),*]),*) => { [$([$($e),*]),*] }\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar rows: int[][] = grid!([1, 2], [3, 4, 5])\n"
        "\tprint(rows[0][1] + rows[1][2])\n"
        "end\n",
        "7\n");
}

static void test_hygiene(void) {
    /* The transcriber's temp must not capture the call site's
       temp, and the argument still sees the call site's. */
    expect_output(
        "private macro_rules! with_temp:\n"
        "\t($e:expr) => { (anonymous function [auto capture] () -> int:\n"
        "\t\tvar temp: int = $e\n"
        "\t\treturn temp * 2\n"
        "\tend)() }\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar temp: int = 100\n"
        "\tprint(with_temp!(temp + 1))\n"
        "\tprint(temp)\n"
        "end\n",
        "202\n100\n");
}

static void test_statement_macro_and_fragments(void) {
    expect_output(
        "private macro_rules! greet:\n"
        "\t($name:ident) => {\n"
        "\t\tprint(\"hello\")\n"
        "\t\tprint($name)\n"
        "\t}\n"
        "end\n"
        "private macro_rules! typed:\n"
        "\t($t:ty, $v:literal) => { (anonymous function (x: $t) -> $t:\n"
        "\t\treturn x\n"
        "\tend)($v) }\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar who: string = \"freya\"\n"
        "\tgreet!(who)\n"
        "\tprint(typed!(int, 7))\n"
        "end\n",
        "hello\nfreya\n7\n");
}

static void test_expansion_errors(void) {
    expect_error(
        "private function main() -> void:\n"
        "\tprint(nope!(1))\n"
        "end\n",
        "unknown macro");
    expect_error(
        "private macro_rules! one:\n"
        "\t($e:expr) => { $e }\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(one!(1, 2))\n"
        "end\n",
        "no rule");
    expect_error(
        "private macro_rules! loop_forever:\n"
        "\t() => { loop_forever!() }\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(loop_forever!())\n"
        "end\n",
        "too deeply");
    expect_error(
        "private macro_rules! bad:\n"
        "\t($e:expr) => { $missing }\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(bad!(1))\n"
        "end\n",
        "missing");
}

static void test_tt_fragment(void) {
    expect_output(
        "private macro_rules! list:\n"
        "\t($($e:tt),*) => { [$($e),*] }\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(list!(10, 20, 30)[2])\n"
        "end\n",
        "30\n");
}

static void test_template_typed_and_fragment(void) {
    expect_output(
        "private template twice(x: int) -> int:\n"
        "\treturn x + x\n"
        "end\n"
        "private template with_temp(e: expr) -> int:\n"
        "\tvar temp: int = e\n"
        "\treturn temp * 2\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar temp: int = 100\n"
        "\tprint(twice!(21))\n"
        "\tprint(with_temp!(temp + 1))\n"
        "\tprint(temp)\n"
        "end\n",
        "42\n202\n100\n");
    /* A typed parameter type-checks its argument. */
    expect_error(
        "private template twice(x: int) -> int:\n"
        "\treturn x + x\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(twice!(\"nope\"))\n"
        "end\n",
        "expected int, found string");
}

static void test_template_variadic_and_statement(void) {
    expect_output(
        "private template sum_all(values: int...) -> int:\n"
        "\tmutable var total: int = 0\n"
        "\tfor v: int in values:\n"
        "\t\ttotal += v\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private template add_to(target: expr, amount: int):\n"
        "\ttarget += amount\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(sum_all!(1, 2, 3, 4))\n"
        "\tmutable var total: int = 10\n"
        "\tadd_to!(total, 5)\n"
        "\tprint(total)\n"
        "end\n",
        "10\n15\n");
}

static void test_item_type_pattern_positions(void) {
    expect_output(
        "private template make_getter(name: ident, value: expr):\n"
        "\tprivate function name() -> int:\n"
        "\t\treturn value\n"
        "\tend\n"
        "end\n"
        "private macro_rules! int_type:\n"
        "\t() => { int }\n"
        "end\n"
        "private macro_rules! some_pat:\n"
        "\t($n:ident) => { Some($n) }\n"
        "end\n"
        "private template vec_of(t: ty):\n"
        "\tt[]\n"
        "end\n"
        "make_getter!(answer, 42)\n"
        "private function main() -> void:\n"
        "\tprint(answer())\n"
        "\tvar x: int_type!() = 7\n"
        "\tprint(x)\n"
        "\tvar xs: vec_of!(int) = [1, 2]\n"
        "\tprint(xs[0] + xs[1])\n"
        "\tmatch Some(9):\n"
        "\t\tsome_pat!(v):\n"
        "\t\t\tprint(v)\n"
        "\t\tend\n"
        "\t\tNone:\n"
        "\t\t\tprint(0)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "42\n7\n3\n9\n");
}

static void test_ast_macro_quote_and_comptime(void) {
    expect_output(
        "private comptime function double_node(node: Ast) -> Ast:\n"
        "\treturn quote($(node) + $(node))\n"
        "end\n"
        "private macro twice(node: ast) -> ast:\n"
        "\treturn double_node(node)\n"
        "end\n"
        "private macro sum_list(items: ast...) -> ast:\n"
        "\tmutable var total: Ast = ast_int(0)\n"
        "\tfor item: Ast in items:\n"
        "\t\ttotal = ast_binary(\"+\", total, item)\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(twice!(21))\n"
        "\tprint(sum_list!(1, 2, 3, 4))\n"
        "end\n",
        "42\n10\n");
    /* Comptime helpers are not runtime functions. */
    expect_error(
        "private comptime function helper(x: int) -> int:\n"
        "\treturn x + 1\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(helper(1))\n"
        "end\n",
        "unknown function 'helper'");
}

static void test_ast_macro_gensym_and_items(void) {
    expect_output(
        "private macro with_temp(node: ast) -> ast:\n"
        "\tvar name: string = ast_gensym(\"tmp\")\n"
        "\treturn quote_block:\n"
        "\t\tvar $(ast_ident(name)): int = $(node)\n"
        "\t\tprint($(ast_ident(name)) + 1)\n"
        "\tend\n"
        "end\n"
        "private macro make_fn(name: ast, value: ast) -> ast:\n"
        "\treturn quote_item:\n"
        "\t\tprivate function $(name)() -> int:\n"
        "\t\t\treturn $(value)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n"
        "make_fn!(answer, 42)\n"
        "private function main() -> void:\n"
        "\tvar tmp: int = 100\n"
        "\twith_temp!(tmp)\n"
        "\tprint(tmp)\n"
        "\tprint(answer())\n"
        "end\n",
        "101\n100\n42\n");
}

static void test_ast_macro_errors(void) {
    expect_error(
        "private macro bad(node: ast) -> ast:\n"
        "\tast_error(\"wrong shape\")\n"
        "\treturn node\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(bad!(1))\n"
        "end\n",
        "wrong shape");
    expect_error(
        "private macro broken(node: ast) -> ast:\n"
        "\treturn ast_node(\"nonsense\", \"\", [])\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(broken!(1))\n"
        "end\n",
        "unknown Ast kind");
    /* Compile-time evaluation is sandboxed and budgeted: an
       endless macro body is a diagnostic, not a hung build. */
    expect_error(
        "private macro spin(node: ast) -> ast:\n"
        "\tmutable var x: int = 0\n"
        "\twhile true:\n"
        "\t\tx += 1\n"
        "\tend\n"
        "\treturn node\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(spin!(1))\n"
        "end\n",
        "instruction budget");
}

static void test_template_typed_parameter_types(void) {
    expect_output(
        "private template id_int(x: int) -> int:\n"
        "\treturn x\n"
        "end\n"
        "private template id_bool(x: bool) -> bool:\n"
        "\treturn x\n"
        "end\n"
        "private template id_string(x: string) -> string:\n"
        "\treturn x\n"
        "end\n"
        "private template id_float(x: float) -> float:\n"
        "\treturn x\n"
        "end\n"
        "private template id_array(x: int[]) -> int:\n"
        "\treturn x[0] + x[1]\n"
        "end\n"
        "private template id_option(x: Option<int>) -> int:\n"
        "\treturn x.unwrap_or(0)\n"
        "end\n"
        "private template id_tuple(x: (int, string)) -> int:\n"
        "\treturn x.0\n"
        "end\n"
        "private template apply_fn(f: Function(int) -> int) -> int:\n"
        "\treturn f(41)\n"
        "end\n"
        "private template sum_iter(x: Iterator<int>) -> int:\n"
        "\treturn x.sum()\n"
        "end\n"
        "private template id_map(x: Map<string, int>) -> int:\n"
        "\treturn x[\"a\"]\n"
        "end\n"
        "private function inc(x: int) -> int:\n"
        "\treturn x + 1\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(id_int!(7))\n"
        "\tprint(id_bool!(true))\n"
        "\tprint(id_string!(\"hi\"))\n"
        "\tprint(id_float!(1.5))\n"
        "\tprint(id_array!([20, 22]))\n"
        "\tprint(id_option!(Some(9)))\n"
        "\tprint(id_tuple!((5, \"x\")))\n"
        "\tprint(apply_fn!(inc))\n"
        "\tvar m: Map<string, int> = "
        "Map<string, int> { \"a\": 3 }\n"
        "\tprint(id_map!(m))\n"
        "\tvar it: Iterator<int> = "
        "[1, 2, 3].map(anonymous function (x: int) -> int => x)\n"
        "\tprint(sum_iter!(it))\n"
        "end\n",
        "7\ntrue\nhi\n1.5\n42\n9\n5\n42\n3\n6\n");
}

static void test_template_invalid_fragments(void) {
    static const char *const KINDS[] = {
        "expr", "ident", "ty", "literal", "stmt", "pat",
    };
    size_t i;
    for (i = 0; i < sizeof KINDS / sizeof KINDS[0]; i++) {
        char source[512];
        char needle[128];
        snprintf(source, sizeof source,
                 "private template bad(e: %s) -> int:\n"
                 "\treturn 1\n"
                 "end\n"
                 "private function main() -> void:\n"
                 "\tprint(bad!(1 +))\n"
                 "end\n",
                 KINDS[i]);
        snprintf(needle, sizeof needle,
                 "is not a valid %s", KINDS[i]);
        expect_error(source, needle);
    }
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_expression_macro);
    RUN_TEST(test_repetition_and_recursion);
    RUN_TEST(test_nested_repetition);
    RUN_TEST(test_hygiene);
    RUN_TEST(test_statement_macro_and_fragments);
    RUN_TEST(test_expansion_errors);
    RUN_TEST(test_tt_fragment);
    RUN_TEST(test_template_typed_and_fragment);
    RUN_TEST(test_template_variadic_and_statement);
    RUN_TEST(test_item_type_pattern_positions);
    RUN_TEST(test_ast_macro_quote_and_comptime);
    RUN_TEST(test_ast_macro_gensym_and_items);
    RUN_TEST(test_ast_macro_errors);
    RUN_TEST(test_template_typed_parameter_types);
    RUN_TEST(test_template_invalid_fragments);
    return UNITY_END();
}
