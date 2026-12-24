#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <direct.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <Freya.h>
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static int make_dir(const char *path) {
#if defined(_WIN32)
    return _mkdir(path);
#else
    return mkdir(path, 0777);
#endif
}

static int remove_dir(const char *path) {
#if defined(_WIN32)
    return _rmdir(path);
#else
    return rmdir(path);
#endif
}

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
            "import std::fs from std as fs\n"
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
    const char *dir = "test_host_decl_tmp";
    const char *lib_path = "test_host_decl_tmp/lib.frey";
    const char *build_path = "test_host_decl_tmp/build.frey";
    FILE *lib;
    FILE *build;
    FreyaEmbedVm *vm;
    FreyaEmbedValue result;
    remove(lib_path);
    remove(build_path);
    remove_dir(dir);
    TEST_ASSERT_EQUAL_INT(0, make_dir(dir));
    lib = fopen(lib_path, "wb");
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
    build = fopen(build_path, "wb");
    TEST_ASSERT_NOT_NULL(build);
    fputs("import std::build from std as build\n\n"
          "public function targets(b: build::Builder) -> "
          "build::Graph:\n"
          "\tb.crate(\"lib\", root: \"lib.frey\")\n"
          "\tvar app: build::Target = b.freya_binary(\"app\", "
          "entry: \"main.frey\", srcs: [\"lib.frey\"])\n"
          "\treturn b.graph([app])\nend\n",
          build);
    fclose(build);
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
            vm, "test_host_decl_tmp/main.frey",
            "import lib from lib\n"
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
    remove(build_path);
    remove_dir(dir);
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


/* The embedding contract at its edges: NULL arguments are
   errors (never crashes), registration is before load and
   once per name, and every refusal carries its message in
   freya_embed_last_error. */
static void test_embed_null_and_registration_edges(void) {
    FreyaEmbedVm *vm;
    FreyaEmbedKind params[1] = {FREYA_EMBED_INT};
    FreyaEmbedValue result;
    char *generated = NULL;
    int exit_code = -1;
    TEST_ASSERT_EQUAL_STRING("", freya_embed_last_error(NULL));
    freya_embed_destroy(NULL);
    freya_embed_value_free(NULL);
    TEST_ASSERT_TRUE(freya_embed_version() != NULL);
    TEST_ASSERT_NOT_NULL(strchr(freya_embed_version(), '.'));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_register_native(NULL, "f", params, 1,
                                    FREYA_EMBED_INT,
                                    native_identity, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_load_source(NULL, "t.frey", ""));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_call(NULL, "f", NULL, 0, &result,
                         &exit_code));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_run_main(NULL, &exit_code));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_eval(NULL, "1", &result, &exit_code));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_generate_cpp(NULL, "t.frey", "",
                                 &generated));
    TEST_ASSERT_NULL(generated);
    vm = freya_embed_create(NULL);
    TEST_ASSERT_NOT_NULL(vm);
    TEST_ASSERT_EQUAL_STRING("", freya_embed_last_error(vm));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_register_native(vm, NULL, params, 1,
                                    FREYA_EMBED_INT,
                                    native_identity, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_register_native(vm, "f", params, 1,
                                    FREYA_EMBED_INT, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_register_native(vm, "f", params, 17,
                                    FREYA_EMBED_INT,
                                    native_identity, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native(vm, "ident", params, 1,
                                    FREYA_EMBED_INT,
                                    native_identity, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_register_native(vm, "ident", params, 1,
                                    FREYA_EMBED_INT,
                                    native_identity, NULL));
    TEST_ASSERT_NOT_NULL(strstr(freya_embed_last_error(vm),
                                "already registered"));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native_typed(
            vm, "typed_ident", "Function(int) -> int",
            native_identity, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_register_native_typed(
            vm, "typed_ident", "Function(int) -> int",
            native_identity, NULL));
    TEST_ASSERT_NOT_NULL(strstr(freya_embed_last_error(vm),
                                "already registered"));
    /* A typed signature is parsed when a declaration of
       the same name is loaded, not at registration. */
    {
        FreyaEmbedVm *bad = freya_embed_create(NULL);
        TEST_ASSERT_NOT_NULL(bad);
        TEST_ASSERT_EQUAL_INT(
            FREYA_EMBED_OK,
            freya_embed_register_native_typed(
                bad, "broken", "not a signature",
                native_identity, NULL));
        TEST_ASSERT_EQUAL_INT(
            FREYA_EMBED_ERROR,
            freya_embed_load_source(
                bad, "t.frey",
                "private host function broken(x: int) -> "
                "int\n"
                "private function f(x: int) -> int:\n"
                "\treturn broken(x)\n"
                "end\n"));
        TEST_ASSERT_NOT_NULL(strstr(
            freya_embed_last_error(bad), "signature"));
        freya_embed_destroy(bad);
    }
    /* Calls before any load, and registration after load. */
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_call(vm, "ident", NULL, 0, &result, NULL));
    TEST_ASSERT_NOT_NULL(strstr(freya_embed_last_error(vm),
                                "no program loaded"));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR, freya_embed_run_main(vm, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(
            vm, "t.frey",
            "private function f(x: int) -> int:\n"
            "\treturn ident(x) + 1\n"
            "end\n"));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_register_native(vm, "late", params, 1,
                                    FREYA_EMBED_INT,
                                    native_identity, NULL));
    TEST_ASSERT_NOT_NULL(strstr(freya_embed_last_error(vm),
                                "before loading source"));
    freya_embed_destroy(vm);
}

