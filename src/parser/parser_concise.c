#include "parser/internal.h"

#include <ctype.h>
#include <string.h>

/* Concise mode: an opt-in, symbol-heavy surface syntax enabled
   per file by the header `enable: concise;`. Everything here
   desugars to the ordinary AST (functions, lambdas, method
   calls, match), so the checker, IR, VM, JIT, and C++ codegen
   never know the mode exists and semantics cannot drift.
   Inference is local only: lambda parameters from the expected
   type, var bindings from the initializer, equation parameters
   from patterns or their first constraining use, and return
   types from the body. Anything ambiguous is a diagnostic
   asking for an annotation, never a guess. */

static int is_prelude_name(const char *name) {
    static const char *const NAMES[] = {
        "map", "filter", "fold", "sum", "collect",
        "count", "even", "odd",
    };
    return FREYA_PARSER_TEXT_IN(name, NAMES);
}

/* Element type a closure argument pins down, or int by
   defaulting (the concise prelude is numeric-first; other
   element types use the explicit method form). */
FreyaType *freya_parser_concise_closure_elem(Parser *parser, FreyaExpr *closure,
                               FreyaSpan span) {
    if (closure->kind == FREYA_EXPR_LAMBDA &&
        closure->lambda->params.count == 1) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&closure->lambda->params, 0);
        if (param->type != NULL) {
            return param->type;
        }
    }
    return freya_parser_new_type(parser, FREYA_TYPE_INT, span);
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
   Point 3 4 is new Point(3, 4), Some x is Some(x), and any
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
            FreyaType *elem = freya_parser_concise_closure_elem(parser, closure, span);
            result = freya_parser_make_inferred_lambda(
                parser, "$xs", freya_parser_make_array_type(parser, elem, span),
                freya_parser_make_method_expr(parser, freya_parser_make_name_expr(parser, "$xs", span),
                            method, closure, span),
                span);
            return result;
        }
        result = freya_parser_make_method_expr(parser,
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
                                  : freya_parser_make_int_expr(parser, 0, span,
                                               FREYA_TYPE_INT);
            FreyaExpr *call = freya_parser_make_method_expr(
                parser, freya_parser_make_name_expr(parser, "$xs", span), "fold", init,
                span);
            FREYA_VEC_PUSH(parser->arena, &call->args, FreyaExpr *,
                           closure);
            FREYA_VEC_PUSH(parser->arena, &call->arg_names,
                           const char *, NULL);
            result = freya_parser_make_inferred_lambda(
                parser, "$xs",
                freya_parser_make_array_type(parser, freya_parser_new_type(parser, FREYA_TYPE_INT,
                                           span),
                         span),
                call, span);
            return result;
        }
        result = freya_parser_make_method_expr(parser,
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
        expr->is_new_expr = 1; /* concise juxtaposition form */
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
                FreyaExpr *result = freya_parser_make_method_expr(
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
    return freya_parser_make_call_expr(parser, callee, args, span);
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
                               freya_parser_make_name_expr(parser, "$x", span)));
    return freya_parser_make_inferred_lambda(parser, "$x", param_type, body, span);
}

/* Prelude names used as values. The numeric default is int;
   other element types keep the explicit method form. */
