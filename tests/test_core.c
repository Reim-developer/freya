#include "core/bytes.h"
#include "core/util.h"
#include "core/utf8.h"
#include "freya/value.h"
#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void expect_no_leak(const char *source, const char *expected) {
    size_t baseline = freya_runtime_live_objects();
    expect_output(source, expected);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline, freya_runtime_live_objects(),
                                   "heap objects leaked");
}

static const char *NATURALS =
    "private structure Naturals:\n"
    "\tpublic field current: integer\n"
    "end\n"
    "implement Iterator<integer> for Naturals:\n"
    "\tpublic function next(mutable variable self: Naturals) returns Option<integer>:\n"
    "\t\tvariable value: integer = self.current\n"
    "\t\tself.current += 1\n"
    "\t\treturn Some(value)\n"
    "\tend\n"
    "end\n";

static void test_adapter_chains(void) {
    expect_no_leak(
        "private function main() returns void:\n"
        "\tvariable values: integer[] = [1, 2, 3, 4, 5, 6]\n"
        "\tprint(values.map(anonymous function (x: integer) returns integer => x * x)\n"
        "\t\t.filter(anonymous function (x: integer) returns boolean => x % 2 == 0)\n"
        "\t\t.take(2).sum())\n"
        "\tprint(values.skip(4).collect()[0])\n"
        "\tprint((0..100).take(3).count())\n"
        "\tprint(\"abc\".map(anonymous function (c: character) returns string => \"\" + c + c).collect()[1])\n"
        "\tvariable pairs: Pair<integer, string>[] =\n"
        "\t\t[\"a\", \"b\"].enumerate().collect()\n"
        "\tprint(pairs[1].first)\n"
        "\tprint(pairs[1].second)\n"
        "\tvariable zipped: Pair<integer, string>[] = [1, 2, 3].zip([\"x\"]).collect()\n"
        "\tprint(len(zipped))\n"
        "\tprint([1, 2, 3].fold(10, anonymous function (acc: integer, x: integer) returns integer => acc + x))\n"
        "\tprint([1, 2, 3].find(anonymous function (x: integer) returns boolean => x > 1).value_or(-1))\n"
        "\tprint([1, 2, 3].any(anonymous function (x: integer) returns boolean => x == 3))\n"
        "\tprint([1, 2, 3].all(anonymous function (x: integer) returns boolean => x > 0))\n"
        "\tmutable variable seen: integer = 0\n"
        "\t[1, 2, 3].for_each(anonymous function [capture seen] (x: integer) returns void:\n"
        "\t\tseen += x\n"
        "\tend)\n"
        "\tprint(seen)\n"
        "\tfor pair: Pair<integer, integer> in [10, 20].enumerate():\n"
        "\t\tprint(pair.first + pair.second)\n"
        "\tend\n"
        "end\n",
        "20\n5\n3\nbb\n1\nb\n1\n16\n2\ntrue\ntrue\n6\n10\n21\n");
}

static void test_adapter_laziness_and_infinite(void) {
    char source[4096];
    snprintf(source, sizeof source,
             "%s"
             "private function main() returns void:\n"
             "\tmutable variable calls: integer = 0\n"
             "\tvariable mapped: Iterator<integer> = [1, 2, 3].map(\n"
             "\t\tanonymous function [capture calls] (x: integer) returns integer:\n"
             "\t\t\tcalls += 1\n"
             "\t\t\treturn x * 2\n"
             "\t\tend)\n"
             "\tprint(calls)\n"
             "\tprint(mapped.take(2).sum())\n"
             "\tprint(calls)\n"
             "\tmutable variable naturals: Naturals = new Naturals(current: 10)\n"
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
        "private function main() returns void:\n"
        "\tprint(Some(2).map(anonymous function (x: integer) returns integer => x * 5).value_or(0))\n"
        "\tvariable none: Option<integer> = None\n"
        "\tprint(none.is_none())\n"
        "\tprint(none.value_or(7))\n"
        "\tprint(Some(3).and_then(\n"
        "\t\tanonymous function (x: integer) returns Option<integer> => Some(x + 1)).value_or(-1))\n"
        "\tvariable success: Result<integer, string> = Success(4)\n"
        "\tprint(success.is_success())\n"
        "\tprint(success.map(anonymous function (x: integer) returns integer => x + 1).value_or(0))\n"
        "\tvariable failure: Result<integer, string> = Failure(\"bad\")\n"
        "\tprint(failure.is_failure())\n"
        "\tprint(failure.value_or(-1))\n"
        "\tprint(match failure { case Success(v) => v, case Failure(message) => len(message) })\n"
        "end\n",
        "10\ntrue\n7\n4\ntrue\n5\ntrue\n-1\n3\n");
    expect_error("private function main() returns void:\n"
                 "\tvariable none: Option<integer> = None\n"
                 "\tprint(none.expect(\"missing value\"))\n"
                 "end\n",
                 "has no method 'expect'");
}

