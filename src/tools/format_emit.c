#include <stdlib.h>
#include <string.h>

#include "freya/lexer.h"
#include "freya/tools.h"
#include "tools/format_internal.h"

/* FreyaFormatElements: the token stream with comments recovered from the
   gaps between tokens, in source order. A comment sharing a line
   with a preceding token is trailing; any other comment is
   standalone. blank_before records at least one empty line
   before the element. */
static void elements_push(FreyaFormatElements *elements, FreyaFormatElement element) {
    if (elements->failed) {
        return;
    }
    if (elements->count == elements->capacity) {
        size_t capacity =
            elements->capacity == 0 ? 64 : elements->capacity * 2;
        FreyaFormatElement *grown = (FreyaFormatElement *)realloc(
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

void freya_format_build_elements(const char *source, size_t length,
                           const FreyaToken *tokens,
                           size_t token_count, FreyaFormatElements *elements) {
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
                source[pos + 1] == '*') {
                /* A block comment nests and may span lines.
                   The element keeps the comment text verbatim,
                   and the line accounting advances past every
                   newline inside it so following elements keep
                   their lines. */
                size_t end = pos;
                size_t end_line = current_line;
                FreyaFormatElement element;
                {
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
                FreyaFormatElement element;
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
            FreyaFormatElement element;
            memset(&element, 0, sizeof element);
            element.blank_before =
                have_prev && token->span.line > prev_elem_line + 1;
            element.line = token->span.line;
            element.token = token;
            elements_push(elements, element);
            prev_elem_line = token->span.line;
            if (token->kind == FREYA_TOK_COMMENT_BLOCK) {
                /* The block token spans many lines; the
                   declaration after END COMMENT is adjacent,
                   not separated by a blank line. */
                size_t k;
                for (k = 0; k < token->span.length; k++) {
                    char ch = source[token->span.offset + k];
                    if (ch == '\n' ||
                        (ch == '\r' &&
                         (k + 1 >= token->span.length ||
                          source[token->span.offset + k + 1] !=
                              '\n'))) {
                        prev_elem_line++;
                    }
                }
            }
            have_prev = 1;
            last_token_line = token->span.line;
            current_line = token->span.line;
        }
    }
}

void freya_format_statement_push_token(FreyaFormatStatement *stmt, const FreyaToken *token) {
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

void freya_format_statement_push_event(FreyaFormatStatement *stmt, FreyaFormatEventKind kind,
                                 const FreyaFormatElement *comment) {
    FreyaFormatEvent event;
    if (stmt->failed) {
        return;
    }
    if (stmt->event_count == stmt->event_capacity) {
        size_t capacity =
            stmt->event_capacity == 0 ? 8 : stmt->event_capacity * 2;
        FreyaFormatEvent *grown = (FreyaFormatEvent *)realloc(stmt->events,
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

void freya_format_block_push(FreyaFormatBlockStack *stack, FreyaFormatBlockKind kind) {
    if (stack->failed) {
        return;
    }
    if (stack->count == stack->capacity) {
        size_t capacity = stack->capacity == 0 ? 16 : stack->capacity * 2;
        FreyaFormatBlockKind *grown = (FreyaFormatBlockKind *)realloc(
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

/* Tentative generic depth at the end of a partial statement,
   counting only angle brackets that are surely generic: after
   implement, after a declaration name, after a capitalized type name,
   or a closed generic argument list. A comparison in a default
   value or guard must not count, or its colon would read as a
   bound colon instead of a block colon. */
static int tentative_generic_depth(const FreyaToken *tokens,
                                   size_t count) {
    int depth = 0;
    size_t i;
    unsigned char *generic_lt =
        (unsigned char *)malloc(count == 0 ? 1 : count);
    if (generic_lt == NULL) {
        return 0;
    }
    freya_format_generic_lt_all(tokens, count, generic_lt);
    for (i = 0; i < count; i++) {
        if (tokens[i].kind == FREYA_TOK_LT && i > 0) {
            int generic = 0;
            if (tokens[i - 1].kind == FREYA_TOK_IMPLEMENT) {
                generic = 1;
            } else if (tokens[i - 1].kind == FREYA_TOK_IDENT &&
                       i >= 2 &&
                       (tokens[i - 2].kind == FREYA_TOK_FUNCTION ||
                        tokens[i - 2].kind == FREYA_TOK_STRUCT ||
                        tokens[i - 2].kind == FREYA_TOK_ENUM ||
                        tokens[i - 2].kind == FREYA_TOK_TRAIT ||
                        freya_format_ident_is(&tokens[i - 2], "CLASS"))) {
                generic = 1;
            } else if (freya_format_ident_starts_upper(&tokens[i - 1])) {
                generic = 1;
            } else if (generic_lt[i]) {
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
    free(generic_lt);
    return depth;
}

/* Whether the statement's last token is an anonymous
   function block colon: anonymous function [capture x]
   ( params ) returns Type : with no assignment, fat arrow,
   or argument comma between returns and the colon. */
static int is_lambda_colon(const FreyaToken *tokens, size_t count) {
    size_t i;
    for (i = 0; i < count; i++) {
        size_t j;
        int bracket = 0;
        if (freya_format_ident_is(&tokens[i], "ANONYMOUS") &&
                   i + 2 < count &&
                   tokens[i + 1].kind == FREYA_TOK_FUNCTION) {
            j = i + 2;
            if (j < count &&
                freya_format_ident_is(&tokens[j], "AUTO")) {
                j++;
            }
            if (j < count &&
                freya_format_ident_is(&tokens[j], "CAPTURE")) {
                /* Bracketless capture list ends at the
                   parameter parenthesis. */
                j++;
                while (j < count &&
                       tokens[j].kind != FREYA_TOK_LPAREN) {
                    j++;
                }
            }
            if (j >= count || tokens[j].kind != FREYA_TOK_LPAREN) {
                continue;
            }
        } else {
            continue;
        }
        do {
            if (freya_format_is_open_bracket(tokens[j].kind)) {
                bracket++;
            } else if (freya_format_is_close_bracket(tokens[j].kind)) {
                bracket--;
            }
            j++;
        } while (j < count && bracket > 0);
        if (j >= count ||
            !freya_format_ident_is(&tokens[j], "RETURNS")) {
            continue;
        }
        bracket = 0;
        for (j = j + 1; j + 1 < count; j++) {
            if (freya_format_is_open_bracket(tokens[j].kind)) {
                bracket++;
            } else if (freya_format_is_close_bracket(tokens[j].kind)) {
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
   opposed to a bound, named-argument, struct-field, or
   map colon, after which the statement continues. */
int freya_format_is_block_colon(const FreyaToken *tokens, size_t count,
                          const FreyaFormatBlockStack *stack, int rel_bracket,
                          int outer_bracket) {
    size_t head;
    FreyaTokenKind first;
    if (count == 0 || tokens[count - 1].kind != FREYA_TOK_COLON) {
        return 0;
    }
    head = freya_format_statement_head(tokens, count);
    first = tokens[head].kind;
    if (first == FREYA_TOK_IF ||
        first == FREYA_TOK_ELSE || first == FREYA_TOK_WHILE ||
        first == FREYA_TOK_FOR || first == FREYA_TOK_MATCH) {
        return 1;
    }
    if (freya_format_ident_is(&tokens[head], "SELECT") &&
        head + 1 < count &&
        tokens[head + 1].kind == FREYA_TOK_COLON) {
        return 1; /* a select header */
    }
    if (stack->count > 0 &&
        stack->items[stack->count - 1] == BLOCK_MATCH &&
        first != FREYA_TOK_END) {
        return 1; /* a match arm header */
    }
    if (stack->count > 0 &&
        stack->items[stack->count - 1] == BLOCK_SELECT &&
        (freya_format_ident_is(&tokens[head], "CASE") ||
         freya_format_ident_is(&tokens[head], "DEFAULT"))) {
        return 1; /* a select arm header */
    }
    if (first == FREYA_TOK_FUNCTION || first == FREYA_TOK_STRUCT ||
        first == FREYA_TOK_ENUM || first == FREYA_TOK_TRAIT ||
        first == FREYA_TOK_IMPLEMENT ||
        freya_format_ident_is(&tokens[head], "CLASS") ||
        freya_format_ident_is(&tokens[head], "PROPERTY") ||
        freya_format_ident_is(&tokens[head], "CONSTRUCTOR") ||
        freya_format_ident_is(&tokens[head], "init") ||
        freya_format_ident_is(&tokens[head], "TEST") ||
        freya_format_ident_is(&tokens[head], "SETUP") ||
        freya_format_ident_is(&tokens[head], "TEARDOWN")) {
        /* A bound colon inside unclosed type parameters is not
           the header colon: function foo<T: Show>(...): */
        return tentative_generic_depth(tokens, count) == 0;
    }
    if (first == FREYA_TOK_END || first == FREYA_TOK_ELSE) {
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
int freya_format_statement_continues(const FreyaFormatStatement *stmt, int rel_bracket,
                               int outer_bracket,
                               const FreyaFormatBlockStack *stack,
                               const FreyaToken *next) {
    const FreyaToken *tokens = stmt->tokens;
    size_t count = stmt->count;
    FreyaTokenKind last = tokens[count - 1].kind;
    if (next->kind == FREYA_TOK_END || next->kind == FREYA_TOK_ELSE) {
        return 0;
    }
    if (freya_format_is_block_colon(tokens, count, stack, rel_bracket,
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
    if (freya_format_is_close_bracket(next->kind) && outer_bracket + rel_bracket > 0) {
        return 1; /* a closing bracket of an outer construct */
    }
    if (next->kind == FREYA_TOK_WHEN ||
        freya_format_ident_is(next, "OTHERWISE")) {
        return 1; /* a conditional split before WHEN/OTHERWISE */
    }
    if (freya_format_is_break_operator(tokens, count - 1)) {
        if (last == FREYA_TOK_GT || last == FREYA_TOK_SHR) {
            /* A generic closing angle ends the statement; only a
               comparison continues it. */
            int depth = 0;
            size_t i;
            unsigned char *generic_lt =
                (unsigned char *)malloc(count == 0 ? 1 : count);
            if (generic_lt == NULL) {
                return 1;
            }
            freya_format_generic_lt_all(tokens, count,
                                        generic_lt);
            for (i = 0; i + 1 < count; i++) {
                if (generic_lt[i]) {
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
            free(generic_lt);
            return depth == 0;
        }
        return 1;
    }
    if (last == FREYA_TOK_COMMA || last == FREYA_TOK_COLON ||
        last == FREYA_TOK_AT || last == FREYA_TOK_IF) {
        return 1;
    }
    if (last == FREYA_TOK_QUESTION &&
        !freya_format_token_adjacent(tokens, count - 1)) {
        return 1; /* the conditional's '?' */
    }
    return 0;
}

static void emit_line(FreyaFormatBuffer *out, const char *source,
                      const FreyaFormatStatement *stmt, const FreyaFormatLayout *layout,
                      size_t start, size_t end, int indent,
                      const FreyaFormatEvent *trailing) {
    size_t i;
    freya_format_buffer_append_indent(out, indent);
    for (i = start; i < end; i++) {
        if (i > start && layout->space_before[i]) {
            freya_format_buffer_append_character(out, ' ');
        }
        if (stmt->tokens[i].kind == FREYA_TOK_INTERP_MID ||
            stmt->tokens[i].kind == FREYA_TOK_INTERP_END) {
            /* The resume chunk's span starts after the closing
               brace of the interpolation. */
            freya_format_buffer_append_character(out, '}');
        }
        freya_format_buffer_append(out, source + stmt->tokens[i].span.offset,
                      stmt->tokens[i].span.length);
    }
    if (trailing != NULL) {
        freya_format_buffer_append(out, "  ", 2);
        freya_format_buffer_append(out, trailing->comment, trailing->comment_length);
    }
    freya_format_buffer_append_character(out, '\n');
}

static int continuation_indent(const FreyaFormatStatement *stmt, size_t start,
                               size_t end, int stmt_indent) {
    if (freya_format_is_close_bracket(stmt->tokens[start].kind) &&
        !(start + 1 < end &&
          stmt->tokens[start + 1].kind == FREYA_TOK_DOT)) {
        return stmt_indent;
    }
    if (stmt->tokens[start].kind == FREYA_TOK_END) {
        /* A wrapped ARRAY literal closes half a tab past the
           statement, like a block END past its opener. */
        return stmt_indent + 1;
    }
    return stmt_indent + FORMAT_INDENT_UNIT;
}

/* Emits one forced segment, wrapping at FORMAT_WIDTH columns.
   Among the break points that fit on the line, the shallowest
   bracket depth wins and the latest such point is taken, so a
   call breaks between its arguments before it breaks inside
   one, and a chain breaks before a method before it breaks
   inside a lambda argument. A segment with no fitting break
   point breaks at its first break point, and a segment with
   none stays long. */
static void emit_segment(FreyaFormatBuffer *out, const char *source,
                         const FreyaFormatStatement *stmt, const FreyaFormatLayout *layout,
                         size_t start, size_t end, int stmt_indent,
                         int first_indent, const FreyaFormatEvent *trailing) {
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
        if (freya_format_segment_width(layout, line_start, end, indent) <=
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
            if (freya_format_segment_width(layout, line_start, at, indent) >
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
        freya_format_buffer_append_indent(out, stmt_indent + FORMAT_INDENT_UNIT);
        freya_format_buffer_append(out, trailing->comment, trailing->comment_length);
        freya_format_buffer_append_character(out, '\n');
    }
}

void freya_format_emit_statement(FreyaFormatBuffer *out, const char *source,
                           const FreyaFormatStatement *stmt, int stmt_indent,
                           int outer_bracket) {
    FreyaFormatLayout layout;
    size_t segment_start = 0;
    size_t e;
    if (!freya_format_layout_build(source, stmt->tokens, stmt->count,
                      outer_bracket, &layout)) {
        out->failed = 1;
        return;
    }
    for (e = 0; e < stmt->event_count; e++) {
        const FreyaFormatEvent *event = &stmt->events[e];
        int first_indent =
            segment_start == 0
                ? stmt_indent
                : segment_start < event->token_pos
                      ? continuation_indent(stmt, segment_start,
                                            event->token_pos,
                                            stmt_indent)
                      : stmt_indent + FORMAT_INDENT_UNIT;
        if (event->kind == EVENT_TRAILING_COMMENT) {
            emit_segment(out, source, stmt, &layout, segment_start,
                         event->token_pos, stmt_indent, first_indent,
                         event);
        } else {
            emit_segment(out, source, stmt, &layout, segment_start,
                         event->token_pos, stmt_indent, first_indent,
                         NULL);
            if (event->kind == EVENT_STANDALONE_COMMENT) {
                freya_format_buffer_append_indent(out, stmt_indent + FORMAT_INDENT_UNIT);
                freya_format_buffer_append(out, event->comment,
                              event->comment_length);
                freya_format_buffer_append_character(out, '\n');
            } else {
                freya_format_buffer_append_character(out, '\n');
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
                           : stmt_indent + FORMAT_INDENT_UNIT,
                 NULL);
    freya_format_layout_free(&layout);
}

/* Structured COMMENT emission. The token text is the whole
   block; the parser has already validated its sections, so
   this only re-indents: COMMENT at the declaration indent,
   section headers one tab in, content at the section indent
   (the parser removes exactly the header indent, so OUTPUT
   text is preserved byte for byte past that indent), END
   lines half a tab past their opener, and one blank line
   between sections. Content keeps everything past the old
   header indent, so a line that means to start with
   whitespace still does. */
static int comment_trimmed_is(const char *start, size_t length,
                              const char *word) {
    size_t word_length = strlen(word);
    while (length > 0 && (*start == ' ' || *start == '\t')) {
        start++;
        length--;
    }
    while (length > 0 &&
           (start[length - 1] == ' ' || start[length - 1] == '\t')) {
        length--;
    }
    return length == word_length &&
           memcmp(start, word, word_length) == 0;
}

static const char *comment_section_closer(const char *start,
                                          size_t length,
                                          int *is_output) {
    static const char *const headers[] = {
        "DESCRIPTION", "EXAMPLE", "OUTPUT", "RETURNS",
        "OUTPUT WITHOUT TRAILING NEWLINE",
    };
    static const char *const closers[] = {
        "END DESCRIPTION", "END EXAMPLE", "END OUTPUT",
        "END RETURNS", "END OUTPUT WITHOUT TRAILING NEWLINE",
    };
    size_t i;
    *is_output = 0;
    for (i = 0; i < sizeof headers / sizeof headers[0]; i++) {
        if (comment_trimmed_is(start, length, headers[i])) {
            *is_output = i == 2 || i == 4;
            return closers[i];
        }
    }
    return NULL;
}

void freya_format_emit_comment_block(FreyaFormatBuffer *out,
                                     const FreyaToken *token,
                                     int base_indent) {
    const char *text = token->text;
    size_t length = token->text_length;
    size_t pos = 0;
    int first_line = 1;
    int seen_section = 0;
    const char *closer = NULL;
    const char *header_indent = NULL;
    size_t header_indent_length = 0;
    int in_output = 0;
    while (pos <= length) {
        size_t end = pos;
        const char *line;
        size_t line_length;
        const char *trimmed;
        size_t trimmed_length;
        while (end < length && text[end] != '\n' &&
               text[end] != '\r') {
            end++;
        }
        line = text + pos;
        line_length = end - pos;
        trimmed = line;
        trimmed_length = line_length;
        while (trimmed_length > 0 &&
               (*trimmed == ' ' || *trimmed == '\t')) {
            trimmed++;
            trimmed_length--;
        }
        while (trimmed_length > 0 &&
               (trimmed[trimmed_length - 1] == ' ' ||
                trimmed[trimmed_length - 1] == '\t')) {
            trimmed_length--;
        }
        if (first_line) {
            freya_format_buffer_append_indent(out, base_indent);
            freya_format_buffer_append(out, "COMMENT", 7);
            freya_format_buffer_append_character(out, '\n');
            first_line = 0;
        } else if (closer == NULL) {
            int is_output = 0;
            const char *section_closer =
                comment_section_closer(line, line_length,
                                       &is_output);
            if (trimmed_length == 0) {
                /* Blank lines between sections normalize to
                   the one emitted before a later section. */
            } else if (comment_trimmed_is(line, line_length,
                                          "END COMMENT")) {
                freya_format_buffer_append_indent(
                    out, base_indent + (base_indent > 0 ? 1 : 0));
                freya_format_buffer_append(out, trimmed,
                                           trimmed_length);
                freya_format_buffer_append_character(out, '\n');
            } else if (section_closer != NULL) {
                if (seen_section) {
                    freya_format_buffer_append_character(out, '\n');
                }
                seen_section = 1;
                closer = section_closer;
                in_output = is_output;
                header_indent = line;
                header_indent_length =
                    (size_t)(trimmed - line);
                freya_format_buffer_append_indent(
                    out, base_indent + FORMAT_INDENT_UNIT);
                freya_format_buffer_append(out, trimmed,
                                           trimmed_length);
                freya_format_buffer_append_character(out, '\n');
            } else {
                /* Unreachable after the parse gate; keep the
                   line rather than dropping it. */
                freya_format_buffer_append_indent(
                    out, base_indent + FORMAT_INDENT_UNIT);
                freya_format_buffer_append(out, trimmed,
                                           trimmed_length);
                freya_format_buffer_append_character(out, '\n');
            }
        } else if (comment_trimmed_is(line, line_length, closer)) {
            freya_format_buffer_append_indent(
                out, base_indent + FORMAT_INDENT_UNIT + 1);
            freya_format_buffer_append(out, trimmed,
                                       trimmed_length);
            freya_format_buffer_append_character(out, '\n');
            closer = NULL;
            in_output = 0;
        } else {
            const char *content = line;
            size_t content_length = line_length;
            size_t i;
            int blank = 1;
            if (header_indent_length > 0 &&
                content_length >= header_indent_length &&
                memcmp(content, header_indent,
                       header_indent_length) == 0) {
                content += header_indent_length;
                content_length -= header_indent_length;
            }
            for (i = 0; i < content_length; i++) {
                if (content[i] != ' ' && content[i] != '\t') {
                    blank = 0;
                    break;
                }
            }
            if (blank && !(in_output && content_length > 0)) {
                freya_format_buffer_append_character(out, '\n');
            } else {
                if (!in_output) {
                    while (content_length > 0 &&
                           (content[content_length - 1] == ' ' ||
                            content[content_length - 1] == '\t')) {
                        content_length--;
                    }
                }
                freya_format_buffer_append_indent(
                    out, base_indent + FORMAT_INDENT_UNIT);
                freya_format_buffer_append(out, content,
                                           content_length);
                freya_format_buffer_append_character(out, '\n');
            }
        }
        if (end >= length) {
            break;
        }
        pos = end + 1;
        if (text[end] == '\r' && pos < length &&
            text[pos] == '\n') {
            pos++;
        }
    }
}
