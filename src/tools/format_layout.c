#include <stdlib.h>
#include <string.h>

#include "freya/lexer.h"
#include "freya/tools.h"
#include "tools/format_internal.h"

void freya_format_buffer_append(FreyaFormatBuffer *buffer, const char *data,
                          size_t length) {
    if (buffer->failed) {
        return;
    }
    if (buffer->count + length + 1 > buffer->capacity) {
        size_t capacity =
            buffer->capacity == 0 ? 1024 : buffer->capacity;
        char *grown;
        while (capacity < buffer->count + length + 1) {
            capacity *= 2;
        }
        grown = (char *)realloc(buffer->data, capacity);
        if (grown == NULL) {
            buffer->failed = 1;
            return;
        }
        buffer->data = grown;
        buffer->capacity = capacity;
    }
    memcpy(buffer->data + buffer->count, data, length);
    buffer->count += length;
    buffer->data[buffer->count] = '\0';
}

void freya_format_buffer_append_character(FreyaFormatBuffer *buffer, char c) {
    freya_format_buffer_append(buffer, &c, 1);
}

void freya_format_buffer_append_tabs(FreyaFormatBuffer *buffer, int depth) {
    int i;
    for (i = 0; i < depth; i++) {
        freya_format_buffer_append_character(buffer, '\t');
    }
}

int freya_format_is_open_bracket(FreyaTokenKind kind) {
    return kind == FREYA_TOK_LPAREN || kind == FREYA_TOK_LBRACKET ||
           kind == FREYA_TOK_LBRACE;
}

int freya_format_is_close_bracket(FreyaTokenKind kind) {
    return kind == FREYA_TOK_RPAREN || kind == FREYA_TOK_RBRACKET ||
           kind == FREYA_TOK_RBRACE;
}

static int is_binary_operator(FreyaTokenKind kind) {
    switch (kind) {
    case FREYA_TOK_ASSIGN:
    case FREYA_TOK_EQ:
    case FREYA_TOK_NE:
    case FREYA_TOK_LT:
    case FREYA_TOK_LE:
    case FREYA_TOK_GT:
    case FREYA_TOK_GE:
    case FREYA_TOK_PLUS:
    case FREYA_TOK_STAR:
    case FREYA_TOK_SLASH:
    case FREYA_TOK_PERCENT:
    case FREYA_TOK_AMP:
    case FREYA_TOK_PIPE:
    case FREYA_TOK_CARET:
    case FREYA_TOK_SHL:
    case FREYA_TOK_SHR:
    case FREYA_TOK_STARSTAR:
    case FREYA_TOK_FAT_ARROW:
    case FREYA_TOK_PLUS_ASSIGN:
    case FREYA_TOK_MINUS_ASSIGN:
    case FREYA_TOK_STAR_ASSIGN:
    case FREYA_TOK_SLASH_ASSIGN:
    case FREYA_TOK_PERCENT_ASSIGN:
    case FREYA_TOK_AMP_ASSIGN:
    case FREYA_TOK_PIPE_ASSIGN:
    case FREYA_TOK_CARET_ASSIGN:
    case FREYA_TOK_SHL_ASSIGN:
    case FREYA_TOK_SHR_ASSIGN:
    case FREYA_TOK_POW_ASSIGN:
    case FREYA_TOK_AND:
    case FREYA_TOK_IN:
    case FREYA_TOK_EQUAL:
    case FREYA_TOK_TO:
        return 1;
    case FREYA_TOK_OR:
        return 1;
    default:
        return 0;
    }
}

/* Whether each '<' opens a type argument list rather than
   a comparison: an identifier (or implement) directly followed
   by < ... > where the closing > is followed by a token
   that can follow a type or a generic call. Nested
   generics close with the >> shift token, which counts
   for two. One stack pass matches every '<' with its
   closing '>' or '>>': an assignment before the close
   disqualifies every '<' still open, exactly as the
   per-'<' scan that stopped at '=' did. */
static int generic_after(const FreyaToken *after_token) {
    FreyaTokenKind after =
        after_token == NULL ? FREYA_TOK_EOF : after_token->kind;
    if (after_token != NULL &&
        (freya_format_ident_is(after_token, "RETURNS") ||
         freya_format_ident_is(after_token, "WHERE"))) {
        return 1;
    }
    return after == FREYA_TOK_LPAREN || after == FREYA_TOK_COLON ||
           after == FREYA_TOK_COMMA || after == FREYA_TOK_RPAREN ||
           after == FREYA_TOK_RBRACKET || after == FREYA_TOK_ASSIGN ||
           after == FREYA_TOK_EOF || after == FREYA_TOK_DOT ||
           after == FREYA_TOK_COLONCOLON ||
           after == FREYA_TOK_LBRACE ||
           after == FREYA_TOK_IN || after == FREYA_TOK_FOR ||
           after == FREYA_TOK_LBRACKET ||
           after == FREYA_TOK_FAT_ARROW || after == FREYA_TOK_GT ||
           after == FREYA_TOK_SHR || after == FREYA_TOK_QUESTION;
}

