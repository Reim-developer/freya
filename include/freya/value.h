#ifndef FREYA_VALUE_H
#define FREYA_VALUE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "freya/core.h"
#include "freya/ir.h"

/* Declaration types are defined by the parser AST; runtime values
   only borrow pointers to them, so forward declarations keep the
   runtime library free of a parser dependency. */
/* Struct and enum declarations are IR declarations: values
   borrow them from the compiled program. */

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
 * - Scalars (integer, float, boolean, void) own nothing; retain and release
 *   are no-ops for them. An enum whose payload is a single
 *   word - a scalar (void, integer, float, i32, u32, u64,
 *   f32, character, or boolean), a ptr, or a shared heap
 *   object (string, array, map, set, function, iterator,
 *   dynamic, cell, future, task, channel, join handle, or
 *   callback, a SHARED array, map, set, or dynamic among
 *   them) - carries the payload inside the value itself,
 *   in the word the payload slot pointer would occupy, with
 *   the payload kind and SHARED form in the padding after
 *   kind: construction,
 *   retain, and release allocate nothing, and retain and
 *   release adjust only the payload refcount, exactly as
 *   retaining or releasing the payload itself would. A
 *   mutating path walk materializes a private payload slot
 *   before writing through it, so a store through a
 *   reference binding is never observable through a copy
 *   taken before the promotion. An enum with any wider
 *   payload (struct, tuple, nested enum, or range) owns a
 *   one-slot payload array, exactly as a struct owns its
 *   field array. A reference payload also keeps the slot:
 *   it names a place, and readers follow it to its pointee.
 * - A wider-payload enum built directly into a structure
 *   field, or retained as one, fuses its payload slot
 *   into the tail of the structure field array
 *   allocation instead: the field array carries one
 *   extra slot per fused field, the enum field points
 *   into that tail, and the structure
 *   value records the tail count in its padding word.
 *   Releasing the structure releases the payload contents
 *   and pools the whole allocation once; the fused enum
 *   release never pools the tail slot. A tail-fused enum
 *   lives only in that field slot: a retained copy of
 *   the enum allocates its own payload storage - the
 *   slab below for a tuple or structure payload, a
 *   private payload slot otherwise - and a take that
 *   moves the enum out of its field
 *   materializes a private slot before the enum
 *   escapes, so no tail slot is ever pooled under a
 *   live enum. A retained structure copy fuses at most
 *   thirty-one such fields into its tail, as construction
 *   does; a wider field past the cap retains into the
 *   slab below or a private slot, and a copy past the
 *   bulk depth bound keeps the worklist private slots.
 *   A retained tuple copy fuses at most thirty-one
 *   range or nested-enumeration fields the same way,
 *   into the tail of a slab allocation whose header
 *   the tuple names in value_aux, so the tuple
 *   release pools the whole slab, tail included; a
 *   structure or tuple payload field retains into
 *   its own slab, one allocation either way. A tuple
 *   built directly with wider-payload enumeration
 *   elements fuses every such element, at most
 *   thirty-one, into the same slab tail at construction,
 *   a structure or tuple payload included: the
 *   payload construction still allocates its fields,
 *   and only the enumeration slot joins the tuple
 *   slab instead of allocating on its own.
 * - A retained enum whose payload is a tuple or a
 *   structure fuses its payload slot into the payload
 *   field slab instead: one allocation carries the
 *   payload fields and the payload slot. A tuple slab
 *   leads with its header, then the slot, then the
 *   fields, then the fused tail slots of its range
 *   and nested-enumeration fields, and the tuple
 *   records its slot distance
 *   back to the header as a slab tuple does, the header
 *   count being that one tuple owner. A structure slab
 *   needs no header: the fields lead and the slot sits
 *   in the one-slot fused tail the structure records in
 *   its padding word, so every structure release pools
 *   the whole slab exactly as it pools a fused tail,
 *   and the slab structure carries no fused field of
 *   its own, each fused field of the source retaining
 *   into its own slab or private slot. The fused enum
 *   may live anywhere an enum value lives - the operand
 *   stack, an array element, another owner - because
 *   the slab lives exactly as long as the payload in
 *   the slot: releasing the enum releases the payload,
 *   whose release pools the whole slab, slot included,
 *   and the fused release never pools the slot
 *   separately. A payload moved out of the enum carries
 *   the slab with it, and materializing the enum copies
 *   the payload value into a private slot and voids the
 *   slab slot, leaving the slab to the payload. An enum
 *   built directly over a tuple or structure
 *   construction takes the same slab at construction,
 *   and a wider-payload enumeration element or field
 *   of that payload construction fuses into the slab
 *   tail past the payload fields, at most thirty-one:
 *   a structure slab then records one plus the fused
 *   count in its padding word, the enumeration slot
 *   leading the tail, so the structure release pools
 *   fields, slot, and fused tails together.
 * - An array built directly with wider-payload
 *   enumeration elements fuses at most thirty-one of
 *   their payload slots into the tail of its own
 *   allocation, past the usable capacity: the array
 *   value records the tail count under
 *   FREYA_ARRAY_TAIL_TAG in value_aux, capacity counts
 *   usable and tail slots together so pooling and
 *   byte accounting stay exact, and growth moves the
 *   tail past the new usable capacity and repoints
 *   every fused element at its moved slot. A retained
 *   copy of the array shares the spine and its tail
 *   exactly as it shares the items; a copy-on-write
 *   spine copy, and a keys, values, or elements
 *   snapshot, carries the same tail into the fresh
 *   allocation, fusing at most thirty-one range or
 *   nested-enumeration elements in destination order
 *   whether the source held them fused or behind
 *   private slots, and retaining every other element
 *   into its own storage. An element moved out
 *   of the array, or promoted to a reference place,
 *   materializes a private payload slot before it
 *   escapes, so no tail slot is ever pooled or moved
 *   under a live enumeration outside the items.
 * - A tuple built by freya_value_tuple_array or
 *   freya_value_tuple_slab shares one
 *   slab allocation with its sibling tuples: the slab
 *   header slot carries a reference count of the tuples
 *   naming it, and each tuple records in value_aux the
 *   slot distance from its fields back to that header.
 *   Releasing such a tuple releases its fields and drops
 *   the slab count; the last sibling pools the slab. A
 *   tuple that moves out of the array therefore keeps the
 *   slab alive exactly as long as it lives, and a retained
 *   copy allocates private field storage as any tuple copy
 *   does. An ordinary tuple carries zero in value_aux and
 *   owns its field array outright. The slab may carry a
 *   tail of payload slots past every tuple's fields, one
 *   per range or nested-enumeration field the caller
 *   fuses into it: such a field is a fused enumeration
 *   pointing into the tail, exactly as a retained tuple
 *   copy fuses the same fields into its slab tail, so
 *   the last sibling pools the tail with the slab and a
 *   field moved out materializes a private slot before
 *   it escapes. The descriptors may land in any strided
 *   slots their owner keeps - array items, or the key,
 *   element, or value slots of a cloned collection -
 *   and the slab follows the descriptors, never the
 *   container allocation, so container growth,
 *   compaction, and sharing move descriptors alone and
 *   never repoint a field.
 * - A structure built by freya_value_struct_array shares
 *   one slab allocation with its sibling structures of
 *   the same declaration, exactly as a tuple array
 *   shares its slab: the header slot carries a
 *   reference count of the structures naming it, and
 *   each structure records under FREYA_STRUCT_SLAB_TAG
 *   in value_aux the slot distance from its fields back
 *   to that header, in place of the fused tail count an
 *   ordinary structure records there. Releasing such a
 *   structure releases its fields and drops the slab
 *   count; the last sibling pools the slab, its tail
 *   of fused range and nested-enumeration field
 *   payload slots included. A structure that moves out
 *   of the array therefore keeps the slab alive exactly
 *   as long as it lives, and a retained copy allocates
 *   private field storage as any structure copy does,
 *   fusing its wider-payload enumeration fields into
 *   its own tail there. The slab is new storage, never
 *   the source storage a copy was made from, so a place
 *   write through a slab structure lands in that
 *   structure alone. The descriptors may land in
 *   any strided slots their owner keeps - array
 *   items, or the value slots of a cloned map whose
 *   values are structures of one declaration - and
 *   the slab follows the descriptors, never the
 *   container allocation, so container growth,
 *   compaction, and sharing move descriptors alone
 *   and never repoint a field.
 * - Reference cycles are collected automatically by the cycle
 *   collector in freya/gc.h (Bacon-Rajan trial deletion) on top of
 *   the counts: acyclic objects still free deterministically at
 *   zero, unreachable cycles are reclaimed without user action, and
 *   no weak references are needed for correctness.
 * - Counting is single-threaded and non-atomic. Each OS thread
 *   owns an isolated heap and values cross threads only as deep
 *   copies, so no count is shared -- with one exception: string
 *   literals live in the compiled program's constant pool, which
 *   every thread VM of that program reads. At the first
 *   thread_spawn the pool's strings are immortalized (their
 *   refcount is set to FREYA_REFCOUNT_IMMORTAL and retain/release
 *   become no-ops), so the shared count is never touched again;
 *   the literals then live until process exit, bounded by the
 *   program's literal bytes. Programs that never spawn a thread
 *   keep ordinary counts and free their constants with the
 *   compiled program.
 *
 * The parser/checker arena is separate: it holds the AST and types,
 * is bounded by source size, and is freed whole after the run. Only
 * runtime heap values are reference-counted. */

