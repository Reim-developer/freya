#include "module/loader_internal.h"

#include "core/alloc.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef SRWLOCK CacheLock;
#else
#include <pthread.h>
typedef pthread_mutex_t CacheLock;
#endif

/* Module analysis cache storage: pristine parses keyed by
   canonical path and content, plus the checked-body record.
   See freya/loader.h for the contract. The copy into a load
   arena happens under the lock, so an eviction on another
   thread can never free a parse mid-copy; loads are the
   only writers and analysis is not so parallel that the
   lock is the bottleneck -- parsing was. */

#define CACHE_MAX_ENTRIES 1024
#define CACHE_MAX_SOURCE_BYTES (32u * 1024u * 1024u)
#define CACHE_MAX_CHECKED 8192

typedef struct {
    char *path;
    char *source;
    size_t length;
    uint64_t hash;
    FreyaArena *arena;
    FreyaProgram program;
    uint64_t last_used;
} ParseEntry;

typedef struct {
    char *path;
    uint64_t content_hash;
    uint64_t closure_hash;
    uint64_t options_key;
} CheckedEntry;

struct FreyaModuleCache {
    CacheLock lock;
    ParseEntry *entries;
    size_t entry_count;
    size_t entry_capacity;
    size_t source_bytes;
    CheckedEntry *checked;
    size_t checked_count;
    size_t checked_capacity;
    uint64_t tick;
    size_t parse_hits;
    size_t parse_misses;
    size_t entry_parse_reuses;
};

static void cache_lock(FreyaModuleCache *cache) {
#if defined(_WIN32)
    AcquireSRWLockExclusive(&cache->lock);
#else
    pthread_mutex_lock(&cache->lock);
#endif
}

static void cache_unlock(FreyaModuleCache *cache) {
#if defined(_WIN32)
    ReleaseSRWLockExclusive(&cache->lock);
#else
    pthread_mutex_unlock(&cache->lock);
#endif
}

uint64_t freya_loader_content_hash(const char *source,
                                   size_t length) {
    /* FNV-1a, the same fingerprint family the LSP query
       database uses; the cache compares content byte for
       byte on a hit, so the hash only buckets. */
    uint64_t hash = 1469598103934665603ull;
    size_t i;
    for (i = 0; i < length; i++) {
        hash ^= (unsigned char)source[i];
        hash *= 1099511628211ull;
    }
    hash ^= (uint64_t)length;
    hash *= 1099511628211ull;
    return hash;
}

FreyaModuleCache *freya_module_cache_new(void) {
    FreyaModuleCache *cache =
        (FreyaModuleCache *)freya_xmalloc(sizeof *cache);
    memset(cache, 0, sizeof *cache);
#if defined(_WIN32)
    InitializeSRWLock(&cache->lock);
#else
    pthread_mutex_init(&cache->lock, NULL);
#endif
    return cache;
}

static void parse_entry_clear(ParseEntry *entry) {
    free(entry->path);
    free(entry->source);
    freya_arena_free(entry->arena);
    memset(entry, 0, sizeof *entry);
}

void freya_module_cache_free(FreyaModuleCache *cache) {
    size_t i;
    if (cache == NULL) {
        return;
    }
    for (i = 0; i < cache->entry_count; i++) {
        parse_entry_clear(&cache->entries[i]);
    }
    free(cache->entries);
    for (i = 0; i < cache->checked_count; i++) {
        free(cache->checked[i].path);
    }
    free(cache->checked);
#if !defined(_WIN32)
    pthread_mutex_destroy(&cache->lock);
#endif
    free(cache);
}

void freya_module_cache_stats(const FreyaModuleCache *cache,
                              FreyaModuleCacheStats *stats_out) {
    FreyaModuleCache *mutable_cache =
        (FreyaModuleCache *)cache;
    memset(stats_out, 0, sizeof *stats_out);
    if (cache == NULL) {
        return;
    }
    cache_lock(mutable_cache);
    stats_out->parse_hits = cache->parse_hits;
    stats_out->parse_misses = cache->parse_misses;
    stats_out->entries = cache->entry_count;
    stats_out->checked_entries = cache->checked_count;
    stats_out->entry_parse_reuses = cache->entry_parse_reuses;
    cache_unlock(mutable_cache);
}

void freya_module_cache_note_entry_reuse(
    FreyaModuleCache *cache) {
    if (cache == NULL) {
        return;
    }
    cache_lock(cache);
    cache->entry_parse_reuses++;
    cache_unlock(cache);
}

static ParseEntry *cache_find(FreyaModuleCache *cache,
                              const char *path,
                              const char *source, size_t length,
                              uint64_t hash) {
    size_t i;
    for (i = 0; i < cache->entry_count; i++) {
        ParseEntry *entry = &cache->entries[i];
        if (entry->hash == hash && entry->length == length &&
            strcmp(entry->path, path) == 0 &&
            memcmp(entry->source, source, length) == 0) {
            return entry;
        }
    }
    return NULL;
}

