#include "parser/internal.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Program entry point and token-slice parsing for macro
   fragments. */

FreyaParseResult freya_parse(FreyaArena *arena, const FreyaLexResult *lexed,
                             FreyaDiagList *diags) {
    Parser parser;
    FreyaParseResult result;
    parser.arena = arena;
    parser.tokens = (const FreyaToken *)lexed->tokens.items;
    parser.count = lexed->tokens.count;
    parser.pos = 0;
    parser.diags = diags;
    parser.failed = 0;
    parser.suppress = 0;
    parser.error_count = 0;
    parser.depth = 0;
    parser.block_depth = 0;
    parser.no_range = 0;
    parser.suppress_at = 0;
    parser.suppress_dot = 0;
    parser.allow_otherwise = 0;
    parser.test_count = 0;
    parser.has_pending_doc = 0;
    memset(&parser.pending_doc, 0, sizeof parser.pending_doc);
    freya_vec_init(&parser.pending_annotations,
                   sizeof(FreyaAnnotation));
    freya_vec_init(&result.program.imports, sizeof(FreyaImport));
    freya_vec_init(&result.program.uses, sizeof(FreyaUse));
    freya_vec_init(&result.program.functions, sizeof(FreyaFunction));
    freya_vec_init(&result.program.structs, sizeof(FreyaStructDecl));
    freya_vec_init(&result.program.enums, sizeof(FreyaEnumDecl));
    freya_vec_init(&result.program.implement_blocks, sizeof(FreyaImplementDecl));
    freya_vec_init(&result.program.traits, sizeof(FreyaTraitDecl));
    freya_vec_init(&result.program.aliases, sizeof(FreyaAliasDecl));
    freya_vec_init(&result.program.constants, sizeof(FreyaConstantDecl));
    freya_vec_init(&result.program.macros, sizeof(FreyaMacroDecl));
    freya_vec_init(&result.program.item_macros, sizeof(FreyaItemMacro));
    freya_vec_init(&result.program.comptime_functions,
                   sizeof(FreyaComptimeDecl));
    freya_vec_init(&result.program.annotation_decls,
                   sizeof(FreyaAnnotationDecl));
    freya_vec_init(&result.program.module_bindings,
                   sizeof(FreyaModuleBinding));
    freya_vec_init(&result.program.docs, sizeof(FreyaDocComment));
    {
        /* Builtin Maybe OF T: Some(T) | None. Declared here so every
           module sees the same generic enum; the loader keeps one
           copy when merging modules. */
        FreyaEnumDecl option;
        FreyaTypeParam param;
        FreyaEnumVariant some;
        FreyaEnumVariant none;
        FreyaType *payload;
        memset(&option, 0, sizeof option);
        option.name = "Maybe";
        option.is_pub = 1;
        option.is_builtin = 1;
        freya_vec_init(&option.type_params, sizeof(FreyaTypeParam));
        freya_vec_init(&option.variants, sizeof(FreyaEnumVariant));
        memset(&param, 0, sizeof param);
        param.name = "T";
        param.span = freya_span_make(0, 0, 1, 1);
        freya_vec_init(&param.bounds, sizeof(FreyaBound));
        FREYA_VEC_PUSH(arena, &option.type_params, FreyaTypeParam, param);
        payload = freya_parser_new_type(&parser, FREYA_TYPE_STRUCT, param.span);
        payload->struct_name = "T";
        memset(&some, 0, sizeof some);
        some.name = "Some";
        some.payload = payload;
        memset(&none, 0, sizeof none);
        none.name = "None";
        FREYA_VEC_PUSH(arena, &option.variants, FreyaEnumVariant, some);
        FREYA_VEC_PUSH(arena, &option.variants, FreyaEnumVariant, none);
        FREYA_VEC_PUSH(arena, &result.program.enums, FreyaEnumDecl, option);
    }
    {
        FreyaEnumDecl result_decl;
        FreyaStructDecl pair;
        const char *names[2] = {"T", "E"};
        const char *variants[2] = {"Success", "Failure"};
        size_t i;
        memset(&result_decl, 0, sizeof result_decl);
        result_decl.name = "Result"; result_decl.is_pub = 1;
        result_decl.is_builtin = 1;
        freya_vec_init(&result_decl.type_params, sizeof(FreyaTypeParam));
        freya_vec_init(&result_decl.variants, sizeof(FreyaEnumVariant));
        for (i = 0; i < 2; i++) {
            FreyaTypeParam param; FreyaEnumVariant variant; FreyaType *payload;
            memset(&param, 0, sizeof param);
            param.name = names[i]; param.span = freya_span_make(0,0,1,1);
            freya_vec_init(&param.bounds, sizeof(FreyaBound));
            FREYA_VEC_PUSH(arena, &result_decl.type_params, FreyaTypeParam, param);
            payload = freya_parser_new_type(&parser, FREYA_TYPE_STRUCT, param.span);
            payload->struct_name = names[i];
            memset(&variant, 0, sizeof variant);
            variant.name = variants[i]; variant.payload = payload;
            FREYA_VEC_PUSH(arena, &result_decl.variants, FreyaEnumVariant, variant);
        }
        FREYA_VEC_PUSH(arena, &result.program.enums, FreyaEnumDecl, result_decl);
        memset(&pair, 0, sizeof pair);
        pair.name = "Pair"; pair.is_pub = 1; pair.is_builtin = 1;
        freya_vec_init(&pair.type_params, sizeof(FreyaTypeParam));
        freya_vec_init(&pair.fields, sizeof(FreyaStructField));
        {
            const char *params[2] = {"A", "B"};
            const char *fields[2] = {"first", "second"};
            for (i = 0; i < 2; i++) {
                FreyaTypeParam param; FreyaStructField field; FreyaType *type;
                memset(&param, 0, sizeof param);
                memset(&field, 0, sizeof field);
                param.name = params[i]; param.span = freya_span_make(0,0,1,1);
                freya_vec_init(&param.bounds, sizeof(FreyaBound));
                FREYA_VEC_PUSH(arena, &pair.type_params, FreyaTypeParam, param);
                type = freya_parser_new_type(&parser, FREYA_TYPE_STRUCT, param.span);
                type->struct_name = params[i];
                field.name = fields[i]; field.span = param.span; field.type = type;
                field.is_pub = 1;
                FREYA_VEC_PUSH(arena, &pair.fields, FreyaStructField, field);
            }
        }
        FREYA_VEC_PUSH(arena, &result.program.structs, FreyaStructDecl, pair);
    }
    {
        /* Builtin JsonValue for json::parse/json::stringify:
           Null | Boolean(boolean) | Number(float) | String(string) |
           Array(JsonValue[]) | Object(Map OF string AND JsonValue).
           Non-generic and recursive through heap payloads. */
        FreyaEnumDecl json;
        static const char *const names[6] = {
            "Null", "Boolean", "Number", "String", "Array", "Object"};
        size_t i;
        memset(&json, 0, sizeof json);
        json.name = "JsonValue"; json.is_pub = 1; json.is_builtin = 1;
        freya_vec_init(&json.type_params, sizeof(FreyaTypeParam));
        freya_vec_init(&json.variants, sizeof(FreyaEnumVariant));
        for (i = 0; i < 6; i++) {
            FreyaEnumVariant variant;
            memset(&variant, 0, sizeof variant);
            variant.name = names[i];
            variant.span = freya_span_make(0, 0, 1, 1);
            if (i == 1) {
                variant.payload = freya_parser_new_type(&parser, FREYA_TYPE_BOOLEAN,
                                           variant.span);
            } else if (i == 2) {
                variant.payload = freya_parser_new_type(&parser, FREYA_TYPE_FLOAT,
                                           variant.span);
            } else if (i == 3) {
                variant.payload = freya_parser_new_type(&parser, FREYA_TYPE_STRING,
                                           variant.span);
            } else if (i == 4) {
                FreyaType *elem = freya_parser_builtin_named_type(&parser,
                                                     "JsonValue");
                variant.payload = freya_parser_new_type(&parser, FREYA_TYPE_ARRAY,
                                           variant.span);
                variant.payload->elem = elem;
            } else if (i == 5) {
                FreyaType *map = freya_parser_new_type(&parser, FREYA_TYPE_MAP,
                                          variant.span);
                map->struct_name = "Map";
                FREYA_VEC_PUSH(arena, &map->type_args, FreyaType *,
                               freya_parser_new_type(&parser, FREYA_TYPE_STRING,
                                        variant.span));
                FREYA_VEC_PUSH(arena, &map->type_args, FreyaType *,
                               freya_parser_builtin_named_type(&parser,
                                                  "JsonValue"));
                variant.payload = map;
            }
            FREYA_VEC_PUSH(arena, &json.variants, FreyaEnumVariant,
                           variant);
        }
        FREYA_VEC_PUSH(arena, &result.program.enums, FreyaEnumDecl,
                       json);
    }
    freya_parser_add_builtin_traits(&parser, &result.program);
    skip_newlines(&parser);
    while (!check(&parser, FREYA_TOK_EOF)) {
        int is_pub;
        int visibility_written;
        int is_generic = 0;
        int test_kind = 0;
        {
            /* COMMENT blocks and ANNOTATIONS blocks, in
               either order, before the declaration. */
            int progressed = 1;
            while (progressed) {
                progressed = 0;
                if (freya_parser_at_comment_block(&parser)) {
                    freya_parser_parse_comment_block(
                        &parser, &result.program);
                    progressed = 1;
                }
                if (freya_parser_parse_annotations(&parser)) {
                    progressed = 1;
                }
            }
        }
        {
            size_t decl_offset = peek(&parser)->span.offset;
            visibility_written =
                freya_parser_parse_visibility(&parser, &is_pub);
            freya_parser_parse_annotations(&parser);
            if (freya_parser_at_comment_block(&parser)) {
                freya_parser_parse_comment_block(&parser,
                                                 &result.program);
            }
            parser.pending_doc_offset = decl_offset;
        }
        /* The contextual generic marker follows visibility:
           public generic function, generic implement. It is
           special only before a declaration that can declare
           type parameters, so generic stays an ordinary
           identifier everywhere else. */
        if (at_word(&parser, 0, "GENERIC") &&
            (peek_at(&parser, 1)->kind == FREYA_TOK_FUNCTION ||
             peek_at(&parser, 1)->kind == FREYA_TOK_ASYNC ||
             peek_at(&parser, 1)->kind == FREYA_TOK_GENERATOR ||
             peek_at(&parser, 1)->kind == FREYA_TOK_UNSAFE ||
             peek_at(&parser, 1)->kind == FREYA_TOK_STRUCT ||
             peek_at(&parser, 1)->kind == FREYA_TOK_ENUM ||
             peek_at(&parser, 1)->kind == FREYA_TOK_TRAIT ||
             peek_at(&parser, 1)->kind == FREYA_TOK_IMPLEMENT ||
             (peek_at(&parser, 1)->kind == FREYA_TOK_IDENT &&
              (strcmp(peek_at(&parser, 1)->text, "OVERLOAD") == 0 ||
               (strcmp(peek_at(&parser, 1)->text, "NATIVE") == 0 ||
                strcmp(peek_at(&parser, 1)->text, "FOREIGN") == 0) ||
               strcmp(peek_at(&parser, 1)->text, "CLASS") == 0 ||
               strcmp(peek_at(&parser, 1)->text, "REPR") == 0)))) {
            advance(&parser); /* generic */
            is_generic = 1;
        }
        {
            const char *what = NULL;
            const char *no_visibility = NULL;
            if (check(&parser, FREYA_TOK_FUNCTION) ||
                check(&parser, FREYA_TOK_GENERATOR) ||
                check(&parser, FREYA_TOK_ASYNC) ||
                check(&parser, FREYA_TOK_UNSAFE) ||
                (check(&parser, FREYA_TOK_IDENT) &&
                 strcmp(peek(&parser)->text, "OVERLOAD") == 0 &&
                 (peek_at(&parser, 1)->kind == FREYA_TOK_FUNCTION ||
                  peek_at(&parser, 1)->kind == FREYA_TOK_ASYNC ||
                  peek_at(&parser, 1)->kind ==
                      FREYA_TOK_GENERATOR ||
                  peek_at(&parser, 1)->kind == FREYA_TOK_UNSAFE ||
                  (peek_at(&parser, 1)->kind == FREYA_TOK_IDENT &&
                   (strcmp(peek_at(&parser, 1)->text, "NATIVE") == 0 ||
                strcmp(peek_at(&parser, 1)->text, "FOREIGN") == 0)))) ||
                (check(&parser, FREYA_TOK_IDENT) &&
                 (((strcmp(peek(&parser)->text, "NATIVE") == 0 ||
                   strcmp(peek(&parser)->text, "FOREIGN") == 0) &&
                   peek_at(&parser, 1)->kind ==
                       FREYA_TOK_FUNCTION) ||
                  (strcmp(peek(&parser)->text, "COMPTIME") == 0 &&
                   peek_at(&parser, 1)->kind ==
                       FREYA_TOK_FUNCTION)))) {
                what = "function declaration";
            } else if (check(&parser, FREYA_TOK_STRUCT) ||
                       (check(&parser, FREYA_TOK_IDENT) &&
                        strcmp(peek(&parser)->text, "REPR") == 0)) {
                what = "structure declaration";
            } else if (check(&parser, FREYA_TOK_IDENT) &&
                       strcmp(peek(&parser)->text, "CLASS") == 0) {
                what = "class declaration";
            } else if (check(&parser, FREYA_TOK_ENUM)) {
                what = "enumeration declaration";
            } else if (check(&parser, FREYA_TOK_TRAIT)) {
                what = "trait declaration";
            } else if (check(&parser, FREYA_TOK_TYPE)) {
                what = "type alias";
            } else if (at_word(&parser, 0, "CONSTANT") &&
                       peek_at(&parser, 1)->kind == FREYA_TOK_IDENT) {
                what = "constant declaration";
            } else if (check(&parser, FREYA_TOK_USE)) {
                what = "use binding";
            } else if (check(&parser, FREYA_TOK_IDENT) &&
                       strcmp(peek(&parser)->text,
                              "ANNOTATION") == 0 &&
                       peek_at(&parser, 1)->kind ==
                           FREYA_TOK_IDENT) {
                what = "annotation declaration";
            } else if (check(&parser, FREYA_TOK_IDENT) &&
                       (strcmp(peek(&parser)->text,
                               "MACRO_RULES") == 0 ||
                        strcmp(peek(&parser)->text, "TEMPLATE") == 0 ||
                        strcmp(peek(&parser)->text, "MACRO") == 0)) {
                what = "macro declaration";
            } else if (check(&parser, FREYA_TOK_IMPLEMENT)) {
                no_visibility =
                    "an implement block declares no visibility; its "
                    "methods declare 'PRIVATE', 'PUBLIC', or 'EXPORT'";
            } else if (check(&parser, FREYA_TOK_IMPORT)) {
                no_visibility =
                    "an import declares no visibility; write "
                    "'PRIVATE USE' to bind a name locally or "
                    "'PUBLIC USE' to re-export it";
            } else if (freya_parser_at_uses(&parser)) {
                no_visibility =
                    "a uses binding declares no visibility";
            } else if (freya_parser_at_test_block(&parser,
                                                   &test_kind)) {
                no_visibility =
                    "a test, setup, or teardown block declares "
                    "no visibility";
            } else if (freya_parser_at_macro_invocation(&parser)) {
                no_visibility =
                    "a macro invocation declares no visibility; "
                    "the declarations it expands to declare "
                    "their own";
            }
            if (what != NULL) {
                freya_parser_require_visibility(
                    &parser, visibility_written,
                    peek(&parser)->span, what,
                    "write 'PRIVATE' for the module, 'PUBLIC' "
                    "for the project, or 'EXPORT' for outside "
                    "the package");
            } else if (no_visibility != NULL &&
                       visibility_written) {
                freya_parser_error_ex_recoverable(
                    &parser, peek(&parser)->span,
                    FREYA_DIAG_PARSE_VISIBILITY,
                    "no visibility here", no_visibility,
                    no_visibility);
            }
            if (freya_parser_doc_pending(&parser)) {
                if (what != NULL ||
                    check(&parser, FREYA_TOK_IMPLEMENT)) {
                    freya_parser_attach_doc(
                        &parser, &result.program,
                        parser.pending_doc_offset);
                } else {
                    freya_parser_reject_pending_doc(
                        &parser,
                        check(&parser, FREYA_TOK_EOF)
                            ? "the end of the file"
                            : "this item");
                }
            }
        }
        {
            /* The contextual overload marker precedes the
               optional async/generator/unsafe prefix:
               public overload function render(value: integer)
               returns string: */
            int is_overload = 0;
            if (check(&parser, FREYA_TOK_IDENT) &&
                strcmp(peek(&parser)->text, "OVERLOAD") == 0 &&
                (peek_at(&parser, 1)->kind == FREYA_TOK_FUNCTION ||
                 peek_at(&parser, 1)->kind == FREYA_TOK_ASYNC ||
                 peek_at(&parser, 1)->kind == FREYA_TOK_GENERATOR ||
                 peek_at(&parser, 1)->kind == FREYA_TOK_UNSAFE ||
                 (peek_at(&parser, 1)->kind == FREYA_TOK_IDENT &&
                  (strcmp(peek_at(&parser, 1)->text, "NATIVE") == 0 ||
                strcmp(peek_at(&parser, 1)->text, "FOREIGN") == 0) &&
                  peek_at(&parser, 2)->kind ==
                      FREYA_TOK_FUNCTION))) {
                advance(&parser); /* overload */
                is_overload = 1;
            }
        if (check(&parser, FREYA_TOK_GENERATOR)) {
            advance(&parser);
            if (!check(&parser, FREYA_TOK_FUNCTION)) {
                freya_parser_error_at(&parser, peek(&parser)->span,
                    FREYA_DIAG_PARSE_EXPECTED,
                         "'FUNCTION' after 'GENERATOR' in a generator "
                         "function declaration");
            }
            freya_parser_parse_function_into(&parser, &result.program.functions,
                                is_pub, 0, 1, 0, 0, is_overload, is_generic);
        } else if (check(&parser, FREYA_TOK_ASYNC)) {
            int is_unsafe = 0;
            advance(&parser);
            if (match(&parser, FREYA_TOK_UNSAFE)) {
                is_unsafe = 1;
            }
            if (!check(&parser, FREYA_TOK_FUNCTION)) {
                freya_parser_error_at(&parser, peek(&parser)->span,
                    FREYA_DIAG_PARSE_EXPECTED,
                         "'FUNCTION' after 'asynchronous' in an asynchronous "
                         "function declaration");
            }
            freya_parser_parse_function_into(&parser, &result.program.functions,
                                is_pub, 0, 0, 1, is_unsafe, is_overload, is_generic);
        } else if (check(&parser, FREYA_TOK_UNSAFE) &&
                   at_word(&parser, 1, "FOREIGN") &&
                   peek_at(&parser, 2)->kind ==
                       FREYA_TOK_FUNCTION) {
            freya_parser_parse_bodyless_function(&parser, &result.program,
                                    is_pub, 0, is_overload,
                                    is_generic);
        } else if (at_word(&parser, 0, "NATIVE") &&
                   peek_at(&parser, 1)->kind ==
                       FREYA_TOK_FUNCTION) {
            freya_parser_parse_bodyless_function(&parser, &result.program,
                                    is_pub, 1, is_overload,
                                    is_generic);
        } else if (check(&parser, FREYA_TOK_UNSAFE)) {
            int is_async = 0;
            advance(&parser); /* unsafe */
            if (match(&parser, FREYA_TOK_ASYNC)) {
                is_async = 1;
            }
            if (!check(&parser, FREYA_TOK_FUNCTION)) {
                freya_parser_error_at(&parser, peek(&parser)->span,
                    FREYA_DIAG_PARSE_UNEXPECTED,
                         "'FUNCTION' or 'FOREIGN FUNCTION' after "
                         "'UNSAFE' in a function declaration");
            }
            freya_parser_parse_function_into(&parser, &result.program.functions,
                                is_pub, 0, 0, is_async, 1, is_overload, is_generic);
        } else if (check(&parser, FREYA_TOK_FUNCTION)) {
            freya_parser_parse_function_into(&parser, &result.program.functions,
                                is_pub, 0, 0, 0, 0, is_overload, is_generic);
        } else if (check(&parser, FREYA_TOK_STRUCT)) {
            freya_parser_parse_struct(&parser, &result.program, is_pub, is_generic);
        } else if (check(&parser, FREYA_TOK_IDENT) &&
                   strcmp(peek(&parser)->text, "REPR") == 0 &&
                   peek_at(&parser, 1)->kind == FREYA_TOK_LPAREN &&
                   peek_at(&parser, 2)->kind == FREYA_TOK_IDENT &&
                   strcmp(peek_at(&parser, 2)->text, "c") == 0 &&
                   peek_at(&parser, 3)->kind == FREYA_TOK_RPAREN &&
                   peek_at(&parser, 4)->kind == FREYA_TOK_STRUCT) {
            advance(&parser); /* repr */
            advance(&parser); /* ( */
            advance(&parser); /* c */
            advance(&parser); /* ) */
            freya_parser_parse_struct_repr(&parser, &result.program, is_pub, 1, is_generic);
        } else if (check(&parser, FREYA_TOK_IDENT) &&
                   strcmp(peek(&parser)->text, "CLASS") == 0) {
            freya_parser_parse_class(&parser, &result.program, is_pub, is_generic);
        } else if (check(&parser, FREYA_TOK_ENUM)) {
            freya_parser_parse_enum(&parser, &result.program, is_pub, is_generic);
        } else if (check(&parser, FREYA_TOK_IMPLEMENT)) {
            freya_parser_parse_implement(&parser, &result.program, is_generic);
        } else if (check(&parser, FREYA_TOK_TRAIT)) {
            freya_parser_parse_trait(&parser, &result.program, is_pub, is_generic);
        } else if (check(&parser, FREYA_TOK_TYPE)) {
            freya_parser_parse_alias(&parser, &result.program, is_pub);
        } else if (at_word(&parser, 0, "CONSTANT") &&
                   peek_at(&parser, 1)->kind == FREYA_TOK_IDENT) {
            freya_parser_parse_constant(&parser, &result.program, is_pub);
        } else if (check(&parser, FREYA_TOK_IMPORT)) {
            freya_parser_parse_import(&parser, &result.program);
        } else if (freya_parser_at_uses(&parser)) {
            freya_parser_parse_uses(&parser, &result.program);
        } else if (freya_parser_at_test_block(&parser, &test_kind)) {
            freya_parser_parse_test_block(&parser, &result.program, test_kind);
        } else if (check(&parser, FREYA_TOK_USE)) {
            freya_parser_parse_use(&parser, &result.program, is_pub);
        } else if (check(&parser, FREYA_TOK_IDENT) &&
                   strcmp(peek(&parser)->text, "ANNOTATION") == 0 &&
                   peek_at(&parser, 1)->kind == FREYA_TOK_IDENT) {
            freya_parser_reject_pending_annotations(
                &parser, "an annotation declaration");
            freya_parser_parse_annotation_decl(&parser,
                                               &result.program,
                                               is_pub);
        } else if (check(&parser, FREYA_TOK_IDENT) &&
                   strcmp(peek(&parser)->text, "MACRO_RULES") == 0) {
            freya_parser_parse_macro_decl(&parser, &result.program, is_pub);
        } else if (check(&parser, FREYA_TOK_IDENT) &&
                   strcmp(peek(&parser)->text, "TEMPLATE") == 0 &&
                   peek_at(&parser, 1)->kind == FREYA_TOK_IDENT &&
                   peek_at(&parser, 2)->kind == FREYA_TOK_LPAREN) {
            freya_parser_parse_template_decl(&parser, &result.program, is_pub, 0);
        } else if (check(&parser, FREYA_TOK_IDENT) &&
                   strcmp(peek(&parser)->text, "MACRO") == 0 &&
                   peek_at(&parser, 1)->kind == FREYA_TOK_IDENT &&
                   peek_at(&parser, 2)->kind == FREYA_TOK_LPAREN) {
            freya_parser_parse_template_decl(&parser, &result.program, is_pub, 1);
        } else if (check(&parser, FREYA_TOK_IDENT) &&
                   strcmp(peek(&parser)->text, "COMPTIME") == 0 &&
                   peek_at(&parser, 1)->kind == FREYA_TOK_FUNCTION) {
            freya_parser_parse_comptime_decl(&parser, &result.program, is_pub);
        } else if (freya_parser_at_macro_invocation(&parser)) {
            freya_parser_parse_item_macro(&parser, &result.program);
        } else if ((freya_parser_at_reference(&parser, 0) &&
                    peek_at(&parser, 1)->kind == FREYA_TOK_VARIABLE) ||
                   (check(&parser, FREYA_TOK_MUTABLE) &&
                    freya_parser_at_reference(&parser, 1)) ||
                   check(&parser, FREYA_TOK_VARIABLE) ||
                   check(&parser, FREYA_TOK_MUTABLE)) {
            freya_parser_error_ex(
                &parser, peek(&parser)->span,
                FREYA_DIAG_PARSE_INVALID_DECLARATION,
                "module-level variables do not exist",
                "declare the binding inside a function, or a "
                "'CONSTANT' for a compile-time literal",
                "a reference binding cannot live at module level; "
                "Freya has no module-level variables");
            while (!check(&parser, FREYA_TOK_NEWLINE) &&
                   !check(&parser, FREYA_TOK_EOF)) {
                advance(&parser);
            }
        } else {
            if (freya_parser_report_error(&parser)) {
                freya_diag_add_ex(
                    arena, diags, peek(&parser)->span,
                        FREYA_DIAG_PARSE_EXPECTED,
                    "expected a declaration", NULL,
                    "expected an import, uses, use, function, native function, unsafe foreign function, structure, class, enumeration, trait, type, constant, test, setup, teardown, macro, template, or "
                    "implement declaration, found %s",
                    freya_token_kind_name(peek(&parser)->kind));
            }
            advance(&parser);
        }
        }
        freya_parser_reject_pending_annotations(
            &parser, "this declaration");
        if (parser.suppress) {
            /* Recover at the next declaration so one bad item
               does not hide errors in the rest of the file. */
            freya_parser_synchronize_item(&parser);
            continue;
        }
        skip_newlines(&parser);
    }
    freya_parser_reject_pending_doc(&parser, "the end of the file");
    freya_parser_name_comment_examples(&parser, &result.program);
    return result;
}

