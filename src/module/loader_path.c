#include "module/loader_internal.h"
#include "core/util.h"

#include <sys/stat.h>

/* MSVC sys/stat.h has no S_ISREG; its _S_IFMT/_S_IFREG
   pair is the same test. */
#if !defined(S_ISREG) && defined(_S_IFMT)
#define S_ISREG(mode) (((mode) & _S_IFMT) == _S_IFREG)
#endif
#if !defined(_WIN32)
#include <dirent.h>
#endif

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <stdint.h>
#elif defined(__linux__)
#include <limits.h>
#include <unistd.h>
#elif defined(__FreeBSD__)
#include <sys/sysctl.h>
#include <sys/types.h>
#endif

/* Module file resolution: declared files, typed companions,
   and the standard library search. */

char *freya_loader_read_file(const char *path, size_t *length) {
    struct stat info;
    FILE *file;
    long size;
    char *buffer;
    /* Only a regular file is readable source. A directory
       fopen succeeds on POSIX and ftell then reports a
       size near LONG_MAX, so sizing a buffer from it asks
       the allocator for exabytes - an abort under ASan,
       not a clean cannot-read. Reject non-regular paths
       before opening. */
    if (stat(path, &info) != 0 || !S_ISREG(info.st_mode)) {
        return NULL;
    }
    file = fopen(path, "rb");
    if (file == NULL) {
        return NULL;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return NULL;
    }
    size = ftell(file);
    if (size < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }
    buffer = (char *)malloc((size_t)size + 1);
    if (buffer == NULL) {
        fclose(file);
        return NULL;
    }
    if (size > 0 && fread(buffer, 1, (size_t)size, file) != (size_t)size) {
        free(buffer);
        fclose(file);
        return NULL;
    }
    fclose(file);
    buffer[size] = '\0';
    *length = (size_t)size;
    return buffer;
}

void freya_loader_diag(Loader *loader, const char *file, FreyaSpan span,
                       FreyaDiagCode code, const char *message) {
    loader->diags->current_file = file;
    freya_diag_add(loader->arena, loader->diags, span, code, "%s",
                   message);
    loader->diags->current_file = NULL;
    loader->failed = 1;
}

/* The removed alias.name module access, diagnosed where the
   loader knows the qualifier is an import alias. */
void freya_loader_diag_module_dot(Loader *loader, const char *file,
                                   FreyaSpan span, const char *alias,
                                   const char *name) {
    char help[192];
    snprintf(help, sizeof help, "write '%s::%s'", alias, name);
    loader->diags->current_file = file;
    freya_diag_add_ex(loader->arena, loader->diags, span,
        FREYA_DIAG_PARSE_MODULE_ACCESS,
                      "module access uses '::'", help,
                      "module access uses '::', not '.': "
                      "'%s.%s' is not valid",
                      alias, name);
    loader->diags->current_file = NULL;
    loader->failed = 1;
}

void freya_loader_diag_module_member(Loader *loader,
                                     const char *file,
                                     FreyaSpan span,
                                     const char *alias,
                                     const char *kind,
                                     const char *member,
                                     int exists_but_private) {
    char help[320];
    loader->diags->current_file = file;
    if (exists_but_private) {
        snprintf(help, sizeof help,
                 "declare '%s' public in module '%s', or access "
                 "it from inside that module",
                 member, alias);
        freya_diag_add_ex(loader->arena, loader->diags, span,
                          FREYA_DIAG_PRIVACY_PRIVATE,
                          "private member", help,
                          "%s '%s' is private in module '%s'",
                          kind, member, alias);
    } else {
        snprintf(help, sizeof help,
                 "check the spelling against the public "
                 "declarations of module '%s'",
                 alias);
        freya_diag_add_ex(loader->arena, loader->diags, span,
                          FREYA_DIAG_MODULE_NO_EXPORT,
                          "no such declaration in this module",
                          help, "module '%s' has no %s '%s'",
                          alias, kind, member);
    }
    loader->diags->current_file = NULL;
    loader->failed = 1;
}

static int is_separator(char c) {
    return c == '/'
#if defined(_WIN32)
           || c == '\\'
#endif
        ;
}

static const char *find_separator(const char *text) {
#if defined(_WIN32)
    return strpbrk(text, "/\\");
#else
    return strchr(text, '/');
#endif
}

const char *freya_loader_find_last_separator(const char *text) {
    const char *slash = strrchr(text, '/');
#if defined(_WIN32)
    const char *backslash = strrchr(text, '\\');
    if (backslash != NULL && (slash == NULL || backslash > slash)) {
        return backslash;
    }
#endif
    return slash;
}

/* Exact-size arena string of first[0..first_length), an optional
   separator character (0 for none), and second, NUL-terminated.
   The total length is overflow-checked before allocation; an
   impossible length is out of memory, like allocation failure. */
