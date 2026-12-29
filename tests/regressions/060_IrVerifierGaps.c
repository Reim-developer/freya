#include "unity.h"
#include "../test_util.h"

#include <string.h>

#include "freya/ir.h"

/* Regression: the IR verifier walked only functions, implement_blocks,
   traits, and constants, and within expressions only the
   qualifier, type, variant, and std-id invariants.
   Struct, enum, and alias declarations, bounds, captures,
   bindings, parallel argument vectors, dynamic vtables, id
   ranges, and host or extern shape reached the compiler
   unchecked, so a lowering bug in any of them became
   undefined behavior instead of a diagnostic. */

static FreyaSpan span(void) { return freya_span_make(0, 0, 1, 1); }

static FreyaIrFunction base_function(FreyaArena *arena) {
    FreyaIrFunction function;
    memset(&function, 0, sizeof function);
    function.name = "main";
    function.span = span();
    function.has_body = 1;
    function.return_type =
        freya_ir_type_new(arena, FREYA_TYPE_VOID, span());
    freya_vec_init(&function.type_params,
                   sizeof(FreyaIrTypeParam));
    freya_vec_init(&function.params, sizeof(FreyaIrParam));
    freya_vec_init(&function.captures, sizeof(FreyaIrCapture));
    freya_vec_init(&function.body, sizeof(FreyaIrStmt *));
    return function;
}

static FreyaIrExpr *typed_expr(FreyaArena *arena,
                               FreyaExprKind kind) {
    FreyaIrExpr *expr = freya_ir_expr_new(arena, kind, span());
    expr->type = freya_ir_type_new(arena, FREYA_TYPE_INTEGER, span());
    return expr;
}

static void push_expr_stmt(FreyaArena *arena,
                           FreyaIrFunction *function,
                           FreyaIrExpr *expr) {
    FreyaIrStmt *stmt =
        freya_ir_stmt_new(arena, FREYA_STMT_EXPR, span());
    stmt->expr = expr;
    FREYA_VEC_PUSH(arena, &function->body, FreyaIrStmt *, stmt);
}

static int verify(FreyaArena *arena, FreyaIrProgram *program,
                  const char *needle) {
    FreyaDiagList diags;
    size_t i;
    freya_diag_init(&diags);
    if (freya_ir_verify(arena, program, &diags)) {
        return 0;
    }
    for (i = 0; i < diags.items.count; i++) {
        FreyaDiag *diag =
            (FreyaDiag *)freya_vec_get(&diags.items, i);
        if (strstr(diag->message, needle) != NULL) {
            return 1;
        }
    }
    return 0;
}

#define EXPECT_REJECTED(program, needle)                              \
    TEST_ASSERT_TRUE_MESSAGE(verify(arena, &(program), (needle)),    \
                             needle)

