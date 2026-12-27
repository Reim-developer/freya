#include "comptime/macro_internal.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* AST macro evaluation (after Nim macros).
 *
 * A macro body is ordinary Freya code running at compile time
 * in a sandboxed VM: no file, environment, FFI, thread, stdin,
 * or exit capability, an instruction budget, and a memory cap.
 * Parameters arrive as Ast nodes, an untyped tree mirroring
 * the invocation argument (structured for expressions, token
 * nodes otherwise); the body returns an Ast, which converts
 * back to tokens and parses in the invocation context.
 * quote(...) builds an Ast from source with $(...) and $name
 * unquotes splicing Ast values; quote_block:/quote_item:
 * build statement and declaration sequences. Identifiers a
 * quote introduces are hygienic; unquoted nodes keep call-site
 * meaning. ast_gensym makes a name no source can spell, and
 * ast_error fails expansion with a diagnostic at the
 * invocation. Comptime functions of the defining module are
 * callable from the body and nowhere else.
 *
 * The evaluator registers through the parser hook because it
 * needs the checker, compiler, and VM, which sit above the
 * parser in the library graph. */

typedef struct {
    int origin;
    size_t counter;
} GensymContext;

static int host_ast_gensym(void *userdata, const FreyaValue *args,
                           size_t argc, FreyaValue *result,
                           char *error, size_t error_capacity) {
    GensymContext *context = (GensymContext *)userdata;
    char buffer[256];
    (void)argc;
    if (args[0].kind != FREYA_TYPE_STRING ||
        args[0].string == NULL) {
        snprintf(error, error_capacity,
                 "ast_gensym expects a string prefix");
        return 1;
    }
    snprintf(buffer, sizeof buffer, "%.*s$macro$%d$%zu",
             (int)args[0].string->length, args[0].string->data,
             context->origin, context->counter++);
    *result = freya_value_string(buffer, strlen(buffer));
    return 0;
}

static int host_ast_error(void *userdata, const FreyaValue *args,
                          size_t argc, FreyaValue *result,
                          char *error, size_t error_capacity) {
    (void)userdata;
    (void)argc;
    (void)result;
    if (args[0].kind == FREYA_TYPE_STRING &&
        args[0].string != NULL) {
        snprintf(error, error_capacity, "%.*s",
                 (int)args[0].string->length, args[0].string->data);
    } else {
        snprintf(error, error_capacity, "ast_error expects a string");
    }
    return 1;
}

static FreyaType *simple_type(FreyaArena *arena, FreyaTypeKind kind,
                              const char *struct_name) {
    FreyaType *type =
        (FreyaType *)freya_arena_alloc(arena, sizeof *type);
    memset(type, 0, sizeof *type);
    type->kind = kind;
    type->struct_name = struct_name;
    type->span = freya_span_make(0, 0, 1, 1);
    freya_vec_init(&type->type_args, sizeof(FreyaType *));
    freya_vec_init(&type->params, sizeof(FreyaType *));
    return type;
}

static void append_host_decl(FreyaArena *arena, FreyaProgram *program,
                             const char *name, size_t native_index,
                             FreyaTypeKind return_kind) {
    FreyaFunction function;
    FreyaParam param;
    memset(&function, 0, sizeof function);
    function.name = name;
    function.span = freya_span_make(0, 0, 1, 1);
    function.is_pub = 1;
    function.is_native = 1;
    function.native_name = name;
    function.native_index = native_index;
    function.has_body = 0;
    function.return_type = simple_type(arena, return_kind, NULL);
    freya_vec_init(&function.type_params, sizeof(FreyaTypeParam));
    freya_vec_init(&function.params, sizeof(FreyaParam));
    freya_vec_init(&function.captures, sizeof(FreyaCapture));
    freya_vec_init(&function.body, sizeof(FreyaStmt *));
    memset(&param, 0, sizeof param);
    param.name = "value";
    param.span = function.span;
    param.type = simple_type(arena, FREYA_TYPE_STRING, NULL);
    FREYA_VEC_PUSH(arena, &function.params, FreyaParam, param);
    FREYA_VEC_PUSH(arena, &program->functions, FreyaFunction,
                   function);
}

/* Resolver for macro invocations inside a macro body: a written
   name resolves to the same-module qualified name in the
   registry when one exists. */
typedef struct {
    FreyaProgram *registry;
    const char *prefix; /* defining module prefix with dot, or "" */
    FreyaArena *arena;
} BodyResolver;

