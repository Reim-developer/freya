#include <stdio.h>
#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: trait-object conversion was implicit wherever a
   SHARED DYNAMIC type was expected, so boxing, upcasting, and
   the aliasing that follows were invisible at the site that
   caused them, and a concrete argument made a dynamic overload
   member viable. Conversion is now written with AS only:
   value AS SHARED DYNAMIC Trait boxes a concrete or bounded
   value once and copies alias the same object, a subtrait
   object upcasts to a supertrait view of the same object, and
   an iterable wraps as AS SHARED DYNAMIC Iterator OF T. Every
   expected-type context rejects the implicit form with a plain
   mismatch naming the expected and actual types, overload
   resolution is exact, and a user Convert implement cannot
   hijack the checker-recognized conversion. The teeth are
   behavioral in the VM and the JIT: restoring the implicit
   argument coercion makes the argument cases below compile. */

static void expect_both_modes(const char *source,
                              const char *expected) {
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status, vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, vm.output);
}

static void expect_plain_error(const char *source,
                               const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle), result.diagnostics);
    /* No migration hint for the removed implicit form. */
    TEST_ASSERT_NULL(strstr(result.diagnostics, "instead"));
    TEST_ASSERT_NULL(
        strstr(result.diagnostics, "write 'AS"));
}

static const char *head =
    "FROM std IMPORT typing\n"
    "PRIVATE TRAIT Show:\n"
    "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
    "END TRAIT Show\n"
    "PRIVATE TRAIT Named: Show:\n"
    "\tPUBLIC FUNCTION name(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
    "END TRAIT Named\n"
    "PRIVATE TRAIT Other:\n"
    "\tPUBLIC FUNCTION other(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
    "END TRAIT Other\n"
    "PRIVATE STRUCTURE Counter:\n"
    "\tPUBLIC MUTABLE VALUE FIELD n: integer\n"
    "END STRUCTURE Counter\n"
    "IMPLEMENT Show FOR Counter:\n"
    "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Counter) RETURNS IMMUTABLE VALUE string:\n"
    "\t\tRETURN \"counter\"\n"
    "\tEND FUNCTION show\n"
    "END IMPLEMENT Counter\n"
    "IMPLEMENT Named FOR Counter:\n"
    "\tPUBLIC FUNCTION name(IMMUTABLE VALUE SELF: Counter) RETURNS IMMUTABLE VALUE string:\n"
    "\t\tRETURN \"named\"\n"
    "\tEND FUNCTION name\n"
    "END IMPLEMENT Counter\n"
    "PRIVATE STRUCTURE Plain:\n"
    "\tPUBLIC MUTABLE VALUE FIELD n: integer\n"
    "END STRUCTURE Plain\n"
    "PRIVATE ENUMERATION Boxed:\n"
    "\tShown(SHARED DYNAMIC Show)\n"
    "\tEmpty\n"
    "END ENUMERATION Boxed\n"
    "PRIVATE STRUCTURE Holder:\n"
    "\tPUBLIC MUTABLE VALUE FIELD shown: SHARED DYNAMIC Show\n"
    "END STRUCTURE Holder\n"
    "PRIVATE CLASS Slot:\n"
    "\tPRIVATE MUTABLE VALUE FIELD shown: SHARED DYNAMIC Show\n"
    "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE shown: SHARED DYNAMIC Show):\n"
    "\t\tBIND shown TO SELF.shown\n"
    "\tEND CONSTRUCTOR\n"
    "\tPUBLIC PROPERTY shown_value: IMMUTABLE VALUE SHARED DYNAMIC Show:\n"
    "\t\tRETURN SELF.shown\n"
    "\tEND PROPERTY shown_value\n"
    "\tPUBLIC PROPERTY shown_value SET(IMMUTABLE VALUE value: SHARED DYNAMIC Show):\n"
    "\t\tBIND value TO SELF.shown\n"
    "\tEND PROPERTY shown_value\n"
    "\tPUBLIC STATIC FUNCTION make(IMMUTABLE VALUE shown: SHARED DYNAMIC Show) RETURNS IMMUTABLE VALUE string:\n"
    "\t\tRETURN shown.show()\n"
    "\tEND FUNCTION make\n"
    "\tPUBLIC FUNCTION take(IMMUTABLE VALUE SELF: SELF, IMMUTABLE VALUE shown: SHARED DYNAMIC Show) RETURNS IMMUTABLE VALUE string:\n"
    "\t\tRETURN shown.show()\n"
    "\tEND FUNCTION take\n"
    "END CLASS Slot\n"
    "PRIVATE FUNCTION take_show(IMMUTABLE VALUE shown: SHARED DYNAMIC Show) RETURNS IMMUTABLE VALUE string:\n"
    "\tRETURN shown.show()\n"
    "END FUNCTION take_show\n"
    "PRIVATE FUNCTION take_many(IMMUTABLE VALUE shown: SHARED DYNAMIC Show...) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN len(shown)\n"
    "END FUNCTION take_many\n"
    "PRIVATE GENERIC FUNCTION identity(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:\n"
    "\tRETURN value\n"
    "END FUNCTION identity\n"
    "PRIVATE OVERLOAD FUNCTION pick(IMMUTABLE VALUE value: SHARED DYNAMIC Show) RETURNS IMMUTABLE VALUE string:\n"
    "\tRETURN \"show\"\n"
    "END FUNCTION pick\n"
    "PRIVATE OVERLOAD FUNCTION pick(IMMUTABLE VALUE value: SHARED DYNAMIC Named) RETURNS IMMUTABLE VALUE string:\n"
    "\tRETURN \"named\"\n"
    "END FUNCTION pick\n";

