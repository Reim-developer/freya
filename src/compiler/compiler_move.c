#include "compiler/internal.h"

#include "core/alloc.h"

#include <stdlib.h>
#include <string.h>

/* Last-use move elision for VALUE bindings, reference
   pattern promotion elision, and the borrowed pattern
   binding registration in compiler_borrow.c.

   Promotion elision: a match whose scrutinee is a plain
   local VALUE binding, whose every REFERENCE pattern
   binding is only read inside call-free arms, and whose
   scrutinee binding is never used again after the match
   and was never aliased before it, binds the payload by
   value instead of promoting its place to a reference
   cell. Nothing can observe the difference: the binding
   is never written through, captured, passed or returned
   by reference, or compared by identity (each of those
   marks a reference-context use or an assignment target
   the arm scan rejects); no call, await, yield, defer,
   select, or operator overload runs inside an arm, so no
   other alias can mutate the place between the binding
   and its reads, and the only assignments an arm may make
   rebind plain value locals; and the scrutinee place
   itself is dead after the match, so the sharing a
   promotion would have created for later copies is never
   observed. The scrutinee read then also moves when the
   move proof below allows it, so a wider payload pays
   neither the promotion cell nor a payload slot copy.
   Every other shape keeps the promotion exactly as
   before: the analysis is conservative in the same
   direction everywhere.

   Move elision:
   The explicit binding mode is the proof obligation: a
   value binding is not an alias, so its slot holds the
   only name for the value unless a reference binding, a
   mutable capture, or a deferred cleanup reaches the
   place, each of which this analysis records as a
   disqualifying use. When the last read of a structure,
   tuple, or enumeration binding is proven, that read
   moves the value with TAKE_LOCAL instead of copying it
   with LOAD_LOCAL: no field array is allocated, no field
   is retained, and the void left in the slot releases
   for free at scope exit. A read inside a return moves
   on that path alone, because the activation ends there;
   any other read must sit at the same loop depth as the
   declaration, so a binding declared outside a loop is
   never moved by a read the loop repeats, while a
   binding declared inside the loop body is stored fresh
   on every trip before its last read. The analysis is
   conservative in the same direction everywhere: an
   unrecognized shape records a plain use, and the
   copying load is always correct. */

static int compare_pointers(const void *left,
                            const void *right) {
    uintptr_t a = (uintptr_t)*(const void *const *)left;
    uintptr_t b = (uintptr_t)*(const void *const *)right;
    return a < b ? -1 : a > b ? 1 : 0;
}

static void add_set_pointer(const void ***items, size_t *count,
                            size_t *capacity, const void *item) {
    if (*count == *capacity) {
        *capacity = *capacity == 0 ? 16 : *capacity * 2;
        *items = (const void **)freya_xrealloc(
            *items, *capacity * sizeof **items);
    }
    (*items)[(*count)++] = item;
}

static void add_set_expr(const FreyaIrExpr ***exprs,
                         size_t *count, size_t *capacity,
                         const FreyaIrExpr *expr) {
    add_set_pointer((const void ***)exprs, count, capacity, expr);
}

static int set_contains_pointer(const void **items, size_t count,
                                const void *item) {
    size_t lo = 0;
    size_t hi = count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        uintptr_t at = (uintptr_t)items[mid];
        uintptr_t want = (uintptr_t)item;
        if (at < want) {
            lo = mid + 1;
        } else if (at > want) {
            hi = mid;
        } else {
            return 1;
        }
    }
    return 0;
}

static int set_contains(const FreyaIrExpr **exprs, size_t count,
                        const FreyaIrExpr *expr) {
    return set_contains_pointer((const void **)exprs, count, expr);
}

static void clear_set(const void ***items, size_t *count,
                      size_t *capacity) {
    free(*items);
    *items = NULL;
    *count = 0;
    *capacity = 0;
}

static void add_move_expr(Compiler *compiler,
                          const FreyaIrExpr *expr) {
    add_set_expr(&compiler->move_exprs, &compiler->move_count,
                 &compiler->move_capacity, expr);
}

int freya_compiler_expr_moves(Compiler *compiler,
                              const FreyaIrExpr *expr) {
    return set_contains(compiler->move_exprs,
                        compiler->move_count, expr);
}

int freya_compiler_expr_elides_promotion(
    Compiler *compiler, const FreyaIrExpr *expr) {
    return set_contains(compiler->promo_exprs,
                        compiler->promo_count, expr);
}

