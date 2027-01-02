#include "vm/internal.h"

#include <stdlib.h>
#include <string.h>

/* Map OF K AND V and Set OF T: open-addressing hash tables with
   insertion-order iteration. A collection is a heap array (the shell):
   slot 0 is the backing array, or void while the regions live inline;
   slot 1 packs entries capacity (high word) and bucket count (low
   word); slot 2 packs used count (high) and live count (low). Entries
   follow (inline from slot 3, else in the backing) in insertion order;
   removal leaves a tombstone key and void value, and compaction moves
   live entries down and rebuilds buckets when tombstones outnumber
   live entries past a small floor. Buckets are a power-of-two count of
   packed 64-bit slots (hash bits high, entry position + 1 low; 0
   empty; all-ones high over zero low is a bucket tombstone), four to a
   value slot past the entries, with triangular probing and cached hash
   bits. The shell never moves: growth replaces the inline regions with
   a backing array in slot 0, so aliases observe mutation through the
   same shell. Live length tracks used entry slots so reference
   counting and the cycle collector walk exactly those; buckets sit
   past the live length and hold only integers. Remove, compaction, and
   clear allocate nothing. External entries accessors compact first and
   return dense live entries. Get, contains, insert, and remove are
   average O(1) (growth at load factor 0.7); keys, values, entries, and
   elements are O(n) snapshots. Hashing is deterministic; strings cache
   their hash, and hash-flooding resistance is not claimed. */

#define COLLECTION_BACKING 0
#define COLLECTION_SHAPE 1
#define COLLECTION_COUNT 2
#define COLLECTION_INLINE_ENTRIES 3

/* Test/diagnostic counters, never shown in program output:
   string byte hashes the C code computes (a header cache
   hit computes nothing and counts nothing) and bucket
   slots the C find/insert probing examines on this thread.
   The JIT inline probe walks and hashes in native code
   and counts neither, so the counters bound the C work
   from above. They let a regression prove a parse hashes
   each object key once, a reused key object hashes once
   however often it probes, and each bucket chain probes
   once, without measuring time. */
#if defined(_MSC_VER)
#define FREYA_TLS __declspec(thread)
#else
#define FREYA_TLS __thread
#endif
static FREYA_TLS size_t string_key_hashes;
static FREYA_TLS size_t collection_probes;

size_t freya_vm_string_key_hashes(void) {
    return string_key_hashes;
}

size_t freya_vm_collection_probes(void) {
    return collection_probes;
}

static inline uint64_t hash_mix(uint64_t hash) {
    hash ^= hash >> 30;
    hash *= UINT64_C(0xBF58476D1CE4E5B9);
    hash ^= hash >> 27;
    hash *= UINT64_C(0x94D049BB133111EB);
    hash ^= hash >> 31;
    return hash;
}

static inline uint64_t hash_load64(const char *data) {
    uint64_t word;
    memcpy(&word, data, sizeof word);
    return word;
}

static inline uint64_t hash_load32(const char *data) {
    uint32_t word;
    memcpy(&word, data, sizeof word);
    return word;
}

/* Word-at-a-time string hash. Overlapping head and tail loads
   cover every byte of short strings without reading outside
   data[0..length); long strings fold 16 bytes per step. The
   caller applies the splitmix64 finalizer, which avalanches the
   low bits the bucket mask consumes. */
static uint64_t hash_bytes(uint64_t hash, const char *data,
                           size_t length) {
    hash ^= (uint64_t)length * UINT64_C(0x9E3779B97F4A7C15);
    if (length >= 16) {
        size_t at = 0;
        while (at + 16 <= length) {
            hash = hash_mix(hash ^ hash_load64(data + at));
            hash ^= hash_load64(data + at + 8);
            at += 16;
        }
        if (at < length) {
            hash ^= hash_load64(data + length - 8);
        }
    } else if (length >= 8) {
        /* Mix between the overlapping loads: XORing both into
           the same accumulator first cancels exactly at length
           8, where head and tail are the same word, giving
           every 8-byte string one hash and quadratic probing
           in any map or set keyed by them (JSON objects with
           generated keys hit this). */
        hash = hash_mix(hash ^ hash_load64(data));
        hash ^= hash_load64(data + length - 8);
    } else if (length >= 4) {
        hash ^= (hash_load32(data) << 32) |
                hash_load32(data + length - 4);
    } else if (length > 0) {
        hash ^= ((uint64_t)(unsigned char)data[0] << 16) |
                ((uint64_t)(unsigned char)data[length / 2] << 8) |
                (uint64_t)(unsigned char)data[length - 1];
    }
    return hash;
}

/* Iterative hashing. Hashing a key nested 200,000 levels
   deep (a recursive enumeration wrapped in a loop, say)
   used to recurse once per level through tuple fields and
   enum payloads, overflowing the C stack and segfaulting
   on insert and on lookup. The walk now runs on an explicit
   worklist - a small inline buffer per hash, growing to the
   heap only past it and freed before returning - growing
   only through freya_vm_xrealloc, the fatal E1008
   out-of-memory path: hashing has no failure channel, so it
   either answers or the process exits out of memory, never
   a wrong bucket. The worklist is plain malloc scratch, not
   program heap, so it is not charged to an embedding memory
   cap, matching the equality and teardown worklists.

   The frame machine mirrors the recursive definition step
   for step, because the hash value is observable in bucket
   placement and cached hash bits: the same seed, kind and
   variant mixing, tuple fields hashed left to right and
   folded in that order, and the same finalizer, so every
   existing key hashes exactly as it did. A string frame
   takes the string object's cached hash, computing and
   caching it on first use. Frames borrow their value:
   the caller holds the key for the whole hash, no Freya
   code runs during it, and the only allocation is the
   worklist itself, so nothing can move, mutate, or collect
   a borrowed field or payload mid-walk. A reference wrapper
   hashes as the place it names, following the chain as a
   loop at each frame. Hashable values contain no container,
   so no cycle or shared identity reaches the walk: a shared
   string hashes by contents at each occurrence, exactly as
   two equal strings do. */

/* The map hash of string bytes, exactly as the frame machine
   below computes it for a string value. */
static uint64_t string_bytes_hash(const char *data, size_t length) {
    uint64_t hash = hash_mix(UINT64_C(0xCBF29CE484222325) ^
                             (uint64_t)FREYA_TYPE_STRING);
    hash = hash_bytes(hash, data, length);
    return hash_mix(hash);
}

/* The hash of a string object: the header cache when a
   previous computation landed one, else one byte hash that
   lands in the cache. An immortal literal is never written
   (its header is shared by every thread VM after the first
   thread_spawn), and a hash of exactly 0 never sticks, so
   both recompute and stay correct. */
static uint64_t string_object_hash(FreyaString *string) {
    uint64_t hash = string->hash;
    if (hash != 0) {
        return hash;
    }
    string_key_hashes++;
    hash = string_bytes_hash(string->data, string->length);
    if (string->refcount < FREYA_REFCOUNT_IMMORTAL) {
        string->hash = hash;
    }
    return hash;
}

typedef struct {
    FreyaValue value; /* borrowed */
    uint64_t hash;
    size_t next; /* tuple: next field; enum: payload pending */
    int started;
} HashFrame;

/* The flat keys - a string or a scalar, the map and set
   hot path - hash directly with the frame machine's exact
   arithmetic and never build its worklist; returns 0 for a
   tuple or enum key, which descends into the machine. A
   string with a cached header hash answers from the cache
   without a call. */
static inline int hash_flat(const FreyaValue *value,
                            uint64_t *hash_out) {
    FreyaValue current = *value;
    uint64_t hash;
    while (current.kind == FREYA_TYPE_REFERENCE) {
        current = current.array->items[0];
    }
    if (current.kind == FREYA_TYPE_STRING) {
        *hash_out = current.string->hash != 0
                        ? current.string->hash
                        : string_object_hash(current.string);
        return 1;
    }
    if (current.kind == FREYA_TYPE_TUPLE ||
        current.kind == FREYA_TYPE_ENUM) {
        return 0;
    }
    hash = hash_mix(UINT64_C(0xCBF29CE484222325) ^
                    (uint64_t)current.kind);
    switch (current.kind) {
    case FREYA_TYPE_U64:
        hash ^= current.uint_value;
        break;
    case FREYA_TYPE_RANGE:
        hash ^= (uint64_t)current.range_start;
        hash = hash_mix(hash ^ (uint64_t)current.range_end ^
                        (current.range_inclusive ? 1 : 0));
        break;
    default:
        hash ^= (uint64_t)current.integer_value;
        break;
    }
    *hash_out = hash_mix(hash);
    return 1;
}

/* The key hash for a probe: flat keys inline, a descending
   key through the frame machine. */
static inline uint64_t collection_key_hash(const FreyaValue *key) {
    uint64_t hash;
    if (hash_flat(key, &hash)) {
        return hash;
    }
    return freya_vm_hash_value(key);
}

uint64_t freya_vm_hash_value(const FreyaValue *value) {
    HashFrame inline_work[16];
    HashFrame *work = inline_work;
    size_t count = 0;
    size_t capacity = 16;
    uint64_t result = 0;
    if (hash_flat(value, &result)) {
        return result;
    }
    work[count].value = *value;
    work[count].hash = 0;
    work[count].next = 0;
    work[count].started = 0;
    count++;
    while (count > 0) {
        HashFrame *frame = &work[count - 1];
        FreyaValue child = freya_value_void();
        int descend = 0;
        if (!frame->started) {
            FreyaValue current = frame->value;
            while (current.kind == FREYA_TYPE_REFERENCE) {
                current = current.array->items[0];
            }
            frame->value = current;
            frame->hash = hash_mix(
                UINT64_C(0xCBF29CE484222325) ^
                (uint64_t)current.kind);
            frame->started = 1;
            switch (current.kind) {
            case FREYA_TYPE_STRING:
                /* The finished string hash, cache included;
                   the completion below takes it as the frame
                   result without the finalizer the other
                   kinds still owe. */
                frame->hash = string_object_hash(current.string);
                break;
            case FREYA_TYPE_U64:
                frame->hash ^= current.uint_value;
                break;
            case FREYA_TYPE_RANGE:
                frame->hash ^= (uint64_t)current.range_start;
                frame->hash = hash_mix(
                    frame->hash ^ (uint64_t)current.range_end ^
                    (current.range_inclusive ? 1 : 0));
                break;
            case FREYA_TYPE_TUPLE:
                break;
            case FREYA_TYPE_ENUM:
                frame->hash = hash_mix(
                    frame->hash ^ (uint64_t)current.enum_variant);
                break;
            default:
                frame->hash ^= (uint64_t)current.integer_value;
                break;
            }
        }
        if (frame->value.kind == FREYA_TYPE_TUPLE &&
            frame->next < frame->value.tuple_length) {
            child = frame->value.tuple_fields[frame->next];
            frame->next++;
            descend = 1;
        } else if (frame->value.kind == FREYA_TYPE_ENUM &&
                   frame->next == 0) {
            child = freya_value_enum_payload_borrowed(&frame->value);
            frame->next = 1;
            descend = 1;
        }
        if (descend) {
            if (count == capacity) {
                HashFrame *grown = (HashFrame *)freya_vm_xrealloc(
                    NULL, capacity * 2 * sizeof *grown);
                memcpy(grown, work, count * sizeof *grown);
                if (work != inline_work) {
                    free(work);
                }
                work = grown;
                capacity *= 2;
            }
            work[count].value = child;
            work[count].hash = 0;
            work[count].next = 0;
            work[count].started = 0;
            count++;
            continue;
        }
        result = frame->value.kind == FREYA_TYPE_STRING
                     ? frame->hash
                     : hash_mix(frame->hash);
        count--;
        if (count > 0) {
            work[count - 1].hash =
                hash_mix(work[count - 1].hash ^ result);
        }
    }
    if (work != inline_work) {
        free(work);
    }
    return result;
}

/* The map hash of a string key from its raw bytes, exactly as
   freya_vm_hash_value computes it for a string value. JSON conversion
   hashes each object key once for its intern cache and hands
   the same hash to the map insert, so a key is never hashed
   twice under two seeds. */
uint64_t freya_vm_map_string_hash(const char *data, size_t length) {
    string_key_hashes++;
    return string_bytes_hash(data, length);
}

static size_t collection_count(const FreyaValue *collection) {
    return (size_t)(uint32_t)collection->array
        ->items[COLLECTION_COUNT]
        .integer_value;
}

/* Used entries: live plus tombstones. Appends land at the
   used end, growth sizes for used, and the live length
   covers used slots; semantics read the live count. */
static size_t collection_used(const FreyaValue *collection) {
    return (size_t)((uint64_t)collection->array
                        ->items[COLLECTION_COUNT]
                        .integer_value >>
                    32);
}

static void collection_set_counts(FreyaValue *collection,
                                  size_t live, size_t used) {
    collection->array->items[COLLECTION_COUNT] = freya_value_integer(
        (int64_t)(((uint64_t)used << 32) | (uint32_t)live));
}

/* The entry tombstone a remove leaves in the key slot. The
   error kind is no hashable key's kind and the all-ones aux
   word is no constructor's, so a live entry never reads as
   a tombstone; reference counting and the collector treat
   the kind as the scalar no-op it is. The bucket tombstone
   is the packed slot no live entry packs to: position + 1
   is never zero for a live entry, and 0 alone is empty. */
#define COLLECTION_BUCKET_TOMBSTONE UINT64_C(0xFFFFFFFF00000000)

static int entry_is_tombstone(const FreyaValue *entry) {
    return entry->kind == FREYA_TYPE_ERROR &&
           entry->value_aux == UINT32_MAX;
}

static FreyaValue entry_tombstone(void) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_ERROR;
    value.value_aux = UINT32_MAX;
    return value;
}

/* Inline while slot 0 is void: the regions live in the shell
   allocation itself. Growth past that allocation stores a
   backing array there instead; the shell never moves, so
   aliases keep observing every mutation. */
