#include "parser/internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* Annotations and custom annotation declarations.
 *
 *   ANNOTATIONS
 *       deprecated::warning(since = "0.2.0", reason = "use g",
 *                           replacement = "g")
 *       AND must_use()
 *   END
 *   PRIVATE FUNCTION f() RETURNS IMMUTABLE VALUE integer: ... END
 *
 *   PUBLIC ANNOTATION Route(target = ARRAY FUNCTION, METHOD END,
 *                           retention = runtime, repeatable = TRUE):
 *       path: string
 *       priority: integer = 0
 *   END
 *
 * One entry per line; every entry after the first is led by
 * AND, and the argument parentheses are always written.
 * Arguments are constants only; anything else is a syntax
 * error here, never evaluated. Parsed annotations wait in
 * parser->pending_annotations and the next declaration takes
 * them; a declaration kind that cannot carry annotations
 * leaves them pending and the caller diagnoses that. */

/* freya_parser_error_ex with printf formatting. */
static void annotation_error(Parser *parser, FreyaSpan span,
                             const char *label, const char *help,
                             const char *format, ...) {
    char buffer[512];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    freya_parser_error_ex(parser, span,
                          FREYA_DIAG_ANNOTATION_INVALID, label,
                          help, buffer);
}

/* ident (:: ident)* as one "::"-joined name. */
static const char *parse_qualified_name(Parser *parser,
                                        const char *what) {
    const FreyaToken *segment =
        freya_parser_expect(parser, FREYA_TOK_IDENT, what);
    FreyaQualifiedName name;
    freya_parser_qualified_init(&name);
    freya_parser_qualified_push(
        parser, &name, segment->text != NULL ? segment->text : "");
    while (check(parser, FREYA_TOK_COLONCOLON) &&
           peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
        advance(parser); /* :: */
        segment = advance(parser);
        freya_parser_qualified_push(parser, &name, segment->text);
    }
    return freya_parser_qualified_join(
        parser, &name, freya_parser_qualified_count(&name));
}

/* One constant argument value. A bare name (optionally
   qualified) is an enum-like value; every other expression
   form is rejected, because annotation arguments are data,
   not code. */
static void parse_const(Parser *parser, FreyaAnnotationArg *arg) {
    const FreyaToken *token = peek(parser);
    arg->span = token->span;
    if (check(parser, FREYA_TOK_STRING)) {
        advance(parser);
        arg->kind = FREYA_ANNOTATION_CONST_STRING;
        arg->text = token->text;
        arg->text_length = token->text_length;
    } else if (check(parser, FREYA_TOK_EMPTY)) {
        advance(parser); /* EMPTY */
        freya_parser_expect(parser, FREYA_TOK_STRING_KW,
                            "'STRING' after 'EMPTY'");
        arg->kind = FREYA_ANNOTATION_CONST_STRING;
        arg->text = "";
        arg->text_length = 0;
    } else if (check(parser, FREYA_TOK_INTEGER)) {
        advance(parser);
        arg->kind = FREYA_ANNOTATION_CONST_INTEGER;
        arg->integer_value = token->integer_value;
    } else if (check(parser, FREYA_TOK_FLOAT)) {
        advance(parser);
        arg->kind = FREYA_ANNOTATION_CONST_FLOAT;
        arg->float_value = token->float_value;
    } else if (check(parser, FREYA_TOK_MINUS) &&
               (peek_at(parser, 1)->kind == FREYA_TOK_INTEGER ||
                peek_at(parser, 1)->kind == FREYA_TOK_FLOAT)) {
        advance(parser); /* - */
        token = advance(parser);
        if (token->kind == FREYA_TOK_INTEGER) {
            arg->kind = FREYA_ANNOTATION_CONST_INTEGER;
            arg->integer_value = -token->integer_value;
        } else {
            arg->kind = FREYA_ANNOTATION_CONST_FLOAT;
            arg->float_value = -token->float_value;
        }
    } else if (check(parser, FREYA_TOK_TRUE) ||
               check(parser, FREYA_TOK_FALSE)) {
        advance(parser);
        arg->kind = FREYA_ANNOTATION_CONST_BOOLEAN;
        arg->boolean_value = token->kind == FREYA_TOK_TRUE;
    } else if (check(parser, FREYA_TOK_IDENT)) {
        arg->kind = FREYA_ANNOTATION_CONST_NAME;
        arg->text = parse_qualified_name(
            parser, "an annotation argument value");
        arg->text_length = strlen(arg->text);
    } else {
        annotation_error(
            parser, token->span, "annotation argument must be constant",
            "write a string, number, boolean, or bare name; "
            "annotation arguments never run code",
            "annotation argument must be a constant: expected a string, number, boolean, or name, found %s",
            freya_token_kind_name(token->kind));
        advance(parser);
        arg->kind = FREYA_ANNOTATION_CONST_NAME;
        arg->text = "";
    }
}

