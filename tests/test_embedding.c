#include <stdlib.h>
#include <string.h>

#include <Freya.h>
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static int native_add(void *userdata, const FreyaEmbedValue *args,
                      size_t argc, FreyaEmbedValue *result_out,
                      char *error, size_t error_capacity) {
    (void)userdata;
    (void)error;
    (void)error_capacity;
    if (argc != 2) {
        return 1;
    }
    *result_out = freya_embed_int(args[0].int_value +
                                  args[1].int_value);
    return 0;
}

static int native_fail(void *userdata, const FreyaEmbedValue *args,
                       size_t argc, FreyaEmbedValue *result_out,
                       char *error, size_t error_capacity) {
    (void)userdata;
    (void)args;
    (void)argc;
    (void)result_out;
    snprintf(error, error_capacity, "native says no");
    return 1;
}

static void test_call_and_native(void) {
    FreyaEmbedVm *vm = freya_embed_create(NULL);
    FreyaEmbedKind params[2] = {FREYA_EMBED_INT, FREYA_EMBED_INT};
    FreyaEmbedValue args[1] = {freya_embed_int(20)};
    FreyaEmbedValue result;
    TEST_ASSERT_NOT_NULL(vm);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native(vm, "host_add", params, 2,
                                    FREYA_EMBED_INT, native_add,
                                    NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(
            vm, "test.frey",
            "private function compute(x: int) -> int:\n"
            "\treturn host_add(x, 22)\n"
            "end\n"
            "private function greet() -> string:\n"
            "\treturn \"hi\"\n"
            "end\n"));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "compute", args, 1,
                                           &result, NULL));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_INT, result.kind);
    TEST_ASSERT_EQUAL_INT64(42, result.int_value);
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "greet", NULL, 0,
                                           &result, NULL));
    TEST_ASSERT_EQUAL_STRING("hi", result.string_value);
    freya_embed_value_free(&result);
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_eval(vm, "compute(1)",
                                           &result, NULL));
    TEST_ASSERT_EQUAL_INT64(23, result.int_value);
    freya_embed_destroy(vm);
}

static void test_errors_are_values(void) {
    FreyaEmbedVm *vm = freya_embed_create(NULL);
    FreyaEmbedValue result;
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_load_source(vm, "bad.frey",
                                "private function f() -> int:\n"
                                "\treturn \"no\"\n"
                                "end\n"));
    TEST_ASSERT_NOT_EQUAL(0, freya_embed_last_error(vm)[0]);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(vm, "ok.frey",
                                "private function boom() -> int:\n"
                                "\tvar xs: int[] = [1]\n"
                                "\treturn xs[9]\n"
                                "end\n"));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_ERROR,
                          freya_embed_call(vm, "boom", NULL, 0,
                                           &result, NULL));
    TEST_ASSERT_NOT_NULL(
        strstr(freya_embed_last_error(vm), "out of bounds"));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_ERROR,
                          freya_embed_call(vm, "missing", NULL, 0,
                                           &result, NULL));
    freya_embed_destroy(vm);
}

static void test_native_error_propagates(void) {
    FreyaEmbedVm *vm = freya_embed_create(NULL);
    FreyaEmbedValue result;
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native(vm, "host_fail", NULL, 0,
                                    FREYA_EMBED_INT, native_fail,
                                    NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(vm, "t.frey",
                                "private function f() -> int:\n"
                                "\treturn host_fail()\n"
                                "end\n"));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_ERROR,
                          freya_embed_call(vm, "f", NULL, 0,
                                           &result, NULL));
    TEST_ASSERT_NOT_NULL(
        strstr(freya_embed_last_error(vm), "native says no"));
    freya_embed_destroy(vm);
}

static void test_capability_sandbox(void) {
    FreyaEmbedConfig config;
    FreyaEmbedVm *vm;
    FreyaEmbedValue result;
    memset(&config, 0, sizeof config);
    config.capabilities = 0; /* grant nothing */
    vm = freya_embed_create(&config);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(
            vm, "t.frey",
            "import \"std/fs\" as fs\n"
            "private function read_it() -> Result<string, string>:\n"
            "\treturn fs::read(\"secret.txt\")\n"
            "end\n"
            "private function pure() -> int:\n"
            "\treturn 7\n"
            "end\n"));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_ERROR,
                          freya_embed_call(vm, "read_it", NULL, 0,
                                           &result, NULL));
    TEST_ASSERT_NOT_NULL(
        strstr(freya_embed_last_error(vm), "capability"));
    /* The VM stays usable after a capability denial. */
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "pure", NULL, 0,
                                           &result, NULL));
    TEST_ASSERT_EQUAL_INT64(7, result.int_value);
    freya_embed_destroy(vm);
}

