#ifndef FREYA_COMPILER_INTERNAL_H
#define FREYA_COMPILER_INTERNAL_H

#include "freya/compiler.h"
#include "freya/ir.h"

#include "core/name_index.h"

/* Compiler internals shared by the translation units that split
   the AST-to-bytecode compiler by responsibility:
     compiler.c         emission, locals/scopes, functions, program
     compiler_expr.c    expressions and calls
     compiler_pattern.c patterns and match arms
     compiler_stmt.c    statements and assignment paths
     compiler_move.c    last-use move elision analysis
     compiler_promotion.c reference pattern promotion scan
     compiler_borrow.c  borrowed pattern binding and
                        immutable value alias local scan
     compiler_reflect.c controlled-reflection registry snapshot
   Cross-unit functions carry a freya_compiler_ prefix so no
   generic names leak into the static library symbol table. */

/* One step of a place path from a root local. Kinds match the
   path opcode encoding: 0 field/tuple, 1 array index, 2 enum
   payload, 3 map entry. Array index and map entry steps carry
   an index or key operand on the stack in path order. */
typedef struct {
    int is_index;
    int kind;
    size_t field;     /* field steps only */
    FreyaIrExpr *index; /* index steps only */
} PathStep;

/* The longest borrowed place a pattern binding may alias in
   place of a copied wider value (compiler_borrow.c). Longer
   places keep the binding copy, so the cap is a proof bound,
   not a language limit. */
#define FREYA_MAX_ALIAS_STEPS 16

/* A collected place path holds at most 64 written steps
   plus the borrowed binding steps prepended to it. */
#define FREYA_MAX_PATH_STEPS (64 + FREYA_MAX_ALIAS_STEPS)

/* A mutable place rooted at a local, snapshotted into a
   hidden local and stored back after mutation: a
   mutable-self method receiver, or a FOR place iterator
   reloading before each next call and storing after it.
   The index and key operands evaluate once into hidden
   locals, so the store lands in the place the snapshot
   came from. Heap allocated: expression compilation
   recurses with AST depth, and the step arrays must not
   grow its frame. */
typedef struct {
    PathStep steps[FREYA_MAX_PATH_STEPS];
    size_t index_slots[FREYA_MAX_PATH_STEPS];
    size_t root_slot;
    size_t step_count;
    size_t hidden;
    size_t mark;
} PlaceReceiver;

typedef struct {
    const char *name; /* NULL for hidden slots */
    size_t slot;
    int depth;
    int active;
    size_t debug_index; /* into Compiler.debug_locals, or (size_t)-1
                           for a hidden slot */
    /* Borrowed alias binding: when alias_root is not
       (size_t)-1 the slot itself stays void and the binding names the
       place at alias_root plus alias_steps, which the
       borrow scan proved stable for every read in the
       binding's remaining scope. Field reads prepend the steps
       to their LOAD_PATH walk; a whole read materializes
       the copy the binding would have taken. */
    size_t alias_root;
    size_t alias_count;
    PathStep alias_steps[FREYA_MAX_ALIAS_STEPS];
} Local;

typedef struct {
    size_t *break_jumps;
    size_t break_count;
    size_t break_capacity;
    size_t *continue_jumps;
    size_t continue_count;
    size_t continue_capacity;
    size_t continue_target; /* SIZE_MAX when not yet known */
    size_t locals_mark;     /* locals declared before the loop body */
    size_t break_locals_mark; /* locals released by break */
    size_t defer_mark; /* defers registered before the loop body */
} Loop;

/* One local declaration's effect on the local index, undone
   when the scope that declared it leaves. Hidden slots carry
   a NULL name and no index entry; the entry keeps the undo
   stack aligned with the locals array. */
typedef struct {
    const char *name;
    size_t previous; /* local position plus one */
    int had_previous;
} LocalUndo;

/* Lazily built field-name index for one large struct
   declaration; small declarations keep the linear scan. */
typedef struct {
    const FreyaIrStructDecl *decl;
    FreyaNameIndex index;
} FieldIndexCache;

