#ifndef FREYA_JIT_EMIT_H
#define FREYA_JIT_EMIT_H

#include <stddef.h>
#include <stdint.h>

/* Growable native-code buffer for the baseline JIT emitter. */
typedef struct {
    uint8_t *bytes;
    size_t count;
    size_t capacity;
} FreyaEmitBuffer;

void freya_emit_init(FreyaEmitBuffer *buffer);
void freya_emit_free(FreyaEmitBuffer *buffer);
void freya_emit_byte(FreyaEmitBuffer *buffer, uint8_t byte);
void freya_emit_bytes(FreyaEmitBuffer *buffer, const uint8_t *bytes,
                      size_t count);
void freya_emit_u32(FreyaEmitBuffer *buffer, uint32_t value);
void freya_emit_u64(FreyaEmitBuffer *buffer, uint64_t value);
/* Writes a signed 32-bit displacement at pos, relative to the end
   of the displacement field, targeting native offset target. */
void freya_emit_patch_rel32(FreyaEmitBuffer *buffer, size_t pos,
                            size_t target);

#endif
