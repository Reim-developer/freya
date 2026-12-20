#define _POSIX_C_SOURCE 200809L

#include "vm/http_internal.h"

#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincrypt.h>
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

/* TLS over mbedTLS, as a session over a Conn. Certificate
 * verification is always required: there is no insecure
 * mode, and a failure to load trust roots is an error,
 * never a fallback. The same session type serves both
 * layers: TLS to an https:// proxy (verified against the
 * proxy host) and TLS to the https:// origin (verified
 * against the origin host, also inside a CONNECT tunnel or
 * a SOCKS tunnel, never against the proxy). Origin TLS
 * nests inside proxy TLS: a session started while a proxy
 * session is installed speaks through that session, and
 * the proxy session itself speaks to the raw socket. */

/* Loads trust roots into chain. Returns 1 when at least one
   root parsed. An explicit PEM bundle wins; then
   SSL_CERT_FILE; then the platform store. Verification is
   never weakened when loading fails: the caller turns 0
   into an error. */
static int load_trust_roots(mbedtls_x509_crt *chain,
                            const char *ca_pem) {
    const char *cert_file;
    if (ca_pem != NULL && ca_pem[0] != '\0') {
        /* mbedTLS wants the terminating NUL counted for PEM. */
        return mbedtls_x509_crt_parse(
                   chain, (const unsigned char *)ca_pem,
                   strlen(ca_pem) + 1) == 0;
    }
    cert_file = getenv("SSL_CERT_FILE");
    if (cert_file != NULL && cert_file[0] != '\0') {
        return mbedtls_x509_crt_parse_file(chain, cert_file) >= 0 &&
               chain->raw.p != NULL;
    }
#if defined(_WIN32)
    {
        HCERTSTORE store = CertOpenSystemStoreW(0, L"ROOT");
        PCCERT_CONTEXT context = NULL;
        int loaded = 0;
        if (store == NULL) {
            return 0;
        }
        while ((context = CertEnumCertificatesInStore(
                    store, context)) != NULL) {
            if (mbedtls_x509_crt_parse_der(
                    chain, context->pbCertEncoded,
                    context->cbCertEncoded) == 0) {
                loaded++;
            }
        }
        CertCloseStore(store, 0);
        return loaded > 0;
    }
#else
    {
        static const char *const candidates[] = {
            "/etc/ssl/certs/ca-certificates.crt", /* Debian, Ubuntu */
            "/etc/pki/tls/certs/ca-bundle.crt",   /* Fedora, RHEL */
            "/etc/ssl/cert.pem",                  /* macOS, OpenBSD */
            "/etc/pki/tls/cert.pem",
            "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",
            "/usr/local/etc/openssl@3/cert.pem", /* Homebrew */
            "/opt/homebrew/etc/ca-certificates/cert.pem",
        };
        size_t i;
        for (i = 0; i < sizeof candidates / sizeof candidates[0];
             i++) {
            if (mbedtls_x509_crt_parse_file(chain, candidates[i]) >=
                    0 &&
                chain->raw.p != NULL) {
                return 1;
            }
            mbedtls_x509_crt_free(chain);
            mbedtls_x509_crt_init(chain);
        }
        return 0;
    }
#endif
}

/* One TLS session. Invariant: every context stays alive for
   the session's whole life, because the ssl context borrows
   the config, chain, and drbg; freya_http_tls_free releases
   them in reverse order. The Conn is borrowed, not owned.

   Layer invariant: through_proxy and drain_pending are
   captured when the session starts. A proxy session speaks
   to the raw socket only and never drains pending, because
   pending bytes are origin-layer bytes overread past the
   CONNECT response. An origin session drains pending first
   (the same overread, through a plain CONNECT tunnel or a
   proxy TLS session alike), then speaks through the proxy
   session when one is set and the raw socket otherwise.
   The BIO must never dispatch on conn->tls at call time:
   once the proxy session is installed there, its own BIO
   would recurse into itself. */
