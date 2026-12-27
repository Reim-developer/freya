#define _POSIX_C_SOURCE 200809L

#include "net/net_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

/* ares.h names fd_set and SOCKET in its declarations, so
   the platform socket headers above come first. */
#include <ares.h>

/* Name resolution and connection establishment for the TCP
 * handle API. The socket table and TCP handle API live in
 * net.c.
 *
 * DNS resolution is c-ares, never hand-rolled: this file is
 * the thin explicit wrapper over it. Freya owns the API
 * shape, the 30 second budget shared by resolution and
 * connection establishment, deadline cancellation, error
 * mapping, and trying every resolved address in order.
 * c-ares owns the resolver protocol and configuration: it
 * reads the hosts file and the system DNS configuration
 * (resolv.conf on POSIX, the adapter configuration on
 * Windows) for each resolution, so configuration changes
 * and VPN transitions are picked up without a restart.
 * The system name-service switch is bypassed: NSS modules,
 * mDNS, and other getaddrinfo-only sources do not answer
 * here. See docs/stdlib/tcp.md for the documented
 * boundary.
 *
 * Resolution is asynchronous inside c-ares and driven from
 * the calling thread: c-ares reports its sockets through
 * the socket-state callback, this file waits on them with
 * poll (select on Windows) bounded by the caller's
 * deadline, and hands readiness back through
 * ares_process_fds. No helper thread is spawned and no
 * blocking system resolver call is made, so the deadline
 * is exact: on expiry the query is cancelled with
 * ares_cancel and the channel destroyed, leaving no
 * abandoned work behind. Numeric literals never reach
 * c-ares: they are parsed locally and cannot touch the
 * network. */

#define FREYA_SOCKET_TIMEOUT_MS 30000
#define FREYA_RESOLVE_MAX_SOCKETS 64

/* ares_library_init is process-wide and must run once,
   before the first channel; the lock also orders it
   against concurrent first resolutions on other threads.
   Winsock is already initialized by freya_net_init before
   any resolution starts. */
static FreyaNetLock ares_init_lock = FREYA_NET_LOCK_INIT;
static int ares_initialized;
static int ares_init_failed;

static int ares_ensure_initialized(void) {
    int ok;
    freya_net_lock(&ares_init_lock);
    if (!ares_initialized && !ares_init_failed) {
        if (ares_library_init(ARES_LIB_INIT_ALL) ==
            ARES_SUCCESS) {
            ares_initialized = 1;
        } else {
            ares_init_failed = 1;
        }
    }
    ok = ares_initialized;
    freya_net_unlock(&ares_init_lock);
    return ok;
}

typedef struct {
    ares_socket_t fd;
    int readable;
    int writable;
} ResolveSocket;

typedef struct {
    int done;
    int status;
    struct ares_addrinfo *result;
    ResolveSocket sockets[FREYA_RESOLVE_MAX_SOCKETS];
    int socket_count;
    int socket_overflow;
} ResolveState;

/* c-ares reports every socket it opens, changes, and
   closes here. The channel is only ever driven from the
   resolving thread, so the table needs no lock. A socket
   reported neither readable nor writable is closed. */
static void resolve_sock_state(void *data, ares_socket_t fd,
                               int readable, int writable) {
    ResolveState *state = (ResolveState *)data;
    int i;
    for (i = 0; i < state->socket_count; i++) {
        if (state->sockets[i].fd == fd) {
            if (!readable && !writable) {
                state->socket_count--;
                state->sockets[i] =
                    state->sockets[state->socket_count];
            } else {
                state->sockets[i].readable = readable;
                state->sockets[i].writable = writable;
            }
            return;
        }
    }
    if (!readable && !writable) {
        return;
    }
    if (state->socket_count >= FREYA_RESOLVE_MAX_SOCKETS) {
        state->socket_overflow = 1;
        return;
    }
    state->sockets[state->socket_count].fd = fd;
    state->sockets[state->socket_count].readable = readable;
    state->sockets[state->socket_count].writable = writable;
    state->socket_count++;
}

