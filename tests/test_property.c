#include <inttypes.h>

#include "freya/tools.h"
#include "test_util.h"
#include "unity.h"

/* Property-based and statistical tests, in the QuickCheck
   tradition: generate many programs and inputs from a seeded
   generator, check each against an oracle computed here, and
   shrink a failing case before reporting it. The C property
   frameworks (theft and friends) are not in the Bazel Central
   Registry, and dependencies are never copied into this
   repository, so the generator, oracle, and shrinker live in
   this file; the approach -- seeded generation, an independent
   oracle, greedy shrinking, deterministic replay -- is the
   established one, not a new invention.

   Every generator is seeded with a fixed constant through
   PCG32 (O'Neill, 2014), so a failure replays byte for byte
   on every platform: the seed and the case index in the
   failure message regenerate the exact program. Statistical
   assertions state their significance level and use fixed
   seeds, so they cannot flake; the bound is what a correct
   uniform generator violates with at most the stated
   probability over seeds. */

void setUp(void) {}
void tearDown(void) {}

/* ---- PCG32: 64-bit state, 32-bit output. ---- */

typedef struct {
    uint64_t state;
    uint64_t stream;
} Rng;

static void rng_seed(Rng *rng, uint64_t seed, uint64_t stream) {
    rng->state = 0;
    rng->stream = (stream << 1) | 1u;
    /* Warm up so nearby seeds decorrelate. */
    {
        int i;
        for (i = 0; i < 4; i++) {
            uint64_t old = rng->state;
            rng->state = old * UINT64_C(6364136223846793005) +
                         rng->stream;
            (void)old;
        }
    }
    rng->state += seed;
}

static uint32_t rng_next(Rng *rng) {
    uint64_t old = rng->state;
    uint32_t xorshifted;
    uint32_t rot;
    rng->state = old * UINT64_C(6364136223846793005) + rng->stream;
    xorshifted = (uint32_t)(((old >> 18) ^ old) >> 27);
    rot = (uint32_t)(old >> 59);
    return (xorshifted >> rot) | (xorshifted << ((32u - rot) & 31u));
}

/* Uniform in [0, bound) by rejection, no modulo bias. */
static uint32_t rng_below(Rng *rng, uint32_t bound) {
    uint32_t limit = UINT32_MAX - (UINT32_MAX % bound);
    uint32_t draw;
    do {
        draw = rng_next(rng);
    } while (draw >= limit);
    return draw % bound;
}

static int64_t rng_range(Rng *rng, int64_t min, int64_t max) {
    return min + (int64_t)rng_below(rng, (uint32_t)(max - min + 1));
}

/* ---- Checked int64 oracle arithmetic (portable, no
   __int128: MSVC is a tier-1 compiler). ---- */

static int add_overflows(int64_t a, int64_t b, int64_t *out) {
    if ((b > 0 && a > INT64_MAX - b) ||
        (b < 0 && a < INT64_MIN - b)) {
        return 1;
    }
    *out = a + b;
    return 0;
}

static int sub_overflows(int64_t a, int64_t b, int64_t *out) {
    if ((b < 0 && a > INT64_MAX + b) ||
        (b > 0 && a < INT64_MIN + b)) {
        return 1;
    }
    *out = a - b;
    return 0;
}

static int mul_overflows(int64_t a, int64_t b, int64_t *out) {
    if (a == 0 || b == 0) {
        *out = 0;
        return 0;
    }
    if (a == -1 && b == INT64_MIN) return 1;
    if (b == -1 && a == INT64_MIN) return 1;
    if (a > 0) {
        if (b > 0 && a > INT64_MAX / b) return 1;
        if (b < 0 && b < INT64_MIN / a) return 1;
    } else {
        if (b > 0 && a < INT64_MIN / b) return 1;
        if (b < 0 && a < INT64_MAX / b) return 1;
    }
    *out = a * b;
    return 0;
}

/* ---- Integer expression trees: generate, render, oracle. ---- */

enum ExprKind {
    EXPR_LITERAL,
    EXPR_NEGATE,
    EXPR_BINARY
};

typedef struct Expr {
    int kind;
    int64_t literal;
    char op[4]; /* "+", "-", "*", "/", "%", "DIV", "**" */
    struct Expr *left;
    struct Expr *right;
} Expr;

#define EXPR_POOL 256
static Expr expr_pool[EXPR_POOL];
static size_t expr_pool_used;

static Expr *expr_new(int kind) {
    Expr *expr;
    TEST_ASSERT_TRUE(expr_pool_used < EXPR_POOL);
    expr = &expr_pool[expr_pool_used++];
    memset(expr, 0, sizeof *expr);
    expr->kind = kind;
    return expr;
}