static int collection_is_inline(const FreyaValue *collection) {
    return collection->array->items[COLLECTION_BACKING].kind ==
           FREYA_TYPE_VOID;
}

static FreyaValue *collection_entries(const FreyaValue *collection) {
    if (collection_is_inline(collection)) {
        return collection->array->items + COLLECTION_INLINE_ENTRIES;
    }
    return collection->array->items[COLLECTION_BACKING].array->items;
}

static void collection_compact(FreyaValue *collection);

FreyaValue *freya_vm_collection_entries(FreyaValue *collection,
                                        size_t *count_out) {
    collection_compact(collection);
    *count_out = collection_count(collection);
    return collection_entries(collection);
}

/* Value slots the packed bucket region occupies: four 64-bit
   buckets per 32-byte value slot, at least one slot. */
static size_t collection_bucket_slots(size_t bucket_count) {
    size_t slots = bucket_count / 4;
    return slots == 0 ? 1 : slots;
}

/* Records the used entry count in the length reference
   counting and the collector walk: the shell length inline
   (past the three header slots), the backing length backed
   (the shell length stays at the header). */
static void collection_set_live_length(FreyaValue *collection,
                                       size_t used, size_t stride) {
    if (collection_is_inline(collection)) {
        collection->array->length =
            COLLECTION_INLINE_ENTRIES + used * stride;
    } else {
        collection->array->items[COLLECTION_BACKING].array->length =
            used * stride;
    }
}

static size_t collection_entries_capacity(
    const FreyaValue *collection) {
    return (size_t)((uint64_t)collection->array
                        ->items[COLLECTION_SHAPE]
                        .integer_value >>
                    32);
}

static size_t collection_bucket_count(
    const FreyaValue *collection) {
    return (size_t)(uint32_t)collection->array
        ->items[COLLECTION_SHAPE]
        .integer_value;
}

static uint64_t *collection_buckets(const FreyaValue *collection) {
    return (uint64_t *)(collection_entries(collection) +
                        collection_entries_capacity(collection));
}

static void collection_set_shape(FreyaValue *collection,
                                 size_t entries_capacity,
                                 size_t bucket_count) {
    collection->array->items[COLLECTION_SHAPE] = freya_value_integer(
        (int64_t)(((uint64_t)entries_capacity << 32) |
                  (uint32_t)bucket_count));
}

static size_t entry_stride(const FreyaValue *collection) {
    return collection->kind == FREYA_TYPE_MAP ? 2 : 1;
}

/* Byte equality for the probe: overlapping word loads cover
   every byte up to 16 without reading outside
   data[0..length), exactly as the hash loads do; longer
   strings take memcmp. */
static inline int string_bytes_equal(const char *left, const char *right,
                              size_t length) {
    if (length >= 8) {
        if (length > 16) {
            return memcmp(left, right, length) == 0;
        }
        return hash_load64(left) == hash_load64(right) &&
               hash_load64(left + length - 8) ==
                   hash_load64(right + length - 8);
    }
    if (length >= 4) {
        return hash_load32(left) == hash_load32(right) &&
               hash_load32(left + length - 4) ==
                   hash_load32(right + length - 4);
    }
    return length == 0 ||
           (left[0] == right[0] &&
            left[length / 2] == right[length / 2] &&
            left[length - 1] == right[length - 1]);
}

/* Key equality inside the probe loop, with
   freya_vm_scalar_equal's exact semantics: flat keys - a
   string by identity, length, and bytes, a scalar by its
   payload - compare here instead of through the equality
   worklist call chain per probed slot; a reference,
   enumeration, or tuple key, which descends or dereferences,
   keeps the shared walk. */
static int collection_key_equal(const FreyaValue *entry,
                                const FreyaValue *key) {
    if (entry->kind != key->kind ||
        entry->kind == FREYA_TYPE_ENUM ||
        entry->kind == FREYA_TYPE_TUPLE ||
        entry->kind == FREYA_TYPE_REFERENCE) {
        return freya_vm_scalar_equal(entry, key);
    }
    switch (entry->kind) {
    case FREYA_TYPE_STRING:
        return entry->string == key->string ||
               (entry->string->length == key->string->length &&
                string_bytes_equal(entry->string->data,
                                   key->string->data,
                                   entry->string->length));
    case FREYA_TYPE_VOID:
        return 1;
    case FREYA_TYPE_U64:
        return entry->uint_value == key->uint_value;
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_F32:
        return entry->float_value == key->float_value;
    case FREYA_TYPE_BOOLEAN:
        return entry->boolean_value == key->boolean_value;
    case FREYA_TYPE_RANGE:
        return entry->range_start == key->range_start &&
               entry->range_end == key->range_end &&
               entry->range_inclusive == key->range_inclusive;
    case FREYA_TYPE_INTEGER:
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
    case FREYA_TYPE_CHARACTER:
        return entry->integer_value == key->integer_value;
    default:
        return 0;
    }
}

/* The probe layout in one pass over the shell header:
   entries base, bucket region, and the shape words, where
   the accessor chain re-read the backing kind, shape, and
   count slots per derived value. */
typedef struct {
    FreyaValue *entries;
    uint64_t *buckets;
    size_t entries_capacity;
    size_t bucket_count;
} CollectionLayout;

static inline CollectionLayout collection_layout(
    const FreyaValue *collection) {
    CollectionLayout layout;
    uint64_t shape = (uint64_t)collection->array
                         ->items[COLLECTION_SHAPE]
                         .integer_value;
    layout.entries_capacity = (size_t)(shape >> 32);
    layout.bucket_count = (size_t)(uint32_t)shape;
    layout.entries =
        collection->array->items[COLLECTION_BACKING].kind ==
                FREYA_TYPE_VOID
            ? collection->array->items + COLLECTION_INLINE_ENTRIES
            : collection->array->items[COLLECTION_BACKING]
                  .array->items;
    layout.buckets =
        (uint64_t *)(layout.entries + layout.entries_capacity);
    return layout;
}

/* Probe-loop key equality with the flat cases inline: a
   string key by identity, length, and bytes, an integer-
   payload key by its payload, everything else through
   collection_key_equal. The hash bits already matched, so
   this runs once per candidate slot, not per probe step. */
static inline int collection_key_equal_probe(
    const FreyaValue *entry, const FreyaValue *key) {
    if (entry->kind == key->kind) {
        if (entry->kind == FREYA_TYPE_STRING) {
            return entry->string == key->string ||
                   (entry->string->length ==
                        key->string->length &&
                    string_bytes_equal(entry->string->data,
                                       key->string->data,
                                       entry->string->length));
        }
        if (entry->kind == FREYA_TYPE_INTEGER ||
            entry->kind == FREYA_TYPE_I32 ||
            entry->kind == FREYA_TYPE_U32 ||
            entry->kind == FREYA_TYPE_CHARACTER) {
            return entry->integer_value == key->integer_value;
        }
    }
    return collection_key_equal(entry, key);
}

/* Position of key in entries, or (size_t)-1; bucket_out,
   when given, receives the bucket holding the entry, which
   remove tombstones. A bucket tombstone is stepped over:
   the chain beyond it may still hold the key. The
   hash-taking form lets insert and remove probe with one
   hash of the key instead of two. */
static size_t collection_find_hash(const FreyaValue *collection,
                                   const FreyaValue *key,
                                   uint64_t hash,
                                   size_t *bucket_out) {
    CollectionLayout layout = collection_layout(collection);
    const uint64_t *buckets = layout.buckets;
    const FreyaValue *entries = layout.entries;
    size_t mask = layout.bucket_count - 1;
    size_t at = (size_t)hash & mask;
    size_t step = 1;
    size_t stride = entry_stride(collection);
    for (;;) {
        uint64_t slot = buckets[at];
        size_t position;
        collection_probes++;
        if (slot == 0) return (size_t)-1;
        if ((uint32_t)slot != 0) {
            position = (size_t)(uint32_t)slot - 1;
            if ((uint32_t)(slot >> 32) == (uint32_t)hash &&
                collection_key_equal_probe(
                    &entries[position * stride], key)) {
                if (bucket_out != NULL) *bucket_out = at;
                return position;
            }
        }
        at = (at + step) & mask;
        step++;
    }
}

static size_t collection_find(const FreyaValue *collection,
                              const FreyaValue *key) {
    return collection_find_hash(collection, key,
                                collection_key_hash(key), NULL);
}

static void buckets_insert_hash(uint64_t *buckets,
                                size_t bucket_count,
                                size_t position, uint64_t hash) {
    size_t mask = bucket_count - 1;
    size_t at = (size_t)hash & mask;
    size_t step = 1;
    for (;;) {
        collection_probes++;
        if (buckets[at] == 0) {
            break;
        }
        at = (at + step) & mask;
        step++;
    }
    buckets[at] = ((uint64_t)(uint32_t)hash << 32) |
                  (uint32_t)(position + 1);
}

/* Grows to the new shape. When the shell allocation already
   has room (pool size classes round it up), the regions grow
   in place: entries stay put, the bucket region moves past
   the wider entries capacity, and nothing allocates.
   Otherwise one backing allocation takes both regions: live
   entries copy across and the shell keeps its identity so
   aliases observe the growth. A growth that only widens the
   entries region keeps the bucket count, so the bucket
   region copies verbatim to its new offset - placement is
   unchanged and no slot re-probes; a growth that doubles
   the bucket count rebuilds from the old packed slots, so
   no key is rehashed either way (the in-place doubling
   rehashes, reading the header cache for string keys,
   because its new bucket region can overlap the old).
   Ownership of the entries moves to the backing; the old
   entry slots are voided before the old storage can be
   walked or released, so transferred keys and values are
   not released a second time. The allocation happens while
   the old shape is still fully consistent, so a collection
   it triggers walks used entries only. Tombstones copy
   across with the live entries and positions never change
   in a growth, so a verbatim bucket copy stays exact and a
   bucket rebuild skips the tombstone slots. */
static void collection_grow(FreyaValue *collection,
                            size_t entries_capacity,
                            size_t bucket_count) {
    size_t used = collection_used(collection);
    size_t stride = entry_stride(collection);
    size_t old_bucket_count = collection_bucket_count(collection);
    uint64_t *old_buckets = collection_buckets(collection);
    FreyaValue grown;
    size_t i;
    if (collection_is_inline(collection) &&
        COLLECTION_INLINE_ENTRIES + entries_capacity +
                collection_bucket_slots(bucket_count) <=
            collection->array->capacity) {
        collection_set_shape(collection, entries_capacity,
                             bucket_count);
        if (bucket_count == old_bucket_count) {
            memmove(collection_buckets(collection), old_buckets,
                    bucket_count * sizeof(uint64_t));
            return;
        }
        memset(collection_buckets(collection), 0,
               bucket_count * sizeof(uint64_t));
        for (i = 0; i < used; i++) {
            if (entry_is_tombstone(
                    &collection_entries(collection)[i * stride])) {
                continue;
            }
            buckets_insert_hash(
                collection_buckets(collection), bucket_count, i,
                freya_vm_hash_value(
                    &collection_entries(collection)[i * stride]));
        }
        return;
    }
    grown = freya_value_array_with_capacity(
        used * stride,
        entries_capacity + collection_bucket_slots(bucket_count));
    memcpy(grown.array->items, collection_entries(collection),
           used * stride * sizeof *grown.array->items);
    if (bucket_count == old_bucket_count) {
        memcpy(grown.array->items + entries_capacity, old_buckets,
               bucket_count * sizeof(uint64_t));
    } else {
        memset(grown.array->items + entries_capacity, 0,
               bucket_count * sizeof(uint64_t));
        for (i = 0; i < old_bucket_count; i++) {
            uint64_t slot = old_buckets[i];
            if ((uint32_t)slot == 0) continue;
            buckets_insert_hash(
                (uint64_t *)(grown.array->items + entries_capacity),
                bucket_count, (size_t)(uint32_t)slot - 1,
                (uint32_t)(slot >> 32));
        }
    }
    memset(collection_entries(collection), 0,
           used * stride * sizeof *grown.array->items);
    {
        FreyaValue old =
            collection->array->items[COLLECTION_BACKING];
        collection->array->items[COLLECTION_BACKING] = grown;
        collection_set_shape(collection, entries_capacity,
                             bucket_count);
        collection->array->length = COLLECTION_INLINE_ENTRIES;
        freya_value_release(old);
    }
}

/* Compacts in place: live entries move down over the
   tombstones in insertion order, the tail voids, used
   becomes the live count, and the bucket region rebuilds
   from the dense entries. Nothing allocates and nothing
   releases, so no collection can observe a half-moved
   entry; the rehash reads the string header cache. A
   collection with no tombstones is already dense and
   returns at once, which is what makes the dense-entries
   boundary idempotent between removes. */
static void collection_compact(FreyaValue *collection) {
    size_t live = collection_count(collection);
    size_t used = collection_used(collection);
    size_t stride = entry_stride(collection);
    FreyaValue *entries;
    uint64_t *buckets;
    size_t bucket_count;
    size_t from;
    size_t to = 0;
    if (used == live) return;
    entries = collection_entries(collection);
    for (from = 0; from < used; from++) {
        if (entry_is_tombstone(&entries[from * stride])) {
            continue;
        }
        if (to != from) {
            memcpy(&entries[to * stride],
                   &entries[from * stride],
                   stride * sizeof *entries);
        }
        to++;
    }
    memset(&entries[live * stride], 0,
           (used - live) * stride * sizeof *entries);
    collection_set_counts(collection, live, live);
    collection_set_live_length(collection, live, stride);
    bucket_count = collection_bucket_count(collection);
    buckets = collection_buckets(collection);
    memset(buckets, 0, bucket_count * sizeof *buckets);
    for (to = 0; to < live; to++) {
        buckets_insert_hash(
            buckets, bucket_count, to,
            freya_vm_hash_value(&entries[to * stride]));
    }
}

/* The remove-side compaction trigger: past a small floor,
   tombstones outnumbering live entries compact, so the
   O(used) compaction is charged to more tombstones than
   the live entries it keeps and used stays within twice
   live plus the floor after any remove. */