int freya_compiler_pattern_aliases(
    Compiler *compiler, const FreyaIrPattern *pattern) {
    return set_contains_pointer(
        (const void **)compiler->alias_patterns,
        compiler->alias_pattern_count, pattern);
}

int freya_compiler_scrutinee_borrows_with_guard(
    Compiler *compiler, const FreyaIrExpr *scrutinee) {
    return set_contains(compiler->borrow_guard_exprs,
                        compiler->borrow_guard_count, scrutinee);
}

void freya_compiler_register_alias_pattern(
    Compiler *compiler, const FreyaIrPattern *pattern) {
    add_set_pointer((const void ***)&compiler->alias_patterns,
                    &compiler->alias_pattern_count,
                    &compiler->alias_pattern_capacity, pattern);
}

void freya_compiler_register_borrow_guard(
    Compiler *compiler, const FreyaIrExpr *scrutinee) {
    add_set_expr(&compiler->borrow_guard_exprs,
                 &compiler->borrow_guard_count,
                 &compiler->borrow_guard_capacity, scrutinee);
}

int freya_compiler_decl_aliases(Compiler *compiler,
                                const FreyaIrStmt *stmt) {
    return set_contains_pointer(
        (const void **)compiler->alias_decls,
        compiler->alias_decl_count, stmt);
}

void freya_compiler_register_alias_decl(
    Compiler *compiler, const FreyaIrStmt *stmt) {
    add_set_pointer((const void ***)&compiler->alias_decls,
                    &compiler->alias_decl_count,
                    &compiler->alias_decl_capacity, stmt);
}

void freya_compiler_clear_moves(Compiler *compiler) {
    clear_set((const void ***)&compiler->move_exprs,
              &compiler->move_count, &compiler->move_capacity);
    clear_set((const void ***)&compiler->promo_exprs,
              &compiler->promo_count, &compiler->promo_capacity);
    clear_set((const void ***)&compiler->alias_patterns,
              &compiler->alias_pattern_count,
              &compiler->alias_pattern_capacity);
    clear_set((const void ***)&compiler->borrow_guard_exprs,
              &compiler->borrow_guard_count,
              &compiler->borrow_guard_capacity);
    clear_set((const void ***)&compiler->alias_decls,
              &compiler->alias_decl_count,
              &compiler->alias_decl_capacity);
}

static void declare_binding(MoveAnalyzer *analyzer,
                            const char *name, int is_mutable,
                            int is_reference, int is_captured,
                            int is_self, int is_local_value) {
    MoveBinding *binding;
    if (name == NULL) {
        return;
    }
    if (analyzer->count == analyzer->capacity) {
        analyzer->capacity =
            analyzer->capacity == 0 ? 32 : analyzer->capacity * 2;
        analyzer->bindings = (MoveBinding *)freya_xrealloc(
            analyzer->bindings,
            analyzer->capacity * sizeof *analyzer->bindings);
    }
    binding = &analyzer->bindings[analyzer->count++];
    memset(binding, 0, sizeof *binding);
    binding->name = name;
    /* Only a value binding in a plain slot moves: a
       reference binding names another place, a captured
       mutable binding lives in a shared cell, and method
       self must stay for the receiver write-back.
       Mutability does not matter: an immutable value
       binding cannot be rebound and its place cannot be
       aliased at all, so its last read is at least as
       safe to move as a mutable one's. */
    (void)is_mutable;
    binding->eligible_mode =
        !is_reference && !is_captured && !is_self;
    binding->is_reference = is_reference;
    binding->is_captured = is_captured;
    binding->is_local_value = is_local_value;
    binding->decl_loop_depth = analyzer->loop_depth;
}

MoveBinding *freya_compiler_move_lookup(MoveAnalyzer *analyzer,
                                        const char *name) {
    size_t i = analyzer->count;
    if (name == NULL) {
        return NULL;
    }
    while (i > 0) {
        MoveBinding *binding = &analyzer->bindings[--i];
        if (strcmp(binding->name, name) == 0) {
            return binding;
        }
    }
    return NULL;
}

/* Records one use of a binding. A candidate use is a
   whole-value read the compiler may turn into a move;
   every later use replaces the candidate, so only the
   last use in walk order can move. A disqualifying use
   reaches the place itself: a reference alias, a mutable
   or reference capture, or a deferred cleanup. */
