#include "compiler/internal.h"

#include "core/alloc.h"

#include <stdlib.h>
#include <string.h>

/* Pattern and match compilation: arm tests, payload and field
   extraction, and bindings. Expression and statement lowering
   enter through freya_compiler_compile_match. */

/* Compiles match arms. The scrutinee is evaluated once into a
   hidden local, or borrowed in place when the proof below
   admits it; each arm tests the tag, binds the payload, and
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

/* The place a match reads its scrutinee from: a root local
   plus the field steps from that local to the scrutinee.
   The hidden-local form has no prefix steps; the borrowed
   form names the scrutinee's own place, so no copy of a
   wider scrutinee is allocated or released per match. */
typedef struct {
    size_t slot;
    PathStep prefix[FREYA_MAX_PATH_STEPS];
    size_t prefix_count;
} ScrutineePlace;

static void emit_pattern_load(Compiler *compiler,
                              const ScrutineePlace *place,
                              const PatternStep *steps,
                              size_t step_count, FreyaSpan span,
                              FreyaOpcode opcode) {
    /* One borrowed walk from the scrutinee place: pattern
       tests and bindings read the nested value without
       copying every structure, tuple, and payload on the
       way down. A variant test walks with ENUM_TAG_PATH
       and reads only the tag, so the destination value is
       never copied at all. Zero steps is the scrutinee
       itself. */
    PathStep path[FREYA_MAX_PATH_STEPS +
                  FREYA_MAX_PATTERN_DEPTH];
    size_t i;
    for (i = 0; i < place->prefix_count; i++) {
        path[i] = place->prefix[i];
    }
    for (i = 0; i < step_count; i++) {
        PathStep *step = &path[place->prefix_count + i];
        step->is_index = 0;
        step->kind = steps[i].is_payload ? 2 : 0;
        step->field = steps[i].field;
        step->index = NULL;
    }
    freya_compiler_emit_path_op(
        compiler, opcode, span, path,
        place->prefix_count + step_count, place->slot);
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
                                 const ScrutineePlace *place,
                                 PatternStep *steps, size_t step_count,
                                 JumpList *fail_jumps, FreyaSpan span) {
    size_t i;
    if (step_count >= FREYA_MAX_PATTERN_DEPTH) {
        freya_compiler_error(compiler, span,
            FREYA_DIAG_COMPILER_INTERNAL, "pattern is nested too deeply");
        return;
    }
    switch (pattern->kind) {
    case FREYA_PATTERN_WILDCARD:
    case FREYA_PATTERN_BINDING:
    case FREYA_PATTERN_NAME:
        break;
    case FREYA_PATTERN_AT:
        compile_pattern_test(compiler, pattern->sub, place,
                             steps, step_count, fail_jumps, span);
        break;
    case FREYA_PATTERN_VARIANT:
        emit_pattern_load(compiler, place, steps, step_count,
                          span, FREYA_OPCODE_ENUM_TAG_PATH);
        freya_compiler_emit_constant(compiler,
                      freya_value_integer((int64_t)pattern->variant_index),
                      span);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_INTEGER, span);
        jump_list_push(fail_jumps,
                       freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE,
                                 span));
        if (pattern->sub != NULL) {
            steps[step_count].is_payload = 1;
            steps[step_count].field = 0;
            compile_pattern_test(compiler, pattern->sub, place,
                                 steps, step_count + 1, fail_jumps, span);
        }
        break;
    case FREYA_PATTERN_LITERAL:
        emit_pattern_load(compiler, place, steps, step_count,
                          span, FREYA_OPCODE_LOAD_PATH);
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
            freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_INTEGER, span);
            break;
        case FREYA_TYPE_CHARACTER:
            freya_compiler_emit_constant(compiler,
                          freya_value_character((uint32_t)pattern->integer_value),
                          span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_INTEGER, span);
            break;
        case FREYA_TYPE_I32:
        case FREYA_TYPE_U32:
            freya_compiler_emit_constant(compiler,
                          freya_value_sized_integer(pattern->literal_kind,
                                                pattern->integer_value),
                          span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_INTEGER, span);
            break;
        case FREYA_TYPE_BOOLEAN:
            freya_compiler_emit_constant(compiler, freya_value_boolean(pattern->boolean_value),
                          span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_BOOLEAN, span);
            break;
        case FREYA_TYPE_STRING:
            freya_compiler_emit_constant(
                compiler,
                freya_value_string(pattern->text, pattern->text_length),
                span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_STRING, span);
            break;
        default:
            freya_compiler_emit_constant(compiler, freya_value_integer(pattern->integer_value),
                          span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_INTEGER, span);
            break;
        }
        jump_list_push(fail_jumps,
                       freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE,
                                 span));
        break;
    case FREYA_PATTERN_RANGE:
        if (pattern->has_lo) {
            emit_pattern_load(compiler, place, steps,
                              step_count, span,
                              FREYA_OPCODE_LOAD_PATH);
            freya_compiler_emit_constant(compiler,
                          freya_value_sized_integer(pattern->literal_kind,
                                                pattern->lo),
                          span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_GE_INTEGER, span);
            jump_list_push(fail_jumps,
                           freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE,
                                     span));
        }
        if (pattern->has_hi) {
            emit_pattern_load(compiler, place, steps,
                              step_count, span,
                              FREYA_OPCODE_LOAD_PATH);
            freya_compiler_emit_constant(compiler,
                          freya_value_sized_integer(pattern->literal_kind,
                                                pattern->hi),
                          span);
            freya_compiler_emit_op(compiler,
                    pattern->inclusive ? FREYA_OPCODE_LE_INTEGER
                                       : FREYA_OPCODE_LT_INTEGER,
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
            compile_pattern_test(compiler, field->pattern, place,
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
                place, steps, step_count + 1, fail_jumps, span);
        }
        break;
    }
}