static void collection_maybe_compact(FreyaValue *collection) {
    size_t live = collection_count(collection);
    size_t used = collection_used(collection);
    if (used >= 64 && used - live > live) {
        collection_compact(collection);
    }
}

static FreyaValue collection_new_sized(FreyaTypeKind kind,
                                       size_t expected, int exact) {
    FreyaValue collection;
    size_t stride = kind == FREYA_TYPE_MAP ? 2 : 1;
    size_t entries_capacity = kind == FREYA_TYPE_MAP ? 16 : 8;
    size_t bucket_count = 16;
    if (exact) {
        /* The caller knows the final count (a JSON object, a
           literal), so size to it exactly: an entries region
           of exactly the expected slots and the smallest
           power-of-two bucket count that holds it at the 0.7
           load point, instead of the floor a collection built
           by insertion starts from. An empty object zeroes 2
           buckets, not 16, and inserting into either later
           grows through the ordinary growth path. Duplicate
           keys only shrink the live count below the expected
           size, never past it. */
        entries_capacity = expected * stride;
        bucket_count = 2;
    }
    /* Keep the load factor at or below the 0.7 growth point. */
    while (expected * 10 > bucket_count * 7) {
        bucket_count *= 2;
    }
    /* One allocation: header, entries, and packed buckets in
       the shell itself. Slot 0 stays void until growth
       outruns this allocation and a backing replaces the
       inline regions. The shell length is the header alone;
       inserts extend it over the live entries. */
    collection = freya_value_array_with_capacity(
        COLLECTION_INLINE_ENTRIES,
        COLLECTION_INLINE_ENTRIES + entries_capacity +
            collection_bucket_slots(bucket_count));
    collection.kind = kind;
    collection_set_shape(&collection, entries_capacity,
                         bucket_count);
    memset(collection_buckets(&collection), 0,
           bucket_count * sizeof(uint64_t));
    collection.array->items[COLLECTION_COUNT] = freya_value_integer(0);
    return collection;
}

static FreyaValue collection_new(FreyaTypeKind kind) {
    return collection_new_sized(kind, 0, 0);
}

/* Retains slots already copied in bulk from a source the
   caller still owns, in the same left-to-right order the
   per-slot retain-and-store loops ran: scalars ride along
   in the copy untouched, a string or array-like slot
   increments its count in place, and only a structure,
   tuple, or enumeration slot replaces itself with its
   retained copy. The destination is a fresh clone or
   snapshot no other value names yet, so a collection an
   allocating retain triggers cannot reach the copied
   slots, and the source owner keeps every slot live
   until its own retain lands - the same exposure the
   structure copy in freya_value_retain_slow already
   makes with its memcpy'd fields. */
static void retain_slots_in_place(FreyaValue *slots,
                                  size_t count) {
    size_t i;
    for (i = 0; i < count; i++) {
        FreyaValue slot = slots[i];
        if (slot.kind < FREYA_TYPE_STRING) {
            continue;
        }
        if (slot.kind == FREYA_TYPE_STRING) {
            if (slot.string->refcount <
                FREYA_REFCOUNT_IMMORTAL) {
                slot.string->refcount++;
            }
            continue;
        }
        if (freya_value_is_array_like(slot.kind)) {
            if (slot.array->refcount <
                FREYA_REFCOUNT_IMMORTAL) {
                slot.array->refcount++;
            }
            continue;
        }
        if (slot.kind == FREYA_TYPE_STRUCT ||
            slot.kind == FREYA_TYPE_TUPLE ||
            slot.kind == FREYA_TYPE_ENUM) {
            slots[i] = freya_value_retain(slot);
        }
    }
}

/* Retains slots copied across into a fresh allocation,
   as above, fusing every range or nested-enumeration
   slot into the allocation tail instead of retaining
   it behind a private payload slot: the payload
   copies into the next tail slot, in slot order, the
   slot becomes the fused enumeration naming that
   slot, and the payload retains in the tail at the
   slot's own turn, runs of other slots retaining
   exactly as above between fused slots, so the
   retain order is the per-slot order either way. The
   tail count is the caller's pre-scan of the same
   slots and fused the tail slots an earlier segment
   of the same copy already took; a candidate past
   the count retains behind a private slot, so a
   miscount can cost an allocation and never write
   past the tail. Ownership is the tail ownership:
   the containing allocation pools the tail with
   itself, the fused slot release never pools its
   tail slot, and a value moved out materializes a
   private slot before it escapes, exactly as a
   retained tuple copy's tail field does. Returns
   the tail slots taken so far. */
static size_t retain_slots_with_tail(FreyaValue *slots,
                                     size_t count,
                                     FreyaValue *tail,
                                     size_t tail_count,
                                     size_t fused) {
    size_t i = 0;
    while (i < count) {
        if (fused < tail_count &&
            freya_value_enum_tail_candidate(&slots[i])) {
            FreyaValue field = slots[i];
            FreyaValue fused_enum = freya_value_void();
            tail[fused] = *field.enum_payload;
            fused_enum.kind = FREYA_TYPE_ENUM;
            fused_enum.value_aux = FREYA_ENUM_FUSED_PAYLOAD;
            fused_enum.enum_decl = field.enum_decl;
            fused_enum.enum_variant = field.enum_variant;
            fused_enum.enum_payload = &tail[fused];
            slots[i] = fused_enum;
            retain_slots_in_place(&tail[fused], 1);
            fused++;
            i++;
        } else {
            size_t start = i;
            i++;
            while (i < count &&
                   !(fused < tail_count &&
                     freya_value_enum_tail_candidate(
                         &slots[i]))) {
                i++;
            }
            retain_slots_in_place(slots + start, i - start);
        }
    }
    return fused;
}

/* One nested slab plan: every copied element carries
   at field at a tuple of one length or a structure of
   one declaration, so the copy lands those fields on
   one fresh slab of their own instead of a private
   field allocation per element, exactly as the outer
   slab lands the elements themselves. A plan carries
   its own tail of fused range and nested-enumeration
   field payload slots and, one level down, the plans
   for its own uniform tuple and structure fields, so
   a tuple of two structures, a structure of tuple and
   structure fields, and an entries tuple whose value
   structure holds tuple fields each slab every uniform
   field position instead of the first alone. The
   plans of one level sit in field order and fill in
   that order, each plan's fields copying and
   retaining at the field's own turn between the
   fields before and after it, so the retain order is
   the bulk depth-first order however many plans a
   level carries. Each slab is new storage, never the
   source storage, so a place write through the copy
   lands in the copy alone, and a value moved out
   keeps every slab it names alive through its own
   release, the last sibling pooling each. The
   descriptors sit strided in the containing fields
   and the slabs follow them, so growth, compaction,
   clear, and the shared conversion move or release
   descriptors alone and never repoint a field. A
   mixed field, a single element, and a count past a
   slab distance bound keep the private retain for
   that field, the other fields slabbing on their
   own shapes; the plan pool and the depth bound keep
   the prescan and the fill bounded however wide or
   deep the copied shape is, and a field past either
   bound keeps its private retain. */
#define NESTED_SLAB_PLAN_MAX 64
#define NESTED_SLAB_DEPTH_MAX 2

typedef struct NestedSlabPlan {
    size_t at;
    FreyaTypeKind kind;
    const FreyaIrStructDecl *decl;
    size_t fields;
    size_t tail;
    FreyaValue *slab_fields;
    FreyaValue *tail_slots;
    size_t fused;
    struct NestedSlabPlan *children;
    size_t child_count;
} NestedSlabPlan;

/* The plans of one copy, in one plain malloc block:
   scratch, not program heap, so it is not charged to
   an embedding memory cap, as the hash worklist is
   not. The block never moves, so a plan pointer
   stays valid while later plans append past it. */
typedef struct {
    NestedSlabPlan *plans;
    size_t count;
} SlabPlanPool;

static void slab_plan_pool_init(SlabPlanPool *pool) {
    /* The block allocates on the first plan, so a
       copy with no uniform nested field pays no
       scratch allocation for the prescan. */
    pool->plans = NULL;
    pool->count = 0;
}

static void slab_plan_pool_free(SlabPlanPool *pool) {
    free(pool->plans);
    pool->plans = NULL;
    pool->count = 0;
}

/* The fields of a tuple or structure value, borrowed. */
static const FreyaValue *slab_value_fields(
    const FreyaValue *value) {
    return value->kind == FREYA_TYPE_TUPLE
               ? value->tuple_fields
               : value->struct_fields;
}

/* Where a copy reads the source fields of the element
   at a destination index: the spine copy maps through
   its insert, remove, and reverse positions, and a
   collection copy maps through the live entry
   indexes past tombstones, so each site names its
   mapping once and the prescan and the fill share
   it. */
typedef const FreyaValue *(*SlabSourceFn)(void *ctx,
                                          size_t index);

/* The source fields one level down: the fields of
   the tuple or structure at field at of the element
   the parent source names. */
typedef struct {
    SlabSourceFn fn;
    void *ctx;
    size_t at;
} SlabNestedSource;

static const FreyaValue *slab_nested_source(void *ctx,
                                            size_t index) {
    SlabNestedSource *nested = (SlabNestedSource *)ctx;
    return slab_value_fields(
        &nested->fn(nested->ctx, index)[nested->at]);
}

/* The source fields of a collection entry slot: the
   fields of the tuple or structure at offset in the
   live entry a destination index names, indices
   mapping destination to source entry past
   tombstones, or NULL when the entries are dense. */
typedef struct {
    const FreyaValue *entries;
    size_t stride;
    size_t offset;
    const size_t *indices;
} SlabEntrySource;

static size_t slab_entry_index(const SlabEntrySource *source,
                               size_t index) {
    return source->indices != NULL ? source->indices[index]
                                   : index;
}

static const FreyaValue *slab_entry_slot_source(
    void *ctx, size_t index) {
    SlabEntrySource *source = (SlabEntrySource *)ctx;
    return slab_value_fields(
        &source->entries[slab_entry_index(source, index) *
                              source->stride +
                          source->offset]);
}

/* The entry pair itself as two source fields, the
   root an entries snapshot plans over: the key and
   the value are the tuple fields the snapshot
   builds. */
static const FreyaValue *slab_entry_pair_source(
    void *ctx, size_t index) {
    SlabEntrySource *source = (SlabEntrySource *)ctx;
    return &source->entries[slab_entry_index(source, index) *
                            source->stride];
}

/* The live entry indexes of a collection copy, in
   destination order, or NULL when the entries are
   dense and the destination index is the source
   index. Plain malloc scratch, freed by the caller. */
static size_t *slab_live_indices(const FreyaValue *entries,
                                 size_t used, size_t stride,
                                 size_t count) {
    size_t *indices;
    size_t at = 0;
    size_t i;
    if (used == count) {
        return NULL;
    }
    indices = (size_t *)freya_vm_xrealloc(
        NULL, (count > 0 ? count : 1) * sizeof *indices);
    for (i = 0; i < used; i++) {
        if (!entry_is_tombstone(&entries[i * stride])) {
            indices[at++] = i;
        }
    }
    return indices;
}

/* Prescans the fields of count copied elements for
   nested slab plans: a field position whose value in
   every element is a tuple of one length or a
   structure of one declaration names a plan, and
   its tail counts the range and nested-enumeration
   fields across every such value while the shape
   stays uniform. The plans of the level append
   first, in field order, so they sit contiguous in
   the pool; the child plans of each then append
   past them, one level down, until the depth bound.
   A single element keeps the private retain: one
   slab allocation saves nothing over the one private
   allocation it replaces. */
static void nested_slab_prescan(SlabPlanPool *pool,
                                SlabSourceFn fn, void *ctx,
                                size_t count, size_t fields,
                                size_t depth,
                                NestedSlabPlan **plans_out,
                                size_t *plan_count_out) {
    size_t start = pool->count;
    size_t j;
    *plans_out = NULL;
    *plan_count_out = 0;
    if (count < 2 || fields == 0 ||
        depth > NESTED_SLAB_DEPTH_MAX) {
        return;
    }
    for (j = 0; j < fields; j++) {
        const FreyaValue *first = &fn(ctx, 0)[j];
        FreyaTypeKind kind;
        const FreyaIrStructDecl *decl = NULL;
        size_t child_fields;
        size_t bound;
        size_t tail = 0;
        size_t i;
        int uniform = 1;
        if (pool->count >= NESTED_SLAB_PLAN_MAX) {
            break;
        }
        if (first->kind == FREYA_TYPE_TUPLE) {
            kind = FREYA_TYPE_TUPLE;
            child_fields = first->tuple_length;
            bound = (size_t)UINT32_MAX;
        } else if (first->kind == FREYA_TYPE_STRUCT) {
            kind = FREYA_TYPE_STRUCT;
            decl = first->struct_decl;
            child_fields = decl->fields.count;
            bound = (size_t)INT32_MAX;
        } else {
            continue;
        }
        if (child_fields > 0 && count > bound / child_fields) {
            continue;
        }
        for (i = 0; i < count && uniform; i++) {
            const FreyaValue *field = &fn(ctx, i)[j];
            const FreyaValue *child;
            size_t k;
            if (field->kind != kind ||
                (kind == FREYA_TYPE_TUPLE
                     ? field->tuple_length != child_fields
                     : field->struct_decl != decl)) {
                uniform = 0;
                break;
            }
            child = slab_value_fields(field);
            for (k = 0; k < child_fields; k++) {
                if (freya_value_enum_tail_candidate(
                        &child[k])) {
                    tail++;
                }
            }
        }
        if (uniform) {
            NestedSlabPlan *plan;
            if (pool->plans == NULL) {
                pool->plans = (NestedSlabPlan *)
                    freya_vm_xrealloc(
                        NULL, NESTED_SLAB_PLAN_MAX *
                                  sizeof *pool->plans);
            }
            plan = &pool->plans[pool->count++];
            memset(plan, 0, sizeof *plan);
            plan->at = j;
            plan->kind = kind;
            plan->decl = decl;
            plan->fields = child_fields;
            plan->tail = tail;
        }
    }
    if (pool->count == start) {
        return;
    }
    *plans_out = &pool->plans[start];
    *plan_count_out = pool->count - start;
    if (depth < NESTED_SLAB_DEPTH_MAX) {
        size_t p;
        for (p = 0; p < *plan_count_out; p++) {
            NestedSlabPlan *plan = &(*plans_out)[p];
            SlabNestedSource nested;
            nested.fn = fn;
            nested.ctx = ctx;
            nested.at = plan->at;
            nested_slab_prescan(pool, slab_nested_source,
                                &nested, count,
                                plan->fields, depth + 1,
                                &plan->children,
                                &plan->child_count);
        }
    }
}

