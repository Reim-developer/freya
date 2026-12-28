#include "parser/internal.h"

#include <stdio.h>
#include <string.h>

/* Structured COMMENT blocks before a top-level declaration:
 *
 *   COMMENT
 *   DESCRIPTION
 *   Adds two integers.
 *   END DESCRIPTION
 *   EXAMPLE
 *   print(add(2, 3))
 *   END EXAMPLE
 *   RETURNS
 *   The sum.
 *   END RETURNS
 *   END COMMENT
 *   PRIVATE FUNCTION add(...) ...
 *
 * The lexer delivers the whole block as one token; this
 * file splits and validates the sections. DESCRIPTION,
 * EXAMPLE, and RETURNS are each optional, at most once,
 * and closed by END <section>. The EXAMPLE section holds
 * statements: they are parsed into a synthetic
 * is_comment_example function in the same module, so the
 * checker syntax- and type-checks them in module scope.
 * The example is never executed. A block that does not
 * precede a declaration is a plain error. */

static const char *const SECTION_NAMES[] = {
    "DESCRIPTION", "EXAMPLE", "RETURNS",
};

static void comment_error(Parser *parser, FreyaSpan span,
                          const char *message) {
    freya_parser_error_at(parser, span,
                          FREYA_DIAG_PARSE_EXPECTED, message);
}

/* One physical line of the block text, trimmed. */
typedef struct {
    const char *start; /* first non-space byte */
    size_t length;     /* trimmed length */
    size_t raw_offset; /* offset of the line in the block */
    size_t raw_length; /* untrimmed length, no newline */
} BlockLine;

static int line_is(const BlockLine *line, const char *word) {
    size_t length = strlen(word);
    return line->length == length &&
           memcmp(line->start, word, length) == 0;
}

static int section_index(const BlockLine *line) {
    size_t i;
    for (i = 0; i < 3; i++) {
        if (line_is(line, SECTION_NAMES[i])) {
            return (int)i;
        }
    }
    return -1;
}

/* Joins the content lines of one section with newlines,
   trailing blank lines dropped. */
static const char *section_text(Parser *parser, const char *text,
                                const BlockLine *lines,
                                size_t first, size_t last) {
    size_t total = 0;
    size_t i;
    char *out;
    char *at;
    while (last > first && lines[last - 1].raw_length == 0) {
        last--;
    }
    for (i = first; i < last; i++) {
        total += lines[i].raw_length + 1;
    }
    out = (char *)freya_arena_alloc(parser->arena, total + 1);
    at = out;
    for (i = first; i < last; i++) {
        if (i > first) {
            *at++ = '\n';
        }
        memcpy(at, text + lines[i].raw_offset,
               lines[i].raw_length);
        at += lines[i].raw_length;
    }
    *at = '\0';
    return out;
}

int freya_parser_at_comment_block(const Parser *parser) {
    return check(parser, FREYA_TOK_COMMENT_BLOCK);
}

int freya_parser_doc_pending(const Parser *parser) {
    return parser->has_pending_doc;
}

/* Parses the EXAMPLE statements into a synthetic function
   appended to the program. Span lines and offsets are
   rebased onto the block so diagnostics point at the
   example lines in the source. */
static void parse_example(Parser *parser, FreyaProgram *program,
                          const FreyaToken *block,
                          const char *example,
                          size_t example_line,
                          size_t example_offset) {
    FreyaDiagList diags;
    FreyaLexResult lexed;
    FreyaVec body;
    FreyaFunction function;
    char internal[40];
    size_t i;
    freya_diag_init(&diags);
    diags.current_file = parser->diags->current_file;
    lexed = freya_lex(parser->arena, example, strlen(example),
                      &diags);
    for (i = 0; i < lexed.tokens.count; i++) {
        FreyaToken *token =
            (FreyaToken *)freya_vec_get(&lexed.tokens, i);
        token->span.offset += example_offset;
        token->span.line += example_line - 1;
    }
    if (!freya_parse_stmts_tokens(
            parser->arena,
            (const FreyaToken *)lexed.tokens.items,
            lexed.tokens.count > 0 ? lexed.tokens.count - 1 : 0,
            &diags, &body)) {
        freya_vec_init(&body, sizeof(FreyaStmt *));
    }
    /* Move the example diagnostics into the parse list. */
    for (i = 0; i < diags.items.count; i++) {
        FreyaDiag *diag =
            (FreyaDiag *)freya_vec_get(&diags.items, i);
        FREYA_VEC_PUSH(parser->arena, &parser->diags->items,
                       FreyaDiag, *diag);
        if (!diag->is_warning) {
            parser->failed = 1;
        }
    }
    snprintf(internal, sizeof internal, "$COMMENT$%zu",
             block->span.line);
    freya_parser_init_function(&function, NULL, block->span);
    function.name = freya_arena_strdup(parser->arena, internal);
    function.is_comment_example = 1;
    function.return_type =
        freya_parser_new_type(parser, FREYA_TYPE_VOID, block->span);
    function.body = body;
    FREYA_VEC_PUSH(parser->arena, &program->functions,
                   FreyaFunction, function);
}

