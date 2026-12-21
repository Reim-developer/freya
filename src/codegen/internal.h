#ifndef FREYA_CODEGEN_INTERNAL_H
#define FREYA_CODEGEN_INTERNAL_H

#include "freya/cpp_codegen.h"
#include "compiler/internal.h"
#include "compiler/monomorphize.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* C++20 code generation from the checked, monomorphized AST,
   modeled on an AOT type compiler: type-directed generation
   against checked-in runtime template headers (runtime/cpp/),
   emitted through a structured builder, with the runtime support
   library separate from the generated unit. Split by
   responsibility:
     cpp_builder.c     structured emission builder (buffers,
                       blocks, indent, escape, spans)
     cpp_types.c       lookup, helper demand, type mapping, dyn
     cpp_reach.c       reachability from main
     cpp_decls.c       generated type declarations, prototypes
     cpp_ffi.c         extern wrappers, callback bridges
     cpp_helpers.c     equality, display, hash, deep copy helpers
     cpp_json.c        JSON conversion helpers
     cpp_reflect.c     reflection helpers and registry
     cpp_codegen.c     driver and runtime template emission
     cpp_ops.c         operators, literals, iterable conversion
     cpp_pattern.c     patterns and match arms
     cpp_closure.c     closures, function refs, dyn coercion
     cpp_core_method.c core methods by core method id
     cpp_builtin.c     builtins by specification table
     cpp_std.c         std primitives by std function id
     cpp_call.c        method and function calls
     cpp_expr.c        expression dispatch by expression kind
     cpp_stmt.c        statement lowering and scopes
   Expression lowering is statement-oriented: cpp_gen_expr
   returns a C++ expression string and may emit preceding
   statements into the current output buffer first, so match, ?,
   await and writeback lower to real statements in the enclosing
   function and evaluation order stays the source order. */

/* Growable output buffer. A stack of buffers lets conditional
   branches capture their own preludes. */
typedef struct {
    char *data;
    size_t length;
    size_t capacity;
} CppBuf;

typedef struct {
    const char *name; /* Freya name */
    char *cpp;        /* generated C++ name */
    FreyaType *type;
    int cell; /* captured var: frt::Shared<T> storage */
} CppLocal;

/* A deduplicated list of types needing a generated helper. */
typedef struct {
    FreyaType **items;
    size_t count;
    size_t capacity;
} CppTypeList;

typedef struct Codegen {
    FreyaArena *arena;
    FreyaProgram *program;
    FreyaDiagList *diags;
    const char *entry_path;
    ReflectRegistry registry;
    int failed;

    CppBuf buffers[64];
    int buffer_depth;
    int indent;

    /* Reachability from main: unsupported constructs in unused
       declarations never reject a program. */
    char *function_reachable;
    char *struct_reachable;
    char *enum_reachable;
    FreyaType **dyn_types;
    size_t dyn_count;
    size_t dyn_capacity;

    /* Helper demand, collected during reachability and lowering.
       Helpers are declared before function definitions and
       defined after them, so demand found while lowering a body
       is still satisfied. */
    CppTypeList eq_types;
    CppTypeList display_types;
    CppTypeList hash_types;
    CppTypeList deepcopy_types;
    CppTypeList tojson_types;
    CppTypeList fromjson_types;
    CppTypeList getfield_types;
    CppTypeList calldyn_types;
    CppTypeList callback_types;
    int uses_reflect_registry;
    int uses_json_converters;
    /* A reachable crypto/TCP/HTTP primitive: embed the net
       runtime template and print the support-library link
       line in the generated header. */
    int uses_net_support;

    CppLocal *locals;
    size_t local_count;
    size_t local_capacity;
    int temp_counter;
    int local_counter;
    const char *current_file;
    FreyaFunction *current_function;
} Codegen;

/* Structured emission builder (cpp_builder.c). Lowering code
   emits lines and blocks through the builder; it never manages
   indentation or escaping itself. A block begin emits its header
   line and indents the body, a block end dedents and emits the
   closing brace, and a block reopen dedents, emits its line
   (for example "} else {"), and indents again. */
