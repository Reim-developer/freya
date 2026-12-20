#include "freya/parser.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Macro expansion: macro_rules (after Rust), templates and
 * AST macros (after Nim), in expression, statement, item,
 * type, and pattern position.
 *
 * A rule matcher is a token tree: literal tokens, fragment
 * captures ($name:expr, :ident, :ty, :literal, :tt, :stmt),
 * and repetitions ($( ... ),* / + / ? with an optional
 * separator). Matching is structural over tokens with
 * backtracking; fragment extents are validated by parsing the
 * candidate slice with the real expression, type, or statement
 * parser, so a capture always holds a well-formed fragment.
 * The transcriber emits a new token stream (captures spliced
 * as token slices, never as text), which is parsed in the
 * invocation context. Nested invocations expand recursively
 * under a depth limit.
 *
 * Hygiene: tokens the transcriber introduces carry the
 * expansion id in their span; fragment tokens keep the
 * call-site origin. Bindings introduced by the transcriber
 * (let/var, for, lambda parameters, destructuring, match
 * patterns) are renamed to a name no source identifier can
 * spell, together with their uses, so a macro-local cannot
 * capture or be captured by call-site names. Free identifiers
 * in the transcriber resolve at the call site; that is the
 * one deliberate difference from Rust, whose definition-site
 * resolution needs module-aware name resolution at expansion
 * time. It is documented in the guide.
 */

#define FREYA_MACRO_MAX_DEPTH 64
#define FREYA_MACRO_MAX_INPUT_TOKENS 8192
#define FREYA_MACRO_MAX_OUTPUT_TOKENS 65536
#define FREYA_MACRO_MAX_ATTEMPTS 200000
#define FREYA_MACRO_MAX_REP_DEPTH 8

typedef enum {
    FRAG_EXPR,
    FRAG_IDENT,
    FRAG_TY,
    FRAG_LITERAL,
    FRAG_TT,
    FRAG_STMT,
    FRAG_PAT
} FragKind;

typedef struct {
    const FreyaToken *tokens;
    size_t count;
    size_t rep_path[FREYA_MACRO_MAX_REP_DEPTH];
    size_t rep_depth;
} Capture;

typedef struct {
    const char *name;
    FragKind kind;
    Capture *captures;
    size_t count;
    size_t capacity;
} Binding;

typedef struct {
    FreyaArena *arena;
    Binding *bindings;
    size_t binding_count;
    size_t binding_capacity;
    size_t rep_indices[FREYA_MACRO_MAX_REP_DEPTH];
    size_t rep_depth;
    size_t attempts;
    int failed; /* malformed matcher, not just no match */
    char message[256];
} Matcher;

typedef struct Expand Expand;
struct Expand {
    FreyaArena *arena;
    FreyaProgram *program;
    FreyaProgram *registry;
    FreyaMacroResolver resolver;
    void *resolver_context;
    FreyaDiagList *diags;
    int next_origin;
    int failed;
};

static int is_open(FreyaTokenKind kind) {
    return kind == FREYA_TOK_LPAREN || kind == FREYA_TOK_LBRACKET ||
           kind == FREYA_TOK_LBRACE;
}

static int is_close(FreyaTokenKind kind) {
    return kind == FREYA_TOK_RPAREN || kind == FREYA_TOK_RBRACKET ||
           kind == FREYA_TOK_RBRACE;
}

/* Index just past the balanced group opening at pos, or end. */
static size_t group_end(const FreyaToken *tokens, size_t pos,
                        size_t end) {
    size_t depth = 0;
    size_t i;
    for (i = pos; i < end; i++) {
        if (is_open(tokens[i].kind)) {
            depth++;
        } else if (is_close(tokens[i].kind)) {
            depth--;
            if (depth == 0) {
                return i + 1;
            }
        }
    }
    return end;
}

static Binding *binding_for(Matcher *matcher, const char *name,
                            FragKind kind) {
    size_t i;
    Binding *binding;
    for (i = 0; i < matcher->binding_count; i++) {
        if (strcmp(matcher->bindings[i].name, name) == 0) {
            return &matcher->bindings[i];
        }
    }
    if (matcher->binding_count == matcher->binding_capacity) {
        matcher->binding_capacity =
            matcher->binding_capacity == 0
                ? 8
                : matcher->binding_capacity * 2;
        matcher->bindings = (Binding *)realloc(
            matcher->bindings,
            matcher->binding_capacity * sizeof *matcher->bindings);
        if (matcher->bindings == NULL) {
            exit(1); /* allocation failure, as elsewhere */
        }
    }
    binding = &matcher->bindings[matcher->binding_count++];
    memset(binding, 0, sizeof *binding);
    binding->name = name;
    binding->kind = kind;
    return binding;
}

static const Binding *binding_find(const Matcher *matcher,
                                   const char *name) {
    size_t i;
    for (i = 0; i < matcher->binding_count; i++) {
        if (strcmp(matcher->bindings[i].name, name) == 0) {
            return &matcher->bindings[i];
        }
    }
    return NULL;
}

static void capture_push(Matcher *matcher, Binding *binding,
                         const FreyaToken *tokens, size_t count) {
    Capture *capture;
    if (binding->count == binding->capacity) {
        binding->capacity =
            binding->capacity == 0 ? 4 : binding->capacity * 2;
        binding->captures = (Capture *)realloc(
            binding->captures,
            binding->capacity * sizeof *binding->captures);
        if (binding->captures == NULL) {
            exit(1);
        }
    }
    capture = &binding->captures[binding->count++];
    capture->tokens = tokens;
    capture->count = count;
    capture->rep_depth = matcher->rep_depth;
    memcpy(capture->rep_path, matcher->rep_indices,
           sizeof capture->rep_path);
}

/* Snapshot of capture counts, restored when a match path fails
   so backtracking never leaves stale captures behind. */
typedef struct {
    size_t binding_count;
    size_t counts[64];
} Snapshot;

static Snapshot snapshot_take(const Matcher *matcher) {
    Snapshot snapshot;
    size_t i;
    snapshot.binding_count = matcher->binding_count;
    for (i = 0; i < matcher->binding_count && i < 64; i++) {
        snapshot.counts[i] = matcher->bindings[i].count;
    }
    return snapshot;
}

static void snapshot_restore(Matcher *matcher, Snapshot snapshot) {
    size_t i;
    for (i = 0; i < snapshot.binding_count && i < 64; i++) {
        matcher->bindings[i].count = snapshot.counts[i];
    }
    for (i = snapshot.binding_count; i < matcher->binding_count;
         i++) {
        matcher->bindings[i].count = 0;
    }
}

static int token_equal(const FreyaToken *a, const FreyaToken *b) {
    if (a->kind != b->kind) {
        return 0;
    }
    switch (a->kind) {
    case FREYA_TOK_IDENT:
    case FREYA_TOK_STRING:
        return a->text_length == b->text_length &&
               memcmp(a->text, b->text, a->text_length) == 0;
    case FREYA_TOK_INT:
    case FREYA_TOK_CHAR:
        return a->int_value == b->int_value &&
               a->literal_kind == b->literal_kind;
    case FREYA_TOK_FLOAT:
        return a->float_value == b->float_value &&
               a->literal_kind == b->literal_kind;
    default:
        return 1;
    }
}

static int fragment_valid(Matcher *matcher, FragKind kind,
                          const FreyaToken *tokens, size_t count) {
    FreyaDiagList scratch;
    int ok = 0;
    freya_diag_init(&scratch);
    switch (kind) {
    case FRAG_EXPR:
        ok = freya_parse_expr_tokens(matcher->arena, tokens, count,
                                     &scratch) != NULL;
        break;
    case FRAG_TY:
        ok = freya_parse_type_tokens(matcher->arena, tokens, count,
                                     &scratch) != NULL;
        break;
    case FRAG_STMT: {
        FreyaStmt *stmt = NULL;
        ok = freya_parse_stmt_tokens(matcher->arena, tokens, count,
                                     &scratch, &stmt);
        break;
    }
    case FRAG_PAT:
        ok = freya_parse_pattern_tokens(matcher->arena, tokens,
                                        count, &scratch) != NULL;
        break;
    default:
        ok = 1;
        break;
    }
    return ok;
}

typedef int (*MatchCont)(void *context, size_t input_pos);

typedef struct {
    Matcher *matcher;
    const FreyaToken *pattern;
    size_t pattern_end;
    const FreyaToken *input;
    size_t input_end;
    MatchCont cont;
    void *cont_context;
} SeqContext;

static int match_seq(Matcher *matcher, const FreyaToken *pattern,
                     size_t pos, size_t pattern_end,
                     const FreyaToken *input, size_t input_pos,
                     size_t input_end, MatchCont cont,
                     void *cont_context);

static int seq_cont(void *context, size_t input_pos) {
    SeqContext *seq = (SeqContext *)context;
    return match_seq(seq->matcher, seq->pattern, 0, seq->pattern_end,
                     seq->input, input_pos, seq->input_end, seq->cont,
                     seq->cont_context);
}

/* Repetition matching: try finishing (when the minimum is met)
   and try one more iteration, with backtracking between them. */
typedef struct {
    Matcher *matcher;
    const FreyaToken *inner;
    size_t inner_end;
    const FreyaToken *input;
    size_t input_end;
    int has_separator;
    FreyaToken separator;
    size_t min_count;
    size_t max_count; /* SIZE_MAX for unbounded */
    size_t count;
    size_t depth; /* pattern nesting depth, fixed per repetition */
    MatchCont cont;
    void *cont_context;
} RepContext;

static int match_rep(RepContext *rep, size_t input_pos);

typedef struct {
    RepContext *rep;
    size_t before; /* input position before this iteration */
} RepStep;

static int rep_step_cont(void *context, size_t input_pos) {
    RepStep *step = (RepStep *)context;
    RepContext *rep = step->rep;
    Snapshot snapshot;
    int matched;
    if (input_pos == step->before) {
        return 0; /* an iteration must consume input */
    }
    rep->count++;
    snapshot = snapshot_take(rep->matcher);
    if (rep->has_separator && rep->count < rep->max_count &&
        input_pos < rep->input_end &&
        token_equal(&rep->separator, &rep->input[input_pos])) {
        matched = match_rep(rep, input_pos + 1);
        if (matched) {
            return 1;
        }
        snapshot_restore(rep->matcher, snapshot);
    }
    matched = match_rep(rep, input_pos);
    if (!matched) {
        snapshot_restore(rep->matcher, snapshot);
    }
    rep->count--;
    return matched;
}

static int match_rep(RepContext *rep, size_t input_pos) {
    Matcher *matcher = rep->matcher;
    Snapshot snapshot;
    if (++matcher->attempts > FREYA_MACRO_MAX_ATTEMPTS) {
        return 0;
    }
    if (rep->count >= rep->min_count) {
        size_t saved_depth = matcher->rep_depth;
        int matched;
        snapshot = snapshot_take(matcher);
        /* The rest of the pattern sits at this repetition's
           depth, not inside an iteration. */
        matcher->rep_depth = rep->depth;
        matched = rep->cont(rep->cont_context, input_pos);
        matcher->rep_depth = saved_depth;
        if (matched) {
            return 1;
        }
        snapshot_restore(matcher, snapshot);
    }
    if (rep->count >= rep->max_count ||
        rep->depth >= FREYA_MACRO_MAX_REP_DEPTH) {
        return 0;
    }
    {
        RepStep step;
        size_t saved_depth = matcher->rep_depth;
        int matched;
        step.rep = rep;
        step.before = input_pos;
        matcher->rep_indices[rep->depth] = rep->count;
        matcher->rep_depth = rep->depth + 1;
        snapshot = snapshot_take(matcher);
        matched = match_seq(matcher, rep->inner, 0, rep->inner_end,
                            rep->input, input_pos, rep->input_end,
                            rep_step_cont, &step);
        matcher->rep_depth = saved_depth;
        if (!matched) {
            snapshot_restore(matcher, snapshot);
        }
        return matched;
    }
}

