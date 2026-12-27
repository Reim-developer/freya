#include "parser/internal.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Patterns and match arms. */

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


/* Like parse_pattern_integer, also reporting the literal suffix kind
   and u64 magnitude. Range bounds use it so 1i32..5i32 is i32. */
static int parse_pattern_integer_kind(Parser *parser, int64_t *out,
                                  uint64_t *uint_out,
                                  FreyaTypeKind *kind_out) {
    int negative = 0;
    const FreyaToken *token;
    if (check(parser, FREYA_TOK_MINUS) &&
        peek_at(parser, 1)->kind == FREYA_TOK_INTEGER) {
        advance(parser);
        negative = 1;
    }
    if (!check(parser, FREYA_TOK_INTEGER)) {
        return 0;
    }
    token = advance(parser);
    *kind_out = token->literal_kind;
    *uint_out = token->uint_value;
    *out = token->integer_value;
    if (negative && *out != INT64_MIN) {
        *out = -*out;
    }
    return 1;
}

static FreyaPattern *parse_struct_pattern_fields(Parser *parser,
                                                 FreyaPattern *pattern) {
    freya_parser_expect(parser, FREYA_TOK_LBRACE, "'{' after the structure pattern name");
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
            const FreyaToken *field_name;
            int shorthand_shadow = 0;
            if (at_word(parser, 0, "SHADOW") &&
                peek_at(parser, 1)->kind == FREYA_TOK_IDENT &&
                (peek_at(parser, 2)->kind == FREYA_TOK_COMMA ||
                 peek_at(parser, 2)->kind == FREYA_TOK_RBRACE)) {
                advance(parser); /* shadow */
                shorthand_shadow = 1;
            }
            field_name =
                freya_parser_expect(parser, FREYA_TOK_IDENT, "a field name");
            memset(&field, 0, sizeof field);
            field.name = field_name->text;
            field.span = field_name->span;
            if (!shorthand_shadow && match(parser, FREYA_TOK_COLON)) {
                skip_newlines(parser);
                field.pattern = freya_parser_parse_pattern(parser);
            } else {
                /* Shorthand binds the field value. */
                field.pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_BINDING,
                                            field_name->span);
                field.pattern->name = field_name->text;
                field.pattern->is_shadow = shorthand_shadow;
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
    freya_parser_expect(parser, FREYA_TOK_RBRACE, "'}' to close the structure pattern");
    return pattern;
}

