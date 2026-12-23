#include "unity.h"
#include "cpp_program.h"

/* Regression: annotations were absent, so deprecation and
   discarded-result promises could not be stated, inline hints
   had no spelling, and reflection carried no metadata. The
   enforceable v1 is @deprecated::warning (W0001 at the use
   site), @must_use (W0002 on a discarded result),
   @inline/@noinline hints honored by the JIT inliner budgets
   and the C++ code generator, the @annotations[...] block,
   and custom annotation declarations with explicit target,
   retention, and repeatability, whose runtime-retention
   instances appear in reflection. Reserved names are
   diagnosed, never fake-accepted. */

static void expect_output(const char *source, const char *output) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, result.output);
}

static void expect_error(const char *source, const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.diagnostics, needle),
                                 result.diagnostics);
}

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
    if (freya_load_program_source(arena, "test.frey", source,
                                  strlen(source), &program,
                                  &diags) != 0) {
        /* Diagnostics recorded; checking is skipped below. */
    }
    if (!freya_diag_has_errors(&diags)) {
        freya_check(arena, &program, &diags);
    }
    *has_errors = freya_diag_has_errors(&diags);
    capture = tmpfile();
    freya_diag_print(&diags, "test.frey", capture);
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

void test_regression_094_annotations(void) {
    /* Deprecated use warns W0001 with since/reason/replacement
       and still runs; self-recursion does not warn. */
    expect_warning(
        "@deprecated::warning(since = \"0.2.0\", reason = "
        "\"use fresh\", replacement = \"fresh\")\n"
        "function stale() -> int:\n"
        "\treturn 1\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(stale())\n"
        "end\n",
        "warning[W0001]");
    expect_warning(
        "@deprecated::warning(since = \"0.2.0\", reason = "
        "\"use fresh\", replacement = \"fresh\")\n"
        "function stale() -> int:\n"
        "\treturn 1\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(stale())\n"
        "end\n",
        "use 'fresh' instead");
    {
        char diagnostics[8192];
        int has_errors = 0;
        check_diagnostics(
            "@deprecated::warning(reason = \"old\")\n"
            "function fact(n: int) -> int:\n"
            "\tif n <= 1:\n"
            "\t\treturn 1\n"
            "\tend\n"
            "\treturn n * fact(n - 1)\n"
            "end\n"
            "function main() -> void:\n"
            "\tprint(1)\n"
            "end\n",
            diagnostics, sizeof diagnostics, &has_errors);
        TEST_ASSERT_FALSE(has_errors);
        TEST_ASSERT_NULL(strstr(diagnostics, "W0001"));
    }
    expect_output(
        "@deprecated::warning(reason = \"old\")\n"
        "function stale() -> int:\n"
        "\treturn 42\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(stale())\n"
        "end\n",
        "42\n");

    /* Discarded @must_use result warns W0002 and still runs;
       using the result does not warn. */
    expect_warning(
        "@must_use(reason = \"the value is the point\")\n"
        "function fresh() -> int:\n"
        "\treturn 2\n"
        "end\n"
        "function main() -> void:\n"
        "\tfresh()\n"
        "end\n",
        "warning[W0002]");
    expect_output(
        "@must_use\n"
        "function fresh() -> int:\n"
        "\treturn 42\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(fresh())\n"
        "end\n",
        "42\n");

    /* Block form, repeatable custom annotation, runtime
       reflection with defaults materialized, source retention
       absent. */
    expect_output(
        "import \"std/reflect\" as reflect\n"
        "import \"std/json\" as json\n"
        "pub annotation Route(target = [type, method, field], "
        "retention = runtime, repeatable = true):\n"
        "\tpath: string\n"
        "\tpriority: int = 7\n"
        "end\n"
        "pub annotation Internal(target = type, "
        "retention = source, repeatable = false):\n"
        "end\n"
        "@annotations[Route(path = \"/api\"), Internal]\n"
        "class Server:\n"
        "\t@Route(path = \"/port\")\n"
        "\tpub port: int\n"
        "\tpub init(port: int):\n"
        "\t\tself.port = port\n"
        "\tend\n"
        "\t@Route(path = \"/health\", priority = 1)\n"
        "\t@Route(path = \"/ready\")\n"
        "\tpub function health(self: Self) -> int:\n"
        "\t\treturn 200\n"
        "\tend\n"
        "end\n"
        "function main() -> void:\n"
        "\tmatch reflect::type_info(\"Server\"):\n"
        "\t\tSome(info):\n"
        "\t\t\tprint(len(info.annotations))\n"
        "\t\t\tprint(info.annotations[0].name)\n"
        "\t\t\tprint(json::stringify(info.annotations[0]"
        ".arguments.get(\"priority\")"
        ".unwrap_or(JsonValue::Null)))\n"
        "\t\t\tprint(len(reflect::annotations(info, \"Route\")))\n"
        "\t\t\tprint(len(info.fields[0].annotations))\n"
        "\t\t\tfor m: reflect::MethodInfo in info.methods:\n"
        "\t\t\t\tif m.name == \"health\":\n"
        "\t\t\t\t\tprint(len(m.annotations))\n"
        "\t\t\t\tend\n"
        "\t\t\tend\n"
        "\t\tend\n"
        "\t\tNone:\n"
        "\t\t\tprint(\"missing\")\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "1\nRoute\n7\n1\n1\n2\n");

    /* Inline hints reach the compiled program and generated
       C++: @inline emits the inline specifier, @noinline the
       platform noinline attribute. */
    {
        const char *source =
            "@inline\n"
            "function small(x: int) -> int:\n"
            "\treturn x + 1\n"
            "end\n"
            "@noinline\n"
            "function big(x: int) -> int:\n"
            "\treturn x + 2\n"
            "end\n"
            "function main() -> void:\n"
            "\tprint(small(40) + big(0))\n"
            "end\n";
        FreyaArena *arena = freya_arena_new();
        FreyaDiagList diags;
        FreyaProgram program;
        FreyaCompiledProgram *compiled;
        size_t i;
        int small_hint = 0;
        int big_hint = 0;
        char *generated;
        freya_diag_init(&diags);
        freya_comptime_register();
        memset(&program, 0, sizeof program);
        TEST_ASSERT_EQUAL_INT(
            0, freya_load_program_source(arena, "test.frey",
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
        generated = cpp_regression_generate(source);
        TEST_ASSERT_NOT_NULL(strstr(generated, "inline "));
        TEST_ASSERT_NOT_NULL(strstr(generated, "FRT_NOINLINE"));
        free(generated);
    }

    /* Unknown, misapplied, reserved, and malformed annotations
       are E0013 errors, never fake-accepted. */
    expect_error("@nope\n"
                 "function f() -> int:\n"
                 "\treturn 1\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tprint(f())\n"
                 "end\n",
                 "error[E0013]: unknown annotation '@nope'");
    expect_error("@must_use\n"
                 "struct S:\n"
                 "\tx: int\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tprint(1)\n"
                 "end\n",
                 "cannot be applied to a type");
    expect_error("@pure\n"
                 "function f() -> int:\n"
                 "\treturn 1\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tprint(f())\n"
                 "end\n",
                 "reserved");
    expect_error("@thread_safe\n"
                 "function f() -> int:\n"
                 "\treturn 1\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tprint(f())\n"
                 "end\n",
                 "reserved");
    expect_error("@stable\n"
                 "function f() -> int:\n"
                 "\treturn 1\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tprint(f())\n"
                 "end\n",
                 "reserved");
    expect_error("@experimental\n"
                 "function f() -> int:\n"
                 "\treturn 1\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tprint(f())\n"
                 "end\n",
                 "reserved");
    expect_error("@deprecated::error(reason = \"old\")\n"
                 "function f() -> int:\n"
                 "\treturn 1\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tprint(f())\n"
                 "end\n",
                 "E0013");
    expect_error("@must_use\n"
                 "function f() -> void:\n"
                 "\tprint(1)\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tf()\n"
                 "end\n",
                 "E0013");
    expect_error("@inline\n"
                 "@noinline\n"
                 "function f() -> int:\n"
                 "\treturn 1\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tprint(f())\n"
                 "end\n",
                 "E0013");
    expect_error("@must_use(reason = 1 + 2)\n"
                 "function f() -> int:\n"
                 "\treturn 1\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tprint(f())\n"
                 "end\n",
                 "E0013");
    /* Custom declaration discipline: missing options, wrong
       argument kind, missing required argument, duplicate
       argument, non-repeatable applied twice, wrong target. */
    expect_error("annotation Tag(retention = source):\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tprint(1)\n"
                 "end\n",
                 "E0013");
    expect_error("pub annotation Route(target = function, "
                 "retention = runtime, repeatable = false):\n"
                 "\tpath: string\n"
                 "end\n"
                 "@Route(path = 3)\n"
                 "function f() -> int:\n"
                 "\treturn 1\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tprint(f())\n"
                 "end\n",
                 "E0013");
    expect_error("pub annotation Route(target = function, "
                 "retention = runtime, repeatable = false):\n"
                 "\tpath: string\n"
                 "end\n"
                 "@Route\n"
                 "function f() -> int:\n"
                 "\treturn 1\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tprint(f())\n"
                 "end\n",
                 "E0013");
    expect_error("pub annotation Route(target = function, "
                 "retention = runtime, repeatable = false):\n"
                 "\tpath: string\n"
                 "end\n"
                 "@Route(path = \"/a\", path = \"/b\")\n"
                 "function f() -> int:\n"
                 "\treturn 1\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tprint(f())\n"
                 "end\n",
                 "E0013");
    expect_error("pub annotation Route(target = function, "
                 "retention = runtime, repeatable = false):\n"
                 "\tpath: string\n"
                 "end\n"
                 "@Route(path = \"/a\")\n"
                 "@Route(path = \"/b\")\n"
                 "function f() -> int:\n"
                 "\treturn 1\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tprint(f())\n"
                 "end\n",
                 "E0013");
    expect_error("pub annotation Route(target = function, "
                 "retention = runtime, repeatable = false):\n"
                 "\tpath: string\n"
                 "end\n"
                 "@Route(path = \"/a\")\n"
                 "struct S:\n"
                 "\tx: int\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tprint(1)\n"
                 "end\n",
                 "E0013");
    /* Misplaced annotation before an import. */
    expect_error("@inline\n"
                 "import \"std/math\" as math\n"
                 "function main() -> void:\n"
                 "\tprint(1)\n"
                 "end\n",
                 "misplaced annotation");
}
