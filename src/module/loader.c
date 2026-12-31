#include "module/loader_internal.h"

/* Reading, parsing, and merging one module and its
   imports, depth-first. */

/* Stamps the defining file on every declaration that carries
   one, so diagnostics in a merged module point at the file
   the declaration was written in, not the module primary.
   Trait and implement methods carry their own file field. */
static void stamp_vec_files(FreyaVec *vec, size_t file_offset,
                            const char *path) {
    size_t i;
    for (i = 0; i < vec->count; i++) {
        *(const char **)((char *)freya_vec_get(vec, i) +
                         file_offset) = path;
    }
}

static void stamp_program_files(FreyaProgram *program,
                                const char *path,
                                const char *package_root) {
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
        {offsetof(FreyaProgram, implement_blocks),
         offsetof(FreyaImplementDecl, file)},
        {offsetof(FreyaProgram, aliases),
         offsetof(FreyaAliasDecl, file)},
        {offsetof(FreyaProgram, constants),
         offsetof(FreyaConstantDecl, file)},
        {offsetof(FreyaProgram, annotation_decls),
         offsetof(FreyaAnnotationDecl, file)},
    };
    size_t i;
    size_t t;
    for (t = 0; t < sizeof TABLES / sizeof TABLES[0]; t++) {
        stamp_vec_files(
            (FreyaVec *)((char *)program + TABLES[t].vec_offset),
            TABLES[t].file_offset, path);
    }
    for (i = 0; i < program->imports.count; i++) {
        ((FreyaImport *)freya_vec_get(&program->imports, i))
            ->file = path;
    }
    for (i = 0; i < program->uses.count; i++) {
        ((FreyaUse *)freya_vec_get(&program->uses, i))->file =
            path;
    }
    for (i = 0; i < program->traits.count; i++) {
        FreyaTraitDecl *decl =
            (FreyaTraitDecl *)freya_vec_get(&program->traits, i);
        stamp_vec_files(&decl->methods,
                        offsetof(FreyaFunction, file), path);
    }
    for (i = 0; i < program->implement_blocks.count; i++) {
        FreyaImplementDecl *implement =
            (FreyaImplementDecl *)freya_vec_get(&program->implement_blocks, i);
        stamp_vec_files(&implement->methods,
                        offsetof(FreyaFunction, file), path);
    }
    /* Package root on the declarations member access checks:
       functions, structures, implement blocks, and methods. */
    stamp_vec_files(&program->functions,
                    offsetof(FreyaFunction, package_root),
                    package_root);
    stamp_vec_files(&program->structs,
                    offsetof(FreyaStructDecl, package_root),
                    package_root);
    stamp_vec_files(&program->implement_blocks,
                    offsetof(FreyaImplementDecl, package_root),
                    package_root);
    for (i = 0; i < program->traits.count; i++) {
        FreyaTraitDecl *decl =
            (FreyaTraitDecl *)freya_vec_get(&program->traits, i);
        stamp_vec_files(&decl->methods,
                        offsetof(FreyaFunction, package_root),
                        package_root);
    }
    for (i = 0; i < program->implement_blocks.count; i++) {
        FreyaImplementDecl *implement =
            (FreyaImplementDecl *)freya_vec_get(&program->implement_blocks, i);
        stamp_vec_files(&implement->methods,
                        offsetof(FreyaFunction, package_root),
                        package_root);
    }
}

/* builtin_offset >= 0 drops the parser's synthetic builtin
   declarations from the companion: the primary already
   carries one copy, and a second would read as a duplicate
   definition of Pair, Maybe, and the builtin traits. */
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


/* A name defined in two files merged into one module is
   ambiguous: files of one module merge declarations, they
   never override each other, and a typed companion adds
   the native surface beside the Freya implementation. The
   diagnostic names both files, the accumulated declaration
   through its stamped defining file. */
