#include "module/loader_internal.h"
#include "core/util.h"

#include "freya/package_store.h"

/* Crate-qualified module resolution through the module tree
   declared in build.frey.

       FROM core::net IMPORT http
       FROM hippo IMPORT hippo
       FROM core::net::http IMPORT status

   The tree is declared explicitly in build.frey, beside the
   targets that import it:

       b.crate("core", root: "lib/core.frey")
       b.public_module("core::net",
           files: ["lib/core/net/tcp.frey",
                   "lib/core/net/http.frey"])
       b.module("core::helper",
           files: ["lib/core/helper.frey"])

   Every node names its files directly; there is no lib.frey
   convention and no directory guessing. Several files form
   one module: their declarations merge and private names
   are module-private across the files. A file no
   declaration names is not part of any crate, however it is
   laid out on disk, and mod.frey is a module only when a
   declaration names it as a crate root file. A public_module
   is importable from outside its crate; a module is
   importable only from inside it. The loader discovers the
   nearest build.frey at or above the importing file, so a
   installed package carrying its own build.frey resolves its
   imports against its own tree, and moving a module file is
   one build.frey edit, never an import rewrite. std is the
   one builtin crate: FROM std IMPORT strings resolves
   against the standard library locations.

   The loader reads the tree without executing the build
   file: declarations are the b.crate, b.public_module, and
   b.module calls in targets(), and their arguments must be
   string literals. Build analysis executes the same calls
   in the sandbox and validates the same tree, so the two
   readings cannot disagree about a literal declaration. */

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
   arguments, recorded as a tree node. A crate names its one
   root file; a module names its files as a list, and
   several files form one module. */
static void record_declaration(Loader *loader, CrateGraph *graph,
                               const FreyaExpr *call, int is_crate,
                               int is_pub) {
    char message[640];
    const FreyaExpr *path_expr;
    const FreyaExpr *files_expr = NULL;
    ModuleDecl decl;
    size_t i;
    if (call->args.count < 2) {
        if (is_crate) {
            snprintf(message, sizeof message,
                     "module tree declaration 'crate' needs a "
                     "name and a root file: b.crate(\"core\", "
                     "root: \"lib/core.frey\")");
        } else {
            snprintf(message, sizeof message,
                     "module tree declaration '%s' needs a path "
                     "and its files: b.%s(\"core::net\", files: "
                     "[\"lib/core/net.frey\"])",
                     call->text, call->text);
        }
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
        if (arg_name == NULL ||
            strcmp(arg_name, is_crate ? "root" : "files") == 0) {
            files_expr =
                *(FreyaExpr *const *)freya_vec_get(&call->args, i);
        }
    }
    if (path_expr->kind != FREYA_EXPR_STRING ||
        files_expr == NULL ||
        path_expr->text_length != strlen(path_expr->text) ||
        (is_crate && files_expr->kind != FREYA_EXPR_STRING) ||
        (!is_crate &&
         files_expr->kind != FREYA_EXPR_ARRAY_LITERAL)) {
        graph_diag(loader, graph->build_path, call->span,
                   is_crate
                       ? "module tree declarations in build.frey "
                         "must use string literals; the loader "
                         "reads the tree without executing the "
                         "build file"
                       : "a module declaration names its files "
                         "as a list of string literals: "
                         "files: [\"lib/core/net.frey\"]; the "
                         "loader reads the tree without "
                         "executing the build file");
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
                 "in build.frey; declare its files in one "
                 "files list",
                 path_expr->text);
        graph_diag(loader, graph->build_path, call->span, message);
        graph->failed = 1;
        return;
    }
    memset(&decl, 0, sizeof decl);
    decl.path = path_expr->text;
    decl.is_pub = is_pub;
    decl.span = call->span;
    freya_vec_init(&decl.file_bases, sizeof(const char *));
    {
        size_t count = is_crate ? 1 : files_expr->args.count;
        if (count == 0) {
            snprintf(message, sizeof message,
                     "module '%s' declares no files; name at "
                     "least one file in its files list",
                     path_expr->text);
            graph_diag(loader, graph->build_path, call->span,
                       message);
            graph->failed = 1;
            return;
        }
        for (i = 0; i < count; i++) {
            const FreyaExpr *file_expr =
                is_crate ? files_expr
                         : *(FreyaExpr *const *)freya_vec_get(
                               &files_expr->args, i);
            const char *base;
            size_t j;
            if (file_expr->kind != FREYA_EXPR_STRING ||
                file_expr->text_length !=
                    strlen(file_expr->text)) {
                graph_diag(loader, graph->build_path, call->span,
                           "module tree declarations in "
                           "build.frey must use string "
                           "literals; the loader reads the "
                           "tree without executing the build "
                           "file");
                graph->failed = 1;
                return;
            }
            base = declared_file_base(loader, file_expr->text);
            if (base == NULL) {
                snprintf(message, sizeof message,
                         "module '%s' file '%s' must be a "
                         "module path inside the project, "
                         "relative to build.frey with no "
                         "'..' component",
                         path_expr->text, file_expr->text);
                graph_diag(loader, graph->build_path, call->span,
                           message);
                graph->failed = 1;
                return;
            }
            /* One file belongs to one module: naming it in
               two modules, or twice in one files list, would
               merge it into both. */
            for (j = 0; j < decl.file_bases.count; j++) {
                const char *other =
                    *(const char *const *)freya_vec_get(
                        &decl.file_bases, j);
                if (strcmp(other, base) == 0) {
                    snprintf(message, sizeof message,
                             "module '%s' names file '%s' "
                             "twice in its files list",
                             path_expr->text, file_expr->text);
                    graph_diag(loader, graph->build_path,
                               call->span, message);
                    graph->failed = 1;
                    return;
                }
            }
            for (j = 0; j < graph->modules.count; j++) {
                const ModuleDecl *other_decl =
                    (const ModuleDecl *)freya_vec_get(
                        &graph->modules, j);
                size_t k;
                for (k = 0; k < other_decl->file_bases.count;
                     k++) {
                    const char *other =
                        *(const char *const *)freya_vec_get(
                            &other_decl->file_bases, k);
                    if (strcmp(other, base) == 0) {
                        snprintf(message, sizeof message,
                                 "file '%s' is declared in "
                                 "both module '%s' and module "
                                 "'%s'; one file belongs to "
                                 "one module",
                                 file_expr->text,
                                 other_decl->path,
                                 path_expr->text);
                        graph_diag(loader, graph->build_path,
                                   call->span, message);
                        graph->failed = 1;
                        return;
                    }
                }
            }
            FREYA_VEC_PUSH(loader->arena, &decl.file_bases,
                           const char *, base);
        }
    }
    FREYA_VEC_PUSH(loader->arena, &graph->modules, ModuleDecl,
                   decl);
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
        } else if (strcmp(expr->text, "export_module") == 0) {
            record_declaration(loader, graph, expr, 0, 2);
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
        if (freya_loader_file_exists(build_path)) {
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
   crate: its file is the root or one of the declared files
   of a submodule (or a typed companion of one). */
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
        size_t f;
        if (strncmp(decl->path, crate_name, crate_length) != 0 ||
            (decl->path[crate_length] != '\0' &&
             strncmp(decl->path + crate_length, "::", 2) != 0)) {
            continue;
        }
        for (f = 0; f < decl->file_bases.count; f++) {
            const char *file_base =
                *(const char *const *)freya_vec_get(
                    &decl->file_bases, f);
            const char *base = freya_loader_join_path(
                loader, graph->dir, file_base);
            if (strncmp(importer, base, strlen(base)) == 0 &&
                (strcmp(importer + strlen(base), ".frey") == 0 ||
                 strcmp(importer + strlen(base),
                        ".typed.frey") == 0)) {
                return 1;
            }
        }
    }
    return 0;
}

