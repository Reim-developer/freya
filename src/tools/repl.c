#define _POSIX_C_SOURCE 200809L
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <io.h>
#define FREYA_ISATTY(fd) _isatty(fd)
#define FREYA_FILENO(file) _fileno(file)
#else
#include <unistd.h>
#define FREYA_ISATTY(fd) isatty(fd)
#define FREYA_FILENO(file) fileno(file)
#endif

#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/jit.h"
#include "freya/lexer.h"
#include "freya/loader.h"
#include "freya/tools.h"
#include "freya/vm.h"

/* The REPL keeps the session as source: declarations accumulate at
   the top level and statements accumulate inside a synthesized
   main. Each new input is trial-compiled and run as the whole
   session, and only the output beyond what previous inputs
   produced is shown, so bindings persist with exactly the
   language's own semantics and no special session state. An input
   that fails to check or run is not committed. The honest cost of
   the model: side effects outside stdout (writing a file, reading
   input) repeat on every later input, because the session really
   does re-execute. */

typedef struct {
    char *data;
    size_t count;
    size_t capacity;
    int failed;
} Text;

static void text_append(Text *text, const char *data, size_t length) {
    if (text->failed) {
        return;
    }
    if (text->count + length + 1 > text->capacity) {
        size_t capacity = text->capacity == 0 ? 512 : text->capacity;
        char *grown;
        while (capacity < text->count + length + 1) {
            capacity *= 2;
        }
        grown = (char *)realloc(text->data, capacity);
        if (grown == NULL) {
            text->failed = 1;
            return;
        }
        text->data = grown;
        text->capacity = capacity;
    }
    memcpy(text->data + text->count, data, length);
    text->count += length;
    text->data[text->count] = '\0';
}

static void text_append_str(Text *text, const char *data) {
    text_append(text, data, strlen(data));
}

typedef struct {
    Text declarations;
    Text statements;
    Text shown_output;
} Session;

/* Builds decls + main { statements + extra } and runs it,
   capturing stdout. Returns the run status; captured output and
   diagnostics are returned through the out parameters (captured
   is malloc'd, possibly empty). */
static int run_session(const Session *session, const char *extra_decl,
                       const char *extra_stmt, char **captured_out,
                       FreyaDiagList *diags, FreyaArena **arena_out) {
    Text source;
    FreyaArena *arena = freya_arena_new();
    FreyaProgram program;
    FreyaCompiledProgram *compiled;
    FILE *capture;
    int status;
    memset(&source, 0, sizeof source);
    text_append(&source, session->declarations.data == NULL
                             ? ""
                             : session->declarations.data,
                session->declarations.count);
    if (extra_decl != NULL) {
        text_append_str(&source, extra_decl);
        text_append_str(&source, "\n");
    }
    text_append_str(&source, "function main() -> void:\n");
    text_append(&source, session->statements.data == NULL
                             ? ""
                             : session->statements.data,
                session->statements.count);
    if (extra_stmt != NULL) {
        text_append_str(&source, extra_stmt);
        text_append_str(&source, "\n");
    }
    text_append_str(&source, "end\n");
    *captured_out = NULL;
    *arena_out = arena;
    freya_diag_init(diags);
    if (source.failed) {
        free(source.data);
        return 2;
    }
    status = freya_load_program_source(arena, "<repl>", source.data,
                                       source.count, &program, diags);
    free(source.data);
    if (status != 0) {
        return 1;
    }
    if (!freya_check(arena, &program, diags)) {
        return 1;
    }
    compiled = freya_compile(arena, &program, diags);
    if (compiled == NULL) {
        return 1;
    }
    capture = tmpfile();
    if (capture == NULL) {
        freya_compiled_program_free(compiled);
        return 2;
    }
    {
        FreyaVmOptions options;

        memset(&options, 0, sizeof options);
        options.jit_enabled = 1;
        options.jit_threshold = FREYA_JIT_DEFAULT_THRESHOLD;
        options.program_args = NULL;
        options.program_arg_count = 0;
        options.jit = freya_jit_interface();
        status = freya_vm_run_with_options(arena, compiled, diags,
                                           capture, options, NULL);
    }
    freya_compiled_program_free(compiled);
    {
        long size;
        char *captured;
        fflush(capture);
        size = ftell(capture);
        if (size < 0) {
            size = 0;
        }
        captured = (char *)malloc((size_t)size + 1);
        if (captured == NULL) {
            fclose(capture);
            return 2;
        }
        rewind(capture);
        if (size > 0 &&
            fread(captured, 1, (size_t)size, capture) != (size_t)size) {
            /* Short read: keep what the size promised as far as
               possible; the buffer is still terminated. */
        }
        captured[size] = '\0';
        *captured_out = captured;
    }
    fclose(capture);
    return status;
}

