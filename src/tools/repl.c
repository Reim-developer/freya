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
 * - Session bindings are held in cells. A var captured by a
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

typedef struct {
    char *data;
    size_t count;
    size_t capacity;
    int failed;
} Text;

static void *xrealloc(void *ptr, size_t size) {
    void *grown = realloc(ptr, size == 0 ? 1 : size);
    if (grown == NULL) {
        fputs("freya: out of memory\n", stderr);
        exit(2);
    }
    return grown;
}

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
} Session;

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
} Attempt;

static void session_keep_arena(Session *session, FreyaArena *arena) {
    if (session->arena_count == session->arena_capacity) {
        session->arena_capacity =
            session->arena_capacity == 0 ? 16
                                         : session->arena_capacity * 2;
        session->arenas = (FreyaArena **)xrealloc(
            session->arenas,
            session->arena_capacity * sizeof *session->arenas);
    }
    session->arenas[session->arena_count++] = arena;
}

/* Silent marker statement bracketing a statement input in the
   synthesized main: a constant expression statement, compiling
   to CONST, CONST, ADD_INT, POP with no local and no output.
   The magic constant plus the marker's source offset identify
   the boundary in the compiled main even though instructions
   generated for the input itself may carry spans from elsewhere
   (an inlined constant, a default argument). */
#define REPL_MARKER_TEXT "987654321 + 0\n"
#define REPL_MARKER_VALUE 987654321

static int compile_attempt(Session *session, const char *extra_decl,
                           const char *extra_stmt, Attempt *attempt) {
    Text source;
    FreyaProgram program;
    size_t marker_start = 0;
    size_t marker_end = 0;
    int status;
    memset(attempt, 0, sizeof *attempt);
    memset(&source, 0, sizeof source);
    attempt->arena = freya_arena_new();
    freya_diag_init(&attempt->diags);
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
        marker_start = source.count;
        text_append_str(&source, REPL_MARKER_TEXT);
        text_append_str(&source, extra_stmt);
        text_append_str(&source, "\n");
        marker_end = source.count;
        text_append_str(&source, REPL_MARKER_TEXT);
    }
    text_append_str(&source, "end\n");
    if (source.failed) {
        free(source.data);
        return 2;
    }
    status = freya_load_program_source(attempt->arena, "<repl>",
                                       source.data, source.count,
                                       &program, &attempt->diags);
    free(source.data);
    if (status != 0) {
        return 1;
    }
    if (!freya_check(attempt->arena, &program, &attempt->diags)) {
        return 1;
    }
    attempt->compiled =
        freya_compile(attempt->arena, &program, &attempt->diags);
    if (attempt->compiled == NULL) {
        return 1;
    }
    if (extra_stmt != NULL) {
        const FreyaCompiledFunction *main_fn =
            &attempt->compiled
                 ->functions[attempt->compiled->main_index];
        const FreyaChunk *chunk = &main_fn->chunk;
        size_t offset = 0;
        size_t i;
        attempt->suffix_start = (size_t)-1;
        attempt->suffix_end = (size_t)-1;
        while (offset < chunk->count) {
            size_t length =
                freya_bytecode_instruction_length(chunk, offset);
            size_t want = attempt->suffix_start == (size_t)-1
                              ? marker_start
                              : marker_end;
            if (length == 0) {
                break;
            }
            if (chunk->code[offset] == FREYA_OPCODE_CONST &&
                chunk->spans[offset].offset == want) {
                uint16_t index =
                    freya_bytecode_read_u16(chunk, offset + 1);
                if (index < chunk->constant_count &&
                    chunk->constants[index].kind == FREYA_TYPE_INT &&
                    chunk->constants[index].int_value ==
                        REPL_MARKER_VALUE) {
                    /* Skip the whole marker sequence: CONST,
                       CONST, ADD_INT, POP. */
                    size_t at = offset;
                    int step;
                    for (step = 0; step < 4 && at < chunk->count;
                         step++) {
                        size_t step_length =
                            freya_bytecode_instruction_length(chunk,
                                                              at);
                        if (step_length == 0) {
                            break;
                        }
                        at += step_length;
                    }
                    if (attempt->suffix_start == (size_t)-1) {
                        attempt->suffix_start = at;
                        offset = at;
                        continue;
                    }
                    attempt->suffix_end = offset;
                    break;
                }
            }
            offset += length;
        }
        if (attempt->suffix_start == (size_t)-1 ||
            attempt->suffix_end == (size_t)-1) {
            freya_diag_add(attempt->arena, &attempt->diags,
                           freya_span_make(marker_start, 0, 1, 1),
                           "internal error: cannot locate the "
                           "input in the compiled session");
            return 1;
        }
        /* Session bindings are the named locals still in scope at
           the end of main; inner-scope bindings close earlier. */
        for (i = 0; i < main_fn->debug_local_count; i++) {
            const FreyaDebugLocal *local =
                &main_fn->debug_locals[i];
            size_t j;
            int seen = 0;
            if (local->end_ip != chunk->count) {
                continue;
            }
            for (j = 0; j < attempt->session_slot_count; j++) {
                if (attempt->session_slots[j] == local->slot) {
                    seen = 1;
                }
            }
            if (!seen) {
                attempt->session_slots = (size_t *)xrealloc(
                    attempt->session_slots,
                    (attempt->session_slot_count + 1) *
                        sizeof *attempt->session_slots);
                attempt->session_slots[attempt->session_slot_count++] =
                    local->slot;
            }
        }
    }
    return 0;
}