void freya_format_generic_lt_all(const FreyaToken *tokens,
                                 size_t count,
                                 unsigned char *out) {
    size_t *stack;
    size_t depth = 0;
    size_t i;
    memset(out, 0, count);
    stack = (size_t *)malloc((count == 0 ? 1 : count) *
                             sizeof *stack);
    if (stack == NULL) {
        return;
    }
    for (i = 0; i < count; i++) {
        FreyaTokenKind kind = tokens[i].kind;
        if (kind == FREYA_TOK_LT) {
            if (i > 0 && tokens[i - 1].kind == FREYA_TOK_IMPLEMENT) {
                out[i] = 1;
            }
            stack[depth++] = i;
        } else if (kind == FREYA_TOK_GT ||
                   kind == FREYA_TOK_SHR) {
            size_t closes = kind == FREYA_TOK_GT ? 1 : 2;
            const FreyaToken *after =
                i + 1 < count ? &tokens[i + 1] : NULL;
            while (closes > 0 && depth > 0) {
                size_t at = stack[--depth];
                closes--;
                if (at > 0 &&
                    tokens[at - 1].kind == FREYA_TOK_IDENT &&
                    generic_after(after)) {
                    out[at] = 1;
                }
            }
        } else if (kind == FREYA_TOK_ASSIGN) {
            depth = 0;
        }
    }
    free(stack);
}

void freya_format_layout_free(FreyaFormatLayout *layout) {
    free(layout->generic_depth);
    free(layout->interp_depth);
    free(layout->bracket_depth);
    free(layout->last_interp);
    free(layout->generic_lt);
    free(layout->ternary_question);
    free(layout->ternary_colon);
    free(layout->match_open);
    free(layout->space_before);
    free(layout->break_depth);
    free(layout->prefix);
    memset(layout, 0, sizeof *layout);
}

int freya_format_token_adjacent(const FreyaToken *tokens, size_t at) {
    return at > 0 &&
           tokens[at].span.offset ==
               tokens[at - 1].span.offset + tokens[at - 1].span.length;
}

/* Whether a space belongs between tokens[at - 1] and tokens[at] on
   one line. The whole statement is available where the pair alone
   is ambiguous (generics versus comparison, unary minus). */
