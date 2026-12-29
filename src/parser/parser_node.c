#include "parser/internal.h"

#include <string.h>

/* AST node constructors and small tables shared by the
   parser's translation units, so every surface builds nodes
   through these helpers and cannot drift in how a name, call,
   lambda, or type node is initialized. */

const char *freya_parser_join_qualified(Parser *parser,
                                        const char *left,
                                        const char *right) {
    /* Malformed chains can carry a null segment; joining
       keeps the written segment instead of crashing the
       recovery path. */
    if (left == NULL || left[0] == '\0') return right;
    if (right == NULL || right[0] == '\0') return left;
    size_t have = strlen(left);
    size_t add = strlen(right);
    char *joined = (char *)freya_arena_alloc(parser->arena,
                                             have + add + 3);
    memcpy(joined, left, have);
    memcpy(joined + have, "::", 2);
    memcpy(joined + have + 2, right, add + 1);
    return joined;
}

void freya_parser_qualified_init(FreyaQualifiedName *name) {
    freya_vec_init(&name->segments, sizeof(const char *));
}

void freya_parser_qualified_push(Parser *parser,
                                 FreyaQualifiedName *name,
                                 const char *segment) {
    FREYA_VEC_PUSH(parser->arena, &name->segments, const char *,
                   segment);
}

size_t freya_parser_qualified_count(const FreyaQualifiedName *name) {
    return name->segments.count;
}

const char *freya_parser_qualified_segment(
    const FreyaQualifiedName *name, size_t index) {
    return *(const char *const *)freya_vec_get(&name->segments,
                                               index);
}

const char *freya_parser_qualified_join(Parser *parser,
                                        const FreyaQualifiedName *name,
                                        size_t count) {
    size_t length = 0;
    size_t kept = 0;
    size_t i;
    char *joined;
    char *at;
    if (count > name->segments.count) {
        count = name->segments.count;
    }
    if (count == 0) {
        return NULL;
    }
    /* One pass to size the result, one to fill it: every
       segment is copied exactly once, however long the chain. */
    for (i = 0; i < count; i++) {
        const char *segment =
            freya_parser_qualified_segment(name, i);
        if (segment == NULL || segment[0] == '\0') {
            continue;
        }
        length += strlen(segment) + (kept > 0 ? 2 : 0);
        kept++;
    }
    if (kept == 0) {
        return "";
    }
    if (kept == 1) {
        for (i = 0; i < count; i++) {
            const char *segment =
                freya_parser_qualified_segment(name, i);
            if (segment != NULL && segment[0] != '\0') {
                return segment;
            }
        }
    }
    joined = (char *)freya_arena_alloc(parser->arena, length + 1);
    at = joined;
    kept = 0;
    for (i = 0; i < count; i++) {
        const char *segment =
            freya_parser_qualified_segment(name, i);
        size_t segment_length;
        if (segment == NULL || segment[0] == '\0') {
            continue;
        }
        if (kept > 0) {
            memcpy(at, "::", 2);
            at += 2;
        }
        segment_length = strlen(segment);
        memcpy(at, segment, segment_length);
        at += segment_length;
        kept++;
    }
    *at = '\0';
    return joined;
}

FreyaExpr *freya_parser_new_expr(Parser *parser, FreyaExprKind kind,
                                 FreyaSpan span) {
    FreyaExpr *expr =
        (FreyaExpr *)freya_arena_alloc(parser->arena, sizeof *expr);
    expr->kind = kind;
    expr->span = span;
    freya_vec_init(&expr->args, sizeof(FreyaExpr *));
    freya_vec_init(&expr->fields, sizeof(FreyaFieldInit));
    freya_vec_init(&expr->type_args, sizeof(FreyaType *));
    freya_vec_init(&expr->arms, sizeof(FreyaMatchArm));
    freya_vec_init(&expr->captures, sizeof(FreyaCapture));
    freya_vec_init(&expr->arg_names, sizeof(const char *));
    freya_vec_init(&expr->interp_parts, sizeof(FreyaInterpPart));
    freya_vec_init(&expr->dynamic_vtable, sizeof(FreyaDynamicVtableEntry));
    expr->core_method = -1;
    expr->variant_index = (size_t)-1;
    return expr;
}

FreyaStmt *freya_parser_new_stmt(Parser *parser, FreyaStmtKind kind,
                                 FreyaSpan span) {
    FreyaStmt *stmt =
        (FreyaStmt *)freya_arena_alloc(parser->arena, sizeof *stmt);
    stmt->kind = kind;
    stmt->span = span;
    freya_vec_init(&stmt->branches, sizeof(FreyaBranch));
    freya_vec_init(&stmt->body, sizeof(FreyaStmt *));
    freya_vec_init(&stmt->arms, sizeof(FreyaMatchArm));
    freya_vec_init(&stmt->select_arms, sizeof(FreyaSelectArm));
    freya_vec_init(&stmt->type_args, sizeof(FreyaType *));
    freya_vec_init(&stmt->bindings, sizeof(FreyaBinding));
    return stmt;
}

