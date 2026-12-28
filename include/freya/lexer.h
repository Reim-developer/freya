#ifndef FREYA_LEXER_H
#define FREYA_LEXER_H

#include "freya/core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    FREYA_TOK_EOF,
    FREYA_TOK_NEWLINE,
    FREYA_TOK_IDENT,
    FREYA_TOK_INTEGER,
    FREYA_TOK_FLOAT,
    FREYA_TOK_STRING,
    FREYA_TOK_CHARACTER,
    /* Keywords */
    FREYA_TOK_FUNCTION,
    FREYA_TOK_STRUCT,
    FREYA_TOK_ENUM,
    FREYA_TOK_MATCH,
    FREYA_TOK_IMPLEMENT,
    FREYA_TOK_PUBLIC,
    FREYA_TOK_PRIVATE,
    FREYA_TOK_IMPORT,
    FREYA_TOK_AS,
    FREYA_TOK_VARIABLE,
    FREYA_TOK_IF,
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
    FREYA_TOK_TYPE,
    FREYA_TOK_TRAIT,
    FREYA_TOK_YIELD,
    FREYA_TOK_GENERATOR,
    FREYA_TOK_ASYNC,
    FREYA_TOK_AWAIT,
    FREYA_TOK_UNSAFE,
    FREYA_TOK_DEFER,
    FREYA_TOK_USING,
    FREYA_TOK_NEW,
    FREYA_TOK_MUTABLE,
    FREYA_TOK_BIND,
    FREYA_TOK_TO,
    FREYA_TOK_THEN,
    FREYA_TOK_ARRAY,
    FREYA_TOK_OF,
    FREYA_TOK_AT_KW,
    FREYA_TOK_EQUAL,
    FREYA_TOK_GREATER,
    FREYA_TOK_LESS,
    FREYA_TOK_THAN,
    FREYA_TOK_IDENTICAL,
    FREYA_TOK_ANNOTATIONS,
    FREYA_TOK_DO,
    FREYA_TOK_NOTHING,
    FREYA_TOK_EMPTY,
    FREYA_TOK_STRING_KW,
    FREYA_TOK_EXPORT,
    FREYA_TOK_CHOOSE,
    FREYA_TOK_WHEN,
    FREYA_TOK_COMMENT_BLOCK,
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
    FREYA_TOK_PERCENT,
    FREYA_TOK_QUESTION,
    FREYA_TOK_AMP,
    FREYA_TOK_PIPE,
    FREYA_TOK_CARET,
    FREYA_TOK_TILDE,
    FREYA_TOK_SHL,
    FREYA_TOK_SHR,
    FREYA_TOK_STARSTAR,
    FREYA_TOK_DOTDOTEQ,
    FREYA_TOK_COLONCOLON,
    FREYA_TOK_FAT_ARROW,
    FREYA_TOK_PLUSPLUS,
    FREYA_TOK_MINUSMINUS,
    FREYA_TOK_PLUS_ASSIGN,
    FREYA_TOK_MINUS_ASSIGN,
    FREYA_TOK_STAR_ASSIGN,
    FREYA_TOK_SLASH_ASSIGN,
    FREYA_TOK_PERCENT_ASSIGN,
    FREYA_TOK_AMP_ASSIGN,
    FREYA_TOK_PIPE_ASSIGN,
    FREYA_TOK_CARET_ASSIGN,
    FREYA_TOK_SHL_ASSIGN,
    FREYA_TOK_SHR_ASSIGN,
    FREYA_TOK_POW_ASSIGN,
    FREYA_TOK_ELLIPSIS,
    FREYA_TOK_AT,
    FREYA_TOK_USE,
    FREYA_TOK_INTERP_START,
    FREYA_TOK_INTERP_MID,
    FREYA_TOK_INTERP_END,
    FREYA_TOK_DOLLAR,
    FREYA_TOK_BANG,
    FREYA_TOK_SEMICOLON
} FreyaTokenKind;

typedef struct {
    FreyaTokenKind kind;
    FreyaSpan span;
    const char *text; /* identifier or decoded string literal */
    size_t text_length;
    int64_t integer_value;
    uint64_t uint_value;
    FreyaTypeKind literal_kind; /* suffix kind for numeric literals */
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

#ifdef __cplusplus
}
#endif

#endif
