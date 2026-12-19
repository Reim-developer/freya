#ifndef FREYA_AST_H
#define FREYA_AST_H

#include "core/core.h"

/* Types. void is an ordinary type kind, not a special case. */
typedef enum {
    FREYA_TYPE_VOID,
    FREYA_TYPE_INT,
    FREYA_TYPE_FLOAT,
    FREYA_TYPE_BOOL,
    FREYA_TYPE_STRING,
    FREYA_TYPE_ARRAY,
    FREYA_TYPE_STRUCT,
    FREYA_TYPE_PARAM,
    FREYA_TYPE_ERROR
} FreyaTypeKind;

typedef struct FreyaType {
    FreyaTypeKind kind;
    struct FreyaType *elem; /* array element type */
    const char *struct_name; /* struct name, or type parameter name */
    const char *module_alias; /* qualifier before module resolution */
    FreyaVec type_args; /* FreyaType* for generic struct types */
    FreyaSpan span;
} FreyaType;

int freya_type_equal(const FreyaType *a, const FreyaType *b);
/* Writes a human-readable type name into buffer; returns buffer. */
char *freya_type_name(const FreyaType *type, char *buffer, size_t size);

typedef enum {
    FREYA_EXPR_INT,
    FREYA_EXPR_FLOAT,
    FREYA_EXPR_BOOL,
    FREYA_EXPR_STRING,
    FREYA_EXPR_NAME,
    FREYA_EXPR_UNARY,
    FREYA_EXPR_BINARY,
    FREYA_EXPR_CALL,
    FREYA_EXPR_INDEX,
    FREYA_EXPR_FIELD,
    FREYA_EXPR_ARRAY_LITERAL,
    FREYA_EXPR_STRUCT_LITERAL
} FreyaExprKind;

typedef enum {
    FREYA_OP_NEG,
    FREYA_OP_NOT,
    FREYA_OP_ADD,
    FREYA_OP_SUB,
    FREYA_OP_MUL,
    FREYA_OP_DIV,
    FREYA_OP_MOD,
    FREYA_OP_EQ,
    FREYA_OP_NE,
    FREYA_OP_LT,
    FREYA_OP_LE,
    FREYA_OP_GT,
    FREYA_OP_GE,
    FREYA_OP_AND,
    FREYA_OP_OR
} FreyaOp;

typedef struct FreyaExpr FreyaExpr;

typedef struct {
    const char *name;
    FreyaSpan span;
    FreyaExpr *value;
} FreyaFieldInit;

struct FreyaExpr {
    FreyaExprKind kind;
    FreyaSpan span;
    FreyaType *type; /* filled by the checker */
    int64_t int_value;
    double float_value;
    int bool_value;
    const char *text; /* string literal, name, field name, struct name */
    const char *module_alias; /* qualifier on calls and struct literals */
    FreyaVec type_args; /* FreyaType* for generic calls and literals */
    size_t text_length; /* string literal byte length, may contain NUL */
    FreyaOp op;
    FreyaExpr *left;
    FreyaExpr *right;
    FreyaVec args;   /* FreyaExpr* for calls and array literals */
    FreyaVec fields; /* FreyaFieldInit for struct literals */
};

typedef enum {
    FREYA_STMT_LET,
    FREYA_STMT_VAR,
    FREYA_STMT_ASSIGN,
    FREYA_STMT_EXPR,
    FREYA_STMT_IF,
    FREYA_STMT_WHILE,
    FREYA_STMT_FOR,
    FREYA_STMT_BREAK,
    FREYA_STMT_CONTINUE,
    FREYA_STMT_RETURN
} FreyaStmtKind;

typedef struct FreyaStmt FreyaStmt;

typedef struct {
    FreyaExpr *condition; /* NULL for the else branch */
    FreyaVec body;        /* FreyaStmt* */
} FreyaBranch;

struct FreyaStmt {
    FreyaStmtKind kind;
    FreyaSpan span;
    const char *name;     /* let/var/for variable name */
    FreyaType *declared;  /* let/var/for annotation */
    FreyaExpr *expr;      /* initializer, condition, value, return value */
    FreyaExpr *target;    /* assignment target */
    FreyaExpr *range_end; /* for loop upper bound */
    FreyaVec branches;    /* FreyaBranch for if */
    FreyaVec body;        /* FreyaStmt* for while/for */
};

typedef struct {
    const char *name;
    FreyaSpan span;
    FreyaType *type;
} FreyaParam;

typedef struct {
    const char *name;
    FreyaSpan span;
} FreyaTypeParam;

typedef struct {
    const char *name;
    FreyaSpan span;
    int is_pub;
    const char *file; /* defining module path, for diagnostics */
    FreyaVec type_params; /* FreyaTypeParam */
    FreyaVec params; /* FreyaParam */
    FreyaType *return_type;
    FreyaVec body; /* FreyaStmt* */
} FreyaFunction;

typedef struct {
    const char *name;
    FreyaSpan span;
    FreyaType *type;
} FreyaStructField;

typedef struct {
    const char *name;
    FreyaSpan span;
    int is_pub;
    const char *file; /* defining module path, for diagnostics */
    FreyaVec type_params; /* FreyaTypeParam */
    FreyaVec fields; /* FreyaStructField */
} FreyaStructDecl;

typedef struct {
    const char *path;  /* import path as written */
    const char *alias;
    FreyaSpan span;
} FreyaImport;

typedef struct {
    FreyaVec imports;   /* FreyaImport */
    FreyaVec functions; /* FreyaFunction */
    FreyaVec structs;   /* FreyaStructDecl */
} FreyaProgram;

#endif
