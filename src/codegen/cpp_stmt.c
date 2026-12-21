#include "codegen/internal.h"

/* Statement lowering and scopes. Blocks map to C++ blocks, so
   deferred cleanups (RAII guards) run in last-registered-first
   order on every exit path, including break, continue, return,
   runtime errors and std.exit. */

size_t cpp_scope_mark(Codegen *gen) {
    return gen->local_count;
}

void cpp_scope_leave(Codegen *gen, size_t mark) {
    gen->local_count = mark;
}

static char *sanitize_local(Codegen *gen, const char *name) {
    CppBuf buf;
    size_t i;
    char *result;
    cpp_buf_init(&buf);
    for (i = 0; name != NULL && name[i] != '\0'; i++) {
        char c = name[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_') {
            cpp_buf_putn(&buf, &c, 1);
        } else {
            cpp_buf_puts(&buf, "_");
        }
    }
    if (buf.length == 0) cpp_buf_puts(&buf, "value");
    result = freya_arena_strndup(gen->arena, buf.data, buf.length);
    cpp_buf_free(&buf);
    return result;
}

char *cpp_declare_local(Codegen *gen, const char *name,
                        FreyaType *type, int cell) {
    CppLocal *local;
    if (gen->local_count == gen->local_capacity) {
        gen->local_capacity =
            gen->local_capacity == 0 ? 32 : gen->local_capacity * 2;
        gen->locals = (CppLocal *)realloc(
            gen->locals, gen->local_capacity * sizeof *gen->locals);
        if (gen->locals == NULL) {
            fputs("freya: out of memory\n", stderr);
            exit(2);
        }
    }
    local = &gen->locals[gen->local_count++];
    local->name = name;
    local->type = type;
    local->cell = cell;
    local->cpp = cpp_format(gen, "v_%s_%d",
                            sanitize_local(gen, name),
                            gen->local_counter++);
    return local->cpp;
}

CppLocal *cpp_lookup_local(Codegen *gen, const char *name) {
    size_t i = gen->local_count;
    while (i > 0) {
        i--;
        if (gen->locals[i].name != NULL &&
            strcmp(gen->locals[i].name, name) == 0) {
            return &gen->locals[i];
        }
    }
    return NULL;
}

int cpp_expr_is_name(Codegen *gen, FreyaExpr *expr, char **cpp_name,
                     int *cell) {
    CppLocal *local;
    if (expr == NULL || expr->kind != FREYA_EXPR_NAME) return 0;
    local = cpp_lookup_local(gen, expr->text);
    if (local == NULL) return 0;
    *cpp_name = local->cpp;
    *cell = local->cell;
    return 1;
}

void cpp_gen_block(Codegen *gen, FreyaVec *body) {
    size_t i;
    for (i = 0; i < body->count; i++) {
        cpp_gen_stmt(gen, *(FreyaStmt **)freya_vec_get(body, i));
    }
}

/* Builds the C++ lvalue for an assignment path. Index expressions
   are generated into temporaries in `index_temps` (parallel to
   steps, NULL for field steps) by the caller, in the order the
   VM evaluates them. */
typedef struct {
    int is_index;
    FreyaExpr *step;
} AssignStep;

static size_t collect_assign_steps(FreyaExpr *target,
                                   AssignStep *steps) {
    size_t count = 0;
    size_t i;
    while (target->kind == FREYA_EXPR_FIELD ||
           target->kind == FREYA_EXPR_INDEX) {
        steps[count].is_index = target->kind == FREYA_EXPR_INDEX;
        steps[count].step = target;
        count++;
        target = target->left;
    }
    for (i = 0; i < count / 2; i++) {
        AssignStep swap = steps[i];
        steps[i] = steps[count - 1 - i];
        steps[count - 1 - i] = swap;
    }
    return count;
}

static FreyaExpr *assign_root(FreyaExpr *target) {
    while (target->kind == FREYA_EXPR_FIELD ||
           target->kind == FREYA_EXPR_INDEX) {
        target = target->left;
    }
    return target;
}

