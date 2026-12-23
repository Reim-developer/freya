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

static const char *VEC =
    "trait Show:\n"
    "\tfunction show(self: Self) -> string\n"
    "\tfunction label(self: Self) -> string:\n"
    "\t\treturn \"[\" + self.show() + \"]\"\n"
    "\tend\n"
    "end\n"
    "struct Vec:\n"
    "\tx: int\n"
    "\ty: int\n"
    "end\n"
    "impl Show for Vec:\n"
    "\tfunction show(self: Vec) -> string:\n"
    "\t\treturn \"vec\"\n"
    "\tend\n"
    "end\n"
    "impl Add for Vec:\n"
    "\tfunction add(self: Vec, other: Vec) -> Vec:\n"
    "\t\treturn Vec { x: self.x + other.x, y: self.y + other.y }\n"
    "\tend\n"
    "end\n"
    "impl Sub for Vec:\n"
    "\tfunction sub(self: Vec, other: Vec) -> Vec:\n"
    "\t\treturn Vec { x: self.x - other.x, y: self.y - other.y }\n"
    "\tend\n"
    "end\n"
    "impl Neg for Vec:\n"
    "\tfunction neg(self: Vec) -> Vec:\n"
    "\t\treturn Vec { x: -self.x, y: -self.y }\n"
    "\tend\n"
    "end\n"
    "impl Eq for Vec:\n"
    "\tfunction eq(self: Vec, other: Vec) -> bool:\n"
    "\t\treturn self.x == other.x and self.y == other.y\n"
    "\tend\n"
    "end\n"
    "impl Ord for Vec:\n"
    "\tfunction cmp(self: Vec, other: Vec) -> int:\n"
    "\t\tif self.x != other.x:\n"
    "\t\t\treturn self.x < other.x ? -1 : 1\n"
    "\t\tend\n"
    "\t\treturn self.y < other.y ? -1 : (self.y > other.y ? 1 : 0)\n"
    "\tend\n"
    "end\n";

static void test_trait_default_method_and_bound(void) {
    char source[8192];
    snprintf(source, sizeof source,
             "%s"
             "function describe<T: Show>(value: T) -> string:\n"
             "\treturn value.label()\n"
             "end\n"
             "function main() -> void:\n"
             "\tvar v: Vec = Vec { x: 1, y: 2 }\n"
             "\tprint(v.show())\n"
             "\tprint(describe<Vec>(v))\n"
             "end\n",
             VEC);
    expect_output(source, "vec\n[vec]\n");
}

static void test_operator_overloading(void) {
    char source[8192];
    snprintf(source, sizeof source,
             "%s"
             "function total<T: Add>(a: T, b: T) -> T:\n"
             "\treturn a + b\n"
             "end\n"
             "function main() -> void:\n"
             "\tmutable var a: Vec = Vec { x: 1, y: 2 }\n"
             "\tvar b: Vec = Vec { x: 3, y: 4 }\n"
             "\tprint((a + b).x)\n"
             "\tprint((b - a).y)\n"
             "\tprint((-a).x)\n"
             "\tprint(a == Vec { x: 1, y: 2 })\n"
             "\tprint(a != b)\n"
             "\tprint(a < b)\n"
             "\tprint(b >= a)\n"
             "\tprint(total<Vec>(a, b).y)\n"
             "\tprint(total<int>(2, 3))\n"
             "\tprint(total<string>(\"fre\", \"ya\"))\n"
             "\ta += b\n"
             "\tprint(a.x)\n"
             "\tprint(5.cmp(3))\n"
             "\tprint(\"b\".cmp(\"a\"))\n"
             "\tprint(5.eq(5))\n"
             "\tprint(5.add(2))\n"
             "end\n",
             VEC);
    expect_output(source,
                  "4\n2\n-1\ntrue\ntrue\ntrue\ntrue\n6\n5\nfreya\n4\n"
                  "1\n1\ntrue\n7\n");
}

static void test_multiple_bounds_and_marker(void) {
    char source[8192];
    snprintf(source, sizeof source,
             "%s"
             "trait Marker:\n"
             "end\n"
             "impl Marker for Vec:\n"
             "end\n"
             "function both<T: Show + Add + Marker>(a: T, b: T) -> "
             "string:\n"
             "\treturn (a + b).label()\n"
             "end\n"
             "function main() -> void:\n"
             "\tvar v: Vec = Vec { x: 1, y: 1 }\n"
             "\tprint(both<Vec>(v, v))\n"
             "end\n",
             VEC);
    expect_output(source, "[vec]\n");
}

