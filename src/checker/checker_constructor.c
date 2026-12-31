#include "checker/internal.h"

/* Explicit constructor initialization.
 *
 * A constructor parameter whose name matches a field assigns
 * nothing by itself, and a field without a matching parameter
 * takes no zero value. Every field is initialized by exactly
 * one of these explicit forms:
 *
 * - a field initializer, evaluated fresh for every
 *   construction in field declaration order before the
 *   constructor body runs;
 * - a direct BIND to SELF.field in the constructor body, on
 *   every path that falls through to the end of the body.
 *
 * Assignment through a property, an alias, a nested field, or
 * a method call does not initialize a field. Reading SELF
 * requires every field to be definitely initialized; reading
 * SELF.field requires that field. An immutable field is
 * initialized once: a field initializer is that initialization,
 * and a direct BIND to an immutable field that may already be
 * initialized is an error, as is initializing an immutable
 * field inside a loop, where the BIND would run again on the
 * next iteration. A mutable field may be reassigned freely
 * once initialized, and its initializing BIND may be repeated
 * on later paths.
 *
 * Field initializers are checked once, in the declaring
 * module and type-parameter scope. SELF and constructor
 * parameters are not in scope in an initializer, and neither
 * is any other field: an initializer may reference constants,
 * functions, and imports of the declaring module only.
 */

static const FreyaStructField *constructor_field(
    const FreyaCheckerConstructor *state, size_t index) {
    return (const FreyaStructField *)freya_vec_get(
        &state->decl->fields, index);
}

/* Display name of a class without its internal module
   qualifier, for diagnostics. */
static const char *display_name(const char *name, char *buffer,
                                size_t size) {
    return freya_display_qualified_name(name, buffer, size);
}

/* Comma-separated names of the fields whose definite flag is
   clear, in declaration order. */
static void missing_fields(const FreyaCheckerConstructor *state,
                           const unsigned char *definite,
                           char *buffer, size_t size) {
    size_t used = 0;
    size_t i;
    buffer[0] = '\0';
    for (i = 0; i < state->decl->fields.count; i++) {
        const FreyaStructField *field = constructor_field(state, i);
        int written;
        if (definite[i]) {
            continue;
        }
        written = snprintf(buffer + used, size - used, "%s'%s'",
                           used > 0 ? ", " : "", field->name);
        if (written < 0 || (size_t)written >= size - used) {
            break;
        }
        used += (size_t)written;
    }
}

void freya_checker_constructor_begin(FreyaChecker *checker,
                                     const FreyaFunction *function) {
    const FreyaStructDecl *decl;
    FreyaCheckerConstructor *state;
    size_t count;
    size_t i;
    checker->constructor = NULL;
    if (!function->is_constructor || function->return_type == NULL ||
        function->return_type->struct_name == NULL) {
        return;
    }
    decl = freya_checker_find_struct(
        checker, function->return_type->struct_name);
    if (decl == NULL) {
        return;
    }
    state = (FreyaCheckerConstructor *)freya_arena_alloc(
        checker->arena, sizeof *state);
    memset(state, 0, sizeof *state);
    state->decl = decl;
    state->self_span = function->span;
    state->exempt_field = -1;
    count = decl->fields.count == 0 ? 1 : decl->fields.count;
    state->definite =
        (unsigned char *)freya_arena_alloc(checker->arena, count);
    state->maybe =
        (unsigned char *)freya_arena_alloc(checker->arena, count);
    memset(state->definite, 0, count);
    memset(state->maybe, 0, count);
    for (i = 0; i < decl->fields.count; i++) {
        if (constructor_field(state, i)->initializer != NULL) {
            state->definite[i] = 1;
            state->maybe[i] = 1;
        }
    }
    checker->constructor = state;
}

void freya_checker_constructor_end(FreyaChecker *checker,
                                   const FreyaFunction *function,
                                   int definitely_returns) {
    FreyaCheckerConstructor *state = checker->constructor;
    checker->constructor = NULL;
    if (state == NULL || definitely_returns) {
        return;
    }
    {
        char missing[512];
        char name_buffer[160];
        missing_fields(state, state->definite, missing,
                       sizeof missing);
        if (missing[0] == '\0') {
            return;
        }
        freya_checker_diag(
            checker, function->span,
            FREYA_DIAG_CONSTRUCTOR_FIELDS,
            "constructor of class '%s' does not initialize "
            "field(s) %s on every path",
            display_name(state->decl->name, name_buffer,
                         sizeof name_buffer),
            missing);
    }
}

