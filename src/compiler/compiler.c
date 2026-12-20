#include "freya/compiler.h"

#include "compiler/monomorphize.h"
#include "core/alloc.h"

#include <stdlib.h>
#include <string.h>

/* Compiler from checked AST to bytecode. Scopes resolve to local
   slots at compile time; leaving a scope emits RELEASE_LOCAL for
   every local declared in it, on normal, break, continue, and
   return paths alike, matching the ownership discipline in
   freya/value.h. */

typedef struct {
    const char *name; /* NULL for hidden slots */
    size_t slot;
    int depth;
    int active;
    size_t debug_index; /* into Compiler.debug_locals, or (size_t)-1
                           for a hidden slot */
} Local;

typedef struct {
    size_t *break_jumps;
    size_t break_count;
    size_t break_capacity;
    size_t *continue_jumps;
    size_t continue_count;
    size_t continue_capacity;
    size_t continue_target; /* SIZE_MAX when not yet known */
    size_t locals_mark;     /* locals declared before the loop body */
    size_t break_locals_mark; /* locals released by break */
} Loop;

typedef struct {
    FreyaArena *arena;
    FreyaProgram *program;
    FreyaDiagList *diags;
    FreyaCompiledProgram *compiled;
    FreyaChunk *chunk;
    Local *locals;
    size_t local_count;
    size_t local_capacity;
    size_t next_slot;
    size_t max_locals;
    /* Named-local ranges for the function being compiled; ownership
       moves to the FreyaCompiledFunction at the end of
       compile_function. */
    FreyaDebugLocal *debug_locals;
    size_t debug_local_count;
    size_t debug_local_capacity;
    int scope_depth;
    Loop *loops;
    int current_is_method;
    size_t loop_count;
    size_t loop_capacity;
    int failed;
} Compiler;

static size_t reflect_descriptor_index(Compiler *compiler,
                                       FreyaExpr *expr);

static void compile_error(Compiler *compiler, FreyaSpan span,
                          const char *message) {
    if (!compiler->failed) {
        freya_diag_add(compiler->arena, compiler->diags, span, "%s", message);
    }
    compiler->failed = 1;
}

static void emit_byte(Compiler *compiler, uint8_t byte, FreyaSpan span) {
    FreyaChunk *chunk = compiler->chunk;
    if (chunk->count == chunk->capacity) {
        chunk->capacity = chunk->capacity == 0 ? 64 : chunk->capacity * 2;
        chunk->code = (uint8_t *)freya_xrealloc(chunk->code, chunk->capacity);
        chunk->spans = (FreyaSpan *)freya_xrealloc(
            chunk->spans, chunk->capacity * sizeof *chunk->spans);
    }
    chunk->code[chunk->count] = byte;
    chunk->spans[chunk->count] = span;
    chunk->count++;
}

static void emit_op(Compiler *compiler, FreyaOpcode opcode, FreyaSpan span) {
    emit_byte(compiler, (uint8_t)opcode, span);
}

static void emit_u16(Compiler *compiler, size_t value, FreyaSpan span) {
    if (value > 0xFFFFu) {
        compile_error(compiler, span, "program is too large to compile");
        value = 0xFFFFu;
    }
    emit_byte(compiler, (uint8_t)(value & 0xFFu), span);
    emit_byte(compiler, (uint8_t)((value >> 8) & 0xFFu), span);
}

static size_t emit_jump(Compiler *compiler, FreyaOpcode opcode,
                        FreyaSpan span) {
    size_t offset = compiler->chunk->count;
    emit_op(compiler, opcode, span);
    emit_byte(compiler, 0xFF, span);
    emit_byte(compiler, 0xFF, span);
    emit_byte(compiler, 0xFF, span);
    emit_byte(compiler, 0xFF, span);
    return offset;
}

static void patch_jump_to(Compiler *compiler, size_t offset, size_t target) {
    FreyaChunk *chunk = compiler->chunk;
    int64_t relative = (int64_t)target - (int64_t)(offset + 5);
    uint32_t encoded = (uint32_t)(int32_t)relative;
    chunk->code[offset + 1] = (uint8_t)(encoded & 0xFFu);
    chunk->code[offset + 2] = (uint8_t)((encoded >> 8) & 0xFFu);
    chunk->code[offset + 3] = (uint8_t)((encoded >> 16) & 0xFFu);
    chunk->code[offset + 4] = (uint8_t)((encoded >> 24) & 0xFFu);
}

static void patch_jump(Compiler *compiler, size_t offset) {
    patch_jump_to(compiler, offset, compiler->chunk->count);
}

static size_t add_constant(Compiler *compiler, FreyaValue value,
                           FreyaSpan span) {
    FreyaChunk *chunk = compiler->chunk;
    if (chunk->constant_count == chunk->constant_capacity) {
        chunk->constant_capacity =
            chunk->constant_capacity == 0 ? 16 : chunk->constant_capacity * 2;
        chunk->constants = (FreyaValue *)freya_xrealloc(
            chunk->constants,
            chunk->constant_capacity * sizeof *chunk->constants);
    }
    if (chunk->constant_count > 0xFFFFu) {
        compile_error(compiler, span, "too many constants in one function");
    }
    chunk->constants[chunk->constant_count] = value;
    return chunk->constant_count++;
}

static void emit_constant(Compiler *compiler, FreyaValue value,
                          FreyaSpan span) {
    size_t index = add_constant(compiler, value, span);
    emit_op(compiler, FREYA_OPCODE_CONST, span);
    emit_u16(compiler, index, span);
}

static size_t declare_local(Compiler *compiler, const char *name) {
    Local *local;
    if (compiler->local_count == compiler->local_capacity) {
        compiler->local_capacity =
            compiler->local_capacity == 0 ? 32 : compiler->local_capacity * 2;
        compiler->locals = (Local *)freya_xrealloc(
            compiler->locals, compiler->local_capacity * sizeof *compiler->locals);
    }
    local = &compiler->locals[compiler->local_count++];
    local->name = name;
    local->slot = compiler->next_slot++;
    local->depth = compiler->scope_depth;
    local->active = 1;
    local->debug_index = (size_t)-1;
    if (name != NULL) {
        /* Record the debugger range. It opens at the next
           instruction to be emitted: parameters and captures are
           declared before any code, so they start at 0, and a
           binding declared after its initializer is evaluated
           becomes visible only once its store is reached. The
           range closes in scope_leave, at match-arm exit, or at
           the end of the function. Hidden slots (name NULL) get
           no entry, so they never appear by name. */
        FreyaDebugLocal *debug_local;
        if (compiler->debug_local_count ==
            compiler->debug_local_capacity) {
            compiler->debug_local_capacity =
                compiler->debug_local_capacity == 0
                    ? 32
                    : compiler->debug_local_capacity * 2;
            compiler->debug_locals = (FreyaDebugLocal *)freya_xrealloc(
                compiler->debug_locals,
                compiler->debug_local_capacity *
                    sizeof *compiler->debug_locals);
        }
        local->debug_index = compiler->debug_local_count;
        debug_local =
            &compiler->debug_locals[compiler->debug_local_count++];
        debug_local->name = name;
        debug_local->slot = local->slot;
        debug_local->start_ip = compiler->chunk->count;
        debug_local->end_ip = (size_t)-1;
    }
    if (compiler->next_slot > compiler->max_locals) {
        compiler->max_locals = compiler->next_slot;
    }
    return local->slot;
}

/* Closes a local's debugger range at end_ip (exclusive). The first
   close wins: a range is closed exactly once, when its scope is
   left, and later closes on other paths must not extend it. */
static void close_debug_local(Compiler *compiler, const Local *local,
                              size_t end_ip) {
    if (local->debug_index != (size_t)-1) {
        FreyaDebugLocal *debug_local =
            &compiler->debug_locals[local->debug_index];
        if (debug_local->end_ip == (size_t)-1) {
            debug_local->end_ip = end_ip;
        }
    }
}

static int resolve_local(Compiler *compiler, const char *name,
                         size_t *slot_out) {
    size_t i = compiler->local_count;
    while (i > 0) {
        Local *local = &compiler->locals[--i];
        if (local->active && local->name != NULL &&
            strcmp(local->name, name) == 0) {
            *slot_out = local->slot;
            return 1;
        }
    }
    return 0;
}

/* Emits releases for active locals declared at or after mark,
   newest first. Does not deactivate them; the caller decides. */
static void emit_releases_from(Compiler *compiler, size_t mark,
                               FreyaSpan span) {
    size_t i = compiler->local_count;
    while (i > mark) {
        Local *local = &compiler->locals[--i];
        if (local->active) {
            emit_op(compiler, FREYA_OPCODE_RELEASE_LOCAL, span);
            emit_u16(compiler, local->slot, span);
        }
    }
}

static void scope_enter(Compiler *compiler) {
    compiler->scope_depth++;
}

static void scope_leave(Compiler *compiler, size_t mark, FreyaSpan span) {
    size_t i;
    /* Debugger ranges end where the scope's code ends, before the
       releases: the first instruction after the scope (including
       a break target patched to here) is already out of scope. */
    size_t end_ip = compiler->chunk->count;
    emit_releases_from(compiler, mark, span);
    for (i = mark; i < compiler->local_count; i++) {
        close_debug_local(compiler, &compiler->locals[i], end_ip);
        compiler->locals[i].active = 0;
    }
    compiler->local_count = mark;
    compiler->scope_depth--;
    /* Slots are reused by later scopes: released locals hold void. */
    compiler->next_slot = mark == 0
                              ? 0
                              : compiler->locals[mark - 1].slot + 1;
}