/* Pattern binding move proof. The scrutinee sits in a
   hidden local: when it compiled to a value - a copy, a
   proven last-use move, or a temporary, never a reference
   place unless promotion elision already proved that
   place dead and unaliased - every structure, tuple, and
   enumeration place inside it is private to the hidden
   local, because copying any of those allocated its own
   field or payload slots. A wider binding (structure,
   tuple, or enumeration, whose retained copy allocates)
   in an arm with no guard therefore moves out of the
   hidden scrutinee with TAKE_PATH instead of copying,
   provided the arm bindings name pairwise disjoint
   places: an at binding overlaps its sub-binding, and
   neither moves. A guard keeps every binding a copy,
   because its failure releases the bindings and the next
   arm tests the scrutinee again. A place reached through
   a reference or capture cell at runtime - a promoted
   payload, a reference field - is shared, and TAKE_PATH
   itself keeps the retained copy there, so the proof
   needs no alias analysis of the scrutinee value. */
int freya_compiler_wider_binding_type(const FreyaIrType *type) {
    return type != NULL &&
           (type->kind == FREYA_TYPE_STRUCT ||
            type->kind == FREYA_TYPE_TUPLE ||
            type->kind == FREYA_TYPE_ENUM);
}

#define FREYA_MAX_PATTERN_MOVE_BINDINGS 64
#define FREYA_MAX_PATTERN_MOVE_DEPTH 16

typedef struct {
    PatternStep steps[FREYA_MAX_PATTERN_MOVE_DEPTH];
    size_t step_count;
    int eligible;
} PatternMoveBinding;

typedef struct {
    PatternMoveBinding bindings[FREYA_MAX_PATTERN_MOVE_BINDINGS];
    size_t count;
    size_t next;
    int allowed;
    int elide_promotion;
    /* The scrutinee place is borrowed from the caller, so
       a binding the borrow scan registered may alias it
       instead of copying (compiler_borrow.c). */
    int borrowed_place;
} PatternMoveBindings;

