#include "module/loader_internal.h"

/* Reading, parsing, and merging one module and its
   imports, depth-first. */

/* Stamps the defining file on every declaration that carries
   one, so diagnostics in a merged module point at the file
   the declaration was written in, not the module primary.
   Trait and impl methods carry their own file field. */
static void stamp_vec_files(FreyaVec *vec, size_t file_offset,
                            const char *path) {
    size_t i;
    for (i = 0; i < vec->count; i++) {
        *(const char **)((char *)freya_vec_get(vec, i) +
                         file_offset) = path;
    }
}

static void stamp_program_files(FreyaProgram *program,
                                const char *path) {
    static const struct {
        size_t vec_offset;
        size_t file_offset;
    } TABLES[] = {
        {offsetof(FreyaProgram, functions),
         offsetof(FreyaFunction, file)},
        {offsetof(FreyaProgram, structs),
         offsetof(FreyaStructDecl, file)},
        {offsetof(FreyaProgram, enums),
         offsetof(FreyaEnumDecl, file)},
        {offsetof(FreyaProgram, traits),
         offsetof(FreyaTraitDecl, file)},
        {offsetof(FreyaProgram, impls),
         offsetof(FreyaImplDecl, file)},
        {offsetof(FreyaProgram, aliases),
         offsetof(FreyaAliasDecl, file)},
        {offsetof(FreyaProgram, constants),
         offsetof(FreyaConstDecl, file)},
        {offsetof(FreyaProgram, macros),
         offsetof(FreyaMacroDecl, file)},
        {offsetof(FreyaProgram, comptime_functions),
         offsetof(FreyaComptimeDecl, file)},
    };
    size_t i;
    size_t t;
    for (t = 0; t < sizeof TABLES / sizeof TABLES[0]; t++) {
        stamp_vec_files(
            (FreyaVec *)((char *)program + TABLES[t].vec_offset),
            TABLES[t].file_offset, path);
    }
    for (i = 0; i < program->traits.count; i++) {
        FreyaTraitDecl *decl =
            (FreyaTraitDecl *)freya_vec_get(&program->traits, i);
        stamp_vec_files(&decl->methods,
                        offsetof(FreyaFunction, file), path);
    }
    for (i = 0; i < program->impls.count; i++) {
        FreyaImplDecl *impl =
            (FreyaImplDecl *)freya_vec_get(&program->impls, i);
        stamp_vec_files(&impl->methods,
                        offsetof(FreyaFunction, file), path);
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
                            FREYA_DIAG_MODULE_AMBIGUOUS,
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

int freya_loader_load_module(Loader *loader, const char *path,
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
                    FREYA_DIAG_MODULE_CYCLE,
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
        source = freya_loader_read_source(loader, path, &length);
    }
    if (source == NULL) {
        if (importer_path == NULL) {
            return -1; /* entry file: caller reports exit 2 */
        }
        loader->diags->current_file = importer_path;
        freya_diag_add(loader->arena, loader->diags, import_span,
            FREYA_DIAG_MODULE_NOT_FOUND,
                       "cannot read imported module '%s'", path);
        loader->diags->current_file = NULL;
        loader->failed = 1;
        return 0;
    }

    memset(&module, 0, sizeof module);
    module.path = path;
    module.companion_path = companion_path;
    module.qualifier =
        qualifier_hint == NULL ? "" : freya_loader_unique_qualifier(loader, qualifier_hint);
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
        char *companion_source = freya_loader_read_source(
            loader, companion_path, &companion_length);
        if (companion_source == NULL) {
            loader->diags->current_file = importer_path;
            freya_diag_add(loader->arena, loader->diags, import_span,
                FREYA_DIAG_MODULE_NOT_FOUND,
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
            {
                static const struct {
                    size_t vec_offset;
                    long builtin_offset;
                } TABLES[] = {
                    {offsetof(FreyaProgram, imports), -1},
                    {offsetof(FreyaProgram, uses), -1},
                    {offsetof(FreyaProgram, functions), -1},
                    {offsetof(FreyaProgram, structs),
                     (long)offsetof(FreyaStructDecl, is_builtin)},
                    {offsetof(FreyaProgram, enums),
                     (long)offsetof(FreyaEnumDecl, is_builtin)},
                    {offsetof(FreyaProgram, impls), -1},
                    {offsetof(FreyaProgram, traits),
                     (long)offsetof(FreyaTraitDecl, is_builtin)},
                    {offsetof(FreyaProgram, aliases), -1},
                    {offsetof(FreyaProgram, constants), -1},
                    {offsetof(FreyaProgram, macros), -1},
                    {offsetof(FreyaProgram, item_macros), -1},
                    {offsetof(FreyaProgram, comptime_functions), -1},
                };
                size_t t;
                for (t = 0; t < sizeof TABLES / sizeof TABLES[0];
                     t++) {
                    merge_vec_at(
                        loader,
                        (FreyaVec *)((char *)&parsed.program +
                                     TABLES[t].vec_offset),
                        (const FreyaVec *)(
                            (const char *)&companion_parsed.program +
                            TABLES[t].vec_offset),
                        TABLES[t].builtin_offset);
                }
            }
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
        int import_is_stdlib = 0;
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
                    FREYA_DIAG_MODULE_AMBIGUOUS,
                               "module alias '%s' is imported twice",
                               import->alias);
                loader->diags->current_file = NULL;
                loader->failed = 1;
            }
        }
        if (freya_loader_is_absolute_import(import->path)) {
            loader->diags->current_file = path;
            freya_diag_add(
                loader->arena, loader->diags, import->span,
                    FREYA_DIAG_MODULE_INVALID_IMPORT,
                "import path '%s' must not be an absolute path; "
                "write a crate-qualified import (import "
                "core::net as net) or a module name relative to "
                "the importing file",
                import->path);
            loader->diags->current_file = NULL;
            loader->failed = 1;
            continue;
        }
        if (import->is_crate_path) {
            /* Segments joined by '/' so the sandbox policy and
               the std check below see the same module name the
               string form writes; resolution itself goes
               through the declared tree, never this base. */
            char *joined =
                freya_arena_strdup(loader->arena, import->path);
            size_t k;
            for (k = 0; joined[k] != '\0'; k++) {
                if (joined[k] == ':' && joined[k + 1] == ':') {
                    joined[k] = '/';
                    memmove(joined + k + 1, joined + k + 2,
                            strlen(joined + k + 2) + 1);
                }
            }
            base = joined;
        } else {
            base = freya_loader_import_base(loader, import->path);
        }
        if (base == NULL) {
            loader->diags->current_file = path;
            freya_diag_add(
                loader->arena, loader->diags, import->span,
                    FREYA_DIAG_MODULE_INVALID_IMPORT,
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
                    FREYA_DIAG_BUILD_SANDBOX,
                "import '%s' is not allowed in a %s file: "
                "analysis may import only \"%s\"; file, "
                "environment, process, and network access "
                "are not available while the declaration "
                "is analyzed",
                import->path,
                loader->policy->file_kind == NULL
                    ? "build"
                    : loader->policy->file_kind,
                loader->policy->allowed_std_module);
            loader->diags->current_file = NULL;
            loader->failed = 1;
            continue;
        }
        if (import->is_crate_path && import->path[0] == '\0') {
            /* Malformed segment: the parser already recorded
               the diagnostic; resolving an empty crate name
               would only cascade. */
            continue;
        }
        if (import->is_crate_path) {
            if (!freya_loader_load_crate_import(loader, path, import,
                                                &target)) {
                continue;
            }
            resolved.alias = import->alias;
            resolved.target = target;
            FREYA_VEC_PUSH(
                loader->arena,
                &((Module *)freya_vec_get(&loader->modules, index))
                     ->resolved,
                ResolvedImport, resolved);
            continue;
        } else if (freya_loader_is_std_import(base)) {
            if (!freya_loader_std_rest_is_safe(base + 4)) {
                loader->diags->current_file = path;
                freya_diag_add(loader->arena, loader->diags,
                               import->span, FREYA_DIAG_MODULE_INVALID_IMPORT,
                               "std import path '%s' must stay "
                               "inside the std directory",
                               import->path);
                loader->diags->current_file = NULL;
                loader->failed = 1;
                continue;
            }
            import_is_stdlib = 1;
            {
                const char *searched = NULL;
                found = freya_loader_resolve_std_path(
                    loader, base + 4, &files, &searched);
                if (found == 0) {
                    loader->diags->current_file = path;
                    freya_diag_add(
                        loader->arena, loader->diags,
                        import->span, FREYA_DIAG_MODULE_NOT_FOUND,
                        "cannot find standard library module "
                        "'%s' (searched %s for %s.frey, "
                        "%s.typed.frey, and %s/mod.frey%s)",
                        import->path, searched, base + 4,
                        base + 4, base + 4,
                        freya_loader_std_env_note());
                    loader->diags->current_file = NULL;
                    loader->failed = 1;
                    continue;
                }
            }
        } else {
            /* A string import whose first component names a
               crate declared in build.frey is on the migration
               path: when a relative or vendored module also
               matches, the import is ambiguous; when nothing
               matches, the diagnostic teaches the crate
               spelling. Std modules keep their own resolution
               and never consult the project graph. */
            const CrateGraph *graph = NULL;
            const ModuleDecl *declared = NULL;
            const char *crate_spelling = NULL;
            const char *relative_base;
            if (!is_stdlib) {
                const char *slash = strchr(base, '/');
                const char *first =
                    slash == NULL
                        ? base
                        : freya_arena_strndup(
                              loader->arena, base,
                              (size_t)(slash - base));
                declared = freya_loader_declared_crate(
                    loader, path, first, &graph);
                if (declared != NULL) {
                    /* The crate spelling of this import: base
                       with '/' expanded to '::'. */
                    {
                        char *grown = (char *)freya_arena_alloc(
                            loader->arena, strlen(base) * 2 + 1);
                        size_t read_at = 0;
                        size_t write_at = 0;
                        while (base[read_at] != '\0') {
                            if (base[read_at] == '/') {
                                grown[write_at++] = ':';
                                grown[write_at++] = ':';
                                read_at++;
                            } else {
                                grown[write_at++] =
                                    base[read_at++];
                            }
                        }
                        grown[write_at] = '\0';
                        crate_spelling = grown;
                    }
                }
            }
            /* Relative to the importing file first; a file
               beside the importer shadows a vendored package
               of the same name, deterministically. */
            relative_base =
                freya_loader_resolve_import_path(loader, path, base);
            found = freya_loader_probe_module(loader, relative_base,
                                              &files);
            if (found == 0) {
                /* Vendored dependency: search vendor/ beside
                   each ancestor directory of the importer, so
                   import "greeter" finds
                   vendor/greeter/mod.frey at the package root
                   and import "greeter/util" finds
                   vendor/greeter/util.frey. */
                const char *dir = path;
                while (found == 0) {
                    const char *slash = freya_loader_find_last_separator(dir);
                    char *vendor_base;
                    if (slash == NULL) {
                        /* The last ancestor is the working
                           directory itself: vendor/ beside
                           the project root, which is where
                           freya pkg install puts it when
                           the importer lives in src/. */
                        found = freya_loader_probe_module(
                            loader,
                            freya_loader_join_path(
                                loader, "vendor", base),
                            &files);
                        break;
                    }
                    vendor_base = (char *)freya_arena_alloc(
                        loader->arena,
                        (size_t)(slash - dir) + 8);
                    memcpy(vendor_base, dir,
                           (size_t)(slash - dir));
                    memcpy(vendor_base + (slash - dir), "/vendor",
                           8);
                    found = freya_loader_probe_module(
                        loader, freya_loader_join_path(loader, vendor_base, base),
                        &files);
                    if (slash == dir) {
                        break;
                    }
                    dir = freya_arena_strndup(
                        loader->arena, dir,
                        (size_t)(slash - dir));
                }
            }
            /* A spelling that resolves to a declared tree
               node never bypasses the tree: a relative path
               such as "../lib/core" names no crate in its
               first component, so the check above cannot
               see it, but the resolved file is the declared
               module and the diagnostic names the crate
               import to write. This runs before the
               not-found and ambiguity diagnostics so the
               suggestion is the declared module actually
               reached, and it also covers a declared file
               that is missing on disk. */
            if (!is_stdlib &&
                freya_loader_diagnose_declared_string_import(
                    loader, path, import, relative_base, &files)) {
                continue;
            }
            if (found == 0 && declared != NULL) {
                loader->diags->current_file = path;
                freya_diag_add(
                    loader->arena, loader->diags, import->span,
                        FREYA_DIAG_MODULE_NOT_FOUND,
                    "cannot find module '%s' beside the importing "
                    "file or in vendor/; '%s' is a crate declared "
                    "in '%s' (root '%s'), so write 'import %s as "
                    "%s' - crate imports do not resolve relative "
                    "to the importing file",
                    import->path, declared->path,
                    graph->build_path, declared->file_base,
                    crate_spelling, import->alias);
                loader->diags->current_file = NULL;
                loader->failed = 1;
                continue;
            }
            if (found == 0) {
                loader->diags->current_file = path;
                freya_diag_add(
                    loader->arena, loader->diags, import->span,
                        FREYA_DIAG_MODULE_NOT_FOUND,
                    "cannot find module '%s' (searched beside "
                    "the importing file and in vendor/ for "
                    "%s.frey, %s.typed.frey, and %s/mod.frey)",
                    import->path, base, base, base);
                loader->diags->current_file = NULL;
                loader->failed = 1;
                continue;
            }
            if (found > 0 && declared != NULL) {
                loader->diags->current_file = path;
                freya_diag_add(
                    loader->arena, loader->diags, import->span,
                        FREYA_DIAG_MODULE_AMBIGUOUS,
                    "import '%s' is ambiguous: '%s' is a crate "
                    "declared in '%s' (root '%s') and a module "
                    "also resolves relative to the importing "
                    "file ('%s'); write 'import %s as %s' for "
                    "the crate module, or rename the local "
                    "module or the crate",
                    import->path, declared->path,
                    graph->build_path, declared->file_base,
                    files.primary, crate_spelling, import->alias);
                loader->diags->current_file = NULL;
                loader->failed = 1;
                continue;
            }
        }
        if (found < 0) {
            loader->diags->current_file = path;
            freya_diag_add(
                loader->arena, loader->diags, import->span,
                    FREYA_DIAG_MODULE_AMBIGUOUS,
                "import '%s' is ambiguous: both a file module "
                "(%s.frey or %s.typed.frey) and a directory "
                "module (%s/mod.frey) exist; remove one",
                import->path, base, base, base);
            loader->diags->current_file = NULL;
            loader->failed = 1;
            continue;
        }
        if (!freya_loader_load_module(loader, files.primary, files.companion,
                         import->alias, import->span, path,
                         import_is_stdlib, &target)) {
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

