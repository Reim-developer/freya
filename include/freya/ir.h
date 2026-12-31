#ifndef FREYA_IR_H
#define FREYA_IR_H

#include "freya/core.h"
#include "freya/ast.h"

/* Typed intermediate representation: the single lowering target
   between the checked, monomorphized AST and bytecode.
   The bytecode compiler (and through it the JIT) consumes IR;
   the compiler never reads the checked AST directly.

   IR is a resolved tree, not a second syntax. Every node
   carries the type the checker assigned, every call carries
   its resolved callee (function name, std_id, core_method, or
   trait dispatch), every enum variant and pattern carries its
   variant index, and module qualifiers are gone: names are
   the internal qualified names the loader produced. Imports
   and use bindings do not exist here; they were resolved
   before lowering.

   Invariants (checked by freya_ir_verify):
   - Every expression carries a non-NULL checked type,
     except a callee name node, which carries resolution
     instead of a value type.
   - module_alias is NULL everywhere except a builtin::
     primitive call, where it is the literal "builtin".
   - An enum variant node has variant_index set.
   - A function has a body unless it is extern, host, or a
     trait method signature; host and extern are exclusive,
     host indices are unique, and a variadic parameter is last.
   - Type nodes carry the operands their kind requires; the
     error kind remains only as a generic placeholder.
   - Every declaration family is walked: structs, enums,
     aliases, implement_blocks, traits, bounds, captures, and bindings.
   - Parallel vectors stay parallel (interpolation parts,
     argument names, variadic packs), a dynamic conversion carries
     a non-empty vtable, and operator, std, and core method
     ids are in range. Name patterns are resolved.

   Node kinds and operator/primitive/method ids are shared
   with the AST enums (FreyaExprKind, FreyaStmtKind,
   FreyaPatternKind, FreyaOp, FreyaStdFn, FreyaCoreMethod):
   the IR fixes the resolution of each node, not a new set of
   operations, so one kind table serves both trees and the
   lowering is a field-by-field transcription that cannot
   invent semantics. */

typedef struct FreyaIrType {
    FreyaTypeKind kind;
    struct FreyaIrType *elem; /* array element type */
    const char *struct_name; /* struct name, or type parameter name */
    const char *module_alias; /* qualifier before module resolution */
    FreyaVec type_args; /* FreyaIrType* for generic struct types */
    FreyaVec params; /* FreyaIrType* for function types */
    struct FreyaIrType *return_type; /* function types */
    int binding_is_mutable;
    int binding_is_reference;
    int is_shared; /* SHARED array, map, set, or dynamic form */
    FreyaSpan span;
} FreyaIrType;

typedef struct FreyaIrExpr FreyaIrExpr;

typedef struct {
    const char *name;
    FreyaSpan span;
    FreyaIrExpr *value;
} FreyaIrFieldInit;

typedef struct FreyaIrStmt FreyaIrStmt;

typedef struct FreyaIrFunction FreyaIrFunction;
typedef struct FreyaIrPattern FreyaIrPattern;
typedef struct {
    const char *name;
    FreyaIrType *type;
    int is_mutable;
    int is_reference;
} FreyaIrCapture;

typedef struct {
    const char *name; /* field name */
    FreyaSpan span;
    FreyaIrPattern *pattern;
    size_t field_index; /* filled by checker */
} FreyaIrPatternField;