static const char *body_resolver(void *context,
                                 const char *module_alias,
                                 const char *name, FreyaSpan span) {
    BodyResolver *resolver = (BodyResolver *)context;
    char buffer[512];
    size_t i;
    (void)span;
    if (module_alias != NULL || resolver->registry == NULL) {
        return name;
    }
    snprintf(buffer, sizeof buffer, "%s%s", resolver->prefix, name);
    for (i = 0; i < resolver->registry->macros.count; i++) {
        const FreyaMacroDecl *decl = (const FreyaMacroDecl *)
            freya_vec_get(&resolver->registry->macros, i);
        if (strcmp(decl->name, buffer) == 0) {
            return freya_arena_strdup(resolver->arena, buffer);
        }
    }
    return name;
}

static int eval_depth;

static int evaluate_macro(FreyaArena *arena,
                          const FreyaMacroDecl *decl,
                          FreyaProgram *registry,
                          const FreyaToken *input, size_t input_count,
                          FreyaSpan span, int origin,
                          FreyaDiagList *diags, FreyaToken **tokens_out,
                          size_t *count_out) {
    /* Split invocation arguments at top-level commas. */
    const FreyaToken *args[128];
    size_t arg_counts[128];
    size_t arg_count = 0;
    size_t param_count = decl->params.count;
    int variadic = 0;
    TokenVec assembled = {NULL, 0, 0, 0, {0}};
    TokenVec transformed = {NULL, 0, 0, 0, {0}};
    char message[512];
    FreyaSpan error_span = span;
    FreyaDiagList scratch;
    FreyaLexResult lexed;
    FreyaParseResult parsed;
    const FreyaIrStructDecl *ast_decl = NULL;
    FreyaCompiledProgram *compiled = NULL;
    FreyaValue *call_args = NULL;
    FreyaValue result = freya_value_void();
    size_t i;
    int ok = 0;

    if (eval_depth >= 64) {
        freya_diag_add(arena, diags, span, FREYA_DIAG_MACRO_COMPTIME,
                       "MACRO '%s' expansion is nested too deep (limit 64)",
                       decl->name);
        return 0;
    }
    {
        size_t start = 0;
        int depth = 0;
        if (input_count > 0) {
            for (i = 0; i <= input_count; i++) {
                int at_end = i == input_count;
                if (!at_end) {
                    FreyaTokenKind kind = input[i].kind;
                    if (kind == FREYA_TOK_LPAREN ||
                        kind == FREYA_TOK_ARRAY ||
                        kind == FREYA_TOK_LBRACE) {
                        depth++;
                    } else if (kind == FREYA_TOK_RPAREN ||
                               kind == FREYA_TOK_END ||
                               kind == FREYA_TOK_RBRACE) {
                        depth--;
                    }
                }
                if (at_end ||
                    (depth == 0 &&
                     input[i].kind == FREYA_TOK_COMMA)) {
                    if (at_end && i == start && arg_count > 0) {
                        break; /* trailing comma */
                    }
                    if (arg_count >= 128) {
                        freya_diag_add(arena, diags, span,
                            FREYA_DIAG_MACRO_EXPANSION,
                                       "macro '%s' takes at most 128 arguments",
                                       decl->name);
                        return 0;
                    }
                    args[arg_count] = &input[start];
                    arg_counts[arg_count] = i - start;
                    arg_count++;
                    start = i + 1;
                }
            }
        }
    }
    if (param_count > 0) {
        const FreyaMacroParam *last = (const FreyaMacroParam *)
            freya_vec_get(&decl->params, param_count - 1);
        variadic = last->is_variadic;
    }
    if ((!variadic && arg_count != param_count) ||
        (variadic && arg_count + 1 < param_count)) {
        freya_diag_add(arena, diags, span, FREYA_DIAG_MACRO_EXPANSION,
                       "MACRO '%s' expects %s%zu argument(s), found %zu",
                       decl->name, variadic ? "at least " : "",
                       variadic ? param_count - 1 : param_count,
                       arg_count);
        return 0;
    }

    if (!freya_macro_transform_body(arena, (const FreyaToken *)decl->body,
                        decl->body_count, &transformed, message,
                        sizeof message, &error_span)) {
        freya_diag_add(arena, diags, span,
            FREYA_DIAG_MACRO_EXPANSION, "in macro '%s': %s",
                       decl->name, message);
        goto done;
    }

    /* Assemble prelude, comptime helpers, and the macro
       function into one program. */
    freya_diag_init(&scratch);
    lexed = freya_lex(arena, FREYA_MACRO_AST_PRELUDE, strlen(FREYA_MACRO_AST_PRELUDE),
                      &scratch);
    for (i = 0; i < lexed.tokens.count; i++) {
        FreyaToken token =
            *(FreyaToken *)freya_vec_get(&lexed.tokens, i);
        if (token.kind != FREYA_TOK_EOF) {
            freya_macro_tv_push(&assembled, token);
        }
    }
    {
        const FreyaVec *helpers =
            decl->comptime_helpers.count > 0
                ? &decl->comptime_helpers
                : (registry != NULL ? &registry->comptime_functions
                                    : NULL);
        if (helpers != NULL) {
            for (i = 0; i < helpers->count; i++) {
                const FreyaComptimeDecl *helper =
                    (const FreyaComptimeDecl *)freya_vec_get(
                        helpers, i);
                const FreyaToken *tokens =
                    (const FreyaToken *)helper->tokens;
                TokenVec helper_out = {NULL, 0, 0, 0, {0}};
                size_t j;
                /* Quote forms in comptime helpers transform
                   exactly as in the macro body. */
                if (!freya_macro_transform_body(arena, tokens,
                                    helper->token_count, &helper_out,
                                    message, sizeof message,
                                    &error_span)) {
                    freya_diag_add(arena, diags, span,
                        FREYA_DIAG_MACRO_EXPANSION,
                                   "in macro '%s': %s", decl->name,
                                   message);
                    free(helper_out.tokens);
                    goto done;
                }
                /* Helper tokens start at 'function'; the
                   assembled program declares them private. */
                freya_macro_tv_kind(&assembled, FREYA_TOK_PRIVATE,
                                    span);
                for (j = 0; j < helper_out.count; j++) {
                    freya_macro_tv_push(&assembled, helper_out.tokens[j]);
                }
                free(helper_out.tokens);
                freya_macro_tv_kind(&assembled, FREYA_TOK_NEWLINE, span);
            }
        }
    }
    freya_macro_tv_kind(&assembled, FREYA_TOK_PRIVATE, span);
    freya_macro_tv_kind(&assembled, FREYA_TOK_FUNCTION, span);
    freya_macro_tv_ident(&assembled, "__freya_macro", span);
    freya_macro_tv_kind(&assembled, FREYA_TOK_LPAREN, span);
    for (i = 0; i < param_count; i++) {
        const FreyaMacroParam *param = (const FreyaMacroParam *)
            freya_vec_get(&decl->params, i);
        if (i > 0) {
            freya_macro_tv_kind(&assembled, FREYA_TOK_COMMA, span);
        }
        freya_macro_tv_ident(&assembled, param->name, span);
        freya_macro_tv_kind(&assembled, FREYA_TOK_COLON, span);
        if (param->is_variadic) {
            freya_macro_tv_kind(&assembled, FREYA_TOK_ARRAY, span);
            freya_macro_tv_kind(&assembled, FREYA_TOK_OF, span);
        }
        freya_macro_tv_ident(&assembled, "Ast", span);
    }
    freya_macro_tv_kind(&assembled, FREYA_TOK_RPAREN, span);
    freya_macro_tv_ident(&assembled, "RETURNS", span);
    freya_macro_tv_ident(&assembled, "Ast", span);
    freya_macro_tv_kind(&assembled, FREYA_TOK_COLON, span);
    freya_macro_tv_kind(&assembled, FREYA_TOK_NEWLINE, span);
    for (i = 0; i < transformed.count; i++) {
        freya_macro_tv_push(&assembled, transformed.tokens[i]);
    }
    freya_macro_tv_kind(&assembled, FREYA_TOK_NEWLINE, span);
    freya_macro_tv_kind(&assembled, FREYA_TOK_DO, span);
    freya_macro_tv_kind(&assembled, FREYA_TOK_NOTHING, span);
    freya_macro_tv_kind(&assembled, FREYA_TOK_NEWLINE, span);
    freya_macro_tv_kind(&assembled, FREYA_TOK_END, span);
    freya_macro_tv_kind(&assembled, FREYA_TOK_FUNCTION, span);
    freya_macro_tv_ident(&assembled, "__freya_macro", span);
    freya_macro_tv_kind(&assembled, FREYA_TOK_NEWLINE, span);
    freya_macro_tv_kind(&assembled, FREYA_TOK_EOF, span);

    {
        FreyaLexResult program_tokens;
        freya_vec_init(&program_tokens.tokens, sizeof(FreyaToken));
        freya_vec_append(arena, &program_tokens.tokens,
                         assembled.tokens, assembled.count);
        freya_diag_init(&scratch);
        parsed = freya_parse(arena, &program_tokens, &scratch);
    }
    if (freya_diag_has_errors(&scratch)) {
        const FreyaDiag *diag = (const FreyaDiag *)freya_vec_get(
            &scratch.items, 0);
        freya_diag_add(arena, diags, span, FREYA_DIAG_MACRO_EXPANSION,
                       "in macro '%s': %s (line %u)", decl->name,
                       diag->message, diag->span.line);
        goto done;
    }
    append_host_decl(arena, &parsed.program, "ast_gensym", 0,
                     FREYA_TYPE_STRING);
    append_host_decl(arena, &parsed.program, "ast_error", 1,
                     FREYA_TYPE_VOID);
    {
        int ast_prelude = 0;
        for (i = 0; i < parsed.program.structs.count; i++) {
            const FreyaStructDecl *candidate =
                (const FreyaStructDecl *)freya_vec_get(
                    &parsed.program.structs, i);
            if (strcmp(candidate->name, "Ast") == 0) {
                ast_prelude = 1;
            }
        }
        if (!ast_prelude) {
            freya_diag_add(arena, diags, span, FREYA_DIAG_MACRO_EXPANSION,
                           "in macro '%s': Ast prelude is missing",
                           decl->name);
            goto done;
        }
    }
    /* Macros invoked inside the body expand through the
       registry, with written names resolving to the defining
       module. */
    {
        BodyResolver resolver;
        const char *dot = strrchr(decl->name, '.');
        char prefix[256];
        if (dot != NULL) {
            size_t length = (size_t)(dot - decl->name) + 1;
            if (length >= sizeof prefix) {
                length = sizeof prefix - 1;
            }
            memcpy(prefix, decl->name, length);
            prefix[length] = '\0';
        } else {
            prefix[0] = '\0';
        }
        resolver.registry = registry;
        resolver.prefix = prefix;
        resolver.arena = arena;
        freya_diag_init(&scratch);
        eval_depth++;
        ok = freya_expand_macros_with(arena, &parsed.program,
                                      registry, body_resolver,
                                      &resolver, &scratch);
        eval_depth--;
        if (!ok) {
            const FreyaDiag *diag = (const FreyaDiag *)
                freya_vec_get(&scratch.items, 0);
            freya_diag_add(arena, diags, span,
                FREYA_DIAG_MACRO_EXPANSION, "in macro '%s': %s",
                           decl->name, diag->message);
            ok = 0;
            goto done;
        }
    }
    ok = 0;
    {
        FreyaCheckOptions options;
        memset(&options, 0, sizeof options);
        options.require_main = 0;
        freya_diag_init(&scratch);
        if (!freya_check_with_options(arena, &parsed.program,
                                      &scratch, options)) {
            const FreyaDiag *diag = (const FreyaDiag *)
                freya_vec_get(&scratch.items, 0);
            freya_diag_add(arena, diags, span, FREYA_DIAG_MACRO_EXPANSION,
                           "in macro '%s': %s (line %u)",
                           decl->name, diag->message,
                           diag->span.line);
            goto done;
        }
    }
    freya_diag_init(&scratch);
    compiled = freya_compile(arena, &parsed.program, &scratch);
    if (compiled == NULL) {
        const FreyaDiag *diag =
            (const FreyaDiag *)freya_vec_get(&scratch.items, 0);
        freya_diag_add(arena, diags, span,
            FREYA_DIAG_MACRO_EXPANSION, "in macro '%s': %s",
                       decl->name, diag->message);
        goto done;
    }
    /* Host-built Ast values must carry the compiled program's
       IR declaration, the same identity constructions in the
       macro body produce. */
    for (i = 0; i < compiled->struct_count; i++) {
        if (strcmp(compiled->structs[i]->name, "Ast") == 0) {
            ast_decl = compiled->structs[i];
        }
    }
    if (ast_decl == NULL) {
        freya_diag_add(arena, diags, span, FREYA_DIAG_MACRO_EXPANSION,
                       "in macro '%s': Ast prelude is missing",
                       decl->name);
        goto done;
    }
    {
        size_t function_index = compiled->function_count;
        GensymContext gensym;
        FreyaNativeFunction hosts[2];
        FreyaVmOptions options;
        jmp_buf jump;
        int cap_exceeded = 0;
        int status;
        for (i = 0; i < compiled->function_count; i++) {
            if (strcmp(compiled->functions[i].name,
                       "__freya_macro") == 0) {
                function_index = i;
            }
        }
        if (function_index == compiled->function_count) {
            freya_diag_add(arena, diags, span, FREYA_DIAG_MACRO_EXPANSION,
                           "in macro '%s': macro function was "
                           "not compiled",
                           decl->name);
            goto done;
        }
        call_args = (FreyaValue *)calloc(
            param_count == 0 ? 1 : param_count, sizeof *call_args);
        if (call_args == NULL) {
            exit(1);
        }
        for (i = 0; i < param_count; i++) {
            const FreyaMacroParam *param = (const FreyaMacroParam *)
                freya_vec_get(&decl->params, i);
            if (param->is_variadic) {
                size_t tail = arg_count - i;
                size_t j;
                FreyaValue array = freya_value_array(tail);
                for (j = 0; j < tail; j++) {
                    array.array->items[j] = freya_macro_arg_ast_value(
                        arena, ast_decl, args[i + j],
                        arg_counts[i + j], span);
                }
                call_args[i] = array;
            } else {
                call_args[i] = freya_macro_arg_ast_value(arena, ast_decl,
                                             args[i],
                                             arg_counts[i], span);
            }
        }
        gensym.origin = origin;
        gensym.counter = 0;
        hosts[0].name = "ast_gensym";
        hosts[0].callback = host_ast_gensym;
        hosts[0].userdata = &gensym;
        hosts[1].name = "ast_error";
        hosts[1].callback = host_ast_error;
        hosts[1].userdata = NULL;
        memset(&options, 0, sizeof options);
        options.instruction_budget = FREYA_MACRO_EVAL_BUDGET;
        options.memory_cap = FREYA_MACRO_EVAL_MEMORY_CAP;
        /* A nonzero mask with no capability bits: file, env,
           exit, FFI, thread, and stdin are all denied. The
           high bit keeps the mask nonzero, which the VM reads
           as "explicit mask" rather than "grant all". */
        options.capabilities = (1u << 31);
        options.native_functions = hosts;
        options.native_function_count = 2;
        options.memory_cap_jump = &jump;
        options.memory_cap_exceeded = &cap_exceeded;
        freya_diag_init(&scratch);
        eval_depth++;
        status = freya_vm_call_function(arena, compiled, &scratch,
                                        stderr, options,
                                        function_index, call_args,
                                        param_count, &result);
        eval_depth--;
        free(call_args); /* values consumed by the VM */
        call_args = NULL;
        if (status != 0) {
            if (scratch.items.count > 0) {
                const FreyaDiag *diag = (const FreyaDiag *)
                    freya_vec_get(&scratch.items, 0);
                freya_diag_add(arena, diags, span, FREYA_DIAG_MACRO_EXPANSION,
                               "in macro '%s': %s", decl->name,
                               diag->message);
            } else if (cap_exceeded) {
                freya_diag_add(arena, diags, span, FREYA_DIAG_MACRO_COMPTIME,
                               "in macro '%s': compile-time "
                               "memory cap exceeded",
                               decl->name);
            } else {
                freya_diag_add(arena, diags, span, FREYA_DIAG_MACRO_EXPANSION,
                               "in macro '%s': compile-time "
                               "evaluation failed",
                               decl->name);
            }
            goto done;
        }
    }
    {
        TokenVec emitted = {NULL, 0, 0, 0, {0}};
        AstEmit emit;
        memset(&emit, 0, sizeof emit);
        emit.arena = arena;
        emit.invocation = span;
        emit.origin = origin;
        freya_macro_emit_ast_value(&emit, &emitted, &result, 0);
        if (emit.failed) {
            freya_diag_add(arena, diags, span,
                FREYA_DIAG_MACRO_EXPANSION, "in macro '%s': %s",
                           decl->name, emit.message);
            free(emitted.tokens);
            goto done;
        }
        *tokens_out = emitted.tokens;
        *count_out = emitted.count;
        ok = 1;
    }

done:
    free(assembled.tokens);
    free(transformed.tokens);
    free(call_args);
    freya_value_release(result);
    if (compiled != NULL) {
        freya_compiled_program_free(compiled);
    }
    return ok;
}

void freya_comptime_register(void) {
    freya_set_macro_evaluator(evaluate_macro);
}
