#include "parser/internal.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Primary expressions: literals, names, lambda, and the
   call, collection, struct, and qualified-name tails. */
/* Parses { k: v, ... } for Map or { x, ... } for Set into a
   collection literal whose text/type_args are already set. */
FreyaExpr *freya_parser_parse_collection_literal_body(Parser *parser,
                                                FreyaExpr *expr) {
    int is_map = strcmp(expr->text, "Map") == 0;
    advance(parser); /* { */
    skip_newlines(parser);
    if (!check(parser, FREYA_TOK_RBRACE)) {
        for (;;) {
            FreyaExpr *entry;
            parser->depth++;
            entry = freya_parser_parse_expr(parser);
            parser->depth--;
            FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                           entry);
            skip_newlines(parser);
            if (is_map) {
                FreyaExpr *value;
                freya_parser_expect(parser, FREYA_TOK_COLON,
                       "':' between map key and value");
                skip_newlines(parser);
                parser->depth++;
                value = freya_parser_parse_expr(parser);
                parser->depth--;
                FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                               value);
                skip_newlines(parser);
            }
            if (!match(parser, FREYA_TOK_COMMA)) break;
            skip_newlines(parser);
            if (check(parser, FREYA_TOK_RBRACE)) break;
        }
    }
    skip_newlines(parser);
    freya_parser_expect(parser, FREYA_TOK_RBRACE, "'}'");
    return expr;
}

/* Parses { field: value, ... } into a struct literal expression whose
   text/module_alias/type_args are already set. */
FreyaExpr *freya_parser_parse_struct_literal_body(Parser *parser,
                                            FreyaExpr *expr) {
    advance(parser); /* { */
    skip_newlines(parser);
    if (!check(parser, FREYA_TOK_RBRACE)) {
        for (;;) {
            const FreyaToken *field =
                freya_parser_expect(parser, FREYA_TOK_IDENT, "a field name");
            FreyaFieldInit init;
            freya_parser_expect(parser, FREYA_TOK_COLON, "':' after field name");
            skip_newlines(parser);
            parser->depth++;
            init.value = freya_parser_parse_expr(parser);
            parser->depth--;
            init.name = field->text;
            init.span = field->span;
            FREYA_VEC_PUSH(parser->arena, &expr->fields, FreyaFieldInit,
                           init);
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) {
                break;
            }
            skip_newlines(parser);
            if (check(parser, FREYA_TOK_RBRACE)) {
                break;
            }
        }
    }
    skip_newlines(parser);
    freya_parser_expect(parser, FREYA_TOK_RBRACE, "'}'");
    return expr;
}


/* Parses ( [ name ":" ] expr { "," ... } ). Named arguments record
   the name in arg_names parallel to args (NULL for positional);
   the checker resolves them against the callee parameters. */
void freya_parser_parse_call_args(Parser *parser, FreyaExpr *expr) {
    advance(parser); /* ( */
    skip_newlines(parser);
    if (!check(parser, FREYA_TOK_RPAREN)) {
        for (;;) {
            FreyaExpr *arg;
            const char *arg_name = NULL;
            if (check(parser, FREYA_TOK_IDENT) &&
                peek_at(parser, 1)->kind == FREYA_TOK_COLON) {
                arg_name = advance(parser)->text;
                advance(parser); /* : */
                skip_newlines(parser);
            }
            parser->depth++;
            arg = freya_parser_parse_expr(parser);
            parser->depth--;
            FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *, arg);
            FREYA_VEC_PUSH(parser->arena, &expr->arg_names, const char *,
                           arg_name);
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) {
                break;
            }
            skip_newlines(parser);
        }
    }
    skip_newlines(parser);
    freya_parser_expect(parser, FREYA_TOK_RPAREN, "')' after arguments");
}

/* Parses ::B, ::B::C, longer qualified chains, and their call,
   generic, and struct literal tails after a leading name. The
   qualifier is deliberately ambiguous in the syntax:
   Enum::Variant, Type::new(...), alias::function(...),
   alias::CONST, alias::Struct { ... }, and the full-path
   std::build::Builder share this shape, and the loader
   resolves which declaration the qualifier names. */
