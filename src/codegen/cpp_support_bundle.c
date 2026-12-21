#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zlib.h>

#include "freya/cpp_codegen.h"

#include "support_bundle_embed.h"

/* The bundled support archive, embedded at build time from
   the uninstrumented bundle target (see BUILD.bazel): the
   support engine plus mbedTLS, nghttp2, zlib, brotli, and
   LibTomCrypt at the pinned MODULE.bazel versions, for this
   platform and C runtime. The bytes are stored
   zlib-compressed and inflated here, with the exact archive
   length checked, so carrying the archive does not double
   the freya binary. `freya build --target cpp` writes the
   archive beside the generated file exactly when the
   program reaches std/crypto hashes, std/tcp, or std/https,
   so compiling the generated program is one documented
   command naming the sibling archive and platform libraries
   only - no distribution path to locate, and no system copy
   of a dependency to substitute. */

const char *freya_cpp_support_bundle_filename(void) {
#if defined(_WIN32)
    return "freya_cpp_support_bundle.lib";
#else
    return "libfreya_cpp_support_bundle.a";
#endif
}

size_t freya_cpp_support_bundle_length(void) {
    return (size_t)FREYA_SUPPORT_BUNDLE_LENGTH;
}

/* Inflates the embedded archive into destination, which
   must hold freya_cpp_support_bundle_length() bytes. The
   compressed chunks are first joined contiguously because
   zlib inflates one buffer; both lengths are checked
   exactly, so a corrupt embed fails instead of writing a
   truncated archive. */
static int inflate_bundle(unsigned char *destination) {
    unsigned long chunk;
    size_t compressed_length = 0;
    size_t offset = 0;
    unsigned char *compressed;
    uLongf inflated_length =
        (uLongf)freya_cpp_support_bundle_length();
    int status;
    for (chunk = 0; chunk < FREYA_SUPPORT_BUNDLE_CHUNK_COUNT;
         chunk++) {
        compressed_length +=
            (size_t)FREYA_SUPPORT_BUNDLE_CHUNK_LENGTHS[chunk];
    }
    compressed =
        (unsigned char *)malloc(compressed_length == 0
                                    ? 1
                                    : compressed_length);
    if (compressed == NULL) return 0;
    for (chunk = 0; chunk < FREYA_SUPPORT_BUNDLE_CHUNK_COUNT;
         chunk++) {
        size_t length =
            (size_t)FREYA_SUPPORT_BUNDLE_CHUNK_LENGTHS[chunk];
        memcpy(compressed + offset,
               FREYA_SUPPORT_BUNDLE_CHUNKS[chunk], length);
        offset += length;
    }
    status = uncompress(destination, &inflated_length,
                        compressed, (uLong)compressed_length);
    free(compressed);
    return status == Z_OK &&
           inflated_length ==
               (uLongf)freya_cpp_support_bundle_length();
}

int freya_cpp_support_bundle_copy(unsigned char *destination,
                                  size_t capacity) {
    if (destination == NULL ||
        capacity < freya_cpp_support_bundle_length()) {
        return 0;
    }
    return inflate_bundle(destination);
}

int freya_cpp_support_bundle_write(const char *path) {
    size_t length = freya_cpp_support_bundle_length();
    unsigned char *bytes =
        (unsigned char *)malloc(length == 0 ? 1 : length);
    FILE *file;
    int ok;
    if (bytes == NULL) return 0;
    if (!inflate_bundle(bytes)) {
        free(bytes);
        return 0;
    }
    file = fopen(path, "wb");
    if (file == NULL) {
        free(bytes);
        return 0;
    }
    ok = length == 0 || fwrite(bytes, 1, length, file) == length;
    free(bytes);
    return fclose(file) == 0 && ok;
}