static int parse_frag_kind(const char *name, FragKind *kind_out) {
    if (strcmp(name, "expr") == 0) {
        *kind_out = FRAG_EXPR;
    } else if (strcmp(name, "ident") == 0) {
        *kind_out = FRAG_IDENT;
    } else if (strcmp(name, "ty") == 0) {
        *kind_out = FRAG_TY;
    } else if (strcmp(name, "literal") == 0) {
        *kind_out = FRAG_LITERAL;
    } else if (strcmp(name, "tt") == 0) {
        *kind_out = FRAG_TT;
    } else if (strcmp(name, "stmt") == 0) {
        *kind_out = FRAG_STMT;
    } else if (strcmp(name, "pat") == 0) {
        *kind_out = FRAG_PAT;
    } else {
        return 0;
    }
    return 1;
}

static int match_seq(Matcher *matcher, const FreyaToken *pattern,
                     size_t pos, size_t pattern_end,
                     const FreyaToken *input, size_t input_pos,
                     size_t input_end, MatchCont cont,
                     void *cont_context) {
    if (++matcher->attempts > FREYA_MACRO_MAX_ATTEMPTS) {
        return 0;
    }
    while (pos < pattern_end &&
           pattern[pos].kind == FREYA_TOK_NEWLINE) {
        pos++;
    }
    while (input_pos < input_end &&
           input[input_pos].kind == FREYA_TOK_NEWLINE) {
        input_pos++;
    }
    if (pos >= pattern_end) {
        return cont(cont_context, input_pos);
    }
    if (pattern[pos].kind != FREYA_TOK_DOLLAR) {
        if (input_pos < input_end &&
            token_equal(&pattern[pos], &input[input_pos])) {
            return match_seq(matcher, pattern, pos + 1, pattern_end,
                             input, input_pos + 1, input_end, cont,
                             cont_context);
        }
        return 0;
    }
    /* $ ... */
    if (pos + 1 >= pattern_end) {
        matcher->failed = 1;
        snprintf(matcher->message, sizeof matcher->message,
                 "dangling '$' in macro matcher");
        return 0;
    }
    if (pattern[pos + 1].kind == FREYA_TOK_DOLLAR) {
        if (input_pos < input_end &&
            input[input_pos].kind == FREYA_TOK_DOLLAR) {
            return match_seq(matcher, pattern, pos + 2, pattern_end,
                             input, input_pos + 1, input_end, cont,
                             cont_context);
        }
        return 0;
    }
    if (is_open(pattern[pos + 1].kind)) {
        /* Repetition: $( inner ) separator? quantifier */
        size_t inner_start = pos + 2;
        size_t inner_close =
            group_end(pattern, pos + 1, pattern_end) - 1;
        size_t after = inner_close + 1;
        RepContext rep;
        SeqContext rest;
        memset(&rep, 0, sizeof rep);
        rep.matcher = matcher;
        rep.inner = pattern + inner_start;
        rep.inner_end = inner_close - inner_start;
        rep.input = input;
        rep.input_end = input_end;
        rep.depth = matcher->rep_depth;
        rep.max_count = (size_t)-1;
        if (after < pattern_end &&
            pattern[after].kind != FREYA_TOK_STAR &&
            pattern[after].kind != FREYA_TOK_PLUS &&
            pattern[after].kind != FREYA_TOK_QUESTION) {
            rep.has_separator = 1;
            rep.separator = pattern[after];
            after++;
        }
        if (after >= pattern_end) {
            matcher->failed = 1;
            snprintf(matcher->message, sizeof matcher->message,
                     "macro repetition needs *, +, or ?");
            return 0;
        }
        if (pattern[after].kind == FREYA_TOK_STAR) {
            rep.min_count = 0;
        } else if (pattern[after].kind == FREYA_TOK_PLUS) {
            rep.min_count = 1;
        } else if (pattern[after].kind == FREYA_TOK_QUESTION) {
            rep.min_count = 0;
            rep.max_count = 1;
        } else {
            matcher->failed = 1;
            snprintf(matcher->message, sizeof matcher->message,
                     "macro repetition needs *, +, or ?");
            return 0;
        }
        after++;
        rest.matcher = matcher;
        rest.pattern = pattern + after;
        rest.pattern_end = pattern_end - after;
        rest.input = input;
        rest.input_end = input_end;
        rest.cont = cont;
        rest.cont_context = cont_context;
        rep.cont = seq_cont;
        rep.cont_context = &rest;
        return match_rep(&rep, input_pos);
    }
    if (pattern[pos + 1].kind == FREYA_TOK_IDENT) {
        /* $name:kind */
        const char *name = pattern[pos + 1].text;
        FragKind kind;
        Binding *binding;
        size_t length;
        if (pos + 3 >= pattern_end ||
            pattern[pos + 2].kind != FREYA_TOK_COLON ||
            pattern[pos + 3].kind != FREYA_TOK_IDENT ||
            !parse_frag_kind(pattern[pos + 3].text, &kind)) {
            matcher->failed = 1;
            snprintf(matcher->message, sizeof matcher->message,
                     "expected $name:expr, :ident, :ty, :literal, "
                     ":tt, :stmt, or :pat in macro matcher");
            return 0;
        }
        binding = binding_for(matcher, name, kind);
        if (kind == FRAG_IDENT || kind == FRAG_LITERAL) {
            int ok = 0;
            if (input_pos < input_end) {
                FreyaTokenKind input_kind = input[input_pos].kind;
                ok = kind == FRAG_IDENT
                         ? input_kind == FREYA_TOK_IDENT
                         : input_kind == FREYA_TOK_INT ||
                               input_kind == FREYA_TOK_FLOAT ||
                               input_kind == FREYA_TOK_STRING ||
                               input_kind == FREYA_TOK_CHAR ||
                               input_kind == FREYA_TOK_TRUE ||
                               input_kind == FREYA_TOK_FALSE;
            }
            if (!ok) {
                return 0;
            }
            {
                Snapshot snapshot = snapshot_take(matcher);
                capture_push(matcher, binding, input + input_pos, 1);
                if (match_seq(matcher, pattern, pos + 4, pattern_end,
                              input, input_pos + 1, input_end, cont,
                              cont_context)) {
                    return 1;
                }
                snapshot_restore(matcher, snapshot);
                return 0;
            }
        }
        if (kind == FRAG_TT) {
            size_t end;
            Snapshot snapshot;
            if (input_pos >= input_end) {
                return 0;
            }
            end = is_open(input[input_pos].kind)
                      ? group_end(input, input_pos, input_end)
                      : input_pos + 1;
            snapshot = snapshot_take(matcher);
            capture_push(matcher, binding, input + input_pos,
                         end - input_pos);
            if (match_seq(matcher, pattern, pos + 4, pattern_end,
                          input, end, input_end, cont,
                          cont_context)) {
                return 1;
            }
            snapshot_restore(matcher, snapshot);
            return 0;
        }
        /* expr / ty / stmt: longest valid fragment first, with
           backtracking so following matcher tokens can match. */
        for (length = input_end - input_pos; length >= 1; length--) {
            Snapshot snapshot;
            if (++matcher->attempts > FREYA_MACRO_MAX_ATTEMPTS) {
                return 0;
            }
            if (!fragment_valid(matcher, kind, input + input_pos,
                                length)) {
                continue;
            }
            snapshot = snapshot_take(matcher);
            if (kind == FRAG_STMT) {
                capture_push(matcher, binding, input + input_pos,
                             length);
            } else {
                /* Expression and type fragments splice into
                   contexts where a stray newline would end the
                   construct; store them layout-free. */
                FreyaToken *filtered = (FreyaToken *)
                    freya_arena_alloc(matcher->arena,
                                      length * sizeof *filtered);
                size_t kept = 0;
                size_t t;
                for (t = 0; t < length; t++) {
                    if (input[input_pos + t].kind !=
                        FREYA_TOK_NEWLINE) {
                        filtered[kept++] = input[input_pos + t];
                    }
                }
                capture_push(matcher, binding, filtered, kept);
            }
            if (match_seq(matcher, pattern, pos + 4, pattern_end,
                          input, input_pos + length, input_end, cont,
                          cont_context)) {
                return 1;
            }
            snapshot_restore(matcher, snapshot);
            if (length == 1) {
                break;
            }
        }
        return 0;
    }
    matcher->failed = 1;
    snprintf(matcher->message, sizeof matcher->message,
             "unexpected '$' in macro matcher");
    return 0;
}

typedef struct {
    size_t input_end;
} EndContext;

static int end_cont(void *context, size_t input_pos) {
    return input_pos == ((EndContext *)context)->input_end;
}

/* Transcriber emission. Output tokens accumulate in a malloc
   vector; transcriber tokens get the expansion origin in their
   span, capture tokens keep their call-site spans. */
typedef struct {
    FreyaToken *tokens;
    size_t count;
    size_t capacity;
    int failed;
    char message[256];
} Emit;

static void emit_token(Emit *emit, FreyaToken token) {
    if (emit->count >= FREYA_MACRO_MAX_OUTPUT_TOKENS) {
        emit->failed = 1;
        snprintf(emit->message, sizeof emit->message,
                 "macro expansion is too large");
        return;
    }
    if (emit->count == emit->capacity) {
        emit->capacity = emit->capacity == 0 ? 64 : emit->capacity * 2;
        emit->tokens = (FreyaToken *)realloc(
            emit->tokens, emit->capacity * sizeof *emit->tokens);
        if (emit->tokens == NULL) {
            exit(1);
        }
    }
    emit->tokens[emit->count++] = token;
}

static const Capture *capture_at(const Binding *binding,
                                 const size_t *path, size_t depth) {
    size_t i;
    for (i = 0; i < binding->count; i++) {
        const Capture *capture = &binding->captures[i];
        if (capture->rep_depth == depth &&
            memcmp(capture->rep_path, path,
                   depth * sizeof *path) == 0) {
            return capture;
        }
    }
    return NULL;
}

/* Iteration count for a transcriber repetition at this depth:
   one past the largest repetition index at this level among
   captures of variables used inside it, at any greater depth,
   under the current path. A variable bound only inside a
   nested repetition still drives the outer count (the grid
   pattern), and an outer iteration whose inner repetition
   matched nothing leaves a gap the max index covers. */
static int rep_count_for(const Matcher *matcher,
                         const FreyaToken *tokens, size_t begin,
                         size_t end, const size_t *path,
                         size_t depth, size_t *count_out) {
    size_t i;
    int found = 0;
    size_t best = 0;
    for (i = begin; i + 1 < end; i++) {
        const Binding *binding;
        size_t j;
        size_t count = 0;
        if (tokens[i].kind != FREYA_TOK_DOLLAR ||
            tokens[i + 1].kind != FREYA_TOK_IDENT) {
            continue;
        }
        binding = binding_find(matcher, tokens[i + 1].text);
        if (binding == NULL) {
            continue;
        }
        for (j = 0; j < binding->count; j++) {
            const Capture *capture = &binding->captures[j];
            if (capture->rep_depth > depth &&
                memcmp(capture->rep_path, path,
                       depth * sizeof *path) == 0 &&
                capture->rep_path[depth] + 1 > count) {
                count = capture->rep_path[depth] + 1;
            }
        }
        if (count > 0) {
            found = 1;
            if (count > best) {
                best = count;
            }
        }
    }
    *count_out = best;
    return found;
}