static int space_between(const FreyaToken *tokens, size_t count,
                         size_t at, const FreyaFormatLayout *layout) {
    FreyaTokenKind prev = tokens[at - 1].kind;
    FreyaTokenKind cur = tokens[at].kind;
    /* Ternary ? and its colon space like binary operators; the
       postfix propagation ? hugs its operand (the parser requires
       adjacency, so a spaced ? is the conditional or an optional
       type). A colon later in the statement at the same bracket
       depth marks the ternary form. */
    if (cur == FREYA_TOK_QUESTION) {
        if (freya_format_token_adjacent(tokens, at)) {
            return 0;
        }
        return layout->ternary_question[at] != 0;
    }
    if (cur == FREYA_TOK_COLON) {
        return layout->ternary_colon[at] != 0;
    }
    if ((cur == FREYA_TOK_DOTDOT || cur == FREYA_TOK_DOTDOTEQ) &&
        (prev == FREYA_TOK_COMMA || prev == FREYA_TOK_LBRACE)) {
        return 1; /* rest pattern: { x, .. } */
    }
    /* Macro forms hug: name!(...), macro_rules! name, $name,
       $(...)*, and the fragment colon in $name:expr. */
    if (cur == FREYA_TOK_BANG && prev == FREYA_TOK_IDENT) {
        return 0;
    }
    if (prev == FREYA_TOK_BANG &&
        (cur == FREYA_TOK_LPAREN || cur == FREYA_TOK_LBRACKET ||
         cur == FREYA_TOK_LBRACE)) {
        return 0;
    }
    if (prev == FREYA_TOK_DOLLAR) {
        return 0;
    }
    if (prev == FREYA_TOK_COLON && at >= 3 &&
        tokens[at - 3].kind == FREYA_TOK_DOLLAR) {
        return 0; /* fragment kind: $name:expr */
    }
    if ((cur == FREYA_TOK_STAR || cur == FREYA_TOK_PLUS ||
         cur == FREYA_TOK_QUESTION) &&
        prev == FREYA_TOK_COMMA) {
        return 0; /* repetition separator: $($e),* */
    }
    if ((cur == FREYA_TOK_STAR || cur == FREYA_TOK_PLUS ||
         cur == FREYA_TOK_QUESTION) &&
        (prev == FREYA_TOK_RPAREN || prev == FREYA_TOK_RBRACKET ||
         prev == FREYA_TOK_RBRACE)) {
        /* Repetition quantifier when the group it closes was
           opened right after a '$'. Inside a quote, the same
           shape is an unquote operand: a following operand
           means the sign is a binary operator, not a
           quantifier, and takes spaces. */
        if (at + 1 < count) {
            FreyaTokenKind next = tokens[at + 1].kind;
            if (next == FREYA_TOK_IDENT || next == FREYA_TOK_INTEGER ||
                next == FREYA_TOK_FLOAT ||
                next == FREYA_TOK_STRING ||
                next == FREYA_TOK_LPAREN ||
                next == FREYA_TOK_LBRACKET ||
                next == FREYA_TOK_DOLLAR ||
                next == FREYA_TOK_TRUE || next == FREYA_TOK_FALSE) {
                return 1;
            }
        }
        {
            int open = layout->match_open[at - 1];
            if (open >= 0) {
                return !(open > 0 &&
                         tokens[open - 1].kind ==
                             FREYA_TOK_DOLLAR);
            }
        }
    }
    /* A match arm keyword spaces before its pattern, even a
       tuple or range pattern: case (0, _), case ..0. A user
       identifier named case keeps call and field spacing,
       because there the token before case is not an arm
       opener. */
    if (freya_format_ident_is(&tokens[at - 1], "CASE") &&
        (at < 2 || tokens[at - 2].kind == FREYA_TOK_LBRACE ||
         tokens[at - 2].kind == FREYA_TOK_COMMA)) {
        return 1;
    }
    /* No space before closers, separators, and postfix forms. */
    if (cur == FREYA_TOK_RBRACE) {
        return prev != FREYA_TOK_LBRACE;
    }
    if (cur == FREYA_TOK_RPAREN || cur == FREYA_TOK_RBRACKET ||
        cur == FREYA_TOK_COMMA ||
        cur == FREYA_TOK_DOT ||
        cur == FREYA_TOK_DOTDOT || cur == FREYA_TOK_DOTDOTEQ ||
        cur == FREYA_TOK_COLONCOLON ||
        cur == FREYA_TOK_ELLIPSIS || cur == FREYA_TOK_PLUSPLUS ||
        cur == FREYA_TOK_MINUSMINUS ||
        cur == FREYA_TOK_INTERP_MID || cur == FREYA_TOK_INTERP_END) {
        return 0;
    }
    /* No space after openers and prefix forms. */
    if (prev == FREYA_TOK_LPAREN || prev == FREYA_TOK_LBRACKET ||
        prev == FREYA_TOK_DOT || prev == FREYA_TOK_DOTDOT ||
        prev == FREYA_TOK_DOTDOTEQ || prev == FREYA_TOK_COLONCOLON ||
        prev == FREYA_TOK_TILDE ||
        prev == FREYA_TOK_INTERP_START ||
        prev == FREYA_TOK_INTERP_MID) {
        return 0;
    }
    if (prev == FREYA_TOK_LBRACE) {
        return cur != FREYA_TOK_RBRACE;
    }
    /* The parameter list of an anonymous function keeps its
       space after the bracketless capture list:
       CAPTURE total (x: integer). */
    if (cur == FREYA_TOK_LPAREN && prev == FREYA_TOK_IDENT) {
        size_t i;
        for (i = at - 1; i > 0; i--) {
            if (freya_format_ident_is(&tokens[i], "CAPTURE") &&
                i >= 2 &&
                tokens[i - 1].kind == FREYA_TOK_FUNCTION &&
                freya_format_ident_is(&tokens[i - 2],
                                      "ANONYMOUS")) {
                return 1;
            }
            if (freya_format_ident_is(&tokens[i], "CAPTURE") &&
                i >= 3 &&
                freya_format_ident_is(&tokens[i - 1], "AUTO") &&
                tokens[i - 2].kind == FREYA_TOK_FUNCTION &&
                freya_format_ident_is(&tokens[i - 3],
                                      "ANONYMOUS")) {
                return 1;
            }
            if (tokens[i].kind == FREYA_TOK_COLON ||
                tokens[i].kind == FREYA_TOK_ASSIGN) {
                break;
            }
        }
    }
    /* A call, index, or generic argument list hugs its callee:
       name(, name[, name<. A bracket after a keyword or operator
       is a literal or grouping and keeps its space. */
    if ((cur == FREYA_TOK_LPAREN || cur == FREYA_TOK_LBRACKET) &&
        (prev == FREYA_TOK_IDENT ||
         prev == FREYA_TOK_STRING ||
         prev == FREYA_TOK_RPAREN ||
         prev == FREYA_TOK_RBRACKET || prev == FREYA_TOK_GT ||
         prev == FREYA_TOK_SHR || prev == FREYA_TOK_QUESTION)) {
        return 0;
    }
    if (cur == FREYA_TOK_LBRACE &&
        (prev == FREYA_TOK_IDENT || prev == FREYA_TOK_GT)) {
        return 1; /* collection literal or pattern: Map OF K AND V { ... } */
    }
    /* Generics hug their angle brackets; a comparison spaces. */
    if (cur == FREYA_TOK_LT &&
        (prev == FREYA_TOK_IDENT || prev == FREYA_TOK_IMPLEMENT)) {
        return layout->generic_lt[at] ? 0 : 1;
    }
    if (prev == FREYA_TOK_LT || cur == FREYA_TOK_GT ||
        cur == FREYA_TOK_SHR) {
        return layout->generic_depth[at] > 0 ? 0 : 1;
    }
    if (prev == FREYA_TOK_AT) {
        return at >= 2; /* value @ Pattern; a decorator hugs */
    }
    if (prev == FREYA_TOK_NOT) {
        return 1;
    }
    /* Unary minus: no space after, when the previous token cannot
       end an operand. */
    if (prev == FREYA_TOK_MINUS) {
        FreyaTokenKind before =
            at >= 2 ? tokens[at - 2].kind : FREYA_TOK_EOF;
        if (at < 2 || is_binary_operator(before) ||
            freya_format_is_open_bracket(before) || before == FREYA_TOK_COMMA ||
            before == FREYA_TOK_COLON || before == FREYA_TOK_RETURN ||
            before == FREYA_TOK_ASSIGN || before == FREYA_TOK_YIELD ||
            before == FREYA_TOK_MATCH ||
            before == FREYA_TOK_QUESTION ||
            before == FREYA_TOK_NOT ||
            before == FREYA_TOK_MINUS) {
            return 0;
        }
        return 1;
    }
    if (prev == FREYA_TOK_COLON) {
        /* Inside a string interpolation, a colon introduces a
           format spec and hugs it: "{42:5}". */
        if (layout->last_interp[at - 1] == FREYA_TOK_INTERP_START ||
            layout->last_interp[at - 1] == FREYA_TOK_INTERP_MID) {
            return 0;
        }
        return 1;
    }
    if (is_binary_operator(prev) || is_binary_operator(cur) ||
        cur == FREYA_TOK_MINUS) {
        return 1;
    }
    return 1;
}

