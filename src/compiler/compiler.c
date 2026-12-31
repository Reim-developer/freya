#include "compiler/internal.h"

#include "compiler/monomorphize.h"
#include "core/alloc.h"

#include <stdlib.h>
#include <string.h>

/* Compiler from checked AST to bytecode. Scopes resolve to local
   slots at compile time; leaving a scope emits RELEASE_LOCAL for
   every local declared in it, on normal, break, continue, and
   return paths alike, matching the ownership discipline in
   freya/value.h. */

void freya_compiler_error(Compiler *compiler, FreyaSpan span,
                          FreyaDiagCode code, const char *message) {
    if (!compiler->failed) {
        freya_diag_add(compiler->arena, compiler->diags, span, code,
                       "%s", message);
    }
    compiler->failed = 1;
}

void freya_compiler_emit_byte(Compiler *compiler, uint8_t byte, FreyaSpan span) {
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

void freya_compiler_emit_op(Compiler *compiler, FreyaOpcode opcode, FreyaSpan span) {
    freya_compiler_emit_byte(compiler, (uint8_t)opcode, span);
}

void freya_compiler_emit_u16(Compiler *compiler, size_t value, FreyaSpan span) {
    if (value > 0xFFFFu) {
        freya_compiler_error(compiler, span,
            FREYA_DIAG_COMPILER_INTERNAL, "program is too large to compile");
        value = 0xFFFFu;
    }
    freya_compiler_emit_byte(compiler, (uint8_t)(value & 0xFFu), span);
    freya_compiler_emit_byte(compiler, (uint8_t)((value >> 8) & 0xFFu), span);
}

size_t freya_compiler_emit_jump(Compiler *compiler, FreyaOpcode opcode,
                        FreyaSpan span) {
    size_t offset = compiler->chunk->count;
    freya_compiler_emit_op(compiler, opcode, span);
    freya_compiler_emit_byte(compiler, 0xFF, span);
    freya_compiler_emit_byte(compiler, 0xFF, span);
    freya_compiler_emit_byte(compiler, 0xFF, span);
    freya_compiler_emit_byte(compiler, 0xFF, span);
    return offset;
}

void freya_compiler_patch_jump_to(Compiler *compiler, size_t offset, size_t target) {
    FreyaChunk *chunk = compiler->chunk;
    int64_t relative = (int64_t)target - (int64_t)(offset + 5);
    uint32_t encoded = (uint32_t)(int32_t)relative;
    chunk->code[offset + 1] = (uint8_t)(encoded & 0xFFu);
    chunk->code[offset + 2] = (uint8_t)((encoded >> 8) & 0xFFu);
    chunk->code[offset + 3] = (uint8_t)((encoded >> 16) & 0xFFu);
    chunk->code[offset + 4] = (uint8_t)((encoded >> 24) & 0xFFu);
}

void freya_compiler_patch_jump(Compiler *compiler, size_t offset) {
    freya_compiler_patch_jump_to(compiler, offset, compiler->chunk->count);
}

size_t freya_compiler_add_constant(Compiler *compiler, FreyaValue value,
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
        freya_compiler_error(compiler, span,
            FREYA_DIAG_COMPILER_INTERNAL, "too many constants in one function");
    }
    chunk->constants[chunk->constant_count] = value;
    return chunk->constant_count++;
}

void freya_compiler_emit_constant(Compiler *compiler, FreyaValue value,
                          FreyaSpan span) {
    size_t index = freya_compiler_add_constant(compiler, value, span);
    freya_compiler_emit_op(compiler, FREYA_OPCODE_CONST, span);
    freya_compiler_emit_u16(compiler, index, span);
}

