#include "compiler/internal.h"

#include "compiler/monomorphize.h"
#include "core/alloc.h"

#include <stdlib.h>
#include <string.h>

/* Expressions, patterns, match arms, and calls. */

void freya_compiler_emit_load_local(Compiler *compiler, size_t slot,
                            FreyaSpan span) {
    freya_compiler_emit_op(compiler, FREYA_OPCODE_LOAD_LOCAL, span);
    freya_compiler_emit_u16(compiler, slot, span);
}

void freya_compiler_emit_store_local(Compiler *compiler, size_t slot,
                             FreyaSpan span) {
    freya_compiler_emit_op(compiler, FREYA_OPCODE_STORE_LOCAL, span);
    freya_compiler_emit_u16(compiler, slot, span);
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
    freya_compiler_emit_load_local(compiler, scrutinee_slot, span);
    for (i = 0; i < step_count; i++) {
        if (steps[i].is_payload) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_ENUM_PAYLOAD, span);
        } else {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_FIELD_LOAD, span);
            freya_compiler_emit_u16(compiler, steps[i].field, span);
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
        freya_compiler_patch_jump(compiler, list->offsets[i]);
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
                                 const FreyaIrPattern *pattern,
                                 size_t scrutinee_slot,
                                 PatternStep *steps, size_t step_count,
                                 JumpList *fail_jumps, FreyaSpan span) {
    size_t i;
    if (step_count >= FREYA_MAX_PATTERN_DEPTH) {
        freya_compiler_error(compiler, span,
            FREYA_DIAG_CODEGEN_INTERNAL, "pattern is nested too deeply");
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
        freya_compiler_emit_op(compiler, FREYA_OPCODE_ENUM_TAG, span);
        freya_compiler_emit_constant(compiler,
                      freya_value_int((int64_t)pattern->variant_index),
                      span);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_INT, span);
        jump_list_push(fail_jumps,
                       freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE,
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
            freya_compiler_emit_constant(compiler,
                          pattern->literal_kind == FREYA_TYPE_F32
                              ? freya_value_f32(
                                    (float)pattern->float_value)
                              : freya_value_float(pattern->float_value),
                          span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_FLOAT, span);
            break;
        case FREYA_TYPE_U64:
            freya_compiler_emit_constant(compiler,
                          freya_value_u64(pattern->uint_value), span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_INT, span);
            break;
        case FREYA_TYPE_CHAR:
            freya_compiler_emit_constant(compiler,
                          freya_value_char((uint32_t)pattern->int_value),
                          span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_INT, span);
            break;
        case FREYA_TYPE_I32:
        case FREYA_TYPE_U32:
            freya_compiler_emit_constant(compiler,
                          freya_value_sized_int(pattern->literal_kind,
                                                pattern->int_value),
                          span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_INT, span);
            break;
        case FREYA_TYPE_BOOL:
            freya_compiler_emit_constant(compiler, freya_value_bool(pattern->bool_value),
                          span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_BOOL, span);
            break;
        case FREYA_TYPE_STRING:
            freya_compiler_emit_constant(
                compiler,
                freya_value_string(pattern->text, pattern->text_length),
                span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_STRING, span);
            break;
        default:
            freya_compiler_emit_constant(compiler, freya_value_int(pattern->int_value),
                          span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_INT, span);
            break;
        }
        jump_list_push(fail_jumps,
                       freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE,
                                 span));
        break;
    case FREYA_PATTERN_RANGE:
        if (pattern->has_lo) {
            emit_pattern_load(compiler, scrutinee_slot, steps,
                              step_count, span);
            freya_compiler_emit_constant(compiler,
                          freya_value_sized_int(pattern->literal_kind,
                                                pattern->lo),
                          span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_GE_INT, span);
            jump_list_push(fail_jumps,
                           freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE,
                                     span));
        }
        if (pattern->has_hi) {
            emit_pattern_load(compiler, scrutinee_slot, steps,
                              step_count, span);
            freya_compiler_emit_constant(compiler,
                          freya_value_sized_int(pattern->literal_kind,
                                                pattern->hi),
                          span);
            freya_compiler_emit_op(compiler,
                    pattern->inclusive ? FREYA_OPCODE_LE_INT
                                       : FREYA_OPCODE_LT_INT,
                    span);
            jump_list_push(fail_jumps,
                           freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE,
                                     span));
        }
        break;
    case FREYA_PATTERN_STRUCT:
        for (i = 0; i < pattern->fields.count; i++) {
            const FreyaIrPatternField *field =
                (const FreyaIrPatternField *)freya_vec_get(&pattern->fields,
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
                *(FreyaIrPattern *const *)freya_vec_get(&pattern->elems, i),
                scrutinee_slot, steps, step_count + 1, fail_jumps, span);
        }
        break;
    }
}

/* Stores every binding of a pattern whose tests have passed. */
static void compile_pattern_bindings(Compiler *compiler,
                                     const FreyaIrPattern *pattern,
                                     size_t scrutinee_slot,
                                     PatternStep *steps, size_t step_count,
                                     FreyaSpan span) {
    size_t i;
    if (step_count >= FREYA_MAX_PATTERN_DEPTH) {
        freya_compiler_error(compiler, span,
            FREYA_DIAG_CODEGEN_INTERNAL, "pattern is nested too deeply");
        return;
    }
    switch (pattern->kind) {
    case FREYA_PATTERN_BINDING:
    case FREYA_PATTERN_NAME: {
        size_t slot = freya_compiler_declare_local(compiler, pattern->name);
        emit_pattern_load(compiler, scrutinee_slot, steps, step_count,
                          span);
        freya_compiler_emit_store_local(compiler, slot, span);
        break;
    }
    case FREYA_PATTERN_AT: {
        size_t slot = freya_compiler_declare_local(compiler, pattern->name);
        emit_pattern_load(compiler, scrutinee_slot, steps, step_count,
                          span);
        freya_compiler_emit_store_local(compiler, slot, span);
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
            const FreyaIrPatternField *field =
                (const FreyaIrPatternField *)freya_vec_get(&pattern->fields,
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
                *(FreyaIrPattern *const *)freya_vec_get(&pattern->elems, i),
                scrutinee_slot, steps, step_count + 1, span);
        }
        break;
    default:
        break;
    }
}

