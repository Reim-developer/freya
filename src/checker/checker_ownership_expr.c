#include "checker/ownership_internal.h"

/* Ownership analysis of expressions and method calls:
   consumption, borrowing, storing, and removal through
   places, aliases, containers, and task groups. The
   shared state and entry points live in
   checker_ownership.c; places, patterns, and
   statements live in checker_ownership_stmt.c. */

static int own_method_call(Own *own, FreyaExpr *expr,
                           int ctx);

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

static int own_held_sum(int total, int held) {
    if (total < 0 || held < 0) {
        return -1;
    }
    return total + held;
}

/* The result obligation count for a value produced without
   a tracked source: direct is one, a holder is its fresh
   count or unknown, anything else is zero. */
static int own_result_held(Own *own, const FreyaType *type) {
    if (!own_contains(own, type)) {
        return 0;
    }
    return own_fresh_held(own, type);
}

static void own_discard_check(Own *own, FreyaExpr *expr, int ctx,
                              int held) {
    if (ctx != CTX_DISCARD || held == 0 ||
        !own_contains(own, expr->type)) {
        return;
    }
    if (own_kind_of(own, expr->type) != 0) {
        own_diag(own, expr->span,
                 "a %s value is discarded; consume it exactly "
                 "once",
                 own_kind_name(own_kind_of(own, expr->type)));
    } else {
        own_diag(own, expr->span,
                 "a value holding a task or task group is "
                 "discarded; store it or consume each stored "
                 "task");
    }
}

/* Invalidate element slots under a container place after a
   structural change that shifts or drops elements. */
void own_invalidate_slots(Own *own, int container) {
    size_t i;
    size_t length;
    if (container < 0) {
        return;
    }
    length = strlen(own->items[container].name);
    for (i = 0; i < own->count; i++) {
        OwnBinding *place = &own->items[i];
        if (place->is_place && place->kind != 0 &&
            place->root == own->items[container].root &&
            strncmp(place->name, own->items[container].name,
                    length) == 0 &&
            strncmp(place->name + length, " AT ", 4) == 0) {
            place->kind = 0;
            place->held = 0;
            place->held_unknown = 0;
        }
    }
}

int own_receiver_entry(Own *own, FreyaExpr *receiver) {
    if (receiver == NULL || !own_is_place_expr(receiver)) {
        return -1;
    }
    if (receiver->kind == FREYA_EXPR_INDEX &&
        receiver->right != NULL &&
        receiver->right->kind != FREYA_EXPR_INTEGER &&
        receiver->right->kind != FREYA_EXPR_STRING) {
        return -1;
    }
    return own_resolve_place(own, receiver, -2);
}

void own_store_reject(Own *own, FreyaSpan span, const char *what) {
    own_diag(own, span,
             "a task or task group cannot be stored %s: the "
             "obligation cannot be tracked there; store it in "
             "a local container or field and consume it from "
             "that place",
             what);
}