static void record_use(MoveAnalyzer *analyzer, const char *name,
                       const FreyaIrExpr *use_expr,
                       const FreyaIrExpr *candidate,
                       int disqualify) {
    MoveBinding *binding =
        freya_compiler_move_lookup(analyzer, name);
    if (binding == NULL) {
        return;
    }
    /* Any use of a promotion candidate's scrutinee binding
       other than the candidate scrutinee read itself - a
       later read, an assignment, a capture, a deferred
       cleanup - makes the place observable after the
       match, so the promotion stays. */
    if (binding->promo_valid &&
        use_expr != binding->promo_scrutinee) {
        binding->promo_valid = 0;
    }
    if (disqualify) {
        binding->reference_uses++;
    }
    binding->candidate = analyzer->in_defer ? NULL : candidate;
    binding->candidate_loop_depth = analyzer->loop_depth;
    binding->candidate_in_return = analyzer->in_return > 0;
    if (disqualify || analyzer->in_defer) {
        binding->disqualified = 1;
    }
}

static void pop_bindings(MoveAnalyzer *analyzer, size_t mark) {
    while (analyzer->count > mark) {
        MoveBinding *binding =
            &analyzer->bindings[--analyzer->count];
        const FreyaIrExpr *candidate = binding->candidate;
        if (binding->promo_valid &&
            binding->promo_scrutinee != NULL) {
            const FreyaIrExpr *scrutinee =
                binding->promo_scrutinee;
            add_set_expr(&analyzer->compiler->promo_exprs,
                         &analyzer->compiler->promo_count,
                         &analyzer->compiler->promo_capacity,
                         scrutinee);
            /* The scrutinee read is the binding's last
               use, so it moves under the same loop and
               return proof as any other last read. The
               disqualified flag the reference-context
               scrutinee read set does not apply: the
               elision removes that aliasing use, and
               reference_uses proved no other alias was
               ever born. */
            if (binding->eligible_mode &&
                scrutinee->type != NULL &&
                (scrutinee->type->kind == FREYA_TYPE_STRUCT ||
                 scrutinee->type->kind == FREYA_TYPE_TUPLE ||
                 scrutinee->type->kind == FREYA_TYPE_ENUM) &&
                (binding->promo_in_return ||
                 binding->promo_loop_depth ==
                     binding->decl_loop_depth)) {
                add_move_expr(analyzer->compiler, scrutinee);
            }
        }
        if (candidate == NULL || !binding->eligible_mode ||
            binding->disqualified || candidate->type == NULL) {
            continue;
        }
        if (candidate->type->kind != FREYA_TYPE_STRUCT &&
            candidate->type->kind != FREYA_TYPE_TUPLE &&
            candidate->type->kind != FREYA_TYPE_ENUM) {
            continue;
        }
        if (!binding->candidate_in_return &&
            binding->candidate_loop_depth !=
                binding->decl_loop_depth) {
            continue;
        }
        add_move_expr(analyzer->compiler, candidate);
    }
}

static void analyze_expr(MoveAnalyzer *analyzer,
                         const FreyaIrExpr *expr);
static void analyze_stmt(MoveAnalyzer *analyzer,
                         const FreyaIrStmt *stmt);
static void analyze_block(MoveAnalyzer *analyzer,
                          const FreyaVec *body) {
    size_t i;
    for (i = 0; i < body->count; i++) {
        /* An immutable value alias declaration is proved
           against the statements after it in this block,
           before the walk declares the binding itself. */
        freya_compiler_maybe_register_alias_decl(analyzer,
                                                 body, i);
        analyze_stmt(analyzer,
                     *(FreyaIrStmt *const *)freya_vec_get(body, i));
    }
}

/* A nested block: its declarations close before the
   enclosing block resumes, which is also what keeps an
   alias declaration inside it out of the REPL session
   slots main's outermost block leaves behind. */
static void analyze_nested_block(MoveAnalyzer *analyzer,
                                 const FreyaVec *body) {
    analyzer->block_depth++;
    analyze_block(analyzer, body);
    analyzer->block_depth--;
}