static int find_function_index(Compiler *compiler, const char *name) {
    size_t i;
    if (name == NULL) return -1;
    for (i = 0; i < compiler->program->functions.count; i++) {
        const FreyaFunction *function = (const FreyaFunction *)freya_vec_get(
            &compiler->program->functions, i);
        if (strcmp(function->name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static int find_struct_index(Compiler *compiler, const char *name) {
    size_t i;
    for (i = 0; i < compiler->program->structs.count; i++) {
        const FreyaStructDecl *decl = (const FreyaStructDecl *)freya_vec_get(
            &compiler->program->structs, i);
        if (strcmp(decl->name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static int find_enum_index(Compiler *compiler, const char *name) {
    size_t i;
    if (name == NULL) {
        return -1;
    }
    for (i = 0; i < compiler->program->enums.count; i++) {
        const FreyaEnumDecl *decl = (const FreyaEnumDecl *)freya_vec_get(
            &compiler->program->enums, i);
        if (strcmp(decl->name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static size_t field_index(const FreyaStructDecl *decl, const char *name) {
    size_t i;
    for (i = 0; i < decl->fields.count; i++) {
        const FreyaStructField *field =
            (const FreyaStructField *)freya_vec_get(&decl->fields, i);
        if (strcmp(field->name, name) == 0) {
            return i;
        }
    }
    return decl->fields.count;
}


/* Emits the zero value of a type for a constructor-omitted field.
   The checker has already proven the type has a zero (see
   type_has_zero in checker_expr.c); the two must agree. Post-
   monomorphization field types are concrete, and generic
   instantiations carry mangled declaration names, so struct and
   enum lookup is by the type's struct_name. */
static void emit_zero_value(Compiler *compiler, const FreyaType *type,
                            FreyaSpan span, int depth) {
    size_t i;
    if (type == NULL || depth > 64) {
        emit_op(compiler, FREYA_OPCODE_VOID, span);
        return;
    }
    switch (type->kind) {
    case FREYA_TYPE_INT:
        emit_constant(compiler, freya_value_int(0), span);
        break;
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
        emit_constant(compiler,
                      freya_value_sized_int(type->kind, 0), span);
        break;
    case FREYA_TYPE_U64:
        emit_constant(compiler, freya_value_u64(0), span);
        break;
    case FREYA_TYPE_FLOAT:
        emit_constant(compiler, freya_value_float(0.0), span);
        break;
    case FREYA_TYPE_F32:
        emit_constant(compiler, freya_value_f32(0.0f), span);
        break;
    case FREYA_TYPE_CHAR:
        emit_constant(compiler, freya_value_char(0), span);
        break;
    case FREYA_TYPE_BOOL:
        emit_constant(compiler, freya_value_bool(0), span);
        break;
    case FREYA_TYPE_STRING:
        emit_constant(compiler, freya_value_string("", 0), span);
        break;
    case FREYA_TYPE_ARRAY:
        emit_op(compiler, FREYA_OPCODE_BUILD_ARRAY, span);
        emit_u16(compiler, 0, span);
        break;
    case FREYA_TYPE_MAP:
    case FREYA_TYPE_SET:
        emit_op(compiler, FREYA_OPCODE_BUILD_COLLECTION, span);
        emit_byte(compiler,
                  (uint8_t)(type->kind == FREYA_TYPE_MAP), span);
        emit_u16(compiler, 0, span);
        break;
    case FREYA_TYPE_RANGE:
        emit_constant(compiler, freya_value_int(0), span);
        emit_constant(compiler, freya_value_int(0), span);
        emit_op(compiler, FREYA_OPCODE_BUILD_RANGE, span);
        emit_byte(compiler, 0, span);
        break;
    case FREYA_TYPE_TUPLE:
        for (i = 0; i < type->params.count; i++) {
            emit_zero_value(
                compiler,
                *(FreyaType *const *)freya_vec_get(&type->params, i),
                span, depth + 1);
        }
        emit_op(compiler, FREYA_OPCODE_BUILD_TUPLE, span);
        emit_u16(compiler, type->params.count, span);
        break;
    case FREYA_TYPE_STRUCT: {
        int index = find_struct_index(compiler, type->struct_name);
        const FreyaStructDecl *decl =
            index >= 0 ? compiler->compiled->structs[index] : NULL;
        if (decl == NULL) {
            emit_op(compiler, FREYA_OPCODE_VOID, span);
            break;
        }
        for (i = 0; i < decl->fields.count; i++) {
            const FreyaStructField *field =
                (const FreyaStructField *)freya_vec_get(&decl->fields,
                                                        i);
            emit_zero_value(compiler, field->type, span, depth + 1);
        }
        emit_op(compiler, FREYA_OPCODE_BUILD_STRUCT, span);
        emit_u16(compiler, (size_t)index, span);
        emit_u16(compiler, decl->fields.count, span);
        for (i = 0; i < decl->fields.count; i++) {
            emit_u16(compiler, i, span);
        }
        break;
    }
    case FREYA_TYPE_ENUM: {
        int index = find_enum_index(compiler, type->struct_name);
        const FreyaEnumDecl *decl =
            index >= 0 ? compiler->compiled->enums[index] : NULL;
        size_t variant = 0;
        if (decl == NULL || decl->variants.count == 0) {
            emit_op(compiler, FREYA_OPCODE_VOID, span);
            break;
        }
        if (strncmp(decl->name, "Option<", 7) == 0 ||
            strcmp(decl->name, "Option") == 0) {
            variant = 1; /* None */
        }
        {
            const FreyaEnumVariant *chosen =
                (const FreyaEnumVariant *)freya_vec_get(
                    &decl->variants, variant);
            if (chosen->payload != NULL && variant == 0) {
                emit_zero_value(compiler, chosen->payload, span,
                                depth + 1);
            } else {
                emit_op(compiler, FREYA_OPCODE_VOID, span);
            }
        }
        emit_op(compiler, FREYA_OPCODE_BUILD_ENUM, span);
        emit_u16(compiler, (size_t)index, span);
        emit_u16(compiler, variant, span);
        break;
    }
    default:
        emit_op(compiler, FREYA_OPCODE_VOID, span);
        break;
    }
}

static void compile_expr(Compiler *compiler, FreyaExpr *expr);
static void compile_block(Compiler *compiler, const FreyaVec *body);

static void emit_load_local(Compiler *compiler, size_t slot,
                            FreyaSpan span) {
    emit_op(compiler, FREYA_OPCODE_LOAD_LOCAL, span);
    emit_u16(compiler, slot, span);
}

static void emit_store_local(Compiler *compiler, size_t slot,
                             FreyaSpan span) {
    emit_op(compiler, FREYA_OPCODE_STORE_LOCAL, span);
    emit_u16(compiler, slot, span);
}

/* Compiles match arms. The scrutinee is evaluated once into a
   hidden local; each arm tests the tag, binds the payload, and
   runs its body or value expression. Exhaustiveness is proven by
   the checker, so the fallthrough is unreachable; a void is still
   pushed for a match expression to keep the stack balanced. */
/* One extraction step from the scrutinee to a nested pattern
   value: an enum payload load, or a field load (struct fields and
   tuple elements share the field layout). */
typedef struct {
    int is_payload;
    size_t field;
} PatternStep;

#define FREYA_MAX_PATTERN_DEPTH 256

static void emit_pattern_load(Compiler *compiler, size_t scrutinee_slot,
                              const PatternStep *steps, size_t step_count,
                              FreyaSpan span) {
    size_t i;
    emit_load_local(compiler, scrutinee_slot, span);
    for (i = 0; i < step_count; i++) {
        if (steps[i].is_payload) {
            emit_op(compiler, FREYA_OPCODE_ENUM_PAYLOAD, span);
        } else {
            emit_op(compiler, FREYA_OPCODE_FIELD_LOAD, span);
            emit_u16(compiler, steps[i].field, span);
        }
    }
}

typedef struct {
    size_t *offsets;
    size_t count;
    size_t capacity;
} JumpList;

static void jump_list_push(JumpList *list, size_t offset) {
    if (list->count == list->capacity) {
        list->capacity = list->capacity == 0 ? 8 : list->capacity * 2;
        list->offsets = (size_t *)freya_xrealloc(list->offsets,
                                           list->capacity *
                                               sizeof *list->offsets);
    }
    list->offsets[list->count++] = offset;
}

static void jump_list_patch_all(Compiler *compiler, JumpList *list) {
    size_t i;
    for (i = 0; i < list->count; i++) {
        patch_jump(compiler, list->offsets[i]);
    }
    free(list->offsets);
    list->offsets = NULL;
    list->count = 0;
    list->capacity = 0;
}

/* Emits the pure tests for one pattern: no binding stores, so a
   failed test leaks nothing. Every failed test jumps to the next
   arm through the fail list. */
static void compile_pattern_test(Compiler *compiler,
                                 const FreyaPattern *pattern,
                                 size_t scrutinee_slot,
                                 PatternStep *steps, size_t step_count,
                                 JumpList *fail_jumps, FreyaSpan span) {
    size_t i;
    if (step_count >= FREYA_MAX_PATTERN_DEPTH) {
        compile_error(compiler, span, "pattern is nested too deeply");
        return;
    }
    switch (pattern->kind) {
    case FREYA_PATTERN_WILDCARD:
    case FREYA_PATTERN_BINDING:
    case FREYA_PATTERN_NAME:
    case FREYA_PATTERN_MACRO: /* expanded before checking */
        break;
    case FREYA_PATTERN_AT:
        compile_pattern_test(compiler, pattern->sub, scrutinee_slot,
                             steps, step_count, fail_jumps, span);
        break;
    case FREYA_PATTERN_VARIANT:
        emit_pattern_load(compiler, scrutinee_slot, steps, step_count,
                          span);
        emit_op(compiler, FREYA_OPCODE_ENUM_TAG, span);
        emit_constant(compiler,
                      freya_value_int((int64_t)pattern->variant_index),
                      span);
        emit_op(compiler, FREYA_OPCODE_EQ_INT, span);
        jump_list_push(fail_jumps,
                       emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE,
                                 span));
        if (pattern->sub != NULL) {
            steps[step_count].is_payload = 1;
            steps[step_count].field = 0;
            compile_pattern_test(compiler, pattern->sub, scrutinee_slot,
                                 steps, step_count + 1, fail_jumps, span);
        }
        break;
    case FREYA_PATTERN_LITERAL:
        emit_pattern_load(compiler, scrutinee_slot, steps, step_count,
                          span);
        switch (pattern->literal_kind) {
        case FREYA_TYPE_FLOAT:
        case FREYA_TYPE_F32:
            emit_constant(compiler,
                          pattern->literal_kind == FREYA_TYPE_F32
                              ? freya_value_f32(
                                    (float)pattern->float_value)
                              : freya_value_float(pattern->float_value),
                          span);
            emit_op(compiler, FREYA_OPCODE_EQ_FLOAT, span);
            break;
        case FREYA_TYPE_U64:
            emit_constant(compiler,
                          freya_value_u64(pattern->uint_value), span);
            emit_op(compiler, FREYA_OPCODE_EQ_INT, span);
            break;
        case FREYA_TYPE_CHAR:
            emit_constant(compiler,
                          freya_value_char((uint32_t)pattern->int_value),
                          span);
            emit_op(compiler, FREYA_OPCODE_EQ_INT, span);
            break;
        case FREYA_TYPE_I32:
        case FREYA_TYPE_U32:
            emit_constant(compiler,
                          freya_value_sized_int(pattern->literal_kind,
                                                pattern->int_value),
                          span);
            emit_op(compiler, FREYA_OPCODE_EQ_INT, span);
            break;
        case FREYA_TYPE_BOOL:
            emit_constant(compiler, freya_value_bool(pattern->bool_value),
                          span);
            emit_op(compiler, FREYA_OPCODE_EQ_BOOL, span);
            break;
        case FREYA_TYPE_STRING:
            emit_constant(
                compiler,
                freya_value_string(pattern->text, pattern->text_length),
                span);
            emit_op(compiler, FREYA_OPCODE_EQ_STRING, span);
            break;
        default:
            emit_constant(compiler, freya_value_int(pattern->int_value),
                          span);
            emit_op(compiler, FREYA_OPCODE_EQ_INT, span);
            break;
        }
        jump_list_push(fail_jumps,
                       emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE,
                                 span));
        break;
    case FREYA_PATTERN_RANGE:
        if (pattern->has_lo) {
            emit_pattern_load(compiler, scrutinee_slot, steps,
                              step_count, span);
            emit_constant(compiler,
                          freya_value_sized_int(pattern->literal_kind,
                                                pattern->lo),
                          span);
            emit_op(compiler, FREYA_OPCODE_GE_INT, span);
            jump_list_push(fail_jumps,
                           emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE,
                                     span));
        }
        if (pattern->has_hi) {
            emit_pattern_load(compiler, scrutinee_slot, steps,
                              step_count, span);
            emit_constant(compiler,
                          freya_value_sized_int(pattern->literal_kind,
                                                pattern->hi),
                          span);
            emit_op(compiler,
                    pattern->inclusive ? FREYA_OPCODE_LE_INT
                                       : FREYA_OPCODE_LT_INT,
                    span);
            jump_list_push(fail_jumps,
                           emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE,
                                     span));
        }
        break;
    case FREYA_PATTERN_STRUCT:
        for (i = 0; i < pattern->fields.count; i++) {
            const FreyaPatternField *field =
                (const FreyaPatternField *)freya_vec_get(&pattern->fields,
                                                         i);
            steps[step_count].is_payload = 0;
            steps[step_count].field = field->field_index;
            compile_pattern_test(compiler, field->pattern, scrutinee_slot,
                                 steps, step_count + 1, fail_jumps, span);
        }
        break;
    case FREYA_PATTERN_TUPLE:
        for (i = 0; i < pattern->elems.count; i++) {
            steps[step_count].is_payload = 0;
            steps[step_count].field = i;
            compile_pattern_test(
                compiler,
                *(FreyaPattern *const *)freya_vec_get(&pattern->elems, i),
                scrutinee_slot, steps, step_count + 1, fail_jumps, span);
        }
        break;
    }
}

/* Stores every binding of a pattern whose tests have passed. */
static void compile_pattern_bindings(Compiler *compiler,
                                     const FreyaPattern *pattern,
                                     size_t scrutinee_slot,
                                     PatternStep *steps, size_t step_count,
                                     FreyaSpan span) {
    size_t i;
    if (step_count >= FREYA_MAX_PATTERN_DEPTH) {
        compile_error(compiler, span, "pattern is nested too deeply");
        return;
    }
    switch (pattern->kind) {
    case FREYA_PATTERN_BINDING:
    case FREYA_PATTERN_NAME: {
        size_t slot = declare_local(compiler, pattern->name);
        emit_pattern_load(compiler, scrutinee_slot, steps, step_count,
                          span);
        emit_store_local(compiler, slot, span);
        break;
    }
    case FREYA_PATTERN_AT: {
        size_t slot = declare_local(compiler, pattern->name);
        emit_pattern_load(compiler, scrutinee_slot, steps, step_count,
                          span);
        emit_store_local(compiler, slot, span);
        compile_pattern_bindings(compiler, pattern->sub, scrutinee_slot,
                                 steps, step_count, span);
        break;
    }
    case FREYA_PATTERN_VARIANT:
        if (pattern->sub != NULL) {
            steps[step_count].is_payload = 1;
            steps[step_count].field = 0;
            compile_pattern_bindings(compiler, pattern->sub,
                                     scrutinee_slot, steps,
                                     step_count + 1, span);
        }
        break;
    case FREYA_PATTERN_STRUCT:
        for (i = 0; i < pattern->fields.count; i++) {
            const FreyaPatternField *field =
                (const FreyaPatternField *)freya_vec_get(&pattern->fields,
                                                         i);
            steps[step_count].is_payload = 0;
            steps[step_count].field = field->field_index;
            compile_pattern_bindings(compiler, field->pattern,
                                     scrutinee_slot, steps,
                                     step_count + 1, span);
        }
        break;
    case FREYA_PATTERN_TUPLE:
        for (i = 0; i < pattern->elems.count; i++) {
            steps[step_count].is_payload = 0;
            steps[step_count].field = i;
            compile_pattern_bindings(
                compiler,
                *(FreyaPattern *const *)freya_vec_get(&pattern->elems, i),
                scrutinee_slot, steps, step_count + 1, span);
        }
        break;
    default:
        break;
    }
}

static void compile_match(Compiler *compiler, FreyaExpr *scrutinee,
                          FreyaVec *arms, int is_expr, FreyaSpan span) {
    size_t mark = compiler->local_count;
    size_t scrutinee_slot;
    JumpList end_jumps = {NULL, 0, 0};
    size_t i;
    scope_enter(compiler);
    compile_expr(compiler, scrutinee);
    scrutinee_slot = declare_local(compiler, NULL);
    emit_store_local(compiler, scrutinee_slot, span);
    for (i = 0; i < arms->count; i++) {
        FreyaMatchArm *arm = (FreyaMatchArm *)freya_vec_get(arms, i);
        JumpList fail_jumps = {NULL, 0, 0};
        PatternStep steps[FREYA_MAX_PATTERN_DEPTH];
        size_t arm_mark;
        size_t guard_fail = (size_t)-1;
        compile_pattern_test(compiler, arm->pattern, scrutinee_slot,
                             steps, 0, &fail_jumps, span);
        arm_mark = compiler->local_count;
        scope_enter(compiler);
        compile_pattern_bindings(compiler, arm->pattern, scrutinee_slot,
                                 steps, 0, span);
        if (arm->guard != NULL) {
            compile_expr(compiler, arm->guard);
            guard_fail =
                emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE, span);
        }
        if (is_expr) {
            compile_expr(compiler, arm->value);
        } else {
            compile_block(compiler, &arm->body);
        }
        /* Arm bindings and arm-body locals leave scope here, not
           through scope_leave; their debugger ranges end at the
           arm's last instruction, before the releases. */
        {
            size_t arm_end_ip = compiler->chunk->count;
            size_t j;
            for (j = arm_mark; j < compiler->local_count; j++) {
                close_debug_local(compiler, &compiler->locals[j],
                                  arm_end_ip);
            }
        }
        emit_releases_from(compiler, arm_mark, span);
        if (is_expr || i + 1 < arms->count) {
            jump_list_push(&end_jumps,
                           emit_jump(compiler, FREYA_OPCODE_JUMP, span));
        }
        if (guard_fail != (size_t)-1) {
            /* Guard failure releases the arm bindings, then falls
               through to the next arm. */
            patch_jump(compiler, guard_fail);
            emit_releases_from(compiler, arm_mark, span);
        }
        {
            size_t j;
            for (j = arm_mark; j < compiler->local_count; j++) {
                compiler->locals[j].active = 0;
            }
            compiler->local_count = arm_mark;
            compiler->scope_depth--;
            compiler->next_slot =
                arm_mark == 0 ? 0 : compiler->locals[arm_mark - 1].slot + 1;
        }
        jump_list_patch_all(compiler, &fail_jumps);
    }
    if (is_expr) {
        emit_op(compiler, FREYA_OPCODE_VOID, span);
    }
    jump_list_patch_all(compiler, &end_jumps);
    scope_leave(compiler, mark, span);
}

static FreyaOpcode binary_opcode(FreyaOp op, const FreyaType *left_type,
                                 const FreyaType *right_type) {
    FreyaTypeKind kind = left_type->kind;
    int is_float = freya_kind_is_float(kind);
    int is_string = kind == FREYA_TYPE_STRING;
    int is_bool = kind == FREYA_TYPE_BOOL;
    switch (op) {
    case FREYA_OP_ADD:
        return (is_string || kind == FREYA_TYPE_CHAR) &&
                       (right_type->kind == FREYA_TYPE_STRING ||
                        right_type->kind == FREYA_TYPE_CHAR)
                   ? FREYA_OPCODE_CONCAT
                         : is_float ? FREYA_OPCODE_ADD_FLOAT : FREYA_OPCODE_ADD_INT;
    case FREYA_OP_SUB:
        return is_float ? FREYA_OPCODE_SUB_FLOAT : FREYA_OPCODE_SUB_INT;
    case FREYA_OP_MUL:
        if ((left_type->kind == FREYA_TYPE_STRING &&
             right_type->kind == FREYA_TYPE_INT) ||
            (left_type->kind == FREYA_TYPE_INT &&
             right_type->kind == FREYA_TYPE_STRING)) {
            return FREYA_OPCODE_REPEAT_STRING;
        }
        return is_float ? FREYA_OPCODE_MUL_FLOAT : FREYA_OPCODE_MUL_INT;
    case FREYA_OP_DIV:
        return is_float ? FREYA_OPCODE_DIV_FLOAT : FREYA_OPCODE_DIV_INT;
    case FREYA_OP_MOD:
        return FREYA_OPCODE_MOD_INT;
    case FREYA_OP_BIT_AND:
        return FREYA_OPCODE_BIT_AND_INT;
    case FREYA_OP_BIT_OR:
        return FREYA_OPCODE_BIT_OR_INT;
    case FREYA_OP_BIT_XOR:
        return FREYA_OPCODE_BIT_XOR_INT;
    case FREYA_OP_SHL:
        return FREYA_OPCODE_SHL_INT;
    case FREYA_OP_SHR:
        return FREYA_OPCODE_SHR_INT;
    case FREYA_OP_POW:
        return is_float ? FREYA_OPCODE_POW_FLOAT : FREYA_OPCODE_POW_INT;
    case FREYA_OP_FLOOR_DIV:
        return is_float ? FREYA_OPCODE_FLOOR_DIV_FLOAT
                        : FREYA_OPCODE_FLOOR_DIV_INT;
    case FREYA_OP_IN:
    case FREYA_OP_NOT_IN:
        if (right_type->kind == FREYA_TYPE_STRING) {
            return FREYA_OPCODE_SUBSTRING;
        }
        if (right_type->kind == FREYA_TYPE_MAP ||
            right_type->kind == FREYA_TYPE_SET) {
            return FREYA_OPCODE_CONTAINS_COLLECTION;
        }
        if (right_type->kind == FREYA_TYPE_RANGE) {
            return FREYA_OPCODE_IN_RANGE;
        }
        switch (right_type->elem->kind) {
        case FREYA_TYPE_TUPLE: return FREYA_OPCODE_CONTAINS_TUPLE;
        case FREYA_TYPE_FLOAT: return FREYA_OPCODE_CONTAINS_FLOAT;
        case FREYA_TYPE_BOOL: return FREYA_OPCODE_CONTAINS_BOOL;
        case FREYA_TYPE_STRING: return FREYA_OPCODE_CONTAINS_STRING;
        case FREYA_TYPE_ENUM: return FREYA_OPCODE_CONTAINS_ENUM;
        case FREYA_TYPE_RANGE: return FREYA_OPCODE_CONTAINS_RANGE;
        default: return FREYA_OPCODE_CONTAINS_INT;
        }
    case FREYA_OP_EQ:
        return kind == FREYA_TYPE_MAP || kind == FREYA_TYPE_SET
                   ? FREYA_OPCODE_EQ_COLLECTION
                   : is_string ? FREYA_OPCODE_EQ_STRING
                         : is_float ? FREYA_OPCODE_EQ_FLOAT
                                    : is_bool ? FREYA_OPCODE_EQ_BOOL
                                    : kind == FREYA_TYPE_ENUM
                                          ? FREYA_OPCODE_EQ_ENUM
                                    : kind == FREYA_TYPE_RANGE
                                          ? FREYA_OPCODE_EQ_RANGE
                                    : kind == FREYA_TYPE_TUPLE
                                          ? FREYA_OPCODE_EQ_TUPLE
                                          : FREYA_OPCODE_EQ_INT;
    case FREYA_OP_NE:
        return kind == FREYA_TYPE_MAP || kind == FREYA_TYPE_SET
                   ? FREYA_OPCODE_EQ_COLLECTION
                   : is_string ? FREYA_OPCODE_NE_STRING
                         : is_float ? FREYA_OPCODE_NE_FLOAT
                                    : is_bool ? FREYA_OPCODE_NE_BOOL
                                    : kind == FREYA_TYPE_ENUM
                                          ? FREYA_OPCODE_NE_ENUM
                                    : kind == FREYA_TYPE_RANGE
                                          ? FREYA_OPCODE_NE_RANGE
                                    : kind == FREYA_TYPE_TUPLE
                                          ? FREYA_OPCODE_NE_TUPLE
                                          : FREYA_OPCODE_NE_INT;
    case FREYA_OP_LT:
        return is_string ? FREYA_OPCODE_LT_STRING
                         : is_float ? FREYA_OPCODE_LT_FLOAT : FREYA_OPCODE_LT_INT;
    case FREYA_OP_LE:
        return is_string ? FREYA_OPCODE_LE_STRING
                         : is_float ? FREYA_OPCODE_LE_FLOAT : FREYA_OPCODE_LE_INT;
    case FREYA_OP_GT:
        return is_string ? FREYA_OPCODE_GT_STRING
                         : is_float ? FREYA_OPCODE_GT_FLOAT : FREYA_OPCODE_GT_INT;
    case FREYA_OP_GE:
        return is_string ? FREYA_OPCODE_GE_STRING
                         : is_float ? FREYA_OPCODE_GE_FLOAT : FREYA_OPCODE_GE_INT;
    default:
        return FREYA_OPCODE_POP;
    }
}

static void compile_expr(Compiler *compiler, FreyaExpr *expr);

static int is_iter_core_method(int method) {
    return method >= FREYA_CORE_ITER_MAP && method <= FREYA_CORE_ITER_FOLD;
}

static void compile_iterable(Compiler *compiler, FreyaExpr *expr,
                             FreyaExpr *owner) {
    FreyaType *type = expr->type;
    int kind;
    size_t aux = 0;
    if (type->kind == FREYA_TYPE_ITERATOR) {
        compile_expr(compiler, expr);
        return;
    }
    if (type->kind == FREYA_TYPE_DYN) {
        /* dyn Iterator<T>: the iterator state pulls next through
           the vtable slot the checker recorded. */
        compile_expr(compiler, expr);
        emit_op(compiler, FREYA_OPCODE_MAKE_ITERATOR, expr->span);
        emit_byte(compiler, (uint8_t)FREYA_ITER_SOURCE_DYN, expr->span);
        emit_u16(compiler, owner->variant_index, expr->span);
        return;
    }
    compile_expr(compiler, expr);
    if (type->kind == FREYA_TYPE_MAP ||
        type->kind == FREYA_TYPE_SET) {
        /* Snapshot entries or elements at adapter creation;
           mutation during iteration does not affect it. */
        emit_op(compiler, FREYA_OPCODE_CALL_CORE_METHOD, expr->span);
        emit_u16(compiler,
                 type->kind == FREYA_TYPE_MAP
                     ? FREYA_CORE_MAP_ENTRIES
                     : FREYA_CORE_SET_ELEMENTS,
                 expr->span);
        emit_u16(compiler, 1, expr->span);
        emit_u16(compiler, 0xFFFFu, expr->span);
        emit_u16(compiler, 0, expr->span);
        kind = FREYA_ITER_SOURCE_ARRAY;
    } else if (type->kind == FREYA_TYPE_ARRAY) {
        kind = FREYA_ITER_SOURCE_ARRAY;
    } else if (type->kind == FREYA_TYPE_STRING) {
        kind = FREYA_ITER_SOURCE_STRING;
    } else if (type->kind == FREYA_TYPE_RANGE) {
        kind = FREYA_ITER_SOURCE_RANGE;
    } else {
        int index = find_function_index(compiler, owner->resolved_name);
        kind = FREYA_ITER_SOURCE_USER;
        aux = index >= 0 ? (size_t)index : 0;
        if (index < 0) compile_error(compiler, expr->span, "unknown iterator next method");
    }
    emit_op(compiler, FREYA_OPCODE_MAKE_ITERATOR, expr->span);
    emit_byte(compiler, (uint8_t)kind, expr->span);
    emit_u16(compiler, aux, expr->span);
}

static size_t core_aux_index(Compiler *compiler, FreyaExpr *expr) {
    FreyaType *result = expr->type;
    int index;
    if (expr->core_method == FREYA_CORE_ITER_SUM_INT ||
        expr->core_method == FREYA_CORE_ITER_SUM_FLOAT) {
        /* The element kind, so an empty sum has the right type. */
        return (size_t)result->kind;
    }
    if (expr->core_method == FREYA_CORE_ITER_ENUMERATE ||
        expr->core_method == FREYA_CORE_ITER_ZIP) {
        if (result->kind == FREYA_TYPE_ITERATOR &&
            result->elem->kind == FREYA_TYPE_STRUCT) {
            index = find_struct_index(compiler, result->elem->struct_name);
            return index >= 0 ? (size_t)index : 0;
        }
        return 0;
    }
    if (result->kind == FREYA_TYPE_ENUM) {
        index = find_enum_index(compiler, result->struct_name);
        return index >= 0 ? (size_t)index : 0;
    }
    return 0;
}

static void compile_core_method(Compiler *compiler, FreyaExpr *expr) {
    size_t i;
    size_t writeback = 0xFFFFu;
    size_t argc;
    if (is_iter_core_method(expr->core_method)) {
        compile_iterable(compiler, expr->left, expr);
        for (i = 0; i < expr->args.count; i++) {
            FreyaExpr *arg = *(FreyaExpr **)freya_vec_get(&expr->args, i);
            if (expr->core_method == FREYA_CORE_ITER_ZIP && i == 0) {
                compile_iterable(compiler, arg, arg);
            } else {
                compile_expr(compiler, arg);
            }
        }
    } else {
        compile_expr(compiler, expr->left);
        for (i = 0; i < expr->args.count; i++) {
            compile_expr(compiler,
                         *(FreyaExpr **)freya_vec_get(&expr->args, i));
        }
        if ((expr->core_method == FREYA_CORE_ARRAY_PUSH ||
             expr->core_method == FREYA_CORE_ARRAY_POP ||
             expr->core_method == FREYA_CORE_ARRAY_INSERT ||
             expr->core_method == FREYA_CORE_ARRAY_REMOVE ||
             expr->core_method == FREYA_CORE_ARRAY_SORT ||
             expr->core_method == FREYA_CORE_ARRAY_REVERSE) &&
            expr->left->kind == FREYA_EXPR_NAME) {
            size_t slot;
            if (resolve_local(compiler, expr->left->text, &slot)) {
                writeback = slot;
            }
        }
    }
    argc = expr->args.count + 1;
    emit_op(compiler, FREYA_OPCODE_CALL_CORE_METHOD, expr->span);
    emit_u16(compiler, (size_t)expr->core_method, expr->span);
    emit_u16(compiler, argc, expr->span);
    emit_u16(compiler, writeback, expr->span);
    emit_u16(compiler, core_aux_index(compiler, expr), expr->span);
}

static void compile_call(Compiler *compiler, FreyaExpr *expr) {
    const char *name = expr->left->text;
    size_t i;
    int is_value = expr->left->kind != FREYA_EXPR_NAME ||
                   (expr->left->type != NULL &&
                    expr->left->type->kind == FREYA_TYPE_FUNCTION &&
                    find_function_index(compiler, name) < 0);
    if (is_value) {
        compile_expr(compiler, expr->left);
        for (i = 0; i < expr->args.count; i++) {
            compile_expr(compiler, *(FreyaExpr **)freya_vec_get(&expr->args, i));
        }
        emit_op(compiler, FREYA_OPCODE_CALL_VALUE, expr->span);
        emit_u16(compiler, expr->args.count, expr->span);
        return;
    }
    for (i = 0; i < expr->args.count; i++) {
        compile_expr(compiler, *(FreyaExpr **)freya_vec_get(&expr->args, i));
        if (expr->pack_variadic && expr->variadic_count > 0 &&
            i + 1 == expr->args.count) {
            /* Trailing variadic elements pack into one array. */
            emit_op(compiler, FREYA_OPCODE_BUILD_ARRAY, expr->span);
            emit_u16(compiler, expr->variadic_count, expr->span);
        }
    }
    if (expr->pack_variadic && expr->variadic_count == 0) {
        emit_op(compiler, FREYA_OPCODE_BUILD_ARRAY, expr->span);
        emit_u16(compiler, 0, expr->span);
    }
    if (expr->std_id != FREYA_STD_NONE) {
        size_t enum_index = 0xFFFFu;
        if (expr->std_id == FREYA_STD_REFLECT_FROM_JSON ||
            expr->std_id == FREYA_STD_FFI_CALLBACK) {
            if (expr->std_id == FREYA_STD_FFI_CALLBACK &&
                expr->type != NULL && expr->type->elem != NULL) {
                expr->reflect_type = expr->type->elem;
            }
            enum_index = reflect_descriptor_index(compiler, expr);
        } else if (expr->std_id == FREYA_STD_ASYNC_READ_FILE ||
                   expr->std_id == FREYA_STD_ASYNC_WRITE_FILE ||
                   expr->std_id == FREYA_STD_ASYNC_HTTPS_GET ||
                   expr->std_id == FREYA_STD_ASYNC_HTTPS_GET_CA ||
                   expr->std_id == FREYA_STD_ASYNC_RECV) {
            /* The result enum is the Future element type; its
               declaration name is the monomorphized
               instantiation, not the bare "Result"/"Option". */
            if (expr->type != NULL && expr->type->elem != NULL &&
                expr->type->elem->kind == FREYA_TYPE_ENUM) {
                int found = find_enum_index(
                    compiler, expr->type->elem->struct_name);
                if (found >= 0) {
                    enum_index = (size_t)found;
                }
            }
        } else if (expr->type != NULL &&
                   expr->type->kind == FREYA_TYPE_ENUM) {
            int found = find_enum_index(compiler, expr->type->struct_name);
            if (found >= 0) {
                enum_index = (size_t)found;
            }
        }
        emit_op(compiler, FREYA_OPCODE_CALL_STD, expr->span);
        emit_byte(compiler, (uint8_t)expr->std_id, expr->span);
        emit_byte(compiler, (uint8_t)expr->args.count, expr->span);
        emit_u16(compiler, enum_index, expr->span);
        return;
    }
    {
        FreyaBuiltin builtin = FREYA_BUILTIN_PRINT;
        int is_builtin = 1;
        if (strcmp(name, "print") == 0) builtin = FREYA_BUILTIN_PRINT;
        else if (strcmp(name, "len") == 0) builtin = FREYA_BUILTIN_LEN;
        else if (strcmp(name, "int") == 0) builtin = FREYA_BUILTIN_INT;
        else if (strcmp(name, "float") == 0) builtin = FREYA_BUILTIN_FLOAT;
        else if (strcmp(name, "i32") == 0) builtin = FREYA_BUILTIN_I32;
        else if (strcmp(name, "u32") == 0) builtin = FREYA_BUILTIN_U32;
        else if (strcmp(name, "u64") == 0) builtin = FREYA_BUILTIN_U64;
        else if (strcmp(name, "f32") == 0) builtin = FREYA_BUILTIN_F32;
        else if (strcmp(name, "char") == 0) builtin = FREYA_BUILTIN_CHAR;
        else if (strcmp(name, "assert") == 0) builtin = FREYA_BUILTIN_ASSERT;
        else if (strcmp(name, "assert_eq") == 0) builtin = FREYA_BUILTIN_ASSERT_EQ;
        else if (strcmp(name, "assert_ne") == 0) builtin = FREYA_BUILTIN_ASSERT_NE;
        else if (strcmp(name, "assert_true") == 0) builtin = FREYA_BUILTIN_ASSERT_TRUE;
        else if (strcmp(name, "assert_false") == 0) builtin = FREYA_BUILTIN_ASSERT_FALSE;
        else if (strcmp(name, "abs") == 0) {
            builtin = freya_kind_is_float(expr->type->kind)
                          ? FREYA_BUILTIN_ABS_FLOAT : FREYA_BUILTIN_ABS_INT;
        } else if (strcmp(name, "min") == 0) {
            builtin = freya_kind_is_float(expr->type->kind)
                          ? FREYA_BUILTIN_MIN_FLOAT : FREYA_BUILTIN_MIN_INT;
        } else if (strcmp(name, "max") == 0) {
            builtin = freya_kind_is_float(expr->type->kind)
                          ? FREYA_BUILTIN_MAX_FLOAT : FREYA_BUILTIN_MAX_INT;
        } else if (strcmp(name, "sqrt") == 0) builtin = FREYA_BUILTIN_SQRT;
        else if (strcmp(name, "floor") == 0) builtin = FREYA_BUILTIN_FLOOR;
        else if (strcmp(name, "ceil") == 0) builtin = FREYA_BUILTIN_CEIL;
        else if (strcmp(name, "pow") == 0) builtin = FREYA_BUILTIN_POW_FLOAT;
        else is_builtin = 0;
        if (is_builtin) {
            emit_op(compiler, FREYA_OPCODE_CALL_BUILTIN, expr->span);
            emit_byte(compiler, (uint8_t)builtin, expr->span);
            emit_byte(compiler, (uint8_t)expr->args.count, expr->span);
            return;
        }
    }
    {
        int index = find_function_index(compiler, name);
        if (index < 0) {
            compile_error(compiler, expr->span, "unknown function");
            index = 0;
        }
        emit_op(compiler, FREYA_OPCODE_CALL, expr->span);
        emit_u16(compiler, (size_t)index, expr->span);
        emit_u16(compiler,
                 expr->pack_variadic
                     ? expr->args.count - expr->variadic_count + 1
                     : expr->args.count,
                 expr->span);
    }
}

/* Emits a static trait dispatch call. Operands are already on the
   stack, receiver first. */
static void emit_trait_call(Compiler *compiler, const char *resolved_name,
                            size_t argc, FreyaSpan span) {
    int index = find_function_index(compiler, resolved_name);
    if (index < 0) {
        compile_error(compiler, span, "unknown trait method");
        index = 0;
    }
    emit_op(compiler, FREYA_OPCODE_CALL_METHOD, span);
    emit_u16(compiler, (size_t)index, span);
    emit_u16(compiler, argc, span);
    emit_u16(compiler, 0xFFFFu, span);
}

static int is_user_type(const FreyaType *type) {
    return type != NULL && (type->kind == FREYA_TYPE_STRUCT ||
                            type->kind == FREYA_TYPE_ENUM);
}

static void compile_expr(Compiler *compiler, FreyaExpr *expr) {
    size_t i;
    switch (expr->kind) {
    case FREYA_EXPR_INT:
        emit_constant(compiler,
                      expr->literal_kind == FREYA_TYPE_CHAR
                          ? freya_value_char((uint32_t)expr->int_value)
                          : expr->literal_kind == FREYA_TYPE_U64
                          ? freya_value_u64(expr->uint_value)
                          : freya_value_sized_int(
                                expr->literal_kind == FREYA_TYPE_VOID
                                    ? FREYA_TYPE_INT
                                    : expr->literal_kind,
                                expr->int_value),
                      expr->span);
        break;
    case FREYA_EXPR_FLOAT:
        emit_constant(compiler,
                      expr->literal_kind == FREYA_TYPE_F32
                          ? freya_value_f32((float)expr->float_value)
                          : freya_value_float(expr->float_value),
                      expr->span);
        break;
    case FREYA_EXPR_BOOL:
        emit_op(compiler, expr->bool_value ? FREYA_OPCODE_TRUE : FREYA_OPCODE_FALSE,
                expr->span);
        break;
    case FREYA_EXPR_STRING:
        emit_constant(compiler,
                      freya_value_string(expr->text, expr->text_length),
                      expr->span);
        break;
    case FREYA_EXPR_NAME: {
        size_t slot;
        if (resolve_local(compiler, expr->text, &slot)) {
            emit_op(compiler, FREYA_OPCODE_LOAD_LOCAL, expr->span);
            emit_u16(compiler, slot, expr->span);
        } else {
            const FreyaConstDecl *decl = NULL;
            size_t k;
            for (k = 0; k < compiler->program->constants.count; k++) {
                const FreyaConstDecl *candidate =
                    (const FreyaConstDecl *)freya_vec_get(
                        &compiler->program->constants, k);
                if (strcmp(candidate->name,
                           expr->resolved_name != NULL ? expr->resolved_name
                                                       : expr->text) == 0) {
                    decl = candidate;
                    break;
                }
            }
            if (decl == NULL) {
                compile_error(compiler, expr->span, "unknown variable");
                emit_op(compiler, FREYA_OPCODE_VOID, expr->span);
            } else {
                compile_expr(compiler, decl->value);
            }
        }
        break;
    }
    case FREYA_EXPR_LAMBDA: {
        int index = find_function_index(compiler, expr->resolved_name);
        size_t k;
        for (k = 0; k < expr->captures.count; k++) {
            FreyaCapture *capture =
                (FreyaCapture *)freya_vec_get(&expr->captures, k);
            size_t slot;
            if (!resolve_local(compiler, capture->name, &slot)) {
                compile_error(compiler, expr->span, "unknown capture");
                slot = 0;
            }
            emit_op(compiler,
                    capture->mutable ? FREYA_OPCODE_LOAD_RAW_LOCAL
                                     : FREYA_OPCODE_LOAD_LOCAL,
                    expr->span);
            emit_u16(compiler, slot, expr->span);
        }
        if (index < 0) {
            compile_error(compiler, expr->span, "unknown lambda");
            index = 0;
        }
        emit_op(compiler, FREYA_OPCODE_MAKE_CLOSURE, expr->span);
        emit_u16(compiler, (size_t)index, expr->span);
        emit_u16(compiler, expr->captures.count, expr->span);
        break;
    }
    case FREYA_EXPR_FUNCTION_REF: {
        int index = find_function_index(
            compiler, expr->resolved_name != NULL ? expr->resolved_name
                                                  : expr->text);
        if (index < 0) {
            compile_error(compiler, expr->span, "unknown function");
            index = 0;
        }
        emit_op(compiler, FREYA_OPCODE_MAKE_CLOSURE, expr->span);
        emit_u16(compiler, (size_t)index, expr->span);
        emit_u16(compiler, 0, expr->span);
        break;
    }
    case FREYA_EXPR_UNARY:
        compile_expr(compiler, expr->left);
        if (expr->trait_name != NULL && is_user_type(expr->left->type)) {
            emit_trait_call(compiler, expr->resolved_name, 1, expr->span);
        } else if (expr->op == FREYA_OP_NOT) {
            emit_op(compiler, FREYA_OPCODE_NOT, expr->span);
        } else if (expr->op == FREYA_OP_BIT_NOT) {
            emit_op(compiler, FREYA_OPCODE_BIT_NOT_INT, expr->span);
        } else if (expr->op == FREYA_OP_POS) {
            /* Unary plus is the identity on numbers. */
        } else {
            emit_op(compiler,
                    freya_kind_is_float(expr->left->type->kind)
                        ? FREYA_OPCODE_NEG_FLOAT
                        : FREYA_OPCODE_NEG_INT,
                    expr->span);
        }
        break;
    case FREYA_EXPR_BINARY:
        if (expr->op == FREYA_OP_AND) {
            size_t end;
            compile_expr(compiler, expr->left);
            end = emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE_KEEP, expr->span);
            emit_op(compiler, FREYA_OPCODE_POP, expr->span);
            compile_expr(compiler, expr->right);
            patch_jump(compiler, end);
            break;
        }
        if (expr->op == FREYA_OP_OR) {
            size_t end;
            compile_expr(compiler, expr->left);
            end = emit_jump(compiler, FREYA_OPCODE_JUMP_IF_TRUE_KEEP, expr->span);
            emit_op(compiler, FREYA_OPCODE_POP, expr->span);
            compile_expr(compiler, expr->right);
            patch_jump(compiler, end);
            break;
        }
        compile_expr(compiler, expr->left);
        if (expr->left->type->kind == FREYA_TYPE_CHAR &&
            ((expr->op == FREYA_OP_ADD &&
              expr->right->type->kind == FREYA_TYPE_STRING) ||
             ((expr->op == FREYA_OP_IN ||
               expr->op == FREYA_OP_NOT_IN) &&
              expr->right->type->kind == FREYA_TYPE_STRING))) {
            emit_op(compiler, FREYA_OPCODE_TO_STRING_CHAR, expr->span);
        }
        compile_expr(compiler, expr->right);
        if (expr->right->type->kind == FREYA_TYPE_CHAR &&
            expr->op == FREYA_OP_ADD &&
            expr->left->type->kind == FREYA_TYPE_STRING) {
            emit_op(compiler, FREYA_OPCODE_TO_STRING_CHAR, expr->span);
        }
        if (expr->trait_name != NULL && is_user_type(expr->left->type)) {
            emit_trait_call(compiler, expr->resolved_name, 2, expr->span);
            if (expr->op == FREYA_OP_NE) {
                emit_op(compiler, FREYA_OPCODE_NOT, expr->span);
            } else if (expr->op == FREYA_OP_LT ||
                       expr->op == FREYA_OP_LE ||
                       expr->op == FREYA_OP_GT ||
                       expr->op == FREYA_OP_GE) {
                /* Ord.cmp returns negative, zero, or positive. */
                emit_constant(compiler, freya_value_int(0), expr->span);
                emit_op(compiler,
                        expr->op == FREYA_OP_LT ? FREYA_OPCODE_LT_INT
                        : expr->op == FREYA_OP_LE ? FREYA_OPCODE_LE_INT
                        : expr->op == FREYA_OP_GT ? FREYA_OPCODE_GT_INT
                                                  : FREYA_OPCODE_GE_INT,
                        expr->span);
            }
            break;
        }
        emit_op(compiler,
                binary_opcode(expr->op, expr->left->type,
                              expr->right->type),
                expr->span);
        if (expr->op == FREYA_OP_NOT_IN ||
            (expr->op == FREYA_OP_NE &&
             (expr->left->type->kind == FREYA_TYPE_MAP ||
              expr->left->type->kind == FREYA_TYPE_SET))) {
            emit_op(compiler, FREYA_OPCODE_NOT, expr->span);
        }
        break;
    case FREYA_EXPR_CALL:
        compile_call(compiler, expr);
        break;
    case FREYA_EXPR_INDEX:
        compile_expr(compiler, expr->left);
        compile_expr(compiler, expr->right);
        emit_op(compiler, FREYA_OPCODE_INDEX_LOAD, expr->span);
        break;
    case FREYA_EXPR_FIELD: {
        const FreyaStructDecl *decl = NULL;
        int index = expr->left->type->kind == FREYA_TYPE_TUPLE
                        ? -1
                        : find_struct_index(compiler,
                                            expr->left->type->struct_name);
        if (index >= 0) {
            decl = compiler->compiled->structs[index];
        }
        compile_expr(compiler, expr->left);
        emit_op(compiler, FREYA_OPCODE_FIELD_LOAD, expr->span);
        emit_u16(compiler,
                 expr->text == NULL
                     ? expr->variant_index
                     : decl != NULL ? field_index(decl, expr->text) : 0,
                 expr->span);
        break;
    }
    case FREYA_EXPR_TUPLE:
        for (i = 0; i < expr->args.count; i++) {
            compile_expr(compiler,
                         *(FreyaExpr **)freya_vec_get(&expr->args, i));
        }
        emit_op(compiler, FREYA_OPCODE_BUILD_TUPLE, expr->span);
        emit_u16(compiler, expr->args.count, expr->span);
        break;
    case FREYA_EXPR_ARRAY_LITERAL:
        for (i = 0; i < expr->args.count; i++) {
            compile_expr(compiler,
                         *(FreyaExpr **)freya_vec_get(&expr->args, i));
        }
        emit_op(compiler, FREYA_OPCODE_BUILD_ARRAY, expr->span);
        emit_u16(compiler, expr->args.count, expr->span);
        break;
    case FREYA_EXPR_COLLECTION_LITERAL: {
        int is_map = strcmp(expr->text, "Map") == 0;
        for (i = 0; i < expr->args.count; i++) {
            compile_expr(compiler,
                         *(FreyaExpr **)freya_vec_get(&expr->args, i));
        }
        emit_op(compiler, FREYA_OPCODE_BUILD_COLLECTION, expr->span);
        emit_byte(compiler, (uint8_t)is_map, expr->span);
        emit_u16(compiler,
                 is_map ? expr->args.count / 2 : expr->args.count,
                 expr->span);
        break;
    }
    case FREYA_EXPR_STRUCT_LITERAL: {
        int index = find_struct_index(compiler, expr->text);
        const FreyaStructDecl *decl =
            index >= 0 ? compiler->compiled->structs[index] : NULL;
        size_t emitted = expr->fields.count;
        /* Field values evaluate in source order; the instruction
           carries the destination field index for each. A
           constructor literal additionally emits the zero value
           of every omitted field. */
        for (i = 0; i < expr->fields.count; i++) {
            FreyaFieldInit *init =
                (FreyaFieldInit *)freya_vec_get(&expr->fields, i);
            compile_expr(compiler, init->value);
        }
        if (expr->is_constructor_literal && decl != NULL) {
            size_t f;
            for (f = 0; f < decl->fields.count; f++) {
                const FreyaStructField *field =
                    (const FreyaStructField *)freya_vec_get(
                        &decl->fields, f);
                int provided = 0;
                for (i = 0; i < expr->fields.count; i++) {
                    FreyaFieldInit *init =
                        (FreyaFieldInit *)freya_vec_get(&expr->fields,
                                                        i);
                    if (strcmp(init->name, field->name) == 0) {
                        provided = 1;
                    }
                }
                if (!provided) {
                    emit_zero_value(compiler, field->type, expr->span,
                                    0);
                    emitted++;
                }
            }
        }
        emit_op(compiler, FREYA_OPCODE_BUILD_STRUCT, expr->span);
        emit_u16(compiler, index >= 0 ? (size_t)index : 0, expr->span);
        emit_u16(compiler, emitted, expr->span);
        for (i = 0; i < expr->fields.count; i++) {
            FreyaFieldInit *init =
                (FreyaFieldInit *)freya_vec_get(&expr->fields, i);
            emit_u16(compiler,
                     decl != NULL ? field_index(decl, init->name) : 0,
                     expr->span);
        }
        if (expr->is_constructor_literal && decl != NULL) {
            size_t f;
            for (f = 0; f < decl->fields.count; f++) {
                const FreyaStructField *field =
                    (const FreyaStructField *)freya_vec_get(
                        &decl->fields, f);
                int provided = 0;
                for (i = 0; i < expr->fields.count; i++) {
                    FreyaFieldInit *init =
                        (FreyaFieldInit *)freya_vec_get(&expr->fields,
                                                        i);
                    if (strcmp(init->name, field->name) == 0) {
                        provided = 1;
                    }
                }
                if (!provided) {
                    emit_u16(compiler, f, expr->span);
                }
            }
        }
        break;
    }
    case FREYA_EXPR_TERNARY: {
        size_t else_jump;
        size_t end_jump;
        compile_expr(compiler, expr->left);
        else_jump =
            emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE, expr->span);
        compile_expr(compiler,
                     *(FreyaExpr **)freya_vec_get(&expr->args, 0));
        end_jump = emit_jump(compiler, FREYA_OPCODE_JUMP, expr->span);
        patch_jump(compiler, else_jump);
        compile_expr(compiler,
                     *(FreyaExpr **)freya_vec_get(&expr->args, 1));
        patch_jump(compiler, end_jump);
        break;
    }
    case FREYA_EXPR_RANGE:
        compile_expr(compiler, expr->left);
        compile_expr(compiler, expr->right);
        emit_op(compiler, FREYA_OPCODE_BUILD_RANGE, expr->span);
        emit_byte(compiler, expr->inclusive ? 1 : 0, expr->span);
        break;
    case FREYA_EXPR_SLICE:
        compile_expr(compiler, expr->left);
        if (expr->has_start) {
            compile_expr(compiler,
                         *(FreyaExpr **)freya_vec_get(&expr->args, 0));
        } else {
            emit_constant(compiler, freya_value_int(-1), expr->span);
        }
        if (expr->has_end) {
            compile_expr(compiler, expr->right);
        } else {
            emit_constant(compiler, freya_value_int(-1), expr->span);
        }
        emit_op(compiler,
                expr->left->type->kind == FREYA_TYPE_STRING
                    ? FREYA_OPCODE_SLICE_STRING
                    : FREYA_OPCODE_SLICE_ARRAY,
                expr->span);
        emit_byte(compiler,
                  (uint8_t)((expr->has_start ? 1 : 0) |
                            (expr->has_end ? 2 : 0)),
                  expr->span);
        break;
    case FREYA_EXPR_ENUM_VARIANT: {
        int index = find_enum_index(compiler, expr->resolved_name);
        if (expr->args.count > 0) {
            compile_expr(compiler,
                         *(FreyaExpr **)freya_vec_get(&expr->args, 0));
        } else {
            emit_op(compiler, FREYA_OPCODE_VOID, expr->span);
        }
        emit_op(compiler, FREYA_OPCODE_BUILD_ENUM, expr->span);
        emit_u16(compiler, index >= 0 ? (size_t)index : 0, expr->span);
        emit_u16(compiler, expr->variant_index, expr->span);
        break;
    }
    case FREYA_EXPR_MATCH:
        compile_match(compiler, expr->left, &expr->arms, 1, expr->span);
        break;
    case FREYA_EXPR_INTERPOLATE: {
        /* Literal chunks and formatted values concatenate left to
           right; each interpolated expression evaluates once, in
           source order. */
        FreyaInterpPart *first =
            (FreyaInterpPart *)freya_vec_get(&expr->interp_parts, 0);
        emit_constant(compiler,
                      freya_value_string(first->text, first->length),
                      expr->span);
        for (i = 0; i < expr->args.count; i++) {
            FreyaExpr *inner =
                *(FreyaExpr **)freya_vec_get(&expr->args, i);
            FreyaInterpPart *part = (FreyaInterpPart *)freya_vec_get(
                &expr->interp_parts, i + 1);
            compile_expr(compiler, inner);
            {
                FreyaInterpPart *spec = (FreyaInterpPart *)freya_vec_get(
                    &expr->interp_parts, i);
                if (spec->format_width >= 0 ||
                    spec->format_precision >= 0) {
                    emit_op(compiler, FREYA_OPCODE_FORMAT_VALUE,
                            expr->span);
                    emit_u16(compiler,
                             spec->format_width < 0
                                 ? 0
                                 : (size_t)spec->format_width,
                             expr->span);
                    emit_u16(compiler,
                             spec->format_precision < 0
                                 ? 0
                                 : (size_t)spec->format_precision + 1,
                             expr->span);
                } else if (freya_kind_is_integer(inner->type->kind)) {
                    emit_op(compiler, FREYA_OPCODE_TO_STRING_INT,
                            expr->span);
                } else if (freya_kind_is_float(inner->type->kind)) {
                    emit_op(compiler, FREYA_OPCODE_TO_STRING_FLOAT,
                            expr->span);
                } else if (inner->type->kind == FREYA_TYPE_BOOL) {
                    emit_op(compiler, FREYA_OPCODE_TO_STRING_BOOL,
                            expr->span);
                } else if (inner->type->kind == FREYA_TYPE_CHAR) {
                    emit_op(compiler, FREYA_OPCODE_TO_STRING_CHAR,
                            expr->span);
                }
            }
            emit_op(compiler, FREYA_OPCODE_CONCAT, expr->span);
            if (part->length > 0) {
                emit_constant(
                    compiler,
                    freya_value_string(part->text, part->length),
                    expr->span);
                emit_op(compiler, FREYA_OPCODE_CONCAT, expr->span);
            }
        }
        break;
    }
    case FREYA_EXPR_AWAIT:
        compile_expr(compiler, expr->left);
        emit_op(compiler, FREYA_OPCODE_AWAIT, expr->span);
        break;
    case FREYA_EXPR_UNSAFE:
        /* The boundary is a checker concept; no bytecode. */
        compile_expr(compiler, expr->left);
        break;
    case FREYA_EXPR_MACRO_CALL:
        /* Expansion runs before checking; reaching the compiler
           means a pipeline skipped it. Emit void rather than
           crash; the checker already diagnosed it. */
        emit_op(compiler, FREYA_OPCODE_VOID, expr->span);
        break;
    case FREYA_EXPR_TRY: {
        /* Evaluate the operand once into a hidden local. Some/Ok
           yields the payload; None/Err constructs the enclosing
           function's return value and returns immediately. RETURN
           releases locals and any operand-stack temporaries below
           the result, so ? is safe mid-expression. */
        size_t mark = compiler->local_count;
        size_t slot;
        size_t fail_jump;
        size_t end_jump;
        int index = expr->try_return == NULL
                        ? -1
                        : find_enum_index(compiler,
                                          expr->try_return->struct_name);
        scope_enter(compiler);
        compile_expr(compiler, expr->left);
        slot = declare_local(compiler, NULL);
        emit_store_local(compiler, slot, expr->span);
        emit_load_local(compiler, slot, expr->span);
        emit_op(compiler, FREYA_OPCODE_ENUM_TAG, expr->span);
        emit_constant(compiler, freya_value_int(0), expr->span);
        emit_op(compiler, FREYA_OPCODE_EQ_INT, expr->span);
        fail_jump = emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE,
                              expr->span);
        emit_load_local(compiler, slot, expr->span);
        emit_op(compiler, FREYA_OPCODE_ENUM_PAYLOAD, expr->span);
        end_jump = emit_jump(compiler, FREYA_OPCODE_JUMP, expr->span);
        patch_jump(compiler, fail_jump);
        if (expr->try_is_result) {
            emit_load_local(compiler, slot, expr->span);
            emit_op(compiler, FREYA_OPCODE_ENUM_PAYLOAD, expr->span);
        } else {
            emit_op(compiler, FREYA_OPCODE_VOID, expr->span);
        }
        if (index < 0) {
            compile_error(compiler, expr->span,
                          "unknown Option/Result instantiation for ?");
            index = 0;
        }
        emit_op(compiler, FREYA_OPCODE_BUILD_ENUM, expr->span);
        emit_u16(compiler, (size_t)index, expr->span);
        emit_u16(compiler, expr->variant_index, expr->span);
        emit_releases_from(compiler,
                           compiler->current_is_method ? 1 : 0,
                           expr->span);
        emit_op(compiler, FREYA_OPCODE_RETURN, expr->span);
        patch_jump(compiler, end_jump);
        scope_leave(compiler, mark, expr->span);
        break;
    }
    case FREYA_EXPR_DYN_COERCE: {
        size_t k;
        emit_constant(compiler,
                      freya_value_string(expr->trait_name,
                                         strlen(expr->trait_name)),
                      expr->span);
        if (expr->dyn_mode != FREYA_DYN_UPCAST) {
            char concrete[512];
            if (expr->dyn_mode == FREYA_DYN_ITERATOR) {
                char elem[256];
                freya_type_mangled_name(
                    *(FreyaType **)freya_vec_get(
                        &expr->type->type_args, 0),
                    elem, sizeof elem);
                snprintf(concrete, sizeof concrete, "Iterator<%s>",
                         elem);
            } else {
                freya_type_mangled_name(expr->left->type, concrete,
                                        sizeof concrete);
            }
            emit_constant(compiler,
                          freya_value_string(concrete,
                                             strlen(concrete)),
                          expr->span);
        }
        if (expr->dyn_mode == FREYA_DYN_ITERATOR &&
            expr->left->type->kind != FREYA_TYPE_ITERATOR) {
            compile_iterable(compiler, expr->left, expr->left);
        } else {
            compile_expr(compiler, expr->left);
        }
        emit_op(compiler, FREYA_OPCODE_MAKE_DYN, expr->span);
        emit_byte(compiler, (uint8_t)expr->dyn_mode, expr->span);
        emit_u16(compiler, expr->dyn_vtable.count, expr->span);
        for (k = 0; k < expr->dyn_vtable.count; k++) {
            FreyaDynVtableEntry *entry =
                (FreyaDynVtableEntry *)freya_vec_get(&expr->dyn_vtable,
                                                     k);
            size_t value = 0;
            if (expr->dyn_mode == FREYA_DYN_UPCAST) {
                value = entry->slot >= 0 ? (size_t)entry->slot : 0;
            } else if (expr->dyn_mode == FREYA_DYN_ITERATOR) {
                char buffer[512];
                FreyaType option_type;
                memset(&option_type, 0, sizeof option_type);
                option_type.kind = FREYA_TYPE_ENUM;
                option_type.struct_name = "Option";
                freya_vec_init(&option_type.type_args,
                               sizeof(FreyaType *));
                freya_vec_init(&option_type.params,
                               sizeof(FreyaType *));
                FREYA_VEC_PUSH(compiler->arena, &option_type.type_args,
                               FreyaType *,
                               *(FreyaType **)freya_vec_get(
                                   &expr->type->type_args, 0));
                freya_type_mangled_name(&option_type, buffer,
                                        sizeof buffer);
                {
                    int found = find_enum_index(compiler, buffer);
                    value = found >= 0 ? (size_t)found : 0;
                    if (found < 0) {
                        compile_error(compiler, expr->span,
                                      "unknown Option instantiation");
                    }
                }
            } else {
                int found = find_function_index(compiler, entry->name);
                value = found >= 0 ? (size_t)found : 0;
                if (found < 0) {
                    compile_error(compiler, expr->span,
                                  "unknown trait method for dyn "
                                  "vtable");
                }
            }
            emit_u16(compiler, value, expr->span);
        }
        break;
    }
    case FREYA_EXPR_METHOD_CALL: {
        int index;
        if (expr->left->type != NULL &&
            expr->left->type->kind == FREYA_TYPE_DYN &&
            expr->core_method < 0) {
            compile_expr(compiler, expr->left);
            for (i = 0; i < expr->args.count; i++) {
                compile_expr(compiler,
                             *(FreyaExpr **)freya_vec_get(&expr->args,
                                                          i));
            }
            emit_op(compiler, FREYA_OPCODE_CALL_DYN, expr->span);
            emit_u16(compiler, expr->variant_index, expr->span);
            emit_u16(compiler, expr->args.count, expr->span);
            emit_byte(compiler, expr->inclusive ? 1 : 0, expr->span);
            break;
        }
        if (expr->trait_name != NULL && !is_user_type(expr->left->type) &&
            expr->core_method < 0) {
            /* Builtin trait method on a primitive receiver, or an
               abstract receiver instantiated with a primitive type:
               emit the builtin operator. */
            if (strcmp(expr->text, "cmp") == 0) {
                size_t mark = compiler->local_count;
                size_t left_slot;
                size_t right_slot;
                size_t not_less;
                size_t not_greater;
                size_t end1;
                size_t end2;
                scope_enter(compiler);
                compile_expr(compiler, expr->left);
                left_slot = declare_local(compiler, NULL);
                emit_store_local(compiler, left_slot, expr->span);
                compile_expr(compiler,
                             *(FreyaExpr **)freya_vec_get(&expr->args,
                                                          0));
                right_slot = declare_local(compiler, NULL);
                emit_store_local(compiler, right_slot, expr->span);
                emit_load_local(compiler, left_slot, expr->span);
                emit_load_local(compiler, right_slot, expr->span);
                emit_op(compiler,
                        binary_opcode(FREYA_OP_LT, expr->left->type,
                                      expr->left->type),
                        expr->span);
                not_less = emit_jump(compiler,
                                     FREYA_OPCODE_JUMP_IF_FALSE,
                                     expr->span);
                emit_constant(compiler, freya_value_int(-1), expr->span);
                end1 = emit_jump(compiler, FREYA_OPCODE_JUMP, expr->span);
                patch_jump(compiler, not_less);
                emit_load_local(compiler, left_slot, expr->span);
                emit_load_local(compiler, right_slot, expr->span);
                emit_op(compiler,
                        binary_opcode(FREYA_OP_GT, expr->left->type,
                                      expr->left->type),
                        expr->span);
                not_greater = emit_jump(compiler,
                                        FREYA_OPCODE_JUMP_IF_FALSE,
                                        expr->span);
                emit_constant(compiler, freya_value_int(1), expr->span);
                end2 = emit_jump(compiler, FREYA_OPCODE_JUMP, expr->span);
                patch_jump(compiler, not_greater);
                emit_constant(compiler, freya_value_int(0), expr->span);
                patch_jump(compiler, end1);
                patch_jump(compiler, end2);
                scope_leave(compiler, mark, expr->span);
                break;
            }
            compile_expr(compiler, expr->left);
            if (expr->args.count > 0) {
                compile_expr(compiler,
                             *(FreyaExpr **)freya_vec_get(&expr->args,
                                                          0));
            }
            if (strcmp(expr->text, "neg") == 0) {
                emit_op(compiler,
                        freya_kind_is_float(expr->left->type->kind)
                            ? FREYA_OPCODE_NEG_FLOAT
                            : FREYA_OPCODE_NEG_INT,
                        expr->span);
            } else {
                FreyaOp op = strcmp(expr->text, "add") == 0 ? FREYA_OP_ADD
                             : strcmp(expr->text, "sub") == 0
                                 ? FREYA_OP_SUB
                             : strcmp(expr->text, "mul") == 0
                                 ? FREYA_OP_MUL
                             : strcmp(expr->text, "div") == 0
                                 ? FREYA_OP_DIV
                             : strcmp(expr->text, "mod") == 0
                                 ? FREYA_OP_MOD
                                 : FREYA_OP_EQ;
                emit_op(compiler,
                        binary_opcode(op, expr->left->type,
                                      expr->left->type),
                        expr->span);
            }
            break;
        }
        if (expr->core_method >= 0) {
            compile_core_method(compiler, expr);
            break;
        }
        if (expr->is_field_call) {
            int struct_index = find_struct_index(
                compiler, expr->left->type->struct_name);
            size_t field = 0;
            compile_expr(compiler, expr->left);
            if (struct_index >= 0) {
                const FreyaStructDecl *decl =
                    (const FreyaStructDecl *)freya_vec_get(
                        &compiler->program->structs, (size_t)struct_index);
                field = field_index(decl, expr->text);
            }
            emit_op(compiler, FREYA_OPCODE_FIELD_LOAD, expr->span);
            emit_u16(compiler, field, expr->span);
            for (i = 0; i < expr->args.count; i++) {
                compile_expr(compiler,
                             *(FreyaExpr **)freya_vec_get(&expr->args, i));
            }
            emit_op(compiler, FREYA_OPCODE_CALL_VALUE, expr->span);
            emit_u16(compiler, expr->args.count, expr->span);
            break;
        }
        index = find_function_index(compiler, expr->resolved_name);
        size_t writeback = 0xFFFFu;
        compile_expr(compiler, expr->left);
        for (i = 0; i < expr->args.count; i++) {
            compile_expr(compiler,
                         *(FreyaExpr **)freya_vec_get(&expr->args, i));
        }
        if (expr->pack_variadic) {
            emit_op(compiler, FREYA_OPCODE_BUILD_ARRAY, expr->span);
            emit_u16(compiler, expr->variadic_count, expr->span);
        }
        if (expr->left->kind == FREYA_EXPR_NAME) {
            size_t slot;
            if (resolve_local(compiler, expr->left->text, &slot)) {
                writeback = slot;
            }
        }
        if (index < 0) {
            compile_error(compiler, expr->span, "unknown method");
            index = 0;
        }
        emit_op(compiler, FREYA_OPCODE_CALL_METHOD, expr->span);
        emit_u16(compiler, (size_t)index, expr->span);
        emit_u16(compiler,
                 expr->pack_variadic
                     ? expr->args.count - expr->variadic_count + 2
                     : expr->args.count + 1,
                 expr->span);
        emit_u16(compiler, writeback, expr->span);
        break;
    }
    }
}

/* One step of an assignment path from a root local. */
typedef struct {
    int is_index;
    size_t field;     /* field steps only */
    FreyaExpr *index; /* index steps only */
} PathStep;

static size_t collect_path(Compiler *compiler, FreyaStmt *stmt,
                           PathStep *steps, size_t *root_slot_out) {
    FreyaExpr *target = stmt->target;
    size_t step_count = 0;
    size_t i;
    while (target->kind == FREYA_EXPR_FIELD ||
           target->kind == FREYA_EXPR_INDEX) {
        PathStep step;
        if (step_count == 64) {
            compile_error(compiler, stmt->span,
                          "assignment path is too deep to compile");
            break;
        }
        step.is_index = target->kind == FREYA_EXPR_INDEX;
        step.field = 0;
        step.index = step.is_index ? target->right : NULL;
        if (!step.is_index) {
            if (target->text == NULL) {
                step.field = target->variant_index;
            } else {
                int index = find_struct_index(
                    compiler, target->left->type->struct_name);
                if (index >= 0) {
                    step.field = field_index(
                        compiler->compiled->structs[index], target->text);
                }
            }
        }
        steps[step_count++] = step;
        target = target->left;
    }
    for (i = 0; i < step_count / 2; i++) {
        PathStep swap = steps[i];
        steps[i] = steps[step_count - 1 - i];
        steps[step_count - 1 - i] = swap;
    }
    if (!resolve_local(compiler, target->text, root_slot_out)) {
        compile_error(compiler, target->span, "unknown variable");
        *root_slot_out = 0;
    }
    return step_count;
}

static void emit_store_path(Compiler *compiler, FreyaStmt *stmt,
                            PathStep *steps, size_t step_count,
                            size_t root_slot) {
    size_t i;
    emit_op(compiler, FREYA_OPCODE_STORE_PATH, stmt->span);
    emit_u16(compiler, root_slot, stmt->span);
    emit_u16(compiler, step_count, stmt->span);
    for (i = 0; i < step_count; i++) {
        emit_byte(compiler, steps[i].is_index ? 1 : 0, stmt->span);
        emit_u16(compiler, steps[i].field, stmt->span);
    }
}

static void compile_assign(Compiler *compiler, FreyaStmt *stmt) {
    PathStep steps[64];
    size_t root_slot;
    size_t step_count = collect_path(compiler, stmt, steps, &root_slot);
    size_t i;
    if (!stmt->is_compound) {
        /* Evaluation order: the value first, then index
           expressions left to right. */
        compile_expr(compiler, stmt->expr);
        if (step_count == 0) {
            emit_store_local(compiler, root_slot, stmt->span);
            return;
        }
        for (i = 0; i < step_count; i++) {
            if (steps[i].is_index) {
                compile_expr(compiler, steps[i].index);
            }
        }
        emit_store_path(compiler, stmt, steps, step_count, root_slot);
        return;
    }
    /* Compound assignment evaluates each index expression exactly
       once, left to right, into hidden locals; then the right side;
       then the current target value is loaded through the saved
       path, combined, and stored back through the same path. */
    {
        size_t mark = compiler->local_count;
        size_t index_slots[64];
        size_t rhs_slot;
        scope_enter(compiler);
        for (i = 0; i < step_count; i++) {
            index_slots[i] = 0;
            if (steps[i].is_index) {
                compile_expr(compiler, steps[i].index);
                index_slots[i] = declare_local(compiler, NULL);
                emit_store_local(compiler, index_slots[i], stmt->span);
            }
        }
        compile_expr(compiler, stmt->expr);
        rhs_slot = declare_local(compiler, NULL);
        emit_store_local(compiler, rhs_slot, stmt->span);
        /* Load the current target value through the saved path. */
        emit_load_local(compiler, root_slot, stmt->span);
        for (i = 0; i < step_count; i++) {
            if (steps[i].is_index) {
                emit_load_local(compiler, index_slots[i], stmt->span);
                emit_op(compiler, FREYA_OPCODE_INDEX_LOAD, stmt->span);
            } else {
                emit_op(compiler, FREYA_OPCODE_FIELD_LOAD, stmt->span);
                emit_u16(compiler, steps[i].field, stmt->span);
            }
        }
        emit_load_local(compiler, rhs_slot, stmt->span);
        if (stmt->op == FREYA_OP_ADD &&
            stmt->target->type->kind == FREYA_TYPE_STRING &&
            stmt->expr->type->kind == FREYA_TYPE_CHAR) {
            emit_op(compiler, FREYA_OPCODE_TO_STRING_CHAR, stmt->span);
        }
        if (stmt->trait_name != NULL &&
            is_user_type(stmt->target->type)) {
            emit_trait_call(compiler, stmt->resolved_name, 2,
                            stmt->span);
        } else {
            emit_op(compiler,
                    binary_opcode(stmt->op, stmt->target->type,
                                  stmt->expr->type),
                    stmt->span);
        }
        if (step_count == 0) {
            emit_store_local(compiler, root_slot, stmt->span);
        } else {
            for (i = 0; i < step_count; i++) {
                if (steps[i].is_index) {
                    emit_load_local(compiler, index_slots[i], stmt->span);
                }
            }
            emit_store_path(compiler, stmt, steps, step_count, root_slot);
        }
        scope_leave(compiler, mark, stmt->span);
    }
}

static Loop *push_loop(Compiler *compiler, size_t locals_mark,
                       size_t break_locals_mark) {
    Loop *loop;
    if (compiler->loop_count == compiler->loop_capacity) {
        compiler->loop_capacity =
            compiler->loop_capacity == 0 ? 8 : compiler->loop_capacity * 2;
        compiler->loops = (Loop *)freya_xrealloc(
            compiler->loops, compiler->loop_capacity * sizeof *compiler->loops);
    }
    loop = &compiler->loops[compiler->loop_count++];
    memset(loop, 0, sizeof *loop);
    loop->continue_target = (size_t)-1;
    loop->locals_mark = locals_mark;
    loop->break_locals_mark = break_locals_mark;
    return loop;
}

static void record_jump(size_t **jumps, size_t *count, size_t *capacity,
                        size_t offset) {
    if (*count == *capacity) {
        *capacity = *capacity == 0 ? 8 : *capacity * 2;
        *jumps = (size_t *)freya_xrealloc(*jumps, *capacity * sizeof **jumps);
    }
    (*jumps)[(*count)++] = offset;
}

static void pop_loop(Compiler *compiler) {
    Loop *loop = &compiler->loops[--compiler->loop_count];
    size_t i;
    for (i = 0; i < loop->break_count; i++) {
        patch_jump(compiler, loop->break_jumps[i]);
    }
    free(loop->break_jumps);
    free(loop->continue_jumps);
}

static void compile_stmt(Compiler *compiler, FreyaStmt *stmt) {
    size_t i;
    switch (stmt->kind) {
    case FREYA_STMT_LET:
    case FREYA_STMT_VAR: {
        size_t slot;
        if (stmt->bindings.count > 0) {
            size_t hidden;
            size_t b;
            compile_expr(compiler, stmt->expr);
            hidden = declare_local(compiler, NULL);
            emit_store_local(compiler, hidden, stmt->span);
            for (b = 0; b < stmt->bindings.count; b++) {
                FreyaBinding *binding =
                    (FreyaBinding *)freya_vec_get(&stmt->bindings, b);
                size_t binding_slot;
                if (binding->name == NULL) {
                    continue;
                }
                emit_load_local(compiler, hidden, stmt->span);
                emit_op(compiler, FREYA_OPCODE_FIELD_LOAD, stmt->span);
                emit_u16(compiler, b, stmt->span);
                if (stmt->kind == FREYA_STMT_VAR && binding->is_captured) {
                    emit_op(compiler, FREYA_OPCODE_MAKE_CELL, stmt->span);
                }
                binding_slot = declare_local(compiler, binding->name);
                emit_store_local(compiler, binding_slot, stmt->span);
            }
            break;
        }
        if (stmt->kind == FREYA_STMT_VAR &&
            stmt->expr->kind == FREYA_EXPR_LAMBDA) {
            slot = declare_local(compiler, stmt->name);
            emit_op(compiler, FREYA_OPCODE_VOID, stmt->span);
            emit_op(compiler, FREYA_OPCODE_MAKE_CELL, stmt->span);
            emit_store_local(compiler, slot, stmt->span);
            compile_expr(compiler, stmt->expr);
            emit_store_local(compiler, slot, stmt->span);
        } else {
            compile_expr(compiler, stmt->expr);
            if (stmt->kind == FREYA_STMT_VAR && stmt->is_captured) {
                emit_op(compiler, FREYA_OPCODE_MAKE_CELL, stmt->span);
            }
            slot = declare_local(compiler, stmt->name);
            emit_store_local(compiler, slot, stmt->span);
        }
        break;
    }
    case FREYA_STMT_ASSIGN:
        compile_assign(compiler, stmt);
        break;
    case FREYA_STMT_EXPR:
        compile_expr(compiler, stmt->expr);
        emit_op(compiler, FREYA_OPCODE_POP, stmt->span);
        break;
    case FREYA_STMT_IF: {
        size_t *end_jumps = NULL;
        size_t end_count = 0;
        size_t end_capacity = 0;
        for (i = 0; i < stmt->branches.count; i++) {
            FreyaBranch *branch =
                (FreyaBranch *)freya_vec_get(&stmt->branches, i);
            size_t next_jump = (size_t)-1;
            size_t mark;
            if (branch->condition != NULL) {
                compile_expr(compiler, branch->condition);
                next_jump = emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE,
                                      stmt->span);
            }
            mark = compiler->local_count;
            scope_enter(compiler);
            compile_block(compiler, &branch->body);
            scope_leave(compiler, mark, stmt->span);
            if (i + 1 < stmt->branches.count) {
                record_jump(&end_jumps, &end_count, &end_capacity,
                            emit_jump(compiler, FREYA_OPCODE_JUMP, stmt->span));
            }
            if (next_jump != (size_t)-1) {
                patch_jump(compiler, next_jump);
            }
        }
        for (i = 0; i < end_count; i++) {
            patch_jump(compiler, end_jumps[i]);
        }
        free(end_jumps);
        break;
    }
    case FREYA_STMT_WHILE: {
        size_t loop_start = compiler->chunk->count;
        size_t exit_jump;
        size_t mark = compiler->local_count;
        Loop *loop;
        compile_expr(compiler, stmt->expr);
        exit_jump = emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE, stmt->span);
        loop = push_loop(compiler, mark, mark);
        loop->continue_target = loop_start;
        scope_enter(compiler);
        compile_block(compiler, &stmt->body);
        scope_leave(compiler, mark, stmt->span);
        patch_jump_to(compiler,
                      emit_jump(compiler, FREYA_OPCODE_JUMP, stmt->span),
                      loop_start);
        patch_jump(compiler, exit_jump);
        pop_loop(compiler);
        break;
    }
    case FREYA_STMT_FOR: {
        size_t mark = compiler->local_count;
        size_t iterable_slot;
        size_t var_slot;
        size_t loop_start;
        size_t exit_jump = (size_t)-1;
        size_t exit_jump2 = (size_t)-1;
        Loop *loop;
        scope_enter(compiler);
        if (stmt->iterable_kind == FREYA_ITERABLE_USER &&
            stmt->expr->kind == FREYA_EXPR_NAME &&
            resolve_local(compiler, stmt->expr->text, &iterable_slot)) {
            /* A named iterator advances in place through var self
               write-back; the loop does not own the variable. */
        } else if (stmt->iterable_kind == FREYA_ITERABLE_RANGE &&
                   stmt->expr->kind == FREYA_EXPR_RANGE) {
            /* Range literal: bounds compile directly to scalar
               locals below, keeping the loop JIT-eligible. */
            iterable_slot = (size_t)-1;
        } else if (stmt->iterable_kind == FREYA_ITERABLE_ADAPTER ||
                   stmt->iterable_kind == FREYA_ITERABLE_DYN) {
            if (stmt->iterable_kind == FREYA_ITERABLE_DYN) {
                stmt->expr->variant_index = stmt->dyn_slot;
                compile_iterable(compiler, stmt->expr, stmt->expr);
            } else {
                compile_expr(compiler, stmt->expr);
            }
            iterable_slot = declare_local(compiler, NULL);
            emit_store_local(compiler, iterable_slot, stmt->span);
        } else if (stmt->iterable_kind == FREYA_ITERABLE_ARRAY &&
                   (stmt->expr->type->kind == FREYA_TYPE_MAP ||
                    stmt->expr->type->kind == FREYA_TYPE_SET)) {
            /* Snapshot entries or elements at loop start. */
            compile_expr(compiler, stmt->expr);
            emit_op(compiler, FREYA_OPCODE_CALL_CORE_METHOD,
                    stmt->span);
            emit_u16(compiler,
                     stmt->expr->type->kind == FREYA_TYPE_MAP
                         ? FREYA_CORE_MAP_ENTRIES
                         : FREYA_CORE_SET_ELEMENTS,
                     stmt->span);
            emit_u16(compiler, 1, stmt->span);
            emit_u16(compiler, 0xFFFFu, stmt->span);
            emit_u16(compiler, 0, stmt->span);
            iterable_slot = declare_local(compiler, NULL);
            emit_store_local(compiler, iterable_slot, stmt->span);
        } else if (stmt->iterable_kind == FREYA_ITERABLE_STRING) {
            /* Codepoint iteration through the iterator state, so a
               string loop is O(n), not an index scan per element. */
            compile_iterable(compiler, stmt->expr, stmt->expr);
            iterable_slot = declare_local(compiler, NULL);
            emit_store_local(compiler, iterable_slot, stmt->span);
        } else {
            compile_expr(compiler, stmt->expr);
            iterable_slot = declare_local(compiler, NULL);
            emit_store_local(compiler, iterable_slot, stmt->span);
        }
        if (stmt->iterable_kind == FREYA_ITERABLE_ARRAY) {
            /* Snapshot the length once; elements are read live, so
               assigning an element during iteration is visible to
               later iterations. The iterable value itself is held
               by the hidden local for the whole loop. */
            size_t index_slot;
            size_t length_slot;
            emit_constant(compiler, freya_value_int(0), stmt->span);
            index_slot = declare_local(compiler, NULL);
            emit_store_local(compiler, index_slot, stmt->span);
            emit_load_local(compiler, iterable_slot, stmt->span);
            emit_op(compiler, FREYA_OPCODE_CALL_BUILTIN, stmt->span);
            emit_byte(compiler, (uint8_t)FREYA_BUILTIN_LEN, stmt->span);
            emit_byte(compiler, 1, stmt->span);
            length_slot = declare_local(compiler, NULL);
            emit_store_local(compiler, length_slot, stmt->span);
            var_slot = declare_local(compiler, stmt->name);
            loop_start = compiler->chunk->count;
            emit_load_local(compiler, index_slot, stmt->span);
            emit_load_local(compiler, length_slot, stmt->span);
            emit_op(compiler, FREYA_OPCODE_LT_INT, stmt->span);
            exit_jump =
                emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE, stmt->span);
            emit_load_local(compiler, iterable_slot, stmt->span);
            emit_load_local(compiler, index_slot, stmt->span);
            emit_op(compiler, FREYA_OPCODE_INDEX_LOAD, stmt->span);
            emit_store_local(compiler, var_slot, stmt->span);
            loop = push_loop(compiler, compiler->local_count, mark);
            {
                size_t body_mark = compiler->local_count;
                scope_enter(compiler);
                compile_block(compiler, &stmt->body);
                scope_leave(compiler, body_mark, stmt->span);
            }
            loop = &compiler->loops[compiler->loop_count - 1];
            for (i = 0; i < loop->continue_count; i++) {
                patch_jump(compiler, loop->continue_jumps[i]);
            }
            loop->continue_count = 0;
            emit_op(compiler, FREYA_OPCODE_INC_LOCAL, stmt->span);
            emit_u16(compiler, index_slot, stmt->span);
            patch_jump_to(compiler,
                          emit_jump(compiler, FREYA_OPCODE_JUMP, stmt->span),
                          loop_start);
        } else if (stmt->iterable_kind == FREYA_ITERABLE_RANGE) {
            size_t current_slot;
            size_t end_slot;
            size_t inclusive_slot;
            size_t body_jump;
            if (iterable_slot == (size_t)-1) {
                compile_expr(compiler, stmt->expr->left);
                current_slot = declare_local(compiler, NULL);
                emit_store_local(compiler, current_slot, stmt->span);
                compile_expr(compiler, stmt->expr->right);
                end_slot = declare_local(compiler, NULL);
                emit_store_local(compiler, end_slot, stmt->span);
                emit_op(compiler,
                        stmt->expr->inclusive ? FREYA_OPCODE_TRUE
                                              : FREYA_OPCODE_FALSE,
                        stmt->span);
                inclusive_slot = declare_local(compiler, NULL);
                emit_store_local(compiler, inclusive_slot, stmt->span);
            } else {
                emit_load_local(compiler, iterable_slot, stmt->span);
                emit_op(compiler, FREYA_OPCODE_RANGE_START, stmt->span);
                current_slot = declare_local(compiler, NULL);
                emit_store_local(compiler, current_slot, stmt->span);
                emit_load_local(compiler, iterable_slot, stmt->span);
                emit_op(compiler, FREYA_OPCODE_RANGE_END, stmt->span);
                end_slot = declare_local(compiler, NULL);
                emit_store_local(compiler, end_slot, stmt->span);
                emit_load_local(compiler, iterable_slot, stmt->span);
                emit_op(compiler, FREYA_OPCODE_RANGE_INCLUSIVE,
                        stmt->span);
                inclusive_slot = declare_local(compiler, NULL);
                emit_store_local(compiler, inclusive_slot, stmt->span);
            }
            var_slot = declare_local(compiler, stmt->name);
            loop_start = compiler->chunk->count;
            if (iterable_slot == (size_t)-1 && !stmt->expr->inclusive) {
                /* Half-open range literal: plain scalar loop, the
                   JIT-eligible shape. */
                emit_load_local(compiler, current_slot, stmt->span);
                emit_load_local(compiler, end_slot, stmt->span);
                emit_op(compiler, FREYA_OPCODE_LT_INT, stmt->span);
                exit_jump = emit_jump(compiler,
                                      FREYA_OPCODE_JUMP_IF_FALSE,
                                      stmt->span);
                emit_load_local(compiler, current_slot, stmt->span);
                emit_store_local(compiler, var_slot, stmt->span);
                loop = push_loop(compiler, compiler->local_count, mark);
                {
                    size_t body_mark = compiler->local_count;
                    scope_enter(compiler);
                    compile_block(compiler, &stmt->body);
                    scope_leave(compiler, body_mark, stmt->span);
                }
                loop = &compiler->loops[compiler->loop_count - 1];
                for (i = 0; i < loop->continue_count; i++) {
                    patch_jump(compiler, loop->continue_jumps[i]);
                }
                loop->continue_count = 0;
                emit_op(compiler, FREYA_OPCODE_INC_LOCAL, stmt->span);
                emit_u16(compiler, current_slot, stmt->span);
                patch_jump_to(compiler,
                              emit_jump(compiler, FREYA_OPCODE_JUMP,
                                        stmt->span),
                              loop_start);
                patch_jump(compiler, exit_jump);
                exit_jump = (size_t)-1;
                pop_loop(compiler);
                scope_leave(compiler, mark, stmt->span);
                break;
            }
            emit_load_local(compiler, current_slot, stmt->span);
            emit_load_local(compiler, end_slot, stmt->span);
            emit_op(compiler, FREYA_OPCODE_LT_INT, stmt->span);
            body_jump = emit_jump(compiler, FREYA_OPCODE_JUMP_IF_TRUE_KEEP,
                                  stmt->span);
            emit_op(compiler, FREYA_OPCODE_POP, stmt->span);
            emit_load_local(compiler, inclusive_slot, stmt->span);
            exit_jump =
                emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE, stmt->span);
            emit_load_local(compiler, current_slot, stmt->span);
            emit_load_local(compiler, end_slot, stmt->span);
            emit_op(compiler, FREYA_OPCODE_EQ_INT, stmt->span);
            exit_jump2 =
                emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE, stmt->span);
            {
                size_t enter_jump =
                    emit_jump(compiler, FREYA_OPCODE_JUMP, stmt->span);
                patch_jump(compiler, body_jump);
                emit_op(compiler, FREYA_OPCODE_POP, stmt->span);
                patch_jump(compiler, enter_jump);
            }
            emit_load_local(compiler, current_slot, stmt->span);
            emit_store_local(compiler, var_slot, stmt->span);
            loop = push_loop(compiler, compiler->local_count, mark);
            {
                size_t body_mark = compiler->local_count;
                scope_enter(compiler);
                compile_block(compiler, &stmt->body);
                scope_leave(compiler, body_mark, stmt->span);
            }
            loop = &compiler->loops[compiler->loop_count - 1];
            for (i = 0; i < loop->continue_count; i++) {
                patch_jump(compiler, loop->continue_jumps[i]);
            }
            loop->continue_count = 0;
            /* An inclusive range ending at INT64_MAX stops instead
               of overflowing the counter. */
            emit_load_local(compiler, current_slot, stmt->span);
            emit_load_local(compiler, end_slot, stmt->span);
            emit_op(compiler, FREYA_OPCODE_EQ_INT, stmt->span);
            {
                size_t done_jump = emit_jump(
                    compiler, FREYA_OPCODE_JUMP_IF_FALSE, stmt->span);
                size_t break_jump;
                /* current == end: only reachable for inclusive. */
                emit_load_local(compiler, inclusive_slot, stmt->span);
                break_jump = emit_jump(compiler,
                                       FREYA_OPCODE_JUMP_IF_TRUE_KEEP,
                                       stmt->span);
                emit_op(compiler, FREYA_OPCODE_POP, stmt->span);
                patch_jump(compiler, done_jump);
                emit_op(compiler, FREYA_OPCODE_INC_LOCAL, stmt->span);
                emit_u16(compiler, current_slot, stmt->span);
                patch_jump_to(
                    compiler,
                    emit_jump(compiler, FREYA_OPCODE_JUMP, stmt->span),
                    loop_start);
                patch_jump(compiler, break_jump);
                emit_op(compiler, FREYA_OPCODE_POP, stmt->span);
            }
        } else if (stmt->iterable_kind == FREYA_ITERABLE_ADAPTER ||
                   stmt->iterable_kind == FREYA_ITERABLE_DYN ||
                   stmt->iterable_kind == FREYA_ITERABLE_STRING) {
            size_t option_slot;
            int option_index = find_enum_index(
                compiler, stmt->declared != NULL ? "Option" : "Option");
            /* The concrete Option<elem> instantiation is requested by
               the adapter expression type; find it by mangled name. */
            {
                char buffer[512];
                FreyaType option_type;
                memset(&option_type, 0, sizeof option_type);
                option_type.kind = FREYA_TYPE_ENUM;
                option_type.struct_name = "Option";
                freya_vec_init(&option_type.type_args, sizeof(FreyaType *));
                freya_vec_init(&option_type.params, sizeof(FreyaType *));
                FREYA_VEC_PUSH(compiler->arena, &option_type.type_args,
                               FreyaType *, stmt->declared);
                freya_type_mangled_name(&option_type, buffer, sizeof buffer);
                option_index = find_enum_index(compiler, buffer);
            }
            emit_op(compiler, FREYA_OPCODE_VOID, stmt->span);
            option_slot = declare_local(compiler, NULL);
            emit_store_local(compiler, option_slot, stmt->span);
            var_slot = declare_local(compiler, stmt->name);
            loop_start = compiler->chunk->count;
            emit_load_local(compiler, iterable_slot, stmt->span);
            emit_op(compiler, FREYA_OPCODE_ITER_NEXT, stmt->span);
            emit_u16(compiler,
                     option_index >= 0 ? (size_t)option_index : 0,
                     stmt->span);
            emit_store_local(compiler, option_slot, stmt->span);
            emit_load_local(compiler, option_slot, stmt->span);
            emit_op(compiler, FREYA_OPCODE_ENUM_TAG, stmt->span);
            emit_constant(compiler, freya_value_int(1), stmt->span);
            emit_op(compiler, FREYA_OPCODE_EQ_INT, stmt->span);
            exit_jump = emit_jump(compiler, FREYA_OPCODE_JUMP_IF_TRUE_KEEP,
                                  stmt->span);
            emit_op(compiler, FREYA_OPCODE_POP, stmt->span);
            emit_load_local(compiler, option_slot, stmt->span);
            emit_op(compiler, FREYA_OPCODE_ENUM_PAYLOAD, stmt->span);
            emit_store_local(compiler, var_slot, stmt->span);
            loop = push_loop(compiler, compiler->local_count, mark);
            {
                size_t body_mark = compiler->local_count;
                scope_enter(compiler);
                compile_block(compiler, &stmt->body);
                scope_leave(compiler, body_mark, stmt->span);
            }
            loop = &compiler->loops[compiler->loop_count - 1];
            for (i = 0; i < loop->continue_count; i++) {
                patch_jump(compiler, loop->continue_jumps[i]);
            }
            loop->continue_count = 0;
            patch_jump_to(compiler,
                          emit_jump(compiler, FREYA_OPCODE_JUMP, stmt->span),
                          loop_start);
            patch_jump(compiler, exit_jump);
            emit_op(compiler, FREYA_OPCODE_POP, stmt->span);
            exit_jump = (size_t)-1;
        } else {
            /* User-defined iterator: call next each iteration; None
               ends the loop, Some binds the payload. */
            size_t option_slot;
            int function_index =
                find_function_index(compiler, stmt->resolved_name);
            int option_index = find_enum_index(compiler, "Option");
            size_t none_variant = 1;
            if (option_index >= 0) {
                const FreyaEnumDecl *option =
                    compiler->compiled->enums[option_index];
                size_t v;
                for (v = 0; v < option->variants.count; v++) {
                    const FreyaEnumVariant *variant =
                        (const FreyaEnumVariant *)freya_vec_get(
                            &option->variants, v);
                    if (strcmp(variant->name, "None") == 0) {
                        none_variant = v;
                    }
                }
            }
            if (function_index < 0) {
                compile_error(compiler, stmt->span,
                              "unknown iterator next method");
                function_index = 0;
            }
            emit_op(compiler, FREYA_OPCODE_VOID, stmt->span);
            option_slot = declare_local(compiler, NULL);
            emit_store_local(compiler, option_slot, stmt->span);
            var_slot = declare_local(compiler, stmt->name);
            loop_start = compiler->chunk->count;
            emit_load_local(compiler, iterable_slot, stmt->span);
            emit_op(compiler, FREYA_OPCODE_CALL_METHOD, stmt->span);
            emit_u16(compiler, (size_t)function_index, stmt->span);
            emit_u16(compiler, 1, stmt->span);
            emit_u16(compiler, iterable_slot, stmt->span);
            emit_store_local(compiler, option_slot, stmt->span);
            emit_load_local(compiler, option_slot, stmt->span);
            emit_op(compiler, FREYA_OPCODE_ENUM_TAG, stmt->span);
            emit_constant(compiler,
                          freya_value_int((int64_t)none_variant),
                          stmt->span);
            emit_op(compiler, FREYA_OPCODE_EQ_INT, stmt->span);
            exit_jump =
                emit_jump(compiler, FREYA_OPCODE_JUMP_IF_TRUE_KEEP,
                          stmt->span);
            emit_op(compiler, FREYA_OPCODE_POP, stmt->span);
            emit_load_local(compiler, option_slot, stmt->span);
            emit_op(compiler, FREYA_OPCODE_ENUM_PAYLOAD, stmt->span);
            emit_store_local(compiler, var_slot, stmt->span);
            loop = push_loop(compiler, compiler->local_count, mark);
            {
                size_t body_mark = compiler->local_count;
                scope_enter(compiler);
                compile_block(compiler, &stmt->body);
                scope_leave(compiler, body_mark, stmt->span);
            }
            loop = &compiler->loops[compiler->loop_count - 1];
            for (i = 0; i < loop->continue_count; i++) {
                patch_jump(compiler, loop->continue_jumps[i]);
            }
            loop->continue_count = 0;
            patch_jump_to(compiler,
                          emit_jump(compiler, FREYA_OPCODE_JUMP, stmt->span),
                          loop_start);
            patch_jump(compiler, exit_jump);
            emit_op(compiler, FREYA_OPCODE_POP, stmt->span);
            exit_jump = (size_t)-1;
        }
        if (exit_jump != (size_t)-1) {
            patch_jump(compiler, exit_jump);
        }
        if (exit_jump2 != (size_t)-1) {
            patch_jump(compiler, exit_jump2);
        }
        pop_loop(compiler);
        scope_leave(compiler, mark, stmt->span);
        break;
    }
    case FREYA_STMT_MATCH:
        compile_match(compiler, stmt->expr, &stmt->arms, 0, stmt->span);
        break;
    case FREYA_STMT_BREAK: {
        Loop *loop = &compiler->loops[compiler->loop_count - 1];
        emit_releases_from(compiler, loop->break_locals_mark, stmt->span);
        record_jump(&loop->break_jumps, &loop->break_count,
                    &loop->break_capacity,
                    emit_jump(compiler, FREYA_OPCODE_JUMP, stmt->span));
        break;
    }
    case FREYA_STMT_CONTINUE: {
        Loop *loop = &compiler->loops[compiler->loop_count - 1];
        size_t offset;
        emit_releases_from(compiler, loop->locals_mark, stmt->span);
        offset = emit_jump(compiler, FREYA_OPCODE_JUMP, stmt->span);
        if (loop->continue_target != (size_t)-1) {
            patch_jump_to(compiler, offset, loop->continue_target);
        } else {
            record_jump(&loop->continue_jumps, &loop->continue_count,
                        &loop->continue_capacity, offset);
        }
        break;
    }
    case FREYA_STMT_YIELD:
        compile_expr(compiler, stmt->expr);
        emit_op(compiler, FREYA_OPCODE_YIELD, stmt->span);
        break;
    case FREYA_STMT_MACRO_CALL:
        /* See FREYA_EXPR_MACRO_CALL: diagnosed by the checker. */
        break;
    case FREYA_STMT_RETURN:
        if (stmt->expr != NULL) {
            compile_expr(compiler, stmt->expr);
        } else {
            emit_op(compiler, FREYA_OPCODE_VOID, stmt->span);
        }
        /* A method keeps self (slot 0) alive for write-back; the
           VM releases it after copying it to the receiver. */
        emit_releases_from(compiler,
                           compiler->current_is_method ? 1 : 0,
                           stmt->span);
        emit_op(compiler, FREYA_OPCODE_RETURN, stmt->span);
        break;
    }
}

