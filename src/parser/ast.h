#ifndef FREYA_AST_H
#define FREYA_AST_H

#include "core/core.h"

#include <stddef.h>

/* Types. void is an ordinary type kind, not a special case. */
typedef enum {
    FREYA_TYPE_VOID,
    FREYA_TYPE_INT,
    FREYA_TYPE_FLOAT,
    FREYA_TYPE_BOOL,
    FREYA_TYPE_STRING,
    FREYA_TYPE_ARRAY,
    FREYA_TYPE_STRUCT,
    FREYA_TYPE_ENUM,
    FREYA_TYPE_RANGE,
    FREYA_TYPE_FUNCTION,
    FREYA_TYPE_ITERATOR,
    FREYA_TYPE_CELL,
    FREYA_TYPE_PARAM,
    FREYA_TYPE_ERROR
} FreyaTypeKind;

typedef struct FreyaType {
    FreyaTypeKind kind;
    struct FreyaType *elem; /* array element type */
    const char *struct_name; /* struct name, or type parameter name */
    const char *module_alias; /* qualifier before module resolution */
    FreyaVec type_args; /* FreyaType* for generic struct types */
    FreyaVec params; /* FreyaType* for function types */
    struct FreyaType *return_type; /* function types */
    FreyaSpan span;
} FreyaType;

int freya_type_equal(const FreyaType *a, const FreyaType *b);
/* Writes a human-readable type name into buffer; returns buffer. */
char *freya_type_name(const FreyaType *type, char *buffer, size_t size);
/* Compact name with no spaces, used for monomorphized and method
   function names: Box<int>, int[], Option<string>. */
char *freya_type_mangled_name(const FreyaType *type, char *buffer,
                              size_t size);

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
    FREYA_EXPR_STRUCT_LITERAL,
    FREYA_EXPR_TERNARY,
    FREYA_EXPR_SLICE,
    FREYA_EXPR_RANGE,
    FREYA_EXPR_ENUM_VARIANT,
    FREYA_EXPR_MATCH,
    FREYA_EXPR_METHOD_CALL,
    FREYA_EXPR_LAMBDA,
    FREYA_EXPR_FUNCTION_REF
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
    FREYA_OP_OR,
    FREYA_OP_BIT_AND,
    FREYA_OP_BIT_OR,
    FREYA_OP_BIT_XOR,
    FREYA_OP_BIT_NOT,
    FREYA_OP_SHL,
    FREYA_OP_SHR,
    FREYA_OP_POW,
    FREYA_OP_FLOOR_DIV,
    FREYA_OP_IN,
    FREYA_OP_NOT_IN,
    FREYA_OP_POS
} FreyaOp;

typedef struct FreyaExpr FreyaExpr;

typedef struct {
    const char *name;
    FreyaSpan span;
    FreyaExpr *value;
} FreyaFieldInit;

typedef struct FreyaStmt FreyaStmt;

typedef struct FreyaFunction FreyaFunction;
typedef struct {
    const char *name;
    FreyaType *type;
    int mutable;
} FreyaCapture;

typedef struct {
    const char *variant; /* NULL for wildcard */
    const char *enum_name; /* qualifier as written, or NULL */
    const char *module_alias;
    const char *binding; /* payload binding name, or NULL */
    FreyaSpan span;
    FreyaExpr *value; /* match expression arm */
    FreyaVec body; /* FreyaStmt* for match statement arm */
    size_t variant_index; /* filled by checker, SIZE_MAX wildcard */
} FreyaMatchArm;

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
    FreyaVec arms;   /* FreyaMatchArm for match expressions */
    const char *resolved_name; /* enum/method name after checking */
    size_t variant_index; /* enum variant after checking */
    int inclusive; /* range/slice upper bound */
    int has_start; /* slice */
    int has_end;   /* slice */
    FreyaFunction *lambda; /* lambda expression */
    FreyaVec captures; /* FreyaCapture, filled by checker */
    int core_method; /* builtin method id, -1 when none */
    int is_field_call; /* method-call syntax on a function field */
};

typedef enum {
    FREYA_ITERABLE_NONE,
    FREYA_ITERABLE_ARRAY,
    FREYA_ITERABLE_STRING,
    FREYA_ITERABLE_RANGE,
    FREYA_ITERABLE_USER,
    FREYA_ITERABLE_ADAPTER
} FreyaIterableKind;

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
    FREYA_STMT_RETURN,
    FREYA_STMT_MATCH
} FreyaStmtKind;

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
    FreyaVec arms;        /* FreyaMatchArm for match */
    FreyaVec type_args;   /* iterator method type arguments */
    FreyaOp op;           /* compound assignment operator */
    int is_compound;
    int iterable_kind;    /* FreyaIterableKind, filled by checker */
    int is_captured;      /* var captured by a lambda: cell storage */
    const char *resolved_name; /* iterator next function */
};

typedef struct {
    const char *name;
    FreyaSpan span;
    FreyaType *type;
    int is_var;
    int is_captured;
} FreyaParam;

typedef struct {
    const char *name;
    FreyaSpan span;
} FreyaTypeParam;

struct FreyaFunction {
    const char *name;
    FreyaSpan span;
    int is_pub;
    const char *file; /* defining module path, for diagnostics */
    FreyaVec type_params; /* FreyaTypeParam */
    FreyaVec params; /* FreyaParam */
    FreyaVec captures; /* FreyaCapture for lambdas */
    FreyaType *return_type;
    FreyaVec body; /* FreyaStmt* */
    int is_method; /* lowered impl method: self writes back */
    int is_lambda;
};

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
    int is_builtin; /* synthetic Pair declaration */
} FreyaStructDecl;

typedef struct {
    const char *name;
    FreyaSpan span;
    FreyaType *payload; /* NULL for a unit variant */
} FreyaEnumVariant;

typedef struct {
    const char *name;
    FreyaSpan span;
    int is_pub;
    int is_builtin; /* synthetic Option declaration */
    const char *file;
    FreyaVec type_params; /* FreyaTypeParam */
    FreyaVec variants;    /* FreyaEnumVariant */
} FreyaEnumDecl;

typedef struct {
    FreyaType *receiver;
    FreyaSpan span;
    const char *file;
    FreyaVec type_params; /* FreyaTypeParam */
    FreyaVec methods;     /* FreyaFunction */
} FreyaImplDecl;

typedef struct {
    const char *path;  /* import path as written */
    const char *alias;
    FreyaSpan span;
} FreyaImport;

typedef struct {
    const char *name;
    FreyaSpan span;
    int is_pub;
    const char *file;
    FreyaType *type;
} FreyaAliasDecl;

typedef struct {
    const char *name;
    FreyaSpan span;
    int is_pub;
    const char *file;
    FreyaType *type;
    FreyaExpr *value;
} FreyaConstDecl;

typedef struct {
    FreyaVec imports;   /* FreyaImport */
    FreyaVec functions; /* FreyaFunction */
    FreyaVec structs;   /* FreyaStructDecl */
    FreyaVec enums;     /* FreyaEnumDecl */
    FreyaVec impls;     /* FreyaImplDecl */
    FreyaVec aliases;   /* FreyaAliasDecl */
    FreyaVec constants; /* FreyaConstDecl */
} FreyaProgram;

#endif
