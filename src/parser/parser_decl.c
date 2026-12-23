#include "parser/internal.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Top-level declarations: functions, structs, enums,
   traits, impls, classes, imports, and builtin
   declarations. */

static void parse_params_variadic(Parser *parser, FreyaVec *params,
                                  int *extern_variadic);

/* Parses '(' parameter, ... ')' into params, which the caller
   initializes. Shared by functions, class constructors, and
   property setters. */
static void parse_params(Parser *parser, FreyaVec *params) {
    parse_params_variadic(parser, params, NULL);
}

/* Parameter list; when extern_variadic is non-NULL, a trailing
   ... parameter is the C variadic marker and sets it. */
static void parse_params_variadic(Parser *parser, FreyaVec *params,
                                  int *extern_variadic) {
    freya_parser_expect(parser, FREYA_TOK_LPAREN, "'(' after the parameter list opener");
    skip_newlines(parser);
    if (!check(parser, FREYA_TOK_RPAREN)) {
        for (;;) {
            if (extern_variadic != NULL &&
                check(parser, FREYA_TOK_ELLIPSIS)) {
                advance(parser);
                *extern_variadic = 1;
                skip_newlines(parser);
                break;
            }
            const FreyaToken *param_name;
            FreyaParam param;
            memset(&param, 0, sizeof param);
            freya_parser_parse_annotations(parser);
            freya_parser_take_annotations(parser,
                                          &param.annotations);
            param.is_mutable =
                freya_parser_parse_mutable_param(parser);
            param_name =
                freya_parser_expect(parser, FREYA_TOK_IDENT, "a parameter name");
            param.name = param_name->text;
            param.span = param_name->span;
            if (check(parser, FREYA_TOK_COMMA) ||
                check(parser, FREYA_TOK_RPAREN) ||
                check(parser, FREYA_TOK_ELLIPSIS) ||
                check(parser, FREYA_TOK_ASSIGN)) {
                param.type = NULL; /* annotation omitted */
                param.annotation_missing = !parser->concise;
                param.is_inferred = parser->concise;
            } else {
                freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the parameter name");
                param.type = freya_parser_parse_type(parser);
            }
            if (match(parser, FREYA_TOK_ELLIPSIS)) {
                param.is_variadic = 1;
            }
            if (match(parser, FREYA_TOK_ASSIGN)) {
                skip_newlines(parser);
                parser->depth++;
                param.default_value = freya_parser_parse_expr(parser);
                parser->depth--;
            }
            FREYA_VEC_PUSH(parser->arena, params, FreyaParam,
                           param);
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) {
                break;
            }
            skip_newlines(parser);
        }
    }
    skip_newlines(parser);
    freya_parser_expect(parser, FREYA_TOK_RPAREN, "')' after the parameters");
}

void freya_parser_parse_function_into(Parser *parser, FreyaVec *out,
                                int is_pub, int allow_signature_only,
                                int is_generator, int is_async,
                                int is_unsafe) {
    FreyaSpan span = advance(parser)->span; /* function */
    const FreyaToken *name =
        freya_parser_expect(parser, FREYA_TOK_IDENT, "a function name");
    FreyaFunction function;
    freya_parser_init_function(&function, name->text, span);
    freya_parser_take_annotations(parser, &function.annotations);
    function.is_pub = is_pub;
    function.is_generator = is_generator;
    function.is_async = is_async;
    function.is_unsafe = is_unsafe;
    freya_parser_parse_type_params(parser, &function.type_params);
    parse_params(parser, &function.params);
    if (check(parser, FREYA_TOK_COLON) ||
        check(parser, FREYA_TOK_NEWLINE) ||
        check(parser, FREYA_TOK_END) ||
        check(parser, FREYA_TOK_EOF)) {
        function.return_type =
            freya_parser_new_type(parser, FREYA_TYPE_ERROR, span);
        if (parser->concise) {
            function.return_inferred = 1;
        } else {
            function.return_annotation_missing = 1;
        }
    } else {
        freya_parser_expect(parser, FREYA_TOK_ARROW, "'->' before the return type");
        function.return_type = freya_parser_parse_type(parser);
    }
    if (allow_signature_only && !check(parser, FREYA_TOK_COLON)) {
        /* Trait method signature without a default body. */
        function.has_body = 0;
    } else {
        freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the return type");
        freya_parser_parse_block(parser, &function.body);
        freya_parser_expect(parser, FREYA_TOK_END, "'end' to close the function");
    }
    FREYA_VEC_PUSH(parser->arena, out, FreyaFunction, function);
}

/* One method declaration: an optional async prefix, then a
   function. An async method returns Future<T> like an async
   function; self is captured by value at the call, so the
   future may outlive the receiver expression and mutations
   of self inside the body do not write back to the caller. */
static int parse_method_into(Parser *parser, FreyaVec *out,
                             int is_pub, int allow_signature_only) {
    int is_async = match(parser, FREYA_TOK_ASYNC);
    if (!check(parser, FREYA_TOK_FUNCTION)) {
        return 0;
    }
    freya_parser_parse_function_into(parser, out, is_pub, allow_signature_only,
                        0, is_async, 0);
    return 1;
}

/* The two bodyless function declarations share one signature
   shape. unsafe extern function name(params) -> type from
   "library" symbol "c_name" is the named unsafe boundary: the
   signature is trusted, never verified against the C library,
   and every call site must be written inside an unsafe
   expression; the library is loaded lazily at the first call.
   host function name(params) -> type is the safe host
   boundary: the host program supplies the implementation by
   registering a callback under the declared name, values cross
   as checked embedding trees, and calls need no unsafe. host
   is contextual, like class and repr, so it stays an ordinary
   identifier everywhere else. */
