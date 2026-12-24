#include "core/bytes.h"
#include "core/utf8.h"
#include "freya/value.h"
#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void expect_output(const char *source, const char *expected) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, result.output);
}

static void expect_error(const char *source, const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.diagnostics, needle),
                                 result.diagnostics);
}

static void expect_no_leak(const char *source, const char *expected) {
    size_t baseline = freya_runtime_live_objects();
    expect_output(source, expected);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline, freya_runtime_live_objects(),
                                   "heap objects leaked");
}

static const char *NATURALS =
    "private struct Naturals:\n"
    "\tpublic current: int\n"
    "end\n"
    "impl Iterator<int> for Naturals:\n"
    "\tpublic function next(mutable var self: Naturals) -> Option<int>:\n"
    "\t\tvar value: int = self.current\n"
    "\t\tself.current += 1\n"
    "\t\treturn Some(value)\n"
    "\tend\n"
    "end\n";

static void test_adapter_chains(void) {
    expect_no_leak(
        "private function main() -> void:\n"
        "\tvar values: int[] = [1, 2, 3, 4, 5, 6]\n"
        "\tprint(values.map(anonymous function (x: int) -> int => x * x)\n"
        "\t\t.filter(anonymous function (x: int) -> bool => x % 2 == 0)\n"
        "\t\t.take(2).sum())\n"
        "\tprint(values.skip(4).collect()[0])\n"
        "\tprint((0..100).take(3).count())\n"
        "\tprint(\"abc\".map(anonymous function (c: char) -> string => \"\" + c + c).collect()[1])\n"
        "\tvar pairs: Pair<int, string>[] =\n"
        "\t\t[\"a\", \"b\"].enumerate().collect()\n"
        "\tprint(pairs[1].first)\n"
        "\tprint(pairs[1].second)\n"
        "\tvar zipped: Pair<int, string>[] = [1, 2, 3].zip([\"x\"]).collect()\n"
        "\tprint(len(zipped))\n"
        "\tprint([1, 2, 3].fold(10, anonymous function (acc: int, x: int) -> int => acc + x))\n"
        "\tprint([1, 2, 3].find(anonymous function (x: int) -> bool => x > 1).unwrap_or(-1))\n"
        "\tprint([1, 2, 3].any(anonymous function (x: int) -> bool => x == 3))\n"
        "\tprint([1, 2, 3].all(anonymous function (x: int) -> bool => x > 0))\n"
        "\tmutable var seen: int = 0\n"
        "\t[1, 2, 3].for_each(anonymous function [capture seen] (x: int) -> void:\n"
        "\t\tseen += x\n"
        "\tend)\n"
        "\tprint(seen)\n"
        "\tfor pair: Pair<int, int> in [10, 20].enumerate():\n"
        "\t\tprint(pair.first + pair.second)\n"
        "\tend\n"
        "end\n",
        "20\n5\n3\nbb\n1\nb\n1\n16\n2\ntrue\ntrue\n6\n10\n21\n");
}

static void test_adapter_laziness_and_infinite(void) {
    char source[4096];
    snprintf(source, sizeof source,
             "%s"
             "private function main() -> void:\n"
             "\tmutable var calls: int = 0\n"
             "\tvar mapped: Iterator<int> = [1, 2, 3].map(\n"
             "\t\tanonymous function [capture calls] (x: int) -> int:\n"
             "\t\t\tcalls += 1\n"
             "\t\t\treturn x * 2\n"
             "\t\tend)\n"
             "\tprint(calls)\n"
             "\tprint(mapped.take(2).sum())\n"
             "\tprint(calls)\n"
             "\tmutable var naturals: Naturals = Naturals { current: 10 }\n"
             "\tprint(naturals.take(4).sum())\n"
             "\tprint(naturals.current)\n"
             "end\n",
             NATURALS);
    /* Adapter over a user iterator consumes a copy: the original
       variable is not advanced. */
    expect_output(source, "0\n6\n2\n46\n10\n");
}

