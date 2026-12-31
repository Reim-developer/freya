#include "parser/internal.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Top-level declarations: functions, structs, enums,
   traits, implement_blocks, classes, imports, and builtin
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
            freya_parser_parse_param_prefix(parser, &param.is_mutable,
                                           &param.is_shadow,
                                           &param.is_reference);
            param_name =
                freya_parser_expect(parser, FREYA_TOK_IDENT, "a parameter name");
            param.name = param_name->text;
            param.span = param_name->span;
            if (check(parser, FREYA_TOK_COMMA) ||
                check(parser, FREYA_TOK_RPAREN) ||
                check(parser, FREYA_TOK_ELLIPSIS) ||
                check(parser, FREYA_TOK_ASSIGN)) {
                param.type = NULL; /* annotation omitted */
                param.annotation_missing = 1;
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
                                int is_unsafe, int is_overload,
                                int is_generic) {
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
    function.is_overload = is_overload;
    parse_params(parser, &function.params);
    freya_parser_parse_where_clause(parser, &function.type_params,
                                    is_generic, span, "FUNCTION");
    if (check(parser, FREYA_TOK_COLON) ||
        check(parser, FREYA_TOK_NEWLINE) ||
        check(parser, FREYA_TOK_END) ||
        check(parser, FREYA_TOK_EOF)) {
        function.return_type =
            freya_parser_new_type(parser, FREYA_TYPE_ERROR, span);
        function.return_annotation_missing = 1;
    } else {
        freya_parser_expect_word(parser, "RETURNS",
                                 "'RETURNS' before the return type");
        function.return_type = freya_parser_parse_return_type(
            parser, &function.return_is_reference);
    }
    if (allow_signature_only && !check(parser, FREYA_TOK_COLON)) {
        /* Trait method signature without a default body. */
        function.has_body = 0;
    } else {
        freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the return type");
        freya_parser_parse_block(parser, &function.body);
        freya_parser_expect_named_end(parser, "FUNCTION", name->text,
                                      span);
    }
    FREYA_VEC_PUSH(parser->arena, out, FreyaFunction, function);
}

/* The contextual overload marker: special only where a
   function declaration is expected, so overload stays an
   ordinary identifier everywhere else. */
static int at_overload_marker(const Parser *parser) {
    return check(parser, FREYA_TOK_IDENT) &&
           strcmp(peek(parser)->text, "OVERLOAD") == 0;
}

/* One method declaration: an optional overload marker, an
   optional async or generator prefix, then a function. An
   async method returns Future OF T like an async function;
   self is captured by value at the call, so the future may
   outlive the receiver expression and mutations of self
   inside the body do not write back to the caller. */
static int parse_method_into(Parser *parser, FreyaVec *out,
                             int is_pub, int allow_signature_only,
                             int is_generic) {
    int is_overload = 0;
    int is_async = 0;
    int is_generator = 0;
    if (!is_generic && at_word(parser, 0, "GENERIC") &&
        (at_word(parser, 1, "OVERLOAD") ||
         peek_at(parser, 1)->kind == FREYA_TOK_FUNCTION ||
         peek_at(parser, 1)->kind == FREYA_TOK_ASYNC ||
         peek_at(parser, 1)->kind == FREYA_TOK_GENERATOR)) {
        advance(parser); /* generic */
        is_generic = 1;
    }
    if (at_overload_marker(parser) &&
        (peek_at(parser, 1)->kind == FREYA_TOK_FUNCTION ||
         peek_at(parser, 1)->kind == FREYA_TOK_ASYNC ||
         peek_at(parser, 1)->kind == FREYA_TOK_GENERATOR)) {
        advance(parser); /* overload */
        is_overload = 1;
    }
    is_async = match(parser, FREYA_TOK_ASYNC);
    if (!is_async) {
        is_generator = match(parser, FREYA_TOK_GENERATOR);
    }
    if (!check(parser, FREYA_TOK_FUNCTION)) {
        return 0;
    }
    freya_parser_parse_function_into(parser, out, is_pub, allow_signature_only,
                        is_generator, is_async, 0, is_overload,
                        is_generic);
    return 1;
}

/* The written name of a method-shaped member, for its
   documentation: a constructor is CONSTRUCTOR, a property
   setter is the property name its internal $set$ name
   hides, and every other method is its function name. */
static const char *method_display_name(const FreyaFunction *function) {
    if (function->is_constructor) {
        return "CONSTRUCTOR";
    }
    if (function->is_property_setter && function->name != NULL &&
        strncmp(function->name, "$set$", 5) == 0) {
        return function->name + 5;
    }
    return function->name;
}

/* The two bodyless function declarations share one signature
   shape. UNSAFE FOREIGN FUNCTION name(params) RETURNS IMMUTABLE VALUE type
   FROM LIBRARY "LIBRARY" is the named unsafe boundary: the
   UNSAFE marker is mandatory, the signature is trusted,
   never verified against the C library, and every call site
   must be written inside an UNSAFE expression; the library
   is loaded lazily at the first call. An explicit SYMBOL
   "c_name" clause after the library clause renames the
   symbol; without it the symbol is the function name.
   NATIVE FUNCTION name(params) RETURNS IMMUTABLE VALUE type is the embedder
   boundary: the embedding program supplies the
   implementation by registering a callback under the
   declared name, values cross as checked embedding trees,
   and calls need no UNSAFE. NATIVE and FOREIGN are
   contextual, like CLASS, so they stay ordinary
   identifiers everywhere else. */