FreyaExpr *freya_parser_concise_prelude(Parser *parser,
                                       const FreyaToken *name) {
    FreyaSpan span = name->span;
    FreyaType *int_type = freya_parser_new_type(parser, FREYA_TYPE_INT, span);
    if (strcmp(name->text, "even") == 0 ||
        strcmp(name->text, "odd") == 0) {
        FreyaExpr *body = freya_parser_make_binary_expr(
            parser,
            strcmp(name->text, "even") == 0 ? FREYA_OP_EQ
                                            : FREYA_OP_NE,
            freya_parser_make_binary_expr(parser, FREYA_OP_MOD,
                        freya_parser_make_name_expr(parser, "$x", span),
                        freya_parser_make_int_expr(parser, 2, span,
                                               FREYA_TYPE_INT), span),
            freya_parser_make_int_expr(parser, 0, span,
                                               FREYA_TYPE_INT), span);
        return freya_parser_make_inferred_lambda(parser, "$x", int_type, body, span);
    }
    if (strcmp(name->text, "sum") == 0 ||
        strcmp(name->text, "count") == 0) {
        return freya_parser_make_inferred_lambda(
            parser, "$xs", freya_parser_make_array_type(parser, int_type, span),
            freya_parser_make_method_expr(parser, freya_parser_make_name_expr(parser, "$xs", span),
                        name->text, NULL, span),
            span);
    }
    if (strcmp(name->text, "collect") == 0) {
        return freya_parser_make_inferred_lambda(
            parser, "$xs", freya_parser_make_iterator_type(parser, int_type, span),
            freya_parser_make_method_expr(parser, freya_parser_make_name_expr(parser, "$xs", span),
                        "collect", NULL, span),
            span);
    }
    if (strcmp(name->text, "map") == 0 ||
        strcmp(name->text, "filter") == 0) {
        FreyaType *closure_type = freya_parser_make_fn_type(
            parser, int_type,
            strcmp(name->text, "map") == 0
                ? int_type
                : freya_parser_new_type(parser, FREYA_TYPE_BOOL, span),
            span);
        FreyaExpr *inner = freya_parser_make_inferred_lambda(
            parser, "$xs", freya_parser_make_array_type(parser, int_type, span),
            freya_parser_make_method_expr(parser, freya_parser_make_name_expr(parser, "$xs", span),
                        name->text, freya_parser_make_name_expr(parser, "$f", span),
                        span),
            span);
        return freya_parser_make_inferred_lambda(parser, "$f", closure_type, inner, span);
    }
    if (strcmp(name->text, "fold") == 0) {
        FreyaType *closure_type = freya_parser_new_type(
            parser, FREYA_TYPE_FUNCTION, span);
        FreyaExpr *call;
        FreyaExpr *inner;
        FREYA_VEC_PUSH(parser->arena, &closure_type->params,
                       FreyaType *, int_type);
        FREYA_VEC_PUSH(parser->arena, &closure_type->params,
                       FreyaType *, int_type);
        closure_type->return_type = int_type;
        call = freya_parser_make_method_expr(parser, freya_parser_make_name_expr(parser, "$xs", span),
                           "fold", freya_parser_make_name_expr(parser, "$init", span),
                           span);
        FREYA_VEC_PUSH(parser->arena, &call->args, FreyaExpr *,
                       freya_parser_make_name_expr(parser, "$f", span));
        FREYA_VEC_PUSH(parser->arena, &call->arg_names, const char *,
                       NULL);
        inner = freya_parser_make_inferred_lambda(parser, "$xs",
                            freya_parser_make_array_type(parser, int_type, span), call,
                            span);
        inner = freya_parser_make_inferred_lambda(parser, "$init", int_type, inner, span);
        return freya_parser_make_inferred_lambda(parser, "$f", closure_type, inner, span);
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
    /* Each parameter desugars to one nested lambda, so the
       parameter count is AST nesting depth: 20000 parameters
       built a 20000-deep lambda chain iteratively and the
       recursive walks overflowed on it. Parameters past the
       nesting budget are refused with one diagnostic and
       dropped from the desugaring; the body then parses at
       the depth the kept parameters will wrap it in, so the
       total stays inside the same limit as every other
       nesting form. */
    int budget = FREYA_MAX_EXPR_DEPTH - parser->depth;
    FreyaSpan excess_span = span;
    if (budget < 1) {
        budget = 1;
    }
    freya_vec_init(&params, sizeof(FreyaParam));
    while (check(parser, FREYA_TOK_IDENT)) {
        const FreyaToken *param_name = advance(parser);
        if (params.count == (size_t)budget) {
            excess_span = param_name->span;
        }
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
            FREYA_DIAG_PARSE_EXPECTED,
                              "a concise lambda needs at least "
                              "one parameter before '->'");
    }
    if (params.count > (size_t)budget) {
        freya_parser_error_at(parser, excess_span,
                              FREYA_DIAG_PARSE_TOO_DEEP,
                              "expression is nested too deeply");
        params.count = (size_t)budget;
    }
    freya_parser_expect(parser, FREYA_TOK_ARROW,
                        "'->' after the lambda parameters");
    skip_newlines(parser);
    parser->depth += (int)params.count;
    body = freya_parser_parse_expr(parser);
    parser->depth -= (int)params.count;
    result = body;
    for (i = params.count; i-- > 0;) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&params, i);
        result = freya_parser_make_inferred_lambda(parser, param->name, param->type,
                             result, span);
    }
    return result;
}

FreyaType *freya_parser_concise_literal_type(Parser *parser, const FreyaExpr *expr) {
    switch (expr->kind) {
    case FREYA_EXPR_INT:
        return freya_parser_new_type(parser,
                         expr->literal_kind == FREYA_TYPE_VOID
                             ? FREYA_TYPE_INT
                             : expr->literal_kind,
                         expr->span);
    case FREYA_EXPR_FLOAT:
        return freya_parser_new_type(parser,
                         expr->literal_kind == FREYA_TYPE_VOID
                             ? FREYA_TYPE_FLOAT
                             : expr->literal_kind,
                         expr->span);
    case FREYA_EXPR_BOOL:
        return freya_parser_new_type(parser, FREYA_TYPE_BOOL, expr->span);
    case FREYA_EXPR_STRING:
        return freya_parser_new_type(parser, FREYA_TYPE_STRING, expr->span);
    default:
        return NULL;
    }
}

