#if !defined(_WIN32) && !defined(__FreeBSD__)
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1
#endif

#include "build/declared_internal.h"
#include "build/remote_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <dirent.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#if defined(__FreeBSD__)
#include <sys/sysctl.h>
#include <sys/types.h>
#endif
#endif

#include "freya/cpp_support.h"

/* One remote execution action on the worker: the
   request validation, staging, spawn, and declared-
   output collection behind remote_worker.c's accept
   loop.
   One action at a time, in a fresh staging sandbox
   holding exactly the declared inputs the client
   shipped (hash-verified before anything runs), with
   the declared environment, explicit argv, no shell,
   and the same confinement a local hermetic action
   gets. Only the declared outputs are read back, as
   regular files under the sandbox; anything else the
   action writes is discarded with the sandbox. A
   request that fails validation - bad token, escaping
   staging path, input hash mismatch, a program this
   worker does not have or whose hash differs from
   the client's - is refused with a reason, and the
   client falls back to local execution.
   A worker executes the argv it is handed: that is
   its purpose, and it is also why the listen address
   is explicit, why there is no discovery, and why
   --auth-env exists. The token is validated from a
   small first frame, under a total deadline, before
   the action body is read or allocated at all, so an
   unauthenticated peer can neither make the worker
   buffer a 512 MiB message nor occupy it with a slow
   drip. The protocol carries no transport
   encryption in this version; beyond loopback the
   worker requires a token (remote_worker.c) and
   belongs on a trusted network or behind a tunnel. */

static int token_matches(const char *worker_token,
                         const char *presented) {
    size_t expected_length;
    size_t presented_length;
    size_t i;
    unsigned difference;
    if (worker_token == NULL) return 1;
    expected_length = strlen(worker_token);
    presented_length = strlen(presented);
    difference =
        (unsigned)(expected_length != presented_length);
    for (i = 0; i < expected_length; i++) {
        char c = i < presented_length ? presented[i] : '\0';
        difference |= (unsigned)(worker_token[i] ^ c);
    }
    return difference == 0;
}

static void send_error(FreyaRemoteSocket socket_handle,
                       const char *message) {
    FreyaRemoteMessage response;
    memset(&response, 0, sizeof response);
    freya_remote_message_add_text(&response,
                                  FREYA_REMOTE_MAGIC);
    freya_remote_message_add_text(&response,
                                  FREYA_REMOTE_VERSION);
    freya_remote_message_add_text(&response, "error");
    freya_remote_message_add_text(&response, message);
    freya_remote_message_send(socket_handle, &response);
    freya_remote_message_free(&response);
    printf("freya build-worker: refused: %s\n", message);
    fflush(stdout);
}

static void send_auth_ok(FreyaRemoteSocket socket_handle) {
    FreyaRemoteMessage response;
    memset(&response, 0, sizeof response);
    freya_remote_message_add_text(&response,
                                  FREYA_REMOTE_MAGIC);
    freya_remote_message_add_text(&response,
                                  FREYA_REMOTE_VERSION);
    freya_remote_message_add_text(&response, "auth-ok");
    freya_remote_message_send(socket_handle, &response);
    freya_remote_message_free(&response);
}

static int text_clean(const char *text) {
    const char *at;
    if (text == NULL || text[0] == '\0') return 0;
    for (at = text; *at != '\0'; at++) {
        unsigned char c = (unsigned char)*at;
        if (c < 0x20 || c == 0x7f) return 0;
    }
    return 1;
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

static char *own_executable(const char *argv0) {
#if defined(_WIN32)
    char buffer[32768];
    DWORD length =
        GetModuleFileNameA(NULL, buffer, sizeof buffer);
    (void)argv0;
    if (length == 0 || length >= sizeof buffer) return NULL;
    return freya_native_copy_string(buffer);
#elif defined(__linux__)
    char buffer[4096];
    ssize_t length =
        readlink("/proc/self/exe", buffer, sizeof buffer - 1);
    (void)argv0;
    if (length <= 0) return NULL;
    buffer[length] = '\0';
    return freya_native_copy_string(buffer);
#elif defined(__APPLE__)
    char buffer[4096];
    uint32_t size = sizeof buffer;
    (void)argv0;
    if (_NSGetExecutablePath(buffer, &size) != 0) return NULL;
    return freya_native_copy_string(buffer);
#elif defined(__FreeBSD__)
    char buffer[4096];
    size_t size = sizeof buffer;
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME,
                  -1};
    (void)argv0;
    if (sysctl(mib, 4, buffer, &size, NULL, 0) != 0) {
        return NULL;
    }
    return freya_native_copy_string(buffer);
#else
    return argv0 == NULL ? NULL
                         : freya_native_copy_string(argv0);
#endif
}