void freya_parser_parse_bodyless_function(Parser *parser,
                                    FreyaProgram *program,
                                    int is_pub, int is_native,
                                    int is_overload,
                                    int is_generic) {
    FreyaSpan span = peek(parser)->span;
    const FreyaToken *name;
    FreyaFunction function;
    if (is_native) {
        advance(parser); /* native */
        freya_parser_expect(parser, FREYA_TOK_FUNCTION,
               "'FUNCTION' after 'NATIVE'");
    } else {
        freya_parser_expect(parser, FREYA_TOK_UNSAFE,
               "'UNSAFE' before 'FOREIGN' in a foreign "
               "function declaration");
        freya_parser_expect_word(parser, "FOREIGN",
                                 "'FOREIGN' in a foreign "
                                 "function declaration");
        freya_parser_expect(parser, FREYA_TOK_FUNCTION,
               "'FUNCTION' after 'FOREIGN'");
    }
    name = freya_parser_expect(parser, FREYA_TOK_IDENT,
                               "a function name");
    freya_parser_init_function(&function, name->text, span);
    freya_parser_take_annotations(parser, &function.annotations);
    function.is_pub = is_pub;
    function.is_overload = is_overload;
    function.is_foreign = !is_native;
    function.is_native = is_native;
    if (is_native) {
        function.native_name = name->text;
        /* Assigned by the checker, after every synthesized
           native declaration, so a source declaration never
           selects a callback registered for another name. */
        function.native_index = (size_t)-1;
    } else {
        function.foreign_symbol = name->text;
    }
    function.has_body = 0;
    /* A where clause is parsed so the checker can name the
       restriction: a native or foreign signature is one
       concrete callback signature. */
    if (is_native) {
        parse_params(parser, &function.params);
    } else {
        parse_params_variadic(parser, &function.params,
                              &function.is_foreign_variadic);
    }
    freya_parser_parse_where_clause(parser, &function.type_params,
                                    is_generic, span, "FUNCTION");
    if (check(parser, FREYA_TOK_NEWLINE) ||
        check(parser, FREYA_TOK_EOF) ||
        (check(parser, FREYA_TOK_IDENT) &&
         strcmp(peek(parser)->text, "FROM") == 0)) {
        function.return_type =
            freya_parser_new_type(parser, FREYA_TYPE_ERROR, span);
        function.return_annotation_missing = 1;
    } else {
        freya_parser_expect_word(parser, "RETURNS",
                                 "'RETURNS' before the return type");
        function.return_type = freya_parser_parse_return_type(
            parser, &function.return_is_reference);
    }
    if (!is_native) {
        const FreyaToken *library;
        if (!at_word(parser, 0, "FROM") ||
            !at_word(parser, 1, "LIBRARY")) {
            freya_parser_error_at(parser, peek(parser)->span,
                FREYA_DIAG_PARSE_EXPECTED,
                     "expected a library clause after the "
                     "foreign return type, as in FROM LIBRARY "
                     "\"c\"");
        } else {
            advance(parser); /* from */
            advance(parser); /* library */
        }
        library = freya_parser_expect(
            parser, FREYA_TOK_STRING,
            "a library name string after 'FROM LIBRARY'");
        function.foreign_library = library->text;
        if (at_word(parser, 0, "SYMBOL")) {
            const FreyaToken *symbol;
            advance(parser); /* symbol */
            symbol = freya_parser_expect(
                parser, FREYA_TOK_STRING,
                "a C symbol name string after 'SYMBOL'");
            function.foreign_symbol = symbol->text;
        }
    }
    FREYA_VEC_PUSH(parser->arena, &program->functions,
                   FreyaFunction, function);
}

/* Optional field initializer: '=' expression after the field
   type. The expression is stored on the field and checked in
   the declaring module scope; it is not a default parameter
   value and may be any expression of the field type. */
static void parse_field_initializer(Parser *parser,
                                    FreyaStructField *field) {
    if (match(parser, FREYA_TOK_ASSIGN)) {
        skip_newlines(parser);
        parser->depth++;
        field->initializer = freya_parser_parse_expr(parser);
        parser->depth--;
    }
}

void freya_parser_parse_struct(Parser *parser, FreyaProgram *program,
                         int is_pub, int is_generic) {
    FreyaSpan span = advance(parser)->span; /* STRUCTURE */
    const FreyaToken *name = freya_parser_expect(parser, FREYA_TOK_IDENT, "a structure name");
    FreyaStructDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text;
    decl.span = span;
    decl.is_pub = is_pub;
    freya_parser_take_annotations(parser, &decl.annotations);
    decl.representation =
        freya_representation_from_annotations(&decl.annotations);
    freya_parser_parse_where_clause(parser, &decl.type_params,
                                    is_generic, span, "STRUCTURE");
    freya_vec_init(&decl.fields, sizeof(FreyaStructField));
    freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the structure name");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
        const FreyaToken *field_name;
        FreyaStructField field;
        int field_pub = 1;
        size_t member_offset;
        freya_parser_parse_doc_prefix(parser, program);
        if (check(parser, FREYA_TOK_END) ||
            check(parser, FREYA_TOK_EOF)) {
            freya_parser_reject_pending_doc(
                parser, "the end of the structure");
            break;
        }
        member_offset = peek(parser)->span.offset;
        {
            FreyaSpan field_span = peek(parser)->span;
            int written =
                freya_parser_parse_visibility(parser, &field_pub);
            freya_parser_require_visibility(
                parser, written, field_span, "structure field",
                "write 'PUBLIC MUTABLE VALUE FIELD name: TYPE' or "
                "'PRIVATE MUTABLE VALUE FIELD name: TYPE'");
            if (!written) {
                field_pub = 1;
            }
        }
        freya_parser_parse_doc_prefix(parser, program);
        memset(&field, 0, sizeof field);
        if (check(parser, FREYA_TOK_IDENT) &&
            strcmp(peek(parser)->text, "STATIC") == 0 &&
            peek_at(parser, 1)->kind != FREYA_TOK_COLON) {
            freya_parser_error_ex(
                parser, peek(parser)->span,
                FREYA_DIAG_PARSE_INVALID_DECLARATION,
                "static fields do not exist",
                "declare an instance field, as in 'public field name: "
                "type' or 'public reference field name: type'",
                "Freya has no static fields; 'REFERENCE' does not "
                "add one");
            advance(parser); /* static */
        }
        freya_parser_parse_field_prefix(parser, &field.is_mutable,
                                       &field.is_reference);
        field_name =
            freya_parser_expect(parser, FREYA_TOK_IDENT, "a field name");
        freya_parser_take_annotations(parser, &field.annotations);
        field.name = field_name->text;
        field.span = field_name->span;
        if (check(parser, FREYA_TOK_NEWLINE) ||
            check(parser, FREYA_TOK_END) ||
            check(parser, FREYA_TOK_EOF)) {
            char help[160];
            snprintf(help, sizeof help,
                     "write '%s: TYPE' with the field type",
                     field.name != NULL ? field.name : "FIELD");
            freya_parser_error_ex(
                parser, field.span,
                    FREYA_DIAG_PARSE_EXPECTED, "missing type annotation", help,
                "missing type annotation for field: expected "
                "'name: TYPE', found a field name alone");
            field.type = freya_parser_new_type(
                parser, FREYA_TYPE_ERROR, field.span);
        } else {
            freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the field name");
            field.type = freya_parser_parse_type(parser);
            parse_field_initializer(parser, &field);
        }
        field.is_pub = field_pub;
        FREYA_VEC_PUSH(parser->arena, &decl.fields, FreyaStructField, field);
        freya_parser_attach_member_doc(parser, program,
                                       member_offset, decl.name,
                                       field.name);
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
    freya_parser_expect_named_end(parser, "STRUCTURE", decl.name, span);
    FREYA_VEC_PUSH(parser->arena, &program->structs, FreyaStructDecl, decl);
}


