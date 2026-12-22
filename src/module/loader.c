#define _POSIX_C_SOURCE 200809L

#include "freya/loader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <stdint.h>
#elif defined(__linux__)
#include <limits.h>
#include <unistd.h>
#endif

#include "core/alloc.h"
#include "freya/comptime.h"
#include "freya/lexer.h"
#include "freya/parser.h"

typedef struct {
    const char *alias;
    size_t target; /* module index */
} ResolvedImport;

typedef struct {
    const char *path;      /* normalized display path */
    /* Typed companion merged into this module
       (<name>.typed.frey beside <name>.frey), or NULL. The
       user names one module; the loader merges the Freya
       implementation and the typed native surface. */
    const char *companion_path;
    const char *qualifier; /* internal name prefix, "" for the entry */
    FreyaProgram program;
    FreyaVec resolved; /* ResolvedImport, parallel to program.imports */
    int visiting;
    /* Loaded through a std/<name> import: its functions may call
       the hidden std.* primitives behind the public wrappers. */
    int is_stdlib;
} Module;

typedef struct {
    FreyaArena *arena;
    FreyaDiagList *diags;
    FreyaVec modules; /* Module */
    FreyaVec stack;   /* size_t module indices on the import path */
    int failed;
    /* Entry source supplied in memory (the REPL), or NULL to read
       the entry file. Imports still resolve from disk, relative
       to the entry name's directory. */
    const char *entry_source;
    size_t entry_source_length;
    /* Import restriction for sandboxed analysis, or NULL
       for the ordinary load. See FreyaLoadPolicy. */
    const FreyaLoadPolicy *policy;
} Loader;

