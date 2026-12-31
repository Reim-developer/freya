#include "checker/ownership_internal.h"

/* Ownership analysis of statements and places: place
   resolution and binding, patterns and match arms,
   blocks, loops, DEFER, and scope exit. The shared
   state and entry points live in checker_ownership.c;
   expressions and method calls live in
   checker_ownership_expr.c. */

static int own_stmt(Own *own, FreyaStmt *stmt);
static int own_pattern_binds_owned(Own *own,
                                   FreyaPattern *pattern);

/* Resolve a place expression (name, field chain, literal
   index chain) to its entry, creating place entries on the
   way. Returns -1 when the root is not a tracked binding or
   the index is dynamic. initial_held applies to a newly
   created final place; intermediate places start unknown
   when their parent may hold obligations, empty when the
   parent is known empty. */
int own_resolve_place(Own *own, FreyaExpr *expr, int initial_held) {
    if (expr == NULL) {
        return -1;
    }
    if (expr->kind == FREYA_EXPR_NAME) {
        return own_lookup(own, expr->text);
    }
    if (expr->kind == FREYA_EXPR_FIELD) {
        int parent = own_resolve_place(own, expr->left, -2);
        char suffix[160];
        const char *key;
        int root;
        int held;
        if (parent < 0) {
            return -1;
        }
        if (expr->text != NULL) {
            snprintf(suffix, sizeof suffix, ".%s", expr->text);
        } else {
            /* Tuple element access carries its index in
               integer_value and no field name. */
            snprintf(suffix, sizeof suffix, ".%lld",
                     (long long)expr->integer_value);
        }
        key = own_place_key(own, own->items[parent].name, suffix);
        root = own->items[parent].root;
        if (own_place_existing(own, root, key) >= 0) {
            return own_place_existing(own, root, key);
        }
        if (initial_held != -2) {
            held = initial_held;
        } else if (own->items[parent].held == 0 &&
                   !own->items[parent].held_unknown) {
            held = 0;
        } else {
            held = own_fresh_held(own, expr->type);
        }
        return own_place(own, root, parent, key, expr->span,
                         expr->type, held);
    }
    if (expr->kind == FREYA_EXPR_INDEX && expr->right != NULL &&
        (expr->right->kind == FREYA_EXPR_INTEGER ||
         expr->right->kind == FREYA_EXPR_STRING)) {
        int parent = own_resolve_place(own, expr->left, -2);
        char suffix[192];
        const char *key;
        int root;
        int held;
        if (parent < 0) {
            return -1;
        }
        if (expr->right->kind == FREYA_EXPR_INTEGER) {
            snprintf(suffix, sizeof suffix, " AT %lld",
                     (long long)expr->right->integer_value);
        } else {
            snprintf(suffix, sizeof suffix, " AT \"%s\"",
                     expr->right->text == NULL
                         ? ""
                         : expr->right->text);
        }
        key = own_place_key(own, own->items[parent].name, suffix);
        root = own->items[parent].root;
        if (own_place_existing(own, root, key) >= 0) {
            return own_place_existing(own, root, key);
        }
        if (initial_held != -2) {
            held = initial_held;
        } else if (own->items[parent].held == 0 &&
                   !own->items[parent].held_unknown) {
            held = 0;
        } else {
            held = own_fresh_held(own, expr->type);
        }
        return own_place(own, root, parent, key, expr->span,
                         expr->type, held);
    }
    return -1;
}

static int own_resolve_place_key(Own *own, int parent,
                                 const char *parent_key,
                                 const char *suffix,
                                 FreyaSpan span,
                                 const FreyaType *type) {
    const char *key = own_place_key(own, parent_key, suffix);
    int root = own->items[parent].root;
    int existing = own_place_existing(own, root, key);
    int held;
    if (existing >= 0) {
        return existing;
    }
    if (own->items[parent].held == 0 &&
        !own->items[parent].held_unknown) {
        held = 0;
    } else {
        held = own_fresh_held(own, type);
    }
    return own_place(own, root, parent, key, span, type, held);
}

int own_is_place_expr(FreyaExpr *expr) {
    return expr != NULL &&
           (expr->kind == FREYA_EXPR_NAME ||
            expr->kind == FREYA_EXPR_FIELD ||
            expr->kind == FREYA_EXPR_INDEX);
}

/* Create the place entries an initializer establishes under
   a fresh binding: struct fields, tuple elements, array and
   map literal slots, nested constructions. helds[i] is the
   obligation count of the i-th supplied part, already
   analyzed by the caller through own_expr. */
static void own_bind_places(Own *own, int root, const char *key,
                            FreyaExpr *init, const int *helds,
                            size_t held_count) {
    size_t i;
    if (init == NULL || root < 0) {
        return;
    }
    if (init->kind == FREYA_EXPR_CONSTRUCTION) {
        for (i = 0; i < init->fields.count; i++) {
            FreyaFieldInit *field =
                (FreyaFieldInit *)freya_vec_get(&init->fields, i);
            char suffix[160];
            const char *place_key;
            int place;
            int held = i < held_count && helds != NULL
                           ? helds[i]
                           : own_fresh_held(
                                 own, field->value == NULL
                                          ? NULL
                                          : field->value->type);
            if (field->name == NULL ||
                !own_contains(own, field->value == NULL
                                        ? NULL
                                        : field->value->type)) {
                continue;
            }
            snprintf(suffix, sizeof suffix, ".%s", field->name);
            place_key = own_place_key(own, key, suffix);
            place = own_place(own, root, root, place_key,
                              field->span,
                              field->value->type, held);
            if (place >= 0 && field->value != NULL &&
                own_entry_kind(own, field->value->type) ==
                    OWN_HOLDER) {
                own_bind_places(own, root, place_key,
                                field->value, NULL, 0);
            }
        }
        return;
    }
    if (init->kind == FREYA_EXPR_ARRAY_LITERAL ||
        init->kind == FREYA_EXPR_TUPLE) {
        for (i = 0; i < init->args.count; i++) {
            FreyaExpr *arg =
                *(FreyaExpr **)freya_vec_get(&init->args, i);
            char suffix[64];
            const char *place_key;
            int held = i < held_count && helds != NULL
                           ? helds[i]
                           : own_fresh_held(own, arg->type);
            if (!own_contains(own, arg->type)) {
                continue;
            }
            if (init->kind == FREYA_EXPR_TUPLE) {
                snprintf(suffix, sizeof suffix, ".%zu", i);
            } else {
                snprintf(suffix, sizeof suffix, " AT %zu", i);
            }
            place_key = own_place_key(own, key, suffix);
            own_place(own, root, root, place_key, arg->span,
                      arg->type, held);
        }
        return;
    }
    if (init->kind == FREYA_EXPR_COLLECTION_LITERAL) {
        /* Map entries flatten as key, value pairs. */
        for (i = 0; i + 1 < init->args.count; i += 2) {
            FreyaExpr *map_key =
                *(FreyaExpr **)freya_vec_get(&init->args, i);
            FreyaExpr *value =
                *(FreyaExpr **)freya_vec_get(&init->args, i + 1);
            char suffix[192];
            const char *place_key;
            int held = i / 2 < held_count && helds != NULL
                           ? helds[i / 2]
                           : own_fresh_held(own, value->type);
            if (!own_contains(own, value->type) ||
                (map_key->kind != FREYA_EXPR_STRING &&
                 map_key->kind != FREYA_EXPR_INTEGER)) {
                continue;
            }
            if (map_key->kind == FREYA_EXPR_STRING) {
                snprintf(suffix, sizeof suffix, " AT \"%s\"",
                         map_key->text == NULL ? ""
                                               : map_key->text);
            } else {
                snprintf(suffix, sizeof suffix, " AT %lld",
                         (long long)map_key->integer_value);
            }
            place_key = own_place_key(own, key, suffix);
            own_place(own, root, root, place_key, value->span,
                      value->type, held);
        }
        return;
    }
}

