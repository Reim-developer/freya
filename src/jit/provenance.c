#include <stdlib.h>
#include <string.h>

#include "jit/internal.h"

/* Closure provenance for candidate naming. Program-order
   provenance: a local remembers what was last stored into
   it, and the operand stack simulation carries that entry
   through loads and stores. An entry names a closure
   candidate directly (a MAKE_CLOSURE index), indirectly
   (a call result, resolved through the callee RETURN; a
   parameter or capture slot, resolved through the call
   sites and MAKE_CLOSURE sites that fill it), or a place:
   the element entries of an array, tuple, structure,
   enumeration payload, map, or trait object vtable built
   or mutated in view of the scan, so a closure read out
   of a container or field, or a trait method read out of
   a dynamic value, names its candidate too. Provenance
   flows through factories returning factories, closures
   returning closures, containers returned by factories,
   and closures passed as arguments or captures.
   Control flow joins, rebinding, mutation through an
   alias, a conditional factory returning a different
   closure than the candidate, and every other way the
   actual value can differ from the candidate are exactly
   what the run-time guard at the splice site checks, so
   this scan only has to be right often enough to name
   the hot closure; a wrong candidate is a guard miss on
   the shared path, never a wrong body. A slot or factory
   filled with up to eight different closures names all
   eight, in filling program order, and the site splices
   behind chained guards, so no named filling pays the
   shared path; a ninth filling guard-misses every guard.
   The guards run in that same order, so the first filling
   pays no miss and each later filling pays one guard
   check per earlier candidate - a few comparisons against
   the shared helper call it replaces. A call result
   travels through the simulation unresolved and resolves
   only where a candidate is actually named - a CALL_VALUE
   or CALL_DYNAMIC operand, a place read, or a RETURN -
   so compiling a caller never analyzes callees whose
   results are not called. Factory return chains resolve
   iteratively over an explicit heap stack, so a chain of
   any length keeps its candidate; only genuinely nested
   resolution (a candidate named inside a scan that a
   resolution started) recurses, bounded by the nesting
   cap below at the price of a lost candidate. */
typedef struct {
    /* >= 0: closure or trait method function index.
       -1: unknown. <= -2: call result of -(prov + 2).
       PROV_PARAM / PROV_CAPTURE: the owner slot below. */
    int32_t prov;
    int32_t owner;
    int32_t slot;
    /* Place descriptor index, or -1. */
    int32_t place;
    int64_t const_int;
    const char *const_str;
    size_t const_str_len;
    uint8_t has_const;
    uint8_t has_const_str;
    /* The place elements are trait vtable method indexes. */
    uint8_t dynamic;
} ProvEntry;

/* Up to FREYA_JIT_INLINE_MAX_CANDIDATES distinct
   resolved candidates for one value: the closures or
   concrete types a slot or factory is filled with, in
   program order. */
typedef struct {
    ProvEntry entries[FREYA_JIT_INLINE_MAX_CANDIDATES];
    size_t count;
} ProvSet;

#define PROV_PARAM (-1000000000)
#define PROV_CAPTURE (-1000000001)
#define FREYA_JIT_PROVENANCE_MAX_NESTING 64
#define FREYA_JIT_PROVENANCE_MAX_ELEMS 256
#define FREYA_JIT_PROVENANCE_MAX_RETURNS 8

typedef struct {
    ProvEntry *elems;
    /* Map keys parallel to elems, or NULL. */
    ProvEntry *keys;
    size_t count;
} ProvPlace;

typedef struct {
    int32_t function;
    int32_t slot;
    int capture;
    uint8_t state; /* 0 unknown, 1 resolving, 2 resolved */
    ProvSet set;
} ProvSlot;

/* One site that can fill a parameter or capture slot: a
   direct or method call of target in caller, or a
   MAKE_CLOSURE of target when capture is set. */
typedef struct {
    int32_t target;
    int32_t caller;
    int capture;
} ProvFillSite;

typedef struct {
    const FreyaCompiledProgram *program;
    /* Per function: the candidates its RETURN carries. */
    ProvSet *return_set;
    /* Per function: 0 unknown, 1 resolving, 2 resolved. */
    uint8_t *resolved;
    ProvPlace *places;
    size_t place_count;
    size_t place_capacity;
    ProvSlot *slots;
    size_t slot_count;
    size_t slot_capacity;
    /* Filling-site index over the whole program, built
       once on the first slot search: a search for every
       filling scans the whole program when only one
       exists, so the index keeps that at one decode of
       every chunk per provenance scan instead of one per
       slot. */
    ProvFillSite *fill_sites;
    size_t fill_count;
    size_t fill_capacity;
    int fill_indexed;
} Provenance;

/* A search for the entries call or MAKE_CLOSURE sites
   fill into a parameter or capture slot: the first
   FREYA_JIT_INLINE_MAX_CANDIDATES distinct informative
   entries in program order. */
typedef struct {
    int32_t function;
    int32_t slot;
    int capture;
    ProvEntry entries[FREYA_JIT_INLINE_MAX_CANDIDATES];
    size_t count;
} ProvCollect;

static ProvEntry prov_unknown(void) {
    ProvEntry entry;
    memset(&entry, 0, sizeof entry);
    entry.prov = -1;
    entry.owner = -1;
    entry.slot = -1;
    entry.place = -1;
    return entry;
}

static int prov_informative(ProvEntry entry) {
    /* Indirect entries count: a call result or a slot marker
       resolves to the candidate it names. */
    return entry.prov != -1 || entry.place >= 0;
}

static ProvSet prov_set_empty(void) {
    ProvSet set;
    memset(&set, 0, sizeof set);
    return set;
}

/* Adds a resolved entry to a set when it is informative
   and distinct from the candidate already named. */
static void prov_set_add(ProvSet *set, ProvEntry entry) {
    size_t i;
    if (!prov_informative(entry) ||
        set->count >= FREYA_JIT_INLINE_MAX_CANDIDATES) {
        return;
    }
    for (i = 0; i < set->count; i++) {
        if (set->entries[i].prov == entry.prov &&
            set->entries[i].place == entry.place &&
            set->entries[i].dynamic == entry.dynamic) {
            return;
        }
    }
    set->entries[set->count++] = entry;
}

static void prov_set_merge(ProvSet *set, ProvSet other) {
    size_t i;
    for (i = 0; i < other.count; i++) {
        prov_set_add(set, other.entries[i]);
    }
}

static void provenance_scan(Provenance *provenance,
                            size_t function_index,
                            size_t max_stack,
                            const int32_t *depths,
                            FreyaJitCandidates *candidates,
                            ProvCollect *collect,
                            ProvEntry *return_entries,
                            size_t return_capacity,
                            size_t *return_count,
                            unsigned nesting);
static ProvSet provenance_resolve_set(Provenance *provenance,
                                        ProvEntry entry,
                                        unsigned nesting);
static ProvEntry provenance_resolve(Provenance *provenance,
                                    ProvEntry entry,
                                    unsigned nesting);
static ProvSet provenance_return_set(Provenance *provenance,
                                       size_t function_index,
                                       unsigned nesting);
static ProvSet provenance_slot_set(Provenance *provenance,
                                     int32_t function,
                                     int32_t slot, int capture,
                                     unsigned nesting);

static int32_t prov_place_new(Provenance *provenance, size_t count,
                              int with_keys) {
    ProvPlace *place;
    size_t i;
    if (count > FREYA_JIT_PROVENANCE_MAX_ELEMS) {
        return -1;
    }
    if (provenance->place_count == provenance->place_capacity) {
        size_t capacity = provenance->place_capacity == 0
                              ? 16
                              : provenance->place_capacity * 2;
        ProvPlace *grown = (ProvPlace *)realloc(
            provenance->places, capacity * sizeof *grown);
        if (grown == NULL) {
            return -1;
        }
        provenance->places = grown;
        provenance->place_capacity = capacity;
    }
    place = &provenance->places[provenance->place_count];
    place->elems = (ProvEntry *)malloc(
        (count == 0 ? 1 : count) * sizeof *place->elems);
    place->keys = with_keys
                      ? (ProvEntry *)malloc(
                            (count == 0 ? 1 : count) *
                            sizeof *place->keys)
                      : NULL;
    if (place->elems == NULL || (with_keys && place->keys == NULL)) {
        free(place->elems);
        free(place->keys);
        return -1;
    }
    for (i = 0; i < count; i++) {
        place->elems[i] = prov_unknown();
        if (place->keys != NULL) {
            place->keys[i] = prov_unknown();
        }
    }
    place->count = count;
    return (int32_t)provenance->place_count++;
}

