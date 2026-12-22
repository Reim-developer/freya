#include "parser/macro_internal.h"

/* Template and AST macro expansion into emitted tokens. */

static FreyaToken synth_token(FreyaTokenKind kind, const char *text,
                              FreyaSpan span, int origin) {
    FreyaToken token;
    memset(&token, 0, sizeof token);
    token.kind = kind;
    token.text = text;
    token.text_length = text == NULL ? 0 : strlen(text);
    token.span = span;
    token.span.macro_origin = origin;
    return token;
}

/* Serializes a type back to tokens, for typed template
   parameter bindings. The type was parsed from the template
   declaration, so every form here round-trips. */
static void emit_type_tokens(Emit *emit, const FreyaType *type,
                             FreyaSpan span, int origin) {
    size_t i;
    switch (type->kind) {
    case FREYA_TYPE_VOID:
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_IDENT, "void", span, origin));
        break;
    case FREYA_TYPE_INT:
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_IDENT, "int", span, origin));
        break;
    case FREYA_TYPE_FLOAT:
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_IDENT, "float", span, origin));
        break;
    case FREYA_TYPE_I32:
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_IDENT, "i32", span, origin));
        break;
    case FREYA_TYPE_U32:
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_IDENT, "u32", span, origin));
        break;
    case FREYA_TYPE_U64:
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_IDENT, "u64", span, origin));
        break;
    case FREYA_TYPE_F32:
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_IDENT, "f32", span, origin));
        break;
    case FREYA_TYPE_CHAR:
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_IDENT, "char", span, origin));
        break;
    case FREYA_TYPE_BOOL:
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_IDENT, "bool", span, origin));
        break;
    case FREYA_TYPE_STRING:
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_IDENT, "string", span, origin));
        break;
    case FREYA_TYPE_RANGE:
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_IDENT, "range", span, origin));
        break;
    case FREYA_TYPE_PTR:
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_IDENT, "ptr", span, origin));
        break;
    case FREYA_TYPE_ARRAY:
        emit_type_tokens(emit, type->elem, span, origin);
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_LBRACKET, NULL, span, origin));
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_RBRACKET, NULL, span, origin));
        break;
    case FREYA_TYPE_ITERATOR:
    case FREYA_TYPE_FUTURE:
    case FREYA_TYPE_TASK:
    case FREYA_TYPE_CHANNEL:
    case FREYA_TYPE_JOIN_HANDLE:
    case FREYA_TYPE_CALLBACK: {
        const char *name =
            type->kind == FREYA_TYPE_ITERATOR ? "Iterator"
            : type->kind == FREYA_TYPE_FUTURE ? "Future"
            : type->kind == FREYA_TYPE_TASK ? "Task"
            : type->kind == FREYA_TYPE_CHANNEL ? "Channel"
            : type->kind == FREYA_TYPE_JOIN_HANDLE ? "JoinHandle"
                                                   : "Callback";
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_IDENT, name, span, origin));
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_LT, NULL, span, origin));
        emit_type_tokens(emit, type->elem, span, origin);
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_GT, NULL, span, origin));
        break;
    }
    case FREYA_TYPE_FUNCTION:
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_FN, NULL, span, origin));
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_LPAREN, NULL, span, origin));
        for (i = 0; i < type->params.count; i++) {
            if (i > 0) {
                freya_macro_emit_token(emit, synth_token(FREYA_TOK_COMMA, NULL, span, origin));
            }
            emit_type_tokens(emit,
                             *(FreyaType *const *)freya_vec_get(
                                 &type->params, i),
                             span, origin);
        }
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_RPAREN, NULL, span, origin));
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_ARROW, NULL, span, origin));
        emit_type_tokens(emit, type->return_type, span, origin);
        break;
    case FREYA_TYPE_TUPLE:
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_LPAREN, NULL, span, origin));
        for (i = 0; i < type->params.count; i++) {
            if (i > 0) {
                freya_macro_emit_token(emit, synth_token(FREYA_TOK_COMMA, NULL, span, origin));
            }
            emit_type_tokens(emit,
                             *(FreyaType *const *)freya_vec_get(
                                 &type->params, i),
                             span, origin);
        }
        if (type->params.count == 1) {
            freya_macro_emit_token(emit, synth_token(FREYA_TOK_COMMA, NULL, span, origin));
        }
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_RPAREN, NULL, span, origin));
        break;
    case FREYA_TYPE_DYN:
    default: {
        if (type->kind == FREYA_TYPE_DYN) {
            freya_macro_emit_token(emit, synth_token(FREYA_TOK_IDENT, "dyn", span, origin));
        }
        if (type->module_alias != NULL) {
            freya_macro_emit_token(emit, synth_token(FREYA_TOK_IDENT,
                                         type->module_alias, span,
                                         origin));
            freya_macro_emit_token(emit, synth_token(FREYA_TOK_DOT, NULL, span, origin));
        }
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_IDENT,
                                     type->struct_name == NULL
                                         ? "int"
                                         : type->struct_name,
                                     span, origin));
        if (type->type_args.count > 0) {
            freya_macro_emit_token(emit, synth_token(FREYA_TOK_LT, NULL, span, origin));
            for (i = 0; i < type->type_args.count; i++) {
                if (i > 0) {
                    freya_macro_emit_token(emit, synth_token(FREYA_TOK_COMMA, NULL, span, origin));
                }
                emit_type_tokens(emit,
                                 *(FreyaType *const *)freya_vec_get(
                                     &type->type_args, i),
                                 span, origin);
            }
            freya_macro_emit_token(emit, synth_token(FREYA_TOK_GT, NULL, span, origin));
        }
        break;
    }
    }
}

