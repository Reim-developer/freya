#include "codegen/internal.h"

/* Type-directed cycle traces, the qmltc-style half of the
   collector: every reachable struct, enum, and dyn type gets a
   trace_value overload that enumerates each shared reference
   it holds exactly once. The runtime templates trace the
   container and closure shapes; these overloads, found by
   argument-dependent lookup from inside frt, trace the user
   shapes. Exact-once is the collector invariant: an edge
   counted twice or missed makes a live value look like cyclic
   garbage or a cycle look rooted. */

void cpp_emit_trace_declarations(Codegen *gen) {
    size_t i;
    cpp_comment(gen, "Cycle traces: one overload per reachable "
                     "type, enumerating");
    cpp_comment(gen, "each shared reference exactly once.");
    cpp_expr_stmt(gen, "using frt::trace_value");
    for (i = 0; i < gen->program->structs.count; i++) {
        if (gen->struct_reachable[i]) {
            cpp_line(gen,
                     "void trace_value(const st_%zu&, "
                     "frt::CycleVisitor&);",
                     i);
        }
    }
    for (i = 0; i < gen->program->enums.count; i++) {
        if (gen->enum_reachable[i]) {
            cpp_line(gen,
                     "void trace_value(const en_%zu&, "
                     "frt::CycleVisitor&);",
                     i);
        }
    }
    for (i = 0; i < gen->dyn_count; i++) {
        cpp_line(gen,
                 "void trace_value(const dyn_%zu&, "
                 "frt::CycleVisitor&);",
                 i);
    }
}

void cpp_emit_trace_definitions(Codegen *gen) {
    size_t i;
    size_t f;
    for (i = 0; i < gen->program->structs.count; i++) {
        FreyaIrStructDecl *decl;
        if (!gen->struct_reachable[i]) continue;
        decl = cpp_struct_at(gen, (int)i);
        cpp_block_begin(gen,
                        "inline void trace_value(const st_%zu& "
                        "value, frt::CycleVisitor& visitor) {",
                        i);
        if (decl->fields.count == 0) {
            cpp_line(gen, "(void)value;");
            cpp_line(gen, "(void)visitor;");
        }
        for (f = 0; f < decl->fields.count; f++) {
            FreyaIrStructField *field = (FreyaIrStructField *)
                freya_vec_get(&decl->fields, f);
            cpp_line(gen, "trace_value(value.f_%s, visitor);",
                     field->name);
        }
        cpp_block_end(gen);
    }
    for (i = 0; i < gen->program->enums.count; i++) {
        if (!gen->enum_reachable[i]) continue;
        cpp_block_begin(gen,
                        "inline void trace_value(const en_%zu& "
                        "value, frt::CycleVisitor& visitor) {",
                        i);
        cpp_line(gen, "std::visit(");
        cpp_line(gen, "    [&visitor](const auto& payload) {");
        cpp_line(gen, "        trace_value(payload, visitor);");
        cpp_line(gen, "    },");
        cpp_line(gen, "    value.payload);");
        cpp_block_end(gen);
    }
    for (i = 0; i < gen->dyn_count; i++) {
        cpp_block_begin(gen,
                        "inline void trace_value(const dyn_%zu& "
                        "value, frt::CycleVisitor& visitor) {",
                        i);
        cpp_expr_stmt(gen, "visitor.visit(value.obj)");
        cpp_expr_stmt(gen, "visitor.visit(value.aux_owner)");
        cpp_block_end(gen);
    }
}
