#ifndef FREYA_VALUE_H
#define FREYA_VALUE_H

#include <stddef.h>
#include <stdint.h>

#include "parser/ast.h"

/* Runtime values and single-threaded reference counting.
 *
 * Ownership discipline, applied everywhere in the VM:
 * - Every FreyaValue obtained from a constructor, freya_value_retain,
 *   or expression evaluation is an owned reference. Its owner must
 *   either release it exactly once with freya_value_release or
 *   transfer ownership to a binding, array element, struct field, or
 *   caller, after which the previous owner must not release it.
 * - Strings and arrays are heap objects with a reference count;
 *   retaining increments it, releasing decrements it and frees the
 *   object (releasing its elements first, for arrays) at zero.
 * - Structs copy by value: retaining a struct allocates a fresh field
 *   array and retains every field; releasing a struct releases every
 *   field and frees the field array. A struct value therefore owns
 *   its field array exclusively.
 * - Scalars (int, float, bool, void) own nothing; retain and release
 *   are no-ops for them.
 * - Reference cycles are collected automatically by the cycle
 *   collector in runtime/gc.h (Bacon-Rajan trial deletion) on top of
 *   the counts: acyclic objects still free deterministically at
 *   zero, unreachable cycles are reclaimed without user action, and
 *   no weak references are needed for correctness.
 * - Counting is single-threaded and non-atomic. Concurrent execution
 *   would require atomic counts or a tracing collector; neither is
 *   implied by this implementation.
 *
 * The parser/checker arena is separate: it holds the AST and types,
 * is bounded by source size, and is freed whole after the run. Only
 * runtime heap values are reference-counted. */

typedef struct FreyaString FreyaString;
typedef struct FreyaArray FreyaArray;

/* Tagged value: scalars are stored inline, strings and arrays are
   heap objects, and a struct value owns its field array. The union
   keeps stack copies small; kind says which member is active. */
typedef struct FreyaValue {
    FreyaTypeKind kind;
    union {
        int64_t int_value;
        uint64_t uint_value; /* u64 */
        double float_value;
        int bool_value;
        FreyaString *string;
        FreyaArray *array;
        struct {
            const FreyaStructDecl *struct_decl;
            struct FreyaValue *struct_fields; /* owned, struct only */
        };
        struct {
            size_t tuple_length;
            struct FreyaValue *tuple_fields; /* owned, tuple only */
        };
        struct {
            const FreyaEnumDecl *enum_decl;
            size_t enum_variant;
            struct FreyaValue *enum_payload; /* owned slot, enum only */
        };
        struct {
            int64_t range_start;
            int64_t range_end;
            int range_inclusive;
        };
    };
} FreyaValue;

struct FreyaString {
    size_t refcount;
    size_t length;
    char data[]; /* length bytes plus a NUL terminator */
};

/* Cycle-collector colors; see runtime/gc.h. */
typedef enum FreyaGcColor {
    FREYA_GC_BLACK = 0, /* live or not a possible root */
    FREYA_GC_GRAY,      /* in the trial-deletion subgraph */
    FREYA_GC_WHITE,     /* proven garbage, being collected */
    FREYA_GC_PURPLE     /* possible root, buffered for collection */
} FreyaGcColor;

struct FreyaArray {
    size_t refcount;
    size_t length;
    size_t gc_trial;  /* trial count during collection */
    int gc_color;     /* FreyaGcColor */
    int gc_buffered;  /* present in the possible-roots buffer */
    FreyaValue items[];
};

FreyaValue freya_value_void(void);
FreyaValue freya_value_int(int64_t number);
FreyaValue freya_value_float(double number);
FreyaValue freya_value_bool(int boolean);
/* Sized numerics: i32/u32 share int_value (u32 zero-extended),
   u64 uses uint_value, f32 stores the exact float in float_value. */
FreyaValue freya_value_sized_int(FreyaTypeKind kind, int64_t number);
FreyaValue freya_value_u64(uint64_t number);
FreyaValue freya_value_f32(float number);
FreyaValue freya_value_char(uint32_t codepoint);

/* Owned results; the caller must release or transfer them. */
FreyaValue freya_value_string(const char *data, size_t length);
FreyaValue freya_value_string_concat(const FreyaValue *left,
                                     const FreyaValue *right);
FreyaValue freya_value_array(size_t length); /* elements are void */
FreyaValue freya_value_struct(const FreyaStructDecl *decl);
FreyaValue freya_value_tuple(size_t length); /* elements are void */
FreyaValue freya_value_enum(const FreyaEnumDecl *decl, size_t variant,
                            FreyaValue payload); /* takes payload */
FreyaValue freya_value_range(int64_t start, int64_t end, int inclusive);
/* Heap-array-backed function, iterator, or cell value; items void. */
FreyaValue freya_value_heap(FreyaTypeKind kind, size_t length);

/* Returns a new owned reference to the same value: strings and arrays
   share the object, structs copy their fields. The argument is
   borrowed and remains owned by the caller. */
FreyaValue freya_value_retain(FreyaValue value);

/* Consumes one owned reference. Releasing a void/scalar value is a
   no-op, so error paths can release unconditionally. */
void freya_value_release(FreyaValue value);

/* Test/diagnostic counters, never shown in program output: heap
   objects (strings, arrays, struct field arrays, enum payload slots) alive,
   and total heap objects allocated since process start. */
size_t freya_runtime_live_objects(void);
size_t freya_runtime_total_allocations(void);

/* Frees one runtime heap object and updates the live counter. Used
   by the cycle collector, which frees garbage directly instead of
   through reference counts. */
void freya_runtime_free_object(void *ptr);

#endif
