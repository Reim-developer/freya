#include "compiler/internal.h"

#include "compiler/monomorphize.h"
#include "core/alloc.h"

#include <stdlib.h>
#include <string.h>

/* Expression and call compilation. Patterns and match arms
   live in compiler_pattern.c. */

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

/* Borrowed tag test on a local place: ENUM_TAG_PATH with
   no steps reads the variant from the slot itself, where
   LOAD_LOCAL plus ENUM_TAG copied a wider payload only
   to read and release it. */
void freya_compiler_emit_enum_tag_local(Compiler *compiler,
                                        size_t slot,
                                        FreyaSpan span) {
    freya_compiler_emit_path_op(compiler,
                                FREYA_OPCODE_ENUM_TAG_PATH, span,
                                NULL, 0, slot);
}

/* Whether an argument expression mentions a name. A method
   receiver in a plain local slot moves into the call instead
   of copying (see the method call below), which leaves the
   slot void while the arguments evaluate, so an argument
   that reads the receiver by name must keep the copying
   load. The walk is conservative: a lambda argument, a
   shadowed binding of the same name, and a match arm body
   all count as mentions, because the copying load is always
   correct and only the move needs the proof. */
static int expr_mentions_name(const FreyaIrExpr *expr,
                              const char *name) {
    size_t i;
    if (expr == NULL) {
        return 0;
    }
    if (expr->lambda != NULL) {
        return 1;
    }
    if (expr->kind == FREYA_EXPR_NAME && expr->text != NULL &&
        strcmp(expr->text, name) == 0) {
        return 1;
    }
    if (expr_mentions_name(expr->left, name) ||
        expr_mentions_name(expr->right, name)) {
        return 1;
    }
    for (i = 0; i < expr->args.count; i++) {
        if (expr_mentions_name(
                *(FreyaIrExpr *const *)freya_vec_get(&expr->args, i),
                name)) {
            return 1;
        }
    }
    for (i = 0; i < expr->fields.count; i++) {
        const FreyaIrFieldInit *init =
            (const FreyaIrFieldInit *)freya_vec_get(&expr->fields, i);
        if (expr_mentions_name(init->value, name)) {
            return 1;
        }
    }
    for (i = 0; i < expr->arms.count; i++) {
        const FreyaIrMatchArm *arm =
            (const FreyaIrMatchArm *)freya_vec_get(&expr->arms, i);
        if (arm->body.count > 0 ||
            expr_mentions_name(arm->guard, name) ||
            expr_mentions_name(arm->value, name)) {
            return 1;
        }
    }
    return 0;
}

FreyaOpcode freya_compiler_binary_opcode(FreyaOp op, const FreyaIrType *left_type,
                                 const FreyaIrType *right_type) {
    FreyaTypeKind kind = left_type->kind;
    int is_float = freya_kind_is_float(kind);
    int is_string = kind == FREYA_TYPE_STRING;
    int is_boolean = kind == FREYA_TYPE_BOOLEAN;
    switch (op) {
    case FREYA_OP_ADD:
        return (is_string || kind == FREYA_TYPE_CHARACTER) &&
                       (right_type->kind == FREYA_TYPE_STRING ||
                        right_type->kind == FREYA_TYPE_CHARACTER)
                   ? FREYA_OPCODE_CONCAT
                         : is_float ? FREYA_OPCODE_ADD_FLOAT : FREYA_OPCODE_ADD_INTEGER;
    case FREYA_OP_SUB:
        return is_float ? FREYA_OPCODE_SUB_FLOAT : FREYA_OPCODE_SUB_INTEGER;
    case FREYA_OP_MUL:
        if ((left_type->kind == FREYA_TYPE_STRING &&
             right_type->kind == FREYA_TYPE_INTEGER) ||
            (left_type->kind == FREYA_TYPE_INTEGER &&
             right_type->kind == FREYA_TYPE_STRING)) {
            return FREYA_OPCODE_REPEAT_STRING;
        }
        return is_float ? FREYA_OPCODE_MUL_FLOAT : FREYA_OPCODE_MUL_INTEGER;
    case FREYA_OP_DIV:
        return is_float ? FREYA_OPCODE_DIV_FLOAT : FREYA_OPCODE_DIV_INTEGER;
    case FREYA_OP_MOD:
        return FREYA_OPCODE_MOD_INTEGER;
    case FREYA_OP_BIT_AND:
        return FREYA_OPCODE_BIT_AND_INTEGER;
    case FREYA_OP_BIT_OR:
        return FREYA_OPCODE_BIT_OR_INTEGER;
    case FREYA_OP_BIT_XOR:
        return FREYA_OPCODE_BIT_XOR_INTEGER;
    case FREYA_OP_SHL:
        return FREYA_OPCODE_SHL_INTEGER;
    case FREYA_OP_SHR:
        return FREYA_OPCODE_SHR_INTEGER;
    case FREYA_OP_POW:
        return is_float ? FREYA_OPCODE_POW_FLOAT : FREYA_OPCODE_POW_INTEGER;
    case FREYA_OP_FLOOR_DIV:
        return is_float ? FREYA_OPCODE_FLOOR_DIV_FLOAT
                        : FREYA_OPCODE_FLOOR_DIV_INTEGER;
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
        case FREYA_TYPE_BOOLEAN: return FREYA_OPCODE_CONTAINS_BOOLEAN;
        case FREYA_TYPE_STRING: return FREYA_OPCODE_CONTAINS_STRING;
        case FREYA_TYPE_ENUM: return FREYA_OPCODE_CONTAINS_ENUM;
        case FREYA_TYPE_RANGE: return FREYA_OPCODE_CONTAINS_RANGE;
        default: return FREYA_OPCODE_CONTAINS_INTEGER;
        }
    case FREYA_OP_EQ:
        /* Contents equality: containers, tuples, and
           enumerations compare recursively across the bare
           and SHARED forms in the collection helper. */
        return kind == FREYA_TYPE_ARRAY || kind == FREYA_TYPE_MAP ||
                       kind == FREYA_TYPE_SET ||
                       kind == FREYA_TYPE_TUPLE ||
                       kind == FREYA_TYPE_ENUM
                   ? FREYA_OPCODE_EQ_COLLECTION
                   : is_string ? FREYA_OPCODE_EQ_STRING
                         : is_float ? FREYA_OPCODE_EQ_FLOAT
                                    : is_boolean ? FREYA_OPCODE_EQ_BOOLEAN
                                    : kind == FREYA_TYPE_RANGE
                                          ? FREYA_OPCODE_EQ_RANGE
                                          : FREYA_OPCODE_EQ_INTEGER;
    case FREYA_OP_NE:
        return kind == FREYA_TYPE_ARRAY || kind == FREYA_TYPE_MAP ||
                       kind == FREYA_TYPE_SET ||
                       kind == FREYA_TYPE_TUPLE ||
                       kind == FREYA_TYPE_ENUM
                   ? FREYA_OPCODE_EQ_COLLECTION
                   : is_string ? FREYA_OPCODE_NE_STRING
                         : is_float ? FREYA_OPCODE_NE_FLOAT
                                    : is_boolean ? FREYA_OPCODE_NE_BOOLEAN
                                    : kind == FREYA_TYPE_RANGE
                                          ? FREYA_OPCODE_NE_RANGE
                                          : FREYA_OPCODE_NE_INTEGER;
    case FREYA_OP_LT:
        return is_string ? FREYA_OPCODE_LT_STRING
                         : is_float ? FREYA_OPCODE_LT_FLOAT : FREYA_OPCODE_LT_INTEGER;
    case FREYA_OP_LE:
        return is_string ? FREYA_OPCODE_LE_STRING
                         : is_float ? FREYA_OPCODE_LE_FLOAT : FREYA_OPCODE_LE_INTEGER;
    case FREYA_OP_GT:
        return is_string ? FREYA_OPCODE_GT_STRING
                         : is_float ? FREYA_OPCODE_GT_FLOAT : FREYA_OPCODE_GT_INTEGER;
    case FREYA_OP_GE:
        return is_string ? FREYA_OPCODE_GE_STRING
                         : is_float ? FREYA_OPCODE_GE_FLOAT : FREYA_OPCODE_GE_INTEGER;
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
    if (type->kind == FREYA_TYPE_DYNAMIC) {
        /* dynamic Iterator OF T: the iterator state pulls next through
           the vtable slot the checker recorded. A dynamic
           iterator in a reference field compiles to its
           cell; the state wraps the pointee shell, whose
           advance is visible through the field. */
        freya_compiler_compile_expr(compiler, expr);
        if (expr->is_reference_context) {
            freya_compiler_emit_op(
                compiler, FREYA_OPCODE_DEREF_REFERENCE,
                expr->span);
        }
        freya_compiler_emit_op(compiler, FREYA_OPCODE_MAKE_ITERATOR, expr->span);
        freya_compiler_emit_byte(compiler, (uint8_t)FREYA_ITER_SOURCE_DYNAMIC, expr->span);
        freya_compiler_emit_u16(compiler, owner->variant_index, expr->span);
        return;
    }
    freya_compiler_compile_expr(compiler, expr);
    if (owner->trait_name != NULL &&
        owner->resolved_name != NULL) {
        /* The checker selected an exact-form Iterator
           implement for this receiver, including a bare or
           SHARED container: next supplies the elements, not
           the builtin container snapshot. The adapter owns
           the receiver value, so mutable SELF writes back
           into the iterator state; a SHARED shell is still
           observed through its aliases. */
        int index = freya_compiler_find_function_index(
            compiler, owner->resolved_name);
        kind = FREYA_ITER_SOURCE_USER;
        aux = index >= 0 ? (size_t)index : 0;
        if (index < 0) freya_compiler_error(compiler, expr->span,
            FREYA_DIAG_COMPILER_INTERNAL, "unknown iterator next method");
    } else if (type->kind == FREYA_TYPE_MAP ||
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
            FREYA_DIAG_COMPILER_INTERNAL, "unknown iterator next method");
    }
    freya_compiler_emit_op(compiler, FREYA_OPCODE_MAKE_ITERATOR, expr->span);
    freya_compiler_emit_byte(compiler, (uint8_t)kind, expr->span);
    freya_compiler_emit_u16(compiler, aux, expr->span);
}