static void attempt_discard(Attempt *attempt) {
    freya_compiled_program_free(attempt->compiled);
    attempt->compiled = NULL;
    free(attempt->session_slots);
    attempt->session_slots = NULL;
    attempt->session_slot_count = 0;
    freya_arena_free(attempt->arena);
    attempt->arena = NULL;
}

/* Index maps from a fresh compilation to the session program,
   plus the context bytecode remapping needs. */
typedef struct {
    size_t *functions;
    size_t *structs;
    size_t *enums;
    size_t function_count;
    size_t struct_count;
    size_t enum_count;
    size_t descriptor_offset;
    /* Chunk functions only: releases of session binding slots
       (from a return or a ? early return in the input) are
       redirected to a scratch slot, so ending the input early
       does not release the session bindings. */
    const size_t *session_slots;
    size_t session_slot_count;
    size_t scratch_slot;
    int rewrite_releases;
} Remap;

static uint16_t read_u16_at(const uint8_t *code, size_t offset) {
    return (uint16_t)(code[offset] |
                      ((uint16_t)code[offset + 1] << 8));
}

static void write_u16_at(uint8_t *code, size_t offset, size_t value) {
    code[offset] = (uint8_t)(value & 0xFFu);
    code[offset + 1] = (uint8_t)((value >> 8) & 0xFFu);
}

static size_t map_index(const size_t *map, size_t count, size_t index) {
    return index < count ? map[index] : index;
}

/* Rewrites every program-index operand in code[start..end) from
   fresh-compilation indices to session indices. The operand
   domains are the ones the compiler emits: CALL, CALL_METHOD,
   and MAKE_CLOSURE carry a function index; BUILD_STRUCT a struct
   index; BUILD_ENUM and ITER_NEXT an enum index; MAKE_ITERATOR
   a function index for a user iterator and a vtable slot
   otherwise; CALL_CORE_METHOD an aux that is a struct index for
   enumerate/zip, an element kind for the sums, and an enum index
   otherwise (0 when the method ignores it, which remaps to the
   same declaration the fresh compilation meant); CALL_STD an
   enum index, or a reflection descriptor index for
   reflect_from_json; MAKE_DYN vtable entries that are function
   indices, enum indices for a dyn Iterator, or slots for an
   upcast. Everything else is a local slot, a field, a count, or
   a constant index within the copied chunk. */