/* Shows the part of captured output not shown before and records
   the whole capture as shown. */
static void show_new_output(Session *session, const char *captured,
                            FILE *out) {
    size_t shown = session->shown_output.count;
    if (captured == NULL) {
        return;
    }
    if (strlen(captured) >= shown &&
        (shown == 0 ||
         memcmp(captured, session->shown_output.data, shown) == 0)) {
        fputs(captured + shown, out);
    } else {
        /* Earlier output changed (nondeterministic program):
           show the whole capture rather than guess a suffix. */
        fputs(captured, out);
    }
    session->shown_output.count = 0;
    text_append_str(&session->shown_output, captured);
}

static FreyaTokenKind first_token_kind(const char *chunk) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult lexed;
    FreyaTokenKind kind = FREYA_TOK_EOF;
    size_t i;
    freya_diag_init(&diags);
    lexed = freya_lex(arena, chunk, strlen(chunk), &diags);
    for (i = 0; i < lexed.tokens.count; i++) {
        FreyaToken *token =
            (FreyaToken *)freya_vec_get(&lexed.tokens, i);
        if (token->kind != FREYA_TOK_NEWLINE) {
            kind = token->kind;
            break;
        }
    }
    freya_arena_free(arena);
    return kind;
}

static int is_declaration_start(FreyaTokenKind kind) {
    switch (kind) {
    case FREYA_TOK_FUNCTION:
    case FREYA_TOK_GENERATOR:
    case FREYA_TOK_STRUCT:
    case FREYA_TOK_ENUM:
    case FREYA_TOK_TRAIT:
    case FREYA_TOK_IMPL:
    case FREYA_TOK_IMPORT:
    case FREYA_TOK_USE:
    case FREYA_TOK_CONST:
    case FREYA_TOK_TYPE:
    case FREYA_TOK_PUB:
        return 1;
    default:
        return 0;
    }
}

static int is_statement_start(FreyaTokenKind kind) {
    switch (kind) {
    case FREYA_TOK_LET:
    case FREYA_TOK_VAR:
    case FREYA_TOK_IF:
    case FREYA_TOK_WHILE:
    case FREYA_TOK_FOR:
    case FREYA_TOK_RETURN:
    case FREYA_TOK_BREAK:
    case FREYA_TOK_CONTINUE:
    case FREYA_TOK_YIELD:
        return 1;
    default:
        return 0;
    }
}

/* Whether the chunk is a complete input: brackets balanced and
   every block opened by a line-ending colon closed by end. */
static int chunk_complete(const char *chunk) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult lexed;
    const FreyaToken *tokens;
    size_t i;
    int brackets = 0;
    int blocks = 0;
    int complete;
    freya_diag_init(&diags);
    lexed = freya_lex(arena, chunk, strlen(chunk), &diags);
    tokens = (const FreyaToken *)lexed.tokens.items;
    for (i = 0; i < lexed.tokens.count; i++) {
        FreyaTokenKind kind = tokens[i].kind;
        if (kind == FREYA_TOK_LPAREN || kind == FREYA_TOK_LBRACKET ||
            kind == FREYA_TOK_LBRACE) {
            brackets++;
        } else if (kind == FREYA_TOK_RPAREN ||
                   kind == FREYA_TOK_RBRACKET ||
                   kind == FREYA_TOK_RBRACE) {
            brackets--;
        } else if (kind == FREYA_TOK_COLON && brackets == 0 &&
                   (i + 1 >= lexed.tokens.count ||
                    tokens[i + 1].kind == FREYA_TOK_NEWLINE ||
                    tokens[i + 1].kind == FREYA_TOK_EOF)) {
            blocks++;
        } else if (kind == FREYA_TOK_END) {
            blocks--;
        }
    }
    complete = brackets <= 0 && blocks <= 0;
    freya_arena_free(arena);
    return complete;
}

/* Evaluates one complete chunk. Commits it to the session only
   when it checks and runs cleanly. */