static void resolve_callback(void *arg, int status,
                             int timeouts,
                             struct ares_addrinfo *result) {
    ResolveState *state = (ResolveState *)arg;
    (void)timeouts;
    state->done = 1;
    state->status = status;
    state->result = result;
}

/* Waits up to wait_ms for c-ares socket readiness and
   hands the ready set back to c-ares. With no sockets to
   wait on it waits only briefly before letting c-ares
   process: a channel may queue its first query until
   ares_process_fds runs (the Windows event system does),
   and sleeping to the deadline would starve it. */
static void resolve_wait(ares_channel_t *channel,
                         ResolveState *state, int64_t wait_ms) {
    ares_fd_events_t events[FREYA_RESOLVE_MAX_SOCKETS];
    int event_count = 0;
    int i;
#if defined(_WIN32)
    if (state->socket_count > 0) {
        fd_set read_set;
        fd_set write_set;
        struct timeval timeout;
        int ready;
        FD_ZERO(&read_set);
        FD_ZERO(&write_set);
        for (i = 0; i < state->socket_count; i++) {
            if (state->sockets[i].readable) {
                FD_SET(state->sockets[i].fd, &read_set);
            }
            if (state->sockets[i].writable) {
                FD_SET(state->sockets[i].fd, &write_set);
            }
        }
        timeout.tv_sec = (long)(wait_ms / 1000);
        timeout.tv_usec = (long)(wait_ms % 1000) * 1000;
        ready = select(0, &read_set, &write_set, NULL,
                       &timeout);
        if (ready > 0) {
            for (i = 0; i < state->socket_count; i++) {
                unsigned int mask = ARES_FD_EVENT_NONE;
                if (FD_ISSET(state->sockets[i].fd, &read_set)) {
                    mask |= ARES_FD_EVENT_READ;
                }
                if (FD_ISSET(state->sockets[i].fd,
                             &write_set)) {
                    mask |= ARES_FD_EVENT_WRITE;
                }
                if (mask != ARES_FD_EVENT_NONE) {
                    events[event_count].fd =
                        state->sockets[i].fd;
                    events[event_count].events = mask;
                    event_count++;
                }
            }
        }
    } else if (wait_ms > 0) {
        Sleep(wait_ms > 10 ? 10 : (DWORD)wait_ms);
    }
#else
    if (state->socket_count > 0) {
        struct pollfd poll_fds[FREYA_RESOLVE_MAX_SOCKETS];
        int ready;
        for (i = 0; i < state->socket_count; i++) {
            poll_fds[i].fd = state->sockets[i].fd;
            poll_fds[i].events = 0;
            if (state->sockets[i].readable) {
                poll_fds[i].events |= POLLIN;
            }
            if (state->sockets[i].writable) {
                poll_fds[i].events |= POLLOUT;
            }
            poll_fds[i].revents = 0;
        }
        do {
            ready = poll(poll_fds, (nfds_t)state->socket_count,
                         wait_ms > 3600000 ? 3600000
                                            : (int)wait_ms);
        } while (ready < 0 && errno == EINTR);
        if (ready > 0) {
            for (i = 0; i < state->socket_count; i++) {
                unsigned int mask = ARES_FD_EVENT_NONE;
                if (poll_fds[i].revents &
                    (POLLIN | POLLERR | POLLHUP)) {
                    mask |= ARES_FD_EVENT_READ;
                }
                if (poll_fds[i].revents & POLLOUT) {
                    mask |= ARES_FD_EVENT_WRITE;
                }
                if (mask != ARES_FD_EVENT_NONE) {
                    events[event_count].fd =
                        state->sockets[i].fd;
                    events[event_count].events = mask;
                    event_count++;
                }
            }
        }
    } else if (wait_ms > 0) {
        poll(NULL, 0, wait_ms > 10 ? 10 : (int)wait_ms);
    }
#endif
    ares_process_fds(channel, event_count > 0 ? events : NULL,
                     (size_t)event_count, ARES_PROCESS_FLAG_NONE);
}