static void collect_pattern_move_binding(PatternMoveBindings *moves,
                                 const FreyaIrPattern *pattern,
                                 const PatternStep *steps,
                                 size_t step_count) {
    PatternMoveBinding *binding;
    size_t i;
    if (!moves->allowed) {
        return;
    }
    if (moves->count >= FREYA_MAX_PATTERN_MOVE_BINDINGS ||
        step_count > FREYA_MAX_PATTERN_MOVE_DEPTH) {
        moves->allowed = 0;
        return;
    }
    binding = &moves->bindings[moves->count++];
    binding->step_count = step_count;
    for (i = 0; i < step_count; i++) {
        binding->steps[i] = steps[i];
    }
    binding->eligible =
        freya_compiler_wider_binding_type(pattern->type) &&
        !(pattern->is_reference && !moves->elide_promotion);
}

static void collect_pattern_move_bindings(PatternMoveBindings *moves,
                                  const FreyaIrPattern *pattern,
                                  PatternStep *steps,
                                  size_t step_count) {
    size_t i;
    if (pattern == NULL || step_count >= FREYA_MAX_PATTERN_DEPTH) {
        if (step_count >= FREYA_MAX_PATTERN_DEPTH) {
            moves->allowed = 0;
        }
        return;
    }
    switch (pattern->kind) {
    case FREYA_PATTERN_BINDING:
    case FREYA_PATTERN_NAME:
        collect_pattern_move_binding(moves, pattern, steps, step_count);
        break;
    case FREYA_PATTERN_AT:
        collect_pattern_move_binding(moves, pattern, steps, step_count);
        collect_pattern_move_bindings(moves, pattern->sub, steps,
                              step_count);
        break;
    case FREYA_PATTERN_VARIANT:
        if (pattern->sub != NULL) {
            steps[step_count].is_payload = 1;
            steps[step_count].field = 0;
            collect_pattern_move_bindings(moves, pattern->sub, steps,
                                  step_count + 1);
        }
        break;
    case FREYA_PATTERN_STRUCT:
        for (i = 0; i < pattern->fields.count; i++) {
            const FreyaIrPatternField *field =
                (const FreyaIrPatternField *)freya_vec_get(
                    &pattern->fields, i);
            steps[step_count].is_payload = 0;
            steps[step_count].field = field->field_index;
            collect_pattern_move_bindings(moves, field->pattern, steps,
                                  step_count + 1);
        }
        break;
    case FREYA_PATTERN_TUPLE:
        for (i = 0; i < pattern->elems.count; i++) {
            steps[step_count].is_payload = 0;
            steps[step_count].field = i;
            collect_pattern_move_bindings(
                moves,
                *(FreyaIrPattern *const *)freya_vec_get(
                    &pattern->elems, i),
                steps, step_count + 1);
        }
        break;
    default:
        break;
    }
}

static int pattern_move_paths_overlap(const PatternMoveBinding *left,
                              const PatternMoveBinding *right) {
    size_t i;
    size_t common = left->step_count < right->step_count
                        ? left->step_count
                        : right->step_count;
    for (i = 0; i < common; i++) {
        if (left->steps[i].is_payload !=
                right->steps[i].is_payload ||
            left->steps[i].field != right->steps[i].field) {
            return 0;
        }
    }
    return 1;
}

static void prove_pattern_move_bindings(PatternMoveBindings *moves,
                                const FreyaIrPattern *pattern,
                                int allowed, int elide_promotion,
                                int borrowed_place) {
    PatternStep steps[FREYA_MAX_PATTERN_DEPTH];
    size_t i;
    size_t j;
    memset(moves, 0, sizeof *moves);
    moves->allowed = allowed;
    moves->elide_promotion = elide_promotion;
    moves->borrowed_place = borrowed_place;
    collect_pattern_move_bindings(moves, pattern, steps, 0);
    if (!moves->allowed) {
        for (i = 0; i < moves->count; i++) {
            moves->bindings[i].eligible = 0;
        }
        return;
    }
    for (i = 0; i < moves->count; i++) {
        for (j = i + 1; j < moves->count; j++) {
            if (pattern_move_paths_overlap(&moves->bindings[i],
                                   &moves->bindings[j])) {
                moves->bindings[i].eligible = 0;
                moves->bindings[j].eligible = 0;
            }
        }
    }
}