void freya_parser_parse_bodyless_function(Parser *parser,
                                    FreyaProgram *program,
                                    int is_pub, int is_host) {
    FreyaSpan span = advance(parser)->span; /* unsafe or host */
    const FreyaToken *name;
    FreyaFunction function;
    if (is_host) {
        freya_parser_expect(parser, FREYA_TOK_FUNCTION,
               "'function' after 'host'");
    } else {
        freya_parser_expect(parser, FREYA_TOK_EXTERN,
                            "'extern' after 'unsafe'");
        freya_parser_expect(parser, FREYA_TOK_FUNCTION,
               "'function' after 'unsafe extern'");
    }
    name = freya_parser_expect(parser, FREYA_TOK_IDENT,
                               "a function name");
    freya_parser_init_function(&function, name->text, span);
    freya_parser_take_annotations(parser, &function.annotations);
    function.is_pub = is_pub;
    function.is_extern = !is_host;
    function.is_host = is_host;
    if (is_host) {
        function.host_name = name->text;
        /* Assigned by the checker, after every synthesized
           host declaration, so a source declaration never
           selects a callback registered for another name. */
        function.host_index = (size_t)-1;
    }
    function.has_body = 0;
    if (is_host) {
        /* Parsed so the checker can name the restriction: a
           host signature is one concrete callback signature. */
        freya_parser_parse_type_params(parser,
                                       &function.type_params);
        parse_params(parser, &function.params);
    } else {
        parse_params_variadic(parser, &function.params,
                              &function.is_extern_variadic);
    }
    if (check(parser, FREYA_TOK_NEWLINE) ||
        check(parser, FREYA_TOK_EOF) ||
        (check(parser, FREYA_TOK_IDENT) &&
         strcmp(peek(parser)->text, "from") == 0)) {
        function.return_type =
            freya_parser_new_type(parser, FREYA_TYPE_ERROR, span);
        function.return_annotation_missing = 1;
    } else {
        freya_parser_expect(parser, FREYA_TOK_ARROW,
                            "'->' before the return type");
        function.return_type = freya_parser_parse_type(parser);
    }
    if (!is_host) {
        const FreyaToken *library;
        const FreyaToken *symbol;
        if (!(check(parser, FREYA_TOK_IDENT) &&
              strcmp(peek(parser)->text, "from") == 0)) {
            freya_parser_error_at(parser, peek(parser)->span,
                FREYA_DIAG_PARSE_EXPECTED,
                     "expected 'from' and a library name after "
                     "the extern return type, as in from \"c\" "
                     "symbol \"labs\"");
        } else {
            advance(parser);
        }
        library = freya_parser_expect(
            parser, FREYA_TOK_STRING,
            "a library name string after 'from'");
        function.extern_library = library->text;
        if (!(check(parser, FREYA_TOK_IDENT) &&
              strcmp(peek(parser)->text, "symbol") == 0)) {
            freya_parser_error_at(parser, peek(parser)->span,
                FREYA_DIAG_PARSE_EXPECTED,
                     "expected 'symbol' and a C symbol name "
                     "after the extern library");
        } else {
            advance(parser);
        }
        symbol = freya_parser_expect(
            parser, FREYA_TOK_STRING,
            "a C symbol name string after 'symbol'");
        function.extern_symbol = symbol->text;
    }
    FREYA_VEC_PUSH(parser->arena, &program->functions,
                   FreyaFunction, function);
}

void freya_parser_parse_struct_repr(Parser *parser, FreyaProgram *program,
                              int is_pub, int is_repr_c);

void freya_parser_parse_struct(Parser *parser, FreyaProgram *program,
                         int is_pub) {
    freya_parser_parse_struct_repr(parser, program, is_pub, 0);
}

void freya_parser_parse_struct_repr(Parser *parser, FreyaProgram *program,
                              int is_pub, int is_repr_c) {
    FreyaSpan span = advance(parser)->span; /* struct */
    const FreyaToken *name = freya_parser_expect(parser, FREYA_TOK_IDENT, "a struct name");
    FreyaStructDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text;
    decl.span = span;
    decl.is_pub = is_pub;
    decl.is_repr_c = is_repr_c;
    freya_parser_take_annotations(parser, &decl.annotations);
    freya_parser_parse_type_params(parser, &decl.type_params);
    freya_vec_init(&decl.fields, sizeof(FreyaStructField));
    freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the struct name");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
        const FreyaToken *field_name;
        FreyaStructField field;
        int field_pub = 1;
        freya_parser_parse_annotations(parser);
        if (check(parser, FREYA_TOK_END)) {
            break;
        }
        {
            FreyaSpan field_span = peek(parser)->span;
            int written =
                freya_parser_parse_visibility(parser, &field_pub);
            freya_parser_require_visibility(
                parser, written, field_span, "struct field",
                "write 'public name: type' or "
                "'private name: type'");
            if (!written) {
                field_pub = 1;
            }
        }
        freya_parser_parse_annotations(parser);
        field_name =
            freya_parser_expect(parser, FREYA_TOK_IDENT, "a field name");
        memset(&field, 0, sizeof field);
        freya_parser_take_annotations(parser, &field.annotations);
        field.name = field_name->text;
        field.span = field_name->span;
        if (check(parser, FREYA_TOK_NEWLINE) ||
            check(parser, FREYA_TOK_END) ||
            check(parser, FREYA_TOK_EOF)) {
            char help[160];
            snprintf(help, sizeof help,
                     "write '%s: type' with the field type",
                     field.name != NULL ? field.name : "field");
            freya_parser_error_ex(
                parser, field.span,
                    FREYA_DIAG_PARSE_EXPECTED, "missing type annotation", help,
                "missing type annotation for field: expected "
                "'name: type', found a field name alone");
            field.type = freya_parser_new_type(
                parser, FREYA_TYPE_ERROR, field.span);
        } else {
            freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the field name");
            field.type = freya_parser_parse_type(parser);
        }
        field.is_pub = field_pub;
        FREYA_VEC_PUSH(parser->arena, &decl.fields, FreyaStructField, field);
        if (check(parser, FREYA_TOK_NEWLINE)) {
            skip_newlines(parser);
        } else if (!check(parser, FREYA_TOK_END)) {
            freya_parser_expect(parser, FREYA_TOK_NEWLINE,
                   "a newline after the field declaration");
        }
        if (parser->suppress) {
            freya_parser_synchronize_member(parser);
            continue;
        }
    }
    freya_parser_expect(parser, FREYA_TOK_END, "'end' to close the struct declaration");
    FREYA_VEC_PUSH(parser->arena, &program->structs, FreyaStructDecl, decl);
}