char *freya_loader_arena_join(Loader *loader, const char *first,
                        size_t first_length, char separator,
                        const char *second, size_t second_length) {
    size_t extra = (separator != '\0' ? 1 : 0) + 1;
    char *joined;
    char *at;
    if (first_length > SIZE_MAX - extra ||
        second_length > SIZE_MAX - extra - first_length) {
        freya_oom();
    }
    joined = (char *)freya_arena_alloc(
        loader->arena, first_length + second_length + extra);
    at = joined;
    memcpy(at, first, first_length);
    at += first_length;
    if (separator != '\0') {
        *at++ = separator;
    }
    memcpy(at, second, second_length);
    at += second_length;
    *at = '\0';
    return joined;
}

/* Lexically normalizes a path: removes "." components and resolves
   ".." against preceding components where possible. Backslash is a
   separator on Windows only; elsewhere it is a filename character.
   The normalized form always uses '/'. */
const char *freya_loader_normalize_path(Loader *loader, const char *path) {
    FreyaVec parts;
    const char *cursor = path;
    size_t i;
    size_t total;
    /* A leading separator is a root ("/", or "\" on Windows);
       two are a UNC root ("\\server\share\..." on Windows,
       whose server and share components ".." must not pop). */
    size_t prefix = is_separator(path[0]) ? 1 : 0;
    size_t floor;
    int absolute;
    char *buffer;
    char *at;
    if (prefix == 1 && is_separator(path[1])) {
        prefix = 2;
    }
    floor = prefix == 2 ? 2 : 0;
    absolute = prefix > 0;
#if defined(_WIN32)
    /* A drive root ("C:/...") is absolute too, and ".."
       must not pop the drive component. It emits no leading
       slash: the drive is the first component. */
    if (prefix == 0 && path[0] != '\0' && path[1] == ':' &&
        is_separator(path[2])) {
        absolute = 1;
        floor = 1;
    }
#endif
    freya_vec_init(&parts, sizeof(const char *));
    while (*cursor != '\0') {
        const char *slash = find_separator(cursor);
        size_t length =
            slash == NULL ? strlen(cursor) : (size_t)(slash - cursor);
        if (length == 0 || (length == 1 && cursor[0] == '.')) {
            /* skip */
        } else if (length == 2 && cursor[0] == '.' && cursor[1] == '.') {
            if (parts.count > floor &&
                strcmp(*(const char **)freya_vec_get(&parts,
                                                     parts.count - 1),
                       "..") != 0) {
                parts.count--;
            } else if (!absolute) {
                const char *part = "..";
                FREYA_VEC_PUSH(loader->arena, &parts, const char *, part);
            }
            /* An absolute path clamps at its root: "/../x"
               is "/x", never "/../x". */
        } else {
            const char *part =
                freya_arena_strndup(loader->arena, cursor, length);
            FREYA_VEC_PUSH(loader->arena, &parts, const char *, part);
        }
        if (slash == NULL) {
            break;
        }
        cursor = slash + 1;
    }
    /* Exact-size assembly: optional leading slash, the parts
       joined by slashes, or "." when nothing remains. Part
       lengths come from the input path, so the total cannot
       exceed its length plus two; the sum is checked anyway. */
    total = prefix;
    for (i = 0; i < parts.count; i++) {
        const char *part = *(const char **)freya_vec_get(&parts, i);
        size_t length = strlen(part) + (i > 0 ? 1 : 0);
        if (length > SIZE_MAX - 1 - total) {
            freya_oom();
        }
        total += length;
    }
    if (total == 0) {
        total = 1; /* "." */
    }
    buffer = (char *)freya_arena_alloc(loader->arena, total + 1);
    at = buffer;
    for (i = 0; i < prefix; i++) {
        *at++ = '/';
    }
    for (i = 0; i < parts.count; i++) {
        const char *part = *(const char **)freya_vec_get(&parts, i);
        size_t length = strlen(part);
        if (i > 0) {
            *at++ = '/';
        }
        memcpy(at, part, length);
        at += length;
    }
    if (at == buffer) {
        *at++ = '.';
    }
    *at = '\0';
    return buffer;
}

/* Standard library modules written in Freya live in a std/
   directory and are imported from the builtin std crate
   (FROM std IMPORT strings). The search
   order is documented at freya_loader_resolve_std_path
   below: $FREYA_STD, the Bazel runfiles tree, the executable
   directory and its ancestors (std/ and share/freya/std/ at
   each level, covering both the MSI install folder and the
   bin/ archive layout), the runfiles manifest, then ./std.
   The first candidate that exists wins; when none exists
   the import is an error naming every root searched, never
   a silent relative-file fallback. A non-empty FREYA_STD
   replaces the whole search: it is the only root probed,
   so an explicit value that does not hold the module is
   an error naming FREYA_STD, never a fallback to the
   installed library that would mask the misconfiguration. */
int freya_loader_file_exists(const char *path) {
    /* Readability, not mere existence: a module file the
       process cannot open is not a module it can load. */
    return freya_file_is_readable(path);
}