static void emit_seq(Emit *emit, const Matcher *matcher,
                     const FreyaToken *tokens, size_t begin,
                     size_t end, size_t *path, size_t depth,
                     int origin) {
    size_t pos = begin;
    while (pos < end && !emit->failed) {
        if (tokens[pos].kind != FREYA_TOK_DOLLAR) {
            FreyaToken token = tokens[pos++];
            token.span.macro_origin = origin;
            emit_token(emit, token);
            continue;
        }
        if (pos + 1 >= end) {
            emit->failed = 1;
            snprintf(emit->message, sizeof emit->message,
                     "dangling '$' in macro transcriber");
            return;
        }
        if (tokens[pos + 1].kind == FREYA_TOK_DOLLAR) {
            FreyaToken token = tokens[pos];
            token.span.macro_origin = origin;
            emit_token(emit, token);
            pos += 2;
            continue;
        }
        if (is_open(tokens[pos + 1].kind)) {
            size_t inner_start = pos + 2;
            size_t inner_close = group_end(tokens, pos + 1, end) - 1;
            size_t after = inner_close + 1;
            int has_separator = 0;
            FreyaToken separator;
            size_t iterations = 0;
            size_t i;
            memset(&separator, 0, sizeof separator);
            if (after < end &&
                tokens[after].kind != FREYA_TOK_STAR &&
                tokens[after].kind != FREYA_TOK_PLUS &&
                tokens[after].kind != FREYA_TOK_QUESTION) {
                has_separator = 1;
                separator = tokens[after];
                after++;
            }
            if (after >= end ||
                (tokens[after].kind != FREYA_TOK_STAR &&
                 tokens[after].kind != FREYA_TOK_PLUS &&
                 tokens[after].kind != FREYA_TOK_QUESTION)) {
                emit->failed = 1;
                snprintf(emit->message, sizeof emit->message,
                         "macro transcriber repetition needs *, +, "
                         "or ?");
                return;
            }
            after++;
            if (depth >= FREYA_MACRO_MAX_REP_DEPTH) {
                emit->failed = 1;
                snprintf(emit->message, sizeof emit->message,
                         "macro repetition nested too deeply");
                return;
            }
            if (!rep_count_for(matcher, tokens, inner_start,
                               inner_close, path, depth,
                               &iterations)) {
                /* A repetition over no repeated variable expands
                   zero times for * and ?; + is an error. */
                if (tokens[after - 1].kind == FREYA_TOK_PLUS) {
                    emit->failed = 1;
                    snprintf(emit->message, sizeof emit->message,
                             "macro transcriber repetition has no "
                             "repeated variable");
                    return;
                }
                iterations = 0;
            }
            for (i = 0; i < iterations && !emit->failed; i++) {
                if (i > 0 && has_separator) {
                    FreyaToken token = separator;
                    token.span.macro_origin = origin;
                    emit_token(emit, token);
                }
                path[depth] = i;
                emit_seq(emit, matcher, tokens, inner_start,
                         inner_close, path, depth + 1, origin);
            }
            pos = after;
            continue;
        }
        if (tokens[pos + 1].kind == FREYA_TOK_IDENT) {
            const char *name = tokens[pos + 1].text;
            const Binding *binding = binding_find(matcher, name);
            const Capture *capture;
            size_t i;
            if (binding == NULL) {
                emit->failed = 1;
                snprintf(emit->message, sizeof emit->message,
                         "macro transcriber uses $%s, which the "
                         "matcher never captures",
                         name);
                return;
            }
            capture = NULL;
            if (binding->count > 0 &&
                binding->captures[0].rep_depth <= depth) {
                capture = capture_at(
                    binding, path, binding->captures[0].rep_depth);
            }
            if (capture == NULL) {
                emit->failed = 1;
                snprintf(emit->message, sizeof emit->message,
                         "$%s is captured inside a repetition and "
                         "must be transcribed inside one",
                         name);
                return;
            }
            for (i = 0; i < capture->count; i++) {
                emit_token(emit, capture->tokens[i]);
            }
            pos += 2;
            continue;
        }
        emit->failed = 1;
        snprintf(emit->message, sizeof emit->message,
                 "unexpected '$' in macro transcriber");
        return;
    }
}

/* Hygiene renaming. Bindings the transcriber introduced (span
   origin == expansion id) are renamed with their uses; a
   call-site binding of the same name shadows the rename in
   its scope. */
typedef struct {
    Expand *expand;
    int origin;
    const char **names;     /* original binding names */
    const char **renamed;   /* replacement names */
    size_t count;
    size_t capacity;
    const char **shadowed;  /* call-site names shadowing a rename */
    size_t shadow_count;
    size_t shadow_capacity;
} Hygiene;

static const char *hygiene_renamed(Hygiene *hygiene,
                                   const char *name) {
    size_t i;
    for (i = 0; i < hygiene->shadow_count; i++) {
        if (strcmp(hygiene->shadowed[i], name) == 0) {
            return NULL;
        }
    }
    for (i = 0; i < hygiene->count; i++) {
        if (strcmp(hygiene->names[i], name) == 0) {
            return hygiene->renamed[i];
        }
    }
    return NULL;
}

static void hygiene_collect(Hygiene *hygiene, const char *name) {
    size_t i;
    char buffer[256];
    if (name == NULL || strcmp(name, "_") == 0) {
        return;
    }
    for (i = 0; i < hygiene->count; i++) {
        if (strcmp(hygiene->names[i], name) == 0) {
            return;
        }
    }
    if (hygiene->count == hygiene->capacity) {
        hygiene->capacity =
            hygiene->capacity == 0 ? 8 : hygiene->capacity * 2;
        hygiene->names = (const char **)realloc(
            (void *)hygiene->names,
            hygiene->capacity * sizeof *hygiene->names);
        hygiene->renamed = (const char **)realloc(
            (void *)hygiene->renamed,
            hygiene->capacity * sizeof *hygiene->renamed);
        if (hygiene->names == NULL || hygiene->renamed == NULL) {
            exit(1);
        }
    }
    snprintf(buffer, sizeof buffer, "$macro$%d$%s", hygiene->origin,
             name);
    hygiene->names[hygiene->count] = name;
    hygiene->renamed[hygiene->count] =
        freya_arena_strdup(hygiene->expand->arena, buffer);
    hygiene->count++;
}

static void hygiene_shadow_push(Hygiene *hygiene, const char *name) {
    if (name == NULL) {
        return;
    }
    if (hygiene->shadow_count == hygiene->shadow_capacity) {
        hygiene->shadow_capacity =
            hygiene->shadow_capacity == 0
                ? 8
                : hygiene->shadow_capacity * 2;
        hygiene->shadowed = (const char **)realloc(
            (void *)hygiene->shadowed,
            hygiene->shadow_capacity * sizeof *hygiene->shadowed);
        if (hygiene->shadowed == NULL) {
            exit(1);
        }
    }
    hygiene->shadowed[hygiene->shadow_count++] = name;
}

static void collect_pattern(Hygiene *hygiene, FreyaPattern *pattern);
static void collect_expr(Hygiene *hygiene, FreyaExpr *expr);
static void collect_stmt(Hygiene *hygiene, FreyaStmt *stmt);
static void collect_stmts(Hygiene *hygiene, FreyaVec *body);

static void collect_pattern(Hygiene *hygiene, FreyaPattern *pattern) {
    size_t i;
    if (pattern == NULL) {
        return;
    }
    if ((pattern->kind == FREYA_PATTERN_BINDING ||
         pattern->kind == FREYA_PATTERN_AT) &&
        pattern->span.macro_origin == hygiene->origin) {
        hygiene_collect(hygiene, pattern->name);
    }
    collect_pattern(hygiene, pattern->sub);
    for (i = 0; i < pattern->fields.count; i++) {
        FreyaPatternField *field = (FreyaPatternField *)freya_vec_get(
            &pattern->fields, i);
        collect_pattern(hygiene, field->pattern);
    }
    for (i = 0; i < pattern->elems.count; i++) {
        collect_pattern(
            hygiene,
            *(FreyaPattern **)freya_vec_get(&pattern->elems, i));
    }
}

static void collect_expr(Hygiene *hygiene, FreyaExpr *expr) {
    size_t i;
    if (expr == NULL) {
        return;
    }
    collect_expr(hygiene, expr->left);
    collect_expr(hygiene, expr->right);
    for (i = 0; i < expr->args.count; i++) {
        collect_expr(hygiene,
                     *(FreyaExpr **)freya_vec_get(&expr->args, i));
    }
    for (i = 0; i < expr->fields.count; i++) {
        FreyaFieldInit *field =
            (FreyaFieldInit *)freya_vec_get(&expr->fields, i);
        collect_expr(hygiene, field->value);
    }
    for (i = 0; i < expr->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&expr->arms, i);
        collect_pattern(hygiene, arm->pattern);
        collect_expr(hygiene, arm->guard);
        collect_expr(hygiene, arm->value);
        collect_stmts(hygiene, &arm->body);
    }
    if (expr->lambda != NULL) {
        for (i = 0; i < expr->lambda->params.count; i++) {
            FreyaParam *param = (FreyaParam *)freya_vec_get(
                &expr->lambda->params, i);
            if (param->span.macro_origin == hygiene->origin) {
                hygiene_collect(hygiene, param->name);
            }
            collect_expr(hygiene, param->default_value);
        }
        collect_stmts(hygiene, &expr->lambda->body);
    }
}

static void collect_stmt(Hygiene *hygiene, FreyaStmt *stmt) {
    size_t i;
    if (stmt == NULL) {
        return;
    }
    if ((stmt->kind == FREYA_STMT_LET ||
         stmt->kind == FREYA_STMT_VAR ||
         stmt->kind == FREYA_STMT_FOR) &&
        stmt->span.macro_origin == hygiene->origin) {
        hygiene_collect(hygiene, stmt->name);
    }
    for (i = 0; i < stmt->bindings.count; i++) {
        FreyaBinding *binding =
            (FreyaBinding *)freya_vec_get(&stmt->bindings, i);
        if (binding->span.macro_origin == hygiene->origin) {
            hygiene_collect(hygiene, binding->name);
        }
    }
    collect_expr(hygiene, stmt->expr);
    collect_expr(hygiene, stmt->target);
    collect_expr(hygiene, stmt->range_end);
    for (i = 0; i < stmt->branches.count; i++) {
        FreyaBranch *branch =
            (FreyaBranch *)freya_vec_get(&stmt->branches, i);
        collect_expr(hygiene, branch->condition);
        collect_stmts(hygiene, &branch->body);
    }
    collect_stmts(hygiene, &stmt->body);
    for (i = 0; i < stmt->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&stmt->arms, i);
        collect_pattern(hygiene, arm->pattern);
        collect_expr(hygiene, arm->guard);
        collect_expr(hygiene, arm->value);
        collect_stmts(hygiene, &arm->body);
    }
}

static void collect_stmts(Hygiene *hygiene, FreyaVec *body) {
    size_t i;
    for (i = 0; i < body->count; i++) {
        collect_stmt(hygiene,
                     *(FreyaStmt **)freya_vec_get(body, i));
    }
}

static void rename_pattern(Hygiene *hygiene, FreyaPattern *pattern);
static void rename_expr(Hygiene *hygiene, FreyaExpr *expr);
static void rename_stmt(Hygiene *hygiene, FreyaStmt *stmt);
static void rename_stmts(Hygiene *hygiene, FreyaVec *body);

static void rename_pattern(Hygiene *hygiene, FreyaPattern *pattern) {
    size_t i;
    if (pattern == NULL) {
        return;
    }
    if ((pattern->kind == FREYA_PATTERN_BINDING ||
         pattern->kind == FREYA_PATTERN_AT) &&
        pattern->span.macro_origin == hygiene->origin) {
        const char *renamed =
            hygiene_renamed(hygiene, pattern->name);
        if (renamed != NULL) {
            pattern->name = renamed;
        }
    }
    rename_pattern(hygiene, pattern->sub);
    for (i = 0; i < pattern->fields.count; i++) {
        FreyaPatternField *field = (FreyaPatternField *)freya_vec_get(
            &pattern->fields, i);
        rename_pattern(hygiene, field->pattern);
    }
    for (i = 0; i < pattern->elems.count; i++) {
        rename_pattern(
            hygiene,
            *(FreyaPattern **)freya_vec_get(&pattern->elems, i));
    }
}