static void test_instruction_budget(void) {
    FreyaEmbedConfig config;
    FreyaEmbedVm *vm;
    FreyaEmbedValue result;
    memset(&config, 0, sizeof config);
    config.capabilities = FREYA_EMBED_CAP_ALL;
    config.instruction_budget = 100000;
    vm = freya_embed_create(&config);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(
            vm, "t.frey",
            "private function spin() -> int:\n"
            "\tmutable var total: int = 0\n"
            "\twhile true:\n"
            "\t\ttotal += 1\n"
            "\tend\n"
            "\treturn total\n"
            "end\n"));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_ERROR,
                          freya_embed_call(vm, "spin", NULL, 0,
                                           &result, NULL));
    TEST_ASSERT_NOT_NULL(
        strstr(freya_embed_last_error(vm), "budget"));
    freya_embed_destroy(vm);
}

static void test_memory_cap_recovers(void) {
    FreyaEmbedConfig config;
    FreyaEmbedVm *vm;
    FreyaEmbedValue result;
    memset(&config, 0, sizeof config);
    config.capabilities = FREYA_EMBED_CAP_ALL;
    config.memory_cap = 65536;
    vm = freya_embed_create(&config);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(
            vm, "t.frey",
            "private function grow() -> int:\n"
            "\tmutable var xs: string[] = []\n"
            "\tfor i: int in 0..100000:\n"
            "\t\txs.push(\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\")\n"
            "\tend\n"
            "\treturn len(xs)\n"
            "end\n"
            "private function pure() -> int:\n"
            "\treturn 1\n"
            "end\n"));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_ERROR,
                          freya_embed_call(vm, "grow", NULL, 0,
                                           &result, NULL));
    TEST_ASSERT_NOT_NULL(
        strstr(freya_embed_last_error(vm), "memory cap"));
    /* Recovered: the next call runs on the same VM. */
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "pure", NULL, 0,
                                           &result, NULL));
    TEST_ASSERT_EQUAL_INT64(1, result.int_value);
    freya_embed_destroy(vm);
}

static void test_exit_is_value(void) {
    FreyaEmbedConfig config;
    FreyaEmbedVm *vm;
    int exit_code = -1;
    memset(&config, 0, sizeof config);
    config.capabilities = FREYA_EMBED_CAP_EXIT;
    vm = freya_embed_create(&config);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(vm, "t.frey",
                                "private function main() -> void:\n"
                                "\texit(3)\n"
                                "end\n"));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_EXITED,
        freya_embed_run_main(vm, &exit_code));
    TEST_ASSERT_EQUAL_INT(3, exit_code);
    freya_embed_destroy(vm);
}

static int host_sum(void *userdata, const FreyaEmbedValue *args,
                    size_t argc, FreyaEmbedValue *result_out,
                    char *error, size_t error_capacity) {
    int64_t total = 0;
    size_t i;
    (void)userdata;
    (void)error;
    (void)error_capacity;
    if (argc != 1 || args[0].kind != FREYA_EMBED_ARRAY) {
        return 1;
    }
    for (i = 0; i < args[0].count; i++) {
        total += args[0].items[i].int_value;
    }
    *result_out = freya_embed_int(total);
    return 0;
}

static void test_value_trees_and_typed_native(void) {
    FreyaEmbedVm *vm = freya_embed_create(NULL);
    FreyaEmbedValue result;
    FreyaEmbedValue *items =
        (FreyaEmbedValue *)calloc(3, sizeof *items);
    FreyaEmbedValue arg;
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native_typed(
            vm, "host_sum", "Function(int[]) -> int", host_sum, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(
            vm, "t.frey",
            "private struct Point:\n"
            "\tpublic x: int\n"
            "\tpublic y: int\n"
            "end\n"
            "private function make(xs: int[]) -> Point:\n"
            "\treturn Point { x: host_sum(xs), y: len(xs) }\n"
            "end\n"
            "private function tally() -> Map<string, int>:\n"
            "\treturn Map<string, int> { \"a\": 1, \"b\": 2 }\n"
            "end\n"));
    items[0] = freya_embed_int(10);
    items[1] = freya_embed_int(20);
    items[2] = freya_embed_int(12);
    arg = freya_embed_array(items, 3);
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "make", &arg, 1,
                                           &result, NULL));
    freya_embed_value_free(&arg);
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_STRUCT, result.kind);
    TEST_ASSERT_EQUAL_STRING("Point", result.type_name);
    TEST_ASSERT_EQUAL_INT64(42, result.items[0].int_value);
    TEST_ASSERT_EQUAL_INT64(3, result.items[1].int_value);
    freya_embed_value_free(&result);
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "tally", NULL, 0,
                                           &result, NULL));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_MAP, result.kind);
    TEST_ASSERT_EQUAL_UINT(2, result.count);
    freya_embed_value_free(&result);
    freya_embed_destroy(vm);
}