static void expect_head_error(const char *rest,
                              const char *needle) {
    char source[16384];
    snprintf(source, sizeof source, "%s%s", head, rest);
    expect_plain_error(source, needle);
}

void test_regression_245_explicit_dynamic_coercion(void) {
    static const char *success_first =
        "FROM std IMPORT typing\n"
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "PRIVATE TRAIT Named: Show:\n"
        "\tPUBLIC FUNCTION name(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Named\n"
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Counter\n"
        "IMPLEMENT Show FOR Counter:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Counter) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"counter{SELF.n}\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT Counter\n"
        "IMPLEMENT Named FOR Counter:\n"
        "\tPUBLIC FUNCTION name(IMMUTABLE VALUE SELF: Counter) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"named{SELF.n}\"\n"
        "\tEND FUNCTION name\n"
        "END IMPLEMENT Counter\n"
        "IMPLEMENT Bump FOR Counter:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Counter) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Counter\n"
        "PRIVATE STRUCTURE Countdown:\n"
        "\tPUBLIC MUTABLE VALUE FIELD current: integer\n"
        "END STRUCTURE Countdown\n"
        "IMPLEMENT Iterator OF integer FOR Countdown:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: Countdown) RETURNS IMMUTABLE VALUE Maybe OF integer:\n"
        "\t\tIF SELF.current LESS THAN OR EQUAL 0:\n"
        "\t\t\tRETURN None\n"
        "\t\t  END\n"
        "\t\tIMMUTABLE VALUE VARIABLE value: integer = SELF.current\n"
        "\t\tBIND SELF.current - 1 TO SELF.current\n"
        "\t\tRETURN Some(value)\n"
        "\tEND FUNCTION next\n"
        "END IMPLEMENT Countdown\n"
        "PRIVATE ENUMERATION Boxed:\n"
        "\tShown(SHARED DYNAMIC Show)\n"
        "\tEmpty\n"
        "END ENUMERATION Boxed\n"
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD shown: SHARED DYNAMIC Show\n"
        "END STRUCTURE Holder\n"
        "PRIVATE CLASS Slot:\n"
        "\tPRIVATE MUTABLE VALUE FIELD shown: SHARED DYNAMIC Show\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE shown: SHARED DYNAMIC Show):\n"
        "\t\tBIND shown TO SELF.shown\n"
        "\tEND CONSTRUCTOR\n"
        "\tPUBLIC PROPERTY shown_value: IMMUTABLE VALUE SHARED DYNAMIC Show:\n"
        "\t\tRETURN SELF.shown\n"
        "\tEND PROPERTY shown_value\n"
        "\tPUBLIC PROPERTY shown_value SET(IMMUTABLE VALUE value: SHARED DYNAMIC Show):\n"
        "\t\tBIND value TO SELF.shown\n"
        "\tEND PROPERTY shown_value\n"
        "\tPUBLIC STATIC FUNCTION make(IMMUTABLE VALUE shown: SHARED DYNAMIC Show) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN shown.show()\n"
        "\tEND FUNCTION make\n"
        "\tPUBLIC FUNCTION take(IMMUTABLE VALUE SELF: SELF, IMMUTABLE VALUE shown: SHARED DYNAMIC Show) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN shown.show()\n"
        "\tEND FUNCTION take\n"
        "END CLASS Slot\n"
        "PRIVATE GENERIC FUNCTION boxed(IMMUTABLE VALUE value: T) WHERE T: Show RETURNS IMMUTABLE VALUE SHARED DYNAMIC Show:\n"
        "\tRETURN value AS SHARED DYNAMIC Show\n"
        "END FUNCTION boxed\n"
        "PRIVATE GENERIC FUNCTION identity(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN value\n"
        "END FUNCTION identity\n"
        "PRIVATE FUNCTION take_show(IMMUTABLE VALUE shown: SHARED DYNAMIC Show) RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN shown.show()\n"
        "END FUNCTION take_show\n"
        "PRIVATE OVERLOAD FUNCTION describe(IMMUTABLE VALUE value: Counter) RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"concrete\"\n"
        "END FUNCTION describe\n"
        "PRIVATE OVERLOAD FUNCTION describe(IMMUTABLE VALUE value: SHARED DYNAMIC Show) RETURNS IMMUTABLE VALUE string:\n";
    static const char *success_second =
        "\tRETURN \"dynamic\"\n"
        "END FUNCTION describe\n"
        "PRIVATE GENERATOR FUNCTION gen() RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tYIELD 10\n"
        "\tYIELD 20\n"
        "END FUNCTION gen\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n";
    static const char *success_third =
        "\tMUTABLE VALUE VARIABLE counter: Counter = NEW Counter(n: 1)\n"
        "\tMUTABLE VALUE VARIABLE shown: SHARED DYNAMIC Bump = counter AS SHARED DYNAMIC Bump\n"
        "\tMUTABLE VALUE VARIABLE alias: SHARED DYNAMIC Bump = shown\n"
        "\tprint(alias.bump())\n"
        "\tprint(shown.bump())\n"
        "\tprint(counter.n)\n"
        "\tIMMUTABLE VALUE VARIABLE named: SHARED DYNAMIC Named = NEW Counter(n: 5) AS SHARED DYNAMIC Named\n"
        "\tIMMUTABLE VALUE VARIABLE up: SHARED DYNAMIC Show = named AS SHARED DYNAMIC Show\n"
        "\tprint(up.show())\n"
        "\tprint(named.name())\n"
        "\tprint((NEW Counter(n: 6) AS SHARED DYNAMIC Named AS SHARED DYNAMIC Show).show())\n"
        "\tprint(boxed OF Counter(NEW Counter(n: 7)).show())\n"
        "\tprint(take_show(NEW Counter(n: 8) AS SHARED DYNAMIC Show))\n"
        "\tprint(describe(counter))\n"
        "\tprint(describe(counter AS SHARED DYNAMIC Show))\n"
        "\tIMMUTABLE VALUE VARIABLE items: ARRAY OF (SHARED DYNAMIC Show) = ARRAY NEW Counter(n: 9) AS SHARED DYNAMIC Show, boxed OF Counter(NEW Counter(n: 10)) END\n"
        "\tprint(items AT 0.show())\n"
        "\tprint(items AT 1.show())\n"
        "\tIMMUTABLE VALUE VARIABLE table: Map OF string TO (SHARED DYNAMIC Show) = Map OF string TO (SHARED DYNAMIC Show) { \"a\": NEW Counter(n: 11) AS SHARED DYNAMIC Show }\n"
        "\tprint(table.get(\"a\").value_or(NEW Counter(n: 0) AS SHARED DYNAMIC Show).show())\n"
        "\tIMMUTABLE VALUE VARIABLE chosen: SHARED DYNAMIC Show = CHOOSE NEW Counter(n: 12) AS SHARED DYNAMIC Show WHEN TRUE OTHERWISE NEW Counter(n: 13) AS SHARED DYNAMIC Show\n"
        "\tprint(chosen.show())\n"
        "\tIMMUTABLE VALUE VARIABLE matched: SHARED DYNAMIC Show = MATCH TRUE { CASE TRUE THEN NEW Counter(n: 14) AS SHARED DYNAMIC Show, CASE FALSE THEN NEW Counter(n: 15) AS SHARED DYNAMIC Show }\n"
        "\tprint(matched.show())\n"
        "\tIMMUTABLE VALUE VARIABLE payload: Boxed = Boxed::Shown(NEW Counter(n: 16) AS SHARED DYNAMIC Show)\n"
        "\tMATCH payload:\n"
        "\t\tCASE Shown(IMMUTABLE VALUE inner):\n"
        "\t\t\tprint(inner.show())\n"
        "\t\t  END\n"
        "\t\tCASE Empty:\n"
        "\t\t\tprint(\"empty\")\n"
        "\t\t  END\n"
        "\t  END\n"
        "\tIMMUTABLE VALUE VARIABLE holder: Holder = NEW Holder(shown: NEW Counter(n: 17) AS SHARED DYNAMIC Show)\n"
        "\tprint(holder.shown.show())\n"
        "\tMUTABLE VALUE VARIABLE slot: Slot = NEW Slot(NEW Counter(n: 18) AS SHARED DYNAMIC Show)\n"
        "\tprint(slot.shown_value.show())\n"
        "\tBIND NEW Counter(n: 19) AS SHARED DYNAMIC Show TO slot.shown_value\n"
        "\tprint(slot.shown_value.show())\n"
        "\tprint(slot.take(NEW Counter(n: 20) AS SHARED DYNAMIC Show))\n"
        "\tprint(Slot::make(NEW Counter(n: 21) AS SHARED DYNAMIC Show))\n"
        "\tMUTABLE VALUE VARIABLE rebound: SHARED DYNAMIC Show = NEW Counter(n: 22) AS SHARED DYNAMIC Show\n"
        "\tBIND NEW Counter(n: 23) AS SHARED DYNAMIC Show TO rebound\n"
        "\tprint(rebound.show())\n"
        "\tprint(identity OF (SHARED DYNAMIC Show)(NEW Counter(n: 24) AS SHARED DYNAMIC Show).show())\n"
        "\tMUTABLE VALUE VARIABLE it: SHARED DYNAMIC Iterator OF integer = NEW Countdown(current: 2) AS SHARED DYNAMIC Iterator OF integer\n"
        "\tFOR IMMUTABLE VALUE n: integer IN it:\n"
        "\t\tprint(n)\n"
        "\t  END\n"
        "\tMUTABLE VALUE VARIABLE from_array: SHARED DYNAMIC Iterator OF integer = ARRAY 3, 4 END AS SHARED DYNAMIC Iterator OF integer\n"
        "\tprint(from_array.collect() AT 1)\n"
        "\tMUTABLE VALUE VARIABLE from_range: SHARED DYNAMIC Iterator OF integer = 5..7 AS SHARED DYNAMIC Iterator OF integer\n"
        "\tprint(from_range.collect() AT 0)\n"
        "\tMUTABLE VALUE VARIABLE from_gen: SHARED DYNAMIC Iterator OF integer = gen() AS SHARED DYNAMIC Iterator OF integer\n"
        "\tprint(from_gen.collect() AT 1)\n"
        "\tMUTABLE VALUE VARIABLE empty_it: SHARED DYNAMIC Iterator OF integer = ARRAY END AS SHARED DYNAMIC Iterator OF integer\n"
        "\tprint(len(empty_it.collect()))\n";
    static const char *success_fourth =
        "\tIMMUTABLE VALUE VARIABLE channel: Channel OF (SHARED DYNAMIC Show) = NEW Channel OF (SHARED DYNAMIC Show)(capacity: unbounded)\n"
        "\tprint(channel.send(NEW Counter(n: 25) AS SHARED DYNAMIC Show))\n"
        "\tprint(channel.recv().value_or(NEW Counter(n: 0) AS SHARED DYNAMIC Show).show())\n"
        "\tSELECT:\n"
        "\t\tCASE IMMUTABLE VALUE ok = channel.send(NEW Counter(n: 26) AS SHARED DYNAMIC Show):\n"
        "\t\t\tprint(ok)\n"
        "\t\t  END\n"
        "\t\tDEFAULT:\n"
        "\t\t\tprint(\"blocked\")\n"
        "\t\t  END\n"
        "\t  END\n"
        "\tprint(channel.recv().value_or(NEW Counter(n: 0) AS SHARED DYNAMIC Show).show())\n"
        "\tMUTABLE VALUE VARIABLE aliased: SHARED DYNAMIC Show = NEW Counter(n: 27) AS SHARED DYNAMIC Show\n"
        "\tIMMUTABLE REFERENCE VARIABLE reference_alias: SHARED DYNAMIC Show = aliased\n"
        "\tprint(reference_alias.show())\n"
        "END FUNCTION main\n";
    char success[16384];
    snprintf(success, sizeof success, "%s%s%s%s",
             success_first, success_second, success_third,
             success_fourth);
    expect_both_modes(
        success,
        "2\n3\n1\ncounter5\nnamed5\ncounter6\ncounter7\ncounter8\nconcrete\ndynamic\ncounter9\ncounter10\ncounter11\ncounter12\ncounter14\ncounter16\ncounter17\ncounter18\ncounter19\ncounter20\ncounter21\ncounter23\ncounter24\n2\n1\n4\n5\n20\n0\ntrue\ncounter25\ntrue\ncounter26\ncounter27\n");

    /* Implicit conversion is rejected at every context. */
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: SHARED DYNAMIC Show = NEW Counter(n: 1)\n"
        "\tprint(x.show())\n"
        "END FUNCTION main\n",
        "initializer type mismatch: expected SHARED DYNAMIC Show, found Counter");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE x: SHARED DYNAMIC Show = NEW Counter(n: 1) AS SHARED DYNAMIC Show\n"
        "\tBIND NEW Counter(n: 2) TO x\n"
        "\tprint(x.show())\n"
        "END FUNCTION main\n",
        "assignment type mismatch: expected SHARED DYNAMIC Show, found Counter");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(take_show(NEW Counter(n: 1)))\n"
        "END FUNCTION main\n",
        "argument type mismatch: expected SHARED DYNAMIC Show, found Counter");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(take_many(NEW Counter(n: 1)))\n"
        "END FUNCTION main\n",
        "argument type mismatch: expected SHARED DYNAMIC Show, found Counter");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE slot: Slot = NEW Slot(NEW Counter(n: 1) AS SHARED DYNAMIC Show)\n"
        "\tprint(slot.take(NEW Counter(n: 1)))\n"
        "END FUNCTION main\n",
        "argument type mismatch: expected SHARED DYNAMIC Show, found Counter");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(Slot::make(NEW Counter(n: 1)))\n"
        "END FUNCTION main\n",
        "argument type mismatch: expected SHARED DYNAMIC Show, found Counter");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE slot: Slot = NEW Slot(NEW Counter(n: 1))\n"
        "\tprint(slot.shown_value.show())\n"
        "END FUNCTION main\n",
        "expected SHARED DYNAMIC Show, found Counter");
    expect_head_error(
        "PRIVATE FUNCTION make_show() RETURNS IMMUTABLE VALUE SHARED DYNAMIC Show:\n\tRETURN NEW Counter(n: 1)\nEND FUNCTION make_show\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(make_show().show())\n"
        "END FUNCTION main\n",
        "return type mismatch: expected SHARED DYNAMIC Show, found Counter");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: SHARED DYNAMIC Show = CHOOSE NEW Counter(n: 1) WHEN TRUE OTHERWISE NEW Counter(n: 2) AS SHARED DYNAMIC Show\n"
        "\tprint(x.show())\n"
        "END FUNCTION main\n",
        "expected SHARED DYNAMIC Show, found Counter");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: SHARED DYNAMIC Show = MATCH TRUE { CASE TRUE THEN NEW Counter(n: 1), CASE FALSE THEN NEW Counter(n: 2) AS SHARED DYNAMIC Show }\n"
        "\tprint(x.show())\n"
        "END FUNCTION main\n",
        "expected SHARED DYNAMIC Show, found Counter");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: Boxed = Boxed::Shown(NEW Counter(n: 1))\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "variant payload type mismatch: expected SHARED DYNAMIC Show, found Counter");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: ARRAY OF (SHARED DYNAMIC Show) = ARRAY NEW Counter(n: 1) END\n"
        "\tprint(x AT 0.show())\n"
        "END FUNCTION main\n",
        "array element type mismatch: expected SHARED DYNAMIC Show, found Counter");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: Map OF string TO (SHARED DYNAMIC Show) = Map OF string TO (SHARED DYNAMIC Show) { \"a\": NEW Counter(n: 1) }\n"
        "\tprint(len(x))\n"
        "END FUNCTION main\n",
        "map value type mismatch: expected SHARED DYNAMIC Show, found Counter");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: Set OF (SHARED DYNAMIC Show) = Set OF (SHARED DYNAMIC Show) { NEW Counter(n: 1) }\n"
        "\tprint(len(x))\n"
        "END FUNCTION main\n",
        "set element type mismatch: expected SHARED DYNAMIC Show, found Counter");
    expect_head_error(
        "PRIVATE STRUCTURE BadHolder:\n\tPUBLIC MUTABLE VALUE FIELD shown: SHARED DYNAMIC Show = NEW Counter(n: 1)\nEND STRUCTURE BadHolder\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "field initializer type mismatch: expected SHARED DYNAMIC Show, found Counter");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE holder: Holder = NEW Holder(shown: NEW Counter(n: 1))\n"
        "\tprint(holder.shown.show())\n"
        "END FUNCTION main\n",
        "expected SHARED DYNAMIC Show, found Counter");
    expect_head_error(
        "PRIVATE FUNCTION with_default(IMMUTABLE VALUE shown: SHARED DYNAMIC Iterator OF integer = ARRAY END) RETURNS IMMUTABLE VALUE integer:\n\tRETURN 1\nEND FUNCTION with_default\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(with_default())\n"
        "END FUNCTION main\n",
        "default value for parameter 'shown' has the wrong type");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(pick(NEW Counter(n: 1)))\n"
        "END FUNCTION main\n",
        "no overload of 'pick' matches the argument types");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(identity OF (SHARED DYNAMIC Show)(NEW Counter(n: 1)).show())\n"
        "END FUNCTION main\n",
        "argument type mismatch: expected SHARED DYNAMIC Show, found Counter");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: Maybe OF (SHARED DYNAMIC Show) = Some(NEW Counter(n: 1))\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "variant payload type mismatch: expected SHARED DYNAMIC Show, found Counter");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE slot: Slot = NEW Slot(NEW Counter(n: 1) AS SHARED DYNAMIC Show)\n"
        "\tBIND NEW Counter(n: 2) TO slot.shown_value\n"
        "\tprint(slot.shown_value.show())\n"
        "END FUNCTION main\n",
        "argument type mismatch: expected SHARED DYNAMIC Show, found Counter");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE channel: Channel OF (SHARED DYNAMIC Show) = NEW Channel OF (SHARED DYNAMIC Show)(capacity: unbounded)\n"
        "\tprint(channel.send(NEW Counter(n: 1)))\n"
        "END FUNCTION main\n",
        "expected SHARED DYNAMIC Show, found Counter");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE channel: Channel OF (SHARED DYNAMIC Show) = NEW Channel OF (SHARED DYNAMIC Show)(capacity: unbounded)\n"
        "\tSELECT:\n"
        "\t\tCASE IMMUTABLE VALUE ok = channel.send(NEW Counter(n: 1)):\n"
        "\t\t\tprint(ok)\n"
        "\t\t  END\n"
        "\t\tDEFAULT:\n"
        "\t\t\tprint(\"blocked\")\n"
        "\t\t  END\n"
        "\t  END\n"
        "END FUNCTION main\n",
        "select send type mismatch: expected SHARED DYNAMIC Show, found Counter");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE pair: (SHARED DYNAMIC Show, integer) = (NEW Counter(n: 1), 2)\n"
        "\tprint(pair.1)\n"
        "END FUNCTION main\n",
        "expected (SHARED DYNAMIC Show, integer), found (Counter, integer)");
    expect_head_error(
        "PRIVATE GENERIC FUNCTION implicit_boxed(IMMUTABLE VALUE value: T) WHERE T: Show RETURNS IMMUTABLE VALUE SHARED DYNAMIC Show:\n\tRETURN value\nEND FUNCTION implicit_boxed\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(implicit_boxed OF Counter(NEW Counter(n: 1)).show())\n"
        "END FUNCTION main\n",
        "return type mismatch: expected SHARED DYNAMIC Show, found T");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE named: SHARED DYNAMIC Named = NEW Counter(n: 1) AS SHARED DYNAMIC Named\n"
        "\tIMMUTABLE VALUE VARIABLE shown: SHARED DYNAMIC Show = named\n"
        "\tprint(shown.show())\n"
        "END FUNCTION main\n",
        "initializer type mismatch: expected SHARED DYNAMIC Show, found SHARED DYNAMIC Named");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE it: SHARED DYNAMIC Iterator OF integer = ARRAY 1, 2 END\n"
        "\tprint(len(it.collect()))\n"
        "END FUNCTION main\n",
        "initializer type mismatch: expected SHARED DYNAMIC Iterator OF integer, found ARRAY OF integer");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: SHARED DYNAMIC Show = NEW Counter(n: 1) AS SHARED DYNAMIC Show\n"
        "\tIMMUTABLE VALUE VARIABLE y: SHARED DYNAMIC Show = x AS SHARED DYNAMIC Show\n"
        "\tprint(y.show())\n"
        "END FUNCTION main\n",
        "conversion from SHARED DYNAMIC Show to itself is redundant");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: SHARED DYNAMIC Other = NEW Counter(n: 1) AS SHARED DYNAMIC Other\n"
        "\tprint(x.other())\n"
        "END FUNCTION main\n",
        "does not implement trait Other");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: SHARED DYNAMIC Show = NEW Plain(n: 1) AS SHARED DYNAMIC Show\n"
        "\tprint(x.show())\n"
        "END FUNCTION main\n",
        "type Plain does not implement trait Show");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE named: SHARED DYNAMIC Named = NEW Counter(n: 1) AS SHARED DYNAMIC Named\n"
        "\tIMMUTABLE VALUE VARIABLE other: SHARED DYNAMIC Other = named AS SHARED DYNAMIC Other\n"
        "\tprint(other.other())\n"
        "END FUNCTION main\n",
        "is not a supertrait of Named");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE it: SHARED DYNAMIC Iterator OF integer = ARRAY \"a\" END AS SHARED DYNAMIC Iterator OF integer\n"
        "\tprint(len(it.collect()))\n"
        "END FUNCTION main\n",
        "it iterates string, not integer");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: SHARED DYNAMIC Eq = NEW Counter(n: 1) AS SHARED DYNAMIC Eq\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "SHARED DYNAMIC Eq is not allowed");
    expect_head_error(
        "PRIVATE GENERIC FUNCTION unbounded(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE SHARED DYNAMIC Show:\n\tRETURN value AS SHARED DYNAMIC Show\nEND FUNCTION unbounded\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(unbounded OF Counter(NEW Counter(n: 1)).show())\n"
        "END FUNCTION main\n",
        "is not bounded by Show");
    expect_head_error(
        "IMPLEMENT typing::Convert OF (SHARED DYNAMIC Show) FOR Plain:\n\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Plain) RETURNS IMMUTABLE VALUE SHARED DYNAMIC Show:\n\t\tRETURN NEW Counter(n: 1) AS SHARED DYNAMIC Show\n\tEND FUNCTION convert\nEND IMPLEMENT Plain\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: SHARED DYNAMIC Show = NEW Plain(n: 1) AS SHARED DYNAMIC Show\n"
        "\tprint(x.show())\n"
        "END FUNCTION main\n",
        "type Plain does not implement trait Show");
    expect_head_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE counter: Counter = NEW Counter(n: 1)\n"
        "\tIMMUTABLE REFERENCE VARIABLE x: SHARED DYNAMIC Show = counter AS SHARED DYNAMIC Show\n"
        "\tprint(x.show())\n"
        "END FUNCTION main\n",
        "cannot convert to SHARED DYNAMIC Show in reference context");
    expect_head_error(
        "PRIVATE FUNCTION take_ref(IMMUTABLE REFERENCE shown: SHARED DYNAMIC Show) RETURNS IMMUTABLE VALUE string:\n\tRETURN shown.show()\nEND FUNCTION take_ref\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE counter: Counter = NEW Counter(n: 1)\n"
        "\tprint(take_ref(counter AS SHARED DYNAMIC Show))\n"
        "END FUNCTION main\n",
        "cannot convert to SHARED DYNAMIC Show in reference context");
}
