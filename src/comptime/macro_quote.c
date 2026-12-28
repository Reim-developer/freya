#include "comptime/macro_internal.h"

#include <stdlib.h>
#include <string.h>

/* Quote emission: token vectors, token and operator
 * spelling, the Ast prelude, and emitting Ast construction
 * tokens for quoted expressions and raw token runs. The
 * body transform lives in macro_transform.c, Ast values in
 * macro_ast.c, and evaluation in macro_eval.c. */

void freya_macro_tv_push(TokenVec *vec, FreyaToken token) {
    if (vec->count == vec->capacity) {
        vec->capacity = vec->capacity == 0 ? 64 : vec->capacity * 2;
        vec->tokens = (FreyaToken *)realloc(
            vec->tokens, vec->capacity * sizeof *vec->tokens);
        if (vec->tokens == NULL) {
            exit(1); /* allocation failure, as elsewhere */
        }
    }
    vec->tokens[vec->count++] = token;
}

FreyaToken freya_macro_make_token(FreyaTokenKind kind, const char *text,
                             FreyaSpan span) {
    FreyaToken token;
    memset(&token, 0, sizeof token);
    token.kind = kind;
    token.text = text;
    token.text_length = text == NULL ? 0 : strlen(text);
    token.span = span;
    return token;
}

void freya_macro_tv_ident(TokenVec *vec, const char *text, FreyaSpan span) {
    freya_macro_tv_push(vec, freya_macro_make_token(FREYA_TOK_IDENT, text, span));
}

void freya_macro_tv_kind(TokenVec *vec, FreyaTokenKind kind,
                    FreyaSpan span) {
    freya_macro_tv_push(vec, freya_macro_make_token(kind, NULL, span));
}

void freya_macro_tv_string(TokenVec *vec, const char *text, size_t length,
                      FreyaSpan span) {
    FreyaToken token = freya_macro_make_token(FREYA_TOK_STRING, text, span);
    token.text_length = length;
    freya_macro_tv_push(vec, token);
}

void freya_macro_tv_integer(TokenVec *vec, int64_t value, FreyaSpan span) {
    FreyaToken token = freya_macro_make_token(FREYA_TOK_INTEGER, NULL, span);
    token.integer_value = value;
    token.uint_value = (uint64_t)value;
    token.literal_kind = FREYA_TYPE_INTEGER;
    freya_macro_tv_push(vec, token);
}

/* Spelling of one token, for token Ast nodes. Strings and
   characters are re-quoted with escapes so the spelling lexes back
   to the same literal. The buffer is arena-owned. */
