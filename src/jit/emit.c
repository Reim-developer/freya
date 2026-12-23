#include "jit/emit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void ensure(FreyaEmitBuffer *buffer, size_t extra) {
    if (extra > SIZE_MAX - buffer->count) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
    if (buffer->count + extra > buffer->capacity) {
        size_t capacity = buffer->capacity == 0 ? 256 : buffer->capacity;
        uint8_t *grown;
        while (capacity < buffer->count + extra) {
            if (capacity > SIZE_MAX / 2) {
                capacity = buffer->count + extra;
                break;
            }
            capacity *= 2;
        }
        grown = (uint8_t *)realloc(buffer->bytes, capacity);
        if (grown == NULL) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
            exit(2);
        }
        buffer->bytes = grown;
        buffer->capacity = capacity;
    }
}

void freya_emit_init(FreyaEmitBuffer *buffer) {
    buffer->bytes = NULL;
    buffer->count = 0;
    buffer->capacity = 0;
}

void freya_emit_free(FreyaEmitBuffer *buffer) {
    free(buffer->bytes);
    freya_emit_init(buffer);
}

void freya_emit_byte(FreyaEmitBuffer *buffer, uint8_t byte) {
    ensure(buffer, 1);
    buffer->bytes[buffer->count++] = byte;
}

void freya_emit_bytes(FreyaEmitBuffer *buffer, const uint8_t *bytes,
                      size_t count) {
    ensure(buffer, count);
    memcpy(buffer->bytes + buffer->count, bytes, count);
    buffer->count += count;
}

/* Little-endian encoding by shifts, not memcpy: the byte order
   is part of the format and must not follow the host. */
void freya_emit_u32(FreyaEmitBuffer *buffer, uint32_t value) {
    int i;
    for (i = 0; i < 4; i++) {
        freya_emit_byte(buffer, (uint8_t)(value >> (i * 8)));
    }
}

void freya_emit_u64(FreyaEmitBuffer *buffer, uint64_t value) {
    int i;
    for (i = 0; i < 8; i++) {
        freya_emit_byte(buffer, (uint8_t)(value >> (i * 8)));
    }
}

void freya_emit_patch_rel32(FreyaEmitBuffer *buffer, size_t pos,
                            size_t target) {
    int64_t relative = (int64_t)target - (int64_t)(pos + 4);
    uint32_t encoded = (uint32_t)(int32_t)relative;
    int i;
    for (i = 0; i < 4; i++) {
        buffer->bytes[pos + (size_t)i] =
            (uint8_t)(encoded >> (i * 8));
    }
}