FreyaExpr *freya_parser_parse_enum_variant_tail(Parser *parser,
                                          const char *enum_name,
                                          const char *module_alias,
                                          FreyaVec type_args,
                                          FreyaSpan span) {
    const FreyaToken *variant;
    FreyaQualifiedName qualified;
    size_t count;
    FreyaExpr *expr = freya_parser_new_expr(parser, FREYA_EXPR_ENUM_VARIANT, span);
    freya_parser_expect(parser, FREYA_TOK_COLONCOLON, "'::' before the variant name");
    /* 'new' is accepted here so Type::new(...) reaches the
       checker, which diagnoses the removed constructor
       spelling with the new Type(...) migration. */
    variant = check(parser, FREYA_TOK_NEW)
                  ? advance(parser)
                  : freya_parser_expect(parser, FREYA_TOK_IDENT,
                                        "a variant name");
    expr->type_args = type_args;
    /* Further segments shift the chain left: the qualifier
       grows by the segment that stops being the type name.
       alias::Enum::Variant, std::build::capitalize, and
       std::build::Backend::Native share this shape; the loader
       splits qualifier from member by the longest import
       binding the qualifier prefixes. Segments collect in
       written order and the qualifier joins once, so a long
       chain stays linear. */
    freya_parser_qualified_init(&qualified);
    if (module_alias != NULL) {
        freya_parser_qualified_push(parser, &qualified,
                                    module_alias);
    }
    freya_parser_qualified_push(parser, &qualified, enum_name);
    freya_parser_qualified_push(
        parser, &qualified,
        variant->kind == FREYA_TOK_NEW ? "new" : variant->text);
    while (check(parser, FREYA_TOK_COLONCOLON) &&
           (peek_at(parser, 1)->kind == FREYA_TOK_IDENT ||
            peek_at(parser, 1)->kind == FREYA_TOK_NEW)) {
        const FreyaToken *member;
        advance(parser); /* :: */
        member = advance(parser);
        freya_parser_qualified_push(
            parser, &qualified,
            member->kind == FREYA_TOK_NEW ? "new" : member->text);
    }
    count = freya_parser_qualified_count(&qualified);
    expr->text = freya_parser_qualified_segment(&qualified, count - 1);
    expr->resolved_name =
        freya_parser_qualified_segment(&qualified, count - 2);
    expr->module_alias =
        freya_parser_qualified_join(parser, &qualified, count - 2);
    if (check(parser, FREYA_TOK_LT) && expr->type_args.count == 0) {
        FreyaVec args;
        if (freya_parser_try_parse_type_args(parser, &args)) {
            expr->type_args = args;
        }
    }
    if (check(parser, FREYA_TOK_LBRACE) &&
        !parser->no_struct_literal) {
        /* alias::Struct { ... } and std::build::Target { ... }:
           the qualifier is every segment before the type name. */
        expr->kind = FREYA_EXPR_STRUCT_LITERAL;
        expr->module_alias = freya_parser_qualified_join(
            parser, &qualified, count - 1);
        expr->resolved_name = NULL;
        return freya_parser_parse_struct_literal_body(parser, expr);
    }
    if (check(parser, FREYA_TOK_LPAREN)) {
        expr->qualified_call = 1;
        freya_parser_parse_call_args(parser, expr);
    }
    return expr;
}

/* The capture list of an anonymous function literal:
   [capture total, count] names every outer binding the body
   uses, [auto capture] opts in to capturing every free
   variable the body uses, and an absent list captures
   nothing. 'capture' and 'auto' are contextual: they stay
   ordinary identifiers everywhere else. */