/* Allocates every plan slab of a level: the
   descriptors overwrite
   the copied field slots at the plan position,
   strided by the containing field count, and the
   source fields copy across in the fill below, read
   from the source each time so no source field
   pointer is read after its descriptor lands. The
   copy is named by nothing else until it returns,
   so a collection a slab allocation triggers cannot
   walk the copied slots, and the source keeps every
   field live until its retain lands. */
static void nested_slab_allocate(NestedSlabPlan *plans,
                                 size_t plan_count,
                                 size_t count,
                                 FreyaValue *dest_fields,
                                 size_t fields) {
    size_t p;
    for (p = 0; p < plan_count; p++) {
        NestedSlabPlan *plan = &plans[p];
        if (plan->kind == FREYA_TYPE_TUPLE) {
            freya_value_tuple_slab(plan->fields, count,
                                   plan->tail,
                                   dest_fields + plan->at,
                                   fields,
                                   &plan->slab_fields,
                                   &plan->tail_slots);
        } else {
            freya_value_struct_slab(plan->decl, count,
                                    plan->tail,
                                    dest_fields + plan->at,
                                    fields,
                                    &plan->slab_fields,
                                    &plan->tail_slots);
        }
    }
}

/* Copies every plan's source fields into its slab
   and allocates the child slabs past them, level by
   level: a child descriptor overwrites a copied
   field slot of its parent slab, so every parent
   segment copies across before any child descriptor
   lands in it, exactly as the root descriptors land
   after the caller's bulk copy. The copy is named
   by nothing else until it returns, so a collection
   a child slab allocation triggers cannot walk the
   copied slots, and the source keeps every field
   live until its retain lands in the retain below.
   No retain runs here, so the phase order is
   unobservable. */
static void nested_slab_prepare(NestedSlabPlan *plans,
                                size_t plan_count,
                                SlabSourceFn fn, void *ctx,
                                size_t count) {
    size_t p;
    for (p = 0; p < plan_count; p++) {
        NestedSlabPlan *plan = &plans[p];
        SlabNestedSource nested;
        size_t i;
        if (plan->fields > 0) {
            for (i = 0; i < count; i++) {
                memcpy(plan->slab_fields +
                           i * plan->fields,
                       slab_value_fields(
                           &fn(ctx, i)[plan->at]),
                       plan->fields *
                           sizeof *plan->slab_fields);
            }
        }
        nested_slab_allocate(plan->children,
                             plan->child_count, count,
                             plan->slab_fields,
                             plan->fields);
        nested.fn = fn;
        nested.ctx = ctx;
        nested.at = plan->at;
        nested_slab_prepare(plan->children,
                            plan->child_count,
                            slab_nested_source, &nested,
                            count);
    }
}

/* Retains one copied element: the destination fields
   already hold the bulk copy of the source fields,
   the plan descriptors among them, and the segments
   between plans retain in place with the containing
   tail while each plan retains its slab segment at
   the field's own turn, children included, so the
   retain order is the bulk depth-first order. Index
   is the element's destination position, naming its
   segment of every plan slab. */
static void nested_slab_retain(NestedSlabPlan *plans,
                               size_t plan_count,
                               FreyaValue *dest,
                               size_t fields, size_t index,
                               FreyaValue *tail_slots,
                               size_t tail, size_t *fused) {
    size_t pos = 0;
    size_t p;
    for (p = 0; p < plan_count; p++) {
        NestedSlabPlan *plan = &plans[p];
        *fused = retain_slots_with_tail(
            dest + pos, plan->at - pos, tail_slots, tail,
            *fused);
        nested_slab_retain(plan->children,
                           plan->child_count,
                           plan->slab_fields +
                               index * plan->fields,
                           plan->fields, index,
                           plan->tail_slots, plan->tail,
                           &plan->fused);
        pos = plan->at + 1;
    }
    *fused = retain_slots_with_tail(dest + pos,
                                    fields - pos,
                                    tail_slots, tail,
                                    *fused);
}

/* One entry slot's slab plan for a collection clone:
   every live slot at one offset is a tuple of one
   length, or - at the value offset alone - a structure
   of one declaration, so the clone lands those slots
   on one fresh slab instead of a private field
   allocation per entry. Kind is FREYA_TYPE_VOID when
   the slot keeps the bulk retain. The slab fields and
   tail are the allocation the clone fills, and fused
   counts the tail slots taken so far. */
typedef struct {
    FreyaTypeKind kind;
    const FreyaIrStructDecl *decl;
    size_t fields;
    size_t tail;
    FreyaValue *slab_fields;
    FreyaValue *tail_slots;
    size_t fused;
    NestedSlabPlan *nested;
    size_t nested_count;
} CloneSlabPlan;

/* Prescans the live slots at offset for a slab plan:
   the first live slot names the shape, every live
   slot must carry it, and the tail counts the range
   and nested-enumeration fields across every slot
   while the shape stays uniform. A single entry, a
   zero-length tuple, a mixed shape, and a count past
   the slab distance bound - the whole value_aux word
   for a tuple, the low thirty-one bits under the
   slab tag for a structure - keep the bulk retain. */
static void clone_slab_prescan(const FreyaValue *entries,
                               size_t used, size_t stride,
                               size_t offset, size_t count,
                               int allow_struct,
                               CloneSlabPlan *plan) {
    size_t i;
    if (count < 2) {
        return;
    }
    for (i = 0; i < used; i++) {
        const FreyaValue *slot;
        const FreyaValue *fields;
        size_t j;
        if (entry_is_tombstone(&entries[i * stride])) {
            continue;
        }
        slot = &entries[i * stride + offset];
        if (plan->kind == FREYA_TYPE_VOID) {
            if (slot->kind == FREYA_TYPE_TUPLE &&
                slot->tuple_length > 0) {
                plan->kind = FREYA_TYPE_TUPLE;
                plan->fields = slot->tuple_length;
            } else if (allow_struct &&
                       slot->kind == FREYA_TYPE_STRUCT) {
                plan->kind = FREYA_TYPE_STRUCT;
                plan->decl = slot->struct_decl;
                plan->fields = plan->decl->fields.count;
            } else {
                return;
            }
        } else if (slot->kind != plan->kind ||
                   (plan->kind == FREYA_TYPE_TUPLE
                        ? slot->tuple_length != plan->fields
                        : slot->struct_decl != plan->decl)) {
            plan->kind = FREYA_TYPE_VOID;
            plan->decl = NULL;
            plan->fields = 0;
            plan->tail = 0;
            return;
        }
        fields = plan->kind == FREYA_TYPE_TUPLE
                     ? slot->tuple_fields
                     : slot->struct_fields;
        for (j = 0; j < plan->fields; j++) {
            if (freya_value_enum_tail_candidate(
                    &fields[j])) {
                plan->tail++;
            }
        }
    }
    if (plan->kind != FREYA_TYPE_VOID && plan->fields > 0 &&
        count > (plan->kind == FREYA_TYPE_TUPLE
                     ? (size_t)UINT32_MAX
                     : (size_t)INT32_MAX) /
                    plan->fields) {
        plan->kind = FREYA_TYPE_VOID;
        plan->decl = NULL;
        plan->fields = 0;
        plan->tail = 0;
    }
}

/* A bare shallow clone of a collection spine: a fresh shell
   holding the same entries in insertion order, each retained.
   Elements follow their own form, so a SHARED element still
   aliases and a bare element copy-on-writes on its own
   mutation.

   The entries copy across in bulk instead of re-inserting
   one by one: the source keys are already unique, so the
   per-entry hash, probe walk, and equality check an insert
   pays to rediscover that prove nothing. A tombstoned
   source compacts first, as at the dense-entries boundary:
   contents and insertion order are unchanged, entries
   move only within their own region, and no alias observes
   a difference, so the copy is a dense prefix and the
   bucket region follows from what the source already
   knows - copied verbatim when the bucket count is
   unchanged (positions and packed hash bits are already
   exact), or rebuilt from the source packed slots when it
   changed (the cached hash bits place every entry, as in
   a growth). When the source bucket region dwarfs the
   live count, as after a clear or a drain, neither
   compacting nor scanning it is worth its cost: the copy
   skips tombstones as it goes and the clone buckets
   rebuild from the dense keys. The entry slots copy
   across in bulk first - one memcpy for a dense source,
   a gather over tombstones for a sparse one - the counts
   and live length settle over the whole copy, and the
   retains then run in place in the same key-then-value
   order the inserts ran them, scalars untouched in the
   copy. The clone is named by nothing else until it
   returns, so a collection an allocating retain triggers
   cannot walk the copied slots, and the source keeps
   every entry live until its retain lands. An entry
   slot whose live values are tuples of one length -
   a tuple key, a set element, a tuple value - or,
   at the value slot, structures of one declaration
   lands those values on one fresh slab of its own
   instead of a private field allocation per entry,
   as a tuple or structure array copy does: at most
   three heap objects - the shell and one slab per
   entry slot - however many entries the clone holds,
   every range or nested-enumeration field fusing
   its payload slot into its slab tail, the fields
   copied and retained entry by entry at each slot's
   own turn so the key-then-value retain order is
   the order above. Each slab is new storage, never
   the source storage, so a write through a value of
   the clone lands in the clone alone and a key
   hashes and compares by the same fields it carried
   in the source; the descriptors sit in the entry
   slots and the slabs follow them, so growth,
   compaction, clear, and the shared conversion move
   or release descriptors alone and never repoint a
   field, and a value moved out by remove or a
   replacing insert, or a key released by remove,
   keeps its slab alive through its own release. A
   mixed slot, a single entry, and a count past a
   slab distance bound keep the bulk retain for
   that slot, the other slot slabbing on its own
   shape. Every uniform tuple or structure field of
   a slabbed slot lands on a nested slab of its own
   beside the slot slab, and every uniform field of
   those one level down, as the nested slab plans
   above land them, so a map of structures holding
   tuple fields clones into the shell, the value
   slab, and one slab per uniform field position
   however many entries it holds.

   The clone is sized for one entry past the source count.
   A clone exists to absorb a mutation - the copy-on-write
   write that forced it, the first insert through a SHARED
   alias, a place write on the cloned spine - and an
   exactly sized clone forced that first insert into a
   growth allocation and a copy of both regions. One entry
   of headroom is the bounded price; the bucket count
   follows the same count, so the insert the clone was made
   for lands in place. */