struct FreyaIrPattern {
    FreyaPatternKind kind;
    FreyaSpan span;
    const char *name; /* binding, variant, struct, or at name */
    const char *qualifier; /* enum/struct qualifier as written, then
                              the internal qualified name after loading */
    const char *module_alias;
    FreyaTypeKind literal_kind; /* LITERAL */
    int64_t integer_value; /* LITERAL integer */
    uint64_t uint_value; /* LITERAL u64 / literal magnitude */
    double float_value; /* LITERAL float */
    int boolean_value; /* LITERAL boolean */
    const char *text; /* LITERAL string bytes, may contain NUL */
    size_t text_length;
    int has_lo; /* RANGE */
    int has_hi;
    int inclusive; /* RANGE upper bound */
    int64_t lo;
    int64_t hi;
    FreyaIrPattern *sub; /* VARIANT payload or AT subpattern, or NULL */
    FreyaVec fields; /* FreyaIrPatternField for STRUCT */
    FreyaVec elems; /* FreyaIrPattern* for TUPLE */
    int has_rest; /* STRUCT: .. allows unlisted fields */
    size_t variant_index; /* VARIANT, filled by checker */
    FreyaIrType *type; /* matched type, filled by checker */
    int is_reference;
    int is_mutable;
    int is_captured;
};

typedef struct {
    FreyaIrPattern *pattern;
    FreyaIrExpr *guard; /* optional if guard */
    FreyaSpan span;
    FreyaIrExpr *value; /* match expression arm */
    FreyaVec body; /* FreyaIrStmt* for match statement arm */
} FreyaIrMatchArm;

/* One vtable entry of a dynamic conversion. In concrete mode name is
   the lowered implement function (Receiver.Trait.method) and type_args
   its instantiation arguments. In abstract mode (converting a
   bounded type parameter) name is the method name and trait_name
   the declaring trait; the monomorphizer resolves both. In
   dynamic-to-dynamic mode slot is the entry index in the source vtable. */
typedef struct {
    const char *name;
    const char *trait_name;
    FreyaVec type_args; /* FreyaIrType* */
    int slot;
} FreyaIrDynamicVtableEntry;


typedef struct {
    const char *text; /* literal chunk, may contain NUL */
    size_t length;
    /* Format spec of the expression following this chunk:
       {expr:width}, {expr:width.precision}, {expr:.precision}.
       -1 means absent. */
    int format_width;
    int format_precision;
} FreyaIrInterpPart;

/* One destructuring binding; name NULL discards the element. */
typedef struct {
    const char *name;
    FreyaSpan span;
    FreyaIrType *type; /* NULL for a discard */
    int is_captured;
    int is_reference;
    int is_mutable;
} FreyaIrBinding;

struct FreyaIrExpr {
    FreyaExprKind kind;
    FreyaSpan span;
    FreyaIrType *type; /* filled by the checker */
    int64_t integer_value;
    uint64_t uint_value; /* u64 literal, or magnitude for INT64_MIN */
    FreyaTypeKind literal_kind; /* INTEGER/FLOAT expr suffix kind */
    double float_value;
    int boolean_value;
    const char *text; /* string literal, name, field name, struct name */
    const char *module_alias; /* qualifier on calls and constructions */
    FreyaVec type_args; /* FreyaIrType* for generic calls and literals */
    size_t text_length; /* string literal byte length, may contain NUL */
    FreyaOp op;
    FreyaIrExpr *left;
    FreyaIrExpr *right;
    FreyaVec args;   /* FreyaIrExpr* for calls and array literals */
    FreyaVec fields; /* FreyaIrFieldInit for constructions */
    FreyaVec arms;   /* FreyaIrMatchArm for match expressions */
    const char *resolved_name; /* enum/method name after checking */
    size_t variant_index; /* enum variant after checking */
    int inclusive; /* range/slice upper bound */
    int has_start; /* slice */
    int has_end;   /* slice */
    FreyaIrFunction *lambda; /* lambda expression */
    FreyaVec captures; /* FreyaIrCapture, filled by checker */
    int core_method; /* builtin method id, -1 when none */
    int is_field_call; /* method-call syntax on a function field */
    FreyaVec arg_names; /* const char* parallel to args, NULL positional */
    int pack_variadic; /* checker: pack trailing args into an array */
    size_t variadic_count; /* trailing args to pack when pack_variadic */
    FreyaIrType *otherwise_return;
    int otherwise_is_result;
    int otherwise_absent;
    int otherwise_boundary;
    FreyaStdFn std_id; /* CALL: core stdlib function, or NONE */
    const char *trait_name; /* checker: trait dispatch (method call,
                               binary/unary operator overload, or
                               iterator adapter next); resolved_name
                               is NULL while the receiver is abstract */
    FreyaVec interp_parts; /* FreyaIrInterpPart, args.count + 1 entries */
    FreyaVec dynamic_vtable; /* FreyaIrDynamicVtableEntry, DYNAMIC_COERCE only */
    int dynamic_mode;        /* FREYA_DYNAMIC_* for DYNAMIC_COERCE */
    int is_constructor_construction; /* class constructor prologue:
                                   omitted fields take their field
                                   initializer or an internal
                                   placeholder */
    int construction_omits_fields; /* omitted field initializers
                                      are evaluated by the
                                      compiler */
    FreyaIrType *reflect_type; /* reflect.from_json<T>: the T */
    FreyaIrType *convert_type; /* CONVERT: the AS target type; an abstract convert
                           method call records its target here too */
    const char *convert_method; /* CONVERT: lowered Convert
                                   method, NULL when primitive */
    int qualified_call; /* parser: A::B(...) carried call parens;
                           the loader uses it to tell a module
                           function call from a bare module
                           function or constant reference */
    int is_new_expr; /* new Type(...) before checker desugaring;
                        never set on a lowered constructor call */
    int is_reference_context;
    int reference_wrap;
    int is_reference_result;
    int identity_equality;
    int receiver_is_reference;
    int receiver_is_reference_self;
    int receiver_is_place;
};

