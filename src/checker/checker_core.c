#include "checker/internal.h"

/* Closures, function references, iterator adapters, and builtin
   core methods. Kept separate from checker_expr.c so expression
   checking stays split by responsibility. */

static FreyaType *make_kind(FreyaChecker *checker, FreyaTypeKind kind,
                            FreyaSpan span) {
    return freya_checker_make_type(checker, kind, span);
}

static FreyaType *array_of(FreyaChecker *checker, FreyaType *elem,
                           FreyaSpan span) {
    FreyaType *type = make_kind(checker, FREYA_TYPE_ARRAY, span);
    type->elem = elem;
    return type;
}

static FreyaType *iterator_of(FreyaChecker *checker, FreyaType *elem,
                              FreyaSpan span) {
    FreyaType *type = make_kind(checker, FREYA_TYPE_ITERATOR, span);
    type->elem = elem;
    return type;
}

static FreyaType *generic_of(FreyaChecker *checker, FreyaTypeKind kind,
                             const char *name, FreyaType *a, FreyaType *b,
                             FreyaSpan span) {
    FreyaType *type = make_kind(checker, kind, span);
    type->struct_name = name;
    if (a != NULL) {
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *, a);
    }
    if (b != NULL) {
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *, b);
    }
    return type;
}

static FreyaType *option_of(FreyaChecker *checker, FreyaType *elem,
                            FreyaSpan span) {
    return generic_of(checker, FREYA_TYPE_ENUM, "Option", elem, NULL, span);
}

static FreyaType *pair_of(FreyaChecker *checker, FreyaType *a, FreyaType *b,
                          FreyaSpan span) {
    return generic_of(checker, FREYA_TYPE_STRUCT, "Pair", a, b, span);
}

FreyaType *freya_checker_function_type(FreyaChecker *checker,
                                       const FreyaFunction *function,
                                       const FreyaVec *type_args) {
    FreyaType *type = make_kind(checker, FREYA_TYPE_FUNCTION, function->span);
    size_t i;
    for (i = 0; i < function->params.count; i++) {
        FreyaType *param =
            ((const FreyaParam *)freya_vec_get(&function->params, i))->type;
        if (type_args != NULL && function->type_params.count > 0 &&
            type_args->count == function->type_params.count) {
            param = freya_checker_substitute_type(
                checker, param, &function->type_params, type_args);
        }
        if (((const FreyaParam *)freya_vec_get(&function->params, i))
                ->is_variadic) {
            /* A variadic function as a value takes the collected
               array explicitly: Function(T[]) for values: T... */
            param = array_of(checker, param, function->span);
        }
        FREYA_VEC_PUSH(checker->arena, &type->params, FreyaType *, param);
    }
    type->return_type = function->return_type;
    if (type_args != NULL && function->type_params.count > 0 &&
        type_args->count == function->type_params.count) {
        type->return_type = freya_checker_substitute_type(
            checker, type->return_type, &function->type_params, type_args);
    }
    return type;
}