static void test_generic_trait_and_struct_bounds(void) {
    expect_output(
        "trait Convert<T>:\n"
        "\tfunction convert(self: Self) -> T\n"
        "end\n"
        "struct Box<T: Show>:\n"
        "\tvalue: T\n"
        "end\n"
        "trait Show:\n"
        "\tfunction show(self: Self) -> string\n"
        "end\n"
        "struct Vec:\n"
        "\tx: int\n"
        "end\n"
        "impl Show for Vec:\n"
        "\tfunction show(self: Vec) -> string:\n"
        "\t\treturn \"vec\"\n"
        "\tend\n"
        "end\n"
        "impl<T: Show> Show for Box<T>:\n"
        "\tfunction show(self: Box<T>) -> string:\n"
        "\t\treturn \"box:\" + self.value.show()\n"
        "\tend\n"
        "end\n"
        "impl Convert<string> for Vec:\n"
        "\tfunction convert(self: Vec) -> string:\n"
        "\t\treturn self.show()\n"
        "\tend\n"
        "end\n"
        "function render<T: Show>(value: T) -> string:\n"
        "\treturn value.show()\n"
        "end\n"
        "function as_text<T: Convert<string>>(value: T) -> string:\n"
        "\treturn value.convert()\n"
        "end\n"
        "function main() -> void:\n"
        "\tvar boxed: Box<Vec> = Box<Vec> { value: Vec { x: 1 } }\n"
        "\tprint(render<Box<Vec>>(boxed))\n"
        "\tprint(as_text<Vec>(Vec { x: 2 }))\n"
        "end\n",
        "box:vec\nvec\n");
}

static void test_iterator_trait_bound(void) {
    expect_output(
        "struct Counter:\n"
        "\tcurrent: int\n"
        "\tlimit: int\n"
        "end\n"
        "impl Iterator<int> for Counter:\n"
        "\tfunction next(mutable var self: Counter) -> Option<int>:\n"
        "\t\tif self.current >= self.limit:\n"
        "\t\t\treturn None\n"
        "\t\tend\n"
        "\t\tvar value: int = self.current\n"
        "\t\tself.current += 1\n"
        "\t\treturn Some(value)\n"
        "\tend\n"
        "end\n"
        "function drain<I: Iterator<int>>(mutable var it: I) -> int:\n"
        "\tmutable var sum: int = 0\n"
        "\tfor n: int in it:\n"
        "\t\tsum += n\n"
        "\tend\n"
        "\treturn sum\n"
        "end\n"
        "function doubled<I: Iterator<int>>(mutable var it: I) -> int:\n"
        "\treturn it.map(anonymous function (n: int) -> int => n * 2).sum()\n"
        "end\n"
        "function main() -> void:\n"
        "\tmutable var a: Counter = Counter { current: 0, limit: 4 }\n"
        "\tprint(drain<Counter>(a))\n"
        "\tmutable var b: Counter = Counter { current: 0, limit: 3 }\n"
        "\tprint(doubled<Counter>(b))\n"
        "\tmutable var c: Counter = Counter { current: 0, limit: 2 }\n"
        "\tprint(c.next().unwrap_or(-1))\n"
        "\tprint(c.current)\n"
        "end\n",
        "6\n6\n0\n1\n");
}

static void test_inherent_method_wins_and_ambiguity(void) {
    expect_output(
        "trait A:\n"
        "\tfunction name(self: Self) -> string\n"
        "end\n"
        "struct S:\n"
        "\tx: int\n"
        "end\n"
        "impl A for S:\n"
        "\tfunction name(self: S) -> string:\n"
        "\t\treturn \"trait\"\n"
        "\tend\n"
        "end\n"
        "impl S:\n"
        "\tfunction name(self: S) -> string:\n"
        "\t\treturn \"inherent\"\n"
        "\tend\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(S { x: 1 }.name())\n"
        "end\n",
        "inherent\n");
    expect_error(
        "trait A:\n"
        "\tfunction name(self: Self) -> string\n"
        "end\n"
        "trait B:\n"
        "\tfunction name(self: Self) -> string\n"
        "end\n"
        "struct S:\n"
        "\tx: int\n"
        "end\n"
        "impl A for S:\n"
        "\tfunction name(self: S) -> string:\n"
        "\t\treturn \"a\"\n"
        "\tend\n"
        "end\n"
        "impl B for S:\n"
        "\tfunction name(self: S) -> string:\n"
        "\t\treturn \"b\"\n"
        "\tend\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(S { x: 1 }.name())\n"
        "end\n",
        "ambiguous");
}

static void test_default_method_override(void) {
    expect_output(
        "trait Greeter:\n"
        "\tfunction greet(self: Self) -> string:\n"
        "\t\treturn \"hello\"\n"
        "\tend\n"
        "end\n"
        "struct A:\n"
        "\tx: int\n"
        "end\n"
        "struct B:\n"
        "\tx: int\n"
        "end\n"
        "impl Greeter for A:\n"
        "end\n"
        "impl Greeter for B:\n"
        "\tfunction greet(self: B) -> string:\n"
        "\t\treturn \"hi\"\n"
        "\tend\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(A { x: 1 }.greet())\n"
        "\tprint(B { x: 1 }.greet())\n"
        "end\n",
        "hello\nhi\n");
}

