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
        "private structure Counter:\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable counter: Counter = new Counter(value: 1)\n"
        "\tmutable variable copy: Counter = counter\n"
        "\treference variable alias: Counter = counter\n"
        "\treference variable second: Counter = counter\n"
        "\talias.value = 41\n"
        "\tprint(counter.value)\n"
        "\tprint(second.value)\n"
        "\tprint(copy.value)\n"
        "\tcounter = new Counter(value: 7)\n"
        "\tprint(alias.value)\n"
        "\tprint(alias == counter)\n"
        "\tprint(alias == copy)\n"
        "end\n",
        "41\n41\n1\n7\ntrue\nfalse\n");
}

static void test_reference_scalar_string_array_alias(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tmutable variable n: integer = 1\n"
        "\treference variable alias: integer = n\n"
        "\talias += 41\n"
        "\tprint(n)\n"
        "\tmutable variable xs: integer[] = [1, 2]\n"
        "\tvariable plain: integer[] = xs\n"
        "\treference variable xs_alias: integer[] = xs\n"
        "\txs.push(3)\n"
        "\tprint(len(plain))\n"
        "\tprint(len(xs_alias))\n"
        "\txs_alias.push(4)\n"
        "\tprint(len(xs))\n"
        "\tmutable variable s: string = \"a\"\n"
        "\treference variable s_alias: string = s\n"
        "\ts += \"b\"\n"
        "\tprint(s_alias)\n"
        "\ts_alias += \"c\"\n"
        "\tprint(s)\n"
        "end\n",
        "42\n2\n3\n4\nab\nabc\n");
}

static void test_reference_mutable_rebind_detaches(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tmutable variable a: integer = 1\n"
        "\tmutable variable b: integer = 2\n"
        "\tmutable reference variable alias: integer = a\n"
        "\talias += 10\n"
        "\tprint(a)\n"
        "\talias = b\n"
        "\talias += 20\n"
        "\tprint(a)\n"
        "\tprint(b)\n"
        "\tprint(alias == a)\n"
        "\tprint(alias == b)\n"
        "end\n",
        "11\n11\n22\nfalse\ntrue\n");
}

static void test_reference_plain_reference_rebind_rejected(void) {
    expect_error(
        "private function main() returns void:\n"
        "\tmutable variable a: integer = 1\n"
        "\tmutable variable b: integer = 2\n"
        "\treference variable alias: integer = a\n"
        "\talias = b\n"
        "end\n",
        "mutable reference");
}

static void test_reference_temporary_and_immutable_sources_rejected(void) {
    expect_error(
        "private function make() returns integer:\n"
        "\treturn 1\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable fixed: integer = 1\n"
        "\treference variable a: integer = fixed\n"
        "\treference variable b: integer = make()\n"
        "\treference variable c: integer = 3\n"
        "end\n",
        "immutable");
}

static void test_reference_reference_named_identifier(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tmutable variable reference: integer = 5\n"
        "\treference = 6\n"
        "\tprint(reference)\n"
        "end\n",
        "6\n");
}

static void test_reference_parameter_copy_vs_reference(void) {
    expect_output(
        "private structure Counter:\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private function bump_copy(mutable variable counter: Counter) returns void:\n"
        "\tcounter.value += 100\n"
        "end\n"
        "private function bump(reference counter: Counter) returns void:\n"
        "\tcounter.value += 1\n"
        "end\n"
        "private function rebind(mutable reference counter: Counter, reference other: Counter) returns void:\n"
        "\tcounter = other\n"
        "\tcounter.value += 1000\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable counter: Counter = new Counter(value: 1)\n"
        "\tmutable variable other: Counter = new Counter(value: 2)\n"
        "\tbump_copy(counter)\n"
        "\tprint(counter.value)\n"
        "\tbump(counter)\n"
        "\tprint(counter.value)\n"
        "\trebind(counter, other)\n"
        "\tprint(counter.value)\n"
        "\tprint(other.value)\n"
        "end\n",
        "1\n2\n2\n1002\n");
}

