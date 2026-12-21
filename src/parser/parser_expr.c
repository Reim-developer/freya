#include "parser/internal.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Expressions and patterns: precedence climbing, postfix,
   match arms, literals, and lambda parsing. */
/* Parses { k: v, ... } for Map or { x, ... } for Set into a
   collection literal whose text/type_args are already set. */
static FreyaExpr *parse_collection_literal_body(Parser *parser,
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
static FreyaExpr *parse_struct_literal_body(Parser *parser,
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
static void parse_call_args(Parser *parser, FreyaExpr *expr) {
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

/* Parses ::B, ::B::C, and their call, generic, and struct
   literal tails after a leading name. One qualifier segment is
   deliberately ambiguous in the syntax: Enum::Variant,
   Type::new(...), alias::function(...), alias::CONST, and
   alias::Struct { ... } share this shape, and the loader
   resolves which declaration the qualifier names. Two segments
   are alias::Enum::Variant or alias::Type::new(...). */
static FreyaExpr *parse_enum_variant_tail(Parser *parser,
                                          const char *enum_name,
                                          const char *module_alias,
                                          FreyaVec type_args,
                                          FreyaSpan span) {
    const FreyaToken *variant;
    FreyaExpr *expr = freya_parser_new_expr(parser, FREYA_EXPR_ENUM_VARIANT, span);
    freya_parser_expect(parser, FREYA_TOK_COLONCOLON, "'::' before the variant name");
    variant = freya_parser_expect(parser, FREYA_TOK_IDENT, "a variant name");
    expr->text = variant->text;
    expr->resolved_name = enum_name;
    expr->module_alias = module_alias;
    expr->type_args = type_args;
    if (module_alias == NULL && check(parser, FREYA_TOK_COLONCOLON) &&
        peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
        const FreyaToken *member;
        advance(parser); /* :: */
        member = advance(parser);
        expr->module_alias = enum_name;
        expr->resolved_name = variant->text;
        expr->text = member->text;
    }
    if (check(parser, FREYA_TOK_LT) && expr->type_args.count == 0) {
        FreyaVec args;
        if (freya_parser_try_parse_type_args(parser, &args)) {
            expr->type_args = args;
        }
    }
    if (check(parser, FREYA_TOK_LBRACE) &&
        !parser->no_struct_literal &&
        expr->module_alias == NULL) {
        expr->kind = FREYA_EXPR_STRUCT_LITERAL;
        expr->module_alias = expr->resolved_name;
        expr->resolved_name = NULL;
        return parse_struct_literal_body(parser, expr);
    }
    if (check(parser, FREYA_TOK_LPAREN)) {
        expr->qualified_call = 1;
        parse_call_args(parser, expr);
    }
    return expr;
}

FreyaPattern *freya_parser_new_pattern(Parser *parser,
                                      FreyaPatternKind kind,
                                 FreyaSpan span) {
    FreyaPattern *pattern =
        (FreyaPattern *)freya_arena_alloc(parser->arena, sizeof *pattern);
    memset(pattern, 0, sizeof *pattern);
    pattern->kind = kind;
    pattern->span = span;
    pattern->variant_index = (size_t)-1;
    freya_vec_init(&pattern->fields, sizeof(FreyaPatternField));
    freya_vec_init(&pattern->elems, sizeof(FreyaPattern *));
    return pattern;
}


/* Like parse_pattern_int, also reporting the literal suffix kind
   and u64 magnitude. Range bounds use it so 1i32..5i32 is i32. */
static int parse_pattern_int_kind(Parser *parser, int64_t *out,
                                  uint64_t *uint_out,
                                  FreyaTypeKind *kind_out) {
    int negative = 0;
    const FreyaToken *token;
    if (check(parser, FREYA_TOK_MINUS) &&
        peek_at(parser, 1)->kind == FREYA_TOK_INT) {
        advance(parser);
        negative = 1;
    }
    if (!check(parser, FREYA_TOK_INT)) {
        return 0;
    }
    token = advance(parser);
    *kind_out = token->literal_kind;
    *uint_out = token->uint_value;
    *out = token->int_value;
    if (negative && *out != INT64_MIN) {
        *out = -*out;
    }
    return 1;
}

static FreyaPattern *parse_struct_pattern_fields(Parser *parser,
                                                 FreyaPattern *pattern) {
    freya_parser_expect(parser, FREYA_TOK_LBRACE, "'{' after the struct pattern name");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_RBRACE) &&
           !check(parser, FREYA_TOK_EOF)) {
        if (match(parser, FREYA_TOK_DOTDOT)) {
            pattern->has_rest = 1;
            skip_newlines(parser);
            break;
        }
        {
            FreyaPatternField field;
            const FreyaToken *field_name =
                freya_parser_expect(parser, FREYA_TOK_IDENT, "a field name");
            memset(&field, 0, sizeof field);
            field.name = field_name->text;
            field.span = field_name->span;
            if (match(parser, FREYA_TOK_COLON)) {
                skip_newlines(parser);
                field.pattern = freya_parser_parse_pattern(parser);
            } else {
                /* Shorthand binds the field value. */
                field.pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_BINDING,
                                            field_name->span);
                field.pattern->name = field_name->text;
            }
            FREYA_VEC_PUSH(parser->arena, &pattern->fields,
                           FreyaPatternField, field);
        }
        skip_newlines(parser);
        if (!match(parser, FREYA_TOK_COMMA)) {
            break;
        }
        skip_newlines(parser);
    }
    skip_newlines(parser);
    freya_parser_expect(parser, FREYA_TOK_RBRACE, "'}' to close the struct pattern");
    return pattern;
}