const char *freya_macro_token_spelling(FreyaArena *arena,
                                  const FreyaToken *token) {
    char buffer[512];
    size_t i;
    switch (token->kind) {
    case FREYA_TOK_IDENT:
        return token->text;
    case FREYA_TOK_INTEGER: {
        const char *suffix = token->literal_kind == FREYA_TYPE_I32
                                 ? "i32"
                             : token->literal_kind == FREYA_TYPE_U32
                                 ? "u32"
                             : token->literal_kind == FREYA_TYPE_U64
                                 ? "u64"
                                 : "";
        if (token->literal_kind == FREYA_TYPE_U64) {
            snprintf(buffer, sizeof buffer, "%llu%s",
                     (unsigned long long)token->uint_value, suffix);
        } else {
            snprintf(buffer, sizeof buffer, "%lld%s",
                     (long long)token->integer_value, suffix);
        }
        return freya_arena_strdup(arena, buffer);
    }
    case FREYA_TOK_FLOAT:
        snprintf(buffer, sizeof buffer, "%.17g%s",
                 token->float_value,
                 token->literal_kind == FREYA_TYPE_F32 ? "f32" : "");
        return freya_arena_strdup(arena, buffer);
    case FREYA_TOK_STRING: {
        /* One escape per byte class, in one table: a bare
           '{' would re-lex as interpolation, and a raw
           control byte is not the literal that was written.
           The longest form is a unicode escape, six bytes. */
        static const struct {
            unsigned char byte;
            const char *escape;
        } escapes[] = {
            {'"', "\\\""}, {'\\', "\\\\"}, {'\n', "\\n"},
            {'\t', "\\t"},  {'\r', "\\r"},  {0, "\\0"},
            {'{', "{{"},
        };
        size_t used = 0;
        char *out = (char *)freya_arena_alloc(
            arena, token->text_length * 6 + 3);
        out[used++] = '"';
        for (i = 0; i < token->text_length; i++) {
            unsigned char c = (unsigned char)token->text[i];
            size_t k;
            const char *escape = NULL;
            for (k = 0; k < sizeof escapes / sizeof escapes[0];
                 k++) {
                if (escapes[k].byte == c) {
                    escape = escapes[k].escape;
                    break;
                }
            }
            if (escape != NULL) {
                size_t length = strlen(escape);
                memcpy(out + used, escape, length);
                used += length;
            } else if (c < 0x20 || c == 0x7F) {
                used += (size_t)snprintf(out + used, 7,
                                         "\\u{%x}", c);
            } else {
                out[used++] = (char)c;
            }
        }
        out[used++] = '"';
        out[used] = '\0';
        return out;
    }
    case FREYA_TOK_CHARACTER:
        if (token->integer_value >= 0x20 && token->integer_value < 0x7F &&
            token->integer_value != '\'' && token->integer_value != '\\') {
            snprintf(buffer, sizeof buffer, "'%c'",
                     (int)token->integer_value);
        } else {
            snprintf(buffer, sizeof buffer, "'\\u{%llx}'",
                     (long long)token->integer_value);
        }
        return freya_arena_strdup(arena, buffer);
    default:
        break;
    }
    {
        static const struct {
            FreyaTokenKind kind;
            const char *spelling;
        } spellings[] = {
            {FREYA_TOK_NEWLINE, "\n"}, {FREYA_TOK_FUNCTION, "FUNCTION"},
            {FREYA_TOK_STRUCT, "STRUCTURE"}, {FREYA_TOK_ENUM, "ENUMERATION"},
            {FREYA_TOK_MATCH, "MATCH"}, {FREYA_TOK_IMPLEMENT, "IMPLEMENT"},
            {FREYA_TOK_PUBLIC, "PUBLIC"},
            {FREYA_TOK_PRIVATE, "PRIVATE"}, {FREYA_TOK_IMPORT, "IMPORT"},
            {FREYA_TOK_AS, "AS"},
            {FREYA_TOK_NEW, "NEW"},
            {FREYA_TOK_MUTABLE, "MUTABLE"},
            {FREYA_TOK_VARIABLE, "VARIABLE"}, {FREYA_TOK_IF, "IF"},
            {FREYA_TOK_ELSE, "ELSE"},
            {FREYA_TOK_WHILE, "WHILE"}, {FREYA_TOK_FOR, "FOR"},
            {FREYA_TOK_IN, "IN"}, {FREYA_TOK_BREAK, "BREAK"},
            {FREYA_TOK_CONTINUE, "CONTINUE"},
            {FREYA_TOK_RETURN, "RETURN"}, {FREYA_TOK_END, "END"},
            {FREYA_TOK_TRUE, "TRUE"}, {FREYA_TOK_FALSE, "FALSE"},
            {FREYA_TOK_AND, "AND"}, {FREYA_TOK_OR, "OR"},
            {FREYA_TOK_NOT, "NOT"},
            {FREYA_TOK_TYPE, "TYPE"},
            {FREYA_TOK_TRAIT, "TRAIT"}, {FREYA_TOK_YIELD, "YIELD"},
            {FREYA_TOK_GENERATOR, "GENERATOR"},
            {FREYA_TOK_ASYNC, "ASYNCHRONOUS"}, {FREYA_TOK_AWAIT, "AWAIT"},
            {FREYA_TOK_UNSAFE, "UNSAFE"}, {FREYA_TOK_DEFER, "DEFER"},
            {FREYA_TOK_USING, "USING"}, {FREYA_TOK_BIND, "BIND"},
            {FREYA_TOK_TO, "TO"}, {FREYA_TOK_THEN, "THEN"},
            {FREYA_TOK_ARRAY, "ARRAY"}, {FREYA_TOK_OF, "OF"},
            {FREYA_TOK_AT_KW, "AT"}, {FREYA_TOK_EQUAL, "EQUAL"},
            {FREYA_TOK_GREATER, "GREATER"},
            {FREYA_TOK_LESS, "LESS"}, {FREYA_TOK_THAN, "THAN"},
            {FREYA_TOK_IDENTICAL, "IDENTICAL"},
            {FREYA_TOK_ANNOTATIONS, "ANNOTATIONS"},
            {FREYA_TOK_DO, "DO"},
            {FREYA_TOK_NOTHING, "NOTHING"},
            {FREYA_TOK_EMPTY, "EMPTY"},
            {FREYA_TOK_STRING_KW, "STRING"},
            {FREYA_TOK_EXPORT, "EXPORT"},
            {FREYA_TOK_CHOOSE, "CHOOSE"}, {FREYA_TOK_WHEN, "WHEN"},
            {FREYA_TOK_COLON, ":"}, {FREYA_TOK_COMMA, ","},
            {FREYA_TOK_DOT, "."}, {FREYA_TOK_DOTDOT, ".."},
            {FREYA_TOK_LPAREN, "("}, {FREYA_TOK_RPAREN, ")"},
            {FREYA_TOK_LBRACKET, "["}, {FREYA_TOK_RBRACKET, "]"},
            {FREYA_TOK_LBRACE, "{"}, {FREYA_TOK_RBRACE, "}"},
            {FREYA_TOK_ASSIGN, "="},
            {FREYA_TOK_EQ, "=="}, {FREYA_TOK_NE, "!="},
            {FREYA_TOK_LT, "<"}, {FREYA_TOK_LE, "<="},
            {FREYA_TOK_GT, ">"}, {FREYA_TOK_GE, ">="},
            {FREYA_TOK_PLUS, "+"}, {FREYA_TOK_MINUS, "-"},
            {FREYA_TOK_STAR, "*"}, {FREYA_TOK_SLASH, "/"},
            {FREYA_TOK_PERCENT, "%"}, {FREYA_TOK_QUESTION, "?"},
            {FREYA_TOK_AMP, "&"}, {FREYA_TOK_PIPE, "|"},
            {FREYA_TOK_CARET, "^"}, {FREYA_TOK_TILDE, "~"},
            {FREYA_TOK_SHL, "<<"}, {FREYA_TOK_SHR, ">>"},
            {FREYA_TOK_STARSTAR, "**"}, {FREYA_TOK_DOTDOTEQ, "..="},
            {FREYA_TOK_COLONCOLON, "::"}, {FREYA_TOK_FAT_ARROW, "=>"},
            {FREYA_TOK_PLUSPLUS, "++"}, {FREYA_TOK_MINUSMINUS, "--"},
            {FREYA_TOK_PLUS_ASSIGN, "+="},
            {FREYA_TOK_MINUS_ASSIGN, "-="},
            {FREYA_TOK_STAR_ASSIGN, "*="},
            {FREYA_TOK_SLASH_ASSIGN, "/="},
            {FREYA_TOK_PERCENT_ASSIGN, "%="},
            {FREYA_TOK_AMP_ASSIGN, "&="},
            {FREYA_TOK_PIPE_ASSIGN, "|="},
            {FREYA_TOK_CARET_ASSIGN, "^="},
            {FREYA_TOK_SHL_ASSIGN, "<<="},
            {FREYA_TOK_SHR_ASSIGN, ">>="},
            {FREYA_TOK_POW_ASSIGN, "**="},
            {FREYA_TOK_ELLIPSIS, "..."}, {FREYA_TOK_AT, "@"},
            {FREYA_TOK_USE, "USE"}, {FREYA_TOK_DOLLAR, "$"},
            {FREYA_TOK_BANG, "!"},
        };
        size_t k;
        for (k = 0; k < sizeof spellings / sizeof spellings[0]; k++) {
            if (spellings[k].kind == token->kind) {
                return spellings[k].spelling;
            }
        }
    }
    return "";
}

