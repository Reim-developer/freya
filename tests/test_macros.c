#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void test_expression_macro(void) {
    expect_output(
        "PRIVATE MACRO_RULES! twice:\n"
        "\t($e:EXPR) THEN { $e + $e }\n"
        "END MACRO_RULES twice\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(twice!(21))\n"
        "\tprint(twice!(1 + 2))\n"
        "END FUNCTION main\n",
        "42\n6\n");
}

static void test_repetition_and_recursion(void) {
    expect_output(
        "PRIVATE MACRO_RULES! sum:\n"
        "\t() THEN { 0 }\n"
        "\t($first:EXPR $(, $rest:EXPR)*) THEN { $first + sum!($($rest),*) }\n"
        "END MACRO_RULES sum\n"
        "PRIVATE MACRO_RULES! count:\n"
        "\t($($e:EXPR),*) THEN { len(ARRAY $($e),* END) }\n"
        "END MACRO_RULES count\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(sum!(1, 2, 3, 4))\n"
        "\tprint(sum!())\n"
        "\tprint(count!(9, 8, 7))\n"
        "END FUNCTION main\n",
        "10\n0\n3\n");
}

static void test_nested_repetition(void) {
    /* Regression: repetition pattern depth must not conflate
       with iteration recursion depth. */
    expect_output(
        "PRIVATE MACRO_RULES! grid:\n"
        "\t($(ARRAY $($e:EXPR),* END),*) THEN { ARRAY $(ARRAY $($e),* END),* END }\n"
        "END MACRO_RULES grid\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE rows: ARRAY OF (ARRAY OF integer) = grid!(ARRAY 1, 2 END, ARRAY 3, 4, 5 END)\n"
        "\tprint(rows AT 0 AT 1 + rows AT 1 AT 2)\n"
        "END FUNCTION main\n",
        "7\n");
}

static void test_hygiene(void) {
    /* The transcriber's temp must not capture the call site's
       temp, and the argument still sees the call site's. */
    expect_output(
        "PRIVATE MACRO_RULES! with_temp:\n"
        "\t($e:EXPR) THEN { (ANONYMOUS FUNCTION AUTO CAPTURE () RETURNS integer:\n"
        "\t\tVARIABLE temp: integer = $e\n"
        "\t\tRETURN temp * 2\n"
        "\tEND)() }\n"
        "END MACRO_RULES with_temp\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE temp: integer = 100\n"
        "\tprint(with_temp!(temp + 1))\n"
        "\tprint(temp)\n"
        "END FUNCTION main\n",
        "202\n100\n");
}

static void test_statement_macro_and_fragments(void) {
    expect_output(
        "PRIVATE MACRO_RULES! greet:\n"
        "\t($name:IDENT) THEN {\n"
        "\t\tprint(\"hello\")\n"
        "\t\tprint($name)\n"
        "\t}\n"
        "END MACRO_RULES greet\n"
        "PRIVATE MACRO_RULES! typed:\n"
        "\t($t:TY, $v:LITERAL) THEN { (ANONYMOUS FUNCTION (x: $t) RETURNS $t:\n"
        "\t\tRETURN x\n"
        "\tEND)($v) }\n"
        "END MACRO_RULES typed\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE who: string = \"freya\"\n"
        "\tgreet!(who)\n"
        "\tprint(typed!(integer, 7))\n"
        "END FUNCTION main\n",
        "hello\nfreya\n7\n");
}

static void test_expansion_errors(void) {
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(nope!(1))\n"
        "END FUNCTION main\n",
        "unknown macro");
    expect_error(
        "PRIVATE MACRO_RULES! one:\n"
        "\t($e:EXPR) THEN { $e }\n"
        "END MACRO_RULES one\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(one!(1, 2))\n"
        "END FUNCTION main\n",
        "no rule");
    expect_error(
        "PRIVATE MACRO_RULES! loop_forever:\n"
        "\t() THEN { loop_forever!() }\n"
        "END MACRO_RULES loop_forever\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(loop_forever!())\n"
        "END FUNCTION main\n",
        "too deeply");
    expect_error(
        "PRIVATE MACRO_RULES! bad:\n"
        "\t($e:EXPR) THEN { $missing }\n"
        "END MACRO_RULES bad\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(bad!(1))\n"
        "END FUNCTION main\n",
        "missing");
}