static void test_option_result_methods(void) {
    expect_no_leak(
        "private function main() -> void:\n"
        "\tprint(Some(2).map(anonymous function (x: int) -> int => x * 5).unwrap_or(0))\n"
        "\tvar none: Option<int> = None\n"
        "\tprint(none.is_none())\n"
        "\tprint(none.unwrap_or(7))\n"
        "\tprint(Some(3).and_then(\n"
        "\t\tanonymous function (x: int) -> Option<int> => Some(x + 1)).expect(\"value\"))\n"
        "\tvar ok: Result<int, string> = Ok(4)\n"
        "\tprint(ok.is_ok())\n"
        "\tprint(ok.map(anonymous function (x: int) -> int => x + 1).unwrap_or(0))\n"
        "\tvar err: Result<int, string> = Err(\"bad\")\n"
        "\tprint(err.is_err())\n"
        "\tprint(err.unwrap_or(-1))\n"
        "\tprint(match err { Ok(v) => v, Err(message) => len(message) })\n"
        "end\n",
        "10\ntrue\n7\n4\ntrue\n5\ntrue\n-1\n3\n");
    expect_error("private function main() -> void:\n"
                 "\tvar none: Option<int> = None\n"
                 "\tprint(none.expect(\"missing value\"))\n"
                 "end\n",
                 "missing value");
}

static void test_array_methods(void) {
    expect_no_leak(
        "private function main() -> void:\n"
        "\tmutable var values: int[] = [3, 1, 2]\n"
        "\tvalues.push(4)\n"
        "\tprint(values.pop().unwrap_or(-1))\n"
        "\tvalues.insert(0, 9)\n"
        "\tprint(values[0])\n"
        "\tprint(values.remove(0).unwrap_or(-1))\n"
        "\tprint(values.remove(99).is_none())\n"
        "\tprint(values.contains(2))\n"
        "\tprint(values.sort()[0])\n"
        "\tprint(values.reverse()[0])\n"
        "\tmutable var empty: int[] = []\n"
        "\tprint(empty.pop().is_none())\n"
        "\tmutable var words: string[] = [\"b\", \"a\", \"c\"]\n"
        "\tprint(words.sort().join(\"-\"))\n"
        "\tmutable var pairs: Pair<int, string>[] = [\n"
        "\t\tPair<int, string> { first: 1, second: \"a\" },\n"
        "\t\tPair<int, string> { first: 0, second: \"b\" },\n"
        "\t\tPair<int, string> { first: 1, second: \"c\" }]\n"
        "\tpairs.sort(anonymous function (a: Pair<int, string>, b: Pair<int, string>)"
        " -> int => a.first - b.first)\n"
        "\tprint(pairs[1].second)\n"
        "\tprint(pairs[2].second)\n"
        "end\n",
        "4\n9\n9\ntrue\ntrue\n1\n3\ntrue\na-b-c\na\nc\n");
    expect_error("private function main() -> void:\n"
                 "\tvar values: int[] = [1]\n"
                 "\tvalues.push(2)\n"
                 "end\n",
                 "immutable");
}

static void test_string_methods_and_parse(void) {
    expect_no_leak(
        "private function main() -> void:\n"
        "\tprint(\"a,b,,c\".split(\",\").count())\n"
        "\tprint(\"\".split(\",\").count())\n"
        "\tprint(\"abc\".split(\"\").count())\n"
        "\tprint(\"\".split(\"\").count())\n"
        "\tprint(\"  hi  \".trim())\n"
        "\tprint(\"hello\".starts_with(\"he\"))\n"
        "\tprint(\"hello\".ends_with(\"lo\"))\n"
        "\tprint(\"hello\".contains(\"ell\"))\n"
        "\tprint(\"hello\".replace(\"l\", \"L\"))\n"
        "\tprint(\"hello\".replace(\"\", \"x\"))\n"
        "\tprint(\"aBc\".upper())\n"
        "\tprint(\"aBc\".lower())\n"
        "\tprint(\"42\".parse_int().unwrap_or(-1))\n"
        "\tprint(\"-7\".parse_int().unwrap_or(0))\n"
        "\tprint(\"4x\".parse_int().is_err())\n"
        "\tprint(\" 4\".parse_int().is_err())\n"
        "\tprint(\"3.5\".parse_float().unwrap_or(0.0))\n"
        "\tprint(\"nan\".parse_float().is_err())\n"
        "end\n",
        "4\n1\n3\n0\nhi\ntrue\ntrue\ntrue\nheLLo\nhello\nABC\nabc\n"
        "42\n-7\ntrue\ntrue\n3.5\ntrue\n");
}

