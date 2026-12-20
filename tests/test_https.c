#define _POSIX_C_SOURCE 200809L

#include "test_util.h"
#include "unity.h"

#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET TestSocket;
#define TEST_INVALID_SOCKET INVALID_SOCKET
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int TestSocket;
#define TEST_INVALID_SOCKET (-1)
#endif

#if defined(_MSC_VER)
/* mbedTLS PSA headers use a zero-sized array member, which
   MSVC reports as C4200 under /W4; the warning is in the
   third-party header, not in this file. */
#pragma warning(push)
#pragma warning(disable : 4200)
#endif
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/pk.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

void setUp(void) {}
void tearDown(void) {}

/* Local HTTP/HTTPS servers on 127.0.0.1 with an ephemeral port.
   The TLS server presents a localhost certificate signed by the
   test CA below, so verification success and failure are both
   exercised without any external network. */

/* Test-only certificates: a CA and a localhost server cert
   generated for this test; the private key protects nothing. */
static const char TEST_CA_PEM[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIDETCCAfmgAwIBAgIURY5l6GW7xE8/Xn/HZB/X8J5xYAUwDQYJKoZIhvcNAQEL\n"
    "BQAwGDEWMBQGA1UEAwwNRnJleWEgVGVzdCBDQTAeFw0yNjEyMjAwNTUwMDBaFw0z\n"
    "NjEyMTcwNTUwMDBaMBgxFjAUBgNVBAMMDUZyZXlhIFRlc3QgQ0EwggEiMA0GCSqG\n"
    "SIb3DQEBAQUAA4IBDwAwggEKAoIBAQCOKdP13iIJrR/7IqKy3tGG2+srmeHKK/kY\n"
    "WMMfyl5TbBhUOEu7Y+VQ95BYbsq5EhuP/+TRdv7F+0TfsYwQt9eTsizSHsmNlfOW\n"
    "Lma51qgifSvUUPzgV6YxAK6k4JfZnsXdCZWYqCmWTKVASRygao9/2RmyOwVPDPrf\n"
    "CoAJPWPk2M2J1lOCWurNwNDbr8b8DYF/9cVpFXvKvreJAJQFfz7HNLsFr01ga20K\n"
    "NxUPN9HPtWGYT2iu/IP5pyLJ0CXj2g1TzqRBmcBH1pzVFi9ARnsCGBL7ypVo2/bH\n"
    "gsScsH+/NMl4OMUmzWfKrwThHuEk9iVXuXtb7H9nZSa3lo+soa0xAgMBAAGjUzBR\n"
    "MB0GA1UdDgQWBBSEkRlAytVbVQj//h8TjGHlz7683TAfBgNVHSMEGDAWgBSEkRlA\n"
    "ytVbVQj//h8TjGHlz7683TAPBgNVHRMBAf8EBTADAQH/MA0GCSqGSIb3DQEBCwUA\n"
    "A4IBAQB+emjrF1/w3fkOutRTvehVzLw4Sn+qq1HvKZzAvmZGTmeu6gR9oBwjjPhD\n"
    "ga0+HY4+2SxCppguuKxdGFC5Vb2EI6TTBWYJZje6/Ee/dLMYj+FpbW8cu7cWbcR1\n"
    "/lmL92clKPYiLSJpkLgUDqzkm//XlVI2BZ2KGFdVeRhp7BIBJzMo5O2A9jTDv5Sn\n"
    "LfkYB47b6H2G5iF7mUmhpEXXy+av+MGwz3QAE0fUBruFJZFAg4c9gYDzJj4/nTVl\n"
    "z9vG1bjeexYVFhCXhOUmu7t05B6zf8Rl1uy7Ru26LK88DtT9J2QvD39/bPDjVnWo\n"
    "t9MNZlikoe/8xqYPGhosjqfILFY8\n"
    "-----END CERTIFICATE-----\n";
static const char TEST_OTHER_CA_PEM[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIDBzCCAe+gAwIBAgIUQ0jC6I6L23tRqg7yA1n7oN18G+wwDQYJKoZIhvcNAQEL\n"
    "BQAwEzERMA8GA1UEAwwIT3RoZXIgQ0EwHhcNMjYxMjIwMDU1MDAxWhcNMzYxMjE3\n"
    "MDU1MDAxWjATMREwDwYDVQQDDAhPdGhlciBDQTCCASIwDQYJKoZIhvcNAQEBBQAD\n"
    "ggEPADCCAQoCggEBALmJhGurDYZI4w2aZ5oVsbprk/AshwY+yb8mgWJWo4ifUPJY\n"
    "Oq+iSA9RnME88cao4tlUvip2WgZ2QB+19YBmXQrvoFNH4RVsY15lx1fi6Xm6UChh\n"
    "d4BusNMXbBnx7tEUYRpVTjQCTGufzy9nw33b9Q1O1AdScJy80GbLilPcfxU7xhHa\n"
    "g2zqScHD8lu/oMqIpgcbTSlTF7wDkEJ7Q1roNxsWsFCoK5PVuoXUGjmIXgt7t2qT\n"
    "EgpUYUmKk2A1WAAHJlT9Gx5896bear45+NX6npb9mBwR8dLpzSkbJLDGW+haFqM1\n"
    "Kbd32mUkeBrvD19/sFbUeard9GzyIzGps93RD9kCAwEAAaNTMFEwHQYDVR0OBBYE\n"
    "FLJSzP5fH6DbN/ebtjWQVWVtJzb8MB8GA1UdIwQYMBaAFLJSzP5fH6DbN/ebtjWQ\n"
    "VWVtJzb8MA8GA1UdEwEB/wQFMAMBAf8wDQYJKoZIhvcNAQELBQADggEBAHA8majc\n"
    "4RF0jOsYAPuKtJkNWS2hMc8tdLibeI3k/8Q0MqM0BmO+Qpel0tvSqWiMAnhsVMHH\n"
    "hQM8yXe6r8n2Sf4Eue3M6i381IUCaFZ7s66j8jmdSsceUbL+9XV4exTKTuZgfZa5\n"
    "WeuUsHDWXYx3W1xf0nne6kVmRCBuqmAjAbhjGl2huZzgmkBBdKVHvzIRfIpSol39\n"
    "DEygrmyhQ92Dm5a2ejaMmzTrP+5HKnTb2GWMAcvrah6uj90mpN4o2sus3xbCsYcL\n"
    "DGG5b/OOjBsKZBVTtGoUgLk3i8kivltp3E0cwZsiP5+T8DRsR8ZmnqDk9+Jht8mP\n"
    "2GQU80nG1GeTdI0=\n"
    "-----END CERTIFICATE-----\n";
static const char TEST_SERVER_PEM[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIDLTCCAhWgAwIBAgIUH7ZUG9rfvCbUcM+oZh4vtdBe8nswDQYJKoZIhvcNAQEL\n"
    "BQAwGDEWMBQGA1UEAwwNRnJleWEgVGVzdCBDQTAeFw0yNjEyMjAwNTUwMDFaFw0z\n"
    "NjEyMTcwNTUwMDFaMBQxEjAQBgNVBAMMCWxvY2FsaG9zdDCCASIwDQYJKoZIhvcN\n"
    "AQEBBQADggEPADCCAQoCggEBAPtZK0tkUIkCFtmbAGnqZQS98NsOFPvPReul/+m7\n"
    "VrBWoxwM4OXdFkexCCkD1SQJWk/opvLPbBiytuEAI9Jnp2fP0bn3S7KNKeYU5N0E\n"
    "Dhewwq+Fuh4ULBQQbJKeATIIbVlAxMC3HRKgqMdED5EytJOd1r+o80D6OXH0gUsA\n"
    "yp3Fqtna11NL5/8rWX54bim3zfWsJ2RkRHrPihn6GE2muvTW9xXOJ5s4mKJSzAul\n"
    "2C14Vw6s0KcZ3gmEEG2UheCTYwi/QIivevdfAz7JlATruVeSsZ5pt8yz1npwexwA\n"
    "wlecdmKZbVHvfVLKe1bmRJC5E1t7u3gTO5T6/W93QchC2qMCAwEAAaNzMHEwGgYD\n"
    "VR0RBBMwEYIJbG9jYWxob3N0hwR/AAABMBMGA1UdJQQMMAoGCCsGAQUFBwMBMB0G\n"
    "A1UdDgQWBBS5iftCI6Oms61yZiJ0FSvpIqo88TAfBgNVHSMEGDAWgBSEkRlAytVb\n"
    "VQj//h8TjGHlz7683TANBgkqhkiG9w0BAQsFAAOCAQEAduKJsbYvrMY75t5ytaFS\n"
    "VKKlZunGp77U63C0KbEoSoVPrVYyW6jlpm1vCGZVLbHooBgBKyBrVIRnY5qj4vb3\n"
    "IypZCjudatbOaGEvTQPVBKE64c2bmTWNbuUSYyVsaC4BjiCr/rR/wsoobbchdl1L\n"
    "4QFbaQFbPoHtn5q6WX7KO+ESOCwov6JyZEwuZfDNUmwUBNn/aY8PPOtciVx14YLU\n"
    "j9uqUfKxkes0VT9+fV7tPfrMpKQ5V/Wr3azQBsxR+86Bbq+68V9r6LS3tbiTnZXv\n"
    "EW2qKp0NuQry5KUdymzAtQzZMHDK82ImRVtGJZgOXY0POsusYD9yCQITakoANiKa\n"
    "YQ==\n"
    "-----END CERTIFICATE-----\n";
static const char TEST_SERVER_KEY[] =
    "-----BEGIN PRIVATE KEY-----\n"
    "MIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQD7WStLZFCJAhbZ\n"
    "mwBp6mUEvfDbDhT7z0Xrpf/pu1awVqMcDODl3RZHsQgpA9UkCVpP6Kbyz2wYsrbh\n"
    "ACPSZ6dnz9G590uyjSnmFOTdBA4XsMKvhboeFCwUEGySngEyCG1ZQMTAtx0SoKjH\n"
    "RA+RMrSTnda/qPNA+jlx9IFLAMqdxarZ2tdTS+f/K1l+eG4pt831rCdkZER6z4oZ\n"
    "+hhNprr01vcVziebOJiiUswLpdgteFcOrNCnGd4JhBBtlIXgk2MIv0CIr3r3XwM+\n"
    "yZQE67lXkrGeabfMs9Z6cHscAMJXnHZimW1R731SyntW5kSQuRNbe7t4EzuU+v1v\n"
    "d0HIQtqjAgMBAAECggEAKAokY3YvfiPfD/spLbYxMXgwjjTIEvUJ5mgjRFCblqu2\n"
    "gBltGjEGA5Wn/yClK4Bx6pjdP4Dbb3PIvj8Pdc0dVeQ9PKqwXFkwe36Ilsy2kf+O\n"
    "g/eBlpkQDIIxSYnyFs5Q3Q78SNbiwrzlJhkpga/aJEnYk9+OIKO70vNoRVJy9H7f\n"
    "zwoZWGVuOa8lwYdVgXUEmW+7ZK1y1+6DDybl9PYNb+aiNRqcfrmVw6mEIjy8XnIB\n"
    "XQiQSo5KvSklNi4h9/8IArYoD9HiwEvg2LOXU/+UULPZIeZ3uYRdS3OlUH0MR7iY\n"
    "/BA//JoppZFkf1jWHUwVHXOTwSDvm4R5gvklPlgAwQKBgQD+tSwNjykYl46cTXzg\n"
    "A4BpY2gO2w2d6vP0tN+30Qzwgb/wvoCbAEeyq0yzAYid45lOwtOV/mfl6vhqkn6N\n"
    "lHekyn4qv4i6XM0L22Q1yxDxohtbOaGiKca+gyKJ/hYQPgO6xVpy1QsQRb61JISc\n"
    "Qy3P2nsUsmgj1FKbZTmdrTp4ZwKBgQD8n6I5UyxCk9CKkDIdIwQLWkByRggx5+d5\n"
    "/RXvmFu+JCFeuK44nMDsT1E8QgA6mlcXnvoODV1KbOrteU/WA4BgoMabn1HYrdQM\n"
    "EeCPq6i/2u4rryOnyEtIns8yu2HZabW/npbDPtmt/Ucpotn4lOU+9FUrqLdu8DoD\n"
    "TdqSEhOWZQKBgBQ0rST6OWlhBIgzwXdH79TsdOHQ0Ni5PdcoziKX6+3cbSydADjL\n"
    "oeRzoGcG9R6JYq0T2ZMplnZv2Hsj2fRDVeZ1xeKARUl7eSy6n82AqXxxvrfS75ac\n"
    "t85/Oqs1w+xP7x3O8Cjx66nDzqgyGG8JCUZW77KpoIdPHaqEMjjm+B97AoGBAKdW\n"
    "xwraAXOInpdqtQd/7mnmutH3ee41A6xW7XTso7jsDf7ErwNpMpJWaCVWQviOzCol\n"
    "cNZmG+n1BBmSRkQpxZw8Y9MqUfkKDHCCVxJUT0/nIeVl+mRl1RihufaNEWAHGhF4\n"
    "Z72loGQUZlM6QNDdMI3nI5PsCrY+Au+1XpdryfXRAoGALb3nHYGBFefMkklDi0gm\n"
    "TXCdgVG/+Zn+qCF4MLCzyUbtL9aLTrpbEKTAYnye83GCzrBl7RFDu6QJaZs3sJu1\n"
    "enakmGtDxMfi+HeD4A20MEYABf0WKDf84Utf7rbI+u/pz8sHPrZUHb7R43BaMrcv\n"
    "D/pFHUUQifCAueYIsrVz8vI=\n"
    "-----END PRIVATE KEY-----\n";

typedef struct {
    TestSocket listener;
    int port;
    int connections; /* accept exactly this many, then exit */
    int use_tls;
    const char *response;
} TestServer;

static void test_close(TestSocket sock) {
#if defined(_WIN32)
    closesocket(sock);
#else
    close(sock);
#endif
}

static int test_send_all(TestSocket sock, const char *data,
                         size_t length) {
    size_t sent = 0;
    while (sent < length) {
        int chunk = (int)send(sock, data + sent, (int)(length - sent),
                              0);
        if (chunk <= 0) {
            return 0;
        }
        sent += (size_t)chunk;
    }
    return 1;
}

static int tls_send(void *context, const unsigned char *data,
                    size_t length) {
    TestSocket sock = *(TestSocket *)context;
    int sent = (int)send(sock, (const char *)data, (int)length, 0);
    return sent < 0 ? MBEDTLS_ERR_NET_SEND_FAILED : sent;
}

static int tls_recv(void *context, unsigned char *data,
                    size_t length) {
    TestSocket sock = *(TestSocket *)context;
    int got = (int)recv(sock, (char *)data, (int)length, 0);
    return got < 0 ? MBEDTLS_ERR_NET_RECV_FAILED : got;
}

static void serve_one_tls(TestServer *server, TestSocket client) {
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_x509_crt cert;
    mbedtls_pk_context key;
    mbedtls_ssl_config config;
    mbedtls_ssl_context ssl;
    char request[4096];
    size_t used = 0;
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_x509_crt_init(&cert);
    mbedtls_pk_init(&key);
    mbedtls_ssl_config_init(&config);
    mbedtls_ssl_init(&ssl);
    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy,
                              (const unsigned char *)"freya-test",
                              10) != 0 ||
        mbedtls_x509_crt_parse(
            &cert, (const unsigned char *)TEST_SERVER_PEM,
            strlen(TEST_SERVER_PEM) + 1) != 0 ||
        mbedtls_pk_parse_key(
            &key, (const unsigned char *)TEST_SERVER_KEY,
            strlen(TEST_SERVER_KEY) + 1, NULL, 0,
            mbedtls_ctr_drbg_random, &drbg) != 0 ||
        mbedtls_ssl_config_defaults(&config, MBEDTLS_SSL_IS_SERVER,
                                    MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        goto done;
    }
    mbedtls_ssl_conf_rng(&config, mbedtls_ctr_drbg_random, &drbg);
    if (mbedtls_ssl_conf_own_cert(&config, &cert, &key) != 0 ||
        mbedtls_ssl_setup(&ssl, &config) != 0) {
        goto done;
    }
    mbedtls_ssl_set_bio(&ssl, &client, tls_send, tls_recv, NULL);
    if (mbedtls_ssl_handshake(&ssl) != 0) {
        goto done; /* wrong-CA clients abort here; expected */
    }
    while (used + 1 < sizeof request) {
        int got = mbedtls_ssl_read(
            &ssl, (unsigned char *)request + used,
            sizeof request - used - 1);
        if (got <= 0) {
            break;
        }
        used += (size_t)got;
        request[used] = '\0';
        if (strstr(request, "\r\n\r\n") != NULL) {
            break;
        }
    }
    {
        size_t sent = 0;
        size_t total = strlen(server->response);
        while (sent < total) {
            int code = mbedtls_ssl_write(
                &ssl, (const unsigned char *)server->response + sent,
                total - sent);
            if (code <= 0) {
                break;
            }
            sent += (size_t)code;
        }
    }
    mbedtls_ssl_close_notify(&ssl);
done:
    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&config);
    mbedtls_pk_free(&key);
    mbedtls_x509_crt_free(&cert);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&entropy);
}

