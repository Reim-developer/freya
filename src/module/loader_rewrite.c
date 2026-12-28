#include "module/loader_internal.h"

#include "core/util.h"

/* Declaration resolution through use chains and rewriting
   references to internal qualified names. */

const char *freya_loader_qualified_name(Loader *loader, const Module *module,
                                  const char *name) {
    if (module->qualifier[0] == '\0') {
        return name;
    }
    return freya_loader_arena_join(loader, module->qualifier,
                      strlen(module->qualifier), '.', name,
                      strlen(name));
}

static int rewrite_is_local(Rewrite *rewrite, const char *name) {
    size_t count = 0;
    return name != NULL &&
           freya_name_index_get(&rewrite->local_counts, name,
                                &count) &&
           count > 0;
}

static void rewrite_push_local(Rewrite *rewrite, const char *name) {
    if (name != NULL) {
        size_t count = 0;
        FREYA_VEC_PUSH(rewrite->loader->arena, &rewrite->locals,
                       const char *, name);
        (void)freya_name_index_get(&rewrite->local_counts, name,
                                   &count);
        freya_name_index_put(&rewrite->local_counts, name,
                             count + 1, NULL, NULL);
    }
}

/* Scope exit for the locals stack: pop back to mark,
   decrementing each popped name's live count so a shadowed
   outer binding of the same name stays local. */
static void rewrite_locals_truncate(Rewrite *rewrite, size_t mark) {
    while (rewrite->locals.count > mark) {
        const char *name = *(const char **)freya_vec_get(
            &rewrite->locals, rewrite->locals.count - 1);
        size_t count = 0;
        rewrite->locals.count--;
        if (freya_name_index_get(&rewrite->local_counts, name,
                                 &count) &&
            count > 0) {
            freya_name_index_put(&rewrite->local_counts, name,
                                 count - 1, NULL, NULL);
        }
    }
}

static const Module *find_import(Rewrite *rewrite,
                                 const char *alias) {
    return freya_loader_find_import_in(rewrite->loader,
                                       rewrite->module, alias);
}

/* "left::right" in the arena: the import binding key a
   qualified chain prefixes. */
static const char *join_qualified(Rewrite *rewrite, const char *left,
                                  const char *right) {
    const char *tail = freya_loader_arena_join(
        rewrite->loader, "::", 2, '\0', right, strlen(right));
    return freya_loader_arena_join(rewrite->loader, left,
                                   strlen(left), '\0', tail,
                                   strlen(tail));
}

/* Own-declaration lookup by kind. Every declaration struct
   starts with its name; structs, enums, and traits also
   carry is_builtin, and synthetic builtins never resolve as
   module declarations. The table is indexed by DeclKind,
   whose order is also the resolution precedence. */
typedef struct {
    size_t vec_offset;
    long builtin_offset;
    size_t is_pub_offset;
} OwnDeclTable;

static const OwnDeclTable *own_decl_table(DeclKind kind) {
    static const OwnDeclTable TABLES[] = {
        {0, -1, 0}, /* DECL_NONE */
        {offsetof(FreyaProgram, functions), -1,
         offsetof(FreyaFunction, is_pub)},
        {offsetof(FreyaProgram, structs),
         (long)offsetof(FreyaStructDecl, is_builtin),
         offsetof(FreyaStructDecl, is_pub)},
        {offsetof(FreyaProgram, enums),
         (long)offsetof(FreyaEnumDecl, is_builtin),
         offsetof(FreyaEnumDecl, is_pub)},
        {offsetof(FreyaProgram, aliases), -1,
         offsetof(FreyaAliasDecl, is_pub)},
        {offsetof(FreyaProgram, constants), -1,
         offsetof(FreyaConstantDecl, is_pub)},
        {offsetof(FreyaProgram, traits),
         (long)offsetof(FreyaTraitDecl, is_builtin),
         offsetof(FreyaTraitDecl, is_pub)},
        {offsetof(FreyaProgram, macros), -1,
         offsetof(FreyaMacroDecl, is_pub)},
        {offsetof(FreyaProgram, annotation_decls), -1,
         offsetof(FreyaAnnotationDecl, is_pub)},
    };
    _Static_assert(offsetof(FreyaFunction, name) == 0, "name first");
    _Static_assert(offsetof(FreyaStructDecl, name) == 0,
                   "name first");
    _Static_assert(offsetof(FreyaEnumDecl, name) == 0, "name first");
    _Static_assert(offsetof(FreyaTraitDecl, name) == 0, "name first");
    _Static_assert(offsetof(FreyaAliasDecl, name) == 0, "name first");
    _Static_assert(offsetof(FreyaConstantDecl, name) == 0, "name first");
    _Static_assert(offsetof(FreyaMacroDecl, name) == 0, "name first");
    return &TABLES[kind];
}

/* Brings one declaration-kind index up to date with its
   list: extended over appended declarations, rebuilt when
   the list moved or shrank. Synthetic builtins never enter
   the index, matching the scan. */
static void decl_index_refresh(Module *module, DeclKind kind) {
    const OwnDeclTable *table = own_decl_table(kind);
    const FreyaVec *vec = (const FreyaVec *)(
        (const char *)&module->program + table->vec_offset);
    FreyaNameIndex *index = &module->decl_indexes[kind];
    size_t start;
    size_t i;
    if (index->capacity == 0 ||
        module->decl_indexed_items[kind] != vec->items ||
        vec->count < module->decl_indexed_counts[kind]) {
        freya_name_index_init_arena(index, vec->count,
                                    module->index_arena);
        start = 0;
    } else {
        start = module->decl_indexed_counts[kind];
    }
    for (i = start; i < vec->count; i++) {
        const void *decl = freya_vec_get(vec, i);
        const char *decl_name = *(const char *const *)decl;
        if (table->builtin_offset >= 0 &&
            *(const int *)((const char *)decl +
                           table->builtin_offset)) {
            continue;
        }
        if (decl_name != NULL) {
            freya_name_index_put_first(index, decl_name, i + 1,
                                       NULL);
        }
    }
    module->decl_indexed_counts[kind] = vec->count;
    module->decl_indexed_items[kind] = vec->items;
}