static int module_matches_files(const Module *existing,
                                const char *const *paths,
                                size_t path_count,
                                const char *const *companions,
                                size_t companion_count) {
    size_t i;
    size_t j;
    for (i = 0; i < path_count + companion_count; i++) {
        const char *candidate =
            i < path_count ? paths[i] : companions[i - path_count];
        if (strcmp(existing->path, candidate) == 0 ||
            (existing->companion_path != NULL &&
             strcmp(existing->companion_path, candidate) == 0)) {
            return 1;
        }
        for (j = 0; j < existing->extra_paths.count; j++) {
            const char *extra =
                *(const char *const *)freya_vec_get(
                    &existing->extra_paths, j);
            if (strcmp(extra, candidate) == 0) {
                return 1;
            }
        }
    }
    return 0;
}

/* Loads one declared tree node: every file in its files
   list, merged into one module. Returns 1 on success. */
static int load_declared_module(Loader *loader,
                                const CrateGraph *graph,
                                const ModuleDecl *decl,
                                const char *qualifier_hint,
                                const FreyaImport *import,
                                const char *importer_path,
                                int inside_crate,
                                size_t *target_out) {
    size_t count = decl->file_bases.count;
    const char **paths = (const char **)freya_arena_alloc(
        loader->arena, count * sizeof(const char *));
    const char **companions = (const char **)freya_arena_alloc(
        loader->arena, count * sizeof(const char *));
    size_t path_count = 0;
    size_t companion_count = 0;
    size_t f;
    char message[1024];
    for (f = 0; f < count; f++) {
        const char *file_base =
            *(const char *const *)freya_vec_get(&decl->file_bases,
                                                f);
        const char *base =
            freya_loader_join_path(loader, graph->dir, file_base);
        ModuleFiles files;
        if (!freya_loader_probe_module(loader, base, &files)) {
            snprintf(message, sizeof message,
                     "cannot find module '%s' declared in '%s' "
                     "(searched %s.frey and %s.typed.frey); the "
                     "tree declaration must name existing "
                     "files",
                     decl->path, graph->build_path, base, base);
            import_diag(loader, importer_path, import->span,
                        FREYA_DIAG_MODULE_NOT_FOUND, message);
            return 0;
        }
        paths[path_count++] = files.primary;
        if (files.companion != NULL) {
            companions[companion_count++] = files.companion;
        }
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
            if (module_matches_files(existing, paths, path_count,
                                     companions,
                                     companion_count)) {
                *target_out = i;
                return 1;
            }
        }
    }
    return freya_loader_load_module_files(
        loader, paths, path_count, companions, companion_count,
        qualifier_hint, import->span, importer_path, 0,
        graph->dir, target_out);
}


/* When the entry file is one file of a declared multi-file
   module, the entry module is the whole module: every file
   in the declaration merges, so running or analyzing one
   partition file sees its sibling declarations and private
   names exactly as an importer of the module does. Returns
   1 and fills the file lists in declaration order, or 0
   when the entry is not such a file. */
/* The entry module's package: the nearest build.frey
   tree governing it, so PUBLIC access to that tree's
   declared modules is inside the package. With no tree,
   the consumer project directory, or NULL. */
const char *freya_loader_entry_package_root(
    Loader *loader, const char *entry_path) {
    CrateGraph *graph = find_crate_graph(loader, entry_path);
    if (graph != NULL && !graph->failed) {
        return graph->dir;
    }
    return loader->project_dir;
}