static void remap_range(uint8_t *code, const FreyaChunk *chunk,
                        size_t start, size_t end, const Remap *remap) {
    size_t offset = start;
    while (offset < end) {
        size_t length =
            freya_bytecode_instruction_length(chunk, offset);
        FreyaOpcode opcode;
        if (length == 0) {
            return;
        }
        opcode = (FreyaOpcode)code[offset];
        switch (opcode) {
        case FREYA_OPCODE_CALL:
        case FREYA_OPCODE_CALL_METHOD:
        case FREYA_OPCODE_MAKE_CLOSURE:
            write_u16_at(code, offset + 1,
                         map_index(remap->functions,
                                   remap->function_count,
                                   read_u16_at(code, offset + 1)));
            break;
        case FREYA_OPCODE_BUILD_STRUCT:
            write_u16_at(code, offset + 1,
                         map_index(remap->structs, remap->struct_count,
                                   read_u16_at(code, offset + 1)));
            break;
        case FREYA_OPCODE_BUILD_ENUM:
        case FREYA_OPCODE_ITER_NEXT:
            write_u16_at(code, offset + 1,
                         map_index(remap->enums, remap->enum_count,
                                   read_u16_at(code, offset + 1)));
            break;
        case FREYA_OPCODE_MAKE_ITERATOR:
            if (code[offset + 1] == FREYA_ITER_SOURCE_USER) {
                write_u16_at(code, offset + 2,
                             map_index(remap->functions,
                                       remap->function_count,
                                       read_u16_at(code, offset + 2)));
            }
            break;
        case FREYA_OPCODE_CALL_CORE_METHOD: {
            uint16_t method = read_u16_at(code, offset + 1);
            uint16_t aux = read_u16_at(code, offset + 7);
            if (method == FREYA_CORE_ITER_ENUMERATE ||
                method == FREYA_CORE_ITER_ZIP) {
                write_u16_at(code, offset + 7,
                             map_index(remap->structs,
                                       remap->struct_count, aux));
            } else if (method != FREYA_CORE_ITER_SUM_INT &&
                       method != FREYA_CORE_ITER_SUM_FLOAT) {
                write_u16_at(code, offset + 7,
                             map_index(remap->enums,
                                       remap->enum_count, aux));
            }
            break;
        }
        case FREYA_OPCODE_CALL_STD: {
            uint16_t aux = read_u16_at(code, offset + 3);
            if (code[offset + 1] == FREYA_STD_REFLECT_FROM_JSON) {
                write_u16_at(code, offset + 3,
                             (size_t)aux + remap->descriptor_offset);
            } else if (aux != 0xFFFFu) {
                write_u16_at(code, offset + 3,
                             map_index(remap->enums,
                                       remap->enum_count, aux));
            }
            break;
        }
        case FREYA_OPCODE_MAKE_DYN: {
            uint8_t mode = code[offset + 1];
            uint16_t count = read_u16_at(code, offset + 2);
            uint16_t i;
            if (mode == FREYA_DYN_UPCAST) {
                break;
            }
            for (i = 0; i < count; i++) {
                size_t at = offset + 4 + (size_t)i * 2;
                if (mode == FREYA_DYN_ITERATOR) {
                    write_u16_at(code, at,
                                 map_index(remap->enums,
                                           remap->enum_count,
                                           read_u16_at(code, at)));
                } else {
                    write_u16_at(code, at,
                                 map_index(remap->functions,
                                           remap->function_count,
                                           read_u16_at(code, at)));
                }
            }
            break;
        }
        case FREYA_OPCODE_RELEASE_LOCAL:
            if (remap->rewrite_releases) {
                uint16_t slot = read_u16_at(code, offset + 1);
                size_t i;
                for (i = 0; i < remap->session_slot_count; i++) {
                    if (remap->session_slots[i] == slot) {
                        write_u16_at(code, offset + 1,
                                     remap->scratch_slot);
                    }
                }
            }
            break;
        default:
            break;
        }
        offset += length;
    }
}

static void mark_ref(size_t ref, const size_t *function_map,
                     int *append_fn, size_t **stack,
                     size_t *stack_count, size_t *stack_capacity) {
    if (function_map[ref] != (size_t)-1 || append_fn[ref]) {
        return;
    }
    append_fn[ref] = 1;
    if (*stack_count == *stack_capacity) {
        *stack_capacity =
            *stack_capacity == 0 ? 32 : *stack_capacity * 2;
        *stack = (size_t *)xrealloc(
            *stack, *stack_capacity * sizeof **stack);
    }
    (*stack)[(*stack_count)++] = ref;
}

