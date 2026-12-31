#include "freya/ir.h"

#include <string.h>

/* Deterministic IR dump for freya disasm --ir: declarations
   in program order, bodies as indented node trees with the
   checked type of every expression. The format is a reading
   aid, not a serialization: it carries no addresses and no
   hash-order iteration, so two runs of one program print
   byte-identical text. */

static const char *const EXPR_KIND_NAMES[] = {
    "integer", "float", "boolean", "string", "name", "unary", "binary",
    "call", "index", "field", "array", "structure", "conditional",
    "slice", "range", "variant", "match", "method_call",
    "lambda", "function_ref", "tuple", "try", "interpolate",
    "collection", "dynamic_coerce", "await", "unsafe", "convert",
};

static const char *const STMT_KIND_NAMES[] = {
    "variable", "assign", "expr", "if", "while", "for",
    "break", "continue", "return", "match", "yield", "defer",
    "using", "select", "do_nothing",
};

static void print_indent(FILE *out, int depth) {
    int i;
    for (i = 0; i < depth; i++) {
        fputs("  ", out);
    }
}

static void print_expr(FILE *out, const FreyaIrExpr *expr, int depth);
static void print_stmt(FILE *out, const FreyaIrStmt *stmt, int depth);
static void print_function(FILE *out,
                           const FreyaIrFunction *function);

static void print_expr(FILE *out, const FreyaIrExpr *expr, int depth) {
    char type_buffer[256];
    size_t i;
    if (expr == NULL) {
        return;
    }
    print_indent(out, depth);
    fprintf(out, "%s", EXPR_KIND_NAMES[expr->kind]);
    if (expr->text != NULL &&
        (expr->kind == FREYA_EXPR_NAME ||
         expr->kind == FREYA_EXPR_FIELD ||
         expr->kind == FREYA_EXPR_CONSTRUCTION ||
         expr->kind == FREYA_EXPR_ENUM_VARIANT ||
         expr->kind == FREYA_EXPR_FUNCTION_REF ||
         expr->kind == FREYA_EXPR_METHOD_CALL)) {
        fprintf(out, " %s", expr->text);
    }
    if (expr->resolved_name != NULL) {
        fprintf(out, " resolved=%s", expr->resolved_name);
    }
    if (expr->std_id != FREYA_STD_NONE) {
        fprintf(out, " std_id=%d", (int)expr->std_id);
    }
    if (expr->core_method >= 0) {
        fprintf(out, " core_method=%d", expr->core_method);
    }
    if (expr->is_reference_context) {
        fputs(expr->reference_wrap ? " reference-wrap"
                                   : " reference",
              out);
    }
    if (expr->is_reference_result) {
        fputs(" reference-result", out);
    }
    if (expr->identity_equality) {
        fputs(" identity", out);
    }
    if (expr->receiver_is_reference_self) {
        fputs(" reference-self", out);
    } else if (expr->receiver_is_reference) {
        fputs(" reference-receiver", out);
    }
    if (expr->receiver_is_place) {
        fputs(" place-receiver", out);
    }
    if (expr->type != NULL) {
        fprintf(out, " : %s",
                freya_ir_type_name(expr->type, type_buffer,
                                   sizeof type_buffer));
    }
    fputc('\n', out);
    print_expr(out, expr->left, depth + 1);
    print_expr(out, expr->right, depth + 1);
    for (i = 0; i < expr->args.count; i++) {
        print_expr(out,
                   *(FreyaIrExpr *const *)freya_vec_get(&expr->args, i),
                   depth + 1);
    }
    for (i = 0; i < expr->fields.count; i++) {
        const FreyaIrFieldInit *field =
            (const FreyaIrFieldInit *)freya_vec_get(&expr->fields, i);
        print_expr(out, field->value, depth + 1);
    }
    for (i = 0; i < expr->arms.count; i++) {
        const FreyaIrMatchArm *arm =
            (const FreyaIrMatchArm *)freya_vec_get(&expr->arms, i);
        size_t j;
        print_expr(out, arm->guard, depth + 1);
        print_expr(out, arm->value, depth + 1);
        for (j = 0; j < arm->body.count; j++) {
            print_stmt(out,
                       *(FreyaIrStmt *const *)freya_vec_get(
                           &arm->body, j),
                       depth + 1);
        }
    }
    if (expr->lambda != NULL) {
        print_function(out, expr->lambda);
    }
}

