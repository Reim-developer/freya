#ifndef FREYA_BUILD_NATIVE_INTERNAL_H
#define FREYA_BUILD_NATIVE_INTERNAL_H

#include <stddef.h>

#include "freya/build_file.h"
#include "freya/value.h"

/* Native executor host, split by responsibility:
     native_manifest.c  manifest serialization: the
                        prepared declared graph and the
                        generated C++ graph as one
                        tab-separated, percent-escaped
                        string for std/build_executor
     native_host.c      dumb host primitives (hash, file
                        IO, directories) and the entry
                        point
     native_batch.c     the parallel argv batch primitive
     native_sandbox.c   hermetic staging sandbox: declared
                        inputs in, declared outputs out,
                        scrubbed environment, and the
                        Linux Landlock confinement
     remote_cache.c     HTTP content-addressed cache
                        client and the bundle base64
     remote_exec.c      remote execution client: worker
                        address validation and hermetic
                        action dispatch with local
                        fallback
     remote_worker.c    the build-worker command and
                        accept loop
     remote_worker_action.c
                        one worker action: request
                        validation, staging sandbox,
                        spawn, declared outputs only
   No freshness or scheduling decision lives here; the
   executor is Freya code. */

/* ---- Small dynamic string ---- */

typedef struct {
    char *data;
    size_t length;
    size_t capacity;
} FreyaNativeText;

void freya_native_text_putn(FreyaNativeText *text, const char *value,
                      size_t length);
void freya_native_text_puts(FreyaNativeText *text, const char *value);
char *freya_native_copy_string(const char *value);
char *freya_native_join_path(const char *left, const char *right);
void freya_native_manifest_field(FreyaNativeText *manifest, const char *value,
                           int first);
void freya_native_manifest_line_end(FreyaNativeText *manifest);
char *freya_native_build_manifest(FreyaArena *arena,
                            const FreyaDeclaredGraph *graph,
                            const char *out_dir,
                            FreyaNativeBuildOptions options,
                            const char *toolchain,
                            FreyaDiagList *diags);

/* One action in a batch the executor asks the host to
   run. argv/env/cwd are the declared spellings; when
   hermetic is set the sandbox rewrites them into the
   effective_* spellings inside the staging directory
   and collects the declared outputs afterwards. */
typedef struct {
    char *id;
    char *cwd;
    char *log_path;
    int declared_env;
    int hermetic;
    char *root;
    char *out_dir;
    FreyaBuildStringList env;
    FreyaBuildStringList argv;
    FreyaBuildStringList inputs;
    FreyaBuildStringList outputs;
    /* Set when a remote worker already settled this
       item (status, log, outputs); the local batch
       skips it. Also set on the rest of a batch after
       a remote failure, as the fail-fast cancel. */
    int remote_done;
    /* Set by the remote worker, which stages its own
       sandbox: the batch spawn confines and captures
       the log but neither prepares nor collects. */
    int external_sandbox;
    /* Sandbox state, filled by freya_sandbox_prepare. */
    char *sandbox_dir;
    /* Where the project root mirrors inside the sandbox,
       and the common ancestor of the root and every
       external .frey input (a path dependency's files)
       when one exists: the mirror preserves the root's
       depth below that ancestor, so a relative path
       dependency resolves to its staged copy. Both NULL
       until freya_sandbox_prepare fills them; without
       external inputs the root mirrors at sandbox/root
       and mirror_ancestor stays NULL. */
    char *root_mirror;
    char *mirror_ancestor;
    char *effective_cwd;
    FreyaBuildStringList effective_env;
    FreyaBuildStringList effective_argv;
    int status;
} FreyaBatchItem;

/* Hermetic staging sandbox (native_sandbox.c). Prepare
   creates <out>/.freya-sandbox/<action>/ holding copies
   of the declared inputs under root/ and out/ mirrors,
   rewrites argv and env paths into it, and scrubs the
   environment to the declared entries plus sandbox
   HOME/TMPDIR. Collect copies the declared outputs back
   (rewriting depfile paths to the real tree) and
   removes the sandbox; discard removes it without
   collecting. Confine applies the Linux Landlock
   confinement in the forked child and is a no-op where
   Landlock is unavailable; staging and verification
   still apply there. Prepare and collect return 1 on
   success and 0 with a message appended to the action
   log on failure. */
int freya_sandbox_prepare(FreyaBatchItem *item);
int freya_sandbox_collect(FreyaBatchItem *item);
void freya_sandbox_discard(FreyaBatchItem *item);
void freya_sandbox_confine(const FreyaBatchItem *item);
void freya_sandbox_item_clear(FreyaBatchItem *item);

/* Remote action cache client (remote_cache.c). Get and
   put return a malloc-owned outcome string for the
   executor: "miss", "stored", "error\t<message>", or
   "hit\n<bundle>". The bundle's binary spelling is
   strict base64; read returns NULL when the file cannot
   be read, write returns 0 on any malformed encoding or
   IO failure. */
char *freya_remote_cache_get(const char *base_url,
                             const char *auth_env,
                             const char *key);
char *freya_remote_cache_put(const char *base_url,
                             const char *auth_env,
                             const char *key,
                             const char *body,
                             size_t body_length);
char *freya_remote_cache_read_base64(const char *path);
int freya_remote_cache_write_base64(const char *path,
                                    const char *encoded,
                                    size_t length);

/* Remote execution (remote_exec.c, remote_worker.c).
   The auth variable name rule is shared with the remote
   cache. Parse splits a host:port or [ipv6]:port
   address; allow_zero_port is the worker --listen
   spelling only. */
int freya_remote_auth_env_name_valid(const char *name);
/* A host spelling that is loopback by construction:
   "localhost" (any case, optional trailing dot), an
   IPv4 literal in 127.0.0.0/8, or the IPv6 loopback
   literal. Anything else - a DNS name that merely
   starts with "127.", a shorthand or octal address
   form, 0.0.0.0, "::" - is not loopback, however it
   might resolve. Shared by the worker listen policy
   and the remote cache URL policy
   (remote_protocol.c). */
int freya_remote_host_is_loopback(const char *host);
int freya_remote_worker_parse(const char *address,
                              int allow_zero_port,
                              char *host_out,
                              size_t host_capacity,
                              int *port_out, char *error,
                              size_t error_capacity);

/* native_host.c: the string argument of a host primitive,
   or "" when the argument is not a string. */
const char *freya_native_arg_string(const FreyaValue *args,
                                    size_t at);

/* native_batch.c: the build_host_run_batch host function. */
int freya_native_host_run_batch(void *userdata,
                               const FreyaValue *args,
                               size_t argc, FreyaValue *result,
                               char *error,
                               size_t error_capacity);

#endif
