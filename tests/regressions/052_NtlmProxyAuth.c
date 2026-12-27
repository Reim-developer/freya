#define _POSIX_C_SOURCE 200809L

#include "unity.h"
#include "../test_util.h"
#include "http_server.h"
#include "net/http_internal.h"

#include <stdio.h>
#include <string.h>

#include "mbedtls/md.h"
#include "tomcrypt.h"

/* Regression: an NTLM-only proxy was unusable, because NTLM
   needs MD4, which mbedTLS 3 removed, and hand-rolling it
   was not acceptable. libcurl answers NTLMv2 now, only
   under the explicit allow_ntlm_proxy_auth opt-in; MD4 for
   the independent verification below comes from LibTomCrypt
   through Bzlmod and HMAC-MD5 from mbedTLS. The fake proxy
   verifies the Type 3 response by recomputation (NT hash,
   NTOWFv2, NTProofStr, LMv2 response, and the MIC when the
   message carries one: libcurl's Type 3 has a 64-byte
   header with no version or MIC field) for a plain-proxy
   hop and a CONNECT hop, and checks that without the
   opt-in no NTLM leg is sent. */

static const unsigned char SERVER_CHALLENGE[8] = {
    0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef};

static void put16(unsigned char *at, unsigned value) {
    at[0] = (unsigned char)value;
    at[1] = (unsigned char)(value >> 8);
}

static void put32(unsigned char *at, unsigned value) {
    at[0] = (unsigned char)value;
    at[1] = (unsigned char)(value >> 8);
    at[2] = (unsigned char)(value >> 16);
    at[3] = (unsigned char)(value >> 24);
}

static unsigned get16(const unsigned char *at) {
    return (unsigned)at[0] | ((unsigned)at[1] << 8);
}

static unsigned get32(const unsigned char *at) {
    return (unsigned)at[0] | ((unsigned)at[1] << 8) |
           ((unsigned)at[2] << 16) | ((unsigned)at[3] << 24);
}

static size_t utf16le(const char *text, unsigned char *out) {
    size_t at = 0;
    size_t i;
    for (i = 0; text[i] != '\0'; i++) {
        out[at++] = (unsigned char)text[i];
        out[at++] = 0;
    }
    return at;
}

static int hmac_md5(const unsigned char *key, size_t key_length,
                    const unsigned char *data, size_t data_length,
                    unsigned char out[16]) {
    mbedtls_md_context_t ctx;
    int ok;
    mbedtls_md_init(&ctx);
    ok = mbedtls_md_setup(
             &ctx, mbedtls_md_info_from_type(MBEDTLS_MD_MD5),
             1) == 0 &&
         mbedtls_md_hmac_starts(&ctx, key, key_length) == 0 &&
         mbedtls_md_hmac_update(&ctx, data, data_length) == 0 &&
         mbedtls_md_hmac_finish(&ctx, out) == 0;
    mbedtls_md_free(&ctx);
    return ok;
}

static const char B64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
    "0123456789+/";

static void b64_encode(const unsigned char *data, size_t length,
                       char *out) {
    size_t at = 0;
    size_t i;
    for (i = 0; i < length; i += 3) {
        size_t remaining = length - i;
        unsigned triple = (unsigned)data[i] << 16;
        if (remaining > 1) {
            triple |= (unsigned)data[i + 1] << 8;
        }
        if (remaining > 2) {
            triple |= data[i + 2];
        }
        out[at++] = B64[(triple >> 18) & 63];
        out[at++] = B64[(triple >> 12) & 63];
        out[at++] = remaining > 1 ? B64[(triple >> 6) & 63] : '=';
        out[at++] = remaining > 2 ? B64[triple & 63] : '=';
    }
    out[at] = '\0';
}

static int b64_value(char c) {
    const char *at = strchr(B64, c);
    return at == NULL ? -1 : (int)(at - B64);
}