static void compile_block(Compiler *compiler, const FreyaVec *body) {
    size_t i;
    for (i = 0; i < body->count; i++) {
        compile_stmt(compiler, *(FreyaStmt **)freya_vec_get(body, i));
    }
}

static void compile_function(Compiler *compiler,
                             const FreyaFunction *function,
                             FreyaCompiledFunction *out) {
    size_t i;
    memset(out, 0, sizeof *out);
    out->name = function->name;
    out->file = function->file;
    out->arity = function->params.count;
    out->capture_count = function->captures.count;
    out->return_kind =
        function->is_async &&
                function->return_type->kind == FREYA_TYPE_FUTURE
            ? function->return_type->elem->kind
            : function->return_type->kind;
    out->is_generator = function->is_generator;
    out->is_async = function->is_async;
    out->is_extern = function->is_extern;
    out->is_host = function->is_host;
    out->decl = function;
    out->param_kinds = (FreyaTypeKind *)freya_xrealloc(
        NULL, (out->arity == 0 ? 1 : out->arity) * sizeof *out->param_kinds);
    for (i = 0; i < function->params.count; i++) {
        const FreyaParam *param =
            (const FreyaParam *)freya_vec_get(&function->params, i);
        out->param_kinds[i] = param->is_variadic ? FREYA_TYPE_ARRAY
                                                 : param->type->kind;
    }
    compiler->chunk = &out->chunk;
    compiler->local_count = 0;
    compiler->next_slot = 0;
    compiler->max_locals = 0;
    compiler->debug_locals = NULL;
    compiler->debug_local_count = 0;
    compiler->debug_local_capacity = 0;
    compiler->scope_depth = 0;
    compiler->loop_count = 0;
    compiler->current_is_method = function->is_method;
    for (i = 0; i < function->params.count; i++) {
        const FreyaParam *param =
            (const FreyaParam *)freya_vec_get(&function->params, i);
        declare_local(compiler, param->name);
    }
    for (i = 0; i < function->captures.count; i++) {
        const FreyaCapture *capture =
            (const FreyaCapture *)freya_vec_get(&function->captures, i);
        declare_local(compiler, capture->name);
    }
    for (i = 0; i < function->params.count; i++) {
        const FreyaParam *param =
            (const FreyaParam *)freya_vec_get(&function->params, i);
        if (param->is_var && param->is_captured) {
            emit_load_local(compiler, i, function->span);
            emit_op(compiler, FREYA_OPCODE_MAKE_CELL, function->span);
            /* Raw store: slot does not hold a cell yet. */
            emit_op(compiler, FREYA_OPCODE_RELEASE_LOCAL, function->span);
            emit_u16(compiler, i, function->span);
            emit_store_local(compiler, i, function->span);
        }
    }
    compile_block(compiler, &function->body);
    /* Falling off the end returns void; the checker proves non-void
       functions return on every path, so this is reachable only for
       void functions. */
    emit_op(compiler, FREYA_OPCODE_VOID, function->span);
    emit_releases_from(compiler, compiler->current_is_method ? 1 : 0,
                       function->span);
    emit_op(compiler, FREYA_OPCODE_RETURN, function->span);
    out->max_locals = compiler->max_locals;
    /* Parameters, captures, and function-body locals are still in
       scope here; close their debugger ranges at the end of the
       chunk and hand the table to the compiled function. */
    for (i = 0; i < compiler->local_count; i++) {
        close_debug_local(compiler, &compiler->locals[i],
                          compiler->chunk->count);
    }
    for (i = 0; i < compiler->debug_local_count; i++) {
        if (compiler->debug_locals[i].end_ip == (size_t)-1) {
            compiler->debug_locals[i].end_ip = compiler->chunk->count;
        }
    }
    out->debug_locals = compiler->debug_locals;
    out->debug_local_count = compiler->debug_local_count;
    compiler->debug_locals = NULL;
    compiler->debug_local_count = 0;
    compiler->debug_local_capacity = 0;
}


