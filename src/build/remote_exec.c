#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "build/declared_internal.h"
#include "build/native_internal.h"
#include "build/remote_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "freya/cpp_support.h"

/* Remote execution client: hermetic action dispatch to
   an explicitly declared worker, and nothing else.
   The worker address comes from build.frey
   (set_remote_worker) or one --remote-worker option;
   there is no discovery, no default address, and no
   environment read beyond the declared auth variable.
   A hermetic action travels with its declared inputs
   (each named by staging path and SHA-256, bytes
   verified by the worker before anything runs), its
   explicit argv and declared environment, and the
   staging paths of its declared outputs. Only those
   outputs may return: the client accepts a response
   only when the returned staging paths are exactly
   the declared set, every hash matches its bytes, and
   every frame is inside the protocol bounds. Any
   other outcome - unreachable worker, refused token,
   malformed or hostile response, oversized frame -
   is a diagnostic naming the worker and the reason,
   and the action executes locally instead. The worker
   is then left alone for the rest of the build, so a
   dead worker costs one diagnostic, not one timeout
   per action. Action keys and the action cache are
   untouched by dispatch: a remote result is recorded
   exactly like a local one, from the bytes that
   landed in the output tree.
   The protocol is length-prefixed fields over one TCP
   connection per action (see remote_worker.c for the
   serving half). Authentication is a small first
   frame the worker validates before reading the
   action body; the body is sent only after the
   worker answers auth-ok, so a refused token never
   carries the action with it. The protocol carries
   no transport encryption: run a worker on loopback
   or a trusted network, or tunnel it. A worker
   refuses to listen beyond loopback without a token,
   and executes the argv it is handed, so the token
   and the network boundary are the access control. */

static void set_error(char *error, size_t capacity,
                      const char *message) {
    if (error == NULL || capacity == 0) return;
    snprintf(error, capacity, "%s", message);
}

int freya_remote_auth_env_name_valid(const char *name) {
    size_t i;
    if (name == NULL || name[0] == '\0') return 0;
    if (!isalpha((unsigned char)name[0]) && name[0] != '_') {
        return 0;
    }
    for (i = 1; name[i] != '\0'; i++) {
        if (!isalnum((unsigned char)name[i]) &&
            name[i] != '_') {
            return 0;
        }
    }
    return 1;
}

/* Parses "host:port" or "[ipv6]:port". The host is a
   DNS name, an IPv4 literal, or a bracketed IPv6
   literal; a scheme, userinfo, path, query, or
   whitespace is a defect, never something to strip.
   allow_zero_port is the worker's --listen spelling
   (an ephemeral port the worker reports); a declared
   client address must name a real port. Returns 1 and
   fills host_out/port_out on success. */