typedef struct {
    FreyaIrExpr *condition; /* NULL for the else branch */
    FreyaVec body;        /* FreyaIrStmt* */
} FreyaIrBranch;

typedef struct {
    FreyaSelectKind kind;
    FreyaSpan span;
    const char *binding;
    FreyaSpan binding_span;
    FreyaIrType *binding_type;
    int binding_is_captured;
    int binding_is_mutable;
    int binding_is_reference;
    FreyaIrExpr *channel;
    FreyaIrExpr *value;
    FreyaVec body; /* FreyaIrStmt* */
} FreyaIrSelectArm;

struct FreyaIrStmt {
    FreyaStmtKind kind;
    FreyaSpan span;
    const char *name;     /* variable/for/using variable name */
    FreyaIrType *declared;  /* variable/for/using annotation */
    int is_mutable;       /* mutable variable binding */
    int is_reference;
    int is_rebind;
    FreyaIrExpr *expr;      /* initializer, condition, value, return value */
    FreyaIrExpr *target;    /* assignment target */
    FreyaIrExpr *range_end; /* for loop upper bound */
    FreyaVec branches;    /* FreyaIrBranch for if */
    FreyaVec body;        /* FreyaIrStmt* for while/for */
    FreyaVec arms;        /* FreyaIrMatchArm for match */
    FreyaVec select_arms; /* FreyaIrSelectArm for select */
    FreyaVec type_args;   /* iterator method type arguments */
    FreyaOp op;           /* compound assignment operator */
    int is_compound;
    int iterable_kind;    /* FreyaIterableKind, filled by checker */
    int is_captured;      /* mutable variable captured by a lambda:
                             cell storage */
    const char *resolved_name; /* iterator next function, or trait
                                  operator function for compound assign */
    const char *trait_name; /* checker: trait dispatch pending or done */
    FreyaVec bindings; /* FreyaIrBinding for destructuring variable */
    size_t dynamic_slot;   /* vtable slot of next for a dynamic iterator */
};

typedef struct {
    const char *name;
    FreyaSpan span;
    FreyaIrType *type; /* element type when is_variadic; local is type[] */
    int is_mutable;
    int is_reference;
    int is_captured;
    FreyaIrExpr *default_value; /* literal default, or NULL */
    int is_variadic; /* last parameter, collects trailing arguments */
} FreyaIrParam;

/* One trait bound on a type parameter: T: Show, T: Iterator<integer>.
   trait_name is the internal qualified name after loading. */
