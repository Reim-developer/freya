#ifndef FREYA_NAME_INDEX_H
#define FREYA_NAME_INDEX_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "core/alloc.h"
#include "freya/core.h"

/* Open-addressing map from a name to a size_t, for the lookup
   tables the checker, compiler, loader, and build validation
   build over declaration lists. Those lists were scanned
   linearly per lookup, so a generated or hostile program with
   tens of thousands of declarations paid quadratic time in
   name resolution alone; an index built once makes each
   lookup expected constant time.

   Keys are borrowed: the caller owns the name strings and
   keeps them alive while the index lives. Values are plain
   size_t payloads (a declaration index, a count, or an index
   plus one where zero must mean absent). Iteration order is
   never exposed, so the per-index hash seed may vary: it is
   mixed from the index address so a crafted name set cannot
   be precomputed to collide in every process.

   Header-only, like core/utf8.h: every user is a C11
   translation unit in this tree and the table is small.

   An index is malloc-owned by default and freed with
   freya_name_index_free. The loader instead builds its
   indexes in the program arena, beside the module tables
   they index, which have the same lifetime and are never
   freed individually; freya_name_index_init_arena selects
   that ownership and free becomes a reset. */
typedef struct {
    const char **keys; /* NULL empty, FREYA_NAME_INDEX_TOMBSTONE deleted */
    size_t *values;
    size_t capacity; /* power of two, 0 when uninitialized */
    size_t count;    /* live entries */
    size_t used;     /* live entries plus tombstones */
    uint64_t seed;
    FreyaArena *arena; /* NULL when malloc-owned */
} FreyaNameIndex;

#define FREYA_NAME_INDEX_TOMBSTONE ((const char *)(uintptr_t)1)

static inline uint64_t freya_name_index_hash(const FreyaNameIndex *index,
                                             const char *name) {
    uint64_t hash = UINT64_C(0xCBF29CE484222325) ^ index->seed;
    const unsigned char *p = (const unsigned char *)name;
    while (*p != '\0') {
        hash ^= (uint64_t)*p++;
        hash *= UINT64_C(0x100000001B3);
    }
    /* splitmix64 finalizer: FNV low bits are weak for names
       that differ only in a numeric suffix, which is exactly
       the generated-program shape this table exists for. */
    hash ^= hash >> 30;
    hash *= UINT64_C(0xBF58476D1CE4E5B9);
    hash ^= hash >> 27;
    hash *= UINT64_C(0x94D049BB133111EB);
    hash ^= hash >> 31;
    return hash;
}

static inline void *freya_name_index_alloc(FreyaNameIndex *index,
                                           size_t size) {
    return index->arena != NULL
               ? freya_arena_alloc(index->arena, size)
               : freya_xmalloc(size);
}

static inline void freya_name_index_init_arena(FreyaNameIndex *index,
                                               size_t expected,
                                               FreyaArena *arena) {
    size_t capacity = 16;
    while (capacity / 2 < expected && capacity <= SIZE_MAX / 2) {
        capacity *= 2;
    }
    index->arena = arena;
    index->keys = (const char **)freya_name_index_alloc(
        index, capacity * sizeof *index->keys);
    memset(index->keys, 0, capacity * sizeof *index->keys);
    index->values = (size_t *)freya_name_index_alloc(
        index, capacity * sizeof *index->values);
    index->capacity = capacity;
    index->count = 0;
    index->used = 0;
    index->seed = (uint64_t)(uintptr_t)index ^
                  ((uint64_t)(uintptr_t)index->keys << 21);
}

static inline void freya_name_index_init(FreyaNameIndex *index,
                                         size_t expected) {
    freya_name_index_init_arena(index, expected, NULL);
}

static inline void freya_name_index_free(FreyaNameIndex *index) {
    if (index->arena == NULL) {
        free(index->keys);
        free(index->values);
    }
    index->keys = NULL;
    index->values = NULL;
    index->capacity = 0;
    index->count = 0;
    index->used = 0;
    index->arena = NULL;
}