static char *read_file(const char *path, size_t *length) {
    FILE *file = fopen(path, "rb");
    long size;
    char *buffer;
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

static void loader_diag(Loader *loader, const char *file, FreyaSpan span,
                        const char *message) {
    loader->diags->current_file = file;
    freya_diag_add(loader->arena, loader->diags, span, "%s", message);
    loader->diags->current_file = NULL;
    loader->failed = 1;
}

/* The removed alias.name module access, diagnosed where the
   loader knows the qualifier is an import alias. */
static void loader_diag_module_dot(Loader *loader, const char *file,
                                   FreyaSpan span, const char *alias,
                                   const char *name) {
    char help[192];
    snprintf(help, sizeof help, "write '%s::%s'", alias, name);
    loader->diags->current_file = file;
    freya_diag_add_ex(loader->arena, loader->diags, span,
                      "module access uses '::'", help,
                      "module access uses '::', not '.': "
                      "'%s.%s' is not valid",
                      alias, name);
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

static const char *find_last_separator(const char *text) {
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
static char *arena_join(Loader *loader, const char *first,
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
static const char *normalize_path(Loader *loader, const char *path) {
    FreyaVec parts;
    const char *cursor = path;
    size_t i;
    size_t total;
    char *buffer;
    char *at;
    freya_vec_init(&parts, sizeof(const char *));
    while (*cursor != '\0') {
        const char *slash = find_separator(cursor);
        size_t length =
            slash == NULL ? strlen(cursor) : (size_t)(slash - cursor);
        if (length == 0 || (length == 1 && cursor[0] == '.')) {
            /* skip */
        } else if (length == 2 && cursor[0] == '.' && cursor[1] == '.') {
            if (parts.count > 0 &&
                strcmp(*(const char **)freya_vec_get(&parts,
                                                     parts.count - 1),
                       "..") != 0) {
                parts.count--;
            } else {
                const char *part = "..";
                FREYA_VEC_PUSH(loader->arena, &parts, const char *, part);
            }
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
    total = path[0] == '/' ? 1 : 0;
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
    if (path[0] == '/') {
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

static const char *resolve_import_path(Loader *loader,
                                       const char *importer_path,
                                       const char *import_path) {
    const char *slash = find_last_separator(importer_path);
    if (slash == NULL) {
        return normalize_path(loader, import_path);
    }
    return normalize_path(
        loader,
        arena_join(loader, importer_path,
                   (size_t)(slash - importer_path), '/', import_path,
                   strlen(import_path)));
}


/* Standard library modules written in Freya live in a std/
   directory and are imported as "std/<name>". Resolution
   order: $FREYA_STD, the Bazel runfiles tree ($RUNFILES_DIR under
   `bazel run`, $TEST_SRCDIR/$TEST_WORKSPACE under `bazel test`,
   where the std/ files are declared data of the binary),
   <exe-dir>/std, <exe-dir>/../std (a binary one level below a
   source checkout), <exe-dir>/../share/freya/std (the installed
   layout, binary in bin/), <exe-dir>/freya.runfiles/_main/std
   (the binary in bazel-bin/, invoked directly), then ./std
   relative to the working directory. The first candidate that
   exists wins; when none exists the import is an error naming
   the searched form, never a silent relative-file fallback. */
static int file_exists(const char *path) {
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return 0;
    }
    fclose(file);
    return 1;
}

static const char *join_path(Loader *loader, const char *base,
                             const char *rest) {
    size_t base_length = strlen(base);
    char separator =
        base_length > 0 && !is_separator(base[base_length - 1])
            ? '/'
            : '\0';
    return normalize_path(
        loader, arena_join(loader, base, base_length, separator,
                           rest, strlen(rest)));
}


/* Module resolution. An import names a module, not a file:
   import "std/strings" as strings. The extension may be
   written ("std/strings.frey", "std/strings.typed.frey") or
   omitted; every form resolves to the same module. A module
   is the merge of the files that exist beside each other:

     <base>.frey         Freya implementation
     <base>.typed.frey   typed surface for native hot paths
     <base>/lib.frey     directory (package) module, with an
     <base>/lib.typed.frey optional typed companion

   File and directory forms in the same location are
   ambiguous and an error naming both. A name defined in
   both merged files is an error naming both files; the
   typed companion adds declarations, never overrides. */
typedef struct {
    const char *primary;   /* .frey file, or the typed file alone */
    const char *companion; /* .typed.frey beside primary, or NULL */
} ModuleFiles;

static const char *with_suffix(Loader *loader, const char *base,
                               const char *suffix) {
    return arena_join(loader, base, strlen(base), '\0', suffix,
                      strlen(suffix));
}

/* Probes one base path. Returns 1 when a module exists there,
   0 when nothing does, and -1 when file and directory forms
   both exist (ambiguous). */
static int probe_module(Loader *loader, const char *base,
                        ModuleFiles *files) {
    const char *plain = with_suffix(loader, base, ".frey");
    const char *typed = with_suffix(loader, base, ".typed.frey");
    const char *lib_base = with_suffix(loader, base, "/lib");
    const char *lib = with_suffix(loader, lib_base, ".frey");
    const char *lib_typed =
        with_suffix(loader, lib_base, ".typed.frey");
    int have_plain = file_exists(plain);
    int have_typed = file_exists(typed);
    int have_lib = file_exists(lib);
    int have_lib_typed = file_exists(lib_typed);
    files->primary = NULL;
    files->companion = NULL;
    if ((have_plain || have_typed) && (have_lib || have_lib_typed)) {
        return -1;
    }
    if (have_plain || have_typed) {
        files->primary = have_plain ? plain : typed;
        files->companion =
            have_plain && have_typed ? typed : NULL;
        return 1;
    }
    if (have_lib || have_lib_typed) {
        files->primary = have_lib ? lib : lib_typed;
        files->companion =
            have_lib && have_lib_typed ? lib_typed : NULL;
        return 1;
    }
    return 0;
}

/* Strips a written .frey or .typed.frey extension, returning
   the module base path, or NULL when the path cannot name a
   module: empty, a trailing separator, or a final component
   carrying some other extension. */
static const char *import_base(Loader *loader, const char *path) {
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
    slash = find_last_separator(path);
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
#else
    (void)buffer;
    return NULL;
#endif
    slash = find_last_separator(buffer);
    if (slash == NULL || slash == buffer) {
        return slash == buffer ? "/" : NULL;
    }
    return freya_arena_strndup(loader->arena, buffer,
                               (size_t)(slash - buffer));
}

static int is_std_import(const char *path) {
    return strncmp(path, "std/", 4) == 0;
}

/* The part after "std/" must stay inside the std directory: no
   empty, ".", or ".." components. */
static int std_rest_is_safe(const char *rest) {
    const char *cursor = rest;
    if (*cursor == '\0') {
        return 0;
    }
    while (*cursor != '\0') {
        const char *slash = find_separator(cursor);
        size_t length =
            slash == NULL ? strlen(cursor) : (size_t)(slash - cursor);
        if (length == 0 ||
            (length == 1 && cursor[0] == '.') ||
            (length == 2 && cursor[0] == '.' && cursor[1] == '.')) {
            return 0;
        }
        if (slash == NULL) {
            break;
        }
        cursor = slash + 1;
    }
    return 1;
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
                if (file_exists(real)) {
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
    const char *lib = manifest_lookup(
        loader, manifest_path, with_suffix(loader, rest, "/lib.frey"));
    const char *lib_typed = manifest_lookup(
        loader, manifest_path,
        with_suffix(loader, rest, "/lib.typed.frey"));
    files->primary = NULL;
    files->companion = NULL;
    if ((plain != NULL || typed != NULL) &&
        (lib != NULL || lib_typed != NULL)) {
        return -1;
    }
    if (plain != NULL || typed != NULL) {
        files->primary = plain != NULL ? plain : typed;
        files->companion =
            plain != NULL && typed != NULL ? typed : NULL;
        return 1;
    }
    if (lib != NULL || lib_typed != NULL) {
        files->primary = lib != NULL ? lib : lib_typed;
        files->companion =
            lib != NULL && lib_typed != NULL ? lib_typed : NULL;
        return 1;
    }
    return 0;
}

/* Resolves a std module base (the part after "std/", extension
   already stripped) against the std roots in order. The first
   root holding any form of the module wins whole: the Freya
   file and its typed companion always come from one root,
   never merged across roots. Returns probe_module's codes. */
static int resolve_std_path(Loader *loader, const char *rest,
                            ModuleFiles *files) {
    const char *env_dir = getenv("FREYA_STD");
    const char *exe_dir;
    int found;
    static const char *const exe_suffixes[] = {
        "std",
        "../std",
        "../share/freya/std",
        "freya.runfiles/_main/std",
        "freya.runfiles/freya/std",
    };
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
    size_t i;
    size_t j;
    files->primary = NULL;
    files->companion = NULL;
    if (env_dir != NULL && env_dir[0] != '\0') {
        found = probe_module(loader, join_path(loader, env_dir, rest),
                             files);
        if (found != 0) {
            return found;
        }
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
            const char *base = join_path(loader, runfiles_dir,
                                         runfiles_roots[j]);
            found = probe_module(loader,
                                 join_path(loader, base, rest), files);
            if (found != 0) {
                return found;
            }
        }
    }
    exe_dir = executable_dir(loader);
    if (exe_dir != NULL) {
        for (i = 0; i < sizeof exe_suffixes / sizeof exe_suffixes[0];
             i++) {
            const char *base = join_path(loader, exe_dir,
                                         exe_suffixes[i]);
            found = probe_module(loader,
                                 join_path(loader, base, rest), files);
            if (found != 0) {
                return found;
            }
        }
    }
    {
        const char *manifest = getenv("RUNFILES_MANIFEST_FILE");
        if (manifest != NULL && manifest[0] != '\0') {
            found = resolve_std_from_manifest(loader, manifest, rest,
                                              files);
            if (found != 0) {
                return found;
            }
        }
        for (i = 0; i < sizeof runfiles_env / sizeof runfiles_env[0];
             i++) {
            const char *runfiles_dir = getenv(runfiles_env[i]);
            if (runfiles_dir == NULL || runfiles_dir[0] == '\0') {
                continue;
            }
            /* TEST_SRCDIR is <bin>/<test>.runfiles and its
               manifest is the sibling <test>.runfiles_manifest. */
            found = resolve_std_from_manifest(
                loader,
                arena_join(loader, runfiles_dir,
                           strlen(runfiles_dir), '\0', "_manifest",
                           strlen("_manifest")),
                rest, files);
            if (found != 0) {
                return found;
            }
        }
    }
    return probe_module(loader, join_path(loader, "std", rest), files);
}

static int is_absolute_import(const char *path) {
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

static const char *unique_qualifier(Loader *loader, const char *hint) {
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
static void stamp_program_files(FreyaProgram *program,
                                const char *path) {
    size_t i;
    size_t j;
    for (i = 0; i < program->functions.count; i++) {
        ((FreyaFunction *)freya_vec_get(&program->functions, i))->file =
            path;
    }
    for (i = 0; i < program->structs.count; i++) {
        ((FreyaStructDecl *)freya_vec_get(&program->structs, i))->file =
            path;
    }
    for (i = 0; i < program->enums.count; i++) {
        ((FreyaEnumDecl *)freya_vec_get(&program->enums, i))->file =
            path;
    }
    for (i = 0; i < program->traits.count; i++) {
        FreyaTraitDecl *decl =
            (FreyaTraitDecl *)freya_vec_get(&program->traits, i);
        decl->file = path;
        for (j = 0; j < decl->methods.count; j++) {
            ((FreyaFunction *)freya_vec_get(&decl->methods, j))->file =
                path;
        }
    }
    for (i = 0; i < program->impls.count; i++) {
        FreyaImplDecl *impl =
            (FreyaImplDecl *)freya_vec_get(&program->impls, i);
        impl->file = path;
        for (j = 0; j < impl->methods.count; j++) {
            ((FreyaFunction *)freya_vec_get(&impl->methods, j))->file =
                path;
        }
    }
    for (i = 0; i < program->aliases.count; i++) {
        ((FreyaAliasDecl *)freya_vec_get(&program->aliases, i))->file =
            path;
    }
    for (i = 0; i < program->constants.count; i++) {
        ((FreyaConstDecl *)freya_vec_get(&program->constants, i))->file =
            path;
    }
    for (i = 0; i < program->macros.count; i++) {
        ((FreyaMacroDecl *)freya_vec_get(&program->macros, i))->file =
            path;
    }
    for (i = 0; i < program->comptime_functions.count; i++) {
        ((FreyaComptimeDecl *)freya_vec_get(
             &program->comptime_functions, i))
            ->file = path;
    }
}

/* builtin_offset >= 0 drops the parser's synthetic builtin
   declarations from the companion: the primary already
   carries one copy, and a second would read as a duplicate
   definition of Pair, Option, and the builtin traits. */
static void merge_vec_at(Loader *loader, FreyaVec *into,
                         const FreyaVec *from,
                         long builtin_offset) {
    size_t i;
    for (i = 0; i < from->count; i++) {
        const void *item = freya_vec_get(from, i);
        if (builtin_offset >= 0 &&
            *(const int *)((const char *)item + builtin_offset)) {
            continue;
        }
        /* Append one element through the byte view: every
           program vec is a plain struct array. */
        freya_vec_append(loader->arena, into, item, 1);
    }
}

static void merge_vec(Loader *loader, FreyaVec *into,
                      const FreyaVec *from) {
    merge_vec_at(loader, into, from, -1);
}

/* A name defined in both merged files is ambiguous: the
   typed companion adds the native surface, it never
   overrides the Freya implementation. */
static void check_companion_duplicates(Loader *loader,
                                       const FreyaProgram *primary,
                                       const char *primary_path,
                                       const FreyaProgram *companion,
                                       const char *companion_path) {
    _Static_assert(offsetof(FreyaFunction, name) == 0, "name first");
    _Static_assert(offsetof(FreyaStructDecl, name) == 0, "name first");
    _Static_assert(offsetof(FreyaEnumDecl, name) == 0, "name first");
    _Static_assert(offsetof(FreyaTraitDecl, name) == 0, "name first");
    _Static_assert(offsetof(FreyaAliasDecl, name) == 0, "name first");
    _Static_assert(offsetof(FreyaConstDecl, name) == 0, "name first");
    _Static_assert(offsetof(FreyaMacroDecl, name) == 0, "name first");
    static const struct {
        size_t offset;
        long builtin_offset;
        const char *kind;
    } tables[] = {
        {offsetof(FreyaProgram, functions), -1, "function"},
        {offsetof(FreyaProgram, structs),
         (long)offsetof(FreyaStructDecl, is_builtin), "struct"},
        {offsetof(FreyaProgram, enums),
         (long)offsetof(FreyaEnumDecl, is_builtin), "enum"},
        {offsetof(FreyaProgram, traits),
         (long)offsetof(FreyaTraitDecl, is_builtin), "trait"},
        {offsetof(FreyaProgram, aliases), -1, "type alias"},
        {offsetof(FreyaProgram, constants), -1, "constant"},
        {offsetof(FreyaProgram, macros), -1, "macro"},
    };
    size_t t;
    for (t = 0; t < sizeof tables / sizeof tables[0]; t++) {
        const FreyaVec *left =
            (const FreyaVec *)((const char *)primary +
                               tables[t].offset);
        const FreyaVec *right =
            (const FreyaVec *)((const char *)companion +
                               tables[t].offset);
        size_t i;
        size_t j;
        for (i = 0; i < left->count; i++) {
            /* Every declaration struct starts with name, span
               layout aside; read the name through the common
               first field. Impls have no name and merge. */
            const char *name =
                *(const char *const *)freya_vec_get(left, i);
            if (name == NULL ||
                (tables[t].builtin_offset >= 0 &&
                 *(const int *)((const char *)freya_vec_get(left, i) +
                                tables[t].builtin_offset))) {
                continue;
            }
            for (j = 0; j < right->count; j++) {
                const char *other =
                    *(const char *const *)freya_vec_get(right, j);
                if (tables[t].builtin_offset >= 0 &&
                    *(const int *)((const char *)freya_vec_get(
                                       right, j) +
                                   tables[t].builtin_offset)) {
                    continue;
                }
                if (other != NULL && strcmp(name, other) == 0) {
                    loader->diags->current_file = companion_path;
                    freya_diag_add(
                        loader->arena, loader->diags,
                        freya_span_make(0, 0, 1, 1),
                        "%s '%s' is defined in both '%s' and "
                        "'%s'; a typed companion adds "
                        "declarations, it does not override "
                        "them",
                        tables[t].kind, name, primary_path,
                        companion_path);
                    loader->diags->current_file = NULL;
                    loader->failed = 1;
                }
            }
        }
    }
}

/* Marks every function a module defines (free functions, impl
   methods, trait default methods) as standard library code, so
   the checker lets it call the hidden std.* primitives. */
static void stamp_stdlib_functions(FreyaProgram *program) {
    size_t i;
    size_t j;
    for (i = 0; i < program->functions.count; i++) {
        ((FreyaFunction *)freya_vec_get(&program->functions, i))
            ->in_stdlib_module = 1;
    }
    for (i = 0; i < program->impls.count; i++) {
        FreyaImplDecl *impl =
            (FreyaImplDecl *)freya_vec_get(&program->impls, i);
        for (j = 0; j < impl->methods.count; j++) {
            ((FreyaFunction *)freya_vec_get(&impl->methods, j))
                ->in_stdlib_module = 1;
        }
    }
    for (i = 0; i < program->traits.count; i++) {
        FreyaTraitDecl *decl =
            (FreyaTraitDecl *)freya_vec_get(&program->traits, i);
        for (j = 0; j < decl->methods.count; j++) {
            ((FreyaFunction *)freya_vec_get(&decl->methods, j))
                ->in_stdlib_module = 1;
        }
    }
}

static int load_module(Loader *loader, const char *path,
                       const char *companion_path,
                       const char *qualifier_hint, FreyaSpan import_span,
                       const char *importer_path, int is_stdlib,
                       size_t *index_out) {
    size_t i;
    size_t index;
    size_t length = 0;
    char *source;
    Module module;
    FreyaLexResult lexed;
    FreyaParseResult parsed;

    for (i = 0; i < loader->modules.count; i++) {
        Module *existing = (Module *)freya_vec_get(&loader->modules, i);
        if (strcmp(existing->path, path) == 0 ||
            (existing->companion_path != NULL &&
             strcmp(existing->companion_path, path) == 0) ||
            (companion_path != NULL &&
             strcmp(existing->path, companion_path) == 0)) {
            if (existing->visiting) {
                FreyaVec buffer;
                size_t j;
                freya_vec_init(&buffer, sizeof(char));
                for (j = 0; j < loader->stack.count; j++) {
                    size_t at = *(size_t *)freya_vec_get(&loader->stack, j);
                    const Module *on_stack =
                        (const Module *)freya_vec_get(&loader->modules, at);
                    const char *text = on_stack->path;
                    if (j > 0) {
                        freya_vec_append(loader->arena, &buffer,
                                         " -> ", 4);
                    }
                    freya_vec_append(loader->arena, &buffer, text,
                                     strlen(text));
                }
                freya_vec_append(loader->arena, &buffer, " -> ", 4);
                freya_vec_append(loader->arena, &buffer, path,
                                 strlen(path));
                FREYA_VEC_PUSH(loader->arena, &buffer, char, '\0');
                loader->diags->current_file = importer_path;
                freya_diag_add(loader->arena, loader->diags, import_span,
                               "import cycle: %s",
                               (const char *)buffer.items);
                loader->diags->current_file = NULL;
                loader->failed = 1;
                return 0;
            }
            if (is_stdlib && !existing->is_stdlib) {
                existing->is_stdlib = 1;
                stamp_stdlib_functions(&existing->program);
            }
            *index_out = i;
            return 1;
        }
    }

    if (importer_path == NULL && loader->entry_source != NULL) {
        length = loader->entry_source_length;
        source = (char *)malloc(length + 1);
        if (source != NULL) {
            memcpy(source, loader->entry_source, length);
            source[length] = '\0';
        }
    } else {
        source = read_file(path, &length);
    }
    if (source == NULL) {
        if (importer_path == NULL) {
            return -1; /* entry file: caller reports exit 2 */
        }
        loader->diags->current_file = importer_path;
        freya_diag_add(loader->arena, loader->diags, import_span,
                       "cannot read imported module '%s'", path);
        loader->diags->current_file = NULL;
        loader->failed = 1;
        return 0;
    }

    memset(&module, 0, sizeof module);
    module.path = path;
    module.companion_path = companion_path;
    module.qualifier =
        qualifier_hint == NULL ? "" : unique_qualifier(loader, qualifier_hint);
    module.visiting = 1;
    module.is_stdlib = is_stdlib;
    freya_vec_init(&module.resolved, sizeof(ResolvedImport));
    FREYA_VEC_PUSH(loader->arena, &loader->modules, Module, module);
    index = loader->modules.count - 1;
    FREYA_VEC_PUSH(loader->arena, &loader->stack, size_t, index);

    loader->diags->current_file = path;
    lexed = freya_lex(loader->arena, source, length, loader->diags);
    parsed = freya_parse(loader->arena, &lexed, loader->diags);
    loader->diags->current_file = NULL;
    free(source);
    stamp_program_files(&parsed.program, path);

    if (companion_path != NULL) {
        size_t companion_length = 0;
        char *companion_source =
            read_file(companion_path, &companion_length);
        if (companion_source == NULL) {
            loader->diags->current_file = importer_path;
            freya_diag_add(loader->arena, loader->diags, import_span,
                           "cannot read imported module '%s'",
                           companion_path);
            loader->diags->current_file = NULL;
            loader->failed = 1;
        } else {
            FreyaLexResult companion_lexed;
            FreyaParseResult companion_parsed;
            loader->diags->current_file = companion_path;
            companion_lexed = freya_lex(loader->arena, companion_source,
                                        companion_length,
                                        loader->diags);
            companion_parsed = freya_parse(loader->arena,
                                           &companion_lexed,
                                           loader->diags);
            loader->diags->current_file = NULL;
            free(companion_source);
            stamp_program_files(&companion_parsed.program,
                                companion_path);
            check_companion_duplicates(loader, &parsed.program, path,
                                       &companion_parsed.program,
                                       companion_path);
            merge_vec(loader, &parsed.program.imports,
                      &companion_parsed.program.imports);
            merge_vec(loader, &parsed.program.uses,
                      &companion_parsed.program.uses);
            merge_vec(loader, &parsed.program.functions,
                      &companion_parsed.program.functions);
            merge_vec_at(loader, &parsed.program.structs,
                         &companion_parsed.program.structs,
                         (long)offsetof(FreyaStructDecl, is_builtin));
            merge_vec_at(loader, &parsed.program.enums,
                         &companion_parsed.program.enums,
                         (long)offsetof(FreyaEnumDecl, is_builtin));
            merge_vec(loader, &parsed.program.impls,
                      &companion_parsed.program.impls);
            merge_vec_at(loader, &parsed.program.traits,
                         &companion_parsed.program.traits,
                         (long)offsetof(FreyaTraitDecl, is_builtin));
            merge_vec(loader, &parsed.program.aliases,
                      &companion_parsed.program.aliases);
            merge_vec(loader, &parsed.program.constants,
                      &companion_parsed.program.constants);
            merge_vec(loader, &parsed.program.macros,
                      &companion_parsed.program.macros);
            merge_vec(loader, &parsed.program.item_macros,
                      &companion_parsed.program.item_macros);
            merge_vec(loader, &parsed.program.comptime_functions,
                      &companion_parsed.program.comptime_functions);
        }
    }
    if (is_stdlib) {
        stamp_stdlib_functions(&parsed.program);
    }
    ((Module *)freya_vec_get(&loader->modules, index))->program =
        parsed.program;
    if (freya_diag_has_errors(loader->diags)) {
        loader->failed = 1;
    }

    /* Resolve imports depth-first. The module vector may grow, so
       always refetch by index. */
    for (i = 0; i < parsed.program.imports.count; i++) {
        const FreyaImport *import =
            (const FreyaImport *)freya_vec_get(&parsed.program.imports, i);
        ModuleFiles files;
        const char *base;
        int found = 0;
        size_t target = 0;
        size_t j;
        ResolvedImport resolved;
        files.primary = NULL;
        files.companion = NULL;
        for (j = 0; j < i; j++) {
            const FreyaImport *other = (const FreyaImport *)freya_vec_get(
                &parsed.program.imports, j);
            if (strcmp(other->alias, import->alias) == 0) {
                loader->diags->current_file = path;
                freya_diag_add(loader->arena, loader->diags, import->span,
                               "module alias '%s' is imported twice",
                               import->alias);
                loader->diags->current_file = NULL;
                loader->failed = 1;
            }
        }
        if (is_absolute_import(import->path)) {
            loader->diags->current_file = path;
            freya_diag_add(
                loader->arena, loader->diags, import->span,
                "import path '%s' must be relative to the importing file",
                import->path);
            loader->diags->current_file = NULL;
            loader->failed = 1;
            continue;
        }
        base = import_base(loader, import->path);
        if (base == NULL) {
            loader->diags->current_file = path;
            freya_diag_add(
                loader->arena, loader->diags, import->span,
                "import path '%s' does not name a module; write "
                "the module name, with or without a .frey "
                "extension",
                import->path);
            loader->diags->current_file = NULL;
            loader->failed = 1;
            continue;
        }
        if (loader->policy != NULL &&
            !(importer_path == NULL &&
              strcmp(base, loader->policy->allowed_std_module) ==
                  0)) {
            /* Sandboxed analysis: the entry module may
               import the one allowed std module and nothing
               else, and that module imports nothing. The
               denial happens before resolution, so the
               denied file is never read. */
            loader->diags->current_file = path;
            freya_diag_add(
                loader->arena, loader->diags, import->span,
                "import '%s' is not allowed in a build file: "
                "analysis may import only \"%s\"; file, "
                "environment, process, and network access "
                "are not available while the graph is "
                "declared",
                import->path,
                loader->policy->allowed_std_module);
            loader->diags->current_file = NULL;
            loader->failed = 1;
            continue;
        }
        if (is_std_import(base)) {
            if (!std_rest_is_safe(base + 4)) {
                loader->diags->current_file = path;
                freya_diag_add(loader->arena, loader->diags,
                               import->span,
                               "std import path '%s' must stay "
                               "inside the std directory",
                               import->path);
                loader->diags->current_file = NULL;
                loader->failed = 1;
                continue;
            }
            found = resolve_std_path(loader, base + 4, &files);
            if (found == 0) {
                loader->diags->current_file = path;
                freya_diag_add(loader->arena, loader->diags,
                               import->span,
                               "cannot find standard library module "
                               "'%s' (searched $FREYA_STD, the "
                               "executable directory, and ./std for "
                               "%s.frey, %s.typed.frey, and "
                               "%s/lib.frey)",
                               import->path, base + 4, base + 4,
                               base + 4);
                loader->diags->current_file = NULL;
                loader->failed = 1;
                continue;
            }
        } else {
            /* Relative to the importing file first; a file
               beside the importer shadows a vendored package
               of the same name, deterministically. */
            found = probe_module(
                loader, resolve_import_path(loader, path, base),
                &files);
            if (found == 0) {
                /* Vendored dependency: search vendor/ beside
                   each ancestor directory of the importer, so
                   import "greeter" finds
                   vendor/greeter/lib.frey at the package root
                   and import "greeter/util" finds
                   vendor/greeter/util.frey. */
                const char *dir = path;
                if (find_last_separator(dir) == NULL) {
                    found = probe_module(
                        loader, join_path(loader, "vendor", base),
                        &files);
                }
                while (found == 0) {
                    const char *slash = find_last_separator(dir);
                    char *vendor_base;
                    if (slash == NULL) {
                        break;
                    }
                    vendor_base = (char *)freya_arena_alloc(
                        loader->arena,
                        (size_t)(slash - dir) + 8);
                    memcpy(vendor_base, dir,
                           (size_t)(slash - dir));
                    memcpy(vendor_base + (slash - dir), "/vendor",
                           8);
                    found = probe_module(
                        loader, join_path(loader, vendor_base, base),
                        &files);
                    if (slash == dir) {
                        break;
                    }
                    dir = freya_arena_strndup(
                        loader->arena, dir,
                        (size_t)(slash - dir));
                }
            }
            if (found == 0) {
                loader->diags->current_file = path;
                freya_diag_add(
                    loader->arena, loader->diags, import->span,
                    "cannot find module '%s' (searched beside "
                    "the importing file and in vendor/ for "
                    "%s.frey, %s.typed.frey, and %s/lib.frey)",
                    import->path, base, base, base);
                loader->diags->current_file = NULL;
                loader->failed = 1;
                continue;
            }
        }
        if (found < 0) {
            loader->diags->current_file = path;
            freya_diag_add(
                loader->arena, loader->diags, import->span,
                "import '%s' is ambiguous: both a file module "
                "(%s.frey or %s.typed.frey) and a directory "
                "module (%s/lib.frey) exist; remove one",
                import->path, base, base, base);
            loader->diags->current_file = NULL;
            loader->failed = 1;
            continue;
        }
        if (!load_module(loader, files.primary, files.companion,
                         import->alias, import->span, path,
                         is_std_import(base), &target)) {
            continue;
        }
        resolved.alias = import->alias;
        resolved.target = target;
        FREYA_VEC_PUSH(loader->arena,
                       &((Module *)freya_vec_get(&loader->modules, index))
                            ->resolved,
                       ResolvedImport, resolved);
    }

    loader->stack.count--;
    ((Module *)freya_vec_get(&loader->modules, index))->visiting = 0;
    *index_out = index;
    return 1;
}

static const char *qualified_name(Loader *loader, const Module *module,
                                  const char *name) {
    if (module->qualifier[0] == '\0') {
        return name;
    }
    return arena_join(loader, module->qualifier,
                      strlen(module->qualifier), '.', name,
                      strlen(name));
}

typedef struct {
    Loader *loader;
    Module *module;
    const FreyaVec *type_params;
    const FreyaVec *extra_type_params;
    FreyaVec locals; /* const char* */
} Rewrite;

static int rewrite_is_local(Rewrite *rewrite, const char *name) {
    size_t i;
    for (i = 0; i < rewrite->locals.count; i++) {
        if (strcmp(*(const char **)freya_vec_get(&rewrite->locals, i),
                   name) == 0) return 1;
    }
    return 0;
}
static void rewrite_push_local(Rewrite *rewrite, const char *name) {
    if (name != NULL) {
        FREYA_VEC_PUSH(rewrite->loader->arena, &rewrite->locals,
                       const char *, name);
    }
}

static const Module *find_import(Rewrite *rewrite, const char *alias) {
    size_t i;
    for (i = 0; i < rewrite->module->resolved.count; i++) {
        const ResolvedImport *resolved =
            (const ResolvedImport *)freya_vec_get(
                &rewrite->module->resolved, i);
        if (strcmp(resolved->alias, alias) == 0) {
            return (const Module *)freya_vec_get(&rewrite->loader->modules,
                                                 resolved->target);
        }
    }
    return NULL;
}

static const FreyaFunction *find_own_function(const Module *module,
                                              const char *name) {
    size_t i;
    for (i = 0; i < module->program.functions.count; i++) {
        const FreyaFunction *function = (const FreyaFunction *)freya_vec_get(
            &module->program.functions, i);
        if (function->name != NULL && strcmp(function->name, name) == 0) {
            return function;
        }
    }
    return NULL;
}

static const FreyaEnumDecl *find_own_enum(const Module *module,
                                          const char *name) {
    size_t i;
    for (i = 0; i < module->program.enums.count; i++) {
        const FreyaEnumDecl *decl = (const FreyaEnumDecl *)freya_vec_get(
            &module->program.enums, i);
        if (!decl->is_builtin && decl->name != NULL &&
            strcmp(decl->name, name) == 0) {
            return decl;
        }
    }
    return NULL;
}

static const FreyaAliasDecl *find_own_alias(const Module *module,
                                            const char *name) {
    size_t i;
    for (i = 0; i < module->program.aliases.count; i++) {
        const FreyaAliasDecl *decl = (const FreyaAliasDecl *)freya_vec_get(
            &module->program.aliases, i);
        if (decl->name != NULL && strcmp(decl->name, name) == 0) return decl;
    }
    return NULL;
}
static const FreyaConstDecl *find_own_const(const Module *module,
                                            const char *name) {
    size_t i;
    for (i = 0; i < module->program.constants.count; i++) {
        const FreyaConstDecl *decl = (const FreyaConstDecl *)freya_vec_get(
            &module->program.constants, i);
        if (decl->name != NULL && strcmp(decl->name, name) == 0) return decl;
    }
    return NULL;
}
static const FreyaStructDecl *find_own_struct(const Module *module,
                                              const char *name) {
    size_t i;
    for (i = 0; i < module->program.structs.count; i++) {
        const FreyaStructDecl *decl = (const FreyaStructDecl *)freya_vec_get(
            &module->program.structs, i);
        if (!decl->is_builtin && decl->name != NULL &&
            strcmp(decl->name, name) == 0) {
            return decl;
        }
    }
    return NULL;
}

static const FreyaTraitDecl *find_own_trait(const Module *module,
                                            const char *name) {
    size_t i;
    for (i = 0; i < module->program.traits.count; i++) {
        const FreyaTraitDecl *decl = (const FreyaTraitDecl *)freya_vec_get(
            &module->program.traits, i);
        if (!decl->is_builtin && decl->name != NULL &&
            strcmp(decl->name, name) == 0) {
            return decl;
        }
    }
    return NULL;
}

static const FreyaMacroDecl *find_own_macro(const Module *module,
                                            const char *name) {
    size_t i;
    for (i = 0; i < module->program.macros.count; i++) {
        const FreyaMacroDecl *decl = (const FreyaMacroDecl *)
            freya_vec_get(&module->program.macros, i);
        if (decl->name != NULL && strcmp(decl->name, name) == 0) {
            return decl;
        }
    }
    return NULL;
}

static const Module *find_import_in(Loader *loader, const Module *module,
                                    const char *alias) {
    size_t i;
    for (i = 0; i < module->resolved.count; i++) {
        const ResolvedImport *resolved =
            (const ResolvedImport *)freya_vec_get(&module->resolved, i);
        if (strcmp(resolved->alias, alias) == 0) {
            return (const Module *)freya_vec_get(&loader->modules,
                                                 resolved->target);
        }
    }
    return NULL;
}

/* Declaration resolution through use/pub use chains. Internal
   resolution (external = 0) sees the module's own declarations and
   every use binding. External resolution sees own pub declarations
   and pub use re-exports only. The result names the defining
   module and the declaration's name there; is_pub is 0 when the
   declaration exists but is not visible externally. Import cycles
   are rejected during loading, so chains terminate; the depth
   guard is defensive. */
typedef enum {
    DECL_NONE,
    DECL_FUNCTION,
    DECL_STRUCT,
    DECL_ENUM,
    DECL_ALIAS,
    DECL_CONST,
    DECL_TRAIT,
    DECL_MACRO
} DeclKind;

typedef struct {
    DeclKind kind;
    const Module *module;
    const char *name;
    int is_pub;
} ResolvedDecl;

static ResolvedDecl resolve_decl(Loader *loader, const Module *module,
                                 const char *name, int external,
                                 int depth) {
    ResolvedDecl result;
    size_t i;
    result.kind = DECL_NONE;
    result.module = NULL;
    result.name = NULL;
    result.is_pub = 0;
    if (depth > 64) {
        return result;
    }
    {
        const FreyaFunction *function = find_own_function(module, name);
        const FreyaStructDecl *structure = find_own_struct(module, name);
        const FreyaEnumDecl *enumeration = find_own_enum(module, name);
        const FreyaAliasDecl *alias = find_own_alias(module, name);
        const FreyaConstDecl *constant = find_own_const(module, name);
        const FreyaTraitDecl *trait = find_own_trait(module, name);
        const FreyaMacroDecl *macro = find_own_macro(module, name);
        if (function != NULL) {
            result.kind = DECL_FUNCTION;
            result.is_pub = function->is_pub;
        } else if (structure != NULL) {
            result.kind = DECL_STRUCT;
            result.is_pub = structure->is_pub;
        } else if (enumeration != NULL) {
            result.kind = DECL_ENUM;
            result.is_pub = enumeration->is_pub;
        } else if (alias != NULL) {
            result.kind = DECL_ALIAS;
            result.is_pub = alias->is_pub;
        } else if (constant != NULL) {
            result.kind = DECL_CONST;
            result.is_pub = constant->is_pub;
        } else if (trait != NULL) {
            result.kind = DECL_TRAIT;
            result.is_pub = trait->is_pub;
        } else if (macro != NULL) {
            result.kind = DECL_MACRO;
            result.is_pub = macro->is_pub;
        }
        if (result.kind != DECL_NONE) {
            result.module = module;
            result.name = name;
            if (!external) {
                result.is_pub = 1;
            }
            return result;
        }
    }
    for (i = 0; i < module->program.uses.count; i++) {
        const FreyaUse *use =
            (const FreyaUse *)freya_vec_get(&module->program.uses, i);
        const Module *target;
        if (strcmp(use->as_name, name) != 0) {
            continue;
        }
        if (external && !use->is_pub) {
            continue;
        }
        target = find_import_in(loader, module, use->module_alias);
        if (target == NULL) {
            continue;
        }
        return resolve_decl(loader, target, use->name, 1, depth + 1);
    }
    return result;
}

static int is_param_name_in(const FreyaVec *params, const char *name) {
    size_t i;
    if (params == NULL || name == NULL) {
        return 0;
    }
    for (i = 0; i < params->count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(params, i);
        if (strcmp(param->name, name) == 0) {
            return 1;
        }
    }
    return 0;
}

static int is_param_name(Rewrite *rewrite, const char *name) {
    return is_param_name_in(rewrite->type_params, name) ||
           is_param_name_in(rewrite->extra_type_params, name);
}

static void rewrite_trait_ref(Rewrite *rewrite, const char **name,
                              const char **module_alias);

static void rewrite_type(Rewrite *rewrite, FreyaType *type) {
    size_t i;
    if (type == NULL) {
        return;
    }
    if (type->elem != NULL) {
        rewrite_type(rewrite, type->elem);
    }
    for (i = 0; i < type->type_args.count; i++) {
        rewrite_type(rewrite,
                     *(FreyaType **)freya_vec_get(&type->type_args, i));
    }
    for (i = 0; i < type->params.count; i++) {
        rewrite_type(rewrite,
                     *(FreyaType **)freya_vec_get(&type->params, i));
    }
    rewrite_type(rewrite, type->return_type);
    if (type->kind == FREYA_TYPE_DYN) {
        /* The trait name qualifies like a bound trait reference. */
        rewrite_trait_ref(rewrite, &type->struct_name,
                          &type->module_alias);
        return;
    }
    if ((type->kind != FREYA_TYPE_STRUCT &&
         type->kind != FREYA_TYPE_ENUM) ||
        type->struct_name == NULL) {
        return;
    }
    if (type->module_alias != NULL) {
        const Module *target = find_import(rewrite, type->module_alias);
        ResolvedDecl resolved = { DECL_NONE, NULL, NULL, 0 };
        if (target == NULL) {
            loader_diag(rewrite->loader, rewrite->module->path, type->span,
                        "unknown module");
            return;
        }
        resolved = resolve_decl(rewrite->loader, target,
                                type->struct_name, 1, 0);
        if (resolved.kind != DECL_STRUCT &&
            resolved.kind != DECL_ENUM && resolved.kind != DECL_ALIAS) {
            rewrite->loader->diags->current_file = rewrite->module->path;
            freya_diag_add(rewrite->loader->arena, rewrite->loader->diags,
                           type->span, "module '%s' has no type '%s'",
                           type->module_alias, type->struct_name);
            rewrite->loader->diags->current_file = NULL;
            rewrite->loader->failed = 1;
            return;
        }
        if (!resolved.is_pub) {
            rewrite->loader->diags->current_file = rewrite->module->path;
            freya_diag_add(rewrite->loader->arena, rewrite->loader->diags,
                           type->span,
                           "type '%s' is private in module '%s'",
                           type->struct_name, type->module_alias);
            rewrite->loader->diags->current_file = NULL;
            rewrite->loader->failed = 1;
            return;
        }
        if (resolved.kind == DECL_ENUM) {
            type->kind = FREYA_TYPE_ENUM;
        } else if (resolved.kind == DECL_STRUCT) {
            type->kind = FREYA_TYPE_STRUCT;
        }
        type->struct_name = qualified_name(rewrite->loader,
                                           resolved.module,
                                           resolved.name);
        type->module_alias = NULL;
        return;
    }
    if (is_param_name(rewrite, type->struct_name) &&
        type->type_args.count == 0) {
        return;
    }
    {
        ResolvedDecl resolved = resolve_decl(
            rewrite->loader, rewrite->module, type->struct_name, 0, 0);
        if (resolved.kind == DECL_ENUM) {
            type->kind = FREYA_TYPE_ENUM;
            type->struct_name = qualified_name(
                rewrite->loader, resolved.module, resolved.name);
            return;
        }
        if (resolved.kind == DECL_STRUCT ||
            resolved.kind == DECL_ALIAS) {
            type->struct_name = qualified_name(
                rewrite->loader, resolved.module, resolved.name);
            return;
        }
    }
    if (strcmp(type->struct_name, "Option") == 0 ||
               strcmp(type->struct_name, "JsonValue") == 0 ||
               strcmp(type->struct_name, "Result") == 0) {
        type->kind = FREYA_TYPE_ENUM;
    }
}

/* Qualifies a trait reference (bound or impl header) to the
   internal name of its declaration. Builtin traits keep their bare
   name; an unknown name is left for the checker to diagnose. */
static void rewrite_trait_ref(Rewrite *rewrite, const char **name,
                              const char **module_alias) {
    if (*name == NULL) {
        return;
    }
    if (*module_alias != NULL) {
        const Module *target = find_import(rewrite, *module_alias);
        ResolvedDecl resolved = { DECL_NONE, NULL, NULL, 0 };
        if (target == NULL) {
            return;
        }
        resolved = resolve_decl(rewrite->loader, target, *name, 1, 0);
        if (resolved.kind == DECL_TRAIT && resolved.is_pub) {
            *name = qualified_name(rewrite->loader, resolved.module,
                                   resolved.name);
            *module_alias = NULL;
        }
        return;
    }
    {
        ResolvedDecl resolved = resolve_decl(rewrite->loader,
                                             rewrite->module, *name, 0, 0);
        if (resolved.kind == DECL_TRAIT) {
            *name = qualified_name(rewrite->loader, resolved.module,
                                   resolved.name);
        }
    }
}

static void rewrite_bounds(Rewrite *rewrite, FreyaVec *params) {
    size_t i;
    size_t j;
    size_t k;
    if (params == NULL) {
        return;
    }
    for (i = 0; i < params->count; i++) {
        FreyaTypeParam *param =
            (FreyaTypeParam *)freya_vec_get(params, i);
        for (j = 0; j < param->bounds.count; j++) {
            FreyaBound *bound =
                (FreyaBound *)freya_vec_get(&param->bounds, j);
            rewrite_trait_ref(rewrite, &bound->trait_name,
                              &bound->module_alias);
            for (k = 0; k < bound->type_args.count; k++) {
                rewrite_type(rewrite,
                             *(FreyaType **)freya_vec_get(
                                 &bound->type_args, k));
            }
        }
    }
}


/* Qualifies enum/struct pattern names and recurses into nested
   patterns. */
static void rewrite_pattern(Rewrite *rewrite, FreyaPattern *pattern) {
    size_t i;
    if (pattern == NULL) {
        return;
    }
    if ((pattern->kind == FREYA_PATTERN_VARIANT ||
         pattern->kind == FREYA_PATTERN_STRUCT) &&
        pattern->qualifier != NULL) {
        DeclKind wanted = pattern->kind == FREYA_PATTERN_VARIANT
                              ? DECL_ENUM
                              : DECL_STRUCT;
        if (pattern->module_alias != NULL) {
            const Module *target =
                find_import(rewrite, pattern->module_alias);
            if (target != NULL) {
                ResolvedDecl resolved = resolve_decl(
                    rewrite->loader, target, pattern->qualifier, 1, 0);
                if (resolved.kind == wanted && resolved.is_pub) {
                    pattern->qualifier = qualified_name(
                        rewrite->loader, resolved.module, resolved.name);
                    pattern->module_alias = NULL;
                }
            }
        } else {
            ResolvedDecl resolved = resolve_decl(
                rewrite->loader, rewrite->module, pattern->qualifier, 0,
                0);
            if (resolved.kind == wanted) {
                pattern->qualifier = qualified_name(
                    rewrite->loader, resolved.module, resolved.name);
            }
        }
    }
    rewrite_pattern(rewrite, pattern->sub);
    for (i = 0; i < pattern->fields.count; i++) {
        rewrite_pattern(
            rewrite,
            ((FreyaPatternField *)freya_vec_get(&pattern->fields, i))
                ->pattern);
    }
    for (i = 0; i < pattern->elems.count; i++) {
        rewrite_pattern(rewrite,
                        *(FreyaPattern **)freya_vec_get(&pattern->elems,
                                                        i));
    }
}

/* Pushes every name a pattern binds as a local, so guard and arm
   rewriting does not misresolve bindings as module declarations.
   A bare name may still resolve to an enum variant in the checker;
   pushing it is harmless because variant patterns are not rewritten
   as value names. */
static void rewrite_push_pattern_bindings(Rewrite *rewrite,
                                          const FreyaPattern *pattern) {
    size_t i;
    if (pattern == NULL) {
        return;
    }
    if (pattern->kind == FREYA_PATTERN_BINDING ||
        pattern->kind == FREYA_PATTERN_NAME ||
        pattern->kind == FREYA_PATTERN_AT) {
        rewrite_push_local(rewrite, pattern->name);
    }
    rewrite_push_pattern_bindings(rewrite, pattern->sub);
    for (i = 0; i < pattern->fields.count; i++) {
        rewrite_push_pattern_bindings(
            rewrite,
            ((const FreyaPatternField *)freya_vec_get(&pattern->fields,
                                                      i))
                ->pattern);
    }
    for (i = 0; i < pattern->elems.count; i++) {
        rewrite_push_pattern_bindings(
            rewrite,
            *(FreyaPattern *const *)freya_vec_get(&pattern->elems, i));
    }
}

static void rewrite_stmt(Rewrite *rewrite, FreyaStmt *stmt);
static void rewrite_expr(Rewrite *rewrite, FreyaExpr *expr);
static void rewrite_block(Rewrite *rewrite, FreyaVec *body) {
    size_t mark = rewrite->locals.count;
    size_t i;
    for (i = 0; i < body->count; i++) {
        rewrite_stmt(rewrite, *(FreyaStmt **)freya_vec_get(body, i));
    }
    rewrite->locals.count = mark;
}
static void rewrite_function_body(Rewrite *rewrite, FreyaFunction *function) {
    size_t mark = rewrite->locals.count;
    size_t i;
    rewrite_type(rewrite, function->return_type);
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param = (FreyaParam *)freya_vec_get(&function->params, i);
        rewrite_type(rewrite, param->type);
        rewrite_expr(rewrite, param->default_value);
        rewrite_push_local(rewrite, param->name);
    }
    rewrite_block(rewrite, &function->body);
    rewrite->locals.count = mark;
}

static void rewrite_expr(Rewrite *rewrite, FreyaExpr *expr) {
    size_t i;
    if (expr == NULL) return;
    for (i = 0; i < expr->type_args.count; i++) {
        rewrite_type(rewrite, *(FreyaType **)freya_vec_get(&expr->type_args, i));
    }
    if (expr->kind == FREYA_EXPR_LAMBDA) {
        rewrite_function_body(rewrite, expr->lambda);
        return;
    }
    /* Do not rewrite a call callee name as a value; it is qualified
       below. Other left/right/args are ordinary expressions. */
    if (!(expr->kind == FREYA_EXPR_CALL && expr->left != NULL &&
          expr->left->kind == FREYA_EXPR_NAME)) {
        rewrite_expr(rewrite, expr->left);
    } else {
        for (i = 0; i < expr->left->type_args.count; i++) {
            rewrite_type(rewrite,
                *(FreyaType **)freya_vec_get(&expr->left->type_args, i));
        }
    }
    rewrite_expr(rewrite, expr->right);
    for (i = 0; i < expr->args.count; i++) {
        rewrite_expr(rewrite, *(FreyaExpr **)freya_vec_get(&expr->args, i));
    }
    for (i = 0; i < expr->fields.count; i++) {
        rewrite_expr(rewrite,
            ((FreyaFieldInit *)freya_vec_get(&expr->fields, i))->value);
    }
    for (i = 0; i < expr->arms.count; i++) {
        FreyaMatchArm *arm = (FreyaMatchArm *)freya_vec_get(&expr->arms, i);
        size_t mark = rewrite->locals.count;
        rewrite_pattern(rewrite, arm->pattern);
        rewrite_push_pattern_bindings(rewrite, arm->pattern);
        rewrite_expr(rewrite, arm->guard);
        rewrite_expr(rewrite, arm->value);
        rewrite->locals.count = mark;
    }
    if (expr->kind == FREYA_EXPR_METHOD_CALL && expr->left != NULL &&
        expr->left->kind == FREYA_EXPR_NAME &&
        !rewrite_is_local(rewrite, expr->left->text) &&
        find_import(rewrite, expr->left->text) != NULL) {
        loader_diag_module_dot(rewrite->loader,
                               rewrite->module->path, expr->span,
                               expr->left->text, expr->text);
        return;
    }
    if (expr->kind == FREYA_EXPR_NAME && !rewrite_is_local(rewrite, expr->text)) {
        ResolvedDecl resolved = resolve_decl(rewrite->loader,
                                             rewrite->module, expr->text,
                                             0, 0);
        if (resolved.kind == DECL_CONST) {
            expr->text = qualified_name(rewrite->loader, resolved.module,
                                        resolved.name);
        } else if (resolved.kind == DECL_FUNCTION) {
            expr->kind = FREYA_EXPR_FUNCTION_REF;
            expr->text = qualified_name(rewrite->loader, resolved.module,
                                        resolved.name);
        }
    }
    if (expr->kind == FREYA_EXPR_FUNCTION_REF) {
        if (expr->module_alias != NULL) {
            const Module *target = find_import(rewrite, expr->module_alias);
            ResolvedDecl resolved = { DECL_NONE, NULL, NULL, 0 };
            if (target != NULL) {
                resolved = resolve_decl(rewrite->loader, target,
                                        expr->text, 1, 0);
            }
            if (resolved.kind != DECL_FUNCTION || !resolved.is_pub) {
                loader_diag(rewrite->loader, rewrite->module->path, expr->span,
                            resolved.kind == DECL_FUNCTION ? "module function is private" : "module function is unknown");
                return;
            }
            expr->text = qualified_name(rewrite->loader,
                                                 resolved.module,
                                                 resolved.name);
            expr->module_alias = NULL;
        } else {
            ResolvedDecl resolved = resolve_decl(
                rewrite->loader, rewrite->module, expr->text,
                0, 0);
            if (resolved.kind == DECL_FUNCTION) {
                expr->text = qualified_name(
                    rewrite->loader, resolved.module, resolved.name);
            }
        }
    }
    if (expr->kind == FREYA_EXPR_ENUM_VARIANT) {
        if (expr->module_alias != NULL) {
            const Module *target = find_import(rewrite, expr->module_alias);
            ResolvedDecl resolved = { DECL_NONE, NULL, NULL, 0 };
            if (target != NULL) {
                resolved = resolve_decl(rewrite->loader, target,
                                        expr->resolved_name, 1, 0);
            }
            if ((resolved.kind != DECL_ENUM &&
                 resolved.kind != DECL_STRUCT) ||
                !resolved.is_pub) {
                loader_diag(rewrite->loader, rewrite->module->path, expr->span,
                            (resolved.kind == DECL_ENUM ||
                             resolved.kind == DECL_STRUCT)
                                ? "module type is private"
                                : "module type is unknown");
                return;
            }
            expr->resolved_name = qualified_name(rewrite->loader,
                                                 resolved.module,
                                                 resolved.name);
            expr->module_alias = NULL;
        } else if (strcmp(expr->resolved_name, "builtin") == 0) {
            /* builtin::name(...) is a native primitive call.
               The checker owns the signature table and the
               std-module-only rule. */
            FreyaExpr *name_expr = (FreyaExpr *)freya_arena_alloc(
                rewrite->loader->arena, sizeof *name_expr);
            memset(name_expr, 0, sizeof *name_expr);
            name_expr->kind = FREYA_EXPR_NAME;
            name_expr->span = expr->span;
            name_expr->text = expr->text;
            freya_vec_init(&name_expr->args, sizeof(FreyaExpr *));
            freya_vec_init(&name_expr->fields,
                           sizeof(FreyaFieldInit));
            freya_vec_init(&name_expr->type_args,
                           sizeof(FreyaType *));
            freya_vec_init(&name_expr->arms, sizeof(FreyaMatchArm));
            freya_vec_init(&name_expr->captures,
                           sizeof(FreyaCapture));
            freya_vec_init(&name_expr->arg_names,
                           sizeof(const char *));
            freya_vec_init(&name_expr->interp_parts,
                           sizeof(FreyaInterpPart));
            freya_vec_init(&name_expr->dyn_vtable,
                           sizeof(FreyaDynVtableEntry));
            name_expr->core_method = -1;
            name_expr->variant_index = (size_t)-1;
            expr->kind = FREYA_EXPR_CALL;
            expr->module_alias = "builtin";
            expr->left = name_expr;
            expr->resolved_name = NULL;
        } else if (find_import(rewrite, expr->resolved_name) !=
                   NULL) {
            /* alias::member: a module function call, a bare
               function reference, or a constant. The parser
               could not tell these from Enum::Variant. */
            const Module *target =
                find_import(rewrite, expr->resolved_name);
            ResolvedDecl resolved = resolve_decl(
                rewrite->loader, target, expr->text, 1, 0);
            if (resolved.kind == DECL_FUNCTION && resolved.is_pub &&
                (expr->qualified_call || expr->concise_application)) {
                FreyaExpr *name_expr = (FreyaExpr *)freya_arena_alloc(
                    rewrite->loader->arena, sizeof *name_expr);
                memset(name_expr, 0, sizeof *name_expr);
                name_expr->kind = FREYA_EXPR_NAME;
                name_expr->span = expr->span;
                name_expr->text = qualified_name(
                    rewrite->loader, resolved.module, resolved.name);
                freya_vec_init(&name_expr->args, sizeof(FreyaExpr *));
                freya_vec_init(&name_expr->fields,
                               sizeof(FreyaFieldInit));
                freya_vec_init(&name_expr->type_args,
                               sizeof(FreyaType *));
                freya_vec_init(&name_expr->arms,
                               sizeof(FreyaMatchArm));
                freya_vec_init(&name_expr->captures,
                               sizeof(FreyaCapture));
                freya_vec_init(&name_expr->arg_names,
                               sizeof(const char *));
                freya_vec_init(&name_expr->interp_parts,
                               sizeof(FreyaInterpPart));
                freya_vec_init(&name_expr->dyn_vtable,
                               sizeof(FreyaDynVtableEntry));
                name_expr->core_method = -1;
                name_expr->variant_index = (size_t)-1;
                expr->kind = FREYA_EXPR_CALL;
                expr->left = name_expr;
                expr->resolved_name = NULL;
            } else if (resolved.kind == DECL_FUNCTION &&
                       resolved.is_pub) {
                expr->kind = FREYA_EXPR_FUNCTION_REF;
                expr->text = qualified_name(rewrite->loader,
                                            resolved.module,
                                            resolved.name);
                expr->resolved_name = NULL;
            } else if (resolved.kind == DECL_CONST &&
                       resolved.is_pub && !expr->qualified_call) {
                expr->kind = FREYA_EXPR_NAME;
                expr->text = qualified_name(rewrite->loader,
                                            resolved.module,
                                            resolved.name);
                expr->resolved_name = NULL;
            } else {
                loader_diag(rewrite->loader, rewrite->module->path,
                            expr->span,
                            (resolved.kind == DECL_FUNCTION ||
                             resolved.kind == DECL_CONST)
                                ? "module member is private"
                                : "module member is unknown");
                return;
            }
        } else {
            ResolvedDecl resolved = resolve_decl(
                rewrite->loader, rewrite->module, expr->resolved_name,
                0, 0);
            if (resolved.kind == DECL_ENUM ||
                resolved.kind == DECL_STRUCT) {
                expr->resolved_name = qualified_name(
                    rewrite->loader, resolved.module, resolved.name);
            }
        }
    }
    if (expr->kind == FREYA_EXPR_CALL && expr->left != NULL &&
        expr->left->kind == FREYA_EXPR_NAME &&
        !rewrite_is_local(rewrite, expr->left->text) &&
        !(expr->module_alias != NULL &&
          strcmp(expr->module_alias, "builtin") == 0)) {
        if (expr->module_alias != NULL) {
            const Module *target = find_import(rewrite, expr->module_alias);
            ResolvedDecl resolved = { DECL_NONE, NULL, NULL, 0 };
            if (target != NULL) {
                resolved = resolve_decl(rewrite->loader, target,
                                        expr->left->text, 1, 0);
            }
            if (resolved.kind != DECL_FUNCTION || !resolved.is_pub) {
                loader_diag(rewrite->loader, rewrite->module->path, expr->span,
                            resolved.kind == DECL_FUNCTION ? "module function is private" : "module function is unknown");
                return;
            }
            expr->left->text = qualified_name(rewrite->loader,
                                              resolved.module,
                                              resolved.name);
            expr->module_alias = NULL;
        } else {
            ResolvedDecl resolved = resolve_decl(
                rewrite->loader, rewrite->module, expr->left->text, 0, 0);
            if (resolved.kind == DECL_FUNCTION) {
                expr->left->text = qualified_name(rewrite->loader,
                                                  resolved.module,
                                                  resolved.name);
            }
        }
    }
    if (expr->kind == FREYA_EXPR_STRUCT_LITERAL) {
        if (expr->module_alias != NULL) {
            const Module *target = find_import(rewrite, expr->module_alias);
            ResolvedDecl resolved = { DECL_NONE, NULL, NULL, 0 };
            if (target != NULL) {
                resolved = resolve_decl(rewrite->loader, target,
                                        expr->text, 1, 0);
            }
            if (resolved.kind != DECL_STRUCT || !resolved.is_pub) {
                loader_diag(rewrite->loader, rewrite->module->path, expr->span,
                            resolved.kind == DECL_STRUCT ? "module struct is private" : "module struct is unknown");
                return;
            }
            expr->text = qualified_name(rewrite->loader,
                                                 resolved.module,
                                                 resolved.name);
            expr->module_alias = NULL;
        } else {
            ResolvedDecl resolved = resolve_decl(
                rewrite->loader, rewrite->module, expr->text,
                0, 0);
            if (resolved.kind == DECL_STRUCT) {
                expr->text = qualified_name(
                    rewrite->loader, resolved.module, resolved.name);
            }
        }
    }
    if (expr->kind == FREYA_EXPR_FIELD && expr->text != NULL &&
        expr->left != NULL &&
        expr->left->kind == FREYA_EXPR_NAME &&
        !rewrite_is_local(rewrite, expr->left->text) &&
        find_import(rewrite, expr->left->text) != NULL) {
        loader_diag_module_dot(rewrite->loader,
                               rewrite->module->path, expr->span,
                               expr->left->text, expr->text);
    }
}

static void rewrite_stmt(Rewrite *rewrite, FreyaStmt *stmt) {
    size_t i;
    rewrite_type(rewrite, stmt->declared);
    for (i = 0; i < stmt->type_args.count; i++) {
        rewrite_type(rewrite, *(FreyaType **)freya_vec_get(&stmt->type_args, i));
    }
    if (stmt->kind == FREYA_STMT_LET || stmt->kind == FREYA_STMT_VAR) {
        if (stmt->bindings.count > 0) {
            rewrite_expr(rewrite, stmt->expr);
            for (i = 0; i < stmt->bindings.count; i++) {
                FreyaBinding *binding =
                    (FreyaBinding *)freya_vec_get(&stmt->bindings, i);
                rewrite_type(rewrite, binding->type);
                rewrite_push_local(rewrite, binding->name);
            }
        } else if (stmt->kind == FREYA_STMT_VAR && stmt->expr != NULL &&
            stmt->expr->kind == FREYA_EXPR_LAMBDA) {
            rewrite_push_local(rewrite, stmt->name);
            rewrite_expr(rewrite, stmt->expr);
        } else {
            rewrite_expr(rewrite, stmt->expr);
            rewrite_push_local(rewrite, stmt->name);
        }
        return;
    }
    rewrite_expr(rewrite, stmt->expr);
    rewrite_expr(rewrite, stmt->target);
    rewrite_expr(rewrite, stmt->range_end);
    for (i = 0; i < stmt->arms.count; i++) {
        FreyaMatchArm *arm = (FreyaMatchArm *)freya_vec_get(&stmt->arms, i);
        size_t mark = rewrite->locals.count;
        rewrite_pattern(rewrite, arm->pattern);
        rewrite_push_pattern_bindings(rewrite, arm->pattern);
        rewrite_expr(rewrite, arm->guard);
        rewrite_block(rewrite, &arm->body);
        rewrite->locals.count = mark;
    }
    for (i = 0; i < stmt->branches.count; i++) {
        FreyaBranch *branch = (FreyaBranch *)freya_vec_get(&stmt->branches, i);
        rewrite_expr(rewrite, branch->condition);
        rewrite_block(rewrite, &branch->body);
    }
    if (stmt->kind == FREYA_STMT_FOR) {
        size_t mark = rewrite->locals.count;
        rewrite_push_local(rewrite, stmt->name);
        rewrite_block(rewrite, &stmt->body);
        rewrite->locals.count = mark;
    } else if (stmt->body.count > 0) {
        rewrite_block(rewrite, &stmt->body);
    }
}

typedef struct {
    Loader *loader;
    Module *module;
} MacroResolveContext;

static const char *macro_resolver(void *context, const char *alias,
                                  const char *name, FreyaSpan span) {
    MacroResolveContext *resolve = (MacroResolveContext *)context;
    Loader *loader = resolve->loader;
    Module *module = resolve->module;
    ResolvedDecl resolved;
    if (alias != NULL) {
        const Module *target = find_import_in(loader, module, alias);
        if (target == NULL) {
            loader_diag(loader, module->path, span,
                        "macro invocation refers to unknown module "
                        "alias");
            return NULL;
        }
        resolved = resolve_decl(loader, target, name, 1, 0);
        if (resolved.kind != DECL_MACRO || !resolved.is_pub) {
            loader_diag(loader, module->path, span,
                        resolved.kind == DECL_MACRO
                            ? "module macro is private"
                            : "module macro is unknown");
            return NULL;
        }
    } else {
        resolved = resolve_decl(loader, module, name, 0, 0);
        if (resolved.kind != DECL_MACRO) {
            loader_diag(loader, module->path, span,
                        "unknown macro");
            return NULL;
        }
    }
    return qualified_name(loader, resolved.module, resolved.name);
}

static int load_program_common(FreyaArena *arena,
                               const char *entry_path,
                               const char *entry_source,
                               size_t entry_source_length,
                               const FreyaLoadPolicy *policy,
                               FreyaProgram *program_out,
                               FreyaDiagList *diags) {
    Loader loader;
    size_t entry_index = 0;
    size_t i;
    size_t j;
    int loaded;
    loader.arena = arena;
    loader.diags = diags;
    loader.failed = 0;
    loader.entry_source = entry_source;
    loader.entry_source_length = entry_source_length;
    loader.policy = policy;
    freya_vec_init(&loader.modules, sizeof(Module));
    freya_vec_init(&loader.stack, sizeof(size_t));
    freya_vec_init(&program_out->imports, sizeof(FreyaImport));
    freya_vec_init(&program_out->uses, sizeof(FreyaUse));
    freya_vec_init(&program_out->functions, sizeof(FreyaFunction));
    freya_vec_init(&program_out->structs, sizeof(FreyaStructDecl));
    freya_vec_init(&program_out->enums, sizeof(FreyaEnumDecl));
    freya_vec_init(&program_out->impls, sizeof(FreyaImplDecl));
    freya_vec_init(&program_out->traits, sizeof(FreyaTraitDecl));
    freya_vec_init(&program_out->aliases, sizeof(FreyaAliasDecl));
    freya_vec_init(&program_out->constants, sizeof(FreyaConstDecl));
    freya_vec_init(&program_out->macros, sizeof(FreyaMacroDecl));
    freya_vec_init(&program_out->item_macros, sizeof(FreyaItemMacro));
    freya_vec_init(&program_out->comptime_functions,
                   sizeof(FreyaComptimeDecl));
    freya_comptime_register();

    loaded = load_module(&loader, normalize_path(&loader, entry_path),
                         NULL, NULL, freya_span_make(0, 0, 1, 1), NULL, 0,
                         &entry_index);
    if (loaded < 0) {
        return 2;
    }
    if (!loaded || loader.failed ||
        freya_diag_has_errors(diags)) {
        return 1;
    }

    /* Alias collisions with own declarations would make qualified
       access ambiguous. */
    for (i = 0; i < loader.modules.count; i++) {
        Module *module = (Module *)freya_vec_get(&loader.modules, i);
        for (j = 0; j < module->program.imports.count; j++) {
            const FreyaImport *import = (const FreyaImport *)freya_vec_get(
                &module->program.imports, j);
            if (find_own_function(module, import->alias) != NULL ||
                find_own_struct(module, import->alias) != NULL ||
                find_own_enum(module, import->alias) != NULL ||
                find_own_trait(module, import->alias) != NULL) {
                diags->current_file = module->path;
                freya_diag_add(arena, diags, import->span,
                               "module alias '%s' collides with a "
                               "declaration in this module",
                               import->alias);
                diags->current_file = NULL;
                loader.failed = 1;
            }
        }
    }
    if (loader.failed) {
        return 1;
    }

    /* Validate use/pub use bindings: the alias must be imported,
       the target must be a public declaration (possibly through a
       pub use chain), and the bound name must not collide. */
    for (i = 0; i < loader.modules.count; i++) {
        Module *module = (Module *)freya_vec_get(&loader.modules, i);
        for (j = 0; j < module->program.uses.count; j++) {
            const FreyaUse *use = (const FreyaUse *)freya_vec_get(
                &module->program.uses, j);
            const Module *target =
                find_import_in(&loader, module, use->module_alias);
            size_t k;
            diags->current_file = module->path;
            if (target == NULL) {
                freya_diag_add(arena, diags, use->span,
                               "use refers to unknown module alias "
                               "'%s'",
                               use->module_alias);
                loader.failed = 1;
            } else {
                ResolvedDecl resolved =
                    resolve_decl(&loader, target, use->name, 1, 0);
                if (resolved.kind == DECL_NONE) {
                    freya_diag_add(arena, diags, use->span,
                                   "module '%s' has no declaration "
                                   "'%s'",
                                   use->module_alias, use->name);
                    loader.failed = 1;
                } else if (!resolved.is_pub) {
                    freya_diag_add(
                        arena, diags, use->span,
                        "declaration '%s' is private in module '%s'; "
                        "%s cannot %s it",
                        use->name, use->module_alias,
                        use->is_pub ? "pub use" : "use",
                        use->is_pub ? "re-export" : "import");
                    loader.failed = 1;
                }
            }
            if (find_own_function(module, use->as_name) != NULL ||
                find_own_struct(module, use->as_name) != NULL ||
                find_own_enum(module, use->as_name) != NULL ||
                find_own_trait(module, use->as_name) != NULL ||
                find_own_alias(module, use->as_name) != NULL ||
                find_own_const(module, use->as_name) != NULL ||
                find_import_in(&loader, module, use->as_name) != NULL) {
                freya_diag_add(arena, diags, use->span,
                               "use name '%s' collides with a "
                               "declaration or module alias in this "
                               "module",
                               use->as_name);
                loader.failed = 1;
            }
            for (k = 0; k < j; k++) {
                const FreyaUse *earlier = (const FreyaUse *)freya_vec_get(
                    &module->program.uses, k);
                if (strcmp(earlier->as_name, use->as_name) == 0) {
                    freya_diag_add(arena, diags, use->span,
                                   "use name '%s' is bound twice",
                                   use->as_name);
                    loader.failed = 1;
                }
            }
            diags->current_file = NULL;
        }
    }
    if (loader.failed) {
        return 1;
    }

    /* Merge macro declarations first, then expand invocations
       in each module before rewriting: transcriber identifiers
       resolve at the call site and qualify like source names,
       and a pub macro is invocable through an import alias or a
       use binding. */
    for (i = 0; i < loader.modules.count; i++) {
        Module *module = (Module *)freya_vec_get(&loader.modules, i);
        for (j = 0; j < module->program.macros.count; j++) {
            FreyaMacroDecl *decl = (FreyaMacroDecl *)freya_vec_get(
                &module->program.macros, j);
            size_t k;
            if (find_own_function(module, decl->name) != NULL ||
                find_own_struct(module, decl->name) != NULL ||
                find_own_enum(module, decl->name) != NULL ||
                find_own_trait(module, decl->name) != NULL ||
                find_own_alias(module, decl->name) != NULL ||
                find_own_const(module, decl->name) != NULL) {
                loader_diag(&loader, module->path, decl->span,
                            "macro name collides with another "
                            "declaration in this module");
            }
            for (k = 0; k < j; k++) {
                const FreyaMacroDecl *earlier =
                    (const FreyaMacroDecl *)freya_vec_get(
                        &module->program.macros, k);
                if (strcmp(earlier->name, decl->name) == 0) {
                    loader_diag(&loader, module->path, decl->span,
                                "macro is declared twice in this "
                                "module");
                }
            }
            {
                /* The module copy keeps its written name for
                   resolution; the merged copy is qualified. */
                FreyaMacroDecl merged = *decl;
                merged.name =
                    qualified_name(&loader, module, decl->name);
                merged.file = decl->file != NULL ? decl->file : module->path;
                /* Comptime helpers of the defining module ride
                   along so a cross-module AST macro can call
                   them at expansion time. */
                merged.comptime_helpers =
                    module->program.comptime_functions;
                FREYA_VEC_PUSH(arena, &program_out->macros,
                               FreyaMacroDecl, merged);
            }
        }
    }
    if (loader.failed) {
        return 1;
    }
    for (i = 0; i < loader.modules.count; i++) {
        Module *module = (Module *)freya_vec_get(&loader.modules, i);
        MacroResolveContext context;
        context.loader = &loader;
        context.module = module;
        diags->current_file = module->path;
        if (!freya_expand_macros_with(arena, &module->program,
                                      program_out,
                                      macro_resolver, &context,
                                      diags)) {
            loader.failed = 1;
        }
        diags->current_file = NULL;
        if (loader.failed) {
            return 1;
        }
    }

    /* Rewrite references to internal qualified names, then merge. */
    for (i = 0; i < loader.modules.count; i++) {
        Module *module = (Module *)freya_vec_get(&loader.modules, i);
        Rewrite rewrite;
        rewrite.loader = &loader;
        rewrite.module = module;
        rewrite.type_params = NULL;
        rewrite.extra_type_params = NULL;
        freya_vec_init(&rewrite.locals, sizeof(const char *));
        for (j = 0; j < module->program.aliases.count; j++) {
            FreyaAliasDecl *decl = (FreyaAliasDecl *)freya_vec_get(
                &module->program.aliases, j);
            rewrite.type_params = NULL;
            rewrite_type(&rewrite, decl->type);
        }
        for (j = 0; j < module->program.constants.count; j++) {
            FreyaConstDecl *decl = (FreyaConstDecl *)freya_vec_get(
                &module->program.constants, j);
            rewrite.type_params = NULL;
            rewrite_type(&rewrite, decl->type);
            rewrite_expr(&rewrite, decl->value);
        }
        for (j = 0; j < module->program.structs.count; j++) {
            FreyaStructDecl *decl = (FreyaStructDecl *)freya_vec_get(
                &module->program.structs, j);
            size_t k;
            if (decl->is_builtin) continue;
            rewrite.type_params = &decl->type_params;
            rewrite_bounds(&rewrite, &decl->type_params);
            for (k = 0; k < decl->fields.count; k++) {
                rewrite_type(&rewrite,
                             ((FreyaStructField *)freya_vec_get(
                                  &decl->fields, k))
                                 ->type);
            }
        }
        for (j = 0; j < module->program.enums.count; j++) {
            FreyaEnumDecl *decl = (FreyaEnumDecl *)freya_vec_get(
                &module->program.enums, j);
            size_t k;
            if (decl->is_builtin) {
                continue;
            }
            rewrite.type_params = &decl->type_params;
            rewrite.extra_type_params = NULL;
            rewrite_bounds(&rewrite, &decl->type_params);
            for (k = 0; k < decl->variants.count; k++) {
                rewrite_type(&rewrite,
                             ((FreyaEnumVariant *)freya_vec_get(
                                  &decl->variants, k))
                                 ->payload);
            }
        }
        for (j = 0; j < module->program.traits.count; j++) {
            FreyaTraitDecl *decl = (FreyaTraitDecl *)freya_vec_get(
                &module->program.traits, j);
            size_t k;
            if (decl->is_builtin) {
                continue;
            }
            rewrite.type_params = &decl->type_params;
            rewrite.extra_type_params = NULL;
            rewrite_bounds(&rewrite, &decl->type_params);
            for (k = 0; k < decl->supertraits.count; k++) {
                FreyaBound *bound = (FreyaBound *)freya_vec_get(
                    &decl->supertraits, k);
                size_t a;
                rewrite_trait_ref(&rewrite, &bound->trait_name,
                                  &bound->module_alias);
                for (a = 0; a < bound->type_args.count; a++) {
                    rewrite_type(&rewrite,
                                 *(FreyaType **)freya_vec_get(
                                     &bound->type_args, a));
                }
            }
            for (k = 0; k < decl->methods.count; k++) {
                FreyaFunction *method = (FreyaFunction *)freya_vec_get(
                    &decl->methods, k);
                rewrite.type_params = &decl->type_params;
                rewrite.extra_type_params = NULL;
                rewrite_bounds(&rewrite, &method->type_params);
                rewrite_function_body(&rewrite, method);
            }
        }
        for (j = 0; j < module->program.impls.count; j++) {
            FreyaImplDecl *impl = (FreyaImplDecl *)freya_vec_get(
                &module->program.impls, j);
            size_t k;
            rewrite.type_params = &impl->type_params;
            rewrite.extra_type_params = NULL;
            rewrite_bounds(&rewrite, &impl->type_params);
            rewrite_trait_ref(&rewrite, &impl->trait_name,
                              &impl->trait_module_alias);
            for (k = 0; k < impl->trait_args.count; k++) {
                rewrite_type(&rewrite,
                             *(FreyaType **)freya_vec_get(
                                 &impl->trait_args, k));
            }
            rewrite_type(&rewrite, impl->receiver);
            for (k = 0; k < impl->methods.count; k++) {
                FreyaFunction *method = (FreyaFunction *)freya_vec_get(
                    &impl->methods, k);
                rewrite.type_params = &method->type_params;
                rewrite.extra_type_params = &impl->type_params;
                rewrite_bounds(&rewrite, &method->type_params);
                rewrite_function_body(&rewrite, method);
            }
            rewrite.extra_type_params = NULL;
        }
        for (j = 0; j < module->program.functions.count; j++) {
            FreyaFunction *function = (FreyaFunction *)freya_vec_get(
                &module->program.functions, j);
            rewrite.type_params = &function->type_params;
            rewrite.extra_type_params = NULL;
            rewrite_bounds(&rewrite, &function->type_params);
            rewrite_function_body(&rewrite, function);
        }
        rewrite.type_params = NULL;
        rewrite.extra_type_params = NULL;
    }
    if (loader.failed) {
        return 1;
    }
    /* One copy of each builtin declaration for the merged program. */
    {
        Module *entry = (Module *)freya_vec_get(&loader.modules, 0);
        size_t k;
        for (k = 0; k < entry->program.enums.count; k++) {
            FreyaEnumDecl *decl = (FreyaEnumDecl *)freya_vec_get(
                &entry->program.enums, k);
            if (decl->is_builtin) {
                FREYA_VEC_PUSH(arena, &program_out->enums, FreyaEnumDecl,
                               *decl);
            }
        }
        for (k = 0; k < entry->program.structs.count; k++) {
            FreyaStructDecl *decl = (FreyaStructDecl *)freya_vec_get(
                &entry->program.structs, k);
            if (decl->is_builtin) {
                FREYA_VEC_PUSH(arena, &program_out->structs,
                               FreyaStructDecl, *decl);
            }
        }
        for (k = 0; k < entry->program.traits.count; k++) {
            FreyaTraitDecl *decl = (FreyaTraitDecl *)freya_vec_get(
                &entry->program.traits, k);
            if (decl->is_builtin) {
                FREYA_VEC_PUSH(arena, &program_out->traits,
                               FreyaTraitDecl, *decl);
            }
        }
    }
    for (i = 0; i < loader.modules.count; i++) {
        Module *module = (Module *)freya_vec_get(&loader.modules, i);
        for (j = 0; j < module->program.structs.count; j++) {
            FreyaStructDecl *decl = (FreyaStructDecl *)freya_vec_get(
                &module->program.structs, j);
            if (decl->is_builtin) continue;
            decl->name = qualified_name(&loader, module, decl->name);
            if (decl->file == NULL) decl->file = module->path;
            FREYA_VEC_PUSH(arena, &program_out->structs, FreyaStructDecl,
                           *decl);
        }
        for (j = 0; j < module->program.enums.count; j++) {
            FreyaEnumDecl *decl = (FreyaEnumDecl *)freya_vec_get(
                &module->program.enums, j);
            if (decl->is_builtin) {
                continue;
            }
            decl->name = qualified_name(&loader, module, decl->name);
            if (decl->file == NULL) decl->file = module->path;
            FREYA_VEC_PUSH(arena, &program_out->enums, FreyaEnumDecl,
                           *decl);
        }
        for (j = 0; j < module->program.traits.count; j++) {
            FreyaTraitDecl *decl = (FreyaTraitDecl *)freya_vec_get(
                &module->program.traits, j);
            size_t k;
            if (decl->is_builtin) {
                continue;
            }
            decl->name = qualified_name(&loader, module, decl->name);
            if (decl->file == NULL) decl->file = module->path;
            for (k = 0; k < decl->methods.count; k++) {
                FreyaFunction *method =
                    (FreyaFunction *)freya_vec_get(&decl->methods, k);
                if (method->file == NULL) {
                    method->file = module->path;
                }
            }
            FREYA_VEC_PUSH(arena, &program_out->traits, FreyaTraitDecl,
                           *decl);
        }
        for (j = 0; j < module->program.impls.count; j++) {
            FreyaImplDecl *impl = (FreyaImplDecl *)freya_vec_get(
                &module->program.impls, j);
            size_t k;
            if (impl->file == NULL) impl->file = module->path;
            for (k = 0; k < impl->methods.count; k++) {
                FreyaFunction *method =
                    (FreyaFunction *)freya_vec_get(&impl->methods, k);
                if (method->file == NULL) {
                    method->file = module->path;
                }
            }
            FREYA_VEC_PUSH(arena, &program_out->impls, FreyaImplDecl,
                           *impl);
        }
        for (j = 0; j < module->program.functions.count; j++) {
            FreyaFunction *function = (FreyaFunction *)freya_vec_get(
                &module->program.functions, j);
            function->name =
                qualified_name(&loader, module, function->name);
            if (function->file == NULL) function->file = module->path;
            function->in_entry_module = i == 0;
            FREYA_VEC_PUSH(arena, &program_out->functions, FreyaFunction,
                           *function);
        }
        for (j = 0; j < module->program.aliases.count; j++) {
            FreyaAliasDecl *decl = (FreyaAliasDecl *)freya_vec_get(
                &module->program.aliases, j);
            decl->name = qualified_name(&loader, module, decl->name);
            if (decl->file == NULL) decl->file = module->path;
            FREYA_VEC_PUSH(arena, &program_out->aliases, FreyaAliasDecl,
                           *decl);
        }
        for (j = 0; j < module->program.constants.count; j++) {
            FreyaConstDecl *decl = (FreyaConstDecl *)freya_vec_get(
                &module->program.constants, j);
            decl->name = qualified_name(&loader, module, decl->name);
            if (decl->file == NULL) decl->file = module->path;
            FREYA_VEC_PUSH(arena, &program_out->constants, FreyaConstDecl,
                           *decl);
        }
    }
    if (loader.failed || freya_diag_has_errors(diags)) {
        return 1;
    }
    return 0;
}

int freya_load_program(FreyaArena *arena, const char *entry_path,
                       FreyaProgram *program_out, FreyaDiagList *diags) {
    return load_program_common(arena, entry_path, NULL, 0, NULL,
                               program_out, diags);
}

int freya_load_program_source(FreyaArena *arena, const char *name,
                              const char *source, size_t length,
                              FreyaProgram *program_out,
                              FreyaDiagList *diags) {
    return load_program_common(arena, name, source, length, NULL,
                               program_out, diags);
}

int freya_load_program_with_policy(FreyaArena *arena,
                                   const char *entry_path,
                                   const FreyaLoadPolicy *policy,
                                   FreyaProgram *program_out,
                                   FreyaDiagList *diags) {
    return load_program_common(arena, entry_path, NULL, 0, policy,
                               program_out, diags);
}
