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
                (source[pos + 1] == '/' ||
                 source[pos + 1] == '*')) {
                /* A line comment ends at the newline; a block
                   comment nests and may span lines. The element
                   keeps the comment text verbatim, and the line
                   accounting advances past every newline inside
                   it so following elements keep their lines. */
                size_t end = pos;
                size_t end_line = current_line;
                FreyaFormatElement element;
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

/* Whether the statement's last colon is the conditional's colon:
   an unmatched spaced '?' at the colon's bracket depth. */
static int is_ternary_colon(const FreyaToken *tokens, size_t count) {
    int bracket = 0;
    int colon_bracket = 0;
    size_t i;
    /* Bracket depth before the last token. */
    for (i = 0; i + 1 < count; i++) {
        if (freya_format_is_open_bracket(tokens[i].kind)) {
            colon_bracket++;
        } else if (freya_format_is_close_bracket(tokens[i].kind)) {
            colon_bracket--;
        }
    }
    {
        int unmatched = 0;
        bracket = 0;
        for (i = 0; i + 1 < count; i++) {
            if (tokens[i].kind == FREYA_TOK_QUESTION &&
                bracket == colon_bracket &&
                !freya_format_token_adjacent(tokens, i)) {
                unmatched++;
            } else if (tokens[i].kind == FREYA_TOK_COLON &&
                       bracket == colon_bracket && unmatched > 0) {
                unmatched--;
            }
            if (freya_format_is_open_bracket(tokens[i].kind)) {
                bracket++;
            } else if (freya_format_is_close_bracket(tokens[i].kind)) {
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
            !freya_format_token_adjacent(tokens, i)) {
            unmatched[depth]++;
        } else if (tokens[i].kind == FREYA_TOK_COLON &&
                   unmatched[depth] > 0) {
            unmatched[depth]--;
        }
        if (freya_format_is_open_bracket(tokens[i].kind)) {
            bracket++;
        } else if (freya_format_is_close_bracket(tokens[i].kind)) {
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
    unsigned char *generic_lt =
        (unsigned char *)malloc(count == 0 ? 1 : count);
    if (generic_lt == NULL) {
        return 0;
    }
    freya_format_generic_lt_all(tokens, count, generic_lt);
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
                        freya_format_ident_is(&tokens[i - 2], "class"))) {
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
   ( params ) -> Type : with no assignment, fat arrow, or
   argument comma between the arrow and the colon. The
   removed fn spelling is recognized too, so formatting a
   file that still uses it keeps its block shape. */
static int is_lambda_colon(const FreyaToken *tokens, size_t count) {
    size_t i;
    for (i = 0; i < count; i++) {
        size_t j;
        int bracket = 0;
        if (tokens[i].kind == FREYA_TOK_FN && i + 1 < count &&
            tokens[i + 1].kind == FREYA_TOK_LPAREN) {
            j = i + 1;
        } else if (freya_format_ident_is(&tokens[i], "anonymous") &&
                   i + 2 < count &&
                   tokens[i + 1].kind == FREYA_TOK_FUNCTION) {
            j = i + 2;
            if (tokens[j].kind == FREYA_TOK_LBRACKET) {
                do {
                    if (freya_format_is_open_bracket(tokens[j].kind)) {
                        bracket++;
                    } else if (freya_format_is_close_bracket(
                                   tokens[j].kind)) {
                        bracket--;
                    }
                    j++;
                } while (j < count && bracket > 0);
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
        if (j >= count || tokens[j].kind != FREYA_TOK_ARROW) {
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
   opposed to a ternary, bound, named-argument, struct-field, or
   map colon, after which the statement continues. */
int freya_format_is_block_colon(const FreyaToken *tokens, size_t count,
                          const FreyaFormatBlockStack *stack, int rel_bracket,
                          int outer_bracket) {
    size_t head;
    FreyaTokenKind first;
    if (count > 0 && freya_format_ident_is(&tokens[count - 1], "do")) {
        return 1; /* concise do block */
    }
    if (count == 0 || tokens[count - 1].kind != FREYA_TOK_COLON) {
        return 0;
    }
    if (is_ternary_colon(tokens, count)) {
        return 0;
    }
    head = freya_format_statement_head(tokens, count);
    first = tokens[head].kind;
    if (first == FREYA_TOK_IF || first == FREYA_TOK_ELIF ||
        first == FREYA_TOK_ELSE || first == FREYA_TOK_WHILE ||
        first == FREYA_TOK_FOR || first == FREYA_TOK_MATCH) {
        return 1;
    }
    if (freya_format_ident_is(&tokens[head], "select") &&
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
        (freya_format_ident_is(&tokens[head], "case") ||
         freya_format_ident_is(&tokens[head], "default"))) {
        return 1; /* a select arm header */
    }
    if (first == FREYA_TOK_FUNCTION || first == FREYA_TOK_STRUCT ||
        first == FREYA_TOK_ENUM || first == FREYA_TOK_TRAIT ||
        first == FREYA_TOK_IMPL ||
        freya_format_ident_is(&tokens[head], "class") ||
        freya_format_ident_is(&tokens[head], "property") ||
        freya_format_ident_is(&tokens[head], "constructor") ||
        freya_format_ident_is(&tokens[head], "init") ||
        freya_format_ident_is(&tokens[head], "test") ||
        freya_format_ident_is(&tokens[head], "setup") ||
        freya_format_ident_is(&tokens[head], "teardown")) {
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
int freya_format_statement_continues(const FreyaFormatStatement *stmt, int rel_bracket,
                               int outer_bracket,
                               const FreyaFormatBlockStack *stack,
                               const FreyaToken *next) {
    const FreyaToken *tokens = stmt->tokens;
    size_t count = stmt->count;
    FreyaTokenKind last = tokens[count - 1].kind;
    if (next->kind == FREYA_TOK_END || next->kind == FREYA_TOK_ELSE ||
        next->kind == FREYA_TOK_ELIF) {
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
    if (next->kind == FREYA_TOK_COLON &&
        has_unmatched_ternary(tokens, count)) {
        return 1;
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
    freya_format_buffer_append_tabs(out, indent);
    for (i = start; i < end; i++) {
        if (i > start && layout->space_before[i]) {
            freya_format_buffer_append_char(out, ' ');
        }
        if (stmt->tokens[i].kind == FREYA_TOK_INTERP_MID ||
            stmt->tokens[i].kind == FREYA_TOK_INTERP_END) {
            /* The resume chunk's span starts after the closing
               brace of the interpolation. */
            freya_format_buffer_append_char(out, '}');
        }
        freya_format_buffer_append(out, source + stmt->tokens[i].span.offset,
                      stmt->tokens[i].span.length);
    }
    if (trailing != NULL) {
        freya_format_buffer_append(out, "  ", 2);
        freya_format_buffer_append(out, trailing->comment, trailing->comment_length);
    }
    freya_format_buffer_append_char(out, '\n');
}

static int continuation_indent(const FreyaFormatStatement *stmt, size_t start,
                               size_t end, int stmt_indent) {
    if (freya_format_is_close_bracket(stmt->tokens[start].kind) &&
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
        freya_format_buffer_append_tabs(out, stmt_indent + 1);
        freya_format_buffer_append(out, trailing->comment, trailing->comment_length);
        freya_format_buffer_append_char(out, '\n');
    }
}

void freya_format_emit_statement(FreyaFormatBuffer *out, const char *source,
                           const FreyaFormatStatement *stmt, int stmt_indent,
                           int outer_bracket, int concise) {
    FreyaFormatLayout layout;
    size_t segment_start = 0;
    size_t e;
    if (!freya_format_layout_build(source, stmt->tokens, stmt->count,
                      outer_bracket, concise, &layout)) {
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
                freya_format_buffer_append_tabs(out, stmt_indent + 1);
                freya_format_buffer_append(out, event->comment,
                              event->comment_length);
                freya_format_buffer_append_char(out, '\n');
            } else {
                freya_format_buffer_append_char(out, '\n');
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
    freya_format_layout_free(&layout);
}