void freya_parser_parse_enum(Parser *parser, FreyaProgram *program, int is_pub, int is_generic) {
    FreyaSpan span = advance(parser)->span; /* enum */
    const FreyaToken *name = freya_parser_expect(parser, FREYA_TOK_IDENT, "an enumeration name");
    FreyaEnumDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text;
    decl.span = span;
    decl.is_pub = is_pub;
    freya_parser_take_annotations(parser, &decl.annotations);
    freya_parser_parse_where_clause(parser, &decl.type_params,
                                    is_generic, span, "ENUMERATION");
    freya_vec_init(&decl.variants, sizeof(FreyaEnumVariant));
    freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the enumeration name");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
        const FreyaToken *variant_name;
        FreyaEnumVariant variant;
        size_t member_offset;
        freya_parser_parse_doc_prefix(parser, program);
        if (check(parser, FREYA_TOK_END) ||
            check(parser, FREYA_TOK_EOF)) {
            freya_parser_reject_pending_doc(
                parser, "the end of the enumeration");
            break;
        }
        member_offset = peek(parser)->span.offset;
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
        freya_parser_attach_member_doc(parser, program,
                                       member_offset, decl.name,
                                       variant.name);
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
    freya_parser_expect_named_end(parser, "ENUMERATION", decl.name,
                                  span);
    FREYA_VEC_PUSH(parser->arena, &program->enums, FreyaEnumDecl, decl);
}

void freya_parser_parse_trait(Parser *parser, FreyaProgram *program,
                        int is_pub, int is_generic) {
    FreyaSpan span = advance(parser)->span; /* trait */
    const FreyaToken *name =
        freya_parser_expect(parser, FREYA_TOK_IDENT, "a trait name");
    FreyaTraitDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text;
    decl.span = span;
    decl.is_pub = is_pub;
    freya_parser_take_annotations(parser, &decl.annotations);
    freya_parser_parse_where_clause(parser, &decl.type_params,
                                    is_generic, span, "TRAIT");
    freya_vec_init(&decl.supertraits, sizeof(FreyaBound));
    freya_vec_init(&decl.methods, sizeof(FreyaFunction));
    freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the trait name");
    if (check(parser, FREYA_TOK_IDENT)) {
        /* Supertraits: trait Named: Show + Eq: -- trait references
           separated by '+' and closed by a second ':'. Speculative:
           anything else rolls back to the body, which diagnoses a
           stray identifier as a non-function member. */
        size_t saved_pos = parser->pos;
        FreyaDiagMark saved_diags = freya_diag_mark(parser->diags);
        int saved_failed = parser->failed;
        int saved_suppress = parser->suppress;
        size_t saved_errors = parser->error_count;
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
            freya_diag_rollback(parser->arena, parser->diags, saved_diags);
            parser->failed = saved_failed;
            parser->suppress = saved_suppress;
            parser->error_count = saved_errors;
        }
    }
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
        int method_pub;
        size_t member_offset;
        freya_parser_parse_doc_prefix(parser, program);
        if (check(parser, FREYA_TOK_END) ||
            check(parser, FREYA_TOK_EOF)) {
            freya_parser_reject_pending_doc(
                parser, "the end of the trait");
            break;
        }
        member_offset = peek(parser)->span.offset;
        {
            FreyaSpan visibility_span = peek(parser)->span;
            int written =
                freya_parser_parse_visibility(parser, &method_pub);
            freya_parser_require_visibility(
                parser, written, visibility_span, "trait method",
                "declare the trait method 'PUBLIC'; a trait "
                "is a public contract");
            if (!written) {
                method_pub = 1;
            } else if (!method_pub) {
                freya_parser_error_ex_recoverable(
                    parser, visibility_span,
                    FREYA_DIAG_PARSE_VISIBILITY,
                    "trait methods are public",
                    "declare the trait method 'PUBLIC'; a trait "
                    "is a public contract",
                    "a trait method cannot be 'PRIVATE'; trait "
                    "methods are public");
                method_pub = 1;
            }
        }
        freya_parser_parse_doc_prefix(parser, program);
        if (parse_method_into(parser, &decl.methods, method_pub,
                              1, 0)) {
            const FreyaFunction *method =
                (const FreyaFunction *)freya_vec_get(
                    &decl.methods, decl.methods.count - 1);
            freya_parser_attach_member_doc(
                parser, program, member_offset, decl.name,
                method_display_name(method));
        } else {
            freya_parser_clear_pending_doc(parser);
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
    freya_parser_expect_named_end(parser, "TRAIT", decl.name, span);
    FREYA_VEC_PUSH(parser->arena, &program->traits, FreyaTraitDecl, decl);
}

/* The name an implement block closes with: the receiver
   type's base name, so 'IMPLEMENT Show FOR Box OF T' and an
   inherent 'IMPLEMENT Box OF T' both close
   'END IMPLEMENT Box', and a primitive receiver closes with
   its type word, as in 'END IMPLEMENT string'. */
static const char *implement_end_name(const FreyaType *receiver) {
    if (receiver == NULL) {
        return NULL;
    }
    if (receiver->struct_name != NULL) {
        return receiver->struct_name;
    }
    switch (receiver->kind) {
    case FREYA_TYPE_VOID: return "void";
    case FREYA_TYPE_INTEGER: return "integer";
    case FREYA_TYPE_FLOAT: return "float";
    case FREYA_TYPE_CHARACTER: return "character";
    case FREYA_TYPE_BOOLEAN: return "boolean";
    case FREYA_TYPE_STRING: return "string";
    case FREYA_TYPE_ARRAY: return "ARRAY";
    case FREYA_TYPE_MAP: return "Map";
    case FREYA_TYPE_SET: return "Set";
    case FREYA_TYPE_FUTURE: return "Future";
    case FREYA_TYPE_TASK: return "Task";
    case FREYA_TYPE_CHANNEL: return "Channel";
    case FREYA_TYPE_JOIN_HANDLE: return "JoinHandle";
    case FREYA_TYPE_PTR: return "pointer";
    case FREYA_TYPE_CALLBACK: return "Callback";
    case FREYA_TYPE_ITERATOR: return "Iterator";
    default: return NULL;
    }
}