static size_t b64_decode(const char *text, unsigned char *out) {
    size_t length = strlen(text);
    size_t at = 0;
    size_t i;
    if (length % 4 != 0) {
        return 0;
    }
    for (i = 0; i < length; i += 4) {
        int values[4];
        int pad = 0;
        int j;
        for (j = 0; j < 4; j++) {
            if (text[i + (size_t)j] == '=') {
                pad++;
                values[j] = 0;
            } else {
                values[j] = b64_value(text[i + (size_t)j]);
                if (values[j] < 0) {
                    return 0;
                }
            }
        }
        out[at++] = (unsigned char)((values[0] << 2) |
                                    (values[1] >> 4));
        if (pad < 2) {
            out[at++] = (unsigned char)(((values[1] & 15) << 4) |
                                        (values[2] >> 2));
        }
        if (pad < 1) {
            out[at++] =
                (unsigned char)(((values[2] & 3) << 6) | values[3]);
        }
    }
    return at;
}

/* Builds the Type 2 challenge the fake proxy sends. */
static size_t build_type2(unsigned char *out) {
    unsigned char target[64];
    size_t target_length = utf16le("SERVER", target);
    unsigned char info[256];
    size_t info_at = 0;
    size_t at;
    struct {
        unsigned id;
        const char *value;
    } pairs[] = {
        {2, "DOMAIN"},
        {1, "SERVER"},
        {4, "domain.example"},
        {3, "server.domain.example"},
    };
    size_t i;
    for (i = 0; i < sizeof pairs / sizeof pairs[0]; i++) {
        unsigned char value[128];
        size_t value_length = utf16le(pairs[i].value, value);
        put16(info + info_at, pairs[i].id);
        put16(info + info_at + 2, (unsigned)value_length);
        memcpy(info + info_at + 4, value, value_length);
        info_at += 4 + value_length;
    }
    /* MsvAvTimestamp: a fixed FILETIME. */
    put16(info + info_at, 7);
    put16(info + info_at + 2, 8);
    memset(info + info_at + 4, 0, 8);
    info[info_at + 4] = 0x00;
    info[info_at + 5] = 0x80;
    info[info_at + 6] = 0x3e;
    info[info_at + 7] = 0xd6;
    info_at += 12;
    put16(info + info_at, 0);
    put16(info + info_at + 2, 0);
    info_at += 4;
    memset(out, 0, 512);
    memcpy(out, "NTLMSSP\0", 8);
    put32(out + 8, 2);
    put16(out + 12, (unsigned)target_length);
    put16(out + 14, (unsigned)target_length);
    put32(out + 16, 56);
    put32(out + 20, 0xE2888215u);
    memcpy(out + 24, SERVER_CHALLENGE, 8);
    put16(out + 40, (unsigned)info_at);
    put16(out + 42, (unsigned)info_at);
    put32(out + 44, (unsigned)(56 + target_length));
    out[48] = 6;
    out[49] = 1;
    out[50] = 0xB1;
    out[51] = 0x1D;
    out[55] = 15;
    at = 56;
    memcpy(out + at, target, target_length);
    at += target_length;
    memcpy(out + at, info, info_at);
    at += info_at;
    return at;
}

/* Verifies a Type 3 message against User/Domain/Password
   by recomputing every value from the library primitives. */