/* A copy of a place descriptor, optionally resized: place
   mutation clones, so an entry another local still names
   keeps the elements it was built with. */
static int32_t prov_place_clone(Provenance *provenance,
                                int32_t source, size_t count) {
    int with_keys = source >= 0 &&
                    provenance->places[source].keys != NULL;
    int32_t index = prov_place_new(provenance, count, with_keys);
    ProvPlace *place;
    size_t copy;
    if (index < 0 || source < 0) {
        return index;
    }
    place = &provenance->places[index];
    copy = provenance->places[source].count;
    if (copy > count) {
        copy = count;
    }
    memcpy(place->elems, provenance->places[source].elems,
           copy * sizeof *place->elems);
    if (place->keys != NULL) {
        memcpy(place->keys, provenance->places[source].keys,
               copy * sizeof *place->keys);
    }
    return index;
}

static int prov_key_equal(ProvEntry left, ProvEntry right) {
    if (left.has_const && right.has_const) {
        return left.const_int == right.const_int;
    }
    if (left.has_const_str && right.has_const_str) {
        return left.const_str_len == right.const_str_len &&
               memcmp(left.const_str, right.const_str,
                      left.const_str_len) == 0;
    }
    return 0;
}

static int prov_key_known(ProvEntry entry) {
    return entry.has_const || entry.has_const_str;
}

/* The candidate an entry names, or -1. */
static int32_t prov_candidate(Provenance *provenance,
                              ProvEntry entry, unsigned nesting) {
    ProvEntry resolved =
        provenance_resolve(provenance, entry, nesting);
    if (resolved.dynamic) {
        return -1;
    }
    return resolved.prov >= 0 ? resolved.prov : -1;
}

/* The entry at one place element, or unknown. An unknown
   index names the common candidate when every element
   resolves to the same closure - an array of counters
   indexed by a variable - and nothing otherwise. */
static ProvEntry prov_elem(Provenance *provenance, ProvEntry entry,
                           int64_t index, int index_known,
                           unsigned nesting) {
    ProvEntry resolved =
        provenance_resolve(provenance, entry, nesting);
    ProvPlace *place;
    if (resolved.place < 0) {
        return prov_unknown();
    }
    place = &provenance->places[resolved.place];
    if (index_known) {
        if (index < 0 || (uint64_t)index >= place->count) {
            return prov_unknown();
        }
        return place->elems[index];
    }
    if (place->count > 0) {
        /* Resolution can grow the descriptor arena and move
           it; the element array itself never moves. */
        ProvEntry *elems = place->elems;
        size_t count = place->count;
        int32_t candidate =
            prov_candidate(provenance, elems[0], nesting + 1);
        size_t i;
        if (candidate < 0) {
            return prov_unknown();
        }
        for (i = 1; i < count; i++) {
            if (prov_candidate(provenance, elems[i],
                               nesting + 1) != candidate) {
                return prov_unknown();
            }
        }
        entry = prov_unknown();
        entry.prov = candidate;
        return entry;
    }
    return prov_unknown();
}

static ProvEntry prov_map_elem(Provenance *provenance,
                               ProvEntry entry, ProvEntry key,
                               unsigned nesting) {
    ProvEntry resolved =
        provenance_resolve(provenance, entry, nesting);
    ProvPlace *place;
    size_t i;
    if (resolved.place < 0 ||
        provenance->places[resolved.place].keys == NULL) {
        return prov_elem(provenance, entry, 0, 0, nesting);
    }
    place = &provenance->places[resolved.place];
    if (prov_key_known(key)) {
        for (i = 0; i < place->count; i++) {
            if (prov_key_equal(place->keys[i], key)) {
                return place->elems[i];
            }
        }
        return prov_unknown();
    }
    return prov_elem(provenance, entry, 0, 0, nesting);
}

/* Stores value into a place path below entry, cloning each
   descriptor on the path. Any step the scan cannot name
   exactly - a variable index, an unknown map key - drops
   the place, and the guard covers the rest. */
static ProvEntry prov_place_set(Provenance *provenance,
                                ProvEntry entry,
                                const FreyaChunk *chunk,
                                size_t steps_offset,
                                uint16_t steps, uint16_t step,
                                ProvEntry *index_entries,
                                size_t *index_at, ProvEntry value,
                                unsigned nesting) {
    uint8_t kind;
    uint16_t field;
    ProvEntry resolved;
    int32_t place_index;
    ProvPlace *place;
    ProvEntry elem;
    if (step >= steps) {
        return value;
    }
    kind = chunk->code[steps_offset + (size_t)step * 3];
    field = freya_jit_read_u16(chunk,
                               steps_offset + (size_t)step * 3 + 1);
    resolved = provenance_resolve(provenance, entry, nesting);
    if (kind == 3) {
        ProvEntry key = index_entries[(*index_at)++];
        size_t i;
        if (!prov_key_known(key)) {
            entry = prov_unknown();
            return entry;
        }
        place_index = prov_place_clone(
            provenance, resolved.place,
            resolved.place >= 0
                ? provenance->places[resolved.place].count
                : 0);
        if (place_index < 0) {
            return prov_unknown();
        }
        place = &provenance->places[place_index];
        if (place->keys == NULL) {
            return prov_unknown();
        }
        for (i = 0; i < place->count; i++) {
            if (prov_key_equal(place->keys[i], key)) {
                break;
            }
        }
        if (i == place->count) {
            int32_t grown = prov_place_clone(provenance,
                                             place_index,
                                             place->count + 1);
            if (grown < 0) {
                return prov_unknown();
            }
            place_index = grown;
            place = &provenance->places[place_index];
            place->keys[i] = key;
        }
        elem = prov_place_set(provenance, place->elems[i], chunk,
                              steps_offset, steps, step + 1,
                              index_entries, index_at, value,
                              nesting);
        provenance->places[place_index].elems[i] = elem;
        entry = prov_unknown();
        entry.place = place_index;
        return entry;
    }
    {
        int64_t index;
        if (kind == 1) {
            ProvEntry index_entry = index_entries[(*index_at)++];
            if (!index_entry.has_const) {
                return prov_unknown();
            }
            index = index_entry.const_int;
        } else if (kind == 2) {
            index = 0;
        } else {
            index = field;
        }
        if (index < 0 ||
            index >= FREYA_JIT_PROVENANCE_MAX_ELEMS) {
            return prov_unknown();
        }
        place_index = prov_place_clone(
            provenance, resolved.place,
            resolved.place >= 0 &&
                    provenance->places[resolved.place].count >
                        (size_t)index
                ? provenance->places[resolved.place].count
                : (size_t)index + 1);
        if (place_index < 0) {
            return prov_unknown();
        }
        elem = prov_place_set(
            provenance,
            provenance->places[place_index].elems[index], chunk,
            steps_offset, steps, step + 1, index_entries,
            index_at, value, nesting);
        provenance->places[place_index].elems[index] = elem;
        entry = prov_unknown();
        entry.place = place_index;
        entry.dynamic = resolved.dynamic;
        return entry;
    }
}

/* Resolves an entry to its direct candidates or places,
   following call results through RETURN entries and
   parameter or capture slots through their filling sites.
   The return and slot chains are iterative
   (provenance_return_set, provenance_slot_set); the
   nesting cap bounds only the C recursion through nested
   scans. */
