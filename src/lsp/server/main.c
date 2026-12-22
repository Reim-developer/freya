#include <stdio.h>
#include <string.h>

#include "freya/tools.h"

/* freya-lsp: the Freya language server as its own binary,
   the way clangd and rust-analyzer ship. `freya lsp` runs
   the same server in-process. The only mode is stdio, which
   is explicit: there is no socket mode to misconfigure.
   This entry point is C so the binary also builds for the
   tier-2 cross targets whose toolchain has no C++ compiler;
   there it reports the server as unavailable. */
int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        fprintf(stdout, "freya-lsp\n");
        return 0;
    }
    if (argc == 1 ||
        (argc == 2 && strcmp(argv[1], "--stdio") == 0)) {
        return freya_lsp_command(stdin, stdout, stderr);
    }
    fprintf(stderr, "usage: freya-lsp [--stdio] [--version]\n");
    return 2;
}