static size_t token_width(const char *source, const FreyaToken *token) {
    size_t width = 0;
    size_t i;
    if (token->kind == FREYA_TOK_INTERP_MID ||
        token->kind == FREYA_TOK_INTERP_END) {
        width = 1; /* the closing brace of the interpolation */
    }
    for (i = 0; i < token->span.length; i++) {
        unsigned char byte =
            (unsigned char)source[token->span.offset + i];
        if ((byte & 0xC0) != 0x80) {
            width++; /* one column per code point */
        }
    }
    return width;
}

int freya_format_break_before(const FreyaToken *tokens, size_t count,
                        size_t at, const FreyaFormatLayout *layout);

int freya_format_layout_build(const char *source, const FreyaToken *tokens,
                        size_t count, int outer_bracket,
                        FreyaFormatLayout *layout) {
    size_t i;
    int generic = 0;
    int interp = 0;
    int bracket = outer_bracket;
    int last_interp = FREYA_TOK_EOF;
    memset(layout, 0, sizeof *layout);
    layout->generic_depth =
        (int *)malloc((count + 1) * sizeof *layout->generic_depth);
    layout->interp_depth =
        (int *)malloc((count + 1) * sizeof *layout->interp_depth);
    layout->bracket_depth =
        (int *)malloc((count + 1) * sizeof *layout->bracket_depth);
    layout->last_interp =
        (int *)malloc((count + 1) * sizeof *layout->last_interp);
    layout->generic_lt =
        (unsigned char *)malloc(count + 1);
    layout->ternary_question =
        (unsigned char *)malloc(count + 1);
    layout->ternary_colon =
        (unsigned char *)malloc(count + 1);
    layout->match_open =
        (int *)malloc((count + 1) * sizeof *layout->match_open);
    layout->space_before =
        (unsigned char *)malloc(count + 1);
    layout->break_depth =
        (int *)malloc((count + 1) * sizeof *layout->break_depth);
    layout->prefix = (size_t *)malloc((count + 1) * sizeof *layout->prefix);
    if (layout->generic_depth == NULL || layout->interp_depth == NULL ||
        layout->bracket_depth == NULL || layout->last_interp == NULL ||
        layout->generic_lt == NULL || layout->space_before == NULL ||
        layout->ternary_question == NULL ||
        layout->ternary_colon == NULL || layout->match_open == NULL ||
        layout->break_depth == NULL || layout->prefix == NULL) {
        freya_format_layout_free(layout);
        return 0;
    }
    freya_format_generic_lt_all(tokens, count, layout->generic_lt);
    layout->generic_lt[count] = 0;
    for (i = 0; i < count; i++) {
        layout->generic_depth[i] = generic;
        layout->interp_depth[i] = interp;
        layout->bracket_depth[i] = bracket;
        layout->last_interp[i] = last_interp;
        if (layout->generic_lt[i]) {
            generic++;
        } else if (tokens[i].kind == FREYA_TOK_GT && generic > 0) {
            generic--;
        } else if (tokens[i].kind == FREYA_TOK_SHR && generic > 0) {
            generic -= 2;
            if (generic < 0) {
                generic = 0;
            }
        }
        if (tokens[i].kind == FREYA_TOK_INTERP_START) {
            interp++;
            last_interp = FREYA_TOK_INTERP_START;
        } else if (tokens[i].kind == FREYA_TOK_INTERP_MID) {
            last_interp = FREYA_TOK_INTERP_MID;
        } else if (tokens[i].kind == FREYA_TOK_INTERP_END) {
            if (interp > 0) {
                interp--;
            }
            last_interp = FREYA_TOK_INTERP_END;
        }
        if (freya_format_is_open_bracket(tokens[i].kind)) {
            bracket++;
        } else if (freya_format_is_close_bracket(tokens[i].kind)) {
            bracket--;
        }
    }
    layout->generic_depth[count] = generic;
    layout->interp_depth[count] = interp;
    layout->bracket_depth[count] = bracket;
    layout->last_interp[count] = last_interp;
    /* Ternary spacing facts and bracket matching, each in
       one sweep. Asking per '?' scanned the statement tail
       for a colon and per ':' scanned back for a '?', both
       quadratic on a long conditional chain; asking per
       repetition quantifier scanned back for its opener.
       bracket_depth[i] is the depth before token i, so a
       colon answers a '?' when the colon sits at the depth
       just after the '?', and the nearest '?' or ':' to
       the left at a colon's depth decides the colon. */
    {
        int min_depth = layout->bracket_depth[0];
        int max_depth = layout->bracket_depth[0];
        size_t range;
        unsigned char *colon_at_depth;
        int *last_at_depth;
        size_t *open_stack;
        size_t open_depth = 0;
        for (i = 0; i <= count; i++) {
            if (layout->bracket_depth[i] < min_depth) {
                min_depth = layout->bracket_depth[i];
            }
            if (layout->bracket_depth[i] > max_depth) {
                max_depth = layout->bracket_depth[i];
            }
        }
        range = (size_t)(max_depth - min_depth) + 1;
        colon_at_depth =
            (unsigned char *)calloc(range, sizeof *colon_at_depth);
        last_at_depth =
            (int *)malloc(range * sizeof *last_at_depth);
        open_stack = (size_t *)malloc(
            (count == 0 ? 1 : count) * sizeof *open_stack);
        if (colon_at_depth == NULL || last_at_depth == NULL ||
            open_stack == NULL) {
            free(colon_at_depth);
            free(last_at_depth);
            free(open_stack);
            freya_format_layout_free(layout);
            return 0;
        }
        for (i = 0; i < range; i++) {
            last_at_depth[i] = -1;
        }
        layout->ternary_question[count] = 0;
        layout->ternary_colon[count] = 0;
        layout->match_open[count] = -1;
        for (i = count; i-- > 0;) {
            layout->ternary_question[i] = colon_at_depth
                [layout->bracket_depth[i + 1] - min_depth];
            if (tokens[i].kind == FREYA_TOK_COLON) {
                colon_at_depth[layout->bracket_depth[i] -
                               min_depth] = 1;
            }
        }
        for (i = 0; i < count; i++) {
            layout->ternary_colon[i] =
                last_at_depth[layout->bracket_depth[i] -
                              min_depth] == FREYA_TOK_QUESTION;
            if (tokens[i].kind == FREYA_TOK_QUESTION ||
                tokens[i].kind == FREYA_TOK_COLON) {
                last_at_depth[layout->bracket_depth[i + 1] -
                              min_depth] = tokens[i].kind;
            }
            layout->match_open[i] = -1;
            if (freya_format_is_open_bracket(tokens[i].kind)) {
                open_stack[open_depth++] = i;
            } else if (freya_format_is_close_bracket(
                           tokens[i].kind) &&
                       open_depth > 0) {
                layout->match_open[i] =
                    (int)open_stack[--open_depth];
            }
        }
        free(colon_at_depth);
        free(last_at_depth);
        free(open_stack);
    }
    /* Break candidates and their effective depth. A dot that is
       the only chain link at its bracket depth and follows a bare
       name is deprioritized by two levels, so a long struct
       literal breaks between its fields and a long assignment
       breaks after '=' rather than splitting a receiver from its
       one method; a real chain still breaks before its methods. */
    {
        int min_depth = layout->bracket_depth[0];
        int max_depth = layout->bracket_depth[0];
        int *dot_counts;
        size_t range;
        for (i = 0; i <= count; i++) {
            if (layout->bracket_depth[i] < min_depth) {
                min_depth = layout->bracket_depth[i];
            }
            if (layout->bracket_depth[i] > max_depth) {
                max_depth = layout->bracket_depth[i];
            }
            layout->break_depth[i] = -1;
        }
        range = (size_t)(max_depth - min_depth) + 1;
        dot_counts = (int *)calloc(range, sizeof *dot_counts);
        if (dot_counts == NULL) {
            freya_format_layout_free(layout);
            return 0;
        }
        for (i = 1; i < count; i++) {
            if (tokens[i].kind == FREYA_TOK_DOT &&
                freya_format_break_before(tokens, count, i, layout)) {
                dot_counts[layout->bracket_depth[i] - min_depth]++;
            }
        }
        for (i = 1; i < count; i++) {
            if (freya_format_break_before(tokens, count, i, layout)) {
                int depth = layout->bracket_depth[i];
                if (tokens[i].kind == FREYA_TOK_DOT &&
                    tokens[i - 1].kind == FREYA_TOK_IDENT &&
                    dot_counts[depth - min_depth] == 1) {
                    depth += 2;
                }
                layout->break_depth[i] = depth;
            }
        }
        free(dot_counts);
    }
    layout->prefix[0] = 0;
    layout->space_before[0] = 0;
    for (i = 0; i < count; i++) {
        int space = i > 0 && space_between(tokens, count, i, layout);
        layout->space_before[i] = (unsigned char)space;
        layout->prefix[i + 1] = layout->prefix[i] +
                                (size_t)(space ? 1 : 0) +
                                token_width(source, &tokens[i]);
    }
    layout->space_before[count] = 0;
    return 1;
}

