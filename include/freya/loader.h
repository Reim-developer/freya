#ifndef FREYA_LOADER_H
#define FREYA_LOADER_H

#include "freya/core.h"
#include "freya/ast.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Loads an entry .frey file and its transitive imports into one
   merged program. An import names a crate and a module in its
   declared tree (FROM core::net IMPORT http, FROM std
   IMPORT strings, FROM std::strings IMPORT capitalize):
   the tree is declared in the nearest build.frey, std is the
   builtin crate resolved through the standard library
   directory (a non-empty $FREYA_STD alone, else the
   executable directory layouts, then ./std; see
   docs/stdlib/index.md), and nothing resolves
   relative to the importing file. Declarations are private by
   default; only public declarations are visible through a module
   qualifier. Each file is loaded once, however many import paths
   reach it. Import cycles are an error.
   Returns 0 on success, 1 on a program error (diagnostics appended),
   and 2 when the entry file cannot be read. */
int freya_load_program(FreyaArena *arena, const char *entry_path,
                       FreyaProgram *program_out, FreyaDiagList *diags);

/* The same load with the entry module's source supplied in memory
   under a display name (the REPL session). Imports resolve from
   disk exactly as for a file entry, through the declared tree
   above the name's directory. Returns 0 or 1; there is no
   unreadable entry file. */
int freya_load_program_source(FreyaArena *arena, const char *name,
                              const char *source, size_t length,
                              FreyaProgram *program_out,
                              FreyaDiagList *diags);

/* Source overlay: a virtual filesystem layer over the disk,
   after rust-analyzer's VFS. The callback is consulted for
   every module file the loader probes or reads, by its
   normalized path; returning non-NULL supplies that file's
   current text (an editor's unsaved buffer) and returning
   NULL falls through to disk. The returned text is copied
   before the callback returns control, so it may point into
   caller-owned storage. A language server passes its open
   buffers here so checking an importer sees the same text
   the editor shows, never a stale file on disk. */
typedef const char *(*FreyaSourceOverlayFn)(void *context,
                                            const char *path,
                                            size_t *length_out);

typedef struct {
    FreyaSourceOverlayFn read;
    void *context;
} FreyaSourceOverlay;

/* freya_load_program_source with an overlay for imports.
   A NULL overlay, or one with a NULL read, is the ordinary
   disk load. */
int freya_load_program_source_overlay(
    FreyaArena *arena, const char *name, const char *source,
    size_t length, const FreyaSourceOverlay *overlay,
    FreyaProgram *program_out, FreyaDiagList *diags);

/* Module analysis cache for long-lived analysis processes
   (the language server): parsed imported modules and the
   record of modules whose bodies already checked clean,
   keyed by canonical path and content hash. A cache hit
   deep-copies the pristine parse into the load arena, so
   name rewriting and checking mutate the copy exactly as
   they mutate a fresh parse and no cached
   node is ever shared with a load. Only files that lex and
   parse without diagnostics are cached; a file with parse
   diagnostics is reparsed on every load, so its diagnostics
   are always the fresh ones. The entry file is never
   cached: it is the file being edited. Content is compared
   byte for byte on a hit, so a hash collision cannot serve
   a stale parse, and any edit -- on disk or in an overlay
   buffer -- changes the content and misses. The cache is
   thread-safe and bounded; the least recently used parses
   are evicted past the bound. One cache serves one
   analysis process; loads without a cache behave exactly
   as they always have. */
typedef struct FreyaModuleCache FreyaModuleCache;

FreyaModuleCache *freya_module_cache_new(void);
void freya_module_cache_free(FreyaModuleCache *cache);

typedef struct {
    size_t parse_hits;
    size_t parse_misses;
    size_t entries;
    size_t checked_entries;
    /* Checked loads that reused a supplied entry parse
       instead of lexing and parsing the entry file again.
       The work bound a language server edit is held to:
       one reuse per checked load of a clean entry. */
    size_t entry_parse_reuses;
} FreyaModuleCacheStats;

void freya_module_cache_stats(const FreyaModuleCache *cache,
                              FreyaModuleCacheStats *stats_out);

/* One file of a loaded program: its canonical path, the
   hash of the exact content the loader read (overlay text
   when an overlay supplied it), a fingerprint of the
   transitive import closure of its module -- every file
   content, package root, and stdlib stamp its bodies were
   resolved against -- and whether it belongs to the entry
   module. The strings live in the load arena. */
typedef struct {
    const char *path;
    uint64_t content_hash;
    uint64_t closure_hash;
    int in_entry_module;
} FreyaLoadedFile;

typedef struct {
    FreyaVec files; /* FreyaLoadedFile */
} FreyaLoadInfo;

/* freya_load_program_source_overlay with a module cache.
   info_out may be NULL; when given, it receives one
   FreyaLoadedFile per file the load read, in load order.
   A NULL cache is the ordinary uncached load, still
   filling info_out. */