static void test_tt_fragment(void) {
    expect_output(
        "PRIVATE MACRO_RULES! list:\n"
        "\t($($e:TT),*) THEN { ARRAY $($e),* END }\n"
        "END MACRO_RULES list\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(list!(10, 20, 30) AT 2)\n"
        "END FUNCTION main\n",
        "30\n");
}

static void test_template_typed_and_fragment(void) {
    expect_output(
        "PRIVATE TEMPLATE twice(x: integer) RETURNS integer:\n"
        "\tRETURN x + x\n"
        "END\n"
        "PRIVATE TEMPLATE with_temp(e: EXPR) RETURNS integer:\n"
        "\tVARIABLE temp: integer = e\n"
        "\tRETURN temp * 2\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE temp: integer = 100\n"
        "\tprint(twice!(21))\n"
        "\tprint(with_temp!(temp + 1))\n"
        "\tprint(temp)\n"
        "END FUNCTION main\n",
        "42\n202\n100\n");
    /* A typed parameter type-checks its argument. */
    expect_error(
        "PRIVATE TEMPLATE twice(x: integer) RETURNS integer:\n"
        "\tRETURN x + x\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(twice!(\"nope\"))\n"
        "END FUNCTION main\n",
        "expected integer, found string");
}

static void test_template_variadic_and_statement(void) {
    expect_output(
        "PRIVATE TEMPLATE sum_all(values: integer...) RETURNS integer:\n"
        "\tMUTABLE VARIABLE total: integer = 0\n"
        "\tFOR v: integer IN values:\n"
        "\t\tBIND total + v TO total\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END\n"
        "PRIVATE TEMPLATE add_to(target: EXPR, amount: integer):\n"
        "\tBIND target + amount TO target\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(sum_all!(1, 2, 3, 4))\n"
        "\tMUTABLE VARIABLE total: integer = 10\n"
        "\tadd_to!(total, 5)\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "10\n15\n");
}

static void test_item_type_pattern_positions(void) {
    expect_output(
        "PRIVATE TEMPLATE make_getter(name: IDENT, value: EXPR):\n"
        "\tPRIVATE FUNCTION name() RETURNS integer:\n"
        "\t\tRETURN value\n"
        "\tEND FUNCTION name\n"
        "END\n"
        "PRIVATE MACRO_RULES! integer_type:\n"
        "\t() THEN { integer }\n"
        "END MACRO_RULES integer_type\n"
        "PRIVATE MACRO_RULES! some_pat:\n"
        "\t($n:IDENT) THEN { Some($n) }\n"
        "END MACRO_RULES some_pat\n"
        "PRIVATE TEMPLATE vec_of(t: TY):\n"
        "\tARRAY OF t\n"
        "END\n"
        "make_getter!(answer, 42)\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(answer())\n"
        "\tVARIABLE x: integer_type!() = 7\n"
        "\tprint(x)\n"
        "\tVARIABLE xs: vec_of!(integer) = ARRAY 1, 2 END\n"
        "\tprint(xs AT 0 + xs AT 1)\n"
        "\tMATCH Some(9):\n"
        "\t\tCASE some_pat!(v):\n"
        "\t\t\tprint(v)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "42\n7\n3\n9\n");
}

static void test_ast_macro_quote_and_comptime(void) {
    expect_output(
        "PRIVATE COMPTIME FUNCTION double_node(node: Ast) RETURNS Ast:\n"
        "\tRETURN quote($(node) + $(node))\n"
        "END FUNCTION double_node\n"
        "PRIVATE MACRO twice(node: AST) RETURNS AST:\n"
        "\tRETURN double_node(node)\n"
        "END\n"
        "PRIVATE MACRO sum_list(items: AST...) RETURNS AST:\n"
        "\tMUTABLE VARIABLE total: Ast = ast_integer(0)\n"
        "\tFOR item: Ast IN items:\n"
        "\t\tBIND ast_binary(\"+\", total, item) TO total\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(twice!(21))\n"
        "\tprint(sum_list!(1, 2, 3, 4))\n"
        "END FUNCTION main\n",
        "42\n10\n");
    /* Comptime helpers are not runtime functions. */
    expect_error(
        "PRIVATE COMPTIME FUNCTION helper(x: integer) RETURNS integer:\n"
        "\tRETURN x + 1\n"
        "END FUNCTION helper\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(helper(1))\n"
        "END FUNCTION main\n",
        "unknown function 'helper'");
}

static void test_ast_macro_gensym_and_items(void) {
    expect_output(
        "PRIVATE MACRO with_temp(node: AST) RETURNS AST:\n"
        "\tVARIABLE name: string = ast_gensym(\"tmp\")\n"
        "\tRETURN quote_block:\n"
        "\t\tVARIABLE $(ast_ident(name)): integer = $(node)\n"
        "\t\tprint($(ast_ident(name)) + 1)\n"
        "\tEND\n"
        "END\n"
        "PRIVATE MACRO make_fn(name: AST, value: AST) RETURNS AST:\n"
        "\tRETURN quote_item:\n"
        "\t\tPRIVATE FUNCTION $(name)() RETURNS integer:\n"
        "\t\t\tRETURN $(value)\n"
        "\t\tEND FUNCTION $(name)\n"
        "\tEND\n"
        "END\n"
        "make_fn!(answer, 42)\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE tmp: integer = 100\n"
        "\twith_temp!(tmp)\n"
        "\tprint(tmp)\n"
        "\tprint(answer())\n"
        "END FUNCTION main\n",
        "101\n100\n42\n");
}

static void test_ast_macro_errors(void) {
    expect_error(
        "PRIVATE MACRO bad(node: AST) RETURNS AST:\n"
        "\tast_error(\"wrong shape\")\n"
        "\tRETURN node\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(bad!(1))\n"
        "END FUNCTION main\n",
        "wrong shape");
    expect_error(
        "PRIVATE MACRO broken(node: AST) RETURNS AST:\n"
        "\tRETURN ast_node(\"nonsense\", EMPTY STRING, ARRAY END)\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(broken!(1))\n"
        "END FUNCTION main\n",
        "unknown Ast kind");
    /* Compile-time evaluation is sandboxed and budgeted: an
       endless macro body is a diagnostic, not a hung build. */
    expect_error(
        "PRIVATE MACRO spin(node: AST) RETURNS AST:\n"
        "\tMUTABLE VARIABLE x: integer = 0\n"
        "\tWHILE TRUE:\n"
        "\t\tBIND x + 1 TO x\n"
        "\tEND\n"
        "\tRETURN node\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(spin!(1))\n"
        "END FUNCTION main\n",
        "instruction budget");
}

static void test_template_typed_parameter_types(void) {
    expect_output(
        "PRIVATE TEMPLATE id_integer(x: integer) RETURNS integer:\n"
        "\tRETURN x\n"
        "END\n"
        "PRIVATE TEMPLATE id_boolean(x: boolean) RETURNS boolean:\n"
        "\tRETURN x\n"
        "END\n"
        "PRIVATE TEMPLATE id_string(x: string) RETURNS string:\n"
        "\tRETURN x\n"
        "END\n"
        "PRIVATE TEMPLATE id_float(x: float) RETURNS float:\n"
        "\tRETURN x\n"
        "END\n"
        "PRIVATE TEMPLATE id_array(x: ARRAY OF integer) RETURNS integer:\n"
        "\tRETURN x AT 0 + x AT 1\n"
        "END\n"
        "PRIVATE TEMPLATE id_option(x: Maybe OF integer) RETURNS integer:\n"
        "\tRETURN x.value_or(0)\n"
        "END\n"
        "PRIVATE TEMPLATE id_tuple(x: (integer, string)) RETURNS integer:\n"
        "\tRETURN x.0\n"
        "END\n"
        "PRIVATE TEMPLATE apply_fn(f: Function(integer) RETURNS integer) RETURNS integer:\n"
        "\tRETURN f(41)\n"
        "END\n"
        "PRIVATE TEMPLATE sum_iter(x: Iterator OF integer) RETURNS integer:\n"
        "\tRETURN x.sum()\n"
        "END\n"
        "PRIVATE TEMPLATE id_map(x: Map OF string TO integer) RETURNS integer:\n"
        "\tRETURN x AT \"a\"\n"
        "END\n"
        "PRIVATE FUNCTION inc(x: integer) RETURNS integer:\n"
        "\tRETURN x + 1\n"
        "END FUNCTION inc\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(id_integer!(7))\n"
        "\tprint(id_boolean!(TRUE))\n"
        "\tprint(id_string!(\"hi\"))\n"
        "\tprint(id_float!(1.5))\n"
        "\tprint(id_array!(ARRAY 20, 22 END))\n"
        "\tprint(id_option!(Some(9)))\n"
        "\tprint(id_tuple!((5, \"x\")))\n"
        "\tprint(apply_fn!(inc))\n"
        "\tVARIABLE m: Map OF string TO integer = Map OF string TO integer { \"a\": 3 }\n"
        "\tprint(id_map!(m))\n"
        "\tVARIABLE it: Iterator OF integer = ARRAY 1, 2, 3 END.map(ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x)\n"
        "\tprint(sum_iter!(it))\n"
        "END FUNCTION main\n",
        "7\ntrue\nhi\n1.5\n42\n9\n5\n42\n3\n6\n");
}

static void test_template_invalid_fragments(void) {
    static const char *const KINDS[] = {
        "EXPR", "IDENT", "TY", "LITERAL", "STMT", "PAT",
    };
    size_t i;
    for (i = 0; i < sizeof KINDS / sizeof KINDS[0]; i++) {
        char source[512];
        char needle[128];
        snprintf(source, sizeof source,
                 "PRIVATE TEMPLATE bad(e: %s) RETURNS integer:\n"
                 "\tRETURN 1\n"
                 "END\n"
                 "PRIVATE FUNCTION main() RETURNS void:\n"
                 "\tprint(bad!(1 +))\n"
                 "END FUNCTION main\n",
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
        "PRIVATE MACRO describe(node: AST) RETURNS AST:\n"
        "\tRETURN ast_string(node.kind + \":\" + node.text + \":\" + \"{len(node.children)}\")\n"
        "END\n"
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC FIELD x: integer\n"
        "\tPUBLIC FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(describe!(42))\n"
        "\tprint(describe!(1.5))\n"
        "\tprint(describe!(\"hi\"))\n"
        "\tprint(describe!(TRUE))\n"
        "\tprint(describe!(value))\n"
        "\tprint(describe!(1 + 2))\n"
        "\tprint(describe!(7 DIV 2))\n"
        "\tprint(describe!(-value))\n"
        "\tprint(describe!(NOT ready))\n"
        "\tprint(describe!(compute(1, 2)))\n"
        "\tprint(describe!(xs.sum()))\n"
        "\tprint(describe!(point.x))\n"
        "\tprint(describe!(xs AT 0))\n"
        "\tprint(describe!(ARRAY 1, 2, 3 END))\n"
        "\tprint(describe!((1, \"x\")))\n"
        "\tprint(describe!(0..10))\n"
        "\tprint(describe!(0..=10))\n"
        "\tprint(describe!(CHOOSE 1 WHEN ready OTHERWISE 2))\n"
        "\tprint(describe!(NEW Point(x: 1, y: 2)))\n"
        "\tprint(describe!(compute() OTHERWISE ERROR))\n"
        "\tprint(describe!(AWAIT fetch()))\n"
        "\tprint(describe!(UNSAFE labs(-1)))\n"
        "\tprint(describe!(MATCH value { CASE _ THEN 1 }))\n"
        "END FUNCTION main\n",
        "integer:42:0\n"
        "float:1.5:0\n"
        "string:hi:0\n"
        "boolean:TRUE:0\n"
        "ident:value:0\n"
        "binary:+:2\n"
        "binary:DIV:2\n"
        "unary:-:1\n"
        "unary:NOT:1\n"
        "call::3\n"
        "method:sum:1\n"
        "field:x:1\n"
        "index::2\n"
        "array::3\n"
        "tuple::2\n"
        "range:..:2\n"
        "range:..=:2\n"
        "conditional::3\n"
        "structure:Point:2\n"
        "otherwise:ERROR:1\n"
        "await::1\n"
        "unsafe::1\n"
        "tokens::8\n");
    /* Span and origin: an argument node carries the
       invocation position and origin 0, so a macro can
       point its own diagnostics at the call site. */
    expect_output(
        "PRIVATE MACRO locate(node: AST) RETURNS AST:\n"
        "\tRETURN ast_string(\"{node.line}:{node.col}:{node.origin}\")\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(locate!(1))\n"
        "END FUNCTION main\n",
        "5:16:0\n");
}

/* Every Ast constructor, evaluated: the value each built
   node computes is the assertion, so an emit path that
   drops parentheses, misspells an operator, or loses a
   child changes the printed result. */
static void test_ast_constructors_evaluate(void) {
    expect_output(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC FIELD x: integer\n"
        "\tPUBLIC FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE MACRO build(node: AST) RETURNS AST:\n"
        "\tVARIABLE point: Ast = ast_node(\"structure\", \"Point\", ARRAY\n"
        "\t\tast_node(\"field_init\", \"x\", ARRAY ast_integer(3) END),\n"
        "\t\tast_node(\"field_init\", \"y\", ARRAY ast_integer(4) END) END)\n"
        "\tRETURN ast_binary(\"+\",\n"
        "\t\tast_field(point, \"x\"),\n"
        "\t\tast_field(point, \"y\"))\n"
        "END\n"
        "PRIVATE MACRO ops(node: AST) RETURNS AST:\n"
        "\tRETURN ast_array(ARRAY\n"
        "\t\tast_binary(\"DIV\", ast_integer(7), ast_integer(2)),\n"
        "\t\tast_unary(\"-\", ast_integer(5)),\n"
        "\t\tast_unary(\"~\", ast_integer(5)),\n"
        "\t\tast_index(ast_array(ARRAY ast_integer(10), ast_integer(20) END), ast_integer(1)),\n"
        "\t\tast_node(\"conditional\", EMPTY STRING, ARRAY ast_boolean(TRUE), ast_integer(1), ast_integer(2) END),\n"
        "\t\tast_binary(\"*\", ast_node(\"group\", EMPTY STRING, ARRAY\n"
        "\t\t\tast_binary(\"+\", ast_integer(1), ast_integer(2)) END),\n"
        "\t\t\tast_integer(10)),\n"
        "\t\tast_call(ast_ident(\"len\"), ARRAY\n"
        "\t\t\tast_array(ARRAY ast_integer(1), ast_integer(2), ast_integer(3) END) END) END)\n"
        "END\n"
        "PRIVATE MACRO joined(node: AST) RETURNS AST:\n"
        "\tRETURN ast_join(ast_tokens(ARRAY ast_integer(1) END),\n"
        "\t\tast_tokens(ARRAY ast_token(\"+\"), ast_integer(2) END))\n"
        "END\n"
        "PRIVATE MACRO pair(node: AST) RETURNS AST:\n"
        "\tRETURN ast_node(\"tuple\", EMPTY STRING, ARRAY ast_integer(40), ast_string(\"xy\") END)\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(build!(0))\n"
        "\tVARIABLE values: ARRAY OF integer = ops!(0)\n"
        "\tFOR value: integer IN values:\n"
        "\t\tprint(value)\n"
        "\tEND\n"
        "\tprint(joined!(0))\n"
        "\tVARIABLE p: (integer, string) = pair!(0)\n"
        "\tprint(p.0 + len(p.1))\n"
        "\tprint(5 NOT IN ARRAY 1, 2 END)\n"
        "END FUNCTION main\n",
        "7\n3\n-5\n-6\n20\n1\n30\n3\n3\n42\ntrue\n");
    /* The not-in operator and the boolean spelling through
       constructed nodes, and a string node whose text
       needs escaping in source but is a value here. */
    expect_output(
        "PRIVATE MACRO make(node: AST) RETURNS AST:\n"
        "\tRETURN ast_binary(\"NOT IN\", ast_integer(5),\n"
        "\t\tast_array(ARRAY ast_integer(1), ast_integer(2) END))\n"
        "END\n"
        "PRIVATE MACRO truthy(node: AST) RETURNS AST:\n"
        "\tRETURN ast_node(\"boolean\", \"yes\", ARRAY END)\n"
        "END\n"
        "PRIVATE MACRO text(node: AST) RETURNS AST:\n"
        "\tRETURN ast_string(\"a\\\"b\\\\c\\nd\")\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(make!(0))\n"
        "\tprint(truthy!(0))\n"
        "\tprint(len(text!(0)))\n"
        "END FUNCTION main\n",
        "true\nfalse\n7\n");
}

/* A comptime walk that rewrites operators: + becomes *
   and * becomes +, recursively. The expected values are
   the oracle computed by hand; a walk that misses a
   subtree or rebuilds children in the wrong order
   prints a different number. */
static void test_ast_rewrite_walk(void) {
    expect_output(
        "PRIVATE COMPTIME FUNCTION swap(node: Ast) RETURNS Ast:\n"
        "\tMUTABLE VARIABLE children: ARRAY OF Ast = ARRAY END\n"
        "\tFOR child: Ast IN node.children:\n"
        "\t\tchildren.push(swap(child))\n"
        "\tEND\n"
        "\tIF node.kind EQUAL \"binary\" AND node.text EQUAL \"+\":\n"
        "\t\tRETURN ast_node(\"binary\", \"*\", children)\n"
        "\tEND\n"
        "\tIF node.kind EQUAL \"binary\" AND node.text EQUAL \"*\":\n"
        "\t\tRETURN ast_node(\"binary\", \"+\", children)\n"
        "\tEND\n"
        "\tRETURN ast_node(node.kind, node.text, children)\n"
        "END FUNCTION swap\n"
        "PRIVATE MACRO swapped(node: AST) RETURNS AST:\n"
        "\tRETURN swap(node)\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(swapped!((1 + 2) * (3 + 4)))\n"
        "\tprint(swapped!(2 * 3 + 4 * 5))\n"
        "\tprint(swapped!(-(1 + 2)))\n"
        "END FUNCTION main\n",
        "14\n45\n-2\n");
}

/* quote_type and quote_pattern build nodes for the type
   and pattern positions; ast_block and ast_items compose
   statement and declaration sequences. */
static void test_quote_type_pattern_and_compose(void) {
    expect_output(
        "PRIVATE MACRO integer_list(node: AST) RETURNS AST:\n"
        "\tRETURN quote_type(ARRAY OF integer)\n"
        "END\n"
        "PRIVATE MACRO some_value(node: AST) RETURNS AST:\n"
        "\tRETURN quote_pattern(Some(v))\n"
        "END\n"
        "PRIVATE MACRO two_prints(node: AST) RETURNS AST:\n"
        "\tRETURN ast_block(ARRAY ast_tokens(ARRAY ast_token(\"print\"), ast_token(\"(\"), ast_integer(1), ast_token(\")\"), ast_token(\"\\n\"), ast_token(\"print\"), ast_token(\"(\"), ast_integer(2), ast_token(\")\") END) END)\n"
        "END\n"
        "PRIVATE MACRO two_fns(node: AST) RETURNS AST:\n"
        "\tRETURN ast_items(ARRAY\n"
        "\t\tquote_item:\n"
        "\t\t\tPRIVATE FUNCTION first() RETURNS integer:\n"
        "\t\t\t\tRETURN 10\n"
        "\t\t\tEND FUNCTION first\n"
        "\t\tEND,\n"
        "\t\tquote_item:\n"
        "\t\t\tPRIVATE FUNCTION second() RETURNS integer:\n"
        "\t\t\t\tRETURN 32\n"
        "\t\t\tEND FUNCTION second\n"
        "\t\tEND END)\n"
        "END\n"
        "two_fns!(0)\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE xs: integer_list!(0) = ARRAY 20, 22 END\n"
        "\tprint(xs AT 0 + xs AT 1)\n"
        "\tMATCH Some(9):\n"
        "\t\tCASE some_value!(0):\n"
        "\t\t\tprint(v)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\ttwo_prints!(0)\n"
        "\tprint(first() + second())\n"
        "END FUNCTION main\n",
        "42\n9\n1\n2\n42\n");
}

/* Gensym names are fresh per call: two bindings from one
   expansion and two expansions in one scope coexist, and
   neither captures the call-site name. */
static void test_ast_gensym_freshness(void) {
    expect_output(
        "PRIVATE MACRO declare(node: AST) RETURNS AST:\n"
        "\tVARIABLE a: string = ast_gensym(\"tmp\")\n"
        "\tVARIABLE b: string = ast_gensym(\"tmp\")\n"
        "\tRETURN quote_block:\n"
        "\t\tVARIABLE $(ast_ident(a)): integer = $(node)\n"
        "\t\tVARIABLE $(ast_ident(b)): integer = $(node) + 1\n"
        "\t\tprint($(ast_ident(a)) + $(ast_ident(b)))\n"
        "\tEND\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE tmp: integer = 100\n"
        "\tdeclare!(10)\n"
        "\tdeclare!(20)\n"
        "\tprint(tmp)\n"
        "END FUNCTION main\n",
        "21\n41\n100\n");
}

/* Malformed Ast nodes are diagnostics naming the defect,
   never a crash, a hang, or silently wrong code. */
static void test_ast_malformed_nodes(void) {
    static const struct {
        const char *body;
        const char *needle;
    } cases[] = {
        {"RETURN ast_node(\"binary\", \"+\", ARRAY ast_integer(1) END)",
         "needs 2 children, found 1"},
        {"RETURN ast_node(\"unary\", \"-\", ARRAY END)",
         "needs 1 children, found 0"},
        {"RETURN ast_node(\"call\", EMPTY STRING, ARRAY END)",
         "Ast call needs a callee child"},
        {"RETURN ast_node(\"method\", \"sum\", ARRAY END)",
         "Ast method needs a receiver child"},
        {"RETURN ast_node(\"field\", \"x\", "
         "ARRAY ast_integer(1), ast_integer(2) END)",
         "needs 1 children, found 2"},
        {"RETURN ast_node(\"conditional\", EMPTY STRING, ARRAY ast_boolean(TRUE) END)",
         "needs 3 children, found 1"},
        {"RETURN ast_node(\"integer\", \"12x\", ARRAY END)",
         "invalid integer literal '12x'"},
        {"RETURN ast_node(\"float\", \"1.2.3\", ARRAY END)",
         "invalid float literal '1.2.3'"},
        {"RETURN ast_binary(\"+++\", ast_integer(1), ast_integer(2))",
         "invalid operator '+++'"},
        {"RETURN ast_unary(\"++\", ast_integer(1))",
         "invalid unary operator '++'"},
        {"RETURN ast_token(\"1 2\")",
         "is not one token"},
        {"RETURN ast_token(\"`\")",
         "is not one token"},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        char source[1024];
        snprintf(source, sizeof source,
                 "PRIVATE MACRO bad(node: AST) RETURNS AST:\n"
                 "\t%s\n"
                 "END\n"
                 "PRIVATE FUNCTION main() RETURNS void:\n"
                 "\tprint(bad!(1))\n"
                 "END FUNCTION main\n",
                 cases[i].body);
        expect_error(source, cases[i].needle);
    }
    /* An overlong integer literal and a node nested past
       the depth bound are refused by name. */
    expect_error(
        "PRIVATE MACRO bad(node: AST) RETURNS AST:\n"
        "\tRETURN ast_node(\"integer\", \"11111111111111111111111111111111111111111111111111111111111111111111111111111111\", ARRAY END)\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(bad!(1))\n"
        "END FUNCTION main\n",
        "integer literal in Ast is too long");
    expect_error(
        "PRIVATE MACRO deep(node: AST) RETURNS AST:\n"
        "\tMUTABLE VARIABLE current: Ast = ast_integer(1)\n"
        "\tMUTABLE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 600:\n"
        "\t\tBIND ast_unary(\"-\", current) TO current\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tRETURN current\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(deep!(1))\n"
        "END FUNCTION main\n",
        "too large or too deep");
    /* A macro body that fails at runtime reports the
       failure at the invocation, naming the macro. */
    expect_error(
        "PRIVATE MACRO boom(node: AST) RETURNS AST:\n"
        "\tVARIABLE xs: ARRAY OF integer = ARRAY 1 END\n"
        "\tRETURN ast_integer(xs AT 5)\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(boom!(1))\n"
        "END FUNCTION main\n",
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