static int verify_type3(const unsigned char *type1,
                        size_t type1_length,
                        const unsigned char *type2,
                        size_t type2_length,
                        const unsigned char *type3,
                        size_t type3_length) {
    unsigned char password16[64];
    size_t password16_length = utf16le("Password", password16);
    unsigned char nt_hash[16];
    unsigned char material[128];
    size_t material_length;
    unsigned char ntowfv2[16];
    const unsigned char *lm;
    const unsigned char *nt;
    size_t lm_length;
    size_t nt_length;
    unsigned char proof[16];
    unsigned char expected[16];
    unsigned char session_key[16];
    unsigned char *mic_material;
    int ok = 0;
    if (type3_length < 88 || memcmp(type3, "NTLMSSP\0", 8) != 0 ||
        get32(type3 + 8) != 3) {
        return 0;
    }
    lm_length = get16(type3 + 12);
    lm = type3 + get32(type3 + 16);
    nt_length = get16(type3 + 20);
    nt = type3 + get32(type3 + 24);
    if (lm_length != 24 || nt_length < 16 + 28 ||
        lm + lm_length > type3 + type3_length ||
        nt + nt_length > type3 + type3_length) {
        return 0;
    }
    {
        hash_state md4;
        md4_init(&md4);
        md4_process(&md4, password16,
                    (unsigned long)password16_length);
        md4_done(&md4, nt_hash);
    }
    material_length = utf16le("USERDomain", material);
    if (!hmac_md5(nt_hash, 16, material, material_length,
                  ntowfv2)) {
        return 0;
    }
    /* NTProofStr over server challenge and blob. */
    {
        unsigned char *blob_material =
            (unsigned char *)malloc(8 + nt_length - 16);
        if (blob_material == NULL) {
            return 0;
        }
        memcpy(blob_material, SERVER_CHALLENGE, 8);
        memcpy(blob_material + 8, nt + 16, nt_length - 16);
        ok = hmac_md5(ntowfv2, 16, blob_material,
                      8 + nt_length - 16, proof);
        free(blob_material);
        if (!ok || memcmp(proof, nt, 16) != 0) {
            return 0;
        }
    }
    /* LMv2 response: HMAC over server and client challenge,
       then the client challenge from the blob. */
    memcpy(material, SERVER_CHALLENGE, 8);
    memcpy(material + 8, nt + 16 + 16, 8);
    if (!hmac_md5(ntowfv2, 16, material, 16, expected) ||
        memcmp(expected, lm, 16) != 0 ||
        memcmp(lm + 16, nt + 16 + 16, 8) != 0) {
        return 0;
    }
    /* MIC over the three messages, keyed by the session
       base key, when the Type 3 header carries one. The
       payload offsets say so: with a MIC the header is 88
       bytes, without it 64. */
    if (!hmac_md5(ntowfv2, 16, nt, 16, session_key)) {
        return 0;
    }
    mic_material = (unsigned char *)malloc(
        type1_length + type2_length + type3_length);
    if (mic_material == NULL) {
        return 0;
    }
    memcpy(mic_material, type1, type1_length);
    memcpy(mic_material + type1_length, type2, type2_length);
    memcpy(mic_material + type1_length + type2_length, type3,
           type3_length);
    memset(mic_material + type1_length + type2_length + 72, 0,
           16);
    ok = hmac_md5(session_key, 16, mic_material,
                   type1_length + type2_length + type3_length,
                   expected);
    free(mic_material);
    if (get32(type3 + 16) < 88) {
        return ok;
    }
    return ok && memcmp(expected, type3 + 72, 16) == 0;
}

typedef struct {
    RegressionSocket listener;
    int port;
    int mode; /* 0 plain, 1 CONNECT, 2 opt-in off */
    int verified;
    volatile int done;
    char first_request[8192];
#if defined(_WIN32)
    HANDLE thread;
#else
    pthread_t thread;
#endif
} NtlmServer;

static int extract_ntlm(const char *request, unsigned char *out,
                        size_t *length_out) {
    const char *at = strstr(request, "Proxy-Authorization: NTLM ");
    char token[8192];
    size_t length = 0;
    if (at == NULL) {
        return 0;
    }
    at += strlen("Proxy-Authorization: NTLM ");
    while (at[length] != '\0' && at[length] != '\r' &&
           at[length] != '\n' && length + 1 < sizeof token) {
        token[length] = at[length];
        length++;
    }
    token[length] = '\0';
    *length_out = b64_decode(token, out);
    return *length_out > 0;
}