static void serve_one_plain(TestServer *server, TestSocket client) {
    char request[4096];
    size_t used = 0;
    while (used + 1 < sizeof request) {
        int got = (int)recv(client, request + used,
                            (int)(sizeof request - used - 1), 0);
        if (got <= 0) {
            break;
        }
        used += (size_t)got;
        request[used] = '\0';
        if (strstr(request, "\r\n\r\n") != NULL) {
            break;
        }
    }
    test_send_all(client, server->response, strlen(server->response));
}

#if defined(_WIN32)
static DWORD WINAPI server_main(LPVOID argument)
#else
static void *server_main(void *argument)
#endif
{
    TestServer *server = (TestServer *)argument;
    int i;
    for (i = 0; i < server->connections; i++) {
        TestSocket client = accept(server->listener, NULL, NULL);
        if (client == TEST_INVALID_SOCKET) {
            break;
        }
        if (server->use_tls) {
            serve_one_tls(server, client);
        } else {
            serve_one_plain(server, client);
        }
        test_close(client);
    }
    test_close(server->listener);
#if defined(_WIN32)
    return 0;
#else
    return NULL;
#endif
}

typedef struct {
    TestServer server;
#if defined(_WIN32)
    HANDLE thread;
#else
    pthread_t thread;
#endif
} RunningServer;

