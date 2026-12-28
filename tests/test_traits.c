#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static const char *VEC =
    "PRIVATE TRAIT Show:\n"
    "\tPUBLIC FUNCTION show(SELF: SELF) RETURNS string\n"
    "\tPUBLIC FUNCTION label(SELF: SELF) RETURNS string:\n"
    "\t\tRETURN \"[\" + SELF.show() + \"]\"\n"
    "\tEND FUNCTION label\n"
    "END TRAIT Show\n"
    "PRIVATE STRUCTURE Vec:\n"
    "\tPUBLIC FIELD x: integer\n"
    "\tPUBLIC FIELD y: integer\n"
    "END STRUCTURE Vec\n"
    "IMPLEMENT Show FOR Vec:\n"
    "\tPUBLIC FUNCTION show(SELF: Vec) RETURNS string:\n"
    "\t\tRETURN \"vec\"\n"
    "\tEND FUNCTION show\n"
    "END IMPLEMENT Vec\n"
    "IMPLEMENT Add FOR Vec:\n"
    "\tPUBLIC FUNCTION add(SELF: Vec, other: Vec) RETURNS Vec:\n"
    "\t\tRETURN NEW Vec(x: SELF.x + other.x, y: SELF.y + other.y)\n"
    "\tEND FUNCTION add\n"
    "END IMPLEMENT Vec\n"
    "IMPLEMENT Sub FOR Vec:\n"
    "\tPUBLIC FUNCTION sub(SELF: Vec, other: Vec) RETURNS Vec:\n"
    "\t\tRETURN NEW Vec(x: SELF.x - other.x, y: SELF.y - other.y)\n"
    "\tEND FUNCTION sub\n"
    "END IMPLEMENT Vec\n"
    "IMPLEMENT Neg FOR Vec:\n"
    "\tPUBLIC FUNCTION neg(SELF: Vec) RETURNS Vec:\n"
    "\t\tRETURN NEW Vec(x: -SELF.x, y: -SELF.y)\n"
    "\tEND FUNCTION neg\n"
    "END IMPLEMENT Vec\n"
    "IMPLEMENT Eq FOR Vec:\n"
    "\tPUBLIC FUNCTION eq(SELF: Vec, other: Vec) RETURNS boolean:\n"
    "\t\tRETURN SELF.x EQUAL other.x AND SELF.y EQUAL other.y\n"
    "\tEND FUNCTION eq\n"
    "END IMPLEMENT Vec\n"
    "IMPLEMENT Ord FOR Vec:\n"
    "\tPUBLIC FUNCTION cmp(SELF: Vec, other: Vec) RETURNS integer:\n"
    "\t\tIF SELF.x NOT EQUAL other.x:\n"
    "\t\t\tRETURN CHOOSE -1 WHEN SELF.x LESS THAN other.x OTHERWISE 1\n"
    "\t\tEND\n"
    "\t\tRETURN CHOOSE -1 WHEN SELF.y LESS THAN other.y OTHERWISE (CHOOSE 1 WHEN SELF.y GREATER THAN other.y OTHERWISE 0)\n"
    "\tEND FUNCTION cmp\n"
    "END IMPLEMENT Vec\n";

static void test_trait_default_method_and_bound(void) {
    char source[8192];
    snprintf(source, sizeof source,
             "%sPRIVATE GENERIC FUNCTION describe(value: T) WHERE T: Show RETURNS string:\n"
             "\tRETURN value.label()\n"
             "END FUNCTION describe\n"
             "PRIVATE FUNCTION main() RETURNS void:\n"
             "\tVARIABLE v: Vec = NEW Vec(x: 1, y: 2)\n"
             "\tprint(v.show())\n"
             "\tprint(describe OF Vec(v))\n"
             "END FUNCTION main\n",
             VEC);
    expect_output(source, "vec\n[vec]\n");
}

static void test_operator_overloading(void) {
    char source[8192];
    snprintf(source, sizeof source,
             "%sPRIVATE GENERIC FUNCTION total(a: T, b: T) WHERE T: Add RETURNS T:\n"
             "\tRETURN a + b\n"
             "END FUNCTION total\n"
             "PRIVATE FUNCTION main() RETURNS void:\n"
             "\tMUTABLE VARIABLE a: Vec = NEW Vec(x: 1, y: 2)\n"
             "\tVARIABLE b: Vec = NEW Vec(x: 3, y: 4)\n"
             "\tprint((a + b).x)\n"
             "\tprint((b - a).y)\n"
             "\tprint((-a).x)\n"
             "\tprint(a EQUAL NEW Vec(x: 1, y: 2))\n"
             "\tprint(a NOT EQUAL b)\n"
             "\tprint(a LESS THAN b)\n"
             "\tprint(b GREATER THAN OR EQUAL a)\n"
             "\tprint(total OF Vec(a, b).y)\n"
             "\tprint(total OF integer(2, 3))\n"
             "\tprint(total OF string(\"fre\", \"ya\"))\n"
             "\tBIND a + b TO a\n"
             "\tprint(a.x)\n"
             "\tprint(5.cmp(3))\n"
             "\tprint(\"b\".cmp(\"a\"))\n"
             "\tprint(5.eq(5))\n"
             "\tprint(5.add(2))\n"
             "END FUNCTION main\n",
             VEC);
    expect_output(source,
                  "4\n2\n-1\ntrue\ntrue\ntrue\ntrue\n6\n5\nfreya\n4\n"
                  "1\n1\ntrue\n7\n");
}