/* Resolves host for port through c-ares, waiting no later
   than deadline_ms (freya_net_now_ms scale). servers_csv
   is NULL in production, where c-ares reads the system
   configuration; the regression suite passes an explicit
   server list to stand a silent nameserver in front of
   the deadline. On success returns 1 with an
   ares_freeaddrinfo-owned result. On failure returns 0
   with a message in *error_out; *timed_out_out is 1 when
   the deadline expired during resolution, in which case
   the in-flight query was cancelled, and 0 otherwise. */
static int resolve_bounded(const char *host, int port,
                           int64_t deadline_ms,
                           const char *servers_csv, int use_tcp,
                           struct ares_addrinfo **out,
                           const char **error_out,
                           int *timed_out_out) {
    char port_text[16];
    struct ares_options options;
    struct ares_addrinfo_hints hints;
    ares_channel_t *channel = NULL;
    ResolveState state;
    int status;
    *out = NULL;
    *timed_out_out = 0;
    if (deadline_ms <= freya_net_now_ms()) {
        *timed_out_out = 1;
        *error_out = "dns resolution timeout exceeded";
        return 0;
    }
    if (!ares_ensure_initialized()) {
        *error_out = "cannot initialize networking";
        return 0;
    }
    memset(&state, 0, sizeof state);
    memset(&options, 0, sizeof options);
    options.sock_state_cb = resolve_sock_state;
    options.sock_state_cb_data = &state;
    options.flags = use_tcp ? ARES_FLAG_USEVC : 0;
    status = ares_init_options(
        &channel, &options,
        ARES_OPT_SOCK_STATE_CB |
            (use_tcp ? ARES_OPT_FLAGS : 0));
    if (status != ARES_SUCCESS) {
        *error_out = status == ARES_ENOMEM
                         ? "out of memory"
                         : freya_net_error_format(
                               "cannot resolve host '%s': %s",
                               host, ares_strerror(status));
        return 0;
    }
    if (servers_csv != NULL) {
        status = ares_set_servers_ports_csv(channel,
                                            servers_csv);
        if (status != ARES_SUCCESS) {
            ares_destroy(channel);
            *error_out = freya_net_error_format(
                "cannot resolve host '%s': %s", host,
                ares_strerror(status));
            return 0;
        }
    }
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(port_text, sizeof port_text, "%d", port);
    ares_getaddrinfo(channel, host, port_text, &hints,
                     resolve_callback, &state);
    while (!state.done) {
        int64_t remaining = deadline_ms - freya_net_now_ms();
        struct timeval max_wait;
        struct timeval wait_storage;
        struct timeval *wait;
        int64_t wait_ms;
        if (remaining <= 0 || state.socket_overflow) {
            /* Deadline expiry cancels the in-flight query;
               the callback runs synchronously from
               ares_cancel, so no caller state is touched
               after this returns. Overflow fails the same
               way rather than waiting on a socket set
               c-ares cannot fully report. */
            int overflow = state.socket_overflow;
            ares_cancel(channel);
            ares_destroy(channel);
            if (state.result != NULL) {
                ares_freeaddrinfo(state.result);
            }
            if (overflow) {
                *error_out = freya_net_error_format(
                    "cannot resolve host '%s': too many "
                    "resolver sockets",
                    host);
            } else {
                *timed_out_out = 1;
                *error_out = "dns resolution timeout exceeded";
            }
            return 0;
        }
        max_wait.tv_sec = (long)(remaining / 1000);
        max_wait.tv_usec = (long)(remaining % 1000) * 1000;
        wait = ares_timeout(channel, &max_wait, &wait_storage);
        wait_ms = (int64_t)wait->tv_sec * 1000 +
                  (wait->tv_usec + 999) / 1000;
        if (wait_ms > remaining) {
            wait_ms = remaining;
        }
        resolve_wait(channel, &state, wait_ms);
    }
    ares_destroy(channel);
    if (state.status != ARES_SUCCESS || state.result == NULL ||
        state.result->nodes == NULL) {
        if (state.result != NULL) {
            ares_freeaddrinfo(state.result);
        }
        *error_out =
            state.status != ARES_SUCCESS
                ? freya_net_error_format(
                      "cannot resolve host '%s': %s", host,
                      ares_strerror(state.status))
                : freya_net_error_format(
                      "cannot resolve host '%s': "
                      "no addresses returned",
                      host);
        return 0;
    }
    *out = state.result;
    return 1;
}