void freya_compiler_compile_match(Compiler *compiler, FreyaIrExpr *scrutinee,
                          FreyaVec *arms, int is_expr, FreyaSpan span) {
    size_t mark = compiler->local_count;
    size_t scrutinee_slot;
    JumpList end_jumps = {NULL, 0, 0};
    size_t i;
    freya_compiler_scope_enter(compiler);
    freya_compiler_compile_expr(compiler, scrutinee);
    scrutinee_slot = freya_compiler_declare_local(compiler, NULL);
    freya_compiler_emit_store_local(compiler, scrutinee_slot, span);
    for (i = 0; i < arms->count; i++) {
        FreyaIrMatchArm *arm = (FreyaIrMatchArm *)freya_vec_get(arms, i);
        JumpList fail_jumps = {NULL, 0, 0};
        PatternStep steps[FREYA_MAX_PATTERN_DEPTH];
        size_t arm_mark;
        size_t guard_fail = (size_t)-1;
        compile_pattern_test(compiler, arm->pattern, scrutinee_slot,
                             steps, 0, &fail_jumps, span);
        arm_mark = compiler->local_count;
        freya_compiler_scope_enter(compiler);
        compile_pattern_bindings(compiler, arm->pattern, scrutinee_slot,
                                 steps, 0, span);
        if (arm->guard != NULL) {
            freya_compiler_compile_expr(compiler, arm->guard);
            guard_fail =
                freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE, span);
        }
        if (is_expr) {
            freya_compiler_compile_expr(compiler, arm->value);
        } else {
            freya_compiler_compile_block(compiler, &arm->body);
        }
        /* Arm bindings and arm-body locals leave scope here, not
           through freya_compiler_scope_leave; their debugger ranges end at the
           arm's last instruction, before the releases. */
        {
            size_t arm_end_ip = compiler->chunk->count;
            size_t j;
            for (j = arm_mark; j < compiler->local_count; j++) {
                freya_compiler_close_debug_local(compiler, &compiler->locals[j],
                                  arm_end_ip);
            }
        }
        freya_compiler_emit_releases_from(compiler, arm_mark, span);
        if (is_expr || i + 1 < arms->count) {
            jump_list_push(&end_jumps,
                           freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP, span));
        }
        if (guard_fail != (size_t)-1) {
            /* Guard failure releases the arm bindings, then falls
               through to the next arm. */
            freya_compiler_patch_jump(compiler, guard_fail);
            freya_compiler_emit_releases_from(compiler, arm_mark, span);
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
        freya_compiler_emit_op(compiler, FREYA_OPCODE_VOID, span);
    }
    jump_list_patch_all(compiler, &end_jumps);
    freya_compiler_scope_leave(compiler, mark, span);
}

FreyaOpcode freya_compiler_binary_opcode(FreyaOp op, const FreyaIrType *left_type,
                                 const FreyaIrType *right_type) {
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

static int is_iter_core_method(int method) {
    return method >= FREYA_CORE_ITER_MAP && method <= FREYA_CORE_ITER_FOLD;
}

void freya_compiler_compile_iterable(Compiler *compiler, FreyaIrExpr *expr,
                             FreyaIrExpr *owner) {
    FreyaIrType *type = expr->type;
    int kind;
    size_t aux = 0;
    if (type->kind == FREYA_TYPE_ITERATOR) {
        freya_compiler_compile_expr(compiler, expr);
        return;
    }
    if (type->kind == FREYA_TYPE_DYN) {
        /* dyn Iterator<T>: the iterator state pulls next through
           the vtable slot the checker recorded. */
        freya_compiler_compile_expr(compiler, expr);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_MAKE_ITERATOR, expr->span);
        freya_compiler_emit_byte(compiler, (uint8_t)FREYA_ITER_SOURCE_DYN, expr->span);
        freya_compiler_emit_u16(compiler, owner->variant_index, expr->span);
        return;
    }
    freya_compiler_compile_expr(compiler, expr);
    if (type->kind == FREYA_TYPE_MAP ||
        type->kind == FREYA_TYPE_SET) {
        /* Snapshot entries or elements at adapter creation;
           mutation during iteration does not affect it. */
        freya_compiler_emit_op(compiler, FREYA_OPCODE_CALL_CORE_METHOD, expr->span);
        freya_compiler_emit_u16(compiler,
                 type->kind == FREYA_TYPE_MAP
                     ? FREYA_CORE_MAP_ENTRIES
                     : FREYA_CORE_SET_ELEMENTS,
                 expr->span);
        freya_compiler_emit_u16(compiler, 1, expr->span);
        freya_compiler_emit_u16(compiler, 0xFFFFu, expr->span);
        freya_compiler_emit_u16(compiler, 0, expr->span);
        kind = FREYA_ITER_SOURCE_ARRAY;
    } else if (type->kind == FREYA_TYPE_ARRAY) {
        kind = FREYA_ITER_SOURCE_ARRAY;
    } else if (type->kind == FREYA_TYPE_STRING) {
        kind = FREYA_ITER_SOURCE_STRING;
    } else if (type->kind == FREYA_TYPE_RANGE) {
        kind = FREYA_ITER_SOURCE_RANGE;
    } else {
        int index = freya_compiler_find_function_index(compiler, owner->resolved_name);
        kind = FREYA_ITER_SOURCE_USER;
        aux = index >= 0 ? (size_t)index : 0;
        if (index < 0) freya_compiler_error(compiler, expr->span,
            FREYA_DIAG_CODEGEN_INTERNAL, "unknown iterator next method");
    }
    freya_compiler_emit_op(compiler, FREYA_OPCODE_MAKE_ITERATOR, expr->span);
    freya_compiler_emit_byte(compiler, (uint8_t)kind, expr->span);
    freya_compiler_emit_u16(compiler, aux, expr->span);
}

static size_t core_aux_index(Compiler *compiler, FreyaIrExpr *expr) {
    FreyaIrType *result = expr->type;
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
            index = freya_compiler_find_struct_index(compiler, result->elem->struct_name);
            return index >= 0 ? (size_t)index : 0;
        }
        return 0;
    }
    if (result->kind == FREYA_TYPE_ENUM) {
        index = freya_compiler_find_enum_index(compiler, result->struct_name);
        return index >= 0 ? (size_t)index : 0;
    }
    return 0;
}