/* Pushes shadows for call-site bindings in a pattern. */
static size_t shadow_pattern(Hygiene *hygiene,
                             FreyaPattern *pattern) {
    size_t pushed = 0;
    size_t i;
    if (pattern == NULL) {
        return 0;
    }
    if ((pattern->kind == FREYA_PATTERN_BINDING ||
         pattern->kind == FREYA_PATTERN_AT) &&
        pattern->span.macro_origin != hygiene->origin &&
        pattern->name != NULL) {
        hygiene_shadow_push(hygiene, pattern->name);
        pushed++;
    }
    pushed += shadow_pattern(hygiene, pattern->sub);
    for (i = 0; i < pattern->fields.count; i++) {
        FreyaPatternField *field = (FreyaPatternField *)freya_vec_get(
            &pattern->fields, i);
        pushed += shadow_pattern(hygiene, field->pattern);
    }
    for (i = 0; i < pattern->elems.count; i++) {
        pushed += shadow_pattern(
            hygiene,
            *(FreyaPattern **)freya_vec_get(&pattern->elems, i));
    }
    return pushed;
}

/* Renames macro-introduced identifiers inside a nested macro
   invocation's argument tokens, so a template's typed
   parameter or local can be passed to another macro. */
static void rename_macro_tokens(Hygiene *hygiene,
                                const void *tokens, size_t count) {
    FreyaToken *mutable_tokens = (FreyaToken *)(uintptr_t)tokens;
    size_t i;
    for (i = 0; i < count; i++) {
        if (mutable_tokens[i].kind == FREYA_TOK_IDENT &&
            mutable_tokens[i].span.macro_origin == hygiene->origin &&
            mutable_tokens[i].text != NULL &&
            !(i > 0 && mutable_tokens[i - 1].kind == FREYA_TOK_DOT)) {
            const char *renamed =
                hygiene_renamed(hygiene, mutable_tokens[i].text);
            if (renamed != NULL) {
                mutable_tokens[i].text = renamed;
                mutable_tokens[i].text_length = strlen(renamed);
            }
        }
    }
}

static void rename_expr(Hygiene *hygiene, FreyaExpr *expr) {
    size_t i;
    if (expr == NULL) {
        return;
    }
    if (expr->kind == FREYA_EXPR_MACRO_CALL) {
        rename_macro_tokens(hygiene, expr->macro_tokens,
                            expr->macro_token_count);
    }
    if (expr->kind == FREYA_EXPR_NAME &&
        expr->span.macro_origin == hygiene->origin) {
        const char *renamed = hygiene_renamed(hygiene, expr->text);
        if (renamed != NULL) {
            expr->text = renamed;
        }
    }
    rename_expr(hygiene, expr->left);
    rename_expr(hygiene, expr->right);
    for (i = 0; i < expr->args.count; i++) {
        rename_expr(hygiene,
                    *(FreyaExpr **)freya_vec_get(&expr->args, i));
    }
    for (i = 0; i < expr->fields.count; i++) {
        FreyaFieldInit *field =
            (FreyaFieldInit *)freya_vec_get(&expr->fields, i);
        rename_expr(hygiene, field->value);
    }
    for (i = 0; i < expr->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&expr->arms, i);
        size_t pushed;
        rename_pattern(hygiene, arm->pattern);
        pushed = shadow_pattern(hygiene, arm->pattern);
        rename_expr(hygiene, arm->guard);
        rename_expr(hygiene, arm->value);
        rename_stmts(hygiene, &arm->body);
        hygiene->shadow_count -= pushed;
    }
    if (expr->lambda != NULL) {
        size_t pushed = 0;
        for (i = 0; i < expr->lambda->params.count; i++) {
            FreyaParam *param = (FreyaParam *)freya_vec_get(
                &expr->lambda->params, i);
            rename_expr(hygiene, param->default_value);
            if (param->span.macro_origin == hygiene->origin) {
                const char *renamed =
                    hygiene_renamed(hygiene, param->name);
                if (renamed != NULL) {
                    param->name = renamed;
                }
            } else {
                hygiene_shadow_push(hygiene, param->name);
                pushed++;
            }
        }
        rename_stmts(hygiene, &expr->lambda->body);
        hygiene->shadow_count -= pushed;
    }
}

static void rename_stmt(Hygiene *hygiene, FreyaStmt *stmt) {
    size_t i;
    if (stmt == NULL) {
        return;
    }
    if (stmt->kind == FREYA_STMT_MACRO_CALL) {
        rename_macro_tokens(hygiene, stmt->macro_tokens,
                            stmt->macro_token_count);
    }
    rename_expr(hygiene, stmt->expr);
    rename_expr(hygiene, stmt->target);
    rename_expr(hygiene, stmt->range_end);
    if ((stmt->kind == FREYA_STMT_LET ||
         stmt->kind == FREYA_STMT_VAR ||
         stmt->kind == FREYA_STMT_FOR) &&
        stmt->span.macro_origin == hygiene->origin &&
        stmt->name != NULL) {
        const char *renamed = hygiene_renamed(hygiene, stmt->name);
        if (renamed != NULL) {
            stmt->name = renamed;
        }
    }
    for (i = 0; i < stmt->bindings.count; i++) {
        FreyaBinding *binding =
            (FreyaBinding *)freya_vec_get(&stmt->bindings, i);
        if (binding->span.macro_origin == hygiene->origin &&
            binding->name != NULL) {
            const char *renamed =
                hygiene_renamed(hygiene, binding->name);
            if (renamed != NULL) {
                binding->name = renamed;
            }
        }
    }
    for (i = 0; i < stmt->branches.count; i++) {
        FreyaBranch *branch =
            (FreyaBranch *)freya_vec_get(&stmt->branches, i);
        rename_expr(hygiene, branch->condition);
        rename_stmts(hygiene, &branch->body);
    }
    if (stmt->kind == FREYA_STMT_FOR &&
        stmt->span.macro_origin != hygiene->origin &&
        stmt->name != NULL) {
        hygiene_shadow_push(hygiene, stmt->name);
        rename_stmts(hygiene, &stmt->body);
        hygiene->shadow_count--;
    } else {
        rename_stmts(hygiene, &stmt->body);
    }
    for (i = 0; i < stmt->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&stmt->arms, i);
        size_t pushed;
        rename_pattern(hygiene, arm->pattern);
        pushed = shadow_pattern(hygiene, arm->pattern);
        rename_expr(hygiene, arm->guard);
        rename_expr(hygiene, arm->value);
        rename_stmts(hygiene, &arm->body);
        hygiene->shadow_count -= pushed;
    }
}

static void rename_stmts(Hygiene *hygiene, FreyaVec *body) {
    size_t i;
    size_t pushed = 0;
    for (i = 0; i < body->count; i++) {
        FreyaStmt *stmt = *(FreyaStmt **)freya_vec_get(body, i);
        size_t j;
        rename_stmt(hygiene, stmt);
        /* A call-site let/var shadows the rename for the rest
           of this block. */
        if ((stmt->kind == FREYA_STMT_LET ||
             stmt->kind == FREYA_STMT_VAR) &&
            stmt->span.macro_origin != hygiene->origin &&
            stmt->name != NULL) {
            hygiene_shadow_push(hygiene, stmt->name);
            pushed++;
        }
        for (j = 0; j < stmt->bindings.count; j++) {
            FreyaBinding *binding =
                (FreyaBinding *)freya_vec_get(&stmt->bindings, j);
            if (binding->span.macro_origin != hygiene->origin &&
                binding->name != NULL) {
                hygiene_shadow_push(hygiene, binding->name);
                pushed++;
            }
        }
    }
    hygiene->shadow_count -= pushed;
}

static void apply_hygiene(Expand *expand, int origin,
                          FreyaExpr *expr, FreyaVec *body) {
    Hygiene hygiene;
    memset(&hygiene, 0, sizeof hygiene);
    hygiene.expand = expand;
    hygiene.origin = origin;
    if (expr != NULL) {
        collect_expr(&hygiene, expr);
        rename_expr(&hygiene, expr);
    }
    if (body != NULL) {
        collect_stmts(&hygiene, body);
        rename_stmts(&hygiene, body);
    }
    free((void *)hygiene.names);
    free((void *)hygiene.renamed);
    free((void *)hygiene.shadowed);
}


/* Template and AST macro expansion, and the invocation
   contexts beyond expression and statement position. */

typedef enum {
    MACRO_CTX_EXPR,
    MACRO_CTX_STMT,
    MACRO_CTX_ITEM,
    MACRO_CTX_TYPE,
    MACRO_CTX_PATTERN
} MacroContext;

static FreyaMacroEvaluator macro_evaluator;

void freya_set_macro_evaluator(FreyaMacroEvaluator evaluator) {
    macro_evaluator = evaluator;
}

static FreyaToken synth_token(FreyaTokenKind kind, const char *text,
                              FreyaSpan span, int origin) {
    FreyaToken token;
    memset(&token, 0, sizeof token);
    token.kind = kind;
    token.text = text;
    token.text_length = text == NULL ? 0 : strlen(text);
    token.span = span;
    token.span.macro_origin = origin;
    return token;
}

/* Serializes a type back to tokens, for typed template
   parameter bindings. The type was parsed from the template
   declaration, so every form here round-trips. */
