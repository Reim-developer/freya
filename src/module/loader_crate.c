#include "module/loader_internal.h"

/* Crate-qualified module resolution through the declared
   project graph.

   A crate import names a crate and modules under it, never a
   path relative to the importing file:

       import core::net::http as http
       import greeter as greeter

   The crates of a project are declared explicitly in
   deps.frey, beside build.frey at the project root. The file
   is data, not a program: one pub const per crate naming its
   root module file, relative to deps.frey itself.

       pub const core: string = "lib/core.frey"
       pub const greeter: string = "vendor/greeter/lib.frey"

   The build graph (build.frey) declares targets and their
   dependencies; deps.frey declares which crate names those
   targets may import and where each crate root lives. The
   loader discovers the nearest deps.frey at or above the
   importing file, so a vendored crate carrying its own
   deps.frey resolves its imports against its own graph, and
   moving a module inside a crate never rewrites its imports.
   std is the one builtin crate: import std::strings as
   strings resolves against the standard library locations.

   Submodules live beside the crate root file, as in Rust:
   core::net::http with root lib/core.frey is lib/net/http
   probed as a file module, a typed companion, or a directory
   module, with the same ambiguity rule as relative imports. */

static int file_exists(const char *path) {
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return 0;
    }
    fclose(file);
    return 1;
}

static void graph_diag(Loader *loader, const char *deps_path,
                       FreyaSpan span, const char *message) {
    loader->diags->current_file = deps_path;
    freya_diag_add(loader->arena, loader->diags, span, "%s", message);
    loader->diags->current_file = NULL;
    loader->failed = 1;
}

/* A root path stays inside the project: relative, no ".."
   component, and naming a module (the .frey extension may be
   written or omitted, as in a string import). Returns the
   module base relative to deps.frey, or NULL. */
static const char *crate_root_base(Loader *loader, const char *root) {
    const char *cursor = root;
    if (root[0] == '\0' || freya_loader_is_absolute_import(root)) {
        return NULL;
    }
    while (*cursor != '\0') {
        const char *slash = strchr(cursor, '/');
        size_t length =
            slash == NULL ? strlen(cursor) : (size_t)(slash - cursor);
        if (length == 0 ||
            (length == 1 && cursor[0] == '.') ||
            (length == 2 && cursor[0] == '.' && cursor[1] == '.')) {
            return NULL;
        }
        if (slash == NULL) {
            break;
        }
        cursor = slash + 1;
    }
    return freya_loader_import_base(loader, root);
}

/* Declaration kinds deps.frey may not carry. The parser adds
   builtin structs, enums, and traits to every program; those
   are not declarations the author wrote and are skipped. */
static void reject_non_crate_declarations(Loader *loader,
                                          CrateGraph *graph,
                                          const FreyaProgram *program) {
    static const struct {
        size_t vec_offset;
        long builtin_offset;
        const char *kind;
    } TABLES[] = {
        {offsetof(FreyaProgram, imports), -1, "an import"},
        {offsetof(FreyaProgram, uses), -1, "a use binding"},
        {offsetof(FreyaProgram, functions), -1, "a function"},
        {offsetof(FreyaProgram, structs),
         (long)offsetof(FreyaStructDecl, is_builtin), "a struct"},
        {offsetof(FreyaProgram, enums),
         (long)offsetof(FreyaEnumDecl, is_builtin), "an enum"},
        {offsetof(FreyaProgram, impls), -1, "an impl block"},
        {offsetof(FreyaProgram, traits),
         (long)offsetof(FreyaTraitDecl, is_builtin), "a trait"},
        {offsetof(FreyaProgram, aliases), -1, "a type alias"},
        {offsetof(FreyaProgram, macros), -1, "a macro"},
        {offsetof(FreyaProgram, item_macros), -1, "a macro"},
        {offsetof(FreyaProgram, comptime_functions), -1,
         "a comptime function"},
    };
    size_t t;
    for (t = 0; t < sizeof TABLES / sizeof TABLES[0]; t++) {
        const FreyaVec *vec = (const FreyaVec *)(
            (const char *)program + TABLES[t].vec_offset);
        size_t i;
        for (i = 0; i < vec->count; i++) {
            const void *item = freya_vec_get(vec, i);
            char message[320];
            if (TABLES[t].builtin_offset >= 0 &&
                *(const int *)((const char *)item +
                               TABLES[t].builtin_offset)) {
                continue;
            }
            /* Every declaration struct carries name then span;
               imports carry path, alias, span, and uses carry
               module_alias, name, as_name, span. */
            snprintf(message, sizeof message,
                     "deps.frey declares crates only, one "
                     "'pub const <crate>: string = \"<root>\"' per "
                     "crate; %s is not a crate declaration",
                     TABLES[t].kind);
            graph_diag(loader, graph->deps_path,
                       freya_span_make(0, 0, 1, 1), message);
            graph->failed = 1;
            return;
        }
    }
}