static void start_server(RunningServer *running, int use_tls,
                         int connections, const char *response) {
    struct sockaddr_in address;
    socklen_t address_length = sizeof address;
#if defined(_WIN32)
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
#endif
    memset(running, 0, sizeof *running);
    running->server.use_tls = use_tls;
    running->server.connections = connections;
    running->server.response = response;
    running->server.listener = socket(AF_INET, SOCK_STREAM, 0);
    TEST_ASSERT_TRUE(running->server.listener !=
                     TEST_INVALID_SOCKET);
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    /* 127.0.0.1; INADDR_LOOPBACK is not exposed by every
       platform header set. */
    address.sin_addr.s_addr = htonl(0x7f000001u);
    address.sin_port = 0;
    TEST_ASSERT_EQUAL_INT(
        0, bind(running->server.listener,
                (struct sockaddr *)&address, sizeof address));
    TEST_ASSERT_EQUAL_INT(0, listen(running->server.listener, 8));
    TEST_ASSERT_EQUAL_INT(
        0, getsockname(running->server.listener,
                       (struct sockaddr *)&address,
                       &address_length));
    running->server.port = (int)ntohs(address.sin_port);
#if defined(_WIN32)
    running->thread =
        CreateThread(NULL, 0, server_main, &running->server, 0, NULL);
    TEST_ASSERT_NOT_NULL(running->thread);
#else
    TEST_ASSERT_EQUAL_INT(
        0, pthread_create(&running->thread, NULL, server_main,
                          &running->server));
#endif
}

