#include "checker/internal.h"

/* Anonymous function checking: capture validation, concise
   parameter inference from the first constraining use, and
   the lambda body check behind freya_checker_check_lambda. */

/* Local inference for a concise lambda parameter with no
   annotation and no expected type: the first constraining
   use in the body. A call argument pins the parameter to the
   callee's declared parameter type, an iterator-method
   receiver to an array of the closure element type, a binary
   operand to the other operand's literal type; numeric uses
   default to int. No constraint means the caller diagnoses
   and asks for an annotation. */
typedef struct {
    FreyaChecker *checker;
    const char *name;
    FreyaType *found;
    int numeric;
} LambdaInferScan;

static int scan_is_name(const FreyaExpr *expr, const char *name) {
    return expr != NULL && expr->kind == FREYA_EXPR_NAME &&
           expr->text != NULL && strcmp(expr->text, name) == 0;
}

static FreyaType *scan_literal_type(FreyaChecker *checker,
                                    const FreyaExpr *expr) {
    switch (expr->kind) {
    case FREYA_EXPR_INT:
        return make_kind(checker,
                         expr->literal_kind == FREYA_TYPE_VOID
                             ? FREYA_TYPE_INT
                             : expr->literal_kind,
                         expr->span);
    case FREYA_EXPR_FLOAT:
        return make_kind(checker,
                         expr->literal_kind == FREYA_TYPE_VOID
                             ? FREYA_TYPE_FLOAT
                             : expr->literal_kind,
                         expr->span);
    case FREYA_EXPR_BOOL:
        return make_kind(checker, FREYA_TYPE_BOOL, expr->span);
    case FREYA_EXPR_STRING:
        return make_kind(checker, FREYA_TYPE_STRING, expr->span);
    default:
        return NULL;
    }
}

static void scan_expr(LambdaInferScan *scan, FreyaExpr *expr);
static void scan_stmt(LambdaInferScan *scan, FreyaStmt *stmt);
static FreyaType *infer_lambda_param(FreyaChecker *checker,
                                     FreyaFunction *function,
                                     const char *name,
                                     FreyaSpan span);

static void scan_call(LambdaInferScan *scan, FreyaExpr *expr) {
    /* Flatten a juxtaposition chain: add 1 $x is a call of a
       call, and $x sits at parameter position 1 of add. */
    FreyaExpr *chain[32];
    FreyaExpr *args[32];
    size_t chain_count = 0;
    size_t arg_count = 0;
    size_t i;
    FreyaExpr *callee = expr;
    while (callee != NULL && callee->kind == FREYA_EXPR_CALL &&
           callee->concise_application && chain_count < 32) {
        chain[chain_count++] = callee;
        callee = callee->left;
    }
    if (chain_count == 0) {
        chain[chain_count++] = expr;
        callee = expr->left;
    }
    for (i = chain_count; i-- > 0;) {
        size_t j;
        for (j = 0; j < chain[i]->args.count && arg_count < 32;
             j++) {
            args[arg_count++] =
                *(FreyaExpr **)freya_vec_get(&chain[i]->args, j);
        }
    }
    if (callee == NULL) {
        return;
    }
    if (callee->kind == FREYA_EXPR_NAME && callee->text != NULL) {
        const FreyaFunction *function = freya_checker_find_function(
            scan->checker, callee->text);
        if (function != NULL) {
            for (i = 0; i < arg_count &&
                        i < function->params.count;
                 i++) {
                const FreyaParam *param =
                    (const FreyaParam *)freya_vec_get(
                        &function->params, i);
                if (scan_is_name(args[i], scan->name) &&
                    param->type != NULL && !param->is_variadic &&
                    scan->found == NULL) {
                    scan->found = param->type;
                }
            }
        }
        if (strcmp(callee->text, "sqrt") == 0 && arg_count == 1 &&
            scan_is_name(args[0], scan->name) &&
            scan->found == NULL) {
            scan->found = make_kind(scan->checker, FREYA_TYPE_FLOAT,
                                    expr->span);
        }
    }
    if (callee->kind == FREYA_EXPR_LAMBDA &&
        callee->lambda != NULL) {
        FreyaFunction *function = callee->lambda;
        for (i = 0; i < arg_count && i < function->params.count;
             i++) {
            FreyaParam *param =
                (FreyaParam *)freya_vec_get(&function->params, i);
            if (scan_is_name(args[i], scan->name) &&
                scan->found == NULL) {
                if (param->type == NULL) {
                    param->type = infer_lambda_param(
                        scan->checker, function, param->name,
                        param->span);
                }
                scan->found = param->type;
            }
        }
    }
}