typedef struct FreyaString FreyaString;
typedef struct FreyaArray FreyaArray;

/* A refcount at or above this threshold is immortal: retain and
   release are no-ops. The threshold is the top bit so the JIT's
   inline retain can test it with a sign check. Only string
   literals in a compiled program's constant pool are ever
   immortalized, at the first thread_spawn (see above); a count
   can never reach the threshold by incrementing. */
#define FREYA_REFCOUNT_IMMORTAL (SIZE_MAX / 2 + 1)

/* The value_aux marker of a SHARED array, map, set, or
   dynamic value. The bare form carries zero. A SHARED array
   value points at a one-slot shell whose item is the backing
   bare array, so growth replaces the backing and every alias
   observes it through the stable shell; SHARED map and set
   values use the collection shell directly, and a SHARED
   dynamic value is the trait object heap value itself. A
   SHARED container or dynamic payload of an enumeration
   rides inline like any other single-word payload, with
   the form encoded in the inline marker below. */
#define FREYA_VALUE_SHARED 1u

/* The inline enum marker offset of a SHARED payload: the
   marker is the payload kind plus one, plus this offset
   when the payload is a SHARED array, map, set, or
   dynamic, so the payload form survives the round trip
   through the enum value with no payload slot. Kinds stay
   below 32 (the array-like mask assert below), so the
   kind is the marker minus one masked to five bits and
   the form is the bit above them. */
#define FREYA_ENUM_INLINE_SHARED 32u

/* A borrowed dynamic splice (see src/jit/inline.c) moves
   the concrete self out of the dynamic value into the
   inline self slot for the body and marks the kept dynamic
   value in its inline local with this value_aux tag plus
   the self slot index, so the frame cleanup that releases
   the slots on an error exit first moves self back into
   the dynamic value, exactly as the splice exit does. The
   tag only ever sits in that inline local copy, never in a
   value the program can name; the exit restores the
   ordinary shared marker before releasing the dynamic
   value. */
#define FREYA_JIT_DYNAMIC_BORROW_TAG 0xB0000000u