static char *make_sandbox(void) {
#if defined(_WIN32)
    char base[MAX_PATH];
    DWORD length = GetTempPathA(sizeof base, base);
    static unsigned long counter = 0;
    int attempt;
    if (length == 0 || length >= sizeof base) return NULL;
    for (attempt = 0; attempt < 100; attempt++) {
        char name[MAX_PATH];
        snprintf(name, sizeof name,
                 "%sfreya-worker-%ld-%lu-%d", base,
                 (long)GetCurrentProcessId(), ++counter,
                 attempt);
        if (CreateDirectoryA(name, NULL)) {
            return freya_native_copy_string(name);
        }
    }
    return NULL;
#else
    const char *tmp = getenv("TMPDIR");
    char *pattern;
    char *made;
    if (tmp == NULL || tmp[0] == '\0') tmp = "/tmp";
    pattern = freya_native_join_path(
        tmp, "freya-worker-XXXXXX");
    made = mkdtemp(pattern);
    if (made == NULL) {
        free(pattern);
        return NULL;
    }
    return pattern;
#endif
}

static int write_staged(const char *path,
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

/* A declared output read back from the sandbox: a
   regular file, not a symlink, with no symlinked
   parent between the sandbox and it, so an action
   cannot point an output at a worker file outside
   the sandbox and have its bytes shipped back. */
static int output_is_regular(const char *sandbox,
                             const char *path) {
#if defined(_WIN32)
    DWORD attributes = GetFileAttributesA(path);
    const char *at = path + strlen(sandbox);
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return 0;
    }
    while (*at == '/' || *at == '\\') {
        const char *next = at + 1;
        char *prefix;
        DWORD parent_attributes;
        while (*next != '\0' && *next != '/' &&
               *next != '\\') {
            next++;
        }
        if (*next == '\0') break;
        prefix = freya_declared_copy_range(
            path, (size_t)(next - path));
        if (prefix == NULL) freya_declared_oom();
        parent_attributes = GetFileAttributesA(prefix);
        free(prefix);
        if (parent_attributes ==
                INVALID_FILE_ATTRIBUTES ||
            (parent_attributes &
             FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            return 0;
        }
        at = next;
    }
    return 1;
#else
    struct stat info;
    const char *at = path + strlen(sandbox);
    char *prefix;
    int ok = 1;
    if (lstat(path, &info) != 0 || !S_ISREG(info.st_mode)) {
        return 0;
    }
    prefix = freya_native_copy_string(sandbox);
    while (*at == '/') {
        const char *next = strchr(at + 1, '/');
        char *grown;
        if (next == NULL) break;
        grown = freya_declared_copy_range(
            path, (size_t)(next - path));
        if (grown == NULL) freya_declared_oom();
        if (lstat(grown, &info) != 0 ||
            !S_ISDIR(info.st_mode)) {
            ok = 0;
            free(grown);
            break;
        }
        free(prefix);
        prefix = grown;
        at = next;
    }
    free(prefix);
    return ok;
#endif
}

static unsigned char *read_capped(const char *path,
                                  size_t cap,
                                  size_t *length_out,
                                  int *truncated) {
    FILE *file = fopen(path, "rb");
    unsigned char *data = NULL;
    size_t length = 0;
    size_t capacity = 0;
    *truncated = 0;
    if (file == NULL) return NULL;
    for (;;) {
        size_t want = 65536;
        size_t read;
        if (length + want > cap) {
            want = cap > length ? cap - length : 0;
            if (want == 0) {
                *truncated = fgetc(file) != EOF;
                break;
            }
        }
        if (length + want > capacity) {
            capacity = capacity == 0 ? 131072 : capacity * 2;
            if (capacity < length + want) {
                capacity = length + want;
            }
            data = (unsigned char *)realloc(data, capacity);
            if (data == NULL) freya_declared_oom();
        }
        read = fread(data + length, 1, want, file);
        length += read;
        if (read < want) break;
    }
    fclose(file);
    if (data == NULL) {
        data = (unsigned char *)malloc(1);
        if (data == NULL) freya_declared_oom();
    }
    *length_out = length;
    return data;
}

static void set_env_entry(FreyaBuildStringList *env,
                          const char *name,
                          const char *value) {
    size_t i;
    size_t name_length = strlen(name);
    FreyaNativeText entry;
    for (i = 0; i < env->count; i++) {
        if (strncmp(env->items[i], name, name_length) == 0 &&
            env->items[i][name_length] == '=') {
            free(env->items[i]);
            memmove(&env->items[i], &env->items[i + 1],
                    (env->count - i - 1) * sizeof *env->items);
            env->count--;
            i--;
        }
    }
    memset(&entry, 0, sizeof entry);
    freya_native_text_puts(&entry, name);
    freya_native_text_puts(&entry, "=");
    freya_native_text_puts(&entry, value);
    freya_declared_list_add_or_oom(env, entry.data);
    free(entry.data);
}

typedef struct {
    const char *staging;
    const char *original;
    const char *hash;
    long mode;
    const unsigned char *data;
    size_t length;
    char *staged_path;
} WorkerInput;

/* Resolves the action program on this worker and
   checks it against the client's program hash.
   Returns the argv[0] spelling to run, or NULL with a
   refusal reason. A freya program the client named by
   its own path runs as this worker's freya; the hash
   check is what makes that substitution sound. */
static char *resolve_program(const char *program,
                             const char *expected_hash,
                             const char *sandbox,
                             const char *root_mirror,
                             const FreyaBuildStringList *env,
                             const char *argv0,
                             char *reason,
                             size_t reason_capacity) {
    char *resolved = NULL;
    const char *base;
    size_t i;
    if (strncmp(program, sandbox, strlen(sandbox)) == 0 &&
        (program[strlen(sandbox)] == '/' ||
         program[strlen(sandbox)] == '\\')) {
        struct stat info;
        if (stat(program, &info) != 0 ||
#if defined(_WIN32)
            (info.st_mode & _S_IFMT) != _S_IFREG
#else
            !S_ISREG(info.st_mode)
#endif
        ) {
            snprintf(reason, reason_capacity,
                     "the action program is not a declared "
                     "input staged on the worker");
            return NULL;
        }
        return freya_native_copy_string(program);
    }
    base = strrchr(program, '/');
    if (base == NULL) base = strrchr(program, '\\');
    base = base == NULL ? program : base + 1;
    if (strcmp(base, "freya") == 0 ||
        strcmp(base, "freya.exe") == 0) {
        char *own = own_executable(argv0);
        char *hash =
            own == NULL ? NULL : freya_remote_hash_file(own);
        if (own != NULL && hash != NULL &&
            (strcmp(expected_hash, "-") == 0 ||
             strcmp(expected_hash, hash) == 0)) {
            free(hash);
            return own;
        }
        free(hash);
        free(own);
        if (strcmp(expected_hash, "-") != 0) {
            snprintf(reason, reason_capacity,
                     "the worker freya program does not "
                     "match the client's program hash");
            return NULL;
        }
        /* No hash to check: fall through to resolving
           the spelling the client sent. */
    }
    if (strchr(program, '/') != NULL ||
        strchr(program, '\\') != NULL) {
        int absolute = program[0] == '/' ||
                       program[0] == '\\' ||
                       (isalpha((unsigned char)program[0]) &&
                        program[1] == ':');
        /* A relative program spelling resolves in the
           staged root, the action working directory;
           keep the spelling, hash the staged file. */
        resolved = absolute
                       ? freya_native_copy_string(program)
                       : freya_native_join_path(root_mirror,
                                                program);
        {
            char *hash = freya_remote_hash_file(resolved);
            if (hash == NULL) {
                snprintf(reason, reason_capacity,
                         "program %s is not available on "
                         "the worker",
                         program);
                free(resolved);
                return NULL;
            }
            if (strcmp(expected_hash, "-") != 0 &&
                strcmp(expected_hash, hash) != 0) {
                snprintf(reason, reason_capacity,
                         "program %s on the worker does "
                         "not match the client's program "
                         "hash",
                         program);
                free(hash);
                free(resolved);
                return NULL;
            }
            free(hash);
            if (!absolute) {
                free(resolved);
                return freya_native_copy_string(program);
            }
            return resolved;
        }
    } else {
        for (i = 0; i < env->count && resolved == NULL; i++) {
            const char *entry = env->items[i];
            const char *cursor;
            if (strncmp(entry, "PATH=", 5) != 0) continue;
            cursor = entry + 5;
            for (;;) {
                const char *sep = strchr(
                    cursor,
#if defined(_WIN32)
                    ';'
#else
                    ':'
#endif
                );
                size_t length =
                    sep == NULL ? strlen(cursor)
                                : (size_t)(sep - cursor);
                char *dir = freya_declared_copy_range(
                    cursor, length);
                char *candidate;
                struct stat info;
                if (dir == NULL) freya_declared_oom();
                candidate = freya_native_join_path(
                    dir[0] == '\0' ? "." : dir, program);
                free(dir);
                if (stat(candidate, &info) == 0 &&
#if defined(_WIN32)
                    (info.st_mode & _S_IFMT) == _S_IFREG
#else
                    S_ISREG(info.st_mode)
#endif
                ) {
                    resolved = candidate;
                    break;
                }
                free(candidate);
#if defined(_WIN32)
                {
                    FreyaNativeText with_exe;
                    char *dir2 = freya_declared_copy_range(
                        cursor, length);
                    char *candidate_exe;
                    memset(&with_exe, 0, sizeof with_exe);
                    freya_native_text_puts(&with_exe, program);
                    freya_native_text_puts(&with_exe, ".exe");
                    if (dir2 == NULL) freya_declared_oom();
                    candidate_exe = freya_native_join_path(
                        dir2[0] == '\0' ? "." : dir2,
                        with_exe.data);
                    free(dir2);
                    free(with_exe.data);
                    if (stat(candidate_exe, &info) == 0) {
                        resolved = candidate_exe;
                        break;
                    }
                    free(candidate_exe);
                }
#endif
                if (sep == NULL) break;
                cursor = sep + 1;
            }
        }
    }
    if (resolved == NULL) {
        snprintf(reason, reason_capacity,
                 "program %s is not available on the worker",
                 program);
        return NULL;
    }
    {
        char *hash = freya_remote_hash_file(resolved);
        if (hash == NULL) {
            snprintf(reason, reason_capacity,
                     "program %s is not available on the "
                     "worker",
                     program);
            free(resolved);
            return NULL;
        }
        if (strcmp(expected_hash, "-") != 0 &&
            strcmp(expected_hash, hash) != 0) {
            snprintf(reason, reason_capacity,
                     "program %s on the worker does not "
                     "match the client's program hash",
                     program);
            free(hash);
            free(resolved);
            return NULL;
        }
        free(hash);
    }
    return resolved;
}

void freya_remote_worker_handle_with_deadline(
    FreyaRemoteSocket socket_handle, const char *argv0,
    const char *worker_token, int auth_deadline_ms) {
    FreyaRemoteMessage auth;
    FreyaRemoteMessage request;
    char error[256];
    const char *token;
    const char *action_id;
    const char *root;
    const char *out_dir;
    const char *program_hash;
    long argv_count = 0;
    long env_count = 0;
    long input_count = 0;
    long output_count = 0;
    size_t at;
    size_t i;
    WorkerInput *inputs = NULL;
    const char **output_staging = NULL;
    char *sandbox = NULL;
    char *root_mirror = NULL;
    char *out_mirror = NULL;
    FreyaBatchItem item;
    int item_ready = 0;
    char reason[512];

    memset(&item, 0, sizeof item);
    memset(&request, 0, sizeof request);
    /* Authenticate before body: the first frame is
       tiny, capped, and under a total deadline counted
       from accept. A peer that cannot present the
       token is refused here, without the action body
       being read or allocated, and the client does not
       send the body until it sees auth-ok. */
    freya_remote_socket_timeouts(socket_handle,
                                 auth_deadline_ms,
                                 auth_deadline_ms);
    if (!freya_remote_message_recv_bounded(
            socket_handle, &auth,
            FREYA_REMOTE_MAX_AUTH_FIELD,
            FREYA_REMOTE_MAX_AUTH_MESSAGE, 4,
            auth_deadline_ms, error, sizeof error)) {
        printf("freya build-worker: refused: %s\n", error);
        fflush(stdout);
        return;
    }
    token = freya_remote_message_text(&auth, 2);
    if (auth.count != 3 ||
        strcmp(freya_remote_message_text(&auth, 0) == NULL
                   ? ""
                   : freya_remote_message_text(&auth, 0),
               FREYA_REMOTE_MAGIC) != 0 ||
        strcmp(freya_remote_message_text(&auth, 1) == NULL
                   ? ""
                   : freya_remote_message_text(&auth, 1),
               FREYA_REMOTE_VERSION) != 0) {
        freya_remote_message_free(&auth);
        send_error(socket_handle,
                   "malformed request or unsupported "
                   "protocol version");
        return;
    }
    if (token == NULL || !token_matches(worker_token, token)) {
        freya_remote_message_free(&auth);
        send_error(socket_handle, "auth token refused");
        return;
    }
    freya_remote_message_free(&auth);
    send_auth_ok(socket_handle);
    /* Authenticated: the body may legitimately be
       large and slow to compile against, so the bound
       returns to the per-frame idle timeout. */
    freya_remote_socket_timeouts(socket_handle, 1800000,
                                 1800000);
    if (!freya_remote_message_recv(socket_handle, &request,
                                   error, sizeof error)) {
        printf("freya build-worker: refused: %s\n", error);
        fflush(stdout);
        return;
    }
    if (request.count < 5) {
        send_error(socket_handle, "malformed request");
        goto cleanup;
    }
    action_id = freya_remote_message_text(&request, 0);
    root = freya_remote_message_text(&request, 1);
    out_dir = freya_remote_message_text(&request, 2);
    program_hash = freya_remote_message_text(&request, 3);
    if (!text_clean(action_id) || !text_clean(root) ||
        !text_clean(out_dir) || program_hash == NULL ||
        (strcmp(program_hash, "-") != 0 &&
         !hash_spelling_valid(program_hash))) {
        send_error(socket_handle, "malformed request");
        goto cleanup;
    }
    argv_count =
        freya_remote_message_count(&request, 4, 100000);
    if (argv_count < 1) {
        send_error(socket_handle,
                   "the action declares no argv");
        goto cleanup;
    }
    at = 5 + (size_t)argv_count;
    if (at >= request.count) {
        send_error(socket_handle, "malformed request");
        goto cleanup;
    }
    env_count =
        freya_remote_message_count(&request, at, 100000);
    if (env_count < 0) {
        send_error(socket_handle, "malformed request");
        goto cleanup;
    }
    at += 1 + (size_t)env_count;
    if (at >= request.count) {
        send_error(socket_handle, "malformed request");
        goto cleanup;
    }
    input_count =
        freya_remote_message_count(&request, at, 100000);
    if (input_count < 0) {
        send_error(socket_handle, "malformed request");
        goto cleanup;
    }
    at += 1 + (size_t)input_count * 5;
    if (at >= request.count) {
        send_error(socket_handle, "malformed request");
        goto cleanup;
    }
    output_count =
        freya_remote_message_count(&request, at, 100000);
    if (output_count < 0 ||
        at + 1 + (size_t)output_count != request.count) {
        send_error(socket_handle, "malformed request");
        goto cleanup;
    }
    for (i = 0; i < (size_t)argv_count; i++) {
        if (!text_clean(
                freya_remote_message_text(&request, 5 + i))) {
            send_error(socket_handle,
                       "the action argv is malformed");
            goto cleanup;
        }
    }
    for (i = 0; i < (size_t)env_count; i++) {
        const char *entry = freya_remote_message_text(
            &request, 6 + (size_t)argv_count + i);
        const char *equals =
            entry == NULL ? NULL : strchr(entry, '=');
        if (!text_clean(entry) || equals == NULL ||
            equals == entry) {
            send_error(socket_handle,
                       "the action environment is "
                       "malformed");
            goto cleanup;
        }
    }
    inputs = (WorkerInput *)calloc(
        input_count == 0 ? 1 : (size_t)input_count,
        sizeof *inputs);
    if (inputs == NULL) freya_declared_oom();
    at = 7 + (size_t)argv_count + (size_t)env_count;
    for (i = 0; i < (size_t)input_count; i++) {
        size_t m;
        char hex[65];
        inputs[i].staging =
            freya_remote_message_text(&request, at);
        inputs[i].original =
            freya_remote_message_text(&request, at + 1);
        inputs[i].hash =
            freya_remote_message_text(&request, at + 2);
        inputs[i].mode =
            freya_remote_message_count(&request, at + 3, 511);
        inputs[i].data =
            (const unsigned char *)request.fields[at + 4];
        inputs[i].length = request.lengths[at + 4];
        at += 5;
        if (inputs[i].staging == NULL ||
            !freya_remote_staging_path_valid(
                inputs[i].staging) ||
            !text_clean(inputs[i].original) ||
            !hash_spelling_valid(inputs[i].hash) ||
            inputs[i].mode < 0) {
            send_error(socket_handle,
                       "a declared input is malformed or "
                       "its staging path escapes the "
                       "sandbox");
            goto cleanup;
        }
        freya_crypto_sha256_hex(inputs[i].data,
                                inputs[i].length, hex);
        if (strcmp(hex, inputs[i].hash) != 0) {
            send_error(socket_handle,
                       "a declared input does not match "
                       "its content hash");
            goto cleanup;
        }
        for (m = 0; m < i; m++) {
            if (strcmp(inputs[m].staging,
                       inputs[i].staging) == 0) {
                send_error(socket_handle,
                           "two declared inputs stage to "
                           "the same worker path");
                goto cleanup;
            }
        }
    }
    output_staging = (const char **)calloc(
        output_count == 0 ? 1 : (size_t)output_count,
        sizeof *output_staging);
    if (output_staging == NULL) freya_declared_oom();
    at = 8 + (size_t)argv_count + (size_t)env_count +
         (size_t)input_count * 5;
    for (i = 0; i < (size_t)output_count; i++) {
        size_t m;
        output_staging[i] =
            freya_remote_message_text(&request, at + i);
        if (output_staging[i] == NULL ||
            !freya_remote_staging_path_valid(
                output_staging[i])) {
            send_error(socket_handle,
                       "a declared output staging path "
                       "escapes the sandbox");
            goto cleanup;
        }
        for (m = 0; m < i; m++) {
            if (strcmp(output_staging[m],
                       output_staging[i]) == 0) {
                send_error(socket_handle,
                           "two declared outputs stage to "
                           "the same worker path");
                goto cleanup;
            }
        }
    }

    sandbox = make_sandbox();
    if (sandbox == NULL) {
        send_error(socket_handle,
                   "the worker cannot create a staging "
                   "sandbox");
        goto cleanup;
    }
    root_mirror = freya_native_join_path(sandbox, "root");
    out_mirror = freya_native_join_path(sandbox, "out");
    {
        char *tmp_dir = freya_native_join_path(sandbox, "tmp");
        char *home_dir =
            freya_native_join_path(sandbox, "home");
        int made = freya_build_make_directories(root_mirror) &&
                   freya_build_make_directories(out_mirror) &&
                   freya_build_make_directories(tmp_dir) &&
                   freya_build_make_directories(home_dir);
        free(tmp_dir);
        free(home_dir);
        if (!made) {
            send_error(socket_handle,
                       "the worker cannot create a staging "
                       "sandbox");
            goto cleanup;
        }
    }
    for (i = 0; i < (size_t)input_count; i++) {
        inputs[i].staged_path = freya_native_join_path(
            sandbox, inputs[i].staging);
        if (!write_staged(inputs[i].staged_path,
                          inputs[i].data, inputs[i].length,
                          inputs[i].mode)) {
            send_error(socket_handle,
                       "the worker cannot stage a declared "
                       "input");
            goto cleanup;
        }
    }
    for (i = 0; i < (size_t)output_count; i++) {
        char *staged = freya_native_join_path(
            sandbox, output_staging[i]);
        freya_build_make_parent_directories(staged);
        free(staged);
    }

    /* Effective argv and env: root and output spellings
       become sandbox mirrors, an external input's
       original spelling becomes its staged path, and a
       FREYA_STD naming a shipped external tree becomes
       the staged tree, so code generation reads the
       bytes the client hashed. */
    item.id = freya_native_copy_string(action_id);
    item.cwd = freya_native_copy_string(root_mirror);
    item.log_path =
        freya_native_join_path(sandbox, "action.log");
    item.declared_env = 1;
    item.hermetic = 1;
    item.external_sandbox = 1;
    item.root = freya_native_copy_string(root);
    item.out_dir = freya_native_copy_string(out_dir);
    item.sandbox_dir = freya_native_copy_string(sandbox);
    item.effective_cwd =
        freya_native_copy_string(root_mirror);
    item_ready = 1;
    for (i = 0; i < (size_t)argv_count; i++) {
        const char *from[2] = {out_dir, root};
        const char *to[2] = {out_mirror, root_mirror};
        char *token_text = freya_remote_rewrite_token(
            freya_remote_message_text(&request, 5 + i), from,
            to);
        size_t m;
        for (m = 0; m < (size_t)input_count; m++) {
            if (strncmp(inputs[m].staging, "external/", 9) ==
                0) {
                const char *ext_from[2] = {
                    inputs[m].original, NULL};
                const char *ext_to[2] = {
                    inputs[m].staged_path, NULL};
                char *rewritten = freya_remote_rewrite_token(
                    token_text, ext_from, ext_to);
                free(token_text);
                token_text = rewritten;
            }
        }
        freya_declared_list_add_or_oom(&item.effective_argv,
                                       token_text);
        free(token_text);
    }
    for (i = 0; i < (size_t)env_count; i++) {
        const char *entry = freya_remote_message_text(
            &request, 6 + (size_t)argv_count + i);
        const char *from[2] = {out_dir, root};
        const char *to[2] = {out_mirror, root_mirror};
        char *rewritten =
            freya_remote_rewrite_token(entry, from, to);
        size_t m;
        for (m = 0; m < (size_t)input_count; m++) {
            if (strncmp(inputs[m].staging, "external/", 9) ==
                0) {
                const char *ext_from[2] = {
                    inputs[m].original, NULL};
                const char *ext_to[2] = {
                    inputs[m].staged_path, NULL};
                char *next = freya_remote_rewrite_token(
                    rewritten, ext_from, ext_to);
                free(rewritten);
                rewritten = next;
            }
        }
        if (strncmp(rewritten, "FREYA_STD=", 10) == 0) {
            char *staging =
                freya_remote_external_staging(rewritten + 10);
            if (staging != NULL) {
                char *staged_dir =
                    freya_native_join_path(sandbox, staging);
                int shipped = 0;
                for (m = 0; m < (size_t)input_count; m++) {
                    if (strncmp(inputs[m].staging, staging,
                                strlen(staging)) == 0 &&
                        inputs[m].staging[strlen(staging)] ==
                            '/') {
                        shipped = 1;
                    }
                }
                if (shipped) {
                    free(rewritten);
                    rewritten = NULL;
                    {
                        FreyaNativeText entry_text;
                        memset(&entry_text, 0,
                               sizeof entry_text);
                        freya_native_text_puts(&entry_text,
                                               "FREYA_STD=");
                        freya_native_text_puts(&entry_text,
                                               staged_dir);
                        rewritten = entry_text.data;
                    }
                }
                free(staged_dir);
                free(staging);
            }
        }
        freya_declared_list_add_or_oom(&item.effective_env,
                                       rewritten);
        free(rewritten);
    }
    {
        char *tmp_dir = freya_native_join_path(sandbox, "tmp");
        char *home_dir =
            freya_native_join_path(sandbox, "home");
        set_env_entry(&item.effective_env, "TMPDIR", tmp_dir);
        set_env_entry(&item.effective_env, "TEMP", tmp_dir);
        set_env_entry(&item.effective_env, "TMP", tmp_dir);
#if defined(_WIN32)
        set_env_entry(&item.effective_env, "USERPROFILE",
                      home_dir);
#else
        set_env_entry(&item.effective_env, "HOME", home_dir);
#endif
        free(tmp_dir);
        free(home_dir);
    }
    for (i = 0; i < (size_t)input_count; i++) {
        freya_declared_list_add_or_oom(&item.inputs,
                                       inputs[i].staged_path);
    }
    for (i = 0; i < (size_t)output_count; i++) {
        char *staged = freya_native_join_path(
            sandbox, output_staging[i]);
        freya_declared_list_add_or_oom(&item.outputs, staged);
        free(staged);
    }
    {
        char *program = resolve_program(
            item.effective_argv.items[0], program_hash,
            sandbox, root_mirror, &item.effective_env,
            argv0, reason, sizeof reason);
        if (program == NULL) {
            send_error(socket_handle, reason);
            goto cleanup;
        }
        free(item.effective_argv.items[0]);
        item.effective_argv.items[0] = program;
    }

    item.status = freya_native_run_one(&item);
    {
        FreyaRemoteMessage response;
        size_t log_length = 0;
        int log_truncated = 0;
        unsigned char *log = read_capped(
            item.log_path, FREYA_REMOTE_MAX_LOG, &log_length,
            &log_truncated);
        char number[32];
        memset(&response, 0, sizeof response);
        if (item.status == 0) {
            for (i = 0; i < (size_t)output_count; i++) {
                if (!output_is_regular(
                        sandbox, item.outputs.items[i])) {
                    snprintf(reason, sizeof reason,
                             "the action did not produce "
                             "declared output %s as a "
                             "regular file",
                             output_staging[i]);
                    send_error(socket_handle, reason);
                    free(log);
                    goto cleanup;
                }
            }
        }
        freya_remote_message_add_text(&response,
                                      FREYA_REMOTE_MAGIC);
        freya_remote_message_add_text(&response,
                                      FREYA_REMOTE_VERSION);
        freya_remote_message_add_text(&response, "ok");
        snprintf(number, sizeof number, "%d", item.status);
        freya_remote_message_add_text(&response, number);
        if (log == NULL) {
            freya_remote_message_add_text(&response, "");
        } else if (log_truncated) {
            static const char marker[] =
                "\n[log truncated by the worker]\n";
            FreyaNativeText text;
            memset(&text, 0, sizeof text);
            freya_native_text_putn(
                &text, (const char *)log,
                log_length > sizeof marker
                    ? log_length - sizeof marker
                    : 0);
            freya_native_text_puts(&text, marker);
            freya_remote_message_add(&response, text.data,
                                     text.length);
            free(text.data);
        } else {
            freya_remote_message_add(&response, log,
                                     log_length);
        }
        free(log);
        freya_remote_message_add_text(&response, sandbox);
        snprintf(number, sizeof number, "%ld",
                 item.status == 0 ? output_count : 0);
        freya_remote_message_add_text(&response, number);
        if (item.status == 0) {
            for (i = 0; i < (size_t)output_count; i++) {
                size_t length = 0;
                int truncated = 0;
                unsigned char *data = read_capped(
                    item.outputs.items[i],
                    FREYA_REMOTE_MAX_FIELD, &length,
                    &truncated);
                char hex[65];
                struct stat info;
                long mode = 0;
                if (data == NULL || truncated) {
                    freya_remote_message_free(&response);
                    send_error(socket_handle,
                               "a declared output exceeds "
                               "the remote execution "
                               "message bound");
                    free(data);
                    goto cleanup;
                }
                freya_crypto_sha256_hex(data, length, hex);
                if (stat(item.outputs.items[i], &info) == 0) {
#if !defined(_WIN32)
                    mode = (long)(info.st_mode & 0777);
#endif
                }
                freya_remote_message_add_text(
                    &response, output_staging[i]);
                freya_remote_message_add_text(&response, hex);
                snprintf(number, sizeof number, "%ld", mode);
                freya_remote_message_add_text(&response,
                                              number);
                freya_remote_message_add(&response, data,
                                         length);
                free(data);
            }
        }
        freya_remote_message_send(socket_handle, &response);
        freya_remote_message_free(&response);
        printf("freya build-worker: executed %s status %d\n",
               action_id, item.status);
        fflush(stdout);
    }

cleanup:
    if (item_ready) {
        free(item.id);
        free(item.cwd);
        free(item.log_path);
        free(item.root);
        free(item.out_dir);
        freya_declared_list_free(&item.env);
        freya_declared_list_free(&item.argv);
        freya_declared_list_free(&item.inputs);
        freya_declared_list_free(&item.outputs);
        freya_sandbox_item_clear(&item);
    }
    if (inputs != NULL) {
        for (i = 0; i < (size_t)input_count; i++) {
            free(inputs[i].staged_path);
        }
        free(inputs);
    }
    free(output_staging);
    free(root_mirror);
    free(out_mirror);
    if (sandbox != NULL) {
        freya_build_remove_tree(sandbox);
        free(sandbox);
    }
    freya_remote_message_free(&request);
}

void freya_remote_worker_handle(
    FreyaRemoteSocket socket_handle, const char *argv0,
    const char *worker_token) {
    freya_remote_worker_handle_with_deadline(
        socket_handle, argv0, worker_token,
        FREYA_REMOTE_AUTH_DEADLINE_MS);
}