void freya_parser_parse_enum(Parser *parser, FreyaProgram *program, int is_pub) {
    FreyaSpan span = advance(parser)->span; /* enum */
    const FreyaToken *name = freya_parser_expect(parser, FREYA_TOK_IDENT, "an enum name");
    FreyaEnumDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text;
    decl.span = span;
    decl.is_pub = is_pub;
    freya_parser_take_annotations(parser, &decl.annotations);
    freya_parser_parse_type_params(parser, &decl.type_params);
    freya_vec_init(&decl.variants, sizeof(FreyaEnumVariant));
    freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the enum name");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
        const FreyaToken *variant_name;
        FreyaEnumVariant variant;
        freya_parser_parse_annotations(parser);
        if (check(parser, FREYA_TOK_END)) {
            break;
        }
        variant_name =
            freya_parser_expect(parser, FREYA_TOK_IDENT, "a variant name");
        memset(&variant, 0, sizeof variant);
        freya_parser_take_annotations(parser, &variant.annotations);
        variant.name = variant_name->text;
        variant.span = variant_name->span;
        if (match(parser, FREYA_TOK_LPAREN)) {
            variant.payload = freya_parser_parse_type(parser);
            freya_parser_expect(parser, FREYA_TOK_RPAREN,
                   "')' after the variant payload type");
        }
        FREYA_VEC_PUSH(parser->arena, &decl.variants, FreyaEnumVariant,
                       variant);
        if (check(parser, FREYA_TOK_NEWLINE)) {
            skip_newlines(parser);
        } else if (!check(parser, FREYA_TOK_END)) {
            freya_parser_expect(parser, FREYA_TOK_NEWLINE,
                   "a newline after the variant declaration");
        }
        if (parser->suppress) {
            freya_parser_synchronize_member(parser);
            continue;
        }
    }
    freya_parser_expect(parser, FREYA_TOK_END, "'end' to close the enum declaration");
    FREYA_VEC_PUSH(parser->arena, &program->enums, FreyaEnumDecl, decl);
}

void freya_parser_parse_trait(Parser *parser, FreyaProgram *program,
                        int is_pub) {
    FreyaSpan span = advance(parser)->span; /* trait */
    const FreyaToken *name =
        freya_parser_expect(parser, FREYA_TOK_IDENT, "a trait name");
    FreyaTraitDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text;
    decl.span = span;
    decl.is_pub = is_pub;
    freya_parser_take_annotations(parser, &decl.annotations);
    freya_parser_parse_type_params(parser, &decl.type_params);
    freya_vec_init(&decl.supertraits, sizeof(FreyaBound));
    freya_vec_init(&decl.methods, sizeof(FreyaFunction));
    freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the trait name");
    if (check(parser, FREYA_TOK_IDENT)) {
        /* Supertraits: trait Named: Show + Eq: -- trait references
           separated by '+' and closed by a second ':'. Speculative:
           anything else rolls back to the body, which diagnoses a
           stray identifier as a non-function member. */
        size_t saved_pos = parser->pos;
        size_t saved_diags = parser->diags->items.count;
        int saved_failed = parser->failed;
        int saved_suppress = parser->suppress;
        size_t saved_errors = parser->error_count;
        int saved_pending_gt = parser->pending_gt;
        FreyaVec supers;
        freya_vec_init(&supers, sizeof(FreyaBound));
        for (;;) {
            FreyaBound bound;
            freya_parser_parse_trait_ref(parser, &bound);
            FREYA_VEC_PUSH(parser->arena, &supers, FreyaBound, bound);
            if (!match(parser, FREYA_TOK_PLUS)) {
                break;
            }
        }
        if (parser->error_count == saved_errors &&
            check(parser, FREYA_TOK_COLON)) {
            advance(parser); /* ':' closing the supertrait list */
            decl.supertraits = supers;
        } else {
            parser->pos = saved_pos;
            parser->diags->items.count = saved_diags;
            parser->failed = saved_failed;
            parser->suppress = saved_suppress;
            parser->error_count = saved_errors;
            parser->pending_gt = saved_pending_gt;
        }
    }
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
        int method_pub;
        freya_parser_parse_annotations(parser);
        if (check(parser, FREYA_TOK_END)) {
            break;
        }
        {
            FreyaSpan visibility_span = peek(parser)->span;
            int written =
                freya_parser_parse_visibility(parser, &method_pub);
            freya_parser_require_visibility(
                parser, written, visibility_span, "trait method",
                "declare the trait method 'public'; a trait "
                "is a public contract");
            if (!written) {
                method_pub = 1;
            } else if (!method_pub) {
                freya_parser_error_ex_recoverable(
                    parser, visibility_span,
                    FREYA_DIAG_PARSE_VISIBILITY,
                    "trait methods are public",
                    "declare the trait method 'public'; a trait "
                    "is a public contract",
                    "a trait method cannot be 'private'; trait "
                    "methods are public");
                method_pub = 1;
            }
        }
        freya_parser_parse_annotations(parser);
        if (!parse_method_into(parser, &decl.methods, method_pub,
                               1)) {
            freya_parser_error_at(parser, peek(parser)->span,
                FREYA_DIAG_PARSE_INVALID_DECLARATION,
                     "a trait block may contain only function declarations");
        }
        if (parser->suppress) {
            freya_parser_synchronize_member(parser);
            continue;
        }
        skip_newlines(parser);
    }
    freya_parser_expect(parser, FREYA_TOK_END, "'end' to close the trait declaration");
    FREYA_VEC_PUSH(parser->arena, &program->traits, FreyaTraitDecl, decl);
}

