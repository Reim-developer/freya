#include "interp/interp.h"

#include <math.h>
#include <string.h>

#define FREYA_MAX_CALL_DEPTH 256

typedef struct FreyaValue FreyaValue;

typedef struct {
    FreyaValue *items;
    size_t length;
} FreyaArray;

struct FreyaValue {
    FreyaTypeKind kind;
    int64_t int_value;
    double float_value;
    int bool_value;
    const char *string_data;
    size_t string_length;
    FreyaArray *array;
    const FreyaStructDecl *struct_decl;
    FreyaValue *struct_fields;
};

typedef struct {
    const char *name;
    FreyaValue value;
} Binding;

typedef enum {
    FLOW_NORMAL,
    FLOW_BREAK,
    FLOW_CONTINUE,
    FLOW_RETURN,
    FLOW_ERROR
} Flow;

typedef struct {
    FreyaArena *arena;
    FreyaProgram *program;
    FreyaDiagList *diags;
    FILE *out;
    FreyaVec bindings; /* Binding */
    int call_depth;
    FreyaValue return_value;
} Interp;

static FreyaValue make_void(void) {
    FreyaValue value;
    memset(&value, 0, sizeof value);
    value.kind = FREYA_TYPE_VOID;
    return value;
}

static FreyaValue make_int(int64_t number) {
    FreyaValue value = make_void();
    value.kind = FREYA_TYPE_INT;
    value.int_value = number;
    return value;
}

static FreyaValue make_float(double number) {
    FreyaValue value = make_void();
    value.kind = FREYA_TYPE_FLOAT;
    value.float_value = number;
    return value;
}

static FreyaValue make_bool(int boolean) {
    FreyaValue value = make_void();
    value.kind = FREYA_TYPE_BOOL;
    value.bool_value = boolean;
    return value;
}

/* Structs copy by value; arrays and strings are shared references. */
static FreyaValue copy_value(Interp *interp, FreyaValue value) {
    if (value.kind == FREYA_TYPE_STRUCT) {
        FreyaValue copy = value;
        size_t i;
        copy.struct_fields = (FreyaValue *)freya_arena_alloc(
            interp->arena,
            value.struct_decl->fields.count * sizeof(FreyaValue));
        for (i = 0; i < value.struct_decl->fields.count; i++) {
            copy.struct_fields[i] =
                copy_value(interp, value.struct_fields[i]);
        }
        return copy;
    }
    return value;
}

static void runtime_error(Interp *interp, FreyaSpan span,
                          const char *message) {
    if (!freya_diag_has_errors(interp->diags)) {
        freya_diag_add(interp->arena, interp->diags, span, "%s", message);
    }
}

static const FreyaFunction *find_function(const Interp *interp,
                                          const char *name) {
    size_t i;
    for (i = 0; i < interp->program->functions.count; i++) {
        const FreyaFunction *function =
            (const FreyaFunction *)freya_vec_get(
                &interp->program->functions, i);
        if (strcmp(function->name, name) == 0) {
            return function;
        }
    }
    return NULL;
}

static const FreyaStructDecl *find_struct(const Interp *interp,
                                          const char *name) {
    size_t i;
    for (i = 0; i < interp->program->structs.count; i++) {
        const FreyaStructDecl *decl = (const FreyaStructDecl *)freya_vec_get(
            &interp->program->structs, i);
        if (strcmp(decl->name, name) == 0) {
            return decl;
        }
    }
    return NULL;
}

static Binding *find_binding(Interp *interp, const char *name) {
    size_t i = interp->bindings.count;
    while (i > 0) {
        Binding *binding;
        i--;
        binding = (Binding *)freya_vec_get(&interp->bindings, i);
        if (strcmp(binding->name, name) == 0) {
            return binding;
        }
    }
    return NULL;
}

static void declare(Interp *interp, const char *name, FreyaValue value) {
    Binding binding;
    binding.name = name;
    binding.value = copy_value(interp, value);
    FREYA_VEC_PUSH(interp->arena, &interp->bindings, Binding, binding);
}

static FreyaValue eval_expr(Interp *interp, FreyaExpr *expr);
static Flow exec_block(Interp *interp, const FreyaVec *body);

static int add_overflows(int64_t a, int64_t b, int64_t *result) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_add_overflow(a, b, result);
#else
    *result = a + b;
    return 0;
