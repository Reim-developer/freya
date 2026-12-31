#include "checker/internal.h"
#include "core/util.h"

#include <stdlib.h>

/* Explicit async task ownership: a Task or TaskGroup binding
   is consumed exactly once on every path. This pass runs
   after a function or lambda body is type-checked, over the
   typed AST: callee_function carries parameter modes, so a
   value argument transfers and a reference argument borrows.
   is_done and cancel borrow; AWAIT, detach_task,
   detach_group, group join, return, field or container
   store, and construction transfer. Anything the pass cannot
   prove (a task inside a struct or container binding, a
   reference alias) is left to the block_on_task runtime
   boundary, which errors on a pending owned task. */

enum {
    OWN_TASK = 1,
    OWN_GROUP = 2
};

enum {
    ST_LIVE = 0,
    ST_CONSUMED = 1,
    ST_MAYBE = 2,
    /* Consumed inside a loop body on a path that may exit
       the loop (return or break) before another iteration:
       definite for that exit, indefinite if the iteration
       falls through to a next one. */
    ST_LOOP_CONSUMED = 3
};

enum {
    CTX_CONSUME = 0,
    CTX_BORROW = 1,
    CTX_DISCARD = 2
};

enum {
    EXIT_FALL = 1,
    EXIT_RETURN = 2,
    EXIT_BREAK = 4,
    EXIT_CONTINUE = 8
};

typedef struct {
    const char *name;
    FreyaSpan span;
    int kind;
    int state;
    int depth;
    int reported;
} OwnBinding;

typedef struct {
    FreyaChecker *checker;
    OwnBinding *items;
    size_t count;
    size_t capacity;
    int depth;
    int loop_depth;
    int loop_base_depth;
} Own;

static int own_kind_of(Own *own, const FreyaType *type) {
    if (type == NULL) {
        return 0;
    }
    if (type->kind == FREYA_TYPE_TASK) {
        return OWN_TASK;
    }
    if (freya_checker_type_is_task_group(own->checker, type)) {
        return OWN_GROUP;
    }
    return 0;
}

static const char *own_kind_name(int kind) {
    return kind == OWN_GROUP ? "task group" : "task";
}

static OwnBinding *own_lookup(Own *own, const char *name) {
    size_t i = own->count;
    if (name == NULL) {
        return NULL;
    }
    while (i > 0) {
        i--;
        if (strcmp(own->items[i].name, name) == 0) {
            return &own->items[i];
        }
    }
    return NULL;
}

static void own_push(Own *own, const char *name, FreyaSpan span,
                     int kind) {
    if (name == NULL || kind == 0) {
        return;
    }
    if (own->count == own->capacity) {
        size_t next = own->capacity == 0 ? 16 : own->capacity * 2;
        own->items = (OwnBinding *)freya_xrealloc(
            own->items, next * sizeof(OwnBinding));
        own->capacity = next;
    }
    own->items[own->count].name = name;
    own->items[own->count].span = span;
    own->items[own->count].kind = kind;
    own->items[own->count].state = ST_LIVE;
    own->items[own->count].depth = own->depth;
    own->items[own->count].reported = 0;
    own->count++;
}

static void own_report_unconsumed(Own *own, OwnBinding *binding,
                                  const char *where) {
    char message[256];
    if (binding->state == ST_CONSUMED ||
        binding->state == ST_LOOP_CONSUMED || binding->reported) {
        return;
    }
    binding->reported = 1;
    snprintf(message, sizeof message,
             "%s '%s' is not consumed %s: await it, detach it, "
             "transfer it, or join its task group",
             own_kind_name(binding->kind), binding->name, where);
    freya_checker_diag(own->checker, binding->span,
                       FREYA_DIAG_CONCURRENCY_OWNERSHIP, "%s",
                       message);
}