/* Controlled reflection registry snapshot. Taken before
   monomorphization clears trait/impl declarations; generic
   instantiations are appended after monomorphization from the
   cloned struct/enum declarations. All strings and arrays are
   arena-owned and outlive the compiled program. */
typedef struct {
    FreyaReflectType *types;
    size_t count;
    size_t capacity;
} ReflectRegistry;

static const char *reflect_strdup(FreyaArena *arena, const char *text) {
    return freya_arena_strdup(arena, text == NULL ? "" : text);
}

static const char *reflect_type_name(FreyaArena *arena,
                                     const FreyaType *type) {
    char buffer[512];
    if (type == NULL) return reflect_strdup(arena, "void");
    freya_type_name(type, buffer, sizeof buffer);
    return reflect_strdup(arena, buffer);
}

static FreyaReflectType *reflect_add_type(FreyaArena *arena,
                                          ReflectRegistry *registry,
                                          const char *name,
                                          const char *kind, int is_pub) {
    FreyaReflectType *type;
    if (registry->count == registry->capacity) {
        size_t capacity = registry->capacity == 0 ? 16
                                                  : registry->capacity * 2;
        FreyaReflectType *grown = (FreyaReflectType *)freya_arena_alloc(
            arena, capacity * sizeof *grown);
        if (registry->types != NULL) {
            memcpy(grown, registry->types,
                   registry->count * sizeof *grown);
        }
        registry->types = grown;
        registry->capacity = capacity;
    }
    type = &registry->types[registry->count++];
    memset(type, 0, sizeof *type);
    type->name = reflect_strdup(arena, name);
    type->kind = kind;
    type->is_pub = is_pub;
    return type;
}