static void check_merge_duplicates(Loader *loader,
                                   const FreyaProgram *accumulated,
                                   const FreyaProgram *other,
                                   const char *other_path,
                                   int is_companion) {
    _Static_assert(offsetof(FreyaFunction, name) == 0, "name first");
    _Static_assert(offsetof(FreyaStructDecl, name) == 0, "name first");
    _Static_assert(offsetof(FreyaEnumDecl, name) == 0, "name first");
    _Static_assert(offsetof(FreyaTraitDecl, name) == 0, "name first");
    _Static_assert(offsetof(FreyaAliasDecl, name) == 0, "name first");
    _Static_assert(offsetof(FreyaConstantDecl, name) == 0, "name first");
    _Static_assert(offsetof(FreyaAnnotationDecl, name) == 0,
                   "name first");
    /* Every declaration struct carries its span right after
       the name; the duplicate diagnostic points at the
       second definition through that common layout. */
    _Static_assert(offsetof(FreyaFunction, span) ==
                       sizeof(const char *),
                   "span second");
    _Static_assert(offsetof(FreyaStructDecl, span) ==
                       sizeof(const char *),
                   "span second");
    _Static_assert(offsetof(FreyaEnumDecl, span) ==
                       sizeof(const char *),
                   "span second");
    _Static_assert(offsetof(FreyaTraitDecl, span) ==
                       sizeof(const char *),
                   "span second");
    _Static_assert(offsetof(FreyaAliasDecl, span) ==
                       sizeof(const char *),
                   "span second");
    _Static_assert(offsetof(FreyaConstantDecl, span) ==
                       sizeof(const char *),
                   "span second");
    _Static_assert(offsetof(FreyaAnnotationDecl, span) ==
                       sizeof(const char *),
                   "span second");
    static const struct {
        size_t offset;
        long builtin_offset;
        size_t file_offset;
        const char *kind;
    } tables[] = {
        {offsetof(FreyaProgram, functions), -1,
         offsetof(FreyaFunction, file), "function"},
        {offsetof(FreyaProgram, structs),
         (long)offsetof(FreyaStructDecl, is_builtin),
         offsetof(FreyaStructDecl, file), "structure"},
        {offsetof(FreyaProgram, enums),
         (long)offsetof(FreyaEnumDecl, is_builtin),
         offsetof(FreyaEnumDecl, file), "enumeration"},
        {offsetof(FreyaProgram, traits),
         (long)offsetof(FreyaTraitDecl, is_builtin),
         offsetof(FreyaTraitDecl, file), "trait"},
        {offsetof(FreyaProgram, aliases), -1,
         offsetof(FreyaAliasDecl, file), "type alias"},
        {offsetof(FreyaProgram, constants), -1,
         offsetof(FreyaConstantDecl, file), "constant"},
        {offsetof(FreyaProgram, annotation_decls), -1,
         offsetof(FreyaAnnotationDecl, file), "annotation"},
    };
    size_t t;
    for (t = 0; t < sizeof tables / sizeof tables[0]; t++) {
        const FreyaVec *left =
            (const FreyaVec *)((const char *)accumulated +
                               tables[t].offset);
        const FreyaVec *right =
            (const FreyaVec *)((const char *)other +
                               tables[t].offset);
        size_t i;
        size_t j;
        for (i = 0; i < left->count; i++) {
            const void *decl = freya_vec_get(left, i);
            const char *name = *(const char *const *)decl;
            const char *origin =
                *(const char *const *)((const char *)decl +
                                       tables[t].file_offset);
            if (name == NULL ||
                (tables[t].builtin_offset >= 0 &&
                 *(const int *)((const char *)decl +
                                tables[t].builtin_offset))) {
                continue;
            }
            for (j = 0; j < right->count; j++) {
                const void *candidate = freya_vec_get(right, j);
                const char *other_name =
                    *(const char *const *)candidate;
                if (tables[t].builtin_offset >= 0 &&
                    *(const int *)((const char *)candidate +
                                   tables[t].builtin_offset)) {
                    continue;
                }
                if (other_name != NULL &&
                    strcmp(name, other_name) == 0 &&
                    !(tables[t].offset ==
                          offsetof(FreyaProgram, functions) &&
                      (((const FreyaFunction *)decl)->is_overload ||
                       ((const FreyaFunction *)candidate)
                           ->is_overload))) {
                    /* Overload members of one set may be
                       declared across the files of one module;
                       the checker validates the set as a
                       whole, including a plain function
                       sharing the name, which the checker
                       reports as a mixed set. */
                    FreyaSpan span = *(const FreyaSpan *)(
                        (const char *)candidate +
                        sizeof(const char *));
                    loader->diags->current_file = other_path;
                    if (is_companion) {
                        freya_diag_add(
                            loader->arena, loader->diags,
                            span,
                            FREYA_DIAG_MODULE_DUPLICATE,
                            "%s '%s' is defined in both '%s' and "
                            "'%s'; a typed companion adds "
                            "declarations, it does not override "
                            "them",
                            tables[t].kind, name,
                            origin == NULL ? other_path : origin,
                            other_path);
                    } else {
                        freya_diag_add(
                            loader->arena, loader->diags,
                            span,
                            FREYA_DIAG_MODULE_DUPLICATE,
                            "%s '%s' is defined in both '%s' and "
                            "'%s'; the files of one module merge "
                            "declarations, so a name is defined "
                            "once across its files",
                            tables[t].kind, name,
                            origin == NULL ? other_path : origin,
                            other_path);
                    }
                    loader->diags->current_file = NULL;
                    loader->failed = 1;
                }
            }
        }
    }
}

