#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static const char *VEC =
    "private trait Show:\n"
    "\tpublic function show(self: Self) returns string\n"
    "\tpublic function label(self: Self) returns string:\n"
    "\t\treturn \"[\" + self.show() + \"]\"\n"
    "\tend\n"
    "end\n"
    "private structure Vec:\n"
    "\tpublic field x: integer\n"
    "\tpublic field y: integer\n"
    "end\n"
    "implement Show for Vec:\n"
    "\tpublic function show(self: Vec) returns string:\n"
    "\t\treturn \"vec\"\n"
    "\tend\n"
    "end\n"
    "implement Add for Vec:\n"
    "\tpublic function add(self: Vec, other: Vec) returns Vec:\n"
    "\t\treturn new Vec(x: self.x + other.x, y: self.y + other.y)\n"
    "\tend\n"
    "end\n"
    "implement Sub for Vec:\n"
    "\tpublic function sub(self: Vec, other: Vec) returns Vec:\n"
    "\t\treturn new Vec(x: self.x - other.x, y: self.y - other.y)\n"
    "\tend\n"
    "end\n"
    "implement Neg for Vec:\n"
    "\tpublic function neg(self: Vec) returns Vec:\n"
    "\t\treturn new Vec(x: -self.x, y: -self.y)\n"
    "\tend\n"
    "end\n"
    "implement Eq for Vec:\n"
    "\tpublic function eq(self: Vec, other: Vec) returns boolean:\n"
    "\t\treturn self.x == other.x and self.y == other.y\n"
    "\tend\n"
    "end\n"
    "implement Ord for Vec:\n"
    "\tpublic function cmp(self: Vec, other: Vec) returns integer:\n"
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
             "private generic function describe(value: T) where T: Show returns string:\n"
             "\treturn value.label()\n"
             "end\n"
             "private function main() returns void:\n"
             "\tvariable v: Vec = new Vec(x: 1, y: 2)\n"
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
             "private generic function total(a: T, b: T) where T: Add returns T:\n"
             "\treturn a + b\n"
             "end\n"
             "private function main() returns void:\n"
             "\tmutable variable a: Vec = new Vec(x: 1, y: 2)\n"
             "\tvariable b: Vec = new Vec(x: 3, y: 4)\n"
             "\tprint((a + b).x)\n"
             "\tprint((b - a).y)\n"
             "\tprint((-a).x)\n"
             "\tprint(a == new Vec(x: 1, y: 2))\n"
             "\tprint(a != b)\n"
             "\tprint(a < b)\n"
             "\tprint(b >= a)\n"
             "\tprint(total<Vec>(a, b).y)\n"
             "\tprint(total<integer>(2, 3))\n"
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
             "private trait Marker:\n"
             "end\n"
             "implement Marker for Vec:\n"
             "end\n"
             "private generic function both(a: T, b: T) where T: Show and Add and Marker returns "
             "string:\n"
             "\treturn (a + b).label()\n"
             "end\n"
             "private function main() returns void:\n"
             "\tvariable v: Vec = new Vec(x: 1, y: 1)\n"
             "\tprint(both<Vec>(v, v))\n"
             "end\n",
             VEC);
    expect_output(source, "[vec]\n");
}

static void test_generic_trait_and_struct_bounds(void) {
    expect_output(
        "import std::typing from std as typing\n" "private generic trait Convert where T: typing::AnyType:\n"
        "\tpublic function convert(self: Self) returns T\n"
        "end\n"
        "private generic structure Box where T: Show:\n"
        "\tpublic field value: T\n"
        "end\n"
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
        "generic implement Show for Box<T> where T: Show:\n"
        "\tpublic function show(self: Box<T>) returns string:\n"
        "\t\treturn \"box:\" + self.value.show()\n"
        "\tend\n"
        "end\n"
        "implement Convert<string> for Vec:\n"
        "\tpublic function convert(self: Vec) returns string:\n"
        "\t\treturn self.show()\n"
        "\tend\n"
        "end\n"
        "private generic function render(value: T) where T: Show returns string:\n"
        "\treturn value.show()\n"
        "end\n"
        "private generic function as_text(value: T) where T: Convert<string> returns string:\n"
        "\treturn value.convert()\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable boxed: Box<Vec> = new Box<Vec>(value: new Vec(x: 1))\n"
        "\tprint(render<Box<Vec>>(boxed))\n"
        "\tprint(as_text<Vec>(new Vec(x: 2)))\n"
        "end\n",
        "box:vec\nvec\n");
}