static const char **reflect_string_array(FreyaArena *arena, size_t count) {
    const char **items;
    if (count == 0) return NULL;
    items = (const char **)freya_arena_alloc(arena,
                                             count * sizeof *items);
    memset(items, 0, count * sizeof *items);
    return items;
}

static void reflect_type_params(FreyaArena *arena, FreyaReflectType *type,
                                const FreyaVec *params) {
    size_t i;
    type->type_param_count = params->count;
    type->type_params = reflect_string_array(arena, params->count);
    for (i = 0; i < params->count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(params, i);
        type->type_params[i] = reflect_strdup(arena, param->name);
    }
}

static FreyaReflectMethod reflect_method(FreyaArena *arena,
                                         const FreyaFunction *function,
                                         const char *declaring_trait,
                                         int is_pub) {
    FreyaReflectMethod method;
    char signature[1024];
    size_t used;
    size_t i;
    size_t first = 0;
    memset(&method, 0, sizeof method);
    method.name = reflect_strdup(arena, function->name);
    method.declaring_trait =
        declaring_trait == NULL ? NULL
                                : reflect_strdup(arena, declaring_trait);
    method.is_pub = is_pub;
    method.is_static = function->is_static;
    method.is_property = function->is_property;
    method.is_property_setter = function->is_property_setter;
    method.is_constructor = function->is_constructor;
    method.has_default = function->has_body;
    if (function->params.count > 0) {
        const FreyaParam *param =
            (const FreyaParam *)freya_vec_get(&function->params, 0);
        if (param->name != NULL && strcmp(param->name, "self") == 0) {
            first = 1;
            method.var_self = param->is_var;
        }
    }
    method.param_count = function->params.count - first;
    method.param_type_names =
        reflect_string_array(arena, method.param_count);
    for (i = first; i < function->params.count; i++) {
        const FreyaParam *param =
            (const FreyaParam *)freya_vec_get(&function->params, i);
        method.param_type_names[i - first] =
            reflect_type_name(arena, param->type);
    }
    method.return_type_name =
        reflect_type_name(arena, function->return_type);
    snprintf(signature, sizeof signature, "%s%s(",
             method.var_self ? "var self " : "", function->name);
    for (i = first; i < function->params.count; i++) {
        const FreyaParam *param =
            (const FreyaParam *)freya_vec_get(&function->params, i);
        char inner[256];
        freya_type_name(param->type, inner, sizeof inner);
        used = strlen(signature);
        if (used + 1 < sizeof signature) {
            snprintf(signature + used, sizeof signature - used,
                     "%s%s: %s%s", i == first ? "" : ", ", param->name,
                     inner, param->is_variadic ? "..." : "");
        }
    }
    used = strlen(signature);
    if (used + 1 < sizeof signature) {
        snprintf(signature + used, sizeof signature - used, ") -> %s",
                 method.return_type_name);
    }
    method.signature = reflect_strdup(arena, signature);
    return method;
}