static void test_builtins_alias_const(void) {
    expect_output(
        "private const LIMIT: int = -10\n"
        "private type IntFn = Function(int) -> int\n"
        "private type Scores = int[]\n"
        "private function main() -> void:\n"
        "\tvar f: IntFn = anonymous function (x: int) -> int => x - LIMIT\n"
        "\tvar scores: Scores = [1, 2]\n"
        "\tprint(f(32))\n"
        "\tprint(scores.sum())\n"
        "\tprint(abs(-7))\n"
        "\tprint(abs(-2.5))\n"
        "\tprint(min(3, 9))\n"
        "\tprint(max(3.5, 2.5))\n"
        "\tprint(sqrt(16.0))\n"
        "\tprint(floor(1.9))\n"
        "\tprint(ceil(1.1))\n"
        "\tprint(pow(2.0, 3.0))\n"
        "\tassert(LIMIT < 0)\n"
        "\tassert(true, \"ok\")\n"
        "end\n",
        "42\n3\n7\n2.5\n3\n3.5\n4\n1\n2\n8\n");
    expect_error("private function main() -> void:\n"
                 "\tassert(false, \"boom\")\n"
                 "end\n",
                 "boom");
    expect_error("private function main() -> void:\n"
                 "\tprint(sqrt(-1.0))\n"
                 "end\n",
                 "sqrt of a negative");
    expect_error("private type A = B\n"
                 "private type B = A\n"
                 "private function main() -> void:\n"
                 "\tvar x: A = 1\n"
                 "end\n",
                 "recursive");
    expect_error("private const X: int = 1 + 2\n"
                 "private function main() -> void:\n"
                 "end\n",
                 "literal");
}

static void test_vec_append(void) {
    FreyaArena *arena = freya_arena_new();
    FreyaVec vec;
    const char *text = "freya";
    int values[20];
    int i;
    freya_vec_init(&vec, sizeof(char));
    freya_vec_append(arena, &vec, text, 5);
    freya_vec_append(arena, &vec, "", 0);
    FREYA_VEC_PUSH(arena, &vec, char, '\0');
    TEST_ASSERT_EQUAL_UINT(6, vec.count);
    TEST_ASSERT_EQUAL_STRING("freya", (const char *)vec.items);
    freya_vec_init(&vec, sizeof(int));
    for (i = 0; i < 20; i++) values[i] = i * i;
    freya_vec_append(arena, &vec, values, 3);
    freya_vec_append(arena, &vec, values + 3, 17);
    TEST_ASSERT_EQUAL_UINT(20, vec.count);
    for (i = 0; i < 20; i++) {
        TEST_ASSERT_EQUAL_INT(i * i,
                              *(int *)freya_vec_get(&vec, (size_t)i));
    }
    freya_arena_free(arena);
}


/* The assembly UTF-8 count kernel and the portable fallback must
   agree on every length and alignment, including the 16-byte
   block boundaries. On platforms without a kernel both names are
   the fallback, which still pins the semantics. */
static void test_utf8_count_kernel_differential(void) {
    static const char pattern[] =
        "a\xc3\xa9\xe2\x82\xac\xf0\x9f\x98\x80z\xc3\x9f";
    char buffer[512];
    size_t length;
    size_t offset;
    size_t i;
    for (i = 0; i < sizeof buffer; i++) {
        buffer[i] = pattern[i % (sizeof pattern - 1)];
    }
    for (offset = 0; offset < 8; offset++) {
        for (length = 0; length < 300; length++) {
            size_t expected = freya_utf8_count_fallback(
                buffer + offset, length);
            size_t actual =
                freya_utf8_count(buffer + offset, length);
            TEST_ASSERT_EQUAL_UINT(expected, actual);
        }
    }
    TEST_ASSERT_EQUAL_UINT(0, freya_utf8_count("", 0));
    TEST_ASSERT_EQUAL_UINT(6, freya_utf8_count(pattern,
                                               sizeof pattern - 1));
}