static ProvSet provenance_resolve_set(Provenance *provenance,
                                        ProvEntry entry,
                                        unsigned nesting) {
    ProvSet set = prov_set_empty();
    size_t i;
    if (entry.prov >= 0 || entry.prov == -1) {
        prov_set_add(&set, entry);
        return set;
    }
    if (entry.prov == PROV_PARAM || entry.prov == PROV_CAPTURE) {
        if (nesting > FREYA_JIT_PROVENANCE_MAX_NESTING) {
            return set;
        }
        set = provenance_slot_set(provenance, entry.owner,
                                    entry.slot,
                                    entry.prov == PROV_CAPTURE,
                                    nesting);
    } else {
        set = provenance_return_set(
            provenance, (size_t)(-entry.prov - 2), nesting);
    }
    if (entry.place >= 0) {
        for (i = 0; i < set.count; i++) {
            set.entries[i].place = entry.place;
            set.entries[i].dynamic = entry.dynamic;
        }
    }
    return set;
}

/* The first candidate an entry names, for the scans that
   only need one: a place element, a common candidate. */
static ProvEntry provenance_resolve(Provenance *provenance,
                                    ProvEntry entry,
                                    unsigned nesting) {
    ProvSet set =
        provenance_resolve_set(provenance, entry, nesting);
    if (set.count > 0) {
        return set.entries[0];
    }
    entry.prov = -1;
    return entry;
}

/* Analyzes and scans one function when it can carry
   provenance at all. A generator or async call packages
   an Iterator or a Future, never the closure itself; a
   foreign or native callee has no chunk to scan. */
static void provenance_scan_function(Provenance *provenance,
                                     size_t function_index,
                                     FreyaJitCandidates *candidates,
                                     ProvCollect *collect,
                                     ProvEntry *return_entries,
                                     size_t return_capacity,
                                     size_t *return_count,
                                     unsigned nesting) {
    const FreyaCompiledFunction *function;
    FreyaJitKind kind = FREYA_JIT_NONE;
    size_t max_stack = 0;
    int32_t *depths;
    if (function_index >= provenance->program->function_count) {
        return;
    }
    function = &provenance->program->functions[function_index];
    if (function->is_generator || function->is_async ||
        function->is_foreign || function->is_native ||
        function->chunk.count == 0) {
        return;
    }
    depths = (int32_t *)malloc(function->chunk.count *
                               sizeof *depths);
    if (depths == NULL) {
        return;
    }
    if (freya_jit_analyze(provenance->program, function_index,
                          &kind, &max_stack, depths) &&
        kind != FREYA_JIT_NONE) {
        provenance_scan(provenance, function_index, max_stack,
                        depths, candidates, collect,
                        return_entries, return_capacity,
                        return_count, nesting);
    }
    free(depths);
}

typedef struct {
    size_t function;
    ProvEntry entries[FREYA_JIT_PROVENANCE_MAX_RETURNS];
    size_t count;
    size_t next;
    ProvSet result;
} ProvFrame;

/* The candidates a function RETURN carries, resolved
   through factory chains iteratively: an explicit heap
   stack of functions whose RETURN entries call the next
   factory, so chain length costs heap, not C stack, and
   no layer cap loses the candidate. A frame accumulates
   up to FREYA_JIT_INLINE_MAX_CANDIDATES distinct
   candidates across its RETURN entries - a conditional
   factory returning several closures names them all -
   and a cycle contributes nothing. */
static ProvSet provenance_return_set(Provenance *provenance,
                                       size_t function_index,
                                       unsigned nesting) {
    ProvFrame *stack = NULL;
    size_t stack_count = 0;
    size_t stack_capacity = 0;
    ProvSet result = prov_set_empty();
    if (function_index >= provenance->program->function_count ||
        provenance->resolved[function_index] == 1) {
        return result;
    }
    if (provenance->resolved[function_index] == 2) {
        return provenance->return_set[function_index];
    }
    for (;;) {
        ProvFrame *frame;
        ProvEntry entry;
        if (stack_count == 0) {
            size_t target = function_index;
            if (provenance->resolved[target] != 0) {
                break;
            }
            if (stack_count == stack_capacity) {
                size_t capacity = stack_capacity == 0
                                      ? 16
                                      : stack_capacity * 2;
                ProvFrame *grown = (ProvFrame *)realloc(
                    stack, capacity * sizeof *grown);
                if (grown == NULL) {
                    break;
                }
                stack = grown;
                stack_capacity = capacity;
            }
            frame = &stack[stack_count++];
            frame->function = target;
            frame->count = 0;
            frame->next = 0;
            frame->result = prov_set_empty();
            provenance->resolved[target] = 1;
            provenance_scan_function(
                provenance, target, NULL, NULL, frame->entries,
                FREYA_JIT_PROVENANCE_MAX_RETURNS, &frame->count,
                nesting);
            continue;
        }
        frame = &stack[stack_count - 1];
        if (frame->result.count >=
                FREYA_JIT_INLINE_MAX_CANDIDATES ||
            frame->next >= frame->count) {
            provenance->return_set[frame->function] =
                frame->result;
            provenance->resolved[frame->function] = 2;
            result = frame->result;
            stack_count--;
            if (stack_count == 0) {
                break;
            }
            prov_set_merge(&stack[stack_count - 1].result,
                            result);
            continue;
        }
        entry = frame->entries[frame->next++];
        if (entry.prov <= -2 && entry.prov != PROV_PARAM &&
            entry.prov != PROV_CAPTURE && entry.place < 0) {
            size_t callee = (size_t)(-entry.prov - 2);
            if (callee >= provenance->program->function_count ||
                provenance->resolved[callee] == 1) {
                continue; /* cycle: try the next RETURN */
            }
            if (provenance->resolved[callee] == 2) {
                prov_set_merge(
                    &frame->result,
                    provenance->return_set[callee]);
                continue;
            }
            if (stack_count == stack_capacity) {
                size_t capacity = stack_capacity == 0
                                      ? 16
                                      : stack_capacity * 2;
                ProvFrame *grown = (ProvFrame *)realloc(
                    stack, capacity * sizeof *grown);
                if (grown == NULL) {
                    continue;
                }
                stack = grown;
                stack_capacity = capacity;
            }
            frame = &stack[stack_count++];
            frame->function = callee;
            frame->count = 0;
            frame->next = 0;
            frame->result = prov_set_empty();
            provenance->resolved[callee] = 1;
            provenance_scan_function(
                provenance, callee, NULL, NULL, frame->entries,
                FREYA_JIT_PROVENANCE_MAX_RETURNS, &frame->count,
                nesting);
            continue;
        }
        prov_set_merge(&frame->result,
                        provenance_resolve_set(provenance, entry,
                                                nesting + 1));
    }
    while (stack_count > 0) {
        ProvFrame *frame = &stack[--stack_count];
        if (provenance->resolved[frame->function] == 1) {
            provenance->return_set[frame->function] =
                frame->result;
            provenance->resolved[frame->function] = 2;
        }
    }
    free(stack);
    return result;
}

/* Builds the filling-site index: every direct or method
   call and MAKE_CLOSURE in the program, in program order.
   Decoded, not analyzed, so a slot search only analyzes
   functions that can actually fill the slot. */
