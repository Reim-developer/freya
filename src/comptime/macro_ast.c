#include "comptime/macro_internal.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* Ast values: invocation arguments to Ast values, and
 * returned Ast values back to tokens. */

static FreyaValue ast_value(const FreyaIrStructDecl *decl,
                            const char *kind, const char *text,
                            size_t text_length,
                            FreyaValue children, int64_t line,
                            int64_t col, int64_t origin) {
    FreyaValue value = freya_value_struct(decl);
    value.struct_fields[0] = freya_value_string(kind, strlen(kind));
    value.struct_fields[1] = freya_value_string(text, text_length);
    value.struct_fields[2] = children;
    value.struct_fields[3] = freya_value_integer(line);
    value.struct_fields[4] = freya_value_integer(col);
    value.struct_fields[5] = freya_value_integer(origin);
    return value;
}

static FreyaValue token_ast_value(FreyaArena *arena,
                                  const FreyaIrStructDecl *decl,
                                  const FreyaToken *token) {
    const char *spelling = freya_macro_token_spelling(arena, token);
    return ast_value(decl, "token", spelling, strlen(spelling),
                     freya_value_array(0),
                     (int64_t)token->span.line,
                     (int64_t)token->span.column, 0);
}

static FreyaValue tokens_ast_value(FreyaArena *arena,
                                   const FreyaIrStructDecl *decl,
                                   const FreyaToken *tokens,
                                   size_t count, FreyaSpan span) {
    FreyaValue children = freya_value_array(count);
    size_t i;
    for (i = 0; i < count; i++) {
        children.array->items[i] =
            token_ast_value(arena, decl, &tokens[i]);
    }
    return ast_value(decl, "tokens", "", 0, children,
                     (int64_t)span.line, (int64_t)span.column, 0);
}