/* Move every place under a source root to a destination
   binding, preserving state, and mark the source places
   consumed. Used when a whole holder is bound to a new
   name. */
static void own_transfer_places(Own *own, int source_root,
                                int dest_root,
                                const char *source_key,
                                const char *dest_key) {
    size_t count = own->count;
    size_t i;
    size_t source_length = strlen(source_key);
    for (i = 0; i < count; i++) {
        OwnBinding *place = &own->items[i];
        const char *key;
        int copy;
        if (!place->is_place || place->root != source_root ||
            place->kind == 0 ||
            strncmp(place->name, source_key, source_length) !=
                0) {
            continue;
        }
        key = own_place_key(own, dest_key,
                            place->name + source_length);
        copy = own_place(own, dest_root, dest_root, key,
                         place->span, place->type, 0);
        if (copy >= 0) {
            own->items[copy].state = own->items[i].state;
            own->items[copy].held = own->items[i].held;
            own->items[copy].held_unknown =
                own->items[i].held_unknown;
            own->items[copy].length = own->items[i].length;
            own->items[copy].defer_depth =
                own->items[i].defer_depth;
        }
        own->items[i].held = 0;
        own->items[i].held_unknown = 0;
        own->items[i].state = ST_CONSUMED;
    }
}

static void own_pattern(Own *own, FreyaPattern *pattern,
                        int scrutinee, const char *scrutinee_key) {
    size_t i;
    if (pattern == NULL) {
        return;
    }
    switch (pattern->kind) {
    case FREYA_PATTERN_WILDCARD: {
        int kind = own_entry_kind(own, pattern->type);
        if (kind != 0) {
            own_diag(own, pattern->span,
                     "a %s value is discarded by a wildcard "
                     "pattern; bind it and consume it",
                     kind == OWN_HOLDER
                         ? "task-holding"
                         : own_kind_name(kind));
        }
        return;
    }
    case FREYA_PATTERN_BINDING:
    case FREYA_PATTERN_NAME: {
        int kind = own_entry_kind(own, pattern->type);
        int index;
        if (kind == 0) {
            return;
        }
        if (pattern->is_reference) {
            /* Alias the scrutinee place itself when it is
               one; otherwise a borrowed entry that cannot be
               consumed out of a temporary. */
            index = own_push(own, pattern->name, pattern->span,
                             OWN_ALIAS, pattern->type);
            if (index >= 0) {
                own->items[index].report_exit = 0;
                if (scrutinee >= 0 &&
                    own->items[scrutinee].kind == kind) {
                    own->items[index].owner = scrutinee;
                    own->items[index].root =
                        own->items[scrutinee].root;
                } else {
                    int borrowed = own_push(
                        own, pattern->name, pattern->span, kind,
                        pattern->type);
                    if (borrowed >= 0) {
                        own->items[borrowed].borrowed = 1;
                        own->items[borrowed].report_exit = 0;
                        own->items[index].owner = borrowed;
                    }
                }
            }
            return;
        }
        index = own_push(own, pattern->name, pattern->span, kind,
                         pattern->type);
        if (index >= 0 && kind == OWN_HOLDER) {
            int held = own_fresh_held(own, pattern->type);
            if (held < 0) {
                own->items[index].held_unknown = 1;
            } else {
                own->items[index].held = held;
            }
        }
        return;
    }
    case FREYA_PATTERN_AT: {
        int kind = own_entry_kind(own, pattern->type);
        if (kind != 0 && !pattern->is_reference) {
            int index = own_push(own, pattern->name,
                                 pattern->span, kind,
                                 pattern->type);
            if (index >= 0 && kind == OWN_HOLDER) {
                int held = own_fresh_held(own, pattern->type);
                if (held < 0) {
                    own->items[index].held_unknown = 1;
                } else {
                    own->items[index].held = held;
                }
            }
            if (pattern->sub != NULL &&
                pattern->sub->kind != FREYA_PATTERN_WILDCARD) {
                own_pattern(own, pattern->sub, scrutinee,
                            scrutinee_key);
            }
        } else {
            own_pattern(own, pattern->sub, scrutinee,
                        scrutinee_key);
        }
        return;
    }
    case FREYA_PATTERN_VARIANT:
        own_pattern(own, pattern->sub, -1, NULL);
        return;
    case FREYA_PATTERN_STRUCT:
        for (i = 0; i < pattern->fields.count; i++) {
            FreyaPatternField *field = (FreyaPatternField *)
                freya_vec_get(&pattern->fields, i);
            int place = -1;
            if (scrutinee >= 0 && scrutinee_key != NULL &&
                field->name != NULL &&
                field->pattern != NULL &&
                own_contains(own, field->pattern->type)) {
                char suffix[160];
                snprintf(suffix, sizeof suffix, ".%s",
                         field->name);
                place = own_resolve_place_key(
                    own, scrutinee, scrutinee_key, suffix,
                    field->pattern->span, field->pattern->type);
            }
            own_pattern(own, field->pattern, place, NULL);
        }
        return;
    case FREYA_PATTERN_TUPLE:
        for (i = 0; i < pattern->elems.count; i++) {
            own_pattern(own,
                        *(FreyaPattern **)freya_vec_get(
                            &pattern->elems, i),
                        -1, NULL);
        }
        return;
    default:
        return;
    }
}