static void test_embed_call_edges(void) {
    FreyaEmbedVm *vm = freya_embed_create(NULL);
    FreyaEmbedValue arg = freya_embed_int(41);
    FreyaEmbedValue wrong = freya_embed_string("nope");
    FreyaEmbedValue result;
    int exit_code = -1;
    TEST_ASSERT_NOT_NULL(vm);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(
            vm, "t.frey",
            "private function f(x: int) -> int:\n"
            "\treturn x + 1\n"
            "end\n"
            "private async function fetch(x: int) -> "
            "Future<int>:\n"
            "\treturn x\n"
            "end\n"
            "private generator function gen() -> "
            "Iterator<int>:\n"
            "\tyield 1\n"
            "end\n"
            "private function boom() -> int:\n"
            "\treturn 1 / 0\n"
            "end\n"));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "f", &arg, 1,
                                           &result, NULL));
    TEST_ASSERT_EQUAL_INT64(42, result.int_value);
    freya_embed_value_free(&result);
    /* A NULL result_out still runs the call. */
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "f", &arg, 1,
                                           NULL, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_call(vm, "absent", NULL, 0, &result,
                         NULL));
    TEST_ASSERT_NOT_NULL(strstr(freya_embed_last_error(vm),
                                "no function 'absent'"));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_call(vm, "f", NULL, 0, &result, NULL));
    TEST_ASSERT_NOT_NULL(strstr(freya_embed_last_error(vm),
                                "argument count"));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_call(vm, "f", &wrong, 1, &result, NULL));
    TEST_ASSERT_NOT_NULL(strstr(freya_embed_last_error(vm),
                                "kind does not match"));
    freya_embed_value_free(&wrong);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_call(vm, "fetch", &arg, 1, &result, NULL));
    TEST_ASSERT_NOT_NULL(strstr(freya_embed_last_error(vm),
                                "async"));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_call(vm, "gen", NULL, 0, &result, NULL));
    TEST_ASSERT_NOT_NULL(strstr(freya_embed_last_error(vm),
                                "generator"));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_call(vm, "boom", NULL, 0, &result,
                         &exit_code));
    TEST_ASSERT_TRUE(freya_embed_last_error(vm)[0] != '\0');
    /* No main in this program. */
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_run_main(vm, &exit_code));
    TEST_ASSERT_NOT_NULL(strstr(freya_embed_last_error(vm),
                                "no main function"));
    /* Reloading replaces the program; natives persist. */
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(
            vm, "t.frey",
            "private function main() -> int:\n"
            "\treturn 7\n"
            "end\n"));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_call(vm, "f", &arg, 1, &result, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK, freya_embed_run_main(vm, &exit_code));
    TEST_ASSERT_EQUAL_INT(7, exit_code);
    freya_embed_destroy(vm);
}

