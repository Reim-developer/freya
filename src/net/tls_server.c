#define _POSIX_C_SOURCE 200809L

#include "net/net_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if !defined(_WIN32)
#include <sys/socket.h>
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
#include "mbedtls/error.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/pk.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

/* TLS server over mbedTLS, behind std/tls: the mirror of
 * the TLS client in http_tls.c, with the same rule that
 * nothing here is hand-rolled. A listener is configured
 * with an explicit certificate chain and private key in
 * PEM form; there is no implicit certificate discovery, no
 * self-signed fallback, and no way to serve plaintext on a
 * TLS listener. The certificate and key are validated
 * before the socket binds - parse, validity window, and
 * key pairing - so a bad deployment fails at startup with
 * the reason, not at the first client.
 *
 * Handles name entries in a process table like the TCP
 * handles in net.c: closing twice is a no-op and a stale
 * handle is an Err, never a crash. Distinct handles may be
 * used concurrently; closing a handle concurrently with an
 * operation on that same handle is the caller's
 * synchronization. The server config (certificate, key,
 * DRBG) is shared by a listener and every stream it
 * accepts and is reference counted, so closing the
 * listener never invalidates a live stream. Handshakes on
 * one config are serialized on its lock because the shared
 * DRBG is not thread-safe; established streams read and
 * write in parallel.
 *
 * Accept returns as soon as the TCP connection lands; the
 * TLS handshake completes on the first read or write, in
 * the caller's thread, so a hostile or stalled peer blocks
 * only its own connection, never the accept loop. A failed
 * handshake - plain HTTP to a TLS port is the canonical
 * case - is an Err from that first read or write naming
 * the handshake, and the stream stays failed: later reads
 * and writes return the same diagnostic instead of
 * retrying on a dead socket. No client certificate is
 * requested in this slice, ALPN offers only "http/1.1",
 * the floor is TLS 1.2, and session resumption is off:
 * every connection handshakes in full. */

/* Concurrent TLS streams share this table with listeners;
   sized for a connection burst beside other cases, like
   the TCP socket table. Each entry carries an mbedTLS
   context, so the table stays smaller than the TCP one:
   handshakes serialize on the server config lock anyway,
   and established streams past this count report Err
   instead of corrupting state. */
#define FREYA_TLS_TABLE_SIZE 512
#define FREYA_TLS_TIMEOUT_MS 30000
/* The handshake deadline is absolute, not inactivity:
   handshakes serialize on the server config lock, so a
   peer trickling bytes must not hold it past this bound
   and stall every other connection's handshake. */
#define FREYA_TLS_HANDSHAKE_MS 10000

typedef struct TlsServer {
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_x509_crt cert;
    mbedtls_pk_context key;
    mbedtls_ssl_config config;
    /* Serializes handshakes: the DRBG above is shared by
       every stream on this config and mbedTLS does not
       make it thread-safe. Data transfer never takes it. */
    FreyaNetLock handshake_lock;
    /* Guarded by tls_table_lock. The listener holds one
       reference and each accepted stream holds one, so the
       config outlives whichever closes first. */
    int refs;
} TlsServer;

typedef struct TlsEntry {
    int kind; /* 0 empty, 1 listener, 2 stream, 3 closing */
    FreyaSocket sock;
    TlsServer *server;
    mbedtls_ssl_context ssl;
    int established;
    /* Absolute handshake deadline (freya_net_now_ms
       scale) while the handshake runs, 0 once it ends.
       The BIO clamps each socket wait to what remains. */
    int64_t handshake_deadline;
    /* Non-empty once the handshake has failed: the stored
       diagnostic every later read and write returns. */
    char failure[256];
} TlsEntry;

static FreyaNetLock tls_table_lock = FREYA_NET_LOCK_INIT;
static TlsEntry tls_table[FREYA_TLS_TABLE_SIZE];

/* Error text with detail (the expiry date, the mbedTLS
   reason) cannot be a static string, so it is formatted
   into a thread-local buffer. The pointer is valid until
   the next TLS call on the same thread; both callers (the
   VM dispatch and the generated C++ runtime) copy it into
   a Freya string before any other TLS call. */
static _Thread_local char tls_error_buffer[512];