int freya_loader_source_exists(Loader *loader, const char *path) {
    if (loader->overlay != NULL && loader->overlay->read != NULL) {
        size_t length = 0;
        if (loader->overlay->read(loader->overlay->context, path,
                                  &length) != NULL) {
            return 1;
        }
    }
    return freya_loader_file_exists(path);
}

char *freya_loader_read_source(Loader *loader, const char *path,
                               size_t *length) {
    if (loader->overlay != NULL && loader->overlay->read != NULL) {
        size_t overlay_length = 0;
        const char *text = loader->overlay->read(
            loader->overlay->context, path, &overlay_length);
        if (text != NULL) {
            char *copy = (char *)malloc(overlay_length + 1);
            if (copy == NULL) {
                return NULL;
            }
            memcpy(copy, text, overlay_length);
            copy[overlay_length] = '\0';
            *length = overlay_length;
            return copy;
        }
    }
    return freya_loader_read_file(path, length);
}

const char *freya_loader_join_path(Loader *loader, const char *base,
                             const char *rest) {
    size_t base_length = strlen(base);
    char separator =
        base_length > 0 && !is_separator(base[base_length - 1])
            ? '/'
            : '\0';
    return freya_loader_normalize_path(
        loader, freya_loader_arena_join(loader, base, base_length, separator,
                           rest, strlen(rest)));
}


/* Module resolution. An import names a crate module, and the
   declaration names its file: FROM std IMPORT strings
   reads strings.frey in a std root, and a declared crate
   node reads exactly the file build.frey names for it, so
   mod.frey is a module only as an explicitly declared crate
   root. The one companion form is the typed surface beside
   the implementation:

     <base>.frey         Freya implementation
     <base>.typed.frey   typed surface for native hot paths

   A name defined in both merged files is an error naming
   both files; the typed companion adds declarations, never
   overrides. */
static const char *with_suffix(Loader *loader, const char *base,
                               const char *suffix) {
    return freya_loader_arena_join(loader, base, strlen(base), '\0', suffix,
                      strlen(suffix));
}

/* Probes one declared base path. Returns 1 when the module
   file exists there, 0 when it does not. */
int freya_loader_probe_module(Loader *loader, const char *base,
                        ModuleFiles *files) {
    const char *plain = with_suffix(loader, base, ".frey");
    const char *typed = with_suffix(loader, base, ".typed.frey");
    int have_plain = freya_loader_source_exists(loader, plain);
    int have_typed = freya_loader_source_exists(loader, typed);
    files->primary = NULL;
    files->companion = NULL;
    if (!have_plain && !have_typed) {
        return 0;
    }
    files->primary = have_plain ? plain : typed;
    files->companion = have_plain && have_typed ? typed : NULL;
    return 1;
}

/* Strips a written .frey or .typed.frey extension, returning
   the module base path, or NULL when the path cannot name a
   module: empty, a trailing separator, or a final component
   carrying some other extension. */
const char *freya_loader_import_base(Loader *loader, const char *path) {
    size_t length = strlen(path);
    const char *slash;
    const char *component;
    if (length == 0 || is_separator(path[length - 1])) {
        return NULL;
    }
    if (length > 11 &&
        strcmp(path + length - 11, ".typed.frey") == 0) {
        length -= 11;
    } else if (length > 5 &&
               strcmp(path + length - 5, ".frey") == 0) {
        length -= 5;
    }
    slash = freya_loader_find_last_separator(path);
    component = slash == NULL ? path : slash + 1;
    if ((size_t)(component - path) >= length ||
        memchr(component, '.',
               length - (size_t)(component - path)) != NULL) {
        return NULL;
    }
    return freya_arena_strndup(loader->arena, path, length);
}

/* Directory containing the running executable, or NULL when the
   platform cannot report it. */
static const char *executable_dir(Loader *loader) {
    char buffer[4096];
    const char *slash;
#if defined(_WIN32)
    DWORD length = GetModuleFileNameA(NULL, buffer, sizeof buffer);
    if (length == 0 || length >= sizeof buffer) {
        return NULL;
    }
#elif defined(__APPLE__)
    uint32_t size = sizeof buffer;
    if (_NSGetExecutablePath(buffer, &size) != 0) {
        return NULL;
    }
#elif defined(__linux__)
    ssize_t length = readlink("/proc/self/exe", buffer,
                              sizeof buffer - 1);
    if (length < 0 || (size_t)length >= sizeof buffer - 1) {
        return NULL;
    }
    buffer[length] = '\0';
#elif defined(__FreeBSD__)
    /* No /proc/self/exe: the kernel reports the running
       executable through sysctl. */
    size_t size = sizeof buffer;
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1};
    if (sysctl(mib, 4, buffer, &size, NULL, 0) != 0 ||
        size == 0 || size > sizeof buffer) {
        return NULL;
    }
    buffer[sizeof buffer - 1] = '\0';
