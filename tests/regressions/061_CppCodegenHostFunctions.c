#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <Freya.h>
#include "unity.h"

/* Regression: a host function registered through the
   embedding API and reachable from main was a code
   generation diagnostic, so an embedded program could not
   move to the C++ target at all. Reachable host functions
   now generate wrappers that convert arguments and results
   as embedding value trees and call the callback the host
   program registers by name before main. This test
   generates, compiles, and runs such a program beside a
   host translation unit, and checks the failure and
   unregistered paths report at the call site like the VM. */

static int native_add(void *userdata,
                      const FreyaEmbedValue *args, size_t argc,
                      FreyaEmbedValue *result_out, char *error,
                      size_t error_capacity) {
    (void)userdata;
    (void)error;
    (void)error_capacity;
    if (argc != 2) return 1;
    *result_out =
        freya_embed_int(args[0].int_value + args[1].int_value);
    return 0;
}

static FreyaEmbedVm *make_vm(void) {
    FreyaEmbedVm *vm = freya_embed_create(NULL);
    FreyaEmbedKind params[2] = {FREYA_EMBED_INT, FREYA_EMBED_INT};
    TEST_ASSERT_NOT_NULL(vm);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native(vm, "host_add", params, 2,
                                    FREYA_EMBED_INT, native_add,
                                    NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native_typed(
            vm, "host_greet", "Function(string) -> string", native_add,
            NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native_typed(
            vm, "host_shift", "Function(Point) -> Point", native_add,
            NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native_typed(
            vm, "host_sum", "Function(int[]) -> int", native_add, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native_typed(
            vm, "host_lookup", "Function(Map<string, int>) -> int",
            native_add, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native_typed(
            vm, "host_pair", "Function((int, string)) -> string",
            native_add, NULL));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native_typed(
            vm, "host_fail", "Function() -> int", native_add, NULL));
    /* Registered but unreachable, with a signature that
       cannot cross as a tree: only reachable code is
       diagnosed, so generation still succeeds and the slot
       table never mentions it. */
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_register_native_typed(
            vm, "host_unused", "Function(Channel<int>) -> int",
            native_add, NULL));
    return vm;
}

static const char *host_source =
    "#include <cstddef>\n"
    "#include <cstdint>\n"
    "#include <cstdio>\n"
    "#include <cstdlib>\n"
    "#include <cstring>\n"
    "enum FreyaCppHostKind { FREYA_CPP_HOST_VOID = 0,\n"
    "    FREYA_CPP_HOST_INT, FREYA_CPP_HOST_FLOAT,\n"
    "    FREYA_CPP_HOST_BOOL, FREYA_CPP_HOST_STRING,\n"
    "    FREYA_CPP_HOST_ARRAY, FREYA_CPP_HOST_MAP,\n"
    "    FREYA_CPP_HOST_STRUCT, FREYA_CPP_HOST_TUPLE };\n"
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
    "static FreyaCppHostValue make_int(std::int64_t n) {\n"
    "    FreyaCppHostValue v{};\n"
    "    v.kind = FREYA_CPP_HOST_INT;\n"
    "    v.int_value = n;\n"
    "    return v;\n"
    "}\n"
    "static FreyaCppHostValue make_string(const char* text) {\n"
    "    FreyaCppHostValue v{};\n"
    "    v.kind = FREYA_CPP_HOST_STRING;\n"
    "    std::size_t length = std::strlen(text) + 1;\n"
    "    char* copy = static_cast<char*>(std::malloc(length));\n"
    "    std::memcpy(copy, text, length);\n"
    "    v.string_value = copy;\n"
    "    return v;\n"
    "}\n"
    "static int host_add(void*, const FreyaCppHostValue* args,\n"
    "                    std::size_t, FreyaCppHostValue* out,\n"
    "                    char*, std::size_t) {\n"
    "    *out = make_int(args[0].int_value + args[1].int_value);\n"
    "    return 0;\n"
    "}\n"
    "static int host_greet(void*, const FreyaCppHostValue* args,\n"
    "                      std::size_t, FreyaCppHostValue* out,\n"
    "                      char*, std::size_t) {\n"
    "    char buffer[128];\n"
    "    std::snprintf(buffer, sizeof buffer, \"hello %s\",\n"
    "                  args[0].string_value);\n"
    "    *out = make_string(buffer);\n"
    "    return 0;\n"
    "}\n"
    "static int host_shift(void*, const FreyaCppHostValue* args,\n"
    "                      std::size_t, FreyaCppHostValue* out,\n"
    "                      char*, std::size_t) {\n"
    "    FreyaCppHostValue v{};\n"
    "    v.kind = FREYA_CPP_HOST_STRUCT;\n"
    "    v.count = 2;\n"
    "    v.items = static_cast<FreyaCppHostValue*>(\n"
    "        std::calloc(2, sizeof(FreyaCppHostValue)));\n"
    "    v.items[0] = make_int(args[0].items[0].int_value + 10);\n"
    "    v.items[1] = make_int(args[0].items[1].int_value + 20);\n"
    "    *out = v;\n"
    "    return 0;\n"
    "}\n"
    "static int host_sum(void*, const FreyaCppHostValue* args,\n"
    "                    std::size_t, FreyaCppHostValue* out,\n"
    "                    char*, std::size_t) {\n"
    "    std::int64_t total = 0;\n"
    "    for (std::size_t i = 0; i < args[0].count; i++) {\n"
    "        total += args[0].items[i].int_value;\n"
    "    }\n"
    "    *out = make_int(total);\n"
    "    return 0;\n"
    "}\n"
    ;
static const char *host_source_b =
    "static int host_lookup(void*, const FreyaCppHostValue* args,\n"
    "                       std::size_t, FreyaCppHostValue* out,\n"
    "                       char*, std::size_t) {\n"
    "    for (std::size_t i = 0; i < args[0].count; i++) {\n"
    "        if (std::strcmp(args[0].keys[i].string_value,\n"
    "                        \"answer\") == 0) {\n"
    "            *out = make_int(args[0].items[i].int_value);\n"
    "            return 0;\n"
    "        }\n"
    "    }\n"
    "    *out = make_int(-1);\n"
    "    return 0;\n"
    "}\n"
    "static int host_pair(void*, const FreyaCppHostValue* args,\n"
    "                     std::size_t, FreyaCppHostValue* out,\n"
    "                     char*, std::size_t) {\n"
    "    char buffer[128];\n"
    "    std::snprintf(buffer, sizeof buffer, \"%s:%lld\",\n"
    "                  args[0].items[1].string_value,\n"
    "                  static_cast<long long>(\n"
    "                      args[0].items[0].int_value));\n"
    "    *out = make_string(buffer);\n"
    "    return 0;\n"
    "}\n"
    "static int host_fail(void*, const FreyaCppHostValue*,\n"
    "                     std::size_t, FreyaCppHostValue*,\n"
    "                     char* error, std::size_t capacity) {\n"
    "    std::snprintf(error, capacity, \"host says no\");\n"
    "    return 1;\n"
    "}\n"
    "#ifndef FREYA_HOST_SKIP_REGISTER\n"
    "static int registered =\n"
    "    freya_cpp_register_host(\"host_add\", host_add, nullptr) +\n"
    "    freya_cpp_register_host(\"host_greet\", host_greet,\n"
    "                            nullptr) +\n"
    "    freya_cpp_register_host(\"host_shift\", host_shift,\n"
    "                            nullptr) +\n"
    "    freya_cpp_register_host(\"host_sum\", host_sum, nullptr) +\n"
    "    freya_cpp_register_host(\"host_lookup\", host_lookup,\n"
    "                            nullptr) +\n"
    "    freya_cpp_register_host(\"host_pair\", host_pair,\n"
    "                            nullptr) +\n"
    "    freya_cpp_register_host(\"host_fail\", host_fail, nullptr);\n"
    "#endif\n";

static char test_dir[256];

static void write_file(const char *name, const char *text) {
    char path[512];
    FILE *file;
    snprintf(path, sizeof path, "%s/%s", test_dir, name);
    file = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(file);
    fputs(text, file);
    fclose(file);
}

static char *read_file(const char *name) {
    char path[512];
    FILE *file;
    long size;
    char *text;
    snprintf(path, sizeof path, "%s/%s", test_dir, name);
    file = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(file);
    fseek(file, 0, SEEK_END);
    size = ftell(file);
    rewind(file);
    text = (char *)malloc((size_t)size + 1);
    TEST_ASSERT_NOT_NULL(text);
    TEST_ASSERT_EQUAL_INT((int)size,
                          (int)fread(text, 1, (size_t)size, file));
    text[size] = '\0';
    fclose(file);
    return text;
}

/* Compiles generated + host into test_dir/program and runs
   it, capturing stdout and stderr. Returns the exit status
   class: 0 for success, nonzero otherwise. */
static int build_and_run(const char *extra_define) {
    char command[2048];
    const char *compiler = getenv("CXX");
    int status;
#if defined(_WIN32)
    if (compiler != NULL) {
        snprintf(command, sizeof command,
                 "%s /nologo /std:c++20 /EHsc /O2 %s "
                 "/Fe:%s/program.exe %s/generated.cpp "
                 "%s/host.cpp > %s/build.log 2>&1",
                 compiler, extra_define, test_dir, test_dir,
                 test_dir, test_dir);
    } else {
        /* The Bazel test environment has no cl on PATH;
           locate MSVC through vswhere, as the differential
           suite does, and build under vcvarsall. */
        const char *roots[2] = {getenv("ProgramFiles(x86)"),
                                getenv("ProgramFiles")};
        char install[1024] = "";
        int r;
        for (r = 0; r < 2 && install[0] == '\0'; r++) {
            char vswhere[1024];
            char probe[2048];
            FILE *file;
            if (roots[r] == NULL) continue;
            snprintf(vswhere, sizeof vswhere,
                     "%s\\Microsoft Visual Studio\\Installer\\"
                     "vswhere.exe",
                     roots[r]);
            file = fopen(vswhere, "rb");
            if (file == NULL) continue;
            fclose(file);
            snprintf(probe, sizeof probe,
                     "\"%s\" -latest -products * -requires "
                     "Microsoft.VisualStudio.Component.VC.Tools."
                     "x86.x64 -property installationPath "
                     "> %s/vswhere.txt 2>&1",
                     vswhere, test_dir);
            if (system(probe) != 0) continue;
            {
                char *text = read_file("vswhere.txt");
                size_t length = strlen(text);
                while (length > 0 &&
                       (text[length - 1] == '\n' ||
                        text[length - 1] == '\r')) {
                    text[--length] = '\0';
                }
                snprintf(install, sizeof install, "%s", text);
                free(text);
            }
        }
        TEST_ASSERT_NOT_EQUAL(0, install[0]);
        snprintf(command, sizeof command,
                 "cmd /c \"\"%s\\VC\\Auxiliary\\Build\\"
                 "vcvarsall.bat\" %s && cl /nologo /std:c++20 "
                 "/EHsc /O2 %s /Fe:%s/program.exe "
                 "%s/generated.cpp %s/host.cpp "
                 "> %s/build.log 2>&1\"",
                 install,
#if defined(_M_ARM64)
                 "arm64",
#else
                 "x64",
#endif
                 extra_define, test_dir, test_dir, test_dir,
                 test_dir);
    }
    status = system(command);
    if (status != 0) return -1;
    snprintf(command, sizeof command,
             "%s\\program.exe > %s/out.txt 2> %s/err.txt",
             test_dir, test_dir, test_dir);
    return system(command);
#else
    if (compiler == NULL) compiler = "c++";
    snprintf(command, sizeof command,
             "%s -std=c++20 -O2 %s %s/generated.cpp %s/host.cpp "
             "-o %s/program -pthread -ldl > %s/build.log 2>&1",
             compiler, extra_define, test_dir, test_dir, test_dir,
             test_dir);
    status = system(command);
    if (status != 0) return -1;
    snprintf(command, sizeof command,
             "%s/program > %s/out.txt 2> %s/err.txt", test_dir,
             test_dir, test_dir);
    return system(command);
#endif
}

void test_regression_061_cpp_codegen_host_functions(void) {
    const char *source =
        "private struct Point:\n"
        "\tpublic x: int\n"
        "\tpublic y: int\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(host_add(20, 22))\n"
        "\tprint(host_greet(\"freya\"))\n"
        "\tvar p: Point = host_shift(Point { x: 1, y: 2 })\n"
        "\tprint(p.x + p.y)\n"
        "\tprint(host_sum([1, 2, 3, 4]))\n"
        "\tprint(host_lookup(Map<string, int> "
        "{ \"answer\": 42 }))\n"
        "\tprint(host_pair((7, \"pair\")))\n"
        "\tvar add: Function(int, int) -> int = host_add\n"
        "\tprint(add(1, 2))\n"
        "end\n";
    FreyaEmbedVm *vm = make_vm();
    char *generated = NULL;
    char *output;
    long pid;
#if defined(_WIN32)
    pid = (long)GetCurrentProcessId();
#else
    pid = (long)getpid();
#endif
    snprintf(test_dir, sizeof test_dir,
             "freya-regression-061-%ld-%ld", pid, (long)time(NULL));
#if defined(_WIN32)
    TEST_ASSERT_EQUAL_INT(0, _mkdir(test_dir));
#else
    TEST_ASSERT_EQUAL_INT(0, mkdir(test_dir, 0700));
#endif

    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_generate_cpp(vm, "host.frey", source,
                                 &generated));
    TEST_ASSERT_NOT_NULL(generated);
    TEST_ASSERT_NOT_NULL(strstr(generated, "freya_cpp_register_host"));
    TEST_ASSERT_NOT_NULL(strstr(generated, "\"host_add\""));
    TEST_ASSERT_NULL(strstr(generated, "host_unused"));
    write_file("generated.cpp", generated);
    write_file("host.cpp", host_source);
    {
        char path[512];
        FILE *file;
        snprintf(path, sizeof path, "%s/host.cpp", test_dir);
        file = fopen(path, "a");
        TEST_ASSERT_NOT_NULL(file);
        fputs(host_source_b, file);
        fclose(file);
    }
    free(generated);

    TEST_ASSERT_EQUAL_INT(0, build_and_run(""));
    output = read_file("out.txt");
    TEST_ASSERT_EQUAL_STRING(
        "42\nhello freya\n33\n10\n42\npair:7\n3\n", output);
    free(output);

    /* Nobody registers: the first call reports at its call
       site, exactly as the VM reports an unregistered host
       function. */
    TEST_ASSERT_NOT_EQUAL(0, build_and_run(
                                 "-DFREYA_HOST_SKIP_REGISTER"));
    output = read_file("err.txt");
    TEST_ASSERT_NOT_NULL(strstr(
        output, "host.frey:6:8: error[E1006]: host function "
                "is not registered"));
    free(output);

    /* A callback failure is a runtime error at the call
       site with the callback message. */
    generated = NULL;
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_generate_cpp(
            vm, "host.frey",
            "private struct Point:\n"
            "\tpublic x: int\n"
            "\tpublic y: int\n"
            "end\n"
            "private function main() -> void:\n"
            "\tprint(host_fail())\n"
            "end\n",
            &generated));
    write_file("generated.cpp", generated);
    free(generated);
    TEST_ASSERT_NOT_EQUAL(0, build_and_run(""));
    output = read_file("err.txt");
    TEST_ASSERT_NOT_NULL(strstr(
        output, "host.frey:6:8: error[E1006]: host says no"));
    free(output);

    /* A reachable signature that cannot cross as a tree is
       a generation error naming the type. */
    generated = NULL;
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_generate_cpp(
            vm, "host.frey",
            "private struct Point:\n"
            "\tpublic x: int\n"
            "\tpublic y: int\n"
            "end\n"
            "private function main() -> void:\n"
            "\tprint(host_unused(Channel<int>::unbounded()))\n"
            "end\n",
            &generated));
    TEST_ASSERT_NULL(generated);
    TEST_ASSERT_NOT_NULL(
        strstr(freya_embed_last_error(vm), "private host function type"));
    TEST_ASSERT_NOT_NULL(strstr(freya_embed_last_error(vm),
                                "synchronized handles"));

    freya_embed_destroy(vm);
}
