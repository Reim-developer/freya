#include "checker/internal.h"

/* Reference binding checking: place capability, identity
   equality operands, receiver modes, and assignment rebind
   analysis.
 *
 * A reference is a binding property, not a type. The checker
 * marks an expression is_reference_context when it must compile
 * to the place cell instead of a copy: a reference initializer,
 * an argument to a reference parameter, a reference return, a
 * reference field initializer, a mutable reference rebind, both
 * identity-equality operands, a match scrutinee or destructuring
 * initializer with a reference binding, and a receiver through a
 * reference field or reference self.
 *
 * Place capability: a mutable or reference root grants it, and
 * traversing a non-final reference field grants it for deeper
 * steps because traversal enters the shared cell. A final
 * reference field may be aliased or mutated through even from an
 * immutable root, because its cell already exists; rebinding it
 * replaces the slot in the containing value and still needs
 * container capability. */

int freya_checker_reference_kind_allowed(FreyaChecker *checker,
                                         const FreyaType *type,
                                         FreyaSpan span,
                                         const char *what) {
    const char *reason = NULL;
    if (type == NULL) {
        return 1;
    }
    switch (type->kind) {
    case FREYA_TYPE_VOID:
        reason = "void has no value to alias";
        break;
    case FREYA_TYPE_PTR:
        reason = "a pointer already names foreign memory; aliasing "
                 "the pointer value would not alias the pointee";
        break;
    case FREYA_TYPE_CALLBACK:
        reason = "a Callback is a persistent FFI handle with "
                 "its own lifetime rules";
        break;
    case FREYA_TYPE_FUTURE:
        reason = "a Future is suspended execution, not data";
        break;
    case FREYA_TYPE_TASK:
        /* A reference Task parameter or binding borrows the
           task: is_done and cancel through it do not consume
           the caller's ownership. */
        break;
    case FREYA_TYPE_ITERATOR:
        reason = "an Iterator is a stateful cursor; aliasing "
                 "it would split its advancement";
        break;
    default:
        break;
    }
    if (reason == NULL) {
        return 1;
    }
    {
        char name_buffer[160];
        freya_checker_diag(
            checker, span, FREYA_DIAG_TYPE_INVALID,
            "%s cannot be a reference: %s (found %s)", what, reason,
            freya_type_name(type, name_buffer, sizeof name_buffer));
    }
    return 0;
}

static const FreyaStructField *field_of(FreyaChecker *checker,
                                        const FreyaExpr *expr) {
    const FreyaType *base;
    const FreyaStructDecl *decl;
    size_t i;
    if (expr->kind != FREYA_EXPR_FIELD || expr->text == NULL ||
        expr->left == NULL || expr->left->type == NULL) {
        return NULL;
    }
    base = expr->left->type;
    if (base->kind != FREYA_TYPE_STRUCT) {
        return NULL;
    }
    decl = freya_checker_find_struct(checker, base->struct_name);
    if (decl == NULL) {
        return NULL;
    }
    for (i = 0; i < decl->fields.count; i++) {
        const FreyaStructField *field =
            (const FreyaStructField *)freya_vec_get(&decl->fields, i);
        if (strcmp(field->name, expr->text) == 0) {
            return field;
        }
    }
    return NULL;
}

/* Whether a checked expression already denotes a shared place:
   a reference binding, a reference field, or a reference
   result. Identity equality triggers on this. */
int freya_checker_expr_is_reference_place(FreyaChecker *checker,
                                          const FreyaExpr *expr) {
    if (expr->is_reference_result) {
        return 1;
    }
    if (expr->kind == FREYA_EXPR_NAME && expr->text != NULL) {
        const FreyaCheckerSymbol *symbol =
            freya_checker_find_symbol(checker, expr->text);
        return symbol != NULL && symbol->is_reference;
    }
    if (expr->kind == FREYA_EXPR_FIELD) {
        const FreyaStructField *field = field_of(checker, expr);
        return field != NULL && field->is_reference;
    }
    return 0;
}