#endif
}

static int sub_overflows(int64_t a, int64_t b, int64_t *result) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_sub_overflow(a, b, result);
#else
    *result = a - b;
    return 0;
#endif
}

static int mul_overflows(int64_t a, int64_t b, int64_t *result) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_mul_overflow(a, b, result);
#else
    *result = a * b;
    return 0;
#endif
}

static FreyaValue eval_binary(Interp *interp, FreyaExpr *expr) {
    FreyaValue left;
    FreyaValue right;
    if (expr->op == FREYA_OP_AND) {
        left = eval_expr(interp, expr->left);
        if (freya_diag_has_errors(interp->diags) || !left.bool_value) {
            return make_bool(0);
        }
        right = eval_expr(interp, expr->right);
        return make_bool(right.bool_value);
    }
    if (expr->op == FREYA_OP_OR) {
        left = eval_expr(interp, expr->left);
        if (freya_diag_has_errors(interp->diags) || left.bool_value) {
            return make_bool(1);
        }
        right = eval_expr(interp, expr->right);
        return make_bool(right.bool_value);
    }
    left = eval_expr(interp, expr->left);
    if (freya_diag_has_errors(interp->diags)) {
        return make_void();
    }
    right = eval_expr(interp, expr->right);
    if (freya_diag_has_errors(interp->diags)) {
        return make_void();
    }
    switch (expr->op) {
    case FREYA_OP_ADD:
        if (left.kind == FREYA_TYPE_STRING) {
            FreyaValue result = make_void();
            char *data = (char *)freya_arena_alloc(
                interp->arena, left.string_length + right.string_length + 1);
            memcpy(data, left.string_data, left.string_length);
            memcpy(data + left.string_length, right.string_data,
                   right.string_length);
            data[left.string_length + right.string_length] = '\0';
            result.kind = FREYA_TYPE_STRING;
            result.string_data = data;
            result.string_length = left.string_length + right.string_length;
            return result;
        }
        if (left.kind == FREYA_TYPE_FLOAT) {
            return make_float(left.float_value + right.float_value);
        }
        {
            int64_t sum;
            if (add_overflows(left.int_value, right.int_value, &sum)) {
                runtime_error(interp, expr->span, "integer overflow");
                return make_void();
            }
            return make_int(sum);
        }
    case FREYA_OP_SUB:
        if (left.kind == FREYA_TYPE_FLOAT) {
            return make_float(left.float_value - right.float_value);
        }
        {
            int64_t difference;
            if (sub_overflows(left.int_value, right.int_value,
                              &difference)) {
                runtime_error(interp, expr->span, "integer overflow");
                return make_void();
            }
            return make_int(difference);
        }
    case FREYA_OP_MUL:
        if (left.kind == FREYA_TYPE_FLOAT) {
            return make_float(left.float_value * right.float_value);
        }
        {
            int64_t product;
            if (mul_overflows(left.int_value, right.int_value, &product)) {
                runtime_error(interp, expr->span, "integer overflow");
                return make_void();
            }
            return make_int(product);
        }
    case FREYA_OP_DIV:
        if (left.kind == FREYA_TYPE_FLOAT) {
            if (right.float_value == 0.0) {
                runtime_error(interp, expr->span, "division by zero");
                return make_void();
            }
            return make_float(left.float_value / right.float_value);
        }
        if (right.int_value == 0) {
            runtime_error(interp, expr->span, "division by zero");
            return make_void();
        }
        if (left.int_value == INT64_MIN && right.int_value == -1) {
            runtime_error(interp, expr->span, "integer overflow");
            return make_void();
        }
        return make_int(left.int_value / right.int_value);
    case FREYA_OP_MOD:
        if (right.int_value == 0) {
            runtime_error(interp, expr->span, "modulo by zero");
            return make_void();
        }
        if (left.int_value == INT64_MIN && right.int_value == -1) {
            return make_int(0);
        }
        return make_int(left.int_value % right.int_value);
    case FREYA_OP_EQ:
    case FREYA_OP_NE: {
        int equal;
        if (left.kind == FREYA_TYPE_STRING) {
            equal = left.string_length == right.string_length &&
                    memcmp(left.string_data, right.string_data,
                           left.string_length) == 0;
        } else if (left.kind == FREYA_TYPE_FLOAT) {
            equal = left.float_value == right.float_value;
        } else if (left.kind == FREYA_TYPE_BOOL) {
            equal = left.bool_value == right.bool_value;
        } else {
            equal = left.int_value == right.int_value;
        }
        return make_bool(expr->op == FREYA_OP_EQ ? equal : !equal);
    }
    case FREYA_OP_LT:
    case FREYA_OP_LE:
    case FREYA_OP_GT:
    case FREYA_OP_GE: {
        int comparison;
        if (left.kind == FREYA_TYPE_STRING) {
            size_t shared = left.string_length < right.string_length
                                ? left.string_length
                                : right.string_length;
            int order = memcmp(left.string_data, right.string_data, shared);
            if (order == 0) {
                order = left.string_length < right.string_length   ? -1
                        : left.string_length > right.string_length ? 1
                                                                   : 0;
            }
            comparison = order;
        } else if (left.kind == FREYA_TYPE_FLOAT) {
            comparison = left.float_value < right.float_value   ? -1
                         : left.float_value > right.float_value ? 1
                                                                : 0;
        } else {
            comparison = left.int_value < right.int_value   ? -1
                         : left.int_value > right.int_value ? 1
                                                            : 0;
        }
        switch (expr->op) {
        case FREYA_OP_LT: return make_bool(comparison < 0);
        case FREYA_OP_LE: return make_bool(comparison <= 0);
        case FREYA_OP_GT: return make_bool(comparison > 0);
        default: return make_bool(comparison >= 0);
        }
    }
    default:
        runtime_error(interp, expr->span, "unsupported operator");
        return make_void();
    }
}