struct FreyaHttpTls {
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_x509_crt chain;
    mbedtls_x509_crt client_cert;
    mbedtls_pk_context client_key;
    mbedtls_ssl_config config;
    mbedtls_ssl_context ssl;
    Conn *conn;
    int through_proxy;
    int drain_pending;
    int established;
};

static int tls_bio_send(void *context, const unsigned char *data,
                        size_t length) {
    FreyaHttpTls *tls = (FreyaHttpTls *)context;
    if (length > 65536) {
        length = 65536;
    }
    if (tls->through_proxy) {
        if (tls->conn->nonblocking) {
            int sent = freya_http_tls_send_some(
                tls->conn->tls, (const char *)data, length);
            return sent == -2 ? MBEDTLS_ERR_SSL_WANT_WRITE : sent;
        }
        {
            int sent = freya_http_tls_send_all(tls->conn->tls,
                                               (const char *)data,
                                               length);
            return sent ? (int)length
                        : MBEDTLS_ERR_NET_SEND_FAILED;
        }
    }
    {
        int sent;
        if (!freya_http_conn_arm_timeout(tls->conn)) {
            return MBEDTLS_ERR_NET_SEND_FAILED;
        }
        sent = freya_net_send(tls->conn->sock,
                              (const char *)data, length);
        if (sent < 0 && tls->conn->nonblocking &&
            freya_net_last_would_block()) {
            return MBEDTLS_ERR_SSL_WANT_WRITE;
        }
        if (sent < 0) {
            if (tls->conn->timed_out == 0 &&
                freya_http_deadline_passed(&tls->conn->timing)) {
                tls->conn->timed_out = 2;
            } else if (tls->conn->timed_out == 0 &&
                       freya_net_last_timed_out()) {
                tls->conn->timed_out = 1;
            }
            return MBEDTLS_ERR_NET_SEND_FAILED;
        }
        return sent;
    }
}

static int tls_bio_recv(void *context, unsigned char *data,
                        size_t length) {
    FreyaHttpTls *tls = (FreyaHttpTls *)context;
    Conn *conn = tls->conn;
    int got;
    if (tls->drain_pending &&
        conn->pending_at < conn->pending_length) {
        size_t available = conn->pending_length - conn->pending_at;
        size_t take = available < length ? available : length;
        memcpy(data, conn->pending + conn->pending_at, take);
        conn->pending_at += take;
        got = (int)take;
    } else if (tls->through_proxy) {
        got = conn->nonblocking
                  ? freya_http_tls_recv_some(conn->tls,
                                             (char *)data, length)
                  : freya_http_tls_recv(conn->tls, (char *)data,
                                        length);
        if (got == -2) {
            return MBEDTLS_ERR_SSL_WANT_READ;
        }
    } else {
        if (!freya_http_conn_arm_timeout(conn)) {
            return MBEDTLS_ERR_NET_RECV_FAILED;
        }
        got = freya_net_recv(conn->sock, (char *)data, length);
        if (got < 0 && conn->nonblocking &&
            freya_net_last_would_block()) {
            return MBEDTLS_ERR_SSL_WANT_READ;
        }
        if (got < 0 && conn->timed_out == 0) {
            if (freya_http_deadline_passed(&conn->timing)) {
                conn->timed_out = 2;
            } else if (freya_net_last_timed_out()) {
                conn->timed_out = 1;
            }
        }
    }
    if (got < 0) {
        return MBEDTLS_ERR_NET_RECV_FAILED;
    }
    return got;
}

static char *tls_error(const char *what, int code) {
    char detail[128];
    char buffer[256];
    mbedtls_strerror(code, detail, sizeof detail);
    snprintf(buffer, sizeof buffer, "%s: %s", what, detail);
    return freya_http_dup_error(buffer);
}

