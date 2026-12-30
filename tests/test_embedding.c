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
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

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
    *result_out = freya_embed_integer(args[0].integer_value +
                                  args[1].integer_value);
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
    FreyaEmbedKind params[2] = {FREYA_EMBED_INTEGER, FREYA_EMBED_INTEGER};
    FreyaEmbedValue args[1] = {freya_embed_integer(20)};
    FreyaEmbedValue result;
    TEST_ASSERT_NOT_NULL(vm);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native(vm, "native_add", params, 2,
                                    FREYA_EMBED_INTEGER, native_add,
                                    NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(
            vm, "TEST.frey",
            "PRIVATE FUNCTION compute(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
            "\tRETURN native_add(x, 22)\n"
            "END FUNCTION compute\n"
            "PRIVATE FUNCTION greet() RETURNS IMMUTABLE VALUE string:\n"
            "\tRETURN \"hi\"\n"
            "END FUNCTION greet\n"));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "compute", args, 1,
                                           &result, NULL));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_INTEGER, result.kind);
    TEST_ASSERT_EQUAL_INT64(42, result.integer_value);
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "greet", NULL, 0,
                                           &result, NULL));
    TEST_ASSERT_EQUAL_STRING("hi", result.string_value);
    freya_embed_value_free(&result);
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_eval(vm, "compute(1)",
                                           &result, NULL));
    TEST_ASSERT_EQUAL_INT64(23, result.integer_value);
    freya_embed_destroy(vm);
}

static void test_errors_are_values(void) {
    FreyaEmbedVm *vm = freya_embed_create(NULL);
    FreyaEmbedValue result;
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_load_source(vm, "bad.frey",
                                "PRIVATE FUNCTION f() RETURNS IMMUTABLE VALUE integer:\n"
                                "\tRETURN \"no\"\n"
                                "END FUNCTION f\n"));
    TEST_ASSERT_NOT_EQUAL(0, freya_embed_last_error(vm)[0]);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(vm, "ok.frey",
                                "PRIVATE FUNCTION boom() RETURNS IMMUTABLE VALUE integer:\n"
                                "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1 END\n"
                                "\tRETURN xs AT 9\n"
                                "END FUNCTION boom\n"));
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
                                    FREYA_EMBED_INTEGER, native_fail,
                                    NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(vm, "t.frey",
                                "PRIVATE FUNCTION f() RETURNS IMMUTABLE VALUE integer:\n"
                                "\tRETURN host_fail()\n"
                                "END FUNCTION f\n"));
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
            "FROM std IMPORT fs\n"
            "PRIVATE FUNCTION read_it() RETURNS IMMUTABLE VALUE Result OF string AND string:\n"
            "\tRETURN fs::read(\"secret.txt\")\n"
            "END FUNCTION read_it\n"
            "PRIVATE FUNCTION pure() RETURNS IMMUTABLE VALUE integer:\n"
            "\tRETURN 7\n"
            "END FUNCTION pure\n"));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_ERROR,
                          freya_embed_call(vm, "read_it", NULL, 0,
                                           &result, NULL));
    TEST_ASSERT_NOT_NULL(
        strstr(freya_embed_last_error(vm), "capability"));
    /* The VM stays usable after a capability denial. */
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "pure", NULL, 0,
                                           &result, NULL));
    TEST_ASSERT_EQUAL_INT64(7, result.integer_value);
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
            "PRIVATE FUNCTION spin() RETURNS IMMUTABLE VALUE integer:\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tWHILE TRUE:\n"
            "\t\tBIND total + 1 TO total\n"
            "\tEND\n"
            "\tRETURN total\n"
            "END FUNCTION spin\n"));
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
            "PRIVATE FUNCTION grow() RETURNS IMMUTABLE VALUE integer:\n"
            "\tMUTABLE VALUE VARIABLE xs: ARRAY OF string = ARRAY END\n"
            "\tFOR IMMUTABLE VALUE i: integer IN 0..100000:\n"
            "\t\txs.push(\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\")\n"
            "\tEND\n"
            "\tRETURN len(xs)\n"
            "END FUNCTION grow\n"
            "PRIVATE FUNCTION pure() RETURNS IMMUTABLE VALUE integer:\n"
            "\tRETURN 1\n"
            "END FUNCTION pure\n"));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_ERROR,
                          freya_embed_call(vm, "grow", NULL, 0,
                                           &result, NULL));
    TEST_ASSERT_NOT_NULL(
        strstr(freya_embed_last_error(vm), "memory cap"));
    /* Recovered: the next call runs on the same VM. */
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "pure", NULL, 0,
                                           &result, NULL));
    TEST_ASSERT_EQUAL_INT64(1, result.integer_value);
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
                                "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                                "\texit(3)\n"
                                "END FUNCTION main\n"));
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
        total += args[0].items[i].integer_value;
    }
    *result_out = freya_embed_integer(total);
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
            vm, "host_sum", "Function(IMMUTABLE VALUE ARRAY OF integer) RETURNS IMMUTABLE VALUE integer", host_sum, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(
            vm, "t.frey",
            "PRIVATE STRUCTURE Point:\n"
            "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
            "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
            "END STRUCTURE Point\n"
            "PRIVATE FUNCTION make(IMMUTABLE VALUE xs: ARRAY OF integer) RETURNS IMMUTABLE VALUE Point:\n"
            "\tRETURN NEW Point(x: host_sum(xs), y: len(xs))\n"
            "END FUNCTION make\n"
            "PRIVATE FUNCTION tally() RETURNS IMMUTABLE VALUE Map OF string TO integer:\n"
            "\tRETURN Map OF string TO integer { \"a\": 1, \"b\": 2 }\n"
            "END FUNCTION tally\n"));
    items[0] = freya_embed_integer(10);
    items[1] = freya_embed_integer(20);
    items[2] = freya_embed_integer(12);
    arg = freya_embed_array(items, 3);
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "make", &arg, 1,
                                           &result, NULL));
    freya_embed_value_free(&arg);
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_STRUCT, result.kind);
    TEST_ASSERT_EQUAL_STRING("Point", result.type_name);
    TEST_ASSERT_EQUAL_INT64(42, result.items[0].integer_value);
    TEST_ASSERT_EQUAL_INT64(3, result.items[1].integer_value);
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
    *result_out = freya_embed_integer(args[0].integer_value);
    return 0;
}

