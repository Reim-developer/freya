#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void test_expression_macro(void) {
    expect_output(
        "private macro_rules! twice:\n"
        "\t($e:expr) => { $e + $e }\n"
        "end\n"
        "private function main() returns void:\n"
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
        "private function main() returns void:\n"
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
        "private function main() returns void:\n"
        "\tvariable rows: integer[][] = grid!([1, 2], [3, 4, 5])\n"
        "\tprint(rows[0][1] + rows[1][2])\n"
        "end\n",
        "7\n");
}

static void test_hygiene(void) {
    /* The transcriber's temp must not capture the call site's
       temp, and the argument still sees the call site's. */
    expect_output(
        "private macro_rules! with_temp:\n"
        "\t($e:expr) => { (anonymous function [auto capture] () returns integer:\n"
        "\t\tvariable temp: integer = $e\n"
        "\t\treturn temp * 2\n"
        "\tend)() }\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable temp: integer = 100\n"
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
        "\t($t:ty, $v:literal) => { (anonymous function (x: $t) returns $t:\n"
        "\t\treturn x\n"
        "\tend)($v) }\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable who: string = \"freya\"\n"
        "\tgreet!(who)\n"
        "\tprint(typed!(integer, 7))\n"
        "end\n",
        "hello\nfreya\n7\n");
}

static void test_expansion_errors(void) {
    expect_error(
        "private function main() returns void:\n"
        "\tprint(nope!(1))\n"
        "end\n",
        "unknown macro");
    expect_error(
        "private macro_rules! one:\n"
        "\t($e:expr) => { $e }\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(one!(1, 2))\n"
        "end\n",
        "no rule");
    expect_error(
        "private macro_rules! loop_forever:\n"
        "\t() => { loop_forever!() }\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(loop_forever!())\n"
        "end\n",
        "too deeply");
    expect_error(
        "private macro_rules! bad:\n"
        "\t($e:expr) => { $missing }\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(bad!(1))\n"
        "end\n",
        "missing");
}

static void test_tt_fragment(void) {
    expect_output(
        "private macro_rules! list:\n"
        "\t($($e:tt),*) => { [$($e),*] }\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(list!(10, 20, 30)[2])\n"
        "end\n",
        "30\n");
}

static void test_template_typed_and_fragment(void) {
    expect_output(
        "private template twice(x: integer) returns integer:\n"
        "\treturn x + x\n"
        "end\n"
        "private template with_temp(e: expr) returns integer:\n"
        "\tvariable temp: integer = e\n"
        "\treturn temp * 2\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable temp: integer = 100\n"
        "\tprint(twice!(21))\n"
        "\tprint(with_temp!(temp + 1))\n"
        "\tprint(temp)\n"
        "end\n",
        "42\n202\n100\n");
    /* A typed parameter type-checks its argument. */
    expect_error(
        "private template twice(x: integer) returns integer:\n"
        "\treturn x + x\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(twice!(\"nope\"))\n"
        "end\n",
        "expected integer, found string");
}

static void test_template_variadic_and_statement(void) {
    expect_output(
        "private template sum_all(values: integer...) returns integer:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor v: integer in values:\n"
        "\t\ttotal += v\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private template add_to(target: expr, amount: integer):\n"
        "\ttarget += amount\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(sum_all!(1, 2, 3, 4))\n"
        "\tmutable variable total: integer = 10\n"
        "\tadd_to!(total, 5)\n"
        "\tprint(total)\n"
        "end\n",
        "10\n15\n");
}

