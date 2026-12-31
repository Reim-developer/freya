#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a closure capturing a REFERENCE binding stayed
   on the VM because general-path eligibility declined every
   reference capture, so a hot counter through a captured
   alias never compiled even though the same counter through
   a captured mutable cell did. The captured slot holds the
   reference cell itself (inside a capture cell when the
   binding is mutable and can rebind), exactly as the VM
   frame holds it: loads and stores walk both cell kinds,
   MAKE_CLOSURE copies the cell pointer, and the closure
   frame owns its copy, so mutation and rebinding are
   visible through every alias and the place outlives the
   creating frame. The JIT threshold is forced to one call
   so every function here compiles immediately; known leaf
   closures now splice into their caller (regression 206),
   so the compiled count only proves native execution
   rather than VM fallback. */

static void expect_jit_matches_vm(const char *source,
                                  const char *expected,
                                  size_t min_compiled) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(
        jit.stats.jit_compiled >= min_compiled,
        "reference-capturing closure did not compile");
    TEST_ASSERT_TRUE(jit.stats.jit_calls >= min_compiled);
#else
    (void)min_compiled;
    TEST_ASSERT_EQUAL_UINT(0, jit.stats.jit_compiled);
#endif
}

void test_regression_202_jit_closure_reference_capture(void) {
    /* Plain reference capture shares the place: mutation
       inside is visible outside, mutation outside is visible
       inside, and the closure escapes its creating scope
       through a factory taking a REFERENCE parameter. A
       mutable reference capture shares the binding itself,
       so rebinding outside retargets the closure and a
       write inside lands in the new place. */
    expect_jit_matches_vm(
        "PRIVATE FUNCTION make_bump(IMMUTABLE REFERENCE x: integer) "
        "RETURNS IMMUTABLE VALUE Function() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE IMMUTABLE REFERENCE x () "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND x + 1 TO x\n"
        "\t\tRETURN x\n"
        "\tEND\n"
        "END FUNCTION make_bump\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
        "\tIMMUTABLE REFERENCE VARIABLE alias: integer = n\n"
        "\tIMMUTABLE VALUE VARIABLE bump: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE IMMUTABLE REFERENCE alias () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND alias + 1 TO alias\n"
        "\t\tRETURN alias\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tIMMUTABLE VALUE VARIABLE ignored: integer = bump()\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(n)\n"
        "\tBIND 1000 TO n\n"
        "\tprint(bump())\n"
        "\tprint(n)\n"
        "\tIMMUTABLE VALUE VARIABLE escaped: Function() RETURNS IMMUTABLE VALUE integer = "
        "make_bump(n)\n"
        "\tprint(escaped())\n"
        "\tprint(n)\n"
        "\tMUTABLE VALUE VARIABLE m: integer = 7\n"
        "\tMUTABLE REFERENCE VARIABLE r: integer = n\n"
        "\tIMMUTABLE VALUE VARIABLE read_r: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE MUTABLE REFERENCE r () RETURNS IMMUTABLE VALUE integer THEN r\n"
        "\tIMMUTABLE VALUE VARIABLE bump_r: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE MUTABLE REFERENCE r () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND r + 1 TO r\n"
        "\t\tRETURN r\n"
        "\tEND\n"
        "\tprint(read_r())\n"
        "\tBIND m TO r\n"
        "\tprint(read_r())\n"
        "\tprint(bump_r())\n"
        "\tprint(m)\n"
        "\tprint(n)\n"
        "END FUNCTION main\n",
        "100\n1001\n1001\n1002\n1002\n1002\n7\n8\n8\n1002\n", 1);

    /* Rebinding inside the closure retargets the shared
       binding, and a constant store through the alias reads
       back as the pointee, never as the cell: the capture
       slot kind stays unproven across an ordinary store, so
       the load after it still walks the cell. The same
       store-then-load shape through a captured mutable cell
       is covered here too, since both slots hold a cell the
       kind inference must not prove away. */
    expect_jit_matches_vm(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 1\n"
        "\tMUTABLE VALUE VARIABLE m: integer = 10\n"
        "\tMUTABLE REFERENCE VARIABLE r: integer = n\n"
        "\tIMMUTABLE VALUE VARIABLE read_r: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE MUTABLE REFERENCE r () RETURNS IMMUTABLE VALUE integer THEN r\n"
        "\tIMMUTABLE VALUE VARIABLE retarget: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE MUTABLE REFERENCE r, MUTABLE VALUE m () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND m TO r\n"
        "\t\tRETURN r\n"
        "\tEND\n"
        "\tprint(read_r())\n"
        "\tprint(retarget())\n"
        "\tBIND 11 TO m\n"
        "\tprint(read_r())\n"
        "\tprint(n)\n"
        "\tIMMUTABLE REFERENCE VARIABLE alias: integer = n\n"
        "\tIMMUTABLE VALUE VARIABLE set_alias: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE IMMUTABLE REFERENCE alias () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND 5 TO alias\n"
        "\t\tRETURN alias\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE set_cell: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE m () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND 6 TO m\n"
        "\t\tRETURN m\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tBIND total + set_alias() + set_cell() TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(n)\n"
        "\tprint(m)\n"
        "END FUNCTION main\n",
        "1\n10\n11\n1\n1100\n5\n6\n", 1);

    /* Element and reference-field places: the captured cell
       aliases an array element and a REFERENCE FIELD, so a
       store through the container is visible in the closure
       and a store in the closure is visible in the
       container. Closures created inside a hot native loop
       each copy the same cell. A nested closure captures
       the alias through its enclosing closure. */
    expect_jit_matches_vm(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD next: Maybe OF Node\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 1, 2, 3 END\n"
        "\tIMMUTABLE REFERENCE VARIABLE first: integer = xs AT 0\n"
        "\tIMMUTABLE VALUE VARIABLE bump: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE IMMUTABLE REFERENCE first () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND first + 10 TO first\n"
        "\t\tRETURN first\n"
        "\tEND\n"
        "\tprint(bump())\n"
        "\tprint(xs AT 0)\n"
        "\tBIND 100 TO xs AT 0\n"
        "\tprint(bump())\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 10:\n"
        "\t\tIMMUTABLE VALUE VARIABLE step: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE IMMUTABLE REFERENCE first () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\t\tBIND first + 1 TO first\n"
        "\t\t\tRETURN first\n"
        "\t\tEND\n"
        "\t\tBIND total + step() TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(xs AT 0)\n"
        "\tIMMUTABLE VALUE VARIABLE outer: Function() RETURNS IMMUTABLE VALUE Function() "
        "RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE IMMUTABLE REFERENCE first "
        "() RETURNS IMMUTABLE VALUE Function() RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN ANONYMOUS FUNCTION CAPTURE IMMUTABLE REFERENCE first () "
        "RETURNS IMMUTABLE VALUE integer THEN first\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE inner: Function() RETURNS IMMUTABLE VALUE integer = outer()\n"
        "\tBIND 5 TO xs AT 0\n"
        "\tprint(inner())\n"
        "\tMUTABLE VALUE VARIABLE tail: Node = "
        "NEW Node(value: 2, next: None)\n"
        "\tMUTABLE VALUE VARIABLE head: Node = "
        "NEW Node(value: 1, next: Some(tail))\n"
        "\tIMMUTABLE REFERENCE VARIABLE next_alias: Maybe OF Node = "
        "head.next\n"
        "\tIMMUTABLE VALUE VARIABLE read_next: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE IMMUTABLE REFERENCE next_alias () "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tMATCH next_alias:\n"
        "\t\t\tCASE Some(IMMUTABLE VALUE node):\n"
        "\t\t\t\tRETURN node.value\n"
        "\t\t\tEND\n"
        "\t\t\tCASE None:\n"
        "\t\t\t\tRETURN 0 - 1\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(read_next())\n"
        "\tMUTABLE VALUE VARIABLE spare: Node = "
        "NEW Node(value: 3, next: None)\n"
        "\tBIND spare.next TO head.next\n"
        "\tprint(read_next())\n"
        "\tBIND Some(NEW Node(value: 9, next: None)) "
        "TO spare.next\n"
        "\tprint(read_next())\n"
        "END FUNCTION main\n",
        "11\n11\n110\n1155\n120\n5\n2\n2\n2\n", 1);

    /* Suspension: a generator closure and an asynchronous
       closure capture the alias, suspend, and resume after
       the place changed outside; the resumed body reads and
       writes the same place. */
    expect_jit_matches_vm(
        "FROM std::asynchronous IMPORT block_on_task, yield_now\n"
        "PRIVATE ASYNCHRONOUS FUNCTION drive("
        "IMMUTABLE VALUE f: Function() RETURNS IMMUTABLE VALUE Future OF integer) "
        "RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tRETURN AWAIT f()\n"
        "END FUNCTION drive\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 10\n"
        "\tIMMUTABLE REFERENCE VARIABLE alias: integer = n\n"
        "\tIMMUTABLE VALUE VARIABLE gen: Function() RETURNS IMMUTABLE VALUE Iterator OF integer "
        "= GENERATOR ANONYMOUS FUNCTION CAPTURE IMMUTABLE REFERENCE alias () "
        "RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\t\tYIELD alias\n"
        "\t\tBIND alias + 5 TO alias\n"
        "\t\tYIELD alias\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE it: Iterator OF integer = gen()\n"
        "\tBIND 20 TO n\n"
        "\tFOR IMMUTABLE VALUE v: integer IN it:\n"
        "\t\tprint(v)\n"
        "\tEND\n"
        "\tprint(n)\n"
        "\tIMMUTABLE VALUE VARIABLE fut_fn: Function() RETURNS IMMUTABLE VALUE Future OF integer "
        "= ASYNCHRONOUS ANONYMOUS FUNCTION CAPTURE IMMUTABLE REFERENCE alias () "
        "RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\t\tAWAIT yield_now()\n"
        "\t\tBIND alias + 1 TO alias\n"
        "\t\tRETURN alias\n"
        "\tEND\n"
        "\tprint(block_on_task(drive(fut_fn)))\n"
        "\tprint(n)\n"
        "END FUNCTION main\n",
        "20\n25\n25\n26\n26\n", 1);

    /* A cycle through a closure capturing a reference to
       the element that stores the closure is collected
       after native main drops it: the captured cell in the
       closure environment is a heap edge trial deletion
       traverses exactly as on the VM. */
    {
        size_t baseline = freya_runtime_live_objects();
        size_t collected_before =
            freya_gc_cycle_objects_collected();
        RunResult cycle = run_source_options(
            "PRIVATE STRUCTURE Node:\n"
            "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
            "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
            "\tPUBLIC MUTABLE VALUE FIELD callback: Function() RETURNS IMMUTABLE VALUE integer\n"
            "END STRUCTURE Node\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE nodes: SHARED ARRAY OF Node = "
            "ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 7, "
            "callback: ANONYMOUS FUNCTION () RETURNS IMMUTABLE VALUE integer "
            "THEN 0) END AS SHARED ARRAY OF Node\n"
            "\tIMMUTABLE REFERENCE VARIABLE alias: Node = nodes AT 0\n"
            "\tIMMUTABLE VALUE VARIABLE read_it: Function() RETURNS IMMUTABLE VALUE integer = "
            "ANONYMOUS FUNCTION CAPTURE IMMUTABLE REFERENCE alias () "
            "RETURNS IMMUTABLE VALUE integer THEN alias.value\n"
            "\tBIND read_it TO alias.callback\n"
            "\tBIND nodes TO alias.items\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 3:\n"
            "\t\tBIND alias.callback() + 1 TO alias.value\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(nodes AT 0.callback())\n"
            "END FUNCTION main\n",
            1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, cycle.status,
                                      cycle.diagnostics);
        TEST_ASSERT_EQUAL_STRING("10\n", cycle.output);
#if FREYA_JIT_SUPPORTED
        TEST_ASSERT_TRUE(cycle.stats.jit_compiled >= 1);
#endif
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "closure reference cycle leaked after native main");
        TEST_ASSERT_TRUE(freya_gc_cycle_objects_collected() >
                         collected_before);
    }

    /* An error inside a native reference-capturing closure
       reports the shared diagnostic, span included, byte
       for byte as the VM reports it. */
    {
        const char *source =
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE n: integer = 3\n"
            "\tIMMUTABLE REFERENCE VARIABLE alias: integer = n\n"
            "\tIMMUTABLE VALUE VARIABLE boom: Function() RETURNS IMMUTABLE VALUE integer = "
            "ANONYMOUS FUNCTION CAPTURE IMMUTABLE REFERENCE alias () "
            "RETURNS IMMUTABLE VALUE integer THEN alias / (alias - alias)\n"
            "\tprint(boom())\n"
            "END FUNCTION main\n";
        RunResult bad_jit = run_source_options(source, 1, 1);
        RunResult bad_vm = run_source_options(source, 0, 1);
        TEST_ASSERT_EQUAL_INT(1, bad_jit.status);
        TEST_ASSERT_EQUAL_STRING("", bad_jit.output);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(bad_jit.diagnostics, "division by zero"),
            bad_jit.diagnostics);
        TEST_ASSERT_EQUAL_STRING(bad_vm.diagnostics,
                                 bad_jit.diagnostics);
#if FREYA_JIT_SUPPORTED
        TEST_ASSERT_TRUE(bad_jit.stats.jit_compiled >= 1);
#endif
    }
}