const char *freya_macro_op_spelling(FreyaOp op) {
    switch (op) {
    case FREYA_OP_NEG: return "-";
    case FREYA_OP_NOT: return "NOT";
    case FREYA_OP_ADD: return "+";
    case FREYA_OP_SUB: return "-";
    case FREYA_OP_MUL: return "*";
    case FREYA_OP_DIV: return "/";
    case FREYA_OP_MOD: return "%";
    case FREYA_OP_EQ: return "EQUAL";
    case FREYA_OP_NE: return "NOT EQUAL";
    case FREYA_OP_LT: return "LESS THAN";
    case FREYA_OP_LE: return "LESS THAN OR EQUAL";
    case FREYA_OP_GT: return "GREATER THAN";
    case FREYA_OP_GE: return "GREATER THAN OR EQUAL";
    case FREYA_OP_AND: return "AND";
    case FREYA_OP_OR: return "OR";
    case FREYA_OP_BIT_AND: return "&";
    case FREYA_OP_BIT_OR: return "|";
    case FREYA_OP_BIT_XOR: return "^";
    case FREYA_OP_BIT_NOT: return "~";
    case FREYA_OP_SHL: return "<<";
    case FREYA_OP_SHR: return ">>";
    case FREYA_OP_POW: return "**";
    case FREYA_OP_FLOOR_DIV: return "DIV";
    case FREYA_OP_IN: return "IN";
    case FREYA_OP_NOT_IN: return "NOT IN";
    case FREYA_OP_POS: return "+";
    case FREYA_OP_IDENTICAL: return "IDENTICAL TO";
    case FREYA_OP_NOT_IDENTICAL: return "NOT IDENTICAL TO";
    }
    return "+";
}

/* The Ast prelude: the node type and constructors available
   in every macro body. Origin 1 marks macro-introduced
   identifiers as hygienic; argument nodes carry origin 0. */
