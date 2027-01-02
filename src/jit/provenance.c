#include <stdlib.h>
#include <string.h>

#include "jit/internal.h"

/* Closure provenance for candidate naming. A local remembers what was
   last stored into it; the operand-stack simulation carries entries
   through loads and stores. An entry names a candidate directly (a
   MAKE_CLOSURE index), indirectly (a call result resolved through the
   callee RETURN; a parameter or capture slot resolved through its
   filling sites), or as a place (element entries of containers and
   trait-object vtables built or mutated in view of the scan).
   Provenance flows through factories, returned containers, and
   closures passed as arguments or captures. It only names candidates:
   the runtime guard at the splice site is the authority, so a wrong
   candidate is a guard miss, never a wrong body. Up to eight fillings
   are named behind chained guards, ordered by filling frequency; one
   search collects up to FREYA_JIT_PROVENANCE_MAX_FILLINGS distinct
   fillings. Call results resolve only where a candidate is named.
   Multi-filling place reads, map get_or, and Maybe/Result combinator
   results merge their possible element entries into one candidate set.
   Place descriptors compare recursively, so equal constructions
   coalesce. */
typedef struct {
    /* >= 0: closure or trait method function index.
       -1: unknown. <= -2: call result of -(prov + 2).
       PROV_PARAM / PROV_CAPTURE: the owner slot below.
       PROV_SET: owner indexes the candidate set arena. */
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
    /* Filling frequency: how many filling sites named
       this entry, saturated. Zero reads as one, so an
       entry no search counted weighs the same as a
       filling seen once. */
    uint32_t weight;
} ProvEntry;

/* Up to FREYA_JIT_INLINE_MAX_CANDIDATES distinct
   resolved candidates for one value: the closures or
   concrete types a slot or factory is filled with,
   ordered by filling frequency with filling program
   order breaking ties. */
typedef struct {
    ProvEntry entries[FREYA_JIT_INLINE_MAX_CANDIDATES];
    size_t count;
} ProvSet;

#define PROV_PARAM (-1000000000)
#define PROV_CAPTURE (-1000000001)
#define PROV_SET (-1000000002)
#define FREYA_JIT_PROVENANCE_MAX_NESTING 64
#define FREYA_JIT_PROVENANCE_MAX_ELEMS 256
/* RETURN entries one factory scan collects: past the
   eight guards, so a closure returned from a later
   branch more often than an earlier one is counted and
   can take its guard, bounded like the filling search. */
#define FREYA_JIT_PROVENANCE_MAX_RETURNS 32
/* Distinct fillings one slot search collects before it
   stops scanning filling callers: far past the eight
   guards, so a frequent filling behind dozens of
   distinct earlier fillings is still seen, counted, and
   can take a guard from a filling seen once, and
   bounded so the search stays a compile-time profile,
   not a program scan per slot. A filling past this many
   distinct fillings of one slot is not collected. The
   collected entries live on the heap behind a hash
   index, so collecting this many distinct fillings
   costs neither C stack per nested search nor a linear
   coalescing scan per filling site. */
#define FREYA_JIT_PROVENANCE_MAX_FILLINGS 256
/* Filling weights saturate here: past it, one more
   filling site cannot change which guards a candidate
   wins, and a chain of resolutions cannot inflate a
   weight without bound. */
#define FREYA_JIT_PROVENANCE_MAX_WEIGHT 255
/* Wildcard map or and_then callers one parameter search
   scans when the wildcard hash index below cannot be
   built, or when the search is nested too deep to build
   it: a callback the bytecode does not name - one
   reached through a variable, a factory, a parameter,
   or a container read - can fill the searched
   parameter only when the scan resolves the callback
   operand to the searched function, so the search
   scans callers it cannot rule out first. The bound
   keeps that fallback at a compile-time profile
   instead of a program scan per parameter slot; a
   caller past it names no candidate and guard-misses
   exactly. With the index built there is no bound: each
   wildcard caller is scanned once per provenance, its
   sites are hashed by the callback they resolve to, and
   a search collects only the sites naming its function,
   however many wildcard callers precede them. */
#define FREYA_JIT_PROVENANCE_MAX_CALLBACK_CALLERS 64
/* Deepest nesting at which a search builds the wildcard
   index: the index records the entries one scan of each
   wildcard caller produced and reuses them for every
   later search in the provenance, so it is built only
   where resolution still has most of its nesting budget
   left. A deeper search keeps the bounded scan above
   and leaves the index for a shallower search. */
#define FREYA_JIT_PROVENANCE_WILDCARD_BUILD_NESTING 32

typedef struct {
    ProvEntry *elems;
    /* Map keys parallel to elems, or NULL. */
    ProvEntry *keys;
    size_t count;
    /* Enumeration variant the place was built with, or
       -1 for a place that is not an enumeration payload:
       variant 0 is Some or Success, variant 1 is None
       or Failure, and only the first carries the value
       a value_or selects. */
    int32_t variant;
} ProvPlace;

typedef struct {
    int32_t function;
    int32_t slot;
    int capture;
    uint8_t state; /* 0 unknown, 1 resolving, 2 resolved */
    ProvSet set;
} ProvSlot;

typedef struct {
    ProvSet set;
    /* The expanded candidates, memoized once resolved
       without the nesting cap cutting expansion short. */
    ProvSet resolved;
    uint8_t state; /* 0 unknown, 1 resolving, 2 resolved */
} ProvSetRecord;

/* One site that can fill a parameter or capture slot: a
   direct or method call of target in caller, a
   MAKE_CLOSURE of target when capture is one, a
   MAKE_DYNAMIC in caller whose vtable names target
   when capture is two, filling the trait method's
   self slot with the concrete value, or a Maybe or
   Result map or and_then in caller when capture is
   three, filling the callback parameter with the
   receiver payload: target is the literal or named
   callback the bytecode names at the site, or -1
   when the callback arrives through a variable, a
   factory, a parameter, or a container read and only
   resolving the callback operand while scanning the
   caller can name it. */
typedef struct {
    int32_t target;
    int32_t caller;
    int capture;
} ProvFillSite;

/* One site in a wildcard caller that can fill the first
   parameter of a one-argument function: a Maybe or
   Result map or and_then, whose callback entry must
   resolve to the searched function and whose value entry
   is the receiver the payload is read from, or a
   CALL_VALUE, whose callee entry must resolve to the
   searched function and whose value entry is the first
   argument. The CALL_VALUE site is the filling a scan of
   the caller for a map callback collected incidentally;
   recording it keeps that filling when the caller is
   indexed instead of rescanned. Sites are recorded once,
   in the scan of their caller, and hashed by every
   callback function they resolve to, so a parameter
   search collects its sites without rescanning callers
   it cannot rule out and without a bound on how many
   wildcard callers precede the site. Order and ordinal
   name the site in program order - the wildcard caller
   order, then the site order inside that caller - even
   when a nested search records a later caller first. */
typedef struct {
    int32_t caller;
    int32_t order;
    int32_t ordinal;
    ProvEntry callback;
    ProvEntry value;
    /* Next site recorded in the same caller, or -1. */
    int32_t next_caller;
    uint8_t kind;  /* 0 map or and_then, 1 CALL_VALUE */
    uint8_t state; /* 0 unresolved, 1 resolving, 2 hashed */
} ProvWildcardSite;

/* One hashed callback of one wildcard site. A site whose
   callback resolves to several functions carries one
   link per function, each in its bucket chain in program
   order. */
typedef struct {
    int32_t site;
    int32_t callback;
    int32_t next;
} ProvWildcardLink;

/* One wildcard caller: a function holding a map or
   and_then site whose callback the bytecode does not
   name. It is scanned once to record its sites; a search
   that reaches it while that scan is still running - a
   cycle through the callback it is resolving - scans it
   fresh for its own filling instead of reading the
   partial site list. */
typedef struct {
    int32_t caller;
    int32_t site_head;
    int32_t site_tail;
    int32_t site_count;
    int32_t ordinal;
    int32_t unresolved;
    uint8_t state; /* 0 pending, 1 scanning, 2 scanned */
} ProvWildcardCaller;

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
    /* Candidate sets a PROV_SET entry names: the merged
       elements of a place read through several fillings.
       Entries inside a set may name earlier sets, never
       the set itself, so expansion is a DAG walk bounded
       by the nesting cap. Each set memoizes its expanded
       candidates, so a shared set DAG expands once per
       set instead of once per path through it. */
    ProvSetRecord *sets;
    size_t set_count;
    size_t set_capacity;
    /* Resolutions cut short by the nesting cap or a
       cycle reentry; a set whose expansion cut one short
       does not memoize, so a later expansion outside the
       cap or cycle still names every candidate. */
    size_t cap_hits;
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
    /* The wildcard hash index: wildcard callers in
       program order, the order of each function among
       them or -1, their recorded sites, and the links
       hashing each resolved site by callback function.
       Built once on the first wildcard-eligible search
       shallow enough to build it; a nested search
       continues the build from where the outer search
       left it, so each caller is scanned once however
       the searches nest. Allocation failure drops the
       index to the bounded scan; a bucket allocation
       failure alone keeps the sites and resolves them
       per search. */
    ProvWildcardCaller *wildcard_callers;
    size_t wildcard_caller_count;
    size_t wildcard_next;
    int32_t *wildcard_order;
    ProvWildcardSite *wildcard_sites;
    size_t wildcard_site_count;
    size_t wildcard_site_capacity;
    ProvWildcardLink *wildcard_links;
    size_t wildcard_link_count;
    size_t wildcard_link_capacity;
    int32_t *wildcard_buckets;
    size_t wildcard_bucket_count;
    size_t wildcard_resolve_next;
    int wildcard_indexed;
    int wildcard_failed;
    /* Wildcard caller order whose scan records sites,
       or -1. Saved and restored around every scan that
       is not that recording scan. */
    int32_t wildcard_record;
} Provenance;

/* A search for the entries call or MAKE_CLOSURE sites
   fill into a parameter or capture slot: the first
   FREYA_JIT_PROVENANCE_MAX_FILLINGS distinct informative
   entries in program order, each carrying its filling
   frequency, so the eight guards go to the most
   frequent fillings rather than the first eight. */