void test_regression_060_ir_verifier_gaps(void) {
    FreyaArena *arena = freya_arena_new();

    /* A struct field carrying a reference type. */
    {
        FreyaIrProgram program;
        FreyaIrStructDecl decl;
        FreyaIrStructField field;
        freya_ir_program_init(&program);
        memset(&decl, 0, sizeof decl);
        decl.name = "Point";
        decl.span = span();
        freya_vec_init(&decl.type_params,
                       sizeof(FreyaIrTypeParam));
        freya_vec_init(&decl.fields, sizeof(FreyaIrStructField));
        memset(&field, 0, sizeof field);
        field.name = "x";
        field.span = span();
        field.type =
            freya_ir_type_new(arena, FREYA_TYPE_REFERENCE, span());
        FREYA_VEC_PUSH(arena, &decl.fields, FreyaIrStructField,
                       field);
        FREYA_VEC_PUSH(arena, &program.structs, FreyaIrStructDecl,
                       decl);
        EXPECT_REJECTED(program, "reference is a binding property");
    }
    /* An enum payload with an unresolved qualifier, and an
       alias with no type. */
    {
        FreyaIrProgram program;
        FreyaIrEnumDecl decl;
        FreyaIrEnumVariant variant;
        FreyaIrAliasDecl alias;
        freya_ir_program_init(&program);
        memset(&decl, 0, sizeof decl);
        decl.name = "Shape";
        decl.span = span();
        freya_vec_init(&decl.type_params,
                       sizeof(FreyaIrTypeParam));
        freya_vec_init(&decl.variants, sizeof(FreyaIrEnumVariant));
        memset(&variant, 0, sizeof variant);
        variant.name = "Circle";
        variant.span = span();
        variant.payload =
            freya_ir_type_new(arena, FREYA_TYPE_FLOAT, span());
        variant.payload->module_alias = "math";
        FREYA_VEC_PUSH(arena, &decl.variants, FreyaIrEnumVariant,
                       variant);
        FREYA_VEC_PUSH(arena, &program.enums, FreyaIrEnumDecl,
                       decl);
        memset(&alias, 0, sizeof alias);
        alias.name = "Meters";
        alias.span = span();
        FREYA_VEC_PUSH(arena, &program.aliases, FreyaIrAliasDecl,
                       alias);
        EXPECT_REJECTED(program, "unresolved module qualifier");
        EXPECT_REJECTED(program, "alias declaration");
    }
    /* Parallel vectors out of step, an empty dynamic vtable, and
       an out-of-range core method id. */
    {
        FreyaIrProgram program;
        FreyaIrFunction function = base_function(arena);
        FreyaIrExpr *interp =
            typed_expr(arena, FREYA_EXPR_INTERPOLATE);
        FreyaIrExpr *call = typed_expr(arena, FREYA_EXPR_CALL);
        FreyaIrExpr *coerce =
            typed_expr(arena, FREYA_EXPR_DYNAMIC_COERCE);
        FreyaIrExpr *method =
            typed_expr(arena, FREYA_EXPR_METHOD_CALL);
        FreyaIrInterpPart part;
        memset(&part, 0, sizeof part);
        part.text = "x";
        part.length = 1;
        FREYA_VEC_PUSH(arena, &interp->interp_parts,
                       FreyaIrInterpPart, part);
        FREYA_VEC_PUSH(arena, &interp->args, FreyaIrExpr *,
                       typed_expr(arena, FREYA_EXPR_INTEGER));
        call->pack_variadic = 1;
        call->variadic_count = 3;
        method->core_method = 9999;
        push_expr_stmt(arena, &function, interp);
        push_expr_stmt(arena, &function, call);
        push_expr_stmt(arena, &function, coerce);
        push_expr_stmt(arena, &function, method);
        freya_ir_program_init(&program);
        FREYA_VEC_PUSH(arena, &program.functions, FreyaIrFunction,
                       function);
        EXPECT_REJECTED(program, "interpolation parts");
        EXPECT_REJECTED(program, "variadic pack");
        EXPECT_REJECTED(program, "empty vtable");
        EXPECT_REJECTED(program, "core method id");
    }
    /* An unresolved name pattern and a capture with no type. */
    {
        FreyaIrProgram program;
        FreyaIrFunction function = base_function(arena);
        FreyaIrExpr *match = typed_expr(arena, FREYA_EXPR_MATCH);
        FreyaIrMatchArm arm;
        FreyaIrCapture capture;
        memset(&arm, 0, sizeof arm);
        arm.pattern =
            freya_ir_pattern_new(arena, FREYA_PATTERN_NAME, span());
        arm.pattern->name = "value";
        arm.pattern->type =
            freya_ir_type_new(arena, FREYA_TYPE_INTEGER, span());
        arm.span = span();
        freya_vec_init(&arm.body, sizeof(FreyaIrStmt *));
        FREYA_VEC_PUSH(arena, &match->arms, FreyaIrMatchArm, arm);
        memset(&capture, 0, sizeof capture);
        capture.name = "x";
        FREYA_VEC_PUSH(arena, &match->captures, FreyaIrCapture,
                       capture);
        push_expr_stmt(arena, &function, match);
        freya_ir_program_init(&program);
        FREYA_VEC_PUSH(arena, &program.functions, FreyaIrFunction,
                       function);
        EXPECT_REJECTED(program, "unresolved name pattern");
        EXPECT_REJECTED(program, "capture has no name or type");
    }
    /* Host and extern shape: both at once, a duplicate host
       index, and a variadic parameter that is not last. */
    {
        FreyaIrProgram program;
        FreyaIrFunction first = base_function(arena);
        FreyaIrFunction second = base_function(arena);
        FreyaIrParam variadic;
        FreyaIrParam plain;
        first.name = "host_a";
        first.has_body = 0;
        first.is_native = 1;
        first.is_foreign = 1;
        first.native_index = 0;
        second.name = "host_b";
        second.has_body = 0;
        second.is_native = 1;
        second.native_index = 0;
        memset(&variadic, 0, sizeof variadic);
        variadic.name = "rest";
        variadic.span = span();
        variadic.type =
            freya_ir_type_new(arena, FREYA_TYPE_INTEGER, span());
        variadic.is_variadic = 1;
        memset(&plain, 0, sizeof plain);
        plain.name = "x";
        plain.span = span();
        plain.type = variadic.type;
        FREYA_VEC_PUSH(arena, &second.params, FreyaIrParam,
                       variadic);
        FREYA_VEC_PUSH(arena, &second.params, FreyaIrParam, plain);
        freya_ir_program_init(&program);
        FREYA_VEC_PUSH(arena, &program.functions, FreyaIrFunction,
                       first);
        FREYA_VEC_PUSH(arena, &program.functions, FreyaIrFunction,
                       second);
        EXPECT_REJECTED(program, "both native and foreign");
        EXPECT_REJECTED(program, "duplicate native function index");
        EXPECT_REJECTED(program, "variadic parameter is not last");
    }
    /* A map type with one argument and a bound carrying an
       unresolved qualifier. */
    {
        FreyaIrProgram program;
        FreyaIrFunction function = base_function(arena);
        FreyaIrTypeParam param;
        FreyaIrBound bound;
        FreyaIrType *map =
            freya_ir_type_new(arena, FREYA_TYPE_MAP, span());
        FreyaIrType *key =
            freya_ir_type_new(arena, FREYA_TYPE_STRING, span());
        FREYA_VEC_PUSH(arena, &map->type_args, FreyaIrType *, key);
        memset(&param, 0, sizeof param);
        param.name = "T";
        param.span = span();
        freya_vec_init(&param.bounds, sizeof(FreyaIrBound));
        memset(&bound, 0, sizeof bound);
        bound.trait_name = "Show";
        bound.module_alias = "std";
        bound.span = span();
        freya_vec_init(&bound.type_args, sizeof(FreyaIrType *));
        FREYA_VEC_PUSH(arena, &param.bounds, FreyaIrBound, bound);
        FREYA_VEC_PUSH(arena, &function.type_params,
                       FreyaIrTypeParam, param);
        function.return_type = map;
        freya_ir_program_init(&program);
        FREYA_VEC_PUSH(arena, &program.functions, FreyaIrFunction,
                       function);
        EXPECT_REJECTED(program, "wrong argument count");
        EXPECT_REJECTED(program, "unresolved module qualifier");
    }
    freya_arena_free(arena);
}
