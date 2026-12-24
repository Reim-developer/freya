#include "parser/internal.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Type syntax: named, generic, function, tuple, and builtin
   types, plus type argument and trait reference parsing. */
/* Array suffixes after any type form: T, T[], T[][]. */
static FreyaType *parse_array_suffix(Parser *parser,
                                     FreyaType *type) {
    while (check(parser, FREYA_TOK_LBRACKET)) {
        FreyaSpan span = advance(parser)->span;
        freya_parser_expect(parser, FREYA_TOK_RBRACKET,
                            "']' after '[' in array type");
        type = freya_parser_make_array_type(parser, type, span);
    }
    return type;
}

/* The function type Function(A, B) -> C, after the name. The
   return type is a full type, so Function(int) -> int[] returns
   an array and an array of functions is parenthesized:
   (Function(int) -> int)[]. */
static FreyaType *parse_function_type(Parser *parser,
                                      FreyaSpan span) {
    FreyaType *type =
        freya_parser_new_type(parser, FREYA_TYPE_FUNCTION, span);
    freya_parser_expect(parser, FREYA_TOK_LPAREN,
                        "'(' after Function in a function type");
    skip_newlines(parser);
    if (!check(parser, FREYA_TOK_RPAREN)) {
        for (;;) {
            FreyaType *param;
            parser->depth++;
            param = freya_parser_parse_type(parser);
            parser->depth--;
            FREYA_VEC_PUSH(parser->arena, &type->params, FreyaType *,
                           param);
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) break;
            skip_newlines(parser);
        }
    }
    skip_newlines(parser);
    freya_parser_expect(parser, FREYA_TOK_RPAREN,
                        "')' after function parameter types");
    freya_parser_expect(parser, FREYA_TOK_ARROW,
                        "'->' before the function return type");
    parser->depth++;
    type->return_type = freya_parser_parse_type(parser);
    parser->depth--;
    return parse_array_suffix(parser, type);
}

/* 'Function' is reserved in type position: it names the
   function type and nothing else, so a bare or generic use is
   diagnosed instead of resolving to a user type. Generic
   arguments are consumed so recovery does not cascade. */
static FreyaType *error_reserved_function(Parser *parser,
                                          FreyaSpan span) {
    freya_parser_error_ex(
        parser, span, FREYA_DIAG_PARSE_INVALID_DECLARATION,
        "reserved type name 'Function'",
        "write the function type with its parameter and return "
        "types, as in 'Function(int) -> int', and name a user "
        "type something else",
        "'Function' is reserved for the function type "
        "Function(A) -> B and cannot name another type");
    while ((check(parser, FREYA_TOK_COLONCOLON) ||
            check(parser, FREYA_TOK_DOT)) &&
           peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
        advance(parser); /* :: or . */
        advance(parser); /* qualified name */
    }
    if (match(parser, FREYA_TOK_LT)) {
        skip_newlines(parser);
        for (;;) {
            parser->depth++;
            (void)freya_parser_parse_type(parser);
            parser->depth--;
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) break;
            skip_newlines(parser);
        }
        skip_newlines(parser);
        freya_parser_expect_gt(parser);
    }
    return parse_array_suffix(
        parser,
        freya_parser_new_type(parser, FREYA_TYPE_ERROR, span));
}