static void reflect_push_method(FreyaArena *arena, FreyaReflectType *type,
                                FreyaReflectMethod method) {
    FreyaReflectMethod *grown = (FreyaReflectMethod *)freya_arena_alloc(
        arena, (type->method_count + 1) * sizeof *grown);
    if (type->methods != NULL) {
        memcpy(grown, type->methods,
               type->method_count * sizeof *grown);
    }
    grown[type->method_count++] = method;
    type->methods = grown;
}

static void reflect_push_string(FreyaArena *arena, const char ***items,
                                size_t *count, const char *text) {
    const char **grown = reflect_string_array(arena, *count + 1);
    size_t i;
    for (i = 0; i < *count; i++) grown[i] = (*items)[i];
    grown[*count] = reflect_strdup(arena, text);
    *items = grown;
    (*count)++;
}

static const char *reflect_bound_name(FreyaArena *arena,
                                      const FreyaBound *bound) {
    char buffer[512];
    size_t used;
    size_t i;
    snprintf(buffer, sizeof buffer, "%s", bound->trait_name);
    if (bound->type_args.count > 0) {
        used = strlen(buffer);
        snprintf(buffer + used, sizeof buffer - used, "<");
        for (i = 0; i < bound->type_args.count; i++) {
            char inner[128];
            freya_type_name(
                *(FreyaType *const *)freya_vec_get(&bound->type_args, i),
                inner, sizeof inner);
            used = strlen(buffer);
            if (used + 1 < sizeof buffer) {
                snprintf(buffer + used, sizeof buffer - used, "%s%s",
                         i == 0 ? "" : ", ", inner);
            }
        }
        used = strlen(buffer);
        if (used + 1 < sizeof buffer) {
            snprintf(buffer + used, sizeof buffer - used, ">");
        }
    }
    return reflect_strdup(arena, buffer);
}