size_t freya_compiler_declare_local(Compiler *compiler, const char *name) {
    Local *local;
    if (compiler->local_count == compiler->local_capacity) {
        compiler->local_capacity =
            compiler->local_capacity == 0 ? 32 : compiler->local_capacity * 2;
        compiler->locals = (Local *)freya_xrealloc(
            compiler->locals, compiler->local_capacity * sizeof *compiler->locals);
    }
    local = &compiler->locals[compiler->local_count++];
    if (compiler->local_index.capacity != 0) {
        LocalUndo *undo;
        if (compiler->local_undo_count ==
            compiler->local_undo_capacity) {
            compiler->local_undo_capacity =
                compiler->local_undo_capacity == 0
                    ? 32
                    : compiler->local_undo_capacity * 2;
            compiler->local_undo = (LocalUndo *)freya_xrealloc(
                compiler->local_undo,
                compiler->local_undo_capacity *
                    sizeof *compiler->local_undo);
        }
        undo = &compiler->local_undo[compiler->local_undo_count++];
        undo->name = name;
        undo->previous = 0;
        undo->had_previous = 0;
        if (name != NULL) {
            freya_name_index_put(&compiler->local_index, name,
                                 compiler->local_count,
                                 &undo->previous,
                                 &undo->had_previous);
        }
    }
    local->name = name;
    local->slot = compiler->next_slot++;
    local->depth = compiler->scope_depth;
    local->active = 1;
    local->debug_index = (size_t)-1;
    local->alias_root = (size_t)-1;
    local->alias_count = 0;
    if (name != NULL) {
        /* Record the debugger range. It opens at the next
           instruction to be emitted: parameters and captures are
           declared before any code, so they start at 0, and a
           binding declared after its initializer is evaluated
           becomes visible only once its store is reached. The
           range closes in freya_compiler_scope_leave, at match-arm exit, or at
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
        debug_local->alias_slot = (size_t)-1;
        debug_local->alias_step_count = 0;
    }
    if (compiler->next_slot > compiler->max_locals) {
        compiler->max_locals = compiler->next_slot;
    }
    return local->slot;
}

/* Closes a local's debugger range at end_ip (exclusive). The first
   close wins: a range is closed exactly once, when its scope is
   left, and later closes on other paths must not extend it. */
void freya_compiler_close_debug_local(Compiler *compiler, const Local *local,
                              size_t end_ip) {
    if (local->debug_index != (size_t)-1) {
        FreyaDebugLocal *debug_local =
            &compiler->debug_locals[local->debug_index];
        if (debug_local->end_ip == (size_t)-1) {
            debug_local->end_ip = end_ip;
        }
    }
}

static Local *resolve_local_entry(Compiler *compiler,
                                  const char *name) {
    size_t i = compiler->local_count;
    size_t at;
    if (name == NULL) {
        return NULL;
    }
    if (compiler->local_index.capacity != 0 &&
        freya_name_index_get(&compiler->local_index, name, &at)) {
        Local *local = &compiler->locals[at - 1];
        if (local->active && local->name != NULL &&
            strcmp(local->name, name) == 0) {
            return local;
        }
        /* The index and the locals array disagree only if a
           path deactivated a local without truncating; fall
           through to the scan, which is the definition. */
    } else if (compiler->local_index.capacity != 0) {
        return NULL;
    }
    while (i > 0) {
        Local *local = &compiler->locals[--i];
        if (local->active && local->name != NULL &&
            strcmp(local->name, name) == 0) {
            return local;
        }
    }
    return NULL;
}

int freya_compiler_resolve_local(Compiler *compiler, const char *name,
                         size_t *slot_out) {
    Local *local = resolve_local_entry(compiler, name);
    if (local == NULL) {
        return 0;
    }
    *slot_out = local->slot;
    return 1;
}

size_t freya_compiler_declare_alias_local(
    Compiler *compiler, const char *name, size_t root_slot,
    const PathStep *steps, size_t step_count) {
    size_t slot = freya_compiler_declare_local(compiler, name);
    Local *local = &compiler->locals[compiler->local_count - 1];
    size_t i;
    local->alias_root = root_slot;
    local->alias_count = step_count;
    for (i = 0; i < step_count; i++) {
        local->alias_steps[i] = steps[i];
        local->alias_steps[i].index = NULL;
    }
    if (local->debug_index != (size_t)-1 &&
        step_count <= FREYA_DEBUG_ALIAS_MAX_STEPS) {
        /* The debugger walks the aliased place instead of
           reading the void slot this binding leaves. */
        FreyaDebugLocal *debug_local =
            &compiler->debug_locals[local->debug_index];
        debug_local->alias_slot = root_slot;
        debug_local->alias_step_count = step_count;
        for (i = 0; i < step_count; i++) {
            debug_local->alias_step_kinds[i] =
                (uint8_t)steps[i].kind;
            debug_local->alias_step_fields[i] = steps[i].field;
        }
    }
    return slot;
}

int freya_compiler_resolve_alias(Compiler *compiler,
                                 const char *name,
                                 size_t *root_slot_out,
                                 PathStep *steps_out,
                                 size_t *step_count_out) {
    Local *local = resolve_local_entry(compiler, name);
    size_t i;
    if (local == NULL || local->alias_root == (size_t)-1) {
        return 0;
    }
    *root_slot_out = local->alias_root;
    *step_count_out = local->alias_count;
    for (i = 0; i < local->alias_count; i++) {
        steps_out[i] = local->alias_steps[i];
    }
    return 1;
}

int freya_compiler_prepend_alias(Compiler *compiler,
                                 const char *name,
                                 PathStep *steps,
                                 size_t *step_count,
                                 size_t *root_slot) {
    PathStep alias_steps[FREYA_MAX_ALIAS_STEPS];
    size_t alias_count;
    size_t alias_root;
    if (!freya_compiler_resolve_alias(compiler, name,
                                      &alias_root, alias_steps,
                                      &alias_count)) {
        return 0;
    }
    memmove(&steps[alias_count], steps,
            *step_count * sizeof *steps);
    memcpy(steps, alias_steps, alias_count * sizeof *steps);
    *step_count += alias_count;
    *root_slot = alias_root;
    return 1;
}

void freya_compiler_locals_truncate(Compiler *compiler,
                                    size_t mark) {
    while (compiler->local_undo_count > mark) {
        LocalUndo *undo =
            &compiler->local_undo[--compiler->local_undo_count];
        if (undo->name != NULL) {
            if (undo->had_previous) {
                freya_name_index_put(&compiler->local_index,
                                     undo->name, undo->previous,
                                     NULL, NULL);
            } else {
                freya_name_index_remove(&compiler->local_index,
                                        undo->name);
            }
        }
    }
    compiler->local_count = mark;
}

/* Emits releases for active locals declared at or after mark,
   newest first. Does not deactivate them; the caller decides. */
void freya_compiler_emit_releases_from(Compiler *compiler, size_t mark,
                               FreyaSpan span) {
    size_t i = compiler->local_count;
    while (i > mark) {
        Local *local = &compiler->locals[--i];
        if (local->active) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_RELEASE_LOCAL, span);
            freya_compiler_emit_u16(compiler, local->slot, span);
        }
    }
}