static FreyaValue collection_clone_spine(const FreyaValue *collection) {
    size_t count = collection_count(collection);
    size_t used = collection_used(collection);
    size_t stride = entry_stride(collection);
    int dense = used == count;
    FreyaValue clone;
    const FreyaValue *source;
    FreyaValue *entries;
    size_t at = 0;
    size_t i;
    CloneSlabPlan plans[2];
    SlabPlanPool pool;
    size_t *indices = NULL;
    memset(plans, 0, sizeof plans);
    slab_plan_pool_init(&pool);
    if (!dense &&
        collection_bucket_count(collection) <= count * 8) {
        /* The shell is a mutable heap object behind the
           borrowed value, as at the dense-entries boundary
           in freya_vm_map_entries. */
        collection_compact((FreyaValue *)collection);
        used = count;
        dense = 1;
    }
    {
        const FreyaValue *prescan =
            collection_entries(collection);
        size_t offset;
        clone_slab_prescan(prescan, used, stride, 0, count,
                           0, &plans[0]);
        if (stride == 2) {
            clone_slab_prescan(prescan, used, stride, 1,
                               count, 1, &plans[1]);
        }
        indices = slab_live_indices(prescan, used, stride,
                                    count);
        for (offset = 0; offset < stride; offset++) {
            CloneSlabPlan *plan = &plans[offset];
            SlabEntrySource entry_source;
            if (plan->kind == FREYA_TYPE_VOID) {
                continue;
            }
            entry_source.entries = prescan;
            entry_source.stride = stride;
            entry_source.offset = offset;
            entry_source.indices = indices;
            nested_slab_prescan(&pool,
                                slab_entry_slot_source,
                                &entry_source, count,
                                plan->fields, 1,
                                &plan->nested,
                                &plan->nested_count);
        }
    }
    clone = collection_new_sized(collection->kind, count + 1, 1);
    source = collection_entries(collection);
    entries = collection_entries(&clone);
    if (dense) {
        memcpy(entries, source,
               count * stride * sizeof *entries);
        at = count;
    } else {
        for (i = 0; i < used; i++) {
            if (entry_is_tombstone(&source[i * stride])) {
                continue;
            }
            memcpy(&entries[at * stride], &source[i * stride],
                   stride * sizeof *entries);
            at++;
        }
    }
    /* The clone is inline until a later growth, so its
       length is the header plus the copied entries and
       the count slot already holds an integer whose
       payload updates in place, as in an insert. */
    clone.array->length =
        COLLECTION_INLINE_ENTRIES + at * stride;
    clone.array->items[COLLECTION_COUNT].integer_value =
        (int64_t)(((uint64_t)at << 32) | (uint32_t)at);
    if (plans[0].kind != FREYA_TYPE_VOID ||
        plans[1].kind != FREYA_TYPE_VOID) {
        size_t dest = 0;
        size_t offset;
        /* The descriptors overwrite the copied entry
           slots; the source fields copy across entry
           by entry below, each slot retaining at its
           own turn, so the retain order is the bulk
           order and no source field pointer is read
           after its descriptor lands. The clone is
           named by nothing else until it returns, so
           a collection a slab allocation triggers
           cannot walk the copied slots, and the
           source keeps every entry live until its
           retain lands. */
        for (offset = 0; offset < stride; offset++) {
            CloneSlabPlan *plan = &plans[offset];
            if (plan->kind == FREYA_TYPE_TUPLE) {
                freya_value_tuple_slab(
                    plan->fields, at, plan->tail,
                    entries + offset, stride,
                    &plan->slab_fields, &plan->tail_slots);
            } else if (plan->kind == FREYA_TYPE_STRUCT) {
                freya_value_struct_slab(
                    plan->decl, at, plan->tail,
                    entries + offset, stride,
                    &plan->slab_fields, &plan->tail_slots);
            }
        }
        /* The outer fields copy across in bulk first,
           so the nested descriptors below overwrite
           copied field slots and the fill reads every
           source field from the source entry; the
           retains then run entry by entry in the bulk
           order. */
        for (i = 0; i < used; i++) {
            if (entry_is_tombstone(&source[i * stride])) {
                continue;
            }
            for (offset = 0; offset < stride; offset++) {
                CloneSlabPlan *plan = &plans[offset];
                if (plan->kind != FREYA_TYPE_VOID &&
                    plan->fields > 0) {
                    memcpy(plan->slab_fields +
                               dest * plan->fields,
                           slab_value_fields(
                               &source[i * stride +
                                       offset]),
                           plan->fields *
                               sizeof *plan->slab_fields);
                }
            }
            dest++;
        }
        for (offset = 0; offset < stride; offset++) {
            CloneSlabPlan *plan = &plans[offset];
            if (plan->kind != FREYA_TYPE_VOID) {
                nested_slab_allocate(plan->nested,
                                     plan->nested_count,
                                     at, plan->slab_fields,
                                     plan->fields);
            }
        }
        for (offset = 0; offset < stride; offset++) {
            CloneSlabPlan *plan = &plans[offset];
            SlabEntrySource entry_source;
            if (plan->kind == FREYA_TYPE_VOID) {
                continue;
            }
            entry_source.entries = source;
            entry_source.stride = stride;
            entry_source.offset = offset;
            entry_source.indices = indices;
            nested_slab_prepare(plan->nested,
                                plan->nested_count,
                                slab_entry_slot_source,
                                &entry_source, at);
        }
        dest = 0;
        for (i = 0; i < used; i++) {
            if (entry_is_tombstone(&source[i * stride])) {
                continue;
            }
            for (offset = 0; offset < stride; offset++) {
                CloneSlabPlan *plan = &plans[offset];
                if (plan->kind == FREYA_TYPE_VOID) {
                    retain_slots_in_place(
                        &entries[dest * stride + offset], 1);
                } else if (plan->fields > 0) {
                    nested_slab_retain(
                        plan->nested, plan->nested_count,
                        plan->slab_fields +
                            dest * plan->fields,
                        plan->fields, dest,
                        plan->tail_slots, plan->tail,
                        &plan->fused);
                }
            }
            dest++;
        }
    } else {
        retain_slots_in_place(entries, at * stride);
    }
    if (dense &&
        collection_bucket_count(collection) ==
            collection_bucket_count(&clone)) {
        memcpy(collection_buckets(&clone),
               collection_buckets(collection),
               collection_bucket_count(&clone) *
                   sizeof(uint64_t));
    } else if (dense &&
               collection_bucket_count(collection) <=
                   count * 8) {
        const uint64_t *source_buckets =
            collection_buckets(collection);
        size_t source_bucket_count =
            collection_bucket_count(collection);
        for (i = 0; i < source_bucket_count; i++) {
            uint64_t slot = source_buckets[i];
            if ((uint32_t)slot == 0) continue;
            buckets_insert_hash(
                collection_buckets(&clone),
                collection_bucket_count(&clone),
                (size_t)(uint32_t)slot - 1,
                (uint32_t)(slot >> 32));
        }
    } else {
        for (i = 0; i < count; i++) {
            buckets_insert_hash(
                collection_buckets(&clone),
                collection_bucket_count(&clone), i,
                collection_key_hash(&entries[i * stride]));
        }
    }
    free(indices);
    slab_plan_pool_free(&pool);
    return clone;
}

/* How a spine copy maps source elements onto the
   result: a prefix of length elements (the clone,
   share, and copy-on-write push, pop, and sort
   spine), every element with a void slot opened at
   an index (copy-on-write insert), every element but
   the one at an index (copy-on-write remove), or
   every element in reverse order (copy-on-write
   reverse). */
typedef enum {
    SPINE_PREFIX,
    SPINE_INSERT,
    SPINE_REMOVE,
    SPINE_REVERSE
} SpineCopyKind;

/* The source index the copied element at destination
   position at takes, for every kind but SPINE_INSERT
   at its void slot, which copies nothing. */
static size_t spine_source_index(SpineCopyKind kind,
                                 size_t source_length,
                                 size_t at, size_t position) {
    switch (kind) {
    case SPINE_INSERT:
        return position < at ? position : position - 1;
    case SPINE_REMOVE:
        return position < at ? position : position + 1;
    case SPINE_REVERSE:
        return source_length - 1 - position;
    case SPINE_PREFIX:
    default:
        return position;
    }
}

/* The source fields of the copied element at a
   destination index, through the spine mapping: the
   insert void slot copies nothing, so a destination
   index at or past it names the source element one
   position earlier. */
typedef struct {
    const FreyaValue *items;
    size_t source_length;
    size_t at;
    SpineCopyKind kind;
} SlabSpineSource;

static const FreyaValue *slab_spine_source(void *ctx,
                                           size_t index) {
    SlabSpineSource *source = (SlabSpineSource *)ctx;
    size_t position =
        source->kind == SPINE_INSERT && index >= source->at
            ? index + 1
            : index;
    return slab_value_fields(
        &source->items[spine_source_index(
            source->kind, source->source_length,
            source->at, position)]);
}

/* A bare shallow copy of an array spine in either
   form into a result of length elements, always bare,
   the copied elements retained and every slot the
   mapping leaves open void: the items copy across in
   bulk and retain in place, as in the collection
   clone. An array of tuples of one length - an
   entries snapshot above all - or of structures of
   one declaration copies onto a fresh slab of its
   own instead of a private field allocation per
   element: two heap objects however many elements
   it holds, the fields copied element by element
   in destination order and retained in place across
   the slab, every range or nested-enumeration field
   fusing its payload slot into the slab tail instead
   of retaining behind a private slot per element.
   Every field that is a tuple of one length or a
   structure of one declaration in every element -
   the second and third structure fields of a tuple
   array, the tuple and structure fields of a
   structure array, the value of an entries
   snapshot above all - lands on a fresh slab of
   its own instead of a private field allocation
   per element, and every uniform field of those
   one level down, as the nested slab plans above
   land them: the array, the element slab, and one
   slab per uniform field position however many
   elements the copy holds, the descriptors strided
   into the element fields, the nested fields
   copied and retained element by element at each
   field's own turn so the retain order is
   unchanged, every range or nested-enumeration
   nested field fusing into its slab tail. Every
   slab is new storage, never a source slab, so
   a place write through the copy's fields lands in
   the copy alone and the source elements keep their
   fields, exactly as the private copies kept them,
   and an element moved out by pop or remove keeps
   every slab it names alive through its own
   release, the last sibling pooling each. A mixed
   array, a single element, a zero-field structure,
   and a count past either slab distance bound keep
   the bulk item copy, and a mixed nested field
   keeps its private retain. An array
   whose first copied element is an enumeration
   carries a fused tail of its own instead: at most
   thirty-one range or nested-enumeration elements in
   destination order fuse their payload slots into
   the tail of the copy allocation, past the usable
   capacity, whether the source held them fused in
   its own tail or behind private slots, and every
   other element retains into its own storage, so a
   copy-on-write copy of a literal tail array is one
   heap object however the copy is forced. The tail
   is new storage, never the source tail, so growth
   of the copy moves its tail alone and a place
   write through the copy lands in the copy alone.
   Every copy-on-write spine copy lands here, so a
   tuple or structure array pays the slab however its
   copy is forced and a scalar or string spine
   retains in bulk instead of one retain call per
   element.
   Ownership is the shallow-copy ownership either
   way: the caller keeps the source alive until the
   copy returns, the copy
   owns exactly the retains it took, and the void
   insert slot owns nothing until the caller stores
   the inserted element into it. */
static FreyaValue array_spine_copy_mapped(
    const FreyaValue *value, size_t length, size_t at,
    SpineCopyKind kind) {
    const FreyaValue *backing = freya_array_backing(value);
    size_t source_length = backing->array->length;
    size_t copied = kind == SPINE_PREFIX
                        ? (source_length < length
                               ? source_length
                               : length)
                    : kind == SPINE_REMOVE ? source_length - 1
                                           : source_length;
    size_t i;
    if (copied > 0) {
        size_t first = spine_source_index(
            kind, source_length, at,
            kind == SPINE_INSERT && at == 0 ? 1 : 0);
        if (backing->array->items[first].kind ==
                FREYA_TYPE_TUPLE ||
            backing->array->items[first].kind ==
                FREYA_TYPE_STRUCT) {
            FreyaValue head = backing->array->items[first];
            size_t fields =
                head.kind == FREYA_TYPE_TUPLE
                    ? head.tuple_length
                    : head.struct_decl->fields.count;
            /* The slab distance a descriptor records:
               the whole value_aux word for a tuple, the
               low thirty-one bits under the slab tag
               for a structure. */
            size_t bound =
                head.kind == FREYA_TYPE_TUPLE
                    ? (size_t)UINT32_MAX
                    : (size_t)INT32_MAX;
            int uniform =
                fields == 0 || copied <= bound / fields;
            for (i = 0; uniform && i < copied; i++) {
                size_t position =
                    kind == SPINE_INSERT && i >= at ? i + 1
                                                    : i;
                FreyaValue item = backing->array->items[
                    spine_source_index(kind, source_length,
                                       at, position)];
                uniform =
                    item.kind == head.kind &&
                    (head.kind == FREYA_TYPE_TUPLE
                         ? item.tuple_length == fields
                         : item.struct_decl ==
                               head.struct_decl);
            }
            if (uniform) {
                FreyaValue *slab_fields = NULL;
                FreyaValue *slab_tail = NULL;
                size_t tail = 0;
                SlabPlanPool pool;
                NestedSlabPlan *nested = NULL;
                size_t nested_count = 0;
                SlabSpineSource spine_source;
                FreyaValue clone;
                slab_plan_pool_init(&pool);
                spine_source.items = backing->array->items;
                spine_source.source_length = source_length;
                spine_source.at = at;
                spine_source.kind = kind;
                nested_slab_prescan(&pool, slab_spine_source,
                                    &spine_source, copied,
                                    fields, 1, &nested,
                                    &nested_count);
                for (i = 0; i < copied; i++) {
                    size_t position =
                        kind == SPINE_INSERT && i >= at
                            ? i + 1
                            : i;
                    const FreyaValue *element =
                        &backing->array->items[
                            spine_source_index(
                                kind, source_length, at,
                                position)];
                    const FreyaValue *source_fields =
                        element->kind == FREYA_TYPE_TUPLE
                            ? element->tuple_fields
                            : element->struct_fields;
                    size_t j;
                    for (j = 0; j < fields; j++) {
                        if (freya_value_enum_tail_candidate(
                                &source_fields[j])) {
                            tail++;
                        }
                    }
                }
                clone =
                    head.kind == FREYA_TYPE_TUPLE
                        ? freya_value_tuple_array(
                              copied, fields, tail, length,
                              &slab_fields, &slab_tail)
                        : freya_value_struct_array(
                              head.struct_decl, copied, tail,
                              length, &slab_fields,
                              &slab_tail);
                if (fields > 0) {
                    for (i = 0; i < copied; i++) {
                        memcpy(slab_fields + i * fields,
                               slab_spine_source(
                                   &spine_source, i),
                               fields *
                                   sizeof *slab_fields);
                    }
                    /* The nested descriptors overwrite
                       the copied field slots, so they
                       land after the bulk copy and the
                       fill reads every source field
                       from the source element. */
                    nested_slab_allocate(
                        nested, nested_count, copied,
                        slab_fields, fields);
                    if (nested_count > 0) {
                        size_t fused = 0;
                        nested_slab_prepare(
                            nested, nested_count,
                            slab_spine_source,
                            &spine_source, copied);
                        for (i = 0; i < copied; i++) {
                            nested_slab_retain(
                                nested, nested_count,
                                slab_fields + i * fields,
                                fields, i, slab_tail,
                                tail, &fused);
                        }
                    } else {
                        retain_slots_with_tail(
                            slab_fields, copied * fields,
                            slab_tail, tail, 0);
                    }
                }
                slab_plan_pool_free(&pool);
                clone.array->length = length;
                if (kind == SPINE_INSERT) {
                    /* The element descriptors land in
                       destination order from slot zero;
                       shift the tail past the insert
                       index to open its slot. A
                       descriptor names its fields by
                       slab distance, so moving the
                       descriptor moves no field. */
                    memmove(clone.array->items + at + 1,
                            clone.array->items + at,
                            (copied - at) *
                                sizeof *clone.array->items);
                    clone.array->items[at] =
                        freya_value_void();
                } else if (length > copied) {
                    memset(clone.array->items + copied, 0,
                           (length - copied) *
                               sizeof *clone.array->items);
                }
                return clone;
            }
        }
    }
    {
        size_t tail = 0;
        FreyaValue *tail_slots = NULL;
        FreyaValue clone;
        if (copied > 0) {
            size_t first = spine_source_index(
                kind, source_length, at,
                kind == SPINE_INSERT && at == 0 ? 1 : 0);
            if (backing->array->items[first].kind ==
                FREYA_TYPE_ENUM) {
                for (i = 0;
                     i < copied &&
                     tail < FREYA_ARRAY_TAIL_MAX;
                     i++) {
                    size_t position =
                        kind == SPINE_INSERT && i >= at
                            ? i + 1
                            : i;
                    if (freya_value_enum_tail_candidate(
                            &backing->array->items[
                                spine_source_index(
                                    kind, source_length,
                                    at, position)])) {
                        tail++;
                    }
                }
            }
        }
        clone = freya_value_array_raw_tail(length, tail,
                                           &tail_slots);
        switch (kind) {
        case SPINE_INSERT: {
            size_t fused;
            memcpy(clone.array->items,
                   backing->array->items,
                   at * sizeof *clone.array->items);
            memcpy(clone.array->items + at + 1,
                   backing->array->items + at,
                   (copied - at) *
                       sizeof *clone.array->items);
            clone.array->items[at] = freya_value_void();
            fused = retain_slots_with_tail(
                clone.array->items, at, tail_slots, tail,
                0);
            retain_slots_with_tail(
                clone.array->items + at + 1, copied - at,
                tail_slots, tail, fused);
            break;
        }
        case SPINE_REMOVE:
            memcpy(clone.array->items,
                   backing->array->items,
                   at * sizeof *clone.array->items);
            memcpy(clone.array->items + at,
                   backing->array->items + at + 1,
                   (copied - at) *
                       sizeof *clone.array->items);
            retain_slots_with_tail(clone.array->items,
                                   copied, tail_slots,
                                   tail, 0);
            break;
        case SPINE_REVERSE:
            memcpy(clone.array->items,
                   backing->array->items,
                   copied * sizeof *clone.array->items);
            for (i = 0; i < copied / 2; i++) {
                FreyaValue swap = clone.array->items[i];
                clone.array->items[i] =
                    clone.array->items[copied - 1 - i];
                clone.array->items[copied - 1 - i] = swap;
            }
            retain_slots_with_tail(clone.array->items,
                                   copied, tail_slots,
                                   tail, 0);
            break;
        case SPINE_PREFIX:
        default:
            memcpy(clone.array->items,
                   backing->array->items,
                   copied * sizeof *clone.array->items);
            if (length > copied) {
                memset(clone.array->items + copied, 0,
                       (length - copied) *
                           sizeof *clone.array->items);
            }
            retain_slots_with_tail(clone.array->items,
                                   copied, tail_slots,
                                   tail, 0);
            break;
        }
        return clone;
    }
}

