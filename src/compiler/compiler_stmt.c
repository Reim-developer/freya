#include "compiler/internal.h"

#include "compiler/monomorphize.h"
#include "core/alloc.h"

#include <stdlib.h>
#include <string.h>

/* Statements, control flow, and assignment. */
static void compile_assign(Compiler *compiler, FreyaIrStmt *stmt) {
    PathStep steps[FREYA_MAX_PATH_STEPS];
    size_t root_slot;
    size_t step_count = freya_compiler_collect_path(compiler, stmt, steps, &root_slot);
    size_t i;
    if (!stmt->is_compound) {
        /* BIND evaluation order: target index expressions
           first, left to right, into hidden locals; then the
           value; then the store through the saved path. This
           preserves the compound form BIND xs AT i + 1 TO
           xs AT i, where the target place is resolved once
           before the value reads it. */
        size_t mark = compiler->local_count;
        size_t index_slots[FREYA_MAX_PATH_STEPS];
        freya_compiler_scope_enter(compiler);
        for (i = 0; i < step_count; i++) {
            index_slots[i] = 0;
            if (steps[i].is_index) {
                freya_compiler_compile_expr(compiler, steps[i].index);
                index_slots[i] =
                    freya_compiler_declare_local(compiler, NULL);
                freya_compiler_emit_store_local(compiler,
                                                index_slots[i],
                                                stmt->span);
            }
        }
        freya_compiler_compile_expr(compiler, stmt->expr);
        if (step_count == 0) {
            if (stmt->is_rebind) {
                freya_compiler_emit_op(
                    compiler, FREYA_OPCODE_STORE_RAW_LOCAL,
                    stmt->span);
                freya_compiler_emit_u16(compiler, root_slot,
                                        stmt->span);
            } else {
                freya_compiler_emit_store_local(compiler, root_slot, stmt->span);
            }
        } else {
            for (i = 0; i < step_count; i++) {
                if (steps[i].is_index) {
                    freya_compiler_emit_load_local(
                        compiler, index_slots[i], stmt->span);
                }
            }
            freya_compiler_emit_store_path(compiler, stmt, steps,
                                           step_count, root_slot);
        }
        freya_compiler_scope_leave(compiler, mark, stmt->span);
        return;
    }
    /* Compound assignment evaluates each index expression exactly
       once, left to right, into hidden locals; then the right side;
       then the current target value is loaded through the saved
       path, combined, and stored back through the same path. */
    {
        size_t mark = compiler->local_count;
        size_t index_slots[FREYA_MAX_PATH_STEPS];
        size_t rhs_slot;
        freya_compiler_scope_enter(compiler);
        for (i = 0; i < step_count; i++) {
            index_slots[i] = 0;
            if (steps[i].is_index) {
                freya_compiler_compile_expr(compiler, steps[i].index);
                index_slots[i] = freya_compiler_declare_local(compiler, NULL);
                freya_compiler_emit_store_local(compiler, index_slots[i], stmt->span);
            }
        }
        freya_compiler_compile_expr(compiler, stmt->expr);
        rhs_slot = freya_compiler_declare_local(compiler, NULL);
        freya_compiler_emit_store_local(compiler, rhs_slot, stmt->span);
        /* Load the current target value through the saved path.
           The index values already sit in hidden locals, so the
           borrowed walk observes exactly what the load-then-step
           sequence observed, bounds span included. */
        for (i = 0; i < step_count; i++) {
            if (steps[i].is_index) {
                freya_compiler_emit_load_local(
                    compiler, index_slots[i], stmt->span);
            }
        }
        freya_compiler_emit_path_op(compiler,
                                    FREYA_OPCODE_LOAD_PATH,
                                    stmt->span, steps, step_count,
                                    root_slot);
        freya_compiler_emit_load_local(compiler, rhs_slot, stmt->span);
        if (stmt->op == FREYA_OP_ADD &&
            stmt->target->type->kind == FREYA_TYPE_STRING &&
            stmt->expr->type->kind == FREYA_TYPE_CHARACTER) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_TO_STRING_CHARACTER, stmt->span);
        }
        if (stmt->trait_name != NULL &&
            stmt->resolved_name != NULL) {
            freya_compiler_emit_trait_call(compiler, stmt->resolved_name, 2,
                            stmt->span);
        } else {
            freya_compiler_emit_op(compiler,
                    freya_compiler_binary_opcode(stmt->op, stmt->target->type,
                                  stmt->expr->type),
                    stmt->span);
        }
        if (step_count == 0) {
            freya_compiler_emit_store_local(compiler, root_slot, stmt->span);
        } else {
            for (i = 0; i < step_count; i++) {
                if (steps[i].is_index) {
                    freya_compiler_emit_load_local(compiler, index_slots[i], stmt->span);
                }
            }
            freya_compiler_emit_store_path(compiler, stmt, steps, step_count, root_slot);
        }
        freya_compiler_scope_leave(compiler, mark, stmt->span);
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
    loop->defer_mark = compiler->defer_depth;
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
        freya_compiler_patch_jump(compiler, loop->break_jumps[i]);
    }
    free(loop->break_jumps);
    free(loop->continue_jumps);
}


/* A wider value binding out of a private hidden local - a
   destructuring tuple the initializer compiled to a value, a
   select result tuple only the chosen arm reads, an iterator
   option only this iteration reads - moves with TAKE_PATH
   instead of copying, the same proof as a pattern binding:
   the hidden local owns the field or payload slots outright,
   no other binding names the same place, and a place reached
   through a reference or capture cell at runtime keeps the
   retained copy inside TAKE_PATH itself. A reference binding
   keeps its place load. */