static void test_embed_load_file_and_eval_kinds(void) {
    const char *path = "test_embed_fixture.frey";
    FILE *file = fopen(path, "wb");
    FreyaEmbedConfig config;
    FreyaEmbedVm *vm;
    FreyaEmbedValue result;
    FILE *capture = tmpfile();
    char buffer[256];
    size_t got;
    TEST_ASSERT_NOT_NULL(file);
    fputs("private function triple(x: int) -> int:\n"
          "\treturn x * 3\n"
          "end\n"
          "private function main() -> void:\n"
          "\tprint(triple(14))\n"
          "end\n",
          file);
    fclose(file);
    memset(&config, 0, sizeof config);
    config.capabilities = FREYA_EMBED_CAP_ALL;
    config.jit_enabled = 1;
    config.output = capture;
    vm = freya_embed_create(&config);
    TEST_ASSERT_NOT_NULL(vm);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_load_file(vm, "test_embed_absent.frey"));
    TEST_ASSERT_NOT_NULL(strstr(freya_embed_last_error(vm),
                                "could not open file"));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_load_file(vm, path));
    remove(path);
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_run_main(vm, NULL));
    fflush(capture);
    rewind(capture);
    got = fread(buffer, 1, sizeof buffer - 1, capture);
    buffer[got] = '\0';
    TEST_ASSERT_EQUAL_STRING("42\n", buffer);
    /* Eval checks int, float, bool, string, then void, in
       that order; the kind of the result is the proof. */
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_eval(vm, "triple(14)", &result, NULL));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_INT, result.kind);
    TEST_ASSERT_EQUAL_INT64(42, result.int_value);
    freya_embed_value_free(&result);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_eval(vm, "1.5 + 1.5", &result, NULL));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_FLOAT, result.kind);
    TEST_ASSERT_TRUE(result.float_value == 3.0);
    freya_embed_value_free(&result);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_eval(vm, "triple(2) == 6", &result, NULL));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_BOOL, result.kind);
    TEST_ASSERT_TRUE(result.bool_value);
    freya_embed_value_free(&result);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_eval(vm, "\"a\" + \"b\"", &result, NULL));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_STRING, result.kind);
    TEST_ASSERT_EQUAL_STRING("ab", result.string_value);
    freya_embed_value_free(&result);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_eval(vm, "print(9)", &result, NULL));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_VOID, result.kind);
    freya_embed_value_free(&result);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_eval(vm, "triple(\"x\")", &result, NULL));
    TEST_ASSERT_NOT_NULL(strstr(freya_embed_last_error(vm),
                                "does not check as"));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_eval(vm, "1 +", &result, NULL));
    /* Eval runs exactly once: a side effect in the
       expression happens one time, not once per type
       attempt. */
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_eval(vm, "print(12345)", &result, NULL));
    freya_embed_value_free(&result);
    fflush(capture);
    rewind(capture);
    got = fread(buffer, 1, sizeof buffer - 1, capture);
    buffer[got] = '\0';
    TEST_ASSERT_EQUAL_STRING("42\n9\n12345\n", buffer);
    fclose(capture);
    freya_embed_destroy(vm);
}

/* Value trees for the remaining kinds cross in both
   directions: enum with and without payload, set, range,
   tuple, and a nested map. */
