#ifndef FREYA_TESTING_RUNNER_H
#define FREYA_TESTING_RUNNER_H

#include <stddef.h>

typedef struct {
    const char *filter; /* substring of "path::name", or NULL */
    int list_only;
    int nocapture; /* test stdout goes straight to stdout */
    int jit_enabled;
} FreyaTestOptions;

/* Runs the freya test command. Paths name .frey files (tested
   whatever their name) or directories (searched recursively for
   *_test.frey files, hidden directories skipped); with no paths
   the current directory is searched. Files run in sorted path
   order, tests in declaration order, each test isolated in a
   fresh VM with its stdout captured and shown only on failure.
   Returns 0 when every selected test passes, 1 on any failure,
   file error, or empty selection, and 2 on a usage or discovery
   error. */
int freya_test_command(const char *const *paths, size_t path_count,
                       FreyaTestOptions options);

#endif