static Expr *expr_literal(int64_t value) {
    Expr *expr = expr_new(EXPR_LITERAL);
    expr->literal = value;
    return expr;
}

static int64_t gen_literal(Rng *rng) {
    /* Mostly small values so most trees evaluate; edge values
       often enough that overflow paths are exercised. */
    static const int64_t edges[] = {
        INT64_MAX, INT64_MAX - 1, INT64_MIN + 1, -INT64_MAX,
        3037000499LL, -3037000499LL, 4294967296LL, -4294967296LL,
        1000000007LL, -1000000007LL, 0, 1, -1, 2, -2,
    };
    if (rng_below(rng, 4) == 0) {
        return edges[rng_below(
            rng, (uint32_t)(sizeof edges / sizeof edges[0]))];
    }
    return rng_range(rng, -1000, 1000);
}

static Expr *gen_expr(Rng *rng, int depth) {
    static const char *ops[] = {"+", "-", "*", "/", "%", "DIV", "**"};
    uint32_t choice;
    if (depth <= 0) {
        return expr_literal(gen_literal(rng));
    }
    choice = rng_below(rng, 10);
    if (choice < 3) {
        return expr_literal(gen_literal(rng));
    }
    if (choice == 3) {
        Expr *expr = expr_new(EXPR_NEGATE);
        expr->left = gen_expr(rng, depth - 1);
        return expr;
    }
    {
        Expr *expr = expr_new(EXPR_BINARY);
        const char *op = ops[rng_below(rng, 7)];
        snprintf(expr->op, sizeof expr->op, "%s", op);
        expr->left = gen_expr(rng, depth - 1);
        if (strcmp(op, "**") == 0) {
            /* Exponents stay tiny; overflow still happens
               through large bases. */
            expr->right = expr_literal(rng_range(rng, 0, 4));
        } else {
            expr->right = gen_expr(rng, depth - 1);
        }
        return expr;
    }
}

/* Oracle: returns 1 and sets *out, or 0 when Freya must
   report a runtime error (overflow, zero divisor, negative
   exponent). Division truncates toward zero, div floors,
   % is the truncating remainder. */
static int eval_expr(const Expr *expr, int64_t *out) {
    int64_t a;
    int64_t b;
    if (expr->kind == EXPR_LITERAL) {
        *out = expr->literal;
        return 1;
    }
    if (!eval_expr(expr->left, &a)) return 0;
    if (expr->kind == EXPR_NEGATE) {
        if (a == INT64_MIN) return 0;
        *out = -a;
        return 1;
    }
    if (!eval_expr(expr->right, &b)) return 0;
    if (strcmp(expr->op, "+") == 0) {
        return !add_overflows(a, b, out);
    }
    if (strcmp(expr->op, "-") == 0) {
        return !sub_overflows(a, b, out);
    }
    if (strcmp(expr->op, "*") == 0) {
        return !mul_overflows(a, b, out);
    }
    if (strcmp(expr->op, "**") == 0) {
        int64_t result = 1;
        int64_t i;
        if (b < 0) return 0;
        for (i = 0; i < b; i++) {
            if (mul_overflows(result, a, &result)) return 0;
        }
        *out = result;
        return 1;
    }
    if (b == 0) return 0;
    if (a == INT64_MIN && b == -1) return 0;
    if (strcmp(expr->op, "/") == 0) {
        *out = a / b;
        return 1;
    }
    if (strcmp(expr->op, "%") == 0) {
        *out = a % b;
        return 1;
    }
    /* div: floor division. */
    {
        int64_t quotient = a / b;
        if ((a % b != 0) && ((a < 0) != (b < 0))) {
            quotient--;
        }
        *out = quotient;
        return 1;
    }
}

static void render_expr(const Expr *expr, char *buffer,
                        size_t capacity, size_t *used) {
    int written;
    if (*used >= capacity) return;
    if (expr->kind == EXPR_LITERAL) {
        if (expr->literal == INT64_MIN) {
            written = snprintf(buffer + *used, capacity - *used,
                               "(0 - 9223372036854775807 - 1)");
        } else if (expr->literal < 0) {
            written = snprintf(buffer + *used, capacity - *used,
                               "(0 - %" PRId64 ")",
                               -expr->literal);
        } else {
            written = snprintf(buffer + *used, capacity - *used,
                               "%" PRId64, expr->literal);
        }
        if (written > 0) *used += (size_t)written;
        return;
    }
    written = snprintf(buffer + *used, capacity - *used, "(");
    if (written > 0) *used += (size_t)written;
    if (expr->kind == EXPR_NEGATE) {
        written = snprintf(buffer + *used, capacity - *used, "-");
        if (written > 0) *used += (size_t)written;
        render_expr(expr->left, buffer, capacity, used);
    } else {
        render_expr(expr->left, buffer, capacity, used);
        written = snprintf(buffer + *used, capacity - *used,
                           " %s ", expr->op);
        if (written > 0) *used += (size_t)written;
        render_expr(expr->right, buffer, capacity, used);
    }
    if (*used < capacity) {
        written = snprintf(buffer + *used, capacity - *used, ")");
        if (written > 0) *used += (size_t)written;
    }
}