int freya_remote_worker_parse(const char *address,
                              int allow_zero_port,
                              char *host_out,
                              size_t host_capacity,
                              int *port_out, char *error,
                              size_t error_capacity) {
    const char *host_begin;
    const char *host_end;
    const char *port_begin;
    const char *at;
    long port = 0;
    size_t host_length;
    if (address == NULL || address[0] == '\0') {
        set_error(error, error_capacity,
                  "remote worker address is empty; declare "
                  "host:port");
        return 0;
    }
    for (at = address; *at != '\0'; at++) {
        unsigned char c = (unsigned char)*at;
        if (c <= 0x20 || c == 0x7f) {
            set_error(error, error_capacity,
                      "remote worker address contains a "
                      "whitespace or control character");
            return 0;
        }
    }
    if (strstr(address, "://") != NULL) {
        set_error(error, error_capacity,
                  "remote worker address must be host:port, "
                  "not a URL");
        return 0;
    }
    if (address[0] == '[') {
        const char *close = strchr(address, ']');
        if (close == NULL || close[1] != ':') {
            set_error(error, error_capacity,
                      "remote worker IPv6 address must be "
                      "[address]:port");
            return 0;
        }
        host_begin = address + 1;
        host_end = close;
        port_begin = close + 2;
        if (host_end == host_begin) {
            set_error(error, error_capacity,
                      "remote worker address names no host");
            return 0;
        }
        for (at = host_begin; at < host_end; at++) {
            if (!isxdigit((unsigned char)*at) && *at != ':' &&
                *at != '.' && *at != '%') {
                set_error(error, error_capacity,
                          "remote worker IPv6 address "
                          "contains an invalid character");
                return 0;
            }
        }
    } else {
        const char *colon = strrchr(address, ':');
        if (colon == NULL || colon == address) {
            set_error(error, error_capacity,
                      "remote worker address must be "
                      "host:port");
            return 0;
        }
        host_begin = address;
        host_end = colon;
        port_begin = colon + 1;
        for (at = host_begin; at < host_end; at++) {
            unsigned char c = (unsigned char)*at;
            if (!isalnum(c) && c != '.' && c != '-' &&
                c != '_') {
                set_error(error, error_capacity,
                          "remote worker host contains an "
                          "invalid character; declare a DNS "
                          "name, an IPv4 literal, or a "
                          "bracketed IPv6 literal");
                return 0;
            }
        }
        if (host_begin[0] == '.' ||
            host_end[-1] == '.' ||
            strstr(address, "..") != NULL) {
            set_error(error, error_capacity,
                      "remote worker host is not a valid "
                      "name");
            return 0;
        }
    }
    if (port_begin[0] == '\0') {
        set_error(error, error_capacity,
                  "remote worker address names no port");
        return 0;
    }
    for (at = port_begin; *at != '\0'; at++) {
        if (!isdigit((unsigned char)*at)) {
            set_error(error, error_capacity,
                      "remote worker port is not a number");
            return 0;
        }
        port = port * 10 + (*at - '0');
        if (port > 65535) {
            set_error(error, error_capacity,
                      "remote worker port is out of range "
                      "1..65535");
            return 0;
        }
    }
    if (port == 0 && !allow_zero_port) {
        set_error(error, error_capacity,
                  "remote worker port is out of range "
                  "1..65535");
        return 0;
    }
    host_length = (size_t)(host_end - host_begin);
    if (host_out != NULL) {
        if (host_length + 1 > host_capacity) {
            set_error(error, error_capacity,
                      "remote worker host is too long");
            return 0;
        }
        memcpy(host_out, host_begin, host_length);
        host_out[host_length] = '\0';
    }
    if (port_out != NULL) *port_out = (int)port;
    return 1;
}

int freya_remote_worker_validate(const char *address,
                                 const char *auth_env,
                                 char *error,
                                 size_t error_capacity) {
    if (auth_env != NULL && auth_env[0] != '\0' &&
        !freya_remote_auth_env_name_valid(auth_env)) {
        set_error(error, error_capacity,
                  "remote worker auth environment variable "
                  "name is not a valid variable name");
        return 0;
    }
    if (address == NULL || address[0] == '\0') {
        if (auth_env != NULL && auth_env[0] != '\0') {
            set_error(error, error_capacity,
                      "remote worker auth environment "
                      "variable is declared without a "
                      "remote worker address to present "
                      "it to");
            return 0;
        }
        return 1;
    }
    return freya_remote_worker_parse(address, 0, NULL, 0,
                                     NULL, error,
                                     error_capacity);
}

/* ---- Client dispatch ---- */

/* One configured worker per native build. The build
   daemon serves builds one at a time and the executor
   VM is single-threaded, so plain statics are the
   honest scope; configure clears them per build. */
static char *configured_address;
static char *configured_auth_env;
static int worker_down;
static int warned_fallback;

void freya_remote_exec_configure(const char *address,
                                 const char *auth_env) {
    free(configured_address);
    free(configured_auth_env);
    configured_address =
        address == NULL || address[0] == '\0'
            ? NULL
            : freya_native_copy_string(address);
    configured_auth_env =
        auth_env == NULL || auth_env[0] == '\0'
            ? NULL
            : freya_native_copy_string(auth_env);
    worker_down = 0;
    warned_fallback = 0;
}

int freya_remote_exec_configured(void) {
    return configured_address != NULL;
}

/* The fallback diagnostic: names the worker, the
   action, and the reason, once per class per build.
   A transport or protocol failure also retires the
   worker for the rest of the build. */
static void warn_fallback(const FreyaBatchItem *item,
                          const char *reason, int retire) {
    if (retire) {
        if (!worker_down) {
            fprintf(stderr,
                    "freya build: warning: remote worker %s "
                    "did not run action %s: %s; executing "
                    "locally and not contacting the worker "
                    "again in this build\n",
                    configured_address, item->id, reason);
        }
        worker_down = 1;
    } else if (!warned_fallback) {
        warned_fallback = 1;
        fprintf(stderr,
                "freya build: warning: remote worker %s "
                "did not run action %s: %s; executing "
                "locally\n",
                configured_address, item->id, reason);
    }
}

