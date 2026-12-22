// Host translation unit for main.frey: registers the
// callback the declared host function host_add names,
// before main runs. The callback and value-tree types are
// the embedding types from Freya.h, so the same callback
// serves the VM through freya_embed_register_native.
#include <cstddef>

#include <Freya.h>

static int host_add(void* userdata,
                    const FreyaEmbedValue* args,
                    std::size_t argc,
                    FreyaEmbedValue* result,
                    char* error,
                    std::size_t error_capacity) {
    (void)userdata;
    (void)error;
    (void)error_capacity;
    if (argc != 2) {
        return 1;
    }
    *result = freya_embed_int(args[0].int_value +
                              args[1].int_value);
    return 0;
}

static int registered = freya_cpp_register_host(
    "host_add", host_add, nullptr);