/* Marks every function referenced from code[start..end) that is
   not already in the session for appending, pushing newly
   marked functions onto the scan stack. */
static void scan_refs(const FreyaChunk *chunk, size_t start, size_t end,
                      const size_t *function_map, int *append_fn,
                      size_t **stack, size_t *stack_count,
                      size_t *stack_capacity) {
    size_t offset = start;
    while (offset < end) {
        size_t length =
            freya_bytecode_instruction_length(chunk, offset);
        FreyaOpcode opcode;
        if (length == 0) {
            return;
        }
        opcode = (FreyaOpcode)chunk->code[offset];
        switch (opcode) {
        case FREYA_OPCODE_CALL:
        case FREYA_OPCODE_CALL_METHOD:
        case FREYA_OPCODE_MAKE_CLOSURE:
            mark_ref(freya_bytecode_read_u16(chunk, offset + 1),
                     function_map, append_fn, stack, stack_count,
                     stack_capacity);
            break;
        case FREYA_OPCODE_MAKE_ITERATOR:
            if (chunk->code[offset + 1] == FREYA_ITER_SOURCE_USER) {
                mark_ref(freya_bytecode_read_u16(chunk, offset + 2),
                         function_map, append_fn, stack, stack_count,
                         stack_capacity);
            }
            break;
        case FREYA_OPCODE_MAKE_DYN: {
            uint8_t mode = chunk->code[offset + 1];
            uint16_t count =
                freya_bytecode_read_u16(chunk, offset + 2);
            uint16_t k;
            if (mode != FREYA_DYN_UPCAST &&
                mode != FREYA_DYN_ITERATOR) {
                for (k = 0; k < count; k++) {
                    mark_ref(freya_bytecode_read_u16(
                                 chunk, offset + 4 + (size_t)k * 2),
                             function_map, append_fn, stack,
                             stack_count, stack_capacity);
                }
            }
            break;
        }
        default:
            break;
        }
        offset += length;
    }
}

static int is_lambda_name(const char *name) {
    return strncmp(name, "<lambda#", 8) == 0;
}

static size_t find_session_function(const Session *session,
                                    const char *name) {
    size_t i;
    for (i = 0; i < session->program->function_count; i++) {
        if (strcmp(session->program->functions[i].name, name) == 0) {
            return i;
        }
    }
    return (size_t)-1;
}

static void copy_chunk(FreyaChunk *dst, const FreyaChunk *src,
                       size_t start, size_t end, const Remap *remap) {
    size_t i;
    memset(dst, 0, sizeof *dst);
    dst->count = end - start;
    dst->capacity = dst->count;
    dst->code = (uint8_t *)xrealloc(NULL, dst->count);
    dst->spans = (FreyaSpan *)xrealloc(
        NULL, (dst->count == 0 ? 1 : dst->count) * sizeof *dst->spans);
    if (dst->count > 0) {
        memcpy(dst->code, src->code + start, dst->count);
        memcpy(dst->spans, src->spans + start,
               dst->count * sizeof *dst->spans);
    }
    dst->constant_count = src->constant_count;
    dst->constant_capacity = src->constant_count;
    dst->constants = (FreyaValue *)xrealloc(
        NULL, (dst->constant_count == 0 ? 1 : dst->constant_count) *
                  sizeof *dst->constants);
    for (i = 0; i < dst->constant_count; i++) {
        dst->constants[i] = freya_value_retain(src->constants[i]);
    }
    /* Remap in place; instruction lengths decode from the source
       chunk at the same relative offsets. */
    {
        FreyaChunk view = *src;
        view.code = dst->code;
        view.count = dst->count;
        remap_range(dst->code, &view, 0, dst->count, remap);
    }
}

