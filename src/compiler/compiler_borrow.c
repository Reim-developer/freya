#include "compiler/internal.h"

#include <string.h>

/* Borrowed pattern binding and immutable value alias
   local scan, registered from the move
   analysis walk in compiler_move.c, which owns the binding
   state at the match.
 *
 * A wider IMMUTABLE VALUE pattern binding normally copies
 * its place out of the borrowed scrutinee: a prebuilt
 * Some(Wide) with an array field paid the structure field
 * array and the array object on every trip even when the
 * arm only read p.a. When this scan proves the arm stable,
 * the binding instead aliases the scrutinee place itself
 * and each field read walks that place with LOAD_PATH, so
 * no copy is allocated or released. The same stability
 * proof lets a guarded arm borrow the scrutinee place
 * instead of snapshotting it into a hidden local: the
 * guard reads the binding fields in place, and a failing
 * guard leaves the scrutinee untouched for the next arm.
 *
 * Stability is syntactic and conservative. The guard and
 * the arm value or body contain no call, method call,
 * await, interpolation, collection literal, trait
 * dispatch, identity test, or reference-context use, so
 * no user code runs that could mutate the scrutinee place
 * through an alias the scan cannot see. Assignments only
 * rebind plain value locals other than the scrutinee root
 * and the aliased binding; a field or index store, a store
 * through a reference binding, a declaration shadowing
 * the root or the binding, a closure capturing either, a
 * nested reference pattern binding, and a whole read of
 * the root or of the aliased binding each keep the copy
 * and the snapshot exactly as before. The aliased binding
 * is immutable, so the checker already rejects rebinding
 * it or storing into its fields, and it is not captured,
 * so no closure can observe the place after the arm. */

#define FREYA_MAX_BORROW_BINDINGS 64

typedef struct {
    const char *name;
    const FreyaIrPattern *pattern;
    int is_mutable;
    int is_reference;
    int alias_candidate;
} BorrowBinding;

typedef struct {
    MoveAnalyzer *analyzer;
    const char *root_name;
    BorrowBinding bindings[FREYA_MAX_BORROW_BINDINGS];
    size_t binding_count;
} BorrowScan;

static int borrow_name_is_alias(const BorrowScan *scan,
                                const char *name) {
    size_t i;
    if (name == NULL) {
        return 0;
    }
    for (i = 0; i < scan->binding_count; i++) {
        if (scan->bindings[i].alias_candidate &&
            strcmp(scan->bindings[i].name, name) == 0) {
            return 1;
        }
    }
    return 0;
}

static const BorrowBinding *borrow_find_binding(
    const BorrowScan *scan, const char *name) {
    size_t i;
    if (name == NULL) {
        return NULL;
    }
    for (i = 0; i < scan->binding_count; i++) {
        if (strcmp(scan->bindings[i].name, name) == 0) {
            return &scan->bindings[i];
        }
    }
    return NULL;
}

/* Collects one arm pattern's bindings. A reference
   binding promotes its place, a binding shadowing the
   scrutinee root hides the root from the scan, and a
   repeated name makes a read ambiguous: each keeps the
   snapshot and the binding copy. */