static void provenance_fill_index(Provenance *provenance) {
    size_t i;
    if (provenance->fill_indexed) {
        return;
    }
    provenance->fill_indexed = 1;
    for (i = 0; i < provenance->program->function_count; i++) {
        const FreyaChunk *chunk =
            &provenance->program->functions[i].chunk;
        size_t ip = 0;
        while (ip < chunk->count) {
            FreyaOpcode opcode = (FreyaOpcode)chunk->code[ip];
            size_t length =
                freya_bytecode_instruction_length(chunk, ip);
            int capture = -1;
            if (length == 0) {
                break;
            }
            if (opcode == FREYA_OPCODE_MAKE_CLOSURE) {
                capture = 1;
            } else if (opcode == FREYA_OPCODE_CALL ||
                       opcode == FREYA_OPCODE_CALL_METHOD) {
                capture = 0;
            }
            if (capture >= 0) {
                ProvFillSite *site;
                if (provenance->fill_count ==
                    provenance->fill_capacity) {
                    size_t capacity =
                        provenance->fill_capacity == 0
                            ? 64
                            : provenance->fill_capacity * 2;
                    ProvFillSite *grown =
                        (ProvFillSite *)realloc(
                            provenance->fill_sites,
                            capacity * sizeof *grown);
                    if (grown == NULL) {
                        free(provenance->fill_sites);
                        provenance->fill_sites = NULL;
                        provenance->fill_count = 0;
                        provenance->fill_capacity = 0;
                        return;
                    }
                    provenance->fill_sites = grown;
                    provenance->fill_capacity = capacity;
                }
                site = &provenance->fill_sites
                            [provenance->fill_count++];
                site->target =
                    freya_jit_read_u16(chunk, ip + 1);
                site->caller = (int32_t)i;
                site->capture = capture;
            }
            ip += length;
        }
    }
}

static ProvSlot *provenance_slot_record(Provenance *provenance,
                                        int32_t function,
                                        int32_t slot, int capture) {
    size_t i;
    ProvSlot *record;
    for (i = 0; i < provenance->slot_count; i++) {
        record = &provenance->slots[i];
        if (record->function == function && record->slot == slot &&
            record->capture == capture) {
            return record;
        }
    }
    if (provenance->slot_count == provenance->slot_capacity) {
        size_t capacity = provenance->slot_capacity == 0
                              ? 16
                              : provenance->slot_capacity * 2;
        ProvSlot *grown = (ProvSlot *)realloc(
            provenance->slots, capacity * sizeof *grown);
        if (grown == NULL) {
            return NULL;
        }
        provenance->slots = grown;
        provenance->slot_capacity = capacity;
    }
    record = &provenance->slots[provenance->slot_count++];
    record->function = function;
    record->slot = slot;
    record->capture = capture;
    record->state = 0;
    record->set = prov_set_empty();
    return record;
}

typedef struct {
    size_t record;
    ProvEntry raw[FREYA_JIT_INLINE_MAX_CANDIDATES];
    size_t raw_count;
    size_t next;
    int collected;
    ProvSet result;
} ProvSlotFrame;

/* The candidates a parameter or capture slot is filled
   with: the first FREYA_JIT_INLINE_MAX_CANDIDATES
   distinct informative filling sites in program order,
   resolved. A slot filled from another slot follows the
   chain iteratively over an explicit heap stack, each
   frame accumulating its own set, so a chain of any
   length costs heap, not C stack; a cycle contributes
   nothing. A function called with several different
   closures names them all, and the splice site guards
   for each in turn. */
static ProvSet provenance_slot_set(Provenance *provenance,
                                     int32_t function,
                                     int32_t slot, int capture,
                                     unsigned nesting) {
    ProvSlotFrame *stack = NULL;
    size_t stack_count = 0;
    size_t stack_capacity = 0;
    ProvSet result = prov_set_empty();
    ProvSlot *record = provenance_slot_record(provenance, function,
                                              slot, capture);
    if (record == NULL || record->state == 1) {
        return result;
    }
    if (record->state == 2) {
        return record->set;
    }
    for (;;) {
        ProvSlotFrame *frame;
        ProvEntry entry;
        if (stack_count == 0) {
            if (record->state != 0) {
                break;
            }
            if (stack_count == stack_capacity) {
                size_t capacity = stack_capacity == 0
                                      ? 8
                                      : stack_capacity * 2;
                ProvSlotFrame *grown = (ProvSlotFrame *)realloc(
                    stack, capacity * sizeof *grown);
                if (grown == NULL) {
                    break;
                }
                stack = grown;
                stack_capacity = capacity;
            }
            frame = &stack[stack_count++];
            frame->record =
                (size_t)(record - provenance->slots);
            frame->raw_count = 0;
            frame->next = 0;
            frame->collected = 0;
            frame->result = prov_set_empty();
            record->state = 1;
            continue;
        }
        frame = &stack[stack_count - 1];
        if (!frame->collected) {
            ProvCollect collect;
            ProvSlot *slot_record =
                &provenance->slots[frame->record];
            size_t i;
            memset(&collect, 0, sizeof collect);
            collect.function = slot_record->function;
            collect.slot = slot_record->slot;
            collect.capture = slot_record->capture;
            provenance_fill_index(provenance);
            {
                int32_t last_caller = -1;
                for (i = 0; i < provenance->fill_count &&
                            collect.count <
                                FREYA_JIT_INLINE_MAX_CANDIDATES;
                     i++) {
                    ProvFillSite *site =
                        &provenance->fill_sites[i];
                    if (site->target != collect.function ||
                        site->capture != collect.capture ||
                        site->caller == last_caller) {
                        continue;
                    }
                    last_caller = site->caller;
                    provenance_scan_function(
                        provenance, (size_t)site->caller, NULL,
                        &collect, NULL, 0, NULL, nesting + 1);
                }
            }
            frame = &stack[stack_count - 1];
            frame->raw_count = collect.count;
            memcpy(frame->raw, collect.entries,
                   collect.count * sizeof *frame->raw);
            frame->collected = 1;
            continue;
        }
        if (frame->result.count >=
                FREYA_JIT_INLINE_MAX_CANDIDATES ||
            frame->next >= frame->raw_count) {
            ProvSlot *slot_record =
                &provenance->slots[frame->record];
            slot_record->set = frame->result;
            slot_record->state = 2;
            result = frame->result;
            stack_count--;
            if (stack_count == 0) {
                break;
            }
            prov_set_merge(&stack[stack_count - 1].result,
                            result);
            continue;
        }
        entry = frame->raw[frame->next++];
        if (entry.prov == PROV_PARAM ||
            entry.prov == PROV_CAPTURE) {
            ProvSlot *next_record = provenance_slot_record(
                provenance, entry.owner, entry.slot,
                entry.prov == PROV_CAPTURE);
            if (next_record == NULL || next_record->state == 1) {
                continue;
            }
            if (next_record->state == 2) {
                prov_set_merge(&stack[stack_count - 1].result,
                                next_record->set);
                continue;
            }
            if (stack_count == stack_capacity) {
                size_t capacity = stack_capacity == 0
                                      ? 8
                                      : stack_capacity * 2;
                ProvSlotFrame *grown = (ProvSlotFrame *)realloc(
                    stack, capacity * sizeof *grown);
                if (grown == NULL) {
                    continue;
                }
                stack = grown;
                stack_capacity = capacity;
            }
            frame = &stack[stack_count++];
            frame->record =
                (size_t)(next_record - provenance->slots);
            frame->raw_count = 0;
            frame->next = 0;
            frame->collected = 0;
            frame->result = prov_set_empty();
            next_record->state = 1;
            continue;
        }
        prov_set_merge(&stack[stack_count - 1].result,
                        provenance_resolve_set(provenance, entry,
                                                nesting + 1));
    }
    while (stack_count > 0) {
        ProvSlotFrame *frame = &stack[--stack_count];
        ProvSlot *slot_record =
            &provenance->slots[frame->record];
        if (slot_record->state == 1) {
            slot_record->set = frame->result;
            slot_record->state = 2;
        }
    }
    free(stack);
    return result;
}

static void prov_collect(ProvCollect *collect, int32_t function,
                         int32_t slot, int capture,
                         ProvEntry entry) {
    size_t i;
    if (collect == NULL ||
        collect->count >= FREYA_JIT_INLINE_MAX_CANDIDATES ||
        collect->function != function ||
        collect->slot != slot || collect->capture != capture ||
        !prov_informative(entry)) {
        return;
    }
    for (i = 0; i < collect->count; i++) {
        ProvEntry seen = collect->entries[i];
        if (seen.prov == entry.prov && seen.owner == entry.owner &&
            seen.slot == entry.slot && seen.place == entry.place &&
            seen.dynamic == entry.dynamic) {
            return;
        }
    }
    collect->entries[collect->count++] = entry;
}