static void test_iterator_trait_bound(void) {
    expect_output(
        "private structure Counter:\n"
        "\tpublic field current: integer\n"
        "\tpublic field limit: integer\n"
        "end\n"
        "implement Iterator<integer> for Counter:\n"
        "\tpublic function next(mutable variable self: Counter) returns Option<integer>:\n"
        "\t\tif self.current >= self.limit:\n"
        "\t\t\treturn None\n"
        "\t\tend\n"
        "\t\tvariable value: integer = self.current\n"
        "\t\tself.current += 1\n"
        "\t\treturn Some(value)\n"
        "\tend\n"
        "end\n"
        "private generic function drain(mutable variable it: I) where I: Iterator<integer> returns integer:\n"
        "\tmutable variable sum: integer = 0\n"
        "\tfor n: integer in it:\n"
        "\t\tsum += n\n"
        "\tend\n"
        "\treturn sum\n"
        "end\n"
        "private generic function doubled(mutable variable it: I) where I: Iterator<integer> returns integer:\n"
        "\treturn it.map(anonymous function (n: integer) returns integer => n * 2).sum()\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable a: Counter = new Counter(current: 0, limit: 4)\n"
        "\tprint(drain<Counter>(a))\n"
        "\tmutable variable b: Counter = new Counter(current: 0, limit: 3)\n"
        "\tprint(doubled<Counter>(b))\n"
        "\tmutable variable c: Counter = new Counter(current: 0, limit: 2)\n"
        "\tprint(c.next().value_or(-1))\n"
        "\tprint(c.current)\n"
        "end\n",
        "6\n6\n0\n1\n");
}

static void test_inherent_method_wins_and_ambiguity(void) {
    expect_output(
        "private trait A:\n"
        "\tpublic function name(self: Self) returns string\n"
        "end\n"
        "private structure S:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "implement A for S:\n"
        "\tpublic function name(self: S) returns string:\n"
        "\t\treturn \"trait\"\n"
        "\tend\n"
        "end\n"
        "implement S:\n"
        "\tpublic function name(self: S) returns string:\n"
        "\t\treturn \"inherent\"\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(new S(x: 1).name())\n"
        "end\n",
        "inherent\n");
    expect_error(
        "private trait A:\n"
        "\tpublic function name(self: Self) returns string\n"
        "end\n"
        "private trait B:\n"
        "\tpublic function name(self: Self) returns string\n"
        "end\n"
        "private structure S:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "implement A for S:\n"
        "\tpublic function name(self: S) returns string:\n"
        "\t\treturn \"a\"\n"
        "\tend\n"
        "end\n"
        "implement B for S:\n"
        "\tpublic function name(self: S) returns string:\n"
        "\t\treturn \"b\"\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(new S(x: 1).name())\n"
        "end\n",
        "ambiguous");
}

static void test_default_method_override(void) {
    expect_output(
        "private trait Greeter:\n"
        "\tpublic function greet(self: Self) returns string:\n"
        "\t\treturn \"hello\"\n"
        "\tend\n"
        "end\n"
        "private structure A:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "private structure B:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "implement Greeter for A:\n"
        "end\n"
        "implement Greeter for B:\n"
        "\tpublic function greet(self: B) returns string:\n"
        "\t\treturn \"hi\"\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(new A(x: 1).greet())\n"
        "\tprint(new B(x: 1).greet())\n"
        "end\n",
        "hello\nhi\n");
}