static int borrow_collect_pattern(BorrowScan *scan,
                                  const FreyaIrPattern *pattern) {
    size_t i;
    if (pattern == NULL) {
        return 1;
    }
    switch (pattern->kind) {
    case FREYA_PATTERN_BINDING:
    case FREYA_PATTERN_NAME:
    case FREYA_PATTERN_AT: {
        BorrowBinding *binding;
        if (pattern->name == NULL || pattern->is_reference ||
            strcmp(pattern->name, scan->root_name) == 0 ||
            borrow_find_binding(scan, pattern->name) != NULL ||
            scan->binding_count >= FREYA_MAX_BORROW_BINDINGS) {
            return 0;
        }
        binding = &scan->bindings[scan->binding_count++];
        binding->name = pattern->name;
        binding->pattern = pattern;
        binding->is_mutable = pattern->is_mutable;
        binding->is_reference = pattern->is_reference;
        binding->alias_candidate =
            !pattern->is_mutable && !pattern->is_captured &&
            freya_compiler_wider_binding_type(pattern->type);
        if (pattern->kind == FREYA_PATTERN_AT) {
            return borrow_collect_pattern(scan, pattern->sub);
        }
        return 1;
    }
    case FREYA_PATTERN_VARIANT:
        return borrow_collect_pattern(scan, pattern->sub);
    case FREYA_PATTERN_STRUCT:
        for (i = 0; i < pattern->fields.count; i++) {
            const FreyaIrPatternField *field =
                (const FreyaIrPatternField *)freya_vec_get(
                    &pattern->fields, i);
            if (!borrow_collect_pattern(scan, field->pattern)) {
                return 0;
            }
        }
        return 1;
    case FREYA_PATTERN_TUPLE:
        for (i = 0; i < pattern->elems.count; i++) {
            if (!borrow_collect_pattern(
                    scan,
                    *(FreyaIrPattern *const *)freya_vec_get(
                        &pattern->elems, i))) {
                return 0;
            }
        }
        return 1;
    default:
        return 1;
    }
}

/* A nested match pattern may bind fresh names, but a
   reference binding promotes a place inside the borrowed
   scrutinee and a binding shadowing the root or an
   aliased binding hides it from the scan. */
static int borrow_nested_pattern_ok(
    const BorrowScan *scan, const FreyaIrPattern *pattern) {
    size_t i;
    if (pattern == NULL) {
        return 1;
    }
    switch (pattern->kind) {
    case FREYA_PATTERN_BINDING:
    case FREYA_PATTERN_NAME:
    case FREYA_PATTERN_AT:
        if (pattern->is_reference ||
            (pattern->name != NULL &&
             (strcmp(pattern->name, scan->root_name) == 0 ||
              borrow_name_is_alias(scan, pattern->name)))) {
            return 0;
        }
        if (pattern->kind == FREYA_PATTERN_AT) {
            return borrow_nested_pattern_ok(scan, pattern->sub);
        }
        return 1;
    case FREYA_PATTERN_VARIANT:
        return borrow_nested_pattern_ok(scan, pattern->sub);
    case FREYA_PATTERN_STRUCT:
        for (i = 0; i < pattern->fields.count; i++) {
            const FreyaIrPatternField *field =
                (const FreyaIrPatternField *)freya_vec_get(
                    &pattern->fields, i);
            if (!borrow_nested_pattern_ok(scan, field->pattern)) {
                return 0;
            }
        }
        return 1;
    case FREYA_PATTERN_TUPLE:
        for (i = 0; i < pattern->elems.count; i++) {
            if (!borrow_nested_pattern_ok(
                    scan,
                    *(FreyaIrPattern *const *)freya_vec_get(
                        &pattern->elems, i))) {
                return 0;
            }
        }
        return 1;
    default:
        return 1;
    }
}

static int borrow_scan_expr(BorrowScan *scan,
                            const FreyaIrExpr *expr);
static int borrow_scan_block(BorrowScan *scan,
                             const FreyaVec *body);

static int borrow_scan_arm(BorrowScan *scan,
                           const FreyaIrMatchArm *arm) {
    return borrow_nested_pattern_ok(scan, arm->pattern) &&
           borrow_scan_expr(scan, arm->guard) &&
           borrow_scan_expr(scan, arm->value) &&
           borrow_scan_block(scan, &arm->body);
}

/* A field or index path rooted at an aliased binding is
   the read the alias exists for, and a field or index
   path rooted at the scrutinee root is the same pure
   walk from the other side: neither can mutate the
   place, and only their index expressions can contain
   further reads. Returns 1 when the path is such a read
   and every index expression scans clean, 0 when it is
   rooted at neither, and -1 when it is rooted at one
   but an index expression or a path node fails the
   scan. A whole read of either name stays rejected by
   the name case below: it could move the root, and it
   is not the field-only read the alias proves. A root
   path also stays inside the borrowed LOAD_PATH
   admission - at most one index step, with a literal or
   plain local index - so the root name itself is never
   compiled as a whole read the move proof could take. */