static char *assign_lvalue(Codegen *gen, FreyaStmt *stmt,
                           AssignStep *steps, size_t count,
                           char **index_temps) {
    FreyaExpr *root = assign_root(stmt->target);
    CppLocal *local = cpp_lookup_local(gen, root->text);
    char *path;
    size_t i;
    if (local == NULL) {
        cpp_error(gen, stmt->span,
                  "C++ code generation does not support assignment "
                  "to '%s'",
                  root->text);
        return freya_arena_strdup(gen->arena, "0");
    }
    path = local->cell ? cpp_format(gen, "(*%s)", local->cpp)
                       : local->cpp;
    for (i = 0; i < count; i++) {
        FreyaExpr *step = steps[i].step;
        if (steps[i].is_index) {
            path = cpp_format(gen, "frt::array_index(%s, %s, %s)",
                              path, index_temps[i],
                              cpp_span(gen, step->span));
        } else if (step->text == NULL) {
            path = cpp_format(gen, "std::get<%zu>(%s)",
                              step->variant_index, path);
        } else {
            path = cpp_format(gen, "%s.f_%s", path, step->text);
        }
    }
    return path;
}

static void gen_assign(Codegen *gen, FreyaStmt *stmt) {
    AssignStep steps[64];
    char *index_temps[64];
    size_t count = collect_assign_steps(stmt->target, steps);
    size_t i;
    for (i = 0; i < count; i++) index_temps[i] = NULL;
    if (!stmt->is_compound) {
        /* The value first, then index expressions left to right,
           matching the VM. */
        char *value = cpp_gen_expr(gen, stmt->expr);
        char *temp = cpp_temp(gen, "assign_value");
        cpp_line(gen, "auto %s = %s;", temp, value);
        for (i = 0; i < count; i++) {
            if (steps[i].is_index) {
                char *index = cpp_gen_expr(gen, steps[i].step->right);
                index_temps[i] = cpp_temp(gen, "assign_index");
                cpp_line(gen, "auto %s = %s;", index_temps[i], index);
            }
        }
        cpp_line(gen, "%s = %s;",
                 assign_lvalue(gen, stmt, steps, count, index_temps),
                 temp);
        return;
    }
    /* Compound assignment: indexes once left to right, then the
       right side, then load, combine and store. */
    for (i = 0; i < count; i++) {
        if (steps[i].is_index) {
            char *index = cpp_gen_expr(gen, steps[i].step->right);
            index_temps[i] = cpp_temp(gen, "assign_index");
            cpp_line(gen, "auto %s = %s;", index_temps[i], index);
        }
    }
    {
        char *rhs = cpp_gen_expr(gen, stmt->expr);
        char *rhs_temp = cpp_temp(gen, "assign_rhs");
        char *path;
        char *combined;
        cpp_line(gen, "auto %s = %s;", rhs_temp, rhs);
        path = assign_lvalue(gen, stmt, steps, count, index_temps);
        combined = cpp_gen_binary(gen, stmt->op, stmt->target->type,
                                  stmt->expr->type, path, rhs_temp,
                                  stmt->span, stmt->resolved_name);
        cpp_line(gen, "%s = %s;", path, combined);
    }
}