static FreyaValue call_function(Interp *interp, const FreyaFunction *function,
                                FreyaVec *arg_values, FreyaSpan span) {
    size_t mark = interp->bindings.count;
    size_t i;
    Flow flow;
    FreyaValue result;
    if (interp->call_depth >= FREYA_MAX_CALL_DEPTH) {
        runtime_error(interp, span,
                      "recursion limit exceeded (256 nested calls)");
        return make_void();
    }
    interp->call_depth++;
    for (i = 0; i < function->params.count; i++) {
        const FreyaParam *param =
            (const FreyaParam *)freya_vec_get(&function->params, i);
        declare(interp, param->name,
                *(FreyaValue *)freya_vec_get(arg_values, i));
    }
    {
        size_t body_mark = interp->bindings.count;
        flow = exec_block(interp, &function->body);
        interp->bindings.count = body_mark;
    }
    interp->bindings.count = mark;
    interp->call_depth--;
    if (flow == FLOW_RETURN) {
        result = copy_value(interp, interp->return_value);
    } else {
        result = make_void();
    }
    return result;
}

static FreyaValue eval_call(Interp *interp, FreyaExpr *expr) {
    const char *name = expr->left->text;
    FreyaVec arg_values;
    size_t i;
    freya_vec_init(&arg_values, sizeof(FreyaValue));
    for (i = 0; i < expr->args.count; i++) {
        FreyaValue value =
            eval_expr(interp, *(FreyaExpr **)freya_vec_get(&expr->args, i));
        if (freya_diag_has_errors(interp->diags)) {
            return make_void();
        }
        FREYA_VEC_PUSH(interp->arena, &arg_values, FreyaValue, value);
    }
    if (strcmp(name, "print") == 0) {
        FreyaValue value = *(FreyaValue *)freya_vec_get(&arg_values, 0);
        switch (value.kind) {
        case FREYA_TYPE_INT:
            fprintf(interp->out, "%lld\n", (long long)value.int_value);
            break;
        case FREYA_TYPE_FLOAT:
            fprintf(interp->out, "%.15g\n", value.float_value);
            break;
        case FREYA_TYPE_BOOL:
            fprintf(interp->out, "%s\n", value.bool_value ? "true" : "false");
            break;
        case FREYA_TYPE_STRING:
            fwrite(value.string_data, 1, value.string_length, interp->out);
            fputc('\n', interp->out);
            break;
        default:
            break;
        }
        return make_void();
    }
    if (strcmp(name, "len") == 0) {
        FreyaValue value = *(FreyaValue *)freya_vec_get(&arg_values, 0);
        if (value.kind == FREYA_TYPE_STRING) {
            return make_int((int64_t)value.string_length);
        }
        return make_int((int64_t)value.array->length);
    }
    if (strcmp(name, "int") == 0) {
        FreyaValue value = *(FreyaValue *)freya_vec_get(&arg_values, 0);
        if (value.kind == FREYA_TYPE_INT) {
            return value;
        }
        if (isnan(value.float_value) || isinf(value.float_value) ||
            value.float_value >= 9223372036854775808.0 ||
            value.float_value < -9223372036854775808.0) {
            runtime_error(interp, expr->span,
                          "float value is out of int range");
            return make_void();
        }
        return make_int((int64_t)value.float_value);
    }
    if (strcmp(name, "float") == 0) {
        FreyaValue value = *(FreyaValue *)freya_vec_get(&arg_values, 0);
        if (value.kind == FREYA_TYPE_FLOAT) {
            return value;
        }
        return make_float((double)value.int_value);
    }
    {
        const FreyaFunction *function = find_function(interp, name);
        if (function == NULL) {
            runtime_error(interp, expr->span, "unknown function");
            return make_void();
        }
        return call_function(interp, function, &arg_values, expr->span);
    }
}