static void diag_temporary(FreyaChecker *checker, FreyaExpr *expr,
                           const char *what) {
    freya_checker_diag_ex(
        checker, expr->span, FREYA_DIAG_MUTABILITY_IMMUTABLE,
        "not a place",
        "bind the value to a mutable value binding first, then "
        "alias that binding",
        "%s requires a place: a mutable value binding, a reference "
        "binding or parameter, a reference field, or an array "
        "element of one; a temporary value has no place to alias",
        what);
}

static void mark_wrap(FreyaExpr *expr) {
    expr->is_reference_context = 1;
    expr->reference_wrap = 1;
}

/* Validates a checked expression as a reference source and
   marks it to compile to its cell. allow_wrap is the reference
   field construction and rebind context, where a temporary or
   an unpromotable value wraps in a fresh cell instead of
   aliasing. */
void freya_checker_mark_reference_place(FreyaChecker *checker,
                                        FreyaExpr *expr,
                                        const FreyaType *expected,
                                        int allow_wrap,
                                        const char *what) {
    FreyaExpr *root = expr;
    FreyaExpr *steps[128];
    size_t step_count = 0;
    size_t i;
    int capability;
    int final_is_reference_field = 0;
    const FreyaCheckerSymbol *symbol;
    if (expected != NULL && expected->kind == FREYA_TYPE_DYNAMIC &&
        expr->type != NULL &&
        (expr->kind == FREYA_EXPR_DYNAMIC_COERCE ||
         !freya_type_equal(expected, expr->type)) &&
        expr->type->kind != FREYA_TYPE_ERROR) {
        char expected_name[160];
        char actual_name[160];
        freya_checker_diag_ex(
            checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
            "dynamic conversion cannot alias",
            "bind the value to a dynamic variable first, then "
            "alias that binding",
            "%s: a %s cannot convert to %s in reference "
            "context; the alias would name the conversion, "
            "not the place",
            what,
            freya_type_name(
                expr->kind == FREYA_EXPR_DYNAMIC_COERCE &&
                        expr->left != NULL &&
                        expr->left->type != NULL
                    ? expr->left->type
                    : expr->type,
                actual_name, sizeof actual_name),
            freya_type_name(expected, expected_name,
                            sizeof expected_name));
        if (expr->kind == FREYA_EXPR_DYNAMIC_COERCE) {
            return;
        }
    }
    if (expr->is_reference_result) {
        expr->is_reference_context = 1;
        expr->reference_wrap = 0;
        return;
    }
    while (root->kind == FREYA_EXPR_FIELD ||
           root->kind == FREYA_EXPR_INDEX) {
        if (step_count < sizeof steps / sizeof steps[0]) {
            steps[step_count++] = root;
        }
        root = root->left;
    }
    if (root->kind != FREYA_EXPR_NAME || root->text == NULL) {
        if (allow_wrap) {
            mark_wrap(expr);
        } else {
            diag_temporary(checker, expr, what);
        }
        return;
    }
    symbol = freya_checker_lookup_symbol(checker, root->text,
                                         root->span);
    if (symbol == NULL) {
        if (allow_wrap) {
            mark_wrap(expr);
        } else {
            diag_temporary(checker, expr, what);
        }
        return;
    }
    capability = symbol->mutable || symbol->is_reference;
    {
        int blocked_by_immutable_field = 0;
    /* Steps were collected outermost first; walk root outward. */
    for (i = step_count; i-- > 0;) {
        FreyaExpr *step = steps[i];
        int is_final = i == 0;
        if (step->kind == FREYA_EXPR_INDEX) {
            const FreyaType *base =
                step->left != NULL ? step->left->type : NULL;
            if (base == NULL || base->kind != FREYA_TYPE_ARRAY) {
                if (allow_wrap) {
                    mark_wrap(expr);
                    return;
                }
                freya_checker_diag(
                    checker, step->span,
                    FREYA_DIAG_MUTABILITY_IMMUTABLE,
                    "%s cannot alias this element: only an array "
                    "element is a place; map entries, set "
                    "elements, and string elements are not",
                    what);
                return;
            }
            continue;
        }
        {
            const FreyaStructField *field = field_of(checker, step);
            if (field != NULL && field->is_reference) {
                if (is_final) {
                    final_is_reference_field = 1;
                } else {
                    capability = 1;
                    blocked_by_immutable_field = 0;
                }
            } else if (field != NULL && !field->is_mutable) {
                blocked_by_immutable_field = 1;
            }
        }
    }
    if (blocked_by_immutable_field &&
        !final_is_reference_field) {
        freya_checker_diag(
            checker, expr->span, FREYA_DIAG_MUTABILITY_IMMUTABLE,
            "%s cannot alias through an immutable value field",
            what);
        return;
    }
    }
    if (!capability && !final_is_reference_field) {
        if (allow_wrap) {
            mark_wrap(expr);
            return;
        }
        freya_checker_diag_ex(
            checker, expr->span, FREYA_DIAG_MUTABILITY_IMMUTABLE,
            "immutable place",
            "declare the root mutable, or alias a "
            "reference field of it",
            "%s cannot alias '%s' because it is immutable; "
            "aliasing would allow mutation through the reference",
            what, root->text);
        return;
    }
    expr->is_reference_context = 1;
    expr->reference_wrap = 0;
}