FreyaType *freya_parser_new_type(Parser *parser, FreyaTypeKind kind,
                                 FreyaSpan span) {
    FreyaType *type =
        (FreyaType *)freya_arena_alloc(parser->arena, sizeof *type);
    type->kind = kind;
    type->span = span;
    freya_vec_init(&type->type_args, sizeof(FreyaType *));
    freya_vec_init(&type->params, sizeof(FreyaType *));
    return type;
}

FreyaExpr *freya_parser_make_name_expr(Parser *parser,
                                       const char *name,
                                       FreyaSpan span) {
    FreyaExpr *expr =
        freya_parser_new_expr(parser, FREYA_EXPR_NAME, span);
    expr->text = name;
    return expr;
}

/* literal_kind is explicit: a written literal carries
   FREYA_TYPE_INTEGER, while a synthesized increment
   operand keeps the unset FREYA_TYPE_VOID the checker
   defaults to integer. */
FreyaExpr *freya_parser_make_integer_expr(Parser *parser, int64_t value,
                                      FreyaSpan span,
                                      FreyaTypeKind literal_kind) {
    FreyaExpr *expr =
        freya_parser_new_expr(parser, FREYA_EXPR_INTEGER, span);
    expr->integer_value = value;
    expr->literal_kind = literal_kind;
    return expr;
}

FreyaExpr *freya_parser_make_binary_expr(Parser *parser, FreyaOp op,
                                         FreyaExpr *left,
                                         FreyaExpr *right,
                                         FreyaSpan span) {
    FreyaExpr *expr =
        freya_parser_new_expr(parser, FREYA_EXPR_BINARY, span);
    expr->op = op;
    expr->left = left;
    expr->right = right;
    return expr;
}

void freya_parser_push_arg(Parser *parser, FreyaExpr *expr,
                           FreyaExpr *arg) {
    FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *, arg);
    FREYA_VEC_PUSH(parser->arena, &expr->arg_names, const char *,
                   NULL);
}

FreyaType *freya_parser_make_array_type(Parser *parser,
                                        FreyaType *elem,
                                        FreyaSpan span) {
    FreyaType *type =
        freya_parser_new_type(parser, FREYA_TYPE_ARRAY, span);
    type->elem = elem;
    return type;
}

FreyaType *freya_parser_make_iterator_type(Parser *parser,
                                           FreyaType *elem,
                                           FreyaSpan span) {
    FreyaType *type =
        freya_parser_new_type(parser, FREYA_TYPE_ITERATOR, span);
    type->elem = elem;
    return type;
}

FreyaType *freya_parser_make_named_type(Parser *parser,
                                        const char *name,
                                        FreyaSpan span) {
    FreyaType *type =
        freya_parser_new_type(parser, FREYA_TYPE_STRUCT, span);
    type->struct_name = name;
    return type;
}

FreyaType *freya_parser_make_generic_type(Parser *parser,
                                          FreyaTypeKind kind,
                                          const char *name,
                                          FreyaType *a, FreyaType *b,
                                          FreyaSpan span) {
    FreyaType *type = freya_parser_new_type(parser, kind, span);
    type->struct_name = name;
    if (a != NULL) {
        FREYA_VEC_PUSH(parser->arena, &type->type_args, FreyaType *,
                       a);
    }
    if (b != NULL) {
        FREYA_VEC_PUSH(parser->arena, &type->type_args, FreyaType *,
                       b);
    }
    return type;
}

FreyaType *freya_parser_make_fn_type(Parser *parser, FreyaType *param,
                                     FreyaType *result,
                                     FreyaSpan span) {
    FreyaType *type =
        freya_parser_new_type(parser, FREYA_TYPE_FUNCTION, span);
    if (param != NULL) {
        FREYA_VEC_PUSH(parser->arena, &type->params, FreyaType *,
                       param);
    }
    type->return_type = result;
    return type;
}

/* Zeroes a function and initializes its vectors. has_body
   defaults to 1; bodyless declarations clear it. The type
   parameter vector is initialized here and re-initialized
   (still empty) by the where clause parser. */
void freya_parser_init_function(FreyaFunction *function,
                                const char *name, FreyaSpan span) {
    memset(function, 0, sizeof *function);
    function->name = name;
    function->span = span;
    function->has_body = 1;
    freya_vec_init(&function->type_params, sizeof(FreyaTypeParam));
    freya_vec_init(&function->params, sizeof(FreyaParam));
    freya_vec_init(&function->captures, sizeof(FreyaCapture));
    freya_vec_init(&function->declared_captures,
                   sizeof(FreyaCaptureDecl));
    freya_vec_init(&function->body, sizeof(FreyaStmt *));
    freya_vec_init(&function->annotations, sizeof(FreyaAnnotation));
}