void freya_parser_parse_impl(Parser *parser, FreyaProgram *program) {
    FreyaSpan span = advance(parser)->span; /* impl */
    FreyaImplDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.span = span;
    freya_parser_parse_type_params(parser, &decl.type_params);
    freya_vec_init(&decl.trait_args, sizeof(FreyaType *));
    if (check(parser, FREYA_TOK_IDENT)) {
        /* Speculatively parse a trait reference; commit only when
           'for' follows, so impl Box<int>: stays an inherent impl. */
        size_t saved_pos = parser->pos;
        size_t saved_diags = parser->diags->items.count;
        int saved_failed = parser->failed;
        int saved_suppress = parser->suppress;
        size_t saved_errors = parser->error_count;
        int saved_pending_gt = parser->pending_gt;
        FreyaBound bound;
        freya_parser_parse_trait_ref(parser, &bound);
        if (parser->error_count == saved_errors &&
            check(parser, FREYA_TOK_FOR)) {
            advance(parser); /* for */
            decl.trait_name = bound.trait_name;
            decl.trait_module_alias = bound.module_alias;
            decl.trait_args = bound.type_args;
            decl.receiver = freya_parser_parse_type(parser);
        } else {
            parser->pos = saved_pos;
            parser->diags->items.count = saved_diags;
            parser->failed = saved_failed;
            parser->suppress = saved_suppress;
            parser->error_count = saved_errors;
            parser->pending_gt = saved_pending_gt;
            decl.receiver = freya_parser_parse_type(parser);
        }
    } else {
        decl.receiver = freya_parser_parse_type(parser);
    }
    freya_vec_init(&decl.methods, sizeof(FreyaFunction));
    freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the impl receiver type");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
        int is_pub;
        freya_parser_parse_annotations(parser);
        if (check(parser, FREYA_TOK_END)) {
            break;
        }
        {
            FreyaSpan visibility_span = peek(parser)->span;
            int written =
                freya_parser_parse_visibility(parser, &is_pub);
            freya_parser_require_visibility(
                parser, written, visibility_span, "impl method",
                decl.trait_name != NULL
                    ? "declare the method 'public'; it "
                      "implements a public trait contract"
                    : "write 'public function ...' or "
                      "'private function ...'");
            if (!written) {
                is_pub = 1;
            } else if (!is_pub && decl.trait_name != NULL) {
                freya_parser_error_ex_recoverable(
                    parser, visibility_span,
                    FREYA_DIAG_PARSE_VISIBILITY,
                    "trait methods are public",
                    "declare the method 'public'; it implements "
                    "a public trait contract",
                    "a trait implementation method cannot be "
                    "'private'; trait methods are public");
                is_pub = 1;
            }
        }
        freya_parser_parse_annotations(parser);
        if (!parse_method_into(parser, &decl.methods, is_pub, 0)) {
            freya_parser_error_at(parser, peek(parser)->span,
                FREYA_DIAG_PARSE_INVALID_DECLARATION,
                     "an impl block may contain only function declarations");
        }
        if (parser->suppress) {
            freya_parser_synchronize_member(parser);
            continue;
        }
        skip_newlines(parser);
    }
    freya_parser_expect(parser, FREYA_TOK_END, "'end' to close the impl block");
    FREYA_VEC_PUSH(parser->arena, &program->impls, FreyaImplDecl, decl);
}


/* Class sugar. A class desugars in the parser to a struct
   declaration plus one inherent impl (the class body): fields are
   struct fields with member visibility, methods are inherent impl
   methods, a constructor is a static method named new, a property
   getter is an inherent method named for the property, and a
   property setter is a mutable-var-self method named
   $set$<property>.
   class, static, property, and constructor are contextual: they are
   special only where a class or class member is expected, so
   existing identifiers keep working elsewhere. Self in a member
   signature or field type means the class type applied to its
   type parameters. */

static FreyaType *class_self_type(Parser *parser,
                                  const FreyaStructDecl *decl,
                                  FreyaSpan span) {
    FreyaType *type = freya_parser_new_type(parser, FREYA_TYPE_STRUCT, span);
    size_t i;
    type->struct_name = decl->name;
    for (i = 0; i < decl->type_params.count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(&decl->type_params, i);
        FreyaType *arg = freya_parser_new_type(parser, FREYA_TYPE_STRUCT, param->span);
        arg->struct_name = param->name;
        FREYA_VEC_PUSH(parser->arena, &type->type_args, FreyaType *, arg);
    }
    return type;
}

static void rewrite_self_type(Parser *parser, FreyaType *type,
                              const FreyaStructDecl *decl) {
    size_t i;
    if (type == NULL) {
        return;
    }
    if (type->kind == FREYA_TYPE_STRUCT &&
        type->module_alias == NULL && type->struct_name != NULL &&
        strcmp(type->struct_name, "Self") == 0 &&
        type->type_args.count == 0) {
        FreyaType *self = class_self_type(parser, decl, type->span);
        *type = *self;
        return;
    }
    rewrite_self_type(parser, type->elem, decl);
    rewrite_self_type(parser, type->return_type, decl);
    for (i = 0; i < type->type_args.count; i++) {
        rewrite_self_type(parser,
                          *(FreyaType **)freya_vec_get(&type->type_args, i),
                          decl);
    }
    for (i = 0; i < type->params.count; i++) {
        rewrite_self_type(parser,
                          *(FreyaType **)freya_vec_get(&type->params, i),
                          decl);
    }
}

static void rewrite_self_signature(Parser *parser, FreyaFunction *function,
                                   const FreyaStructDecl *decl) {
    size_t i;
    rewrite_self_type(parser, function->return_type, decl);
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        rewrite_self_type(parser, param->type, decl);
    }
}

static FreyaVec clone_type_params(Parser *parser, const FreyaVec *params) {
    FreyaVec out;
    size_t i;
    freya_vec_init(&out, sizeof(FreyaTypeParam));
    for (i = 0; i < params->count; i++) {
        FreyaTypeParam param =
            *(FreyaTypeParam *)freya_vec_get(params, i);
        FreyaVec bounds;
        size_t j;
        freya_vec_init(&bounds, sizeof(FreyaBound));
        for (j = 0; j < param.bounds.count; j++) {
            FREYA_VEC_PUSH(parser->arena, &bounds, FreyaBound,
                           *(FreyaBound *)freya_vec_get(&param.bounds, j));
        }
        param.bounds = bounds;
        FREYA_VEC_PUSH(parser->arena, &out, FreyaTypeParam, param);
    }
    return out;
}

static FreyaFunction *last_method(FreyaVec *methods) {
    return (FreyaFunction *)freya_vec_get(methods, methods->count - 1);
}

/* Builds the constructor prologue and epilogue once every field
   is known: mutable var self = Class { matched: param, ... }
   before the
   written body, return self after it. Omitted fields are filled
   with their zero value by the checker/compiler pair that
   recognizes is_constructor_literal. */