FreyaPattern *freya_parser_parse_pattern(Parser *parser) {
    const FreyaToken *token = peek(parser);
    FreyaPattern *pattern;
    if (freya_parser_at_macro_invocation(parser)) {
        /* Macro invocation in pattern position: name!(...)
           expands to a pattern before checking. */
        const FreyaToken *first = advance(parser);
        FreyaQualifiedName qualified;
        size_t count;
        pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_MACRO,
                              first->span);
        freya_parser_qualified_init(&qualified);
        freya_parser_qualified_push(parser, &qualified, first->text);
        while ((check(parser, FREYA_TOK_COLONCOLON) ||
                check(parser, FREYA_TOK_DOT)) &&
               peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
            int dotted = check(parser, FREYA_TOK_DOT);
            const FreyaToken *member;
            advance(parser); /* :: or . */
            member = advance(parser);
            if (dotted) {
                freya_parser_error_module_dot(
                    parser, first->span,
                    freya_parser_qualified_segment(
                        &qualified,
                        freya_parser_qualified_count(&qualified) -
                            1),
                    member->text);
            }
            freya_parser_qualified_push(parser, &qualified,
                                        member->text);
        }
        count = freya_parser_qualified_count(&qualified);
        pattern->module_alias = freya_parser_qualified_join(
            parser, &qualified, count - 1);
        pattern->name =
            freya_parser_qualified_segment(&qualified, count - 1);
        freya_parser_expect(parser, FREYA_TOK_BANG, "'!' in a macro invocation");
        pattern->macro_tokens = freya_parser_collect_delimited(
            parser, &pattern->macro_token_count, first->span);
        return pattern;
    }
    if (parser->depth > FREYA_MAX_EXPR_DEPTH) {
        freya_parser_error_at(parser, token->span,
            FREYA_DIAG_PARSE_TOO_DEEP, "pattern is nested too deeply");
        advance(parser);
        return freya_parser_new_pattern(parser, FREYA_PATTERN_WILDCARD, token->span);
    }
    parser->depth++;
    if (at_word(parser, 0, "SHADOW") &&
        peek_at(parser, 1)->kind == FREYA_TOK_IDENT &&
        !freya_parser_at_reference(parser, 1)) {
        /* shadow name: a plain binding that shadows. A
           following '(' or '{' would make it a variant or
           struct pattern, which binds nothing itself. */
        const FreyaToken *name;
        advance(parser); /* shadow */
        name = advance(parser);
        if (match(parser, FREYA_TOK_AT)) {
            pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_AT,
                                              name->span);
            pattern->name = name->text;
            pattern->is_shadow = 1;
            skip_newlines(parser);
            pattern->sub = freya_parser_parse_pattern(parser);
        } else {
            pattern = freya_parser_new_pattern(parser,
                                              FREYA_PATTERN_BINDING,
                                              name->span);
            pattern->name = name->text;
            pattern->is_shadow = 1;
        }
        parser->depth--;
        return pattern;
    }
    {
        /* [mutable] [shadow] reference name, in modifier
           order. */
        size_t ahead = 0;
        int prefix_mutable = 0;
        int prefix_shadow = 0;
        if (peek_at(parser, ahead)->kind == FREYA_TOK_MUTABLE) {
            prefix_mutable = 1;
            ahead++;
        }
        if (at_word(parser, ahead, "SHADOW") &&
            peek_at(parser, ahead + 1)->kind == FREYA_TOK_IDENT) {
            prefix_shadow = 1;
            ahead++;
        }
        if (freya_parser_at_reference(parser, ahead) &&
            peek_at(parser, ahead + 1)->kind == FREYA_TOK_IDENT) {
        int is_mutable = prefix_mutable;
        const FreyaToken *name;
        if (is_mutable) {
            advance(parser); /* mutable */
        }
        if (prefix_shadow) {
            advance(parser); /* shadow */
        }
        advance(parser); /* reference */
        name = advance(parser);
        if (match(parser, FREYA_TOK_AT)) {
            pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_AT,
                                              name->span);
            pattern->name = name->text;
            pattern->is_reference = 1;
            pattern->is_mutable = is_mutable;
            pattern->is_shadow = prefix_shadow;
            skip_newlines(parser);
            pattern->sub = freya_parser_parse_pattern(parser);
        } else {
            pattern = freya_parser_new_pattern(parser,
                                              FREYA_PATTERN_BINDING,
                                              name->span);
            pattern->name = name->text;
            pattern->is_reference = 1;
            pattern->is_mutable = is_mutable;
            pattern->is_shadow = prefix_shadow;
        }
        parser->depth--;
        return pattern;
        }
    }
    switch (token->kind) {
    case FREYA_TOK_INTEGER: {
        int64_t value;
        uint64_t uint_value;
        FreyaTypeKind kind;
        parse_pattern_integer_kind(parser, &value, &uint_value, &kind);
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
            pattern->has_hi = parse_pattern_integer_kind(
                parser, &pattern->hi, &hi_uint, &hi_kind);
            if (pattern->has_hi && hi_kind != kind) {
                freya_parser_error_at(parser, token->span,
                    FREYA_DIAG_PATTERN_INVALID,
                         "range pattern bounds must have the same "
                         "integer type");
            }
            if (!pattern->has_hi && pattern->inclusive) {
                freya_parser_error_at(parser, peek(parser)->span,
                    FREYA_DIAG_PATTERN_INVALID,
                         "inclusive range pattern needs an upper bound");
            }
            break;
        }
        pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_LITERAL, token->span);
        pattern->literal_kind = kind;
        pattern->integer_value = value;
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
        pattern->literal_kind = FREYA_TYPE_BOOLEAN;
        pattern->boolean_value = token->kind == FREYA_TOK_TRUE;
        break;
    case FREYA_TOK_CHARACTER:
        advance(parser);
        pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_LITERAL, token->span);
        pattern->literal_kind = FREYA_TYPE_CHARACTER;
        pattern->integer_value = token->integer_value;
        break;
    case FREYA_TOK_STRING:
        advance(parser);
        pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_LITERAL, token->span);
        pattern->literal_kind = FREYA_TYPE_STRING;
        pattern->text = token->text;
        pattern->text_length = token->text_length;
        break;
    case FREYA_TOK_EMPTY:
        advance(parser); /* EMPTY */
        freya_parser_expect(parser, FREYA_TOK_STRING_KW,
                            "'STRING' after 'EMPTY' in a pattern");
        pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_LITERAL, token->span);
        pattern->literal_kind = FREYA_TYPE_STRING;
        pattern->text = "";
        pattern->text_length = 0;
        break;
    case FREYA_TOK_MINUS: {
        const FreyaToken *next = peek_at(parser, 1);
        if (next->kind == FREYA_TOK_INTEGER) {
            int64_t value = 0;
            uint64_t uint_value = 0;
            FreyaTypeKind kind = FREYA_TYPE_INTEGER;
            parse_pattern_integer_kind(parser, &value, &uint_value, &kind);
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
                pattern->has_hi = parse_pattern_integer_kind(
                    parser, &pattern->hi, &hi_uint, &hi_kind);
                if (pattern->has_hi && hi_kind != kind) {
                    freya_parser_error_at(parser, token->span,
                        FREYA_DIAG_PATTERN_INVALID,
                             "range pattern bounds must have the same "
                             "integer type");
                }
                if (!pattern->has_hi && pattern->inclusive) {
                    freya_parser_error_at(parser, peek(parser)->span,
                        FREYA_DIAG_PATTERN_INVALID,
                             "inclusive range pattern needs an upper "
                             "bound");
                }
                break;
            }
            pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_LITERAL,
                                  token->span);
            pattern->literal_kind = kind;
            pattern->integer_value = value;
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
        freya_parser_error_at(parser, token->span, FREYA_DIAG_PARSE_EXPECTED,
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
            pattern->has_hi = parse_pattern_integer_kind(
                parser, &pattern->hi, &hi_uint, &pattern->literal_kind);
        }
        if (!pattern->has_hi) {
            freya_parser_error_at(parser, peek(parser)->span,
                FREYA_DIAG_PATTERN_INVALID,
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
            /* A qualified pattern chain: Enum::Variant,
               alias::Enum::Variant, alias::Struct { ... }, and
               the full path
               std::build::Target { ... }. The last segment is
               the variant or struct name; for a variant the
               segment before it is the enum and everything
               before that is the module qualifier. */
            FreyaQualifiedName qualified;
            size_t count;
            const char *previous;
            const char *last;
            freya_parser_qualified_init(&qualified);
            freya_parser_qualified_push(parser, &qualified,
                                        name->text);
            while (check(parser, FREYA_TOK_COLONCOLON) &&
                   peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
                advance(parser); /* :: */
                freya_parser_qualified_push(
                    parser, &qualified, advance(parser)->text);
            }
            count = freya_parser_qualified_count(&qualified);
            previous = count > 1 ? freya_parser_qualified_segment(
                                       &qualified, count - 2)
                                 : name->text;
            last = count > 1 ? freya_parser_qualified_segment(
                                   &qualified, count - 1)
                             : NULL;
            if (last == NULL) {
                advance(parser); /* :: */
                (void)freya_parser_expect(parser, FREYA_TOK_IDENT,
                                          "a variant name");
                pattern = freya_parser_new_pattern(
                    parser, FREYA_PATTERN_WILDCARD, name->span);
                break;
            }
            if (check(parser, FREYA_TOK_LBRACE)) {
                pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_STRUCT,
                                      name->span);
                pattern->module_alias = freya_parser_qualified_join(
                    parser, &qualified, count - 1);
                pattern->qualifier = last;
                pattern->name = last;
                parse_struct_pattern_fields(parser, pattern);
                break;
            }
            pattern = freya_parser_new_pattern(parser, FREYA_PATTERN_VARIANT,
                                  name->span);
            pattern->module_alias = freya_parser_qualified_join(
                parser, &qualified, count - 2);
            pattern->qualifier = previous;
            pattern->name = last;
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
        if (match(parser, FREYA_TOK_LPAREN)) {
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
        freya_parser_error_at(parser, token->span,
            FREYA_DIAG_PARSE_EXPECTED, "expected a match pattern");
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
    arm.span = peek(parser)->span;
    if (check(parser, FREYA_TOK_IDENT) && peek(parser)->text != NULL &&
        strcmp(peek(parser)->text, "CASE") == 0) {
        advance(parser); /* case */
    } else {
        /* A bare pattern is not an arm. Report it and still parse
           the pattern so the rest of the arm stays in sync. */
        freya_parser_error_ex(
            parser, peek(parser)->span, FREYA_DIAG_PARSE_EXPECTED,
            "expected a match case",
            is_expr ? "write 'CASE Pattern THEN value'"
                    : "write 'CASE Pattern THEN expression' or "
                      "'CASE Pattern:' with a block ending in 'END'",
            "a match arm starts with 'CASE'");
    }
    arm.pattern = freya_parser_parse_pattern(parser);
    if (match(parser, FREYA_TOK_IF)) {
        skip_newlines(parser);
        arm.guard = freya_parser_parse_expr(parser);
    }
    if (is_expr) {
        freya_parser_expect(parser, FREYA_TOK_THEN, "'THEN' after the match pattern");
        skip_newlines(parser);
        arm.value = freya_parser_parse_expr_otherwise(parser);
    } else if (match(parser, FREYA_TOK_THEN)) {
        /* Inline arm: one expression, desugared to a one-statement
           body so checking, must-use, and compilation share the
           block arm path. */
        FreyaStmt *stmt;
        skip_newlines(parser);
        stmt = freya_parser_new_stmt(parser, FREYA_STMT_EXPR,
                                     arm.span);
        stmt->expr = freya_parser_parse_expr_otherwise(parser);
        FREYA_VEC_PUSH(parser->arena, &arm.body, FreyaStmt *, stmt);
    } else {
        freya_parser_expect(parser, FREYA_TOK_COLON,
                            "':' or 'THEN' after the match pattern");
        freya_parser_parse_block(parser, &arm.body);
        freya_parser_expect(parser, FREYA_TOK_END, "'END' to close the match arm");
    }
    return arm;
}

FreyaExpr *freya_parser_parse_match_expr(Parser *parser, FreyaSpan span) {
    FreyaExpr *expr = freya_parser_new_expr(parser, FREYA_EXPR_MATCH, span);
    expr->left = freya_parser_parse_binary(parser, 1);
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