static void parse_capture_list(Parser *parser,
                               FreyaFunction *function) {
    const FreyaToken *open = advance(parser); /* [ */
    const FreyaToken *close;
    skip_newlines(parser);
    function->capture_mode = FREYA_CAPTURE_EXPLICIT;
    if (check(parser, FREYA_TOK_IDENT) &&
        strcmp(peek(parser)->text, "auto") == 0) {
        advance(parser); /* auto */
        skip_newlines(parser);
        if (check(parser, FREYA_TOK_IDENT) &&
            strcmp(peek(parser)->text, "capture") == 0) {
            advance(parser); /* capture */
            function->capture_mode = FREYA_CAPTURE_AUTO;
        } else {
            freya_parser_error_ex(
                parser, open->span,
                    FREYA_DIAG_PARSE_EXPECTED, "incomplete capture list",
                "write '[auto capture]' to capture every free "
                "variable the body uses, or '[capture name]' to "
                "name them",
                "expected 'capture' after 'auto' in the capture "
                "list");
            function->capture_mode = FREYA_CAPTURE_AUTO;
        }
        skip_newlines(parser);
        if (!check(parser, FREYA_TOK_RBRACKET)) {
            freya_parser_error_ex(
                parser, peek(parser)->span,
                    FREYA_DIAG_PARSE_INVALID_DECLARATION,
                "names after '[auto capture]'",
                "write '[auto capture]' alone, or name every "
                "capture as in '[capture total, count]'",
                "'[auto capture]' takes no names; it captures "
                "every free variable the body uses");
            while (!check(parser, FREYA_TOK_RBRACKET) &&
                   !check(parser, FREYA_TOK_EOF) &&
                   !check(parser, FREYA_TOK_NEWLINE)) {
                advance(parser);
            }
        }
    } else {
        if (check(parser, FREYA_TOK_IDENT) &&
            strcmp(peek(parser)->text, "capture") == 0) {
            advance(parser); /* capture */
        } else {
            freya_parser_error_ex(
                parser, open->span,
                    FREYA_DIAG_PARSE_EXPECTED, "missing 'capture'",
                "write '[capture total]' to name the captured "
                "bindings, or '[auto capture]' for every free "
                "variable the body uses",
                "expected 'capture' or 'auto capture' in the "
                "capture list");
        }
        skip_newlines(parser);
        while (!check(parser, FREYA_TOK_RBRACKET) &&
               !check(parser, FREYA_TOK_EOF)) {
            const FreyaToken *name;
            FreyaCaptureDecl decl;
            if (check(parser, FREYA_TOK_MUTABLE)) {
                freya_parser_error_ex(
                    parser, peek(parser)->span, FREYA_DIAG_PARSE_UNEXPECTED,
                    "'mutable' in the capture list",
                    "write '[capture count]'; whether the capture "
                    "shares a cell comes from the binding, so a "
                    "'mutable var' is captured by reference and a "
                    "'var' by value",
                    "the capture list names bindings only; "
                    "'mutable' belongs on the declaration");
                advance(parser); /* mutable */
                skip_newlines(parser);
            }
            name = freya_parser_expect(parser, FREYA_TOK_IDENT,
                                       "a captured binding name");
            decl.name = name->text;
            decl.span = name->span;
            FREYA_VEC_PUSH(parser->arena,
                           &function->declared_captures,
                           FreyaCaptureDecl, decl);
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) break;
            skip_newlines(parser);
        }
    }
    skip_newlines(parser);
    close = freya_parser_expect(parser, FREYA_TOK_RBRACKET,
                                "']' to close the capture list");
    function->capture_list_span = open->span;
    function->capture_list_span.length =
        close->span.offset + close->span.length - open->span.offset;
}

/* Parses an anonymous function literal after its head
   ('anonymous function', optionally preceded by 'async' or
   'generator', or the removed 'fn' spelling the caller has
   already diagnosed). The capture list comes before the
   parameters; '=>' introduces an expression body and ':'
   a block body closed by 'end'. */