static void test_reference_temporary_argument_rejected(void) {
    expect_error(
        "private function bump(reference x: integer) returns void:\n"
        "\tx += 1\n"
        "end\n"
        "private function main() returns void:\n"
        "\tbump(1)\n"
        "end\n",
        "place");
}

static void test_reference_identity_equality(void) {
    expect_output(
        "private structure Counter:\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable a: Counter = new Counter(value: 1)\n"
        "\tmutable variable b: Counter = new Counter(value: 1)\n"
        "\treference variable alias: Counter = a\n"
        "\tprint(alias == a)\n"
        "\tprint(alias != b)\n"
        "\tprint(alias == b)\n"
        "\tmutable variable big: float = 1.0e308 * 10.0\n"
        "\tmutable variable nan: float = big - big\n"
        "\treference variable nan_alias: float = nan\n"
        "\tprint(nan_alias == nan)\n"
        "\tprint(nan == nan)\n"
        "end\n",
        "true\ntrue\nfalse\ntrue\nfalse\n");
}

static void test_reference_field_graph_and_omitted(void) {
    expect_output(
        "private structure Node:\n"
        "\tpublic field value: integer\n"
        "\tpublic mutable reference field next: Option<Node>\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable tail: Node = new Node(value: 2)\n"
        "\tmutable variable head: Node = new Node(value: 1, next: Some(tail))\n"
        "\tmatch head.next:\n"
        "\t\tcase Some(n):\n"
        "\t\t\tprint(n.value)\n"
        "\t\tend\n"
        "\t\tcase None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tend\n"
        "\tend\n"
        "\tmutable variable other: Node = new Node(value: 3)\n"
        "\thead.next = other.next\n"
        "\tprint(head.next == other.next)\n"
        "\tother.next = Some(new Node(value: 9))\n"
        "\tmatch head.next:\n"
        "\t\tcase Some(n):\n"
        "\t\t\tprint(n.value)\n"
        "\t\tend\n"
        "\t\tcase None:\n"
        "\t\t\tprint(\"still none\")\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "2\ntrue\nstill none\n");
}

static void test_reference_plain_reference_field_rebind_rejected(void) {
    expect_error(
        "private structure Node:\n"
        "\tpublic field value: integer\n"
        "\tpublic reference field next: Option<Node>\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable node: Node = new Node(value: 1, next: None)\n"
        "\tnode.next = None\n"
        "end\n",
        "mutable reference");
}

static void test_reference_constructor_parameter_modes(void) {
    expect_output(
        "private structure Node:\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private class Box:\n"
        "\tpublic mutable reference field held: Node\n"
        "\tpublic constructor(held: Node)\n"
        "end\n"
        "private class AliasBox:\n"
        "\tpublic mutable reference field held: Node\n"
        "\tpublic constructor(reference held: Node)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable n: Node = new Node(value: 1)\n"
        "\tvariable b: Box = new Box(n)\n"
        "\tn.value = 2\n"
        "\tprint(b.held.value)\n"
        "\tvariable a: AliasBox = new AliasBox(n)\n"
        "\tn.value = 3\n"
        "\tprint(a.held.value)\n"
        "end\n",
        "1\n3\n");
}

static void test_reference_pattern_destructuring_for(void) {
    expect_output(
        "private structure Node:\n"
        "\tpublic field value: integer\n"
        "\tpublic mutable reference field next: Option<Node>\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable head: Node = new Node(value: 1, next: Some(new Node(value: 2, next: None)))\n"
        "\tmatch head.next:\n"
        "\t\tcase Some(reference n):\n"
        "\t\t\tn.value = 99\n"
        "\t\tend\n"
        "\t\tcase None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tend\n"
        "\tend\n"
        "\tmatch head.next:\n"
        "\t\tcase Some(m):\n"
        "\t\t\tprint(m.value)\n"
        "\t\tend\n"
        "\t\tcase None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tend\n"
        "\tend\n"
        "\tmutable variable pair: (Node, integer) = (new Node(value: 5, next: None), 2)\n"
        "\tvariable (reference a: Node, b: integer) = pair\n"
        "\ta.value = 6\n"
        "\tprint(pair.0.value)\n"
        "\tprint(b)\n"
        "\tmutable variable xs: integer[] = [1, 2, 3]\n"
        "\tfor reference item: integer in xs:\n"
        "\t\titem += 10\n"
        "\tend\n"
        "\tprint(xs[0] + xs[2])\n"
        "end\n",
        "99\n6\n2\n24\n");
}

static void test_reference_pattern_temporary_rejected(void) {
    expect_error(
        "private function make() returns Option<integer>:\n"
        "\treturn Some(1)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmatch make():\n"
        "\t\tcase Some(reference n):\n"
        "\t\t\tprint(n)\n"
        "\t\tend\n"
        "\t\tcase None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "place");
}

static void test_reference_for_reference_non_array_rejected(void) {
    expect_error(
        "private function main() returns void:\n"
        "\tfor reference item: integer in 0..3:\n"
        "\t\tprint(item)\n"
        "\tend\n"
        "end\n",
        "array");
}

static void test_reference_return_reference(void) {
    expect_output(
        "private structure Node:\n"
        "\tpublic field value: integer\n"
        "\tpublic mutable reference field next: Option<Node>\n"
        "end\n"
        "private function next_ref(reference node: Node) returns reference Option<Node>:\n"
        "\treturn node.next\n"
        "end\n"
        "private function local_ref() returns reference integer:\n"
        "\tmutable variable n: integer = 41\n"
        "\treturn n\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable head: Node = new Node(value: 1, next: Some(new Node(value: 2, next: None)))\n"
        "\treference variable slot: Option<Node> = next_ref(head)\n"
        "\tprint(slot == head.next)\n"
        "\tmatch slot:\n"
        "\t\tcase Some(reference n):\n"
        "\t\t\tn.value = 99\n"
        "\t\tend\n"
        "\t\tcase None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tend\n"
        "\tend\n"
        "\tmatch head.next:\n"
        "\t\tcase Some(m):\n"
        "\t\t\tprint(m.value)\n"
        "\t\tend\n"
        "\t\tcase None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tend\n"
        "\tend\n"
        "\treference variable escaped: integer = local_ref()\n"
        "\tescaped += 1\n"
        "\tprint(escaped)\n"
        "end\n",
        "true\n99\n42\n");
}

static void test_reference_capture_reference(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tmutable variable a: integer = 1\n"
        "\tmutable variable b: integer = 2\n"
        "\tmutable reference variable alias: integer = a\n"
        "\tvariable read: Function() returns integer = anonymous function [capture alias] () returns integer => alias\n"
        "\talias = b\n"
        "\tprint(read())\n"
        "\tvariable rebind: Function() returns void = anonymous function [capture alias, a] () returns void:\n"
        "\t\talias = a\n"
        "\tend\n"
        "\trebind()\n"
        "\talias += 100\n"
        "\tprint(a)\n"
        "\tprint(b)\n"
        "end\n",
        "2\n101\n2\n");
}

static void test_reference_channel_snapshot(void) {
    expect_output(
        "private structure Node:\n"
        "\tpublic field value: integer\n"
        "\tpublic mutable reference field next: Option<Node>\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable head: Node = new Node(value: 1, next: Some(new Node(value: 2, next: None)))\n"
        "\tvariable ch: Channel<Node> = new Channel<Node>(capacity: unbounded)\n"
        "\tch.send(head)\n"
        "\thead.value = 99\n"
        "\tmatch ch.recv():\n"
        "\t\tcase Some(got):\n"
        "\t\t\tprint(got.value)\n"
        "\t\t\tmatch got.next:\n"
        "\t\t\t\tcase Some(n):\n"
        "\t\t\t\t\tprint(n.value)\n"
        "\t\t\t\tend\n"
        "\t\t\t\tcase None:\n"
        "\t\t\t\t\tprint(\"none\")\n"
        "\t\t\t\tend\n"
        "\t\t\tend\n"
        "\t\tend\n"
        "\t\tcase None:\n"
        "\t\t\tprint(\"empty\")\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "1\n2\n");
}

static void test_reference_overload_mode_only_rejected(void) {
    expect_error(
        "private overload function take(x: integer) returns integer:\n"
        "\treturn 1\n"
        "end\n"
        "private overload function take(reference x: integer) returns integer:\n"
        "\treturn 2\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable n: integer = 1\n"
        "\tprint(take(n))\n"
        "end\n",
        "reference mode");
}

static void test_reference_kind_allowlist(void) {
    expect_error(
        "private function main() returns void:\n"
        "\tmutable variable p: pointer = nullptr\n"
        "\treference variable alias: pointer = p\n"
        "end\n",
        "pointer");
}

static void test_reference_async_generator_reference(void) {
    expect_output(
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function bump(reference x: integer) returns Future<void>:\n"
        "\tawait asynchronous::sleep(1)\n"
        "\tx += 1\n"
        "end\n"
        "private generator function gen(reference x: integer) returns Iterator<integer>:\n"
        "\tyield x\n"
        "\tx += 10\n"
        "\tyield x\n"
        "end\n"
        "private asynchronous function run() returns Future<void>:\n"
        "\tmutable variable n: integer = 1\n"
        "\tawait bump(n)\n"
        "\tprint(n)\n"
        "\tfor v: integer in gen(n):\n"
        "\t\tprint(v)\n"
        "\tend\n"
        "\tprint(n)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tblock_on(run())\n"
        "end\n",
        "2\n2\n12\n12\n");
}

static void test_reference_array_element_promotion(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tmutable variable xs: integer[] = [1, 2, 3]\n"
        "\treference variable first: integer = xs[0]\n"
        "\txs[0] = 10\n"
        "\tprint(first)\n"
        "\tfirst += 1\n"
        "\tprint(xs[0])\n"
        "\txs.push(4)\n"
        "\tprint(first)\n"
        "\tprint(xs[3])\n"
        "end\n",
        "10\n11\n11\n4\n");
}

static void test_reference_reference_self_reentrancy(void) {
    expect_output(
        "private structure Counter:\n"
        "\tpublic field value: integer\n"
        "end\n"
        "implement Counter:\n"
        "\tpublic function bump(reference self: Counter) returns void:\n"
        "\t\tself.value += 1\n"
        "\t\tself.poke()\n"
        "\t\tprint(self.value)\n"
        "\tend\n"
        "\tpublic function poke(mutable variable self: Counter) returns void:\n"
        "\t\tself.value += 10\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable c: Counter = new Counter(value: 1)\n"
        "\tc.bump()\n"
        "\tprint(c.value)\n"
        "end\n",
        "12\n12\n");
}

static void test_reference_trait_mode_mismatch_rejected(void) {
    expect_error(
        "private trait Bump:\n"
        "\tpublic function bump(reference self: Self) returns void\n"
        "end\n"
        "private structure Counter:\n"
        "\tpublic field value: integer\n"
        "end\n"
        "implement Bump for Counter:\n"
        "\tpublic function bump(mutable variable self: Counter) returns void:\n"
        "\t\tself.value += 1\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable c: Counter = new Counter(value: 1)\n"
        "\tc.bump()\n"
        "end\n",
        "reference");
}

static void test_reference_extern_reference_rejected(void) {
    expect_error(
        "private unsafe foreign function labs(reference x: integer) returns integer from library \"c\" symbol \"labs\"\n"
        "private function main() returns void:\n"
        "\tmutable variable n: integer = -5\n"
        "\tprint(labs(n))\n"
        "end\n",
        "reference");
}

static void test_reference_function_value_reference_rejected(void) {
    expect_error(
        "private function bump(reference x: integer) returns void:\n"
        "\tx += 1\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable f: Function(integer) returns void = bump\n"
        "\tmutable variable n: integer = 1\n"
        "\tf(n)\n"
        "end\n",
        "reference");
}

static void test_reference_reference_not_a_type(void) {
    expect_error(
        "private function main() returns void:\n"
        "\tmutable variable n: integer = 1\n"
        "\tvariable alias: reference integer = n\n"
        "end\n",
        "not a type");
}

static void test_reference_mutable_reference_self_rejected(void) {
    expect_error(
        "private structure Counter:\n"
        "\tpublic field value: integer\n"
        "end\n"
        "implement Counter:\n"
        "\tpublic function bump(mutable reference self: Counter) returns void:\n"
        "\t\tself.value += 1\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable c: Counter = new Counter(value: 1)\n"
        "\tc.bump()\n"
        "end\n",
        "mutable reference self");
}

static void test_reference_ambiguous_mutable_destructuring_rejected(void) {
    expect_error(
        "private structure Counter:\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable pair: (Counter, integer) = (new Counter(value: 1), 2)\n"
        "\tmutable variable (reference a: Counter, b: integer) = pair\n"
        "\ta.value = 9\n"
        "end\n",
        "ambiguous");
}

static void test_reference_thread_spawn_reference_capture_rejected(void) {
    expect_error(
        "private function main() returns void:\n"
        "\tmutable variable n: integer = 1\n"
        "\treference variable alias: integer = n\n"
        "\tvariable handle: JoinHandle<integer> = thread_spawn(anonymous function [capture alias] () returns integer => alias)\n"
        "\tprint(handle.join())\n"
        "end\n",
        "thread");
}

static void test_reference_property_setter_through_reference(void) {
    expect_output(
        "private class Counter:\n"
        "\tprivate field n: integer\n"
        "\tpublic constructor(n: integer):\n"
        "\t\tself.n = n\n"
        "\tend\n"
        "\tpublic property doubled: integer:\n"
        "\t\treturn self.n * 2\n"
        "\tend\n"
        "\tpublic property doubled set(value: integer):\n"
        "\t\tself.n = value / 2\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable c: Counter = new Counter(10)\n"
        "\treference variable alias: Counter = c\n"
        "\talias.doubled = 50\n"
        "\tprint(c.doubled)\n"
        "end\n",
        "50\n");
}

static void test_reference_generic_reference(void) {
    expect_output(
        "import std::typing from std as typing\n" "private generic structure Box where T: typing::AnyType:\n"
        "\tpublic field value: T\n"
        "end\n"
        "private generic function set(reference x: Box<T>, value: T) where T: typing::AnyType returns void:\n"
        "\tx.value = value\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable n: Box<integer> = new Box<integer>(value: 1)\n"
        "\tset<integer>(n, 42)\n"
        "\tprint(n.value)\n"
        "\tmutable variable s: Box<string> = new Box<string>(value: \"a\")\n"
        "\tset<string>(s, \"b\")\n"
        "\tprint(s.value)\n"
        "end\n",
        "42\nb\n");
}

static void test_reference_alias_after_scope_exit(void) {
    expect_output(
        "private function make() returns Function() returns integer:\n"
        "\tmutable variable n: integer = 41\n"
        "\treference variable alias: integer = n\n"
        "\treturn anonymous function [capture alias] () returns integer:\n"
        "\t\talias += 1\n"
        "\t\treturn alias\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable f: Function() returns integer = make()\n"
        "\tprint(f())\n"
        "\tprint(f())\n"
        "end\n",
        "42\n43\n");
}

static void test_reference_core_mutation_through_reference_field(void) {
    expect_output(
        "private structure Bag:\n"
        "\tpublic mutable reference field items: integer[]\n"
        "\tpublic mutable reference field counts: Map<string, integer>\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable bag: Bag = new Bag(items: [1, 2], counts: Map<string, integer> { \"a\": 1 })\n"
        "\tbag.items.push(3)\n"
        "\tprint(len(bag.items))\n"
        "\tbag.counts.insert(\"b\", 2)\n"
        "\tprint(bag.counts.get(\"b\").value_or(0))\n"
        "end\n",
        "3\n2\n");
}

static void test_reference_static_const_module_reference_rejected(void) {
    expect_error(
        "private constant reference limit: integer = 1\n"
        "private function main() returns void:\n"
        "\tprint(limit)\n"
        "end\n",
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
        "private structure Node:\n"
        "\tpublic field items: Node[]\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable nodes: Node[] = "
        "[new Node(items: [], value: 7)]\n"
        "\treference variable alias: Node = nodes[0]\n"
        "\talias.items = nodes\n"
        "\tprint(nodes[0].items[0].value)\n"
        "\tprint(alias == nodes[0])\n"
        "end\n",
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
    RUN_TEST(test_reference_function_value_reference_rejected);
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