static void own_consume(Own *own, OwnBinding *binding,
                        FreyaSpan span) {
    char message[256];
    if (binding->state == ST_CONSUMED ||
        binding->state == ST_LOOP_CONSUMED) {
        snprintf(message, sizeof message,
                 "%s '%s' is already consumed; a task is "
                 "consumed exactly once",
                 own_kind_name(binding->kind), binding->name);
        freya_checker_diag(own->checker, span,
                           FREYA_DIAG_CONCURRENCY_OWNERSHIP, "%s",
                           message);
        return;
    }
    if (binding->state == ST_MAYBE) {
        snprintf(message, sizeof message,
                 "%s '%s' may already be consumed on another "
                 "path; consumption must be definite",
                 own_kind_name(binding->kind), binding->name);
        freya_checker_diag(own->checker, span,
                           FREYA_DIAG_CONCURRENCY_OWNERSHIP, "%s",
                           message);
        binding->state = ST_CONSUMED;
        return;
    }
    if (own->loop_depth > 0 &&
        binding->depth <= own->loop_base_depth) {
        /* Legal on a path that leaves the loop before the
           next iteration; own_loop_body and the for case
           diagnose it when an iteration can fall through. */
        binding->state = ST_LOOP_CONSUMED;
        return;
    }
    binding->state = ST_CONSUMED;
}

static void own_borrow_check(Own *own, OwnBinding *binding,
                             FreyaSpan span) {
    char message[256];
    if (binding->state == ST_LIVE) {
        return;
    }
    snprintf(message, sizeof message,
             "%s '%s' is used after it was consumed",
             own_kind_name(binding->kind), binding->name);
    freya_checker_diag(own->checker, span,
                       FREYA_DIAG_CONCURRENCY_OWNERSHIP, "%s",
                       message);
}

/* Snapshot of the states of the first count bindings. */
typedef struct {
    int *states;
    int *reported;
    size_t count;
} OwnSnapshot;

static OwnSnapshot own_snapshot(Own *own) {
    OwnSnapshot snap;
    size_t i;
    snap.count = own->count;
    snap.states = (int *)freya_arena_alloc(
        own->checker->arena,
        (snap.count == 0 ? 1 : snap.count) * sizeof(int));
    snap.reported = (int *)freya_arena_alloc(
        own->checker->arena,
        (snap.count == 0 ? 1 : snap.count) * sizeof(int));
    for (i = 0; i < snap.count; i++) {
        snap.states[i] = own->items[i].state;
        snap.reported[i] = own->items[i].reported;
    }
    return snap;
}

static void own_restore(Own *own, const OwnSnapshot *snap) {
    size_t i;
    own->count = snap->count;
    for (i = 0; i < snap->count; i++) {
        own->items[i].state = snap->states[i];
        own->items[i].reported = snap->reported[i];
    }
}

/* Merge fallthrough snapshots into the current bindings:
   consumed only when every path consumed, live only when
   every path left it live, maybe otherwise. */
static void own_merge(Own *own, const OwnSnapshot *snaps,
                      size_t snap_count, size_t binding_count) {
    size_t i;
    size_t j;
    own->count = binding_count;
    for (i = 0; i < binding_count; i++) {
        int state = snaps[0].states[i];
        int reported = snaps[0].reported[i];
        for (j = 1; j < snap_count; j++) {
            if (snaps[j].states[i] != state) {
                state = ST_MAYBE;
            }
            reported = reported || snaps[j].reported[i];
        }
        own->items[i].state = state;
        own->items[i].reported = reported;
    }
}

static int own_block(Own *own, const FreyaVec *body);
static int own_stmt(Own *own, FreyaStmt *stmt);
static void own_expr(Own *own, FreyaExpr *expr, int ctx);