int freya_loader_entry_module_files(
    Loader *loader, const char *entry_path,
    const char ***paths_out, size_t *path_count_out,
    const char ***companions_out, size_t *companion_count_out,
    const char **qualifier_out) {
    CrateGraph *graph = find_crate_graph(loader, entry_path);
    size_t i;
    if (graph == NULL || graph->failed) {
        return 0;
    }
    for (i = 0; i < graph->modules.count; i++) {
        const ModuleDecl *decl =
            (const ModuleDecl *)freya_vec_get(&graph->modules, i);
        size_t count = decl->file_bases.count;
        const char **paths;
        const char **companions;
        size_t path_count = 0;
        size_t companion_count = 0;
        int contains_entry = 0;
        size_t f;
        if (count < 2) {
            continue;
        }
        paths = (const char **)freya_arena_alloc(
            loader->arena, count * sizeof(const char *));
        companions = (const char **)freya_arena_alloc(
            loader->arena, count * sizeof(const char *));
        for (f = 0; f < count; f++) {
            const char *file_base =
                *(const char *const *)freya_vec_get(
                    &decl->file_bases, f);
            const char *base = freya_loader_join_path(
                loader, graph->dir, file_base);
            ModuleFiles files;
            if (!freya_loader_probe_module(loader, base,
                                           &files)) {
                return 0;
            }
            paths[path_count++] = files.primary;
            if (strcmp(files.primary, entry_path) == 0) {
                contains_entry = 1;
            }
            if (files.companion != NULL) {
                companions[companion_count++] = files.companion;
                if (strcmp(files.companion, entry_path) == 0) {
                    contains_entry = 1;
                }
            }
        }
        if (contains_entry) {
            const char *segment = decl->path;
            const char *found;
            while ((found = strstr(segment, "::")) != NULL) {
                segment = found + 2;
            }
            *paths_out = paths;
            *path_count_out = path_count;
            *companions_out = companions;
            *companion_count_out = companion_count;
            *qualifier_out = segment;
            return 1;
        }
    }
    return 0;
}


/* ---- Declared dependencies and the FreyaPackages store ----

   A crate the local tree does not declare may still be a
   declared dependency: the importing package's deps.frey
   names it, the consumer project's freya.lock pins its
   version, and its sources live in the FreyaPackages store
   at <store>/<name>@<version>/ -- or, for a path dependency
   the consumer project itself declares, in place at the
   declared path. Nothing else resolves: the store is never
   scanned by name, so an undeclared import is an error even
   when the store already holds the package. The loader
   reads dependency declarations literally from deps.frey,
   exactly as it reads the module tree from build.frey;
   install analyzes the same file in the sandbox and
   validates the same declarations. */

static const char *parent_dir(Loader *loader, const char *dir) {
    const char *slash;
    if (strcmp(dir, ".") == 0 || strcmp(dir, "/") == 0) {
        return NULL;
    }
    slash = freya_loader_find_last_separator(dir);
    if (slash == NULL) {
        return ".";
    }
    if (slash == dir) {
        return "/";
    }
    return freya_arena_strndup(loader->arena, dir,
                               (size_t)(slash - dir));
}

static const char *path_dir(Loader *loader, const char *path) {
    const char *slash = freya_loader_find_last_separator(path);
    if (slash == NULL) {
        return ".";
    }
    if (slash == path) {
        return "/";
    }
    return freya_arena_strndup(loader->arena, path,
                               (size_t)(slash - path));
}

/* The store entry directory containing path, or NULL when
   path is not inside the store. Governing-deps search for
   a store module stops at its entry: a package that
   declares no deps.frey does not inherit declarations from
   whatever directory holds the store. */
static const char *store_entry_dir(Loader *loader,
                                   const char *path) {
    char root[2048];
    const char *normalized_root;
    const char *normalized_path =
        freya_loader_normalize_path(loader, path);
    size_t length;
    const char *rest;
    const char *slash;
    if (!freya_package_store_root(root, sizeof root)) {
        return NULL;
    }
    normalized_root = freya_loader_normalize_path(loader, root);
    length = strlen(normalized_root);
    if (strncmp(normalized_path, normalized_root, length) != 0 ||
        normalized_path[length] != '/') {
        return NULL;
    }
    rest = normalized_path + length + 1;
    slash = strchr(rest, '/');
    if (slash == NULL) {
        return normalized_path;
    }
    return freya_arena_strndup(
        loader->arena, normalized_path,
        (size_t)(slash - normalized_path));
}

/* The directory whose deps.frey governs importer_path: the
   nearest ancestor holding one, without crossing the
   consumer project root, a nested package root (a nearer
   build.frey with no deps.frey beside it), or the store
   entry containing the importer. NULL when no deps.frey
   governs it, which declares no dependencies. */
static const char *governing_deps_dir(Loader *loader,
                                      const char *importer_path) {
    const char *boundary = store_entry_dir(loader, importer_path);
    const char *dir = path_dir(
        loader, freya_loader_normalize_path(loader, importer_path));
    while (dir != NULL) {
        const char *deps_path =
            freya_loader_join_path(loader, dir, "deps.frey");
        if (freya_loader_file_exists(deps_path)) {
            return dir;
        }
        if (boundary != NULL && strcmp(dir, boundary) == 0) {
            return NULL;
        }
        if (loader->project_dir != NULL &&
            strcmp(dir, loader->project_dir) == 0) {
            return NULL;
        }
        if (freya_loader_file_exists(freya_loader_join_path(
                loader, dir, "build.frey"))) {
            return NULL;
        }
        dir = parent_dir(loader, dir);
    }
    return NULL;
}

