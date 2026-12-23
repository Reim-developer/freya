#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/* Standalone corpus driver for the fuzz harnesses, used in every
   build except --config=fuzz (where libFuzzer provides main).
   Each argument is a file whose bytes are fed to the fuzzer entry
   point once, so the checked-in corpus can be replayed as a
   regression check on any compiler:
       bazel-bin/fuzz_frontend fuzz/corpus/<file>.frey */
extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data,
                                      size_t size);

int main(int argc, char **argv) {
    int i;
    if (argc < 2) {
        fprintf(stderr, "usage: fuzz harness <file>...\n");
        return 2;
    }
    for (i = 1; i < argc; i++) {
        FILE *file = fopen(argv[i], "rb");
        uint8_t *data = NULL;
        size_t size = 0;
        size_t capacity = 0;
        if (file == NULL) {
            fprintf(stderr, "fuzz harness: cannot read '%s'\n",
                    argv[i]);
            return 1;
        }
        for (;;) {
            size_t read_count;
            if (size == capacity) {
                capacity = capacity == 0 ? 8192 : capacity * 2;
                data = (uint8_t *)realloc(data, capacity);
                if (data == NULL) {
                    fclose(file);
                    fprintf(stderr, "fuzz harness: out of memory\n");
                    return 1;
                }
            }
            read_count = fread(data + size, 1, capacity - size, file);
            size += read_count;
            if (read_count == 0) {
                break;
            }
        }
        fclose(file);
        LLVMFuzzerTestOneInput(data, size);
        free(data);
    }
    return 0;
}
