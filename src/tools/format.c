#include <stdlib.h>
#include <string.h>

#include "freya/lexer.h"
#include "freya/tools.h"

#define FORMAT_WIDTH 100
#define FORMAT_TAB_WIDTH 4

/* Token-based formatter. The lexer already knows every token's
   exact source span, so formatting re-emits the original token
   text (literals, string interpolations, and number suffixes are
   byte-identical) with canonical spacing and indentation, and
   recovers comments from the gaps between tokens.

   Reflow groups each logical statement across physical lines --
   brackets opened inside it, a trailing binary operator or
   assignment, and a leading .method continue it, while a block
   colon ends it -- then joins split lines that fit and wraps
   lines past FORMAT_WIDTH columns. Wrapping breaks only where
   the parser skips newlines: after a binary operator or
   assignment, after a comma inside brackets, or before a
   method/field dot, never inside a string, an interpolation, a
   generic argument list, or after a match colon. A comment or a
   blank line inside a statement forces a break and stays
   attached to the segment it followed; a segment with no legal
   break point stays long. The formatted token stream is the
   original modulo newlines, so behavior is preserved, and every
   decision depends only on the statement's tokens, its forced
   breaks, and its indent, so formatting is idempotent.

   Indentation follows block depth: a statement ending in a
   block-opening colon indents the next statement, end, else,
   and elif dedent, and continuation lines indent one more tab
   than their statement. */

typedef struct {
    char *data;
    size_t count;
    size_t capacity;
    int failed;
} Buffer;

static void buffer_append(Buffer *buffer, const char *data,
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

static void buffer_append_char(Buffer *buffer, char c) {
    buffer_append(buffer, &c, 1);
}

static void buffer_append_tabs(Buffer *buffer, int depth) {
    int i;
    for (i = 0; i < depth; i++) {
        buffer_append_char(buffer, '\t');
    }
}

static int is_open_bracket(FreyaTokenKind kind) {
    return kind == FREYA_TOK_LPAREN || kind == FREYA_TOK_LBRACKET ||
           kind == FREYA_TOK_LBRACE;
}

static int is_close_bracket(FreyaTokenKind kind) {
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
    case FREYA_TOK_ARROW:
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
    case FREYA_TOK_OR:
    case FREYA_TOK_IN:
    case FREYA_TOK_PIPE_GT:
    case FREYA_TOK_LEFT_ARROW:
        return 1;
    default:
        return 0;
    }
}

/* Whether tokens[at] is a '<' opening a type argument list rather
   than a comparison: an identifier (or impl) directly followed by
   < ... > where the closing > is followed by a token that can
   follow a type or a generic call. Nested generics close with the
   >> shift token, which counts for two. */
static int is_generic_lt(const FreyaToken *tokens, size_t count,
                         size_t at) {
    int depth = 0;
    size_t i;
    if (tokens[at].kind != FREYA_TOK_LT || at == 0) {
        return 0;
    }
    if (tokens[at - 1].kind == FREYA_TOK_IMPL) {
        return 1;
    }
    if (tokens[at - 1].kind != FREYA_TOK_IDENT) {
        return 0;
    }
    for (i = at; i < count; i++) {
        FreyaTokenKind kind = tokens[i].kind;
        if (kind == FREYA_TOK_LT) {
            depth++;
        } else if (kind == FREYA_TOK_GT) {
            depth--;
        } else if (kind == FREYA_TOK_SHR) {
            depth -= 2;
            if (depth < 0) {
                depth = 0; /* >> closes nested generics */
            }
        } else if (kind == FREYA_TOK_ASSIGN) {
            break;
        }
        if (depth == 0) {
            FreyaTokenKind after =
                i + 1 < count ? tokens[i + 1].kind : FREYA_TOK_EOF;
            return after == FREYA_TOK_LPAREN ||
                   after == FREYA_TOK_COLON ||
                   after == FREYA_TOK_COMMA ||
                   after == FREYA_TOK_RPAREN ||
                   after == FREYA_TOK_RBRACKET ||
                   after == FREYA_TOK_ASSIGN ||
                   after == FREYA_TOK_EOF ||
                   after == FREYA_TOK_DOT ||
                   after == FREYA_TOK_COLONCOLON ||
                   after == FREYA_TOK_LBRACE ||
                   after == FREYA_TOK_ARROW ||
                   after == FREYA_TOK_IN ||
                   after == FREYA_TOK_FOR ||
                   after == FREYA_TOK_LBRACKET ||
                   after == FREYA_TOK_FAT_ARROW ||
                   after == FREYA_TOK_GT ||
                   after == FREYA_TOK_SHR ||
                   after == FREYA_TOK_QUESTION;
        }
        if (depth < 0) {
            break;
        }
    }
    return 0;
}

/* Per-statement layout facts, computed once so spacing, width, and
   break decisions are identical however the statement is wrapped:
   that is what makes reflow idempotent. Depths are the depth
   before the token at the same index. */
typedef struct {
    int *generic_depth;
    int *interp_depth;
    int *bracket_depth; /* absolute, including outer brackets */
    int *last_interp;   /* nearest interp token kind before index */
    unsigned char *generic_lt;
    unsigned char *space_before;
    int *break_depth; /* effective depth if a break may precede, else -1 */
    size_t *prefix; /* prefix[i]: width of tokens[0..i) with spaces */
    int concise; /* enable: concise; adjacency is semantic */
} Layout;

static void layout_free(Layout *layout) {
    free(layout->generic_depth);
    free(layout->interp_depth);
    free(layout->bracket_depth);
    free(layout->last_interp);
    free(layout->generic_lt);
    free(layout->space_before);
    free(layout->break_depth);
    free(layout->prefix);
    memset(layout, 0, sizeof *layout);
}

static int token_adjacent(const FreyaToken *tokens, size_t at) {
    return at > 0 &&
           tokens[at].span.offset ==
               tokens[at - 1].span.offset + tokens[at - 1].span.length;
}

/* Whether a space belongs between tokens[at - 1] and tokens[at] on
   one line. The whole statement is available where the pair alone
   is ambiguous (generics versus comparison, unary minus). */
