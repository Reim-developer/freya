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
            "function compute(x: int) -> int:\n"
            "\treturn host_add(x, 22)\n"
            "end\n"
            "function greet() -> string:\n"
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
                                "function f() -> int:\n"
                                "\treturn \"no\"\n"
                                "end\n"));
    TEST_ASSERT_NOT_EQUAL(0, freya_embed_last_error(vm)[0]);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(vm, "ok.frey",
                                "function boom() -> int:\n"
                                "\tlet xs: int[] = [1]\n"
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
                                "function f() -> int:\n"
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
            "function read_it() -> Result<string, string>:\n"
            "\treturn fs.read(\"secret.txt\")\n"
            "end\n"
            "function pure() -> int:\n"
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
            "function spin() -> int:\n"
            "\tvar total: int = 0\n"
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
            "function grow() -> int:\n"
            "\tvar xs: string[] = []\n"
            "\tfor i: int in 0..100000:\n"
            "\t\txs.push(\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\")\n"
            "\tend\n"
            "\treturn len(xs)\n"
            "end\n"
            "function pure() -> int:\n"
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
                                "function main() -> void:\n"
                                "\tstd.exit(3)\n"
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
            vm, "host_sum", "fn(int[]) -> int", host_sum, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(
            vm, "t.frey",
            "struct Point:\n"
            "\tx: int\n"
            "\ty: int\n"
            "end\n"
            "function make(xs: int[]) -> Point:\n"
            "\treturn Point { x: host_sum(xs), y: len(xs) }\n"
            "end\n"
            "function tally() -> Map<string, int>:\n"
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
    return UNITY_END();
}