static int borrow_scan_place_path(BorrowScan *scan,
                                  const FreyaIrExpr *expr) {
    const FreyaIrExpr *node = expr;
    while (node->kind == FREYA_EXPR_FIELD ||
           node->kind == FREYA_EXPR_INDEX) {
        if (node->is_reference_context || node->reference_wrap ||
            node->is_reference_result || node->identity_equality ||
            node->trait_name != NULL ||
            node->receiver_is_reference ||
            node->receiver_is_reference_self ||
            node->receiver_is_place || node->left == NULL) {
            return -1;
        }
        node = node->left;
    }
    if (node->kind != FREYA_EXPR_NAME || node->text == NULL ||
        (strcmp(node->text, scan->root_name) != 0 &&
         !borrow_name_is_alias(scan, node->text))) {
        return 0;
    }
    if (node->is_reference_context || node->reference_wrap ||
        node->is_reference_result) {
        return -1;
    }
    {
        int is_root =
            strcmp(node->text, scan->root_name) == 0;
        size_t index_steps = 0;
        node = expr;
        while (node->kind == FREYA_EXPR_FIELD ||
               node->kind == FREYA_EXPR_INDEX) {
            if (node->kind == FREYA_EXPR_INDEX) {
                if (is_root &&
                    (++index_steps > 1 || node->right == NULL ||
                     (node->right->kind != FREYA_EXPR_INTEGER &&
                      node->right->kind != FREYA_EXPR_NAME))) {
                    return -1;
                }
                if (!borrow_scan_expr(scan, node->right)) {
                    return -1;
                }
            }
            node = node->left;
        }
    }
    return 1;
}

static int borrow_scan_expr(BorrowScan *scan,
                            const FreyaIrExpr *expr) {
    size_t i;
    if (expr == NULL) {
        return 1;
    }
    if (expr->is_reference_context || expr->reference_wrap ||
        expr->identity_equality || expr->trait_name != NULL ||
        expr->receiver_is_reference ||
        expr->receiver_is_reference_self ||
        expr->receiver_is_place) {
        return 0;
    }
    if (expr->kind == FREYA_EXPR_FIELD ||
        expr->kind == FREYA_EXPR_INDEX) {
        int path = borrow_scan_place_path(scan, expr);
        if (path != 0) {
            return path > 0;
        }
    }
    switch (expr->kind) {
    case FREYA_EXPR_CALL:
    case FREYA_EXPR_METHOD_CALL:
    case FREYA_EXPR_AWAIT:
    case FREYA_EXPR_INTERPOLATE:
    case FREYA_EXPR_COLLECTION_LITERAL:
    case FREYA_EXPR_DYNAMIC_COERCE:
        /* A call runs user code that could mutate the
           scrutinee place through an alias the scan cannot
           see; interpolation, collection construction, and
           dynamic conversion can dispatch the same way. */
        return 0;
    case FREYA_EXPR_NAME:
        /* A whole read of the root could move it, and a
           whole read of an aliased binding is not the
           field-only read the alias proves. */
        return expr->text == NULL ||
               (strcmp(expr->text, scan->root_name) != 0 &&
                !borrow_name_is_alias(scan, expr->text));
    case FREYA_EXPR_LAMBDA:
        /* Creating a closure runs nothing; capturing the
           root or an aliased binding lets it escape and
           observe later mutations. */
        for (i = 0; i < expr->captures.count; i++) {
            const FreyaIrCapture *capture =
                (const FreyaIrCapture *)freya_vec_get(
                    &expr->captures, i);
            if (capture->name != NULL &&
                (strcmp(capture->name, scan->root_name) == 0 ||
                 borrow_name_is_alias(scan, capture->name))) {
                return 0;
            }
        }
        return 1;
    case FREYA_EXPR_MATCH:
        if (!borrow_scan_expr(scan, expr->left)) {
            return 0;
        }
        for (i = 0; i < expr->arms.count; i++) {
            if (!borrow_scan_arm(
                    scan,
                    (const FreyaIrMatchArm *)freya_vec_get(
                        &expr->arms, i))) {
                return 0;
            }
        }
        return 1;
    case FREYA_EXPR_BINARY:
    case FREYA_EXPR_UNARY:
        if (expr->op == FREYA_OP_IDENTICAL ||
            expr->op == FREYA_OP_NOT_IDENTICAL) {
            return 0;
        }
        break;
    case FREYA_EXPR_CONSTRUCTION:
        if (expr->is_constructor_construction ||
            expr->construction_omits_fields) {
            /* An omitted field initializer runs code the
               supplied field expressions do not show. */
            return 0;
        }
        break;
    case FREYA_EXPR_CONVERT:
        if (expr->convert_method != NULL) {
            return 0;
        }
        break;
    default:
        break;
    }
    if (!borrow_scan_expr(scan, expr->left) ||
        !borrow_scan_expr(scan, expr->right)) {
        return 0;
    }
    for (i = 0; i < expr->args.count; i++) {
        if (!borrow_scan_expr(
                scan,
                *(FreyaIrExpr *const *)freya_vec_get(&expr->args,
                                                     i))) {
            return 0;
        }
    }
    for (i = 0; i < expr->fields.count; i++) {
        const FreyaIrFieldInit *init =
            (const FreyaIrFieldInit *)freya_vec_get(&expr->fields,
                                                    i);
        if (!borrow_scan_expr(scan, init->value)) {
            return 0;
        }
    }
    return 1;
}