typedef struct {
    char *staging;
    char *original;
    char *hash;
    long mode;
    unsigned char *data;
    size_t length;
} RemoteInput;

static void free_inputs(RemoteInput *inputs, size_t count) {
    size_t i;
    for (i = 0; i < count; i++) {
        free(inputs[i].staging);
        free(inputs[i].original);
        free(inputs[i].hash);
        free(inputs[i].data);
    }
    free(inputs);
}

static char *staging_join(const char *mirror,
                          const char *below) {
    FreyaNativeText text;
    const char *at;
    memset(&text, 0, sizeof text);
    freya_native_text_puts(&text, mirror);
    freya_native_text_puts(&text, "/");
    for (at = below; *at != '\0'; at++) {
        char c = *at == '\\' ? '/' : *at;
        freya_native_text_putn(&text, &c, 1);
    }
    return text.data;
}

/* Where a declared path lives in the worker sandbox,
   mirroring the local sandbox: output directory first
   (it may sit inside the root), then root, then the
   external mirror for inputs. Outputs outside both
   trees return NULL: they are never written from a
   worker response. */
static char *staging_for(const FreyaBatchItem *item,
                         const char *path, int is_output) {
    const char *below =
        freya_remote_path_below(path, item->out_dir);
    char *staging;
    if (below != NULL && below[0] != '\0') {
        staging = staging_join("out", below);
    } else if ((below = freya_remote_path_below(
                    path, item->root)) != NULL &&
               below[0] != '\0') {
        staging = staging_join("root", below);
    } else if (is_output) {
        return NULL;
    } else {
        staging = freya_remote_external_staging(path);
    }
    if (staging != NULL &&
        !freya_remote_staging_path_valid(staging)) {
        free(staging);
        return NULL;
    }
    return staging;
}

static int read_input_file(const char *path,
                           unsigned char **data_out,
                           size_t *length_out,
                           long *mode_out) {
    struct stat info;
    FILE *file;
    unsigned char *data = NULL;
    size_t length = 0;
    size_t capacity = 0;
    if (stat(path, &info) != 0 ||
#if defined(_WIN32)
        (info.st_mode & _S_IFMT) != _S_IFREG
#else
        !S_ISREG(info.st_mode)
#endif
    ) {
        return 0;
    }
    if (info.st_size < 0 ||
        (unsigned long long)info.st_size >
            FREYA_REMOTE_MAX_FIELD) {
        return -1;
    }
    file = fopen(path, "rb");
    if (file == NULL) return 0;
    for (;;) {
        size_t read;
        if (length + 65536 > capacity) {
            capacity = capacity == 0 ? 131072 : capacity * 2;
            data = (unsigned char *)realloc(data, capacity);
            if (data == NULL) freya_declared_oom();
        }
        read = fread(data + length, 1, 65536, file);
        length += read;
        if (read < 65536) {
            if (ferror(file)) {
                fclose(file);
                free(data);
                return 0;
            }
            break;
        }
    }
    fclose(file);
    *data_out = data;
    *length_out = length;
    *mode_out =
#if defined(_WIN32)
        0;
#else
        (long)(info.st_mode & 0777);
#endif
    return 1;
}

/* The SHA-256 of the program the action names, as
   resolved on this machine, or "-" when it is a
   declared project file (its bytes travel as an
   input) or cannot be resolved here. The worker
   resolves the same spelling on its side and refuses
   a mismatch, so a different toolchain is a fallback
   diagnostic, never a silent different result. */
