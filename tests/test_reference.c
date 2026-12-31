#include "freya/gc.h"
#include "freya/value.h"
#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

/* Reference binding: a binding property, not a type. A
   reference alias names the same place as its source, so
   mutation through either is visible through both, while a
   plain copy still copies. Mutable governs rebinding only. */

static void test_reference_alias_mutation_and_copy(void) {
    expect_output(
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE counter: Counter = NEW Counter(value: 1)\n"
        "\tMUTABLE VALUE VARIABLE copy: Counter = counter\n"
        "\tIMMUTABLE REFERENCE VARIABLE alias: Counter = counter\n"
        "\tIMMUTABLE REFERENCE VARIABLE second: Counter = counter\n"
        "\tBIND 41 TO alias.value\n"
        "\tprint(counter.value)\n"
        "\tprint(second.value)\n"
        "\tprint(copy.value)\n"
        "\tBIND NEW Counter(value: 7) TO counter\n"
        "\tprint(alias.value)\n"
        "\tprint(alias IDENTICAL TO counter)\n"
        "\tprint(alias IDENTICAL TO copy)\n"
        "END FUNCTION main\n",
        "41\n41\n1\n7\ntrue\nfalse\n");
}

static void test_reference_scalar_string_array_alias(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 1\n"
        "\tIMMUTABLE REFERENCE VARIABLE alias: integer = n\n"
        "\tBIND alias + 41 TO alias\n"
        "\tprint(n)\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, 2 END\n"
        "\tIMMUTABLE VALUE VARIABLE plain: ARRAY OF integer = xs\n"
        "\tIMMUTABLE REFERENCE VARIABLE xs_alias: ARRAY OF integer = xs\n"
        "\txs.push(3)\n"
        "\tprint(len(plain))\n"
        "\tprint(len(xs_alias))\n"
        "\txs_alias.push(4)\n"
        "\tprint(len(xs))\n"
        "\tMUTABLE VALUE VARIABLE s: string = \"a\"\n"
        "\tIMMUTABLE REFERENCE VARIABLE s_alias: string = s\n"
        "\tBIND s + \"b\" TO s\n"
        "\tprint(s_alias)\n"
        "\tBIND s_alias + \"c\" TO s_alias\n"
        "\tprint(s)\n"
        "END FUNCTION main\n",
        "42\n2\n3\n4\nab\nabc\n");
}

static void test_reference_mutable_rebind_detaches(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE a: integer = 1\n"
        "\tMUTABLE VALUE VARIABLE b: integer = 2\n"
        "\tMUTABLE REFERENCE VARIABLE alias: integer = a\n"
        "\tBIND alias + 10 TO alias\n"
        "\tprint(a)\n"
        "\tBIND b TO alias\n"
        "\tBIND alias + 20 TO alias\n"
        "\tprint(a)\n"
        "\tprint(b)\n"
        "\tprint(alias IDENTICAL TO a)\n"
        "\tprint(alias IDENTICAL TO b)\n"
        "END FUNCTION main\n",
        "11\n11\n22\nfalse\ntrue\n");
}

static void test_reference_plain_reference_rebind_rejected(void) {
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE a: integer = 1\n"
        "\tMUTABLE VALUE VARIABLE b: integer = 2\n"
        "\tIMMUTABLE REFERENCE VARIABLE alias: integer = a\n"
        "\tBIND b TO alias\n"
        "END FUNCTION main\n",
        "MUTABLE REFERENCE");
}

static void test_reference_temporary_and_immutable_sources_rejected(void) {
    expect_error(
        "PRIVATE FUNCTION make() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION make\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE fixed: integer = 1\n"
        "\tIMMUTABLE REFERENCE VARIABLE a: integer = fixed\n"
        "\tIMMUTABLE REFERENCE VARIABLE b: integer = make()\n"
        "\tIMMUTABLE REFERENCE VARIABLE c: integer = 3\n"
        "END FUNCTION main\n",
        "immutable");
}