FreyaPattern *freya_parser_parse_pattern(Parser *parser) {
    const FreyaToken *token = peek(parser);
    FreyaPattern *pattern;
    if (freya_parser_at_macro_invocation(parser)) {
        /* Macro invocation in pattern position: name!(...)
           expands to a pattern before checking. */
        const FreyaToken *first = advance(parser);
        pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_MACRO,
                              first->span);
        if (match(parser, FREYA_TOK_COLONCOLON) ||
            check(parser, FREYA_TOK_DOT)) {
            int dotted = match(parser, FREYA_TOK_DOT);
            pattern->module_alias = first->text;
            pattern->name =
                freya_parser_expect(parser, FREYA_TOK_IDENT,
                       "a macro name after '::'")
                    ->text;
            if (dotted) {
                freya_parser_error_module_dot(parser, first->span,
                                              pattern->module_alias,
                                              pattern->name);
            }
        } else {
            pattern->name = first->text;
        }
        freya_parser_expect(parser, FREYA_TOK_BANG, "'!' in a macro invocation");
        pattern->macro_tokens = freya_parser_collect_delimited(
            parser, &pattern->macro_token_count, first->span);
        return pattern;
    }
    if (parser->depth > FREYA_MAX_EXPR_DEPTH) {
        freya_parser_error_at(parser, token->span, "pattern is nested too deeply");
        advance(parser);
        return freya_parser_new_pattern(parser, FREYA_PATTERN_WILDCARD, token->span);
    }
    parser->depth++;
    switch (token->kind) {
    case FREYA_TOK_INT: {
        int64_t value;
        uint64_t uint_value;
        FreyaTypeKind kind;
        parse_pattern_int_kind(parser, &value, &uint_value, &kind);
        if (check(parser, FREYA_TOK_DOTDOT) ||
            check(parser, FREYA_TOK_DOTDOTEQ)) {
            uint64_t hi_uint;
            FreyaTypeKind hi_kind = kind;
            pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_RANGE,
                                  token->span);
            pattern->literal_kind = kind;
            pattern->has_lo = 1;
            pattern->lo = value;
            pattern->inclusive =
                advance(parser)->kind == FREYA_TOK_DOTDOTEQ;
            pattern->has_hi = parse_pattern_int_kind(
                parser, &pattern->hi, &hi_uint, &hi_kind);
            if (pattern->has_hi && hi_kind != kind) {
                freya_parser_error_at(parser, token->span,
                         "range pattern bounds must have the same "
                         "integer type");
            }
            if (!pattern->has_hi && pattern->inclusive) {
                freya_parser_error_at(parser, peek(parser)->span,
                         "inclusive range pattern needs an upper bound");
            }
            break;
        }
        pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_LITERAL, token->span);
        pattern->literal_kind = kind;
        pattern->int_value = value;
        pattern->uint_value = uint_value;
        break;
    }
    case FREYA_TOK_FLOAT:
        advance(parser);
        pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_LITERAL, token->span);
        pattern->literal_kind = token->literal_kind;
        pattern->float_value = token->float_value;
        break;
    case FREYA_TOK_TRUE:
    case FREYA_TOK_FALSE:
        advance(parser);
        pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_LITERAL, token->span);
        pattern->literal_kind = FREYA_TYPE_BOOL;
        pattern->bool_value = token->kind == FREYA_TOK_TRUE;
        break;
    case FREYA_TOK_CHAR:
        advance(parser);
        pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_LITERAL, token->span);
        pattern->literal_kind = FREYA_TYPE_CHAR;
        pattern->int_value = token->int_value;
        break;
    case FREYA_TOK_STRING:
        advance(parser);
        pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_LITERAL, token->span);
        pattern->literal_kind = FREYA_TYPE_STRING;
        pattern->text = token->text;
        pattern->text_length = token->text_length;
        break;
    case FREYA_TOK_MINUS: {
        const FreyaToken *next = peek_at(parser, 1);
        if (next->kind == FREYA_TOK_INT) {
            int64_t value = 0;
            uint64_t uint_value = 0;
            FreyaTypeKind kind = FREYA_TYPE_INT;
            parse_pattern_int_kind(parser, &value, &uint_value, &kind);
            if (check(parser, FREYA_TOK_DOTDOT) ||
                check(parser, FREYA_TOK_DOTDOTEQ)) {
                uint64_t hi_uint;
                FreyaTypeKind hi_kind = kind;
                pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_RANGE,
                                      token->span);
                pattern->literal_kind = kind;
                pattern->has_lo = 1;
                pattern->lo = value;
                pattern->inclusive =
                    advance(parser)->kind == FREYA_TOK_DOTDOTEQ;
                pattern->has_hi = parse_pattern_int_kind(
                    parser, &pattern->hi, &hi_uint, &hi_kind);
                if (pattern->has_hi && hi_kind != kind) {
                    freya_parser_error_at(parser, token->span,
                             "range pattern bounds must have the same "
                             "integer type");
                }
                if (!pattern->has_hi && pattern->inclusive) {
                    freya_parser_error_at(parser, peek(parser)->span,
                             "inclusive range pattern needs an upper "
                             "bound");
                }
                break;
            }
            pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_LITERAL,
                                  token->span);
            pattern->literal_kind = kind;
            pattern->int_value = value;
            pattern->uint_value = uint_value;
            break;
        }
        if (next->kind == FREYA_TOK_FLOAT) {
            advance(parser);
            advance(parser);
            pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_LITERAL,
                                  token->span);
            pattern->literal_kind = next->literal_kind;
            pattern->float_value = -next->float_value;
            break;
        }
        freya_parser_error_at(parser, token->span,
                 "expected a match pattern after '-'");
        advance(parser);
        pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_WILDCARD,
                              token->span);
        break;
    }
    case FREYA_TOK_DOTDOT:
    case FREYA_TOK_DOTDOTEQ:
        pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_RANGE, token->span);
        pattern->inclusive = advance(parser)->kind == FREYA_TOK_DOTDOTEQ;
        {
            uint64_t hi_uint;
            pattern->has_hi = parse_pattern_int_kind(
                parser, &pattern->hi, &hi_uint, &pattern->literal_kind);
        }
        if (!pattern->has_hi) {
            freya_parser_error_at(parser, peek(parser)->span,
                     "range pattern needs an upper bound");
        }
        break;
    case FREYA_TOK_LPAREN: {
        FreyaPattern *first;
        advance(parser);
        skip_newlines(parser);
        first = freya_parser_parse_pattern(parser);
        skip_newlines(parser);
        if (match(parser, FREYA_TOK_COMMA)) {
            pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_TUPLE,
                                  token->span);
            FREYA_VEC_PUSH(parser->arena, &pattern->elems,
                           FreyaPattern *, first);
            skip_newlines(parser);
            while (!check(parser, FREYA_TOK_RPAREN) &&
                   !check(parser, FREYA_TOK_EOF)) {
                FreyaPattern *elem = freya_parser_parse_pattern(parser);
                FREYA_VEC_PUSH(parser->arena, &pattern->elems,
                               FreyaPattern *, elem);
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_COMMA)) {
                    break;
                }
                skip_newlines(parser);
            }
            skip_newlines(parser);
            freya_parser_expect(parser, FREYA_TOK_RPAREN,
                   "')' to close the tuple pattern");
            break;
        }
        freya_parser_expect(parser, FREYA_TOK_RPAREN, "')' after the pattern");
        pattern = first;
        break;
    }
    case FREYA_TOK_IDENT: {
        const FreyaToken *name = advance(parser);
        if (name->text != NULL && strcmp(name->text, "_") == 0) {
            pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_WILDCARD,
                                  name->span);
            break;
        }
        if (match(parser, FREYA_TOK_AT)) {
            pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_AT, name->span);
            pattern->name = name->text;
            skip_newlines(parser);
            pattern->sub = freya_parser_parse_pattern(parser);
            break;
        }
        if (check(parser, FREYA_TOK_COLONCOLON)) {
            const FreyaToken *variant;
            advance(parser);
            variant = freya_parser_expect(parser, FREYA_TOK_IDENT, "a variant name");
            if (check(parser, FREYA_TOK_COLONCOLON) &&
                peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
                const FreyaToken *member;
                advance(parser); /* :: */
                member = advance(parser);
                pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_VARIANT,
                                      name->span);
                pattern->module_alias = name->text;
                pattern->qualifier = variant->text;
                pattern->name = member->text;
            } else if (check(parser, FREYA_TOK_LBRACE)) {
                pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_STRUCT,
                                      name->span);
                pattern->module_alias = name->text;
                pattern->qualifier = variant->text;
                pattern->name = variant->text;
                parse_struct_pattern_fields(parser, pattern);
                break;
            } else {
                pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_VARIANT,
                                      name->span);
                pattern->qualifier = name->text;
                pattern->name = variant->text;
            }
            if (match(parser, FREYA_TOK_LPAREN)) {
                skip_newlines(parser);
                pattern->sub = freya_parser_parse_pattern(parser);
                skip_newlines(parser);
                freya_parser_expect(parser, FREYA_TOK_RPAREN,
                       "')' after the payload pattern");
            }
            break;
        }
        if (check(parser, FREYA_TOK_DOT) &&
            peek_at(parser, 1)->kind == FREYA_TOK_IDENT &&
            peek_at(parser, 2)->kind == FREYA_TOK_COLONCOLON) {
            const FreyaToken *enum_name;
            const FreyaToken *variant;
            advance(parser); /* . */
            enum_name = advance(parser);
            freya_parser_error_module_dot(parser, name->span,
                                          name->text,
                                          enum_name->text);
            advance(parser); /* :: */
            variant = freya_parser_expect(parser, FREYA_TOK_IDENT, "a variant name");
            pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_VARIANT,
                                  name->span);
            pattern->module_alias = name->text;
            pattern->qualifier = enum_name->text;
            pattern->name = variant->text;
            if (match(parser, FREYA_TOK_LPAREN)) {
                skip_newlines(parser);
                pattern->sub = freya_parser_parse_pattern(parser);
                skip_newlines(parser);
                freya_parser_expect(parser, FREYA_TOK_RPAREN,
                       "')' after the payload pattern");
            }
            break;
        }
        if (check(parser, FREYA_TOK_DOT) &&
            peek_at(parser, 1)->kind == FREYA_TOK_IDENT &&
            peek_at(parser, 2)->kind == FREYA_TOK_LBRACE) {
            const FreyaToken *struct_name;
            advance(parser); /* . */
            struct_name = advance(parser);
            freya_parser_error_module_dot(parser, name->span,
                                          name->text,
                                          struct_name->text);
            pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_STRUCT,
                                  name->span);
            pattern->module_alias = name->text;
            pattern->qualifier = struct_name->text;
            pattern->name = struct_name->text;
            parse_struct_pattern_fields(parser, pattern);
            break;
        }
        if (check(parser, FREYA_TOK_LBRACE)) {
            pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_STRUCT,
                                  name->span);
            pattern->qualifier = name->text;
            pattern->name = name->text;
            parse_struct_pattern_fields(parser, pattern);
            break;
        }
        if (check(parser, FREYA_TOK_LPAREN) &&
            !(parser->concise &&
              peek(parser)->span.offset !=
                  name->span.offset + name->span.length) &&
            match(parser, FREYA_TOK_LPAREN)) {
            /* In concise equations d (Some x) is two
               parameters; only an adjacent Some(x) carries a
               payload pattern. */
            pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_VARIANT,
                                  name->span);
            pattern->name = name->text;
            skip_newlines(parser);
            pattern->sub = freya_parser_parse_pattern(parser);
            skip_newlines(parser);
            freya_parser_expect(parser, FREYA_TOK_RPAREN,
                   "')' after the payload pattern");
            break;
        }
        pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_NAME, name->span);
        pattern->name = name->text;
        break;
    }
    default:
        freya_parser_error_at(parser, token->span, "expected a match pattern");
        advance(parser);
        pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_WILDCARD,
                              token->span);
        break;
    }
    parser->depth--;
    return pattern;
}