static FreyaExpr *parse_lambda(Parser *parser, FreyaSpan span,
                               int is_generator, int is_async,
                               int removed_fn_spelling) {
    FreyaFunction *function =
        freya_parser_new_function(parser, "<lambda>", span);
    FreyaExpr *expr =
        freya_parser_make_lambda_expr(parser, function, span);
    function->is_lambda = 1;
    function->is_generator = is_generator;
    function->is_async = is_async;
    /* The removed fn spelling captured implicitly; keep that
       meaning during recovery so its one migration diagnostic
       does not cascade into capture errors. */
    function->capture_mode = removed_fn_spelling
                                 ? FREYA_CAPTURE_AUTO
                                 : FREYA_CAPTURE_EXPLICIT;
    if (check(parser, FREYA_TOK_LT)) {
        int depth = 0;
        freya_parser_error_ex(
            parser, peek(parser)->span, FREYA_DIAG_PARSE_INVALID_DECLARATION,
            "generic anonymous function",
            "declare a named generic function and use it as a "
            "value with explicit type arguments, as in "
            "'identity<int>', or write the concrete parameter "
            "types here",
            "an anonymous function cannot declare type "
            "parameters; its type 'Function(T) -> U' is always "
            "concrete");
        do {
            if (check(parser, FREYA_TOK_LT)) depth++;
            if (check(parser, FREYA_TOK_GT)) depth--;
            if (check(parser, FREYA_TOK_SHR)) depth -= 2;
            advance(parser);
        } while (depth > 0 && !check(parser, FREYA_TOK_EOF) &&
                 !check(parser, FREYA_TOK_NEWLINE));
    }
    skip_newlines(parser);
    if (check(parser, FREYA_TOK_LBRACKET)) {
        parse_capture_list(parser, function);
        skip_newlines(parser);
    }
    freya_parser_expect(parser, FREYA_TOK_LPAREN,
                        "'(' after 'anonymous function'");
    skip_newlines(parser);
    if (!check(parser, FREYA_TOK_RPAREN)) {
        for (;;) {
            FreyaParam param;
            const FreyaToken *param_name;
            memset(&param, 0, sizeof param);
            param.is_mutable =
                freya_parser_parse_mutable_param(parser);
            param_name = freya_parser_expect(parser, FREYA_TOK_IDENT, "a parameter name");
            param.name = param_name->text;
            param.span = param_name->span;
            if (check(parser, FREYA_TOK_COMMA) ||
                check(parser, FREYA_TOK_RPAREN)) {
                param.type = NULL; /* inferred from expected type */
                param.is_inferred = parser->concise;
                param.annotation_missing = !parser->concise;
            } else {
                freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the parameter name");
                param.type = freya_parser_parse_type(parser);
            }
            if (check(parser, FREYA_TOK_ELLIPSIS) ||
                check(parser, FREYA_TOK_ASSIGN)) {
                freya_parser_error_at(parser, peek(parser)->span,
                    FREYA_DIAG_PARSE_UNEXPECTED,
                         "anonymous function parameters cannot have "
                         "default values or be variadic; function "
                         "values take every argument explicitly");
                if (match(parser, FREYA_TOK_ASSIGN)) {
                    skip_newlines(parser);
                    freya_parser_parse_expr(parser);
                } else {
                    advance(parser);
                }
            }
            FREYA_VEC_PUSH(parser->arena, &function->params, FreyaParam, param);
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) break;
            skip_newlines(parser);
        }
    }
    skip_newlines(parser);
    freya_parser_expect(parser, FREYA_TOK_RPAREN, "')' after the parameters");
    if (!check(parser, FREYA_TOK_ARROW)) {
        function->return_inferred = parser->concise;
        function->return_annotation_missing = !parser->concise;
        function->return_type =
            freya_parser_new_type(parser, FREYA_TYPE_ERROR, span);
    } else {
        freya_parser_expect(parser, FREYA_TOK_ARROW, "'->' before the return type");
        function->return_type = freya_parser_parse_type(parser);
    }
    if (match(parser, FREYA_TOK_FAT_ARROW)) {
        FreyaStmt *stmt = freya_parser_new_stmt(parser, FREYA_STMT_RETURN, span);
        if (is_generator) {
            freya_parser_error_ex(
                parser, span,
                    FREYA_DIAG_PARSE_UNEXPECTED, "generator expression body",
                "write 'generator anonymous function (...) -> "
                "Iterator<T>:' with yield statements and 'end'",
                "a generator anonymous function must use a block "
                "body with yield statements");
        }
        skip_newlines(parser);
        parser->depth++;
        stmt->expr = freya_parser_parse_expr(parser);
        parser->depth--;
        FREYA_VEC_PUSH(parser->arena, &function->body, FreyaStmt *, stmt);
    } else {
        freya_parser_expect(parser, FREYA_TOK_COLON, "':' or '=>' after the return type");
        freya_parser_parse_block(parser, &function->body);
        freya_parser_expect(parser, FREYA_TOK_END,
                            "'end' to close the anonymous function");
    }
    return expr;
}

/* One format-spec number from digit text, clamped to INT_MAX.
   The checker rejects width and precision above 1000, so clamping
   preserves the diagnostic for every out-of-range value instead
   of overflowing int the way atoi did. */
static int parse_format_number(const char *text) {
    char *end = NULL;
    long value;
    errno = 0;
    value = strtol(text, &end, 10);
    if (errno == ERANGE || value > INT_MAX) {
        return INT_MAX;
    }
    if (end == text || value < 0) {
        return -1;
    }
    return (int)value;
}

static int clamp_format_value(int64_t value) {
    return value > INT_MAX ? INT_MAX : (int)value;
}

/* The removed fn(...) literal spelling. Parsing continues
   with the old meaning so one diagnostic does not cascade. */
static void error_removed_fn_literal(Parser *parser, FreyaSpan span,
                                     const char *prefix) {
    char help[256];
    snprintf(help, sizeof help,
             "write '%sanonymous function [capture name] "
             "(x: int) -> int => x + 1', naming every captured "
             "binding, or '[auto capture]' for all of them; "
             "'Function(int) -> int' is the type",
             prefix);
    freya_parser_error_ex(
        parser, span,
            FREYA_DIAG_PARSE_REMOVED_SPELLING,
            "removed 'fn' literal spelling", help,
        "the 'fn' anonymous function spelling was removed; "
        "the function type is spelled 'Function(A) -> B'");
}

/* Parses an anonymous function literal whose async or
   generator prefix (possibly empty) the caller consumed:
   'anonymous function' starts the literal, the removed 'fn'
   spelling is diagnosed and recovered. */