FreyaHttpTls *freya_http_tls_connect(Conn *conn, const char *host,
                                     const char *ca_pem,
                                     const char **alpn,
                                     const char *client_cert_pem,
                                     const char *client_key_pem,
                                     char **error_out) {
    FreyaHttpTls *tls =
        (FreyaHttpTls *)calloc(1, sizeof *tls);
    int code;
    if (tls == NULL) {
        *error_out = freya_http_dup_error("out of memory");
        return NULL;
    }
    mbedtls_entropy_init(&tls->entropy);
    mbedtls_ctr_drbg_init(&tls->drbg);
    mbedtls_x509_crt_init(&tls->chain);
    mbedtls_x509_crt_init(&tls->client_cert);
    mbedtls_pk_init(&tls->client_key);
    mbedtls_ssl_config_init(&tls->config);
    mbedtls_ssl_init(&tls->ssl);

    code = mbedtls_ctr_drbg_seed(&tls->drbg, mbedtls_entropy_func,
                                 &tls->entropy,
                                 (const unsigned char *)"freya-https",
                                 11);
    if (code != 0) {
        *error_out = tls_error("https rng setup failed", code);
        goto fail;
    }
    if (!load_trust_roots(&tls->chain, ca_pem)) {
        *error_out = freya_http_dup_error(
            ca_pem != NULL && ca_pem[0] != '\0'
                ? "https CA bundle did not parse"
                : "https: no system CA roots found; set "
                  "SSL_CERT_FILE or pass an explicit CA bundle "
                  "with std.https_get_ca");
        goto fail;
    }
    code = mbedtls_ssl_config_defaults(&tls->config,
                                       MBEDTLS_SSL_IS_CLIENT,
                                       MBEDTLS_SSL_TRANSPORT_STREAM,
                                       MBEDTLS_SSL_PRESET_DEFAULT);
    if (code != 0) {
        *error_out = tls_error("https setup failed", code);
        goto fail;
    }
    mbedtls_ssl_conf_authmode(&tls->config,
                              MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&tls->config, &tls->chain, NULL);
    mbedtls_ssl_conf_rng(&tls->config, mbedtls_ctr_drbg_random,
                         &tls->drbg);
    mbedtls_ssl_conf_min_tls_version(&tls->config,
                                     MBEDTLS_SSL_VERSION_TLS1_2);
    if (alpn != NULL) {
        code = mbedtls_ssl_conf_alpn_protocols(&tls->config, alpn);
        if (code != 0) {
            *error_out = tls_error("https setup failed", code);
            goto fail;
        }
    }
    if (client_cert_pem != NULL && client_cert_pem[0] != '\0') {
        if (mbedtls_x509_crt_parse(
                &tls->client_cert,
                (const unsigned char *)client_cert_pem,
                strlen(client_cert_pem) + 1) != 0) {
            *error_out = freya_http_dup_error(
                "client certificate did not parse");
            goto fail;
        }
        if (mbedtls_pk_parse_key(
                &tls->client_key,
                (const unsigned char *)client_key_pem,
                strlen(client_key_pem) + 1, NULL, 0,
                mbedtls_ctr_drbg_random, &tls->drbg) != 0) {
            *error_out =
                freya_http_dup_error("client key did not parse");
            goto fail;
        }
        code = mbedtls_ssl_conf_own_cert(&tls->config,
                                         &tls->client_cert,
                                         &tls->client_key);
        if (code != 0) {
            *error_out = tls_error(
                "client certificate and key do not match", code);
            goto fail;
        }
    }
    code = mbedtls_ssl_setup(&tls->ssl, &tls->config);
    if (code != 0) {
        *error_out = tls_error("https setup failed", code);
        goto fail;
    }
    /* SNI and the hostname check share the expected name. An
       IP literal is checked against the certificate IP
       SANs. */
    code = mbedtls_ssl_set_hostname(&tls->ssl, host);
    if (code != 0) {
        *error_out = tls_error("https setup failed", code);
        goto fail;
    }
    tls->conn = conn;
    tls->through_proxy = conn->tls != NULL;
    /* Pending is set only by the CONNECT header read, which
       happens before an origin session starts and after a
       proxy session starts, so this snapshot separates the
       two layers exactly. */
    tls->drain_pending =
        tls->through_proxy || conn->pending_length > 0;
    mbedtls_ssl_set_bio(&tls->ssl, tls, tls_bio_send, tls_bio_recv,
                        NULL);
    while ((code = mbedtls_ssl_handshake(&tls->ssl)) != 0) {
        if (code != MBEDTLS_ERR_SSL_WANT_READ &&
            code != MBEDTLS_ERR_SSL_WANT_WRITE) {
            uint32_t flags =
                mbedtls_ssl_get_verify_result(&tls->ssl);
            if (flags != 0 && flags != UINT32_MAX) {
                char verify[256];
                char buffer[384];
                mbedtls_x509_crt_verify_info(verify, sizeof verify,
                                             "", flags);
                snprintf(buffer, sizeof buffer,
                         "https certificate verification failed: %s",
                         verify);
                *error_out = freya_http_dup_error(buffer);
            } else if (conn->timed_out != 0) {
                *error_out = freya_http_dup_error(
                    freya_http_timeout_message(conn->timed_out));
            } else {
                *error_out = tls_error("https handshake failed",
                                       code);
            }
            goto fail;
        }
    }
    if (mbedtls_ssl_get_verify_result(&tls->ssl) != 0) {
        *error_out = freya_http_dup_error(
            "https certificate verification failed");
        goto fail;
    }
    tls->established = 1;
    return tls;
fail:
    freya_http_tls_free(tls);
    return NULL;
}