static int native_identity(void *userdata,
                           const FreyaEmbedValue *args,
                           size_t argc,
                           FreyaEmbedValue *result_out,
                           char *error,
                           size_t error_capacity) {
    (void)userdata;
    (void)error;
    (void)error_capacity;
    if (argc != 1) return 1;
    *result_out = freya_embed_int(args[0].int_value);
    return 0;
}

/* A source host declaration and a registration of the same
   name and signature are one host function: the declaration
   is satisfied, never duplicated. A declaration nobody
   registered loads and type-checks, and calling it is the
   runtime error "host function is not registered", without
   disturbing the indices of registered natives beside it. */
static void test_declared_host_functions(void) {
    FreyaEmbedVm *vm = freya_embed_create(NULL);
    FreyaEmbedKind params[2] = {FREYA_EMBED_INT, FREYA_EMBED_INT};
    FreyaEmbedValue args[1] = {freya_embed_int(20)};
    FreyaEmbedValue result;
    char *generated = NULL;
    const char *slot;
    TEST_ASSERT_NOT_NULL(vm);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native(vm, "host_add", params, 2,
                                    FREYA_EMBED_INT, native_add,
                                    NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native_typed(
            vm, "host_sum", "Function(int[]) -> int", host_sum, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native_typed(
            vm, "host_count", "Function(int) -> int", native_identity,
            NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(
            vm, "declared.frey",
            "private type Count = int\n"
            "private host function host_count(x: Count) -> Count\n"

            "private host function host_missing(x: int) -> int\n"
            "private host function host_add(x: int, y: int) -> int\n"
            "private host function host_sum(xs: int[]) -> int\n"
            "private function compute(x: int) -> int:\n"
            "\tvar add: Function(int, int) -> int = host_add\n"
            "\treturn add(x, 22) + host_sum([1, 2, 3]) - 6"
            " + host_count(0)\n"
            "end\n"
            "private function missing(x: int) -> int:\n"
            "\treturn host_missing(x)\n"
            "end\n"));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "compute", args, 1,
                                           &result, NULL));
    TEST_ASSERT_EQUAL_INT64(42, result.int_value);
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_ERROR,
                          freya_embed_call(vm, "missing", args, 1,
                                           &result, NULL));
    TEST_ASSERT_NOT_NULL(strstr(freya_embed_last_error(vm),
                                "host function is not "
                                "registered"));
    /* Generation from the same declarations emits one slot
       per reachable host function, registered or not. */
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_generate_cpp(
            vm, "declared.frey",
            "private host function host_missing(x: int) -> int\n"
            "private host function host_add(x: int, y: int) -> int\n"
            "private function main() -> void:\n"
            "\tprint(host_add(20, 22) + host_missing(0))\n"
            "end\n",
            &generated));
    TEST_ASSERT_NOT_NULL(generated);
    slot = strstr(generated, "{\"host_add\", nullptr, nullptr}");
    TEST_ASSERT_NOT_NULL(slot);
    TEST_ASSERT_NULL(strstr(slot + 1,
                            "{\"host_add\", nullptr, nullptr}"));
    TEST_ASSERT_NOT_NULL(strstr(
        generated, "{\"host_missing\", nullptr, nullptr}"));
    free(generated);
    freya_embed_destroy(vm);
}


static int native_shift(void *userdata,
                        const FreyaEmbedValue *args, size_t argc,
                        FreyaEmbedValue *result_out, char *error,
                        size_t error_capacity) {
    FreyaEmbedValue *fields;
    const char **names;
    (void)userdata;
    (void)error;
    (void)error_capacity;
    if (argc != 1 || args[0].kind != FREYA_EMBED_STRUCT ||
        args[0].count != 2) {
        return 1;
    }
    fields = (FreyaEmbedValue *)calloc(2, sizeof *fields);
    names = (const char **)calloc(2, sizeof *names);
    fields[0] = freya_embed_int(args[0].items[0].int_value + 10);
    fields[1] = freya_embed_int(args[0].items[1].int_value + 20);
    names[0] = "x";
    names[1] = "y";
    *result_out =
        freya_embed_struct(args[0].type_name, names, fields, 2);
    free((void *)names);
    return 0;
}

