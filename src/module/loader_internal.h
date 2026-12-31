#ifndef FREYA_MODULE_LOADER_INTERNAL_H
#define FREYA_MODULE_LOADER_INTERNAL_H

#define _POSIX_C_SOURCE 200809L

#include "freya/loader.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/alloc.h"
#include "core/name_index.h"
#include "freya/lexer.h"
#include "freya/parser.h"

/* Module loader internals shared by the translation units
   that split loading by responsibility:
     loader_path.c    import path and std resolution
     loader_crate.c   crate tree resolution from build.frey
     loader.c         reading, parsing, and merging modules
     loader_rewrite.c declaration resolution and name rewriting
     loader_program.c validation and final merge
   Types keep their short names inside this header; functions
   crossing a file boundary carry a freya_loader_ prefix so no
   generic names leak into the static library symbol table. */

typedef struct {
    const char *alias;
    size_t target; /* module index */
} ResolvedImport;

typedef enum {
    DECL_NONE,
    DECL_FUNCTION,
    DECL_STRUCT,
    DECL_ENUM,
    DECL_ALIAS,
    DECL_CONST,
    DECL_TRAIT,
    DECL_ANNOTATION,
    DECL_KIND_COUNT
} DeclKind;

typedef struct {
    const char *path;      /* normalized display path */
    /* Typed companion merged into this module
       (<name>.typed.frey beside <name>.frey), or NULL. The
       user names one module; the loader merges the Freya
       implementation and the typed native surface. */
    const char *companion_path;
    /* Further files merged into this module: the other
       files of a multi-file module and their typed
       companions, as const char* paths. path and
       companion_path name the first file; every file in
       extra_paths is the same module, so its private
       declarations are visible across all of them. */
    FreyaVec extra_paths;
    const char *qualifier; /* internal name prefix, "" for the entry */
    /* Every file merged into this module, in load order,
       with the hash of the content the loader read: the
       load info and closure fingerprint are built from it. */
    FreyaVec files; /* FreyaLoadedFile, closure unset here */
    FreyaProgram program;
    FreyaVec resolved; /* ResolvedImport, parallel to program.imports */
    /* Name indexes over the declaration lists, the resolved
       imports, and the use bindings, built lazily in the
       loader arena on first lookup and extended when a list
       grows by appending. A list that moves or shrinks --
       glob expansion replacing the uses, the final merge
       renaming declarations -- invalidates its index through
       the recorded items pointer and count, and the next
       lookup rebuilds it from the list as it then stands,
       so resolution always sees exactly what the linear
       scans saw. Values are positions plus one, first
       declaration winning; the use index chains every
       binding of one name through use_previous, newest
       first, because resolution walks them in order. */
    FreyaArena *index_arena;
    FreyaNameIndex decl_indexes[DECL_KIND_COUNT];
    size_t decl_indexed_counts[DECL_KIND_COUNT];
    const void *decl_indexed_items[DECL_KIND_COUNT];
    FreyaNameIndex import_index;
    size_t import_indexed_count;
    const void *import_indexed_items;
    FreyaNameIndex use_index;
    size_t *use_previous;
    size_t use_indexed_count;
    const void *use_indexed_items;
    int visiting;
    /* Defining package root: the build.frey tree directory,
       the dependency package directory, "std", or the entry
       project directory. PUBLIC access stays inside it;
       EXPORT crosses it. */
    const char *package_root;
    /* Loaded from the std crate: its functions may call the
       hidden std.* primitives behind the public wrappers. */
    int is_stdlib;
} Module;

/* One freya.lock line, copied into the arena. verified is
   set once the FreyaPackages store entry has hashed to
   the pinned hash in this load, so a package imported
   through several modules is hashed once, not per import. */
typedef struct {
    const char *name;
    const char *version;
    const char *source;
    const char *hash;
    int verified;
} LockEntry;

/* One dependency declaration read literally from a
   deps.frey manifest: the declaring directory, the crate
   name, its kind ("path", "git", or "registry"), and the
   path for a path dependency. */
typedef struct {
    const char *dir;
    const char *name;
    const char *kind;
    const char *path;
} DepDecl;

