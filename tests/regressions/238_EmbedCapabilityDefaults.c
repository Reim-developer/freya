#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif

#include "unity.h"

#include <Freya.h>
#include <stdlib.h>
#include <string.h>

/* Regression: freya_embed_create(NULL) granted every
   capability, and the internal VM treated a zero capability
   mask as FREYA_CAP_ALL, kept empty only by a sentinel bit
   at the embedding and sandbox call sites. Embedding is now
   deny-by-default at every layer: a NULL config and a zero
   mask grant nothing, unknown bits grant nothing, and the
   only grant-everything path is the explicitly named
   freya_embed_config_unrestricted. */

static const char *const SOURCE =
    "FROM std IMPORT fs\n"
    "FROM std IMPORT io\n"
    "PRIVATE FUNCTION pure() RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN 7\n"
    "END FUNCTION pure\n"
    "PRIVATE FUNCTION read_env() RETURNS IMMUTABLE VALUE string:\n"
    "\tRETURN env(\"FREYA_EMBED_REGRESSION_238\").value_or(\"missing\")\n"
    "END FUNCTION read_env\n"
    "PRIVATE FUNCTION read_file() RETURNS IMMUTABLE VALUE Result OF string AND string:\n"
    "\tRETURN fs::read(\"freya-embed-regression-238-absent.txt\")\n"
    "END FUNCTION read_file\n"
    "PRIVATE FUNCTION read_stdin() RETURNS IMMUTABLE VALUE Maybe OF string:\n"
    "\tRETURN io::read_line()\n"
    "END FUNCTION read_stdin\n"
    "PRIVATE FUNCTION quit() RETURNS IMMUTABLE VALUE void:\n"
    "\texit(7)\n"
    "END FUNCTION quit\n";

static FreyaEmbedVm *load_vm(const FreyaEmbedConfig *config) {
    FreyaEmbedVm *vm = freya_embed_create(config);
    TEST_ASSERT_NOT_NULL(vm);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_load_source(vm, "t.frey", SOURCE));
    return vm;
}

/* Every capability probe is denied, pure code still runs,
   and the VM stays usable after each denial. */
static void assert_denied(FreyaEmbedVm *vm) {
    FreyaEmbedValue result;
    int exit_code = -1;
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_call(vm, "read_env", NULL, 0, &result, NULL));
    TEST_ASSERT_NOT_NULL(
        strstr(freya_embed_last_error(vm), "capability"));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_call(vm, "read_file", NULL, 0, &result, NULL));
    TEST_ASSERT_NOT_NULL(
        strstr(freya_embed_last_error(vm), "capability"));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_call(vm, "read_stdin", NULL, 0, &result, NULL));
    TEST_ASSERT_NOT_NULL(
        strstr(freya_embed_last_error(vm), "capability"));
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_call(vm, "quit", NULL, 0, &result, &exit_code));
    TEST_ASSERT_NOT_NULL(
        strstr(freya_embed_last_error(vm), "capability"));
    TEST_ASSERT_EQUAL_INT(-1, exit_code);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_call(vm, "pure", NULL, 0, &result, NULL));
    TEST_ASSERT_EQUAL_INT(7, (int)result.integer_value);
    freya_embed_value_free(&result);
}

void test_regression_238_embed_capability_defaults(void) {
    FreyaEmbedConfig config;
    FreyaEmbedVm *vm;
    FreyaEmbedValue result;
    int exit_code = -1;
#if defined(_WIN32)
    _putenv_s("FREYA_EMBED_REGRESSION_238", "granted");
#else
    setenv("FREYA_EMBED_REGRESSION_238", "granted", 1);
#endif

    /* The named configurations state their whole surface. */
    config = freya_embed_config_default();
    TEST_ASSERT_EQUAL_UINT(0, config.capabilities);
    TEST_ASSERT_EQUAL_UINT(0, (unsigned)config.instruction_budget);
    TEST_ASSERT_EQUAL_UINT(0, (unsigned)config.memory_cap);
    TEST_ASSERT_EQUAL_INT(1, config.jit_enabled);
    TEST_ASSERT_NULL(config.output);
    config = freya_embed_config_unrestricted();
    TEST_ASSERT_EQUAL_UINT(FREYA_EMBED_CAP_ALL, config.capabilities);
    TEST_ASSERT_EQUAL_UINT(0, (unsigned)config.instruction_budget);
    TEST_ASSERT_EQUAL_UINT(0, (unsigned)config.memory_cap);
    TEST_ASSERT_EQUAL_INT(1, config.jit_enabled);
    TEST_ASSERT_NULL(config.output);

    /* NULL config: deny by default, never grant everything. */
    vm = load_vm(NULL);
    assert_denied(vm);
    freya_embed_destroy(vm);

    /* The explicit default config denies the same way. */
    config = freya_embed_config_default();
    vm = load_vm(&config);
    assert_denied(vm);
    freya_embed_destroy(vm);

    /* A zero-initialized config is a zero mask, not all. */
    memset(&config, 0, sizeof config);
    vm = load_vm(&config);
    assert_denied(vm);
    freya_embed_destroy(vm);

    /* Unknown bits grant nothing, alone or beside a real
       grant: the sentinel bit the old encoding relied on is
       inert, and an env-only mask still denies the file. */
    config = freya_embed_config_default();
    config.capabilities = 1u << 31;
    vm = load_vm(&config);
    assert_denied(vm);
    freya_embed_destroy(vm);
    config.capabilities = FREYA_EMBED_CAP_ENV | (1u << 31);
    vm = load_vm(&config);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_call(vm, "read_env", NULL, 0, &result, NULL));
    TEST_ASSERT_EQUAL_STRING("granted", result.string_value);
    freya_embed_value_free(&result);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_ERROR,
        freya_embed_call(vm, "read_file", NULL, 0, &result, NULL));
    TEST_ASSERT_NOT_NULL(
        strstr(freya_embed_last_error(vm), "capability"));
    freya_embed_destroy(vm);

    /* The explicitly unrestricted config grants: the env
       value is read, the absent file is an ordinary Result
       error rather than a capability denial, and exit is
       reported as a value. */
    config = freya_embed_config_unrestricted();
    vm = load_vm(&config);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_call(vm, "read_env", NULL, 0, &result, NULL));
    TEST_ASSERT_EQUAL_STRING("granted", result.string_value);
    freya_embed_value_free(&result);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_OK,
        freya_embed_call(vm, "read_file", NULL, 0, &result, NULL));
    freya_embed_value_free(&result);
    TEST_ASSERT_EQUAL_INT(
        FREYA_EMBED_EXITED,
        freya_embed_call(vm, "quit", NULL, 0, &result, &exit_code));
    TEST_ASSERT_EQUAL_INT(7, exit_code);
    freya_embed_destroy(vm);
}
