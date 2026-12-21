#include "parser/internal.h"

#include <ctype.h>
#include <string.h>

/* Concise mode: an opt-in, symbol-heavy surface syntax enabled
   per file by the header `enable: concise;`. Everything here
   desugars to the ordinary AST (functions, lambdas, method
   calls, match), so the checker, IR, VM, JIT, and C++ codegen
   never know the mode exists and semantics cannot drift.
   Inference is local only: lambda parameters from the expected
   type, let bindings from the initializer, equation parameters
   from patterns or their first constraining use, and return
   types from the body. Anything ambiguous is a diagnostic
   asking for an annotation, never a guess. */

static FreyaType *type_kind(Parser *parser, FreyaTypeKind kind,
                            FreyaSpan span) {
    return freya_parser_new_type(parser, kind, span);
}

static FreyaType *array_of(Parser *parser, FreyaType *elem,
                           FreyaSpan span) {
    FreyaType *type = type_kind(parser, FREYA_TYPE_ARRAY, span);
    type->elem = elem;
    return type;
}

static FreyaType *iterator_of(Parser *parser, FreyaType *elem,
                              FreyaSpan span) {
    FreyaType *type = type_kind(parser, FREYA_TYPE_ITERATOR, span);
    type->elem = elem;
    return type;
}

static FreyaType *named_type(Parser *parser, const char *name,
                             FreyaSpan span) {
    FreyaType *type = type_kind(parser, FREYA_TYPE_STRUCT, span);
    type->struct_name = name;
    return type;
}

static FreyaType *generic_type(Parser *parser, FreyaTypeKind kind,
                               const char *name, FreyaType *a,
                               FreyaType *b, FreyaSpan span) {
    FreyaType *type = type_kind(parser, kind, span);
    type->struct_name = name;
    if (a != NULL) {
        FREYA_VEC_PUSH(parser->arena, &type->type_args, FreyaType *, a);
    }
    if (b != NULL) {
        FREYA_VEC_PUSH(parser->arena, &type->type_args, FreyaType *, b);
    }
    return type;
}

static FreyaType *fn_type(Parser *parser, FreyaType *param,
                          FreyaType *result, FreyaSpan span) {
    FreyaType *type = type_kind(parser, FREYA_TYPE_FUNCTION, span);
    if (param != NULL) {
        FREYA_VEC_PUSH(parser->arena, &type->params, FreyaType *, param);
    }
    type->return_type = result;
    return type;
}

static FreyaExpr *name_expr(Parser *parser, const char *name,
                            FreyaSpan span) {
    FreyaExpr *expr =
        freya_parser_new_expr(parser, FREYA_EXPR_NAME, span);
    expr->text = name;
    return expr;
}

static FreyaExpr *int_expr(Parser *parser, int64_t value,
                           FreyaSpan span) {
    FreyaExpr *expr =
        freya_parser_new_expr(parser, FREYA_EXPR_INT, span);
    expr->int_value = value;
    expr->literal_kind = FREYA_TYPE_INT;
    return expr;
}

static FreyaExpr *binary_expr(Parser *parser, FreyaOp op,
                              FreyaExpr *left, FreyaExpr *right,
                              FreyaSpan span) {
    FreyaExpr *expr =
        freya_parser_new_expr(parser, FREYA_EXPR_BINARY, span);
    expr->op = op;
    expr->left = left;
    expr->right = right;
    return expr;
}

static FreyaExpr *call_expr(Parser *parser, FreyaExpr *callee,
                            FreyaVec *args, FreyaSpan span) {
    FreyaExpr *expr =
        freya_parser_new_expr(parser, FREYA_EXPR_CALL, span);
    size_t i;
    expr->left = callee;
    expr->concise_application = 1;
    for (i = 0; i < args->count; i++) {
        FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                       *(FreyaExpr **)freya_vec_get(args, i));
        FREYA_VEC_PUSH(parser->arena, &expr->arg_names, const char *,
                       NULL);
    }
    return expr;
}

static FreyaExpr *method_expr(Parser *parser, FreyaExpr *receiver,
                              const char *name, FreyaExpr *arg,
                              FreyaSpan span) {
    FreyaExpr *expr =
        freya_parser_new_expr(parser, FREYA_EXPR_METHOD_CALL, span);
    expr->left = receiver;
    expr->text = name;
    if (arg != NULL) {
        FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *, arg);
        FREYA_VEC_PUSH(parser->arena, &expr->arg_names, const char *,
                       NULL);
    }
    return expr;
}

/* One-parameter lambda with an inferred return type. A NULL
   param_type is filled from the expected type by the checker. */
static FreyaExpr *lambda_expr(Parser *parser, const char *param_name,
                              FreyaType *param_type, FreyaExpr *body,
                              FreyaSpan span) {
    FreyaExpr *expr =
        freya_parser_new_expr(parser, FREYA_EXPR_LAMBDA, span);
    FreyaFunction *function =
        (FreyaFunction *)freya_arena_alloc(parser->arena,
                                          sizeof *function);
    FreyaParam param;
    FreyaStmt *stmt;
    memset(function, 0, sizeof *function);
    function->name = "<lambda>";
    function->span = span;
    function->is_lambda = 1;
    function->has_body = 1;
    function->return_inferred = 1;
    function->return_type =
        type_kind(parser, FREYA_TYPE_ERROR, span);
    freya_vec_init(&function->type_params, sizeof(FreyaTypeParam));
    freya_vec_init(&function->params, sizeof(FreyaParam));
    freya_vec_init(&function->captures, sizeof(FreyaCapture));
    freya_vec_init(&function->body, sizeof(FreyaStmt *));
    memset(&param, 0, sizeof param);
    param.name = param_name;
    param.span = span;
    param.type = param_type;
    param.is_inferred = param_type == NULL;
    FREYA_VEC_PUSH(parser->arena, &function->params, FreyaParam,
                   param);
    stmt = freya_parser_new_stmt(parser, FREYA_STMT_RETURN, span);
    stmt->expr = body;
    FREYA_VEC_PUSH(parser->arena, &function->body, FreyaStmt *, stmt);
    expr->lambda = function;
    return expr;
}

/* Two-parameter lambda for operator sections: (+). */
static FreyaExpr *lambda2_expr(Parser *parser, FreyaExpr *body,
                               FreyaSpan span) {
    FreyaExpr *expr =
        freya_parser_new_expr(parser, FREYA_EXPR_LAMBDA, span);
    FreyaFunction *function = (FreyaFunction *)freya_arena_alloc(
        parser->arena, sizeof *function);
    FreyaStmt *stmt;
    const char *names[2] = {"$x", "$y"};
    size_t i;
    memset(function, 0, sizeof *function);
    function->name = "<lambda>";
    function->span = span;
    function->is_lambda = 1;
    function->has_body = 1;
    function->return_inferred = 1;
    function->return_type = type_kind(parser, FREYA_TYPE_ERROR, span);
    freya_vec_init(&function->type_params, sizeof(FreyaTypeParam));
    freya_vec_init(&function->params, sizeof(FreyaParam));
    freya_vec_init(&function->captures, sizeof(FreyaCapture));
    freya_vec_init(&function->body, sizeof(FreyaStmt *));
    for (i = 0; i < 2; i++) {
        FreyaParam param;
        memset(&param, 0, sizeof param);
        param.name = names[i];
        param.span = span;
        param.is_inferred = 1;
        FREYA_VEC_PUSH(parser->arena, &function->params,
                       FreyaParam, param);
    }
    stmt = freya_parser_new_stmt(parser, FREYA_STMT_RETURN, span);
    stmt->expr = body;
    FREYA_VEC_PUSH(parser->arena, &function->body, FreyaStmt *,
                   stmt);
    expr->lambda = function;
    return expr;
}