static void compile_core_method(Compiler *compiler, FreyaIrExpr *expr) {
    size_t i;
    size_t writeback = 0xFFFFu;
    size_t argc;
    if (is_iter_core_method(expr->core_method)) {
        freya_compiler_compile_iterable(compiler, expr->left, expr);
        for (i = 0; i < expr->args.count; i++) {
            FreyaIrExpr *arg = *(FreyaIrExpr **)freya_vec_get(&expr->args, i);
            if (expr->core_method == FREYA_CORE_ITER_ZIP && i == 0) {
                freya_compiler_compile_iterable(compiler, arg, arg);
            } else {
                freya_compiler_compile_expr(compiler, arg);
            }
        }
    } else {
        freya_compiler_compile_expr(compiler, expr->left);
        for (i = 0; i < expr->args.count; i++) {
            freya_compiler_compile_expr(compiler,
                         *(FreyaIrExpr **)freya_vec_get(&expr->args, i));
        }
        if ((expr->core_method == FREYA_CORE_ARRAY_PUSH ||
             expr->core_method == FREYA_CORE_ARRAY_POP ||
             expr->core_method == FREYA_CORE_ARRAY_INSERT ||
             expr->core_method == FREYA_CORE_ARRAY_REMOVE ||
             expr->core_method == FREYA_CORE_ARRAY_SORT ||
             expr->core_method == FREYA_CORE_ARRAY_REVERSE) &&
            expr->left->kind == FREYA_EXPR_NAME) {
            size_t slot;
            if (freya_compiler_resolve_local(compiler, expr->left->text, &slot)) {
                writeback = slot;
            }
        }
    }
    argc = expr->args.count + 1;
    freya_compiler_emit_op(compiler, FREYA_OPCODE_CALL_CORE_METHOD, expr->span);
    freya_compiler_emit_u16(compiler, (size_t)expr->core_method, expr->span);
    freya_compiler_emit_u16(compiler, argc, expr->span);
    freya_compiler_emit_u16(compiler, writeback, expr->span);
    freya_compiler_emit_u16(compiler, core_aux_index(compiler, expr), expr->span);
}

static void compile_call(Compiler *compiler, FreyaIrExpr *expr) {
    const char *name = expr->left->text;
    size_t i;
    int is_value = expr->left->kind != FREYA_EXPR_NAME ||
                   (expr->left->type != NULL &&
                    expr->left->type->kind == FREYA_TYPE_FUNCTION &&
                    freya_compiler_find_function_index(compiler, name) < 0);
    if (is_value) {
        freya_compiler_compile_expr(compiler, expr->left);
        for (i = 0; i < expr->args.count; i++) {
            freya_compiler_compile_expr(compiler, *(FreyaIrExpr **)freya_vec_get(&expr->args, i));
        }
        freya_compiler_emit_op(compiler, FREYA_OPCODE_CALL_VALUE, expr->span);
        freya_compiler_emit_u16(compiler, expr->args.count, expr->span);
        return;
    }
    for (i = 0; i < expr->args.count; i++) {
        freya_compiler_compile_expr(compiler, *(FreyaIrExpr **)freya_vec_get(&expr->args, i));
        if (expr->pack_variadic && expr->variadic_count > 0 &&
            i + 1 == expr->args.count) {
            /* Trailing variadic elements pack into one array. */
            freya_compiler_emit_op(compiler, FREYA_OPCODE_BUILD_ARRAY, expr->span);
            freya_compiler_emit_u16(compiler, expr->variadic_count, expr->span);
        }
    }
    if (expr->pack_variadic && expr->variadic_count == 0) {
        freya_compiler_emit_op(compiler, FREYA_OPCODE_BUILD_ARRAY, expr->span);
        freya_compiler_emit_u16(compiler, 0, expr->span);
    }
    if (expr->std_id != FREYA_STD_NONE) {
        size_t enum_index = 0xFFFFu;
        if (expr->std_id == FREYA_STD_REFLECT_FROM_JSON ||
            expr->std_id == FREYA_STD_FFI_CALLBACK) {
            if (expr->std_id == FREYA_STD_FFI_CALLBACK &&
                expr->type != NULL && expr->type->elem != NULL) {
                expr->reflect_type = expr->type->elem;
            }
            enum_index = freya_compiler_reflect_descriptor_index(compiler, expr);
        } else if (expr->std_id == FREYA_STD_ASYNC_READ_FILE ||
                   expr->std_id == FREYA_STD_ASYNC_WRITE_FILE ||
                   expr->std_id == FREYA_STD_ASYNC_HTTPS_GET ||
                   expr->std_id == FREYA_STD_ASYNC_HTTPS_GET_CA ||
                   expr->std_id == FREYA_STD_ASYNC_HTTP_REQUEST ||
                   expr->std_id ==
                       FREYA_STD_ASYNC_HTTP_REQUEST_FULL ||
                   expr->std_id == FREYA_STD_ASYNC_RECV) {
            /* The result enum is the Future element type; its
               declaration name is the monomorphized
               instantiation, not the bare "Result"/"Option". */
            if (expr->type != NULL && expr->type->elem != NULL &&
                expr->type->elem->kind == FREYA_TYPE_ENUM) {
                int found = freya_compiler_find_enum_index(
                    compiler, expr->type->elem->struct_name);
                if (found >= 0) {
                    enum_index = (size_t)found;
                }
            }
        } else if (expr->type != NULL &&
                   expr->type->kind == FREYA_TYPE_ENUM) {
            int found = freya_compiler_find_enum_index(compiler, expr->type->struct_name);
            if (found >= 0) {
                enum_index = (size_t)found;
            }
        }
        freya_compiler_emit_op(compiler, FREYA_OPCODE_CALL_STD, expr->span);
        freya_compiler_emit_byte(compiler, (uint8_t)expr->std_id, expr->span);
        freya_compiler_emit_byte(compiler, (uint8_t)expr->args.count, expr->span);
        freya_compiler_emit_u16(compiler, enum_index, expr->span);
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
            freya_compiler_emit_op(compiler, FREYA_OPCODE_CALL_BUILTIN, expr->span);
            freya_compiler_emit_byte(compiler, (uint8_t)builtin, expr->span);
            freya_compiler_emit_byte(compiler, (uint8_t)expr->args.count, expr->span);
            return;
        }
    }
    {
        int index = freya_compiler_find_function_index(compiler, name);
        if (index < 0) {
            freya_compiler_error(compiler, expr->span,
                FREYA_DIAG_CODEGEN_INTERNAL, "unknown function");
            index = 0;
        }
        freya_compiler_emit_op(compiler, FREYA_OPCODE_CALL, expr->span);
        freya_compiler_emit_u16(compiler, (size_t)index, expr->span);
        freya_compiler_emit_u16(compiler,
                 expr->pack_variadic
                     ? expr->args.count - expr->variadic_count + 1
                     : expr->args.count,
                 expr->span);
    }
}

/* Emits a static trait dispatch call. Operands are already on the
   stack, receiver first. */
