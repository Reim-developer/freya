#include "codegen/internal.h"

/* Statement lowering and scopes. Blocks map to C++ blocks, so
   deferred cleanups (RAII guards) run in last-registered-first
   order on every exit path, including break, continue, return,
   runtime errors and exit. */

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
                        FreyaIrType *type, int cell) {
    CppLocal *local;
    if (gen->local_count == gen->local_capacity) {
        gen->local_capacity =
            gen->local_capacity == 0 ? 32 : gen->local_capacity * 2;
        gen->locals = (CppLocal *)realloc(
            gen->locals, gen->local_capacity * sizeof *gen->locals);
        if (gen->locals == NULL) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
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

int cpp_expr_is_name(Codegen *gen, FreyaIrExpr *expr, char **cpp_name,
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
        FreyaIrStmt *stmt = *(FreyaIrStmt **)freya_vec_get(body, i);
        /* Expression lowering emits named temporaries as
           statements. Scope them to the statement that created
           them: a temporary left in the enclosing block keeps
           naming its value until block exit, rooting a
           generator or future the program already dropped and
           delaying its deferred cleanups past the point the
           VM runs them. Declarations scope their initializer
           temporaries themselves (the declared name must
           outlive them), and a defer guard must outlive the
           statement that registers it. */
        int scoped = stmt->kind != FREYA_STMT_VAR &&
                     stmt->kind != FREYA_STMT_DEFER;
        if (scoped) cpp_block_begin(gen, "{");
        cpp_gen_stmt(gen, stmt);
        if (scoped) cpp_block_end(gen);
        /* A generator dropped by this statement (assignment,
           scope exit, consuming method) parks its cleanup
           outcome; surface it before the next statement, as
           the VM finalizer drain does between instructions.
           Return, break, and continue surface it at the
           enclosing block or function exit instead. */
        if (stmt->kind != FREYA_STMT_RETURN &&
            stmt->kind != FREYA_STMT_BREAK &&
            stmt->kind != FREYA_STMT_CONTINUE) {
            cpp_expr_stmt(gen, "frt::check_pending_cleanup()");
        }
    }
}

/* Builds the C++ lvalue for an assignment path. Index expressions
   are generated into temporaries in `index_temps` (parallel to
   steps, NULL for field steps) by the caller, in the order the
   VM evaluates them. */
typedef struct {
    int is_index;
    FreyaIrExpr *step;
} AssignStep;

static size_t collect_assign_steps(FreyaIrExpr *target,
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

static FreyaIrExpr *assign_root(FreyaIrExpr *target) {
    while (target->kind == FREYA_EXPR_FIELD ||
           target->kind == FREYA_EXPR_INDEX) {
        target = target->left;
    }
    return target;
}

static char *assign_lvalue(Codegen *gen, FreyaIrStmt *stmt,
                           AssignStep *steps, size_t count,
                           char **index_temps) {
    FreyaIrExpr *root = assign_root(stmt->target);
    CppLocal *local = cpp_lookup_local(gen, root->text);
    char *path;
    size_t i;
    if (local == NULL) {
        cpp_error(gen, stmt->span, FREYA_DIAG_CODEGEN_UNSUPPORTED,
                  "C++ code generation does not support assignment "
                  "to '%s'",
                  root->text);
        return freya_arena_strdup(gen->arena, "0");
    }
    path = local->cell ? cpp_format(gen, "(*%s)", local->cpp)
                       : local->cpp;
    for (i = 0; i < count; i++) {
        FreyaIrExpr *step = steps[i].step;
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

static void gen_assign(Codegen *gen, FreyaIrStmt *stmt) {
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
        cpp_decl(gen, "auto", temp, value);
        cpp_emit_frame_slot(gen, temp, stmt->expr->type);
        for (i = 0; i < count; i++) {
            if (steps[i].is_index) {
                char *index = cpp_gen_expr(gen, steps[i].step->right);
                index_temps[i] = cpp_temp(gen, "assign_index");
                cpp_decl(gen, "auto", index_temps[i], index);
            }
        }
        cpp_assign(gen, assign_lvalue(gen, stmt, steps, count, index_temps),
                 temp);
        return;
    }
    /* Compound assignment: indexes once left to right, then the
       right side, then load, combine and store. */
    for (i = 0; i < count; i++) {
        if (steps[i].is_index) {
            char *index = cpp_gen_expr(gen, steps[i].step->right);
            index_temps[i] = cpp_temp(gen, "assign_index");
            cpp_decl(gen, "auto", index_temps[i], index);
        }
    }
    {
        char *rhs = cpp_gen_expr(gen, stmt->expr);
        char *rhs_temp = cpp_temp(gen, "assign_rhs");
        char *path;
        char *combined;
        cpp_decl(gen, "auto", rhs_temp, rhs);
        cpp_emit_frame_slot(gen, rhs_temp, stmt->expr->type);
        path = assign_lvalue(gen, stmt, steps, count, index_temps);
        if (stmt->op == FREYA_OP_ADD &&
            stmt->resolved_name == NULL &&
            stmt->trait_name == NULL &&
            stmt->target->type != NULL &&
            stmt->target->type->kind == FREYA_TYPE_STRING &&
            stmt->expr->type != NULL &&
            (stmt->expr->type->kind == FREYA_TYPE_STRING ||
             stmt->expr->type->kind == FREYA_TYPE_CHAR)) {
            /* s += chunk: grow the target in place. (Plain
               s = s + chunk is not rewritten: it loads s
               before the right side runs, so a right side
               that mutates s through a capture must not be
               appended onto the mutated value.) The right
               side is already in rhs_temp, so self-append and
               a right side that mutated the target through a
               capture keep the snapshot the copy path gave;
               path is re-evaluated only as an lvalue (index
               expressions already ran into temporaries). */
            cpp_expr_stmtf(gen, "frt::append_in_place(%s, %s)",
                           path, rhs_temp);
            return;
        }
        combined = cpp_gen_binary(gen, stmt->op, stmt->target->type,
                                  stmt->expr->type, path, rhs_temp,
                                  stmt->span, stmt->resolved_name);
        cpp_assign(gen, path, combined);
    }
}

static void gen_for(Codegen *gen, FreyaIrStmt *stmt) {
    size_t mark = cpp_scope_mark(gen);
    char *var_name = cpp_declare_local(gen, stmt->name,
                                       stmt->declared, 0);
    cpp_block_begin(gen, "{");
    cpp_decl_value(gen, cpp_type(gen, stmt->declared), var_name);
    cpp_emit_frame_slot(gen, var_name, stmt->declared);
    switch (stmt->iterable_kind) {
    case FREYA_ITERABLE_RANGE: {
        char *start;
        char *end;
        char *inclusive;
        if (stmt->expr->kind == FREYA_EXPR_RANGE) {
            start = cpp_gen_expr(gen, stmt->expr->left);
            {
                char *temp = cpp_temp(gen, "range_start");
                cpp_expr_stmtf(gen, "std::int64_t %s = %s", temp, start);
                start = temp;
            }
            end = cpp_gen_expr(gen, stmt->expr->right);
            {
                char *temp = cpp_temp(gen, "range_end");
                cpp_expr_stmtf(gen, "std::int64_t %s = %s", temp, end);
                end = temp;
            }
            inclusive = stmt->expr->inclusive ? "true" : "false";
        } else {
            char *range = cpp_gen_expr(gen, stmt->expr);
            char *temp = cpp_temp(gen, "range_value");
            cpp_expr_stmtf(gen, "frt::Range %s = %s", temp, range);
            start = cpp_format(gen, "%s.start", temp);
            end = cpp_format(gen, "%s.end", temp);
            inclusive = cpp_format(gen, "%s.inclusive", temp);
        }
        cpp_block_begin(gen,
                 "for (std::int64_t current = %s, done = 0; "
                 "!done && (%s ? current <= %s : current < %s); "
                 "done = (current == %s), "
                 "current += (current == %s ? 0 : 1)) {",
                 start, inclusive, end, end, end, end);
        cpp_expr_stmt(gen, "frt::cycle_safepoint()");
        cpp_assign(gen, var_name, "current");
        {
            size_t body_mark = cpp_scope_mark(gen);
            cpp_gen_block(gen, &stmt->body);
            cpp_scope_leave(gen, body_mark);
        }
        cpp_block_end(gen);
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
        cpp_decl(gen, "auto", array_temp, iterable);
        cpp_emit_frame_slot(gen, array_temp, NULL);
        cpp_expr_stmtf(gen, "std::int64_t %s = std::int64_t(%s.items->size())", length_temp, array_temp);
        cpp_block_begin(gen, "for (std::int64_t %s = 0; %s < %s; %s++) {",
                 index_temp, index_temp, length_temp, index_temp);
        cpp_expr_stmt(gen, "frt::cycle_safepoint()");
        cpp_expr_stmtf(gen, "if (%s >= std::int64_t(%s.items->size())) break", index_temp, array_temp);
        cpp_assignf(gen, var_name, "(*%s.items)[static_cast<std::size_t>(%s)]", array_temp, index_temp);
        {
            size_t body_mark = cpp_scope_mark(gen);
            cpp_gen_block(gen, &stmt->body);
            cpp_scope_leave(gen, body_mark);
        }
        cpp_block_end(gen);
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
            cpp_decl(gen, "auto", state_temp, state);
            cpp_emit_frame_slot(gen, state_temp, stmt->expr->type);
            state_name = state_temp;
        }
        cpp_block_begin(gen, "for (;;) {");
        {
            char *self_temp = cpp_temp(gen, "for_self");
            char *option_temp = cpp_temp(gen, "for_next");
            cpp_expr_stmtf(gen, "auto %s = %s%s", self_temp, state_cell ? "*" : "", state_name);
            cpp_expr_stmtf(gen, "auto %s = fn_%d(%s)", option_temp, next_index, self_temp);
            cpp_assign(gen, cpp_format(gen, "%s%s", state_cell ? "*" : "", state_name), self_temp);
            cpp_expr_stmtf(gen, "if (%s.tag == 1) break", option_temp);
            cpp_assignf(gen, var_name, "std::get<0>(%s.payload)", option_temp);
        }
        {
            size_t body_mark = cpp_scope_mark(gen);
            cpp_gen_block(gen, &stmt->body);
            cpp_scope_leave(gen, body_mark);
        }
        cpp_block_end(gen);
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
        cpp_decl(gen, "auto", iter_temp, iterable);
        cpp_emit_frame_slot(gen, iter_temp, NULL);
        cpp_block_begin(gen, "for (;;) {");
        {
            char *option_temp = cpp_temp(gen, "for_next");
            cpp_expr_stmt(gen, "frt::cycle_safepoint()");
            cpp_expr_stmtf(gen, "auto %s = %s.next(%s)", option_temp, iter_temp, cpp_span(gen, stmt->span));
            cpp_expr_stmtf(gen, "if (!%s.has_value()) break", option_temp);
            cpp_assignf(gen, var_name, "std::move(*%s)", option_temp);
        }
        {
            size_t body_mark = cpp_scope_mark(gen);
            cpp_gen_block(gen, &stmt->body);
            cpp_scope_leave(gen, body_mark);
        }
        cpp_block_end(gen);
        break;
    }
    }
    cpp_block_end(gen);
    cpp_scope_leave(gen, mark);
}

/* Generates an initializer expression into a captured prelude
   so the declaration can be emitted first and the initializer
   temporaries scoped to a block after it. The declared name is
   not in scope while the initializer generates, so a
   same-named outer local still resolves in the initializer. */
static char *gen_initializer(Codegen *gen, FreyaIrExpr *expr,
                             char **prelude) {
    char *value;
    gen->indent++;
    cpp_push_buffer(gen);
    value = cpp_gen_expr(gen, expr);
    *prelude = cpp_pop_buffer(gen);
    gen->indent--;
    return value;
}

static void emit_initializer_block(Codegen *gen,
                                   const char *prelude) {
    cpp_block_begin(gen, "{");
    if (prelude[0] != '\0') cpp_emit(gen, "%s", prelude);
}

void cpp_gen_stmt(Codegen *gen, FreyaIrStmt *stmt) {
    size_t i;
    switch (stmt->kind) {
    case FREYA_STMT_VAR: {
        if (stmt->bindings.count > 0) {
            char *prelude;
            char *value = gen_initializer(gen, stmt->expr, &prelude);
            char *temp = cpp_temp(gen, "destructured");
            char **names = (char **)calloc(stmt->bindings.count,
                                           sizeof *names);
            int *cells = (int *)calloc(stmt->bindings.count,
                                       sizeof *cells);
            if (names == NULL || cells == NULL) {
                fputs("freya: error[E1008]: out of memory\n", stderr);
                exit(2);
            }
            for (i = 0; i < stmt->bindings.count; i++) {
                FreyaIrBinding *binding = (FreyaIrBinding *)freya_vec_get(
                    &stmt->bindings, i);
                if (binding->name == NULL) continue;
                cells[i] = stmt->is_mutable &&
                           binding->is_captured;
                names[i] = cpp_declare_local(gen, binding->name,
                                             binding->type,
                                             cells[i]);
                if (cells[i]) {
                    cpp_expr_stmtf(gen, "auto %s = frt::make_shared_node<%s>()", names[i], cpp_type(gen, binding->type));
                    cpp_emit_frame_slot(gen, names[i], NULL);
                } else {
                    cpp_decl_value(gen, cpp_type(gen, binding->type),
                                   names[i]);
                    cpp_emit_frame_slot(gen, names[i],
                                        binding->type);
                }
            }
            emit_initializer_block(gen, prelude);
            cpp_decl(gen, "auto", temp, value);
            cpp_emit_frame_slot(gen, temp, stmt->expr->type);
            for (i = 0; i < stmt->bindings.count; i++) {
                if (names[i] == NULL) continue;
                cpp_assignf(gen,
                            cells[i] ? cpp_format(gen, "*%s", names[i])
                                     : names[i],
                            "std::get<%zu>(%s)", i, temp);
            }
            cpp_block_end(gen);
            free(names);
            free(cells);
            break;
        }
        if (stmt->is_mutable &&
            stmt->expr->kind == FREYA_EXPR_LAMBDA &&
            stmt->is_captured) {
            /* Recursive closure: the cell exists before the lambda
               captures it. */
            char *cpp_name = cpp_declare_local(gen, stmt->name,
                                               stmt->declared, 1);
            char *value;
            cpp_expr_stmtf(gen, "auto %s = frt::make_shared_node<%s>()", cpp_name, cpp_type(gen, stmt->declared));
            cpp_emit_frame_slot(gen, cpp_name, NULL);
            cpp_block_begin(gen, "{");
            value = cpp_gen_expr(gen, stmt->expr);
            cpp_assign(gen, cpp_format(gen, "*%s", cpp_name), value);
            cpp_block_end(gen);
            break;
        }
        {
            char *prelude;
            char *value = gen_initializer(gen, stmt->expr, &prelude);
            int cell = stmt->is_mutable && stmt->is_captured;
            char *cpp_name = cpp_declare_local(gen, stmt->name,
                                               stmt->declared, cell);
            if (cell) {
                cpp_expr_stmtf(gen, "auto %s = frt::make_shared_node<%s>()", cpp_name, cpp_type(gen, stmt->declared));
                cpp_emit_frame_slot(gen, cpp_name, NULL);
            } else {
                cpp_decl_value(gen, cpp_type(gen, stmt->declared),
                               cpp_name);
                cpp_emit_frame_slot(gen, cpp_name, stmt->declared);
            }
            emit_initializer_block(gen, prelude);
            cpp_assign(gen,
                       cell ? cpp_format(gen, "*%s", cpp_name)
                            : cpp_name,
                       value);
            cpp_block_end(gen);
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
            cpp_expr_stmt(gen, value);
        } else {
            cpp_expr_stmtf(gen, "(void)(%s)", value);
        }
        break;
    }
    case FREYA_STMT_IF: {
        size_t open_else = 0;
        for (i = 0; i < stmt->branches.count; i++) {
            FreyaIrBranch *branch =
                (FreyaIrBranch *)freya_vec_get(&stmt->branches, i);
            size_t mark = cpp_scope_mark(gen);
            if (branch->condition != NULL) {
                char *condition =
                    cpp_gen_expr(gen, branch->condition);
                cpp_block_begin(gen, "if (%s) {", condition);
                cpp_gen_block(gen, &branch->body);
                gen->indent--;
                if (i + 1 < stmt->branches.count) {
                    cpp_block_begin(gen, "} else {");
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
            cpp_block_end(gen);
            open_else--;
        }
        break;
    }
    case FREYA_STMT_WHILE: {
        cpp_block_begin(gen, "while (true) {");
        cpp_expr_stmt(gen, "frt::cycle_safepoint()");
        {
            char *condition = cpp_gen_expr(gen, stmt->expr);
            cpp_expr_stmtf(gen, "if (!(%s)) break", condition);
        }
        {
            size_t mark = cpp_scope_mark(gen);
            cpp_gen_block(gen, &stmt->body);
            cpp_scope_leave(gen, mark);
        }
        cpp_block_end(gen);
        break;
    }
    case FREYA_STMT_FOR:
        gen_for(gen, stmt);
        break;
    case FREYA_STMT_BREAK:
        cpp_break_stmt(gen);
        break;
    case FREYA_STMT_CONTINUE:
        cpp_continue_stmt(gen);
        break;
    case FREYA_STMT_RETURN: {
        FreyaIrFunction *function = gen->current_function;
        if (function->is_generator) {
            cpp_expr_stmt(gen, "co_return");
        } else if (function->is_async) {
            if (stmt->expr == NULL) {
                cpp_expr_stmtf(gen, "co_return frt::Unit{}");
            } else {
                char *value = cpp_gen_expr(gen, stmt->expr);
                char *temp = cpp_temp(gen, "return_value");
                cpp_decl(gen, "auto", temp, value);
                cpp_expr_stmt(gen, "frt::check_pending_cleanup()");
                cpp_expr_stmtf(gen, "co_return %s", temp);
            }
        } else if (stmt->expr == NULL) {
            cpp_return(gen, NULL);
        } else {
            char *value = cpp_gen_expr(gen, stmt->expr);
            char *temp = cpp_temp(gen, "return_value");
            cpp_decl(gen, "auto", temp, value);
            cpp_expr_stmt(gen, "frt::check_pending_cleanup()");
            cpp_return(gen, temp);
        }
        break;
    }
    case FREYA_STMT_MATCH: {
        char *scrutinee = cpp_gen_expr(gen, stmt->expr);
        char *temp = cpp_temp(gen, "match_value");
        cpp_decl(gen, "auto", temp, scrutinee);
        cpp_emit_frame_slot(gen, temp, stmt->expr->type);
        cpp_gen_match_arms(gen, temp, stmt->expr->type, &stmt->arms,
                           NULL, NULL, stmt->span);
        break;
    }
    case FREYA_STMT_YIELD: {
        char *value = cpp_gen_expr(gen, stmt->expr);
        char *temp = cpp_temp(gen, "yield_value");
        cpp_decl(gen, "auto", temp, value);
        cpp_expr_stmt(gen, "frt::check_pending_cleanup()");
        cpp_expr_stmtf(gen, "co_yield %s", temp);
        break;
    }
    case FREYA_STMT_DEFER: {
        char *value = cpp_gen_expr(gen, stmt->expr);
        char *fn_temp = cpp_temp(gen, "defer_fn");
        char *guard = cpp_temp(gen, "defer_guard");
        cpp_decl(gen, "auto", fn_temp, value);
        cpp_line(gen, "frt::Defer %s{std::move(%s)};", guard,
                 fn_temp);
        cpp_emit_frame_slot(gen, guard, NULL);
        break;
    }
    case FREYA_STMT_USING: {
        size_t mark = cpp_scope_mark(gen);
        char *value;
        char *cpp_name;
        char *close_value;
        char *fn_temp;
        char *guard;
        cpp_block_begin(gen, "{");
        value = cpp_gen_expr(gen, stmt->expr);
        cpp_name = cpp_declare_local(gen, stmt->name, stmt->declared,
                                     stmt->is_captured);
        if (stmt->is_captured) {
            cpp_expr_stmtf(gen, "auto %s = frt::make_shared_node<%s>(%s)", cpp_name, cpp_type(gen, stmt->declared), value);
            cpp_emit_frame_slot(gen, cpp_name, NULL);
        } else {
            cpp_decl(gen, cpp_type(gen, stmt->declared), cpp_name, value);
            cpp_emit_frame_slot(gen, cpp_name, stmt->declared);
        }
        close_value = cpp_gen_expr(gen, stmt->target);
        fn_temp = cpp_temp(gen, "using_close");
        guard = cpp_temp(gen, "using_guard");
        cpp_decl(gen, "auto", fn_temp, close_value);
        cpp_line(gen, "frt::Defer %s{std::move(%s)};", guard,
                 fn_temp);
        cpp_emit_frame_slot(gen, guard, NULL);
        cpp_gen_block(gen, &stmt->body);
        cpp_block_end(gen);
        cpp_scope_leave(gen, mark);
        break;
    }
    case FREYA_STMT_SELECT: {
        /* Build the runtime select state evaluating every
           case operand once in source order, run it (blocking
           on this thread, or suspending the task inside an
           async function), then dispatch on the chosen index
           with the binding declared in its arm only. */
        size_t mark = cpp_scope_mark(gen);
        char *state = cpp_temp(gen, "select_state");
        char *chosen = cpp_temp(gen, "select_chosen");
        size_t arm_index;
        cpp_block_begin(gen, "{");
        cpp_expr_stmtf(gen, "auto %s = frt::make_select_state(%s)",
                       state, cpp_span(gen, stmt->span));
        cpp_emit_frame_slot(gen, state, NULL);
        for (arm_index = 0;
                 arm_index < stmt->select_arms.count;
                 arm_index++) {
            FreyaIrSelectArm *arm =
                (FreyaIrSelectArm *)freya_vec_get(
                    &stmt->select_arms, arm_index);
            if (arm->kind == FREYA_SELECT_RECV) {
                char *channel = cpp_gen_operand(gen, arm->channel);
                cpp_expr_stmtf(gen,
                               "frt::select_add_recv(%s, %s)",
                               state, channel);
            } else if (arm->kind == FREYA_SELECT_SEND) {
                char *channel = cpp_gen_operand(gen, arm->channel);
                char *value = cpp_gen_operand(gen, arm->value);
                char *ctx = cpp_temp(gen, "copy_ctx");
                int index;
                cpp_demand_deepcopy(gen, arm->value->type);
                index = cpp_type_list_index(&gen->deepcopy_types,
                                            arm->value->type);
                cpp_expr_stmtf(gen, "frt::DeepCopy %s", ctx);
                cpp_expr_stmtf(
                    gen,
                    "frt::select_add_send(%s, %s, "
                    "copy_%d(%s, %s, %s))",
                    state, channel, index, value, ctx,
                    cpp_span(gen, arm->span));
            } else if (arm->kind == FREYA_SELECT_AFTER) {
                char *duration = cpp_gen_operand(gen, arm->value);
                cpp_expr_stmtf(
                    gen, "frt::select_add_after(%s, %s, %s)",
                    state, duration, cpp_span(gen, arm->span));
            } else {
                cpp_expr_stmtf(gen, "frt::select_add_default(%s)",
                               state);
            }
        }
        if (gen->current_function != NULL &&
            gen->current_function->is_async) {
            cpp_expr_stmtf(
                gen,
                "std::int64_t %s = co_await frt::await_future("
                "frt::select_async(%s, %s), %s)",
                chosen, state, cpp_span(gen, stmt->span),
                cpp_span(gen, stmt->span));
        } else {
            cpp_expr_stmtf(
                gen, "std::int64_t %s = frt::select_run(%s, %s)",
                chosen, state, cpp_span(gen, stmt->span));
        }
        for (arm_index = 0;
                 arm_index < stmt->select_arms.count;
                 arm_index++) {
            FreyaIrSelectArm *arm =
                (FreyaIrSelectArm *)freya_vec_get(
                    &stmt->select_arms, arm_index);
            size_t arm_mark = cpp_scope_mark(gen);
            cpp_block_begin(gen, "if (%s == %zu) {", chosen, arm_index);
            if (arm->binding != NULL) {
                char *cpp_name = cpp_declare_local(
                    gen, arm->binding, arm->binding_type, 0);
                if (arm->kind == FREYA_SELECT_RECV) {
                    char *temp = cpp_temp(gen, "select_value");
                    FreyaIrType *elem =
                        arm->channel->type->elem;
                    cpp_expr_stmtf(
                        gen,
                        "auto %s = std::any_cast<"
                        "std::optional<%s>>(%s->result)",
                        temp, cpp_type(gen, elem), state);
                    cpp_decl(
                        gen, cpp_type(gen, arm->binding_type),
                        cpp_name,
                        cpp_option_from_optional(
                            gen, arm->binding_type, temp));
                } else {
                    cpp_expr_stmtf(
                        gen,
                        "bool %s = std::any_cast<bool>(%s->result)",
                        cpp_name, state);
                }
                cpp_emit_frame_slot(gen, cpp_name,
                                    arm->binding_type);
            }
            cpp_gen_block(gen, &arm->body);
            cpp_block_end(gen);
            cpp_scope_leave(gen, arm_mark);
        }
        cpp_block_end(gen);
        cpp_scope_leave(gen, mark);
        break;
    }
    case FREYA_STMT_MACRO_CALL:
        cpp_error(gen, stmt->span, FREYA_DIAG_CODEGEN_UNSUPPORTED,
                  "C++ code generation does not support the "
                  "unexpanded macro call '%s'",
                  stmt->name != NULL ? stmt->name : "?");
        break;
    }
}