typedef struct {
    FreyaArena *arena;
    FreyaIrProgram *program;
    /* Declaration name indexes over the immutable IR program,
       built once before compiling any function. First
       declaration wins, as the linear scans resolved. */
    FreyaNameIndex function_index;
    FreyaNameIndex struct_index;
    FreyaNameIndex enum_index;
    /* Latest live local by name, with an undo stack so scope
       exit restores the binding a declaration shadowed. */
    FreyaNameIndex local_index;
    LocalUndo *local_undo;
    size_t local_undo_count;
    size_t local_undo_capacity;
    FieldIndexCache *field_caches;
    size_t field_cache_count;
    size_t field_cache_capacity;
    size_t *field_cache_slots; /* cache position plus
                                  one, keyed by decl */
    size_t field_cache_slot_capacity;
    FreyaDiagList *diags;
    FreyaCompiledProgram *compiled;
    FreyaChunk *chunk;
    Local *locals;
    size_t local_count;
    size_t local_capacity;
    size_t next_slot;
    size_t max_locals;
    /* Named-local ranges for the function being compiled; ownership
       moves to the FreyaCompiledFunction at the end of
       compile_function. */
    FreyaDebugLocal *debug_locals;
    size_t debug_local_count;
    size_t debug_local_capacity;
    int scope_depth;
    Loop *loops;
    int current_is_method;
    int current_is_async;
    size_t loop_count;
    size_t loop_capacity;
    size_t defer_depth; /* cleanups registered in this function */
    int failed;
    /* Last-use move reads of the function being compiled,
       sorted by node address for binary search; owned by
       the analysis in compiler_move.c and cleared at the
       end of compile_function. */
    const FreyaIrExpr **move_exprs;
    size_t move_count;
    size_t move_capacity;
    /* Match scrutinee reads whose REFERENCE pattern
       promotion the same analysis proved unobservable,
       sorted by node address like the move reads. */
    const FreyaIrExpr **promo_exprs;
    size_t promo_count;
    size_t promo_capacity;
    /* Borrowed pattern binding candidates of the function
       being compiled (compiler_borrow.c), sorted by node
       address like the move reads: pattern bindings whose
       wider value may alias the scrutinee place, and match
       scrutinee reads whose guard arms the scan proved
       stable enough to borrow the scrutinee place instead
       of snapshotting it into a hidden local. */
    const FreyaIrPattern **alias_patterns;
    size_t alias_pattern_count;
    size_t alias_pattern_capacity;
    const FreyaIrExpr **borrow_guard_exprs;
    size_t borrow_guard_count;
    size_t borrow_guard_capacity;
    /* Immutable value alias declarations of the function
       being compiled (compiler_borrow.c), sorted by node
       address like the move reads: wider IMMUTABLE VALUE
       variable declarations whose initializer names a
       plain value place and whose remaining block the
       borrow scan proved stable, so the binding aliases
       that place instead of copying it. */
    const FreyaIrStmt **alias_decls;
    size_t alias_decl_count;
    size_t alias_decl_capacity;
} Compiler;

/* Controlled reflection registry snapshot. Taken before
   monomorphization clears trait/implement declarations; generic
   instantiations are appended after monomorphization from the
   cloned struct/enum declarations. All strings and arrays are
   arena-owned and outlive the compiled program. */
typedef struct {
    FreyaReflectType *types;
    size_t count;
    size_t capacity;
} ReflectRegistry;

/* Emission, locals, and lookup (compiler.c). */
void freya_compiler_error(Compiler *compiler, FreyaSpan span,
                          FreyaDiagCode code,
                          const char *message);
void freya_compiler_emit_byte(Compiler *compiler, uint8_t byte,
                              FreyaSpan span);
void freya_compiler_emit_op(Compiler *compiler, FreyaOpcode opcode,
                            FreyaSpan span);
void freya_compiler_emit_u16(Compiler *compiler, size_t value,
                             FreyaSpan span);
size_t freya_compiler_emit_jump(Compiler *compiler,
                                FreyaOpcode opcode, FreyaSpan span);
void freya_compiler_patch_jump(Compiler *compiler, size_t offset);
void freya_compiler_patch_jump_to(Compiler *compiler, size_t offset,
                                  size_t target);
void freya_compiler_emit_constant(Compiler *compiler,
                                  FreyaValue value, FreyaSpan span);
/* Adds a constant without emitting CONST, for operands that name
   constants directly (BUILD_STRING literal indexes). */
size_t freya_compiler_add_constant(Compiler *compiler,
                                   FreyaValue value, FreyaSpan span);
size_t freya_compiler_declare_local(Compiler *compiler,
                                    const char *name);
int freya_compiler_resolve_local(Compiler *compiler,
                                 const char *name, size_t *slot_out);
/* Declares a borrowed alias binding naming the place at
   root_slot plus steps; the slot stays void and reads walk
   the place instead of loading the slot. */
size_t freya_compiler_declare_alias_local(
    Compiler *compiler, const char *name, size_t root_slot,
    const PathStep *steps, size_t step_count);