/* Checks an expression in reference context. The expected type
   is not threaded into the check, so no conversion wraps the
   place; the type must match exactly, and an AS dynamic
   conversion is diagnosed as a conversion that cannot alias. */
FreyaType *freya_checker_check_reference_expr(FreyaChecker *checker,
                                              FreyaExpr *expr,
                                              FreyaType *expected,
                                              int allow_wrap,
                                              const char *what) {
    /* A deferred literal (None, an empty collection) needs the
       expected type to check at all; it is a temporary, so the
       place validation below still applies. */
    int deferred =
        (expr->kind == FREYA_EXPR_ARRAY_LITERAL &&
         expr->args.count == 0) ||
        (expr->kind == FREYA_EXPR_COLLECTION_LITERAL &&
         expr->args.count == 0) ||
        (expr->kind == FREYA_EXPR_ENUM_VARIANT &&
         expr->text != NULL && strcmp(expr->text, "None") == 0 &&
         expr->type_args.count == 0 && expr->args.count == 0 &&
         !(expr->bare_builtin_variant &&
           freya_checker_find_symbol(checker, "None") != NULL));
    FreyaType *actual = freya_checker_check_expr(
        checker, expr, deferred ? expected : NULL);
    freya_checker_mark_reference_place(checker, expr, expected,
                                       allow_wrap, what);
    if (expected != NULL &&
        !(expected->kind == FREYA_TYPE_DYNAMIC &&
          actual != NULL && actual->kind != FREYA_TYPE_ERROR &&
          !freya_type_equal(expected, actual))) {
        /* A dynamic mismatch was already diagnosed as a
           conversion that cannot alias; do not repeat it. */
        freya_checker_expect_type(checker, expr->span, expected,
                                  actual, "reference type mismatch");
    }
    return actual;
}

/* Checks the arguments of a call through a function value
   (a bound name, an expression, or a function field) against
   the callee function type and returns the result type. The
   function type spells every binding mode, so a REFERENCE
   parameter receives the argument place cell and a REFERENCE
   return marks the call a reference result, exactly as in a
   direct call. The caller diagnoses arity first. */
FreyaType *freya_checker_check_function_value_args(
    FreyaChecker *checker, FreyaExpr *expr, FreyaType *callee) {
    size_t i;
    for (i = 0; i < expr->args.count; i++) {
        FreyaType *param_type = NULL;
        FreyaType *actual;
        FreyaExpr *arg =
            *(FreyaExpr **)freya_vec_get(&expr->args, i);
        if (i < callee->params.count) {
            param_type =
                *(FreyaType **)freya_vec_get(&callee->params, i);
        }
        if (param_type != NULL &&
            param_type->binding_is_reference) {
            freya_checker_reference_kind_allowed(
                checker, param_type, arg->span,
                "a reference parameter");
            freya_checker_check_reference_expr(
                checker, arg, param_type, 0,
                "an argument to a reference parameter");
            continue;
        }
        actual = freya_checker_check_expr(checker, arg,
                                          param_type);
        if (param_type != NULL) {
            freya_checker_expect_type(checker, arg->span,
                        param_type, actual,
                        "argument type mismatch");
        }
    }
    expr->is_reference_result =
        callee->return_type != NULL &&
        callee->return_type->binding_is_reference;
    {
        /* The result type is the pointee type; the mode
           lives on the call expression, as in a direct
           call, not on the returned type node. */
        FreyaType *result = freya_checker_clone_type(
            checker, callee->return_type);
        if (result != NULL) {
            result->binding_is_mutable = 0;
            result->binding_is_reference = 0;
        }
        return result;
    }
}

