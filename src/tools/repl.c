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

#include "freya/bytecode.h"
#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/gc.h"
#include "freya/jit.h"
#include "freya/lexer.h"
#include "freya/loader.h"
#include "freya/tools.h"
#include "freya/value.h"
#include "freya/vm.h"
#include "tools/repl_internal.h"

/* The REPL session is persistent state, not source replay.
 *
 * Declarations and statements still accumulate as source, and each
 * new input is loaded, checked, and compiled against the whole
 * accumulated program, so redeclaration, typing, generics, and
 * imports keep exactly the language's own semantics. What runs,
 * though, is only the new input:
 *
 * - The compiled program is append-only. Functions, structs, and
 *   enums from a fresh compilation that the session already has
 *   (matched by their qualified or mangled name) keep their
 *   existing index and declaration pointer; new ones are appended
 *   with their bytecode operands remapped to session indices.
 *   Lambdas and the synthesized main are appended fresh whenever
 *   new code references them, because their names are not stable
 *   identities across compilations. A closure or generator value
 *   created by an earlier input therefore keeps pointing at the
 *   same function, and struct/enum equality keeps comparing the
 *   same declaration pointer.
 * - A statement input is cut out of the synthesized main between
 *   two silent marker statements and appended as its own chunk
 *   function. It runs once, in a frame whose locals are the
 *   session locals, so bindings persist in their slots and side
 *   effects (writing a file, reading a line) happen exactly once.
 * - FreyaReplSession bindings are held in cells. A variable captured by a
 *   closure in a later input is then already the shared cell the
 *   closure loads, and loads and stores through a cell are
 *   transparent to the rest of the bytecode.
 * - Before a statement input runs, the session locals and cell
 *   contents are snapshotted. An input that fails at runtime
 *   restores the snapshot, so its bindings do not commit and
 *   assignments it made are rolled back; side effects it already
 *   performed outside the session are not undone. An input that
 *   fails to check or compile never runs and is not committed.
 *
 * Every compilation arena is kept for the life of the session:
 * appended functions borrow names and declaration pointers from
 * them, and values in session locals may point at declarations
 * from any earlier input. */


/* Snapshot of the session locals before a statement input runs:
   a retained copy of every slot, plus the retained contents of
   every cell slot, because a captured variable is mutated through
   its cell. Restoring puts the bindings back exactly; heap
   objects reachable from a binding (an array element, say) are
   side effects and are not rolled back. */
typedef struct {
    FreyaValue *locals;
    FreyaValue *cell_contents;
    size_t count;
} Snapshot;

static void snapshot_take(const FreyaReplSession *session, Snapshot *snapshot) {
    size_t i;
    snapshot->count = session->local_count;
    snapshot->locals = (FreyaValue *)freya_repl_xrealloc(
        NULL, (snapshot->count == 0 ? 1 : snapshot->count) *
                  sizeof *snapshot->locals);
    snapshot->cell_contents = (FreyaValue *)freya_repl_xrealloc(
        NULL, (snapshot->count == 0 ? 1 : snapshot->count) *
                  sizeof *snapshot->cell_contents);
    for (i = 0; i < snapshot->count; i++) {
        snapshot->locals[i] =
            freya_value_retain(session->locals[i]);
        snapshot->cell_contents[i] =
            session->locals[i].kind == FREYA_TYPE_CELL
                ? freya_value_retain(
                      session->locals[i].array->items[0])
                : freya_value_void();
    }
}

static void snapshot_discard(Snapshot *snapshot) {
    size_t i;
    for (i = 0; i < snapshot->count; i++) {
        freya_value_release(snapshot->locals[i]);
        freya_value_release(snapshot->cell_contents[i]);
    }
    free(snapshot->locals);
    free(snapshot->cell_contents);
    snapshot->locals = NULL;
    snapshot->cell_contents = NULL;
    snapshot->count = 0;
}

static void snapshot_restore(FreyaReplSession *session, Snapshot *snapshot) {
    size_t i;
    for (i = 0; i < session->local_count; i++) {
        freya_value_release(session->locals[i]);
    }
    free(session->locals);
    session->locals = snapshot->locals;
    session->local_count = snapshot->count;
    snapshot->locals = NULL;
    for (i = 0; i < snapshot->count; i++) {
        if (session->locals[i].kind == FREYA_TYPE_CELL) {
            FreyaValue old = session->locals[i].array->items[0];
            session->locals[i].array->items[0] =
                snapshot->cell_contents[i];
            snapshot->cell_contents[i] = freya_value_void();
            freya_value_release(old);
        }
    }
    /* The snapshot locals and cell contents now belong to the
       session; only the contents array shell remains. */
    free(snapshot->cell_contents);
    snapshot->cell_contents = NULL;
    snapshot->count = 0;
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

/* Contextual declaration words start with an identifier
   token: native function ..., constant NAME ... . */
static int chunk_starts_word(const char *chunk, const char *word,
                             FreyaTokenKind second_kind) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult lexed;
    const FreyaToken *first = NULL;
    const FreyaToken *second = NULL;
    size_t i;
    int result;
    freya_diag_init(&diags);
    lexed = freya_lex(arena, chunk, strlen(chunk), &diags);
    for (i = 0; i < lexed.tokens.count && second == NULL; i++) {
        const FreyaToken *token =
            (const FreyaToken *)freya_vec_get(&lexed.tokens, i);
        if (token->kind == FREYA_TOK_NEWLINE) continue;
        if (first == NULL) {
            first = token;
        } else {
            second = token;
        }
    }
    result = first != NULL && second != NULL &&
             first->kind == FREYA_TOK_IDENT &&
             strcmp(first->text, word) == 0 &&
             second->kind == second_kind;
    freya_arena_free(arena);
    return result;
}

