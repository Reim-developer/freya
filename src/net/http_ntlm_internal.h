#ifndef FREYA_NET_HTTP_NTLM_INTERNAL_H
#define FREYA_NET_HTTP_NTLM_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

/* NTLMv2 internals, split by responsibility:
     http_ntlm.c       Type 1 / Type 3 message construction
                       and the handshake values
     http_ntlm_codec.c the wire codec both messages use:
                       little-endian fields, security
                       buffers, strict base64, UTF-16LE
                       transcoding, HMAC-MD5 */

#define NTLM_FLAG_UNICODE 0x00000001u
#define NTLM_FLAG_REQUEST_TARGET 0x00000004u
#define NTLM_FLAG_NTLM 0x00000200u
#define NTLM_FLAG_ALWAYS_SIGN 0x00008000u
#define NTLM_FLAG_EXTENDED_SESSION_SECURITY 0x00080000u
#define NTLM_FLAG_TARGET_INFO 0x00800000u
#define NTLM_FLAG_VERSION 0x02000000u
#define NTLM_FLAG_128 0x20000000u
#define NTLM_FLAG_56 0x80000000u
#define NTLM_CLIENT_FLAGS                                              \
    (NTLM_FLAG_UNICODE | NTLM_FLAG_REQUEST_TARGET | NTLM_FLAG_NTLM |   \
     NTLM_FLAG_ALWAYS_SIGN | NTLM_FLAG_EXTENDED_SESSION_SECURITY |     \
     NTLM_FLAG_TARGET_INFO | NTLM_FLAG_VERSION | NTLM_FLAG_128 |       \
     NTLM_FLAG_56)

void freya_ntlm_put16(unsigned char *at, unsigned value);
void freya_ntlm_put32(unsigned char *at, uint32_t value);
unsigned freya_ntlm_get16(const unsigned char *at);
uint32_t freya_ntlm_get32(const unsigned char *at);
void freya_ntlm_put_secbuf(unsigned char *at, size_t length,
                           size_t offset);
int freya_ntlm_secbuf_range(const unsigned char *message,
                            size_t message_length,
                            size_t field_at,
                            const unsigned char **data_out,
                            size_t *length_out);
unsigned char *freya_ntlm_base64_decode(const char *text,
                                        size_t length,
                                        size_t *length_out);
unsigned char *freya_ntlm_utf8_to_utf16le(const char *text,
                                          size_t *length_out);
char *freya_ntlm_utf16le_to_utf8(const unsigned char *data,
                                 size_t length);
int freya_ntlm_hmac_md5(const unsigned char *key,
                        size_t key_length,
                        const unsigned char *data,
                        size_t data_length,
                        unsigned char out[16]);
char *freya_ntlm_auth_value(const unsigned char *message,
                            size_t length);

#endif