static void scan_method(LambdaInferScan *scan, FreyaExpr *expr) {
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
    if (!scan_is_name(expr->left, scan->name) || expr->text == NULL) {
        return;
    }
    for (i = 0;
         i < sizeof ITERATOR_METHODS / sizeof ITERATOR_METHODS[0];
         i++) {
        if (strcmp(expr->text, ITERATOR_METHODS[i]) == 0) {
            FreyaType *elem =
                make_kind(scan->checker, FREYA_TYPE_INT, expr->span);
            if (expr->args.count > 0) {
                FreyaExpr *closure =
                    *(FreyaExpr **)freya_vec_get(&expr->args, 0);
                if (closure->kind == FREYA_EXPR_LAMBDA &&
                    closure->lambda->params.count == 1) {
                    FreyaParam *param =
                        (FreyaParam *)freya_vec_get(
                            &closure->lambda->params, 0);
                    if (param->type != NULL) {
                        elem = param->type;
                    }
                }
            }
            if (scan->found == NULL) {
                scan->found = freya_checker_array_of(scan->checker, elem,
                                       expr->span);
            }
            return;
        }
    }
    for (i = 0;
         i < sizeof STRING_METHODS / sizeof STRING_METHODS[0];
         i++) {
        if (strcmp(expr->text, STRING_METHODS[i]) == 0 &&
            scan->found == NULL) {
            scan->found = make_kind(scan->checker,
                                    FREYA_TYPE_STRING, expr->span);
            return;
        }
    }
}

