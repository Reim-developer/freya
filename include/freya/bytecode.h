#ifndef FREYA_BYTECODE_H
#define FREYA_BYTECODE_H

#include <stddef.h>
#include <stdint.h>

#include "freya/core.h"
#include "freya/ast.h"
#include "freya/ir.h"
#include "freya/value.h"

/* Bytecode instruction set. Operand kinds: none, u16, i32 jump offset
   relative to the next instruction, builtin id byte, and the two
   variable-length forms documented in docs/advanced/bytecode.md. The X-macro
   list is the single definition shared by compiler, VM, and
   disassembler. */
#define FREYA_OPCODES(X)                                                      \
    X(CONST, U16)                                                             \
    X(VOID, NONE)                                                             \
    X(TRUE, NONE)                                                             \
    X(FALSE, NONE)                                                            \
    X(LOAD_LOCAL, U16)                                                        \
    X(STORE_LOCAL, U16)                                                       \
    X(RELEASE_LOCAL, U16)                                                     \
    X(INC_LOCAL, U16)                                                         \
    X(POP, NONE)                                                              \
    X(DUP, NONE)                                                              \
    X(ADD_INTEGER, NONE)                                                          \
    X(ADD_FLOAT, NONE)                                                        \
    X(CONCAT, NONE)                                                           \
    X(SUB_INTEGER, NONE)                                                          \
    X(SUB_FLOAT, NONE)                                                         \
    X(MUL_INTEGER, NONE)                                                          \
    X(MUL_FLOAT, NONE)                                                        \
    X(DIV_INTEGER, NONE)                                                          \
    X(DIV_FLOAT, NONE)                                                        \
    X(MOD_INTEGER, NONE)                                                          \
    X(NEG_INTEGER, NONE)                                                          \
    X(NEG_FLOAT, NONE)                                                        \
    X(NOT, NONE)                                                              \
    X(EQ_INTEGER, NONE)                                                           \
    X(EQ_FLOAT, NONE)                                                         \
    X(EQ_BOOLEAN, NONE)                                                          \
    X(EQ_STRING, NONE)                                                        \
    X(NE_INTEGER, NONE)                                                          \
    X(NE_FLOAT, NONE)                                                         \
    X(NE_BOOLEAN, NONE)                                                          \
    X(NE_STRING, NONE)                                                        \
    X(LT_INTEGER, NONE)                                                          \
    X(LE_INTEGER, NONE)                                                          \
    X(GT_INTEGER, NONE)                                                          \
    X(GE_INTEGER, NONE)                                                          \
    X(LT_FLOAT, NONE)                                                         \
    X(LE_FLOAT, NONE)                                                         \
    X(GT_FLOAT, NONE)                                                         \
    X(GE_FLOAT, NONE)                                                         \
    X(LT_STRING, NONE)                                                        \
    X(LE_STRING, NONE)                                                        \
    X(GT_STRING, NONE)                                                        \
    X(GE_STRING, NONE)                                                        \
    X(JUMP, I32)                                                              \
    X(JUMP_IF_FALSE, I32)                                                     \
    X(JUMP_IF_FALSE_KEEP, I32)                                                \
    X(JUMP_IF_TRUE_KEEP, I32)                                                 \
    X(CALL, CALL)                                                             \
    X(CALL_BUILTIN, U8)                                                       \
    X(RETURN, NONE)                                                           \
    X(BUILD_ARRAY, U16)                                                       \
    X(BUILD_STRUCT, STRUCT)                                                   \
    X(INDEX_LOAD, NONE)                                                       \
    X(FIELD_LOAD, U16)                                                        \
    X(STORE_PATH, PATH)                                                       \
    X(BIT_AND_INTEGER, NONE)                                                      \
    X(BIT_OR_INTEGER, NONE)                                                       \
    X(BIT_XOR_INTEGER, NONE)                                                      \
    X(BIT_NOT_INTEGER, NONE)                                                      \
    X(SHL_INTEGER, NONE)                                                          \
    X(SHR_INTEGER, NONE)                                                          \
    X(POW_INTEGER, NONE)                                                          \
    X(POW_FLOAT, NONE)                                                        \
    X(FLOOR_DIV_INTEGER, NONE)                                                    \
    X(FLOOR_DIV_FLOAT, NONE)                                                  \
    X(REPEAT_STRING, NONE)                                                    \
    X(CONTAINS_INTEGER, NONE)                                                     \
    X(CONTAINS_FLOAT, NONE)                                                   \
    X(CONTAINS_BOOLEAN, NONE)                                                    \
    X(CONTAINS_STRING, NONE)                                                  \
    X(CONTAINS_ENUM, NONE)                                                    \
    X(CONTAINS_RANGE, NONE)                                                   \
    X(SUBSTRING, NONE)                                                        \
    X(IN_RANGE, NONE)                                                         \
    X(SLICE_ARRAY, U8)                                                        \
    X(SLICE_STRING, U8)                                                       \
    X(BUILD_RANGE, U8)                                                        \
    X(BUILD_ENUM, ENUM)                                                       \
    X(ENUM_TAG, NONE)                                                         \
    X(ENUM_PAYLOAD, NONE)                                                     \
    X(EQ_ENUM, NONE)                                                          \
    X(NE_ENUM, NONE)                                                          \
    X(EQ_RANGE, NONE)                                                         \
    X(NE_RANGE, NONE)                                                         \
    X(CALL_METHOD, METHOD)                                                    \
    X(RANGE_START, NONE)                                                      \
    X(RANGE_END, NONE)                                                        \
    X(RANGE_INCLUSIVE, NONE)                                                  \
    X(MAKE_CELL, NONE)                                                        \
    X(LOAD_RAW_LOCAL, U16)                                                    \
    X(MAKE_CLOSURE, CLOSURE)                                                  \
    X(CALL_VALUE, U16)                                                        \
    X(MAKE_ITERATOR, ITERATOR)                                                \
    X(ITER_NEXT, U16)                                                         \
    X(CALL_CORE_METHOD, CORE_METHOD)                                         \
    X(BUILD_TUPLE, U16)                                                       \
    X(EQ_TUPLE, NONE)                                                         \
    X(NE_TUPLE, NONE)                                                         \
    X(CONTAINS_TUPLE, NONE)                                                   \
    X(TO_STRING_INTEGER, NONE)                                                    \
    X(TO_STRING_FLOAT, NONE)                                                  \
    X(TO_STRING_BOOLEAN, NONE)                                                   \
    X(TO_STRING_CHARACTER, NONE)                                                   \
    X(FORMAT_VALUE, FORMAT)                                                   \
    X(BUILD_COLLECTION, COLLECTION)                                           \
    X(EQ_COLLECTION, NONE)                                                    \
    X(CONTAINS_COLLECTION, NONE)                                              \
    X(CALL_STD, STD)                                                          \
    X(YIELD, NONE)                                                            \
    X(MAKE_DYNAMIC, DYNAMIC)                                                          \
    X(CALL_DYNAMIC, DYNAMIC_CALL)                                                     \
    X(AWAIT, NONE)                                                            \
    X(DEFER_PUSH, U16)                                                       \
    X(DEFER_RUN, U16)                                                        \
    X(MAKE_REFERENCE, NONE)                                                  \
    X(STORE_RAW_LOCAL, U16)                                                  \
    X(DEREF_REFERENCE, NONE)                                                 \
    X(EQ_IDENTITY, NONE)                                                     \
    X(NE_IDENTITY, NONE)                                                     \
    X(LOAD_REFERENCE_PATH, PATH)                                             \
    X(STORE_PATH_RAW, PATH)                                                  \
    X(LOAD_PATH, PATH)                                                        \
    X(BUILD_STRING, BUILD_STRING)                                             \
    X(MAP_GET_OR_PROBE, NONE)                                                 \
    X(MAP_GET_OR_SELECT, NONE)                                                \
    X(TAKE_LOCAL, U16)                                                        \
    X(TAKE_PATH, PATH)                                                        \
    X(ENUM_TAG_PATH, PATH)                                                \
    X(BUILD_STRUCT_FUSED, STRUCT_FUSED)                                   \
    X(BUILD_TUPLE_FUSED, TUPLE_FUSED)                                     \
    X(BUILD_ENUM_FUSED, ENUM_FUSED)                                       \
    X(BUILD_ARRAY_FUSED, ARRAY_FUSED)