int freya_module_cache_lookup(FreyaModuleCache *cache,
                              FreyaArena *arena,
                              const char *path,
                              const char *source, size_t length,
                              uint64_t hash,
                              FreyaProgram *program_out) {
    ParseEntry *entry;
    cache_lock(cache);
    entry = cache_find(cache, path, source, length, hash);
    if (entry == NULL) {
        cache->parse_misses++;
        cache_unlock(cache);
        return 0;
    }
    entry->last_used = ++cache->tick;
    cache->parse_hits++;
    *program_out =
        freya_loader_copy_program(arena, &entry->program);
    cache_unlock(cache);
    return 1;
}

static void cache_evict(FreyaModuleCache *cache) {
    while (cache->entry_count > CACHE_MAX_ENTRIES ||
           cache->source_bytes > CACHE_MAX_SOURCE_BYTES) {
        size_t i;
        size_t oldest = 0;
        for (i = 1; i < cache->entry_count; i++) {
            if (cache->entries[i].last_used <
                cache->entries[oldest].last_used) {
                oldest = i;
            }
        }
        cache->source_bytes -= cache->entries[oldest].length;
        parse_entry_clear(&cache->entries[oldest]);
        cache->entry_count--;
        cache->entries[oldest] =
            cache->entries[cache->entry_count];
    }
}

void freya_module_cache_store(FreyaModuleCache *cache,
                              const char *path,
                              const char *source, size_t length,
                              uint64_t hash,
                              const FreyaProgram *program) {
    ParseEntry entry;
    if (length > CACHE_MAX_SOURCE_BYTES) {
        return;
    }
    /* Copy before taking the lock: the source program lives
       in the caller's load arena, which no other thread
       touches, and the copy is the slow part. */
    memset(&entry, 0, sizeof entry);
    entry.arena = freya_arena_new();
    entry.program =
        freya_loader_copy_program(entry.arena, program);
    entry.path = (char *)freya_xmalloc(strlen(path) + 1);
    strcpy(entry.path, path);
    entry.source = (char *)freya_xmalloc(length + 1);
    memcpy(entry.source, source, length);
    entry.source[length] = '\0';
    entry.length = length;
    entry.hash = hash;
    cache_lock(cache);
    if (cache_find(cache, path, source, length, hash) !=
        NULL) {
        /* Another load stored the same content first. */
        cache_unlock(cache);
        parse_entry_clear(&entry);
        return;
    }
    if (cache->entry_count == cache->entry_capacity) {
        size_t capacity = cache->entry_capacity == 0
                              ? 64
                              : cache->entry_capacity * 2;
        cache->entries = (ParseEntry *)freya_xrealloc(
            cache->entries, capacity * sizeof *cache->entries);
        cache->entry_capacity = capacity;
    }
    entry.last_used = ++cache->tick;
    cache->entries[cache->entry_count++] = entry;
    cache->source_bytes += length;
    cache_evict(cache);
    cache_unlock(cache);
}

int freya_module_cache_body_checked(
    const FreyaModuleCache *cache, const FreyaLoadedFile *file,
    uint64_t options_key) {
    FreyaModuleCache *mutable_cache =
        (FreyaModuleCache *)cache;
    size_t i;
    int found = 0;
    if (cache == NULL || file == NULL ||
        file->in_entry_module) {
        return 0;
    }
    cache_lock(mutable_cache);
    for (i = 0; i < cache->checked_count; i++) {
        const CheckedEntry *entry = &cache->checked[i];
        if (entry->content_hash == file->content_hash &&
            entry->closure_hash == file->closure_hash &&
            entry->options_key == options_key &&
            strcmp(entry->path, file->path) == 0) {
            found = 1;
            break;
        }
    }
    cache_unlock(mutable_cache);
    return found;
}

void freya_module_cache_record_checked(
    FreyaModuleCache *cache, const FreyaLoadedFile *file,
    uint64_t options_key) {
    size_t i;
    if (cache == NULL || file == NULL ||
        file->in_entry_module) {
        return;
    }
    cache_lock(cache);
    for (i = 0; i < cache->checked_count; i++) {
        CheckedEntry *entry = &cache->checked[i];
        if (entry->content_hash == file->content_hash &&
            entry->closure_hash == file->closure_hash &&
            entry->options_key == options_key &&
            strcmp(entry->path, file->path) == 0) {
            cache_unlock(cache);
            return;
        }
    }
    if (cache->checked_count >= CACHE_MAX_CHECKED) {
        /* The record is an optimization; dropping it whole
           only costs rechecking bodies, never correctness. */
        for (i = 0; i < cache->checked_count; i++) {
            free(cache->checked[i].path);
        }
        cache->checked_count = 0;
    }
    if (cache->checked_count == cache->checked_capacity) {
        size_t capacity = cache->checked_capacity == 0
                              ? 64
                              : cache->checked_capacity * 2;
        cache->checked = (CheckedEntry *)freya_xrealloc(
            cache->checked, capacity * sizeof *cache->checked);
        cache->checked_capacity = capacity;
    }
    {
        CheckedEntry *entry =
            &cache->checked[cache->checked_count++];
        entry->path =
            (char *)freya_xmalloc(strlen(file->path) + 1);
        strcpy(entry->path, file->path);
        entry->content_hash = file->content_hash;
        entry->closure_hash = file->closure_hash;
        entry->options_key = options_key;
    }
    cache_unlock(cache);
}