static void test_item_type_pattern_positions(void) {
    expect_output(
        "private template make_getter(name: ident, value: expr):\n"
        "\tprivate function name() returns integer:\n"
        "\t\treturn value\n"
        "\tend\n"
        "end\n"
        "private macro_rules! integer_type:\n"
        "\t() => { integer }\n"
        "end\n"
        "private macro_rules! some_pat:\n"
        "\t($n:ident) => { Some($n) }\n"
        "end\n"
        "private template vec_of(t: ty):\n"
        "\tt[]\n"
        "end\n"
        "make_getter!(answer, 42)\n"
        "private function main() returns void:\n"
        "\tprint(answer())\n"
        "\tvariable x: integer_type!() = 7\n"
        "\tprint(x)\n"
        "\tvariable xs: vec_of!(integer) = [1, 2]\n"
        "\tprint(xs[0] + xs[1])\n"
        "\tmatch Some(9):\n"
        "\t\tcase some_pat!(v):\n"
        "\t\t\tprint(v)\n"
        "\t\tend\n"
        "\t\tcase None:\n"
        "\t\t\tprint(0)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "42\n7\n3\n9\n");
}

static void test_ast_macro_quote_and_comptime(void) {
    expect_output(
        "private comptime function double_node(node: Ast) returns Ast:\n"
        "\treturn quote($(node) + $(node))\n"
        "end\n"
        "private macro twice(node: ast) returns ast:\n"
        "\treturn double_node(node)\n"
        "end\n"
        "private macro sum_list(items: ast...) returns ast:\n"
        "\tmutable variable total: Ast = ast_integer(0)\n"
        "\tfor item: Ast in items:\n"
        "\t\ttotal = ast_binary(\"+\", total, item)\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(twice!(21))\n"
        "\tprint(sum_list!(1, 2, 3, 4))\n"
        "end\n",
        "42\n10\n");
    /* Comptime helpers are not runtime functions. */
    expect_error(
        "private comptime function helper(x: integer) returns integer:\n"
        "\treturn x + 1\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(helper(1))\n"
        "end\n",
        "unknown function 'helper'");
}

static void test_ast_macro_gensym_and_items(void) {
    expect_output(
        "private macro with_temp(node: ast) returns ast:\n"
        "\tvariable name: string = ast_gensym(\"tmp\")\n"
        "\treturn quote_block:\n"
        "\t\tvariable $(ast_ident(name)): integer = $(node)\n"
        "\t\tprint($(ast_ident(name)) + 1)\n"
        "\tend\n"
        "end\n"
        "private macro make_fn(name: ast, value: ast) returns ast:\n"
        "\treturn quote_item:\n"
        "\t\tprivate function $(name)() returns integer:\n"
        "\t\t\treturn $(value)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n"
        "make_fn!(answer, 42)\n"
        "private function main() returns void:\n"
        "\tvariable tmp: integer = 100\n"
        "\twith_temp!(tmp)\n"
        "\tprint(tmp)\n"
        "\tprint(answer())\n"
        "end\n",
        "101\n100\n42\n");
}

static void test_ast_macro_errors(void) {
    expect_error(
        "private macro bad(node: ast) returns ast:\n"
        "\tast_error(\"wrong shape\")\n"
        "\treturn node\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(bad!(1))\n"
        "end\n",
        "wrong shape");
    expect_error(
        "private macro broken(node: ast) returns ast:\n"
        "\treturn ast_node(\"nonsense\", \"\", [])\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(broken!(1))\n"
        "end\n",
        "unknown Ast kind");
    /* Compile-time evaluation is sandboxed and budgeted: an
       endless macro body is a diagnostic, not a hung build. */
    expect_error(
        "private macro spin(node: ast) returns ast:\n"
        "\tmutable variable x: integer = 0\n"
        "\twhile true:\n"
        "\t\tx += 1\n"
        "\tend\n"
        "\treturn node\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(spin!(1))\n"
        "end\n",
        "instruction budget");
}

static void test_template_typed_parameter_types(void) {
    expect_output(
        "private template id_integer(x: integer) returns integer:\n"
        "\treturn x\n"
        "end\n"
        "private template id_boolean(x: boolean) returns boolean:\n"
        "\treturn x\n"
        "end\n"
        "private template id_string(x: string) returns string:\n"
        "\treturn x\n"
        "end\n"
        "private template id_float(x: float) returns float:\n"
        "\treturn x\n"
        "end\n"
        "private template id_array(x: integer[]) returns integer:\n"
        "\treturn x[0] + x[1]\n"
        "end\n"
        "private template id_option(x: Option<integer>) returns integer:\n"
        "\treturn x.value_or(0)\n"
        "end\n"
        "private template id_tuple(x: (integer, string)) returns integer:\n"
        "\treturn x.0\n"
        "end\n"
        "private template apply_fn(f: Function(integer) returns integer) returns integer:\n"
        "\treturn f(41)\n"
        "end\n"
        "private template sum_iter(x: Iterator<integer>) returns integer:\n"
        "\treturn x.sum()\n"
        "end\n"
        "private template id_map(x: Map<string, integer>) returns integer:\n"
        "\treturn x[\"a\"]\n"
        "end\n"
        "private function inc(x: integer) returns integer:\n"
        "\treturn x + 1\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(id_integer!(7))\n"
        "\tprint(id_boolean!(true))\n"
        "\tprint(id_string!(\"hi\"))\n"
        "\tprint(id_float!(1.5))\n"
        "\tprint(id_array!([20, 22]))\n"
        "\tprint(id_option!(Some(9)))\n"
        "\tprint(id_tuple!((5, \"x\")))\n"
        "\tprint(apply_fn!(inc))\n"
        "\tvariable m: Map<string, integer> = "
        "Map<string, integer> { \"a\": 3 }\n"
        "\tprint(id_map!(m))\n"
        "\tvariable it: Iterator<integer> = "
        "[1, 2, 3].map(anonymous function (x: integer) returns integer => x)\n"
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
                 "private template bad(e: %s) returns integer:\n"
                 "\treturn 1\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tprint(bad!(1 +))\n"
                 "end\n",
                 KINDS[i]);
        snprintf(needle, sizeof needle,
                 "is not a valid %s", KINDS[i]);
        expect_error(source, needle);
    }
}