const char *FREYA_MACRO_AST_PRELUDE =
    "PRIVATE STRUCTURE Ast:\n"
    "\tPUBLIC FIELD kind: string\n"
    "\tPUBLIC FIELD text: string\n"
    "\tPUBLIC FIELD children: ARRAY OF Ast\n"
    "\tPUBLIC FIELD line: integer\n"
    "\tPUBLIC FIELD col: integer\n"
    "\tPUBLIC FIELD origin: integer\n"
    "END STRUCTURE Ast\n"
    "PRIVATE FUNCTION ast_node(kind: string, text: string, children: ARRAY OF Ast) RETURNS Ast:\n"
    "\tRETURN NEW Ast( kind: kind, text: text, children: children, line: 0, col: 0, origin: 1 )\n"
    "END FUNCTION ast_node\n"
    "PRIVATE FUNCTION ast_ident(name: string) RETURNS Ast:\n"
    "\tRETURN ast_node(\"ident\", name, ARRAY END)\n"
    "END FUNCTION ast_ident\n"
    "PRIVATE FUNCTION ast_integer(value: integer) RETURNS Ast:\n"
    "\tRETURN ast_node(\"integer\", \"{value}\", ARRAY END)\n"
    "END FUNCTION ast_integer\n"
    "PRIVATE FUNCTION ast_string(value: string) RETURNS Ast:\n"
    "\tRETURN ast_node(\"string\", value, ARRAY END)\n"
    "END FUNCTION ast_string\n"
    "PRIVATE FUNCTION ast_boolean(value: boolean) RETURNS Ast:\n"
    "\tRETURN ast_node(\"boolean\", CHOOSE \"TRUE\" WHEN value OTHERWISE \"FALSE\", ARRAY END)\n"
    "END FUNCTION ast_boolean\n"
    "PRIVATE FUNCTION ast_binary(op: string, left: Ast, right: Ast) RETURNS Ast:\n"
    "\tRETURN ast_node(\"binary\", op, ARRAY left, right END)\n"
    "END FUNCTION ast_binary\n"
    "PRIVATE FUNCTION ast_unary(op: string, operand: Ast) RETURNS Ast:\n"
    "\tRETURN ast_node(\"unary\", op, ARRAY operand END)\n"
    "END FUNCTION ast_unary\n"
    "PRIVATE FUNCTION ast_call(callee: Ast, args: ARRAY OF Ast) RETURNS Ast:\n"
    "\tMUTABLE VARIABLE children: ARRAY OF Ast = ARRAY callee END\n"
    "\tFOR arg: Ast IN args:\n"
    "\t\tchildren.push(arg)\n"
    "\tEND\n"
    "\tRETURN ast_node(\"call\", EMPTY STRING, children)\n"
    "END FUNCTION ast_call\n"
    "PRIVATE FUNCTION ast_field(object: Ast, name: string) RETURNS Ast:\n"
    "\tRETURN ast_node(\"field\", name, ARRAY object END)\n"
    "END FUNCTION ast_field\n"
    "PRIVATE FUNCTION ast_index(object: Ast, index: Ast) RETURNS Ast:\n"
    "\tRETURN ast_node(\"index\", EMPTY STRING, ARRAY object, index END)\n"
    "END FUNCTION ast_index\n"
    "PRIVATE FUNCTION ast_array(items: ARRAY OF Ast) RETURNS Ast:\n"
    "\tRETURN ast_node(\"array\", EMPTY STRING, items)\n"
    "END FUNCTION ast_array\n"
    "PRIVATE FUNCTION ast_block(statements: ARRAY OF Ast) RETURNS Ast:\n"
    "\tRETURN ast_node(\"block\", EMPTY STRING, statements)\n"
    "END FUNCTION ast_block\n"
    "PRIVATE FUNCTION ast_items(items: ARRAY OF Ast) RETURNS Ast:\n"
    "\tRETURN ast_node(\"items\", EMPTY STRING, items)\n"
    "END FUNCTION ast_items\n"
    "PRIVATE FUNCTION ast_tokens(children: ARRAY OF Ast) RETURNS Ast:\n"
    "\tRETURN ast_node(\"tokens\", EMPTY STRING, children)\n"
    "END FUNCTION ast_tokens\n"
    "PRIVATE FUNCTION ast_token(text: string) RETURNS Ast:\n"
    "\tRETURN ast_node(\"token\", text, ARRAY END)\n"
    "END FUNCTION ast_token\n"
    "PRIVATE FUNCTION ast_join(left: Ast, right: Ast) RETURNS Ast:\n"
    "\tMUTABLE VARIABLE children: ARRAY OF Ast = ARRAY END\n"
    "\tFOR child: Ast IN left.children:\n"
    "\t\tchildren.push(child)\n"
    "\tEND\n"
    "\tFOR child: Ast IN right.children:\n"
    "\t\tchildren.push(child)\n"
    "\tEND\n"
    "\tRETURN ast_node(\"tokens\", EMPTY STRING, children)\n"
    "END FUNCTION ast_join\n";

/* Whether an expression converts to a structured Ast node.
   Anything else converts to token nodes, which preserves it
   exactly at the cost of structure. */
void freya_macro_construction_name(const FreyaExpr *expr,
                                   char *buffer, size_t size) {
    const char *name = expr->kind == FREYA_EXPR_CONSTRUCTION
                           ? expr->text
                           : expr->resolved_name;
    size_t used;
    size_t i;
    if (expr->module_alias != NULL) {
        snprintf(buffer, size, "%s.%s", expr->module_alias,
                 name == NULL ? "" : name);
    } else {
        snprintf(buffer, size, "%s", name == NULL ? "" : name);
    }
    if (expr->type_args.count == 0) {
        return;
    }
    used = strlen(buffer);
    if (used + 1 < size) {
        buffer[used++] = '<';
        buffer[used] = '\0';
    }
    for (i = 0; i < expr->type_args.count; i++) {
        char type_buffer[256];
        const FreyaType *type =
            *(FreyaType *const *)freya_vec_get(&expr->type_args, i);
        freya_type_name(type, type_buffer, sizeof type_buffer);
        used = strlen(buffer);
        snprintf(buffer + used, size - used, "%s%s",
                 i == 0 ? "" : ", ", type_buffer);
    }
    used = strlen(buffer);
    if (used + 1 < size) {
        buffer[used++] = '>';
        buffer[used] = '\0';
    }
}