static void test_reference_reference_named_identifier(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE reference: integer = 5\n"
        "\tBIND 6 TO reference\n"
        "\tprint(reference)\n"
        "END FUNCTION main\n",
        "6\n");
}

static void test_reference_parameter_copy_vs_reference(void) {
    expect_output(
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Counter\n"
        "PRIVATE FUNCTION bump_copy(MUTABLE VALUE counter: Counter) RETURNS IMMUTABLE VALUE void:\n"
        "\tBIND counter.value + 100 TO counter.value\n"
        "END FUNCTION bump_copy\n"
        "PRIVATE FUNCTION bump(IMMUTABLE REFERENCE counter: Counter) RETURNS IMMUTABLE VALUE void:\n"
        "\tBIND counter.value + 1 TO counter.value\n"
        "END FUNCTION bump\n"
        "PRIVATE FUNCTION rebind(MUTABLE REFERENCE counter: Counter, IMMUTABLE REFERENCE other: Counter) RETURNS IMMUTABLE VALUE void:\n"
        "\tBIND other TO counter\n"
        "\tBIND counter.value + 1000 TO counter.value\n"
        "END FUNCTION rebind\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE counter: Counter = NEW Counter(value: 1)\n"
        "\tMUTABLE VALUE VARIABLE other: Counter = NEW Counter(value: 2)\n"
        "\tbump_copy(counter)\n"
        "\tprint(counter.value)\n"
        "\tbump(counter)\n"
        "\tprint(counter.value)\n"
        "\trebind(counter, other)\n"
        "\tprint(counter.value)\n"
        "\tprint(other.value)\n"
        "END FUNCTION main\n",
        "1\n2\n2\n1002\n");
}

static void test_reference_temporary_argument_rejected(void) {
    expect_error(
        "PRIVATE FUNCTION bump(IMMUTABLE REFERENCE x: integer) RETURNS IMMUTABLE VALUE void:\n"
        "\tBIND x + 1 TO x\n"
        "END FUNCTION bump\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tbump(1)\n"
        "END FUNCTION main\n",
        "place");
}

static void test_reference_identity_equality(void) {
    expect_output(
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE a: Counter = NEW Counter(value: 1)\n"
        "\tMUTABLE VALUE VARIABLE b: Counter = NEW Counter(value: 1)\n"
        "\tIMMUTABLE REFERENCE VARIABLE alias: Counter = a\n"
        "\tprint(alias IDENTICAL TO a)\n"
        "\tprint(alias NOT IDENTICAL TO b)\n"
        "\tprint(alias IDENTICAL TO b)\n"
        "\tMUTABLE VALUE VARIABLE big: float = 1.0e308 * 10.0\n"
        "\tMUTABLE VALUE VARIABLE nan: float = big - big\n"
        "\tIMMUTABLE REFERENCE VARIABLE nan_alias: float = nan\n"
        "\tprint(nan_alias IDENTICAL TO nan)\n"
        "\tprint(nan EQUAL nan)\n"
        "END FUNCTION main\n",
        "true\ntrue\nfalse\ntrue\nfalse\n");
}

static void test_reference_field_graph_and_omitted(void) {
    expect_output(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD next: Maybe OF Node = None\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE tail: Node = NEW Node(value: 2)\n"
        "\tMUTABLE VALUE VARIABLE head: Node = NEW Node(value: 1, next: Some(tail))\n"
        "\tMATCH head.next:\n"
        "\t\tCASE Some(IMMUTABLE VALUE n):\n"
        "\t\t\tprint(n.value)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE other: Node = NEW Node(value: 3)\n"
        "\tBIND other.next TO head.next\n"
        "\tprint(head.next IDENTICAL TO other.next)\n"
        "\tBIND Some(NEW Node(value: 9)) TO other.next\n"
        "\tMATCH head.next:\n"
        "\t\tCASE Some(IMMUTABLE VALUE n):\n"
        "\t\t\tprint(n.value)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"still none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "2\ntrue\nstill none\n");
}

