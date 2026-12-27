#include "parser/internal.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Type syntax: named, generic, function, tuple, and builtin
   types, plus type argument and trait reference parsing.

   Every parse below also reports the depth of the type tree
   it built (a leaf is 1) through depth_out. The invariant is
   parser->depth at entry + tree depth <= FREYA_MAX_EXPR_DEPTH
   + 1: recursive forms parse children at depth + 1, so their
   own node fits exactly, and the entry check refuses descent
   past the limit before the stack accumulates. Array
   suffixes are the one iterative form that grows the tree,
   so they check the invariant explicitly per suffix; without
   that, integer followed by 20000 [] built a 20000-deep type
   iteratively and the recursive macro-expansion and checker
   type walks overflowed the stack on it. */
static FreyaType *parse_type_depth(Parser *parser, int *depth_out);

/* Array suffixes after any type form: T, T[], T[][]. depth
   carries the base type's tree depth in and the suffixed
   type's depth out. Past the total-depth invariant the
   suffixes are refused with one diagnostic and consumed
   iteratively, so recovery stays in sync and the tree the
   later walks see stays bounded. */
static FreyaType *parse_array_suffix(Parser *parser,
                                     FreyaType *type, int *depth) {
    while (check(parser, FREYA_TOK_LBRACKET)) {
        FreyaSpan span = advance(parser)->span;
        if (parser->depth + *depth > FREYA_MAX_EXPR_DEPTH) {
            freya_parser_error_at(parser, span,
                                  FREYA_DIAG_PARSE_TOO_DEEP,
                                  "type is nested too deeply");
            for (;;) {
                if (check(parser, FREYA_TOK_RBRACKET)) {
                    advance(parser);
                }
                if (!check(parser, FREYA_TOK_LBRACKET)) {
                    break;
                }
                advance(parser);
            }
            return type;
        }
        freya_parser_expect(parser, FREYA_TOK_RBRACKET,
                            "']' after '[' in array type");
        type = freya_parser_make_array_type(parser, type, span);
        (*depth)++;
    }
    return type;
}

/* The function type Function(A, B) returns C, after the name.
   The return type is a full type, so Function(integer) returns
   integer[] is an array and an array of functions is
   parenthesized: (Function(integer) returns integer)[]. */