static void gen_for(Codegen *gen, FreyaStmt *stmt) {
    size_t mark = cpp_scope_mark(gen);
    char *var_name = cpp_declare_local(gen, stmt->name,
                                       stmt->declared, 0);
    cpp_line(gen, "{");
    gen->indent++;
    cpp_line(gen, "%s %s{};", cpp_type(gen, stmt->declared),
             var_name);
    switch (stmt->iterable_kind) {
    case FREYA_ITERABLE_RANGE: {
        char *start;
        char *end;
        char *inclusive;
        if (stmt->expr->kind == FREYA_EXPR_RANGE) {
            start = cpp_gen_expr(gen, stmt->expr->left);
            {
                char *temp = cpp_temp(gen, "range_start");
                cpp_line(gen, "std::int64_t %s = %s;", temp, start);
                start = temp;
            }
            end = cpp_gen_expr(gen, stmt->expr->right);
            {
                char *temp = cpp_temp(gen, "range_end");
                cpp_line(gen, "std::int64_t %s = %s;", temp, end);
                end = temp;
            }
            inclusive = stmt->expr->inclusive ? "true" : "false";
        } else {
            char *range = cpp_gen_expr(gen, stmt->expr);
            char *temp = cpp_temp(gen, "range_value");
            cpp_line(gen, "frt::Range %s = %s;", temp, range);
            start = cpp_format(gen, "%s.start", temp);
            end = cpp_format(gen, "%s.end", temp);
            inclusive = cpp_format(gen, "%s.inclusive", temp);
        }
        cpp_line(gen,
                 "for (std::int64_t current = %s, done = 0; "
                 "!done && (%s ? current <= %s : current < %s); "
                 "done = (current == %s), "
                 "current += (current == %s ? 0 : 1)) {",
                 start, inclusive, end, end, end, end);
        gen->indent++;
        cpp_line(gen, "%s = current;", var_name);
        {
            size_t body_mark = cpp_scope_mark(gen);
            cpp_gen_block(gen, &stmt->body);
            cpp_scope_leave(gen, body_mark);
        }
        gen->indent--;
        cpp_line(gen, "}");
        break;
    }
    case FREYA_ITERABLE_ARRAY: {
        char *iterable;
        if (stmt->expr->type->kind == FREYA_TYPE_MAP) {
            char *value = cpp_gen_expr(gen, stmt->expr);
            iterable = cpp_format(gen, "%s.entries()", value);
        } else if (stmt->expr->type->kind == FREYA_TYPE_SET) {
            char *value = cpp_gen_expr(gen, stmt->expr);
            iterable = cpp_format(gen, "%s.elements()", value);
        } else {
            iterable = cpp_gen_expr(gen, stmt->expr);
        }
        char *array_temp = cpp_temp(gen, "for_array");
        char *length_temp = cpp_temp(gen, "for_length");
        char *index_temp = cpp_temp(gen, "for_index");
        cpp_line(gen, "auto %s = %s;", array_temp, iterable);
        cpp_line(gen, "std::int64_t %s = std::int64_t(%s.items->size());", length_temp,
                 array_temp);
        cpp_line(gen, "for (std::int64_t %s = 0; %s < %s; %s++) {",
                 index_temp, index_temp, length_temp, index_temp);
        gen->indent++;
        cpp_line(gen, "if (%s >= std::int64_t(%s.items->size())) break;", index_temp,
                 array_temp);
        cpp_line(gen, "%s = (*%s.items)[static_cast<std::size_t>(%s)];",
                 var_name, array_temp, index_temp);
        {
            size_t body_mark = cpp_scope_mark(gen);
            cpp_gen_block(gen, &stmt->body);
            cpp_scope_leave(gen, body_mark);
        }
        gen->indent--;
        cpp_line(gen, "}");
        break;
    }
    case FREYA_ITERABLE_USER: {
        char *state_name;
        int state_cell = 0;
        int named = cpp_expr_is_name(gen, stmt->expr, &state_name,
                                     &state_cell);
        char *state_temp = cpp_temp(gen, "for_state");
        int next_index = cpp_find_function(gen, stmt->resolved_name);
        if (!named) {
            char *state = cpp_gen_expr(gen, stmt->expr);
            cpp_line(gen, "auto %s = %s;", state_temp, state);
            state_name = state_temp;
        }
        cpp_line(gen, "for (;;) {");
        gen->indent++;
        {
            char *self_temp = cpp_temp(gen, "for_self");
            char *option_temp = cpp_temp(gen, "for_next");
            cpp_line(gen, "auto %s = %s%s;", self_temp,
                     state_cell ? "*" : "", state_name);
            cpp_line(gen, "auto %s = fn_%d(%s);", option_temp,
                     next_index, self_temp);
            cpp_line(gen, "%s%s = %s;", state_cell ? "*" : "",
                     state_name, self_temp);
            cpp_line(gen, "if (%s.tag == 1) break;", option_temp);
            cpp_line(gen, "%s = std::get<0>(%s.payload);", var_name,
                     option_temp);
        }
        {
            size_t body_mark = cpp_scope_mark(gen);
            cpp_gen_block(gen, &stmt->body);
            cpp_scope_leave(gen, body_mark);
        }
        gen->indent--;
        cpp_line(gen, "}");
        break;
    }
    default: {
        /* String, adapter, dyn and Iterator sources pull through
           the shared cursor. */
        char *iterable;
        if (stmt->iterable_kind == FREYA_ITERABLE_DYN) {
            stmt->expr->variant_index = stmt->dyn_slot;
        }
        iterable = cpp_gen_iterable(gen, stmt->expr, stmt->expr);
        char *iter_temp = cpp_temp(gen, "for_iter");
        cpp_line(gen, "auto %s = %s;", iter_temp, iterable);
        cpp_line(gen, "for (;;) {");
        gen->indent++;
        {
            char *option_temp = cpp_temp(gen, "for_next");
            cpp_line(gen, "auto %s = %s.next(%s);", option_temp,
                     iter_temp, cpp_span(gen, stmt->span));
            cpp_line(gen, "if (!%s.has_value()) break;", option_temp);
            cpp_line(gen, "%s = std::move(*%s);", var_name,
                     option_temp);
        }
        {
            size_t body_mark = cpp_scope_mark(gen);
            cpp_gen_block(gen, &stmt->body);
            cpp_scope_leave(gen, body_mark);
        }
        gen->indent--;
        cpp_line(gen, "}");
        break;
    }
    }
    gen->indent--;
    cpp_line(gen, "}");
    cpp_scope_leave(gen, mark);
}