int own_expr(Own *own, FreyaExpr *expr, int ctx) {
    size_t i;
    int kind;
    int held = 0;
    if (expr == NULL) {
        return 0;
    }
    kind = own_kind_of(own, expr->type);
    switch (expr->kind) {
    case FREYA_EXPR_NAME: {
        int raw = own_lookup_raw(own, expr->text);
        int index = own_resolve(own, raw);
        if (index >= 0 && own->items[index].kind == OWN_ALIAS) {
            own_diag(own, expr->span,
                     "'%s' may name a different task or task "
                     "group on another path; consumption must "
                     "be definite",
                     expr->text);
            return own_result_held(own, expr->type);
        }
        if (index >= 0) {
            if (ctx == CTX_BORROW) {
                own_borrow_check(own, index, expr->span);
                return 0;
            }
            if (ctx == CTX_DISCARD) {
                if (own_entry_live(own, index)) {
                    own_diag(own, expr->span,
                             "%s '%s' is discarded; consume it "
                             "exactly once",
                             own->items[index].kind == OWN_HOLDER
                                 ? "a task stored in"
                                 : own_kind_name(
                                       own->items[index].kind),
                             own->items[index].name);
                    own->items[index].state = ST_CONSUMED;
                    own->items[index].held = 0;
                    own->items[index].held_unknown = 0;
                    own->items[index].reported = 1;
                }
                return 0;
            }
            held = own->items[index].kind == OWN_HOLDER
                       ? (own->items[index].held_unknown
                              ? -1
                              : own->items[index].held)
                       : 1;
            if (own->items[index].borrowed &&
                own_contains(own, expr->type)) {
                own_consume_entry(own, index, expr->span);
                return held;
            }
            own_consume_entry(own, index, expr->span);
            return held;
        }
        if (ctx == CTX_DISCARD && own_contains(own, expr->type)) {
            own_discard_check(own, expr, ctx, 1);
            return 0;
        }
        return ctx == CTX_CONSUME
                   ? own_result_held(own, expr->type)
                   : 0;
    }
    case FREYA_EXPR_FIELD:
    case FREYA_EXPR_INDEX: {
        int index = own_receiver_entry(own, expr);
        int dynamic_index =
            expr->kind == FREYA_EXPR_INDEX &&
            expr->right != NULL &&
            expr->right->kind != FREYA_EXPR_INTEGER &&
            expr->right->kind != FREYA_EXPR_STRING;
        if (expr->kind == FREYA_EXPR_INDEX) {
            own_expr(own, expr->right, CTX_CONSUME);
        }
        if (index >= 0) {
            if (ctx == CTX_BORROW) {
                own_borrow_check(own, index, expr->span);
                return 0;
            }
            if (ctx == CTX_DISCARD) {
                if (own_entry_live(own, index)) {
                    own_diag(own, expr->span,
                             "a task or task group stored in "
                             "'%s' is discarded; consume it "
                             "exactly once",
                             own->items[index].name);
                    own->items[index].reported = 1;
                }
                return 0;
            }
            held = own->items[index].kind == OWN_HOLDER
                       ? (own->items[index].held_unknown
                              ? -1
                              : own->items[index].held)
                       : 1;
            if (own->items[own->items[index].root].borrowed) {
                own_diag(own, expr->span,
                         "a task or task group stored in '%s' "
                         "is borrowed through a reference and "
                         "cannot be consumed here; the owner "
                         "still consumes it exactly once",
                         own->items[index].name);
                return held;
            }
            own_consume_entry(own, index, expr->span);
            return held;
        }
        /* Dynamic index or an untracked root. */
        if (expr->left != NULL &&
            own_contains(own, expr->left->type)) {
            int container = own_receiver_entry(own, expr->left);
            if (container >= 0 && dynamic_index) {
                if (ctx == CTX_CONSUME &&
                    own_contains(own, expr->type)) {
                    own_diag(own, expr->span,
                             "a task or task group cannot be "
                             "consumed through a dynamic index "
                             "into '%s': the element cannot be "
                             "tracked; iterate the container or "
                             "read a literal element",
                             own->items[container].name);
                    return own_result_held(own, expr->type);
                }
                if (ctx == CTX_BORROW &&
                    own_kind_of(own, expr->type) != 0 &&
                    own->items[container].held == 0 &&
                    !own->items[container].held_unknown) {
                    own_diag(own, expr->span,
                             "a task or task group stored in "
                             "'%s' is used after it was "
                             "consumed",
                             own->items[container].name);
                }
                return 0;
            }
            if (container < 0) {
                int left_held =
                    own_expr(own, expr->left, CTX_CONSUME);
                if (ctx == CTX_CONSUME &&
                    own_contains(own, expr->type)) {
                    if (left_held > 1) {
                        own_diag(own, expr->span,
                                 "the other tasks stored in "
                                 "this value are discarded; "
                                 "bind it and consume each "
                                 "stored task");
                    }
                    return own_result_held(own, expr->type);
                }
                if (ctx == CTX_BORROW &&
                    own_contains(own, expr->type)) {
                    own_diag(own, expr->span,
                             "a temporary task or task group "
                             "is borrowed and then dropped; "
                             "bind it and consume it");
                }
                if (ctx == CTX_DISCARD && left_held != 0) {
                    own_discard_check(own, expr, ctx, left_held);
                }
                return 0;
            }
            own_expr(own, expr->left, CTX_BORROW);
            return ctx == CTX_CONSUME
                       ? own_result_held(own, expr->type)
                       : 0;
        }
        own_expr(own, expr->left, CTX_BORROW);
        return ctx == CTX_CONSUME
                   ? own_result_held(own, expr->type)
                   : 0;
    }
    case FREYA_EXPR_AWAIT:
        own_expr(own, expr->left, CTX_CONSUME);
        held = own_result_held(own, expr->type);
        own_discard_check(own, expr, ctx, held);
        return ctx == CTX_CONSUME ? held : 0;
    case FREYA_EXPR_CALL: {
        if (expr->left != NULL &&
            expr->left->kind != FREYA_EXPR_NAME) {
            own_expr(own, expr->left, CTX_BORROW);
        }
        if (expr->is_reference_result &&
            own_contains(own, expr->type) && ctx == CTX_CONSUME) {
            own_diag(own, expr->span,
                     "a task or task group returned by "
                     "reference cannot be consumed here: the "
                     "owner cannot be tracked; return it by "
                     "value to transfer it");
        }
        if (expr->callee_function == NULL && expr->left != NULL &&
            expr->left->kind == FREYA_EXPR_NAME &&
            expr->left->text != NULL &&
            (strcmp(expr->left->text, "len") == 0 ||
             strcmp(expr->left->text, "print") == 0 ||
             strcmp(expr->left->text, "assert") == 0 ||
             strcmp(expr->left->text, "assert_eq") == 0 ||
             strcmp(expr->left->text, "assert_ne") == 0 ||
             strcmp(expr->left->text, "assert_true") == 0 ||
             strcmp(expr->left->text, "assert_false") == 0)) {
            for (i = 0; i < expr->args.count; i++) {
                own_expr(own,
                         *(FreyaExpr **)freya_vec_get(
                             &expr->args, i),
                         CTX_BORROW);
            }
        } else {
            own_args(own, expr, expr->callee_function, 0);
        }
        held = own_result_held(own, expr->type);
        own_discard_check(own, expr, ctx, held);
        return ctx == CTX_CONSUME ? held : 0;
    }
    case FREYA_EXPR_METHOD_CALL:
        held = own_method_call(own, expr, ctx);
        return held;
    case FREYA_EXPR_SLICE:
        own_expr(own, expr->left, CTX_BORROW);
        own_expr(own, expr->right, CTX_CONSUME);
        for (i = 0; i < expr->args.count; i++) {
            own_expr(own,
                     *(FreyaExpr **)freya_vec_get(&expr->args, i),
                     CTX_CONSUME);
        }
        if (own_contains(own, expr->type)) {
            own_diag(own, expr->span,
                     "a slice holding a task or task group "
                     "copies the stored tasks and cannot be "
                     "tracked; iterate the container instead");
        }
        return 0;
    case FREYA_EXPR_RANGE:
        own_expr(own, expr->left, CTX_CONSUME);
        own_expr(own, expr->right, CTX_CONSUME);
        return 0;
    case FREYA_EXPR_UNARY:
        own_expr(own, expr->left, CTX_BORROW);
        return 0;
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
        return 0;
    case FREYA_EXPR_CONDITIONAL: {
        OwnSnapshot entry;
        OwnSnapshot falls[2];
        int helds[2] = {0, 0};
        own_expr(own, expr->left, CTX_DISCARD);
        entry = own_snapshot(own);
        if (expr->args.count > 0) {
            helds[0] = own_expr(
                own, *(FreyaExpr **)freya_vec_get(&expr->args, 0),
                ctx);
        }
        falls[0] = own_snapshot(own);
        own_restore(own, &entry);
        if (expr->args.count > 1) {
            helds[1] = own_expr(
                own, *(FreyaExpr **)freya_vec_get(&expr->args, 1),
                ctx);
        }
        falls[1] = own_snapshot(own);
        own_merge(own, falls, 2, entry.count);
        if (ctx != CTX_CONSUME) {
            return 0;
        }
        return helds[0] == helds[1] ? helds[0] : -1;
    }
    case FREYA_EXPR_MATCH: {
        int match_held = 0;
        own_match_arms(own, expr->left, &expr->arms, ctx, 1,
                       &match_held);
        return ctx == CTX_CONSUME ? match_held : 0;
    }
    case FREYA_EXPR_LAMBDA:
        for (i = 0; i < expr->captures.count; i++) {
            FreyaCapture *capture =
                (FreyaCapture *)freya_vec_get(&expr->captures, i);
            int index = own_lookup(own, capture->name);
            if (index >= 0) {
                if (capture->is_reference) {
                    own_borrow_check(own, index, expr->span);
                } else if (own->items[index].borrowed) {
                    own_diag(own, expr->span,
                             "a task or task group borrowed "
                             "through a reference cannot be "
                             "captured by value; the owner "
                             "still consumes it exactly once");
                } else {
                    own_consume_entry(own, index, expr->span);
                }
            }
        }
        return 0;
    case FREYA_EXPR_CONSTRUCTION:
    case FREYA_EXPR_ARRAY_LITERAL:
    case FREYA_EXPR_TUPLE:
    case FREYA_EXPR_COLLECTION_LITERAL:
    case FREYA_EXPR_ENUM_VARIANT: {
        int total = 0;
        if (expr->kind == FREYA_EXPR_COLLECTION_LITERAL &&
            expr->type != NULL &&
            expr->type->kind == FREYA_TYPE_MAP) {
            size_t a;
            size_t b;
            for (a = 0; a + 1 < expr->args.count; a += 2) {
                FreyaExpr *key_a =
                    *(FreyaExpr **)freya_vec_get(&expr->args, a);
                FreyaExpr *value_a = *(FreyaExpr **)freya_vec_get(
                    &expr->args, a + 1);
                for (b = a + 2; b + 1 < expr->args.count;
                     b += 2) {
                    FreyaExpr *key_b = *(FreyaExpr **)freya_vec_get(
                        &expr->args, b);
                    int same = 0;
                    if (key_a->kind == FREYA_EXPR_STRING &&
                        key_b->kind == FREYA_EXPR_STRING &&
                        key_a->text != NULL &&
                        key_b->text != NULL &&
                        strcmp(key_a->text, key_b->text) == 0) {
                        same = 1;
                    }
                    if (key_a->kind == FREYA_EXPR_INTEGER &&
                        key_b->kind == FREYA_EXPR_INTEGER &&
                        key_a->integer_value ==
                            key_b->integer_value) {
                        same = 1;
                    }
                    if (same && own_contains(own, value_a->type)) {
                        own_diag(own, value_a->span,
                                 "a task or task group stored "
                                 "under a duplicate map key is "
                                 "overwritten before it is "
                                 "consumed");
                    }
                }
            }
        }
        for (i = 0; i < expr->args.count; i++) {
            FreyaExpr *arg =
                *(FreyaExpr **)freya_vec_get(&expr->args, i);
            int arg_held = own_expr(own, arg, CTX_CONSUME);
            if (expr->kind == FREYA_EXPR_COLLECTION_LITERAL &&
                expr->type != NULL &&
                expr->type->kind == FREYA_TYPE_MAP &&
                i % 2 == 0) {
                continue;
            }
            total = own_held_sum(total, arg_held);
        }
        for (i = 0; i < expr->fields.count; i++) {
            FreyaFieldInit *field =
                (FreyaFieldInit *)freya_vec_get(&expr->fields, i);
            total = own_held_sum(
                total, own_expr(own, field->value, CTX_CONSUME));
        }
        if (expr->kind == FREYA_EXPR_CONSTRUCTION &&
            expr->type != NULL &&
            expr->type->kind == FREYA_TYPE_STRUCT &&
            expr->type->struct_name != NULL) {
            /* Omitted fields take their initializer: an
               owned field supplied by an initializer is an
               obligation of the constructed value. */
            const FreyaStructDecl *decl =
                freya_checker_find_struct(own->checker,
                                          expr->type->struct_name);
            if (decl != NULL) {
                size_t f;
                for (f = 0; f < decl->fields.count; f++) {
                    FreyaStructField *field =
                        (FreyaStructField *)freya_vec_get(
                            &decl->fields, f);
                    int supplied = 0;
                    if (field->initializer == NULL ||
                        !own_type_contains(own, field->type,
                                           expr->type,
                                           expr->type, NULL, 0)) {
                        continue;
                    }
                    for (i = 0; i < expr->fields.count; i++) {
                        FreyaFieldInit *init = (FreyaFieldInit *)
                            freya_vec_get(&expr->fields, i);
                        if (init->name != NULL &&
                            strcmp(init->name, field->name) ==
                                0) {
                            supplied = 1;
                        }
                    }
                    if (!supplied) {
                        total = own_held_sum(total, 1);
                    }
                }
            }
        }
        if (ctx == CTX_DISCARD) {
            own_discard_check(own, expr, ctx, total);
            return 0;
        }
        if (ctx == CTX_BORROW && total != 0) {
            own_diag(own, expr->span,
                     "a temporary value holding a task or "
                     "task group is borrowed and then "
                     "dropped; bind it and consume each "
                     "stored task");
            return 0;
        }
        return total;
    }
    case FREYA_EXPR_OTHERWISE:
        own_expr(own, expr->left, CTX_CONSUME);
        held = own_expr(own, expr->right, ctx);
        if (ctx == CTX_CONSUME &&
            own_contains(own, expr->type) && held == 0) {
            held = own_result_held(own, expr->type);
        }
        return held;
    case FREYA_EXPR_INTERPOLATE:
        for (i = 0; i < expr->args.count; i++) {
            own_expr(own,
                     *(FreyaExpr **)freya_vec_get(&expr->args, i),
                     CTX_BORROW);
        }
        return 0;
    case FREYA_EXPR_DYNAMIC_COERCE:
        held = own_expr(own, expr->left, CTX_CONSUME);
        if (held != 0) {
            own_diag(own, expr->span,
                     "a value holding a task or task group "
                     "cannot convert to a dynamic trait "
                     "object: the obligation cannot be "
                     "tracked through it");
        }
        return 0;
    case FREYA_EXPR_UNSAFE:
        return own_expr(own, expr->left, ctx);
    case FREYA_EXPR_CONVERT: {
        int shared_target = expr->convert_type != NULL &&
                            expr->convert_type->is_shared;
        held = own_expr(own, expr->left, ctx);
        if (shared_target && ctx == CTX_CONSUME &&
            (held != 0)) {
            own_diag(own, expr->span,
                     "a task or task group cannot be stored "
                     "in a SHARED container: aliases would "
                     "share the obligation; keep it in a "
                     "local container and consume it from "
                     "that place");
            return 0;
        }
        if (expr->convert_method != NULL &&
            own_contains(own, expr->type)) {
            return ctx == CTX_CONSUME
                       ? own_result_held(own, expr->type)
                       : 0;
        }
        return held;
    }
    default:
        break;
    }
    if (kind != 0 && ctx == CTX_DISCARD) {
        own_discard_check(own, expr, ctx, 1);
    } else if (kind != 0 && ctx == CTX_BORROW) {
        own_diag(own, expr->span,
                 "a temporary %s value is borrowed and then "
                 "dropped; bind it and consume it",
                 own_kind_name(kind));
    }
    return ctx == CTX_CONSUME ? own_result_held(own, expr->type)
                              : 0;
}