static int is_declaration_start(FreyaTokenKind kind) {
    switch (kind) {
    case FREYA_TOK_FUNCTION:
    case FREYA_TOK_GENERATOR:
    case FREYA_TOK_STRUCT:
    case FREYA_TOK_ENUM:
    case FREYA_TOK_TRAIT:
    case FREYA_TOK_IMPLEMENT:
    case FREYA_TOK_TYPE:
    case FREYA_TOK_PUBLIC:
    case FREYA_TOK_PRIVATE:
    case FREYA_TOK_EXPORT:
        return 1;
    default:
        return 0;
    }
}

static int is_statement_start(FreyaTokenKind kind) {
    switch (kind) {
    case FREYA_TOK_VARIABLE:
    case FREYA_TOK_MUTABLE:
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
        } else if (kind == FREYA_TOK_ANNOTATIONS ||
                   (kind == FREYA_TOK_ARRAY &&
                    (i + 1 >= lexed.tokens.count ||
                     tokens[i + 1].kind != FREYA_TOK_OF))) {
            blocks++;
        } else if (kind == FREYA_TOK_END) {
            blocks--;
        }
    }
    complete = brackets <= 0 && blocks <= 0;
    freya_arena_free(arena);
    return complete;
}


/* Releasing session bindings outside a chunk can drop a
   suspended generator; its deferred cleanups run here, in a
   fresh VM for the session program. A cleanup failure after a
   successful input is reported; after a failed input it is
   suppressed under the original error. */
static int drain_session_finalizers(FreyaReplSession *session, FILE *in,
                                    FILE *out, FILE *err,
                                    int suppress) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaVmOptions options;
    int status;
    freya_repl_session_keep_arena(session, arena);
    freya_diag_init(&diags);
    memset(&options, 0, sizeof options);
    options.jit_enabled = 1;
    options.jit_threshold = FREYA_JIT_DEFAULT_THRESHOLD;
    options.jit = freya_jit_interface();
    /* The REPL runs the user's own input unrestricted, like
       the CLI. */
    options.capabilities = FREYA_CAP_ALL;
    options.input = in;
    status = freya_vm_drain_program_finalizers(
        arena, session->program, &diags, out, options, suppress);
    fflush(out);
    if (status != 0 && !suppress) {
        freya_diag_print(&diags, "<repl>", err);
    }
    return status;
}

/* Runs one compiled statement input exactly once against the
   session locals. Commits its source only when it runs cleanly;
   on a runtime failure the snapshot restores the bindings. */
static void run_statement(FreyaReplSession *session, FreyaReplAttempt *attempt,
                          const char *commit_text, FILE *in,
                          FILE *out, FILE *err) {
    Snapshot snapshot;
    FreyaArena *arena = attempt->arena;
    size_t chunk_index;
    FreyaVmOptions options;
    int status;
    size_t i;
    snapshot_take(session, &snapshot);
    chunk_index = freya_repl_merge_attempt(session, attempt, 1);
    memset(&options, 0, sizeof options);
    options.jit_enabled = 1;
    options.jit_threshold = FREYA_JIT_DEFAULT_THRESHOLD;
    options.program_args = NULL;
    options.program_arg_count = 0;
    options.jit = freya_jit_interface();
    /* The REPL runs the user's own input unrestricted, like
       the CLI. */
    options.capabilities = FREYA_CAP_ALL;
    options.input = in;
    status = freya_vm_run_session_chunk(
        arena, session->program, chunk_index, &attempt->diags, out,
        options, &session->locals, &session->local_count);
    fflush(out);
    if (status == 0) {
        /* Hold every session binding in a cell, so a closure in
           a later input captures the shared cell and assignments
           in later inputs write through it. */
        for (i = 0; i < attempt->session_slot_count; i++) {
            size_t slot = attempt->session_slots[i];
            if (slot < session->local_count &&
                session->locals[slot].kind != FREYA_TYPE_CELL) {
                FreyaValue cell =
                    freya_value_heap(FREYA_TYPE_CELL, 1);
                cell.array->items[0] = session->locals[slot];
                session->locals[slot] = cell;
            }
        }
        freya_repl_text_append_str(&session->statements, commit_text);
        freya_repl_text_append_str(&session->statements, "\n");
        snapshot_discard(&snapshot);
        drain_session_finalizers(session, in, out, err, 0);
    } else {
        for (i = 0; i < session->local_count; i++) {
            freya_value_release(session->locals[i]);
        }
        free(session->locals);
        session->locals = NULL;
        session->local_count = 0;
        snapshot_restore(session, &snapshot);
        drain_session_finalizers(session, in, out, err, 1);
        freya_diag_print(&attempt->diags, "<repl>", err);
    }
    free(attempt->session_slots);
    attempt->session_slots = NULL;
    attempt->session_slot_count = 0;
}