static FreyaType *parse_function_type(Parser *parser,
                                      FreyaSpan span,
                                      int *depth_out) {
    FreyaType *type =
        freya_parser_new_type(parser, FREYA_TYPE_FUNCTION, span);
    int deepest = 0;
    freya_parser_expect(parser, FREYA_TOK_LPAREN,
                        "'(' after Function in a function type");
    skip_newlines(parser);
    if (!check(parser, FREYA_TOK_RPAREN)) {
        for (;;) {
            FreyaType *param;
            int param_depth;
            parser->depth++;
            param = parse_type_depth(parser, &param_depth);
            parser->depth--;
            if (param_depth > deepest) {
                deepest = param_depth;
            }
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
    freya_parser_expect_word(parser, "returns",
                             "'returns' before the function return type");
    {
        int return_depth;
        parser->depth++;
        type->return_type = parse_type_depth(parser, &return_depth);
        parser->depth--;
        if (return_depth > deepest) {
            deepest = return_depth;
        }
    }
    *depth_out = deepest + 1;
    return parse_array_suffix(parser, type, depth_out);
}

/* 'Function' is reserved in type position: it names the
   function type and nothing else, so a bare or generic use is
   diagnosed instead of resolving to a user type. Generic
   arguments are consumed so recovery does not cascade. */
static FreyaType *error_reserved_function(Parser *parser,
                                          FreyaSpan span,
                                          int *depth_out) {
    freya_parser_error_ex(
        parser, span, FREYA_DIAG_PARSE_INVALID_DECLARATION,
        "reserved type name 'Function'",
        "write the function type with its parameter and return "
        "types, as in 'Function(integer) returns integer', and name a user "
        "type something else",
        "'Function' is reserved for the function type "
        "Function(A) returns B and cannot name another type");
    while ((check(parser, FREYA_TOK_COLONCOLON) ||
            check(parser, FREYA_TOK_DOT)) &&
           peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
        advance(parser); /* :: or . */
        advance(parser); /* qualified name */
    }
    if (match(parser, FREYA_TOK_LT)) {
        skip_newlines(parser);
        for (;;) {
            int arg_depth;
            parser->depth++;
            (void)parse_type_depth(parser, &arg_depth);
            parser->depth--;
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) break;
            skip_newlines(parser);
        }
        skip_newlines(parser);
        freya_parser_expect_gt(parser);
    }
    *depth_out = 1;
    return parse_array_suffix(
        parser,
        freya_parser_new_type(parser, FREYA_TYPE_ERROR, span),
        depth_out);
}

static FreyaType *parse_type_depth(Parser *parser, int *depth_out) {
    const FreyaToken *name;
    /* Entry check, before any recursive descent: parenthesized
       types, function return types, and generic arguments
       recurse once per nesting level and reach a named leaf
       only at the very end, so the leaf check below alone lets
       tens of thousands of frames accumulate first. Returning
       an error type without consuming unwinds the bounded
       frames; recovery then synchronizes on the remaining
       tokens. */
    if (parser->depth > FREYA_MAX_EXPR_DEPTH) {
        freya_parser_error_at(parser, peek(parser)->span,
                              FREYA_DIAG_PARSE_TOO_DEEP,
                              "type is nested too deeply");
        *depth_out = 1;
        return freya_parser_new_type(parser, FREYA_TYPE_ERROR,
                                     peek(parser)->span);
    }
    *depth_out = 1;
    if (freya_parser_at_macro_invocation(parser)) {
        /* Macro invocation in type position: name!(...) expands
           to a type before checking. An array suffix may follow
           the invocation, as after any other type. */
        const FreyaToken *first = advance(parser);
        FreyaType *type = freya_parser_new_type(parser, FREYA_TYPE_MACRO,
                                   first->span);
        FreyaQualifiedName qualified;
        size_t count;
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
        type->macro_module_alias = freya_parser_qualified_join(
            parser, &qualified, count - 1);
        type->macro_name =
            freya_parser_qualified_segment(&qualified, count - 1);
        freya_parser_expect(parser, FREYA_TOK_BANG, "'!' in a macro invocation");
        type->macro_tokens = freya_parser_collect_delimited(
            parser, &type->macro_token_count, first->span);
        return parse_array_suffix(parser, type, depth_out);
    }
    if (check(parser, FREYA_TOK_LPAREN)) {
        FreyaType *type;
        FreyaSpan span = advance(parser)->span;
        int deepest;
        skip_newlines(parser);
        parser->depth++;
        type = parse_type_depth(parser, &deepest);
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
                int elem_depth;
                parser->depth++;
                elem = parse_type_depth(parser, &elem_depth);
                parser->depth--;
                if (elem_depth > deepest) {
                    deepest = elem_depth;
                }
                FREYA_VEC_PUSH(parser->arena, &tuple->params, FreyaType *,
                               elem);
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_COMMA)) break;
                skip_newlines(parser);
            }
            type = tuple;
            deepest++;
        }
        skip_newlines(parser);
        freya_parser_expect(parser, FREYA_TOK_RPAREN, "')' after parenthesized type");
        *depth_out = deepest;
        return parse_array_suffix(parser, type, depth_out);
    }
    if (check(parser, FREYA_TOK_IDENT) &&
        strcmp(peek(parser)->text, "Function") == 0) {
        FreyaSpan span = advance(parser)->span;
        if (check(parser, FREYA_TOK_LPAREN)) {
            return parse_function_type(parser, span, depth_out);
        }
        return error_reserved_function(parser, span, depth_out);
    }
    if ((check(parser, FREYA_TOK_MUTABLE) &&
         freya_parser_at_reference(parser, 1)) ||
        (freya_parser_at_reference(parser, 0) &&
         (peek_at(parser, 1)->kind == FREYA_TOK_IDENT ||
          peek_at(parser, 1)->kind == FREYA_TOK_LPAREN))) {
        /* reference is a binding property, not a type:
           Option<reference Node> and reference Node[] have no
           meaning. A type named reference still parses when no
           second type follows. */
        FreyaSpan span = peek(parser)->span;
        freya_parser_error_ex(
            parser, span, FREYA_DIAG_PARSE_INVALID_DECLARATION,
            "'reference' is not a type",
            "put 'reference' on the binding or field, as in "
            "'reference variable name: type = place' or 'public "
            "reference name: type'",
            "'reference' is a binding property, not a type; it "
            "cannot appear inside a type");
        if (check(parser, FREYA_TOK_MUTABLE)) {
            advance(parser); /* mutable */
        }
        advance(parser); /* reference */
        return parse_type_depth(parser, depth_out);
    }
    if (check(parser, FREYA_TOK_IDENT) &&
        strcmp(peek(parser)->text, "dynamic") == 0 &&
        peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
        /* Trait object type: dynamic Trait, dynamic module::Trait<args>.
           dynamic is contextual in type position, so a type named dynamic
           still parses when no trait name follows. */
        FreyaSpan span = advance(parser)->span; /* dynamic */
        const FreyaToken *trait = advance(parser);
        FreyaType *type = freya_parser_new_type(parser, FREYA_TYPE_DYNAMIC, span);
        FreyaQualifiedName qualified;
        size_t count;
        freya_parser_qualified_init(&qualified);
        freya_parser_qualified_push(parser, &qualified, trait->text);
        while ((check(parser, FREYA_TOK_COLONCOLON) ||
                check(parser, FREYA_TOK_DOT)) &&
               peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
            int dotted = check(parser, FREYA_TOK_DOT);
            const FreyaToken *member;
            advance(parser); /* :: or . */
            member = advance(parser);
            if (dotted &&
                strcmp(member->text, "Function") != 0) {
                freya_parser_error_module_dot(
                    parser, span,
                    freya_parser_qualified_segment(
                        &qualified,
                        freya_parser_qualified_count(&qualified) -
                            1),
                    member->text);
            }
            freya_parser_qualified_push(parser, &qualified,
                                        member->text);
            trait = member;
        }
        count = freya_parser_qualified_count(&qualified);
        type->module_alias = freya_parser_qualified_join(
            parser, &qualified, count - 1);
        type->struct_name =
            freya_parser_qualified_segment(&qualified, count - 1);
        if (strcmp(type->struct_name, "Function") == 0) {
            return error_reserved_function(parser, trait->span,
                                           depth_out);
        }
        if (match(parser, FREYA_TOK_LT)) {
            int deepest = 0;
            skip_newlines(parser);
            for (;;) {
                FreyaType *arg;
                int arg_depth;
                parser->depth++;
                arg = parse_type_depth(parser, &arg_depth);
                parser->depth--;
                if (arg_depth > deepest) {
                    deepest = arg_depth;
                }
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
            *depth_out = deepest + 1;
        }
        return parse_array_suffix(parser, type, depth_out);
    }
    name = freya_parser_expect(parser, FREYA_TOK_IDENT, "a type name");
    FreyaType *type = NULL;
    FreyaTypeKind elem_kind;
    if (check(parser, FREYA_TOK_COLONCOLON) ||
        check(parser, FREYA_TOK_DOT)) {
        /* A qualified type: alias::Type or the full path
           std::build::Builder. The qualifier is every segment
           before the type name. Segments collect in written
           order and the qualifier joins once at the end, so a
           chain of any length costs linear time and memory;
           joining per segment copied the growing prefix each
           time and retained every intermediate. */
        FreyaQualifiedName qualified;
        const FreyaToken *member = name;
        size_t count;
        freya_parser_qualified_init(&qualified);
        freya_parser_qualified_push(parser, &qualified, name->text);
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
                /* The diagnostic names the whole qualifier so
                   far. Building it per dotted segment would
                   reintroduce the quadratic copy, but the
                   diagnostic cap bounds how many are ever
                   emitted; past the cap the prefix is not
                   built at all. */
                const char *qualifier =
                    parser->error_count >= FREYA_PARSER_MAX_ERRORS
                        ? freya_parser_qualified_segment(
                              &qualified,
                              freya_parser_qualified_count(
                                  &qualified) -
                                  1)
                        : freya_parser_qualified_join(
                              parser, &qualified,
                              freya_parser_qualified_count(
                                  &qualified));
                freya_parser_error_module_dot(parser, name->span,
                                              qualifier,
                                              member->text);
            }
            if (strcmp(member->text, "Function") == 0 &&
                !check(parser, FREYA_TOK_COLONCOLON) &&
                !check(parser, FREYA_TOK_DOT)) {
                return error_reserved_function(parser, member->span,
                                               depth_out);
            }
            freya_parser_qualified_push(parser, &qualified,
                                        member->text);
        }
        count = freya_parser_qualified_count(&qualified);
        type = freya_parser_new_type(parser, FREYA_TYPE_STRUCT, name->span);
        if (member->text == NULL) {
            /* Malformed tail: every written segment is part of
               the qualifier and there is no type name. */
            type->module_alias =
                freya_parser_qualified_join(parser, &qualified, count);
            type->struct_name = NULL;
        } else {
            type->module_alias = freya_parser_qualified_join(
                parser, &qualified, count - 1);
            type->struct_name = member->text;
        }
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
        {
            int deepest = 0;
            for (;;) {
                FreyaType *arg;
                int arg_depth;
                parser->depth++;
                arg = parse_type_depth(parser, &arg_depth);
                parser->depth--;
                if (arg_depth > deepest) {
                    deepest = arg_depth;
                }
                FREYA_VEC_PUSH(parser->arena, &collection->type_args,
                               FreyaType *, arg);
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_COMMA)) break;
                skip_newlines(parser);
            }
            *depth_out = deepest + 1;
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
        {
            int elem_depth;
            parser->depth++;
            iterator->elem = parse_type_depth(parser, &elem_depth);
            parser->depth--;
            *depth_out = elem_depth + 1;
        }
        skip_newlines(parser);
        freya_parser_expect_gt(parser);
        type = iterator;
    } else if (check(parser, FREYA_TOK_LT)) {
        int deepest = 0;
        advance(parser);
        skip_newlines(parser);
        for (;;) {
            FreyaType *arg;
            int arg_depth;
            parser->depth++;
            arg = parse_type_depth(parser, &arg_depth);
            parser->depth--;
            if (arg_depth > deepest) {
                deepest = arg_depth;
            }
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
        *depth_out = deepest + 1;
    }
    return parse_array_suffix(parser, type, depth_out);
}