static int borrow_scan_stmt(BorrowScan *scan,
                            const FreyaIrStmt *stmt) {
    size_t i;
    switch (stmt->kind) {
    case FREYA_STMT_VARIABLE:
        if (stmt->is_reference ||
            (stmt->name != NULL &&
             (strcmp(stmt->name, scan->root_name) == 0 ||
              borrow_name_is_alias(scan, stmt->name)))) {
            return 0;
        }
        for (i = 0; i < stmt->bindings.count; i++) {
            const FreyaIrBinding *binding =
                (const FreyaIrBinding *)freya_vec_get(
                    &stmt->bindings, i);
            if (binding->is_reference ||
                (binding->name != NULL &&
                 (strcmp(binding->name, scan->root_name) == 0 ||
                  borrow_name_is_alias(scan, binding->name)))) {
                return 0;
            }
        }
        /* A whole read of an aliased binding as the
           initializer of another immutable value
           declaration is the alias chain: the new
           binding either aliases the same place under
           its own scan or copies it at the declaration,
           and this scan still proves the whole remaining
           scope stable either way. Every other whole
           read keeps the copy. */
        if (stmt->bindings.count == 0 && !stmt->is_mutable &&
            !stmt->is_captured && stmt->expr != NULL &&
            stmt->expr->kind == FREYA_EXPR_NAME &&
            borrow_name_is_alias(scan, stmt->expr->text) &&
            !stmt->expr->is_reference_context &&
            !stmt->expr->reference_wrap &&
            !stmt->expr->is_reference_result) {
            return 1;
        }
        return borrow_scan_expr(scan, stmt->expr);
    case FREYA_STMT_ASSIGN: {
        /* Only rebinding a plain value local: a field or
           index store walks into a place that could sit
           inside the scrutinee, and a store through a
           reference binding writes the place it names. */
        const FreyaIrExpr *target = stmt->target;
        const BorrowBinding *binding;
        MoveBinding *local;
        if (stmt->is_compound || stmt->trait_name != NULL ||
            target == NULL || target->kind != FREYA_EXPR_NAME ||
            target->text == NULL ||
            strcmp(target->text, scan->root_name) == 0 ||
            borrow_name_is_alias(scan, target->text)) {
            return 0;
        }
        binding = borrow_find_binding(scan, target->text);
        if (binding != NULL) {
            if (!binding->is_mutable || binding->is_reference) {
                return 0;
            }
        } else {
            local = freya_compiler_move_lookup(scan->analyzer,
                                               target->text);
            if (local == NULL || local->is_reference) {
                return 0;
            }
        }
        return borrow_scan_expr(scan, stmt->expr);
    }
    case FREYA_STMT_IF:
        for (i = 0; i < stmt->branches.count; i++) {
            const FreyaIrBranch *branch =
                (const FreyaIrBranch *)freya_vec_get(
                    &stmt->branches, i);
            if (!borrow_scan_expr(scan, branch->condition) ||
                !borrow_scan_block(scan, &branch->body)) {
                return 0;
            }
        }
        return 1;
    case FREYA_STMT_WHILE:
        return borrow_scan_expr(scan, stmt->expr) &&
               borrow_scan_block(scan, &stmt->body);
    case FREYA_STMT_MATCH:
        if (!borrow_scan_expr(scan, stmt->expr)) {
            return 0;
        }
        for (i = 0; i < stmt->arms.count; i++) {
            if (!borrow_scan_arm(
                    scan,
                    (const FreyaIrMatchArm *)freya_vec_get(
                        &stmt->arms, i))) {
                return 0;
            }
        }
        return 1;
    case FREYA_STMT_EXPR:
    case FREYA_STMT_RETURN:
        return borrow_scan_expr(scan, stmt->expr);
    case FREYA_STMT_BREAK:
    case FREYA_STMT_CONTINUE:
    case FREYA_STMT_DO_NOTHING:
        return 1;
    default:
        /* FOR drives an iterator, YIELD and SELECT
           suspend, DEFER observes at exit, and USING runs
           a cleanup: each can observe or mutate the place
           outside the arm scan. */
        return 0;
    }
}