/* The final merge renames declarations to their qualified
   names in place; indexes keyed by the written names must
   not answer lookups after that. Dropping them makes the
   next lookup rebuild from the renamed lists, which is
   what a scan at that point would see. */
void freya_loader_invalidate_decl_indexes(Module *module) {
    DeclKind kind;
    for (kind = DECL_FUNCTION; kind < DECL_KIND_COUNT;
         kind = (DeclKind)(kind + 1)) {
        freya_name_index_free(&module->decl_indexes[kind]);
        module->decl_indexed_counts[kind] = 0;
        module->decl_indexed_items[kind] = NULL;
    }
}

static const void *find_own_decl(const Module *module, DeclKind kind,
                                 const char *name) {
    const OwnDeclTable *table = own_decl_table(kind);
    const FreyaVec *vec = (const FreyaVec *)(
        (const char *)&module->program + table->vec_offset);
    size_t at;
    if (name == NULL) {
        return NULL;
    }
    /* The cache is mutable state behind a const interface;
       modules live in the loader's arena and are never
       truly const. */
    decl_index_refresh((Module *)module, kind);
    if (!freya_name_index_get(&module->decl_indexes[kind], name,
                              &at)) {
        return NULL;
    }
    return freya_vec_get(vec, at - 1);
}

int freya_loader_has_any_own_decl(const Module *module,
                                  const char *name,
                                  const DeclKind *kinds,
                                  size_t count) {
    size_t i;
    for (i = 0; i < count; i++) {
        if (find_own_decl(module, kinds[i], name) != NULL) {
            return 1;
        }
    }
    return 0;
}

const Module *freya_loader_find_import_in(Loader *loader, const Module *module,
                                    const char *alias) {
    Module *mutable_module = (Module *)module;
    FreyaNameIndex *index = &mutable_module->import_index;
    size_t start;
    size_t i;
    size_t at;
    if (alias == NULL) {
        return NULL;
    }
    if (index->capacity == 0 ||
        mutable_module->import_indexed_items !=
            module->resolved.items ||
        module->resolved.count <
            mutable_module->import_indexed_count) {
        freya_name_index_init_arena(index, module->resolved.count,
                                    module->index_arena);
        start = 0;
    } else {
        start = mutable_module->import_indexed_count;
    }
    for (i = start; i < module->resolved.count; i++) {
        const ResolvedImport *resolved =
            (const ResolvedImport *)freya_vec_get(&module->resolved, i);
        if (resolved->alias != NULL) {
            freya_name_index_put_first(index, resolved->alias,
                                       resolved->target + 1, NULL);
        }
    }
    mutable_module->import_indexed_count = module->resolved.count;
    mutable_module->import_indexed_items = module->resolved.items;
    if (!freya_name_index_get(index, alias, &at)) {
        return NULL;
    }
    return (const Module *)freya_vec_get(&loader->modules, at - 1);
}

/* Declaration resolution through use/public use chains. Internal
   resolution (external = 0) sees the module's own declarations and
   every use binding. External resolution sees own public declarations
   and public use re-exports only. The result names the defining
   module and the declaration's name there; is_pub is 0 when the
   declaration exists but is not visible externally. Import cycles
   are rejected during loading, so chains terminate; the depth
   guard is defensive. */
/* Cross-package access needs the EXPORT tier; PUBLIC stays
   inside the defining package. A NULL package on either
   side is the entry project by construction. */
static int crosses_package(const Module *importer,
                           const Module *module) {
    if (importer == NULL || module == NULL ||
        importer->package_root == NULL ||
        module->package_root == NULL) {
        return importer != NULL && module != NULL &&
               ((importer->package_root == NULL) !=
                (module->package_root == NULL)) &&
               module->is_stdlib;
    }
    return !freya_path_equal(importer->package_root,
                             module->package_root);
}

ResolvedDecl freya_loader_resolve_decl(Loader *loader,
                                 const Module *importer,
                                 const Module *module,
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
        DeclKind kind;
        for (kind = DECL_FUNCTION; kind <= DECL_ANNOTATION;
             kind = (DeclKind)(kind + 1)) {
            const void *decl = find_own_decl(module, kind, name);
            if (decl != NULL) {
                result.kind = kind;
                result.is_pub = *(const int *)(
                    (const char *)decl +
                    own_decl_table(kind)->is_pub_offset);
                break;
            }
        }
        if (result.kind != DECL_NONE) {
            result.module = module;
            result.name = name;
            if (!external) {
                result.is_pub = 2;
            } else if (result.is_pub < 2 &&
                       crosses_package(importer, module)) {
                /* Exists, but PUBLIC does not cross the
                   package boundary. */
                result.is_pub = 0;
            }
            return result;
        }
    }
    /* Use bindings of this name, in declaration order: the
       index chains them newest-first through use_previous,
       so collect the chain and walk it oldest-first,
       applying the same filters the scan did. The chain
       length is the number of bindings of one name, which
       validation already limits in any program that gets
       past it; collecting into the arena keeps even a
       hostile duplicate count linear. */
    {
        Module *mutable_module = (Module *)module;
        const FreyaVec *uses = &module->program.uses;
        size_t at = 0;
        size_t chain_count = 0;
        size_t *chain;
        size_t c;
        if (mutable_module->use_index.capacity == 0 ||
            mutable_module->use_indexed_items != uses->items ||
            uses->count < mutable_module->use_indexed_count) {
            freya_name_index_init_arena(
                &mutable_module->use_index, uses->count,
                module->index_arena);
            mutable_module->use_previous =
                (size_t *)freya_arena_alloc(
                    module->index_arena,
                    sizeof(size_t) *
                        (uses->count == 0 ? 1 : uses->count));
            mutable_module->use_indexed_count = 0;
        }
        if (uses->count > mutable_module->use_indexed_count &&
            mutable_module->use_indexed_count > 0) {
            /* Appending past the chain array: rebuild whole,
               the array is sized to the list it indexes. */
            freya_name_index_init_arena(
                &mutable_module->use_index, uses->count,
                module->index_arena);
            mutable_module->use_previous =
                (size_t *)freya_arena_alloc(
                    module->index_arena,
                    sizeof(size_t) * uses->count);
            mutable_module->use_indexed_count = 0;
        }
        for (i = mutable_module->use_indexed_count;
             i < uses->count; i++) {
            const FreyaUse *use =
                (const FreyaUse *)freya_vec_get(uses, i);
            size_t head = 0;
            mutable_module->use_previous[i] = 0;
            if (use->as_name != NULL) {
                (void)freya_name_index_get(
                    &mutable_module->use_index, use->as_name,
                    &head);
                mutable_module->use_previous[i] = head;
                freya_name_index_put(&mutable_module->use_index,
                                     use->as_name, i + 1, NULL,
                                     NULL);
            }
        }
        mutable_module->use_indexed_count = uses->count;
        mutable_module->use_indexed_items = uses->items;
        (void)freya_name_index_get(&mutable_module->use_index,
                                   name, &at);
        while (at != 0) {
            chain_count++;
            at = mutable_module->use_previous[at - 1];
        }
        chain = (size_t *)freya_arena_alloc(
            module->index_arena,
            sizeof(size_t) * (chain_count == 0 ? 1 : chain_count));
        (void)freya_name_index_get(&mutable_module->use_index,
                                   name, &at);
        c = chain_count;
        while (at != 0) {
            chain[--c] = at - 1;
            at = mutable_module->use_previous[at - 1];
        }
        for (c = 0; c < chain_count; c++) {
            const FreyaUse *use =
                (const FreyaUse *)freya_vec_get(uses, chain[c]);
            const Module *target;
            if (external && !use->is_pub) {
                continue;
            }
            target = freya_loader_find_import_in(
                loader, module, use->module_alias);
            if (target == NULL) {
                continue;
            }
            {
                ResolvedDecl inner = freya_loader_resolve_decl(
                    loader, module, target, use->name, 1,
                    depth + 1);
                /* A re-export caps visibility at its own
                   tier: EXPORT USE of a PUBLIC declaration
                   stays PUBLIC, PUBLIC USE of an EXPORT
                   declaration is PUBLIC outside this module. */
                if (inner.is_pub > use->is_pub) {
                    inner.is_pub = use->is_pub;
                }
                if (inner.is_pub < 2 &&
                    crosses_package(importer, module)) {
                    inner.is_pub = 0;
                }
                return inner;
            }
        }
    }
    return result;
}