int freya_checker_pattern_has_reference(const FreyaPattern *pattern) {
    size_t i;
    if (pattern == NULL) {
        return 0;
    }
    if (pattern->is_reference) {
        return 1;
    }
    if (freya_checker_pattern_has_reference(pattern->sub)) {
        return 1;
    }
    for (i = 0; i < pattern->fields.count; i++) {
        const FreyaPatternField *field =
            (const FreyaPatternField *)freya_vec_get(&pattern->fields,
                                                    i);
        if (freya_checker_pattern_has_reference(field->pattern)) {
            return 1;
        }
    }
    for (i = 0; i < pattern->elems.count; i++) {
        if (freya_checker_pattern_has_reference(
                *(FreyaPattern *const *)freya_vec_get(&pattern->elems,
                                                     i))) {
            return 1;
        }
    }
    return 0;
}

/* A mutating receiver: a MUTABLE VALUE SELF method, a
   property setter, or a mutating core container method.
   The receiver expression is already checked. The mutated
   receiver writes back into its place, so the receiver
   must name a mutable place, exactly as explicit as an
   assignment target:

     - a mutable variable or a reference binding;
     - a reference field, whose cell already exists, so
       mutation through it needs no container capability;
     - a place through mutable value fields, tuple
       elements, array elements, and map entries rooted at
       a mutable variable or a reference binding. Traversing
       a non-final reference field grants capability for
       deeper steps, because traversal enters the shared
       cell.

   An immutable value field on the path, an immutable root,
   a set or string element, and a temporary are plain
   errors: there is no place the write-back could land.
   A bare place receiver is marked receiver_is_place and
   compiles by snapshotting the place into a hidden local
   and storing the mutated receiver back; a reference
   field receiver is marked receiver_is_reference and
   writes through its cell. The marks land on the
   receiver expression itself; a method call copies them
   onto the call node its compiler reads. Returns 1 when
   the receiver may mutate. requirement is the clause
   naming why the method mutates, as in "takes mutable
   variable self". diagnose_temporary is 0 for a FOR
   iterable, where a temporary-rooted place is owned by
   the loop and keeps iterating its copy instead of
   erroring; the caller only asks about a place rooted
   at a name. */