static void test_array_methods(void) {
    expect_no_leak(
        "private function main() returns void:\n"
        "\tmutable variable values: integer[] = [3, 1, 2]\n"
        "\tvalues.push(4)\n"
        "\tprint(values.pop().value_or(-1))\n"
        "\tvalues.insert(0, 9)\n"
        "\tprint(values[0])\n"
        "\tprint(values.remove(0).value_or(-1))\n"
        "\tprint(values.remove(99).is_none())\n"
        "\tprint(values.contains(2))\n"
        "\tprint(values.sort()[0])\n"
        "\tprint(values.reverse()[0])\n"
        "\tmutable variable empty: integer[] = []\n"
        "\tprint(empty.pop().is_none())\n"
        "\tmutable variable words: string[] = [\"b\", \"a\", \"c\"]\n"
        "\tprint(words.sort().join(\"-\"))\n"
        "\tmutable variable pairs: Pair<integer, string>[] = [\n"
        "\t\tnew Pair<integer, string>(first: 1, second: \"a\"),\n"
        "\t\tnew Pair<integer, string>(first: 0, second: \"b\"),\n"
        "\t\tnew Pair<integer, string>(first: 1, second: \"c\")]\n"
        "\tpairs.sort(anonymous function (a: Pair<integer, string>, b: Pair<integer, string>)"
        " returns integer => a.first - b.first)\n"
        "\tprint(pairs[1].second)\n"
        "\tprint(pairs[2].second)\n"
        "end\n",
        "4\n9\n9\ntrue\ntrue\n1\n3\ntrue\na-b-c\na\nc\n");
    expect_error("private function main() returns void:\n"
                 "\tvariable values: integer[] = [1]\n"
                 "\tvalues.push(2)\n"
                 "end\n",
                 "immutable");
}

static void test_string_methods_and_parse(void) {
    expect_no_leak(
        "private function main() returns void:\n"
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
        "\tprint(\"42\".parse_integer().value_or(-1))\n"
        "\tprint(\"-7\".parse_integer().value_or(0))\n"
        "\tprint(\"4x\".parse_integer().is_failure())\n"
        "\tprint(\" 4\".parse_integer().is_failure())\n"
        "\tprint(\"3.5\".parse_float().value_or(0.0))\n"
        "\tprint(\"nan\".parse_float().is_failure())\n"
        "end\n",
        "4\n1\n3\n0\nhi\ntrue\ntrue\ntrue\nheLLo\nhello\nABC\nabc\n"
        "42\n-7\ntrue\ntrue\n3.5\ntrue\n");
}