static const char *tls_error(const char *what, int code) {
    char detail[128];
    mbedtls_strerror(code, detail, sizeof detail);
    snprintf(tls_error_buffer, sizeof tls_error_buffer,
             "%s: %s", what, detail);
    return tls_error_buffer;
}

static const char *tls_error_text(const char *message) {
    snprintf(tls_error_buffer, sizeof tls_error_buffer, "%s",
             message);
    return tls_error_buffer;
}

/* Caller holds tls_table_lock. */
static void tls_server_release_locked(TlsServer *server) {
    server->refs--;
    if (server->refs > 0) {
        return;
    }
    mbedtls_ssl_config_free(&server->config);
    mbedtls_pk_free(&server->key);
    mbedtls_x509_crt_free(&server->cert);
    mbedtls_ctr_drbg_free(&server->drbg);
    mbedtls_entropy_free(&server->entropy);
#if !defined(_WIN32)
    pthread_mutex_destroy(&server->handshake_lock);
#endif
    free(server);
}

static void tls_server_release(TlsServer *server) {
    freya_net_lock(&tls_table_lock);
    tls_server_release_locked(server);
    freya_net_unlock(&tls_table_lock);
}

/* Claims a table slot for kind and returns its 1-based
   handle, or 0 when the table is full. The entry is zeroed
   except kind, sock, and server; the caller finishes
   initializing it (ssl context for a stream) before
   publishing the handle, and no other thread can name the
   handle until then. */
static int tls_store(int kind, FreyaSocket sock,
                     TlsServer *server, TlsEntry **entry_out) {
    size_t i;
    int handle = 0;
    freya_net_lock(&tls_table_lock);
    for (i = 0; i < FREYA_TLS_TABLE_SIZE; i++) {
        if (tls_table[i].kind == 0) {
            memset(&tls_table[i], 0, sizeof tls_table[i]);
            tls_table[i].kind = kind;
            tls_table[i].sock = sock;
            tls_table[i].server = server;
            *entry_out = &tls_table[i];
            handle = (int)i + 1;
            break;
        }
    }
    freya_net_unlock(&tls_table_lock);
    return handle;
}

static TlsEntry *tls_lookup(int64_t handle, int kind) {
    TlsEntry *entry = NULL;
    freya_net_lock(&tls_table_lock);
    if (handle >= 1 && handle <= FREYA_TLS_TABLE_SIZE &&
        tls_table[handle - 1].kind == kind) {
        entry = &tls_table[handle - 1];
    }
    freya_net_unlock(&tls_table_lock);
    return entry;
}

/* Marks handle closing and returns its entry, or NULL
   when the handle names no live entry. The mark is
   atomic, so of two concurrent closes of one handle
   exactly one caller tears it down. The entry stays
   table-resident through teardown - the TLS BIO context
   is the entry itself, so close_notify still needs its
   socket - and tls_finish_close empties the slot only
   when teardown is done, so no new entry can reuse the
   slot under it. */
static TlsEntry *tls_begin_close(int64_t handle, int *kind_out) {
    TlsEntry *entry = NULL;
    freya_net_lock(&tls_table_lock);
    if (handle >= 1 && handle <= FREYA_TLS_TABLE_SIZE &&
        (tls_table[handle - 1].kind == 1 ||
         tls_table[handle - 1].kind == 2)) {
        if (kind_out != NULL) {
            *kind_out = tls_table[handle - 1].kind;
        }
        tls_table[handle - 1].kind = 3;
        entry = &tls_table[handle - 1];
    }
    freya_net_unlock(&tls_table_lock);
    return entry;
}

static void tls_finish_close(TlsEntry *entry) {
    freya_net_lock(&tls_table_lock);
    memset(entry, 0, sizeof *entry);
    freya_net_unlock(&tls_table_lock);
}

/* Compares a certificate time with now (UTC, broken down):
   negative when the certificate time is earlier. */
static int tls_time_compare(const mbedtls_x509_time *when,
                            const struct tm *now) {
    int fields[6];
    int current[6];
    size_t i;
    fields[0] = when->year;
    fields[1] = when->mon;
    fields[2] = when->day;
    fields[3] = when->hour;
    fields[4] = when->min;
    fields[5] = when->sec;
    current[0] = now->tm_year + 1900;
    current[1] = now->tm_mon + 1;
    current[2] = now->tm_mday;
    current[3] = now->tm_hour;
    current[4] = now->tm_min;
    current[5] = now->tm_sec;
    for (i = 0; i < 6; i++) {
        if (fields[i] != current[i]) {
            return fields[i] < current[i] ? -1 : 1;
        }
    }
    return 0;
}