static void parse_args(Parser *parser, FreyaVec *args) {
    freya_vec_init(args, sizeof(FreyaAnnotationArg));
    if (!match(parser, FREYA_TOK_LPAREN)) {
        return;
    }
    skip_newlines(parser);
    if (!check(parser, FREYA_TOK_RPAREN)) {
        for (;;) {
            FreyaAnnotationArg arg;
            memset(&arg, 0, sizeof arg);
            if (check(parser, FREYA_TOK_IDENT) &&
                peek_at(parser, 1)->kind == FREYA_TOK_ASSIGN) {
                arg.name = advance(parser)->text;
                advance(parser); /* = */
                skip_newlines(parser);
            }
            parse_const(parser, &arg);
            FREYA_VEC_PUSH(parser->arena, args,
                           FreyaAnnotationArg, arg);
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) {
                break;
            }
            skip_newlines(parser);
            if (check(parser, FREYA_TOK_RPAREN)) {
                break; /* trailing comma */
            }
        }
    }
    skip_newlines(parser);
    if (!match(parser, FREYA_TOK_RPAREN)) {
        annotation_error(
            parser, peek(parser)->span,
            "annotation argument must be constant",
            "write a string, number, boolean, or bare name; "
            "annotation arguments never run code",
            "annotation argument must be a constant: expected ')' after the annotation arguments, found %s",
            freya_token_kind_name(peek(parser)->kind));
        freya_parser_synchronize_line(parser);
    }
}

/* One annotation entry: name and its argument parentheses,
   always written, empty when the annotation takes none. */
static void parse_one(Parser *parser, FreyaSpan span, FreyaVec *out) {
    FreyaAnnotation annotation;
    memset(&annotation, 0, sizeof annotation);
    annotation.span = span;
    annotation.name = parse_qualified_name(
        parser, "an annotation name in the ANNOTATIONS block");
    if (!check(parser, FREYA_TOK_LPAREN)) {
        annotation_error(
            parser, peek(parser)->span, "annotation arguments",
            "write the argument parentheses, empty when the "
            "annotation takes no arguments, as in 'must_use()'",
            "annotation '%s' is written with its argument "
            "parentheses",
            annotation.name);
    }
    parse_args(parser, &annotation.args);
    FREYA_VEC_PUSH(parser->arena, out, FreyaAnnotation, annotation);
}