static void copy_function(FreyaCompiledFunction *dst,
                          const FreyaCompiledFunction *src,
                          const Remap *remap) {
    memset(dst, 0, sizeof *dst);
    dst->name = src->name;
    dst->file = src->file;
    dst->arity = src->arity;
    dst->capture_count = src->capture_count;
    dst->return_kind = src->return_kind;
    dst->is_generator = src->is_generator;
    dst->is_async = src->is_async;
    /* Bodyless declarations dispatch on these flags and the
       borrowed declaration; dropping them would turn a host
       or extern call into a silent void return. */
    dst->is_extern = src->is_extern;
    dst->is_host = src->is_host;
    dst->decl = src->decl;
    dst->max_locals = src->max_locals;
    dst->param_kinds = (FreyaTypeKind *)xrealloc(
        NULL, (src->arity == 0 ? 1 : src->arity) *
                  sizeof *dst->param_kinds);
    if (src->arity > 0) {
        memcpy(dst->param_kinds, src->param_kinds,
               src->arity * sizeof *dst->param_kinds);
    }
    dst->debug_local_count = src->debug_local_count;
    dst->debug_locals = (FreyaDebugLocal *)xrealloc(
        NULL, (src->debug_local_count == 0
                   ? 1
                   : src->debug_local_count) *
                  sizeof *dst->debug_locals);
    if (src->debug_local_count > 0) {
        memcpy(dst->debug_locals, src->debug_locals,
               src->debug_local_count * sizeof *dst->debug_locals);
    }
    copy_chunk(&dst->chunk, &src->chunk, 0, src->chunk.count, remap);
}

/* Merges a successful compilation into the append-only session
   program and returns the appended chunk function index for a
   statement input, or (size_t)-1 for a declaration input. The
   attempt's compiled program is freed; its arena moves to the
   session. */