static void scan_expr(LambdaInferScan *scan, FreyaExpr *expr) {
    size_t i;
    if (expr == NULL) {
        return;
    }
    if (expr->kind == FREYA_EXPR_BINARY) {
        FreyaExpr *other = NULL;
        if (scan_is_name(expr->left, scan->name)) {
            other = expr->right;
        } else if (scan_is_name(expr->right, scan->name)) {
            other = expr->left;
        }
        if (other != NULL) {
            FreyaType *type =
                scan_literal_type(scan->checker, other);
            if (type != NULL && scan->found == NULL) {
                scan->found = type;
            }
            if (expr->op == FREYA_OP_ADD ||
                expr->op == FREYA_OP_SUB ||
                expr->op == FREYA_OP_MUL ||
                expr->op == FREYA_OP_DIV ||
                expr->op == FREYA_OP_MOD ||
                expr->op == FREYA_OP_POW ||
                expr->op == FREYA_OP_FLOOR_DIV) {
                scan->numeric = 1;
            }
        }
    }
    if (expr->kind == FREYA_EXPR_CALL) {
        scan_call(scan, expr);
    }
    if (expr->kind == FREYA_EXPR_METHOD_CALL) {
        scan_method(scan, expr);
    }
    if (expr->kind == FREYA_EXPR_UNARY &&
        scan_is_name(expr->left, scan->name)) {
        if (expr->op == FREYA_OP_NOT && scan->found == NULL) {
            scan->found = make_kind(scan->checker, FREYA_TYPE_BOOL,
                                    expr->span);
        } else {
            scan->numeric = 1;
        }
    }
    if (expr->kind == FREYA_EXPR_TERNARY &&
        scan_is_name(expr->left, scan->name) &&
        scan->found == NULL) {
        scan->found = make_kind(scan->checker, FREYA_TYPE_BOOL,
                                expr->span);
    }
    if (expr->kind == FREYA_EXPR_INDEX) {
        if (scan_is_name(expr->left, scan->name) &&
            scan->found == NULL) {
            scan->found = freya_checker_array_of(
                scan->checker,
                make_kind(scan->checker, FREYA_TYPE_INT, expr->span),
                expr->span);
        }
        if (scan_is_name(expr->right, scan->name)) {
            scan->numeric = 1;
        }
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

static void scan_stmt(LambdaInferScan *scan, FreyaStmt *stmt) {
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
    for (i = 0; i < stmt->select_arms.count; i++) {
        FreyaSelectArm *arm =
            (FreyaSelectArm *)freya_vec_get(&stmt->select_arms, i);
        size_t j;
        scan_expr(scan, arm->channel);
        scan_expr(scan, arm->value);
        for (j = 0; j < arm->body.count; j++) {
            scan_stmt(scan,
                      *(FreyaStmt **)freya_vec_get(&arm->body, j));
        }
    }
}

static FreyaType *infer_lambda_param(FreyaChecker *checker,
                                     FreyaFunction *function,
                                     const char *name,
                                     FreyaSpan span) {
    LambdaInferScan scan;
    size_t i;
    scan.checker = checker;
    scan.name = name;
    scan.found = NULL;
    scan.numeric = 0;
    for (i = 0; i < function->body.count; i++) {
        scan_stmt(&scan,
                  *(FreyaStmt **)freya_vec_get(&function->body, i));
    }
    if (scan.found != NULL) {
        return scan.found;
    }
    if (scan.numeric) {
        return make_kind(checker, FREYA_TYPE_INT, span);
    }
    return NULL;
}

/* Validates a source [capture ...] list against the enclosing
   scope, before the parameters enter it: every name must be a
   local binding (self included), declared once, and distinct
   from the parameters. Unused captures are diagnosed after
   the body, in freya_checker_check_lambda. */
static void validate_declared_captures(FreyaChecker *checker,
                                       FreyaFunction *function) {
    size_t i;
    if (function->capture_mode != FREYA_CAPTURE_EXPLICIT) {
        return;
    }
    for (i = 0; i < function->declared_captures.count; i++) {
        FreyaCaptureDecl *decl = (FreyaCaptureDecl *)freya_vec_get(
            &function->declared_captures, i);
        size_t j;
        for (j = 0; j < i; j++) {
            if (strcmp(decl->name,
                       ((FreyaCaptureDecl *)freya_vec_get(
                            &function->declared_captures, j))
                           ->name) == 0) {
                freya_checker_diag_ex(
                    checker, decl->span,
                        FREYA_DIAG_CAPTURE_INVALID, "duplicate capture",
                    "name each captured binding once in the "
                    "capture list",
                    "capture '%s' is declared twice in the "
                    "capture list",
                    decl->name);
            }
        }
        for (j = 0; j < function->params.count; j++) {
            if (strcmp(decl->name,
                       ((FreyaParam *)freya_vec_get(
                            &function->params, j))
                           ->name) == 0) {
                freya_checker_diag_ex(
                    checker, decl->span, FREYA_DIAG_CAPTURE_INVALID,
                    "capture conflicts with parameter",
                    "rename the parameter or drop the capture; "
                    "the parameter shadows the outer binding",
                    "capture '%s' conflicts with the parameter "
                    "of the same name",
                    decl->name);
            }
        }
        if (freya_checker_find_symbol(checker, decl->name) == NULL) {
            if (strcmp(decl->name, "self") == 0) {
                freya_checker_diag_ex(
                    checker, decl->span,
                        FREYA_DIAG_CAPTURE_INVALID, "capture of 'self'",
                    "write '[capture self]' only inside a "
                    "method, where 'self' is a binding",
                    "capture 'self' has no binding here; 'self' "
                    "is captured explicitly inside a method");
            } else if (freya_checker_find_function(checker,
                                                   decl->name) !=
                           NULL ||
                       freya_checker_find_const(checker,
                                                decl->name) !=
                           NULL ||
                       freya_checker_is_builtin_name(decl->name)) {
                freya_checker_diag_ex(
                    checker, decl->span,
                        FREYA_DIAG_CAPTURE_INVALID, "capture of a global",
                    "remove it from the capture list; only "
                    "local bindings are captured, and functions "
                    "and constants are used directly",
                    "capture '%s' does not name a local "
                    "binding; only local bindings are captured",
                    decl->name);
            } else {
                const char *suggestion =
                    freya_checker_suggest_name(checker, decl->name);
                char help[256];
                if (suggestion != NULL) {
                    snprintf(help, sizeof help,
                             "did you mean '[capture %s]'?",
                             suggestion);
                } else {
                    snprintf(help, sizeof help,
                             "capture a binding declared in the "
                             "enclosing scope, as in '[capture "
                             "total]'");
                }
                freya_checker_diag_ex(
                    checker, decl->span,
                        FREYA_DIAG_CAPTURE_INVALID, "unknown capture", help,
                    "capture '%s' does not name a binding in "
                    "the enclosing scope",
                    decl->name);
            }
        }
    }
}

FreyaType *freya_checker_check_lambda(FreyaChecker *checker,
                                      FreyaExpr *expr,
                                      FreyaType *expected) {
    FreyaFunction *function = expr->lambda;
    FreyaType *saved_return = checker->return_type;
    FreyaType *saved_yield = checker->yield_type;
    int saved_async = checker->in_async;
    int saved_unsafe = checker->in_unsafe;
    const char *saved_name = checker->function_name;
    int saved_loop = checker->loop_depth;
    size_t mark;
    size_t i;
    int returns;
    FreyaType *saved_inferred = checker->inferred_return;
    if (expected != NULL && expected->kind == FREYA_TYPE_FUNCTION) {
        for (i = 0; i < function->params.count &&
                    i < expected->params.count;
             i++) {
            FreyaParam *param =
                (FreyaParam *)freya_vec_get(&function->params, i);
            if (param->type == NULL) {
                param->type = *(FreyaType **)freya_vec_get(
                    &expected->params, i);
            }
        }
        if (function->return_inferred &&
            expected->return_type != NULL &&
            expected->return_type->kind != FREYA_TYPE_ERROR) {
            function->return_type = expected->return_type;
            function->return_inferred = 0;
        }
    }
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        if (param->type == NULL) {
            param->type = infer_lambda_param(checker, function,
                                             param->name,
                                             param->span);
        }
        if (param->type == NULL) {
            if (param->annotation_missing) {
                char what[192];
                char prefix[224];
                snprintf(what, sizeof what, "parameter '%s'",
                         param->name);
                snprintf(prefix, sizeof prefix, "%s%s",
                         param->is_mutable ? "mutable var " : "",
                         param->name);
                freya_checker_diag_missing_annotation(
                    checker, param->span, what, NULL, prefix, "");
            } else {
                freya_checker_diag_ex(
                    checker, param->span,
                        FREYA_DIAG_TYPE_MISSING_ANNOTATION,
                        "missing type annotation",
                    "annotate it, as in 'anonymous function "
                    "(name: int) -> int:', "
                    "or use it where the expected type is "
                    "known",
                    "cannot infer the type of parameter '%s'; "
                    "annotate it or use it where the "
                    "expected type is known",
                    param->name);
            }
            param->type = freya_checker_make_type(
                checker, FREYA_TYPE_INT, param->span);
        } else if (param->annotation_missing) {
            /* Explicit mode: an expected type does not excuse a
               missing annotation. */
            char what[192];
            char prefix[224];
            snprintf(what, sizeof what, "parameter '%s'",
                     param->name);
            snprintf(prefix, sizeof prefix, "%s%s",
                     param->is_mutable ? "mutable var " : "",
                     param->name);
            freya_checker_diag_missing_annotation(
                checker, param->span, what, param->type, prefix,
                "");
        }
    }
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        size_t j;
        freya_checker_validate_type(checker, param->type, 0, "a parameter");
        for (j = 0; j < i; j++) {
            if (strcmp(param->name,
                       ((FreyaParam *)freya_vec_get(&function->params, j))
                           ->name) == 0) {
                freya_checker_diag(checker, param->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                                   "parameter '%s' is declared twice",
                                   param->name);
            }
        }
    }
    freya_checker_validate_type(checker, function->return_type, 1,
                                "a return type");
    if (function->return_annotation_missing) {
        freya_checker_diag_ex(
            checker, expr->span,
                FREYA_DIAG_TYPE_MISSING_ANNOTATION, "missing type annotation",
            "write 'anonymous function (...) -> type:'; "
            "return annotations are "
            "required outside concise mode",
            "missing return type annotation for anonymous "
            "function: expected "
            "an explicit '-> type' annotation, found none");
    }
    if (function->is_generator &&
        function->return_type->kind != FREYA_TYPE_ITERATOR) {
        char name_buffer[160];
        freya_checker_diag(
            checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
            "a generator anonymous function must return "
            "Iterator<T>, found %s",
            freya_type_name(function->return_type, name_buffer,
                            sizeof name_buffer));
    }
    if (function->is_async &&
        function->return_type->kind != FREYA_TYPE_FUTURE) {
        char name_buffer[160];
        freya_checker_diag(
            checker, expr->span, FREYA_DIAG_CONCURRENCY_ASYNC,
            "an async anonymous function must return "
            "Future<T>, found %s",
            freya_type_name(function->return_type, name_buffer,
                            sizeof name_buffer));
    }
    validate_declared_captures(checker, function);
    FREYA_VEC_PUSH(checker->arena, &checker->lambdas, FreyaExpr *, expr);
    mark = freya_checker_scope_enter(checker);
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        freya_checker_declare_symbol_flag(checker, param->name, param->type,
                                          param->is_mutable, param->span,
                                          &param->is_captured);
    }
    checker->inferred_return = NULL;
    checker->return_type =
        function->return_inferred
            ? NULL
            : function->is_async &&
                      function->return_type->kind ==
                          FREYA_TYPE_FUTURE
                  ? function->return_type->elem
                  : function->return_type;
    checker->in_async = function->is_async;
    checker->in_unsafe = 0;
    checker->yield_type =
        function->is_generator &&
                function->return_type->kind == FREYA_TYPE_ITERATOR
            ? function->return_type->elem
            : NULL;
    checker->function_name = "<lambda>";
    checker->loop_depth = 0;
    {
        int saved_constructor = checker->current_is_constructor;
        checker->current_is_constructor = 0;
        returns = freya_checker_check_block(checker, &function->body);
        checker->current_is_constructor = saved_constructor;
    }
    if (function->return_inferred) {
        function->return_type =
            checker->inferred_return != NULL
                ? checker->inferred_return
                : freya_checker_make_type(checker, FREYA_TYPE_VOID,
                                          expr->span);
        function->return_inferred = 0;
    }
    checker->inferred_return = saved_inferred;
    checker->return_type = saved_return;
    checker->yield_type = saved_yield;
    checker->in_async = saved_async;
    checker->in_unsafe = saved_unsafe;
    checker->function_name = saved_name;
    checker->loop_depth = saved_loop;
    freya_checker_scope_leave(checker, mark);
    checker->lambdas.count--;
    if (!function->is_generator &&
        !(function->is_async &&
          function->return_type->kind == FREYA_TYPE_FUTURE &&
          function->return_type->elem->kind == FREYA_TYPE_VOID) &&
        function->return_type->kind != FREYA_TYPE_VOID && !returns) {
        char name_buffer[160];
        FreyaType *effective =
            function->is_async &&
                    function->return_type->kind == FREYA_TYPE_FUTURE
                ? function->return_type->elem
                : function->return_type;
        freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_MISSING_RETURN,
                           "anonymous function may finish "
                           "without returning %s",
                           freya_type_name(effective, name_buffer,
                                           sizeof name_buffer));
    }
    if (function->capture_mode == FREYA_CAPTURE_EXPLICIT) {
        for (i = 0; i < function->declared_captures.count; i++) {
            FreyaCaptureDecl *decl =
                (FreyaCaptureDecl *)freya_vec_get(
                    &function->declared_captures, i);
            size_t j;
            int used = 0;
            for (j = 0; j < expr->captures.count; j++) {
                if (strcmp(((FreyaCapture *)freya_vec_get(
                                &expr->captures, j))
                               ->name,
                           decl->name) == 0) {
                    used = 1;
                }
            }
            for (j = 0; j < function->params.count; j++) {
                if (strcmp(((FreyaParam *)freya_vec_get(
                                &function->params, j))
                               ->name,
                           decl->name) == 0) {
                    used = 1; /* already diagnosed as a conflict */
                }
            }
            if (!used &&
                freya_checker_find_symbol(checker, decl->name) !=
                    NULL) {
                freya_checker_diag_ex(
                    checker, decl->span,
                        FREYA_DIAG_CAPTURE_INVALID, "unused capture",
                    "remove it from the capture list; the list "
                    "names exactly the bindings the body uses",
                    "capture '%s' is never used in the body",
                    decl->name);
            }
        }
    }
    function->captures = expr->captures;
    return freya_checker_function_type(checker, function, NULL);
}