typedef enum {
#define FREYA_OPCODE_ENUM(name, operand) FREYA_OPCODE_##name,
    FREYA_OPCODES(FREYA_OPCODE_ENUM)
#undef FREYA_OPCODE_ENUM
    FREYA_OPCODE_COUNT
} FreyaOpcode;

/* CALL_CORE_METHOD aux flag: a comparator sort on a bare
   field or index place carries its receiver place after the
   fixed operands - root local u16, step count u16, the path
   steps (kind byte plus field u16 each, as STORE_PATH), and
   one index local u16 per index step - so the sort guard
   names the exact place the storeback writes through and a
   bare copy at another place is a different array. No other
   core method sets it; sort aux is otherwise zero. */
#define FREYA_CORE_AUX_SORT_PLACE 0x8000u

/* The four jump opcodes, each carrying an i32 offset relative to
   the next instruction. One definition for every consumer that
   scans chunks for control flow: the VM back-edge counter and
   eager-main scan, JIT eligibility, inlining, and the OSR loop
   head dispatch. A negative offset is a loop back edge. */
static inline int freya_opcode_is_jump(FreyaOpcode opcode) {
    return opcode == FREYA_OPCODE_JUMP ||
           opcode == FREYA_OPCODE_JUMP_IF_FALSE ||
           opcode == FREYA_OPCODE_JUMP_IF_FALSE_KEEP ||
           opcode == FREYA_OPCODE_JUMP_IF_TRUE_KEEP;
}

