#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"
#include "../test_util.h"

/* Regression: a native function could only enter a program by
   registering a native through the embedding API, so source
   had no declaration naming the safe host boundary the way
   unsafe extern names the unsafe one. A source declaration,
   native function name(params) returns type, now does: it
   type-checks like any function, and an unregistered call
   is the runtime error "native function is not registered" at
   the call site in the VM, with and without the JIT. */

static const char *host_program =
    "private native function native_add(x: integer, y: integer) returns integer\n"
    "\n"
    "private function main() returns void:\n"
    "\tprint(\"before\")\n"
    "\tprint(native_add(20, 22))\n"
    "end\n";

static void expect_rejected(const char *source,
                            const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_NOT_EQUAL_INT_MESSAGE(0, result.status, source);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle), result.diagnostics);
}

void test_regression_073_host_function_declarations(void) {
    RunResult result;
    size_t i;
    static const struct {
        const char *source;
        const char *needle;
    } rejected[] = {
        {"import std::typing from std as typing\n" "private generic native function f(x: T) where T: typing::AnyType returns T\n"
         "private function main() returns void:\n"
         "\tprint(1)\n"
         "end\n",
         "native function 'f' cannot be generic"},
        {"private native function f(x: integer = 1) returns integer\n"
         "private function main() returns void:\n"
         "\tprint(f())\n"
         "end\n",
         "native parameter 'x' cannot be variadic, defaulted, "
         "or mutable variable"},
        {"private native function f(xs: integer...) returns integer\n"
         "private function main() returns void:\n"
         "\tprint(f(1))\n"
         "end\n",
         "native parameter 'xs' cannot be variadic, defaulted, "
         "or mutable variable"},
        {"private native function f(mutable variable x: integer) returns integer\n"
         "private function main() returns void:\n"
         "\tmutable variable y: integer = 1\n"
         "\tprint(f(y))\n"
         "end\n",
         "native parameter 'x' cannot be variadic, defaulted, "
         "or mutable variable"},
        {"private native function f(x: integer) returns integer\n"
         "private native function f(x: integer) returns integer\n"
         "private function main() returns void:\n"
         "\tprint(f(1))\n"
         "end\n",
         "function 'f' is already declared"},
        {"private native function main() returns void\n",
         "main cannot be a foreign or native function"},
        {"private native function f(x: integer) returns integer:\n"
         "\treturn x\n"
         "end\n"
         "private function main() returns void:\n"
         "\tprint(f(1))\n"
         "end\n",
         "expected a declaration"},
        {"private unsafe native function f(x: integer) returns integer\n"
         "private function main() returns void:\n"
         "\tprint(unsafe f(1))\n"
         "end\n",
         "'function' or 'foreign function' after 'unsafe'"},
        {"private native function f(x: Nope) returns integer\n"
         "private function main() returns void:\n"
         "\tprint(f(1))\n"
         "end\n",
         "unknown type 'Nope'"},
        {"private native function f(x: integer) returns string\n"
         "private function main() returns void:\n"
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
            "test.frey:5:8: error[E1006]: native function is "
            "not registered"));
    }

    /* A native function used as a value behaves like a
       registered one: the VM reports the call through the
       value at that call site. */
    result = run_source(
        "private native function native_add(x: integer, y: integer) returns integer\n"
        "private function main() returns void:\n"
        "\tvariable f: Function(integer, integer) returns integer = native_add\n"
        "\tprint(f(20, 22))\n"
        "end\n");
    TEST_ASSERT_NOT_EQUAL_INT(0, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "test.frey:4:8: error[E1006]: native function is not "
        "registered"));

    /* host stays an ordinary identifier outside the
       declaration: a local and a field keep the name. */
    result = run_source(
        "private structure Config:\n"
        "\tpublic field host: string\n"
        "end\n"
        "\n"
        "private function main() returns void:\n"
        "\tvariable host: integer = 41\n"
        "\tvariable config: Config = new Config(host: \"example\")\n"
        "\tprint(host + 1)\n"
        "\tprint(config.host)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\nexample\n", result.output);

    for (i = 0; i < sizeof rejected / sizeof rejected[0]; i++) {
        expect_rejected(rejected[i].source, rejected[i].needle);
    }

    /* An unreachable native declaration with no value-tree
       form is silent: only reachable declarations are
       diagnosed, exactly as for a registered native. */
    result = run_source(
        "private native function host_wait(ch: Channel<integer>) returns integer\n"
        "private function main() returns void:\n"
        "\tprint(42)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\n", result.output);
}
