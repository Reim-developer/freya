#include "unity.h"
#include "../test_util.h"

/* Regression: explicit function overloading. A set declares
   at least two marked members in one module with one
   visibility and distinct parameter types; resolution is by
   exact argument types with dyn coercion as the only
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
        "\tpublic function show(self: Self) -> string\n"
        "end\n"
        "private struct Vec:\n"
        "\tpublic x: int\n"
        "end\n"
        "impl Show for Vec:\n"
        "\tpublic function show(self: Vec) -> string:\n"
        "\t\treturn \"vec\"\n"
        "\tend\n"
        "end\n"
        "private overload function render(value: int) -> string:\n"
        "\treturn \"int\"\n"
        "end\n"
        "private overload function render(value: string) -> string:\n"
        "\treturn \"string\"\n"
        "end\n"
        "private overload function describe(value: Vec) -> string:\n"
        "\treturn \"concrete\"\n"
        "end\n"
        "private overload function describe(value: dyn Show) -> string:\n"
        "\treturn \"dyn\"\n"
        "end\n"
        "private overload function pick(value: Option<int>) -> string:\n"
        "\treturn \"option\"\n"
        "end\n"
        "private overload function pick(value: int[]) -> string:\n"
        "\treturn \"array\"\n"
        "end\n"
        "private class Counter:\n"
        "\tprivate n: int\n"
        "\tpublic constructor(n: int):\n"
        "\t\tself.n = n\n"
        "\tend\n"
        "\tpublic overload function add(self: Self, value: int) -> int:\n"
        "\t\treturn self.n + value\n"
        "\tend\n"
        "\tpublic overload function add(self: Self, value: string) -> int:\n"
        "\t\treturn self.n + len(value)\n"
        "\tend\n"
        "\tpublic static overload function make(value: int) -> int:\n"
        "\t\treturn value\n"
        "\tend\n"
        "\tpublic static overload function make(value: string) -> int:\n"
        "\t\treturn len(value)\n"
        "\tend\n"
        "end\n"
        "private overload async function fetch(value: int) -> Future<int>:\n"
        "\treturn value\n"
        "end\n"
        "private overload async function fetch(value: string) -> Future<int>:\n"
        "\treturn len(value)\n"
        "end\n"
        "private overload generator function seq(value: int) -> Iterator<int>:\n"
        "\tyield value\n"
        "end\n"
        "private overload generator function seq(value: string) -> Iterator<int>:\n"
        "\tyield len(value)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(render(1))\n"
        "\tprint(render(value: \"x\"))\n"
        "\tvar v: Vec = Vec { x: 1 }\n"
        "\tprint(describe(v))\n"
        "\tvar d: dyn Show = v\n"
        "\tprint(describe(d))\n"
        "\tprint(pick(None))\n"
        "\tprint(pick([]))\n"
        "\tvar c: Counter = new Counter(10)\n"
        "\tprint(c.add(5))\n"
        "\tprint(c.add(value: \"abc\"))\n"
        "\tprint(Counter::make(7))\n"
        "\tprint(Counter::make(\"abcd\"))\n"
        "\tprint(block_on(fetch(3)))\n"
        "\tprint(block_on(fetch(\"abcd\")))\n"
        "\tprint(seq(5).sum())\n"
        "\tprint(seq(\"abc\").sum())\n"
        "\tvar f: Function(int) -> string = render\n"
        "\tprint(f(2))\n"
        "\tvar g: Function(string) -> string = render\n"
        "\tprint(g(\"y\"))\n"
        "\tmutable var total: int = 0\n"
        "\tmutable var i: int = 0\n"
        "\twhile i < 200:\n"
        "\t\ttotal += len(render(i))\n"
        "\t\ttotal += len(render(\"s\"))\n"
        "\t\ti += 1\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n";
    vm = run_source_options(program, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status, vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING("int\nstring\nconcrete\ndyn\noption\narray\n15\n13\n7\n4\n3\n4\n5\n3\nint\nstring\n1800\n", vm.output);
    jit = run_source_options(program, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    expect_error(
        "private overload function f(x: int) -> int:\n"
        "\treturn x\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(f(1))\n"
        "end\n",
        "has no partner");
    expect_error(
        "private overload function f(x: int) -> int:\n"
        "\treturn x\n"
        "end\n"
        "private overload function f(y: int) -> string:\n"
        "\treturn \"s\"\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(f(1))\n"
        "end\n",
        "duplicates the parameter types");
    expect_error(
        "private function f(x: int) -> int:\n"
        "\treturn x\n"
        "end\n"
        "private overload function f(x: string) -> int:\n"
        "\treturn len(x)\n"
        "end\n"
        "private overload function f(x: bool) -> int:\n"
        "\treturn 1\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(f(1))\n"
        "end\n",
        "every member of an overload set must carry");
    expect_error(
        "private overload function f(x: int) -> int:\n"
        "\treturn x\n"
        "end\n"
        "public overload function f(x: string) -> int:\n"
        "\treturn len(x)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(f(1))\n"
        "end\n",
        "same visibility");
    expect_error(
        "private overload function f<T>(x: T) -> int:\n"
        "\treturn 1\n"
        "end\n"
        "private overload function f(x: string) -> int:\n"
        "\treturn len(x)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(f(\"a\"))\n"
        "end\n",
        "cannot be overloaded");
    expect_error(
        "private overload function f(x: int = 1) -> int:\n"
        "\treturn x\n"
        "end\n"
        "private overload function f(x: string) -> int:\n"
        "\treturn len(x)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(f(1))\n"
        "end\n",
        "cannot declare a default value");
    expect_error(
        "private overload function f(x: int...) -> int:\n"
        "\treturn len(x)\n"
        "end\n"
        "private overload function f(x: string) -> int:\n"
        "\treturn len(x)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(f(1))\n"
        "end\n",
        "cannot declare variadic parameter");
    expect_error(
        "private class C:\n"
        "\tprivate n: int\n"
        "\tpublic overload constructor(n: int):\n"
        "\t\tself.n = n\n"
        "\tend\n"
        "\tpublic overload constructor(s: string):\n"
        "\t\tself.n = len(s)\n"
        "\tend\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "cannot carry the 'overload' marker");
    expect_error(
        "private trait Show:\n"
        "\tpublic overload function show(self: Self, x: int) -> string\n"
        "\tpublic overload function show(self: Self, x: string) -> string\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "trait method 'show' cannot be overloaded");
    expect_error(
        "private trait Show:\n"
        "\tpublic function show(self: Self) -> string\n"
        "end\n"
        "private struct S:\n"
        "\tpublic x: int\n"
        "end\n"
        "impl Show for S:\n"
        "\tpublic overload function show(self: S) -> string:\n"
        "\t\treturn \"s\"\n"
        "\tend\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "implements a trait and cannot be overloaded");
    expect_error(
        "private overload unsafe extern function labs(x: int) -> int from \"c\" symbol \"labs\"\n"
        "private overload function labs(x: string) -> int:\n"
        "\treturn len(x)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(labs(\"a\"))\n"
        "end\n",
        "unsafe extern function 'labs' cannot be overloaded");
    expect_error(
        "private overload host function host_fn(x: int) -> int\n"
        "private overload function host_fn(x: string) -> int:\n"
        "\treturn len(x)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(host_fn(\"a\"))\n"
        "end\n",
        "host function 'host_fn' cannot be overloaded");
    expect_error(
        "private overload function f(x: int) -> int:\n"
        "\treturn x\n"
        "end\n"
        "private overload function f(x: string) -> int:\n"
        "\treturn len(x)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(f(1.5))\n"
        "end\n",
        "no overload of 'f' matches");
    expect_error(
        "private trait A:\n"
        "\tpublic function a(self: Self) -> string\n"
        "end\n"
        "private trait B:\n"
        "\tpublic function b(self: Self) -> string\n"
        "end\n"
        "private struct S:\n"
        "\tpublic x: int\n"
        "end\n"
        "impl A for S:\n"
        "\tpublic function a(self: S) -> string:\n"
        "\t\treturn \"a\"\n"
        "\tend\n"
        "end\n"
        "impl B for S:\n"
        "\tpublic function b(self: S) -> string:\n"
        "\t\treturn \"b\"\n"
        "\tend\n"
        "end\n"
        "private overload function f(x: dyn A) -> string:\n"
        "\treturn \"A\"\n"
        "end\n"
        "private overload function f(x: dyn B) -> string:\n"
        "\treturn \"B\"\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar s: S = S { x: 1 }\n"
        "\tprint(f(s))\n"
        "end\n",
        "more than one overload applies: f(x: dyn A)");
    expect_error(
        "private overload function f(x: int) -> int:\n"
        "\treturn x\n"
        "end\n"
        "private overload function f(x: string) -> int:\n"
        "\treturn len(x)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar g: Function(bool) -> int = f\n"
        "\tprint(g(true))\n"
        "end\n",
        "no overload of 'f' has type");
    expect_error(
        "private struct S:\n"
        "\tpublic x: int\n"
        "end\n"
        "impl S:\n"
        "\tpublic overload function get(self: S, key: int) -> int:\n"
        "\t\treturn key\n"
        "\tend\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar s: S = S { x: 1 }\n"
        "\tprint(s.get(1))\n"
        "end\n",
        "has no partner");
    expect_error(
        "private class Box<T>:\n"
        "\tprivate value: T\n"
        "\tpublic constructor(value: T)\n"
        "\tpublic overload function get(self: Self, key: int) -> int:\n"
        "\t\treturn key\n"
        "\tend\n"
        "\tpublic overload function get(self: Self, key: string) -> int:\n"
        "\t\treturn len(key)\n"
        "\tend\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar b: Box<int> = new Box<int>(7)\n"
        "\tprint(b.get(1))\n"
        "end\n",
        "cannot be overloaded");
    expect_error(
        "private overload function main(x: int) -> void:\n"
        "\tprint(x)\n"
        "end\n"
        "private overload function main(x: string) -> void:\n"
        "\tprint(x)\n"
        "end\n",
        "main cannot be overloaded");
}