static void join_server(RunningServer *running) {
#if defined(_WIN32)
    WaitForSingleObject(running->thread, INFINITE);
    CloseHandle(running->thread);
#else
    pthread_join(running->thread, NULL);
#endif
}

/* Escapes PEM text into a Freya string literal body. */
static char *escaped(const char *pem) {
    size_t length = strlen(pem);
    char *out = (char *)malloc(length * 2 + 1);
    size_t i;
    size_t at = 0;
    for (i = 0; i < length; i++) {
        if (pem[i] == '\n') {
            out[at++] = '\\';
            out[at++] = 'n';
        } else {
            out[at++] = pem[i];
        }
    }
    out[at] = '\0';
    return out;
}

static const char *CHUNKED_RESPONSE =
    "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n"
    "Connection: close\r\n\r\n"
    "5\r\nhello\r\n6\r\n https\r\n0\r\n\r\n";

static void test_https_get_ca_verified(void) {
    RunningServer running;
    char *ca = escaped(TEST_CA_PEM);
    char source[8192];
    RunResult result;
    start_server(&running, 1, 1, CHUNKED_RESPONSE);
    snprintf(source, sizeof source,
             "function main() -> void:\n"
             "\tlet ca: string = \"%s\"\n"
             "\tprint(std.https_get_ca("
             "\"https://localhost:%d/hello?x=1\", ca)"
             ".unwrap_or(\"ERR\"))\n"
             "end\n",
             ca, running.server.port);
    result = run_source(source);
    join_server(&running);
    free(ca);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("hello https\n", result.output);
}