/* Operator sections: (+1), (>0), (^2), (2*). Speculative: a
   parenthesized expression that is not a section rolls back
   and parses normally. */
FreyaExpr *freya_parser_concise_section(Parser *parser) {
    size_t saved_pos = parser->pos;
    FreyaDiagMark saved_diags = freya_diag_mark(parser->diags);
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
    if (freya_parser_section_op(peek(parser)->kind, &op)) {
        advance(parser);
        skip_newlines(parser);
        if (match(parser, FREYA_TOK_RPAREN)) {
            /* Operator section: (+) is a two-parameter anonymous
               function returning x + y. */
            body = freya_parser_make_binary_expr(parser, op,
                               freya_parser_make_name_expr(parser, "$x", span),
                               freya_parser_make_name_expr(parser, "$y", span), span);
            return freya_parser_make_operator_lambda(parser, body, span);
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
            body = freya_parser_make_binary_expr(parser, op,
                               freya_parser_make_name_expr(parser, "$x", span),
                               operand, span);
            return freya_parser_make_inferred_lambda(parser, "$x",
                               freya_parser_concise_literal_type(parser, operand), body,
                               span);
        }
    } else {
        parser->depth++;
        operand = freya_parser_parse_postfix(parser);
        parser->depth--;
        skip_newlines(parser);
        if (freya_parser_section_op(peek(parser)->kind, &op)) {
            advance(parser);
            skip_newlines(parser);
            if (match(parser, FREYA_TOK_RPAREN) &&
                parser->error_count == saved_errors) {
                body = freya_parser_make_binary_expr(parser, op, operand,
                                   freya_parser_make_name_expr(parser, "$x", span),
                                   span);
                return freya_parser_make_inferred_lambda(parser, "$x",
                                   freya_parser_concise_literal_type(parser, operand),
                                   body, span);
            }
        }
    }
    parser->pos = saved_pos;
    freya_diag_rollback(parser->arena, parser->diags, saved_diags);
    parser->failed = saved_failed;
    parser->suppress = saved_suppress;
    parser->error_count = saved_errors;
    parser->pending_gt = saved_pending_gt;
    return NULL;
}

/* do ... end: a statement block as an expression, desugared
   to an immediately invoked zero-parameter lambda. A return
   inside yields the block value. */
FreyaExpr *freya_parser_concise_do(Parser *parser, FreyaSpan span) {
    FreyaFunction *function =
        freya_parser_new_function(parser, "<lambda>", span);
    FreyaExpr *lambda;
    FreyaVec args;
    function->is_lambda = 1;
    function->return_inferred = 1;
    function->return_type =
        freya_parser_new_type(parser, FREYA_TYPE_ERROR, span);
    skip_newlines(parser);
    freya_parser_parse_block(parser, &function->body);
    freya_parser_expect(parser, FREYA_TOK_END,
                        "'end' after do block");
    lambda = freya_parser_make_lambda_expr(parser, function, span);
    freya_vec_init(&args, sizeof(FreyaExpr *));
    {
        FreyaExpr *call = freya_parser_make_call_expr(parser, lambda, &args, span);
        call->concise_application = 0;
        return call;
    }
}

/* var x = e in body, desugared to a match so the binding type
   comes from the initializer with no new AST. A mutable var
   binding desugars to an immediately invoked lambda whose body
   declares the mutable binding and returns the body value, so
   assignment and capture see an ordinary mutable local. */
