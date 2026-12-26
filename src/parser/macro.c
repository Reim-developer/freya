#include "parser/macro_internal.h"

/* Rule matcher and transcriber emission. See
   macro_internal.h for the expansion model. */

int freya_macro_is_open(FreyaTokenKind kind) {
    return kind == FREYA_TOK_LPAREN || kind == FREYA_TOK_LBRACKET ||
           kind == FREYA_TOK_LBRACE;
}

int freya_macro_is_close(FreyaTokenKind kind) {
    return kind == FREYA_TOK_RPAREN || kind == FREYA_TOK_RBRACKET ||
           kind == FREYA_TOK_RBRACE;
}

/* Index just past the balanced group opening at pos, or end. */
size_t freya_macro_group_end(const FreyaToken *tokens, size_t pos,
                        size_t end) {
    size_t depth = 0;
    size_t i;
    for (i = pos; i < end; i++) {
        if (freya_macro_is_open(tokens[i].kind)) {
            depth++;
        } else if (freya_macro_is_close(tokens[i].kind)) {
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
    case FREYA_TOK_INTEGER:
    case FREYA_TOK_CHARACTER:
        return a->integer_value == b->integer_value &&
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



typedef struct {
    Matcher *matcher;
    const FreyaToken *pattern;
    size_t pattern_end;
    const FreyaToken *input;
    size_t input_end;
    FreyaMacroMatchCont cont;
    void *cont_context;
} SeqContext;

int freya_macro_match_seq(Matcher *matcher, const FreyaToken *pattern,
                     size_t pos, size_t pattern_end,
                     const FreyaToken *input, size_t input_pos,
                     size_t input_end, FreyaMacroMatchCont cont,
                     void *cont_context);

static int seq_cont(void *context, size_t input_pos) {
    SeqContext *seq = (SeqContext *)context;
    return freya_macro_match_seq(seq->matcher, seq->pattern, 0, seq->pattern_end,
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
    FreyaMacroMatchCont cont;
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
        matched = freya_macro_match_seq(matcher, rep->inner, 0, rep->inner_end,
                            rep->input, input_pos, rep->input_end,
                            rep_step_cont, &step);
        matcher->rep_depth = saved_depth;
        if (!matched) {
            snapshot_restore(matcher, snapshot);
        }
        return matched;
    }
}

/* Fragment kind names, shared by the rule matcher and
   template fragment validation. */
int freya_macro_frag_kind(const char *name, FragKind *kind_out) {
    static const struct {
        const char *name;
        FragKind kind;
    } KINDS[] = {
        {"expr", FRAG_EXPR},       {"ident", FRAG_IDENT},
        {"ty", FRAG_TY},           {"literal", FRAG_LITERAL},
        {"tt", FRAG_TT},           {"stmt", FRAG_STMT},
        {"pat", FRAG_PAT},
    };
    size_t i;
    for (i = 0; i < sizeof KINDS / sizeof KINDS[0]; i++) {
        if (strcmp(name, KINDS[i].name) == 0) {
            *kind_out = KINDS[i].kind;
            return 1;
        }
    }
    return 0;
}

int freya_macro_match_seq(Matcher *matcher, const FreyaToken *pattern,
                     size_t pos, size_t pattern_end,
                     const FreyaToken *input, size_t input_pos,
                     size_t input_end, FreyaMacroMatchCont cont,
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
            return freya_macro_match_seq(matcher, pattern, pos + 1, pattern_end,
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
            return freya_macro_match_seq(matcher, pattern, pos + 2, pattern_end,
                             input, input_pos + 1, input_end, cont,
                             cont_context);
        }
        return 0;
    }
    if (freya_macro_is_open(pattern[pos + 1].kind)) {
        /* Repetition: $( inner ) separator? quantifier */
        size_t inner_start = pos + 2;
        size_t inner_close =
            freya_macro_group_end(pattern, pos + 1, pattern_end) - 1;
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
            !freya_macro_frag_kind(pattern[pos + 3].text, &kind)) {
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
                         : input_kind == FREYA_TOK_INTEGER ||
                               input_kind == FREYA_TOK_FLOAT ||
                               input_kind == FREYA_TOK_STRING ||
                               input_kind == FREYA_TOK_CHARACTER ||
                               input_kind == FREYA_TOK_TRUE ||
                               input_kind == FREYA_TOK_FALSE;
            }
            if (!ok) {
                return 0;
            }
            {
                Snapshot snapshot = snapshot_take(matcher);
                capture_push(matcher, binding, input + input_pos, 1);
                if (freya_macro_match_seq(matcher, pattern, pos + 4, pattern_end,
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
            end = freya_macro_is_open(input[input_pos].kind)
                      ? freya_macro_group_end(input, input_pos, input_end)
                      : input_pos + 1;
            snapshot = snapshot_take(matcher);
            capture_push(matcher, binding, input + input_pos,
                         end - input_pos);
            if (freya_macro_match_seq(matcher, pattern, pos + 4, pattern_end,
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
            if (freya_macro_match_seq(matcher, pattern, pos + 4, pattern_end,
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

int freya_macro_end_cont(void *context, size_t input_pos) {
    return input_pos == ((FreyaMacroEndContext *)context)->input_end;
}

void freya_macro_emit_token(Emit *emit, FreyaToken token) {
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

void freya_macro_emit_seq(Emit *emit, const Matcher *matcher,
                     const FreyaToken *tokens, size_t begin,
                     size_t end, size_t *path, size_t depth,
                     int origin) {
    size_t pos = begin;
    while (pos < end && !emit->failed) {
        if (tokens[pos].kind != FREYA_TOK_DOLLAR) {
            FreyaToken token = tokens[pos++];
            token.span.macro_origin = origin;
            freya_macro_emit_token(emit, token);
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
            freya_macro_emit_token(emit, token);
            pos += 2;
            continue;
        }
        if (freya_macro_is_open(tokens[pos + 1].kind)) {
            size_t inner_start = pos + 2;
            size_t inner_close = freya_macro_group_end(tokens, pos + 1, end) - 1;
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
                    freya_macro_emit_token(emit, token);
                }
                path[depth] = i;
                freya_macro_emit_seq(emit, matcher, tokens, inner_start,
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
                freya_macro_emit_token(emit, capture->tokens[i]);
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

