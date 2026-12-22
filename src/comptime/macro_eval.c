#include "freya/comptime.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "freya/ast.h"
#include "freya/bytecode.h"
#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/core.h"
#include "freya/lexer.h"
#include "freya/parser.h"
#include "freya/value.h"
#include "freya/vm.h"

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

#define FREYA_MACRO_EVAL_BUDGET 20000000u
#define FREYA_MACRO_EVAL_MEMORY_CAP (64u * 1024u * 1024u)
#define FREYA_MACRO_MAX_NODES 100000
#define FREYA_MACRO_MAX_NODE_DEPTH 512

typedef struct {
    FreyaToken *tokens;
    size_t count;
    size_t capacity;
    int failed;
    char message[256];
} TokenVec;

static void tv_push(TokenVec *vec, FreyaToken token) {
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

static FreyaToken make_token(FreyaTokenKind kind, const char *text,
                             FreyaSpan span) {
    FreyaToken token;
    memset(&token, 0, sizeof token);
    token.kind = kind;
    token.text = text;
    token.text_length = text == NULL ? 0 : strlen(text);
    token.span = span;
    return token;
}

static void tv_ident(TokenVec *vec, const char *text, FreyaSpan span) {
    tv_push(vec, make_token(FREYA_TOK_IDENT, text, span));
}

static void tv_kind(TokenVec *vec, FreyaTokenKind kind,
                    FreyaSpan span) {
    tv_push(vec, make_token(kind, NULL, span));
}

static void tv_string(TokenVec *vec, const char *text, size_t length,
                      FreyaSpan span) {
    FreyaToken token = make_token(FREYA_TOK_STRING, text, span);
    token.text_length = length;
    tv_push(vec, token);
}

static void tv_int(TokenVec *vec, int64_t value, FreyaSpan span) {
    FreyaToken token = make_token(FREYA_TOK_INT, NULL, span);
    token.int_value = value;
    token.uint_value = (uint64_t)value;
    token.literal_kind = FREYA_TYPE_INT;
    tv_push(vec, token);
}

/* Spelling of one token, for token Ast nodes. Strings and
   chars are re-quoted with escapes so the spelling lexes back
   to the same literal. The buffer is arena-owned. */
static const char *token_spelling(FreyaArena *arena,
                                  const FreyaToken *token) {
    char buffer[512];
    size_t i;
    switch (token->kind) {
    case FREYA_TOK_IDENT:
        return token->text;
    case FREYA_TOK_INT: {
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
                     (long long)token->int_value, suffix);
        }
        return freya_arena_strdup(arena, buffer);
    }
    case FREYA_TOK_FLOAT:
        snprintf(buffer, sizeof buffer, "%.17g%s",
                 token->float_value,
                 token->literal_kind == FREYA_TYPE_F32 ? "f32" : "");
        return freya_arena_strdup(arena, buffer);
    case FREYA_TOK_STRING: {
        size_t used = 0;
        char *out = (char *)freya_arena_alloc(
            arena, token->text_length * 4 + 3);
        out[used++] = '"';
        for (i = 0; i < token->text_length; i++) {
            unsigned char c = (unsigned char)token->text[i];
            if (c == '"' || c == '\\') {
                out[used++] = '\\';
                out[used++] = (char)c;
            } else if (c == '\n') {
                out[used++] = '\\';
                out[used++] = 'n';
            } else if (c == '\t') {
                out[used++] = '\\';
                out[used++] = 't';
            } else if (c == '\r') {
                out[used++] = '\\';
                out[used++] = 'r';
            } else if (c == 0) {
                out[used++] = '\\';
                out[used++] = '0';
            } else {
                out[used++] = (char)c;
            }
        }
        out[used++] = '"';
        out[used] = '\0';
        return out;
    }
    case FREYA_TOK_CHAR:
        if (token->int_value >= 0x20 && token->int_value < 0x7F &&
            token->int_value != '\'' && token->int_value != '\\') {
            snprintf(buffer, sizeof buffer, "'%c'",
                     (int)token->int_value);
        } else {
            snprintf(buffer, sizeof buffer, "'\\u{%llx}'",
                     (long long)token->int_value);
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
            {FREYA_TOK_NEWLINE, "\n"}, {FREYA_TOK_FUNCTION, "function"},
            {FREYA_TOK_STRUCT, "struct"}, {FREYA_TOK_ENUM, "enum"},
            {FREYA_TOK_MATCH, "match"}, {FREYA_TOK_IMPL, "impl"},
            {FREYA_TOK_PUB, "pub"}, {FREYA_TOK_IMPORT, "import"},
            {FREYA_TOK_AS, "as"}, {FREYA_TOK_LET, "let"},
            {FREYA_TOK_VAR, "var"}, {FREYA_TOK_IF, "if"},
            {FREYA_TOK_ELIF, "elif"}, {FREYA_TOK_ELSE, "else"},
            {FREYA_TOK_WHILE, "while"}, {FREYA_TOK_FOR, "for"},
            {FREYA_TOK_IN, "in"}, {FREYA_TOK_BREAK, "break"},
            {FREYA_TOK_CONTINUE, "continue"},
            {FREYA_TOK_RETURN, "return"}, {FREYA_TOK_END, "end"},
            {FREYA_TOK_TRUE, "true"}, {FREYA_TOK_FALSE, "false"},
            {FREYA_TOK_AND, "and"}, {FREYA_TOK_OR, "or"},
            {FREYA_TOK_NOT, "not"}, {FREYA_TOK_FN, "fn"},
            {FREYA_TOK_TYPE, "type"}, {FREYA_TOK_CONST, "const"},
            {FREYA_TOK_TRAIT, "trait"}, {FREYA_TOK_YIELD, "yield"},
            {FREYA_TOK_GENERATOR, "generator"},
            {FREYA_TOK_ASYNC, "async"}, {FREYA_TOK_AWAIT, "await"},
            {FREYA_TOK_EXTERN, "extern"}, {FREYA_TOK_UNSAFE, "unsafe"},
            {FREYA_TOK_COLON, ":"}, {FREYA_TOK_COMMA, ","},
            {FREYA_TOK_DOT, "."}, {FREYA_TOK_DOTDOT, ".."},
            {FREYA_TOK_LPAREN, "("}, {FREYA_TOK_RPAREN, ")"},
            {FREYA_TOK_LBRACKET, "["}, {FREYA_TOK_RBRACKET, "]"},
            {FREYA_TOK_LBRACE, "{"}, {FREYA_TOK_RBRACE, "}"},
            {FREYA_TOK_ARROW, "->"}, {FREYA_TOK_ASSIGN, "="},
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
            {FREYA_TOK_USE, "use"}, {FREYA_TOK_DOLLAR, "$"},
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

static const char *op_spelling(FreyaOp op) {
    switch (op) {
    case FREYA_OP_NEG: return "-";
    case FREYA_OP_NOT: return "not";
    case FREYA_OP_ADD: return "+";
    case FREYA_OP_SUB: return "-";
    case FREYA_OP_MUL: return "*";
    case FREYA_OP_DIV: return "/";
    case FREYA_OP_MOD: return "%";
    case FREYA_OP_EQ: return "==";
    case FREYA_OP_NE: return "!=";
    case FREYA_OP_LT: return "<";
    case FREYA_OP_LE: return "<=";
    case FREYA_OP_GT: return ">";
    case FREYA_OP_GE: return ">=";
    case FREYA_OP_AND: return "and";
    case FREYA_OP_OR: return "or";
    case FREYA_OP_BIT_AND: return "&";
    case FREYA_OP_BIT_OR: return "|";
    case FREYA_OP_BIT_XOR: return "^";
    case FREYA_OP_BIT_NOT: return "~";
    case FREYA_OP_SHL: return "<<";
    case FREYA_OP_SHR: return ">>";
    case FREYA_OP_POW: return "**";
    case FREYA_OP_FLOOR_DIV: return "div";
    case FREYA_OP_IN: return "in";
    case FREYA_OP_NOT_IN: return "not in";
    case FREYA_OP_POS: return "+";
    }
    return "+";
}

/* The Ast prelude: the node type and constructors available
   in every macro body. Origin 1 marks macro-introduced
   identifiers as hygienic; argument nodes carry origin 0. */
static const char *AST_PRELUDE =
    "struct Ast:\n"
    "\tkind: string\n"
    "\ttext: string\n"
    "\tchildren: Ast[]\n"
    "\tline: int\n"
    "\tcol: int\n"
    "\torigin: int\n"
    "end\n"
    "function ast_node(kind: string, text: string, "
    "children: Ast[]) -> Ast:\n"
    "\treturn Ast { kind: kind, text: text, children: children, "
    "line: 0, col: 0, origin: 1 }\n"
    "end\n"
    "function ast_ident(name: string) -> Ast:\n"
    "\treturn ast_node(\"ident\", name, [])\n"
    "end\n"
    "function ast_int(value: int) -> Ast:\n"
    "\treturn ast_node(\"int\", \"{value}\", [])\n"
    "end\n"
    "function ast_string(value: string) -> Ast:\n"
    "\treturn ast_node(\"string\", value, [])\n"
    "end\n"
    "function ast_bool(value: bool) -> Ast:\n"
    "\treturn ast_node(\"bool\", value ? \"true\" : \"false\", [])\n"
    "end\n"
    "function ast_binary(op: string, left: Ast, right: Ast) -> Ast:\n"
    "\treturn ast_node(\"binary\", op, [left, right])\n"
    "end\n"
    "function ast_unary(op: string, operand: Ast) -> Ast:\n"
    "\treturn ast_node(\"unary\", op, [operand])\n"
    "end\n"
    "function ast_call(callee: Ast, args: Ast[]) -> Ast:\n"
    "\tvar children: Ast[] = [callee]\n"
    "\tfor arg: Ast in args:\n"
    "\t\tchildren.push(arg)\n"
    "\tend\n"
    "\treturn ast_node(\"call\", \"\", children)\n"
    "end\n"
    "function ast_field(object: Ast, name: string) -> Ast:\n"
    "\treturn ast_node(\"field\", name, [object])\n"
    "end\n"
    "function ast_index(object: Ast, index: Ast) -> Ast:\n"
    "\treturn ast_node(\"index\", \"\", [object, index])\n"
    "end\n"
    "function ast_array(items: Ast[]) -> Ast:\n"
    "\treturn ast_node(\"array\", \"\", items)\n"
    "end\n"
    "function ast_block(statements: Ast[]) -> Ast:\n"
    "\treturn ast_node(\"block\", \"\", statements)\n"
    "end\n"
    "function ast_items(items: Ast[]) -> Ast:\n"
    "\treturn ast_node(\"items\", \"\", items)\n"
    "end\n"
    "function ast_tokens(children: Ast[]) -> Ast:\n"
    "\treturn ast_node(\"tokens\", \"\", children)\n"
    "end\n"
    "function ast_token(text: string) -> Ast:\n"
    "\treturn ast_node(\"token\", text, [])\n"
    "end\n"
    "function ast_join(left: Ast, right: Ast) -> Ast:\n"
    "\tvar children: Ast[] = []\n"
    "\tfor child: Ast in left.children:\n"
    "\t\tchildren.push(child)\n"
    "\tend\n"
    "\tfor child: Ast in right.children:\n"
    "\t\tchildren.push(child)\n"
    "\tend\n"
    "\treturn ast_node(\"tokens\", \"\", children)\n"
    "end\n";

/* Whether an expression converts to a structured Ast node.
   Anything else converts to token nodes, which preserves it
   exactly at the cost of structure. */
static int expr_supported(const FreyaExpr *expr) {
    size_t i;
    if (expr == NULL) {
        return 1;
    }
    switch (expr->kind) {
    case FREYA_EXPR_INT:
    case FREYA_EXPR_FLOAT:
    case FREYA_EXPR_BOOL:
    case FREYA_EXPR_STRING:
    case FREYA_EXPR_NAME:
        return 1;
    case FREYA_EXPR_UNARY:
    case FREYA_EXPR_TRY:
    case FREYA_EXPR_AWAIT:
    case FREYA_EXPR_UNSAFE:
        return expr_supported(expr->left);
    case FREYA_EXPR_BINARY:
    case FREYA_EXPR_INDEX:
    case FREYA_EXPR_RANGE:
        return expr_supported(expr->left) &&
               expr_supported(expr->right);
    case FREYA_EXPR_FIELD:
        return expr_supported(expr->left);
    case FREYA_EXPR_CALL:
    case FREYA_EXPR_METHOD_CALL:
        if (!expr_supported(expr->left)) {
            return 0;
        }
        for (i = 0; i < expr->args.count; i++) {
            if (!expr_supported(*(FreyaExpr *const *)freya_vec_get(
                    &expr->args, i))) {
                return 0;
            }
        }
        return 1;
    case FREYA_EXPR_ARRAY_LITERAL:
    case FREYA_EXPR_TUPLE:
        for (i = 0; i < expr->args.count; i++) {
            if (!expr_supported(*(FreyaExpr *const *)freya_vec_get(
                    &expr->args, i))) {
                return 0;
            }
        }
        return 1;
    case FREYA_EXPR_STRUCT_LITERAL:
        for (i = 0; i < expr->fields.count; i++) {
            const FreyaFieldInit *field =
                (const FreyaFieldInit *)freya_vec_get(&expr->fields,
                                                      i);
            if (!expr_supported(field->value)) {
                return 0;
            }
        }
        return 1;
    case FREYA_EXPR_TERNARY:
        for (i = 0; i < expr->args.count; i++) {
            if (!expr_supported(*(FreyaExpr *const *)freya_vec_get(
                    &expr->args, i))) {
                return 0;
            }
        }
        return expr_supported(expr->left);
    default:
        return 0;
    }
}

/* Emits Ast construction tokens for one expression. Unquote
   placeholders (names __freya_unquote_N) splice the recorded
   unquote expression tokens. */
typedef struct {
    FreyaArena *arena;
    const FreyaToken **unquotes;
    const size_t *unquote_counts;
    size_t unquote_count;
    int failed;
    char message[256];
} QuoteEmit;

static void emit_ast_node(QuoteEmit *quote, TokenVec *out,
                          const char *kind, const char *text,
                          size_t text_length, FreyaSpan span,
                          const FreyaExpr *const *children,
                          size_t child_count,
                          const char *const *child_texts);

static void emit_expr_ast(QuoteEmit *quote, TokenVec *out,
                          const FreyaExpr *expr) {
    char buffer[128];
    size_t i;
    if (expr->kind == FREYA_EXPR_NAME && expr->text != NULL &&
        strncmp(expr->text, "__freya_unquote_", 16) == 0) {
        size_t index = (size_t)strtol(expr->text + 16, NULL, 10);
        if (index < quote->unquote_count) {
            tv_kind(out, FREYA_TOK_LPAREN, expr->span);
            for (i = 0; i < quote->unquote_counts[index]; i++) {
                tv_push(out, quote->unquotes[index][i]);
            }
            tv_kind(out, FREYA_TOK_RPAREN, expr->span);
            return;
        }
    }
    switch (expr->kind) {
    case FREYA_EXPR_INT: {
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
                     (long long)expr->int_value, suffix);
        }
        emit_ast_node(quote, out, "int", buffer, strlen(buffer),
                      expr->span, NULL, 0, NULL);
        break;
    }
    case FREYA_EXPR_FLOAT:
        snprintf(buffer, sizeof buffer, "%.17g%s", expr->float_value,
                 expr->literal_kind == FREYA_TYPE_F32 ? "f32" : "");
        emit_ast_node(quote, out, "float", buffer, strlen(buffer),
                      expr->span, NULL, 0, NULL);
        break;
    case FREYA_EXPR_BOOL:
        emit_ast_node(quote, out, "bool",
                      expr->bool_value ? "true" : "false",
                      expr->bool_value ? 4 : 5, expr->span, NULL, 0,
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
        emit_ast_node(quote, out, "unary", op_spelling(expr->op),
                      strlen(op_spelling(expr->op)), expr->span,
                      children, 1, NULL);
        break;
    }
    case FREYA_EXPR_TRY:
    case FREYA_EXPR_AWAIT:
    case FREYA_EXPR_UNSAFE: {
        const FreyaExpr *children[1] = {expr->left};
        const char *kind = expr->kind == FREYA_EXPR_TRY ? "try"
                           : expr->kind == FREYA_EXPR_AWAIT
                               ? "await"
                               : "unsafe";
        emit_ast_node(quote, out, kind, "", 0, expr->span, children,
                      1, NULL);
        break;
    }
    case FREYA_EXPR_BINARY: {
        const FreyaExpr *children[2] = {expr->left, expr->right};
        emit_ast_node(quote, out, "binary", op_spelling(expr->op),
                      strlen(op_spelling(expr->op)), expr->span,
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
    case FREYA_EXPR_TERNARY: {
        const char *kind =
            expr->kind == FREYA_EXPR_CALL ? "call"
            : expr->kind == FREYA_EXPR_METHOD_CALL ? "method"
            : expr->kind == FREYA_EXPR_ARRAY_LITERAL ? "array"
            : expr->kind == FREYA_EXPR_TUPLE ? "tuple"
                                             : "ternary";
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
    case FREYA_EXPR_STRUCT_LITERAL: {
        size_t total = expr->fields.count;
        const FreyaExpr **children = (const FreyaExpr **)malloc(
            (total == 0 ? 1 : total) * sizeof *children);
        const char **texts = (const char **)malloc(
            (total == 0 ? 1 : total) * sizeof *texts);
        char name_buffer[256];
        if (children == NULL || texts == NULL) {
            exit(1);
        }
        for (i = 0; i < total; i++) {
            const FreyaFieldInit *field =
                (const FreyaFieldInit *)freya_vec_get(&expr->fields,
                                                      i);
            children[i] = field->value;
            texts[i] = field->name;
        }
        if (expr->module_alias != NULL) {
            snprintf(name_buffer, sizeof name_buffer, "%s.%s",
                     expr->module_alias, expr->text);
        } else {
            snprintf(name_buffer, sizeof name_buffer, "%s",
                     expr->text);
        }
        emit_ast_node(quote, out, "struct", name_buffer,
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

/* Ast { kind: "...", text: "...", children: [...], line: L,
   col: C, origin: 1 } as tokens. child_texts, when given,
   wraps each child in a field_init node of that name. */
static void emit_ast_node(QuoteEmit *quote, TokenVec *out,
                          const char *kind, const char *text,
                          size_t text_length, FreyaSpan span,
                          const FreyaExpr *const *children,
                          size_t child_count,
                          const char *const *child_texts) {
    size_t i;
    tv_ident(out, "Ast", span);
    tv_kind(out, FREYA_TOK_LBRACE, span);
    tv_ident(out, "kind", span);
    tv_kind(out, FREYA_TOK_COLON, span);
    tv_string(out, kind, strlen(kind), span);
    tv_kind(out, FREYA_TOK_COMMA, span);
    tv_ident(out, "text", span);
    tv_kind(out, FREYA_TOK_COLON, span);
    {
        /* Callers pass stack buffers for literal text; the
           token must own arena storage. */
        char *copy = (char *)freya_arena_alloc(quote->arena,
                                               text_length + 1);
        memcpy(copy, text, text_length);
        copy[text_length] = '\0';
        tv_string(out, copy, text_length, span);
    }
    tv_kind(out, FREYA_TOK_COMMA, span);
    tv_ident(out, "children", span);
    tv_kind(out, FREYA_TOK_COLON, span);
    tv_kind(out, FREYA_TOK_LBRACKET, span);
    for (i = 0; i < child_count; i++) {
        if (i > 0) {
            tv_kind(out, FREYA_TOK_COMMA, span);
        }
        if (child_texts != NULL) {
            const FreyaExpr *wrapped[1] = {children[i]};
            emit_ast_node(quote, out, "field_init", child_texts[i],
                          strlen(child_texts[i]), span, wrapped, 1,
                          NULL);
        } else {
            emit_expr_ast(quote, out, children[i]);
        }
    }
    tv_kind(out, FREYA_TOK_RBRACKET, span);
    tv_kind(out, FREYA_TOK_COMMA, span);
    tv_ident(out, "line", span);
    tv_kind(out, FREYA_TOK_COLON, span);
    tv_int(out, (int64_t)span.line, span);
    tv_kind(out, FREYA_TOK_COMMA, span);
    tv_ident(out, "col", span);
    tv_kind(out, FREYA_TOK_COLON, span);
    tv_int(out, (int64_t)span.column, span);
    tv_kind(out, FREYA_TOK_COMMA, span);
    tv_ident(out, "origin", span);
    tv_kind(out, FREYA_TOK_COLON, span);
    tv_int(out, 1, span);
    tv_kind(out, FREYA_TOK_RBRACE, span);
}

/* Emits a tokens-node construction from raw tokens, splicing
   $(...) and $name unquotes as Ast expressions. */
static void emit_tokens_ast(FreyaArena *arena, TokenVec *out,
                            const FreyaToken *tokens, size_t count,
                            const char *kind, FreyaSpan span) {
    size_t i = 0;
    int first = 1;
    tv_ident(out, "Ast", span);
    tv_kind(out, FREYA_TOK_LBRACE, span);
    tv_ident(out, "kind", span);
    tv_kind(out, FREYA_TOK_COLON, span);
    tv_string(out, kind, strlen(kind), span);
    tv_kind(out, FREYA_TOK_COMMA, span);
    tv_ident(out, "text", span);
    tv_kind(out, FREYA_TOK_COLON, span);
    tv_string(out, "", 0, span);
    tv_kind(out, FREYA_TOK_COMMA, span);
    tv_ident(out, "children", span);
    tv_kind(out, FREYA_TOK_COLON, span);
    tv_kind(out, FREYA_TOK_LBRACKET, span);
    while (i < count) {
        if (!first) {
            tv_kind(out, FREYA_TOK_COMMA, span);
        }
        first = 0;
        if (tokens[i].kind == FREYA_TOK_DOLLAR && i + 1 < count &&
            tokens[i + 1].kind == FREYA_TOK_LPAREN) {
            int depth = 0;
            size_t j = i + 1;
            tv_kind(out, FREYA_TOK_LPAREN, span);
            for (; j < count; j++) {
                if (tokens[j].kind == FREYA_TOK_LPAREN) {
                    depth++;
                    if (depth > 1) {
                        tv_push(out, tokens[j]);
                    }
                } else if (tokens[j].kind == FREYA_TOK_RPAREN) {
                    depth--;
                    if (depth == 0) {
                        break;
                    }
                    tv_push(out, tokens[j]);
                } else {
                    tv_push(out, tokens[j]);
                }
            }
            tv_kind(out, FREYA_TOK_RPAREN, span);
            i = j + 1;
        } else if (tokens[i].kind == FREYA_TOK_DOLLAR &&
                   i + 1 < count &&
                   tokens[i + 1].kind == FREYA_TOK_IDENT) {
            tv_push(out, tokens[i + 1]);
            i += 2;
        } else {
            const char *spelling = token_spelling(arena, &tokens[i]);
            tv_ident(out, "Ast", span);
            tv_kind(out, FREYA_TOK_LBRACE, span);
            tv_ident(out, "kind", span);
            tv_kind(out, FREYA_TOK_COLON, span);
            tv_string(out, "token", 5, span);
            tv_kind(out, FREYA_TOK_COMMA, span);
            tv_ident(out, "text", span);
            tv_kind(out, FREYA_TOK_COLON, span);
            tv_string(out, spelling, strlen(spelling), span);
            tv_kind(out, FREYA_TOK_COMMA, span);
            tv_ident(out, "children", span);
            tv_kind(out, FREYA_TOK_COLON, span);
            tv_kind(out, FREYA_TOK_LBRACKET, span);
            tv_kind(out, FREYA_TOK_RBRACKET, span);
            tv_kind(out, FREYA_TOK_COMMA, span);
            tv_ident(out, "line", span);
            tv_kind(out, FREYA_TOK_COLON, span);
            tv_int(out, (int64_t)tokens[i].span.line, span);
            tv_kind(out, FREYA_TOK_COMMA, span);
            tv_ident(out, "col", span);
            tv_kind(out, FREYA_TOK_COLON, span);
            tv_int(out, (int64_t)tokens[i].span.column, span);
            tv_kind(out, FREYA_TOK_COMMA, span);
            tv_ident(out, "origin", span);
            tv_kind(out, FREYA_TOK_COLON, span);
            tv_int(out, 1, span);
            tv_kind(out, FREYA_TOK_RBRACE, span);
            i++;
        }
    }
    tv_kind(out, FREYA_TOK_RBRACKET, span);
    tv_kind(out, FREYA_TOK_COMMA, span);
    tv_ident(out, "line", span);
    tv_kind(out, FREYA_TOK_COLON, span);
    tv_int(out, (int64_t)span.line, span);
    tv_kind(out, FREYA_TOK_COMMA, span);
    tv_ident(out, "col", span);
    tv_kind(out, FREYA_TOK_COLON, span);
    tv_int(out, (int64_t)span.column, span);
    tv_kind(out, FREYA_TOK_COMMA, span);
    tv_ident(out, "origin", span);
    tv_kind(out, FREYA_TOK_COLON, span);
    tv_int(out, 1, span);
    tv_kind(out, FREYA_TOK_RBRACE, span);
}

/* ---- quote transform over the macro body ---- */

static int ident_is(const FreyaToken *token, const char *name) {
    return token->kind == FREYA_TOK_IDENT && token->text != NULL &&
           strcmp(token->text, name) == 0;
}

static int token_opens_block(const FreyaToken *tokens, size_t count,
                             size_t i) {
    const FreyaToken *token = &tokens[i];
    switch (token->kind) {
    case FREYA_TOK_FUNCTION:
    case FREYA_TOK_STRUCT:
    case FREYA_TOK_ENUM:
    case FREYA_TOK_IMPL:
    case FREYA_TOK_TRAIT:
    case FREYA_TOK_IF:
    case FREYA_TOK_WHILE:
    case FREYA_TOK_FOR:
    case FREYA_TOK_MATCH:
    case FREYA_TOK_GENERATOR:
        return 1;
    case FREYA_TOK_FN: {
        /* A lambda fn(...) -> T: opens; a function type does
           not end in a colon at this nesting. */
        int depth = 0;
        size_t j;
        for (j = i + 1; j < count; j++) {
            if (tokens[j].kind == FREYA_TOK_LPAREN ||
                tokens[j].kind == FREYA_TOK_LBRACKET ||
                tokens[j].kind == FREYA_TOK_LT) {
                depth++;
            } else if (tokens[j].kind == FREYA_TOK_RPAREN ||
                       tokens[j].kind == FREYA_TOK_RBRACKET ||
                       tokens[j].kind == FREYA_TOK_GT) {
                depth--;
                if (depth == 0 && tokens[j].kind == FREYA_TOK_RPAREN) {
                    size_t k = j + 1;
                    if (k < count &&
                        tokens[k].kind == FREYA_TOK_ARROW) {
                        k++;
                        while (k < count &&
                               tokens[k].kind != FREYA_TOK_COLON &&
                               tokens[k].kind != FREYA_TOK_NEWLINE) {
                            k++;
                        }
                    }
                    return k < count &&
                           tokens[k].kind == FREYA_TOK_COLON;
                }
            } else if (tokens[j].kind == FREYA_TOK_NEWLINE &&
                       depth == 0) {
                return 0;
            }
        }
        return 0;
    }
    default:
        break;
    }
    if (token->kind == FREYA_TOK_IDENT) {
        static const char *const openers[] = {
            "class", "template", "macro", "comptime", "quote_block",
            "quote_item", "test", "setup", "teardown",
        };
        size_t k;
        for (k = 0; k < sizeof openers / sizeof openers[0]; k++) {
            if (ident_is(token, openers[k])) {
                /* test/setup/teardown only open as declarations:
                   followed by a string or a colon. */
                if (k >= 6) {
                    return i + 1 < count &&
                           (tokens[i + 1].kind == FREYA_TOK_STRING ||
                            tokens[i + 1].kind == FREYA_TOK_COLON);
                }
                return 1;
            }
        }
    }
    return 0;
}

/* Transforms quote forms in a macro body to Ast construction
   tokens. Returns 0 with a message on malformed quote use. */
static int transform_body(FreyaArena *arena, const FreyaToken *body,
                          size_t body_count, TokenVec *out,
                          char *message, size_t message_capacity,
                          FreyaSpan *error_span) {
    size_t i = 0;
    while (i < body_count) {
        const FreyaToken *token = &body[i];
        if (token->kind == FREYA_TOK_DOLLAR) {
            snprintf(message, message_capacity,
                     "unquote outside a quote form");
            *error_span = token->span;
            return 0;
        }
        if ((ident_is(token, "quote") ||
             ident_is(token, "quote_type") ||
             ident_is(token, "quote_pattern")) &&
            i + 1 < body_count &&
            body[i + 1].kind == FREYA_TOK_LPAREN &&
            !(i > 0 && body[i - 1].kind == FREYA_TOK_DOT)) {
            int depth = 0;
            size_t j = i + 1;
            size_t inner_start = i + 2;
            size_t inner_end;
            for (; j < body_count; j++) {
                if (body[j].kind == FREYA_TOK_LPAREN) {
                    depth++;
                } else if (body[j].kind == FREYA_TOK_RPAREN) {
                    depth--;
                    if (depth == 0) {
                        break;
                    }
                }
            }
            if (j >= body_count) {
                snprintf(message, message_capacity,
                         "unterminated quote form");
                *error_span = token->span;
                return 0;
            }
            inner_end = j;
            if (ident_is(token, "quote")) {
                /* Replace unquotes with placeholders, parse,
                   and emit structured construction when the
                   form supports it. */
                TokenVec inner = {NULL, 0, 0, 0, {0}};
                const FreyaToken *unquotes[64];
                size_t unquote_counts[64];
                size_t unquote_count = 0;
                size_t k = inner_start;
                FreyaDiagList scratch;
                FreyaExpr *expr;
                QuoteEmit quote;
                while (k < inner_end) {
                    if (body[k].kind == FREYA_TOK_DOLLAR &&
                        k + 1 < inner_end &&
                        (body[k + 1].kind == FREYA_TOK_LPAREN ||
                         body[k + 1].kind == FREYA_TOK_IDENT)) {
                        char name_buffer[40];
                        if (unquote_count >= 64) {
                            snprintf(message, message_capacity,
                                     "too many unquotes in one "
                                     "quote (limit 64)");
                            *error_span = token->span;
                            free(inner.tokens);
                            return 0;
                        }
                        if (body[k + 1].kind == FREYA_TOK_IDENT) {
                            unquotes[unquote_count] = &body[k + 1];
                            unquote_counts[unquote_count] = 1;
                            k += 2;
                        } else {
                            int udepth = 0;
                            size_t m = k + 1;
                            for (; m < inner_end; m++) {
                                if (body[m].kind ==
                                    FREYA_TOK_LPAREN) {
                                    udepth++;
                                } else if (body[m].kind ==
                                           FREYA_TOK_RPAREN) {
                                    udepth--;
                                    if (udepth == 0) {
                                        break;
                                    }
                                }
                            }
                            unquotes[unquote_count] = &body[k + 2];
                            unquote_counts[unquote_count] =
                                m - (k + 2);
                            k = m + 1;
                        }
                        snprintf(name_buffer, sizeof name_buffer,
                                 "__freya_unquote_%zu",
                                 unquote_count);
                        unquote_count++;
                        tv_ident(&inner,
                                 freya_arena_strdup(arena,
                                                    name_buffer),
                                 token->span);
                    } else {
                        tv_push(&inner, body[k]);
                        k++;
                    }
                }
                freya_diag_init(&scratch);
                expr = freya_parse_expr_tokens(arena, inner.tokens,
                                               inner.count,
                                               &scratch);
                if (expr != NULL && expr_supported(expr)) {
                    memset(&quote, 0, sizeof quote);
                    quote.arena = arena;
                    quote.unquotes = unquotes;
                    quote.unquote_counts = unquote_counts;
                    quote.unquote_count = unquote_count;
                    emit_expr_ast(&quote, out, expr);
                    if (quote.failed) {
                        snprintf(message, message_capacity, "%s",
                                 quote.message);
                        *error_span = token->span;
                        free(inner.tokens);
                        return 0;
                    }
                } else if (unquote_count > 0) {
                    snprintf(message, message_capacity,
                             "quote expression form is not "
                             "structured; use quote_block for "
                             "statements or build the node with "
                             "ast_* constructors");
                    *error_span = token->span;
                    free(inner.tokens);
                    return 0;
                } else {
                    emit_tokens_ast(arena, out, &body[inner_start],
                                    inner_end - inner_start,
                                    "tokens", token->span);
                }
                free(inner.tokens);
            } else {
                emit_tokens_ast(
                    arena, out, &body[inner_start],
                    inner_end - inner_start,
                    ident_is(token, "quote_type") ? "type"
                                                  : "pattern",
                    token->span);
            }
            i = j + 1;
            continue;
        }
        if ((ident_is(token, "quote_block") ||
             ident_is(token, "quote_item")) &&
            i + 1 < body_count &&
            body[i + 1].kind == FREYA_TOK_COLON &&
            !(i > 0 && body[i - 1].kind == FREYA_TOK_DOT)) {
            int depth = 1;
            size_t j = i + 2;
            size_t inner_start = i + 2;
            if (j < body_count &&
                body[j].kind == FREYA_TOK_NEWLINE) {
                j++;
                inner_start = j;
            }
            for (; j < body_count; j++) {
                if (token_opens_block(body, body_count, j)) {
                    depth++;
                } else if (body[j].kind == FREYA_TOK_END) {
                    depth--;
                    if (depth == 0) {
                        break;
                    }
                }
            }
            if (j >= body_count) {
                snprintf(message, message_capacity,
                         "unterminated quote form");
                *error_span = token->span;
                return 0;
            }
            emit_tokens_ast(arena, out, &body[inner_start],
                            j - inner_start,
                            ident_is(token, "quote_block") ? "block"
                                                           : "items",
                            token->span);
            i = j + 1;
            continue;
        }
        tv_push(out, *token);
        i++;
    }
    return 1;
}

/* ---- argument tokens to Ast values ---- */

static FreyaValue ast_value(const FreyaIrStructDecl *decl,
                            const char *kind, const char *text,
                            size_t text_length,
                            FreyaValue children, int64_t line,
                            int64_t col, int64_t origin) {
    FreyaValue value = freya_value_struct(decl);
    value.struct_fields[0] = freya_value_string(kind, strlen(kind));
    value.struct_fields[1] = freya_value_string(text, text_length);
    value.struct_fields[2] = children;
    value.struct_fields[3] = freya_value_int(line);
    value.struct_fields[4] = freya_value_int(col);
    value.struct_fields[5] = freya_value_int(origin);
    return value;
}

static FreyaValue token_ast_value(FreyaArena *arena,
                                  const FreyaIrStructDecl *decl,
                                  const FreyaToken *token) {
    const char *spelling = token_spelling(arena, token);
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
    char buffer[128];
    size_t i;
    switch (expr->kind) {
    case FREYA_EXPR_INT: {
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
                     (long long)expr->int_value, suffix);
        }
        return ast_value(decl, "int", buffer, strlen(buffer),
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
    case FREYA_EXPR_BOOL:
        return ast_value(decl, "bool",
                         expr->bool_value ? "true" : "false",
                         expr->bool_value ? 4 : 5,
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
            text = op_spelling(expr->op);
            break;
        case FREYA_EXPR_BINARY:
            kind = "binary";
            text = op_spelling(expr->op);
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
        case FREYA_EXPR_TERNARY: kind = "ternary"; break;
        case FREYA_EXPR_TRY: kind = "try"; break;
        case FREYA_EXPR_AWAIT: kind = "await"; break;
        case FREYA_EXPR_UNSAFE: kind = "unsafe"; break;
        case FREYA_EXPR_STRUCT_LITERAL:
            kind = "struct";
            if (expr->module_alias != NULL) {
                snprintf(buffer, sizeof buffer, "%s.%s",
                         expr->module_alias, expr->text);
                text = buffer;
            } else {
                text = expr->text;
            }
            break;
        default:
            kind = "tokens";
            break;
        }
        if (expr->kind == FREYA_EXPR_STRUCT_LITERAL) {
            total = expr->fields.count;
            children = freya_value_array(total);
            for (i = 0; i < total; i++) {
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

static FreyaValue arg_ast_value(FreyaArena *arena,
                                const FreyaIrStructDecl *decl,
                                const FreyaToken *tokens, size_t count,
                                FreyaSpan span) {
    FreyaDiagList scratch;
    FreyaExpr *expr;
    freya_diag_init(&scratch);
    expr = freya_parse_expr_tokens(arena, tokens, count, &scratch);
    if (expr != NULL && expr_supported(expr)) {
        return expr_ast_value(arena, decl, expr);
    }
    return tokens_ast_value(arena, decl, tokens, count, span);
}

/* ---- Ast values back to tokens ---- */

typedef struct {
    FreyaArena *arena;
    FreyaSpan invocation;
    int origin;
    size_t nodes;
    int failed;
    char message[256];
} AstEmit;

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

static void emit_ast_value(AstEmit *emit, TokenVec *out,
                           const FreyaValue *value, int depth);

static void emit_children(AstEmit *emit, TokenVec *out,
                          const FreyaValue *children, int depth,
                          int separated) {
    size_t i;
    for (i = 0; i < children->array->length; i++) {
        if (separated && i > 0) {
            tv_kind(out, FREYA_TOK_COMMA, emit->invocation);
        }
        emit_ast_value(emit, out, &children->array->items[i],
                       depth + 1);
    }
}

static void emit_ast_value(AstEmit *emit, TokenVec *out,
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
                      "macro returned an Ast that is too large "
                      "or too deep");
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
        value->struct_fields[3].kind != FREYA_TYPE_INT ||
        value->struct_fields[4].kind != FREYA_TYPE_INT ||
        value->struct_fields[5].kind != FREYA_TYPE_INT) {
        ast_emit_fail(emit, "malformed Ast node returned by macro");
        return;
    }
    if (value->struct_fields[3].int_value > 0) {
        span.line = (unsigned)value->struct_fields[3].int_value;
        span.column = (unsigned)value->struct_fields[4].int_value;
    }
    span.macro_origin =
        value->struct_fields[5].int_value != 0 ? emit->origin : 0;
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
        tv_ident(out, name, span);
    } else if (string_is(kind, kind_length, "int")) {
        char buffer[64];
        char *end = NULL;
        FreyaToken token;
        if (text_length >= sizeof buffer) {
            ast_emit_fail(emit, "integer literal in Ast is too long");
            return;
        }
        memcpy(buffer, text, text_length);
        buffer[text_length] = '\0';
        token = make_token(FREYA_TOK_INT, NULL, span);
        token.literal_kind = FREYA_TYPE_INT;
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
            token.int_value = (int64_t)token.uint_value;
        } else {
            token.int_value = strtoll(buffer, &end, 10);
            token.uint_value = (uint64_t)token.int_value;
        }
        if (end == buffer || *end != '\0') {
            ast_emit_fail(emit, "invalid integer literal '%s' in Ast",
                          buffer);
            return;
        }
        tv_push(out, token);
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
        token = make_token(FREYA_TOK_FLOAT, NULL, span);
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
        tv_push(out, token);
    } else if (string_is(kind, kind_length, "string")) {
        char *copy = (char *)freya_arena_alloc(emit->arena,
                                               text_length + 1);
        FreyaToken token;
        memcpy(copy, text, text_length);
        copy[text_length] = '\0';
        token = make_token(FREYA_TOK_STRING, copy, span);
        token.text_length = text_length;
        tv_push(out, token);
    } else if (string_is(kind, kind_length, "bool")) {
        tv_kind(out,
                string_is(text, text_length, "true")
                    ? FREYA_TOK_TRUE
                    : FREYA_TOK_FALSE,
                span);
    } else if (string_is(kind, kind_length, "char")) {
        FreyaToken token = make_token(FREYA_TOK_CHAR, NULL, span);
        token.int_value =
            text_length > 0 ? (unsigned char)text[0] : 0;
        tv_push(out, token);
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
            tv_push(out, token);
        }
    } else if (string_is(kind, kind_length, "binary")) {
        NEED(2);
        tv_kind(out, FREYA_TOK_LPAREN, span);
        emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
        if (string_is(text, text_length, "div")) {
            tv_ident(out, "div", span);
        } else if (string_is(text, text_length, "not in")) {
            tv_kind(out, FREYA_TOK_NOT, span);
            tv_kind(out, FREYA_TOK_IN, span);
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
                tv_push(out, token);
            }
        }
        emit_ast_value(emit, out, &children->array->items[1],
                       depth + 1);
        tv_kind(out, FREYA_TOK_RPAREN, span);
    } else if (string_is(kind, kind_length, "unary")) {
        NEED(1);
        tv_kind(out, FREYA_TOK_LPAREN, span);
        if (string_is(text, text_length, "not")) {
            tv_kind(out, FREYA_TOK_NOT, span);
        } else if (string_is(text, text_length, "-")) {
            tv_kind(out, FREYA_TOK_MINUS, span);
        } else if (string_is(text, text_length, "~")) {
            tv_kind(out, FREYA_TOK_TILDE, span);
        } else if (string_is(text, text_length, "+")) {
            tv_kind(out, FREYA_TOK_PLUS, span);
        } else {
            ast_emit_fail(emit, "invalid unary operator '%.*s'",
                          (int)text_length, text);
            return;
        }
        emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
        tv_kind(out, FREYA_TOK_RPAREN, span);
    } else if (string_is(kind, kind_length, "call")) {
        size_t i;
        if (child_count < 1) {
            ast_emit_fail(emit, "Ast call needs a callee child");
            return;
        }
        emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
        tv_kind(out, FREYA_TOK_LPAREN, span);
        for (i = 1; i < child_count; i++) {
            if (i > 1) {
                tv_kind(out, FREYA_TOK_COMMA, span);
            }
            emit_ast_value(emit, out, &children->array->items[i],
                           depth + 1);
        }
        tv_kind(out, FREYA_TOK_RPAREN, span);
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
        emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
        tv_kind(out, FREYA_TOK_DOT, span);
        tv_ident(out, name, span);
        tv_kind(out, FREYA_TOK_LPAREN, span);
        for (i = 1; i < child_count; i++) {
            if (i > 1) {
                tv_kind(out, FREYA_TOK_COMMA, span);
            }
            emit_ast_value(emit, out, &children->array->items[i],
                           depth + 1);
        }
        tv_kind(out, FREYA_TOK_RPAREN, span);
    } else if (string_is(kind, kind_length, "field")) {
        char *name = (char *)freya_arena_alloc(emit->arena,
                                               text_length + 1);
        NEED(1);
        memcpy(name, text, text_length);
        name[text_length] = '\0';
        emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
        tv_kind(out, FREYA_TOK_DOT, span);
        tv_ident(out, name, span);
    } else if (string_is(kind, kind_length, "index")) {
        NEED(2);
        emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
        tv_kind(out, FREYA_TOK_LBRACKET, span);
        emit_ast_value(emit, out, &children->array->items[1],
                       depth + 1);
        tv_kind(out, FREYA_TOK_RBRACKET, span);
    } else if (string_is(kind, kind_length, "array")) {
        tv_kind(out, FREYA_TOK_LBRACKET, span);
        emit_children(emit, out, children, depth, 1);
        tv_kind(out, FREYA_TOK_RBRACKET, span);
    } else if (string_is(kind, kind_length, "tuple")) {
        tv_kind(out, FREYA_TOK_LPAREN, span);
        emit_children(emit, out, children, depth, 1);
        if (child_count == 1) {
            tv_kind(out, FREYA_TOK_COMMA, span);
        }
        tv_kind(out, FREYA_TOK_RPAREN, span);
    } else if (string_is(kind, kind_length, "group")) {
        NEED(1);
        tv_kind(out, FREYA_TOK_LPAREN, span);
        emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
        tv_kind(out, FREYA_TOK_RPAREN, span);
    } else if (string_is(kind, kind_length, "range")) {
        NEED(2);
        emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
        tv_kind(out,
                string_is(text, text_length, "..=")
                    ? FREYA_TOK_DOTDOTEQ
                    : FREYA_TOK_DOTDOT,
                span);
        emit_ast_value(emit, out, &children->array->items[1],
                       depth + 1);
    } else if (string_is(kind, kind_length, "ternary")) {
        NEED(3);
        tv_kind(out, FREYA_TOK_LPAREN, span);
        emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
        tv_kind(out, FREYA_TOK_QUESTION, span);
        emit_ast_value(emit, out, &children->array->items[1],
                       depth + 1);
        tv_kind(out, FREYA_TOK_COLON, span);
        emit_ast_value(emit, out, &children->array->items[2],
                       depth + 1);
        tv_kind(out, FREYA_TOK_RPAREN, span);
    } else if (string_is(kind, kind_length, "try")) {
        NEED(1);
        emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
        tv_kind(out, FREYA_TOK_QUESTION, span);
    } else if (string_is(kind, kind_length, "await")) {
        NEED(1);
        tv_kind(out, FREYA_TOK_AWAIT, span);
        emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
    } else if (string_is(kind, kind_length, "unsafe")) {
        NEED(1);
        tv_kind(out, FREYA_TOK_UNSAFE, span);
        emit_ast_value(emit, out, &children->array->items[0],
                       depth + 1);
    } else if (string_is(kind, kind_length, "struct")) {
        char *name = (char *)freya_arena_alloc(emit->arena,
                                               text_length + 1);
        char *dot;
        memcpy(name, text, text_length);
        name[text_length] = '\0';
        dot = strchr(name, '.');
        if (dot != NULL) {
            *dot = '\0';
            tv_ident(out, name, span);
            tv_kind(out, FREYA_TOK_DOT, span);
            tv_ident(out, dot + 1, span);
        } else {
            tv_ident(out, name, span);
        }
        tv_kind(out, FREYA_TOK_LBRACE, span);
        emit_children(emit, out, children, depth, 1);
        tv_kind(out, FREYA_TOK_RBRACE, span);
    } else if (string_is(kind, kind_length, "field_init")) {
        char *name = (char *)freya_arena_alloc(emit->arena,
                                               text_length + 1);
        NEED(1);
        memcpy(name, text, text_length);
        name[text_length] = '\0';
        tv_ident(out, name, span);
        tv_kind(out, FREYA_TOK_COLON, span);
        emit_ast_value(emit, out, &children->array->items[0],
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

/* ---- evaluator entry ---- */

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
                             const char *name, size_t host_index,
                             FreyaTypeKind return_kind) {
    FreyaFunction function;
    FreyaParam param;
    memset(&function, 0, sizeof function);
    function.name = name;
    function.span = freya_span_make(0, 0, 1, 1);
    function.is_pub = 1;
    function.is_host = 1;
    function.host_name = name;
    function.host_index = host_index;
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
        freya_diag_add(arena, diags, span,
                       "macro '%s' expansion is nested too deep "
                       "(limit 64)",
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
                        kind == FREYA_TOK_LBRACKET ||
                        kind == FREYA_TOK_LBRACE) {
                        depth++;
                    } else if (kind == FREYA_TOK_RPAREN ||
                               kind == FREYA_TOK_RBRACKET ||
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
                                       "macro '%s' takes at most "
                                       "128 arguments",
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
        freya_diag_add(arena, diags, span,
                       "macro '%s' expects %s%zu argument(s), "
                       "found %zu",
                       decl->name, variadic ? "at least " : "",
                       variadic ? param_count - 1 : param_count,
                       arg_count);
        return 0;
    }

    if (!transform_body(arena, (const FreyaToken *)decl->body,
                        decl->body_count, &transformed, message,
                        sizeof message, &error_span)) {
        freya_diag_add(arena, diags, span, "in macro '%s': %s",
                       decl->name, message);
        goto done;
    }

    /* Assemble prelude, comptime helpers, and the macro
       function into one program. */
    freya_diag_init(&scratch);
    lexed = freya_lex(arena, AST_PRELUDE, strlen(AST_PRELUDE),
                      &scratch);
    for (i = 0; i < lexed.tokens.count; i++) {
        FreyaToken token =
            *(FreyaToken *)freya_vec_get(&lexed.tokens, i);
        if (token.kind != FREYA_TOK_EOF) {
            tv_push(&assembled, token);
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
                if (!transform_body(arena, tokens,
                                    helper->token_count, &helper_out,
                                    message, sizeof message,
                                    &error_span)) {
                    freya_diag_add(arena, diags, span,
                                   "in macro '%s': %s", decl->name,
                                   message);
                    free(helper_out.tokens);
                    goto done;
                }
                for (j = 0; j < helper_out.count; j++) {
                    tv_push(&assembled, helper_out.tokens[j]);
                }
                free(helper_out.tokens);
                tv_kind(&assembled, FREYA_TOK_NEWLINE, span);
            }
        }
    }
    tv_kind(&assembled, FREYA_TOK_FUNCTION, span);
    tv_ident(&assembled, "__freya_macro", span);
    tv_kind(&assembled, FREYA_TOK_LPAREN, span);
    for (i = 0; i < param_count; i++) {
        const FreyaMacroParam *param = (const FreyaMacroParam *)
            freya_vec_get(&decl->params, i);
        if (i > 0) {
            tv_kind(&assembled, FREYA_TOK_COMMA, span);
        }
        tv_ident(&assembled, param->name, span);
        tv_kind(&assembled, FREYA_TOK_COLON, span);
        tv_ident(&assembled, "Ast", span);
        if (param->is_variadic) {
            tv_kind(&assembled, FREYA_TOK_LBRACKET, span);
            tv_kind(&assembled, FREYA_TOK_RBRACKET, span);
        }
    }
    tv_kind(&assembled, FREYA_TOK_RPAREN, span);
    tv_kind(&assembled, FREYA_TOK_ARROW, span);
    tv_ident(&assembled, "Ast", span);
    tv_kind(&assembled, FREYA_TOK_COLON, span);
    tv_kind(&assembled, FREYA_TOK_NEWLINE, span);
    for (i = 0; i < transformed.count; i++) {
        tv_push(&assembled, transformed.tokens[i]);
    }
    tv_kind(&assembled, FREYA_TOK_NEWLINE, span);
    tv_kind(&assembled, FREYA_TOK_END, span);
    tv_kind(&assembled, FREYA_TOK_NEWLINE, span);
    tv_kind(&assembled, FREYA_TOK_EOF, span);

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
        freya_diag_add(arena, diags, span,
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
            freya_diag_add(arena, diags, span,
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
            freya_diag_add(arena, diags, span, "in macro '%s': %s",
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
            freya_diag_add(arena, diags, span,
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
        freya_diag_add(arena, diags, span, "in macro '%s': %s",
                       decl->name, diag->message);
        goto done;
    }
    /* Host-built Ast values must carry the compiled program's
       IR declaration, the same identity struct literals in the
       macro body produce. */
    for (i = 0; i < compiled->struct_count; i++) {
        if (strcmp(compiled->structs[i]->name, "Ast") == 0) {
            ast_decl = compiled->structs[i];
        }
    }
    if (ast_decl == NULL) {
        freya_diag_add(arena, diags, span,
                       "in macro '%s': Ast prelude is missing",
                       decl->name);
        goto done;
    }
    {
        size_t function_index = compiled->function_count;
        GensymContext gensym;
        FreyaHostFunction hosts[2];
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
            freya_diag_add(arena, diags, span,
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
                    array.array->items[j] = arg_ast_value(
                        arena, ast_decl, args[i + j],
                        arg_counts[i + j], span);
                }
                call_args[i] = array;
            } else {
                call_args[i] = arg_ast_value(arena, ast_decl,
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
        options.host_functions = hosts;
        options.host_function_count = 2;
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
                freya_diag_add(arena, diags, span,
                               "in macro '%s': %s", decl->name,
                               diag->message);
            } else if (cap_exceeded) {
                freya_diag_add(arena, diags, span,
                               "in macro '%s': compile-time "
                               "memory cap exceeded",
                               decl->name);
            } else {
                freya_diag_add(arena, diags, span,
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
        emit_ast_value(&emit, &emitted, &result, 0);
        if (emit.failed) {
            freya_diag_add(arena, diags, span, "in macro '%s': %s",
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