void freya_parser_finish_constructor(Parser *parser,
                                     FreyaFunction *function,
                               const FreyaStructDecl *decl) {
    FreyaExpr *literal = freya_parser_new_expr(parser, FREYA_EXPR_STRUCT_LITERAL,
                                  function->span);
    FreyaStmt *prologue = freya_parser_new_stmt(parser, FREYA_STMT_VAR, function->span);
    prologue->is_mutable = 1; /* mutable var self */
    FreyaStmt *epilogue =
        freya_parser_new_stmt(parser, FREYA_STMT_RETURN, function->span);
    FreyaExpr *self_name = freya_parser_new_expr(parser, FREYA_EXPR_NAME, function->span);
    FreyaVec body;
    size_t i;
    literal->text = decl->name;
    literal->is_constructor_literal = 1;
    for (i = 0; i < decl->type_params.count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(&decl->type_params, i);
        FreyaType *arg = freya_parser_new_type(parser, FREYA_TYPE_STRUCT, param->span);
        arg->struct_name = param->name;
        FREYA_VEC_PUSH(parser->arena, &literal->type_args, FreyaType *,
                       arg);
    }
    for (i = 0; i < decl->fields.count; i++) {
        const FreyaStructField *field =
            (const FreyaStructField *)freya_vec_get(&decl->fields, i);
        size_t j;
        for (j = 0; j < function->params.count; j++) {
            const FreyaParam *param =
                (const FreyaParam *)freya_vec_get(&function->params, j);
            if (param->name != NULL && field->name != NULL &&
                strcmp(param->name, field->name) == 0) {
                FreyaFieldInit init;
                FreyaExpr *value =
                    freya_parser_new_expr(parser, FREYA_EXPR_NAME, param->span);
                value->text = param->name;
                memset(&init, 0, sizeof init);
                init.name = field->name;
                init.span = param->span;
                init.value = value;
                FREYA_VEC_PUSH(parser->arena, &literal->fields,
                               FreyaFieldInit, init);
                break;
            }
        }
    }
    prologue->name = "self";
    prologue->declared = class_self_type(parser, decl, function->span);
    prologue->expr = literal;
    self_name->text = "self";
    epilogue->expr = self_name;
    freya_vec_init(&body, sizeof(FreyaStmt *));
    FREYA_VEC_PUSH(parser->arena, &body, FreyaStmt *, prologue);
    for (i = 0; i < function->body.count; i++) {
        FREYA_VEC_PUSH(parser->arena, &body, FreyaStmt *,
                       *(FreyaStmt **)freya_vec_get(&function->body, i));
    }
    FREYA_VEC_PUSH(parser->arena, &body, FreyaStmt *, epilogue);
    function->body = body;
}

static int member_is(const Parser *parser, const char *word) {
    return check(parser, FREYA_TOK_IDENT) &&
           strcmp(peek(parser)->text, word) == 0;
}

void freya_parser_parse_class(Parser *parser, FreyaProgram *program,
                        int is_pub) {
    FreyaSpan span = advance(parser)->span; /* class */
    const FreyaToken *name = freya_parser_expect(parser, FREYA_TOK_IDENT, "a class name");
    FreyaStructDecl decl;
    FreyaImplDecl impl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text;
    decl.span = span;
    decl.is_pub = is_pub;
    decl.is_class = 1;
    freya_parser_take_annotations(parser, &decl.annotations);
    freya_parser_parse_type_params(parser, &decl.type_params);
    freya_vec_init(&decl.fields, sizeof(FreyaStructField));
    memset(&impl, 0, sizeof impl);
    impl.span = span;
    impl.is_class_body = 1;
    impl.type_params = clone_type_params(parser, &decl.type_params);
    freya_vec_init(&impl.trait_args, sizeof(FreyaType *));
    freya_vec_init(&impl.methods, sizeof(FreyaFunction));
    impl.receiver = class_self_type(parser, &decl, span);
    freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the class name");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
        int member_pub;
        freya_parser_parse_annotations(parser);
        if (check(parser, FREYA_TOK_END)) {
            break;
        }
        {
            FreyaSpan member_span = peek(parser)->span;
            int written =
                freya_parser_parse_visibility(parser, &member_pub);
            int recognized =
                check(parser, FREYA_TOK_FUNCTION) ||
                check(parser, FREYA_TOK_ASYNC) ||
                check(parser, FREYA_TOK_IDENT) ||
                check(parser, FREYA_TOK_AT);
            int removed_init =
                member_is(parser, "init") &&
                peek_at(parser, 1)->kind == FREYA_TOK_LPAREN;
            if (recognized && !removed_init) {
                freya_parser_require_visibility(
                    parser, written, member_span, "class member",
                    "write 'public' or 'private' before the "
                    "field, method, property, static method, or "
                    "constructor");
            }
            if (removed_init) {
                freya_parser_error_ex_recoverable(
                    parser, peek(parser)->span,
                    FREYA_DIAG_PARSE_REMOVED_SPELLING,
                    "'init' is not a constructor declaration",
                    "write 'public constructor(...)' or "
                    "'private constructor(...)'; callers write "
                    "'new Type(...)'",
                    "the 'init' constructor spelling was "
                    "removed; declare 'constructor(...)'");
            }
        }
        freya_parser_parse_annotations(parser);
        if (member_is(parser, "static") &&
            (peek_at(parser, 1)->kind == FREYA_TOK_FUNCTION ||
             peek_at(parser, 1)->kind == FREYA_TOK_ASYNC)) {
            advance(parser); /* static */
            parse_method_into(parser, &impl.methods, member_pub, 0);
            last_method(&impl.methods)->is_class_member = 1;
            last_method(&impl.methods)->is_static = 1;
            rewrite_self_signature(parser, last_method(&impl.methods),
                                   &decl);
        } else if (member_is(parser, "property") &&
                   peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
            FreyaSpan member_span = advance(parser)->span; /* property */
            const FreyaToken *prop_name = advance(parser);
            FreyaFunction function;
            freya_parser_init_function(&function, NULL, member_span);
            freya_parser_take_annotations(parser,
                                          &function.annotations);
            function.is_pub = member_pub;
            function.is_class_member = 1;
            function.is_property = 1;
            if (member_is(parser, "set") &&
                peek_at(parser, 1)->kind == FREYA_TOK_LPAREN) {
                char buffer[256];
                FreyaParam self_param;
                advance(parser); /* set */
                function.is_property_setter = 1;
                snprintf(buffer, sizeof buffer, "$set$%s", prop_name->text);
                function.name = freya_arena_strdup(parser->arena, buffer);
                memset(&self_param, 0, sizeof self_param);
                self_param.name = "self";
                self_param.span = member_span;
                self_param.is_mutable = 1;
                self_param.type =
                    class_self_type(parser, &decl, member_span);
                FREYA_VEC_PUSH(parser->arena, &function.params,
                               FreyaParam, self_param);
                parse_params(parser, &function.params);
                function.return_type =
                    freya_parser_new_type(parser, FREYA_TYPE_VOID, member_span);
            } else {
                FreyaParam self_param;
                function.name = prop_name->text;
                freya_parser_expect(parser, FREYA_TOK_COLON,
                       "':' after the property name");
                function.return_type = freya_parser_parse_type(parser);
                memset(&self_param, 0, sizeof self_param);
                self_param.name = "self";
                self_param.span = member_span;
                self_param.type =
                    class_self_type(parser, &decl, member_span);
                FREYA_VEC_PUSH(parser->arena, &function.params,
                               FreyaParam, self_param);
            }
            rewrite_self_signature(parser, &function, &decl);
            freya_parser_expect(parser, FREYA_TOK_COLON,
                   "':' after the property declaration");
            freya_parser_parse_block(parser, &function.body);
            freya_parser_expect(parser, FREYA_TOK_END,
                   "'end' to close the property");
            FREYA_VEC_PUSH(parser->arena, &impl.methods, FreyaFunction,
                           function);
        } else if ((member_is(parser, "constructor") ||
                    member_is(parser, "init")) &&
                   peek_at(parser, 1)->kind == FREYA_TOK_LPAREN) {
            FreyaSpan member_span = advance(parser)->span; /* constructor */
            FreyaFunction function;
            freya_parser_init_function(&function, "new", member_span);
            freya_parser_take_annotations(parser,
                                          &function.annotations);
            function.is_pub = member_pub;
            function.is_class_member = 1;
            function.is_static = 1;
            function.is_constructor = 1;
            parse_params(parser, &function.params);
            function.return_type =
                class_self_type(parser, &decl, member_span);
            rewrite_self_signature(parser, &function, &decl);
            if (match(parser, FREYA_TOK_COLON)) {
                freya_parser_parse_block(parser, &function.body);
                freya_parser_expect(parser, FREYA_TOK_END,
                       "'end' to close the constructor");
            }
            FREYA_VEC_PUSH(parser->arena, &impl.methods, FreyaFunction,
                           function);
        } else if (check(parser, FREYA_TOK_FUNCTION) ||
                   (check(parser, FREYA_TOK_ASYNC) &&
                    peek_at(parser, 1)->kind == FREYA_TOK_FUNCTION)) {
            parse_method_into(parser, &impl.methods, member_pub, 0);
            last_method(&impl.methods)->is_class_member = 1;
            rewrite_self_signature(parser, last_method(&impl.methods),
                                   &decl);
        } else if (check(parser, FREYA_TOK_IDENT)) {
            const FreyaToken *field_name = advance(parser);
            FreyaStructField field;
            memset(&field, 0, sizeof field);
            freya_parser_take_annotations(parser,
                                          &field.annotations);
            field.name = field_name->text;
            field.span = field_name->span;
            if (check(parser, FREYA_TOK_NEWLINE) ||
                check(parser, FREYA_TOK_END) ||
                check(parser, FREYA_TOK_EOF)) {
                char help[160];
                snprintf(help, sizeof help,
                         "write '%s: type' with the field type",
                         field.name);
                freya_parser_error_ex(
                    parser, field.span,
                        FREYA_DIAG_PARSE_EXPECTED, "missing type annotation",
                    help,
                    "missing type annotation for field: expected "
                    "'name: type', found a field name alone");
                field.type = freya_parser_new_type(
                    parser, FREYA_TYPE_ERROR, field.span);
            } else {
                freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the field name");
                field.type = freya_parser_parse_type(parser);
            }
            field.is_pub = member_pub;
            rewrite_self_type(parser, field.type, &decl);
            FREYA_VEC_PUSH(parser->arena, &decl.fields, FreyaStructField,
                           field);
        } else {
            freya_parser_reject_pending_annotations(
                parser, "this class member");
            freya_parser_error_at(parser, peek(parser)->span,
                FREYA_DIAG_PARSE_INVALID_DECLARATION,
                     "a class body may contain fields, methods, "
                     "static methods, properties, and a constructor");
        }
        if (check(parser, FREYA_TOK_NEWLINE)) {
            skip_newlines(parser);
        } else if (!check(parser, FREYA_TOK_END)) {
            freya_parser_expect(parser, FREYA_TOK_NEWLINE,
                   "a newline after the class member");
        }
        if (parser->suppress) {
            freya_parser_synchronize_member(parser);
            continue;
        }
    }
    freya_parser_expect(parser, FREYA_TOK_END, "'end' to close the class declaration");
    {
        size_t i;
        for (i = 0; i < impl.methods.count; i++) {
            FreyaFunction *method =
                (FreyaFunction *)freya_vec_get(&impl.methods, i);
            if (method->is_constructor) {
                freya_parser_finish_constructor(parser, method, &decl);
            }
        }
    }
    FREYA_VEC_PUSH(parser->arena, &program->structs, FreyaStructDecl, decl);
    if (impl.methods.count > 0) {
        FREYA_VEC_PUSH(parser->arena, &program->impls, FreyaImplDecl, impl);
    }
}

