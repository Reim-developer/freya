#include "parser/internal.h"

#include <ctype.h>
#include <string.h>

/* Concise classes and the concise declaration dispatch
   and file header. */

/* Bare field names in a concise method body read as
   self.field, unless a parameter or lambda parameter shadows
   the name. */
static void rewrite_fields(Parser *parser, FreyaExpr *expr,
                           const FreyaStructDecl *decl,
                           FreyaVec *shadowed) {
    size_t i;
    if (expr == NULL) {
        return;
    }
    if (expr->kind == FREYA_EXPR_NAME && expr->text != NULL) {
        int shadow = 0;
        for (i = 0; i < shadowed->count; i++) {
            if (strcmp(expr->text, *(const char **)freya_vec_get(
                                       shadowed, i)) == 0) {
                shadow = 1;
            }
        }
        if (!shadow) {
            for (i = 0; i < decl->fields.count; i++) {
                const FreyaStructField *field =
                    (const FreyaStructField *)freya_vec_get(
                        &decl->fields, i);
                if (strcmp(expr->text, field->name) == 0) {
                    FreyaExpr *self =
                        freya_parser_make_name_expr(parser, "self", expr->span);
                    expr->kind = FREYA_EXPR_FIELD;
                    expr->left = self;
                    return;
                }
            }
        }
        return;
    }
    rewrite_fields(parser, expr->left, decl, shadowed);
    rewrite_fields(parser, expr->right, decl, shadowed);
    for (i = 0; i < expr->args.count; i++) {
        rewrite_fields(parser,
                       *(FreyaExpr **)freya_vec_get(&expr->args, i),
                       decl, shadowed);
    }
    for (i = 0; i < expr->fields.count; i++) {
        rewrite_fields(parser,
                       ((FreyaFieldInit *)freya_vec_get(
                            &expr->fields, i))
                           ->value,
                       decl, shadowed);
    }
    for (i = 0; i < expr->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&expr->arms, i);
        rewrite_fields(parser, arm->guard, decl, shadowed);
        rewrite_fields(parser, arm->value, decl, shadowed);
    }
    if (expr->kind == FREYA_EXPR_LAMBDA && expr->lambda != NULL) {
        size_t mark = shadowed->count;
        for (i = 0; i < expr->lambda->params.count; i++) {
            FreyaParam *param = (FreyaParam *)freya_vec_get(
                &expr->lambda->params, i);
            FREYA_VEC_PUSH(parser->arena, shadowed, const char *,
                           param->name);
        }
        for (i = 0; i < expr->lambda->body.count; i++) {
            FreyaStmt *stmt = *(FreyaStmt **)freya_vec_get(
                &expr->lambda->body, i);
            rewrite_fields(parser, stmt->expr, decl, shadowed);
        }
        shadowed->count = mark;
    }
}

/* Point = class x: int | y: int, with an optional method
   block. Fields are public, the constructor takes every field
   in order, and methods are equations with implicit self. */