/* One invocation argument: a token slice of the input. */
typedef struct {
    const FreyaToken *tokens;
    size_t count;
} MacroArg;

/* Splits invocation input at top-level commas. Returns the
   argument count, or (size_t)-1 after recording a diagnostic
   in emit. Empty input is zero arguments; one trailing comma
   is allowed. */
static size_t split_macro_args(const FreyaToken *input,
                               size_t input_count, MacroArg *args,
                               size_t args_capacity, Emit *emit) {
    size_t count = 0;
    size_t start = 0;
    size_t i;
    int depth = 0;
    int any = 0;
    for (i = 0; i < input_count; i++) {
        if (input[i].kind != FREYA_TOK_NEWLINE) {
            any = 1;
            break;
        }
    }
    if (!any) {
        return 0;
    }
    for (i = 0; i <= input_count; i++) {
        int at_end = i == input_count;
        if (!at_end && freya_macro_is_open(input[i].kind)) {
            depth++;
        } else if (!at_end && freya_macro_is_close(input[i].kind)) {
            depth--;
        }
        if (at_end ||
            (depth == 0 && input[i].kind == FREYA_TOK_COMMA)) {
            size_t begin = start;
            size_t end = i;
            while (begin < end &&
                   input[begin].kind == FREYA_TOK_NEWLINE) {
                begin++;
            }
            while (end > begin &&
                   input[end - 1].kind == FREYA_TOK_NEWLINE) {
                end--;
            }
            if (begin == end && at_end && count > 0) {
                break; /* trailing comma */
            }
            if (count >= args_capacity) {
                emit->failed = 1;
                snprintf(emit->message, sizeof emit->message,
                         "too many macro arguments");
                return (size_t)-1;
            }
            args[count].tokens = input + begin;
            args[count].count = end - begin;
            count++;
            start = i + 1;
        }
    }
    return count;
}

static int fragment_arg_valid(Expand *expand, const char *kind,
                              MacroArg arg) {
    FreyaDiagList scratch;
    int ok = 1;
    freya_diag_init(&scratch);
    if (strcmp(kind, "expr") == 0) {
        ok = freya_parse_expr_tokens(expand->arena, arg.tokens,
                                     arg.count, &scratch) != NULL;
    } else if (strcmp(kind, "ty") == 0) {
        ok = freya_parse_type_tokens(expand->arena, arg.tokens,
                                     arg.count, &scratch) != NULL;
    } else if (strcmp(kind, "pat") == 0) {
        ok = freya_parse_pattern_tokens(expand->arena, arg.tokens,
                                        arg.count, &scratch) != NULL;
    } else if (strcmp(kind, "stmt") == 0) {
        FreyaStmt *stmt = NULL;
        ok = freya_parse_stmt_tokens(expand->arena, arg.tokens,
                                     arg.count, &scratch, &stmt);
    } else if (strcmp(kind, "ident") == 0) {
        ok = arg.count == 1 &&
             arg.tokens[0].kind == FREYA_TOK_IDENT;
    } else if (strcmp(kind, "literal") == 0) {
        ok = arg.count == 1 &&
             (arg.tokens[0].kind == FREYA_TOK_INT ||
              arg.tokens[0].kind == FREYA_TOK_FLOAT ||
              arg.tokens[0].kind == FREYA_TOK_STRING ||
              arg.tokens[0].kind == FREYA_TOK_CHAR ||
              arg.tokens[0].kind == FREYA_TOK_TRUE ||
              arg.tokens[0].kind == FREYA_TOK_FALSE);
    }
    return ok;
}