static int is_prelude_name(const char *name) {
    static const char *const NAMES[] = {
        "map", "filter", "fold", "sum", "collect",
        "count", "even", "odd",
    };
    size_t i;
    for (i = 0; i < sizeof NAMES / sizeof NAMES[0]; i++) {
        if (strcmp(name, NAMES[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

/* Element type a closure argument pins down, or int by
   defaulting (the concise prelude is numeric-first; other
   element types use the explicit method form). */
static FreyaType *closure_elem(Parser *parser, FreyaExpr *closure,
                               FreyaSpan span) {
    if (closure->kind == FREYA_EXPR_LAMBDA &&
        closure->lambda->params.count == 1) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&closure->lambda->params, 0);
        if (param->type != NULL) {
            return param->type;
        }
    }
    return type_kind(parser, FREYA_TYPE_INT, span);
}

static FreyaExpr *apply_one(Parser *parser, FreyaExpr *callee,
                            FreyaExpr *arg) {
    FreyaVec args;
    freya_vec_init(&args, sizeof(FreyaExpr *));
    FREYA_VEC_PUSH(parser->arena, &args, FreyaExpr *, arg);
    return freya_parser_concise_apply(parser, callee, &args);
}

/* Juxtaposition application with the concise prelude:
   map f xs is xs.map(f), map f is a partial application,
   Point 3 4 is Point::new(3, 4), Some x is Some(x), and any
   other callee is an ordinary call the checker may curry. */
FreyaExpr *freya_parser_concise_apply(Parser *parser,
                                     FreyaExpr *callee,
                                     FreyaVec *args) {
    FreyaSpan span = callee->span;
    size_t i;
    if (callee->kind == FREYA_EXPR_NAME && callee->text != NULL &&
        (strcmp(callee->text, "map") == 0 ||
         strcmp(callee->text, "filter") == 0)) {
        const char *method = callee->text;
        FreyaExpr *closure;
        FreyaExpr *result;
        if (args->count == 0) {
            return callee;
        }
        closure = *(FreyaExpr **)freya_vec_get(args, 0);
        if (args->count == 1) {
            FreyaType *elem = closure_elem(parser, closure, span);
            result = lambda_expr(
                parser, "$xs", array_of(parser, elem, span),
                method_expr(parser, name_expr(parser, "$xs", span),
                            method, closure, span),
                span);
            return result;
        }
        result = method_expr(parser,
                             *(FreyaExpr **)freya_vec_get(args, 1),
                             method, closure, span);
        for (i = 2; i < args->count; i++) {
            result = apply_one(parser, result,
                               *(FreyaExpr **)freya_vec_get(args, i));
        }
        return result;
    }
    if (callee->kind == FREYA_EXPR_NAME && callee->text != NULL &&
        strcmp(callee->text, "fold") == 0) {
        FreyaExpr *result;
        if (args->count == 0) {
            return callee;
        }
        if (args->count < 3) {
            /* fold f init: a partial application over the
               iterable, with the accumulator type taken from
               the initial value when it is a literal. */
            FreyaExpr *closure =
                *(FreyaExpr **)freya_vec_get(args, 0);
            FreyaExpr *init = args->count == 2
                                  ? *(FreyaExpr **)freya_vec_get(
                                        args, 1)
                                  : int_expr(parser, 0, span);
            FreyaExpr *call = method_expr(
                parser, name_expr(parser, "$xs", span), "fold", init,
                span);
            FREYA_VEC_PUSH(parser->arena, &call->args, FreyaExpr *,
                           closure);
            FREYA_VEC_PUSH(parser->arena, &call->arg_names,
                           const char *, NULL);
            result = lambda_expr(
                parser, "$xs",
                array_of(parser, type_kind(parser, FREYA_TYPE_INT,
                                           span),
                         span),
                call, span);
            return result;
        }
        result = method_expr(parser,
                             *(FreyaExpr **)freya_vec_get(args, 2),
                             "fold",
                             *(FreyaExpr **)freya_vec_get(args, 1),
                             span);
        FREYA_VEC_PUSH(parser->arena, &result->args, FreyaExpr *,
                       *(FreyaExpr **)freya_vec_get(args, 0));
        FREYA_VEC_PUSH(parser->arena, &result->arg_names,
                       const char *, NULL);
        for (i = 3; i < args->count; i++) {
            result = apply_one(parser, result,
                               *(FreyaExpr **)freya_vec_get(args, i));
        }
        return result;
    }
    if (callee->kind == FREYA_EXPR_NAME && callee->text != NULL &&
        isupper((unsigned char)callee->text[0])) {
        FreyaExpr *expr = freya_parser_new_expr(
            parser, FREYA_EXPR_ENUM_VARIANT, span);
        expr->resolved_name = callee->text;
        expr->text = "new";
        expr->qualified_call = 1;
        for (i = 0; i < args->count; i++) {
            FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                           *(FreyaExpr **)freya_vec_get(args, i));
            FREYA_VEC_PUSH(parser->arena, &expr->arg_names,
                           const char *, NULL);
        }
        return expr;
    }
    if (callee->kind == FREYA_EXPR_ENUM_VARIANT) {
        callee->concise_application = 1;
        for (i = 0; i < args->count; i++) {
            FREYA_VEC_PUSH(parser->arena, &callee->args, FreyaExpr *,
                           *(FreyaExpr **)freya_vec_get(args, i));
            FREYA_VEC_PUSH(parser->arena, &callee->arg_names,
                           const char *, NULL);
        }
        return callee;
    }
    if (callee->kind == FREYA_EXPR_LAMBDA && args->count >= 1 &&
        callee->lambda->params.count == 1 &&
        callee->lambda->body.count == 1) {
        /* Prelude partials are lambdas over $xs whose body is
           a method call on $xs. Beta-reduce so the receiver
           may be an array, a range, or an Iterator: that is
           what lets map f >> filter p >> sum compose, where
           each stage feeds an Iterator to the next. */
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&callee->lambda->params, 0);
        FreyaStmt *stmt = *(FreyaStmt **)freya_vec_get(
            &callee->lambda->body, 0);
        if (strcmp(param->name, "$xs") == 0 &&
            stmt->kind == FREYA_STMT_RETURN && stmt->expr != NULL &&
            stmt->expr->kind == FREYA_EXPR_METHOD_CALL &&
            stmt->expr->left != NULL &&
            stmt->expr->left->kind == FREYA_EXPR_NAME &&
            stmt->expr->left->text != NULL &&
            strcmp(stmt->expr->left->text, "$xs") == 0) {
            FreyaExpr *result = freya_parser_new_expr(
                parser, FREYA_EXPR_METHOD_CALL, span);
            *result = *stmt->expr;
            result->left = *(FreyaExpr **)freya_vec_get(args, 0);
            for (i = 1; i < args->count; i++) {
                result = apply_one(
                    parser, result,
                    *(FreyaExpr **)freya_vec_get(args, i));
            }
            return result;
        }
    }
    if (callee->kind == FREYA_EXPR_CALL && args->count >= 1 &&
        callee->args.count == 1 && callee->left != NULL &&
        callee->left->kind == FREYA_EXPR_LAMBDA &&
        callee->left->lambda->params.count == 1 &&
        callee->left->lambda->body.count == 1) {
        /* A prelude partial application map f / filter p is a
           call of the prelude lambda; applying it beta-reduces
           to the method call on the argument, so the receiver
           may be an array, a range, or an Iterator. */
        FreyaParam *outer =
            (FreyaParam *)freya_vec_get(
                &callee->left->lambda->params, 0);
        FreyaStmt *outer_stmt = *(FreyaStmt **)freya_vec_get(
            &callee->left->lambda->body, 0);
        if (strcmp(outer->name, "$f") == 0 &&
            outer_stmt->kind == FREYA_STMT_RETURN &&
            outer_stmt->expr != NULL &&
            outer_stmt->expr->kind == FREYA_EXPR_LAMBDA &&
            outer_stmt->expr->lambda->params.count == 1 &&
            outer_stmt->expr->lambda->body.count == 1) {
            FreyaParam *inner = (FreyaParam *)freya_vec_get(
                &outer_stmt->expr->lambda->params, 0);
            FreyaStmt *inner_stmt = *(FreyaStmt **)freya_vec_get(
                &outer_stmt->expr->lambda->body, 0);
            if (strcmp(inner->name, "$xs") == 0 &&
                inner_stmt->kind == FREYA_STMT_RETURN &&
                inner_stmt->expr != NULL &&
                inner_stmt->expr->kind ==
                    FREYA_EXPR_METHOD_CALL &&
                inner_stmt->expr->left != NULL &&
                inner_stmt->expr->left->kind == FREYA_EXPR_NAME &&
                inner_stmt->expr->left->text != NULL &&
                strcmp(inner_stmt->expr->left->text, "$xs") == 0 &&
                inner_stmt->expr->args.count == 1) {
                FreyaExpr *result = method_expr(
                    parser,
                    *(FreyaExpr **)freya_vec_get(args, 0),
                    inner_stmt->expr->text,
                    *(FreyaExpr **)freya_vec_get(&callee->args, 0),
                    span);
                for (i = 1; i < args->count; i++) {
                    result = apply_one(
                        parser, result,
                        *(FreyaExpr **)freya_vec_get(args, i));
                }
                return result;
            }
        }
    }
    if (callee->kind == FREYA_EXPR_FIELD && callee->text != NULL) {
        FreyaExpr *expr =
            freya_parser_new_expr(parser, FREYA_EXPR_METHOD_CALL,
                                  span);
        expr->left = callee->left;
        expr->text = callee->text;
        expr->concise_application = 1;
        for (i = 0; i < args->count; i++) {
            FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                           *(FreyaExpr **)freya_vec_get(args, i));
            FREYA_VEC_PUSH(parser->arena, &expr->arg_names,
                           const char *, NULL);
        }
        return expr;
    }
    return call_expr(parser, callee, args, span);
}

static int function_like(const FreyaExpr *expr) {
    if (expr->kind == FREYA_EXPR_LAMBDA) {
        return 1;
    }
    if (expr->kind == FREYA_EXPR_NAME && expr->text != NULL &&
        is_prelude_name(expr->text)) {
        return 1;
    }
    /* A juxtaposition application is a partial application
       candidate: map (+1), filter (>0), add 1. An ordinary
       parenthesized call get_xs() is a value. */
    if (expr->kind == FREYA_EXPR_CALL &&
        expr->concise_application) {
        return 1;
    }
    return 0;
}

/* f >> g composes when both sides are function-like (a
   lambda, a prelude name, or a juxtaposition application,
   which is a partial application candidate). Otherwise the
   left side is a value piped through the right side, the
   same reading as |>: xs >> sum. A value produced by a
   juxtaposition application pipelines with |> instead:
   solve xs |> sum. */
FreyaExpr *freya_parser_concise_compose(Parser *parser,
                                       FreyaExpr *left,
                                       FreyaExpr *right) {
    FreyaSpan span = left->span;
    FreyaType *param_type = NULL;
    FreyaExpr *body;
    if (!function_like(left) || !function_like(right)) {
        return apply_one(parser, right, left);
    }
    if (left->kind == FREYA_EXPR_LAMBDA &&
        left->lambda->params.count == 1) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&left->lambda->params, 0);
        param_type = param->type;
    }
    body = apply_one(parser, right,
                     apply_one(parser, left,
                               name_expr(parser, "$x", span)));
    return lambda_expr(parser, "$x", param_type, body, span);
}