/* Merges one parsed file into the module program being
   built. builtin_offset drops the parser's synthetic
   builtin declarations from every file after the first:
   the first file already carries one copy, and a second
   would read as a duplicate definition of Pair, Maybe,
   and the builtin traits. Impls have no name and merge. */
static void merge_program(Loader *loader, FreyaProgram *into,
                          const FreyaProgram *from) {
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
        {offsetof(FreyaProgram, implement_blocks), -1},
        {offsetof(FreyaProgram, traits),
         (long)offsetof(FreyaTraitDecl, is_builtin)},
        {offsetof(FreyaProgram, aliases), -1},
        {offsetof(FreyaProgram, constants), -1},
        {offsetof(FreyaProgram, annotation_decls), -1},
    };
    size_t t;
    for (t = 0; t < sizeof TABLES / sizeof TABLES[0]; t++) {
        merge_vec_at(loader,
                     (FreyaVec *)((char *)into +
                                  TABLES[t].vec_offset),
                     (const FreyaVec *)((const char *)from +
                                        TABLES[t].vec_offset),
                     TABLES[t].builtin_offset);
    }
}

/* Marks every function a module defines (free functions, implement
   methods, trait default methods) as standard library code, so
   the checker lets it call the hidden std.* primitives. */
static void stamp_stdlib_functions(FreyaProgram *program) {
    size_t i;
    size_t j;
    for (i = 0; i < program->functions.count; i++) {
        ((FreyaFunction *)freya_vec_get(&program->functions, i))
            ->in_stdlib_module = 1;
    }
    for (i = 0; i < program->implement_blocks.count; i++) {
        FreyaImplementDecl *implement =
            (FreyaImplementDecl *)freya_vec_get(&program->implement_blocks, i);
        for (j = 0; j < implement->methods.count; j++) {
            ((FreyaFunction *)freya_vec_get(&implement->methods, j))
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
    for (i = 0; i < program->structs.count; i++) {
        ((FreyaStructDecl *)freya_vec_get(&program->structs, i))
            ->in_stdlib_module = 1;
    }
}

static int module_has_path(const Module *module,
                           const char *path) {
    size_t i;
    if (strcmp(module->path, path) == 0 ||
        (module->companion_path != NULL &&
         strcmp(module->companion_path, path) == 0)) {
        return 1;
    }
    for (i = 0; i < module->extra_paths.count; i++) {
        const char *extra =
            *(const char *const *)freya_vec_get(
                &module->extra_paths, i);
        if (strcmp(extra, path) == 0) {
            return 1;
        }
    }
    return 0;
}

/* Lexes and parses one module file into the load arena,
   through the module cache when the load carries one and
   the file is not the entry file: a hit copies the pristine
   cached parse, a miss parses fresh and stores a copy when
   the parse produced no diagnostics. Either way the program
   the caller stamps, merges, and rewrites is the load's
   own. Returns the content hash of the exact bytes read. */
static uint64_t parse_module_file(Loader *loader,
                                  const char *path,
                                  const char *source,
                                  size_t length, int cacheable,
                                  FreyaProgram *program_out) {
    uint64_t hash =
        freya_loader_content_hash(source, length);
    /* The retained entry parse: the syntax snapshot of this
       exact text already lexed and parsed the entry file,
       so the checked load copies that tree instead of
       running the front end over the entry a second time.
       The byte comparison is the stale guard -- a parse
       retained from a previous version never matches the
       edited source, and the entry parses fresh. Only the
       entry file itself reuses; sibling files of a
       multi-file entry module load as they always have. */
    if (loader->entry_parse != NULL &&
        loader->entry_parse->program != NULL &&
        loader->entry_path != NULL &&
        strcmp(path, loader->entry_path) == 0 &&
        loader->entry_parse->length == length &&
        memcmp(loader->entry_parse->source, source, length) ==
            0) {
        *program_out = freya_loader_copy_program(
            loader->arena, loader->entry_parse->program);
        freya_module_cache_note_entry_reuse(loader->cache);
        return hash;
    }
    FreyaLexResult lexed;
    FreyaParseResult parsed;
    size_t diags_before;
    if (cacheable && loader->cache != NULL &&
        freya_module_cache_lookup(loader->cache, loader->arena,
                                  path, source, length, hash,
                                  program_out)) {
        return hash;
    }
    diags_before = loader->diags->items.count +
                   loader->diags->suppressed_errors +
                   loader->diags->suppressed_warnings;
    loader->diags->current_file = path;
    lexed = freya_lex(loader->arena, source, length,
                      loader->diags);
    parsed = freya_parse(loader->arena, &lexed, loader->diags);
    loader->diags->current_file = NULL;
    if (cacheable && loader->cache != NULL &&
        loader->diags->items.count +
                loader->diags->suppressed_errors +
                loader->diags->suppressed_warnings ==
            diags_before) {
        freya_module_cache_store(loader->cache, path, source,
                                 length, hash,
                                 &parsed.program);
    }
    *program_out = parsed.program;
    return hash;
}

static void record_module_file(Loader *loader, size_t index,
                               const char *path, uint64_t hash) {
    Module *module =
        (Module *)freya_vec_get(&loader->modules, index);
    FreyaLoadedFile file;
    memset(&file, 0, sizeof file);
    file.path = path;
    file.content_hash = hash;
    FREYA_VEC_PUSH(loader->arena, &module->files,
                   FreyaLoadedFile, file);
}

/* Parses one further file of a module and merges it into
   the accumulated program. Returns 0 when the file cannot
   be read. */
static int merge_module_file(Loader *loader, size_t index,
                             FreyaProgram *into,
                             const char *path, int is_companion,
                             FreyaSpan import_span,
                             const char *importer_path,
                             const char *package_root) {
    size_t length = 0;
    char *source;
    int is_entry_source =
        loader->entry_source != NULL &&
        loader->entry_path != NULL &&
        strcmp(path, loader->entry_path) == 0;
    if (is_entry_source) {
        length = loader->entry_source_length;
        source = (char *)malloc(length + 1);
        if (source != NULL) {
            memcpy(source, loader->entry_source, length);
            source[length] = '\0';
        }
    } else {
        source = freya_loader_read_source(loader, path, &length);
    }
    FreyaProgram parsed_program;
    uint64_t hash;
    if (source == NULL) {
        loader->diags->current_file = importer_path;
        freya_diag_add(loader->arena, loader->diags, import_span,
                       FREYA_DIAG_MODULE_NOT_FOUND,
                       "cannot read imported module '%s'", path);
        loader->diags->current_file = NULL;
        loader->failed = 1;
        return 0;
    }
    hash = parse_module_file(loader, path, source, length,
                             !is_entry_source,
                             &parsed_program);
    free(source);
    record_module_file(loader, index, path, hash);
    stamp_program_files(&parsed_program, path, package_root);
    check_merge_duplicates(loader, into, &parsed_program, path,
                           is_companion);
    merge_program(loader, into, &parsed_program);
    return 1;
}


/* The pending use binding parsed beside one FROM ... IMPORT
   item, matched by the written parent, item, bound name,
   span, and defining file. The loader activates it when the
   item names a declaration and clears it when the item
   binds a whole module, so exactly one binding survives. */
static FreyaUse *find_pending_use(FreyaProgram *program,
                                  const FreyaImport *import) {
    size_t i;
    for (i = 0; i < program->uses.count; i++) {
        FreyaUse *use =
            (FreyaUse *)freya_vec_get(&program->uses, i);
        if (use->is_pending && use->from_path != NULL &&
            strcmp(use->from_path, import->from_path) == 0 &&
            strcmp(use->name, import->item_name) == 0 &&
            strcmp(use->as_name, import->alias) == 0 &&
            use->span.offset == import->span.offset &&
            ((use->file == NULL && import->file == NULL) ||
             (use->file != NULL && import->file != NULL &&
              strcmp(use->file, import->file) == 0))) {
            return use;
        }
    }
    return NULL;
}

static void clear_pending_use(FreyaProgram *program,
                              const FreyaImport *import) {
    FreyaUse *use = find_pending_use(program, import);
    if (use != NULL) {
        use->name = NULL;
        use->as_name = NULL;
        use->is_pending = 0;
    }
}

static const char *join_import_path(Loader *loader,
                                    const char *parent,
                                    const char *item) {
    const char *joined = freya_loader_arena_join(
        loader, parent, strlen(parent), '\0', "::", 2);
    return freya_loader_arena_join(loader, joined,
                                   strlen(joined), '\0', item,
                                   strlen(item));
}

static const char *synthetic_alias(Loader *loader,
                                   const char *parent) {
    const char *joined = freya_loader_arena_join(
        loader, "$uses", 5, '\0', "::", 2);
    return freya_loader_arena_join(loader, joined,
                                   strlen(joined), '\0', parent,
                                   strlen(parent));
}

/* Resolves one FROM ... IMPORT item to the module it loads
   and the alias that module is reached through: the bound
   name for a whole module, the synthetic alias behind a
   declaration binding. Returns 1 and fills target_out and
   resolved_alias_out, or 0 with a diagnostic recorded. */
static int resolve_import_item(Loader *loader, size_t index,
                               FreyaProgram *program,
                               const char *importer_file,
                               FreyaImport *import,
                               size_t *target_out,
                               const char **resolved_alias_out) {
    const char *parent = import->from_path;
    const char *item = import->item_name;
    FreyaImport probe;
    size_t target = 0;
    if (strcmp(parent, "std") == 0) {
        /* std is a crate of modules, not a module: an item
           named from it is a whole std module or nothing. */
        import->path = join_import_path(loader, parent, item);
        clear_pending_use(program, import);
        if (import->is_pub != 0) {
            loader->diags->current_file = importer_file;
            freya_diag_add(
                loader->arena, loader->diags, import->span,
                FREYA_DIAG_MODULE_INVALID_IMPORT,
                "module '%s' cannot be re-exported; a module "
                "binding is local, so re-export its "
                "declarations one by one",
                import->path);
            loader->diags->current_file = NULL;
            loader->failed = 1;
        }
        if (!freya_loader_load_crate_import(loader, importer_file,
                                            import, &target)) {
            return 0;
        }
        *target_out = target;
        *resolved_alias_out = import->alias;
        return 1;
    }
    /* Load the parent module first: the item is a declaration
       of it or a submodule under it. A crate root naming
       itself binds whole. */
    probe = *import;
    probe.path = parent;
    probe.span = import->parent_span;
    probe.alias = synthetic_alias(loader, parent);
    if (!freya_loader_load_crate_import(loader, importer_file,
                                        &probe, &target)) {
        clear_pending_use(program, import);
        import->is_synthetic = 1;
        import->alias = probe.alias;
        return 0;
    }
    {
        const Module *importer =
            (const Module *)freya_vec_get(&loader->modules, index);
        const Module *parent_module =
            (const Module *)freya_vec_get(&loader->modules, target);
        ResolvedDecl decl = freya_loader_resolve_decl(
            loader, importer, parent_module, item, 1, 0);
        int submodule =
            freya_loader_submodule_declared(loader, parent, item);
        int crate_root = strstr(parent, "::") == NULL &&
                         strcmp(parent, item) == 0;
        /* A submodule (or the crate root naming itself) wins
           over a declaration of the same name in the parent:
           the declaration stays reachable through the whole
           parent module, while the reverse would leave the
           submodule with no whole-module binding at all. */
        if (submodule || crate_root) {
            import->path =
                crate_root ? parent
                           : join_import_path(loader, parent, item);
            clear_pending_use(program, import);
            if (import->is_pub != 0) {
                loader->diags->current_file = importer_file;
                freya_diag_add(
                    loader->arena, loader->diags, import->span,
                    FREYA_DIAG_MODULE_INVALID_IMPORT,
                    "module '%s' cannot be re-exported; a "
                    "module binding is local, so re-export "
                    "its declarations one by one",
                    import->path);
                loader->diags->current_file = NULL;
                loader->failed = 1;
            }
            if (!crate_root &&
                !freya_loader_load_crate_import(
                    loader, importer_file, import, &target)) {
                return 0;
            }
            *target_out = target;
            *resolved_alias_out = import->alias;
            return 1;
        }
        if (decl.kind != DECL_NONE) {
            FreyaUse *use = find_pending_use(program, import);
            if (use != NULL) {
                use->is_pending = 0;
            }
            import->path = parent;
            import->is_synthetic = 1;
            import->alias = probe.alias;
            *target_out = target;
            *resolved_alias_out = probe.alias;
            return 1;
        }
        loader->diags->current_file = importer_file;
        freya_diag_add_ex(
            loader->arena, loader->diags, import->span,
            FREYA_DIAG_MODULE_NO_EXPORT,
            "no such declaration or module",
            "check the spelling against the module's public "
            "declarations and the declared module tree",
            "module '%s' has no declaration '%s' and no "
            "submodule '%s'",
            parent, item, join_import_path(loader, parent, item));
        loader->diags->current_file = NULL;
        loader->failed = 1;
        clear_pending_use(program, import);
        import->is_synthetic = 1;
        import->alias = probe.alias;
        *target_out = target;
        *resolved_alias_out = probe.alias;
        return 1;
    }
}

int freya_loader_load_module_files(
    Loader *loader, const char *const *paths, size_t path_count,
    const char *const *companions, size_t companion_count,
    const char *qualifier_hint, FreyaSpan import_span,
    const char *importer_path, int is_stdlib,
    const char *package_root, size_t *index_out) {
    size_t i;
    size_t index;
    size_t length = 0;
    char *source;
    Module module;
    FreyaProgram parsed_program;
    const char *path = paths[0];

    for (i = 0; i < loader->modules.count; i++) {
        Module *existing = (Module *)freya_vec_get(&loader->modules, i);
        size_t f;
        int same = 0;
        for (f = 0; f < path_count && !same; f++) {
            same = module_has_path(existing, paths[f]);
        }
        for (f = 0; f < companion_count && !same; f++) {
            same = module_has_path(existing, companions[f]);
        }
        if (!same) {
            continue;
        }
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

    if (importer_path == NULL && loader->entry_source != NULL &&
        (loader->entry_path == NULL ||
         strcmp(path, loader->entry_path) == 0)) {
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
    module.companion_path =
        companion_count > 0 ? companions[0] : NULL;
    freya_vec_init(&module.extra_paths, sizeof(const char *));
    for (i = 1; i < path_count; i++) {
        FREYA_VEC_PUSH(loader->arena, &module.extra_paths,
                       const char *, paths[i]);
    }
    for (i = 1; i < companion_count; i++) {
        FREYA_VEC_PUSH(loader->arena, &module.extra_paths,
                       const char *, companions[i]);
    }
    module.qualifier =
        qualifier_hint == NULL ? "" : freya_loader_unique_qualifier(loader, qualifier_hint);
    module.visiting = 1;
    module.is_stdlib = is_stdlib;
    module.package_root = package_root;
    module.index_arena = loader->arena;
    freya_vec_init(&module.files, sizeof(FreyaLoadedFile));
    freya_vec_init(&module.resolved, sizeof(ResolvedImport));
    FREYA_VEC_PUSH(loader->arena, &loader->modules, Module, module);
    index = loader->modules.count - 1;
    FREYA_VEC_PUSH(loader->arena, &loader->stack, size_t, index);

    {
        /* The entry module's first file is the file being
           edited; every imported file may serve from and
           store into the module cache. */
        uint64_t hash = parse_module_file(
            loader, path, source, length, importer_path != NULL,
            &parsed_program);
        free(source);
        record_module_file(loader, index, path, hash);
    }
    stamp_program_files(&parsed_program, path, package_root);

    /* The other files of the module, then every typed
       companion, merge into the first file's program.
       Private declarations are module-private across all
       of them because there is one module program. */
    for (i = 1; i < path_count; i++) {
        merge_module_file(loader, index, &parsed_program,
                          paths[i], 0,
                          import_span, importer_path,
                          package_root);
    }
    for (i = 0; i < companion_count; i++) {
        merge_module_file(loader, index, &parsed_program,
                          companions[i],
                          1, import_span, importer_path,
                          package_root);
    }
    if (is_stdlib) {
        stamp_stdlib_functions(&parsed_program);
    }
    ((Module *)freya_vec_get(&loader->modules, index))->program =
        parsed_program;
    if (freya_diag_has_errors(loader->diags)) {
        loader->failed = 1;
    }

    /* Resolve imports depth-first. The module vector may grow, so
       always refetch by index. Every FROM ... IMPORT item names
       a declaration or a submodule of a crate-qualified parent
       in the declared tree (or the builtin std crate); there is
       no relative or directory resolution. The same item
       written in two files of one module binds once; a bound
       name written twice in one file, or naming two different
       things, is judged by the binding validation after every
       module loads. */
    for (i = 0; i < parsed_program.imports.count; i++) {
        FreyaImport *import =
            (FreyaImport *)freya_vec_get(&parsed_program.imports, i);
        size_t target = 0;
        size_t j;
        int duplicate = 0;
        const char *resolved_alias = NULL;
        ResolvedImport resolved;
        if (import->path[0] == '\0' || import->item_name == NULL) {
            /* Malformed declaration: the parser already recorded
               the diagnostic; resolving it would only cascade. */
            continue;
        }
        for (j = 0; j < i; j++) {
            const FreyaImport *other = (const FreyaImport *)
                freya_vec_get(&parsed_program.imports, j);
            if (other->item_name != NULL &&
                strcmp(other->from_path, import->from_path) == 0 &&
                strcmp(other->item_name, import->item_name) == 0 &&
                other->is_pub == import->is_pub &&
                other->file != NULL && import->file != NULL &&
                strcmp(other->file, import->file) != 0) {
                /* The same item in another file of this module:
                   one binding for the module, under whichever
                   name the first file bound it. A different
                   bound name for the same item is a second
                   binding, judged with the rest. */
                const char *bound = other->is_synthetic
                                        ? NULL
                                        : other->alias;
                FreyaUse *other_use = NULL;
                size_t k;
                for (k = 0; k < parsed_program.uses.count; k++) {
                    const FreyaUse *use = (const FreyaUse *)
                        freya_vec_get(&parsed_program.uses, k);
                    if (!use->is_pending && use->as_name != NULL &&
                        use->from_path != NULL &&
                        strcmp(use->from_path,
                               import->from_path) == 0 &&
                        strcmp(use->name, import->item_name) == 0 &&
                        use->is_pub == import->is_pub &&
                        use->file != NULL &&
                        strcmp(use->file, other->file) == 0) {
                        other_use = (FreyaUse *)use;
                        bound = use->as_name;
                        break;
                    }
                }
                (void)other_use;
                if (bound != NULL &&
                    strcmp(bound, import->alias) == 0) {
                    duplicate = 1;
                }
            }
        }
        if (duplicate) {
            clear_pending_use(&parsed_program, import);
            import->is_synthetic = 1;
            continue;
        }
        if (loader->policy != NULL &&
            loader->policy->allowed_std_module != NULL &&
            !(importer_path == NULL &&
              (strcmp(import->from_path,
                      loader->policy->allowed_std_module) == 0 ||
               (strcmp(import->from_path, "std") == 0 &&
                strcmp(join_import_path(loader, import->from_path,
                                        import->item_name),
                       loader->policy->allowed_std_module) ==
                    0)))) {
            /* Sandboxed analysis: the entry module may import
               the one allowed std module and nothing else, and
               that module imports nothing. The denial happens
               before resolution, so the denied file is never
               read. */
            loader->diags->current_file = path;
            freya_diag_add(
                loader->arena, loader->diags, import->span,
                    FREYA_DIAG_BUILD_SANDBOX,
                "import '%s' is not allowed in a %s file: analysis may import only '%s'; file, environment, process, and network access are not available while the declaration is analyzed",
                strcmp(import->from_path, "std") == 0
                    ? join_import_path(loader, import->from_path,
                                       import->item_name)
                    : import->from_path,
                loader->policy->file_kind == NULL
                    ? "build"
                    : loader->policy->file_kind,
                loader->policy->allowed_std_module);
            loader->diags->current_file = NULL;
            loader->failed = 1;
            clear_pending_use(&parsed_program, import);
            import->is_synthetic = 1;
            continue;
        }
        if (!resolve_import_item(loader, index, &parsed_program,
                                 path, import, &target,
                                 &resolved_alias)) {
            continue;
        }
        resolved.alias = resolved_alias;
        resolved.target = target;
        FREYA_VEC_PUSH(
            loader->arena,
            &((Module *)freya_vec_get(&loader->modules, index))
                 ->resolved,
            ResolvedImport, resolved);
    }

    loader->stack.count--;
    ((Module *)freya_vec_get(&loader->modules, index))->visiting = 0;
    *index_out = index;
    return 1;
}

int freya_loader_load_module(Loader *loader, const char *path,
                       const char *companion_path,
                       const char *qualifier_hint, FreyaSpan import_span,
                       const char *importer_path, int is_stdlib,
                       const char *package_root,
                       size_t *index_out) {
    const char *paths[1] = {path};
    const char *companions[1] = {companion_path};
    return freya_loader_load_module_files(
        loader, paths, 1, companions,
        companion_path == NULL ? 0 : 1, qualifier_hint,
        import_span, importer_path, is_stdlib, package_root,
        index_out);
}