int freya_checker_is_constructor_self(
    const FreyaChecker *checker, const FreyaCheckerSymbol *symbol) {
    const FreyaCheckerConstructor *state = checker->constructor;
    if (state == NULL || symbol == NULL ||
        strcmp(symbol->name, "SELF") != 0) {
        return 0;
    }
    return symbol->span.offset == state->self_span.offset &&
           symbol->span.line == state->self_span.line &&
           symbol->span.column == state->self_span.column;
}

long freya_checker_constructor_field_index(
    const FreyaChecker *checker, const char *name) {
    const FreyaCheckerConstructor *state = checker->constructor;
    size_t i;
    if (state == NULL || name == NULL) {
        return -1;
    }
    for (i = 0; i < state->decl->fields.count; i++) {
        if (strcmp(constructor_field(state, i)->name, name) == 0) {
            return (long)i;
        }
    }
    return -1;
}

void freya_checker_constructor_read_self(
    FreyaChecker *checker, FreyaSpan span,
    const FreyaCheckerSymbol *symbol) {
    FreyaCheckerConstructor *state = checker->constructor;
    char missing[512];
    char name_buffer[160];
    if (state == NULL || state->suppress_self_whole ||
        !freya_checker_is_constructor_self(checker, symbol)) {
        return;
    }
    missing_fields(state, state->definite, missing, sizeof missing);
    if (missing[0] == '\0') {
        return;
    }
    freya_checker_diag(
        checker, span, FREYA_DIAG_CONSTRUCTOR_FIELDS,
        "SELF cannot be read before every field of class '%s' "
        "is initialized; field(s) %s are not initialized on "
        "every path to this point",
        display_name(state->decl->name, name_buffer,
                     sizeof name_buffer),
        missing);
}

void freya_checker_constructor_read_field(FreyaChecker *checker,
                                          FreyaSpan span,
                                          const char *name) {
    FreyaCheckerConstructor *state = checker->constructor;
    long index = freya_checker_constructor_field_index(checker, name);
    char name_buffer[160];
    if (state == NULL || index < 0 ||
        state->exempt_field == index ||
        state->definite[index]) {
        return;
    }
    freya_checker_diag(
        checker, span, FREYA_DIAG_CONSTRUCTOR_FIELDS,
        "field '%s' of class '%s' cannot be read before it is "
        "initialized on every path to this point",
        name,
        display_name(state->decl->name, name_buffer,
                     sizeof name_buffer));
}

/* Records a direct BIND to SELF.field after its right-hand
   side has been checked, diagnosing a second initialization
   of an immutable field. Compound assignment reads the field
   first, so it never initializes: the definite read check on
   the target has already reported an uninitialized field, and
   on an immutable field it is a second assignment. */
void freya_checker_constructor_assign(FreyaChecker *checker,
                                      const FreyaStmt *stmt,
                                      const char *field_name) {
    FreyaCheckerConstructor *state = checker->constructor;
    long index =
        freya_checker_constructor_field_index(checker, field_name);
    const FreyaStructField *field;
    char name_buffer[160];
    if (state == NULL || index < 0 ||
        !checker->current_is_constructor) {
        return;
    }
    field = constructor_field(state, (size_t)index);
    if (!field->is_mutable) {
        if (stmt->is_compound) {
            if (state->definite[index]) {
                freya_checker_diag(
                    checker, stmt->span,
                    FREYA_DIAG_CONSTRUCTOR_FIELDS,
                    "immutable field '%s' of class '%s' is "
                    "already initialized and cannot be assigned "
                    "again in the constructor",
                    field->name,
                    display_name(state->decl->name, name_buffer,
                                 sizeof name_buffer));
            }
            return;
        }
        if (state->maybe[index]) {
            freya_checker_diag(
                checker, stmt->span, FREYA_DIAG_CONSTRUCTOR_FIELDS,
                "immutable field '%s' of class '%s' may already "
                "be initialized and cannot be assigned again in "
                "the constructor",
                field->name,
                display_name(state->decl->name, name_buffer,
                             sizeof name_buffer));
            return;
        }
        if (checker->loop_depth > 0) {
            freya_checker_diag(
                checker, stmt->span, FREYA_DIAG_CONSTRUCTOR_FIELDS,
                "immutable field '%s' of class '%s' cannot be "
                "initialized inside a loop in the constructor; "
                "the assignment would run again on the next "
                "iteration",
                field->name,
                display_name(state->decl->name, name_buffer,
                             sizeof name_buffer));
            return;
        }
    }
    state->definite[index] = 1;
    state->maybe[index] = 1;
}