FreyaMatchArm freya_parser_parse_match_arm(Parser *parser, int is_expr) {
    FreyaMatchArm arm;
    memset(&arm, 0, sizeof arm);
    freya_vec_init(&arm.body, sizeof(FreyaStmt *));
    skip_newlines(parser);
    arm.pattern = freya_parser_parse_pattern(parser);
    arm.span = arm.pattern->span;
    if (match(parser, FREYA_TOK_IF)) {
        skip_newlines(parser);
        arm.guard = freya_parser_parse_expr(parser);
    }
    if (is_expr) {
        freya_parser_expect(parser, FREYA_TOK_FAT_ARROW, "'=>' after the match pattern");
        skip_newlines(parser);
        arm.value = freya_parser_parse_expr(parser);
    } else {
        freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the match pattern");
        freya_parser_parse_block(parser, &arm.body);
        freya_parser_expect(parser, FREYA_TOK_END, "'end' to close the match arm");
    }
    return arm;
}

static FreyaExpr *parse_match_expr(Parser *parser, FreyaSpan span) {
    FreyaExpr *expr = freya_parser_new_expr(parser, FREYA_EXPR_MATCH, span);
    parser->no_struct_literal++;
    expr->left = freya_parser_parse_binary(parser, 1);
    parser->no_struct_literal--;
    freya_parser_expect(parser, FREYA_TOK_LBRACE, "'{' after the match value");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_RBRACE) &&
           !check(parser, FREYA_TOK_EOF)) {
        FreyaMatchArm arm = freya_parser_parse_match_arm(parser, 1);
        FREYA_VEC_PUSH(parser->arena, &expr->arms, FreyaMatchArm, arm);
        skip_newlines(parser);
        if (!match(parser, FREYA_TOK_COMMA)) {
            break;
        }
        skip_newlines(parser);
    }
    skip_newlines(parser);
    freya_parser_expect(parser, FREYA_TOK_RBRACE, "'}' to close the match expression");
    return expr;
}