static size_t merge_attempt(Session *session, Attempt *attempt,
                            int is_statement) {
    FreyaCompiledProgram *fresh = attempt->compiled;
    FreyaCompiledProgram *program = session->program;
    Remap remap;
    int *append_fn;
    size_t *stack = NULL;
    size_t stack_count = 0;
    size_t stack_capacity = 0;
    size_t chunk_index = (size_t)-1;
    size_t i;
    memset(&remap, 0, sizeof remap);
    remap.function_count = fresh->function_count;
    remap.struct_count = fresh->struct_count;
    remap.enum_count = fresh->enum_count;
    remap.functions = (size_t *)xrealloc(
        NULL, (remap.function_count == 0 ? 1 : remap.function_count) *
                  sizeof *remap.functions);
    remap.structs = (size_t *)xrealloc(
        NULL, (remap.struct_count == 0 ? 1 : remap.struct_count) *
                  sizeof *remap.structs);
    remap.enums = (size_t *)xrealloc(
        NULL, (remap.enum_count == 0 ? 1 : remap.enum_count) *
                  sizeof *remap.enums);
    append_fn = (int *)xrealloc(
        NULL, (remap.function_count == 0 ? 1 : remap.function_count) *
                  sizeof *append_fn);
    memset(append_fn, 0,
           remap.function_count * sizeof *append_fn);
    for (i = 0; i < remap.function_count; i++) {
        remap.functions[i] = (size_t)-1;
    }

    /* Structs and enums keep their first declaration pointer, so
       values created by earlier inputs stay equal to values
       created later. New declarations append. */
    for (i = 0; i < fresh->struct_count; i++) {
        size_t j;
        remap.structs[i] = (size_t)-1;
        for (j = 0; j < program->struct_count; j++) {
            if (strcmp(program->structs[j]->name,
                       fresh->structs[i]->name) == 0) {
                remap.structs[i] = j;
                break;
            }
        }
        if (remap.structs[i] == (size_t)-1) {
            program->structs = (const FreyaIrStructDecl **)xrealloc(
                program->structs,
                (program->struct_count + 1) * sizeof *program->structs);
            remap.structs[i] = program->struct_count;
            program->structs[program->struct_count++] =
                fresh->structs[i];
        }
    }
    for (i = 0; i < fresh->enum_count; i++) {
        size_t j;
        remap.enums[i] = (size_t)-1;
        for (j = 0; j < program->enum_count; j++) {
            if (strcmp(program->enums[j]->name,
                       fresh->enums[i]->name) == 0) {
                remap.enums[i] = j;
                break;
            }
        }
        if (remap.enums[i] == (size_t)-1) {
            program->enums = (const FreyaIrEnumDecl **)xrealloc(
                program->enums,
                (program->enum_count + 1) * sizeof *program->enums);
            remap.enums[i] = program->enum_count;
            program->enums[program->enum_count++] = fresh->enums[i];
        }
    }

    /* Reflection descriptors append; their result enum index is
       remapped to the session enum. The type registry is the
       fresh compilation's, so reflection sees every declaration
       committed so far. */
    remap.descriptor_offset = program->reflect_descriptor_count;
    for (i = 0; i < fresh->reflect_descriptor_count; i++) {
        FreyaReflectDescriptor *descriptor =
            fresh->reflect_descriptors[i];
        if (descriptor->result_enum_index != 0xFFFFu) {
            descriptor->result_enum_index =
                map_index(remap.enums, remap.enum_count,
                          descriptor->result_enum_index);
        }
        if (program->reflect_descriptor_count ==
            program->reflect_descriptor_capacity) {
            program->reflect_descriptor_capacity =
                program->reflect_descriptor_capacity == 0
                    ? 8
                    : program->reflect_descriptor_capacity * 2;
            program->reflect_descriptors =
                (FreyaReflectDescriptor **)xrealloc(
                    program->reflect_descriptors,
                    program->reflect_descriptor_capacity *
                        sizeof *program->reflect_descriptors);
        }
        program->reflect_descriptors
            [program->reflect_descriptor_count++] = descriptor;
    }
    program->reflect_types = fresh->reflect_types;
    program->reflect_type_count = fresh->reflect_type_count;

    /* Named functions already in the session keep their index;
       new named functions append. Lambdas and main append fresh
       when new code references them: a lambda's numbering is not
       a stable identity, and main is the whole accumulated
       program, so an explicit main() call runs that program. */
    for (i = 0; i < fresh->function_count; i++) {
        const char *name = fresh->functions[i].name;
        size_t existing;
        if (is_lambda_name(name) || strcmp(name, "main") == 0) {
            continue;
        }
        existing = find_session_function(session, name);
        if (existing != (size_t)-1) {
            remap.functions[i] = existing;
        } else {
            mark_ref(i, remap.functions, append_fn, &stack,
                     &stack_count, &stack_capacity);
        }
    }
    if (is_statement) {
        const FreyaCompiledFunction *main_fn =
            &fresh->functions[fresh->main_index];
        scan_refs(&main_fn->chunk, attempt->suffix_start,
                  attempt->suffix_end, remap.functions, append_fn,
                  &stack, &stack_count, &stack_capacity);
    }
    while (stack_count > 0) {
        size_t index = stack[--stack_count];
        const FreyaCompiledFunction *function =
            &fresh->functions[index];
        scan_refs(&function->chunk, 0, function->chunk.count,
                  remap.functions, append_fn, &stack, &stack_count,
                  &stack_capacity);
    }
    free(stack);

    /* Reserve session indices for everything appending, then copy
       with operands remapped. */
    for (i = 0; i < fresh->function_count; i++) {
        if (append_fn[i]) {
            remap.functions[i] = program->function_count++;
        }
    }
    if (is_statement) {
        chunk_index = program->function_count++;
    }
    program->functions = (FreyaCompiledFunction *)xrealloc(
        program->functions,
        (program->function_count == 0 ? 1 : program->function_count) *
            sizeof *program->functions);
    for (i = 0; i < fresh->function_count; i++) {
        if (append_fn[i]) {
            copy_function(&program->functions[remap.functions[i]],
                          &fresh->functions[i], &remap);
        }
    }
    if (is_statement) {
        const FreyaCompiledFunction *main_fn =
            &fresh->functions[fresh->main_index];
        FreyaCompiledFunction *chunk_fn =
            &program->functions[chunk_index];
        char name[64];
        Remap chunk_remap = remap;
        memset(chunk_fn, 0, sizeof *chunk_fn);
        snprintf(name, sizeof name, "<repl chunk %zu>",
                 session->chunk_count++);
        chunk_fn->name = freya_arena_strdup(attempt->arena, name);
        chunk_fn->file = main_fn->file;
        chunk_fn->arity = 0;
        chunk_fn->capture_count = 0;
        chunk_fn->return_kind = FREYA_TYPE_VOID;
        chunk_fn->is_generator = 0;
        /* One scratch slot past main's locals receives the
           redirected session-binding releases. */
        chunk_fn->max_locals = main_fn->max_locals + 1;
        chunk_fn->param_kinds = (FreyaTypeKind *)xrealloc(
            NULL, sizeof *chunk_fn->param_kinds);
        chunk_remap.session_slots = attempt->session_slots;
        chunk_remap.session_slot_count = attempt->session_slot_count;
        chunk_remap.scratch_slot = main_fn->max_locals;
        chunk_remap.rewrite_releases = 1;
        copy_chunk(&chunk_fn->chunk, &main_fn->chunk,
                   attempt->suffix_start, attempt->suffix_end,
                   &chunk_remap);
        /* Fall off the end of the input: return void. */
        chunk_fn->chunk.code = (uint8_t *)xrealloc(
            chunk_fn->chunk.code, chunk_fn->chunk.count + 2);
        chunk_fn->chunk.spans = (FreyaSpan *)xrealloc(
            chunk_fn->chunk.spans,
            (chunk_fn->chunk.count + 2) *
                sizeof *chunk_fn->chunk.spans);
        {
            FreyaSpan span = chunk_fn->chunk.count > 0
                                 ? chunk_fn->chunk
                                       .spans[chunk_fn->chunk.count -
                                              1]
                                 : freya_span_make(0, 0, 1, 1);
            chunk_fn->chunk.code[chunk_fn->chunk.count] =
                FREYA_OPCODE_VOID;
            chunk_fn->chunk.spans[chunk_fn->chunk.count] = span;
            chunk_fn->chunk.count++;
            chunk_fn->chunk.code[chunk_fn->chunk.count] =
                FREYA_OPCODE_RETURN;
            chunk_fn->chunk.spans[chunk_fn->chunk.count] = span;
            chunk_fn->chunk.count++;
            chunk_fn->chunk.capacity = chunk_fn->chunk.count;
        }
        /* Named session bindings, for any later inspection of
           the chunk frame. */
        chunk_fn->debug_locals = (FreyaDebugLocal *)xrealloc(
            NULL, (main_fn->debug_local_count == 0
                       ? 1
                       : main_fn->debug_local_count) *
                      sizeof *chunk_fn->debug_locals);
        chunk_fn->debug_local_count = 0;
        for (i = 0; i < main_fn->debug_local_count; i++) {
            const FreyaDebugLocal *local =
                &main_fn->debug_locals[i];
            if (local->end_ip == main_fn->chunk.count) {
                FreyaDebugLocal *entry =
                    &chunk_fn->debug_locals
                         [chunk_fn->debug_local_count++];
                entry->name = local->name;
                entry->slot = local->slot;
                entry->start_ip = 0;
                entry->end_ip = chunk_fn->chunk.count;
            }
        }
        program->main_index = (int)chunk_index;
    }

    free(append_fn);
    free(remap.functions);
    free(remap.structs);
    free(remap.enums);
    session_keep_arena(session, attempt->arena);
    attempt->arena = NULL;
    freya_compiled_program_free(fresh);
    attempt->compiled = NULL;
    return chunk_index;
}