/* The value_aux marker of an enum whose payload slot is
   fused into storage another value owns: the tail of the
   containing structure field array, or the slab the
   payload fields live in. The marker is the all-ones
   word so native marker checks that decode an inline
   payload kind from it fall back to the shared handlers
   instead of decoding a kind no payload can have. */
#define FREYA_ENUM_FUSED_PAYLOAD UINT32_MAX

/* The value_aux tag of a bare array whose allocation
   carries fused enumeration payload slots in its tail,
   past the usable capacity; the low five bits are the
   tail count, at most thirty-one. The bare form carries
   zero and the SHARED form FREYA_VALUE_SHARED, so the
   tag never collides with either. */
#define FREYA_ARRAY_TAIL_TAG 0xA0000000u

/* The fused payload tail bound of a bare array, the
   construction bound every tail-fusing copy shares. */
#define FREYA_ARRAY_TAIL_MAX 31u

/* The value_aux tag of a structure whose fields live in
   a slab shared with its sibling structures (see the
   ownership note above); the low thirty-one bits are
   the slot distance from the fields back to the slab
   header. An ordinary structure records a fused tail
   count there instead, at most thirty-two, so the tag
   never collides with it. */
#define FREYA_STRUCT_SLAB_TAG 0x80000000u

/* Tagged value: scalars are stored inline, strings and arrays are
   heap objects, and a struct value owns its field array. The union
   keeps stack copies small; kind says which member is active. */
typedef struct FreyaValue {
    FreyaTypeKind kind;
    /* Padding after kind, so the value stays 32 bytes and
       every other offset is unchanged. For an enum it is
       the inline single-word payload kind plus one, plus
       FREYA_ENUM_INLINE_SHARED for a SHARED payload, zero
       when the payload lives in the owned slot, or
       FREYA_ENUM_FUSED_PAYLOAD when the payload slot is
       fused into a structure field array tail or a
       payload slab. For a structure it is the count of
       fused payload slots in that tail, zero for an
       ordinary field array, or FREYA_STRUCT_SLAB_TAG
       with the slot distance back to a shared slab
       header; a structure that is itself
       an enumeration payload counts its own payload
       slot at the head of the tail, plus any fused
       field slots past it. For
       a tuple it is the slot distance from the fields
       back to a shared slab header, zero for an ordinary
       tuple. For a bare array it is zero, or
       FREYA_ARRAY_TAIL_TAG with the fused tail count in
       the low bits. Native code that synthesizes a scalar
       writes kind and the payload word and may leave
       this field stale, which is why every reader
       checks kind first. Constructors zero it through
       freya_value_void. */
    uint32_t value_aux;
    union {
        int64_t integer_value;
        uint64_t uint_value; /* u64 */
        double float_value;
        int boolean_value;
        FreyaString *string;
        FreyaArray *array;
        struct {
            const FreyaIrStructDecl *struct_decl;
            struct FreyaValue *struct_fields; /* owned, struct only */
        };
        struct {
            size_t tuple_length;
            struct FreyaValue *tuple_fields; /* owned, tuple only */
        };
        struct {
            const FreyaIrEnumDecl *enum_decl;
            size_t enum_variant;
            struct FreyaValue *enum_payload; /* owned slot, enum only */
        };
        struct {
            const FreyaIrEnumDecl *enum_inline_decl;
            size_t enum_inline_variant;
            /* The single-word payload, in the slot pointer's
               word: integer_value, uint_value, or float_value
               of a scalar payload, normalized on construction
               (boolean 0 or 1, i32 sign-extended, u32 and
               character zero-extended, void zero), or the
               heap object pointer of a shared payload. */
            uint64_t enum_inline_bits;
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
    size_t capacity; /* bytes usable in data, excluding the NUL */
    /* The map hash of the bytes, cached by the first hash
       computation, or 0 while uncomputed. A string whose
       hash is exactly 0 therefore recomputes on every use
       and stays correct; every other string hashes its
       bytes once, however often it is a map key, a set
       element, or a nested key part. Strings are immutable
       except the uniquely owned append, which resets the
       cache. An immortal literal is never written: after
       the first thread_spawn its header is shared by every
       thread VM, so its hash computes without caching
       unless a cache landed before the spawn. */
    uint64_t hash;
    char data[1]; /* capacity bytes plus a NUL terminator follow */
};

/* Cycle-collector colors; see freya/gc.h. */
typedef enum FreyaGcColor {
    FREYA_GC_BLACK = 0, /* live or not a possible root */
    FREYA_GC_GRAY,      /* in the trial-deletion subgraph */
    FREYA_GC_WHITE,     /* proven garbage, being collected */
    FREYA_GC_PURPLE     /* possible root, buffered for collection */
} FreyaGcColor;

/* Field offsets are baked into JIT native code (refcount 0,
   length 8, gc_color 24, gc_buffered 28, items 40); the static
   assertions in src/jit/helpers.c pin them. */
struct FreyaArray {
    size_t refcount;
    size_t length;
    size_t gc_trial;  /* trial count during collection */
    int gc_color;     /* FreyaGcColor */
    int gc_buffered;  /* present in the possible-roots buffer */
    size_t capacity;  /* slots allocated; slots at or past length
                         are unspecified, so the collector and
                         release only ever walk length elements,
                         and writers store before growing length */
    FreyaValue items[1]; /* capacity values follow the header */
};

static inline int freya_value_is_shared(const FreyaValue *value) {
    return value->value_aux == FREYA_VALUE_SHARED &&
           (value->kind == FREYA_TYPE_ARRAY ||
            value->kind == FREYA_TYPE_MAP ||
            value->kind == FREYA_TYPE_SET ||
            value->kind == FREYA_TYPE_DYNAMIC);
}

/* The backing bare array of a SHARED array value, borrowed;
   a bare array value itself. Every array reader resolves
   through here, and every shared mutation writes the grown
   backing back into the shell slot. */
static inline const FreyaValue *freya_array_backing(
    const FreyaValue *value) {
    if (value->kind == FREYA_TYPE_ARRAY &&
        value->value_aux == FREYA_VALUE_SHARED) {
        return &value->array->items[0];
    }
    return value;
}

static inline size_t freya_array_length(const FreyaValue *value) {
    return freya_array_backing(value)->array->length;
}

static inline const FreyaValue *freya_array_items(
    const FreyaValue *value) {
    return freya_array_backing(value)->array->items;
}

/* The fused payload tail count of a bare array value,
   zero for an ordinary or SHARED array. The tail slots
   are the last slots of the allocation, past the usable
   capacity capacity minus this count. */
static inline size_t freya_value_array_tail_count(
    const FreyaValue *value) {
    if (value->kind != FREYA_TYPE_ARRAY ||
        (value->value_aux & 0xFFFFFFE0u) !=
            FREYA_ARRAY_TAIL_TAG) {
        return 0;
    }
    return value->value_aux & 0x1Fu;
}


/* Scalar constructors are inline: they run per bytecode
   instruction in the VM hot loop. */
static inline FreyaValue freya_value_void(void) {
    FreyaValue value;
    memset(&value, 0, sizeof value);
    value.kind = FREYA_TYPE_VOID;
    return value;
}
static inline FreyaValue freya_value_integer(int64_t number) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_INTEGER;
    value.integer_value = number;
    return value;
}
static inline FreyaValue freya_value_float(double number) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_FLOAT;
    value.float_value = number;
    return value;
}
static inline FreyaValue freya_value_boolean(int boolean) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_BOOLEAN;
    value.boolean_value = boolean;
    return value;
}
/* Sized numerics: i32/u32 share integer_value (u32 zero-extended),
   u64 uses uint_value, f32 stores the exact float in float_value. */