typedef struct {
    const char *trait_name;
    const char *module_alias; /* qualifier before module resolution */
    FreyaVec type_args;       /* FreyaIrType* */
    FreyaSpan span;
} FreyaIrBound;

typedef struct {
    const char *name;
    FreyaSpan span;
    FreyaVec bounds; /* FreyaIrBound */
} FreyaIrTypeParam;

struct FreyaIrFunction {
    const char *name;
    FreyaSpan span;
    int is_pub;
    const char *file; /* defining module path, for diagnostics */
    FreyaVec type_params; /* FreyaIrTypeParam */
    FreyaVec params; /* FreyaIrParam */
    FreyaVec captures; /* FreyaIrCapture for lambdas */
    FreyaIrType *return_type;
    int return_is_reference;
    FreyaVec body; /* FreyaIrStmt* */
    int inline_hint; /* inline() 1, noinline() -1, neither 0 */
    int is_method; /* lowered implement method: self writes back */
    int is_lambda;
    int is_generator; /* generator function/lambda: yield, Iterator<T> */
    int is_async; /* async function/lambda: await, Future<T> */
    /* FFI declaration: unsafe foreign function with no body.
       foreign_library is the dlopen name ("c" for the process
       C library) and foreign_symbol the C symbol. */
    int is_foreign;
    int is_foreign_variadic; /* foreign declaration ends in ... */
    const char *foreign_library;
    const char *foreign_symbol;
    /* Native function: declared in source with native function, or
       synthesized for a native registered through the embedding
       API. native_name is the registration name; native_index
       selects the registered native callback. */
    int is_native;
    const char *native_name;
    size_t native_index;
    int has_body; /* 0 for a trait method signature without a default */
    /* Native testing: a test block, or the per-file setup/teardown
       block, lowered to a void function with an internal name that
       no source identifier can spell. test_name is the display name
       from test "...":; test_skip marks test "..." skip:. */
    int is_test;
    int test_skip;
    const char *test_name;
    const char *comment_output; /* expected example stdout */
    int is_setup;
    int is_teardown;
    /* Class sugar: a method declared in a class body. is_pub is
       then member visibility (private by default); methods in a
       separate implement block are not class members and gain no
       private access. A constructor is a static method named
       new; a property setter is named $set$<property>. */
    int is_class_member;
    int is_static;
    int is_constructor;
    int is_property;
    int is_property_setter;
    int in_entry_module; /* stamped by the loader on merged functions */
    /* Declared unsafe: every call site must be inside an unsafe
       expression, and the function cannot be used as a value.
       The body is not implicitly unsafe. */
    int is_unsafe;
    /* Stamped by the loader when the defining module was loaded
       through a std::<name> import. Only such functions may call
       the hidden std.* primitives. */
    int in_stdlib_module;
};

typedef struct {
    const char *name;
    FreyaSpan span;
    FreyaIrType *type;
    int is_pub; /* struct fields are public; class fields are
                   private unless declared public */
    int is_reference;
    int is_mutable;
    FreyaIrExpr *initializer; /* field initializer, or NULL */
} FreyaIrStructField;

typedef struct FreyaIrStructDecl {
    const char *name;
    FreyaSpan span;
    int is_pub;
    const char *file; /* defining module path, for diagnostics */
    FreyaVec type_params; /* FreyaIrTypeParam */
    FreyaVec fields; /* FreyaIrStructField */
    int is_builtin; /* synthetic Pair declaration */
    FreyaRepresentation representation; /* REPRESENTATION
                      layout declared on the structure */
    int is_class; /* declared with class: struct plus member
                     visibility, constructor, static methods,
                     and properties; values are struct values */
} FreyaIrStructDecl;

typedef struct {
    const char *name;
    FreyaSpan span;
    FreyaIrType *payload; /* NULL for a unit variant */
} FreyaIrEnumVariant;

typedef struct FreyaIrEnumDecl {
    const char *name;
    FreyaSpan span;
    int is_pub;
    int is_builtin; /* synthetic Maybe declaration */
    const char *file;
    FreyaVec type_params; /* FreyaIrTypeParam */
    FreyaVec variants;    /* FreyaIrEnumVariant */
} FreyaIrEnumDecl;