#else
    (void)buffer;
    return NULL;
#endif
    slash = freya_loader_find_last_separator(buffer);
    if (slash == NULL || slash == buffer) {
        return slash == buffer ? "/" : NULL;
    }
    return freya_arena_strndup(loader->arena, buffer,
                               (size_t)(slash - buffer));
}

/* Windows Bazel runfiles are manifest-only: declared data files
   are not materialized under the runfiles tree, and the manifest
   beside it maps each logical path to its real location. Look
   the std module up there before giving up. */
/* One manifest entry: the real path for a logical std file
   name, or NULL. */
static const char *manifest_lookup(Loader *loader,
                                   const char *manifest_path,
                                   const char *name) {
    static const char *const roots[] = {"_main/std/", "freya/std/",
                                        "std/"};
    char line[4096];
    FILE *manifest = fopen(manifest_path, "rb");
    size_t i;
    if (manifest == NULL) {
        return NULL;
    }
    while (fgets(line, sizeof line, manifest) != NULL) {
        for (i = 0; i < sizeof roots / sizeof roots[0]; i++) {
            size_t root_length = strlen(roots[i]);
            size_t name_length = strlen(name);
            if (strncmp(line, roots[i], root_length) == 0 &&
                strncmp(line + root_length, name, name_length) == 0 &&
                line[root_length + name_length] == ' ') {
                char *real = line + root_length + name_length + 1;
                size_t length = strlen(real);
                while (length > 0 &&
                       (real[length - 1] == '\n' ||
                        real[length - 1] == '\r')) {
                    real[--length] = '\0';
                }
                if (freya_loader_file_exists(real)) {
                    const char *candidate =
                        freya_arena_strdup(loader->arena, real);
                    fclose(manifest);
                    return candidate;
                }
            }
        }
    }
    fclose(manifest);
    return NULL;
}

static int resolve_std_from_manifest(Loader *loader,
                                     const char *manifest_path,
                                     const char *rest,
                                     ModuleFiles *files) {
    const char *plain =
        manifest_lookup(loader, manifest_path,
                        with_suffix(loader, rest, ".frey"));
    const char *typed =
        manifest_lookup(loader, manifest_path,
                        with_suffix(loader, rest, ".typed.frey"));
    files->primary = NULL;
    files->companion = NULL;
    if (plain == NULL && typed == NULL) {
        return 0;
    }
    files->primary = plain != NULL ? plain : typed;
    files->companion = plain != NULL && typed != NULL ? typed : NULL;
    return 1;
}

const char *freya_loader_std_env_note(void) {
    const char *env_dir = getenv("FREYA_STD");
    if (env_dir == NULL) {
        return "FREYA_STD is not set";
    }
    if (env_dir[0] == '\0') {
        return "FREYA_STD is empty and was treated as unset";
    }
    return "";
}