FreyaType *freya_parser_parse_type(Parser *parser) {
    const FreyaToken *name;
    if (freya_parser_at_macro_invocation(parser)) {
        /* Macro invocation in type position: name!(...) expands
           to a type before checking. An array suffix may follow
           the invocation, as after any other type. */
        const FreyaToken *first = advance(parser);
        FreyaType *type = freya_parser_new_type(parser, FREYA_TYPE_MACRO,
                                   first->span);
        type->macro_name = first->text;
        while ((check(parser, FREYA_TOK_COLONCOLON) ||
                check(parser, FREYA_TOK_DOT)) &&
               peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
            int dotted = check(parser, FREYA_TOK_DOT);
            const FreyaToken *member;
            advance(parser); /* :: or . */
            member = advance(parser);
            if (dotted) {
                freya_parser_error_module_dot(
                    parser, first->span, type->macro_name,
                    member->text);
            }
            type->macro_module_alias =
                type->macro_module_alias == NULL
                    ? type->macro_name
                    : freya_parser_join_qualified(
                          parser, type->macro_module_alias,
                          type->macro_name);
            type->macro_name = member->text;
        }
        freya_parser_expect(parser, FREYA_TOK_BANG, "'!' in a macro invocation");
        type->macro_tokens = freya_parser_collect_delimited(
            parser, &type->macro_token_count, first->span);
        return parse_array_suffix(parser, type);
    }
    if (check(parser, FREYA_TOK_LPAREN)) {
        FreyaType *type;
        FreyaSpan span = advance(parser)->span;
        skip_newlines(parser);
        parser->depth++;
        type = freya_parser_parse_type(parser);
        parser->depth--;
        skip_newlines(parser);
        if (match(parser, FREYA_TOK_COMMA)) {
            /* Tuple type (A, B); a one-element tuple is (A,). */
            FreyaType *tuple = freya_parser_new_type(parser, FREYA_TYPE_TUPLE, span);
            FREYA_VEC_PUSH(parser->arena, &tuple->params, FreyaType *,
                           type);
            skip_newlines(parser);
            while (!check(parser, FREYA_TOK_RPAREN)) {
                FreyaType *elem;
                parser->depth++;
                elem = freya_parser_parse_type(parser);
                parser->depth--;
                FREYA_VEC_PUSH(parser->arena, &tuple->params, FreyaType *,
                               elem);
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_COMMA)) break;
                skip_newlines(parser);
            }
            type = tuple;
        }
        skip_newlines(parser);
        freya_parser_expect(parser, FREYA_TOK_RPAREN, "')' after parenthesized type");
        return parse_array_suffix(parser, type);
    }
    if (check(parser, FREYA_TOK_FN)) {
        /* The removed fn(A) -> B type spelling. Parsing
           continues with the old meaning so the one migration
           diagnostic does not cascade. */
        FreyaSpan span = advance(parser)->span;
        freya_parser_error_ex(
            parser, span, FREYA_DIAG_PARSE_REMOVED_SPELLING,
            "removed 'fn' type spelling",
            "write 'Function(int) -> int' for the function type",
            "the 'fn' function type spelling was removed; the "
            "type is spelled 'Function(A) -> B'");
        return parse_function_type(parser, span);
    }
    if (check(parser, FREYA_TOK_IDENT) &&
        strcmp(peek(parser)->text, "Function") == 0) {
        FreyaSpan span = advance(parser)->span;
        if (check(parser, FREYA_TOK_LPAREN)) {
            return parse_function_type(parser, span);
        }
        return error_reserved_function(parser, span);
    }
    if (check(parser, FREYA_TOK_IDENT) &&
        strcmp(peek(parser)->text, "dyn") == 0 &&
        peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
        /* Trait object type: dyn Trait, dyn module::Trait<args>.
           dyn is contextual in type position, so a type named dyn
           still parses when no trait name follows. */
        FreyaSpan span = advance(parser)->span; /* dyn */
        const FreyaToken *trait = advance(parser);
        FreyaType *type = freya_parser_new_type(parser, FREYA_TYPE_DYN, span);
        type->struct_name = trait->text;
        while ((check(parser, FREYA_TOK_COLONCOLON) ||
                check(parser, FREYA_TOK_DOT)) &&
               peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
            int dotted = check(parser, FREYA_TOK_DOT);
            const FreyaToken *member;
            advance(parser); /* :: or . */
            member = advance(parser);
            if (dotted &&
                strcmp(member->text, "Function") != 0) {
                freya_parser_error_module_dot(parser, span,
                                              type->struct_name,
                                              member->text);
            }
            type->module_alias =
                type->module_alias == NULL
                    ? type->struct_name
                    : freya_parser_join_qualified(
                          parser, type->module_alias,
                          type->struct_name);
            type->struct_name = member->text;
            trait = member;
        }
        if (strcmp(type->struct_name, "Function") == 0) {
            return error_reserved_function(parser, trait->span);
        }
        if (match(parser, FREYA_TOK_LT)) {
            skip_newlines(parser);
            for (;;) {
                FreyaType *arg;
                parser->depth++;
                arg = freya_parser_parse_type(parser);
                parser->depth--;
                FREYA_VEC_PUSH(parser->arena, &type->type_args,
                               FreyaType *, arg);
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_COMMA)) {
                    break;
                }
                skip_newlines(parser);
            }
            skip_newlines(parser);
            freya_parser_expect_gt(parser);
        }
        return parse_array_suffix(parser, type);
    }
    name = freya_parser_expect(parser, FREYA_TOK_IDENT, "a type name");
    FreyaType *type = NULL;
    FreyaTypeKind elem_kind;
    if (parser->depth > FREYA_MAX_EXPR_DEPTH) {
        freya_parser_error_at(parser, name->span,
            FREYA_DIAG_PARSE_TOO_DEEP, "type is nested too deeply");
        return freya_parser_new_type(parser, FREYA_TYPE_ERROR, name->span);
    }
    if (check(parser, FREYA_TOK_COLONCOLON) ||
        check(parser, FREYA_TOK_DOT)) {
        /* A qualified type: alias::Type or the full path
           std::build::Builder. The qualifier is every segment
           before the type name. */
        const char *qualifier = name->text;
        const FreyaToken *member = name;
        while (check(parser, FREYA_TOK_COLONCOLON) ||
               check(parser, FREYA_TOK_DOT)) {
            int dotted = check(parser, FREYA_TOK_DOT);
            advance(parser);
            member = freya_parser_expect(
                parser, FREYA_TOK_IDENT,
                "a type name after the module qualifier");
            if (member->text == NULL) {
                break;
            }
            if (dotted) {
                freya_parser_error_module_dot(parser, name->span,
                                              qualifier,
                                              member->text);
            }
            if (strcmp(member->text, "Function") == 0 &&
                !check(parser, FREYA_TOK_COLONCOLON) &&
                !check(parser, FREYA_TOK_DOT)) {
                return error_reserved_function(parser, member->span);
            }
            if (check(parser, FREYA_TOK_COLONCOLON) ||
                check(parser, FREYA_TOK_DOT)) {
                qualifier = freya_parser_join_qualified(
                    parser, qualifier, member->text);
            }
        }
        type = freya_parser_new_type(parser, FREYA_TYPE_STRUCT, name->span);
        type->module_alias = qualifier;
        type->struct_name = member->text;
    } else if (!check(parser, FREYA_TOK_LT)) {
        FreyaTypeKind builtin;
        if (freya_parser_builtin_type_kind(name->text, &builtin)) {
            type = freya_parser_new_type(parser, builtin, name->span);
        }
        if (type == NULL) {
            type = freya_parser_new_type(parser, FREYA_TYPE_STRUCT, name->span);
            type->struct_name = name->text;
        }
    } else {
        type = freya_parser_new_type(parser, FREYA_TYPE_STRUCT, name->span);
        type->struct_name = name->text;
    }
    if (name->text != NULL &&
        (strcmp(name->text, "Map") == 0 ||
         strcmp(name->text, "Set") == 0) &&
        type->module_alias == NULL && check(parser, FREYA_TOK_LT)) {
        FreyaType *collection = freya_parser_new_type(
            parser,
            strcmp(name->text, "Map") == 0 ? FREYA_TYPE_MAP
                                           : FREYA_TYPE_SET,
            name->span);
        collection->struct_name = name->text;
        advance(parser);
        skip_newlines(parser);
        for (;;) {
            FreyaType *arg;
            parser->depth++;
            arg = freya_parser_parse_type(parser);
            parser->depth--;
            FREYA_VEC_PUSH(parser->arena, &collection->type_args,
                           FreyaType *, arg);
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) break;
            skip_newlines(parser);
        }
        skip_newlines(parser);
        freya_parser_expect_gt(parser);
        type = collection;
    } else if (type->module_alias == NULL &&
               check(parser, FREYA_TOK_LT) &&
               freya_parser_elem_type_kind(name->text, &elem_kind)) {
        FreyaType *iterator =
            freya_parser_new_type(parser, elem_kind, name->span);
        advance(parser);
        skip_newlines(parser);
        parser->depth++;
        iterator->elem = freya_parser_parse_type(parser);
        parser->depth--;
        skip_newlines(parser);
        freya_parser_expect_gt(parser);
        type = iterator;
    } else if (check(parser, FREYA_TOK_LT)) {
        advance(parser);
        skip_newlines(parser);
        for (;;) {
            FreyaType *arg;
            parser->depth++;
            arg = freya_parser_parse_type(parser);
            parser->depth--;
            FREYA_VEC_PUSH(parser->arena, &type->type_args, FreyaType *,
                           arg);
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) {
                break;
            }
            skip_newlines(parser);
        }
        skip_newlines(parser);
        freya_parser_expect_gt(parser);
    }
    return parse_array_suffix(parser, type);
}