/* Width in columns of tokens[start..end) emitted at indent tabs,
   where one tab counts as FORMAT_TAB_WIDTH columns. */
size_t freya_format_segment_width(const FreyaFormatLayout *layout, size_t start,
                            size_t end, int indent) {
    size_t width = (size_t)indent * FORMAT_TAB_WIDTH +
                   (layout->prefix[end] - layout->prefix[start]);
    if (start > 0 && layout->space_before[start]) {
        width -= 1; /* no leading space at a line start */
    }
    return width;
}

static int can_end_operand(FreyaTokenKind kind) {
    switch (kind) {
    case FREYA_TOK_IDENT:
    case FREYA_TOK_INTEGER:
    case FREYA_TOK_FLOAT:
    case FREYA_TOK_STRING:
    case FREYA_TOK_CHARACTER:
    case FREYA_TOK_TRUE:
    case FREYA_TOK_FALSE:
    case FREYA_TOK_RPAREN:
    case FREYA_TOK_RBRACKET:
    case FREYA_TOK_RBRACE:
    case FREYA_TOK_INTERP_END:
    case FREYA_TOK_QUESTION:
    case FREYA_TOK_PLUSPLUS:
    case FREYA_TOK_MINUSMINUS:
    case FREYA_TOK_END:
        return 1;
    default:
        return 0;
    }
}

