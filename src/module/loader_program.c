#include "module/loader_internal.h"

/* Whole-program validation, macro expansion, rewriting,
   and the final merge into one program. */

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
        const Module *target = freya_loader_find_import_in(loader, module, alias);
        if (target == NULL) {
            freya_loader_diag(loader, module->path, span,
                            FREYA_DIAG_MODULE_NOT_FOUND,
                        "macro invocation refers to unknown module alias");
            return NULL;
        }
        resolved = freya_loader_resolve_decl(loader, module, target, name, 1, 0);
        if (resolved.kind != DECL_MACRO || !resolved.is_pub) {
            freya_loader_diag_module_member(
                loader, module->path, span, alias, "macro", name,
                resolved.kind == DECL_MACRO);
            return NULL;
        }
    } else {
        resolved = freya_loader_resolve_decl(loader, module, module, name, 0, 0);
        if (resolved.kind != DECL_MACRO) {
            freya_loader_diag(loader, module->path, span,
                FREYA_DIAG_MODULE_NOT_FOUND,
                        "unknown macro");
            return NULL;
        }
    }
    return freya_loader_qualified_name(loader, resolved.module, resolved.name);
}

/* Closure fingerprint of one module: its own files and
   stamps plus, recursively, every module it imports. A
   body in the module resolves only against that closure,
   so equal fingerprints mean the checked-body record in
   the module cache still describes this load. */
static uint64_t closure_mix(uint64_t hash, const void *data,
                            size_t length) {
    const unsigned char *bytes =
        (const unsigned char *)data;
    size_t i;
    for (i = 0; i < length; i++) {
        hash ^= bytes[i];
        hash *= 1099511628211ull;
    }
    hash ^= 0xffu;
    hash *= 1099511628211ull;
    return hash;
}

static uint64_t closure_mix_text(uint64_t hash,
                                 const char *text) {
    return closure_mix(hash, text == NULL ? "" : text,
                       text == NULL ? 0 : strlen(text));
}

static uint64_t module_closure(Loader *loader, size_t index,
                               uint64_t *memo, int *state) {
    const Module *module;
    uint64_t hash = 1469598103934665603ull;
    size_t i;
    if (state[index] == 2) {
        return memo[index];
    }
    if (state[index] == 1) {
        /* An import cycle fails the load; the fingerprint
           of a failed load is never used. */
        return 0x9e3779b97f4a7c15ull;
    }
    state[index] = 1;
    module = (const Module *)freya_vec_get(&loader->modules,
                                           index);
    hash = closure_mix_text(hash, module->qualifier);
    hash = closure_mix_text(hash, module->package_root);
    hash = closure_mix(hash, &module->is_stdlib,
                       sizeof module->is_stdlib);
    for (i = 0; i < module->files.count; i++) {
        const FreyaLoadedFile *file =
            (const FreyaLoadedFile *)freya_vec_get(
                &module->files, i);
        hash = closure_mix_text(hash, file->path);
        hash = closure_mix(hash, &file->content_hash,
                           sizeof file->content_hash);
    }
    for (i = 0; i < module->resolved.count; i++) {
        const ResolvedImport *import =
            (const ResolvedImport *)freya_vec_get(
                &module->resolved, i);
        uint64_t target = module_closure(loader, import->target,
                                         memo, state);
        hash = closure_mix_text(hash, import->alias);
        hash = closure_mix(hash, &target, sizeof target);
        module = (const Module *)freya_vec_get(
            &loader->modules, index);
    }
    state[index] = 2;
    memo[index] = hash;
    return hash;
}

