#include "compiler/internal.h"

#include <string.h>

/* Reference pattern promotion elision scan, registered
   from the move analysis walk in compiler_move.c, which
   owns the binding state and publishes a candidate when
   the scrutinee binding leaves scope. The proof
   obligations are stated in compiler_move.c. */

/* Promotion elision arm scan. The context names the
   scrutinee binding and every REFERENCE pattern binding
   of the candidate match; a scan returns 0 for any shape
   that could observe or mutate the promoted place, as
   the header comment states. The scan is purely
   syntactic over the resolved tree and runs before the
   generic walk records the arm uses, so it resolves
   assignment targets against the bindings in scope at
   the match itself, with the pattern bindings named
   explicitly in the context. */
typedef struct {
    MoveAnalyzer *analyzer;
    const char *root_name;
    const char *reference_names[64];
    size_t reference_count;
} PromoScan;

static int promo_name_is_reference(const PromoScan *scan,
                                   const char *name) {
    size_t i;
    if (name == NULL) {
        return 0;
    }
    for (i = 0; i < scan->reference_count; i++) {
        if (strcmp(scan->reference_names[i], name) == 0) {
            return 1;
        }
    }
    return 0;
}

/* Collects the REFERENCE bindings of one pattern. A
   captured reference binding escapes into a closure, a
   binding shadowing the scrutinee name hides the root
   from the scan, and a nested match pattern with a
   reference binding promotes a place of its own: each
   keeps the promotion. */
static int promo_collect_pattern(PromoScan *scan,
                                 const FreyaIrPattern *pattern,
                                 int nested) {
    size_t i;
    if (pattern == NULL) {
        return 1;
    }
    switch (pattern->kind) {
    case FREYA_PATTERN_BINDING:
    case FREYA_PATTERN_NAME:
    case FREYA_PATTERN_AT:
        if (pattern->name != NULL &&
            strcmp(pattern->name, scan->root_name) == 0) {
            return 0;
        }
        if (pattern->is_reference) {
            if (nested || pattern->is_captured ||
                pattern->name == NULL ||
                scan->reference_count >=
                    sizeof scan->reference_names /
                        sizeof scan->reference_names[0]) {
                return 0;
            }
            scan->reference_names[scan->reference_count++] =
                pattern->name;
        }
        if (pattern->kind == FREYA_PATTERN_AT) {
            return promo_collect_pattern(scan, pattern->sub,
                                         nested);
        }
        return 1;
    case FREYA_PATTERN_VARIANT:
        return promo_collect_pattern(scan, pattern->sub, nested);
    case FREYA_PATTERN_STRUCT:
        for (i = 0; i < pattern->fields.count; i++) {
            const FreyaIrPatternField *field =
                (const FreyaIrPatternField *)freya_vec_get(
                    &pattern->fields, i);
            if (!promo_collect_pattern(scan, field->pattern,
                                       nested)) {
                return 0;
            }
        }
        return 1;
    case FREYA_PATTERN_TUPLE:
        for (i = 0; i < pattern->elems.count; i++) {
            if (!promo_collect_pattern(
                    scan,
                    *(FreyaIrPattern *const *)freya_vec_get(
                        &pattern->elems, i),
                    nested)) {
                return 0;
            }
        }
        return 1;
    default:
        return 1;
    }
}

static int promo_scan_expr(PromoScan *scan,
                           const FreyaIrExpr *expr);
static int promo_scan_block(PromoScan *scan,
                            const FreyaVec *body);

static int promo_scan_arm(PromoScan *scan,
                          const FreyaIrMatchArm *arm,
                          int nested) {
    if (!promo_collect_pattern(scan, arm->pattern, nested)) {
        return 0;
    }
    return promo_scan_expr(scan, arm->guard) &&
           promo_scan_expr(scan, arm->value) &&
           promo_scan_block(scan, &arm->body);
}