/* Spread import expansion: use alias::* (and public use
   alias::*) becomes one ordinary use binding per public
   declaration of the target module, including names the
   target re-exports with public use, so every later rule -
   collisions, privacy, re-export chains, rewriting - is
   the existing single-name machinery with no second
   resolution path. Private declarations are not bound.
   Expansion runs after every module is loaded and before
   use validation; a target's own spread imports expand
   first, so its re-exported names are already single
   bindings when they are enumerated here. Import cycles
   are rejected during loading, so the recursion
   terminates; the depth guard is defensive. */

/* Names one glob expansion has already bound. Dedup was a
   scan of the bindings pushed so far, quadratic in the
   target module's export count. */
typedef struct {
    FreyaNameIndex names;
} GlobPushed;

static int glob_name_pushed(GlobPushed *pushed, const char *name) {
    return freya_name_index_get(&pushed->names, name, NULL);
}

static void expand_module_glob_uses(Loader *loader, Module *module,
                                    int depth);

static void push_glob_binding(Loader *loader, FreyaVec *uses,
                              const FreyaUse *glob,
                              GlobPushed *pushed,
                              const char *name) {
    FreyaUse binding;
    if (name == NULL || name[0] == '\0' || name[0] == '$' ||
        glob_name_pushed(pushed, name)) {
        return;
    }
    freya_name_index_put_first(&pushed->names, name, 1, NULL);
    memset(&binding, 0, sizeof binding);
    binding.module_alias = glob->module_alias;
    binding.name = name;
    binding.as_name = name;
    binding.span = glob->span;
    binding.is_pub = glob->is_pub;
    binding.file = glob->file;
    FREYA_VEC_PUSH(loader->arena, uses, FreyaUse, binding);
}

static void expand_module_glob_uses(Loader *loader, Module *module,
                                    int depth) {
    FreyaVec expanded;
    size_t i;
    int has_glob = 0;
    for (i = 0; i < module->program.uses.count; i++) {
        const FreyaUse *use =
            (const FreyaUse *)freya_vec_get(&module->program.uses, i);
        if (use->is_glob) {
            has_glob = 1;
            break;
        }
    }
    if (!has_glob || depth > 64) {
        return;
    }
    freya_vec_init(&expanded, sizeof(FreyaUse));
    for (i = 0; i < module->program.uses.count; i++) {
        const FreyaUse *use =
            (const FreyaUse *)freya_vec_get(&module->program.uses, i);
        const Module *target;
        GlobPushed pushed;
        DeclKind kind;
        size_t j;
        if (!use->is_glob) {
            FREYA_VEC_PUSH(loader->arena, &expanded, FreyaUse, *use);
            continue;
        }
        target = freya_loader_find_import_in(loader, module,
                                             use->module_alias);
        if (target == NULL) {
            loader->diags->current_file = module->path;
            freya_diag_add(loader->arena, loader->diags, use->span,
                           FREYA_DIAG_MODULE_NOT_FOUND,
                           "use refers to unknown module alias '%s'",
                           use->module_alias);
            loader->diags->current_file = NULL;
            loader->failed = 1;
            continue;
        }
        expand_module_glob_uses(
            loader, (Module *)target, depth + 1);
        freya_name_index_init_arena(&pushed.names, 64,
                                    loader->arena);
        for (kind = DECL_FUNCTION; kind <= DECL_ANNOTATION;
             kind = (DeclKind)(kind + 1)) {
            const OwnDeclTable *table = own_decl_table(kind);
            const FreyaVec *vec = (const FreyaVec *)(
                (const char *)&target->program + table->vec_offset);
            for (j = 0; j < vec->count; j++) {
                const void *decl = freya_vec_get(vec, j);
                if (table->builtin_offset >= 0 &&
                    *(const int *)((const char *)decl +
                                   table->builtin_offset)) {
                    continue;
                }
                if (!*(const int *)((const char *)decl +
                                    table->is_pub_offset)) {
                    continue;
                }
                if (*(const int *)((const char *)decl +
                                   table->is_pub_offset) < 2 &&
                    crosses_package(module, target)) {
                    continue;
                }
                push_glob_binding(loader, &expanded, use, &pushed,
                                  *(const char *const *)decl);
            }
        }
        for (j = 0; j < target->program.uses.count; j++) {
            const FreyaUse *reexport = (const FreyaUse *)freya_vec_get(
                &target->program.uses, j);
            if (reexport->is_pub &&
                !(reexport->is_pub < 2 &&
                  crosses_package(module, target))) {
                push_glob_binding(loader, &expanded, use, &pushed,
                                  reexport->as_name);
            }
        }
    }
    module->program.uses = expanded;
}