FreyaType *freya_checker_check_function_ref(FreyaChecker *checker,
                                            FreyaExpr *expr) {
    const FreyaFunction *function =
        freya_checker_find_function(checker, expr->text);
    size_t i;
    if (expr->module_alias != NULL) {
        freya_checker_diag(checker, expr->span,
            FREYA_DIAG_MODULE_NOT_FOUND, "unknown module '%s'",
                           expr->module_alias);
        return freya_checker_error_type(checker, expr->span);
    }
    if (function == NULL) {
        freya_checker_diag(checker, expr->span,
            FREYA_DIAG_NAME_UNKNOWN_FUNCTION, "unknown function '%s'",
                           expr->text);
        return freya_checker_error_type(checker, expr->span);
    }
    freya_checker_annotation_use_site(
        checker, expr->span, &function->annotations, "function",
        expr->text, function->name);
    if (function->is_extern) {
        freya_checker_diag(
            checker, expr->span, FREYA_DIAG_FFI_UNSAFE_REQUIRED,
            "extern function '%s' cannot be used as a value; call "
            "it directly inside an unsafe expression",
            expr->text);
        return freya_checker_error_type(checker, expr->span);
    }
    if (function->is_unsafe) {
        freya_checker_diag(
            checker, expr->span, FREYA_DIAG_FFI_UNSAFE_REQUIRED,
            "unsafe function '%s' cannot be used as a value; call "
            "it directly inside an unsafe expression",
            expr->text);
        return freya_checker_error_type(checker, expr->span);
    }
    if (function->type_params.count == 0 && expr->type_args.count > 0) {
        freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                           "function '%s' is not generic", expr->text);
    }
    if (function->type_params.count > 0 &&
        expr->type_args.count != function->type_params.count) {
        freya_checker_diag(
            checker, expr->span, FREYA_DIAG_TYPE_ARGUMENT_COUNT,
            "generic function '%s' used as a value requires %zu explicit "
            "type argument(s), found %zu",
            expr->text, function->type_params.count, expr->type_args.count);
    }
    for (i = 0; i < expr->type_args.count; i++) {
        freya_checker_validate_type(
            checker, *(FreyaType **)freya_vec_get(&expr->type_args, i), 0,
            "a type argument");
    }
    freya_checker_check_bounds(checker, &function->type_params,
                               &expr->type_args, expr->span,
                               function->name);
    expr->resolved_name = function->name;
    return freya_checker_function_type(checker, function, &expr->type_args);
}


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
                scan->found = array_of(scan->checker, elem,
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
            scan->found = array_of(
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

static int scalar_equality(FreyaType *type) {
    size_t i;
    if (type->kind == FREYA_TYPE_TUPLE) {
        for (i = 0; i < type->params.count; i++) {
            if (!scalar_equality(
                    *(FreyaType **)freya_vec_get(&type->params, i))) {
                return 0;
            }
        }
        return 1;
    }
    return freya_kind_is_numeric(type->kind) ||
           type->kind == FREYA_TYPE_BOOL || type->kind == FREYA_TYPE_STRING ||
           type->kind == FREYA_TYPE_CHAR ||
           type->kind == FREYA_TYPE_RANGE || type->kind == FREYA_TYPE_ENUM;
}

/* Element type of an iterable receiver. For a user iterator (an
   Iterator<Item> impl, or an abstract parameter bounded by one)
   this also records the next method on expr for the compiler. */
int freya_checker_iterable_elem(FreyaChecker *checker, FreyaExpr *expr,
                                FreyaType *receiver, FreyaType **elem_out) {
    FreyaTraitMethodMatch tmatch;
    size_t i;
    if (receiver->kind == FREYA_TYPE_ARRAY ||
        receiver->kind == FREYA_TYPE_ITERATOR) {
        *elem_out = receiver->elem;
        return 1;
    }
    if (receiver->kind == FREYA_TYPE_STRING) {
        *elem_out = make_kind(checker, FREYA_TYPE_CHAR, expr->span);
        return 1;
    }
    if (receiver->kind == FREYA_TYPE_MAP &&
        receiver->type_args.count == 2) {
        FreyaType *tuple = make_kind(checker, FREYA_TYPE_TUPLE,
                                     expr->span);
        FREYA_VEC_PUSH(checker->arena, &tuple->params, FreyaType *,
                       *(FreyaType **)freya_vec_get(
                           &receiver->type_args, 0));
        FREYA_VEC_PUSH(checker->arena, &tuple->params, FreyaType *,
                       *(FreyaType **)freya_vec_get(
                           &receiver->type_args, 1));
        *elem_out = tuple;
        return 1;
    }
    if (receiver->kind == FREYA_TYPE_SET &&
        receiver->type_args.count == 1) {
        *elem_out = *(FreyaType **)freya_vec_get(&receiver->type_args,
                                                 0);
        return 1;
    }
    if (receiver->kind == FREYA_TYPE_RANGE) {
        *elem_out = make_kind(checker, FREYA_TYPE_INT, expr->span);
        return 1;
    }
    if (receiver->kind == FREYA_TYPE_DYN) {
        return freya_checker_dyn_iterator_elem(
            checker, receiver, elem_out, &expr->variant_index);
    }
    if (!freya_checker_find_trait_method_in(checker, receiver,
                                            "Iterator", "next",
                                            &tmatch) ||
        tmatch.trait_args.count != 1) {
        return 0;
    }
    expr->trait_name = "Iterator";
    if (tmatch.impl != NULL) {
        char receiver_name[512];
        char buffer[768];
        freya_type_mangled_name(tmatch.impl->receiver, receiver_name,
                                sizeof receiver_name);
        snprintf(buffer, sizeof buffer, "%s.Iterator.next",
                 receiver_name);
        expr->resolved_name = freya_arena_strdup(checker->arena, buffer);
        expr->type_args.count = 0;
        if (tmatch.impl->type_params.count > 0) {
            for (i = 0; i < receiver->type_args.count; i++) {
                FREYA_VEC_PUSH(
                    checker->arena, &expr->type_args, FreyaType *,
                    *(FreyaType **)freya_vec_get(&receiver->type_args,
                                                 i));
            }
            freya_checker_check_bounds(checker,
                                       &tmatch.impl->type_params,
                                       &expr->type_args, expr->span,
                                       receiver_name);
        }
    } else {
        expr->resolved_name = NULL;
        expr->type_args.count = 0;
    }
    *elem_out = *(FreyaType **)freya_vec_get(&tmatch.trait_args, 0);
    return 1;
}

static void check_args(FreyaChecker *checker, FreyaExpr *expr) {
    size_t i;
    for (i = 0; i < expr->args.count; i++) {
        freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
    }
}

static int arity(FreyaChecker *checker, FreyaExpr *expr, size_t expected) {
    if (expr->args.count != expected) {
        freya_checker_diag(checker, expr->span, FREYA_DIAG_ARG_COUNT,
                           "method '%s' expects %zu argument(s), found %zu",
                           expr->text, expected, expr->args.count);
        check_args(checker, expr);
        return 0;
    }
    return 1;
}

static FreyaType *arg_type(FreyaChecker *checker, FreyaExpr *expr, size_t i,
                           FreyaType *expected) {
    FreyaExpr *arg = *(FreyaExpr **)freya_vec_get(&expr->args, i);
    FreyaType *actual = freya_checker_check_expr(checker, arg, expected);
    if (expected != NULL) {
        freya_checker_expect_type(checker, arg->span, expected, actual,
                                  "argument type mismatch");
    }
    return actual;
}

static FreyaType *closure_arg(FreyaChecker *checker, FreyaExpr *expr,
                              FreyaType *param, FreyaType *returned,
                              const char *what) {
    FreyaType *expected_fn = make_kind(checker, FREYA_TYPE_FUNCTION,
                                       expr->span);
    FreyaType *actual;
    FREYA_VEC_PUSH(checker->arena, &expected_fn->params, FreyaType *,
                   param);
    /* A NULL returned type means the closure return is
       inferred from its body (map): pass an error-kind
       placeholder as the expected return and skip the
       equality check arg_type would run. */
    expected_fn->return_type =
        returned != NULL
            ? returned
            : freya_checker_error_type(checker, expr->span);
    actual = returned != NULL
                 ? arg_type(checker, expr, 0, expected_fn)
                 : freya_checker_check_expr(
                       checker,
                       *(FreyaExpr **)freya_vec_get(&expr->args, 0),
                       expected_fn);
    char name_buffer[160];
    if (actual->kind != FREYA_TYPE_FUNCTION) {
        freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
                           "%s expects a function argument, found %s", what,
                           freya_type_name(actual, name_buffer,
                                           sizeof name_buffer));
        return actual;
    }
    if (actual->params.count != 1 ||
        !freya_type_equal(*(FreyaType **)freya_vec_get(&actual->params, 0),
                          param) ||
        (returned != NULL &&
         !freya_type_equal(actual->return_type, returned))) {
        freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
                           "%s expects Function(%s) -> %s, found %s", what,
                           freya_type_name(param, name_buffer,
                                           sizeof name_buffer),
                           returned == NULL
                               ? "?"
                               : freya_type_name(returned, name_buffer,
                                                 sizeof name_buffer),
                           freya_type_name(actual, name_buffer,
                                           sizeof name_buffer));
    }
    return actual;
}