static int space_between(const FreyaToken *tokens, size_t count,
                         size_t at, const Layout *layout) {
    FreyaTokenKind prev = tokens[at - 1].kind;
    FreyaTokenKind cur = tokens[at].kind;
    size_t i;
    if (layout->concise) {
        /* Adjacency is semantic in concise files: f(x) is a
           call and f (x) is juxtaposition application, xs[0]
           is indexing and xs [0] is application. Preserve the
           written adjacency of brackets after an operand. */
        if (cur == FREYA_TOK_SEMICOLON) {
            return 0;
        }
        if (prev == FREYA_TOK_BACKSLASH) {
            return 0;
        }
        if (prev == FREYA_TOK_DOLLAR && at >= 2 &&
            (tokens[at - 2].kind == FREYA_TOK_IDENT ||
             tokens[at - 2].kind == FREYA_TOK_INT ||
             tokens[at - 2].kind == FREYA_TOK_RPAREN ||
             tokens[at - 2].kind == FREYA_TOK_RBRACKET)) {
            return 1; /* low-precedence application: f $ x */
        }
        if ((cur == FREYA_TOK_LPAREN ||
             cur == FREYA_TOK_LBRACKET) &&
            (prev == FREYA_TOK_IDENT || prev == FREYA_TOK_INT ||
             prev == FREYA_TOK_FLOAT || prev == FREYA_TOK_STRING ||
             prev == FREYA_TOK_RPAREN ||
             prev == FREYA_TOK_RBRACKET ||
             prev == FREYA_TOK_RBRACE)) {
            return !token_adjacent(tokens, at);
        }
    }
    /* Ternary ? and its colon space like binary operators; the
       postfix propagation ? hugs its operand (the parser requires
       adjacency, so a spaced ? is the conditional or an optional
       type). A colon later in the statement at the same bracket
       depth marks the ternary form. */
    if (cur == FREYA_TOK_QUESTION) {
        int brackets = 0;
        if (token_adjacent(tokens, at)) {
            return 0;
        }
        for (i = at + 1; i < count; i++) {
            if (is_open_bracket(tokens[i].kind)) {
                brackets++;
            } else if (is_close_bracket(tokens[i].kind)) {
                brackets--;
            } else if (tokens[i].kind == FREYA_TOK_COLON &&
                       brackets == 0) {
                return 1;
            }
        }
        return 0;
    }
    if (cur == FREYA_TOK_COLON) {
        int brackets = 0;
        for (i = at; i-- > 0;) {
            if (is_close_bracket(tokens[i].kind)) {
                brackets++;
            } else if (is_open_bracket(tokens[i].kind)) {
                brackets--;
            } else if (tokens[i].kind == FREYA_TOK_QUESTION &&
                       brackets == 0) {
                return 1;
            } else if (tokens[i].kind == FREYA_TOK_COLON &&
                       brackets == 0) {
                break;
            }
        }
        return 0;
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
            if (next == FREYA_TOK_IDENT || next == FREYA_TOK_INT ||
                next == FREYA_TOK_FLOAT ||
                next == FREYA_TOK_STRING ||
                next == FREYA_TOK_LPAREN ||
                next == FREYA_TOK_LBRACKET ||
                next == FREYA_TOK_DOLLAR ||
                next == FREYA_TOK_TRUE || next == FREYA_TOK_FALSE) {
                return 1;
            }
        }
        int depth = 0;
        size_t j = at;
        while (j-- > 0) {
            if (is_close_bracket(tokens[j].kind)) {
                depth++;
            } else if (is_open_bracket(tokens[j].kind)) {
                depth--;
                if (depth == 0) {
                    return !(j > 0 &&
                             tokens[j - 1].kind ==
                                 FREYA_TOK_DOLLAR);
                }
            }
        }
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
    /* A call, index, or generic argument list hugs its callee:
       name(, name[, name<. A bracket after a keyword or operator
       is a literal or grouping and keeps its space. */
    if ((cur == FREYA_TOK_LPAREN || cur == FREYA_TOK_LBRACKET) &&
        (prev == FREYA_TOK_IDENT || prev == FREYA_TOK_FN ||
         prev == FREYA_TOK_STRING ||
         prev == FREYA_TOK_RPAREN ||
         prev == FREYA_TOK_RBRACKET || prev == FREYA_TOK_GT ||
         prev == FREYA_TOK_SHR || prev == FREYA_TOK_QUESTION)) {
        return 0;
    }
    if (cur == FREYA_TOK_LBRACE &&
        (prev == FREYA_TOK_IDENT || prev == FREYA_TOK_GT)) {
        return 1; /* struct literal: Point { x: 1 } */
    }
    /* Generics hug their angle brackets; a comparison spaces. */
    if (cur == FREYA_TOK_LT &&
        (prev == FREYA_TOK_IDENT || prev == FREYA_TOK_IMPL)) {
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
            is_open_bracket(before) || before == FREYA_TOK_COMMA ||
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

static int break_before(const FreyaToken *tokens, size_t count,
                        size_t at, const Layout *layout);

static int layout_build(const char *source, const FreyaToken *tokens,
                        size_t count, int outer_bracket,
                        int concise, Layout *layout) {
    size_t i;
    int generic = 0;
    int interp = 0;
    int bracket = outer_bracket;
    int last_interp = FREYA_TOK_EOF;
    memset(layout, 0, sizeof *layout);
    layout->concise = concise;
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
    layout->space_before =
        (unsigned char *)malloc(count + 1);
    layout->break_depth =
        (int *)malloc((count + 1) * sizeof *layout->break_depth);
    layout->prefix = (size_t *)malloc((count + 1) * sizeof *layout->prefix);
    if (layout->generic_depth == NULL || layout->interp_depth == NULL ||
        layout->bracket_depth == NULL || layout->last_interp == NULL ||
        layout->generic_lt == NULL || layout->space_before == NULL ||
        layout->break_depth == NULL || layout->prefix == NULL) {
        layout_free(layout);
        return 0;
    }
    for (i = 0; i < count; i++) {
        layout->generic_lt[i] =
            (unsigned char)is_generic_lt(tokens, count, i);
    }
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
        if (is_open_bracket(tokens[i].kind)) {
            bracket++;
        } else if (is_close_bracket(tokens[i].kind)) {
            bracket--;
        }
    }
    layout->generic_depth[count] = generic;
    layout->interp_depth[count] = interp;
    layout->bracket_depth[count] = bracket;
    layout->last_interp[count] = last_interp;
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
            layout_free(layout);
            return 0;
        }
        for (i = 1; i < count; i++) {
            if (tokens[i].kind == FREYA_TOK_DOT &&
                break_before(tokens, count, i, layout)) {
                dot_counts[layout->bracket_depth[i] - min_depth]++;
            }
        }
        for (i = 1; i < count; i++) {
            if (break_before(tokens, count, i, layout)) {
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
static size_t segment_width(const Layout *layout, size_t start,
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
    case FREYA_TOK_INT:
    case FREYA_TOK_FLOAT:
    case FREYA_TOK_STRING:
    case FREYA_TOK_CHAR:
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
   operator or assignment, so a line may break after it. The arrow
   is excluded: no newline may follow -> before a type. Ternary ?
   and : are excluded by design; the conditional wraps at the
   operators inside its branches. */
static int is_break_operator(const FreyaToken *tokens, size_t at) {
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
    case FREYA_TOK_STAR:
    case FREYA_TOK_SLASH:
    case FREYA_TOK_PERCENT:
    case FREYA_TOK_AMP:
    case FREYA_TOK_PIPE:
    case FREYA_TOK_CARET:
    case FREYA_TOK_SHL:
    case FREYA_TOK_SHR:
    case FREYA_TOK_STARSTAR:
    case FREYA_TOK_DOTDOT:
    case FREYA_TOK_DOTDOTEQ:
    case FREYA_TOK_FAT_ARROW:
    case FREYA_TOK_AND:
    case FREYA_TOK_OR:
    case FREYA_TOK_IN:
    case FREYA_TOK_PIPE_GT:
    case FREYA_TOK_LEFT_ARROW:
        return 1;
    case FREYA_TOK_PLUS:
    case FREYA_TOK_MINUS:
        /* Binary only: a newline after a unary sign is illegal. */
        return at > 0 && can_end_operand(tokens[at - 1].kind);
    default:
        return 0;
    }
}

static int ident_starts_upper(const FreyaToken *token) {
    return token->kind == FREYA_TOK_IDENT && token->text != NULL &&
           token->text[0] >= 'A' && token->text[0] <= 'Z';
}

static int ident_is(const FreyaToken *token, const char *word) {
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
        prev == FREYA_TOK_INTERP_END || prev == FREYA_TOK_INT ||
        prev == FREYA_TOK_FLOAT || prev == FREYA_TOK_CHAR ||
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
    if (tokens[at + 1].kind == FREYA_TOK_INT) {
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
         tokens[at - 2].kind == FREYA_TOK_ARROW ||
         tokens[at - 2].kind == FREYA_TOK_USE ||
         tokens[at - 2].kind == FREYA_TOK_IMPL ||
         tokens[at - 2].kind == FREYA_TOK_FOR)) {
        return 0; /* type, trait, or use qualifier */
    }
    if (at >= 2 && ident_is(&tokens[at - 2], "dyn") &&
        ident_starts_upper(&tokens[at + 1])) {
        return 0; /* dyn module.Trait */
    }
    if (!ident_starts_upper(&tokens[at + 1])) {
        return 1; /* field access: config.host */
    }
    if (at + 2 < count &&
        (tokens[at + 2].kind == FREYA_TOK_LT ||
         tokens[at + 2].kind == FREYA_TOK_DOT)) {
        return 1; /* generic literal or call: mod.Box<int> { ... } */
    }
    return 0;
}

/* Index of the first token of a statement past pub/generator. */
static size_t statement_head(const FreyaToken *tokens, size_t count) {
    size_t at = 0;
    while (at < count &&
           (tokens[at].kind == FREYA_TOK_PUB ||
            tokens[at].kind == FREYA_TOK_GENERATOR)) {
        at++;
    }
    return at < count ? at : count - 1;
}

/* Whether a line may break before tokens[at]. Only parser-legal
   points: after a binary operator or assignment, after a comma
   inside brackets, or before a method/field dot. Never inside a
   string interpolation or a generic argument list. */
static int break_before(const FreyaToken *tokens, size_t count,
                        size_t at, const Layout *layout) {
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
    if (!is_break_operator(tokens, at - 1)) {
        return 0;
    }
    if ((prev == FREYA_TOK_GT || prev == FREYA_TOK_SHR) &&
        layout->generic_depth[at - 1] > 0) {
        return 0; /* a generic closing angle is not an operator */
    }
    head = statement_head(tokens, count);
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

/* Elements: the token stream with comments recovered from the
   gaps between tokens, in source order. A comment sharing a line
   with a preceding token is trailing; any other comment is
   standalone. blank_before records at least one empty line
   before the element. */
typedef struct {
    int is_comment;
    int standalone;
    int blank_before;
    size_t line;
    const FreyaToken *token;
    const char *comment;
    size_t comment_length;
} Element;

typedef struct {
    Element *items;
    size_t count;
    size_t capacity;
    int failed;
} Elements;

static void elements_push(Elements *elements, Element element) {
    if (elements->failed) {
        return;
    }
    if (elements->count == elements->capacity) {
        size_t capacity =
            elements->capacity == 0 ? 64 : elements->capacity * 2;
        Element *grown = (Element *)realloc(
            elements->items, capacity * sizeof *grown);
        if (grown == NULL) {
            elements->failed = 1;
            return;
        }
        elements->items = grown;
        elements->capacity = capacity;
    }
    elements->items[elements->count++] = element;
}

static void build_elements(const char *source, size_t length,
                           const FreyaToken *tokens,
                           size_t token_count, Elements *elements) {
    size_t prev_end = 0;
    size_t current_line = 1;
    size_t last_token_line = 0;
    size_t prev_elem_line = 0;
    int have_prev = 0;
    size_t t;
    memset(elements, 0, sizeof *elements);
    for (t = 0; t < token_count; t++) {
        const FreyaToken *token = &tokens[t];
        size_t pos = prev_end;
        while (pos < token->span.offset) {
            if (pos + 1 < length && source[pos] == '/' &&
                (source[pos + 1] == '/' ||
                 source[pos + 1] == '*')) {
                /* A line comment ends at the newline; a block
                   comment nests and may span lines. The element
                   keeps the comment text verbatim, and the line
                   accounting advances past every newline inside
                   it so following elements keep their lines. */
                size_t end = pos;
                size_t end_line = current_line;
                Element element;
                if (source[pos + 1] == '/') {
                    while (end < length && source[end] != '\n' &&
                           source[end] != '\r') {
                        end++;
                    }
                } else {
                    int depth = 0;
                    while (end < length) {
                        if (end + 1 < length &&
                            source[end] == '/' &&
                            source[end + 1] == '*') {
                            depth++;
                            end += 2;
                        } else if (end + 1 < length &&
                                   source[end] == '*' &&
                                   source[end + 1] == '/') {
                            depth--;
                            end += 2;
                            if (depth == 0) {
                                break;
                            }
                        } else if (source[end] == '\r' ||
                                   source[end] == '\n') {
                            if (source[end] == '\r' &&
                                end + 1 < length &&
                                source[end + 1] == '\n') {
                                end++;
                            }
                            end++;
                            end_line++;
                        } else {
                            end++;
                        }
                    }
                }
                memset(&element, 0, sizeof element);
                element.is_comment = 1;
                element.standalone = last_token_line != current_line;
                element.blank_before =
                    have_prev && current_line > prev_elem_line + 1;
                element.line = current_line;
                element.comment = source + pos;
                element.comment_length = end - pos;
                while (element.comment_length > 0 &&
                       (element.comment[element.comment_length - 1] ==
                            ' ' ||
                        element.comment[element.comment_length - 1] ==
                            '\t')) {
                    element.comment_length--;
                }
                elements_push(elements, element);
                prev_elem_line = end_line;
                current_line = end_line;
                have_prev = 1;
                pos = end;
            } else if (source[pos] == '\r' || source[pos] == '\n') {
                if (source[pos] == '\r' && pos + 1 < length &&
                    source[pos + 1] == '\n') {
                    pos++;
                }
                pos++;
                current_line++;
            } else {
                pos++;
            }
        }
        prev_end = token->span.offset + token->span.length;
        if (token->kind == FREYA_TOK_NEWLINE) {
            if (token->span.length >= 2 &&
                token->span.offset + 1 < length &&
                source[token->span.offset] == '/' &&
                source[token->span.offset + 1] == '*') {
                /* A block comment spanning a newline lexes as
                   this newline token, so the comment text is the
                   token span itself, not a gap before it. */
                Element element;
                size_t end_line = token->span.line;
                size_t k;
                for (k = 0; k < token->span.length; k++) {
                    char ch = source[token->span.offset + k];
                    if (ch == '\r' || ch == '\n') {
                        if (ch == '\r' &&
                            k + 1 < token->span.length &&
                            source[token->span.offset + k + 1] ==
                                '\n') {
                            k++;
                        }
                        end_line++;
                    }
                }
                memset(&element, 0, sizeof element);
                element.is_comment = 1;
                element.standalone =
                    last_token_line != token->span.line;
                element.blank_before =
                    have_prev &&
                    token->span.line > prev_elem_line + 1;
                element.line = token->span.line;
                element.comment = source + token->span.offset;
                element.comment_length = token->span.length;
                elements_push(elements, element);
                prev_elem_line = end_line;
                have_prev = 1;
                current_line = end_line + 1;
                continue;
            }
            current_line = token->span.line + 1;
            continue;
        }
        if (token->kind == FREYA_TOK_EOF) {
            break;
        }
        {
            Element element;
            memset(&element, 0, sizeof element);
            element.blank_before =
                have_prev && token->span.line > prev_elem_line + 1;
            element.line = token->span.line;
            element.token = token;
            elements_push(elements, element);
            prev_elem_line = token->span.line;
            have_prev = 1;
            last_token_line = token->span.line;
            current_line = token->span.line;
        }
    }
}

/* A logical statement: its tokens plus the forced breaks inside
   it. A trailing comment ends a segment with the comment
   attached; a standalone comment and a blank line end a segment
   and stand between segments. Nothing joins across a forced
   break, which keeps comments attached to what they followed. */
typedef enum {
    EVENT_TRAILING_COMMENT,
    EVENT_STANDALONE_COMMENT,
    EVENT_BLANK_LINE
} EventKind;

typedef struct {
    EventKind kind;
    size_t token_pos; /* segment boundary, in statement tokens */
    const char *comment;
    size_t comment_length;
} Event;

typedef struct {
    FreyaToken *tokens;
    size_t count;
    size_t capacity;
    Event *events;
    size_t event_count;
    size_t event_capacity;
    int failed;
} Statement;

static void statement_push_token(Statement *stmt, const FreyaToken *token) {
    if (stmt->failed) {
        return;
    }
    if (stmt->count == stmt->capacity) {
        size_t capacity = stmt->capacity == 0 ? 32 : stmt->capacity * 2;
        FreyaToken *grown = (FreyaToken *)realloc(
            stmt->tokens, capacity * sizeof *grown);
        if (grown == NULL) {
            stmt->failed = 1;
            return;
        }
        stmt->tokens = grown;
        stmt->capacity = capacity;
    }
    stmt->tokens[stmt->count++] = *token;
}

static void statement_push_event(Statement *stmt, EventKind kind,
                                 const Element *comment) {
    Event event;
    if (stmt->failed) {
        return;
    }
    if (stmt->event_count == stmt->event_capacity) {
        size_t capacity =
            stmt->event_capacity == 0 ? 8 : stmt->event_capacity * 2;
        Event *grown = (Event *)realloc(stmt->events,
                                        capacity * sizeof *grown);
        if (grown == NULL) {
            stmt->failed = 1;
            return;
        }
        stmt->events = grown;
        stmt->event_capacity = capacity;
    }
    memset(&event, 0, sizeof event);
    event.kind = kind;
    event.token_pos = stmt->count;
    if (comment != NULL) {
        event.comment = comment->comment;
        event.comment_length = comment->comment_length;
    }
    stmt->events[stmt->event_count++] = event;
}

/* Block nesting kinds. A match block's direct children are arms,
   whose colon opens the arm body; every other block is plain. */
typedef enum {
    BLOCK_PLAIN,
    BLOCK_MATCH,
    BLOCK_ARM
} BlockKind;

typedef struct {
    BlockKind *items;
    size_t count;
    size_t capacity;
    int failed;
} BlockStack;

static void block_push(BlockStack *stack, BlockKind kind) {
    if (stack->failed) {
        return;
    }
    if (stack->count == stack->capacity) {
        size_t capacity = stack->capacity == 0 ? 16 : stack->capacity * 2;
        BlockKind *grown = (BlockKind *)realloc(
            stack->items, capacity * sizeof *grown);
        if (grown == NULL) {
            stack->failed = 1;
            return;
        }
        stack->items = grown;
        stack->capacity = capacity;
    }
    stack->items[stack->count++] = kind;
}

/* Whether the statement's last colon is the conditional's colon:
   an unmatched spaced '?' at the colon's bracket depth. */
static int is_ternary_colon(const FreyaToken *tokens, size_t count) {
    int bracket = 0;
    int colon_bracket = 0;
    size_t i;
    /* Bracket depth before the last token. */
    for (i = 0; i + 1 < count; i++) {
        if (is_open_bracket(tokens[i].kind)) {
            colon_bracket++;
        } else if (is_close_bracket(tokens[i].kind)) {
            colon_bracket--;
        }
    }
    {
        int unmatched = 0;
        bracket = 0;
        for (i = 0; i + 1 < count; i++) {
            if (tokens[i].kind == FREYA_TOK_QUESTION &&
                bracket == colon_bracket &&
                !token_adjacent(tokens, i)) {
                unmatched++;
            } else if (tokens[i].kind == FREYA_TOK_COLON &&
                       bracket == colon_bracket && unmatched > 0) {
                unmatched--;
            }
            if (is_open_bracket(tokens[i].kind)) {
                bracket++;
            } else if (is_close_bracket(tokens[i].kind)) {
                bracket--;
            }
        }
        return unmatched > 0;
    }
}

static int has_unmatched_ternary(const FreyaToken *tokens,
                                 size_t count) {
    int bracket = 0;
    int unmatched[64];
    size_t i;
    memset(unmatched, 0, sizeof unmatched);
    for (i = 0; i < count; i++) {
        int depth = bracket < 0 ? 0 : bracket > 63 ? 63 : bracket;
        if (tokens[i].kind == FREYA_TOK_QUESTION &&
            !token_adjacent(tokens, i)) {
            unmatched[depth]++;
        } else if (tokens[i].kind == FREYA_TOK_COLON &&
                   unmatched[depth] > 0) {
            unmatched[depth]--;
        }
        if (is_open_bracket(tokens[i].kind)) {
            bracket++;
        } else if (is_close_bracket(tokens[i].kind)) {
            bracket--;
        }
    }
    for (i = 0; i < 64; i++) {
        if (unmatched[i] > 0) {
            return 1;
        }
    }
    return 0;
}

/* Tentative generic depth at the end of a partial statement,
   counting only angle brackets that are surely generic: after
   impl, after a declaration name, after a capitalized type name,
   or a closed generic argument list. A comparison in a default
   value or guard must not count, or its colon would read as a
   bound colon instead of a block colon. */
static int tentative_generic_depth(const FreyaToken *tokens,
                                   size_t count) {
    int depth = 0;
    size_t i;
    for (i = 0; i < count; i++) {
        if (tokens[i].kind == FREYA_TOK_LT && i > 0) {
            int generic = 0;
            if (tokens[i - 1].kind == FREYA_TOK_IMPL) {
                generic = 1;
            } else if (tokens[i - 1].kind == FREYA_TOK_IDENT &&
                       i >= 2 &&
                       (tokens[i - 2].kind == FREYA_TOK_FUNCTION ||
                        tokens[i - 2].kind == FREYA_TOK_STRUCT ||
                        tokens[i - 2].kind == FREYA_TOK_ENUM ||
                        tokens[i - 2].kind == FREYA_TOK_TRAIT ||
                        ident_is(&tokens[i - 2], "class"))) {
                generic = 1;
            } else if (ident_starts_upper(&tokens[i - 1])) {
                generic = 1;
            } else if (is_generic_lt(tokens, count, i)) {
                generic = 1;
            }
            if (generic) {
                depth++;
            }
        } else if (tokens[i].kind == FREYA_TOK_GT && depth > 0) {
            depth--;
        } else if (tokens[i].kind == FREYA_TOK_SHR && depth > 0) {
            depth -= 2;
            if (depth < 0) {
                depth = 0;
            }
        }
    }
    return depth;
}

/* Whether the statement's last token is a lambda block colon:
   fn ( params ) -> Type : with no assignment, fat arrow, or
   argument comma between the arrow and the colon. */
static int is_lambda_colon(const FreyaToken *tokens, size_t count) {
    size_t i;
    for (i = 0; i < count; i++) {
        size_t j;
        int bracket = 0;
        if (tokens[i].kind != FREYA_TOK_FN || i + 1 >= count ||
            tokens[i + 1].kind != FREYA_TOK_LPAREN) {
            continue;
        }
        j = i + 1;
        do {
            if (is_open_bracket(tokens[j].kind)) {
                bracket++;
            } else if (is_close_bracket(tokens[j].kind)) {
                bracket--;
            }
            j++;
        } while (j < count && bracket > 0);
        if (j >= count || tokens[j].kind != FREYA_TOK_ARROW) {
            continue;
        }
        bracket = 0;
        for (j = j + 1; j + 1 < count; j++) {
            if (is_open_bracket(tokens[j].kind)) {
                bracket++;
            } else if (is_close_bracket(tokens[j].kind)) {
                bracket--;
            } else if (bracket == 0 &&
                       (tokens[j].kind == FREYA_TOK_ASSIGN ||
                        tokens[j].kind == FREYA_TOK_FAT_ARROW ||
                        tokens[j].kind == FREYA_TOK_COMMA)) {
                break;
            }
        }
        if (j + 1 == count) {
            return 1;
        }
    }
    return 0;
}

/* Whether the statement ends with a colon opening a block, as
   opposed to a ternary, bound, named-argument, struct-field, or
   map colon, after which the statement continues. */
static int is_block_colon(const FreyaToken *tokens, size_t count,
                          const BlockStack *stack, int rel_bracket,
                          int outer_bracket) {
    size_t head;
    FreyaTokenKind first;
    if (count > 0 && ident_is(&tokens[count - 1], "do")) {
        return 1; /* concise do block */
    }
    if (count == 0 || tokens[count - 1].kind != FREYA_TOK_COLON) {
        return 0;
    }
    if (is_ternary_colon(tokens, count)) {
        return 0;
    }
    head = statement_head(tokens, count);
    first = tokens[head].kind;
    if (first == FREYA_TOK_IF || first == FREYA_TOK_ELIF ||
        first == FREYA_TOK_ELSE || first == FREYA_TOK_WHILE ||
        first == FREYA_TOK_FOR || first == FREYA_TOK_MATCH) {
        return 1;
    }
    if (stack->count > 0 &&
        stack->items[stack->count - 1] == BLOCK_MATCH &&
        first != FREYA_TOK_END) {
        return 1; /* a match arm header */
    }
    if (first == FREYA_TOK_FUNCTION || first == FREYA_TOK_STRUCT ||
        first == FREYA_TOK_ENUM || first == FREYA_TOK_TRAIT ||
        first == FREYA_TOK_IMPL ||
        ident_is(&tokens[head], "class") ||
        ident_is(&tokens[head], "property") ||
        ident_is(&tokens[head], "init") ||
        ident_is(&tokens[head], "test") ||
        ident_is(&tokens[head], "setup") ||
        ident_is(&tokens[head], "teardown")) {
        /* A bound colon inside unclosed type parameters is not
           the header colon: function foo<T: Show>(...): */
        return tentative_generic_depth(tokens, count) == 0;
    }
    if (first == FREYA_TOK_END || first == FREYA_TOK_ELSE ||
        first == FREYA_TOK_ELIF) {
        return 1; /* end closing a lambda in an arm header, etc. */
    }
    if (is_lambda_colon(tokens, count)) {
        return 1;
    }
    if (tentative_generic_depth(tokens, count) > 0) {
        return 0;
    }
    return rel_bracket == 0 && outer_bracket == 0;
}

/* Whether the logical statement continues on the next physical
   line, whose first token is next. Brackets opened inside the
   statement, a trailing binary operator or assignment, and a
   leading method dot continue it; a block colon, a following
   end/else/elif, and a bare return/yield end it. The bracket
   test is relative to the statement start, so statements inside
   a lambda block nested in a call stay separate however deep
   the outer brackets are. */
static int statement_continues(const Statement *stmt, int rel_bracket,
                               int outer_bracket,
                               const BlockStack *stack,
                               const FreyaToken *next) {
    const FreyaToken *tokens = stmt->tokens;
    size_t count = stmt->count;
    FreyaTokenKind last = tokens[count - 1].kind;
    if (next->kind == FREYA_TOK_END || next->kind == FREYA_TOK_ELSE ||
        next->kind == FREYA_TOK_ELIF) {
        return 0;
    }
    if (is_block_colon(tokens, count, stack, rel_bracket,
                       outer_bracket)) {
        return 0;
    }
    if (last == FREYA_TOK_RETURN || last == FREYA_TOK_YIELD) {
        return 0; /* a bare return takes no value from the next line */
    }
    if (rel_bracket > 0) {
        return 1;
    }
    if (next->kind == FREYA_TOK_DOT) {
        return 1; /* leading .method */
    }
    if ((next->kind == FREYA_TOK_GT || next->kind == FREYA_TOK_SHR ||
         next->kind == FREYA_TOK_COMMA) &&
        tentative_generic_depth(tokens, count) > 0) {
        return 1; /* a generic argument list split before its close */
    }
    if (is_close_bracket(next->kind) && outer_bracket + rel_bracket > 0) {
        return 1; /* a closing bracket of an outer construct */
    }
    if (next->kind == FREYA_TOK_COLON &&
        has_unmatched_ternary(tokens, count)) {
        return 1;
    }
    if (is_break_operator(tokens, count - 1)) {
        if (last == FREYA_TOK_GT || last == FREYA_TOK_SHR) {
            /* A generic closing angle ends the statement; only a
               comparison continues it. */
            int depth = 0;
            size_t i;
            for (i = 0; i + 1 < count; i++) {
                if (is_generic_lt(tokens, count, i)) {
                    depth++;
                } else if (tokens[i].kind == FREYA_TOK_GT &&
                           depth > 0) {
                    depth--;
                } else if (tokens[i].kind == FREYA_TOK_SHR &&
                           depth > 0) {
                    depth -= 2;
                    if (depth < 0) {
                        depth = 0;
                    }
                }
            }
            return depth == 0;
        }
        return 1;
    }
    if (last == FREYA_TOK_COMMA || last == FREYA_TOK_COLON ||
        last == FREYA_TOK_AT || last == FREYA_TOK_IF) {
        return 1;
    }
    if (last == FREYA_TOK_QUESTION &&
        !token_adjacent(tokens, count - 1)) {
        return 1; /* the conditional's '?' */
    }
    return 0;
}

static void emit_line(Buffer *out, const char *source,
                      const Statement *stmt, const Layout *layout,
                      size_t start, size_t end, int indent,
                      const Event *trailing) {
    size_t i;
    buffer_append_tabs(out, indent);
    for (i = start; i < end; i++) {
        if (i > start && layout->space_before[i]) {
            buffer_append_char(out, ' ');
        }
        if (stmt->tokens[i].kind == FREYA_TOK_INTERP_MID ||
            stmt->tokens[i].kind == FREYA_TOK_INTERP_END) {
            /* The resume chunk's span starts after the closing
               brace of the interpolation. */
            buffer_append_char(out, '}');
        }
        buffer_append(out, source + stmt->tokens[i].span.offset,
                      stmt->tokens[i].span.length);
    }
    if (trailing != NULL) {
        buffer_append(out, "  ", 2);
        buffer_append(out, trailing->comment, trailing->comment_length);
    }
    buffer_append_char(out, '\n');
}

static int continuation_indent(const Statement *stmt, size_t start,
                               size_t end, int stmt_indent) {
    if (is_close_bracket(stmt->tokens[start].kind) &&
        !(start + 1 < end &&
          stmt->tokens[start + 1].kind == FREYA_TOK_DOT)) {
        return stmt_indent;
    }
    return stmt_indent + 1;
}

/* Emits one forced segment, wrapping at FORMAT_WIDTH columns.
   Among the break points that fit on the line, the shallowest
   bracket depth wins and the latest such point is taken, so a
   call breaks between its arguments before it breaks inside
   one, and a chain breaks before a method before it breaks
   inside a lambda argument. A segment with no fitting break
   point breaks at its first break point, and a segment with
   none stays long. */
static void emit_segment(Buffer *out, const char *source,
                         const Statement *stmt, const Layout *layout,
                         size_t start, size_t end, int stmt_indent,
                         int first_indent, const Event *trailing) {
    size_t line_start = start;
    int first_line = 1;
    while (line_start < end) {
        int indent = first_line
                         ? first_indent
                         : continuation_indent(stmt, line_start, end,
                                               stmt_indent);
        size_t at;
        size_t best = 0;
        int best_depth = 0;
        size_t first_candidate = 0;
        if (segment_width(layout, line_start, end, indent) <=
            FORMAT_WIDTH) {
            emit_line(out, source, stmt, layout, line_start, end,
                      indent, trailing);
            return;
        }
        for (at = line_start + 1; at < end; at++) {
            if (layout->break_depth[at] < 0) {
                continue;
            }
            if (first_candidate == 0) {
                first_candidate = at;
            }
            if (segment_width(layout, line_start, at, indent) >
                FORMAT_WIDTH) {
                break; /* widths only grow from here */
            }
            if (best == 0 || layout->break_depth[at] <= best_depth) {
                best = at;
                best_depth = layout->break_depth[at];
            }
        }
        if (best == 0) {
            best = first_candidate;
        }
        if (best == 0) {
            emit_line(out, source, stmt, layout, line_start, end,
                      indent, trailing);
            return;
        }
        emit_line(out, source, stmt, layout, line_start, best, indent,
                  NULL);
        line_start = best;
        first_line = 0;
    }
    if (trailing != NULL && start == end) {
        /* Unreachable in collected statements; keep the comment. */
        buffer_append_tabs(out, stmt_indent + 1);
        buffer_append(out, trailing->comment, trailing->comment_length);
        buffer_append_char(out, '\n');
    }
}

static void emit_statement(Buffer *out, const char *source,
                           const Statement *stmt, int stmt_indent,
                           int outer_bracket, int concise) {
    Layout layout;
    size_t segment_start = 0;
    size_t e;
    if (!layout_build(source, stmt->tokens, stmt->count,
                      outer_bracket, concise, &layout)) {
        out->failed = 1;
        return;
    }
    for (e = 0; e < stmt->event_count; e++) {
        const Event *event = &stmt->events[e];
        int first_indent =
            segment_start == 0
                ? stmt_indent
                : segment_start < event->token_pos
                      ? continuation_indent(stmt, segment_start,
                                            event->token_pos,
                                            stmt_indent)
                      : stmt_indent + 1;
        if (event->kind == EVENT_TRAILING_COMMENT) {
            emit_segment(out, source, stmt, &layout, segment_start,
                         event->token_pos, stmt_indent, first_indent,
                         event);
        } else {
            emit_segment(out, source, stmt, &layout, segment_start,
                         event->token_pos, stmt_indent, first_indent,
                         NULL);
            if (event->kind == EVENT_STANDALONE_COMMENT) {
                buffer_append_tabs(out, stmt_indent + 1);
                buffer_append(out, event->comment,
                              event->comment_length);
                buffer_append_char(out, '\n');
            } else {
                buffer_append_char(out, '\n');
            }
        }
        segment_start = event->token_pos;
    }
    emit_segment(out, source, stmt, &layout, segment_start, stmt->count,
                 stmt_indent,
                 segment_start == 0
                     ? stmt_indent
                     : segment_start < stmt->count
                           ? continuation_indent(stmt, segment_start,
                                                 stmt->count,
                                                 stmt_indent)
                           : stmt_indent + 1,
                 NULL);
    layout_free(&layout);
}

char *freya_format_source(FreyaArena *arena, const char *source,
                          size_t length, FreyaDiagList *diags) {
    FreyaLexResult lexed = freya_lex(arena, source, length, diags);
    const FreyaToken *tokens =
        (const FreyaToken *)lexed.tokens.items;
    size_t token_count = lexed.tokens.count;
    Elements elements;
    BlockStack stack;
    Buffer out;
    size_t at = 0;
    int bracket_depth = 0;
    int wrote = 0;
    int concise = 0;
    memset(&stack, 0, sizeof stack);
    memset(&out, 0, sizeof out);
    if (freya_diag_has_errors(diags)) {
        return NULL;
    }
    {
        /* Concise mode is per file and explicit in the header;
           the formatter must preserve its adjacency rules. */
        size_t probe = 0;
        while (probe < token_count &&
               tokens[probe].kind == FREYA_TOK_NEWLINE) {
            probe++;
        }
        if (probe + 3 < token_count &&
            tokens[probe].kind == FREYA_TOK_IDENT &&
            tokens[probe].text != NULL &&
            strcmp(tokens[probe].text, "enable") == 0 &&
            tokens[probe + 1].kind == FREYA_TOK_COLON &&
            tokens[probe + 2].kind == FREYA_TOK_IDENT &&
            tokens[probe + 2].text != NULL &&
            strcmp(tokens[probe + 2].text, "concise") == 0 &&
            tokens[probe + 3].kind == FREYA_TOK_SEMICOLON) {
            concise = 1;
        }
    }
    build_elements(source, length, tokens, token_count, &elements);
    if (elements.failed) {
        free(elements.items);
        return NULL;
    }
    while (at < elements.count) {
        const Element *element = &elements.items[at];
        Statement stmt;
        int rel_bracket = 0;
        int stmt_indent;
        size_t head;
        FreyaTokenKind first;
        int is_header;
        if (element->is_comment) {
            /* A standalone comment between statements. Trailing
               comments are consumed by their statement. */
            if (wrote && element->blank_before) {
                buffer_append_char(&out, '\n');
            }
            buffer_append_tabs(&out, (int)stack.count);
            buffer_append(&out, element->comment,
                          element->comment_length);
            buffer_append_char(&out, '\n');
            wrote = 1;
            at++;
            continue;
        }
        if (wrote && element->blank_before) {
            buffer_append_char(&out, '\n');
        }
        memset(&stmt, 0, sizeof stmt);
        /* Collect one logical statement. */
        for (;;) {
            const Element *token_element = &elements.items[at];
            size_t next;
            statement_push_token(&stmt, token_element->token);
            if (is_open_bracket(token_element->token->kind)) {
                rel_bracket++;
            } else if (is_close_bracket(token_element->token->kind)) {
                rel_bracket--;
            }
            at++;
            if (at < elements.count && elements.items[at].is_comment &&
                !elements.items[at].standalone) {
                statement_push_event(&stmt, EVENT_TRAILING_COMMENT,
                                     &elements.items[at]);
                at++;
            }
            next = at;
            while (next < elements.count &&
                   elements.items[next].is_comment) {
                next++;
            }
            if (next >= elements.count) {
                break;
            }
            if (elements.items[next].line ==
                stmt.tokens[stmt.count - 1].span.line) {
                continue; /* same physical line */
            }
            if (!statement_continues(&stmt, rel_bracket, bracket_depth,
                                     &stack,
                                     elements.items[next].token)) {
                break;
            }
            while (at < next) {
                if (elements.items[at].blank_before) {
                    statement_push_event(&stmt, EVENT_BLANK_LINE, NULL);
                }
                statement_push_event(&stmt, EVENT_STANDALONE_COMMENT,
                                     &elements.items[at]);
                at++;
            }
            if (elements.items[next].blank_before) {
                statement_push_event(&stmt, EVENT_BLANK_LINE, NULL);
            }
        }
        if (stmt.failed || stack.failed) {
            free(stmt.tokens);
            free(stmt.events);
            free(elements.items);
            free(stack.items);
            free(out.data);
            return NULL;
        }
        head = statement_head(stmt.tokens, stmt.count);
        first = stmt.tokens[head].kind;
        if (first == FREYA_TOK_END || first == FREYA_TOK_ELSE ||
            first == FREYA_TOK_ELIF) {
            stmt_indent = stack.count > 0 ? (int)stack.count - 1 : 0;
        } else {
            stmt_indent = (int)stack.count;
        }
        is_header = is_block_colon(stmt.tokens, stmt.count, &stack,
                                   rel_bracket, bracket_depth);
        emit_statement(&out, source, &stmt, stmt_indent,
                       bracket_depth, concise);
        wrote = 1;
        bracket_depth += rel_bracket;
        if (bracket_depth < 0) {
            bracket_depth = 0;
        }
        /* Block nesting for the next statement. */
        if (first == FREYA_TOK_END) {
            if (stack.count > 0) {
                stack.count--;
            }
            if (is_header) {
                block_push(&stack,
                           stack.count > 0 &&
                                   stack.items[stack.count - 1] ==
                                       BLOCK_MATCH
                               ? BLOCK_ARM
                               : BLOCK_PLAIN);
            }
        } else if (first == FREYA_TOK_ELSE ||
                   first == FREYA_TOK_ELIF) {
            /* The block stays open; only this header dedents. */
        } else if (is_header) {
            BlockKind kind = BLOCK_PLAIN;
            if (first == FREYA_TOK_MATCH) {
                kind = BLOCK_MATCH;
            } else if (stack.count > 0 &&
                       stack.items[stack.count - 1] == BLOCK_MATCH) {
                kind = BLOCK_ARM;
            }
            block_push(&stack, kind);
        }
        free(stmt.tokens);
        free(stmt.events);
        if (out.failed || stack.failed) {
            free(elements.items);
            free(stack.items);
            free(out.data);
            return NULL;
        }
    }
    free(elements.items);
    free(stack.items);
    if (out.count == 0) {
        buffer_append_char(&out, '\n');
    }
    if (out.failed) {
        free(out.data);
        return NULL;
    }
    return out.data;
}

static char *read_entire_file(const char *path, size_t *length_out) {
    FILE *file = fopen(path, "rb");
    char *data = NULL;
    size_t count = 0;
    size_t capacity = 0;
    if (file == NULL) {
        return NULL;
    }
    for (;;) {
        size_t got;
        if (count + 4096 + 1 > capacity) {
            size_t grown_capacity =
                capacity == 0 ? 8192 : capacity * 2;
            char *grown =
                (char *)realloc(data, grown_capacity);
            if (grown == NULL) {
                free(data);
                fclose(file);
                return NULL;
            }
            data = grown;
            capacity = grown_capacity;
        }
        got = fread(data + count, 1, 4096, file);
        count += got;
        if (got < 4096) {
            if (ferror(file)) {
                free(data);
                fclose(file);
                return NULL;
            }
            break;
        }
    }
    fclose(file);
    data[count] = '\0';
    *length_out = count;
    return data;
}

int freya_fmt_command(int argc, char **argv, FILE *out, FILE *err) {
    int check_only = 0;
    int status = 0;
    int i;
    int files = 0;
    for (i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--check") == 0) {
            check_only = 1;
        } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            fprintf(err, "freya fmt: unknown option '%s'\n", argv[i]);
            return 2;
        }
    }
    for (i = 2; i < argc; i++) {
        const char *path = argv[i];
        size_t length = 0;
        char *source;
        char *formatted;
        FreyaArena *arena;
        FreyaDiagList diags;
        if (strcmp(path, "--check") == 0) {
            continue;
        }
        files++;
        source = read_entire_file(path, &length);
        if (source == NULL) {
            fprintf(err, "freya: cannot read '%s'\n", path);
            status = 2;
            continue;
        }
        arena = freya_arena_new();
        freya_diag_init(&diags);
        formatted = freya_format_source(arena, source, length, &diags);
        if (formatted == NULL) {
            freya_diag_print(&diags, path, err);
            if (status == 0) {
                status = 1;
            }
        } else if (strcmp(formatted, source) != 0) {
            if (check_only) {
                fprintf(out, "%s\n", path);
                if (status == 0) {
                    status = 1;
                }
            } else {
                FILE *file = fopen(path, "wb");
                if (file == NULL ||
                    fwrite(formatted, 1, strlen(formatted), file) !=
                        strlen(formatted) ||
                    fclose(file) != 0) {
                    fprintf(err, "freya: cannot write '%s'\n", path);
                    status = 2;
                }
            }
        }
        free(formatted);
        free(source);
        freya_arena_free(arena);
    }
    if (files == 0) {
        fputs("freya fmt: expected at least one file\n", err);
        return 2;
    }
    return status;
}