static void eval_chunk(Session *session, const char *chunk, FILE *out,
                       FILE *err) {
    FreyaTokenKind first = first_token_kind(chunk);
    char *captured = NULL;
    FreyaDiagList diags;
    FreyaArena *arena = NULL;
    int status;
    if (first == FREYA_TOK_EOF) {
        return;
    }
    if (is_declaration_start(first) ||
        (first == FREYA_TOK_IDENT &&
         strncmp(chunk, "class", 5) == 0)) {
        status = run_session(session, chunk, NULL, &captured, &diags,
                             &arena);
        if (status == 0) {
            text_append_str(&session->declarations, chunk);
            text_append_str(&session->declarations, "\n");
            show_new_output(session, captured, out);
        } else {
            show_new_output(session, captured, out);
            freya_diag_print(&diags, "<repl>", err);
        }
        free(captured);
        freya_arena_free(arena);
        return;
    }
    if (!is_statement_start(first)) {
        /* Bare expression: print its value. When that does not
           check (a void call, an assignment), fall through to the
           plain statement form. */
        Text wrapped;
        memset(&wrapped, 0, sizeof wrapped);
        text_append_str(&wrapped, "print(");
        text_append_str(&wrapped, chunk);
        text_append_str(&wrapped, ")");
        status = run_session(session, NULL, wrapped.data, &captured,
                             &diags, &arena);
        if (status == 0) {
            text_append_str(&session->statements, wrapped.data);
            text_append_str(&session->statements, "\n");
            show_new_output(session, captured, out);
            free(captured);
            free(wrapped.data);
            freya_arena_free(arena);
            return;
        }
        free(captured);
        captured = NULL;
        freya_arena_free(arena);
        arena = NULL;
        free(wrapped.data);
    }
    status = run_session(session, NULL, chunk, &captured, &diags,
                         &arena);
    if (status == 0) {
        text_append_str(&session->statements, chunk);
        text_append_str(&session->statements, "\n");
    }
    show_new_output(session, captured, out);
    if (status != 0) {
        freya_diag_print(&diags, "<repl>", err);
    }
    free(captured);
    freya_arena_free(arena);
}

static char *read_line(FILE *in) {
    Text line;
    int c;
    memset(&line, 0, sizeof line);
    while ((c = fgetc(in)) != EOF) {
        char ch = (char)c;
        text_append(&line, &ch, 1);
        if (c == '\n') {
            break;
        }
    }
    if (line.count == 0) {
        free(line.data);
        return NULL;
    }
    return line.data;
}

static int is_blank(const char *text) {
    while (*text != '\0') {
        if (*text != ' ' && *text != '\t' && *text != '\n' &&
            *text != '\r') {
            return 0;
        }
        text++;
    }
    return 1;
}

int freya_repl_command(FILE *in, FILE *out, FILE *err) {
    Session session;
    Text chunk;
    int interactive = FREYA_ISATTY(FREYA_FILENO(in));
    memset(&session, 0, sizeof session);
    memset(&chunk, 0, sizeof chunk);
    if (interactive) {
        fputs("Freya REPL. Declarations and bindings persist; a "
              "bare expression prints its value. Ctrl-D exits.\n",
              out);
    }
    for (;;) {
        char *line;
        if (interactive) {
            fputs(chunk.count == 0 ? ">>> " : "... ", out);
            fflush(out);
        }
        line = read_line(in);
        if (line == NULL) {
            break;
        }
        if (chunk.count == 0 &&
            (strcmp(line, "exit\n") == 0 ||
             strcmp(line, "quit\n") == 0)) {
            free(line);
            break;
        }
        if (is_blank(line) && chunk.count > 0) {
            /* A blank line submits a pending multiline chunk. */
            eval_chunk(&session, chunk.data, out, err);
            chunk.count = 0;
            if (chunk.data != NULL) {
                chunk.data[0] = '\0';
            }
            free(line);
            continue;
        }
        text_append_str(&chunk, line);
        free(line);
        if (chunk_complete(chunk.data)) {
            eval_chunk(&session, chunk.data, out, err);
            chunk.count = 0;
            chunk.data[0] = '\0';
        }
    }
    if (chunk.count > 0 && !is_blank(chunk.data)) {
        eval_chunk(&session, chunk.data, out, err);
    }
    free(chunk.data);
    free(session.declarations.data);
    free(session.statements.data);
    free(session.shown_output.data);
    return 0;
}
