#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <Freya.h>
#include "unity.h"
#include "cpp_program.h"

/* Regression: host function signatures beyond the original
   tree types (void, int, float, bool, string, array, map,
   struct, tuple) were a code generation diagnostic, and the
   VM embedding conversion rejected the same values, so an
   Option, enum, set, range, or ptr could not cross the
   embedding boundary in either backend. Those data types
   now cross as enum, set, range, and ptr trees in both
   backends with identical layout. This test runs one
   program through the VM and as a generated program beside
   a host translation unit and checks identical output, the
   unknown-variant kind mismatch in both backends, and the
   precise generation diagnostic for a signature that names
   execution state instead of data. */

static int host_callback(void *userdata,
                         const FreyaEmbedValue *args,
                         size_t argc,
                         FreyaEmbedValue *result_out,
                         char *error, size_t error_capacity) {
    const char *name = (const char *)userdata;
    (void)error;
    (void)error_capacity;
    if (argc != 1) return 1;
    if (strcmp(name, "host_opt") == 0) {
        if (strcmp(args[0].string_value, "Some") == 0) {
            FreyaEmbedValue payload = freya_embed_int(
                args[0].items[0].int_value + 1);
            *result_out = freya_embed_enum("Option", "Some",
                                           &payload);
        } else {
            FreyaEmbedValue payload = freya_embed_int(0);
            *result_out = freya_embed_enum("Option", "Some",
                                           &payload);
        }
        return 0;
    }
    if (strcmp(name, "host_shape") == 0) {
        if (strcmp(args[0].string_value, "Circle") == 0) {
            *result_out =
                freya_embed_enum("Shape", "Unit", NULL);
        } else {
            FreyaEmbedValue payload = freya_embed_int(9);
            *result_out = freya_embed_enum("Shape", "Circle",
                                           &payload);
        }
        return 0;
    }
    if (strcmp(name, "host_set") == 0) {
        size_t i;
        size_t count = args[0].count;
        FreyaEmbedValue *items = (FreyaEmbedValue *)malloc(
            (count + 1) * sizeof *items);
        for (i = 0; i < count; i++) {
            items[i] = freya_embed_int(args[0].items[i].int_value);
        }
        items[count] = freya_embed_int(99);
        *result_out = freya_embed_set(items, count + 1);
        return 0;
    }
    if (strcmp(name, "host_range") == 0) {
        *result_out = freya_embed_range(
            args[0].int_value + 10,
            args[0].items[0].int_value + 10, args[0].bool_value);
        return 0;
    }
    if (strcmp(name, "host_ptr") == 0) {
        *result_out = freya_embed_ptr(
            (void *)(uintptr_t)args[0].int_value);
        return 0;
    }
    if (strcmp(name, "host_bad") == 0) {
        *result_out = freya_embed_enum("Option", "Nope", NULL);
        return 0;
    }
    return 1;
}

static FreyaEmbedVm *make_vm(FILE *output) {
    FreyaEmbedConfig config;
    FreyaEmbedVm *vm;
    static const struct {
        const char *name;
        const char *signature;
    } natives[] = {
        {"host_opt", "Function(Option<int>) -> Option<int>"},
        {"host_shape", "Function(Shape) -> Shape"},
        {"host_set", "Function(Set<int>) -> Set<int>"},
        {"host_range", "Function(range) -> range"},
        {"host_ptr", "Function(ptr) -> ptr"},
        {"host_bad", "Function(int) -> Option<int>"},
        {"host_channel", "Function(Channel<int>) -> int"},
    };
    size_t i;
    memset(&config, 0, sizeof config);
    config.capabilities = FREYA_EMBED_CAP_ALL;
    config.jit_enabled = 0;
    config.output = output;
    vm = freya_embed_create(&config);
    TEST_ASSERT_NOT_NULL(vm);
    for (i = 0; i < sizeof natives / sizeof natives[0]; i++) {
        TEST_ASSERT_EQUAL_INT(
            FREYA_EMBED_OK,
            freya_embed_register_native_typed(
                vm, natives[i].name, natives[i].signature,
                host_callback, (void *)natives[i].name));
    }
    return vm;
}