/* Prelude names used as values. The numeric default is int;
   other element types keep the explicit method form. */
FreyaExpr *freya_parser_concise_prelude(Parser *parser,
                                       const FreyaToken *name) {
    FreyaSpan span = name->span;
    FreyaType *int_type = type_kind(parser, FREYA_TYPE_INT, span);
    if (strcmp(name->text, "even") == 0 ||
        strcmp(name->text, "odd") == 0) {
        FreyaExpr *body = binary_expr(
            parser,
            strcmp(name->text, "even") == 0 ? FREYA_OP_EQ
                                            : FREYA_OP_NE,
            binary_expr(parser, FREYA_OP_MOD,
                        name_expr(parser, "$x", span),
                        int_expr(parser, 2, span), span),
            int_expr(parser, 0, span), span);
        return lambda_expr(parser, "$x", int_type, body, span);
    }
    if (strcmp(name->text, "sum") == 0 ||
        strcmp(name->text, "count") == 0) {
        return lambda_expr(
            parser, "$xs", array_of(parser, int_type, span),
            method_expr(parser, name_expr(parser, "$xs", span),
                        name->text, NULL, span),
            span);
    }
    if (strcmp(name->text, "collect") == 0) {
        return lambda_expr(
            parser, "$xs", iterator_of(parser, int_type, span),
            method_expr(parser, name_expr(parser, "$xs", span),
                        "collect", NULL, span),
            span);
    }
    if (strcmp(name->text, "map") == 0 ||
        strcmp(name->text, "filter") == 0) {
        FreyaType *closure_type = fn_type(
            parser, int_type,
            strcmp(name->text, "map") == 0
                ? int_type
                : type_kind(parser, FREYA_TYPE_BOOL, span),
            span);
        FreyaExpr *inner = lambda_expr(
            parser, "$xs", array_of(parser, int_type, span),
            method_expr(parser, name_expr(parser, "$xs", span),
                        name->text, name_expr(parser, "$f", span),
                        span),
            span);
        return lambda_expr(parser, "$f", closure_type, inner, span);
    }
    if (strcmp(name->text, "fold") == 0) {
        FreyaType *closure_type = type_kind(
            parser, FREYA_TYPE_FUNCTION, span);
        FreyaExpr *call;
        FreyaExpr *inner;
        FREYA_VEC_PUSH(parser->arena, &closure_type->params,
                       FreyaType *, int_type);
        FREYA_VEC_PUSH(parser->arena, &closure_type->params,
                       FreyaType *, int_type);
        closure_type->return_type = int_type;
        call = method_expr(parser, name_expr(parser, "$xs", span),
                           "fold", name_expr(parser, "$init", span),
                           span);
        FREYA_VEC_PUSH(parser->arena, &call->args, FreyaExpr *,
                       name_expr(parser, "$f", span));
        FREYA_VEC_PUSH(parser->arena, &call->arg_names, const char *,
                       NULL);
        inner = lambda_expr(parser, "$xs",
                            array_of(parser, int_type, span), call,
                            span);
        inner = lambda_expr(parser, "$init", int_type, inner, span);
        return lambda_expr(parser, "$f", closure_type, inner, span);
    }
    return NULL;
}

/* \x y -> body, with optional parameter annotations. The
   return type is inferred from the body by the checker. */
FreyaExpr *freya_parser_concise_lambda(Parser *parser,
                                      FreyaSpan span) {
    FreyaVec params;
    FreyaExpr *body;
    FreyaExpr *result;
    size_t i;
    freya_vec_init(&params, sizeof(FreyaParam));
    while (check(parser, FREYA_TOK_IDENT)) {
        const FreyaToken *param_name = advance(parser);
        FreyaParam param;
        memset(&param, 0, sizeof param);
        param.name = param_name->text;
        param.span = param_name->span;
        param.is_inferred = 1;
        if (match(parser, FREYA_TOK_COLON)) {
            param.type = freya_parser_parse_type(parser);
            param.is_inferred = 0;
        }
        FREYA_VEC_PUSH(parser->arena, &params, FreyaParam, param);
    }
    if (params.count == 0) {
        freya_parser_error_at(parser, peek(parser)->span,
                              "a concise lambda needs at least "
                              "one parameter before '->'");
    }
    freya_parser_expect(parser, FREYA_TOK_ARROW,
                        "'->' after the lambda parameters");
    skip_newlines(parser);
    parser->depth++;
    body = freya_parser_parse_expr(parser);
    parser->depth--;
    result = body;
    for (i = params.count; i-- > 0;) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&params, i);
        result = lambda_expr(parser, param->name, param->type,
                             result, span);
    }
    return result;
}

static int section_op(FreyaTokenKind kind, FreyaOp *op_out) {
    switch (kind) {
    case FREYA_TOK_PLUS: *op_out = FREYA_OP_ADD; return 1;
    case FREYA_TOK_MINUS: *op_out = FREYA_OP_SUB; return 1;
    case FREYA_TOK_STAR: *op_out = FREYA_OP_MUL; return 1;
    case FREYA_TOK_SLASH: *op_out = FREYA_OP_DIV; return 1;
    case FREYA_TOK_PERCENT: *op_out = FREYA_OP_MOD; return 1;
    case FREYA_TOK_CARET: *op_out = FREYA_OP_POW; return 1;
    case FREYA_TOK_STARSTAR: *op_out = FREYA_OP_POW; return 1;
    case FREYA_TOK_EQ: *op_out = FREYA_OP_EQ; return 1;
    case FREYA_TOK_NE: *op_out = FREYA_OP_NE; return 1;
    case FREYA_TOK_LT: *op_out = FREYA_OP_LT; return 1;
    case FREYA_TOK_LE: *op_out = FREYA_OP_LE; return 1;
    case FREYA_TOK_GT: *op_out = FREYA_OP_GT; return 1;
    case FREYA_TOK_GE: *op_out = FREYA_OP_GE; return 1;
    default: return 0;
    }
}

static FreyaType *literal_type(Parser *parser, const FreyaExpr *expr) {
    switch (expr->kind) {
    case FREYA_EXPR_INT:
        return type_kind(parser,
                         expr->literal_kind == FREYA_TYPE_VOID
                             ? FREYA_TYPE_INT
                             : expr->literal_kind,
                         expr->span);
    case FREYA_EXPR_FLOAT:
        return type_kind(parser,
                         expr->literal_kind == FREYA_TYPE_VOID
                             ? FREYA_TYPE_FLOAT
                             : expr->literal_kind,
                         expr->span);
    case FREYA_EXPR_BOOL:
        return type_kind(parser, FREYA_TYPE_BOOL, expr->span);
    case FREYA_EXPR_STRING:
        return type_kind(parser, FREYA_TYPE_STRING, expr->span);
    default:
        return NULL;
    }
}

/* Operator sections: (+1), (>0), (^2), (2*). Speculative: a
   parenthesized expression that is not a section rolls back
   and parses normally. */
FreyaExpr *freya_parser_concise_section(Parser *parser) {
    size_t saved_pos = parser->pos;
    size_t saved_diags = parser->diags->items.count;
    int saved_failed = parser->failed;
    int saved_suppress = parser->suppress;
    size_t saved_errors = parser->error_count;
    int saved_pending_gt = parser->pending_gt;
    FreyaSpan span = peek(parser)->span;
    FreyaOp op;
    FreyaExpr *operand;
    FreyaExpr *body;
    advance(parser); /* ( */
    skip_newlines(parser);
    if (section_op(peek(parser)->kind, &op)) {
        advance(parser);
        skip_newlines(parser);
        if (match(parser, FREYA_TOK_RPAREN)) {
            /* Operator section: (+) is fn(x, y) => x + y. */
            body = binary_expr(parser, op,
                               name_expr(parser, "$x", span),
                               name_expr(parser, "$y", span), span);
            return lambda2_expr(parser, body, span);
        }
        parser->depth++;
        operand = freya_parser_parse_expr(parser);
        parser->depth--;
        skip_newlines(parser);
        if (match(parser, FREYA_TOK_RPAREN) &&
            parser->error_count == saved_errors &&
            !(op == FREYA_OP_SUB &&
              (operand->kind == FREYA_EXPR_INT ||
               operand->kind == FREYA_EXPR_FLOAT))) {
            /* (-3) is a negative literal, not a section;
               (-x) is the subtract section. */
            body = binary_expr(parser, op,
                               name_expr(parser, "$x", span),
                               operand, span);
            return lambda_expr(parser, "$x",
                               literal_type(parser, operand), body,
                               span);
        }
    } else {
        parser->depth++;
        operand = freya_parser_parse_postfix(parser);
        parser->depth--;
        skip_newlines(parser);
        if (section_op(peek(parser)->kind, &op)) {
            advance(parser);
            skip_newlines(parser);
            if (match(parser, FREYA_TOK_RPAREN) &&
                parser->error_count == saved_errors) {
                body = binary_expr(parser, op, operand,
                                   name_expr(parser, "$x", span),
                                   span);
                return lambda_expr(parser, "$x",
                                   literal_type(parser, operand),
                                   body, span);
            }
        }
    }
    parser->pos = saved_pos;
    parser->diags->items.count = saved_diags;
    parser->failed = saved_failed;
    parser->suppress = saved_suppress;
    parser->error_count = saved_errors;
    parser->pending_gt = saved_pending_gt;
    return NULL;
}

/* let x = e in body, desugared to a match so the binding type
   comes from the initializer with no new AST. */