typedef enum {
    FREYA_BUILTIN_PRINT,
    FREYA_BUILTIN_LEN,
    FREYA_BUILTIN_INTEGER,
    FREYA_BUILTIN_FLOAT,
    FREYA_BUILTIN_ASSERT,
    FREYA_BUILTIN_ABS_INTEGER,
    FREYA_BUILTIN_ABS_FLOAT,
    FREYA_BUILTIN_MIN_INTEGER,
    FREYA_BUILTIN_MIN_FLOAT,
    FREYA_BUILTIN_MAX_INTEGER,
    FREYA_BUILTIN_MAX_FLOAT,
    FREYA_BUILTIN_SQRT,
    FREYA_BUILTIN_FLOOR,
    FREYA_BUILTIN_CEIL,
    FREYA_BUILTIN_POW_FLOAT,
    FREYA_BUILTIN_I32,
    FREYA_BUILTIN_U32,
    FREYA_BUILTIN_U64,
    FREYA_BUILTIN_F32,
    FREYA_BUILTIN_CHARACTER,
    FREYA_BUILTIN_ASSERT_EQ,
    FREYA_BUILTIN_ASSERT_NE,
    FREYA_BUILTIN_ASSERT_TRUE,
    FREYA_BUILTIN_ASSERT_FALSE,
    FREYA_BUILTIN_PANIC
} FreyaBuiltin;

typedef enum {
    FREYA_ITER_SOURCE_ARRAY,
    FREYA_ITER_SOURCE_STRING,
    FREYA_ITER_SOURCE_RANGE,
    FREYA_ITER_SOURCE_USER,
    FREYA_ITER_MAP,
    FREYA_ITER_FILTER,
    FREYA_ITER_TAKE,
    FREYA_ITER_SKIP,
    FREYA_ITER_ENUMERATE,
    FREYA_ITER_ZIP,
    FREYA_ITER_GENERATOR,
    FREYA_ITER_SOURCE_DYNAMIC /* source is a dynamic Iterator<T>, aux is the
                             vtable slot of next */
} FreyaIteratorKind;