static void test_builtins_alias_const(void) {
    expect_output(
        "private constant LIMIT: integer = -10\n"
        "private type IntegerFunction = Function(integer) returns integer\n"
        "private type Scores = integer[]\n"
        "private function main() returns void:\n"
        "\tvariable f: IntegerFunction = anonymous function (x: integer) returns integer => x - LIMIT\n"
        "\tvariable scores: Scores = [1, 2]\n"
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
    expect_error("private function main() returns void:\n"
                 "\tassert(false, \"boom\")\n"
                 "end\n",
                 "boom");
    expect_error("private function main() returns void:\n"
                 "\tprint(sqrt(-1.0))\n"
                 "end\n",
                 "sqrt of a negative");
    expect_error("private type A = B\n"
                 "private type B = A\n"
                 "private function main() returns void:\n"
                 "\tvariable x: A = 1\n"
                 "end\n",
                 "recursive");
    expect_error("private constant X: integer = 1 + 2\n"
                 "private function main() returns void:\n"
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

static void expect_edit_distance(const char *a, const char *b,
                                 size_t limit, size_t expected) {
    TEST_ASSERT_EQUAL_UINT(
        expected,
        freya_edit_distance_below(a, strlen(a), b, limit));
}

static void test_edit_distance_below(void) {
    char left[129];
    char right[129];
    size_t limit;
    int mask_a;
    int mask_b;
    int length_a;
    int length_b;
    int i;

    /* Exact distances below the limit, including the empty
       strings and a transposition (Levenshtein, not Damerau:
       swapping neighbours costs two edits). */
    expect_edit_distance("", "", 1, 0);
    expect_edit_distance("", "abc", 4, 3);
    expect_edit_distance("abc", "", 4, 3);
    expect_edit_distance("same", "same", 1, 0);
    expect_edit_distance("kitten", "sitting", 10, 3);
    expect_edit_distance("flaw", "lawn", 10, 2);
    expect_edit_distance("gumbo", "gambol", 10, 2);
    expect_edit_distance("saturday", "sunday", 10, 3);
    expect_edit_distance("ab", "ba", 10, 2);
    expect_edit_distance("prefixXYZsuffix", "prefixABCsuffix",
                         10, 3);
    expect_edit_distance("check", "chek", 3, 1);
    expect_edit_distance("count", "cuont", 3, 2);

    /* The bound itself: a distance equal to the limit and a
       distance past it both return the limit, so callers can
       only learn "not below the limit"; one more of limit
       makes the same distance exact again. Limit 0 is the
       documented degenerate case. */
    expect_edit_distance("abc", "xyz", 4, 3);
    expect_edit_distance("abc", "xyz", 3, 3);
    expect_edit_distance("abcd", "wxyz", 3, 3);
    expect_edit_distance("abcd", "wxyz", 4, 4);
    expect_edit_distance("abcd", "wxyz", 5, 4);
    expect_edit_distance("abc", "abd", 1, 1);
    expect_edit_distance("abc", "abc", 0, 1);
    expect_edit_distance("", "a", 0, 1);

    /* Bytes, not codepoints: the two UTF-8 bytes of e-acute
       each cost an edit against a plain e, and an embedded
       NUL inside a_length is an ordinary differing byte.
       a_length, not the terminator, bounds the left side. */
    expect_edit_distance("\xc3\xa9", "e", 10, 2);
    expect_edit_distance("", "\xc3\xa9", 10, 2);
    expect_edit_distance("caf\xc3\xa9", "cafe", 10, 2);
    expect_edit_distance("\xc3\xa9", "\xc3\xa9", 1, 0);
    TEST_ASSERT_EQUAL_UINT(
        1, freya_edit_distance_below("a\0b", 3, "acb", 10));
    TEST_ASSERT_EQUAL_UINT(
        1, freya_edit_distance_below("abcXYZ", 3, "abd", 10));

    /* Long names: 127 bytes still measure exactly, 128 bytes
       on either side return the limit however close the
       names are, and a limit far past any real distance
       stays exact instead of overflowing the band. */
    memset(left, 'a', 127);
    left[127] = '\0';
    memset(right, 'a', 127);
    right[126] = 'b';
    right[127] = '\0';
    expect_edit_distance(left, right, 2, 1);
    memset(left, 'a', 128);
    left[128] = '\0';
    expect_edit_distance(left, right, 2, 2);
    expect_edit_distance(right, left, 2, 2);
    expect_edit_distance(left, left, 1000, 1000);
    memset(left, 'a', 100);
    left[100] = '\0';
    memset(right, 'b', 100);
    right[100] = '\0';
    expect_edit_distance(left, right, 101, 100);
    expect_edit_distance(left, right, 100, 100);
    expect_edit_distance(left, right, 99, 99);
    expect_edit_distance("kitten", "sitting", 1000, 3);
    TEST_ASSERT_EQUAL_UINT(
        3, freya_edit_distance_below("kitten", 6, "sitting",
                                     (size_t)-1));

    /* Every pair over a two-letter alphabet up to length 6:
       the bounded form is the exact distance capped at the
       limit, and the exact distance is symmetric. This pins
       the diagonal band and the prefix/suffix stripping
       against the wide-limit form on all small shapes. */
    for (length_a = 0; length_a <= 6; length_a++) {
        for (mask_a = 0; mask_a < (1 << length_a); mask_a++) {
            for (i = 0; i < length_a; i++) {
                left[i] = (mask_a >> i) & 1 ? 'b' : 'a';
            }
            left[length_a] = '\0';
            for (length_b = 0; length_b <= 6; length_b++) {
                for (mask_b = 0; mask_b < (1 << length_b);
                     mask_b++) {
                    size_t exact;
                    for (i = 0; i < length_b; i++) {
                        right[i] =
                            (mask_b >> i) & 1 ? 'b' : 'a';
                    }
                    right[length_b] = '\0';
                    exact = freya_edit_distance_below(
                        left, (size_t)length_a, right, 10);
                    TEST_ASSERT_EQUAL_UINT(
                        exact, freya_edit_distance_below(
                                   right, (size_t)length_b, left,
                                   10));
                    for (limit = 1; limit <= 4; limit++) {
                        TEST_ASSERT_EQUAL_UINT(
                            exact < limit ? exact : limit,
                            freya_edit_distance_below(
                                left, (size_t)length_a, right,
                                limit));
                    }
                }
            }
        }
    }
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_vec_append);
    RUN_TEST(test_arena_interner);
    RUN_TEST(test_edit_distance_below);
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