static size_t field_index(const FreyaStructDecl *decl, const char *name) {
    size_t i;
    for (i = 0; i < decl->fields.count; i++) {
        const FreyaStructField *field =
            (const FreyaStructField *)freya_vec_get(&decl->fields, i);
        if (strcmp(field->name, name) == 0) {
            return i;
        }
    }
    return decl->fields.count;
}

/* Resolves an assignment target to a pointer into a binding, array
   element, or struct field. Returns NULL after recording an error. */
static FreyaValue *eval_lvalue(Interp *interp, FreyaExpr *target) {
    if (target->kind == FREYA_EXPR_NAME) {
        Binding *binding = find_binding(interp, target->text);
        if (binding == NULL) {
            runtime_error(interp, target->span, "unknown variable");
            return NULL;
        }
        return &binding->value;
    }
    if (target->kind == FREYA_EXPR_FIELD) {
        FreyaValue *base = eval_lvalue(interp, target->left);
        size_t index;
        if (base == NULL) {
            return NULL;
        }
        index = field_index(base->struct_decl, target->text);
        return &base->struct_fields[index];
    }
    if (target->kind == FREYA_EXPR_INDEX) {
        FreyaValue base = eval_expr(interp, target->left);
        FreyaValue index;
        if (freya_diag_has_errors(interp->diags)) {
            return NULL;
        }
        index = eval_expr(interp, target->right);
        if (freya_diag_has_errors(interp->diags)) {
            return NULL;
        }
        if (index.int_value < 0 ||
            (uint64_t)index.int_value >= base.array->length) {
            char message[128];
            snprintf(message, sizeof message,
                     "array index %lld is out of bounds for length %zu",
                     (long long)index.int_value, base.array->length);
            runtime_error(interp, target->span, message);
            return NULL;
        }
        return &base.array->items[index.int_value];
    }
    runtime_error(interp, target->span, "invalid assignment target");
    return NULL;
}