static FreyaValue expr_ast_value(FreyaArena *arena,
                                 const FreyaIrStructDecl *decl,
                                 const FreyaExpr *expr) {
    char buffer[512];
    size_t i;
    switch (expr->kind) {
    case FREYA_EXPR_INTEGER: {
        const char *suffix = expr->literal_kind == FREYA_TYPE_I32
                                 ? "i32"
                             : expr->literal_kind == FREYA_TYPE_U32
                                 ? "u32"
                             : expr->literal_kind == FREYA_TYPE_U64
                                 ? "u64"
                                 : "";
        if (expr->literal_kind == FREYA_TYPE_U64) {
            snprintf(buffer, sizeof buffer, "%llu%s",
                     (unsigned long long)expr->uint_value, suffix);
        } else {
            snprintf(buffer, sizeof buffer, "%lld%s",
                     (long long)expr->integer_value, suffix);
        }
        return ast_value(decl, "integer", buffer, strlen(buffer),
                         freya_value_array(0),
                         (int64_t)expr->span.line,
                         (int64_t)expr->span.column, 0);
    }
    case FREYA_EXPR_FLOAT:
        snprintf(buffer, sizeof buffer, "%.17g%s", expr->float_value,
                 expr->literal_kind == FREYA_TYPE_F32 ? "f32" : "");
        return ast_value(decl, "float", buffer, strlen(buffer),
                         freya_value_array(0),
                         (int64_t)expr->span.line,
                         (int64_t)expr->span.column, 0);
    case FREYA_EXPR_BOOLEAN:
        return ast_value(decl, "boolean",
                         expr->boolean_value ? "TRUE" : "FALSE",
                         expr->boolean_value ? 4 : 5,
                         freya_value_array(0),
                         (int64_t)expr->span.line,
                         (int64_t)expr->span.column, 0);
    case FREYA_EXPR_STRING:
        return ast_value(decl, "string", expr->text,
                         expr->text_length, freya_value_array(0),
                         (int64_t)expr->span.line,
                         (int64_t)expr->span.column, 0);
    case FREYA_EXPR_NAME:
        return ast_value(decl, "ident", expr->text,
                         strlen(expr->text), freya_value_array(0),
                         (int64_t)expr->span.line,
                         (int64_t)expr->span.column, 0);
    default:
        break;
    }
    {
        const char *kind;
        const char *text = "";
        size_t total;
        size_t at = 0;
        FreyaValue children;
        switch (expr->kind) {
        case FREYA_EXPR_UNARY:
            kind = "unary";
            text = freya_macro_op_spelling(expr->op);
            break;
        case FREYA_EXPR_BINARY:
            kind = "binary";
            text = freya_macro_op_spelling(expr->op);
            break;
        case FREYA_EXPR_RANGE:
            kind = "range";
            text = expr->inclusive ? "..=" : "..";
            break;
        case FREYA_EXPR_INDEX: kind = "index"; break;
        case FREYA_EXPR_FIELD:
            kind = "field";
            text = expr->text;
            break;
        case FREYA_EXPR_CALL: kind = "call"; break;
        case FREYA_EXPR_METHOD_CALL:
            kind = "method";
            text = expr->text;
            break;
        case FREYA_EXPR_ARRAY_LITERAL: kind = "array"; break;
        case FREYA_EXPR_TUPLE: kind = "tuple"; break;
        case FREYA_EXPR_CONDITIONAL: kind = "conditional"; break;
        case FREYA_EXPR_OTHERWISE:
            kind = "otherwise";
            text = expr->otherwise_absent ? "ABSENT" : "ERROR";
            break;
        case FREYA_EXPR_AWAIT: kind = "await"; break;
        case FREYA_EXPR_CONVERT:
            kind = "convert";
            freya_type_name(expr->convert_type, buffer,
                            sizeof buffer);
            text = buffer;
            break;
        case FREYA_EXPR_UNSAFE: kind = "unsafe"; break;
        case FREYA_EXPR_CONSTRUCTION:
        case FREYA_EXPR_ENUM_VARIANT:
            kind = "structure";
            freya_macro_construction_name(expr, buffer,
                                          sizeof buffer);
            text = buffer;
            break;
        default:
            kind = "tokens";
            break;
        }
        if (expr->kind == FREYA_EXPR_CONSTRUCTION ||
            expr->kind == FREYA_EXPR_ENUM_VARIANT) {
            int is_new = expr->kind == FREYA_EXPR_ENUM_VARIANT;
            total = is_new ? expr->args.count : expr->fields.count;
            children = freya_value_array(total);
            for (i = 0; i < total; i++) {
                if (is_new) {
                    FreyaExpr *arg =
                        *(FreyaExpr *const *)freya_vec_get(
                            &expr->args, i);
                    const char *arg_name =
                        i < expr->arg_names.count
                            ? *(const char *const *)freya_vec_get(
                                  &expr->arg_names, i)
                            : NULL;
                    if (arg_name == NULL) {
                        children.array->items[i] =
                            expr_ast_value(arena, decl, arg);
                    } else {
                        FreyaValue wrapped = freya_value_array(1);
                        wrapped.array->items[0] =
                            expr_ast_value(arena, decl, arg);
                        children.array->items[i] = ast_value(
                            decl, "field_init", arg_name,
                            strlen(arg_name), wrapped,
                            (int64_t)arg->span.line,
                            (int64_t)arg->span.column, 0);
                    }
                } else {
                    const FreyaFieldInit *field =
                        (const FreyaFieldInit *)freya_vec_get(
                            &expr->fields, i);
                    FreyaValue wrapped = freya_value_array(1);
                    wrapped.array->items[0] =
                        expr_ast_value(arena, decl, field->value);
                    children.array->items[i] = ast_value(
                        decl, "field_init", field->name,
                        strlen(field->name), wrapped,
                        (int64_t)field->span.line,
                        (int64_t)field->span.column, 0);
                }
            }
        } else {
            total = expr->args.count +
                    (expr->left != NULL ? 1 : 0) +
                    (expr->right != NULL ? 1 : 0);
            children = freya_value_array(total);
            if (expr->left != NULL) {
                children.array->items[at++] =
                    expr_ast_value(arena, decl, expr->left);
            }
            if (expr->right != NULL) {
                children.array->items[at++] =
                    expr_ast_value(arena, decl, expr->right);
            }
            for (i = 0; i < expr->args.count; i++) {
                children.array->items[at++] = expr_ast_value(
                    arena, decl,
                    *(FreyaExpr *const *)freya_vec_get(&expr->args,
                                                       i));
            }
        }
        return ast_value(decl, kind, text, strlen(text), children,
                         (int64_t)expr->span.line,
                         (int64_t)expr->span.column, 0);
    }
}