static void test_https_wrong_ca_rejected(void) {
    RunningServer running;
    char *ca = escaped(TEST_OTHER_CA_PEM);
    char source[8192];
    RunResult result;
    start_server(&running, 1, 1, CHUNKED_RESPONSE);
    snprintf(source, sizeof source,
             "function main() -> void:\n"
             "\tlet ca: string = \"%s\"\n"
             "\tmatch std.https_get_ca("
             "\"https://localhost:%d/\", ca):\n"
             "\t\tOk(body):\n"
             "\t\t\tprint(\"unexpected ok\")\n"
             "\t\tend\n"
             "\t\tErr(message):\n"
             "\t\t\tprint(message.contains(\"verification\"))\n"
             "\t\tend\n"
             "\tend\n"
             "end\n",
             ca, running.server.port);
    result = run_source(source);
    join_server(&running);
    free(ca);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("true\n", result.output);
}

static void test_https_system_roots_reject_test_ca(void) {
    /* The test CA is in no system store, so verified https_get
       and http_get on an https URL must both fail. */
    RunningServer running;
    char source[4096];
    RunResult result;
    start_server(&running, 1, 2, CHUNKED_RESPONSE);
    snprintf(source, sizeof source,
             "function main() -> void:\n"
             "\tprint(std.https_get("
             "\"https://localhost:%d/\").is_err())\n"
             "\tprint(std.http_get("
             "\"https://localhost:%d/\").is_err())\n"
             "end\n",
             running.server.port, running.server.port);
    result = run_source(source);
    join_server(&running);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("true\ntrue\n", result.output);
}