static void emit_type_tokens(Emit *emit, const FreyaType *type,
                             FreyaSpan span, int origin) {
    size_t i;
    switch (type->kind) {
    case FREYA_TYPE_VOID:
        emit_token(emit, synth_token(FREYA_TOK_IDENT, "void", span, origin));
        break;
    case FREYA_TYPE_INT:
        emit_token(emit, synth_token(FREYA_TOK_IDENT, "int", span, origin));
        break;
    case FREYA_TYPE_FLOAT:
        emit_token(emit, synth_token(FREYA_TOK_IDENT, "float", span, origin));
        break;
    case FREYA_TYPE_I32:
        emit_token(emit, synth_token(FREYA_TOK_IDENT, "i32", span, origin));
        break;
    case FREYA_TYPE_U32:
        emit_token(emit, synth_token(FREYA_TOK_IDENT, "u32", span, origin));
        break;
    case FREYA_TYPE_U64:
        emit_token(emit, synth_token(FREYA_TOK_IDENT, "u64", span, origin));
        break;
    case FREYA_TYPE_F32:
        emit_token(emit, synth_token(FREYA_TOK_IDENT, "f32", span, origin));
        break;
    case FREYA_TYPE_CHAR:
        emit_token(emit, synth_token(FREYA_TOK_IDENT, "char", span, origin));
        break;
    case FREYA_TYPE_BOOL:
        emit_token(emit, synth_token(FREYA_TOK_IDENT, "bool", span, origin));
        break;
    case FREYA_TYPE_STRING:
        emit_token(emit, synth_token(FREYA_TOK_IDENT, "string", span, origin));
        break;
    case FREYA_TYPE_RANGE:
        emit_token(emit, synth_token(FREYA_TOK_IDENT, "range", span, origin));
        break;
    case FREYA_TYPE_PTR:
        emit_token(emit, synth_token(FREYA_TOK_IDENT, "ptr", span, origin));
        break;
    case FREYA_TYPE_ARRAY:
        emit_type_tokens(emit, type->elem, span, origin);
        emit_token(emit, synth_token(FREYA_TOK_LBRACKET, NULL, span, origin));
        emit_token(emit, synth_token(FREYA_TOK_RBRACKET, NULL, span, origin));
        break;
    case FREYA_TYPE_ITERATOR:
    case FREYA_TYPE_FUTURE:
    case FREYA_TYPE_TASK:
    case FREYA_TYPE_CHANNEL:
    case FREYA_TYPE_JOIN_HANDLE:
    case FREYA_TYPE_CALLBACK: {
        const char *name =
            type->kind == FREYA_TYPE_ITERATOR ? "Iterator"
            : type->kind == FREYA_TYPE_FUTURE ? "Future"
            : type->kind == FREYA_TYPE_TASK ? "Task"
            : type->kind == FREYA_TYPE_CHANNEL ? "Channel"
            : type->kind == FREYA_TYPE_JOIN_HANDLE ? "JoinHandle"
                                                   : "Callback";
        emit_token(emit, synth_token(FREYA_TOK_IDENT, name, span, origin));
        emit_token(emit, synth_token(FREYA_TOK_LT, NULL, span, origin));
        emit_type_tokens(emit, type->elem, span, origin);
        emit_token(emit, synth_token(FREYA_TOK_GT, NULL, span, origin));
        break;
    }
    case FREYA_TYPE_FUNCTION:
        emit_token(emit, synth_token(FREYA_TOK_FN, NULL, span, origin));
        emit_token(emit, synth_token(FREYA_TOK_LPAREN, NULL, span, origin));
        for (i = 0; i < type->params.count; i++) {
            if (i > 0) {
                emit_token(emit, synth_token(FREYA_TOK_COMMA, NULL, span, origin));
            }
            emit_type_tokens(emit,
                             *(FreyaType *const *)freya_vec_get(
                                 &type->params, i),
                             span, origin);
        }
        emit_token(emit, synth_token(FREYA_TOK_RPAREN, NULL, span, origin));
        emit_token(emit, synth_token(FREYA_TOK_ARROW, NULL, span, origin));
        emit_type_tokens(emit, type->return_type, span, origin);
        break;
    case FREYA_TYPE_TUPLE:
        emit_token(emit, synth_token(FREYA_TOK_LPAREN, NULL, span, origin));
        for (i = 0; i < type->params.count; i++) {
            if (i > 0) {
                emit_token(emit, synth_token(FREYA_TOK_COMMA, NULL, span, origin));
            }
            emit_type_tokens(emit,
                             *(FreyaType *const *)freya_vec_get(
                                 &type->params, i),
                             span, origin);
        }
        if (type->params.count == 1) {
            emit_token(emit, synth_token(FREYA_TOK_COMMA, NULL, span, origin));
        }
        emit_token(emit, synth_token(FREYA_TOK_RPAREN, NULL, span, origin));
        break;
    case FREYA_TYPE_DYN:
    default: {
        if (type->kind == FREYA_TYPE_DYN) {
            emit_token(emit, synth_token(FREYA_TOK_IDENT, "dyn", span, origin));
        }
        if (type->module_alias != NULL) {
            emit_token(emit, synth_token(FREYA_TOK_IDENT,
                                         type->module_alias, span,
                                         origin));
            emit_token(emit, synth_token(FREYA_TOK_DOT, NULL, span, origin));
        }
        emit_token(emit, synth_token(FREYA_TOK_IDENT,
                                     type->struct_name == NULL
                                         ? "int"
                                         : type->struct_name,
                                     span, origin));
        if (type->type_args.count > 0) {
            emit_token(emit, synth_token(FREYA_TOK_LT, NULL, span, origin));
            for (i = 0; i < type->type_args.count; i++) {
                if (i > 0) {
                    emit_token(emit, synth_token(FREYA_TOK_COMMA, NULL, span, origin));
                }
                emit_type_tokens(emit,
                                 *(FreyaType *const *)freya_vec_get(
                                     &type->type_args, i),
                                 span, origin);
            }
            emit_token(emit, synth_token(FREYA_TOK_GT, NULL, span, origin));
        }
        break;
    }
    }
}

/* One invocation argument: a token slice of the input. */
typedef struct {
    const FreyaToken *tokens;
    size_t count;
} MacroArg;

/* Splits invocation input at top-level commas. Returns the
   argument count, or (size_t)-1 after recording a diagnostic
   in emit. Empty input is zero arguments; one trailing comma
   is allowed. */
static size_t split_macro_args(const FreyaToken *input,
                               size_t input_count, MacroArg *args,
                               size_t args_capacity, Emit *emit) {
    size_t count = 0;
    size_t start = 0;
    size_t i;
    int depth = 0;
    int any = 0;
    for (i = 0; i < input_count; i++) {
        if (input[i].kind != FREYA_TOK_NEWLINE) {
            any = 1;
            break;
        }
    }
    if (!any) {
        return 0;
    }
    for (i = 0; i <= input_count; i++) {
        int at_end = i == input_count;
        if (!at_end && is_open(input[i].kind)) {
            depth++;
        } else if (!at_end && is_close(input[i].kind)) {
            depth--;
        }
        if (at_end ||
            (depth == 0 && input[i].kind == FREYA_TOK_COMMA)) {
            size_t begin = start;
            size_t end = i;
            while (begin < end &&
                   input[begin].kind == FREYA_TOK_NEWLINE) {
                begin++;
            }
            while (end > begin &&
                   input[end - 1].kind == FREYA_TOK_NEWLINE) {
                end--;
            }
            if (begin == end && at_end && count > 0) {
                break; /* trailing comma */
            }
            if (count >= args_capacity) {
                emit->failed = 1;
                snprintf(emit->message, sizeof emit->message,
                         "too many macro arguments");
                return (size_t)-1;
            }
            args[count].tokens = input + begin;
            args[count].count = end - begin;
            count++;
            start = i + 1;
        }
    }
    return count;
}

static int fragment_arg_valid(Expand *expand, const char *kind,
                              MacroArg arg) {
    FreyaDiagList scratch;
    int ok = 1;
    freya_diag_init(&scratch);
    if (strcmp(kind, "expr") == 0) {
        ok = freya_parse_expr_tokens(expand->arena, arg.tokens,
                                     arg.count, &scratch) != NULL;
    } else if (strcmp(kind, "ty") == 0) {
        ok = freya_parse_type_tokens(expand->arena, arg.tokens,
                                     arg.count, &scratch) != NULL;
    } else if (strcmp(kind, "pat") == 0) {
        ok = freya_parse_pattern_tokens(expand->arena, arg.tokens,
                                        arg.count, &scratch) != NULL;
    } else if (strcmp(kind, "stmt") == 0) {
        FreyaStmt *stmt = NULL;
        ok = freya_parse_stmt_tokens(expand->arena, arg.tokens,
                                     arg.count, &scratch, &stmt);
    } else if (strcmp(kind, "ident") == 0) {
        ok = arg.count == 1 &&
             arg.tokens[0].kind == FREYA_TOK_IDENT;
    } else if (strcmp(kind, "literal") == 0) {
        ok = arg.count == 1 &&
             (arg.tokens[0].kind == FREYA_TOK_INT ||
              arg.tokens[0].kind == FREYA_TOK_FLOAT ||
              arg.tokens[0].kind == FREYA_TOK_STRING ||
              arg.tokens[0].kind == FREYA_TOK_CHAR ||
              arg.tokens[0].kind == FREYA_TOK_TRUE ||
              arg.tokens[0].kind == FREYA_TOK_FALSE);
    }
    return ok;
}

/* Emits the template body with fragment parameters spliced.
   Typed parameter names stay for the binding the caller emits.
   A fragment parameter name after a dot (a field or method
   name) or before a colon in a struct literal is not a use. */
static void emit_template_body(Expand *expand,
                               const FreyaMacroDecl *decl,
                               const MacroArg *args, size_t arg_count,
                               Emit *emit, FreyaSpan span,
                               int origin) {
    const FreyaToken *body = (const FreyaToken *)decl->body;
    size_t i;
    size_t fixed = decl->params.count;
    int variadic = 0;
    if (fixed > 0) {
        const FreyaMacroParam *last =
            (const FreyaMacroParam *)freya_vec_get(&decl->params,
                                                   fixed - 1);
        variadic = last->is_variadic;
        if (variadic) {
            fixed--;
        }
    }
    for (i = 0; i < decl->body_count && !emit->failed; i++) {
        const FreyaToken *token = &body[i];
        size_t p;
        int spliced = 0;
        if (token->kind == FREYA_TOK_IDENT && token->text != NULL &&
            !(i > 0 && body[i - 1].kind == FREYA_TOK_DOT) &&
            !(i + 1 < decl->body_count &&
              body[i + 1].kind == FREYA_TOK_COLON && i > 0 &&
              (body[i - 1].kind == FREYA_TOK_LBRACE ||
               body[i - 1].kind == FREYA_TOK_COMMA))) {
            for (p = 0; p < decl->params.count; p++) {
                const FreyaMacroParam *param =
                    (const FreyaMacroParam *)freya_vec_get(
                        &decl->params, p);
                size_t a;
                if (param->fragment_kind == NULL ||
                    strcmp(param->name, token->text) != 0) {
                    continue;
                }
                if (param->is_variadic) {
                    /* A variadic fragment parameter splices as
                       an array literal of its arguments. */
                    emit_token(emit, synth_token(FREYA_TOK_LBRACKET,
                                                 NULL, span, origin));
                    for (a = fixed; a < arg_count; a++) {
                        size_t k;
                        if (a > fixed) {
                            emit_token(emit, synth_token(
                                                 FREYA_TOK_COMMA,
                                                 NULL, span, origin));
                        }
                        for (k = 0; k < args[a].count; k++) {
                            emit_token(emit, args[a].tokens[k]);
                        }
                    }
                    emit_token(emit, synth_token(FREYA_TOK_RBRACKET,
                                                 NULL, span, origin));
                } else {
                    size_t k;
                    for (k = 0; k < args[p].count; k++) {
                        emit_token(emit, args[p].tokens[k]);
                    }
                }
                spliced = 1;
                break;
            }
        }
        if (!spliced) {
            FreyaToken copy = *token;
            copy.span.macro_origin = origin;
            emit_token(emit, copy);
        }
    }
    (void)expand;
}

