#include "checker/internal.h"

/* Anonymous function checking: capture validation and the
   lambda body check behind freya_checker_check_lambda. */

/* Validates a source CAPTURE list against the enclosing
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
        {
            const FreyaCheckerSymbol *symbol =
                freya_checker_find_symbol(checker, decl->name);
            if (symbol != NULL &&
                (symbol->mutable != decl->is_mutable ||
                 symbol->is_reference != decl->is_reference)) {
                freya_checker_diag(
                    checker, decl->span, FREYA_DIAG_CAPTURE_INVALID,
                    "capture '%s' mode conflicts with its binding",
                    decl->name);
            }
        }
        if (freya_checker_find_symbol(checker, decl->name) == NULL) {
            if (strcmp(decl->name, "SELF") == 0) {
                freya_checker_diag_ex(
                    checker, decl->span,
                        FREYA_DIAG_CAPTURE_INVALID, "capture of 'SELF'",
                    "capture SELF only inside a method, where "
                    "SELF is a binding",
                    "capture 'SELF' has no binding here; 'SELF' "
                    "is captured explicitly inside a method");
            } else if (freya_checker_find_function(checker,
                                                   decl->name) !=
                           NULL ||
                       freya_checker_find_constant(checker,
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
                             "did you mean '%s'?", suggestion);
                } else {
                    snprintf(help, sizeof help,
                             "capture a binding declared in the "
                             "enclosing scope");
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
    int saved_return_is_reference = checker->return_is_reference;
    FreyaType *saved_yield = checker->yield_type;
    int saved_async = checker->in_async;
    int saved_unsafe = checker->in_unsafe;
    const char *saved_name = checker->function_name;
    int saved_loop = checker->loop_depth;
    size_t mark;
    size_t i;
    int returns;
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
    }
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        if (param->type == NULL) {
            if (param->annotation_missing) {
                char what[192];
                char prefix[224];
                snprintf(what, sizeof what, "parameter '%s'",
                         param->name);
                snprintf(prefix, sizeof prefix, "%s %s %s%s",
                         param->is_mutable ? "MUTABLE" : "IMMUTABLE",
                         param->is_reference ? "REFERENCE" : "VALUE",
                         param->is_shadow ? "SHADOW " : "",
                         param->name);
                freya_checker_diag_missing_annotation(
                    checker, param->span, what, NULL, prefix, "");
            } else {
                freya_checker_diag_ex(
                    checker, param->span,
                        FREYA_DIAG_TYPE_MISSING_ANNOTATION,
                        "missing type annotation",
                    "annotate it, as in 'ANONYMOUS FUNCTION "
                    "(IMMUTABLE VALUE name: integer) RETURNS IMMUTABLE VALUE integer:', "
                    "or use it where the expected type is "
                    "known",
                    "cannot infer the type of parameter '%s'; "
                    "annotate it or use it where the "
                    "expected type is known",
                    param->name);
            }
            param->type = freya_checker_make_type(
                checker, FREYA_TYPE_INTEGER, param->span);
        } else if (param->annotation_missing) {
            /* An expected type does not excuse a missing
               annotation. */
            char what[192];
            char prefix[224];
            snprintf(what, sizeof what, "parameter '%s'",
                     param->name);
            snprintf(prefix, sizeof prefix, "%s %s %s%s",
                     param->is_mutable ? "MUTABLE" : "IMMUTABLE",
                     param->is_reference ? "REFERENCE" : "VALUE",
                     param->is_shadow ? "SHADOW " : "",
                     param->name);
            freya_checker_diag_missing_annotation(
                checker, param->span, what, param->type, prefix,
                "");
        }
    }
    if (function->return_is_reference) {
        freya_checker_reference_kind_allowed(
            checker, function->return_type, expr->span,
            "a reference return");
        if (function->is_async) {
            freya_checker_diag(
                checker, expr->span,
                FREYA_DIAG_CONCURRENCY_ASYNC,
                "an asynchronous anonymous function cannot "
                "return a reference; the place cannot cross "
                "the suspension boundary as a Future element");
        }
        if (function->is_generator) {
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_TYPE_INVALID,
                "a generator anonymous function cannot return "
                "a reference; yield values, not places");
        }
    }
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        size_t j;
        if (param->is_reference) {
            freya_checker_reference_kind_allowed(
                checker, param->type, param->span,
                "a reference parameter");
        }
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
            "write 'ANONYMOUS FUNCTION (...) RETURNS IMMUTABLE VALUE TYPE:'; "
            "return annotations are required",
            "missing return type annotation for anonymous "
            "function: expected "
            "an explicit 'RETURNS IMMUTABLE VALUE TYPE' annotation, found none");
    }
    if (function->is_generator &&
        function->return_type->kind != FREYA_TYPE_ITERATOR) {
        char name_buffer[160];
        freya_checker_diag(
            checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
            "a generator anonymous function must return "
            "Iterator OF T, found %s",
            freya_type_name(function->return_type, name_buffer,
                            sizeof name_buffer));
    }
    if (function->is_async &&
        function->return_type->kind != FREYA_TYPE_FUTURE) {
        char name_buffer[160];
        freya_checker_diag(
            checker, expr->span, FREYA_DIAG_CONCURRENCY_ASYNC,
            "an asynchronous anonymous function must return "
            "Future OF T, found %s",
            freya_type_name(function->return_type, name_buffer,
                            sizeof name_buffer));
    }
    validate_declared_captures(checker, function);
    FREYA_VEC_PUSH(checker->arena, &checker->lambdas, FreyaExpr *, expr);
    mark = freya_checker_scope_enter(checker);
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        freya_checker_declare_symbol_shadow(
            checker, param->name, param->type, param->is_mutable,
            param->is_reference, param->is_shadow, param->span,
            &param->is_captured, NULL);
    }
    checker->return_type =
        function->is_async &&
                function->return_type->kind == FREYA_TYPE_FUTURE
            ? function->return_type->elem
            : function->return_type;
    checker->return_is_reference = function->return_is_reference;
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
        freya_checker_check_ownership_lambda(checker, expr);
        checker->current_is_constructor = saved_constructor;
    }
    checker->return_type = saved_return;
    checker->return_is_reference = saved_return_is_reference;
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