static CrateGraph *parse_crate_graph(Loader *loader,
                                     const char *deps_path,
                                     const char *dir) {
    CrateGraph *graph =
        (CrateGraph *)freya_arena_alloc(loader->arena, sizeof *graph);
    size_t length = 0;
    char *source;
    FreyaLexResult lexed;
    FreyaParseResult parsed;
    size_t i;
    memset(graph, 0, sizeof *graph);
    graph->deps_path = deps_path;
    graph->dir = dir;
    freya_vec_init(&graph->crates, sizeof(CrateDecl));
    FREYA_VEC_PUSH(loader->arena, &loader->graphs, CrateGraph *, graph);

    source = freya_loader_read_file(deps_path, &length);
    if (source == NULL) {
        graph_diag(loader, deps_path, freya_span_make(0, 0, 1, 1),
                   "cannot read deps.frey");
        graph->failed = 1;
        return graph;
    }
    loader->diags->current_file = deps_path;
    lexed = freya_lex(loader->arena, source, length, loader->diags);
    parsed = freya_parse(loader->arena, &lexed, loader->diags);
    loader->diags->current_file = NULL;
    free(source);
    if (freya_diag_has_errors(loader->diags)) {
        loader->failed = 1;
        graph->failed = 1;
        return graph;
    }
    reject_non_crate_declarations(loader, graph, &parsed.program);
    for (i = 0; i < parsed.program.constants.count; i++) {
        const FreyaConstDecl *decl = (const FreyaConstDecl *)freya_vec_get(
            &parsed.program.constants, i);
        char message[512];
        const char *base;
        size_t j;
        if (!decl->is_pub || decl->type == NULL ||
            decl->type->kind != FREYA_TYPE_STRING ||
            decl->value == NULL ||
            decl->value->kind != FREYA_EXPR_STRING ||
            decl->value->text_length != strlen(decl->value->text)) {
            snprintf(message, sizeof message,
                     "crate '%s' must be declared as 'pub const %s: "
                     "string = \"<root module file>\"'",
                     decl->name, decl->name);
            graph_diag(loader, deps_path, decl->span, message);
            graph->failed = 1;
            continue;
        }
        if (strcmp(decl->name, "std") == 0) {
            graph_diag(loader, deps_path, decl->span,
                       "crate name 'std' is reserved for the "
                       "standard library");
            graph->failed = 1;
            continue;
        }
        base = crate_root_base(loader, decl->value->text);
        if (base == NULL) {
            snprintf(message, sizeof message,
                     "crate '%s' root '%s' must be a module path "
                     "inside the project, relative to deps.frey "
                     "with no '..' component",
                     decl->name, decl->value->text);
            graph_diag(loader, deps_path, decl->span, message);
            graph->failed = 1;
            continue;
        }
        for (j = 0; j < graph->crates.count; j++) {
            const CrateDecl *other =
                (const CrateDecl *)freya_vec_get(&graph->crates, j);
            if (strcmp(other->name, decl->name) == 0) {
                snprintf(message, sizeof message,
                         "crate '%s' is declared twice in "
                         "deps.frey (roots '%s' and '%s'); a crate "
                         "name denotes one root",
                         decl->name, other->root_base, base);
                graph_diag(loader, deps_path, decl->span, message);
                graph->failed = 1;
                break;
            }
        }
        if (j < graph->crates.count) {
            continue;
        }
        {
            CrateDecl crate;
            crate.name = decl->name;
            crate.root_base = base;
            FREYA_VEC_PUSH(loader->arena, &graph->crates, CrateDecl,
                           crate);
        }
    }
    return graph;
}