int freya_parser_parse_annotations(Parser *parser) {
    int parsed = 0;
    while (check(parser, FREYA_TOK_ANNOTATIONS)) {
        FreyaSpan span = advance(parser)->span; /* ANNOTATIONS */
        if (!match(parser, FREYA_TOK_NEWLINE)) {
            annotation_error(
                parser, peek(parser)->span,
                "annotation block layout",
                "write one annotation per line inside the "
                "ANNOTATIONS block",
                "expected a newline after 'ANNOTATIONS'");
            skip_newlines(parser);
        }
        if (check(parser, FREYA_TOK_END)) {
            annotation_error(
                parser, span, "empty annotation block",
                "name at least one annotation, or remove "
                "the block",
                "annotation block is empty: expected at least "
                "one annotation inside the ANNOTATIONS block, "
                "found none");
        }
        for (;;) {
            FreyaSpan item_span = peek(parser)->span;
            parse_one(parser, item_span,
                      &parser->pending_annotations);
            parsed++;
            if (!match(parser, FREYA_TOK_NEWLINE)) {
                annotation_error(
                    parser, peek(parser)->span,
                    "annotation block layout",
                    "write one annotation per line, each entry "
                    "after the first led by 'AND'",
                    "expected a newline after the annotation");
                skip_newlines(parser);
            }
            if (check(parser, FREYA_TOK_END)) {
                advance(parser); /* END */
                break;
            }
            if (!match(parser, FREYA_TOK_AND)) {
                annotation_error(
                    parser, peek(parser)->span,
                    "annotation block layout",
                    "lead every annotation after the first "
                    "with 'AND', one per line",
                    "expected 'AND' before the next annotation "
                    "or 'END' to close the ANNOTATIONS block");
                break;
            }
            if (check(parser, FREYA_TOK_NEWLINE) ||
                check(parser, FREYA_TOK_END) ||
                check(parser, FREYA_TOK_EOF)) {
                annotation_error(
                    parser, peek(parser)->span,
                    "annotation block layout",
                    "write the annotation after 'AND' on the "
                    "same line",
                    "expected an annotation after 'AND'");
                break;
            }
        }
        /* The declaration follows the block. */
        skip_newlines(parser);
        if (check(parser, FREYA_TOK_END) ||
            check(parser, FREYA_TOK_EOF)) {
            annotation_error(
                parser, span, "annotation without a declaration",
                "place the ANNOTATIONS block directly before "
                "the declaration it describes",
                "annotation must precede a declaration: expected a declaration after the annotation, found %s",
                check(parser, FREYA_TOK_END) ? "'END'" : "end of file");
            break;
        }
    }
    return parsed;
}

void freya_parser_take_annotations(Parser *parser, FreyaVec *out) {
    *out = parser->pending_annotations;
    freya_vec_init(&parser->pending_annotations,
                   sizeof(FreyaAnnotation));
}

int freya_parser_annotations_pending(const Parser *parser) {
    return parser->pending_annotations.count > 0;
}

void freya_parser_reject_pending_annotations(Parser *parser,
                                             const char *what) {
    if (!freya_parser_annotations_pending(parser)) {
        return;
    }
    {
        const FreyaAnnotation *first =
            (const FreyaAnnotation *)freya_vec_get(
                &parser->pending_annotations, 0);
        char help[192];
        snprintf(help, sizeof help,
                 "move the annotation before a function, method, "
                 "type, field, parameter, variant, or constant, "
                 "or remove it");
        annotation_error(
            parser, first->span, "misplaced annotation", help,
            "annotation '%s' cannot precede %s", first->name,
            what);
    }
    freya_vec_init(&parser->pending_annotations,
                   sizeof(FreyaAnnotation));
}

/* Target names include words that are keywords elsewhere
   (function, struct, enum, trait, constant). */
static const FreyaToken *parse_target_token(Parser *parser) {
    switch (peek(parser)->kind) {
    case FREYA_TOK_IDENT:
    case FREYA_TOK_FUNCTION:
    case FREYA_TOK_STRUCT:
    case FREYA_TOK_ENUM:
    case FREYA_TOK_TRAIT:
    case FREYA_TOK_TYPE:
        return advance(parser);
    default:
        return freya_parser_expect(parser, FREYA_TOK_IDENT,
                                   "an annotation target");
    }
}

static const char *target_token_name(const FreyaToken *token) {
    if (token->text != NULL) {
        return token->text;
    }
    switch (token->kind) {
    case FREYA_TOK_FUNCTION: return "FUNCTION";
    case FREYA_TOK_STRUCT: return "STRUCTURE";
    case FREYA_TOK_ENUM: return "ENUMERATION";
    case FREYA_TOK_TRAIT: return "TRAIT";
    case FREYA_TOK_TYPE: return "TYPE";
    default: return "?";
    }
}