static FreyaValue eval_expr(Interp *interp, FreyaExpr *expr) {
    size_t i;
    switch (expr->kind) {
    case FREYA_EXPR_INT:
        return make_int(expr->int_value);
    case FREYA_EXPR_FLOAT:
        return make_float(expr->float_value);
    case FREYA_EXPR_BOOL:
        return make_bool(expr->bool_value);
    case FREYA_EXPR_STRING: {
        FreyaValue value = make_void();
        value.kind = FREYA_TYPE_STRING;
        value.string_data = expr->text;
        value.string_length = expr->text_length;
        return value;
    }
    case FREYA_EXPR_NAME: {
        Binding *binding = find_binding(interp, expr->text);
        if (binding == NULL) {
            runtime_error(interp, expr->span, "unknown variable");
            return make_void();
        }
        return binding->value;
    }
    case FREYA_EXPR_UNARY: {
        FreyaValue operand = eval_expr(interp, expr->left);
        if (freya_diag_has_errors(interp->diags)) {
            return make_void();
        }
        if (expr->op == FREYA_OP_NOT) {
            return make_bool(!operand.bool_value);
        }
        if (operand.kind == FREYA_TYPE_FLOAT) {
            return make_float(-operand.float_value);
        }
        if (operand.int_value == INT64_MIN) {
            runtime_error(interp, expr->span, "integer overflow");
            return make_void();
        }
        return make_int(-operand.int_value);
    }
    case FREYA_EXPR_BINARY:
        return eval_binary(interp, expr);
    case FREYA_EXPR_CALL:
        return eval_call(interp, expr);
    case FREYA_EXPR_INDEX: {
        FreyaValue base = eval_expr(interp, expr->left);
        FreyaValue index;
        if (freya_diag_has_errors(interp->diags)) {
            return make_void();
        }
        index = eval_expr(interp, expr->right);
        if (freya_diag_has_errors(interp->diags)) {
            return make_void();
        }
        if (index.int_value < 0 ||
            (uint64_t)index.int_value >= base.array->length) {
            char message[128];
            snprintf(message, sizeof message,
                     "array index %lld is out of bounds for length %zu",
                     (long long)index.int_value, base.array->length);
            runtime_error(interp, expr->span, message);
            return make_void();
        }
        return base.array->items[index.int_value];
    }
    case FREYA_EXPR_FIELD: {
        FreyaValue base = eval_expr(interp, expr->left);
        size_t index;
        if (freya_diag_has_errors(interp->diags)) {
            return make_void();
        }
        index = field_index(base.struct_decl, expr->text);
        return base.struct_fields[index];
    }
    case FREYA_EXPR_ARRAY_LITERAL: {
        FreyaValue value = make_void();
        FreyaArray *array =
            (FreyaArray *)freya_arena_alloc(interp->arena, sizeof *array);
        array->length = expr->args.count;
        array->items = (FreyaValue *)freya_arena_alloc(
            interp->arena, expr->args.count * sizeof(FreyaValue));
        for (i = 0; i < expr->args.count; i++) {
            array->items[i] = copy_value(
                interp,
                eval_expr(interp,
                          *(FreyaExpr **)freya_vec_get(&expr->args, i)));
            if (freya_diag_has_errors(interp->diags)) {
                return make_void();
            }
        }
        value.kind = FREYA_TYPE_ARRAY;
        value.array = array;
        return value;
    }
    case FREYA_EXPR_STRUCT_LITERAL: {
        FreyaValue value = make_void();
        const FreyaStructDecl *decl = find_struct(interp, expr->text);
        value.kind = FREYA_TYPE_STRUCT;
        value.struct_decl = decl;
        value.struct_fields = (FreyaValue *)freya_arena_alloc(
            interp->arena, decl->fields.count * sizeof(FreyaValue));
        for (i = 0; i < expr->fields.count; i++) {
            FreyaFieldInit *init =
                (FreyaFieldInit *)freya_vec_get(&expr->fields, i);
            size_t index = field_index(decl, init->name);
            value.struct_fields[index] =
                copy_value(interp, eval_expr(interp, init->value));
            if (freya_diag_has_errors(interp->diags)) {
                return make_void();
            }
        }
        return value;
    }
    }
    return make_void();
}