/* Stores one binding of a pattern whose tests have
   passed. When promotion elision is proven for the match
   (compiler_move.c), a REFERENCE binding loads by value:
   nothing in the arms can observe the place identity the
   promotion would have created, so the cell and the
   materialized payload slot are never allocated. A wider
   binding the move proof admits takes its place out of
   the hidden scrutinee instead of copying it, and a wider
   immutable binding the borrow scan admits over a
   borrowed scrutinee aliases its place: no load or store
   is emitted, the slot stays void, and each field read
   walks the scrutinee place the scan proved stable. */
static void compile_pattern_binding(Compiler *compiler,
                                    const FreyaIrPattern *pattern,
                                    const ScrutineePlace *place,
                                    const PatternStep *steps,
                                    size_t step_count,
                                    FreyaSpan span,
                                    PatternMoveBindings *moves) {
    size_t slot;
    int take = moves->next < moves->count &&
               moves->bindings[moves->next].eligible;
    moves->next++;
    if (moves->borrowed_place &&
        place->prefix_count + step_count <=
            FREYA_MAX_ALIAS_STEPS &&
        freya_compiler_pattern_aliases(compiler, pattern)) {
        PathStep alias_steps[FREYA_MAX_ALIAS_STEPS];
        size_t i;
        for (i = 0; i < place->prefix_count; i++) {
            alias_steps[i] = place->prefix[i];
        }
        for (i = 0; i < step_count; i++) {
            PathStep *step =
                &alias_steps[place->prefix_count + i];
            step->is_index = 0;
            step->kind = steps[i].is_payload ? 2 : 0;
            step->field = steps[i].field;
            step->index = NULL;
        }
        freya_compiler_declare_alias_local(
            compiler, pattern->name, place->slot, alias_steps,
            place->prefix_count + step_count);
        return;
    }
    slot = freya_compiler_declare_local(compiler, pattern->name);
    if (pattern->is_reference && !moves->elide_promotion) {
        emit_pattern_load(compiler, place, steps,
                          step_count, span,
                          FREYA_OPCODE_LOAD_REFERENCE_PATH);
    } else {
        emit_pattern_load(
            compiler, place, steps, step_count, span,
            take ? FREYA_OPCODE_TAKE_PATH
                 : FREYA_OPCODE_LOAD_PATH);
    }
    if (pattern->is_mutable && pattern->is_captured) {
        freya_compiler_emit_op(compiler, FREYA_OPCODE_MAKE_CELL,
                               span);
    }
    freya_compiler_emit_store_local(compiler, slot, span);
}

static void compile_pattern_bindings(Compiler *compiler,
                                     const FreyaIrPattern *pattern,
                                     const ScrutineePlace *place,
                                     PatternStep *steps,
                                     size_t step_count,
                                     FreyaSpan span,
                                     PatternMoveBindings *moves) {
    size_t i;
    if (step_count >= FREYA_MAX_PATTERN_DEPTH) {
        freya_compiler_error(compiler, span,
            FREYA_DIAG_COMPILER_INTERNAL,
            "pattern is nested too deeply");
        return;
    }
    switch (pattern->kind) {
    case FREYA_PATTERN_BINDING:
    case FREYA_PATTERN_NAME:
        compile_pattern_binding(compiler, pattern,
                                place, steps,
                                step_count, span, moves);
        break;
    case FREYA_PATTERN_AT:
        compile_pattern_binding(compiler, pattern,
                                place, steps,
                                step_count, span, moves);
        compile_pattern_bindings(compiler, pattern->sub,
                                 place, steps,
                                 step_count, span, moves);
        break;
    case FREYA_PATTERN_VARIANT:
        if (pattern->sub != NULL) {
            steps[step_count].is_payload = 1;
            steps[step_count].field = 0;
            compile_pattern_bindings(compiler, pattern->sub,
                                     place, steps,
                                     step_count + 1, span,
                                     moves);
        }
        break;
    case FREYA_PATTERN_STRUCT:
        for (i = 0; i < pattern->fields.count; i++) {
            const FreyaIrPatternField *field =
                (const FreyaIrPatternField *)freya_vec_get(
                    &pattern->fields, i);
            steps[step_count].is_payload = 0;
            steps[step_count].field = field->field_index;
            compile_pattern_bindings(compiler, field->pattern,
                                     place, steps,
                                     step_count + 1, span,
                                     moves);
        }
        break;
    case FREYA_PATTERN_TUPLE:
        for (i = 0; i < pattern->elems.count; i++) {
            steps[step_count].is_payload = 0;
            steps[step_count].field = i;
            compile_pattern_bindings(
                compiler,
                *(FreyaIrPattern *const *)freya_vec_get(
                    &pattern->elems, i),
                place, steps, step_count + 1, span,
                moves);
        }
        break;
    default:
        break;
    }
}

