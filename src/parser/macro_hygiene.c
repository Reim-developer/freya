#include "parser/macro_internal.h"

/* Hygiene renaming. Bindings the transcriber introduced (span
   origin == expansion id) are renamed with their uses; a
   call-site binding of the same name shadows the rename in
   its scope. */
typedef struct {
    Expand *expand;
    int origin;
    const char **names;     /* original binding names */
    const char **renamed;   /* replacement names */
    size_t count;
    size_t capacity;
    const char **shadowed;  /* call-site names shadowing a rename */
    size_t shadow_count;
    size_t shadow_capacity;
} Hygiene;

static const char *hygiene_renamed(Hygiene *hygiene,
                                   const char *name) {
    size_t i;
    for (i = 0; i < hygiene->shadow_count; i++) {
        if (strcmp(hygiene->shadowed[i], name) == 0) {
            return NULL;
        }
    }
    for (i = 0; i < hygiene->count; i++) {
        if (strcmp(hygiene->names[i], name) == 0) {
            return hygiene->renamed[i];
        }
    }
    return NULL;
}

static void hygiene_collect(Hygiene *hygiene, const char *name) {
    size_t i;
    char buffer[256];
    if (name == NULL || strcmp(name, "_") == 0) {
        return;
    }
    for (i = 0; i < hygiene->count; i++) {
        if (strcmp(hygiene->names[i], name) == 0) {
            return;
        }
    }
    if (hygiene->count == hygiene->capacity) {
        hygiene->capacity =
            hygiene->capacity == 0 ? 8 : hygiene->capacity * 2;
        hygiene->names = (const char **)realloc(
            (void *)hygiene->names,
            hygiene->capacity * sizeof *hygiene->names);
        hygiene->renamed = (const char **)realloc(
            (void *)hygiene->renamed,
            hygiene->capacity * sizeof *hygiene->renamed);
        if (hygiene->names == NULL || hygiene->renamed == NULL) {
            exit(1);
        }
    }
    snprintf(buffer, sizeof buffer, "$macro$%d$%s", hygiene->origin,
             name);
    hygiene->names[hygiene->count] = name;
    hygiene->renamed[hygiene->count] =
        freya_arena_strdup(hygiene->expand->arena, buffer);
    hygiene->count++;
}

static void hygiene_shadow_push(Hygiene *hygiene, const char *name) {
    if (name == NULL) {
        return;
    }
    if (hygiene->shadow_count == hygiene->shadow_capacity) {
        hygiene->shadow_capacity =
            hygiene->shadow_capacity == 0
                ? 8
                : hygiene->shadow_capacity * 2;
        hygiene->shadowed = (const char **)realloc(
            (void *)hygiene->shadowed,
            hygiene->shadow_capacity * sizeof *hygiene->shadowed);
        if (hygiene->shadowed == NULL) {
            exit(1);
        }
    }
    hygiene->shadowed[hygiene->shadow_count++] = name;
}

static void collect_pattern(Hygiene *hygiene, FreyaPattern *pattern);
static void collect_expr(Hygiene *hygiene, FreyaExpr *expr);
static void collect_stmt(Hygiene *hygiene, FreyaStmt *stmt);
static void collect_stmts(Hygiene *hygiene, FreyaVec *body);

static void collect_pattern(Hygiene *hygiene, FreyaPattern *pattern) {
    size_t i;
    if (pattern == NULL) {
        return;
    }
    if ((pattern->kind == FREYA_PATTERN_BINDING ||
         pattern->kind == FREYA_PATTERN_AT) &&
        pattern->span.macro_origin == hygiene->origin) {
        hygiene_collect(hygiene, pattern->name);
    }
    collect_pattern(hygiene, pattern->sub);
    for (i = 0; i < pattern->fields.count; i++) {
        FreyaPatternField *field = (FreyaPatternField *)freya_vec_get(
            &pattern->fields, i);
        collect_pattern(hygiene, field->pattern);
    }
    for (i = 0; i < pattern->elems.count; i++) {
        collect_pattern(
            hygiene,
            *(FreyaPattern **)freya_vec_get(&pattern->elems, i));
    }
}