static void declare_pattern(MoveAnalyzer *analyzer,
                            const FreyaIrPattern *pattern) {
    size_t i;
    if (pattern == NULL) {
        return;
    }
    switch (pattern->kind) {
    case FREYA_PATTERN_BINDING:
    case FREYA_PATTERN_NAME:
        declare_binding(analyzer, pattern->name,
                        pattern->is_mutable,
                        pattern->is_reference,
                        pattern->is_captured, 0, 0);
        break;
    case FREYA_PATTERN_AT:
        declare_binding(analyzer, pattern->name,
                        pattern->is_mutable,
                        pattern->is_reference,
                        pattern->is_captured, 0, 0);
        declare_pattern(analyzer, pattern->sub);
        break;
    case FREYA_PATTERN_VARIANT:
        declare_pattern(analyzer, pattern->sub);
        break;
    case FREYA_PATTERN_STRUCT:
        for (i = 0; i < pattern->fields.count; i++) {
            const FreyaIrPatternField *field =
                (const FreyaIrPatternField *)freya_vec_get(
                    &pattern->fields, i);
            declare_pattern(analyzer, field->pattern);
        }
        break;
    case FREYA_PATTERN_TUPLE:
        for (i = 0; i < pattern->elems.count; i++) {
            declare_pattern(
                analyzer,
                *(FreyaIrPattern *const *)freya_vec_get(
                    &pattern->elems, i));
        }
        break;
    default:
        break;
    }
}


static void analyze_arm(MoveAnalyzer *analyzer,
                        const FreyaIrMatchArm *arm) {
    size_t mark = analyzer->count;
    declare_pattern(analyzer, arm->pattern);
    analyze_expr(analyzer, arm->guard);
    analyze_expr(analyzer, arm->value);
    analyze_nested_block(analyzer, &arm->body);
    pop_bindings(analyzer, mark);
}

static void analyze_expr(MoveAnalyzer *analyzer,
                         const FreyaIrExpr *expr) {
    size_t i;
    if (expr == NULL) {
        return;
    }
    if (expr->kind == FREYA_EXPR_NAME) {
        /* A reference-context read names the place, not
           the value: an alias is born there. */
        if (expr->is_reference_context) {
            record_use(analyzer, expr->text, expr, NULL, 1);
        } else {
            record_use(analyzer, expr->text, expr, expr, 0);
        }
        return;
    }
    if (expr->kind == FREYA_EXPR_MATCH) {
        freya_compiler_maybe_register_promo(analyzer, expr->left,
                                            &expr->arms);
        freya_compiler_maybe_register_borrow(analyzer, expr->left,
                                             &expr->arms);
    }
    if (expr->kind == FREYA_EXPR_LAMBDA) {
        /* The body is a separate function; only the
           captures use bindings of this one. A mutable or
           reference capture shares the place, so it
           disqualifies; an immutable value capture copies
           at creation and only counts as a use. */
        for (i = 0; i < expr->captures.count; i++) {
            const FreyaIrCapture *capture =
                (const FreyaIrCapture *)freya_vec_get(
                    &expr->captures, i);
            record_use(analyzer, capture->name, NULL, NULL,
                       capture->is_mutable ||
                           capture->is_reference);
        }
        return;
    }
    /* Generic child walk over the resolved tree. The same
       child can sit in two slots of one node (a slice
       bound, a conditional arm); walking it twice would
       only replace its own candidate, but the walk stays
       exact by skipping repeats. */
    {
        const FreyaIrExpr *seen[4];
        size_t seen_count = 0;
        const FreyaIrExpr *children[2];
        children[0] = expr->left;
        children[1] = expr->right;
        for (i = 0; i < 2; i++) {
            size_t j;
            int repeat = 0;
            if (children[i] == NULL) {
                continue;
            }
            for (j = 0; j < seen_count; j++) {
                if (seen[j] == children[i]) {
                    repeat = 1;
                }
            }
            if (!repeat) {
                seen[seen_count++] = children[i];
                analyze_expr(analyzer, children[i]);
            }
        }
        for (i = 0; i < expr->args.count; i++) {
            const FreyaIrExpr *arg =
                *(FreyaIrExpr *const *)freya_vec_get(&expr->args,
                                                     i);
            size_t j;
            int repeat = 0;
            for (j = 0; j < seen_count; j++) {
                if (seen[j] == arg) {
                    repeat = 1;
                }
            }
            if (!repeat) {
                if (seen_count < 4) {
                    seen[seen_count++] = arg;
                }
                analyze_expr(analyzer, arg);
            }
        }
    }
    for (i = 0; i < expr->fields.count; i++) {
        const FreyaIrFieldInit *init =
            (const FreyaIrFieldInit *)freya_vec_get(&expr->fields,
                                                    i);
        analyze_expr(analyzer, init->value);
    }
    for (i = 0; i < expr->arms.count; i++) {
        analyze_arm(analyzer,
                    (const FreyaIrMatchArm *)freya_vec_get(
                        &expr->arms, i));
    }
}

/* Assignment target: index expressions evaluate before
   the value, and the root place is stored after it, so a
   value read of the root binding is never its last use
   here and a store through a moved root cannot happen. */