/* A source native declaration and a registration of the same
   name and signature are one native function: the declaration
   is satisfied, never duplicated. A declaration nobody
   registered loads and type-checks, and calling it is the
   runtime error naming the unregistered native function, without
   disturbing the indices of registered natives beside it. */
static void test_declared_host_functions(void) {
    FreyaEmbedVm *vm = freya_embed_create(NULL);
    FreyaEmbedKind params[2] = {FREYA_EMBED_INTEGER, FREYA_EMBED_INTEGER};
    FreyaEmbedValue args[1] = {freya_embed_integer(20)};
    FreyaEmbedValue result;
    TEST_ASSERT_NOT_NULL(vm);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native(vm, "native_add", params, 2,
                                    FREYA_EMBED_INTEGER, native_add,
                                    NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native_typed(
            vm, "host_sum", "Function(IMMUTABLE VALUE ARRAY OF integer) RETURNS IMMUTABLE VALUE integer", host_sum, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native_typed(
            vm, "host_count", "Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer", native_identity,
            NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(
            vm, "declared.frey",
            "PRIVATE TYPE Count = integer\n"
            "PRIVATE NATIVE FUNCTION host_count(IMMUTABLE VALUE x: Count) RETURNS IMMUTABLE VALUE Count\n"
            "PRIVATE NATIVE FUNCTION host_missing(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer\n"
            "PRIVATE NATIVE FUNCTION native_add(IMMUTABLE VALUE x: integer, IMMUTABLE VALUE y: integer) RETURNS IMMUTABLE VALUE integer\n"
            "PRIVATE NATIVE FUNCTION host_sum(IMMUTABLE VALUE xs: ARRAY OF integer) RETURNS IMMUTABLE VALUE integer\n"
            "PRIVATE FUNCTION compute(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
            "\tIMMUTABLE VALUE VARIABLE add: Function(IMMUTABLE VALUE integer, IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = native_add\n"
            "\tRETURN add(x, 22) + host_sum(ARRAY 1, 2, 3 END) - 6 + host_count(0)\n"
            "END FUNCTION compute\n"
            "PRIVATE FUNCTION missing(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
            "\tRETURN host_missing(x)\n"
            "END FUNCTION missing\n"));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "compute", args, 1,
                                           &result, NULL));
    TEST_ASSERT_EQUAL_INT64(42, result.integer_value);
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_ERROR,
                          freya_embed_call(vm, "missing", args, 1,
                                           &result, NULL));
    TEST_ASSERT_NOT_NULL(strstr(freya_embed_last_error(vm),
                                "native function 'host_missing' is not "
                                "registered"));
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
    fields[0] = freya_embed_integer(args[0].items[0].integer_value + 10);
    fields[1] = freya_embed_integer(args[0].items[1].integer_value + 20);
    names[0] = "x";
    names[1] = "y";
    *result_out =
        freya_embed_struct(args[0].type_name, names, fields, 2);
    free((void *)names);
    return 0;
}