static char *program_hash(const FreyaBatchItem *item) {
    const char *program = item->argv.items[0];
    char *hash;
    size_t i;
    if (freya_remote_path_below(program, item->root) !=
            NULL ||
        freya_remote_path_below(program, item->out_dir) !=
            NULL) {
        return freya_native_copy_string("-");
    }
    if (strchr(program, '/') != NULL ||
        strchr(program, '\\') != NULL) {
        hash = freya_remote_hash_file(program);
        return hash == NULL ? freya_native_copy_string("-")
                            : hash;
    }
    for (i = 0; i < item->env.count; i++) {
        const char *entry = item->env.items[i];
        const char *path;
        const char *cursor;
        if (strncmp(entry, "PATH=", 5) != 0) continue;
        path = entry + 5;
        cursor = path;
        for (;;) {
            const char *sep = strchr(
                cursor,
#if defined(_WIN32)
                ';'
#else
                ':'
#endif
            );
            size_t length = sep == NULL
                                ? strlen(cursor)
                                : (size_t)(sep - cursor);
            char *dir =
                freya_declared_copy_range(cursor, length);
            char *candidate;
            if (dir == NULL) freya_declared_oom();
            candidate = freya_native_join_path(
                dir[0] == '\0' ? "." : dir, program);
            free(dir);
            hash = freya_remote_hash_file(candidate);
            free(candidate);
            if (hash != NULL) return hash;
#if defined(_WIN32)
            {
                FreyaNativeText with_exe;
                char *candidate_exe;
                memset(&with_exe, 0, sizeof with_exe);
                freya_native_text_puts(&with_exe, program);
                freya_native_text_puts(&with_exe, ".exe");
                dir = freya_declared_copy_range(cursor,
                                                length);
                if (dir == NULL) freya_declared_oom();
                candidate_exe = freya_native_join_path(
                    dir[0] == '\0' ? "." : dir,
                    with_exe.data);
                free(dir);
                free(with_exe.data);
                hash = freya_remote_hash_file(candidate_exe);
                free(candidate_exe);
                if (hash != NULL) return hash;
            }
#endif
            if (sep == NULL) break;
            cursor = sep + 1;
        }
        break;
    }
    return freya_native_copy_string("-");
}

static int write_output_file(const char *path,
                             const unsigned char *data,
                             size_t length, long mode) {
    FILE *file;
    int ok;
    if (!freya_build_make_parent_directories(path)) return 0;
    file = fopen(path, "wb");
    if (file == NULL) return 0;
    ok = length == 0 ||
         fwrite(data, 1, length, file) == length;
    ok = fclose(file) == 0 && ok;
#if !defined(_WIN32)
    if (ok && mode > 0) chmod(path, (mode_t)mode);
#else
    (void)mode;
#endif
    return ok;
}

static int ends_with_text(const char *text,
                          const char *suffix) {
    size_t text_length = strlen(text);
    size_t suffix_length = strlen(suffix);
    return text_length >= suffix_length &&
           strcmp(text + text_length - suffix_length,
                  suffix) == 0;
}

/* Rewrites worker sandbox spellings in returned text
   (the log, a depfile) back to the real root and
   output directory, as the local sandbox collect
   does. Returns malloc-owned text, or NULL when the
   bytes are not text. */
static char *rewrite_returned_text(
    const FreyaBatchItem *item, const char *sandbox,
    const char *data, size_t length) {
    char *root_mirror =
        freya_native_join_path(sandbox, "root");
    char *out_mirror = freya_native_join_path(sandbox, "out");
    const char *from[2];
    const char *to[2];
    char *text;
    char *rewritten;
    if (memchr(data, '\0', length) != NULL) {
        free(root_mirror);
        free(out_mirror);
        return NULL;
    }
    text = freya_declared_copy_range(data, length);
    if (text == NULL) freya_declared_oom();
    from[0] = out_mirror;
    to[0] = item->out_dir;
    from[1] = root_mirror;
    to[1] = item->root;
    rewritten = freya_remote_rewrite_token(text, from, to);
    free(text);
    free(root_mirror);
    free(out_mirror);
    return rewritten;
}

static int hash_spelling_valid(const char *hash) {
    size_t i;
    if (hash == NULL || strlen(hash) != 64) return 0;
    for (i = 0; i < 64; i++) {
        if (!isxdigit((unsigned char)hash[i]) ||
            (hash[i] >= 'A' && hash[i] <= 'F')) {
            return 0;
        }
    }
    return 1;
}