/* The Ast node an invocation argument arrives as: kind,
   text, and child count for every supported expression
   form, plus the tokens fallback for a form with no
   structured node. The macro reports the node it was
   handed, so a conversion that mislabels a kind, drops a
   child, or loses the operator spelling fails here. */
static void test_ast_node_shapes(void) {
    expect_output(
        "private macro describe(node: ast) returns ast:\n"
        "\treturn ast_string(node.kind + \":\" + node.text + "
        "\":\" + \"{len(node.children)}\")\n"
        "end\n"
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "\tpublic field y: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(describe!(42))\n"
        "\tprint(describe!(1.5))\n"
        "\tprint(describe!(\"hi\"))\n"
        "\tprint(describe!(true))\n"
        "\tprint(describe!(value))\n"
        "\tprint(describe!(1 + 2))\n"
        "\tprint(describe!(7 div 2))\n"
        "\tprint(describe!(-value))\n"
        "\tprint(describe!(not ready))\n"
        "\tprint(describe!(compute(1, 2)))\n"
        "\tprint(describe!(xs.sum()))\n"
        "\tprint(describe!(point.x))\n"
        "\tprint(describe!(xs[0]))\n"
        "\tprint(describe!([1, 2, 3]))\n"
        "\tprint(describe!((1, \"x\")))\n"
        "\tprint(describe!(0..10))\n"
        "\tprint(describe!(0..=10))\n"
        "\tprint(describe!(ready ? 1 : 2))\n"
        "\tprint(describe!(new Point(x: 1, y: 2)))\n"
        "\tprint(describe!(compute() otherwise error))\n"
        "\tprint(describe!(await fetch()))\n"
        "\tprint(describe!(unsafe labs(-1)))\n"
        "\tprint(describe!(match value { case _ => 1 }))\n"
        "end\n",
        "integer:42:0\n"
        "float:1.5:0\n"
        "string:hi:0\n"
        "boolean:true:0\n"
        "ident:value:0\n"
        "binary:+:2\n"
        "binary:div:2\n"
        "unary:-:1\n"
        "unary:not:1\n"
        "call::3\n"
        "method:sum:1\n"
        "field:x:1\n"
        "index::2\n"
        "array::3\n"
        "tuple::2\n"
        "range:..:2\n"
        "range:..=:2\n"
        "ternary::3\n"
        "structure:Point:2\n"
        "otherwise:error:1\n"
        "await::1\n"
        "unsafe::1\n"
        "tokens::8\n");
    /* Span and origin: an argument node carries the
       invocation position and origin 0, so a macro can
       point its own diagnostics at the call site. */
    expect_output(
        "private macro locate(node: ast) returns ast:\n"
        "\treturn ast_string(\"{node.line}:{node.col}:"
        "{node.origin}\")\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(locate!(1))\n"
        "end\n",
        "5:16:0\n");
}

