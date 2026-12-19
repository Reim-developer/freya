#ifndef FREYA_LEXER_H
#define FREYA_LEXER_H

#include "core/core.h"

typedef enum {
    FREYA_TOK_EOF,
    FREYA_TOK_NEWLINE,
    FREYA_TOK_IDENT,
    FREYA_TOK_INT,
    FREYA_TOK_FLOAT,
    FREYA_TOK_STRING,
    /* Keywords */
    FREYA_TOK_FUNCTION,
    FREYA_TOK_STRUCT,
    FREYA_TOK_PUB,
    FREYA_TOK_IMPORT,
    FREYA_TOK_AS,
    FREYA_TOK_LET,
    FREYA_TOK_VAR,
    FREYA_TOK_IF,
    FREYA_TOK_ELIF,
    FREYA_TOK_ELSE,
    FREYA_TOK_WHILE,
    FREYA_TOK_FOR,
    FREYA_TOK_IN,
    FREYA_TOK_BREAK,
    FREYA_TOK_CONTINUE,
    FREYA_TOK_RETURN,
    FREYA_TOK_END,
    FREYA_TOK_TRUE,
    FREYA_TOK_FALSE,
    FREYA_TOK_AND,
    FREYA_TOK_OR,
    FREYA_TOK_NOT,
    /* Symbols */
    FREYA_TOK_COLON,
    FREYA_TOK_COMMA,
    FREYA_TOK_DOT,
    FREYA_TOK_DOTDOT,
    FREYA_TOK_LPAREN,
    FREYA_TOK_RPAREN,
    FREYA_TOK_LBRACKET,
    FREYA_TOK_RBRACKET,
    FREYA_TOK_LBRACE,
    FREYA_TOK_RBRACE,
    FREYA_TOK_ARROW,
    FREYA_TOK_ASSIGN,
    FREYA_TOK_EQ,
    FREYA_TOK_NE,
    FREYA_TOK_LT,
    FREYA_TOK_LE,
    FREYA_TOK_GT,
    FREYA_TOK_GE,
    FREYA_TOK_PLUS,
    FREYA_TOK_MINUS,
    FREYA_TOK_STAR,
    FREYA_TOK_SLASH,
    FREYA_TOK_PERCENT
} FreyaTokenKind;

typedef struct {
    FreyaTokenKind kind;
    FreyaSpan span;
    const char *text; /* identifier or decoded string literal */
    size_t text_length;
    int64_t int_value;
    double float_value;
} FreyaToken;

typedef struct {
    FreyaVec tokens; /* FreyaToken, always terminated by FREYA_TOK_EOF */
} FreyaLexResult;

/* Lexes the whole source. Diagnostics are appended to diags; the token
   stream is still produced on a best-effort basis. */
FreyaLexResult freya_lex(FreyaArena *arena, const char *source, size_t length,
                         FreyaDiagList *diags);

const char *freya_token_kind_name(FreyaTokenKind kind);

#endif
