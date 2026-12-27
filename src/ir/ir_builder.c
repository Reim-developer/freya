#include "freya/ir.h"

#include <string.h>

/* Typed IR construction. Every node starts zeroed with its
   vec fields initialized and its sentinel fields set, so the
   lowering and any future IR producer cannot forget either. */

static void *ir_alloc(FreyaArena *arena, size_t size) {
    void *node = freya_arena_alloc(arena, size);
    memset(node, 0, size);
    return node;
}

FreyaIrType *freya_ir_type_new(FreyaArena *arena, FreyaTypeKind kind,
                               FreyaSpan span) {
    FreyaIrType *type =
        (FreyaIrType *)ir_alloc(arena, sizeof *type);
    type->kind = kind;
    type->span = span;
    freya_vec_init(&type->type_args, sizeof(FreyaIrType *));
    freya_vec_init(&type->params, sizeof(FreyaIrType *));
    return type;
}

FreyaIrExpr *freya_ir_expr_new(FreyaArena *arena, FreyaExprKind kind,
                               FreyaSpan span) {
    FreyaIrExpr *expr =
        (FreyaIrExpr *)ir_alloc(arena, sizeof *expr);
    expr->kind = kind;
    expr->span = span;
    expr->core_method = -1;
    expr->variant_index = (size_t)-1;
    freya_vec_init(&expr->type_args, sizeof(FreyaIrType *));
    freya_vec_init(&expr->args, sizeof(FreyaIrExpr *));
    freya_vec_init(&expr->fields, sizeof(FreyaIrFieldInit));
    freya_vec_init(&expr->arms, sizeof(FreyaIrMatchArm));
    freya_vec_init(&expr->captures, sizeof(FreyaIrCapture));
    freya_vec_init(&expr->arg_names, sizeof(const char *));
    freya_vec_init(&expr->interp_parts, sizeof(FreyaIrInterpPart));
    freya_vec_init(&expr->dynamic_vtable, sizeof(FreyaIrDynamicVtableEntry));
    return expr;
}

FreyaIrStmt *freya_ir_stmt_new(FreyaArena *arena, FreyaStmtKind kind,
                               FreyaSpan span) {
    FreyaIrStmt *stmt =
        (FreyaIrStmt *)ir_alloc(arena, sizeof *stmt);
    stmt->kind = kind;
    stmt->span = span;
    freya_vec_init(&stmt->branches, sizeof(FreyaIrBranch));
    freya_vec_init(&stmt->body, sizeof(FreyaIrStmt *));
    freya_vec_init(&stmt->arms, sizeof(FreyaIrMatchArm));
    freya_vec_init(&stmt->select_arms, sizeof(FreyaIrSelectArm));
    freya_vec_init(&stmt->type_args, sizeof(FreyaIrType *));
    freya_vec_init(&stmt->bindings, sizeof(FreyaIrBinding));
    return stmt;
}

FreyaIrPattern *freya_ir_pattern_new(FreyaArena *arena,
                                     FreyaPatternKind kind,
                                     FreyaSpan span) {
    FreyaIrPattern *pattern =
        (FreyaIrPattern *)ir_alloc(arena, sizeof *pattern);
    pattern->kind = kind;
    pattern->span = span;
    pattern->variant_index = (size_t)-1;
    freya_vec_init(&pattern->fields, sizeof(FreyaIrPatternField));
    freya_vec_init(&pattern->elems, sizeof(FreyaIrPattern *));
    return pattern;
}

void freya_ir_program_init(FreyaIrProgram *program) {
    memset(program, 0, sizeof *program);
    freya_vec_init(&program->functions, sizeof(FreyaIrFunction));
    freya_vec_init(&program->structs, sizeof(FreyaIrStructDecl));
    freya_vec_init(&program->enums, sizeof(FreyaIrEnumDecl));
    freya_vec_init(&program->implement_blocks, sizeof(FreyaIrImplementDecl));
    freya_vec_init(&program->traits, sizeof(FreyaIrTraitDecl));
    freya_vec_init(&program->aliases, sizeof(FreyaIrAliasDecl));
    freya_vec_init(&program->constants, sizeof(FreyaIrConstantDecl));
}