static int borrow_scan_block(BorrowScan *scan,
                             const FreyaVec *body) {
    size_t i;
    for (i = 0; i < body->count; i++) {
        if (!borrow_scan_stmt(
                scan,
                *(FreyaIrStmt *const *)freya_vec_get(body, i))) {
            return 0;
        }
    }
    return 1;
}

/* Registers the borrowed pattern binding candidates of
   one match, and the scrutinee itself when every guarded
   arm scans stable enough to borrow its place. The
   compiler's borrowed scrutinee proof still decides the
   scrutinee shape; registration only lifts its guard
   rejection and names the bindings that may alias. */
void freya_compiler_maybe_register_borrow(
    MoveAnalyzer *analyzer, const FreyaIrExpr *scrutinee,
    const FreyaVec *arms) {
    const FreyaIrExpr *root = scrutinee;
    MoveBinding *root_binding;
    int has_guard = 0;
    int guard_ok = 1;
    size_t i;
    if (analyzer->in_defer || scrutinee == NULL ||
        scrutinee->is_reference_context ||
        scrutinee->reference_wrap ||
        scrutinee->is_reference_result) {
        return;
    }
    while (root != NULL && root->kind == FREYA_EXPR_FIELD) {
        if (root->is_reference_context || root->reference_wrap ||
            root->is_reference_result) {
            return;
        }
        root = root->left;
    }
    if (root == NULL || root->kind != FREYA_EXPR_NAME ||
        root->text == NULL || root->is_reference_context ||
        root->reference_wrap || root->is_reference_result) {
        return;
    }
    root_binding =
        freya_compiler_move_lookup(analyzer, root->text);
    if (root_binding == NULL || root_binding->is_reference) {
        return;
    }
    for (i = 0; i < arms->count; i++) {
        const FreyaIrMatchArm *arm =
            (const FreyaIrMatchArm *)freya_vec_get(arms, i);
        BorrowScan scan;
        size_t j;
        int has_candidate = 0;
        if (arm->guard != NULL) {
            has_guard = 1;
        }
        memset(&scan, 0, sizeof scan);
        scan.analyzer = analyzer;
        scan.root_name = root->text;
        if (!borrow_collect_pattern(&scan, arm->pattern)) {
            if (arm->guard != NULL) {
                guard_ok = 0;
            }
            continue;
        }
        if (arm->guard != NULL &&
            !borrow_scan_expr(&scan, arm->guard)) {
            guard_ok = 0;
        }
        for (j = 0; j < scan.binding_count; j++) {
            if (scan.bindings[j].alias_candidate) {
                has_candidate = 1;
            }
        }
        if (!has_candidate ||
            !borrow_scan_expr(&scan, arm->guard) ||
            !borrow_scan_expr(&scan, arm->value) ||
            !borrow_scan_block(&scan, &arm->body)) {
            continue;
        }
        for (j = 0; j < scan.binding_count; j++) {
            if (scan.bindings[j].alias_candidate) {
                freya_compiler_register_alias_pattern(
                    analyzer->compiler,
                    scan.bindings[j].pattern);
            }
        }
    }
    if (has_guard && guard_ok) {
        freya_compiler_register_borrow_guard(analyzer->compiler,
                                             scrutinee);
    }
}