static void test_reference_plain_reference_field_rebind_rejected(void) {
    expect_error(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "\tPUBLIC IMMUTABLE REFERENCE FIELD next: Maybe OF Node\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE node: Node = NEW Node(value: 1, next: None)\n"
        "\tBIND None TO node.next\n"
        "END FUNCTION main\n",
        "MUTABLE REFERENCE");
}

static void test_reference_constructor_parameter_modes(void) {
    expect_output(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE CLASS Box:\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD held: Node\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE held: Node):\n"
        "\t\tBIND held TO SELF.held\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS Box\n"
        "PRIVATE CLASS AliasBox:\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD held: Node\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE REFERENCE held: Node):\n"
        "\t\tBIND held TO SELF.held\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS AliasBox\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE n: Node = NEW Node(value: 1)\n"
        "\tIMMUTABLE VALUE VARIABLE b: Box = NEW Box(n)\n"
        "\tBIND 2 TO n.value\n"
        "\tprint(b.held.value)\n"
        "\tIMMUTABLE VALUE VARIABLE a: AliasBox = NEW AliasBox(n)\n"
        "\tBIND 3 TO n.value\n"
        "\tprint(a.held.value)\n"
        "END FUNCTION main\n",
        "1\n3\n");
}

static void test_reference_pattern_destructuring_for(void) {
    expect_output(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD next: Maybe OF Node\n"
        "END STRUCTURE Node\n"
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF integer\n"
        "END STRUCTURE Holder\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE head: Node = NEW Node(value: 1, next: Some(NEW Node(value: 2, next: None)))\n"
        "\tMATCH head.next:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE n):\n"
        "\t\t\tBIND 99 TO n.value\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMATCH head.next:\n"
        "\t\tCASE Some(IMMUTABLE VALUE m):\n"
        "\t\t\tprint(m.value)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE pair: (Node, integer) = (NEW Node(value: 5, next: None), 2)\n"
        "\tVARIABLE (IMMUTABLE REFERENCE a: Node, IMMUTABLE VALUE b: integer) = pair\n"
        "\tBIND 6 TO a.value\n"
        "\tprint(pair.0.value)\n"
        "\tprint(b)\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, 2, 3 END\n"
        "\tFOR IMMUTABLE REFERENCE item: integer IN xs:\n"
        "\t\tBIND item + 10 TO item\n"
        "\tEND\n"
        "\tprint(xs AT 0 + xs AT 2)\n"
        "\tMUTABLE VALUE VARIABLE holder: Holder = NEW Holder(items: ARRAY 1, 2 END)\n"
        "\tFOR IMMUTABLE REFERENCE item: integer IN holder.items:\n"
        "\t\tBIND item + 10 TO item\n"
        "\tEND\n"
        "\tprint(holder.items AT 0 + holder.items AT 1)\n"
        "END FUNCTION main\n",
        "99\n6\n2\n24\n23\n");
}