/* The is_ascii kernel and fallback must agree at every
   length, alignment, and high-byte position, including the
   16/64-byte block boundaries. */
static void test_utf8_is_ascii_kernel_differential(void) {
    char buffer[512];
    size_t length;
    size_t offset;
    size_t i;
    for (i = 0; i < sizeof buffer; i++) {
        buffer[i] = (char)('a' + (i % 26));
    }
    for (offset = 0; offset < 8; offset++) {
        for (length = 0; length < 300; length++) {
            TEST_ASSERT_EQUAL_INT(
                freya_utf8_is_ascii_fallback(buffer + offset,
                                             length),
                freya_utf8_is_ascii(buffer + offset, length));
        }
    }
    for (i = 0; i < 300; i++) {
        buffer[i] = (char)(unsigned char)0xC3;
        TEST_ASSERT_EQUAL_INT(
            freya_utf8_is_ascii_fallback(buffer, 300),
            freya_utf8_is_ascii(buffer, 300));
        TEST_ASSERT_EQUAL_INT(0, freya_utf8_is_ascii(buffer, 300));
        buffer[i] = 'a';
    }
    TEST_ASSERT_EQUAL_INT(1, freya_utf8_is_ascii("", 0));
    TEST_ASSERT_EQUAL_INT(1, freya_utf8_is_ascii(buffer, 300));
}

/* The offset kernel and fallback must agree at every index,
   including past the codepoint count, across block boundaries
   and alignments. */
static void test_utf8_offset_kernel_differential(void) {
    static const char pattern[] =
        "a\xc3\xa9\xe2\x82\xac\xf0\x9f\x98\x80z\xc3\x9f";
    char buffer[512];
    size_t length;
    size_t offset;
    size_t index;
    size_t i;
    for (i = 0; i < sizeof buffer; i++) {
        buffer[i] = pattern[i % (sizeof pattern - 1)];
    }
    for (offset = 0; offset < 8; offset++) {
        for (length = 0; length < 200; length += 7) {
            size_t count = freya_utf8_count_fallback(buffer + offset,
                                                     length);
            for (index = 0; index <= count + 2; index++) {
                TEST_ASSERT_EQUAL_UINT(
                    freya_utf8_offset_fallback(buffer + offset, length,
                                               index),
                    freya_utf8_offset(buffer + offset, length, index));
            }
        }
    }
    TEST_ASSERT_EQUAL_UINT(0, freya_utf8_offset("", 0, 0));
    TEST_ASSERT_EQUAL_UINT((size_t)-1, freya_utf8_offset("", 0, 1));
}

/* The case kernel and fallback must agree on the all-ASCII
   answer and, when ASCII, on every output byte, for both
   directions and across block boundaries. */
static void test_ascii_case_kernel_differential(void) {
    static const char pattern[] = "aBcZz09!~`@[{";
    char buffer[512];
    char expected[512];
    char actual[512];
    size_t length;
    size_t offset;
    size_t i;
    int upper;
    for (i = 0; i < sizeof buffer; i++) {
        buffer[i] = pattern[i % (sizeof pattern - 1)];
    }
    for (offset = 0; offset < 8; offset++) {
        for (length = 0; length < 300; length++) {
            for (upper = 0; upper <= 1; upper++) {
                int expected_ok = freya_ascii_case_fallback(
                    buffer + offset, expected, length, upper);
                int actual_ok = freya_ascii_case(buffer + offset,
                                                 actual, length, upper);
                TEST_ASSERT_EQUAL_INT(expected_ok, actual_ok);
                if (length > 0) {
                    TEST_ASSERT_EQUAL_MEMORY(expected, actual, length);
                }
            }
        }
    }
    /* A non-ASCII byte anywhere makes the answer 0. */
    for (length = 0; length < 130; length++) {
        size_t at;
        for (at = 0; at < length; at++) {
            buffer[at] = 'a';
        }
        if (length > 0) {
            buffer[length - 1] = (char)-61; /* 0xC3 */
        }
        TEST_ASSERT_EQUAL_INT(
            length == 0,
            freya_ascii_case(buffer, actual, length, 1));
        TEST_ASSERT_EQUAL_INT(
            length == 0,
            freya_ascii_case_fallback(buffer, expected, length, 1));
    }
}