/* Token-slice sub-parsers for macro expansion. Each appends an
   EOF token to a copy of the slice, parses one construct, and
   succeeds only when the whole slice is consumed. Diagnostics
   go to the caller's list; fragment matching passes a scratch
   list and discards it on failure. */
static Parser slice_parser(FreyaArena *arena, const FreyaToken *tokens,
                           size_t count, FreyaDiagList *diags,
                           FreyaToken **copy_out) {
    Parser parser;
    FreyaToken *copy = (FreyaToken *)freya_arena_alloc(
        arena, (count + 1) * sizeof *copy);
    memcpy(copy, tokens, count * sizeof *copy);
    memset(&copy[count], 0, sizeof copy[count]);
    copy[count].kind = FREYA_TOK_EOF;
    copy[count].span =
        count > 0 ? tokens[count - 1].span : freya_span_make(0, 0, 1, 1);
    memset(&parser, 0, sizeof parser);
    freya_vec_init(&parser.pending_annotations,
                   sizeof(FreyaAnnotation));
    parser.arena = arena;
    parser.tokens = copy;
    parser.count = count + 1;
    parser.diags = diags;
    *copy_out = copy;
    return parser;
}

FreyaExpr *freya_parse_expr_tokens(FreyaArena *arena,
                                   const FreyaToken *tokens,
                                   size_t count,
                                   FreyaDiagList *diags) {
    FreyaToken *copy;
    Parser parser = slice_parser(arena, tokens, count, diags, &copy);
    FreyaExpr *expr;
    skip_newlines(&parser);
    expr = freya_parser_parse_expr_otherwise(&parser);
    skip_newlines(&parser);
    if (parser.failed || !check(&parser, FREYA_TOK_EOF)) {
        return NULL;
    }
    return expr;
}

