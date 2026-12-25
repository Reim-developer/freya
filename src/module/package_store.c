#define _POSIX_C_SOURCE 200809L
#include "freya/package_store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <windows.h>
#endif

/* Store location, entry naming, and lockfile parsing.
   The tree hash lives in package_hash.c beside this file:
   the loader verifies a store entry against the lock hash
   before reading it, so the hash is part of loading, and
   freya_loader carries the cryptography support dependency
   its SHA-256 needs. */

static int copy_path(char *out, size_t capacity,
                     const char *first, const char *second,
                     const char *third) {
    int wrote;
    if (out == NULL || capacity == 0) {
        return 0;
    }
    if (third != NULL) {
        wrote = snprintf(out, capacity, "%s/%s/%s", first,
                         second, third);
    } else if (second != NULL) {
        wrote = snprintf(out, capacity, "%s/%s", first, second);
    } else {
        wrote = snprintf(out, capacity, "%s", first);
    }
    return wrote >= 0 && (size_t)wrote < capacity;
}

static const char *env_nonempty(const char *name) {
    const char *value = getenv(name);
    return value != NULL && value[0] != '\0' ? value : NULL;
}

int freya_package_store_root(char *out, size_t capacity) {
    const char *override = env_nonempty("FREYA_PACKAGES");
    if (override != NULL) {
        return copy_path(out, capacity, override, NULL, NULL);
    }
#if defined(_WIN32)
    {
        const char *local = env_nonempty("LOCALAPPDATA");
        const char *profile = env_nonempty("USERPROFILE");
        if (local != NULL) {
            return copy_path(out, capacity, local,
                             "FreyaPackages", NULL);
        }
        if (profile != NULL) {
            char base[2048];
            if (!copy_path(base, sizeof base, profile,
                           "AppData/Local", NULL)) {
                return 0;
            }
            return copy_path(out, capacity, base,
                             "FreyaPackages", NULL);
        }
        return 0;
    }
#elif defined(__APPLE__)
    {
        const char *home = env_nonempty("HOME");
        if (home == NULL) {
            return 0;
        }
        return copy_path(out, capacity, home,
                         "Library/Application Support",
                         "FreyaPackages");
    }
#else
    {
        const char *data = env_nonempty("XDG_DATA_HOME");
        const char *home = env_nonempty("HOME");
        if (data != NULL) {
            return copy_path(out, capacity, data,
                             "FreyaPackages", NULL);
        }
        if (home == NULL) {
            return 0;
        }
        return copy_path(out, capacity, home,
                         ".local/share", "FreyaPackages");
    }
#endif
}

/* One path component: non-empty, not "." or "..", and no
   separator or control character. A version may carry
   '+', '-', and dots; a name may carry '-' and '_'; both
   are inert inside one component. */
static int valid_component(const char *text) {
    size_t i;
    if (text == NULL || text[0] == '\0' ||
        strcmp(text, ".") == 0 || strcmp(text, "..") == 0) {
        return 0;
    }
    for (i = 0; text[i] != '\0'; i++) {
        unsigned char c = (unsigned char)text[i];
        if (c < 0x20 || c == 0x7f || c == '/' || c == '\\' ||
            c == '\t') {
            return 0;
        }
    }
    return 1;
}

int freya_package_store_entry(char *out, size_t capacity,
                              const char *name,
                              const char *version) {
    char root[2048];
    char leaf[512];
    int wrote;
    if (!valid_component(name) || !valid_component(version) ||
        strchr(name, '@') != NULL) {
        return 0;
    }
    wrote = snprintf(leaf, sizeof leaf, "%s@%s", name, version);
    if (wrote < 0 || (size_t)wrote >= sizeof leaf) {
        return 0;
    }
    if (!freya_package_store_root(root, sizeof root)) {
        return 0;
    }
    return copy_path(out, capacity, root, leaf, NULL);
}

static char *copy_span(const char *first, size_t length) {
    char *copy = (char *)malloc(length + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, first, length);
    copy[length] = '\0';
    return copy;
}

static int valid_hash(const char *hash) {
    size_t i;
    if (strcmp(hash, "-") == 0) {
        return 1;
    }
    if (strncmp(hash, "sha256:", 7) != 0 ||
        strlen(hash) != 7 + 64) {
        return 0;
    }
    for (i = 7; i < 7 + 64; i++) {
        char c = hash[i];
        if (!((c >= '0' && c <= '9') ||
              (c >= 'a' && c <= 'f'))) {
            return 0;
        }
    }
    return 1;
}