/* Registers one wider IMMUTABLE VALUE variable
   declaration as an alias local when its initializer
   names a plain value place - a local, or a field path
   from one - and the borrow scan proves the rest of its
   block stable: the binding then aliases that place
   instead of copying it, so a reload such as
   IMMUTABLE VALUE p = p0 read only through p.a pays no
   structure field array or array retain per trip, the
   same walk a borrowed pattern binding takes. The scan
   is the pattern scan with the declared name as the
   aliased binding and the initializer root as the
   scrutinee root, over the statements after the
   declaration in its block, which are the binding's
   whole remaining scope: a call, a trait dispatch, an
   identity test, a reference-context use, a capture, a
   whole read of the binding or the root, a store into a
   place, a rebinding of the root, or a declaration
   shadowing either name keeps the copy exactly. The
   root must be a plain value binding: a reference or
   captured root names a cell another alias can write,
   and method self writes back at return. A declaration
   in the outermost block of main keeps its slot
   materialized, because the REPL holds main's outermost
   bindings in their slots between chunks; a nested
   declaration closes with its block and never reaches a
   session slot. */
void freya_compiler_maybe_register_alias_decl(
    MoveAnalyzer *analyzer, const FreyaVec *body,
    size_t index) {
    const FreyaIrStmt *stmt =
        *(FreyaIrStmt *const *)freya_vec_get(body, index);
    const FreyaIrExpr *root;
    MoveBinding *root_binding;
    BorrowScan scan;
    size_t steps = 0;
    size_t i;
    if (analyzer->in_defer ||
        (analyzer->is_main && analyzer->block_depth == 0) ||
        stmt->kind != FREYA_STMT_VARIABLE ||
        stmt->bindings.count > 0 || stmt->is_mutable ||
        stmt->is_reference || stmt->is_captured ||
        stmt->name == NULL || stmt->expr == NULL ||
        !freya_compiler_wider_binding_type(
            stmt->declared != NULL ? stmt->declared
                                   : stmt->expr->type)) {
        return;
    }
    root = stmt->expr;
    while (root->kind == FREYA_EXPR_FIELD) {
        if (root->is_reference_context || root->reference_wrap ||
            root->is_reference_result || root->left == NULL ||
            root->left->type == NULL ||
            (root->left->type->kind != FREYA_TYPE_STRUCT &&
             root->left->type->kind != FREYA_TYPE_TUPLE) ||
            ++steps > FREYA_MAX_ALIAS_STEPS) {
            return;
        }
        root = root->left;
    }
    if (root->kind != FREYA_EXPR_NAME || root->text == NULL ||
        strcmp(root->text, stmt->name) == 0 ||
        root->is_reference_context || root->reference_wrap ||
        root->is_reference_result) {
        return;
    }
    root_binding =
        freya_compiler_move_lookup(analyzer, root->text);
    if (root_binding == NULL || !root_binding->eligible_mode ||
        root_binding->is_reference ||
        root_binding->is_captured) {
        return;
    }
    memset(&scan, 0, sizeof scan);
    scan.analyzer = analyzer;
    scan.root_name = root->text;
    scan.bindings[0].name = stmt->name;
    scan.bindings[0].pattern = NULL;
    scan.bindings[0].is_mutable = 0;
    scan.bindings[0].is_reference = 0;
    scan.bindings[0].alias_candidate = 1;
    scan.binding_count = 1;
    for (i = index + 1; i < body->count; i++) {
        if (!borrow_scan_stmt(
                &scan,
                *(FreyaIrStmt *const *)freya_vec_get(body, i))) {
            return;
        }
    }
    freya_compiler_register_alias_decl(analyzer->compiler,
                                       stmt);
}