void freya_parser_parse_implement(Parser *parser, FreyaProgram *program, int is_generic) {
    FreyaSpan span = advance(parser)->span; /* implement */
    FreyaImplementDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.span = span;
    freya_vec_init(&decl.trait_args, sizeof(FreyaType *));
    if (check(parser, FREYA_TOK_IDENT)) {
        /* Speculatively parse a trait reference; commit only when
           'for' follows, so implement Box<integer>: stays an inherent implement. */
        size_t saved_pos = parser->pos;
        FreyaDiagMark saved_diags = freya_diag_mark(parser->diags);
        int saved_failed = parser->failed;
        int saved_suppress = parser->suppress;
        size_t saved_errors = parser->error_count;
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
            freya_diag_rollback(parser->arena, parser->diags, saved_diags);
            parser->failed = saved_failed;
            parser->suppress = saved_suppress;
            parser->error_count = saved_errors;
            decl.receiver = freya_parser_parse_type(parser);
        }
    } else {
        decl.receiver = freya_parser_parse_type(parser);
    }
    freya_vec_init(&decl.methods, sizeof(FreyaFunction));
    freya_parser_parse_where_clause(parser, &decl.type_params,
                                    is_generic, span, "IMPLEMENT");
    freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the implement receiver type");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
        int is_pub;
        size_t member_offset;
        freya_parser_parse_doc_prefix(parser, program);
        if (check(parser, FREYA_TOK_END) ||
            check(parser, FREYA_TOK_EOF)) {
            freya_parser_reject_pending_doc(
                parser, "the end of the implement block");
            break;
        }
        member_offset = peek(parser)->span.offset;
        {
            FreyaSpan visibility_span = peek(parser)->span;
            int written =
                freya_parser_parse_visibility(parser, &is_pub);
            freya_parser_require_visibility(
                parser, written, visibility_span, "implement method",
                decl.trait_name != NULL
                    ? "declare the method 'PUBLIC'; it "
                      "implements a public trait contract"
                    : "write 'PUBLIC FUNCTION ...' or "
                      "'PRIVATE FUNCTION ...'");
            if (!written) {
                is_pub = 1;
            } else if (!is_pub && decl.trait_name != NULL) {
                freya_parser_error_ex_recoverable(
                    parser, visibility_span,
                    FREYA_DIAG_PARSE_VISIBILITY,
                    "trait methods are public",
                    "declare the method 'PUBLIC'; it implements "
                    "a public trait contract",
                    "a trait implementation method cannot be "
                    "'PRIVATE'; trait methods are public");
                is_pub = 1;
            }
        }
        freya_parser_parse_doc_prefix(parser, program);
        if (parse_method_into(parser, &decl.methods, is_pub, 0,
                              0)) {
            const FreyaFunction *method =
                (const FreyaFunction *)freya_vec_get(
                    &decl.methods, decl.methods.count - 1);
            freya_parser_attach_member_doc(
                parser, program, member_offset,
                implement_end_name(decl.receiver),
                method_display_name(method));
        } else {
            freya_parser_clear_pending_doc(parser);
            freya_parser_error_at(parser, peek(parser)->span,
                FREYA_DIAG_PARSE_INVALID_DECLARATION,
                     "an implement block may contain only function declarations");
        }
        if (parser->suppress) {
            freya_parser_synchronize_member(parser);
            continue;
        }
        skip_newlines(parser);
    }
    freya_parser_expect_named_end(
        parser, "IMPLEMENT",
        implement_end_name(decl.receiver),
        span);
    FREYA_VEC_PUSH(parser->arena, &program->implement_blocks, FreyaImplementDecl, decl);
}


/* Class sugar. A class desugars in the parser to a struct
   declaration plus one inherent implement (the class body): fields are
   struct fields with member visibility, methods are inherent implement
   methods, a constructor is a static method named new, a property
   getter is an inherent method named for the property, and a
   property setter is a mutable-variable-self method named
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
        strcmp(type->struct_name, "SELF") == 0 &&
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

/* SELF as a type inside a class field initializer means the
   class type, exactly as in the field type itself. Walk every
   type the initializer expression carries: type arguments,
   lambda signatures and bodies, match arms, and nested
   constructions. A SELF value reference is left alone; the
   checker rejects it in an initializer. */
static void rewrite_self_expr(Parser *parser, FreyaExpr *expr,
                              const FreyaStructDecl *decl);
static void rewrite_self_stmt(Parser *parser, FreyaStmt *stmt,
                              const FreyaStructDecl *decl) {
    size_t i;
    if (stmt == NULL) {
        return;
    }
    rewrite_self_type(parser, stmt->declared, decl);
    rewrite_self_expr(parser, stmt->expr, decl);
    rewrite_self_expr(parser, stmt->target, decl);
    rewrite_self_expr(parser, stmt->range_end, decl);
    for (i = 0; i < stmt->branches.count; i++) {
        FreyaBranch *branch =
            (FreyaBranch *)freya_vec_get(&stmt->branches, i);
        size_t j;
        rewrite_self_expr(parser, branch->condition, decl);
        for (j = 0; j < branch->body.count; j++) {
            rewrite_self_stmt(
                parser,
                *(FreyaStmt **)freya_vec_get(&branch->body, j),
                decl);
        }
    }
    for (i = 0; i < stmt->body.count; i++) {
        rewrite_self_stmt(
            parser, *(FreyaStmt **)freya_vec_get(&stmt->body, i),
            decl);
    }
    for (i = 0; i < stmt->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&stmt->arms, i);
        size_t j;
        rewrite_self_expr(parser, arm->guard, decl);
        rewrite_self_expr(parser, arm->value, decl);
        for (j = 0; j < arm->body.count; j++) {
            rewrite_self_stmt(
                parser,
                *(FreyaStmt **)freya_vec_get(&arm->body, j), decl);
        }
    }
    for (i = 0; i < stmt->select_arms.count; i++) {
        FreyaSelectArm *arm =
            (FreyaSelectArm *)freya_vec_get(&stmt->select_arms, i);
        size_t j;
        rewrite_self_expr(parser, arm->channel, decl);
        rewrite_self_expr(parser, arm->value, decl);
        for (j = 0; j < arm->body.count; j++) {
            rewrite_self_stmt(
                parser,
                *(FreyaStmt **)freya_vec_get(&arm->body, j), decl);
        }
    }
    for (i = 0; i < stmt->type_args.count; i++) {
        rewrite_self_type(
            parser,
            *(FreyaType **)freya_vec_get(&stmt->type_args, i), decl);
    }
    for (i = 0; i < stmt->bindings.count; i++) {
        FreyaBinding *binding =
            (FreyaBinding *)freya_vec_get(&stmt->bindings, i);
        rewrite_self_type(parser, binding->type, decl);
    }
}