static const char *program_source =
    "import std::ffi from std as ffi\n"
    "private enum Shape:\n"
    "\tCircle(int)\n"
    "\tUnit\n"
    "end\n"
    "private function main() -> void:\n"
    "\tprint(host_opt(Option::Some(41)).unwrap_or(-1))\n"
    "\tvar none: Option<int> = Option::None\n"
    "\tprint(host_opt(none).unwrap_or(-1))\n"
    "\tmatch host_shape(Shape::Circle(3)):\n"
    "\t\tCircle(r):\n"
    "\t\t\tprint(r)\n"
    "\t\tend\n"
    "\t\tUnit:\n"
    "\t\t\tprint(\"unit\")\n"
    "\t\tend\n"
    "\tend\n"
    "\tmatch host_shape(Shape::Unit):\n"
    "\t\tCircle(r):\n"
    "\t\t\tprint(r)\n"
    "\t\tend\n"
    "\t\tUnit:\n"
    "\t\t\tprint(\"unit\")\n"
    "\t\tend\n"
    "\tend\n"
    "\tvar seen: Set<int> = host_set(Set<int> { 3, 1, 3 })\n"
    "\tprint(len(seen))\n"
    "\tprint(seen.contains(99))\n"
    "\tprint(seen.contains(1))\n"
    "\tvar shifted: range = host_range(2..=4)\n"
    "\tprint(len(shifted))\n"
    "\tfor i: int in shifted:\n"
    "\t\tprint(i)\n"
    "\tend\n"
    "\tvar buf: ptr = unsafe ffi::alloc(8)\n"
    "\tunsafe ffi::write_int(host_ptr(buf), 42)\n"
    "\tprint(unsafe ffi::read_int(buf))\n"
    "\tunsafe ffi::free(buf)\n"
    "end\n";

static const char *expected_output =
    "42\n0\nunit\n9\n3\ntrue\ntrue\n3\n12\n13\n14\n42\n";

/* The generated program's host translation unit: the same
   callbacks over the same tree layout, kinds included. */
static const char *host_cpp =
    "#include <cstddef>\n"
    "#include <cstdint>\n"
    "#include <cstdlib>\n"
    "#include <cstring>\n"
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
    "static char* dup_text(const char* text) {\n"
    "    std::size_t length = std::strlen(text) + 1;\n"
    "    char* copy = static_cast<char*>(std::malloc(length));\n"
    "    std::memcpy(copy, text, length);\n"
    "    return copy;\n"
    "}\n"
    "static FreyaCppHostValue make_int(std::int64_t n) {\n"
    "    FreyaCppHostValue v{};\n"
    "    v.kind = FREYA_CPP_HOST_INT;\n"
    "    v.int_value = n;\n"
    "    return v;\n"
    "}\n"
    "static FreyaCppHostValue make_enum(const char* type,\n"
    "                                   const char* variant,\n"
    "                                   bool has_payload,\n"
    "                                   std::int64_t payload) {\n"
    "    FreyaCppHostValue v{};\n"
    "    v.kind = FREYA_CPP_HOST_ENUM;\n"
    "    v.type_name = dup_text(type);\n"
    "    v.string_value = dup_text(variant);\n"
    "    if (has_payload) {\n"
    "        v.count = 1;\n"
    "        v.items = static_cast<FreyaCppHostValue*>(\n"
    "            std::malloc(sizeof(FreyaCppHostValue)));\n"
    "        v.items[0] = make_int(payload);\n"
    "    }\n"
    "    return v;\n"
    "}\n"