static void test_embed_value_tree_kinds(void) {
    FreyaEmbedVm *vm = freya_embed_create(NULL);
    FreyaEmbedValue result;
    FreyaEmbedValue payload = freya_embed_float(2.0);
    FreyaEmbedValue shape =
        freya_embed_enum("Shape", "Circle", &payload);
    FreyaEmbedValue point =
        freya_embed_enum("Shape", "Point", NULL);
    FreyaEmbedValue *set_items =
        (FreyaEmbedValue *)calloc(3, sizeof *set_items);
    FreyaEmbedValue set;
    FreyaEmbedValue range = freya_embed_range(2, 5, 1);
    TEST_ASSERT_NOT_NULL(vm);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(
            vm, "t.frey",
            "private enum Shape:\n"
            "\tCircle(float)\n"
            "\tPoint\n"
            "end\n"
            "private function area(shape: Shape) -> int:\n"
            "\tmatch shape:\n"
            "\t\tCircle(r):\n"
            "\t\t\treturn r > 1.5 ? 4 : 1\n"
            "\t\tend\n"
            "\t\tPoint:\n"
            "\t\t\treturn 0\n"
            "\t\tend\n"
            "\tend\n"
            "end\n"
            "private function make_shape() -> Shape:\n"
            "\treturn Shape::Circle(3.0)\n"
            "end\n"
            "private function set_sum(xs: Set<int>) -> "
            "int:\n"
            "\tmutable var total: int = 0\n"
            "\tfor x: int in xs:\n"
            "\t\ttotal += x\n"
            "\tend\n"
            "\treturn total\n"
            "end\n"
            "private function make_set() -> Set<int>:\n"
            "\treturn Set<int> { 4, 5, 6 }\n"
            "end\n"
            "private function range_sum(r: range) -> int:\n"
            "\tmutable var total: int = 0\n"
            "\tfor x: int in r:\n"
            "\t\ttotal += x\n"
            "\tend\n"
            "\treturn total\n"
            "end\n"
            "private function make_range() -> range:\n"
            "\treturn 1..=4\n"
            "end\n"
            "private function pair_sum(p: (int, int)) -> "
            "int:\n"
            "\treturn p.0 + p.1\n"
            "end\n"));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "area", &shape,
                                           1, &result, NULL));
    TEST_ASSERT_EQUAL_INT64(4, result.int_value);
    freya_embed_value_free(&result);
    freya_embed_value_free(&shape);
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "area", &point,
                                           1, &result, NULL));
    TEST_ASSERT_EQUAL_INT64(0, result.int_value);
    freya_embed_value_free(&result);
    freya_embed_value_free(&point);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_call(vm, "make_shape", NULL, 0, &result,
                         NULL));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_ENUM, result.kind);
    TEST_ASSERT_EQUAL_STRING("Shape", result.type_name);
    TEST_ASSERT_EQUAL_STRING("Circle", result.string_value);
    TEST_ASSERT_EQUAL_UINT(1, result.count);
    TEST_ASSERT_TRUE(result.items[0].float_value == 3.0);
    freya_embed_value_free(&result);
    set_items[0] = freya_embed_int(1);
    set_items[1] = freya_embed_int(2);
    set_items[2] = freya_embed_int(3);
    set = freya_embed_set(set_items, 3);
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "set_sum", &set,
                                           1, &result, NULL));
    TEST_ASSERT_EQUAL_INT64(6, result.int_value);
    freya_embed_value_free(&result);
    freya_embed_value_free(&set);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_call(vm, "make_set", NULL, 0, &result,
                         NULL));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_SET, result.kind);
    TEST_ASSERT_EQUAL_UINT(3, result.count);
    freya_embed_value_free(&result);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_call(vm, "range_sum", &range, 1, &result,
                         NULL));
    TEST_ASSERT_EQUAL_INT64(14, result.int_value);
    freya_embed_value_free(&result);
    freya_embed_value_free(&range);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_call(vm, "make_range", NULL, 0, &result,
                         NULL));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_RANGE, result.kind);
    TEST_ASSERT_EQUAL_INT64(1, result.int_value);
    TEST_ASSERT_EQUAL_UINT(1, result.count);
    TEST_ASSERT_EQUAL_INT64(4, result.items[0].int_value);
    TEST_ASSERT_TRUE(result.bool_value);
    freya_embed_value_free(&result);
    {
        FreyaEmbedValue *pair_items =
            (FreyaEmbedValue *)calloc(2, sizeof *pair_items);
        FreyaEmbedValue pair;
        pair_items[0] = freya_embed_int(20);
        pair_items[1] = freya_embed_int(22);
        pair = freya_embed_tuple(pair_items, 2);
        TEST_ASSERT_EQUAL_INT(
            FREYA_EMBED_OK,
            freya_embed_call(vm, "pair_sum", &pair, 1,
                             &result, NULL));
        TEST_ASSERT_EQUAL_INT64(42, result.int_value);
        freya_embed_value_free(&result);
        freya_embed_value_free(&pair);
    }
    /* A struct tree naming a field the declaration
       does not have is missing a field, by name. */
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(
            vm, "t.frey",
            "private struct Point:\n"
            "\tpublic x: int\n"
            "\tpublic y: int\n"
            "end\n"
            "private function sum(p: Point) -> int:\n"
            "\treturn p.x + p.y\n"
            "end\n"));
    {
        FreyaEmbedValue *fields =
            (FreyaEmbedValue *)calloc(2, sizeof *fields);
        const char *names[2] = {"x", "z"};
        FreyaEmbedValue partial;
        fields[0] = freya_embed_int(1);
        fields[1] = freya_embed_int(2);
        partial = freya_embed_struct("Point", names, fields,
                                     2);
        TEST_ASSERT_EQUAL_INT(
            FREYA_EMBED_ERROR,
            freya_embed_call(vm, "sum", &partial, 1, &result,
                             NULL));
        TEST_ASSERT_NOT_NULL(strstr(
            freya_embed_last_error(vm), "is missing a field"));
        freya_embed_value_free(&partial);
    }
    freya_embed_destroy(vm);
}

