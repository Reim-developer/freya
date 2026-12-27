#ifndef FREYA_CORE_UTIL_H
#define FREYA_CORE_UTIL_H

#include <stddef.h>

#include "core/hex.h"

/* Small shared utilities that used to be copied per subsystem
   with drifting contracts. Each function states its failure
   channel here; callers that need a different one wrap it
   and say so, instead of forking the implementation. */

/* Joins two path pieces with exactly one '/' separator: an
   empty left piece adds no separator, a left piece already
   ending in '/' or '\\' gains none, and ".." or a root is
   passed through untouched (this is spelling, not
   normalization). Returns a malloc'd string, or NULL on
   allocation failure. */
char *freya_join_path(const char *left, const char *right);

/* Path identity for package roots: '/' and '\\' spell the
   same separator, a trailing separator is ignored, and on
   Windows ASCII case does not distinguish paths. The same
   directory reached through a temp path, a build graph,
   and an entry path must compare equal on every platform. */
int freya_path_equal(const char *left, const char *right);
int freya_path_has_prefix(const char *path, const char *prefix);

/* Reads a whole file as bytes with a NUL terminator after
   length_out bytes. Returns NULL when the file cannot be
   opened, a read fails, or allocation fails; the caller
   cannot tell those apart and must not need to. The
   fatal-oom form is for callers whose error channel has no
   room for allocation failure: open and read failures
   still return NULL, allocation failure exits through
   freya_oom. */
char *freya_read_whole_file(const char *path, size_t *length_out);
char *freya_read_whole_file_fatal_oom(const char *path,
                                      size_t *length_out);

/* Three different existence questions, kept distinct
   because callers rely on the difference: path_exists is
   any stat success (file, directory, link target),
   file_is_regular requires a regular file, and
   file_is_readable requires fopen to succeed (a directory
   passes on POSIX, an unreadable regular file does not). */
int freya_path_exists(const char *path);
int freya_file_is_regular(const char *path);
int freya_file_is_readable(const char *path);


/* Decodes percent escapes in value[0..length): a valid
   nonzero %XX hex escape decodes to that byte, anything
   else (invalid hex, "%00", a trailing '%') stays literal,
   so a corrupt field names a wrong path visibly instead of
   truncating at an inserted NUL. Returns a malloc'd
   NUL-terminated string, or NULL on allocation failure.
   Encoders stay with their formats. */
char *freya_percent_decode(const char *value, size_t length);

/* Byte-wise Levenshtein edit distance between a[0..a_length)
   and the NUL-terminated b, bounded by limit: the exact
   distance when it is below limit, or limit when it is not.
   Bytes are compared as bytes, never decoded, so a multibyte
   UTF-8 character costs one edit per differing byte. A name
   past 127 bytes on either side is never within reach and
   returns limit; limit 0 returns 1. Callers that only ask
   whether a candidate beats the best distance so far (the
   did-you-mean searches in the CLI, the checker, and the
   loader) pass that best distance as limit, so the search
   prunes on length difference, strips the common prefix and
   suffix (exact for Levenshtein distance), and runs the DP
   only inside the diagonal band a below-limit alignment can
   occupy. */
size_t freya_edit_distance_below(const char *a, size_t a_length,
                                 const char *b, size_t limit);

#endif
