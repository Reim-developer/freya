#include "freya/cpp_codegen.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: the C++ target rejected every program reaching
   crypto hashes, TCP sockets, or HTTP requests, because the
   generated file linked no TLS, HTTP, or cryptography library.
   Those primitives now lower to the support library: generation
   succeeds, the net runtime template is embedded, and the
   generated header names the sibling bundled archive to link
   (regression 069 covers the self-contained archive itself).
   A program
   that reaches none of them must mention neither, so the
   single-file build story stays exact. */

static char *generate(const char *source) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaProgram program;
    char *generated;
    freya_diag_init(&diags);
    freya_comptime_register();
    memset(&program, 0, sizeof program);
    if (freya_load_program_source(arena, "test.frey", source,
                                  strlen(source), &program,
                                  &diags) != 0) {
        /* Diagnostics recorded; generation is skipped below. */
    }
    if (!freya_diag_has_errors(&diags)) {
        freya_check(arena, &program, &diags);
    }
    TEST_ASSERT_FALSE_MESSAGE(freya_diag_has_errors(&diags),
                              "test program must type-check");
    generated = freya_generate_cpp(arena, &program, "test.frey",
                                   &diags);
    freya_arena_free(arena);
    return generated;
}

void test_regression_054_cpp_codegen_net_support(void) {
    char *net = generate(
        "import std::crypto from std as crypto\n"
        "import std::https from std as https\n"
        "private function main() -> void:\n"
        "\tprint(crypto::sha256(\"freya\"))\n"
        "\tprint(https::get(\"https://example.com\").is_ok())\n"
        "end\n");
    char *plain;
    TEST_ASSERT_NOT_NULL_MESSAGE(
        net, "crypto/https program must generate");
    TEST_ASSERT_NOT_NULL(strstr(net, "freya_cpp_net.hpp"));
    TEST_ASSERT_NOT_NULL(
        strstr(net, "freya_cpp_support_bundle"));
    TEST_ASSERT_NOT_NULL(strstr(net, "freya_crypto_sha256_hex"));
    free(net);

    plain = generate("private function main() -> void:\n"
                     "\tprint(\"hello\")\n"
                     "end\n");
    TEST_ASSERT_NOT_NULL(plain);
    TEST_ASSERT_NULL(strstr(plain, "freya_cpp_net.hpp"));
    TEST_ASSERT_NULL(strstr(plain, "freya_cpp_support_bundle"));
    free(plain);
}