FreyaType *freya_parse_type_tokens(FreyaArena *arena,
                                   const FreyaToken *tokens,
                                   size_t count,
                                   FreyaDiagList *diags) {
    FreyaToken *copy;
    Parser parser = slice_parser(arena, tokens, count, diags, &copy);
    FreyaType *type;
    skip_newlines(&parser);
    type = freya_parser_parse_type(&parser);
    skip_newlines(&parser);
    if (parser.failed || !check(&parser, FREYA_TOK_EOF)) {
        return NULL;
    }
    return type;
}

int freya_parse_stmts_tokens(FreyaArena *arena,
                             const FreyaToken *tokens, size_t count,
                             FreyaDiagList *diags, FreyaVec *body_out) {
    FreyaToken *copy;
    Parser parser = slice_parser(arena, tokens, count, diags, &copy);
    freya_vec_init(body_out, sizeof(FreyaStmt *));
    skip_newlines(&parser);
    while (!check(&parser, FREYA_TOK_EOF)) {
        FreyaStmt *stmt = freya_parser_parse_stmt(&parser);
        FREYA_VEC_PUSH(arena, body_out, FreyaStmt *, stmt);
        skip_newlines(&parser);
        if (parser.failed) {
            return 0;
        }
    }
    return !parser.failed;
}