FreyaValue freya_macro_arg_ast_value(FreyaArena *arena,
                                const FreyaIrStructDecl *decl,
                                const FreyaToken *tokens, size_t count,
                                FreyaSpan span) {
    FreyaDiagList scratch;
    FreyaExpr *expr;
    freya_diag_init(&scratch);
    expr = freya_parse_expr_tokens(arena, tokens, count, &scratch);
    if (expr != NULL && freya_macro_expr_supported(expr)) {
        return expr_ast_value(arena, decl, expr);
    }
    return tokens_ast_value(arena, decl, tokens, count, span);
}

/* ---- Ast values back to tokens ---- */

static void ast_emit_fail(AstEmit *emit, const char *format, ...) {
    va_list args;
    if (emit->failed) {
        return;
    }
    emit->failed = 1;
    va_start(args, format);
    vsnprintf(emit->message, sizeof emit->message, format, args);
    va_end(args);
}

static const char *value_string(const FreyaValue *value,
                                size_t *length) {
    if (value->kind != FREYA_TYPE_STRING || value->string == NULL) {
        return NULL;
    }
    *length = value->string->length;
    return value->string->data;
}

static int string_is(const char *text, size_t length,
                     const char *name) {
    return length == strlen(name) &&
           memcmp(text, name, length) == 0;
}

void freya_macro_emit_ast_value(AstEmit *emit, TokenVec *out,
                           const FreyaValue *value, int depth);

static void emit_children(AstEmit *emit, TokenVec *out,
                          const FreyaValue *children, int depth,
                          int separated) {
    size_t i;
    for (i = 0; i < children->array->length; i++) {
        if (separated && i > 0) {
            freya_macro_tv_kind(out, FREYA_TOK_COMMA, emit->invocation);
        }
        freya_macro_emit_ast_value(emit, out, &children->array->items[i],
                       depth + 1);
    }
}

