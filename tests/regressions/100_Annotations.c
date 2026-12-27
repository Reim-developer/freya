#include "unity.h"
#include "../test_util.h"

/* Regression: annotations were absent, so deprecation and
   discarded-result promises could not be stated, inline hints
   had no spelling, and reflection carried no metadata. The
   enforceable v1 is @deprecated::warning (W2002 at the use
   site), @must_use (W2003 on a discarded result),
   @inline/@noinline hints honored by the JIT inliner
   budgets, the @annotations[...] block,
   and custom annotation declarations with explicit target,
   retention, and repeatability, whose runtime-retention
   instances appear in reflection. Reserved names are
   diagnosed, never fake-accepted. */

/* Load and check only, capturing every diagnostic (warnings
   included) as rendered text. */
static void check_diagnostics(const char *source, char *out,
                              size_t out_size, int *has_errors) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaProgram program;
    FILE *capture;
    long size;
    freya_diag_init(&diags);
    freya_comptime_register();
    memset(&program, 0, sizeof program);
    if (freya_load_program_source(arena, "TEST.frey", source,
                                  strlen(source), &program,
                                  &diags) != 0) {
        /* Diagnostics recorded; checking is skipped below. */
    }
    if (!freya_diag_has_errors(&diags)) {
        freya_check(arena, &program, &diags);
    }
    *has_errors = freya_diag_has_errors(&diags);
    capture = tmpfile();
    freya_diag_print(&diags, "TEST.frey", capture);
    fflush(capture);
    size = ftell(capture);
    rewind(capture);
    if (size > 0) {
        size_t want = (size_t)size < out_size - 1
                          ? (size_t)size
                          : out_size - 1;
        size_t got = fread(out, 1, want, capture);
        out[got] = '\0';
    } else {
        out[0] = '\0';
    }
    fclose(capture);
    freya_arena_free(arena);
}

static void expect_warning(const char *source, const char *needle) {
    char diagnostics[8192];
    int has_errors = 0;
    check_diagnostics(source, diagnostics, sizeof diagnostics,
                      &has_errors);
    TEST_ASSERT_FALSE_MESSAGE(has_errors, diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(diagnostics, needle),
                                 diagnostics);
}

