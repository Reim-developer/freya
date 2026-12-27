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
        "import std::tcp from std as tcp\n"
        "import std::crypto from std as crypto\n"
        "import std::fs from std as fs\n"
        "\n"
        "private function show_integer(value: Result<integer, string>)"
        " returns void:\n"
        "\tmatch value:\n"
        "\t\tcase Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n"
        "\n"
        "private function main() returns void:\n"
        "\tmatch tcp::TcpStream::connect(\"127.0.0.1\", 1):\n"
        "\t\tcase Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "\tmatch tcp::TcpStream::connect(\"\", 0):\n"
        "\t\tcase Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "\tvariable listener: tcp::TcpListener = "
        "tcp::TcpListener::bind(0) otherwise error\n"
        "\tvariable port: integer = listener.local_port() otherwise error\n"
        "\tvariable closed: tcp::TcpStream = tcp::TcpStream::connect("
        "\"127.0.0.1\", port) otherwise error\n"
        "\tclosed.close()\n"
        "\tlistener.close()\n"
        "\tmatch closed.read(16):\n"
        "\t\tcase Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "\tmatch closed.write(\"x\"):\n"
        "\t\tcase Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "\tmatch crypto::sha256_file("
        "\"freya-missing-130.bin\"):\n"
        "\t\tcase Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "\tshow_integer(fs::remove(\"freya-missing-130.bin\"))\n"
        "\tshow_integer(fs::rename(\"freya-missing-130.bin\","
        " \"freya-other-130.bin\"))\n"
        "\tmatch fs::read_dir(\"freya-missing-dir-130\"):\n"
        "\t\tcase Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "\tshow_integer(\"42x\".parse_integer())\n"
        "\tshow_integer(\"\".parse_integer())\n"
        "\tshow_integer(\"-\".parse_integer())\n"
        "\tshow_integer(\"99999999999999999999999999\""
        ".parse_integer())\n"
        "\tmatch \"-5\".parse_u32():\n"
        "\t\tcase Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "\tmatch \"1.5x\".parse_float():\n"
        "\t\tcase Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "\tmatch \"1e999\".parse_float():\n"
        "\t\tcase Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "\tmatch \"0x10\".parse_float():\n"
        "\t\tcase Success(_):\n"
        "\t\t\tprint(\"OK\")\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "\tshow_integer(\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\""
        ".parse_integer())\n"
        "end\n");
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
        "import std::crypto from std as crypto\n"
        "\n"
        "private function main() returns void:\n"
        "\tvariable bytes: string = crypto::random_bytes(-1)\n"
        "\tprint(bytes)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "test.frey:4:"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "crypto::random_bytes count must be between 0 and "
        "1048576"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "std/crypto"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "_bazel"));
}
