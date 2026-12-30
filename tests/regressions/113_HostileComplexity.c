#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#include "../test_util.h"
#include "http_server.h"
#include "freya/tools.h"
#include "unity.h"

/* Regression: hostile generated inputs made several paths
   quadratic or worse. Struct containment re-walked every
   diamond path (exponential), did-you-mean scanned every
   declaration per unknown name, the formatter rescanned
   the token stream per "<" and "?", every 8-byte string
   hashed to the same map bucket (the overlapping head and
   tail loads cancelled), and glob retried a literal
   segment after a star at every name offset in the
   interpreter. Each case below is sized so the old path
   takes seconds to effectively forever and the fixed path
   is instant; the assertions pin the visible result, not
   the timing. */

typedef struct {
    char *data;
    size_t length;
    size_t capacity;
} Source;

static void source_add(Source *source, const char *text) {
    size_t length = strlen(text);
    if (source->length + length + 1 > source->capacity) {
        size_t capacity = source->capacity == 0
                              ? 4096
                              : source->capacity;
        while (capacity < source->length + length + 1) {
            capacity *= 2;
        }
        source->data = (char *)realloc(source->data, capacity);
        TEST_ASSERT_NOT_NULL(source->data);
        source->capacity = capacity;
    }
    memcpy(source->data + source->length, text, length + 1);
    source->length += length;
}

static void source_addf(Source *source, const char *format, ...) {
    char buffer[512];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    source_add(source, buffer);
}

