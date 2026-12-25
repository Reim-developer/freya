#include <stdio.h>
#include <string.h>

#include "freya/build_file.h"
#include "unity.h"

/* Regression: the remote cache sent its bearer token
   over plaintext http:// to any host and accepted
   entries the same way, while the docs claimed a
   poisoned entry could never restore. The bundle
   hashes are unkeyed and travel inside the bundle, so
   they detect corruption, not a writer (or a
   plaintext intermediary) assembling a
   self-consistent bundle for a key. The model is now
   stated as a trusted cache - writers and the service
   are trusted for output provenance - and the
   transport boundary is enforced in validation, which
   build.frey analysis, the CLI, and every cache
   request share: http:// is refused to a non-loopback
   host with or without a token, https:// is accepted
   anywhere, and http:// on loopback (a local cache
   process) keeps working. Signing entries against an
   untrusted cache remains a separate design decision.
   On the unfixed validator every refusal below is
   accepted. */

static int validate(const char *url, const char *auth_env,
                    char *error, size_t capacity) {
    error[0] = '\0';
    return freya_remote_cache_validate(url, auth_env, error,
                                       capacity);
}

void test_regression_127_remote_cache_plaintext_refusal(
    void) {
    char error[512];

    /* Plaintext beyond loopback: refused, token or
       not, and the diagnostic names the https and
       loopback alternatives. */
    TEST_ASSERT_FALSE(validate("http://cache.example.com",
                               NULL, error, sizeof error));
    TEST_ASSERT_NOT_NULL(strstr(error, "https://"));
    TEST_ASSERT_NOT_NULL(strstr(error, "loopback"));
    TEST_ASSERT_FALSE(validate("http://cache.example.com",
                               "FREYA_CACHE_TOKEN", error,
                               sizeof error));
    TEST_ASSERT_FALSE(validate("http://192.168.1.5:4711",
                               "FREYA_CACHE_TOKEN", error,
                               sizeof error));
    TEST_ASSERT_FALSE(validate("http://0.0.0.0:4711", NULL,
                               error, sizeof error));
    TEST_ASSERT_FALSE(validate("http://[::]:4711", NULL,
                               error, sizeof error));
    /* A DNS name that merely starts with "127." is not
       loopback, however it resolves. */
    TEST_ASSERT_FALSE(
        validate("http://127.evil.example.com", NULL, error,
                 sizeof error));
    TEST_ASSERT_FALSE(validate("http://localhost.evil.com",
                               NULL, error, sizeof error));

    /* https anywhere, with or without a token. */
    TEST_ASSERT_TRUE(validate("https://cache.example.com",
                              NULL, error, sizeof error));
    TEST_ASSERT_TRUE(validate("https://cache.example.com",
                              "FREYA_CACHE_TOKEN", error,
                              sizeof error));
    TEST_ASSERT_TRUE(validate("https://192.168.1.5:4711",
                              "FREYA_CACHE_TOKEN", error,
                              sizeof error));

    /* Plaintext on loopback keeps working, token
       included: a local cache process is inside the
       boundary. */
    TEST_ASSERT_TRUE(validate("http://127.0.0.1:4711",
                              "FREYA_CACHE_TOKEN", error,
                              sizeof error));
    TEST_ASSERT_TRUE(validate("http://127.5.0.9", NULL, error,
                              sizeof error));
    TEST_ASSERT_TRUE(validate("http://localhost:4711",
                              "FREYA_CACHE_TOKEN", error,
                              sizeof error));
    TEST_ASSERT_TRUE(validate("http://LOCALHOST", NULL, error,
                              sizeof error));
    TEST_ASSERT_TRUE(validate("http://[::1]:4711",
                              "FREYA_CACHE_TOKEN", error,
                              sizeof error));

    /* The pre-existing declaration rules are
       unchanged. */
    TEST_ASSERT_TRUE(validate(NULL, NULL, error, sizeof error));
    TEST_ASSERT_TRUE(validate("", NULL, error, sizeof error));
    TEST_ASSERT_FALSE(validate(NULL, "FREYA_CACHE_TOKEN",
                               error, sizeof error));
    TEST_ASSERT_FALSE(validate("ftp://cache.example.com",
                               NULL, error, sizeof error));
    TEST_ASSERT_FALSE(
        validate("https://user@cache.example.com", NULL,
                 error, sizeof error));
    TEST_ASSERT_FALSE(validate("https://cache.example.com",
                               "9BAD-NAME", error,
                               sizeof error));
}