static FreyaOpcode binding_load_opcode(const FreyaIrType *type,
                                       int is_reference,
                                       int private_value) {
    if (is_reference) {
        return FREYA_OPCODE_LOAD_REFERENCE_PATH;
    }
    if (private_value && freya_compiler_wider_binding_type(type)) {
        return FREYA_OPCODE_TAKE_PATH;
    }
    return FREYA_OPCODE_LOAD_PATH;
}

/* Binds one iterator option payload into the loop variable:
   a wider value element moves out of the private option
   local; every other element keeps the payload load. */
static void emit_for_payload_binding(Compiler *compiler,
                                     FreyaIrStmt *stmt,
                                     size_t option_slot,
                                     size_t variable_slot) {
    if (!stmt->is_reference &&
        freya_compiler_wider_binding_type(stmt->declared)) {
        PathStep step;
        step.is_index = 0;
        step.kind = 2;
        step.field = 0;
        step.index = NULL;
        freya_compiler_emit_path_op(compiler,
                                    FREYA_OPCODE_TAKE_PATH,
                                    stmt->span, &step, 1,
                                    option_slot);
    } else {
        freya_compiler_emit_load_local(compiler, option_slot,
                                      stmt->span);
        freya_compiler_emit_op(compiler,
                               FREYA_OPCODE_ENUM_PAYLOAD,
                               stmt->span);
    }
    freya_compiler_emit_store_local(compiler, variable_slot,
                                    stmt->span);
}

/* Select: evaluate every case operand once, in source order,
   into the descriptor arguments of the select primitive (kind,
   channel, value or duration, result enum index per case).
   The primitive returns a tuple of the chosen case index and
   its result value; dispatch compares the index and binds the
   result in the chosen arm only. Inside an async function the
   async primitive suspends the task instead of blocking the
   thread. */
static void compile_select(Compiler *compiler, FreyaIrStmt *stmt) {
    size_t mark = compiler->local_count;
    size_t result_slot;
    size_t *end_jumps;
    size_t end_count = 0;
    size_t i;
    freya_compiler_scope_enter(compiler);
    for (i = 0; i < stmt->select_arms.count; i++) {
        FreyaIrSelectArm *arm = (FreyaIrSelectArm *)freya_vec_get(
            &stmt->select_arms, i);
        size_t enum_index = 0xFFFFu;
        freya_compiler_emit_constant(
            compiler, freya_value_integer((int64_t)arm->kind),
            arm->span);
        if (arm->channel != NULL) {
            freya_compiler_compile_expr(compiler, arm->channel);
        } else {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_VOID,
                                   arm->span);
        }
        if (arm->value != NULL) {
            freya_compiler_compile_expr(compiler, arm->value);
        } else {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_VOID,
                                   arm->span);
        }
        if (arm->kind == FREYA_SELECT_RECV &&
            arm->binding_type != NULL &&
            arm->binding_type->struct_name != NULL) {
            int found = freya_compiler_find_enum_index(
                compiler, arm->binding_type->struct_name);
            if (found >= 0) {
                enum_index = (size_t)found;
            }
        }
        freya_compiler_emit_constant(
            compiler, freya_value_integer((int64_t)enum_index),
            arm->span);
    }
    freya_compiler_emit_op(compiler, FREYA_OPCODE_CALL_STD,
                           stmt->span);
    freya_compiler_emit_byte(
        compiler,
        (uint8_t)(compiler->current_is_async
                      ? FREYA_STD_SELECT_ASYNC
                      : FREYA_STD_SELECT),
        stmt->span);
    freya_compiler_emit_byte(
        compiler, (uint8_t)(stmt->select_arms.count * 4),
        stmt->span);
    freya_compiler_emit_u16(compiler, 0xFFFFu, stmt->span);
    if (compiler->current_is_async) {
        freya_compiler_emit_op(compiler, FREYA_OPCODE_AWAIT,
                               stmt->span);
    }
    result_slot = freya_compiler_declare_local(compiler, NULL);
    freya_compiler_emit_store_local(compiler, result_slot,
                                    stmt->span);
    end_jumps = (size_t *)freya_xrealloc(
        NULL, (stmt->select_arms.count == 0
                   ? 1
                   : stmt->select_arms.count) *
                  sizeof *end_jumps);
    for (i = 0; i < stmt->select_arms.count; i++) {
        FreyaIrSelectArm *arm = (FreyaIrSelectArm *)freya_vec_get(
            &stmt->select_arms, i);
        size_t arm_mark;
        size_t fail_jump;
        {
            PathStep step;
            step.is_index = 0;
            step.kind = 0;
            step.field = 0;
            step.index = NULL;
            freya_compiler_emit_path_op(
                compiler, FREYA_OPCODE_LOAD_PATH, arm->span,
                &step, 1, result_slot);
        }
        freya_compiler_emit_constant(
            compiler, freya_value_integer((int64_t)i), arm->span);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_INTEGER,
                               arm->span);
        fail_jump = freya_compiler_emit_jump(
            compiler, FREYA_OPCODE_JUMP_IF_FALSE, arm->span);
        arm_mark = compiler->local_count;
        freya_compiler_scope_enter(compiler);
        if (arm->binding != NULL) {
            size_t slot = freya_compiler_declare_local(
                compiler, arm->binding);
            {
                PathStep step;
                step.is_index = 0;
                step.kind = 0;
                step.field = 1;
                step.index = NULL;
                freya_compiler_emit_path_op(
                    compiler,
                    binding_load_opcode(arm->binding_type,
                                        arm->binding_is_reference,
                                        1),
                    arm->span, &step, 1, result_slot);
            }
            if (arm->binding_is_mutable &&
                arm->binding_is_captured) {
                freya_compiler_emit_op(compiler,
                                       FREYA_OPCODE_MAKE_CELL,
                                       arm->span);
            }
            freya_compiler_emit_store_local(compiler, slot,
                                            arm->span);
        }
        freya_compiler_compile_block(compiler, &arm->body);
        {
            size_t arm_end_ip = compiler->chunk->count;
            size_t j;
            for (j = arm_mark; j < compiler->local_count; j++) {
                freya_compiler_close_debug_local(
                    compiler, &compiler->locals[j], arm_end_ip);
            }
        }
        freya_compiler_emit_releases_from(compiler, arm_mark,
                                          arm->span);
        if (i + 1 < stmt->select_arms.count) {
            end_jumps[end_count++] = freya_compiler_emit_jump(
                compiler, FREYA_OPCODE_JUMP, arm->span);
        }
        freya_compiler_patch_jump(compiler, fail_jump);
        {
            size_t j;
            for (j = arm_mark; j < compiler->local_count; j++) {
                compiler->locals[j].active = 0;
            }
            freya_compiler_locals_truncate(compiler, arm_mark);
            compiler->scope_depth--;
            compiler->next_slot =
                arm_mark == 0
                    ? 0
                    : compiler->locals[arm_mark - 1].slot + 1;
        }
    }
    for (i = 0; i < end_count; i++) {
        freya_compiler_patch_jump(compiler, end_jumps[i]);
    }
    free(end_jumps);
    freya_compiler_scope_leave(compiler, mark, stmt->span);
}

