#include "module/loader_internal.h"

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

/* Import path resolution: relative and vendored modules,
   typed companions, and the standard library search. */

char *freya_loader_read_file(const char *path, size_t *length) {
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

const char *freya_loader_resolve_import_path(Loader *loader,
                                       const char *importer_path,
                                       const char *import_path) {
    const char *slash = freya_loader_find_last_separator(importer_path);
    if (slash == NULL) {
        return freya_loader_normalize_path(loader, import_path);
    }
    return freya_loader_normalize_path(
        loader,
        freya_loader_arena_join(loader, importer_path,
                   (size_t)(slash - importer_path), '/', import_path,
                   strlen(import_path)));
}


/* Standard library modules written in Freya live in a std/
   directory and are imported as "std/<name>". The search
   order is documented at freya_loader_resolve_std_path
   below: $FREYA_STD, the Bazel runfiles tree, the executable
   directory and its ancestors (std/ and share/freya/std/ at
   each level, covering both the MSI install folder and the
   bin/ archive layout), the runfiles manifest, then ./std.
   The first candidate that exists wins; when none exists
   the import is an error naming every root searched, never
   a silent relative-file fallback. */
int freya_loader_file_exists(const char *path) {
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return 0;
    }
    fclose(file);
    return 1;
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


/* Module resolution. An import names a module, not a file:
   import "std/strings" as strings. The extension may be
   written ("std/strings.frey", "std/strings.typed.frey") or
   omitted; every form resolves to the same module. A module
   is the merge of the files that exist beside each other:

     <base>.frey         Freya implementation
     <base>.typed.frey   typed surface for native hot paths
     <base>/mod.frey     directory (package) module, with an
     <base>/mod.typed.frey optional typed companion

   File and directory forms in the same location are
   ambiguous and an error naming both. A name defined in
   both merged files is an error naming both files; the
   typed companion adds declarations, never overrides. */
static const char *with_suffix(Loader *loader, const char *base,
                               const char *suffix) {
    return freya_loader_arena_join(loader, base, strlen(base), '\0', suffix,
                      strlen(suffix));
}

/* Probes one base path. Returns 1 when a module exists there,
   0 when nothing does, and -1 when file and directory forms
   both exist (ambiguous). */
int freya_loader_probe_module(Loader *loader, const char *base,
                        ModuleFiles *files) {
    const char *plain = with_suffix(loader, base, ".frey");
    const char *typed = with_suffix(loader, base, ".typed.frey");
    const char *mod_base = with_suffix(loader, base, "/mod");
    const char *mod = with_suffix(loader, mod_base, ".frey");
    const char *mod_typed =
        with_suffix(loader, mod_base, ".typed.frey");
    int have_plain = freya_loader_source_exists(loader, plain);
    int have_typed = freya_loader_source_exists(loader, typed);
    int have_mod = freya_loader_source_exists(loader, mod);
    int have_mod_typed =
        freya_loader_source_exists(loader, mod_typed);
    files->primary = NULL;
    files->companion = NULL;
    if ((have_plain || have_typed) && (have_mod || have_mod_typed)) {
        return -1;
    }
    if (have_plain || have_typed) {
        files->primary = have_plain ? plain : typed;
        files->companion =
            have_plain && have_typed ? typed : NULL;
        return 1;
    }
    if (have_mod || have_mod_typed) {
        files->primary = have_mod ? mod : mod_typed;
        files->companion =
            have_mod && have_mod_typed ? mod_typed : NULL;
        return 1;
    }
    return 0;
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
       executable through sysctl, as the build daemon
       already does. */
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

int freya_loader_is_std_import(const char *path) {
    return strncmp(path, "std/", 4) == 0;
}

/* The part after "std/" must stay inside the std directory: no
   empty, ".", or ".." components. */
int freya_loader_std_rest_is_safe(const char *rest) {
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
    const char *mod = manifest_lookup(
        loader, manifest_path, with_suffix(loader, rest, "/mod.frey"));
    const char *mod_typed = manifest_lookup(
        loader, manifest_path,
        with_suffix(loader, rest, "/mod.typed.frey"));
    files->primary = NULL;
    files->companion = NULL;
    if ((plain != NULL || typed != NULL) &&
        (mod != NULL || mod_typed != NULL)) {
        return -1;
    }
    if (plain != NULL || typed != NULL) {
        files->primary = plain != NULL ? plain : typed;
        files->companion =
            plain != NULL && typed != NULL ? typed : NULL;
        return 1;
    }
    if (mod != NULL || mod_typed != NULL) {
        files->primary = mod != NULL ? mod : mod_typed;
        files->companion =
            mod != NULL && mod_typed != NULL ? mod_typed : NULL;
        return 1;
    }
    return 0;
}

const char *freya_loader_std_env_note(void) {
    const char *env_dir = getenv("FREYA_STD");
    if (env_dir == NULL) {
        return "; FREYA_STD is not set";
    }
    if (env_dir[0] == '\0') {
        return "; FREYA_STD is empty and was treated as unset";
    }
    return "";
}

/* One probed std root, recorded for the not-found diagnostic
   so it names the exact paths searched, in order. */
static int probe_std_root(Loader *loader, FreyaVec *searched,
                          const char *root, const char *rest,
                          ModuleFiles *files) {
    const char *normalized =
        freya_loader_normalize_path(loader, root);
    FREYA_VEC_PUSH(loader->arena, searched, const char *,
                   normalized);
    return freya_loader_probe_module(
        loader, freya_loader_join_path(loader, normalized, rest),
        files);
}

static const char *join_searched(Loader *loader, FreyaVec *searched) {
    size_t total = 1;
    size_t i;
    char *buffer;
    char *at;
    for (i = 0; i < searched->count; i++) {
        const char *root =
            *(const char **)freya_vec_get(searched, i);
        size_t length = strlen(root) + (i > 0 ? 2 : 0);
        if (length > SIZE_MAX - total) {
            freya_oom();
        }
        total += length;
    }
    buffer = (char *)freya_arena_alloc(loader->arena, total);
    at = buffer;
    for (i = 0; i < searched->count; i++) {
        const char *root =
            *(const char **)freya_vec_get(searched, i);
        size_t length = strlen(root);
        if (i > 0) {
            *at++ = ',';
            *at++ = ' ';
        }
        memcpy(at, root, length);
        at += length;
    }
    *at = '\0';
    return buffer;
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

/* Resolves a std module base (the part after "std/", extension
   already stripped) against the std roots in order. The first
   root holding any form of the module wins whole: the Freya
   file and its typed companion always come from one root,
   never merged across roots. Returns freya_loader_probe_module's
   codes; *searched_out (when non-NULL) receives the probed
   roots in order, for the not-found diagnostic.

   Root order:
   1. $FREYA_STD, when set and non-empty. An empty value is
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
                                  const char **searched_out) {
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
    freya_vec_init(&searched, sizeof(const char *));
    if (env_dir != NULL && env_dir[0] != '\0') {
        found = probe_std_root(loader, &searched, env_dir, rest,
                               files);
        if (found != 0) {
            goto done;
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
            found = probe_std_root(
                loader, &searched,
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
                    loader, &searched,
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
                loader, &searched,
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
            if (found != 0) {
                goto done;
            }
        }
    }
    found = probe_std_root(loader, &searched, "std", rest, files);
done:
    if (searched_out != NULL) {
        *searched_out = join_searched(loader, &searched);
    }
    return found;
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