void freya_compiler_emit_trait_call(Compiler *compiler, const char *resolved_name,
                            size_t argc, FreyaSpan span) {
    int index = freya_compiler_find_function_index(compiler, resolved_name);
    if (index < 0) {
        freya_compiler_error(compiler, span,
            FREYA_DIAG_CODEGEN_INTERNAL, "unknown trait method");
        index = 0;
    }
    freya_compiler_emit_op(compiler, FREYA_OPCODE_CALL_METHOD, span);
    freya_compiler_emit_u16(compiler, (size_t)index, span);
    freya_compiler_emit_u16(compiler, argc, span);
    freya_compiler_emit_u16(compiler, 0xFFFFu, span);
}

int freya_compiler_is_user_type(const FreyaIrType *type) {
    return type != NULL && (type->kind == FREYA_TYPE_STRUCT ||
                            type->kind == FREYA_TYPE_ENUM);
}

void freya_compiler_compile_expr(Compiler *compiler, FreyaIrExpr *expr) {
    size_t i;
    switch (expr->kind) {
    case FREYA_EXPR_INT:
        freya_compiler_emit_constant(compiler,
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
        freya_compiler_emit_constant(compiler,
                      expr->literal_kind == FREYA_TYPE_F32
                          ? freya_value_f32((float)expr->float_value)
                          : freya_value_float(expr->float_value),
                      expr->span);
        break;
    case FREYA_EXPR_BOOL:
        freya_compiler_emit_op(compiler, expr->bool_value ? FREYA_OPCODE_TRUE : FREYA_OPCODE_FALSE,
                expr->span);
        break;
    case FREYA_EXPR_STRING:
        freya_compiler_emit_constant(compiler,
                      freya_value_string(expr->text, expr->text_length),
                      expr->span);
        break;
    case FREYA_EXPR_NAME: {
        size_t slot;
        if (freya_compiler_resolve_local(compiler, expr->text, &slot)) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_LOAD_LOCAL, expr->span);
            freya_compiler_emit_u16(compiler, slot, expr->span);
        } else {
            const FreyaIrConstDecl *decl = NULL;
            size_t k;
            for (k = 0; k < compiler->program->constants.count; k++) {
                const FreyaIrConstDecl *candidate =
                    (const FreyaIrConstDecl *)freya_vec_get(
                        &compiler->program->constants, k);
                if (strcmp(candidate->name,
                           expr->resolved_name != NULL ? expr->resolved_name
                                                       : expr->text) == 0) {
                    decl = candidate;
                    break;
                }
            }
            if (decl == NULL) {
                freya_compiler_error(compiler, expr->span,
                    FREYA_DIAG_CODEGEN_INTERNAL, "unknown variable");
                freya_compiler_emit_op(compiler, FREYA_OPCODE_VOID, expr->span);
            } else {
                freya_compiler_compile_expr(compiler, decl->value);
            }
        }
        break;
    }
    case FREYA_EXPR_LAMBDA: {
        int index = freya_compiler_find_function_index(compiler, expr->resolved_name);
        size_t k;
        for (k = 0; k < expr->captures.count; k++) {
            FreyaIrCapture *capture =
                (FreyaIrCapture *)freya_vec_get(&expr->captures, k);
            size_t slot;
            if (!freya_compiler_resolve_local(compiler, capture->name, &slot)) {
                freya_compiler_error(compiler, expr->span,
                    FREYA_DIAG_CODEGEN_INTERNAL, "unknown capture");
                slot = 0;
            }
            freya_compiler_emit_op(compiler,
                    capture->is_mutable ? FREYA_OPCODE_LOAD_RAW_LOCAL
                                     : FREYA_OPCODE_LOAD_LOCAL,
                    expr->span);
            freya_compiler_emit_u16(compiler, slot, expr->span);
        }
        if (index < 0) {
            freya_compiler_error(compiler, expr->span,
                FREYA_DIAG_CODEGEN_INTERNAL, "unknown lambda");
            index = 0;
        }
        freya_compiler_emit_op(compiler, FREYA_OPCODE_MAKE_CLOSURE, expr->span);
        freya_compiler_emit_u16(compiler, (size_t)index, expr->span);
        freya_compiler_emit_u16(compiler, expr->captures.count, expr->span);
        break;
    }
    case FREYA_EXPR_FUNCTION_REF: {
        int index = freya_compiler_find_function_index(
            compiler, expr->resolved_name != NULL ? expr->resolved_name
                                                  : expr->text);
        if (index < 0) {
            freya_compiler_error(compiler, expr->span,
                FREYA_DIAG_CODEGEN_INTERNAL, "unknown function");
            index = 0;
        }
        freya_compiler_emit_op(compiler, FREYA_OPCODE_MAKE_CLOSURE, expr->span);
        freya_compiler_emit_u16(compiler, (size_t)index, expr->span);
        freya_compiler_emit_u16(compiler, 0, expr->span);
        break;
    }
    case FREYA_EXPR_UNARY:
        freya_compiler_compile_expr(compiler, expr->left);
        if (expr->trait_name != NULL && freya_compiler_is_user_type(expr->left->type)) {
            freya_compiler_emit_trait_call(compiler, expr->resolved_name, 1, expr->span);
        } else if (expr->op == FREYA_OP_NOT) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_NOT, expr->span);
        } else if (expr->op == FREYA_OP_BIT_NOT) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_BIT_NOT_INT, expr->span);
        } else if (expr->op == FREYA_OP_POS) {
            /* Unary plus is the identity on numbers. */
        } else {
            freya_compiler_emit_op(compiler,
                    freya_kind_is_float(expr->left->type->kind)
                        ? FREYA_OPCODE_NEG_FLOAT
                        : FREYA_OPCODE_NEG_INT,
                    expr->span);
        }
        break;
    case FREYA_EXPR_BINARY:
        if (expr->op == FREYA_OP_AND) {
            size_t end;
            freya_compiler_compile_expr(compiler, expr->left);
            end = freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE_KEEP, expr->span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_POP, expr->span);
            freya_compiler_compile_expr(compiler, expr->right);
            freya_compiler_patch_jump(compiler, end);
            break;
        }
        if (expr->op == FREYA_OP_OR) {
            size_t end;
            freya_compiler_compile_expr(compiler, expr->left);
            end = freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP_IF_TRUE_KEEP, expr->span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_POP, expr->span);
            freya_compiler_compile_expr(compiler, expr->right);
            freya_compiler_patch_jump(compiler, end);
            break;
        }
        freya_compiler_compile_expr(compiler, expr->left);
        if (expr->left->type->kind == FREYA_TYPE_CHAR &&
            ((expr->op == FREYA_OP_ADD &&
              expr->right->type->kind == FREYA_TYPE_STRING) ||
             ((expr->op == FREYA_OP_IN ||
               expr->op == FREYA_OP_NOT_IN) &&
              expr->right->type->kind == FREYA_TYPE_STRING))) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_TO_STRING_CHAR, expr->span);
        }
        freya_compiler_compile_expr(compiler, expr->right);
        if (expr->right->type->kind == FREYA_TYPE_CHAR &&
            expr->op == FREYA_OP_ADD &&
            expr->left->type->kind == FREYA_TYPE_STRING) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_TO_STRING_CHAR, expr->span);
        }
        if (expr->trait_name != NULL && freya_compiler_is_user_type(expr->left->type)) {
            freya_compiler_emit_trait_call(compiler, expr->resolved_name, 2, expr->span);
            if (expr->op == FREYA_OP_NE) {
                freya_compiler_emit_op(compiler, FREYA_OPCODE_NOT, expr->span);
            } else if (expr->op == FREYA_OP_LT ||
                       expr->op == FREYA_OP_LE ||
                       expr->op == FREYA_OP_GT ||
                       expr->op == FREYA_OP_GE) {
                /* Ord.cmp returns negative, zero, or positive. */
                freya_compiler_emit_constant(compiler, freya_value_int(0), expr->span);
                freya_compiler_emit_op(compiler,
                        expr->op == FREYA_OP_LT ? FREYA_OPCODE_LT_INT
                        : expr->op == FREYA_OP_LE ? FREYA_OPCODE_LE_INT
                        : expr->op == FREYA_OP_GT ? FREYA_OPCODE_GT_INT
                                                  : FREYA_OPCODE_GE_INT,
                        expr->span);
            }
            break;
        }
        freya_compiler_emit_op(compiler,
                freya_compiler_binary_opcode(expr->op, expr->left->type,
                              expr->right->type),
                expr->span);
        if (expr->op == FREYA_OP_NOT_IN ||
            (expr->op == FREYA_OP_NE &&
             (expr->left->type->kind == FREYA_TYPE_MAP ||
              expr->left->type->kind == FREYA_TYPE_SET))) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_NOT, expr->span);
        }
        break;
    case FREYA_EXPR_CALL:
        compile_call(compiler, expr);
        break;
    case FREYA_EXPR_INDEX:
        freya_compiler_compile_expr(compiler, expr->left);
        freya_compiler_compile_expr(compiler, expr->right);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_INDEX_LOAD, expr->span);
        break;
    case FREYA_EXPR_FIELD: {
        const FreyaIrStructDecl *decl = NULL;
        int index = expr->left->type->kind == FREYA_TYPE_TUPLE
                        ? -1
                        : freya_compiler_find_struct_index(compiler,
                                            expr->left->type->struct_name);
        if (index >= 0) {
            decl = compiler->compiled->structs[index];
        }
        freya_compiler_compile_expr(compiler, expr->left);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_FIELD_LOAD, expr->span);
        freya_compiler_emit_u16(compiler,
                 expr->text == NULL
                     ? expr->variant_index
                     : decl != NULL ? freya_compiler_field_index(decl, expr->text) : 0,
                 expr->span);
        break;
    }
    case FREYA_EXPR_TUPLE:
        for (i = 0; i < expr->args.count; i++) {
            freya_compiler_compile_expr(compiler,
                         *(FreyaIrExpr **)freya_vec_get(&expr->args, i));
        }
        freya_compiler_emit_op(compiler, FREYA_OPCODE_BUILD_TUPLE, expr->span);
        freya_compiler_emit_u16(compiler, expr->args.count, expr->span);
        break;
    case FREYA_EXPR_ARRAY_LITERAL:
        for (i = 0; i < expr->args.count; i++) {
            freya_compiler_compile_expr(compiler,
                         *(FreyaIrExpr **)freya_vec_get(&expr->args, i));
        }
        freya_compiler_emit_op(compiler, FREYA_OPCODE_BUILD_ARRAY, expr->span);
        freya_compiler_emit_u16(compiler, expr->args.count, expr->span);
        break;
    case FREYA_EXPR_COLLECTION_LITERAL: {
        int is_map = strcmp(expr->text, "Map") == 0;
        for (i = 0; i < expr->args.count; i++) {
            freya_compiler_compile_expr(compiler,
                         *(FreyaIrExpr **)freya_vec_get(&expr->args, i));
        }
        freya_compiler_emit_op(compiler, FREYA_OPCODE_BUILD_COLLECTION, expr->span);
        freya_compiler_emit_byte(compiler, (uint8_t)is_map, expr->span);
        freya_compiler_emit_u16(compiler,
                 is_map ? expr->args.count / 2 : expr->args.count,
                 expr->span);
        break;
    }
    case FREYA_EXPR_STRUCT_LITERAL: {
        int index = freya_compiler_find_struct_index(compiler, expr->text);
        const FreyaIrStructDecl *decl =
            index >= 0 ? compiler->compiled->structs[index] : NULL;
        size_t emitted = expr->fields.count;
        /* Field values evaluate in source order; the instruction
           carries the destination field index for each. A
           constructor literal additionally emits the zero value
           of every omitted field. */
        for (i = 0; i < expr->fields.count; i++) {
            FreyaIrFieldInit *init =
                (FreyaIrFieldInit *)freya_vec_get(&expr->fields, i);
            freya_compiler_compile_expr(compiler, init->value);
        }
        if (expr->is_constructor_literal && decl != NULL) {
            size_t f;
            for (f = 0; f < decl->fields.count; f++) {
                const FreyaIrStructField *field =
                    (const FreyaIrStructField *)freya_vec_get(
                        &decl->fields, f);
                int provided = 0;
                for (i = 0; i < expr->fields.count; i++) {
                    FreyaIrFieldInit *init =
                        (FreyaIrFieldInit *)freya_vec_get(&expr->fields,
                                                        i);
                    if (strcmp(init->name, field->name) == 0) {
                        provided = 1;
                    }
                }
                if (!provided) {
                    freya_compiler_emit_zero_value(compiler, field->type, expr->span,
                                    0);
                    emitted++;
                }
            }
        }
        freya_compiler_emit_op(compiler, FREYA_OPCODE_BUILD_STRUCT, expr->span);
        freya_compiler_emit_u16(compiler, index >= 0 ? (size_t)index : 0, expr->span);
        freya_compiler_emit_u16(compiler, emitted, expr->span);
        for (i = 0; i < expr->fields.count; i++) {
            FreyaIrFieldInit *init =
                (FreyaIrFieldInit *)freya_vec_get(&expr->fields, i);
            freya_compiler_emit_u16(compiler,
                     decl != NULL ? freya_compiler_field_index(decl, init->name) : 0,
                     expr->span);
        }
        if (expr->is_constructor_literal && decl != NULL) {
            size_t f;
            for (f = 0; f < decl->fields.count; f++) {
                const FreyaIrStructField *field =
                    (const FreyaIrStructField *)freya_vec_get(
                        &decl->fields, f);
                int provided = 0;
                for (i = 0; i < expr->fields.count; i++) {
                    FreyaIrFieldInit *init =
                        (FreyaIrFieldInit *)freya_vec_get(&expr->fields,
                                                        i);
                    if (strcmp(init->name, field->name) == 0) {
                        provided = 1;
                    }
                }
                if (!provided) {
                    freya_compiler_emit_u16(compiler, f, expr->span);
                }
            }
        }
        break;
    }
    case FREYA_EXPR_TERNARY: {
        size_t else_jump;
        size_t end_jump;
        freya_compiler_compile_expr(compiler, expr->left);
        else_jump =
            freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE, expr->span);
        freya_compiler_compile_expr(compiler,
                     *(FreyaIrExpr **)freya_vec_get(&expr->args, 0));
        end_jump = freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP, expr->span);
        freya_compiler_patch_jump(compiler, else_jump);
        freya_compiler_compile_expr(compiler,
                     *(FreyaIrExpr **)freya_vec_get(&expr->args, 1));
        freya_compiler_patch_jump(compiler, end_jump);
        break;
    }
    case FREYA_EXPR_RANGE:
        freya_compiler_compile_expr(compiler, expr->left);
        freya_compiler_compile_expr(compiler, expr->right);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_BUILD_RANGE, expr->span);
        freya_compiler_emit_byte(compiler, expr->inclusive ? 1 : 0, expr->span);
        break;
    case FREYA_EXPR_SLICE:
        freya_compiler_compile_expr(compiler, expr->left);
        if (expr->has_start) {
            freya_compiler_compile_expr(compiler,
                         *(FreyaIrExpr **)freya_vec_get(&expr->args, 0));
        } else {
            freya_compiler_emit_constant(compiler, freya_value_int(-1), expr->span);
        }
        if (expr->has_end) {
            freya_compiler_compile_expr(compiler, expr->right);
        } else {
            freya_compiler_emit_constant(compiler, freya_value_int(-1), expr->span);
        }
        freya_compiler_emit_op(compiler,
                expr->left->type->kind == FREYA_TYPE_STRING
                    ? FREYA_OPCODE_SLICE_STRING
                    : FREYA_OPCODE_SLICE_ARRAY,
                expr->span);
        freya_compiler_emit_byte(compiler,
                  (uint8_t)((expr->has_start ? 1 : 0) |
                            (expr->has_end ? 2 : 0)),
                  expr->span);
        break;
    case FREYA_EXPR_ENUM_VARIANT: {
        int index = freya_compiler_find_enum_index(compiler, expr->resolved_name);
        if (expr->args.count > 0) {
            freya_compiler_compile_expr(compiler,
                         *(FreyaIrExpr **)freya_vec_get(&expr->args, 0));
        } else {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_VOID, expr->span);
        }
        freya_compiler_emit_op(compiler, FREYA_OPCODE_BUILD_ENUM, expr->span);
        freya_compiler_emit_u16(compiler, index >= 0 ? (size_t)index : 0, expr->span);
        freya_compiler_emit_u16(compiler, expr->variant_index, expr->span);
        break;
    }
    case FREYA_EXPR_MATCH:
        freya_compiler_compile_match(compiler, expr->left, &expr->arms, 1, expr->span);
        break;
    case FREYA_EXPR_INTERPOLATE: {
        /* Literal chunks and formatted values concatenate left to
           right; each interpolated expression evaluates once, in
           source order. */
        FreyaIrInterpPart *first =
            (FreyaIrInterpPart *)freya_vec_get(&expr->interp_parts, 0);
        freya_compiler_emit_constant(compiler,
                      freya_value_string(first->text, first->length),
                      expr->span);
        for (i = 0; i < expr->args.count; i++) {
            FreyaIrExpr *inner =
                *(FreyaIrExpr **)freya_vec_get(&expr->args, i);
            FreyaIrInterpPart *part = (FreyaIrInterpPart *)freya_vec_get(
                &expr->interp_parts, i + 1);
            freya_compiler_compile_expr(compiler, inner);
            {
                FreyaIrInterpPart *spec = (FreyaIrInterpPart *)freya_vec_get(
                    &expr->interp_parts, i);
                if (spec->format_width >= 0 ||
                    spec->format_precision >= 0) {
                    freya_compiler_emit_op(compiler, FREYA_OPCODE_FORMAT_VALUE,
                            expr->span);
                    freya_compiler_emit_u16(compiler,
                             spec->format_width < 0
                                 ? 0
                                 : (size_t)spec->format_width,
                             expr->span);
                    freya_compiler_emit_u16(compiler,
                             spec->format_precision < 0
                                 ? 0
                                 : (size_t)spec->format_precision + 1,
                             expr->span);
                } else if (freya_kind_is_integer(inner->type->kind)) {
                    freya_compiler_emit_op(compiler, FREYA_OPCODE_TO_STRING_INT,
                            expr->span);
                } else if (freya_kind_is_float(inner->type->kind)) {
                    freya_compiler_emit_op(compiler, FREYA_OPCODE_TO_STRING_FLOAT,
                            expr->span);
                } else if (inner->type->kind == FREYA_TYPE_BOOL) {
                    freya_compiler_emit_op(compiler, FREYA_OPCODE_TO_STRING_BOOL,
                            expr->span);
                } else if (inner->type->kind == FREYA_TYPE_CHAR) {
                    freya_compiler_emit_op(compiler, FREYA_OPCODE_TO_STRING_CHAR,
                            expr->span);
                }
            }
            freya_compiler_emit_op(compiler, FREYA_OPCODE_CONCAT, expr->span);
            if (part->length > 0) {
                freya_compiler_emit_constant(
                    compiler,
                    freya_value_string(part->text, part->length),
                    expr->span);
                freya_compiler_emit_op(compiler, FREYA_OPCODE_CONCAT, expr->span);
            }
        }
        break;
    }
    case FREYA_EXPR_AWAIT:
        freya_compiler_compile_expr(compiler, expr->left);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_AWAIT, expr->span);
        break;
    case FREYA_EXPR_UNSAFE:
        /* The boundary is a checker concept; no bytecode. */
        freya_compiler_compile_expr(compiler, expr->left);
        break;
    case FREYA_EXPR_MACRO_CALL:
        /* Expansion runs before checking; reaching the compiler
           means a pipeline skipped it. Emit void rather than
           crash; the checker already diagnosed it. */
        freya_compiler_emit_op(compiler, FREYA_OPCODE_VOID, expr->span);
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
                        : freya_compiler_find_enum_index(compiler,
                                          expr->try_return->struct_name);
        freya_compiler_scope_enter(compiler);
        freya_compiler_compile_expr(compiler, expr->left);
        slot = freya_compiler_declare_local(compiler, NULL);
        freya_compiler_emit_store_local(compiler, slot, expr->span);
        freya_compiler_emit_load_local(compiler, slot, expr->span);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_ENUM_TAG, expr->span);
        freya_compiler_emit_constant(compiler, freya_value_int(0), expr->span);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_INT, expr->span);
        fail_jump = freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE,
                              expr->span);
        freya_compiler_emit_load_local(compiler, slot, expr->span);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_ENUM_PAYLOAD, expr->span);
        end_jump = freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP, expr->span);
        freya_compiler_patch_jump(compiler, fail_jump);
        if (expr->try_is_result) {
            freya_compiler_emit_load_local(compiler, slot, expr->span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_ENUM_PAYLOAD, expr->span);
        } else {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_VOID, expr->span);
        }
        if (index < 0) {
            freya_compiler_error(compiler, expr->span, FREYA_DIAG_GENERIC_LIMIT,
                          "unknown Option/Result instantiation for ?");
            index = 0;
        }
        freya_compiler_emit_op(compiler, FREYA_OPCODE_BUILD_ENUM, expr->span);
        freya_compiler_emit_u16(compiler, (size_t)index, expr->span);
        freya_compiler_emit_u16(compiler, expr->variant_index, expr->span);
        if (compiler->defer_depth > 0) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_DEFER_RUN,
                                   expr->span);
            freya_compiler_emit_u16(compiler, compiler->defer_depth,
                                    expr->span);
        }
        freya_compiler_emit_releases_from(compiler,
                           compiler->current_is_method ? 1 : 0,
                           expr->span);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_RETURN, expr->span);
        freya_compiler_patch_jump(compiler, end_jump);
        freya_compiler_scope_leave(compiler, mark, expr->span);
        break;
    }
    case FREYA_EXPR_DYN_COERCE: {
        size_t k;
        freya_compiler_emit_constant(compiler,
                      freya_value_string(expr->trait_name,
                                         strlen(expr->trait_name)),
                      expr->span);
        if (expr->dyn_mode != FREYA_DYN_UPCAST) {
            char concrete[512];
            if (expr->dyn_mode == FREYA_DYN_ITERATOR) {
                char elem[256];
                freya_ir_type_mangled_name(
                    *(FreyaIrType **)freya_vec_get(
                        &expr->type->type_args, 0),
                    elem, sizeof elem);
                snprintf(concrete, sizeof concrete, "Iterator<%s>",
                         elem);
            } else {
                freya_ir_type_mangled_name(expr->left->type, concrete,
                                        sizeof concrete);
            }
            freya_compiler_emit_constant(compiler,
                          freya_value_string(concrete,
                                             strlen(concrete)),
                          expr->span);
        }
        if (expr->dyn_mode == FREYA_DYN_ITERATOR &&
            expr->left->type->kind != FREYA_TYPE_ITERATOR) {
            freya_compiler_compile_iterable(compiler, expr->left, expr->left);
        } else {
            freya_compiler_compile_expr(compiler, expr->left);
        }
        freya_compiler_emit_op(compiler, FREYA_OPCODE_MAKE_DYN, expr->span);
        freya_compiler_emit_byte(compiler, (uint8_t)expr->dyn_mode, expr->span);
        freya_compiler_emit_u16(compiler, expr->dyn_vtable.count, expr->span);
        for (k = 0; k < expr->dyn_vtable.count; k++) {
            FreyaIrDynVtableEntry *entry =
                (FreyaIrDynVtableEntry *)freya_vec_get(&expr->dyn_vtable,
                                                     k);
            size_t value = 0;
            if (expr->dyn_mode == FREYA_DYN_UPCAST) {
                value = entry->slot >= 0 ? (size_t)entry->slot : 0;
            } else if (expr->dyn_mode == FREYA_DYN_ITERATOR) {
                char buffer[512];
                FreyaIrType option_type;
                memset(&option_type, 0, sizeof option_type);
                option_type.kind = FREYA_TYPE_ENUM;
                option_type.struct_name = "Option";
                freya_vec_init(&option_type.type_args,
                               sizeof(FreyaIrType *));
                freya_vec_init(&option_type.params,
                               sizeof(FreyaIrType *));
                FREYA_VEC_PUSH(compiler->arena, &option_type.type_args,
                               FreyaIrType *,
                               *(FreyaIrType **)freya_vec_get(
                                   &expr->type->type_args, 0));
                freya_ir_type_mangled_name(&option_type, buffer,
                                        sizeof buffer);
                {
                    int found = freya_compiler_find_enum_index(compiler, buffer);
                    value = found >= 0 ? (size_t)found : 0;
                    if (found < 0) {
                        freya_compiler_error(compiler, expr->span,
                            FREYA_DIAG_GENERIC_LIMIT,
                                      "unknown Option instantiation");
                    }
                }
            } else {
                int found = freya_compiler_find_function_index(compiler, entry->name);
                value = found >= 0 ? (size_t)found : 0;
                if (found < 0) {
                    freya_compiler_error(compiler, expr->span,
                        FREYA_DIAG_CODEGEN_INTERNAL,
                                  "unknown trait method for dyn "
                                  "vtable");
                }
            }
            freya_compiler_emit_u16(compiler, value, expr->span);
        }
        break;
    }
    case FREYA_EXPR_METHOD_CALL: {
        int index;
        if (expr->left->type != NULL &&
            expr->left->type->kind == FREYA_TYPE_DYN &&
            expr->core_method < 0) {
            freya_compiler_compile_expr(compiler, expr->left);
            for (i = 0; i < expr->args.count; i++) {
                freya_compiler_compile_expr(compiler,
                             *(FreyaIrExpr **)freya_vec_get(&expr->args,
                                                          i));
            }
            freya_compiler_emit_op(compiler, FREYA_OPCODE_CALL_DYN, expr->span);
            freya_compiler_emit_u16(compiler, expr->variant_index, expr->span);
            freya_compiler_emit_u16(compiler, expr->args.count, expr->span);
            freya_compiler_emit_byte(compiler, expr->inclusive ? 1 : 0, expr->span);
            break;
        }
        if (expr->trait_name != NULL && !freya_compiler_is_user_type(expr->left->type) &&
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
                freya_compiler_scope_enter(compiler);
                freya_compiler_compile_expr(compiler, expr->left);
                left_slot = freya_compiler_declare_local(compiler, NULL);
                freya_compiler_emit_store_local(compiler, left_slot, expr->span);
                freya_compiler_compile_expr(compiler,
                             *(FreyaIrExpr **)freya_vec_get(&expr->args,
                                                          0));
                right_slot = freya_compiler_declare_local(compiler, NULL);
                freya_compiler_emit_store_local(compiler, right_slot, expr->span);
                freya_compiler_emit_load_local(compiler, left_slot, expr->span);
                freya_compiler_emit_load_local(compiler, right_slot, expr->span);
                freya_compiler_emit_op(compiler,
                        freya_compiler_binary_opcode(FREYA_OP_LT, expr->left->type,
                                      expr->left->type),
                        expr->span);
                not_less = freya_compiler_emit_jump(compiler,
                                     FREYA_OPCODE_JUMP_IF_FALSE,
                                     expr->span);
                freya_compiler_emit_constant(compiler, freya_value_int(-1), expr->span);
                end1 = freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP, expr->span);
                freya_compiler_patch_jump(compiler, not_less);
                freya_compiler_emit_load_local(compiler, left_slot, expr->span);
                freya_compiler_emit_load_local(compiler, right_slot, expr->span);
                freya_compiler_emit_op(compiler,
                        freya_compiler_binary_opcode(FREYA_OP_GT, expr->left->type,
                                      expr->left->type),
                        expr->span);
                not_greater = freya_compiler_emit_jump(compiler,
                                        FREYA_OPCODE_JUMP_IF_FALSE,
                                        expr->span);
                freya_compiler_emit_constant(compiler, freya_value_int(1), expr->span);
                end2 = freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP, expr->span);
                freya_compiler_patch_jump(compiler, not_greater);
                freya_compiler_emit_constant(compiler, freya_value_int(0), expr->span);
                freya_compiler_patch_jump(compiler, end1);
                freya_compiler_patch_jump(compiler, end2);
                freya_compiler_scope_leave(compiler, mark, expr->span);
                break;
            }
            freya_compiler_compile_expr(compiler, expr->left);
            if (expr->args.count > 0) {
                freya_compiler_compile_expr(compiler,
                             *(FreyaIrExpr **)freya_vec_get(&expr->args,
                                                          0));
            }
            if (strcmp(expr->text, "neg") == 0) {
                freya_compiler_emit_op(compiler,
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
                freya_compiler_emit_op(compiler,
                        freya_compiler_binary_opcode(op, expr->left->type,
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
            int struct_index = freya_compiler_find_struct_index(
                compiler, expr->left->type->struct_name);
            size_t field = 0;
            freya_compiler_compile_expr(compiler, expr->left);
            if (struct_index >= 0) {
                const FreyaIrStructDecl *decl =
                    (const FreyaIrStructDecl *)freya_vec_get(
                        &compiler->program->structs, (size_t)struct_index);
                field = freya_compiler_field_index(decl, expr->text);
            }
            freya_compiler_emit_op(compiler, FREYA_OPCODE_FIELD_LOAD, expr->span);
            freya_compiler_emit_u16(compiler, field, expr->span);
            for (i = 0; i < expr->args.count; i++) {
                freya_compiler_compile_expr(compiler,
                             *(FreyaIrExpr **)freya_vec_get(&expr->args, i));
            }
            freya_compiler_emit_op(compiler, FREYA_OPCODE_CALL_VALUE, expr->span);
            freya_compiler_emit_u16(compiler, expr->args.count, expr->span);
            break;
        }
        index = freya_compiler_find_function_index(compiler, expr->resolved_name);
        size_t writeback = 0xFFFFu;
        freya_compiler_compile_expr(compiler, expr->left);
        for (i = 0; i < expr->args.count; i++) {
            freya_compiler_compile_expr(compiler,
                         *(FreyaIrExpr **)freya_vec_get(&expr->args, i));
        }
        if (expr->pack_variadic) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_BUILD_ARRAY, expr->span);
            freya_compiler_emit_u16(compiler, expr->variadic_count, expr->span);
        }
        if (expr->left->kind == FREYA_EXPR_NAME) {
            size_t slot;
            if (freya_compiler_resolve_local(compiler, expr->left->text, &slot)) {
                writeback = slot;
            }
        }
        if (index < 0) {
            freya_compiler_error(compiler, expr->span,
                FREYA_DIAG_CODEGEN_INTERNAL, "unknown method");
            index = 0;
        }
        freya_compiler_emit_op(compiler, FREYA_OPCODE_CALL_METHOD, expr->span);
        freya_compiler_emit_u16(compiler, (size_t)index, expr->span);
        freya_compiler_emit_u16(compiler,
                 expr->pack_variadic
                     ? expr->args.count - expr->variadic_count + 2
                     : expr->args.count + 1,
                 expr->span);
        freya_compiler_emit_u16(compiler, writeback, expr->span);
        break;
    }
    }
}