#if defined(_WIN32)
static DWORD WINAPI ntlm_server_main(LPVOID argument)
#else
static void *ntlm_server_main(void *argument)
#endif
{
    NtlmServer *server = (NtlmServer *)argument;
    RegressionSocket client;
    {
        /* Bounded accept, as in http_server.h: a client that
           never connects fails this regression at the bound
           instead of hanging the aggregated suite. */
        fd_set readable;
        struct timeval timeout;
        int ready;
        FD_ZERO(&readable);
        FD_SET(server->listener, &readable);
        timeout.tv_sec = REGRESSION_ACCEPT_TIMEOUT_MS / 1000;
        timeout.tv_usec = 0;
#if defined(_WIN32)
        ready = select(0, &readable, NULL, NULL, &timeout);
#else
        ready = select(server->listener + 1, &readable, NULL,
                       NULL, &timeout);
#endif
        if (ready <= 0) {
            goto done;
        }
    }
    client = accept(server->listener, NULL, NULL);
    char request[8192];
    unsigned char type1[4096];
    size_t type1_length = 0;
    unsigned char type2[512];
    size_t type2_length = build_type2(type2);
    char type2_b64[1024];
    char response[2048];
    if (client == REGRESSION_INVALID_SOCKET) {
        goto done;
    }
    /* Leg 0: no credential under the opt-in, Basic without
       it. Answer a bare NTLM challenge. */
    if (regression_read_request(client, request,
                                sizeof request) == 0) {
        goto close_client;
    }
    snprintf(server->first_request, sizeof server->first_request,
             "%s", request);
    regression_send_all(
        client,
        "HTTP/1.1 407 Proxy Authentication Required\r\n"
        "Proxy-Authenticate: NTLM\r\n"
        "Content-Length: 0\r\nConnection: keep-alive\r\n\r\n",
        strlen("HTTP/1.1 407 Proxy Authentication Required\r\n"
               "Proxy-Authenticate: NTLM\r\n"
               "Content-Length: 0\r\nConnection: "
               "keep-alive\r\n\r\n"));
    if (server->mode == 2) {
        goto close_client;
    }
    /* Leg 1: Type 1 on the same connection. */
    if (regression_read_request(client, request,
                                sizeof request) == 0 ||
        !extract_ntlm(request, type1, &type1_length) ||
        type1_length < 32 || get32(type1 + 8) != 1) {
        goto close_client;
    }
    b64_encode(type2, type2_length, type2_b64);
    snprintf(response, sizeof response,
             "HTTP/1.1 407 Proxy Authentication Required\r\n"
             "Proxy-Authenticate: NTLM %s\r\n"
             "Content-Length: 0\r\nConnection: keep-alive\r\n\r\n",
             type2_b64);
    regression_send_all(client, response, strlen(response));
    /* Leg 2: Type 3, verified by recomputation. */
    if (regression_read_request(client, request,
                                sizeof request) == 0) {
        goto close_client;
    }
    {
        unsigned char type3[4096];
        size_t type3_length = 0;
        server->verified =
            extract_ntlm(request, type3, &type3_length) &&
            verify_type3(type1, type1_length, type2, type2_length,
                         type3, type3_length);
    }
    if (server->mode == 0) {
        const char *ok_response =
            server->verified
                ? "HTTP/1.1 200 OK\r\nContent-Length: 8\r\n"
                  "Connection: close\r\n\r\nvia ntlm"
                : "HTTP/1.1 407 Proxy Authentication "
                  "Required\r\nProxy-Authenticate: NTLM\r\n"
                  "Content-Length: 0\r\nConnection: "
                  "close\r\n\r\n";
        regression_send_all(client, ok_response,
                            strlen(ok_response));
    } else {
        /* CONNECT verified: answer 502 so the client error
           names the status, distinct from a 407 rejection.
           A real tunnel would need a TLS origin here. */
        const char *connect_response =
            server->verified
                ? "HTTP/1.1 502 Bad Gateway\r\n"
                  "Content-Length: 0\r\nConnection: "
                  "close\r\n\r\n"
                : "HTTP/1.1 407 Proxy Authentication "
                  "Required\r\nProxy-Authenticate: NTLM\r\n"
                  "Content-Length: 0\r\nConnection: "
                  "close\r\n\r\n";
        regression_send_all(client, connect_response,
                            strlen(connect_response));
    }
close_client:
    regression_close(client);
done:
    regression_close(server->listener);
    server->done = 1;
#if defined(_WIN32)
    return 0;
#else
    return NULL;
#endif
}

static int ntlm_server_start(NtlmServer *server, int mode) {
    struct sockaddr_in address;
    socklen_t address_length = sizeof address;
#if defined(_WIN32)
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
#endif
    memset(server, 0, sizeof *server);
    server->mode = mode;
    server->listener = socket(AF_INET, SOCK_STREAM, 0);
    if (server->listener == REGRESSION_INVALID_SOCKET) {
        return 0;
    }
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(0x7f000001u);
    address.sin_port = 0;
    if (bind(server->listener, (struct sockaddr *)&address,
             sizeof address) != 0 ||
        listen(server->listener, 8) != 0 ||
        getsockname(server->listener,
                    (struct sockaddr *)&address,
                    &address_length) != 0) {
        regression_close(server->listener);
        return 0;
    }
    server->port = (int)ntohs(address.sin_port);
#if defined(_WIN32)
    server->thread =
        CreateThread(NULL, 0, ntlm_server_main, server, 0, NULL);
    return server->thread != NULL;
#else
    return pthread_create(&server->thread, NULL, ntlm_server_main,
                          server) == 0;
#endif
}