static int std_dir_exists(const char *path) {
#if defined(_WIN32)
    DWORD attrs = GetFileAttributesA(path);
    return attrs != INVALID_FILE_ATTRIBUTES &&
           (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat info;
    return stat(path, &info) == 0 && S_ISDIR(info.st_mode);
#endif
}

/* A searched root as the diagnostic may show it: the
   Bazel cache hash component (and any long hex path
   component, the same class of build-internal identifier)
   is masked, because it names the build cache, not
   anything the user can act on, and it was leaking into
   every missing-std error. The rest of the root stays, so
   the install layout searched is still recognizable. */
static const char *redact_std_root(Loader *loader,
                                   const char *root) {
    size_t length = strlen(root);
    char *buffer = (char *)freya_arena_alloc(loader->arena,
                                             length + 1);
    size_t read_at = 0;
    size_t write_at = 0;
    int mask_next = 0;
    while (read_at <= length) {
        size_t component_start = read_at;
        size_t component_length;
        int hex = 1;
        size_t i;
        while (read_at < length && root[read_at] != '/' &&
               root[read_at] != '\\') {
            read_at++;
        }
        component_length = read_at - component_start;
        if (component_length < 24) {
            hex = 0;
        }
        for (i = 0; hex && i < component_length; i++) {
            char c = root[component_start + i];
            if (!((c >= '0' && c <= '9') ||
                  (c >= 'a' && c <= 'f') ||
                  (c >= 'A' && c <= 'F'))) {
                hex = 0;
            }
        }
        if (mask_next || hex) {
            memcpy(buffer + write_at, "<...>", 5);
            write_at += 5;
        } else {
            memcpy(buffer + write_at, root + component_start,
                   component_length);
            write_at += component_length;
        }
        mask_next = component_length == 11 &&
                    memcmp(root + component_start, "_bazel_root",
                           11) == 0;
        if (read_at >= length) {
            break;
        }
        buffer[write_at++] = root[read_at++];
    }
    buffer[write_at] = '\0';
    return buffer;
}

static void note_existing_root(Loader *loader,
                               FreyaStdSearch *search,
                               const char *root) {
    if (search != NULL && search->existing_root == NULL &&
        root != NULL && std_dir_exists(root)) {
        search->existing_root = root;
        search->existing_root_display =
            redact_std_root(loader, root);
    }
}

/* One probed std root, recorded for the not-found diagnostic
   so it names the exact paths searched, in order. The
   first root that exists as a directory is remembered
   separately: its existence is what separates an unknown
   module (a typo) from a broken install (no std tree). */
static int probe_std_root(Loader *loader, FreyaVec *searched,
                          FreyaStdSearch *search,
                          const char *root, const char *rest,
                          ModuleFiles *files) {
    const char *normalized =
        freya_loader_normalize_path(loader, root);
    FREYA_VEC_PUSH(loader->arena, searched, const char *,
                   normalized);
    note_existing_root(loader, search, normalized);
    return freya_loader_probe_module(
        loader, freya_loader_join_path(loader, normalized, rest),
        files);
}

/* The searched roots as a note block: a header naming the
   files looked for, then one redacted root per line. The
   headline stays short; this detail belongs in the note,
   not in a kilobyte one-liner. */
static const char *build_searched_note(Loader *loader,
                                       FreyaVec *searched,
                                       const char *rest) {
    const char *env_note = freya_loader_std_env_note();
    char header[512];
    size_t total;
    size_t i;
    char *buffer;
    char *at;
    snprintf(header, sizeof header,
             "searched for '%s.frey' and '%s.typed.frey' in:",
             rest, rest);
    total = strlen(header) + 1;
    for (i = 0; i < searched->count; i++) {
        const char *root = redact_std_root(
            loader, *(const char **)freya_vec_get(searched, i));
        /* Store the redacted form back: the raw roots are
           not needed once the note is built. */
        *(const char **)freya_vec_get(searched, i) = root;
        total += strlen(root) + 3;
    }
    if (env_note[0] != '\0') {
        total += strlen(env_note) + 1;
    }
    buffer = (char *)freya_arena_alloc(loader->arena, total + 1);
    at = buffer;
    at += sprintf(at, "%s", header);
    for (i = 0; i < searched->count; i++) {
        const char *root =
            *(const char **)freya_vec_get(searched, i);
        at += sprintf(at, "\n  %s", root);
    }
    if (env_note[0] != '\0') {
        at += sprintf(at, "\n%s", env_note);
    }
    *at = '\0';
    return buffer;
}

static int compare_names(const void *a, const void *b) {
    return strcmp(*(const char *const *)a,
                  *(const char *const *)b);
}

/* The closest module name in an existing std root, for a
   typo'd import: same bound as checker suggestions (the
   distance must be under min(length, 3) and nonzero, so a
   suggestion always differs from what was written). */
static const char *std_module_suggestion(Loader *loader,
                                         const char *root,
                                         const char *rest) {
    char wanted[128];
    size_t wanted_length = strcspn(rest, "/");
    size_t threshold;
    size_t best_distance;
    const char *best = NULL;
    FreyaVec names;
    size_t i;
    if (wanted_length == 0 || wanted_length >= sizeof wanted) {
        return NULL;
    }
    memcpy(wanted, rest, wanted_length);
    wanted[wanted_length] = '\0';
    threshold = wanted_length < 3 ? wanted_length : 3;
    best_distance = threshold;
    freya_vec_init(&names, sizeof(const char *));
#if defined(_WIN32)
    {
        char pattern[4096];
        WIN32_FIND_DATAA data;
        HANDLE handle;
        snprintf(pattern, sizeof pattern, "%s/*.frey", root);
        handle = FindFirstFileA(pattern, &data);
        if (handle != INVALID_HANDLE_VALUE) {
            do {
                const char *name = freya_arena_strdup(
                    loader->arena, data.cFileName);
                FREYA_VEC_PUSH(loader->arena, &names,
                               const char *, name);
            } while (FindNextFileA(handle, &data));
            FindClose(handle);
        }
    }
#else
    {
        DIR *dir = opendir(root);
        struct dirent *entry;
        if (dir != NULL) {
            while ((entry = readdir(dir)) != NULL) {
                const char *name = freya_arena_strdup(
                    loader->arena, entry->d_name);
                FREYA_VEC_PUSH(loader->arena, &names,
                               const char *, name);
            }
            closedir(dir);
        }
    }
#endif
    if (names.count > 1) {
        qsort(names.items, names.count, sizeof(const char *),
              compare_names);
    }
    for (i = 0; i < names.count; i++) {
        const char *file =
            *(const char **)freya_vec_get(&names, i);
        size_t length = strlen(file);
        size_t stem;
        char candidate[128];
        size_t distance;
        if (length > 11 &&
            strcmp(file + length - 11, ".typed.frey") == 0) {
            stem = length - 11;
        } else if (length > 5 &&
                   strcmp(file + length - 5, ".frey") == 0) {
            stem = length - 5;
        } else {
            continue;
        }
        if (stem == 0 || stem >= sizeof candidate ||
            memchr(file, '.', stem) != NULL) {
            continue;
        }
        memcpy(candidate, file, stem);
        candidate[stem] = '\0';
        if (strcmp(candidate, wanted) == 0) {
            continue; /* never suggest what was written */
        }
        distance = freya_edit_distance_below(
            wanted, wanted_length, candidate, best_distance);
        if (distance > 0 && distance < best_distance) {
            best_distance = distance;
            best = freya_arena_strdup(loader->arena, candidate);
        }
    }
    return best;
}

/* The directory holding std files named by a runfiles
   manifest, or NULL: a manifest that maps std modules
   proves a std tree exists even when the requested module
   is a typo, so the diagnostic must not call the install
   broken. */
static const char *manifest_std_root(Loader *loader,
                                     const char *manifest_path) {
    static const char *const roots[] = {"_main/std/", "freya/std/",
                                        "std/"};
    char line[4096];
    FILE *manifest = fopen(manifest_path, "rb");
    if (manifest == NULL) {
        return NULL;
    }
    while (fgets(line, sizeof line, manifest) != NULL) {
        size_t i;
        for (i = 0; i < sizeof roots / sizeof roots[0]; i++) {
            size_t root_length = strlen(roots[i]);
            char *space;
            char *real;
            size_t length;
            const char *slash;
            if (strncmp(line, roots[i], root_length) != 0) {
                continue;
            }
            space = strchr(line + root_length, ' ');
            if (space == NULL) {
                continue;
            }
            real = space + 1;
            length = strlen(real);
            while (length > 0 &&
                   (real[length - 1] == '\n' ||
                    real[length - 1] == '\r')) {
                real[--length] = '\0';
            }
            if (!freya_loader_file_exists(real)) {
                continue;
            }
            slash = freya_loader_find_last_separator(real);
            fclose(manifest);
            if (slash == NULL) {
                return NULL;
            }
            return freya_arena_strndup(
                loader->arena, real, (size_t)(slash - real));
        }
    }
    fclose(manifest);
    return NULL;
}

/* Parent of a normalized directory, or NULL at its root.
   "C:/Freya" has no parent here: the drive root's own std
   layouts are probed as the ancestor "C:" would name them
   relative to the drive's working directory, never the
   install root. */
static const char *parent_dir(Loader *loader, const char *dir) {
    const char *slash = strrchr(dir, '/');
    if (slash == NULL || slash == dir) {
        return NULL;
    }
#if defined(_WIN32)
    if (slash == dir + 2 && dir[1] == ':') {
        return NULL;
    }
#endif
    return freya_arena_strndup(loader->arena, dir,
                               (size_t)(slash - dir));
}

/* The FREYA_STD value as a diagnostic may show it: as
   written, except control characters become '?', so a
   value carrying a newline cannot forge extra diagnostic
   or doctor lines. */
static const char *explicit_root_display(Loader *loader,
                                         const char *value) {
    size_t length = strlen(value);
    size_t i;
    char *buffer =
        (char *)freya_arena_alloc(loader->arena, length + 1);
    for (i = 0; i < length; i++) {
        unsigned char c = (unsigned char)value[i];
        buffer[i] = c < 0x20 || c == 0x7f ? '?' : (char)c;
    }
    buffer[length] = '\0';
    return buffer;
}

/* Resolves a std module name (the part after the std crate
   segment) against the std roots in order. The first root
   holding the module wins whole: the Freya file and its
   typed companion always come from one root, never merged
   across roots. Returns 1 when found; *search_out (when
   non-NULL) receives what the search saw (existing root,
   redacted searched note, typo suggestion), for the
   not-found diagnostic and doctor.

   Root order:
   1. $FREYA_STD, when set and non-empty, is the only root
      searched: an explicit override that does not hold
      the module fails fast naming FREYA_STD instead of
      falling back to a later root. An empty value is
      treated as unset: shells and CI matrices routinely
      export FREYA_STD= to mean "no override", and an empty
      root would probe the working directory instead.
   2. The Bazel runfiles tree ($RUNFILES_DIR under `bazel
      run`, $TEST_SRCDIR under `bazel test`).
   3. The executable directory and its ancestors (three
      levels up), each probed for std/ then
      share/freya/std/. The layouts this covers:
        <root>/freya.exe + <root>/share/freya/std
          (the Windows MSI: the exe and libfreya.dll sit in
          the install folder itself, not in a bin/ below it)
        <root>/bin/freya + <root>/share/freya/std
          (the distribution archive and the Linux, macOS,
          and Homebrew installs)
        <checkout>/std with the binary below the checkout
          (a source build), and deeper bin/<arch>/ nesting.
      The executable is the thin launcher on Windows, so
      GetModuleFileName(NULL) names freya.exe, never
      libfreya.dll: discovery is relative to the exe the
      user ran, wherever the DLL beside it loaded from.
   4. <exe-dir>/freya.runfiles/{_main,freya}/std (bazel-bin/
      invoked directly), then the runfiles manifest.
   5. ./std relative to the working directory. */
int freya_loader_resolve_std_path(Loader *loader, const char *rest,
                                  ModuleFiles *files,
                                  FreyaStdSearch *search_out) {
    const char *env_dir = getenv("FREYA_STD");
    const char *exe_dir;
    FreyaVec searched;
    int found = 0;
    /* Bazel runfiles: `bazel run` sets RUNFILES_DIR to the
       binary's runfiles tree and `bazel test` sets TEST_SRCDIR
       and TEST_WORKSPACE; the std/ files sit under the main
       repository directory ("_main" with Bzlmod, the workspace
       name in older layouts) in both. */
    static const char *const runfiles_env[] = {
        "RUNFILES_DIR",
        "TEST_SRCDIR",
    };
    static const char *const runfiles_roots[] = {
        "_main/std",
        "freya/std",
    };
    static const char *const ancestor_suffixes[] = {
        "std",
        "share/freya/std",
    };
    static const char *const runfiles_suffixes[] = {
        "freya.runfiles/_main/std",
        "freya.runfiles/freya/std",
    };
    size_t i;
    size_t j;
    files->primary = NULL;
    files->companion = NULL;
    if (search_out != NULL) {
        memset(search_out, 0, sizeof *search_out);
    }
    freya_vec_init(&searched, sizeof(const char *));
    if (env_dir != NULL && env_dir[0] != '\0') {
        /* Explicit override: this root alone decides. A
           miss here is the error, however healthy the
           installed library behind it is. */
        if (search_out != NULL) {
            search_out->explicit_env = 1;
            search_out->explicit_root_display =
                explicit_root_display(loader, env_dir);
            search_out->explicit_root_is_directory =
                std_dir_exists(env_dir);
        }
        found = probe_std_root(loader, &searched, search_out, env_dir, rest,
                               files);
        goto done;
    }
    for (i = 0; i < sizeof runfiles_env / sizeof runfiles_env[0];
         i++) {
        const char *runfiles_dir = getenv(runfiles_env[i]);
        if (runfiles_dir == NULL || runfiles_dir[0] == '\0') {
            continue;
        }
        for (j = 0;
             j < sizeof runfiles_roots / sizeof runfiles_roots[0];
             j++) {
            found = probe_std_root(
                loader, &searched, search_out,
                freya_loader_join_path(loader, runfiles_dir,
                                       runfiles_roots[j]),
                rest, files);
            if (found != 0) {
                goto done;
            }
        }
    }
    exe_dir = executable_dir(loader);
    if (exe_dir != NULL) {
        const char *ancestor =
            freya_loader_normalize_path(loader, exe_dir);
        for (i = 0; i < 4 && ancestor != NULL; i++) {
            for (j = 0; j < sizeof ancestor_suffixes /
                                sizeof ancestor_suffixes[0];
                 j++) {
                found = probe_std_root(
                    loader, &searched, search_out,
                    freya_loader_join_path(
                        loader, ancestor, ancestor_suffixes[j]),
                    rest, files);
                if (found != 0) {
                    goto done;
                }
            }
            ancestor = parent_dir(loader, ancestor);
        }
        for (i = 0; i < sizeof runfiles_suffixes /
                            sizeof runfiles_suffixes[0];
             i++) {
            found = probe_std_root(
                loader, &searched, search_out,
                freya_loader_join_path(loader, exe_dir,
                                       runfiles_suffixes[i]),
                rest, files);
            if (found != 0) {
                goto done;
            }
        }
    }
    {
        const char *manifest = getenv("RUNFILES_MANIFEST_FILE");
        if (manifest != NULL && manifest[0] != '\0') {
            const char *note = freya_loader_arena_join(
                loader, "runfiles manifest ",
                strlen("runfiles manifest "), '\0', manifest,
                strlen(manifest));
            FREYA_VEC_PUSH(loader->arena, &searched, const char *,
                           note);
            found = resolve_std_from_manifest(loader, manifest,
                                              rest, files);
            if (found == 0) {
                note_existing_root(
                    loader, search_out,
                    manifest_std_root(loader, manifest));
            }
            if (found != 0) {
                goto done;
            }
        }
        for (i = 0; i < sizeof runfiles_env /
                            sizeof runfiles_env[0];
             i++) {
            const char *runfiles_dir = getenv(runfiles_env[i]);
            const char *manifest_path;
            const char *note;
            if (runfiles_dir == NULL ||
                runfiles_dir[0] == '\0') {
                continue;
            }
            /* TEST_SRCDIR is <bin>/<test>.runfiles and its
               manifest is the sibling <test>.runfiles_manifest. */
            manifest_path = freya_loader_arena_join(
                loader, runfiles_dir, strlen(runfiles_dir), '\0',
                "_manifest", strlen("_manifest"));
            note = freya_loader_arena_join(
                loader, "runfiles manifest ",
                strlen("runfiles manifest "), '\0', manifest_path,
                strlen(manifest_path));
            FREYA_VEC_PUSH(loader->arena, &searched, const char *,
                           note);
            found = resolve_std_from_manifest(
                loader, manifest_path, rest, files);
            if (found == 0) {
                note_existing_root(
                    loader, search_out,
                    manifest_std_root(loader, manifest_path));
            }
            if (found != 0) {
                goto done;
            }
        }
    }
    found = probe_std_root(loader, &searched, search_out, "std", rest, files);
done:
    if (search_out != NULL) {
        search_out->searched_count = searched.count;
        search_out->searched_note =
            build_searched_note(loader, &searched, rest);
        if (found == 0 && search_out->existing_root != NULL) {
            search_out->suggestion = std_module_suggestion(
                loader, search_out->existing_root, rest);
        }
    }
    return found;
}

int freya_std_library_probe_ex(FreyaStdProbe *probe_out) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    Loader loader;
    ModuleFiles files;
    FreyaStdSearch search;
    int found;
    memset(&loader, 0, sizeof loader);
    memset(probe_out, 0, sizeof *probe_out);
    freya_diag_init(&diags);
    loader.arena = arena;
    loader.diags = &diags;
    /* fs is the sentinel: every install ships it, and the
       search is exactly the one an import runs. */
    found = freya_loader_resolve_std_path(&loader, "fs", &files,
                                          &search);
    probe_out->found = found;
    probe_out->explicit_env = search.explicit_env;
    probe_out->explicit_root_is_directory =
        search.explicit_root_is_directory;
    probe_out->searched_count = search.searched_count;
    if (found) {
        const char *root = search.existing_root;
        if (root == NULL && files.primary != NULL) {
            const char *slash =
                freya_loader_find_last_separator(files.primary);
            root = slash != NULL
                       ? freya_arena_strndup(
                             arena, files.primary,
                             (size_t)(slash - files.primary))
                       : files.primary;
        }
        snprintf(probe_out->root, sizeof probe_out->root, "%s",
                 root != NULL ? redact_std_root(&loader, root)
                              : "");
    } else if (search.explicit_env) {
        snprintf(probe_out->root, sizeof probe_out->root, "%s",
                 search.explicit_root_display != NULL
                     ? search.explicit_root_display
                     : "");
    }
    freya_arena_free(arena);
    return found;
}