void freya_compiler_scope_enter(Compiler *compiler) {
    compiler->scope_depth++;
}

void freya_compiler_scope_leave(Compiler *compiler, size_t mark, FreyaSpan span) {
    size_t i;
    /* Debugger ranges end where the scope's code ends, before the
       releases: the first instruction after the scope (including
       a break target patched to here) is already out of scope. */
    size_t end_ip = compiler->chunk->count;
    freya_compiler_emit_releases_from(compiler, mark, span);
    for (i = mark; i < compiler->local_count; i++) {
        freya_compiler_close_debug_local(compiler, &compiler->locals[i], end_ip);
        compiler->locals[i].active = 0;
    }
    freya_compiler_locals_truncate(compiler, mark);
    compiler->scope_depth--;
    /* Slots are reused by later scopes: released locals hold void. */
    compiler->next_slot = mark == 0
                              ? 0
                              : compiler->locals[mark - 1].slot + 1;
}

static int find_decl_index(FreyaNameIndex *index,
                           const FreyaVec *decls,
                           const char *name) {
    size_t i;
    size_t at;
    if (name == NULL) {
        return -1;
    }
    if (index->capacity != 0) {
        return freya_name_index_get(index, name, &at) ? (int)at
                                                      : -1;
    }
    for (i = 0; i < decls->count; i++) {
        const char *decl_name =
            *(const char *const *)freya_vec_get(decls, i);
        if (decl_name != NULL && strcmp(decl_name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

int freya_compiler_find_function_index(Compiler *compiler, const char *name) {
    return find_decl_index(&compiler->function_index,
                           &compiler->program->functions, name);
}

int freya_compiler_find_struct_index(Compiler *compiler, const char *name) {
    return find_decl_index(&compiler->struct_index,
                           &compiler->program->structs, name);
}

int freya_compiler_find_enum_index(Compiler *compiler, const char *name) {
    return find_decl_index(&compiler->enum_index,
                           &compiler->program->enums, name);
}

/* Field caches are keyed by declaration pointer, not by
   name: two instantiations of one generic struct share a
   name, and a name key made alternating field lookups on
   them rebuild the index every time. Open addressing over
   the cache array; slots hold a cache position plus one. */
static size_t field_cache_slot(Compiler *compiler,
                               const FreyaIrStructDecl *decl) {
    size_t mask = compiler->field_cache_slot_capacity - 1;
    size_t at = (size_t)(((uintptr_t)decl >> 4) *
                         UINT64_C(0x9E3779B97F4A7C15)) &
                mask;
    while (compiler->field_cache_slots[at] != 0 &&
           compiler->field_caches
                   [compiler->field_cache_slots[at] - 1]
                       .decl != decl) {
        at = (at + 1) & mask;
    }
    return at;
}

static void field_cache_grow(Compiler *compiler) {
    size_t capacity = compiler->field_cache_slot_capacity == 0
                          ? 16
                          : compiler->field_cache_slot_capacity * 2;
    size_t *slots = (size_t *)freya_xmalloc(capacity *
                                            sizeof *slots);
    size_t i;
    memset(slots, 0, capacity * sizeof *slots);
    free(compiler->field_cache_slots);
    compiler->field_cache_slots = slots;
    compiler->field_cache_slot_capacity = capacity;
    for (i = 0; i < compiler->field_cache_count; i++) {
        size_t at = field_cache_slot(
            compiler, compiler->field_caches[i].decl);
        compiler->field_cache_slots[at] = i + 1;
    }
}

size_t freya_compiler_field_index(Compiler *compiler,
                                  const FreyaIrStructDecl *decl,
                                  const char *name) {
    size_t i;
    size_t at;
    FieldIndexCache *cache;
    if (decl->fields.count <= 32 ||
        compiler->field_cache_slots == NULL) {
        for (i = 0; i < decl->fields.count; i++) {
            const FreyaIrStructField *field =
                (const FreyaIrStructField *)freya_vec_get(
                    &decl->fields, i);
            if (strcmp(field->name, name) == 0) {
                return i;
            }
        }
        return decl->fields.count;
    }
    at = field_cache_slot(compiler, decl);
    if (compiler->field_cache_slots[at] != 0) {
        cache = &compiler->field_caches
                     [compiler->field_cache_slots[at] - 1];
    } else {
        if ((compiler->field_cache_count + 1) * 10 >
            compiler->field_cache_slot_capacity * 7) {
            field_cache_grow(compiler);
            at = field_cache_slot(compiler, decl);
        }
        if (compiler->field_cache_count ==
            compiler->field_cache_capacity) {
            compiler->field_cache_capacity =
                compiler->field_cache_capacity == 0
                    ? 8
                    : compiler->field_cache_capacity * 2;
            compiler->field_caches =
                (FieldIndexCache *)freya_xrealloc(
                    compiler->field_caches,
                    compiler->field_cache_capacity *
                        sizeof *compiler->field_caches);
        }
        cache = &compiler->field_caches
                     [compiler->field_cache_count];
        cache->decl = decl;
        freya_name_index_init(&cache->index, decl->fields.count);
        for (i = 0; i < decl->fields.count; i++) {
            const FreyaIrStructField *field =
                (const FreyaIrStructField *)freya_vec_get(
                    &decl->fields, i);
            if (field->name != NULL) {
                freya_name_index_put_first(&cache->index,
                                           field->name, i, NULL);
            }
        }
        compiler->field_cache_slots[at] =
            compiler->field_cache_count + 1;
        compiler->field_cache_count++;
    }
    return freya_name_index_get(&cache->index, name, &at)
               ? at
               : decl->fields.count;
}

/* Builds the declaration and local indexes over the IR
   program. The program does not change while functions
   compile, so first-declaration-wins indexes resolve exactly
   as the linear scans did. */
static void build_compiler_indexes(Compiler *compiler) {
    size_t i;
    freya_name_index_init(&compiler->function_index,
                          compiler->program->functions.count);
    freya_name_index_init(&compiler->struct_index,
                          compiler->program->structs.count);
    freya_name_index_init(&compiler->enum_index,
                          compiler->program->enums.count);
    freya_name_index_init(&compiler->local_index, 64);
    field_cache_grow(compiler);
    for (i = 0; i < compiler->program->functions.count; i++) {
        const FreyaIrFunction *function =
            (const FreyaIrFunction *)freya_vec_get(
                &compiler->program->functions, i);
        if (function->name != NULL) {
            freya_name_index_put_first(&compiler->function_index,
                                       function->name, i, NULL);
        }
    }
    for (i = 0; i < compiler->program->structs.count; i++) {
        const FreyaIrStructDecl *decl =
            (const FreyaIrStructDecl *)freya_vec_get(
                &compiler->program->structs, i);
        if (decl->name != NULL) {
            freya_name_index_put_first(&compiler->struct_index,
                                       decl->name, i, NULL);
        }
    }
    for (i = 0; i < compiler->program->enums.count; i++) {
        const FreyaIrEnumDecl *decl =
            (const FreyaIrEnumDecl *)freya_vec_get(
                &compiler->program->enums, i);
        if (decl->name != NULL) {
            freya_name_index_put_first(&compiler->enum_index,
                                       decl->name, i, NULL);
        }
    }
}

static void free_compiler_indexes(Compiler *compiler) {
    size_t i;
    freya_name_index_free(&compiler->function_index);
    freya_name_index_free(&compiler->struct_index);
    freya_name_index_free(&compiler->enum_index);
    freya_name_index_free(&compiler->local_index);
    free(compiler->field_cache_slots);
    for (i = 0; i < compiler->field_cache_count; i++) {
        freya_name_index_free(&compiler->field_caches[i].index);
    }
    free(compiler->field_caches);
    free(compiler->local_undo);
}


/* Emits an internal placeholder for a constructor field with
   no initializer, before the constructor body assigns it. The
   checker definite assignment analysis proves the placeholder
   is never read and never escapes: every constructor exit path
   assigns the field, and every read of SELF or SELF.field
   before that assignment is rejected. A type with no zero
   value (dynamic, function, iterator, result, type parameter)
   takes the void placeholder in the default arm. Post-
   monomorphization field types are concrete, and generic
   instantiations carry mangled declaration names, so struct and
   enum lookup is by the type's struct_name. */
void freya_compiler_emit_zero_value(Compiler *compiler, const FreyaIrType *type,
                            FreyaSpan span, int depth) {
    size_t i;
    if (type == NULL || depth > 64) {
        freya_compiler_emit_op(compiler, FREYA_OPCODE_VOID, span);
        return;
    }
    switch (type->kind) {
    case FREYA_TYPE_INTEGER:
        freya_compiler_emit_constant(compiler, freya_value_integer(0), span);
        break;
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
        freya_compiler_emit_constant(compiler,
                      freya_value_sized_integer(type->kind, 0), span);
        break;
    case FREYA_TYPE_U64:
        freya_compiler_emit_constant(compiler, freya_value_u64(0), span);
        break;
    case FREYA_TYPE_FLOAT:
        freya_compiler_emit_constant(compiler, freya_value_float(0.0), span);
        break;
    case FREYA_TYPE_F32:
        freya_compiler_emit_constant(compiler, freya_value_f32(0.0f), span);
        break;
    case FREYA_TYPE_CHARACTER:
        freya_compiler_emit_constant(compiler, freya_value_character(0), span);
        break;
    case FREYA_TYPE_BOOLEAN:
        freya_compiler_emit_constant(compiler, freya_value_boolean(0), span);
        break;
    case FREYA_TYPE_STRING:
        freya_compiler_emit_constant(compiler, freya_value_string("", 0), span);
        break;
    case FREYA_TYPE_ARRAY:
        freya_compiler_emit_op(compiler, FREYA_OPCODE_BUILD_ARRAY, span);
        freya_compiler_emit_u16(compiler, 0, span);
        break;
    case FREYA_TYPE_MAP:
    case FREYA_TYPE_SET:
        freya_compiler_emit_op(compiler, FREYA_OPCODE_BUILD_COLLECTION, span);
        freya_compiler_emit_byte(compiler,
                  (uint8_t)(type->kind == FREYA_TYPE_MAP), span);
        freya_compiler_emit_u16(compiler, 0, span);
        break;
    case FREYA_TYPE_RANGE:
        freya_compiler_emit_constant(compiler, freya_value_integer(0), span);
        freya_compiler_emit_constant(compiler, freya_value_integer(0), span);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_BUILD_RANGE, span);
        freya_compiler_emit_byte(compiler, 0, span);
        break;
    case FREYA_TYPE_TUPLE:
        for (i = 0; i < type->params.count; i++) {
            freya_compiler_emit_zero_value(
                compiler,
                *(FreyaIrType *const *)freya_vec_get(&type->params, i),
                span, depth + 1);
        }
        freya_compiler_emit_op(compiler, FREYA_OPCODE_BUILD_TUPLE, span);
        freya_compiler_emit_u16(compiler, type->params.count, span);
        break;
    case FREYA_TYPE_STRUCT: {
        int index = freya_compiler_find_struct_index(compiler, type->struct_name);
        const FreyaIrStructDecl *decl =
            index >= 0 ? compiler->compiled->structs[index] : NULL;
        if (decl == NULL) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_VOID, span);
            break;
        }
        for (i = 0; i < decl->fields.count; i++) {
            const FreyaIrStructField *field =
                (const FreyaIrStructField *)freya_vec_get(&decl->fields,
                                                        i);
            freya_compiler_emit_zero_value(compiler, field->type, span, depth + 1);
            if (field->is_reference) {
                freya_compiler_emit_op(
                    compiler, FREYA_OPCODE_MAKE_REFERENCE, span);
            }
        }
        freya_compiler_emit_op(compiler, FREYA_OPCODE_BUILD_STRUCT, span);
        freya_compiler_emit_u16(compiler, (size_t)index, span);
        freya_compiler_emit_u16(compiler, decl->fields.count, span);
        for (i = 0; i < decl->fields.count; i++) {
            freya_compiler_emit_u16(compiler, i, span);
        }
        break;
    }
    case FREYA_TYPE_ENUM: {
        int index = freya_compiler_find_enum_index(compiler, type->struct_name);
        const FreyaIrEnumDecl *decl =
            index >= 0 ? compiler->compiled->enums[index] : NULL;
        size_t variant = 0;
        if (decl == NULL || decl->variants.count == 0) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_VOID, span);
            break;
        }
        if (strncmp(decl->name, "Maybe OF ", 9) == 0 ||
            strcmp(decl->name, "Maybe") == 0) {
            variant = 1; /* None */
        }
        {
            const FreyaIrEnumVariant *chosen =
                (const FreyaIrEnumVariant *)freya_vec_get(
                    &decl->variants, variant);
            if (chosen->payload != NULL && variant == 0) {
                freya_compiler_emit_zero_value(compiler, chosen->payload, span,
                                depth + 1);
            } else {
                freya_compiler_emit_op(compiler, FREYA_OPCODE_VOID, span);
            }
        }
        freya_compiler_emit_op(compiler, FREYA_OPCODE_BUILD_ENUM, span);
        freya_compiler_emit_u16(compiler, (size_t)index, span);
        freya_compiler_emit_u16(compiler, variant, span);
        break;
    }
    default:
        freya_compiler_emit_op(compiler, FREYA_OPCODE_VOID, span);
        break;
    }
}