void cpp_buf_init(CppBuf *buf);
void cpp_buf_free(CppBuf *buf);
void cpp_buf_puts(CppBuf *buf, const char *text);
void cpp_buf_putn(CppBuf *buf, const char *text, size_t length);
void cpp_buf_printf(CppBuf *buf, const char *format, ...);
CppBuf *cpp_out(Codegen *gen);
void cpp_emit(Codegen *gen, const char *format, ...);
void cpp_line(Codegen *gen, const char *format, ...);
void cpp_blank_line(Codegen *gen);
void cpp_comment(Codegen *gen, const char *format, ...);
void cpp_block_begin(Codegen *gen, const char *format, ...);
void cpp_block_end(Codegen *gen);
void cpp_block_end_with(Codegen *gen, const char *format, ...);
void cpp_block_reopen(Codegen *gen, const char *format, ...);
/* Emits one checked-in runtime template header by name (for
   example "freya_cpp_core.hpp") into the output, with a banner
   naming the template. Templates are the runtime support
   surface generated code is written against; the driver selects
   exactly the templates the program needs. */
void cpp_emit_runtime_template(Codegen *gen, const char *name);
void cpp_push_buffer(Codegen *gen);
char *cpp_pop_buffer(Codegen *gen);
char *cpp_format(Codegen *gen, const char *format, ...);
void cpp_error(Codegen *gen, FreyaSpan span, const char *format, ...);
char *cpp_escape_string(Codegen *gen, const char *bytes,
                        size_t length);
char *cpp_span(Codegen *gen, FreyaSpan span);
char *cpp_temp(Codegen *gen, const char *prefix);

/* Lookup. */
int cpp_find_function(Codegen *gen, const char *name);
int cpp_find_struct(Codegen *gen, const char *name);
int cpp_find_enum(Codegen *gen, const char *name);
int cpp_find_struct_type(Codegen *gen, FreyaType *type);
int cpp_find_enum_type(Codegen *gen, FreyaType *type);
const FreyaConstDecl *cpp_find_constant(Codegen *gen,
                                        const char *name);
FreyaFunction *cpp_function_at(Codegen *gen, int index);
FreyaStructDecl *cpp_struct_at(Codegen *gen, int index);
FreyaEnumDecl *cpp_enum_at(Codegen *gen, int index);

/* Types. */
char *cpp_type(Codegen *gen, FreyaType *type);
char *cpp_storage_type(Codegen *gen, FreyaType *type);
int cpp_dyn_index(Codegen *gen, FreyaType *type);
int cpp_type_is_option(FreyaType *type);
int cpp_type_is_result(FreyaType *type);
char *cpp_enum_make(Codegen *gen, FreyaType *enum_type,
                    size_t variant, const char *payload);
void cpp_type_list_add(Codegen *gen, CppTypeList *list,
                       FreyaType *type);
int cpp_type_list_index(CppTypeList *list, FreyaType *type);
void cpp_demand_eq(Codegen *gen, FreyaType *type);
void cpp_demand_display(Codegen *gen, FreyaType *type);
void cpp_demand_hash(Codegen *gen, FreyaType *type);
void cpp_demand_deepcopy(Codegen *gen, FreyaType *type);
void cpp_demand_tojson(Codegen *gen, FreyaType *type);
void cpp_demand_fromjson(Codegen *gen, FreyaType *type);
void cpp_demand_getfield(Codegen *gen, FreyaType *type);
void cpp_demand_calldyn(Codegen *gen, FreyaType *type);
void cpp_demand_callback(Codegen *gen, FreyaType *fn_type);

/* One flattened dyn vtable slot: supertrait methods first,
   deduplicated by trait, then the trait's own methods. Parameter
   types exclude self and have trait arguments substituted. */
typedef struct {
    FreyaFunction *method;
    const char *trait_name;
    FreyaType **param_types;
    size_t param_count;
    FreyaType *return_type;
    int var_self;
} CppDynMethod;

size_t cpp_dyn_methods(Codegen *gen, FreyaType *dyn_type,
                       CppDynMethod **out);
FreyaType *cpp_substitute_type(Codegen *gen, FreyaType *type,
                               FreyaVec *params, FreyaVec *args);
const FreyaTraitDecl *cpp_find_trait(Codegen *gen,
                                     const char *name);

/* Scopes (cpp_stmt.c). */
size_t cpp_scope_mark(Codegen *gen);
void cpp_scope_leave(Codegen *gen, size_t mark);
char *cpp_declare_local(Codegen *gen, const char *name,
                        FreyaType *type, int cell);
CppLocal *cpp_lookup_local(Codegen *gen, const char *name);
void cpp_gen_block(Codegen *gen, FreyaVec *body);
void cpp_gen_stmt(Codegen *gen, FreyaStmt *stmt);