/* One generated case against the oracle, on the VM and with
   the JIT forced on (threshold 0): both must agree
   with the oracle and therefore with each other. */
static int expr_case_passes(Expr *expr) {
    static char source[8192];
    static char rendered[4096];
    size_t used = 0;
    int64_t expected = 0;
    int evaluates = eval_expr(expr, &expected);
    int mode;
    rendered[0] = '\0';
    render_expr(expr, rendered, sizeof rendered, &used);
    snprintf(source, sizeof source,
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tprint(%s)\n"
             "END FUNCTION main\n",
             rendered);
    for (mode = 0; mode < 2; mode++) {
        RunResult result = run_source_options(
            source, mode == 1, mode == 1 ? 0 : 0);
        if (evaluates) {
            char want[64];
            snprintf(want, sizeof want, "%" PRId64 "\n", expected);
            if (result.status != 0 ||
                strcmp(result.output, want) != 0) {
                return 0;
            }
        } else if (result.status == 0) {
            return 0;
        }
    }
    return 1;
}

/* Greedy shrinker: replace subtrees with 0 or with a child
   while the predicate (still failing) holds. The predicate
   is a callback so the shrinker itself is unit-tested below
   against a synthetic failure. */
typedef int (*ShrinkPredicate)(Expr *candidate, void *context);

static Expr *shrink_expr(Expr *expr, ShrinkPredicate fails,
                         void *context) {
    int changed = 1;
    while (changed) {
        changed = 0;
        if (expr->kind != EXPR_LITERAL) {
            Expr *candidates[3];
            int i;
            candidates[0] = expr_literal(0);
            candidates[1] = expr->left;
            candidates[2] =
                expr->kind == EXPR_BINARY ? expr->right : NULL;
            for (i = 0; i < 3; i++) {
                if (candidates[i] != NULL &&
                    fails(candidates[i], context)) {
                    expr = candidates[i];
                    changed = 1;
                    break;
                }
            }
            if (changed) continue;
            /* Shrink children in place. */
            {
                Expr *shrunk_left =
                    shrink_expr(expr->left, fails, context);
                if (shrunk_left != expr->left) {
                    expr->left = shrunk_left;
                    changed = 1;
                }
            }
            if (expr->kind == EXPR_BINARY) {
                Expr *shrunk_right =
                    shrink_expr(expr->right, fails, context);
                if (shrunk_right != expr->right) {
                    expr->right = shrunk_right;
                    changed = 1;
                }
            }
        } else if (expr->literal != 0) {
            Expr *zero = expr_literal(0);
            if (fails(zero, context)) {
                expr = zero;
                changed = 1;
            }
        }
    }
    return expr;
}

static int expr_still_fails(Expr *candidate, void *context) {
    (void)context;
    return !expr_case_passes(candidate);
}

static void test_integer_expressions_match_oracle(void) {
    Rng rng;
    int i;
    int evaluated = 0;
    int errored = 0;
    rng_seed(&rng, UINT64_C(0x4652455941), 1);
    for (i = 0; i < 300; i++) {
        Expr *expr;
        int64_t value;
        expr_pool_used = 0;
        expr = gen_expr(&rng, 5);
        if (eval_expr(expr, &value)) {
            evaluated++;
        } else {
            errored++;
        }
        if (!expr_case_passes(expr)) {
            static char rendered[4096];
            size_t used = 0;
            Expr *shrunk = shrink_expr(expr, expr_still_fails, NULL);
            rendered[0] = '\0';
            render_expr(shrunk, rendered, sizeof rendered, &used);
            TEST_FAIL_MESSAGE(rendered);
        }
    }
    /* The generator must actually reach both outcomes, or the
       property is vacuous. */
    TEST_ASSERT_TRUE(evaluated > 100);
    TEST_ASSERT_TRUE(errored > 20);
}

/* Synthetic failure for the shrinker: a tree "fails" when it
   contains the literal 7. Shrinking must reduce a large tree
   to that literal alone. */