int freya_http_tls_send_some(FreyaHttpTls *tls, const char *data,
                             size_t length) {
    int code = mbedtls_ssl_write(&tls->ssl,
                                 (const unsigned char *)data,
                                 length);
    if (code == MBEDTLS_ERR_SSL_WANT_READ ||
        code == MBEDTLS_ERR_SSL_WANT_WRITE) {
        return -2;
    }
    return code < 0 ? -1 : code;
}

int freya_http_tls_recv_some(FreyaHttpTls *tls, char *data,
                             size_t length) {
    int code = mbedtls_ssl_read(&tls->ssl, (unsigned char *)data,
                                length);
    if (code == MBEDTLS_ERR_SSL_WANT_READ ||
        code == MBEDTLS_ERR_SSL_WANT_WRITE) {
        return -2;
    }
    if (code == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
        return 0;
    }
    return code < 0 ? -1 : code;
}

int freya_http_tls_send_all(FreyaHttpTls *tls, const char *data,
                            size_t length) {
    size_t sent = 0;
    while (sent < length) {
        int code = mbedtls_ssl_write(
            &tls->ssl, (const unsigned char *)data + sent,
            length - sent);
        if (code == MBEDTLS_ERR_SSL_WANT_READ ||
            code == MBEDTLS_ERR_SSL_WANT_WRITE) {
            continue;
        }
        if (code < 0) {
            return 0;
        }
        sent += (size_t)code;
    }
    return 1;
}

int freya_http_tls_recv(FreyaHttpTls *tls, char *data,
                        size_t length) {
    for (;;) {
        int code = mbedtls_ssl_read(&tls->ssl,
                                    (unsigned char *)data, length);
        if (code == MBEDTLS_ERR_SSL_WANT_READ ||
            code == MBEDTLS_ERR_SSL_WANT_WRITE) {
            continue;
        }
        if (code == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
            return 0;
        }
        if (code < 0) {
            return -1;
        }
        return code;
    }
}

void freya_http_tls_free(FreyaHttpTls *tls) {
    if (tls == NULL) {
        return;
    }
    if (tls->established) {
        mbedtls_ssl_close_notify(&tls->ssl);
    }
    mbedtls_ssl_free(&tls->ssl);
    mbedtls_ssl_config_free(&tls->config);
    mbedtls_pk_free(&tls->client_key);
    mbedtls_x509_crt_free(&tls->client_cert);
    mbedtls_x509_crt_free(&tls->chain);
    mbedtls_ctr_drbg_free(&tls->drbg);
    mbedtls_entropy_free(&tls->entropy);
    free(tls);
}

const char *freya_http_tls_alpn(FreyaHttpTls *tls) {
    return mbedtls_ssl_get_alpn_protocol(&tls->ssl);
}