static void parse_concise_class(Parser *parser,
                                FreyaProgram *program,
                                const FreyaToken *name, int is_pub) {
    FreyaStructDecl decl;
    FreyaImplDecl impl;
    FreyaFunction constructor;
    size_t i;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text;
    decl.span = name->span;
    decl.is_pub = is_pub;
    decl.is_class = 1;
    freya_vec_init(&decl.type_params, sizeof(FreyaTypeParam));
    freya_vec_init(&decl.fields, sizeof(FreyaStructField));
    advance(parser); /* class */
    for (;;) {
        const FreyaToken *field_name =
            freya_parser_expect(parser, FREYA_TOK_IDENT,
                                "a field name in the concise "
                                "class declaration");
        FreyaStructField field;
        memset(&field, 0, sizeof field);
        freya_parser_expect(parser, FREYA_TOK_COLON,
                            "':' after the field name");
        field.name = field_name->text;
        field.span = field_name->span;
        field.type = freya_parser_parse_type(parser);
        field.is_pub = 1;
        FREYA_VEC_PUSH(parser->arena, &decl.fields,
                       FreyaStructField, field);
        if (!match(parser, FREYA_TOK_PIPE)) {
            break;
        }
        skip_newlines(parser);
    }
    memset(&impl, 0, sizeof impl);
    impl.span = name->span;
    impl.is_class_body = 1;
    freya_vec_init(&impl.type_params, sizeof(FreyaTypeParam));
    freya_vec_init(&impl.trait_args, sizeof(FreyaType *));
    freya_vec_init(&impl.methods, sizeof(FreyaFunction));
    impl.receiver = freya_parser_make_named_type(parser, decl.name, name->span);
    freya_parser_init_function(&constructor, "new", name->span);
    constructor.is_pub = 1;
    constructor.return_inferred = 0;
    constructor.return_type =
        freya_parser_make_named_type(parser, decl.name, name->span);
    constructor.is_class_member = 1;
    constructor.is_static = 1;
    constructor.is_constructor = 1;
    for (i = 0; i < decl.fields.count; i++) {
        const FreyaStructField *field =
            (const FreyaStructField *)freya_vec_get(&decl.fields, i);
        FreyaParam param;
        memset(&param, 0, sizeof param);
        param.name = field->name;
        param.span = field->span;
        param.type = field->type;
        FREYA_VEC_PUSH(parser->arena, &constructor.params,
                       FreyaParam, param);
    }
    FREYA_VEC_PUSH(parser->arena, &impl.methods, FreyaFunction,
                   constructor);
    if (match(parser, FREYA_TOK_COLON)) {
        skip_newlines(parser);
        while (!check(parser, FREYA_TOK_END) &&
               !check(parser, FREYA_TOK_EOF)) {
            const FreyaToken *method_name =
                freya_parser_expect(parser, FREYA_TOK_IDENT,
                                    "a method name in the "
                                    "concise class body");
            FreyaFunction method;
            FreyaParam self_param;
            FreyaVec guards;
            FreyaVec bodies;
            FreyaExpr *body;
            FreyaStmt *stmt;
            FreyaVec shadowed;
            freya_parser_init_function(&method, method_name->text,
                                       method_name->span);
            method.is_pub = 1;
            method.return_inferred = 1;
            method.return_type = freya_parser_new_type(
                parser, FREYA_TYPE_ERROR, method_name->span);
            method.is_class_member = 1;
            memset(&self_param, 0, sizeof self_param);
            self_param.name = "self";
            self_param.span = method_name->span;
            self_param.type =
                freya_parser_make_named_type(parser, decl.name, method_name->span);
            FREYA_VEC_PUSH(parser->arena, &method.params,
                           FreyaParam, self_param);
            parser->no_application++;
            while (!check(parser, FREYA_TOK_ASSIGN) &&
                   !check(parser, FREYA_TOK_NEWLINE) &&
                   !check(parser, FREYA_TOK_EOF)) {
                const FreyaToken *param_name =
                    freya_parser_expect(parser, FREYA_TOK_IDENT,
                                        "a method parameter name");
                FreyaParam param;
                memset(&param, 0, sizeof param);
                param.name = param_name->text;
                param.span = param_name->span;
                param.is_inferred = 1;
                if (match(parser, FREYA_TOK_COLON)) {
                    param.type = freya_parser_parse_type(parser);
                    param.is_inferred = 0;
                }
                FREYA_VEC_PUSH(parser->arena, &method.params,
                               FreyaParam, param);
            }
            parser->no_application--;
            freya_parser_expect(parser, FREYA_TOK_ASSIGN,
                                "'=' before the method body");
            skip_newlines(parser);
            parser->depth++;
            body = freya_parser_parse_expr(parser);
            parser->depth--;
            freya_vec_init(&shadowed, sizeof(const char *));
            for (i = 0; i < method.params.count; i++) {
                FreyaParam *param = (FreyaParam *)freya_vec_get(
                    &method.params, i);
                FREYA_VEC_PUSH(parser->arena, &shadowed,
                               const char *, param->name);
            }
            rewrite_fields(parser, body, &decl, &shadowed);
            freya_vec_init(&guards, sizeof(FreyaExpr *));
            freya_vec_init(&bodies, sizeof(FreyaExpr *));
            FREYA_VEC_PUSH(parser->arena, &bodies, FreyaExpr *,
                           body);
            for (i = 1; i < method.params.count; i++) {
                FreyaParam *param = (FreyaParam *)freya_vec_get(
                    &method.params, i);
                if (param->type == NULL) {
                    param->type = freya_parser_concise_infer_from_uses(
                        parser, param->name, &guards, &bodies,
                        method_name->span);
                }
            }
            if (method.params.count == 1) {
                method.is_property = 1;
            }
            stmt = freya_parser_new_stmt(parser, FREYA_STMT_RETURN,
                                         method_name->span);
            stmt->expr = body;
            FREYA_VEC_PUSH(parser->arena, &method.body, FreyaStmt *,
                           stmt);
            FREYA_VEC_PUSH(parser->arena, &impl.methods,
                           FreyaFunction, method);
            skip_newlines(parser);
            if (parser->suppress) {
                freya_parser_synchronize_member(parser);
            }
        }
        freya_parser_expect(parser, FREYA_TOK_END,
                            "'end' to close the concise class");
    }
    for (i = 0; i < impl.methods.count; i++) {
        FreyaFunction *method =
            (FreyaFunction *)freya_vec_get(&impl.methods, i);
        if (method->is_constructor) {
            freya_parser_finish_constructor(parser, method, &decl);
        }
    }
    FREYA_VEC_PUSH(parser->arena, &program->structs,
                   FreyaStructDecl, decl);
    FREYA_VEC_PUSH(parser->arena, &program->impls, FreyaImplDecl,
                   impl);
}