FreyaFunction *freya_parser_new_function(Parser *parser,
                                         const char *name,
                                         FreyaSpan span) {
    FreyaFunction *function = (FreyaFunction *)freya_arena_alloc(
        parser->arena, sizeof *function);
    freya_parser_init_function(function, name, span);
    return function;
}

FreyaExpr *freya_parser_make_lambda_expr(Parser *parser,
                                         FreyaFunction *function,
                                         FreyaSpan span) {
    FreyaExpr *expr =
        freya_parser_new_expr(parser, FREYA_EXPR_LAMBDA, span);
    expr->lambda = function;
    return expr;
}

int freya_parser_text_in(const char *text,
                         const char *const *names, size_t count) {
    size_t i;
    if (text == NULL) {
        return 0;
    }
    for (i = 0; i < count; i++) {
        if (strcmp(text, names[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

typedef struct {
    FreyaTokenKind token;
    FreyaOp op;
} TokenOp;

static int token_op(const TokenOp *table, size_t count,
                    FreyaTokenKind kind, FreyaOp *op_out) {
    size_t i;
    for (i = 0; i < count; i++) {
        if (table[i].token == kind) {
            *op_out = table[i].op;
            return 1;
        }
    }
    return 0;
}

/* Compound assignment tokens and the operation they apply. */
int freya_parser_compound_op(FreyaTokenKind kind, FreyaOp *op_out) {
    static const TokenOp OPS[] = {
        {FREYA_TOK_PLUS_ASSIGN, FREYA_OP_ADD},
        {FREYA_TOK_MINUS_ASSIGN, FREYA_OP_SUB},
        {FREYA_TOK_STAR_ASSIGN, FREYA_OP_MUL},
        {FREYA_TOK_SLASH_ASSIGN, FREYA_OP_DIV},
        {FREYA_TOK_PERCENT_ASSIGN, FREYA_OP_MOD},
        {FREYA_TOK_AMP_ASSIGN, FREYA_OP_BIT_AND},
        {FREYA_TOK_PIPE_ASSIGN, FREYA_OP_BIT_OR},
        {FREYA_TOK_CARET_ASSIGN, FREYA_OP_BIT_XOR},
        {FREYA_TOK_SHL_ASSIGN, FREYA_OP_SHL},
        {FREYA_TOK_SHR_ASSIGN, FREYA_OP_SHR},
        {FREYA_TOK_POW_ASSIGN, FREYA_OP_POW},
    };
    return token_op(OPS, sizeof OPS / sizeof OPS[0], kind, op_out);
}

typedef struct {
    const char *name;
    FreyaTypeKind kind;
} NamedType;

/* Builtin type names, shared by type parsing (name to kind)
   and macro template type serialization (kind to name), so
   the two directions cannot drift. */
static const NamedType BUILTIN_TYPES[] = {
    {"void", FREYA_TYPE_VOID},     {"integer", FREYA_TYPE_INTEGER},
    {"float", FREYA_TYPE_FLOAT},   {"boolean", FREYA_TYPE_BOOLEAN},
    {"string", FREYA_TYPE_STRING}, {"range", FREYA_TYPE_RANGE},
    {"i32", FREYA_TYPE_I32},       {"u32", FREYA_TYPE_U32},
    {"u64", FREYA_TYPE_U64},       {"f32", FREYA_TYPE_F32},
    {"character", FREYA_TYPE_CHARACTER},     {"pointer", FREYA_TYPE_PTR},
};

/* Generic wrappers carrying one element type: Iterator OF T
   and its async and callback kin. */
static const NamedType ELEM_TYPES[] = {
    {"Iterator", FREYA_TYPE_ITERATOR},
    {"Callback", FREYA_TYPE_CALLBACK},
    {"Future", FREYA_TYPE_FUTURE},
    {"Task", FREYA_TYPE_TASK},
    {"Channel", FREYA_TYPE_CHANNEL},
    {"JoinHandle", FREYA_TYPE_JOIN_HANDLE},
};

static int named_type_kind(const NamedType *table, size_t count,
                           const char *name,
                           FreyaTypeKind *kind_out) {
    size_t i;
    if (name == NULL) {
        return 0;
    }
    for (i = 0; i < count; i++) {
        if (strcmp(name, table[i].name) == 0) {
            *kind_out = table[i].kind;
            return 1;
        }
    }
    return 0;
}

static const char *named_type_name(const NamedType *table,
                                   size_t count,
                                   FreyaTypeKind kind) {
    size_t i;
    for (i = 0; i < count; i++) {
        if (table[i].kind == kind) {
            return table[i].name;
        }
    }
    return NULL;
}

int freya_parser_builtin_type_kind(const char *name,
                                   FreyaTypeKind *kind_out) {
    return named_type_kind(BUILTIN_TYPES,
                           sizeof BUILTIN_TYPES /
                               sizeof BUILTIN_TYPES[0],
                           name, kind_out);
}

const char *freya_parser_builtin_type_name(FreyaTypeKind kind) {
    return named_type_name(BUILTIN_TYPES,
                           sizeof BUILTIN_TYPES /
                               sizeof BUILTIN_TYPES[0],
                           kind);
}

int freya_parser_elem_type_kind(const char *name,
                                FreyaTypeKind *kind_out) {
    return named_type_kind(ELEM_TYPES,
                           sizeof ELEM_TYPES / sizeof ELEM_TYPES[0],
                           name, kind_out);
}

const char *freya_parser_elem_type_name(FreyaTypeKind kind) {
    return named_type_name(ELEM_TYPES,
                           sizeof ELEM_TYPES / sizeof ELEM_TYPES[0],
                           kind);
}

/* Annotation lookup helpers, shared by the checker, the
   compiler reflection snapshot, and the JIT. */
const FreyaAnnotation *freya_annotation_find(
    const FreyaVec *annotations, const char *name) {
    size_t i;
    if (annotations == NULL || name == NULL) {
        return NULL;
    }
    for (i = 0; i < annotations->count; i++) {
        const FreyaAnnotation *annotation =
            (const FreyaAnnotation *)freya_vec_get(annotations, i);
        if ((annotation->name != NULL &&
             strcmp(annotation->name, name) == 0) ||
            (annotation->resolved_name != NULL &&
             strcmp(annotation->resolved_name, name) == 0)) {
            return annotation;
        }
    }
    return NULL;
}

const FreyaAnnotationArg *freya_annotation_arg(
    const FreyaAnnotation *annotation, const char *name) {
    size_t i;
    if (annotation == NULL) {
        return NULL;
    }
    for (i = 0; i < annotation->args.count; i++) {
        const FreyaAnnotationArg *arg =
            (const FreyaAnnotationArg *)freya_vec_get(
                &annotation->args, i);
        if (arg->name != NULL && strcmp(arg->name, name) == 0) {
            return arg;
        }
    }
    return NULL;
}

int freya_annotation_inline_hint(const FreyaVec *annotations) {
    if (freya_annotation_find(annotations, "inline") != NULL) {
        return 1;
    }
    if (freya_annotation_find(annotations, "noinline") != NULL) {
        return -1;
    }
    return 0;
}

const char *freya_annotation_string_arg(
    const FreyaAnnotation *annotation, const char *name,
    size_t positional) {
    const FreyaAnnotationArg *arg =
        freya_annotation_arg(annotation, name);
    size_t seen = 0;
    size_t i;
    if (arg != NULL) {
        return arg->kind == FREYA_ANNOTATION_CONST_STRING
                   ? arg->text
                   : NULL;
    }
    if (annotation == NULL) {
        return NULL;
    }
    for (i = 0; i < annotation->args.count; i++) {
        const FreyaAnnotationArg *candidate =
            (const FreyaAnnotationArg *)freya_vec_get(
                &annotation->args, i);
        if (candidate->name != NULL) {
            continue;
        }
        if (seen == positional) {
            return candidate->kind ==
                           FREYA_ANNOTATION_CONST_STRING
                       ? candidate->text
                       : NULL;
        }
        seen++;
    }
    return NULL;
}

FreyaRepresentation freya_representation_from_annotations(
    const FreyaVec *annotations) {
    const FreyaAnnotation *annotation =
        freya_annotation_find(annotations, "REPRESENTATION");
    const FreyaAnnotationArg *arg;
    size_t i;
    if (annotation == NULL) {
        return FREYA_REPR_NONE;
    }
    arg = NULL;
    for (i = 0; i < annotation->args.count; i++) {
        const FreyaAnnotationArg *candidate =
            (const FreyaAnnotationArg *)freya_vec_get(
                &annotation->args, i);
        if (candidate->name == NULL) {
            arg = candidate;
            break;
        }
    }
    if (arg == NULL || arg->kind != FREYA_ANNOTATION_CONST_NAME ||
        arg->text == NULL) {
        return FREYA_REPR_NONE;
    }
    if (strcmp(arg->text, "C") == 0) {
        return FREYA_REPR_C;
    }
    if (strcmp(arg->text, "PACKED") == 0) {
        return FREYA_REPR_PACKED;
    }
    if (strcmp(arg->text, "TRANSPARENT") == 0) {
        return FREYA_REPR_TRANSPARENT;
    }
    return FREYA_REPR_NONE;
}