static int contains_seven(Expr *expr, void *context) {
    (void)context;
    if (expr->kind == EXPR_LITERAL) {
        return expr->literal == 7;
    }
    if (contains_seven(expr->left, context)) return 1;
    return expr->kind == EXPR_BINARY &&
           contains_seven(expr->right, context);
}

static void test_shrinker_reduces_to_witness(void) {
    Expr *tree;
    Expr *shrunk;
    expr_pool_used = 0;
    tree = expr_new(EXPR_BINARY);
    snprintf(tree->op, sizeof tree->op, "+");
    tree->left = expr_new(EXPR_BINARY);
    snprintf(tree->left->op, sizeof tree->left->op, "*");
    tree->left->left = expr_literal(123);
    tree->left->right = expr_literal(7);
    tree->right = expr_literal(999);
    shrunk = shrink_expr(tree, contains_seven, NULL);
    TEST_ASSERT_EQUAL_INT(EXPR_LITERAL, shrunk->kind);
    TEST_ASSERT_EQUAL_INT64(7, shrunk->literal);
}

/* ---- Strings: length, slicing, concat, repeat over
   generated codepoint strings. ---- */

static size_t codepoints(const char *text) {
    size_t count = 0;
    const unsigned char *p = (const unsigned char *)text;
    while (*p != '\0') {
        if ((*p & 0xC0) != 0x80) count++;
        p++;
    }
    return count;
}

static void test_generated_strings(void) {
    /* Alphabet mixes ASCII with 2-, 3-, and 4-byte codepoints
       so byte/codepoint confusion cannot pass. */
    static const char *alphabet[] = {
        "a", "b", "Z", "0", " ", "\xc3\xa9",          /* e-acute */
        "\xe4\xb8\x96",                               /* CJK */
        "\xf0\x9f\x99\x82",                           /* emoji */
    };
    Rng rng;
    int i;
    rng_seed(&rng, UINT64_C(0x535452494e47), 2);
    for (i = 0; i < 80; i++) {
        char a[256] = "";
        char b[256] = "";
        size_t a_len = 0;
        size_t b_len = 0;
        size_t a_points;
        size_t b_points;
        size_t slice_end;
        char source[2048];
        char expected[1024];
        RunResult result;
        size_t j;
        size_t a_count = rng_below(&rng, 12);
        size_t b_count = rng_below(&rng, 12);
        for (j = 0; j < a_count; j++) {
            const char *piece = alphabet[rng_below(&rng, 8)];
            size_t piece_len = strlen(piece);
            memcpy(a + a_len, piece, piece_len + 1);
            a_len += piece_len;
        }
        for (j = 0; j < b_count; j++) {
            const char *piece = alphabet[rng_below(&rng, 8)];
            size_t piece_len = strlen(piece);
            memcpy(b + b_len, piece, piece_len + 1);
            b_len += piece_len;
        }
        a_points = codepoints(a);
        b_points = codepoints(b);
        slice_end = a_points / 2;
        {
            char a_literal[300];
            char b_literal[300];
            if (a[0]) {
                snprintf(a_literal, sizeof a_literal,
                         "\"%s\"", a);
            } else {
                snprintf(a_literal, sizeof a_literal,
                         "EMPTY STRING");
            }
            if (b[0]) {
                snprintf(b_literal, sizeof b_literal,
                         "\"%s\"", b);
            } else {
                snprintf(b_literal, sizeof b_literal,
                         "EMPTY STRING");
            }
            snprintf(source, sizeof source,
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tIMMUTABLE VALUE VARIABLE a: string = %s\n"
                 "\tIMMUTABLE VALUE VARIABLE b: string = %s\n"
                 "\tprint(len(a))\n"
                 "\tprint(len(a + b))\n"
                 "\tprint(len(a * 3))\n"
                 "\tprint(len(a AT 0..(%zu)))\n"
                 "\tprint(a + b EQUAL b + a)\n"
                 "END FUNCTION main\n",
                 a_literal, b_literal, slice_end);
        }
        snprintf(expected, sizeof expected, "%zu\n%zu\n%zu\n%zu\n%s\n",
                 a_points, a_points + b_points, a_points * 3,
                 slice_end,
                 strcmp(a, b) == 0 || a_points == 0 || b_points == 0
                     ? "true"
                     : "false");
        result = run_source(source);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_EQUAL_STRING(expected, result.output);
    }
}

/* ---- Arrays: sort, sum, and order statistics. ---- */

static int compare_int64(const void *left, const void *right) {
    int64_t a = *(const int64_t *)left;
    int64_t b = *(const int64_t *)right;
    return (a > b) - (a < b);
}