void freya_parser_parse_concise_decl(Parser *parser,
                                     FreyaProgram *program,
                                     int is_pub) {
    const FreyaToken *name = peek(parser);
    if (peek_at(parser, 1)->kind == FREYA_TOK_ASSIGN &&
        peek_at(parser, 2)->kind == FREYA_TOK_IDENT &&
        strcmp(peek_at(parser, 2)->text, "class") == 0) {
        advance(parser); /* name */
        advance(parser); /* = */
        parse_concise_class(parser, program, name, is_pub);
        return;
    }
    freya_parser_concise_parse_equations(parser, program, name, is_pub);
}

/* The header must be the first declaration in the file:
   enable: concise; */
int freya_parser_concise_header(Parser *parser) {
    const FreyaToken *enable = peek(parser);
    if (!check(parser, FREYA_TOK_IDENT) ||
        strcmp(enable->text, "enable") != 0 ||
        peek_at(parser, 1)->kind != FREYA_TOK_COLON) {
        return 0;
    }
    advance(parser); /* enable */
    advance(parser); /* : */
    if (!check(parser, FREYA_TOK_IDENT)) {
        freya_parser_error_at(parser, peek(parser)->span,
            FREYA_DIAG_PARSE_EXPECTED,
                              "expected a mode name after "
                              "'enable:'");
        return 1;
    }
    if (strcmp(peek(parser)->text, "concise") != 0) {
        freya_parser_error_at(parser, peek(parser)->span,
            FREYA_DIAG_PARSE_INVALID_DECLARATION,
                              "unknown mode; the only mode is "
                              "'enable: concise;'");
        advance(parser);
    } else {
        advance(parser); /* concise */
        parser->concise = 1;
    }
    freya_parser_expect(parser, FREYA_TOK_SEMICOLON,
                        "';' after 'enable: concise'");
    return 1;
}