/* Expands one template invocation into emitted tokens. */
static int expand_template(Expand *expand,
                           const FreyaMacroDecl *decl,
                           const FreyaToken *input,
                           size_t input_count, FreyaSpan span,
                           MacroContext context, Emit *emit,
                           int origin) {
    MacroArg args[64];
    size_t arg_count;
    size_t fixed = decl->params.count;
    size_t i;
    int variadic = 0;
    int has_typed = 0;
    int returns_value = decl->return_type != NULL &&
                        decl->return_type->kind != FREYA_TYPE_VOID;
    memset(emit, 0, sizeof *emit);
    arg_count = split_macro_args(input, input_count, args, 64, emit);
    if (arg_count == (size_t)-1) {
        return 0;
    }
    if (fixed > 0) {
        const FreyaMacroParam *last =
            (const FreyaMacroParam *)freya_vec_get(&decl->params,
                                                   fixed - 1);
        variadic = last->is_variadic;
        if (variadic) {
            fixed--;
        }
    }
    if (arg_count < fixed || (!variadic && arg_count > fixed)) {
        emit->failed = 1;
        snprintf(emit->message, sizeof emit->message,
                 "template '%s' expects %s%zu argument(s), got %zu",
                 decl->name, variadic ? "at least " : "", fixed,
                 arg_count);
        return 0;
    }
    for (i = 0; i < decl->params.count; i++) {
        const FreyaMacroParam *param =
            (const FreyaMacroParam *)freya_vec_get(&decl->params, i);
        if (param->fragment_kind == NULL) {
            has_typed = 1;
        }
        if (param->fragment_kind != NULL &&
            strcmp(param->fragment_kind, "ast") != 0) {
            size_t begin = param->is_variadic ? fixed : i;
            size_t end = param->is_variadic ? arg_count : i + 1;
            size_t a;
            for (a = begin; a < end; a++) {
                if (!fragment_arg_valid(expand,
                                        param->fragment_kind,
                                        args[a])) {
                    emit->failed = 1;
                    snprintf(emit->message, sizeof emit->message,
                             "argument for template parameter '%s' "
                             "is not a valid %s",
                             param->name, param->fragment_kind);
                    return 0;
                }
            }
        }
    }
    /* The body must not rebind a parameter name: substitution
       is by name, so a shadowing binding would be ambiguous. */
    {
        const FreyaToken *body = (const FreyaToken *)decl->body;
        for (i = 0; i + 1 < decl->body_count; i++) {
            if ((body[i].kind == FREYA_TOK_LET ||
                 body[i].kind == FREYA_TOK_VAR ||
                 body[i].kind == FREYA_TOK_FOR) &&
                body[i + 1].kind == FREYA_TOK_IDENT) {
                size_t p;
                for (p = 0; p < decl->params.count; p++) {
                    const FreyaMacroParam *param =
                        (const FreyaMacroParam *)freya_vec_get(
                            &decl->params, p);
                    if (strcmp(param->name, body[i + 1].text) == 0) {
                        emit->failed = 1;
                        snprintf(emit->message, sizeof emit->message,
                                 "template body rebinds parameter "
                                 "'%s'; rename the local",
                                 param->name);
                        return 0;
                    }
                }
            }
        }
    }
    if (context == MACRO_CTX_EXPR && !returns_value) {
        emit->failed = 1;
        snprintf(emit->message, sizeof emit->message,
                 "template '%s' returns no value; invoke it in "
                 "statement position or declare a return type",
                 decl->name);
        return 0;
    }
    if ((context == MACRO_CTX_ITEM || context == MACRO_CTX_TYPE ||
         context == MACRO_CTX_PATTERN) &&
        has_typed) {
        emit->failed = 1;
        snprintf(emit->message, sizeof emit->message,
                 "template '%s' has typed parameters, which have "
                 "no value in this position; use fragment "
                 "parameters here",
                 decl->name);
        return 0;
    }
    if (context == MACRO_CTX_EXPR ||
        (context == MACRO_CTX_STMT && returns_value)) {
        /* Value template: an immediately applied lambda binds
           typed parameters once, type-checks them, and gives
           the body its own scope; return yields the value. */
        size_t typed_index = 0;
        emit_token(emit, synth_token(FREYA_TOK_LPAREN, NULL, span, origin));
        emit_token(emit, synth_token(FREYA_TOK_FN, NULL, span, origin));
        emit_token(emit, synth_token(FREYA_TOK_LPAREN, NULL, span, origin));
        for (i = 0; i < decl->params.count; i++) {
            const FreyaMacroParam *param =
                (const FreyaMacroParam *)freya_vec_get(&decl->params,
                                                       i);
            if (param->fragment_kind != NULL) {
                continue;
            }
            if (typed_index++ > 0) {
                emit_token(emit, synth_token(FREYA_TOK_COMMA, NULL, span, origin));
            }
            emit_token(emit, synth_token(FREYA_TOK_IDENT, param->name,
                                         span, origin));
            emit_token(emit, synth_token(FREYA_TOK_COLON, NULL, span, origin));
            emit_type_tokens(emit, param->type, span, origin);
            if (param->is_variadic) {
                emit_token(emit, synth_token(FREYA_TOK_LBRACKET, NULL, span, origin));
                emit_token(emit, synth_token(FREYA_TOK_RBRACKET, NULL, span, origin));
            }
        }
        emit_token(emit, synth_token(FREYA_TOK_RPAREN, NULL, span, origin));
        emit_token(emit, synth_token(FREYA_TOK_ARROW, NULL, span, origin));
        emit_type_tokens(emit, decl->return_type, span, origin);
        emit_token(emit, synth_token(FREYA_TOK_COLON, NULL, span, origin));
        emit_token(emit, synth_token(FREYA_TOK_NEWLINE, NULL, span, origin));
        emit_template_body(expand, decl, args, arg_count, emit, span,
                           origin);
        emit_token(emit, synth_token(FREYA_TOK_NEWLINE, NULL, span, origin));
        emit_token(emit, synth_token(FREYA_TOK_END, NULL, span, origin));
        emit_token(emit, synth_token(FREYA_TOK_RPAREN, NULL, span, origin));
        emit_token(emit, synth_token(FREYA_TOK_LPAREN, NULL, span, origin));
        typed_index = 0;
        for (i = 0; i < decl->params.count; i++) {
            const FreyaMacroParam *param =
                (const FreyaMacroParam *)freya_vec_get(&decl->params,
                                                       i);
            size_t a;
            size_t k;
            if (param->fragment_kind != NULL) {
                continue;
            }
            if (typed_index++ > 0) {
                emit_token(emit, synth_token(FREYA_TOK_COMMA, NULL, span, origin));
            }
            if (param->is_variadic) {
                emit_token(emit, synth_token(FREYA_TOK_LBRACKET, NULL, span, origin));
                for (a = fixed; a < arg_count; a++) {
                    if (a > fixed) {
                        emit_token(emit, synth_token(FREYA_TOK_COMMA, NULL, span, origin));
                    }
                    for (k = 0; k < args[a].count; k++) {
                        emit_token(emit, args[a].tokens[k]);
                    }
                }
                emit_token(emit, synth_token(FREYA_TOK_RBRACKET, NULL, span, origin));
            } else {
                for (k = 0; k < args[i].count; k++) {
                    emit_token(emit, args[i].tokens[k]);
                }
            }
        }
        emit_token(emit, synth_token(FREYA_TOK_RPAREN, NULL, span, origin));
        return !emit->failed;
    }
    if (context == MACRO_CTX_STMT && has_typed) {
        /* Statement template with typed parameters: bind each
           once with a hygienic let, then splice the body so
           return, break, and continue keep caller meaning. */
        for (i = 0; i < decl->params.count; i++) {
            const FreyaMacroParam *param =
                (const FreyaMacroParam *)freya_vec_get(&decl->params,
                                                       i);
            size_t a;
            size_t k;
            if (param->fragment_kind != NULL) {
                continue;
            }
            emit_token(emit, synth_token(FREYA_TOK_LET, NULL, span, origin));
            emit_token(emit, synth_token(FREYA_TOK_IDENT, param->name,
                                         span, origin));
            emit_token(emit, synth_token(FREYA_TOK_COLON, NULL, span, origin));
            emit_type_tokens(emit, param->type, span, origin);
            if (param->is_variadic) {
                emit_token(emit, synth_token(FREYA_TOK_LBRACKET, NULL, span, origin));
                emit_token(emit, synth_token(FREYA_TOK_RBRACKET, NULL, span, origin));
            }
            emit_token(emit, synth_token(FREYA_TOK_ASSIGN, NULL, span, origin));
            if (param->is_variadic) {
                emit_token(emit, synth_token(FREYA_TOK_LBRACKET, NULL, span, origin));
                for (a = fixed; a < arg_count; a++) {
                    if (a > fixed) {
                        emit_token(emit, synth_token(FREYA_TOK_COMMA, NULL, span, origin));
                    }
                    for (k = 0; k < args[a].count; k++) {
                        emit_token(emit, args[a].tokens[k]);
                    }
                }
                emit_token(emit, synth_token(FREYA_TOK_RBRACKET, NULL, span, origin));
            } else {
                for (k = 0; k < args[i].count; k++) {
                    emit_token(emit, args[i].tokens[k]);
                }
            }
            emit_token(emit, synth_token(FREYA_TOK_NEWLINE, NULL, span, origin));
        }
    }
    emit_template_body(expand, decl, args, arg_count, emit, span,
                       origin);
    return !emit->failed;
}

static const FreyaMacroDecl *find_macro(Expand *expand,
                                        const char *name) {
    size_t i;
    for (i = 0; i < expand->registry->macros.count; i++) {
        const FreyaMacroDecl *decl =
            (const FreyaMacroDecl *)freya_vec_get(
                &expand->registry->macros, i);
        if (strcmp(decl->name, name) == 0) {
            return decl;
        }
    }
    /* A macro generated by an item macro in this module is
       usable in this module under its written name. */
    if (expand->program != expand->registry) {
        for (i = 0; i < expand->program->macros.count; i++) {
            const FreyaMacroDecl *decl =
                (const FreyaMacroDecl *)freya_vec_get(
                    &expand->program->macros, i);
            if (strcmp(decl->name, name) == 0) {
                return decl;
            }
        }
    }
    return NULL;
}

static const char *display_name(const char *qualified) {
    const char *dot = strrchr(qualified, '.');
    return dot == NULL ? qualified : dot + 1;
}

static void expand_diag(Expand *expand, FreyaSpan span,
                        const char *format, const char *argument) {
    freya_diag_add(expand->arena, expand->diags, span, format,
                   argument);
    expand->failed = 1;
}

static void expand_diag_detail(Expand *expand, FreyaSpan span,
                               const char *name,
                               const char *detail) {
    freya_diag_add(expand->arena, expand->diags, span,
                   "in macro '%s': %s", display_name(name), detail);
    expand->failed = 1;
}

/* Expands one invocation into emitted tokens. Returns 1 on a
   rule match; diagnostics are recorded and 0 returned on an
   unknown macro, no matching rule, or a malformed rule. */
static int expand_invocation(Expand *expand, const char *alias,
                             const char *written_name,
                             const FreyaToken *input,
                             size_t input_count, FreyaSpan span,
                             MacroContext context, Emit *emit,
                             int *origin_out) {
    const char *name = written_name;
    const FreyaMacroDecl *decl;
    if (expand->resolver != NULL) {
        name = expand->resolver(expand->resolver_context, alias,
                                written_name, span);
        if (name == NULL) {
            expand->failed = 1;
            return 0;
        }
    }
    decl = find_macro(expand, name);
    size_t rule_index;
    if (decl == NULL) {
        expand_diag(expand, span, "unknown macro '%s'",
                    display_name(name));
        return 0;
    }
    if (input_count > FREYA_MACRO_MAX_INPUT_TOKENS) {
        expand_diag(expand, span,
                    "macro '%s' invocation has too many tokens",
                    display_name(name));
        return 0;
    }
    if (decl->kind == FREYA_MACRO_TEMPLATE) {
        int origin = expand->next_origin++;
        *origin_out = origin;
        if (!expand_template(expand, decl, input, input_count, span,
                             context, emit, origin)) {
            expand_diag_detail(expand, span, name, emit->message);
            free(emit->tokens);
            emit->tokens = NULL;
            return 0;
        }
        return 1;
    }
    if (decl->kind == FREYA_MACRO_AST) {
        int origin = expand->next_origin++;
        *origin_out = origin;
        memset(emit, 0, sizeof *emit);
        if (macro_evaluator == NULL) {
            expand_diag_detail(
                expand, span, name,
                "AST macro evaluation is not registered in this "
                "embedder; load the program through the module "
                "loader or register freya_set_macro_evaluator");
            return 0;
        }
        if (!macro_evaluator(expand->arena, decl, expand->registry,
                             input, input_count, span, origin,
                             expand->diags, &emit->tokens,
                             &emit->count)) {
            expand->failed = 1;
            free(emit->tokens);
            emit->tokens = NULL;
            return 0;
        }
        emit->capacity = emit->count;
        return 1;
    }
    for (rule_index = 0; rule_index < decl->rules.count;
         rule_index++) {
        const FreyaMacroRule *rule =
            (const FreyaMacroRule *)freya_vec_get(&decl->rules,
                                                 rule_index);
        Matcher matcher;
        EndContext end;
        int matched;
        memset(&matcher, 0, sizeof matcher);
        matcher.arena = expand->arena;
        end.input_end = input_count;
        matched = match_seq(
            &matcher, (const FreyaToken *)rule->matcher, 0,
            rule->matcher_count, input, 0, input_count, end_cont,
            &end);
        if (matcher.failed) {
            expand_diag_detail(expand, rule->span, name,
                               matcher.message);
            free(matcher.bindings);
            return 0;
        }
        if (!matched) {
            size_t i;
            for (i = 0; i < matcher.binding_count; i++) {
                free(matcher.bindings[i].captures);
            }
            free(matcher.bindings);
            continue;
        }
        {
            size_t path[FREYA_MACRO_MAX_REP_DEPTH];
            int origin = expand->next_origin++;
            memset(path, 0, sizeof path);
            memset(emit, 0, sizeof *emit);
            emit_seq(emit, &matcher,
                     (const FreyaToken *)rule->transcriber, 0,
                     rule->transcriber_count, path, 0, origin);
            *origin_out = origin;
            {
                size_t i;
                for (i = 0; i < matcher.binding_count; i++) {
                    free(matcher.bindings[i].captures);
                }
                free(matcher.bindings);
            }
            if (emit->failed) {
                expand_diag_detail(expand, span, name,
                                   emit->message);
                free(emit->tokens);
                emit->tokens = NULL;
                return 0;
            }
            return 1;
        }
    }
    expand_diag(expand, span,
                "no rule of macro '%s' matches this invocation",
                display_name(name));
    return 0;
}