/* A public native declaration in an imported module registers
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
    TEST_ASSERT_TRUE(test_make_dir(dir));
    lib = fopen(lib_path, "wb");
    TEST_ASSERT_NOT_NULL(lib);
    fputs("PUBLIC STRUCTURE Point:\n"
    	"\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    	"\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
    	"END STRUCTURE Point\n"
    	"\n"
    	"PUBLIC NATIVE FUNCTION host_shift(IMMUTABLE VALUE p: Point) RETURNS IMMUTABLE VALUE Point\n"
    	"\n"
    	"PUBLIC FUNCTION shifted() RETURNS IMMUTABLE VALUE Point:\n"
    	"\tRETURN host_shift(NEW Point(x: 1, y: 2))\n"
    	"END FUNCTION shifted\n",
          lib);
    fclose(lib);
    build = fopen(build_path, "wb");
    TEST_ASSERT_NOT_NULL(build);
    fputs("FROM std IMPORT build\n"
    	"\n"
    	"PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
    	"\tb.crate(\"lib\", root: \"lib.frey\")\n"
    	"\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"main.frey\")\n"
    	"\tRETURN b.graph(ARRAY app END)\n"
    	"END FUNCTION targets\n",
          build);
    fclose(build);
    vm = freya_embed_create(NULL);
    TEST_ASSERT_NOT_NULL(vm);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native_typed(
            vm, "host_shift", "Function(IMMUTABLE VALUE Point) RETURNS IMMUTABLE VALUE Point", native_shift,
            NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(
            vm, "test_host_decl_tmp/main.frey",
            "FROM lib IMPORT lib\n"
            "PRIVATE FUNCTION compute() RETURNS IMMUTABLE VALUE integer:\n"
            "\tIMMUTABLE VALUE VARIABLE p: lib::Point = lib::shifted()\n"
            "\tIMMUTABLE VALUE VARIABLE q: lib::Point = lib::host_shift(p)\n"
            "\tRETURN q.x + q.y\n"
            "END FUNCTION compute\n"));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "compute", NULL, 0,
                                           &result, NULL));
    TEST_ASSERT_EQUAL_INT64(63, result.integer_value);
    freya_embed_destroy(vm);
    remove(lib_path);
    remove(build_path);
    remove_dir(dir);
}

static void test_declared_host_signature_mismatch(void) {
    static const char *const sources[] = {
        /* Return kind differs from the scalar registration. */
        "PRIVATE NATIVE FUNCTION native_add(IMMUTABLE VALUE x: integer, IMMUTABLE VALUE y: integer) RETURNS IMMUTABLE VALUE string\n"
        "PRIVATE FUNCTION f() RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN native_add(1, 2)\n"
        "END FUNCTION f\n",
        /* Arity differs from the scalar registration. */
        "PRIVATE NATIVE FUNCTION native_add(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer\n"
        "PRIVATE FUNCTION f() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN native_add(1)\n"
        "END FUNCTION f\n",
        /* Parameter type differs from the typed registration. */
        "PRIVATE NATIVE FUNCTION host_sum(IMMUTABLE VALUE xs: ARRAY OF string) RETURNS IMMUTABLE VALUE integer\n"
        "PRIVATE FUNCTION f() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN host_sum(ARRAY \"a\" END)\n"
        "END FUNCTION f\n",
    };
    size_t i;
    for (i = 0; i < sizeof sources / sizeof sources[0]; i++) {
        FreyaEmbedVm *vm = freya_embed_create(NULL);
        FreyaEmbedKind params[2] = {FREYA_EMBED_INTEGER,
                                    FREYA_EMBED_INTEGER};
        TEST_ASSERT_NOT_NULL(vm);
        TEST_ASSERT_EQUAL_INT(
            FREYA_EMBED_OK,
            freya_embed_register_native(vm, "native_add", params,
                                        2, FREYA_EMBED_INTEGER,
                                        native_add, NULL));
        TEST_ASSERT_EQUAL_INT(
            FREYA_EMBED_OK,
            freya_embed_register_native_typed(
                vm, "host_sum", "Function(IMMUTABLE VALUE ARRAY OF integer) RETURNS IMMUTABLE VALUE integer", host_sum,
                NULL));
        TEST_ASSERT_EQUAL_INT(
            FREYA_EMBED_ERROR,
            freya_embed_load_source(vm, "mismatch.frey",
                                    sources[i]));
        TEST_ASSERT_NOT_NULL(strstr(
            freya_embed_last_error(vm),
            "declaration does not match the registered "
            "native signature"));
        freya_embed_destroy(vm);
    }
}

