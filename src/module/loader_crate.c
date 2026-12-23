#include "module/loader_internal.h"

/* Crate-qualified module resolution through the module tree
   declared in build.frey.

   A crate import names a crate and modules under it, never a
   path relative to the importing file:

       import core::net::http as http
       import greeter as greeter

   The tree is declared explicitly in build.frey, beside the
   targets that import it:

       b.crate("core", root: "lib/core.frey")
       b.public_module("core::net", file: "lib/core/net.frey")
       b.public_module("core::net::http",
           file: "lib/core/net/http.frey")
       b.module("core::helper", file: "lib/core/helper.frey")

   Every node names its file directly; there is no lib.frey
   convention and no directory guessing. A file no
   declaration names is not part of any crate, however it is
   laid out on disk. A public_module is importable from outside
   its crate; a module is importable only from inside it.
   The loader discovers the nearest build.frey at or above
   the importing file, so a vendored crate carrying its own
   build.frey resolves its imports against its own tree, and
   moving a module file is one build.frey edit, never an
   import rewrite. std is the one builtin crate: import
   std::strings as strings resolves against the standard
   library locations.

   The loader reads the tree without executing the build
   file: declarations are the b.crate, b.public_module, and
   b.module calls in targets(), and their arguments must be
   string literals. Build analysis executes the same calls
   in the sandbox and validates the same tree, so the two
   readings cannot disagree about a literal declaration.

   A string import that resolves to a declared node does
   not bypass the tree, whatever spelling reaches the file:
   import "../lib/core" as core is diagnosed with the
   crate-qualified import to write, exactly as a string
   import naming the crate is. String imports resolving to
   no declared node keep their relative and vendor meaning,
   so a project migrates one crate at a time. */

static int file_exists(const char *path) {
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return 0;
    }
    fclose(file);
    return 1;
}

static void graph_diag(Loader *loader, const char *build_path,
                       FreyaSpan span, const char *message) {
    loader->diags->current_file = build_path;
    freya_diag_add(loader->arena, loader->diags, span,
                   FREYA_DIAG_BUILD_CONFIG, "%s", message);
    loader->diags->current_file = NULL;
    loader->failed = 1;
}

static void import_diag(Loader *loader, const char *importer_path,
                        FreyaSpan span, FreyaDiagCode code,
                        const char *message) {
    loader->diags->current_file = importer_path;
    freya_diag_add(loader->arena, loader->diags, span, code, "%s",
                   message);
    loader->diags->current_file = NULL;
    loader->failed = 1;
}

/* A declared file stays inside the project: relative, no
   ".." component, and naming a module (the .frey extension
   may be written or omitted). Returns the module base
   relative to build.frey, or NULL. */
