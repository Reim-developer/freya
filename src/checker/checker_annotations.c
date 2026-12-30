#include "checker/internal.h"

/* Annotation validation and use-site diagnostics.
 *
 * Builtins are enforceable or they do not exist:
 *   deprecated::warning(since, reason, replacement)
 *       a W2002 warning at every use site
 *   must_use() or must_use(reason)
 *       a W2003 warning when a call result is discarded
 *   inline() / noinline()
 *       hints the JIT inliner and the emitter honor
 *   REPRESENTATION(C | PACKED | TRANSPARENT)
 *       the declared memory layout of a structure; the
 *       checker requires it on every structure crossing a
 *       FOREIGN boundary and the FFI marshals by it
 * Reserved names (pure, thread_safe, stable, experimental)
 * are diagnosed, never silently accepted: the checker cannot
 * verify purity or thread safety today, and stability is
 * semver's job, so accepting them would be explicit-looking
 * decoration with no enforcement behind it.
 *
 * Custom annotations carry explicit targets, retention, and
 * repeatability from their declaration; misapplication,
 * unknown names, wrong argument names, wrong constant kinds,
 * and missing required arguments are all E2001 errors. */

static const char *const BUILTIN_NAMES[] = {
    "deprecated", "must_use", "inline", "noinline",
    "REPRESENTATION",
};
static const char *const RESERVED_NAMES[] = {
    "pure", "thread_safe", "stable", "experimental",
};