static void analyze_target_indices(MoveAnalyzer *analyzer,
                                   const FreyaIrExpr *target) {
    if (target == NULL) {
        return;
    }
    if (target->kind == FREYA_EXPR_FIELD ||
        target->kind == FREYA_EXPR_INDEX) {
        analyze_target_indices(analyzer, target->left);
        if (target->kind == FREYA_EXPR_INDEX) {
            analyze_expr(analyzer, target->right);
        }
    }
}

static const char *target_root_name(const FreyaIrExpr *target) {
    while (target != NULL &&
           (target->kind == FREYA_EXPR_FIELD ||
            target->kind == FREYA_EXPR_INDEX)) {
        target = target->left;
    }
    return target != NULL && target->kind == FREYA_EXPR_NAME
               ? target->text
               : NULL;
}

static void analyze_stmt(MoveAnalyzer *analyzer,
                         const FreyaIrStmt *stmt) {
    size_t i;
    size_t mark;
    switch (stmt->kind) {
    case FREYA_STMT_VARIABLE:
        if (stmt->bindings.count > 0) {
            analyze_expr(analyzer, stmt->expr);
            for (i = 0; i < stmt->bindings.count; i++) {
                const FreyaIrBinding *binding =
                    (const FreyaIrBinding *)freya_vec_get(
                        &stmt->bindings, i);
                declare_binding(analyzer, binding->name,
                                binding->is_mutable,
                                binding->is_reference,
                                binding->is_captured, 0, 1);
            }
        } else if (stmt->is_mutable && stmt->expr != NULL &&
                   stmt->expr->kind == FREYA_EXPR_LAMBDA) {
            /* A recursive mutable lambda binding is declared
               before its initializer so the capture resolves
               to itself, exactly as the compiler declares
               the slot first. */
            declare_binding(analyzer, stmt->name, stmt->is_mutable,
                            stmt->is_reference,
                            stmt->is_captured, 0, 1);
            analyze_expr(analyzer, stmt->expr);
        } else {
            analyze_expr(analyzer, stmt->expr);
            declare_binding(analyzer, stmt->name, stmt->is_mutable,
                            stmt->is_reference,
                            stmt->is_captured, 0, 1);
        }
        break;
    case FREYA_STMT_ASSIGN:
        analyze_target_indices(analyzer, stmt->target);
        analyze_expr(analyzer, stmt->expr);
        record_use(analyzer, target_root_name(stmt->target),
                   NULL, NULL, 0);
        break;
    case FREYA_STMT_IF:
        for (i = 0; i < stmt->branches.count; i++) {
            const FreyaIrBranch *branch =
                (const FreyaIrBranch *)freya_vec_get(
                    &stmt->branches, i);
            analyze_expr(analyzer, branch->condition);
            mark = analyzer->count;
            analyze_nested_block(analyzer, &branch->body);
            pop_bindings(analyzer, mark);
        }
        break;
    case FREYA_STMT_WHILE:
        /* The condition repeats with the body, so its reads
           sit at the loop depth too. */
        analyzer->loop_depth++;
        analyze_expr(analyzer, stmt->expr);
        mark = analyzer->count;
        analyze_nested_block(analyzer, &stmt->body);
        pop_bindings(analyzer, mark);
        analyzer->loop_depth--;
        break;
    case FREYA_STMT_FOR:
        analyze_expr(analyzer, stmt->expr);
        analyze_expr(analyzer, stmt->range_end);
        analyzer->loop_depth++;
        mark = analyzer->count;
        declare_binding(analyzer, stmt->name, stmt->is_mutable,
                        stmt->is_reference, stmt->is_captured, 0,
                        0);
        analyze_nested_block(analyzer, &stmt->body);
        pop_bindings(analyzer, mark);
        analyzer->loop_depth--;
        break;
    case FREYA_STMT_RETURN:
        analyzer->in_return++;
        analyze_expr(analyzer, stmt->expr);
        analyzer->in_return--;
        break;
    case FREYA_STMT_DEFER:
        /* The cleanup observes its captures at exit time,
           after every move in the block. */
        analyzer->in_defer++;
        analyze_expr(analyzer, stmt->expr);
        analyzer->in_defer--;
        break;
    case FREYA_STMT_USING:
        analyze_expr(analyzer, stmt->expr);
        mark = analyzer->count;
        declare_binding(analyzer, stmt->name, stmt->is_mutable,
                        stmt->is_reference, stmt->is_captured, 0,
                        0);
        analyze_expr(analyzer, stmt->target);
        analyze_nested_block(analyzer, &stmt->body);
        pop_bindings(analyzer, mark);
        break;
    case FREYA_STMT_MATCH:
        freya_compiler_maybe_register_promo(analyzer, stmt->expr,
                                            &stmt->arms);
        freya_compiler_maybe_register_borrow(analyzer, stmt->expr,
                                             &stmt->arms);
        analyze_expr(analyzer, stmt->expr);
        for (i = 0; i < stmt->arms.count; i++) {
            analyze_arm(analyzer,
                        (const FreyaIrMatchArm *)freya_vec_get(
                            &stmt->arms, i));
        }
        break;
    case FREYA_STMT_SELECT:
        /* Every arm operand evaluates before the chosen
           arm body runs, as the compiler emits them. */
        for (i = 0; i < stmt->select_arms.count; i++) {
            const FreyaIrSelectArm *arm =
                (const FreyaIrSelectArm *)freya_vec_get(
                    &stmt->select_arms, i);
            analyze_expr(analyzer, arm->channel);
            analyze_expr(analyzer, arm->value);
        }
        for (i = 0; i < stmt->select_arms.count; i++) {
            const FreyaIrSelectArm *arm =
                (const FreyaIrSelectArm *)freya_vec_get(
                    &stmt->select_arms, i);
            mark = analyzer->count;
            declare_binding(analyzer, arm->binding,
                            arm->binding_is_mutable,
                            arm->binding_is_reference,
                            arm->binding_is_captured, 0, 0);
            analyze_nested_block(analyzer, &arm->body);
            pop_bindings(analyzer, mark);
        }
        break;
    case FREYA_STMT_EXPR:
    case FREYA_STMT_YIELD:
        analyze_expr(analyzer, stmt->expr);
        break;
    case FREYA_STMT_BREAK:
    case FREYA_STMT_CONTINUE:
    case FREYA_STMT_DO_NOTHING:
        break;
    }
}