static void walk_deps_expr(Loader *loader, const char *dir,
                           const FreyaExpr *expr);
static void walk_deps_stmts(Loader *loader, const char *dir,
                            const FreyaVec *body);

static void record_dependency(Loader *loader, const char *dir,
                              const FreyaExpr *call) {
    const FreyaExpr *name_expr;
    const FreyaExpr *value_expr;
    DepDecl decl;
    if (call->args.count < 2) {
        return;
    }
    name_expr = *(FreyaExpr *const *)freya_vec_get(&call->args, 0);
    value_expr = *(FreyaExpr *const *)freya_vec_get(&call->args, 1);
    if (name_expr->kind != FREYA_EXPR_STRING ||
        value_expr->kind != FREYA_EXPR_STRING ||
        name_expr->text_length != strlen(name_expr->text) ||
        value_expr->text_length != strlen(value_expr->text)) {
        return;
    }
    decl.dir = dir;
    decl.name = name_expr->text;
    decl.kind = call->text;
    decl.path = strcmp(call->text, "path") == 0
                    ? value_expr->text
                    : NULL;
    FREYA_VEC_PUSH(loader->arena, &loader->dep_decls, DepDecl,
                   decl);
}

static void walk_deps_expr(Loader *loader, const char *dir,
                           const FreyaExpr *expr) {
    size_t i;
    if (expr == NULL) {
        return;
    }
    if (expr->kind == FREYA_EXPR_METHOD_CALL &&
        expr->text != NULL &&
        (strcmp(expr->text, "path") == 0 ||
         strcmp(expr->text, "git") == 0 ||
         strcmp(expr->text, "registry") == 0)) {
        record_dependency(loader, dir, expr);
    }
    walk_deps_expr(loader, dir, expr->left);
    walk_deps_expr(loader, dir, expr->right);
    for (i = 0; i < expr->args.count; i++) {
        walk_deps_expr(
            loader, dir,
            *(FreyaExpr *const *)freya_vec_get(&expr->args, i));
    }
    for (i = 0; i < expr->fields.count; i++) {
        const FreyaFieldInit *field =
            (const FreyaFieldInit *)freya_vec_get(&expr->fields, i);
        walk_deps_expr(loader, dir, field->value);
    }
    for (i = 0; i < expr->arms.count; i++) {
        const FreyaMatchArm *arm =
            (const FreyaMatchArm *)freya_vec_get(&expr->arms, i);
        walk_deps_expr(loader, dir, arm->value);
        walk_deps_stmts(loader, dir, &arm->body);
    }
    if (expr->lambda != NULL) {
        walk_deps_stmts(loader, dir, &expr->lambda->body);
    }
}

static void walk_deps_stmts(Loader *loader, const char *dir,
                            const FreyaVec *body) {
    size_t i;
    size_t j;
    for (i = 0; i < body->count; i++) {
        const FreyaStmt *stmt =
            *(FreyaStmt *const *)freya_vec_get(body, i);
        walk_deps_expr(loader, dir, stmt->expr);
        walk_deps_expr(loader, dir, stmt->target);
        walk_deps_expr(loader, dir, stmt->range_end);
        for (j = 0; j < stmt->branches.count; j++) {
            const FreyaBranch *branch =
                (const FreyaBranch *)freya_vec_get(&stmt->branches,
                                                   j);
            walk_deps_expr(loader, dir, branch->condition);
            walk_deps_stmts(loader, dir, &branch->body);
        }
        walk_deps_stmts(loader, dir, &stmt->body);
        for (j = 0; j < stmt->arms.count; j++) {
            const FreyaMatchArm *arm =
                (const FreyaMatchArm *)freya_vec_get(&stmt->arms, j);
            walk_deps_expr(loader, dir, arm->value);
            walk_deps_stmts(loader, dir, &arm->body);
        }
        for (j = 0; j < stmt->select_arms.count; j++) {
            const FreyaSelectArm *arm =
                (const FreyaSelectArm *)freya_vec_get(
                    &stmt->select_arms, j);
            walk_deps_expr(loader, dir, arm->channel);
            walk_deps_expr(loader, dir, arm->value);
            walk_deps_stmts(loader, dir, &arm->body);
        }
    }
}

/* Reads one deps.frey's literal dependency declarations
   once per load. */
static void read_deps_decls(Loader *loader, const char *dir) {
    size_t i;
    const char *deps_path;
    size_t length = 0;
    char *source;
    FreyaLexResult lexed;
    FreyaParseResult parsed;
    for (i = 0; i < loader->dep_dirs.count; i++) {
        if (strcmp(*(const char *const *)freya_vec_get(
                       &loader->dep_dirs, i),
                   dir) == 0) {
            return;
        }
    }
    FREYA_VEC_PUSH(loader->arena, &loader->dep_dirs, const char *,
                   dir);
    deps_path = freya_loader_join_path(loader, dir, "deps.frey");
    source = freya_loader_read_file(deps_path, &length);
    if (source == NULL) {
        return;
    }
    loader->diags->current_file = deps_path;
    lexed = freya_lex(loader->arena, source, length, loader->diags);
    parsed = freya_parse(loader->arena, &lexed, loader->diags);
    loader->diags->current_file = NULL;
    free(source);
    if (freya_diag_has_errors(loader->diags)) {
        loader->failed = 1;
        return;
    }
    for (i = 0; i < parsed.program.functions.count; i++) {
        const FreyaFunction *function =
            (const FreyaFunction *)freya_vec_get(
                &parsed.program.functions, i);
        if (strcmp(function->name, "manifest") == 0) {
            walk_deps_stmts(loader, dir, &function->body);
        }
    }
}