int freya_parse_stmt_tokens(FreyaArena *arena,
                            const FreyaToken *tokens, size_t count,
                            FreyaDiagList *diags,
                            FreyaStmt **stmt_out) {
    FreyaToken *copy;
    Parser parser = slice_parser(arena, tokens, count, diags, &copy);
    skip_newlines(&parser);
    *stmt_out = freya_parser_parse_stmt(&parser);
    skip_newlines(&parser);
    return !parser.failed && check(&parser, FREYA_TOK_EOF);
}

FreyaPattern *freya_parse_pattern_tokens(FreyaArena *arena,
                                        const FreyaToken *tokens,
                                        size_t count,
                                        FreyaDiagList *diags) {
    FreyaToken *copy;
    Parser parser = slice_parser(arena, tokens, count, diags, &copy);
    FreyaPattern *pattern;
    skip_newlines(&parser);
    pattern = freya_parser_parse_pattern(&parser);
    skip_newlines(&parser);
    if (parser.failed || !check(&parser, FREYA_TOK_EOF)) {
        return NULL;
    }
    return pattern;
}

int freya_parse_items_tokens(FreyaArena *arena,
                             const FreyaToken *tokens, size_t count,
                             FreyaDiagList *diags,
                             FreyaProgram *program_out) {
    FreyaToken *copy = (FreyaToken *)freya_arena_alloc(
        arena, (count + 1) * sizeof *copy);
    FreyaLexResult lexed;
    FreyaParseResult parsed;
    size_t i;
    size_t kept;
    memcpy(copy, tokens, count * sizeof *copy);
    memset(&copy[count], 0, sizeof copy[count]);
    copy[count].kind = FREYA_TOK_EOF;
    copy[count].span =
        count > 0 ? tokens[count - 1].span : freya_span_make(0, 0, 1, 1);
    freya_vec_init(&lexed.tokens, sizeof(FreyaToken));
    for (i = 0; i <= count; i++) {
        FREYA_VEC_PUSH(arena, &lexed.tokens, FreyaToken, copy[i]);
    }
    parsed = freya_parse(arena, &lexed, diags);
    *program_out = parsed.program;
    /* The fragment parse inserted the builtin declarations;
       the host program already has them, so drop the copies. */
    kept = 0;
    for (i = 0; i < program_out->enums.count; i++) {
        FreyaEnumDecl *decl = (FreyaEnumDecl *)freya_vec_get(
            &program_out->enums, i);
        if (!decl->is_builtin) {
            *(FreyaEnumDecl *)freya_vec_get(&program_out->enums,
                                            kept++) = *decl;
        }
    }
    program_out->enums.count = kept;
    kept = 0;
    for (i = 0; i < program_out->structs.count; i++) {
        FreyaStructDecl *decl = (FreyaStructDecl *)freya_vec_get(
            &program_out->structs, i);
        if (!decl->is_builtin) {
            *(FreyaStructDecl *)freya_vec_get(
                &program_out->structs, kept++) = *decl;
        }
    }
    program_out->structs.count = kept;
    kept = 0;
    for (i = 0; i < program_out->traits.count; i++) {
        FreyaTraitDecl *decl = (FreyaTraitDecl *)freya_vec_get(
            &program_out->traits, i);
        if (!decl->is_builtin) {
            *(FreyaTraitDecl *)freya_vec_get(&program_out->traits,
                                             kept++) = *decl;
        }
    }
    program_out->traits.count = kept;
    return !freya_diag_has_errors(diags);
}