static void compile_function(Compiler *compiler,
                             const FreyaIrFunction *function,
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
    out->inline_hint = function->inline_hint;
    out->is_generator = function->is_generator;
    out->is_async = function->is_async;
    out->is_foreign = function->is_foreign;
    out->is_native = function->is_native;
    out->is_stdlib = function->in_stdlib_module;
    out->has_reference_signature = function->return_is_reference;
    for (i = 0; i < function->params.count; i++) {
        const FreyaIrParam *param =
            (const FreyaIrParam *)freya_vec_get(&function->params,
                                               i);
        if (param->is_reference) {
            out->has_reference_signature = 1;
        }
    }
    out->decl = function;
    out->param_kinds = (FreyaTypeKind *)freya_xrealloc(
        NULL, (out->arity == 0 ? 1 : out->arity) * sizeof *out->param_kinds);
    for (i = 0; i < function->params.count; i++) {
        const FreyaIrParam *param =
            (const FreyaIrParam *)freya_vec_get(&function->params, i);
        out->param_kinds[i] = param->is_variadic ? FREYA_TYPE_ARRAY
                                                 : param->type->kind;
    }
    compiler->chunk = &out->chunk;
    freya_compiler_locals_truncate(compiler, 0);
    compiler->next_slot = 0;
    compiler->max_locals = 0;
    compiler->debug_locals = NULL;
    compiler->debug_local_count = 0;
    compiler->debug_local_capacity = 0;
    compiler->scope_depth = 0;
    compiler->loop_count = 0;
    compiler->defer_depth = 0;
    compiler->current_is_method = function->is_method;
    compiler->current_is_async = function->is_async;
    for (i = 0; i < function->params.count; i++) {
        const FreyaIrParam *param =
            (const FreyaIrParam *)freya_vec_get(&function->params, i);
        freya_compiler_declare_local(compiler, param->name);
    }
    for (i = 0; i < function->captures.count; i++) {
        const FreyaIrCapture *capture =
            (const FreyaIrCapture *)freya_vec_get(&function->captures, i);
        freya_compiler_declare_local(compiler, capture->name);
    }
    for (i = 0; i < function->params.count; i++) {
        const FreyaIrParam *param =
            (const FreyaIrParam *)freya_vec_get(&function->params, i);
        if (param->is_mutable && param->is_captured) {
            if (param->is_reference) {
                freya_compiler_emit_op(
                    compiler, FREYA_OPCODE_LOAD_RAW_LOCAL,
                    function->span);
                freya_compiler_emit_u16(compiler, i,
                                        function->span);
            } else {
                freya_compiler_emit_load_local(compiler, i, function->span);
            }
            freya_compiler_emit_op(compiler, FREYA_OPCODE_MAKE_CELL, function->span);
            /* Raw store: slot does not hold a cell yet. */
            freya_compiler_emit_op(compiler, FREYA_OPCODE_RELEASE_LOCAL, function->span);
            freya_compiler_emit_u16(compiler, i, function->span);
            freya_compiler_emit_store_local(compiler, i, function->span);
        }
    }
    freya_compiler_analyze_moves(compiler, function);
    freya_compiler_compile_block(compiler, &function->body);
    freya_compiler_clear_moves(compiler);
    /* Falling off the end returns void; the checker proves non-void
       functions return on every path, so this is reachable only for
       void functions. */
    freya_compiler_emit_op(compiler, FREYA_OPCODE_VOID, function->span);
    freya_compiler_emit_releases_from(compiler, compiler->current_is_method ? 1 : 0,
                       function->span);
    freya_compiler_emit_op(compiler, FREYA_OPCODE_RETURN, function->span);
    out->max_locals = compiler->max_locals;
    /* Parameters, captures, and function-body locals are still in
       scope here; close their debugger ranges at the end of the
       chunk and hand the table to the compiled function. */
    for (i = 0; i < compiler->local_count; i++) {
        freya_compiler_close_debug_local(compiler, &compiler->locals[i],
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


FreyaCompiledProgram *freya_compile_with_options(
    FreyaArena *arena, FreyaProgram *ast, FreyaDiagList *diags,
    FreyaCompileOptions options) {
    Compiler compiler;
    FreyaCompiledProgram *compiled;
    ReflectRegistry registry;
    FreyaIrProgram ir;
    FreyaIrProgram *program;
    size_t i;
    /* Remove test blocks this compilation does not include before
       monomorphization rewrites bodies: unchecked test code must
       never reach the compiler in an ordinary program. */
    {
        size_t write = 0;
        for (i = 0; i < ast->functions.count; i++) {
            FreyaFunction *function = (FreyaFunction *)freya_vec_get(
                &ast->functions, i);
            if (freya_compiler_test_block_compiled(options, function)) {
                if (write != i) {
                    *(FreyaFunction *)freya_vec_get(
                        &ast->functions, write) = *function;
                }
                write++;
            }
        }
        ast->functions.count = write;
    }
    freya_compiler_reflect_snapshot(arena, ast, &registry);
    if (!freya_monomorphize(arena, ast, diags)) {
        return NULL;
    }
    freya_compiler_reflect_append_instantiations(arena, ast, &registry);
    /* The bytecode compiler consumes IR only: lower the checked,
       monomorphized AST once and verify the invariants before
       any bytecode is emitted. The reflection snapshot above
       reads declarations before monomorphization clears the
       trait and implement tables it records. */
    freya_ir_lower_program(arena, ast, &ir);
    if (!freya_ir_verify(arena, &ir, diags)) {
        return NULL;
    }
    program = &ir;
    memset(&compiler, 0, sizeof compiler);
    compiled = (FreyaCompiledProgram *)freya_xrealloc(NULL, sizeof *compiled);
    memset(compiled, 0, sizeof *compiled);
    compiled->function_count = program->functions.count;
    compiled->functions = (FreyaCompiledFunction *)freya_xrealloc(
        NULL, compiled->function_count * sizeof *compiled->functions);
    memset(compiled->functions, 0,
           compiled->function_count * sizeof *compiled->functions);
    compiled->enum_count = program->enums.count;
    compiled->enums = (const FreyaIrEnumDecl **)freya_xrealloc(
        NULL, (compiled->enum_count == 0 ? 1 : compiled->enum_count) *
                  sizeof *compiled->enums);
    for (i = 0; i < compiled->enum_count; i++) {
        compiled->enums[i] =
            (const FreyaIrEnumDecl *)freya_vec_get(&program->enums, i);
    }
    compiled->struct_count = program->structs.count;
    compiled->structs = (const FreyaIrStructDecl **)freya_xrealloc(
        NULL, compiled->struct_count * sizeof *compiled->structs);
    for (i = 0; i < compiled->struct_count; i++) {
        compiled->structs[i] =
            (const FreyaIrStructDecl *)freya_vec_get(&program->structs, i);
    }
    compiled->reflect_types = registry.types;
    compiled->reflect_type_count = registry.count;
    compiled->main_index = -1;
    compiler.arena = arena;
    compiler.program = program;
    compiler.diags = diags;
    compiler.compiled = compiled;
    build_compiler_indexes(&compiler);
    for (i = 0; i < compiled->function_count; i++) {
        const FreyaIrFunction *function =
            (const FreyaIrFunction *)freya_vec_get(&program->functions, i);
        if (strcmp(function->name, "main") == 0) {
            compiled->main_index = (int)i;
        }
        compile_function(&compiler, function, &compiled->functions[i]);
    }
    /* Record native tests in declaration order, each with the
       setup/teardown of its own file. */
    for (i = 0; i < program->functions.count; i++) {
        const FreyaIrFunction *function =
            (const FreyaIrFunction *)freya_vec_get(&program->functions, i);
        if (function->is_test) {
            compiled->test_count++;
        }
    }
    compiled->tests = (FreyaCompiledTest *)freya_xrealloc(
        NULL, (compiled->test_count == 0 ? 1 : compiled->test_count) *
                  sizeof *compiled->tests);
    {
        /* The setup and teardown of each file, indexed once:
           scanning every function for every test is quadratic
           in a program with many tests. Overwriting keeps the
           last block of each kind, as the scan resolved.
           Functions without a file share one slot per kind,
           kept apart from any named file. */
        FreyaNameIndex setup_by_file;
        FreyaNameIndex teardown_by_file;
        size_t test_index = 0;
        int setup_without_file = -1;
        int teardown_without_file = -1;
        freya_name_index_init(&setup_by_file, 16);
        freya_name_index_init(&teardown_by_file, 16);
        for (i = 0; i < program->functions.count; i++) {
            const FreyaIrFunction *function =
                (const FreyaIrFunction *)freya_vec_get(
                    &program->functions, i);
            if (function->is_setup) {
                if (function->file == NULL) {
                    setup_without_file = (int)i;
                } else {
                    freya_name_index_put(&setup_by_file,
                                         function->file, i, NULL,
                                         NULL);
                }
            }
            if (function->is_teardown) {
                if (function->file == NULL) {
                    teardown_without_file = (int)i;
                } else {
                    freya_name_index_put(&teardown_by_file,
                                         function->file, i, NULL,
                                         NULL);
                }
            }
        }
        for (i = 0; i < program->functions.count; i++) {
            const FreyaIrFunction *function =
                (const FreyaIrFunction *)freya_vec_get(
                    &program->functions, i);
            FreyaCompiledTest *test;
            size_t at;
            if (!function->is_test) {
                continue;
            }
            test = &compiled->tests[test_index++];
            test->name = function->test_name;
            test->file = function->file;
            test->function_index = i;
            test->setup_index =
                function->file == NULL
                    ? setup_without_file
                    : freya_name_index_get(&setup_by_file,
                                           function->file, &at)
                          ? (int)at
                          : -1;
            test->teardown_index =
                function->file == NULL
                    ? teardown_without_file
                    : freya_name_index_get(&teardown_by_file,
                                           function->file, &at)
                          ? (int)at
                          : -1;
            test->skip = function->test_skip;
            test->expected_output = function->comment_output;
        }
        freya_name_index_free(&setup_by_file);
        freya_name_index_free(&teardown_by_file);
    }
    free_compiler_indexes(&compiler);
    free(compiler.locals);
    free(compiler.loops);
    if (compiler.failed) {
        freya_compiled_program_free(compiled);
        return NULL;
    }
    return compiled;
}

int freya_lower_to_ir(FreyaArena *arena, FreyaProgram *ast,
                      FreyaDiagList *diags, FreyaIrProgram *out) {
    FreyaCompileOptions options;
    size_t write = 0;
    size_t i;
    memset(&options, 0, sizeof options);
    for (i = 0; i < ast->functions.count; i++) {
        FreyaFunction *function = (FreyaFunction *)freya_vec_get(
            &ast->functions, i);
        if (freya_compiler_test_block_compiled(options, function)) {
            if (write != i) {
                *(FreyaFunction *)freya_vec_get(&ast->functions,
                                                write) = *function;
            }
            write++;
        }
    }
    ast->functions.count = write;
    if (!freya_monomorphize(arena, ast, diags)) {
        return 0;
    }
    freya_ir_lower_program(arena, ast, out);
    return freya_ir_verify(arena, out, diags);
}

FreyaCompiledProgram *freya_compile(FreyaArena *arena, FreyaProgram *program,
                                    FreyaDiagList *diags) {
    FreyaCompileOptions options;
    options.include_tests = 0;
    options.entry_tests_only = 0;
    return freya_compile_with_options(arena, program, diags, options);
}