int freya_macro_expr_supported(const FreyaExpr *expr) {
    size_t i;
    if (expr == NULL) {
        return 1;
    }
    switch (expr->kind) {
    case FREYA_EXPR_INTEGER:
    case FREYA_EXPR_FLOAT:
    case FREYA_EXPR_BOOLEAN:
    case FREYA_EXPR_STRING:
    case FREYA_EXPR_NAME:
        return 1;
    case FREYA_EXPR_UNARY:
    case FREYA_EXPR_OTHERWISE:
    case FREYA_EXPR_AWAIT:
    case FREYA_EXPR_UNSAFE:
    case FREYA_EXPR_CONVERT:
        return freya_macro_expr_supported(expr->left);
    case FREYA_EXPR_BINARY:
    case FREYA_EXPR_INDEX:
    case FREYA_EXPR_RANGE:
        return freya_macro_expr_supported(expr->left) &&
               freya_macro_expr_supported(expr->right);
    case FREYA_EXPR_FIELD:
        return freya_macro_expr_supported(expr->left);
    case FREYA_EXPR_CALL:
    case FREYA_EXPR_METHOD_CALL:
        if (!freya_macro_expr_supported(expr->left)) {
            return 0;
        }
        for (i = 0; i < expr->args.count; i++) {
            if (!freya_macro_expr_supported(*(FreyaExpr *const *)freya_vec_get(
                    &expr->args, i))) {
                return 0;
            }
        }
        return 1;
    case FREYA_EXPR_ARRAY_LITERAL:
    case FREYA_EXPR_TUPLE:
        for (i = 0; i < expr->args.count; i++) {
            if (!freya_macro_expr_supported(*(FreyaExpr *const *)freya_vec_get(
                    &expr->args, i))) {
                return 0;
            }
        }
        return 1;
    case FREYA_EXPR_CONSTRUCTION:
        for (i = 0; i < expr->fields.count; i++) {
            const FreyaFieldInit *field =
                (const FreyaFieldInit *)freya_vec_get(&expr->fields,
                                                      i);
            if (!freya_macro_expr_supported(field->value)) {
                return 0;
            }
        }
        return 1;
    case FREYA_EXPR_CONDITIONAL:
        for (i = 0; i < expr->args.count; i++) {
            if (!freya_macro_expr_supported(*(FreyaExpr *const *)freya_vec_get(
                    &expr->args, i))) {
                return 0;
            }
        }
        return freya_macro_expr_supported(expr->left);
    case FREYA_EXPR_ENUM_VARIANT:
        if (!expr->is_new_expr || expr->text == NULL ||
            strcmp(expr->text, "NEW") != 0) {
            return 0;
        }
        for (i = 0; i < expr->args.count; i++) {
            if (!freya_macro_expr_supported(
                    *(FreyaExpr *const *)freya_vec_get(
                        &expr->args, i))) {
                return 0;
            }
        }
        return 1;
    default:
        return 0;
    }
}

/* Emits Ast construction tokens for one expression. Unquote
   placeholders (names __freya_unquote_N) splice the recorded
   unquote expression tokens. */
static void emit_ast_node(QuoteEmit *quote, TokenVec *out,
                          const char *kind, const char *text,
                          size_t text_length, FreyaSpan span,
                          const FreyaExpr *const *children,
                          size_t child_count,
                          const char *const *child_texts);