static void ntlm_server_join(NtlmServer *server) {
    int64_t deadline =
        regression_now_ms() + REGRESSION_JOIN_TIMEOUT_MS;
    while (!server->done && regression_now_ms() < deadline) {
#if defined(_WIN32)
        Sleep(10);
#else
        struct timespec pause_for = {0, 10000000};
        nanosleep(&pause_for, NULL);
#endif
    }
    if (server->done) {
#if defined(_WIN32)
        WaitForSingleObject(server->thread, INFINITE);
        CloseHandle(server->thread);
#else
        pthread_join(server->thread, NULL);
#endif
    }
}

static void run_ntlm_case(int mode, const char *target_url,
                          int allow, const char *expected) {
    NtlmServer server;
    char source[4096];
    RunResult result;
    TEST_ASSERT_TRUE(ntlm_server_start(&server, mode));
    snprintf(source, sizeof source,
             "import std::https from std as https\n"
             "private function main() returns void:\n"
             "\tmatch https::request(\"GET\", \"%s\", [], "
             "proxy_url: \"http://127.0.0.1:%d\", "
             "proxy_username: \"Domain\\\\User\", "
             "proxy_password: \"Password\", "
             "allow_ntlm_proxy_auth: %s):\n"
             "\t\tcase Success(body):\n"
             "\t\t\tprint(body)\n"
             "\t\tend\n"
             "\t\tcase Failure(message):\n"
             "\t\t\tprint(message)\n"
             "\t\tend\n"
             "\tend\n"
             "end\n",
             target_url, server.port, allow ? "true" : "false");
    result = run_source(source);
    ntlm_server_join(&server);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, result.output);
    if (mode == 2) {
        /* Without the opt-in no credential is preemptive
           and no NTLM leg follows the challenge. */
        TEST_ASSERT_NULL(
            strstr(server.first_request, "Proxy-Authorization:"));
        TEST_ASSERT_NULL(strstr(server.first_request, "NTLM"));
    } else {
        TEST_ASSERT_TRUE(server.verified);
        /* Under the opt-in no credential is preemptive. */
        TEST_ASSERT_NULL(
            strstr(server.first_request, "Proxy-Authorization:"));
    }
}

void test_regression_052_ntlm_proxy_auth(void) {
    RunResult result;
    /* The scripted server helpers are not used here (the
       NTLM legs need a stateful proxy), but the socket
       helpers from the same header are. */
    (void)regression_server_start;
    (void)regression_server_join;
    /* MS-NLMP example values: the NT hash of "Password" and
       NTOWFv2 for User/Domain are published constants; the
       fake proxy recomputes from them through the library
       primitives on every leg. */
    {
        unsigned char password16[64];
        size_t length = utf16le("Password", password16);
        unsigned char hash[16];
        static const unsigned char expected_hash[16] = {
            0xa4, 0xf4, 0x9c, 0x40, 0x65, 0x10, 0xbd, 0xca,
            0xb6, 0x82, 0x4e, 0xe7, 0xc3, 0x0f, 0xd8, 0x52};
        {
            hash_state md4;
            md4_init(&md4);
            md4_process(&md4, password16, (unsigned long)length);
            md4_done(&md4, hash);
        }
        TEST_ASSERT_EQUAL_MEMORY(expected_hash, hash, 16);
    }
    run_ntlm_case(0, "http://example.com/", 1, "via ntlm\n");
    run_ntlm_case(1, "https://example.com/", 1,
                  "proxy CONNECT failed with status 502\n");
    run_ntlm_case(2, "http://example.com/", 0,
                  "proxy authentication required (407)\n");
    /* The opt-in without credentials, and for a SOCKS5
       proxy, is an explicit error before any socket opens. */
    result = run_source(
        "import std::https from std as https\n"
        "private function main() returns void:\n"
        "\tprint(https::request(\"GET\", \"http://example.com/\", "
        "[], proxy_url: \"http://127.0.0.1:8080\", "
        "allow_ntlm_proxy_auth: true).is_failure())\n"
        "\tprint(https::request(\"GET\", \"http://example.com/\", "
        "[], proxy_url: \"socks5://127.0.0.1:1080\", "
        "proxy_username: \"Domain\\\\User\", "
        "proxy_password: \"Password\", "
        "allow_ntlm_proxy_auth: true).is_failure())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("true\ntrue\n", result.output);
}