/* do ... end: a statement block as an expression, desugared
   to an immediately invoked zero-parameter lambda. A return
   inside yields the block value. */
FreyaExpr *freya_parser_concise_do(Parser *parser, FreyaSpan span) {
    FreyaExpr *lambda =
        freya_parser_new_expr(parser, FREYA_EXPR_LAMBDA, span);
    FreyaFunction *function = (FreyaFunction *)freya_arena_alloc(
        parser->arena, sizeof *function);
    FreyaVec args;
    memset(function, 0, sizeof *function);
    function->name = "<lambda>";
    function->span = span;
    function->is_lambda = 1;
    function->has_body = 1;
    function->return_inferred = 1;
    function->return_type = type_kind(parser, FREYA_TYPE_ERROR, span);
    freya_vec_init(&function->type_params, sizeof(FreyaTypeParam));
    freya_vec_init(&function->params, sizeof(FreyaParam));
    freya_vec_init(&function->captures, sizeof(FreyaCapture));
    freya_vec_init(&function->body, sizeof(FreyaStmt *));
    skip_newlines(parser);
    freya_parser_parse_block(parser, &function->body);
    freya_parser_expect(parser, FREYA_TOK_END,
                        "'end' after do block");
    lambda->lambda = function;
    freya_vec_init(&args, sizeof(FreyaExpr *));
    {
        FreyaExpr *call = call_expr(parser, lambda, &args, span);
        call->concise_application = 0;
        return call;
    }
}

FreyaExpr *freya_parser_concise_let(Parser *parser, FreyaSpan span) {
    const FreyaToken *name =
        freya_parser_expect(parser, FREYA_TOK_IDENT,
                            "a binding name after 'let'");
    FreyaExpr *value;
    FreyaExpr *body;
    FreyaExpr *match_expr;
    FreyaMatchArm arm;
    if (match(parser, FREYA_TOK_COLON)) {
        freya_parser_parse_type(parser);
    }
    freya_parser_expect(parser, FREYA_TOK_ASSIGN,
                        "'=' before the let initializer");
    skip_newlines(parser);
    parser->no_in++;
    parser->depth++;
    value = freya_parser_parse_expr(parser);
    parser->depth--;
    parser->no_in--;
    if (match(parser, FREYA_TOK_COMMA)) {
        FreyaExpr *rest = freya_parser_concise_let(parser, span);
        body = rest;
    } else {
        if (!(check(parser, FREYA_TOK_IDENT) &&
              strcmp(peek(parser)->text, "in") == 0) &&
            !check(parser, FREYA_TOK_IN)) {
            freya_parser_error_at(parser, peek(parser)->span,
                                  "expected 'in' after the let "
                                  "initializer");
        } else {
            advance(parser);
        }
        skip_newlines(parser);
        parser->depth++;
        body = freya_parser_parse_expr(parser);
        parser->depth--;
    }
    match_expr =
        freya_parser_new_expr(parser, FREYA_EXPR_MATCH, span);
    match_expr->left = value;
    memset(&arm, 0, sizeof arm);
    arm.pattern = freya_parser_new_pattern(
        parser, FREYA_PATTERN_BINDING, name->span);
    arm.pattern->name = name->text;
    arm.span = name->span;
    arm.value = body;
    freya_vec_init(&arm.body, sizeof(FreyaStmt *));
    FREYA_VEC_PUSH(parser->arena, &match_expr->arms, FreyaMatchArm,
                   arm);
    return match_expr;
}

/* [element | x <- xs, guard] desugars to
   xs.filter(\x -> guard).map(\x -> element).collect(). */
FreyaExpr *freya_parser_concise_comprehension(Parser *parser,
                                             FreyaSpan span,
                                             FreyaExpr *element) {
    const FreyaToken *name;
    FreyaExpr *source;
    FreyaExpr *result;
    advance(parser); /* | */
    skip_newlines(parser);
    name = freya_parser_expect(parser, FREYA_TOK_IDENT,
                               "a generator name in the "
                               "comprehension");
    freya_parser_expect(parser, FREYA_TOK_LEFT_ARROW,
                        "'<-' after the generator name");
    skip_newlines(parser);
    parser->depth++;
    source = freya_parser_parse_expr(parser);
    parser->depth--;
    if (source->kind == FREYA_EXPR_ARRAY_LITERAL &&
        source->args.count == 1) {
        FreyaExpr *only =
            *(FreyaExpr **)freya_vec_get(&source->args, 0);
        if (only->kind == FREYA_EXPR_RANGE) {
            source = only; /* [1..5] is the range 1..5 */
        }
    }
    result = source;
    while (match(parser, FREYA_TOK_COMMA)) {
        FreyaExpr *guard;
        skip_newlines(parser);
        if (check(parser, FREYA_TOK_IDENT) &&
            peek_at(parser, 1)->kind == FREYA_TOK_LEFT_ARROW) {
            freya_parser_error_at(
                parser, peek(parser)->span,
                "a concise comprehension takes one generator; "
                "nest comprehensions for more");
            advance(parser);
            advance(parser);
            parser->depth++;
            freya_parser_parse_expr(parser);
            parser->depth--;
            continue;
        }
        parser->depth++;
        guard = freya_parser_parse_expr(parser);
        parser->depth--;
        result = method_expr(
            parser, result, "filter",
            lambda_expr(parser, name->text, NULL, guard, span),
            span);
        skip_newlines(parser);
    }
    skip_newlines(parser);
    freya_parser_expect(parser, FREYA_TOK_RBRACKET,
                        "']' to close the comprehension");
    result = method_expr(
        parser, result, "map",
        lambda_expr(parser, name->text, NULL, element, span), span);
    return method_expr(parser, result, "collect", NULL, span);
}

/* Local inference for equation parameters: the first
   constraining use of the parameter in guards and body.
   Numeric uses default to int, iterator receivers to an array
   of the closure element type. No constraint means NULL and
   the checker asks for an annotation. */
typedef struct {
    Parser *parser;
    const char *name;
    FreyaType *found;
    int numeric;
} InferScan;

static void scan_expr(InferScan *scan, FreyaExpr *expr);
static void scan_stmt(InferScan *scan, FreyaStmt *stmt);

static int is_name(const FreyaExpr *expr, const char *name) {
    return expr != NULL && expr->kind == FREYA_EXPR_NAME &&
           expr->text != NULL && strcmp(expr->text, name) == 0;
}

static void scan_binary(InferScan *scan, FreyaExpr *expr) {
    FreyaExpr *other = NULL;
    if (is_name(expr->left, scan->name)) {
        other = expr->right;
    } else if (is_name(expr->right, scan->name)) {
        other = expr->left;
    }
    if (other != NULL) {
        FreyaType *type = literal_type(scan->parser, other);
        if (type != NULL && scan->found == NULL) {
            scan->found = type;
        }
        if (expr->op == FREYA_OP_ADD || expr->op == FREYA_OP_SUB ||
            expr->op == FREYA_OP_MUL || expr->op == FREYA_OP_DIV ||
            expr->op == FREYA_OP_MOD || expr->op == FREYA_OP_POW ||
            expr->op == FREYA_OP_FLOOR_DIV) {
            scan->numeric = 1;
        }
    }
}

static void scan_method(InferScan *scan, FreyaExpr *expr) {
    static const char *const ITERATOR_METHODS[] = {
        "map", "filter", "take", "skip", "enumerate", "zip",
        "collect", "count", "sum", "any", "all", "find",
        "for_each", "fold", "reduce",
    };
    static const char *const STRING_METHODS[] = {
        "split", "trim", "starts_with", "ends_with", "contains",
        "replace", "upper", "lower", "parse_int", "parse_float",
        "byte_len", "bytes", "byte_at", "chars",
    };
    size_t i;
    if (!is_name(expr->left, scan->name) || expr->text == NULL) {
        return;
    }
    for (i = 0;
         i < sizeof ITERATOR_METHODS / sizeof ITERATOR_METHODS[0];
         i++) {
        if (strcmp(expr->text, ITERATOR_METHODS[i]) == 0) {
            FreyaType *elem = type_kind(scan->parser, FREYA_TYPE_INT,
                                        expr->span);
            if (expr->args.count > 0 &&
                (strcmp(expr->text, "map") == 0 ||
                 strcmp(expr->text, "filter") == 0 ||
                 strcmp(expr->text, "any") == 0 ||
                 strcmp(expr->text, "all") == 0 ||
                 strcmp(expr->text, "find") == 0)) {
                elem = closure_elem(
                    scan->parser,
                    *(FreyaExpr **)freya_vec_get(&expr->args, 0),
                    expr->span);
            }
            if (scan->found == NULL) {
                scan->found =
                    array_of(scan->parser, elem, expr->span);
            }
            return;
        }
    }
    for (i = 0; i < sizeof STRING_METHODS / sizeof STRING_METHODS[0];
         i++) {
        if (strcmp(expr->text, STRING_METHODS[i]) == 0 &&
            scan->found == NULL) {
            scan->found = type_kind(scan->parser, FREYA_TYPE_STRING,
                                    expr->span);
            return;
        }
    }
    if ((strcmp(expr->text, "push") == 0 ||
         strcmp(expr->text, "contains") == 0) &&
        expr->args.count > 0 && scan->found == NULL) {
        FreyaType *elem = literal_type(
            scan->parser,
            *(FreyaExpr **)freya_vec_get(&expr->args, 0));
        if (elem != NULL) {
            scan->found = array_of(scan->parser, elem, expr->span);
        }
    }
}