static int own_pattern_binds_owned(Own *own,
                                   FreyaPattern *pattern) {
    size_t i;
    if (pattern == NULL) {
        return 0;
    }
    if (pattern->kind == FREYA_PATTERN_WILDCARD &&
        own_contains(own, pattern->type)) {
        return 1;
    }
    if ((pattern->kind == FREYA_PATTERN_BINDING ||
         pattern->kind == FREYA_PATTERN_NAME ||
         pattern->kind == FREYA_PATTERN_AT) &&
        !pattern->is_reference &&
        own_contains(own, pattern->type)) {
        return 1;
    }
    if (own_pattern_binds_owned(own, pattern->sub)) {
        return 1;
    }
    for (i = 0; i < pattern->fields.count; i++) {
        FreyaPatternField *field =
            (FreyaPatternField *)freya_vec_get(&pattern->fields, i);
        if (own_pattern_binds_owned(own, field->pattern)) {
            return 1;
        }
    }
    for (i = 0; i < pattern->elems.count; i++) {
        if (own_pattern_binds_owned(
                own,
                *(FreyaPattern **)freya_vec_get(&pattern->elems,
                                                i))) {
            return 1;
        }
    }
    return 0;
}

/* One match arm set, shared by the statement and expression
   forms. value_ctx applies to arm values; a NULL value is a
   statement arm body. Returns exits; held_out receives the
   obligation count of an expression match result. */
int own_match_arms(Own *own, FreyaExpr *scrutinee,
                   const FreyaVec *arms, int value_ctx, int is_expr,
                   int *held_out) {
    OwnSnapshot entry;
    OwnSnapshot *falls;
    size_t fall_count = 0;
    size_t i;
    int exits = 0;
    int scrutinee_index = -1;
    const char *scrutinee_key = NULL;
    int result_held = 0;
    int result_unknown = 0;
    if (held_out != NULL) {
        *held_out = 0;
    }
    if (scrutinee != NULL) {
        int binds = 0;
        for (i = 0; i < arms->count; i++) {
            FreyaMatchArm *arm =
                (FreyaMatchArm *)freya_vec_get(arms, i);
            if (own_pattern_binds_owned(own, arm->pattern)) {
                binds = 1;
            }
        }
        if (own_contains(own, scrutinee->type) && binds) {
            own_expr(own, scrutinee, CTX_CONSUME);
        } else {
            if (own_is_place_expr(scrutinee)) {
                scrutinee_index =
                    own_resolve_place(own, scrutinee, -2);
                if (scrutinee_index >= 0) {
                    scrutinee_key =
                        own->items[scrutinee_index].name;
                }
            }
            own_expr(own, scrutinee, CTX_BORROW);
        }
    }
    entry = own_snapshot(own);
    falls = (OwnSnapshot *)freya_arena_alloc(
        own->checker->arena,
        (arms->count == 0 ? 1 : arms->count) *
            sizeof(OwnSnapshot));
    for (i = 0; i < arms->count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(arms, i);
        size_t mark;
        int arm_exits;
        own_restore(own, &entry);
        own->depth++;
        mark = own->count;
        own_pattern(own, arm->pattern, scrutinee_index,
                    scrutinee_key);
        if (arm->guard != NULL) {
            own_expr(own, arm->guard, CTX_DISCARD);
        }
        if (is_expr) {
            int held = own_expr(own, arm->value, value_ctx);
            if (held < 0) {
                result_unknown = 1;
            } else if (i == 0 || held > result_held) {
                if (i > 0 && held != result_held) {
                    result_unknown = 1;
                }
                result_held = held;
            } else if (held != result_held) {
                result_unknown = 1;
            }
            arm_exits = EXIT_FALL;
        } else {
            arm_exits = own_block(own, &arm->body);
        }
        if (arm_exits & EXIT_FALL) {
            size_t j;
            for (j = mark; j < own->count; j++) {
                own_report_unconsumed(own, (int)j,
                                      "in this match arm");
            }
            own->count = entry.count;
            falls[fall_count++] = own_snapshot(own);
        }
        exits |= arm_exits;
        own->depth--;
    }
    if (fall_count > 0) {
        own_merge(own, falls, fall_count, entry.count);
    } else {
        own_restore(own, &entry);
    }
    if (held_out != NULL) {
        *held_out = result_unknown ? -1 : result_held;
    }
    return exits;
}

int own_block(Own *own, const FreyaVec *body) {
    size_t mark = own->count;
    size_t i;
    int exits = EXIT_FALL;
    own->depth++;
    for (i = 0; i < body->count; i++) {
        exits = own_stmt(
            own, *(FreyaStmt **)freya_vec_get(body, i));
        if (!(exits & EXIT_FALL)) {
            break;
        }
    }
    if (exits & EXIT_FALL) {
        for (i = mark; i < own->count; i++) {
            own_report_unconsumed(own, (int)i, "at scope exit");
        }
    }
    /* DEFER cleanups registered in this block run on every
       exit from it: deferred consumption becomes definite. */
    for (i = 0; i < own->count; i++) {
        OwnBinding *entry = &own->items[i];
        if (entry->kind != 0 && entry->state == ST_DEFERRED &&
            entry->defer_depth == own->depth) {
            entry->state = ST_CONSUMED;
            entry->held = 0;
            entry->defer_depth = -1;
            if (entry->parent >= 0) {
                own_adjust_held(own, entry->parent, -1, 0);
            }
            if (entry->root >= 0 && entry->root != (int)i &&
                entry->root != entry->parent) {
                own_adjust_held(own, entry->root, -1, 0);
                own_root_recheck(own, entry->root);
            }
        }
    }
    own->count = mark;
    own->depth--;
    return exits;
}