/* Parses a numeric IPv4 or IPv6 literal into address.
   Returns the address length, or 0 when host is not a
   literal and name resolution owns it. Shorthand forms
   the system resolver accepted through inet_aton parsing
   (127.1 and friends) are not literals here; they go to
   c-ares as names. */
static int parse_literal(const char *host, int port,
                         struct sockaddr_storage *address) {
    struct sockaddr_in *in = (struct sockaddr_in *)address;
    struct sockaddr_in6 *in6 = (struct sockaddr_in6 *)address;
    memset(address, 0, sizeof *address);
#if defined(_WIN32)
    if (InetPtonA(AF_INET, host, &in->sin_addr) == 1) {
        in->sin_family = AF_INET;
        in->sin_port = htons((unsigned short)port);
        return (int)sizeof *in;
    }
    if (InetPtonA(AF_INET6, host, &in6->sin6_addr) == 1) {
        in6->sin6_family = AF_INET6;
        in6->sin6_port = htons((unsigned short)port);
        return (int)sizeof *in6;
    }
#else
    if (inet_pton(AF_INET, host, &in->sin_addr) == 1) {
        in->sin_family = AF_INET;
        in->sin_port = htons((unsigned short)port);
        return (int)sizeof *in;
    }
    if (inet_pton(AF_INET6, host, &in6->sin6_addr) == 1) {
        in6->sin6_family = AF_INET6;
        in6->sin6_port = htons((unsigned short)port);
        return (int)sizeof *in6;
    }
#endif
    return 0;
}

/* One connection attempt to address, bounded by wait_ms.
   Returns the connected socket, or FREYA_INVALID_SOCKET
   with *timed_out_out set when the budget expired and
   *os_code_out carrying the platform reason otherwise. */
static FreyaSocket connect_one(const struct sockaddr *address,
                               int address_length, int family,
                               int64_t wait_ms, int *timed_out_out,
                               int *os_code_out) {
    FreyaSocket sock;
    int connected;
    *timed_out_out = 0;
    sock = socket(family, SOCK_STREAM, 0);
    if (sock == FREYA_INVALID_SOCKET) {
        *os_code_out = freya_net_last_os_code();
        return FREYA_INVALID_SOCKET;
    }
    if (!freya_net_set_nonblocking(sock, 1)) {
        *os_code_out = freya_net_last_os_code();
        freya_net_close(sock);
        return FREYA_INVALID_SOCKET;
    }
    if (connect(sock, address, address_length) == 0) {
        connected = 1;
    }
#if defined(_WIN32)
    else if (WSAGetLastError() == WSAEWOULDBLOCK) {
        connected = freya_net_wait_connected(sock, wait_ms);
    }
#else
    else if (errno == EINPROGRESS) {
        connected = freya_net_wait_connected(sock, wait_ms);
    }
#endif
    else {
        connected = 0;
    }
    if (connected == 1 && freya_net_set_nonblocking(sock, 0)) {
        return sock;
    }
    if (connected < 0) {
        *timed_out_out = 1;
    } else {
        *os_code_out = freya_net_last_os_code();
    }
    freya_net_close(sock);
    return FREYA_INVALID_SOCKET;
}