static int target_bit(const char *name) {
    if (strcmp(name, "FUNCTION") == 0) {
        return FREYA_ANNOTATION_TARGET_FUNCTION;
    }
    if (strcmp(name, "METHOD") == 0) {
        return FREYA_ANNOTATION_TARGET_METHOD;
    }
    if (strcmp(name, "TYPE") == 0 || strcmp(name, "CLASS") == 0 ||
        strcmp(name, "STRUCTURE") == 0 ||
        strcmp(name, "ENUMERATION") == 0 ||
        strcmp(name, "TRAIT") == 0) {
        return FREYA_ANNOTATION_TARGET_TYPE;
    }
    if (strcmp(name, "FIELD") == 0) {
        return FREYA_ANNOTATION_TARGET_FIELD;
    }
    if (strcmp(name, "PARAMETER") == 0) {
        return FREYA_ANNOTATION_TARGET_PARAMETER;
    }
    if (strcmp(name, "VARIANT") == 0) {
        return FREYA_ANNOTATION_TARGET_VARIANT;
    }
    if (strcmp(name, "CONSTANT") == 0) {
        return FREYA_ANNOTATION_TARGET_CONSTANT;
    }
    return 0;
}

void freya_parser_parse_annotation_decl(Parser *parser,
                                        FreyaProgram *program,
                                        int is_pub) {
    FreyaSpan span = advance(parser)->span; /* annotation */
    const FreyaToken *name = freya_parser_expect(
        parser, FREYA_TOK_IDENT, "an annotation name");
    FreyaAnnotationDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text;
    decl.span = span;
    decl.is_pub = is_pub;
    decl.retention_runtime = -1; /* explicit, checked later */
    decl.repeatable = -1;
    freya_vec_init(&decl.params, sizeof(FreyaAnnotationParam));
    if (match(parser, FREYA_TOK_LPAREN)) {
        skip_newlines(parser);
        while (!check(parser, FREYA_TOK_RPAREN) &&
               !check(parser, FREYA_TOK_EOF)) {
            const FreyaToken *key = freya_parser_expect(
                parser, FREYA_TOK_IDENT,
                "'target', 'retention', or 'repeatable'");
            freya_parser_expect(parser, FREYA_TOK_ASSIGN,
                                "'=' after the annotation option");
            skip_newlines(parser);
            if (key->text != NULL &&
                (strcmp(key->text, "target") == 0 ||
                 strcmp(key->text, "targets") == 0)) {
                if (match(parser, FREYA_TOK_ARRAY)) {
                    skip_newlines(parser);
                    while (!check(parser, FREYA_TOK_END) &&
                           !check(parser, FREYA_TOK_EOF)) {
                        const FreyaToken *target =
                            parse_target_token(parser);
                        int bit =
                            target_bit(target_token_name(target));
                        if (bit == 0) {
                            annotation_error(
                                parser, target->span,
                                "unknown annotation target",
                                "targets are FUNCTION, METHOD, "
                                "TYPE, FIELD, PARAMETER, "
                                "VARIANT, and CONSTANT",
                                "unknown annotation target "
                                "'%s'",
                                target_token_name(target));
                        }
                        decl.targets |= bit;
                        skip_newlines(parser);
                        if (!match(parser, FREYA_TOK_COMMA)) {
                            break;
                        }
                        skip_newlines(parser);
                    }
                    freya_parser_expect(
                        parser, FREYA_TOK_END,
                        "'END' after the annotation targets");
                } else {
                    const FreyaToken *target =
                        parse_target_token(parser);
                    int bit =
                        target_bit(target_token_name(target));
                    if (bit == 0) {
                        annotation_error(
                            parser, target->span,
                            "unknown annotation target",
                            "targets are FUNCTION, METHOD, "
                            "TYPE, FIELD, PARAMETER, VARIANT, "
                            "and CONSTANT",
                            "unknown annotation target '%s'",
                            target_token_name(target));
                    }
                    decl.targets |= bit;
                }
            } else if (key->text != NULL &&
                       strcmp(key->text, "retention") == 0) {
                const FreyaToken *value = freya_parser_expect(
                    parser, FREYA_TOK_IDENT,
                    "'source' or 'runtime' after 'retention ='");
                if (value->text != NULL &&
                    strcmp(value->text, "runtime") == 0) {
                    decl.retention_runtime = 1;
                } else if (value->text != NULL &&
                           strcmp(value->text, "source") == 0) {
                    decl.retention_runtime = 0;
                } else {
                    annotation_error(
                        parser, value->span,
                        "unknown annotation retention",
                        "retention is 'source' (compiler and "
                        "LSP only) or 'runtime' (also in "
                        "reflection)",
                        "unknown annotation retention '%s': "
                        "expected 'source' or 'runtime'",
                        value->text != NULL ? value->text : "?");
                    decl.retention_runtime = 0;
                }
            } else if (key->text != NULL &&
                       strcmp(key->text, "repeatable") == 0) {
                if (check(parser, FREYA_TOK_TRUE) ||
                    check(parser, FREYA_TOK_FALSE)) {
                    decl.repeatable =
                        check(parser, FREYA_TOK_TRUE) ? 1 : 0;
                    advance(parser);
                } else {
                    freya_parser_error_at(
                        parser, peek(parser)->span,
                        FREYA_DIAG_PARSE_EXPECTED,
                        "'TRUE' or 'FALSE' after 'repeatable ='");
                    decl.repeatable = 0;
                }
            } else {
                annotation_error(
                    parser, key->span,
                    "unknown annotation option",
                    "options are target, retention, and "
                    "repeatable",
                    "unknown annotation option '%s'",
                    key->text != NULL ? key->text : "?");
                /* Skip the value to keep parsing the header. */
                if (!check(parser, FREYA_TOK_COMMA) &&
                    !check(parser, FREYA_TOK_RPAREN)) {
                    FreyaAnnotationArg skipped;
                    memset(&skipped, 0, sizeof skipped);
                    parse_const(parser, &skipped);
                }
            }
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) {
                break;
            }
            skip_newlines(parser);
        }
        skip_newlines(parser);
        freya_parser_expect(parser, FREYA_TOK_RPAREN,
                            "')' after the annotation options");
    }
    freya_parser_expect(parser, FREYA_TOK_COLON,
                        "':' after the annotation declaration");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) &&
           !check(parser, FREYA_TOK_EOF)) {
        FreyaAnnotationParam param;
        const FreyaToken *param_name;
        memset(&param, 0, sizeof param);
        freya_parser_parse_binding_mode_restricted(
            parser, &param.is_mutable, &param.is_reference, NULL,
            0, 0, "an annotation parameter binding");
        param_name = freya_parser_expect(
            parser, FREYA_TOK_IDENT, "an annotation parameter name");
        param.name = param_name->text;
        param.span = param_name->span;
        freya_parser_expect(parser, FREYA_TOK_COLON,
                            "':' after the annotation parameter");
        param.type_name = freya_parser_expect(
                              parser, FREYA_TOK_IDENT,
                              "an annotation parameter type "
                              "(string, integer, float, boolean, or name)")
                              ->text;
        if (match(parser, FREYA_TOK_ASSIGN)) {
            skip_newlines(parser);
            param.has_default = 1;
            parse_const(parser, &param.default_value);
        }
        FREYA_VEC_PUSH(parser->arena, &decl.params,
                       FreyaAnnotationParam, param);
        if (check(parser, FREYA_TOK_NEWLINE)) {
            skip_newlines(parser);
        } else if (!check(parser, FREYA_TOK_END)) {
            freya_parser_expect(
                parser, FREYA_TOK_NEWLINE,
                "a newline after the annotation parameter");
        }
        if (parser->suppress) {
            freya_parser_synchronize_member(parser);
        }
    }
    freya_parser_expect_named_end(parser, "ANNOTATION", decl.name,
                                  decl.span);
    FREYA_VEC_PUSH(parser->arena, &program->annotation_decls,
                   FreyaAnnotationDecl, decl);
}