/* Every Ast constructor, evaluated: the value each built
   node computes is the assertion, so an emit path that
   drops parentheses, misspells an operator, or loses a
   child changes the printed result. */
static void test_ast_constructors_evaluate(void) {
    expect_output(
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "\tpublic field y: integer\n"
        "end\n"
        "private macro build(node: ast) returns ast:\n"
        "\tvariable point: Ast = ast_node(\"structure\", \"Point\", [\n"
        "\t\tast_node(\"field_init\", \"x\", [ast_integer(3)]),\n"
        "\t\tast_node(\"field_init\", \"y\", [ast_integer(4)])])\n"
        "\treturn ast_binary(\"+\",\n"
        "\t\tast_field(point, \"x\"),\n"
        "\t\tast_field(point, \"y\"))\n"
        "end\n"
        "private macro ops(node: ast) returns ast:\n"
        "\treturn ast_array([\n"
        "\t\tast_binary(\"div\", ast_integer(7), ast_integer(2)),\n"
        "\t\tast_unary(\"-\", ast_integer(5)),\n"
        "\t\tast_unary(\"~\", ast_integer(5)),\n"
        "\t\tast_index(ast_array([ast_integer(10), "
        "ast_integer(20)]), ast_integer(1)),\n"
        "\t\tast_node(\"ternary\", \"\", [ast_boolean(true), "
        "ast_integer(1), ast_integer(2)]),\n"
        "\t\tast_binary(\"*\", ast_node(\"group\", \"\", [\n"
        "\t\t\tast_binary(\"+\", ast_integer(1), ast_integer(2))]),\n"
        "\t\t\tast_integer(10)),\n"
        "\t\tast_call(ast_ident(\"len\"), [\n"
        "\t\t\tast_array([ast_integer(1), ast_integer(2), "
        "ast_integer(3)])])])\n"
        "end\n"
        "private macro joined(node: ast) returns ast:\n"
        "\treturn ast_join(ast_tokens([ast_integer(1)]),\n"
        "\t\tast_tokens([ast_token(\"+\"), ast_integer(2)]))\n"
        "end\n"
        "private macro pair(node: ast) returns ast:\n"
        "\treturn ast_node(\"tuple\", \"\", [ast_integer(40), "
        "ast_string(\"xy\")])\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(build!(0))\n"
        "\tvariable values: integer[] = ops!(0)\n"
        "\tfor value: integer in values:\n"
        "\t\tprint(value)\n"
        "\tend\n"
        "\tprint(joined!(0))\n"
        "\tvariable p: (integer, string) = pair!(0)\n"
        "\tprint(p.0 + len(p.1))\n"
        "\tprint(5 not in [1, 2])\n"
        "end\n",
        "7\n3\n-5\n-6\n20\n1\n30\n3\n3\n42\ntrue\n");
    /* The not-in operator and the boolean spelling through
       constructed nodes, and a string node whose text
       needs escaping in source but is a value here. */
    expect_output(
        "private macro make(node: ast) returns ast:\n"
        "\treturn ast_binary(\"not in\", ast_integer(5),\n"
        "\t\tast_array([ast_integer(1), ast_integer(2)]))\n"
        "end\n"
        "private macro truthy(node: ast) returns ast:\n"
        "\treturn ast_node(\"boolean\", \"yes\", [])\n"
        "end\n"
        "private macro text(node: ast) returns ast:\n"
        "\treturn ast_string(\"a\\\"b\\\\c\\nd\")\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(make!(0))\n"
        "\tprint(truthy!(0))\n"
        "\tprint(len(text!(0)))\n"
        "end\n",
        "true\nfalse\n7\n");
}