static int name_in(const char *name, const char *const *names,
                   size_t count) {
    size_t i;
    for (i = 0; i < count; i++) {
        if (strcmp(name, names[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

static const char *target_name(int bit) {
    switch (bit) {
    case FREYA_ANNOTATION_TARGET_FUNCTION: return "function";
    case FREYA_ANNOTATION_TARGET_METHOD: return "method";
    case FREYA_ANNOTATION_TARGET_TYPE: return "type";
    case FREYA_ANNOTATION_TARGET_FIELD: return "field";
    case FREYA_ANNOTATION_TARGET_PARAMETER: return "parameter";
    case FREYA_ANNOTATION_TARGET_VARIANT: return "variant";
    case FREYA_ANNOTATION_TARGET_CONSTANT: return "constant";
    default: return "declaration";
    }
}

static const char *const_kind_name(FreyaAnnotationConstKind kind) {
    switch (kind) {
    case FREYA_ANNOTATION_CONST_STRING: return "string";
    case FREYA_ANNOTATION_CONST_INTEGER: return "integer";
    case FREYA_ANNOTATION_CONST_FLOAT: return "float";
    case FREYA_ANNOTATION_CONST_BOOLEAN: return "boolean";
    case FREYA_ANNOTATION_CONST_NAME: return "name";
    }
    return "value";
}

static int const_kind_matches(const char *type_name,
                              FreyaAnnotationConstKind kind) {
    if (strcmp(type_name, "string") == 0) {
        return kind == FREYA_ANNOTATION_CONST_STRING;
    }
    if (strcmp(type_name, "integer") == 0) {
        return kind == FREYA_ANNOTATION_CONST_INTEGER;
    }
    if (strcmp(type_name, "float") == 0) {
        return kind == FREYA_ANNOTATION_CONST_FLOAT ||
               kind == FREYA_ANNOTATION_CONST_INTEGER;
    }
    if (strcmp(type_name, "boolean") == 0) {
        return kind == FREYA_ANNOTATION_CONST_BOOLEAN;
    }
    if (strcmp(type_name, "name") == 0) {
        return kind == FREYA_ANNOTATION_CONST_NAME;
    }
    return 0;
}

static int param_type_known(const char *type_name) {
    return type_name != NULL &&
           (strcmp(type_name, "string") == 0 ||
            strcmp(type_name, "integer") == 0 ||
            strcmp(type_name, "float") == 0 ||
            strcmp(type_name, "boolean") == 0 ||
            strcmp(type_name, "name") == 0);
}

/* Short display name: the segment after the last '.' of an
   internal qualified name, or after "::" of a written name. */
static const char *short_name(const char *name) {
    const char *dot = strrchr(name, '.');
    const char *best = name;
    const char *scan = name;
    if (dot != NULL && dot + 1 > best) {
        best = dot + 1;
    }
    /* One byte scan: a strstr loop rescans the remaining
       name on every segment under sanitizer interceptors,
       which turns a long written qualifier quadratic. */
    while (scan[0] != '\0' && scan[1] != '\0') {
        if (scan[0] == ':' && scan[1] == ':') {
            if (scan + 2 > best) {
                best = scan + 2;
            }
            scan += 2;
        } else {
            scan++;
        }
    }
    return best;
}

int freya_checker_annotation_has(const FreyaVec *annotations,
                                 const char *name) {
    size_t i;
    if (annotations == NULL) {
        return 0;
    }
    for (i = 0; i < annotations->count; i++) {
        const FreyaAnnotation *annotation =
            (const FreyaAnnotation *)freya_vec_get(annotations, i);
        if (annotation->name != NULL &&
            strcmp(annotation->name, name) == 0) {
            return 1;
        }
        if (strcmp(name, "deprecated") == 0 &&
            annotation->name != NULL &&
            strcmp(annotation->name, "deprecated::warning") == 0) {
            return 1;
        }
    }
    return 0;
}

static const FreyaAnnotationDecl *find_decl(
    const FreyaChecker *checker, const char *resolved_name) {
    size_t i;
    if (resolved_name == NULL) {
        return NULL;
    }
    for (i = 0; i < checker->program->annotation_decls.count; i++) {
        const FreyaAnnotationDecl *decl =
            (const FreyaAnnotationDecl *)freya_vec_get(
                &checker->program->annotation_decls, i);
        if (decl->name != NULL &&
            strcmp(decl->name, resolved_name) == 0) {
            return decl;
        }
    }
    return NULL;
}

/* Validates arguments against a parameter list shared by the
   builtin specs (synthetic params) and custom declarations:
   positional arguments fill parameters in order, named
   arguments must name a parameter, no parameter is filled
   twice, kinds must match, and required parameters (no
   default) must be present. */
static void validate_args(FreyaChecker *checker,
                          const FreyaAnnotation *annotation,
                          const FreyaAnnotationParam *params,
                          size_t param_count, const char *owner) {
    size_t i;
    size_t positional = 0;
    for (i = 0; i < annotation->args.count; i++) {
        const FreyaAnnotationArg *arg =
            (const FreyaAnnotationArg *)freya_vec_get(
                &annotation->args, i);
        const FreyaAnnotationParam *param = NULL;
        size_t p;
        if (arg->name != NULL) {
            for (p = 0; p < param_count; p++) {
                if (strcmp(params[p].name, arg->name) == 0) {
                    param = &params[p];
                    break;
                }
            }
            if (param == NULL) {
                char help[256];
                size_t used = 0;
                used += (size_t)snprintf(help + used,
                                         sizeof help - used,
                                         "arguments are");
                for (p = 0; p < param_count && used < sizeof help;
                     p++) {
                    used += (size_t)snprintf(
                        help + used, sizeof help - used, "%s %s",
                        p == 0 ? "" : ",", params[p].name);
                }
                if (param_count == 0) {
                    snprintf(help, sizeof help,
                             "this annotation takes no arguments");
                }
                freya_checker_diag_ex(
                    checker, arg->span, FREYA_DIAG_ANNOTATION_INVALID, "unknown annotation argument",
                    help,
                    "annotation '%s' has no argument '%s'",
                    annotation->name, arg->name);
                continue;
            }
        } else {
            if (positional >= param_count) {
                freya_checker_diag_ex(
                    checker, arg->span, FREYA_DIAG_ANNOTATION_INVALID,
                    "too many annotation arguments",
                    "remove the extra argument or name the "
                    "arguments it sets",
                    "ANNOTATION '%s' takes at most %zu argument(s), found more",
                    annotation->name, param_count);
                continue;
            }
            param = &params[positional++];
        }
        /* Duplicate fill: an earlier argument already set it. */
        {
            size_t earlier;
            size_t earlier_positional = 0;
            int duplicate = 0;
            for (earlier = 0; earlier < i; earlier++) {
                const FreyaAnnotationArg *other =
                    (const FreyaAnnotationArg *)freya_vec_get(
                        &annotation->args, earlier);
                if (other->name != NULL) {
                    if (strcmp(other->name, param->name) == 0) {
                        duplicate = 1;
                    }
                } else {
                    if (earlier_positional < param_count &&
                        strcmp(params[earlier_positional].name,
                               param->name) == 0) {
                        duplicate = 1;
                    }
                    earlier_positional++;
                }
            }
            if (duplicate) {
                freya_checker_diag_ex(
                    checker, arg->span, FREYA_DIAG_ANNOTATION_INVALID,
                    "duplicate annotation argument",
                    "set each argument once",
                    "annotation '%s' argument '%s' is set twice",
                    annotation->name, param->name);
                continue;
            }
        }
        if (!const_kind_matches(param->type_name, arg->kind)) {
            char help[192];
            snprintf(help, sizeof help, "write %s as a %s constant",
                     param->name, param->type_name);
            freya_checker_diag_ex(
                checker, arg->span, FREYA_DIAG_ANNOTATION_INVALID, "annotation argument type",
                help,
                "annotation '%s' argument '%s' must be %s, found %s",
                annotation->name, param->name, param->type_name,
                const_kind_name(arg->kind));
        }
    }
    for (i = 0; i < param_count; i++) {
        size_t a;
        size_t seen_positional = 0;
        int present = params[i].has_default;
        for (a = 0; a < annotation->args.count && !present; a++) {
            const FreyaAnnotationArg *arg =
                (const FreyaAnnotationArg *)freya_vec_get(
                    &annotation->args, a);
            if (arg->name != NULL) {
                if (strcmp(arg->name, params[i].name) == 0) {
                    present = 1;
                }
            } else {
                if (seen_positional == i) {
                    present = 1;
                }
                seen_positional++;
            }
        }
        if (!present) {
            char help[224];
            snprintf(help, sizeof help,
                     "write '%s(%s = ...)' with a %s constant",
                     annotation->name, params[i].name,
                     params[i].type_name);
            freya_checker_diag_ex(
                checker, annotation->span, FREYA_DIAG_ANNOTATION_INVALID,
                "missing annotation argument", help,
                "annotation '%s' on %s is missing required argument '%s'",
                annotation->name, owner, params[i].name);
        }
    }
}

static void diag_misapplied(FreyaChecker *checker,
                            const FreyaAnnotation *annotation,
                            int target, const char *allowed) {
    char help[224];
    snprintf(help, sizeof help, "'%s' applies to %s",
             annotation->name, allowed);
    freya_checker_diag_ex(
        checker, annotation->span, FREYA_DIAG_ANNOTATION_INVALID, "misapplied annotation", help,
        "annotation '%s' cannot be applied to a %s",
        annotation->name, target_name(target));
}

static void validate_one(FreyaChecker *checker,
                         const FreyaVec *annotations, size_t index,
                         int target, const char *owner,
                         const FreyaFunction *function,
                         const FreyaStructDecl *structure) {
    const FreyaAnnotation *annotation =
        (const FreyaAnnotation *)freya_vec_get(annotations, index);
    const char *name = annotation->name != NULL
                           ? annotation->name
                           : "";
    size_t i;

    if (name_in(name, RESERVED_NAMES,
                sizeof RESERVED_NAMES / sizeof RESERVED_NAMES[0])) {
        const char *why =
            strcmp(name, "pure") == 0
                ? "the checker does not verify effects yet, so "
                  "the promise would be unenforced"
            : strcmp(name, "thread_safe") == 0
                ? "values are deep-copied across threads and "
                  "only Channel, JoinHandle, and pointer cross by "
                  "reference, so the claim has no meaning here"
                : "stability is expressed by semantic "
                  "versioning and 'deprecated'";
        char help[256];
        snprintf(help, sizeof help,
                 "remove '%s'; it is reserved until it can be "
                 "enforced",
                 name);
        freya_checker_diag_ex(
            checker, annotation->span, FREYA_DIAG_ANNOTATION_INVALID, "reserved annotation", help,
            "annotation '%s' is reserved and not implemented: %s",
            name, why);
        return;
    }

    if (strcmp(name, "REPRESENTATION") == 0) {
        static const FreyaAnnotationParam params[] = {
            {"layout", {0, 0, 0, 0}, "name", 0, {0}, 0, 0},
        };
        const FreyaAnnotationArg *layout;
        size_t earlier;
        if (structure == NULL || structure->is_class) {
            freya_checker_diag_ex(
                checker, annotation->span,
                FREYA_DIAG_ANNOTATION_INVALID,
                "misapplied annotation",
                "REPRESENTATION declares the layout of a "
                "structure",
                "annotation 'REPRESENTATION' cannot be applied "
                "to %s: only a structure declares a layout",
                owner);
            return;
        }
        for (earlier = 0; earlier < index; earlier++) {
            const FreyaAnnotation *other =
                (const FreyaAnnotation *)freya_vec_get(
                    annotations, earlier);
            if (other->name != NULL &&
                strcmp(other->name, "REPRESENTATION") == 0) {
                freya_checker_diag_ex(
                    checker, annotation->span,
                    FREYA_DIAG_ANNOTATION_INVALID,
                    "duplicate representation",
                    "declare one layout for the structure",
                    "structure '%s' declares REPRESENTATION "
                    "twice; the layouts conflict",
                    short_name(structure->name));
                return;
            }
        }
        if (annotation->args.count == 1) {
            const FreyaAnnotationArg *only =
                (const FreyaAnnotationArg *)freya_vec_get(
                    &annotation->args, 0);
            if (only->name != NULL) {
                freya_checker_diag_ex(
                    checker, only->span,
                    FREYA_DIAG_ANNOTATION_INVALID,
                    "representation layout is positional",
                    "write REPRESENTATION(C), "
                    "REPRESENTATION(PACKED), or "
                    "REPRESENTATION(TRANSPARENT)",
                    "annotation 'REPRESENTATION' takes its "
                    "layout as a positional name, not as "
                    "'%s = ...'",
                    only->name);
                return;
            }
        }
        validate_args(checker, annotation, params, 1, owner);
        layout = NULL;
        if (annotation->args.count == 1) {
            layout = (const FreyaAnnotationArg *)freya_vec_get(
                &annotation->args, 0);
        }
        if (layout != NULL &&
            layout->kind == FREYA_ANNOTATION_CONST_NAME &&
            layout->text != NULL &&
            strcmp(layout->text, "C") != 0 &&
            strcmp(layout->text, "PACKED") != 0 &&
            strcmp(layout->text, "TRANSPARENT") != 0) {
            freya_checker_diag_ex(
                checker, layout->span,
                FREYA_DIAG_ANNOTATION_INVALID,
                "unknown representation layout",
                "layouts are C, PACKED, and TRANSPARENT",
                "unknown REPRESENTATION layout '%s': layouts "
                "are C, PACKED, and TRANSPARENT",
                layout->text);
            return;
        }
        if (structure->representation == FREYA_REPR_TRANSPARENT &&
            structure->fields.count != 1) {
            freya_checker_diag_ex(
                checker, annotation->span,
                FREYA_DIAG_ANNOTATION_INVALID,
                "transparent representation arity",
                "a TRANSPARENT structure wraps exactly one "
                "field",
                "TRANSPARENT structure '%s' has %zu fields; "
                "it must have exactly one",
                short_name(structure->name),
                structure->fields.count);
        }
        return;
    }
    if (strcmp(name, "deprecated") == 0 ||
        strcmp(name, "deprecated::warning") == 0 ||
        strncmp(name, "deprecated::", 12) == 0) {
        static const FreyaAnnotationParam params[] = {
            {"since", {0, 0, 0, 0}, "string", 1, {0}, 0, 0},
            {"reason", {0, 0, 0, 0}, "string", 1, {0}, 0, 0},
            {"replacement", {0, 0, 0, 0}, "string", 1, {0}, 0, 0},
        };
        if (strncmp(name, "deprecated::", 12) == 0 &&
            strcmp(name, "deprecated::warning") != 0) {
            freya_checker_diag_ex(
                checker, annotation->span, FREYA_DIAG_ANNOTATION_INVALID,
                "unknown deprecation level",
                "write 'deprecated::warning(...)'",
                "annotation '%s' names an unknown deprecation level: expected 'warning'",
                name);
            return;
        }
        if (!(target & (FREYA_ANNOTATION_TARGET_FUNCTION |
                        FREYA_ANNOTATION_TARGET_METHOD |
                        FREYA_ANNOTATION_TARGET_TYPE |
                        FREYA_ANNOTATION_TARGET_FIELD |
                        FREYA_ANNOTATION_TARGET_VARIANT |
                        FREYA_ANNOTATION_TARGET_CONSTANT))) {
            diag_misapplied(checker, annotation, target,
                            "a function, method, type, field, "
                            "variant, or constant");
            return;
        }
        validate_args(checker, annotation, params, 3, owner);
        return;
    }
    if (strcmp(name, "must_use") == 0) {
        static const FreyaAnnotationParam params[] = {
            {"reason", {0, 0, 0, 0}, "string", 1, {0}, 0, 0},
        };
        if (!(target & (FREYA_ANNOTATION_TARGET_FUNCTION |
                        FREYA_ANNOTATION_TARGET_METHOD))) {
            diag_misapplied(checker, annotation, target,
                            "a function or method");
            return;
        }
        if (function != NULL && function->return_type != NULL &&
            function->return_type->kind == FREYA_TYPE_VOID) {
            freya_checker_diag_ex(
                checker, annotation->span, FREYA_DIAG_ANNOTATION_INVALID,
                "must_use on a void function",
                "return a value, or remove 'must_use'",
                "annotation 'must_use' on '%s' is meaningless: the function returns void, so there is no result to use",
                short_name(function->name));
        }
        validate_args(checker, annotation, params, 1, owner);
        return;
    }
    if (strcmp(name, "inline") == 0 ||
        strcmp(name, "noinline") == 0) {
        if (!(target & (FREYA_ANNOTATION_TARGET_FUNCTION |
                        FREYA_ANNOTATION_TARGET_METHOD))) {
            diag_misapplied(checker, annotation, target,
                            "a function or method");
            return;
        }
        if (annotation->args.count > 0) {
            freya_checker_diag_ex(
                checker, annotation->span, FREYA_DIAG_ANNOTATION_INVALID,
                "annotation takes no arguments",
                "write the annotation with empty parentheses",
                "annotation '%s' takes no arguments", name);
        }
        if (strcmp(name, "inline") == 0 && function != NULL &&
            (function->is_foreign || function->is_native ||
             function->is_generator || function->is_async)) {
            freya_checker_diag_ex(
                checker, annotation->span, FREYA_DIAG_ANNOTATION_INVALID,
                "inline hint cannot be honored",
                "remove 'inline', or give the function an "
                "ordinary Freya body",
                "annotation 'inline' on '%s' cannot be honored: %s functions have no inlinable body",
                short_name(function->name),
                function->is_foreign ? "FOREIGN"
                : function->is_native ? "NATIVE"
                : function->is_generator ? "GENERATOR"
                                         : "ASYNCHRONOUS");
        }
        return;
    }
    if (annotation->resolved_name != NULL) {
        const FreyaAnnotationDecl *decl =
            find_decl(checker, annotation->resolved_name);
        if (decl == NULL) {
            freya_checker_diag_ex(
                checker, annotation->span, FREYA_DIAG_ANNOTATION_INVALID, "unknown annotation",
                "declare the annotation, or import the module "
                "that declares it",
                "unknown annotation '%s'", name);
            return;
        }
        if (!(decl->targets & target)) {
            char allowed[192];
            size_t used = 0;
            int bit;
            used += (size_t)snprintf(allowed + used,
                                     sizeof allowed - used, "a ");
            for (bit = 1; bit <= FREYA_ANNOTATION_TARGET_CONSTANT;
                 bit <<= 1) {
                if (decl->targets & bit) {
                    used += (size_t)snprintf(
                        allowed + used, sizeof allowed - used,
                        "%s%s", used > 2 ? " or " : "",
                        target_name(bit));
                }
            }
            diag_misapplied(checker, annotation, target, allowed);
            return;
        }
        if (!decl->repeatable) {
            for (i = 0; i < index; i++) {
                const FreyaAnnotation *earlier =
                    (const FreyaAnnotation *)freya_vec_get(
                        annotations, i);
                if (earlier->resolved_name != NULL &&
                    strcmp(earlier->resolved_name,
                           annotation->resolved_name) == 0) {
                    freya_checker_diag_ex(
                        checker, annotation->span, FREYA_DIAG_ANNOTATION_INVALID,
                        "annotation is not repeatable",
                        "keep one, or declare the annotation "
                        "with 'repeatable = TRUE'",
                        "annotation '%s' is not repeatable but is applied twice to %s",
                        name, owner);
                    break;
                }
            }
        }
        {
            /* Custom params live in a vec; validate_args takes
               a plain array. */
            size_t count = decl->params.count;
            FreyaAnnotationParam *params = NULL;
            if (count > 0) {
                params = (FreyaAnnotationParam *)
                    freya_arena_alloc(
                        checker->arena,
                        count * sizeof *params);
                memcpy(params, decl->params.items,
                       count * sizeof *params);
            }
            validate_args(checker, annotation, params, count,
                          owner);
        }
        return;
    }
    /* Unknown: suggest a builtin or a declared custom name. */
    {
        const char *candidates[64];
        size_t count = 0;
        const char *suggestion;
        char help[256];
        for (i = 0;
             i < sizeof BUILTIN_NAMES / sizeof BUILTIN_NAMES[0];
             i++) {
            candidates[count++] = BUILTIN_NAMES[i];
        }
        for (i = 0;
             i < checker->program->annotation_decls.count &&
             count < 64;
             i++) {
            const FreyaAnnotationDecl *decl =
                (const FreyaAnnotationDecl *)freya_vec_get(
                    &checker->program->annotation_decls, i);
            if (decl->name != NULL) {
                candidates[count++] = short_name(decl->name);
            }
        }
        suggestion = freya_checker_suggest_candidate(
            short_name(name), candidates, count);
        if (suggestion != NULL) {
            snprintf(help, sizeof help, "did you mean '%s'?",
                     suggestion);
        } else {
            snprintf(help, sizeof help,
                     "builtins are deprecated, must_use, "
                     "inline, noinline, and REPRESENTATION; "
                     "declare a custom "
                     "annotation with 'annotation Name(target "
                     "= ..., retention = ..., repeatable = "
                     "...):' or import its module");
        }
        freya_checker_diag_ex(checker, annotation->span, FREYA_DIAG_ANNOTATION_INVALID,
                              "unknown annotation", help,
                              "unknown annotation '%s'", name);
    }
}

static void validate_list(FreyaChecker *checker,
                          const FreyaVec *annotations, int target,
                          const char *owner, const char *file,
                          const FreyaFunction *function,
                          const FreyaStructDecl *structure) {
    size_t i;
    const char *saved_file;
    if (annotations == NULL || annotations->count == 0) {
        return;
    }
    saved_file = checker->diags->current_file;
    if (file != NULL) {
        checker->diags->current_file = file;
    }
    if (freya_checker_annotation_has(annotations, "inline") &&
        freya_checker_annotation_has(annotations, "noinline")) {
        const FreyaAnnotation *second =
            freya_annotation_find(annotations, "noinline");
        freya_checker_diag_ex(
            checker, second->span, FREYA_DIAG_ANNOTATION_INVALID, "conflicting annotations",
            "keep 'inline' or 'noinline', not both",
            "annotation 'inline' conflicts with 'noinline' on %s",
            owner);
    }
    for (i = 0; i < annotations->count; i++) {
        validate_one(checker, annotations, i, target, owner,
                     function, structure);
    }
    checker->diags->current_file = saved_file;
}

static void validate_function_annotations(
    FreyaChecker *checker, const FreyaFunction *function,
    int is_method) {
    char owner[224];
    size_t i;
    snprintf(owner, sizeof owner, "%s '%s'",
             is_method ? "method" : "function",
             short_name(function->name != NULL ? function->name
                                               : "?"));
    validate_list(checker, &function->annotations,
                  is_method ? FREYA_ANNOTATION_TARGET_METHOD
                            : FREYA_ANNOTATION_TARGET_FUNCTION,
                  owner, function->file, function, NULL);
    for (i = 0; i < function->params.count; i++) {
        const FreyaParam *param =
            (const FreyaParam *)freya_vec_get(&function->params, i);
        char param_owner[512];
        snprintf(param_owner, sizeof param_owner,
                 "parameter '%s' of %s", param->name, owner);
        validate_list(checker, &param->annotations,
                      FREYA_ANNOTATION_TARGET_PARAMETER,
                      param_owner, function->file, NULL, NULL);
    }
}

static void validate_decl(FreyaChecker *checker,
                          const FreyaAnnotationDecl *decl) {
    size_t i;
    size_t j;
    const char *saved_file = checker->diags->current_file;
    if (decl->file != NULL) {
        checker->diags->current_file = decl->file;
    }
    if (name_in(short_name(decl->name), BUILTIN_NAMES,
                sizeof BUILTIN_NAMES / sizeof BUILTIN_NAMES[0]) ||
        name_in(short_name(decl->name), RESERVED_NAMES,
                sizeof RESERVED_NAMES / sizeof RESERVED_NAMES[0]) ||
        strcmp(short_name(decl->name), "ANNOTATIONS") == 0) {
        freya_checker_diag_ex(
            checker, decl->span, FREYA_DIAG_ANNOTATION_INVALID, "annotation name is taken",
            "choose another name; builtins and reserved names "
            "cannot be redeclared",
            "annotation '%s' cannot be declared: the name is a builtin or reserved annotation",
            short_name(decl->name));
    }
    if (decl->targets == 0) {
        char help[224];
        snprintf(help, sizeof help,
                 "write 'annotation %s(target = function, "
                 "retention = source, repeatable = false):'",
                 short_name(decl->name));
        freya_checker_diag_ex(
            checker, decl->span, FREYA_DIAG_ANNOTATION_INVALID, "missing annotation target",
            help,
            "annotation '%s' must declare its target explicitly",
            short_name(decl->name));
    }
    if (decl->retention_runtime < 0) {
        char help[224];
        snprintf(help, sizeof help,
                 "write 'retention = source' for compiler/LSP "
                 "only, or 'retention = runtime' to appear in "
                 "reflection");
        freya_checker_diag_ex(
            checker, decl->span, FREYA_DIAG_ANNOTATION_INVALID, "missing annotation retention",
            help,
            "annotation '%s' must declare its retention explicitly",
            short_name(decl->name));
    }
    if (decl->repeatable < 0) {
        freya_checker_diag_ex(
            checker, decl->span, FREYA_DIAG_ANNOTATION_INVALID,
            "missing annotation repeatability",
            "write 'repeatable = TRUE' or 'repeatable = FALSE'",
            "annotation '%s' must declare whether it is repeatable",
            short_name(decl->name));
    }
    for (i = 0; i < decl->params.count; i++) {
        const FreyaAnnotationParam *param =
            (const FreyaAnnotationParam *)freya_vec_get(
                &decl->params, i);
        if (!param_type_known(param->type_name)) {
            freya_checker_diag_ex(
                checker, param->span, FREYA_DIAG_ANNOTATION_INVALID,
                "unknown annotation parameter type",
                "parameter types are string, integer, float, "
                "boolean, and name",
                "annotation '%s' parameter '%s' has unknown type '%s': expected string, integer, float, boolean, or name",
                short_name(decl->name), param->name,
                param->type_name != NULL ? param->type_name
                                         : "?");
        } else if (param->has_default &&
                   !const_kind_matches(param->type_name,
                                       param->default_value.kind)) {
            freya_checker_diag_ex(
                checker, param->default_value.span,
                FREYA_DIAG_ANNOTATION_INVALID,
                "annotation default type",
                "match the default constant to the parameter "
                "type",
                "annotation '%s' parameter '%s' default must be %s, found %s",
                short_name(decl->name), param->name,
                param->type_name,
                const_kind_name(param->default_value.kind));
        }
        for (j = 0; j < i; j++) {
            const FreyaAnnotationParam *other =
                (const FreyaAnnotationParam *)freya_vec_get(
                    &decl->params, j);
            if (strcmp(other->name, param->name) == 0) {
                freya_checker_diag_ex(
                    checker, param->span, FREYA_DIAG_ANNOTATION_INVALID,
                    "duplicate annotation parameter",
                    "rename one of the parameters",
                    "annotation '%s' parameter '%s' is declared twice",
                    short_name(decl->name), param->name);
            }
        }
    }
    checker->diags->current_file = saved_file;
}

void freya_checker_validate_annotations(FreyaChecker *checker) {
    FreyaProgram *program = checker->program;
    size_t i;
    size_t j;
    for (i = 0; i < program->annotation_decls.count; i++) {
        const FreyaAnnotationDecl *decl =
            (const FreyaAnnotationDecl *)freya_vec_get(
                &program->annotation_decls, i);
        validate_decl(checker, decl);
        for (j = 0; j < i; j++) {
            const FreyaAnnotationDecl *other =
                (const FreyaAnnotationDecl *)freya_vec_get(
                    &program->annotation_decls, j);
            if (decl->name != NULL && other->name != NULL &&
                strcmp(decl->name, other->name) == 0) {
                const char *saved = checker->diags->current_file;
                if (decl->file != NULL) {
                    checker->diags->current_file = decl->file;
                }
                freya_checker_diag_ex(
                    checker, decl->span, FREYA_DIAG_ANNOTATION_INVALID,
                    "duplicate annotation declaration",
                    "rename one of the declarations",
                    "annotation '%s' is already declared",
                    short_name(decl->name));
                checker->diags->current_file = saved;
            }
        }
    }
    for (i = 0; i < program->functions.count; i++) {
        validate_function_annotations(
            checker,
            (const FreyaFunction *)freya_vec_get(
                &program->functions, i),
            0);
    }
    for (i = 0; i < program->implement_blocks.count; i++) {
        const FreyaImplementDecl *implement =
            (const FreyaImplementDecl *)freya_vec_get(&program->implement_blocks, i);
        for (j = 0; j < implement->methods.count; j++) {
            validate_function_annotations(
                checker,
                (const FreyaFunction *)freya_vec_get(
                    &implement->methods, j),
                1);
        }
    }
    for (i = 0; i < program->traits.count; i++) {
        const FreyaTraitDecl *decl =
            (const FreyaTraitDecl *)freya_vec_get(
                &program->traits, i);
        char owner[224];
        if (decl->is_builtin) {
            continue;
        }
        snprintf(owner, sizeof owner, "trait '%s'",
                 short_name(decl->name));
        validate_list(checker, &decl->annotations,
                      FREYA_ANNOTATION_TARGET_TYPE, owner,
                      decl->file, NULL, NULL);
        for (j = 0; j < decl->methods.count; j++) {
            validate_function_annotations(
                checker,
                (const FreyaFunction *)freya_vec_get(
                    &decl->methods, j),
                1);
        }
    }
    for (i = 0; i < program->structs.count; i++) {
        const FreyaStructDecl *decl =
            (const FreyaStructDecl *)freya_vec_get(
                &program->structs, i);
        char owner[224];
        if (decl->is_builtin) {
            continue;
        }
        snprintf(owner, sizeof owner, "%s '%s'",
                 decl->is_class ? "CLASS" : "STRUCTURE",
                 short_name(decl->name));
        validate_list(checker, &decl->annotations,
                      FREYA_ANNOTATION_TARGET_TYPE, owner,
                      decl->file, NULL, decl);
        for (j = 0; j < decl->fields.count; j++) {
            const FreyaStructField *field =
                (const FreyaStructField *)freya_vec_get(
                    &decl->fields, j);
            char field_owner[512];
            snprintf(field_owner, sizeof field_owner,
                     "field '%s' of %s", field->name, owner);
            validate_list(checker, &field->annotations,
                          FREYA_ANNOTATION_TARGET_FIELD,
                          field_owner, decl->file, NULL, NULL);
        }
    }
    for (i = 0; i < program->enums.count; i++) {
        const FreyaEnumDecl *decl =
            (const FreyaEnumDecl *)freya_vec_get(&program->enums,
                                                 i);
        char owner[224];
        if (decl->is_builtin) {
            continue;
        }
        snprintf(owner, sizeof owner, "enumeration '%s'",
                 short_name(decl->name));
        validate_list(checker, &decl->annotations,
                      FREYA_ANNOTATION_TARGET_TYPE, owner,
                      decl->file, NULL, NULL);
        for (j = 0; j < decl->variants.count; j++) {
            const FreyaEnumVariant *variant =
                (const FreyaEnumVariant *)freya_vec_get(
                    &decl->variants, j);
            char variant_owner[512];
            snprintf(variant_owner, sizeof variant_owner,
                     "variant '%s' of %s", variant->name, owner);
            validate_list(checker, &variant->annotations,
                          FREYA_ANNOTATION_TARGET_VARIANT,
                          variant_owner, decl->file, NULL, NULL);
        }
    }
    for (i = 0; i < program->aliases.count; i++) {
        const FreyaAliasDecl *decl =
            (const FreyaAliasDecl *)freya_vec_get(
                &program->aliases, i);
        char owner[224];
        snprintf(owner, sizeof owner, "type alias '%s'",
                 short_name(decl->name));
        validate_list(checker, &decl->annotations,
                      FREYA_ANNOTATION_TARGET_TYPE, owner,
                      decl->file, NULL, NULL);
    }
    for (i = 0; i < program->constants.count; i++) {
        const FreyaConstantDecl *decl =
            (const FreyaConstantDecl *)freya_vec_get(
                &program->constants, i);
        char owner[224];
        snprintf(owner, sizeof owner, "constant '%s'",
                 short_name(decl->name));
        validate_list(checker, &decl->annotations,
                      FREYA_ANNOTATION_TARGET_CONSTANT, owner,
                      decl->file, NULL, NULL);
    }
}

/* Use-site deprecation warning (W2002). kind is "FUNCTION",
   "METHOD", "TYPE", "FIELD", "VARIANT", or "CONSTANT";
   display_name is the name as the user wrote it. A use inside
   the deprecated declaration itself (recursion) does not
   warn. */
void freya_checker_annotation_use_site(
    FreyaChecker *checker, FreyaSpan span,
    const FreyaVec *annotations, const char *kind,
    const char *display_name, const char *internal_name) {
    const FreyaAnnotation *deprecated;
    const char *since;
    const char *reason;
    const char *replacement;
    char message[512];
    char help[256];
    size_t used = 0;
    if (annotations == NULL ||
        !freya_checker_annotation_has(annotations, "deprecated")) {
        return;
    }
    if (internal_name != NULL && checker->function_name != NULL &&
        strcmp(checker->function_name, internal_name) == 0) {
        return;
    }
    deprecated = freya_annotation_find(annotations, "deprecated");
    if (deprecated == NULL) {
        deprecated = freya_annotation_find(annotations,
                                           "deprecated::warning");
    }
    since = freya_annotation_string_arg(deprecated, "since", 0);
    reason = freya_annotation_string_arg(deprecated, "reason", 1);
    replacement =
        freya_annotation_string_arg(deprecated, "replacement", 2);
    display_name = short_name(display_name);
    used += (size_t)snprintf(message + used, sizeof message - used,
                             "use of deprecated %s '%s'", kind,
                             display_name);
    if (since != NULL && used < sizeof message) {
        used += (size_t)snprintf(message + used,
                                 sizeof message - used,
                                 " (since %s)", since);
    }
    if (reason != NULL && used < sizeof message) {
        used += (size_t)snprintf(message + used,
                                 sizeof message - used, ": %s",
                                 reason);
    }
    if (replacement != NULL) {
        snprintf(help, sizeof help, "use '%s' instead",
                 replacement);
    } else {
        snprintf(help, sizeof help,
                 "migrate away from '%s'; it may be removed in "
                 "a future release",
                 display_name);
    }
    {
        /* The same use can be checked twice (generic
           substitution); warn once. */
        size_t i;
        for (i = 0; i < checker->diags->items.count; i++) {
            const FreyaDiag *earlier =
                (const FreyaDiag *)freya_vec_get(
                    &checker->diags->items, i);
            if (earlier->is_warning &&
                earlier->code == FREYA_DIAG_WARNING_DEPRECATED &&
                earlier->span.offset == span.offset &&
                earlier->span.line == span.line &&
                strcmp(earlier->message, message) == 0 &&
                ((earlier->file == NULL &&
                  checker->diags->current_file == NULL) ||
                 (earlier->file != NULL &&
                  checker->diags->current_file != NULL &&
                  strcmp(earlier->file,
                         checker->diags->current_file) == 0))) {
                return;
            }
        }
    }
    freya_diag_add_ex(checker->arena, checker->diags, span,
                      FREYA_DIAG_WARNING_DEPRECATED, "deprecated",
                      help, "%s", message);
}

/* Discarded-result warning (W2003) for an expression
   statement whose call target is must_use(). The checker
   stamps callee_function on resolved calls; a discarded
   await of such a call is still a discarded result. An
   'otherwise' statement discards explicitly and does not
   warn. */
void freya_checker_annotation_discarded(FreyaChecker *checker,
                                        FreyaExpr *expr) {
    const FreyaFunction *callee;
    const FreyaAnnotation *must_use;
    const char *reason;
    char help[256];
    while (expr != NULL &&
           (expr->kind == FREYA_EXPR_AWAIT ||
            expr->kind == FREYA_EXPR_UNSAFE)) {
        expr = expr->left;
    }
    if (expr == NULL || expr->callee_function == NULL) {
        return;
    }
    callee = expr->callee_function;
    if (!freya_checker_annotation_has(&callee->annotations,
                                      "must_use")) {
        return;
    }
    must_use = freya_annotation_find(&callee->annotations,
                                     "must_use");
    reason = freya_annotation_string_arg(must_use, "reason", 0);
    snprintf(help, sizeof help,
             "bind the result with 'VARIABLE', return it, or pass "
             "it on; discarding it is almost certainly a bug");
    if (reason != NULL) {
        freya_diag_add_ex(
            checker->arena, checker->diags, expr->span,
            FREYA_DIAG_WARNING_MUST_USE,
            "unused result", help,
            "unused result of 'must_use' %s '%s': %s",
            callee->is_method || callee->is_class_member
                ? "METHOD"
                : "FUNCTION",
            short_name(callee->name), reason);
    } else {
        freya_diag_add_ex(
            checker->arena, checker->diags, expr->span,
            FREYA_DIAG_WARNING_MUST_USE,
            "unused result", help,
            "unused result of 'must_use' %s '%s'",
            callee->is_method || callee->is_class_member
                ? "METHOD"
                : "FUNCTION",
            short_name(callee->name));
    }
}