static size_t core_aux_index(Compiler *compiler, FreyaIrExpr *expr) {
    FreyaIrType *result = expr->type;
    int index;
    if (expr->core_method == FREYA_CORE_ITER_SUM_INTEGER ||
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

/* Map get_or, and the fused form of map.get(key).value_or(d):
   evaluate the receiver and the key, probe the map, then
   evaluate the default, then select. The probe leaves the
   stored value (retained) or void on the stack, so no Maybe
   enumeration is allocated and no value_or dispatch runs, while
   the observable order is exactly the unfused sequence's: the
   lookup happens before the default evaluates (a default that
   mutates the map cannot change the answer), the default
   evaluates whether or not the key is present, and an error in
   the default propagates with its own span. A stored void is
   indistinguishable from the absent marker, which is sound
   because the default of a void-valued map is void too. */
static void compile_map_get_or(Compiler *compiler,
                               FreyaIrExpr *receiver,
                               FreyaIrExpr *key,
                               FreyaIrExpr *fallback,
                               FreyaSpan probe_span,
                               FreyaSpan select_span) {
    freya_compiler_compile_expr(compiler, receiver);
    freya_compiler_compile_expr(compiler, key);
    freya_compiler_emit_op(compiler, FREYA_OPCODE_MAP_GET_OR_PROBE,
                           probe_span);
    freya_compiler_compile_expr(compiler, fallback);
    freya_compiler_emit_op(compiler, FREYA_OPCODE_MAP_GET_OR_SELECT,
                           select_span);
}

static int is_mutating_core_method(int method) {
    return method == FREYA_CORE_ARRAY_PUSH ||
           method == FREYA_CORE_ARRAY_POP ||
           method == FREYA_CORE_ARRAY_INSERT ||
           method == FREYA_CORE_ARRAY_REMOVE ||
           method == FREYA_CORE_ARRAY_SORT ||
           method == FREYA_CORE_ARRAY_REVERSE ||
           method == FREYA_CORE_MAP_INSERT ||
           method == FREYA_CORE_MAP_REMOVE ||
           method == FREYA_CORE_SET_ADD ||
           method == FREYA_CORE_SET_REMOVE ||
           method == FREYA_CORE_COLLECTION_CLEAR ||
           method == FREYA_CORE_ARRAY_CLEAR;
}

/* A mutating method on a bare place (a field, tuple
   element, array element, or map entry path rooted at a
   local): snapshot the receiver into a hidden local, run
   the method with writeback to that local, then store the
   updated value back into the place. The index and key
   operands evaluate once, before the snapshot, and stay
   in hidden locals for the store, so an argument cannot
   change which place the write-back lands in. The method
   copy-on-writes against the place's own reference, so no
   other bare alias observes the mutation, and the store
   lands the clone in exactly this place. A SHARED
   receiver needs no store: the shell mutation is the
   update, and storing back could clobber a place an
   argument replaced, so callers skip the store for it.
   An asynchronous or generator method captures SELF by
   value and its mutations do not write back, so storing
   the snapshot back at the call is the whole update. */
/* Prepare a place rooted at a local: evaluate its index
   and key operands once into hidden locals and declare
   the hidden receiver local. With snapshot, also load
   the place into the hidden local, push it as the
   receiver operand, and enter the scope place_receiver_end
   leaves; without it the hidden local starts void and
   the caller reloads with freya_compiler_place_load,
   as a FOR place iterator does before each next call.
   Returns NULL when the place is not rooted at a local,
   emitting nothing. */
static PlaceReceiver *place_prepare(Compiler *compiler,
                                    FreyaIrExpr *place_expr,
                                    FreyaSpan span,
                                    int snapshot) {
    FreyaIrExpr *root = place_expr;
    PlaceReceiver *place;
    size_t index_count = 0;
    size_t i;
    if (root == NULL ||
        (root->kind != FREYA_EXPR_FIELD &&
         root->kind != FREYA_EXPR_INDEX)) {
        return NULL;
    }
    while (root->kind == FREYA_EXPR_FIELD ||
           root->kind == FREYA_EXPR_INDEX) {
        root = root->left;
        if (root == NULL) {
            return NULL;
        }
    }
    place = (PlaceReceiver *)freya_xmalloc(sizeof *place);
    if (root->kind != FREYA_EXPR_NAME ||
        !freya_compiler_resolve_local(compiler, root->text,
                                      &place->root_slot)) {
        free(place);
        return NULL;
    }
    place->step_count = freya_compiler_collect_path_expr(
        compiler, place_expr, place->steps, &place->root_slot);
    place->mark = compiler->local_count;
    if (snapshot) {
        freya_compiler_scope_enter(compiler);
    }
    for (i = 0; i < place->step_count; i++) {
        if (place->steps[i].is_index) {
            freya_compiler_compile_expr(compiler,
                                        place->steps[i].index);
            place->index_slots[index_count] =
                freya_compiler_declare_local(compiler, NULL);
            freya_compiler_emit_store_local(
                compiler, place->index_slots[index_count],
                span);
            index_count++;
        }
    }
    if (!snapshot) {
        freya_compiler_emit_op(compiler, FREYA_OPCODE_VOID,
                               span);
        place->hidden =
            freya_compiler_declare_local(compiler, NULL);
        freya_compiler_emit_store_local(compiler,
                                        place->hidden, span);
        return place;
    }
    index_count = 0;
    for (i = 0; i < place->step_count; i++) {
        if (place->steps[i].is_index) {
            freya_compiler_emit_load_local(
                compiler, place->index_slots[index_count++],
                span);
        }
    }
    freya_compiler_emit_path_op(compiler, FREYA_OPCODE_LOAD_PATH,
                                span, place->steps,
                                place->step_count,
                                place->root_slot);
    place->hidden = freya_compiler_declare_local(compiler, NULL);
    freya_compiler_emit_store_local(compiler, place->hidden,
                                    span);
    freya_compiler_emit_load_local(compiler, place->hidden,
                                   span);
    return place;
}

PlaceReceiver *freya_compiler_place_prepare(
    Compiler *compiler, FreyaIrExpr *place, FreyaSpan span) {
    return place_prepare(compiler, place, span, 0);
}

/* Reload the place into the hidden local, so a body
   mutation or replacement of the place is what the next
   advance mutates. */
void freya_compiler_place_load(Compiler *compiler,
                               PlaceReceiver *place,
                               FreyaSpan span) {
    size_t index_count = 0;
    size_t i;
    for (i = 0; i < place->step_count; i++) {
        if (place->steps[i].is_index) {
            freya_compiler_emit_load_local(
                compiler, place->index_slots[index_count++],
                span);
        }
    }
    freya_compiler_emit_path_op(compiler, FREYA_OPCODE_LOAD_PATH,
                                span, place->steps,
                                place->step_count,
                                place->root_slot);
    freya_compiler_emit_store_local(compiler, place->hidden,
                                    span);
}

/* Store the mutated receiver back into its place. The
   call result stays below the store operands. */
void freya_compiler_place_store(Compiler *compiler,
                                PlaceReceiver *place,
                                FreyaSpan span) {
    size_t index_count = 0;
    size_t i;
    freya_compiler_emit_load_local(compiler, place->hidden,
                                   span);
    for (i = 0; i < place->step_count; i++) {
        if (place->steps[i].is_index) {
            freya_compiler_emit_load_local(
                compiler, place->index_slots[index_count++],
                span);
        }
    }
    freya_compiler_emit_path_op(compiler, FREYA_OPCODE_STORE_PATH,
                                span, place->steps,
                                place->step_count,
                                place->root_slot);
}

void freya_compiler_place_free(PlaceReceiver *place) {
    free(place);
}

/* Snapshot the receiver place and push it as the receiver
   operand. */
static PlaceReceiver *place_receiver_begin(Compiler *compiler,
                                           FreyaIrExpr *expr) {
    return place_prepare(compiler, expr->left, expr->span, 1);
}

static void place_receiver_store(Compiler *compiler,
                                 FreyaIrExpr *expr,
                                 PlaceReceiver *place) {
    freya_compiler_place_store(compiler, place, expr->span);
}

static void place_receiver_end(Compiler *compiler,
                               FreyaIrExpr *expr,
                               PlaceReceiver *place) {
    freya_compiler_scope_leave(compiler, place->mark,
                               expr->span);
    free(place);
}

static int compile_bare_place_core_method(Compiler *compiler,
                                          FreyaIrExpr *expr) {
    PlaceReceiver *place;
    size_t i;
    if (!is_mutating_core_method(expr->core_method) ||
        expr->left == NULL || expr->left->type == NULL ||
        expr->left->type->is_shared ||
        (expr->left->type->kind != FREYA_TYPE_ARRAY &&
         expr->left->type->kind != FREYA_TYPE_MAP &&
         expr->left->type->kind != FREYA_TYPE_SET)) {
        return 0;
    }
    place = place_receiver_begin(compiler, expr);
    if (place == NULL) {
        return 0;
    }
    for (i = 0; i < expr->args.count; i++) {
        freya_compiler_compile_expr(
            compiler, *(FreyaIrExpr **)freya_vec_get(&expr->args, i));
    }
    freya_compiler_emit_op(compiler, FREYA_OPCODE_CALL_CORE_METHOD,
                           expr->span);
    freya_compiler_emit_u16(compiler, (size_t)expr->core_method,
                            expr->span);
    freya_compiler_emit_u16(compiler, expr->args.count + 1,
                            expr->span);
    freya_compiler_emit_u16(compiler, place->hidden, expr->span);
    {
        /* A comparator sort names its receiver place after
           the fixed operands, so the sort guard distinguishes
           this exact place from a bare copy of the same spine
           at another field, index, or payload place. */
        int sort_place =
            expr->core_method == FREYA_CORE_ARRAY_SORT &&
            expr->args.count == 1;
        freya_compiler_emit_u16(
            compiler,
            core_aux_index(compiler, expr) |
                (sort_place ? FREYA_CORE_AUX_SORT_PLACE : 0),
            expr->span);
        if (sort_place) {
            size_t index_at = 0;
            freya_compiler_emit_u16(compiler, place->root_slot,
                                    expr->span);
            freya_compiler_emit_u16(compiler, place->step_count,
                                    expr->span);
            for (i = 0; i < place->step_count; i++) {
                freya_compiler_emit_byte(
                    compiler, (uint8_t)place->steps[i].kind,
                    expr->span);
                freya_compiler_emit_u16(
                    compiler, place->steps[i].field, expr->span);
            }
            for (i = 0; i < place->step_count; i++) {
                if (place->steps[i].is_index) {
                    freya_compiler_emit_u16(
                        compiler, place->index_slots[index_at++],
                        expr->span);
                }
            }
        }
    }
    place_receiver_store(compiler, expr, place);
    place_receiver_end(compiler, expr, place);
    return 1;
}

static void compile_core_method(Compiler *compiler, FreyaIrExpr *expr) {
    size_t i;
    if (expr->core_method == FREYA_CORE_MAP_GET_OR &&
        expr->args.count == 2) {
        compile_map_get_or(
            compiler, expr->left,
            *(FreyaIrExpr **)freya_vec_get(&expr->args, 0),
            *(FreyaIrExpr **)freya_vec_get(&expr->args, 1),
            expr->span, expr->span);
        return;
    }
    if (expr->core_method == FREYA_CORE_OPTION_VALUE_OR &&
        expr->args.count == 1 && expr->left != NULL &&
        expr->left->kind == FREYA_EXPR_METHOD_CALL &&
        expr->left->core_method == FREYA_CORE_MAP_GET &&
        expr->left->args.count == 1) {
        compile_map_get_or(
            compiler, expr->left->left,
            *(FreyaIrExpr **)freya_vec_get(&expr->left->args, 0),
            *(FreyaIrExpr **)freya_vec_get(&expr->args, 0),
            expr->left->span, expr->span);
        return;
    }
    size_t writeback = 0xFFFFu;
    size_t argc;
    size_t mark = compiler->local_count;
    size_t hidden = 0;
    if (expr->receiver_is_reference) {
        /* The receiver is a reference field: hold its cell in a
           hidden local, pass the pointee, and write the updated
           receiver back through the cell. */
        freya_compiler_scope_enter(compiler);
        freya_compiler_compile_expr(compiler, expr->left);
        hidden = freya_compiler_declare_local(compiler, NULL);
        freya_compiler_emit_store_local(compiler, hidden,
                                        expr->span);
        freya_compiler_emit_load_local(compiler, hidden,
                                       expr->span);
        for (i = 0; i < expr->args.count; i++) {
            freya_compiler_compile_expr(
                compiler,
                *(FreyaIrExpr **)freya_vec_get(&expr->args, i));
        }
        if (is_mutating_core_method(expr->core_method)) {
            writeback = hidden;
        }
        argc = expr->args.count + 1;
        freya_compiler_emit_op(compiler,
                               FREYA_OPCODE_CALL_CORE_METHOD,
                               expr->span);
        freya_compiler_emit_u16(compiler,
                                (size_t)expr->core_method,
                                expr->span);
        freya_compiler_emit_u16(compiler, argc, expr->span);
        freya_compiler_emit_u16(compiler, writeback, expr->span);
        freya_compiler_emit_u16(
            compiler, core_aux_index(compiler, expr), expr->span);
        freya_compiler_scope_leave(compiler, mark, expr->span);
        return;
    }
    if (compile_bare_place_core_method(compiler, expr)) {
        return;
    }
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
        if (is_mutating_core_method(expr->core_method) &&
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
                   expr->std_id == FREYA_STD_ASYNC_TCP_CONNECT ||
                   expr->std_id == FREYA_STD_ASYNC_TCP_READ ||
                   expr->std_id == FREYA_STD_ASYNC_TCP_WRITE ||
                   expr->std_id ==
                       FREYA_STD_ASYNC_TCP_READ_BYTES ||
                   expr->std_id ==
                       FREYA_STD_ASYNC_TCP_WRITE_BYTES ||
                   expr->std_id == FREYA_STD_ASYNC_TCP_ACCEPT ||
                   expr->std_id ==
                       FREYA_STD_ASYNC_PROCESS_COMMAND ||
                   expr->std_id == FREYA_STD_ASYNC_PROCESS_SPAWN ||
                   expr->std_id ==
                       FREYA_STD_ASYNC_PROCESS_SPAWN_PIPED ||
                   expr->std_id == FREYA_STD_ASYNC_PROCESS_WAIT ||
                   expr->std_id ==
                       FREYA_STD_ASYNC_PROCESS_WRITE_STDIN ||
                   expr->std_id ==
                       FREYA_STD_ASYNC_PROCESS_READ_PIPE ||
                   expr->std_id == FREYA_STD_ASYNC_RECV) {
            /* The result enum is the Future element type; its
               declaration name is the monomorphized
               instantiation, not the bare "Result"/"Maybe". */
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
        else if (strcmp(name, "assert") == 0) builtin = FREYA_BUILTIN_ASSERT;
        else if (strcmp(name, "assert_eq") == 0) builtin = FREYA_BUILTIN_ASSERT_EQ;
        else if (strcmp(name, "assert_ne") == 0) builtin = FREYA_BUILTIN_ASSERT_NE;
        else if (strcmp(name, "assert_true") == 0) builtin = FREYA_BUILTIN_ASSERT_TRUE;
        else if (strcmp(name, "assert_false") == 0) builtin = FREYA_BUILTIN_ASSERT_FALSE;
        else if (strcmp(name, "panic") == 0) builtin = FREYA_BUILTIN_PANIC;
        else if (strcmp(name, "abs") == 0) {
            builtin = freya_kind_is_float(expr->type->kind)
                          ? FREYA_BUILTIN_ABS_FLOAT : FREYA_BUILTIN_ABS_INTEGER;
        } else if (strcmp(name, "min") == 0) {
            builtin = freya_kind_is_float(expr->type->kind)
                          ? FREYA_BUILTIN_MIN_FLOAT : FREYA_BUILTIN_MIN_INTEGER;
        } else if (strcmp(name, "max") == 0) {
            builtin = freya_kind_is_float(expr->type->kind)
                          ? FREYA_BUILTIN_MAX_FLOAT : FREYA_BUILTIN_MAX_INTEGER;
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
                FREYA_DIAG_COMPILER_INTERNAL, "unknown function");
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
            FREYA_DIAG_COMPILER_INTERNAL, "unknown trait method");
        index = 0;
    }
    freya_compiler_emit_op(compiler, FREYA_OPCODE_CALL_METHOD, span);
    freya_compiler_emit_u16(compiler, (size_t)index, span);
    freya_compiler_emit_u16(compiler, argc, span);
    freya_compiler_emit_u16(compiler, 0xFFFFu, span);
}

static void compile_expr_inner(Compiler *compiler,
                               FreyaIrExpr *expr);

/* A value that builds a wider-payload enumeration
   directly, such as Some(NEW Wide(...)) into a Maybe OF
   Wide structure field or tuple element, fuses its
   payload slot into the tail of the containing
   allocation instead of paying a separate one-slot
   allocation and the BUILD_ENUM helper per rebuild.
   Returns the payload expression to compile in place
   of the enumeration, or NULL when the value keeps the
   ordinary construction: a single-word payload already
   rides inline in the enum value, a reference-context
   value names a place the fused slot cannot be, and an
   unresolvable enum declaration has no tail to fuse
   into. At most 31 fields or elements fuse per
   construction; the rest build ordinarily. */
#define FREYA_MAX_FUSED_FIELDS 31

static FreyaIrExpr *fused_enum_payload(Compiler *compiler,
                                       FreyaIrExpr *value,
                                       int *enum_index) {
    FreyaIrExpr *payload;
    if (value == NULL ||
        value->kind != FREYA_EXPR_ENUM_VARIANT ||
        value->args.count != 1 || value->is_reference_context ||
        value->reference_wrap || value->is_reference_result) {
        return NULL;
    }
    payload = *(FreyaIrExpr **)freya_vec_get(&value->args, 0);
    if (payload == NULL || payload->type == NULL ||
        (payload->type->kind != FREYA_TYPE_STRUCT &&
         payload->type->kind != FREYA_TYPE_TUPLE &&
         payload->type->kind != FREYA_TYPE_ENUM &&
         payload->type->kind != FREYA_TYPE_RANGE) ||
        payload->is_reference_context || payload->reference_wrap ||
        payload->is_reference_result) {
        return NULL;
    }
    *enum_index =
        freya_compiler_find_enum_index(compiler,
                                       value->resolved_name);
    return *enum_index >= 0 ? payload : NULL;
}

/* The structure field form: a reference field names a
   place the fused slot cannot be, and an unresolvable
   field declaration has no tail to fuse into. */
static FreyaIrExpr *fused_field_payload(
    Compiler *compiler, const FreyaIrStructDecl *decl,
    const FreyaIrFieldInit *init, int *enum_index) {
    size_t i;
    if (decl == NULL || init->value == NULL) {
        return NULL;
    }
    for (i = 0; i < decl->fields.count; i++) {
        const FreyaIrStructField *field =
            (const FreyaIrStructField *)freya_vec_get(
                &decl->fields, i);
        if (strcmp(init->name, field->name) == 0) {
            if (field->is_reference) {
                return NULL;
            }
            break;
        }
    }
    if (i >= decl->fields.count) {
        return NULL;
    }
    return fused_enum_payload(compiler, init->value,
                              enum_index);
}

/* The fused descriptors of one construction: stack
   position, enum index, and variant per fused field
   or element, in source order. */
typedef struct {
    size_t positions[FREYA_MAX_FUSED_FIELDS];
    int enums[FREYA_MAX_FUSED_FIELDS];
    size_t variants[FREYA_MAX_FUSED_FIELDS];
    size_t count;
} FusedFields;

/* Compiles one construction value, fusing it into the
   descriptors at its stack position when it builds a
   wider-payload enumeration directly and the fused
   cap has room; otherwise the value compiles
   ordinarily. The caller supplies the payload test:
   fused_field_payload for a structure field
   initializer, fused_enum_payload for a tuple
   element. */
static void compile_fused_value(Compiler *compiler,
                                FreyaIrExpr *value,
                                FreyaIrExpr *payload,
                                int enum_index, size_t position,
                                FusedFields *fused) {
    if (payload != NULL &&
        fused->count < FREYA_MAX_FUSED_FIELDS) {
        fused->positions[fused->count] = position;
        fused->enums[fused->count] = enum_index;
        fused->variants[fused->count] = value->variant_index;
        fused->count++;
        freya_compiler_compile_expr(compiler, payload);
    } else {
        freya_compiler_compile_expr(compiler, value);
    }
}

static void emit_fused_descriptors(Compiler *compiler,
                                   const FusedFields *fused,
                                   FreyaSpan span) {
    size_t k;
    freya_compiler_emit_u16(compiler, fused->count, span);
    for (k = 0; k < fused->count; k++) {
        freya_compiler_emit_u16(compiler, fused->positions[k],
                                span);
        freya_compiler_emit_u16(
            compiler, (size_t)fused->enums[k], span);
        freya_compiler_emit_u16(compiler, fused->variants[k],
                                span);
    }
}

/* Compiles the field values of a structure construction
   onto the stack and returns how many values it pushed:
   supplied field values in source order, a fused
   wider-payload enumeration field compiling its payload
   in place of the enumeration, then omitted fields
   evaluating their field initializer in declaration
   order. The one exception is a constructor prologue
   construction, which supplies no fields: every
   initializer evaluates in declaration order before the
   constructor body, and a field without an initializer
   takes an internal placeholder that definite
   assignment proves is assigned before any read or
   exit. BUILD_STRUCT, BUILD_STRUCT_FUSED, and the
   structure payload of BUILD_ENUM_FUSED share the
   sequence; only the closing instruction differs. */
static size_t compile_construction_values(
    Compiler *compiler, FreyaIrExpr *expr,
    const FreyaIrStructDecl *decl, FusedFields *fused) {
    size_t emitted = expr->fields.count;
    size_t i;
    fused->count = 0;
    for (i = 0; i < expr->fields.count; i++) {
        FreyaIrFieldInit *init =
            (FreyaIrFieldInit *)freya_vec_get(&expr->fields, i);
        int enum_index = -1;
        FreyaIrExpr *payload = fused_field_payload(
            compiler, decl, init, &enum_index);
        compile_fused_value(compiler, init->value, payload,
                            enum_index, i, fused);
    }
    if (decl != NULL) { /* omitted fields */
        size_t f;
        for (f = 0; f < decl->fields.count; f++) {
            const FreyaIrStructField *field =
                (const FreyaIrStructField *)freya_vec_get(
                    &decl->fields, f);
            int provided = 0;
            for (i = 0; i < expr->fields.count; i++) {
                FreyaIrFieldInit *init =
                    (FreyaIrFieldInit *)freya_vec_get(
                        &expr->fields, i);
                if (strcmp(init->name, field->name) == 0) {
                    provided = 1;
                }
            }
            if (!provided) {
                if (field->initializer != NULL) {
                    /* An omitted wider-payload enumeration
                       field fuses its initializer payload
                       into the tail exactly as a supplied
                       field does; a reference field names
                       a place the fused slot cannot be. */
                    int enum_index = -1;
                    FreyaIrExpr *payload =
                        field->is_reference
                            ? NULL
                            : fused_enum_payload(
                                  compiler,
                                  field->initializer,
                                  &enum_index);
                    compile_fused_value(
                        compiler, field->initializer, payload,
                        enum_index, emitted, fused);
                    if (field->is_reference &&
                        field->initializer->reference_wrap) {
                        freya_compiler_emit_op(
                            compiler, FREYA_OPCODE_MAKE_REFERENCE,
                            expr->span);
                    }
                } else {
                    /* Constructor placeholder only: the
                       checker rejects every other omitted
                       field without an initializer, and
                       definite assignment proves this
                       slot is assigned before it can be
                       read or escape. */
                    freya_compiler_emit_zero_value(
                        compiler, field->type, expr->span, 0);
                    if (field->is_reference) {
                        freya_compiler_emit_op(
                            compiler, FREYA_OPCODE_MAKE_REFERENCE,
                            expr->span);
                    }
                }
                emitted++;
            }
        }
    }
    return emitted;
}

/* Emits the destination field index of every value
   compile_construction_values pushed, in stack order:
   the supplied fields in source order, then the
   omitted fields in declaration order. */
static void emit_construction_field_indexes(
    Compiler *compiler, FreyaIrExpr *expr,
    const FreyaIrStructDecl *decl) {
    size_t i;
    for (i = 0; i < expr->fields.count; i++) {
        FreyaIrFieldInit *init =
            (FreyaIrFieldInit *)freya_vec_get(&expr->fields, i);
        freya_compiler_emit_u16(
            compiler,
            decl != NULL ? freya_compiler_field_index(
                               compiler, decl, init->name)
                         : 0,
            expr->span);
    }
    if (decl != NULL) { /* omitted field indexes */
        size_t f;
        for (f = 0; f < decl->fields.count; f++) {
            const FreyaIrStructField *field =
                (const FreyaIrStructField *)freya_vec_get(
                    &decl->fields, f);
            int provided = 0;
            for (i = 0; i < expr->fields.count; i++) {
                FreyaIrFieldInit *init =
                    (FreyaIrFieldInit *)freya_vec_get(
                        &expr->fields, i);
                if (strcmp(init->name, field->name) == 0) {
                    provided = 1;
                }
            }
            if (!provided) {
                freya_compiler_emit_u16(compiler, f, expr->span);
            }
        }
    }
}

/* Borrowed place load: a field/index path rooted at a local
   compiles to one LOAD_PATH instead of copying every
   intermediate structure, tuple, and array element on the way
   down. The restriction set is what makes the borrow
   unobservable. Field steps evaluate nothing. An index step is
   admitted only when its index is a literal or a plain integer
   local, which cannot run user code, mutate the root, or fail,
   and at most one index step is admitted so a bounds error
   keeps the exact span INDEX_LOAD would have reported. Every
   other shape (a call root, a computed index, a map or string
   index, a reference-context place) keeps the load-then-step
   sequence, whose snapshot and evaluation order it may rely
   on. Returns 1 when the path was emitted. */
static int try_compile_load_path(Compiler *compiler,
                                 FreyaIrExpr *expr) {
    PathStep steps[FREYA_MAX_PATH_STEPS];
    size_t step_count = 0;
    size_t index_steps = 0;
    size_t root_slot;
    FreyaSpan span = expr->span;
    FreyaIrExpr *node = expr;
    size_t i;
    while (node->kind == FREYA_EXPR_FIELD ||
           node->kind == FREYA_EXPR_INDEX) {
        PathStep step;
        if (step_count == 64 || node->is_reference_context ||
            node->is_reference_result || node->reference_wrap ||
            node->left == NULL || node->left->type == NULL) {
            return 0;
        }
        step.is_index = node->kind == FREYA_EXPR_INDEX;
        step.kind = step.is_index ? 1 : 0;
        step.field = 0;
        step.index = NULL;
        if (step.is_index) {
            FreyaIrExpr *index = node->right;
            size_t slot;
            if (node->left->type->kind != FREYA_TYPE_ARRAY ||
                index == NULL || index->type == NULL ||
                index->type->kind != FREYA_TYPE_INTEGER ||
                index->is_reference_context ||
                index->is_reference_result ||
                index->reference_wrap ||
                ++index_steps > 1) {
                return 0;
            }
            if (index->kind == FREYA_EXPR_INTEGER) {
                if (index->literal_kind != FREYA_TYPE_VOID &&
                    index->literal_kind != FREYA_TYPE_INTEGER) {
                    return 0;
                }
            } else if (index->kind != FREYA_EXPR_NAME ||
                       !freya_compiler_resolve_local(
                           compiler, index->text, &slot)) {
                return 0;
            }
            step.index = index;
            span = node->span;
        } else if (node->left->type->kind == FREYA_TYPE_TUPLE) {
            if (node->text != NULL) {
                return 0;
            }
            step.field = node->variant_index;
        } else if (node->left->type->kind == FREYA_TYPE_STRUCT &&
                   node->text != NULL) {
            int decl_index = freya_compiler_find_struct_index(
                compiler, node->left->type->struct_name);
            const FreyaIrStructDecl *decl;
            if (decl_index < 0) {
                return 0;
            }
            decl = compiler->compiled->structs[decl_index];
            step.field = freya_compiler_field_index(
                compiler, decl, node->text);
            if (step.field >= decl->fields.count) {
                return 0;
            }
        } else {
            return 0;
        }
        steps[step_count++] = step;
        node = node->left;
    }
    if (step_count == 0 || node->kind != FREYA_EXPR_NAME ||
        node->is_reference_context || node->is_reference_result ||
        node->reference_wrap ||
        !freya_compiler_resolve_local(compiler, node->text,
                                      &root_slot)) {
        return 0;
    }
    for (i = 0; i < step_count / 2; i++) {
        PathStep swap = steps[i];
        steps[i] = steps[step_count - 1 - i];
        steps[step_count - 1 - i] = swap;
    }
    /* A borrowed pattern binding names a place inside
       the scrutinee: the field read walks that place
       directly instead of loading a copied binding. */
    freya_compiler_prepend_alias(compiler, node->text, steps,
                                 &step_count, &root_slot);
    for (i = 0; i < step_count; i++) {
        if (steps[i].is_index) {
            freya_compiler_compile_expr(compiler, steps[i].index);
        }
    }
    freya_compiler_emit_path_op(compiler, FREYA_OPCODE_LOAD_PATH,
                                span, steps, step_count,
                                root_slot);
    return 1;
}

void freya_compiler_compile_expr(Compiler *compiler,
                                 FreyaIrExpr *expr) {
    if (expr->is_reference_context) {
        if (expr->reference_wrap) {
            compile_expr_inner(compiler, expr);
            freya_compiler_emit_op(compiler,
                                   FREYA_OPCODE_MAKE_REFERENCE,
                                   expr->span);
            return;
        }
        if (expr->is_reference_result) {
            compile_expr_inner(compiler, expr);
            return;
        }
        {
            PathStep steps[FREYA_MAX_PATH_STEPS];
            size_t root_slot;
            size_t step_count = freya_compiler_collect_path_expr(
                compiler, expr, steps, &root_slot);
            size_t i;
            for (i = 0; i < step_count; i++) {
                if (steps[i].is_index) {
                    freya_compiler_compile_expr(compiler,
                                                steps[i].index);
                }
            }
            freya_compiler_emit_path_op(
                compiler, FREYA_OPCODE_LOAD_REFERENCE_PATH,
                expr->span, steps, step_count, root_slot);
            return;
        }
    }
    compile_expr_inner(compiler, expr);
    if (expr->is_reference_result) {
        freya_compiler_emit_op(compiler,
                               FREYA_OPCODE_DEREF_REFERENCE,
                               expr->span);
    }
}

static void compile_expr_inner(Compiler *compiler,
                               FreyaIrExpr *expr) {
    size_t i;
    switch (expr->kind) {
    case FREYA_EXPR_INTEGER:
        freya_compiler_emit_constant(compiler,
                      expr->literal_kind == FREYA_TYPE_CHARACTER
                          ? freya_value_character((uint32_t)expr->integer_value)
                          : expr->literal_kind == FREYA_TYPE_U64
                          ? freya_value_u64(expr->uint_value)
                          : freya_value_sized_integer(
                                expr->literal_kind == FREYA_TYPE_VOID
                                    ? FREYA_TYPE_INTEGER
                                    : expr->literal_kind,
                                expr->integer_value),
                      expr->span);
        break;
    case FREYA_EXPR_FLOAT:
        freya_compiler_emit_constant(compiler,
                      expr->literal_kind == FREYA_TYPE_F32
                          ? freya_value_f32((float)expr->float_value)
                          : freya_value_float(expr->float_value),
                      expr->span);
        break;
    case FREYA_EXPR_BOOLEAN:
        freya_compiler_emit_op(compiler, expr->boolean_value ? FREYA_OPCODE_TRUE : FREYA_OPCODE_FALSE,
                expr->span);
        break;
    case FREYA_EXPR_STRING:
        freya_compiler_emit_constant(compiler,
                      freya_value_string(expr->text, expr->text_length),
                      expr->span);
        break;
    case FREYA_EXPR_NAME: {
        size_t slot;
        PathStep alias_steps[FREYA_MAX_ALIAS_STEPS];
        size_t alias_count;
        size_t alias_root;
        if (freya_compiler_resolve_alias(compiler, expr->text,
                                         &alias_root, alias_steps,
                                         &alias_count)) {
            /* A whole read of a borrowed pattern binding
               materializes the copy the binding would have
               taken, from the place it aliases. The borrow
               scan keeps such reads out of aliased arms;
               this keeps every other path exact. */
            freya_compiler_emit_path_op(compiler,
                                        FREYA_OPCODE_LOAD_PATH,
                                        expr->span, alias_steps,
                                        alias_count, alias_root);
        } else if (freya_compiler_resolve_local(compiler, expr->text, &slot)) {
            /* A proven last use of a value binding
               moves instead of copying (compiler_move.c):
               TAKE_LOCAL transfers the slot value and
               leaves void behind, so a structure, tuple,
               or enumeration read allocates nothing and
               the slot release at scope exit is free. A
               slot that somehow holds a capture or
               reference cell keeps its pointee and copies,
               exactly as LOAD_LOCAL does. */
            freya_compiler_emit_op(
                compiler,
                freya_compiler_expr_moves(compiler, expr)
                    ? FREYA_OPCODE_TAKE_LOCAL
                    : FREYA_OPCODE_LOAD_LOCAL,
                expr->span);
            freya_compiler_emit_u16(compiler, slot, expr->span);
        } else {
            const FreyaIrConstantDecl *decl = NULL;
            size_t k;
            for (k = 0; k < compiler->program->constants.count; k++) {
                const FreyaIrConstantDecl *candidate =
                    (const FreyaIrConstantDecl *)freya_vec_get(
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
                    FREYA_DIAG_COMPILER_INTERNAL, "unknown variable");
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
                    FREYA_DIAG_COMPILER_INTERNAL, "unknown capture");
                slot = 0;
            }
            {
                PathStep alias_steps[FREYA_MAX_ALIAS_STEPS];
                size_t alias_count;
                size_t alias_root;
                if (freya_compiler_resolve_alias(
                        compiler, capture->name, &alias_root,
                        alias_steps, &alias_count)) {
                    /* The borrow scan keeps an aliased
                       binding out of captures; a capture
                       that reaches here copies the place,
                       exactly as an immutable capture of
                       the copied binding would. */
                    freya_compiler_emit_path_op(
                        compiler, FREYA_OPCODE_LOAD_PATH,
                        expr->span, alias_steps, alias_count,
                        alias_root);
                } else {
                    freya_compiler_emit_op(
                        compiler,
                        capture->is_mutable ||
                                capture->is_reference
                            ? FREYA_OPCODE_LOAD_RAW_LOCAL
                            : FREYA_OPCODE_LOAD_LOCAL,
                        expr->span);
                    freya_compiler_emit_u16(compiler, slot,
                                            expr->span);
                }
            }
        }
        if (index < 0) {
            freya_compiler_error(compiler, expr->span,
                FREYA_DIAG_COMPILER_INTERNAL, "unknown lambda");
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
                FREYA_DIAG_COMPILER_INTERNAL, "unknown function");
            index = 0;
        }
        freya_compiler_emit_op(compiler, FREYA_OPCODE_MAKE_CLOSURE, expr->span);
        freya_compiler_emit_u16(compiler, (size_t)index, expr->span);
        freya_compiler_emit_u16(compiler, 0, expr->span);
        break;
    }
    case FREYA_EXPR_UNARY:
        freya_compiler_compile_expr(compiler, expr->left);
        if (expr->trait_name != NULL && expr->resolved_name != NULL) {
            freya_compiler_emit_trait_call(compiler, expr->resolved_name, 1, expr->span);
        } else if (expr->op == FREYA_OP_NOT) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_NOT, expr->span);
        } else if (expr->op == FREYA_OP_BIT_NOT) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_BIT_NOT_INTEGER, expr->span);
        } else if (expr->op == FREYA_OP_POS) {
            /* Unary plus is the identity on numbers. */
        } else {
            freya_compiler_emit_op(compiler,
                    freya_kind_is_float(expr->left->type->kind)
                        ? FREYA_OPCODE_NEG_FLOAT
                        : FREYA_OPCODE_NEG_INTEGER,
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
        if (expr->identity_equality) {
            freya_compiler_compile_expr(compiler, expr->left);
            freya_compiler_compile_expr(compiler, expr->right);
            freya_compiler_emit_op(
                compiler,
                expr->op == FREYA_OP_IDENTICAL ? FREYA_OPCODE_EQ_IDENTITY
                                        : FREYA_OPCODE_NE_IDENTITY,
                expr->span);
            break;
        }
        freya_compiler_compile_expr(compiler, expr->left);
        if (expr->left->type->kind == FREYA_TYPE_CHARACTER &&
            ((expr->op == FREYA_OP_ADD &&
              expr->right->type->kind == FREYA_TYPE_STRING) ||
             ((expr->op == FREYA_OP_IN ||
               expr->op == FREYA_OP_NOT_IN) &&
              expr->right->type->kind == FREYA_TYPE_STRING))) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_TO_STRING_CHARACTER, expr->span);
        }
        freya_compiler_compile_expr(compiler, expr->right);
        if (expr->right->type->kind == FREYA_TYPE_CHARACTER &&
            expr->op == FREYA_OP_ADD &&
            expr->left->type->kind == FREYA_TYPE_STRING) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_TO_STRING_CHARACTER, expr->span);
        }
        if (expr->trait_name != NULL && expr->resolved_name != NULL) {
            freya_compiler_emit_trait_call(compiler, expr->resolved_name, 2, expr->span);
            if (expr->op == FREYA_OP_NE) {
                freya_compiler_emit_op(compiler, FREYA_OPCODE_NOT, expr->span);
            } else if (expr->op == FREYA_OP_LT ||
                       expr->op == FREYA_OP_LE ||
                       expr->op == FREYA_OP_GT ||
                       expr->op == FREYA_OP_GE) {
                /* Ord.cmp returns negative, zero, or positive. */
                freya_compiler_emit_constant(compiler, freya_value_integer(0), expr->span);
                freya_compiler_emit_op(compiler,
                        expr->op == FREYA_OP_LT ? FREYA_OPCODE_LT_INTEGER
                        : expr->op == FREYA_OP_LE ? FREYA_OPCODE_LE_INTEGER
                        : expr->op == FREYA_OP_GT ? FREYA_OPCODE_GT_INTEGER
                                                  : FREYA_OPCODE_GE_INTEGER,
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
             (expr->left->type->kind == FREYA_TYPE_ARRAY ||
              expr->left->type->kind == FREYA_TYPE_MAP ||
              expr->left->type->kind == FREYA_TYPE_SET ||
              expr->left->type->kind == FREYA_TYPE_TUPLE ||
              expr->left->type->kind == FREYA_TYPE_ENUM))) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_NOT, expr->span);
        }
        break;
    case FREYA_EXPR_CALL:
        compile_call(compiler, expr);
        break;
    case FREYA_EXPR_INDEX:
        if (try_compile_load_path(compiler, expr)) {
            break;
        }
        freya_compiler_compile_expr(compiler, expr->left);
        freya_compiler_compile_expr(compiler, expr->right);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_INDEX_LOAD, expr->span);
        break;
    case FREYA_EXPR_FIELD: {
        const FreyaIrStructDecl *decl = NULL;
        if (try_compile_load_path(compiler, expr)) {
            break;
        }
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
                     : decl != NULL ? freya_compiler_field_index(compiler, decl, expr->text) : 0,
                 expr->span);
        break;
    }
    case FREYA_EXPR_TUPLE: {
        /* Fused wider-payload enum elements: the payload
           compiles in place of the enum construction and
           BUILD_TUPLE_FUSED moves it into the tuple slab
           tail. */
        FusedFields fused;
        fused.count = 0;
        for (i = 0; i < expr->args.count; i++) {
            FreyaIrExpr *element =
                *(FreyaIrExpr **)freya_vec_get(&expr->args, i);
            int enum_index = -1;
            FreyaIrExpr *payload = fused_enum_payload(
                compiler, element, &enum_index);
            compile_fused_value(compiler, element, payload,
                                enum_index, i, &fused);
        }
        freya_compiler_emit_op(
            compiler,
            fused.count > 0 ? FREYA_OPCODE_BUILD_TUPLE_FUSED
                            : FREYA_OPCODE_BUILD_TUPLE,
            expr->span);
        freya_compiler_emit_u16(compiler, expr->args.count,
                                expr->span);
        if (fused.count > 0) {
            emit_fused_descriptors(compiler, &fused,
                                   expr->span);
        }
        break;
    }
    case FREYA_EXPR_ARRAY_LITERAL: {
        /* Fused wider-payload enum elements: the payload
           compiles in place of the enum construction and
           BUILD_ARRAY_FUSED moves it into the tail of the
           array allocation, past the usable capacity,
           exactly as a tuple element fuses into the slab
           tail. */
        FusedFields fused;
        fused.count = 0;
        for (i = 0; i < expr->args.count; i++) {
            FreyaIrExpr *element =
                *(FreyaIrExpr **)freya_vec_get(&expr->args, i);
            int enum_index = -1;
            FreyaIrExpr *payload = fused_enum_payload(
                compiler, element, &enum_index);
            compile_fused_value(compiler, element, payload,
                                enum_index, i, &fused);
        }
        freya_compiler_emit_op(
            compiler,
            fused.count > 0 ? FREYA_OPCODE_BUILD_ARRAY_FUSED
                            : FREYA_OPCODE_BUILD_ARRAY,
            expr->span);
        freya_compiler_emit_u16(compiler, expr->args.count,
                                expr->span);
        if (fused.count > 0) {
            emit_fused_descriptors(compiler, &fused,
                                   expr->span);
        }
        break;
    }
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
    case FREYA_EXPR_CONSTRUCTION: {
        int index = freya_compiler_find_struct_index(compiler, expr->text);
        const FreyaIrStructDecl *decl =
            index >= 0 ? compiler->compiled->structs[index] : NULL;
        FusedFields fused;
        size_t emitted = compile_construction_values(
            compiler, expr, decl, &fused);
        freya_compiler_emit_op(
            compiler,
            fused.count > 0 ? FREYA_OPCODE_BUILD_STRUCT_FUSED
                            : FREYA_OPCODE_BUILD_STRUCT,
            expr->span);
        freya_compiler_emit_u16(compiler, index >= 0 ? (size_t)index : 0, expr->span);
        freya_compiler_emit_u16(compiler, emitted, expr->span);
        emit_construction_field_indexes(compiler, expr, decl);
        if (fused.count > 0) {
            emit_fused_descriptors(compiler, &fused,
                                   expr->span);
        }
        break;
    }
    case FREYA_EXPR_CONDITIONAL: {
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
            freya_compiler_emit_constant(compiler, freya_value_integer(-1), expr->span);
        }
        if (expr->has_end) {
            freya_compiler_compile_expr(compiler, expr->right);
        } else {
            freya_compiler_emit_constant(compiler, freya_value_integer(-1), expr->span);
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
        FreyaIrExpr *payload =
            expr->args.count > 0
                ? *(FreyaIrExpr **)freya_vec_get(&expr->args, 0)
                : NULL;
        int payload_struct_index =
            payload != NULL &&
                    payload->kind == FREYA_EXPR_CONSTRUCTION
                ? freya_compiler_find_struct_index(compiler,
                                                   payload->text)
                : -1;
        /* A tuple or structure construction payload
           fuses its slot into the payload field slab:
           the construction values compile onto the stack
           exactly as the tuple or structure construction
           compiles them, wider-payload enumeration
           elements or fields fusing into the slab tail,
           and BUILD_ENUM_FUSED builds the slab and the
           enumeration in one allocation instead of the
           field allocation and the payload slot. A
           reference-context enumeration or payload names
           a place the fused slot cannot be, and an
           unresolvable declaration has no slab to fuse
           into; both keep the ordinary construction. */
        if (index >= 0 && payload != NULL &&
            !expr->is_reference_context &&
            !expr->reference_wrap && !expr->is_reference_result &&
            !payload->is_reference_context &&
            !payload->reference_wrap &&
            !payload->is_reference_result &&
            (payload->kind == FREYA_EXPR_TUPLE ||
             payload_struct_index >= 0)) {
            FusedFields fused;
            size_t emitted;
            int struct_index = payload_struct_index;
            const FreyaIrStructDecl *decl = NULL;
            fused.count = 0;
            if (payload->kind == FREYA_EXPR_TUPLE) {
                emitted = payload->args.count;
                for (i = 0; i < payload->args.count; i++) {
                    FreyaIrExpr *element =
                        *(FreyaIrExpr **)freya_vec_get(
                            &payload->args, i);
                    int enum_index = -1;
                    FreyaIrExpr *element_payload =
                        fused_enum_payload(compiler, element,
                                           &enum_index);
                    compile_fused_value(
                        compiler, element, element_payload,
                        enum_index, i, &fused);
                }
            } else {
                decl = compiler->compiled->structs[struct_index];
                emitted = compile_construction_values(
                    compiler, payload, decl, &fused);
            }
            freya_compiler_emit_op(
                compiler, FREYA_OPCODE_BUILD_ENUM_FUSED,
                expr->span);
            freya_compiler_emit_u16(compiler, (size_t)index,
                                    expr->span);
            freya_compiler_emit_u16(compiler,
                                    expr->variant_index,
                                    expr->span);
            freya_compiler_emit_u16(
                compiler,
                struct_index >= 0 ? (size_t)struct_index
                                  : 0xFFFFu,
                expr->span);
            freya_compiler_emit_u16(compiler, emitted,
                                    expr->span);
            if (payload->kind == FREYA_EXPR_CONSTRUCTION) {
                emit_construction_field_indexes(compiler,
                                                payload, decl);
            }
            emit_fused_descriptors(compiler, &fused,
                                   expr->span);
            break;
        }
        if (payload != NULL) {
            freya_compiler_compile_expr(compiler, payload);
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
        /* Each interpolated expression evaluates once, in source
           order. Up to 64 pieces fuse into one BUILD_STRING: the
           values stay on the stack while later expressions run
           (a retained string snapshot, exactly what the unfused
           concatenation copied), then one allocation formats and
           joins every piece. Wider interpolations keep the
           piece-by-piece sequence, bounding operand-stack depth
           and the fused handler's piece table. */
        if (expr->args.count >= 1 && expr->args.count <= 64) {
            for (i = 0; i < expr->args.count; i++) {
                freya_compiler_compile_expr(
                    compiler,
                    *(FreyaIrExpr **)freya_vec_get(&expr->args, i));
            }
            freya_compiler_emit_op(compiler, FREYA_OPCODE_BUILD_STRING,
                                   expr->span);
            freya_compiler_emit_u16(compiler, expr->args.count,
                                    expr->span);
            for (i = 0; i <= expr->args.count; i++) {
                FreyaIrInterpPart *part =
                    (FreyaIrInterpPart *)freya_vec_get(
                        &expr->interp_parts, i);
                freya_compiler_emit_u16(
                    compiler,
                    freya_compiler_add_constant(
                        compiler,
                        freya_value_string(part->text, part->length),
                        expr->span),
                    expr->span);
            }
            for (i = 0; i < expr->args.count; i++) {
                FreyaIrInterpPart *spec =
                    (FreyaIrInterpPart *)freya_vec_get(
                        &expr->interp_parts, i);
                freya_compiler_emit_u16(
                    compiler,
                    spec->format_width < 0
                        ? 0
                        : (size_t)spec->format_width,
                    expr->span);
                freya_compiler_emit_u16(
                    compiler,
                    spec->format_precision < 0
                        ? 0
                        : (size_t)spec->format_precision + 1,
                    expr->span);
            }
            break;
        }
        {
            FreyaIrInterpPart *first =
                (FreyaIrInterpPart *)freya_vec_get(&expr->interp_parts, 0);
            freya_compiler_emit_constant(
                compiler,
                freya_value_string(first->text, first->length),
                expr->span);
            for (i = 0; i < expr->args.count; i++) {
                FreyaIrExpr *inner =
                    *(FreyaIrExpr **)freya_vec_get(&expr->args, i);
                FreyaIrInterpPart *part =
                    (FreyaIrInterpPart *)freya_vec_get(
                        &expr->interp_parts, i + 1);
                freya_compiler_compile_expr(compiler, inner);
                {
                    FreyaIrInterpPart *spec =
                        (FreyaIrInterpPart *)freya_vec_get(
                            &expr->interp_parts, i);
                    if (spec->format_width >= 0 ||
                        spec->format_precision >= 0) {
                        freya_compiler_emit_op(
                            compiler, FREYA_OPCODE_FORMAT_VALUE,
                            expr->span);
                        freya_compiler_emit_u16(
                            compiler,
                            spec->format_width < 0
                                ? 0
                                : (size_t)spec->format_width,
                            expr->span);
                        freya_compiler_emit_u16(
                            compiler,
                            spec->format_precision < 0
                                ? 0
                                : (size_t)spec->format_precision + 1,
                            expr->span);
                    } else if (freya_kind_is_integer(
                                   inner->type->kind)) {
                        freya_compiler_emit_op(
                            compiler, FREYA_OPCODE_TO_STRING_INTEGER,
                            expr->span);
                    } else if (freya_kind_is_float(
                                   inner->type->kind)) {
                        freya_compiler_emit_op(
                            compiler, FREYA_OPCODE_TO_STRING_FLOAT,
                            expr->span);
                    } else if (inner->type->kind ==
                               FREYA_TYPE_BOOLEAN) {
                        freya_compiler_emit_op(
                            compiler, FREYA_OPCODE_TO_STRING_BOOLEAN,
                            expr->span);
                    } else if (inner->type->kind ==
                               FREYA_TYPE_CHARACTER) {
                        freya_compiler_emit_op(
                            compiler,
                            FREYA_OPCODE_TO_STRING_CHARACTER,
                            expr->span);
                    }
                }
                freya_compiler_emit_op(compiler, FREYA_OPCODE_CONCAT,
                                       expr->span);
                if (part->length > 0) {
                    freya_compiler_emit_constant(
                        compiler,
                        freya_value_string(part->text, part->length),
                        expr->span);
                    freya_compiler_emit_op(compiler,
                                           FREYA_OPCODE_CONCAT,
                                           expr->span);
                }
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
    case FREYA_EXPR_OTHERWISE: {
        /* Evaluate the operand once into a hidden local.
           Some/Success yields the payload; None/Failure
           constructs the enclosing function's return value and
           returns immediately, or, at a void boundary, raises
           the runtime error carrying the error value. */
        size_t mark = compiler->local_count;
        size_t slot;
        size_t fail_jump;
        size_t end_jump;
        int index = expr->otherwise_return == NULL
                        ? -1
                        : freya_compiler_find_enum_index(compiler,
                                          expr->otherwise_return->struct_name);
        freya_compiler_scope_enter(compiler);
        freya_compiler_compile_expr(compiler, expr->left);
        slot = freya_compiler_declare_local(compiler, NULL);
        freya_compiler_emit_store_local(compiler, slot, expr->span);
        freya_compiler_emit_enum_tag_local(compiler, slot,
                                           expr->span);
        freya_compiler_emit_constant(compiler, freya_value_integer(0), expr->span);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_EQ_INTEGER, expr->span);
        fail_jump = freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP_IF_FALSE,
                              expr->span);
        freya_compiler_emit_load_local(compiler, slot, expr->span);
        freya_compiler_emit_op(compiler, FREYA_OPCODE_ENUM_PAYLOAD, expr->span);
        end_jump = freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP, expr->span);
        freya_compiler_patch_jump(compiler, fail_jump);
        if (expr->otherwise_boundary) {
            const char *headline = expr->otherwise_is_result
                                       ? "unhandled Failure"
                                       : "unhandled absent value";
            freya_compiler_emit_constant(
                compiler,
                freya_value_string(headline, strlen(headline)),
                expr->span);
            if (expr->otherwise_is_result) {
                freya_compiler_emit_load_local(compiler, slot,
                                               expr->span);
                freya_compiler_emit_op(
                    compiler, FREYA_OPCODE_ENUM_PAYLOAD, expr->span);
            } else {
                freya_compiler_emit_op(compiler, FREYA_OPCODE_VOID,
                                       expr->span);
            }
            freya_compiler_emit_op(compiler,
                                   FREYA_OPCODE_CALL_BUILTIN,
                                   expr->span);
            freya_compiler_emit_byte(compiler,
                                     (uint8_t)FREYA_BUILTIN_PANIC,
                                     expr->span);
            freya_compiler_emit_byte(compiler, 2, expr->span);
            freya_compiler_patch_jump(compiler, end_jump);
            freya_compiler_scope_leave(compiler, mark, expr->span);
            break;
        }
        if (expr->otherwise_is_result) {
            freya_compiler_emit_load_local(compiler, slot, expr->span);
            freya_compiler_emit_op(compiler, FREYA_OPCODE_ENUM_PAYLOAD, expr->span);
        } else {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_VOID, expr->span);
        }
        if (index < 0) {
            freya_compiler_error(compiler, expr->span, FREYA_DIAG_GENERIC_LIMIT,
                          "unknown Maybe/Result instantiation for "
                          "'OTHERWISE'");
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
    case FREYA_EXPR_DYNAMIC_COERCE: {
        size_t k;
        freya_compiler_emit_constant(compiler,
                      freya_value_string(expr->trait_name,
                                         strlen(expr->trait_name)),
                      expr->span);
        if (expr->dynamic_mode != FREYA_DYNAMIC_UPCAST) {
            char concrete[512];
            if (expr->dynamic_mode == FREYA_DYNAMIC_ITERATOR) {
                char elem[256];
                freya_ir_type_mangled_name(
                    *(FreyaIrType **)freya_vec_get(
                        &expr->type->type_args, 0),
                    elem, sizeof elem);
                snprintf(concrete, sizeof concrete, "Iterator OF %s",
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
        if (expr->dynamic_mode == FREYA_DYNAMIC_ITERATOR &&
            expr->left->type->kind != FREYA_TYPE_ITERATOR) {
            freya_compiler_compile_iterable(compiler, expr->left, expr->left);
        } else {
            freya_compiler_compile_expr(compiler, expr->left);
        }
        freya_compiler_emit_op(compiler, FREYA_OPCODE_MAKE_DYNAMIC, expr->span);
        freya_compiler_emit_byte(compiler, (uint8_t)expr->dynamic_mode, expr->span);
        freya_compiler_emit_u16(compiler, expr->dynamic_vtable.count, expr->span);
        for (k = 0; k < expr->dynamic_vtable.count; k++) {
            FreyaIrDynamicVtableEntry *entry =
                (FreyaIrDynamicVtableEntry *)freya_vec_get(&expr->dynamic_vtable,
                                                     k);
            size_t value = 0;
            if (expr->dynamic_mode == FREYA_DYNAMIC_UPCAST) {
                value = entry->slot >= 0 ? (size_t)entry->slot : 0;
            } else if (expr->dynamic_mode == FREYA_DYNAMIC_ITERATOR) {
                char buffer[512];
                FreyaIrType option_type;
                memset(&option_type, 0, sizeof option_type);
                option_type.kind = FREYA_TYPE_ENUM;
                option_type.struct_name = "Maybe";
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
                                      "unknown Maybe instantiation");
                    }
                }
            } else {
                int found = freya_compiler_find_function_index(compiler, entry->name);
                value = found >= 0 ? (size_t)found : 0;
                if (found < 0) {
                    freya_compiler_error(compiler, expr->span,
                        FREYA_DIAG_COMPILER_INTERNAL,
                                  "unknown trait method for dynamic "
                                  "vtable");
                }
            }
            freya_compiler_emit_u16(compiler, value, expr->span);
        }
        break;
    }
    case FREYA_EXPR_CONVERT: {
        freya_compiler_compile_expr(compiler, expr->left);
        if (expr->core_method == FREYA_CORE_CONTAINER_CLONE ||
            expr->core_method == FREYA_CORE_CONTAINER_SHARE) {
            /* Explicit bare/SHARED form conversion. */
            freya_compiler_emit_op(
                compiler, FREYA_OPCODE_CALL_CORE_METHOD, expr->span);
            freya_compiler_emit_u16(compiler,
                                    (size_t)expr->core_method,
                                    expr->span);
            freya_compiler_emit_u16(compiler, 1, expr->span);
            freya_compiler_emit_u16(compiler, 0xFFFFu, expr->span);
            freya_compiler_emit_u16(compiler, 0, expr->span);
        } else if (expr->convert_method != NULL) {
            int index = freya_compiler_find_function_index(
                compiler, expr->convert_method);
            if (index < 0) {
                freya_compiler_error(compiler, expr->span,
                    FREYA_DIAG_COMPILER_INTERNAL,
                    "unknown Convert method");
                index = 0;
            }
            freya_compiler_emit_op(compiler, FREYA_OPCODE_CALL,
                                   expr->span);
            freya_compiler_emit_u16(compiler, (size_t)index,
                                    expr->span);
            freya_compiler_emit_u16(compiler, 1, expr->span);
        } else if (expr->trait_name != NULL &&
                   expr->left->type != NULL &&
                   expr->left->type->kind == FREYA_TYPE_DYNAMIC) {
            /* A dynamic Convert value, or an abstract Convert
               parameter instantiated with one: dispatch
               through the vtable slot the checker or the
               monomorphizer recorded. */
            freya_compiler_emit_op(compiler,
                                   FREYA_OPCODE_CALL_DYNAMIC,
                                   expr->span);
            freya_compiler_emit_u16(compiler, expr->variant_index,
                                    expr->span);
            freya_compiler_emit_u16(compiler, 0, expr->span);
            freya_compiler_emit_byte(compiler,
                                     expr->inclusive ? 1 : 0,
                                     expr->span);
        } else {
            FreyaBuiltin builtin =
                expr->convert_type->kind == FREYA_TYPE_INTEGER
                    ? FREYA_BUILTIN_INTEGER
                : expr->convert_type->kind == FREYA_TYPE_FLOAT
                    ? FREYA_BUILTIN_FLOAT
                : expr->convert_type->kind == FREYA_TYPE_I32
                    ? FREYA_BUILTIN_I32
                : expr->convert_type->kind == FREYA_TYPE_U32
                    ? FREYA_BUILTIN_U32
                : expr->convert_type->kind == FREYA_TYPE_U64
                    ? FREYA_BUILTIN_U64
                : expr->convert_type->kind == FREYA_TYPE_F32
                    ? FREYA_BUILTIN_F32
                    : FREYA_BUILTIN_CHARACTER;
            freya_compiler_emit_op(compiler,
                                   FREYA_OPCODE_CALL_BUILTIN,
                                   expr->span);
            freya_compiler_emit_byte(compiler, (uint8_t)builtin,
                                     expr->span);
            freya_compiler_emit_byte(compiler, 1, expr->span);
        }
        break;
    }
    case FREYA_EXPR_METHOD_CALL: {
        int index;
        if (expr->left->type != NULL &&
            expr->left->type->kind == FREYA_TYPE_DYNAMIC &&
            expr->core_method < 0) {
            size_t mark = compiler->local_count;
            PlaceReceiver *place =
                expr->receiver_is_place
                    ? place_receiver_begin(compiler, expr)
                    : NULL;
            int is_place = place != NULL;
            if (is_place) {
                /* A SHARED DYNAMIC receiver mutates through
                   its shell, so the snapshot needs no store
                   back; the place form only evaluates the
                   path operands once, before the arguments,
                   and bounds- or key-checks the place. */
            } else if (expr->receiver_is_reference) {
                size_t hidden;
                freya_compiler_scope_enter(compiler);
                freya_compiler_compile_expr(compiler, expr->left);
                hidden =
                    freya_compiler_declare_local(compiler, NULL);
                freya_compiler_emit_store_local(compiler, hidden,
                                                expr->span);
                freya_compiler_emit_load_local(compiler, hidden,
                                               expr->span);
            } else {
                freya_compiler_compile_expr(compiler, expr->left);
            }
            for (i = 0; i < expr->args.count; i++) {
                freya_compiler_compile_expr(compiler,
                             *(FreyaIrExpr **)freya_vec_get(&expr->args,
                                                          i));
            }
            freya_compiler_emit_op(compiler, FREYA_OPCODE_CALL_DYNAMIC, expr->span);
            freya_compiler_emit_u16(compiler, expr->variant_index, expr->span);
            freya_compiler_emit_u16(compiler, expr->args.count, expr->span);
            freya_compiler_emit_byte(compiler, expr->inclusive ? 1 : 0, expr->span);
            if (is_place) {
                place_receiver_end(compiler, expr, place);
            } else if (expr->receiver_is_reference) {
                freya_compiler_scope_leave(compiler, mark,
                                           expr->span);
            }
            break;
        }
        if (expr->trait_name != NULL && expr->resolved_name == NULL &&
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
                freya_compiler_emit_constant(compiler, freya_value_integer(-1), expr->span);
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
                freya_compiler_emit_constant(compiler, freya_value_integer(1), expr->span);
                end2 = freya_compiler_emit_jump(compiler, FREYA_OPCODE_JUMP, expr->span);
                freya_compiler_patch_jump(compiler, not_greater);
                freya_compiler_emit_constant(compiler, freya_value_integer(0), expr->span);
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
                            : FREYA_OPCODE_NEG_INTEGER,
                        expr->span);
            } else {
                FreyaOp op = strcmp(expr->text, "add") == 0 ? FREYA_OP_ADD
                             : strcmp(expr->text, "sub") == 0
                                 ? FREYA_OP_SUB
                             : strcmp(expr->text, "mul") == 0
                                 ? FREYA_OP_MUL
                             : strcmp(expr->text, "DIV") == 0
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
            /* A field call on a place receiver reads the
               closure through one borrowed LOAD_PATH, exactly
               as the same field read outside a call does:
               loading the receiver struct first would copy
               its field array on every call only to extract
               and release it. The closure is still extracted
               before the arguments evaluate. A temporary
               receiver keeps the load-then-field sequence. */
            FreyaIrExpr field_expr = *expr;
            field_expr.kind = FREYA_EXPR_FIELD;
            field_expr.is_reference_context = 0;
            field_expr.is_reference_result = 0;
            field_expr.reference_wrap = 0;
            if (!try_compile_load_path(compiler, &field_expr)) {
                freya_compiler_compile_expr(compiler, expr->left);
                if (struct_index >= 0) {
                    const FreyaIrStructDecl *decl =
                        (const FreyaIrStructDecl *)freya_vec_get(
                            &compiler->program->structs, (size_t)struct_index);
                    field = freya_compiler_field_index(compiler, decl, expr->text);
                }
                freya_compiler_emit_op(compiler, FREYA_OPCODE_FIELD_LOAD, expr->span);
                freya_compiler_emit_u16(compiler, field, expr->span);
            }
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
        size_t mark = compiler->local_count;
        PlaceReceiver *place =
            expr->receiver_is_place
                ? place_receiver_begin(compiler, expr)
                : NULL;
        int is_place = place != NULL;
        if (is_place) {
            writeback = place->hidden;
        } else if (expr->receiver_is_reference_self) {
            /* Reference self: the cell itself is the receiver
               and there is no write-back, so reentrant mutation
               is observed. */
            freya_compiler_compile_expr(compiler, expr->left);
        } else if (expr->receiver_is_reference) {
            size_t hidden;
            freya_compiler_scope_enter(compiler);
            freya_compiler_compile_expr(compiler, expr->left);
            hidden = freya_compiler_declare_local(compiler, NULL);
            freya_compiler_emit_store_local(compiler, hidden,
                                            expr->span);
            freya_compiler_emit_load_local(compiler, hidden,
                                           expr->span);
            writeback = hidden;
        } else {
            size_t slot = 0;
            int is_local = expr->left->kind == FREYA_EXPR_NAME &&
                           freya_compiler_resolve_local(
                               compiler, expr->left->text, &slot);
            if (is_local) {
                writeback = slot;
            }
            /* Move a plain local receiver into the call
               instead of copying it on entry: TAKE_LOCAL
               transfers the slot's value and leaves void
               behind, and the writeback move on return
               stores self back into the same slot, so a
               structure receiver allocates nothing per call
               in either direction. The slot is void while
               the arguments evaluate and while the method
               runs, which nothing can observe: an argument
               mentioning the receiver by name keeps the
               copying load, a receiver shared through a
               capture or reference cell takes the TAKE_LOCAL
               copy path and keeps its cell, and an async or
               generator method, whose caller keeps using the
               receiver while the body is suspended, keeps
               the copy as well. An error inside the method
               leaves the slot void; deferred cleanups that
               read the receiver capture it, which puts the
               slot in a cell and on the copy path. */
            if (is_local && index >= 0 &&
                !expr->left->is_reference_context &&
                !expr->left->reference_wrap) {
                const FreyaIrFunction *callee =
                    (const FreyaIrFunction *)freya_vec_get(
                        &compiler->program->functions,
                        (size_t)index);
                int moves = !callee->is_async &&
                            !callee->is_generator &&
                            !callee->is_foreign &&
                            !callee->is_native;
                for (i = 0; moves && i < expr->args.count; i++) {
                    if (expr_mentions_name(
                            *(FreyaIrExpr **)freya_vec_get(
                                &expr->args, i),
                            expr->left->text)) {
                        moves = 0;
                    }
                }
                if (moves) {
                    freya_compiler_emit_op(
                        compiler, FREYA_OPCODE_TAKE_LOCAL,
                        expr->span);
                    freya_compiler_emit_u16(compiler, slot,
                                            expr->span);
                } else {
                    freya_compiler_compile_expr(compiler,
                                                expr->left);
                }
            } else {
                freya_compiler_compile_expr(compiler, expr->left);
            }
        }
        for (i = 0; i < expr->args.count; i++) {
            freya_compiler_compile_expr(compiler,
                         *(FreyaIrExpr **)freya_vec_get(&expr->args, i));
        }
        if (expr->pack_variadic) {
            freya_compiler_emit_op(compiler, FREYA_OPCODE_BUILD_ARRAY, expr->span);
            freya_compiler_emit_u16(compiler, expr->variadic_count, expr->span);
        }
        if (index < 0) {
            freya_compiler_error(compiler, expr->span,
                FREYA_DIAG_COMPILER_INTERNAL, "unknown method");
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
        if (is_place) {
            place_receiver_store(compiler, expr, place);
            place_receiver_end(compiler, expr, place);
        } else if (expr->receiver_is_reference &&
                   !expr->receiver_is_reference_self) {
            freya_compiler_scope_leave(compiler, mark, expr->span);
        }
        break;
    }
    }
}

size_t freya_compiler_collect_path_expr(Compiler *compiler,
                                        FreyaIrExpr *expr,
                                        PathStep *steps,
                                        size_t *root_slot_out) {
    FreyaIrExpr *target = expr;
    size_t step_count = 0;
    size_t i;
    while (target->kind == FREYA_EXPR_FIELD ||
           target->kind == FREYA_EXPR_INDEX) {
        PathStep step;
        if (step_count == 64) {
            freya_compiler_error(compiler, expr->span,
                FREYA_DIAG_COMPILER_INTERNAL,
                          "assignment path is too deep to compile");
            break;
        }
        step.is_index = target->kind == FREYA_EXPR_INDEX;
        /* A map entry step carries its key operand like an
           array index step; kind 3 tells the walk to find
           the entry by key instead of by position. */
        step.kind = step.is_index
                        ? (target->left != NULL &&
                                   target->left->type != NULL &&
                                   target->left->type->kind ==
                                       FREYA_TYPE_MAP
                               ? 3
                               : 1)
                        : 0;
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
                        compiler, compiler->compiled->structs[index],
                        target->text);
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
            FREYA_DIAG_COMPILER_INTERNAL, "unknown variable");
        *root_slot_out = 0;
    } else {
        /* A path rooted at a borrowed pattern binding
           names the scrutinee place it aliases, so the
           binding steps prepend to the written steps.
           Callers size their step arrays for the sum. */
        freya_compiler_prepend_alias(compiler, target->text,
                                     steps, &step_count,
                                     root_slot_out);
    }
    return step_count;
}