/* The nearest deps.frey at or above the importing file's
   directory, parsed once per load, or NULL when no ancestor
   declares a crate graph. */
static CrateGraph *find_crate_graph(Loader *loader,
                                    const char *importer_path) {
    const char *dir = importer_path;
    for (;;) {
        const char *slash = freya_loader_find_last_separator(dir);
        const char *candidate_dir;
        const char *deps_path;
        size_t i;
        if (slash == NULL) {
            candidate_dir = ".";
        } else if (slash == dir) {
            candidate_dir = "/";
        } else {
            candidate_dir = freya_arena_strndup(
                loader->arena, dir, (size_t)(slash - dir));
        }
        deps_path = freya_loader_join_path(loader, candidate_dir,
                                           "deps.frey");
        if (file_exists(deps_path)) {
            for (i = 0; i < loader->graphs.count; i++) {
                CrateGraph *graph = *(CrateGraph **)freya_vec_get(
                    &loader->graphs, i);
                if (strcmp(graph->deps_path, deps_path) == 0) {
                    return graph;
                }
            }
            return parse_crate_graph(loader, deps_path, candidate_dir);
        }
        if (slash == NULL || slash == dir) {
            return NULL;
        }
        dir = candidate_dir;
    }
}

static const CrateDecl *find_crate(const CrateGraph *graph,
                                   const char *name) {
    size_t i;
    for (i = 0; i < graph->crates.count; i++) {
        const CrateDecl *crate =
            (const CrateDecl *)freya_vec_get(&graph->crates, i);
        if (strcmp(crate->name, name) == 0) {
            return crate;
        }
    }
    return NULL;
}

/* The declared crate a legacy string import's first component
   names, for the ambiguity and migration diagnostics. NULL
   when no graph governs the importer or the name is not a
   declared crate. */
const CrateDecl *freya_loader_declared_crate(Loader *loader,
                                             const char *importer_path,
                                             const char *name,
                                             const CrateGraph **graph_out) {
    CrateGraph *graph = find_crate_graph(loader, importer_path);
    *graph_out = graph;
    if (graph == NULL || graph->failed) {
        return NULL;
    }
    return find_crate(graph, name);
}


/* Module segments after the crate name, as a relative path:
   "net::http" becomes "net/http". */
static char *segments_to_path(Loader *loader, const char *rest) {
    char *path = freya_arena_strdup(loader->arena, rest);
    size_t i;
    for (i = 0; path[i] != '\0'; i++) {
        if (path[i] == ':' && path[i + 1] == ':') {
            path[i] = '/';
            memmove(path + i + 1, path + i + 2,
                    strlen(path + i + 2) + 1);
        }
    }
    return path;
}

static void import_diag(Loader *loader, const char *importer_path,
                        FreyaSpan span, const char *message) {
    loader->diags->current_file = importer_path;
    freya_diag_add(loader->arena, loader->diags, span, "%s", message);
    loader->diags->current_file = NULL;
    loader->failed = 1;
}

/* Resolves a crate-qualified import to module files. Returns
   1 when files are set; otherwise a diagnostic has been
   emitted and 0 is returned. */