void test_regression_113_hostile_complexity(void) {
    RunResult result;
    Source source;
    int i;

    /* Diamond struct containment: S_i holds two S_{i-1}.
       Depth 32 is 2^32 paths for a re-walking cycle check. */
    memset(&source, 0, sizeof source);
    source_add(&source,
               "PRIVATE STRUCTURE S0:\n"
               "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
               "END STRUCTURE S0\n");
    for (i = 1; i <= 32; i++) {
        source_addf(&source,
                    "PRIVATE STRUCTURE S%d:\n"
                    "\tPUBLIC MUTABLE VALUE FIELD a: S%d\n"
                    "\tPUBLIC MUTABLE VALUE FIELD b: S%d\n"
                    "END STRUCTURE S%d\n",
                    i, i - 1, i - 1, i);
    }
    source_add(&source,
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
               "\tprint(1)\n"
               "END FUNCTION main\n");
    result = run_source(source.data);
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("1\n", result.output);
    free(source.data);

    /* Unknown names against many declarations: the
       suggestion must still be the closest declaration. */
    memset(&source, 0, sizeof source);
    for (i = 0; i < 1200; i++) {
        source_addf(&source,
                    "PRIVATE FUNCTION some_long_function_name_%d(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
                    "\tRETURN x\n"
                    "END FUNCTION some_long_function_name_%d\n",
                    i, i);
    }
    source_add(&source, "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n");
    for (i = 0; i < 1200; i++) {
        source_addf(&source,
                    "\tprint(some_long_function_nam_%d(1))\n", i);
    }
    source_add(&source, "END FUNCTION main\n");
    result = run_source(source.data);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "did you mean 'some_long_function_name_0'?"));
    free(source.data);

    /* 8-byte map keys: key10000..key21999 all hashed to
       one bucket, so insertion probed quadratically. The
       same shape arrives through JSON objects with
       generated keys. */
    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE map: Map OF string TO integer = Map OF string TO integer {}\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 10000..22000:\n"
        "\t\tmap.insert(\"key{i}\", i)\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 10000..22000:\n"
        "\t\tBIND total + map.get(\"key{i}\").value_or(0) TO total\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    /* Sum of 10000..21999. */
    TEST_ASSERT_EQUAL_STRING("191994000\n", result.output);

    /* Formatter: a long comparison chain and a long
       question chain each rescanned to the end of the
       expression per operator. The chain stays within the
       parser depth bound: fmt parses before formatting and
       refuses a deeper chain with the nesting diagnostic,
       as check does. */
    {
        FreyaArena *arena = freya_arena_new();
        FreyaDiagList diags;
        char *formatted;
        memset(&source, 0, sizeof source);
        source_add(&source,
                   "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                   "\tIMMUTABLE VALUE VARIABLE a: integer = 1\n"
                   "\tprint(a");
        for (i = 0; i < 400; i++) {
            source_add(&source, " LESS THAN a");
        }
        source_add(&source, ")\n"
        	"END FUNCTION main\n");
        freya_diag_init(&diags);
        formatted = freya_format_source(arena, source.data,
                                        source.length, &diags);
        TEST_ASSERT_NOT_NULL(formatted);
        TEST_ASSERT_NOT_NULL(strstr(formatted, "a LESS THAN a LESS THAN a"));
        free(formatted);
        free(source.data);
        freya_arena_free(arena);
    }

    /* Glob: "*aaaa...b" over names of nothing but "a"
       retried the segment at every offset. */
    {
        const char *dir = "freya-regression-113-glob";
        char path[512];
        int made = 0;
#if defined(_WIN32)
        made = _mkdir(dir) == 0;
#else
        made = mkdir(dir, 0777) == 0;
#endif
        TEST_ASSERT_TRUE(made);
        for (i = 0; i < 800; i++) {
            FILE *file;
            int j;
            snprintf(path, sizeof path, "%s/", dir);
            for (j = 0; j < 80; j++) {
                strcat(path, "a");
            }
            snprintf(path + strlen(path),
                     sizeof path - strlen(path), "%d", i);
            file = fopen(path, "wb");
            TEST_ASSERT_NOT_NULL(file);
            fclose(file);
        }
        memset(&source, 0, sizeof source);
        source_add(&source,
                   "FROM std IMPORT fs\n"
                   "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                   "\tMATCH fs::glob(\"freya-regression-113-glob\", \"*");
        for (i = 0; i < 40; i++) {
            source_add(&source, "a");
        }
        source_add(&source,
                   "b\"):\n"
                   "\t\tCASE Success(IMMUTABLE VALUE names):\n"
                   "\t\t\tprint(len(names))\n"
                   "\t\tEND\n"
                   "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
                   "\t\t\tprint(message)\n"
                   "\t\tEND\n"
                   "\tEND\n"
                   "END FUNCTION main\n");
        result = run_source(source.data);
        free(source.data);
        for (i = 0; i < 800; i++) {
            int j;
            snprintf(path, sizeof path, "%s/", dir);
            for (j = 0; j < 80; j++) {
                strcat(path, "a");
            }
            snprintf(path + strlen(path),
                     sizeof path - strlen(path), "%d", i);
            remove(path);
        }
#if defined(_WIN32)
        _rmdir(dir);
#else
        rmdir(dir);
#endif
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_EQUAL_STRING("0\n", result.output);
    }

    /* HTTP framing: a chunked proxy response drip-fed one
       byte at a time, with a long chunk extension and a
       long trailer. Every CRLF arrives split across recvs;
       the old frame scan reparsed the accumulated body per
       recv and called a split CRLF after chunk data
       malformed. */
    {
        RegressionServer proxy;
        const char *responses[1];
        char response[1024];
        char program[4096];
        char *at = response;
        at += sprintf(at,
                      "HTTP/1.1 200 OK\r\n"
                      "Transfer-Encoding: chunked\r\n"
                      "Connection: close\r\n\r\n"
                      "5; extension=");
        memset(at, 'a', 120);
        at += 120;
        at += sprintf(at, "\r\nhello\r\n0\r\nX-Trailer: ");
        memset(at, 'b', 120);
        at += 120;
        sprintf(at, "\r\n\r\n");
        responses[0] = response;
        TEST_ASSERT_TRUE(regression_server_start_chunked(
            &proxy, 1, responses, 1));
        snprintf(program, sizeof program,
                 "FROM std IMPORT env\n"
                 "FROM std IMPORT https\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tenv::set(\"HTTP_PROXY\", \"http://127.0.0.1:%d\")\n"
                 "\tenv::set(\"http_proxy\", \"http://127.0.0.1:%d\")\n"
                 "\tenv::set(\"NO_PROXY\", EMPTY STRING)\n"
                 "\tenv::set(\"no_proxy\", EMPTY STRING)\n"
                 "\tprint(https::request(\"GET\", \"http://127.0.0.1:9/\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, TRUE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
                 "\tenv::set(\"HTTP_PROXY\", EMPTY STRING)\n"
                 "\tenv::set(\"http_proxy\", EMPTY STRING)\n"
                 "END FUNCTION main\n",
                 proxy.port, proxy.port);
        result = run_source(program);
        regression_server_join(&proxy);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_EQUAL_STRING("hello\n", result.output);
    }
}