void freya_package_lock_free(FreyaPackageLockEntry *entries,
                             size_t count) {
    size_t i;
    if (entries == NULL) {
        return;
    }
    for (i = 0; i < count; i++) {
        free(entries[i].name);
        free(entries[i].version);
        free(entries[i].source);
        free(entries[i].hash);
    }
    free(entries);
}

int freya_package_lock_read(const char *path,
                            FreyaPackageLockEntry **entries_out,
                            size_t *count_out) {
    FILE *file = fopen(path, "rb");
    FreyaPackageLockEntry *entries = NULL;
    size_t count = 0;
    size_t capacity = 0;
    char line[8192];
    *entries_out = NULL;
    *count_out = 0;
    if (file == NULL) {
        return 0;
    }
    while (fgets(line, sizeof line, file) != NULL) {
        size_t length = strlen(line);
        char *fields[4];
        char *cursor = line;
        int field;
        FreyaPackageLockEntry entry;
        while (length > 0 &&
               (line[length - 1] == '\n' ||
                line[length - 1] == '\r')) {
            line[--length] = '\0';
        }
        if (length == 0 || line[0] == '#') {
            continue;
        }
        if (length >= sizeof line - 1) {
            fclose(file);
            freya_package_lock_free(entries, count);
            return -1;
        }
        for (field = 0; field < 4; field++) {
            char *tab;
            fields[field] = cursor;
            tab = strchr(cursor, '\t');
            if (field < 3) {
                if (tab == NULL) {
                    fclose(file);
                    freya_package_lock_free(entries, count);
                    return -1;
                }
                *tab = '\0';
                cursor = tab + 1;
            } else if (tab != NULL) {
                fclose(file);
                freya_package_lock_free(entries, count);
                return -1;
            }
        }
        if (!valid_component(fields[0]) ||
            strchr(fields[0], '@') != NULL ||
            !valid_component(fields[1]) ||
            fields[2][0] == '\0' || !valid_hash(fields[3]) ||
            freya_package_lock_find(entries, count,
                                    fields[0]) != NULL) {
            fclose(file);
            freya_package_lock_free(entries, count);
            return -1;
        }
        entry.name = copy_span(fields[0], strlen(fields[0]));
        entry.version =
            copy_span(fields[1], strlen(fields[1]));
        entry.source = copy_span(fields[2], strlen(fields[2]));
        entry.hash = copy_span(fields[3], strlen(fields[3]));
        if (entry.name == NULL || entry.version == NULL ||
            entry.source == NULL || entry.hash == NULL) {
            free(entry.name);
            free(entry.version);
            free(entry.source);
            free(entry.hash);
            fclose(file);
            freya_package_lock_free(entries, count);
            return -1;
        }
        if (count == capacity) {
            size_t next = capacity == 0 ? 16 : capacity * 2;
            FreyaPackageLockEntry *grown =
                (FreyaPackageLockEntry *)realloc(
                    entries, next * sizeof *grown);
            if (grown == NULL) {
                free(entry.name);
                free(entry.version);
                free(entry.source);
                free(entry.hash);
                fclose(file);
                freya_package_lock_free(entries, count);
                return -1;
            }
            entries = grown;
            capacity = next;
        }
        entries[count++] = entry;
    }
    if (ferror(file)) {
        fclose(file);
        freya_package_lock_free(entries, count);
        return -1;
    }
    fclose(file);
    *entries_out = entries;
    *count_out = count;
    return 1;
}

const FreyaPackageLockEntry *freya_package_lock_find(
    const FreyaPackageLockEntry *entries, size_t count,
    const char *name) {
    size_t i;
    for (i = 0; i < count; i++) {
        if (strcmp(entries[i].name, name) == 0) {
            return &entries[i];
        }
    }
    return NULL;
}

int freya_package_dir_is_symlink(const char *dir) {
    if (dir == NULL || dir[0] == '\0') return 0;
#if defined(_WIN32)
    {
        DWORD attributes = GetFileAttributesA(dir);
        return attributes != INVALID_FILE_ATTRIBUTES &&
               (attributes & FILE_ATTRIBUTE_REPARSE_POINT) !=
                   0 &&
               (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
#else
    {
        struct stat info;
        return lstat(dir, &info) == 0 &&
               S_ISLNK(info.st_mode);
    }
#endif
}