;
static const char *host_cpp_b =
    "static int callback(void* userdata,\n"
    "                    const FreyaCppHostValue* args,\n"
    "                    std::size_t argc,\n"
    "                    FreyaCppHostValue* out, char*,\n"
    "                    std::size_t) {\n"
    "    const char* name = static_cast<const char*>(userdata);\n"
    "    if (argc != 1) return 1;\n"
    "    if (std::strcmp(name, \"host_opt\") == 0) {\n"
    "        std::int64_t n = std::strcmp(args[0].string_value,\n"
    "                                     \"Some\") == 0\n"
    "            ? args[0].items[0].int_value + 1 : 0;\n"
    "        *out = make_enum(\"Option\", \"Some\", true, n);\n"
    "        return 0;\n"
    "    }\n"
    "    if (std::strcmp(name, \"host_shape\") == 0) {\n"
    "        if (std::strcmp(args[0].string_value, \"Circle\")\n"
    "                == 0) {\n"
    "            *out = make_enum(\"Shape\", \"Unit\", false, 0);\n"
    "        } else {\n"
    "            *out = make_enum(\"Shape\", \"Circle\", true, 9);\n"
    "        }\n"
    "        return 0;\n"
    "    }\n"
    "    if (std::strcmp(name, \"host_set\") == 0) {\n"
    "        FreyaCppHostValue v{};\n"
    "        v.kind = FREYA_CPP_HOST_SET;\n"
    "        v.count = args[0].count + 1;\n"
    "        v.items = static_cast<FreyaCppHostValue*>(\n"
    "            std::calloc(v.count,\n"
    "                        sizeof(FreyaCppHostValue)));\n"
    "        for (std::size_t i = 0; i < args[0].count; i++) {\n"
    "            v.items[i] =\n"
    "                make_int(args[0].items[i].int_value);\n"
    "        }\n"
    "        v.items[args[0].count] = make_int(99);\n"
    "        *out = v;\n"
    "        return 0;\n"
    "    }\n"
    "    if (std::strcmp(name, \"host_range\") == 0) {\n"
    "        FreyaCppHostValue v{};\n"
    "        v.kind = FREYA_CPP_HOST_RANGE;\n"
    "        v.int_value = args[0].int_value + 10;\n"
    "        v.bool_value = args[0].bool_value;\n"
    "        v.count = 1;\n"
    "        v.items = static_cast<FreyaCppHostValue*>(\n"
    "            std::malloc(sizeof(FreyaCppHostValue)));\n"
    "        v.items[0] =\n"
    "            make_int(args[0].items[0].int_value + 10);\n"
    "        *out = v;\n"
    "        return 0;\n"
    "    }\n"
    "    if (std::strcmp(name, \"host_ptr\") == 0) {\n"
    "        FreyaCppHostValue v{};\n"
    "        v.kind = FREYA_CPP_HOST_PTR;\n"
    "        v.int_value = args[0].int_value;\n"
    "        *out = v;\n"
    "        return 0;\n"
    "    }\n"
    "    if (std::strcmp(name, \"host_bad\") == 0) {\n"
    "        *out = make_enum(\"Option\", \"Nope\", false, 0);\n"
    "        return 0;\n"
    "    }\n"
    "    return 1;\n"
    "}\n"
    "static int registered =\n"
    "    freya_cpp_register_host(\"host_opt\", callback,\n"
    "                            const_cast<char*>(\"host_opt\")) +\n"
    "    freya_cpp_register_host(\"host_shape\", callback,\n"
    "                            const_cast<char*>(\"host_shape\")) +\n"
    "    freya_cpp_register_host(\"host_set\", callback,\n"
    "                            const_cast<char*>(\"host_set\")) +\n"
    "    freya_cpp_register_host(\"host_range\", callback,\n"
    "                            const_cast<char*>(\"host_range\")) +\n"
    "    freya_cpp_register_host(\"host_ptr\", callback,\n"
    "                            const_cast<char*>(\"host_ptr\")) +\n"
    "    freya_cpp_register_host(\"host_bad\", callback,\n"
    "                            const_cast<char*>(\"host_bad\"));\n";