static void collect_expr(Hygiene *hygiene, FreyaExpr *expr) {
    size_t i;
    if (expr == NULL) {
        return;
    }
    collect_expr(hygiene, expr->left);
    collect_expr(hygiene, expr->right);
    for (i = 0; i < expr->args.count; i++) {
        collect_expr(hygiene,
                     *(FreyaExpr **)freya_vec_get(&expr->args, i));
    }
    for (i = 0; i < expr->fields.count; i++) {
        FreyaFieldInit *field =
            (FreyaFieldInit *)freya_vec_get(&expr->fields, i);
        collect_expr(hygiene, field->value);
    }
    for (i = 0; i < expr->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&expr->arms, i);
        collect_pattern(hygiene, arm->pattern);
        collect_expr(hygiene, arm->guard);
        collect_expr(hygiene, arm->value);
        collect_stmts(hygiene, &arm->body);
    }
    if (expr->lambda != NULL) {
        for (i = 0; i < expr->lambda->params.count; i++) {
            FreyaParam *param = (FreyaParam *)freya_vec_get(
                &expr->lambda->params, i);
            if (param->span.macro_origin == hygiene->origin) {
                hygiene_collect(hygiene, param->name);
            }
            collect_expr(hygiene, param->default_value);
        }
        collect_stmts(hygiene, &expr->lambda->body);
    }
}

static void collect_stmt(Hygiene *hygiene, FreyaStmt *stmt) {
    size_t i;
    if (stmt == NULL) {
        return;
    }
    if ((stmt->kind == FREYA_STMT_VARIABLE ||
         stmt->kind == FREYA_STMT_FOR) &&
        stmt->span.macro_origin == hygiene->origin) {
        hygiene_collect(hygiene, stmt->name);
    }
    for (i = 0; i < stmt->bindings.count; i++) {
        FreyaBinding *binding =
            (FreyaBinding *)freya_vec_get(&stmt->bindings, i);
        if (binding->span.macro_origin == hygiene->origin) {
            hygiene_collect(hygiene, binding->name);
        }
    }
    collect_expr(hygiene, stmt->expr);
    collect_expr(hygiene, stmt->target);
    collect_expr(hygiene, stmt->range_end);
    for (i = 0; i < stmt->branches.count; i++) {
        FreyaBranch *branch =
            (FreyaBranch *)freya_vec_get(&stmt->branches, i);
        collect_expr(hygiene, branch->condition);
        collect_stmts(hygiene, &branch->body);
    }
    collect_stmts(hygiene, &stmt->body);
    for (i = 0; i < stmt->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&stmt->arms, i);
        collect_pattern(hygiene, arm->pattern);
        collect_expr(hygiene, arm->guard);
        collect_expr(hygiene, arm->value);
        collect_stmts(hygiene, &arm->body);
    }
    for (i = 0; i < stmt->select_arms.count; i++) {
        FreyaSelectArm *arm = (FreyaSelectArm *)freya_vec_get(
            &stmt->select_arms, i);
        if (arm->binding_span.macro_origin == hygiene->origin) {
            hygiene_collect(hygiene, arm->binding);
        }
        collect_expr(hygiene, arm->channel);
        collect_expr(hygiene, arm->value);
        collect_stmts(hygiene, &arm->body);
    }
}

static void collect_stmts(Hygiene *hygiene, FreyaVec *body) {
    size_t i;
    for (i = 0; i < body->count; i++) {
        collect_stmt(hygiene,
                     *(FreyaStmt **)freya_vec_get(body, i));
    }
}

static void rename_pattern(Hygiene *hygiene, FreyaPattern *pattern);
static void rename_expr(Hygiene *hygiene, FreyaExpr *expr);
static void rename_stmt(Hygiene *hygiene, FreyaStmt *stmt);
static void rename_stmts(Hygiene *hygiene, FreyaVec *body);

static void rename_pattern(Hygiene *hygiene, FreyaPattern *pattern) {
    size_t i;
    if (pattern == NULL) {
        return;
    }
    if ((pattern->kind == FREYA_PATTERN_BINDING ||
         pattern->kind == FREYA_PATTERN_AT) &&
        pattern->span.macro_origin == hygiene->origin) {
        const char *renamed =
            hygiene_renamed(hygiene, pattern->name);
        if (renamed != NULL) {
            pattern->name = renamed;
        }
    }
    rename_pattern(hygiene, pattern->sub);
    for (i = 0; i < pattern->fields.count; i++) {
        FreyaPatternField *field = (FreyaPatternField *)freya_vec_get(
            &pattern->fields, i);
        rename_pattern(hygiene, field->pattern);
    }
    for (i = 0; i < pattern->elems.count; i++) {
        rename_pattern(
            hygiene,
            *(FreyaPattern **)freya_vec_get(&pattern->elems, i));
    }
}