/* Expressions (cpp_expr.c). */
char *cpp_gen_expr(Codegen *gen, FreyaExpr *expr);
char *cpp_gen_args(Codegen *gen, FreyaVec *args, size_t start,
                   size_t count);
char *cpp_gen_iterable(Codegen *gen, FreyaExpr *expr,
                       FreyaExpr *owner);
void cpp_gen_match_arms(Codegen *gen, const char *scrutinee_temp,
                        FreyaType *scrutinee_type, FreyaVec *arms,
                        const char *result_temp,
                        FreyaType *result_type, FreyaSpan span);
char *cpp_pattern_test(Codegen *gen, FreyaPattern *pattern,
                       const char *path, FreyaType *type);
void cpp_pattern_bind(Codegen *gen, FreyaPattern *pattern,
                      const char *path, FreyaType *type);
int cpp_expr_is_name(Codegen *gen, FreyaExpr *expr, char **cpp_name,
                     int *cell);
char *cpp_gen_binary(Codegen *gen, FreyaOp op, FreyaType *left_type,
                     FreyaType *right_type, const char *left,
                     const char *right, FreyaSpan span,
                     const char *resolved_name);
char *cpp_gen_unary(Codegen *gen, FreyaOp op, FreyaType *type,
                    const char *operand, FreyaSpan span,
                    const char *resolved_name);

/* Reachability (cpp_reach.c). */
void cpp_mark_function(Codegen *gen, int index);

/* Cycle traces (cpp_trace.c). */
void cpp_emit_trace_declarations(Codegen *gen);
void cpp_emit_trace_definitions(Codegen *gen);

/* Declarations (cpp_decls.c). */
void cpp_emit_forward_declarations(Codegen *gen);
void cpp_emit_definitions(Codegen *gen);
void cpp_emit_function_prototypes(Codegen *gen);
int cpp_function_self_by_ref(FreyaFunction *function);
char *cpp_param_type(Codegen *gen, FreyaFunction *function,
                     size_t index, FreyaParam *param);

/* FFI (cpp_ffi.c). */
void cpp_emit_callback_bridges(Codegen *gen);
void cpp_emit_extern_wrapper(Codegen *gen, int index);

/* Helpers (cpp_helpers.c, cpp_json.c, cpp_reflect.c). */
int cpp_json_value_enum_index(Codegen *gen);
void cpp_emit_helper_declarations(Codegen *gen);
void cpp_emit_eq_definitions(Codegen *gen);
void cpp_emit_display_definitions(Codegen *gen);
void cpp_emit_hash_definitions(Codegen *gen);
void cpp_emit_deepcopy_definitions(Codegen *gen);
char *cpp_tojson_call(Codegen *gen, FreyaType *type,
                      const char *value);
void cpp_emit_tojson_definitions(Codegen *gen);
char *cpp_fromjson_call(Codegen *gen, FreyaType *type,
                        const char *json, const char *out);
void cpp_emit_fromjson_definitions(Codegen *gen);
void cpp_emit_getfield_definitions(Codegen *gen);
void cpp_emit_calldyn_definitions(Codegen *gen);
void cpp_emit_json_converters(Codegen *gen);
void cpp_emit_reflect_registry(Codegen *gen);

/* Expression families (cpp_ops.c and siblings). */
char *cpp_gen_operand(Codegen *gen, FreyaExpr *expr);
char *cpp_float_literal(Codegen *gen, double value, int is_f32);
char *cpp_int_literal(Codegen *gen, FreyaExpr *expr);
int cpp_type_is_user(FreyaType *type);
char *cpp_option_from_optional(Codegen *gen,
                               FreyaType *option_type,
                               const char *temp);
char *cpp_result_from_io(Codegen *gen, FreyaType *result_type,
                         const char *temp);
char *cpp_gen_closure(Codegen *gen, FreyaExpr *expr,
                      int function_index);
char *cpp_gen_function_ref(Codegen *gen, FreyaExpr *expr,
                           int function_index);
char *cpp_gen_dyn_coerce(Codegen *gen, FreyaExpr *expr);
char *cpp_gen_core_method(Codegen *gen, FreyaExpr *expr);
char *cpp_gen_builtin(Codegen *gen, FreyaExpr *expr,
                      const char *name);
int cpp_is_builtin_name(const char *name);
char *cpp_gen_std_call(Codegen *gen, FreyaExpr *expr);
char *cpp_gen_method_call(Codegen *gen, FreyaExpr *expr);
char *cpp_gen_call(Codegen *gen, FreyaExpr *expr);

#endif