/* Whether the parser skips newlines after tokens[at] as a binary
   operator or assignment, so a line may break after it. The
   returns keyword is excluded: no newline may follow it before
   a type. Ternary ?
   and : are excluded by design; the conditional wraps at the
   operators inside its branches. */
int freya_format_is_break_operator(const FreyaToken *tokens, size_t at) {
    switch (tokens[at].kind) {
    case FREYA_TOK_ASSIGN:
    case FREYA_TOK_PLUS_ASSIGN:
    case FREYA_TOK_MINUS_ASSIGN:
    case FREYA_TOK_STAR_ASSIGN:
    case FREYA_TOK_SLASH_ASSIGN:
    case FREYA_TOK_PERCENT_ASSIGN:
    case FREYA_TOK_AMP_ASSIGN:
    case FREYA_TOK_PIPE_ASSIGN:
    case FREYA_TOK_CARET_ASSIGN:
    case FREYA_TOK_SHL_ASSIGN:
    case FREYA_TOK_SHR_ASSIGN:
    case FREYA_TOK_POW_ASSIGN:
    case FREYA_TOK_EQ:
    case FREYA_TOK_NE:
    case FREYA_TOK_LT:
    case FREYA_TOK_LE:
    case FREYA_TOK_GT:
    case FREYA_TOK_GE:
    case FREYA_TOK_SLASH:
    case FREYA_TOK_PERCENT:
    case FREYA_TOK_AMP:
    case FREYA_TOK_PIPE:
    case FREYA_TOK_CARET:
    case FREYA_TOK_SHL:
    case FREYA_TOK_SHR:
    case FREYA_TOK_STARSTAR:
        return 1;
    case FREYA_TOK_DOTDOT:
    case FREYA_TOK_DOTDOTEQ:
        /* A slice end must stay on the line of its '..':
           the parser does not skip the newline there. */
        return 0;
    case FREYA_TOK_FAT_ARROW:
    case FREYA_TOK_AND:
    case FREYA_TOK_IN:
    case FREYA_TOK_EQUAL:
        /* The EQUAL closing LESS THAN OR EQUAL or GREATER
           THAN OR EQUAL ends a multiword operator; breaking
           after it strands the operand, so wrap elsewhere. */
        return !(at >= 2 && tokens[at - 1].kind == FREYA_TOK_OR &&
                 tokens[at - 2].kind == FREYA_TOK_THAN);
    case FREYA_TOK_TO:
        /* TO also joins Map type arguments (Map OF string
           TO integer), where a break would split the type;
           BIND lines wrap at their other operators. */
        return 0;
    case FREYA_TOK_OR:
        /* The OR inside LESS THAN OR EQUAL and GREATER THAN
           OR EQUAL is part of the comparison operator, not a
           logical OR: never break inside the operator. */
        return !(at > 0 && tokens[at - 1].kind == FREYA_TOK_THAN);
    case FREYA_TOK_STAR:
        /* A spread import's '*' (use alias::*) ends the
           declaration; only a multiplication continues. */
        return !(at > 0 &&
                 tokens[at - 1].kind == FREYA_TOK_COLONCOLON);
    case FREYA_TOK_PLUS:
    case FREYA_TOK_MINUS:
        /* Binary only: a newline after a unary sign is illegal. */
        return at > 0 && can_end_operand(tokens[at - 1].kind);
    default:
        return 0;
    }
}