typedef struct {
    uint8_t *code;
    FreyaSpan *spans; /* one span per code byte */
    size_t count;
    size_t capacity;
    FreyaValue *constants; /* owned by the chunk */
    size_t constant_count;
    size_t constant_capacity;
} FreyaChunk;

/* One named local's live range for the debugger: the name is in
   scope at instruction offsets in [start_ip, end_ip) of the
   function's chunk, and its value is local slot `slot`. Hidden
   compiler slots have no entry. Parameters and captures start at
   offset 0; a shadowing declaration has a later start_ip than the
   declaration it shadows, so the innermost binding covering an
   offset is the one with the greatest start_ip. The name is
   borrowed from the AST and outlives the compiled program. */
/* The longest borrowed place a debug local may name
   through alias_slot and the alias steps below. */
#define FREYA_DEBUG_ALIAS_MAX_STEPS 16

typedef struct {
    const char *name;
    size_t slot;
    size_t start_ip;
    size_t end_ip;
    /* Borrowed alias binding: the slot itself stays void
       and the binding's value is the place at alias_slot
       plus alias_step_count steps (kind 0 field or tuple
       element, kind 2 enumeration payload, the LOAD_PATH
       step encoding), which the debugger walks instead of
       reading the void slot. alias_slot is (size_t)-1 for
       an ordinary binding whose value is its slot. */
    size_t alias_slot;
    size_t alias_step_count;
    uint8_t alias_step_kinds[FREYA_DEBUG_ALIAS_MAX_STEPS];
    size_t alias_step_fields[FREYA_DEBUG_ALIAS_MAX_STEPS];
} FreyaDebugLocal;

typedef struct {
    const char *name;
    const char *file; /* defining module path, for diagnostics */
    size_t arity;
    size_t capture_count;
    FreyaTypeKind *param_kinds; /* arity entries, owned */
    FreyaTypeKind return_kind;
    int inline_hint; /* inline() 1, noinline() -1, neither 0;
                        the JIT inliner honors both */
    int is_generator; /* calling creates a generator, body deferred */
    int is_async; /* calling creates a Future, body deferred */
    int has_reference_signature; /* any reference parameter, self,
                                    or return: scalar JIT and
                                    inlining must not treat the
                                    signature as plain values */
    int is_foreign; /* FFI declaration, no chunk body */
    int is_native;   /* embedding native function, no chunk body */
    int is_stdlib; /* defined in a std module: runtime errors
                      raised inside it re-anchor to the first
                      non-std caller, so the user sees their
                      call site, not a std-internal path */
    /* Borrowed declaration for extern/host signature detail;
       the AST outlives the compiled program. */
    const FreyaIrFunction *decl;
    size_t max_locals;
    FreyaDebugLocal *debug_locals; /* owned, debug_local_count entries */
    size_t debug_local_count;
    FreyaChunk chunk;
} FreyaCompiledFunction;

/* One native test: a test block compiled to a void function, with
   the setup/teardown function indices of its file (-1 when the
   file declares none). Declaration order within the entry file. */
typedef struct {
    const char *name; /* display name from test "...": */
    const char *file; /* defining module path, or NULL */
    size_t function_index;
    int setup_index;
    int teardown_index;
    int skip;
    const char *expected_output; /* COMMENT EXAMPLE OUTPUT
                                    section, or NULL */
} FreyaCompiledTest;

/* Controlled reflection registry: a compile-time snapshot of the
   declared struct/class/enum/trait types, in declaration order
   (generic instantiations appended in monomorphization order).
   Strings and arrays are arena-owned. Method signatures are
   rendered "name(param: Type, ...) returns Return"; a property getter
   keeps its property name, a setter is named "$set$<property>".
   declaring_trait is NULL for inherent and class-body methods. */
/* One runtime-retention custom annotation in the registry.
   Source-retention and builtin annotations never appear.
   Arguments are materialized: declared defaults fill any
   argument the use site omitted. kind is the
   FreyaAnnotationConstKind of the value. */
typedef struct {
    const char *name;
    int kind;
    const char *text; /* string bytes or name text */
    int64_t integer_value;
    double float_value;
    int boolean_value;
} FreyaReflectAnnotationArg;