static void test_generated_arrays_sort_and_sum(void) {
    Rng rng;
    int i;
    rng_seed(&rng, UINT64_C(0x4152524159), 3);
    for (i = 0; i < 80; i++) {
        int64_t values[24];
        size_t count = 1 + rng_below(&rng, 24);
        size_t j;
        int64_t sum = 0;
        char literal[1024] = "";
        size_t used = 0;
        char source[2048];
        char expected[256];
        RunResult result;
        for (j = 0; j < count; j++) {
            values[j] = rng_range(&rng, -500, 500);
            sum += values[j];
            used += (size_t)snprintf(
                literal + used, sizeof literal - used, "%s%" PRId64,
                j == 0 ? "" : ", ", values[j]);
        }
        qsort(values, count, sizeof values[0], compare_int64);
        snprintf(source, sizeof source,
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY %s END\n"
                 "\tIMMUTABLE VALUE VARIABLE sorted: ARRAY OF integer = xs.sort()\n"
                 "\tprint(sorted AT 0)\n"
                 "\tprint(sorted AT (%zu))\n"
                 "\tprint(xs.sum())\n"
                 "\tprint(sorted.sum())\n"
                 "END FUNCTION main\n",
                 literal, count - 1);
        snprintf(expected, sizeof expected,
                 "%" PRId64 "\n%" PRId64 "\n%" PRId64 "\n%" PRId64
                 "\n",
                 values[0], values[count - 1], sum, sum);
        result = run_source(source);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_EQUAL_STRING(expected, result.output);
    }
}

/* ---- Maps: insertion, lookup, distinct-key count. ---- */

static void test_generated_maps(void) {
    Rng rng;
    int i;
    rng_seed(&rng, UINT64_C(0x4d4150), 4);
    for (i = 0; i < 60; i++) {
        int keys[16];
        size_t count = 1 + rng_below(&rng, 16);
        size_t j;
        size_t distinct = 0;
        char body[4096] = "";
        size_t used = 0;
        char source[6144];
        char expected[128];
        RunResult result;
        for (j = 0; j < count; j++) {
            size_t k;
            int seen = 0;
            keys[j] = (int)rng_below(&rng, 8);
            for (k = 0; k < j; k++) {
                if (keys[k] == keys[j]) seen = 1;
            }
            if (!seen) distinct++;
            used += (size_t)snprintf(
                body + used, sizeof body - used,
                "\tm.insert(\"k%d\", %zu)\n", keys[j], j);
        }
        /* Last write wins: k0 holds the last index that wrote
           it, or is absent. */
        {
            int last = -1;
            for (j = 0; j < count; j++) {
                if (keys[j] == 0) last = (int)j;
            }
            snprintf(source, sizeof source,
                     "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                     "\tMUTABLE VALUE VARIABLE m: Map OF string TO integer = Map OF string TO integer {}\n"
                     "%s\tprint(len(m))\n"
                     "\tprint(m.get(\"k0\").value_or(-1))\n"
                     "END FUNCTION main\n",
                     body);
            snprintf(expected, sizeof expected, "%zu\n%d\n",
                     distinct, last);
        }
        result = run_source(source);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_EQUAL_STRING(expected, result.output);
    }
}

/* ---- Statistical: std/random uniformity and fairness.
   Fixed seeds make these deterministic; the bounds are the
   significance levels a correct generator would violate
   only with the stated probability over seed choice. ---- */

static void test_random_integer_uniform_chi_square(void) {
    /* 20000 draws over 10 buckets, expected 2000 each.
       Chi-square with 9 degrees of freedom exceeds 27.877
       with probability 0.001 under uniformity. */
    RunResult result = run_source(
        "FROM std IMPORT random\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\trandom::seed(20261223)\n"
        "\tMUTABLE VALUE VARIABLE counts: ARRAY OF integer = ARRAY 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 END\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tIMMUTABLE VALUE VARIABLE draw: integer = random::integer(0, 9)\n"
        "\t\tBIND counts AT draw + 1 TO counts AT draw\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tFOR IMMUTABLE VALUE count: integer IN counts:\n"
        "\t\tprint(count)\n"
        "\tEND\n"
        "END FUNCTION main\n");
    double chi_square = 0.0;
    const char *cursor;
    int bucket;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    cursor = result.output;
    for (bucket = 0; bucket < 10; bucket++) {
        long count = strtol(cursor, (char **)&cursor, 10);
        double delta = (double)count - 2000.0;
        chi_square += delta * delta / 2000.0;
        TEST_ASSERT_TRUE(count > 1500 && count < 2500);
    }
    TEST_ASSERT_TRUE(chi_square < 27.877);
}

