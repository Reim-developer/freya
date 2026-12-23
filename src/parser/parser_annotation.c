#include "parser/internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* Annotations and custom annotation declarations.
 *
 *   @deprecated::warning(since = "0.2.0", reason = "use g",
 *                        replacement = "g")
 *   @must_use
 *   @annotations[inline, Route(path = "/health")]
 *   public function f() -> int: ... end
 *
 *   public annotation Route(target = [function, method],
 *                        retention = runtime, repeatable = true):
 *       path: string
 *       priority: int = 0
 *   end
 *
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

static const char *join_segments(Parser *parser, const char *left,
                                 const char *right) {
    size_t have = strlen(left);
    size_t add = strlen(right);
    char *joined = (char *)freya_arena_alloc(parser->arena,
                                             have + add + 3);
    memcpy(joined, left, have);
    memcpy(joined + have, "::", 2);
    memcpy(joined + have + 2, right, add + 1);
    return joined;
}

/* ident (:: ident)* as one "::"-joined name. */
static const char *parse_qualified_name(Parser *parser,
                                        const char *what) {
    const FreyaToken *segment =
        freya_parser_expect(parser, FREYA_TOK_IDENT, what);
    const char *name = segment->text != NULL ? segment->text : "";
    while (check(parser, FREYA_TOK_COLONCOLON) &&
           peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
        advance(parser); /* :: */
        segment = advance(parser);
        name = join_segments(parser, name, segment->text);
    }
    return name;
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
    } else if (check(parser, FREYA_TOK_INT)) {
        advance(parser);
        arg->kind = FREYA_ANNOTATION_CONST_INT;
        arg->int_value = token->int_value;
    } else if (check(parser, FREYA_TOK_FLOAT)) {
        advance(parser);
        arg->kind = FREYA_ANNOTATION_CONST_FLOAT;
        arg->float_value = token->float_value;
    } else if (check(parser, FREYA_TOK_MINUS) &&
               (peek_at(parser, 1)->kind == FREYA_TOK_INT ||
                peek_at(parser, 1)->kind == FREYA_TOK_FLOAT)) {
        advance(parser); /* - */
        token = advance(parser);
        if (token->kind == FREYA_TOK_INT) {
            arg->kind = FREYA_ANNOTATION_CONST_INT;
            arg->int_value = -token->int_value;
        } else {
            arg->kind = FREYA_ANNOTATION_CONST_FLOAT;
            arg->float_value = -token->float_value;
        }
    } else if (check(parser, FREYA_TOK_TRUE) ||
               check(parser, FREYA_TOK_FALSE)) {
        advance(parser);
        arg->kind = FREYA_ANNOTATION_CONST_BOOL;
        arg->bool_value = token->kind == FREYA_TOK_TRUE;
    } else if (check(parser, FREYA_TOK_IDENT)) {
        arg->kind = FREYA_ANNOTATION_CONST_NAME;
        arg->text = parse_qualified_name(
            parser, "an annotation argument value");
        arg->text_length = strlen(arg->text);
    } else {
        annotation_error(
            parser, token->span, "annotation argument must be constant",
            "write a string, number, bool, or bare name; "
            "annotation arguments never run code",
            "annotation argument must be a constant: expected a "
            "string, number, bool, or name, found %s",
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
            "write a string, number, bool, or bare name; "
            "annotation arguments never run code",
            "annotation argument must be a constant: expected "
            "')' after the annotation arguments, found %s",
            freya_token_kind_name(peek(parser)->kind));
        freya_parser_synchronize_line(parser);
    }
}

/* One annotation without its '@': name and optional arguments. */
static void parse_one(Parser *parser, FreyaSpan span, FreyaVec *out) {
    FreyaAnnotation annotation;
    memset(&annotation, 0, sizeof annotation);
    annotation.span = span;
    annotation.name = parse_qualified_name(
        parser, "an annotation name after '@'");
    parse_args(parser, &annotation.args);
    FREYA_VEC_PUSH(parser->arena, out, FreyaAnnotation, annotation);
}