static int promo_scan_expr(PromoScan *scan,
                           const FreyaIrExpr *expr) {
    size_t i;
    if (expr == NULL) {
        return 1;
    }
    /* A reference-context node aliases a place: a
       reference argument, return, field, initializer, or
       identity operand naming the binding, and a nested
       scrutinee with a reference binding, all keep the
       promotion. */
    if (expr->is_reference_context || expr->reference_wrap ||
        expr->identity_equality || expr->trait_name != NULL ||
        expr->receiver_is_reference ||
        expr->receiver_is_reference_self ||
        expr->receiver_is_place) {
        return 0;
    }
    switch (expr->kind) {
    case FREYA_EXPR_CALL:
    case FREYA_EXPR_METHOD_CALL:
    case FREYA_EXPR_AWAIT:
    case FREYA_EXPR_INTERPOLATE:
    case FREYA_EXPR_COLLECTION_LITERAL:
        /* A call runs user code that could mutate the
           place through an alias the scan cannot see;
           interpolation and collection construction can
           dispatch to user formatting, hashing, or
           equality. */
        return 0;
    case FREYA_EXPR_NAME:
        return expr->text == NULL ||
               strcmp(expr->text, scan->root_name) != 0;
    case FREYA_EXPR_LAMBDA:
        /* Creating a closure runs nothing; capturing the
           scrutinee or a reference binding lets it escape
           and observe later mutations. */
        for (i = 0; i < expr->captures.count; i++) {
            const FreyaIrCapture *capture =
                (const FreyaIrCapture *)freya_vec_get(
                    &expr->captures, i);
            if (capture->name != NULL &&
                (strcmp(capture->name, scan->root_name) == 0 ||
                 promo_name_is_reference(scan,
                                         capture->name))) {
                return 0;
            }
        }
        return 1;
    case FREYA_EXPR_MATCH:
        if (!promo_scan_expr(scan, expr->left)) {
            return 0;
        }
        for (i = 0; i < expr->arms.count; i++) {
            if (!promo_scan_arm(
                    scan,
                    (const FreyaIrMatchArm *)freya_vec_get(
                        &expr->arms, i),
                    1)) {
                return 0;
            }
        }
        return 1;
    case FREYA_EXPR_BINARY:
    case FREYA_EXPR_UNARY:
        if (expr->trait_name != NULL ||
            expr->op == FREYA_OP_IDENTICAL ||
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
    if (!promo_scan_expr(scan, expr->left) ||
        !promo_scan_expr(scan, expr->right)) {
        return 0;
    }
    for (i = 0; i < expr->args.count; i++) {
        if (!promo_scan_expr(
                scan,
                *(FreyaIrExpr *const *)freya_vec_get(
                    &expr->args, i))) {
            return 0;
        }
    }
    for (i = 0; i < expr->fields.count; i++) {
        const FreyaIrFieldInit *init =
            (const FreyaIrFieldInit *)freya_vec_get(
                &expr->fields, i);
        if (!promo_scan_expr(scan, init->value)) {
            return 0;
        }
    }
    return 1;
}

static int promo_scan_stmt(PromoScan *scan,
                           const FreyaIrStmt *stmt) {
    size_t i;
    switch (stmt->kind) {
    case FREYA_STMT_VARIABLE:
        if (stmt->is_reference) {
            return 0;
        }
        if (stmt->name != NULL &&
            (strcmp(stmt->name, scan->root_name) == 0 ||
             promo_name_is_reference(scan, stmt->name))) {
            return 0;
        }
        for (i = 0; i < stmt->bindings.count; i++) {
            const FreyaIrBinding *binding =
                (const FreyaIrBinding *)freya_vec_get(
                    &stmt->bindings, i);
            if (binding->is_reference ||
                (binding->name != NULL &&
                 (strcmp(binding->name, scan->root_name) == 0 ||
                  promo_name_is_reference(scan,
                                          binding->name)))) {
                return 0;
            }
        }
        return promo_scan_expr(scan, stmt->expr);
    case FREYA_STMT_ASSIGN: {
        /* Only rebinding a plain value local: a field or
           index store walks into a place that could be
           the promoted payload or share its slot, and a
           store through a reference binding writes the
           place itself. */
        const FreyaIrExpr *target = stmt->target;
        MoveBinding *binding;
        if (stmt->is_compound || target == NULL ||
            target->kind != FREYA_EXPR_NAME ||
            target->text == NULL ||
            strcmp(target->text, scan->root_name) == 0 ||
            promo_name_is_reference(scan, target->text)) {
            return 0;
        }
        binding = freya_compiler_move_lookup(scan->analyzer, target->text);
        if (binding == NULL || binding->is_reference) {
            return 0;
        }
        return promo_scan_expr(scan, stmt->expr);
    }
    case FREYA_STMT_IF:
        for (i = 0; i < stmt->branches.count; i++) {
            const FreyaIrBranch *branch =
                (const FreyaIrBranch *)freya_vec_get(
                    &stmt->branches, i);
            if (!promo_scan_expr(scan, branch->condition) ||
                !promo_scan_block(scan, &branch->body)) {
                return 0;
            }
        }
        return 1;
    case FREYA_STMT_WHILE:
        return promo_scan_expr(scan, stmt->expr) &&
               promo_scan_block(scan, &stmt->body);
    case FREYA_STMT_MATCH:
        if (!promo_scan_expr(scan, stmt->expr)) {
            return 0;
        }
        for (i = 0; i < stmt->arms.count; i++) {
            if (!promo_scan_arm(
                    scan,
                    (const FreyaIrMatchArm *)freya_vec_get(
                        &stmt->arms, i),
                    1)) {
                return 0;
            }
        }
        return 1;
    case FREYA_STMT_EXPR:
    case FREYA_STMT_RETURN:
        return promo_scan_expr(scan, stmt->expr);
    case FREYA_STMT_BREAK:
    case FREYA_STMT_CONTINUE:
    case FREYA_STMT_DO_NOTHING:
        return 1;
    default:
        /* FOR drives an iterator, YIELD and SELECT
           suspend, DEFER observes at exit, and USING
           runs a cleanup: each can observe or mutate the
           place outside the arm scan. */
        return 0;
    }
}

static int promo_scan_block(PromoScan *scan,
                            const FreyaVec *body) {
    size_t i;
    for (i = 0; i < body->count; i++) {
        if (!promo_scan_stmt(
                scan,
                *(FreyaIrStmt *const *)freya_vec_get(body, i))) {
            return 0;
        }
    }
    return 1;
}

/* Registers a promotion elision candidate when the match
   scrutinee is a plain local VALUE binding that was
   never aliased and every arm passes the scan. The
   candidate stays provisional: record_use invalidates
   it on any later use of the scrutinee binding, and
   pop_bindings publishes it when the binding leaves
   scope. */
void freya_compiler_maybe_register_promo(
    MoveAnalyzer *analyzer, const FreyaIrExpr *scrutinee,
    const FreyaVec *arms) {
    MoveBinding *binding;
    PromoScan scan;
    size_t i;
    if (analyzer->in_defer || scrutinee == NULL ||
        scrutinee->kind != FREYA_EXPR_NAME ||
        scrutinee->text == NULL ||
        !scrutinee->is_reference_context ||
        scrutinee->reference_wrap) {
        return;
    }
    binding = freya_compiler_move_lookup(analyzer,
                                         scrutinee->text);
    if (binding == NULL || !binding->is_local_value ||
        binding->is_reference || binding->is_captured ||
        !binding->eligible_mode ||
        binding->reference_uses != 0 ||
        binding->promo_scrutinee != NULL) {
        return;
    }
    memset(&scan, 0, sizeof scan);
    scan.analyzer = analyzer;
    scan.root_name = scrutinee->text;
    for (i = 0; i < arms->count; i++) {
        if (!promo_scan_arm(
                &scan,
                (const FreyaIrMatchArm *)freya_vec_get(arms, i),
                0)) {
            return;
        }
    }
    if (scan.reference_count == 0) {
        return;
    }
    binding->promo_scrutinee = scrutinee;
    binding->promo_valid = 1;
    binding->promo_loop_depth = analyzer->loop_depth;
    binding->promo_in_return = analyzer->in_return > 0;
}