/* An iteration that can fall through after consuming an
   outer binding would consume it again on the next
   iteration, and zero iterations would leave it live. */
static void own_loop_fallthrough_check(Own *own,
                                       const OwnSnapshot *entry,
                                       FreyaSpan span) {
    size_t i;
    for (i = 0; i < entry->count; i++) {
        if (entry->entries[i].state == ST_LIVE &&
            (own->items[i].state == ST_LOOP_CONSUMED ||
             own->items[i].state == ST_MAYBE ||
             own->items[i].state == ST_CONSUMED) &&
            own->items[i].kind != OWN_HOLDER &&
            !own->items[i].reported) {
            own->items[i].reported = 1;
            own_diag(own, span,
                     "%s '%s' is consumed inside a loop, "
                     "which may run zero or many times; "
                     "consume it outside the loop",
                     own_kind_name(own->items[i].kind),
                     own->items[i].name);
        }
    }
}

static int own_loop_body(Own *own, FreyaStmt *stmt,
                         FreyaExpr *condition) {
    OwnSnapshot entry = own_snapshot(own);
    int saved_base = own->loop_base_depth;
    int exits;
    own->loop_depth++;
    own->loop_base_depth = own->depth;
    if (condition != NULL) {
        own_expr(own, condition, CTX_DISCARD);
    }
    exits = own_block(own, &stmt->body);
    if (exits & EXIT_FALL) {
        own_loop_fallthrough_check(own, &entry, stmt->span);
    }
    own->loop_depth--;
    own->loop_base_depth = saved_base;
    {
        OwnSnapshot falls[2];
        falls[0] = entry;
        falls[1] = own_snapshot(own);
        own_merge(own, falls, 2, entry.count);
    }
    return EXIT_FALL | (exits & EXIT_RETURN);
}

static void own_report_scope(Own *own, const char *where,
                             int min_depth) {
    size_t i;
    for (i = 0; i < own->count; i++) {
        if (own->items[i].depth > min_depth) {
            own_report_unconsumed(own, (int)i, where);
        }
    }
}