int freya_parser_parse_annotations(Parser *parser) {
    int parsed = 0;
    while (check(parser, FREYA_TOK_AT)) {
        FreyaSpan span = advance(parser)->span; /* @ */
        if (check(parser, FREYA_TOK_IDENT) &&
            strcmp(peek(parser)->text, "annotations") == 0 &&
            peek_at(parser, 1)->kind == FREYA_TOK_LBRACKET) {
            advance(parser); /* annotations */
            advance(parser); /* [ */
            skip_newlines(parser);
            if (check(parser, FREYA_TOK_RBRACKET)) {
                annotation_error(
                    parser, span, "empty annotation block",
                    "name at least one annotation, or remove "
                    "the block",
                    "annotation block is empty: expected at "
                    "least one annotation inside '@annotations["
                    " ... ]', found none");
            }
            while (!check(parser, FREYA_TOK_RBRACKET) &&
                   !check(parser, FREYA_TOK_EOF)) {
                FreyaSpan item_span = peek(parser)->span;
                match(parser, FREYA_TOK_AT);
                parse_one(parser, item_span,
                          &parser->pending_annotations);
                parsed++;
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_COMMA)) {
                    break;
                }
                skip_newlines(parser);
            }
            skip_newlines(parser);
            freya_parser_expect(parser, FREYA_TOK_RBRACKET,
                                "']' after the annotation block");
        } else {
            parse_one(parser, span, &parser->pending_annotations);
            parsed++;
        }
        /* Annotations may sit on their own lines or share the
           declaration line; either way the declaration follows. */
        skip_newlines(parser);
        if (check(parser, FREYA_TOK_END) ||
            check(parser, FREYA_TOK_EOF)) {
            annotation_error(
                parser, span, "annotation without a declaration",
                "place the annotation directly before the "
                "declaration it describes",
                "annotation must precede a declaration: "
                "expected a declaration after the annotation, "
                "found %s",
                check(parser, FREYA_TOK_END) ? "'end'" : "end of file");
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
            "annotation '@%s' cannot precede %s", first->name,
            what);
    }
    freya_vec_init(&parser->pending_annotations,
                   sizeof(FreyaAnnotation));
}

/* Target names include words that are keywords elsewhere
   (function, struct, enum, trait, const). */
static const FreyaToken *parse_target_token(Parser *parser) {
    switch (peek(parser)->kind) {
    case FREYA_TOK_IDENT:
    case FREYA_TOK_FUNCTION:
    case FREYA_TOK_STRUCT:
    case FREYA_TOK_ENUM:
    case FREYA_TOK_TRAIT:
    case FREYA_TOK_CONST:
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
    case FREYA_TOK_FUNCTION: return "function";
    case FREYA_TOK_STRUCT: return "struct";
    case FREYA_TOK_ENUM: return "enum";
    case FREYA_TOK_TRAIT: return "trait";
    case FREYA_TOK_CONST: return "const";
    case FREYA_TOK_TYPE: return "type";
    default: return "?";
    }
}

static int target_bit(const char *name) {
    if (strcmp(name, "function") == 0) {
        return FREYA_ANNOTATION_TARGET_FUNCTION;
    }
    if (strcmp(name, "method") == 0) {
        return FREYA_ANNOTATION_TARGET_METHOD;
    }
    if (strcmp(name, "type") == 0 || strcmp(name, "class") == 0 ||
        strcmp(name, "struct") == 0 ||
        strcmp(name, "enum") == 0 ||
        strcmp(name, "trait") == 0) {
        return FREYA_ANNOTATION_TARGET_TYPE;
    }
    if (strcmp(name, "field") == 0) {
        return FREYA_ANNOTATION_TARGET_FIELD;
    }
    if (strcmp(name, "parameter") == 0) {
        return FREYA_ANNOTATION_TARGET_PARAMETER;
    }
    if (strcmp(name, "variant") == 0) {
        return FREYA_ANNOTATION_TARGET_VARIANT;
    }
    if (strcmp(name, "constant") == 0 ||
        strcmp(name, "const") == 0) {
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
                if (match(parser, FREYA_TOK_LBRACKET)) {
                    skip_newlines(parser);
                    while (!check(parser, FREYA_TOK_RBRACKET) &&
                           !check(parser, FREYA_TOK_EOF)) {
                        const FreyaToken *target =
                            parse_target_token(parser);
                        int bit =
                            target_bit(target_token_name(target));
                        if (bit == 0) {
                            annotation_error(
                                parser, target->span,
                                "unknown annotation target",
                                "targets are function, method, "
                                "type, field, parameter, "
                                "variant, and constant",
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
                        parser, FREYA_TOK_RBRACKET,
                        "']' after the annotation targets");
                } else {
                    const FreyaToken *target =
                        parse_target_token(parser);
                    int bit =
                        target_bit(target_token_name(target));
                    if (bit == 0) {
                        annotation_error(
                            parser, target->span,
                            "unknown annotation target",
                            "targets are function, method, "
                            "type, field, parameter, variant, "
                            "and constant",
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
                        "'true' or 'false' after 'repeatable ='");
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
        const FreyaToken *param_name = freya_parser_expect(
            parser, FREYA_TOK_IDENT, "an annotation parameter name");
        FreyaAnnotationParam param;
        memset(&param, 0, sizeof param);
        param.name = param_name->text;
        param.span = param_name->span;
        freya_parser_expect(parser, FREYA_TOK_COLON,
                            "':' after the annotation parameter");
        param.type_name = freya_parser_expect(
                              parser, FREYA_TOK_IDENT,
                              "an annotation parameter type "
                              "(string, int, float, bool, or name)")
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
    freya_parser_expect(parser, FREYA_TOK_END,
                        "'end' to close the annotation declaration");
    FREYA_VEC_PUSH(parser->arena, &program->annotation_decls,
                   FreyaAnnotationDecl, decl);
}
