#include "../test_util.h"
#include "unity.h"

/* Regression: std Failure values were bimodal. Filesystem and
   JSON errors named the path and OS reason, while TCP said
   only "connect failed", sha256_file said only "filesystem
   operation failed", parse_integer said only "invalid integer",
   and a random_bytes precondition error pointed inside
   std/crypto.frey (under a build-cache path when run from
   Bazel) instead of at the user call site. Every Failure below
   must name the operation, its target, and the reason
   class; the runtime error must anchor at test.frey. */
void test_regression_130_std_error_context(void) {
    RunResult result = run_source(
        "FROM std IMPORT tcp\n"
        "FROM std IMPORT crypto\n"
        "FROM std IMPORT fs\n"
        "\n"
        "PRIVATE FUNCTION show_integer(IMMUTABLE VALUE value: Result OF integer AND string) RETURNS IMMUTABLE VALUE void:\n"
        "\tMATCH value:\n"
        "\t\tCASE Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION show_integer\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMATCH tcp::TcpStream::connect(\"127.0.0.1\", 1):\n"
        "\t\tCASE Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMATCH tcp::TcpStream::connect(EMPTY STRING, 0):\n"
        "\t\tCASE Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE listener: tcp::TcpListener = tcp::TcpListener::bind(0) OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE port: integer = listener.local_port() OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE closed: tcp::TcpStream = tcp::TcpStream::connect(\"127.0.0.1\", port) OTHERWISE ERROR\n"
        "\tclosed.close()\n"
        "\tlistener.close()\n"
        "\tMATCH closed.read(16):\n"
        "\t\tCASE Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMATCH closed.write(\"x\"):\n"
        "\t\tCASE Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMATCH crypto::sha256_file(\"freya-missing-130.bin\"):\n"
        "\t\tCASE Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tshow_integer(fs::remove(\"freya-missing-130.bin\"))\n"
        "\tshow_integer(fs::rename(\"freya-missing-130.bin\", \"freya-other-130.bin\"))\n"
        "\tMATCH fs::read_dir(\"freya-missing-dir-130\"):\n"
        "\t\tCASE Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tshow_integer(\"42x\".parse_integer())\n"
        "\tshow_integer(EMPTY STRING.parse_integer())\n"
        "\tshow_integer(\"-\".parse_integer())\n"
        "\tshow_integer(\"99999999999999999999999999\".parse_integer())\n"
        "\tMATCH \"-5\".parse_u32():\n"
        "\t\tCASE Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMATCH \"1.5x\".parse_float():\n"
        "\t\tCASE Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMATCH \"1e999\".parse_float():\n"
        "\t\tCASE Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMATCH \"0x10\".parse_float():\n"
        "\t\tCASE Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tshow_integer(\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\".parse_integer())\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    /* Operation, target, and OS reason. The reason text is
       the platform strerror, so only the prefix is pinned. */
    TEST_ASSERT_NOT_NULL(strstr(
        result.output, "connect to 127.0.0.1:1 failed: "));
    TEST_ASSERT_NOT_NULL(strstr(
        result.output,
        "tcp connect to :0 failed: host must be non-empty "
        "and port must be in 1..65535"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.output,
        "tcp read failed: handle "));
    TEST_ASSERT_NOT_NULL(strstr(
        result.output, "tcp write failed: handle "));
    TEST_ASSERT_NOT_NULL(strstr(
        result.output, "is not an open stream"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.output, "freya-missing-130.bin: "));
    TEST_ASSERT_NOT_NULL(strstr(
        result.output,
        "freya-missing-130.bin: cannot rename to "
        "'freya-other-130.bin': "));
    TEST_ASSERT_NOT_NULL(strstr(
        result.output, "freya-missing-dir-130: "));
    TEST_ASSERT_NULL(strstr(result.output,
                            "filesystem operation failed"));
    TEST_ASSERT_NULL(strstr(result.output, "connect failed\n"));
    /* Parse errors name the bounded input and reason. */
    TEST_ASSERT_NOT_NULL(strstr(
        result.output,
        "invalid integer '42x': unexpected character 'x' at "
        "byte 2"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.output, "invalid integer '': input is empty"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.output,
        "invalid integer '-': sign with no digits"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.output,
        "value is out of range for integer"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.output,
        "invalid integer '-5': negative value is out of range "
        "for u32"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.output,
        "invalid float '1.5x': unexpected character 'x' at "
        "byte 3"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.output,
        "invalid float '1e999': value is out of range for "
        "float"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.output,
        "invalid float '0x10': unexpected character 'x' at "
        "byte 1"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.output,
        "(40 bytes): unexpected character 'a' at byte 0"));

    /* A std precondition error anchors at the user call
       site, never inside std or a build cache. */
    result = run_source(
        "FROM std IMPORT crypto\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE bytes: string = crypto::random_bytes(-1)\n"
        "\tprint(bytes)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "TEST.frey:4:"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "crypto::random_bytes count must be between 0 and "
        "1048576"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "std/crypto"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "_bazel"));
}
