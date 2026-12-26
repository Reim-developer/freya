#define _POSIX_C_SOURCE 200809L
#include "freya/loader.h"
#include "freya/tools.h"

#include <stdlib.h>
#include <string.h>

/* freya doctor: check this install's standard library
   resolution. A std-less install fails doctor: reporting
   ready while every import of std::fs would fail is a
   false verdict. Freya programs run on the VM and JIT,
   so no external toolchain is probed. */

int freya_doctor_command(int argc, char **argv, FILE *out,
                         FILE *err) {
    char root[4096];
    size_t searched = 0;
    if (argc != 2) {
        fprintf(err,
                "freya doctor: error[E1902]: unexpected "
                "argument '%s'; 'doctor' takes no "
                "arguments\n",
                argc > 2 ? argv[2] : "");
        fprintf(err, "usage: freya doctor\n");
        return 2;
    }
    if (freya_std_library_probe(root, sizeof root,
                                &searched)) {
        fprintf(out, "standard library: ok (%s)\n", root);
        fprintf(out, "doctor: ready\n");
        return 0;
    }
    fprintf(out,
            "standard library: not found (searched "
            "%zu roots); reinstall Freya or set "
            "FREYA_STD to the directory containing "
            "the standard library modules\n",
            searched);
    fprintf(out, "doctor: 1 required check(s) failed\n");
    return 1;
}
