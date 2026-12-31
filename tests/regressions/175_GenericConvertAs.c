#include "unity.h"
#include "../test_util.h"

/* Regression: a generic Convert implement converts through
   AS. The checker matched the implement receiver and trait
   argument literally, so GENERIC IMPLEMENT Convert OF T FOR
   Box OF T never satisfied box AS integer even though the
   same implement worked through a convert() method call.
   The implement parameters now unify from the receiver, the
   substituted trait argument must equal the AS target, the
   implement bounds are checked, and the convert call is
   monomorphized with the implement arguments. A generic
   caller converts to its own parameter, an abstract
   parameter bounded by Convert OF Target converts to
   Target, and a dynamic Convert value converts through its
   vtable. A wrong target and a failed implement bound are
   compile errors naming the problem. */

static const char *const box_program =
    "FROM std IMPORT typing\n"
    "PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
    "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
    "END STRUCTURE Box\n"
    "GENERIC IMPLEMENT typing::Convert OF T FOR Box OF T "
    "WHERE T: typing::AnyType:\n"
    "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Box OF T) RETURNS IMMUTABLE VALUE T:\n"
    "\t\tRETURN SELF.value\n"
    "\tEND FUNCTION convert\n"
    "END IMPLEMENT Box\n";

void test_regression_175_generic_convert_as(void) {
    /* Concrete, nested-target, multi-parameter, generic
       caller, abstract bound, and dynamic conversions in
       one program, run on the VM and under forced JIT. */
    {
        const char *source =
            "FROM std IMPORT typing\n"
            "PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
            "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
            "END STRUCTURE Box\n"
            "GENERIC IMPLEMENT typing::Convert OF T FOR Box OF T "
            "WHERE T: typing::AnyType:\n"
            "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Box OF T) RETURNS IMMUTABLE VALUE T:\n"
            "\t\tRETURN SELF.value\n"
            "\tEND FUNCTION convert\n"
            "END IMPLEMENT Box\n"
            "PRIVATE GENERIC STRUCTURE Wrap WHERE T: typing::AnyType:\n"
            "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
            "END STRUCTURE Wrap\n"
            "GENERIC IMPLEMENT typing::Convert OF (ARRAY OF T) "
            "FOR Wrap OF T WHERE T: typing::AnyType:\n"
            "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Wrap OF T) "
            "RETURNS IMMUTABLE VALUE ARRAY OF T:\n"
            "\t\tRETURN ARRAY SELF.value, SELF.value END\n"
            "\tEND FUNCTION convert\n"
            "END IMPLEMENT Wrap\n"
            "PRIVATE GENERIC STRUCTURE Duo "
            "WHERE T: typing::AnyType, U: typing::AnyType:\n"
            "\tPUBLIC MUTABLE VALUE FIELD first: T\n"
            "\tPUBLIC MUTABLE VALUE FIELD second: U\n"
            "END STRUCTURE Duo\n"
            "GENERIC IMPLEMENT typing::Convert OF T "
            "FOR Duo OF T AND U "
            "WHERE T: typing::AnyType, U: typing::AnyType:\n"
            "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Duo OF T AND U) "
            "RETURNS IMMUTABLE VALUE T:\n"
            "\t\tRETURN SELF.first\n"
            "\tEND FUNCTION convert\n"
            "END IMPLEMENT Duo\n"
            "PRIVATE GENERIC FUNCTION unbox(IMMUTABLE VALUE box: Box OF T) "
            "WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:\n"
            "\tRETURN box AS T\n"
            "END FUNCTION unbox\n"
            "PRIVATE GENERIC FUNCTION to_integer(IMMUTABLE VALUE value: T) "
            "WHERE T: typing::Convert OF integer RETURNS IMMUTABLE VALUE integer:\n"
            "\tRETURN value AS integer\n"
            "END FUNCTION to_integer\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE box: Box OF integer = "
            "NEW Box OF integer(value: 41)\n"
            "\tprint(box AS integer)\n"
            "\tIMMUTABLE VALUE VARIABLE named: Box OF string = "
            "NEW Box OF string(value: \"boxed\")\n"
            "\tprint(named AS string)\n"
            "\tIMMUTABLE VALUE VARIABLE wrap: Wrap OF integer = "
            "NEW Wrap OF integer(value: 7)\n"
            "\tIMMUTABLE VALUE VARIABLE items: ARRAY OF integer = "
            "wrap AS ARRAY OF integer\n"
            "\tprint(items AT 0 + items AT 1)\n"
            "\tIMMUTABLE VALUE VARIABLE pair: Duo OF integer AND string = "
            "NEW Duo OF integer AND string(first: 9, "
            "second: \"nine\")\n"
            "\tprint(pair AS integer)\n"
            "\tprint(unbox OF integer(box))\n"
            "\tprint(unbox OF string(named))\n"
            "\tprint(to_integer OF (Box OF integer)(box))\n"
            "\tIMMUTABLE VALUE VARIABLE dynamic_box: "
            "SHARED DYNAMIC typing::Convert OF integer = box AS SHARED DYNAMIC typing::Convert OF integer\n"
            "\tprint(dynamic_box AS integer)\n"
            "\tprint(to_integer OF "
            "(SHARED DYNAMIC typing::Convert OF integer)(dynamic_box))\n"
            "END FUNCTION main\n";
        RunResult vm = run_source_options(source, 0, 0);
        RunResult jit = run_source_options(source, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status,
                                      vm.diagnostics);
        TEST_ASSERT_EQUAL_STRING(
            "41\nboxed\n14\n9\n41\nboxed\n41\n41\n41\n",
            vm.output);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                      jit.diagnostics);
        TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    }
    /* A local Convert trait keeps working through AS, in
       its generic form as well. */
    expect_output(
        "PRIVATE GENERIC TRAIT Convert WHERE T: Ord:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE T\n"
        "END TRAIT Convert\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: Ord:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n"
        "GENERIC IMPLEMENT Convert OF T FOR Box OF T "
        "WHERE T: Ord:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Box OF T) RETURNS IMMUTABLE VALUE T:\n"
        "\t\tRETURN SELF.value\n"
        "END FUNCTION convert\n"
        "END IMPLEMENT Box\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE box: Box OF integer = "
        "NEW Box OF integer(value: 5)\n"
        "\tprint(box AS integer)\n"
        "END FUNCTION main\n",
        "5\n");
    /* A default convert method converts through AS and
       through a dynamic value. */
    expect_output(
        "PRIVATE GENERIC TRAIT Convert WHERE T: Ord:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE T:\n"
        "\t\tRETURN SELF.default_value()\n"
        "\tEND FUNCTION convert\n"
        "\tPUBLIC FUNCTION default_value(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE T\n"
        "END TRAIT Convert\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: Ord:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n"
        "GENERIC IMPLEMENT Convert OF T FOR Box OF T "
        "WHERE T: Ord:\n"
        "\tPUBLIC FUNCTION default_value(IMMUTABLE VALUE SELF: Box OF T) "
        "RETURNS IMMUTABLE VALUE T:\n"
        "\t\tRETURN SELF.value\n"
        "\tEND FUNCTION default_value\n"
        "END IMPLEMENT Box\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE box: Box OF integer = "
        "NEW Box OF integer(value: 6)\n"
        "\tprint(box AS integer)\n"
        "\tIMMUTABLE VALUE VARIABLE dynamic_box: SHARED DYNAMIC Convert OF integer = "
        "box AS SHARED DYNAMIC Convert OF integer\n"
        "\tprint(dynamic_box AS integer)\n"
        "END FUNCTION main\n",
        "6\n6\n");
    /* A generic enumeration receiver converts the same way. */
    expect_output(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC ENUMERATION Outcome "
        "WHERE T: typing::AnyType:\n"
        "\tOk(T)\n"
        "\tEmpty\n"
        "END ENUMERATION Outcome\n"
        "GENERIC IMPLEMENT typing::Convert OF (Maybe OF T) "
        "FOR Outcome OF T WHERE T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Outcome OF T) "
        "RETURNS IMMUTABLE VALUE Maybe OF T:\n"
        "\t\tMATCH SELF:\n"
        "\t\t\tCASE Ok(IMMUTABLE VALUE value):\n"
        "\t\t\t\tRETURN Some(value)\n"
        "\t\t\tEND\n"
        "\t\t\tCASE Empty:\n"
        "\t\t\t\tRETURN None\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\tEND FUNCTION convert\n"
        "END IMPLEMENT Outcome\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE outcome: Outcome OF integer = "
        "Outcome::Ok OF integer(3)\n"
        "\tIMMUTABLE VALUE VARIABLE maybe: Maybe OF integer = "
        "outcome AS Maybe OF integer\n"
        "\tprint(maybe.value_or(0))\n"
        "END FUNCTION main\n",
        "3\n");
    /* The substituted target must equal the written target:
       Box OF integer converts to integer, not to string. */
    {
        char source[2048];
        snprintf(source, sizeof source,
                 "%s"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tIMMUTABLE VALUE VARIABLE box: Box OF integer = "
                 "NEW Box OF integer(value: 1)\n"
                 "\tprint(box AS string)\n"
                 "END FUNCTION main\n",
                 box_program);
        expect_error(source,
                     "no conversion from Box OF integer to string");
    }
    /* The implement bound is checked at the conversion:
       boolean does not satisfy Ord. */
    expect_error(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n"
        "GENERIC IMPLEMENT typing::Convert OF T FOR Box OF T "
        "WHERE T: Ord:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Box OF T) RETURNS IMMUTABLE VALUE T:\n"
        "\t\tRETURN SELF.value\n"
        "\tEND FUNCTION convert\n"
        "END IMPLEMENT Box\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE box: Box OF boolean = "
        "NEW Box OF boolean(value: TRUE)\n"
        "\tprint(box AS boolean)\n"
        "END FUNCTION main\n",
        "does not satisfy bound Ord");
    /* An abstract parameter without the Convert bound does
       not convert. */
    {
        char source[2048];
        snprintf(source, sizeof source,
                 "%s"
                 "PRIVATE GENERIC FUNCTION to_integer(IMMUTABLE VALUE value: T) "
                 "WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE integer:\n"
                 "\tRETURN value AS integer\n"
                 "END FUNCTION to_integer\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tprint(to_integer OF (Box OF integer)"
                 "(NEW Box OF integer(value: 1)))\n"
                 "END FUNCTION main\n",
                 box_program);
        expect_error(source, "no conversion from T to integer");
    }
}