/* Slot of name, or of the first reusable slot when absent.
   The table always keeps an empty slot (growth runs at 70%
   used), so the probe terminates. */
static inline size_t freya_name_index_slot(const FreyaNameIndex *index,
                                           const char *name,
                                           int *found_out) {
    size_t mask = index->capacity - 1;
    size_t at = (size_t)freya_name_index_hash(index, name) & mask;
    size_t reusable = SIZE_MAX;
    for (;;) {
        const char *key = index->keys[at];
        if (key == NULL) {
            *found_out = 0;
            return reusable != SIZE_MAX ? reusable : at;
        }
        if (key == FREYA_NAME_INDEX_TOMBSTONE) {
            if (reusable == SIZE_MAX) {
                reusable = at;
            }
        } else if (key == name || strcmp(key, name) == 0) {
            *found_out = 1;
            return at;
        }
        at = (at + 1) & mask;
    }
}

static inline void freya_name_index_grow(FreyaNameIndex *index) {
    FreyaNameIndex grown;
    size_t i;
    freya_name_index_init_arena(&grown, index->capacity,
                                index->arena);
    grown.seed = index->seed;
    for (i = 0; i < index->capacity; i++) {
        const char *key = index->keys[i];
        int found;
        size_t at;
        if (key == NULL || key == FREYA_NAME_INDEX_TOMBSTONE) {
            continue;
        }
        at = freya_name_index_slot(&grown, key, &found);
        grown.keys[at] = key;
        grown.values[at] = index->values[i];
        grown.count++;
        grown.used++;
    }
    freya_name_index_free(index);
    *index = grown;
}

static inline int freya_name_index_get(const FreyaNameIndex *index,
                                       const char *name,
                                       size_t *value_out) {
    int found;
    size_t at;
    if (index->capacity == 0 || name == NULL) {
        return 0;
    }
    at = freya_name_index_slot(index, name, &found);
    if (!found) {
        return 0;
    }
    if (value_out != NULL) {
        *value_out = index->values[at];
    }
    return 1;
}

/* Inserts only when absent, keeping the first value: the
   declaration-index shape, where the first declaration of a
   name is the one resolution finds. Returns 1 when inserted;
   when present, returns 0 and stores the existing value. */
static inline int freya_name_index_put_first(FreyaNameIndex *index,
                                             const char *name,
                                             size_t value,
                                             size_t *existing_out) {
    int found;
    size_t at;
    if ((index->used + 1) * 10 > index->capacity * 7) {
        freya_name_index_grow(index);
    }
    at = freya_name_index_slot(index, name, &found);
    if (found) {
        if (existing_out != NULL) {
            *existing_out = index->values[at];
        }
        return 0;
    }
    if (index->keys[at] == NULL) {
        index->used++;
    }
    index->keys[at] = name;
    index->values[at] = value;
    index->count++;
    return 1;
}

/* Inserts or overwrites, reporting the previous value: the
   scoped-symbol shape, where a shadowing declaration replaces
   the binding and scope exit restores the previous one. */
static inline void freya_name_index_put(FreyaNameIndex *index,
                                        const char *name, size_t value,
                                        size_t *previous_out,
                                        int *had_previous_out) {
    int found;
    size_t at;
    if ((index->used + 1) * 10 > index->capacity * 7) {
        freya_name_index_grow(index);
    }
    at = freya_name_index_slot(index, name, &found);
    if (had_previous_out != NULL) {
        *had_previous_out = found;
    }
    if (found) {
        if (previous_out != NULL) {
            *previous_out = index->values[at];
        }
    } else {
        if (index->keys[at] == NULL) {
            index->used++;
        }
        index->count++;
    }
    index->keys[at] = name;
    index->values[at] = value;
}

static inline void freya_name_index_remove(FreyaNameIndex *index,
                                           const char *name) {
    int found;
    size_t at;
    if (index->capacity == 0) {
        return;
    }
    at = freya_name_index_slot(index, name, &found);
    if (found) {
        index->keys[at] = FREYA_NAME_INDEX_TOMBSTONE;
        index->count--;
    }
}

#endif
