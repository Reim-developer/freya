#include "module/loader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lexer/lexer.h"
#include "parser/parser.h"

typedef struct {
    const char *alias;
    size_t target; /* module index */
} ResolvedImport;

typedef struct {
    const char *path;      /* normalized display path */
    const char *qualifier; /* internal name prefix, "" for the entry */
    FreyaProgram program;
    FreyaVec resolved; /* ResolvedImport, parallel to program.imports */
    int visiting;
} Module;

typedef struct {
    FreyaArena *arena;
    FreyaDiagList *diags;
    FreyaVec modules; /* Module */
    FreyaVec stack;   /* size_t module indices on the import path */
    int failed;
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

/* Lexically normalizes a path: removes "." components and resolves
   ".." against preceding components where possible. */
static const char *normalize_path(Loader *loader, const char *path) {
    FreyaVec parts;
    FreyaVec buffer;
    const char *cursor = path;
    size_t i;
    freya_vec_init(&parts, sizeof(const char *));
    freya_vec_init(&buffer, sizeof(char));
    while (*cursor != '\0') {
        const char *slash = strchr(cursor, '/');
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
    if (path[0] == '/') {
        FREYA_VEC_PUSH(loader->arena, &buffer, char, '/');
    }
    for (i = 0; i < parts.count; i++) {
        const char *part = *(const char **)freya_vec_get(&parts, i);
        size_t j;
        if (i > 0) {
            FREYA_VEC_PUSH(loader->arena, &buffer, char, '/');
        }
        for (j = 0; part[j] != '\0'; j++) {
            FREYA_VEC_PUSH(loader->arena, &buffer, char, part[j]);
        }
    }
    if (buffer.count == 0) {
        FREYA_VEC_PUSH(loader->arena, &buffer, char, '.');
    }
    FREYA_VEC_PUSH(loader->arena, &buffer, char, '\0');
    return (const char *)buffer.items;
}

static const char *resolve_import_path(Loader *loader,
                                       const char *importer_path,
                                       const char *import_path) {
    const char *slash = strrchr(importer_path, '/');
    FreyaVec buffer;
    size_t i;
    if (slash == NULL) {
        return normalize_path(loader, import_path);
    }
    freya_vec_init(&buffer, sizeof(char));
    for (i = 0; i < (size_t)(slash - importer_path); i++) {
        FREYA_VEC_PUSH(loader->arena, &buffer, char, importer_path[i]);
    }
    FREYA_VEC_PUSH(loader->arena, &buffer, char, '/');
    for (i = 0; import_path[i] != '\0'; i++) {
        FREYA_VEC_PUSH(loader->arena, &buffer, char, import_path[i]);
    }
    FREYA_VEC_PUSH(loader->arena, &buffer, char, '\0');
    return normalize_path(loader, (const char *)buffer.items);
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

static int has_frey_suffix(const char *path) {
    size_t length = strlen(path);
    return length > 5 && strcmp(path + length - 5, ".frey") == 0;
}

static int load_module(Loader *loader, const char *path,
                       const char *qualifier_hint, FreyaSpan import_span,
                       const char *importer_path, size_t *index_out) {
    size_t i;
    size_t index;
    size_t length = 0;
    char *source;
    Module module;
    FreyaLexResult lexed;
    FreyaParseResult parsed;

    for (i = 0; i < loader->modules.count; i++) {
        Module *existing = (Module *)freya_vec_get(&loader->modules, i);
        if (strcmp(existing->path, path) == 0) {
            if (existing->visiting) {
                FreyaVec buffer;
                size_t j;
                freya_vec_init(&buffer, sizeof(char));
                for (j = 0; j < loader->stack.count; j++) {
                    size_t at = *(size_t *)freya_vec_get(&loader->stack, j);
                    const Module *on_stack =
                        (const Module *)freya_vec_get(&loader->modules, at);
                    const char *text = on_stack->path;
                    size_t k;
                    if (j > 0) {
                        const char *arrow = " -> ";
                        for (k = 0; arrow[k] != '\0'; k++) {
                            FREYA_VEC_PUSH(loader->arena, &buffer, char,
                                           arrow[k]);
                        }
                    }
                    for (k = 0; text[k] != '\0'; k++) {
                        FREYA_VEC_PUSH(loader->arena, &buffer, char,
                                       text[k]);
                    }
                }
                {
                    const char *arrow = " -> ";
                    size_t k;
                    for (k = 0; arrow[k] != '\0'; k++) {
                        FREYA_VEC_PUSH(loader->arena, &buffer, char,
                                       arrow[k]);
                    }
                    for (k = 0; path[k] != '\0'; k++) {
                        FREYA_VEC_PUSH(loader->arena, &buffer, char,
                                       path[k]);
                    }
                }
                FREYA_VEC_PUSH(loader->arena, &buffer, char, '\0');
                loader->diags->current_file = importer_path;
                freya_diag_add(loader->arena, loader->diags, import_span,
                               "import cycle: %s",
                               (const char *)buffer.items);
                loader->diags->current_file = NULL;
                loader->failed = 1;
                return 0;
            }
            *index_out = i;
            return 1;
        }
    }

    source = read_file(path, &length);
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
    module.qualifier =
        qualifier_hint == NULL ? "" : unique_qualifier(loader, qualifier_hint);
    module.visiting = 1;
    freya_vec_init(&module.resolved, sizeof(ResolvedImport));
    FREYA_VEC_PUSH(loader->arena, &loader->modules, Module, module);
    index = loader->modules.count - 1;
    FREYA_VEC_PUSH(loader->arena, &loader->stack, size_t, index);

    loader->diags->current_file = path;
    lexed = freya_lex(loader->arena, source, length, loader->diags);
    parsed = freya_parse(loader->arena, &lexed, loader->diags);
    loader->diags->current_file = NULL;
    free(source);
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
        const char *resolved_path;
        size_t target = 0;
        size_t j;
        ResolvedImport resolved;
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
        if (!has_frey_suffix(import->path)) {
            loader->diags->current_file = path;
            freya_diag_add(loader->arena, loader->diags, import->span,
                           "import path '%s' must end in .frey",
                           import->path);
            loader->diags->current_file = NULL;
            loader->failed = 1;
            continue;
        }
        if (import->path[0] == '/') {
            loader->diags->current_file = path;
            freya_diag_add(
                loader->arena, loader->diags, import->span,
                "import path '%s' must be relative to the importing file",
                import->path);
            loader->diags->current_file = NULL;
            loader->failed = 1;
            continue;
        }
        resolved_path =
            resolve_import_path(loader, path, import->path);
        if (!load_module(loader, resolved_path, import->alias,
                         import->span, path, &target)) {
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
    FreyaVec buffer;
    size_t i;
    if (module->qualifier[0] == '\0') {
        return name;
    }
    freya_vec_init(&buffer, sizeof(char));
    for (i = 0; module->qualifier[i] != '\0'; i++) {
        FREYA_VEC_PUSH(loader->arena, &buffer, char, module->qualifier[i]);
    }
    FREYA_VEC_PUSH(loader->arena, &buffer, char, '.');
    for (i = 0; name[i] != '\0'; i++) {
        FREYA_VEC_PUSH(loader->arena, &buffer, char, name[i]);
    }
    FREYA_VEC_PUSH(loader->arena, &buffer, char, '\0');
    return (const char *)buffer.items;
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
    if ((type->kind != FREYA_TYPE_STRUCT &&
         type->kind != FREYA_TYPE_ENUM) ||
        type->struct_name == NULL) {
        return;
    }
    if (type->module_alias != NULL) {
        const Module *target = find_import(rewrite, type->module_alias);
        const FreyaStructDecl *struct_decl;
        const FreyaEnumDecl *enum_decl;
        if (target == NULL) {
            loader_diag(rewrite->loader, rewrite->module->path, type->span,
                        "unknown module");
            return;
        }
        struct_decl = find_own_struct(target, type->struct_name);
        enum_decl = find_own_enum(target, type->struct_name);
        {
            const FreyaAliasDecl *alias_decl =
                find_own_alias(target, type->struct_name);
            if (alias_decl != NULL) {
                if (!alias_decl->is_pub) {
                    loader_diag(rewrite->loader, rewrite->module->path,
                                type->span, "type alias is private");
                    return;
                }
                type->struct_name = qualified_name(
                    rewrite->loader, target, type->struct_name);
                type->module_alias = NULL;
                return;
            }
        }
        if (struct_decl == NULL && enum_decl == NULL) {
            rewrite->loader->diags->current_file = rewrite->module->path;
            freya_diag_add(rewrite->loader->arena, rewrite->loader->diags,
                           type->span, "module '%s' has no type '%s'",
                           type->module_alias, type->struct_name);
            rewrite->loader->diags->current_file = NULL;
            rewrite->loader->failed = 1;
            return;
        }
        if ((struct_decl != NULL && !struct_decl->is_pub) ||
            (enum_decl != NULL && !enum_decl->is_pub)) {
            rewrite->loader->diags->current_file = rewrite->module->path;
            freya_diag_add(rewrite->loader->arena, rewrite->loader->diags,
                           type->span,
                           "type '%s' is private in module '%s'",
                           type->struct_name, type->module_alias);
            rewrite->loader->diags->current_file = NULL;
            rewrite->loader->failed = 1;
            return;
        }
        type->kind = enum_decl != NULL ? FREYA_TYPE_ENUM
                                       : FREYA_TYPE_STRUCT;
        type->struct_name =
            qualified_name(rewrite->loader, target, type->struct_name);
        type->module_alias = NULL;
        return;
    }
    if (is_param_name(rewrite, type->struct_name) &&
        type->type_args.count == 0) {
        return;
    }
    if (find_own_enum(rewrite->module, type->struct_name) != NULL) {
        type->kind = FREYA_TYPE_ENUM;
        type->struct_name = qualified_name(rewrite->loader, rewrite->module,
                                           type->struct_name);
    } else if (find_own_struct(rewrite->module, type->struct_name) !=
               NULL) {
        type->struct_name = qualified_name(rewrite->loader, rewrite->module,
                                           type->struct_name);
    } else if (find_own_alias(rewrite->module, type->struct_name) != NULL) {
        type->struct_name = qualified_name(rewrite->loader, rewrite->module,
                                           type->struct_name);
    } else if (strcmp(type->struct_name, "Option") == 0 ||
               strcmp(type->struct_name, "Result") == 0) {
        type->kind = FREYA_TYPE_ENUM;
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
        rewrite_push_local(rewrite, arm->binding);
        rewrite_expr(rewrite, arm->value);
        rewrite->locals.count = mark;
        if (arm->module_alias != NULL && arm->enum_name != NULL) {
            const Module *target = find_import(rewrite, arm->module_alias);
            if (target != NULL && find_own_enum(target, arm->enum_name) != NULL) {
                arm->enum_name = qualified_name(rewrite->loader, target, arm->enum_name);
                arm->module_alias = NULL;
            }
        } else if (arm->enum_name != NULL &&
                   find_own_enum(rewrite->module, arm->enum_name) != NULL) {
            arm->enum_name = qualified_name(rewrite->loader, rewrite->module, arm->enum_name);
        }
    }
    if (expr->kind == FREYA_EXPR_METHOD_CALL && expr->left != NULL &&
        expr->left->kind == FREYA_EXPR_NAME &&
        !rewrite_is_local(rewrite, expr->left->text) &&
        find_import(rewrite, expr->left->text) != NULL) {
        FreyaExpr *name_expr = (FreyaExpr *)freya_arena_alloc(
            rewrite->loader->arena, sizeof *name_expr);
        memset(name_expr, 0, sizeof *name_expr);
        name_expr->kind = FREYA_EXPR_NAME;
        name_expr->span = expr->span;
        name_expr->text = expr->text;
        freya_vec_init(&name_expr->args, sizeof(FreyaExpr *));
        freya_vec_init(&name_expr->fields, sizeof(FreyaFieldInit));
        freya_vec_init(&name_expr->type_args, sizeof(FreyaType *));
        freya_vec_init(&name_expr->arms, sizeof(FreyaMatchArm));
        freya_vec_init(&name_expr->captures, sizeof(FreyaCapture));
        name_expr->core_method = -1;
        name_expr->variant_index = (size_t)-1;
        expr->module_alias = expr->left->text;
        expr->left = name_expr;
        expr->kind = FREYA_EXPR_CALL;
    }
    if (expr->kind == FREYA_EXPR_NAME && !rewrite_is_local(rewrite, expr->text)) {
        if (find_own_const(rewrite->module, expr->text) != NULL) {
            expr->text = qualified_name(rewrite->loader, rewrite->module, expr->text);
        } else if (find_own_function(rewrite->module, expr->text) != NULL) {
            expr->kind = FREYA_EXPR_FUNCTION_REF;
            expr->text = qualified_name(rewrite->loader, rewrite->module, expr->text);
        }
    }
    if (expr->kind == FREYA_EXPR_FUNCTION_REF) {
        if (expr->module_alias != NULL) {
            const Module *target = find_import(rewrite, expr->module_alias);
            const FreyaFunction *decl = target == NULL ? NULL :
                find_own_function(target, expr->text);
            if (target == NULL || decl == NULL || !decl->is_pub) {
                loader_diag(rewrite->loader, rewrite->module->path, expr->span,
                            decl != NULL ? "module function is private" : "module function is unknown");
                return;
            }
            expr->text = qualified_name(rewrite->loader, target, expr->text);
            expr->module_alias = NULL;
        } else if (find_own_function(rewrite->module, expr->text) != NULL) {
            expr->text = qualified_name(rewrite->loader, rewrite->module, expr->text);
        }
    }
    if (expr->kind == FREYA_EXPR_ENUM_VARIANT) {
        if (expr->module_alias != NULL) {
            const Module *target = find_import(rewrite, expr->module_alias);
            const FreyaEnumDecl *decl = target == NULL ? NULL :
                find_own_enum(target, expr->resolved_name);
            if (target == NULL || decl == NULL || !decl->is_pub) {
                loader_diag(rewrite->loader, rewrite->module->path, expr->span,
                            decl != NULL ? "module enum is private" : "module enum is unknown");
                return;
            }
            expr->resolved_name = qualified_name(rewrite->loader, target, expr->resolved_name);
            expr->module_alias = NULL;
        } else if (find_own_enum(rewrite->module, expr->resolved_name) != NULL) {
            expr->resolved_name = qualified_name(rewrite->loader, rewrite->module, expr->resolved_name);
        }
    }
    if (expr->kind == FREYA_EXPR_CALL && expr->left != NULL &&
        expr->left->kind == FREYA_EXPR_NAME &&
        !rewrite_is_local(rewrite, expr->left->text)) {
        if (expr->module_alias != NULL) {
            const Module *target = find_import(rewrite, expr->module_alias);
            const FreyaFunction *decl = target == NULL ? NULL :
                find_own_function(target, expr->left->text);
            if (target == NULL || decl == NULL || !decl->is_pub) {
                loader_diag(rewrite->loader, rewrite->module->path, expr->span,
                            decl != NULL ? "module function is private" : "module function is unknown");
                return;
            }
            expr->left->text = qualified_name(rewrite->loader, target, expr->left->text);
            expr->module_alias = NULL;
        } else if (find_own_function(rewrite->module, expr->left->text) != NULL) {
            expr->left->text = qualified_name(rewrite->loader, rewrite->module, expr->left->text);
        }
    }
    if (expr->kind == FREYA_EXPR_STRUCT_LITERAL) {
        if (expr->module_alias != NULL) {
            const Module *target = find_import(rewrite, expr->module_alias);
            const FreyaStructDecl *decl = target == NULL ? NULL :
                find_own_struct(target, expr->text);
            if (target == NULL || decl == NULL || !decl->is_pub) {
                loader_diag(rewrite->loader, rewrite->module->path, expr->span,
                            decl != NULL ? "module struct is private" : "module struct is unknown");
                return;
            }
            expr->text = qualified_name(rewrite->loader, target, expr->text);
            expr->module_alias = NULL;
        } else if (find_own_struct(rewrite->module, expr->text) != NULL) {
            expr->text = qualified_name(rewrite->loader, rewrite->module, expr->text);
        }
    }
    if (expr->kind == FREYA_EXPR_FIELD && expr->text != NULL &&
        expr->left != NULL &&
        expr->left->kind == FREYA_EXPR_NAME &&
        !rewrite_is_local(rewrite, expr->left->text) &&
        find_import(rewrite, expr->left->text) != NULL) {
        const Module *target = find_import(rewrite, expr->left->text);
        const FreyaConstDecl *constant = find_own_const(target, expr->text);
        const FreyaFunction *function = find_own_function(target, expr->text);
        if (constant != NULL && constant->is_pub) {
            expr->kind = FREYA_EXPR_NAME;
            expr->text = qualified_name(rewrite->loader, target, expr->text);
            expr->left = NULL;
        } else if (function != NULL && function->is_pub) {
            expr->kind = FREYA_EXPR_FUNCTION_REF;
            expr->text = qualified_name(rewrite->loader, target, expr->text);
            expr->left = NULL;
        } else {
            loader_diag(rewrite->loader, rewrite->module->path, expr->span,
                        (constant != NULL || function != NULL) ? "module member is private" : "module member is unknown");
        }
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
        size_t mark;
        if (arm->module_alias != NULL && arm->enum_name != NULL) {
            const Module *target = find_import(rewrite, arm->module_alias);
            if (target != NULL && find_own_enum(target, arm->enum_name) != NULL) {
                arm->enum_name = qualified_name(rewrite->loader, target, arm->enum_name);
                arm->module_alias = NULL;
            }
        } else if (arm->enum_name != NULL &&
                   find_own_enum(rewrite->module, arm->enum_name) != NULL) {
            arm->enum_name = qualified_name(rewrite->loader, rewrite->module, arm->enum_name);
        }
        mark = rewrite->locals.count;
        rewrite_push_local(rewrite, arm->binding);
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

int freya_load_program(FreyaArena *arena, const char *entry_path,
                       FreyaProgram *program_out, FreyaDiagList *diags) {
    Loader loader;
    size_t entry_index = 0;
    size_t i;
    size_t j;
    int loaded;
    loader.arena = arena;
    loader.diags = diags;
    loader.failed = 0;
    freya_vec_init(&loader.modules, sizeof(Module));
    freya_vec_init(&loader.stack, sizeof(size_t));
    freya_vec_init(&program_out->imports, sizeof(FreyaImport));
    freya_vec_init(&program_out->functions, sizeof(FreyaFunction));
    freya_vec_init(&program_out->structs, sizeof(FreyaStructDecl));
    freya_vec_init(&program_out->enums, sizeof(FreyaEnumDecl));
    freya_vec_init(&program_out->impls, sizeof(FreyaImplDecl));
    freya_vec_init(&program_out->aliases, sizeof(FreyaAliasDecl));
    freya_vec_init(&program_out->constants, sizeof(FreyaConstDecl));

    loaded = load_module(&loader, normalize_path(&loader, entry_path), NULL,
                         freya_span_make(0, 0, 1, 1), NULL, &entry_index);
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
                find_own_enum(module, import->alias) != NULL) {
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
            for (k = 0; k < decl->variants.count; k++) {
                rewrite_type(&rewrite,
                             ((FreyaEnumVariant *)freya_vec_get(
                                  &decl->variants, k))
                                 ->payload);
            }
        }
        for (j = 0; j < module->program.impls.count; j++) {
            FreyaImplDecl *impl = (FreyaImplDecl *)freya_vec_get(
                &module->program.impls, j);
            size_t k;
            rewrite.type_params = &impl->type_params;
            rewrite.extra_type_params = NULL;
            rewrite_type(&rewrite, impl->receiver);
            for (k = 0; k < impl->methods.count; k++) {
                FreyaFunction *method = (FreyaFunction *)freya_vec_get(
                    &impl->methods, k);
                rewrite.type_params = &method->type_params;
                rewrite.extra_type_params = &impl->type_params;
                rewrite_function_body(&rewrite, method);
            }
            rewrite.extra_type_params = NULL;
        }
        for (j = 0; j < module->program.functions.count; j++) {
            FreyaFunction *function = (FreyaFunction *)freya_vec_get(
                &module->program.functions, j);
            rewrite.type_params = &function->type_params;
            rewrite.extra_type_params = NULL;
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
    }
    for (i = 0; i < loader.modules.count; i++) {
        Module *module = (Module *)freya_vec_get(&loader.modules, i);
        for (j = 0; j < module->program.structs.count; j++) {
            FreyaStructDecl *decl = (FreyaStructDecl *)freya_vec_get(
                &module->program.structs, j);
            if (decl->is_builtin) continue;
            decl->name = qualified_name(&loader, module, decl->name);
            decl->file = module->path;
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
            decl->file = module->path;
            FREYA_VEC_PUSH(arena, &program_out->enums, FreyaEnumDecl,
                           *decl);
        }
        for (j = 0; j < module->program.impls.count; j++) {
            FreyaImplDecl *impl = (FreyaImplDecl *)freya_vec_get(
                &module->program.impls, j);
            size_t k;
            impl->file = module->path;
            for (k = 0; k < impl->methods.count; k++) {
                ((FreyaFunction *)freya_vec_get(&impl->methods, k))->file =
                    module->path;
            }
            FREYA_VEC_PUSH(arena, &program_out->impls, FreyaImplDecl,
                           *impl);
        }
        for (j = 0; j < module->program.functions.count; j++) {
            FreyaFunction *function = (FreyaFunction *)freya_vec_get(
                &module->program.functions, j);
            function->name =
                qualified_name(&loader, module, function->name);
            function->file = module->path;
            FREYA_VEC_PUSH(arena, &program_out->functions, FreyaFunction,
                           *function);
        }
        for (j = 0; j < module->program.aliases.count; j++) {
            FreyaAliasDecl *decl = (FreyaAliasDecl *)freya_vec_get(
                &module->program.aliases, j);
            decl->name = qualified_name(&loader, module, decl->name);
            decl->file = module->path;
            FREYA_VEC_PUSH(arena, &program_out->aliases, FreyaAliasDecl,
                           *decl);
        }
        for (j = 0; j < module->program.constants.count; j++) {
            FreyaConstDecl *decl = (FreyaConstDecl *)freya_vec_get(
                &module->program.constants, j);
            decl->name = qualified_name(&loader, module, decl->name);
            decl->file = module->path;
            FREYA_VEC_PUSH(arena, &program_out->constants, FreyaConstDecl,
                           *decl);
        }
    }
    if (loader.failed || freya_diag_has_errors(diags)) {
        return 1;
    }
    return 0;
}
