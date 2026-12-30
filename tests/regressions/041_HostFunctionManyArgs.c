#include "unity.h"

#include <Freya.h>

/* Regression: a native function with more than 16 parameters read
   uninitialized argument slots (and leaked the references past
   the sixteenth), because the call path copied arguments into a
   fixed 16-slot buffer while passing the full argc through.
   The kind-based registration caps parameters at 16, but the
   typed registration does not, so the bug was reachable. */
static int native_sum20(void *userdata, const FreyaEmbedValue *args,
                        size_t argc, FreyaEmbedValue *result_out,
                        char *error, size_t error_capacity) {
    int64_t total = 0;
    size_t i;
    (void)userdata;
    (void)error;
    (void)error_capacity;
    if (argc != 20) {
        return 1;
    }
    for (i = 0; i < argc; i++) {
        total += args[i].integer_value;
    }
    *result_out = freya_embed_integer(total);
    return 0;
}

void test_regression_041_host_function_many_args(void) {
    FreyaEmbedVm *vm = freya_embed_create(NULL);
    FreyaEmbedValue result;
    TEST_ASSERT_NOT_NULL(vm);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native_typed(
            vm, "host_sum20",
            "Function(IMMUTABLE VALUE integer, IMMUTABLE VALUE integer, IMMUTABLE VALUE integer, IMMUTABLE VALUE integer, IMMUTABLE VALUE integer, IMMUTABLE VALUE integer, IMMUTABLE VALUE integer, IMMUTABLE VALUE integer, IMMUTABLE VALUE integer, IMMUTABLE VALUE integer, IMMUTABLE VALUE "
            "integer, IMMUTABLE VALUE integer, IMMUTABLE VALUE integer, IMMUTABLE VALUE integer, IMMUTABLE VALUE integer, IMMUTABLE VALUE integer, IMMUTABLE VALUE integer, IMMUTABLE VALUE integer, IMMUTABLE VALUE integer, IMMUTABLE VALUE integer) "
            "RETURNS IMMUTABLE VALUE integer",
            native_sum20, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(
            vm, "t.frey",
            "PRIVATE FUNCTION f() RETURNS IMMUTABLE VALUE integer:\n"
            "\tRETURN host_sum20(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20)\n"
            "END FUNCTION f\n"));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_call(vm, "f", NULL, 0, &result,
                                           NULL));
    TEST_ASSERT_EQUAL_INT(210, (int)result.integer_value);
    freya_embed_destroy(vm);
}