static void test_reference_pattern_temporary_rejected(void) {
    expect_error(
        "PRIVATE FUNCTION make() RETURNS IMMUTABLE VALUE Maybe OF integer:\n"
        "\tRETURN Some(1)\n"
        "END FUNCTION make\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMATCH make():\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE n):\n"
        "\t\t\tprint(n)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "place");
}

static void test_reference_for_reference_non_array_rejected(void) {
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tFOR IMMUTABLE REFERENCE item: integer IN 0..3:\n"
        "\t\tprint(item)\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "array");
}

static void test_reference_return_reference(void) {
    expect_output(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD next: Maybe OF Node\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION next_ref(IMMUTABLE REFERENCE node: Node) RETURNS IMMUTABLE REFERENCE Maybe OF Node:\n"
        "\tRETURN node.next\n"
        "END FUNCTION next_ref\n"
        "PRIVATE FUNCTION local_ref() RETURNS IMMUTABLE REFERENCE integer:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 41\n"
        "\tRETURN n\n"
        "END FUNCTION local_ref\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE head: Node = NEW Node(value: 1, next: Some(NEW Node(value: 2, next: None)))\n"
        "\tIMMUTABLE REFERENCE VARIABLE slot: Maybe OF Node = next_ref(head)\n"
        "\tprint(slot IDENTICAL TO head.next)\n"
        "\tMATCH slot:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE n):\n"
        "\t\t\tBIND 99 TO n.value\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMATCH head.next:\n"
        "\t\tCASE Some(IMMUTABLE VALUE m):\n"
        "\t\t\tprint(m.value)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tIMMUTABLE REFERENCE VARIABLE escaped: integer = local_ref()\n"
        "\tBIND escaped + 1 TO escaped\n"
        "\tprint(escaped)\n"
        "END FUNCTION main\n",
        "true\n99\n42\n");
}

static void test_reference_capture_reference(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE a: integer = 1\n"
        "\tMUTABLE VALUE VARIABLE b: integer = 2\n"
        "\tMUTABLE REFERENCE VARIABLE alias: integer = a\n"
        "\tIMMUTABLE VALUE VARIABLE read: Function() RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE MUTABLE REFERENCE alias () RETURNS IMMUTABLE VALUE integer THEN alias\n"
        "\tBIND b TO alias\n"
        "\tprint(read())\n"
        "\tIMMUTABLE VALUE VARIABLE rebind: Function() RETURNS IMMUTABLE VALUE void = ANONYMOUS FUNCTION CAPTURE MUTABLE REFERENCE alias, MUTABLE VALUE a () RETURNS IMMUTABLE VALUE void:\n"
        "\t\tBIND a TO alias\n"
        "\tEND\n"
        "\trebind()\n"
        "\tBIND alias + 100 TO alias\n"
        "\tprint(a)\n"
        "\tprint(b)\n"
        "END FUNCTION main\n",
        "2\n101\n2\n");
}

static void test_reference_channel_snapshot(void) {
    expect_output(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD next: Maybe OF Node\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE head: Node = NEW Node(value: 1, next: Some(NEW Node(value: 2, next: None)))\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF Node = NEW Channel OF Node(capacity: unbounded)\n"
        "\tch.send(head)\n"
        "\tBIND 99 TO head.value\n"
        "\tMATCH ch.recv():\n"
        "\t\tCASE Some(IMMUTABLE VALUE got):\n"
        "\t\t\tprint(got.value)\n"
        "\t\t\tMATCH got.next:\n"
        "\t\t\t\tCASE Some(IMMUTABLE VALUE n):\n"
        "\t\t\t\t\tprint(n.value)\n"
        "\t\t\t\tEND\n"
        "\t\t\t\tCASE None:\n"
        "\t\t\t\t\tprint(\"none\")\n"
        "\t\t\t\tEND\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"empty\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "1\n2\n");
}

static void test_reference_overload_mode_only_rejected(void) {
    expect_error(
        "PRIVATE OVERLOAD FUNCTION take(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION take\n"
        "PRIVATE OVERLOAD FUNCTION take(IMMUTABLE REFERENCE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 2\n"
        "END FUNCTION take\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 1\n"
        "\tprint(take(n))\n"
        "END FUNCTION main\n",
        "reference mode");
}

static void test_reference_kind_allowlist(void) {
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE p: pointer = nullptr\n"
        "\tIMMUTABLE REFERENCE VARIABLE alias: pointer = p\n"
        "END FUNCTION main\n",
        "pointer");
}

static void test_reference_async_generator_reference(void) {
    expect_output(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT block_on_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION bump(IMMUTABLE REFERENCE x: integer) RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tAWAIT asynchronous::sleep(1)\n"
        "\tBIND x + 1 TO x\n"
        "END FUNCTION bump\n"
        "PRIVATE GENERATOR FUNCTION gen(IMMUTABLE REFERENCE x: integer) RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tYIELD x\n"
        "\tBIND x + 10 TO x\n"
        "\tYIELD x\n"
        "END FUNCTION gen\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 1\n"
        "\tAWAIT bump(n)\n"
        "\tprint(n)\n"
        "\tFOR IMMUTABLE VALUE v: integer IN gen(n):\n"
        "\t\tprint(v)\n"
        "\tEND\n"
        "\tprint(n)\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tblock_on_task(run())\n"
        "END FUNCTION main\n",
        "2\n2\n12\n12\n");
}