/* Emits the template body with fragment parameters spliced.
   Typed parameter names stay for the binding the caller emits.
   A fragment parameter name after a dot (a field or method
   name) or before a colon in a struct literal is not a use. */
static void emit_template_body(Expand *expand,
                               const FreyaMacroDecl *decl,
                               const MacroArg *args, size_t arg_count,
                               Emit *emit, FreyaSpan span,
                               int origin) {
    const FreyaToken *body = (const FreyaToken *)decl->body;
    size_t i;
    size_t fixed = decl->params.count;
    int variadic = 0;
    if (fixed > 0) {
        const FreyaMacroParam *last =
            (const FreyaMacroParam *)freya_vec_get(&decl->params,
                                                   fixed - 1);
        variadic = last->is_variadic;
        if (variadic) {
            fixed--;
        }
    }
    for (i = 0; i < decl->body_count && !emit->failed; i++) {
        const FreyaToken *token = &body[i];
        size_t p;
        int spliced = 0;
        if (token->kind == FREYA_TOK_IDENT && token->text != NULL &&
            !(i > 0 && body[i - 1].kind == FREYA_TOK_DOT) &&
            !(i + 1 < decl->body_count &&
              body[i + 1].kind == FREYA_TOK_COLON && i > 0 &&
              (body[i - 1].kind == FREYA_TOK_LBRACE ||
               body[i - 1].kind == FREYA_TOK_COMMA))) {
            for (p = 0; p < decl->params.count; p++) {
                const FreyaMacroParam *param =
                    (const FreyaMacroParam *)freya_vec_get(
                        &decl->params, p);
                size_t a;
                if (param->fragment_kind == NULL ||
                    strcmp(param->name, token->text) != 0) {
                    continue;
                }
                if (param->is_variadic) {
                    /* A variadic fragment parameter splices as
                       an array literal of its arguments. */
                    freya_macro_emit_token(emit, synth_token(FREYA_TOK_LBRACKET,
                                                 NULL, span, origin));
                    for (a = fixed; a < arg_count; a++) {
                        size_t k;
                        if (a > fixed) {
                            freya_macro_emit_token(emit, synth_token(
                                                 FREYA_TOK_COMMA,
                                                 NULL, span, origin));
                        }
                        for (k = 0; k < args[a].count; k++) {
                            freya_macro_emit_token(emit, args[a].tokens[k]);
                        }
                    }
                    freya_macro_emit_token(emit, synth_token(FREYA_TOK_RBRACKET,
                                                 NULL, span, origin));
                } else {
                    size_t k;
                    for (k = 0; k < args[p].count; k++) {
                        freya_macro_emit_token(emit, args[p].tokens[k]);
                    }
                }
                spliced = 1;
                break;
            }
        }
        if (!spliced) {
            FreyaToken copy = *token;
            copy.span.macro_origin = origin;
            freya_macro_emit_token(emit, copy);
        }
    }
    (void)expand;
}