int freya_format_ident_starts_upper(const FreyaToken *token) {
    return token->kind == FREYA_TOK_IDENT && token->text != NULL &&
           token->text[0] >= 'A' && token->text[0] <= 'Z';
}

int freya_format_ident_is(const FreyaToken *token, const char *word) {
    return token->kind == FREYA_TOK_IDENT && token->text != NULL &&
           strcmp(token->text, word) == 0;
}

/* Whether a line may break before the '.' at tokens[at]. The
   parser continues a postfix chain across a newline before '.',
   but a module qualifier in a type, trait reference, or use
   declaration may not split there, so those dots are excluded
   conservatively: a missed break only leaves a line long. */
static int dot_break_allowed(const FreyaToken *tokens, size_t count,
                             size_t at) {
    FreyaTokenKind prev = tokens[at - 1].kind;
    if (prev == FREYA_TOK_RPAREN || prev == FREYA_TOK_RBRACKET ||
        prev == FREYA_TOK_RBRACE || prev == FREYA_TOK_STRING ||
        prev == FREYA_TOK_INTERP_END || prev == FREYA_TOK_INTEGER ||
        prev == FREYA_TOK_FLOAT || prev == FREYA_TOK_CHARACTER ||
        prev == FREYA_TOK_QUESTION || prev == FREYA_TOK_PLUSPLUS ||
        prev == FREYA_TOK_MINUSMINUS || prev == FREYA_TOK_TRUE ||
        prev == FREYA_TOK_FALSE || prev == FREYA_TOK_END) {
        return 1;
    }
    if (prev != FREYA_TOK_IDENT) {
        return 0;
    }
    if (at >= 2 && tokens[at - 2].kind == FREYA_TOK_DOT) {
        return 1; /* a chain already in progress: a.b.c */
    }
    if (at + 1 >= count) {
        return 0;
    }
    if (tokens[at + 1].kind == FREYA_TOK_INTEGER) {
        return 1; /* tuple index: pair.0 */
    }
    if (tokens[at + 1].kind != FREYA_TOK_IDENT) {
        return 0;
    }
    if (at + 2 < count && tokens[at + 2].kind == FREYA_TOK_LPAREN) {
        return 1; /* method call: values.map(...) */
    }
    if (at >= 2 &&
        (tokens[at - 2].kind == FREYA_TOK_COLON ||
         freya_format_ident_is(&tokens[at - 2], "RETURNS") ||
         tokens[at - 2].kind == FREYA_TOK_USE ||
         tokens[at - 2].kind == FREYA_TOK_IMPLEMENT ||
         tokens[at - 2].kind == FREYA_TOK_FOR)) {
        return 0; /* type, trait, or use qualifier */
    }
    if (at >= 2 && freya_format_ident_is(&tokens[at - 2], "DYNAMIC") &&
        freya_format_ident_starts_upper(&tokens[at + 1])) {
        return 0; /* dynamic module.Trait */
    }
    if (!freya_format_ident_starts_upper(&tokens[at + 1])) {
        return 1; /* field access: config.host */
    }
    if (at + 2 < count &&
        (tokens[at + 2].kind == FREYA_TOK_LT ||
         tokens[at + 2].kind == FREYA_TOK_DOT)) {
        return 1; /* generic construction or call: new mod.Box<integer>(...) */
    }
    return 0;
}