static Flow exec_stmt(Interp *interp, FreyaStmt *stmt) {
    size_t i;
    switch (stmt->kind) {
    case FREYA_STMT_LET:
    case FREYA_STMT_VAR: {
        FreyaValue value = eval_expr(interp, stmt->expr);
        if (freya_diag_has_errors(interp->diags)) {
            return FLOW_ERROR;
        }
        declare(interp, stmt->name, value);
        return FLOW_NORMAL;
    }
    case FREYA_STMT_ASSIGN: {
        FreyaValue value = eval_expr(interp, stmt->expr);
        FreyaValue *target;
        if (freya_diag_has_errors(interp->diags)) {
            return FLOW_ERROR;
        }
        target = eval_lvalue(interp, stmt->target);
        if (target == NULL) {
            return FLOW_ERROR;
        }
        *target = copy_value(interp, value);
        return FLOW_NORMAL;
    }
    case FREYA_STMT_EXPR:
        eval_expr(interp, stmt->expr);
        return freya_diag_has_errors(interp->diags) ? FLOW_ERROR
                                                    : FLOW_NORMAL;
    case FREYA_STMT_IF:
        for (i = 0; i < stmt->branches.count; i++) {
            FreyaBranch *branch =
                (FreyaBranch *)freya_vec_get(&stmt->branches, i);
            if (branch->condition == NULL ||
                eval_expr(interp, branch->condition).bool_value) {
                size_t mark = interp->bindings.count;
                Flow flow;
                if (freya_diag_has_errors(interp->diags)) {
                    return FLOW_ERROR;
                }
                flow = exec_block(interp, &branch->body);
                interp->bindings.count = mark;
                return flow;
            }
            if (freya_diag_has_errors(interp->diags)) {
                return FLOW_ERROR;
            }
        }
        return FLOW_NORMAL;
    case FREYA_STMT_WHILE:
        for (;;) {
            FreyaValue condition = eval_expr(interp, stmt->expr);
            size_t mark;
            Flow flow;
            if (freya_diag_has_errors(interp->diags)) {
                return FLOW_ERROR;
            }
            if (!condition.bool_value) {
                return FLOW_NORMAL;
            }
            mark = interp->bindings.count;
            flow = exec_block(interp, &stmt->body);
            interp->bindings.count = mark;
            if (flow == FLOW_BREAK) {
                return FLOW_NORMAL;
            }
            if (flow != FLOW_NORMAL && flow != FLOW_CONTINUE) {
                return flow;
            }
        }
    case FREYA_STMT_FOR: {
        FreyaValue start = eval_expr(interp, stmt->expr);
        FreyaValue end;
        int64_t current;
        if (freya_diag_has_errors(interp->diags)) {
            return FLOW_ERROR;
        }
        end = eval_expr(interp, stmt->range_end);
        if (freya_diag_has_errors(interp->diags)) {
            return FLOW_ERROR;
        }
        for (current = start.int_value; current < end.int_value; current++) {
            size_t mark = interp->bindings.count;
            Flow flow;
            declare(interp, stmt->name, make_int(current));
            flow = exec_block(interp, &stmt->body);
            interp->bindings.count = mark;
            if (flow == FLOW_BREAK) {
                return FLOW_NORMAL;
            }
            if (flow != FLOW_NORMAL && flow != FLOW_CONTINUE) {
                return flow;
            }
            if (current == INT64_MAX) {
                break;
            }
        }
        return FLOW_NORMAL;
    }
    case FREYA_STMT_BREAK:
        return FLOW_BREAK;
    case FREYA_STMT_CONTINUE:
        return FLOW_CONTINUE;
    case FREYA_STMT_RETURN:
        if (stmt->expr != NULL) {
            interp->return_value = eval_expr(interp, stmt->expr);
            if (freya_diag_has_errors(interp->diags)) {
                return FLOW_ERROR;
            }
        } else {
            interp->return_value = make_void();
        }
        return FLOW_RETURN;
    }
    return FLOW_NORMAL;
}

static Flow exec_block(Interp *interp, const FreyaVec *body) {
    size_t i;
    for (i = 0; i < body->count; i++) {
        Flow flow = exec_stmt(interp, *(FreyaStmt **)freya_vec_get(body, i));
        if (flow != FLOW_NORMAL) {
            return flow;
        }
    }
    return FLOW_NORMAL;
}

int freya_run(FreyaArena *arena, FreyaProgram *program, FreyaDiagList *diags,
              FILE *out) {
    Interp interp;
    const FreyaFunction *main_function;
    FreyaVec no_args;
    FreyaValue result;
    interp.arena = arena;
    interp.program = program;
    interp.diags = diags;
    interp.out = out;
    interp.call_depth = 0;
    interp.return_value = make_void();
    freya_vec_init(&interp.bindings, sizeof(Binding));
    main_function = find_function(&interp, "main");
    if (main_function == NULL) {
        freya_diag_add(arena, diags, freya_span_make(0, 0, 1, 1),
                       "program has no main function");
        return 1;
    }
    freya_vec_init(&no_args, sizeof(FreyaValue));
    result = call_function(&interp, main_function, &no_args,
                           main_function->span);
    if (freya_diag_has_errors(diags)) {
        return 1;
    }
    if (result.kind == FREYA_TYPE_INT) {
        return (int)result.int_value;
    }
    return 0;
}