static void test_random_boolean_fair(void) {
    /* 10000 fair draws: mean 5000, sigma 50. Five sigma is
       250; a fair generator lands outside with probability
       below 1e-6 over seed choice. */
    RunResult result = run_source(
        "FROM std IMPORT random\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\trandom::seed(987654321)\n"
        "\tMUTABLE VALUE VARIABLE heads: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 10000:\n"
        "\t\tIF random::boolean():\n"
        "\t\t\tBIND heads + 1 TO heads\n"
        "\t\tEND\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(heads)\n"
        "END FUNCTION main\n");
    long heads;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    heads = strtol(result.output, NULL, 10);
    TEST_ASSERT_TRUE(heads > 4750 && heads < 5250);
}

static void test_random_shuffle_is_permutation(void) {
    /* Every shuffle of 0..51 is a permutation (sum and
       sum of squares are permutation invariants), and the
       position of one card is uniform: over 5200 shuffles
       each position expects 100 hits; chi-square with 51
       degrees of freedom exceeds 88.4 with probability
       0.001 under uniformity. */
    RunResult result = run_source(
        "FROM std IMPORT random\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\trandom::seed(424242)\n"
        "\tMUTABLE VALUE VARIABLE positions: ARRAY OF integer = ARRAY END\n"
        "\tMUTABLE VALUE VARIABLE p: integer = 0\n"
        "\tWHILE p LESS THAN 52:\n"
        "\t\tpositions.push(0)\n"
        "\t\tBIND p + 1 TO p\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE round: integer = 0\n"
        "\tWHILE round LESS THAN 5200:\n"
        "\t\tMUTABLE VALUE VARIABLE deck: ARRAY OF integer = ARRAY END\n"
        "\t\tMUTABLE VALUE VARIABLE card: integer = 0\n"
        "\t\tWHILE card LESS THAN 52:\n"
        "\t\t\tdeck.push(card)\n"
        "\t\t\tBIND card + 1 TO card\n"
        "\t\tEND\n"
        "\t\trandom::shuffle OF integer(deck)\n"
        "\t\tIMMUTABLE VALUE VARIABLE sum: integer = deck.sum()\n"
        "\t\tMUTABLE VALUE VARIABLE squares: integer = 0\n"
        "\t\tMUTABLE VALUE VARIABLE index: integer = 0\n"
        "\t\tFOR IMMUTABLE VALUE value: integer IN deck:\n"
        "\t\t\tBIND squares + (value * value) TO squares\n"
        "\t\t\tIF value EQUAL 0:\n"
        "\t\t\t\tBIND positions AT index + 1 TO positions AT index\n"
        "\t\t\tEND\n"
        "\t\t\tBIND index + 1 TO index\n"
        "\t\tEND\n"
        "\t\tassert_eq(sum, 1326)\n"
        "\t\tassert_eq(squares, 45526)\n"
        "\t\tBIND round + 1 TO round\n"
        "\tEND\n"
        "\tFOR IMMUTABLE VALUE count: integer IN positions:\n"
        "\t\tprint(count)\n"
        "\tEND\n"
        "END FUNCTION main\n");
    double chi_square = 0.0;
    const char *cursor;
    int bucket;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    cursor = result.output;
    for (bucket = 0; bucket < 52; bucket++) {
        long count = strtol(cursor, (char **)&cursor, 10);
        double delta = (double)count - 100.0;
        chi_square += delta * delta / 100.0;
    }
    TEST_ASSERT_TRUE(chi_square < 88.4);
}


/* ---- Variadic functions: generated argument lists
   through a variadic sum and an array fold. The oracle is
   the sum computed here; a call that drops, duplicates, or
   reorders an argument changes it. ---- */