/* Pushes shadows for call-site bindings in a pattern. */
static size_t shadow_pattern(Hygiene *hygiene,
                             FreyaPattern *pattern) {
    size_t pushed = 0;
    size_t i;
    if (pattern == NULL) {
        return 0;
    }
    if ((pattern->kind == FREYA_PATTERN_BINDING ||
         pattern->kind == FREYA_PATTERN_AT) &&
        pattern->span.macro_origin != hygiene->origin &&
        pattern->name != NULL) {
        hygiene_shadow_push(hygiene, pattern->name);
        pushed++;
    }
    pushed += shadow_pattern(hygiene, pattern->sub);
    for (i = 0; i < pattern->fields.count; i++) {
        FreyaPatternField *field = (FreyaPatternField *)freya_vec_get(
            &pattern->fields, i);
        pushed += shadow_pattern(hygiene, field->pattern);
    }
    for (i = 0; i < pattern->elems.count; i++) {
        pushed += shadow_pattern(
            hygiene,
            *(FreyaPattern **)freya_vec_get(&pattern->elems, i));
    }
    return pushed;
}

/* Renames macro-introduced identifiers inside a nested macro
   invocation's argument tokens, so a template's typed
   parameter or local can be passed to another macro. */
static void rename_macro_tokens(Hygiene *hygiene,
                                const void *tokens, size_t count) {
    FreyaToken *mutable_tokens = (FreyaToken *)(uintptr_t)tokens;
    size_t i;
    for (i = 0; i < count; i++) {
        if (mutable_tokens[i].kind == FREYA_TOK_IDENT &&
            mutable_tokens[i].span.macro_origin == hygiene->origin &&
            mutable_tokens[i].text != NULL &&
            !(i > 0 && mutable_tokens[i - 1].kind == FREYA_TOK_DOT)) {
            const char *renamed =
                hygiene_renamed(hygiene, mutable_tokens[i].text);
            if (renamed != NULL) {
                mutable_tokens[i].text = renamed;
                mutable_tokens[i].text_length = strlen(renamed);
            }
        }
    }
}

static void rename_expr(Hygiene *hygiene, FreyaExpr *expr) {
    size_t i;
    if (expr == NULL) {
        return;
    }
    if (expr->kind == FREYA_EXPR_MACRO_CALL) {
        rename_macro_tokens(hygiene, expr->macro_tokens,
                            expr->macro_token_count);
    }
    if (expr->kind == FREYA_EXPR_NAME &&
        expr->span.macro_origin == hygiene->origin) {
        const char *renamed = hygiene_renamed(hygiene, expr->text);
        if (renamed != NULL) {
            expr->text = renamed;
        }
    }
    rename_expr(hygiene, expr->left);
    rename_expr(hygiene, expr->right);
    for (i = 0; i < expr->args.count; i++) {
        rename_expr(hygiene,
                    *(FreyaExpr **)freya_vec_get(&expr->args, i));
    }
    for (i = 0; i < expr->fields.count; i++) {
        FreyaFieldInit *field =
            (FreyaFieldInit *)freya_vec_get(&expr->fields, i);
        rename_expr(hygiene, field->value);
    }
    for (i = 0; i < expr->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&expr->arms, i);
        size_t pushed;
        rename_pattern(hygiene, arm->pattern);
        pushed = shadow_pattern(hygiene, arm->pattern);
        rename_expr(hygiene, arm->guard);
        rename_expr(hygiene, arm->value);
        rename_stmts(hygiene, &arm->body);
        hygiene->shadow_count -= pushed;
    }
    if (expr->lambda != NULL) {
        size_t pushed = 0;
        /* A capture-list name is a use of the outer binding,
           so it renames with that binding before parameter
           shadows apply. */
        for (i = 0; i < expr->lambda->declared_captures.count;
             i++) {
            FreyaCaptureDecl *decl =
                (FreyaCaptureDecl *)freya_vec_get(
                    &expr->lambda->declared_captures, i);
            if (decl->span.macro_origin == hygiene->origin) {
                const char *renamed =
                    hygiene_renamed(hygiene, decl->name);
                if (renamed != NULL) {
                    decl->name = renamed;
                }
            }
        }
        for (i = 0; i < expr->lambda->params.count; i++) {
            FreyaParam *param = (FreyaParam *)freya_vec_get(
                &expr->lambda->params, i);
            rename_expr(hygiene, param->default_value);
            if (param->span.macro_origin == hygiene->origin) {
                const char *renamed =
                    hygiene_renamed(hygiene, param->name);
                if (renamed != NULL) {
                    param->name = renamed;
                }
            } else {
                hygiene_shadow_push(hygiene, param->name);
                pushed++;
            }
        }
        rename_stmts(hygiene, &expr->lambda->body);
        hygiene->shadow_count -= pushed;
    }
}