static void scan_expr(InferScan *scan, FreyaExpr *expr) {
    size_t i;
    if (expr == NULL) {
        return;
    }
    if (expr->kind == FREYA_EXPR_BINARY) {
        scan_binary(scan, expr);
    }
    if (expr->kind == FREYA_EXPR_METHOD_CALL) {
        scan_method(scan, expr);
    }
    if (expr->kind == FREYA_EXPR_UNARY &&
        is_name(expr->left, scan->name)) {
        if (expr->op == FREYA_OP_NOT && scan->found == NULL) {
            scan->found = type_kind(scan->parser, FREYA_TYPE_BOOL,
                                    expr->span);
        } else {
            scan->numeric = 1;
        }
    }
    if (expr->kind == FREYA_EXPR_TERNARY &&
        is_name(expr->left, scan->name) && scan->found == NULL) {
        scan->found =
            type_kind(scan->parser, FREYA_TYPE_BOOL, expr->span);
    }
    if (expr->kind == FREYA_EXPR_INDEX) {
        if (is_name(expr->left, scan->name) && scan->found == NULL) {
            scan->found = array_of(
                scan->parser,
                type_kind(scan->parser, FREYA_TYPE_INT, expr->span),
                expr->span);
        }
        if (is_name(expr->right, scan->name)) {
            scan->numeric = 1;
        }
    }
    if (expr->kind == FREYA_EXPR_CALL && expr->left != NULL &&
        expr->left->kind == FREYA_EXPR_NAME &&
        expr->left->text != NULL &&
        strcmp(expr->left->text, "sqrt") == 0 &&
        expr->args.count == 1 &&
        is_name(*(FreyaExpr **)freya_vec_get(&expr->args, 0),
                scan->name) &&
        scan->found == NULL) {
        scan->found =
            type_kind(scan->parser, FREYA_TYPE_FLOAT, expr->span);
    }
    scan_expr(scan, expr->left);
    scan_expr(scan, expr->right);
    for (i = 0; i < expr->args.count; i++) {
        scan_expr(scan,
                  *(FreyaExpr **)freya_vec_get(&expr->args, i));
    }
    for (i = 0; i < expr->fields.count; i++) {
        scan_expr(scan,
                  ((FreyaFieldInit *)freya_vec_get(&expr->fields, i))
                      ->value);
    }
    for (i = 0; i < expr->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&expr->arms, i);
        size_t j;
        scan_expr(scan, arm->guard);
        scan_expr(scan, arm->value);
        for (j = 0; j < arm->body.count; j++) {
            scan_stmt(scan,
                      *(FreyaStmt **)freya_vec_get(&arm->body, j));
        }
    }
    if (expr->kind == FREYA_EXPR_LAMBDA && expr->lambda != NULL) {
        int shadowed = 0;
        for (i = 0; i < expr->lambda->params.count; i++) {
            FreyaParam *param = (FreyaParam *)freya_vec_get(
                &expr->lambda->params, i);
            if (strcmp(param->name, scan->name) == 0) {
                shadowed = 1;
            }
        }
        if (!shadowed) {
            for (i = 0; i < expr->lambda->body.count; i++) {
                scan_stmt(scan, *(FreyaStmt **)freya_vec_get(
                                    &expr->lambda->body, i));
            }
        }
    }
}

static void scan_stmt(InferScan *scan, FreyaStmt *stmt) {
    size_t i;
    if (stmt == NULL) {
        return;
    }
    scan_expr(scan, stmt->expr);
    scan_expr(scan, stmt->target);
    for (i = 0; i < stmt->body.count; i++) {
        scan_stmt(scan, *(FreyaStmt **)freya_vec_get(&stmt->body, i));
    }
    for (i = 0; i < stmt->branches.count; i++) {
        FreyaBranch *branch =
            (FreyaBranch *)freya_vec_get(&stmt->branches, i);
        size_t j;
        scan_expr(scan, branch->condition);
        for (j = 0; j < branch->body.count; j++) {
            scan_stmt(scan,
                      *(FreyaStmt **)freya_vec_get(&branch->body, j));
        }
    }
    for (i = 0; i < stmt->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&stmt->arms, i);
        size_t j;
        scan_expr(scan, arm->guard);
        scan_expr(scan, arm->value);
        for (j = 0; j < arm->body.count; j++) {
            scan_stmt(scan,
                      *(FreyaStmt **)freya_vec_get(&arm->body, j));
        }
    }
}

static FreyaType *infer_from_uses(Parser *parser, const char *name,
                                  FreyaVec *guards,
                                  FreyaVec *bodies,
                                  FreyaSpan span) {
    InferScan scan;
    size_t i;
    scan.parser = parser;
    scan.name = name;
    scan.found = NULL;
    scan.numeric = 0;
    for (i = 0; i < guards->count; i++) {
        scan_expr(&scan, *(FreyaExpr **)freya_vec_get(guards, i));
    }
    for (i = 0; i < bodies->count; i++) {
        scan_expr(&scan, *(FreyaExpr **)freya_vec_get(bodies, i));
    }
    if (scan.found != NULL) {
        return scan.found;
    }
    if (scan.numeric) {
        return type_kind(parser, FREYA_TYPE_INT, span);
    }
    return NULL;
}

static FreyaPattern *clone_pattern(Parser *parser,
                                   const FreyaPattern *pattern) {
    FreyaPattern *copy;
    size_t i;
    if (pattern == NULL) {
        return NULL;
    }
    copy = freya_parser_new_pattern(parser, pattern->kind,
                                    pattern->span);
    *copy = *pattern;
    freya_vec_init(&copy->fields, sizeof(FreyaPatternField));
    freya_vec_init(&copy->elems, sizeof(FreyaPattern *));
    copy->sub = clone_pattern(parser, pattern->sub);
    for (i = 0; i < pattern->fields.count; i++) {
        FreyaPatternField field =
            *(FreyaPatternField *)freya_vec_get(&pattern->fields, i);
        field.pattern = clone_pattern(parser, field.pattern);
        FREYA_VEC_PUSH(parser->arena, &copy->fields,
                       FreyaPatternField, field);
    }
    for (i = 0; i < pattern->elems.count; i++) {
        FREYA_VEC_PUSH(
            parser->arena, &copy->elems, FreyaPattern *,
            clone_pattern(parser, *(FreyaPattern **)freya_vec_get(
                                      &pattern->elems, i)));
    }
    return copy;
}

/* One equation parameter: a pattern, with variant application
   (Some x) and an optional annotation on a plain binding. */
static FreyaPattern *parse_equation_pattern(Parser *parser,
                                            FreyaType **annotation) {
    FreyaPattern *pattern;
    *annotation = NULL;
    if (match(parser, FREYA_TOK_LPAREN)) {
        skip_newlines(parser);
        pattern = parse_equation_pattern(parser, annotation);
        skip_newlines(parser);
        if (match(parser, FREYA_TOK_COMMA)) {
            FreyaPattern *tuple = freya_parser_new_pattern(
                parser, FREYA_PATTERN_TUPLE, pattern->span);
            FreyaType *ignored;
            FREYA_VEC_PUSH(parser->arena, &tuple->elems,
                           FreyaPattern *, pattern);
            skip_newlines(parser);
            while (!check(parser, FREYA_TOK_RPAREN) &&
                   !check(parser, FREYA_TOK_EOF)) {
                FREYA_VEC_PUSH(
                    parser->arena, &tuple->elems, FreyaPattern *,
                    parse_equation_pattern(parser, &ignored));
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_COMMA)) {
                    break;
                }
                skip_newlines(parser);
            }
            pattern = tuple;
        }
        skip_newlines(parser);
        freya_parser_expect(parser, FREYA_TOK_RPAREN,
                            "')' after the equation pattern");
        return pattern;
    }
    pattern = freya_parser_parse_pattern(parser);
    if (pattern->kind == FREYA_PATTERN_VARIANT &&
        pattern->sub == NULL &&
        (check(parser, FREYA_TOK_IDENT) ||
         check(parser, FREYA_TOK_INT) ||
         check(parser, FREYA_TOK_STRING) ||
         check(parser, FREYA_TOK_LPAREN))) {
        FreyaType *ignored;
        pattern->sub = parse_equation_pattern(parser, &ignored);
        return pattern;
    }
    if (pattern->kind == FREYA_PATTERN_NAME &&
        pattern->name != NULL &&
        isupper((unsigned char)pattern->name[0]) &&
        (check(parser, FREYA_TOK_IDENT) ||
         check(parser, FREYA_TOK_INT) ||
         check(parser, FREYA_TOK_STRING) ||
         check(parser, FREYA_TOK_LPAREN))) {
        FreyaPattern *variant = freya_parser_new_pattern(
            parser, FREYA_PATTERN_VARIANT, pattern->span);
        FreyaType *ignored;
        variant->name = pattern->name;
        variant->sub = parse_equation_pattern(parser, &ignored);
        return variant;
    }
    if ((pattern->kind == FREYA_PATTERN_NAME ||
         pattern->kind == FREYA_PATTERN_BINDING) &&
        check(parser, FREYA_TOK_COLON) &&
        peek_at(parser, 1)->kind != FREYA_TOK_COLON) {
        /* x: int annotation; a following '=' or '|' confirms
           it, otherwise the colon belongs to the caller. */
        size_t ahead = 1;
        int depth = 0;
        while (peek_at(parser, ahead)->kind != FREYA_TOK_NEWLINE &&
               peek_at(parser, ahead)->kind != FREYA_TOK_EOF) {
            FreyaTokenKind kind = peek_at(parser, ahead)->kind;
            if (kind == FREYA_TOK_LT || kind == FREYA_TOK_LBRACKET ||
                kind == FREYA_TOK_LPAREN) {
                depth++;
            } else if (kind == FREYA_TOK_GT ||
                       kind == FREYA_TOK_RBRACKET ||
                       kind == FREYA_TOK_RPAREN) {
                depth--;
            } else if (depth == 0 &&
                       (kind == FREYA_TOK_ASSIGN ||
                        kind == FREYA_TOK_PIPE)) {
                advance(parser); /* : */
                *annotation = freya_parser_parse_type(parser);
                break;
            }
            ahead++;
        }
    }
    return pattern;
}