static void own_store_delta(Own *own, int entry, int delta,
                            int unknown) {
    int root;
    if (entry < 0) {
        return;
    }
    root = own->items[entry].root;
    own_adjust_held(own, entry, delta, unknown);
    if (root >= 0 && root != entry) {
        own_adjust_held(own, root, delta, unknown);
    }
}

int own_can_store(Own *own, int entry, const FreyaType *receiver_type,
                  FreyaSpan span, int arg_held) {
    if (arg_held == 0) {
        return 1;
    }
    if (own->in_defer) {
        own_diag(own, span,
                 "a task or task group cannot be stored "
                 "inside DEFER: the place would hold it "
                 "after scope exit; await, detach, or join "
                 "it there");
        return 0;
    }
    if (receiver_type != NULL && receiver_type->is_shared) {
        own_store_reject(own, span, "in a SHARED container");
        return 0;
    }
    if (entry < 0) {
        own_store_reject(own, span,
                         "in a temporary or untracked container");
        return 0;
    }
    if (own->items[entry].borrowed ||
        own->items[own->items[entry].root].borrowed) {
        own_store_reject(own, span,
                         "through a reference parameter or "
                         "capture");
        return 0;
    }
    return 1;
}

static int own_can_remove(Own *own, int entry,
                          const FreyaType *receiver_type,
                          FreyaSpan span, const char *what) {
    if (!own_contains(own, receiver_type)) {
        return 1;
    }
    if (receiver_type != NULL && receiver_type->is_shared) {
        own_diag(own, span,
                 "a task or task group cannot be %s through "
                 "a SHARED container: aliases share the "
                 "obligation",
                 what);
        return 0;
    }
    if (entry >= 0 &&
        (own->items[entry].borrowed ||
         own->items[own->items[entry].root].borrowed)) {
        own_diag(own, span,
                 "a task or task group cannot be %s through "
                 "a reference parameter or capture: the "
                 "owner still consumes it exactly once",
                 what);
        return 0;
    }
    return 1;
}