static void rewrite_self_expr(Parser *parser, FreyaExpr *expr,
                              const FreyaStructDecl *decl) {
    size_t i;
    if (expr == NULL) {
        return;
    }
    for (i = 0; i < expr->type_args.count; i++) {
        rewrite_self_type(
            parser,
            *(FreyaType **)freya_vec_get(&expr->type_args, i), decl);
    }
    rewrite_self_expr(parser, expr->left, decl);
    rewrite_self_expr(parser, expr->right, decl);
    for (i = 0; i < expr->args.count; i++) {
        rewrite_self_expr(
            parser, *(FreyaExpr **)freya_vec_get(&expr->args, i),
            decl);
    }
    for (i = 0; i < expr->fields.count; i++) {
        FreyaFieldInit *init =
            (FreyaFieldInit *)freya_vec_get(&expr->fields, i);
        rewrite_self_expr(parser, init->value, decl);
    }
    for (i = 0; i < expr->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&expr->arms, i);
        size_t j;
        rewrite_self_expr(parser, arm->guard, decl);
        rewrite_self_expr(parser, arm->value, decl);
        for (j = 0; j < arm->body.count; j++) {
            rewrite_self_stmt(
                parser,
                *(FreyaStmt **)freya_vec_get(&arm->body, j), decl);
        }
    }
    if (expr->lambda != NULL) {
        rewrite_self_signature(parser, expr->lambda, decl);
        for (i = 0; i < expr->lambda->body.count; i++) {
            rewrite_self_stmt(
                parser,
                *(FreyaStmt **)freya_vec_get(
                    &expr->lambda->body, i),
                decl);
        }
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
   is known: mutable variable SELF = NEW Class() before the
   written body, return SELF after it. The construction carries
   no field arguments: a parameter whose name matches a field
   assigns nothing by itself, and an omitted field takes its
   field initializer, evaluated in declaration order, or an
   internal placeholder that the checker definite assignment
   analysis proves is assigned by a direct BIND to SELF.field
   before any read or constructor exit. */
void freya_parser_finish_constructor(Parser *parser,
                                     FreyaFunction *function,
                               const FreyaStructDecl *decl) {
    FreyaExpr *literal = freya_parser_new_expr(parser, FREYA_EXPR_CONSTRUCTION,
                                  function->span);
    FreyaStmt *prologue = freya_parser_new_stmt(parser, FREYA_STMT_VARIABLE, function->span);
    prologue->is_mutable = 1; /* mutable variable SELF */
    FreyaStmt *epilogue =
        freya_parser_new_stmt(parser, FREYA_STMT_RETURN, function->span);
    FreyaExpr *self_name = freya_parser_new_expr(parser, FREYA_EXPR_NAME, function->span);
    FreyaVec body;
    size_t i;
    literal->text = decl->name;
    literal->is_constructor_construction = 1;
    for (i = 0; i < decl->type_params.count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(&decl->type_params, i);
        FreyaType *arg = freya_parser_new_type(parser, FREYA_TYPE_STRUCT, param->span);
        arg->struct_name = param->name;
        FREYA_VEC_PUSH(parser->arena, &literal->type_args, FreyaType *,
                       arg);
    }
    prologue->name = "SELF";
    prologue->name_span = function->span;
    prologue->declared = class_self_type(parser, decl, function->span);
    prologue->expr = literal;
    self_name->text = "SELF";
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
                        int is_pub, int is_generic) {
    FreyaSpan span = advance(parser)->span; /* class */
    const FreyaToken *name = freya_parser_expect(parser, FREYA_TOK_IDENT, "a class name");
    FreyaStructDecl decl;
    FreyaImplementDecl implement;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text;
    decl.span = span;
    decl.is_pub = is_pub;
    decl.is_class = 1;
    freya_parser_take_annotations(parser, &decl.annotations);
    decl.representation =
        freya_representation_from_annotations(&decl.annotations);
    freya_parser_parse_where_clause(parser, &decl.type_params,
                                    is_generic, span, "CLASS");
    freya_vec_init(&decl.fields, sizeof(FreyaStructField));
    memset(&implement, 0, sizeof implement);
    implement.span = span;
    implement.is_class_body = 1;
    implement.type_params = clone_type_params(parser, &decl.type_params);
    freya_vec_init(&implement.trait_args, sizeof(FreyaType *));
    freya_vec_init(&implement.methods, sizeof(FreyaFunction));
    implement.receiver = class_self_type(parser, &decl, span);
    freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the class name");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
        int member_pub;
        int member_generic = 0;
        size_t member_offset;
        size_t fields_before = decl.fields.count;
        size_t methods_before = implement.methods.count;
        freya_parser_parse_doc_prefix(parser, program);
        if (check(parser, FREYA_TOK_END) ||
            check(parser, FREYA_TOK_EOF)) {
            freya_parser_reject_pending_doc(
                parser, "the end of the class");
            break;
        }
        member_offset = peek(parser)->span.offset;
        {
            FreyaSpan member_span = peek(parser)->span;
            int written =
                freya_parser_parse_visibility(parser, &member_pub);
            int recognized =
                check(parser, FREYA_TOK_FUNCTION) ||
                check(parser, FREYA_TOK_ASYNC) ||
                check(parser, FREYA_TOK_IDENT) ||
                check(parser, FREYA_TOK_AT);
            if (recognized) {
                freya_parser_require_visibility(
                    parser, written, member_span, "class member",
                    "write 'PRIVATE', 'PUBLIC', or 'EXPORT' before the "
                    "field, method, property, static method, or "
                    "CONSTRUCTOR");
            }
        }
        freya_parser_parse_doc_prefix(parser, program);
        if (member_is(parser, "GENERIC") &&
            (peek_at(parser, 1)->kind == FREYA_TOK_FUNCTION ||
             peek_at(parser, 1)->kind == FREYA_TOK_ASYNC ||
             peek_at(parser, 1)->kind == FREYA_TOK_GENERATOR ||
             (peek_at(parser, 1)->kind == FREYA_TOK_IDENT &&
              (strcmp(peek_at(parser, 1)->text, "OVERLOAD") == 0 ||
               strcmp(peek_at(parser, 1)->text, "STATIC") == 0)))) {
            advance(parser); /* generic */
            member_generic = 1;
        }
        if (member_is(parser, "OVERLOAD") &&
            ((strcmp(peek_at(parser, 1)->text, "CONSTRUCTOR") == 0 &&
              peek_at(parser, 2)->kind == FREYA_TOK_LPAREN) ||
             (strcmp(peek_at(parser, 1)->text, "PROPERTY") == 0 &&
              peek_at(parser, 2)->kind == FREYA_TOK_IDENT))) {
            /* Constructors and properties cannot be
               overloaded; diagnose the marker and parse the
               member as written so recovery does not
               cascade. */
            freya_parser_error_ex_recoverable(
                parser, peek(parser)->span,
                FREYA_DIAG_OVERLOAD_INVALID,
                "constructors and properties cannot be "
                "overloaded",
                "declare one constructor, and give distinct "
                "names to distinct properties",
                "a constructor or property cannot carry the "
                "'OVERLOAD' marker");
            advance(parser); /* overload */
        }
        if (member_is(parser, "STATIC") &&
            peek_at(parser, 1)->kind == FREYA_TOK_IDENT &&
            strcmp(peek_at(parser, 1)->text, "REFERENCE") == 0) {
            freya_parser_error_ex(
                parser, peek(parser)->span,
                FREYA_DIAG_PARSE_INVALID_DECLARATION,
                "static fields do not exist",
                "declare an instance field, as in 'public "
                "reference name: type'",
                "Freya has no static fields; 'REFERENCE' does not "
                "add one");
            advance(parser); /* static; field branch follows */
        }
        if (member_is(parser, "STATIC") &&
            (peek_at(parser, 1)->kind == FREYA_TOK_FUNCTION ||
             peek_at(parser, 1)->kind == FREYA_TOK_ASYNC ||
             peek_at(parser, 1)->kind == FREYA_TOK_GENERATOR ||
             (peek_at(parser, 1)->kind == FREYA_TOK_IDENT &&
              strcmp(peek_at(parser, 1)->text, "OVERLOAD") == 0))) {
            advance(parser); /* static */
            if (parse_method_into(parser, &implement.methods,
                                  member_pub, 0, member_generic)) {
                last_method(&implement.methods)->is_class_member = 1;
                last_method(&implement.methods)->is_static = 1;
                rewrite_self_signature(
                    parser, last_method(&implement.methods), &decl);
            }
        } else if (member_is(parser, "PROPERTY") &&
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
            if (member_is(parser, "SET") &&
                peek_at(parser, 1)->kind == FREYA_TOK_LPAREN) {
                char buffer[256];
                FreyaParam self_param;
                advance(parser); /* set */
                function.is_property_setter = 1;
                snprintf(buffer, sizeof buffer, "$set$%s", prop_name->text);
                function.name = freya_arena_strdup(parser->arena, buffer);
                memset(&self_param, 0, sizeof self_param);
                self_param.name = "SELF";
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
                function.return_type = freya_parser_parse_return_type(
                    parser, &function.return_is_reference);
                memset(&self_param, 0, sizeof self_param);
                self_param.name = "SELF";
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
            freya_parser_expect_named_end(parser, "PROPERTY",
                                          prop_name->text,
                                          member_span);
            FREYA_VEC_PUSH(parser->arena, &implement.methods, FreyaFunction,
                           function);
        } else if (member_is(parser, "CONSTRUCTOR") &&
                   peek_at(parser, 1)->kind == FREYA_TOK_LPAREN) {
            FreyaSpan member_span = advance(parser)->span; /* constructor */
            FreyaFunction function;
            freya_parser_init_function(&function, "NEW", member_span);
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
                freya_parser_expect_named_end(parser, "CONSTRUCTOR",
                                              NULL, member_span);
            }
            FREYA_VEC_PUSH(parser->arena, &implement.methods, FreyaFunction,
                           function);
        } else if (check(parser, FREYA_TOK_FUNCTION) ||
                   check(parser, FREYA_TOK_GENERATOR) ||
                   (check(parser, FREYA_TOK_ASYNC) &&
                    peek_at(parser, 1)->kind == FREYA_TOK_FUNCTION) ||
                   (member_is(parser, "OVERLOAD") &&
                    (peek_at(parser, 1)->kind ==
                         FREYA_TOK_FUNCTION ||
                     peek_at(parser, 1)->kind == FREYA_TOK_ASYNC ||
                     peek_at(parser, 1)->kind ==
                         FREYA_TOK_GENERATOR))) {
            if (parse_method_into(parser, &implement.methods,
                                  member_pub, 0, member_generic)) {
                last_method(&implement.methods)->is_class_member = 1;
                rewrite_self_signature(
                    parser, last_method(&implement.methods), &decl);
            }
        } else if (check(parser, FREYA_TOK_IDENT) ||
                   check(parser, FREYA_TOK_MUTABLE)) {
            FreyaStructField field;
            const FreyaToken *field_name;
            memset(&field, 0, sizeof field);
            freya_parser_parse_field_prefix(parser, &field.is_mutable,
                                           &field.is_reference);
            field_name =
                freya_parser_expect(parser, FREYA_TOK_IDENT,
                                    "a field name");
            freya_parser_take_annotations(parser,
                                          &field.annotations);
            field.name = field_name->text;
            field.span = field_name->span;
            if (check(parser, FREYA_TOK_NEWLINE) ||
                check(parser, FREYA_TOK_END) ||
                check(parser, FREYA_TOK_EOF)) {
                char help[160];
                snprintf(help, sizeof help,
                         "write '%s: TYPE' with the field type",
                         field.name);
                freya_parser_error_ex(
                    parser, field.span,
                        FREYA_DIAG_PARSE_EXPECTED, "missing type annotation",
                    help,
                    "missing type annotation for field: expected "
                    "'name: TYPE', found a field name alone");
                field.type = freya_parser_new_type(
                    parser, FREYA_TYPE_ERROR, field.span);
            } else {
                freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the field name");
                field.type = freya_parser_parse_type(parser);
                parse_field_initializer(parser, &field);
            }
            field.is_pub = member_pub;
            rewrite_self_type(parser, field.type, &decl);
            rewrite_self_expr(parser, field.initializer, &decl);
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
        if (implement.methods.count > methods_before) {
            freya_parser_attach_member_doc(
                parser, program, member_offset, decl.name,
                method_display_name(
                    last_method(&implement.methods)));
        } else if (decl.fields.count > fields_before) {
            const FreyaStructField *field =
                (const FreyaStructField *)freya_vec_get(
                    &decl.fields, decl.fields.count - 1);
            freya_parser_attach_member_doc(parser, program,
                                           member_offset,
                                           decl.name,
                                           field->name);
        } else {
            freya_parser_clear_pending_doc(parser);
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
    freya_parser_expect_named_end(parser, "CLASS", decl.name, span);
    {
        size_t i;
        for (i = 0; i < implement.methods.count; i++) {
            FreyaFunction *method =
                (FreyaFunction *)freya_vec_get(&implement.methods, i);
            if (method->is_constructor) {
                freya_parser_finish_constructor(parser, method, &decl);
            }
        }
    }
    FREYA_VEC_PUSH(parser->arena, &program->structs, FreyaStructDecl, decl);
    if (implement.methods.count > 0) {
        FREYA_VEC_PUSH(parser->arena, &program->implement_blocks, FreyaImplementDecl, implement);
    }
}

/* One segment of a crate-qualified module path. async is a
   contextual keyword, so a crate or module may carry that
   name exactly as an alias may. Returns the segment text, or
   NULL when the expectation failed and the diagnostic is
   already recorded. */
static const char *parse_path_segment(Parser *parser,
                                      const char *what) {
    const FreyaToken *segment =
        check(parser, FREYA_TOK_ASYNC)
            ? advance(parser)
            : freya_parser_expect(parser, FREYA_TOK_IDENT, what);
    return segment->kind == FREYA_TOK_IDENT ||
                   segment->kind == FREYA_TOK_ASYNC
               ? segment->text
               : NULL;
}

/* A crate-qualified module path: segment (:: segment)*, stored
   joined by "::". NULL when a segment was malformed. */
static const char *parse_module_path(Parser *parser) {
    const char *segment = parse_path_segment(
        parser, "a crate or module name");
    FreyaQualifiedName path;
    if (segment == NULL) {
        return NULL;
    }
    freya_parser_qualified_init(&path);
    freya_parser_qualified_push(parser, &path, segment);
    while (match(parser, FREYA_TOK_COLONCOLON)) {
        segment =
            parse_path_segment(parser, "a module name after '::'");
        if (segment == NULL) {
            return NULL;
        }
        freya_parser_qualified_push(parser, &path, segment);
    }
    return freya_parser_qualified_join(
        parser, &path, freya_parser_qualified_count(&path));
}

/* The contextual 'from' of an import or uses declaration. */
static void parse_declaration_newline(Parser *parser,
                                      const char *what) {
    if (check(parser, FREYA_TOK_NEWLINE)) {
        skip_newlines(parser);
    } else if (!check(parser, FREYA_TOK_EOF)) {
        char message[96];
        snprintf(message, sizeof message,
                 "a newline after the %s declaration", what);
        freya_parser_expect(parser, FREYA_TOK_NEWLINE, message);
    }
}

/* Whether the cursor starts an import declaration: the
   contextual FROM naming the parent module or crate, as in
   FROM std::build IMPORT Builder. FROM stays an ordinary
   identifier everywhere else. */
int freya_parser_at_from_import(const Parser *parser) {
    return at_word(parser, 0, "FROM");
}

/* The one import form:
       FROM std::build IMPORT Builder
       FROM std::build IMPORT Builder AS alias
       FROM std::build IMPORT Builder, Runner AS BuildRunner
       FROM std IMPORT build
       FROM std IMPORT build AS b
       FROM core IMPORT core
   Each item names a declaration of the module the path
   names, or a submodule of it; the loader resolves which,
   and a submodule wins over a same-named declaration. A
   crate root binds
   whole by naming itself from itself. There is no star
   item: every bound name is written. The visibility before
   FROM (bare and PRIVATE bind locally, PUBLIC and EXPORT
   re-export) applies to declaration items; a whole-module
   item carries none, because a module binding is never
   re-exported. Resolution goes through the module tree
   declared in build.frey, or the builtin std crate, never
   relative to the importing file. */
void freya_parser_parse_from_import(Parser *parser,
                                    FreyaProgram *program,
                                    int is_pub) {
    FreyaSpan statement_span = advance(parser)->span; /* FROM */
    const char *path;
    FreyaSpan parent_span;
    const char *separator;
    const char *crate_name;
    if (check(parser, FREYA_TOK_STRING)) {
        /* A string names no module. Plain error, then consume
           the rest of the declaration so recovery does not
           cascade into the following items. */
        freya_parser_error_at(parser, peek(parser)->span,
                              FREYA_DIAG_MODULE_INVALID_IMPORT,
                              "a string is not an import path");
        while (!check(parser, FREYA_TOK_NEWLINE) &&
               !check(parser, FREYA_TOK_EOF)) {
            advance(parser);
        }
        parse_declaration_newline(parser, "IMPORT");
        return;
    }
    {
        FreyaSpan parent_start = peek(parser)->span;
        path = parse_module_path(parser);
        parent_span = parent_start;
        if (path != NULL) {
            parent_span.length = strlen(path);
        }
    }
    if (!match(parser, FREYA_TOK_IMPORT)) {
        freya_parser_error_at(
            parser, peek(parser)->span,
            FREYA_DIAG_PARSE_EXPECTED,
            "expected 'IMPORT' after the module path in the "
            "import declaration");
        while (!check(parser, FREYA_TOK_NEWLINE) &&
               !check(parser, FREYA_TOK_EOF)) {
            advance(parser);
        }
        parse_declaration_newline(parser, "IMPORT");
        return;
    }
    separator = path == NULL ? NULL : strstr(path, "::");
    crate_name = path == NULL
                     ? ""
                     : separator == NULL
                           ? path
                           : freya_arena_strndup(
                                 parser->arena, path,
                                 (size_t)(separator - path));
    for (;;) {
        const FreyaToken *name_token;
        const char *name;
        const char *alias;
        FreyaSpan alias_span;
        FreyaImport import;
        FreyaUse use;
        if (check(parser, FREYA_TOK_STAR)) {
            freya_parser_error_at(
                parser, peek(parser)->span,
                FREYA_DIAG_MODULE_INVALID_IMPORT,
                "a star is not an import item; name every "
                "imported declaration or module");
            advance(parser);
            while (!check(parser, FREYA_TOK_NEWLINE) &&
                   !check(parser, FREYA_TOK_EOF)) {
                advance(parser);
            }
            parse_declaration_newline(parser, "IMPORT");
            return;
        }
        name_token =
            check(parser, FREYA_TOK_ASYNC)
                ? advance(parser)
                : freya_parser_expect(
                      parser, FREYA_TOK_IDENT,
                      "a declaration or module name after "
                      "'IMPORT'");
        name = name_token->kind == FREYA_TOK_IDENT ||
                       name_token->kind == FREYA_TOK_ASYNC
                   ? name_token->text
                   : NULL;
        alias = name;
        alias_span = name_token->span;
        if (match(parser, FREYA_TOK_AS)) {
            const FreyaToken *alias_token =
                check(parser, FREYA_TOK_ASYNC)
                    ? advance(parser)
                    : freya_parser_expect(parser, FREYA_TOK_IDENT,
                                          "a name after 'AS'");
            alias = alias_token->kind == FREYA_TOK_IDENT ||
                            alias_token->kind == FREYA_TOK_ASYNC
                        ? alias_token->text
                        : NULL;
            alias_span = alias_token->span;
        }
        if (path != NULL && name != NULL && alias != NULL) {
            /* One pending item: the import entry the loader
               resolves to a whole-module or declaration
               binding, and the use binding it activates when
               the item names a declaration. The synthetic
               alias no source identifier can spell, so a
               declaration binding never binds the module name
               beside it. */
            memset(&import, 0, sizeof import);
            import.path = path;
            import.from_path = path;
            import.crate_name = crate_name;
            import.item_name = name;
            import.alias = alias;
            import.is_pub = is_pub;
            import.span = name_token->span;
            import.name_span = name_token->span;
            import.alias_span = alias_span;
            import.statement_span = statement_span;
            import.parent_span = parent_span;
            FREYA_VEC_PUSH(parser->arena, &program->imports,
                           FreyaImport, import);
            memset(&use, 0, sizeof use);
            use.module_alias =
                freya_parser_join_qualified(parser, "$uses", path);
            use.name = name;
            use.as_name = alias;
            use.span = name_token->span;
            use.alias_span = alias_span;
            use.is_pub = is_pub;
            use.is_pending = 1;
            use.from_path = path;
            FREYA_VEC_PUSH(parser->arena, &program->uses, FreyaUse,
                           use);
        }
        if (!match(parser, FREYA_TOK_COMMA)) {
            break;
        }
    }
    parse_declaration_newline(parser, "IMPORT");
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
             kind == 0 ? "TEST" : kind == 1 ? "SETUP" : "TEARDOWN",
             parser->test_count++);
    function.name = freya_arena_strdup(parser->arena, internal);
    function.return_type = freya_parser_new_type(parser, FREYA_TYPE_VOID, span);
    if (kind == 0) {
        if (check(parser, FREYA_TOK_EMPTY)) {
            advance(parser); /* EMPTY */
            freya_parser_expect(parser, FREYA_TOK_STRING_KW,
                                "'STRING' after 'EMPTY'");
            function.test_name = "";
        } else {
            const FreyaToken *name = freya_parser_expect(
                parser, FREYA_TOK_STRING, "a test name string");
            function.test_name = name->text;
        }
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
    freya_parser_expect(parser, FREYA_TOK_END, "'END' to close the test block");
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
    if (strcmp(first->text, "TEST") == 0 &&
        (second->kind == FREYA_TOK_STRING ||
         second->kind == FREYA_TOK_EMPTY)) {
        *kind = 0;
        return 1;
    }
    if (second->kind == FREYA_TOK_COLON &&
        strcmp(first->text, "SETUP") == 0) {
        *kind = 1;
        return 1;
    }
    if (second->kind == FREYA_TOK_COLON &&
        strcmp(first->text, "TEARDOWN") == 0) {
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
void freya_parser_parse_constant(Parser *parser, FreyaProgram *program, int is_pub) {
    FreyaSpan span = peek(parser)->span;
    int is_mutable = 0;
    int is_reference = 0;
    const FreyaToken *name;
    FreyaConstantDecl decl;
    freya_parser_parse_binding_mode_restricted(
        parser, &is_mutable, &is_reference, NULL, 0, 0,
        "a constant binding");
    if (!match_word(parser, "CONSTANT")) {
        freya_parser_error_at(parser, peek(parser)->span,
                              FREYA_DIAG_PARSE_EXPECTED,
                              "expected 'CONSTANT' after the binding mode");
    }
    name = freya_parser_expect(parser, FREYA_TOK_IDENT, "a constant name");
    memset(&decl, 0, sizeof decl);
    decl.name = name->text; decl.span = span; decl.is_pub = is_pub;
    decl.name_span = name->span;
    decl.is_mutable = is_mutable;
    decl.is_reference = is_reference;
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
    FREYA_VEC_PUSH(parser->arena, &program->constants, FreyaConstantDecl, decl);
}

/* Builtin operator and iterator traits, declared synthetically in
   every module like Maybe; the loader keeps one copy. Signatures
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
    self_param.name = "SELF";
    self_param.span = decl.span;
    self_param.type = freya_parser_builtin_named_type(parser, "SELF");
    self_param.is_mutable = mutable_self;
    FREYA_VEC_PUSH(parser->arena, &method.params, FreyaParam, self_param);
    if (takes_other) {
        FreyaParam other;
        memset(&other, 0, sizeof other);
        other.name = "other";
        other.span = decl.span;
        other.type = freya_parser_builtin_named_type(parser, "SELF");
        FREYA_VEC_PUSH(parser->arena, &method.params, FreyaParam, other);
    }
    method.return_type = return_type;
    FREYA_VEC_PUSH(parser->arena, &decl.methods, FreyaFunction, method);
    FREYA_VEC_PUSH(parser->arena, &program->traits, FreyaTraitDecl, decl);
}

void freya_parser_add_builtin_traits(Parser *parser, FreyaProgram *program) {
    FreyaType *option_item;
    add_builtin_trait(parser, program, "Add", NULL, "add", 0, 1,
                      freya_parser_builtin_named_type(parser, "SELF"));
    add_builtin_trait(parser, program, "Sub", NULL, "sub", 0, 1,
                      freya_parser_builtin_named_type(parser, "SELF"));
    add_builtin_trait(parser, program, "Mul", NULL, "mul", 0, 1,
                      freya_parser_builtin_named_type(parser, "SELF"));
    add_builtin_trait(parser, program, "Div", NULL, "DIV", 0, 1,
                      freya_parser_builtin_named_type(parser, "SELF"));
    add_builtin_trait(parser, program, "Mod", NULL, "mod", 0, 1,
                      freya_parser_builtin_named_type(parser, "SELF"));
    add_builtin_trait(parser, program, "Neg", NULL, "neg", 0, 0,
                      freya_parser_builtin_named_type(parser, "SELF"));
    add_builtin_trait(parser, program, "Eq", NULL, "eq", 0, 1,
                      freya_parser_new_type(parser, FREYA_TYPE_BOOLEAN,
                               freya_span_make(0, 0, 1, 1)));
    add_builtin_trait(parser, program, "Ord", NULL, "cmp", 0, 1,
                      freya_parser_new_type(parser, FREYA_TYPE_INTEGER,
                               freya_span_make(0, 0, 1, 1)));
    /* Hash is a marker bound for map keys and set elements. The
       hash method is not callable; hashing is builtin for the
       hashable types and user implement_blocks are rejected. */
    add_builtin_trait(parser, program, "Hash", NULL, "hash", 0, 0,
                      freya_parser_new_type(parser, FREYA_TYPE_U64,
                               freya_span_make(0, 0, 1, 1)));
    option_item = freya_parser_builtin_named_type(parser, "Maybe");
    FREYA_VEC_PUSH(parser->arena, &option_item->type_args, FreyaType *,
                   freya_parser_builtin_named_type(parser, "Item"));
    add_builtin_trait(parser, program, "Iterator", "Item", "next", 1, 0,
                      option_item);
}

