#include "unity.h"
#include "../test_util.h"

#include <string.h>

#include "freya/ir.h"
#include "freya/loader.h"

/* Regression: the bytecode compiler and the JIT each read
   the checked AST directly, so a resolution rule fixed for
   one could drift in the other. Both now consume one typed
   IR lowered from the checked, monomorphized AST. The
   verifier rejects IR that still
   carries syntax the lowering must have resolved, and the
   printer dump is deterministic. */
static char *print_ir(const FreyaIrProgram *ir) {
    FILE *capture = tmpfile();
    long size;
    char *text;
    TEST_ASSERT_NOT_NULL(capture);
    freya_ir_print(ir, capture);
    fflush(capture);
    size = ftell(capture);
    TEST_ASSERT_TRUE(size > 0);
    rewind(capture);
    text = (char *)malloc((size_t)size + 1);
    TEST_ASSERT_NOT_NULL(text);
    TEST_ASSERT_EQUAL_INT((int)size,
                          (int)fread(text, 1, (size_t)size, capture));
    text[size] = '\0';
    fclose(capture);
    return text;
}

void test_regression_057_ir_lowering_verifier(void) {
    const char *source =
        "FROM std IMPORT math\n"
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE ENUMERATION Shape:\n"
        "\tCircle(float)\n"
        "\tUnit\n"
        "END ENUMERATION Shape\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE p: Point = NEW Point(x: math::gcd(48, 36), y: 2)\n"
        "\tIMMUTABLE VALUE VARIABLE s: Shape = Shape::Circle(1.5)\n"
        "\tprint(p.x)\n"
        "END FUNCTION main\n";
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaProgram program;
    FreyaIrProgram ir;
    char *first;
    char *second;

    freya_diag_init(&diags);
    TEST_ASSERT_EQUAL_INT(
        0, freya_load_program_source(arena, "TEST.frey", source,
                                     strlen(source), &program,
                                     &diags));
    TEST_ASSERT_TRUE(freya_check(arena, &program, &diags));
    TEST_ASSERT_TRUE(
        freya_lower_to_ir(arena, &program, &diags, &ir));
    TEST_ASSERT_TRUE(ir.functions.count > 0);
    TEST_ASSERT_TRUE(ir.structs.count > 0);
    TEST_ASSERT_TRUE(ir.enums.count > 0);

    first = print_ir(&ir);
    second = print_ir(&ir);
    TEST_ASSERT_EQUAL_STRING(first, second);
    TEST_ASSERT_NOT_NULL(strstr(first, "STRUCTURE Point fields=2"));
    TEST_ASSERT_NOT_NULL(strstr(first, "ENUMERATION Shape variants=2"));
    TEST_ASSERT_NOT_NULL(strstr(first, "FUNCTION main() RETURNS IMMUTABLE VALUE void"));
    TEST_ASSERT_NOT_NULL(strstr(first, "resolved="));
    free(first);
    free(second);

    /* Hand-built invalid IR: an out-of-range expression kind,
       an unresolved module qualifier, a missing expression
       type, and a variant with no index must each be rejected
       with a diagnostic. */
    {
        FreyaIrProgram bad;
        FreyaIrFunction function;
        FreyaIrStmt *stmt;
        FreyaSpan span = freya_span_make(0, 0, 1, 1);
        freya_ir_program_init(&bad);
        memset(&function, 0, sizeof function);
        function.name = "main";
        function.span = span;
        function.has_body = 1;
        function.return_type =
            freya_ir_type_new(arena, FREYA_TYPE_VOID, span);
        freya_vec_init(&function.type_params,
                       sizeof(FreyaIrTypeParam));
        freya_vec_init(&function.params, sizeof(FreyaIrParam));
        freya_vec_init(&function.captures, sizeof(FreyaIrCapture));
        freya_vec_init(&function.body, sizeof(FreyaIrStmt *));
        stmt = freya_ir_stmt_new(arena, FREYA_STMT_EXPR, span);
        stmt->expr =
            freya_ir_expr_new(arena,
                              (FreyaExprKind)(FREYA_EXPR_CONVERT + 1),
                              span);
        stmt->expr->module_alias = "math";
        FREYA_VEC_PUSH(arena, &function.body, FreyaIrStmt *, stmt);
        FREYA_VEC_PUSH(arena, &bad.functions, FreyaIrFunction,
                       function);
        freya_diag_init(&diags);
        TEST_ASSERT_FALSE(freya_ir_verify(arena, &bad, &diags));
        TEST_ASSERT_TRUE(diags.items.count >= 3);
    }
    {
        FreyaIrProgram bad;
        FreyaIrFunction function;
        FreyaIrStmt *stmt;
        FreyaSpan span = freya_span_make(0, 0, 1, 1);
        freya_ir_program_init(&bad);
        memset(&function, 0, sizeof function);
        function.name = "main";
        function.span = span;
        function.has_body = 1;
        function.return_type =
            freya_ir_type_new(arena, FREYA_TYPE_VOID, span);
        freya_vec_init(&function.type_params,
                       sizeof(FreyaIrTypeParam));
        freya_vec_init(&function.params, sizeof(FreyaIrParam));
        freya_vec_init(&function.captures, sizeof(FreyaIrCapture));
        freya_vec_init(&function.body, sizeof(FreyaIrStmt *));
        stmt = freya_ir_stmt_new(arena, FREYA_STMT_EXPR, span);
        stmt->expr = freya_ir_expr_new(
            arena, FREYA_EXPR_ENUM_VARIANT, span);
        stmt->expr->type =
            freya_ir_type_new(arena, FREYA_TYPE_ENUM, span);
        FREYA_VEC_PUSH(arena, &function.body, FreyaIrStmt *, stmt);
        FREYA_VEC_PUSH(arena, &bad.functions, FreyaIrFunction,
                       function);
        freya_diag_init(&diags);
        TEST_ASSERT_FALSE(freya_ir_verify(arena, &bad, &diags));
        TEST_ASSERT_TRUE(diags.items.count >= 1);
    }
    freya_arena_free(arena);
}