/* Speculatively parses <type, ...> at the current '<'. Commits only
   when a call or struct literal follows, so that a < b > c remains a
   comparison. On failure the parser state is restored. */
int freya_parser_try_parse_type_args(Parser *parser, FreyaVec *out) {
    size_t saved_pos = parser->pos;
    size_t saved_diags = parser->diags->items.count;
    int saved_failed = parser->failed;
    int saved_suppress = parser->suppress;
    size_t saved_errors = parser->error_count;
    int saved_pending_gt = parser->pending_gt;
    FreyaVec args;
    freya_vec_init(&args, sizeof(FreyaType *));
    advance(parser); /* < */
    skip_newlines(parser);
    for (;;) {
        FreyaType *arg;
        parser->depth++;
        arg = freya_parser_parse_type(parser);
        parser->depth--;
        FREYA_VEC_PUSH(parser->arena, &args, FreyaType *, arg);
        skip_newlines(parser);
        if (!match(parser, FREYA_TOK_COMMA)) {
            break;
        }
        skip_newlines(parser);
    }
    skip_newlines(parser);
    if (!parser->pending_gt && !check(parser, FREYA_TOK_GT) &&
        !check(parser, FREYA_TOK_SHR)) {
        parser->pos = saved_pos;
        parser->diags->items.count = saved_diags;
        parser->failed = saved_failed;
        parser->suppress = saved_suppress;
        parser->error_count = saved_errors;
        parser->pending_gt = saved_pending_gt;
        return 0;
    }
    freya_parser_expect_gt(parser);
    if (parser->pending_gt ||
        (!check(parser, FREYA_TOK_LPAREN) &&
         !check(parser, FREYA_TOK_LBRACE) &&
         !check(parser, FREYA_TOK_COLONCOLON) &&
         !check(parser, FREYA_TOK_COMMA) &&
         !check(parser, FREYA_TOK_RPAREN) &&
         !check(parser, FREYA_TOK_RBRACE) &&
         !check(parser, FREYA_TOK_RBRACKET) &&
         !check(parser, FREYA_TOK_NEWLINE) &&
         !check(parser, FREYA_TOK_END) &&
         !check(parser, FREYA_TOK_EOF))) {
        parser->pos = saved_pos;
        parser->diags->items.count = saved_diags;
        parser->failed = saved_failed;
        parser->suppress = saved_suppress;
        parser->error_count = saved_errors;
        parser->pending_gt = saved_pending_gt;
        return 0;
    }
    *out = args;
    return 1;
}