static const char *reflect_impl_trait_name(FreyaArena *arena,
                                           const FreyaImplDecl *impl) {
    char buffer[512];
    size_t used;
    size_t i;
    snprintf(buffer, sizeof buffer, "%s", impl->trait_name);
    if (impl->trait_args.count > 0) {
        used = strlen(buffer);
        snprintf(buffer + used, sizeof buffer - used, "<");
        for (i = 0; i < impl->trait_args.count; i++) {
            char inner[128];
            freya_type_name(
                *(FreyaType *const *)freya_vec_get(&impl->trait_args, i),
                inner, sizeof inner);
            used = strlen(buffer);
            if (used + 1 < sizeof buffer) {
                snprintf(buffer + used, sizeof buffer - used, "%s%s",
                         i == 0 ? "" : ", ", inner);
            }
        }
        used = strlen(buffer);
        if (used + 1 < sizeof buffer) {
            snprintf(buffer + used, sizeof buffer - used, ">");
        }
    }
    return reflect_strdup(arena, buffer);
}

static FreyaReflectType *reflect_find(ReflectRegistry *registry,
                                      const char *name) {
    size_t i;
    for (i = 0; i < registry->count; i++) {
        if (strcmp(registry->types[i].name, name) == 0) {
            return &registry->types[i];
        }
    }
    return NULL;
}