FreyaSocket freya_net_connect(const char *host, int port,
                              const char **error_out) {
    struct sockaddr_storage literal;
    struct ares_addrinfo *addresses = NULL;
    struct ares_addrinfo_node *node;
    FreyaSocket sock = FREYA_INVALID_SOCKET;
    int64_t deadline =
        freya_net_now_ms() + FREYA_SOCKET_TIMEOUT_MS;
    int literal_length;
    int timed_out = 0;
    int last_os_code = 0;
    if (!freya_net_init()) {
        *error_out = "cannot initialize networking";
        return FREYA_INVALID_SOCKET;
    }
    literal_length = parse_literal(host, port, &literal);
    if (literal_length > 0) {
        sock = connect_one((struct sockaddr *)&literal,
                           literal_length, literal.ss_family,
                           FREYA_SOCKET_TIMEOUT_MS, &timed_out,
                           &last_os_code);
    } else {
        int resolve_timed_out = 0;
        if (!resolve_bounded(host, port, deadline, NULL, 0,
                             &addresses, error_out,
                             &resolve_timed_out)) {
            return FREYA_INVALID_SOCKET;
        }
        for (node = addresses->nodes; node != NULL;
             node = node->ai_next) {
            int64_t wait = deadline - freya_net_now_ms();
            if (wait <= 0) {
                timed_out = 1;
                break;
            }
            sock = connect_one(node->ai_addr,
                               (int)node->ai_addrlen,
                               node->ai_family, wait, &timed_out,
                               &last_os_code);
            if (sock != FREYA_INVALID_SOCKET || timed_out) {
                break;
            }
        }
        ares_freeaddrinfo(addresses);
    }
    if (sock == FREYA_INVALID_SOCKET) {
        /* The timeout text is a documented exact string
           (docs/stdlib/tcp.md); the refusal path names the
           target and the OS reason. */
        *error_out =
            timed_out ? "connect timeout exceeded"
            : last_os_code != 0
                ? freya_net_error_format(
                      "connect to %s:%d failed: %s", host, port,
                      freya_net_os_error_text(last_os_code))
                : freya_net_error_format(
                      "connect to %s:%d failed", host, port);
    } else {
        freya_net_set_timeouts(sock, FREYA_SOCKET_TIMEOUT_MS);
    }
    return sock;
}

int freya_net_resolve_for_test(const char *host, int64_t port,
                               int64_t deadline_ms,
                               const char *servers_csv, int use_tcp,
                               int64_t *address_count_out,
                               const char **error_out,
                               int *timed_out_out) {
    struct sockaddr_storage literal;
    struct ares_addrinfo *addresses = NULL;
    struct ares_addrinfo_node *node;
    int64_t count = 0;
    *address_count_out = 0;
    *timed_out_out = 0;
    if (!freya_net_init()) {
        *error_out = "cannot initialize networking";
        return 0;
    }
    if (parse_literal(host, (int)port, &literal) > 0) {
        *address_count_out = 1;
        return 1;
    }
    if (!resolve_bounded(host, (int)port, deadline_ms,
                         servers_csv, use_tcp, &addresses,
                         error_out,
                         timed_out_out)) {
        return 0;
    }
    for (node = addresses->nodes; node != NULL;
         node = node->ai_next) {
        count++;
    }
    ares_freeaddrinfo(addresses);
    *address_count_out = count;
    return 1;
}

/* ---------------------------------------------------------------- */
/* Async connect pieces (net_internal.h): resolution is the
   same c-ares path as the synchronous connect, run by the
   caller on a threadpool thread so the event loop never
   parks on DNS; connection establishment itself is one
   nonblocking attempt at a time, polled by the reactor. */

_Static_assert(sizeof(struct sockaddr_storage) <=
                   sizeof(((FreyaResolvedAddress *)0)->storage),
               "resolved address storage holds a sockaddr_storage");