/* Resolves a borrowed alias binding to its place: root
   slot plus steps copied into steps_out, which holds at
   least FREYA_MAX_ALIAS_STEPS entries. Returns 0 when the
   name is not a borrowed binding. */
int freya_compiler_resolve_alias(Compiler *compiler,
                                 const char *name,
                                 size_t *root_slot_out,
                                 PathStep *steps_out,
                                 size_t *step_count_out);
/* Prepends a borrowed binding's steps to a collected
   path rooted at its name and retargets the root slot
   to the aliased place. The steps array holds at
   least FREYA_MAX_PATH_STEPS entries. Returns 1 when
   the name is a borrowed binding. */
int freya_compiler_prepend_alias(Compiler *compiler,
                                 const char *name,
                                 PathStep *steps,
                                 size_t *step_count,
                                 size_t *root_slot);
void freya_compiler_emit_releases_from(Compiler *compiler,
                                       size_t mark, FreyaSpan span);
void freya_compiler_scope_enter(Compiler *compiler);
void freya_compiler_scope_leave(Compiler *compiler, size_t mark,
                                FreyaSpan span);
void freya_compiler_close_debug_local(Compiler *compiler,
                                      const Local *local,
                                      size_t end_ip);
int freya_compiler_find_function_index(Compiler *compiler,
                                       const char *name);
int freya_compiler_find_struct_index(Compiler *compiler,
                                     const char *name);
int freya_compiler_find_enum_index(Compiler *compiler,
                                   const char *name);
size_t freya_compiler_field_index(Compiler *compiler,
                                  const FreyaIrStructDecl *decl,
                                  const char *name);
void freya_compiler_locals_truncate(Compiler *compiler,
                                    size_t mark);
void freya_compiler_emit_zero_value(Compiler *compiler,
                                    const FreyaIrType *type,
                                    FreyaSpan span, int depth);

/* Expressions (compiler_expr.c). */
void freya_compiler_compile_expr(Compiler *compiler, FreyaIrExpr *expr);
void freya_compiler_emit_load_local(Compiler *compiler, size_t slot,
                                    FreyaSpan span);
void freya_compiler_emit_store_local(Compiler *compiler, size_t slot,
                                     FreyaSpan span);
void freya_compiler_emit_enum_tag_local(Compiler *compiler,
                                        size_t slot,
                                        FreyaSpan span);
void freya_compiler_compile_match(Compiler *compiler,
                                  FreyaIrExpr *scrutinee,
                                  FreyaVec *arms, int is_expr,
                                  FreyaSpan span);
/* A wider binding type (structure, tuple, or enumeration)
   whose retained copy allocates its own field or payload
   slots, so moving it out of a private hidden local with
   TAKE_PATH saves that allocation. */
int freya_compiler_wider_binding_type(const FreyaIrType *type);
FreyaOpcode freya_compiler_binary_opcode(FreyaOp op,
                                         const FreyaIrType *left_type,
                                         const FreyaIrType *right_type);
void freya_compiler_compile_iterable(Compiler *compiler,
                                     FreyaIrExpr *expr,
                                     FreyaIrExpr *owner);
void freya_compiler_emit_trait_call(Compiler *compiler,
                                    const char *resolved_name,
                                    size_t argc, FreyaSpan span);
size_t freya_compiler_collect_path(Compiler *compiler,
                                   FreyaIrStmt *stmt, PathStep *steps,
                                   size_t *root_slot_out);
size_t freya_compiler_collect_path_expr(Compiler *compiler,
                                        FreyaIrExpr *expr,
                                        PathStep *steps,
                                        size_t *root_slot_out);
void freya_compiler_emit_store_path(Compiler *compiler,
                                    FreyaIrStmt *stmt, PathStep *steps,
                                    size_t step_count,
                                    size_t root_slot);
void freya_compiler_emit_path_op(Compiler *compiler,
                                 FreyaOpcode opcode, FreyaSpan span,
                                 PathStep *steps, size_t step_count,
                                 size_t root_slot);
/* Place receiver state (compiler_expr.c). prepare
   evaluates the index and key operands once and declares
   the hidden local void, for a FOR loop that reloads
   with place_load before each next call; begin also
   snapshots and pushes the receiver operand and enters
   a scope place_end leaves, for a method call. Both
   return NULL, emitting nothing, when the place is not
   rooted at a local. place_store stores the hidden
   local back into the place; place_free drops the state
   without emitting, for a loop whose own scope releases
   the hidden locals. */