size_t freya_compiler_collect_path(Compiler *compiler,
                                   FreyaIrStmt *stmt,
                                   PathStep *steps,
                                   size_t *root_slot_out) {
    return freya_compiler_collect_path_expr(compiler, stmt->target,
                                            steps, root_slot_out);
}

void freya_compiler_emit_path_op(Compiler *compiler,
                                 FreyaOpcode opcode, FreyaSpan span,
                                 PathStep *steps, size_t step_count,
                                 size_t root_slot) {
    size_t i;
    freya_compiler_emit_op(compiler, opcode, span);
    freya_compiler_emit_u16(compiler, root_slot, span);
    freya_compiler_emit_u16(compiler, step_count, span);
    for (i = 0; i < step_count; i++) {
        freya_compiler_emit_byte(compiler, (uint8_t)steps[i].kind,
                                 span);
        freya_compiler_emit_u16(compiler, steps[i].field, span);
    }
}

void freya_compiler_emit_store_path(Compiler *compiler, FreyaIrStmt *stmt,
                            PathStep *steps, size_t step_count,
                            size_t root_slot) {
    freya_compiler_emit_path_op(
        compiler,
        stmt->is_rebind ? FREYA_OPCODE_STORE_PATH_RAW
                        : FREYA_OPCODE_STORE_PATH,
        stmt->span, steps, step_count, root_slot);
}

