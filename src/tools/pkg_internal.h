#ifndef FREYA_TOOLS_PKG_INTERNAL_H
#define FREYA_TOOLS_PKG_INTERNAL_H

#include <stdio.h>

#include "freya/deps_file.h"

/* Package manager internals, split by responsibility:
     pkg.c         project scaffolding, pkg add, dispatch
     pkg_resolve.c manifest loading, version resolution,
                   transitive vendoring, the lockfile
     pkg_fs.c      the filesystem primitives both use */

/* pkg_fs.c */
char *freya_pkg_read_file(const char *path);
int freya_pkg_write_file(const char *path, const char *text);
int freya_pkg_make_dir(const char *path);
int freya_pkg_file_exists(const char *path);
int freya_pkg_directory_exists(const char *path);
int freya_pkg_path_is_link(const char *path);
int freya_pkg_require_build_file(FILE *err);
int freya_pkg_require_deps_file(FILE *err);
/* Runs argv with no shell, output discarded. A manifest
   value is an argument, never shell syntax. */
int freya_pkg_run_quiet_argv(char *const argv[]);
int freya_pkg_copy_tree(const char *from, const char *to);
int freya_pkg_remove_tree(const char *path);

/* pkg_resolve.c */
int freya_pkg_load_manifest(FILE *err, const char *path,
                            FreyaDepsManifest *manifest);
int freya_pkg_install(FILE *out, FILE *err);

#endif