static void own_pattern(Own *own, FreyaPattern *pattern) {
    size_t i;
    if (pattern == NULL) {
        return;
    }
    switch (pattern->kind) {
    case FREYA_PATTERN_WILDCARD: {
        int kind = own_kind_of(own, pattern->type);
        if (kind != 0) {
            char message[192];
            snprintf(message, sizeof message,
                     "a %s value is discarded by a wildcard "
                     "pattern; bind it and consume it",
                     own_kind_name(kind));
            freya_checker_diag(own->checker, pattern->span,
                               FREYA_DIAG_CONCURRENCY_OWNERSHIP,
                               "%s", message);
        }
        return;
    }
    case FREYA_PATTERN_BINDING:
    case FREYA_PATTERN_NAME:
        if (!pattern->is_reference) {
            own_push(own, pattern->name, pattern->span,
                     own_kind_of(own, pattern->type));
        }
        return;
    case FREYA_PATTERN_AT: {
        int kind = own_kind_of(own, pattern->type);
        if (kind != 0 && !pattern->is_reference) {
            own_push(own, pattern->name, pattern->span, kind);
            /* The at binding owns the value; a wildcard
               subpattern under it discards nothing. */
            if (pattern->sub != NULL &&
                pattern->sub->kind != FREYA_PATTERN_WILDCARD) {
                own_pattern(own, pattern->sub);
            }
        } else {
            own_pattern(own, pattern->sub);
        }
        return;
    }
    case FREYA_PATTERN_VARIANT:
        own_pattern(own, pattern->sub);
        return;
    case FREYA_PATTERN_STRUCT:
        for (i = 0; i < pattern->fields.count; i++) {
            FreyaPatternField *field = (FreyaPatternField *)
                freya_vec_get(&pattern->fields, i);
            own_pattern(own, field->pattern);
        }
        return;
    case FREYA_PATTERN_TUPLE:
        for (i = 0; i < pattern->elems.count; i++) {
            own_pattern(own, *(FreyaPattern **)freya_vec_get(
                                 &pattern->elems, i));
        }
        return;
    default:
        return;
    }
}

/* One match arm set, shared by the statement and expression
   forms. value_ctx applies to arm values; a NULL value is a
   statement arm body. */