unsigned char *freya_checker_constructor_snapshot(
    FreyaChecker *checker) {
    FreyaCheckerConstructor *state = checker->constructor;
    unsigned char *snapshot;
    size_t count;
    if (state == NULL) {
        return NULL;
    }
    count = state->decl->fields.count == 0
                ? 1
                : state->decl->fields.count;
    snapshot =
        (unsigned char *)freya_arena_alloc(checker->arena, count * 2);
    memcpy(snapshot, state->definite, count);
    memcpy(snapshot + count, state->maybe, count);
    return snapshot;
}

void freya_checker_constructor_restore(
    FreyaChecker *checker, const unsigned char *snapshot) {
    FreyaCheckerConstructor *state = checker->constructor;
    size_t count;
    if (state == NULL || snapshot == NULL) {
        return;
    }
    count = state->decl->fields.count == 0
                ? 1
                : state->decl->fields.count;
    memcpy(state->definite, snapshot, count);
    memcpy(state->maybe, snapshot + count, count);
}

/* Merges branch exits after a conditional, match, or select.
   A field is definite after the merge when every fallthrough
   path initialized it; the entry state is one of those paths
   when entry_fallthrough is set (no else branch, no default
   arm). When every branch returns, the merge is over the
   returning exits so unreachable code after the merge is
   still checked against a real state. */
void freya_checker_constructor_merge(
    FreyaChecker *checker, const unsigned char *entry,
    unsigned char **exits, const int *returns, size_t count,
    int entry_fallthrough) {
    FreyaCheckerConstructor *state = checker->constructor;
    size_t fields;
    size_t i;
    size_t j;
    int any_fallthrough = entry_fallthrough;
    if (state == NULL || entry == NULL) {
        return;
    }
    fields = state->decl->fields.count == 0
                 ? 1
                 : state->decl->fields.count;
    for (i = 0; i < count; i++) {
        if (!returns[i]) {
            any_fallthrough = 1;
        }
    }
    for (j = 0; j < fields; j++) {
        int definite = 1;
        int maybe = 0;
        if (entry_fallthrough) {
            definite = definite && entry[j];
            maybe = maybe || entry[fields + j];
        }
        for (i = 0; i < count; i++) {
            if (any_fallthrough && returns[i]) {
                continue;
            }
            definite = definite && exits[i][j];
            maybe = maybe || exits[i][fields + j];
        }
        state->definite[j] = (unsigned char)definite;
        state->maybe[j] = (unsigned char)maybe;
    }
}

/* After a loop the entry state is the only definite state:
   the body may run zero times. Fields the body may have
   assigned stay maybe-initialized, so a later assignment to
   an immutable field is still diagnosed. */
void freya_checker_constructor_loop_exit(
    FreyaChecker *checker, const unsigned char *entry) {
    FreyaCheckerConstructor *state = checker->constructor;
    size_t fields;
    size_t j;
    if (state == NULL || entry == NULL) {
        return;
    }
    fields = state->decl->fields.count == 0
                 ? 1
                 : state->decl->fields.count;
    for (j = 0; j < fields; j++) {
        state->maybe[j] =
            (unsigned char)(entry[fields + j] || state->maybe[j]);
        state->definite[j] = entry[j];
    }
}

/* Whether a pattern binds the name SELF anywhere. */
static int pattern_binds_self(const FreyaPattern *pattern) {
    size_t i;
    if (pattern == NULL) {
        return 0;
    }
    if ((pattern->kind == FREYA_PATTERN_BINDING ||
         pattern->kind == FREYA_PATTERN_AT ||
         pattern->kind == FREYA_PATTERN_NAME) &&
        pattern->name != NULL &&
        strcmp(pattern->name, "SELF") == 0) {
        return 1;
    }
    if (pattern_binds_self(pattern->sub)) {
        return 1;
    }
    for (i = 0; i < pattern->fields.count; i++) {
        const FreyaPatternField *field =
            (const FreyaPatternField *)freya_vec_get(
                &pattern->fields, i);
        if (pattern_binds_self(field->pattern)) {
            return 1;
        }
    }
    for (i = 0; i < pattern->elems.count; i++) {
        if (pattern_binds_self(
                *(FreyaPattern *const *)freya_vec_get(
                    &pattern->elems, i))) {
            return 1;
        }
    }
    return 0;
}