PlaceReceiver *freya_compiler_place_prepare(
    Compiler *compiler, FreyaIrExpr *place, FreyaSpan span);
void freya_compiler_place_load(Compiler *compiler,
                               PlaceReceiver *place,
                               FreyaSpan span);
void freya_compiler_place_store(Compiler *compiler,
                                PlaceReceiver *place,
                                FreyaSpan span);
void freya_compiler_place_free(PlaceReceiver *place);

/* Statements (compiler_stmt.c). */
void freya_compiler_compile_block(Compiler *compiler,
                                  const FreyaVec *body);

/* Move and promotion analysis state, shared by
   compiler_move.c (the walk and the binding state) and
   compiler_promotion.c (the arm scan). */
typedef struct {
    const char *name;
    int eligible_mode;
    int disqualified;
    int decl_loop_depth;
    const FreyaIrExpr *candidate;
    int candidate_loop_depth;
    int candidate_in_return;
    /* Promotion elision state for a local VALUE binding
       used as a match scrutinee. is_local_value marks a
       plain variable declaration (not a parameter,
       capture, pattern, loop, using, or select binding);
       reference_uses counts aliasing uses before the
       candidate match; promo_scrutinee is the candidate
       match scrutinee read, invalidated by any later use
       of the binding other than that read itself. */
    int is_reference;
    int is_captured;
    int is_local_value;
    int reference_uses;
    const FreyaIrExpr *promo_scrutinee;
    int promo_valid;
    int promo_loop_depth;
    int promo_in_return;
} MoveBinding;

typedef struct {
    Compiler *compiler;
    MoveBinding *bindings;
    size_t count;
    size_t capacity;
    int loop_depth;
    int in_return;
    int in_defer;
    /* Block nesting of the walk: 0 in the function body
       block itself. An alias declaration in the outermost
       block of main keeps its materialized slot, because
       the REPL holds main's outermost bindings in their
       slots between chunks. */
    int block_depth;
    int is_main;
} MoveAnalyzer;

MoveBinding *freya_compiler_move_lookup(MoveAnalyzer *analyzer,
                                        const char *name);
void freya_compiler_maybe_register_promo(
    MoveAnalyzer *analyzer, const FreyaIrExpr *scrutinee,
    const FreyaVec *arms);
/* Borrowed pattern binding scan (compiler_borrow.c),
   registered from the same walk. */
void freya_compiler_maybe_register_borrow(
    MoveAnalyzer *analyzer, const FreyaIrExpr *scrutinee,
    const FreyaVec *arms);
/* Immutable value alias local scan (compiler_borrow.c):
   stmt is the variable declaration at index in body, and
   the statements after it in the block are the binding's
   whole remaining scope. */
void freya_compiler_maybe_register_alias_decl(
    MoveAnalyzer *analyzer, const FreyaVec *body,
    size_t index);

/* Last-use move and promotion elision (compiler_move.c). */
void freya_compiler_analyze_moves(
    Compiler *compiler, const FreyaIrFunction *function);
void freya_compiler_clear_moves(Compiler *compiler);
int freya_compiler_expr_moves(Compiler *compiler,
                              const FreyaIrExpr *expr);
int freya_compiler_expr_elides_promotion(
    Compiler *compiler, const FreyaIrExpr *expr);
int freya_compiler_pattern_aliases(
    Compiler *compiler, const FreyaIrPattern *pattern);
int freya_compiler_scrutinee_borrows_with_guard(
    Compiler *compiler, const FreyaIrExpr *scrutinee);
void freya_compiler_register_alias_pattern(
    Compiler *compiler, const FreyaIrPattern *pattern);
void freya_compiler_register_borrow_guard(
    Compiler *compiler, const FreyaIrExpr *scrutinee);
int freya_compiler_decl_aliases(Compiler *compiler,
                                const FreyaIrStmt *stmt);
void freya_compiler_register_alias_decl(
    Compiler *compiler, const FreyaIrStmt *stmt);

/* Reflection registry (compiler_reflect.c). */
void freya_compiler_reflect_snapshot(FreyaArena *arena,
                                     FreyaProgram *program,
                                     ReflectRegistry *registry);
void freya_compiler_reflect_append_instantiations(
    FreyaArena *arena, FreyaProgram *program,
    ReflectRegistry *registry);
size_t freya_compiler_reflect_descriptor_index(Compiler *compiler,
                                               FreyaIrExpr *expr);
int freya_compiler_test_block_compiled(FreyaCompileOptions options,
                                       const FreyaFunction *function);

#endif