static int mutable_receiver(FreyaChecker *checker, FreyaExpr *expr) {
    const FreyaCheckerSymbol *symbol;
    if (expr->left->kind != FREYA_EXPR_NAME) {
        freya_checker_diag(checker, expr->span, FREYA_DIAG_MUTABILITY_RECEIVER,
                           "method '%s' mutates its receiver and must be "
                           "called on a mutable variable",
                           expr->text);
        return 0;
    }
    symbol = freya_checker_lookup_symbol(checker, expr->left->text,
                                         expr->left->span);
    if (symbol != NULL && !symbol->mutable) {
        freya_checker_diag_immutable(
            checker, expr->span, expr->left->text,
            "method '%s' mutates '%s' but it is immutable",
            expr->text, expr->left->text);
        return 0;
    }
    return 1;
}

static int check_iterator_method(FreyaChecker *checker, FreyaExpr *expr,
                                 FreyaType *receiver, FreyaType *elem,
                                 FreyaType **result_out) {
    const char *name = expr->text;
    FreyaType *bool_type = make_kind(checker, FREYA_TYPE_BOOL, expr->span);
    FreyaType *int_type = make_kind(checker, FREYA_TYPE_INT, expr->span);
    FreyaType *void_type = make_kind(checker, FREYA_TYPE_VOID, expr->span);
    if (strcmp(name, "map") == 0) {
        FreyaType *closure;
        if (!arity(checker, expr, 1)) return 1;
        closure = closure_arg(checker, expr, elem, NULL, "map");
        expr->core_method = FREYA_CORE_ITER_MAP;
        *result_out = iterator_of(
            checker,
            closure->kind == FREYA_TYPE_FUNCTION ? closure->return_type : elem,
            expr->span);
        return 1;
    }
    if (strcmp(name, "filter") == 0) {
        if (!arity(checker, expr, 1)) return 1;
        closure_arg(checker, expr, elem, bool_type, "filter");
        expr->core_method = FREYA_CORE_ITER_FILTER;
        *result_out = iterator_of(checker, elem, expr->span);
        return 1;
    }
    if (strcmp(name, "take") == 0 || strcmp(name, "skip") == 0) {
        if (!arity(checker, expr, 1)) return 1;
        arg_type(checker, expr, 0, int_type);
        expr->core_method = strcmp(name, "take") == 0 ? FREYA_CORE_ITER_TAKE
                                                       : FREYA_CORE_ITER_SKIP;
        *result_out = iterator_of(checker, elem, expr->span);
        return 1;
    }
    if (strcmp(name, "enumerate") == 0) {
        if (!arity(checker, expr, 0)) return 1;
        expr->core_method = FREYA_CORE_ITER_ENUMERATE;
        *result_out =
            iterator_of(checker, pair_of(checker, int_type, elem, expr->span),
                        expr->span);
        return 1;
    }
    if (strcmp(name, "zip") == 0) {
        FreyaType *other;
        FreyaType *other_elem = NULL;
        FreyaExpr *arg;
        if (!arity(checker, expr, 1)) return 1;
        arg = *(FreyaExpr **)freya_vec_get(&expr->args, 0);
        other = freya_checker_check_expr(checker, arg, NULL);
        if (!freya_checker_iterable_elem(checker, arg, other, &other_elem)) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_INVALID,
                               "zip expects an iterable argument");
            other_elem = elem;
        }
        expr->core_method = FREYA_CORE_ITER_ZIP;
        *result_out = iterator_of(
            checker, pair_of(checker, elem, other_elem, expr->span),
            expr->span);
        return 1;
    }
    if (strcmp(name, "collect") == 0) {
        if (!arity(checker, expr, 0)) return 1;
        expr->core_method = FREYA_CORE_ITER_COLLECT;
        *result_out = array_of(checker, elem, expr->span);
        return 1;
    }
    if (strcmp(name, "count") == 0) {
        if (!arity(checker, expr, 0)) return 1;
        expr->core_method = FREYA_CORE_ITER_COUNT;
        *result_out = int_type;
        return 1;
    }
    if (strcmp(name, "sum") == 0) {
        if (!arity(checker, expr, 0)) return 1;
        if (!freya_kind_is_numeric(elem->kind)) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_OPERATOR,
                               "sum requires numeric elements");
        }
        expr->core_method = freya_kind_is_float(elem->kind)
                                ? FREYA_CORE_ITER_SUM_FLOAT
                                : FREYA_CORE_ITER_SUM_INT;
        *result_out = elem;
        return 1;
    }
    if (strcmp(name, "any") == 0 || strcmp(name, "all") == 0) {
        if (!arity(checker, expr, 1)) return 1;
        closure_arg(checker, expr, elem, bool_type, name);
        expr->core_method =
            strcmp(name, "any") == 0 ? FREYA_CORE_ITER_ANY : FREYA_CORE_ITER_ALL;
        *result_out = bool_type;
        return 1;
    }
    if (strcmp(name, "find") == 0) {
        if (!arity(checker, expr, 1)) return 1;
        closure_arg(checker, expr, elem, bool_type, "find");
        expr->core_method = FREYA_CORE_ITER_FIND;
        *result_out = option_of(checker, elem, expr->span);
        return 1;
    }
    if (strcmp(name, "for_each") == 0) {
        if (!arity(checker, expr, 1)) return 1;
        closure_arg(checker, expr, elem, void_type, "for_each");
        expr->core_method = FREYA_CORE_ITER_FOR_EACH;
        *result_out = void_type;
        return 1;
    }
    if (strcmp(name, "fold") == 0 || strcmp(name, "reduce") == 0) {
        FreyaType *init;
        FreyaType *closure;
        if (!arity(checker, expr, 2)) return 1;
        init = arg_type(checker, expr, 0, NULL);
        {
            FreyaType *expected_fn = make_kind(
                checker, FREYA_TYPE_FUNCTION, expr->span);
            FREYA_VEC_PUSH(checker->arena, &expected_fn->params,
                           FreyaType *, init);
            FREYA_VEC_PUSH(checker->arena, &expected_fn->params,
                           FreyaType *, elem);
            expected_fn->return_type = init;
            closure = arg_type(checker, expr, 1, expected_fn);
        }
        if (closure->kind != FREYA_TYPE_FUNCTION ||
            closure->params.count != 2 ||
            !freya_type_equal(*(FreyaType **)freya_vec_get(&closure->params, 0),
                              init) ||
            !freya_type_equal(*(FreyaType **)freya_vec_get(&closure->params, 1),
                              elem) ||
            !freya_type_equal(closure->return_type, init)) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_INVALID,
                               "fold expects an initial value and "
                               "Function(accumulator, element) -> accumulator");
        }
        expr->core_method = FREYA_CORE_ITER_FOLD;
        *result_out = init;
        return 1;
    }
    (void)receiver;
    return 0;
}