static void compile_stmt(Compiler *compiler, FreyaIrStmt *stmt) {
    size_t i;
    switch (stmt->kind) {
    case FREYA_STMT_VARIABLE: {
        size_t slot;
        if (stmt->bindings.count > 0) {
            size_t hidden;
            size_t b;
            freya_compiler_compile_expr(compiler, stmt->expr);
            hidden = freya_compiler_declare_local(compiler, NULL);
            freya_compiler_emit_store_local(compiler, hidden, stmt->span);
            for (b = 0; b < stmt->bindings.count; b++) {
                FreyaIrBinding *binding =
                    (FreyaIrBinding *)freya_vec_get(&stmt->bindings, b);
                size_t binding_slot;
                if (binding->name == NULL) {
                    continue;
                }
                if (binding->is_reference) {
                    PathStep step;
                    step.is_index = 0;
                    step.kind = 0;
                    step.field = b;
                    step.index = NULL;
                    freya_compiler_emit_path_op(
                        compiler,
                        FREYA_OPCODE_LOAD_REFERENCE_PATH,
                        stmt->span, &step, 1, hidden);
                    if (binding->is_mutable &&
                        binding->is_captured) {
                        freya_compiler_emit_op(
                            compiler, FREYA_OPCODE_MAKE_CELL,
                            stmt->span);
                    }
                } else {
                    PathStep step;
                    step.is_index = 0;
                    step.kind = 0;
                    step.field = b;
                    step.index = NULL;
                    freya_compiler_emit_path_op(
                        compiler,
                        binding_load_opcode(
                            binding->type, 0,
                            !stmt->expr->is_reference_context),
                        stmt->span, &step, 1, hidden);
                    if (binding->is_mutable && binding->is_captured) {
                        freya_compiler_emit_op(compiler, FREYA_OPCODE_MAKE_CELL, stmt->span);
                    }
                }
                binding_slot = freya_compiler_declare_local(compiler, binding->name);
                freya_compiler_emit_store_local(compiler, binding_slot, stmt->span);
            }
            break;
        }
        if (freya_compiler_decl_aliases(compiler, stmt)) {
            /* The borrow scan proved the rest of the block
               stable, so the binding aliases the place its
               initializer names: no load or store is
               emitted, the slot stays void, and each field
               read walks the place. A composed place longer
               than the alias cap - the root is itself an
               aliased binding deep inside a scrutinee -
               keeps the copying load below. */
            PathStep steps[FREYA_MAX_PATH_STEPS];
            size_t root_slot;
            size_t step_count = freya_compiler_collect_path_expr(
                compiler, stmt->expr, steps, &root_slot);
            if (step_count <= FREYA_MAX_ALIAS_STEPS) {
                freya_compiler_declare_alias_local(
                    compiler, stmt->name, root_slot, steps,
                    step_count);
                break;
            }
        }
        if (stmt->is_mutable && !stmt->is_reference &&
            stmt->expr->kind == FREYA_EXPR_LAMBDA) {
            slot = freya_compiler_declare_local(compiler, stmt->name);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_VOID, stmt->span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_MAKE_CELL, stmt->span);
            freya_compiler_emit_store_local(compiler, slot, stmt->span);
            freya_compiler_compile_expr(compiler, stmt->expr);
            freya_compiler_emit_store_local(compiler, slot, stmt->span);
        } else {
            freya_compiler_compile_expr(compiler, stmt->expr);
            if (stmt->is_mutable && stmt->is_captured) {
                freya_compiler_emit_op(compiler, FREYA_OPCODE_MAKE_CELL, stmt->span);
            }
            slot = freya_compiler_declare_local(compiler, stmt->name);
            freya_compiler_emit_store_local(compiler, slot, stmt->span);
        }
        break;
    }
    case FREYA_STMT_ASSIGN:
        compile_assign(compiler, stmt);
        break;
    case FREYA_STMT_EXPR:
        freya_compiler_compile_expr(compiler, stmt->expr);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_POP, stmt->span);
        break;
    case FREYA_STMT_DEFER: {
        /* The operand is the local-slot watermark at
           registration: locals declared after the defer are
           released, in reverse declaration order, before the
           cleanup runs, in destruction order. */
        size_t watermark = compiler->next_slot;
        freya_compiler_compile_expr(compiler, stmt->expr);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_DEFER_PUSH,
                               stmt->span);
        freya_compiler_emit_u16(compiler, watermark, stmt->span);
        compiler->defer_depth++;
        break;
    }
    case FREYA_STMT_USING: {
        size_t mark = compiler->local_count;
        size_t slot;
        freya_compiler_scope_enter(compiler);
        freya_compiler_compile_expr(compiler, stmt->expr);
        if (stmt->is_mutable && stmt->is_captured) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_MAKE_CELL,
                                   stmt->span);
        }
        slot = freya_compiler_declare_local(compiler, stmt->name);
        freya_compiler_emit_store_local(compiler, slot, stmt->span);
        freya_compiler_compile_expr(compiler, stmt->target);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_DEFER_PUSH,
                               stmt->span);
        /* The resource local is declared before the close
           defer, so it is released after the close runs; body
           locals declared later release before it. */
        freya_compiler_emit_u16(compiler, slot + 1, stmt->span);
        compiler->defer_depth++;
        freya_compiler_compile_block(compiler, &stmt->body);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_DEFER_RUN,
                               stmt->span);
        freya_compiler_emit_u16(compiler, 1, stmt->span);
        compiler->defer_depth--;
        freya_compiler_scope_leave(compiler, mark, stmt->span);
        break;
    }
    case FREYA_STMT_IF: {
        size_t *end_jumps = NULL;
        size_t end_count = 0;
        size_t end_capacity = 0;
        for (i = 0; i < stmt->branches.count; i++) {
            FreyaIrBranch *branch =
                (FreyaIrBranch *)freya_vec_get(&stmt->branches, i);
            size_t next_jump = (size_t)-1;
            size_t mark;
            if (branch->condition != NULL) {
                freya_compiler_compile_expr(compiler, branch->condition);
                next_jump = freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE,
                                      stmt->span);
            }
            mark = compiler->local_count;
            freya_compiler_scope_enter(compiler);
            freya_compiler_compile_block(compiler, &branch->body);
            freya_compiler_scope_leave(compiler, mark, stmt->span);
            if (i + 1 < stmt->branches.count) {
                record_jump(&end_jumps, &end_count, &end_capacity,
                            freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP, stmt->span));
            }
            if (next_jump != (size_t)-1) {
                freya_compiler_patch_jump(compiler, next_jump);
            }
        }
        for (i = 0; i < end_count; i++) {
            freya_compiler_patch_jump(compiler, end_jumps[i]);
        }
        free(end_jumps);
        break;
    }
    case FREYA_STMT_WHILE: {
        size_t loop_start = compiler->chunk->count;
        size_t exit_jump;
        size_t mark = compiler->local_count;
        Loop *loop;
        freya_compiler_compile_expr(compiler, stmt->expr);
        exit_jump = freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE, stmt->span);
        loop = push_loop(compiler, mark, mark);
        loop->continue_target = loop_start;
        freya_compiler_scope_enter(compiler);
        freya_compiler_compile_block(compiler, &stmt->body);
        freya_compiler_scope_leave(compiler, mark, stmt->span);
        freya_compiler_patch_jump_to(compiler,
                      freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP, stmt->span),
                      loop_start);
        freya_compiler_patch_jump(compiler, exit_jump);
        pop_loop(compiler);
        break;
    }
    case FREYA_STMT_FOR: {
        size_t mark = compiler->local_count;
        size_t iterable_slot;
        size_t variable_slot;
        size_t loop_start;
        size_t exit_jump = (size_t)-1;
        size_t exit_jump2 = (size_t)-1;
        Loop *loop;
        PlaceReceiver *place = NULL;
        freya_compiler_scope_enter(compiler);
        if (stmt->iterable_kind == FREYA_ITERABLE_USER &&
            stmt->expr->kind == FREYA_EXPR_NAME &&
            freya_compiler_resolve_local(compiler, stmt->expr->text, &iterable_slot)) {
            /* A named iterator advances in place through mutable variable self
               write-back; the loop does not own the variable. */
        } else if (stmt->iterable_kind == FREYA_ITERABLE_USER &&
                   stmt->expr->receiver_is_place &&
                   (place = freya_compiler_place_prepare(
                        compiler, stmt->expr, stmt->span)) !=
                       NULL) {
            /* A place iterator: the index and key operands
               evaluate once here, the place reloads into
               the hidden local before each next call, and
               the advanced iterator stores back into the
               place right after it, before the loop
               variable binds and before the None exit, so
               BREAK, CONTINUE, RETURN, and a body error
               each observe every advance exactly once. */
            iterable_slot = place->hidden;
        } else if (stmt->iterable_kind == FREYA_ITERABLE_USER &&
                   stmt->expr->receiver_is_reference) {
            /* A reference field iterator: the hidden local
               holds its cell, and each next call writes
               back through the cell, as a mutable-self
               method receiver through the field does. */
            freya_compiler_compile_expr(compiler, stmt->expr);
            iterable_slot =
                freya_compiler_declare_local(compiler, NULL);
            freya_compiler_emit_store_local(
                compiler, iterable_slot, stmt->span);
        } else if (stmt->iterable_kind == FREYA_ITERABLE_RANGE &&
                   stmt->expr->kind == FREYA_EXPR_RANGE) {
            /* Range literal: bounds compile directly to scalar
               locals below, keeping the loop JIT-eligible. */
            iterable_slot = (size_t)-1;
        } else if (stmt->iterable_kind == FREYA_ITERABLE_ADAPTER ||
                   stmt->iterable_kind == FREYA_ITERABLE_DYNAMIC) {
            if (stmt->iterable_kind == FREYA_ITERABLE_DYNAMIC) {
                stmt->expr->variant_index = stmt->dynamic_slot;
                freya_compiler_compile_iterable(compiler, stmt->expr, stmt->expr);
            } else {
                freya_compiler_compile_expr(compiler, stmt->expr);
            }
            iterable_slot = freya_compiler_declare_local(compiler, NULL);
            freya_compiler_emit_store_local(compiler, iterable_slot, stmt->span);
        } else if (stmt->iterable_kind == FREYA_ITERABLE_ARRAY &&
                   (stmt->expr->type->kind == FREYA_TYPE_MAP ||
                    stmt->expr->type->kind == FREYA_TYPE_SET)) {
            /* Snapshot entries or elements at loop start. */
            freya_compiler_compile_expr(compiler, stmt->expr);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_CALL_CORE_METHOD,
                    stmt->span);
            freya_compiler_emit_u16(compiler,
                     stmt->expr->type->kind == FREYA_TYPE_MAP
                         ? FREYA_CORE_MAP_ENTRIES
                         : FREYA_CORE_SET_ELEMENTS,
                     stmt->span);
            freya_compiler_emit_u16(compiler, 1, stmt->span);
            freya_compiler_emit_u16(compiler, 0xFFFFu, stmt->span);
            freya_compiler_emit_u16(compiler, 0, stmt->span);
            iterable_slot = freya_compiler_declare_local(compiler, NULL);
            freya_compiler_emit_store_local(compiler, iterable_slot, stmt->span);
        } else if (stmt->iterable_kind == FREYA_ITERABLE_STRING) {
            /* Codepoint iteration through the iterator state, so a
               string loop is O(n), not an index scan per element. */
            freya_compiler_compile_iterable(compiler, stmt->expr, stmt->expr);
            iterable_slot = freya_compiler_declare_local(compiler, NULL);
            freya_compiler_emit_store_local(compiler, iterable_slot, stmt->span);
        } else {
            freya_compiler_compile_expr(compiler, stmt->expr);
            iterable_slot = freya_compiler_declare_local(compiler, NULL);
            freya_compiler_emit_store_local(compiler, iterable_slot, stmt->span);
        }
        if (stmt->iterable_kind == FREYA_ITERABLE_ARRAY) {
            /* Snapshot the length once; elements are read live, so
               assigning an element during iteration is visible to
               later iterations. The iterable value itself is held
               by the hidden local for the whole loop. */
            size_t index_slot;
            size_t length_slot;
            freya_compiler_emit_constant(compiler, freya_value_integer(0), stmt->span);
            index_slot = freya_compiler_declare_local(compiler, NULL);
            freya_compiler_emit_store_local(compiler, index_slot, stmt->span);
            freya_compiler_emit_load_local(compiler, iterable_slot, stmt->span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_CALL_BUILTIN, stmt->span);
            freya_compiler_emit_byte(compiler, (uint8_t)FREYA_BUILTIN_LEN, stmt->span);
            freya_compiler_emit_byte(compiler, 1, stmt->span);
            length_slot = freya_compiler_declare_local(compiler, NULL);
            freya_compiler_emit_store_local(compiler, length_slot, stmt->span);
            variable_slot = freya_compiler_declare_local(compiler, stmt->name);
            loop_start = compiler->chunk->count;
            freya_compiler_emit_load_local(compiler, index_slot, stmt->span);
            freya_compiler_emit_load_local(compiler, length_slot, stmt->span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_LT_INTEGER, stmt->span);
            exit_jump =
                freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE, stmt->span);
            if (stmt->is_reference) {
                PathStep step;
                step.is_index = 1;
                step.kind = 1;
                step.field = 0;
                step.index = NULL;
                freya_compiler_emit_load_local(compiler, index_slot, stmt->span);
                freya_compiler_emit_path_op(
                    compiler, FREYA_OPCODE_LOAD_REFERENCE_PATH,
                    stmt->span, &step, 1, iterable_slot);
                if (stmt->is_mutable && stmt->is_captured) {
                    freya_compiler_emit_op(
                        compiler, FREYA_OPCODE_MAKE_CELL,
                        stmt->span);
                }
            } else {
                freya_compiler_emit_load_local(compiler, iterable_slot, stmt->span);
                freya_compiler_emit_load_local(compiler, index_slot, stmt->span);
                freya_compiler_emit_op(compiler, FREYA_OPCODE_INDEX_LOAD, stmt->span);
            }
            freya_compiler_emit_store_local(compiler, variable_slot, stmt->span);
            loop = push_loop(compiler, compiler->local_count, mark);
            {
                size_t body_mark = compiler->local_count;
                freya_compiler_scope_enter(compiler);
                freya_compiler_compile_block(compiler, &stmt->body);
                freya_compiler_scope_leave(compiler, body_mark, stmt->span);
            }
            loop = &compiler->loops[compiler->loop_count - 1];
            for (i = 0; i < loop->continue_count; i++) {
                freya_compiler_patch_jump(compiler, loop->continue_jumps[i]);
            }
            loop->continue_count = 0;
            freya_compiler_emit_op(compiler, FREYA_OPCODE_INC_LOCAL, stmt->span);
            freya_compiler_emit_u16(compiler, index_slot, stmt->span);
            freya_compiler_patch_jump_to(compiler,
                          freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP, stmt->span),
                          loop_start);
        } else if (stmt->iterable_kind == FREYA_ITERABLE_RANGE) {
            size_t current_slot;
            size_t end_slot;
            size_t inclusive_slot;
            size_t body_jump;
            if (iterable_slot == (size_t)-1) {
                freya_compiler_compile_expr(compiler, stmt->expr->left);
                current_slot = freya_compiler_declare_local(compiler, NULL);
                freya_compiler_emit_store_local(compiler, current_slot, stmt->span);
                freya_compiler_compile_expr(compiler, stmt->expr->right);
                end_slot = freya_compiler_declare_local(compiler, NULL);
                freya_compiler_emit_store_local(compiler, end_slot, stmt->span);
                freya_compiler_emit_op(compiler,
                        stmt->expr->inclusive ? FREYA_OPCODE_TRUE
                                              : FREYA_OPCODE_FALSE,
                        stmt->span);
                inclusive_slot = freya_compiler_declare_local(compiler, NULL);
                freya_compiler_emit_store_local(compiler, inclusive_slot, stmt->span);
            } else {
                freya_compiler_emit_load_local(compiler, iterable_slot, stmt->span);
                freya_compiler_emit_op(compiler, FREYA_OPCODE_RANGE_START, stmt->span);
                current_slot = freya_compiler_declare_local(compiler, NULL);
                freya_compiler_emit_store_local(compiler, current_slot, stmt->span);
                freya_compiler_emit_load_local(compiler, iterable_slot, stmt->span);
                freya_compiler_emit_op(compiler, FREYA_OPCODE_RANGE_END, stmt->span);
                end_slot = freya_compiler_declare_local(compiler, NULL);
                freya_compiler_emit_store_local(compiler, end_slot, stmt->span);
                freya_compiler_emit_load_local(compiler, iterable_slot, stmt->span);
                freya_compiler_emit_op(compiler, FREYA_OPCODE_RANGE_INCLUSIVE,
                        stmt->span);
                inclusive_slot = freya_compiler_declare_local(compiler, NULL);
                freya_compiler_emit_store_local(compiler, inclusive_slot, stmt->span);
            }
            variable_slot = freya_compiler_declare_local(compiler, stmt->name);
            loop_start = compiler->chunk->count;
            if (iterable_slot == (size_t)-1 && !stmt->expr->inclusive) {
                /* Half-open range literal: plain scalar loop, the
                   JIT-eligible shape. */
                freya_compiler_emit_load_local(compiler, current_slot, stmt->span);
                freya_compiler_emit_load_local(compiler, end_slot, stmt->span);
                freya_compiler_emit_op(compiler, FREYA_OPCODE_LT_INTEGER, stmt->span);
                exit_jump = freya_compiler_emit_jump(compiler,
                                      FREYA_OPCODE_JUMP_IF_FALSE,
                                      stmt->span);
                freya_compiler_emit_load_local(compiler, current_slot, stmt->span);
                freya_compiler_emit_store_local(compiler, variable_slot, stmt->span);
                loop = push_loop(compiler, compiler->local_count, mark);
                {
                    size_t body_mark = compiler->local_count;
                    freya_compiler_scope_enter(compiler);
                    freya_compiler_compile_block(compiler, &stmt->body);
                    freya_compiler_scope_leave(compiler, body_mark, stmt->span);
                }
                loop = &compiler->loops[compiler->loop_count - 1];
                for (i = 0; i < loop->continue_count; i++) {
                    freya_compiler_patch_jump(compiler, loop->continue_jumps[i]);
                }
                loop->continue_count = 0;
                freya_compiler_emit_op(compiler, FREYA_OPCODE_INC_LOCAL, stmt->span);
                freya_compiler_emit_u16(compiler, current_slot, stmt->span);
                freya_compiler_patch_jump_to(compiler,
                              freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP,
                                        stmt->span),
                              loop_start);
                freya_compiler_patch_jump(compiler, exit_jump);
                exit_jump = (size_t)-1;
                pop_loop(compiler);
                freya_compiler_scope_leave(compiler, mark, stmt->span);
                break;
            }
            freya_compiler_emit_load_local(compiler, current_slot, stmt->span);
            freya_compiler_emit_load_local(compiler, end_slot, stmt->span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_LT_INTEGER, stmt->span);
            body_jump = freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP_IF_TRUE_KEEP,
                                  stmt->span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_POP, stmt->span);
            freya_compiler_emit_load_local(compiler, inclusive_slot, stmt->span);
            exit_jump =
                freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE, stmt->span);
            freya_compiler_emit_load_local(compiler, current_slot, stmt->span);
            freya_compiler_emit_load_local(compiler, end_slot, stmt->span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_INTEGER, stmt->span);
            exit_jump2 =
                freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE, stmt->span);
            {
                size_t enter_jump =
                    freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP, stmt->span);
                freya_compiler_patch_jump(compiler, body_jump);
                freya_compiler_emit_op(compiler, FREYA_OPCODE_POP, stmt->span);
                freya_compiler_patch_jump(compiler, enter_jump);
            }
            freya_compiler_emit_load_local(compiler, current_slot, stmt->span);
            freya_compiler_emit_store_local(compiler, variable_slot, stmt->span);
            loop = push_loop(compiler, compiler->local_count, mark);
            {
                size_t body_mark = compiler->local_count;
                freya_compiler_scope_enter(compiler);
                freya_compiler_compile_block(compiler, &stmt->body);
                freya_compiler_scope_leave(compiler, body_mark, stmt->span);
            }
            loop = &compiler->loops[compiler->loop_count - 1];
            for (i = 0; i < loop->continue_count; i++) {
                freya_compiler_patch_jump(compiler, loop->continue_jumps[i]);
            }
            loop->continue_count = 0;
            /* An inclusive range ending at INT64_MAX stops instead
               of overflowing the counter. */
            freya_compiler_emit_load_local(compiler, current_slot, stmt->span);
            freya_compiler_emit_load_local(compiler, end_slot, stmt->span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_INTEGER, stmt->span);
            {
                size_t done_jump = freya_compiler_emit_jump(
                    compiler, FREYA_OPCODE_JUMP_IF_FALSE, stmt->span);
                size_t break_jump;
                /* current == end: only reachable for inclusive. */
                freya_compiler_emit_load_local(compiler, inclusive_slot, stmt->span);
                break_jump = freya_compiler_emit_jump(compiler,
                                       FREYA_OPCODE_JUMP_IF_TRUE_KEEP,
                                       stmt->span);
                freya_compiler_emit_op(compiler, FREYA_OPCODE_POP, stmt->span);
                freya_compiler_patch_jump(compiler, done_jump);
                freya_compiler_emit_op(compiler, FREYA_OPCODE_INC_LOCAL, stmt->span);
                freya_compiler_emit_u16(compiler, current_slot, stmt->span);
                freya_compiler_patch_jump_to(
                    compiler,
                    freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP, stmt->span),
                    loop_start);
                freya_compiler_patch_jump(compiler, break_jump);
                freya_compiler_emit_op(compiler, FREYA_OPCODE_POP, stmt->span);
            }
        } else if (stmt->iterable_kind == FREYA_ITERABLE_ADAPTER ||
                   stmt->iterable_kind == FREYA_ITERABLE_DYNAMIC ||
                   stmt->iterable_kind == FREYA_ITERABLE_STRING) {
            size_t option_slot;
            int option_index = freya_compiler_find_enum_index(
                compiler, stmt->declared != NULL ? "Maybe" : "Maybe");
            /* The concrete Maybe OF elem instantiation is requested by
               the adapter expression type; find it by mangled name. */
            {
                char buffer[512];
                FreyaIrType option_type;
                memset(&option_type, 0, sizeof option_type);
                option_type.kind = FREYA_TYPE_ENUM;
                option_type.struct_name = "Maybe";
                freya_vec_init(&option_type.type_args, sizeof(FreyaIrType *));
                freya_vec_init(&option_type.params, sizeof(FreyaIrType *));
                FREYA_VEC_PUSH(compiler->arena, &option_type.type_args,
                               FreyaIrType *, stmt->declared);
                freya_ir_type_mangled_name(&option_type, buffer, sizeof buffer);
                option_index = freya_compiler_find_enum_index(compiler, buffer);
            }
            freya_compiler_emit_op(compiler, FREYA_OPCODE_VOID, stmt->span);
            option_slot = freya_compiler_declare_local(compiler, NULL);
            freya_compiler_emit_store_local(compiler, option_slot, stmt->span);
            variable_slot = freya_compiler_declare_local(compiler, stmt->name);
            loop_start = compiler->chunk->count;
            freya_compiler_emit_load_local(compiler, iterable_slot, stmt->span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_ITER_NEXT, stmt->span);
            freya_compiler_emit_u16(compiler,
                     option_index >= 0 ? (size_t)option_index : 0,
                     stmt->span);
            freya_compiler_emit_store_local(compiler, option_slot, stmt->span);
            freya_compiler_emit_enum_tag_local(compiler,
                                               option_slot,
                                               stmt->span);
            freya_compiler_emit_constant(compiler, freya_value_integer(1), stmt->span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_INTEGER, stmt->span);
            exit_jump = freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP_IF_TRUE_KEEP,
                                  stmt->span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_POP, stmt->span);
            emit_for_payload_binding(compiler, stmt, option_slot,
                                     variable_slot);
            loop = push_loop(compiler, compiler->local_count, mark);
            {
                size_t body_mark = compiler->local_count;
                freya_compiler_scope_enter(compiler);
                freya_compiler_compile_block(compiler, &stmt->body);
                freya_compiler_scope_leave(compiler, body_mark, stmt->span);
            }
            loop = &compiler->loops[compiler->loop_count - 1];
            for (i = 0; i < loop->continue_count; i++) {
                freya_compiler_patch_jump(compiler, loop->continue_jumps[i]);
            }
            loop->continue_count = 0;
            freya_compiler_patch_jump_to(compiler,
                          freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP, stmt->span),
                          loop_start);
            freya_compiler_patch_jump(compiler, exit_jump);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_POP, stmt->span);
            exit_jump = (size_t)-1;
        } else {
            /* User-defined iterator: call next each iteration; None
               ends the loop, Some binds the payload. */
            size_t option_slot;
            int function_index =
                freya_compiler_find_function_index(compiler, stmt->resolved_name);
            int option_index = freya_compiler_find_enum_index(compiler, "Maybe");
            size_t none_variant = 1;
            if (option_index >= 0) {
                const FreyaIrEnumDecl *option =
                    compiler->compiled->enums[option_index];
                size_t v;
                for (v = 0; v < option->variants.count; v++) {
                    const FreyaIrEnumVariant *variant =
                        (const FreyaIrEnumVariant *)freya_vec_get(
                            &option->variants, v);
                    if (strcmp(variant->name, "None") == 0) {
                        none_variant = v;
                    }
                }
            }
            if (function_index < 0) {
                freya_compiler_error(compiler, stmt->span,
                    FREYA_DIAG_COMPILER_INTERNAL,
                              "unknown iterator next method");
                function_index = 0;
            }
            freya_compiler_emit_op(compiler, FREYA_OPCODE_VOID, stmt->span);
            option_slot = freya_compiler_declare_local(compiler, NULL);
            freya_compiler_emit_store_local(compiler, option_slot, stmt->span);
            variable_slot = freya_compiler_declare_local(compiler, stmt->name);
            loop_start = compiler->chunk->count;
            if (place != NULL) {
                freya_compiler_place_load(compiler, place,
                                          stmt->span);
            }
            freya_compiler_emit_load_local(compiler, iterable_slot, stmt->span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_CALL_METHOD, stmt->span);
            freya_compiler_emit_u16(compiler, (size_t)function_index, stmt->span);
            freya_compiler_emit_u16(compiler, 1, stmt->span);
            freya_compiler_emit_u16(compiler, iterable_slot, stmt->span);
            freya_compiler_emit_store_local(compiler, option_slot, stmt->span);
            if (place != NULL) {
                freya_compiler_place_store(compiler, place,
                                           stmt->span);
            }
            freya_compiler_emit_enum_tag_local(compiler,
                                               option_slot,
                                               stmt->span);
            freya_compiler_emit_constant(compiler,
                          freya_value_integer((int64_t)none_variant),
                          stmt->span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_INTEGER, stmt->span);
            exit_jump =
                freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP_IF_TRUE_KEEP,
                          stmt->span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_POP, stmt->span);
            emit_for_payload_binding(compiler, stmt, option_slot,
                                     variable_slot);
            loop = push_loop(compiler, compiler->local_count, mark);
            {
                size_t body_mark = compiler->local_count;
                freya_compiler_scope_enter(compiler);
                freya_compiler_compile_block(compiler, &stmt->body);
                freya_compiler_scope_leave(compiler, body_mark, stmt->span);
            }
            loop = &compiler->loops[compiler->loop_count - 1];
            for (i = 0; i < loop->continue_count; i++) {
                freya_compiler_patch_jump(compiler, loop->continue_jumps[i]);
            }
            loop->continue_count = 0;
            freya_compiler_patch_jump_to(compiler,
                          freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP, stmt->span),
                          loop_start);
            freya_compiler_patch_jump(compiler, exit_jump);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_POP, stmt->span);
            exit_jump = (size_t)-1;
        }
        if (exit_jump != (size_t)-1) {
            freya_compiler_patch_jump(compiler, exit_jump);
        }
        if (exit_jump2 != (size_t)-1) {
            freya_compiler_patch_jump(compiler, exit_jump2);
        }
        pop_loop(compiler);
        freya_compiler_scope_leave(compiler, mark, stmt->span);
        freya_compiler_place_free(place);
        break;
    }
    case FREYA_STMT_MATCH:
        freya_compiler_compile_match(compiler, stmt->expr, &stmt->arms, 0, stmt->span);
        break;
    case FREYA_STMT_SELECT:
        compile_select(compiler, stmt);
        break;
    case FREYA_STMT_BREAK: {
        Loop *loop = &compiler->loops[compiler->loop_count - 1];
        if (compiler->defer_depth > loop->defer_mark) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_DEFER_RUN,
                                   stmt->span);
            freya_compiler_emit_u16(
                compiler, compiler->defer_depth - loop->defer_mark,
                stmt->span);
        }
        freya_compiler_emit_releases_from(compiler, loop->break_locals_mark, stmt->span);
        record_jump(&loop->break_jumps, &loop->break_count,
                    &loop->break_capacity,
                    freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP, stmt->span));
        break;
    }
    case FREYA_STMT_CONTINUE: {
        Loop *loop = &compiler->loops[compiler->loop_count - 1];
        size_t offset;
        if (compiler->defer_depth > loop->defer_mark) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_DEFER_RUN,
                                   stmt->span);
            freya_compiler_emit_u16(
                compiler, compiler->defer_depth - loop->defer_mark,
                stmt->span);
        }
        freya_compiler_emit_releases_from(compiler, loop->locals_mark, stmt->span);
        offset = freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP, stmt->span);
        if (loop->continue_target != (size_t)-1) {
            freya_compiler_patch_jump_to(compiler, offset, loop->continue_target);
        } else {
            record_jump(&loop->continue_jumps, &loop->continue_count,
                        &loop->continue_capacity, offset);
        }
        break;
    }
    case FREYA_STMT_YIELD:
        freya_compiler_compile_expr(compiler, stmt->expr);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_YIELD, stmt->span);
        break;
    case FREYA_STMT_DO_NOTHING:
        break;
    case FREYA_STMT_RETURN:
        if (stmt->expr != NULL) {
            freya_compiler_compile_expr(compiler, stmt->expr);
        } else {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_VOID, stmt->span);
        }
        /* Cleanup runs before locals are released, with the
           return value preserved across it by DEFER_RUN. */
        if (compiler->defer_depth > 0) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_DEFER_RUN,
                                   stmt->span);
            freya_compiler_emit_u16(compiler, compiler->defer_depth,
                                    stmt->span);
        }
        /* A method keeps self (slot 0) alive for write-back; the
           VM releases it after copying it to the receiver. */
        freya_compiler_emit_releases_from(compiler,
                           compiler->current_is_method ? 1 : 0,
                           stmt->span);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_RETURN, stmt->span);
        break;
    }
}

void freya_compiler_compile_block(Compiler *compiler, const FreyaVec *body) {
    size_t i;
    size_t defer_mark = compiler->defer_depth;
    FreyaSpan span = body->count > 0
                         ? (*(FreyaIrStmt **)freya_vec_get(body, 0))->span
                         : freya_span_make(0, 0, 0, 0);
    for (i = 0; i < body->count; i++) {
        compile_stmt(compiler, *(FreyaIrStmt **)freya_vec_get(body, i));
    }
    /* Block-scope cleanup: defers registered in this block run
       here, last registered first. Exits that leave the block
       early (break, continue, return) emit their own run. */
    if (compiler->defer_depth > defer_mark) {
        freya_compiler_emit_op(compiler, FREYA_OPCODE_DEFER_RUN,
                               span);
        freya_compiler_emit_u16(
            compiler, compiler->defer_depth - defer_mark, span);
        compiler->defer_depth = defer_mark;
    }
}