static FreyaValue array_spine_copy(const FreyaValue *value,
                                   size_t length) {
    return array_spine_copy_mapped(value, length, 0,
                                   SPINE_PREFIX);
}

static FreyaValue array_clone_spine(const FreyaValue *value) {
    return array_spine_copy(value, freya_array_length(value));
}

FreyaValue freya_vm_array_copy(const FreyaValue *source,
                               size_t length) {
    return array_spine_copy(source, length);
}

FreyaValue freya_vm_array_insert_copy(
    const FreyaValue *source, size_t at) {
    return array_spine_copy_mapped(
        source, freya_array_length(source) + 1, at,
        SPINE_INSERT);
}

FreyaValue freya_vm_array_remove_copy(
    const FreyaValue *source, size_t at) {
    return array_spine_copy_mapped(
        source, freya_array_length(source) - 1, at,
        SPINE_REMOVE);
}

FreyaValue freya_vm_array_reverse_copy(
    const FreyaValue *source) {
    return array_spine_copy_mapped(
        source, freya_array_length(source), 0,
        SPINE_REVERSE);
}

FreyaValue freya_vm_container_clone(const FreyaValue *value) {
    if (value->kind == FREYA_TYPE_ARRAY) {
        return array_clone_spine(value);
    }
    return collection_clone_spine(value);
}

FreyaValue freya_vm_container_share(const FreyaValue *value) {
    FreyaValue shared;
    if (freya_value_is_shared(value)) {
        return freya_value_retain(*value);
    }
    if (value->kind == FREYA_TYPE_ARRAY) {
        /* The shell is the identity aliases share; the backing
           is a cloned spine, so the bare source keeps its own
           value semantics and never observes shared mutation. */
        shared = freya_value_array(1);
        shared.value_aux = FREYA_VALUE_SHARED;
        shared.array->items[0] = array_clone_spine(value);
        return shared;
    }
    shared = collection_clone_spine(value);
    shared.value_aux = FREYA_VALUE_SHARED;
    return shared;
}

/* Inserts or replaces; takes ownership of key and value (value is
   void for sets). Returns the previous value (owned), or void with
   *existed clear. For sets the return is void and *existed reports
   whether the element was already present. The hash is the
   caller's: one bucket walk both finds an existing entry and,
   when the key is new, names the empty bucket the packed slot
   lands in, so an insert probes its chain once instead of
   walking it to find and again to place. Only a growth rehash
   invalidates that bucket, and then placement probes the new
   table. */
static FreyaValue collection_insert_hashed(FreyaValue *collection,
                                           FreyaValue key,
                                           FreyaValue value,
                                           int *existed,
                                           uint64_t hash) {
    CollectionLayout layout = collection_layout(collection);
    uint64_t *buckets = layout.buckets;
    FreyaValue *entries = layout.entries;
    size_t bucket_count = layout.bucket_count;
    size_t mask = bucket_count - 1;
    size_t at = (size_t)hash & mask;
    size_t step = 1;
    uint64_t counts = (uint64_t)collection->array
                          ->items[COLLECTION_COUNT]
                          .integer_value;
    size_t count = (size_t)(uint32_t)counts;
    size_t used = (size_t)(counts >> 32);
    size_t stride = entry_stride(collection);
    size_t reuse = (size_t)-1;
    FreyaValue previous = freya_value_void();
    int rehashed = 0;
    /* Land the caller's hash in the key's header cache, so a
       stored key a later growth, clone, remove, or equality
       walk rehashes never hashes its bytes again. The hash
       is the key's own by the caller's contract. */
    if (key.kind == FREYA_TYPE_STRING && key.string->hash == 0 &&
        key.string->refcount < FREYA_REFCOUNT_IMMORTAL) {
        key.string->hash = hash;
    }
    for (;;) {
        uint64_t slot = buckets[at];
        size_t position;
        collection_probes++;
        if (slot == 0) {
            break;
        }
        if ((uint32_t)slot == 0) {
            /* A bucket tombstone: the chain beyond it may
               still hold the key, so the probe continues and
               remembers the slot for placement. */
            if (reuse == (size_t)-1) reuse = at;
            at = (at + step) & mask;
            step++;
            continue;
        }
        position = (size_t)(uint32_t)slot - 1;
        if ((uint32_t)(slot >> 32) == (uint32_t)hash &&
            collection_key_equal_probe(
                &entries[position * stride], &key)) {
            *existed = 1;
            freya_value_release(key);
            if (collection->kind == FREYA_TYPE_MAP) {
                previous = entries[position * stride + 1];
                entries[position * stride + 1] = value;
            }
            return previous;
        }
        at = (at + step) & mask;
        step++;
    }
    *existed = 0;
    {
        size_t entries_capacity = layout.entries_capacity;
        size_t grown_entries = entries_capacity;
        size_t grown_buckets = bucket_count;
        if ((used + 1) * 10 > bucket_count * 7) {
            grown_buckets = bucket_count * 2;
        }
        if (used * stride >= entries_capacity) {
            /* An exactly sized empty backing has no entry
               slots to double. */
            grown_entries = entries_capacity == 0
                                ? stride * 2
                                : entries_capacity * 2;
        }
        if (grown_entries != entries_capacity ||
            grown_buckets != bucket_count) {
            /* One growth covers both regions: in place when
               the shell allocation has room, else one backing
               allocation in the same insert. */
            collection_grow(collection, grown_entries,
                            grown_buckets);
            rehashed = 1;
        }
    }
    if (rehashed) {
        layout = collection_layout(collection);
        entries = layout.entries;
        buckets = layout.buckets;
        bucket_count = layout.bucket_count;
    }
    /* The new entry appends at the used end, past every
       tombstone: insertion order is append order, and entry
       tombstone slots are reclaimed by compaction alone.
       The count slot already holds an integer, so its
       payload word updates in place. */
    entries[used * stride] = key;
    if (collection->kind == FREYA_TYPE_MAP) {
        entries[used * stride + 1] = value;
    }
    collection_set_live_length(collection, used + 1, stride);
    collection->array->items[COLLECTION_COUNT].integer_value =
        (int64_t)(((uint64_t)(used + 1) << 32) |
                  (uint32_t)(count + 1));
    if (rehashed) {
        buckets_insert_hash(buckets, bucket_count, used, hash);
    } else {
        buckets[reuse == (size_t)-1 ? at : reuse] =
            ((uint64_t)(uint32_t)hash << 32) |
            (uint32_t)(used + 1);
    }
    return previous;
}

static FreyaValue collection_insert(FreyaValue *collection,
                                    FreyaValue key, FreyaValue value,
                                    int *existed) {
    return collection_insert_hashed(collection, key, value, existed,
                                    collection_key_hash(&key));
}

/* Removes key; returns the previous value (owned) or void
   with *existed clear. Remaining entries keep insertion
   order without shifting: the entry and its bucket become
   tombstones, and a compaction runs only when tombstones
   outnumber live entries past the floor. */
static FreyaValue collection_remove(FreyaValue *collection,
                                    const FreyaValue *key,
                                    int *existed) {
    size_t bucket = 0;
    size_t position = collection_find_hash(
        collection, key, collection_key_hash(key), &bucket);
    size_t count = collection_count(collection);
    size_t used = collection_used(collection);
    size_t stride = entry_stride(collection);
    FreyaValue previous = freya_value_void();
    *existed = position != (size_t)-1;
    if (!*existed) return previous;
    /* Save the removed entry and tombstone its slots before
       releasing the key: release can collect synchronously,
       and a stale entry slot inside a cycle through this
       collection would make trial deletion subtract the edge
       twice. The previous value is returned owned, not
       released. The shell is fully consistent - tombstoned,
       or compacted when the trigger fires - before the
       release, so a collection it triggers walks live
       entries and tombstone no-ops only. */
    {
        FreyaValue removed_key =
            collection_entries(collection)[position * stride];
        if (collection->kind == FREYA_TYPE_MAP) {
            previous =
                collection_entries(collection)[position * stride + 1];
            collection_entries(collection)[position * stride + 1] =
                freya_value_void();
        }
        collection_entries(collection)[position * stride] =
            entry_tombstone();
        collection_buckets(collection)[bucket] =
            COLLECTION_BUCKET_TOMBSTONE;
        collection_set_counts(collection, count - 1, used);
        collection_maybe_compact(collection);
        freya_value_release(removed_key);
    }
    return previous;
}

void freya_vm_build_collection(FreyaVm *vm, uint8_t is_map,
                               uint16_t count) {
    /* The literal count is known, so size exactly: one
       allocation, no growth while the literal inserts, and
       duplicate keys only shrink the live count. */
    FreyaValue collection = collection_new_sized(
        is_map ? FREYA_TYPE_MAP : FREYA_TYPE_SET, count, 1);
    size_t stride = is_map ? 2 : 1;
    size_t base = vm->stack_count - (size_t)count * stride;
    size_t i;
    for (i = 0; i < count; i++) {
        int existed;
        FreyaValue previous = collection_insert(
            &collection, vm->stack[base + i * stride],
            is_map ? vm->stack[base + i * stride + 1]
                   : freya_value_void(),
            &existed);
        freya_value_release(previous);
    }
    vm->stack_count = base;
    freya_vm_push(vm, collection);
}

int freya_vm_collection_contains(const FreyaValue *collection,
                                 const FreyaValue *key) {
    return collection_find(collection, key) != (size_t)-1;
}

int freya_vm_collection_equal(const FreyaValue *left,
                              const FreyaValue *right) {
    size_t count = collection_count(left);
    size_t used = collection_used(left);
    size_t stride = entry_stride(left);
    size_t i;
    if (left->kind != right->kind ||
        count != collection_count(right)) {
        return 0;
    }
    for (i = 0; i < used; i++) {
        const FreyaValue *key =
            &collection_entries(left)[i * stride];
        if (entry_is_tombstone(key)) continue;
        size_t position = collection_find(right, key);
        if (position == (size_t)-1) return 0;
        if (left->kind == FREYA_TYPE_MAP &&
            !freya_vm_value_equal(
                &collection_entries(left)[i * stride + 1],
                &collection_entries(right)[position * stride + 1])) {
            return 0;
        }
    }
    return 1;
}

/* The missing key as the diagnostic names it: strings
   quoted and bounded to 32 bytes with escapes, scalars in
   their source form, anything else unnamed. */
static void map_key_text(const FreyaValue *key, char *buffer,
                         size_t capacity) {
    switch (key->kind) {
    case FREYA_TYPE_STRING: {
        size_t shown = key->string->length < 32
                           ? key->string->length
                           : 32;
        size_t at = 0;
        size_t i;
        at += (size_t)snprintf(buffer + at, capacity - at,
                               "\"");
        for (i = 0; i < shown; i++) {
            unsigned char c =
                (unsigned char)key->string->data[i];
            if (c == '"' || c == '\\') {
                at += (size_t)snprintf(buffer + at,
                                       capacity - at,
                                       "\\%c", c);
            } else if (c >= 0x20 && c < 0x7f) {
                at += (size_t)snprintf(buffer + at,
                                       capacity - at, "%c", c);
            } else {
                at += (size_t)snprintf(buffer + at,
                                       capacity - at,
                                       "\\x%02x", c);
            }
        }
        if (key->string->length > shown) {
            snprintf(buffer + at, capacity - at,
                     "...\" (%zu bytes)",
                     key->string->length);
        } else {
            snprintf(buffer + at, capacity - at, "\"");
        }
        break;
    }
    case FREYA_TYPE_INTEGER:
    case FREYA_TYPE_I32:
        (void)capacity; /* callers pass at least 192 bytes */
        freya_vm_format_i64(buffer, key->integer_value);
        break;
    case FREYA_TYPE_U32:
        freya_vm_format_u64(buffer,
                            (uint32_t)key->integer_value);
        break;
    case FREYA_TYPE_U64:
        freya_vm_format_u64(buffer, key->uint_value);
        break;
    case FREYA_TYPE_BOOLEAN:
        memcpy(buffer, key->boolean_value ? "true" : "false",
               key->boolean_value ? 5 : 6);
        break;
    case FREYA_TYPE_CHARACTER:
        if (key->integer_value >= 0x20 && key->integer_value < 0x7f &&
            key->integer_value != '\'' && key->integer_value != '\\') {
            snprintf(buffer, capacity, "'%c'",
                     (char)key->integer_value);
        } else {
            snprintf(buffer, capacity, "(%lld AS character)",
                     (long long)key->integer_value);
        }
        break;
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_F32:
        snprintf(buffer, capacity, "%g", key->float_value);
        break;
    default:
        buffer[0] = '\0';
        break;
    }
}