static void test_reference_array_element_promotion(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, 2, 3 END\n"
        "\tIMMUTABLE REFERENCE VARIABLE first: integer = xs AT 0\n"
        "\tBIND 10 TO xs AT 0\n"
        "\tprint(first)\n"
        "\tBIND first + 1 TO first\n"
        "\tprint(xs AT 0)\n"
        "\txs.push(4)\n"
        "\tprint(first)\n"
        "\tprint(xs AT 3)\n"
        "END FUNCTION main\n",
        "10\n11\n11\n4\n");
}

static void test_reference_reference_self_reentrancy(void) {
    expect_output(
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Counter\n"
        "IMPLEMENT Counter:\n"
        "\tPUBLIC FUNCTION bump(IMMUTABLE REFERENCE SELF: Counter) RETURNS IMMUTABLE VALUE void:\n"
        "\t\tBIND SELF.value + 1 TO SELF.value\n"
        "\t\tSELF.poke()\n"
        "\t\tprint(SELF.value)\n"
        "\tEND FUNCTION bump\n"
        "\tPUBLIC FUNCTION poke(MUTABLE VALUE SELF: Counter) RETURNS IMMUTABLE VALUE void:\n"
        "\t\tBIND SELF.value + 10 TO SELF.value\n"
        "\tEND FUNCTION poke\n"
        "END IMPLEMENT Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE c: Counter = NEW Counter(value: 1)\n"
        "\tc.bump()\n"
        "\tprint(c.value)\n"
        "END FUNCTION main\n",
        "12\n12\n");
}

static void test_reference_trait_mode_mismatch_rejected(void) {
    expect_error(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(IMMUTABLE REFERENCE SELF: SELF) RETURNS IMMUTABLE VALUE void\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Counter\n"
        "IMPLEMENT Bump FOR Counter:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Counter) RETURNS IMMUTABLE VALUE void:\n"
        "\t\tBIND SELF.value + 1 TO SELF.value\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE c: Counter = NEW Counter(value: 1)\n"
        "\tc.bump()\n"
        "END FUNCTION main\n",
        "reference");
}

static void test_reference_extern_reference_rejected(void) {
    expect_error(
        "PRIVATE UNSAFE FOREIGN FUNCTION labs(IMMUTABLE REFERENCE x: integer) RETURNS IMMUTABLE VALUE integer FROM LIBRARY \"c\" SYMBOL \"labs\"\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = -5\n"
        "\tprint(labs(n))\n"
        "END FUNCTION main\n",
        "reference");
}

static void test_reference_function_value_reference(void) {
    /* The Function type spells the mode: the matching type
       takes the function as a value and the call mutates the
       caller place; a VALUE function type is a different
       type and rejects it. */
    expect_output(
        "PRIVATE FUNCTION bump(IMMUTABLE REFERENCE x: integer) RETURNS IMMUTABLE VALUE void:\n"
        "\tBIND x + 1 TO x\n"
        "END FUNCTION bump\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE REFERENCE integer) RETURNS IMMUTABLE VALUE void = bump\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 41\n"
        "\tf(n)\n"
        "\tprint(n)\n"
        "END FUNCTION main\n",
        "42\n");
    expect_error(
        "PRIVATE FUNCTION bump(IMMUTABLE REFERENCE x: integer) RETURNS IMMUTABLE VALUE void:\n"
        "\tBIND x + 1 TO x\n"
        "END FUNCTION bump\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE void = bump\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 1\n"
        "\tf(n)\n"
        "END FUNCTION main\n",
        "type mismatch");
}

static void test_reference_reference_not_a_type(void) {
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 1\n"
        "\tIMMUTABLE VALUE VARIABLE alias: REFERENCE integer = n\n"
        "END FUNCTION main\n",
        "not a type");
}