static void rename_stmt(Hygiene *hygiene, FreyaStmt *stmt) {
    size_t i;
    if (stmt == NULL) {
        return;
    }
    if (stmt->kind == FREYA_STMT_MACRO_CALL) {
        rename_macro_tokens(hygiene, stmt->macro_tokens,
                            stmt->macro_token_count);
    }
    rename_expr(hygiene, stmt->expr);
    rename_expr(hygiene, stmt->target);
    rename_expr(hygiene, stmt->range_end);
    if ((stmt->kind == FREYA_STMT_VARIABLE ||
         stmt->kind == FREYA_STMT_FOR) &&
        stmt->span.macro_origin == hygiene->origin &&
        stmt->name != NULL) {
        const char *renamed = hygiene_renamed(hygiene, stmt->name);
        if (renamed != NULL) {
            stmt->name = renamed;
        }
    }
    for (i = 0; i < stmt->bindings.count; i++) {
        FreyaBinding *binding =
            (FreyaBinding *)freya_vec_get(&stmt->bindings, i);
        if (binding->span.macro_origin == hygiene->origin &&
            binding->name != NULL) {
            const char *renamed =
                hygiene_renamed(hygiene, binding->name);
            if (renamed != NULL) {
                binding->name = renamed;
            }
        }
    }
    for (i = 0; i < stmt->branches.count; i++) {
        FreyaBranch *branch =
            (FreyaBranch *)freya_vec_get(&stmt->branches, i);
        rename_expr(hygiene, branch->condition);
        rename_stmts(hygiene, &branch->body);
    }
    if (stmt->kind == FREYA_STMT_FOR &&
        stmt->span.macro_origin != hygiene->origin &&
        stmt->name != NULL) {
        hygiene_shadow_push(hygiene, stmt->name);
        rename_stmts(hygiene, &stmt->body);
        hygiene->shadow_count--;
    } else {
        rename_stmts(hygiene, &stmt->body);
    }
    for (i = 0; i < stmt->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&stmt->arms, i);
        size_t pushed;
        rename_pattern(hygiene, arm->pattern);
        pushed = shadow_pattern(hygiene, arm->pattern);
        rename_expr(hygiene, arm->guard);
        rename_expr(hygiene, arm->value);
        rename_stmts(hygiene, &arm->body);
        hygiene->shadow_count -= pushed;
    }
    for (i = 0; i < stmt->select_arms.count; i++) {
        FreyaSelectArm *arm = (FreyaSelectArm *)freya_vec_get(
            &stmt->select_arms, i);
        int pushed = 0;
        rename_expr(hygiene, arm->channel);
        rename_expr(hygiene, arm->value);
        if (arm->binding != NULL &&
            arm->binding_span.macro_origin == hygiene->origin) {
            const char *renamed =
                hygiene_renamed(hygiene, arm->binding);
            if (renamed != NULL) {
                arm->binding = renamed;
            }
        } else if (arm->binding != NULL) {
            hygiene_shadow_push(hygiene, arm->binding);
            pushed = 1;
        }
        rename_stmts(hygiene, &arm->body);
        hygiene->shadow_count -= pushed;
    }
}

static void rename_stmts(Hygiene *hygiene, FreyaVec *body) {
    size_t i;
    size_t pushed = 0;
    for (i = 0; i < body->count; i++) {
        FreyaStmt *stmt = *(FreyaStmt **)freya_vec_get(body, i);
        size_t j;
        rename_stmt(hygiene, stmt);
        /* A call-site variable shadows the rename for the rest
           of this block. */
        if (stmt->kind == FREYA_STMT_VARIABLE &&
            stmt->span.macro_origin != hygiene->origin &&
            stmt->name != NULL) {
            hygiene_shadow_push(hygiene, stmt->name);
            pushed++;
        }
        for (j = 0; j < stmt->bindings.count; j++) {
            FreyaBinding *binding =
                (FreyaBinding *)freya_vec_get(&stmt->bindings, j);
            if (binding->span.macro_origin != hygiene->origin &&
                binding->name != NULL) {
                hygiene_shadow_push(hygiene, binding->name);
                pushed++;
            }
        }
    }
    hygiene->shadow_count -= pushed;
}

void freya_macro_apply_hygiene(Expand *expand, int origin,
                          FreyaExpr *expr, FreyaVec *body) {
    Hygiene hygiene;
    memset(&hygiene, 0, sizeof hygiene);
    hygiene.expand = expand;
    hygiene.origin = origin;
    if (expr != NULL) {
        collect_expr(&hygiene, expr);
        rename_expr(&hygiene, expr);
    }
    if (body != NULL) {
        collect_stmts(&hygiene, body);
        rename_stmts(&hygiene, body);
    }
    free((void *)hygiene.names);
    free((void *)hygiene.renamed);
    free((void *)hygiene.shadowed);
}