static FreyaExpr *parse_lambda(Parser *parser, FreyaSpan span,
                               int is_generator, int is_async) {
    FreyaExpr *expr = freya_parser_new_expr(parser, FREYA_EXPR_LAMBDA, span);
    FreyaFunction *function =
        (FreyaFunction *)freya_arena_alloc(parser->arena, sizeof *function);
    memset(function, 0, sizeof *function);
    function->name = "<lambda>";
    function->span = span;
    function->is_lambda = 1;
    function->is_generator = is_generator;
    function->is_async = is_async;
    function->has_body = 1;
    freya_vec_init(&function->type_params, sizeof(FreyaTypeParam));
    freya_vec_init(&function->params, sizeof(FreyaParam));
    freya_vec_init(&function->captures, sizeof(FreyaCapture));
    freya_vec_init(&function->body, sizeof(FreyaStmt *));
    expr->lambda = function;
    freya_parser_expect(parser, FREYA_TOK_LPAREN, "'(' after fn");
    skip_newlines(parser);
    if (!check(parser, FREYA_TOK_RPAREN)) {
        for (;;) {
            FreyaParam param;
            const FreyaToken *param_name;
            memset(&param, 0, sizeof param);
            param.is_var = match(parser, FREYA_TOK_VAR);
            param_name = freya_parser_expect(parser, FREYA_TOK_IDENT, "a parameter name");
            param.name = param_name->text;
            param.span = param_name->span;
            if (parser->concise &&
                (check(parser, FREYA_TOK_COMMA) ||
                 check(parser, FREYA_TOK_RPAREN))) {
                param.type = NULL; /* inferred from expected type */
                param.is_inferred = 1;
            } else {
                freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the parameter name");
                param.type = freya_parser_parse_type(parser);
            }
            if (check(parser, FREYA_TOK_ELLIPSIS) ||
                check(parser, FREYA_TOK_ASSIGN)) {
                freya_parser_error_at(parser, peek(parser)->span,
                         "lambda parameters cannot have default values "
                         "or be variadic; function values take every "
                         "argument explicitly");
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
    if (parser->concise && !check(parser, FREYA_TOK_ARROW)) {
        function->return_inferred = 1;
        function->return_type =
            freya_parser_new_type(parser, FREYA_TYPE_ERROR, span);
    } else {
        freya_parser_expect(parser, FREYA_TOK_ARROW, "'->' before the return type");
        function->return_type = freya_parser_parse_type(parser);
    }
    if (match(parser, FREYA_TOK_FAT_ARROW)) {
        FreyaStmt *stmt = freya_parser_new_stmt(parser, FREYA_STMT_RETURN, span);
        if (is_generator) {
            freya_parser_error_at(parser, span,
                     "a generator lambda must use a block body "
                     "('generator fn(...) -> Iterator<T>:' ... 'end') "
                     "with yield statements");
        }
        if (is_async) {
            freya_parser_error_at(parser, span,
                     "an async lambda must use a block body "
                     "('async fn(...) -> Future<T>:' ... 'end') "
                     "with await expressions");
        }
        skip_newlines(parser);
        parser->depth++;
        stmt->expr = freya_parser_parse_expr(parser);
        parser->depth--;
        FREYA_VEC_PUSH(parser->arena, &function->body, FreyaStmt *, stmt);
    } else {
        freya_parser_expect(parser, FREYA_TOK_COLON, "':' or '=>' after the return type");
        freya_parser_parse_block(parser, &function->body);
        freya_parser_expect(parser, FREYA_TOK_END, "'end' to close the lambda");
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

static FreyaExpr *parse_primary(Parser *parser) {
    const FreyaToken *token = peek(parser);
    FreyaExpr *expr;
    if (parser->depth > FREYA_MAX_EXPR_DEPTH) {
        freya_parser_error_at(parser, token->span, "expression is nested too deeply");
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
    if (parser->concise && token->kind == FREYA_TOK_IDENT &&
        strcmp(token->text, "do") == 0 &&
        parser->pos + 1 < parser->count &&
        parser->tokens[parser->pos + 1].kind == FREYA_TOK_NEWLINE) {
        advance(parser);
        return freya_parser_concise_do(parser, token->span);
    }
    if (parser->concise && token->kind == FREYA_TOK_LET) {
        advance(parser);
        return freya_parser_concise_let(parser, token->span);
    }
    switch (token->kind) {
    case FREYA_TOK_FN:
        advance(parser);
        return parse_lambda(parser, token->span, 0, 0);
    case FREYA_TOK_GENERATOR:
        advance(parser);
        freya_parser_expect(parser, FREYA_TOK_FN,
               "'fn' after 'generator' in a generator lambda");
        return parse_lambda(parser, token->span, 1, 0);
    case FREYA_TOK_ASYNC:
        /* async::sleep(...) is a module-qualified call through
           the async alias; async fn(...) is a lambda. The '::'
           decides. The removed async.sleep(...) form parses as
           a name so the loader can name the new form. */
        if (peek_at(parser, 1)->kind == FREYA_TOK_COLONCOLON) {
            FreyaVec empty;
            advance(parser);
            freya_vec_init(&empty, sizeof(FreyaType *));
            return parse_enum_variant_tail(parser, "async", NULL,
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
        freya_parser_expect(parser, FREYA_TOK_FN,
               "'fn' after 'async' in an async lambda");
        return parse_lambda(parser, token->span, 0, 1);
    case FREYA_TOK_MATCH:
        advance(parser);
        return parse_match_expr(parser, token->span);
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
                                 "format precision must be an integer");
                    }
                }
                if (spec->format_width < 0 &&
                    spec->format_precision < 0) {
                    freya_parser_error_at(parser, peek(parser)->span,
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
                    size_t saved_diags = parser->diags->items.count;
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
                    parser->diags->items.count = saved_diags;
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
                parse_call_args(parser, expr);
            }
            return expr;
        }
        if (check(parser, FREYA_TOK_COLONCOLON)) {
            FreyaVec empty;
            freya_vec_init(&empty, sizeof(FreyaType *));
            return parse_enum_variant_tail(parser, token->text, NULL,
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
            return parse_enum_variant_tail(parser, enum_name->text,
                                           token->text, empty,
                                           token->span);
        }
        if (check(parser, FREYA_TOK_LBRACE) &&
            !parser->no_struct_literal) {
            expr = freya_parser_new_expr(parser, FREYA_EXPR_STRUCT_LITERAL, token->span);
            expr->text = token->text;
            return parse_struct_literal_body(parser, expr);
        }
        expr = freya_parser_new_expr(parser, FREYA_EXPR_NAME, token->span);
        expr->text = token->text;
        return expr;
    }
    default:
        if (freya_parser_report_error(parser)) {
            freya_diag_add_ex(parser->arena, parser->diags,
                              token->span, "expected an expression",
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

/* In concise files a spaced '(' or '[' starts a juxtaposition
   argument, so postfix call/index must be adjacent: f(x) and
   xs[0] are call/index, f (x) and xs [0] are application. */
static int concise_postfix_adjacent(const Parser *parser) {
    const FreyaToken *previous;
    if (!parser->concise || parser->pos == 0) {
        return 1;
    }
    previous = &parser->tokens[parser->pos - 1];
    return peek(parser)->span.offset ==
           previous->span.offset + previous->span.length;
}

FreyaExpr *freya_parser_parse_postfix(Parser *parser) {
    FreyaExpr *expr = parse_primary(parser);
    for (;;) {
        /* Once the depth limit has fired, do not let postfix calls
           or indexing recurse further during error recovery: each
           remaining '(' would otherwise nest another
           parse_call_args chain and overflow the stack on hostile
           input such as thousands of open parentheses. */
        if (parser->depth > FREYA_MAX_EXPR_DEPTH) {
            return expr;
        }
        if (check(parser, FREYA_TOK_LT) &&
            (expr->kind == FREYA_EXPR_NAME ||
             (expr->kind == FREYA_EXPR_FIELD &&
              expr->left->kind == FREYA_EXPR_NAME))) {
            FreyaVec type_args;
            if (freya_parser_try_parse_type_args(parser, &type_args)) {
                const char *callee = expr->text;
                const char *alias = expr->kind == FREYA_EXPR_FIELD
                                        ? expr->left->text
                                        : NULL;
                FreyaSpan span = expr->span;
                if (check(parser, FREYA_TOK_COLONCOLON)) {
                    expr = parse_enum_variant_tail(parser, callee, alias,
                                                   type_args, span);
                } else if (check(parser, FREYA_TOK_LBRACE)) {
                    int is_collection =
                        alias == NULL &&
                        (strcmp(callee, "Map") == 0 ||
                         strcmp(callee, "Set") == 0);
                    FreyaExpr *literal = freya_parser_new_expr(
                        parser,
                        is_collection
                            ? FREYA_EXPR_COLLECTION_LITERAL
                            : FREYA_EXPR_STRUCT_LITERAL,
                        span);
                    literal->text = callee;
                    literal->module_alias = alias;
                    literal->type_args = type_args;
                    expr = is_collection
                               ? parse_collection_literal_body(parser,
                                                               literal)
                               : parse_struct_literal_body(parser,
                                                           literal);
                } else if (!check(parser, FREYA_TOK_LPAREN)) {
                    FreyaExpr *reference =
                        freya_parser_new_expr(parser, FREYA_EXPR_FUNCTION_REF, span);
                    reference->text = callee;
                    reference->module_alias = alias;
                    reference->type_args = type_args;
                    expr = reference;
                } else if (expr->kind == FREYA_EXPR_FIELD) {
                    FreyaExpr *call =
                        freya_parser_new_expr(parser, FREYA_EXPR_METHOD_CALL, span);
                    call->left = expr->left;
                    call->text = callee;
                    call->type_args = type_args;
                    parse_call_args(parser, call);
                    expr = call;
                } else {
                    FreyaExpr *call =
                        freya_parser_new_expr(parser, FREYA_EXPR_CALL, span);
                    FreyaExpr *name_expr =
                        freya_parser_new_expr(parser, FREYA_EXPR_NAME, span);
                    name_expr->text = callee;
                    call->left = name_expr;
                    call->module_alias = alias;
                    call->type_args = type_args;
                    parse_call_args(parser, call);
                    expr = call;
                }
                continue;
            }
        }
        if (check(parser, FREYA_TOK_LBRACE) &&
            expr->kind == FREYA_EXPR_FIELD && expr->text != NULL &&
            expr->left->kind == FREYA_EXPR_NAME) {
            FreyaExpr *literal =
                freya_parser_new_expr(parser, FREYA_EXPR_STRUCT_LITERAL, expr->span);
            freya_parser_error_module_dot(parser, expr->span,
                                          expr->left->text,
                                          expr->text);
            literal->text = expr->text;
            literal->module_alias = expr->left->text;
            expr = parse_struct_literal_body(parser, literal);
            continue;
        }
        if (check(parser, FREYA_TOK_LPAREN) &&
            concise_postfix_adjacent(parser)) {
            FreyaSpan span = peek(parser)->span;
            FreyaExpr *call = freya_parser_new_expr(parser, FREYA_EXPR_CALL, expr->span);
            (void)span;
            if (expr->kind == FREYA_EXPR_FIELD && expr->text != NULL) {
                call->kind = FREYA_EXPR_METHOD_CALL;
                call->text = expr->text;
                call->left = expr->left;
            } else {
                call->left = expr;
            }
            parse_call_args(parser, call);
            expr = call;
            continue;
        }
        if (check(parser, FREYA_TOK_LBRACKET) &&
            concise_postfix_adjacent(parser)) {
            FreyaExpr *index;
            advance(parser);
            skip_newlines(parser);
            if (match(parser, FREYA_TOK_DOTDOT)) {
                index = freya_parser_new_expr(parser, FREYA_EXPR_SLICE, expr->span);
                index->left = expr;
                skip_newlines(parser);
                if (!check(parser, FREYA_TOK_RBRACKET)) {
                    parser->depth++;
                    index->right = freya_parser_parse_conditional_no_range(parser);
                    parser->depth--;
                    index->has_end = 1;
                }
            } else {
                FreyaExpr *first;
                parser->depth++;
                first = freya_parser_parse_conditional_no_range(parser);
                parser->depth--;
                skip_newlines(parser);
                if (match(parser, FREYA_TOK_DOTDOT)) {
                    index = freya_parser_new_expr(parser, FREYA_EXPR_SLICE, expr->span);
                    index->left = expr;
                    FREYA_VEC_PUSH(parser->arena, &index->args,
                                   FreyaExpr *, first);
                    index->has_start = 1;
                    skip_newlines(parser);
                    if (!check(parser, FREYA_TOK_RBRACKET)) {
                        parser->depth++;
                        index->right = freya_parser_parse_conditional_no_range(parser);
                        parser->depth--;
                        index->has_end = 1;
                    }
                } else {
                    index = freya_parser_new_expr(parser, FREYA_EXPR_INDEX, expr->span);
                    index->left = expr;
                    index->right = first;
                }
            }
            skip_newlines(parser);
            freya_parser_expect(parser, FREYA_TOK_RBRACKET, "']' after index");
            expr = index;
            continue;
        }
        if (check(parser, FREYA_TOK_QUESTION) && parser->pos > 0 &&
            peek(parser)->span.offset ==
                parser->tokens[parser->pos - 1].span.offset +
                    parser->tokens[parser->pos - 1].span.length) {
            /* Postfix ? propagates None/Err. It must be adjacent to
               the operand (f()?), which keeps the conditional
               operator (cond ? a : b, with whitespace before ?)
               unambiguous. */
            FreyaSpan span = advance(parser)->span;
            FreyaExpr *try_expr = freya_parser_new_expr(parser, FREYA_EXPR_TRY, span);
            try_expr->left = expr;
            expr = try_expr;
            continue;
        }
        if (check(parser, FREYA_TOK_NEWLINE)) {
            size_t ahead = 0;
            while (peek_at(parser, ahead)->kind == FREYA_TOK_NEWLINE) {
                ahead++;
            }
            if (peek_at(parser, ahead)->kind == FREYA_TOK_DOT) {
                skip_newlines(parser);
            }
        }
        if (check(parser, FREYA_TOK_DOT)) {
            const FreyaToken *field;
            FreyaExpr *access;
            advance(parser);
            access = freya_parser_new_expr(parser, FREYA_EXPR_FIELD, expr->span);
            access->left = expr;
            if (check(parser, FREYA_TOK_INT)) {
                /* Tuple index .0; text stays NULL, index in
                   variant_index. */
                field = advance(parser);
                if (field->int_value < 0) {
                    freya_parser_error_at(parser, field->span,
                             "tuple index must not be negative");
                }
                access->variant_index = (size_t)field->int_value;
            } else {
                field = freya_parser_expect(parser, FREYA_TOK_IDENT,
                               "a field name or tuple index after '.'");
                access->text = field->text;
            }
            expr = access;
            continue;
        }
        break;
    }
    return expr;
}

FreyaExpr *freya_parser_parse_unary(Parser *parser);

/* Postfix with optional exponent. Exponent binds tighter than a
   leading unary sign, so -2 ** 2 is -(2 ** 2), and it is
   right-associative: 2 ** 3 ** 2 is 2 ** (3 ** 2). The exponent
   itself may carry a sign: 2 ** -2. */
static FreyaExpr *parse_power(Parser *parser) {
    FreyaExpr *expr = freya_parser_parse_postfix(parser);
    if (check(parser, FREYA_TOK_STARSTAR)) {
        FreyaSpan span = advance(parser)->span;
        FreyaExpr *binary = freya_parser_new_expr(parser, FREYA_EXPR_BINARY, span);
        skip_newlines(parser);
        binary->op = FREYA_OP_POW;
        binary->left = expr;
        parser->depth++;
        binary->right = freya_parser_parse_unary(parser);
        parser->depth--;
        return binary;
    }
    return expr;
}

FreyaExpr *freya_parser_parse_unary(Parser *parser) {
    if (check(parser, FREYA_TOK_AWAIT) ||
        check(parser, FREYA_TOK_UNSAFE)) {
        /* await binds like a unary operator: await f() + 1 is
           (await f()) + 1, and await (a + b) awaits the sum.
           unsafe marks the FFI boundary at the call site:
           unsafe labs(-5). */
        const FreyaToken *token = advance(parser);
        FreyaExpr *expr = freya_parser_new_expr(
            parser,
            token->kind == FREYA_TOK_AWAIT ? FREYA_EXPR_AWAIT
                                           : FREYA_EXPR_UNSAFE,
            token->span);
        parser->depth++;
        expr->left = freya_parser_parse_unary(parser);
        parser->depth--;
        return expr;
    }
    /* Fold -literal so the minimum values -9223372036854775808 and
       -2147483648i32 are literals, not negations of an out-of-range
       positive literal. Exponent and method-call postfix keep the
       general path: -2 ** 2 is -(2 ** 2). */
    if (check(parser, FREYA_TOK_MINUS) &&
        (peek_at(parser, 1)->kind == FREYA_TOK_INT ||
         peek_at(parser, 1)->kind == FREYA_TOK_FLOAT) &&
        peek_at(parser, 2)->kind != FREYA_TOK_STARSTAR &&
        peek_at(parser, 2)->kind != FREYA_TOK_DOT &&
        peek_at(parser, 1)->literal_kind != FREYA_TYPE_U32 &&
        peek_at(parser, 1)->literal_kind != FREYA_TYPE_U64) {
        const FreyaToken *sign = advance(parser);
        const FreyaToken *literal = advance(parser);
        FreyaExpr *expr = freya_parser_new_expr(
            parser,
            literal->kind == FREYA_TOK_INT ? FREYA_EXPR_INT
                                           : FREYA_EXPR_FLOAT,
            sign->span);
        expr->literal_kind = literal->literal_kind;
        expr->uint_value = literal->uint_value;
        expr->int_value = literal->int_value == INT64_MIN
                              ? INT64_MIN
                              : -literal->int_value;
        expr->float_value = -literal->float_value;
        return expr;
    }
    if (check(parser, FREYA_TOK_MINUS) || check(parser, FREYA_TOK_PLUS) ||
        check(parser, FREYA_TOK_TILDE) || check(parser, FREYA_TOK_NOT)) {
        const FreyaToken *token = advance(parser);
        FreyaExpr *expr = freya_parser_new_expr(parser, FREYA_EXPR_UNARY, token->span);
        expr->op = token->kind == FREYA_TOK_MINUS   ? FREYA_OP_NEG
                   : token->kind == FREYA_TOK_PLUS  ? FREYA_OP_POS
                   : token->kind == FREYA_TOK_TILDE ? FREYA_OP_BIT_NOT
                                                    : FREYA_OP_NOT;
        parser->depth++;
        expr->left = token->kind == FREYA_TOK_NOT
                         ? freya_parser_parse_unary(parser)
                         : (check(parser, FREYA_TOK_MINUS) ||
                                    check(parser, FREYA_TOK_PLUS) ||
                                    check(parser, FREYA_TOK_TILDE)
                                ? freya_parser_parse_unary(parser)
                                : parse_power(parser));
        parser->depth--;
        return expr;
    }
    return parse_power(parser);
}

typedef struct {
    FreyaTokenKind token;
    FreyaOp op;
    int precedence;
} BinaryOp;

/* Loosest to tightest: or, and, equality, comparison/membership,
   range, bitwise or, bitwise xor, bitwise and, shift, additive,
   multiplicative. Exponent and unary are handled above; ternary is
   looser than all of these. Range binds tighter than membership so
   3 in 1..4 and r == 2..5 group the range first. */
static const BinaryOp BINARY_OPS[] = {
    {FREYA_TOK_OR, FREYA_OP_OR, 1},     {FREYA_TOK_AND, FREYA_OP_AND, 2},
    {FREYA_TOK_EQ, FREYA_OP_EQ, 3},     {FREYA_TOK_NE, FREYA_OP_NE, 3},
    {FREYA_TOK_LT, FREYA_OP_LT, 4},     {FREYA_TOK_LE, FREYA_OP_LE, 4},
    {FREYA_TOK_GT, FREYA_OP_GT, 4},     {FREYA_TOK_GE, FREYA_OP_GE, 4},
    {FREYA_TOK_IN, FREYA_OP_IN, 4},
    {FREYA_TOK_PIPE, FREYA_OP_BIT_OR, 6},
    {FREYA_TOK_CARET, FREYA_OP_BIT_XOR, 7},
    {FREYA_TOK_AMP, FREYA_OP_BIT_AND, 8},
    {FREYA_TOK_SHL, FREYA_OP_SHL, 9},   {FREYA_TOK_SHR, FREYA_OP_SHR, 9},
    {FREYA_TOK_PLUS, FREYA_OP_ADD, 10}, {FREYA_TOK_MINUS, FREYA_OP_SUB, 10},
    {FREYA_TOK_STAR, FREYA_OP_MUL, 11}, {FREYA_TOK_SLASH, FREYA_OP_DIV, 11},
    {FREYA_TOK_PERCENT, FREYA_OP_MOD, 11},
};

static const BinaryOp *find_binary_op(FreyaTokenKind kind) {
    size_t i;
    for (i = 0; i < sizeof BINARY_OPS / sizeof BINARY_OPS[0]; i++) {
        if (BINARY_OPS[i].token == kind) {
            return &BINARY_OPS[i];
        }
    }
    return NULL;
}

static int concise_atom_start(const Parser *parser) {
    const FreyaToken *token = peek(parser);
    const FreyaToken *previous;
    if (parser->pos == 0) {
        return 0;
    }
    previous = &parser->tokens[parser->pos - 1];
    if (token->span.line != previous->span.line) {
        return 0;
    }
    switch (token->kind) {
    case FREYA_TOK_IDENT:
    case FREYA_TOK_INT:
    case FREYA_TOK_FLOAT:
    case FREYA_TOK_STRING:
    case FREYA_TOK_CHAR:
    case FREYA_TOK_TRUE:
    case FREYA_TOK_FALSE:
    case FREYA_TOK_LBRACKET:
    case FREYA_TOK_LPAREN:
    case FREYA_TOK_BACKSLASH:
        return 1;
    default:
        return 0;
    }
}

/* Juxtaposition application binds tighter than every binary
   operator: f x + g y is (f x) + (g y). Arguments are atoms;
   a compound argument is parenthesized or piped. */
static FreyaExpr *parse_application(Parser *parser) {
    FreyaExpr *callee = freya_parser_parse_unary(parser);
    FreyaVec args;
    if (parser->no_application || !concise_atom_start(parser)) {
        return callee;
    }
    freya_vec_init(&args, sizeof(FreyaExpr *));
    while (concise_atom_start(parser)) {
        FreyaExpr *arg;
        parser->depth++;
        arg = freya_parser_parse_postfix(parser);
        parser->depth--;
        FREYA_VEC_PUSH(parser->arena, &args, FreyaExpr *, arg);
    }
    return freya_parser_concise_apply(parser, callee, &args);
}

FreyaExpr *freya_parser_parse_binary(Parser *parser, int min_precedence) {
    FreyaExpr *left = parser->concise
                          ? parse_application(parser)
                          : freya_parser_parse_unary(parser);
    for (;;) {
        const BinaryOp *op = find_binary_op(peek(parser)->kind);
        if (parser->concise && check(parser, FREYA_TOK_SHR)) {
            op = NULL; /* >> is composition in concise mode */
        }
        if (parser->no_pipe && check(parser, FREYA_TOK_PIPE)) {
            op = NULL; /* comprehension separator */
        }
        if (parser->no_in && check(parser, FREYA_TOK_IN)) {
            op = NULL; /* let-in separator */
        }
        FreyaOp actual_op;
        int precedence;
        FreyaSpan span;
        FreyaExpr *right;
        FreyaExpr *binary;
        if (op == NULL && !parser->no_range &&
            (check(parser, FREYA_TOK_DOTDOT) ||
             check(parser, FREYA_TOK_DOTDOTEQ))) {
            int inclusive = check(parser, FREYA_TOK_DOTDOTEQ);
            FreyaExpr *range;
            if (5 < min_precedence) {
                break;
            }
            span = advance(parser)->span;
            skip_newlines(parser);
            parser->depth++;
            right = freya_parser_parse_binary(parser, 6);
            parser->depth--;
            range = freya_parser_new_expr(parser, FREYA_EXPR_RANGE, span);
            range->inclusive = inclusive;
            range->left = left;
            range->right = right;
            left = range;
            continue;
        }
        if (op == NULL && check(parser, FREYA_TOK_IDENT) &&
            strcmp(peek(parser)->text, "div") == 0) {
            /* Floor division is the contextual infix keyword
               div (as in Nim): // is the line comment, so the
               Python spelling cannot survive. div remains an
               ordinary identifier outside infix position. */
            actual_op = FREYA_OP_FLOOR_DIV;
            precedence = 11;
            if (precedence < min_precedence) {
                break;
            }
            span = advance(parser)->span;
        } else if (op == NULL && check(parser, FREYA_TOK_NOT) &&
            peek_at(parser, 1)->kind == FREYA_TOK_IN) {
            actual_op = FREYA_OP_NOT_IN;
            precedence = 4;
            if (precedence < min_precedence) {
                break;
            }
            span = advance(parser)->span; /* not */
            advance(parser);              /* in */
        } else {
            if (op == NULL || op->precedence < min_precedence) {
                break;
            }
            actual_op = op->op;
            precedence = op->precedence;
            span = advance(parser)->span;
        }
        skip_newlines(parser); /* continuation after an operator */
        parser->depth++;
        right = freya_parser_parse_binary(parser, precedence + 1);
        parser->depth--;
        binary = freya_parser_new_expr(parser, FREYA_EXPR_BINARY, span);
        binary->op = actual_op;
        binary->left = left;
        binary->right = right;
        left = binary;
    }
    return left;
}

static FreyaExpr *parse_range(Parser *parser) {
    return freya_parser_parse_binary(parser, 1);
}

FreyaExpr *freya_parser_parse_conditional_no_range(Parser *parser) {
    FreyaExpr *left;
    parser->no_range++;
    left = freya_parser_parse_binary(parser, 1);
    parser->no_range--;
    if (match(parser, FREYA_TOK_QUESTION)) {
        FreyaExpr *expr = freya_parser_new_expr(parser, FREYA_EXPR_TERNARY, left->span);
        expr->left = left;
        skip_newlines(parser);
        parser->depth++;
        FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                       freya_parser_parse_conditional_no_range(parser));
        parser->depth--;
        skip_newlines(parser);
        freya_parser_expect(parser, FREYA_TOK_COLON, "':' in the conditional expression");
        skip_newlines(parser);
        parser->depth++;
        FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                       freya_parser_parse_conditional_no_range(parser));
        parser->depth--;
        return expr;
    }
    return left;
}

FreyaExpr *freya_parser_parse_expr(Parser *parser) {
    FreyaExpr *left = parse_range(parser);
    if (parser->concise) {
        while (check(parser, FREYA_TOK_PIPE_GT) ||
               check(parser, FREYA_TOK_SHR) ||
               check(parser, FREYA_TOK_DOLLAR)) {
            FreyaTokenKind kind = advance(parser)->kind;
            FreyaExpr *right;
            skip_newlines(parser);
            parser->depth++;
            right = kind == FREYA_TOK_DOLLAR
                        ? freya_parser_parse_expr(parser)
                        : parse_range(parser);
            parser->depth--;
            if (kind == FREYA_TOK_SHR) {
                left = freya_parser_concise_compose(parser, left,
                                                    right);
            } else {
                FreyaVec args;
                freya_vec_init(&args, sizeof(FreyaExpr *));
                if (kind == FREYA_TOK_PIPE_GT) {
                    FREYA_VEC_PUSH(parser->arena, &args,
                                   FreyaExpr *, left);
                    left = freya_parser_concise_apply(parser, right,
                                                      &args);
                } else {
                    FREYA_VEC_PUSH(parser->arena, &args,
                                   FreyaExpr *, right);
                    left = freya_parser_concise_apply(parser, left,
                                                      &args);
                }
            }
            if (kind == FREYA_TOK_DOLLAR) {
                break;
            }
        }
    }
    if (match(parser, FREYA_TOK_QUESTION)) {
        FreyaExpr *expr = freya_parser_new_expr(parser, FREYA_EXPR_TERNARY, left->span);
        expr->left = left;
        skip_newlines(parser);
        parser->depth++;
        FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                       freya_parser_parse_expr(parser));
        parser->depth--;
        skip_newlines(parser);
        freya_parser_expect(parser, FREYA_TOK_COLON, "':' in the conditional expression");
        skip_newlines(parser);
        parser->depth++;
        FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                       freya_parser_parse_expr(parser));
        parser->depth--;
        return expr;
    }
    return left;
}