/* The pair kernel and fallback must agree on the first match
   position for every gap and start, including no match. */
static void test_find_pair_kernel_differential(void) {
    static const char pattern[] = "aaab\"name\":aab";
    char buffer[512];
    size_t length;
    size_t from;
    size_t gap;
    size_t i;
    static const unsigned pairs[] = {
        'a' | ('b' << 8), '"' | ('e' << 8), 'z' | ('z' << 8),
        'a' | ('a' << 8), ':' | ('a' << 8),
    };
    size_t pair_index;
    for (i = 0; i < sizeof buffer; i++) {
        buffer[i] = pattern[i % (sizeof pattern - 1)];
    }
    for (pair_index = 0; pair_index < sizeof pairs / sizeof pairs[0];
         pair_index++) {
        for (length = 0; length < 200; length += 3) {
            for (gap = 1; gap <= 9; gap++) {
                for (from = 0; from < 40; from += 5) {
                    TEST_ASSERT_EQUAL_UINT(
                        freya_find_pair_fallback(buffer, length,
                                                 pairs[pair_index],
                                                 from, gap),
                        freya_find_pair(buffer, length,
                                        pairs[pair_index], from, gap));
                }
            }
        }
    }
}


static void test_arena_interner(void) {
    FreyaArena *arena = freya_arena_new();
    const char *first = freya_arena_intern(arena, "total_value", 11);
    const char *again = freya_arena_intern(arena, "total_value", 11);
    const char *other = freya_arena_intern(arena, "other_value", 11);
    const char *empty = freya_arena_intern(arena, "", 0);
    const char *with_nul =
        freya_arena_intern(arena, "a\0b", 3);
    const char *with_nul_again =
        freya_arena_intern(arena, "a\0b", 3);
    FreyaInternStats stats;
    int i;
    /* Equal byte strings are one pointer; distinct strings,
       including embedded-NUL variants, are not. */
    TEST_ASSERT_EQUAL_PTR(first, again);
    TEST_ASSERT_NOT_EQUAL(first, other);
    TEST_ASSERT_EQUAL_STRING("", empty);
    TEST_ASSERT_EQUAL_PTR(with_nul, with_nul_again);
    TEST_ASSERT_EQUAL_MEMORY("a\0b", with_nul, 4);
    /* Growth keeps every canonical pointer stable. */
    for (i = 0; i < 5000; i++) {
        char name[32];
        int length = snprintf(name, sizeof name, "name_%d", i);
        TEST_ASSERT_EQUAL_PTR(
            freya_arena_intern(arena, name, (size_t)length),
            freya_arena_intern(arena, name, (size_t)length));
    }
    TEST_ASSERT_EQUAL_PTR(first,
                          freya_arena_intern(arena, "total_value", 11));
    stats = freya_arena_intern_stats(arena);
    TEST_ASSERT_EQUAL_UINT(4 + 5000, stats.unique);
    TEST_ASSERT_TRUE(stats.requests > stats.unique);
    TEST_ASSERT_TRUE(stats.bytes_saved > 0);
    freya_arena_free(arena);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_vec_append);
    RUN_TEST(test_arena_interner);
    RUN_TEST(test_utf8_count_kernel_differential);
    RUN_TEST(test_utf8_is_ascii_kernel_differential);
    RUN_TEST(test_utf8_offset_kernel_differential);
    RUN_TEST(test_ascii_case_kernel_differential);
    RUN_TEST(test_find_pair_kernel_differential);
    RUN_TEST(test_adapter_chains);
    RUN_TEST(test_adapter_laziness_and_infinite);
    RUN_TEST(test_option_result_methods);
    RUN_TEST(test_array_methods);
    RUN_TEST(test_string_methods_and_parse);
    RUN_TEST(test_builtins_alias_const);
    return UNITY_END();
}