/* Whether a place path steps through a dynamic index or
   map key, so the exact element cannot be tracked. */
static int own_place_dynamic_index(FreyaExpr *expr) {
    while (expr != NULL &&
           (expr->kind == FREYA_EXPR_FIELD ||
            expr->kind == FREYA_EXPR_INDEX)) {
        if (expr->kind == FREYA_EXPR_INDEX &&
            (expr->right == NULL ||
             (expr->right->kind != FREYA_EXPR_INTEGER &&
              expr->right->kind != FREYA_EXPR_STRING))) {
            return 1;
        }
        expr = expr->left;
    }
    return 0;
}

static int own_method_call(Own *own, FreyaExpr *expr, int ctx) {
    FreyaExpr *receiver = expr->left;
    int receiver_kind =
        receiver == NULL ? 0 : own_kind_of(own, receiver->type);
    int entry = own_receiver_entry(own, receiver);
    int receiver_contains =
        receiver != NULL && own_contains(own, receiver->type);
    int held = 0;
    size_t i;

    /* Task and future borrowing queries. */
    if (expr->core_method == FREYA_CORE_TASK_CANCEL ||
        expr->core_method == FREYA_CORE_TASK_IS_DONE ||
        expr->core_method == FREYA_CORE_FUTURE_IS_DONE) {
        own_expr(own, receiver, CTX_BORROW);
        own_args(own, expr, expr->callee_function, 1);
        return 0;
    }

    /* Task group spawn and join, through any place or alias. */
    if (receiver_kind == OWN_GROUP && expr->text != NULL &&
        strcmp(expr->text, "spawn") == 0) {
        if (own->in_defer) {
            own_diag(own, expr->span,
                     "cannot spawn into task group '%s' "
                     "inside DEFER: the group may already be "
                     "joined or detached at scope exit",
                     entry >= 0 ? own->items[entry].name
                                : "group");
        } else if (entry >= 0) {
            int state = own->items[entry].state;
            if (state == ST_CONSUMED ||
                state == ST_LOOP_CONSUMED || state == ST_MAYBE) {
                own_diag(own, expr->span,
                         "cannot spawn into task group '%s' "
                         "after it was joined, detached, or "
                         "transferred",
                         own->items[entry].name);
            }
        } else if (own_place_dynamic_index(receiver)) {
            own_diag(own, expr->span,
                     "cannot spawn into a task group through "
                     "a dynamic index: the group cannot be "
                     "tracked; spawn through a literal "
                     "element or a field");
            own_expr(own, receiver->left, CTX_BORROW);
            if (receiver->kind == FREYA_EXPR_INDEX) {
                own_expr(own, receiver->right, CTX_CONSUME);
            }
        } else {
            own_expr(own, receiver, CTX_BORROW);
        }
        own_args(own, expr, expr->callee_function, 1);
        held = 1;
        own_discard_check(own, expr, ctx, held);
        return ctx == CTX_CONSUME ? held : 0;
    }
    if (receiver_kind == OWN_GROUP && expr->text != NULL &&
        strcmp(expr->text, "join") == 0) {
        if (entry >= 0) {
            if (own->items[own->items[entry].root].borrowed &&
                !own->items[entry].borrowed) {
                own_diag(own, expr->span,
                         "task group '%s' is borrowed through "
                         "a reference and cannot be joined "
                         "here; the owner still consumes it "
                         "exactly once",
                         own->items[entry].name);
            } else {
                own_consume_entry(own, entry, expr->span);
            }
        } else if (own_place_dynamic_index(receiver)) {
            own_diag(own, expr->span,
                     "cannot join a task group through a "
                     "dynamic index: the group cannot be "
                     "tracked; join a literal element or a "
                     "field, or iterate the container");
            own_expr(own, receiver->left, CTX_BORROW);
            if (receiver->kind == FREYA_EXPR_INDEX) {
                own_expr(own, receiver->right, CTX_CONSUME);
            }
        } else {
            own_expr(own, receiver, CTX_CONSUME);
        }
        own_args(own, expr, expr->callee_function, 1);
        return 0;
    }

    /* Channels deep-copy: a task cannot cross one. */
    if (expr->core_method == FREYA_CORE_CHANNEL_SEND) {
        own_expr(own, receiver, CTX_BORROW);
        for (i = 0; i < expr->args.count; i++) {
            FreyaExpr *arg =
                *(FreyaExpr **)freya_vec_get(&expr->args, i);
            if (own_contains(own, arg->type)) {
                own_diag(own, arg->span,
                         "a task or task group cannot cross "
                         "a channel: it names suspended "
                         "execution in one heap");
            }
            own_expr(own, arg, CTX_CONSUME);
        }
        return 0;
    }
    if (expr->core_method == FREYA_CORE_CHANNEL_RECV ||
        expr->core_method == FREYA_CORE_CHANNEL_TRY_RECV ||
        expr->core_method == FREYA_CORE_CHANNEL_CLOSE ||
        expr->core_method == FREYA_CORE_CHANNEL_IS_CLOSED) {
        own_expr(own, receiver, CTX_BORROW);
        own_args(own, expr, expr->callee_function, 1);
        if (own_contains(own, expr->type)) {
            own_diag(own, expr->span,
                     "a task or task group cannot cross a "
                     "channel: it names suspended execution "
                     "in one heap");
        }
        return 0;
    }

    /* Maybe and Result combinators consume the wrapper. */
    if (expr->core_method == FREYA_CORE_OPTION_VALUE_OR ||
        expr->core_method == FREYA_CORE_RESULT_VALUE_OR ||
        expr->core_method == FREYA_CORE_OPTION_MAP ||
        expr->core_method == FREYA_CORE_OPTION_AND_THEN ||
        expr->core_method == FREYA_CORE_RESULT_MAP ||
        expr->core_method == FREYA_CORE_RESULT_AND_THEN) {
        own_expr(own, receiver, CTX_CONSUME);
        own_args(own, expr, expr->callee_function, 1);
        held = own_result_held(own, expr->type);
        own_discard_check(own, expr, ctx, held);
        return ctx == CTX_CONSUME ? held : 0;
    }
    if (expr->core_method == FREYA_CORE_OPTION_IS_SOME ||
        expr->core_method == FREYA_CORE_OPTION_IS_NONE ||
        expr->core_method == FREYA_CORE_RESULT_IS_SUCCESS ||
        expr->core_method == FREYA_CORE_RESULT_IS_FAILURE) {
        own_expr(own, receiver, CTX_BORROW);
        own_args(own, expr, expr->callee_function, 1);
        return 0;
    }

    /* Container core methods. */
    switch (expr->core_method) {
    case FREYA_CORE_ARRAY_PUSH:
    case FREYA_CORE_ARRAY_INSERT: {
        FreyaExpr *value = NULL;
        int arg_held = 0;
        for (i = 0; i < expr->args.count; i++) {
            FreyaExpr *arg =
                *(FreyaExpr **)freya_vec_get(&expr->args, i);
            int is_value =
                expr->core_method == FREYA_CORE_ARRAY_PUSH
                    ? i == 0
                    : i == 1;
            int this_held = own_expr(own, arg, CTX_CONSUME);
            if (is_value) {
                value = arg;
                arg_held = this_held;
            }
        }
        if (own_can_store(own, entry,
                          receiver == NULL ? NULL
                                           : receiver->type,
                          expr->span, arg_held) &&
            entry >= 0 && arg_held != 0) {
            if (expr->core_method == FREYA_CORE_ARRAY_PUSH &&
                own->items[entry].length >= 0 &&
                value != NULL) {
                char suffix[64];
                const char *key;
                snprintf(suffix, sizeof suffix, " AT %d",
                         own->items[entry].length);
                key = own_place_key(own, own->items[entry].name,
                                    suffix);
                own_place(own, own->items[entry].root, entry,
                          key, value->span, value->type,
                          arg_held);
                own_store_delta(own, entry,
                                arg_held < 0 ? 0 : arg_held,
                                arg_held < 0);
            } else {
                if (expr->core_method ==
                    FREYA_CORE_ARRAY_INSERT) {
                    own_invalidate_slots(own, entry);
                }
                own_store_delta(own, entry,
                                arg_held < 0 ? 0 : arg_held,
                                arg_held < 0);
            }
        }
        if (entry >= 0 && own->items[entry].length >= 0) {
            own->items[entry].length++;
        }
        return 0;
    }
    case FREYA_CORE_ARRAY_POP:
    case FREYA_CORE_ARRAY_REMOVE: {
        int can = own_can_remove(
            own, entry, receiver == NULL ? NULL : receiver->type,
            expr->span, "removed");
        for (i = 0; i < expr->args.count; i++) {
            own_expr(own,
                     *(FreyaExpr **)freya_vec_get(&expr->args, i),
                     CTX_CONSUME);
        }
        if (entry >= 0) {
            if (own->items[entry].held > 0 ||
                own->items[entry].held_unknown) {
                held = 1;
                if (can) {
                    own_store_delta(own, entry, -1, 0);
                }
            }
            if (own->items[entry].length > 0) {
                own->items[entry].length--;
            }
            own_invalidate_slots(own, entry);
        } else if (receiver_contains) {
            held = 1;
        }
        own_discard_check(own, expr, ctx, held);
        return ctx == CTX_CONSUME ? held : 0;
    }
    case FREYA_CORE_MAP_INSERT: {
        FreyaExpr *key_expr = expr->args.count > 0
                                  ? *(FreyaExpr **)freya_vec_get(
                                        &expr->args, 0)
                                  : NULL;
        FreyaExpr *value = expr->args.count > 1
                               ? *(FreyaExpr **)freya_vec_get(
                                     &expr->args, 1)
                               : NULL;
        int arg_held = 0;
        int literal_key =
            key_expr != NULL &&
            (key_expr->kind == FREYA_EXPR_STRING ||
             key_expr->kind == FREYA_EXPR_INTEGER);
        if (key_expr != NULL) {
            own_expr(own, key_expr, CTX_CONSUME);
        }
        if (value != NULL) {
            arg_held = own_expr(own, value, CTX_CONSUME);
        }
        if (arg_held != 0 && !literal_key) {
            own_store_reject(own, expr->span,
                             "under a dynamic map key");
        } else if (own_can_store(
                       own, entry,
                       receiver == NULL ? NULL : receiver->type,
                       expr->span, arg_held) &&
                   entry >= 0 && arg_held != 0 && value != NULL) {
            char suffix[192];
            const char *key;
            int slot;
            if (key_expr->kind == FREYA_EXPR_STRING) {
                snprintf(suffix, sizeof suffix, " AT \"%s\"",
                         key_expr->text == NULL
                             ? ""
                             : key_expr->text);
            } else {
                snprintf(suffix, sizeof suffix, " AT %lld",
                         (long long)key_expr->integer_value);
            }
            key = own_place_key(own, own->items[entry].name,
                                suffix);
            slot = own_place_existing(
                own, own->items[entry].root, key);
            if (slot >= 0 && own_entry_live(own, slot)) {
                held = own->items[slot].held_unknown
                           ? -1
                           : own->items[slot].held;
                if (own->items[slot].state == ST_DEFERRED) {
                    own_diag(own, expr->span,
                             "a task or task group stored in "
                             "'%s' is overwritten before its "
                             "DEFER cleanup consumes it",
                             own->items[slot].name);
                    held = 0;
                }
                own->items[slot].held =
                    arg_held < 0 ? 0 : arg_held;
                own->items[slot].held_unknown = arg_held < 0;
                own->items[slot].state = ST_LIVE;
                own_store_delta(
                    own, entry,
                    (arg_held < 0 ? 0 : arg_held) -
                        (held < 0 ? 0 : held),
                    arg_held < 0 || held < 0);
            } else {
                int absent_known =
                    own->items[entry].keys_known ||
                    (own->items[entry].held == 0 &&
                     !own->items[entry].held_unknown);
                slot = own_place(own, own->items[entry].root,
                                 entry, key, value->span,
                                 value->type, arg_held);
                (void)slot;
                if (!absent_known) {
                    held = -1;
                }
                own_store_delta(own, entry,
                                arg_held < 0 ? 0 : arg_held,
                                arg_held < 0 || !absent_known);
                if (own->items[entry].length >= 0) {
                    own->items[entry].length++;
                }
            }
        }
        own_discard_check(own, expr, ctx, held);
        return ctx == CTX_CONSUME ? held : 0;
    }
    case FREYA_CORE_MAP_REMOVE: {
        FreyaExpr *key_expr = expr->args.count > 0
                                  ? *(FreyaExpr **)freya_vec_get(
                                        &expr->args, 0)
                                  : NULL;
        int can = own_can_remove(
            own, entry, receiver == NULL ? NULL : receiver->type,
            expr->span, "removed");
        if (key_expr != NULL) {
            own_expr(own, key_expr, CTX_CONSUME);
        }
        if (entry >= 0 && key_expr != NULL &&
            (key_expr->kind == FREYA_EXPR_STRING ||
             key_expr->kind == FREYA_EXPR_INTEGER)) {
            char suffix[192];
            const char *key;
            int slot;
            if (key_expr->kind == FREYA_EXPR_STRING) {
                snprintf(suffix, sizeof suffix, " AT \"%s\"",
                         key_expr->text == NULL
                             ? ""
                             : key_expr->text);
            } else {
                snprintf(suffix, sizeof suffix, " AT %lld",
                         (long long)key_expr->integer_value);
            }
            key = own_place_key(own, own->items[entry].name,
                                suffix);
            slot = own_place_existing(
                own, own->items[entry].root, key);
            if (slot >= 0 && own_entry_live(own, slot)) {
                held = own->items[slot].held_unknown
                           ? -1
                           : own->items[slot].held;
                if (can) {
                    own->items[slot].held = 0;
                    own->items[slot].held_unknown = 0;
                    own->items[slot].state = ST_CONSUMED;
                    own_store_delta(own, entry,
                                    held < 0 ? 0 : -held, 0);
                }
            } else if (!own->items[entry].keys_known &&
                       (own->items[entry].held > 0 ||
                        own->items[entry].held_unknown)) {
                held = -1;
                if (can) {
                    own_store_delta(own, entry, -1, 0);
                }
            }
            if (own->items[entry].length > 0) {
                own->items[entry].length--;
            }
        } else if (entry >= 0 &&
                   (own->items[entry].held > 0 ||
                    own->items[entry].held_unknown)) {
            held = -1;
            if (can) {
                own_store_delta(own, entry, -1, 0);
            }
            own->items[entry].length = -1;
            own->items[entry].keys_known = 0;
        }
        own_discard_check(own, expr, ctx, held);
        return ctx == CTX_CONSUME ? held : 0;
    }
    case FREYA_CORE_MAP_GET:
    case FREYA_CORE_MAP_GET_OR:
        own_expr(own, receiver, CTX_BORROW);
        own_args(own, expr, expr->callee_function, 1);
        if (own_contains(own, expr->type)) {
            own_diag(own, expr->span,
                     "reading a task or task group with get "
                     "copies it out of the map and cannot be "
                     "tracked; read the element place or "
                     "iterate the map");
        }
        return 0;
    case FREYA_CORE_MAP_VALUES:
    case FREYA_CORE_MAP_ENTRIES:
    case FREYA_CORE_SET_ELEMENTS:
        own_expr(own, receiver, CTX_BORROW);
        own_args(own, expr, expr->callee_function, 1);
        if (receiver_contains) {
            own_diag(own, expr->span,
                     "a snapshot holding a task or task "
                     "group copies the stored tasks and "
                     "cannot be tracked; iterate the "
                     "container instead");
        }
        return 0;
    case FREYA_CORE_SET_ADD: {
        int arg_held = 0;
        for (i = 0; i < expr->args.count; i++) {
            arg_held = own_expr(
                own, *(FreyaExpr **)freya_vec_get(&expr->args, i),
                CTX_CONSUME);
        }
        if (arg_held != 0) {
            own_store_reject(own, expr->span,
                             "in a set with add, where a "
                             "duplicate would discard it");
        }
        return 0;
    }
    case FREYA_CORE_SET_REMOVE:
        own_args(own, expr, expr->callee_function, 1);
        if (entry >= 0 &&
            (own->items[entry].held > 0 ||
             own->items[entry].held_unknown)) {
            own_diag(own, expr->span,
                     "a task or task group stored in '%s' "
                     "is removed without being consumed",
                     own->items[entry].name);
            own_store_delta(own, entry,
                            -own->items[entry].held, 0);
            own->items[entry].held_unknown = 0;
        }
        return 0;
    case FREYA_CORE_COLLECTION_CLEAR:
    case FREYA_CORE_ARRAY_CLEAR:
        own_args(own, expr, expr->callee_function, 1);
        if (entry >= 0 &&
            (own->items[entry].held > 0 ||
             own->items[entry].held_unknown)) {
            if (own_can_remove(
                    own, entry,
                    receiver == NULL ? NULL : receiver->type,
                    expr->span, "cleared")) {
                own_diag(own, expr->span,
                         "a task or task group stored in "
                         "'%s' is removed by clear without "
                         "being consumed",
                         own->items[entry].name);
            }
            own_store_delta(own, entry,
                            -own->items[entry].held, 0);
            own->items[entry].held_unknown = 0;
            own->items[entry].length = 0;
            own_invalidate_slots(own, entry);
            own_root_recheck(own, own->items[entry].root);
        } else if (entry >= 0) {
            own->items[entry].length = 0;
            own_invalidate_slots(own, entry);
        }
        return 0;
    case FREYA_CORE_CONTAINER_CLONE:
    case FREYA_CORE_CONTAINER_SHARE: {
        int receiver_held = 0;
        if (entry >= 0) {
            receiver_held = own->items[entry].held_unknown
                                ? -1
                                : own->items[entry].held;
        } else if (receiver != NULL) {
            receiver_held = own_expr(own, receiver, CTX_CONSUME);
        }
        own_args(own, expr, expr->callee_function, 1);
        if (receiver_contains && receiver_held != 0) {
            own_diag(own, expr->span,
                     "a container holding a task or task "
                     "group cannot be %s: aliases would "
                     "share the obligation; consume each "
                     "stored task from its place",
                     expr->core_method ==
                             FREYA_CORE_CONTAINER_CLONE
                         ? "cloned"
                         : "shared");
        }
        return 0;
    }
    case FREYA_CORE_ARRAY_SORT:
    case FREYA_CORE_ARRAY_REVERSE:
        own_args(own, expr, expr->callee_function, 1);
        if (ctx == CTX_CONSUME && entry >= 0) {
            held = own->items[entry].held_unknown
                       ? -1
                       : own->items[entry].held;
            own_store_delta(own, entry,
                            -own->items[entry].held, 0);
            own->items[entry].held_unknown = 0;
            own_invalidate_slots(own, entry);
            return held;
        }
        if (ctx == CTX_CONSUME && receiver != NULL) {
            return own_expr(own, receiver, CTX_CONSUME);
        }
        return 0;
    case FREYA_CORE_ARRAY_CONTAINS:
    case FREYA_CORE_MAP_CONTAINS:
    case FREYA_CORE_SET_CONTAINS:
        own_expr(own, receiver, CTX_BORROW);
        for (i = 0; i < expr->args.count; i++) {
            own_expr(own,
                     *(FreyaExpr **)freya_vec_get(&expr->args, i),
                     CTX_BORROW);
        }
        return 0;
    case FREYA_CORE_MAP_KEYS:
    case FREYA_CORE_COLLECTION_IS_EMPTY:
    case FREYA_CORE_ARRAY_JOIN:
        own_expr(own, receiver, CTX_BORROW);
        own_args(own, expr, expr->callee_function, 1);
        return 0;
    default:
        break;
    }

    /* Iterator adapters snapshot-copy their source. */
    if (expr->text != NULL && receiver_contains &&
        (strcmp(expr->text, "map") == 0 ||
         strcmp(expr->text, "filter") == 0 ||
         strcmp(expr->text, "take") == 0 ||
         strcmp(expr->text, "skip") == 0 ||
         strcmp(expr->text, "enumerate") == 0 ||
         strcmp(expr->text, "zip") == 0 ||
         strcmp(expr->text, "any") == 0 ||
         strcmp(expr->text, "all") == 0 ||
         strcmp(expr->text, "find") == 0 ||
         strcmp(expr->text, "fold") == 0 ||
         strcmp(expr->text, "reduce") == 0 ||
         strcmp(expr->text, "count") == 0 ||
         strcmp(expr->text, "sum") == 0)) {
        own_expr(own, receiver, CTX_BORROW);
        own_args(own, expr, expr->callee_function, 1);
        own_diag(own, expr->span,
                 "an iterator adapter over a container "
                 "holding a task or task group copies the "
                 "stored tasks and cannot be tracked; "
                 "iterate the container with FOR instead");
        return 0;
    }
    if (expr->text != NULL &&
        strcmp(expr->text, "for_each") == 0 &&
        receiver_contains) {
        /* The closure parameter is consumed exactly once
           per element inside the closure, which the lambda
           pass enforces; the container is drained. */
        own_args(own, expr, expr->callee_function, 1);
        if (entry >= 0) {
            own_store_delta(own, entry,
                            -own->items[entry].held, 0);
            own->items[entry].held_unknown = 0;
            own_invalidate_slots(own, entry);
            own_root_recheck(own, own->items[entry].root);
        } else {
            own_expr(own, receiver, CTX_CONSUME);
        }
        return 0;
    }
    if (expr->text != NULL &&
        strcmp(expr->text, "collect") == 0) {
        own_expr(own, receiver, CTX_BORROW);
        own_args(own, expr, expr->callee_function, 1);
        held = own_result_held(own, expr->type);
        own_discard_check(own, expr, ctx, held);
        return ctx == CTX_CONSUME ? held : 0;
    }

    /* Ordinary method: a holder receiver borrows (consuming
       or storing through SELF inside the method is rejected
       there), a direct task or group receiver follows its
       SELF mode. */
    if (entry >= 0 && own->items[entry].kind == OWN_HOLDER) {
        own_borrow_check(own, entry, expr->span);
    } else if (entry >= 0 &&
               expr->callee_function != NULL &&
               expr->callee_function->params.count > 0 &&
               ((FreyaParam *)freya_vec_get(
                    &expr->callee_function->params, 0))
                   ->is_reference) {
        own_borrow_check(own, entry, expr->span);
    } else if (entry >= 0 && receiver_contains) {
        own_consume_entry(own, entry, expr->span);
    } else if (receiver != NULL &&
               receiver->kind != FREYA_EXPR_NAME) {
        own_expr(own, receiver,
                 receiver_contains ? CTX_CONSUME : CTX_BORROW);
    }
    if (expr->is_reference_result &&
        own_contains(own, expr->type) && ctx == CTX_CONSUME) {
        own_diag(own, expr->span,
                 "a task or task group returned by "
                 "reference cannot be consumed here: the "
                 "owner cannot be tracked; return it by "
                 "value to transfer it");
    }
    own_args(own, expr, expr->callee_function, 1);
    held = own_result_held(own, expr->type);
    own_discard_check(own, expr, ctx, held);
    return ctx == CTX_CONSUME ? held : 0;
}