/* Records one distinct named candidate at a call site,
   in the order provenance resolved it, into the site's
   candidate arrays when the scan is naming candidates
   for the caller being transformed. seen carries the
   candidates already named at this site, so a set that
   resolves two fillings to the same function names it
   once and a later distinct filling still gets a guard. */
static void prov_name_candidate(int32_t **arrays, size_t ip,
                                int32_t named, int32_t *seen,
                                size_t *seen_count) {
    size_t i;
    if (named < 0 ||
        *seen_count >= FREYA_JIT_INLINE_MAX_CANDIDATES) {
        return;
    }
    for (i = 0; i < *seen_count; i++) {
        if (seen[i] == named) {
            return;
        }
    }
    seen[*seen_count] = named;
    if (arrays != NULL && arrays[*seen_count] != NULL) {
        arrays[*seen_count][ip] = named;
    }
    (*seen_count)++;
}

/* One provenance simulation over a function chunk. When
   candidates is non-NULL it receives the candidate closure
   callees per CALL_VALUE offset and the candidate trait
   methods per CALL_DYNAMIC offset, or -1. When
   return_entries is non-NULL it receives the first
   informative RETURN entries in program order. */
static void provenance_scan(Provenance *provenance,
                            size_t function_index,
                            size_t max_stack,
                            const int32_t *depths,
                            FreyaJitCandidates *candidates,
                            ProvCollect *collect,
                            ProvEntry *return_entries,
                            size_t return_capacity,
                            size_t *return_count,
                            unsigned nesting) {
    const FreyaCompiledFunction *function =
        &provenance->program->functions[function_index];
    const FreyaChunk *chunk = &function->chunk;
    ProvEntry *slot_map;
    ProvEntry *prov;
    size_t prov_capacity = max_stack + 1;
    size_t prov_count = 0;
    size_t ip = 0;
    size_t i;
    slot_map = (ProvEntry *)malloc(
        (function->max_locals == 0 ? 1 : function->max_locals) *
        sizeof *slot_map);
    prov = (ProvEntry *)malloc(prov_capacity * sizeof *prov);
    if (slot_map == NULL || prov == NULL) {
        free(slot_map);
        free(prov);
        return;
    }
    for (i = 0; i < function->max_locals; i++) {
        slot_map[i] = prov_unknown();
        if (i < function->arity) {
            slot_map[i].prov = PROV_PARAM;
            slot_map[i].owner = (int32_t)function_index;
            slot_map[i].slot = (int32_t)i;
        } else if (i < function->arity + function->capture_count) {
            slot_map[i].prov = PROV_CAPTURE;
            slot_map[i].owner = (int32_t)function_index;
            slot_map[i].slot = (int32_t)i;
        }
    }
    while (ip < chunk->count) {
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[ip];
        size_t length =
            freya_bytecode_instruction_length(chunk, ip);
        int32_t depth = depths[ip];
        long pops = -1;
        long pushes = 0;
        ProvEntry pushed = prov_unknown();
        if (length == 0) {
            break;
        }
        if (depth < 0) {
            ip += length;
            continue;
        }
        /* Resynchronize with the proven depth: a jump target
           can arrive with a different stack than the
           fallthrough simulation left. */
        if (prov_count > (size_t)depth) {
            prov_count = (size_t)depth;
        }
        while (prov_count < (size_t)depth &&
               prov_count < prov_capacity) {
            prov[prov_count++] = prov_unknown();
        }
        switch (opcode) {
        case FREYA_OPCODE_LOAD_LOCAL:
        case FREYA_OPCODE_LOAD_RAW_LOCAL: {
            uint16_t slot = freya_jit_read_u16(chunk, ip + 1);
            pops = 0;
            pushes = 1;
            pushed = slot < function->max_locals
                         ? slot_map[slot]
                         : prov_unknown();
            break;
        }
        case FREYA_OPCODE_TAKE_LOCAL: {
            uint16_t slot = freya_jit_read_u16(chunk, ip + 1);
            pops = 0;
            pushes = 1;
            if (slot < function->max_locals) {
                pushed = slot_map[slot];
                slot_map[slot] = prov_unknown();
            }
            break;
        }
        case FREYA_OPCODE_CONST: {
            uint16_t index = freya_jit_read_u16(chunk, ip + 1);
            pops = 0;
            pushes = 1;
            if (index < chunk->constant_count) {
                const FreyaValue *value =
                    &chunk->constants[index];
                if (value->kind == FREYA_TYPE_INTEGER ||
                    value->kind == FREYA_TYPE_BOOLEAN ||
                    value->kind == FREYA_TYPE_CHARACTER ||
                    value->kind == FREYA_TYPE_I32 ||
                    value->kind == FREYA_TYPE_U32) {
                    pushed.has_const = 1;
                    pushed.const_int = value->integer_value;
                } else if (value->kind == FREYA_TYPE_STRING &&
                           value->string != NULL) {
                    pushed.has_const_str = 1;
                    pushed.const_str = value->string->data;
                    pushed.const_str_len = value->string->length;
                }
            }
            break;
        }
        case FREYA_OPCODE_MAKE_CELL:
        case FREYA_OPCODE_MAKE_REFERENCE:
        case FREYA_OPCODE_DEREF_REFERENCE:
            pops = 1;
            pushes = 1;
            pushed = depth > 0 ? prov[depth - 1] : prov_unknown();
            break;
        case FREYA_OPCODE_DUP:
            pops = 0;
            pushes = 1;
            pushed = depth > 0 ? prov[depth - 1] : prov_unknown();
            break;
        case FREYA_OPCODE_MAKE_CLOSURE: {
            uint16_t callee = freya_jit_read_u16(chunk, ip + 1);
            uint16_t captures = freya_jit_read_u16(chunk, ip + 3);
            if (collect != NULL && collect->capture &&
                collect->function == callee &&
                callee < provenance->program->function_count) {
                size_t arity =
                    provenance->program->functions[callee].arity;
                if (collect->slot >= (int32_t)arity &&
                    collect->slot - (int32_t)arity < captures &&
                    depth >= captures) {
                    prov_collect(
                        collect, callee, collect->slot, 1,
                        prov[depth - captures +
                             (collect->slot - (int32_t)arity)]);
                }
            }
            pops = captures;
            pushes = 1;
            pushed.prov = callee;
            break;
        }
        case FREYA_OPCODE_STORE_LOCAL:
        case FREYA_OPCODE_STORE_RAW_LOCAL: {
            uint16_t slot = freya_jit_read_u16(chunk, ip + 1);
            if (slot < function->max_locals) {
                slot_map[slot] =
                    depth > 0 ? prov[depth - 1] : prov_unknown();
            }
            pops = 1;
            break;
        }
        case FREYA_OPCODE_RELEASE_LOCAL:
        case FREYA_OPCODE_INC_LOCAL: {
            uint16_t slot = freya_jit_read_u16(chunk, ip + 1);
            if (slot < function->max_locals) {
                slot_map[slot] = prov_unknown();
            }
            pops = 0;
            break;
        }
        case FREYA_OPCODE_CALL:
        case FREYA_OPCODE_CALL_METHOD: {
            uint16_t callee = freya_jit_read_u16(chunk, ip + 1);
            uint16_t argc = freya_jit_read_u16(chunk, ip + 3);
            if (collect != NULL && !collect->capture &&
                collect->slot >= 0 && collect->slot < argc &&
                depth >= argc) {
                prov_collect(collect, callee, collect->slot, 0,
                             prov[depth - argc + collect->slot]);
            }
            if (opcode == FREYA_OPCODE_CALL_METHOD) {
                uint16_t writeback =
                    freya_jit_read_u16(chunk, ip + 5);
                if (writeback != 0xFFFFu &&
                    writeback < function->max_locals) {
                    /* The method may have replaced a closure
                       field of the receiver. */
                    slot_map[writeback] = prov_unknown();
                }
            }
            pops = argc;
            pushes = 1;
            pushed.prov = -(int32_t)callee - 2;
            break;
        }
        case FREYA_OPCODE_CALL_VALUE: {
            uint16_t argc = freya_jit_read_u16(chunk, ip + 1);
            ProvEntry entry = depth > argc
                                  ? prov[depth - argc - 1]
                                  : prov_unknown();
            ProvSet set = provenance_resolve_set(
                provenance, entry, nesting + 1);
            int32_t seen[FREYA_JIT_INLINE_MAX_CANDIDATES];
            size_t seen_count = 0;
            int32_t candidate;
            size_t at;
            for (at = 0; at < set.count; at++) {
                int32_t named =
                    !set.entries[at].dynamic &&
                            set.entries[at].prov >= 0
                        ? set.entries[at].prov
                        : -1;
                prov_name_candidate(
                    candidates != NULL ? candidates->closure
                                       : NULL,
                    ip, named, seen, &seen_count);
            }
            candidate = seen_count > 0 ? seen[0] : -1;
            if (candidate >= 0 && collect != NULL &&
                !collect->capture && collect->slot >= 0 &&
                collect->slot < argc && depth >= argc) {
                prov_collect(collect, candidate, collect->slot,
                             0, prov[depth - argc +
                                     collect->slot]);
            }
            pops = (long)argc + 1;
            pushes = 1;
            pushed.prov = candidate >= 0 ? -candidate - 2 : -1;
            break;
        }
        case FREYA_OPCODE_CALL_DYNAMIC: {
            uint16_t slot = freya_jit_read_u16(chunk, ip + 1);
            uint16_t argc = freya_jit_read_u16(chunk, ip + 3);
            ProvEntry entry = depth > argc
                                  ? prov[depth - argc - 1]
                                  : prov_unknown();
            ProvSet set = provenance_resolve_set(
                provenance, entry, nesting + 1);
            int32_t seen[FREYA_JIT_INLINE_MAX_CANDIDATES];
            size_t seen_count = 0;
            int32_t candidate;
            size_t at;
            for (at = 0; at < set.count; at++) {
                ProvEntry method;
                int32_t named;
                if (!set.entries[at].dynamic) {
                    continue;
                }
                method = prov_elem(provenance, set.entries[at],
                                   slot, 1, nesting + 1);
                named = method.prov >= 0 ? method.prov : -1;
                prov_name_candidate(
                    candidates != NULL ? candidates->dynamic
                                       : NULL,
                    ip, named, seen, &seen_count);
            }
            candidate = seen_count > 0 ? seen[0] : -1;
            if (candidate >= 0 && collect != NULL &&
                !collect->capture && collect->slot > 0 &&
                collect->slot <= argc && depth >= argc) {
                prov_collect(collect, candidate, collect->slot,
                             0, prov[depth - argc +
                                     collect->slot - 1]);
            }
            pops = (long)argc + 1;
            pushes = 1;
            pushed.prov = candidate >= 0 ? -candidate - 2 : -1;
            break;
        }
        case FREYA_OPCODE_CALL_CORE_METHOD: {
            uint16_t method = freya_jit_read_u16(chunk, ip + 1);
            uint16_t argc = freya_jit_read_u16(chunk, ip + 3);
            uint16_t writeback = freya_jit_read_u16(chunk, ip + 5);
            ProvEntry receiver = depth >= argc && argc > 0
                                     ? prov[depth - argc]
                                     : prov_unknown();
            ProvEntry arg = argc > 1 && depth >= argc
                                ? prov[depth - argc + 1]
                                : prov_unknown();
            ProvEntry arg2 = argc > 2 && depth >= argc
                                 ? prov[depth - argc + 2]
                                 : prov_unknown();
            ProvEntry written = prov_unknown();
            int writes = writeback != 0xFFFFu &&
                         writeback < function->max_locals;
            switch (method) {
            case FREYA_CORE_ARRAY_PUSH: {
                ProvEntry resolved = provenance_resolve(
                    provenance, receiver, nesting + 1);
                if (resolved.place >= 0) {
                    int32_t place = prov_place_clone(
                        provenance, resolved.place,
                        provenance->places[resolved.place].count +
                            1);
                    if (place >= 0) {
                        provenance->places[place]
                            .elems[provenance->places[place]
                                       .count -
                                   1] = arg;
                        written.place = place;
                    }
                }
                break;
            }
            case FREYA_CORE_ARRAY_POP: {
                ProvEntry resolved = provenance_resolve(
                    provenance, receiver, nesting + 1);
                if (resolved.place >= 0 &&
                    provenance->places[resolved.place].count >
                        0) {
                    size_t count =
                        provenance->places[resolved.place].count;
                    pushed = provenance->places[resolved.place]
                                 .elems[count - 1];
                    written.place = prov_place_clone(
                        provenance, resolved.place, count - 1);
                }
                break;
            }
            case FREYA_CORE_ARRAY_INSERT: {
                ProvEntry resolved = provenance_resolve(
                    provenance, receiver, nesting + 1);
                if (resolved.place >= 0 && arg.has_const &&
                    arg.const_int >= 0 &&
                    arg.const_int <=
                        (int64_t)provenance->places[resolved.place]
                            .count) {
                    size_t count =
                        provenance->places[resolved.place].count;
                    int32_t place = prov_place_clone(
                        provenance, resolved.place, count + 1);
                    if (place >= 0) {
                        ProvPlace *descriptor =
                            &provenance->places[place];
                        memmove(&descriptor->elems[arg.const_int +
                                                   1],
                                &descriptor->elems[arg.const_int],
                                (count - (size_t)arg.const_int) *
                                    sizeof *descriptor->elems);
                        descriptor->elems[arg.const_int] = arg2;
                        written.place = place;
                    }
                }
                break;
            }
            case FREYA_CORE_ARRAY_REMOVE: {
                ProvEntry resolved = provenance_resolve(
                    provenance, receiver, nesting + 1);
                if (resolved.place >= 0 && arg.has_const &&
                    arg.const_int >= 0 &&
                    arg.const_int <
                        (int64_t)provenance->places[resolved.place]
                            .count) {
                    size_t count =
                        provenance->places[resolved.place].count;
                    /* Clone at full size so the shift reads
                       inside the allocation, then shrink. */
                    int32_t place = prov_place_clone(
                        provenance, resolved.place, count);
                    pushed = provenance->places[resolved.place]
                                 .elems[arg.const_int];
                    if (place >= 0) {
                        ProvPlace *descriptor =
                            &provenance->places[place];
                        memmove(&descriptor->elems[arg.const_int],
                                &descriptor->elems[arg.const_int +
                                                   1],
                                (count -
                                 (size_t)arg.const_int - 1) *
                                    sizeof *descriptor->elems);
                        descriptor->count = count - 1;
                        written.place = place;
                    }
                }
                break;
            }
            case FREYA_CORE_ARRAY_REVERSE: {
                ProvEntry resolved = provenance_resolve(
                    provenance, receiver, nesting + 1);
                if (resolved.place >= 0) {
                    size_t count =
                        provenance->places[resolved.place].count;
                    int32_t place = prov_place_clone(
                        provenance, resolved.place, count);
                    if (place >= 0) {
                        ProvPlace *descriptor =
                            &provenance->places[place];
                        size_t at;
                        for (at = 0; at < count / 2; at++) {
                            ProvEntry swap =
                                descriptor->elems[at];
                            descriptor->elems[at] =
                                descriptor->elems[count - 1 - at];
                            descriptor->elems[count - 1 - at] =
                                swap;
                        }
                        written.place = place;
                    }
                }
                break;
            }
            case FREYA_CORE_ARRAY_CLEAR:
            case FREYA_CORE_COLLECTION_CLEAR:
                written.place = prov_place_new(
                    provenance, 0,
                    method == FREYA_CORE_COLLECTION_CLEAR);
                break;
            case FREYA_CORE_MAP_INSERT: {
                ProvEntry resolved = provenance_resolve(
                    provenance, receiver, nesting + 1);
                if (resolved.place >= 0 &&
                    provenance->places[resolved.place].keys !=
                        NULL &&
                    prov_key_known(arg)) {
                    size_t count =
                        provenance->places[resolved.place].count;
                    size_t at;
                    int32_t place;
                    for (at = 0; at < count; at++) {
                        if (prov_key_equal(
                                provenance->places[resolved.place]
                                    .keys[at],
                                arg)) {
                            break;
                        }
                    }
                    place = prov_place_clone(
                        provenance, resolved.place,
                        at == count ? count + 1 : count);
                    if (place >= 0) {
                        provenance->places[place].keys[at] = arg;
                        provenance->places[place].elems[at] =
                            arg2;
                        written.place = place;
                    }
                }
                break;
            }
            case FREYA_CORE_MAP_GET:
                pushed = prov_map_elem(provenance, receiver, arg,
                                       nesting + 1);
                break;
            case FREYA_CORE_MAP_GET_OR: {
                ProvEntry found = prov_map_elem(
                    provenance, receiver, arg, nesting + 1);
                pushed = prov_informative(found) ? found : arg2;
                break;
            }
            case FREYA_CORE_CONTAINER_CLONE:
            case FREYA_CORE_CONTAINER_SHARE:
                pushed = receiver;
                break;
            case FREYA_CORE_ARRAY_SORT:
                written = receiver;
                break;
            default:
                break;
            }
            if (writes) {
                slot_map[writeback] = written;
            }
            pops = argc;
            pushes = 1;
            break;
        }
        case FREYA_OPCODE_CALL_BUILTIN:
            pops = chunk->code[ip + 2];
            pushes = 1;
            break;
        case FREYA_OPCODE_CALL_STD:
            pops = chunk->code[ip + 2];
            pushes = 1;
            break;
        case FREYA_OPCODE_BUILD_ARRAY:
        case FREYA_OPCODE_BUILD_TUPLE: {
            uint16_t count = freya_jit_read_u16(chunk, ip + 1);
            if (depth >= count) {
                int32_t place =
                    prov_place_new(provenance, count, 0);
                if (place >= 0) {
                    memcpy(provenance->places[place].elems,
                           &prov[depth - count],
                           count * sizeof(ProvEntry));
                    pushed.place = place;
                }
            }
            pops = count;
            pushes = 1;
            break;
        }
        case FREYA_OPCODE_BUILD_STRUCT:
        case FREYA_OPCODE_BUILD_STRUCT_FUSED: {
            uint16_t count = freya_jit_read_u16(chunk, ip + 3);
            if (depth >= count && ip + 5 + (size_t)count * 2 <=
                                      chunk->count) {
                size_t size = 0;
                uint16_t at;
                int32_t place;
                for (at = 0; at < count; at++) {
                    uint16_t field = freya_jit_read_u16(
                        chunk, ip + 5 + (size_t)at * 2);
                    if ((size_t)field + 1 > size) {
                        size = field + 1;
                    }
                }
                place = prov_place_new(provenance, size, 0);
                if (place >= 0) {
                    for (at = 0; at < count; at++) {
                        uint16_t field = freya_jit_read_u16(
                            chunk, ip + 5 + (size_t)at * 2);
                        provenance->places[place].elems[field] =
                            prov[depth - count + at];
                    }
                    pushed.place = place;
                }
            }
            pops = count;
            pushes = 1;
            break;
        }
        case FREYA_OPCODE_BUILD_ENUM:
            pops = 1;
            pushes = 1;
            if (depth > 0) {
                int32_t place = prov_place_new(provenance, 1, 0);
                if (place >= 0) {
                    provenance->places[place].elems[0] =
                        prov[depth - 1];
                    pushed.place = place;
                }
            }
            break;
        case FREYA_OPCODE_ENUM_PAYLOAD:
            pops = 1;
            pushes = 1;
            pushed = depth > 0
                         ? prov_elem(provenance, prov[depth - 1],
                                     0, 1, nesting + 1)
                         : prov_unknown();
            break;
        case FREYA_OPCODE_BUILD_COLLECTION: {
            uint8_t is_map = chunk->code[ip + 1];
            uint16_t count = freya_jit_read_u16(chunk, ip + 2);
            size_t stride = is_map ? 2 : 1;
            if (depth >= (int32_t)(count * stride)) {
                int32_t place =
                    prov_place_new(provenance, count, is_map);
                if (place >= 0) {
                    uint16_t at;
                    for (at = 0; at < count; at++) {
                        ProvEntry *base =
                            &prov[depth - count * stride +
                                  (size_t)at * stride];
                        if (is_map) {
                            provenance->places[place].keys[at] =
                                base[0];
                            provenance->places[place].elems[at] =
                                base[1];
                        } else {
                            provenance->places[place].elems[at] =
                                base[0];
                        }
                    }
                    pushed.place = place;
                }
            }
            pops = (long)count * (long)stride;
            pushes = 1;
            break;
        }
        case FREYA_OPCODE_INDEX_LOAD: {
            ProvEntry index =
                depth > 0 ? prov[depth - 1] : prov_unknown();
            ProvEntry base =
                depth > 1 ? prov[depth - 2] : prov_unknown();
            ProvEntry resolved =
                provenance_resolve(provenance, base, nesting + 1);
            if (resolved.place >= 0 &&
                provenance->places[resolved.place].keys != NULL) {
                pushed = prov_map_elem(provenance, base, index,
                                       nesting + 1);
            } else {
                pushed = prov_elem(provenance, base,
                                   index.const_int,
                                   index.has_const, nesting + 1);
            }
            pops = 2;
            pushes = 1;
            break;
        }
        case FREYA_OPCODE_FIELD_LOAD: {
            uint16_t field = freya_jit_read_u16(chunk, ip + 1);
            pushed = depth > 0
                         ? prov_elem(provenance, prov[depth - 1],
                                     field, 1, nesting + 1)
                         : prov_unknown();
            pops = 1;
            pushes = 1;
            break;
        }
        case FREYA_OPCODE_LOAD_PATH:
        case FREYA_OPCODE_TAKE_PATH:
        case FREYA_OPCODE_LOAD_REFERENCE_PATH:
        case FREYA_OPCODE_ENUM_TAG_PATH: {
            uint16_t root = freya_jit_read_u16(chunk, ip + 1);
            uint16_t steps = freya_jit_read_u16(chunk, ip + 3);
            size_t index_count = 0;
            size_t index_at = 0;
            uint16_t step;
            ProvEntry entry = root < function->max_locals
                                  ? slot_map[root]
                                  : prov_unknown();
            for (step = 0; step < steps; step++) {
                uint8_t kind =
                    chunk->code[ip + 5 + (size_t)step * 3];
                if (kind == 1 || kind == 3) {
                    index_count++;
                }
            }
            if (opcode != FREYA_OPCODE_ENUM_TAG_PATH &&
                depth >= (int32_t)index_count) {
                for (step = 0; step < steps; step++) {
                    uint8_t kind =
                        chunk->code[ip + 5 + (size_t)step * 3];
                    uint16_t field = freya_jit_read_u16(
                        chunk, ip + 5 + (size_t)step * 3 + 1);
                    if (kind == 1) {
                        ProvEntry index =
                            prov[depth - (int32_t)index_count +
                                 (int32_t)index_at++];
                        entry = prov_elem(provenance, entry,
                                          index.const_int,
                                          index.has_const,
                                          nesting + 1);
                    } else if (kind == 3) {
                        ProvEntry key =
                            prov[depth - (int32_t)index_count +
                                 (int32_t)index_at++];
                        entry = prov_map_elem(provenance, entry,
                                              key, nesting + 1);
                    } else if (kind == 2) {
                        entry = prov_elem(provenance, entry, 0, 1,
                                          nesting + 1);
                    } else {
                        entry = prov_elem(provenance, entry,
                                          field, 1, nesting + 1);
                    }
                }
                pushed = entry;
            }
            if (opcode == FREYA_OPCODE_TAKE_PATH &&
                root < function->max_locals) {
                slot_map[root].place = -1;
            }
            pops = (long)index_count;
            pushes = 1;
            break;
        }
        case FREYA_OPCODE_STORE_PATH:
        case FREYA_OPCODE_STORE_PATH_RAW: {
            uint16_t root = freya_jit_read_u16(chunk, ip + 1);
            uint16_t steps = freya_jit_read_u16(chunk, ip + 3);
            size_t index_count = 0;
            size_t index_at = 0;
            uint16_t step;
            for (step = 0; step < steps; step++) {
                uint8_t kind =
                    chunk->code[ip + 5 + (size_t)step * 3];
                if (kind == 1 || kind == 3) {
                    index_count++;
                }
            }
            if (root < function->max_locals &&
                depth >= (int32_t)index_count + 1 &&
                steps <= 32) {
                slot_map[root] = prov_place_set(
                    provenance, slot_map[root], chunk, ip + 5,
                    steps, 0,
                    &prov[depth - (int32_t)index_count],
                    &index_at, prov[depth - (int32_t)index_count - 1],
                    nesting + 1);
            } else if (root < function->max_locals) {
                slot_map[root].place = -1;
            }
            pops = (long)index_count + 1;
            break;
        }
        case FREYA_OPCODE_MAKE_DYNAMIC: {
            uint8_t mode = chunk->code[ip + 1];
            uint16_t count = freya_jit_read_u16(chunk, ip + 2);
            int32_t place = prov_place_new(provenance, count, 0);
            if (place >= 0 && mode != FREYA_DYNAMIC_ITERATOR &&
                ip + 4 + (size_t)count * 2 <= chunk->count) {
                uint16_t at;
                if (mode != FREYA_DYNAMIC_UPCAST) {
                    for (at = 0; at < count; at++) {
                        provenance->places[place].elems[at].prov =
                            freya_jit_read_u16(
                                chunk, ip + 4 + (size_t)at * 2);
                    }
                } else if (depth > 0) {
                    /* Upcast: the source dynamic value is on
                       top; each operand names a source slot. */
                    ProvEntry source = provenance_resolve(
                        provenance, prov[depth - 1], nesting + 1);
                    for (at = 0; at < count; at++) {
                        uint16_t slot = freya_jit_read_u16(
                            chunk, ip + 4 + (size_t)at * 2);
                        if (source.place >= 0 &&
                            slot < provenance->places[source.place]
                                       .count) {
                            provenance->places[place].elems[at] =
                                provenance->places[source.place]
                                    .elems[slot];
                        }
                    }
                }
                pushed.place = place;
                pushed.dynamic = 1;
            }
            pops = mode == FREYA_DYNAMIC_UPCAST ? 2 : 3;
            pushes = 1;
            break;
        }
        case FREYA_OPCODE_MAKE_ITERATOR:
            pops = 1;
            pushes = 1;
            pushed = depth > 0 ? prov[depth - 1] : prov_unknown();
            break;
        case FREYA_OPCODE_ITER_NEXT: {
            uint16_t slot = freya_jit_read_u16(chunk, ip + 1);
            pops = 0;
            pushes = 1;
            if (slot < function->max_locals) {
                pushed = prov_elem(provenance, slot_map[slot], 0,
                                   0, nesting + 1);
            }
            break;
        }
        case FREYA_OPCODE_JUMP:
        case FREYA_OPCODE_JUMP_IF_FALSE_KEEP:
        case FREYA_OPCODE_JUMP_IF_TRUE_KEEP:
            pops = 0;
            break;
        case FREYA_OPCODE_JUMP_IF_FALSE:
            pops = 1;
            break;
        case FREYA_OPCODE_RETURN:
            if (return_entries != NULL &&
                return_count != NULL && depth > 0 &&
                *return_count < return_capacity) {
                ProvEntry entry = prov[depth - 1];
                if (prov_informative(entry) ||
                    entry.prov == PROV_PARAM ||
                    entry.prov == PROV_CAPTURE ||
                    entry.prov <= -2) {
                    return_entries[(*return_count)++] = entry;
                }
            }
            pops = 0;
            break;
        default:
            break;
        }
        if (pops < 0) {
            /* Generic stack effect from the proven depths of
               this instruction and its fallthrough successor.
               A stale provenance entry can survive below a
               result this way; the guard makes that a miss,
               not a hazard. */
            if (ip + length < chunk->count &&
                depths[ip + length] >= 0) {
                long delta =
                    (long)depths[ip + length] - depth;
                if (delta > 0) {
                    pops = 0;
                    pushes = delta;
                } else {
                    pops = -delta;
                    pushes = 0;
                }
            } else {
                pops = 0;
            }
        }
        while (pops-- > 0 && prov_count > 0) {
            prov_count--;
        }
        while (pushes-- > 0 && prov_count < prov_capacity) {
            prov[prov_count++] = pushed;
            pushed = prov_unknown();
        }
        ip += length;
    }
    free(slot_map);
    free(prov);
}