/* Index of the first token of a statement past visibility/generator. */
size_t freya_format_statement_head(const FreyaToken *tokens, size_t count) {
    size_t at = 0;
    while (at < count &&
           (tokens[at].kind == FREYA_TOK_PUBLIC ||
            tokens[at].kind == FREYA_TOK_PRIVATE ||
            tokens[at].kind == FREYA_TOK_EXPORT ||
            tokens[at].kind == FREYA_TOK_GENERATOR)) {
        at++;
    }
    return at < count ? at : count - 1;
}

/* Whether a line may break before tokens[at]. Only parser-legal
   points: after a binary operator or assignment, after a comma
   inside brackets, or before a method/field dot. Never inside a
   string interpolation or a generic argument list. */
int freya_format_break_before(const FreyaToken *tokens, size_t count,
                        size_t at, const FreyaFormatLayout *layout) {
    FreyaTokenKind prev = tokens[at - 1].kind;
    size_t head;
    if (layout->generic_depth[at] > 0 ||
        layout->interp_depth[at] > 0) {
        return 0;
    }
    if (prev == FREYA_TOK_COMMA) {
        return layout->bracket_depth[at] > 0;
    }
    if (tokens[at].kind == FREYA_TOK_DOT) {
        return dot_break_allowed(tokens, count, at);
    }
    if (!freya_format_is_break_operator(tokens, at - 1)) {
        return 0;
    }
    if ((prev == FREYA_TOK_GT || prev == FREYA_TOK_SHR) &&
        layout->generic_depth[at - 1] > 0) {
        return 0; /* a generic closing angle is not an operator */
    }
    head = freya_format_statement_head(tokens, count);
    if (prev == FREYA_TOK_IN && tokens[head].kind == FREYA_TOK_FOR) {
        /* The for header's 'in' takes no newline after it; a
           membership 'in' in the iterable does. The header 'in'
           is the first one at bracket depth zero. */
        size_t i;
        for (i = head + 1; i < at - 1; i++) {
            if (tokens[i].kind == FREYA_TOK_IN &&
                layout->bracket_depth[i] ==
                    layout->bracket_depth[head]) {
                return 1; /* an earlier header 'in' exists */
            }
        }
        return 0;
    }
    if (prev == FREYA_TOK_PLUS && tokens[head].kind == FREYA_TOK_TRAIT &&
        layout->bracket_depth[at - 1] == layout->bracket_depth[head]) {
        return 0; /* supertrait separator: trait Named: Show + Eq: */
    }
    if (prev == FREYA_TOK_ASSIGN && tokens[head].kind == FREYA_TOK_TYPE) {
        return 0; /* type alias: type Name = Type */
    }
    return 1;
}