static int own_match_arms(Own *own, FreyaExpr *scrutinee,
                          const FreyaVec *arms, int value_ctx,
                          int is_expr) {
    OwnSnapshot entry;
    OwnSnapshot *falls;
    size_t fall_count = 0;
    size_t i;
    int exits = 0;
    if (scrutinee != NULL) {
        own_expr(own, scrutinee,
                 own_kind_of(own, scrutinee->type) != 0
                     ? CTX_CONSUME
                     : CTX_BORROW);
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
        own_pattern(own, arm->pattern);
        if (arm->guard != NULL) {
            own_expr(own, arm->guard, CTX_DISCARD);
        }
        if (is_expr) {
            own_expr(own, arm->value, value_ctx);
            arm_exits = EXIT_FALL;
        } else {
            arm_exits = own_block(own, &arm->body);
        }
        if (arm_exits & EXIT_FALL) {
            size_t j;
            for (j = mark; j < own->count; j++) {
                own_report_unconsumed(own, &own->items[j],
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
    return exits;
}

static void own_args(Own *own, FreyaExpr *expr,
                     const FreyaFunction *callee, size_t offset) {
    size_t i;
    for (i = 0; i < expr->args.count; i++) {
        FreyaExpr *arg =
            *(FreyaExpr **)freya_vec_get(&expr->args, i);
        int ctx = CTX_CONSUME;
        if (callee != NULL && offset + i < callee->params.count) {
            FreyaParam *param = (FreyaParam *)freya_vec_get(
                &callee->params, offset + i);
            if (param->is_reference) {
                ctx = CTX_BORROW;
            }
        } else if (callee == NULL && expr->left != NULL &&
                   expr->left->type != NULL &&
                   expr->left->type->kind == FREYA_TYPE_FUNCTION &&
                   i < expr->left->type->params.count) {
            FreyaType *param = *(FreyaType **)freya_vec_get(
                &expr->left->type->params, i);
            if (param->binding_is_reference) {
                ctx = CTX_BORROW;
            }
        }
        own_expr(own, arg, ctx);
    }
}

static int own_expr_contains_owned(Own *own, FreyaExpr *expr) {
    size_t i;
    for (i = 0; i < expr->args.count; i++) {
        FreyaExpr *arg =
            *(FreyaExpr **)freya_vec_get(&expr->args, i);
        if (own_kind_of(own, arg->type) != 0) {
            return 1;
        }
    }
    for (i = 0; i < expr->fields.count; i++) {
        FreyaFieldInit *field =
            (FreyaFieldInit *)freya_vec_get(&expr->fields, i);
        if (field->value != NULL &&
            own_kind_of(own, field->value->type) != 0) {
            return 1;
        }
    }
    return 0;
}

static void own_expr(Own *own, FreyaExpr *expr, int ctx) {
    size_t i;
    int kind;
    if (expr == NULL) {
        return;
    }
    kind = own_kind_of(own, expr->type);
    switch (expr->kind) {
    case FREYA_EXPR_NAME: {
        OwnBinding *binding = own_lookup(own, expr->text);
        if (binding != NULL) {
            if (ctx == CTX_BORROW) {
                own_borrow_check(own, binding, expr->span);
            } else if (ctx == CTX_DISCARD) {
                char message[256];
                snprintf(message, sizeof message,
                         "%s '%s' is discarded; consume it "
                         "exactly once",
                         own_kind_name(binding->kind),
                         binding->name);
                freya_checker_diag(
                    own->checker, expr->span,
                    FREYA_DIAG_CONCURRENCY_OWNERSHIP, "%s",
                    message);
                binding->state = ST_CONSUMED;
                binding->reported = 1;
            } else {
                own_consume(own, binding, expr->span);
            }
        } else if (kind != 0 && ctx == CTX_DISCARD) {
            char message[192];
            snprintf(message, sizeof message,
                     "a %s value is discarded; consume it "
                     "exactly once",
                     own_kind_name(kind));
            freya_checker_diag(own->checker, expr->span,
                               FREYA_DIAG_CONCURRENCY_OWNERSHIP,
                               "%s", message);
        }
        return;
    }
    case FREYA_EXPR_AWAIT:
        own_expr(own, expr->left, CTX_CONSUME);
        break;
    case FREYA_EXPR_CALL:
        if (expr->left != NULL &&
            expr->left->kind != FREYA_EXPR_NAME) {
            own_expr(own, expr->left, CTX_BORROW);
        }
        own_args(own, expr, expr->callee_function, 0);
        break;
    case FREYA_EXPR_METHOD_CALL: {
        FreyaExpr *receiver = expr->left;
        int receiver_kind =
            receiver == NULL ? 0
                             : own_kind_of(own, receiver->type);
        if (expr->core_method == FREYA_CORE_TASK_CANCEL ||
            expr->core_method == FREYA_CORE_TASK_IS_DONE ||
            expr->core_method == FREYA_CORE_FUTURE_IS_DONE) {
            /* Borrowing queries: cancel requests cancellation
               but does not consume; the task still needs an
               AWAIT or a detach. */
            own_expr(own, receiver, CTX_BORROW);
        } else if (receiver_kind == OWN_GROUP &&
                   expr->text != NULL &&
                   strcmp(expr->text, "spawn") == 0) {
            own_expr(own, receiver, CTX_BORROW);
        } else if (receiver_kind == OWN_GROUP &&
                   expr->text != NULL &&
                   strcmp(expr->text, "join") == 0) {
            own_expr(own, receiver, CTX_CONSUME);
        } else if (expr->callee_function != NULL &&
                   expr->callee_function->params.count > 0 &&
                   ((FreyaParam *)freya_vec_get(
                        &expr->callee_function->params, 0))
                       ->is_reference) {
            own_expr(own, receiver, CTX_BORROW);
        } else {
            own_expr(own, receiver, CTX_CONSUME);
        }
        own_args(own, expr, expr->callee_function, 1);
        break;
    }
    case FREYA_EXPR_FIELD:
        own_expr(own, expr->left, CTX_BORROW);
        break;
    case FREYA_EXPR_INDEX:
        own_expr(own, expr->left, CTX_BORROW);
        own_expr(own, expr->right, CTX_CONSUME);
        break;
    case FREYA_EXPR_SLICE:
        own_expr(own, expr->left, CTX_BORROW);
        own_expr(own, expr->right, CTX_CONSUME);
        for (i = 0; i < expr->args.count; i++) {
            own_expr(own,
                     *(FreyaExpr **)freya_vec_get(&expr->args, i),
                     CTX_CONSUME);
        }
        break;
    case FREYA_EXPR_RANGE:
        own_expr(own, expr->left, CTX_CONSUME);
        own_expr(own, expr->right, CTX_CONSUME);
        break;
    case FREYA_EXPR_UNARY:
        own_expr(own, expr->left, CTX_BORROW);
        break;
    case FREYA_EXPR_BINARY:
        if (expr->op == FREYA_OP_AND || expr->op == FREYA_OP_OR) {
            OwnSnapshot entry;
            OwnSnapshot falls[2];
            own_expr(own, expr->left, CTX_DISCARD);
            entry = own_snapshot(own);
            falls[0] = entry;
            own_expr(own, expr->right, CTX_DISCARD);
            falls[1] = own_snapshot(own);
            own_merge(own, falls, 2, entry.count);
        } else if (expr->op == FREYA_OP_EQ ||
                   expr->op == FREYA_OP_NE ||
                   expr->op == FREYA_OP_IDENTICAL ||
                   expr->op == FREYA_OP_NOT_IDENTICAL ||
                   expr->op == FREYA_OP_IN ||
                   expr->op == FREYA_OP_NOT_IN) {
            own_expr(own, expr->left, CTX_BORROW);
            own_expr(own, expr->right, CTX_BORROW);
        } else {
            own_expr(own, expr->left, CTX_CONSUME);
            own_expr(own, expr->right, CTX_CONSUME);
        }
        break;
    case FREYA_EXPR_CONDITIONAL: {
        OwnSnapshot entry;
        OwnSnapshot falls[2];
        own_expr(own, expr->left, CTX_DISCARD);
        entry = own_snapshot(own);
        /* Conditional branches ride in args: then, else. */
        if (expr->args.count > 0) {
            own_expr(own,
                     *(FreyaExpr **)freya_vec_get(&expr->args, 0),
                     ctx);
        }
        falls[0] = own_snapshot(own);
        own_restore(own, &entry);
        if (expr->args.count > 1) {
            own_expr(own,
                     *(FreyaExpr **)freya_vec_get(&expr->args, 1),
                     ctx);
        }
        falls[1] = own_snapshot(own);
        own_merge(own, falls, 2, entry.count);
        return;
    }
    case FREYA_EXPR_MATCH:
        own_match_arms(own, expr->left, &expr->arms, ctx, 1);
        return;
    case FREYA_EXPR_LAMBDA:
        for (i = 0; i < expr->captures.count; i++) {
            FreyaCapture *capture =
                (FreyaCapture *)freya_vec_get(&expr->captures, i);
            OwnBinding *binding = own_lookup(own, capture->name);
            if (binding != NULL) {
                if (capture->is_reference) {
                    own_borrow_check(own, binding, expr->span);
                } else {
                    own_consume(own, binding, expr->span);
                }
            }
        }
        return;
    case FREYA_EXPR_CONSTRUCTION:
    case FREYA_EXPR_ARRAY_LITERAL:
    case FREYA_EXPR_TUPLE:
    case FREYA_EXPR_COLLECTION_LITERAL:
    case FREYA_EXPR_ENUM_VARIANT:
        for (i = 0; i < expr->args.count; i++) {
            own_expr(own,
                     *(FreyaExpr **)freya_vec_get(&expr->args, i),
                     CTX_CONSUME);
        }
        for (i = 0; i < expr->fields.count; i++) {
            FreyaFieldInit *field =
                (FreyaFieldInit *)freya_vec_get(&expr->fields, i);
            own_expr(own, field->value, CTX_CONSUME);
        }
        if (ctx == CTX_DISCARD &&
            own_expr_contains_owned(own, expr)) {
            freya_checker_diag(
                own->checker, expr->span,
                FREYA_DIAG_CONCURRENCY_OWNERSHIP,
                "a value holding a task or task group is "
                "discarded; store it or consume the task");
        }
        break;
    case FREYA_EXPR_OTHERWISE:
        own_expr(own, expr->left, CTX_CONSUME);
        own_expr(own, expr->right, ctx);
        break;
    case FREYA_EXPR_INTERPOLATE:
        for (i = 0; i < expr->args.count; i++) {
            own_expr(own,
                     *(FreyaExpr **)freya_vec_get(&expr->args, i),
                     CTX_BORROW);
        }
        break;
    case FREYA_EXPR_DYNAMIC_COERCE:
    case FREYA_EXPR_UNSAFE:
    case FREYA_EXPR_CONVERT:
        own_expr(own, expr->left, ctx);
        return;
    default:
        break;
    }
    if (kind != 0 && ctx == CTX_DISCARD) {
        char message[192];
        snprintf(message, sizeof message,
                 "a %s value is discarded; consume it exactly "
                 "once",
                 own_kind_name(kind));
        freya_checker_diag(own->checker, expr->span,
                           FREYA_DIAG_CONCURRENCY_OWNERSHIP, "%s",
                           message);
    } else if (kind != 0 && ctx == CTX_BORROW &&
               expr->kind != FREYA_EXPR_FIELD &&
               expr->kind != FREYA_EXPR_INDEX) {
        char message[224];
        snprintf(message, sizeof message,
                 "a temporary %s value is borrowed and then "
                 "dropped; bind it and consume it",
                 own_kind_name(kind));
        freya_checker_diag(own->checker, expr->span,
                           FREYA_DIAG_CONCURRENCY_OWNERSHIP, "%s",
                           message);
    }
}

static int own_block(Own *own, const FreyaVec *body) {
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
            own_report_unconsumed(own, &own->items[i],
                                  "at scope exit");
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
        if (entry->states[i] == ST_LIVE &&
            (own->items[i].state == ST_LOOP_CONSUMED ||
             own->items[i].state == ST_MAYBE) &&
            !own->items[i].reported) {
            char message[256];
            own->items[i].reported = 1;
            snprintf(message, sizeof message,
                     "%s '%s' is consumed inside a loop, "
                     "which may run zero or many times; "
                     "consume it outside the loop",
                     own_kind_name(own->items[i].kind),
                     own->items[i].name);
            freya_checker_diag(own->checker, span,
                               FREYA_DIAG_CONCURRENCY_OWNERSHIP,
                               "%s", message);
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
    /* Zero iterations keep the entry state; an iteration
       that consumed an outer binding was already diagnosed,
       and the merge keeps the result indefinite. */
    {
        OwnSnapshot falls[2];
        falls[0] = entry;
        falls[1] = own_snapshot(own);
        own_merge(own, falls, 2, entry.count);
    }
    return EXIT_FALL | (exits & EXIT_RETURN);
}

static int own_stmt(Own *own, FreyaStmt *stmt) {
    size_t i;
    switch (stmt->kind) {
    case FREYA_STMT_VARIABLE: {
        if (stmt->bindings.count > 0) {
            own_expr(own, stmt->expr, CTX_CONSUME);
            for (i = 0; i < stmt->bindings.count; i++) {
                FreyaBinding *binding = (FreyaBinding *)
                    freya_vec_get(&stmt->bindings, i);
                int kind = own_kind_of(own, binding->type);
                if (binding->name == NULL) {
                    if (kind != 0) {
                        char message[192];
                        snprintf(
                            message, sizeof message,
                            "a %s value is discarded by a "
                            "destructuring binding; bind it "
                            "and consume it",
                            own_kind_name(kind));
                        freya_checker_diag(
                            own->checker, binding->span,
                            FREYA_DIAG_CONCURRENCY_OWNERSHIP,
                            "%s", message);
                    }
                } else if (!binding->is_reference) {
                    own_push(own, binding->name, binding->span,
                             kind);
                }
            }
            return EXIT_FALL;
        }
        if (stmt->is_reference) {
            int place = stmt->expr != NULL &&
                        (stmt->expr->kind == FREYA_EXPR_NAME ||
                         stmt->expr->kind == FREYA_EXPR_FIELD ||
                         stmt->expr->kind == FREYA_EXPR_INDEX);
            own_expr(own, stmt->expr,
                     place ? CTX_BORROW : CTX_CONSUME);
            if (!place) {
                /* A reference to a temporary owns it: nobody
                   else can consume the value. */
                own_push(own, stmt->name, stmt->name_span,
                         own_kind_of(own, stmt->declared));
            }
            return EXIT_FALL;
        }
        own_expr(own, stmt->expr, CTX_CONSUME);
        own_push(own, stmt->name, stmt->name_span,
                 own_kind_of(own, stmt->declared));
        return EXIT_FALL;
    }
    case FREYA_STMT_ASSIGN: {
        OwnBinding *binding = NULL;
        if (stmt->target != NULL &&
            stmt->target->kind == FREYA_EXPR_NAME) {
            binding = own_lookup(own, stmt->target->text);
        }
        if (stmt->is_compound) {
            own_expr(own, stmt->target, CTX_BORROW);
            own_expr(own, stmt->expr, CTX_CONSUME);
            return EXIT_FALL;
        }
        if (binding != NULL) {
            int kind;
            own_expr(own, stmt->expr, CTX_CONSUME);
            if (binding->state != ST_CONSUMED &&
                binding->state != ST_LOOP_CONSUMED &&
                !binding->reported) {
                char message[256];
                snprintf(message, sizeof message,
                         "%s '%s' is overwritten before it is "
                         "consumed",
                         own_kind_name(binding->kind),
                         binding->name);
                freya_checker_diag(
                    own->checker, stmt->span,
                    FREYA_DIAG_CONCURRENCY_OWNERSHIP, "%s",
                    message);
            }
            kind = stmt->expr == NULL
                       ? 0
                       : own_kind_of(own, stmt->expr->type);
            if (kind != 0) {
                binding->kind = kind;
                binding->state = ST_LIVE;
                binding->reported = 0;
                binding->span = stmt->name_span.line != 0
                                    ? stmt->name_span
                                    : stmt->span;
            } else {
                binding->state = ST_CONSUMED;
            }
            return EXIT_FALL;
        }
        if (stmt->target != NULL &&
            (stmt->target->kind == FREYA_EXPR_FIELD ||
             stmt->target->kind == FREYA_EXPR_INDEX)) {
            /* Storing into a field or container transfers. */
            own_expr(own, stmt->target->left, CTX_BORROW);
            if (stmt->target->kind == FREYA_EXPR_INDEX) {
                own_expr(own, stmt->target->right, CTX_CONSUME);
            }
        } else {
            own_expr(own, stmt->target, CTX_BORROW);
        }
        own_expr(own, stmt->expr, CTX_CONSUME);
        return EXIT_FALL;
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
            for (i = 0; i < own->count; i++) {
                own_report_unconsumed(own, &own->items[i],
                                      "before this exit");
            }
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
            /* Conditions thread: the first condition always
               runs, each later condition runs only when every
               earlier one was false, and the no-else path has
               run them all. Consumption in a condition is
               definite on exactly the paths that reach it. */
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
        own_expr(own, stmt->expr, CTX_BORROW);
        own_expr(own, stmt->range_end, CTX_CONSUME);
        entry = own_snapshot(own);
        saved_base = own->loop_base_depth;
        own->loop_depth++;
        own->loop_base_depth = own->depth;
        own->depth++;
        if (!stmt->is_reference) {
            own_push(own, stmt->name, stmt->name_span,
                     own_kind_of(own, stmt->declared));
        }
        exits = own_block(own, &stmt->body);
        if (exits & EXIT_FALL) {
            for (i = entry.count; i < own->count; i++) {
                own_report_unconsumed(
                    own, &own->items[i],
                    "at the end of this loop iteration");
            }
        }
        own->count = entry.count;
        if (exits & EXIT_FALL) {
            own_loop_fallthrough_check(own, &entry, stmt->span);
        }
        own->depth--;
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
    case FREYA_STMT_BREAK:
    case FREYA_STMT_CONTINUE:
        for (i = 0; i < own->count; i++) {
            if (stmt->kind == FREYA_STMT_CONTINUE &&
                own->items[i].depth <= own->loop_base_depth &&
                own->items[i].state == ST_LOOP_CONSUMED &&
                !own->items[i].reported) {
                char message[256];
                own->items[i].reported = 1;
                snprintf(message, sizeof message,
                         "%s '%s' is consumed inside a loop "
                         "before this continue, so the next "
                         "iteration would consume it again",
                         own_kind_name(own->items[i].kind),
                         own->items[i].name);
                freya_checker_diag(
                    own->checker, stmt->span,
                    FREYA_DIAG_CONCURRENCY_OWNERSHIP, "%s",
                    message);
            }
            if (own->items[i].depth > own->loop_base_depth) {
                own_report_unconsumed(
                    own, &own->items[i],
                    stmt->kind == FREYA_STMT_BREAK
                        ? "before this break"
                        : "before this continue");
            }
        }
        return stmt->kind == FREYA_STMT_BREAK ? EXIT_BREAK
                                              : EXIT_CONTINUE;
    case FREYA_STMT_RETURN:
        own_expr(own, stmt->expr, CTX_CONSUME);
        for (i = 0; i < own->count; i++) {
            own_report_unconsumed(own, &own->items[i],
                                  "before this return");
        }
        return EXIT_RETURN;
    case FREYA_STMT_YIELD:
        own_expr(own, stmt->expr, CTX_CONSUME);
        return EXIT_FALL;
    case FREYA_STMT_MATCH:
        return own_match_arms(own, stmt->expr, &stmt->arms,
                              CTX_DISCARD, 0);
    case FREYA_STMT_DEFER:
        own_expr(own, stmt->expr, CTX_DISCARD);
        return EXIT_FALL;
    case FREYA_STMT_USING: {
        size_t mark;
        int exits;
        own_expr(own, stmt->expr, CTX_CONSUME);
        mark = own->count;
        if (!stmt->is_reference) {
            own_push(own, stmt->name, stmt->name_span,
                     own_kind_of(own, stmt->declared));
        }
        exits = own_block(own, &stmt->body);
        if (exits & EXIT_FALL) {
            for (i = mark; i < own->count; i++) {
                own_report_unconsumed(own, &own->items[i],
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
            own_expr(own, arm->value, CTX_CONSUME);
            own->depth++;
            mark = own->count;
            if (!arm->binding_is_reference) {
                own_push(own, arm->binding, arm->binding_span,
                         own_kind_of(own, arm->binding_type));
            }
            arm_exits = own_block(own, &arm->body);
            if (arm_exits & EXIT_FALL) {
                size_t j;
                for (j = mark; j < own->count; j++) {
                    own_report_unconsumed(
                        own, &own->items[j],
                        "in this select arm");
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

static void own_params(Own *own, const FreyaFunction *function) {
    size_t i;
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        if (param->is_reference || param->is_variadic ||
            strcmp(param->name, "SELF") == 0) {
            continue;
        }
        own_push(own, param->name, param->span,
                 own_kind_of(own, param->type));
    }
}

void freya_checker_check_ownership(FreyaChecker *checker,
                                   const FreyaFunction *function) {
    Own own;
    int exits;
    size_t i;
    memset(&own, 0, sizeof own);
    own.checker = checker;
    own_params(&own, function);
    exits = own_block(&own, &function->body);
    if (exits & EXIT_FALL) {
        for (i = 0; i < own.count; i++) {
            own_report_unconsumed(&own, &own.items[i],
                                  "at scope exit");
        }
    }
    free(own.items);
}

void freya_checker_check_ownership_lambda(
    FreyaChecker *checker, const FreyaExpr *expr) {
    Own own;
    const FreyaFunction *function = expr->lambda;
    int exits;
    size_t i;
    memset(&own, 0, sizeof own);
    own.checker = checker;
    for (i = 0; i < expr->captures.count; i++) {
        FreyaCapture *capture =
            (FreyaCapture *)freya_vec_get(&expr->captures, i);
        if (capture->is_reference ||
            strcmp(capture->name, "SELF") == 0) {
            continue;
        }
        own_push(&own, capture->name, expr->span,
                 own_kind_of(&own, capture->type));
    }
    own_params(&own, function);
    exits = own_block(&own, &function->body);
    if (exits & EXIT_FALL) {
        for (i = 0; i < own.count; i++) {
            own_report_unconsumed(&own, &own.items[i],
                                  "at scope exit");
        }
    }
    free(own.items);
}