void freya_macro_emit_expr_ast(QuoteEmit *quote, TokenVec *out,
                          const FreyaExpr *expr) {
    char buffer[128];
    size_t i;
    if (expr->kind == FREYA_EXPR_NAME && expr->text != NULL &&
        strncmp(expr->text, "__freya_unquote_", 16) == 0) {
        size_t index = (size_t)strtol(expr->text + 16, NULL, 10);
        if (index < quote->unquote_count) {
            freya_macro_tv_kind(out, FREYA_TOK_LPAREN, expr->span);
            for (i = 0; i < quote->unquote_counts[index]; i++) {
                freya_macro_tv_push(out, quote->unquotes[index][i]);
            }
            freya_macro_tv_kind(out, FREYA_TOK_RPAREN, expr->span);
            return;
        }
    }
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
        emit_ast_node(quote, out, "integer", buffer, strlen(buffer),
                      expr->span, NULL, 0, NULL);
        break;
    }
    case FREYA_EXPR_FLOAT:
        snprintf(buffer, sizeof buffer, "%.17g%s", expr->float_value,
                 expr->literal_kind == FREYA_TYPE_F32 ? "f32" : "");
        emit_ast_node(quote, out, "float", buffer, strlen(buffer),
                      expr->span, NULL, 0, NULL);
        break;
    case FREYA_EXPR_BOOLEAN:
        emit_ast_node(quote, out, "boolean",
                      expr->boolean_value ? "TRUE" : "FALSE",
                      expr->boolean_value ? 4 : 5, expr->span, NULL, 0,
                      NULL);
        break;
    case FREYA_EXPR_STRING:
        emit_ast_node(quote, out, "string", expr->text,
                      expr->text_length, expr->span, NULL, 0, NULL);
        break;
    case FREYA_EXPR_NAME:
        emit_ast_node(quote, out, "ident", expr->text,
                      strlen(expr->text), expr->span, NULL, 0, NULL);
        break;
    case FREYA_EXPR_UNARY: {
        const FreyaExpr *children[1] = {expr->left};
        emit_ast_node(quote, out, "unary", freya_macro_op_spelling(expr->op),
                      strlen(freya_macro_op_spelling(expr->op)), expr->span,
                      children, 1, NULL);
        break;
    }
    case FREYA_EXPR_OTHERWISE:
    case FREYA_EXPR_AWAIT:
    case FREYA_EXPR_UNSAFE:
    case FREYA_EXPR_CONVERT: {
        const FreyaExpr *children[1] = {expr->left};
        char type_buffer[256];
        const char *kind = expr->kind == FREYA_EXPR_OTHERWISE
                               ? "otherwise"
                           : expr->kind == FREYA_EXPR_AWAIT
                               ? "await"
                           : expr->kind == FREYA_EXPR_CONVERT
                               ? "convert"
                               : "unsafe";
        const char *text = expr->kind == FREYA_EXPR_OTHERWISE
                               ? (expr->otherwise_absent ? "absent"
                                                         : "error")
                           : expr->kind == FREYA_EXPR_CONVERT
                               ? freya_type_name(expr->convert_type,
                                                 type_buffer,
                                                 sizeof type_buffer)
                               : "";
        emit_ast_node(quote, out, kind, text, strlen(text),
                      expr->span, children, 1, NULL);
        break;
    }
    case FREYA_EXPR_BINARY: {
        const FreyaExpr *children[2] = {expr->left, expr->right};
        emit_ast_node(quote, out, "binary", freya_macro_op_spelling(expr->op),
                      strlen(freya_macro_op_spelling(expr->op)), expr->span,
                      children, 2, NULL);
        break;
    }
    case FREYA_EXPR_RANGE: {
        const FreyaExpr *children[2] = {expr->left, expr->right};
        emit_ast_node(quote, out, "range",
                      expr->inclusive ? "..=" : "..",
                      expr->inclusive ? 3 : 2, expr->span, children,
                      2, NULL);
        break;
    }
    case FREYA_EXPR_INDEX: {
        const FreyaExpr *children[2] = {expr->left, expr->right};
        emit_ast_node(quote, out, "index", "", 0, expr->span,
                      children, 2, NULL);
        break;
    }
    case FREYA_EXPR_FIELD: {
        const FreyaExpr *children[1] = {expr->left};
        emit_ast_node(quote, out, "field", expr->text,
                      strlen(expr->text), expr->span, children, 1,
                      NULL);
        break;
    }
    case FREYA_EXPR_CALL:
    case FREYA_EXPR_METHOD_CALL:
    case FREYA_EXPR_ARRAY_LITERAL:
    case FREYA_EXPR_TUPLE:
    case FREYA_EXPR_CONDITIONAL: {
        const char *kind =
            expr->kind == FREYA_EXPR_CALL ? "call"
            : expr->kind == FREYA_EXPR_METHOD_CALL ? "method"
            : expr->kind == FREYA_EXPR_ARRAY_LITERAL ? "array"
            : expr->kind == FREYA_EXPR_TUPLE ? "tuple"
                                             : "conditional";
        const char *text =
            expr->kind == FREYA_EXPR_METHOD_CALL ? expr->text : "";
        size_t total = expr->args.count +
                       (expr->left != NULL ? 1 : 0);
        const FreyaExpr **children = (const FreyaExpr **)malloc(
            (total == 0 ? 1 : total) * sizeof *children);
        size_t at = 0;
        if (children == NULL) {
            exit(1);
        }
        if (expr->left != NULL) {
            children[at++] = expr->left;
        }
        for (i = 0; i < expr->args.count; i++) {
            children[at++] =
                *(FreyaExpr *const *)freya_vec_get(&expr->args, i);
        }
        emit_ast_node(quote, out, kind, text, strlen(text),
                      expr->span, children, total, NULL);
        free((void *)children);
        break;
    }
    case FREYA_EXPR_CONSTRUCTION:
    case FREYA_EXPR_ENUM_VARIANT: {
        int is_new = expr->kind == FREYA_EXPR_ENUM_VARIANT;
        size_t total = is_new ? expr->args.count
                              : expr->fields.count;
        const FreyaExpr **children = (const FreyaExpr **)malloc(
            (total == 0 ? 1 : total) * sizeof *children);
        const char **texts = (const char **)malloc(
            (total == 0 ? 1 : total) * sizeof *texts);
        char name_buffer[512];
        if (children == NULL || texts == NULL) {
            exit(1);
        }
        if (is_new && (!expr->is_new_expr || expr->text == NULL ||
                       strcmp(expr->text, "NEW") != 0)) {
            quote->failed = 1;
            snprintf(quote->message, sizeof quote->message,
                     "quote expression form is not structured; use "
                     "quote_block for statements or build the node "
                     "with ast_* constructors");
            free((void *)children);
            free((void *)texts);
            break;
        }
        for (i = 0; i < total; i++) {
            if (is_new) {
                children[i] = *(FreyaExpr *const *)freya_vec_get(
                    &expr->args, i);
                texts[i] = i < expr->arg_names.count
                               ? *(const char *const *)freya_vec_get(
                                     &expr->arg_names, i)
                               : NULL;
            } else {
                const FreyaFieldInit *field =
                    (const FreyaFieldInit *)freya_vec_get(
                        &expr->fields, i);
                children[i] = field->value;
                texts[i] = field->name;
            }
        }
        freya_macro_construction_name(expr, name_buffer,
                                      sizeof name_buffer);
        emit_ast_node(quote, out, "structure", name_buffer,
                      strlen(name_buffer), expr->span, children,
                      total, texts);
        free((void *)children);
        free((void *)texts);
        break;
    }
    default:
        quote->failed = 1;
        snprintf(quote->message, sizeof quote->message,
                 "quote expression form is not structured; use "
                 "quote_block for statements or build the node "
                 "with ast_* constructors");
        break;
    }
}