static void reflect_snapshot(FreyaArena *arena, FreyaProgram *program,
                             ReflectRegistry *registry) {
    size_t i;
    size_t j;
    size_t k;
    memset(registry, 0, sizeof *registry);
    for (i = 0; i < program->structs.count; i++) {
        const FreyaStructDecl *decl =
            (const FreyaStructDecl *)freya_vec_get(&program->structs, i);
        FreyaReflectType *type = reflect_add_type(
            arena, registry, decl->name,
            decl->is_class ? "class" : "struct", decl->is_pub);
        reflect_type_params(arena, type, &decl->type_params);
        type->field_count = decl->fields.count;
        if (type->field_count > 0) {
            type->fields = (FreyaReflectField *)freya_arena_alloc(
                arena, type->field_count * sizeof *type->fields);
            for (j = 0; j < decl->fields.count; j++) {
                const FreyaStructField *field =
                    (const FreyaStructField *)freya_vec_get(
                        &decl->fields, j);
                type->fields[j].name = reflect_strdup(arena, field->name);
                type->fields[j].type_name =
                    reflect_type_name(arena, field->type);
                type->fields[j].is_pub = field->is_pub;
            }
        }
    }
    for (i = 0; i < program->enums.count; i++) {
        const FreyaEnumDecl *decl =
            (const FreyaEnumDecl *)freya_vec_get(&program->enums, i);
        FreyaReflectType *type =
            reflect_add_type(arena, registry, decl->name, "enum",
                             decl->is_pub);
        reflect_type_params(arena, type, &decl->type_params);
        type->variant_count = decl->variants.count;
        if (type->variant_count > 0) {
            type->variants = (FreyaReflectVariant *)freya_arena_alloc(
                arena, type->variant_count * sizeof *type->variants);
            for (j = 0; j < decl->variants.count; j++) {
                const FreyaEnumVariant *variant =
                    (const FreyaEnumVariant *)freya_vec_get(
                        &decl->variants, j);
                type->variants[j].name =
                    reflect_strdup(arena, variant->name);
                type->variants[j].payload_type_name =
                    variant->payload == NULL
                        ? NULL
                        : reflect_type_name(arena, variant->payload);
            }
        }
    }
    for (i = 0; i < program->traits.count; i++) {
        const FreyaTraitDecl *decl =
            (const FreyaTraitDecl *)freya_vec_get(&program->traits, i);
        FreyaReflectType *type =
            reflect_add_type(arena, registry, decl->name, "trait",
                             decl->is_pub);
        reflect_type_params(arena, type, &decl->type_params);
        for (j = 0; j < decl->supertraits.count; j++) {
            const FreyaBound *bound =
                (const FreyaBound *)freya_vec_get(&decl->supertraits, j);
            reflect_push_string(arena, &type->supertraits,
                                &type->supertrait_count,
                                reflect_bound_name(arena, bound));
        }
        for (j = 0; j < decl->methods.count; j++) {
            const FreyaFunction *method =
                (const FreyaFunction *)freya_vec_get(&decl->methods, j);
            reflect_push_method(arena, type,
                                reflect_method(arena, method, decl->name,
                                               1));
        }
    }
    /* Methods and implemented traits from impl blocks, in impl
       declaration order. Default trait methods an impl does not
       override are included with the trait as declaring trait. */
    for (i = 0; i < program->impls.count; i++) {
        const FreyaImplDecl *impl =
            (const FreyaImplDecl *)freya_vec_get(&program->impls, i);
        const char *receiver = impl->receiver == NULL
                                   ? NULL
                                   : impl->receiver->struct_name;
        FreyaReflectType *type;
        if (receiver == NULL) continue;
        type = reflect_find(registry, receiver);
        if (type == NULL) continue;
        if (impl->trait_name != NULL) {
            reflect_push_string(arena, &type->implemented_traits,
                                &type->implemented_trait_count,
                                reflect_impl_trait_name(arena, impl));
        }
        for (j = 0; j < impl->methods.count; j++) {
            const FreyaFunction *method =
                (const FreyaFunction *)freya_vec_get(&impl->methods, j);
            int is_pub = method->is_class_member ? method->is_pub : 1;
            reflect_push_method(
                arena, type,
                reflect_method(arena, method, impl->trait_name, is_pub));
        }
        if (impl->trait_name != NULL) {
            const FreyaTraitDecl *trait = NULL;
            for (j = 0; j < program->traits.count; j++) {
                const FreyaTraitDecl *candidate =
                    (const FreyaTraitDecl *)freya_vec_get(
                        &program->traits, j);
                if (strcmp(candidate->name, impl->trait_name) == 0) {
                    trait = candidate;
                    break;
                }
            }
            if (trait != NULL) {
                for (j = 0; j < trait->methods.count; j++) {
                    const FreyaFunction *method =
                        (const FreyaFunction *)freya_vec_get(
                            &trait->methods, j);
                    int overridden = 0;
                    if (!method->has_body) continue;
                    for (k = 0; k < impl->methods.count; k++) {
                        const FreyaFunction *own =
                            (const FreyaFunction *)freya_vec_get(
                                &impl->methods, k);
                        if (strcmp(own->name, method->name) == 0) {
                            overridden = 1;
                            break;
                        }
                    }
                    if (!overridden) {
                        reflect_push_method(
                            arena, type,
                            reflect_method(arena, method, trait->name,
                                           1));
                    }
                }
            }
        }
    }
}

/* After monomorphization, append generic instantiations that the
   snapshot does not already name (Box<int>, Option<string>, ...),
   with concrete field and variant payload types. Methods of an
   instantiation are the declaration's methods; type_info on the
   generic declaration carries them with parameter types. */
static void reflect_append_instantiations(FreyaArena *arena,
                                          FreyaProgram *program,
                                          ReflectRegistry *registry) {
    size_t i;
    size_t j;
    for (i = 0; i < program->structs.count; i++) {
        const FreyaStructDecl *decl =
            (const FreyaStructDecl *)freya_vec_get(&program->structs, i);
        FreyaReflectType *type;
        if (reflect_find(registry, decl->name) != NULL) continue;
        type = reflect_add_type(arena, registry, decl->name,
                                decl->is_class ? "class" : "struct",
                                decl->is_pub);
        type->field_count = decl->fields.count;
        if (type->field_count > 0) {
            type->fields = (FreyaReflectField *)freya_arena_alloc(
                arena, type->field_count * sizeof *type->fields);
            for (j = 0; j < decl->fields.count; j++) {
                const FreyaStructField *field =
                    (const FreyaStructField *)freya_vec_get(
                        &decl->fields, j);
                type->fields[j].name = reflect_strdup(arena, field->name);
                type->fields[j].type_name =
                    reflect_type_name(arena, field->type);
                type->fields[j].is_pub = field->is_pub;
            }
        }
    }
    for (i = 0; i < program->enums.count; i++) {
        const FreyaEnumDecl *decl =
            (const FreyaEnumDecl *)freya_vec_get(&program->enums, i);
        FreyaReflectType *type;
        if (reflect_find(registry, decl->name) != NULL) continue;
        type = reflect_add_type(arena, registry, decl->name, "enum",
                                decl->is_pub);
        type->variant_count = decl->variants.count;
        if (type->variant_count > 0) {
            type->variants = (FreyaReflectVariant *)freya_arena_alloc(
                arena, type->variant_count * sizeof *type->variants);
            for (j = 0; j < decl->variants.count; j++) {
                const FreyaEnumVariant *variant =
                    (const FreyaEnumVariant *)freya_vec_get(
                        &decl->variants, j);
                type->variants[j].name =
                    reflect_strdup(arena, variant->name);
                type->variants[j].payload_type_name =
                    variant->payload == NULL
                        ? NULL
                        : reflect_type_name(arena, variant->payload);
            }
        }
    }
}

/* Descriptor for one std.reflect_from_json<T> call, built from the
   post-monomorphization T. The CALL_STD enum-index operand carries
   the descriptor index for this one primitive; the descriptor
   itself records the Result<T, string> enum index. */
static FreyaReflectDescriptor *reflect_descriptor(FreyaArena *arena,
                                                  const FreyaType *type,
                                                  int depth) {
    FreyaReflectDescriptor *descriptor =
        (FreyaReflectDescriptor *)freya_arena_alloc(
            arena, sizeof *descriptor);
    size_t i;
    memset(descriptor, 0, sizeof *descriptor);
    if (type == NULL || depth > 64) {
        descriptor->kind = FREYA_TYPE_ERROR;
        return descriptor;
    }
    descriptor->kind = type->kind;
    descriptor->name =
        type->struct_name == NULL
            ? NULL
            : reflect_strdup(arena, type->struct_name);
    if (type->elem != NULL) {
        descriptor->elem =
            reflect_descriptor(arena, type->elem, depth + 1);
    }
    if (type->type_args.count > 0) {
        descriptor->arg_count = type->type_args.count;
        descriptor->args = (FreyaReflectDescriptor **)freya_arena_alloc(
            arena, descriptor->arg_count * sizeof *descriptor->args);
        for (i = 0; i < type->type_args.count; i++) {
            descriptor->args[i] = reflect_descriptor(
                arena,
                *(FreyaType *const *)freya_vec_get(&type->type_args, i),
                depth + 1);
        }
    } else if (type->params.count > 0) {
        descriptor->arg_count = type->params.count;
        descriptor->args = (FreyaReflectDescriptor **)freya_arena_alloc(
            arena, descriptor->arg_count * sizeof *descriptor->args);
        for (i = 0; i < type->params.count; i++) {
            descriptor->args[i] = reflect_descriptor(
                arena,
                *(FreyaType *const *)freya_vec_get(&type->params, i),
                depth + 1);
        }
    }
    if (type->return_type != NULL) {
        descriptor->return_type =
            reflect_descriptor(arena, type->return_type, depth + 1);
    }
    return descriptor;
}

static size_t reflect_descriptor_index(Compiler *compiler,
                                       FreyaExpr *expr) {
    FreyaCompiledProgram *compiled = compiler->compiled;
    FreyaReflectDescriptor *descriptor =
        reflect_descriptor(compiler->arena, expr->reflect_type, 0);
    int found = -1;
    if (expr->type != NULL && expr->type->kind == FREYA_TYPE_ENUM) {
        found = find_enum_index(compiler, expr->type->struct_name);
    }
    descriptor->result_enum_index =
        found >= 0 ? (size_t)found : 0xFFFFu;
    if (compiled->reflect_descriptor_count ==
        compiled->reflect_descriptor_capacity) {
        compiled->reflect_descriptor_capacity =
            compiled->reflect_descriptor_capacity == 0
                ? 8
                : compiled->reflect_descriptor_capacity * 2;
        compiled->reflect_descriptors =
            (FreyaReflectDescriptor **)freya_xrealloc(
                compiled->reflect_descriptors,
                compiled->reflect_descriptor_capacity *
                    sizeof *compiled->reflect_descriptors);
    }
    compiled->reflect_descriptors[compiled->reflect_descriptor_count] =
        descriptor;
    return compiled->reflect_descriptor_count++;
}

static int test_block_compiled(FreyaCompileOptions options,
                               const FreyaFunction *function) {
    if (!function->is_test && !function->is_setup &&
        !function->is_teardown) {
        return 1;
    }
    if (!options.include_tests) {
        return 0;
    }
    return !options.entry_tests_only || function->in_entry_module;
}

FreyaCompiledProgram *freya_compile_with_options(
    FreyaArena *arena, FreyaProgram *program, FreyaDiagList *diags,
    FreyaCompileOptions options) {
    Compiler compiler;
    FreyaCompiledProgram *compiled;
    ReflectRegistry registry;
    size_t i;
    /* Remove test blocks this compilation does not include before
       monomorphization rewrites bodies: unchecked test code must
       never reach the compiler in an ordinary program. */
    {
        size_t write = 0;
        for (i = 0; i < program->functions.count; i++) {
            FreyaFunction *function = (FreyaFunction *)freya_vec_get(
                &program->functions, i);
            if (test_block_compiled(options, function)) {
                if (write != i) {
                    *(FreyaFunction *)freya_vec_get(
                        &program->functions, write) = *function;
                }
                write++;
            }
        }
        program->functions.count = write;
    }
    reflect_snapshot(arena, program, &registry);
    if (!freya_monomorphize(arena, program, diags)) {
        return NULL;
    }
    reflect_append_instantiations(arena, program, &registry);
    memset(&compiler, 0, sizeof compiler);
    compiled = (FreyaCompiledProgram *)freya_xrealloc(NULL, sizeof *compiled);
    memset(compiled, 0, sizeof *compiled);
    compiled->function_count = program->functions.count;
    compiled->functions = (FreyaCompiledFunction *)freya_xrealloc(
        NULL, compiled->function_count * sizeof *compiled->functions);
    memset(compiled->functions, 0,
           compiled->function_count * sizeof *compiled->functions);
    compiled->enum_count = program->enums.count;
    compiled->enums = (const FreyaEnumDecl **)freya_xrealloc(
        NULL, (compiled->enum_count == 0 ? 1 : compiled->enum_count) *
                  sizeof *compiled->enums);
    for (i = 0; i < compiled->enum_count; i++) {
        compiled->enums[i] =
            (const FreyaEnumDecl *)freya_vec_get(&program->enums, i);
    }
    compiled->struct_count = program->structs.count;
    compiled->structs = (const FreyaStructDecl **)freya_xrealloc(
        NULL, compiled->struct_count * sizeof *compiled->structs);
    for (i = 0; i < compiled->struct_count; i++) {
        compiled->structs[i] =
            (const FreyaStructDecl *)freya_vec_get(&program->structs, i);
    }
    compiled->reflect_types = registry.types;
    compiled->reflect_type_count = registry.count;
    compiled->main_index = -1;
    compiler.arena = arena;
    compiler.program = program;
    compiler.diags = diags;
    compiler.compiled = compiled;
    for (i = 0; i < compiled->function_count; i++) {
        const FreyaFunction *function =
            (const FreyaFunction *)freya_vec_get(&program->functions, i);
        if (strcmp(function->name, "main") == 0) {
            compiled->main_index = (int)i;
        }
        compile_function(&compiler, function, &compiled->functions[i]);
    }
    /* Record native tests in declaration order, each with the
       setup/teardown of its own file. */
    for (i = 0; i < program->functions.count; i++) {
        const FreyaFunction *function =
            (const FreyaFunction *)freya_vec_get(&program->functions, i);
        if (function->is_test) {
            compiled->test_count++;
        }
    }
    compiled->tests = (FreyaCompiledTest *)freya_xrealloc(
        NULL, (compiled->test_count == 0 ? 1 : compiled->test_count) *
                  sizeof *compiled->tests);
    {
        size_t test_index = 0;
        for (i = 0; i < program->functions.count; i++) {
            const FreyaFunction *function =
                (const FreyaFunction *)freya_vec_get(
                    &program->functions, i);
            FreyaCompiledTest *test;
            size_t j;
            if (!function->is_test) {
                continue;
            }
            test = &compiled->tests[test_index++];
            test->name = function->test_name;
            test->file = function->file;
            test->function_index = i;
            test->setup_index = -1;
            test->teardown_index = -1;
            test->skip = function->test_skip;
            for (j = 0; j < program->functions.count; j++) {
                const FreyaFunction *other =
                    (const FreyaFunction *)freya_vec_get(
                        &program->functions, j);
                int same_file =
                    (function->file == NULL && other->file == NULL) ||
                    (function->file != NULL && other->file != NULL &&
                     strcmp(function->file, other->file) == 0);
                if (!same_file) {
                    continue;
                }
                if (other->is_setup) {
                    test->setup_index = (int)j;
                }
                if (other->is_teardown) {
                    test->teardown_index = (int)j;
                }
            }
        }
    }
    free(compiler.locals);
    free(compiler.loops);
    if (compiler.failed) {
        freya_compiled_program_free(compiled);
        return NULL;
    }
    return compiled;
}

FreyaCompiledProgram *freya_compile(FreyaArena *arena, FreyaProgram *program,
                                    FreyaDiagList *diags) {
    FreyaCompileOptions options;
    options.include_tests = 0;
    options.entry_tests_only = 0;
    return freya_compile_with_options(arena, program, diags, options);
}