size_t freya_compiler_collect_path(Compiler *compiler, FreyaIrStmt *stmt,
                           PathStep *steps, size_t *root_slot_out) {
    FreyaIrExpr *target = stmt->target;
    size_t step_count = 0;
    size_t i;
    while (target->kind == FREYA_EXPR_FIELD ||
           target->kind == FREYA_EXPR_INDEX) {
        PathStep step;
        if (step_count == 64) {
            freya_compiler_error(compiler, stmt->span,
                FREYA_DIAG_CODEGEN_INTERNAL,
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
                int index = freya_compiler_find_struct_index(
                    compiler, target->left->type->struct_name);
                if (index >= 0) {
                    step.field = freya_compiler_field_index(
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
    if (!freya_compiler_resolve_local(compiler, target->text, root_slot_out)) {
        freya_compiler_error(compiler, target->span,
            FREYA_DIAG_CODEGEN_INTERNAL, "unknown variable");
        *root_slot_out = 0;
    }
    return step_count;
}

void freya_compiler_emit_store_path(Compiler *compiler, FreyaIrStmt *stmt,
                            PathStep *steps, size_t step_count,
                            size_t root_slot) {
    size_t i;
    freya_compiler_emit_op(compiler, FREYA_OPCODE_STORE_PATH, stmt->span);
    freya_compiler_emit_u16(compiler, root_slot, stmt->span);
    freya_compiler_emit_u16(compiler, step_count, stmt->span);
    for (i = 0; i < step_count; i++) {
        freya_compiler_emit_byte(compiler, steps[i].is_index ? 1 : 0, stmt->span);
        freya_compiler_emit_u16(compiler, steps[i].field, stmt->span);
    }
}