void test_regression_065_cpp_host_tree_types(void) {
    FILE *capture = tmpfile();
    FreyaEmbedVm *vm;
    char *generated = NULL;
    char *out = NULL;
    char *err = NULL;
    int status;
    long size;
    char vm_output[4096];
    char *host_source = (char *)malloc(strlen(host_cpp) +
                                       strlen(host_cpp_b) + 1);
    TEST_ASSERT_NOT_NULL(host_source);
    strcpy(host_source, host_cpp);
    strcat(host_source, host_cpp_b);
    TEST_ASSERT_NOT_NULL(capture);
    vm = make_vm(capture);

    /* The VM runs the program through the same callbacks. */
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(vm, "host.frey",
                                program_source));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_OK,
                          freya_embed_run_main(vm, NULL));
    fflush(capture);
    size = ftell(capture);
    rewind(capture);
    TEST_ASSERT_TRUE(size > 0 &&
                     size < (long)sizeof vm_output);
    TEST_ASSERT_EQUAL_INT(
        (int)size,
        (int)fread(vm_output, 1, (size_t)size, capture));
    vm_output[size] = '\0';
    TEST_ASSERT_EQUAL_STRING(expected_output, vm_output);
    fclose(capture);

    /* The generated program prints byte-identical output. */
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_generate_cpp(vm, "host.frey",
                                 program_source, &generated));
    TEST_ASSERT_NOT_NULL(generated);
    status = cpp_regression_build_run("065", generated,
                                      host_source, &out, &err);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, status, err);
    TEST_ASSERT_EQUAL_STRING(expected_output, out);
    TEST_ASSERT_EQUAL_STRING("", err);
    free(generated);
    free(out);
    free(err);
    out = NULL;
    err = NULL;

    /* An unknown enum variant is the kind mismatch in both
       backends, not a silent default. */
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(
            vm, "host.frey",
            "private enum Shape:\n"
            "\tCircle(int)\n"
            "\tUnit\n"
            "end\n"
            "private function main() -> void:\n"
            "\tprint(host_bad(1).unwrap_or(-1))\n"
            "end\n"));
    TEST_ASSERT_EQUAL_INT(FREYA_EMBED_ERROR,
                          freya_embed_run_main(vm, NULL));
    TEST_ASSERT_NOT_NULL(strstr(
        freya_embed_last_error(vm),
        "embed value kind does not match the declared type"));
    generated = NULL;
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_generate_cpp(
            vm, "host.frey",
            "private enum Shape:\n"
            "\tCircle(int)\n"
            "\tUnit\n"
            "end\n"
            "private function main() -> void:\n"
            "\tprint(host_bad(1).unwrap_or(-1))\n"
            "end\n",
            &generated));
    status = cpp_regression_build_run("065bad", generated,
                                      host_source, &out, &err);
    TEST_ASSERT_NOT_EQUAL(0, status);
    TEST_ASSERT_NOT_NULL(strstr(
        err, "embed value kind does not match the "
             "declared type"));
    free(generated);
    free(out);
    free(err);

    /* A signature naming execution state instead of data is
       a generation diagnostic naming the type and the
       reason; it is never silently accepted. */
    generated = NULL;
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_generate_cpp(
            vm, "host.frey",
            "private enum Shape:\n"
            "\tCircle(int)\n"
            "\tUnit\n"
            "end\n"
            "private function main() -> void:\n"
            "\tprint(host_channel(Channel<int>::unbounded()))\n"
            "end\n",
            &generated));
    TEST_ASSERT_NULL(generated);
    TEST_ASSERT_NOT_NULL(strstr(freya_embed_last_error(vm),
                                "Channel<int>"));
    TEST_ASSERT_NOT_NULL(strstr(freya_embed_last_error(vm),
                                "synchronized handles"));

    free(host_source);
    freya_embed_destroy(vm);
}
