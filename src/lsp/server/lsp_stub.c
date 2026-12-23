#include "freya/tools.h"

/* The language server is C++20. The tier-2 armv7 and
   riscv64 cross toolchains are C-only (the CI images install
   gcc-<triple> without a C++ compiler or libstdc++ headers),
   so those builds carry this explicit stub instead of
   failing to compile. Every other platform, including the
   musl and FreeBSD tier-2 builds, runs the real server.
   Installing g++-<triple> in CI and adding the libstdc++
   include directories to toolchains/cross.bzl removes the
   need for this file. */
int freya_lsp_command(FILE *in, FILE *out, FILE *err) {
    (void)in;
    (void)out;
    fprintf(err,
            "freya: error[E1105]: the language server is not available in "
            "this build (no C++ compiler for this target)\n");
    return 2;
}