void freya_loader_expand_glob_uses(Loader *loader) {
    size_t i;
    for (i = 0; i < loader->modules.count; i++) {
        expand_module_glob_uses(
            loader, (Module *)freya_vec_get(&loader->modules, i), 0);
    }
}

static int is_param_name_in(Rewrite *rewrite,
                            const FreyaVec *params,
                            FreyaNameIndex *index,
                            const FreyaVec **indexed,
                            size_t *indexed_count,
                            const char *name) {
    size_t i;
    if (params == NULL || name == NULL) {
        return 0;
    }
    if (params->count <= 32) {
        for (i = 0; i < params->count; i++) {
            const FreyaTypeParam *param =
                (const FreyaTypeParam *)freya_vec_get(params, i);
            if (strcmp(param->name, name) == 0) {
                return 1;
            }
        }
        return 0;
    }
    if (*indexed != params || *indexed_count != params->count) {
        freya_name_index_init_arena(index, params->count,
                                    rewrite->loader->arena);
        for (i = 0; i < params->count; i++) {
            const FreyaTypeParam *param =
                (const FreyaTypeParam *)freya_vec_get(params, i);
            if (param->name != NULL) {
                freya_name_index_put_first(index, param->name, 1,
                                           NULL);
            }
        }
        *indexed = params;
        *indexed_count = params->count;
    }
    return freya_name_index_get(index, name, NULL);
}

static int is_param_name(Rewrite *rewrite, const char *name) {
    return is_param_name_in(rewrite, rewrite->type_params,
                            &rewrite->param_index,
                            &rewrite->param_indexed,
                            &rewrite->param_indexed_count, name) ||
           is_param_name_in(rewrite, rewrite->extra_type_params,
                            &rewrite->extra_param_index,
                            &rewrite->extra_param_indexed,
                            &rewrite->extra_param_indexed_count,
                            name);
}

void freya_loader_rewrite_trait_ref(Rewrite *rewrite, const char **name,
                              const char **module_alias);

void freya_loader_rewrite_type(Rewrite *rewrite, FreyaType *type) {
    size_t i;
    if (type == NULL) {
        return;
    }
    if (type->elem != NULL) {
        freya_loader_rewrite_type(rewrite, type->elem);
    }
    for (i = 0; i < type->type_args.count; i++) {
        freya_loader_rewrite_type(rewrite,
                     *(FreyaType **)freya_vec_get(&type->type_args, i));
    }
    for (i = 0; i < type->params.count; i++) {
        freya_loader_rewrite_type(rewrite,
                     *(FreyaType **)freya_vec_get(&type->params, i));
    }
    freya_loader_rewrite_type(rewrite, type->return_type);
    if (type->kind == FREYA_TYPE_DYNAMIC) {
        /* The trait name qualifies like a bound trait reference. */
        freya_loader_rewrite_trait_ref(rewrite, &type->struct_name,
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
            freya_loader_diag(rewrite->loader, rewrite->module->path, type->span,
                FREYA_DIAG_MODULE_NOT_FOUND,
                        "unknown module");
            return;
        }
        resolved = freya_loader_resolve_decl(rewrite->loader, rewrite->module, target,
                                type->struct_name, 1, 0);
        if (resolved.kind != DECL_STRUCT &&
            resolved.kind != DECL_ENUM && resolved.kind != DECL_ALIAS) {
            freya_loader_diag_module_member(
                rewrite->loader, rewrite->module->path, type->span,
                type->module_alias, "type", type->struct_name, 0);
            return;
        }
        if (!resolved.is_pub) {
            freya_loader_diag_module_member(
                rewrite->loader, rewrite->module->path, type->span,
                type->module_alias, "type", type->struct_name, 1);
            return;
        }
        if (resolved.kind == DECL_ENUM) {
            type->kind = FREYA_TYPE_ENUM;
        } else if (resolved.kind == DECL_STRUCT) {
            type->kind = FREYA_TYPE_STRUCT;
        }
        type->struct_name = freya_loader_qualified_name(rewrite->loader,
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
        ResolvedDecl resolved = freya_loader_resolve_decl(
            rewrite->loader, rewrite->module, rewrite->module, type->struct_name, 0, 0);
        if (resolved.kind == DECL_ENUM) {
            type->kind = FREYA_TYPE_ENUM;
            type->struct_name = freya_loader_qualified_name(
                rewrite->loader, resolved.module, resolved.name);
            return;
        }
        if (resolved.kind == DECL_STRUCT ||
            resolved.kind == DECL_ALIAS) {
            type->struct_name = freya_loader_qualified_name(
                rewrite->loader, resolved.module, resolved.name);
            return;
        }
    }
    if (strcmp(type->struct_name, "Maybe") == 0 ||
               strcmp(type->struct_name, "JsonValue") == 0 ||
               strcmp(type->struct_name, "Result") == 0) {
        type->kind = FREYA_TYPE_ENUM;
    }
}

/* Qualifies a trait reference (bound or implement header) to the
   internal name of its declaration. Builtin traits keep their bare
   name; an unknown name is left for the checker to diagnose. */
void freya_loader_rewrite_trait_ref(Rewrite *rewrite, const char **name,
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
        resolved = freya_loader_resolve_decl(rewrite->loader, rewrite->module, target, *name, 1, 0);
        if (resolved.kind == DECL_TRAIT && resolved.is_pub) {
            *name = freya_loader_qualified_name(rewrite->loader, resolved.module,
                                   resolved.name);
            *module_alias = NULL;
        }
        return;
    }
    {
        ResolvedDecl resolved = freya_loader_resolve_decl(rewrite->loader, rewrite->module,
                                             rewrite->module, *name, 0, 0);
        if (resolved.kind == DECL_TRAIT) {
            *name = freya_loader_qualified_name(rewrite->loader, resolved.module,
                                   resolved.name);
        }
    }
}