void test_regression_100_annotations(void) {
    /* Deprecated use warns W2002 with since/reason/replacement
       and still runs; self-recursion does not warn. */
    expect_warning(
        "@deprecated::warning(since = \"0.2.0\", reason = \"use fresh\", replacement = \"fresh\")\n"
        "PRIVATE FUNCTION stale() RETURNS integer:\n"
        "\tRETURN 1\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(stale())\n"
        "END\n",
        "warning[W2002]");
    expect_warning(
        "@deprecated::warning(since = \"0.2.0\", reason = \"use fresh\", replacement = \"fresh\")\n"
        "PRIVATE FUNCTION stale() RETURNS integer:\n"
        "\tRETURN 1\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(stale())\n"
        "END\n",
        "use 'fresh' instead");
    {
        char diagnostics[8192];
        int has_errors = 0;
        check_diagnostics(
            "@deprecated::warning(reason = \"old\")\n"
            "PRIVATE FUNCTION fact(n: integer) RETURNS integer:\n"
            "\tIF n LESS THAN OR EQUAL 1:\n"
            "\t\tRETURN 1\n"
            "\tEND\n"
            "\tRETURN n * fact(n - 1)\n"
            "END\n"
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tprint(1)\n"
            "END\n",
            diagnostics, sizeof diagnostics, &has_errors);
        TEST_ASSERT_FALSE(has_errors);
        TEST_ASSERT_NULL(strstr(diagnostics, "W2002"));
    }
    expect_output(
        "@deprecated::warning(reason = \"old\")\n"
        "PRIVATE FUNCTION stale() RETURNS integer:\n"
        "\tRETURN 42\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(stale())\n"
        "END\n",
        "42\n");

    /* Discarded @must_use result warns W2003 and still runs;
       using the result does not warn. */
    expect_warning(
        "@must_use(reason = \"the value is the point\")\n"
        "PRIVATE FUNCTION fresh() RETURNS integer:\n"
        "\tRETURN 2\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tfresh()\n"
        "END\n",
        "warning[W2003]");
    expect_output(
        "@must_use\n"
        "PRIVATE FUNCTION fresh() RETURNS integer:\n"
        "\tRETURN 42\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(fresh())\n"
        "END\n",
        "42\n");

    /* Block form, repeatable custom annotation, runtime
       reflection with defaults materialized, source retention
       absent. */
    expect_output(
        "IMPORT std::reflect FROM std AS reflect\n"
        "IMPORT std::json FROM std AS json\n"
        "PUBLIC ANNOTATION Route(target = ARRAY TYPE, METHOD, FIELD END, retention = runtime, repeatable = TRUE):\n"
        "\tpath: string\n"
        "\tpriority: integer = 7\n"
        "END\n"
        "PUBLIC ANNOTATION Internal(target = TYPE, retention = source, repeatable = FALSE):\n"
        "END\n"
        "@ANNOTATIONS ARRAY Route(path = \"/api\"), Internal END\n"
        "PRIVATE CLASS Server:\n"
        "\t@Route(path = \"/port\")\n"
        "\tPUBLIC FIELD port: integer\n"
        "\tPUBLIC CONSTRUCTOR(port: integer):\n"
        "\t\tBIND port TO SELF.port\n"
        "\tEND\n"
        "\t@Route(path = \"/health\", priority = 1)\n"
        "\t@Route(path = \"/ready\")\n"
        "\tPUBLIC FUNCTION health(SELF: SELF) RETURNS integer:\n"
        "\t\tRETURN 200\n"
        "\tEND\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMATCH reflect::type_info(\"Server\"):\n"
        "\t\tCASE Some(info):\n"
        "\t\t\tprint(len(info.annotations))\n"
        "\t\t\tprint(info.annotations AT 0.name)\n"
        "\t\t\tprint(json::stringify(info.annotations AT 0.arguments.get(\"priority\").value_or(JsonValue::Null)))\n"
        "\t\t\tprint(len(reflect::annotations(info, \"Route\")))\n"
        "\t\t\tprint(len(info.fields AT 0.annotations))\n"
        "\t\t\tFOR m: reflect::MethodInfo IN info.methods:\n"
        "\t\t\t\tIF m.name EQUAL \"health\":\n"
        "\t\t\t\t\tprint(len(m.annotations))\n"
        "\t\t\t\tEND\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"missing\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "END\n",
        "1\nRoute\n7\n1\n1\n2\n");

    /* Inline hints reach the compiled program and generated
       C++: @inline emits the inline specifier, @noinline the
       platform noinline attribute. */
    {
        const char *source =
            "@inline\n"
            "PRIVATE FUNCTION small(x: integer) RETURNS integer:\n"
            "\tRETURN x + 1\n"
            "END\n"
            "@noinline\n"
            "PRIVATE FUNCTION big(x: integer) RETURNS integer:\n"
            "\tRETURN x + 2\n"
            "END\n"
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tprint(small(40) + big(0))\n"
            "END\n";
        FreyaArena *arena = freya_arena_new();
        FreyaDiagList diags;
        FreyaProgram program;
        FreyaCompiledProgram *compiled;
        size_t i;
        int small_hint = 0;
        int big_hint = 0;
        freya_diag_init(&diags);
        freya_comptime_register();
        memset(&program, 0, sizeof program);
        TEST_ASSERT_EQUAL_INT(
            0, freya_load_program_source(arena, "TEST.frey",
                                         source, strlen(source),
                                         &program, &diags));
        freya_check(arena, &program, &diags);
        TEST_ASSERT_FALSE(freya_diag_has_errors(&diags));
        compiled = freya_compile(arena, &program, &diags);
        TEST_ASSERT_NOT_NULL(compiled);
        for (i = 0; i < compiled->function_count; i++) {
            if (strcmp(compiled->functions[i].name, "small") == 0) {
                small_hint = compiled->functions[i].inline_hint;
            }
            if (strcmp(compiled->functions[i].name, "big") == 0) {
                big_hint = compiled->functions[i].inline_hint;
            }
        }
        TEST_ASSERT_EQUAL_INT(1, small_hint);
        TEST_ASSERT_EQUAL_INT(-1, big_hint);
        freya_compiled_program_free(compiled);
        freya_arena_free(arena);
    }

    /* Unknown, misapplied, reserved, and malformed annotations
       are E2001 errors, never fake-accepted. */
    expect_error("@nope\n"
    	"PRIVATE FUNCTION f() RETURNS integer:\n"
    	"\tRETURN 1\n"
    	"END\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(f())\n"
    	"END\n",
                 "error[E2001]: unknown annotation '@nope'");
    expect_error("@must_use\n"
    	"PRIVATE STRUCTURE S:\n"
    	"\tPUBLIC FIELD x: integer\n"
    	"END\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(1)\n"
    	"END\n",
                 "cannot be applied to a type");
    expect_error("@pure\n"
    	"PRIVATE FUNCTION f() RETURNS integer:\n"
    	"\tRETURN 1\n"
    	"END\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(f())\n"
    	"END\n",
                 "reserved");
    expect_error("@thread_safe\n"
    	"PRIVATE FUNCTION f() RETURNS integer:\n"
    	"\tRETURN 1\n"
    	"END\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(f())\n"
    	"END\n",
                 "reserved");
    expect_error("@stable\n"
    	"PRIVATE FUNCTION f() RETURNS integer:\n"
    	"\tRETURN 1\n"
    	"END\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(f())\n"
    	"END\n",
                 "reserved");
    expect_error("@experimental\n"
    	"PRIVATE FUNCTION f() RETURNS integer:\n"
    	"\tRETURN 1\n"
    	"END\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(f())\n"
    	"END\n",
                 "reserved");
    expect_error("@deprecated::error(reason = \"old\")\n"
    	"PRIVATE FUNCTION f() RETURNS integer:\n"
    	"\tRETURN 1\n"
    	"END\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(f())\n"
    	"END\n",
                 "E2001");
    expect_error("@must_use\n"
    	"PRIVATE FUNCTION f() RETURNS void:\n"
    	"\tprint(1)\n"
    	"END\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tf()\n"
    	"END\n",
                 "E2001");
    expect_error("@inline\n"
    	"@noinline\n"
    	"PRIVATE FUNCTION f() RETURNS integer:\n"
    	"\tRETURN 1\n"
    	"END\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(f())\n"
    	"END\n",
                 "E2001");
    expect_error("@must_use(reason = 1 + 2)\n"
    	"PRIVATE FUNCTION f() RETURNS integer:\n"
    	"\tRETURN 1\n"
    	"END\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(f())\n"
    	"END\n",
                 "E2001");
    /* Custom declaration discipline: missing options, wrong
       argument kind, missing required argument, duplicate
       argument, non-repeatable applied twice, wrong target. */
    expect_error("PRIVATE ANNOTATION Tag(retention = source):\n"
    	"END\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(1)\n"
    	"END\n",
                 "E2001");
    expect_error("PUBLIC ANNOTATION Route(target = FUNCTION, retention = runtime, repeatable = FALSE):\n"
    	"\tpath: string\n"
    	"END\n"
    	"@Route(path = 3)\n"
    	"PRIVATE FUNCTION f() RETURNS integer:\n"
    	"\tRETURN 1\n"
    	"END\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(f())\n"
    	"END\n",
                 "E2001");
    expect_error("PUBLIC ANNOTATION Route(target = FUNCTION, retention = runtime, repeatable = FALSE):\n"
    	"\tpath: string\n"
    	"END\n"
    	"@Route\n"
    	"PRIVATE FUNCTION f() RETURNS integer:\n"
    	"\tRETURN 1\n"
    	"END\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(f())\n"
    	"END\n",
                 "E2001");
    expect_error("PUBLIC ANNOTATION Route(target = FUNCTION, retention = runtime, repeatable = FALSE):\n"
    	"\tpath: string\n"
    	"END\n"
    	"@Route(path = \"/a\", path = \"/b\")\n"
    	"PRIVATE FUNCTION f() RETURNS integer:\n"
    	"\tRETURN 1\n"
    	"END\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(f())\n"
    	"END\n",
                 "E2001");
    expect_error("PUBLIC ANNOTATION Route(target = FUNCTION, retention = runtime, repeatable = FALSE):\n"
    	"\tpath: string\n"
    	"END\n"
    	"@Route(path = \"/a\")\n"
    	"@Route(path = \"/b\")\n"
    	"PRIVATE FUNCTION f() RETURNS integer:\n"
    	"\tRETURN 1\n"
    	"END\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(f())\n"
    	"END\n",
                 "E2001");
    expect_error("PUBLIC ANNOTATION Route(target = FUNCTION, retention = runtime, repeatable = FALSE):\n"
    	"\tpath: string\n"
    	"END\n"
    	"@Route(path = \"/a\")\n"
    	"PRIVATE STRUCTURE S:\n"
    	"\tPUBLIC FIELD x: integer\n"
    	"END\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(1)\n"
    	"END\n",
                 "E2001");
    /* Misplaced annotation before an import. */
    expect_error("@inline\n"
    	"IMPORT std::math FROM std AS math\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(1)\n"
    	"END\n",
                 "misplaced annotation");
}
