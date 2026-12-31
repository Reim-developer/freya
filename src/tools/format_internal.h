#ifndef FREYA_TOOLS_FORMAT_INTERNAL_H
#define FREYA_TOOLS_FORMAT_INTERNAL_H

#include <stddef.h>

#include "freya/lexer.h"

/* Token-based formatter, split by responsibility:
     format_layout.c  spacing, per-statement layout facts,
                      and legal break points
     format_emit.c    elements (tokens plus recovered
                      comments), logical statements, and
                      segment emission
     format.c         statement assembly over the element
                      stream and the freya fmt command
   The layout facts are computed once per statement so
   spacing, width, and break decisions are identical
   however the statement is wrapped: that is what makes
   reflow idempotent. */

#define FORMAT_WIDTH 100
#define FORMAT_TAB_WIDTH 4
/* Indents are counted in half-tab units. A block body is one
   whole tab (two units) deeper than its opener; its END line
   is half a tab (one unit, two spaces) deeper than the opener,
   except at column zero, where a top-level END stays at column
   zero. Continuation lines are one whole tab deeper. */
#define FORMAT_INDENT_UNIT 2

typedef struct {
    char *data;
    size_t count;
    size_t capacity;
    int failed;
} FreyaFormatBuffer;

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
    int *match_open; /* matching opener index for a closer,
                        else -1 */
    unsigned char *space_before;
    int *break_depth; /* effective depth if a break may precede, else -1 */
    size_t *prefix; /* prefix[i]: width of tokens[0..i) with spaces */
} FreyaFormatLayout;

/* FreyaFormatElements: the token stream with comments recovered from the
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
} FreyaFormatElement;

typedef struct {
    FreyaFormatElement *items;
    size_t count;
    size_t capacity;
    int failed;
} FreyaFormatElements;

/* A logical statement: its tokens plus the forced breaks inside
   it. A trailing comment ends a segment with the comment
   attached; a standalone comment and a blank line end a segment
   and stand between segments. Nothing joins across a forced
   break, which keeps comments attached to what they followed. */
typedef enum {
    EVENT_TRAILING_COMMENT,
    EVENT_STANDALONE_COMMENT,
    EVENT_BLANK_LINE
} FreyaFormatEventKind;

typedef struct {
    FreyaFormatEventKind kind;
    size_t token_pos; /* segment boundary, in statement tokens */
    const char *comment;
    size_t comment_length;
} FreyaFormatEvent;

typedef struct {
    FreyaToken *tokens;
    size_t count;
    size_t capacity;
    FreyaFormatEvent *events;
    size_t event_count;
    size_t event_capacity;
    int failed;
} FreyaFormatStatement;

/* Block nesting kinds. A match or select block's direct
   children are arms, whose colon opens the arm body; every
   other block is plain. */
typedef enum {
    BLOCK_PLAIN,
    BLOCK_MATCH,
    BLOCK_SELECT,
    BLOCK_ARM
} FreyaFormatBlockKind;

typedef struct {
    FreyaFormatBlockKind *items;
    size_t count;
    size_t capacity;
    int failed;
} FreyaFormatBlockStack;

void freya_format_buffer_append(FreyaFormatBuffer *buffer, const char *data,
                          size_t length);
void freya_format_buffer_append_character(FreyaFormatBuffer *buffer, char c);
void freya_format_buffer_append_indent(FreyaFormatBuffer *buffer,
                                       int half_units);
int freya_format_is_open_bracket(FreyaTokenKind kind);
int freya_format_is_close_bracket(FreyaTokenKind kind);
/* Generic-'<' verdict for every token, in one stack pass:
   asking per '<' rescanned the statement tail each time,
   quadratic on a comparison chain. out has count bytes. */
void freya_format_generic_lt_all(const FreyaToken *tokens,
                                 size_t count,
                                 unsigned char *out);
int freya_format_token_adjacent(const FreyaToken *tokens, size_t at);
void freya_format_layout_free(FreyaFormatLayout *layout);
int freya_format_layout_build(const char *source, const FreyaToken *tokens,
                        size_t count, int outer_bracket,
                        FreyaFormatLayout *layout);
size_t freya_format_segment_width(const FreyaFormatLayout *layout, size_t start,
                            size_t end, int indent);
int freya_format_break_before(const FreyaToken *tokens, size_t count,
                        size_t at, const FreyaFormatLayout *layout);

int freya_format_layout_build(const char *source, const FreyaToken *tokens,
                        size_t count, int outer_bracket,
                        FreyaFormatLayout *layout);
int freya_format_is_break_operator(const FreyaToken *tokens, size_t at);
int freya_format_ident_starts_upper(const FreyaToken *token);
int freya_format_ident_is(const FreyaToken *token, const char *word);
size_t freya_format_statement_head(const FreyaToken *tokens, size_t count);
void freya_format_build_elements(const char *source, size_t length,
                           const FreyaToken *tokens,
                           size_t token_count, FreyaFormatElements *elements);
void freya_format_statement_push_token(FreyaFormatStatement *stmt, const FreyaToken *token);
void freya_format_statement_push_event(FreyaFormatStatement *stmt, FreyaFormatEventKind kind,
                                 const FreyaFormatElement *comment);
void freya_format_block_push(FreyaFormatBlockStack *stack, FreyaFormatBlockKind kind);
int freya_format_is_block_colon(const FreyaToken *tokens, size_t count,
                          const FreyaFormatBlockStack *stack, int rel_bracket,
                          int outer_bracket);
int freya_format_statement_continues(const FreyaFormatStatement *stmt, int rel_bracket,
                               int outer_bracket,
                               const FreyaFormatBlockStack *stack,
                               const FreyaToken *next);
void freya_format_emit_statement(FreyaFormatBuffer *out, const char *source,
                           const FreyaFormatStatement *stmt, int stmt_indent,
                           int outer_bracket);
/* Emits one structured COMMENT token at the declaration indent
   (half-tab units): section headers one tab in, section content
   at the section indent so the parser dedent preserves OUTPUT
   exactly, END lines half a tab past their opener, and one
   blank line between sections. */
void freya_format_emit_comment_block(FreyaFormatBuffer *out,
                                     const FreyaToken *token,
                                     int base_indent);

#endif