static void test_bound_violations(void) {
    char source[8192];
    snprintf(source, sizeof source,
             "%s"
             "struct Plain:\n"
             "\tx: int\n"
             "end\n"
             "function describe<T: Show>(value: T) -> string:\n"
             "\treturn value.show()\n"
             "end\n"
             "function main() -> void:\n"
             "\tprint(describe<Plain>(Plain { x: 1 }))\n"
             "end\n",
             VEC);
    expect_error(source, "does not satisfy bound Show");
    expect_error(
        "trait Show:\n"
        "\tfunction show(self: Self) -> string\n"
        "end\n"
        "struct Box<T: Show>:\n"
        "\tvalue: T\n"
        "end\n"
        "struct Plain:\n"
        "\tx: int\n"
        "end\n"
        "function main() -> void:\n"
        "\tvar b: Box<Plain> = Box<Plain> { value: Plain { x: 1 } }\n"
        "\tprint(b.value.x)\n"
        "end\n",
        "does not satisfy bound Show");
    expect_error(
        "function f<T: Nope>(value: T) -> T:\n"
        "\treturn value\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(f<int>(1))\n"
        "end\n",
        "unknown trait 'Nope'");
    expect_error(
        "trait Show:\n"
        "\tfunction show(self: Self) -> string\n"
        "end\n"
        "function main() -> void:\n"
        "\tvar x: Show = 1\n"
        "\tprint(1)\n"
        "end\n",
        "is a trait, not a type");
}

static void test_impl_errors(void) {
    expect_error(
        "trait Show:\n"
        "\tfunction show(self: Self) -> string\n"
        "\tfunction label(self: Self) -> string\n"
        "end\n"
        "struct S:\n"
        "\tx: int\n"
        "end\n"
        "impl Show for S:\n"
        "\tfunction show(self: S) -> string:\n"
        "\t\treturn \"s\"\n"
        "\tend\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "is missing method 'label'");
    expect_error(
        "trait Show:\n"
        "\tfunction show(self: Self) -> string\n"
        "end\n"
        "struct S:\n"
        "\tx: int\n"
        "end\n"
        "impl Show for S:\n"
        "\tfunction show(self: S) -> string:\n"
        "\t\treturn \"s\"\n"
        "\tend\n"
        "end\n"
        "impl Show for S:\n"
        "\tfunction show(self: S) -> string:\n"
        "\t\treturn \"s2\"\n"
        "\tend\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "duplicate impl of trait 'Show'");
    expect_error(
        "trait Show:\n"
        "\tfunction show(self: Self) -> string\n"
        "end\n"
        "struct S:\n"
        "\tx: int\n"
        "end\n"
        "impl Show for S:\n"
        "\tfunction show(self: S) -> int:\n"
        "\t\treturn 1\n"
        "\tend\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "does not match the signature");
    expect_error(
        "trait Show:\n"
        "\tfunction show(self: Self) -> string\n"
        "end\n"
        "struct S:\n"
        "\tx: int\n"
        "end\n"
        "impl Show for S:\n"
        "\tfunction show(self: S) -> string:\n"
        "\t\treturn \"s\"\n"
        "\tend\n"
        "\tfunction extra(self: S) -> int:\n"
        "\t\treturn 1\n"
        "\tend\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "is not declared in trait 'Show'");
    expect_error(
        "impl Add for int:\n"
        "\tfunction add(self: int, other: int) -> int:\n"
        "\t\treturn self + other\n"
        "\tend\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "impl receiver must be a struct or enum type");
}

static void test_mutable_var_self_trait_bound(void) {
    expect_output(
        "trait Tick:\n"
        "\tfunction tick(mutable var self: Self) -> int\n"
        "end\n"
        "struct Clock:\n"
        "\tn: int\n"
        "end\n"
        "impl Tick for Clock:\n"
        "\tfunction tick(mutable var self: Clock) -> int:\n"
        "\t\tself.n += 1\n"
        "\t\treturn self.n\n"
        "\tend\n"
        "end\n"
        "function twice<T: Tick>(mutable var value: T) -> int:\n"
        "\tvar first: int = value.tick()\n"
        "\treturn first + value.tick()\n"
        "end\n"
        "function main() -> void:\n"
        "\tmutable var clock: Clock = Clock { n: 10 }\n"
        "\tprint(twice<Clock>(clock))\n"
        "end\n",
        "23\n");
    expect_error(
        "trait Tick:\n"
        "\tfunction tick(mutable var self: Self) -> int\n"
        "end\n"
        "struct Clock:\n"
        "\tn: int\n"
        "end\n"
        "impl Tick for Clock:\n"
        "\tfunction tick(mutable var self: Clock) -> int:\n"
        "\t\tself.n += 1\n"
        "\t\treturn self.n\n"
        "\tend\n"
        "end\n"
        "function main() -> void:\n"
        "\tvar clock: Clock = Clock { n: 10 }\n"
        "\tprint(clock.tick())\n"
        "end\n",
        "immutable");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_trait_default_method_and_bound);
    RUN_TEST(test_operator_overloading);
    RUN_TEST(test_multiple_bounds_and_marker);
    RUN_TEST(test_generic_trait_and_struct_bounds);
    RUN_TEST(test_iterator_trait_bound);
    RUN_TEST(test_inherent_method_wins_and_ambiguity);
    RUN_TEST(test_default_method_override);
    RUN_TEST(test_bound_violations);
    RUN_TEST(test_impl_errors);
    RUN_TEST(test_mutable_var_self_trait_bound);
    return UNITY_END();
}