/* Parses a trait reference: Name, alias::Name, the full path
   std::iter::Iterator, or Name<type, ...>. Used for type
   parameter bounds and trait impl headers. */
void freya_parser_parse_trait_ref(Parser *parser, FreyaBound *bound) {
    const FreyaToken *name =
        freya_parser_expect(parser, FREYA_TOK_IDENT, "a trait name");
    memset(bound, 0, sizeof *bound);
    bound->span = name->span;
    bound->trait_name = name->text;
    freya_vec_init(&bound->type_args, sizeof(FreyaType *));
    while ((check(parser, FREYA_TOK_COLONCOLON) ||
            check(parser, FREYA_TOK_DOT)) &&
           peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
        const FreyaToken *member;
        int dotted = check(parser, FREYA_TOK_DOT);
        advance(parser); /* :: or . */
        member = advance(parser);
        if (dotted) {
            freya_parser_error_module_dot(parser, name->span,
                                          bound->trait_name,
                                          member->text);
        }
        bound->module_alias =
            bound->module_alias == NULL
                ? bound->trait_name
                : freya_parser_join_qualified(
                      parser, bound->module_alias,
                      bound->trait_name);
        bound->trait_name = member->text;
    }
    if (match(parser, FREYA_TOK_LT)) {
        skip_newlines(parser);
        for (;;) {
            FreyaType *arg;
            parser->depth++;
            arg = freya_parser_parse_type(parser);
            parser->depth--;
            FREYA_VEC_PUSH(parser->arena, &bound->type_args, FreyaType *,
                           arg);
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) {
                break;
            }
            skip_newlines(parser);
        }
        skip_newlines(parser);
        freya_parser_expect_gt(parser);
    }
}

void freya_parser_parse_type_params(Parser *parser, FreyaVec *out) {
    freya_vec_init(out, sizeof(FreyaTypeParam));
    if (!match(parser, FREYA_TOK_LT)) {
        return;
    }
    skip_newlines(parser);
    for (;;) {
        const FreyaToken *name =
            freya_parser_expect(parser, FREYA_TOK_IDENT, "a type parameter name");
        FreyaTypeParam param;
        memset(&param, 0, sizeof param);
        param.name = name->text;
        param.span = name->span;
        freya_vec_init(&param.bounds, sizeof(FreyaBound));
        if (match(parser, FREYA_TOK_COLON)) {
            /* Bounds: T: Show + Iterator<int> */
            skip_newlines(parser);
            for (;;) {
                FreyaBound bound;
                freya_parser_parse_trait_ref(parser, &bound);
                FREYA_VEC_PUSH(parser->arena, &param.bounds, FreyaBound,
                               bound);
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_PLUS)) {
                    break;
                }
                skip_newlines(parser);
            }
        }
        FREYA_VEC_PUSH(parser->arena, out, FreyaTypeParam, param);
        skip_newlines(parser);
        if (!match(parser, FREYA_TOK_COMMA)) {
            break;
        }
        skip_newlines(parser);
    }
    skip_newlines(parser);
    freya_parser_expect_gt(parser);
}