FreyaValue freya_vm_collection_index(FreyaVm *vm, FreyaValue base,
                                     FreyaValue index, FreyaSpan span) {
    size_t position = collection_find(&base, &index);
    FreyaValue result;
    if (position == (size_t)-1) {
        char key_text[192];
        char message[256];
        map_key_text(&index, key_text, sizeof key_text);
        if (key_text[0] != '\0') {
            snprintf(message, sizeof message,
                     "map key %s is not present", key_text);
        } else {
            snprintf(message, sizeof message,
                     "map key is not present");
        }
        freya_vm_runtime_error_ex(
            vm, span, FREYA_DIAG_RUNTIME_BOUNDS,
            "key not in map",
            "check for the key with contains or get, or "
            "insert it before indexing",
            message);
        result = freya_value_void();
    } else {
        result = freya_value_retain(
            collection_entries(&base)[position * 2 + 1]);
    }
    freya_value_release(base);
    freya_value_release(index);
    return result;
}

FreyaValue *freya_vm_map_value_slot(FreyaVm *vm, FreyaValue *map,
                                    const FreyaValue *key,
                                    FreyaSpan span) {
    size_t position = collection_find(map, key);
    if (position == (size_t)-1) {
        char key_text[192];
        char message[256];
        map_key_text(key, key_text, sizeof key_text);
        if (key_text[0] != '\0') {
            snprintf(message, sizeof message,
                     "map key %s is not present", key_text);
        } else {
            snprintf(message, sizeof message,
                     "map key is not present");
        }
        freya_vm_runtime_error_ex(
            vm, span, FREYA_DIAG_RUNTIME_BOUNDS,
            "key not in map",
            "check for the key with contains or get, or "
            "insert it before indexing",
            message);
        return NULL;
    }
    return &collection_entries(map)[position * 2 + 1];
}

FreyaValue freya_vm_map_new(void) {
    return collection_new(FREYA_TYPE_MAP);
}

FreyaValue freya_vm_map_new_sized(size_t expected) {
    return collection_new_sized(FREYA_TYPE_MAP, expected, 1);
}

void freya_vm_map_insert_owned(FreyaValue *map, FreyaValue key,
                               FreyaValue value) {
    int existed = 0;
    FreyaValue previous = collection_insert(map, key, value, &existed);
    freya_value_release(previous);
}

/* Insert with the key hash already computed by
   freya_vm_map_string_hash: JSON conversion hashes each key
   once for its intern cache and reuses that hash here. */
void freya_vm_map_insert_owned_hashed(FreyaValue *map, FreyaValue key,
                                      FreyaValue value,
                                      uint64_t hash) {
    int existed = 0;
    FreyaValue previous =
        collection_insert_hashed(map, key, value, &existed, hash);
    freya_value_release(previous);
}

FreyaValue freya_vm_set_new(void) {
    return collection_new(FREYA_TYPE_SET);
}

FreyaValue freya_vm_set_new_sized(size_t expected) {
    return collection_new_sized(FREYA_TYPE_SET, expected, 1);
}

void freya_vm_set_insert_owned(FreyaValue *set, FreyaValue element) {
    int existed = 0;
    FreyaValue previous =
        collection_insert(set, element, freya_value_void(), &existed);
    freya_value_release(previous);
}

size_t freya_vm_map_count(const FreyaValue *map) {
    return collection_count(map);
}

const FreyaValue *freya_vm_map_entries(const FreyaValue *map) {
    /* The dense boundary: compaction preserves contents and
       insertion order and moves entries only within their
       own region, so the borrowed pointer and the live
       count a caller pairs with it name exactly the live
       entries. The shell is a mutable heap object behind
       the borrowed value; no alias observes a difference. */
    collection_compact((FreyaValue *)map);
    return collection_entries(map);
}

/* The get_or probe: the stored value retained, or void when
   the key is absent. Consumes the map and the key. The void
   marker is unambiguous for every value type except void
   itself, whose default is void as well. */
FreyaValue freya_vm_map_get_or_probe(FreyaValue base,
                                     FreyaValue key) {
    size_t position = collection_find(&base, &key);
    FreyaValue result = position == (size_t)-1
                            ? freya_value_void()
                            : freya_value_retain(
                                  collection_entries(&base)
                                      [position * 2 + 1]);
    freya_value_release(base);
    freya_value_release(key);
    return result;
}

static FreyaValue option_result(FreyaVm *vm, size_t aux, int some,
                                FreyaValue payload) {
    return freya_value_enum_inline(vm->program->enums[aux],
                                   some ? 0 : 1, payload);
}

/* The keys, values, and elements snapshot: one array of the
   live entry slots at offset (0 for keys and elements, 1 for
   map values) in insertion order, each retained, tombstones
   skipped. The receiver is borrowed. The slots gather
   across first and retain in place in the same order, as
   in the clone spine. A snapshot whose first live slot is
   an enumeration carries a fused tail like a spine copy:
   at most thirty-one range or nested-enumeration slots fuse
   their payload slots into the tail of the snapshot
   allocation instead of retaining behind a private slot
   per entry, and every other slot retains into its own
   storage. A snapshot of structures of one declaration,
   or of tuples of one length, lands on a fresh slab of
   its own instead, as a spine copy of such an array
   does: two heap objects however many values it holds,
   the fields copied in insertion order and retained in
   place across the slab, every range or
   nested-enumeration field fusing into the slab tail,
   and every uniform tuple or structure field on a
   nested slab of its own, one level down included, as
   the nested slab plans above land them. A mixed
   snapshot, a single tuple, and a count past the slab
   distance bound keep the gather. */
static FreyaValue collection_snapshot(const FreyaValue *receiver,
                                      size_t offset) {
    size_t count = collection_count(receiver);
    size_t used = collection_used(receiver);
    size_t stride = entry_stride(receiver);
    size_t at = 0;
    size_t tail = 0;
    size_t i;
    const FreyaValue *source = collection_entries(receiver);
    FreyaValue *tail_slots = NULL;
    FreyaValue result;
    if (count > 0) {
        /* The slab prescan: the first live slot names
           the shape, every live slot must carry it,
           and the tail counts the range and
           nested-enumeration fields across every
           value, as in the spine copy. */
        FreyaTypeKind kind = FREYA_TYPE_VOID;
        const FreyaIrStructDecl *decl = NULL;
        size_t fields = 0;
        int uniform = 1;
        for (i = 0; uniform && i < used; i++) {
            const FreyaValue *slot;
            const FreyaValue *slot_fields;
            size_t j;
            if (entry_is_tombstone(&source[i * stride])) {
                continue;
            }
            slot = &source[i * stride + offset];
            if (kind == FREYA_TYPE_VOID) {
                if (slot->kind == FREYA_TYPE_STRUCT) {
                    kind = FREYA_TYPE_STRUCT;
                    decl = slot->struct_decl;
                    fields = decl->fields.count;
                } else if (slot->kind == FREYA_TYPE_TUPLE &&
                           count >= 2) {
                    kind = FREYA_TYPE_TUPLE;
                    fields = slot->tuple_length;
                } else {
                    uniform = 0;
                    break;
                }
            } else if (slot->kind != kind ||
                       (kind == FREYA_TYPE_TUPLE
                            ? slot->tuple_length != fields
                            : slot->struct_decl != decl)) {
                uniform = 0;
                break;
            }
            slot_fields = slab_value_fields(slot);
            for (j = 0; j < fields; j++) {
                if (freya_value_enum_tail_candidate(
                        &slot_fields[j])) {
                    tail++;
                }
            }
        }
        if (uniform && kind != FREYA_TYPE_VOID &&
            (fields == 0 ||
             count <= (kind == FREYA_TYPE_TUPLE
                           ? (size_t)UINT32_MAX
                           : (size_t)INT32_MAX) /
                          fields)) {
            FreyaValue *slab_fields = NULL;
            SlabPlanPool pool;
            NestedSlabPlan *nested = NULL;
            size_t nested_count = 0;
            size_t *indices = slab_live_indices(
                source, used, stride, count);
            SlabEntrySource entry_source;
            entry_source.entries = source;
            entry_source.stride = stride;
            entry_source.offset = offset;
            entry_source.indices = indices;
            slab_plan_pool_init(&pool);
            nested_slab_prescan(&pool,
                                slab_entry_slot_source,
                                &entry_source, count,
                                fields, 1, &nested,
                                &nested_count);
            result = kind == FREYA_TYPE_TUPLE
                         ? freya_value_tuple_array(
                               count, fields, tail, count,
                               &slab_fields, &tail_slots)
                         : freya_value_struct_array(
                               decl, count, tail, count,
                               &slab_fields, &tail_slots);
            if (fields > 0) {
                for (i = 0; i < used; i++) {
                    if (entry_is_tombstone(
                            &source[i * stride])) {
                        continue;
                    }
                    memcpy(slab_fields + at * fields,
                           slab_value_fields(
                               &source[i * stride +
                                       offset]),
                           fields * sizeof *slab_fields);
                    at++;
                }
                nested_slab_allocate(nested, nested_count,
                                     count, slab_fields,
                                     fields);
                if (nested_count > 0) {
                    size_t fused = 0;
                    size_t dest;
                    nested_slab_prepare(
                        nested, nested_count,
                        slab_entry_slot_source,
                        &entry_source, count);
                    for (dest = 0; dest < count; dest++) {
                        nested_slab_retain(
                            nested, nested_count,
                            slab_fields + dest * fields,
                            fields, dest, tail_slots,
                            tail, &fused);
                    }
                } else {
                    retain_slots_with_tail(
                        slab_fields, count * fields,
                        tail_slots, tail, 0);
                }
            }
            free(indices);
            slab_plan_pool_free(&pool);
            return result;
        }
        tail = 0;
    }
    for (i = 0; i < used && tail < FREYA_ARRAY_TAIL_MAX;
         i++) {
        const FreyaValue *slot;
        if (entry_is_tombstone(&source[i * stride])) {
            continue;
        }
        slot = &source[i * stride + offset];
        if (at == 0 && slot->kind != FREYA_TYPE_ENUM) {
            break;
        }
        at++;
        if (freya_value_enum_tail_candidate(slot)) {
            tail++;
        }
    }
    at = 0;
    result = freya_value_array_raw_tail(count, tail,
                                        &tail_slots);
    for (i = 0; i < used; i++) {
        if (entry_is_tombstone(&source[i * stride])) {
            continue;
        }
        result.array->items[at++] =
            source[i * stride + offset];
    }
    retain_slots_with_tail(result.array->items, count,
                           tail_slots, tail, 0);
    return result;
}

/* The entries snapshot: one array of (key, value) tuples in
   insertion order, each field retained, tombstones skipped.
   The receiver is borrowed. Every tuple's fields share one
   slab allocation, so the snapshot is two heap objects - the
   array and the slab - however many entries it holds,
   instead of a tuple allocation per entry on top of the
   array, and a range or nested-enumeration key or value
   fuses its payload slot into the slab tail instead of
   retaining behind a private slot per entry. A key or a
   value that is a tuple of one length or a structure of
   one declaration in every entry lands on a slab of its
   own instead of a private field allocation per entry,
   and every uniform field of those one level down, as
   the nested slab plans above land them over the entry
   pair: the array, the tuple slab, and one slab per
   uniform field position however many entries the
   snapshot holds, the descriptors strided into the
   tuple fields, every range or nested-enumeration field
   fusing into its slab tail, the fields copied and
   retained entry by entry at each field's own turn so
   the key-then-value retain order is the bulk order.
   Every slab is new storage, never the source storage,
   so a place write through the snapshot lands in the
   snapshot alone, and a tuple moved out by pop or
   remove keeps every slab it names alive through its
   own release, the last sibling pooling each. The entry
   slots copy into the tuple slab in bulk - one memcpy
   for a dense map, a pair gather over tombstones - and
   retain in place in the same key-then-value order the
   per-entry tuples retained them, scalars untouched in
   the copy; the snapshot is named by nothing else until
   it returns, so a collection an allocating retain
   triggers cannot walk the copied fields, and the map
   keeps every entry live until its retain lands. A
   mixed key or value shape, a single entry, and a
   count past a slab distance bound keep the bulk
   retain for that field, and a count past the tuple
   slab bound - a map past two billion entries, over
   128 GiB of entry slots - keeps the per-entry
   tuples. */