static FreyaExpr *parse_anonymous_function(Parser *parser,
                                          FreyaSpan span,
                                          int is_generator,
                                          int is_async) {
    const char *prefix = is_generator ? "generator "
                         : is_async   ? "async "
                                      : "";
    if (check(parser, FREYA_TOK_IDENT) &&
        strcmp(peek(parser)->text, "anonymous") == 0 &&
        peek_at(parser, 1)->kind == FREYA_TOK_FUNCTION) {
        advance(parser); /* anonymous */
        advance(parser); /* function */
        return parse_lambda(parser, span, is_generator, is_async, 0);
    }
    if (check(parser, FREYA_TOK_FN)) {
        error_removed_fn_literal(parser, peek(parser)->span, prefix);
        advance(parser); /* fn */
        return parse_lambda(parser, span, is_generator, is_async, 1);
    }
    {
        char help[192];
        snprintf(help, sizeof help,
                 "write '%sanonymous function (x: int) -> int "
                 "=> x + 1'",
                 prefix);
        freya_parser_error_ex(
            parser, peek(parser)->span, FREYA_DIAG_PARSE_EXPECTED,
            "expected 'anonymous function'", help,
            "expected 'anonymous function' after the prefix");
    }
    return parse_lambda(parser, span, is_generator, is_async, 1);
}