static inline FreyaValue freya_value_sized_integer(FreyaTypeKind kind,
                                               int64_t number) {
    FreyaValue value = freya_value_void();
    value.kind = kind;
    value.integer_value = number;
    return value;
}
static inline FreyaValue freya_value_u64(uint64_t number) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_U64;
    value.uint_value = number;
    return value;
}
static inline FreyaValue freya_value_f32(float number) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_F32;
    value.float_value = (double)number;
    return value;
}
static inline FreyaValue freya_value_character(uint32_t codepoint) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_CHARACTER;
    value.integer_value = (int64_t)codepoint;
    return value;
}

/* Owned results; the caller must release or transfer them. */
FreyaValue freya_value_string(const char *data, size_t length);
/* String of length bytes with the writable buffer handed out, so
   join, replace, case mapping, and reverse fill the result in
   place instead of building a temporary and copying it. The
   caller fills exactly length bytes before the value escapes;
   the NUL terminator is already set. */
FreyaValue freya_value_string_buffer(size_t length, char **data_out);
/* Transit adoption for a channel leaf value: the sender
   allocates one plain malloc block shaped exactly like the
   receiver heap object (header, capacity rounded by the
   capacity helpers below, payload filled), and the receiver
   adopts it as its own object in one step instead of copying
   out of a serialized tree into a second allocation. The
   block is unaccounted while in transit, like serialized
   bytes; adoption charges this thread's live-object, total
   allocation, and byte counters exactly as a pool allocation
   of the same capacity would, so the later release (pool or
   free, by exact capacity class) balances on the receiving
   thread. The caller sets refcount 1, length, capacity,
   and the cached hash (0 while uncomputed) and fills the
   payload before the block crosses; adoption
   runs the collector allocation hook on the receiving
   thread, as every fresh heap object does. */
size_t freya_value_string_capacity_for(size_t length);
size_t freya_value_array_capacity_for(size_t length);
FreyaValue freya_value_string_adopt(FreyaString *string);
FreyaValue freya_value_array_adopt(FreyaArray *array,
                                   FreyaTypeKind kind);
FreyaValue freya_value_string_concat(const FreyaValue *left,
                                     const FreyaValue *right);
FreyaValue freya_value_array(size_t length); /* elements are void */
/* Array whose length slots are uninitialized: the caller stores
   every slot before the value escapes or any allocation can
   collect. For suspended-stack snapshots that memcpy over the
   whole array, where zeroing first is pure waste. */
FreyaValue freya_value_array_raw(size_t length);
/* Array whose length slots are uninitialized, as
   freya_value_array_raw, carrying tail fused payload
   slots past the usable capacity, at most
   FREYA_ARRAY_TAIL_MAX: capacity counts usable and
   tail slots together, the value records the tail
   count under FREYA_ARRAY_TAIL_TAG, and *tail_out
   receives the tail slots, likewise uninitialized,
   for the caller to fuse enumeration payloads into
   before the array escapes or any allocation can
   collect; a tail of zero leaves *tail_out NULL and
   the value an ordinary bare array. */
FreyaValue freya_value_array_raw_tail(size_t length,
                                      size_t tail,
                                      FreyaValue **tail_out);
/* Array of length void elements with room for capacity elements
   (capacity is raised to length when smaller). */
FreyaValue freya_value_array_with_capacity(size_t length,
                                           size_t capacity);
/* Grows a uniquely owned array in place to hold at least
   min_capacity elements, doubling capacity. The array object may
   move: every other copy of the value must already be accounted
   for by the caller (the copy-on-write uniqueness proof in the
   VM), and the collector's root buffer is updated here. Slots
   past length are unspecified. A fused payload tail moves
   past the new usable capacity and every fused element is
   repointed at its moved tail slot. A no-op when the usable
   capacity already suffices. */
void freya_value_array_reserve(FreyaValue *value, size_t min_capacity);
/* Consumes both operands. When left is uniquely owned
   (refcount 1) the bytes are appended in place, growing capacity
   geometrically; otherwise a fresh string is allocated and
   neither operand is modified. */