/* A comptime walk that rewrites operators: + becomes *
   and * becomes +, recursively. The expected values are
   the oracle computed by hand; a walk that misses a
   subtree or rebuilds children in the wrong order
   prints a different number. */
static void test_ast_rewrite_walk(void) {
    expect_output(
        "private comptime function swap(node: Ast) returns Ast:\n"
        "\tmutable variable children: Ast[] = []\n"
        "\tfor child: Ast in node.children:\n"
        "\t\tchildren.push(swap(child))\n"
        "\tend\n"
        "\tif node.kind == \"binary\" and node.text == \"+\":\n"
        "\t\treturn ast_node(\"binary\", \"*\", children)\n"
        "\tend\n"
        "\tif node.kind == \"binary\" and node.text == \"*\":\n"
        "\t\treturn ast_node(\"binary\", \"+\", children)\n"
        "\tend\n"
        "\treturn ast_node(node.kind, node.text, children)\n"
        "end\n"
        "private macro swapped(node: ast) returns ast:\n"
        "\treturn swap(node)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(swapped!((1 + 2) * (3 + 4)))\n"
        "\tprint(swapped!(2 * 3 + 4 * 5))\n"
        "\tprint(swapped!(-(1 + 2)))\n"
        "end\n",
        "14\n45\n-2\n");
}

/* quote_type and quote_pattern build nodes for the type
   and pattern positions; ast_block and ast_items compose
   statement and declaration sequences. */
static void test_quote_type_pattern_and_compose(void) {
    expect_output(
        "private macro integer_list(node: ast) returns ast:\n"
        "\treturn quote_type(integer[])\n"
        "end\n"
        "private macro some_value(node: ast) returns ast:\n"
        "\treturn quote_pattern(Some(v))\n"
        "end\n"
        "private macro two_prints(node: ast) returns ast:\n"
        "\treturn ast_block([ast_tokens(["
        "ast_token(\"print\"), ast_token(\"(\"), "
        "ast_integer(1), ast_token(\")\"), "
        "ast_token(\"\\n\"), ast_token(\"print\"), "
        "ast_token(\"(\"), ast_integer(2), "
        "ast_token(\")\")])])\n"
        "end\n"
        "private macro two_fns(node: ast) returns ast:\n"
        "\treturn ast_items([\n"
        "\t\tquote_item:\n"
        "\t\t\tprivate function first() returns integer:\n"
        "\t\t\t\treturn 10\n"
        "\t\t\tend\n"
        "\t\tend,\n"
        "\t\tquote_item:\n"
        "\t\t\tprivate function second() returns integer:\n"
        "\t\t\t\treturn 32\n"
        "\t\t\tend\n"
        "\t\tend])\n"
        "end\n"
        "two_fns!(0)\n"
        "private function main() returns void:\n"
        "\tvariable xs: integer_list!(0) = [20, 22]\n"
        "\tprint(xs[0] + xs[1])\n"
        "\tmatch Some(9):\n"
        "\t\tcase some_value!(0):\n"
        "\t\t\tprint(v)\n"
        "\t\tend\n"
        "\t\tcase None:\n"
        "\t\t\tprint(0)\n"
        "\t\tend\n"
        "\tend\n"
        "\ttwo_prints!(0)\n"
        "\tprint(first() + second())\n"
        "end\n",
        "42\n9\n1\n2\n42\n");
}

/* Gensym names are fresh per call: two bindings from one
   expansion and two expansions in one scope coexist, and
   neither captures the call-site name. */