typedef struct {
    FreyaChecker *checker;
    const FreyaStructDecl *decl;
    const FreyaStructField *field;
    int reported;
} SelfScan;

static void scan_expr(SelfScan *scan, const FreyaExpr *expr,
                      int shadowed);
static void scan_block(SelfScan *scan, const FreyaVec *body,
                       int shadowed);

static void scan_stmt(SelfScan *scan, const FreyaStmt *stmt,
                      int shadowed) {
    size_t i;
    if (stmt == NULL) {
        return;
    }
    scan_expr(scan, stmt->expr, shadowed);
    scan_expr(scan, stmt->target, shadowed);
    scan_expr(scan, stmt->range_end, shadowed);
    for (i = 0; i < stmt->branches.count; i++) {
        const FreyaBranch *branch =
            (const FreyaBranch *)freya_vec_get(&stmt->branches, i);
        scan_expr(scan, branch->condition, shadowed);
        scan_block(scan, &branch->body, shadowed);
    }
    {
        int body_shadowed = shadowed ||
            (stmt->name != NULL &&
             strcmp(stmt->name, "SELF") == 0 &&
             (stmt->kind == FREYA_STMT_FOR ||
              stmt->kind == FREYA_STMT_USING));
        scan_block(scan, &stmt->body, body_shadowed);
    }
    for (i = 0; i < stmt->arms.count; i++) {
        const FreyaMatchArm *arm =
            (const FreyaMatchArm *)freya_vec_get(&stmt->arms, i);
        int arm_shadowed =
            shadowed || pattern_binds_self(arm->pattern);
        scan_expr(scan, arm->guard, arm_shadowed);
        scan_expr(scan, arm->value, arm_shadowed);
        scan_block(scan, &arm->body, arm_shadowed);
    }
    for (i = 0; i < stmt->select_arms.count; i++) {
        const FreyaSelectArm *arm =
            (const FreyaSelectArm *)freya_vec_get(
                &stmt->select_arms, i);
        int arm_shadowed = shadowed ||
            (arm->binding != NULL &&
             strcmp(arm->binding, "SELF") == 0);
        scan_expr(scan, arm->channel, shadowed);
        scan_expr(scan, arm->value, shadowed);
        scan_block(scan, &arm->body, arm_shadowed);
    }
}

static void scan_block(SelfScan *scan, const FreyaVec *body,
                       int shadowed) {
    size_t i;
    for (i = 0; i < body->count; i++) {
        const FreyaStmt *stmt =
            *(FreyaStmt *const *)freya_vec_get(body, i);
        size_t j;
        scan_stmt(scan, stmt, shadowed);
        if (stmt->kind == FREYA_STMT_VARIABLE &&
            stmt->name != NULL &&
            strcmp(stmt->name, "SELF") == 0) {
            shadowed = 1;
        }
        for (j = 0; j < stmt->bindings.count; j++) {
            const FreyaBinding *binding =
                (const FreyaBinding *)freya_vec_get(
                    &stmt->bindings, j);
            if (binding->name != NULL &&
                strcmp(binding->name, "SELF") == 0) {
                shadowed = 1;
            }
        }
    }
}