FreyaValue freya_value_string_append(FreyaValue left, FreyaValue right);
FreyaValue freya_value_struct(const FreyaIrStructDecl *decl);
/* Builds a structure from count stack values in source
   order, fusing wider-payload enum fields into the tail
   of the field array allocation. Operands is the
   BUILD_STRUCT_FUSED operand list after the structure
   index and count: count u16 destination field indexes,
   a u16 fused count (at most 31), then per fused field a
   u16 stack position, a u16 enum index into enums, and
   a u16 variant. The value at a fused position is the
   enum payload itself; it moves into the tail slot and
   the destination field receives the fused enum. Every
   other value moves into its field exactly as
   BUILD_STRUCT moves it. A descriptor naming a position,
   enum, or variant out of range, or a repeated position,
   is ignored and its value moves as an ordinary field,
   so hostile bytecode cannot build a fused enum that
   points outside the allocation. */
FreyaValue freya_value_struct_fused(
    const FreyaIrStructDecl *decl,
    const FreyaIrEnumDecl *const *enums, size_t enum_count,
    const FreyaValue *values, const uint8_t *operands,
    uint16_t count);
/* Builds a tuple from count stack values in order,
   fusing wider-payload enum elements into the tail of
   the tuple slab allocation - header, fields, tail -
   the slab a retained tuple copy builds. Operands is
   the BUILD_TUPLE_FUSED operand list after the count:
   a u16 fused count (at most 31), then per fused
   element a u16 stack position, a u16 enum index into
   enums, and a u16 variant. The value at a fused
   position is the enum payload itself; it moves into
   the tail slot and the element receives the fused
   enum. Every other value moves into its element
   exactly as BUILD_TUPLE moves it. A descriptor
   naming a position, enum, or variant out of range,
   or a repeated position, is ignored and its value
   moves as an ordinary element, so hostile bytecode
   cannot build a fused enum that points outside the
   allocation. */
FreyaValue freya_value_tuple_fused(
    const FreyaIrEnumDecl *const *enums, size_t enum_count,
    const FreyaValue *values, const uint8_t *operands,
    uint16_t count);
/* Builds an array from count stack values in order,
   fusing wider-payload enum elements into the tail of
   the array allocation, past the usable capacity.
   Operands is the BUILD_ARRAY_FUSED operand list after
   the count: a u16 fused count (at most 31), then per
   fused element a u16 stack position, a u16 enum index
   into enums, and a u16 variant, exactly as
   freya_value_tuple_fused reads them. The value at a
   fused position is the enum payload itself; it moves
   into the tail slot and the element receives the
   fused enum. Every other value moves into its element
   exactly as BUILD_ARRAY moves it. A descriptor naming
   a position, enum, or variant out of range, or a
   repeated position, is ignored and its value moves as
   an ordinary element, so hostile bytecode cannot
   build a fused enum that points outside the
   allocation. */
FreyaValue freya_value_array_fused(
    const FreyaIrEnumDecl *const *enums, size_t enum_count,
    const FreyaValue *values, const uint8_t *operands,
    uint16_t count);
/* Builds an enumeration whose payload is a tuple or
   structure construction, from the count stack values
   of that construction in source order, fusing the
   payload slot into the payload field slab - header,
   slot, fields, tail for a tuple; fields, slot, tail
   for a structure - the slab a retained enumeration
   copy builds. A NULL struct_decl is the tuple form:
   values are the tuple elements in order and operands
   is a u16 fused count (at most 31) and its triples,
   exactly as freya_value_tuple_fused reads them, the
   fused element payloads landing in the slab tail.
   Otherwise values are structure field values in
   source order and operands is count u16 destination
   field indexes, then the fused count and triples,
   exactly as freya_value_struct_fused reads them, the
   fused field payloads landing in the tail past the
   enumeration slot. Invalid descriptors are ignored
   as in those constructors, and a field index out of
   range drops its value as BUILD_STRUCT_FUSED drops
   it, so hostile bytecode cannot build a fused enum
   that points outside the allocation. */
FreyaValue freya_value_enum_fused(
    const FreyaIrEnumDecl *decl, size_t variant,
    const FreyaIrStructDecl *struct_decl,
    const FreyaIrEnumDecl *const *enums, size_t enum_count,
    const FreyaValue *values, const uint8_t *operands,
    uint16_t count);
FreyaValue freya_value_tuple(size_t length); /* elements are void */
/* Array of count tuples of length fields each, sharing one
   slab allocation for every tuple's fields instead of one
   field allocation per tuple: two heap objects however
   many tuples the array holds. The tuple descriptors land
   in the array items and *fields_out receives the slab
   field slots, count * length uninitialized values in
   tuple order, for the caller to fill every one before
   the array escapes or any allocation can collect; an
   empty array allocates no slab and *fields_out is NULL.
   The slab carries tail further slots past the fields,
   and *tail_out receives them, likewise uninitialized,
   for the caller to fuse range and nested-enumeration
   field payloads into instead of retaining each behind
   a private slot; a tail of zero leaves *tail_out NULL.
   The array carries room for capacity items, raised to
   count when smaller, so a copy that grows by one
   element needs no second allocation for the spare
   slot. The caller keeps count * length below
   UINT32_MAX, the bound the per-tuple slab distance in
   value_aux encodes, and falls back to
   freya_value_tuple past it. */
FreyaValue freya_value_tuple_array(size_t count, size_t length,
                                   size_t tail, size_t capacity,
                                   FreyaValue **fields_out,
                                   FreyaValue **tail_out);
