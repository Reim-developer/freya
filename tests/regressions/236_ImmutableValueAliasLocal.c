#include <stdio.h>
#include <string.h>

#include "freya/jit.h"
#include "freya/tools.h"
#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a wider IMMUTABLE VALUE variable reload
   copied its place even when the rest of the block only
   read its fields: IMMUTABLE VALUE p = p0 in a loop paid
   the structure field array and the array retain on
   every trip, where the explicit immutable mode already
   proves the binding cannot be rebound or aliased. The
   borrow scan now proves the remaining block stable -
   no call, trait dispatch, identity test, or
   reference-context use, assignments only rebind plain
   value locals other than the root and the binding, and
   the binding is only read through field and index
   paths - and such a declaration aliases the place its
   initializer names, a plain local or a field path from
   one, each field read walking it with LOAD_PATH in the
   VM and natively in the JIT. A remaining block that
   calls user code, rebinds the root, stores through a
   reference alias, captures or whole-reads the binding,
   or shadows either name keeps the copy exactly, and a
   declaration in the outermost block of main keeps its
   slot materialized for the REPL session bindings. The
   allocation bounds are the teeth: the reload,
   field-path, alias-chain, and pattern-root loops below allocated per trip before
   and allocate nothing per trip now, in both modes. The
   behavior cases pin copy independence against a
   mutating call, a root rebind, and a store through the
   root's reference alias, a whole read, a reference
   argument over a mutable reload, a capture, a shadow,
   the root mutated between trips and read fresh by the
   next declaration, break, continue, and return out of
   an aliased block, an index bounds error through the
   aliased place, and the root live and exact after
   every block. The debugger cases pin an aliased
   pattern binding and an aliased declaration showing
   the place they alias instead of the void slot the
   alias leaves behind. */

static void expect_both(const char *source, int status,
                        const char *output) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(status, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, jit.output);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(
        jit.stats.jit_compiled >= 1,
        "immutable value alias program did not compile");
#endif
}

#define WIDE_HEAD                                              \
    "PRIVATE STRUCTURE Wide:\n"                                \
    "\tPUBLIC MUTABLE VALUE FIELD a: integer\n"                \
    "\tPUBLIC MUTABLE VALUE FIELD h: integer\n"                \
    "\tPUBLIC MUTABLE VALUE FIELD name: string\n"              \
    "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF integer\n"   \
    "END STRUCTURE Wide\n"

static void expect_no_per_trip_allocations(const char *label,
                                           const char *source,
                                           const char *output,
                                           int jit_enabled) {
    RunResult warm = run_source_options(source, jit_enabled, 1);
    size_t before;
    size_t delta;
    RunResult hot;
    char message[160];
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, warm.status,
                                  warm.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, warm.output);
    before = freya_runtime_total_allocations();
    hot = run_source_options(source, jit_enabled, 1);
    delta = freya_runtime_total_allocations() - before;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                  hot.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, hot.output);
    snprintf(message, sizeof message,
             "immutable value alias %s loop allocated "
             "%zu times over 20000 trips (jit=%d): the "
             "reload copy is back",
             label, delta, jit_enabled);
    /* Compilation and the prebuilt root allocate a
       bounded handful; one copy per trip is tens of
       thousands. */
    TEST_ASSERT_TRUE_MESSAGE(delta < 1000, message);
}

static void expect_debugger_alias(const char *source,
                                  const char *commands,
                                  const char *path) {
    char buffer[8192];
    FILE *fixture = fopen(path, "wb");
    FILE *in = tmpfile();
    FILE *out = tmpfile();
    FILE *err = tmpfile();
    size_t got;
    TEST_ASSERT_NOT_NULL(fixture);
    fputs(source, fixture);
    fclose(fixture);
    TEST_ASSERT_NOT_NULL(in);
    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_NOT_NULL(err);
    fputs(commands, in);
    rewind(in);
    TEST_ASSERT_EQUAL_INT(0,
                          freya_debug_command(path, in, out, err));
    fflush(out);
    rewind(out);
    got = fread(buffer, 1, sizeof buffer - 1, out);
    buffer[got] = '\0';
    fclose(in);
    fclose(out);
    fclose(err);
    remove(path);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(buffer, "p = structure { ... }"), buffer);
    TEST_ASSERT_NULL_MESSAGE(strstr(buffer, "p = void"),
                             buffer);
}