typedef struct {
    FreyaIrType *receiver;
    FreyaSpan span;
    const char *file;
    FreyaVec type_params; /* FreyaIrTypeParam */
    FreyaVec methods;     /* FreyaIrFunction */
    const char *trait_name; /* NULL for an inherent implement */
    const char *trait_module_alias;
    FreyaVec trait_args; /* FreyaIrType* for implement Iterator<integer> for T */
    int is_class_body; /* inherent implement desugared from a class body;
                          only its methods see private members */
} FreyaIrImplementDecl;

typedef struct {
    const char *name;
    FreyaSpan span;
    int is_pub;
    int is_builtin; /* synthetic Add/Eq/Iterator/... declaration */
    const char *file;
    FreyaVec type_params; /* FreyaIrTypeParam */
    /* Supertraits as written: trait Named: Show + Eq. A bound on
       this trait implies each supertrait, and an implement of this
       trait requires an implement of each supertrait for the same
       receiver. */
    FreyaVec supertraits; /* FreyaIrBound */
    FreyaVec methods;     /* FreyaIrFunction; has_body = default method */
} FreyaIrTraitDecl;

typedef struct {
    const char *name;
    FreyaSpan span;
    int is_pub;
    const char *file;
    FreyaIrType *type;
} FreyaIrAliasDecl;

typedef struct {
    const char *name;
    FreyaSpan span;
    int is_pub;
    const char *file;
    FreyaIrType *type;
    FreyaIrExpr *value;
} FreyaIrConstantDecl;

typedef struct {
    FreyaVec functions; /* FreyaIrFunction */
    FreyaVec structs;   /* FreyaIrStructDecl */
    FreyaVec enums;     /* FreyaIrEnumDecl */
    FreyaVec implement_blocks;     /* FreyaIrImplementDecl */
    FreyaVec traits;    /* FreyaIrTraitDecl */
    FreyaVec aliases;   /* FreyaIrAliasDecl */
    FreyaVec constants; /* FreyaIrConstantDecl */
} FreyaIrProgram;

/* Builder: typed node construction in the arena. Nodes are
   zero-initialized with their vec fields ready to push and
   the sentinel fields (core_method, variant_index) set. */
FreyaIrType *freya_ir_type_new(FreyaArena *arena, FreyaTypeKind kind,
                               FreyaSpan span);
FreyaIrExpr *freya_ir_expr_new(FreyaArena *arena, FreyaExprKind kind,
                               FreyaSpan span);
FreyaIrStmt *freya_ir_stmt_new(FreyaArena *arena, FreyaStmtKind kind,
                               FreyaSpan span);
FreyaIrPattern *freya_ir_pattern_new(FreyaArena *arena,
                                     FreyaPatternKind kind,
                                     FreyaSpan span);
void freya_ir_program_init(FreyaIrProgram *program);

/* Lowering: checked, monomorphized AST to IR. The one place
   that reads the AST on behalf of the compiler. */
void freya_ir_lower_program(FreyaArena *arena,
                            const FreyaProgram *program,
                            FreyaIrProgram *out);

/* Verifier: validates the invariants above, appending a
   diagnostic per violation. Returns 1 when the IR is valid. */
int freya_ir_verify(FreyaArena *arena, const FreyaIrProgram *program,
                    FreyaDiagList *diags);

/* Printer: deterministic text dump of the IR, one declaration
   per block, for freya disasm --ir. */
void freya_ir_print(const FreyaIrProgram *program, FILE *out);

/* Type names for IR types, same spellings as the AST helpers. */
char *freya_ir_type_name(const FreyaIrType *type, char *buffer,
                         size_t size);
char *freya_ir_type_mangled_name(const FreyaIrType *type,
                                 char *buffer, size_t size);
int freya_ir_type_equal(const FreyaIrType *a, const FreyaIrType *b);

#endif