/* The slab of freya_value_tuple_array without the
   array: count tuple descriptors of length fields
   land in the strided slots at descriptors, sharing
   one slab allocation for every tuple's fields, with
   tail further slots past the fields for fused range
   and nested-enumeration field payloads. *fields_out
   receives the slab field slots, count * length
   uninitialized values in tuple order, and *tail_out
   the tail slots, likewise uninitialized, or NULL
   when tail is zero; the caller fills every field
   and fuses every tail slot before any descriptor
   escapes or any allocation can collect. A count of
   zero allocates nothing and leaves both outputs
   NULL. The caller keeps count * length below
   UINT32_MAX, the bound the per-tuple slab distance
   in value_aux encodes, and owns exactly the count
   descriptor references the slab header counts. */
void freya_value_tuple_slab(size_t length, size_t count,
                            size_t tail,
                            FreyaValue *descriptors,
                            size_t descriptor_stride,
                            FreyaValue **fields_out,
                            FreyaValue **tail_out);
/* Array of count structures of one declaration, sharing
   one slab allocation for every structure's fields
   instead of one field allocation per structure, the
   structure form of freya_value_tuple_array: two heap
   objects however many structures the array holds.
   The structure descriptors land in the array items
   and *fields_out receives the slab field slots,
   count * fields uninitialized values in structure
   order, for the caller to fill every one before the
   array escapes or any allocation can collect; an
   empty array allocates no slab and *fields_out is
   NULL. The slab carries tail further slots past the
   fields, and *tail_out receives them, likewise
   uninitialized, for the caller to fuse range and
   nested-enumeration field payloads into instead of
   retaining each behind a private slot; a tail of
   zero leaves *tail_out NULL. The array carries room
   for capacity items, raised to count when smaller.
   The caller keeps count * fields below the slab
   distance bound the tagged value_aux encodes - the
   distance fits the low thirty-one bits - and falls
   back to retaining each structure past it. */
FreyaValue freya_value_struct_array(
    const FreyaIrStructDecl *decl, size_t count,
    size_t tail, size_t capacity,
    FreyaValue **fields_out, FreyaValue **tail_out);
/* The slab of freya_value_struct_array without the
   array: count structure descriptors of one
   declaration land in the strided slots at
   descriptors, sharing one slab allocation for
   every structure's fields, with tail further slots
   past the fields for fused range and
   nested-enumeration field payloads. *fields_out
   receives the slab field slots, count * fields
   uninitialized values in structure order, and
   *tail_out the tail slots, likewise
   uninitialized, or NULL when tail is zero; the
   caller fills every field and fuses every tail
   slot before any descriptor escapes or any
   allocation can collect. A count of zero
   allocates nothing and leaves both outputs NULL.
   The caller keeps count * fields below the slab
   distance bound, as for freya_value_struct_array,
   and owns exactly the count descriptor references
   the slab header counts. */
void freya_value_struct_slab(
    const FreyaIrStructDecl *decl, size_t count,
    size_t tail, FreyaValue *descriptors,
    size_t descriptor_stride, FreyaValue **fields_out,
    FreyaValue **tail_out);
FreyaValue freya_value_enum(const FreyaIrEnumDecl *decl, size_t variant,
                            FreyaValue payload); /* takes payload */
/* Whether this enum carries its single-word payload inline
   (see the ownership note above). The collector, the
   mutating path walk, and native code ask before touching
   the slot word, which holds the payload itself, not a
   pointer to a payload slot, when this is true. */
static inline int freya_value_enum_is_inline(
    const FreyaValue *value) {
    return value->kind == FREYA_TYPE_ENUM &&
           value->value_aux != 0 &&
           value->value_aux != FREYA_ENUM_FUSED_PAYLOAD;
}
/* Whether this enum carries its payload slot fused into
   storage another value owns (see the ownership note
   above). The slot pointer is real, but the slot storage
   belongs to the containing allocation: releasing the
   enum releases the payload contents and never pools
   the slot. */
static inline int freya_value_enum_is_fused(
    const FreyaValue *value) {
    return value->kind == FREYA_TYPE_ENUM &&
           value->value_aux == FREYA_ENUM_FUSED_PAYLOAD;
}
/* Whether a tuple field retains into a slab tail: a
   slotted enumeration over a range or a nested
   enumeration, the payloads with no field allocation
   of their own for a slab to absorb the slot into.
   A structure or tuple payload retains into its slab
   at its turn, one allocation either way, and a
   single-word or reference payload keeps the private
   slot rules of the structure tail. The retained
   tuple copy and the tuple spine - an array clone
   and an entries snapshot - share this test, so a
   field fuses the same way however its tuple copy
   is built. */
static inline int freya_value_enum_tail_candidate(
    const FreyaValue *value) {
    FreyaTypeKind payload;
    if (value->kind != FREYA_TYPE_ENUM ||
        freya_value_enum_is_inline(value)) {
        return 0;
    }
    payload = value->enum_payload->kind;
    return payload == FREYA_TYPE_ENUM ||
           payload == FREYA_TYPE_RANGE;
}
/* The payload value, borrowed: for an inline payload the
   reconstructed single-word value, for a slotted payload a
   copy of the slot contents with any reference-promotion
   wrapper followed to the place it names. A heap payload in
   the result is borrowed from the enum; retain it to own
   it, and never release the borrowed copy. This is the one
   payload reader: direct enum_payload dereferences outside
   value.c and the collector would read the payload itself
   as a slot pointer for an inline enum. */
static inline FreyaValue freya_value_enum_payload_borrowed(
    const FreyaValue *value) {
    if (freya_value_enum_is_inline(value)) {
        FreyaValue payload = freya_value_void();
        payload.kind = (FreyaTypeKind)(
            (value->value_aux - 1) &
            (FREYA_ENUM_INLINE_SHARED - 1));
        payload.value_aux =
            value->value_aux - 1 >= FREYA_ENUM_INLINE_SHARED
                ? FREYA_VALUE_SHARED
                : 0;
        payload.uint_value = value->enum_inline_bits;
        return payload;
    }
    {
        const FreyaValue *slot = value->enum_payload;
        while (slot->kind == FREYA_TYPE_REFERENCE) {
            slot = &slot->array->items[0];
        }
        return *slot;
    }
}
/* Gives an enum value a private payload slot if it carries
   its payload inline or fused into storage another value
   owns, copying the payload and voiding the fused slot
   it leaves behind; a no-op otherwise. The caller owns
   the enum slot being updated in place. After
   materializing, enum_payload is a real owned slot a
   reference promotion may wrap and a store may write
   through, and the enum may escape its containing
   structure or slab. */