void test_regression_236_immutable_value_alias_local(void) {
    size_t baseline = freya_runtime_live_objects();
    static const char *const reload =
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE p0: Wide = NEW Wide(3, 7, "
        "\"alpha\", ARRAY 1, 2, 3 END)\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tIMMUTABLE VALUE VARIABLE p: Wide = p0\n"
        "\t\tBIND total + p.a + p.items AT 1 TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total + p0.a)\n"
        "END FUNCTION main\n";
    static const char *const field_path =
        WIDE_HEAD
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD inner: Wide\n"
        "\tPUBLIC MUTABLE VALUE FIELD tag: integer\n"
        "END STRUCTURE Holder\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE holder: Holder = NEW "
        "Holder(inner: NEW Wide(5, 7, \"alpha\", ARRAY 1, "
        "2 END), tag: 2)\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tIMMUTABLE VALUE VARIABLE p: Wide = "
        "holder.inner\n"
        "\t\tIMMUTABLE VALUE VARIABLE q: Wide = p\n"
        "\t\tBIND total + q.a + holder.tag TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total + holder.inner.a)\n"
        "END FUNCTION main\n";
    static const char *const helper_parameter =
        WIDE_HEAD
        "PRIVATE FUNCTION pick(IMMUTABLE VALUE p0: Wide) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tIMMUTABLE VALUE VARIABLE p: Wide = p0\n"
        "\tRETURN p.a + p.items AT 1\n"
        "END FUNCTION pick\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE p0: Wide = NEW Wide(3, 7, "
        "\"alpha\", ARRAY 1, 2, 3 END)\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + pick(p0) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n";
    static const char *const pattern_root =
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(3, 7, \"alpha\", ARRAY 1, 2, 3 "
        "END))\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tMATCH w:\n"
        "\t\t\tCASE Some(IMMUTABLE VALUE p):\n"
        "\t\t\t\tIMMUTABLE VALUE VARIABLE q: Wide = p\n"
        "\t\t\t\tBIND total + q.a + q.items AT 1 TO "
        "total\n"
        "\t\t\tEND\n"
        "\t\t\tCASE None:\n"
        "\t\t\t\tBIND total + 100 TO total\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n";

    expect_no_per_trip_allocations("reload", reload, "100003\n", 1);
    expect_no_per_trip_allocations("reload", reload, "100003\n", 0);
    expect_no_per_trip_allocations("field_path", field_path, "140005\n", 1);
    expect_no_per_trip_allocations("field_path", field_path, "140005\n", 0);
    /* The helper call itself copies its value argument
       per trip, so it is a behavior case, not an
       allocation bound: the alias inside it is pinned by
       the return value and by the reload bounds. */
    expect_both(helper_parameter, 0, "100000\n");
    expect_no_per_trip_allocations("pattern_root", pattern_root, "100000\n",
                                   1);
    expect_no_per_trip_allocations("pattern_root", pattern_root, "100000\n",
                                   0);

    /* A call that mutates the root through its reference
       alias, a root rebind, and a store through the alias
       after the declaration: each keeps the copy, so the
       reads see the value the declaration took. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION flip(MUTABLE REFERENCE m: Wide) "
        "RETURNS IMMUTABLE VALUE boolean:\n"
        "\tBIND 99 TO m.a\n"
        "\tRETURN TRUE\n"
        "END FUNCTION flip\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE p0: Wide = NEW Wide(3, 7, "
        "\"alpha\", ARRAY 1, 2 END)\n"
        "\tMUTABLE REFERENCE VARIABLE alias: Wide = p0\n"
        "\tIF TRUE:\n"
        "\t\tIMMUTABLE VALUE VARIABLE p: Wide = p0\n"
        "\t\tMUTABLE VALUE VARIABLE ignored: boolean = "
        "flip(alias)\n"
        "\t\tprint(p.a)\n"
        "\tEND\n"
        "\tprint(p0.a)\n"
        "\tBIND NEW Wide(4, 8, \"beta\", ARRAY 5 END) TO "
        "p0\n"
        "\tIF TRUE:\n"
        "\t\tIMMUTABLE VALUE VARIABLE p: Wide = p0\n"
        "\t\tBIND NEW Wide(6, 9, \"gamma\", ARRAY 7 END) "
        "TO p0\n"
        "\t\tprint(p.a)\n"
        "\tEND\n"
        "\tIF TRUE:\n"
        "\t\tIMMUTABLE VALUE VARIABLE p: Wide = p0\n"
        "\t\tBIND 42 TO alias.a\n"
        "\t\tprint(p.a)\n"
        "\tEND\n"
        "\tprint(p0.a)\n"
        "END FUNCTION main\n",
        0, "3\n99\n4\n6\n42\n");

    /* A whole read, a reference argument over a mutable
       reload, a capture, and a shadowing declaration keep
       the copy: mutation through the reference and a
       later root rebind are never observed through the
       binding, and the capture reads its own copy. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION take(MUTABLE REFERENCE q: Wide) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tBIND 99 TO q.a\n"
        "\tRETURN q.a\n"
        "END FUNCTION take\n"
        "PRIVATE FUNCTION whole(IMMUTABLE VALUE q: Wide) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN q.a + q.h\n"
        "END FUNCTION whole\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE p0: Wide = NEW Wide(4, 8, "
        "\"beta\", ARRAY 5, 6 END)\n"
        "\tIF TRUE:\n"
        "\t\tIMMUTABLE VALUE VARIABLE p: Wide = p0\n"
        "\t\tprint(whole(p))\n"
        "\tEND\n"
        "\tIF TRUE:\n"
        "\t\tMUTABLE VALUE VARIABLE p: Wide = p0\n"
        "\t\tprint(take(p))\n"
        "\tEND\n"
        "\tprint(p0.a)\n"
        "\tIF TRUE:\n"
        "\t\tIMMUTABLE VALUE VARIABLE p: Wide = p0\n"
        "\t\tIMMUTABLE VALUE VARIABLE read: Function() "
        "RETURNS IMMUTABLE VALUE integer = ANONYMOUS "
        "FUNCTION CAPTURE IMMUTABLE VALUE p () RETURNS "
        "IMMUTABLE VALUE integer THEN p.a\n"
        "\t\tBIND NEW Wide(9, 9, \"x\", ARRAY 0 END) TO "
        "p0\n"
        "\t\tprint(read())\n"
        "\tEND\n"
        "\tBIND NEW Wide(6, 9, \"gamma\", ARRAY 7 END) TO "
        "p0\n"
        "\tIF TRUE:\n"
        "\t\tIMMUTABLE VALUE VARIABLE p: Wide = p0\n"
        "\t\tIF TRUE:\n"
        "\t\t\tIMMUTABLE VALUE SHADOW VARIABLE p: integer "
        "= 9\n"
        "\t\t\tprint(p)\n"
        "\t\tEND\n"
        "\t\tprint(p.a)\n"
        "\tEND\n"
        "END FUNCTION main\n",
        0, "12\n99\n4\n4\n9\n6\n");

    /* The root mutated between trips is read fresh by
       the next declaration, and break, continue, and
       return leave an aliased block with the root live. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION pick(IMMUTABLE VALUE p0: Wide) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tIF TRUE:\n"
        "\t\tIMMUTABLE VALUE VARIABLE p: Wide = p0\n"
        "\t\tRETURN p.a + p.h\n"
        "\tEND\n"
        "\tRETURN 0\n"
        "END FUNCTION pick\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE p0: Wide = NEW Wide(1, 7, "
        "\"alpha\", ARRAY 1 END)\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 10:\n"
        "\t\tBIND i + 1 TO i\n"
        "\t\tBIND i TO p0.a\n"
        "\t\tIMMUTABLE VALUE VARIABLE p: Wide = p0\n"
        "\t\tBIND total + p.a TO total\n"
        "\t\tCONTINUE\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tWHILE TRUE:\n"
        "\t\tIMMUTABLE VALUE VARIABLE p: Wide = p0\n"
        "\t\tBIND total + p.a TO total\n"
        "\t\tBREAK\n"
        "\tEND\n"
        "\tprint(total + pick(p0) + p0.a)\n"
        "END FUNCTION main\n",
        0, "55\n92\n");

    /* An index bounds error through the aliased place
       reports the same diagnostic in both modes. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE p0: Wide = NEW Wide(3, 7, "
        "\"alpha\", ARRAY 1, 2, 3 END)\n"
        "\tIF TRUE:\n"
        "\t\tIMMUTABLE VALUE VARIABLE p: Wide = p0\n"
        "\t\tprint(p.items AT 99)\n"
        "\tEND\n"
        "END FUNCTION main\n",
        1, "");

    /* The debugger shows an aliased declaration and an
       aliased pattern binding as the structure they
       alias, never as the void slot the alias leaves. */
    expect_debugger_alias(
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE p0: Wide = NEW Wide(3, 7, "
        "\"alpha\", ARRAY 1 END)\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tIF TRUE:\n"
        "\t\tIMMUTABLE VALUE VARIABLE p: Wide = p0\n"
        "\t\tBIND total + p.a TO total\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "break 12\ncontinue\nlocals\nprint p\ncontinue\n",
        "test_debug_alias_decl_fixture.frey");
    expect_debugger_alias(
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(3, 7, \"alpha\", ARRAY 1 END))\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMATCH w:\n"
        "\t\tCASE Some(IMMUTABLE VALUE p):\n"
        "\t\t\tBIND total + p.a TO total\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tBIND total + 1 TO total\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "break 12\ncontinue\nlocals\nprint p\ncontinue\n",
        "test_debug_alias_pattern_fixture.frey");

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "immutable value alias local leaked or freed a "
        "live object");
}