void cpp_gen_stmt(Codegen *gen, FreyaStmt *stmt) {
    size_t i;
    switch (stmt->kind) {
    case FREYA_STMT_LET:
    case FREYA_STMT_VAR: {
        if (stmt->bindings.count > 0) {
            char *value = cpp_gen_expr(gen, stmt->expr);
            char *temp = cpp_temp(gen, "destructured");
            cpp_line(gen, "auto %s = %s;", temp, value);
            for (i = 0; i < stmt->bindings.count; i++) {
                FreyaBinding *binding = (FreyaBinding *)freya_vec_get(
                    &stmt->bindings, i);
                char *cpp_name;
                if (binding->name == NULL) continue;
                cpp_name = cpp_declare_local(
                    gen, binding->name, binding->type,
                    stmt->kind == FREYA_STMT_VAR &&
                        binding->is_captured);
                if (stmt->kind == FREYA_STMT_VAR &&
                    binding->is_captured) {
                    cpp_line(gen,
                             "auto %s = std::make_shared<%s>("
                             "std::get<%zu>(%s));",
                             cpp_name, cpp_type(gen, binding->type),
                             i, temp);
                } else {
                    cpp_line(gen, "%s %s = std::get<%zu>(%s);",
                             cpp_type(gen, binding->type), cpp_name,
                             i, temp);
                }
            }
            break;
        }
        if (stmt->kind == FREYA_STMT_VAR &&
            stmt->expr->kind == FREYA_EXPR_LAMBDA &&
            stmt->is_captured) {
            /* Recursive closure: the cell exists before the lambda
               captures it. */
            char *cpp_name = cpp_declare_local(gen, stmt->name,
                                               stmt->declared, 1);
            char *value;
            cpp_line(gen, "auto %s = std::make_shared<%s>();",
                     cpp_name, cpp_type(gen, stmt->declared));
            value = cpp_gen_expr(gen, stmt->expr);
            cpp_line(gen, "*%s = %s;", cpp_name, value);
            break;
        }
        {
            char *value = cpp_gen_expr(gen, stmt->expr);
            int cell = stmt->kind == FREYA_STMT_VAR &&
                       stmt->is_captured;
            char *cpp_name = cpp_declare_local(gen, stmt->name,
                                               stmt->declared, cell);
            if (cell) {
                cpp_line(gen, "auto %s = std::make_shared<%s>(%s);",
                         cpp_name, cpp_type(gen, stmt->declared),
                         value);
            } else {
                cpp_line(gen, "%s %s = %s;",
                         cpp_type(gen, stmt->declared), cpp_name,
                         value);
            }
        }
        break;
    }
    case FREYA_STMT_ASSIGN:
        gen_assign(gen, stmt);
        break;
    case FREYA_STMT_EXPR: {
        char *value = cpp_gen_expr(gen, stmt->expr);
        if (stmt->expr->type != NULL &&
            stmt->expr->type->kind == FREYA_TYPE_VOID) {
            cpp_line(gen, "%s;", value);
        } else {
            cpp_line(gen, "(void)(%s);", value);
        }
        break;
    }
    case FREYA_STMT_IF: {
        size_t open_else = 0;
        for (i = 0; i < stmt->branches.count; i++) {
            FreyaBranch *branch =
                (FreyaBranch *)freya_vec_get(&stmt->branches, i);
            size_t mark = cpp_scope_mark(gen);
            if (branch->condition != NULL) {
                char *condition =
                    cpp_gen_expr(gen, branch->condition);
                cpp_line(gen, "if (%s) {", condition);
                gen->indent++;
                cpp_gen_block(gen, &branch->body);
                gen->indent--;
                if (i + 1 < stmt->branches.count) {
                    cpp_line(gen, "} else {");
                    gen->indent++;
                    open_else++;
                } else {
                    cpp_line(gen, "}");
                }
            } else {
                cpp_gen_block(gen, &branch->body);
            }
            cpp_scope_leave(gen, mark);
        }
        while (open_else > 0) {
            gen->indent--;
            cpp_line(gen, "}");
            open_else--;
        }
        break;
    }
    case FREYA_STMT_WHILE: {
        cpp_line(gen, "while (true) {");
        gen->indent++;
        {
            char *condition = cpp_gen_expr(gen, stmt->expr);
            cpp_line(gen, "if (!(%s)) break;", condition);
        }
        {
            size_t mark = cpp_scope_mark(gen);
            cpp_gen_block(gen, &stmt->body);
            cpp_scope_leave(gen, mark);
        }
        gen->indent--;
        cpp_line(gen, "}");
        break;
    }
    case FREYA_STMT_FOR:
        gen_for(gen, stmt);
        break;
    case FREYA_STMT_BREAK:
        cpp_line(gen, "break;");
        break;
    case FREYA_STMT_CONTINUE:
        cpp_line(gen, "continue;");
        break;
    case FREYA_STMT_RETURN: {
        FreyaFunction *function = gen->current_function;
        if (function->is_generator) {
            cpp_line(gen, "co_return;");
        } else if (function->is_async) {
            if (stmt->expr == NULL) {
                cpp_line(gen, "co_return frt::Unit{};");
            } else {
                char *value = cpp_gen_expr(gen, stmt->expr);
                cpp_line(gen, "co_return %s;", value);
            }
        } else if (stmt->expr == NULL) {
            cpp_line(gen, "return;");
        } else {
            char *value = cpp_gen_expr(gen, stmt->expr);
            cpp_line(gen, "return %s;", value);
        }
        break;
    }
    case FREYA_STMT_MATCH: {
        char *scrutinee = cpp_gen_expr(gen, stmt->expr);
        char *temp = cpp_temp(gen, "match_value");
        cpp_line(gen, "auto %s = %s;", temp, scrutinee);
        cpp_gen_match_arms(gen, temp, stmt->expr->type, &stmt->arms,
                           NULL, NULL, stmt->span);
        break;
    }
    case FREYA_STMT_YIELD: {
        char *value = cpp_gen_expr(gen, stmt->expr);
        cpp_line(gen, "co_yield %s;", value);
        break;
    }
    case FREYA_STMT_DEFER: {
        char *value = cpp_gen_expr(gen, stmt->expr);
        char *fn_temp = cpp_temp(gen, "defer_fn");
        char *guard = cpp_temp(gen, "defer_guard");
        cpp_line(gen, "auto %s = %s;", fn_temp, value);
        cpp_line(gen,
                 "frt::Defer %s{[%s]() mutable { %s(); }};",
                 guard, fn_temp, fn_temp);
        break;
    }
    case FREYA_STMT_USING: {
        size_t mark = cpp_scope_mark(gen);
        char *value;
        char *cpp_name;
        char *close_value;
        char *fn_temp;
        char *guard;
        cpp_line(gen, "{");
        gen->indent++;
        value = cpp_gen_expr(gen, stmt->expr);
        cpp_name = cpp_declare_local(gen, stmt->name, stmt->declared,
                                     stmt->is_captured);
        if (stmt->is_captured) {
            cpp_line(gen, "auto %s = std::make_shared<%s>(%s);",
                     cpp_name, cpp_type(gen, stmt->declared), value);
        } else {
            cpp_line(gen, "%s %s = %s;",
                     cpp_type(gen, stmt->declared), cpp_name, value);
        }
        close_value = cpp_gen_expr(gen, stmt->target);
        fn_temp = cpp_temp(gen, "using_close");
        guard = cpp_temp(gen, "using_guard");
        cpp_line(gen, "auto %s = %s;", fn_temp, close_value);
        cpp_line(gen,
                 "frt::Defer %s{[%s]() mutable { %s(); }};",
                 guard, fn_temp, fn_temp);
        cpp_gen_block(gen, &stmt->body);
        gen->indent--;
        cpp_line(gen, "}");
        cpp_scope_leave(gen, mark);
        break;
    }
    case FREYA_STMT_MACRO_CALL:
        cpp_error(gen, stmt->span,
                  "C++ code generation does not support the "
                  "unexpanded macro call '%s'",
                  stmt->name != NULL ? stmt->name : "?");
        break;
    }
}