void freya_macro_emit_ast_value(AstEmit *emit, TokenVec *out,
                           const FreyaValue *value, int depth) {
    const char *kind;
    const char *text;
    size_t kind_length = 0;
    size_t text_length = 0;
    const FreyaValue *children;
    FreyaSpan span = emit->invocation;
    size_t child_count;
    if (emit->failed) {
        return;
    }
    if (depth > FREYA_MACRO_MAX_NODE_DEPTH ||
        ++emit->nodes > FREYA_MACRO_MAX_NODES) {
        ast_emit_fail(emit,
                      "macro returned an Ast that is too large or too deep");
        return;
    }
    if (value->kind != FREYA_TYPE_STRUCT ||
        value->struct_decl == NULL ||
        strcmp(value->struct_decl->name, "Ast") != 0 ||
        value->struct_fields == NULL) {
        ast_emit_fail(emit, "macro must return an Ast node");
        return;
    }
    kind = value_string(&value->struct_fields[0], &kind_length);
    text = value_string(&value->struct_fields[1], &text_length);
    children = &value->struct_fields[2];
    if (kind == NULL || text == NULL ||
        children->kind != FREYA_TYPE_ARRAY ||
        children->array == NULL ||
        value->struct_fields[3].kind != FREYA_TYPE_INTEGER ||
        value->struct_fields[4].kind != FREYA_TYPE_INTEGER ||
        value->struct_fields[5].kind != FREYA_TYPE_INTEGER) {
        ast_emit_fail(emit, "malformed Ast node returned by macro");
        return;
    }
    if (value->struct_fields[3].integer_value > 0) {
        span.line = (unsigned)value->struct_fields[3].integer_value;
        span.column = (unsigned)value->struct_fields[4].integer_value;
    }
    span.macro_origin =
        value->struct_fields[5].integer_value != 0 ? emit->origin : 0;
    child_count = children->array->length;

#define NEED(count)                                                    \
    do {                                                               \
        if (child_count != (size_t)(count)) {                          \
            ast_emit_fail(emit,                                        \
                          "Ast kind '%.*s' needs %d children, "        \
                          "found %zu",                                 \
                          (int)kind_length, kind, (count),             \
                          child_count);                                \
            return;                                                    \
        }                                                              \
    } while (0)

    if (string_is(kind, kind_length, "ident")) {
        char *name = (char *)freya_arena_alloc(emit->arena,
                                               text_length + 1);
        memcpy(name, text, text_length);
        name[text_length] = '\0';
        freya_macro_tv_ident(out, name, span);
    } else if (string_is(kind, kind_length, "integer")) {
        char buffer[64];
        char *end = NULL;
        FreyaToken token;
        if (text_length >= sizeof buffer) {
            ast_emit_fail(emit, "integer literal in Ast is too long");
            return;
        }
        memcpy(buffer, text, text_length);
        buffer[text_length] = '\0';
        token = freya_macro_make_token(FREYA_TOK_INTEGER, NULL, span);
        token.literal_kind = FREYA_TYPE_INTEGER;
        if (text_length > 3 &&
            strcmp(buffer + text_length - 3, "i32") == 0) {
            token.literal_kind = FREYA_TYPE_I32;
            buffer[text_length - 3] = '\0';
        } else if (text_length > 3 &&
                   strcmp(buffer + text_length - 3, "u32") == 0) {
            token.literal_kind = FREYA_TYPE_U32;
            buffer[text_length - 3] = '\0';
        } else if (text_length > 3 &&
                   strcmp(buffer + text_length - 3, "u64") == 0) {
            token.literal_kind = FREYA_TYPE_U64;
            buffer[text_length - 3] = '\0';
        }
        if (token.literal_kind == FREYA_TYPE_U64) {
            token.uint_value = strtoull(buffer, &end, 10);
            token.integer_value = (int64_t)token.uint_value;
        } else {
            token.integer_value = strtoll(buffer, &end, 10);
            token.uint_value = (uint64_t)token.integer_value;
        }
        if (end == buffer || *end != '\0') {
            ast_emit_fail(emit, "invalid integer literal '%s' in Ast",
                          buffer);
            return;
        }
        freya_macro_tv_push(out, token);
    } else if (string_is(kind, kind_length, "float")) {
        char buffer[128];
        char *end = NULL;
        FreyaToken token;
        if (text_length >= sizeof buffer) {
            ast_emit_fail(emit, "float literal in Ast is too long");
            return;
        }
        memcpy(buffer, text, text_length);
        buffer[text_length] = '\0';
        token = freya_macro_make_token(FREYA_TOK_FLOAT, NULL, span);
        token.literal_kind = FREYA_TYPE_FLOAT;
        if (text_length > 3 &&
            strcmp(buffer + text_length - 3, "f32") == 0) {
            token.literal_kind = FREYA_TYPE_F32;
            buffer[text_length - 3] = '\0';
        }
        token.float_value = strtod(buffer, &end);
        if (end == buffer || *end != '\0') {
            ast_emit_fail(emit, "invalid float literal '%s' in Ast",
                          buffer);
            return;
        }
        freya_macro_tv_push(out, token);
    } else if (string_is(kind, kind_length, "string")) {
        char *copy = (char *)freya_arena_alloc(emit->arena,
                                               text_length + 1);
        FreyaToken token;
        memcpy(copy, text, text_length);
        copy[text_length] = '\0';
        token = freya_macro_make_token(FREYA_TOK_STRING, copy, span);
        token.text_length = text_length;
        freya_macro_tv_push(out, token);
    } else if (string_is(kind, kind_length, "boolean")) {
        freya_macro_tv_kind(out,
                string_is(text, text_length, "TRUE")
                    ? FREYA_TOK_TRUE
                    : FREYA_TOK_FALSE,
                span);
    } else if (string_is(kind, kind_length, "character")) {
        FreyaToken token = freya_macro_make_token(FREYA_TOK_CHARACTER, NULL, span);
        token.integer_value =
            text_length > 0 ? (unsigned char)text[0] : 0;
        freya_macro_tv_push(out, token);
    } else if (string_is(kind, kind_length, "token")) {
        FreyaDiagList scratch;
        FreyaLexResult lexed;
        freya_diag_init(&scratch);
        lexed = freya_lex(emit->arena, text, text_length, &scratch);
        if (freya_diag_has_errors(&scratch) ||
            lexed.tokens.count != 2) {
            ast_emit_fail(emit,
                          "Ast token '%.*s' is not one token",
                          (int)text_length, text);
            return;
        }
        {
            FreyaToken token =
                *(FreyaToken *)freya_vec_get(&lexed.tokens, 0);
            token.span = span;
            freya_macro_tv_push(out, token);
        }
    } else if (string_is(kind, kind_length, "binary")) {
        NEED(2);
        freya_macro_tv_kind(out, FREYA_TOK_LPAREN, span);
        freya_macro_emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
        if (string_is(text, text_length, "DIV")) {
            freya_macro_tv_ident(out, "DIV", span);
        } else if (string_is(text, text_length, "NOT IN")) {
            freya_macro_tv_kind(out, FREYA_TOK_NOT, span);
            freya_macro_tv_kind(out, FREYA_TOK_IN, span);
        } else if (string_is(text, text_length, "NOT EQUAL")) {
            freya_macro_tv_kind(out, FREYA_TOK_NOT, span);
            freya_macro_tv_kind(out, FREYA_TOK_EQUAL, span);
        } else if (string_is(text, text_length, "LESS THAN")) {
            freya_macro_tv_kind(out, FREYA_TOK_LESS, span);
            freya_macro_tv_kind(out, FREYA_TOK_THAN, span);
        } else if (string_is(text, text_length,
                             "LESS THAN OR EQUAL")) {
            freya_macro_tv_kind(out, FREYA_TOK_LESS, span);
            freya_macro_tv_kind(out, FREYA_TOK_THAN, span);
            freya_macro_tv_kind(out, FREYA_TOK_OR, span);
            freya_macro_tv_kind(out, FREYA_TOK_EQUAL, span);
        } else if (string_is(text, text_length, "GREATER THAN")) {
            freya_macro_tv_kind(out, FREYA_TOK_GREATER, span);
            freya_macro_tv_kind(out, FREYA_TOK_THAN, span);
        } else if (string_is(text, text_length,
                             "GREATER THAN OR EQUAL")) {
            freya_macro_tv_kind(out, FREYA_TOK_GREATER, span);
            freya_macro_tv_kind(out, FREYA_TOK_THAN, span);
            freya_macro_tv_kind(out, FREYA_TOK_OR, span);
            freya_macro_tv_kind(out, FREYA_TOK_EQUAL, span);
        } else if (string_is(text, text_length, "IDENTICAL TO")) {
            freya_macro_tv_kind(out, FREYA_TOK_IDENTICAL, span);
            freya_macro_tv_kind(out, FREYA_TOK_TO, span);
        } else if (string_is(text, text_length,
                             "NOT IDENTICAL TO")) {
            freya_macro_tv_kind(out, FREYA_TOK_NOT, span);
            freya_macro_tv_kind(out, FREYA_TOK_IDENTICAL, span);
            freya_macro_tv_kind(out, FREYA_TOK_TO, span);
        } else {
            /* Lex the operator spelling as one token. */
            FreyaDiagList scratch;
            FreyaLexResult lexed;
            freya_diag_init(&scratch);
            lexed = freya_lex(emit->arena, text, text_length,
                              &scratch);
            if (lexed.tokens.count != 2) {
                ast_emit_fail(emit, "invalid operator '%.*s' in Ast",
                              (int)text_length, text);
                return;
            }
            {
                FreyaToken token =
                    *(FreyaToken *)freya_vec_get(&lexed.tokens, 0);
                token.span = span;
                freya_macro_tv_push(out, token);
            }
        }
        freya_macro_emit_ast_value(emit, out, &children->array->items[1],
                       depth + 1);
        freya_macro_tv_kind(out, FREYA_TOK_RPAREN, span);
    } else if (string_is(kind, kind_length, "unary")) {
        NEED(1);
        freya_macro_tv_kind(out, FREYA_TOK_LPAREN, span);
        if (string_is(text, text_length, "NOT")) {
            freya_macro_tv_kind(out, FREYA_TOK_NOT, span);
        } else if (string_is(text, text_length, "-")) {
            freya_macro_tv_kind(out, FREYA_TOK_MINUS, span);
        } else if (string_is(text, text_length, "~")) {
            freya_macro_tv_kind(out, FREYA_TOK_TILDE, span);
        } else if (string_is(text, text_length, "+")) {
            freya_macro_tv_kind(out, FREYA_TOK_PLUS, span);
        } else {
            ast_emit_fail(emit, "invalid unary operator '%.*s'",
                          (int)text_length, text);
            return;
        }
        freya_macro_emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
        freya_macro_tv_kind(out, FREYA_TOK_RPAREN, span);
    } else if (string_is(kind, kind_length, "call")) {
        size_t i;
        if (child_count < 1) {
            ast_emit_fail(emit, "Ast call needs a callee child");
            return;
        }
        freya_macro_emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
        freya_macro_tv_kind(out, FREYA_TOK_LPAREN, span);
        for (i = 1; i < child_count; i++) {
            if (i > 1) {
                freya_macro_tv_kind(out, FREYA_TOK_COMMA, span);
            }
            freya_macro_emit_ast_value(emit, out, &children->array->items[i],
                           depth + 1);
        }
        freya_macro_tv_kind(out, FREYA_TOK_RPAREN, span);
    } else if (string_is(kind, kind_length, "method")) {
        size_t i;
        char *name = (char *)freya_arena_alloc(emit->arena,
                                               text_length + 1);
        if (child_count < 1) {
            ast_emit_fail(emit, "Ast method needs a receiver child");
            return;
        }
        memcpy(name, text, text_length);
        name[text_length] = '\0';
        freya_macro_emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
        freya_macro_tv_kind(out, FREYA_TOK_DOT, span);
        freya_macro_tv_ident(out, name, span);
        freya_macro_tv_kind(out, FREYA_TOK_LPAREN, span);
        for (i = 1; i < child_count; i++) {
            if (i > 1) {
                freya_macro_tv_kind(out, FREYA_TOK_COMMA, span);
            }
            freya_macro_emit_ast_value(emit, out, &children->array->items[i],
                           depth + 1);
        }
        freya_macro_tv_kind(out, FREYA_TOK_RPAREN, span);
    } else if (string_is(kind, kind_length, "field")) {
        char *name = (char *)freya_arena_alloc(emit->arena,
                                               text_length + 1);
        NEED(1);
        memcpy(name, text, text_length);
        name[text_length] = '\0';
        freya_macro_emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
        freya_macro_tv_kind(out, FREYA_TOK_DOT, span);
        freya_macro_tv_ident(out, name, span);
    } else if (string_is(kind, kind_length, "index")) {
        NEED(2);
        freya_macro_emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
        freya_macro_tv_kind(out, FREYA_TOK_AT_KW, span);
        freya_macro_tv_kind(out, FREYA_TOK_LPAREN, span);
        freya_macro_emit_ast_value(emit, out, &children->array->items[1],
                       depth + 1);
        freya_macro_tv_kind(out, FREYA_TOK_RPAREN, span);
    } else if (string_is(kind, kind_length, "array")) {
        freya_macro_tv_kind(out, FREYA_TOK_ARRAY, span);
        emit_children(emit, out, children, depth, 1);
        freya_macro_tv_kind(out, FREYA_TOK_END, span);
    } else if (string_is(kind, kind_length, "tuple")) {
        freya_macro_tv_kind(out, FREYA_TOK_LPAREN, span);
        emit_children(emit, out, children, depth, 1);
        if (child_count == 1) {
            freya_macro_tv_kind(out, FREYA_TOK_COMMA, span);
        }
        freya_macro_tv_kind(out, FREYA_TOK_RPAREN, span);
    } else if (string_is(kind, kind_length, "group")) {
        NEED(1);
        freya_macro_tv_kind(out, FREYA_TOK_LPAREN, span);
        freya_macro_emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
        freya_macro_tv_kind(out, FREYA_TOK_RPAREN, span);
    } else if (string_is(kind, kind_length, "range")) {
        NEED(2);
        freya_macro_emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
        freya_macro_tv_kind(out,
                string_is(text, text_length, "..=")
                    ? FREYA_TOK_DOTDOTEQ
                    : FREYA_TOK_DOTDOT,
                span);
        freya_macro_emit_ast_value(emit, out, &children->array->items[1],
                       depth + 1);
    } else if (string_is(kind, kind_length, "conditional")) {
        NEED(3);
        /* Children are condition, value, other; the written
           form is CHOOSE value WHEN condition OTHERWISE
           other, grouped so it nests as one operand. */
        freya_macro_tv_kind(out, FREYA_TOK_LPAREN, span);
        freya_macro_tv_kind(out, FREYA_TOK_CHOOSE, span);
        freya_macro_emit_ast_value(emit, out, &children->array->items[1],
                       depth + 1);
        freya_macro_tv_kind(out, FREYA_TOK_WHEN, span);
        freya_macro_emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
        freya_macro_tv_ident(out, "OTHERWISE", span);
        freya_macro_emit_ast_value(emit, out, &children->array->items[2],
                       depth + 1);
        freya_macro_tv_kind(out, FREYA_TOK_RPAREN, span);
    } else if (string_is(kind, kind_length, "otherwise")) {
        NEED(1);
        freya_macro_emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
        freya_macro_tv_ident(out, "OTHERWISE", span);
        freya_macro_tv_ident(
            out,
            string_is(text, text_length, "ABSENT") ? "ABSENT"
                                                   : "ERROR",
            span);
    } else if (string_is(kind, kind_length, "await")) {
        NEED(1);
        freya_macro_tv_kind(out, FREYA_TOK_AWAIT, span);
        freya_macro_emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
    } else if (string_is(kind, kind_length, "unsafe")) {
        NEED(1);
        freya_macro_tv_kind(out, FREYA_TOK_UNSAFE, span);
        freya_macro_emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
    } else if (string_is(kind, kind_length, "structure")) {
        /* The text is the type name, module-qualified with
           dots and carrying explicit type arguments:
           alias.Box<integer>. Lex it back to tokens, turning
           the qualifier dots into '::'. */
        FreyaDiagList scratch;
        FreyaLexResult lexed;
        size_t t;
        freya_diag_init(&scratch);
        lexed = freya_lex(emit->arena, text, text_length,
                          &scratch);
        if (freya_diag_has_errors(&scratch) ||
            lexed.tokens.count < 2) {
            ast_emit_fail(emit,
                          "Ast structure text '%.*s' is not a type "
                          "name",
                          (int)text_length, text);
            return;
        }
        freya_macro_tv_kind(out, FREYA_TOK_NEW, span);
        for (t = 0; t + 1 < lexed.tokens.count; t++) {
            FreyaToken token =
                *(FreyaToken *)freya_vec_get(&lexed.tokens, t);
            token.span = span;
            if (token.kind == FREYA_TOK_DOT) {
                freya_macro_tv_kind(out, FREYA_TOK_COLONCOLON,
                                    span);
            } else if (token.kind != FREYA_TOK_NEWLINE) {
                freya_macro_tv_push(out, token);
            }
        }
        freya_macro_tv_kind(out, FREYA_TOK_LPAREN, span);
        emit_children(emit, out, children, depth, 1);
        freya_macro_tv_kind(out, FREYA_TOK_RPAREN, span);
    } else if (string_is(kind, kind_length, "field_init")) {
        char *name = (char *)freya_arena_alloc(emit->arena,
                                               text_length + 1);
        NEED(1);
        memcpy(name, text, text_length);
        name[text_length] = '\0';
        freya_macro_tv_ident(out, name, span);
        freya_macro_tv_kind(out, FREYA_TOK_COLON, span);
        freya_macro_emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
    } else if (string_is(kind, kind_length, "tokens") ||
               string_is(kind, kind_length, "block") ||
               string_is(kind, kind_length, "items") ||
               string_is(kind, kind_length, "type") ||
               string_is(kind, kind_length, "pattern")) {
        emit_children(emit, out, children, depth, 0);
    } else {
        ast_emit_fail(emit, "unknown Ast kind '%.*s'",
                      (int)kind_length, kind);
    }
#undef NEED
}