typedef struct {
    const char *name; /* registry name, e.g. "Route", "mod.Route" */
    FreyaReflectAnnotationArg *args;
    size_t arg_count;
} FreyaReflectAnnotation;

typedef struct {
    const char *name;
    const char *type_name;
    int is_pub;
    int is_reference;
    int is_mutable; /* reference field may rebind */
    FreyaReflectAnnotation *annotations;
    size_t annotation_count;
} FreyaReflectField;

typedef struct {
    const char *name;
    const char *signature;
    const char *declaring_trait; /* NULL when inherent */
    const char **param_type_names; /* excluding self */
    size_t param_count;
    const char *return_type_name;
    int is_pub;
    int is_static;
    int is_property;
    int is_property_setter;
    int is_constructor;
    int mutable_self;
    int reference_self;
    int return_is_reference;
    int has_default;
    FreyaReflectAnnotation *annotations;
    size_t annotation_count;
} FreyaReflectMethod;

typedef struct {
    const char *name;
    const char *payload_type_name; /* NULL for a unit variant */
    FreyaReflectAnnotation *annotations;
    size_t annotation_count;
} FreyaReflectVariant;

typedef struct {
    const char *name; /* registry name, e.g. "Point", "mod.Box<integer>" */
    const char *kind; /* "structure", "class", "enumeration", or "trait" */
    int is_pub;
    const char **type_params;
    size_t type_param_count;
    FreyaReflectField *fields;
    size_t field_count;
    FreyaReflectMethod *methods;
    size_t method_count;
    FreyaReflectVariant *variants;
    size_t variant_count;
    const char **supertraits;
    size_t supertrait_count;
    const char **implemented_traits;
    size_t implemented_trait_count;
    FreyaReflectAnnotation *annotations;
    size_t annotation_count;
} FreyaReflectType;

/* Type descriptor for reflect.from_json<T>, built by the
   compiler from the checked T after monomorphization. Arena-owned;
   name carries the declaration name for struct/enum/dynamic/param. */
typedef struct FreyaReflectDescriptor FreyaReflectDescriptor;
struct FreyaReflectDescriptor {
    FreyaTypeKind kind;
    int is_shared; /* SHARED array, map, set, or dynamic form */
    const char *name;
    FreyaReflectDescriptor *elem;
    FreyaReflectDescriptor **args; /* type args, tuple/function params */
    size_t arg_count;
    FreyaReflectDescriptor *return_type;
    size_t result_enum_index; /* root only: Result<T, string> */
};

typedef struct {
    FreyaCompiledFunction *functions;
    size_t function_count;
    FreyaCompiledTest *tests; /* owned, test_count entries */
    size_t test_count;
    const FreyaIrStructDecl **structs; /* borrowed from the IR */
    size_t struct_count;
    const FreyaIrEnumDecl **enums; /* borrowed from the IR */
    size_t enum_count;
    FreyaReflectType *reflect_types; /* arena-owned registry */
    size_t reflect_type_count;
    FreyaReflectDescriptor **reflect_descriptors; /* malloc-owned
        array of arena-owned descriptors, one per from_json call */
    size_t reflect_descriptor_count;
    size_t reflect_descriptor_capacity;
    int main_index; /* -1 when absent */
} FreyaCompiledProgram;

const char *freya_opcode_name(FreyaOpcode opcode);

/* Shared instruction decoding: the one definition of operand layout
   used by the disassembler, JIT eligibility, and JIT emission.
   Returns the total instruction length in bytes at offset, or 0 when
   the opcode is invalid or its operands run past the chunk end. */
size_t freya_bytecode_instruction_length(const FreyaChunk *chunk,
                                         size_t offset);
uint16_t freya_bytecode_read_u16(const FreyaChunk *chunk, size_t offset);
int32_t freya_bytecode_read_i32(const FreyaChunk *chunk, size_t offset);
void freya_compiled_program_free(FreyaCompiledProgram *program);

#endif
