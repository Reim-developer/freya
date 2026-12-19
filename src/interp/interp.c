#include "interp/interp.h"

#include <math.h>
#include <string.h>

#include "runtime/gc.h"
#include "runtime/value.h"

#define FREYA_MAX_CALL_DEPTH 256

/* Ownership discipline (see runtime/value.h): eval_expr returns an
   owned reference. Every consumer below either releases it exactly
   once or transfers it to a binding, array element, struct field,
   return slot, or caller. Bindings own their values; leaving a scope
   releases every binding declared inside it, on normal, break,
   continue, return, and error paths alike. */

typedef struct {
    const char *name;
    FreyaValue value; /* owned by the binding */
} Binding;

typedef enum {
    FLOW_NORMAL,
    FLOW_BREAK,
    FLOW_CONTINUE,
    FLOW_RETURN,
    FLOW_ERROR
} Flow;

typedef struct {
    FreyaArena *arena; /* AST/types/diagnostics only, not runtime values */
    FreyaProgram *program;
    FreyaDiagList *diags;
    FILE *out;
    FreyaVec bindings; /* Binding */
    int call_depth;
    FreyaValue return_value; /* owned until the caller takes it */
} Interp;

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

/* Takes ownership of value. */
static void declare(Interp *interp, const char *name, FreyaValue value) {
    Binding binding;
    binding.name = name;
    binding.value = value;
    FREYA_VEC_PUSH(interp->arena, &interp->bindings, Binding, binding);
}

/* Releases every binding declared at or after mark and truncates the
   binding stack to mark. Called on every scope exit path. */
