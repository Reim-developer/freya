#ifndef FREYA_VALUE_H
#define FREYA_VALUE_H

#include <stddef.h>
#include <stdint.h>

#include "parser/ast.h"

/* Runtime values and single-threaded reference counting.
 *
 * Ownership discipline, applied everywhere in the interpreter:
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
 * - Reference cycles are not collected. A cycle reachable only from
 *   itself keeps its counts above zero and leaks until process exit.
 *   There is no cycle collector and no weak reference in this version.
 * - Counting is single-threaded and non-atomic. Concurrent execution
 *   would require atomic counts or a tracing collector; neither is
 *   implied by this implementation.
 *
 * The parser/checker arena is separate: it holds the AST and types,
 * is bounded by source size, and is freed whole after the run. Only
 * runtime heap values are reference-counted. */

typedef struct FreyaString FreyaString;
typedef struct FreyaArray FreyaArray;

typedef struct FreyaValue {
    FreyaTypeKind kind;
    int64_t int_value;
    double float_value;
    int bool_value;
    FreyaString *string;
    FreyaArray *array;
    const FreyaStructDecl *struct_decl;
    struct FreyaValue *struct_fields; /* owned field array, struct only */
} FreyaValue;

struct FreyaString {
    size_t refcount;
    size_t length;
    char data[]; /* length bytes plus a NUL terminator */
};

struct FreyaArray {
    size_t refcount;
    size_t length;
    FreyaValue items[];
};

FreyaValue freya_value_void(void);
FreyaValue freya_value_int(int64_t number);
FreyaValue freya_value_float(double number);
FreyaValue freya_value_bool(int boolean);

/* Owned results; the caller must release or transfer them. */
FreyaValue freya_value_string(const char *data, size_t length);
FreyaValue freya_value_string_concat(const FreyaValue *left,
                                     const FreyaValue *right);
FreyaValue freya_value_array(size_t length); /* elements are void */
FreyaValue freya_value_struct(const FreyaStructDecl *decl);

/* Returns a new owned reference to the same value: strings and arrays
   share the object, structs copy their fields. The argument is
   borrowed and remains owned by the caller. */
FreyaValue freya_value_retain(FreyaValue value);

/* Consumes one owned reference. Releasing a void/scalar value is a
   no-op, so error paths can release unconditionally. */
void freya_value_release(FreyaValue value);

/* Test/diagnostic counters, never shown in program output: heap
   objects (strings, arrays, struct field arrays) currently alive,
   and total heap objects allocated since process start. */
size_t freya_runtime_live_objects(void);
size_t freya_runtime_total_allocations(void);

#endif