/* new Ast(kind: "...", text: "...", children: [...], line: L,
   col: C, origin: 1) as tokens. child_texts, when given,
   wraps each named child in a field_init node of that name;
   a NULL entry keeps the child positional. */
static void emit_ast_node(QuoteEmit *quote, TokenVec *out,
                          const char *kind, const char *text,
                          size_t text_length, FreyaSpan span,
                          const FreyaExpr *const *children,
                          size_t child_count,
                          const char *const *child_texts) {
    size_t i;
    freya_macro_tv_kind(out, FREYA_TOK_NEW, span);
    freya_macro_tv_ident(out, "Ast", span);
    freya_macro_tv_kind(out, FREYA_TOK_LPAREN, span);
    freya_macro_tv_ident(out, "kind", span);
    freya_macro_tv_kind(out, FREYA_TOK_COLON, span);
    freya_macro_tv_string(out, kind, strlen(kind), span);
    freya_macro_tv_kind(out, FREYA_TOK_COMMA, span);
    freya_macro_tv_ident(out, "text", span);
    freya_macro_tv_kind(out, FREYA_TOK_COLON, span);
    {
        /* Callers pass stack buffers for literal text; the
           token must own arena storage. */
        char *copy = (char *)freya_arena_alloc(quote->arena,
                                               text_length + 1);
        memcpy(copy, text, text_length);
        copy[text_length] = '\0';
        freya_macro_tv_string(out, copy, text_length, span);
    }
    freya_macro_tv_kind(out, FREYA_TOK_COMMA, span);
    freya_macro_tv_ident(out, "children", span);
    freya_macro_tv_kind(out, FREYA_TOK_COLON, span);
    freya_macro_tv_kind(out, FREYA_TOK_ARRAY, span);
    for (i = 0; i < child_count; i++) {
        if (i > 0) {
            freya_macro_tv_kind(out, FREYA_TOK_COMMA, span);
        }
        if (child_texts != NULL && child_texts[i] != NULL) {
            const FreyaExpr *wrapped[1] = {children[i]};
            emit_ast_node(quote, out, "field_init", child_texts[i],
                          strlen(child_texts[i]), span, wrapped, 1,
                          NULL);
        } else {
            freya_macro_emit_expr_ast(quote, out, children[i]);
        }
    }
    freya_macro_tv_kind(out, FREYA_TOK_END, span);
    freya_macro_tv_kind(out, FREYA_TOK_COMMA, span);
    freya_macro_tv_ident(out, "line", span);
    freya_macro_tv_kind(out, FREYA_TOK_COLON, span);
    freya_macro_tv_integer(out, (int64_t)span.line, span);
    freya_macro_tv_kind(out, FREYA_TOK_COMMA, span);
    freya_macro_tv_ident(out, "col", span);
    freya_macro_tv_kind(out, FREYA_TOK_COLON, span);
    freya_macro_tv_integer(out, (int64_t)span.column, span);
    freya_macro_tv_kind(out, FREYA_TOK_COMMA, span);
    freya_macro_tv_ident(out, "origin", span);
    freya_macro_tv_kind(out, FREYA_TOK_COLON, span);
    freya_macro_tv_integer(out, 1, span);
    freya_macro_tv_kind(out, FREYA_TOK_RPAREN, span);
}

/* Emits a tokens-node construction from raw tokens, splicing
   $(...) and $name unquotes as Ast expressions. */