static FreyaValue collection_entries_snapshot(
    const FreyaValue *receiver) {
    size_t count = collection_count(receiver);
    size_t used = collection_used(receiver);
    size_t at = 0;
    size_t i;
    size_t tail = 0;
    FreyaValue *fields = NULL;
    FreyaValue *tail_slots = NULL;
    FreyaValue result;
    SlabPlanPool pool;
    NestedSlabPlan *nested = NULL;
    size_t nested_count = 0;
    size_t *indices;
    SlabEntrySource entry_source;
    /* The shell never moves and no mutation runs during a
       retain, so the entries base is stable across the
       allocating retains below, as in the clone spine. */
    const FreyaValue *source = collection_entries(receiver);
    if (count > (size_t)UINT32_MAX / 2) {
        result = freya_value_array(count);
        for (i = 0; i < used; i++) {
            FreyaValue pair;
            if (entry_is_tombstone(&source[i * 2])) {
                continue;
            }
            pair = freya_value_tuple(2);
            memcpy(pair.tuple_fields, &source[i * 2],
                   2 * sizeof *pair.tuple_fields);
            retain_slots_in_place(pair.tuple_fields, 2);
            result.array->items[at++] = pair;
        }
        return result;
    }
    for (i = 0; i < used; i++) {
        if (entry_is_tombstone(&source[i * 2])) {
            continue;
        }
        if (freya_value_enum_tail_candidate(&source[i * 2])) {
            tail++;
        }
        if (freya_value_enum_tail_candidate(
                &source[i * 2 + 1])) {
            tail++;
        }
    }
    indices = slab_live_indices(source, used, 2, count);
    entry_source.entries = source;
    entry_source.stride = 2;
    entry_source.offset = 0;
    entry_source.indices = indices;
    slab_plan_pool_init(&pool);
    nested_slab_prescan(&pool, slab_entry_pair_source,
                        &entry_source, count, 2, 1,
                        &nested, &nested_count);
    result = freya_value_tuple_array(count, 2, tail, count,
                                     &fields, &tail_slots);
    if (used == count) {
        if (count > 0) {
            memcpy(fields, source,
                   count * 2 * sizeof *fields);
        }
    } else {
        for (i = 0; i < used; i++) {
            if (entry_is_tombstone(&source[i * 2])) {
                continue;
            }
            memcpy(&fields[at * 2], &source[i * 2],
                   2 * sizeof *fields);
            at++;
        }
    }
    if (nested_count > 0) {
        size_t fused = 0;
        size_t dest;
        nested_slab_allocate(nested, nested_count, count,
                             fields, 2);
        nested_slab_prepare(nested, nested_count,
                            slab_entry_pair_source,
                            &entry_source, count);
        for (dest = 0; dest < count; dest++) {
            nested_slab_retain(
                nested, nested_count,
                fields + dest * 2, 2, dest, tail_slots,
                tail, &fused);
        }
    } else {
        retain_slots_with_tail(fields, count * 2,
                               tail_slots, tail, 0);
    }
    free(indices);
    slab_plan_pool_free(&pool);
    return result;
}

/* Clear in place: void each entry slot before releasing it,
   for the same stale-edge reason as collection_remove: a
   cycle through this collection must not lose a live member
   to a slot that no longer owns it. The counts and the live
   length settle first, so a collection a release triggers
   walks the empty shell; the buckets zero last. The entry
   base hoists out of the loop - the shell never moves and
   no mutation runs during a release, as in the snapshot -
   and scalar, range, and ptr slots skip the release call
   they own nothing through, in the same forward order. */
static void collection_clear_in_place(FreyaValue *receiver) {
    size_t used = collection_used(receiver);
    size_t stride = entry_stride(receiver);
    FreyaValue *entries = collection_entries(receiver);
    size_t i;
    collection_set_counts(receiver, 0, 0);
    collection_set_live_length(receiver, 0, stride);
    for (i = 0; i < used * stride; i++) {
        FreyaValue old = entries[i];
        entries[i] = freya_value_void();
        if (old.kind < FREYA_TYPE_STRING ||
            old.kind == FREYA_TYPE_RANGE ||
            old.kind == FREYA_TYPE_PTR) {
            continue;
        }
        freya_value_release(old);
    }
    memset(collection_buckets(receiver), 0,
           collection_bucket_count(receiver) * sizeof(uint64_t));
}

/* Core methods on maps and sets. The receiver and args are owned;
   the result is owned. Returns 0 when the method is not a
   collection method. A SHARED receiver, or a bare receiver the
   caller proved uniquely owned (in_place), mutates in place.
   A bare receiver with another owner copy-on-writes: the spine
   clones first and the mutation lands on the clone, which
   updated_out hands back for the receiver place writeback, so
   no alias observes it. updated_out is owned and is void for
   a non-mutating method. */
int freya_vm_collection_method(FreyaVm *vm, FreyaCoreMethod method,
                               FreyaValue receiver, FreyaValue *args,
                               size_t aux, FreyaSpan span, int in_place,
                               FreyaValue *result_out,
                               FreyaValue *updated_out) {
    size_t count;
    int mutating = method == FREYA_CORE_MAP_INSERT ||
                   method == FREYA_CORE_MAP_REMOVE ||
                   method == FREYA_CORE_SET_ADD ||
                   method == FREYA_CORE_SET_REMOVE ||
                   method == FREYA_CORE_COLLECTION_CLEAR;
    (void)span;
    *updated_out = freya_value_void();
    if (mutating && !in_place &&
        !freya_value_is_shared(&receiver)) {
        FreyaValue clone =
            method == FREYA_CORE_COLLECTION_CLEAR
                ? collection_new(receiver.kind)
                : collection_clone_spine(&receiver);
        freya_value_release(receiver);
        receiver = clone;
    }
    count = collection_count(&receiver);
    switch (method) {
    case FREYA_CORE_MAP_GET: {
        size_t position = collection_find(&receiver, &args[1]);
        *result_out = option_result(
            vm, aux, position != (size_t)-1,
            position == (size_t)-1
                ? freya_value_void()
                : freya_value_retain(
                      collection_entries(&receiver)[position * 2 +
                                                    1]));
        break;
    }
    case FREYA_CORE_MAP_GET_OR: {
        /* The unsplit form: receiver, key, and default already
           evaluated. The compiler emits the probe and select
           opcodes around the default instead, so the lookup
           precedes the default evaluation; this case keeps the
           core method complete for any other emitter. */
        size_t position = collection_find(&receiver, &args[1]);
        *result_out = position == (size_t)-1
                          ? freya_value_retain(args[2])
                          : freya_value_retain(
                                collection_entries(&receiver)
                                    [position * 2 + 1]);
        break;
    }
    case FREYA_CORE_MAP_INSERT: {
        int existed;
        FreyaValue previous = collection_insert(
            &receiver, args[1], args[2], &existed);
        args[1] = freya_value_void();
        args[2] = freya_value_void();
        *result_out = option_result(vm, aux, existed, previous);
        break;
    }
    case FREYA_CORE_MAP_REMOVE: {
        int existed;
        FreyaValue previous =
            collection_remove(&receiver, &args[1], &existed);
        *result_out = option_result(vm, aux, existed, previous);
        break;
    }
    case FREYA_CORE_MAP_CONTAINS:
    case FREYA_CORE_SET_CONTAINS:
        *result_out = freya_value_boolean(
            collection_find(&receiver, &args[1]) != (size_t)-1);
        break;
    case FREYA_CORE_MAP_KEYS:
    case FREYA_CORE_MAP_VALUES:
    case FREYA_CORE_SET_ELEMENTS:
        *result_out = collection_snapshot(
            &receiver, method == FREYA_CORE_MAP_VALUES ? 1 : 0);
        break;
    case FREYA_CORE_MAP_ENTRIES:
        *result_out = collection_entries_snapshot(&receiver);
        break;
    case FREYA_CORE_SET_ADD: {
        int existed;
        FreyaValue previous = collection_insert(
            &receiver, args[1], freya_value_void(), &existed);
        args[1] = freya_value_void();
        freya_value_release(previous);
        *result_out = freya_value_boolean(!existed);
        break;
    }
    case FREYA_CORE_SET_REMOVE: {
        int existed;
        FreyaValue previous =
            collection_remove(&receiver, &args[1], &existed);
        freya_value_release(previous);
        *result_out = freya_value_boolean(existed);
        break;
    }
    case FREYA_CORE_COLLECTION_IS_EMPTY:
        *result_out = freya_value_boolean(count == 0);
        break;
    case FREYA_CORE_COLLECTION_CLEAR:
        collection_clear_in_place(&receiver);
        *result_out = freya_value_void();
        break;
    default:
        return 0;
    }
    if (mutating) {
        *updated_out = receiver;
        receiver = freya_value_void();
    }
    freya_value_release(receiver);
    freya_value_release(args[1]);
    freya_value_release(args[2]);
    return 1;
}

/* The collection methods dispatched straight off the
   operand stack; see the declaration in vm/internal.h for
   the guards that keep a call on the generic dispatch.
   Semantics are freya_vm_collection_method's exactly, with
   the same release order: a SHARED receiver, or a bare
   receiver the uniqueness proof clears, mutates in place;
   a bare receiver with another owner copy-on-writes onto a
   cloned spine the writeback installs, so no alias
   observes it - a clear copy-on-writes onto a fresh empty
   collection instead of a clone, exactly as the generic
   method does. The operands leave the stack count before
   any allocation, so the collector never scans the stale
   slots as roots; the locals own them, exactly as the
   generic dispatch's popped copies do. The result pushes
   into the room the operands vacated. */
int freya_vm_collection_method_operands(FreyaVm *vm,
                                        FreyaVmFrame *frame,
                                        FreyaCoreMethod method,
                                        size_t argc,
                                        uint16_t writeback,
                                        size_t aux) {
    FreyaValue receiver;
    FreyaValue key;
    FreyaValue value;
    FreyaValue result;
    int mutating;
    if (vm->sort_guard != NULL ||
        vm->options.memory_cap_jump != NULL) {
        return 0;
    }
    switch (method) {
    case FREYA_CORE_MAP_GET:
    case FREYA_CORE_MAP_CONTAINS:
    case FREYA_CORE_SET_CONTAINS:
    case FREYA_CORE_MAP_KEYS:
    case FREYA_CORE_MAP_VALUES:
    case FREYA_CORE_MAP_ENTRIES:
    case FREYA_CORE_SET_ELEMENTS:
    case FREYA_CORE_COLLECTION_IS_EMPTY:
        mutating = 0;
        break;
    case FREYA_CORE_MAP_INSERT:
    case FREYA_CORE_MAP_REMOVE:
    case FREYA_CORE_SET_ADD:
    case FREYA_CORE_SET_REMOVE:
    case FREYA_CORE_COLLECTION_CLEAR:
        mutating = 1;
        break;
    default:
        return 0;
    }
    receiver = vm->stack[vm->stack_count - argc];
    key = argc > 1 ? vm->stack[vm->stack_count - argc + 1]
                   : freya_value_void();
    value = argc > 2 ? vm->stack[vm->stack_count - argc + 2]
                     : freya_value_void();
    vm->stack_count -= argc;
    if (mutating && !freya_value_is_shared(&receiver) &&
        !freya_vm_receiver_unique(vm, frame, writeback,
                                  receiver)) {
        FreyaValue clone =
            method == FREYA_CORE_COLLECTION_CLEAR
                ? collection_new(receiver.kind)
                : collection_clone_spine(&receiver);
        freya_value_release(receiver);
        receiver = clone;
    }
    switch (method) {
    case FREYA_CORE_MAP_GET: {
        size_t position = collection_find(&receiver, &key);
        result = option_result(
            vm, aux, position != (size_t)-1,
            position == (size_t)-1
                ? freya_value_void()
                : freya_value_retain(
                      collection_entries(&receiver)[position * 2 +
                                                    1]));
        break;
    }
    case FREYA_CORE_MAP_CONTAINS:
    case FREYA_CORE_SET_CONTAINS:
        result = freya_value_boolean(
            collection_find(&receiver, &key) != (size_t)-1);
        break;
    case FREYA_CORE_MAP_INSERT: {
        int existed;
        FreyaValue previous =
            collection_insert(&receiver, key, value, &existed);
        key = freya_value_void();
        value = freya_value_void();
        result = option_result(vm, aux, existed, previous);
        break;
    }
    case FREYA_CORE_MAP_REMOVE: {
        int existed;
        FreyaValue previous =
            collection_remove(&receiver, &key, &existed);
        result = option_result(vm, aux, existed, previous);
        break;
    }
    case FREYA_CORE_SET_ADD: {
        int existed;
        FreyaValue previous = collection_insert(
            &receiver, key, freya_value_void(), &existed);
        key = freya_value_void();
        freya_value_release(previous);
        result = freya_value_boolean(!existed);
        break;
    }
    case FREYA_CORE_SET_REMOVE: {
        int existed;
        FreyaValue previous =
            collection_remove(&receiver, &key, &existed);
        freya_value_release(previous);
        result = freya_value_boolean(existed);
        break;
    }
    case FREYA_CORE_MAP_KEYS:
    case FREYA_CORE_MAP_VALUES:
    case FREYA_CORE_SET_ELEMENTS:
        result = collection_snapshot(
            &receiver, method == FREYA_CORE_MAP_VALUES ? 1 : 0);
        break;
    case FREYA_CORE_MAP_ENTRIES:
        result = collection_entries_snapshot(&receiver);
        break;
    case FREYA_CORE_COLLECTION_IS_EMPTY:
        result =
            freya_value_boolean(collection_count(&receiver) == 0);
        break;
    default: /* FREYA_CORE_COLLECTION_CLEAR */
        collection_clear_in_place(&receiver);
        result = freya_value_void();
        break;
    }
    if (!mutating) {
        freya_value_release(receiver);
        freya_value_release(key);
    } else {
        FreyaValue *target =
            freya_vm_writeback_slot(vm, frame, writeback);
        freya_value_release(key);
        freya_value_release(value);
        if (target == NULL) {
            freya_value_release(receiver);
        } else if (target->kind == receiver.kind &&
                   target->value_aux == receiver.value_aux &&
                   target->array == receiver.array) {
            /* The slot already holds the mutated receiver:
               the writeback store is a no-op and only the
               receiver temporary's ownership ends. When the
               object is already a buffered purple collector
               root, the decrement finishes inline exactly
               as the JIT release inline does - the skipped
               hook only delays a collection trigger. */
            if (receiver.array->refcount > 1 &&
                receiver.array->gc_buffered &&
                receiver.array->gc_color == FREYA_GC_PURPLE) {
                receiver.array->refcount--;
            } else {
                freya_value_release(receiver);
            }
        } else {
            FreyaValue old = *target;
            *target = receiver;
            freya_value_release(old);
        }
    }
    vm->stack[vm->stack_count++] = result;
    return 1;
}
