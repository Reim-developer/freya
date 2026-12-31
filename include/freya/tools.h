#ifndef FREYA_TOOLS_H
#define FREYA_TOOLS_H

#include <stddef.h>
#include <stdio.h>

#include "freya/core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Developer tools behind the freya fmt, freya repl, and freya debug
   commands. Each entry point is explicit about its streams and
   returns a process exit status: 0 on success, 1 on a program or
   formatting error, 2 on a usage or file error. */

/* Formats Freya source into the canonical layout: tab indentation
   by block depth, one statement per logical line as written,
   canonical spacing between tokens, comments preserved in place,
   blank lines collapsed to one, and a final newline. The result
   is idempotent: formatting formatted source returns it unchanged.
   Returns a malloc'd string the caller frees, or NULL with
   diagnostics appended when the source does not lex or parse.
   Type errors do not refuse formatting: parsing is the gate,
   not checking, as with rustfmt. */
char *freya_format_source(FreyaArena *arena, const char *source,
                          size_t length, FreyaDiagList *diags);

/* freya fmt [--check] <file.frey> [file.frey ...]: without --check
   each file is rewritten in place when its formatting differs;
   with --check nothing is written and the status is 1 when any
   file is not formatted, naming each such file on out. A file
   that does not parse is refused with its diagnostics and
   status 1, and is never rewritten. */
int freya_fmt_command(int argc, char **argv, FILE *out, FILE *err);

/* freya pkg <add|install>: manifest deps.frey, lockfile
   freya.lock, dependencies installed into the
   FreyaPackages store. The removed init subcommand is
   diagnosed with the freya new migration. */
int freya_pkg_command(int argc, char **argv, FILE *out, FILE *err);

/* freya new [name]: scaffold the standard project
   (deps.frey, build.frey, src/main.frey) in the current
   directory as package "app", or in ./<name>. */
int freya_new_command(int argc, char **argv, FILE *out, FILE *err);

/* freya doctor: print this install's resolved paths
   (standard library root, package store, registry, and
   the freya-lsp binary beside this executable) and
   report ready, or name the fix when the standard
   library cannot be found, including an invalid
   explicit FREYA_STD. */
int freya_doctor_command(int argc, char **argv, FILE *out,
                         FILE *err);

/* freya lsp: the FreyaLSP language server over stdio
   (src/lsp/, C++20). Returns 0 after a shutdown request,
   1 on a protocol error or an exit without shutdown. */
int freya_lsp_command(FILE *in, FILE *out, FILE *err);

/* freya lint/doc commands. doc parses its file first and
   refuses a syntactically invalid one with diagnostics and
   status 1, emitting no page. */
int freya_lint_command(int argc, char **argv, FILE *out, FILE *err);
int freya_doc_command(int argc, char **argv, FILE *out, FILE *err);

/* freya repl: an interactive session reading Freya from in and
   writing results to out. Declarations and bindings persist
   across inputs; a bare expression prints its value. Multiline
   blocks continue until their end. Prompts are printed only when
   in is a terminal. */
int freya_repl_command(FILE *in, FILE *out, FILE *err);

/* freya debug <file.frey>: runs the program on the bytecode VM
   (the JIT is disabled, so every line is observable) under a
   pdb-style command loop read from in: break, step, next,
   continue, locals, print, quit. */
int freya_debug_command(const char *path, FILE *in, FILE *out,
                        FILE *err);

#ifdef __cplusplus
}
#endif

#endif