static const DepDecl *find_dependency(Loader *loader,
                                      const char *importer_path,
                                      const char *crate_name,
                                      const char **governing_out) {
    const char *dir = governing_deps_dir(loader, importer_path);
    size_t i;
    *governing_out = dir;
    if (dir == NULL) {
        return NULL;
    }
    read_deps_decls(loader, dir);
    for (i = 0; i < loader->dep_decls.count; i++) {
        const DepDecl *decl =
            (const DepDecl *)freya_vec_get(&loader->dep_decls, i);
        if (strcmp(decl->dir, dir) == 0 &&
            strcmp(decl->name, crate_name) == 0) {
            return decl;
        }
    }
    return NULL;
}

static LockEntry *find_lock_entry(Loader *loader,
                                  const char *name) {
    size_t i;
    for (i = 0; i < loader->lock_entries.count; i++) {
        LockEntry *entry = (LockEntry *)freya_vec_get(
            &loader->lock_entries, i);
        if (strcmp(entry->name, name) == 0) {
            return entry;
        }
    }
    return NULL;
}

/* Finds the consumer project for a load: the nearest
   ancestor of the entry holding deps.frey or freya.lock,
   and reads its lockfile. A load with no such ancestor
   resolves no dependencies. */
void freya_loader_init_packages(Loader *loader,
                                const char *entry_path) {
    const char *dir = path_dir(loader, entry_path);
    while (dir != NULL) {
        if (freya_loader_file_exists(freya_loader_join_path(
                loader, dir, "deps.frey")) ||
            freya_loader_file_exists(freya_loader_join_path(
                loader, dir, "freya.lock"))) {
            loader->project_dir = dir;
            break;
        }
        dir = parent_dir(loader, dir);
    }
    if (loader->project_dir == NULL) {
        return;
    }
    {
        const char *lock_path = freya_loader_join_path(
            loader, loader->project_dir, "freya.lock");
        FreyaPackageLockEntry *entries = NULL;
        size_t count = 0;
        size_t i;
        int status =
            freya_package_lock_read(lock_path, &entries, &count);
        if (status < 0) {
            loader->lock_malformed = 1;
            return;
        }
        for (i = 0; i < count; i++) {
            LockEntry entry;
            entry.name =
                freya_arena_strdup(loader->arena, entries[i].name);
            entry.version = freya_arena_strdup(
                loader->arena, entries[i].version);
            entry.source =
                freya_arena_strdup(loader->arena, entries[i].source);
            entry.hash =
                freya_arena_strdup(loader->arena, entries[i].hash);
            entry.verified = 0;
            FREYA_VEC_PUSH(loader->arena, &loader->lock_entries,
                           LockEntry, entry);
        }
        freya_package_lock_free(entries, count);
    }
}

/* Loads a crate and the named submodule chain from one
   declared tree. The root must be declared in the graph. */