/* One segment of a crate-qualified import path. async is a
   contextual keyword, so a crate or module may carry that
   name exactly as an alias may. */
static const FreyaToken *parse_import_segment(Parser *parser) {
    return check(parser, FREYA_TOK_ASYNC)
               ? advance(parser)
               : freya_parser_expect(parser, FREYA_TOK_IDENT,
                                     "a crate or module name");
}

void freya_parser_parse_import(Parser *parser, FreyaProgram *program) {
    FreyaSpan span = advance(parser)->span; /* import */
    const char *path;
    const FreyaToken *alias;
    FreyaImport import;
    memset(&import, 0, sizeof import);
    if (check(parser, FREYA_TOK_STRING)) {
        path = advance(parser)->text;
    } else {
        /* Crate-qualified form: import core::net::http as http.
           The first segment names a crate declared in the
           module tree declared in build.frey; the rest name modules
           under that crate's root. No segment is a relative
           path, so resolution never depends on where the
           importing file sits. Segments are stored joined by
           "::" in import.path. */
        const FreyaToken *segment = parse_import_segment(parser);
        /* A failed expectation returns the offending token,
           whose text is NULL for punctuation and invalid
           bytes; the diagnostic is already recorded, so the
           segment contributes an empty name, never a crash. */
        char *joined = freya_arena_strdup(
            parser->arena,
            segment->kind == FREYA_TOK_IDENT ||
                    segment->kind == FREYA_TOK_ASYNC
                ? segment->text
                : "");
        import.is_crate_path = 1;
        if (joined[0] == '\0') {
            /* Malformed first segment: path stays empty and
               the loader skips resolution. */
            path = joined;
        } else {
        while (match(parser, FREYA_TOK_COLONCOLON)) {
            size_t have = strlen(joined);
            size_t add;
            char *grown;
            segment = parse_import_segment(parser);
            add = segment->kind == FREYA_TOK_IDENT ||
                          segment->kind == FREYA_TOK_ASYNC
                      ? strlen(segment->text)
                      : 0;
            grown = (char *)freya_arena_alloc(parser->arena,
                                              have + add + 3);
            memcpy(grown, joined, have);
            memcpy(grown + have, "::", 2);
            memcpy(grown + have + 2,
                   add > 0 ? segment->text : "", add + 1);
            joined = grown;
            if (add == 0) {
                joined[0] = '\0';
                break;
            }
        }
        path = joined;
        }
    }
    freya_parser_expect(parser, FREYA_TOK_AS, "'as' after the import path");
    /* async is a contextual keyword: it may name a module alias
       (import "std/async" as async), so the module keeps its
       natural name beside async function declarations. */
    alias = check(parser, FREYA_TOK_ASYNC)
                ? advance(parser)
                : freya_parser_expect(parser, FREYA_TOK_IDENT,
                                      "a module alias");
    import.path = path;
    import.alias = alias->text;
    import.span = span;
    FREYA_VEC_PUSH(parser->arena, &program->imports, FreyaImport, import);
    if (check(parser, FREYA_TOK_NEWLINE)) {
        skip_newlines(parser);
    } else if (!check(parser, FREYA_TOK_EOF)) {
        freya_parser_expect(parser, FREYA_TOK_NEWLINE,
               "a newline after the import declaration");
    }
}