static FreyaType *fresh_type_param(Parser *parser,
                                   FreyaFunction *function,
                                   FreyaSpan span) {
    char buffer[32];
    FreyaTypeParam param;
    snprintf(buffer, sizeof buffer, "$T%zu",
             function->type_params.count);
    memset(&param, 0, sizeof param);
    param.name = freya_arena_strdup(parser->arena, buffer);
    param.span = span;
    freya_vec_init(&param.bounds, sizeof(FreyaBound));
    FREYA_VEC_PUSH(parser->arena, &function->type_params,
                   FreyaTypeParam, param);
    {
        FreyaType *type =
            type_kind(parser, FREYA_TYPE_PARAM, span);
        type->struct_name = param.name;
        return type;
    }
}

/* Parameter type a pattern shape determines, or NULL. */
static FreyaType *pattern_type(Parser *parser,
                               FreyaFunction *function,
                               const FreyaPattern *pattern) {
    size_t i;
    switch (pattern->kind) {
    case FREYA_PATTERN_LITERAL:
        return type_kind(parser, pattern->literal_kind,
                         pattern->span);
    case FREYA_PATTERN_RANGE:
        return type_kind(parser, FREYA_TYPE_INT, pattern->span);
    case FREYA_PATTERN_VARIANT:
        if (pattern->name != NULL &&
            (strcmp(pattern->name, "Some") == 0 ||
             strcmp(pattern->name, "None") == 0)) {
            return generic_type(
                parser, FREYA_TYPE_ENUM, "Option",
                fresh_type_param(parser, function, pattern->span),
                NULL, pattern->span);
        }
        if (pattern->name != NULL &&
            (strcmp(pattern->name, "Ok") == 0 ||
             strcmp(pattern->name, "Err") == 0)) {
            return generic_type(
                parser, FREYA_TYPE_ENUM, "Result",
                fresh_type_param(parser, function, pattern->span),
                fresh_type_param(parser, function, pattern->span),
                pattern->span);
        }
        if (pattern->qualifier != NULL) {
            return generic_type(parser, FREYA_TYPE_ENUM,
                                pattern->qualifier, NULL, NULL,
                                pattern->span);
        }
        return NULL;
    case FREYA_PATTERN_STRUCT:
        return named_type(parser, pattern->name, pattern->span);
    case FREYA_PATTERN_TUPLE: {
        FreyaType *tuple = type_kind(parser, FREYA_TYPE_TUPLE,
                                     pattern->span);
        for (i = 0; i < pattern->elems.count; i++) {
            FreyaType *elem = pattern_type(
                parser, function,
                *(FreyaPattern **)freya_vec_get(&pattern->elems, i));
            if (elem == NULL) {
                elem = fresh_type_param(parser, function,
                                        pattern->span);
            }
            FREYA_VEC_PUSH(parser->arena, &tuple->params,
                           FreyaType *, elem);
        }
        return tuple;
    }
    case FREYA_PATTERN_AT:
        return pattern_type(parser, function, pattern->sub);
    default:
        return NULL;
    }
}

static void init_function(FreyaFunction *function, const char *name,
                          FreyaSpan span, int is_pub) {
    memset(function, 0, sizeof *function);
    function->name = name;
    function->span = span;
    function->is_pub = is_pub;
    function->has_body = 1;
    function->return_inferred = 1;
    freya_vec_init(&function->type_params, sizeof(FreyaTypeParam));
    freya_vec_init(&function->params, sizeof(FreyaParam));
    freya_vec_init(&function->captures, sizeof(FreyaCapture));
    freya_vec_init(&function->body, sizeof(FreyaStmt *));
}

typedef struct {
    FreyaVec patterns; /* FreyaPattern* per parameter */
    FreyaVec annotations; /* FreyaType* or NULL per parameter */
    FreyaExpr *guard;
    FreyaExpr *body;
} Equation;

static int at_equation(const Parser *parser, const char *name) {
    size_t ahead = 0;
    int depth = 0;
    if (!check(parser, FREYA_TOK_IDENT) ||
        strcmp(peek(parser)->text, name) != 0) {
        return 0;
    }
    while (peek_at(parser, ahead)->kind != FREYA_TOK_NEWLINE &&
           peek_at(parser, ahead)->kind != FREYA_TOK_EOF) {
        FreyaTokenKind kind = peek_at(parser, ahead)->kind;
        if (kind == FREYA_TOK_LPAREN || kind == FREYA_TOK_LBRACKET ||
            kind == FREYA_TOK_LBRACE) {
            depth++;
        } else if (kind == FREYA_TOK_RPAREN ||
                   kind == FREYA_TOK_RBRACKET ||
                   kind == FREYA_TOK_RBRACE) {
            depth--;
        } else if (depth == 0 && kind == FREYA_TOK_ASSIGN) {
            return 1;
        }
        ahead++;
    }
    /* Guard lines may follow the equation header:
       classify x
           | x < 0 = "negative" */
    while (peek_at(parser, ahead)->kind == FREYA_TOK_NEWLINE) {
        ahead++;
    }
    return peek_at(parser, ahead)->kind == FREYA_TOK_PIPE;
}

int freya_parser_at_concise_decl(const Parser *parser) {
    const FreyaToken *name = peek(parser);
    if (!check(parser, FREYA_TOK_IDENT)) {
        return 0;
    }
    if (strcmp(name->text, "enable") == 0 ||
        strcmp(name->text, "class") == 0 ||
        strcmp(name->text, "macro_rules") == 0 ||
        strcmp(name->text, "template") == 0 ||
        strcmp(name->text, "macro") == 0 ||
        strcmp(name->text, "comptime") == 0 ||
        strcmp(name->text, "repr") == 0 ||
        strcmp(name->text, "test") == 0 ||
        strcmp(name->text, "setup") == 0 ||
        strcmp(name->text, "teardown") == 0) {
        return 0;
    }
    return at_equation(parser, name->text);
}

/* A true or otherwise guard is the unguarded arm, which is
   what makes the equation set exhaustive. */
static FreyaExpr *normalize_guard(FreyaExpr *guard) {
    if (guard != NULL &&
        ((guard->kind == FREYA_EXPR_BOOL && guard->bool_value) ||
         (guard->kind == FREYA_EXPR_NAME && guard->text != NULL &&
          strcmp(guard->text, "otherwise") == 0))) {
        return NULL;
    }
    return guard;
}