typedef struct {
    FreyaArena *arena;
    FreyaDiagList *diags;
    FreyaVec modules; /* Module */
    FreyaVec stack;   /* size_t module indices on the import path */
    FreyaVec graphs;  /* CrateGraph*, parsed build.frey trees */
    int failed;
    /* Consumer project directory: the nearest ancestor of
       the entry holding deps.frey or freya.lock, or NULL.
       Its lockfile pins every dependency version the load
       may resolve into the FreyaPackages store. */
    const char *project_dir;
    FreyaVec lock_entries; /* LockEntry */
    int lock_malformed;
    FreyaVec dep_dirs;  /* const char*, deps.frey dirs read */
    FreyaVec dep_decls; /* DepDecl */
    /* Entry source supplied in memory (the REPL), or NULL to read
       the entry file. Imports still resolve from disk through
       the declared tree above the entry name's directory. */
    const char *entry_source;
    size_t entry_source_length;
    /* Normalized entry path: the in-memory entry source
       belongs to this file, which may be any one file of a
       multi-file entry module, not necessarily the first. */
    const char *entry_path;
    /* Import restriction for sandboxed analysis, or NULL
       for the ordinary load. See FreyaLoadPolicy. */
    const FreyaLoadPolicy *policy;
    /* Copied from the policy: the entry load may import
       the internal build-executor std modules. */
    /* Source overlay over disk, or NULL. See
       FreyaSourceOverlay in freya/loader.h. */
    const FreyaSourceOverlay *overlay;
    /* Module analysis cache, or NULL for an ordinary load.
       See FreyaModuleCache in freya/loader.h. */
    FreyaModuleCache *cache;
    /* Load info sink, or NULL. Filled on a successful load. */
    FreyaLoadInfo *info_out;
    /* Retained clean parse of the entry source, or NULL.
       See FreyaEntryParse in freya/loader.h. */
    const FreyaEntryParse *entry_parse;
} Loader;

typedef struct {
    const char *primary;   /* .frey file, or the typed file alone */
    const char *companion; /* .typed.frey beside primary, or NULL */
} ModuleFiles;

/* One node of the module tree declared in build.frey: its
   crate-qualified path, the module file bases (extension
   stripped) relative to build.frey, and whether modules
   outside the crate may import it. Several files form one
   module: their declarations merge and private names are
   module-private across the files. A crate root declares
   exactly one file. */
typedef struct {
    const char *path;
    FreyaVec file_bases; /* const char* */
    int is_pub;
    FreyaSpan span;
} ModuleDecl;

/* A parsed build.frey module tree: the declarations
   governing every module under its directory until a nearer
   build.frey. failed marks a tree whose diagnostics were
   already emitted. */
typedef struct {
    const char *build_path;
    const char *dir;
    FreyaVec modules; /* ModuleDecl */
    int failed;
} CrateGraph;

typedef struct {
    Loader *loader;
    Module *module;
    const FreyaVec *type_params;
    const FreyaVec *extra_type_params;
    FreyaVec locals; /* const char* */
    /* Live count per local name, kept in step with locals
       pushes and truncations: is-local was a linear scan
       per name reference, quadratic in a function with
       tens of thousands of locals. */
    FreyaNameIndex local_counts;
    /* Type-parameter name sets, rebuilt when the parameter
       list they cache changes. */
    FreyaNameIndex param_index;
    const FreyaVec *param_indexed;
    size_t param_indexed_count;
    FreyaNameIndex extra_param_index;
    const FreyaVec *extra_param_indexed;
    size_t extra_param_indexed_count;
} Rewrite;

typedef struct {
    DeclKind kind;
    const Module *module;
    const char *name;
    int is_pub;
} ResolvedDecl;

/* Diagnostics and path resolution (loader_path.c). */
void freya_loader_diag(Loader *loader, const char *file,
                       FreyaSpan span, FreyaDiagCode code,
                       const char *message);
void freya_loader_diag_module_dot(Loader *loader, const char *file,
                                  FreyaSpan span, const char *alias,
                                  const char *name);
/* A module member that cannot be used: exists_but_private
   selects E0701 (declare it public) over E0903 (no such
   declaration; check the spelling). The two were conflated
   as E0701 "module member is unknown" with declare-public
   help, which sends the user to edit a declaration that
   does not exist. kind is the declaration kind word the
   message names ("FUNCTION", "TYPE", ...). */
void freya_loader_diag_module_member(Loader *loader,
                                     const char *file,
                                     FreyaSpan span,
                                     const char *alias,
                                     const char *kind,
                                     const char *member,
                                     int exists_but_private);
char *freya_loader_read_file(const char *path, size_t *length);
/* Reads one module file through the overlay when it has the
   path, else from disk. Malloc'd, NUL-terminated, or NULL. */
char *freya_loader_read_source(Loader *loader, const char *path,
                               size_t *length);
int freya_loader_source_exists(Loader *loader, const char *path);
/* Whether path opens for reading on disk (no overlay). */
int freya_loader_file_exists(const char *path);
char *freya_loader_arena_join(Loader *loader, const char *first,
                                    size_t first_length, char separator,
                                    const char *second,
                                    size_t second_length);
const char *freya_loader_normalize_path(Loader *loader,
                                        const char *path);
const char *freya_loader_join_path(Loader *loader, const char *base,
                                   const char *path);
int freya_loader_probe_module(Loader *loader, const char *base,
                              ModuleFiles *files);
const char *freya_loader_import_base(Loader *loader,
                                     const char *path);
