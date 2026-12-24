#ifndef FREYA_TOOLS_REPL_INTERNAL_H
#define FREYA_TOOLS_REPL_INTERNAL_H

#include <stddef.h>

#include "freya/bytecode.h"
#include "freya/core.h"
#include "freya/value.h"

/* REPL, split by responsibility:
     repl_session.c  trial compilation against the
                     accumulated program and the
                     append-only merge into the session
                     program, with bytecode remapping
     repl.c          input classification, snapshot and
                     rollback, evaluation, and the
                     freya repl command
   The session is persistent state, not source replay:
   indices and declaration pointers in the session program
   never change once assigned. */

typedef struct {
    char *data;
    size_t count;
    size_t capacity;
    int failed;
} FreyaReplText;

typedef struct {
    FreyaReplText declarations;
    FreyaReplText statements;
    /* Append-only compiled program: indices and declaration
       pointers in it never change once assigned. */
    FreyaCompiledProgram *program;
    /* Persistent session locals, one owned value per slot of the
       synthesized main (plus the chunk scratch slot). */
    FreyaValue *locals;
    size_t local_count;
    FreyaArena **arenas;
    size_t arena_count;
    size_t arena_capacity;
    size_t chunk_count;
} FreyaReplSession;

/* One trial compilation of the accumulated program plus a new
   input. On success the arena moves to the session and the
   compiled program is merged into the session program; on a
   check or compile failure the caller prints the diagnostics
   and frees the arena, and nothing has run or been committed. */
typedef struct {
    FreyaArena *arena;
    FreyaCompiledProgram *compiled;
    FreyaDiagList diags;
    /* Statement inputs only: the new input's bytecode range in
       the synthesized main, and the session binding slots. */
    size_t suffix_start;
    size_t suffix_end;
    size_t *session_slots;
    size_t session_slot_count;
} FreyaReplAttempt;

void *freya_repl_xrealloc(void *ptr, size_t size);
void freya_repl_text_append(FreyaReplText *text, const char *data, size_t length);
void freya_repl_text_append_str(FreyaReplText *text, const char *data);
void freya_repl_session_keep_arena(FreyaReplSession *session, FreyaArena *arena);
int freya_repl_compile_attempt(FreyaReplSession *session, const char *extra_decl,
                           const char *extra_stmt, FreyaReplAttempt *attempt);
void freya_repl_attempt_discard(FreyaReplAttempt *attempt);
size_t freya_repl_merge_attempt(FreyaReplSession *session, FreyaReplAttempt *attempt,
                            int is_statement);

#endif