static void test_ast_gensym_freshness(void) {
    expect_output(
        "private macro declare(node: ast) returns ast:\n"
        "\tvariable a: string = ast_gensym(\"tmp\")\n"
        "\tvariable b: string = ast_gensym(\"tmp\")\n"
        "\treturn quote_block:\n"
        "\t\tvariable $(ast_ident(a)): integer = $(node)\n"
        "\t\tvariable $(ast_ident(b)): integer = $(node) + 1\n"
        "\t\tprint($(ast_ident(a)) + $(ast_ident(b)))\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable tmp: integer = 100\n"
        "\tdeclare!(10)\n"
        "\tdeclare!(20)\n"
        "\tprint(tmp)\n"
        "end\n",
        "21\n41\n100\n");
}

/* Malformed Ast nodes are diagnostics naming the defect,
   never a crash, a hang, or silently wrong code. */
static void test_ast_malformed_nodes(void) {
    static const struct {
        const char *body;
        const char *needle;
    } cases[] = {
        {"return ast_node(\"binary\", \"+\", [ast_integer(1)])",
         "needs 2 children, found 1"},
        {"return ast_node(\"unary\", \"-\", [])",
         "needs 1 children, found 0"},
        {"return ast_node(\"call\", \"\", [])",
         "Ast call needs a callee child"},
        {"return ast_node(\"method\", \"sum\", [])",
         "Ast method needs a receiver child"},
        {"return ast_node(\"field\", \"x\", "
         "[ast_integer(1), ast_integer(2)])",
         "needs 1 children, found 2"},
        {"return ast_node(\"ternary\", \"\", [ast_boolean(true)])",
         "needs 3 children, found 1"},
        {"return ast_node(\"integer\", \"12x\", [])",
         "invalid integer literal '12x'"},
        {"return ast_node(\"float\", \"1.2.3\", [])",
         "invalid float literal '1.2.3'"},
        {"return ast_binary(\"+++\", ast_integer(1), ast_integer(2))",
         "invalid operator '+++'"},
        {"return ast_unary(\"++\", ast_integer(1))",
         "invalid unary operator '++'"},
        {"return ast_token(\"1 2\")",
         "is not one token"},
        {"return ast_token(\"`\")",
         "is not one token"},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        char source[1024];
        snprintf(source, sizeof source,
                 "private macro bad(node: ast) returns ast:\n"
                 "\t%s\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tprint(bad!(1))\n"
                 "end\n",
                 cases[i].body);
        expect_error(source, cases[i].needle);
    }
    /* An overlong integer literal and a node nested past
       the depth bound are refused by name. */
    expect_error(
        "private macro bad(node: ast) returns ast:\n"
        "\treturn ast_node(\"integer\", "
        "\"1111111111111111111111111111111111111111"
        "1111111111111111111111111111111111111111\", [])\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(bad!(1))\n"
        "end\n",
        "integer literal in Ast is too long");
    expect_error(
        "private macro deep(node: ast) returns ast:\n"
        "\tmutable variable current: Ast = ast_integer(1)\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < 600:\n"
        "\t\tcurrent = ast_unary(\"-\", current)\n"
        "\t\ti += 1\n"
        "\tend\n"
        "\treturn current\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(deep!(1))\n"
        "end\n",
        "too large or too deep");
    /* A macro body that fails at runtime reports the
       failure at the invocation, naming the macro. */
    expect_error(
        "private macro boom(node: ast) returns ast:\n"
        "\tvariable xs: integer[] = [1]\n"
        "\treturn ast_integer(xs[5])\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(boom!(1))\n"
        "end\n",
        "boom");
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
    RUN_TEST(test_ast_node_shapes);
    RUN_TEST(test_ast_constructors_evaluate);
    RUN_TEST(test_ast_rewrite_walk);
    RUN_TEST(test_quote_type_pattern_and_compose);
    RUN_TEST(test_ast_gensym_freshness);
    RUN_TEST(test_ast_malformed_nodes);
    return UNITY_END();
}