static void test_reference_mutable_reference_self_rejected(void) {
    expect_error(
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Counter\n"
        "IMPLEMENT Counter:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE REFERENCE SELF: Counter) RETURNS IMMUTABLE VALUE void:\n"
        "\t\tBIND SELF.value + 1 TO SELF.value\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE c: Counter = NEW Counter(value: 1)\n"
        "\tc.bump()\n"
        "END FUNCTION main\n",
        "mutable reference self");
}

static void test_reference_ambiguous_mutable_destructuring_rejected(void) {
    expect_error(
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE pair: (Counter, integer) = (NEW Counter(value: 1), 2)\n"
        "\tMUTABLE VALUE VARIABLE (IMMUTABLE REFERENCE a: Counter, IMMUTABLE VALUE b: integer) = pair\n"
        "\tBIND 9 TO a.value\n"
        "END FUNCTION main\n",
        "destructuring declares the binding mode on each named binding");
}

static void test_reference_thread_spawn_reference_capture_rejected(void) {
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 1\n"
        "\tIMMUTABLE REFERENCE VARIABLE alias: integer = n\n"
        "\tIMMUTABLE VALUE VARIABLE handle: JoinHandle OF integer = thread_spawn(ANONYMOUS FUNCTION CAPTURE IMMUTABLE REFERENCE alias () RETURNS IMMUTABLE VALUE integer THEN alias)\n"
        "\tprint(handle.join())\n"
        "END FUNCTION main\n",
        "thread");
}

static void test_reference_property_setter_through_reference(void) {
    expect_output(
        "PRIVATE CLASS Counter:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE n: integer):\n"
        "\t\tBIND n TO SELF.n\n"
        "\tEND CONSTRUCTOR\n"
        "\tPUBLIC PROPERTY doubled:IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n * 2\n"
        "\tEND PROPERTY doubled\n"
        "\tPUBLIC PROPERTY doubled SET(IMMUTABLE VALUE value: integer):\n"
        "\t\tBIND value / 2 TO SELF.n\n"
        "\tEND PROPERTY doubled\n"
        "END CLASS Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE c: Counter = NEW Counter(10)\n"
        "\tIMMUTABLE REFERENCE VARIABLE alias: Counter = c\n"
        "\tBIND 50 TO alias.doubled\n"
        "\tprint(c.doubled)\n"
        "END FUNCTION main\n",
        "50\n");
}

static void test_reference_generic_reference(void) {
    expect_output(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n"
        "PRIVATE GENERIC FUNCTION set(IMMUTABLE REFERENCE x: Box OF T, IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE void:\n"
        "\tBIND value TO x.value\n"
        "END FUNCTION set\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE n: Box OF integer = NEW Box OF integer(value: 1)\n"
        "\tset OF integer(n, 42)\n"
        "\tprint(n.value)\n"
        "\tMUTABLE VALUE VARIABLE s: Box OF string = NEW Box OF string(value: \"a\")\n"
        "\tset OF string(s, \"b\")\n"
        "\tprint(s.value)\n"
        "END FUNCTION main\n",
        "42\nb\n");
}

static void test_reference_alias_after_scope_exit(void) {
    expect_output(
        "PRIVATE FUNCTION make() RETURNS IMMUTABLE VALUE Function() RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 41\n"
        "\tIMMUTABLE REFERENCE VARIABLE alias: integer = n\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE IMMUTABLE REFERENCE alias () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND alias + 1 TO alias\n"
        "\t\tRETURN alias\n"
        "\tEND\n"
        "END FUNCTION make\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function() RETURNS IMMUTABLE VALUE integer = make()\n"
        "\tprint(f())\n"
        "\tprint(f())\n"
        "END FUNCTION main\n",
        "42\n43\n");
}