static void fill_load_info(Loader *loader) {
    uint64_t *memo;
    int *state;
    size_t i;
    size_t j;
    if (loader->info_out == NULL) {
        return;
    }
    freya_vec_init(&loader->info_out->files,
                   sizeof(FreyaLoadedFile));
    memo = (uint64_t *)freya_arena_alloc(
        loader->arena,
        (loader->modules.count + 1) * sizeof *memo);
    state = (int *)freya_arena_alloc(
        loader->arena,
        (loader->modules.count + 1) * sizeof *state);
    for (i = 0; i < loader->modules.count; i++) {
        const Module *module =
            (const Module *)freya_vec_get(&loader->modules, i);
        uint64_t closure =
            module_closure(loader, i, memo, state);
        for (j = 0; j < module->files.count; j++) {
            FreyaLoadedFile file =
                *(const FreyaLoadedFile *)freya_vec_get(
                    &module->files, j);
            file.closure_hash = closure;
            file.in_entry_module = i == 0;
            FREYA_VEC_PUSH(loader->arena,
                           &loader->info_out->files,
                           FreyaLoadedFile, file);
        }
    }
}

static int load_program_common(FreyaArena *arena,
                               const char *entry_path,
                               const char *entry_source,
                               size_t entry_source_length,
                               const FreyaLoadPolicy *policy,
                               const FreyaSourceOverlay *overlay,
                               FreyaModuleCache *cache,
                               FreyaProgram *program_out,
                               FreyaDiagList *diags,
                               FreyaLoadInfo *info_out) {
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
    loader.overlay = overlay;
    loader.cache = cache;
    loader.info_out = info_out;
    loader.project_dir = NULL;
    loader.lock_malformed = 0;
    freya_vec_init(&loader.modules, sizeof(Module));
    freya_vec_init(&loader.stack, sizeof(size_t));
    freya_vec_init(&loader.graphs, sizeof(CrateGraph *));
    freya_vec_init(&loader.lock_entries, sizeof(LockEntry));
    freya_vec_init(&loader.dep_dirs, sizeof(const char *));
    freya_vec_init(&loader.dep_decls, sizeof(DepDecl));
    freya_loader_init_packages(
        &loader,
        freya_loader_normalize_path(&loader, entry_path));
    freya_vec_init(&program_out->imports, sizeof(FreyaImport));
    freya_vec_init(&program_out->uses, sizeof(FreyaUse));
    freya_vec_init(&program_out->functions, sizeof(FreyaFunction));
    freya_vec_init(&program_out->structs, sizeof(FreyaStructDecl));
    freya_vec_init(&program_out->enums, sizeof(FreyaEnumDecl));
    freya_vec_init(&program_out->implement_blocks, sizeof(FreyaImplementDecl));
    freya_vec_init(&program_out->traits, sizeof(FreyaTraitDecl));
    freya_vec_init(&program_out->aliases, sizeof(FreyaAliasDecl));
    freya_vec_init(&program_out->constants, sizeof(FreyaConstantDecl));
    freya_vec_init(&program_out->macros, sizeof(FreyaMacroDecl));
    freya_vec_init(&program_out->item_macros, sizeof(FreyaItemMacro));
    freya_vec_init(&program_out->comptime_functions,
                   sizeof(FreyaComptimeDecl));
    freya_vec_init(&program_out->annotation_decls,
                   sizeof(FreyaAnnotationDecl));
    freya_vec_init(&program_out->module_bindings,
                   sizeof(FreyaModuleBinding));
    freya_vec_init(&program_out->docs, sizeof(FreyaDocComment));
    freya_comptime_register();

    loader.entry_path =
        freya_loader_normalize_path(&loader, entry_path);
    {
        const char **paths = NULL;
        const char **companions = NULL;
        size_t path_count = 0;
        size_t companion_count = 0;
        const char *qualifier = NULL;
        const char *entry_package =
            freya_loader_entry_package_root(&loader,
                                           loader.entry_path);
        if (freya_loader_entry_module_files(
                &loader, loader.entry_path, &paths, &path_count,
                &companions, &companion_count, &qualifier)) {
            loaded = freya_loader_load_module_files(
                &loader, paths, path_count, companions,
                companion_count, qualifier,
                freya_span_make(0, 0, 1, 1), NULL, 0,
                entry_package, &entry_index);
        } else {
            loaded = freya_loader_load_module(
                &loader, loader.entry_path, NULL, NULL,
                freya_span_make(0, 0, 1, 1), NULL, 0,
                entry_package, &entry_index);
        }
    }
    if (loaded < 0) {
        return 2;
    }
    if (!loaded || loader.failed ||
        freya_diag_has_errors(diags)) {
        return 1;
    }

    /* Spread imports expand to single-name bindings before
       any validation, so collisions and privacy are judged
       by the same rules as a written use. */
    freya_loader_expand_glob_uses(&loader);
    if (loader.failed) {
        return 1;
    }

    /* Declaration kinds a new binding name may not collide
       with. The import alias check covers fewer kinds than
       the use and macro name checks. */
    static const DeclKind ALIAS_COLLISIONS[] = {
        DECL_FUNCTION, DECL_STRUCT, DECL_ENUM, DECL_TRAIT,
    };
    static const DeclKind NAME_COLLISIONS[] = {
        DECL_FUNCTION, DECL_STRUCT, DECL_ENUM,
        DECL_TRAIT,    DECL_ALIAS,  DECL_CONST,
    };

    /* Alias collisions with own declarations would make qualified
       access ambiguous. */
    for (i = 0; i < loader.modules.count; i++) {
        Module *module = (Module *)freya_vec_get(&loader.modules, i);
        for (j = 0; j < module->program.imports.count; j++) {
            const FreyaImport *import = (const FreyaImport *)freya_vec_get(
                &module->program.imports, j);
            /* Only a written alias can collide with a
               declaration: a full-path binding and a synthetic
               uses import bind no short name. */
            if (!import->is_synthetic &&
                strstr(import->alias, "::") == NULL &&
                freya_loader_has_any_own_decl(
                    module, import->alias, ALIAS_COLLISIONS,
                    sizeof ALIAS_COLLISIONS /
                        sizeof ALIAS_COLLISIONS[0])) {
                diags->current_file = module->path;
                freya_diag_add(arena, diags, import->span,
                    FREYA_DIAG_MODULE_AMBIGUOUS,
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

    /* Validate use/public use bindings: the alias must be imported,
       the target must be a public declaration (possibly through a
       public use chain), and the bound name must not collide. */
    for (i = 0; i < loader.modules.count; i++) {
        Module *module = (Module *)freya_vec_get(&loader.modules, i);
        FreyaNameIndex use_seen;
        freya_name_index_init_arena(&use_seen,
                                    module->program.uses.count,
                                    arena);
        for (j = 0; j < module->program.uses.count; j++) {
            const FreyaUse *use = (const FreyaUse *)freya_vec_get(
                &module->program.uses, j);
            const Module *target =
                freya_loader_find_import_in(&loader, module, use->module_alias);
            diags->current_file = module->path;
            if (target == NULL) {
                freya_diag_add(arena, diags, use->span,
                    FREYA_DIAG_MODULE_NOT_FOUND,
                               "use refers to unknown module alias "
                               "'%s'",
                               use->module_alias);
                loader.failed = 1;
            } else {
                ResolvedDecl resolved =
                    freya_loader_resolve_decl(&loader, module, target, use->name, 1, 0);
                if (resolved.kind == DECL_NONE) {
                    freya_diag_add_ex(
                        arena, diags, use->span,
                        FREYA_DIAG_MODULE_NO_EXPORT,
                        "no such declaration in this module",
                        "check the spelling against the "
                        "module's public declarations",
                        "module '%s' has no declaration '%s'",
                        use->from_path != NULL ? use->from_path
                                               : use->module_alias,
                        use->name);
                    loader.failed = 1;
                } else if (use->is_pub == 2 &&
                           resolved.is_pub < 2) {
                    /* EXPORT USE re-exports only EXPORT
                       declarations; a PUBLIC declaration
                       cannot be promoted across the package
                       boundary. */
                    freya_diag_add(
                        arena, diags, use->span,
                        FREYA_DIAG_PRIVACY_PRIVATE,
                        "declaration '%s' is not exported from "
                        "module '%s'; EXPORT USE re-exports "
                        "only EXPORT declarations",
                        use->name, use->module_alias);
                    loader.failed = 1;
                } else if (!resolved.is_pub) {
                    if (use->from_path != NULL) {
                        freya_diag_add(
                            arena, diags, use->span,
                            FREYA_DIAG_PRIVACY_PRIVATE,
                            "declaration '%s' is private in "
                            "module '%s'",
                            use->name, use->from_path);
                    } else {
                        freya_diag_add(
                            arena, diags, use->span,
                            FREYA_DIAG_PRIVACY_PRIVATE,
                            "declaration '%s' is private in "
                            "module '%s'; %s cannot %s it",
                            use->name, use->module_alias,
                            use->is_pub == 2
                                ? "EXPORT USE"
                                : use->is_pub ? "PUBLIC USE"
                                              : "PRIVATE USE",
                            use->is_pub ? "re-export" : "import");
                    }
                    loader.failed = 1;
                }
            }
            if (freya_loader_has_any_own_decl(
                    module, use->as_name, NAME_COLLISIONS,
                    sizeof NAME_COLLISIONS /
                        sizeof NAME_COLLISIONS[0]) ||
                freya_loader_find_import_in(&loader, module,
                                            use->as_name) != NULL) {
                freya_diag_add(arena, diags, use->span,
                    FREYA_DIAG_MODULE_AMBIGUOUS,
                               "use name '%s' collides with a "
                               "declaration or module alias in this "
                               "module",
                               use->as_name);
                loader.failed = 1;
            }
            {
                size_t earlier_count = 0;
                (void)freya_name_index_get(&use_seen,
                                           use->as_name,
                                           &earlier_count);
                freya_name_index_put(&use_seen, use->as_name,
                                     earlier_count + 1, NULL,
                                     NULL);
                while (earlier_count > 0) {
                    earlier_count--;
                    freya_diag_add(arena, diags, use->span,
                        FREYA_DIAG_MODULE_AMBIGUOUS,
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
       and a public macro is invocable through an import alias or a
       use binding. */
    for (i = 0; i < loader.modules.count; i++) {
        Module *module = (Module *)freya_vec_get(&loader.modules, i);
        FreyaNameIndex macro_seen;
        freya_name_index_init_arena(&macro_seen,
                                    module->program.macros.count,
                                    arena);
        for (j = 0; j < module->program.macros.count; j++) {
            FreyaMacroDecl *decl = (FreyaMacroDecl *)freya_vec_get(
                &module->program.macros, j);
            if (freya_loader_has_any_own_decl(
                    module, decl->name, NAME_COLLISIONS,
                    sizeof NAME_COLLISIONS /
                        sizeof NAME_COLLISIONS[0])) {
                freya_loader_diag(&loader, module->path, decl->span,
                    FREYA_DIAG_MODULE_AMBIGUOUS,
                            "macro name collides with another declaration in this module");
            }
            {
                size_t earlier_count = 0;
                (void)freya_name_index_get(&macro_seen, decl->name,
                                           &earlier_count);
                freya_name_index_put(&macro_seen, decl->name,
                                     earlier_count + 1, NULL,
                                     NULL);
                while (earlier_count > 0) {
                    earlier_count--;
                    freya_loader_diag(&loader, module->path, decl->span,
                        FREYA_DIAG_MODULE_NOT_FOUND,
                                "macro is declared twice in this module");
                }
            }
            {
                /* The module copy keeps its written name for
                   resolution; the merged copy is qualified. */
                FreyaMacroDecl merged = *decl;
                merged.name =
                    freya_loader_qualified_name(&loader, module, decl->name);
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
        freya_loader_rewrite_program_annotations(&loader, module);
        rewrite.loader = &loader;
        rewrite.module = module;
        rewrite.type_params = NULL;
        rewrite.extra_type_params = NULL;
        rewrite.param_indexed = NULL;
        rewrite.param_indexed_count = 0;
        rewrite.extra_param_indexed = NULL;
        rewrite.extra_param_indexed_count = 0;
        freya_vec_init(&rewrite.locals, sizeof(const char *));
        freya_name_index_init_arena(&rewrite.local_counts, 64,
                                    arena);
        freya_name_index_init_arena(&rewrite.param_index, 16,
                                    arena);
        freya_name_index_init_arena(&rewrite.extra_param_index,
                                    16, arena);
        for (j = 0; j < module->program.aliases.count; j++) {
            FreyaAliasDecl *decl = (FreyaAliasDecl *)freya_vec_get(
                &module->program.aliases, j);
            rewrite.type_params = NULL;
            freya_loader_rewrite_type(&rewrite, decl->type);
        }
        for (j = 0; j < module->program.constants.count; j++) {
            FreyaConstantDecl *decl = (FreyaConstantDecl *)freya_vec_get(
                &module->program.constants, j);
            rewrite.type_params = NULL;
            freya_loader_rewrite_type(&rewrite, decl->type);
            freya_loader_rewrite_expr(&rewrite, decl->value);
        }
        for (j = 0; j < module->program.structs.count; j++) {
            FreyaStructDecl *decl = (FreyaStructDecl *)freya_vec_get(
                &module->program.structs, j);
            size_t k;
            if (decl->is_builtin) continue;
            rewrite.type_params = &decl->type_params;
            freya_loader_rewrite_bounds(&rewrite, &decl->type_params);
            for (k = 0; k < decl->fields.count; k++) {
                freya_loader_rewrite_type(&rewrite,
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
            freya_loader_rewrite_bounds(&rewrite, &decl->type_params);
            for (k = 0; k < decl->variants.count; k++) {
                freya_loader_rewrite_type(&rewrite,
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
            freya_loader_rewrite_bounds(&rewrite, &decl->type_params);
            for (k = 0; k < decl->supertraits.count; k++) {
                FreyaBound *bound = (FreyaBound *)freya_vec_get(
                    &decl->supertraits, k);
                size_t a;
                freya_loader_rewrite_trait_ref(&rewrite, &bound->trait_name,
                                  &bound->module_alias);
                for (a = 0; a < bound->type_args.count; a++) {
                    freya_loader_rewrite_type(&rewrite,
                                 *(FreyaType **)freya_vec_get(
                                     &bound->type_args, a));
                }
            }
            for (k = 0; k < decl->methods.count; k++) {
                FreyaFunction *method = (FreyaFunction *)freya_vec_get(
                    &decl->methods, k);
                rewrite.type_params = &decl->type_params;
                rewrite.extra_type_params = NULL;
                freya_loader_rewrite_bounds(&rewrite, &method->type_params);
                freya_loader_rewrite_function_body(&rewrite, method);
            }
        }
        for (j = 0; j < module->program.implement_blocks.count; j++) {
            FreyaImplementDecl *implement = (FreyaImplementDecl *)freya_vec_get(
                &module->program.implement_blocks, j);
            size_t k;
            rewrite.type_params = &implement->type_params;
            rewrite.extra_type_params = NULL;
            freya_loader_rewrite_bounds(&rewrite, &implement->type_params);
            freya_loader_rewrite_trait_ref(&rewrite, &implement->trait_name,
                              &implement->trait_module_alias);
            for (k = 0; k < implement->trait_args.count; k++) {
                freya_loader_rewrite_type(&rewrite,
                             *(FreyaType **)freya_vec_get(
                                 &implement->trait_args, k));
            }
            freya_loader_rewrite_type(&rewrite, implement->receiver);
            for (k = 0; k < implement->methods.count; k++) {
                FreyaFunction *method = (FreyaFunction *)freya_vec_get(
                    &implement->methods, k);
                rewrite.type_params = &method->type_params;
                rewrite.extra_type_params = &implement->type_params;
                freya_loader_rewrite_bounds(&rewrite, &method->type_params);
                freya_loader_rewrite_function_body(&rewrite, method);
            }
            rewrite.extra_type_params = NULL;
        }
        for (j = 0; j < module->program.functions.count; j++) {
            FreyaFunction *function = (FreyaFunction *)freya_vec_get(
                &module->program.functions, j);
            rewrite.type_params = &function->type_params;
            rewrite.extra_type_params = NULL;
            freya_loader_rewrite_bounds(&rewrite, &function->type_params);
            freya_loader_rewrite_function_body(&rewrite, function);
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
    /* Stamp the resolved USE and USES value bindings before
       the merge renames declarations: the bound name is
       visible bare in its module, so the checker's SHADOW
       rule needs it beside the module's own constants and
       functions. Resolution here sees written names, exactly
       as use validation did. */
    for (i = 0; i < loader.modules.count; i++) {
        Module *module = (Module *)freya_vec_get(&loader.modules, i);
        for (j = 0; j < module->program.uses.count; j++) {
            const FreyaUse *use = (const FreyaUse *)freya_vec_get(
                &module->program.uses, j);
            const Module *target = freya_loader_find_import_in(
                &loader, module, use->module_alias);
            ResolvedDecl resolved;
            FreyaModuleBinding binding;
            if (target == NULL) {
                continue;
            }
            resolved = freya_loader_resolve_decl(
                &loader, module, target, use->name, 1, 0);
            if (resolved.kind != DECL_FUNCTION &&
                resolved.kind != DECL_CONST) {
                continue;
            }
            memset(&binding, 0, sizeof binding);
            binding.name = use->as_name;
            binding.span = use->span;
            binding.module_name = module->qualifier;
            binding.file =
                use->file != NULL ? use->file : module->path;
            FREYA_VEC_PUSH(arena, &program_out->module_bindings,
                           FreyaModuleBinding, binding);
        }
    }
    for (i = 0; i < loader.modules.count; i++) {
        freya_loader_invalidate_decl_indexes(
            (Module *)freya_vec_get(&loader.modules, i));
    }
    for (i = 0; i < loader.modules.count; i++) {
        Module *module = (Module *)freya_vec_get(&loader.modules, i);
        for (j = 0; j < module->program.structs.count; j++) {
            FreyaStructDecl *decl = (FreyaStructDecl *)freya_vec_get(
                &module->program.structs, j);
            if (decl->is_builtin) continue;
            decl->name = freya_loader_qualified_name(&loader, module, decl->name);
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
            decl->name = freya_loader_qualified_name(&loader, module, decl->name);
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
            decl->name = freya_loader_qualified_name(&loader, module, decl->name);
            if (decl->file == NULL) decl->file = module->path;
            for (k = 0; k < decl->methods.count; k++) {
                FreyaFunction *method =
                    (FreyaFunction *)freya_vec_get(&decl->methods, k);
                if (method->file == NULL) {
                    method->file = module->path;
                }
                method->module_name = module->qualifier;
            }
            FREYA_VEC_PUSH(arena, &program_out->traits, FreyaTraitDecl,
                           *decl);
        }
        for (j = 0; j < module->program.implement_blocks.count; j++) {
            FreyaImplementDecl *implement = (FreyaImplementDecl *)freya_vec_get(
                &module->program.implement_blocks, j);
            size_t k;
            if (implement->file == NULL) implement->file = module->path;
            for (k = 0; k < implement->methods.count; k++) {
                FreyaFunction *method =
                    (FreyaFunction *)freya_vec_get(&implement->methods, k);
                if (method->file == NULL) {
                    method->file = module->path;
                }
                method->module_name = module->qualifier;
            }
            FREYA_VEC_PUSH(arena, &program_out->implement_blocks, FreyaImplementDecl,
                           *implement);
        }
        for (j = 0; j < module->program.functions.count; j++) {
            FreyaFunction *function = (FreyaFunction *)freya_vec_get(
                &module->program.functions, j);
            function->name =
                freya_loader_qualified_name(&loader, module, function->name);
            if (function->file == NULL) function->file = module->path;
            function->module_name = module->qualifier;
            function->in_entry_module = i == 0;
            FREYA_VEC_PUSH(arena, &program_out->functions, FreyaFunction,
                           *function);
        }
        for (j = 0; j < module->program.aliases.count; j++) {
            FreyaAliasDecl *decl = (FreyaAliasDecl *)freya_vec_get(
                &module->program.aliases, j);
            decl->name = freya_loader_qualified_name(&loader, module, decl->name);
            if (decl->file == NULL) decl->file = module->path;
            FREYA_VEC_PUSH(arena, &program_out->aliases, FreyaAliasDecl,
                           *decl);
        }
        for (j = 0; j < module->program.constants.count; j++) {
            FreyaConstantDecl *decl = (FreyaConstantDecl *)freya_vec_get(
                &module->program.constants, j);
            decl->name = freya_loader_qualified_name(&loader, module, decl->name);
            if (decl->file == NULL) decl->file = module->path;
            decl->module_name = module->qualifier;
            FREYA_VEC_PUSH(arena, &program_out->constants, FreyaConstantDecl,
                           *decl);
        }
        for (j = 0; j < module->program.annotation_decls.count; j++) {
            FreyaAnnotationDecl *decl =
                (FreyaAnnotationDecl *)freya_vec_get(
                    &module->program.annotation_decls, j);
            if (freya_loader_has_any_own_decl(
                    module, decl->name, NAME_COLLISIONS,
                    sizeof NAME_COLLISIONS /
                        sizeof NAME_COLLISIONS[0])) {
                freya_loader_diag(
                    &loader, module->path, decl->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                    "annotation name collides with another declaration in this module");
            }
            decl->name = freya_loader_qualified_name(&loader, module,
                                                     decl->name);
            if (decl->file == NULL) decl->file = module->path;
            FREYA_VEC_PUSH(arena, &program_out->annotation_decls,
                           FreyaAnnotationDecl, *decl);
        }
    }
    if (loader.failed || freya_diag_has_errors(diags)) {
        return 1;
    }
    fill_load_info(&loader);
    return 0;
}

int freya_load_program(FreyaArena *arena, const char *entry_path,
                       FreyaProgram *program_out, FreyaDiagList *diags) {
    return load_program_common(arena, entry_path, NULL, 0, NULL,
                               NULL, NULL, program_out, diags,
                               NULL);
}

int freya_load_program_source(FreyaArena *arena, const char *name,
                              const char *source, size_t length,
                              FreyaProgram *program_out,
                              FreyaDiagList *diags) {
    return load_program_common(arena, name, source, length, NULL,
                               NULL, NULL, program_out, diags,
                               NULL);
}

int freya_load_program_source_overlay(
    FreyaArena *arena, const char *name, const char *source,
    size_t length, const FreyaSourceOverlay *overlay,
    FreyaProgram *program_out, FreyaDiagList *diags) {
    return load_program_common(arena, name, source, length, NULL,
                               overlay, NULL, program_out, diags,
                               NULL);
}

int freya_load_program_source_overlay_cached(
    FreyaArena *arena, const char *name, const char *source,
    size_t length, const FreyaSourceOverlay *overlay,
    FreyaModuleCache *cache, FreyaProgram *program_out,
    FreyaDiagList *diags, FreyaLoadInfo *info_out) {
    return load_program_common(arena, name, source, length, NULL,
                               overlay, cache, program_out, diags,
                               info_out);
}

int freya_load_program_with_policy(FreyaArena *arena,
                                   const char *entry_path,
                                   const FreyaLoadPolicy *policy,
                                   FreyaProgram *program_out,
                                   FreyaDiagList *diags) {
    return load_program_common(arena, entry_path, NULL, 0, policy,
                               NULL, NULL, program_out, diags,
                               NULL);
}

int freya_load_program_source_with_policy(
    FreyaArena *arena, const char *name, const char *source,
    size_t length, const FreyaLoadPolicy *policy,
    FreyaProgram *program_out, FreyaDiagList *diags) {
    return load_program_common(arena, name, source, length,
                               policy, NULL, NULL, program_out,
                               diags, NULL);
}
