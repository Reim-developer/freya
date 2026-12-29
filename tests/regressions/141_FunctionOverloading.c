#include "unity.h"
#include "../test_util.h"

/* Regression: explicit function overloading. A set declares
   at least two marked members in one module with one
   visibility and distinct parameter types; resolution is by
   exact argument types with dynamic coercion as the only
   implicit conversion, an exact member beating a coercion
   and two coercions ambiguous. Named arguments, method and
   static sets, async and generator members, deferred
   arguments (None, an empty array), and function values
   selected by an expected Function type all resolve to the
   one member. Every excluded form and set rule is a plain
   diagnostic. On the previous surface every program here
   is a parse error, so this test fails there. */

void test_regression_141_function_overloading(void) {
    RunResult vm;
    RunResult jit;
    const char *program =
        "FROM std::asynchronous IMPORT block_on_task\n"
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(SELF: SELF) RETURNS string\n"
        "END TRAIT Show\n"
        "PRIVATE STRUCTURE Vec:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE Vec\n"
        "IMPLEMENT Show FOR Vec:\n"
        "\tPUBLIC FUNCTION show(SELF: Vec) RETURNS string:\n"
        "\t\tRETURN \"vec\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT Vec\n"
        "PRIVATE OVERLOAD FUNCTION render(value: integer) RETURNS string:\n"
        "\tRETURN \"integer\"\n"
        "END FUNCTION render\n"
        "PRIVATE OVERLOAD FUNCTION render(value: string) RETURNS string:\n"
        "\tRETURN \"string\"\n"
        "END FUNCTION render\n"
        "PRIVATE OVERLOAD FUNCTION describe(value: Vec) RETURNS string:\n"
        "\tRETURN \"concrete\"\n"
        "END FUNCTION describe\n"
        "PRIVATE OVERLOAD FUNCTION describe(value: DYNAMIC Show) RETURNS string:\n"
        "\tRETURN \"dynamic\"\n"
        "END FUNCTION describe\n"
        "PRIVATE OVERLOAD FUNCTION pick(value: Maybe OF integer) RETURNS string:\n"
        "\tRETURN \"option\"\n"
        "END FUNCTION pick\n"
        "PRIVATE OVERLOAD FUNCTION pick(value: ARRAY OF integer) RETURNS string:\n"
        "\tRETURN \"array\"\n"
        "END FUNCTION pick\n"
        "PRIVATE CLASS Counter:\n"
        "\tPRIVATE FIELD n: integer\n"
        "\tPUBLIC CONSTRUCTOR(n: integer):\n"
        "\t\tBIND n TO SELF.n\n"
        "\tEND CONSTRUCTOR\n"
        "\tPUBLIC OVERLOAD FUNCTION add(SELF: SELF, value: integer) RETURNS integer:\n"
        "\t\tRETURN SELF.n + value\n"
        "\tEND FUNCTION add\n"
        "\tPUBLIC OVERLOAD FUNCTION add(SELF: SELF, value: string) RETURNS integer:\n"
        "\t\tRETURN SELF.n + len(value)\n"
        "\tEND FUNCTION add\n"
        "\tPUBLIC STATIC OVERLOAD FUNCTION make(value: integer) RETURNS integer:\n"
        "\t\tRETURN value\n"
        "\tEND FUNCTION make\n"
        "\tPUBLIC STATIC OVERLOAD FUNCTION make(value: string) RETURNS integer:\n"
        "\t\tRETURN len(value)\n"
        "\tEND FUNCTION make\n"
        "END CLASS Counter\n"
        "PRIVATE OVERLOAD ASYNCHRONOUS FUNCTION fetch(value: integer) RETURNS Future OF integer:\n"
        "\tRETURN value\n"
        "END FUNCTION fetch\n"
        "PRIVATE OVERLOAD ASYNCHRONOUS FUNCTION fetch(value: string) RETURNS Future OF integer:\n"
        "\tRETURN len(value)\n"
        "END FUNCTION fetch\n"
        "PRIVATE OVERLOAD GENERATOR FUNCTION seq(value: integer) RETURNS Iterator OF integer:\n"
        "\tYIELD value\n"
        "END FUNCTION seq\n"
        "PRIVATE OVERLOAD GENERATOR FUNCTION seq(value: string) RETURNS Iterator OF integer:\n"
        "\tYIELD len(value)\n"
        "END FUNCTION seq\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(render(1))\n"
        "\tprint(render(value: \"x\"))\n"
        "\tVARIABLE v: Vec = NEW Vec(x: 1)\n"
        "\tprint(describe(v))\n"
        "\tVARIABLE d: DYNAMIC Show = v\n"
        "\tprint(describe(d))\n"
        "\tprint(pick(None))\n"
        "\tprint(pick(ARRAY END))\n"
        "\tVARIABLE c: Counter = NEW Counter(10)\n"
        "\tprint(c.add(5))\n"
        "\tprint(c.add(value: \"abc\"))\n"
        "\tprint(Counter::make(7))\n"
        "\tprint(Counter::make(\"abcd\"))\n"
        "\tprint(block_on_task(fetch(3)))\n"
        "\tprint(block_on_task(fetch(\"abcd\")))\n"
        "\tprint(seq(5).sum())\n"
        "\tprint(seq(\"abc\").sum())\n"
        "\tVARIABLE f: Function(integer) RETURNS string = render\n"
        "\tprint(f(2))\n"
        "\tVARIABLE g: Function(string) RETURNS string = render\n"
        "\tprint(g(\"y\"))\n"
        "\tMUTABLE VARIABLE total: integer = 0\n"
        "\tMUTABLE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 200:\n"
        "\t\tBIND total + len(render(i)) TO total\n"
        "\t\tBIND total + len(render(\"s\")) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n";
    vm = run_source_options(program, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status, vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING("integer\nstring\nconcrete\ndynamic\noption\narray\n15\n13\n7\n4\n3\n4\n5\n3\ninteger\nstring\n2600\n", vm.output);
    jit = run_source_options(program, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    expect_error(
        "PRIVATE OVERLOAD FUNCTION f(x: integer) RETURNS integer:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(f(1))\n"
        "END FUNCTION main\n",
        "has no partner");
    expect_error(
        "PRIVATE OVERLOAD FUNCTION f(x: integer) RETURNS integer:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n"
        "PRIVATE OVERLOAD FUNCTION f(y: integer) RETURNS string:\n"
        "\tRETURN \"s\"\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(f(1))\n"
        "END FUNCTION main\n",
        "duplicates the parameter types");
    expect_error(
        "PRIVATE FUNCTION f(x: integer) RETURNS integer:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n"
        "PRIVATE OVERLOAD FUNCTION f(x: string) RETURNS integer:\n"
        "\tRETURN len(x)\n"
        "END FUNCTION f\n"
        "PRIVATE OVERLOAD FUNCTION f(x: boolean) RETURNS integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(f(1))\n"
        "END FUNCTION main\n",
        "every member of an overload set must carry");
    expect_error(
        "PRIVATE OVERLOAD FUNCTION f(x: integer) RETURNS integer:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n"
        "PUBLIC OVERLOAD FUNCTION f(x: string) RETURNS integer:\n"
        "\tRETURN len(x)\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(f(1))\n"
        "END FUNCTION main\n",
        "same visibility");
    /* A generic member beside a non-generic member: the
       call without type arguments selects the non-generic
       member, the call with type arguments the generic. */
    expect_output(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION f(x: T) WHERE T: typing::AnyType RETURNS integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION f\n"
        "PRIVATE OVERLOAD FUNCTION f(x: string) RETURNS integer:\n"
        "\tRETURN len(x)\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(f(\"abc\"))\n"
        "\tprint(f OF string(\"abc\"))\n"
        "\tprint(f OF integer(7))\n"
        "END FUNCTION main\n",
        "3\n1\n1\n");
    expect_error(
        "PRIVATE OVERLOAD FUNCTION f(x: integer = 1) RETURNS integer:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n"
        "PRIVATE OVERLOAD FUNCTION f(x: string) RETURNS integer:\n"
        "\tRETURN len(x)\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(f(1))\n"
        "END FUNCTION main\n",
        "cannot declare a default value");
    expect_error(
        "PRIVATE OVERLOAD FUNCTION f(x: integer...) RETURNS integer:\n"
        "\tRETURN len(x)\n"
        "END FUNCTION f\n"
        "PRIVATE OVERLOAD FUNCTION f(x: string) RETURNS integer:\n"
        "\tRETURN len(x)\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(f(1))\n"
        "END FUNCTION main\n",
        "cannot declare variadic parameter");
    expect_error(
        "PRIVATE CLASS C:\n"
        "\tPRIVATE FIELD n: integer\n"
        "\tPUBLIC OVERLOAD CONSTRUCTOR(n: integer):\n"
        "\t\tBIND n TO SELF.n\n"
        "\tEND CONSTRUCTOR\n"
        "\tPUBLIC OVERLOAD CONSTRUCTOR(s: string):\n"
        "\t\tBIND len(s) TO SELF.n\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS C\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "cannot carry the 'OVERLOAD' marker");
    expect_error(
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC OVERLOAD FUNCTION show(SELF: SELF, x: integer) RETURNS string\n"
        "\tPUBLIC OVERLOAD FUNCTION show(SELF: SELF, x: string) RETURNS string\n"
        "END TRAIT Show\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "trait method 'show' cannot be overloaded");
    expect_error(
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(SELF: SELF) RETURNS string\n"
        "END TRAIT Show\n"
        "PRIVATE STRUCTURE S:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE S\n"
        "IMPLEMENT Show FOR S:\n"
        "\tPUBLIC OVERLOAD FUNCTION show(SELF: S) RETURNS string:\n"
        "\t\tRETURN \"s\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT S\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "implements a trait and cannot be overloaded");
    expect_error(
        "PRIVATE OVERLOAD UNSAFE FOREIGN FUNCTION labs(x: integer) RETURNS integer FROM LIBRARY \"c\" SYMBOL \"labs\"\n"
        "PRIVATE OVERLOAD FUNCTION labs(x: string) RETURNS integer:\n"
        "\tRETURN len(x)\n"
        "END FUNCTION labs\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(labs(\"a\"))\n"
        "END FUNCTION main\n",
        "unsafe foreign function 'labs' cannot be overloaded");
    expect_error(
        "PRIVATE OVERLOAD NATIVE FUNCTION host_fn(x: integer) RETURNS integer\n"
        "PRIVATE OVERLOAD FUNCTION host_fn(x: string) RETURNS integer:\n"
        "\tRETURN len(x)\n"
        "END FUNCTION host_fn\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(host_fn(\"a\"))\n"
        "END FUNCTION main\n",
        "native function 'host_fn' cannot be overloaded");
    expect_error(
        "PRIVATE OVERLOAD FUNCTION f(x: integer) RETURNS integer:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n"
        "PRIVATE OVERLOAD FUNCTION f(x: string) RETURNS integer:\n"
        "\tRETURN len(x)\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(f(1.5))\n"
        "END FUNCTION main\n",
        "no overload of 'f' matches");
    expect_error(
        "PRIVATE TRAIT A:\n"
        "\tPUBLIC FUNCTION a(SELF: SELF) RETURNS string\n"
        "END TRAIT A\n"
        "PRIVATE TRAIT B:\n"
        "\tPUBLIC FUNCTION b(SELF: SELF) RETURNS string\n"
        "END TRAIT B\n"
        "PRIVATE STRUCTURE S:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE S\n"
        "IMPLEMENT A FOR S:\n"
        "\tPUBLIC FUNCTION a(SELF: S) RETURNS string:\n"
        "\t\tRETURN \"a\"\n"
        "\tEND FUNCTION a\n"
        "END IMPLEMENT S\n"
        "IMPLEMENT B FOR S:\n"
        "\tPUBLIC FUNCTION b(SELF: S) RETURNS string:\n"
        "\t\tRETURN \"b\"\n"
        "\tEND FUNCTION b\n"
        "END IMPLEMENT S\n"
        "PRIVATE OVERLOAD FUNCTION f(x: DYNAMIC A) RETURNS string:\n"
        "\tRETURN \"A\"\n"
        "END FUNCTION f\n"
        "PRIVATE OVERLOAD FUNCTION f(x: DYNAMIC B) RETURNS string:\n"
        "\tRETURN \"B\"\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE s: S = NEW S(x: 1)\n"
        "\tprint(f(s))\n"
        "END FUNCTION main\n",
        "more than one overload applies: f(x: DYNAMIC A)");
    expect_error(
        "PRIVATE OVERLOAD FUNCTION f(x: integer) RETURNS integer:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n"
        "PRIVATE OVERLOAD FUNCTION f(x: string) RETURNS integer:\n"
        "\tRETURN len(x)\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE g: Function(boolean) RETURNS integer = f\n"
        "\tprint(g(TRUE))\n"
        "END FUNCTION main\n",
        "no overload of 'f' has type");
    expect_error(
        "PRIVATE STRUCTURE S:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE S\n"
        "IMPLEMENT S:\n"
        "\tPUBLIC OVERLOAD FUNCTION get(SELF: S, key: integer) RETURNS integer:\n"
        "\t\tRETURN key\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT S\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE s: S = NEW S(x: 1)\n"
        "\tprint(s.get(1))\n"
        "END FUNCTION main\n",
        "has no partner");
    /* An overload set on a generic class: the receiver
       pattern matches the concrete receiver. */
    expect_output(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC CLASS Box WHERE T: typing::AnyType:\n"
        "\tPRIVATE FIELD value: T\n"
        "\tPUBLIC CONSTRUCTOR(value: T)\n"
        "\tPUBLIC OVERLOAD FUNCTION get(SELF: SELF, key: integer) RETURNS integer:\n"
        "\t\tRETURN key\n"
        "\tEND FUNCTION get\n"
        "\tPUBLIC OVERLOAD FUNCTION get(SELF: SELF, key: string) RETURNS integer:\n"
        "\t\tRETURN len(key)\n"
        "\tEND FUNCTION get\n"
        "END CLASS Box\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE b: Box OF integer = NEW Box OF integer(7)\n"
        "\tprint(b.get(1))\n"
        "\tprint(b.get(\"abc\"))\n"
        "END FUNCTION main\n",
        "1\n3\n");
    expect_error(
        "PRIVATE OVERLOAD FUNCTION main(x: integer) RETURNS void:\n"
        "\tprint(x)\n"
        "END FUNCTION main\n"
        "PRIVATE OVERLOAD FUNCTION main(x: string) RETURNS void:\n"
        "\tprint(x)\n"
        "END FUNCTION main\n",
        "main cannot be overloaded");
}