void freya_parser_parse_use(Parser *parser, FreyaProgram *program, int is_pub) {
    FreyaSpan span = advance(parser)->span; /* use */
    const FreyaToken *alias =
        check(parser, FREYA_TOK_ASYNC)
            ? advance(parser)
            : freya_parser_expect(parser, FREYA_TOK_IDENT,
                                  "a module alias after 'use'");
    const FreyaToken *name;
    FreyaUse use;
    memset(&use, 0, sizeof use);
    if (match(parser, FREYA_TOK_DOT)) {
        name = freya_parser_expect(parser, FREYA_TOK_IDENT,
                      "a declaration name after '.' in 'use'");
        freya_parser_error_module_dot(parser, span, alias->text,
                                      name->text);
        use.name = name->text;
        use.as_name = name->text;
    } else {
        freya_parser_expect(parser, FREYA_TOK_COLONCOLON,
                            "'::' after the module alias in 'use'");
        if (match(parser, FREYA_TOK_STAR)) {
            /* Spread import: use alias::* binds every public
               declaration of the module under its own name;
               public use alias::* re-exports them all. There is
               no single bound name to rename, so 'as' is
               diagnosed rather than silently dropped. */
            use.name = "*";
            use.as_name = "*";
            use.is_glob = 1;
            if (check(parser, FREYA_TOK_AS)) {
                freya_parser_error_ex(
                    parser, peek(parser)->span,
                    FREYA_DIAG_PARSE_EXPECTED,
                    "a spread import binds each name as written",
                    "drop 'as ...', or bind one declaration with "
                    "'use alias::name as other'",
                    "a spread import ('use alias::*') cannot be "
                    "renamed with 'as'");
                advance(parser); /* as */
                freya_parser_expect(parser, FREYA_TOK_IDENT,
                                    "a name after 'as'");
            }
        } else {
            name = freya_parser_expect(
                parser, FREYA_TOK_IDENT,
                "a declaration name or '*' after '::' in 'use'");
            use.name = name->text;
            use.as_name = name->text;
            if (match(parser, FREYA_TOK_AS)) {
                use.as_name = freya_parser_expect(
                                  parser, FREYA_TOK_IDENT,
                                  "a name after 'as'")
                                  ->text;
            }
        }
    }
    use.module_alias = alias->text;
    use.span = span;
    use.is_pub = is_pub;
    FREYA_VEC_PUSH(parser->arena, &program->uses, FreyaUse, use);
    if (check(parser, FREYA_TOK_NEWLINE)) {
        skip_newlines(parser);
    } else if (!check(parser, FREYA_TOK_EOF)) {
        freya_parser_expect(parser, FREYA_TOK_NEWLINE,
               "a newline after the use declaration");
    }
}

/* Native testing declarations, recognized contextually at the top
   level so test, setup, teardown, and skip stay ordinary
   identifiers everywhere else:
       test "name": ... end
       test "name" skip: ... end
       setup: ... end
       teardown: ... end
   Each lowers to a void function with an internal name no source
   identifier can spell, so test code is unreachable from ordinary
   code. The checker decides whether bodies are checked at all:
   freya run/check/disasm ignore them, freya test checks and runs
   the entry file's blocks. */
void freya_parser_parse_test_block(Parser *parser, FreyaProgram *program,
                             int kind) {
    /* kind: 0 test, 1 setup, 2 teardown */
    FreyaSpan span = advance(parser)->span; /* test/setup/teardown */
    FreyaFunction function;
    char internal[32];
    freya_parser_init_function(&function, NULL, span);
    function.is_test = kind == 0;
    function.is_setup = kind == 1;
    function.is_teardown = kind == 2;
    snprintf(internal, sizeof internal, "$%s$%zu",
             kind == 0 ? "test" : kind == 1 ? "setup" : "teardown",
             parser->test_count++);
    function.name = freya_arena_strdup(parser->arena, internal);
    function.return_type = freya_parser_new_type(parser, FREYA_TYPE_VOID, span);
    if (kind == 0) {
        const FreyaToken *name =
            freya_parser_expect(parser, FREYA_TOK_STRING, "a test name string");
        function.test_name = name->text;
        if (check(parser, FREYA_TOK_IDENT) &&
            strcmp(peek(parser)->text, "skip") == 0) {
            advance(parser);
            function.test_skip = 1;
        }
    }
    freya_parser_expect(parser, FREYA_TOK_COLON,
           kind == 0 ? "':' after the test name"
                     : "':' after the setup/teardown block header");
    freya_parser_parse_block(parser, &function.body);
    freya_parser_expect(parser, FREYA_TOK_END, "'end' to close the test block");
    FREYA_VEC_PUSH(parser->arena, &program->functions, FreyaFunction,
                   function);
}

int freya_parser_at_test_block(const Parser *parser, int *kind) {
    const FreyaToken *first;
    const FreyaToken *second;
    if (!check(parser, FREYA_TOK_IDENT)) {
        return 0;
    }
    first = peek(parser);
    second = peek_at(parser, 1);
    if (strcmp(first->text, "test") == 0 &&
        second->kind == FREYA_TOK_STRING) {
        *kind = 0;
        return 1;
    }
    if (second->kind == FREYA_TOK_COLON &&
        strcmp(first->text, "setup") == 0) {
        *kind = 1;
        return 1;
    }
    if (second->kind == FREYA_TOK_COLON &&
        strcmp(first->text, "teardown") == 0) {
        *kind = 2;
        return 1;
    }
    return 0;
}

