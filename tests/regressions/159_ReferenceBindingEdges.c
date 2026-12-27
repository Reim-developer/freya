#include "../test_util.h"
#include "unity.h"

/* Regression: reference binding edges found while landing the
   feature. An omitted reference field must take a fresh
   wrapped zero cell per instance (the compiler only emitted
   omitted-field zeros for constructor constructions, so a
   plain construction read an unwritten slot and crashed).
   Mutable reference self must be rejected on inherent
   implement methods too, not only class members. Mutable
   destructuring with a reference binding is ambiguous and
   must be rejected instead of guessed. */

void test_regression_159_reference_binding_edges(void) {
    expect_output(
        "private structure Node:\n"
        "\tpublic field value: integer\n"
        "\tpublic mutable reference field next: Option<Node>\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable x: Node = new Node(value: 9)\n"
        "\tmutable variable y: Node = new Node(value: 9)\n"
        "\tx.next = Some(new Node(value: 5, next: None))\n"
        "\tmatch y.next:\n"
        "\t\tcase None:\n"
        "\t\t\tprint(\"fresh\")\n"
        "\t\tend\n"
        "\t\tcase Some(m):\n"
        "\t\t\tprint(m.value)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "fresh\n");
    expect_error(
        "private structure Counter:\n"
        "\tpublic field value: integer\n"
        "end\n"
        "implement Counter:\n"
        "\tpublic function bump(mutable reference self: Counter) "
        "returns void:\n"
        "\t\tself.value += 1\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable c: Counter = new Counter(value: 1)\n"
        "\tc.bump()\n"
        "end\n",
        "mutable reference self");
    expect_error(
        "private structure Counter:\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable pair: (Counter, integer) = "
        "(new Counter(value: 1), 2)\n"
        "\tmutable variable (reference a: Counter, b: integer) = "
        "pair\n"
        "\ta.value = 9\n"
        "end\n",
        "ambiguous");
}