static void scan_expr(SelfScan *scan, const FreyaExpr *expr,
                      int shadowed) {
    size_t i;
    if (expr == NULL) {
        return;
    }
    if (!shadowed && !scan->reported &&
        expr->kind == FREYA_EXPR_NAME && expr->text != NULL &&
        strcmp(expr->text, "SELF") == 0) {
        char name_buffer[160];
        scan->reported = 1;
        freya_checker_diag(
            scan->checker, expr->span,
            FREYA_DIAG_CONSTRUCTOR_FIELDS,
            "field initializer for '%s' of '%s' cannot "
            "reference SELF; an initializer is evaluated "
            "before the value exists and may reference only "
            "constants, functions, and imports of the "
            "declaring module",
            scan->field->name,
            display_name(scan->decl->name, name_buffer,
                         sizeof name_buffer));
    }
    scan_expr(scan, expr->left, shadowed);
    scan_expr(scan, expr->right, shadowed);
    for (i = 0; i < expr->args.count; i++) {
        scan_expr(scan,
                  *(FreyaExpr *const *)freya_vec_get(&expr->args, i),
                  shadowed);
    }
    for (i = 0; i < expr->fields.count; i++) {
        const FreyaFieldInit *init =
            (const FreyaFieldInit *)freya_vec_get(&expr->fields, i);
        scan_expr(scan, init->value, shadowed);
    }
    for (i = 0; i < expr->arms.count; i++) {
        const FreyaMatchArm *arm =
            (const FreyaMatchArm *)freya_vec_get(&expr->arms, i);
        int arm_shadowed =
            shadowed || pattern_binds_self(arm->pattern);
        scan_expr(scan, arm->guard, arm_shadowed);
        scan_expr(scan, arm->value, arm_shadowed);
        scan_block(scan, &arm->body, arm_shadowed);
    }
    if (expr->lambda != NULL) {
        int lambda_shadowed = shadowed;
        for (i = 0; i < expr->lambda->params.count; i++) {
            const FreyaParam *param = (const FreyaParam *)freya_vec_get(
                &expr->lambda->params, i);
            if (param->name != NULL &&
                strcmp(param->name, "SELF") == 0) {
                lambda_shadowed = 1;
            }
            scan_expr(scan, param->default_value, shadowed);
        }
        scan_block(scan, &expr->lambda->body, lambda_shadowed);
    }
}

/* Checks every field initializer once, in the declaring
   module and type-parameter scope, after overload validation
   and before function bodies: construction sites and
   constructor bodies need only the presence of an
   initializer, never its checked form. */
void freya_checker_check_field_initializers(FreyaChecker *checker) {
    size_t i;
    size_t j;
    for (i = 0; i < checker->program->structs.count; i++) {
        FreyaStructDecl *decl = (FreyaStructDecl *)freya_vec_get(
            &checker->program->structs, i);
        int has_initializer = 0;
        for (j = 0; j < decl->fields.count; j++) {
            const FreyaStructField *field =
                (const FreyaStructField *)freya_vec_get(
                    &decl->fields, j);
            if (field->initializer != NULL) {
                has_initializer = 1;
            }
        }
        if (!has_initializer || decl->is_builtin) {
            continue;
        }
        checker->diags->current_file = decl->file;
        checker->type_params = &decl->type_params;
        checker->extra_type_params = NULL;
        checker->current_class_name =
            decl->is_class ? decl->name : NULL;
        checker->current_is_constructor = 0;
        checker->constructor = NULL;
        checker->current_file = decl->file;
        checker->current_package = decl->package_root;
        checker->current_module = decl->module_name;
        checker->in_stdlib_module = decl->in_stdlib_module;
        checker->in_async = 0;
        checker->in_unsafe = 0;
        checker->return_type = NULL;
        checker->return_is_reference = 0;
        checker->yield_type = NULL;
        checker->function_name = decl->name;
        checker->loop_depth = 0;
        checker->scope_depth = 0;
        freya_checker_symbols_truncate(checker, 0);
        for (j = 0; j < decl->fields.count; j++) {
            FreyaStructField *field =
                (FreyaStructField *)freya_vec_get(&decl->fields, j);
            SelfScan scan;
            if (field->initializer == NULL) {
                continue;
            }
            scan.checker = checker;
            scan.decl = decl;
            scan.field = field;
            scan.reported = 0;
            scan_expr(&scan, field->initializer, 0);
            if (field->is_reference) {
                freya_checker_reference_kind_allowed(
                    checker, field->type, field->span,
                    "a reference field");
                freya_checker_check_reference_expr(
                    checker, field->initializer, field->type, 1,
                    "a reference field initializer");
            } else {
                FreyaType *actual = freya_checker_check_expr(
                    checker, field->initializer, field->type);
                freya_checker_expect_type(
                    checker, field->initializer->span, field->type,
                    actual, "field initializer type mismatch");
            }
        }
    }
    checker->current_class_name = NULL;
    checker->current_module = NULL;
    checker->in_stdlib_module = 0;
}