static int pattern_has_reference_binding(
    const FreyaIrPattern *pattern) {
    size_t i;
    if (pattern == NULL) {
        return 0;
    }
    if (pattern->is_reference &&
        (pattern->kind == FREYA_PATTERN_BINDING ||
         pattern->kind == FREYA_PATTERN_NAME ||
         pattern->kind == FREYA_PATTERN_AT)) {
        return 1;
    }
    if (pattern_has_reference_binding(pattern->sub)) {
        return 1;
    }
    for (i = 0; i < pattern->fields.count; i++) {
        const FreyaIrPatternField *field =
            (const FreyaIrPatternField *)freya_vec_get(
                &pattern->fields, i);
        if (pattern_has_reference_binding(field->pattern)) {
            return 1;
        }
    }
    for (i = 0; i < pattern->elems.count; i++) {
        if (pattern_has_reference_binding(
                *(FreyaIrPattern *const *)freya_vec_get(
                    &pattern->elems, i))) {
            return 1;
        }
    }
    return 0;
}

/* Borrowed scrutinee proof. A wider scrutinee (structure,
   tuple, or enumeration, whose retained copy allocates its
   field or payload slots) that is a plain local or a field
   path from a plain local needs no hidden copy when no arm
   has a guard and no pattern binds by REFERENCE: the arm
   tests and the binding loads are pure borrowed walks and
   retained copies, so no user code runs between the point
   the scrutinee would have been copied and the point the
   chosen arm's bindings are stored, and nothing can
   observe that the tests read the scrutinee's own place
   instead of a snapshot. A guard the borrow scan proved
   stable (compiler_borrow.c) borrows the same way: it
   runs no user code that could mutate the place before
   the next arm tests again. Any other guard, and a
   REFERENCE binding, which promotes the place it names,
   keep the hidden local and its snapshot exactly. A
   last-use move already allocates nothing and keeps its
   move, and a reference-context, reference-result, or
   wrapped scrutinee keeps the promotion sequence.
   Bindings from a borrowed place copy with LOAD_PATH,
   never TAKE_PATH, or alias the place when the borrow
   scan admits the binding: the place is the caller's own,
   still live after the match. The root local keeps the
   scrutinee alive for every walk, including a collection
   a binding copy allocation triggers. */