static void test_multiple_bounds_and_marker(void) {
    char source[8192];
    snprintf(source, sizeof source,
             "%sPRIVATE TRAIT Marker:\n"
             "END TRAIT Marker\n"
             "IMPLEMENT Marker FOR Vec:\n"
             "END IMPLEMENT Vec\n"
             "PRIVATE GENERIC FUNCTION both(a: T, b: T) WHERE T: Show AND Add AND Marker RETURNS string:\n"
             "\tRETURN (a + b).label()\n"
             "END FUNCTION both\n"
             "PRIVATE FUNCTION main() RETURNS void:\n"
             "\tVARIABLE v: Vec = NEW Vec(x: 1, y: 1)\n"
             "\tprint(both OF Vec(v, v))\n"
             "END FUNCTION main\n",
             VEC);
    expect_output(source, "[vec]\n");
}

static void test_generic_trait_and_struct_bounds(void) {
    expect_output(
        "IMPORT std::typing FROM std AS typing\n"
        "PRIVATE GENERIC TRAIT Convert WHERE T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION convert(SELF: SELF) RETURNS T\n"
        "END TRAIT Convert\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: Show:\n"
        "\tPUBLIC FIELD value: T\n"
        "END STRUCTURE Box\n"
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
        "GENERIC IMPLEMENT Show FOR Box OF T WHERE T: Show:\n"
        "\tPUBLIC FUNCTION show(SELF: Box OF T) RETURNS string:\n"
        "\t\tRETURN \"box:\" + SELF.value.show()\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT Box\n"
        "IMPLEMENT Convert OF string FOR Vec:\n"
        "\tPUBLIC FUNCTION convert(SELF: Vec) RETURNS string:\n"
        "\t\tRETURN SELF.show()\n"
        "\tEND FUNCTION convert\n"
        "END IMPLEMENT Vec\n"
        "PRIVATE GENERIC FUNCTION render(value: T) WHERE T: Show RETURNS string:\n"
        "\tRETURN value.show()\n"
        "END FUNCTION render\n"
        "PRIVATE GENERIC FUNCTION as_text(value: T) WHERE T: Convert OF string RETURNS string:\n"
        "\tRETURN value.convert()\n"
        "END FUNCTION as_text\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE boxed: Box OF Vec = NEW Box OF Vec(value: NEW Vec(x: 1))\n"
        "\tprint(render OF (Box OF Vec)(boxed))\n"
        "\tprint(as_text OF Vec(NEW Vec(x: 2)))\n"
        "END FUNCTION main\n",
        "box:vec\nvec\n");
}

static void test_iterator_trait_bound(void) {
    expect_output(
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC FIELD current: integer\n"
        "\tPUBLIC FIELD limit: integer\n"
        "END STRUCTURE Counter\n"
        "IMPLEMENT Iterator OF integer FOR Counter:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VARIABLE SELF: Counter) RETURNS Maybe OF integer:\n"
        "\t\tIF SELF.current GREATER THAN OR EQUAL SELF.limit:\n"
        "\t\t\tRETURN None\n"
        "\t\tEND\n"
        "\t\tVARIABLE value: integer = SELF.current\n"
        "\t\tBIND SELF.current + 1 TO SELF.current\n"
        "\t\tRETURN Some(value)\n"
        "\tEND FUNCTION next\n"
        "END IMPLEMENT Counter\n"
        "PRIVATE GENERIC FUNCTION drain(MUTABLE VARIABLE it: I) WHERE I: Iterator OF integer RETURNS integer:\n"
        "\tMUTABLE VARIABLE sum: integer = 0\n"
        "\tFOR n: integer IN it:\n"
        "\t\tBIND sum + n TO sum\n"
        "\tEND\n"
        "\tRETURN sum\n"
        "END FUNCTION drain\n"
        "PRIVATE GENERIC FUNCTION doubled(MUTABLE VARIABLE it: I) WHERE I: Iterator OF integer RETURNS integer:\n"
        "\tRETURN it.map(ANONYMOUS FUNCTION (n: integer) RETURNS integer THEN n * 2).sum()\n"
        "END FUNCTION doubled\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMUTABLE VARIABLE a: Counter = NEW Counter(current: 0, limit: 4)\n"
        "\tprint(drain OF Counter(a))\n"
        "\tMUTABLE VARIABLE b: Counter = NEW Counter(current: 0, limit: 3)\n"
        "\tprint(doubled OF Counter(b))\n"
        "\tMUTABLE VARIABLE c: Counter = NEW Counter(current: 0, limit: 2)\n"
        "\tprint(c.next().value_or(-1))\n"
        "\tprint(c.current)\n"
        "END FUNCTION main\n",
        "6\n6\n0\n1\n");
}