static void test_bound_violations(void) {
    char source[8192];
    snprintf(source, sizeof source,
             "%s"
             "private structure Plain:\n"
             "\tpublic field x: integer\n"
             "end\n"
             "private generic function describe(value: T) where T: Show returns string:\n"
             "\treturn value.show()\n"
             "end\n"
             "private function main() returns void:\n"
             "\tprint(describe<Plain>(new Plain(x: 1)))\n"
             "end\n",
             VEC);
    expect_error(source, "does not satisfy bound Show");
    expect_error(
        "private trait Show:\n"
        "\tpublic function show(self: Self) returns string\n"
        "end\n"
        "private generic structure Box where T: Show:\n"
        "\tpublic field value: T\n"
        "end\n"
        "private structure Plain:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable b: Box<Plain> = new Box<Plain>(value: new Plain(x: 1))\n"
        "\tprint(b.value.x)\n"
        "end\n",
        "does not satisfy bound Show");
    expect_error(
        "private generic function f(value: T) where T: Nope returns T:\n"
        "\treturn value\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f<integer>(1))\n"
        "end\n",
        "unknown trait 'Nope'");
    expect_error(
        "private trait Show:\n"
        "\tpublic function show(self: Self) returns string\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable x: Show = 1\n"
        "\tprint(1)\n"
        "end\n",
        "is a trait, not a type");
}

static void test_implement_errors(void) {
    expect_error(
        "private trait Show:\n"
        "\tpublic function show(self: Self) returns string\n"
        "\tpublic function label(self: Self) returns string\n"
        "end\n"
        "private structure S:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "implement Show for S:\n"
        "\tpublic function show(self: S) returns string:\n"
        "\t\treturn \"s\"\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "is missing method 'label'");
    expect_error(
        "private trait Show:\n"
        "\tpublic function show(self: Self) returns string\n"
        "end\n"
        "private structure S:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "implement Show for S:\n"
        "\tpublic function show(self: S) returns string:\n"
        "\t\treturn \"s\"\n"
        "\tend\n"
        "end\n"
        "implement Show for S:\n"
        "\tpublic function show(self: S) returns string:\n"
        "\t\treturn \"s2\"\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "duplicate implement of trait 'Show'");
    expect_error(
        "private trait Show:\n"
        "\tpublic function show(self: Self) returns string\n"
        "end\n"
        "private structure S:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "implement Show for S:\n"
        "\tpublic function show(self: S) returns integer:\n"
        "\t\treturn 1\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "does not match the signature");
    expect_error(
        "private trait Show:\n"
        "\tpublic function show(self: Self) returns string\n"
        "end\n"
        "private structure S:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "implement Show for S:\n"
        "\tpublic function show(self: S) returns string:\n"
        "\t\treturn \"s\"\n"
        "\tend\n"
        "\tpublic function extra(self: S) returns integer:\n"
        "\t\treturn 1\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "is not declared in trait 'Show'");
    expect_error(
        "implement Add for integer:\n"
        "\tpublic function add(self: integer, other: integer) returns integer:\n"
        "\t\treturn self + other\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "implement receiver must be a structure or enumeration type");
}

static void test_mutable_variable_self_trait_bound(void) {
    expect_output(
        "private trait Tick:\n"
        "\tpublic function tick(mutable variable self: Self) returns integer\n"
        "end\n"
        "private structure Clock:\n"
        "\tpublic field n: integer\n"
        "end\n"
        "implement Tick for Clock:\n"
        "\tpublic function tick(mutable variable self: Clock) returns integer:\n"
        "\t\tself.n += 1\n"
        "\t\treturn self.n\n"
        "\tend\n"
        "end\n"
        "private generic function twice(mutable variable value: T) where T: Tick returns integer:\n"
        "\tvariable first: integer = value.tick()\n"
        "\treturn first + value.tick()\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable clock: Clock = new Clock(n: 10)\n"
        "\tprint(twice<Clock>(clock))\n"
        "end\n",
        "23\n");
    expect_error(
        "private trait Tick:\n"
        "\tpublic function tick(mutable variable self: Self) returns integer\n"
        "end\n"
        "private structure Clock:\n"
        "\tpublic field n: integer\n"
        "end\n"
        "implement Tick for Clock:\n"
        "\tpublic function tick(mutable variable self: Clock) returns integer:\n"
        "\t\tself.n += 1\n"
        "\t\treturn self.n\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable clock: Clock = new Clock(n: 10)\n"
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
    RUN_TEST(test_implement_errors);
    RUN_TEST(test_mutable_variable_self_trait_bound);
    return UNITY_END();
}