/* Evaluates one complete chunk. */
static void eval_chunk(FreyaReplSession *session, const char *chunk, FILE *in,
                       FILE *out, FILE *err) {
    FreyaTokenKind first = first_token_kind(chunk);
    FreyaReplAttempt attempt;
    int status;
    if (first == FREYA_TOK_EOF) {
        return;
    }
    if (is_declaration_start(first) ||
        chunk_starts_word(chunk, "NATIVE", FREYA_TOK_FUNCTION) ||
        chunk_starts_word(chunk, "FOREIGN", FREYA_TOK_FUNCTION) ||
        chunk_starts_word(chunk, "CONSTANT", FREYA_TOK_IDENT) ||
        chunk_starts_word(chunk, "FROM", FREYA_TOK_IDENT) ||
        (first == FREYA_TOK_IDENT &&
         strncmp(chunk, "CLASS", 5) == 0)) {
        status = freya_repl_compile_attempt(session, chunk, NULL, &attempt);
        if (status == 0) {
            freya_repl_merge_attempt(session, &attempt, 0);
            freya_repl_text_append_str(&session->declarations, chunk);
            freya_repl_text_append_str(&session->declarations, "\n");
            free(attempt.session_slots);
        } else {
            freya_diag_print(&attempt.diags, "<repl>", err);
            freya_repl_attempt_discard(&attempt);
        }
        return;
    }
    if (!is_statement_start(first)) {
        /* Bare expression: print its value. The print form is
           only trial-compiled, never trial-run, so an expression
           that does not check as printable (a void call, an
           assignment) falls through to the plain form and still
           executes exactly once. */
        FreyaReplText wrapped;
        memset(&wrapped, 0, sizeof wrapped);
        freya_repl_text_append_str(&wrapped, "print(");
        freya_repl_text_append_str(&wrapped, chunk);
        freya_repl_text_append_str(&wrapped, ")");
        status =
            freya_repl_compile_attempt(session, NULL, wrapped.data, &attempt);
        if (status == 0) {
            run_statement(session, &attempt, wrapped.data, in, out,
                          err);
            free(wrapped.data);
            return;
        }
        freya_repl_attempt_discard(&attempt);
        free(wrapped.data);
    }
    status = freya_repl_compile_attempt(session, NULL, chunk, &attempt);
    if (status == 0) {
        run_statement(session, &attempt, chunk, in, out, err);
    } else {
        freya_diag_print(&attempt.diags, "<repl>", err);
        freya_repl_attempt_discard(&attempt);
    }
}

static char *read_line(FILE *in) {
    FreyaReplText line;
    int c;
    memset(&line, 0, sizeof line);
    while ((c = fgetc(in)) != EOF) {
        char ch = (char)c;
        freya_repl_text_append(&line, &ch, 1);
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
    FreyaReplSession session;
    FreyaReplText chunk;
    int interactive = FREYA_ISATTY(FREYA_FILENO(in));
    size_t i;
    int status = 0;
    memset(&session, 0, sizeof session);
    memset(&chunk, 0, sizeof chunk);
    session.program = (FreyaCompiledProgram *)freya_repl_xrealloc(
        NULL, sizeof *session.program);
    memset(session.program, 0, sizeof *session.program);
    session.program->main_index = -1;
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
            eval_chunk(&session, chunk.data, in, out, err);
            chunk.count = 0;
            if (chunk.data != NULL) {
                chunk.data[0] = '\0';
            }
            free(line);
            continue;
        }
        freya_repl_text_append_str(&chunk, line);
        free(line);
        if (chunk_complete(chunk.data)) {
            eval_chunk(&session, chunk.data, in, out, err);
            chunk.count = 0;
            chunk.data[0] = '\0';
        }
    }
    if (chunk.count > 0 && !is_blank(chunk.data)) {
        eval_chunk(&session, chunk.data, in, out, err);
    }
    free(chunk.data);
    for (i = 0; i < session.local_count; i++) {
        freya_value_release(session.locals[i]);
    }
    free(session.locals);
    status = drain_session_finalizers(&session, in, out, err, 0);
    freya_compiled_program_free(session.program);
    for (i = 0; i < session.arena_count; i++) {
        freya_arena_free(session.arenas[i]);
    }
    free(session.arenas);
    free(session.declarations.data);
    free(session.statements.data);
    return status;
}