static int load_from_graph(Loader *loader, CrateGraph *graph,
                           const char *crate_name,
                           const char *rest,
                           const FreyaImport *import,
                           const char *importer_path,
                           size_t *target_out) {
    const ModuleDecl *root = find_module_decl(graph, crate_name);
    int inside_crate = importer_inside_crate(
        loader, graph, crate_name, importer_path);
    const char *prefix = crate_name;
    const char *cursor = rest;
    char message[1024];
    if (root == NULL) {
        return 0;
    }
    if (!load_declared_module(loader, graph, root, crate_name,
                              import, importer_path,
                              inside_crate, target_out)) {
        return 0;
    }
    while (cursor != NULL && *cursor != '\0') {
        const char *next = strstr(cursor, "::");
        const char *segment =
            next == NULL
                ? cursor
                : freya_arena_strndup(loader->arena, cursor,
                                      (size_t)(next - cursor));
        const ModuleDecl *decl;
        prefix = freya_loader_arena_join(loader, prefix,
                                         strlen(prefix), '\0',
                                         "::", 2);
        prefix = freya_loader_arena_join(
            loader, prefix, strlen(prefix), '\0', segment,
            strlen(segment));
        decl = find_module_decl(graph, prefix);
        if (decl == NULL) {
            snprintf(message, sizeof message,
                     "module '%s' is not in the declared module "
                     "tree in '%s': no declaration names '%s'; "
                     "add b.public_module(\"%s\", files: "
                     "[\"<module file>\"]) to build.frey - a "
                     "file no "
                     "declaration names is not part of the crate",
                     import->path, graph->build_path, prefix,
                     prefix);
            import_diag(loader, importer_path, import->span,
                        FREYA_DIAG_MODULE_NOT_FOUND, message);
            return 0;
        }
        if (!decl->is_pub && !inside_crate) {
            snprintf(message, sizeof message,
                     "module '%s' is private: build.frey "
                     "declares it with b.module, so only modules "
                     "inside crate '%s' may import it; declare "
                     "it with b.public_module for the project "
                     "or b.export_module outside the package",
                     prefix, crate_name);
            import_diag(loader, importer_path, import->span,
                        FREYA_DIAG_PRIVACY_PRIVATE, message);
            return 0;
        }
        if (decl->is_pub == 1 && !inside_crate &&
            loader->project_dir != NULL &&
            !freya_path_equal(graph->dir, loader->project_dir) &&
            !freya_path_has_prefix(importer_path, graph->dir)) {
            snprintf(message, sizeof message,
                     "module '%s' is public to its project: "
                     "build.frey declares it with "
                     "b.public_module, so modules outside the "
                     "package may not import it; declare it "
                     "with b.export_module to export it",
                     prefix);
            import_diag(loader, importer_path, import->span,
                        FREYA_DIAG_PRIVACY_PRIVATE, message);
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

/* Loads a declared dependency crate: a consumer path
   dependency in place, every other dependency from its
   locked FreyaPackages store entry. A store entry is
   verified against the lock hash before any file in it
   is read, so tampered store content is a hard error,
   never code that loads or runs; the declared-graph
   build verifies the same way in build_prepare.c, and
   this is the same check on the direct load path (freya
   run, check, and test). A package with its own
   build.frey resolves through its declared tree; a
   package without one is the single module mod.frey at
   its root, and declares no submodules. */
static int load_dependency_crate(Loader *loader,
                                 const char *importer_path,
                                 const FreyaImport *import,
                                 const char *crate_name,
                                 const char *rest,
                                 const DepDecl *dep,
                                 const char *governing,
                                 size_t *target_out) {
    char message[4096];
    LockEntry *lock = find_lock_entry(loader, crate_name);
    const char *package_dir;
    const char *build_path;
    if (loader->lock_malformed) {
        snprintf(message, sizeof message,
                 "freya.lock in '%s' is malformed; run freya "
                 "pkg install",
                 loader->project_dir == NULL
                     ? "."
                     : loader->project_dir);
        import_diag(loader, importer_path, import->span,
                    FREYA_DIAG_MODULE_NOT_FOUND, message);
        return 0;
    }
    if (lock == NULL) {
        snprintf(message, sizeof message,
                 "dependency '%s' is declared in '%s/deps.frey' "
                 "but is not in freya.lock; run freya pkg "
                 "install",
                 crate_name, governing);
        import_diag(loader, importer_path, import->span,
                    FREYA_DIAG_MODULE_NOT_FOUND, message);
        return 0;
    }
    if (strcmp(dep->kind, "path") == 0 &&
        loader->project_dir != NULL &&
        strcmp(governing, loader->project_dir) == 0) {
        package_dir = freya_loader_normalize_path(
            loader,
            freya_loader_join_path(loader, governing, dep->path));
    } else {
        char entry[2600];
        if (!freya_package_store_entry(entry, sizeof entry,
                                       lock->name,
                                       lock->version)) {
            snprintf(message, sizeof message,
                     "cannot determine the FreyaPackages store "
                     "location for dependency '%s'; set "
                     "FREYA_PACKAGES to the store directory",
                     crate_name);
            import_diag(loader, importer_path, import->span,
                        FREYA_DIAG_MODULE_NOT_FOUND, message);
            return 0;
        }
        package_dir = freya_arena_strdup(loader->arena, entry);
        if (!lock->verified &&
            freya_package_dir_is_symlink(package_dir)) {
            snprintf(message, sizeof message,
                     "dependency '%s' %s in the "
                     "FreyaPackages store at '%s' is a "
                     "symlink out of the store; refusing "
                     "to load package code from outside "
                     "the locked tree, remove the entry "
                     "and run freya pkg install",
                     crate_name, lock->version,
                     package_dir);
            import_diag(loader, importer_path, import->span,
                        FREYA_DIAG_BUILD_PACKAGE, message);
            return 0;
        }
        if (!lock->verified) {
            char link_error[1024];
            if (freya_package_check_symlinks(
                    package_dir, 1, link_error,
                    sizeof link_error) == 0) {
                snprintf(message, sizeof message,
                         "dependency '%s' %s in the "
                         "FreyaPackages store at '%s' "
                         "is not a contained package "
                         "tree: %s; "
                         "refusing to load package code "
                         "from outside the locked tree",
                         crate_name, lock->version,
                         package_dir, link_error);
                import_diag(loader, importer_path,
                            import->span,
                            FREYA_DIAG_BUILD_PACKAGE,
                            message);
                return 0;
            }
        }
        if (!freya_loader_file_exists(freya_loader_join_path(
                loader, package_dir, "deps.frey")) &&
            !freya_loader_file_exists(freya_loader_join_path(
                loader, package_dir, "build.frey")) &&
            !freya_loader_file_exists(freya_loader_join_path(
                loader, package_dir, "mod.frey"))) {
            snprintf(message, sizeof message,
                     "dependency '%s' %s is not installed in "
                     "the FreyaPackages store at '%s'; run "
                     "freya pkg install",
                     crate_name, lock->version, package_dir);
            import_diag(loader, importer_path, import->span,
                        FREYA_DIAG_MODULE_NOT_FOUND, message);
            return 0;
        }
        if (!lock->verified) {
            char hex[65];
            char actual[80];
            int hashed;
            if (strcmp(lock->hash, "-") == 0) {
                snprintf(message, sizeof message,
                         "dependency '%s' %s is locked "
                         "without a hash but resolves from library "
                         "the FreyaPackages store at '%s'; "
                         "only a path dependency the consumer "
                         "project itself declares stays in "
                         "place unhashed, so run freya pkg "
                         "install to write a lock that pins "
                         "this package",
                         crate_name, lock->version,
                         package_dir);
                import_diag(loader, importer_path,
                            import->span,
                            FREYA_DIAG_BUILD_PACKAGE,
                            message);
                return 0;
            }
            hashed = freya_package_tree_hash(package_dir, hex);
            if (!hashed || strcmp(lock->hash + 7, hex) != 0) {
                if (hashed) {
                    snprintf(actual, sizeof actual,
                             "sha256:%s", hex);
                } else {
                    snprintf(actual, sizeof actual,
                             "<unreadable>");
                }
                snprintf(message, sizeof message,
                         "hash mismatch for %s %s: "
                         "freya.lock pins %s but the "
                         "FreyaPackages store entry %s "
                         "hashes to %s; refusing to load "
                         "package code that does not match "
                         "freya.lock",
                         crate_name, lock->version, lock->hash,
                         package_dir, actual);
                import_diag(loader, importer_path,
                            import->span,
                            FREYA_DIAG_BUILD_PACKAGE,
                            message);
                return 0;
            }
            lock->verified = 1;
        }
    }
    build_path =
        freya_loader_join_path(loader, package_dir, "build.frey");
    if (freya_loader_file_exists(build_path)) {
        CrateGraph *graph = NULL;
        size_t i;
        for (i = 0; i < loader->graphs.count; i++) {
            CrateGraph *candidate = *(CrateGraph **)freya_vec_get(
                &loader->graphs, i);
            if (strcmp(candidate->build_path, build_path) == 0) {
                graph = candidate;
                break;
            }
        }
        if (graph == NULL) {
            graph = parse_crate_graph(loader, build_path,
                                      package_dir);
        }
        if (graph->failed) {
            return 0;
        }
        if (find_module_decl(graph, crate_name) == NULL) {
            snprintf(message, sizeof message,
                     "dependency '%s' at '%s' declares no crate "
                     "'%s' in its build.frey",
                     crate_name, package_dir, crate_name);
            import_diag(loader, importer_path, import->span,
                        FREYA_DIAG_MODULE_NOT_FOUND, message);
            return 0;
        }
        return load_from_graph(loader, graph, crate_name, rest,
                               import, importer_path, target_out);
    }
    if (rest != NULL && rest[0] != '\0') {
        snprintf(message, sizeof message,
                 "module '%s' is not declared by dependency "
                 "'%s': the package at '%s' has no build.frey, "
                 "so it is the single module '%s' and declares "
                 "no submodules",
                 import->path, crate_name, package_dir,
                 crate_name);
        import_diag(loader, importer_path, import->span,
                    FREYA_DIAG_MODULE_NOT_FOUND, message);
        return 0;
    }
    {
        CrateGraph *graph = (CrateGraph *)freya_arena_alloc(
            loader->arena, sizeof *graph);
        ModuleDecl decl;
        memset(graph, 0, sizeof *graph);
        graph->build_path = freya_loader_join_path(
            loader, package_dir, "deps.frey");
        graph->dir = package_dir;
        freya_vec_init(&graph->modules, sizeof(ModuleDecl));
        memset(&decl, 0, sizeof decl);
        decl.path = crate_name;
        freya_vec_init(&decl.file_bases, sizeof(const char *));
        FREYA_VEC_PUSH(loader->arena, &decl.file_bases,
                       const char *, "mod");
        decl.is_pub = 2; /* mod.frey is the exported root */
        decl.span = import->span;
        FREYA_VEC_PUSH(loader->arena, &graph->modules, ModuleDecl,
                       decl);
        return load_from_graph(loader, graph, crate_name, rest,
                               import, importer_path, target_out);
    }
}


/* Whether parent::item names a declared submodule, without
   loading it or diagnosing: the FROM ... IMPORT item
   resolution asks this beside the declaration lookup in the
   parent module, and a name that is both is ambiguous. The
   parent module has already loaded when this is asked, so
   its tree is parsed and registered; std answers from the
   installed tree. A dependency package with no build.frey
   declares no submodules, and its synthetic tree is not
   registered, so it answers no here. */
int freya_loader_submodule_declared(Loader *loader,
                                    const char *parent_path,
                                    const char *item_name) {
    const char *separator = strstr(parent_path, "::");
    const char *crate_name =
        separator == NULL
            ? parent_path
            : freya_arena_strndup(loader->arena, parent_path,
                                  (size_t)(separator - parent_path));
    char *joined;
    size_t i;
    if (strcmp(crate_name, "std") == 0) {
        ModuleFiles files;
        FreyaStdSearch search;
        const char *rest = separator == NULL ? item_name : NULL;
        char *rest_path;
        if (rest == NULL) {
            const char *full = freya_loader_arena_join(
                loader, parent_path, strlen(parent_path), '\0',
                "::", 2);
            full = freya_loader_arena_join(loader, full,
                                           strlen(full), '\0',
                                           item_name,
                                           strlen(item_name));
            rest = full + strlen("std::");
        }
        rest_path = segments_to_path(loader, rest);
        return freya_loader_resolve_std_path(loader, rest_path,
                                             &files, &search) != 0;
    }
    joined = freya_loader_arena_join(loader, parent_path,
                                     strlen(parent_path), '\0',
                                     "::", 2);
    joined = freya_loader_arena_join(loader, joined,
                                     strlen(joined), '\0',
                                     item_name,
                                     strlen(item_name));
    for (i = 0; i < loader->graphs.count; i++) {
        const CrateGraph *graph =
            *(CrateGraph *const *)freya_vec_get(&loader->graphs, i);
        if (find_module_decl(graph, joined) != NULL) {
            return 1;
        }
    }
    return 0;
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

    if (strcmp(crate_name, "std") == 0) {
        ModuleFiles files;
        char *rest_path;
        int found;
        if (rest == NULL) {
            import_diag(loader, importer_path, import->span,
                        FREYA_DIAG_MODULE_NOT_FOUND,
                        "std is a crate of modules, not a module");
            return 0;
        }
        rest_path = segments_to_path(loader, rest);
        {
            FreyaStdSearch search;
            found = freya_loader_resolve_std_path(
                loader, rest_path, &files, &search);
            if (found == 0) {
                /* Three different failures share this code
                   and must not share a message. An explicit
                   FREYA_STD that does not name a directory
                   is a misconfiguration: name the value and
                   state that nothing else was searched,
                   because the installed library behind it
                   must not mask the mistake. A std tree that
                   exists with no such module is a typo (or,
                   under FREYA_STD, the wrong tree): name
                   the module, suggest the closest one, and
                   keep the searched roots out of it. No std
                   tree anywhere searched is a broken
                   install: short headline, the actionable
                   fix in the help, and the redacted roots
                   in a note block, never a kilobyte
                   one-liner naming a build cache, and never
                   advice to check build.frey for an install
                   problem. */
                loader->diags->current_file = importer_path;
                if (search.explicit_env &&
                    !search.explicit_root_is_directory) {
                    freya_diag_add_note(
                        loader->arena, loader->diags,
                        import->span,
                        FREYA_DIAG_MODULE_NOT_FOUND,
                        "invalid FREYA_STD",
                        "set FREYA_STD to the directory "
                        "containing the standard library "
                        "modules, or unset it to use the "
                        "installed library",
                        "no other standard library location "
                        "was searched because FREYA_STD is set",
                        "FREYA_STD '%s' is not a standard "
                        "library directory while importing "
                        "'%s'",
                        search.explicit_root_display,
                        import->path);
                } else if (search.existing_root != NULL) {
                    char help[256];
                    char note[1024];
                    if (search.suggestion != NULL) {
                        snprintf(help, sizeof help,
                                 "did you mean 'std::%s'?",
                                 search.suggestion);
                    } else if (search.explicit_env) {
                        snprintf(help, sizeof help,
                                 "check FREYA_STD points at "
                                 "the standard library "
                                 "directory, or unset it to "
                                 "use the installed library");
                    } else {
                        snprintf(help, sizeof help,
                                 "check the spelling against "
                                 "the modules in the standard "
                                 "library");
                    }
                    if (search.explicit_env) {
                        snprintf(note, sizeof note,
                                 "standard library root: %s "
                                 "(from FREYA_STD; no other "
                                 "location was searched)",
                                 search.existing_root_display);
                    } else {
                        snprintf(note, sizeof note,
                                 "standard library root: %s",
                                 search.existing_root_display);
                    }
                    freya_diag_add_note(
                        loader->arena, loader->diags,
                        import->span,
                        FREYA_DIAG_MODULE_NOT_FOUND,
                        "no such module in std", help, note,
                        "module '%s' not found in the standard "
                        "library",
                        import->path);
                } else {
                    freya_diag_add_note(
                        loader->arena, loader->diags,
                        import->span,
                        FREYA_DIAG_MODULE_NOT_FOUND,
                        "standard library not found",
                        "reinstall Freya or set FREYA_STD to "
                        "the directory containing the standard "
                        "library modules",
                        search.searched_note,
                        "standard library not found while "
                        "importing '%s'",
                        import->path);
                }
                loader->diags->current_file = NULL;
                loader->failed = 1;
                return 0;
            }
        }
        return freya_loader_load_module(
            loader, files.primary, files.companion, import->alias,
            import->span, importer_path, 1, "std", target_out);
    }

    graph = find_crate_graph(loader, importer_path);
    if (graph != NULL && graph->failed) {
        return 0; /* build.frey diagnostics already emitted */
    }
    root = graph == NULL ? NULL
                         : find_module_decl(graph, crate_name);
    if (root != NULL) {
        return load_from_graph(loader, graph, crate_name, rest,
                               import, importer_path, target_out);
    }
    {
        const char *governing = NULL;
        const DepDecl *dep = find_dependency(
            loader, importer_path, crate_name, &governing);
        if (dep != NULL) {
            return load_dependency_crate(
                loader, importer_path, import, crate_name, rest,
                dep, governing, target_out);
        }
        if (loader->failed) {
            return 0; /* deps.frey diagnostics already emitted */
        }
    }
    if (graph == NULL) {
        snprintf(message, sizeof message,
                 "cannot find crate '%s': no build.frey at or "
                 "above '%s' declares it and no deps.frey "
                 "declares it as a dependency; declare the "
                 "tree in build.frey with b.crate(\"%s\", "
                 "root: \"<root module file>\") or declare "
                 "the dependency in deps.frey",
                 crate_name, importer_path, crate_name);
    } else {
        char declared[512];
        size_t used = 0;
        size_t i;
        const char *suggestion = NULL;
        size_t suggestion_distance =
            strlen(crate_name) < 3 ? strlen(crate_name) : 3;
        char suggestion_text[192];
        declared[0] = '\0';
        suggestion_text[0] = '\0';
        for (i = 0; i < graph->modules.count; i++) {
            const ModuleDecl *decl = (const ModuleDecl *)
                freya_vec_get(&graph->modules, i);
            int wrote;
            size_t distance;
            if (strstr(decl->path, "::") != NULL) {
                continue;
            }
            distance = freya_edit_distance_below(
                crate_name, strlen(crate_name), decl->path,
                suggestion_distance);
            if (distance > 0 &&
                distance < suggestion_distance) {
                suggestion_distance = distance;
                suggestion = decl->path;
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
        if (suggestion != NULL) {
            snprintf(suggestion_text, sizeof suggestion_text,
                     "; did you mean '%s'?", suggestion);
        }
        snprintf(message, sizeof message,
                 "unknown crate '%s' in '%s' (declared crates: "
                 "%s)%s; add b.crate(\"%s\", root: \"<root module "
                 "file>\") to build.frey, declare it as a "
                 "dependency in deps.frey, or fix the import",
                 crate_name, graph->build_path,
                 declared[0] != '\0' ? declared : "none",
                 suggestion_text, crate_name);
    }
    import_diag(loader, importer_path, import->span,
                FREYA_DIAG_MODULE_NOT_FOUND, message);
    return 0;
}
