#include "../test_util.h"
#include "unity.h"

/* Regression: reference binding edges found while landing the
   feature. An omitted reference field must take a fresh
   wrapped zero cell per instance (the compiler only emitted
   omitted-field zeros for constructor constructions, so a
   plain construction read an unwritten slot and crashed).
   Mutable reference self must be rejected on inherent
   implement methods too, not only class members. A
   destructured reference binding aliases the tuple element
   it names, with its mode written on that binding. */

void test_regression_159_reference_binding_edges(void) {
    expect_output(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD next: Maybe OF Node = None\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE x: Node = NEW Node(value: 9)\n"
        "\tMUTABLE VALUE VARIABLE y: Node = NEW Node(value: 9)\n"
        "\tBIND Some(NEW Node(value: 5, next: None)) TO x.next\n"
        "\tMATCH y.next:\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"fresh\")\n"
        "\t\tEND\n"
        "\t\tCASE Some(IMMUTABLE VALUE m):\n"
        "\t\t\tprint(m.value)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "fresh\n");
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
    expect_output(
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE pair: (Counter, integer) = (NEW Counter(value: 1), 2)\n"
        "\tVARIABLE (IMMUTABLE REFERENCE a: Counter, IMMUTABLE VALUE b: integer) = pair\n"
        "\tBIND 9 TO a.value\n"
        "\tprint(pair.0.value + b)\n"
        "END FUNCTION main\n",
        "11\n");
}
