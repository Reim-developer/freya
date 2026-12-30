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
   is the runtime error "native function 'native_add' is not registered" at
   the call site in the VM, with and without the JIT. */

static const char *host_program =
    "PRIVATE NATIVE FUNCTION native_add(IMMUTABLE VALUE x: integer, IMMUTABLE VALUE y: integer) RETURNS IMMUTABLE VALUE integer\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tprint(\"before\")\n"
    "\tprint(native_add(20, 22))\n"
    "END FUNCTION main\n";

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
        {"FROM std IMPORT typing\n"
        	"PRIVATE GENERIC NATIVE FUNCTION f(IMMUTABLE VALUE x: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T\n"
        	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        	"\tprint(1)\n"
        	"END FUNCTION main\n",
         "native function 'f' cannot be generic"},
        {"PRIVATE NATIVE FUNCTION f(IMMUTABLE VALUE x: integer = 1) RETURNS IMMUTABLE VALUE integer\n"
        	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        	"\tprint(f())\n"
        	"END FUNCTION main\n",
         "native parameter 'x' cannot be variadic, defaulted, "
         "or mutable variable"},
        {"PRIVATE NATIVE FUNCTION f(IMMUTABLE VALUE xs: integer...) RETURNS IMMUTABLE VALUE integer\n"
        	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        	"\tprint(f(1))\n"
        	"END FUNCTION main\n",
         "native parameter 'xs' cannot be variadic, defaulted, "
         "or mutable variable"},
        {"PRIVATE NATIVE FUNCTION f(MUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer\n"
        	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        	"\tMUTABLE VALUE VARIABLE y: integer = 1\n"
        	"\tprint(f(y))\n"
        	"END FUNCTION main\n",
         "native parameter 'x' cannot be variadic, defaulted, "
         "or mutable variable"},
        {"PRIVATE NATIVE FUNCTION f(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer\n"
        	"PRIVATE NATIVE FUNCTION f(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer\n"
        	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        	"\tprint(f(1))\n"
        	"END FUNCTION main\n",
         "function 'f' is already declared"},
        {"PRIVATE NATIVE FUNCTION main() RETURNS IMMUTABLE VALUE void\n",
         "main cannot be a foreign or native function"},
        {"PRIVATE NATIVE FUNCTION f(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
        	"\tRETURN x\n"
        	"END FUNCTION f\n"
        	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        	"\tprint(f(1))\n"
        	"END FUNCTION main\n",
         "expected a declaration"},
        {"PRIVATE UNSAFE NATIVE FUNCTION f(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer\n"
        	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        	"\tprint(UNSAFE f(1))\n"
        	"END FUNCTION main\n",
         "'FUNCTION' or 'FOREIGN FUNCTION' after 'UNSAFE'"},
        {"PRIVATE NATIVE FUNCTION f(IMMUTABLE VALUE x: Nope) RETURNS IMMUTABLE VALUE integer\n"
        	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        	"\tprint(f(1))\n"
        	"END FUNCTION main\n",
         "unknown type 'Nope'"},
        {"PRIVATE NATIVE FUNCTION f(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE string\n"
        	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        	"\tprint(f(1) + 1)\n"
        	"END FUNCTION main\n",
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
            "native function 'native_add' is not registered"));
    }

    /* A native function used as a value behaves like a
       registered one: the VM reports the call through the
       value at that call site. */
    result = run_source(
        "PRIVATE NATIVE FUNCTION native_add(IMMUTABLE VALUE x: integer, IMMUTABLE VALUE y: integer) RETURNS IMMUTABLE VALUE integer\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer, IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = native_add\n"
        "\tprint(f(20, 22))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_NOT_EQUAL_INT(0, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "native function 'native_add' is not registered"));

    /* host stays an ordinary identifier outside the
       declaration: a local and a field keep the name. */
    result = run_source(
        "PRIVATE STRUCTURE Config:\n"
        "\tPUBLIC MUTABLE VALUE FIELD host: string\n"
        "END STRUCTURE Config\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE host: integer = 41\n"
        "\tIMMUTABLE VALUE VARIABLE config: Config = NEW Config(host: \"example\")\n"
        "\tprint(host + 1)\n"
        "\tprint(config.host)\n"
        "END FUNCTION main\n");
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
        "PRIVATE NATIVE FUNCTION host_wait(IMMUTABLE VALUE ch: Channel OF integer) RETURNS IMMUTABLE VALUE integer\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(42)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\n", result.output);
}