int freya_net_resolve_addresses(const char *host, int64_t port,
                                int64_t deadline_ms,
                                FreyaResolvedAddress **list_out,
                                size_t *count_out, int *is_literal,
                                const char **error_out) {
    struct sockaddr_storage literal;
    struct ares_addrinfo *addresses = NULL;
    struct ares_addrinfo_node *node;
    FreyaResolvedAddress *list;
    size_t count = 0;
    size_t at = 0;
    int literal_length;
    int resolve_timed_out = 0;
    *list_out = NULL;
    *count_out = 0;
    *is_literal = 0;
    if (!freya_net_init()) {
        *error_out = "cannot initialize networking";
        return 0;
    }
    literal_length = parse_literal(host, (int)port, &literal);
    if (literal_length > 0) {
        list = (FreyaResolvedAddress *)malloc(sizeof *list);
        if (list == NULL) {
            *error_out = "out of memory";
            return 0;
        }
        memset(list, 0, sizeof *list);
        memcpy(list->storage, &literal, (size_t)literal_length);
        list->length = literal_length;
        list->family = literal.ss_family;
        *list_out = list;
        *count_out = 1;
        *is_literal = 1;
        return 1;
    }
    if (!resolve_bounded(host, (int)port, deadline_ms, NULL, 0,
                         &addresses, error_out,
                         &resolve_timed_out)) {
        return 0;
    }
    for (node = addresses->nodes; node != NULL;
         node = node->ai_next) {
        count++;
    }
    list = (FreyaResolvedAddress *)malloc(
        (count == 0 ? 1 : count) * sizeof *list);
    if (list == NULL) {
        ares_freeaddrinfo(addresses);
        *error_out = "out of memory";
        return 0;
    }
    for (node = addresses->nodes; node != NULL;
         node = node->ai_next) {
        memset(&list[at], 0, sizeof list[at]);
        if (node->ai_addrlen <= sizeof list[at].storage) {
            memcpy(list[at].storage, node->ai_addr,
                   node->ai_addrlen);
            list[at].length = (int)node->ai_addrlen;
            list[at].family = node->ai_family;
            at++;
        }
    }
    ares_freeaddrinfo(addresses);
    if (at == 0) {
        free(list);
        *error_out = freya_net_error_format(
            "cannot resolve host '%s': no addresses returned",
            host);
        return 0;
    }
    *list_out = list;
    *count_out = at;
    return 1;
}

int freya_net_connect_start(const FreyaResolvedAddress *address,
                            FreyaSocket *sock_out,
                            int *os_code_out) {
    FreyaSocket sock;
    *sock_out = FREYA_INVALID_SOCKET;
    *os_code_out = 0;
    sock = socket(address->family, SOCK_STREAM, 0);
    if (sock == FREYA_INVALID_SOCKET) {
        *os_code_out = freya_net_last_os_code();
        return -1;
    }
    if (!freya_net_set_nonblocking(sock, 1)) {
        *os_code_out = freya_net_last_os_code();
        freya_net_close(sock);
        return -1;
    }
    if (connect(sock, (const struct sockaddr *)address->storage,
                address->length) == 0) {
        *sock_out = sock;
        return 1;
    }
#if defined(_WIN32)
    if (WSAGetLastError() == WSAEWOULDBLOCK) {
        *sock_out = sock;
        return 0;
    }
#else
    if (errno == EINPROGRESS) {
        *sock_out = sock;
        return 0;
    }
#endif
    *os_code_out = freya_net_last_os_code();
    freya_net_close(sock);
    return -1;
}

int freya_net_connect_check(FreyaSocket sock, int *os_code_out) {
    int error = 0;
#if defined(_WIN32)
    int error_length = (int)sizeof error;
#else
    socklen_t error_length = sizeof error;
#endif
    *os_code_out = 0;
    if (getsockopt(sock, SOL_SOCKET, SO_ERROR, (char *)&error,
                   &error_length) != 0) {
        *os_code_out = freya_net_last_os_code();
        return 0;
    }
    if (error != 0) {
        *os_code_out = error;
        return 0;
    }
    return 1;
}

int freya_net_host_is_literal(const char *host, int64_t port) {
    struct sockaddr_storage literal;
    return host != NULL &&
           parse_literal(host, (int)port, &literal) > 0;
}