int freya_std_library_probe(char *root_out, size_t root_capacity,
                            size_t *searched_out) {
    FreyaStdProbe probe;
    int found = freya_std_library_probe_ex(&probe);
    if (searched_out != NULL) {
        *searched_out = probe.searched_count;
    }
    if (found && root_out != NULL && root_capacity > 0) {
        snprintf(root_out, root_capacity, "%s", probe.root);
    }
    return found;
}

int freya_executable_directory(char *out, size_t capacity) {
    FreyaArena *arena;
    Loader loader;
    const char *dir;
    int wrote;
    if (out == NULL || capacity == 0) {
        return 0;
    }
    arena = freya_arena_new();
    memset(&loader, 0, sizeof loader);
    loader.arena = arena;
    dir = executable_dir(&loader);
    wrote = dir == NULL ? -1
                        : snprintf(out, capacity, "%s", dir);
    freya_arena_free(arena);
    return wrote >= 0 && (size_t)wrote < capacity;
}

int freya_loader_is_absolute_import(const char *path) {
    if (path[0] == '/' || path[0] == '\\') {
        return 1;
    }
#if defined(_WIN32)
    if (path[0] != '\0' && path[1] == ':' &&
        is_separator(path[2])) {
        return 1;
    }
#endif
    return 0;
}

const char *freya_loader_unique_qualifier(Loader *loader, const char *hint) {
    size_t i;
    int taken = 0;
    for (i = 0; i < loader->modules.count; i++) {
        const Module *module =
            (const Module *)freya_vec_get(&loader->modules, i);
        if (strcmp(module->qualifier, hint) == 0) {
            taken = 1;
        }
    }
    if (!taken) {
        return hint;
    }
    for (i = 2;; i++) {
        char buffer[256];
        const char *candidate;
        size_t j;
        int clash = 0;
        snprintf(buffer, sizeof buffer, "%s_%zu", hint, i);
        candidate = freya_arena_strdup(loader->arena, buffer);
        for (j = 0; j < loader->modules.count; j++) {
            const Module *module =
                (const Module *)freya_vec_get(&loader->modules, j);
            if (strcmp(module->qualifier, candidate) == 0) {
                clash = 1;
            }
        }
        if (!clash) {
            return candidate;
        }
    }
}

/* Stamps the defining file on every declaration that carries
   one, so diagnostics in a merged module point at the file
   the declaration was written in, not the module primary. */