/* Candidate closure callees per CALL_VALUE offset and
   candidate trait methods per CALL_DYNAMIC offset in the
   caller, up to FREYA_JIT_INLINE_MAX_CANDIDATES distinct
   candidates in filling program order, or -1. Returns 0
   when no candidate array is available. */
void freya_jit_candidates_free(FreyaJitCandidates *candidates) {
    size_t i;
    if (candidates == NULL) {
        return;
    }
    for (i = 0; i < FREYA_JIT_INLINE_MAX_CANDIDATES; i++) {
        free(candidates->closure[i]);
        free(candidates->dynamic[i]);
        candidates->closure[i] = NULL;
        candidates->dynamic[i] = NULL;
    }
}

int freya_jit_closure_candidates(
    const FreyaCompiledProgram *program, size_t function_index,
    size_t caller_max_stack, const int32_t *caller_depths,
    FreyaJitCandidates *candidates_out) {
    const FreyaChunk *chunk =
        &program->functions[function_index].chunk;
    Provenance provenance;
    size_t i;
    size_t k;
    memset(candidates_out, 0, sizeof *candidates_out);
    if (caller_depths == NULL || chunk->count == 0) {
        return 0;
    }
    for (k = 0; k < FREYA_JIT_INLINE_MAX_CANDIDATES; k++) {
        candidates_out->closure[k] = (int32_t *)malloc(
            chunk->count * sizeof *candidates_out->closure[k]);
        candidates_out->dynamic[k] = (int32_t *)malloc(
            chunk->count * sizeof *candidates_out->dynamic[k]);
        if (candidates_out->closure[k] == NULL ||
            candidates_out->dynamic[k] == NULL) {
            freya_jit_candidates_free(candidates_out);
            return 0;
        }
        for (i = 0; i < chunk->count; i++) {
            candidates_out->closure[k][i] = -1;
            candidates_out->dynamic[k][i] = -1;
        }
    }
    memset(&provenance, 0, sizeof provenance);
    provenance.program = program;
    provenance.return_set = (ProvSet *)malloc(
        (program->function_count == 0 ? 1
                                      : program->function_count) *
        sizeof *provenance.return_set);
    provenance.resolved = (uint8_t *)calloc(
        program->function_count == 0 ? 1
                                     : program->function_count,
        sizeof *provenance.resolved);
    if (provenance.return_set == NULL ||
        provenance.resolved == NULL) {
        freya_jit_candidates_free(candidates_out);
        free(provenance.return_set);
        free(provenance.resolved);
        return 0;
    }
    for (i = 0; i < program->function_count; i++) {
        provenance.return_set[i] = prov_set_empty();
    }
    provenance_scan(&provenance, function_index,
                    caller_max_stack, caller_depths,
                    candidates_out, NULL, NULL, 0, NULL, 0);
    for (i = 0; i < provenance.place_count; i++) {
        free(provenance.places[i].elems);
        free(provenance.places[i].keys);
    }
    free(provenance.places);
    free(provenance.slots);
    free(provenance.fill_sites);
    free(provenance.return_set);
    free(provenance.resolved);
    return 1;
}