static const char *declared_file_base(Loader *loader,
                                      const char *file) {
    const char *cursor = file;
    if (file[0] == '\0' || freya_loader_is_absolute_import(file)) {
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
    return freya_loader_import_base(loader, file);
}

static int valid_segment(const char *segment, size_t length) {
    size_t i;
    if (length == 0 ||
        !(segment[0] == '_' ||
          (segment[0] >= 'a' && segment[0] <= 'z') ||
          (segment[0] >= 'A' && segment[0] <= 'Z'))) {
        return 0;
    }
    for (i = 1; i < length; i++) {
        char c = segment[i];
        if (!(c == '_' || (c >= 'a' && c <= 'z') ||
              (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) {
            return 0;
        }
    }
    return 1;
}

static int valid_tree_path(const char *path) {
    const char *cursor = path;
    for (;;) {
        const char *separator = strstr(cursor, "::");
        size_t length = separator == NULL
                            ? strlen(cursor)
                            : (size_t)(separator - cursor);
        if (!valid_segment(cursor, length)) {
            return 0;
        }
        if (separator == NULL) {
            return 1;
        }
        cursor = separator + 2;
    }
}

static const ModuleDecl *find_module_decl(const CrateGraph *graph,
                                          const char *path) {
    size_t i;
    for (i = 0; i < graph->modules.count; i++) {
        const ModuleDecl *decl =
            (const ModuleDecl *)freya_vec_get(&graph->modules, i);
        if (strcmp(decl->path, path) == 0) {
            return decl;
        }
    }
    return NULL;
}

/* One b.crate / b.public_module / b.module call with literal
   arguments, recorded as a tree node. */
static void record_declaration(Loader *loader, CrateGraph *graph,
                               const FreyaExpr *call, int is_crate,
                               int is_pub) {
    char message[640];
    const FreyaExpr *path_expr;
    const FreyaExpr *file_expr = NULL;
    const char *base;
    size_t i;
    if (call->args.count < 2) {
        snprintf(message, sizeof message,
                 "module tree declaration '%s' needs a path and "
                 "a file: b.%s(\"core::net\", file: "
                 "\"lib/core/net.frey\")",
                 call->text, call->text);
        graph_diag(loader, graph->build_path, call->span, message);
        graph->failed = 1;
        return;
    }
    path_expr = *(FreyaExpr *const *)freya_vec_get(&call->args, 0);
    for (i = 1; i < call->args.count; i++) {
        const char *arg_name =
            i < call->arg_names.count
                ? *(const char *const *)freya_vec_get(
                      &call->arg_names, i)
                : NULL;
        if (arg_name == NULL || strcmp(arg_name, "root") == 0 ||
            strcmp(arg_name, "file") == 0) {
            file_expr =
                *(FreyaExpr *const *)freya_vec_get(&call->args, i);
        }
    }
    if (path_expr->kind != FREYA_EXPR_STRING ||
        file_expr == NULL ||
        file_expr->kind != FREYA_EXPR_STRING ||
        path_expr->text_length != strlen(path_expr->text) ||
        file_expr->text_length != strlen(file_expr->text)) {
        graph_diag(loader, graph->build_path, call->span,
                   "module tree declarations in build.frey must "
                   "use string literals; the loader reads the "
                   "tree without executing the build file");
        graph->failed = 1;
        return;
    }
    if (!valid_tree_path(path_expr->text)) {
        snprintf(message, sizeof message,
                 "module tree path '%s' is not a crate-qualified "
                 "name (core::net::http)",
                 path_expr->text);
        graph_diag(loader, graph->build_path, call->span, message);
        graph->failed = 1;
        return;
    }
    if (is_crate && strstr(path_expr->text, "::") != NULL) {
        snprintf(message, sizeof message,
                 "b.crate declares a crate root, so '%s' must "
                 "be one name; declare submodules with "
                 "b.public_module or b.module",
                 path_expr->text);
        graph_diag(loader, graph->build_path, call->span, message);
        graph->failed = 1;
        return;
    }
    if (!is_crate && strstr(path_expr->text, "::") == NULL) {
        snprintf(message, sizeof message,
                 "b.%s declares a submodule, so '%s' must be "
                 "crate-qualified; declare the crate root "
                 "with b.crate",
                 call->text, path_expr->text);
        graph_diag(loader, graph->build_path, call->span, message);
        graph->failed = 1;
        return;
    }
    if (strncmp(path_expr->text, "std::", 5) == 0 ||
        strcmp(path_expr->text, "std") == 0) {
        graph_diag(loader, graph->build_path, call->span,
                   "crate name 'std' is reserved for the "
                   "standard library");
        graph->failed = 1;
        return;
    }
    if (find_module_decl(graph, path_expr->text) != NULL) {
        snprintf(message, sizeof message,
                 "module '%s' is declared twice in the tree "
                 "in build.frey; a tree path denotes one file",
                 path_expr->text);
        graph_diag(loader, graph->build_path, call->span, message);
        graph->failed = 1;
        return;
    }
    base = declared_file_base(loader, file_expr->text);
    if (base == NULL) {
        snprintf(message, sizeof message,
                 "module '%s' file '%s' must be a module path "
                 "inside the project, relative to build.frey "
                 "with no '..' component",
                 path_expr->text, file_expr->text);
        graph_diag(loader, graph->build_path, call->span, message);
        graph->failed = 1;
        return;
    }
    {
        ModuleDecl decl;
        decl.path = path_expr->text;
        decl.file_base = base;
        decl.is_pub = is_pub;
        decl.span = call->span;
        FREYA_VEC_PUSH(loader->arena, &graph->modules, ModuleDecl,
                       decl);
    }
}

static void walk_expr(Loader *loader, CrateGraph *graph,
                      const FreyaExpr *expr);
static void walk_stmts(Loader *loader, CrateGraph *graph,
                       const FreyaVec *body);

static void walk_expr(Loader *loader, CrateGraph *graph,
                      const FreyaExpr *expr) {
    size_t i;
    if (expr == NULL) {
        return;
    }
    if (expr->kind == FREYA_EXPR_METHOD_CALL && expr->text != NULL) {
        if (strcmp(expr->text, "crate") == 0) {
            record_declaration(loader, graph, expr, 1, 1);
        } else if (strcmp(expr->text, "public_module") == 0) {
            record_declaration(loader, graph, expr, 0, 1);
        } else if (strcmp(expr->text, "module") == 0) {
            record_declaration(loader, graph, expr, 0, 0);
        }
    }
    walk_expr(loader, graph, expr->left);
    walk_expr(loader, graph, expr->right);
    for (i = 0; i < expr->args.count; i++) {
        walk_expr(loader, graph,
                  *(FreyaExpr *const *)freya_vec_get(&expr->args, i));
    }
    for (i = 0; i < expr->fields.count; i++) {
        const FreyaFieldInit *field =
            (const FreyaFieldInit *)freya_vec_get(&expr->fields, i);
        walk_expr(loader, graph, field->value);
    }
    for (i = 0; i < expr->arms.count; i++) {
        const FreyaMatchArm *arm =
            (const FreyaMatchArm *)freya_vec_get(&expr->arms, i);
        walk_expr(loader, graph, arm->value);
        walk_stmts(loader, graph, &arm->body);
    }
    if (expr->lambda != NULL) {
        walk_stmts(loader, graph, &expr->lambda->body);
    }
}

static void walk_stmts(Loader *loader, CrateGraph *graph,
                       const FreyaVec *body) {
    size_t i;
    size_t j;
    for (i = 0; i < body->count; i++) {
        const FreyaStmt *stmt =
            *(FreyaStmt *const *)freya_vec_get(body, i);
        walk_expr(loader, graph, stmt->expr);
        walk_expr(loader, graph, stmt->target);
        walk_expr(loader, graph, stmt->range_end);
        for (j = 0; j < stmt->branches.count; j++) {
            const FreyaBranch *branch =
                (const FreyaBranch *)freya_vec_get(&stmt->branches,
                                                   j);
            walk_expr(loader, graph, branch->condition);
            walk_stmts(loader, graph, &branch->body);
        }
        walk_stmts(loader, graph, &stmt->body);
        for (j = 0; j < stmt->arms.count; j++) {
            const FreyaMatchArm *arm =
                (const FreyaMatchArm *)freya_vec_get(&stmt->arms, j);
            walk_expr(loader, graph, arm->value);
            walk_stmts(loader, graph, &arm->body);
        }
        for (j = 0; j < stmt->select_arms.count; j++) {
            const FreyaSelectArm *arm =
                (const FreyaSelectArm *)freya_vec_get(
                    &stmt->select_arms, j);
            walk_expr(loader, graph, arm->channel);
            walk_expr(loader, graph, arm->value);
            walk_stmts(loader, graph, &arm->body);
        }
    }
}

static CrateGraph *parse_crate_graph(Loader *loader,
                                     const char *build_path,
                                     const char *dir) {
    CrateGraph *graph =
        (CrateGraph *)freya_arena_alloc(loader->arena, sizeof *graph);
    size_t length = 0;
    char *source;
    FreyaLexResult lexed;
    FreyaParseResult parsed;
    size_t i;
    memset(graph, 0, sizeof *graph);
    graph->build_path = build_path;
    graph->dir = dir;
    freya_vec_init(&graph->modules, sizeof(ModuleDecl));
    FREYA_VEC_PUSH(loader->arena, &loader->graphs, CrateGraph *, graph);

    source = freya_loader_read_file(build_path, &length);
    if (source == NULL) {
        graph_diag(loader, build_path, freya_span_make(0, 0, 1, 1),
                   "cannot read build.frey");
        graph->failed = 1;
        return graph;
    }
    loader->diags->current_file = build_path;
    lexed = freya_lex(loader->arena, source, length, loader->diags);
    parsed = freya_parse(loader->arena, &lexed, loader->diags);
    loader->diags->current_file = NULL;
    free(source);
    if (freya_diag_has_errors(loader->diags)) {
        loader->failed = 1;
        graph->failed = 1;
        return graph;
    }
    for (i = 0; i < parsed.program.functions.count; i++) {
        const FreyaFunction *function =
            (const FreyaFunction *)freya_vec_get(
                &parsed.program.functions, i);
        if (strcmp(function->name, "targets") == 0) {
            walk_stmts(loader, graph, &function->body);
        }
    }
    /* Every parent in the tree is declared explicitly. */
    for (i = 0; i < graph->modules.count; i++) {
        const ModuleDecl *decl =
            (const ModuleDecl *)freya_vec_get(&graph->modules, i);
        const char *parent_end = NULL;
        const char *cursor = decl->path;
        const char *found;
        char message[640];
        while ((found = strstr(cursor, "::")) != NULL) {
            parent_end = found;
            cursor = found + 2;
        }
        if (parent_end != NULL) {
            const char *parent = freya_arena_strndup(
                loader->arena, decl->path,
                (size_t)(parent_end - decl->path));
            if (find_module_decl(graph, parent) == NULL) {
                snprintf(message, sizeof message,
                         "module '%s' declares no parent in "
                         "build.frey; declare '%s' in the tree "
                         "first",
                         decl->path, parent);
                graph_diag(loader, build_path, decl->span, message);
                graph->failed = 1;
            }
        }
    }
    return graph;
}

/* The nearest build.frey at or above the importing file's
   directory, parsed once per load, or NULL when no ancestor
   declares a project. */
static CrateGraph *find_crate_graph(Loader *loader,
                                    const char *importer_path) {
    const char *dir = importer_path;
    for (;;) {
        const char *slash = freya_loader_find_last_separator(dir);
        const char *candidate_dir;
        const char *build_path;
        size_t i;
        if (slash == NULL) {
            candidate_dir = ".";
        } else if (slash == dir) {
            candidate_dir = "/";
        } else {
            candidate_dir = freya_arena_strndup(
                loader->arena, dir, (size_t)(slash - dir));
        }
        build_path = freya_loader_join_path(loader, candidate_dir,
                                            "build.frey");
        if (file_exists(build_path)) {
            for (i = 0; i < loader->graphs.count; i++) {
                CrateGraph *graph = *(CrateGraph **)freya_vec_get(
                    &loader->graphs, i);
                if (strcmp(graph->build_path, build_path) == 0) {
                    return graph;
                }
            }
            return parse_crate_graph(loader, build_path,
                                     candidate_dir);
        }
        if (slash == NULL || slash == dir) {
            return NULL;
        }
        dir = candidate_dir;
    }
}

/* The declared crate root a legacy string import's first
   component names, for the ambiguity and migration
   diagnostics. NULL when no tree governs the importer or
   the name is not a declared crate. */
const ModuleDecl *freya_loader_declared_crate(
    Loader *loader, const char *importer_path, const char *name,
    const CrateGraph **graph_out) {
    CrateGraph *graph = find_crate_graph(loader, importer_path);
    *graph_out = graph;
    if (graph == NULL || graph->failed) {
        return NULL;
    }
    return find_module_decl(graph, name);
}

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

/* Whether the importer is itself a declared module of the
   crate: its file is the root or a declared submodule file
   (or a typed companion of one). */
static int importer_inside_crate(Loader *loader,
                                 const CrateGraph *graph,
                                 const char *crate_name,
                                 const char *importer_path) {
    const char *importer =
        freya_loader_normalize_path(loader, importer_path);
    size_t crate_length = strlen(crate_name);
    size_t i;
    for (i = 0; i < graph->modules.count; i++) {
        const ModuleDecl *decl =
            (const ModuleDecl *)freya_vec_get(&graph->modules, i);
        const char *base;
        if (strncmp(decl->path, crate_name, crate_length) != 0 ||
            (decl->path[crate_length] != '\0' &&
             strncmp(decl->path + crate_length, "::", 2) != 0)) {
            continue;
        }
        base = freya_loader_join_path(loader, graph->dir,
                                      decl->file_base);
        if (strncmp(importer, base, strlen(base)) == 0 &&
            (strcmp(importer + strlen(base), ".frey") == 0 ||
             strcmp(importer + strlen(base), ".typed.frey") == 0 ||
             strcmp(importer + strlen(base), "/mod.frey") == 0 ||
             strcmp(importer + strlen(base),
                    "/mod.typed.frey") == 0)) {
            return 1;
        }
    }
    return 0;
}

/* Whether candidate names the declared node's module: the
   base itself, or one of its file forms. */
static int path_names_declared_file(Loader *loader,
                                    const char *candidate,
                                    const char *declared_base) {
    static const char *const SUFFIXES[] = {
        "", ".frey", ".typed.frey",
        "/mod", "/mod.frey", "/mod.typed.frey",
    };
    const char *normalized;
    size_t base_length;
    size_t i;
    if (candidate == NULL) {
        return 0;
    }
    normalized = freya_loader_normalize_path(loader, candidate);
    base_length = strlen(declared_base);
    if (strncmp(normalized, declared_base, base_length) != 0) {
        return 0;
    }
    for (i = 0; i < sizeof SUFFIXES / sizeof SUFFIXES[0]; i++) {
        if (strcmp(normalized + base_length, SUFFIXES[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

/* A string import resolving to a declared tree node is
   diagnosed with the crate-qualified import to write,
   whatever spelling reached the file: a relative path
   ("../lib/core"), a dot component ("./../lib/core.frey"),
   or a plain path from the project root ("lib/core"). The
   first-component check in loader.c cannot see these,
   because none of them names the crate. A private module
   reached from outside its crate also names the
   declaration that would export it. Returns 1 when a
   diagnostic was emitted; a string import resolving to no
   declared node is left to its relative or vendor meaning. */
int freya_loader_diagnose_declared_string_import(
    Loader *loader, const char *importer_path,
    const FreyaImport *import, const char *relative_base,
    const ModuleFiles *files) {
    CrateGraph *graph = find_crate_graph(loader, importer_path);
    const ModuleDecl *match = NULL;
    const char *crate_name = NULL;
    int inside_crate = 0;
    char message[1024];
    size_t i;
    if (graph == NULL || graph->failed) {
        return 0;
    }
    for (i = 0; i < graph->modules.count; i++) {
        const ModuleDecl *decl =
            (const ModuleDecl *)freya_vec_get(&graph->modules, i);
        const char *declared_base = freya_loader_join_path(
            loader, graph->dir, decl->file_base);
        const char *separator;
        const char *name;
        int inside;
        if (!path_names_declared_file(loader, relative_base,
                                      declared_base) &&
            !path_names_declared_file(loader, files->primary,
                                      declared_base) &&
            !path_names_declared_file(loader, files->companion,
                                      declared_base)) {
            continue;
        }
        separator = strstr(decl->path, "::");
        name = separator == NULL
                   ? decl->path
                   : freya_arena_strndup(
                         loader->arena, decl->path,
                         (size_t)(separator - decl->path));
        inside = importer_inside_crate(loader, graph, name,
                                       importer_path);
        if (match == NULL) {
            match = decl;
            crate_name = name;
            inside_crate = inside;
        }
        if (decl->is_pub || inside) {
            /* An accessible name for the file wins over a
               private one declared for the same file. */
            match = decl;
            crate_name = name;
            inside_crate = inside;
            break;
        }
    }
    if (match == NULL) {
        return 0;
    }
    if (!match->is_pub && !inside_crate) {
        snprintf(message, sizeof message,
                 "import '%s' resolves to module '%s' declared "
                 "in '%s' (file '%s'), but '%s' is private: "
                 "build.frey declares it with b.module, so "
                 "only modules inside crate '%s' may import "
                 "it; write 'import %s as %s' from inside the "
                 "crate, or declare it with b.public_module "
                 "instead of b.module to export it",
                 import->path, match->path, graph->build_path,
                 match->file_base, match->path, crate_name,
                 match->path, import->alias);
    } else {
        snprintf(message, sizeof message,
                 "import '%s' resolves to module '%s' declared "
                 "in '%s' (file '%s'); write 'import %s as "
                 "%s' - crate imports do not resolve relative "
                 "to the importing file",
                 import->path, match->path, graph->build_path,
                 match->file_base, match->path, import->alias);
    }
    import_diag(loader, importer_path, import->span, FREYA_DIAG_MODULE_INVALID_IMPORT, message);
    return 1;
}

/* Loads one declared tree node. Returns 1 on success. */
static int load_declared_module(Loader *loader,
                                const CrateGraph *graph,
                                const ModuleDecl *decl,
                                const char *qualifier_hint,
                                const FreyaImport *import,
                                const char *importer_path,
                                int inside_crate,
                                size_t *target_out) {
    const char *base =
        freya_loader_join_path(loader, graph->dir, decl->file_base);
    ModuleFiles files;
    char message[1024];
    int found = freya_loader_probe_module(loader, base, &files);
    if (found == 0) {
        snprintf(message, sizeof message,
                 "cannot find module '%s' declared in '%s' "
                 "(searched %s.frey, %s.typed.frey, and "
                 "%s/mod.frey); the tree declaration must name "
                 "an existing file",
                 decl->path, graph->build_path, base, base, base);
        import_diag(loader, importer_path, import->span, FREYA_DIAG_MODULE_NOT_FOUND, message);
        return 0;
    }
    if (found < 0) {
        snprintf(message, sizeof message,
                 "module '%s' is ambiguous: both a file module "
                 "(%s.frey) and a directory module "
                 "(%s/mod.frey) exist; remove one",
                 decl->path, base, base);
        import_diag(loader, importer_path, import->span, FREYA_DIAG_MODULE_AMBIGUOUS, message);
        return 0;
    }
    if (inside_crate) {
        /* An import from inside the crate naming an ancestor
           node already on the load stack is the tree
           referring to itself, not a cycle: the root
           importing its private helper loads the root first
           only as a tree node. A cycle across crates still
           diagnoses, because that importer is outside the
           target crate. */
        size_t i;
        for (i = 0; i < loader->modules.count; i++) {
            const Module *existing =
                (const Module *)freya_vec_get(&loader->modules, i);
            if (strcmp(existing->path, files.primary) == 0 ||
                (files.companion != NULL &&
                 strcmp(existing->path, files.companion) == 0) ||
                (existing->companion_path != NULL &&
                 strcmp(existing->companion_path, files.primary) ==
                     0)) {
                *target_out = i;
                return 1;
            }
        }
    }
    return freya_loader_load_module(loader, files.primary,
                                    files.companion, qualifier_hint,
                                    import->span, importer_path, 0,
                                    target_out);
}

/* Resolves and loads a crate-qualified import through the
   declared tree, returning the target module index. Each
   node on the path must be declared; parent modules load
   with the target, as they are part of the crate. Returns 1
   on success; otherwise a diagnostic has been emitted. */
int freya_loader_load_crate_import(Loader *loader,
                                   const char *importer_path,
                                   const FreyaImport *import,
                                   size_t *target_out) {
    const char *separator = strstr(import->path, "::");
    const char *crate_name =
        separator == NULL
            ? import->path
            : freya_arena_strndup(loader->arena, import->path,
                                  (size_t)(separator - import->path));
    const char *rest = separator == NULL ? NULL : separator + 2;
    char message[1024];
    CrateGraph *graph;
    const ModuleDecl *root;
    int inside_crate;
    const char *cursor;
    const char *prefix;

    if (strcmp(crate_name, "std") == 0) {
        ModuleFiles files;
        char *rest_path;
        int found;
        if (rest == NULL) {
            import_diag(loader, importer_path, import->span,
                        FREYA_DIAG_MODULE_NOT_FOUND, "std is a crate of modules, not a module; "
                        "write 'import std::strings as strings'");
            return 0;
        }
        rest_path = segments_to_path(loader, rest);
        {
            const char *searched = NULL;
            found = freya_loader_resolve_std_path(
                loader, rest_path, &files, &searched);
            if (found == 0) {
                /* The searched list can outgrow the fixed
                   message buffer; the diagnostic goes through
                   the arena formatter instead of snprintf. */
                loader->diags->current_file = importer_path;
                freya_diag_add(
                    loader->arena, loader->diags, import->span,
                    FREYA_DIAG_MODULE_NOT_FOUND,
                    "cannot find standard library module '%s' "
                    "(searched %s for %s.frey, %s.typed.frey, "
                    "and %s/mod.frey%s)",
                    import->path, searched, rest_path,
                    rest_path, rest_path,
                    freya_loader_std_env_note());
                loader->diags->current_file = NULL;
                loader->failed = 1;
                return 0;
            }
        }
        if (found < 0) {
            snprintf(message, sizeof message,
                     "import '%s' is ambiguous: both a file "
                     "module (std/%s.frey) and a directory "
                     "module (std/%s/mod.frey) exist; remove one",
                     import->path, rest_path, rest_path);
            import_diag(loader, importer_path, import->span, FREYA_DIAG_MODULE_AMBIGUOUS, message);
            return 0;
        }
        return freya_loader_load_module(
            loader, files.primary, files.companion, import->alias,
            import->span, importer_path, 1, target_out);
    }

    graph = find_crate_graph(loader, importer_path);
    if (graph == NULL) {
        snprintf(message, sizeof message,
                 "cannot find crate '%s': no build.frey at or "
                 "above '%s' declares it; declare the tree in "
                 "build.frey with b.crate(\"%s\", root: "
                 "\"<root module file>\")",
                 crate_name, importer_path, crate_name);
        import_diag(loader, importer_path, import->span, FREYA_DIAG_MODULE_NOT_FOUND, message);
        return 0;
    }
    if (graph->failed) {
        return 0; /* build.frey diagnostics already emitted */
    }
    root = find_module_decl(graph, crate_name);
    if (root == NULL) {
        char declared[512];
        size_t used = 0;
        size_t i;
        declared[0] = '\0';
        for (i = 0; i < graph->modules.count; i++) {
            const ModuleDecl *decl = (const ModuleDecl *)
                freya_vec_get(&graph->modules, i);
            int wrote;
            if (strstr(decl->path, "::") != NULL) {
                continue;
            }
            wrote = snprintf(declared + used,
                             sizeof declared - used, "%s%s",
                             used > 0 ? ", " : "", decl->path);
            if (wrote < 0 ||
                (size_t)wrote >= sizeof declared - used) {
                break;
            }
            used += (size_t)wrote;
        }
        snprintf(message, sizeof message,
                 "unknown crate '%s' in '%s' (declared crates: "
                 "%s); add b.crate(\"%s\", root: \"<root module "
                 "file>\") to build.frey or fix the import",
                 crate_name, graph->build_path,
                 declared[0] != '\0' ? declared : "none", crate_name);
        import_diag(loader, importer_path, import->span, FREYA_DIAG_MODULE_NOT_FOUND, message);
        return 0;
    }

    inside_crate = importer_inside_crate(loader, graph, crate_name,
                                         importer_path);
    if (!load_declared_module(loader, graph, root, crate_name, import,
                              importer_path, inside_crate,
                              target_out)) {
        return 0;
    }
    prefix = crate_name;
    cursor = rest;
    while (cursor != NULL && *cursor != '\0') {
        const char *next = strstr(cursor, "::");
        const char *segment =
            next == NULL
                ? cursor
                : freya_arena_strndup(loader->arena, cursor,
                                      (size_t)(next - cursor));
        const ModuleDecl *decl;
        prefix = freya_loader_arena_join(loader, prefix,
                                         strlen(prefix), '\0', "::",
                                         2);
        prefix = freya_loader_arena_join(loader, prefix,
                                         strlen(prefix), '\0', segment,
                                         strlen(segment));
        decl = find_module_decl(graph, prefix);
        if (decl == NULL) {
            snprintf(message, sizeof message,
                     "module '%s' is not in the declared module "
                     "tree in '%s': no declaration names '%s'; "
                     "add b.public_module(\"%s\", file: \"<module "
                     "file>\") to build.frey - a file no "
                     "declaration names is not part of the crate",
                     import->path, graph->build_path, prefix,
                     prefix);
            import_diag(loader, importer_path, import->span, FREYA_DIAG_MODULE_NOT_FOUND, message);
            return 0;
        }
        if (!decl->is_pub && !inside_crate) {
            snprintf(message, sizeof message,
                     "module '%s' is private: build.frey "
                     "declares it with b.module, so only modules "
                     "inside crate '%s' may import it; declare "
                     "it with b.public_module to export it",
                     prefix, crate_name);
            import_diag(loader, importer_path, import->span, FREYA_DIAG_PRIVACY_PRIVATE, message);
            return 0;
        }
        if (!load_declared_module(loader, graph, decl, segment,
                                  import, importer_path,
                                  inside_crate, target_out)) {
            return 0;
        }
        cursor = next == NULL ? NULL : next + 2;
    }
    return 1;
}