typedef struct {
    int32_t function;
    int32_t slot;
    int capture;
    /* Distinct entries collected so far, heap held and
       handed to the slot frame when the search ends. */
    ProvEntry *entries;
    size_t count;
    size_t capacity;
    /* Open-addressing index into entries by entry hash,
       -1 for an empty bucket, or NULL when allocation
       failed and coalescing falls back to a linear scan
       over the same entries. */
    int32_t *buckets;
    size_t bucket_count;
    int hash_failed;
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

/* The filling frequency an entry carries; zero reads
   as one filling. */
static uint32_t prov_weight(ProvEntry entry) {
    return entry.weight == 0 ? 1 : entry.weight;
}

static uint32_t prov_weight_sum(uint32_t left, uint32_t right) {
    uint32_t sum = left + right;
    return sum > FREYA_JIT_PROVENANCE_MAX_WEIGHT
               ? FREYA_JIT_PROVENANCE_MAX_WEIGHT
               : sum;
}

static uint32_t prov_weight_product(uint32_t left,
                                    uint32_t right) {
    uint32_t product = left * right;
    return product > FREYA_JIT_PROVENANCE_MAX_WEIGHT
               ? FREYA_JIT_PROVENANCE_MAX_WEIGHT
               : product;
}

/* Orders a set by filling frequency, most frequent
   first. The sort is stable, so equal frequencies keep
   the order the entries were added in: filling program
   order. */
static void prov_set_sort(ProvSet *set) {
    size_t i;
    for (i = 1; i < set->count; i++) {
        ProvEntry entry = set->entries[i];
        size_t at = i;
        while (at > 0 &&
               prov_weight(set->entries[at - 1]) <
                   prov_weight(entry)) {
            set->entries[at] = set->entries[at - 1];
            at--;
        }
        set->entries[at] = entry;
    }
}

static int prov_entry_same_budget(Provenance *provenance,
                                  ProvEntry left,
                                  ProvEntry right,
                                  unsigned depth,
                                  size_t *budget);

/* Whether two place descriptors name the same filling:
   the same element candidates in the same slots, with
   the same map keys. Each construction site builds its
   own descriptor, so a dynamic value of one concrete
   type built at two sites carries two descriptors with
   the same vtable; comparing descriptors by index
   would count that filling twice as two candidates
   and never as one frequent filling. Element places
   compare recursively, so two constructions of the
   same outer value - a structure holding a dynamic
   field of one concrete type - coalesce into one
   frequent filling instead of spending a guard each
   and crowding a different inner type out of the set.
   The walk is bounded in depth and in descriptors
   compared: past either bound the descriptors read as
   different fillings, which costs a guard, never a
   wrong candidate. */
static int prov_place_equal_budget(Provenance *provenance,
                                   int32_t left, int32_t right,
                                   unsigned depth,
                                   size_t *budget) {
    ProvPlace *a;
    ProvPlace *b;
    size_t i;
    if (left == right) {
        return 1;
    }
    if (left < 0 || right < 0 ||
        (size_t)left >= provenance->place_count ||
        (size_t)right >= provenance->place_count ||
        depth > 32 || *budget == 0) {
        return 0;
    }
    (*budget)--;
    a = &provenance->places[left];
    b = &provenance->places[right];
    if (a->count != b->count || a->variant != b->variant ||
        (a->keys == NULL) != (b->keys == NULL)) {
        return 0;
    }
    for (i = 0; i < a->count; i++) {
        if (!prov_entry_same_budget(provenance, a->elems[i],
                                    b->elems[i], depth + 1,
                                    budget)) {
            return 0;
        }
        if (a->keys != NULL &&
            (a->keys[i].has_const != b->keys[i].has_const ||
             a->keys[i].const_int != b->keys[i].const_int ||
             a->keys[i].has_const_str !=
                 b->keys[i].has_const_str ||
             a->keys[i].const_str_len !=
                 b->keys[i].const_str_len ||
             (a->keys[i].has_const_str &&
              memcmp(a->keys[i].const_str,
                     b->keys[i].const_str,
                     a->keys[i].const_str_len) != 0))) {
            return 0;
        }
    }
    return 1;
}

/* Whether two entries name the same candidate filling.
   The owner and slot distinguish parameter, capture,
   and candidate set entries, whose prov alone does not
   name the filling. */
static int prov_entry_same_budget(Provenance *provenance,
                                  ProvEntry left,
                                  ProvEntry right,
                                  unsigned depth,
                                  size_t *budget) {
    return left.prov == right.prov &&
           left.owner == right.owner &&
           left.slot == right.slot &&
           left.dynamic == right.dynamic &&
           prov_place_equal_budget(provenance, left.place,
                                   right.place, depth, budget);
}

static int prov_entry_same(Provenance *provenance,
                           ProvEntry left, ProvEntry right) {
    size_t budget = 256;
    return prov_entry_same_budget(provenance, left, right, 0,
                                  &budget);
}

/* Adds a resolved entry to a set when it is informative.
   A candidate already named gains the entry's filling
   frequency instead of a second guard. When the set
   already names eight candidates, a more frequent
   filling takes the guard of the least frequent named
   candidate - the latest of them, so an earlier filling
   keeps its guard on a tie - and an equally or less
   frequent filling is dropped, exactly the filling the
   program-order cap dropped before. */
static void prov_set_add(Provenance *provenance, ProvSet *set,
                         ProvEntry entry) {
    size_t i;
    if (!prov_informative(entry)) {
        return;
    }
    entry.weight = prov_weight(entry);
    for (i = 0; i < set->count; i++) {
        if (prov_entry_same(provenance, set->entries[i],
                            entry)) {
            set->entries[i].weight = prov_weight_sum(
                prov_weight(set->entries[i]), entry.weight);
            prov_set_sort(set);
            return;
        }
    }
    if (set->count < FREYA_JIT_INLINE_MAX_CANDIDATES) {
        set->entries[set->count++] = entry;
        prov_set_sort(set);
        return;
    }
    {
        size_t least = 0;
        for (i = 1; i < set->count; i++) {
            if (prov_weight(set->entries[i]) <=
                prov_weight(set->entries[least])) {
                least = i;
            }
        }
        if (entry.weight > prov_weight(set->entries[least])) {
            set->entries[least] = entry;
            prov_set_sort(set);
        }
    }
}

/* Scales every weight in a copy of a resolved set by
   the filling frequency of the indirect entry that
   resolved to it, so a factory or slot filled at more
   sites carries its candidates ahead of a filling seen
   once. A direct entry already carries its own weight
   into its set and is never scaled: callers scale only
   a set an indirect entry resolved to. */
static ProvSet prov_set_scaled(ProvSet set, uint32_t factor) {
    size_t i;
    if (factor <= 1) {
        return set;
    }
    for (i = 0; i < set.count; i++) {
        set.entries[i].weight = prov_weight_product(
            prov_weight(set.entries[i]), factor);
    }
    return set;
}

static void prov_set_merge(Provenance *provenance,
                           ProvSet *set, ProvSet other) {
    size_t i;
    for (i = 0; i < other.count; i++) {
        prov_set_add(provenance, set, other.entries[i]);
    }
}

/* Merges the set one entry resolved to, scaled by the
   entry's filling frequency when the entry is indirect
   - a call result or a parameter or capture marker -
   so the candidates behind a filling seen at more
   sites outweigh a filling seen once. */
static void prov_set_merge_entry(Provenance *provenance,
                                 ProvSet *set, ProvEntry entry,
                                 ProvSet resolved) {
    if (entry.prov <= -2) {
        resolved = prov_set_scaled(resolved,
                                   prov_weight(entry));
    }
    prov_set_merge(provenance, set, resolved);
}

/* The entry naming one merged candidate set: the entry
   itself when the set names one candidate, a PROV_SET
   entry into the set arena when it names several, and
   unknown when it names none. On allocation failure
   the most frequent candidate still names, so the set
   degrades to the single candidate the scan named
   before sets existed. */
static ProvEntry prov_entry_from_set(Provenance *provenance,
                                     ProvSet set) {
    ProvEntry entry;
    if (set.count == 0) {
        return prov_unknown();
    }
    if (set.count == 1) {
        return set.entries[0];
    }
    if (provenance->set_count == provenance->set_capacity) {
        size_t capacity = provenance->set_capacity == 0
                              ? 16
                              : provenance->set_capacity * 2;
        ProvSetRecord *grown = (ProvSetRecord *)realloc(
            provenance->sets, capacity * sizeof *grown);
        if (grown == NULL) {
            return set.entries[0];
        }
        provenance->sets = grown;
        provenance->set_capacity = capacity;
    }
    provenance->sets[provenance->set_count].set = set;
    provenance->sets[provenance->set_count].resolved =
        prov_set_empty();
    provenance->sets[provenance->set_count].state = 0;
    entry = prov_unknown();
    entry.prov = PROV_SET;
    entry.owner = (int32_t)provenance->set_count++;
    return entry;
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
    place->variant = -1;
    return (int32_t)provenance->place_count++;
}

/* Wraps the payload entries a fused construction
   carries in enumeration places, exactly as the
   BUILD_ENUM each fused field or element replaced
   wrapped its payload: the entry at each descriptor
   position becomes a one-element place holding the
   payload entry, variant recorded, so a payload read
   out of the field or element names the payload
   candidate and a value_or reads the variant.
   descriptors_offset names the fused count operand;
   field_indexes_offset names the destination field
   indexes of a structure construction, or is
   (size_t)-1 when the destination is the position
   itself. A descriptor list running past the chunk, a
   position past the stack values, or a destination
   past the place leaves that entry as the payload
   entry it already is: a lost candidate, never a
   wrong one. */
static void prov_wrap_fused(Provenance *provenance,
                            const FreyaChunk *chunk,
                            size_t descriptors_offset,
                            uint16_t count, ProvEntry *elems,
                            size_t elems_count,
                            size_t field_indexes_offset) {
    uint16_t fused;
    uint16_t i;
    if (descriptors_offset + 2 > chunk->count) {
        return;
    }
    fused = freya_jit_read_u16(chunk, descriptors_offset);
    if (fused > 16 ||
        descriptors_offset + 2 + (size_t)fused * 6 >
            chunk->count) {
        return;
    }
    for (i = 0; i < fused; i++) {
        size_t at = descriptors_offset + 2 + (size_t)i * 6;
        uint16_t position = freya_jit_read_u16(chunk, at);
        size_t destination = position;
        int32_t place;
        ProvEntry payload;
        if (position >= count) {
            continue;
        }
        if (field_indexes_offset != (size_t)-1) {
            if (field_indexes_offset +
                    (size_t)position * 2 + 2 >
                chunk->count) {
                continue;
            }
            destination = freya_jit_read_u16(
                chunk, field_indexes_offset + (size_t)position * 2);
        }
        if (destination >= elems_count) {
            continue;
        }
        payload = elems[destination];
        place = prov_place_new(provenance, 1, 0);
        if (place < 0) {
            continue;
        }
        provenance->places[place].elems[0] = payload;
        provenance->places[place].variant =
            freya_jit_read_u16(chunk, at + 4);
        elems[destination] = prov_unknown();
        elems[destination].place = place;
    }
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
    place->variant = provenance->places[source].variant;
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

/* Adds one element entry to a merged set, weighed by
   the filling frequency of the place it was read from,
   so an inner type held by a frequent outer filling
   guards ahead of one held by a filling seen once. */
static void prov_set_add_elem(Provenance *provenance,
                              ProvSet *set, ProvEntry elem,
                              uint32_t base_weight) {
    size_t i;
    elem.weight = prov_weight_product(base_weight,
                                      prov_weight(elem));
    if (prov_informative(elem)) {
        prov_set_add(provenance, set, elem);
        return;
    }
    if (!elem.has_const && !elem.has_const_str) {
        return;
    }
    /* A constant element - an index or map key read out
       of a structure field - names no candidate, but a
       read through one filling, or several fillings
       holding the same constant, keeps the constant the
       single-filling read returned. Distinct constants
       merge into a set whose expansion names nothing,
       which reads as unknown, as it should. */
    for (i = 0; i < set->count; i++) {
        ProvEntry seen = set->entries[i];
        if (!prov_informative(seen) &&
            seen.has_const == elem.has_const &&
            seen.const_int == elem.const_int &&
            seen.has_const_str == elem.has_const_str &&
            seen.const_str_len == elem.const_str_len &&
            (!elem.has_const_str ||
             memcmp(seen.const_str, elem.const_str,
                    elem.const_str_len) == 0)) {
            set->entries[i].weight = prov_weight_sum(
                prov_weight(seen), elem.weight);
            prov_set_sort(set);
            return;
        }
    }
    if (set->count < FREYA_JIT_INLINE_MAX_CANDIDATES) {
        set->entries[set->count++] = elem;
        prov_set_sort(set);
        return;
    }
    {
        size_t least = 0;
        for (i = 1; i < set->count; i++) {
            if (prov_weight(set->entries[i]) <=
                prov_weight(set->entries[least])) {
                least = i;
            }
        }
        if (elem.weight > prov_weight(set->entries[least])) {
            set->entries[least] = elem;
            prov_set_sort(set);
        }
    }
}

/* The entry at one place element, merged over every
   filling the base value resolves to: a trait method
   whose self slot several concrete values fill, each
   holding a different inner dynamic type in the field
   read here, names every inner type as one candidate
   set instead of only the first filling's, and the
   call site guards for each in filling-frequency
   order. An unknown index merges every element the
   same way - an array of counters indexed by a
   variable names the counters it holds, most frequent
   first - where only a common candidate named before.
   A filling with no place, or no element at the index,
   contributes nothing; the guard covers the value it
   actually holds. */
static ProvEntry prov_elem(Provenance *provenance, ProvEntry entry,
                           int64_t index, int index_known,
                           unsigned nesting) {
    ProvSet bases =
        provenance_resolve_set(provenance, entry, nesting);
    ProvSet result = prov_set_empty();
    size_t at;
    for (at = 0; at < bases.count; at++) {
        ProvEntry base = bases.entries[at];
        ProvPlace *place;
        size_t i;
        if (base.place < 0 ||
            (size_t)base.place >= provenance->place_count) {
            continue;
        }
        place = &provenance->places[base.place];
        if (index_known) {
            if (index >= 0 && (uint64_t)index < place->count) {
                prov_set_add_elem(provenance, &result,
                                  place->elems[index],
                                  prov_weight(base));
            }
            continue;
        }
        for (i = 0; i < place->count; i++) {
            prov_set_add_elem(provenance, &result,
                              place->elems[i],
                              prov_weight(base));
        }
    }
    return prov_entry_from_set(provenance, result);
}

/* The entry at one map key, merged over every filling
   the base value resolves to, as prov_elem merges a
   field. An unknown key merges every value; a known
   key a filling does not hold contributes nothing. */
static ProvEntry prov_map_elem(Provenance *provenance,
                               ProvEntry entry, ProvEntry key,
                               unsigned nesting) {
    ProvSet bases =
        provenance_resolve_set(provenance, entry, nesting);
    ProvSet result = prov_set_empty();
    size_t at;
    for (at = 0; at < bases.count; at++) {
        ProvEntry base = bases.entries[at];
        ProvPlace *place;
        size_t i;
        if (base.place < 0 ||
            (size_t)base.place >= provenance->place_count) {
            continue;
        }
        place = &provenance->places[base.place];
        if (place->keys != NULL && prov_key_known(key)) {
            for (i = 0; i < place->count; i++) {
                if (prov_key_equal(place->keys[i], key)) {
                    prov_set_add_elem(provenance, &result,
                                      place->elems[i],
                                      prov_weight(base));
                    break;
                }
            }
            continue;
        }
        for (i = 0; i < place->count; i++) {
            prov_set_add_elem(provenance, &result,
                              place->elems[i],
                              prov_weight(base));
        }
    }
    return prov_entry_from_set(provenance, result);
}

/* The entry naming either of two values a select can
   take - the stored element a map get_or probe found
   or the default an absent key selects - merged into
   one candidate set, so the call site guards for both
   instead of naming only the stored element and
   guard-missing every absent key into the shared
   helper, or only the default and guard-missing every
   present key. An entry naming nothing contributes
   nothing; a constant on either side keeps the
   constant merge prov_set_add_elem gives it. */
static ProvEntry prov_merge_entries(Provenance *provenance,
                                    ProvEntry left,
                                    ProvEntry right) {
    ProvSet result = prov_set_empty();
    prov_set_add_elem(provenance, &result, left, 1);
    prov_set_add_elem(provenance, &result, right, 1);
    return prov_entry_from_set(provenance, result);
}

/* The entry an unfused Maybe or Result value_or
   selects: the payload a Some or Success receiver
   carries, or the default a None or Failure receiver
   takes, merged into one candidate set as the get_or
   select merges its two sides. Without this the core
   method named no candidate at all, so a closure or
   dynamic value read out of a Maybe or Result paid the
   shared helper on every call however the receiver was
   built. The receiver resolves over every filling: an
   enumeration place contributes its payload only for
   variant 0, since variant 1 carries void or the
   error and naming it would spend a guard on a value
   value_or never returns; a filling with no
   enumeration place is a receiver a map get or an
   array pop or remove named by its element directly,
   and contributes that element itself. A constant
   receiver the resolution drops keeps its constant
   merge against the default. */
static ProvEntry prov_value_or_entry(Provenance *provenance,
                                     ProvEntry receiver,
                                     ProvEntry fallback,
                                     unsigned nesting) {
    ProvSet bases =
        provenance_resolve_set(provenance, receiver, nesting);
    ProvSet result = prov_set_empty();
    size_t at;
    if (bases.count == 0) {
        prov_set_add_elem(provenance, &result, receiver, 1);
    }
    for (at = 0; at < bases.count; at++) {
        ProvEntry base = bases.entries[at];
        ProvPlace *place;
        if (base.place < 0) {
            prov_set_add_elem(provenance, &result, base, 1);
            continue;
        }
        if ((size_t)base.place >= provenance->place_count) {
            continue;
        }
        place = &provenance->places[base.place];
        if (place->variant < 0) {
            prov_set_add_elem(provenance, &result, base, 1);
        } else if (place->variant == 0 && place->count > 0) {
            prov_set_add_elem(provenance, &result,
                              place->elems[0],
                              prov_weight(base));
        }
    }
    prov_set_add_elem(provenance, &result, fallback, 1);
    return prov_entry_from_set(provenance, result);
}

/* The entry a callback result carries, as a CALL_VALUE
   result names every candidate's return: a callback
   returning a closure, a dynamic value, or a Maybe or
   Result wrapping one keeps that candidate set, weighed
   by how often each callback filling was named. */
static ProvEntry prov_callback_result(Provenance *provenance,
                                      ProvEntry callback,
                                      unsigned nesting) {
    ProvSet set =
        provenance_resolve_set(provenance, callback, nesting);
    ProvSet results = prov_set_empty();
    size_t at;
    for (at = 0; at < set.count; at++) {
        ProvEntry result;
        if (set.entries[at].dynamic ||
            set.entries[at].prov < 0) {
            continue;
        }
        result = prov_unknown();
        result.prov = -set.entries[at].prov - 2;
        result.weight = prov_weight(set.entries[at]);
        prov_set_add(provenance, &results, result);
    }
    return prov_entry_from_set(provenance, results);
}

/* The entry a Maybe or Result map or and_then result
   carries. Without this the core method named no
   candidate at all, so a closure or dynamic value read
   out of the result - the value_or default alone
   guarding - paid the shared helper on every present
   call however the receiver was built. A present
   filling contributes the callback result: wrapped in
   a variant 0 place for map, which builds a fresh Some
   or Success around it, and bare for and_then, whose
   callback returns the Maybe or Result itself. An
   absent filling contributes its variant place: map
   preserves the error payload in a fresh variant 1
   place, and_then retains the receiver itself, so a
   pattern payload read out of either still names the
   error candidate. A filling with no enumeration place
   is a receiver a map get or array pop named by its
   element directly, and counts as present. An unknown
   receiver contributes both sides, since the callback
   result is known even when the receiver is not.
   Present contributions merge before absent ones, so a
   crowd of Failure fillings cannot spend every guard
   before the value a later value_or selects is named;
   an absent filling past the guards still guard-misses
   with exact results. */
static ProvEntry prov_map_and_then_entry(Provenance *provenance,
                                         ProvEntry receiver,
                                         ProvEntry callback,
                                         int and_then,
                                         unsigned nesting) {
    ProvEntry mapped =
        prov_callback_result(provenance, callback, nesting);
    ProvSet bases =
        provenance_resolve_set(provenance, receiver, nesting);
    ProvSet result = prov_set_empty();
    int pass;
    for (pass = 0; pass < 2; pass++) {
        size_t at;
        if (bases.count == 0) {
            int32_t place;
            ProvEntry entry;
            if (pass == 0 && and_then) {
                prov_set_add_elem(provenance, &result, mapped,
                                  1);
                continue;
            }
            place = prov_place_new(provenance, 1, 0);
            if (place < 0) {
                continue;
            }
            provenance->places[place].variant = pass;
            if (pass == 0) {
                provenance->places[place].elems[0] = mapped;
            }
            entry = prov_unknown();
            entry.place = place;
            prov_set_add_elem(provenance, &result, entry, 1);
            continue;
        }
        for (at = 0; at < bases.count; at++) {
            ProvEntry base = bases.entries[at];
            int32_t variant = -1;
            ProvEntry payload = prov_unknown();
            int present;
            if (base.place >= 0 &&
                (size_t)base.place < provenance->place_count) {
                ProvPlace *descriptor =
                    &provenance->places[base.place];
                variant = descriptor->variant;
                if (descriptor->count > 0) {
                    payload = descriptor->elems[0];
                }
            }
            present = variant <= 0;
            if ((pass == 0) != present) {
                continue;
            }
            if (and_then) {
                if (present) {
                    prov_set_add_elem(provenance, &result,
                                      mapped,
                                      prov_weight(base));
                } else {
                    prov_set_add_elem(provenance, &result, base,
                                      1);
                }
                continue;
            }
            {
                int32_t place = prov_place_new(provenance, 1, 0);
                ProvEntry entry;
                if (place < 0) {
                    continue;
                }
                provenance->places[place].variant =
                    present ? 0 : variant;
                provenance->places[place].elems[0] =
                    present ? mapped : payload;
                entry = prov_unknown();
                entry.place = place;
                entry.weight = prov_weight(base);
                prov_set_add_elem(provenance, &result, entry, 1);
            }
        }
    }
    return prov_entry_from_set(provenance, result);
}

static void prov_collect(Provenance *provenance,
                         ProvCollect *collect, int32_t function,
                         int32_t slot, int capture,
                         ProvEntry entry);

/* Collects the receiver payload as a filling of the
   searched callback parameter: the VM calls the
   callback with the payload a present receiver carries,
   or with the element a map get or array pop named
   directly, and never calls it for an absent receiver,
   so a callback returning its parameter - or a Some or
   Success wrapping it - names the payload candidate. */
static void prov_collect_receiver_payload(
    Provenance *provenance, ProvCollect *collect,
    ProvEntry receiver, unsigned nesting) {
    ProvSet bases =
        provenance_resolve_set(provenance, receiver, nesting);
    size_t at;
    for (at = 0; at < bases.count; at++) {
        ProvEntry base = bases.entries[at];
        ProvEntry payload;
        if (base.place >= 0 &&
            (size_t)base.place < provenance->place_count &&
            provenance->places[base.place].variant >= 0) {
            if (provenance->places[base.place].variant != 0 ||
                provenance->places[base.place].count == 0) {
                continue;
            }
            payload = provenance->places[base.place].elems[0];
        } else {
            payload = base;
        }
        payload.weight = prov_weight_product(
            prov_weight(base), prov_weight(payload));
        prov_collect(provenance, collect, collect->function, 0,
                     0, payload);
    }
}

/* Collects the receiver payload when this map or
   and_then site names the searched function as its
   callback. A site whose callback resolves to another
   function collects nothing, however the filling-site
   index reached this caller. */
static void prov_collect_callback_payload(
    Provenance *provenance, ProvCollect *collect,
    ProvEntry receiver, ProvEntry callback, unsigned nesting) {
    ProvSet callbacks;
    size_t at;
    if (collect == NULL || collect->capture ||
        collect->slot != 0) {
        return;
    }
    callbacks =
        provenance_resolve_set(provenance, callback, nesting);
    for (at = 0; at < callbacks.count; at++) {
        if (!callbacks.entries[at].dynamic &&
            callbacks.entries[at].prov == collect->function) {
            prov_collect_receiver_payload(provenance, collect,
                                          receiver, nesting);
            return;
        }
    }
}

/* Records one site of the wildcard caller being scanned
   for the hash index. A callback entry naming nothing
   can never resolve to a searched function and is not
   recorded. Allocation failure drops the whole index to
   the bounded scan, as a filling-site allocation
   failure drops the slot search. */
static void prov_wildcard_record(Provenance *provenance,
                                 size_t function_index,
                                 uint8_t kind,
                                 ProvEntry callback,
                                 ProvEntry value) {
    ProvWildcardCaller *caller;
    ProvWildcardSite *site;
    if (provenance->wildcard_record < 0 ||
        provenance->wildcard_failed ||
        !prov_informative(callback) ||
        (size_t)provenance->wildcard_record >=
            provenance->wildcard_caller_count) {
        return;
    }
    caller = &provenance
                  ->wildcard_callers[provenance->wildcard_record];
    if (caller->caller != (int32_t)function_index) {
        return;
    }
    if (provenance->wildcard_site_count ==
        provenance->wildcard_site_capacity) {
        size_t capacity = provenance->wildcard_site_capacity == 0
                              ? 64
                              : provenance->wildcard_site_capacity *
                                    2;
        ProvWildcardSite *grown = (ProvWildcardSite *)realloc(
            provenance->wildcard_sites,
            capacity * sizeof *grown);
        if (grown == NULL) {
            provenance->wildcard_failed = 1;
            return;
        }
        provenance->wildcard_sites = grown;
        provenance->wildcard_site_capacity = capacity;
    }
    site = &provenance
                ->wildcard_sites[provenance->wildcard_site_count];
    memset(site, 0, sizeof *site);
    site->caller = caller->caller;
    site->order = provenance->wildcard_record;
    site->ordinal = caller->ordinal++;
    site->callback = callback;
    site->value = value;
    site->next_caller = -1;
    site->kind = kind;
    if (caller->site_tail >= 0) {
        provenance->wildcard_sites[caller->site_tail]
            .next_caller =
            (int32_t)provenance->wildcard_site_count;
    } else {
        caller->site_head =
            (int32_t)provenance->wildcard_site_count;
    }
    caller->site_tail =
        (int32_t)provenance->wildcard_site_count;
    caller->site_count++;
    caller->unresolved++;
    provenance->wildcard_site_count++;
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
        prov_set_add(provenance, &set, entry);
        return set;
    }
    if (entry.prov == PROV_SET) {
        /* Expand every entry the set names, so the result
           holds direct candidates and places only, never
           a set entry, and the eight guards go to the
           most frequent expanded candidates. The stored
           set is copied first: expansion can grow the
           set arena and move it. */
        ProvSet stored;
        size_t cap_hits;
        if (entry.owner < 0 ||
            (size_t)entry.owner >= provenance->set_count) {
            return set;
        }
        if (provenance->sets[entry.owner].state == 1) {
            provenance->cap_hits++;
            return set;
        }
        if (provenance->sets[entry.owner].state == 2) {
            return provenance->sets[entry.owner].resolved;
        }
        if (nesting > FREYA_JIT_PROVENANCE_MAX_NESTING) {
            provenance->cap_hits++;
            return set;
        }
        stored = provenance->sets[entry.owner].set;
        provenance->sets[entry.owner].state = 1;
        cap_hits = provenance->cap_hits;
        for (i = 0; i < stored.count; i++) {
            prov_set_merge_entry(
                provenance, &set, stored.entries[i],
                provenance_resolve_set(provenance,
                                       stored.entries[i],
                                       nesting + 1));
        }
        /* Expansion can grow the set arena and move it;
           the record is reached by index again. */
        if (provenance->cap_hits == cap_hits) {
            provenance->sets[entry.owner].resolved = set;
            provenance->sets[entry.owner].state = 2;
        } else {
            provenance->sets[entry.owner].state = 0;
        }
        return set;
    }
    if (entry.prov == PROV_PARAM || entry.prov == PROV_CAPTURE) {
        if (nesting > FREYA_JIT_PROVENANCE_MAX_NESTING) {
            provenance->cap_hits++;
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
   only need one place to clone or inspect; the guard
   covers every other filling. */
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
    /* Filling frequency of the entry that named this
       factory, scaling its candidates into the parent
       frame; one at the root. */
    uint32_t scale;
    ProvSet result;
} ProvFrame;

/* Coalesces duplicate RETURN entries of one factory,
   summing their weights, before any of them resolves:
   a closure returned from two branches arrives as two
   entries, and resolving them one at a time would drop
   the first arrival from a full candidate set and
   forget it before the second could make the filling
   frequent. The slot search coalesces its fillings the
   same way while collecting them. */
static void prov_frame_coalesce(Provenance *provenance,
                                ProvFrame *frame) {
    size_t i;
    for (i = 0; i < frame->count; i++) {
        size_t j;
        frame->entries[i].weight =
            prov_weight(frame->entries[i]);
        for (j = 0; j < i; j++) {
            if (frame->entries[j].owner ==
                    frame->entries[i].owner &&
                frame->entries[j].slot ==
                    frame->entries[i].slot &&
                prov_entry_same(provenance, frame->entries[j],
                                frame->entries[i])) {
                frame->entries[j].weight = prov_weight_sum(
                    frame->entries[j].weight,
                    frame->entries[i].weight);
                memmove(&frame->entries[i],
                        &frame->entries[i + 1],
                        (frame->count - i - 1) *
                            sizeof *frame->entries);
                frame->count--;
                i--;
                break;
            }
        }
    }
}

/* The candidates a function RETURN carries, resolved
   through factory chains iteratively: an explicit heap
   stack of functions whose RETURN entries call the next
   factory, so chain length costs heap, not C stack, and
   no layer cap loses the candidate. A frame accumulates
   up to FREYA_JIT_INLINE_MAX_CANDIDATES distinct
   candidates across its RETURN entries - a conditional
   factory returning several closures names them all,
   a closure returned from more branches weighing more -
   and a cycle contributes nothing. Every RETURN entry
   is processed even once eight candidates are named,
   so a later, more frequent return can still take a
   guard. */
static ProvSet provenance_return_set(Provenance *provenance,
                                       size_t function_index,
                                       unsigned nesting) {
    ProvFrame *stack = NULL;
    size_t stack_count = 0;
    size_t stack_capacity = 0;
    ProvSet result = prov_set_empty();
    if (function_index >= provenance->program->function_count) {
        return result;
    }
    if (provenance->resolved[function_index] == 1) {
        provenance->cap_hits++;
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
            frame->scale = 1;
            frame->result = prov_set_empty();
            provenance->resolved[target] = 1;
            provenance_scan_function(
                provenance, target, NULL, NULL, frame->entries,
                FREYA_JIT_PROVENANCE_MAX_RETURNS, &frame->count,
                nesting);
            prov_frame_coalesce(provenance, frame);
            continue;
        }
        frame = &stack[stack_count - 1];
        if (frame->next >= frame->count) {
            uint32_t scale = frame->scale;
            provenance->return_set[frame->function] =
                frame->result;
            provenance->resolved[frame->function] = 2;
            result = frame->result;
            stack_count--;
            if (stack_count == 0) {
                break;
            }
            prov_set_merge(provenance,
                            &stack[stack_count - 1].result,
                            prov_set_scaled(result, scale));
            continue;
        }
        entry = frame->entries[frame->next++];
        if (entry.prov <= -2 && entry.prov != PROV_PARAM &&
            entry.prov != PROV_CAPTURE &&
            entry.prov != PROV_SET && entry.place < 0) {
            size_t callee = (size_t)(-entry.prov - 2);
            if (callee >= provenance->program->function_count ||
                provenance->resolved[callee] == 1) {
                continue; /* cycle: try the next RETURN */
            }
            if (provenance->resolved[callee] == 2) {
                prov_set_merge_entry(
                    provenance, &frame->result, entry,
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
            frame->scale = prov_weight(entry);
            frame->result = prov_set_empty();
            provenance->resolved[callee] = 1;
            provenance_scan_function(
                provenance, callee, NULL, NULL, frame->entries,
                FREYA_JIT_PROVENANCE_MAX_RETURNS, &frame->count,
                nesting);
            prov_frame_coalesce(provenance, frame);
            continue;
        }
        prov_set_merge_entry(
            provenance, &frame->result, entry,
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

/* Appends one filling site to the index, or drops the
   whole index on allocation failure, as the search
   then names no candidate through a slot. */
static int prov_fill_site_add(Provenance *provenance,
                              int32_t target, int32_t caller,
                              int capture) {
    ProvFillSite *site;
    if (provenance->fill_count == provenance->fill_capacity) {
        size_t capacity = provenance->fill_capacity == 0
                              ? 64
                              : provenance->fill_capacity * 2;
        ProvFillSite *grown = (ProvFillSite *)realloc(
            provenance->fill_sites, capacity * sizeof *grown);
        if (grown == NULL) {
            free(provenance->fill_sites);
            provenance->fill_sites = NULL;
            provenance->fill_count = 0;
            provenance->fill_capacity = 0;
            return 0;
        }
        provenance->fill_sites = grown;
        provenance->fill_capacity = capacity;
    }
    site = &provenance->fill_sites[provenance->fill_count++];
    site->target = target;
    site->caller = caller;
    site->capture = capture;
    return 1;
}

/* Builds the filling-site index: every direct or method
   call, MAKE_CLOSURE, and MAKE_DYNAMIC vtable entry in
   the program, in program order, plus every Maybe or
   Result map or and_then. A MAKE_CLOSURE immediately
   before the core method names a literal or named
   callback as the site target; any other callback -
   a variable, a factory result, a parameter, a
   container read - is a wildcard site with target
   -1, whose caller the wildcard hash index scans once
   and verifies against the callback the site actually
   names. Decoded, not analyzed, so a slot search only
   analyzes functions that can actually fill the slot,
   apart from the wildcard callers the index scans once.
   An upcast names source slots and an iterator build
   names an enumeration, never a trait method, so
   neither fills a self slot. */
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
        int32_t prev_closure = -1;
        while (ip < chunk->count) {
            FreyaOpcode opcode = (FreyaOpcode)chunk->code[ip];
            size_t length =
                freya_bytecode_instruction_length(chunk, ip);
            int capture = -1;
            if (length == 0) {
                break;
            }
            if (opcode == FREYA_OPCODE_CALL_CORE_METHOD &&
                ip + 3 <= chunk->count) {
                uint16_t method =
                    freya_jit_read_u16(chunk, ip + 1);
                if ((method == FREYA_CORE_OPTION_MAP ||
                     method == FREYA_CORE_OPTION_AND_THEN ||
                     method == FREYA_CORE_RESULT_MAP ||
                     method == FREYA_CORE_RESULT_AND_THEN) &&
                    !prov_fill_site_add(provenance, prev_closure,
                                        (int32_t)i, 3)) {
                    return;
                }
            }
            if (opcode == FREYA_OPCODE_MAKE_CLOSURE) {
                capture = 1;
            } else if (opcode == FREYA_OPCODE_CALL ||
                       opcode == FREYA_OPCODE_CALL_METHOD) {
                capture = 0;
            } else if (opcode == FREYA_OPCODE_MAKE_DYNAMIC &&
                       ip + 4 <= chunk->count &&
                       chunk->code[ip + 1] !=
                           FREYA_DYNAMIC_UPCAST &&
                       chunk->code[ip + 1] !=
                           FREYA_DYNAMIC_ITERATOR) {
                uint16_t count =
                    freya_jit_read_u16(chunk, ip + 2);
                uint16_t at;
                if (ip + 4 + (size_t)count * 2 > chunk->count) {
                    prev_closure = -1;
                    ip += length;
                    continue;
                }
                for (at = 0; at < count; at++) {
                    if (!prov_fill_site_add(
                            provenance,
                            freya_jit_read_u16(
                                chunk, ip + 4 + (size_t)at * 2),
                            (int32_t)i, 2)) {
                        return;
                    }
                }
                prev_closure = -1;
                ip += length;
                continue;
            }
            if (capture >= 0 &&
                !prov_fill_site_add(
                    provenance,
                    freya_jit_read_u16(chunk, ip + 1),
                    (int32_t)i, capture)) {
                return;
            }
            prev_closure =
                opcode == FREYA_OPCODE_MAKE_CLOSURE &&
                        ip + 3 <= chunk->count
                    ? (int32_t)freya_jit_read_u16(chunk, ip + 1)
                    : -1;
            ip += length;
        }
    }
}

/* The bucket a callback function hashes to. Function
   indexes are dense and often consecutive, so the index
   is mixed before the bucket mask is applied. */
static size_t prov_wildcard_bucket(int32_t callback,
                                   size_t bucket_count) {
    uint64_t hash = (uint64_t)(uint32_t)(callback + 1) *
                    UINT64_C(0x9e3779b97f4a7c15);
    hash ^= hash >> 32;
    return (size_t)hash & (bucket_count - 1);
}

/* Whether one recorded site stands before another in
   program order. */
static int prov_wildcard_site_before(Provenance *provenance,
                                     int32_t left, int32_t right) {
    ProvWildcardSite *a = &provenance->wildcard_sites[left];
    ProvWildcardSite *b = &provenance->wildcard_sites[right];
    return a->order < b->order ||
           (a->order == b->order && a->ordinal < b->ordinal);
}

/* Inserts one link into its bucket chain in program
   order, so a search collecting from the chain reaches
   its sites in the order a scan of every wildcard
   caller would have collected them. */
static void prov_wildcard_link_insert(Provenance *provenance,
                                      int32_t *buckets,
                                      size_t bucket_count,
                                      int32_t link_index) {
    ProvWildcardLink *link =
        &provenance->wildcard_links[link_index];
    size_t bucket =
        prov_wildcard_bucket(link->callback, bucket_count);
    int32_t *at = &buckets[bucket];
    while (*at >= 0 &&
           prov_wildcard_site_before(
               provenance,
               provenance->wildcard_links[*at].site,
               link->site)) {
        at = &provenance->wildcard_links[*at].next;
    }
    link->next = *at;
    *at = link_index;
}

/* Grows the wildcard buckets to twice their count and
   reinserts every link in program order. On allocation
   failure the old buckets stay and chains lengthen, so
   a failed allocation costs compile time, never a
   candidate. */
static void prov_wildcard_grow_buckets(Provenance *provenance) {
    size_t capacity = provenance->wildcard_bucket_count == 0
                          ? 64
                          : provenance->wildcard_bucket_count * 2;
    int32_t *buckets =
        (int32_t *)malloc(capacity * sizeof *buckets);
    size_t i;
    if (buckets == NULL) {
        return;
    }
    for (i = 0; i < capacity; i++) {
        buckets[i] = -1;
    }
    for (i = 0; i < provenance->wildcard_link_count; i++) {
        prov_wildcard_link_insert(provenance, buckets, capacity,
                                  (int32_t)i);
    }
    free(provenance->wildcard_buckets);
    provenance->wildcard_buckets = buckets;
    provenance->wildcard_bucket_count = capacity;
}

/* Resolves one recorded site's callback entry and, when
   the resolution completed without the nesting cap or a
   cycle cutting it short, hashes the site by every
   distinct function it names. A site cut short stays
   unresolved and is resolved again by a later search,
   outside the cap or cycle that cut it; the set it
   resolved to this time is still returned, so a search
   the site names collects it exactly as a fresh scan of
   its caller would. Returns 0 only for a site another
   resolution is already resolving, which a fresh scan
   likewise could not name through the cycle. */
static int prov_wildcard_resolve_site(Provenance *provenance,
                                      size_t site_index,
                                      unsigned nesting,
                                      ProvSet *out) {
    ProvEntry callback;
    ProvSet set;
    size_t cap_hits;
    size_t i;
    int32_t named[FREYA_JIT_INLINE_MAX_CANDIDATES];
    size_t named_count = 0;
    *out = prov_set_empty();
    if (site_index >= provenance->wildcard_site_count ||
        provenance->wildcard_sites[site_index].state == 1) {
        return 0;
    }
    callback = provenance->wildcard_sites[site_index].callback;
    if (provenance->wildcard_sites[site_index].state == 2) {
        *out = provenance_resolve_set(provenance, callback,
                                      nesting);
        return 1;
    }
    provenance->wildcard_sites[site_index].state = 1;
    cap_hits = provenance->cap_hits;
    set = provenance_resolve_set(provenance, callback, nesting);
    *out = set;
    if (provenance->cap_hits != cap_hits ||
        provenance->wildcard_buckets == NULL) {
        provenance->wildcard_sites[site_index].state = 0;
        return 1;
    }
    for (i = 0; i < set.count; i++) {
        size_t at;
        if (set.entries[i].dynamic || set.entries[i].prov < 0) {
            continue;
        }
        for (at = 0; at < named_count; at++) {
            if (named[at] == set.entries[i].prov) {
                break;
            }
        }
        if (at == named_count) {
            named[named_count++] = set.entries[i].prov;
        }
    }
    if (provenance->wildcard_link_count + named_count >
        provenance->wildcard_link_capacity) {
        size_t capacity = provenance->wildcard_link_capacity == 0
                              ? 64
                              : provenance->wildcard_link_capacity;
        ProvWildcardLink *grown;
        while (capacity <
               provenance->wildcard_link_count + named_count) {
            capacity *= 2;
        }
        grown = (ProvWildcardLink *)realloc(
            provenance->wildcard_links,
            capacity * sizeof *grown);
        if (grown == NULL) {
            provenance->wildcard_sites[site_index].state = 0;
            return 1;
        }
        provenance->wildcard_links = grown;
        provenance->wildcard_link_capacity = capacity;
    }
    for (i = 0; i < named_count; i++) {
        int32_t link_index;
        if ((provenance->wildcard_link_count + 1) * 2 >
            provenance->wildcard_bucket_count) {
            prov_wildcard_grow_buckets(provenance);
        }
        link_index =
            (int32_t)provenance->wildcard_link_count++;
        provenance->wildcard_links[link_index].site =
            (int32_t)site_index;
        provenance->wildcard_links[link_index].callback =
            named[i];
        provenance->wildcard_links[link_index].next = -1;
        prov_wildcard_link_insert(
            provenance, provenance->wildcard_buckets,
            provenance->wildcard_bucket_count, link_index);
    }
    provenance->wildcard_sites[site_index].state = 2;
    if (provenance->wildcard_sites[site_index].order >= 0 &&
        (size_t)provenance->wildcard_sites[site_index].order <
            provenance->wildcard_caller_count &&
        provenance
                ->wildcard_callers[provenance
                                       ->wildcard_sites[site_index]
                                       .order]
                .unresolved > 0) {
        provenance
            ->wildcard_callers[provenance
                                   ->wildcard_sites[site_index]
                                   .order]
            .unresolved--;
    }
    return 1;
}

/* Collects one recorded site the searched function
   names: the receiver payload of a map or and_then, or
   the first argument of a CALL_VALUE. The site is copied
   first, because collecting can grow the site arena. */
static void prov_wildcard_collect_site(Provenance *provenance,
                                       ProvCollect *collect,
                                       ProvWildcardSite site,
                                       unsigned nesting) {
    if (site.kind == 0) {
        prov_collect_receiver_payload(provenance, collect,
                                      site.value, nesting);
    } else {
        prov_collect(provenance, collect, collect->function, 0,
                     0, site.value);
    }
}

/* Whether a resolved callback set names the searched
   function. */
static int prov_wildcard_set_names(ProvSet set,
                                   int32_t function) {
    size_t i;
    for (i = 0; i < set.count; i++) {
        if (!set.entries[i].dynamic &&
            set.entries[i].prov == function) {
            return 1;
        }
    }
    return 0;
}

/* Scans one caller fresh for the searched filling, with
   site recording off: the caller a named site names, a
   wildcard caller whose recording scan is still running,
   or a wildcard caller the bounded fallback reaches. */
static void prov_wildcard_scan_caller(Provenance *provenance,
                                      int32_t caller,
                                      ProvCollect *collect,
                                      unsigned nesting) {
    int32_t saved = provenance->wildcard_record;
    provenance->wildcard_record = -1;
    provenance_scan_function(provenance, (size_t)caller, NULL,
                             collect, NULL, 0, NULL, nesting);
    provenance->wildcard_record = saved;
}

static int32_t prov_wildcard_skip_caller(Provenance *provenance,
                                         int32_t match_link,
                                         int32_t order);

/* Collects the sites of one wildcard caller that name
   the searched function, in program order, advancing the
   hash chain past this caller. Hashed sites come from
   the chain; sites no resolution has hashed yet - cut
   short by the nesting cap or a cycle, or left unhashed
   by a bucket allocation failure - are resolved here
   and collected when they name the function, merged with
   the hashed sites by site order. The matched and
   unresolved site indexes are snapshotted before any
   collecting, so a nested search collecting from the
   same caller cannot disturb this search's order or
   collect a site twice for it. */
static int32_t prov_wildcard_collect_caller(
    Provenance *provenance, ProvCollect *collect,
    int32_t order, int32_t match_link, unsigned nesting) {
    ProvWildcardCaller caller =
        provenance->wildcard_callers[order];
    int32_t *matched;
    int32_t *unresolved;
    size_t matched_count = 0;
    size_t unresolved_count = 0;
    size_t matched_at = 0;
    size_t unresolved_at = 0;
    int32_t site_index;
    if (caller.unresolved == 0) {
        while (match_link >= 0) {
            ProvWildcardLink link =
                provenance->wildcard_links[match_link];
            ProvWildcardSite site =
                provenance->wildcard_sites[link.site];
            if (site.order < order) {
                match_link = link.next;
                continue;
            }
            if (site.order > order) {
                break;
            }
            match_link = link.next;
            prov_wildcard_collect_site(provenance, collect, site,
                                       nesting);
        }
        return match_link;
    }
    matched = (int32_t *)malloc(
        (size_t)(caller.site_count == 0 ? 1 : caller.site_count) *
        2 * sizeof *matched);
    if (matched == NULL) {
        match_link =
            prov_wildcard_skip_caller(provenance, match_link,
                                      order);
        prov_wildcard_scan_caller(provenance, caller.caller,
                                  collect, nesting);
        return match_link;
    }
    unresolved = matched + caller.site_count;
    while (match_link >= 0) {
        ProvWildcardLink link =
            provenance->wildcard_links[match_link];
        ProvWildcardSite site =
            provenance->wildcard_sites[link.site];
        if (site.order < order) {
            match_link = link.next;
            continue;
        }
        if (site.order > order) {
            break;
        }
        matched[matched_count++] = link.site;
        match_link = link.next;
    }
    for (site_index = caller.site_head; site_index >= 0;
         site_index = provenance->wildcard_sites[site_index]
                          .next_caller) {
        if (provenance->wildcard_sites[site_index].state != 2) {
            unresolved[unresolved_count++] = site_index;
        }
    }
    while (matched_at < matched_count ||
           unresolved_at < unresolved_count) {
        int take_matched;
        if (unresolved_at >= unresolved_count) {
            take_matched = 1;
        } else if (matched_at >= matched_count) {
            take_matched = 0;
        } else {
            take_matched = prov_wildcard_site_before(
                provenance, matched[matched_at],
                unresolved[unresolved_at]);
        }
        if (take_matched) {
            ProvWildcardSite site = provenance->wildcard_sites
                [matched[matched_at++]];
            prov_wildcard_collect_site(provenance, collect, site,
                                       nesting);
        } else {
            ProvSet set;
            size_t at = (size_t)unresolved[unresolved_at++];
            ProvWildcardSite site =
                provenance->wildcard_sites[at];
            if (prov_wildcard_resolve_site(provenance, at,
                                           nesting, &set) &&
                prov_wildcard_set_names(set,
                                        collect->function)) {
                prov_wildcard_collect_site(provenance, collect,
                                           site, nesting);
            }
        }
    }
    free(matched);
    return match_link;
}

/* Advances a hash chain past one wildcard caller whose
   sites a fresh scan of the caller collects instead, so
   no site is collected twice for one search. */
static int32_t prov_wildcard_skip_caller(Provenance *provenance,
                                         int32_t match_link,
                                         int32_t order) {
    while (match_link >= 0 &&
           provenance
                   ->wildcard_sites[provenance->wildcard_links
                                        [match_link]
                                        .site]
                   .order <= order) {
        match_link = provenance->wildcard_links[match_link].next;
    }
    return match_link;
}

/* Builds the wildcard hash index: every wildcard caller
   in program order is scanned once to record its sites,
   then every recorded site is resolved and hashed by
   the callback it names. A nested search continues both
   phases from where the outer search left them - the
   caller and site pointers are shared, and a caller or
   site already in progress is skipped, never rescanned -
   so the build costs one scan per wildcard caller per
   provenance however the searches nest, instead of a
   bounded rescan of the same callers per parameter slot.
   Sites recorded after a nested build resolved the
   earlier ones are resolved by the outer build, and a
   site a resolution cut short stays for a later search
   to resolve. */
static void provenance_wildcard_index(Provenance *provenance,
                                      unsigned nesting) {
    size_t i;
    if (provenance->wildcard_failed) {
        return;
    }
    if (!provenance->wildcard_indexed) {
        size_t count = 0;
        int32_t last = -1;
        provenance->wildcard_indexed = 1;
        for (i = 0; i < provenance->fill_count; i++) {
            ProvFillSite *site = &provenance->fill_sites[i];
            if (site->target < 0 && site->capture == 3 &&
                site->caller != last) {
                count++;
                last = site->caller;
            }
        }
        provenance->wildcard_callers =
            (ProvWildcardCaller *)calloc(
                count == 0 ? 1 : count,
                sizeof *provenance->wildcard_callers);
        provenance->wildcard_order = (int32_t *)malloc(
            (provenance->program->function_count == 0
                 ? 1
                 : provenance->program->function_count) *
            sizeof *provenance->wildcard_order);
        if (provenance->wildcard_callers == NULL ||
            provenance->wildcard_order == NULL) {
            provenance->wildcard_failed = 1;
            return;
        }
        for (i = 0; i < provenance->program->function_count;
             i++) {
            provenance->wildcard_order[i] = -1;
        }
        last = -1;
        for (i = 0; i < provenance->fill_count; i++) {
            ProvFillSite *site = &provenance->fill_sites[i];
            ProvWildcardCaller *caller;
            if (site->target >= 0 || site->capture != 3 ||
                site->caller == last) {
                continue;
            }
            last = site->caller;
            caller = &provenance->wildcard_callers
                          [provenance->wildcard_caller_count];
            caller->caller = site->caller;
            caller->site_head = -1;
            caller->site_tail = -1;
            if (site->caller >= 0 &&
                (size_t)site->caller <
                    provenance->program->function_count) {
                provenance->wildcard_order[site->caller] =
                    (int32_t)provenance->wildcard_caller_count;
            }
            provenance->wildcard_caller_count++;
        }
    }
    while (provenance->wildcard_next <
           provenance->wildcard_caller_count) {
        size_t order = provenance->wildcard_next++;
        ProvWildcardCaller *caller =
            &provenance->wildcard_callers[order];
        int32_t saved;
        if (caller->state != 0) {
            continue;
        }
        caller->state = 1;
        saved = provenance->wildcard_record;
        provenance->wildcard_record = (int32_t)order;
        provenance_scan_function(provenance,
                                 (size_t)caller->caller, NULL,
                                 NULL, NULL, 0, NULL,
                                 nesting + 1);
        provenance->wildcard_record = saved;
        provenance->wildcard_callers[order].state = 2;
    }
    if (provenance->wildcard_buckets == NULL &&
        provenance->wildcard_site_count > 0) {
        size_t capacity = 64;
        while (capacity < provenance->wildcard_site_count * 2) {
            capacity *= 2;
        }
        provenance->wildcard_buckets =
            (int32_t *)malloc(capacity *
                              sizeof *provenance
                                  ->wildcard_buckets);
        if (provenance->wildcard_buckets != NULL) {
            provenance->wildcard_bucket_count = capacity;
            for (i = 0; i < capacity; i++) {
                provenance->wildcard_buckets[i] = -1;
            }
        }
    }
    while (provenance->wildcard_resolve_next <
           provenance->wildcard_site_count) {
        size_t site_index = provenance->wildcard_resolve_next++;
        ProvSet set;
        if (provenance->wildcard_sites[site_index].state == 0) {
            prov_wildcard_resolve_site(provenance, site_index,
                                       nesting + 1, &set);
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
    /* The collected distinct fillings, owned by the
       frame and freed when it completes. */
    ProvEntry *raw;
    size_t raw_count;
    size_t next;
    int collected;
    /* Filling frequency of the entry that named this
       slot, scaling its candidates into the parent
       frame; one at the root. */
    uint32_t scale;
    ProvSet result;
} ProvSlotFrame;

/* The candidates a parameter or capture slot is filled
   with: the most frequent
   FREYA_JIT_INLINE_MAX_CANDIDATES distinct fillings
   among the first FREYA_JIT_PROVENANCE_MAX_FILLINGS
   distinct informative filling entries in program
   order, resolved, each entry carrying how many filling
   sites named it. A slot filled from another slot
   follows the chain iteratively over an explicit heap
   stack, each frame accumulating its own set, so a
   chain of any length costs heap, not C stack; a cycle
   contributes nothing. A function called with several
   different closures names them all, most frequent
   first, and the splice site guards for each in turn.
   Every collected filling is resolved even once eight
   candidates are named, so a later, more frequent
   filling can still take a guard. */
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
    if (record == NULL) {
        return result;
    }
    if (record->state == 1) {
        provenance->cap_hits++;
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
            frame->raw = NULL;
            frame->raw_count = 0;
            frame->next = 0;
            frame->collected = 0;
            frame->scale = 1;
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
                size_t bounded_callers = 0;
                /* A map or and_then callback takes one
                   argument, so a wildcard site can fill
                   only the first parameter of a one
                   argument function; every other slot
                   search skips wildcard callers without
                   scanning them. */
                int wildcard =
                    !collect.capture && collect.slot == 0 &&
                    collect.function >= 0 &&
                    (size_t)collect.function <
                        provenance->program->function_count &&
                    provenance->program
                            ->functions[collect.function]
                            .arity == 1;
                int indexed = 0;
                int32_t match_link = -1;
                if (wildcard &&
                    (provenance->wildcard_indexed ||
                     nesting <=
                         FREYA_JIT_PROVENANCE_WILDCARD_BUILD_NESTING)) {
                    provenance_wildcard_index(provenance,
                                              nesting);
                }
                if (wildcard && provenance->wildcard_indexed &&
                    !provenance->wildcard_failed) {
                    indexed = 1;
                    if (provenance->wildcard_buckets != NULL) {
                        match_link = provenance->wildcard_buckets
                            [prov_wildcard_bucket(
                                collect.function,
                                provenance
                                    ->wildcard_bucket_count)];
                    }
                }
                /* Filling sites stand grouped by caller in
                   program order. A caller holding a site
                   that names the searched slot is scanned
                   fresh once, collecting every filling it
                   holds; a wildcard caller holding no such
                   site collects from the hash index, in the
                   same program order, however many wildcard
                   callers precede it. A wildcard caller
                   whose recording scan is still running, and
                   every wildcard caller when the index could
                   not be built, is scanned fresh under the
                   bounded fallback. */
                i = 0;
                while (i < provenance->fill_count &&
                       collect.count <
                           FREYA_JIT_PROVENANCE_MAX_FILLINGS) {
                    size_t j = i;
                    int32_t caller =
                        provenance->fill_sites[i].caller;
                    int named = 0;
                    int wild = 0;
                    int32_t order = -1;
                    while (j < provenance->fill_count &&
                           provenance->fill_sites[j].caller ==
                               caller) {
                        ProvFillSite *site =
                            &provenance->fill_sites[j];
                        if (site->target == collect.function &&
                            (site->capture == collect.capture ||
                             ((site->capture == 2 ||
                               site->capture == 3) &&
                              !collect.capture &&
                              collect.slot == 0))) {
                            named = 1;
                        }
                        if (site->target < 0 &&
                            site->capture == 3 && wildcard) {
                            wild = 1;
                        }
                        j++;
                    }
                    if (indexed && caller >= 0 &&
                        (size_t)caller <
                            provenance->program->function_count) {
                        order =
                            provenance->wildcard_order[caller];
                    }
                    if (named) {
                        if (order >= 0) {
                            match_link =
                                prov_wildcard_skip_caller(
                                    provenance, match_link,
                                    order);
                        }
                        prov_wildcard_scan_caller(
                            provenance, caller, &collect,
                            nesting + 1);
                    } else if (wild && order >= 0 &&
                               provenance
                                       ->wildcard_callers[order]
                                       .state == 2) {
                        match_link =
                            prov_wildcard_collect_caller(
                                provenance, &collect, order,
                                match_link, nesting + 1);
                    } else if (wild &&
                               (order >= 0 ||
                                bounded_callers <
                                    FREYA_JIT_PROVENANCE_MAX_CALLBACK_CALLERS)) {
                        if (order >= 0) {
                            match_link =
                                prov_wildcard_skip_caller(
                                    provenance, match_link,
                                    order);
                        } else {
                            bounded_callers++;
                        }
                        prov_wildcard_scan_caller(
                            provenance, caller, &collect,
                            nesting + 1);
                    }
                    i = j;
                }
            }
            frame = &stack[stack_count - 1];
            frame->raw = collect.entries;
            frame->raw_count = collect.count;
            free(collect.buckets);
            frame->collected = 1;
            continue;
        }
        if (frame->next >= frame->raw_count) {
            ProvSlot *slot_record =
                &provenance->slots[frame->record];
            uint32_t scale = frame->scale;
            slot_record->set = frame->result;
            slot_record->state = 2;
            result = frame->result;
            free(frame->raw);
            frame->raw = NULL;
            stack_count--;
            if (stack_count == 0) {
                break;
            }
            prov_set_merge(provenance,
                            &stack[stack_count - 1].result,
                            prov_set_scaled(result, scale));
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
                prov_set_merge_entry(
                    provenance,
                    &stack[stack_count - 1].result, entry,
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
            frame->raw = NULL;
            frame->raw_count = 0;
            frame->next = 0;
            frame->collected = 0;
            frame->scale = prov_weight(entry);
            frame->result = prov_set_empty();
            next_record->state = 1;
            continue;
        }
        prov_set_merge_entry(
            provenance,
            &stack[stack_count - 1].result, entry,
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
        free(frame->raw);
    }
    free(stack);
    return result;
}

/* The hash one collected filling coalesces by. It
   covers exactly what prov_entry_same compares - the
   candidate, owner, slot, dynamic marker, and the place
   descriptor recursively with its map keys - and
   nothing it ignores, such as weight or a constant the
   entry carries, so two entries the comparison calls
   the same filling always hash alike and land in one
   bucket chain. The walk is truncated in depth, in
   descriptors visited, and in elements per descriptor:
   truncation is deterministic, so equal descriptors
   still hash alike, and a collision past the truncation
   only costs the full comparison in the probe. */
static uint64_t prov_hash_mix(uint64_t hash, uint64_t value) {
    hash ^= value + UINT64_C(0x9e3779b97f4a7c15) +
            (hash << 6) + (hash >> 2);
    return hash;
}

static uint64_t prov_entry_hash_budget(Provenance *provenance,
                                       ProvEntry entry,
                                       unsigned depth,
                                       size_t *budget);

static uint64_t prov_place_hash_budget(Provenance *provenance,
                                       int32_t place_index,
                                       unsigned depth,
                                       size_t *budget) {
    ProvPlace *place;
    uint64_t hash;
    size_t i;
    size_t hashed;
    if (place_index < 0) {
        return prov_hash_mix(UINT64_C(0x51ab3f),
                             (uint64_t)(place_index + 2));
    }
    if ((size_t)place_index >= provenance->place_count ||
        depth > 32 || *budget == 0) {
        return UINT64_C(0x9e3779b97f4a7c15);
    }
    (*budget)--;
    place = &provenance->places[place_index];
    hash = prov_hash_mix((uint64_t)place->count,
                         place->keys != NULL ? 1 : 0);
    hash = prov_hash_mix(hash, (uint64_t)(place->variant + 2));
    hashed = place->count < 16 ? place->count : 16;
    for (i = 0; i < hashed; i++) {
        hash = prov_hash_mix(
            hash, prov_entry_hash_budget(provenance,
                                         place->elems[i],
                                         depth + 1, budget));
        if (place->keys != NULL) {
            ProvEntry key = place->keys[i];
            size_t at;
            size_t bytes = key.const_str_len < 64
                               ? key.const_str_len
                               : 64;
            hash = prov_hash_mix(hash, key.has_const ? 1 : 0);
            hash = prov_hash_mix(hash,
                                 (uint64_t)key.const_int);
            hash = prov_hash_mix(
                hash, key.has_const_str ? 1 : 0);
            hash = prov_hash_mix(hash,
                                 (uint64_t)key.const_str_len);
            for (at = 0; key.has_const_str &&
                         key.const_str != NULL && at < bytes;
                 at++) {
                hash = prov_hash_mix(
                    hash, (uint8_t)key.const_str[at]);
            }
        }
    }
    return hash;
}

static uint64_t prov_entry_hash_budget(Provenance *provenance,
                                       ProvEntry entry,
                                       unsigned depth,
                                       size_t *budget) {
    uint64_t hash = prov_hash_mix((uint64_t)(uint32_t)entry.prov,
                                  (uint64_t)(uint32_t)entry.owner);
    hash = prov_hash_mix(hash, (uint64_t)(uint32_t)entry.slot);
    hash = prov_hash_mix(hash, entry.dynamic ? 1 : 0);
    hash = prov_hash_mix(hash,
                         prov_place_hash_budget(
                             provenance, entry.place, depth,
                             budget));
    return hash;
}

static uint64_t prov_entry_hash(Provenance *provenance,
                                ProvEntry entry) {
    size_t budget = 64;
    return prov_entry_hash_budget(provenance, entry, 0,
                                  &budget);
}

/* Grows the collect hash index to twice its buckets and
   rehashes the entries already collected into it. On
   allocation failure the index is dropped and
   coalescing falls back to the linear scan, so a failed
   allocation costs compile time, never a candidate. */
static int prov_collect_grow_buckets(Provenance *provenance,
                                     ProvCollect *collect) {
    size_t capacity = collect->bucket_count == 0
                          ? 64
                          : collect->bucket_count * 2;
    int32_t *buckets =
        (int32_t *)malloc(capacity * sizeof *buckets);
    size_t i;
    if (buckets == NULL) {
        free(collect->buckets);
        collect->buckets = NULL;
        collect->bucket_count = 0;
        collect->hash_failed = 1;
        return 0;
    }
    for (i = 0; i < capacity; i++) {
        buckets[i] = -1;
    }
    for (i = 0; i < collect->count; i++) {
        size_t at = (size_t)prov_entry_hash(
                        provenance, collect->entries[i]) &
                    (capacity - 1);
        while (buckets[at] >= 0) {
            at = (at + 1) & (capacity - 1);
        }
        buckets[at] = (int32_t)i;
    }
    free(collect->buckets);
    collect->buckets = buckets;
    collect->bucket_count = capacity;
    return 1;
}

/* Collects one filling of the searched slot. A filling
   already collected gains frequency instead of a second
   entry, even once the distinct bound is full, so the
   count is every filling site the scan reached.
   Coalescing probes the hash index, so a filling site
   pays the full place comparison only against entries
   that hash alike instead of against every distinct
   filling collected before it. */
static void prov_collect(Provenance *provenance,
                         ProvCollect *collect, int32_t function,
                         int32_t slot, int capture,
                         ProvEntry entry) {
    size_t i;
    size_t bucket = 0;
    int hashed = 0;
    if (collect == NULL || collect->function != function ||
        collect->slot != slot || collect->capture != capture ||
        !prov_informative(entry)) {
        return;
    }
    if (collect->buckets == NULL && !collect->hash_failed) {
        prov_collect_grow_buckets(provenance, collect);
    }
    if (collect->buckets != NULL) {
        size_t mask = collect->bucket_count - 1;
        bucket = (size_t)prov_entry_hash(provenance, entry) &
                 mask;
        while (collect->buckets[bucket] >= 0) {
            ProvEntry seen =
                collect->entries[collect->buckets[bucket]];
            if (seen.owner == entry.owner &&
                seen.slot == entry.slot &&
                prov_entry_same(provenance, seen, entry)) {
                collect->entries[collect->buckets[bucket]]
                    .weight = prov_weight_sum(
                    prov_weight(seen), prov_weight(entry));
                return;
            }
            bucket = (bucket + 1) & mask;
        }
        hashed = 1;
    } else {
        for (i = 0; i < collect->count; i++) {
            ProvEntry seen = collect->entries[i];
            if (seen.owner == entry.owner &&
                seen.slot == entry.slot &&
                prov_entry_same(provenance, seen, entry)) {
                collect->entries[i].weight = prov_weight_sum(
                    prov_weight(seen), prov_weight(entry));
                return;
            }
        }
    }
    if (collect->count >= FREYA_JIT_PROVENANCE_MAX_FILLINGS) {
        return;
    }
    if (collect->count == collect->capacity) {
        size_t capacity = collect->capacity == 0
                              ? 32
                              : collect->capacity * 2;
        ProvEntry *grown = (ProvEntry *)realloc(
            collect->entries, capacity * sizeof *grown);
        if (grown == NULL) {
            return;
        }
        collect->entries = grown;
        collect->capacity = capacity;
    }
    if (hashed &&
        (collect->count + 1) * 2 > collect->bucket_count) {
        if (prov_collect_grow_buckets(provenance, collect)) {
            size_t mask = collect->bucket_count - 1;
            bucket = (size_t)prov_entry_hash(provenance,
                                             entry) &
                     mask;
            while (collect->buckets[bucket] >= 0) {
                bucket = (bucket + 1) & mask;
            }
        } else {
            hashed = 0;
        }
    }
    entry.weight = prov_weight(entry);
    if (hashed) {
        collect->buckets[bucket] = (int32_t)collect->count;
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
   callees per CALL_VALUE offset, the candidate callbacks
   per Maybe and Result map and and_then core-method
   offset, and the candidate trait methods per
   CALL_DYNAMIC offset, or -1. When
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
                        provenance, collect, callee, collect->slot, 1,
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
                prov_collect(provenance, collect, callee, collect->slot, 0,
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
            ProvSet results = prov_set_empty();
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
                if (named >= 0) {
                    /* The result names every candidate's
                       return, weighed by the candidate's
                       filling frequency, so a closure or
                       dynamic value a guarded call returns
                       keeps its whole candidate set. */
                    ProvEntry result = prov_unknown();
                    result.prov = -named - 2;
                    result.weight =
                        prov_weight(set.entries[at]);
                    prov_set_add(provenance, &results, result);
                }
            }
            if (collect != NULL && !collect->capture &&
                collect->slot >= 0 && collect->slot < argc &&
                depth >= argc) {
                for (at = 0; at < seen_count; at++) {
                    prov_collect(provenance, collect, seen[at],
                                 collect->slot, 0,
                                 prov[depth - argc +
                                      collect->slot]);
                }
            }
            if (argc >= 1 && depth > argc) {
                prov_wildcard_record(provenance, function_index,
                                     1, entry,
                                     prov[depth - argc]);
            }
            pops = (long)argc + 1;
            pushes = 1;
            pushed = prov_entry_from_set(provenance, results);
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
            ProvSet results = prov_set_empty();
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
                if (named >= 0) {
                    ProvEntry result = prov_unknown();
                    result.prov = -named - 2;
                    result.weight = prov_weight(method);
                    prov_set_add(provenance, &results, result);
                }
            }
            if (collect != NULL && !collect->capture &&
                collect->slot > 0 && collect->slot <= argc &&
                depth >= argc) {
                for (at = 0; at < seen_count; at++) {
                    prov_collect(provenance, collect, seen[at],
                                 collect->slot, 0,
                                 prov[depth - argc +
                                      collect->slot - 1]);
                }
            }
            pops = (long)argc + 1;
            pushes = 1;
            pushed = prov_entry_from_set(provenance, results);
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
                pushed = prov_merge_entries(provenance, found,
                                            arg2);
                break;
            }
            case FREYA_CORE_OPTION_VALUE_OR:
            case FREYA_CORE_RESULT_VALUE_OR:
                pushed = prov_value_or_entry(
                    provenance, receiver, arg, nesting + 1);
                break;
            case FREYA_CORE_OPTION_MAP:
            case FREYA_CORE_RESULT_MAP:
            case FREYA_CORE_OPTION_AND_THEN:
            case FREYA_CORE_RESULT_AND_THEN: {
                int and_then =
                    method == FREYA_CORE_OPTION_AND_THEN ||
                    method == FREYA_CORE_RESULT_AND_THEN;
                if (argc >= 2) {
                    if (candidates != NULL) {
                        /* Name the callback candidates at
                           the core-method offset, the same
                           way a CALL_VALUE operand names
                           its callees: the inline transform
                           rewrites a present receiver into
                           a guarded call of the callback on
                           the payload, and the guard, not
                           this naming, decides whether the
                           spliced body runs. An absent
                           receiver never reaches that call,
                           and a callback no filling named
                           guard-misses into the shared
                           CALL_VALUE helper. */
                        ProvSet set = provenance_resolve_set(
                            provenance, arg, nesting + 1);
                        int32_t seen
                            [FREYA_JIT_INLINE_MAX_CANDIDATES];
                        size_t seen_count = 0;
                        size_t at;
                        for (at = 0; at < set.count; at++) {
                            int32_t named =
                                !set.entries[at].dynamic &&
                                        set.entries[at].prov >= 0
                                    ? set.entries[at].prov
                                    : -1;
                            prov_name_candidate(
                                candidates->closure, ip, named,
                                seen, &seen_count);
                        }
                    }
                    prov_collect_callback_payload(
                        provenance, collect, receiver, arg,
                        nesting + 1);
                    prov_wildcard_record(provenance,
                                         function_index, 0, arg,
                                         receiver);
                }
                pushed = prov_map_and_then_entry(
                    provenance, receiver, arg, and_then,
                    nesting + 1);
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
        case FREYA_OPCODE_BUILD_ARRAY_FUSED:
        case FREYA_OPCODE_BUILD_TUPLE:
        case FREYA_OPCODE_BUILD_TUPLE_FUSED: {
            uint16_t count = freya_jit_read_u16(chunk, ip + 1);
            if (depth >= count) {
                int32_t place =
                    prov_place_new(provenance, count, 0);
                if (place >= 0) {
                    memcpy(provenance->places[place].elems,
                           &prov[depth - count],
                           count * sizeof(ProvEntry));
                    if (opcode ==
                            FREYA_OPCODE_BUILD_TUPLE_FUSED ||
                        opcode ==
                            FREYA_OPCODE_BUILD_ARRAY_FUSED) {
                        prov_wrap_fused(
                            provenance, chunk, ip + 3, count,
                            provenance->places[place].elems,
                            count, (size_t)-1);
                    }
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
                    if (opcode ==
                        FREYA_OPCODE_BUILD_STRUCT_FUSED) {
                        prov_wrap_fused(
                            provenance, chunk,
                            ip + 5 + (size_t)count * 2, count,
                            provenance->places[place].elems,
                            size, ip + 5);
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
                    /* The variant operand tells a value_or
                       whether the payload is the value it
                       selects or the void or error it
                       discards. */
                    if (ip + 5 <= chunk->count) {
                        provenance->places[place].variant =
                            freya_jit_read_u16(chunk, ip + 3);
                    }
                    pushed.place = place;
                }
            }
            break;
        case FREYA_OPCODE_BUILD_ENUM_FUSED: {
            /* The payload place is the tuple or structure
               place its construction values build, fused
               elements or fields wrapped, and the pushed
               entry wraps that place in the enumeration
               place BUILD_ENUM would have built, variant
               recorded. */
            uint16_t struct_index =
                freya_jit_read_u16(chunk, ip + 5);
            uint16_t count = freya_jit_read_u16(chunk, ip + 7);
            size_t fields = struct_index == 0xFFFFu
                                ? 0
                                : (size_t)count * 2;
            pops = count;
            pushes = 1;
            if (depth >= count &&
                ip + 9 + fields <= chunk->count) {
                size_t size = count;
                uint16_t at;
                int32_t payload_place;
                int32_t place;
                if (struct_index != 0xFFFFu) {
                    size = 0;
                    for (at = 0; at < count; at++) {
                        uint16_t field = freya_jit_read_u16(
                            chunk, ip + 9 + (size_t)at * 2);
                        if ((size_t)field + 1 > size) {
                            size = field + 1;
                        }
                    }
                }
                payload_place =
                    prov_place_new(provenance, size, 0);
                if (payload_place < 0) {
                    break;
                }
                if (struct_index == 0xFFFFu) {
                    memcpy(
                        provenance->places[payload_place].elems,
                        &prov[depth - count],
                        count * sizeof(ProvEntry));
                } else {
                    for (at = 0; at < count; at++) {
                        uint16_t field = freya_jit_read_u16(
                            chunk, ip + 9 + (size_t)at * 2);
                        provenance->places[payload_place]
                            .elems[field] =
                            prov[depth - count + at];
                    }
                }
                prov_wrap_fused(
                    provenance, chunk, ip + 9 + fields, count,
                    provenance->places[payload_place].elems,
                    size,
                    struct_index == 0xFFFFu ? (size_t)-1
                                           : ip + 9);
                place = prov_place_new(provenance, 1, 0);
                if (place >= 0) {
                    provenance->places[place].elems[0] =
                        prov_unknown();
                    provenance->places[place].elems[0].place =
                        payload_place;
                    provenance->places[place].variant =
                        freya_jit_read_u16(chunk, ip + 3);
                    pushed.place = place;
                }
            }
            break;
        }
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
        case FREYA_OPCODE_MAP_GET_OR_PROBE: {
            /* The probe leaves the stored value or void:
               its entry is the element a present key
               names, carried under the default expression
               until the select merges the two. Without
               this case the generic stack effect left the
               map receiver entry as the result, so a
               get_or result named no candidate at all. */
            ProvEntry key = depth > 0 ? prov[depth - 1]
                                      : prov_unknown();
            ProvEntry receiver = depth > 1 ? prov[depth - 2]
                                           : prov_unknown();
            pushed = prov_map_elem(provenance, receiver, key,
                                   nesting + 1);
            pops = 2;
            pushes = 1;
            break;
        }
        case FREYA_OPCODE_MAP_GET_OR_SELECT: {
            ProvEntry fallback = depth > 0 ? prov[depth - 1]
                                           : prov_unknown();
            ProvEntry found = depth > 1 ? prov[depth - 2]
                                        : prov_unknown();
            pushed = prov_merge_entries(provenance, found,
                                        fallback);
            pops = 2;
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
            int32_t place =
                mode == FREYA_DYNAMIC_UPCAST
                    ? -1
                    : prov_place_new(provenance, count, 0);
            if (collect != NULL && !collect->capture &&
                collect->slot == 0 && depth > 0 &&
                mode != FREYA_DYNAMIC_UPCAST &&
                mode != FREYA_DYNAMIC_ITERATOR &&
                ip + 4 + (size_t)count * 2 <= chunk->count) {
                /* A vtable naming the searched trait method
                   fills its self slot with the concrete
                   value on top of the stack, below the
                   trait and concrete name constants. */
                uint16_t at;
                for (at = 0; at < count; at++) {
                    if (freya_jit_read_u16(
                            chunk,
                            ip + 4 + (size_t)at * 2) ==
                        collect->function) {
                        prov_collect(provenance, collect,
                                     collect->function, 0, 0,
                                     prov[depth - 1]);
                        break;
                    }
                }
            }
            if (mode == FREYA_DYNAMIC_UPCAST && depth > 0 &&
                ip + 4 + (size_t)count * 2 <= chunk->count) {
                /* Upcast: the source dynamic value is on
                   top; each operand names a source slot.
                   Every filling the source resolves to
                   upcasts to its own vtable descriptor, so
                   an inner candidate set survives the
                   upcast instead of naming only the first
                   filling's methods. */
                ProvSet sources = provenance_resolve_set(
                    provenance, prov[depth - 1], nesting + 1);
                ProvSet result = prov_set_empty();
                size_t at;
                for (at = 0; at < sources.count; at++) {
                    ProvEntry source = sources.entries[at];
                    int32_t upcast;
                    uint16_t slot_at;
                    if (source.place < 0 ||
                        (size_t)source.place >=
                            provenance->place_count) {
                        continue;
                    }
                    upcast = prov_place_new(provenance, count, 0);
                    if (upcast < 0) {
                        continue;
                    }
                    for (slot_at = 0; slot_at < count;
                         slot_at++) {
                        uint16_t slot = freya_jit_read_u16(
                            chunk,
                            ip + 4 + (size_t)slot_at * 2);
                        if (slot <
                            provenance->places[source.place]
                                .count) {
                            provenance->places[upcast]
                                .elems[slot_at] =
                                provenance->places[source.place]
                                    .elems[slot];
                        }
                    }
                    {
                        ProvEntry entry = prov_unknown();
                        entry.place = upcast;
                        entry.dynamic = 1;
                        entry.weight = prov_weight(source);
                        prov_set_add(provenance, &result, entry);
                    }
                }
                pushed = prov_entry_from_set(provenance, result);
            } else if (place >= 0 &&
                       mode != FREYA_DYNAMIC_ITERATOR &&
                       ip + 4 + (size_t)count * 2 <=
                           chunk->count) {
                uint16_t at;
                for (at = 0; at < count; at++) {
                    provenance->places[place].elems[at].prov =
                        freya_jit_read_u16(
                            chunk, ip + 4 + (size_t)at * 2);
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
        case FREYA_OPCODE_POP:
        case FREYA_OPCODE_DEFER_PUSH:
        case FREYA_OPCODE_YIELD:
            pops = 1;
            break;
        case FREYA_OPCODE_DEFER_RUN:
            pops = 0;
            break;
        /* A scalar result carries no candidate and no
           constant: the generic stack effect below would
           leave an operand entry in the result slot, and
           a stale constant there narrows a later map key
           or index read to the wrong element or to none,
           losing the stored candidate a get_or merge
           names. pops = -2 marks the result unknown
           whatever the depth delta says the operands
           were. */
        case FREYA_OPCODE_ADD_INTEGER:
        case FREYA_OPCODE_ADD_FLOAT:
        case FREYA_OPCODE_CONCAT:
        case FREYA_OPCODE_SUB_INTEGER:
        case FREYA_OPCODE_SUB_FLOAT:
        case FREYA_OPCODE_MUL_INTEGER:
        case FREYA_OPCODE_MUL_FLOAT:
        case FREYA_OPCODE_DIV_INTEGER:
        case FREYA_OPCODE_DIV_FLOAT:
        case FREYA_OPCODE_MOD_INTEGER:
        case FREYA_OPCODE_NEG_INTEGER:
        case FREYA_OPCODE_NEG_FLOAT:
        case FREYA_OPCODE_NOT:
        case FREYA_OPCODE_EQ_INTEGER:
        case FREYA_OPCODE_EQ_FLOAT:
        case FREYA_OPCODE_EQ_BOOLEAN:
        case FREYA_OPCODE_EQ_STRING:
        case FREYA_OPCODE_NE_INTEGER:
        case FREYA_OPCODE_NE_FLOAT:
        case FREYA_OPCODE_NE_BOOLEAN:
        case FREYA_OPCODE_NE_STRING:
        case FREYA_OPCODE_LT_INTEGER:
        case FREYA_OPCODE_LE_INTEGER:
        case FREYA_OPCODE_GT_INTEGER:
        case FREYA_OPCODE_GE_INTEGER:
        case FREYA_OPCODE_LT_FLOAT:
        case FREYA_OPCODE_LE_FLOAT:
        case FREYA_OPCODE_GT_FLOAT:
        case FREYA_OPCODE_GE_FLOAT:
        case FREYA_OPCODE_LT_STRING:
        case FREYA_OPCODE_LE_STRING:
        case FREYA_OPCODE_GT_STRING:
        case FREYA_OPCODE_GE_STRING:
        case FREYA_OPCODE_BIT_AND_INTEGER:
        case FREYA_OPCODE_BIT_OR_INTEGER:
        case FREYA_OPCODE_BIT_XOR_INTEGER:
        case FREYA_OPCODE_BIT_NOT_INTEGER:
        case FREYA_OPCODE_SHL_INTEGER:
        case FREYA_OPCODE_SHR_INTEGER:
        case FREYA_OPCODE_POW_INTEGER:
        case FREYA_OPCODE_POW_FLOAT:
        case FREYA_OPCODE_FLOOR_DIV_INTEGER:
        case FREYA_OPCODE_FLOOR_DIV_FLOAT:
        case FREYA_OPCODE_REPEAT_STRING:
        case FREYA_OPCODE_CONTAINS_INTEGER:
        case FREYA_OPCODE_CONTAINS_FLOAT:
        case FREYA_OPCODE_CONTAINS_BOOLEAN:
        case FREYA_OPCODE_CONTAINS_STRING:
        case FREYA_OPCODE_CONTAINS_ENUM:
        case FREYA_OPCODE_CONTAINS_RANGE:
        case FREYA_OPCODE_SUBSTRING:
        case FREYA_OPCODE_IN_RANGE:
        case FREYA_OPCODE_SLICE_ARRAY:
        case FREYA_OPCODE_SLICE_STRING:
        case FREYA_OPCODE_BUILD_RANGE:
        case FREYA_OPCODE_ENUM_TAG:
        case FREYA_OPCODE_EQ_ENUM:
        case FREYA_OPCODE_NE_ENUM:
        case FREYA_OPCODE_EQ_RANGE:
        case FREYA_OPCODE_NE_RANGE:
        case FREYA_OPCODE_RANGE_START:
        case FREYA_OPCODE_RANGE_END:
        case FREYA_OPCODE_RANGE_INCLUSIVE:
        case FREYA_OPCODE_EQ_TUPLE:
        case FREYA_OPCODE_NE_TUPLE:
        case FREYA_OPCODE_CONTAINS_TUPLE:
        case FREYA_OPCODE_TO_STRING_INTEGER:
        case FREYA_OPCODE_TO_STRING_FLOAT:
        case FREYA_OPCODE_TO_STRING_BOOLEAN:
        case FREYA_OPCODE_TO_STRING_CHARACTER:
        case FREYA_OPCODE_FORMAT_VALUE:
        case FREYA_OPCODE_EQ_COLLECTION:
        case FREYA_OPCODE_CONTAINS_COLLECTION:
        case FREYA_OPCODE_BUILD_STRING:
        case FREYA_OPCODE_EQ_IDENTITY:
        case FREYA_OPCODE_NE_IDENTITY:
        case FREYA_OPCODE_AWAIT:
            pops = -2;
            break;
        default:
            break;
        }
        if (pops < 0) {
            /* Generic stack effect from the proven depths of
               this instruction and its fallthrough successor.
               A stale provenance entry can survive below a
               result this way; the guard makes that a miss,
               not a hazard. A scalar result marked above
               instead replaces the operand entry it would
               have survived in with an unknown entry. */
            if (ip + length < chunk->count &&
                depths[ip + length] >= 0) {
                long delta =
                    (long)depths[ip + length] - depth;
                if (delta > 0) {
                    pops = 0;
                    pushes = delta;
                } else if (pops == -2) {
                    pops = -delta + 1;
                    pushes = 1;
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
   candidates, most frequent filling first, or -1.
   Returns 0 when no candidate array is available. */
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
    provenance.wildcard_record = -1;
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
    free(provenance.sets);
    free(provenance.slots);
    free(provenance.fill_sites);
    free(provenance.wildcard_callers);
    free(provenance.wildcard_order);
    free(provenance.wildcard_sites);
    free(provenance.wildcard_links);
    free(provenance.wildcard_buckets);
    free(provenance.return_set);
    free(provenance.resolved);
    return 1;
}
