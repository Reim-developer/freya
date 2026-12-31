/* Embedding example: create a sandboxed VM, register a native
   function, load Freya source that declares the host
   boundary, and call it. Errors are values.
   Build with: bazel build //:embedding_example */

#include <stdio.h>

#include <Freya.h>

static int native_add(void *userdata, const FreyaEmbedValue *args,
                    size_t argc, FreyaEmbedValue *result_out,
                    char *error, size_t error_capacity) {
    (void)userdata;
    (void)error;
    (void)error_capacity;
    if (argc != 2) {
        return 1;
    }
    *result_out =
        freya_embed_integer(args[0].integer_value + args[1].integer_value);
    return 0;
}

int main(void) {
    FreyaEmbedConfig config;
    FreyaEmbedVm *vm;
    FreyaEmbedKind params[2] = {FREYA_EMBED_INTEGER, FREYA_EMBED_INTEGER};
    FreyaEmbedValue args[1] = {freya_embed_integer(20)};
    FreyaEmbedValue result;
    /* Deny by default: no file, env, FFI, or thread
       capability. Add capability bits explicitly to grant. */
    config = freya_embed_config_default();
    config.instruction_budget = 1000000;
    config.memory_cap = 16 * 1024 * 1024;
    config.output = stdout;
    vm = freya_embed_create(&config);
    if (vm == NULL) {
        return 1;
    }
    if (freya_embed_register_native(vm, "native_add", params, 2,
                                    FREYA_EMBED_INTEGER, native_add,
                                    NULL) != FREYA_EMBED_OK ||
        freya_embed_load_source(
            vm, "example.frey",
            "PRIVATE NATIVE FUNCTION native_add(IMMUTABLE VALUE x: integer, IMMUTABLE VALUE y: integer) RETURNS IMMUTABLE VALUE integer\n"
            "PRIVATE FUNCTION compute(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
            "\tRETURN native_add(x, 22)\n"
            "END FUNCTION compute\n") != FREYA_EMBED_OK ||
        freya_embed_call(vm, "compute", args, 1, &result, NULL) !=
            FREYA_EMBED_OK) {
        fprintf(stderr, "embedding failed: %s\n",
                freya_embed_last_error(vm));
        freya_embed_destroy(vm);
        return 1;
    }
    printf("%lld\n", (long long)result.integer_value);
    freya_embed_destroy(vm);
    return result.integer_value == 42 ? 0 : 1;
}