static void test_inherent_method_wins_and_ambiguity(void) {
    expect_output(
        "PRIVATE TRAIT A:\n"
        "\tPUBLIC FUNCTION name(SELF: SELF) RETURNS string\n"
        "END TRAIT A\n"
        "PRIVATE STRUCTURE S:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE S\n"
        "IMPLEMENT A FOR S:\n"
        "\tPUBLIC FUNCTION name(SELF: S) RETURNS string:\n"
        "\t\tRETURN \"trait\"\n"
        "\tEND FUNCTION name\n"
        "END IMPLEMENT S\n"
        "IMPLEMENT S:\n"
        "\tPUBLIC FUNCTION name(SELF: S) RETURNS string:\n"
        "\t\tRETURN \"inherent\"\n"
        "\tEND FUNCTION name\n"
        "END IMPLEMENT S\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(NEW S(x: 1).name())\n"
        "END FUNCTION main\n",
        "inherent\n");
    expect_error(
        "PRIVATE TRAIT A:\n"
        "\tPUBLIC FUNCTION name(SELF: SELF) RETURNS string\n"
        "END TRAIT A\n"
        "PRIVATE TRAIT B:\n"
        "\tPUBLIC FUNCTION name(SELF: SELF) RETURNS string\n"
        "END TRAIT B\n"
        "PRIVATE STRUCTURE S:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE S\n"
        "IMPLEMENT A FOR S:\n"
        "\tPUBLIC FUNCTION name(SELF: S) RETURNS string:\n"
        "\t\tRETURN \"a\"\n"
        "\tEND FUNCTION name\n"
        "END IMPLEMENT S\n"
        "IMPLEMENT B FOR S:\n"
        "\tPUBLIC FUNCTION name(SELF: S) RETURNS string:\n"
        "\t\tRETURN \"b\"\n"
        "\tEND FUNCTION name\n"
        "END IMPLEMENT S\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(NEW S(x: 1).name())\n"
        "END FUNCTION main\n",
        "ambiguous");
}

static void test_default_method_override(void) {
    expect_output(
        "PRIVATE TRAIT Greeter:\n"
        "\tPUBLIC FUNCTION greet(SELF: SELF) RETURNS string:\n"
        "\t\tRETURN \"hello\"\n"
        "\tEND FUNCTION greet\n"
        "END TRAIT Greeter\n"
        "PRIVATE STRUCTURE A:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE A\n"
        "PRIVATE STRUCTURE B:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE B\n"
        "IMPLEMENT Greeter FOR A:\n"
        "END IMPLEMENT A\n"
        "IMPLEMENT Greeter FOR B:\n"
        "\tPUBLIC FUNCTION greet(SELF: B) RETURNS string:\n"
        "\t\tRETURN \"hi\"\n"
        "\tEND FUNCTION greet\n"
        "END IMPLEMENT B\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(NEW A(x: 1).greet())\n"
        "\tprint(NEW B(x: 1).greet())\n"
        "END FUNCTION main\n",
        "hello\nhi\n");
}