/* Snapshot of the session locals before a statement input runs:
   a retained copy of every slot, plus the retained contents of
   every cell slot, because a captured var is mutated through
   its cell. Restoring puts the bindings back exactly; heap
   objects reachable from a binding (an array element, say) are
   side effects and are not rolled back. */
typedef struct {
    FreyaValue *locals;
    FreyaValue *cell_contents;
    size_t count;
} Snapshot;

static void snapshot_take(const Session *session, Snapshot *snapshot) {
    size_t i;
    snapshot->count = session->local_count;
    snapshot->locals = (FreyaValue *)xrealloc(
        NULL, (snapshot->count == 0 ? 1 : snapshot->count) *
                  sizeof *snapshot->locals);
    snapshot->cell_contents = (FreyaValue *)xrealloc(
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

static void snapshot_restore(Session *session, Snapshot *snapshot) {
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

/* host is contextual, so a host declaration starts with an
   identifier token: host function ... . */
static int chunk_starts_host_function(const char *chunk) {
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
             strcmp(first->text, "host") == 0 &&
             second->kind == FREYA_TOK_FUNCTION;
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


/* Releasing session bindings outside a chunk can drop a
   suspended generator; its deferred cleanups run here, in a
   fresh VM for the session program. A cleanup failure after a
   successful input is reported; after a failed input it is
   suppressed under the original error. */
static int drain_session_finalizers(Session *session, FILE *in,
                                    FILE *out, FILE *err,
                                    int suppress) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaVmOptions options;
    int status;
    session_keep_arena(session, arena);
    freya_diag_init(&diags);
    memset(&options, 0, sizeof options);
    options.jit_enabled = 1;
    options.jit_threshold = FREYA_JIT_DEFAULT_THRESHOLD;
    options.jit = freya_jit_interface();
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
static void run_statement(Session *session, Attempt *attempt,
                          const char *commit_text, FILE *in,
                          FILE *out, FILE *err) {
    Snapshot snapshot;
    FreyaArena *arena = attempt->arena;
    size_t chunk_index;
    FreyaVmOptions options;
    int status;
    size_t i;
    snapshot_take(session, &snapshot);
    chunk_index = merge_attempt(session, attempt, 1);
    memset(&options, 0, sizeof options);
    options.jit_enabled = 1;
    options.jit_threshold = FREYA_JIT_DEFAULT_THRESHOLD;
    options.program_args = NULL;
    options.program_arg_count = 0;
    options.jit = freya_jit_interface();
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
        text_append_str(&session->statements, commit_text);
        text_append_str(&session->statements, "\n");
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
static void eval_chunk(Session *session, const char *chunk, FILE *in,
                       FILE *out, FILE *err) {
    FreyaTokenKind first = first_token_kind(chunk);
    Attempt attempt;
    int status;
    if (first == FREYA_TOK_EOF) {
        return;
    }
    if (is_declaration_start(first) ||
        chunk_starts_host_function(chunk) ||
        (first == FREYA_TOK_IDENT &&
         strncmp(chunk, "class", 5) == 0)) {
        status = compile_attempt(session, chunk, NULL, &attempt);
        if (status == 0) {
            merge_attempt(session, &attempt, 0);
            text_append_str(&session->declarations, chunk);
            text_append_str(&session->declarations, "\n");
            free(attempt.session_slots);
        } else {
            freya_diag_print(&attempt.diags, "<repl>", err);
            attempt_discard(&attempt);
        }
        return;
    }
    if (!is_statement_start(first)) {
        /* Bare expression: print its value. The print form is
           only trial-compiled, never trial-run, so an expression
           that does not check as printable (a void call, an
           assignment) falls through to the plain form and still
           executes exactly once. */
        Text wrapped;
        memset(&wrapped, 0, sizeof wrapped);
        text_append_str(&wrapped, "print(");
        text_append_str(&wrapped, chunk);
        text_append_str(&wrapped, ")");
        status =
            compile_attempt(session, NULL, wrapped.data, &attempt);
        if (status == 0) {
            run_statement(session, &attempt, wrapped.data, in, out,
                          err);
            free(wrapped.data);
            return;
        }
        attempt_discard(&attempt);
        free(wrapped.data);
    }
    status = compile_attempt(session, NULL, chunk, &attempt);
    if (status == 0) {
        run_statement(session, &attempt, chunk, in, out, err);
    } else {
        freya_diag_print(&attempt.diags, "<repl>", err);
        attempt_discard(&attempt);
    }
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
    size_t i;
    int status = 0;
    memset(&session, 0, sizeof session);
    memset(&chunk, 0, sizeof chunk);
    session.program = (FreyaCompiledProgram *)xrealloc(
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
        text_append_str(&chunk, line);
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
