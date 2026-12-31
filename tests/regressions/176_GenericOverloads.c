#include <stdio.h>
#include "unity.h"
#include "../test_util.h"

/* Regression: generic overload members are usable end to
   end. A free call without type arguments selects only
   non-generic members and a call with type arguments only
   generic members of that arity; parameter scoring uses the
   substituted types, including exact dynamic arguments and
   deferred arguments. Method sets match a generic receiver
   pattern against a concrete receiver and take combined
   implement-first type arguments; a static set on a generic
   class keeps the class type arguments for
   monomorphization. A function value is selected by its
   substituted expected type. Alpha-equivalent members are
   duplicates regardless of bounds, return type, or
   asynchronous form, and a bound-only difference is a
   duplicate. Ambiguity and no-match diagnostics name the
   generic candidates, and a lone applicable candidate that
   fails its bounds reports the bound. */

void test_regression_176_generic_overloads(void) {
    const char *decls =
        "FROM std IMPORT typing\n"
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "PRIVATE STRUCTURE Vec:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Vec\n"
        "IMPLEMENT Show FOR Vec:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Vec) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"vec\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT Vec\n"
        "PRIVATE OVERLOAD FUNCTION render(IMMUTABLE VALUE value: integer) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"plain integer\"\n"
        "END FUNCTION render\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION render(IMMUTABLE VALUE value: T) "
        "WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"generic\"\n"
        "END FUNCTION render\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION render"
        "(IMMUTABLE VALUE value: ARRAY OF T) WHERE T: typing::AnyType "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"generic array\"\n"
        "END FUNCTION render\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION pick(IMMUTABLE VALUE value: T, "
        "IMMUTABLE VALUE shown: SHARED DYNAMIC Show) WHERE T: typing::AnyType "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"dynamic\"\n"
        "END FUNCTION pick\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION pick(IMMUTABLE VALUE value: T, "
        "IMMUTABLE VALUE other: Vec) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"exact\"\n"
        "END FUNCTION pick\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION choose(IMMUTABLE VALUE value: T, "
        "IMMUTABLE VALUE maybe: Maybe OF T) WHERE T: typing::AnyType "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"maybe\"\n"
        "END FUNCTION choose\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION choose(IMMUTABLE VALUE value: T, "
        "IMMUTABLE VALUE items: ARRAY OF T) WHERE T: typing::AnyType "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"array\"\n"
        "END FUNCTION choose\n"
        "PRIVATE GENERIC CLASS Box WHERE T: typing::AnyType:\n"
        "\tPRIVATE MUTABLE VALUE FIELD value: T\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE value: T):\n"
        "\t\tBIND value TO SELF.value\n"
        "\tEND CONSTRUCTOR\n"
        "\tPUBLIC OVERLOAD FUNCTION get(IMMUTABLE VALUE SELF: SELF, "
        "IMMUTABLE VALUE key: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN key\n"
        "\tEND FUNCTION get\n"
        "\tPUBLIC OVERLOAD FUNCTION get(IMMUTABLE VALUE SELF: SELF, "
        "IMMUTABLE VALUE key: string) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN len(key)\n"
        "\tEND FUNCTION get\n"
        "\tPUBLIC GENERIC OVERLOAD FUNCTION show(IMMUTABLE VALUE SELF: SELF, "
        "IMMUTABLE VALUE value: U) WHERE U: typing::AnyType RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"show generic\"\n"
        "\tEND FUNCTION show\n"
        "\tPUBLIC GENERIC OVERLOAD FUNCTION show(IMMUTABLE VALUE SELF: SELF, "
        "IMMUTABLE VALUE value: ARRAY OF U) WHERE U: typing::AnyType "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"show array\"\n"
        "\tEND FUNCTION show\n"
        "\tPUBLIC STATIC OVERLOAD FUNCTION make(IMMUTABLE VALUE value: T) "
        "RETURNS IMMUTABLE VALUE Box OF T:\n"
        "\t\tRETURN NEW Box OF T(value)\n"
        "\tEND FUNCTION make\n"
        "\tPUBLIC STATIC OVERLOAD FUNCTION make"
        "(IMMUTABLE VALUE value: ARRAY OF T) RETURNS IMMUTABLE VALUE Box OF (ARRAY OF T):\n"
        "\t\tRETURN NEW Box OF (ARRAY OF T)(value)\n"
        "\tEND FUNCTION make\n"
        "END CLASS Box\n"
        ;
    const char *decls2 =
        "PRIVATE GENERIC STRUCTURE Duo "
        "WHERE T: typing::AnyType, U: typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD first: T\n"
        "\tPUBLIC MUTABLE VALUE FIELD second: U\n"
        "END STRUCTURE Duo\n"
        "GENERIC IMPLEMENT Duo OF T AND U "
        "WHERE T: typing::AnyType, U: typing::AnyType:\n"
        "\tPUBLIC OVERLOAD FUNCTION pick(IMMUTABLE VALUE SELF: Duo OF T AND U, "
        "IMMUTABLE VALUE key: T) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"first\"\n"
        "\tEND FUNCTION pick\n"
        "\tPUBLIC OVERLOAD FUNCTION pick(IMMUTABLE VALUE SELF: Duo OF T AND U, "
        "IMMUTABLE VALUE key: U) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"second\"\n"
        "\tEND FUNCTION pick\n"
        "END IMPLEMENT Duo\n"
        "PRIVATE GENERIC STRUCTURE Wrap "
        "WHERE T: typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Wrap\n"
        "GENERIC IMPLEMENT Wrap OF T "
        "WHERE T: typing::AnyType:\n"
        "\tPUBLIC OVERLOAD FUNCTION get(IMMUTABLE VALUE SELF: Wrap OF T, "
        "IMMUTABLE VALUE key: T) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"generic receiver\"\n"
        "\tEND FUNCTION get\n"
        "\tPUBLIC OVERLOAD FUNCTION get(IMMUTABLE VALUE SELF: Wrap OF T, "
        "IMMUTABLE VALUE key: boolean) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"generic boolean\"\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT Wrap\n"
        "IMPLEMENT Wrap OF integer:\n"
        "\tPUBLIC OVERLOAD FUNCTION get"
        "(IMMUTABLE VALUE SELF: Wrap OF integer, IMMUTABLE VALUE key: string) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"concrete receiver\"\n"
        "\tEND FUNCTION get\n"
        "\tPUBLIC OVERLOAD FUNCTION get"
        "(IMMUTABLE VALUE SELF: Wrap OF integer, IMMUTABLE VALUE key: float) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"concrete float\"\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT Wrap\n"
        "PRIVATE OVERLOAD ASYNCHRONOUS FUNCTION fetch"
        "(IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE Future OF string:\n"
        "\tRETURN \"plain fetch\"\n"
        "END FUNCTION fetch\n"
        "PRIVATE GENERIC OVERLOAD ASYNCHRONOUS FUNCTION fetch"
        "(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType "
        "RETURNS IMMUTABLE VALUE Future OF string:\n"
        "\tRETURN \"generic fetch\"\n"
        "END FUNCTION fetch\n"
        "PRIVATE OVERLOAD GENERATOR FUNCTION seq"
        "(IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE Iterator OF string:\n"
        "\tYIELD \"plain seq\"\n"
        "END FUNCTION seq\n"
        "PRIVATE GENERIC OVERLOAD GENERATOR FUNCTION seq"
        "(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType "
        "RETURNS IMMUTABLE VALUE Iterator OF string:\n"
        "\tYIELD \"generic seq\"\n"
        "END FUNCTION seq\n";
    const char *main_body =
        "FROM std::asynchronous IMPORT block_on_task\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(render(1))\n"
        "\tprint(render OF integer(1))\n"
        "\tprint(render OF string(\"x\"))\n"
        "\tprint(render OF integer(ARRAY 1, 2 END))\n"
        "\tIMMUTABLE VALUE VARIABLE v: Vec = NEW Vec(x: 1)\n"
        "\tprint(pick OF integer(1, v))\n"
        "\tIMMUTABLE VALUE VARIABLE shown: SHARED DYNAMIC Show = v AS SHARED DYNAMIC Show\n"
        "\tprint(pick OF integer(1, shown))\n"
        "\tprint(choose OF integer(1, None))\n"
        "\tprint(choose OF integer(1, ARRAY END))\n"
        "\tIMMUTABLE VALUE VARIABLE box: Box OF integer = "
        "NEW Box OF integer(41)\n"
        "\tprint(box.get(7))\n"
        "\tprint(box.get(\"abcd\"))\n"
        "\tprint(box.get OF integer(8))\n"
        "\tprint(box.show OF integer AND string(\"x\"))\n"
        "\tprint(box.show OF integer AND integer"
        "(ARRAY 1 END))\n"
        "\tIMMUTABLE VALUE VARIABLE made: Box OF integer = "
        "Box::make OF integer(9)\n"
        "\tprint(made.get(1))\n"
        "\tIMMUTABLE VALUE VARIABLE made_array: Box OF (ARRAY OF integer) = "
        "Box::make OF integer(ARRAY 1, 2 END)\n"
        "\tprint(made_array.get(\"abc\"))\n"
        "\tIMMUTABLE VALUE VARIABLE duo: Duo OF integer AND string = "
        "NEW Duo OF integer AND string(first: 1, "
        "second: \"x\")\n"
        "\tprint(duo.pick(1))\n"
        "\tprint(duo.pick(\"x\"))\n"
        "\tprint(duo.pick OF integer AND string(2))\n"
        "\tIMMUTABLE VALUE VARIABLE wrap_int: Wrap OF integer = "
        "NEW Wrap OF integer(value: 1)\n"
        "\tprint(wrap_int.get(1))\n"
        "\tprint(wrap_int.get(\"x\"))\n"
        "\tprint(wrap_int.get(TRUE))\n"
        "\tIMMUTABLE VALUE VARIABLE wrap_str: Wrap OF string = "
        "NEW Wrap OF string(value: \"x\")\n"
        "\tprint(wrap_str.get(\"x\"))\n"
        "\tIMMUTABLE VALUE VARIABLE plain_value: Function(IMMUTABLE VALUE integer) "
        "RETURNS IMMUTABLE VALUE string = render\n"
        "\tprint(plain_value(1))\n"
        "\tIMMUTABLE VALUE VARIABLE generic_value: Function(IMMUTABLE VALUE string) "
        "RETURNS IMMUTABLE VALUE string = render OF string\n"
        "\tprint(generic_value(\"x\"))\n"
        "\tIMMUTABLE VALUE VARIABLE generic_int: Function(IMMUTABLE VALUE integer) "
        "RETURNS IMMUTABLE VALUE string = render OF integer\n"
        "\tprint(generic_int(1))\n"
        "\tprint(block_on_task(fetch(1)))\n"
        "\tprint(block_on_task(fetch OF string(\"x\")))\n"
        "\tFOR IMMUTABLE VALUE item: string IN seq(1):\n"
        "\t\tprint(item)\n"
        "\tEND\n"
        "\tFOR IMMUTABLE VALUE item: string IN seq OF string(\"x\"):\n"
        "\t\tprint(item)\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 200:\n"
        "\t\tBIND total + len(render OF integer(i)) "
        "TO total\n"
        "\t\tBIND total + len(box.show OF integer AND "
        "string(\"x\")) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n";
    char program[16384];
    snprintf(program, sizeof(program), "%s%s%s", decls,
             decls2, main_body);
    RunResult vm = run_source_options(program, 0, 1);
    RunResult jit = run_source_options(program, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status,
                                  vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "plain integer\ngeneric\ngeneric\ngeneric array\n"
        "exact\ndynamic\nmaybe\narray\n7\n4\n8\n"
        "show generic\nshow array\n1\n3\nfirst\nsecond\n"
        "first\ngeneric receiver\nconcrete receiver\n"
        "generic boolean\ngeneric receiver\nplain integer\n"
        "generic\ngeneric\nplain fetch\ngeneric fetch\n"
        "plain seq\ngeneric seq\n3800\n",
        vm.output);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);

    /* Alpha-equivalent members duplicate regardless of
       bounds, return type, and asynchronous form. */
    expect_error(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION f(IMMUTABLE VALUE x: T) "
        "WHERE T: Ord RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION f\n"
        "PRIVATE GENERIC OVERLOAD ASYNCHRONOUS FUNCTION f"
        "(IMMUTABLE VALUE x: U) WHERE U: typing::AnyType "
        "RETURNS IMMUTABLE VALUE Future OF string:\n"
        "\tRETURN \"s\"\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f OF integer(1))\n"
        "END FUNCTION main\n",
        "duplicates the parameter types");
    /* A bound-only difference is a duplicate. */
    expect_error(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION f(IMMUTABLE VALUE x: integer) "
        "WHERE T: Ord RETURNS IMMUTABLE VALUE Maybe OF T:\n"
        "\tRETURN None\n"
        "END FUNCTION f\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION f(IMMUTABLE VALUE x: integer) "
        "WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE Maybe OF T:\n"
        "\tRETURN None\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f OF integer(1).value_or(0))\n"
        "END FUNCTION main\n",
        "duplicates the parameter types");
    /* Ambiguity lists the generic candidates with their
       type parameters and bounds. */
    expect_error(
        "FROM std IMPORT typing\n"
        "PRIVATE TRAIT A:\n"
        "\tPUBLIC FUNCTION a(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT A\n"
        "PRIVATE TRAIT B:\n"
        "\tPUBLIC FUNCTION b(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT B\n"
        "PRIVATE STRUCTURE S:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE S\n"
        "IMPLEMENT A FOR S:\n"
        "\tPUBLIC FUNCTION a(IMMUTABLE VALUE SELF: S) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"a\"\n"
        "\tEND FUNCTION a\n"
        "END IMPLEMENT S\n"
        "IMPLEMENT B FOR S:\n"
        "\tPUBLIC FUNCTION b(IMMUTABLE VALUE SELF: S) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"b\"\n"
        "\tEND FUNCTION b\n"
        "END IMPLEMENT S\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION f(IMMUTABLE VALUE x: T, "
        "IMMUTABLE VALUE y: SHARED DYNAMIC A) WHERE T: typing::AnyType "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"A\"\n"
        "END FUNCTION f\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION f(IMMUTABLE VALUE x: T, "
        "IMMUTABLE VALUE y: SHARED DYNAMIC B) WHERE T: typing::AnyType "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"B\"\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE s: S = NEW S(x: 1)\n"
        "\tprint(f OF integer(1, s))\n"
        "END FUNCTION main\n",
        "no overload of 'f' matches the argument types; candidates are "
        "f OF T WHERE T: typing.AnyType");
    /* No match lists the generic candidates. */
    expect_error(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION f(IMMUTABLE VALUE x: T) "
        "WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"generic\"\n"
        "END FUNCTION f\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION f"
        "(IMMUTABLE VALUE x: ARRAY OF T) WHERE T: typing::AnyType "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"array\"\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f OF integer(1.5))\n"
        "END FUNCTION main\n",
        "no overload of 'f' matches");
    /* Without type arguments only non-generic members
       apply, so a generic-only set does not match. */
    expect_error(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION f(IMMUTABLE VALUE x: T) "
        "WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"generic\"\n"
        "END FUNCTION f\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION f"
        "(IMMUTABLE VALUE x: ARRAY OF T) WHERE T: typing::AnyType "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"array\"\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f(1))\n"
        "END FUNCTION main\n",
        "generic candidates require explicit type arguments");
    /* With type arguments only generic members of that
       arity apply. */
    expect_error(
        "PRIVATE OVERLOAD FUNCTION f(IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"integer\"\n"
        "END FUNCTION f\n"
        "PRIVATE OVERLOAD FUNCTION f(IMMUTABLE VALUE x: string) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"string\"\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f OF integer(1))\n"
        "END FUNCTION main\n",
        "type arguments select generic candidates");
    expect_error(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION f(IMMUTABLE VALUE x: T) "
        "WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"generic\"\n"
        "END FUNCTION f\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION f"
        "(IMMUTABLE VALUE x: ARRAY OF T) WHERE T: typing::AnyType "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"array\"\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f OF integer AND string(1))\n"
        "END FUNCTION main\n",
        "no overload of 'f' matches");
    /* The lone applicable candidate failing its bound
       reports the bound, not a bare no-match. */
    expect_error(
        "PRIVATE GENERIC OVERLOAD FUNCTION f(IMMUTABLE VALUE x: T) "
        "WHERE T: Ord RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"generic\"\n"
        "END FUNCTION f\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION f"
        "(IMMUTABLE VALUE x: ARRAY OF T) WHERE T: Ord RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"array\"\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f OF boolean(TRUE))\n"
        "END FUNCTION main\n",
        "does not satisfy bound Ord");
    /* An implement bound failure on a method set reports
       the bound. */
    expect_error(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC STRUCTURE Box "
        "WHERE T: typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n"
        "GENERIC IMPLEMENT Box OF T WHERE T: Ord:\n"
        "\tPUBLIC OVERLOAD FUNCTION get(IMMUTABLE VALUE SELF: Box OF T, "
        "IMMUTABLE VALUE key: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN key\n"
        "\tEND FUNCTION get\n"
        "\tPUBLIC OVERLOAD FUNCTION get(IMMUTABLE VALUE SELF: Box OF T, "
        "IMMUTABLE VALUE key: string) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN len(key)\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT Box\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE box: Box OF boolean = "
        "NEW Box OF boolean(value: TRUE)\n"
        "\tprint(box.get(1))\n"
        "END FUNCTION main\n",
        "does not satisfy bound Ord");
    /* A generic function value with a mismatched expected
       type lists the generic candidates. */
    expect_error(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION f(IMMUTABLE VALUE x: T) "
        "WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"generic\"\n"
        "END FUNCTION f\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION f"
        "(IMMUTABLE VALUE x: ARRAY OF T) WHERE T: typing::AnyType "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"array\"\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE g: Function(IMMUTABLE VALUE boolean) RETURNS IMMUTABLE VALUE string = "
        "f OF string\n"
        "\tprint(g(TRUE))\n"
        "END FUNCTION main\n",
        "no overload of 'f' has type");
    /* A plain member sharing the name of a generic set
       still needs the marker. */
    expect_error(
        "FROM std IMPORT typing\n"
        "PRIVATE FUNCTION f(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"plain\"\n"
        "END FUNCTION f\n"
        "PRIVATE GENERIC OVERLOAD FUNCTION f(IMMUTABLE VALUE x: T) "
        "WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"generic\"\n"
        "END FUNCTION f\n"
        "PRIVATE OVERLOAD FUNCTION f(IMMUTABLE VALUE x: string) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"string\"\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f(1))\n"
        "END FUNCTION main\n",
        "every member of an overload set must carry");
}