FreyaExpr *freya_parser_parse_primary(Parser *parser) {
    const FreyaToken *token = peek(parser);
    FreyaExpr *expr;
    if (parser->depth > FREYA_MAX_EXPR_DEPTH) {
        freya_parser_error_at(parser, token->span,
            FREYA_DIAG_PARSE_TOO_DEEP, "expression is nested too deeply");
        if (!check(parser, FREYA_TOK_EOF) &&
            !check(parser, FREYA_TOK_NEWLINE)) {
            advance(parser); /* guarantee recovery makes progress */
        }
        return freya_parser_new_expr(parser, FREYA_EXPR_INT, token->span);
    }
    if (parser->concise && token->kind == FREYA_TOK_BACKSLASH) {
        advance(parser);
        return freya_parser_concise_lambda(parser, token->span);
    }
    if (!parser->concise && token->kind == FREYA_TOK_BACKSLASH) {
        advance(parser);
        freya_parser_error_ex(
            parser, token->span,
                FREYA_DIAG_PARSE_UNEXPECTED, "concise lambda in explicit file",
            "write 'anonymous function [capture name] "
            "(x: int) -> int => x + 1' with explicit types and "
            "captures, or enable concise mode for this file "
            "with 'enable: concise;' as its first declaration",
            "the concise lambda spelling is only available in "
            "a concise file");
        return freya_parser_concise_lambda(parser, token->span);
    }
    if (token->kind == FREYA_TOK_IDENT &&
        strcmp(token->text, "anonymous") == 0 &&
        peek_at(parser, 1)->kind == FREYA_TOK_FUNCTION) {
        return parse_anonymous_function(parser, token->span, 0, 0);
    }
    if (parser->concise && token->kind == FREYA_TOK_IDENT &&
        strcmp(token->text, "do") == 0 &&
        parser->pos + 1 < parser->count &&
        parser->tokens[parser->pos + 1].kind == FREYA_TOK_NEWLINE) {
        advance(parser);
        return freya_parser_concise_do(parser, token->span);
    }
    if (parser->concise && token->kind == FREYA_TOK_LET) {
        advance(parser);
        freya_parser_error_let(parser, token->span);
        return freya_parser_concise_var(parser, 0, token->span);
    }
    if (parser->concise &&
        (token->kind == FREYA_TOK_VAR ||
         token->kind == FREYA_TOK_MUTABLE)) {
        int is_mutable = token->kind == FREYA_TOK_MUTABLE;
        advance(parser);
        if (is_mutable && !match(parser, FREYA_TOK_VAR)) {
            freya_parser_error_ex(
                parser, peek(parser)->span, FREYA_DIAG_PARSE_EXPECTED,
                "expected 'var' after 'mutable'",
                "write 'mutable var name = value in body'",
                "expected 'var' after 'mutable', found a "
                "binding name");
        }
        return freya_parser_concise_var(parser, is_mutable,
                                        token->span);
    }
    switch (token->kind) {
    case FREYA_TOK_NEW: {
        /* new Type(args), new alias::Type(args), and
           new Type<args>(args): the constructor expression.
           It lowers to the same node the removed
           Type::new(args) spelling produced, flagged so the
           checker can tell the spellings apart. */
        const FreyaToken *type_name;
        advance(parser); /* new */
        if (!check(parser, FREYA_TOK_IDENT)) {
            freya_parser_error_ex(
                parser, peek(parser)->span, FREYA_DIAG_PARSE_EXPECTED,
                "expected a type name after 'new'",
                "write 'new Point(10, 20)'",
                "expected a type name after 'new', found an "
                "expression");
            return freya_parser_new_expr(parser, FREYA_EXPR_INT,
                                         token->span);
        }
        type_name = advance(parser);
        expr = freya_parser_new_expr(parser,
                                     FREYA_EXPR_ENUM_VARIANT,
                                     type_name->span);
        expr->text = "new";
        expr->is_new_expr = 1;
        expr->qualified_call = 1;
        {
            FreyaQualifiedName qualified;
            size_t count;
            freya_parser_qualified_init(&qualified);
            freya_parser_qualified_push(parser, &qualified,
                                        type_name->text);
            while (check(parser, FREYA_TOK_COLONCOLON) &&
                   peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
                advance(parser); /* :: */
                freya_parser_qualified_push(
                    parser, &qualified, advance(parser)->text);
            }
            count = freya_parser_qualified_count(&qualified);
            expr->resolved_name = freya_parser_qualified_segment(
                &qualified, count - 1);
            expr->module_alias = freya_parser_qualified_join(
                parser, &qualified, count - 1);
        }
        if (check(parser, FREYA_TOK_LT)) {
            FreyaVec type_args;
            if (freya_parser_try_parse_type_args(parser,
                                                 &type_args)) {
                expr->type_args = type_args;
            }
        }
        if (check(parser, FREYA_TOK_LPAREN)) {
            freya_parser_parse_call_args(parser, expr);
        } else {
            freya_parser_error_ex(
                parser, peek(parser)->span, FREYA_DIAG_PARSE_EXPECTED,
                "expected '(' after the constructor type",
                "write 'new Point(10, 20)' with the constructor "
                "arguments in parentheses",
                "expected '(' after the constructor type in a "
                "'new' expression");
        }
        return expr;
    }
    case FREYA_TOK_FN:
        return parse_anonymous_function(parser, token->span, 0, 0);
    case FREYA_TOK_GENERATOR:
        advance(parser);
        return parse_anonymous_function(parser, token->span, 1, 0);
    case FREYA_TOK_ASYNC:
        /* async::sleep(...) is a module-qualified call through
           the async alias; async anonymous function is a
           literal. The '::' decides. The removed
           async.sleep(...) form parses as a name so the
           loader can name the new form. */
        if (peek_at(parser, 1)->kind == FREYA_TOK_COLONCOLON) {
            FreyaVec empty;
            advance(parser);
            freya_vec_init(&empty, sizeof(FreyaType *));
            return freya_parser_parse_enum_variant_tail(parser, "async", NULL,
                                           empty, token->span);
        }
        if (peek_at(parser, 1)->kind == FREYA_TOK_DOT) {
            advance(parser);
            expr = freya_parser_new_expr(parser, FREYA_EXPR_NAME,
                                         token->span);
            expr->text = "async";
            return expr;
        }
        advance(parser);
        return parse_anonymous_function(parser, token->span, 0, 1);
    case FREYA_TOK_MATCH:
        advance(parser);
        return freya_parser_parse_match_expr(parser, token->span);
    case FREYA_TOK_INT:
        advance(parser);
        expr = freya_parser_new_expr(parser, FREYA_EXPR_INT, token->span);
        expr->int_value = token->int_value;
        expr->uint_value = token->uint_value;
        expr->literal_kind = token->literal_kind;
        return expr;
    case FREYA_TOK_FLOAT:
        advance(parser);
        expr = freya_parser_new_expr(parser, FREYA_EXPR_FLOAT, token->span);
        expr->float_value = token->float_value;
        expr->literal_kind = token->literal_kind;
        return expr;
    case FREYA_TOK_TRUE:
    case FREYA_TOK_FALSE:
        advance(parser);
        expr = freya_parser_new_expr(parser, FREYA_EXPR_BOOL, token->span);
        expr->bool_value = token->kind == FREYA_TOK_TRUE;
        return expr;
    case FREYA_TOK_CHAR:
        advance(parser);
        expr = freya_parser_new_expr(parser, FREYA_EXPR_INT, token->span);
        expr->int_value = token->int_value;
        expr->literal_kind = FREYA_TYPE_CHAR;
        return expr;
    case FREYA_TOK_STRING:
        advance(parser);
        expr = freya_parser_new_expr(parser, FREYA_EXPR_STRING, token->span);
        expr->text = token->text;
        expr->text_length = token->text_length;
        return expr;
    case FREYA_TOK_INTERP_START: {
        expr = freya_parser_new_expr(parser, FREYA_EXPR_INTERPOLATE, token->span);
        for (;;) {
            const FreyaToken *chunk = advance(parser);
            FreyaInterpPart part;
            FreyaExpr *inner;
            part.text = chunk->text;
            part.length = chunk->text_length;
            part.format_width = -1;
            part.format_precision = -1;
            FREYA_VEC_PUSH(parser->arena, &expr->interp_parts,
                           FreyaInterpPart, part);
            if (chunk->kind == FREYA_TOK_INTERP_END) {
                break;
            }
            skip_newlines(parser);
            parser->depth++;
            inner = freya_parser_parse_expr(parser);
            parser->depth--;
            if (check(parser, FREYA_TOK_COLON)) {
                /* Format spec {expr:width}, {expr:width.precision},
                   or {expr:.precision}; stored on the chunk before
                   this expression. A colon inside a nested ternary
                   or match was consumed by freya_parser_parse_expr itself. */
                FreyaInterpPart *spec = (FreyaInterpPart *)freya_vec_get(
                    &expr->interp_parts, expr->interp_parts.count - 1);
                advance(parser); /* : */
                if (check(parser, FREYA_TOK_FLOAT) &&
                    peek(parser)->literal_kind == FREYA_TYPE_FLOAT) {
                    /* 8.2 lexes as one float token; split its text
                       into width and precision. */
                    const char *text = advance(parser)->text;
                    const char *dot = strchr(text, '.');
                    spec->format_width = parse_format_number(text);
                    spec->format_precision =
                        dot == NULL ? -1
                                    : parse_format_number(dot + 1);
                } else if (check(parser, FREYA_TOK_INT) &&
                           peek(parser)->literal_kind ==
                               FREYA_TYPE_INT) {
                    spec->format_width =
                        clamp_format_value(advance(parser)->int_value);
                }
                if (spec->format_precision < 0 &&
                    match(parser, FREYA_TOK_DOT)) {
                    if (check(parser, FREYA_TOK_INT) &&
                        peek(parser)->literal_kind ==
                            FREYA_TYPE_INT) {
                        spec->format_precision = clamp_format_value(
                            advance(parser)->int_value);
                    } else {
                        freya_parser_error_at(parser, peek(parser)->span,
                            FREYA_DIAG_PARSE_FORMAT_SPEC,
                                 "format precision must be an integer");
                    }
                }
                if (spec->format_width < 0 &&
                    spec->format_precision < 0) {
                    freya_parser_error_at(parser, peek(parser)->span,
                        FREYA_DIAG_PARSE_FORMAT_SPEC,
                             "format spec must be :width, "
                             ":width.precision, or :.precision");
                }
            }
            FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                           inner);
            skip_newlines(parser);
            if (!check(parser, FREYA_TOK_INTERP_MID) &&
                !check(parser, FREYA_TOK_INTERP_END)) {
                freya_parser_expect(parser, FREYA_TOK_INTERP_END,
                       "'}' to close the string interpolation");
                break;
            }
        }
        return expr;
    }
    case FREYA_TOK_LPAREN: {
        FreyaSpan span;
        if (parser->concise) {
            FreyaExpr *section =
                freya_parser_concise_section(parser);
            if (section != NULL) {
                return section;
            }
        }
        span = advance(parser)->span;
        skip_newlines(parser);
        parser->depth++;
        expr = freya_parser_parse_expr(parser);
        parser->depth--;
        skip_newlines(parser);
        if (match(parser, FREYA_TOK_COMMA)) {
            /* Tuple literal (a, b); a one-element tuple is (a,). */
            FreyaExpr *tuple = freya_parser_new_expr(parser, FREYA_EXPR_TUPLE, span);
            FREYA_VEC_PUSH(parser->arena, &tuple->args, FreyaExpr *, expr);
            skip_newlines(parser);
            while (!check(parser, FREYA_TOK_RPAREN)) {
                FreyaExpr *elem;
                parser->depth++;
                elem = freya_parser_parse_expr(parser);
                parser->depth--;
                FREYA_VEC_PUSH(parser->arena, &tuple->args, FreyaExpr *,
                               elem);
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_COMMA)) break;
                skip_newlines(parser);
            }
            expr = tuple;
        }
        skip_newlines(parser);
        freya_parser_expect(parser, FREYA_TOK_RPAREN, "')'");
        return expr;
    }
    case FREYA_TOK_LBRACKET: {
        FreyaSpan span = advance(parser)->span;
        expr = freya_parser_new_expr(parser, FREYA_EXPR_ARRAY_LITERAL, span);
        skip_newlines(parser);
        if (!check(parser, FREYA_TOK_RBRACKET)) {
            for (;;) {
                FreyaExpr *element;
                if (parser->concise && expr->args.count == 0) {
                    /* Speculative: parse the element with |
                       reserved as the comprehension separator;
                       roll back when no generator follows, so
                       [a | b] stays a bitwise-or element. */
                    size_t saved_pos = parser->pos;
                    FreyaDiagMark saved_diags = freya_diag_mark(parser->diags);
                    int saved_failed = parser->failed;
                    int saved_suppress = parser->suppress;
                    size_t saved_errors = parser->error_count;
                    int saved_no_pipe = parser->no_pipe;
                    parser->no_pipe = 1;
                    parser->depth++;
                    element = freya_parser_parse_expr(parser);
                    parser->depth--;
                    parser->no_pipe = saved_no_pipe;
                    if (check(parser, FREYA_TOK_PIPE) &&
                        peek_at(parser, 1)->kind ==
                            FREYA_TOK_IDENT &&
                        peek_at(parser, 2)->kind ==
                            FREYA_TOK_LEFT_ARROW &&
                        parser->error_count == saved_errors) {
                        return freya_parser_concise_comprehension(
                            parser, span, element);
                    }
                    parser->pos = saved_pos;
                    freya_diag_rollback(parser->arena, parser->diags,
                                        saved_diags);
                    parser->failed = saved_failed;
                    parser->suppress = saved_suppress;
                    parser->error_count = saved_errors;
                }
                parser->depth++;
                element = freya_parser_parse_expr(parser);
                parser->depth--;
                FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                               element);
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_COMMA)) {
                    break;
                }
                skip_newlines(parser);
                if (check(parser, FREYA_TOK_RBRACKET)) {
                    break;
                }
            }
        }
        skip_newlines(parser);
        freya_parser_expect(parser, FREYA_TOK_RBRACKET, "']'");
        return expr;
    }
    case FREYA_TOK_IDENT: {
        if (freya_parser_at_macro_invocation(parser)) {
            return freya_parser_parse_macro_call_expr(parser);
        }
        advance(parser);
        if (parser->concise &&
            !check(parser, FREYA_TOK_COLONCOLON)) {
            FreyaExpr *prelude =
                freya_parser_concise_prelude(parser, token);
            if (prelude != NULL) {
                return prelude;
            }
        }
        if (strcmp(token->text, "Some") == 0 ||
            strcmp(token->text, "None") == 0 ||
            strcmp(token->text, "Ok") == 0 ||
            strcmp(token->text, "Err") == 0) {
            expr = freya_parser_new_expr(parser, FREYA_EXPR_ENUM_VARIANT, token->span);
            expr->text = token->text;
            expr->resolved_name =
                (strcmp(token->text, "Ok") == 0 ||
                 strcmp(token->text, "Err") == 0)
                    ? "Result"
                    : "Option";
            if (check(parser, FREYA_TOK_LT)) {
                FreyaVec type_args;
                if (freya_parser_try_parse_type_args(parser, &type_args)) {
                    expr->type_args = type_args;
                }
            }
            if (check(parser, FREYA_TOK_LPAREN)) {
                freya_parser_parse_call_args(parser, expr);
            }
            return expr;
        }
        if (check(parser, FREYA_TOK_COLONCOLON)) {
            FreyaVec empty;
            freya_vec_init(&empty, sizeof(FreyaType *));
            return freya_parser_parse_enum_variant_tail(parser, token->text, NULL,
                                           empty, token->span);
        }
        if (check(parser, FREYA_TOK_DOT) &&
            peek_at(parser, 1)->kind == FREYA_TOK_IDENT &&
            peek_at(parser, 2)->kind == FREYA_TOK_COLONCOLON) {
            const FreyaToken *enum_name;
            FreyaVec empty;
            advance(parser); /* . */
            enum_name = advance(parser);
            freya_parser_error_module_dot(parser, token->span,
                                          token->text,
                                          enum_name->text);
            freya_vec_init(&empty, sizeof(FreyaType *));
            return freya_parser_parse_enum_variant_tail(parser, enum_name->text,
                                           token->text, empty,
                                           token->span);
        }
        if (check(parser, FREYA_TOK_LBRACE) &&
            !parser->no_struct_literal) {
            expr = freya_parser_new_expr(parser, FREYA_EXPR_STRUCT_LITERAL, token->span);
            expr->text = token->text;
            return freya_parser_parse_struct_literal_body(parser, expr);
        }
        expr = freya_parser_new_expr(parser, FREYA_EXPR_NAME, token->span);
        expr->text = token->text;
        return expr;
    }
    default:
        if (freya_parser_report_error(parser)) {
            freya_diag_add_ex(parser->arena, parser->diags,
                              token->span,
                                  FREYA_DIAG_PARSE_EXPECTED,
                                  "expected an expression",
                              NULL,
                              "expected an expression, found %s",
                              freya_token_kind_name(token->kind));
        }
        if (!check(parser, FREYA_TOK_EOF) &&
            !check(parser, FREYA_TOK_NEWLINE)) {
            advance(parser);
        }
        return freya_parser_new_expr(parser, FREYA_EXPR_INT, token->span);
    }
}