/* Generation reports whether the support archive must
   travel with the generated file, and the archive bytes
   are a real archive under the documented filename. */
static void test_embed_generate_cpp_bundle_report(void) {
    FreyaEmbedVm *vm = freya_embed_create(NULL);
    char *generated = NULL;
    int uses_bundle = -1;
    size_t length;
    unsigned char *bytes;
    TEST_ASSERT_NOT_NULL(vm);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_generate_cpp_ex(
            vm, "plain.frey",
            "private function main() -> void:\n"
            "\tprint(42)\n"
            "end\n",
            &generated, &uses_bundle));
    TEST_ASSERT_NOT_NULL(generated);
    TEST_ASSERT_EQUAL_INT(0, uses_bundle);
    TEST_ASSERT_NOT_NULL(strstr(generated, "main"));
    free(generated);
    generated = NULL;
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_generate_cpp_ex(
            vm, "hash.frey",
            "import std::crypto from std as crypto\n"
            "private function main() -> void:\n"
            "\tprint(crypto::sha256(\"freya\"))\n"
            "end\n",
            &generated, &uses_bundle));
    TEST_ASSERT_NOT_NULL(generated);
    TEST_ASSERT_EQUAL_INT(1, uses_bundle);
    free(generated);
    generated = NULL;
    /* No main and broken source are generation errors
       with no output handed back. */
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_generate_cpp_ex(
            vm, "lib.frey",
            "public function f() -> int:\n"
            "\treturn 1\n"
            "end\n",
            &generated, &uses_bundle));
    TEST_ASSERT_NULL(generated);
    TEST_ASSERT_EQUAL_INT(0, uses_bundle);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_generate_cpp(vm, "bad.frey",
                                 "private function main(:\n",
                                 &generated));
    TEST_ASSERT_NULL(generated);
    TEST_ASSERT_TRUE(freya_embed_last_error(vm)[0] != '\0');
    /* The bundle itself. */
    TEST_ASSERT_NOT_NULL(
        strstr(freya_embed_cpp_support_bundle_filename(),
               "freya_cpp_support_bundle"));
    length = freya_embed_cpp_support_bundle_length();
    TEST_ASSERT_TRUE(length > 1024);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_cpp_support_bundle_copy(NULL, length));
    bytes = (unsigned char *)malloc(length);
    TEST_ASSERT_NOT_NULL(bytes);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_cpp_support_bundle_copy(bytes,
                                            length - 1));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_cpp_support_bundle_copy(bytes, length));
    TEST_ASSERT_EQUAL_MEMORY("!<arch>\n", bytes, 8);
    free(bytes);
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
    RUN_TEST(test_declared_host_functions);
    RUN_TEST(test_declared_host_signature_mismatch);
    RUN_TEST(test_imported_declared_host_function);
    RUN_TEST(test_embed_null_and_registration_edges);
    RUN_TEST(test_embed_call_edges);
    RUN_TEST(test_embed_load_file_and_eval_kinds);
    RUN_TEST(test_embed_value_tree_kinds);
    RUN_TEST(test_embed_generate_cpp_bundle_report);
    return UNITY_END();
}
