#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"
#include "cpp_program.h"

/* Regression: a host function could only enter a program by
   registering a native through the embedding API, so the CLI
   could neither run nor generate a program that calls one:
   freya build --target cpp had no declaration to generate a
   wrapper from. A source declaration, host function
   name(params) -> type, now names the safe host boundary the
   way unsafe extern names the unsafe one. The declaration
   type-checks like any function, an unregistered call is the
   runtime error "host function is not registered" at the call
   site in the VM and in generated C++, and a host translation
   unit registers the callback by the declared name before
   main. */

static const char *host_program =
    "private host function host_add(x: int, y: int) -> int\n"
    "\n"
    "private function main() -> void:\n"
    "\tprint(\"before\")\n"
    "\tprint(host_add(20, 22))\n"
    "end\n";

static const char *host_translation_unit =
    "#include <cstddef>\n"
    "#include <cstdint>\n"
    "enum FreyaCppHostKind { FREYA_CPP_HOST_VOID = 0,\n"
    "    FREYA_CPP_HOST_INT, FREYA_CPP_HOST_FLOAT,\n"
    "    FREYA_CPP_HOST_BOOL, FREYA_CPP_HOST_STRING,\n"
    "    FREYA_CPP_HOST_ARRAY, FREYA_CPP_HOST_MAP,\n"
    "    FREYA_CPP_HOST_STRUCT, FREYA_CPP_HOST_TUPLE,\n"
    "    FREYA_CPP_HOST_ENUM, FREYA_CPP_HOST_SET,\n"
    "    FREYA_CPP_HOST_RANGE, FREYA_CPP_HOST_PTR };\n"
    "struct FreyaCppHostValue {\n"
    "    FreyaCppHostKind kind;\n"
    "    std::int64_t int_value;\n"
    "    double float_value;\n"
    "    int bool_value;\n"
    "    const char* string_value;\n"
    "    FreyaCppHostValue* items;\n"
    "    FreyaCppHostValue* keys;\n"
    "    const char** field_names;\n"
    "    const char* type_name;\n"
    "    std::size_t count;\n"
    "};\n"
    "typedef int (*FreyaCppHostCallback)(\n"
    "    void*, const FreyaCppHostValue*, std::size_t,\n"
    "    FreyaCppHostValue*, char*, std::size_t);\n"
    "extern \"C\" int freya_cpp_register_host(\n"
    "    const char*, FreyaCppHostCallback, void*);\n"
    "static int host_add(void*, const FreyaCppHostValue* args,\n"
    "                    std::size_t argc,\n"
    "                    FreyaCppHostValue* out, char*,\n"
    "                    std::size_t) {\n"
    "    if (argc != 2) return 1;\n"
    "    *out = FreyaCppHostValue{};\n"
    "    out->kind = FREYA_CPP_HOST_INT;\n"
    "    out->int_value = args[0].int_value + args[1].int_value;\n"
    "    return 0;\n"
    "}\n"
    "static int registered = freya_cpp_register_host(\n"
    "    \"host_add\", host_add, nullptr);\n";

static void expect_rejected(const char *source,
                            const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_NOT_EQUAL_INT_MESSAGE(0, result.status, source);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle), result.diagnostics);
}