static void expand_expr(Expand *expand, FreyaExpr **slot, int depth);
static void expand_stmts(Expand *expand, FreyaVec *body, int depth);
static void expand_stmt(Expand *expand, FreyaStmt *stmt, int depth);


static void expand_type(Expand *expand, FreyaType **slot, int depth);
static void expand_pattern(Expand *expand, FreyaPattern **slot,
                           int depth);

static void expand_type(Expand *expand, FreyaType **slot, int depth) {
    FreyaType *type = *slot;
    size_t i;
    if (type == NULL || expand->failed) {
        return;
    }
    if (type->kind == FREYA_TYPE_MACRO) {
        Emit emit;
        int origin = 0;
        FreyaType *expanded;
        FreyaDiagList scratch;
        if (depth >= FREYA_MACRO_MAX_DEPTH) {
            expand_diag(expand, type->span,
                        "macro '%s' expansion nested too deeply "
                        "(recursive macro?)",
                        display_name(type->macro_name));
            return;
        }
        if (!expand_invocation(
                expand, type->macro_module_alias, type->macro_name,
                (const FreyaToken *)type->macro_tokens,
                type->macro_token_count, type->span, MACRO_CTX_TYPE,
                &emit, &origin)) {
            return;
        }
        freya_diag_init(&scratch);
        expanded = freya_parse_type_tokens(expand->arena, emit.tokens,
                                           emit.count, &scratch);
        if (expanded == NULL) {
            expand_diag(expand, type->span,
                        "expansion of macro '%s' is not a valid type",
                        display_name(type->macro_name));
            free(emit.tokens);
            return;
        }
        free(emit.tokens);
        *slot = expanded;
        expand_type(expand, slot, depth + 1);
        return;
    }
    expand_type(expand, &type->elem, depth);
    expand_type(expand, &type->return_type, depth);
    for (i = 0; i < type->type_args.count; i++) {
        expand_type(expand,
                    (FreyaType **)freya_vec_get(&type->type_args, i),
                    depth);
    }
    for (i = 0; i < type->params.count; i++) {
        expand_type(expand,
                    (FreyaType **)freya_vec_get(&type->params, i),
                    depth);
    }
}

static void expand_pattern(Expand *expand, FreyaPattern **slot,
                           int depth) {
    FreyaPattern *pattern = *slot;
    size_t i;
    if (pattern == NULL || expand->failed) {
        return;
    }
    if (pattern->kind == FREYA_PATTERN_MACRO) {
        Emit emit;
        int origin = 0;
        FreyaPattern *expanded;
        FreyaDiagList scratch;
        if (depth >= FREYA_MACRO_MAX_DEPTH) {
            expand_diag(expand, pattern->span,
                        "macro '%s' expansion nested too deeply "
                        "(recursive macro?)",
                        display_name(pattern->name));
            return;
        }
        if (!expand_invocation(
                expand, pattern->module_alias, pattern->name,
                (const FreyaToken *)pattern->macro_tokens,
                pattern->macro_token_count, pattern->span,
                MACRO_CTX_PATTERN, &emit, &origin)) {
            return;
        }
        freya_diag_init(&scratch);
        expanded = freya_parse_pattern_tokens(
            expand->arena, emit.tokens, emit.count, &scratch);
        if (expanded == NULL) {
            expand_diag(expand, pattern->span,
                        "expansion of macro '%s' is not a valid "
                        "pattern",
                        display_name(pattern->name));
            free(emit.tokens);
            return;
        }
        free(emit.tokens);
        /* Pattern bindings the macro introduced are hygienic,
           exactly as in expression position. */
        {
            FreyaVec body;
            FreyaStmt *holder;
            freya_vec_init(&body, sizeof(FreyaStmt *));
            holder = (FreyaStmt *)freya_arena_alloc(
                expand->arena, sizeof *holder);
            memset(holder, 0, sizeof *holder);
            holder->kind = FREYA_STMT_MATCH;
            freya_vec_init(&holder->branches, sizeof(FreyaBranch));
            freya_vec_init(&holder->body, sizeof(FreyaStmt *));
            freya_vec_init(&holder->arms, sizeof(FreyaMatchArm));
            freya_vec_init(&holder->type_args, sizeof(FreyaType *));
            freya_vec_init(&holder->bindings, sizeof(FreyaBinding));
            {
                FreyaMatchArm arm;
                memset(&arm, 0, sizeof arm);
                arm.pattern = expanded;
                freya_vec_init(&arm.body, sizeof(FreyaStmt *));
                FREYA_VEC_PUSH(expand->arena, &holder->arms,
                               FreyaMatchArm, arm);
            }
            FREYA_VEC_PUSH(expand->arena, &body, FreyaStmt *, holder);
            apply_hygiene(expand, origin, NULL, &body);
        }
        *slot = expanded;
        expand_pattern(expand, slot, depth + 1);
        return;
    }
    expand_pattern(expand, &pattern->sub, depth);
    for (i = 0; i < pattern->fields.count; i++) {
        FreyaPatternField *field = (FreyaPatternField *)freya_vec_get(
            &pattern->fields, i);
        expand_pattern(expand, &field->pattern, depth);
    }
    for (i = 0; i < pattern->elems.count; i++) {
        expand_pattern(
            expand,
            (FreyaPattern **)freya_vec_get(&pattern->elems, i),
            depth);
    }
}

static void expand_arms(Expand *expand, FreyaVec *arms, int depth) {
    size_t i;
    for (i = 0; i < arms->count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(arms, i);
        expand_pattern(expand, &arm->pattern, depth);
        expand_expr(expand, &arm->guard, depth);
        expand_expr(expand, &arm->value, depth);
        expand_stmts(expand, &arm->body, depth);
    }
}

static void expand_expr(Expand *expand, FreyaExpr **slot, int depth) {
    FreyaExpr *expr = *slot;
    size_t i;
    if (expr == NULL || expand->failed) {
        return;
    }
    if (expr->kind == FREYA_EXPR_MACRO_CALL) {
        Emit emit;
        int origin = 0;
        FreyaExpr *expanded;
        FreyaDiagList scratch;
        if (depth >= FREYA_MACRO_MAX_DEPTH) {
            expand_diag(expand, expr->span,
                        "macro '%s' expansion nested too deeply "
                        "(recursive macro?)",
                        display_name(expr->text));
            return;
        }
        if (!expand_invocation(
                expand, expr->module_alias, expr->text,
                (const FreyaToken *)expr->macro_tokens,
                expr->macro_token_count, expr->span, MACRO_CTX_EXPR,
                &emit, &origin)) {
            return;
        }
        freya_diag_init(&scratch);
        expanded = freya_parse_expr_tokens(expand->arena, emit.tokens,
                                           emit.count, &scratch);
        if (expanded == NULL) {
            expand_diag(expand, expr->span,
                        "expansion of macro '%s' is not a valid "
                        "expression",
                        display_name(expr->text));
            if (scratch.items.count > 0) {
                FreyaDiag *diag = (FreyaDiag *)freya_vec_get(
                    &scratch.items, 0);
                freya_diag_add(expand->arena, expand->diags,
                               diag->span, "%s", diag->message);
            }
            free(emit.tokens);
            return;
        }
        free(emit.tokens);
        apply_hygiene(expand, origin, expanded, NULL);
        *slot = expanded;
        expand_expr(expand, slot, depth + 1);
        return;
    }
    expand_expr(expand, &expr->left, depth);
    expand_expr(expand, &expr->right, depth);
    for (i = 0; i < expr->type_args.count; i++) {
        expand_type(expand,
                    (FreyaType **)freya_vec_get(&expr->type_args, i),
                    depth);
    }
    for (i = 0; i < expr->args.count; i++) {
        expand_expr(expand,
                    (FreyaExpr **)freya_vec_get(&expr->args, i),
                    depth);
    }
    for (i = 0; i < expr->fields.count; i++) {
        FreyaFieldInit *field =
            (FreyaFieldInit *)freya_vec_get(&expr->fields, i);
        expand_expr(expand, &field->value, depth);
    }
    expand_arms(expand, &expr->arms, depth);
    if (expr->lambda != NULL) {
        for (i = 0; i < expr->lambda->params.count; i++) {
            FreyaParam *param = (FreyaParam *)freya_vec_get(
                &expr->lambda->params, i);
            expand_type(expand, &param->type, depth);
            expand_expr(expand, &param->default_value, depth);
        }
        expand_type(expand, &expr->lambda->return_type, depth);
        expand_stmts(expand, &expr->lambda->body, depth);
    }
}

static void expand_stmt(Expand *expand, FreyaStmt *stmt, int depth) {
    size_t i;
    if (stmt == NULL || expand->failed) {
        return;
    }
    expand_type(expand, &stmt->declared, depth);
    for (i = 0; i < stmt->bindings.count; i++) {
        FreyaBinding *binding =
            (FreyaBinding *)freya_vec_get(&stmt->bindings, i);
        expand_type(expand, &binding->type, depth);
    }
    for (i = 0; i < stmt->type_args.count; i++) {
        expand_type(expand,
                    (FreyaType **)freya_vec_get(&stmt->type_args, i),
                    depth);
    }
    expand_expr(expand, &stmt->expr, depth);
    expand_expr(expand, &stmt->target, depth);
    expand_expr(expand, &stmt->range_end, depth);
    for (i = 0; i < stmt->branches.count; i++) {
        FreyaBranch *branch =
            (FreyaBranch *)freya_vec_get(&stmt->branches, i);
        expand_expr(expand, &branch->condition, depth);
        expand_stmts(expand, &branch->body, depth);
    }
    expand_stmts(expand, &stmt->body, depth);
    expand_arms(expand, &stmt->arms, depth);
}