void freya_value_enum_materialize_payload(FreyaValue *value);
static inline FreyaValue freya_value_range(int64_t start, int64_t end,
                                           int inclusive) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_RANGE;
    value.range_start = start;
    value.range_end = end;
    value.range_inclusive = inclusive;
    return value;
}
static inline FreyaValue freya_value_ptr(void *pointer) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_PTR;
    value.uint_value = (uint64_t)(uintptr_t)pointer;
    return value;
}
static inline void *freya_value_as_ptr(FreyaValue value) {
    return (void *)(uintptr_t)value.uint_value;
}

/* Heap-array-backed function, iterator, or cell value; items void. */
FreyaValue freya_value_heap(FreyaTypeKind kind, size_t length);

/* Slow paths in value.c: struct/tuple/enum retain (allocating
   copies) and release of a heap object whose count reached zero
   (the count is already decremented) or of struct/tuple/enum
   storage. */
FreyaValue freya_value_retain_slow(FreyaValue value);
void freya_value_release_slow(FreyaValue value);
/* Cycle-collector hook, declared here to avoid a header cycle. */
void freya_gc_on_array_decrement(FreyaArray *array);

/* Array-like kinds share the FreyaArray heap layout. The test is
   a bitmask over kind values: retain, release, and the collector
   run it per value, and a chain of comparisons showed up in
   profiles of collection- and JSON-heavy programs. The assert
   keeps the mask sound if a kind is ever added past 31. */
_Static_assert(FREYA_TYPE_ERROR < 32, "kind mask needs kinds < 32");
static inline int freya_value_is_array_like(FreyaTypeKind kind) {
    const uint32_t mask = (1u << FREYA_TYPE_ARRAY) |
                          (1u << FREYA_TYPE_FUNCTION) |
                          (1u << FREYA_TYPE_ITERATOR) |
                          (1u << FREYA_TYPE_CELL) |
                          (1u << FREYA_TYPE_MAP) |
                          (1u << FREYA_TYPE_SET) |
                          (1u << FREYA_TYPE_DYNAMIC) |
                          (1u << FREYA_TYPE_FUTURE) |
                          (1u << FREYA_TYPE_TASK) |
                          (1u << FREYA_TYPE_CHANNEL) |
                          (1u << FREYA_TYPE_JOIN_HANDLE) |
                          (1u << FREYA_TYPE_CALLBACK) |
                          (1u << FREYA_TYPE_REFERENCE);
    /* The range check keeps a stray kind value (a stack slot the
       JIT left unwritten, say) from shifting past the mask. */
    return (unsigned)kind < 32 && ((mask >> (unsigned)kind) & 1u);
}

/* Whether a payload of this kind fits the enum inline word:
   every scalar below string, ptr, string itself, and every
   array-like kind except reference, whose slot names a
   place readers follow to its pointee. Struct, tuple, enum,
   and range payloads are wider than one word and keep the
   owned slot, as do the non-runtime param and error kinds. */
static inline int freya_value_enum_payload_is_single_word(
    FreyaTypeKind kind) {
    /* Every kind up to array is single-word; struct, enum,
       and range sit between array and function, tuple
       between function and iterator, and param, reference,
       and error above callback. */
    return kind <= FREYA_TYPE_ARRAY ||
           kind == FREYA_TYPE_FUNCTION ||
           (kind >= FREYA_TYPE_ITERATOR &&
            kind <= FREYA_TYPE_PTR) ||
           kind == FREYA_TYPE_CALLBACK;
}

/* freya_value_enum with the single-word payload case
   inline: no slot, no allocation, and no call, exactly the
   value freya_value_enum builds for such a payload (the
   payload word normalized as its inline bits are, a
   SHARED form in the marker offset). A wider payload
   takes freya_value_enum itself. The map
   get/insert/remove option result rides this per call. */
static inline FreyaValue freya_value_enum_inline(
    const FreyaIrEnumDecl *decl, size_t variant,
    FreyaValue payload) {
    FreyaValue value;
    if (!freya_value_enum_payload_is_single_word(payload.kind)) {
        return freya_value_enum(decl, variant, payload);
    }
    value = freya_value_void();
    value.kind = FREYA_TYPE_ENUM;
    value.value_aux =
        (uint32_t)payload.kind + 1 +
        (freya_value_is_shared(&payload)
             ? FREYA_ENUM_INLINE_SHARED
             : 0);
    value.enum_inline_decl = decl;
    value.enum_inline_variant = variant;
    switch (payload.kind) {
    case FREYA_TYPE_VOID:
        value.enum_inline_bits = 0;
        break;
    case FREYA_TYPE_BOOLEAN:
        value.enum_inline_bits = payload.boolean_value != 0 ? 1 : 0;
        break;
    case FREYA_TYPE_I32:
        value.enum_inline_bits =
            (uint64_t)(int64_t)(int32_t)payload.integer_value;
        break;
    case FREYA_TYPE_U32:
    case FREYA_TYPE_CHARACTER:
        value.enum_inline_bits = (uint32_t)payload.integer_value;
        break;
    default:
        value.enum_inline_bits = payload.uint_value;
        break;
    }
    return value;
}

