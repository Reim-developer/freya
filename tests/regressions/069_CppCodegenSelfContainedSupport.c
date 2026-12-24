#include "unity.h"
#include "cpp_program.h"

/* Regression: a generated C++ program reaching std/crypto,
   std/tcp, or std/https linked the support bundle from the
   distribution lib directory, so the user had to locate that
   path before the one documented compile command could run.
   The bundle is now embedded in the compiler library:
   generation reports exactly when it is needed, the archive
   bytes copy and write byte for byte, the generated header
   names the sibling archive with the POSIX and MSVC compile
   commands and no distribution path, and a program using
   all three surfaces compiles and runs linking only the
   sibling archive and platform libraries. A program that
   reaches none of them reports no archive and mentions
   none. */

static FreyaCppOutput generate_output(const char *source) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaProgram program;
    FreyaCppOutput output;
    freya_diag_init(&diags);
    freya_comptime_register();
    memset(&program, 0, sizeof program);
    if (freya_load_program_source(arena, "test.frey", source,
                                  strlen(source), &program,
                                  &diags) != 0) {
        /* Diagnostics recorded; checks below report them. */
    }
    if (!freya_diag_has_errors(&diags)) {
        freya_check(arena, &program, &diags);
    }
    TEST_ASSERT_FALSE_MESSAGE(freya_diag_has_errors(&diags),
                              "test program must type-check");
    TEST_ASSERT_TRUE_MESSAGE(
        freya_generate_cpp_output(arena, &program, "test.frey",
                                  &diags, &output),
        "test program must generate C++");
    freya_arena_free(arena);
    return output;
}

void test_regression_069_cpp_codegen_self_contained_support(
    void) {
    FreyaCppOutput net = generate_output(
        "import std::crypto from std as crypto\n"
        "import std::https from std as https\n"
        "import std::tcp from std as tcp\n"
        "private function main() -> void:\n"
        "\tprint(crypto::sha256(\"abc\"))\n"
        "\tprint(crypto::hmac_sha256(\"key\", \"abc\"))\n"
        "\tprint(https::get(\"http://127.0.0.1/\").is_err())\n"
        "\tprint(tcp::TcpStream::connect(\"127.0.0.1\", 0)"
        ".is_err())\n"
        "end\n");
    FreyaCppOutput plain = generate_output(
        "private function main() -> void:\n"
        "\tprint(\"hello\")\n"
        "end\n");
    size_t length = freya_cpp_support_bundle_length();
    unsigned char *bytes =
        (unsigned char *)malloc(length == 0 ? 1 : length);
    char *out = NULL;
    char *err = NULL;
    int status;

    TEST_ASSERT_TRUE(net.uses_support_bundle);
    TEST_ASSERT_NOT_NULL(
        strstr(net.source, "libfreya_cpp_support_bundle.a"));
    TEST_ASSERT_NOT_NULL(
        strstr(net.source, "freya_cpp_support_bundle.lib"));
    TEST_ASSERT_NOT_NULL(strstr(net.source, "ws2_32.lib"));
    /* No distribution path may remain in the link story. */
    TEST_ASSERT_NULL(strstr(net.source, "-L<freya>"));
    TEST_ASSERT_NULL(strstr(net.source, "LIBPATH"));
    TEST_ASSERT_NULL(strstr(net.source, "/path/to/freya"));

    TEST_ASSERT_FALSE(plain.uses_support_bundle);
    TEST_ASSERT_NULL(
        strstr(plain.source, "freya_cpp_support_bundle"));
    free(plain.source);

    /* The embedded archive inflates byte for byte: a real
       static archive with the platform file name, refused
       cleanly for a null or undersized destination. */
    TEST_ASSERT_TRUE(length > 8);
    TEST_ASSERT_NOT_NULL(bytes);
    TEST_ASSERT_TRUE(
        freya_cpp_support_bundle_copy(bytes, length));
    TEST_ASSERT_EQUAL_MEMORY("!<arch>\n", bytes, 8);
    TEST_ASSERT_FALSE(
        freya_cpp_support_bundle_copy(bytes, length - 1));
    TEST_ASSERT_FALSE(
        freya_cpp_support_bundle_copy(NULL, length));
    free(bytes);
#if defined(_WIN32)
    TEST_ASSERT_EQUAL_STRING(
        "freya_cpp_support_bundle.lib",
        freya_cpp_support_bundle_filename());
#else
    TEST_ASSERT_EQUAL_STRING(
        "libfreya_cpp_support_bundle.a",
        freya_cpp_support_bundle_filename());
#endif
    TEST_ASSERT_FALSE(freya_cpp_support_bundle_write(
        "freya-no-such-dir-069/archive.a"));

    /* Compile and run linking only the sibling archive the
       API wrote beside the generated file, plus platform
       libraries - the documented command, with no Freya
       distribution path anywhere in it. The tier-2 cross
       builds (armv7, riscv64, musl) run this binary under
       emulation with a host C++ compiler for a different
       architecture or C library than the bundle, so the
       archive cannot link there by construction; the
       archive assertions above still run, and the
       differential suite compiles and runs every net case
       with the sibling archive on each native platform. */
#if (defined(__linux__) && !defined(__GLIBC__)) || \
    defined(__arm__) || defined(__riscv)
    (void)status;
    (void)out;
    (void)err;
#else
    status = cpp_regression_build_run_support("069", net.source,
                                              &out, &err);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, status, out);
    TEST_ASSERT_EQUAL_STRING(
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410f"
        "f61f20015ad\n"
        "9c196e32dc0175f86f4b1cb89289d6619de6bee699e4c378e68309"
        "ed97a1a6ab\n"
        "true\n"
        "true\n",
        out);
    TEST_ASSERT_EQUAL_STRING("", err);
    free(out);
    free(err);
#endif
    free(net.source);
}