int freya_remote_exec_try(FreyaBatchItem *item) {
    RemoteInput *inputs = NULL;
    size_t input_count = 0;
    char **output_staging = NULL;
    size_t i;
    size_t total = 0;
    char reason[512];
    const char *token = "";
    char *program = NULL;
    FreyaRemoteMessage request;
    FreyaRemoteMessage response;
    FreyaRemoteSocket socket_handle;
    char host[256];
    int port = 0;
    char error[256];
    int done = 0;

    if (configured_address == NULL || worker_down) return 0;
    if (!item->hermetic) {
        warn_fallback(item,
                      "the action is not hermetic and "
                      "remote execution requires hermetic "
                      "actions",
                      0);
        return 0;
    }
    if (item->argv.count == 0 || item->root == NULL ||
        item->out_dir == NULL) {
        return 0;
    }
    if (configured_auth_env != NULL) {
        const char *at;
        token = getenv(configured_auth_env);
        if (token == NULL || token[0] == '\0') {
            snprintf(reason, sizeof reason,
                     "auth environment variable %s is not "
                     "set",
                     configured_auth_env);
            warn_fallback(item, reason, 1);
            return 0;
        }
        for (at = token; *at != '\0'; at++) {
            unsigned char c = (unsigned char)*at;
            if (c <= 0x20 || c == 0x7f) {
                warn_fallback(item,
                              "the auth token contains "
                              "whitespace or control bytes",
                              1);
                return 0;
            }
        }
        if (strlen(token) > FREYA_REMOTE_MAX_AUTH_FIELD) {
            warn_fallback(item,
                          "the auth token is longer than "
                          "the pre-auth frame bound",
                          1);
            return 0;
        }
    }

    /* Stage the declared inputs by content hash. */
    inputs = (RemoteInput *)calloc(
        item->inputs.count == 0 ? 1 : item->inputs.count,
        sizeof *inputs);
    if (inputs == NULL) freya_declared_oom();
    for (i = 0; i < item->inputs.count; i++) {
        const char *path = item->inputs.items[i];
        char *staging = staging_for(item, path, 0);
        size_t m;
        int duplicate = 0;
        int read;
        if (staging == NULL) {
            snprintf(reason, sizeof reason,
                     "declared input %s cannot be staged "
                     "for remote execution",
                     path);
            warn_fallback(item, reason, 0);
            goto cleanup;
        }
        for (m = 0; m < input_count; m++) {
            if (strcmp(inputs[m].staging, staging) == 0) {
                duplicate = 1;
                if (strcmp(inputs[m].original, path) != 0) {
                    snprintf(reason, sizeof reason,
                             "declared inputs %s and %s "
                             "stage to the same worker path",
                             inputs[m].original, path);
                    warn_fallback(item, reason, 0);
                    free(staging);
                    goto cleanup;
                }
            }
        }
        if (duplicate) {
            free(staging);
            continue;
        }
        read = read_input_file(
            path, &inputs[input_count].data,
            &inputs[input_count].length,
            &inputs[input_count].mode);
        if (read == 0) {
            snprintf(reason, sizeof reason,
                     "declared input %s cannot be read",
                     path);
            warn_fallback(item, reason, 0);
            free(staging);
            goto cleanup;
        }
        if (read < 0 ||
            total + inputs[input_count].length >
                FREYA_REMOTE_MAX_MESSAGE / 2) {
            snprintf(reason, sizeof reason,
                     "declared inputs exceed the remote "
                     "execution message bound");
            warn_fallback(item, reason, 0);
            free(staging);
            free(inputs[input_count].data);
            inputs[input_count].data = NULL;
            goto cleanup;
        }
        total += inputs[input_count].length;
        inputs[input_count].staging = staging;
        inputs[input_count].original =
            freya_native_copy_string(path);
        {
            char hex[65];
            freya_crypto_sha256_hex(
                inputs[input_count].data,
                inputs[input_count].length, hex);
            inputs[input_count].hash =
                freya_native_copy_string(hex);
        }
        input_count++;
    }
    output_staging = (char **)calloc(
        item->outputs.count == 0 ? 1 : item->outputs.count,
        sizeof *output_staging);
    if (output_staging == NULL) freya_declared_oom();
    for (i = 0; i < item->outputs.count; i++) {
        size_t m;
        output_staging[i] =
            staging_for(item, item->outputs.items[i], 1);
        if (output_staging[i] == NULL) {
            snprintf(reason, sizeof reason,
                     "declared output %s is outside the "
                     "project root and output directory",
                     item->outputs.items[i]);
            warn_fallback(item, reason, 0);
            goto cleanup;
        }
        for (m = 0; m < i; m++) {
            if (strcmp(output_staging[m],
                       output_staging[i]) == 0) {
                warn_fallback(item,
                              "two declared outputs stage "
                              "to the same worker path",
                              0);
                goto cleanup;
            }
        }
    }

    program = program_hash(item);
    memset(&request, 0, sizeof request);
    /* The body carries no magic, version, or token:
       those travel in the auth frame sent first, and
       the body follows only after auth-ok. */
    freya_remote_message_add_text(&request, item->id);
    freya_remote_message_add_text(&request, item->root);
    freya_remote_message_add_text(&request, item->out_dir);
    freya_remote_message_add_text(&request, program);
    {
        char number[32];
        snprintf(number, sizeof number, "%zu",
                 item->argv.count);
        freya_remote_message_add_text(&request, number);
        for (i = 0; i < item->argv.count; i++) {
            freya_remote_message_add_text(
                &request, item->argv.items[i]);
        }
        snprintf(number, sizeof number, "%zu",
                 item->env.count);
        freya_remote_message_add_text(&request, number);
        for (i = 0; i < item->env.count; i++) {
            freya_remote_message_add_text(
                &request, item->env.items[i]);
        }
        snprintf(number, sizeof number, "%zu", input_count);
        freya_remote_message_add_text(&request, number);
        for (i = 0; i < input_count; i++) {
            freya_remote_message_add_text(
                &request, inputs[i].staging);
            freya_remote_message_add_text(
                &request, inputs[i].original);
            freya_remote_message_add_text(&request,
                                          inputs[i].hash);
            snprintf(number, sizeof number, "%ld",
                     inputs[i].mode);
            freya_remote_message_add_text(&request, number);
            freya_remote_message_add(&request,
                                     inputs[i].data,
                                     inputs[i].length);
        }
        snprintf(number, sizeof number, "%zu",
                 item->outputs.count);
        freya_remote_message_add_text(&request, number);
        for (i = 0; i < item->outputs.count; i++) {
            freya_remote_message_add_text(
                &request, output_staging[i]);
        }
    }

    if (request.count !=
        8 + item->argv.count + item->env.count +
            input_count * 5 + item->outputs.count) {
        warn_fallback(item,
                      "the action exceeds the remote "
                      "execution message bound",
                      0);
        freya_remote_message_free(&request);
        goto cleanup;
    }
    if (!freya_remote_worker_parse(
            configured_address, 0, host, sizeof host, &port,
            error, sizeof error)) {
        warn_fallback(item, error, 1);
        freya_remote_message_free(&request);
        goto cleanup;
    }
    socket_handle = freya_remote_connect(
        host, port, 5000, error, sizeof error);
    if (socket_handle == FREYA_REMOTE_INVALID_SOCKET) {
        warn_fallback(item, error, 1);
        freya_remote_message_free(&request);
        goto cleanup;
    }
    /* Authenticate before body: a small first frame,
       a bounded wait for auth-ok, and only then the
       action. A refused token is reported from the
       worker's error response and the body is never
       sent. */
    {
        FreyaRemoteMessage auth;
        FreyaRemoteMessage ack;
        const char *kind;
        memset(&auth, 0, sizeof auth);
        freya_remote_message_add_text(&auth,
                                      FREYA_REMOTE_MAGIC);
        freya_remote_message_add_text(
            &auth, FREYA_REMOTE_VERSION);
        freya_remote_message_add_text(&auth, token);
        freya_remote_socket_timeouts(
            socket_handle, FREYA_REMOTE_AUTH_DEADLINE_MS,
            FREYA_REMOTE_AUTH_DEADLINE_MS);
        if (!freya_remote_message_send(socket_handle,
                                       &auth)) {
            freya_remote_message_free(&auth);
            warn_fallback(item,
                          "the connection to the worker "
                          "failed while authenticating",
                          1);
            freya_remote_socket_close(socket_handle);
            freya_remote_message_free(&request);
            goto cleanup;
        }
        freya_remote_message_free(&auth);
        if (!freya_remote_message_recv_bounded(
                socket_handle, &ack,
                FREYA_REMOTE_MAX_AUTH_FIELD,
                FREYA_REMOTE_MAX_AUTH_MESSAGE, 4,
                FREYA_REMOTE_AUTH_DEADLINE_MS, error,
                sizeof error)) {
            warn_fallback(item, error, 1);
            freya_remote_socket_close(socket_handle);
            freya_remote_message_free(&request);
            goto cleanup;
        }
        kind = ack.count >= 3
                   ? freya_remote_message_text(&ack, 2)
                   : NULL;
        if (kind == NULL ||
            strcmp(freya_remote_message_text(&ack, 0) ==
                           NULL
                       ? ""
                       : freya_remote_message_text(&ack, 0),
                   FREYA_REMOTE_MAGIC) != 0 ||
            strcmp(freya_remote_message_text(&ack, 1) ==
                           NULL
                       ? ""
                       : freya_remote_message_text(&ack, 1),
                   FREYA_REMOTE_VERSION) != 0 ||
            (strcmp(kind, "auth-ok") != 0 &&
             strcmp(kind, "error") != 0)) {
            freya_remote_message_free(&ack);
            warn_fallback(item,
                          "the worker sent a malformed "
                          "auth response",
                          1);
            freya_remote_socket_close(socket_handle);
            freya_remote_message_free(&request);
            goto cleanup;
        }
        if (strcmp(kind, "error") == 0) {
            const char *message =
                ack.count == 4
                    ? freya_remote_message_text(&ack, 3)
                    : NULL;
            char clean[256];
            size_t m;
            snprintf(clean, sizeof clean, "%s",
                     message == NULL
                         ? "refused without a reason"
                         : message);
            for (m = 0; clean[m] != '\0'; m++) {
                unsigned char c = (unsigned char)clean[m];
                if (c < 0x20 || c == 0x7f) clean[m] = ' ';
            }
            snprintf(reason, sizeof reason,
                     "the worker refused the action: %s",
                     clean);
            freya_remote_message_free(&ack);
            warn_fallback(item, reason, 1);
            freya_remote_socket_close(socket_handle);
            freya_remote_message_free(&request);
            goto cleanup;
        }
        freya_remote_message_free(&ack);
    }
    /* One action may legitimately compile for a long
       time; the bound is an idle bound per frame, and
       message sizes are bounded separately. */
    freya_remote_socket_timeouts(socket_handle, 1800000,
                                 1800000);
    if (!freya_remote_message_send(socket_handle,
                                   &request)) {
        warn_fallback(item,
                      "the connection to the worker "
                      "failed while sending the action",
                      1);
        freya_remote_socket_close(socket_handle);
        freya_remote_message_free(&request);
        goto cleanup;
    }
    freya_remote_message_free(&request);
    if (!freya_remote_message_recv(socket_handle, &response,
                                   error, sizeof error)) {
        warn_fallback(item, error, 1);
        freya_remote_socket_close(socket_handle);
        goto cleanup;
    }
    freya_remote_socket_close(socket_handle);

    /* Verify the response totally before trusting a
       byte: magic, version, kind, exact field count,
       the declared output set in order, and every
       output hash against its bytes. */
    {
        const char *kind;
        long status;
        long output_count;
        const char *sandbox;
        size_t at;
        if (response.count < 3 ||
            strcmp(freya_remote_message_text(&response, 0) ==
                           NULL
                       ? ""
                       : freya_remote_message_text(
                             &response, 0),
                   FREYA_REMOTE_MAGIC) != 0 ||
            strcmp(freya_remote_message_text(&response, 1) ==
                           NULL
                       ? ""
                       : freya_remote_message_text(
                             &response, 1),
                   FREYA_REMOTE_VERSION) != 0) {
            warn_fallback(item,
                          "the worker sent a malformed "
                          "response",
                          1);
            goto response_cleanup;
        }
        kind = freya_remote_message_text(&response, 2);
        if (kind != NULL && strcmp(kind, "error") == 0) {
            const char *message =
                response.count == 4
                    ? freya_remote_message_text(&response, 3)
                    : NULL;
            char clean[256];
            size_t m;
            if (message == NULL) {
                warn_fallback(item,
                              "the worker refused the "
                              "action without a reason",
                              1);
                goto response_cleanup;
            }
            snprintf(clean, sizeof clean, "%s", message);
            for (m = 0; clean[m] != '\0'; m++) {
                unsigned char c = (unsigned char)clean[m];
                if (c < 0x20 || c == 0x7f) clean[m] = ' ';
            }
            snprintf(reason, sizeof reason,
                     "the worker refused the action: %s",
                     clean);
            warn_fallback(item, reason, 1);
            goto response_cleanup;
        }
        if (kind == NULL || strcmp(kind, "ok") != 0 ||
            response.count < 7) {
            warn_fallback(item,
                          "the worker sent a malformed "
                          "response",
                          1);
            goto response_cleanup;
        }
        status = freya_remote_message_count(&response, 3,
                                            65535);
        sandbox = freya_remote_message_text(&response, 5);
        output_count =
            freya_remote_message_count(&response, 6, 100000);
        if (status < 0 || sandbox == NULL ||
            sandbox[0] == '\0' || output_count < 0 ||
            response.lengths[4] > FREYA_REMOTE_MAX_LOG ||
            (status == 0 &&
             output_count != (long)item->outputs.count) ||
            (status != 0 && output_count != 0) ||
            response.count !=
                7 + (size_t)output_count * 4) {
            warn_fallback(item,
                          "the worker sent a malformed "
                          "response",
                          1);
            goto response_cleanup;
        }
        at = 7;
        for (i = 0; i < (size_t)output_count; i++) {
            const char *staging =
                freya_remote_message_text(&response, at);
            const char *hash =
                freya_remote_message_text(&response, at + 1);
            long mode = freya_remote_message_count(
                &response, at + 2, 511);
            char hex[65];
            if (staging == NULL ||
                !freya_remote_staging_path_valid(staging) ||
                strcmp(staging, output_staging[i]) != 0) {
                char clean[160];
                size_t m;
                snprintf(clean, sizeof clean, "%s",
                         staging == NULL ? "(unprintable)"
                                         : staging);
                for (m = 0; clean[m] != '\0'; m++) {
                    unsigned char c =
                        (unsigned char)clean[m];
                    if (c < 0x20 || c == 0x7f) {
                        clean[m] = ' ';
                    }
                }
                snprintf(reason, sizeof reason,
                         "the worker returned output path "
                         "'%s', which is not a declared "
                         "output of this action",
                         clean);
                warn_fallback(item, reason, 1);
                goto response_cleanup;
            }
            freya_crypto_sha256_hex(
                (const unsigned char *)
                    response.fields[at + 3],
                response.lengths[at + 3], hex);
            if (!hash_spelling_valid(hash) || mode < 0 ||
                strcmp(hash, hex) != 0) {
                warn_fallback(item,
                              "the worker returned output "
                              "bytes that do not match "
                              "their hash",
                              1);
                goto response_cleanup;
            }
            at += 4;
        }
        /* Settled: write the log, then the declared
           outputs at their real paths. A write failure
           falls back to a local rerun, which heals any
           partial output. */
        {
            char *log_text = rewrite_returned_text(
                item, sandbox, response.fields[4],
                response.lengths[4]);
            int wrote = write_output_file(
                item->log_path,
                (const unsigned char *)(log_text == NULL
                                            ? response
                                                  .fields[4]
                                            : log_text),
                log_text == NULL ? response.lengths[4]
                                 : strlen(log_text),
                0);
            free(log_text);
            if (!wrote) {
                warn_fallback(item,
                              "the action log cannot be "
                              "written",
                              1);
                goto response_cleanup;
            }
        }
        at = 7;
        for (i = 0; i < (size_t)output_count; i++) {
            long mode = freya_remote_message_count(
                &response, at + 2, 511);
            const char *real = item->outputs.items[i];
            int wrote;
            if (ends_with_text(real, ".d")) {
                char *depfile = rewrite_returned_text(
                    item, sandbox, response.fields[at + 3],
                    response.lengths[at + 3]);
                wrote = write_output_file(
                    real,
                    (const unsigned char *)(depfile == NULL
                                                ? response
                                                      .fields
                                                          [at + 3]
                                                : depfile),
                    depfile == NULL
                        ? response.lengths[at + 3]
                        : strlen(depfile),
                    mode);
                free(depfile);
            } else {
                wrote = write_output_file(
                    real,
                    (const unsigned char *)
                        response.fields[at + 3],
                    response.lengths[at + 3], mode);
            }
            if (!wrote) {
                snprintf(reason, sizeof reason,
                         "returned output %s cannot be "
                         "written",
                         real);
                warn_fallback(item, reason, 1);
                goto response_cleanup;
            }
            at += 4;
        }
        item->status = (int)status;
        printf("remote %s via %s\n", item->id,
               configured_address);
        fflush(stdout);
        done = 1;
    }
response_cleanup:
    freya_remote_message_free(&response);
cleanup:
    free(program);
    free_inputs(inputs, input_count);
    if (output_staging != NULL) {
        for (i = 0; i < item->outputs.count; i++) {
            free(output_staging[i]);
        }
        free(output_staging);
    }
    return done;
}