FreyaExpr *freya_parser_concise_var(Parser *parser, int is_mutable,
                                    FreyaSpan span) {
    const FreyaToken *name;
    /* Entry check like the other recursive forms: a comma
       chain of bindings recurses here once per binding and
       desugars to one nested match or lambda per binding, so
       an unbounded chain overflows the parser and then every
       later walk. Returning a dummy unwinds the bounded
       frames and recovery synchronizes on the rest. */
    if (parser->depth > FREYA_MAX_EXPR_DEPTH) {
        freya_parser_error_at(parser, peek(parser)->span,
                              FREYA_DIAG_PARSE_TOO_DEEP,
                              "expression is nested too deeply");
        return freya_parser_new_expr(parser, FREYA_EXPR_INT,
                                     peek(parser)->span);
    }
    name =
        freya_parser_expect(parser, FREYA_TOK_IDENT,
                            "a binding name after 'var'");
    FreyaType *annotation = NULL;
    FreyaExpr *value;
    FreyaExpr *body;
    if (match(parser, FREYA_TOK_COLON)) {
        annotation = freya_parser_parse_type(parser);
    }
    freya_parser_expect(parser, FREYA_TOK_ASSIGN,
                        "'=' before the var initializer");
    skip_newlines(parser);
    parser->no_in++;
    parser->depth++;
    value = freya_parser_parse_expr(parser);
    parser->depth--;
    parser->no_in--;
    if (match(parser, FREYA_TOK_COMMA)) {
        /* var a = 1, b = 2 in body: the next binding may carry
           its own mutability prefix. */
        int next_mutable = 0;
        if (check(parser, FREYA_TOK_MUTABLE)) {
            advance(parser);
            next_mutable = 1;
            if (!match(parser, FREYA_TOK_VAR)) {
                freya_parser_error_ex(
                    parser, peek(parser)->span, FREYA_DIAG_PARSE_EXPECTED,
                    "expected 'var' after 'mutable'",
                    "write 'mutable var name = value in body'",
                    "expected 'var' after 'mutable', found a "
                    "binding name");
            }
        } else if (check(parser, FREYA_TOK_VAR)) {
            advance(parser);
        } else if (check(parser, FREYA_TOK_LET)) {
            freya_parser_error_let(parser, peek(parser)->span);
            advance(parser);
        }
        parser->depth++;
        body = freya_parser_concise_var(parser, next_mutable, span);
        parser->depth--;
    } else {
        if (!(check(parser, FREYA_TOK_IDENT) &&
              strcmp(peek(parser)->text, "in") == 0) &&
            !check(parser, FREYA_TOK_IN)) {
            freya_parser_error_at(parser, peek(parser)->span,
                FREYA_DIAG_PARSE_EXPECTED,
                                  "expected 'in' after the var "
                                  "initializer");
        } else {
            advance(parser);
        }
        skip_newlines(parser);
        parser->depth++;
        body = freya_parser_parse_expr(parser);
        parser->depth--;
    }
    if (is_mutable || annotation != NULL) {
        FreyaFunction *function =
            freya_parser_new_function(parser, "<lambda>", span);
        FreyaStmt *decl = freya_parser_new_stmt(
            parser, FREYA_STMT_VAR, span);
        FreyaStmt *result = freya_parser_new_stmt(
            parser, FREYA_STMT_RETURN, span);
        FreyaVec args;
        function->is_lambda = 1;
        function->return_inferred = 1;
        function->return_type =
            freya_parser_new_type(parser, FREYA_TYPE_ERROR, span);
        decl->name = name->text;
        decl->name_span = name->span;
        decl->declared = annotation;
        decl->is_mutable = is_mutable;
        decl->expr = value;
        result->expr = body;
        FREYA_VEC_PUSH(parser->arena, &function->body, FreyaStmt *,
                       decl);
        FREYA_VEC_PUSH(parser->arena, &function->body, FreyaStmt *,
                       result);
        freya_vec_init(&args, sizeof(FreyaExpr *));
        return freya_parser_make_call_expr(
            parser,
            freya_parser_make_lambda_expr(parser, function, span),
            &args, span);
    }
    {
        FreyaExpr *match_expr =
            freya_parser_new_expr(parser, FREYA_EXPR_MATCH, span);
        FreyaMatchArm arm;
        match_expr->left = value;
        memset(&arm, 0, sizeof arm);
        arm.pattern = freya_parser_new_pattern(
            parser, FREYA_PATTERN_BINDING, name->span);
        arm.pattern->name = name->text;
        arm.span = name->span;
        arm.value = body;
        freya_vec_init(&arm.body, sizeof(FreyaStmt *));
        FREYA_VEC_PUSH(parser->arena, &match_expr->arms,
                       FreyaMatchArm, arm);
        return match_expr;
    }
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
                    FREYA_DIAG_PARSE_INVALID_DECLARATION,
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
        result = freya_parser_make_method_expr(
            parser, result, "filter",
            freya_parser_make_inferred_lambda(parser, name->text, NULL, guard, span),
            span);
        skip_newlines(parser);
    }
    skip_newlines(parser);
    freya_parser_expect(parser, FREYA_TOK_RBRACKET,
                        "']' to close the comprehension");
    result = freya_parser_make_method_expr(
        parser, result, "map",
        freya_parser_make_inferred_lambda(parser, name->text, NULL, element, span), span);
    return freya_parser_make_method_expr(parser, result, "collect", NULL, span);
}