/* A public host declaration in an imported module registers
   under its declared name, and a typed registration written
   with the bare struct name matches the module-qualified
   declared type. */
static void test_imported_declared_host_function(void) {
    const char *lib_path = "test_host_decl_lib.frey";
    FILE *lib = fopen(lib_path, "wb");
    FreyaEmbedVm *vm;
    FreyaEmbedValue result;
    TEST_ASSERT_NOT_NULL(lib);
    fputs("public struct Point:\n"
          "\tpublic x: int\n"
          "\tpublic y: int\n"
          "end\n"
          "\n"
          "public host function host_shift(p: Point) -> Point\n"
          "\n"
          "public function shifted() -> Point:\n"
          "\treturn host_shift(Point { x: 1, y: 2 })\n"
          "end\n",
          lib);
    fclose(lib);
    vm = freya_embed_create(NULL);
    TEST_ASSERT_NOT_NULL(vm);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native_typed(
            vm, "host_shift", "Function(Point) -> Point", native_shift,
            NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(
            vm, "test_host_decl_main.frey",
            "import \"test_host_decl_lib\" as lib\n"
            "private function compute() -> int:\n"
            "\tvar p: lib::Point = lib::shifted()\n"
            "\tvar q: lib::Point = lib::host_shift(p)\n"
            "\treturn q.x + q.y\n"
            "end\n"));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "compute", NULL, 0,
                                           &result, NULL));
    TEST_ASSERT_EQUAL_INT64(63, result.int_value);
    freya_embed_destroy(vm);
    remove(lib_path);
}

static void test_declared_host_signature_mismatch(void) {
    static const char *const sources[] = {
        /* Return kind differs from the scalar registration. */
        "private host function host_add(x: int, y: int) -> string\n"
        "private function f() -> string:\n"
        "\treturn host_add(1, 2)\n"
        "end\n",
        /* Arity differs from the scalar registration. */
        "private host function host_add(x: int) -> int\n"
        "private function f() -> int:\n"
        "\treturn host_add(1)\n"
        "end\n",
        /* Parameter type differs from the typed registration. */
        "private host function host_sum(xs: string[]) -> int\n"
        "private function f() -> int:\n"
        "\treturn host_sum([\"a\"])\n"
        "end\n",
    };
    size_t i;
    for (i = 0; i < sizeof sources / sizeof sources[0]; i++) {
        FreyaEmbedVm *vm = freya_embed_create(NULL);
        FreyaEmbedKind params[2] = {FREYA_EMBED_INT,
                                    FREYA_EMBED_INT};
        char *generated = NULL;
        TEST_ASSERT_NOT_NULL(vm);
        TEST_ASSERT_EQUAL_INT(
            FREYA_EMBED_OK,
            freya_embed_register_native(vm, "host_add", params,
                                        2, FREYA_EMBED_INT,
                                        native_add, NULL));
        TEST_ASSERT_EQUAL_INT(
            FREYA_EMBED_OK,
            freya_embed_register_native_typed(
                vm, "host_sum", "Function(int[]) -> int", host_sum,
                NULL));
        TEST_ASSERT_EQUAL_INT(
            FREYA_EMBED_ERROR,
            freya_embed_load_source(vm, "mismatch.frey",
                                    sources[i]));
        TEST_ASSERT_NOT_NULL(strstr(
            freya_embed_last_error(vm),
            "declaration does not match the registered "
            "native signature"));
        TEST_ASSERT_EQUAL_INT(
            FREYA_EMBED_ERROR,
            freya_embed_generate_cpp(
                vm, "mismatch.frey",
                "private host function host_add(x: int) -> int\n"
                "private function main() -> void:\n"
                "\tprint(host_add(1))\n"
                "end\n",
                &generated));
        TEST_ASSERT_NULL(generated);
        freya_embed_destroy(vm);
    }
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_call_and_native);
    RUN_TEST(test_errors_are_values);
    RUN_TEST(test_native_error_propagates);
    RUN_TEST(test_capability_sandbox);
    RUN_TEST(test_instruction_budget);
    RUN_TEST(test_memory_cap_recovers);
    RUN_TEST(test_exit_is_value);
    RUN_TEST(test_value_trees_and_typed_native);
    RUN_TEST(test_declared_host_functions);
    RUN_TEST(test_declared_host_signature_mismatch);
    RUN_TEST(test_imported_declared_host_function);
    return UNITY_END();
}