static int prove_borrowed_scrutinee(Compiler *compiler,
                                    FreyaIrExpr *scrutinee,
                                    FreyaVec *arms,
                                    ScrutineePlace *place) {
    FreyaIrExpr *node = scrutinee;
    size_t depth = 0;
    size_t i;
    if (!freya_compiler_wider_binding_type(scrutinee->type) ||
        scrutinee->is_reference_context ||
        scrutinee->is_reference_result ||
        scrutinee->reference_wrap ||
        freya_compiler_expr_moves(compiler, scrutinee)) {
        return 0;
    }
    while (node->kind == FREYA_EXPR_FIELD) {
        if (depth == 64 || node->is_reference_context ||
            node->is_reference_result || node->reference_wrap ||
            node->left == NULL || node->left->type == NULL) {
            return 0;
        }
        if (node->left->type->kind == FREYA_TYPE_TUPLE) {
            if (node->text != NULL) {
                return 0;
            }
        } else if (node->left->type->kind == FREYA_TYPE_STRUCT &&
                   node->text != NULL) {
            int decl_index = freya_compiler_find_struct_index(
                compiler, node->left->type->struct_name);
            const FreyaIrStructDecl *decl;
            if (decl_index < 0) {
                return 0;
            }
            decl = compiler->compiled->structs[decl_index];
            if (freya_compiler_field_index(compiler, decl,
                                           node->text) >=
                decl->fields.count) {
                return 0;
            }
        } else {
            return 0;
        }
        depth++;
        node = node->left;
    }
    if (node->kind != FREYA_EXPR_NAME || node->text == NULL ||
        node->is_reference_context ||
        node->is_reference_result || node->reference_wrap ||
        !freya_compiler_resolve_local(compiler, node->text,
                                      &place->slot)) {
        return 0;
    }
    for (i = 0; i < arms->count; i++) {
        FreyaIrMatchArm *arm =
            (FreyaIrMatchArm *)freya_vec_get(arms, i);
        if ((arm->guard != NULL &&
             !freya_compiler_scrutinee_borrows_with_guard(
                 compiler, scrutinee)) ||
            pattern_has_reference_binding(arm->pattern)) {
            return 0;
        }
    }
    place->prefix_count = freya_compiler_collect_path_expr(
        compiler, scrutinee, place->prefix, &place->slot);
    /* A scrutinee rooted at a borrowed pattern binding
       collects that binding's steps ahead of the written
       field steps, so the prefix can exceed the depth. */
    return place->prefix_count >= depth;
}

void freya_compiler_compile_match(Compiler *compiler, FreyaIrExpr *scrutinee,
                          FreyaVec *arms, int is_expr, FreyaSpan span) {
    size_t mark = compiler->local_count;
    ScrutineePlace place;
    JumpList end_jumps = {NULL, 0, 0};
    size_t i;
    int elide_promotion;
    int move_allowed;
    int borrowed;
    place.slot = 0;
    place.prefix_count = 0;
    freya_compiler_scope_enter(compiler);
    elide_promotion =
        freya_compiler_expr_elides_promotion(compiler,
                                             scrutinee);
    borrowed = !elide_promotion &&
               prove_borrowed_scrutinee(compiler, scrutinee,
                                        arms, &place);
    if (borrowed) {
        /* No hidden local and no release at the end of the
           match: the place belongs to the scrutinee's own
           binding, whose scope releases it. Bindings copy
           or alias the place, so the pattern move proof
           stays off. */
        move_allowed = 0;
    } else {
        /* A proven promotion elision compiles the
           scrutinee as the value it is: the reference
           context would promote the scrutinee place
           itself before the pattern bindings promote the
           payload, and the scrutinee read may also move
           as the binding's last use. */
        int reference_context = scrutinee->is_reference_context;
        if (elide_promotion) {
            scrutinee->is_reference_context = 0;
        }
        freya_compiler_compile_expr(compiler, scrutinee);
        scrutinee->is_reference_context = reference_context;
        move_allowed = elide_promotion || !reference_context;
        place.slot =
            freya_compiler_declare_local(compiler, NULL);
        place.prefix_count = 0;
        freya_compiler_emit_store_local(compiler, place.slot,
                                        span);
    }
    for (i = 0; i < arms->count; i++) {
        FreyaIrMatchArm *arm = (FreyaIrMatchArm *)freya_vec_get(arms, i);
        JumpList fail_jumps = {NULL, 0, 0};
        PatternStep steps[FREYA_MAX_PATTERN_DEPTH];
        size_t arm_mark;
        size_t guard_fail = (size_t)-1;
        compile_pattern_test(compiler, arm->pattern, &place,
                             steps, 0, &fail_jumps, span);
        arm_mark = compiler->local_count;
        freya_compiler_scope_enter(compiler);
        {
            PatternMoveBindings moves;
            prove_pattern_move_bindings(&moves, arm->pattern,
                                move_allowed &&
                                    arm->guard == NULL,
                                elide_promotion, borrowed);
            compile_pattern_bindings(compiler, arm->pattern,
                                     &place, steps, 0,
                                     span, &moves);
        }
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
            freya_compiler_locals_truncate(compiler, arm_mark);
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