static void pop_bindings(Interp *interp, size_t mark) {
    while (interp->bindings.count > mark) {
        Binding *binding = (Binding *)freya_vec_get(
            &interp->bindings, interp->bindings.count - 1);
        freya_value_release(binding->value);
        interp->bindings.count--;
    }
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
    FreyaValue result;
    if (expr->op == FREYA_OP_AND || expr->op == FREYA_OP_OR) {
        int want_right;
        left = eval_expr(interp, expr->left);
        if (freya_diag_has_errors(interp->diags)) {
            freya_value_release(left);
            return freya_value_void();
        }
        want_right = expr->op == FREYA_OP_AND ? left.bool_value
                                              : !left.bool_value;
        if (!want_right) {
            result = freya_value_bool(left.bool_value);
            freya_value_release(left);
            return result;
        }
        freya_value_release(left);
        right = eval_expr(interp, expr->right);
        if (freya_diag_has_errors(interp->diags)) {
            freya_value_release(right);
            return freya_value_void();
        }
        result = freya_value_bool(right.bool_value);
        freya_value_release(right);
        return result;
    }
    left = eval_expr(interp, expr->left);
    if (freya_diag_has_errors(interp->diags)) {
        freya_value_release(left);
        return freya_value_void();
    }
    right = eval_expr(interp, expr->right);
    if (freya_diag_has_errors(interp->diags)) {
        freya_value_release(left);
        freya_value_release(right);
        return freya_value_void();
    }
    result = freya_value_void();
    switch (expr->op) {
    case FREYA_OP_ADD:
        if (left.kind == FREYA_TYPE_STRING) {
            result = freya_value_string_concat(&left, &right);
        } else if (left.kind == FREYA_TYPE_FLOAT) {
            result = freya_value_float(left.float_value + right.float_value);
        } else {
            int64_t sum;
            if (add_overflows(left.int_value, right.int_value, &sum)) {
                runtime_error(interp, expr->span, "integer overflow");
            } else {
                result = freya_value_int(sum);
            }
        }
        break;
    case FREYA_OP_SUB:
        if (left.kind == FREYA_TYPE_FLOAT) {
            result = freya_value_float(left.float_value - right.float_value);
        } else {
            int64_t difference;
            if (sub_overflows(left.int_value, right.int_value,
                              &difference)) {
                runtime_error(interp, expr->span, "integer overflow");
            } else {
                result = freya_value_int(difference);
            }
        }
        break;
    case FREYA_OP_MUL:
        if (left.kind == FREYA_TYPE_FLOAT) {
            result = freya_value_float(left.float_value * right.float_value);
        } else {
            int64_t product;
            if (mul_overflows(left.int_value, right.int_value, &product)) {
                runtime_error(interp, expr->span, "integer overflow");
            } else {
                result = freya_value_int(product);
            }
        }
        break;
    case FREYA_OP_DIV:
        if (left.kind == FREYA_TYPE_FLOAT) {
            if (right.float_value == 0.0) {
                runtime_error(interp, expr->span, "division by zero");
            } else {
                result =
                    freya_value_float(left.float_value / right.float_value);
            }
        } else if (right.int_value == 0) {
            runtime_error(interp, expr->span, "division by zero");
        } else if (left.int_value == INT64_MIN && right.int_value == -1) {
            runtime_error(interp, expr->span, "integer overflow");
        } else {
            result = freya_value_int(left.int_value / right.int_value);
        }
        break;
    case FREYA_OP_MOD:
        if (right.int_value == 0) {
            runtime_error(interp, expr->span, "modulo by zero");
        } else if (left.int_value == INT64_MIN && right.int_value == -1) {
            result = freya_value_int(0);
        } else {
            result = freya_value_int(left.int_value % right.int_value);
        }
        break;
    case FREYA_OP_EQ:
    case FREYA_OP_NE: {
        int equal;
        if (left.kind == FREYA_TYPE_STRING) {
            equal = left.string->length == right.string->length &&
                    memcmp(left.string->data, right.string->data,
                           left.string->length) == 0;
        } else if (left.kind == FREYA_TYPE_FLOAT) {
            equal = left.float_value == right.float_value;
        } else if (left.kind == FREYA_TYPE_BOOL) {
            equal = left.bool_value == right.bool_value;
        } else {
            equal = left.int_value == right.int_value;
        }
        result = freya_value_bool(expr->op == FREYA_OP_EQ ? equal : !equal);
        break;
    }
    case FREYA_OP_LT:
    case FREYA_OP_LE:
    case FREYA_OP_GT:
    case FREYA_OP_GE: {
        int comparison;
        if (left.kind == FREYA_TYPE_STRING) {
            size_t shared = left.string->length < right.string->length
                                ? left.string->length
                                : right.string->length;
            int order =
                memcmp(left.string->data, right.string->data, shared);
            if (order == 0) {
                order = left.string->length < right.string->length   ? -1
                        : left.string->length > right.string->length ? 1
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
        case FREYA_OP_LT:
            result = freya_value_bool(comparison < 0);
            break;
        case FREYA_OP_LE:
            result = freya_value_bool(comparison <= 0);
            break;
        case FREYA_OP_GT:
            result = freya_value_bool(comparison > 0);
            break;
        default:
            result = freya_value_bool(comparison >= 0);
            break;
        }
        break;
    }
    default:
        runtime_error(interp, expr->span, "unsupported operator");
        break;
    }
    freya_value_release(left);
    freya_value_release(right);
    return result;
}

/* Takes ownership of every value in arg_values: parameters own them
   for the duration of the call and release them on exit. */
static FreyaValue call_function(Interp *interp, const FreyaFunction *function,
                                FreyaVec *arg_values, FreyaSpan span) {
    size_t mark = interp->bindings.count;
    size_t i;
    Flow flow;
    FreyaValue result;
    FreyaValue saved_return;
    if (interp->call_depth >= FREYA_MAX_CALL_DEPTH) {
        runtime_error(interp, span,
                      "recursion limit exceeded (256 nested calls)");
        for (i = 0; i < arg_values->count; i++) {
            freya_value_release(
                *(FreyaValue *)freya_vec_get(arg_values, i));
        }
        return freya_value_void();
    }
    interp->call_depth++;
    for (i = 0; i < function->params.count; i++) {
        const FreyaParam *param =
            (const FreyaParam *)freya_vec_get(&function->params, i);
        declare(interp, param->name,
                *(FreyaValue *)freya_vec_get(arg_values, i));
    }
    saved_return = interp->return_value;
    interp->return_value = freya_value_void();
    flow = exec_block(interp, &function->body);
    pop_bindings(interp, mark);
    interp->call_depth--;
    if (flow == FLOW_RETURN) {
        result = interp->return_value; /* ownership moves to caller */
    } else {
        freya_value_release(interp->return_value);
        result = freya_value_void();
    }
    interp->return_value = saved_return;
    return result;
}

static void release_args(FreyaVec *arg_values) {
    size_t i;
    for (i = 0; i < arg_values->count; i++) {
        freya_value_release(*(FreyaValue *)freya_vec_get(arg_values, i));
    }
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
            freya_value_release(value);
            release_args(&arg_values);
            return freya_value_void();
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
            fwrite(value.string->data, 1, value.string->length,
                   interp->out);
            fputc('\n', interp->out);
            break;
        default:
            break;
        }
        release_args(&arg_values);
        return freya_value_void();
    }
    if (strcmp(name, "len") == 0) {
        FreyaValue value = *(FreyaValue *)freya_vec_get(&arg_values, 0);
        int64_t length = value.kind == FREYA_TYPE_STRING
                             ? (int64_t)value.string->length
                             : (int64_t)value.array->length;
        release_args(&arg_values);
        return freya_value_int(length);
    }
    if (strcmp(name, "int") == 0) {
        FreyaValue value = *(FreyaValue *)freya_vec_get(&arg_values, 0);
        FreyaValue result;
        if (value.kind == FREYA_TYPE_INT) {
            result = freya_value_int(value.int_value);
        } else if (isnan(value.float_value) || isinf(value.float_value) ||
                   value.float_value >= 9223372036854775808.0 ||
                   value.float_value < -9223372036854775808.0) {
            runtime_error(interp, expr->span,
                          "float value is out of int range");
            result = freya_value_void();
        } else {
            result = freya_value_int((int64_t)value.float_value);
        }
        release_args(&arg_values);
        return result;
    }
    if (strcmp(name, "float") == 0) {
        FreyaValue value = *(FreyaValue *)freya_vec_get(&arg_values, 0);
        FreyaValue result = value.kind == FREYA_TYPE_FLOAT
                                ? freya_value_float(value.float_value)
                                : freya_value_float((double)value.int_value);
        release_args(&arg_values);
        return result;
    }
    {
        const FreyaFunction *function = find_function(interp, name);
        if (function == NULL) {
            runtime_error(interp, expr->span, "unknown function");
            release_args(&arg_values);
            return freya_value_void();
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

/* An assignment target: slot points into a binding, array element, or
   struct field. keepalive owns the array (if any) whose storage slot
   points into, and must be released after the store. */
typedef struct {
    FreyaValue *slot;
    FreyaValue keepalive;
} Lvalue;

static Lvalue eval_lvalue(Interp *interp, FreyaExpr *target) {
    Lvalue result;
    result.slot = NULL;
    result.keepalive = freya_value_void();
    if (target->kind == FREYA_EXPR_NAME) {
        Binding *binding = find_binding(interp, target->text);
        if (binding == NULL) {
            runtime_error(interp, target->span, "unknown variable");
            return result;
        }
        result.slot = &binding->value;
        return result;
    }
    if (target->kind == FREYA_EXPR_FIELD) {
        Lvalue base = eval_lvalue(interp, target->left);
        size_t index;
        if (base.slot == NULL) {
            return base;
        }
        index = field_index(base.slot->struct_decl, target->text);
        result.slot = &base.slot->struct_fields[index];
        result.keepalive = base.keepalive;
        return result;
    }
    if (target->kind == FREYA_EXPR_INDEX) {
        FreyaValue base = eval_expr(interp, target->left);
        FreyaValue index;
        if (freya_diag_has_errors(interp->diags)) {
            freya_value_release(base);
            return result;
        }
        index = eval_expr(interp, target->right);
        if (freya_diag_has_errors(interp->diags)) {
            freya_value_release(base);
            freya_value_release(index);
            return result;
        }
        if (index.int_value < 0 ||
            (uint64_t)index.int_value >= base.array->length) {
            char message[128];
            snprintf(message, sizeof message,
                     "array index %lld is out of bounds for length %zu",
                     (long long)index.int_value, base.array->length);
            runtime_error(interp, target->span, message);
            freya_value_release(base);
            freya_value_release(index);
            return result;
        }
        result.slot = &base.array->items[index.int_value];
        result.keepalive = base; /* ownership moves to the caller */
        freya_value_release(index);
        return result;
    }
    runtime_error(interp, target->span, "invalid assignment target");
    return result;
}

static FreyaValue eval_expr(Interp *interp, FreyaExpr *expr) {
    size_t i;
    switch (expr->kind) {
    case FREYA_EXPR_INT:
        return freya_value_int(expr->int_value);
    case FREYA_EXPR_FLOAT:
        return freya_value_float(expr->float_value);
    case FREYA_EXPR_BOOL:
        return freya_value_bool(expr->bool_value);
    case FREYA_EXPR_STRING:
        return freya_value_string(expr->text, expr->text_length);
    case FREYA_EXPR_NAME: {
        Binding *binding = find_binding(interp, expr->text);
        if (binding == NULL) {
            runtime_error(interp, expr->span, "unknown variable");
            return freya_value_void();
        }
        return freya_value_retain(binding->value);
    }
    case FREYA_EXPR_UNARY: {
        FreyaValue operand = eval_expr(interp, expr->left);
        FreyaValue result;
        if (freya_diag_has_errors(interp->diags)) {
            freya_value_release(operand);
            return freya_value_void();
        }
        if (expr->op == FREYA_OP_NOT) {
            result = freya_value_bool(!operand.bool_value);
        } else if (operand.kind == FREYA_TYPE_FLOAT) {
            result = freya_value_float(-operand.float_value);
        } else if (operand.int_value == INT64_MIN) {
            runtime_error(interp, expr->span, "integer overflow");
            result = freya_value_void();
        } else {
            result = freya_value_int(-operand.int_value);
        }
        freya_value_release(operand);
        return result;
    }
    case FREYA_EXPR_BINARY:
        return eval_binary(interp, expr);
    case FREYA_EXPR_CALL:
        return eval_call(interp, expr);
    case FREYA_EXPR_INDEX: {
        FreyaValue base = eval_expr(interp, expr->left);
        FreyaValue index;
        FreyaValue result;
        if (freya_diag_has_errors(interp->diags)) {
            freya_value_release(base);
            return freya_value_void();
        }
        index = eval_expr(interp, expr->right);
        if (freya_diag_has_errors(interp->diags)) {
            freya_value_release(base);
            freya_value_release(index);
            return freya_value_void();
        }
        if (index.int_value < 0 ||
            (uint64_t)index.int_value >= base.array->length) {
            char message[128];
            snprintf(message, sizeof message,
                     "array index %lld is out of bounds for length %zu",
                     (long long)index.int_value, base.array->length);
            runtime_error(interp, expr->span, message);
            freya_value_release(base);
            freya_value_release(index);
            return freya_value_void();
        }
        result = freya_value_retain(base.array->items[index.int_value]);
        freya_value_release(base);
        freya_value_release(index);
        return result;
    }
    case FREYA_EXPR_FIELD: {
        FreyaValue base = eval_expr(interp, expr->left);
        size_t index;
        FreyaValue result;
        if (freya_diag_has_errors(interp->diags)) {
            freya_value_release(base);
            return freya_value_void();
        }
        index = field_index(base.struct_decl, expr->text);
        result = freya_value_retain(base.struct_fields[index]);
        freya_value_release(base);
        return result;
    }
    case FREYA_EXPR_ARRAY_LITERAL: {
        FreyaValue value = freya_value_array(expr->args.count);
        for (i = 0; i < expr->args.count; i++) {
            FreyaValue element = eval_expr(
                interp, *(FreyaExpr **)freya_vec_get(&expr->args, i));
            if (freya_diag_has_errors(interp->diags)) {
                freya_value_release(element);
                freya_value_release(value);
                return freya_value_void();
            }
            /* Ownership of the element moves into the array. */
            value.array->items[i] = element;
        }
        return value;
    }
    case FREYA_EXPR_STRUCT_LITERAL: {
        const FreyaStructDecl *decl = find_struct(interp, expr->text);
        FreyaValue value = freya_value_struct(decl);
        for (i = 0; i < expr->fields.count; i++) {
            FreyaFieldInit *init =
                (FreyaFieldInit *)freya_vec_get(&expr->fields, i);
            size_t index = field_index(decl, init->name);
            FreyaValue field = eval_expr(interp, init->value);
            if (freya_diag_has_errors(interp->diags)) {
                freya_value_release(field);
                freya_value_release(value);
                return freya_value_void();
            }
            /* Ownership of the field value moves into the struct. */
            value.struct_fields[index] = field;
        }
        return value;
    }
    }
    return freya_value_void();
}

static Flow exec_stmt(Interp *interp, FreyaStmt *stmt) {
    size_t i;
    switch (stmt->kind) {
    case FREYA_STMT_LET:
    case FREYA_STMT_VAR: {
        FreyaValue value = eval_expr(interp, stmt->expr);
        if (freya_diag_has_errors(interp->diags)) {
            freya_value_release(value);
            return FLOW_ERROR;
        }
        declare(interp, stmt->name, value); /* ownership moves */
        return FLOW_NORMAL;
    }
    case FREYA_STMT_ASSIGN: {
        FreyaValue value = eval_expr(interp, stmt->expr);
        Lvalue target;
        if (freya_diag_has_errors(interp->diags)) {
            freya_value_release(value);
            return FLOW_ERROR;
        }
        target = eval_lvalue(interp, stmt->target);
        if (target.slot == NULL) {
            freya_value_release(value);
            freya_value_release(target.keepalive);
            return FLOW_ERROR;
        }
        /* value is an owned reference distinct from the slot's, even
           for self-assignment (a = a) and aliasing overwrites, so
           releasing the old value before storing cannot free the
           new one. Ownership of value moves into the slot. */
        freya_value_release(*target.slot);
        *target.slot = value;
        freya_value_release(target.keepalive);
        return FLOW_NORMAL;
    }
    case FREYA_STMT_EXPR: {
        FreyaValue value = eval_expr(interp, stmt->expr);
        freya_value_release(value);
        return freya_diag_has_errors(interp->diags) ? FLOW_ERROR
                                                    : FLOW_NORMAL;
    }
    case FREYA_STMT_IF:
        for (i = 0; i < stmt->branches.count; i++) {
            FreyaBranch *branch =
                (FreyaBranch *)freya_vec_get(&stmt->branches, i);
            int take = 1;
            if (branch->condition != NULL) {
                FreyaValue condition =
                    eval_expr(interp, branch->condition);
                take = condition.bool_value;
                freya_value_release(condition);
                if (freya_diag_has_errors(interp->diags)) {
                    return FLOW_ERROR;
                }
            }
            if (take) {
                size_t mark = interp->bindings.count;
                Flow flow = exec_block(interp, &branch->body);
                pop_bindings(interp, mark);
                return flow;
            }
        }
        return FLOW_NORMAL;
    case FREYA_STMT_WHILE:
        for (;;) {
            FreyaValue condition = eval_expr(interp, stmt->expr);
            size_t mark;
            Flow flow;
            int again = condition.bool_value;
            freya_value_release(condition);
            if (freya_diag_has_errors(interp->diags)) {
                return FLOW_ERROR;
            }
            if (!again) {
                return FLOW_NORMAL;
            }
            mark = interp->bindings.count;
            flow = exec_block(interp, &stmt->body);
            pop_bindings(interp, mark);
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
        int64_t last;
        if (freya_diag_has_errors(interp->diags)) {
            freya_value_release(start);
            return FLOW_ERROR;
        }
        end = eval_expr(interp, stmt->range_end);
        if (freya_diag_has_errors(interp->diags)) {
            freya_value_release(start);
            freya_value_release(end);
            return FLOW_ERROR;
        }
        current = start.int_value;
        last = end.int_value;
        freya_value_release(start);
        freya_value_release(end);
        for (; current < last; current++) {
            size_t mark = interp->bindings.count;
            Flow flow;
            declare(interp, stmt->name, freya_value_int(current));
            flow = exec_block(interp, &stmt->body);
            pop_bindings(interp, mark);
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
    case FREYA_STMT_RETURN: {
        FreyaValue value = stmt->expr != NULL
                               ? eval_expr(interp, stmt->expr)
                               : freya_value_void();
        if (freya_diag_has_errors(interp->diags)) {
            freya_value_release(value);
            return FLOW_ERROR;
        }
        freya_value_release(interp->return_value);
        interp->return_value = value; /* ownership moves to the slot */
        return FLOW_RETURN;
    }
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
    int status;
    interp.arena = arena;
    interp.program = program;
    interp.diags = diags;
    interp.out = out;
    interp.call_depth = 0;
    interp.return_value = freya_value_void();
    freya_vec_init(&interp.bindings, sizeof(Binding));
    main_function = find_function(&interp, "main");
    if (main_function == NULL) {
        freya_diag_add(arena, diags, freya_span_make(0, 0, 1, 1),
                       "program has no main function");
        freya_gc_collect();
        return 1;
    }
    freya_vec_init(&no_args, sizeof(FreyaValue));
    result = call_function(&interp, main_function, &no_args,
                           main_function->span);
    pop_bindings(&interp, 0);
    freya_value_release(interp.return_value);
    if (freya_diag_has_errors(diags)) {
        freya_value_release(result);
        freya_gc_collect();
        return 1;
    }
    status = result.kind == FREYA_TYPE_INT ? (int)result.int_value : 0;
    freya_value_release(result);
    /* Final collection: unreachable cycles dropped by the program are
       reclaimed before exit, on success and error paths alike. */
    freya_gc_collect();
    return status;
}