/* What a std search found, for the not-found diagnostic
   and for doctor. existing_root is the first probed root
   that exists as a directory (NULL when no std tree is
   installed where the search looked: a broken install,
   not a typo). searched_note is the redacted root list as
   a note block, one root per line. suggestion is the
   closest module name in existing_root, or NULL.
   explicit_env is set when FREYA_STD names a non-empty
   value: that value is then the only root searched, so
   an invalid explicit root fails instead of silently
   falling back to the installed library. Its display
   form is the value as written with control characters
   replaced, so a hostile value cannot forge diagnostic
   lines; explicit_root_is_directory says whether it
   names a directory at all. */
typedef struct {
    const char *existing_root;
    const char *existing_root_display;
    const char *searched_note;
    const char *suggestion;
    const char *explicit_root_display;
    size_t searched_count;
    int explicit_env;
    int explicit_root_is_directory;
} FreyaStdSearch;
int freya_loader_resolve_std_path(Loader *loader, const char *rest,
                                  ModuleFiles *files,
                                  FreyaStdSearch *search_out);
/* Sentence naming the FREYA_STD state ("", or that it is
   unset / empty-and-treated-as-unset). */
const char *freya_loader_std_env_note(void);
int freya_loader_is_absolute_import(const char *path);
const char *freya_loader_unique_qualifier(Loader *loader,
                                          const char *hint);
const char *freya_loader_find_last_separator(const char *text);

/* Crate graph resolution (loader_crate.c). */
void freya_loader_init_packages(Loader *loader,
                                const char *entry_path);
const char *freya_loader_entry_package_root(
    Loader *loader, const char *entry_path);
int freya_loader_entry_module_files(
    Loader *loader, const char *entry_path,
    const char ***paths_out, size_t *path_count_out,
    const char ***companions_out, size_t *companion_count_out,
    const char **qualifier_out);
int freya_loader_load_crate_import(Loader *loader,
                                   const char *importer_path,
                                   const FreyaImport *import,
                                   size_t *target_out);
/* Whether parent::item names a declared submodule, probed
   without loading or diagnosing. */
int freya_loader_submodule_declared(Loader *loader,
                                    const char *parent_path,
                                    const char *item_name);

/* Module loading (loader.c). */
int freya_loader_load_module(Loader *loader, const char *path,
                             const char *companion_path,
                             const char *qualifier_hint,
                             FreyaSpan import_span,
                             const char *importer_path, int is_stdlib,
                             const char *package_root,
                             size_t *index_out);
/* Loads one module from several files: paths are the module
   files in declaration order, companions their typed
   companions. Declarations merge into one module; a name
   defined in two files is an error naming both. */
int freya_loader_load_module_files(
    Loader *loader, const char *const *paths, size_t path_count,
    const char *const *companions, size_t companion_count,
    const char *qualifier_hint, FreyaSpan import_span,
    const char *importer_path, int is_stdlib,
    const char *package_root, size_t *index_out);

/* Module analysis cache (loader_cache.c) and the pristine
   program deep copy it stores and serves (loader_copy.c). */
uint64_t freya_loader_content_hash(const char *source,
                                   size_t length);
int freya_module_cache_lookup(FreyaModuleCache *cache,
                              FreyaArena *arena,
                              const char *path,
                              const char *source, size_t length,
                              uint64_t hash,
                              FreyaProgram *program_out);
void freya_module_cache_store(FreyaModuleCache *cache,
                              const char *path,
                              const char *source, size_t length,
                              uint64_t hash,
                              const FreyaProgram *program);
FreyaProgram freya_loader_copy_program(
    FreyaArena *arena, const FreyaProgram *src);
/* Records one entry parse reuse in the cache statistics.
   A NULL cache records nothing. */
void freya_module_cache_note_entry_reuse(
    FreyaModuleCache *cache);

/* Declaration resolution and rewriting (loader_rewrite.c). */
const char *freya_loader_qualified_name(Loader *loader,
                                        const Module *module,
                                        const char *name);
int freya_loader_has_any_own_decl(const Module *module,
                                  const char *name,
                                  const DeclKind *kinds,
                                  size_t count);
const Module *freya_loader_find_import_in(Loader *loader,
                                          const Module *module,
                                          const char *alias);
ResolvedDecl freya_loader_resolve_decl(Loader *loader,
                                       const Module *importer,
                                       const Module *module,
                                       const char *name, int external,
                                       int depth);
void freya_loader_invalidate_decl_indexes(Module *module);
void freya_loader_rewrite_type(Rewrite *rewrite, FreyaType *type);
void freya_loader_rewrite_trait_ref(Rewrite *rewrite,
                                    const char **name,
                                    const char **module_alias);
void freya_loader_rewrite_bounds(Rewrite *rewrite, FreyaVec *params);
void freya_loader_rewrite_expr(Rewrite *rewrite, FreyaExpr *expr);
void freya_loader_rewrite_function_body(Rewrite *rewrite,
                                        FreyaFunction *function);
/* Resolves custom annotation names on every declaration of a
   module to internal qualified names; builtins and unknown
   names are left for the checker to judge. */
void freya_loader_rewrite_program_annotations(Loader *loader,
                                              Module *module);

#endif