static void test_bound_violations(void) {
    char source[8192];
    snprintf(source, sizeof source,
             "%sPRIVATE STRUCTURE Plain:\n"
             "\tPUBLIC FIELD x: integer\n"
             "END STRUCTURE Plain\n"
             "PRIVATE GENERIC FUNCTION describe(value: T) WHERE T: Show RETURNS string:\n"
             "\tRETURN value.show()\n"
             "END FUNCTION describe\n"
             "PRIVATE FUNCTION main() RETURNS void:\n"
             "\tprint(describe OF Plain(NEW Plain(x: 1)))\n"
             "END FUNCTION main\n",
             VEC);
    expect_error(source, "does not satisfy bound Show");
    expect_error(
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(SELF: SELF) RETURNS string\n"
        "END TRAIT Show\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: Show:\n"
        "\tPUBLIC FIELD value: T\n"
        "END STRUCTURE Box\n"
        "PRIVATE STRUCTURE Plain:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE Plain\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE b: Box OF Plain = NEW Box OF Plain(value: NEW Plain(x: 1))\n"
        "\tprint(b.value.x)\n"
        "END FUNCTION main\n",
        "does not satisfy bound Show");
    expect_error(
        "PRIVATE GENERIC FUNCTION f(value: T) WHERE T: Nope RETURNS T:\n"
        "\tRETURN value\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(f OF integer(1))\n"
        "END FUNCTION main\n",
        "unknown trait 'Nope'");
    expect_error(
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(SELF: SELF) RETURNS string\n"
        "END TRAIT Show\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE x: Show = 1\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "is a trait, not a type");
}

static void test_implement_errors(void) {
    expect_error(
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(SELF: SELF) RETURNS string\n"
        "\tPUBLIC FUNCTION label(SELF: SELF) RETURNS string\n"
        "END TRAIT Show\n"
        "PRIVATE STRUCTURE S:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE S\n"
        "IMPLEMENT Show FOR S:\n"
        "\tPUBLIC FUNCTION show(SELF: S) RETURNS string:\n"
        "\t\tRETURN \"s\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT S\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "is missing method 'label'");
    expect_error(
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(SELF: SELF) RETURNS string\n"
        "END TRAIT Show\n"
        "PRIVATE STRUCTURE S:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE S\n"
        "IMPLEMENT Show FOR S:\n"
        "\tPUBLIC FUNCTION show(SELF: S) RETURNS string:\n"
        "\t\tRETURN \"s\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT S\n"
        "IMPLEMENT Show FOR S:\n"
        "\tPUBLIC FUNCTION show(SELF: S) RETURNS string:\n"
        "\t\tRETURN \"s2\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT S\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "duplicate implement of trait 'Show'");
    expect_error(
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(SELF: SELF) RETURNS string\n"
        "END TRAIT Show\n"
        "PRIVATE STRUCTURE S:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE S\n"
        "IMPLEMENT Show FOR S:\n"
        "\tPUBLIC FUNCTION show(SELF: S) RETURNS integer:\n"
        "\t\tRETURN 1\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT S\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "does not match the signature");
    expect_error(
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(SELF: SELF) RETURNS string\n"
        "END TRAIT Show\n"
        "PRIVATE STRUCTURE S:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE S\n"
        "IMPLEMENT Show FOR S:\n"
        "\tPUBLIC FUNCTION show(SELF: S) RETURNS string:\n"
        "\t\tRETURN \"s\"\n"
        "\tEND FUNCTION show\n"
        "\tPUBLIC FUNCTION extra(SELF: S) RETURNS integer:\n"
        "\t\tRETURN 1\n"
        "\tEND FUNCTION extra\n"
        "END IMPLEMENT S\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "is not declared in trait 'Show'");
    expect_error(
        "IMPLEMENT Add FOR integer:\n"
        "\tPUBLIC FUNCTION add(SELF: integer, other: integer) RETURNS integer:\n"
        "\t\tRETURN SELF + other\n"
        "\tEND FUNCTION add\n"
        "END IMPLEMENT integer\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "implement receiver must be a structure or enumeration type");
}

static void test_mutable_variable_self_trait_bound(void) {
    expect_output(
        "PRIVATE TRAIT Tick:\n"
        "\tPUBLIC FUNCTION tick(MUTABLE VARIABLE SELF: SELF) RETURNS integer\n"
        "END TRAIT Tick\n"
        "PRIVATE STRUCTURE Clock:\n"
        "\tPUBLIC FIELD n: integer\n"
        "END STRUCTURE Clock\n"
        "IMPLEMENT Tick FOR Clock:\n"
        "\tPUBLIC FUNCTION tick(MUTABLE VARIABLE SELF: Clock) RETURNS integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION tick\n"
        "END IMPLEMENT Clock\n"
        "PRIVATE GENERIC FUNCTION twice(MUTABLE VARIABLE value: T) WHERE T: Tick RETURNS integer:\n"
        "\tVARIABLE first: integer = value.tick()\n"
        "\tRETURN first + value.tick()\n"
        "END FUNCTION twice\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMUTABLE VARIABLE clock: Clock = NEW Clock(n: 10)\n"
        "\tprint(twice OF Clock(clock))\n"
        "END FUNCTION main\n",
        "23\n");
    expect_error(
        "PRIVATE TRAIT Tick:\n"
        "\tPUBLIC FUNCTION tick(MUTABLE VARIABLE SELF: SELF) RETURNS integer\n"
        "END TRAIT Tick\n"
        "PRIVATE STRUCTURE Clock:\n"
        "\tPUBLIC FIELD n: integer\n"
        "END STRUCTURE Clock\n"
        "IMPLEMENT Tick FOR Clock:\n"
        "\tPUBLIC FUNCTION tick(MUTABLE VARIABLE SELF: Clock) RETURNS integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION tick\n"
        "END IMPLEMENT Clock\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE clock: Clock = NEW Clock(n: 10)\n"
        "\tprint(clock.tick())\n"
        "END FUNCTION main\n",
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
