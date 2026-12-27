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
        "private trait Show:\n"
        "\tpublic function show(self: Self) returns string\n"
        "end\n"
        "private structure Vec:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "implement Show for Vec:\n"
        "\tpublic function show(self: Vec) returns string:\n"
        "\t\treturn \"vec\"\n"
        "\tend\n"
        "end\n"
        "private overload function render(value: integer) returns string:\n"
        "\treturn \"integer\"\n"
        "end\n"
        "private overload function render(value: string) returns string:\n"
        "\treturn \"string\"\n"
        "end\n"
        "private overload function describe(value: Vec) returns string:\n"
        "\treturn \"concrete\"\n"
        "end\n"
        "private overload function describe(value: dynamic Show) returns string:\n"
        "\treturn \"dynamic\"\n"
        "end\n"
        "private overload function pick(value: Option<integer>) returns string:\n"
        "\treturn \"option\"\n"
        "end\n"
        "private overload function pick(value: integer[]) returns string:\n"
        "\treturn \"array\"\n"
        "end\n"
        "private class Counter:\n"
        "\tprivate field n: integer\n"
        "\tpublic constructor(n: integer):\n"
        "\t\tself.n = n\n"
        "\tend\n"
        "\tpublic overload function add(self: Self, value: integer) returns integer:\n"
        "\t\treturn self.n + value\n"
        "\tend\n"
        "\tpublic overload function add(self: Self, value: string) returns integer:\n"
        "\t\treturn self.n + len(value)\n"
        "\tend\n"
        "\tpublic static overload function make(value: integer) returns integer:\n"
        "\t\treturn value\n"
        "\tend\n"
        "\tpublic static overload function make(value: string) returns integer:\n"
        "\t\treturn len(value)\n"
        "\tend\n"
        "end\n"
        "private overload asynchronous function fetch(value: integer) returns Future<integer>:\n"
        "\treturn value\n"
        "end\n"
        "private overload asynchronous function fetch(value: string) returns Future<integer>:\n"
        "\treturn len(value)\n"
        "end\n"
        "private overload generator function seq(value: integer) returns Iterator<integer>:\n"
        "\tyield value\n"
        "end\n"
        "private overload generator function seq(value: string) returns Iterator<integer>:\n"
        "\tyield len(value)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(render(1))\n"
        "\tprint(render(value: \"x\"))\n"
        "\tvariable v: Vec = new Vec(x: 1)\n"
        "\tprint(describe(v))\n"
        "\tvariable d: dynamic Show = v\n"
        "\tprint(describe(d))\n"
        "\tprint(pick(None))\n"
        "\tprint(pick([]))\n"
        "\tvariable c: Counter = new Counter(10)\n"
        "\tprint(c.add(5))\n"
        "\tprint(c.add(value: \"abc\"))\n"
        "\tprint(Counter::make(7))\n"
        "\tprint(Counter::make(\"abcd\"))\n"
        "\tprint(block_on(fetch(3)))\n"
        "\tprint(block_on(fetch(\"abcd\")))\n"
        "\tprint(seq(5).sum())\n"
        "\tprint(seq(\"abc\").sum())\n"
        "\tvariable f: Function(integer) returns string = render\n"
        "\tprint(f(2))\n"
        "\tvariable g: Function(string) returns string = render\n"
        "\tprint(g(\"y\"))\n"
        "\tmutable variable total: integer = 0\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < 200:\n"
        "\t\ttotal += len(render(i))\n"
        "\t\ttotal += len(render(\"s\"))\n"
        "\t\ti += 1\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n";
    vm = run_source_options(program, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status, vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING("integer\nstring\nconcrete\ndynamic\noption\narray\n15\n13\n7\n4\n3\n4\n5\n3\ninteger\nstring\n2600\n", vm.output);
    jit = run_source_options(program, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    expect_error(
        "private overload function f(x: integer) returns integer:\n"
        "\treturn x\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(1))\n"
        "end\n",
        "has no partner");
    expect_error(
        "private overload function f(x: integer) returns integer:\n"
        "\treturn x\n"
        "end\n"
        "private overload function f(y: integer) returns string:\n"
        "\treturn \"s\"\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(1))\n"
        "end\n",
        "duplicates the parameter types");
    expect_error(
        "private function f(x: integer) returns integer:\n"
        "\treturn x\n"
        "end\n"
        "private overload function f(x: string) returns integer:\n"
        "\treturn len(x)\n"
        "end\n"
        "private overload function f(x: boolean) returns integer:\n"
        "\treturn 1\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(1))\n"
        "end\n",
        "every member of an overload set must carry");
    expect_error(
        "private overload function f(x: integer) returns integer:\n"
        "\treturn x\n"
        "end\n"
        "public overload function f(x: string) returns integer:\n"
        "\treturn len(x)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(1))\n"
        "end\n",
        "same visibility");
    expect_error(
        "import std::typing from std as typing\n" "private generic overload function f(x: T) where T: typing::AnyType returns integer:\n"
        "\treturn 1\n"
        "end\n"
        "private overload function f(x: string) returns integer:\n"
        "\treturn len(x)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(\"a\"))\n"
        "end\n",
        "cannot be overloaded");
    expect_error(
        "private overload function f(x: integer = 1) returns integer:\n"
        "\treturn x\n"
        "end\n"
        "private overload function f(x: string) returns integer:\n"
        "\treturn len(x)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(1))\n"
        "end\n",
        "cannot declare a default value");
    expect_error(
        "private overload function f(x: integer...) returns integer:\n"
        "\treturn len(x)\n"
        "end\n"
        "private overload function f(x: string) returns integer:\n"
        "\treturn len(x)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(1))\n"
        "end\n",
        "cannot declare variadic parameter");
    expect_error(
        "private class C:\n"
        "\tprivate field n: integer\n"
        "\tpublic overload constructor(n: integer):\n"
        "\t\tself.n = n\n"
        "\tend\n"
        "\tpublic overload constructor(s: string):\n"
        "\t\tself.n = len(s)\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "cannot carry the 'overload' marker");
    expect_error(
        "private trait Show:\n"
        "\tpublic overload function show(self: Self, x: integer) returns string\n"
        "\tpublic overload function show(self: Self, x: string) returns string\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "trait method 'show' cannot be overloaded");
    expect_error(
        "private trait Show:\n"
        "\tpublic function show(self: Self) returns string\n"
        "end\n"
        "private structure S:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "implement Show for S:\n"
        "\tpublic overload function show(self: S) returns string:\n"
        "\t\treturn \"s\"\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "implements a trait and cannot be overloaded");
    expect_error(
        "private overload unsafe foreign function labs(x: integer) returns integer from library \"c\" symbol \"labs\"\n"
        "private overload function labs(x: string) returns integer:\n"
        "\treturn len(x)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(labs(\"a\"))\n"
        "end\n",
        "unsafe foreign function 'labs' cannot be overloaded");
    expect_error(
        "private overload native function host_fn(x: integer) returns integer\n"
        "private overload function host_fn(x: string) returns integer:\n"
        "\treturn len(x)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(host_fn(\"a\"))\n"
        "end\n",
        "native function 'host_fn' cannot be overloaded");
    expect_error(
        "private overload function f(x: integer) returns integer:\n"
        "\treturn x\n"
        "end\n"
        "private overload function f(x: string) returns integer:\n"
        "\treturn len(x)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(1.5))\n"
        "end\n",
        "no overload of 'f' matches");
    expect_error(
        "private trait A:\n"
        "\tpublic function a(self: Self) returns string\n"
        "end\n"
        "private trait B:\n"
        "\tpublic function b(self: Self) returns string\n"
        "end\n"
        "private structure S:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "implement A for S:\n"
        "\tpublic function a(self: S) returns string:\n"
        "\t\treturn \"a\"\n"
        "\tend\n"
        "end\n"
        "implement B for S:\n"
        "\tpublic function b(self: S) returns string:\n"
        "\t\treturn \"b\"\n"
        "\tend\n"
        "end\n"
        "private overload function f(x: dynamic A) returns string:\n"
        "\treturn \"A\"\n"
        "end\n"
        "private overload function f(x: dynamic B) returns string:\n"
        "\treturn \"B\"\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable s: S = new S(x: 1)\n"
        "\tprint(f(s))\n"
        "end\n",
        "more than one overload applies: f(x: dynamic A)");
    expect_error(
        "private overload function f(x: integer) returns integer:\n"
        "\treturn x\n"
        "end\n"
        "private overload function f(x: string) returns integer:\n"
        "\treturn len(x)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable g: Function(boolean) returns integer = f\n"
        "\tprint(g(true))\n"
        "end\n",
        "no overload of 'f' has type");
    expect_error(
        "private structure S:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "implement S:\n"
        "\tpublic overload function get(self: S, key: integer) returns integer:\n"
        "\t\treturn key\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable s: S = new S(x: 1)\n"
        "\tprint(s.get(1))\n"
        "end\n",
        "has no partner");
    expect_error(
        "import std::typing from std as typing\n" "private generic class Box where T: typing::AnyType:\n"
        "\tprivate field value: T\n"
        "\tpublic constructor(value: T)\n"
        "\tpublic overload function get(self: Self, key: integer) returns integer:\n"
        "\t\treturn key\n"
        "\tend\n"
        "\tpublic overload function get(self: Self, key: string) returns integer:\n"
        "\t\treturn len(key)\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable b: Box<integer> = new Box<integer>(7)\n"
        "\tprint(b.get(1))\n"
        "end\n",
        "cannot be overloaded");
    expect_error(
        "private overload function main(x: integer) returns void:\n"
        "\tprint(x)\n"
        "end\n"
        "private overload function main(x: string) returns void:\n"
        "\tprint(x)\n"
        "end\n",
        "main cannot be overloaded");
}