FreyaType *freya_parser_parse_type(Parser *parser) {
    int depth;
    return parse_type_depth(parser, &depth);
}

/* Speculatively parses <type, ...> at the current '<'. Commits only
   when a call or collection literal follows, so that a < b > c remains a
   comparison. On failure the parser state is restored. */
int freya_parser_try_parse_type_args(Parser *parser, FreyaVec *out) {
    size_t saved_pos = parser->pos;
    FreyaDiagMark saved_diags = freya_diag_mark(parser->diags);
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
        freya_diag_rollback(parser->arena, parser->diags, saved_diags);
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
        freya_diag_rollback(parser->arena, parser->diags, saved_diags);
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
   parameter bounds and trait implement headers. */
void freya_parser_parse_trait_ref(Parser *parser, FreyaBound *bound) {
    const FreyaToken *name =
        freya_parser_expect(parser, FREYA_TOK_IDENT, "a trait name");
    FreyaQualifiedName qualified;
    size_t count;
    memset(bound, 0, sizeof *bound);
    bound->span = name->span;
    freya_vec_init(&bound->type_args, sizeof(FreyaType *));
    freya_parser_qualified_init(&qualified);
    freya_parser_qualified_push(parser, &qualified, name->text);
    while ((check(parser, FREYA_TOK_COLONCOLON) ||
            check(parser, FREYA_TOK_DOT)) &&
           peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
        const FreyaToken *member;
        int dotted = check(parser, FREYA_TOK_DOT);
        advance(parser); /* :: or . */
        member = advance(parser);
        if (dotted) {
            freya_parser_error_module_dot(
                parser, name->span,
                freya_parser_qualified_segment(
                    &qualified,
                    freya_parser_qualified_count(&qualified) - 1),
                member->text);
        }
        freya_parser_qualified_push(parser, &qualified,
                                    member->text);
    }
    count = freya_parser_qualified_count(&qualified);
    bound->module_alias =
        freya_parser_qualified_join(parser, &qualified, count - 1);
    bound->trait_name =
        freya_parser_qualified_segment(&qualified, count - 1);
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

/* One bound expression leaf: a trait reference, a builtin
   type naming a closed-set member, or a parenthesized bound
   expression. A capitalized name is read as a trait here;
   the checker reclassifies it as a closed-set member when
   it names a struct or enum type instead. */
static FreyaBoundExpr *parse_bound_expr(Parser *parser);

static FreyaBoundExpr *new_bound_expr(Parser *parser,
                                      FreyaBoundExprKind kind,
                                      FreyaSpan span) {
    FreyaBoundExpr *expr = (FreyaBoundExpr *)freya_arena_alloc(
        parser->arena, sizeof *expr);
    memset(expr, 0, sizeof *expr);
    expr->kind = kind;
    expr->span = span;
    freya_vec_init(&expr->bound.type_args, sizeof(FreyaType *));
    return expr;
}

static FreyaBoundExpr *parse_bound_atom(Parser *parser) {
    if (check(parser, FREYA_TOK_LPAREN)) {
        FreyaSpan span = advance(parser)->span;
        FreyaBoundExpr *inner;
        skip_newlines(parser);
        parser->depth++;
        inner = parse_bound_expr(parser);
        parser->depth--;
        skip_newlines(parser);
        freya_parser_expect(parser, FREYA_TOK_RPAREN,
                            "')' after the bound expression");
        inner->span = span;
        return inner;
    }
    {
        FreyaBound bound;
        FreyaTypeKind builtin;
        freya_parser_parse_trait_ref(parser, &bound);
        if (bound.module_alias == NULL &&
            bound.type_args.count == 0 &&
            freya_parser_builtin_type_kind(bound.trait_name,
                                           &builtin)) {
            FreyaBoundExpr *expr = new_bound_expr(
                parser, FREYA_BOUND_EXPR_TYPE, bound.span);
            expr->type = freya_parser_new_type(parser, builtin,
                                               bound.span);
            return expr;
        }
        {
            FreyaBoundExpr *expr = new_bound_expr(
                parser, FREYA_BOUND_EXPR_TRAIT, bound.span);
            expr->bound = bound;
            return expr;
        }
    }
}

/* A bound expression is a chain of atoms joined by one
   operator, and or or. Mixing the two without parentheses
   is an error: (Show and Eq) or Clone states the grouping
   explicitly. */
static FreyaBoundExpr *parse_bound_expr(Parser *parser) {
    FreyaBoundExpr *left;
    int op = 0; /* FREYA_TOK_AND or FREYA_TOK_OR once seen */
    if (parser->depth > FREYA_MAX_EXPR_DEPTH) {
        freya_parser_error_at(parser, peek(parser)->span,
                              FREYA_DIAG_PARSE_TOO_DEEP,
                              "bound expression is nested too deeply");
        return new_bound_expr(parser, FREYA_BOUND_EXPR_TYPE,
                              peek(parser)->span);
    }
    left = parse_bound_atom(parser);
    for (;;) {
        FreyaSpan span;
        FreyaBoundExpr *right;
        FreyaBoundExpr *joined;
        skip_newlines(parser);
        if (!check(parser, FREYA_TOK_AND) &&
            !check(parser, FREYA_TOK_OR)) {
            return left;
        }
        span = peek(parser)->span;
        if (op != 0 && peek(parser)->kind != (FreyaTokenKind)op) {
            freya_parser_error_ex(
                parser, span, FREYA_DIAG_PARSE_INVALID_DECLARATION,
                "mixed 'and' and 'or' in a bound",
                "parenthesize the grouping, as in "
                "'(Show and Eq) or Clone'",
                "a bound mixing 'and' and 'or' needs explicit "
                "parentheses");
        }
        op = peek(parser)->kind;
        advance(parser); /* and / or */
        skip_newlines(parser);
        right = parse_bound_atom(parser);
        joined = new_bound_expr(
            parser,
            op == FREYA_TOK_AND ? FREYA_BOUND_EXPR_AND
                                : FREYA_BOUND_EXPR_OR,
            span);
        joined->left = left;
        joined->right = right;
        left = joined;
    }
}

static int bound_is_any_type(const FreyaBound *bound) {
    return bound->trait_name != NULL &&
           strcmp(bound->trait_name, "AnyType") == 0 &&
           bound->module_alias != NULL &&
           (strcmp(bound->module_alias, "typing") == 0 ||
            strcmp(bound->module_alias, "std::typing") == 0);
}

static int bounds_contain(const FreyaVec *bounds,
                          const FreyaBound *bound) {
    size_t i;
    for (i = 0; i < bounds->count; i++) {
        const FreyaBound *other =
            (const FreyaBound *)freya_vec_get(bounds, i);
        if (other->trait_name != NULL &&
            bound->trait_name != NULL &&
            strcmp(other->trait_name, bound->trait_name) == 0 &&
            ((other->module_alias == NULL &&
              bound->module_alias == NULL) ||
             (other->module_alias != NULL &&
              bound->module_alias != NULL &&
              strcmp(other->module_alias, bound->module_alias) ==
                  0))) {
            return 1;
        }
    }
    return 0;
}

/* The trait bounds an expression guarantees on every
   alternative: and unions, or intersects. Closed-set
   members and AnyType guarantee no trait. */
static void guaranteed_bounds(Parser *parser,
                              const FreyaBoundExpr *expr,
                              FreyaVec *out) {
    freya_vec_init(out, sizeof(FreyaBound));
    if (expr == NULL) {
        return;
    }
    switch (expr->kind) {
    case FREYA_BOUND_EXPR_TRAIT:
        if (!bound_is_any_type(&expr->bound)) {
            FREYA_VEC_PUSH(parser->arena, out, FreyaBound,
                           expr->bound);
        }
        break;
    case FREYA_BOUND_EXPR_TYPE:
        break;
    case FREYA_BOUND_EXPR_AND: {
        FreyaVec right;
        size_t i;
        guaranteed_bounds(parser, expr->left, out);
        guaranteed_bounds(parser, expr->right, &right);
        for (i = 0; i < right.count; i++) {
            const FreyaBound *bound =
                (const FreyaBound *)freya_vec_get(&right, i);
            if (!bounds_contain(out, bound)) {
                FREYA_VEC_PUSH(parser->arena, out, FreyaBound,
                               *bound);
            }
        }
        break;
    }
    case FREYA_BOUND_EXPR_OR: {
        FreyaVec left;
        FreyaVec right;
        size_t i;
        guaranteed_bounds(parser, expr->left, &left);
        guaranteed_bounds(parser, expr->right, &right);
        for (i = 0; i < left.count; i++) {
            const FreyaBound *bound =
                (const FreyaBound *)freya_vec_get(&left, i);
            if (bounds_contain(&right, bound)) {
                FREYA_VEC_PUSH(parser->arena, out, FreyaBound,
                               *bound);
            }
        }
        break;
    }
    }
}

void freya_parser_parse_where_clause(Parser *parser, FreyaVec *out,
                                     int is_generic, FreyaSpan span,
                                     const char *what) {
    freya_vec_init(out, sizeof(FreyaTypeParam));
    if (!at_word(parser, 0, "where")) {
        if (is_generic) {
            char message[192];
            snprintf(message, sizeof message,
                     "a generic %s must declare at least one "
                     "type parameter in a where clause",
                     what);
            freya_parser_error_ex(
                parser, span, FREYA_DIAG_PARSE_INVALID_DECLARATION,
                "'generic' without type parameters",
                "declare the parameters in a where clause, as "
                "in 'where T: typing::AnyType', or drop "
                "'generic'",
                message);
        }
        return;
    }
    if (!is_generic) {
        char message[192];
        snprintf(message, sizeof message,
                 "a %s declaring type parameters must be "
                 "marked 'generic'",
                 what);
        freya_parser_error_ex(
            parser, peek(parser)->span,
            FREYA_DIAG_PARSE_INVALID_DECLARATION,
            "type parameters without 'generic'",
            "write 'generic' before the declaration, as in "
            "'private generic function'",
            message);
    }
    advance(parser); /* where */
    skip_newlines(parser);
    for (;;) {
        const FreyaToken *name = freya_parser_expect(
            parser, FREYA_TOK_IDENT, "a type parameter name");
        FreyaTypeParam param;
        memset(&param, 0, sizeof param);
        param.name = name->text;
        param.span = name->span;
        freya_parser_expect(parser, FREYA_TOK_COLON,
                            "':' and a bound after the type "
                            "parameter name");
        skip_newlines(parser);
        param.bound_expr = parse_bound_expr(parser);
        guaranteed_bounds(parser, param.bound_expr, &param.bounds);
        FREYA_VEC_PUSH(parser->arena, out, FreyaTypeParam, param);
        skip_newlines(parser);
        if (!match(parser, FREYA_TOK_COMMA)) {
            break;
        }
        skip_newlines(parser);
    }
}