static int own_stmt(Own *own, FreyaStmt *stmt) {
    size_t i;
    switch (stmt->kind) {
    case FREYA_STMT_VARIABLE: {
        if (stmt->bindings.count > 0) {
            int tuple_literal =
                stmt->expr != NULL &&
                stmt->expr->kind == FREYA_EXPR_TUPLE;
            int init_place = own_receiver_entry(own, stmt->expr);
            int *helds = (int *)freya_arena_alloc(
                own->checker->arena,
                (stmt->bindings.count == 0
                     ? 1
                     : stmt->bindings.count) *
                    sizeof(int));
            if (tuple_literal) {
                for (i = 0; i < stmt->expr->args.count &&
                            i < stmt->bindings.count;
                     i++) {
                    helds[i] = own_expr(
                        own,
                        *(FreyaExpr **)freya_vec_get(
                            &stmt->expr->args, i),
                        CTX_CONSUME);
                }
            } else {
                own_expr(own, stmt->expr, CTX_CONSUME);
                for (i = 0; i < stmt->bindings.count; i++) {
                    helds[i] = -2;
                }
            }
            for (i = 0; i < stmt->bindings.count; i++) {
                FreyaBinding *binding = (FreyaBinding *)
                    freya_vec_get(&stmt->bindings, i);
                int kind = own_entry_kind(own, binding->type);
                int index;
                if (kind == 0) {
                    continue;
                }
                if (binding->name == NULL) {
                    own_diag(own, binding->span,
                             "a %s value is discarded by a "
                             "destructuring binding; bind it "
                             "and consume it",
                             kind == OWN_HOLDER
                                 ? "task-holding"
                                 : own_kind_name(kind));
                    continue;
                }
                if (binding->is_reference) {
                    int slot = -1;
                    if (init_place >= 0) {
                        char suffix[64];
                        snprintf(suffix, sizeof suffix, ".%zu",
                                 i);
                        slot = own_resolve_place_key(
                            own, init_place,
                            own->items[init_place].name, suffix,
                            binding->span, binding->type);
                    }
                    index = own_push(own, binding->name,
                                     binding->span, OWN_ALIAS,
                                     binding->type);
                    if (index >= 0) {
                        own->items[index].report_exit = 0;
                        if (slot >= 0) {
                            own->items[index].owner = slot;
                            own->items[index].root =
                                own->items[slot].root;
                        } else {
                            int borrowed = own_push(
                                own, binding->name,
                                binding->span, kind,
                                binding->type);
                            if (borrowed >= 0) {
                                own->items[borrowed].borrowed = 1;
                                own->items[borrowed]
                                    .report_exit = 0;
                                own->items[index].owner = borrowed;
                            }
                        }
                    }
                    continue;
                }
                index = own_push(own, binding->name,
                                 binding->span, kind,
                                 binding->type);
                if (index >= 0) {
                    int held = helds[i];
                    if (held == -2) {
                        held = own_fresh_held(own, binding->type);
                    }
                    if (kind == OWN_HOLDER) {
                        if (held < 0) {
                            own->items[index].held_unknown = 1;
                        } else {
                            own->items[index].held = held;
                        }
                    }
                }
            }
            return EXIT_FALL;
        }
        if (stmt->is_reference) {
            int kind = own_entry_kind(own, stmt->declared);
            int place = own_receiver_entry(own, stmt->expr);
            if (kind == 0) {
                own_expr(own, stmt->expr, CTX_BORROW);
                return EXIT_FALL;
            }
            if (place >= 0) {
                int index;
                own_borrow_check(own, place, stmt->span);
                index = own_push(own, stmt->name,
                                 stmt->name_span, OWN_ALIAS,
                                 stmt->declared);
                if (index >= 0) {
                    own->items[index].report_exit = 0;
                    own->items[index].owner = place;
                    own->items[index].root =
                        own->items[place].root;
                }
                return EXIT_FALL;
            }
            if (stmt->expr != NULL &&
                stmt->expr->kind == FREYA_EXPR_INDEX) {
                int container =
                    own_receiver_entry(own, stmt->expr->left);
                int index;
                own_expr(own, stmt->expr->right, CTX_CONSUME);
                if (container >= 0) {
                    if (own->items[container].held == 0 &&
                        !own->items[container].held_unknown) {
                        own_diag(own, stmt->span,
                                 "a task or task group stored "
                                 "in '%s' is used after it was "
                                 "consumed",
                                 own->items[container].name);
                    }
                    index = own_push(own, stmt->name,
                                     stmt->name_span, kind,
                                     stmt->declared);
                    if (index >= 0) {
                        own->items[index].is_place = 1;
                        own->items[index].report_exit = 0;
                        own->items[index].root =
                            own->items[container].root;
                        own->items[index].parent = container;
                        if (kind == OWN_HOLDER) {
                            own->items[index].held_unknown = 1;
                        }
                    }
                    return EXIT_FALL;
                }
            }
            if (stmt->expr != NULL &&
                stmt->expr->is_reference_result) {
                own_diag(own, stmt->span,
                         "a task or task group returned by "
                         "reference cannot be aliased here: "
                         "the owner cannot be tracked; return "
                         "it by value to transfer it");
                own_expr(own, stmt->expr, CTX_BORROW);
                return EXIT_FALL;
            }
            {
                int held = own_expr(own, stmt->expr, CTX_CONSUME);
                int index = own_push(own, stmt->name,
                                     stmt->name_span, kind,
                                     stmt->declared);
                if (index >= 0 && kind == OWN_HOLDER) {
                    if (held < 0) {
                        own->items[index].held_unknown = 1;
                    } else {
                        own->items[index].held = held;
                    }
                }
            }
            return EXIT_FALL;
        }
        {
            int kind = own_entry_kind(own, stmt->declared);
            int source = own_receiver_entry(own, stmt->expr);
            const char *source_key =
                source >= 0 ? own->items[source].name : NULL;
            int source_root =
                source >= 0 ? own->items[source].root : -1;
            int source_length =
                source >= 0 ? own->items[source].length : -1;
            int source_keys =
                source >= 0 ? own->items[source].keys_known : 0;
            int held;
            own->transferring = source >= 0;
            held = own_expr(own, stmt->expr, CTX_CONSUME);
            own->transferring = 0;
            int index = own_push(own, stmt->name,
                                 stmt->name_span, kind,
                                 stmt->declared);
            if (index >= 0) {
                if (kind == OWN_HOLDER) {
                    if (held < 0) {
                        own->items[index].held_unknown = 1;
                    } else {
                        own->items[index].held = held;
                    }
                    if (stmt->declared != NULL &&
                        stmt->declared->is_shared) {
                        own->items[index].borrowed = 1;
                        own->items[index].report_exit = 0;
                    }
                    if (stmt->expr != NULL &&
                        (stmt->expr->kind ==
                             FREYA_EXPR_ARRAY_LITERAL ||
                         stmt->expr->kind == FREYA_EXPR_TUPLE)) {
                        own->items[index].length =
                            (int)stmt->expr->args.count;
                    } else if (stmt->expr != NULL &&
                               stmt->expr->kind ==
                                   FREYA_EXPR_COLLECTION_LITERAL) {
                        own->items[index].length =
                            stmt->declared != NULL &&
                                    stmt->declared->kind ==
                                        FREYA_TYPE_MAP
                                ? (int)(stmt->expr->args.count / 2)
                                : (int)stmt->expr->args.count;
                        own->items[index].keys_known = 1;
                    } else if (source >= 0) {
                        own->items[index].length = source_length;
                        own->items[index].keys_known = source_keys;
                    }
                    if (source >= 0 && source_key != NULL &&
                        stmt->name != NULL &&
                        strcmp(source_key, stmt->name) != 0) {
                        own_transfer_places(
                            own, source_root, index, source_key,
                            stmt->name);
                    } else {
                        own_bind_places(own, index, stmt->name,
                                        stmt->expr, NULL, 0);
                    }
                }
            }
            return EXIT_FALL;
        }
    }
    case FREYA_STMT_ASSIGN: {
        int raw = -1;
        if (stmt->target != NULL &&
            stmt->target->kind == FREYA_EXPR_NAME) {
            raw = own_lookup_raw(own, stmt->target->text);
        }
        if (stmt->is_compound) {
            own_expr(own, stmt->target, CTX_BORROW);
            own_expr(own, stmt->expr, CTX_CONSUME);
            return EXIT_FALL;
        }
        if (raw >= 0 && own->items[raw].kind == OWN_ALIAS) {
            int place = own_receiver_entry(own, stmt->expr);
            if (place >= 0) {
                own_borrow_check(own, place, stmt->span);
                own->items[raw].owner = place;
                own->items[raw].root = own->items[place].root;
            } else {
                if (stmt->expr != NULL &&
                    own_contains(own, stmt->expr->type)) {
                    own_diag(own, stmt->span,
                             "a reference alias cannot rebind "
                             "to an untracked task or task "
                             "group place");
                }
                own_expr(own, stmt->expr, CTX_BORROW);
            }
            return EXIT_FALL;
        }
        if (raw >= 0) {
            int source = own_receiver_entry(own, stmt->expr);
            const char *source_key =
                source >= 0 ? own->items[source].name : NULL;
            int source_root =
                source >= 0 ? own->items[source].root : -1;
            int held;
            own->transferring = source >= 0;
            held = own_expr(own, stmt->expr, CTX_CONSUME);
            own->transferring = 0;
            OwnBinding *entry = &own->items[raw];
            int kind = stmt->expr == NULL
                           ? 0
                           : own_entry_kind(own, stmt->expr->type);
            if (own_entry_live(own, raw) && !entry->reported) {
                if (entry->kind == OWN_HOLDER) {
                    own_diag(own, stmt->span,
                             "a task or task group stored in "
                             "'%s' is overwritten before it is "
                             "consumed",
                             entry->name);
                } else if (entry->state == ST_DEFERRED) {
                    own_diag(own, stmt->span,
                             "%s '%s' is overwritten before "
                             "its DEFER cleanup consumes it",
                             own_kind_name(entry->kind),
                             entry->name);
                } else {
                    own_diag(own, stmt->span,
                             "%s '%s' is overwritten before "
                             "it is consumed",
                             own_kind_name(entry->kind),
                             entry->name);
                }
            }
            for (i = 0; i < own->count; i++) {
                if (own->items[i].is_place &&
                    own->items[i].root == raw) {
                    own->items[i].kind = 0;
                }
            }
            if (kind == 0) {
                entry->kind = 0;
                entry->held = 0;
                entry->held_unknown = 0;
                return EXIT_FALL;
            }
            entry->kind = kind;
            entry->type = stmt->expr->type;
            entry->state = ST_LIVE;
            entry->reported = 0;
            entry->defer_depth = -1;
            entry->span = stmt->name_span.line != 0
                              ? stmt->name_span
                              : stmt->span;
            if (kind == OWN_HOLDER) {
                entry->held = held < 0 ? 0 : held;
                entry->held_unknown = held < 0;
                entry->length = -1;
                entry->keys_known = 0;
                if (stmt->expr->kind ==
                        FREYA_EXPR_ARRAY_LITERAL ||
                    stmt->expr->kind == FREYA_EXPR_TUPLE) {
                    entry->length = (int)stmt->expr->args.count;
                } else if (stmt->expr->kind ==
                           FREYA_EXPR_COLLECTION_LITERAL) {
                    entry->length =
                        stmt->expr->type != NULL &&
                                stmt->expr->type->kind ==
                                    FREYA_TYPE_MAP
                            ? (int)(stmt->expr->args.count / 2)
                            : (int)stmt->expr->args.count;
                    entry->keys_known = 1;
                }
                if (source >= 0 && source_key != NULL &&
                    strcmp(source_key, entry->name) != 0) {
                    own_transfer_places(own, source_root, raw,
                                        source_key, entry->name);
                } else {
                    own_bind_places(own, raw, entry->name,
                                    stmt->expr, NULL, 0);
                }
            } else {
                entry->held = 1;
                entry->held_unknown = 0;
            }
            return EXIT_FALL;
        }
        if (stmt->target != NULL &&
            (stmt->target->kind == FREYA_EXPR_FIELD ||
             stmt->target->kind == FREYA_EXPR_INDEX)) {
            int dynamic_index =
                stmt->target->kind == FREYA_EXPR_INDEX &&
                stmt->target->right != NULL &&
                stmt->target->right->kind !=
                    FREYA_EXPR_INTEGER &&
                stmt->target->right->kind != FREYA_EXPR_STRING;
            int place = dynamic_index
                            ? -1
                            : own_receiver_entry(own,
                                                 stmt->target);
            int container =
                own_receiver_entry(own, stmt->target->left);
            int source = own_receiver_entry(own, stmt->expr);
            const char *source_key =
                source >= 0 ? own->items[source].name : NULL;
            int source_root =
                source >= 0 ? own->items[source].root : -1;
            int held;
            if (stmt->target->kind == FREYA_EXPR_INDEX) {
                own_expr(own, stmt->target->right, CTX_CONSUME);
            }
            own->transferring = source >= 0;
            held = own_expr(own, stmt->expr, CTX_CONSUME);
            own->transferring = 0;
            if (dynamic_index) {
                if (held != 0) {
                    own_store_reject(
                        own, stmt->span,
                        "through a dynamic index");
                } else if (container >= 0 &&
                           own_entry_live(own, container) &&
                           stmt->expr != NULL &&
                           own_contains(own, stmt->expr->type)) {
                    own_diag(own, stmt->span,
                             "a task or task group stored in "
                             "'%s' is overwritten through a "
                             "dynamic index before it is "
                             "consumed",
                             own->items[container].name);
                }
                return EXIT_FALL;
            }
            if (place < 0) {
                if (held != 0) {
                    own_store_reject(
                        own, stmt->span,
                        "in an untracked field or element");
                }
                return EXIT_FALL;
            }
            if (held != 0 &&
                !own_can_store(
                    own, place,
                    stmt->target->left == NULL
                        ? NULL
                        : stmt->target->left->type,
                    stmt->span, held)) {
                return EXIT_FALL;
            }
            {
                OwnBinding *entry = &own->items[place];
                int old_held = entry->held;
                int old_unknown = entry->held_unknown;
                if (own_entry_live(own, place) &&
                    !entry->reported) {
                    if (entry->state == ST_DEFERRED) {
                        own_diag(own, stmt->span,
                                 "a task or task group stored "
                                 "in '%s' is overwritten "
                                 "before its DEFER cleanup "
                                 "consumes it",
                                 entry->name);
                    } else {
                        own_diag(own, stmt->span,
                                 "a task or task group stored "
                                 "in '%s' is overwritten "
                                 "before it is consumed",
                                 entry->name);
                    }
                }
                entry->kind = own_entry_kind(
                    own, stmt->expr == NULL ? NULL
                                            : stmt->expr->type);
                if (entry->kind == 0) {
                    entry->kind = OWN_HOLDER;
                }
                entry->type = stmt->expr == NULL
                                  ? entry->type
                                  : stmt->expr->type;
                entry->state = ST_LIVE;
                entry->reported = 0;
                entry->defer_depth = -1;
                entry->held = held < 0 ? 0 : held;
                entry->held_unknown = held < 0;
                if (entry->parent >= 0) {
                    own_adjust_held(
                        own, entry->parent,
                        (held < 0 ? 0 : held) - old_held,
                        held < 0 || old_unknown);
                }
                if (entry->root >= 0 && entry->root != place &&
                    entry->root != entry->parent) {
                    own_adjust_held(
                        own, entry->root,
                        (held < 0 ? 0 : held) - old_held,
                        held < 0 || old_unknown);
                }
                if (source >= 0 && source_key != NULL &&
                    own_entry_kind(own, stmt->expr->type) ==
                        OWN_HOLDER) {
                    own_transfer_places(own, source_root,
                                        entry->root, source_key,
                                        entry->name);
                } else if (own_entry_kind(
                               own, stmt->expr == NULL
                                        ? NULL
                                        : stmt->expr->type) ==
                           OWN_HOLDER) {
                    own_bind_places(own, entry->root,
                                    entry->name, stmt->expr,
                                    NULL, 0);
                }
            }
            return EXIT_FALL;
        }
        {
            int held = own_expr(own, stmt->expr, CTX_CONSUME);
            own_expr(own, stmt->target, CTX_BORROW);
            if (held != 0) {
                own_store_reject(own, stmt->span,
                                 "in an untracked place");
            }
            return EXIT_FALL;
        }
    }
    case FREYA_STMT_EXPR:
        own_expr(own, stmt->expr, CTX_DISCARD);
        if (stmt->expr != NULL &&
            stmt->expr->kind == FREYA_EXPR_CALL &&
            (stmt->expr->std_id == FREYA_STD_EXIT ||
             (stmt->expr->left != NULL &&
              stmt->expr->left->kind == FREYA_EXPR_NAME &&
              stmt->expr->left->text != NULL &&
              strcmp(stmt->expr->left->text, "panic") == 0 &&
              stmt->expr->module_alias == NULL))) {
            own_report_scope(own, "before this exit", -1);
            return EXIT_RETURN;
        }
        return EXIT_FALL;
    case FREYA_STMT_IF: {
        OwnSnapshot entry = own_snapshot(own);
        OwnSnapshot *falls = (OwnSnapshot *)freya_arena_alloc(
            own->checker->arena,
            (stmt->branches.count + 1) * sizeof(OwnSnapshot));
        size_t fall_count = 0;
        int has_else = 0;
        int exits = 0;
        {
            OwnSnapshot state = entry;
            for (i = 0; i < stmt->branches.count; i++) {
                FreyaBranch *branch = (FreyaBranch *)freya_vec_get(
                    &stmt->branches, i);
                int branch_exits;
                own_restore(own, &state);
                if (branch->condition != NULL) {
                    own_expr(own, branch->condition, CTX_DISCARD);
                    state = own_snapshot(own);
                } else {
                    has_else = 1;
                }
                branch_exits = own_block(own, &branch->body);
                if (branch_exits & EXIT_FALL) {
                    own->count = entry.count;
                    falls[fall_count++] = own_snapshot(own);
                }
                exits |= branch_exits;
            }
            if (!has_else) {
                falls[fall_count++] = state;
                exits |= EXIT_FALL;
            }
        }
        if (fall_count > 0) {
            own_merge(own, falls, fall_count, entry.count);
        } else {
            own_restore(own, &entry);
        }
        return exits;
    }
    case FREYA_STMT_WHILE:
        return own_loop_body(own, stmt, stmt->expr);
    case FREYA_STMT_FOR: {
        OwnSnapshot entry;
        int saved_base;
        int exits;
        int iterable = own_receiver_entry(own, stmt->expr);
        int iterable_held = 0;
        int binding = -1;
        int binding_kind = own_entry_kind(own, stmt->declared);
        int shared_iterable =
            stmt->expr != NULL && stmt->expr->type != NULL &&
            stmt->expr->type->is_shared;
        int borrowed_iterable =
            iterable >= 0 &&
            (own->items[iterable].borrowed ||
             own->items[own->items[iterable].root].borrowed);
        if (iterable >= 0) {
            iterable_held = own->items[iterable].held_unknown
                                ? -1
                                : own->items[iterable].held;
        } else {
            iterable_held = own_expr(own, stmt->expr, CTX_CONSUME);
        }
        own_expr(own, stmt->range_end, CTX_CONSUME);
        if (binding_kind != 0 && shared_iterable &&
            !stmt->is_reference) {
            own_diag(own, stmt->span,
                     "a task or task group cannot be "
                     "consumed by iterating a SHARED "
                     "container: aliases share the "
                     "obligation");
        }
        if (binding_kind != 0 && borrowed_iterable &&
            !stmt->is_reference) {
            own_diag(own, stmt->span,
                     "a task or task group cannot be "
                     "consumed by iterating a borrowed "
                     "container: the owner still consumes "
                     "each stored task exactly once");
        }
        entry = own_snapshot(own);
        saved_base = own->loop_base_depth;
        own->loop_depth++;
        own->loop_base_depth = own->depth;
        own->depth++;
        if (binding_kind != 0) {
            if (stmt->is_reference) {
                binding = own_push(own, stmt->name,
                                   stmt->name_span, binding_kind,
                                   stmt->declared);
                if (binding >= 0) {
                    own->items[binding].is_place = 1;
                    own->items[binding].report_exit = 0;
                    own->items[binding].parent = iterable;
                    own->items[binding].root =
                        iterable >= 0
                            ? own->items[iterable].root
                            : binding;
                    if (binding_kind == OWN_HOLDER) {
                        own->items[binding].held_unknown = 1;
                    }
                    if (shared_iterable || borrowed_iterable) {
                        own->items[binding].borrowed = 1;
                    }
                }
            } else {
                binding = own_push(own, stmt->name,
                                   stmt->name_span, binding_kind,
                                   stmt->declared);
                if (binding >= 0 &&
                    binding_kind == OWN_HOLDER) {
                    int held =
                        own_fresh_held(own, stmt->declared);
                    if (held < 0) {
                        own->items[binding].held_unknown = 1;
                    } else {
                        own->items[binding].held = held;
                    }
                }
            }
        }
        exits = own_block(own, &stmt->body);
        if ((exits & (EXIT_FALL | EXIT_CONTINUE)) &&
            binding >= 0 && !stmt->is_reference) {
            own_report_unconsumed(
                own, binding, "at the end of this loop iteration");
        }
        {
            int binding_consumed =
                binding < 0 ||
                own->items[binding].state == ST_CONSUMED ||
                own->items[binding].state == ST_DEFERRED ||
                (binding_kind == OWN_HOLDER &&
                 own->items[binding].held == 0 &&
                 !own->items[binding].held_unknown);
            own->count = entry.count;
            if (exits & EXIT_FALL) {
                own_loop_fallthrough_check(own, &entry,
                                           stmt->span);
            }
            own->depth--;
            own->loop_depth--;
            own->loop_base_depth = saved_base;
            {
                OwnSnapshot falls[2];
                OwnBinding cleared;
                int have_cleared = 0;
                memset(&cleared, 0, sizeof cleared);
                falls[0] = entry;
                falls[1] = own_snapshot(own);
                if (iterable >= 0 && binding_kind != 0 &&
                    binding_consumed &&
                    !(exits & EXIT_BREAK) &&
                    !shared_iterable && !borrowed_iterable) {
                    cleared = own->items[iterable];
                    cleared.held = 0;
                    cleared.held_unknown = 0;
                    cleared.state = ST_LIVE;
                    have_cleared = 1;
                }
                own_merge(own, falls, 2, entry.count);
                if (have_cleared) {
                    int root = own->items[iterable].root;
                    own->items[iterable] = cleared;
                    own_invalidate_slots(own, iterable);
                    if (root >= 0 && root != iterable) {
                        own_root_recheck(own, root);
                    }
                } else if (iterable >= 0 &&
                           binding_kind != 0 &&
                           (exits & EXIT_BREAK) &&
                           iterable_held != 0) {
                    own->items[iterable].held_unknown = 1;
                    own->items[iterable].length = -1;
                }
                if (iterable < 0 && iterable_held != 0 &&
                    binding_kind != 0 &&
                    ((exits & EXIT_BREAK) || !binding_consumed)) {
                    own_diag(own, stmt->span,
                             "a task or task group stored in "
                             "the iterated value is not "
                             "consumed before this loop exits");
                }
            }
        }
        return EXIT_FALL | (exits & EXIT_RETURN);
    }
    case FREYA_STMT_BREAK:
    case FREYA_STMT_CONTINUE:
        for (i = 0; i < own->count; i++) {
            if (stmt->kind == FREYA_STMT_CONTINUE &&
                own->items[i].depth <= own->loop_base_depth &&
                own->items[i].state == ST_LOOP_CONSUMED &&
                !own->items[i].reported) {
                own->items[i].reported = 1;
                own_diag(own, stmt->span,
                         "%s '%s' is consumed inside a loop "
                         "before this continue, so the next "
                         "iteration would consume it again",
                         own_kind_name(own->items[i].kind),
                         own->items[i].name);
            }
            if (own->items[i].depth > own->loop_base_depth) {
                own_report_unconsumed(
                    own, (int)i,
                    stmt->kind == FREYA_STMT_BREAK
                        ? "before this break"
                        : "before this continue");
            }
        }
        return stmt->kind == FREYA_STMT_BREAK ? EXIT_BREAK
                                              : EXIT_CONTINUE;
    case FREYA_STMT_RETURN:
        own_expr(own, stmt->expr, CTX_CONSUME);
        own_report_scope(own, "before this return", -1);
        return EXIT_RETURN;
    case FREYA_STMT_YIELD:
        own_expr(own, stmt->expr, CTX_CONSUME);
        return EXIT_FALL;
    case FREYA_STMT_MATCH:
        return own_match_arms(own, stmt->expr, &stmt->arms,
                              CTX_DISCARD, 0, NULL);
    case FREYA_STMT_DEFER: {
        FreyaFunction *cleanup =
            stmt->expr == NULL ? NULL : stmt->expr->lambda;
        if (cleanup != NULL && cleanup->body.count == 1) {
            FreyaStmt *body = *(FreyaStmt **)freya_vec_get(
                &cleanup->body, 0);
            own->in_defer++;
            own_expr(own, body->expr, CTX_DISCARD);
            own->in_defer--;
        } else {
            own_expr(own, stmt->expr, CTX_DISCARD);
        }
        return EXIT_FALL;
    }
    case FREYA_STMT_USING: {
        size_t mark;
        int exits;
        int held = own_expr(own, stmt->expr, CTX_CONSUME);
        int kind = own_entry_kind(own, stmt->declared);
        mark = own->count;
        if (!stmt->is_reference && kind != 0) {
            int index = own_push(own, stmt->name,
                                 stmt->name_span, kind,
                                 stmt->declared);
            if (index >= 0 && kind == OWN_HOLDER) {
                if (held < 0) {
                    own->items[index].held_unknown = 1;
                } else {
                    own->items[index].held = held;
                }
            }
        }
        exits = own_block(own, &stmt->body);
        if (exits & EXIT_FALL) {
            for (i = mark; i < own->count; i++) {
                own_report_unconsumed(own, (int)i,
                                      "at the end of this "
                                      "using block");
            }
        }
        own->count = mark;
        return exits;
    }
    case FREYA_STMT_SELECT: {
        OwnSnapshot entry;
        OwnSnapshot *falls;
        size_t fall_count = 0;
        int exits = 0;
        entry = own_snapshot(own);
        falls = (OwnSnapshot *)freya_arena_alloc(
            own->checker->arena,
            (stmt->select_arms.count == 0
                 ? 1
                 : stmt->select_arms.count) *
                sizeof(OwnSnapshot));
        for (i = 0; i < stmt->select_arms.count; i++) {
            FreyaSelectArm *arm = (FreyaSelectArm *)freya_vec_get(
                &stmt->select_arms, i);
            size_t mark;
            int arm_exits;
            own_restore(own, &entry);
            own_expr(own, arm->channel, CTX_BORROW);
            if (arm->value != NULL &&
                own_contains(own, arm->value->type)) {
                own_diag(own, arm->value->span,
                         "a task or task group cannot cross "
                         "a channel: it names suspended "
                         "execution in one heap");
            }
            own_expr(own, arm->value, CTX_CONSUME);
            own->depth++;
            mark = own->count;
            if (!arm->binding_is_reference) {
                int kind =
                    own_entry_kind(own, arm->binding_type);
                int index = own_push(own, arm->binding,
                                     arm->binding_span, kind,
                                     arm->binding_type);
                if (index >= 0 && kind == OWN_HOLDER) {
                    own->items[index].held_unknown = 1;
                }
            }
            arm_exits = own_block(own, &arm->body);
            if (arm_exits & EXIT_FALL) {
                size_t j;
                for (j = mark; j < own->count; j++) {
                    own_report_unconsumed(
                        own, (int)j, "in this select arm");
                }
                own->count = entry.count;
                falls[fall_count++] = own_snapshot(own);
            }
            exits |= arm_exits;
            own->depth--;
        }
        if (fall_count > 0) {
            own_merge(own, falls, fall_count, entry.count);
        } else {
            own_restore(own, &entry);
        }
        return exits;
    }
    case FREYA_STMT_DO_NOTHING:
    default:
        return EXIT_FALL;
    }
}