static void test_reference_core_mutation_through_reference_field(void) {
    expect_output(
        "PRIVATE STRUCTURE Bag:\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD items: ARRAY OF integer\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD counts: Map OF string TO integer\n"
        "END STRUCTURE Bag\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE bag: Bag = NEW Bag(items: ARRAY 1, 2 END, counts: Map OF string TO integer { \"a\": 1 })\n"
        "\tbag.items.push(3)\n"
        "\tprint(len(bag.items))\n"
        "\tbag.counts.insert(\"b\", 2)\n"
        "\tprint(bag.counts.get(\"b\").value_or(0))\n"
        "END FUNCTION main\n",
        "3\n2\n");
}

static void test_reference_static_const_module_reference_rejected(void) {
    expect_error(
        "PRIVATE IMMUTABLE VALUE CONSTANT REFERENCE limit: integer = 1\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(limit)\n"
        "END FUNCTION main\n",
        "reference");
}

static void test_reference_field_cycle_collected(void) {
    size_t baseline = freya_runtime_live_objects();
    size_t collected_before = freya_gc_cycle_objects_collected();
    /* The promoted element cell sits on the cycle: the array
       holds the cell, the cell holds the node, and the node
       holds the array. The collector must traverse the
       reference cell and return live objects to baseline. */
    expect_output(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE nodes: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 7) END AS SHARED ARRAY OF Node\n"
        "\tIMMUTABLE REFERENCE VARIABLE alias: Node = nodes AT 0\n"
        "\tBIND nodes TO alias.items\n"
        "\tprint(nodes AT 0.items AT 0.value)\n"
        "\tprint(alias IDENTICAL TO nodes AT 0)\n"
        "END FUNCTION main\n",
        "7\ntrue\n");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline,
                                   freya_runtime_live_objects(),
                                   "reference cycle leaked");
    TEST_ASSERT_TRUE(freya_gc_cycle_objects_collected() >
                     collected_before);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_reference_alias_mutation_and_copy);
    RUN_TEST(test_reference_scalar_string_array_alias);
    RUN_TEST(test_reference_mutable_rebind_detaches);
    RUN_TEST(test_reference_plain_reference_rebind_rejected);
    RUN_TEST(test_reference_temporary_and_immutable_sources_rejected);
    RUN_TEST(test_reference_reference_named_identifier);
    RUN_TEST(test_reference_parameter_copy_vs_reference);
    RUN_TEST(test_reference_temporary_argument_rejected);
    RUN_TEST(test_reference_identity_equality);
    RUN_TEST(test_reference_field_graph_and_omitted);
    RUN_TEST(test_reference_plain_reference_field_rebind_rejected);
    RUN_TEST(test_reference_constructor_parameter_modes);
    RUN_TEST(test_reference_pattern_destructuring_for);
    RUN_TEST(test_reference_pattern_temporary_rejected);
    RUN_TEST(test_reference_for_reference_non_array_rejected);
    RUN_TEST(test_reference_return_reference);
    RUN_TEST(test_reference_capture_reference);
    RUN_TEST(test_reference_channel_snapshot);
    RUN_TEST(test_reference_overload_mode_only_rejected);
    RUN_TEST(test_reference_kind_allowlist);
    RUN_TEST(test_reference_async_generator_reference);
    RUN_TEST(test_reference_array_element_promotion);
    RUN_TEST(test_reference_reference_self_reentrancy);
    RUN_TEST(test_reference_trait_mode_mismatch_rejected);
    RUN_TEST(test_reference_extern_reference_rejected);
    RUN_TEST(test_reference_function_value_reference);
    RUN_TEST(test_reference_reference_not_a_type);
    RUN_TEST(test_reference_mutable_reference_self_rejected);
    RUN_TEST(test_reference_ambiguous_mutable_destructuring_rejected);
    RUN_TEST(test_reference_thread_spawn_reference_capture_rejected);
    RUN_TEST(test_reference_property_setter_through_reference);
    RUN_TEST(test_reference_generic_reference);
    RUN_TEST(test_reference_alias_after_scope_exit);
    RUN_TEST(test_reference_core_mutation_through_reference_field);
    RUN_TEST(test_reference_static_const_module_reference_rejected);
    RUN_TEST(test_reference_field_cycle_collected);
    return UNITY_END();
}