/* The embedding contract at its edges: NULL arguments are
   errors (never crashes), registration is before load and
   once per name, and every refusal carries its message in
   freya_embed_last_error. */
static void test_embed_null_and_registration_edges(void) {
    FreyaEmbedVm *vm;
    FreyaEmbedKind params[1] = {FREYA_EMBED_INTEGER};
    FreyaEmbedValue result;
    int exit_code = -1;
    TEST_ASSERT_EQUAL_STRING("", freya_embed_last_error(NULL));
    freya_embed_destroy(NULL);
    freya_embed_value_free(NULL);
    TEST_ASSERT_TRUE(freya_embed_version() != NULL);
    TEST_ASSERT_NOT_NULL(strchr(freya_embed_version(), '.'));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_register_native(NULL, "f", params, 1,
                                    FREYA_EMBED_INTEGER,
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
    vm = freya_embed_create(NULL);
    TEST_ASSERT_NOT_NULL(vm);
    TEST_ASSERT_EQUAL_STRING("", freya_embed_last_error(vm));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_register_native(vm, NULL, params, 1,
                                    FREYA_EMBED_INTEGER,
                                    native_identity, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_register_native(vm, "f", params, 1,
                                    FREYA_EMBED_INTEGER, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_register_native(vm, "f", params, 17,
                                    FREYA_EMBED_INTEGER,
                                    native_identity, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native(vm, "ident", params, 1,
                                    FREYA_EMBED_INTEGER,
                                    native_identity, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_register_native(vm, "ident", params, 1,
                                    FREYA_EMBED_INTEGER,
                                    native_identity, NULL));
    TEST_ASSERT_NOT_NULL(strstr(freya_embed_last_error(vm),
                                "already registered"));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native_typed(
            vm, "typed_ident", "Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer",
            native_identity, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_register_native_typed(
            vm, "typed_ident", "Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer",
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
                "PRIVATE NATIVE FUNCTION broken(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer\n"
                "PRIVATE FUNCTION f(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
                "\tRETURN broken(x)\n"
                "END FUNCTION f\n"));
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
            "PRIVATE FUNCTION f(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
            "\tRETURN ident(x) + 1\n"
            "END FUNCTION f\n"));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_register_native(vm, "late", params, 1,
                                    FREYA_EMBED_INTEGER,
                                    native_identity, NULL));
    TEST_ASSERT_NOT_NULL(strstr(freya_embed_last_error(vm),
                                "before loading source"));
    freya_embed_destroy(vm);
}

static void test_embed_call_edges(void) {
    FreyaEmbedVm *vm = freya_embed_create(NULL);
    FreyaEmbedValue arg = freya_embed_integer(41);
    FreyaEmbedValue wrong = freya_embed_string("nope");
    FreyaEmbedValue result;
    int exit_code = -1;
    TEST_ASSERT_NOT_NULL(vm);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(
            vm, "t.frey",
            "PRIVATE FUNCTION f(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
            "\tRETURN x + 1\n"
            "END FUNCTION f\n"
            "PRIVATE ASYNCHRONOUS FUNCTION fetch(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE Future OF integer:\n"
            "\tRETURN x\n"
            "END FUNCTION fetch\n"
            "PRIVATE GENERATOR FUNCTION gen() RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
            "\tYIELD 1\n"
            "END FUNCTION gen\n"
            "PRIVATE FUNCTION boom() RETURNS IMMUTABLE VALUE integer:\n"
            "\tRETURN 1 / 0\n"
            "END FUNCTION boom\n"));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "f", &arg, 1,
                                           &result, NULL));
    TEST_ASSERT_EQUAL_INT64(42, result.integer_value);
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
                                "asynchronous"));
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
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE integer:\n"
            "\tRETURN 7\n"
            "END FUNCTION main\n"));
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
    fputs("PRIVATE FUNCTION triple(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
    	"\tRETURN x * 3\n"
    	"END FUNCTION triple\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(triple(14))\n"
    	"END FUNCTION main\n",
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
    /* Eval checks integer, float, boolean, string, then void, in
       that order; the kind of the result is the proof. */
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_eval(vm, "triple(14)", &result, NULL));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_INTEGER, result.kind);
    TEST_ASSERT_EQUAL_INT64(42, result.integer_value);
    freya_embed_value_free(&result);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_eval(vm, "1.5 + 1.5", &result, NULL));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_FLOAT, result.kind);
    TEST_ASSERT_TRUE(result.float_value == 3.0);
    freya_embed_value_free(&result);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_eval(vm, "triple(2) EQUAL 6", &result, NULL));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_BOOLEAN, result.kind);
    TEST_ASSERT_TRUE(result.boolean_value);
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
            "PRIVATE ENUMERATION Shape:\n"
            "\tCircle(float)\n"
            "\tPoint\n"
            "END ENUMERATION Shape\n"
            "PRIVATE FUNCTION area(IMMUTABLE VALUE shape: Shape) RETURNS IMMUTABLE VALUE integer:\n"
            "\tMATCH shape:\n"
            "\t\tCASE Circle(IMMUTABLE VALUE r):\n"
            "\t\t\tRETURN CHOOSE 4 WHEN r GREATER THAN 1.5 OTHERWISE 1\n"
            "\t\tEND\n"
            "\t\tCASE Point:\n"
            "\t\t\tRETURN 0\n"
            "\t\tEND\n"
            "\tEND\n"
            "END FUNCTION area\n"
            "PRIVATE FUNCTION make_shape() RETURNS IMMUTABLE VALUE Shape:\n"
            "\tRETURN Shape::Circle(3.0)\n"
            "END FUNCTION make_shape\n"
            "PRIVATE FUNCTION set_sum(IMMUTABLE VALUE xs: Set OF integer) RETURNS IMMUTABLE VALUE integer:\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tFOR IMMUTABLE VALUE x: integer IN xs:\n"
            "\t\tBIND total + x TO total\n"
            "\tEND\n"
            "\tRETURN total\n"
            "END FUNCTION set_sum\n"
            "PRIVATE FUNCTION make_set() RETURNS IMMUTABLE VALUE Set OF integer:\n"
            "\tRETURN Set OF integer { 4, 5, 6 }\n"
            "END FUNCTION make_set\n"
            "PRIVATE FUNCTION range_sum(IMMUTABLE VALUE r: range) RETURNS IMMUTABLE VALUE integer:\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tFOR IMMUTABLE VALUE x: integer IN r:\n"
            "\t\tBIND total + x TO total\n"
            "\tEND\n"
            "\tRETURN total\n"
            "END FUNCTION range_sum\n"
            "PRIVATE FUNCTION make_range() RETURNS IMMUTABLE VALUE range:\n"
            "\tRETURN 1..=4\n"
            "END FUNCTION make_range\n"
            "PRIVATE FUNCTION pair_sum(IMMUTABLE VALUE p: (integer, integer)) RETURNS IMMUTABLE VALUE integer:\n"
            "\tRETURN p.0 + p.1\n"
            "END FUNCTION pair_sum\n"));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "area", &shape,
                                           1, &result, NULL));
    TEST_ASSERT_EQUAL_INT64(4, result.integer_value);
    freya_embed_value_free(&result);
    freya_embed_value_free(&shape);
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "area", &point,
                                           1, &result, NULL));
    TEST_ASSERT_EQUAL_INT64(0, result.integer_value);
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
    set_items[0] = freya_embed_integer(1);
    set_items[1] = freya_embed_integer(2);
    set_items[2] = freya_embed_integer(3);
    set = freya_embed_set(set_items, 3);
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "set_sum", &set,
                                           1, &result, NULL));
    TEST_ASSERT_EQUAL_INT64(6, result.integer_value);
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
    TEST_ASSERT_EQUAL_INT64(14, result.integer_value);
    freya_embed_value_free(&result);
    freya_embed_value_free(&range);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_call(vm, "make_range", NULL, 0, &result,
                         NULL));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_RANGE, result.kind);
    TEST_ASSERT_EQUAL_INT64(1, result.integer_value);
    TEST_ASSERT_EQUAL_UINT(1, result.count);
    TEST_ASSERT_EQUAL_INT64(4, result.items[0].integer_value);
    TEST_ASSERT_TRUE(result.boolean_value);
    freya_embed_value_free(&result);
    {
        FreyaEmbedValue *pair_items =
            (FreyaEmbedValue *)calloc(2, sizeof *pair_items);
        FreyaEmbedValue pair;
        pair_items[0] = freya_embed_integer(20);
        pair_items[1] = freya_embed_integer(22);
        pair = freya_embed_tuple(pair_items, 2);
        TEST_ASSERT_EQUAL_INT(
            FREYA_EMBED_OK,
            freya_embed_call(vm, "pair_sum", &pair, 1,
                             &result, NULL));
        TEST_ASSERT_EQUAL_INT64(42, result.integer_value);
        freya_embed_value_free(&result);
        freya_embed_value_free(&pair);
    }
    /* A struct tree naming a field the declaration
       does not have is missing a field, by name. */
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(
            vm, "t.frey",
            "PRIVATE STRUCTURE Point:\n"
            "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
            "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
            "END STRUCTURE Point\n"
            "PRIVATE FUNCTION sum(IMMUTABLE VALUE p: Point) RETURNS IMMUTABLE VALUE integer:\n"
            "\tRETURN p.x + p.y\n"
            "END FUNCTION sum\n"));
    {
        FreyaEmbedValue *fields =
            (FreyaEmbedValue *)calloc(2, sizeof *fields);
        const char *names[2] = {"x", "z"};
        FreyaEmbedValue partial;
        fields[0] = freya_embed_integer(1);
        fields[1] = freya_embed_integer(2);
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
    return UNITY_END();
}