int freya_load_program_source_overlay_cached(
    FreyaArena *arena, const char *name, const char *source,
    size_t length, const FreyaSourceOverlay *overlay,
    FreyaModuleCache *cache, FreyaProgram *program_out,
    FreyaDiagList *diags, FreyaLoadInfo *info_out);

/* A clean parse of the entry source, retained by the
   caller: the language server's syntax snapshot of the
   exact text being checked. program is the pristine parse
   of source[0..length), produced with no diagnostics; the
   loader deep-copies it into the load arena in place of
   lexing and parsing the entry file a second time, and
   never mutates or retains the supplied tree. The source
   is compared byte for byte against the entry source of
   the load, so a parse retained from a previous version
   of the file is refused and the entry is parsed fresh:
   reuse can never check a stale tree. A caller whose
   entry parse produced diagnostics supplies no entry
   parse at all, and the ordinary load reports them. */
typedef struct {
    const FreyaProgram *program;
    const char *source;
    size_t length;
} FreyaEntryParse;

/* freya_load_program_source_overlay_cached with a retained
   entry parse. entry_parse may be NULL, which is the
   ordinary cached load. */
int freya_load_program_source_overlay_cached_with_entry_parse(
    FreyaArena *arena, const char *name, const char *source,
    size_t length, const FreyaSourceOverlay *overlay,
    FreyaModuleCache *cache, const FreyaEntryParse *entry_parse,
    FreyaProgram *program_out, FreyaDiagList *diags,
    FreyaLoadInfo *info_out);

/* Checked-body record: after a load and a checker run in
   which a non-entry file produced no diagnostics, the
   caller records it; on a later load whose file content
   and import closure fingerprint match, the caller may set
   body_checked on that file's functions and methods before
   checking, because the bodies resolve only against the
   recorded closure and were clean against it. Declaration
   validation still runs over every declaration on every
   load, so a duplicate, privacy, or coherence diagnostic
   involving the entry module is never skipped. The
   options key separates checker configurations: record and
   query with the same key for the same check options. */
int freya_module_cache_body_checked(
    const FreyaModuleCache *cache, const FreyaLoadedFile *file,
    uint64_t options_key);
void freya_module_cache_record_checked(
    FreyaModuleCache *cache, const FreyaLoadedFile *file,
    uint64_t options_key);

/* Import restriction for sandboxed analysis (build.frey,
   deps.frey): the entry module may import only
   allowed_std_module (a crate-qualified path such as
   "std::build" or "std::deps"), and every other module
   may import nothing. The check runs at import resolution,
   before the imported file is read, so a denied import
   never touches the filesystem beyond the entry file and
   the one allowed module. A NULL policy is the ordinary
   unrestricted load. */
typedef struct {
    /* When non-NULL, sandboxed analysis: the entry module
       may import only this std module. NULL is the ordinary
       unrestricted load. */
    const char *allowed_std_module;
    /* Declaration file kind for diagnostics ("build" or
       "deps"); NULL reads as "build". */
    const char *file_kind;
} FreyaLoadPolicy;

int freya_load_program_with_policy(FreyaArena *arena,
                                   const char *entry_path,
                                   const FreyaLoadPolicy *policy,
                                   FreyaProgram *program_out,
                                   FreyaDiagList *diags);

/* freya_load_program_source with a policy. */
int freya_load_program_source_with_policy(
    FreyaArena *arena, const char *name, const char *source,
    size_t length, const FreyaLoadPolicy *policy,
    FreyaProgram *program_out, FreyaDiagList *diags);

/* Probes this executable's own standard library resolution
   (the same search an import of std::fs runs) without
   loading a program: freya doctor uses it so a std-less
   install fails doctor instead of reporting ready. Returns 1 and copies the resolved std root into
   root_out when the sentinel module resolves; returns 0
   and, when searched_out is non-NULL, stores how many
   roots were searched. */
int freya_std_library_probe(char *root_out, size_t root_capacity,
                            size_t *searched_out);

/* The probe with its reasoning, for doctor's report.
   explicit_env is set when FREYA_STD names a non-empty
   value: that value was then the only root searched, so
   a miss is an invalid explicit override, never a
   fallback to the installed library. root holds the
   resolved std root display when found, the FREYA_STD
   value as written (control characters replaced) when
   explicit_env and not found, and "" otherwise. */
typedef struct {
    int found;
    int explicit_env;
    int explicit_root_is_directory;
    size_t searched_count;
    char root[4096];
} FreyaStdProbe;

int freya_std_library_probe_ex(FreyaStdProbe *probe_out);

/* Writes the directory containing the running executable
   into out. Returns 1 on success, 0 when the platform
   cannot report it or the path does not fit. Doctor uses
   it to name the freya-lsp binary beside this executable,
   the install layout every shipped shape carries. */
int freya_executable_directory(char *out, size_t capacity);

#ifdef __cplusplus
}
#endif

#endif