void freya_macro_emit_tokens_ast(FreyaArena *arena, TokenVec *out,
                            const FreyaToken *tokens, size_t count,
                            const char *kind, FreyaSpan span) {
    size_t i = 0;
    int first = 1;
    freya_macro_tv_kind(out, FREYA_TOK_NEW, span);
    freya_macro_tv_ident(out, "Ast", span);
    freya_macro_tv_kind(out, FREYA_TOK_LPAREN, span);
    freya_macro_tv_ident(out, "kind", span);
    freya_macro_tv_kind(out, FREYA_TOK_COLON, span);
    freya_macro_tv_string(out, kind, strlen(kind), span);
    freya_macro_tv_kind(out, FREYA_TOK_COMMA, span);
    freya_macro_tv_ident(out, "text", span);
    freya_macro_tv_kind(out, FREYA_TOK_COLON, span);
    freya_macro_tv_string(out, "", 0, span);
    freya_macro_tv_kind(out, FREYA_TOK_COMMA, span);
    freya_macro_tv_ident(out, "children", span);
    freya_macro_tv_kind(out, FREYA_TOK_COLON, span);
    freya_macro_tv_kind(out, FREYA_TOK_ARRAY, span);
    while (i < count) {
        if (!first) {
            freya_macro_tv_kind(out, FREYA_TOK_COMMA, span);
        }
        first = 0;
        if (tokens[i].kind == FREYA_TOK_DOLLAR && i + 1 < count &&
            tokens[i + 1].kind == FREYA_TOK_LPAREN) {
            int depth = 0;
            size_t j = i + 1;
            freya_macro_tv_kind(out, FREYA_TOK_LPAREN, span);
            for (; j < count; j++) {
                if (tokens[j].kind == FREYA_TOK_LPAREN) {
                    depth++;
                    if (depth > 1) {
                        freya_macro_tv_push(out, tokens[j]);
                    }
                } else if (tokens[j].kind == FREYA_TOK_RPAREN) {
                    depth--;
                    if (depth == 0) {
                        break;
                    }
                    freya_macro_tv_push(out, tokens[j]);
                } else {
                    freya_macro_tv_push(out, tokens[j]);
                }
            }
            freya_macro_tv_kind(out, FREYA_TOK_RPAREN, span);
            i = j + 1;
        } else if (tokens[i].kind == FREYA_TOK_DOLLAR &&
                   i + 1 < count &&
                   tokens[i + 1].kind == FREYA_TOK_IDENT) {
            freya_macro_tv_push(out, tokens[i + 1]);
            i += 2;
        } else {
            const char *spelling = freya_macro_token_spelling(arena, &tokens[i]);
            freya_macro_tv_kind(out, FREYA_TOK_NEW, span);
            freya_macro_tv_ident(out, "Ast", span);
            freya_macro_tv_kind(out, FREYA_TOK_LPAREN, span);
            freya_macro_tv_ident(out, "kind", span);
            freya_macro_tv_kind(out, FREYA_TOK_COLON, span);
            freya_macro_tv_string(out, "token", 5, span);
            freya_macro_tv_kind(out, FREYA_TOK_COMMA, span);
            freya_macro_tv_ident(out, "text", span);
            freya_macro_tv_kind(out, FREYA_TOK_COLON, span);
            freya_macro_tv_string(out, spelling, strlen(spelling), span);
            freya_macro_tv_kind(out, FREYA_TOK_COMMA, span);
            freya_macro_tv_ident(out, "children", span);
            freya_macro_tv_kind(out, FREYA_TOK_COLON, span);
            freya_macro_tv_kind(out, FREYA_TOK_ARRAY, span);
            freya_macro_tv_kind(out, FREYA_TOK_END, span);
            freya_macro_tv_kind(out, FREYA_TOK_COMMA, span);
            freya_macro_tv_ident(out, "line", span);
            freya_macro_tv_kind(out, FREYA_TOK_COLON, span);
            freya_macro_tv_integer(out, (int64_t)tokens[i].span.line, span);
            freya_macro_tv_kind(out, FREYA_TOK_COMMA, span);
            freya_macro_tv_ident(out, "col", span);
            freya_macro_tv_kind(out, FREYA_TOK_COLON, span);
            freya_macro_tv_integer(out, (int64_t)tokens[i].span.column, span);
            freya_macro_tv_kind(out, FREYA_TOK_COMMA, span);
            freya_macro_tv_ident(out, "origin", span);
            freya_macro_tv_kind(out, FREYA_TOK_COLON, span);
            freya_macro_tv_integer(out, 1, span);
            freya_macro_tv_kind(out, FREYA_TOK_RPAREN, span);
            i++;
        }
    }
    freya_macro_tv_kind(out, FREYA_TOK_END, span);
    freya_macro_tv_kind(out, FREYA_TOK_COMMA, span);
    freya_macro_tv_ident(out, "line", span);
    freya_macro_tv_kind(out, FREYA_TOK_COLON, span);
    freya_macro_tv_integer(out, (int64_t)span.line, span);
    freya_macro_tv_kind(out, FREYA_TOK_COMMA, span);
    freya_macro_tv_ident(out, "col", span);
    freya_macro_tv_kind(out, FREYA_TOK_COLON, span);
    freya_macro_tv_integer(out, (int64_t)span.column, span);
    freya_macro_tv_kind(out, FREYA_TOK_COMMA, span);
    freya_macro_tv_ident(out, "origin", span);
    freya_macro_tv_kind(out, FREYA_TOK_COLON, span);
    freya_macro_tv_integer(out, 1, span);
    freya_macro_tv_kind(out, FREYA_TOK_RPAREN, span);
}