static int is_enum_named(FreyaType *type, const char *name) {
    return type->kind == FREYA_TYPE_ENUM && type->struct_name != NULL &&
           strcmp(type->struct_name, name) == 0;
}

int freya_checker_check_core_method(FreyaChecker *checker, FreyaExpr *expr,
                                    FreyaType *receiver,
                                    FreyaType **result_out) {
    const char *name = expr->text;
    FreyaType *bool_type = make_kind(checker, FREYA_TYPE_BOOL, expr->span);
    FreyaType *int_type = make_kind(checker, FREYA_TYPE_INT, expr->span);
    FreyaType *string_type = make_kind(checker, FREYA_TYPE_STRING, expr->span);
    FreyaType *void_type = make_kind(checker, FREYA_TYPE_VOID, expr->span);
    FreyaType *elem = NULL;
    size_t user_type_args = expr->type_args.count;
    if (expr->type_args.count > 0) {
        /* Core methods infer from receiver and closure types. */
        size_t i;
        for (i = 0; i < expr->type_args.count; i++) {
            freya_checker_validate_type(
                checker, *(FreyaType **)freya_vec_get(&expr->type_args, i), 0,
                "a type argument");
        }
    }
    if (freya_checker_iterable_elem(checker, expr, receiver, &elem)) {
        if (check_iterator_method(checker, expr, receiver, elem, result_out)) {
            if (user_type_args > 0) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                                   "core method '%s' takes no explicit "
                                   "type arguments",
                                   name);
            }
            return 1;
        }
    }
    if (receiver->kind == FREYA_TYPE_CALLBACK) {
        if (strcmp(name, "release") == 0 ||
            strcmp(name, "is_released") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = strcmp(name, "release") == 0
                                    ? FREYA_CORE_CALLBACK_RELEASE
                                    : FREYA_CORE_CALLBACK_IS_RELEASED;
            *result_out = bool_type;
            return 1;
        }
        if (strcmp(name, "ptr") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            if (!checker->in_unsafe) {
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_FFI_UNSAFE_REQUIRED,
                    "Callback.ptr exposes a raw C function pointer "
                    "and must be inside an unsafe expression");
            }
            expr->core_method = FREYA_CORE_CALLBACK_PTR;
            *result_out = make_kind(checker, FREYA_TYPE_PTR,
                                    expr->span);
            return 1;
        }
        return 0;
    }
    if (is_enum_named(receiver, "Option") && receiver->type_args.count == 1) {
        FreyaType *inner = *(FreyaType **)freya_vec_get(&receiver->type_args, 0);
        if (strcmp(name, "is_some") == 0 || strcmp(name, "is_none") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = strcmp(name, "is_some") == 0
                                    ? FREYA_CORE_OPTION_IS_SOME
                                    : FREYA_CORE_OPTION_IS_NONE;
            *result_out = bool_type;
            return 1;
        }
        if (strcmp(name, "unwrap_or") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, inner);
            expr->core_method = FREYA_CORE_OPTION_UNWRAP_OR;
            *result_out = inner;
            return 1;
        }
        if (strcmp(name, "expect") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, string_type);
            expr->core_method = FREYA_CORE_OPTION_EXPECT;
            *result_out = inner;
            return 1;
        }
        if (strcmp(name, "map") == 0) {
            FreyaType *closure;
            if (!arity(checker, expr, 1)) return 1;
            closure = closure_arg(checker, expr, inner, NULL, "Option.map");
            expr->core_method = FREYA_CORE_OPTION_MAP;
            *result_out = option_of(
                checker,
                closure->kind == FREYA_TYPE_FUNCTION ? closure->return_type
                                                     : inner,
                expr->span);
            return 1;
        }
        if (strcmp(name, "and_then") == 0) {
            FreyaType *closure;
            if (!arity(checker, expr, 1)) return 1;
            closure = closure_arg(checker, expr, inner, NULL, "Option.and_then");
            if (closure->kind == FREYA_TYPE_FUNCTION &&
                !is_enum_named(closure->return_type, "Option")) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_MISMATCH,
                                   "Option.and_then closure must return "
                                   "Option<U>");
            }
            expr->core_method = FREYA_CORE_OPTION_AND_THEN;
            *result_out = closure->kind == FREYA_TYPE_FUNCTION
                              ? closure->return_type
                              : receiver;
            return 1;
        }
        return 0;
    }
    if (is_enum_named(receiver, "Result") && receiver->type_args.count == 2) {
        FreyaType *inner = *(FreyaType **)freya_vec_get(&receiver->type_args, 0);
        FreyaType *error = *(FreyaType **)freya_vec_get(&receiver->type_args, 1);
        if (strcmp(name, "is_ok") == 0 || strcmp(name, "is_err") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = strcmp(name, "is_ok") == 0
                                    ? FREYA_CORE_RESULT_IS_OK
                                    : FREYA_CORE_RESULT_IS_ERR;
            *result_out = bool_type;
            return 1;
        }
        if (strcmp(name, "unwrap_or") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, inner);
            expr->core_method = FREYA_CORE_RESULT_UNWRAP_OR;
            *result_out = inner;
            return 1;
        }
        if (strcmp(name, "expect") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, string_type);
            expr->core_method = FREYA_CORE_RESULT_EXPECT;
            *result_out = inner;
            return 1;
        }
        if (strcmp(name, "map") == 0) {
            FreyaType *closure;
            if (!arity(checker, expr, 1)) return 1;
            closure = closure_arg(checker, expr, inner, NULL, "Result.map");
            expr->core_method = FREYA_CORE_RESULT_MAP;
            *result_out = generic_of(
                checker, FREYA_TYPE_ENUM, "Result",
                closure->kind == FREYA_TYPE_FUNCTION ? closure->return_type
                                                     : inner,
                error, expr->span);
            return 1;
        }
        if (strcmp(name, "and_then") == 0) {
            FreyaType *closure;
            if (!arity(checker, expr, 1)) return 1;
            closure = closure_arg(checker, expr, inner, NULL, "Result.and_then");
            if (closure->kind == FREYA_TYPE_FUNCTION &&
                (!is_enum_named(closure->return_type, "Result") ||
                 closure->return_type->type_args.count != 2 ||
                 !freya_type_equal(
                     *(FreyaType **)freya_vec_get(
                         &closure->return_type->type_args, 1),
                     error))) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_MISMATCH,
                                   "Result.and_then closure must return "
                                   "Result<U, E> with the same E");
            }
            expr->core_method = FREYA_CORE_RESULT_AND_THEN;
            *result_out = closure->kind == FREYA_TYPE_FUNCTION
                              ? closure->return_type
                              : receiver;
            return 1;
        }
        return 0;
    }
    if (receiver->kind == FREYA_TYPE_ARRAY) {
        FreyaType *inner = receiver->elem;
        if (strcmp(name, "push") == 0) {
            mutable_receiver(checker, expr);
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, inner);
            expr->core_method = FREYA_CORE_ARRAY_PUSH;
            *result_out = void_type;
            return 1;
        }
        if (strcmp(name, "pop") == 0) {
            mutable_receiver(checker, expr);
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_ARRAY_POP;
            *result_out = option_of(checker, inner, expr->span);
            return 1;
        }
        if (strcmp(name, "insert") == 0) {
            mutable_receiver(checker, expr);
            if (!arity(checker, expr, 2)) return 1;
            arg_type(checker, expr, 0, int_type);
            arg_type(checker, expr, 1, inner);
            expr->core_method = FREYA_CORE_ARRAY_INSERT;
            *result_out = void_type;
            return 1;
        }
        if (strcmp(name, "remove") == 0) {
            mutable_receiver(checker, expr);
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, int_type);
            expr->core_method = FREYA_CORE_ARRAY_REMOVE;
            *result_out = option_of(checker, inner, expr->span);
            return 1;
        }
        if (strcmp(name, "contains") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            if (!scalar_equality(inner)) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_REQUIREMENT,
                                   "contains requires scalar elements");
            }
            arg_type(checker, expr, 0, inner);
            expr->core_method = FREYA_CORE_ARRAY_CONTAINS;
            *result_out = bool_type;
            return 1;
        }
        if (strcmp(name, "sort") == 0) {
            mutable_receiver(checker, expr);
            if (expr->args.count == 0) {
                if (!freya_kind_is_numeric(inner->kind) &&
                    inner->kind != FREYA_TYPE_STRING &&
                    inner->kind != FREYA_TYPE_CHAR) {
                    freya_checker_diag(checker, expr->span,
                        FREYA_DIAG_TYPE_REQUIREMENT,
                                       "sort without a comparator requires "
                                       "numeric, char, or string elements");
                }
            } else if (expr->args.count == 1) {
                FreyaType *closure = arg_type(checker, expr, 0, NULL);
                if (closure->kind != FREYA_TYPE_FUNCTION ||
                    closure->params.count != 2 ||
                    !freya_type_equal(
                        *(FreyaType **)freya_vec_get(&closure->params, 0),
                        inner) ||
                    !freya_type_equal(
                        *(FreyaType **)freya_vec_get(&closure->params, 1),
                        inner) ||
                    closure->return_type->kind != FREYA_TYPE_INT) {
                    freya_checker_diag(checker, expr->span,
                        FREYA_DIAG_TYPE_MISMATCH,
                                       "sort comparator must be "
                                       "Function(element, element) -> int");
                }
            } else {
                arity(checker, expr, 1);
                return 1;
            }
            expr->core_method = FREYA_CORE_ARRAY_SORT;
            *result_out = receiver;
            return 1;
        }
        if (strcmp(name, "reverse") == 0) {
            mutable_receiver(checker, expr);
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_ARRAY_REVERSE;
            *result_out = receiver;
            return 1;
        }
        if (strcmp(name, "join") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            if (inner->kind != FREYA_TYPE_STRING) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_REQUIREMENT,
                                   "join requires a string array");
            }
            arg_type(checker, expr, 0, string_type);
            expr->core_method = FREYA_CORE_ARRAY_JOIN;
            *result_out = string_type;
            return 1;
        }
        return 0;
    }
    if (receiver->kind == FREYA_TYPE_STRING) {
        if (strcmp(name, "split") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, string_type);
            expr->core_method = FREYA_CORE_STRING_SPLIT;
            *result_out = array_of(checker, string_type, expr->span);
            return 1;
        }
        if (strcmp(name, "trim") == 0 || strcmp(name, "upper") == 0 ||
            strcmp(name, "lower") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = strcmp(name, "trim") == 0
                                    ? FREYA_CORE_STRING_TRIM
                                    : strcmp(name, "upper") == 0
                                          ? FREYA_CORE_STRING_UPPER
                                          : FREYA_CORE_STRING_LOWER;
            *result_out = string_type;
            return 1;
        }
        if (strcmp(name, "starts_with") == 0 ||
            strcmp(name, "ends_with") == 0 ||
            strcmp(name, "contains") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, string_type);
            expr->core_method = strcmp(name, "starts_with") == 0
                                    ? FREYA_CORE_STRING_STARTS_WITH
                                    : strcmp(name, "ends_with") == 0
                                          ? FREYA_CORE_STRING_ENDS_WITH
                                          : FREYA_CORE_STRING_CONTAINS;
            *result_out = bool_type;
            return 1;
        }
        if (strcmp(name, "replace") == 0) {
            if (!arity(checker, expr, 2)) return 1;
            arg_type(checker, expr, 0, string_type);
            arg_type(checker, expr, 1, string_type);
            expr->core_method = FREYA_CORE_STRING_REPLACE;
            *result_out = string_type;
            return 1;
        }
        if (strcmp(name, "byte_len") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_STRING_BYTE_LEN;
            *result_out = make_kind(checker, FREYA_TYPE_INT, expr->span);
            return 1;
        }
        if (strcmp(name, "bytes") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_STRING_BYTES;
            *result_out = array_of(
                checker, make_kind(checker, FREYA_TYPE_INT, expr->span),
                expr->span);
            return 1;
        }
        if (strcmp(name, "byte_at") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0,
                     make_kind(checker, FREYA_TYPE_INT, expr->span));
            expr->core_method = FREYA_CORE_STRING_BYTE_AT;
            *result_out = make_kind(checker, FREYA_TYPE_INT, expr->span);
            return 1;
        }
        if (strcmp(name, "chars") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_STRING_CHARS;
            *result_out = array_of(
                checker, make_kind(checker, FREYA_TYPE_CHAR, expr->span),
                expr->span);
            return 1;
        }
        if (strcmp(name, "parse_int") == 0 ||
            strcmp(name, "parse_float") == 0 ||
            strcmp(name, "parse_i32") == 0 ||
            strcmp(name, "parse_u32") == 0 ||
            strcmp(name, "parse_u64") == 0 ||
            strcmp(name, "parse_f32") == 0) {
            FreyaTypeKind target =
                strcmp(name, "parse_int") == 0     ? FREYA_TYPE_INT
                : strcmp(name, "parse_float") == 0 ? FREYA_TYPE_FLOAT
                : strcmp(name, "parse_i32") == 0   ? FREYA_TYPE_I32
                : strcmp(name, "parse_u32") == 0   ? FREYA_TYPE_U32
                : strcmp(name, "parse_u64") == 0   ? FREYA_TYPE_U64
                                                   : FREYA_TYPE_F32;
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method =
                target == FREYA_TYPE_INT     ? FREYA_CORE_STRING_PARSE_INT
                : target == FREYA_TYPE_FLOAT ? FREYA_CORE_STRING_PARSE_FLOAT
                : target == FREYA_TYPE_I32   ? FREYA_CORE_STRING_PARSE_I32
                : target == FREYA_TYPE_U32   ? FREYA_CORE_STRING_PARSE_U32
                : target == FREYA_TYPE_U64   ? FREYA_CORE_STRING_PARSE_U64
                                             : FREYA_CORE_STRING_PARSE_F32;
            *result_out = generic_of(checker, FREYA_TYPE_ENUM, "Result",
                                     make_kind(checker, target, expr->span),
                                     string_type, expr->span);
            return 1;
        }
        return 0;
    }
    if (receiver->kind == FREYA_TYPE_MAP &&
        receiver->type_args.count == 2) {
        FreyaType *key =
            *(FreyaType **)freya_vec_get(&receiver->type_args, 0);
        FreyaType *value =
            *(FreyaType **)freya_vec_get(&receiver->type_args, 1);
        if (strcmp(name, "get") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, key);
            expr->core_method = FREYA_CORE_MAP_GET;
            *result_out = option_of(checker, value, expr->span);
            return 1;
        }
        if (strcmp(name, "insert") == 0) {
            if (!arity(checker, expr, 2)) return 1;
            arg_type(checker, expr, 0, key);
            arg_type(checker, expr, 1, value);
            expr->core_method = FREYA_CORE_MAP_INSERT;
            *result_out = option_of(checker, value, expr->span);
            return 1;
        }
        if (strcmp(name, "remove") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, key);
            expr->core_method = FREYA_CORE_MAP_REMOVE;
            *result_out = option_of(checker, value, expr->span);
            return 1;
        }
        if (strcmp(name, "contains") == 0 ||
            strcmp(name, "contains_key") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, key);
            expr->core_method = FREYA_CORE_MAP_CONTAINS;
            *result_out = bool_type;
            return 1;
        }
        if (strcmp(name, "keys") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_MAP_KEYS;
            *result_out = array_of(checker, key, expr->span);
            return 1;
        }
        if (strcmp(name, "values") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_MAP_VALUES;
            *result_out = array_of(checker, value, expr->span);
            return 1;
        }
        if (strcmp(name, "entries") == 0) {
            FreyaType *tuple = make_kind(checker, FREYA_TYPE_TUPLE,
                                         expr->span);
            if (!arity(checker, expr, 0)) return 1;
            FREYA_VEC_PUSH(checker->arena, &tuple->params, FreyaType *,
                           key);
            FREYA_VEC_PUSH(checker->arena, &tuple->params, FreyaType *,
                           value);
            expr->core_method = FREYA_CORE_MAP_ENTRIES;
            *result_out = array_of(checker, tuple, expr->span);
            return 1;
        }
        if (strcmp(name, "is_empty") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_COLLECTION_IS_EMPTY;
            *result_out = bool_type;
            return 1;
        }
        if (strcmp(name, "clear") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_COLLECTION_CLEAR;
            *result_out = void_type;
            return 1;
        }
        return 0;
    }
    if (receiver->kind == FREYA_TYPE_SET &&
        receiver->type_args.count == 1) {
        FreyaType *element =
            *(FreyaType **)freya_vec_get(&receiver->type_args, 0);
        if (strcmp(name, "add") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, element);
            expr->core_method = FREYA_CORE_SET_ADD;
            *result_out = bool_type;
            return 1;
        }
        if (strcmp(name, "remove") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, element);
            expr->core_method = FREYA_CORE_SET_REMOVE;
            *result_out = bool_type;
            return 1;
        }
        if (strcmp(name, "contains") == 0) {
            if (!arity(checker, expr, 1)) return 1;
            arg_type(checker, expr, 0, element);
            expr->core_method = FREYA_CORE_SET_CONTAINS;
            *result_out = bool_type;
            return 1;
        }
        if (strcmp(name, "elements") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_SET_ELEMENTS;
            *result_out = array_of(checker, element, expr->span);
            return 1;
        }
        if (strcmp(name, "is_empty") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_COLLECTION_IS_EMPTY;
            *result_out = bool_type;
            return 1;
        }
        if (strcmp(name, "clear") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_COLLECTION_CLEAR;
            *result_out = void_type;
            return 1;
        }
        return 0;
    }
    if (receiver->kind == FREYA_TYPE_TASK) {
        if (strcmp(name, "cancel") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_TASK_CANCEL;
            *result_out = bool_type;
            return 1;
        }
        if (strcmp(name, "is_done") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_TASK_IS_DONE;
            *result_out = bool_type;
            return 1;
        }
        return 0;
    }
    if (receiver->kind == FREYA_TYPE_FUTURE) {
        if (strcmp(name, "is_done") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_FUTURE_IS_DONE;
            *result_out = bool_type;
            return 1;
        }
        return 0;
    }
    if (receiver->kind == FREYA_TYPE_CHANNEL) {
        FreyaType *inner = receiver->elem;
        if (strcmp(name, "send") == 0) {
            const char *blocked;
            if (!arity(checker, expr, 1)) return 1;
            blocked = freya_checker_nontransferable_kind(inner);
            if (blocked != NULL) {
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_CONCURRENCY_SEND,
                    "a %s value cannot be sent between threads; "
                    "it names suspended execution in one heap - "
                    "send data, a closure, a channel, or a join "
                    "handle instead",
                    blocked);
            }
            arg_type(checker, expr, 0, inner);
            expr->core_method = FREYA_CORE_CHANNEL_SEND;
            *result_out = bool_type;
            return 1;
        }
        if (strcmp(name, "recv") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_CHANNEL_RECV;
            *result_out = option_of(checker, inner, expr->span);
            return 1;
        }
        if (strcmp(name, "try_recv") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_CHANNEL_TRY_RECV;
            *result_out = option_of(checker, inner, expr->span);
            return 1;
        }
        if (strcmp(name, "close") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_CHANNEL_CLOSE;
            *result_out = void_type;
            return 1;
        }
        if (strcmp(name, "is_closed") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_CHANNEL_IS_CLOSED;
            *result_out = bool_type;
            return 1;
        }
        return 0;
    }
    if (receiver->kind == FREYA_TYPE_JOIN_HANDLE) {
        if (strcmp(name, "join") == 0) {
            if (!arity(checker, expr, 0)) return 1;
            expr->core_method = FREYA_CORE_JOIN_HANDLE_JOIN;
            *result_out = generic_of(checker, FREYA_TYPE_ENUM, "Result",
                                     receiver->elem, string_type,
                                     expr->span);
            return 1;
        }
        return 0;
    }
    if (freya_kind_is_integer(receiver->kind) &&
        (strcmp(name, "wrapping_add") == 0 ||
         strcmp(name, "wrapping_sub") == 0 ||
         strcmp(name, "wrapping_mul") == 0)) {
        if (!arity(checker, expr, 1)) return 1;
        arg_type(checker, expr, 0, receiver);
        expr->core_method = strcmp(name, "wrapping_add") == 0
                                ? FREYA_CORE_WRAPPING_ADD
                                : strcmp(name, "wrapping_sub") == 0
                                      ? FREYA_CORE_WRAPPING_SUB
                                      : FREYA_CORE_WRAPPING_MUL;
        *result_out = receiver;
        return 1;
    }
    return 0;
}

const char *freya_checker_nontransferable_kind(const FreyaType *type) {
    size_t i;
    const char *found;
    if (type == NULL) {
        return NULL;
    }
    switch (type->kind) {
    case FREYA_TYPE_FUTURE:
        return "Future";
    case FREYA_TYPE_TASK:
        return "Task";
    case FREYA_TYPE_ITERATOR:
        return "Iterator";
    case FREYA_TYPE_CALLBACK:
        return "Callback";
    default:
        break;
    }
    if (type->elem != NULL) {
        found = freya_checker_nontransferable_kind(type->elem);
        if (found != NULL) {
            return found;
        }
    }
    if (type->return_type != NULL &&
        type->kind != FREYA_TYPE_FUNCTION) {
        found = freya_checker_nontransferable_kind(type->return_type);
        if (found != NULL) {
            return found;
        }
    }
    for (i = 0; i < type->type_args.count; i++) {
        found = freya_checker_nontransferable_kind(
            *(FreyaType *const *)freya_vec_get(&type->type_args, i));
        if (found != NULL) {
            return found;
        }
    }
    return NULL;
}