static void print_stmt(FILE *out, const FreyaIrStmt *stmt, int depth) {
    size_t i;
    if (stmt == NULL) {
        return;
    }
    print_indent(out, depth);
    fprintf(out, "%s", STMT_KIND_NAMES[stmt->kind]);
    if (stmt->is_mutable) {
        fputs(" mutable", out);
    }
    if (stmt->is_reference) {
        fputs(" reference", out);
    }
    if (stmt->is_rebind) {
        fputs(" rebind", out);
    }
    if (stmt->name != NULL) {
        fprintf(out, " %s", stmt->name);
    }
    fputc('\n', out);
    print_expr(out, stmt->expr, depth + 1);
    print_expr(out, stmt->target, depth + 1);
    print_expr(out, stmt->range_end, depth + 1);
    for (i = 0; i < stmt->branches.count; i++) {
        const FreyaIrBranch *branch =
            (const FreyaIrBranch *)freya_vec_get(&stmt->branches, i);
        size_t j;
        print_expr(out, branch->condition, depth + 1);
        for (j = 0; j < branch->body.count; j++) {
            print_stmt(out,
                       *(FreyaIrStmt *const *)freya_vec_get(
                           &branch->body, j),
                       depth + 1);
        }
    }
    for (i = 0; i < stmt->body.count; i++) {
        print_stmt(out,
                   *(FreyaIrStmt *const *)freya_vec_get(&stmt->body, i),
                   depth + 1);
    }
    for (i = 0; i < stmt->arms.count; i++) {
        const FreyaIrMatchArm *arm =
            (const FreyaIrMatchArm *)freya_vec_get(&stmt->arms, i);
        size_t j;
        print_expr(out, arm->guard, depth + 1);
        for (j = 0; j < arm->body.count; j++) {
            print_stmt(out,
                       *(FreyaIrStmt *const *)freya_vec_get(
                           &arm->body, j),
                       depth + 1);
        }
    }
    for (i = 0; i < stmt->select_arms.count; i++) {
        const FreyaIrSelectArm *arm =
            (const FreyaIrSelectArm *)freya_vec_get(
                &stmt->select_arms, i);
        size_t j;
        print_indent(out, depth + 1);
        fprintf(out, "CASE %d\n", (int)arm->kind);
        print_expr(out, arm->channel, depth + 2);
        print_expr(out, arm->value, depth + 2);
        for (j = 0; j < arm->body.count; j++) {
            print_stmt(out,
                       *(FreyaIrStmt *const *)freya_vec_get(
                           &arm->body, j),
                       depth + 2);
        }
    }
}

static void print_function(FILE *out,
                           const FreyaIrFunction *function) {
    char type_buffer[256];
    size_t i;
    fprintf(out, "FUNCTION %s(", function->name);
    for (i = 0; i < function->params.count; i++) {
        const FreyaIrParam *param =
            (const FreyaIrParam *)freya_vec_get(&function->params,
                                               i);
        fprintf(out, "%s%s%s%s", i > 0 ? ", " : "",
                param->is_reference
                    ? (param->is_mutable ? "MUTABLE REFERENCE "
                                         : "REFERENCE ")
                    : "",
                param->name,
                param->type != NULL ? ": " : "");
        if (param->type != NULL) {
            fprintf(out, "%s",
                    freya_ir_type_name(param->type, type_buffer,
                                       sizeof type_buffer));
        }
    }
    fputc(')', out);
    if (function->return_type != NULL) {
        fprintf(out, " RETURNS IMMUTABLE VALUE %s%s",
                function->return_is_reference ? "REFERENCE " : "",
                freya_ir_type_name(function->return_type, type_buffer,
                                   sizeof type_buffer));
    }
    fputc('\n', out);
    for (i = 0; i < function->body.count; i++) {
        print_stmt(
            out,
            *(FreyaIrStmt *const *)freya_vec_get(&function->body, i),
            1);
    }
}

void freya_ir_print(const FreyaIrProgram *program, FILE *out) {
    size_t i;
    for (i = 0; i < program->structs.count; i++) {
        const FreyaIrStructDecl *decl =
            (const FreyaIrStructDecl *)freya_vec_get(
                &program->structs, i);
        fprintf(out, "STRUCTURE %s fields=%zu\n", decl->name,
                decl->fields.count);
    }
    for (i = 0; i < program->enums.count; i++) {
        const FreyaIrEnumDecl *decl =
            (const FreyaIrEnumDecl *)freya_vec_get(&program->enums,
                                                   i);
        fprintf(out, "ENUMERATION %s variants=%zu\n", decl->name,
                decl->variants.count);
    }
    for (i = 0; i < program->functions.count; i++) {
        print_function(
            out,
            (const FreyaIrFunction *)freya_vec_get(
                &program->functions, i));
    }
}