static void rewrite_bound_expr(Rewrite *rewrite,
                               FreyaBoundExpr *expr) {
    size_t k;
    if (expr == NULL) {
        return;
    }
    if (expr->kind == FREYA_BOUND_EXPR_TRAIT) {
        freya_loader_rewrite_trait_ref(rewrite,
                                       &expr->bound.trait_name,
                                       &expr->bound.module_alias);
        for (k = 0; k < expr->bound.type_args.count; k++) {
            freya_loader_rewrite_type(
                rewrite,
                *(FreyaType **)freya_vec_get(
                    &expr->bound.type_args, k));
        }
    } else if (expr->kind == FREYA_BOUND_EXPR_TYPE) {
        if (expr->type != NULL) {
            freya_loader_rewrite_type(rewrite, expr->type);
        }
    } else {
        rewrite_bound_expr(rewrite, expr->left);
        rewrite_bound_expr(rewrite, expr->right);
    }
}

void freya_loader_rewrite_bounds(Rewrite *rewrite, FreyaVec *params) {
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
            freya_loader_rewrite_trait_ref(rewrite, &bound->trait_name,
                              &bound->module_alias);
            for (k = 0; k < bound->type_args.count; k++) {
                freya_loader_rewrite_type(rewrite,
                             *(FreyaType **)freya_vec_get(
                                 &bound->type_args, k));
            }
        }
        rewrite_bound_expr(rewrite, param->bound_expr);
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
                ResolvedDecl resolved = freya_loader_resolve_decl(
                    rewrite->loader, rewrite->module, target, pattern->qualifier, 1, 0);
                if (resolved.kind == wanted && resolved.is_pub) {
                    pattern->qualifier = freya_loader_qualified_name(
                        rewrite->loader, resolved.module, resolved.name);
                    pattern->module_alias = NULL;
                }
            }
        } else {
            ResolvedDecl resolved = freya_loader_resolve_decl(
                rewrite->loader, rewrite->module, rewrite->module, pattern->qualifier, 0,
                0);
            if (resolved.kind == wanted) {
                pattern->qualifier = freya_loader_qualified_name(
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
static void rewrite_block(Rewrite *rewrite, FreyaVec *body) {
    size_t mark = rewrite->locals.count;
    size_t i;
    for (i = 0; i < body->count; i++) {
        rewrite_stmt(rewrite, *(FreyaStmt **)freya_vec_get(body, i));
    }
    rewrite_locals_truncate(rewrite, mark);
}
void freya_loader_rewrite_function_body(Rewrite *rewrite, FreyaFunction *function) {
    size_t mark = rewrite->locals.count;
    size_t i;
    freya_loader_rewrite_type(rewrite, function->return_type);
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param = (FreyaParam *)freya_vec_get(&function->params, i);
        freya_loader_rewrite_type(rewrite, param->type);
        freya_loader_rewrite_expr(rewrite, param->default_value);
        rewrite_push_local(rewrite, param->name);
    }
    rewrite_block(rewrite, &function->body);
    rewrite_locals_truncate(rewrite, mark);
}

/* alias::member and std::build::member: a module function
   call, a bare function reference, or a constant. The parser
   could not tell these from Enum::Variant; the target module
   is the longest import binding the written qualifier
   prefixes. */
static void rewrite_module_member(Rewrite *rewrite, FreyaExpr *expr,
                                  const Module *target,
                                  const char *alias) {
    ResolvedDecl resolved = freya_loader_resolve_decl(
        rewrite->loader, rewrite->module, target, expr->text, 1, 0);
    if (resolved.kind == DECL_FUNCTION && resolved.is_pub &&
        expr->qualified_call) {
        FreyaExpr *name_expr = (FreyaExpr *)freya_arena_alloc(
            rewrite->loader->arena, sizeof *name_expr);
        memset(name_expr, 0, sizeof *name_expr);
        name_expr->kind = FREYA_EXPR_NAME;
        name_expr->span = expr->span;
        name_expr->text = freya_loader_qualified_name(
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
        freya_vec_init(&name_expr->dynamic_vtable,
                       sizeof(FreyaDynamicVtableEntry));
        name_expr->core_method = -1;
        name_expr->variant_index = (size_t)-1;
        expr->kind = FREYA_EXPR_CALL;
        expr->left = name_expr;
        expr->module_alias = NULL;
        expr->resolved_name = NULL;
    } else if (resolved.kind == DECL_FUNCTION &&
               resolved.is_pub) {
        expr->kind = FREYA_EXPR_FUNCTION_REF;
        expr->text = freya_loader_qualified_name(rewrite->loader,
                                    resolved.module,
                                    resolved.name);
        expr->module_alias = NULL;
        expr->resolved_name = NULL;
    } else if (resolved.kind == DECL_CONST &&
               resolved.is_pub && !expr->qualified_call) {
        expr->kind = FREYA_EXPR_NAME;
        expr->text = freya_loader_qualified_name(rewrite->loader,
                                    resolved.module,
                                    resolved.name);
        expr->module_alias = NULL;
        expr->resolved_name = NULL;
    } else {
        int is_private =
            (resolved.kind == DECL_FUNCTION ||
             resolved.kind == DECL_CONST) &&
            !resolved.is_pub;
        freya_loader_diag_module_member(
            rewrite->loader, rewrite->module->path, expr->span,
            alias,
            is_private
                ? (resolved.kind == DECL_CONST ? "constant"
                                               : "function")
                : "function or constant",
            expr->text, is_private);
        return;
    }
}

void freya_loader_rewrite_expr(Rewrite *rewrite, FreyaExpr *expr) {
    size_t i;
    if (expr == NULL) return;
    for (i = 0; i < expr->type_args.count; i++) {
        freya_loader_rewrite_type(rewrite, *(FreyaType **)freya_vec_get(&expr->type_args, i));
    }
    if (expr->kind == FREYA_EXPR_LAMBDA) {
        freya_loader_rewrite_function_body(rewrite, expr->lambda);
        return;
    }
    /* Do not rewrite a call callee name as a value; it is qualified
       below. Other left/right/args are ordinary expressions. */
    if (!(expr->kind == FREYA_EXPR_CALL && expr->left != NULL &&
          expr->left->kind == FREYA_EXPR_NAME)) {
        freya_loader_rewrite_expr(rewrite, expr->left);
    } else {
        for (i = 0; i < expr->left->type_args.count; i++) {
            freya_loader_rewrite_type(rewrite,
                *(FreyaType **)freya_vec_get(&expr->left->type_args, i));
        }
    }
    freya_loader_rewrite_expr(rewrite, expr->right);
    for (i = 0; i < expr->args.count; i++) {
        freya_loader_rewrite_expr(rewrite, *(FreyaExpr **)freya_vec_get(&expr->args, i));
    }
    for (i = 0; i < expr->fields.count; i++) {
        freya_loader_rewrite_expr(rewrite,
            ((FreyaFieldInit *)freya_vec_get(&expr->fields, i))->value);
    }
    for (i = 0; i < expr->arms.count; i++) {
        FreyaMatchArm *arm = (FreyaMatchArm *)freya_vec_get(&expr->arms, i);
        size_t mark = rewrite->locals.count;
        rewrite_pattern(rewrite, arm->pattern);
        rewrite_push_pattern_bindings(rewrite, arm->pattern);
        freya_loader_rewrite_expr(rewrite, arm->guard);
        freya_loader_rewrite_expr(rewrite, arm->value);
        rewrite_locals_truncate(rewrite, mark);
    }
    if (expr->kind == FREYA_EXPR_METHOD_CALL && expr->left != NULL &&
        expr->left->kind == FREYA_EXPR_NAME &&
        !rewrite_is_local(rewrite, expr->left->text) &&
        find_import(rewrite, expr->left->text) != NULL) {
        freya_loader_diag_module_dot(rewrite->loader,
                               rewrite->module->path, expr->span,
                               expr->left->text, expr->text);
        return;
    }
    if (expr->kind == FREYA_EXPR_NAME && !rewrite_is_local(rewrite, expr->text)) {
        ResolvedDecl resolved = freya_loader_resolve_decl(rewrite->loader, rewrite->module,
                                             rewrite->module, expr->text,
                                             0, 0);
        if (resolved.kind == DECL_CONST) {
            expr->text = freya_loader_qualified_name(rewrite->loader, resolved.module,
                                        resolved.name);
        } else if (resolved.kind == DECL_FUNCTION) {
            expr->kind = FREYA_EXPR_FUNCTION_REF;
            expr->text = freya_loader_qualified_name(rewrite->loader, resolved.module,
                                        resolved.name);
        }
    }
    if (expr->kind == FREYA_EXPR_FUNCTION_REF) {
        if (expr->module_alias != NULL) {
            const Module *target = find_import(rewrite, expr->module_alias);
            ResolvedDecl resolved = { DECL_NONE, NULL, NULL, 0 };
            if (target != NULL) {
                resolved = freya_loader_resolve_decl(rewrite->loader, rewrite->module, target,
                                        expr->text, 1, 0);
            }
            if (resolved.kind != DECL_FUNCTION || !resolved.is_pub) {
                freya_loader_diag_module_member(
                    rewrite->loader, rewrite->module->path,
                    expr->span, expr->module_alias, "function",
                    expr->text,
                    resolved.kind == DECL_FUNCTION);
                return;
            }
            expr->text = freya_loader_qualified_name(rewrite->loader,
                                                 resolved.module,
                                                 resolved.name);
            expr->module_alias = NULL;
        } else {
            ResolvedDecl resolved = freya_loader_resolve_decl(
                rewrite->loader, rewrite->module, rewrite->module, expr->text,
                0, 0);
            if (resolved.kind == DECL_FUNCTION) {
                expr->text = freya_loader_qualified_name(
                    rewrite->loader, resolved.module, resolved.name);
            }
        }
    }
    if (expr->kind == FREYA_EXPR_ENUM_VARIANT) {
        if (expr->module_alias != NULL &&
            find_import(rewrite,
                        join_qualified(rewrite, expr->module_alias,
                                       expr->resolved_name)) !=
                NULL) {
            /* std::build::member: the qualifier and the type
               segment together name the imported module, so
               the last segment is its member. This longest
               binding wins over alias::Enum::Variant. */
            rewrite_module_member(
                rewrite, expr,
                find_import(rewrite,
                            join_qualified(rewrite,
                                           expr->module_alias,
                                           expr->resolved_name)),
                join_qualified(rewrite, expr->module_alias,
                               expr->resolved_name));
        } else if (expr->module_alias != NULL) {
            const Module *target = find_import(rewrite, expr->module_alias);
            ResolvedDecl resolved = { DECL_NONE, NULL, NULL, 0 };
            if (target != NULL) {
                resolved = freya_loader_resolve_decl(rewrite->loader, rewrite->module, target,
                                        expr->resolved_name, 1, 0);
            }
            if ((resolved.kind != DECL_ENUM &&
                 resolved.kind != DECL_STRUCT) ||
                !resolved.is_pub) {
                freya_loader_diag_module_member(
                    rewrite->loader, rewrite->module->path,
                    expr->span, expr->module_alias, "type",
                    expr->resolved_name,
                    resolved.kind == DECL_ENUM ||
                        resolved.kind == DECL_STRUCT);
                return;
            }
            expr->resolved_name = freya_loader_qualified_name(rewrite->loader,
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
            freya_vec_init(&name_expr->dynamic_vtable,
                           sizeof(FreyaDynamicVtableEntry));
            name_expr->core_method = -1;
            name_expr->variant_index = (size_t)-1;
            expr->kind = FREYA_EXPR_CALL;
            expr->module_alias = "builtin";
            expr->left = name_expr;
            expr->resolved_name = NULL;
        } else if (find_import(rewrite, expr->resolved_name) !=
                   NULL) {
            rewrite_module_member(
                rewrite, expr,
                find_import(rewrite, expr->resolved_name),
                expr->resolved_name);
        } else {
            ResolvedDecl resolved = freya_loader_resolve_decl(
                rewrite->loader, rewrite->module, rewrite->module, expr->resolved_name,
                0, 0);
            if (resolved.kind == DECL_ENUM ||
                resolved.kind == DECL_STRUCT) {
                expr->resolved_name = freya_loader_qualified_name(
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
                resolved = freya_loader_resolve_decl(rewrite->loader, rewrite->module, target,
                                        expr->left->text, 1, 0);
            }
            if (resolved.kind != DECL_FUNCTION || !resolved.is_pub) {
                freya_loader_diag_module_member(
                    rewrite->loader, rewrite->module->path,
                    expr->span, expr->module_alias, "function",
                    expr->left->text,
                    resolved.kind == DECL_FUNCTION);
                return;
            }
            expr->left->text = freya_loader_qualified_name(rewrite->loader,
                                              resolved.module,
                                              resolved.name);
            expr->module_alias = NULL;
        } else {
            ResolvedDecl resolved = freya_loader_resolve_decl(
                rewrite->loader, rewrite->module, rewrite->module, expr->left->text, 0, 0);
            if (resolved.kind == DECL_FUNCTION) {
                expr->left->text = freya_loader_qualified_name(rewrite->loader,
                                                  resolved.module,
                                                  resolved.name);
            }
        }
    }
    if (expr->kind == FREYA_EXPR_CONSTRUCTION) {
        if (expr->module_alias != NULL) {
            const Module *target = find_import(rewrite, expr->module_alias);
            ResolvedDecl resolved = { DECL_NONE, NULL, NULL, 0 };
            if (target != NULL) {
                resolved = freya_loader_resolve_decl(rewrite->loader, rewrite->module, target,
                                        expr->text, 1, 0);
            }
            if (resolved.kind != DECL_STRUCT || !resolved.is_pub) {
                freya_loader_diag_module_member(
                    rewrite->loader, rewrite->module->path,
                    expr->span, expr->module_alias, "structure",
                    expr->text, resolved.kind == DECL_STRUCT);
                return;
            }
            expr->text = freya_loader_qualified_name(rewrite->loader,
                                                 resolved.module,
                                                 resolved.name);
            expr->module_alias = NULL;
        } else {
            ResolvedDecl resolved = freya_loader_resolve_decl(
                rewrite->loader, rewrite->module, rewrite->module, expr->text,
                0, 0);
            if (resolved.kind == DECL_STRUCT) {
                expr->text = freya_loader_qualified_name(
                    rewrite->loader, resolved.module, resolved.name);
            }
        }
    }
    if (expr->kind == FREYA_EXPR_FIELD && expr->text != NULL &&
        expr->left != NULL &&
        expr->left->kind == FREYA_EXPR_NAME &&
        !rewrite_is_local(rewrite, expr->left->text) &&
        find_import(rewrite, expr->left->text) != NULL) {
        freya_loader_diag_module_dot(rewrite->loader,
                               rewrite->module->path, expr->span,
                               expr->left->text, expr->text);
    }
}

static void rewrite_stmt(Rewrite *rewrite, FreyaStmt *stmt) {
    size_t i;
    freya_loader_rewrite_type(rewrite, stmt->declared);
    for (i = 0; i < stmt->type_args.count; i++) {
        freya_loader_rewrite_type(rewrite, *(FreyaType **)freya_vec_get(&stmt->type_args, i));
    }
    if (stmt->kind == FREYA_STMT_VARIABLE) {
        if (stmt->bindings.count > 0) {
            freya_loader_rewrite_expr(rewrite, stmt->expr);
            for (i = 0; i < stmt->bindings.count; i++) {
                FreyaBinding *binding =
                    (FreyaBinding *)freya_vec_get(&stmt->bindings, i);
                freya_loader_rewrite_type(rewrite, binding->type);
                rewrite_push_local(rewrite, binding->name);
            }
        } else if (stmt->is_mutable && stmt->expr != NULL &&
            stmt->expr->kind == FREYA_EXPR_LAMBDA) {
            rewrite_push_local(rewrite, stmt->name);
            freya_loader_rewrite_expr(rewrite, stmt->expr);
        } else {
            freya_loader_rewrite_expr(rewrite, stmt->expr);
            rewrite_push_local(rewrite, stmt->name);
        }
        return;
    }
    if (stmt->kind == FREYA_STMT_USING) {
        size_t mark = rewrite->locals.count;
        freya_loader_rewrite_expr(rewrite, stmt->expr);
        /* The resource name is a local in the synthesized
           close lambda and in the body, shadowing any
           module-level name of the same spelling there. */
        rewrite_push_local(rewrite, stmt->name);
        freya_loader_rewrite_expr(rewrite, stmt->target);
        rewrite_block(rewrite, &stmt->body);
        rewrite_locals_truncate(rewrite, mark);
        return;
    }
    freya_loader_rewrite_expr(rewrite, stmt->expr);
    freya_loader_rewrite_expr(rewrite, stmt->target);
    freya_loader_rewrite_expr(rewrite, stmt->range_end);
    for (i = 0; i < stmt->arms.count; i++) {
        FreyaMatchArm *arm = (FreyaMatchArm *)freya_vec_get(&stmt->arms, i);
        size_t mark = rewrite->locals.count;
        rewrite_pattern(rewrite, arm->pattern);
        rewrite_push_pattern_bindings(rewrite, arm->pattern);
        freya_loader_rewrite_expr(rewrite, arm->guard);
        rewrite_block(rewrite, &arm->body);
        rewrite_locals_truncate(rewrite, mark);
    }
    for (i = 0; i < stmt->select_arms.count; i++) {
        FreyaSelectArm *arm =
            (FreyaSelectArm *)freya_vec_get(&stmt->select_arms, i);
        size_t mark = rewrite->locals.count;
        freya_loader_rewrite_expr(rewrite, arm->channel);
        freya_loader_rewrite_expr(rewrite, arm->value);
        rewrite_push_local(rewrite, arm->binding);
        rewrite_block(rewrite, &arm->body);
        rewrite_locals_truncate(rewrite, mark);
    }
    for (i = 0; i < stmt->branches.count; i++) {
        FreyaBranch *branch = (FreyaBranch *)freya_vec_get(&stmt->branches, i);
        freya_loader_rewrite_expr(rewrite, branch->condition);
        rewrite_block(rewrite, &branch->body);
    }
    if (stmt->kind == FREYA_STMT_FOR) {
        size_t mark = rewrite->locals.count;
        rewrite_push_local(rewrite, stmt->name);
        rewrite_block(rewrite, &stmt->body);
        rewrite_locals_truncate(rewrite, mark);
    } else if (stmt->body.count > 0) {
        rewrite_block(rewrite, &stmt->body);
    }
}

typedef struct {
    Loader *loader;
    Module *module;
} MacroResolveContext;


/* Custom annotation name resolution. @Name resolves in the
   module (own declaration or use binding); @alias::Name and
   @std::notes::Name resolve through an import binding and
   must be public. Builtin
   names (deprecated, must_use, inline, noinline, and the
   reserved pure/thread_safe/stable/experimental) and unknown
   names keep resolved_name NULL: the checker owns those
   diagnostics, with the written name intact. */
static void rewrite_annotations(Loader *loader, Module *module,
                                FreyaVec *annotations) {
    size_t i;
    if (annotations == NULL) {
        return;
    }
    for (i = 0; i < annotations->count; i++) {
        FreyaAnnotation *annotation =
            (FreyaAnnotation *)freya_vec_get(annotations, i);
        const char *separator;
        ResolvedDecl resolved;
        if (annotation->name == NULL) {
            continue;
        }
        /* The qualifier is every segment before the annotation
           name: @alias::Name and @std::notes::Name alike. */
        separator = NULL;
        {
            /* One byte scan for the last "::": a strstr loop
               rescans the remaining name on every segment
               under sanitizer interceptors, which turns a
               long written qualifier quadratic. */
            const char *scan = annotation->name;
            while (scan[0] != '\0' && scan[1] != '\0') {
                if (scan[0] == ':' && scan[1] == ':') {
                    separator = scan;
                    scan += 2;
                } else {
                    scan++;
                }
            }
        }
        if (separator != NULL) {
            char alias[256];
            size_t alias_length =
                (size_t)(separator - annotation->name);
            const Module *target;
            if (alias_length >= sizeof alias) {
                continue;
            }
            memcpy(alias, annotation->name, alias_length);
            alias[alias_length] = '\0';
            target = freya_loader_find_import_in(loader, module,
                                                 alias);
            if (target == NULL) {
                continue; /* deprecated::warning and friends */
            }
            resolved = freya_loader_resolve_decl(
                loader, module, target, separator + 2, 1, 0);
            if (resolved.kind == DECL_ANNOTATION) {
                if (!resolved.is_pub) {
                    freya_loader_diag_module_member(
                        loader, module->path, annotation->span,
                        alias, "annotation", separator + 2, 1);
                    continue;
                }
                annotation->resolved_name =
                    freya_loader_qualified_name(
                        loader, resolved.module, resolved.name);
            }
        } else {
            resolved = freya_loader_resolve_decl(
                loader, module, module, annotation->name, 0, 0);
            if (resolved.kind == DECL_ANNOTATION) {
                annotation->resolved_name =
                    freya_loader_qualified_name(
                        loader, resolved.module, resolved.name);
            }
        }
    }
}

static void rewrite_function_annotations(Loader *loader,
                                         Module *module,
                                         FreyaFunction *function) {
    size_t i;
    rewrite_annotations(loader, module, &function->annotations);
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        rewrite_annotations(loader, module, &param->annotations);
    }
}

void freya_loader_rewrite_program_annotations(Loader *loader,
                                              Module *module) {
    FreyaProgram *program = &module->program;
    size_t i;
    size_t j;
    for (i = 0; i < program->functions.count; i++) {
        rewrite_function_annotations(
            loader, module,
            (FreyaFunction *)freya_vec_get(&program->functions, i));
    }
    for (i = 0; i < program->implement_blocks.count; i++) {
        FreyaImplementDecl *implement =
            (FreyaImplementDecl *)freya_vec_get(&program->implement_blocks, i);
        for (j = 0; j < implement->methods.count; j++) {
            rewrite_function_annotations(
                loader, module,
                (FreyaFunction *)freya_vec_get(&implement->methods, j));
        }
    }
    for (i = 0; i < program->traits.count; i++) {
        FreyaTraitDecl *decl =
            (FreyaTraitDecl *)freya_vec_get(&program->traits, i);
        rewrite_annotations(loader, module, &decl->annotations);
        for (j = 0; j < decl->methods.count; j++) {
            rewrite_function_annotations(
                loader, module,
                (FreyaFunction *)freya_vec_get(&decl->methods, j));
        }
    }
    for (i = 0; i < program->structs.count; i++) {
        FreyaStructDecl *decl =
            (FreyaStructDecl *)freya_vec_get(&program->structs, i);
        rewrite_annotations(loader, module, &decl->annotations);
        for (j = 0; j < decl->fields.count; j++) {
            FreyaStructField *field = (FreyaStructField *)
                freya_vec_get(&decl->fields, j);
            rewrite_annotations(loader, module,
                                &field->annotations);
        }
    }
    for (i = 0; i < program->enums.count; i++) {
        FreyaEnumDecl *decl =
            (FreyaEnumDecl *)freya_vec_get(&program->enums, i);
        rewrite_annotations(loader, module, &decl->annotations);
        for (j = 0; j < decl->variants.count; j++) {
            FreyaEnumVariant *variant = (FreyaEnumVariant *)
                freya_vec_get(&decl->variants, j);
            rewrite_annotations(loader, module,
                                &variant->annotations);
        }
    }
    for (i = 0; i < program->aliases.count; i++) {
        FreyaAliasDecl *decl =
            (FreyaAliasDecl *)freya_vec_get(&program->aliases, i);
        rewrite_annotations(loader, module, &decl->annotations);
    }
    for (i = 0; i < program->constants.count; i++) {
        FreyaConstantDecl *decl =
            (FreyaConstantDecl *)freya_vec_get(&program->constants, i);
        rewrite_annotations(loader, module, &decl->annotations);
    }
}