static void parse_equations(Parser *parser, FreyaProgram *program,
                            const FreyaToken *name, int is_pub) {
    FreyaFunction function;
    FreyaVec equations;
    size_t arity = 0;
    size_t i;
    init_function(&function, name->text, name->span, is_pub);
    function.return_type =
        type_kind(parser, FREYA_TYPE_ERROR, name->span);
    freya_vec_init(&equations, sizeof(Equation));
    for (;;) {
        Equation equation;
        FreyaVec first_patterns;
        FreyaVec first_annotations;
        advance(parser); /* name */
        freya_vec_init(&equation.patterns, sizeof(FreyaPattern *));
        freya_vec_init(&equation.annotations, sizeof(FreyaType *));
        parser->no_application++;
        while (!check(parser, FREYA_TOK_ASSIGN) &&
               !check(parser, FREYA_TOK_PIPE) &&
               !check(parser, FREYA_TOK_NEWLINE) &&
               !check(parser, FREYA_TOK_EOF)) {
            FreyaType *annotation;
            FreyaPattern *pattern =
                parse_equation_pattern(parser, &annotation);
            FREYA_VEC_PUSH(parser->arena, &equation.patterns,
                           FreyaPattern *, pattern);
            FREYA_VEC_PUSH(parser->arena, &equation.annotations,
                           FreyaType *, annotation);
        }
        parser->no_application--;
        if (equations.count == 0) {
            arity = equation.patterns.count;
        } else if (equation.patterns.count != arity) {
            freya_parser_error_at(
                parser, name->span,
                "every equation of a concise definition takes "
                "the same number of parameters");
        }
        first_patterns = equation.patterns;
        first_annotations = equation.annotations;
        for (;;) {
            Equation arm;
            arm.patterns = first_patterns;
            arm.annotations = first_annotations;
            arm.guard = NULL;
            {
                size_t saved = parser->pos;
                skip_newlines(parser);
                if (!check(parser, FREYA_TOK_PIPE)) {
                    parser->pos = saved;
                }
            }
            if (match(parser, FREYA_TOK_PIPE)) {
                skip_newlines(parser);
                parser->depth++;
                arm.guard = normalize_guard(
                    freya_parser_parse_expr(parser));
                parser->depth--;
            }
            freya_parser_expect(parser, FREYA_TOK_ASSIGN,
                                "'=' before the equation body");
            skip_newlines(parser);
            parser->depth++;
            arm.body = freya_parser_parse_expr(parser);
            parser->depth--;
            FREYA_VEC_PUSH(parser->arena, &equations, Equation,
                           arm);
            /* Guard lines continue on following lines. */
            {
                size_t saved = parser->pos;
                skip_newlines(parser);
                if (check(parser, FREYA_TOK_PIPE)) {
                    parser->pos = saved;
                    continue;
                }
                parser->pos = saved;
            }
            break;
        }
        {
            size_t saved = parser->pos;
            skip_newlines(parser);
            if (!at_equation(parser, name->text)) {
                parser->pos = saved;
                break;
            }
        }
    }
    /* Parameters: synthetic names, types from annotation,
       pattern shape, or constraining uses. */
    for (i = 0; i < arity; i++) {
        FreyaParam param;
        char buffer[32];
        FreyaVec guards;
        FreyaVec bodies;
        size_t e;
        memset(&param, 0, sizeof param);
        snprintf(buffer, sizeof buffer, "$p%zu", i);
        param.name = freya_arena_strdup(parser->arena, buffer);
        param.span = name->span;
        param.is_inferred = 1;
        freya_vec_init(&guards, sizeof(FreyaExpr *));
        freya_vec_init(&bodies, sizeof(FreyaExpr *));
        for (e = 0; e < equations.count; e++) {
            Equation *equation =
                (Equation *)freya_vec_get(&equations, e);
            FreyaPattern *pattern;
            FreyaType *annotation;
            if (equation->guard != NULL) {
                FREYA_VEC_PUSH(parser->arena, &guards, FreyaExpr *,
                               equation->guard);
            }
            FREYA_VEC_PUSH(parser->arena, &bodies, FreyaExpr *,
                           equation->body);
            if (i >= equation->patterns.count) {
                continue;
            }
            pattern = *(FreyaPattern **)freya_vec_get(
                &equation->patterns, i);
            annotation = *(FreyaType **)freya_vec_get(
                &equation->annotations, i);
            if (param.type == NULL && annotation != NULL) {
                param.type = annotation;
                param.is_inferred = 0;
            }
            if (param.type == NULL) {
                param.type =
                    pattern_type(parser, &function, pattern);
            }
            if (param.type == NULL &&
                (pattern->kind == FREYA_PATTERN_NAME ||
                 pattern->kind == FREYA_PATTERN_BINDING) &&
                pattern->name != NULL &&
                strcmp(pattern->name, "_") != 0) {
                param.type = infer_from_uses(parser, pattern->name,
                                             &guards, &bodies,
                                             name->span);
            }
        }
        FREYA_VEC_PUSH(parser->arena, &function.params, FreyaParam,
                       param);
    }
    /* A plain parameter returned by one equation takes the
       type another equation returns: unwrap_or d (Some x) = x
       and unwrap_or d None = d pin d to the payload type. */
    for (i = 0; i < arity; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function.params, i);
        size_t e;
        int returned = 0;
        if (param->type != NULL) {
            continue;
        }
        for (e = 0; e < equations.count; e++) {
            Equation *equation =
                (Equation *)freya_vec_get(&equations, e);
            FreyaPattern *pattern;
            if (i >= equation->patterns.count) {
                continue;
            }
            pattern = *(FreyaPattern **)freya_vec_get(
                &equation->patterns, i);
            if ((pattern->kind == FREYA_PATTERN_NAME ||
                 pattern->kind == FREYA_PATTERN_BINDING) &&
                pattern->name != NULL &&
                is_name(equation->body, pattern->name)) {
                returned = 1;
            }
        }
        if (!returned) {
            continue;
        }
        for (e = 0; e < equations.count && param->type == NULL;
             e++) {
            Equation *equation =
                (Equation *)freya_vec_get(&equations, e);
            size_t j;
            FreyaType *literal =
                literal_type(parser, equation->body);
            if (literal != NULL) {
                param->type = literal;
                break;
            }
            if (equation->body->kind != FREYA_EXPR_NAME ||
                equation->body->text == NULL) {
                continue;
            }
            for (j = 0; j < arity && j < equation->patterns.count;
                 j++) {
                FreyaPattern *pattern =
                    *(FreyaPattern **)freya_vec_get(
                        &equation->patterns, j);
                FreyaParam *other =
                    (FreyaParam *)freya_vec_get(&function.params, j);
                if (pattern->kind == FREYA_PATTERN_VARIANT &&
                    pattern->sub != NULL &&
                    (pattern->sub->kind ==
                         FREYA_PATTERN_NAME ||
                     pattern->sub->kind ==
                         FREYA_PATTERN_BINDING) &&
                    pattern->sub->name != NULL &&
                    strcmp(pattern->sub->name,
                           equation->body->text) == 0 &&
                    other->type != NULL &&
                    other->type->type_args.count > 0) {
                    param->type = *(FreyaType **)freya_vec_get(
                        &other->type->type_args, 0);
                }
            }
        }
    }
    {
        FreyaStmt *stmt = freya_parser_new_stmt(
            parser, FREYA_STMT_RETURN, name->span);
        Equation *first = (Equation *)freya_vec_get(&equations, 0);
        if (equations.count == 1 && arity == 1 &&
            first->guard == NULL &&
            ((*(FreyaPattern **)freya_vec_get(&first->patterns, 0))
                     ->kind == FREYA_PATTERN_NAME ||
             (*(FreyaPattern **)freya_vec_get(&first->patterns, 0))
                     ->kind == FREYA_PATTERN_BINDING)) {
            FreyaPattern *pattern =
                *(FreyaPattern **)freya_vec_get(&first->patterns, 0);
            FreyaParam *param =
                (FreyaParam *)freya_vec_get(&function.params, 0);
            if (pattern->name != NULL &&
                strcmp(pattern->name, "_") != 0) {
                param->name = pattern->name;
            }
            stmt->expr = first->body;
        } else if (equations.count == 1 && arity == 0 &&
                   first->guard == NULL) {
            stmt->expr = first->body;
        } else {
            FreyaExpr *match_expr = freya_parser_new_expr(
                parser, FREYA_EXPR_MATCH, name->span);
            size_t e;
            if (arity == 1) {
                match_expr->left =
                    name_expr(parser, "$p0", name->span);
            } else {
                FreyaExpr *tuple = freya_parser_new_expr(
                    parser, FREYA_EXPR_TUPLE, name->span);
                for (i = 0; i < arity; i++) {
                    char buffer[32];
                    snprintf(buffer, sizeof buffer, "$p%zu", i);
                    FREYA_VEC_PUSH(
                        parser->arena, &tuple->args, FreyaExpr *,
                        name_expr(parser,
                                  freya_arena_strdup(parser->arena,
                                                     buffer),
                                  name->span));
                }
                match_expr->left = tuple;
            }
            for (e = 0; e < equations.count; e++) {
                Equation *equation =
                    (Equation *)freya_vec_get(&equations, e);
                FreyaMatchArm arm;
                memset(&arm, 0, sizeof arm);
                arm.span = name->span;
                arm.guard = equation->guard;
                arm.value = equation->body;
                freya_vec_init(&arm.body, sizeof(FreyaStmt *));
                if (arity == 1) {
                    arm.pattern = clone_pattern(
                        parser,
                        *(FreyaPattern **)freya_vec_get(
                            &equation->patterns, 0));
                } else {
                    FreyaPattern *tuple = freya_parser_new_pattern(
                        parser, FREYA_PATTERN_TUPLE, name->span);
                    for (i = 0; i < arity; i++) {
                        FREYA_VEC_PUSH(
                            parser->arena, &tuple->elems,
                            FreyaPattern *,
                            clone_pattern(
                                parser,
                                *(FreyaPattern **)freya_vec_get(
                                    &equation->patterns, i)));
                    }
                    arm.pattern = tuple;
                }
                FREYA_VEC_PUSH(parser->arena, &match_expr->arms,
                               FreyaMatchArm, arm);
            }
            stmt->expr = match_expr;
        }
        FREYA_VEC_PUSH(parser->arena, &function.body, FreyaStmt *,
                       stmt);
    }
    if (strcmp(name->text, "main") == 0 && arity == 0) {
        function.return_inferred = 0;
        function.return_type =
            type_kind(parser, FREYA_TYPE_VOID, name->span);
        if (function.body.count == 1) {
            FreyaStmt *stmt =
                *(FreyaStmt **)freya_vec_get(&function.body, 0);
            stmt->kind = FREYA_STMT_EXPR;
        }
    }
    FREYA_VEC_PUSH(parser->arena, &program->functions,
                   FreyaFunction, function);
}

/* Bare field names in a concise method body read as
   self.field, unless a parameter or lambda parameter shadows
   the name. */
static void rewrite_fields(Parser *parser, FreyaExpr *expr,
                           const FreyaStructDecl *decl,
                           FreyaVec *shadowed) {
    size_t i;
    if (expr == NULL) {
        return;
    }
    if (expr->kind == FREYA_EXPR_NAME && expr->text != NULL) {
        int shadow = 0;
        for (i = 0; i < shadowed->count; i++) {
            if (strcmp(expr->text, *(const char **)freya_vec_get(
                                       shadowed, i)) == 0) {
                shadow = 1;
            }
        }
        if (!shadow) {
            for (i = 0; i < decl->fields.count; i++) {
                const FreyaStructField *field =
                    (const FreyaStructField *)freya_vec_get(
                        &decl->fields, i);
                if (strcmp(expr->text, field->name) == 0) {
                    FreyaExpr *self =
                        name_expr(parser, "self", expr->span);
                    expr->kind = FREYA_EXPR_FIELD;
                    expr->left = self;
                    return;
                }
            }
        }
        return;
    }
    rewrite_fields(parser, expr->left, decl, shadowed);
    rewrite_fields(parser, expr->right, decl, shadowed);
    for (i = 0; i < expr->args.count; i++) {
        rewrite_fields(parser,
                       *(FreyaExpr **)freya_vec_get(&expr->args, i),
                       decl, shadowed);
    }
    for (i = 0; i < expr->fields.count; i++) {
        rewrite_fields(parser,
                       ((FreyaFieldInit *)freya_vec_get(
                            &expr->fields, i))
                           ->value,
                       decl, shadowed);
    }
    for (i = 0; i < expr->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&expr->arms, i);
        rewrite_fields(parser, arm->guard, decl, shadowed);
        rewrite_fields(parser, arm->value, decl, shadowed);
    }
    if (expr->kind == FREYA_EXPR_LAMBDA && expr->lambda != NULL) {
        size_t mark = shadowed->count;
        for (i = 0; i < expr->lambda->params.count; i++) {
            FreyaParam *param = (FreyaParam *)freya_vec_get(
                &expr->lambda->params, i);
            FREYA_VEC_PUSH(parser->arena, shadowed, const char *,
                           param->name);
        }
        for (i = 0; i < expr->lambda->body.count; i++) {
            FreyaStmt *stmt = *(FreyaStmt **)freya_vec_get(
                &expr->lambda->body, i);
            rewrite_fields(parser, stmt->expr, decl, shadowed);
        }
        shadowed->count = mark;
    }
}