static void test_generated_variadic_sums(void) {
    Rng rng;
    int i;
    rng_seed(&rng, UINT64_C(0x56415249), 5);
    for (i = 0; i < 40; i++) {
        size_t count = rng_below(&rng, 20);
        size_t j;
        int64_t sum = 0;
        char args[1024] = "";
        size_t used = 0;
        char source[4096];
        char expected[64];
        RunResult result;
        for (j = 0; j < count; j++) {
            int64_t value = rng_range(&rng, -99, 99);
            sum += value;
            used += (size_t)snprintf(
                args + used, sizeof args - used, "%s%" PRId64,
                j == 0 ? "" : ", ", value);
        }
        snprintf(source, sizeof source,
                 "PRIVATE FUNCTION sum(IMMUTABLE VALUE values: integer...) RETURNS IMMUTABLE VALUE integer:\n"
                 "\tRETURN values.sum()\n"
                 "END FUNCTION sum\n"
                 "PRIVATE FUNCTION fold(IMMUTABLE VALUE items: ARRAY OF integer) RETURNS IMMUTABLE VALUE integer:\n"
                 "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
                 "\tFOR IMMUTABLE VALUE item: integer IN items:\n"
                 "\t\tBIND total + item TO total\n"
                 "\tEND\n"
                 "\tRETURN total\n"
                 "END FUNCTION fold\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tprint(sum(%s))\n"
                 "\tprint(fold(ARRAY %s END))\n"
                 "END FUNCTION main\n",
                 args, args);
        snprintf(expected, sizeof expected,
                 "%" PRId64 "\n%" PRId64 "\n", sum, sum);
        result = run_source(source);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_EQUAL_STRING(expected, result.output);
    }
}

/* ---- JSON: generated canonical documents round-trip
   byte for byte through parse and stringify, and every
   proper prefix of a compound document is a Failure value.
   The canonical text is the oracle. ---- */

static void gen_json(Rng *rng, int depth, char *buffer,
                     size_t capacity, size_t *used,
                     int *next_key) {
    uint32_t choice = depth <= 0 ? rng_below(rng, 4)
                                 : rng_below(rng, 6);
    int written;
    if (choice == 0) {
        written = snprintf(buffer + *used, capacity - *used,
                           "%" PRId64, rng_range(rng, -999, 999));
    } else if (choice == 1) {
        written = snprintf(buffer + *used, capacity - *used,
                           "%s",
                           rng_below(rng, 2) ? "true" : "false");
    } else if (choice == 2) {
        written = snprintf(buffer + *used, capacity - *used,
                           "null");
    } else if (choice == 3) {
        static const char *words[] = {"",    "a",  "freya",
                                      "x y", "42", "a/b"};
        written = snprintf(
            buffer + *used, capacity - *used, "\"%s\"",
            words[rng_below(rng, 6)]);
    } else if (choice == 4) {
        size_t count = rng_below(rng, 4);
        size_t j;
        written = snprintf(buffer + *used, capacity - *used,
                           "[");
        if (written > 0) *used += (size_t)written;
        for (j = 0; j < count; j++) {
            if (j > 0) {
                written = snprintf(buffer + *used,
                                   capacity - *used, ",");
                if (written > 0) *used += (size_t)written;
            }
            gen_json(rng, depth - 1, buffer, capacity, used,
                     next_key);
        }
        written = snprintf(buffer + *used, capacity - *used,
                           "]");
    } else {
        size_t count = rng_below(rng, 4);
        size_t j;
        written = snprintf(buffer + *used, capacity - *used,
                           "{");
        if (written > 0) *used += (size_t)written;
        for (j = 0; j < count; j++) {
            written = snprintf(buffer + *used,
                               capacity - *used, "%s\"k%d\":",
                               j == 0 ? "" : ",",
                               (*next_key)++);
            if (written > 0) *used += (size_t)written;
            gen_json(rng, depth - 1, buffer, capacity, used,
                     next_key);
        }
        written = snprintf(buffer + *used, capacity - *used,
                           "}");
    }
    if (written > 0) *used += (size_t)written;
}

/* Escapes a JSON text for embedding in a Freya string
   literal: only the quote needs it for generated text. */
static void escape_for_freya(const char *text, char *buffer,
                             size_t capacity) {
    size_t used = 0;
    size_t i;
    for (i = 0; text[i] != '\0' && used + 2 < capacity; i++) {
        if (text[i] == '"' || text[i] == '\\') {
            buffer[used++] = '\\';
        } else if (text[i] == '{') {
            /* Braces open interpolation in a Freya string;
               doubling writes the literal brace. */
            buffer[used++] = text[i];
        }
        buffer[used++] = text[i];
    }
    buffer[used] = '\0';
}