static void expand_stmts(Expand *expand, FreyaVec *body, int depth) {
    FreyaVec rebuilt;
    size_t i;
    freya_vec_init(&rebuilt, sizeof(FreyaStmt *));
    for (i = 0; i < body->count && !expand->failed; i++) {
        FreyaStmt *stmt = *(FreyaStmt **)freya_vec_get(body, i);
        if (stmt->kind != FREYA_STMT_MACRO_CALL) {
            expand_stmt(expand, stmt, depth);
            FREYA_VEC_PUSH(expand->arena, &rebuilt, FreyaStmt *,
                           stmt);
            continue;
        }
        {
            Emit emit;
            int origin = 0;
            FreyaVec expanded_body;
            FreyaDiagList scratch;
            if (depth >= FREYA_MACRO_MAX_DEPTH) {
                expand_diag(expand, stmt->span,
                            "macro '%s' expansion nested too "
                            "deeply (recursive macro?)",
                            display_name(stmt->name));
                break;
            }
            if (!expand_invocation(
                    expand, stmt->macro_module_alias, stmt->name,
                    (const FreyaToken *)stmt->macro_tokens,
                    stmt->macro_token_count, stmt->span,
                    MACRO_CTX_STMT, &emit, &origin)) {
                break;
            }
            freya_diag_init(&scratch);
            if (!freya_parse_stmts_tokens(expand->arena, emit.tokens,
                                          emit.count, &scratch,
                                          &expanded_body)) {
                /* An expression transcriber in statement position
                   becomes an expression statement. */
                FreyaExpr *expr = freya_parse_expr_tokens(
                    expand->arena, emit.tokens, emit.count,
                    &scratch);
                if (expr == NULL) {
                    expand_diag(expand, stmt->span,
                                "expansion of macro '%s' is not "
                                "valid statements",
                                display_name(stmt->name));
                    if (scratch.items.count > 0) {
                        FreyaDiag *diag = (FreyaDiag *)freya_vec_get(
                            &scratch.items, 0);
                        freya_diag_add(expand->arena, expand->diags,
                                       diag->span, "%s",
                                       diag->message);
                    }
                    free(emit.tokens);
                    break;
                }
                freya_vec_init(&expanded_body, sizeof(FreyaStmt *));
                {
                    FreyaStmt *expr_stmt = (FreyaStmt *)
                        freya_arena_alloc(expand->arena,
                                          sizeof *expr_stmt);
                    memset(expr_stmt, 0, sizeof *expr_stmt);
                    expr_stmt->kind = FREYA_STMT_EXPR;
                    expr_stmt->span = stmt->span;
                    expr_stmt->expr = expr;
                    freya_vec_init(&expr_stmt->branches,
                                   sizeof(FreyaBranch));
                    freya_vec_init(&expr_stmt->body,
                                   sizeof(FreyaStmt *));
                    freya_vec_init(&expr_stmt->arms,
                                   sizeof(FreyaMatchArm));
                    freya_vec_init(&expr_stmt->type_args,
                                   sizeof(FreyaType *));
                    freya_vec_init(&expr_stmt->bindings,
                                   sizeof(FreyaBinding));
                    FREYA_VEC_PUSH(expand->arena, &expanded_body,
                                   FreyaStmt *, expr_stmt);
                }
            }
            free(emit.tokens);
            apply_hygiene(expand, origin, NULL, &expanded_body);
            expand_stmts(expand, &expanded_body, depth + 1);
            {
                size_t j;
                for (j = 0; j < expanded_body.count; j++) {
                    FREYA_VEC_PUSH(
                        expand->arena, &rebuilt, FreyaStmt *,
                        *(FreyaStmt **)freya_vec_get(&expanded_body,
                                                     j));
                }
            }
        }
    }
    *body = rebuilt;
}

static void expand_function(Expand *expand, FreyaFunction *function) {
    size_t i;
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        expand_type(expand, &param->type, 0);
        expand_expr(expand, &param->default_value, 0);
    }
    expand_type(expand, &function->return_type, 0);
    expand_stmts(expand, &function->body, 0);
}

/* Merges declarations an item macro generated into the host
   program. Imports and use bindings cannot be generated: a
   macro must not smuggle module structure past the loader. */
static void merge_generated_items(Expand *expand,
                                  FreyaProgram *generated,
                                  FreyaSpan span, int origin) {
    FreyaProgram *program = expand->program;
    size_t i;
    size_t j;
    if (generated->imports.count > 0 || generated->uses.count > 0) {
        expand_diag(expand, span,
                    "macro '%s' expansion may not declare imports "
                    "or use bindings",
                    "item");
        return;
    }
    for (i = 0; i < generated->functions.count; i++) {
        FreyaFunction *function = (FreyaFunction *)freya_vec_get(
            &generated->functions, i);
        apply_hygiene(expand, origin, NULL, &function->body);
        FREYA_VEC_PUSH(expand->arena, &program->functions,
                       FreyaFunction, *function);
    }
    for (i = 0; i < generated->structs.count; i++) {
        FREYA_VEC_PUSH(expand->arena, &program->structs,
                       FreyaStructDecl,
                       *(FreyaStructDecl *)freya_vec_get(
                           &generated->structs, i));
    }
    for (i = 0; i < generated->enums.count; i++) {
        FREYA_VEC_PUSH(expand->arena, &program->enums, FreyaEnumDecl,
                       *(FreyaEnumDecl *)freya_vec_get(
                           &generated->enums, i));
    }
    for (i = 0; i < generated->impls.count; i++) {
        FreyaImplDecl *impl = (FreyaImplDecl *)freya_vec_get(
            &generated->impls, i);
        for (j = 0; j < impl->methods.count; j++) {
            FreyaFunction *method = (FreyaFunction *)freya_vec_get(
                &impl->methods, j);
            apply_hygiene(expand, origin, NULL, &method->body);
        }
        FREYA_VEC_PUSH(expand->arena, &program->impls, FreyaImplDecl,
                       *impl);
    }
    for (i = 0; i < generated->traits.count; i++) {
        FREYA_VEC_PUSH(expand->arena, &program->traits,
                       FreyaTraitDecl,
                       *(FreyaTraitDecl *)freya_vec_get(
                           &generated->traits, i));
    }
    for (i = 0; i < generated->aliases.count; i++) {
        FREYA_VEC_PUSH(expand->arena, &program->aliases,
                       FreyaAliasDecl,
                       *(FreyaAliasDecl *)freya_vec_get(
                           &generated->aliases, i));
    }
    for (i = 0; i < generated->constants.count; i++) {
        FREYA_VEC_PUSH(expand->arena, &program->constants,
                       FreyaConstDecl,
                       *(FreyaConstDecl *)freya_vec_get(
                           &generated->constants, i));
    }
    for (i = 0; i < generated->macros.count; i++) {
        FREYA_VEC_PUSH(expand->arena, &program->macros,
                       FreyaMacroDecl,
                       *(FreyaMacroDecl *)freya_vec_get(
                           &generated->macros, i));
    }
    for (i = 0; i < generated->comptime_functions.count; i++) {
        FREYA_VEC_PUSH(expand->arena, &program->comptime_functions,
                       FreyaComptimeDecl,
                       *(FreyaComptimeDecl *)freya_vec_get(
                           &generated->comptime_functions, i));
    }
    for (i = 0; i < generated->item_macros.count; i++) {
        FreyaItemMacro *item = (FreyaItemMacro *)freya_vec_get(
            &generated->item_macros, i);
        item->depth++;
        FREYA_VEC_PUSH(expand->arena, &program->item_macros,
                       FreyaItemMacro, *item);
    }
}

static void expand_item_macros(Expand *expand) {
    size_t at = 0;
    while (at < expand->program->item_macros.count &&
           !expand->failed) {
        FreyaItemMacro item = *(FreyaItemMacro *)freya_vec_get(
            &expand->program->item_macros, at++);
        Emit emit;
        int origin = 0;
        FreyaProgram generated;
        FreyaDiagList scratch;
        if (item.depth >= FREYA_MACRO_MAX_DEPTH) {
            expand_diag(expand, item.span,
                        "macro '%s' expansion nested too deeply "
                        "(recursive macro?)",
                        display_name(item.name));
            return;
        }
        if (!expand_invocation(
                expand, item.module_alias, item.name,
                (const FreyaToken *)item.tokens, item.token_count,
                item.span, MACRO_CTX_ITEM, &emit, &origin)) {
            return;
        }
        freya_diag_init(&scratch);
        if (!freya_parse_items_tokens(expand->arena, emit.tokens,
                                      emit.count, &scratch,
                                      &generated)) {
            expand_diag(expand, item.span,
                        "expansion of macro '%s' is not valid "
                        "declarations",
                        display_name(item.name));
            if (scratch.items.count > 0) {
                FreyaDiag *diag = (FreyaDiag *)freya_vec_get(
                    &scratch.items, 0);
                freya_diag_add(expand->arena, expand->diags,
                               diag->span, "%s", diag->message);
            }
            free(emit.tokens);
            return;
        }
        free(emit.tokens);
        merge_generated_items(expand, &generated, item.span, origin);
    }
    expand->program->item_macros.count = 0;
}

int freya_expand_macros_with(FreyaArena *arena, FreyaProgram *program,
                             FreyaProgram *registry,
                             FreyaMacroResolver resolver,
                             void *resolver_context,
                             FreyaDiagList *diags) {
    Expand expand;
    size_t i;
    size_t j;
    memset(&expand, 0, sizeof expand);
    expand.arena = arena;
    expand.program = program;
    expand.registry = registry;
    expand.resolver = resolver;
    expand.resolver_context = resolver_context;
    expand.diags = diags;
    expand.next_origin = 1;
    expand_item_macros(&expand);
    for (i = 0; i < program->aliases.count && !expand.failed; i++) {
        FreyaAliasDecl *decl =
            (FreyaAliasDecl *)freya_vec_get(&program->aliases, i);
        expand_type(&expand, &decl->type, 0);
    }
    for (i = 0; i < program->structs.count && !expand.failed; i++) {
        FreyaStructDecl *decl =
            (FreyaStructDecl *)freya_vec_get(&program->structs, i);
        for (j = 0; j < decl->fields.count && !expand.failed; j++) {
            FreyaStructField *field = (FreyaStructField *)
                freya_vec_get(&decl->fields, j);
            expand_type(&expand, &field->type, 0);
        }
    }
    for (i = 0; i < program->enums.count && !expand.failed; i++) {
        FreyaEnumDecl *decl =
            (FreyaEnumDecl *)freya_vec_get(&program->enums, i);
        for (j = 0; j < decl->variants.count && !expand.failed; j++) {
            FreyaEnumVariant *variant = (FreyaEnumVariant *)
                freya_vec_get(&decl->variants, j);
            expand_type(&expand, &variant->payload, 0);
        }
    }
    for (i = 0; i < program->impls.count && !expand.failed; i++) {
        FreyaImplDecl *impl =
            (FreyaImplDecl *)freya_vec_get(&program->impls, i);
        expand_type(&expand, &impl->receiver, 0);
        for (j = 0; j < impl->trait_args.count && !expand.failed;
             j++) {
            expand_type(&expand,
                        (FreyaType **)freya_vec_get(
                            &impl->trait_args, j),
                        0);
        }
    }
    for (i = 0; i < program->functions.count && !expand.failed;
         i++) {
        expand_function(
            &expand,
            (FreyaFunction *)freya_vec_get(&program->functions, i));
    }
    for (i = 0; i < program->impls.count && !expand.failed; i++) {
        FreyaImplDecl *impl =
            (FreyaImplDecl *)freya_vec_get(&program->impls, i);
        for (j = 0; j < impl->methods.count && !expand.failed;
             j++) {
            expand_function(
                &expand,
                (FreyaFunction *)freya_vec_get(&impl->methods, j));
        }
    }
    for (i = 0; i < program->traits.count && !expand.failed; i++) {
        FreyaTraitDecl *trait =
            (FreyaTraitDecl *)freya_vec_get(&program->traits, i);
        for (j = 0; j < trait->methods.count && !expand.failed;
             j++) {
            expand_function(
                &expand,
                (FreyaFunction *)freya_vec_get(&trait->methods, j));
        }
    }
    for (i = 0; i < program->constants.count && !expand.failed;
         i++) {
        FreyaConstDecl *decl = (FreyaConstDecl *)freya_vec_get(
            &program->constants, i);
        expand_type(&expand, &decl->type, 0);
        expand_expr(&expand, &decl->value, 0);
    }
    return !expand.failed;
}

int freya_expand_macros(FreyaArena *arena, FreyaProgram *program,
                        FreyaDiagList *diags) {
    return freya_expand_macros_with(arena, program, program, NULL,
                                    NULL, diags);
}