/* Point = class x: int | y: int, with an optional method
   block. Fields are public, the constructor takes every field
   in order, and methods are equations with implicit self. */
static void parse_concise_class(Parser *parser,
                                FreyaProgram *program,
                                const FreyaToken *name, int is_pub) {
    FreyaStructDecl decl;
    FreyaImplDecl impl;
    FreyaFunction constructor;
    size_t i;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text;
    decl.span = name->span;
    decl.is_pub = is_pub;
    decl.is_class = 1;
    freya_vec_init(&decl.type_params, sizeof(FreyaTypeParam));
    freya_vec_init(&decl.fields, sizeof(FreyaStructField));
    advance(parser); /* class */
    for (;;) {
        const FreyaToken *field_name =
            freya_parser_expect(parser, FREYA_TOK_IDENT,
                                "a field name in the concise "
                                "class declaration");
        FreyaStructField field;
        memset(&field, 0, sizeof field);
        freya_parser_expect(parser, FREYA_TOK_COLON,
                            "':' after the field name");
        field.name = field_name->text;
        field.span = field_name->span;
        field.type = freya_parser_parse_type(parser);
        field.is_pub = 1;
        FREYA_VEC_PUSH(parser->arena, &decl.fields,
                       FreyaStructField, field);
        if (!match(parser, FREYA_TOK_PIPE)) {
            break;
        }
        skip_newlines(parser);
    }
    memset(&impl, 0, sizeof impl);
    impl.span = name->span;
    impl.is_class_body = 1;
    freya_vec_init(&impl.type_params, sizeof(FreyaTypeParam));
    freya_vec_init(&impl.trait_args, sizeof(FreyaType *));
    freya_vec_init(&impl.methods, sizeof(FreyaFunction));
    impl.receiver = named_type(parser, decl.name, name->span);
    init_function(&constructor, "new", name->span, 1);
    constructor.return_inferred = 0;
    constructor.return_type =
        named_type(parser, decl.name, name->span);
    constructor.is_class_member = 1;
    constructor.is_static = 1;
    constructor.is_constructor = 1;
    for (i = 0; i < decl.fields.count; i++) {
        const FreyaStructField *field =
            (const FreyaStructField *)freya_vec_get(&decl.fields, i);
        FreyaParam param;
        memset(&param, 0, sizeof param);
        param.name = field->name;
        param.span = field->span;
        param.type = field->type;
        FREYA_VEC_PUSH(parser->arena, &constructor.params,
                       FreyaParam, param);
    }
    FREYA_VEC_PUSH(parser->arena, &impl.methods, FreyaFunction,
                   constructor);
    if (match(parser, FREYA_TOK_COLON)) {
        skip_newlines(parser);
        while (!check(parser, FREYA_TOK_END) &&
               !check(parser, FREYA_TOK_EOF)) {
            const FreyaToken *method_name =
                freya_parser_expect(parser, FREYA_TOK_IDENT,
                                    "a method name in the "
                                    "concise class body");
            FreyaFunction method;
            FreyaParam self_param;
            FreyaVec guards;
            FreyaVec bodies;
            FreyaExpr *body;
            FreyaStmt *stmt;
            FreyaVec shadowed;
            init_function(&method, method_name->text,
                          method_name->span, 1);
            method.return_type = type_kind(
                parser, FREYA_TYPE_ERROR, method_name->span);
            method.is_class_member = 1;
            memset(&self_param, 0, sizeof self_param);
            self_param.name = "self";
            self_param.span = method_name->span;
            self_param.type =
                named_type(parser, decl.name, method_name->span);
            FREYA_VEC_PUSH(parser->arena, &method.params,
                           FreyaParam, self_param);
            parser->no_application++;
            while (!check(parser, FREYA_TOK_ASSIGN) &&
                   !check(parser, FREYA_TOK_NEWLINE) &&
                   !check(parser, FREYA_TOK_EOF)) {
                const FreyaToken *param_name =
                    freya_parser_expect(parser, FREYA_TOK_IDENT,
                                        "a method parameter name");
                FreyaParam param;
                memset(&param, 0, sizeof param);
                param.name = param_name->text;
                param.span = param_name->span;
                param.is_inferred = 1;
                if (match(parser, FREYA_TOK_COLON)) {
                    param.type = freya_parser_parse_type(parser);
                    param.is_inferred = 0;
                }
                FREYA_VEC_PUSH(parser->arena, &method.params,
                               FreyaParam, param);
            }
            parser->no_application--;
            freya_parser_expect(parser, FREYA_TOK_ASSIGN,
                                "'=' before the method body");
            skip_newlines(parser);
            parser->depth++;
            body = freya_parser_parse_expr(parser);
            parser->depth--;
            freya_vec_init(&shadowed, sizeof(const char *));
            for (i = 0; i < method.params.count; i++) {
                FreyaParam *param = (FreyaParam *)freya_vec_get(
                    &method.params, i);
                FREYA_VEC_PUSH(parser->arena, &shadowed,
                               const char *, param->name);
            }
            rewrite_fields(parser, body, &decl, &shadowed);
            freya_vec_init(&guards, sizeof(FreyaExpr *));
            freya_vec_init(&bodies, sizeof(FreyaExpr *));
            FREYA_VEC_PUSH(parser->arena, &bodies, FreyaExpr *,
                           body);
            for (i = 1; i < method.params.count; i++) {
                FreyaParam *param = (FreyaParam *)freya_vec_get(
                    &method.params, i);
                if (param->type == NULL) {
                    param->type = infer_from_uses(
                        parser, param->name, &guards, &bodies,
                        method_name->span);
                }
            }
            if (method.params.count == 1) {
                method.is_property = 1;
            }
            stmt = freya_parser_new_stmt(parser, FREYA_STMT_RETURN,
                                         method_name->span);
            stmt->expr = body;
            FREYA_VEC_PUSH(parser->arena, &method.body, FreyaStmt *,
                           stmt);
            FREYA_VEC_PUSH(parser->arena, &impl.methods,
                           FreyaFunction, method);
            skip_newlines(parser);
            if (parser->suppress) {
                freya_parser_synchronize_member(parser);
            }
        }
        freya_parser_expect(parser, FREYA_TOK_END,
                            "'end' to close the concise class");
    }
    for (i = 0; i < impl.methods.count; i++) {
        FreyaFunction *method =
            (FreyaFunction *)freya_vec_get(&impl.methods, i);
        if (method->is_constructor) {
            freya_parser_finish_constructor(parser, method, &decl);
        }
    }
    FREYA_VEC_PUSH(parser->arena, &program->structs,
                   FreyaStructDecl, decl);
    FREYA_VEC_PUSH(parser->arena, &program->impls, FreyaImplDecl,
                   impl);
}

void freya_parser_parse_concise_decl(Parser *parser,
                                     FreyaProgram *program,
                                     int is_pub) {
    const FreyaToken *name = peek(parser);
    if (peek_at(parser, 1)->kind == FREYA_TOK_ASSIGN &&
        peek_at(parser, 2)->kind == FREYA_TOK_IDENT &&
        strcmp(peek_at(parser, 2)->text, "class") == 0) {
        advance(parser); /* name */
        advance(parser); /* = */
        parse_concise_class(parser, program, name, is_pub);
        return;
    }
    parse_equations(parser, program, name, is_pub);
}

/* The header must be the first declaration in the file:
   enable: concise; */
int freya_parser_concise_header(Parser *parser) {
    const FreyaToken *enable = peek(parser);
    if (!check(parser, FREYA_TOK_IDENT) ||
        strcmp(enable->text, "enable") != 0 ||
        peek_at(parser, 1)->kind != FREYA_TOK_COLON) {
        return 0;
    }
    advance(parser); /* enable */
    advance(parser); /* : */
    if (!check(parser, FREYA_TOK_IDENT)) {
        freya_parser_error_at(parser, peek(parser)->span,
                              "expected a mode name after "
                              "'enable:'");
        return 1;
    }
    if (strcmp(peek(parser)->text, "concise") != 0) {
        freya_parser_error_at(parser, peek(parser)->span,
                              "unknown mode; the only mode is "
                              "'enable: concise;'");
        advance(parser);
    } else {
        advance(parser); /* concise */
        parser->concise = 1;
    }
    freya_parser_expect(parser, FREYA_TOK_SEMICOLON,
                        "';' after 'enable: concise'");
    return 1;
}
