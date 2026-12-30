#include <string.h>

#include "freya/gc.h"
#include "freya/ir.h"
#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: retaining a structure or tuple zeroed the
   fresh field slots and then retained every field one by
   one, so a wide scalar-heavy value paid a full memset
   plus a retain call per scalar field on every copy. The
   copy is now one memcpy of the slots with a retain only
   for heap fields. The cases below lock what the memcpy
   must not change: scalar fields copy by value, string
   fields share and survive the original, a nested
   structure copies independently, a reference field still
   shares its place, and the live-object count returns to
   baseline. */

void test_regression_219_struct_copy_memcpy(void) {
    size_t baseline = freya_runtime_live_objects();
    RunResult jit = run_source_options(
        "PRIVATE STRUCTURE Inner:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Inner\n"
        "PRIVATE STRUCTURE Wide:\n"
        "\tPUBLIC MUTABLE VALUE FIELD a: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD b: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD c: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD d: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD name: string\n"
        "\tPUBLIC MUTABLE VALUE FIELD inner: Inner\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD next: "
        "Maybe OF Inner\n"
        "END STRUCTURE Wide\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE wide: Wide = NEW Wide(1, 2, 3, "
        "4, \"alpha\", NEW Inner(10), Some(NEW Inner(20)))\n"
        "\tMUTABLE VALUE VARIABLE copy: Wide = wide\n"
        "\tBIND 99 TO copy.a\n"
        "\tBIND 77 TO copy.inner.value\n"
        "\tprint(wide.a)\n"
        "\tprint(copy.a)\n"
        "\tprint(wide.inner.value)\n"
        "\tprint(copy.inner.value)\n"
        "\tprint(copy.name)\n"
        "\tMATCH copy.next:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE tail):\n"
        "\t\t\tBIND 55 TO tail.value\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMATCH wide.next:\n"
        "\t\tCASE Some(IMMUTABLE VALUE tail):\n"
        "\t\t\tprint(tail.value)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 10000:\n"
        "\t\tMUTABLE VALUE VARIABLE again: Wide = wide\n"
        "\t\tBIND total + again.a + again.inner.value "
        "TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        1, 1);
    RunResult vm = run_source_options(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status,
                                  vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "1\n99\n10\n77\nalpha\n55\n110000\n", jit.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");

    /* Direct: one wide copy allocates exactly its slot
       array; the string fields share by refcount. */
    {
        static FreyaIrStructDecl decl;
        FreyaValue wide;
        FreyaValue copy;
        size_t allocations_before;
        size_t i;
        memset(&decl, 0, sizeof decl);
        decl.name = "Wide";
        decl.fields.count = 10;
        wide = freya_value_struct(&decl);
        for (i = 0; i < 8; i++) {
            wide.struct_fields[i] =
                freya_value_integer((int64_t)i);
        }
        wide.struct_fields[8] = freya_value_string("alpha", 5);
        wide.struct_fields[9] = freya_value_string("beta", 4);
        allocations_before = freya_runtime_total_allocations();
        copy = freya_value_retain(wide);
        TEST_ASSERT_EQUAL_UINT(
            1, freya_runtime_total_allocations() -
                   allocations_before);
        TEST_ASSERT_TRUE(copy.struct_fields !=
                         wide.struct_fields);
        copy.struct_fields[0] = freya_value_integer(99);
        TEST_ASSERT_EQUAL_INT(
            0, wide.struct_fields[0].integer_value);
        freya_value_release(wide);
        TEST_ASSERT_EQUAL_STRING(
            "alpha", copy.struct_fields[8].string->data);
        TEST_ASSERT_EQUAL_STRING(
            "beta", copy.struct_fields[9].string->data);
        freya_value_release(copy);
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