void freya_parser_parse_alias(Parser *parser, FreyaProgram *program, int is_pub) {
    FreyaSpan span = advance(parser)->span;
    const FreyaToken *name = freya_parser_expect(parser, FREYA_TOK_IDENT, "a type alias name");
    FreyaAliasDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text; decl.span = span; decl.is_pub = is_pub;
    freya_parser_take_annotations(parser, &decl.annotations);
    freya_parser_expect(parser, FREYA_TOK_ASSIGN, "'=' after the type alias name");
    decl.type = freya_parser_parse_type(parser);
    FREYA_VEC_PUSH(parser->arena, &program->aliases, FreyaAliasDecl, decl);
}
void freya_parser_parse_const(Parser *parser, FreyaProgram *program, int is_pub) {
    FreyaSpan span = advance(parser)->span;
    const FreyaToken *name = freya_parser_expect(parser, FREYA_TOK_IDENT, "a constant name");
    FreyaConstDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text; decl.span = span; decl.is_pub = is_pub;
    decl.name_span = name->span;
    freya_parser_take_annotations(parser, &decl.annotations);
    if (check(parser, FREYA_TOK_ASSIGN)) {
        decl.type = NULL;
        decl.annotation_missing = 1;
    } else {
        freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the constant name");
        decl.type = freya_parser_parse_type(parser);
    }
    freya_parser_expect(parser, FREYA_TOK_ASSIGN, "'=' before the constant value");
    skip_newlines(parser);
    decl.value = freya_parser_parse_expr(parser);
    FREYA_VEC_PUSH(parser->arena, &program->constants, FreyaConstDecl, decl);
}

/* Builtin operator and iterator traits, declared synthetically in
   every module like Option; the loader keeps one copy. Signatures
   use Self for the implementing type. */
FreyaType *freya_parser_builtin_named_type(Parser *parser, const char *name) {
    FreyaType *type = freya_parser_new_type(parser, FREYA_TYPE_STRUCT,
                               freya_span_make(0, 0, 1, 1));
    type->struct_name = name;
    return type;
}

static void add_builtin_trait(Parser *parser, FreyaProgram *program,
                              const char *name, const char *param_name,
                              const char *method_name, int mutable_self,
                              int takes_other, FreyaType *return_type) {
    FreyaTraitDecl decl;
    FreyaFunction method;
    FreyaParam self_param;
    memset(&decl, 0, sizeof decl);
    decl.name = name;
    decl.span = freya_span_make(0, 0, 1, 1);
    decl.is_pub = 1;
    decl.is_builtin = 1;
    freya_vec_init(&decl.type_params, sizeof(FreyaTypeParam));
    freya_vec_init(&decl.supertraits, sizeof(FreyaBound));
    freya_vec_init(&decl.methods, sizeof(FreyaFunction));
    if (param_name != NULL) {
        FreyaTypeParam param;
        memset(&param, 0, sizeof param);
        param.name = param_name;
        param.span = decl.span;
        freya_vec_init(&param.bounds, sizeof(FreyaBound));
        FREYA_VEC_PUSH(parser->arena, &decl.type_params, FreyaTypeParam,
                       param);
    }
    memset(&method, 0, sizeof method);
    method.name = method_name;
    method.span = decl.span;
    method.is_pub = 1;
    method.has_body = 0;
    freya_vec_init(&method.type_params, sizeof(FreyaTypeParam));
    freya_vec_init(&method.params, sizeof(FreyaParam));
    freya_vec_init(&method.captures, sizeof(FreyaCapture));
    freya_vec_init(&method.body, sizeof(FreyaStmt *));
    memset(&self_param, 0, sizeof self_param);
    self_param.name = "self";
    self_param.span = decl.span;
    self_param.type = freya_parser_builtin_named_type(parser, "Self");
    self_param.is_mutable = mutable_self;
    FREYA_VEC_PUSH(parser->arena, &method.params, FreyaParam, self_param);
    if (takes_other) {
        FreyaParam other;
        memset(&other, 0, sizeof other);
        other.name = "other";
        other.span = decl.span;
        other.type = freya_parser_builtin_named_type(parser, "Self");
        FREYA_VEC_PUSH(parser->arena, &method.params, FreyaParam, other);
    }
    method.return_type = return_type;
    FREYA_VEC_PUSH(parser->arena, &decl.methods, FreyaFunction, method);
    FREYA_VEC_PUSH(parser->arena, &program->traits, FreyaTraitDecl, decl);
}

void freya_parser_add_builtin_traits(Parser *parser, FreyaProgram *program) {
    FreyaType *option_item;
    add_builtin_trait(parser, program, "Add", NULL, "add", 0, 1,
                      freya_parser_builtin_named_type(parser, "Self"));
    add_builtin_trait(parser, program, "Sub", NULL, "sub", 0, 1,
                      freya_parser_builtin_named_type(parser, "Self"));
    add_builtin_trait(parser, program, "Mul", NULL, "mul", 0, 1,
                      freya_parser_builtin_named_type(parser, "Self"));
    add_builtin_trait(parser, program, "Div", NULL, "div", 0, 1,
                      freya_parser_builtin_named_type(parser, "Self"));
    add_builtin_trait(parser, program, "Mod", NULL, "mod", 0, 1,
                      freya_parser_builtin_named_type(parser, "Self"));
    add_builtin_trait(parser, program, "Neg", NULL, "neg", 0, 0,
                      freya_parser_builtin_named_type(parser, "Self"));
    add_builtin_trait(parser, program, "Eq", NULL, "eq", 0, 1,
                      freya_parser_new_type(parser, FREYA_TYPE_BOOL,
                               freya_span_make(0, 0, 1, 1)));
    add_builtin_trait(parser, program, "Ord", NULL, "cmp", 0, 1,
                      freya_parser_new_type(parser, FREYA_TYPE_INT,
                               freya_span_make(0, 0, 1, 1)));
    /* Hash is a marker bound for map keys and set elements. The
       hash method is not callable; hashing is builtin for the
       hashable types and user impls are rejected. */
    add_builtin_trait(parser, program, "Hash", NULL, "hash", 0, 0,
                      freya_parser_new_type(parser, FREYA_TYPE_U64,
                               freya_span_make(0, 0, 1, 1)));
    option_item = freya_parser_builtin_named_type(parser, "Option");
    FREYA_VEC_PUSH(parser->arena, &option_item->type_args, FreyaType *,
                   freya_parser_builtin_named_type(parser, "Item"));
    add_builtin_trait(parser, program, "Iterator", "Item", "next", 1, 0,
                      option_item);
}