static void test_async_https_get_ca(void) {
    RunningServer running;
    char *ca = escaped(TEST_CA_PEM);
    char source[8192];
    RunResult result;
    start_server(&running, 1, 1, CHUNKED_RESPONSE);
    snprintf(source, sizeof source,
             "async function fetch(ca: string) -> Future<string>:\n"
             "\tlet result: Result<string, string> = await "
             "std.async_https_get_ca("
             "\"https://127.0.0.1:%d/async\", ca)\n"
             "\treturn result.unwrap_or(\"ERR\")\n"
             "end\n"
             "function main() -> void:\n"
             "\tprint(std.block_on(fetch(\"%s\")))\n"
             "end\n",
             running.server.port, ca);
    result = run_source(source);
    join_server(&running);
    free(ca);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("hello https\n", result.output);
}

static void test_http_chunked_and_content_length(void) {
    RunningServer running;
    char source[4096];
    RunResult result;
    start_server(&running, 0, 2, CHUNKED_RESPONSE);
    snprintf(source, sizeof source,
             "function main() -> void:\n"
             "\tprint(std.http_get("
             "\"http://127.0.0.1:%d/a\").unwrap_or(\"ERR\"))\n"
             "\tprint(std.http_get("
             "\"http://127.0.0.1:%d/b\").unwrap_or(\"ERR\"))\n"
             "end\n",
             running.server.port, running.server.port);
    result = run_source(source);
    join_server(&running);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("hello https\nhello https\n",
                             result.output);
}

static void test_url_rejections(void) {
    RunResult result = run_source(
        "function main() -> void:\n"
        "\tprint(std.https_get(\"http://localhost/\").is_err())\n"
        "\tprint(std.http_get(\"ftp://localhost/\").is_err())\n"
        "\tprint(std.http_get("
        "\"http://user@localhost/\").is_err())\n"
        "\tprint(std.http_get("
        "\"http://localhost:99999/\").is_err())\n"
        "\tprint(std.http_get("
        "\"http://local host/\").is_err())\n"
        "\tprint(std.https_get_ca("
        "\"https://localhost/\", \"not a pem\").is_err())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("true\ntrue\ntrue\ntrue\ntrue\ntrue\n",
                             result.output);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_https_get_ca_verified);
    RUN_TEST(test_https_wrong_ca_rejected);
    RUN_TEST(test_https_system_roots_reject_test_ca);
    RUN_TEST(test_async_https_get_ca);
    RUN_TEST(test_http_chunked_and_content_length);
    RUN_TEST(test_url_rejections);
    return UNITY_END();
}