/* Every certificate in the chain must be inside its
   validity window now: an expired leaf or intermediate is
   a startup error here rather than a verification failure
   at every client. Returns NULL when the chain is valid,
   or the diagnostic. */
static const char *tls_chain_validity(const mbedtls_x509_crt *cert) {
    time_t now_seconds = time(NULL);
    struct tm now;
    const mbedtls_x509_crt *link;
#if defined(_WIN32)
    if (gmtime_s(&now, &now_seconds) != 0) {
        return tls_error_text(
            "tls certificate validity could not be checked: "
            "system clock unavailable");
    }
#else
    if (gmtime_r(&now_seconds, &now) == NULL) {
        return tls_error_text(
            "tls certificate validity could not be checked: "
            "system clock unavailable");
    }
#endif
    for (link = cert; link != NULL; link = link->next) {
        if (tls_time_compare(&link->valid_to, &now) < 0) {
            snprintf(tls_error_buffer, sizeof tls_error_buffer,
                     "tls certificate is expired (valid_to "
                     "%04d-%02d-%02dT%02d:%02d:%02dZ); "
                     "refusing to serve an expired certificate",
                     link->valid_to.year, link->valid_to.mon,
                     link->valid_to.day, link->valid_to.hour,
                     link->valid_to.min, link->valid_to.sec);
            return tls_error_buffer;
        }
        if (tls_time_compare(&link->valid_from, &now) > 0) {
            snprintf(tls_error_buffer, sizeof tls_error_buffer,
                     "tls certificate is not yet valid "
                     "(valid_from %04d-%02d-%02dT%02d:%02d:%02dZ); "
                     "refusing to serve it before its validity "
                     "window",
                     link->valid_from.year,
                     link->valid_from.mon,
                     link->valid_from.day,
                     link->valid_from.hour,
                     link->valid_from.min,
                     link->valid_from.sec);
            return tls_error_buffer;
        }
    }
    return NULL;
}

/* Builds and validates a server config from explicit PEM
   text. On failure returns NULL with the diagnostic in
   *error_out and frees everything it allocated. */