/* Returns a new owned reference to the same value: strings and arrays
   share the object, structs copy their fields. The argument is
   borrowed and remains owned by the caller. Scalar and shared
   heap retains are inline; they run per local load in the VM.
   An enum retain goes through the slow path in C - the JIT
   retains an inline payload natively - so this function
   stays small in the VM dispatch loop. */
static inline FreyaValue freya_value_retain(FreyaValue value) {
    if (value.kind < FREYA_TYPE_STRING) {
        return value; /* scalar: nothing to retain */
    }
    if (value.kind == FREYA_TYPE_STRING) {
        if (value.string->refcount < FREYA_REFCOUNT_IMMORTAL) {
            value.string->refcount++;
        }
        return value;
    }
    if (freya_value_is_array_like(value.kind)) {
        if (value.array->refcount < FREYA_REFCOUNT_IMMORTAL) {
            value.array->refcount++;
        }
        return value;
    }
    if (value.kind == FREYA_TYPE_STRUCT ||
        value.kind == FREYA_TYPE_TUPLE ||
        value.kind == FREYA_TYPE_ENUM) {
        return freya_value_retain_slow(value);
    }
    return value;
}

/* Consumes one owned reference. Releasing a void/scalar value is a
   no-op, so error paths can release unconditionally. */
static inline void freya_value_release(FreyaValue value) {
    if (value.kind < FREYA_TYPE_STRING) {
        return; /* scalar: nothing to release */
    }
    if (value.kind == FREYA_TYPE_STRING) {
        if (value.string->refcount >= FREYA_REFCOUNT_IMMORTAL ||
            --value.string->refcount != 0) {
            return;
        }
    } else if (freya_value_is_array_like(value.kind)) {
        if (value.array->refcount >= FREYA_REFCOUNT_IMMORTAL) {
            return;
        }
        if (--value.array->refcount != 0) {
            freya_gc_on_array_decrement(value.array);
            return;
        }
    } else if (value.kind != FREYA_TYPE_STRUCT &&
               value.kind != FREYA_TYPE_TUPLE &&
               value.kind != FREYA_TYPE_ENUM) {
        return;
    }
    freya_value_release_slow(value);
}

/* The payload as a new owned reference: the borrowed
   payload retained, so a scalar copies and a heap payload
   shares its object. */
static inline FreyaValue freya_value_enum_payload_retained(
    const FreyaValue *value) {
    return freya_value_retain(
        freya_value_enum_payload_borrowed(value));
}

/* Test/diagnostic counters, never shown in program output: heap
   objects (strings, arrays, struct field arrays, enum payload
   slots) alive, and total heap object allocations since process
   start. Small dead objects are pooled for reuse (bounded free
   lists per size class in value.c); pooled storage is not alive,
   and reuse counts as an allocation, so both counters describe
   objects, not malloc traffic. */
size_t freya_runtime_live_objects(void);
/* Frees this thread's allocation pools; worker threads call it
   before exiting. */
void freya_runtime_release_pools(void);
size_t freya_runtime_total_allocations(void);
/* Container items and fields the bulk teardown walk
   released inline instead of through a worklist frame, on
   this thread. */
size_t freya_runtime_bulk_release_items(void);
/* Fields and payloads the bulk retain walk copied inline
   instead of through a worklist frame, on this thread. */
size_t freya_runtime_bulk_retain_items(void);

/* Returns dead heap storage to the allocation pools (or to free
   above the largest pool class) and updates the live counter.
   Used by the cycle collector, which reclaims garbage directly
   instead of through reference counts. The caller has already
   released every owned reference the storage held: pooled
   storage holds no owned references and is fully reinitialized
   on reuse. Slot storage is the field/payload array of a struct,
   tuple, or enum with count values; array storage is a whole
   array-like object whose capacity selects its pool class. */
void freya_runtime_pool_slots(void *ptr, size_t count);
void freya_runtime_pool_array(FreyaArray *array);
/* Pools a tuple's field storage after its fields released:
   an ordinary tuple pools its field array, a slab tuple
   drops the slab count and only the last sibling pools
   the slab. Returns whether storage pooled, so the cycle
   collector counts a slab once, as the one heap object
   it is. Used by the release walk and the collector. */
int freya_runtime_pool_tuple_storage(FreyaValue value);
/* Pools a structure's field storage after its fields
   released: an ordinary structure pools its field
   array and fused tail together, a slab structure
   drops the slab count and only the last sibling
   pools the slab. Returns whether storage pooled, so
   the cycle collector counts a slab once, as the one
   heap object it is. Used by the release walk and
   the collector. */
int freya_runtime_pool_struct_storage(FreyaValue value);

/* Pool hook for heap objects that own synchronized native state
   (Channel, JoinHandle). The VM layer registers one hook at
   startup; it runs exactly once for every array-like object
   whose storage is being pooled or freed, whether the last
   reference was released or the cycle collector reclaimed it,
   with the object's items still readable. The hook identifies
   its objects by address. Registration is process-global and
   must happen before any such value exists. */
typedef void (*FreyaArrayPoolHook)(FreyaArray *array);
void freya_value_set_pool_hook(FreyaArrayPoolHook hook);

/* Embedding memory accounting, per thread: the cap bounds live
   runtime heap bytes on this thread (0 disables it). Exceeding
   the cap is reported through the registered handler, which
   must not return (the embedding layer longjmps to its boundary
   and poisons the VM); with no handler it is fatal like OOM. */
void freya_runtime_set_memory_cap(size_t cap_bytes);
size_t freya_runtime_live_bytes(void);
/* Zeroes accounted live bytes after a memory-cap recovery: the
   breach charge and any pool retention make the counter
   inexact, and the poisoned VM's heap has been unwound. */
void freya_runtime_reset_accounting(void);
typedef void (*FreyaMemoryCapHandler)(void *userdata);
void freya_runtime_set_memory_cap_handler(FreyaMemoryCapHandler handler,
                                          void *userdata);

#endif