void freya_parser_parse_comment_block(Parser *parser,
                                      FreyaProgram *program) {
    const FreyaToken *block = advance(parser);
    const char *text = block->text;
    size_t length = block->text_length;
    BlockLine *lines;
    size_t line_count = 0;
    size_t capacity = 16;
    size_t pos = 0;
    size_t i;
    int seen[3] = {0, 0, 0};
    const char *sections[3] = {NULL, NULL, NULL};
    size_t example_line = 0;
    size_t example_offset = 0;
    if (parser->has_pending_doc) {
        comment_error(parser, block->span,
                      "a COMMENT block must precede a "
                      "declaration");
    }
    lines = (BlockLine *)freya_arena_alloc(
        parser->arena, capacity * sizeof *lines);
    while (pos <= length) {
        size_t end = pos;
        BlockLine *line;
        while (end < length && text[end] != '\n' &&
               text[end] != '\r') {
            end++;
        }
        if (line_count == capacity) {
            BlockLine *grown = (BlockLine *)freya_arena_alloc(
                parser->arena, capacity * 2 * sizeof *lines);
            memcpy(grown, lines, line_count * sizeof *lines);
            lines = grown;
            capacity *= 2;
        }
        line = &lines[line_count++];
        line->raw_offset = pos;
        line->raw_length = end - pos;
        line->start = text + pos;
        line->length = line->raw_length;
        while (line->length > 0 &&
               (line->start[0] == ' ' || line->start[0] == '\t')) {
            line->start++;
            line->length--;
        }
        while (line->length > 0 &&
               (line->start[line->length - 1] == ' ' ||
                line->start[line->length - 1] == '\t')) {
            line->length--;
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
    /* Line 0 is COMMENT, the last line is END COMMENT when
       the lexer found it. */
    i = 1;
    while (i < line_count) {
        int section;
        size_t first;
        char closer[24];
        if (line_is(&lines[i], "END COMMENT")) {
            i++;
            break;
        }
        section = section_index(&lines[i]);
        if (section < 0) {
            char message[160];
            snprintf(message, sizeof message,
                     "expected DESCRIPTION, EXAMPLE, RETURNS, "
                     "or END COMMENT in the COMMENT block");
            comment_error(
                parser,
                freya_span_make(block->span.offset +
                                    lines[i].raw_offset,
                                lines[i].raw_length,
                                block->span.line + i, 1),
                message);
            i++;
            continue;
        }
        if (seen[section]) {
            char message[96];
            snprintf(message, sizeof message,
                     "duplicate %s section in the COMMENT "
                     "block",
                     SECTION_NAMES[section]);
            comment_error(
                parser,
                freya_span_make(block->span.offset +
                                    lines[i].raw_offset,
                                lines[i].raw_length,
                                block->span.line + i, 1),
                message);
        }
        seen[section] = 1;
        i++;
        first = i;
        snprintf(closer, sizeof closer, "END %s",
                 SECTION_NAMES[section]);
        while (i < line_count && !line_is(&lines[i], closer) &&
               !line_is(&lines[i], "END COMMENT")) {
            i++;
        }
        if (i >= line_count || line_is(&lines[i], "END COMMENT")) {
            char message[96];
            snprintf(message, sizeof message,
                     "unclosed %s section in the COMMENT block",
                     SECTION_NAMES[section]);
            comment_error(
                parser,
                freya_span_make(block->span.offset +
                                    lines[first - 1].raw_offset,
                                lines[first - 1].raw_length,
                                block->span.line + first - 1, 1),
                message);
            if (i < line_count) {
                i++;
            }
            break;
        }
        sections[section] =
            section_text(parser, text, lines, first, i);
        if (section == 1) {
            example_line = block->span.line + first;
            example_offset =
                block->span.offset + lines[first].raw_offset;
        }
        i++; /* END <section> */
    }
    memset(&parser->pending_doc, 0, sizeof parser->pending_doc);
    parser->pending_doc.span = block->span;
    parser->pending_doc.description = sections[0];
    parser->pending_doc.example = sections[1];
    parser->pending_doc.returns = sections[2];
    parser->has_pending_doc = 1;
    if (sections[1] != NULL && sections[1][0] != '\0') {
        parse_example(parser, program, block, sections[1],
                      example_line, example_offset);
    }
    skip_newlines(parser);
}

/* Attaches the pending block to the declaration starting
   at decl_offset. */
void freya_parser_attach_doc(Parser *parser,
                             FreyaProgram *program,
                             size_t decl_offset) {
    if (!parser->has_pending_doc) {
        return;
    }
    parser->pending_doc.decl_offset = decl_offset;
    FREYA_VEC_PUSH(parser->arena, &program->docs, FreyaDocComment,
                   parser->pending_doc);
    parser->has_pending_doc = 0;
}

void freya_parser_reject_pending_doc(Parser *parser,
                                     const char *what) {
    char message[160];
    if (!parser->has_pending_doc) {
        return;
    }
    snprintf(message, sizeof message,
             "a COMMENT block must precede a declaration, "
             "not %s",
             what);
    comment_error(parser, parser->pending_doc.span, message);
    parser->has_pending_doc = 0;
}