void test_regression_073_host_function_declarations(void) {
    RunResult result;
    char *generated;
    char *out = NULL;
    char *err = NULL;
    int status;
    size_t i;
    static const struct {
        const char *source;
        const char *needle;
    } rejected[] = {
        {"private host function f<T>(x: T) -> T\n"
         "private function main() -> void:\n"
         "\tprint(1)\n"
         "end\n",
         "private host function 'f' cannot be generic"},
        {"private host function f(x: int = 1) -> int\n"
         "private function main() -> void:\n"
         "\tprint(f())\n"
         "end\n",
         "host parameter 'x' cannot be variadic, defaulted, "
         "or mutable var"},
        {"private host function f(xs: int...) -> int\n"
         "private function main() -> void:\n"
         "\tprint(f(1))\n"
         "end\n",
         "host parameter 'xs' cannot be variadic, defaulted, "
         "or mutable var"},
        {"private host function f(mutable var x: int) -> int\n"
         "private function main() -> void:\n"
         "\tmutable var y: int = 1\n"
         "\tprint(f(y))\n"
         "end\n",
         "host parameter 'x' cannot be variadic, defaulted, "
         "or mutable var"},
        {"private host function f(x: int) -> int\n"
         "private host function f(x: int) -> int\n"
         "private function main() -> void:\n"
         "\tprint(f(1))\n"
         "end\n",
         "private function 'f' is already declared"},
        {"private host function main() -> void\n",
         "main cannot be an extern or host function"},
        {"private host function f(x: int) -> int:\n"
         "\treturn x\n"
         "end\n"
         "private function main() -> void:\n"
         "\tprint(f(1))\n"
         "end\n",
         "expected a declaration"},
        {"private unsafe host function f(x: int) -> int\n"
         "private function main() -> void:\n"
         "\tprint(unsafe f(1))\n"
         "end\n",
         "'function' or 'extern function' after 'unsafe'"},
        {"private host function f(x: Nope) -> int\n"
         "private function main() -> void:\n"
         "\tprint(f(1))\n"
         "end\n",
         "unknown type 'Nope'"},
        {"private host function f(x: int) -> string\n"
         "private function main() -> void:\n"
         "\tprint(f(1) + 1)\n"
         "end\n",
         "arithmetic requires two numeric operands"},
    };

    /* The declaration checks, and the unregistered call is a
       runtime error at the call site, with and without the
       JIT: never an unknown-name diagnostic. */
    for (i = 0; i < 2; i++) {
        result = run_source_options(host_program, (int)i, 1);
        TEST_ASSERT_NOT_EQUAL_INT(0, result.status);
        TEST_ASSERT_EQUAL_STRING("before\n", result.output);
        TEST_ASSERT_NOT_NULL(strstr(
            result.diagnostics,
            "test.frey:5:8: error[E1006]: host function is "
            "not registered"));
    }

    /* A host function used as a value behaves like a
       registered one: the VM reports the call through the
       value at that call site. */
    result = run_source(
        "private host function host_add(x: int, y: int) -> int\n"
        "private function main() -> void:\n"
        "\tvar f: Function(int, int) -> int = host_add\n"
        "\tprint(f(20, 22))\n"
        "end\n");
    TEST_ASSERT_NOT_EQUAL_INT(0, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "test.frey:4:8: error[E1006]: host function is not "
        "registered"));

    /* Concise files write the same declaration and call it by
       juxtaposition. */
    result = run_source(
        "enable: concise;\n"
        "\n"
        "private host function host_add(x: int, y: int) -> int\n"
        "\n"
        "main = print $ host_add 20 22\n");
    TEST_ASSERT_NOT_EQUAL_INT(0, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "host function is not "
                                "registered"));

    /* host stays an ordinary identifier outside the
       declaration: a local and a field keep the name. */
    result = run_source(
        "private struct Config:\n"
        "\tpublic host: string\n"
        "end\n"
        "\n"
        "private function main() -> void:\n"
        "\tvar host: int = 41\n"
        "\tvar config: Config = Config { host: \"example\" }\n"
        "\tprint(host + 1)\n"
        "\tprint(config.host)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\nexample\n", result.output);

    for (i = 0; i < sizeof rejected / sizeof rejected[0]; i++) {
        expect_rejected(rejected[i].source, rejected[i].needle);
    }

    /* Generation emits the registration contract and one slot
       under the declared name; linking a host translation
       unit that registers before main runs the program, and
       linking none reports the same runtime error. */
    generated = cpp_regression_generate(host_program);
    TEST_ASSERT_NOT_NULL(strstr(
        generated, "extern \"C\" int freya_cpp_register_host("));
    TEST_ASSERT_NOT_NULL(
        strstr(generated, "{\"host_add\", nullptr, nullptr}"));
    status = cpp_regression_build_run("hostdecl", generated,
                                      host_translation_unit,
                                      &out, &err);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, status, err);
    TEST_ASSERT_EQUAL_STRING("before\n42\n", out);
    free(out);
    free(err);
    out = NULL;
    err = NULL;
    status = cpp_regression_build_run("hostdecl-bare", generated,
                                      NULL, &out, &err);
    TEST_ASSERT_NOT_EQUAL_INT(0, status);
    TEST_ASSERT_EQUAL_STRING("before\n", out);
    TEST_ASSERT_NOT_NULL(
        strstr(err, "host function is not registered"));
    free(out);
    free(err);
    free(generated);

    /* Only reachable host declarations generate or diagnose:
       an unreachable signature with no value-tree form is
       silent, exactly as for a registered native. */
    generated = cpp_regression_generate(
        "private host function host_wait(ch: Channel<int>) -> int\n"
        "private function main() -> void:\n"
        "\tprint(42)\n"
        "end\n");
    TEST_ASSERT_NULL(strstr(generated, "host_wait"));
    free(generated);
}