int freya_checker_check_mutable_place(
    FreyaChecker *checker, FreyaExpr *receiver,
    FreyaSpan span, const char *method_name,
    const char *requirement, int diagnose_temporary) {
    FreyaExpr *root = receiver;
    FreyaExpr *steps[128];
    size_t step_count = 0;
    size_t i;
    const FreyaCheckerSymbol *symbol;
    int capability;
    int blocked_by_immutable_field = 0;
    int final_is_reference_field = 0;
    if (receiver == NULL) {
        return 0;
    }
    if (receiver->kind == FREYA_EXPR_FIELD &&
        freya_checker_expr_is_reference_place(checker,
                                              receiver)) {
        receiver->receiver_is_reference = 1;
        receiver->is_reference_context = 1;
        receiver->reference_wrap = 0;
        return 1;
    }
    while (root->kind == FREYA_EXPR_FIELD ||
           root->kind == FREYA_EXPR_INDEX) {
        if (step_count < sizeof steps / sizeof steps[0]) {
            steps[step_count++] = root;
        }
        root = root->left;
        if (root == NULL) {
            break;
        }
    }
    if (root == NULL || root->kind != FREYA_EXPR_NAME ||
        root->text == NULL) {
        if (!diagnose_temporary) {
            return 0;
        }
        freya_checker_diag(
            checker, span, FREYA_DIAG_MUTABILITY_RECEIVER,
            "method '%s' %s and must be called on a mutable "
            "place: a mutable variable, a reference binding, "
            "a reference field, or a mutable field, tuple "
            "element, array element, or map entry of a "
            "mutable or reference root; a temporary value "
            "has no place to write back to",
            method_name, requirement);
        return 0;
    }
    symbol = freya_checker_lookup_symbol(checker, root->text,
                                         root->span);
    if (symbol == NULL) {
        return 1;
    }
    capability = symbol->mutable || symbol->is_reference;
    /* Steps were collected outermost first; walk root
       outward. */
    for (i = step_count; i-- > 0;) {
        FreyaExpr *step = steps[i];
        int is_final = i == 0;
        const FreyaStructField *field;
        if (step->kind == FREYA_EXPR_INDEX) {
            const FreyaType *base =
                step->left != NULL ? step->left->type : NULL;
            if (base == NULL ||
                (base->kind != FREYA_TYPE_ARRAY &&
                 base->kind != FREYA_TYPE_MAP)) {
                freya_checker_diag(
                    checker, span,
                    FREYA_DIAG_MUTABILITY_RECEIVER,
                    "method '%s' %s and cannot be called on "
                    "this element: only an array element or "
                    "a map entry is a mutable place; set and "
                    "string elements are not",
                    method_name, requirement);
                return 0;
            }
            continue;
        }
        if (step->text == NULL) {
            continue; /* tuple element */
        }
        field = field_of(checker, step);
        if (field == NULL) {
            freya_checker_diag(
                checker, span,
                FREYA_DIAG_MUTABILITY_RECEIVER,
                "method '%s' %s and must be called on a "
                "mutable place: a mutable variable, a "
                "reference binding, a reference field, or "
                "a mutable field, tuple element, array "
                "element, or map entry of a mutable or "
                "reference root",
                method_name, requirement);
            return 0;
        }
        if (field->is_reference) {
            if (is_final) {
                final_is_reference_field = 1;
            } else {
                capability = 1;
                blocked_by_immutable_field = 0;
            }
        } else if (!field->is_mutable) {
            blocked_by_immutable_field = 1;
        }
    }
    if (blocked_by_immutable_field &&
        !final_is_reference_field) {
        freya_checker_diag(
            checker, span, FREYA_DIAG_MUTABILITY_IMMUTABLE,
            "method '%s' cannot mutate through an immutable "
            "value field",
            method_name);
        return 0;
    }
    if (!capability && !final_is_reference_field) {
        freya_checker_diag_immutable(
            checker, span, root->text,
            "method '%s' %s but '%s' is immutable",
            method_name, requirement, root->text);
        return 0;
    }
    if (step_count > 0 && !final_is_reference_field) {
        receiver->receiver_is_place = 1;
    }
    return 1;
}

/* A mutable-self method receiver: the place check above
   with the temporary diagnosed, and the marks copied
   onto the call node. */
int freya_checker_check_mutable_receiver(
    FreyaChecker *checker, FreyaExpr *expr,
    const char *method_name, const char *requirement) {
    int ok;
    if (expr->left == NULL) {
        return 0;
    }
    ok = freya_checker_check_mutable_place(
        checker, expr->left, expr->span, method_name,
        requirement, 1);
    expr->receiver_is_place = expr->left->receiver_is_place;
    expr->receiver_is_reference =
        expr->left->receiver_is_reference;
    return ok;
}

/* Receiver mode for a method, property, trait, or dynamic call.
   The receiver expression is already checked. */