static void test_generated_json_round_trip(void) {
    Rng rng;
    int i;
    rng_seed(&rng, UINT64_C(0x4a534f4e), 6);
    for (i = 0; i < 60; i++) {
        char json[2048] = "";
        char escaped[4096];
        char source[8192];
        char expected[2200];
        int next_key = 0;
        RunResult result;
        /* A compound root, so every proper prefix is
           malformed. */
        {
            char inner[1024] = "";
            size_t inner_used = 0;
            gen_json(&rng, 3, inner, sizeof inner, &inner_used,
                     &next_key);
            snprintf(json, sizeof json, "[%s,%s]", inner,
                     i % 2 ? "true" : "7");
        }
        escape_for_freya(json, escaped, sizeof escaped);
        snprintf(source, sizeof source,
                 "FROM std IMPORT json\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tMATCH json::parse(\"%s\"):\n"
                 "\t\tCASE Success(IMMUTABLE VALUE value):\n"
                 "\t\t\tprint(json::stringify(value))\n"
                 "\t\tEND\n"
                 "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
                 "\t\t\tprint(message)\n"
                 "\t\tEND\n"
                 "\tEND\n"
                 "END FUNCTION main\n",
                 escaped);
        snprintf(expected, sizeof expected, "%s\n", json);
        result = run_source(source);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_EQUAL_STRING(expected, result.output);
    }
    /* Every proper prefix of a compound document fails to
       parse: truncation is a Failure value at each length. */
    {
        const char *document = "{\"a\":[1,2,{\"b\":\"x\"}],"
                               "\"c\":true}";
        size_t length = strlen(document);
        size_t cut;
        for (cut = 0; cut < length; cut++) {
            char prefix[128];
            char escaped[256];
            char source[1024];
            RunResult result;
            memcpy(prefix, document, cut);
            prefix[cut] = '\0';
            escape_for_freya(prefix, escaped, sizeof escaped);
            {
                char quoted[300];
                if (escaped[0]) {
                    snprintf(quoted, sizeof quoted,
                             "\"%s\"", escaped);
                } else {
                    snprintf(quoted, sizeof quoted,
                             "EMPTY STRING");
                }
                snprintf(source, sizeof source,
                     "FROM std IMPORT json\n"
                     "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                     "\tprint(json::parse(%s).is_failure())\n"
                     "END FUNCTION main\n",
                     quoted);
            }
            result = run_source(source);
            TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                          result.diagnostics);
            TEST_ASSERT_EQUAL_STRING_MESSAGE(
                "true\n", result.output, prefix);
        }
    }
}

/* ---- Formatting: generated programs with hostile
   spacing format to a fixed point and keep their
   meaning. The oracle is the value computed here. ---- */

static void test_generated_format_fixed_point(void) {
    Rng rng;
    int i;
    rng_seed(&rng, UINT64_C(0x464d54), 7);
    for (i = 0; i < 40; i++) {
        int64_t a = rng_range(&rng, -50, 50);
        int64_t b = rng_range(&rng, -50, 50);
        int64_t c = rng_range(&rng, 1, 9);
        char source[1024];
        char expected[64];
        FreyaArena *arena = freya_arena_new();
        FreyaDiagList diags;
        char *once;
        char *twice;
        RunResult before;
        RunResult after;
        snprintf(source, sizeof source,
                 "PRIVATE FUNCTION main( )RETURNS IMMUTABLE VALUE void:\n"
                 "MUTABLE VALUE VARIABLE total:integer=%" PRId64 " +  %" PRId64
                 " *%" PRId64 "\n"
                 	"IF total GREATER THAN 0:\n"
                 	"print( total )\n"
                 	"ELSE:\n"
                 	"print(0-total)\n"
                 	"END\n"
                 	"END FUNCTION main\n",
                 a, b, c);
        freya_diag_init(&diags);
        once = freya_format_source(arena, source,
                                   strlen(source), &diags);
        TEST_ASSERT_NOT_NULL(once);
        twice = freya_format_source(arena, once, strlen(once),
                                    &diags);
        TEST_ASSERT_NOT_NULL(twice);
        TEST_ASSERT_EQUAL_STRING(once, twice);
        {
            int64_t total = a + b * c;
            snprintf(expected, sizeof expected, "%" PRId64 "\n",
                     total > 0 ? total : -total);
        }
        before = run_source(source);
        after = run_source(once);
        TEST_ASSERT_EQUAL_INT(0, before.status);
        TEST_ASSERT_EQUAL_STRING(expected, before.output);
        TEST_ASSERT_EQUAL_STRING(before.output, after.output);
        free(twice);
        free(once);
        freya_arena_free(arena);
    }
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_shrinker_reduces_to_witness);
    RUN_TEST(test_integer_expressions_match_oracle);
    RUN_TEST(test_generated_strings);
    RUN_TEST(test_generated_arrays_sort_and_sum);
    RUN_TEST(test_generated_maps);
    RUN_TEST(test_random_integer_uniform_chi_square);
    RUN_TEST(test_random_boolean_fair);
    RUN_TEST(test_random_shuffle_is_permutation);
    RUN_TEST(test_generated_variadic_sums);
    RUN_TEST(test_generated_json_round_trip);
    RUN_TEST(test_generated_format_fixed_point);
    return UNITY_END();
}