int freya_loader_resolve_crate_import(Loader *loader,
                                      const char *importer_path,
                                      const FreyaImport *import,
                                      ModuleFiles *files,
                                      int *is_stdlib) {
    const char *separator = strstr(import->path, "::");
    const char *crate_name =
        separator == NULL
            ? import->path
            : freya_arena_strndup(loader->arena, import->path,
                                  (size_t)(separator - import->path));
    const char *rest = separator == NULL ? NULL : separator + 2;
    char message[1024];
    CrateGraph *graph;
    const CrateDecl *crate;
    const char *base;
    int found;

    *is_stdlib = 0;
    files->primary = NULL;
    files->companion = NULL;

    if (strcmp(crate_name, "std") == 0) {
        char *rest_path;
        if (rest == NULL) {
            import_diag(loader, importer_path, import->span,
                        "std is a crate of modules, not a module; "
                        "write 'import std::strings as strings'");
            return 0;
        }
        rest_path = segments_to_path(loader, rest);
        found = freya_loader_resolve_std_path(loader, rest_path, files);
        if (found == 0) {
            snprintf(message, sizeof message,
                     "cannot find standard library module '%s' "
                     "(searched $FREYA_STD, the executable "
                     "directory, and ./std for %s.frey, "
                     "%s.typed.frey, and %s/lib.frey)",
                     import->path, rest_path, rest_path, rest_path);
            import_diag(loader, importer_path, import->span, message);
            return 0;
        }
        if (found < 0) {
            snprintf(message, sizeof message,
                     "import '%s' is ambiguous: both a file module "
                     "(std/%s.frey or std/%s.typed.frey) and a "
                     "directory module (std/%s/lib.frey) exist; "
                     "remove one",
                     import->path, rest_path, rest_path, rest_path);
            import_diag(loader, importer_path, import->span, message);
            return 0;
        }
        *is_stdlib = 1;
        return 1;
    }

    graph = find_crate_graph(loader, importer_path);
    if (graph == NULL) {
        snprintf(message, sizeof message,
                 "cannot find crate '%s': no deps.frey at or above "
                 "'%s' declares it; declare the crate beside "
                 "build.frey with 'pub const %s: string = "
                 "\"<root module file>\"' in deps.frey",
                 crate_name, importer_path, crate_name);
        import_diag(loader, importer_path, import->span, message);
        return 0;
    }
    if (graph->failed) {
        return 0; /* deps.frey diagnostics already emitted */
    }
    crate = find_crate(graph, crate_name);
    if (crate == NULL) {
        char declared[512];
        size_t used = 0;
        size_t i;
        declared[0] = '\0';
        for (i = 0; i < graph->crates.count; i++) {
            const CrateDecl *other =
                (const CrateDecl *)freya_vec_get(&graph->crates, i);
            int wrote = snprintf(declared + used,
                                 sizeof declared - used, "%s%s",
                                 i > 0 ? ", " : "", other->name);
            if (wrote < 0 || (size_t)wrote >= sizeof declared - used) {
                break;
            }
            used += (size_t)wrote;
        }
        snprintf(message, sizeof message,
                 "unknown crate '%s' in '%s' (declared crates: %s); "
                 "add 'pub const %s: string = \"<root module "
                 "file>\"' to deps.frey or fix the import",
                 crate_name, graph->deps_path,
                 declared[0] != '\0' ? declared : "none", crate_name);
        import_diag(loader, importer_path, import->span, message);
        return 0;
    }

    base = freya_loader_join_path(loader, graph->dir, crate->root_base);
    if (rest != NULL) {
        /* Submodules live beside the crate root file. */
        const char *slash = freya_loader_find_last_separator(base);
        const char *root_dir =
            slash == NULL
                ? "."
                : freya_arena_strndup(loader->arena, base,
                                      (size_t)(slash - base));
        char *rest_path = segments_to_path(loader, rest);
        base = freya_loader_join_path(loader, root_dir, rest_path);
    }
    found = freya_loader_probe_module(loader, base, files);
    if (found == 0) {
        snprintf(message, sizeof message,
                 "cannot find module '%s' (crate '%s' root '%s' "
                 "declared in '%s'; searched %s.frey, "
                 "%s.typed.frey, and %s/lib.frey)",
                 import->path, crate_name, crate->root_base,
                 graph->deps_path, base, base, base);
        import_diag(loader, importer_path, import->span, message);
        return 0;
    }
    if (found < 0) {
        snprintf(message, sizeof message,
                 "import '%s' is ambiguous: both a file module "
                 "(%s.frey or %s.typed.frey) and a directory "
                 "module (%s/lib.frey) exist; remove one",
                 import->path, base, base, base);
        import_diag(loader, importer_path, import->span, message);
        return 0;
    }
    return 1;
}