void freya_checker_check_receiver_mode(FreyaChecker *checker,
                                       FreyaExpr *expr,
                                       const FreyaParam *self_param,
                                       const char *method_name,
                                       int allow_reference_self) {
    FreyaExpr *receiver = expr->left;
    if (self_param == NULL || receiver == NULL) {
        return;
    }
    if (self_param->is_reference) {
        if (!allow_reference_self) {
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_TYPE_INVALID,
                "method '%s' takes reference self, which trait "
                "and dynamic dispatch cannot express; declare "
                "reference self only on an inherent or class "
                "METHOD",
                method_name);
            return;
        }
        expr->receiver_is_reference = 1;
        expr->receiver_is_reference_self = 1;
        freya_checker_mark_reference_place(
            checker, receiver, receiver->type, 0,
            "a reference self receiver");
        return;
    }
    if (!self_param->is_mutable) {
        return;
    }
    freya_checker_check_mutable_receiver(
        checker, expr, method_name,
        "takes mutable variable self");
}

/* Assignment target analysis: checks the target, validates
   capability, sets stmt->is_rebind for a mutable reference
   binding or field, and returns the target type. */
FreyaType *freya_checker_analyze_assignment(FreyaChecker *checker,
                                            FreyaStmt *stmt) {
    FreyaExpr *target = stmt->target;
    FreyaExpr *root = target;
    FreyaExpr *steps[128];
    size_t step_count = 0;
    size_t i;
    FreyaType *type;
    const FreyaCheckerSymbol *symbol;
    int capability;
    stmt->is_rebind = 0;
    if (target->kind == FREYA_EXPR_ENUM_VARIANT &&
        target->bare_builtin_variant && target->text != NULL) {
        if (freya_checker_find_symbol(checker, target->text) ==
            NULL) {
            freya_checker_diag(
                checker, target->span, FREYA_DIAG_TYPE_INVALID,
                "the left side of an assignment must start from "
                "a VARIABLE");
            return freya_checker_error_type(checker,
                                            target->span);
        }
        /* A SHADOW binding named Some is the assignment
           target; the bare variant spelling reads as it. */
        target->kind = FREYA_EXPR_NAME;
        target->resolved_name = NULL;
        root = target;
    }
    while (root->kind == FREYA_EXPR_FIELD ||
           root->kind == FREYA_EXPR_INDEX) {
        if (step_count < sizeof steps / sizeof steps[0]) {
            steps[step_count++] = root;
        }
        root = root->left;
    }
    type = freya_checker_check_expr(checker, target, NULL);
    /* String elements and map entries are not assignable. */
    for (i = 0; i < step_count; i++) {
        FreyaExpr *step = steps[i];
        if (step->kind == FREYA_EXPR_INDEX &&
            step->left->type != NULL &&
            step->left->type->kind == FREYA_TYPE_STRING) {
            freya_checker_diag(
                checker, step->span, FREYA_DIAG_MUTABILITY_IMMUTABLE,
                "cannot assign to a string element; strings are "
                "immutable");
        }
        if (step->kind == FREYA_EXPR_INDEX &&
            step->left->type != NULL &&
            step->left->type->kind == FREYA_TYPE_MAP) {
            freya_checker_diag(
                checker, step->span, FREYA_DIAG_TYPE_INVALID,
                "cannot assign to a map entry; use "
                "insert(key, value) to write map entries");
        }
    }
    if (root->kind != FREYA_EXPR_NAME || root->text == NULL) {
        freya_checker_diag(
            checker, target->span, FREYA_DIAG_TYPE_INVALID,
            "the left side of an assignment must start from a "
            "VARIABLE");
        return type;
    }
    symbol = freya_checker_lookup_symbol(checker, root->text,
                                         root->span);
    if (symbol == NULL) {
        return type;
    }
    if (step_count == 0) {
        if (checker->current_is_constructor &&
            freya_checker_is_constructor_self(checker, symbol)) {
            freya_checker_diag(
                checker, target->span,
                FREYA_DIAG_CONSTRUCTOR_FIELDS,
                "SELF cannot be assigned in a constructor; "
                "initialize its fields instead");
            return type;
        }
        int value_is_place = stmt->expr != NULL &&
            (stmt->expr->kind == FREYA_EXPR_NAME ||
             stmt->expr->kind == FREYA_EXPR_FIELD ||
             stmt->expr->kind == FREYA_EXPR_INDEX);
        if (symbol->is_reference && !stmt->is_compound &&
            !value_is_place) {
            /* BIND value TO alias writes through the reference
               when the value is not a place; BIND place TO alias
               rebinds. This preserves the compound-assignment
               mutation form as BIND alias + 1 TO alias. */
            return type;
        }
        if (stmt->is_compound) {
            if (!symbol->mutable && !symbol->is_reference) {
                freya_checker_diag_immutable(
                    checker, target->span, root->text,
                    "cannot assign to '%s' because it is immutable",
                    root->text);
            }
        } else if (symbol->is_reference && !symbol->mutable) {
            freya_checker_diag_ex(
                checker, target->span, FREYA_DIAG_MUTABILITY_IMMUTABLE,
                "reference binding cannot rebind",
                "declare it MUTABLE REFERENCE to "
                "rebind, or assign through a field to mutate the "
                "pointee",
                "cannot rebind reference '%s'; an IMMUTABLE REFERENCE "
                "binding is fixed to its place (mutation through "
                "it is always allowed)",
                root->text);
        } else if (!symbol->mutable) {
            freya_checker_diag_immutable(
                checker, target->span, root->text,
                "cannot assign to '%s' because it is immutable",
                root->text);
        } else if (symbol->is_reference) {
            stmt->is_rebind = 1;
        }
        return type;
    }
    capability = symbol->mutable || symbol->is_reference;
    {
        int blocked_by_immutable_field = 0;
        /* A direct BIND to SELF.field is field initialization:
           it is allowed on an immutable field once (definite
           assignment diagnoses a repeat) and rebinds a
           reference field to the supplied place. Assignment
           through a nested field keeps the ordinary immutable
           rules. */
        int constructor_direct =
            checker->current_is_constructor && step_count == 1 &&
            target->kind == FREYA_EXPR_FIELD &&
            freya_checker_is_constructor_self(checker, symbol) &&
            freya_checker_constructor_field_index(
                checker, target->text) >= 0;
    for (i = step_count; i-- > 0;) {
        FreyaExpr *step = steps[i];
        int is_final = i == 0;
        const FreyaStructField *field;
        if (step->kind != FREYA_EXPR_FIELD) {
            continue;
        }
        field = field_of(checker, step);
        if (field == NULL) {
            continue;
        }
        if (constructor_direct && is_final) {
            if (field->is_reference && !stmt->is_compound) {
                stmt->is_rebind = 1;
            }
            return type;
        }
        if (!field->is_reference) {
            if (!field->is_mutable) {
                blocked_by_immutable_field = 1;
            }
            continue;
        }
        if (!is_final) {
            capability = 1;
            blocked_by_immutable_field = 0;
            continue;
        }
        if (blocked_by_immutable_field && !stmt->is_compound) {
            freya_checker_diag(
                checker, target->span,
                FREYA_DIAG_MUTABILITY_IMMUTABLE,
                "cannot rebind a reference field through an "
                "immutable value field");
            return type;
        }
        /* Final reference field. */
        if (stmt->is_compound) {
            return type; /* mutation through the cell */
        }
        if (!field->is_mutable) {
            freya_checker_diag_ex(
                checker, target->span, FREYA_DIAG_MUTABILITY_IMMUTABLE,
                "reference field cannot rebind",
                "declare the field MUTABLE REFERENCE to "
                "rebind it, or assign through it to mutate the "
                "pointee",
                "cannot rebind reference field '%s'; a plain "
                "reference field is fixed to its cell (mutation "
                "through it is always allowed)",
                field->name);
            return type;
        }
        if (!capability) {
            freya_checker_diag_immutable(
                checker, target->span, root->text,
                "cannot rebind a reference field of '%s' because "
                "it is immutable",
                root->text);
            return type;
        }
        stmt->is_rebind = 1;
        return type;
    }
    if (blocked_by_immutable_field) {
        freya_checker_diag(
            checker, target->span, FREYA_DIAG_MUTABILITY_IMMUTABLE,
            "cannot assign through an immutable value field");
    } else if (!capability) {
        freya_checker_diag_immutable(
            checker, target->span, root->text,
            "cannot assign to '%s' because it is immutable",
            root->text);
    }
    }
    return type;
}