void freya_compiler_analyze_moves(Compiler *compiler,
                                  const FreyaIrFunction *function) {
    MoveAnalyzer analyzer;
    size_t i;
    memset(&analyzer, 0, sizeof analyzer);
    analyzer.compiler = compiler;
    analyzer.is_main = function->name != NULL &&
                       strcmp(function->name, "main") == 0 &&
                       !function->is_method &&
                       !function->is_lambda;
    freya_compiler_clear_moves(compiler);
    if (!function->has_body) {
        return;
    }
    for (i = 0; i < function->params.count; i++) {
        const FreyaIrParam *param =
            (const FreyaIrParam *)freya_vec_get(&function->params,
                                                i);
        declare_binding(&analyzer, param->name, param->is_mutable,
                        param->is_reference, param->is_captured,
                        function->is_method && i == 0, 0);
    }
    for (i = 0; i < function->captures.count; i++) {
        const FreyaIrCapture *capture =
            (const FreyaIrCapture *)freya_vec_get(
                &function->captures, i);
        /* A capture slot is a cell for a mutable or
           reference capture and a copy for an immutable
           value capture; neither is a plain mutable value
           slot, so captures never move. Declaring them
           still resolves reads and shadowing. */
        declare_binding(&analyzer, capture->name, 0,
                        capture->is_reference, 1, 0, 0);
    }
    analyze_block(&analyzer, &function->body);
    pop_bindings(&analyzer, 0);
    free(analyzer.bindings);
    if (compiler->move_count > 1) {
        qsort(compiler->move_exprs, compiler->move_count,
              sizeof *compiler->move_exprs,
              compare_pointers);
    }
    if (compiler->promo_count > 1) {
        qsort(compiler->promo_exprs, compiler->promo_count,
              sizeof *compiler->promo_exprs,
              compare_pointers);
    }
    if (compiler->alias_pattern_count > 1) {
        qsort(compiler->alias_patterns,
              compiler->alias_pattern_count,
              sizeof *compiler->alias_patterns,
              compare_pointers);
    }
    if (compiler->borrow_guard_count > 1) {
        qsort(compiler->borrow_guard_exprs,
              compiler->borrow_guard_count,
              sizeof *compiler->borrow_guard_exprs,
              compare_pointers);
    }
    if (compiler->alias_decl_count > 1) {
        qsort(compiler->alias_decls,
              compiler->alias_decl_count,
              sizeof *compiler->alias_decls, compare_pointers);
    }
}