static TlsServer *tls_server_create(const char *cert_pem,
                                    const char *key_pem,
                                    const char **error_out) {
    static const char *alpn[] = {"http/1.1", NULL};
    TlsServer *server = (TlsServer *)calloc(1, sizeof *server);
    const char *validity;
    int code;
    if (server == NULL) {
        *error_out = "out of memory";
        return NULL;
    }
    mbedtls_entropy_init(&server->entropy);
    mbedtls_ctr_drbg_init(&server->drbg);
    mbedtls_x509_crt_init(&server->cert);
    mbedtls_pk_init(&server->key);
    mbedtls_ssl_config_init(&server->config);
#if defined(_WIN32)
    InitializeSRWLock(&server->handshake_lock);
#else
    pthread_mutex_init(&server->handshake_lock, NULL);
#endif
    server->refs = 1;

    code = mbedtls_ctr_drbg_seed(
        &server->drbg, mbedtls_entropy_func, &server->entropy,
        (const unsigned char *)"freya-tls-server", 16);
    if (code != 0) {
        *error_out = tls_error("tls rng setup failed", code);
        goto fail;
    }
    /* mbedTLS wants the terminating NUL counted for PEM. The
       chain is leaf first, then intermediates, exactly as
       written; conf_own_cert presents it in that order. */
    code = mbedtls_x509_crt_parse(
        &server->cert, (const unsigned char *)cert_pem,
        strlen(cert_pem) + 1);
    if (code != 0 || server->cert.raw.p == NULL) {
        *error_out = tls_error(
            "tls certificate did not parse (PEM certificate "
            "chain expected, leaf first)",
            code);
        goto fail;
    }
    validity = tls_chain_validity(&server->cert);
    if (validity != NULL) {
        *error_out = validity;
        goto fail;
    }
    code = mbedtls_pk_parse_key(
        &server->key, (const unsigned char *)key_pem,
        strlen(key_pem) + 1, NULL, 0,
        mbedtls_ctr_drbg_random, &server->drbg);
    if (code != 0) {
        *error_out = tls_error(
            "tls key did not parse (an unencrypted PEM "
            "private key is required)",
            code);
        goto fail;
    }
    code = mbedtls_pk_check_pair(&server->cert.pk, &server->key,
                                 mbedtls_ctr_drbg_random,
                                 &server->drbg);
    if (code != 0) {
        *error_out = tls_error_text(
            "tls certificate and key do not match");
        goto fail;
    }
    code = mbedtls_ssl_config_defaults(
        &server->config, MBEDTLS_SSL_IS_SERVER,
        MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    if (code != 0) {
        *error_out = tls_error("tls setup failed", code);
        goto fail;
    }
    /* No client certificate is requested in this slice, so
       there is nothing to verify; naming VERIFY_NONE keeps
       that an explicit decision, not a default. */
    mbedtls_ssl_conf_authmode(&server->config,
                              MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_rng(&server->config,
                         mbedtls_ctr_drbg_random, &server->drbg);
    mbedtls_ssl_conf_min_tls_version(&server->config,
                                     MBEDTLS_SSL_VERSION_TLS1_2);
    code = mbedtls_ssl_conf_alpn_protocols(&server->config, alpn);
    if (code != 0) {
        *error_out = tls_error("tls setup failed", code);
        goto fail;
    }
#if defined(MBEDTLS_SSL_SESSION_TICKETS)
    /* No resumption: ticket keys would be shared mutable
       state across connection threads, and a full handshake
       per connection is the honest default for this slice. */
    mbedtls_ssl_conf_session_tickets(
        &server->config, MBEDTLS_SSL_SESSION_TICKETS_DISABLED);
#endif
    code = mbedtls_ssl_conf_own_cert(&server->config,
                                     &server->cert, &server->key);
    if (code != 0) {
        *error_out = tls_error(
            "tls certificate and key do not match", code);
        goto fail;
    }
    return server;
fail:
    tls_server_release(server);
    return NULL;
}

/* Clamps the socket wait to the handshake deadline while
   one is running. Returns 0 when it has already passed. */
static int tls_arm_deadline(TlsEntry *entry) {
    int64_t remaining;
    if (entry->handshake_deadline == 0) {
        return 1;
    }
    remaining = entry->handshake_deadline - freya_net_now_ms();
    if (remaining <= 0) {
        return 0;
    }
    freya_net_set_timeouts(entry->sock, remaining);
    return 1;
}

static int tls_bio_send(void *context,
                        const unsigned char *data, size_t length) {
    TlsEntry *entry = (TlsEntry *)context;
    int sent;
    if (!tls_arm_deadline(entry)) {
        return MBEDTLS_ERR_NET_SEND_FAILED;
    }
    if (length > 65536) {
        length = 65536;
    }
    sent = freya_net_send(entry->sock, (const char *)data, length);
    return sent < 0 ? MBEDTLS_ERR_NET_SEND_FAILED : sent;
}

static int tls_bio_recv(void *context, unsigned char *data,
                        size_t length) {
    TlsEntry *entry = (TlsEntry *)context;
    int got;
    if (!tls_arm_deadline(entry)) {
        return MBEDTLS_ERR_NET_RECV_FAILED;
    }
    got = freya_net_recv(entry->sock, (char *)data, length);
    return got < 0 ? MBEDTLS_ERR_NET_RECV_FAILED : got;
}

/* Completes the handshake on first use. Returns 1 when the
   stream is established; on failure stores the diagnostic
   in the entry and returns 0, and every later call returns
   the same diagnostic without touching the socket. */
static int tls_ensure_handshake(TlsEntry *entry,
                                const char **error_out) {
    int code;
    if (entry->established) {
        return 1;
    }
    if (entry->failure[0] != '\0') {
        *error_out = tls_error_text(entry->failure);
        return 0;
    }
    freya_net_lock(&entry->server->handshake_lock);
    entry->handshake_deadline =
        freya_net_now_ms() + FREYA_TLS_HANDSHAKE_MS;
    code = mbedtls_ssl_handshake(&entry->ssl);
    while (code == MBEDTLS_ERR_SSL_WANT_READ ||
           code == MBEDTLS_ERR_SSL_WANT_WRITE) {
        code = mbedtls_ssl_handshake(&entry->ssl);
    }
    entry->handshake_deadline = 0;
    freya_net_set_timeouts(entry->sock, FREYA_TLS_TIMEOUT_MS);
    freya_net_unlock(&entry->server->handshake_lock);
    if (code != 0) {
        char detail[128];
        mbedtls_strerror(code, detail, sizeof detail);
        snprintf(entry->failure, sizeof entry->failure,
                 "tls handshake failed: %s", detail);
        *error_out = tls_error_text(entry->failure);
        return 0;
    }
    entry->established = 1;
    return 1;
}

/* ---------------------------------------------------------------- */
/* TLS handle API (include/freya/cpp_support.h). The VM dispatch
   and generated C++ programs share these exact semantics and
   error strings. */

int freya_tls_listen(int64_t port, const char *cert_pem,
                     const char *key_pem, int64_t *handle_out,
                     const char **error_out) {
    TlsServer *server;
    TlsEntry *entry = NULL;
    FreyaSocket sock;
    int handle;
    freya_net_init();
    if (port < 0 || port > 65535) {
        *error_out = freya_net_error_format(
            "tls listen on port %lld failed: port must be "
            "in 0..65535",
            (long long)port);
        return 0;
    }
    if (cert_pem == NULL || cert_pem[0] == '\0' ||
        key_pem == NULL || key_pem[0] == '\0') {
        *error_out =
            "tls listen requires an explicit certificate and "
            "key in PEM form; there is no implicit certificate "
            "discovery";
        return 0;
    }
    /* Validate before binding: a bad certificate or key is a
       startup error and must not leave a port bound. */
    server = tls_server_create(cert_pem, key_pem, error_out);
    if (server == NULL) {
        return 0;
    }
    sock = freya_net_listen_socket(port, "tls listen",
                                   error_out);
    if (sock == FREYA_INVALID_SOCKET) {
        tls_server_release(server);
        return 0;
    }
    handle = tls_store(1, sock, server, &entry);
    if (handle == 0) {
        freya_net_close(sock);
        tls_server_release(server);
        *error_out = freya_net_error_format(
            "tls listen on port %lld failed: too many open "
            "sockets",
            (long long)port);
        return 0;
    }
    *handle_out = handle;
    return 1;
}

int freya_tls_accept(int64_t listener, int64_t *handle_out,
                     const char **error_out) {
    TlsEntry *listener_entry = tls_lookup(listener, 1);
    TlsEntry *entry = NULL;
    TlsServer *server;
    FreyaSocket sock;
    int handle;
    int code;
    freya_net_init();
    if (listener_entry == NULL) {
        *error_out = freya_net_error_format(
            "tls accept failed: handle %lld is not an open "
            "listener",
            (long long)listener);
        return 0;
    }
    server = listener_entry->server;
    /* The stream holds its own reference from here, so the
       config survives the listener closing under it. */
    freya_net_lock(&tls_table_lock);
    server->refs++;
    freya_net_unlock(&tls_table_lock);
    sock = accept(listener_entry->sock, NULL, NULL);
    if (sock == FREYA_INVALID_SOCKET) {
        int os_code = freya_net_last_os_code();
        tls_server_release(server);
        *error_out = freya_net_error_format(
            "tls accept failed: %s",
            freya_net_os_error_text(os_code));
        return 0;
    }
    /* The same inactivity timeout as a TCP stream for
       read and write; the handshake itself runs under its
       own absolute deadline (tls_ensure_handshake). */
    freya_net_set_timeouts(sock, FREYA_TLS_TIMEOUT_MS);
    handle = tls_store(2, sock, server, &entry);
    if (handle == 0) {
        freya_net_close(sock);
        tls_server_release(server);
        *error_out =
            "tls accept failed: too many open sockets";
        return 0;
    }
    mbedtls_ssl_init(&entry->ssl);
    code = mbedtls_ssl_setup(&entry->ssl, &server->config);
    if (code != 0) {
        TlsEntry *closing = tls_begin_close(handle, NULL);
        if (closing != NULL) {
            TlsServer *closing_server = closing->server;
            mbedtls_ssl_free(&closing->ssl);
            freya_net_close(closing->sock);
            tls_finish_close(closing);
            tls_server_release(closing_server);
        }
        *error_out = tls_error("tls setup failed", code);
        return 0;
    }
    /* The entry is table-resident, so its address is stable
       for the stream's whole life. */
    mbedtls_ssl_set_bio(&entry->ssl, entry, tls_bio_send,
                        tls_bio_recv, NULL);
    *handle_out = handle;
    return 1;
}

int freya_tls_local_port(int64_t listener, int64_t *port_out,
                         const char **error_out) {
    TlsEntry *entry = tls_lookup(listener, 1);
    freya_net_init();
    if (entry == NULL) {
        *error_out = freya_net_error_format(
            "tls local_port failed: handle %lld is not an "
            "open listener",
            (long long)listener);
        return 0;
    }
    if (!freya_net_socket_local_port(entry->sock, port_out)) {
        int os_code = freya_net_last_os_code();
        *error_out = freya_net_error_format(
            "tls local_port failed: %s",
            freya_net_os_error_text(os_code));
        return 0;
    }
    return 1;
}

int freya_tls_read(int64_t handle, int64_t want,
                   char **data_out, size_t *length_out,
                   const char **error_out) {
    TlsEntry *entry = tls_lookup(handle, 2);
    char *buffer;
    int code;
    *data_out = NULL;
    *length_out = 0;
    if (entry == NULL) {
        *error_out = freya_net_error_format(
            "tls read failed: handle %lld is not an open "
            "stream",
            (long long)handle);
        return 0;
    }
    if (want < 0 || want > 1048576) {
        *error_out = freya_net_error_format(
            "tls read failed: byte count %lld is outside "
            "0..1048576",
            (long long)want);
        return 0;
    }
    if (!tls_ensure_handshake(entry, error_out)) {
        return 0;
    }
    buffer = (char *)malloc(want == 0 ? 1 : (size_t)want);
    if (buffer == NULL) {
        *error_out = "out of memory";
        return 0;
    }
    if (want == 0) {
        *data_out = buffer;
        return 1;
    }
    do {
        code = mbedtls_ssl_read(&entry->ssl,
                                (unsigned char *)buffer,
                                (size_t)want);
    } while (code == MBEDTLS_ERR_SSL_WANT_READ ||
             code == MBEDTLS_ERR_SSL_WANT_WRITE);
    if (code == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY ||
        code == MBEDTLS_ERR_SSL_CONN_EOF) {
        *data_out = buffer;
        *length_out = 0;
        return 1;
    }
    if (code < 0) {
        free(buffer);
        *error_out = tls_error("tls read failed", code);
        return 0;
    }
    *data_out = buffer;
    *length_out = (size_t)code;
    return 1;
}

int freya_tls_write(int64_t handle, const char *data,
                    size_t length, int64_t *sent_out,
                    const char **error_out) {
    TlsEntry *entry = tls_lookup(handle, 2);
    size_t sent = 0;
    if (entry == NULL) {
        *error_out = freya_net_error_format(
            "tls write failed: handle %lld is not an open "
            "stream",
            (long long)handle);
        return 0;
    }
    if (!tls_ensure_handshake(entry, error_out)) {
        return 0;
    }
    /* All bytes or Err: the record layer gives a partial
       count no meaning a caller could resume from, unlike
       one raw send. */
    while (sent < length) {
        int code = mbedtls_ssl_write(
            &entry->ssl, (const unsigned char *)data + sent,
            length - sent);
        if (code == MBEDTLS_ERR_SSL_WANT_READ ||
            code == MBEDTLS_ERR_SSL_WANT_WRITE) {
            continue;
        }
        if (code < 0) {
            *error_out = tls_error("tls write failed", code);
            return 0;
        }
        sent += (size_t)code;
    }
    *sent_out = (int64_t)sent;
    return 1;
}

void freya_tls_close(int64_t handle) {
    int kind = 0;
    TlsEntry *entry = tls_begin_close(handle, &kind);
    TlsServer *server;
    if (entry == NULL) {
        return;
    }
    server = entry->server;
    if (kind == 2) {
        if (entry->established) {
            /* Best effort: the peer may already be gone, and
               the socket timeout bounds a stalled one. A
               stream whose handshake failed gets no
               close_notify - there is no session to close,
               and plaintext must never answer a TLS port. */
            mbedtls_ssl_close_notify(&entry->ssl);
        }
        mbedtls_ssl_free(&entry->ssl);
    }
    freya_net_close_graceful(entry->sock);
    tls_finish_close(entry);
    tls_server_release(server);
}