/* Expands one template invocation into emitted tokens. */
int freya_macro_expand_template(Expand *expand,
                           const FreyaMacroDecl *decl,
                           const FreyaToken *input,
                           size_t input_count, FreyaSpan span,
                           MacroContext context, Emit *emit,
                           int origin) {
    MacroArg args[64];
    size_t arg_count;
    size_t fixed = decl->params.count;
    size_t i;
    int variadic = 0;
    int has_typed = 0;
    int returns_value = decl->return_type != NULL &&
                        decl->return_type->kind != FREYA_TYPE_VOID;
    memset(emit, 0, sizeof *emit);
    arg_count = split_macro_args(input, input_count, args, 64, emit);
    if (arg_count == (size_t)-1) {
        return 0;
    }
    if (fixed > 0) {
        const FreyaMacroParam *last =
            (const FreyaMacroParam *)freya_vec_get(&decl->params,
                                                   fixed - 1);
        variadic = last->is_variadic;
        if (variadic) {
            fixed--;
        }
    }
    if (arg_count < fixed || (!variadic && arg_count > fixed)) {
        emit->failed = 1;
        snprintf(emit->message, sizeof emit->message,
                 "template '%s' expects %s%zu argument(s), got %zu",
                 decl->name, variadic ? "at least " : "", fixed,
                 arg_count);
        return 0;
    }
    for (i = 0; i < decl->params.count; i++) {
        const FreyaMacroParam *param =
            (const FreyaMacroParam *)freya_vec_get(&decl->params, i);
        if (param->fragment_kind == NULL) {
            has_typed = 1;
        }
        if (param->fragment_kind != NULL &&
            strcmp(param->fragment_kind, "ast") != 0) {
            size_t begin = param->is_variadic ? fixed : i;
            size_t end = param->is_variadic ? arg_count : i + 1;
            size_t a;
            for (a = begin; a < end; a++) {
                if (!fragment_arg_valid(expand,
                                        param->fragment_kind,
                                        args[a])) {
                    emit->failed = 1;
                    snprintf(emit->message, sizeof emit->message,
                             "argument for template parameter '%s' "
                             "is not a valid %s",
                             param->name, param->fragment_kind);
                    return 0;
                }
            }
        }
    }
    /* The body must not rebind a parameter name: substitution
       is by name, so a shadowing binding would be ambiguous. */
    {
        const FreyaToken *body = (const FreyaToken *)decl->body;
        for (i = 0; i + 1 < decl->body_count; i++) {
            if ((body[i].kind == FREYA_TOK_LET ||
                 body[i].kind == FREYA_TOK_VAR ||
                 body[i].kind == FREYA_TOK_FOR) &&
                body[i + 1].kind == FREYA_TOK_IDENT) {
                size_t p;
                for (p = 0; p < decl->params.count; p++) {
                    const FreyaMacroParam *param =
                        (const FreyaMacroParam *)freya_vec_get(
                            &decl->params, p);
                    if (strcmp(param->name, body[i + 1].text) == 0) {
                        emit->failed = 1;
                        snprintf(emit->message, sizeof emit->message,
                                 "template body rebinds parameter "
                                 "'%s'; rename the local",
                                 param->name);
                        return 0;
                    }
                }
            }
        }
    }
    if (context == MACRO_CTX_EXPR && !returns_value) {
        emit->failed = 1;
        snprintf(emit->message, sizeof emit->message,
                 "template '%s' returns no value; invoke it in "
                 "statement position or declare a return type",
                 decl->name);
        return 0;
    }
    if ((context == MACRO_CTX_ITEM || context == MACRO_CTX_TYPE ||
         context == MACRO_CTX_PATTERN) &&
        has_typed) {
        emit->failed = 1;
        snprintf(emit->message, sizeof emit->message,
                 "template '%s' has typed parameters, which have "
                 "no value in this position; use fragment "
                 "parameters here",
                 decl->name);
        return 0;
    }
    if (context == MACRO_CTX_EXPR ||
        (context == MACRO_CTX_STMT && returns_value)) {
        /* Value template: an immediately applied lambda binds
           typed parameters once, type-checks them, and gives
           the body its own scope; return yields the value. */
        size_t typed_index = 0;
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_LPAREN, NULL, span, origin));
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_FN, NULL, span, origin));
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_LPAREN, NULL, span, origin));
        for (i = 0; i < decl->params.count; i++) {
            const FreyaMacroParam *param =
                (const FreyaMacroParam *)freya_vec_get(&decl->params,
                                                       i);
            if (param->fragment_kind != NULL) {
                continue;
            }
            if (typed_index++ > 0) {
                freya_macro_emit_token(emit, synth_token(FREYA_TOK_COMMA, NULL, span, origin));
            }
            freya_macro_emit_token(emit, synth_token(FREYA_TOK_IDENT, param->name,
                                         span, origin));
            freya_macro_emit_token(emit, synth_token(FREYA_TOK_COLON, NULL, span, origin));
            emit_type_tokens(emit, param->type, span, origin);
            if (param->is_variadic) {
                freya_macro_emit_token(emit, synth_token(FREYA_TOK_LBRACKET, NULL, span, origin));
                freya_macro_emit_token(emit, synth_token(FREYA_TOK_RBRACKET, NULL, span, origin));
            }
        }
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_RPAREN, NULL, span, origin));
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_ARROW, NULL, span, origin));
        emit_type_tokens(emit, decl->return_type, span, origin);
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_COLON, NULL, span, origin));
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_NEWLINE, NULL, span, origin));
        emit_template_body(expand, decl, args, arg_count, emit, span,
                           origin);
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_NEWLINE, NULL, span, origin));
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_END, NULL, span, origin));
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_RPAREN, NULL, span, origin));
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_LPAREN, NULL, span, origin));
        typed_index = 0;
        for (i = 0; i < decl->params.count; i++) {
            const FreyaMacroParam *param =
                (const FreyaMacroParam *)freya_vec_get(&decl->params,
                                                       i);
            size_t a;
            size_t k;
            if (param->fragment_kind != NULL) {
                continue;
            }
            if (typed_index++ > 0) {
                freya_macro_emit_token(emit, synth_token(FREYA_TOK_COMMA, NULL, span, origin));
            }
            if (param->is_variadic) {
                freya_macro_emit_token(emit, synth_token(FREYA_TOK_LBRACKET, NULL, span, origin));
                for (a = fixed; a < arg_count; a++) {
                    if (a > fixed) {
                        freya_macro_emit_token(emit, synth_token(FREYA_TOK_COMMA, NULL, span, origin));
                    }
                    for (k = 0; k < args[a].count; k++) {
                        freya_macro_emit_token(emit, args[a].tokens[k]);
                    }
                }
                freya_macro_emit_token(emit, synth_token(FREYA_TOK_RBRACKET, NULL, span, origin));
            } else {
                for (k = 0; k < args[i].count; k++) {
                    freya_macro_emit_token(emit, args[i].tokens[k]);
                }
            }
        }
        freya_macro_emit_token(emit, synth_token(FREYA_TOK_RPAREN, NULL, span, origin));
        return !emit->failed;
    }
    if (context == MACRO_CTX_STMT && has_typed) {
        /* Statement template with typed parameters: bind each
           once with a hygienic let, then splice the body so
           return, break, and continue keep caller meaning. */
        for (i = 0; i < decl->params.count; i++) {
            const FreyaMacroParam *param =
                (const FreyaMacroParam *)freya_vec_get(&decl->params,
                                                       i);
            size_t a;
            size_t k;
            if (param->fragment_kind != NULL) {
                continue;
            }
            freya_macro_emit_token(emit, synth_token(FREYA_TOK_LET, NULL, span, origin));
            freya_macro_emit_token(emit, synth_token(FREYA_TOK_IDENT, param->name,
                                         span, origin));
            freya_macro_emit_token(emit, synth_token(FREYA_TOK_COLON, NULL, span, origin));
            emit_type_tokens(emit, param->type, span, origin);
            if (param->is_variadic) {
                freya_macro_emit_token(emit, synth_token(FREYA_TOK_LBRACKET, NULL, span, origin));
                freya_macro_emit_token(emit, synth_token(FREYA_TOK_RBRACKET, NULL, span, origin));
            }
            freya_macro_emit_token(emit, synth_token(FREYA_TOK_ASSIGN, NULL, span, origin));
            if (param->is_variadic) {
                freya_macro_emit_token(emit, synth_token(FREYA_TOK_LBRACKET, NULL, span, origin));
                for (a = fixed; a < arg_count; a++) {
                    if (a > fixed) {
                        freya_macro_emit_token(emit, synth_token(FREYA_TOK_COMMA, NULL, span, origin));
                    }
                    for (k = 0; k < args[a].count; k++) {
                        freya_macro_emit_token(emit, args[a].tokens[k]);
                    }
                }
                freya_macro_emit_token(emit, synth_token(FREYA_TOK_RBRACKET, NULL, span, origin));
            } else {
                for (k = 0; k < args[i].count; k++) {
                    freya_macro_emit_token(emit, args[i].tokens[k]);
                }
            }
            freya_macro_emit_token(emit, synth_token(FREYA_TOK_NEWLINE, NULL, span, origin));
        }
    }
    emit_template_body(expand, decl, args, arg_count, emit, span,
                       origin);
    return !emit->failed;
}

