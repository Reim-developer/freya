#define _POSIX_C_SOURCE 200809L

#include "vm/internal.h"

#include <stdlib.h>
#include <string.h>

#include "core/alloc.h"
#include "freya/gc.h"
#include "vm/platform.h"

/* Real OS threads with isolated heaps.
 *
 * Shared-state model: there is none by default. Each thread runs
 * its own VM on its own heap (reference counts, pools, and the
 * cycle collector are thread-local), so no Freya value is ever
 * touched by two threads and data races are impossible by
 * construction. The only shared objects are channels, whose
 * queue is mutex-protected native state, and the read-only
 * compiled program.
 *
 * Values cross a thread boundary (channel send, thread entry
 * captures, join result) as deep copies, never as shared heap
 * objects. A channel leaf value crosses without a serialized
 * tree: a scalar (void, the sized numerics, boolean,
 * character, float, ptr, range) inline in the queue slot, a
 * string or a flat scalar array as one transit block shaped
 * like the receiver heap object and adopted by the receiver
 * heap in one step, and a channel or join handle as its
 * retained native state. A leaf has no nested heap value, so
 * no sharing, cycle, or native reference inside it can be
 * lost by skipping the tree; the copy is still made at send,
 * so later sender mutation is never visible to the receiver
 * and the receiver object is private to its heap. Every other
 * channel value, and thread entry captures and join results,
 * cross as a serialized tree: the sender walks its value
 * into a plain C tree, the receiver materializes a fresh
 * value in its own heap. Sharing and cycles inside one
 * copied graph are preserved through a memo table. Futures,
 * tasks, and iterators (including generators) cannot cross:
 * they name suspended execution in one heap, and the checker
 * rejects them statically when the type is known. Channels
 * and join handles cross by reference, increfing the native
 * state; joining a transferred handle from another thread is
 * safe, and a second join reports the already-joined error.
 * Inside a serialized graph, a flat array of one scalar
 * kind crosses as one memcpy buffer instead of a node per
 * element. A ptr crosses as the raw address; dereferencing
 * it on another thread is the caller's unsafe responsibility.
 *
 * A channel value is a heap array of one slot holding the native
 * queue address as an integer. The pool hook below decrefs the queue
 * when the last heap reference dies, including through cycle
 * collection, so a channel in a dropped cycle still closes its
 * native state exactly once. Join handles work the same way. */

/* Serialized value tree: plain malloc memory, no heap refs. */
typedef struct Serial Serial;
struct Serial {
    FreyaTypeKind kind;
    int64_t integer_value;
    uint64_t uint_value;
    double float_value;
    char *bytes; /* string bytes, owned */
    size_t length; /* string length, item count, tuple length */
    Serial **items;
    const void *decl; /* struct/enum declaration, read-only */
    size_t variant;
    void *native; /* channel queue or join state, increfed */
    size_t id;    /* memo id for array-like sharing */
    int flat_kind; /* scalar kind when bytes holds a flat
                      array of length elements, else 0 */
    int is_shared; /* SHARED array, map, set, or dynamic form:
                      the sharing graph inside the transferred
                      value is preserved, identity across the
                      thread is cut as for every value */
};

typedef struct {
    const FreyaArray *source;
    size_t id;
} SerializeMemoSlot;

typedef struct {
    /* Memo of array-like identities already in the tree, an
       open-addressing hash table keyed by heap address so
       sharing and cycles survive the crossing and a deep
       graph stays linear instead of rescanning every
       registered identity per level. Ids are dense in
       registration order, which is what the receiving
       side's registry array is indexed by. */
    SerializeMemoSlot *memo;
    size_t count;
    size_t capacity; /* power of two, zero until first register */
    size_t serial_nodes; /* tree nodes allocated by the walk */
    int failed;
    char message[160];
} SerializeState;

static Serial *serial_new(FreyaTypeKind kind) {
    Serial *node = (Serial *)freya_xrealloc(NULL, sizeof *node);
    memset(node, 0, sizeof *node);
    node->kind = kind;
    return node;
}

/* Frees a serialized tree on an explicit worklist, children
   before their parent in construction order, exactly as the
   recursive walk freed it. A tree nested 200,000 levels
   deep - a deep value queued on a channel that closes, or
   materialized and then released - used to overflow the C
   stack here even when every other walk over it was
   heap-bound. The worklist is per-call scratch with a small
   inline buffer, growing only through freya_xrealloc, the
   fatal E1008 out-of-memory path: disposal has no failure
   channel and may run on whichever thread drops the last
   channel or join reference, so it owns no thread-local
   state and is not charged to an embedding memory cap. */
static void serial_free(Serial *node) {
    typedef struct {
        Serial *node;
        size_t next;
    } SerialFreeFrame;
    SerialFreeFrame inline_frames[16];
    SerialFreeFrame *frames = inline_frames;
    size_t count = 0;
    size_t capacity = 16;
    if (node == NULL) {
        return;
    }
    /* Shared array-like nodes appear once in the tree; the memo
       second occurrence is a back-reference node with no items,
       freed as a plain node. */
    frames[count].node = node;
    frames[count].next = 0;
    count++;
    while (count > 0) {
        SerialFreeFrame *frame = &frames[count - 1];
        Serial *current = frame->node;
        if (current->items != NULL && frame->next < current->length) {
            Serial *child = current->items[frame->next++];
            if (count == capacity) {
                SerialFreeFrame *grown =
                    (SerialFreeFrame *)freya_xrealloc(
                        NULL, capacity * 2 * sizeof *grown);
                memcpy(grown, frames, count * sizeof *grown);
                if (frames != inline_frames) {
                    free(frames);
                }
                frames = grown;
                capacity *= 2;
            }
            frames[count].node = child;
            frames[count].next = 0;
            count++;
            continue;
        }
        count--;
        free(current->items);
        free(current->bytes);
        free(current);
    }
    if (frames != inline_frames) {
        free(frames);
    }
}

/* Native channel queue. Capacity is explicit: -1 is the
   unbounded channel (capacity: unbounded), 0 is a
   rendezvous channel (NEW Channel OF T(0): a send completes only
   when a receiver takes the value), and a positive capacity
   bounds the queue. A sender that cannot complete yet waits as
   a pending send, in FIFO order: a blocking rendezvous sender
   on its own stack, an async or select sender on the heap. A
   receiver takes queued values first, then the oldest pending
   send; freeing queue space promotes pending sends into the
   queue. Closing fails every pending send (its send reports
   false) while queued values still drain. */
/* One value in transit on a channel, tagged by form. A leaf
   allocates no Serial node:
   - SCALAR: the value itself, inline in the queue slot or
     pending send; the copy under the channel mutex is the
     whole cross-thread transfer.
   - STRING / FLAT_ARRAY: one plain malloc transit block in
     block, shaped like the receiver heap object (see
     freya_value_string_adopt), filled from the sender value
     at send and adopted by the receiver heap at receive.
     The block is in no thread's heap while in transit: no
     refcount, pool, collector, or accounting state crosses.
   - NATIVE: a channel or join handle as its retained native
     state in native, with the handle kind in scalar.kind;
     materialization builds the receiver handle value around
     it and takes the reference over.
   - SERIAL: a serialized tree in node, for every value with
     nested heap values, preserving sharing, cycles, and
     native channel/join references inside the graph.
   EMPTY owns nothing: a taken, promoted, materialized, or
   disposed value is cleared to it, so ownership moves are
   visible at every handoff instead of leaving a stale
   pointer in the slot that gave the value up. */
typedef enum {
    CHANNEL_VALUE_EMPTY = 0,
    CHANNEL_VALUE_SCALAR,
    CHANNEL_VALUE_STRING,
    CHANNEL_VALUE_FLAT_ARRAY,
    CHANNEL_VALUE_NATIVE,
    CHANNEL_VALUE_SERIAL
} ChannelValueKind;

typedef struct {
    ChannelValueKind kind;
    Serial *node;       /* SERIAL */
    FreyaValue scalar;  /* SCALAR; NATIVE handle kind */
    void *block;        /* STRING / FLAT_ARRAY transit block */
    void *native;       /* NATIVE retained state */
} ChannelValue;

static void channel_value_dispose(ChannelValue *value);

/* Clears a value to EMPTY after its ownership moved out. */
static void channel_value_clear(ChannelValue *value) {
    memset(value, 0, sizeof *value);
    value->scalar = freya_value_void();
}

typedef struct PendingSend PendingSend;
typedef struct ChannelState {
    FreyaMutex mutex;
    FreyaCond not_empty;
    FreyaCond not_full;
    ChannelValue *queue;
    size_t head;
    size_t count;
    size_t queue_capacity;
    int64_t capacity; /* -1 unbounded, 0 rendezvous, >0 bounded */
    int closed;
    size_t refcount;
    PendingSend *pending_head;
    PendingSend *pending_tail;
    size_t recv_waiters; /* blocking receivers waiting now */
    size_t send_waiters; /* blocking senders waiting now */
    size_t select_recv_interest; /* selects waiting to receive */
    size_t select_send_interest; /* selects waiting to send */
    size_t async_recv_waiters;   /* async receivers waiting */
    /* Reactors of VMs with an async waiter or select on this
       channel: a state change wakes exactly these loops
       through uv_async, never every parked VM. One entry
       per distinct reactor, however many waiters that VM
       has on the channel: the count tracks those waiters,
       and the entry holds one reactor reference while the
       count is nonzero. Signaling therefore costs one
       uv_async_send per waiting VM, never one per waiter. */
    struct {
        FreyaReactor *reactor;
        size_t count;
    } *reactors;
    size_t reactor_count;
    size_t reactor_capacity;
} ChannelState;

struct PendingSend {
    ChannelValue value; /* owned until taken */
    ChannelState *channel;
    int taken;  /* a receiver or the queue took the value */
    int failed; /* the channel closed first */
    int heap;   /* heap-allocated (async/select), else stack */
    PendingSend *next;
};

static void channel_retain(ChannelState *channel) {
    freya_mutex_lock(&channel->mutex);
    channel->refcount++;
    freya_mutex_unlock(&channel->mutex);
}

static void serial_dispose(Serial *node);
typedef struct JoinState JoinState;
static void join_release(JoinState *join);

static void channel_release(ChannelState *channel) {
    size_t i;
    int last;
    freya_mutex_lock(&channel->mutex);
    last = --channel->refcount == 0;
    freya_mutex_unlock(&channel->mutex);
    if (!last) {
        return;
    }
    for (i = 0; i < channel->count; i++) {
        channel_value_dispose(
            &channel->queue[(channel->head + i) %
                            channel->queue_capacity]);
    }
    free(channel->queue);
    while (channel->pending_head != NULL) {
        PendingSend *pending = channel->pending_head;
        channel->pending_head = pending->next;
        channel_value_dispose(&pending->value);
        if (pending->heap) {
            free(pending);
        }
    }
    {
        /* Interest entries are removed by their waiters
           before the last handle dies, because a waiter or
           select holds a channel handle; release any that
           remain rather than leak the reactor reference. */
        size_t r;
        for (r = 0; r < channel->reactor_count; r++) {
            freya_vm_reactor_release(
                channel->reactors[r].reactor);
        }
        free(channel->reactors);
    }
    freya_cond_destroy(&channel->not_empty);
    freya_cond_destroy(&channel->not_full);
    freya_mutex_destroy(&channel->mutex);
    free(channel);
}


/* Walks a serialized tree clearing channel references that
   materialization took over, so serial_free does not release
   them a second time. */
static void serial_clear_native(Serial *node) {
    Serial **work;
    size_t count = 0;
    size_t capacity = 16;
    if (node == NULL) {
        return;
    }
    if (node->items == NULL) {
        /* A leaf (scalar, string, flat array, channel, or
           join handle) holds at most its own native
           reference; no work array is allocated for it. */
        if (node->kind == FREYA_TYPE_CHANNEL ||
            node->kind == FREYA_TYPE_JOIN_HANDLE) {
            node->native = NULL;
        }
        return;
    }
    work = (Serial **)freya_xrealloc(NULL, capacity * sizeof *work);
    work[count++] = node;
    while (count > 0) {
        Serial *current = work[--count];
        size_t i;
        if (current->kind == FREYA_TYPE_CHANNEL ||
            current->kind == FREYA_TYPE_JOIN_HANDLE) {
            current->native = NULL;
        }
        for (i = 0; i < current->length && current->items != NULL;
             i++) {
            if (count == capacity) {
                capacity *= 2;
                work = (Serial **)freya_xrealloc(
                    work, capacity * sizeof *work);
            }
            work[count++] = current->items[i];
        }
    }
    free(work);
}

/* Frees a serialized tree that was never materialized,
   returning every channel reference it captured. */
static void serial_dispose(Serial *node) {
    Serial **work;
    size_t count = 0;
    size_t capacity = 16;
    if (node == NULL) {
        return;
    }
    if (node->items == NULL) {
        /* Leaf fast path, as in serial_clear_native: return
           the native reference, if any, and free the node
           without allocating a work array. */
        if (node->kind == FREYA_TYPE_CHANNEL &&
            node->native != NULL) {
            channel_release((ChannelState *)node->native);
        }
        if (node->kind == FREYA_TYPE_JOIN_HANDLE &&
            node->native != NULL) {
            join_release((JoinState *)node->native);
        }
        free(node->bytes);
        free(node);
        return;
    }
    work = (Serial **)freya_xrealloc(NULL, capacity * sizeof *work);
    work[count++] = node;
    while (count > 0) {
        Serial *current = work[--count];
        size_t i;
        if (current->kind == FREYA_TYPE_CHANNEL &&
            current->native != NULL) {
            channel_release((ChannelState *)current->native);
            current->native = NULL;
        }
        if (current->kind == FREYA_TYPE_JOIN_HANDLE &&
            current->native != NULL) {
            join_release((JoinState *)current->native);
            current->native = NULL;
        }
        for (i = 0; i < current->length && current->items != NULL;
             i++) {
            if (count == capacity) {
                capacity *= 2;
                work = (Serial **)freya_xrealloc(
                    work, capacity * sizeof *work);
            }
            work[count++] = current->items[i];
        }
    }
    free(work);
    serial_free(node);
}

/* Native join state. */
struct JoinState {
    FreyaMutex mutex;
    FreyaCond done_cond;
    FreyaThread thread;
    int started;
    int done;
    int joined;
    Serial *result;
    char *error; /* malloc'd, or NULL on success */
    size_t refcount;
};

static void join_release(JoinState *join) {
    int last;
    freya_mutex_lock(&join->mutex);
    last = --join->refcount == 0;
    freya_mutex_unlock(&join->mutex);
    if (!last) {
        return;
    }
    /* The last release happens only after the worker dropped
       its own reference at exit, so no OS thread is joined here:
       dropping a handle detaches, and the worker frees the state
       when it finishes. */
    serial_dispose(join->result);
    free(join->error);
    freya_cond_destroy(&join->done_cond);
    freya_mutex_destroy(&join->mutex);
    free(join);
}

static void join_retain(JoinState *join) {
    freya_mutex_lock(&join->mutex);
    join->refcount++;
    freya_mutex_unlock(&join->mutex);
}

/* Pool hook: identify channel and join-handle objects by the
   native pointer in slot 0. Every other array-like object is
   ignored. A registry keyed by heap address would also work;
   slot 0 plus a magic tag in slot 1 is simpler and survives
   cycle collection, where the value kind is not recorded. */
#define FREYA_NATIVE_CHANNEL_TAG INT64_C(0x4652455941434841)
#define FREYA_NATIVE_JOIN_TAG INT64_C(0x46524559414a4f49)

static void native_pool_hook(FreyaArray *array) {
    if (array->length >= 2 && array->items[0].kind == FREYA_TYPE_PTR) {
        if (array->items[1].integer_value == FREYA_NATIVE_CHANNEL_TAG) {
            channel_release(
                (ChannelState *)freya_value_as_ptr(array->items[0]));
            array->items[1] = freya_value_integer(0);
        } else if (array->items[1].integer_value ==
                   FREYA_NATIVE_JOIN_TAG) {
            join_release(
                (JoinState *)freya_value_as_ptr(array->items[0]));
            array->items[1] = freya_value_integer(0);
        }
    }
}

void freya_vm_register_native_finalizers(void) {
    static int registered;
    if (!registered) {
        registered = 1;
        freya_value_set_pool_hook(native_pool_hook);
    }
}

static FreyaValue native_handle_value(FreyaTypeKind kind, void *native,
                                      int64_t tag) {
    FreyaValue value = freya_value_heap(kind, 2);
    value.array->items[0] = freya_value_ptr(native);
    value.array->items[1] = freya_value_integer(tag);
    return value;
}

/* Whether an array is a flat leaf: empty, or every element
   the same scalar kind with no heap reference. The element
   kind is reported when the array is non-empty. One test
   serves the serialized flat buffer and the channel transit
   block, so the two paths can never disagree on what a leaf
   array is. */
static int flat_array_kind(const FreyaArray *array,
                           FreyaTypeKind *kind_out) {
    FreyaTypeKind flat;
    size_t k;
    if (array->length == 0) {
        *kind_out = FREYA_TYPE_VOID;
        return 1;
    }
    flat = array->items[0].kind;
    if (flat != FREYA_TYPE_INTEGER && flat != FREYA_TYPE_I32 &&
        flat != FREYA_TYPE_U32 && flat != FREYA_TYPE_U64 &&
        flat != FREYA_TYPE_FLOAT && flat != FREYA_TYPE_F32 &&
        flat != FREYA_TYPE_BOOLEAN &&
        flat != FREYA_TYPE_CHARACTER) {
        return 0;
    }
    for (k = 1; k < array->length; k++) {
        if (array->items[k].kind != flat) {
            return 0;
        }
    }
    *kind_out = flat;
    return 1;
}

/* Iterative deep copy. Serializing a value nested 200,000
   levels deep for a channel, thread entry, or join result
   used to recurse once per level - and was in fact refused
   past depth 512 with a concurrency error, so a deep value
   simply could not cross a thread. Materializing the tree
   on the receiving side recursed the same way. Both walks
   now run on explicit heap worklists with no depth cap:
   the only bound is memory, and growing a worklist fails
   through freya_xrealloc, the fatal E1008 out-of-memory
   path, exactly as allocating the tree nodes themselves
   always did. The worklists are per-call scratch, not
   program heap, so they are not charged to an embedding
   memory cap; the materialized values allocate through the
   ordinary charged heap paths on the receiving thread.

   Order and identity are the recursive walks': nodes
   allocate parent before children, children serialize left
   to right, an array-like identity registers in the memo
   before its contents walk (so a cycle back to it becomes
   a back-reference and shared identity survives), channel
   and join references retain at the point their node is
   built, and a failed walk - a Future, Task, iterator, or
   Callback inside the graph - still completes the tree
   with void nodes in place of everything after the failure,
   so disposal returns every native reference taken. On the
   receiving side a container registers before its contents
   fill, map and set entries insert in serialized order,
   and the registry releases in id order at the root. No
   Freya code runs during either walk, so nothing can
   mutate the graph mid-copy or observe it half-built. */

/* Registers an array-like identity, or reports the id it
   already has. Returns 1 when the identity was present. */
static int serialize_memo_enter(SerializeState *state,
                                const FreyaArray *source,
                                size_t *id_out) {
    size_t mask;
    size_t index;
    if ((state->count + 1) * 2 > state->capacity) {
        size_t capacity = state->capacity == 0 ? 16 : state->capacity * 2;
        SerializeMemoSlot *slots = (SerializeMemoSlot *)freya_xrealloc(
            NULL, capacity * sizeof *slots);
        size_t i;
        memset(slots, 0, capacity * sizeof *slots);
        for (i = 0; i < state->capacity; i++) {
            if (state->memo[i].source != NULL) {
                uintptr_t hash = (uintptr_t)state->memo[i].source;
                size_t at;
                hash = (hash ^ (hash >> 30)) *
                       UINT64_C(0xbf58476d1ce4e5b9);
                hash = (hash ^ (hash >> 27)) *
                       UINT64_C(0x94d049bb133111eb);
                at = (size_t)(hash ^ (hash >> 31)) & (capacity - 1);
                while (slots[at].source != NULL) {
                    at = (at + 1) & (capacity - 1);
                }
                slots[at] = state->memo[i];
            }
        }
        free(state->memo);
        state->memo = slots;
        state->capacity = capacity;
    }
    {
        uintptr_t hash = (uintptr_t)source;
        hash = (hash ^ (hash >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
        hash = (hash ^ (hash >> 27)) * UINT64_C(0x94d049bb133111eb);
        mask = state->capacity - 1;
        index = (size_t)(hash ^ (hash >> 31)) & mask;
    }
    while (state->memo[index].source != NULL) {
        if (state->memo[index].source == source) {
            *id_out = state->memo[index].id;
            return 1;
        }
        index = (index + 1) & mask;
    }
    state->count++;
    state->memo[index].source = source;
    state->memo[index].id = state->count;
    *id_out = state->count;
    return 0;
}

typedef struct {
    FreyaValue value;
    Serial *node;
    Serial **dest; /* where the built node lands */
    const FreyaValue *children; /* NULL for an enum payload */
    FreyaValue enum_child;
    size_t child_count;
    size_t next;
    int entered;
} SerializeFrame;

static void serialize_push(SerializeFrame **frames, size_t *count,
                           size_t *capacity, FreyaValue value,
                           Serial **dest) {
    SerializeFrame *frame;
    if (*count == *capacity) {
        *capacity = *capacity == 0 ? 16 : *capacity * 2;
        *frames = (SerializeFrame *)freya_xrealloc(
            *frames, *capacity * sizeof **frames);
    }
    frame = &(*frames)[(*count)++];
    frame->value = value;
    frame->node = NULL;
    frame->dest = dest;
    frame->children = NULL;
    frame->enum_child = freya_value_void();
    frame->child_count = 0;
    frame->next = 0;
    frame->entered = 0;
}

static Serial *serialize_value(SerializeState *state,
                               FreyaValue value) {
    SerializeFrame *frames = NULL;
    size_t count = 0;
    size_t capacity = 0;
    Serial *root = NULL;
    serialize_push(&frames, &count, &capacity, value, &root);
    while (count > 0) {
        SerializeFrame *frame = &frames[count - 1];
        FreyaValue current;
        Serial *node;
        if (frame->entered) {
            if (frame->next < frame->child_count) {
                size_t index = frame->next++;
                FreyaValue child = frame->children != NULL
                                       ? frame->children[index]
                                       : frame->enum_child;
                Serial **dest = &frame->node->items[index];
                serialize_push(&frames, &count, &capacity, child,
                               dest);
                continue;
            }
            count--;
            continue;
        }
        frame->entered = 1;
        current = frame->value;
        /* Every path below allocates exactly one node. */
        state->serial_nodes++;
        if (state->failed) {
            *frame->dest = serial_new(FREYA_TYPE_VOID);
            count--;
            continue;
        }
        switch (current.kind) {
        case FREYA_TYPE_VOID:
        case FREYA_TYPE_INTEGER:
        case FREYA_TYPE_I32:
        case FREYA_TYPE_U32:
        case FREYA_TYPE_CHARACTER:
        case FREYA_TYPE_BOOLEAN:
            node = serial_new(current.kind);
            node->integer_value = current.integer_value;
            *frame->dest = node;
            count--;
            break;
        case FREYA_TYPE_U64:
        case FREYA_TYPE_PTR:
            node = serial_new(current.kind);
            node->uint_value = current.uint_value;
            *frame->dest = node;
            count--;
            break;
        case FREYA_TYPE_FLOAT:
        case FREYA_TYPE_F32:
            node = serial_new(current.kind);
            node->float_value = current.float_value;
            *frame->dest = node;
            count--;
            break;
        case FREYA_TYPE_RANGE:
            node = serial_new(current.kind);
            node->integer_value = current.range_start;
            node->uint_value = (uint64_t)current.range_end;
            node->variant = (size_t)current.range_inclusive;
            *frame->dest = node;
            count--;
            break;
        case FREYA_TYPE_STRING:
            node = serial_new(current.kind);
            node->length = current.string->length;
            node->bytes =
                (char *)freya_xrealloc(NULL, node->length + 1);
            memcpy(node->bytes, current.string->data,
                   node->length + 1);
            *frame->dest = node;
            count--;
            break;
        case FREYA_TYPE_STRUCT:
            node = serial_new(current.kind);
            node->decl = current.struct_decl;
            node->length = current.struct_decl->fields.count;
            node->items = (Serial **)freya_xrealloc(
                NULL, (node->length == 0 ? 1 : node->length) *
                          sizeof *node->items);
            frame->node = node;
            *frame->dest = node;
            frame->children = current.struct_fields;
            frame->child_count = node->length;
            break;
        case FREYA_TYPE_TUPLE:
            node = serial_new(current.kind);
            node->length = current.tuple_length;
            node->items = (Serial **)freya_xrealloc(
                NULL, (node->length == 0 ? 1 : node->length) *
                          sizeof *node->items);
            frame->node = node;
            *frame->dest = node;
            frame->children = current.tuple_fields;
            frame->child_count = node->length;
            break;
        case FREYA_TYPE_ENUM:
            node = serial_new(current.kind);
            node->decl = current.enum_decl;
            node->variant = current.enum_variant;
            node->length = 1;
            node->items =
                (Serial **)freya_xrealloc(NULL, sizeof *node->items);
            frame->node = node;
            *frame->dest = node;
            frame->enum_child =
                freya_value_enum_payload_borrowed(&current);
            frame->child_count = 1;
            break;
        case FREYA_TYPE_CHANNEL: {
            ChannelState *channel = (ChannelState *)freya_value_as_ptr(
                current.array->items[0]);
            node = serial_new(current.kind);
            channel_retain(channel);
            node->native = channel;
            *frame->dest = node;
            count--;
            break;
        }
        case FREYA_TYPE_JOIN_HANDLE: {
            JoinState *join = (JoinState *)freya_value_as_ptr(
                current.array->items[0]);
            node = serial_new(current.kind);
            join_retain(join);
            node->native = join;
            *frame->dest = node;
            count--;
            break;
        }
        case FREYA_TYPE_ARRAY:
        case FREYA_TYPE_FUNCTION:
        case FREYA_TYPE_CELL:
        case FREYA_TYPE_REFERENCE:
        case FREYA_TYPE_MAP:
        case FREYA_TYPE_SET:
        case FREYA_TYPE_DYNAMIC: {
            /* Memoize by heap address so sharing and cycles
               inside the copied graph survive the crossing. */
            size_t id;
            if (serialize_memo_enter(state, current.array, &id)) {
                node = serial_new(FREYA_TYPE_ERROR);
                node->id = id;
                node->integer_value = (int64_t)current.kind;
                node->is_shared = freya_value_is_shared(&current);
                *frame->dest = node;
                count--;
                break;
            }
            node = serial_new(current.kind);
            node->is_shared = freya_value_is_shared(&current);
            node->id = id;
            frame->node = node;
            *frame->dest = node;
            if (current.kind == FREYA_TYPE_MAP ||
                current.kind == FREYA_TYPE_SET) {
                /* A collection crosses as its live entries alone
                   (interleaved pairs for a map, elements for a
                   set); the bucket region is derived state the
                   receiving side rebuilds by inserting, so the
                   backing layout never crosses the thread
                   boundary. */
                size_t stride =
                    current.kind == FREYA_TYPE_MAP ? 2 : 1;
                node->length =
                    freya_vm_map_count(&current) * stride;
                node->items = (Serial **)freya_xrealloc(
                    NULL, (node->length == 0 ? 1 : node->length) *
                              sizeof *node->items);
                frame->children = freya_vm_map_entries(&current);
                frame->child_count = node->length;
                break;
            }
            node->length = current.array->length;
            if (current.kind == FREYA_TYPE_ARRAY &&
                node->length > 0 && !node->is_shared) {
                /* Flat fast path: one scalar kind throughout
                   crosses as a single buffer of 64-bit slots. */
                FreyaTypeKind flat;
                if (flat_array_kind(current.array, &flat)) {
                    uint64_t *slots = (uint64_t *)freya_xrealloc(
                        NULL, node->length * sizeof *slots);
                    size_t k;
                    for (k = 0; k < node->length; k++) {
                        FreyaValue item = current.array->items[k];
                        if (flat == FREYA_TYPE_FLOAT ||
                            flat == FREYA_TYPE_F32) {
                            memcpy(&slots[k], &item.float_value,
                                   sizeof slots[k]);
                        } else if (flat == FREYA_TYPE_U64) {
                            slots[k] = item.uint_value;
                        } else if (flat == FREYA_TYPE_BOOLEAN) {
                            slots[k] = (uint64_t)item.boolean_value;
                        } else {
                            slots[k] = (uint64_t)item.integer_value;
                        }
                    }
                    node->flat_kind = (int)flat;
                    node->bytes = (char *)slots;
                    count--;
                    break;
                }
            }
            node->items = (Serial **)freya_xrealloc(
                NULL, (node->length == 0 ? 1 : node->length) *
                          sizeof *node->items);
            frame->children = current.array->items;
            frame->child_count = node->length;
            break;
        }
        default:
            state->failed = 1;
            snprintf(state->message, sizeof state->message,
                     "a %s value cannot be sent between threads; send "
                     "data, strings, closures, or channels instead",
                     current.kind == FREYA_TYPE_FUTURE ? "Future"
                     : current.kind == FREYA_TYPE_TASK ? "Task"
                     : current.kind == FREYA_TYPE_CALLBACK
                         ? "Callback"
                         : "iterator");
            *frame->dest = serial_new(FREYA_TYPE_VOID);
            count--;
            break;
        }
    }
    free(frames);
    return root;
}

typedef struct {
    FreyaValue *values;
    size_t count;
    size_t capacity;
} MaterializeState;

/* Registers a materialized array-like value under its node id
   before its contents fill, so a cycle back to it resolves to
   the same object. */
static void materialize_register(MaterializeState *state,
                                 const Serial *node,
                                 FreyaValue value) {
    if (node->id > state->count) {
        if (node->id > state->capacity) {
            size_t capacity = state->capacity == 0
                                  ? 16
                                  : state->capacity;
            size_t i;
            while (capacity < node->id) {
                capacity *= 2;
            }
            state->values = (FreyaValue *)freya_xrealloc(
                state->values, capacity * sizeof *state->values);
            for (i = state->capacity; i < capacity; i++) {
                state->values[i] = freya_value_void();
            }
            state->capacity = capacity;
        }
        state->count = node->id;
    }
    state->values[node->id - 1] = freya_value_retain(value);
}

/* One materialization frame. value is the container under
   construction (for an enum, the retained payload until the
   enum builds from it; for a map, the map itself), key and
   entry hold a map entry's halves between their walks, and
   the destination is named by parent frame index and kind,
   never by pointer, because growing the worklist may move
   it: MATERIALIZE_SLOT is a field or item slot in the
   parent container, MATERIALIZE_KEY the parent map key (or
   enum payload) slot, MATERIALIZE_ENTRY the parent map
   entry slot, and MATERIALIZE_ROOT the root result. */
typedef struct {
    const Serial *node;
    FreyaValue value;
    FreyaValue key;
    FreyaValue entry;
    size_t next;
    size_t dest_frame;
    size_t dest_slot;
    int dest_kind;
    int stage; /* map/set entry half being walked */
    int entered;
} MaterializeFrame;

enum {
    MATERIALIZE_ROOT = 0,
    MATERIALIZE_SLOT,
    MATERIALIZE_KEY,
    MATERIALIZE_ENTRY
};

typedef struct {
    MaterializeFrame *frames;
    size_t count;
    size_t capacity;
} MaterializeWalk;

static void materialize_push(MaterializeWalk *walk,
                             const Serial *node, size_t dest_frame,
                             size_t dest_slot, int dest_kind) {
    MaterializeFrame *frame;
    if (walk->count == walk->capacity) {
        walk->capacity = walk->capacity == 0 ? 16 : walk->capacity * 2;
        walk->frames = (MaterializeFrame *)freya_xrealloc(
            walk->frames, walk->capacity * sizeof *walk->frames);
    }
    frame = &walk->frames[walk->count++];
    frame->node = node;
    frame->value = freya_value_void();
    frame->key = freya_value_void();
    frame->entry = freya_value_void();
    frame->next = 0;
    frame->dest_frame = dest_frame;
    frame->dest_slot = dest_slot;
    frame->dest_kind = dest_kind;
    frame->stage = 0;
    frame->entered = 0;
}

static FreyaValue materialize_value(MaterializeState *state,
                                    const Serial *node) {
    MaterializeWalk walk;
    FreyaValue result = freya_value_void();
    memset(&walk, 0, sizeof walk);
    materialize_push(&walk, node, SIZE_MAX, 0, MATERIALIZE_ROOT);
    while (walk.count > 0) {
        size_t index = walk.count - 1;
        MaterializeFrame *frame = &walk.frames[index];
        const Serial *current = frame->node;
        FreyaValue value;
        if (!frame->entered) {
            frame->entered = 1;
            switch (current->kind) {
            case FREYA_TYPE_ERROR: {
                /* Back-reference to an array-like node already
                   built. */
                FreyaValue shared = state->values[current->id - 1];
                shared.kind = (FreyaTypeKind)current->integer_value;
                shared.value_aux =
                    current->is_shared ? FREYA_VALUE_SHARED : 0;
                frame->value = freya_value_retain(shared);
                break;
            }
            case FREYA_TYPE_STRING:
                frame->value =
                    freya_value_string(current->bytes, current->length);
                break;
            case FREYA_TYPE_STRUCT:
                frame->value = freya_value_struct(
                    (const FreyaIrStructDecl *)current->decl);
                break;
            case FREYA_TYPE_TUPLE:
                frame->value = freya_value_tuple(current->length);
                break;
            case FREYA_TYPE_ENUM:
                /* The payload walks first; the enum builds
                   from it when the frame completes. */
                materialize_push(&walk, current->items[0], index, 0,
                                 MATERIALIZE_KEY);
                continue;
            case FREYA_TYPE_CHANNEL:
                /* The serialized node held one native reference;
                   the materialized heap value takes it over. */
                frame->value = native_handle_value(
                    FREYA_TYPE_CHANNEL, current->native,
                    FREYA_NATIVE_CHANNEL_TAG);
                break;
            case FREYA_TYPE_JOIN_HANDLE:
                frame->value = native_handle_value(
                    FREYA_TYPE_JOIN_HANDLE, current->native,
                    FREYA_NATIVE_JOIN_TAG);
                break;
            case FREYA_TYPE_MAP:
            case FREYA_TYPE_SET:
                /* Entries crossed alone; insert rebuilds the
                   buckets on this side. Registering first keeps
                   a collection containing itself one object
                   after the crossing. */
                value = current->kind == FREYA_TYPE_MAP
                            ? freya_vm_map_new_sized(current->length / 2)
                            : freya_vm_set_new_sized(current->length);
                if (current->is_shared) {
                    value.value_aux = FREYA_VALUE_SHARED;
                }
                frame->value = value;
                materialize_register(state, current, value);
                break;
            case FREYA_TYPE_ARRAY:
            case FREYA_TYPE_FUNCTION:
            case FREYA_TYPE_CELL:
            case FREYA_TYPE_REFERENCE:
            case FREYA_TYPE_DYNAMIC:
                value = freya_value_heap(current->kind,
                                         current->length);
                if (current->is_shared) {
                    value.value_aux = FREYA_VALUE_SHARED;
                }
                frame->value = value;
                materialize_register(state, current, value);
                if (current->flat_kind != 0) {
                    const uint64_t *slots =
                        (const uint64_t *)current->bytes;
                    size_t i;
                    for (i = 0; i < current->length; i++) {
                        FreyaValue item = freya_value_void();
                        item.kind =
                            (FreyaTypeKind)current->flat_kind;
                        if (item.kind == FREYA_TYPE_FLOAT ||
                            item.kind == FREYA_TYPE_F32) {
                            memcpy(&item.float_value, &slots[i],
                                   sizeof item.float_value);
                        } else if (item.kind == FREYA_TYPE_U64) {
                            item.uint_value = slots[i];
                        } else if (item.kind == FREYA_TYPE_BOOLEAN) {
                            item.boolean_value = (int)slots[i];
                        } else {
                            item.integer_value = (int64_t)slots[i];
                        }
                        value.array->items[i] = item;
                    }
                    frame->next = current->length;
                }
                break;
            case FREYA_TYPE_RANGE:
                frame->value = freya_value_range(
                    current->integer_value,
                    (int64_t)current->uint_value,
                    (int)current->variant);
                break;
            case FREYA_TYPE_FLOAT:
                frame->value = freya_value_float(current->float_value);
                break;
            case FREYA_TYPE_F32:
                frame->value =
                    freya_value_f32((float)current->float_value);
                break;
            case FREYA_TYPE_U64:
                frame->value = freya_value_u64(current->uint_value);
                break;
            case FREYA_TYPE_PTR:
                frame->value = freya_value_ptr(
                    (void *)(uintptr_t)current->uint_value);
                break;
            case FREYA_TYPE_BOOLEAN:
                frame->value =
                    freya_value_boolean((int)current->integer_value);
                break;
            case FREYA_TYPE_VOID:
                frame->value = freya_value_void();
                break;
            default: {
                FreyaValue scalar = freya_value_void();
                scalar.kind = current->kind;
                scalar.integer_value = current->integer_value;
                frame->value = scalar;
                break;
            }
            }
            continue;
        }
        if (current->kind == FREYA_TYPE_STRUCT ||
            current->kind == FREYA_TYPE_TUPLE ||
            current->kind == FREYA_TYPE_ARRAY ||
            current->kind == FREYA_TYPE_FUNCTION ||
            current->kind == FREYA_TYPE_CELL ||
            current->kind == FREYA_TYPE_REFERENCE ||
            current->kind == FREYA_TYPE_DYNAMIC) {
            if (frame->next < current->length) {
                size_t slot = frame->next++;
                materialize_push(&walk, current->items[slot], index,
                                 slot, MATERIALIZE_SLOT);
                continue;
            }
        } else if (current->kind == FREYA_TYPE_MAP ||
                   current->kind == FREYA_TYPE_SET) {
            size_t stride = current->kind == FREYA_TYPE_MAP ? 2 : 1;
            if (frame->stage == 2) {
                /* Both halves walked; insert in serialized
                   order, then start the next entry. */
                if (current->kind == FREYA_TYPE_MAP) {
                    freya_vm_map_insert_owned(&frame->value,
                                              frame->key,
                                              frame->entry);
                } else {
                    freya_vm_set_insert_owned(&frame->value,
                                              frame->key);
                }
                frame->key = freya_value_void();
                frame->entry = freya_value_void();
                frame->next++;
                frame->stage = 0;
                continue;
            }
            if (frame->next * stride < current->length) {
                if (frame->stage == 0) {
                    frame->stage = stride == 2 ? 1 : 2;
                    materialize_push(
                        &walk, current->items[frame->next * stride],
                        index, 0, MATERIALIZE_KEY);
                } else {
                    frame->stage = 2;
                    materialize_push(
                        &walk,
                        current->items[frame->next * stride + 1],
                        index, 0, MATERIALIZE_ENTRY);
                }
                continue;
            }
        }
        /* The frame is complete: build the enum from its
           payload, then land the value in its destination. */
        value = frame->value;
        if (current->kind == FREYA_TYPE_ENUM) {
            value = freya_value_enum(
                (const FreyaIrEnumDecl *)current->decl,
                current->variant, frame->key);
        }
        {
            size_t dest_frame = frame->dest_frame;
            size_t dest_slot = frame->dest_slot;
            int dest_kind = frame->dest_kind;
            walk.count--;
            if (dest_kind == MATERIALIZE_ROOT) {
                result = value;
            } else if (dest_kind == MATERIALIZE_KEY) {
                walk.frames[dest_frame].key = value;
            } else if (dest_kind == MATERIALIZE_ENTRY) {
                walk.frames[dest_frame].entry = value;
            } else if (walk.frames[dest_frame].node->kind ==
                           FREYA_TYPE_STRUCT ||
                       walk.frames[dest_frame].node->kind ==
                           FREYA_TYPE_TUPLE) {
                walk.frames[dest_frame]
                    .value.struct_fields[dest_slot] = value;
            } else {
                walk.frames[dest_frame]
                    .value.array->items[dest_slot] = value;
            }
        }
    }
    free(walk.frames);
    return result;
}

static FreyaValue materialize_root(const Serial *node) {
    MaterializeState state;
    FreyaValue value;
    size_t i;
    memset(&state, 0, sizeof state);
    value = materialize_value(&state, node);
    /* Releasing the registry decrements every array-like
       object in the graph once, and each decrement buffers a
       possible cycle root. Left automatic, collection would
       fire every root-threshold releases and walk the live
       graph reachable from the buffered suffix each time,
       making a deep materialization quadratic. The graph
       is live by construction - the result owns it - so no
       collection here can reclaim any of it; suppress
       automatic collection for the release loop and let the
       buffered roots collect once, at the next ordinary
       trigger. Explicit collection is unaffected. */
    {
        size_t threshold = freya_gc_set_root_threshold(0);
        for (i = 0; i < state.count; i++) {
            freya_value_release(state.values[i]);
        }
        freya_gc_set_root_threshold(threshold);
    }
    free(state.values);
    return value;
}

/* Serializes a borrowed value; on failure records the error on
   the VM and returns NULL. The caller owns the tree. When
   nodes_out is non-NULL it receives the tree node count,
   failed walks included: the nodes were allocated either
   way. */
static Serial *serialize_or_error(FreyaVm *vm, FreyaValue value,
                                  FreyaSpan span,
                                  size_t *nodes_out) {
    SerializeState state;
    Serial *node;
    memset(&state, 0, sizeof state);
    node = serialize_value(&state, value);
    free(state.memo);
    if (nodes_out != NULL) {
        *nodes_out = state.serial_nodes;
    }
    if (state.failed) {
        freya_vm_runtime_error(vm, span,
            FREYA_DIAG_RUNTIME_CONCURRENCY, state.message);
        /* Channel references taken during the failed walk are
           returned with the tree. */
        serial_dispose(node);
        return NULL;
    }
    return node;
}

/* Prepares a borrowed value for a channel. A leaf (scalar,
   string, flat scalar array, channel or join handle) crosses
   with no Serial node; every other value serializes, so
   sharing, cycles, and native references inside a graph are
   preserved exactly as before. On a serialization failure
   records the error on the VM and returns 0. */
static int channel_value_from(FreyaVm *vm, FreyaValue value,
                              FreyaSpan span,
                              ChannelValue *out) {
    memset(out, 0, sizeof *out);
    out->scalar = freya_value_void();
    switch (value.kind) {
    case FREYA_TYPE_VOID:
    case FREYA_TYPE_INTEGER:
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
    case FREYA_TYPE_U64:
    case FREYA_TYPE_F32:
    case FREYA_TYPE_CHARACTER:
    case FREYA_TYPE_BOOLEAN:
    case FREYA_TYPE_RANGE:
    case FREYA_TYPE_PTR:
        /* No heap reference: the inline copy is the whole
           transfer. Range carries all three words in the
           value; ptr is the raw address, as in the tree. */
        out->kind = CHANNEL_VALUE_SCALAR;
        out->scalar = value;
        return 1;
    case FREYA_TYPE_STRING: {
        /* One transit block, filled at send: the receiver
           adopts it as its string object, so the bytes are
           allocated and copied once, not once into a tree
           and again into the receiver heap. The sender
           string is untouched, immortal literals included. */
        size_t capacity =
            freya_value_string_capacity_for(value.string->length);
        FreyaString *block = (FreyaString *)freya_xrealloc(
            NULL, sizeof *block + capacity + 1);
        block->refcount = 1;
        block->length = value.string->length;
        block->capacity = capacity;
        block->hash = value.string->hash;
        memcpy(block->data, value.string->data,
               value.string->length + 1);
        out->kind = CHANNEL_VALUE_STRING;
        out->block = block;
        return 1;
    }
    case FREYA_TYPE_ARRAY: {
        FreyaTypeKind flat;
        if (!freya_value_is_shared(&value) &&
            flat_array_kind(value.array, &flat)) {
            /* One transit block with the element slots copied
               at send. The elements are scalars, so the copy
               is the whole deep copy: receiver mutation of
               the adopted array cannot reach the sender
               array, and no element identity exists to
               preserve. Slots past length stay unspecified,
               as in every array object. */
            size_t capacity = freya_value_array_capacity_for(
                value.array->length);
            FreyaArray *block = (FreyaArray *)freya_xrealloc(
                NULL, sizeof *block +
                          capacity * sizeof(FreyaValue));
            block->refcount = 1;
            block->length = value.array->length;
            block->gc_trial = 0;
            block->gc_color = FREYA_GC_BLACK;
            block->gc_buffered = 0;
            block->capacity = capacity;
            memcpy(block->items, value.array->items,
                   value.array->length * sizeof(FreyaValue));
            out->kind = CHANNEL_VALUE_FLAT_ARRAY;
            out->block = block;
            return 1;
        }
        break;
    }
    case FREYA_TYPE_CHANNEL: {
        ChannelState *channel = (ChannelState *)freya_value_as_ptr(
            value.array->items[0]);
        channel_retain(channel);
        out->kind = CHANNEL_VALUE_NATIVE;
        out->scalar.kind = value.kind;
        out->native = channel;
        return 1;
    }
    case FREYA_TYPE_JOIN_HANDLE: {
        JoinState *join = (JoinState *)freya_value_as_ptr(
            value.array->items[0]);
        join_retain(join);
        out->kind = CHANNEL_VALUE_NATIVE;
        out->scalar.kind = value.kind;
        out->native = join;
        return 1;
    }
    default:
        break;
    }
    {
        size_t nodes = 0;
        out->node = serialize_or_error(vm, value, span, &nodes);
        if (vm->stats != NULL) {
            vm->stats->channel_serial_nodes += nodes;
        }
        if (out->node == NULL) {
            return 0;
        }
        out->kind = CHANNEL_VALUE_SERIAL;
        return 1;
    }
}

/* Drops a channel value that will never be received: a
   scalar owns nothing, a transit block is plain malloc
   memory in no heap, a native leaf returns its reference,
   and a tree returns every reference it captured. Clears
   the value to EMPTY either way. */
static void channel_value_dispose(ChannelValue *value) {
    switch (value->kind) {
    case CHANNEL_VALUE_STRING:
    case CHANNEL_VALUE_FLAT_ARRAY:
        free(value->block);
        break;
    case CHANNEL_VALUE_NATIVE:
        if (value->scalar.kind == FREYA_TYPE_CHANNEL) {
            channel_release((ChannelState *)value->native);
        } else {
            join_release((JoinState *)value->native);
        }
        break;
    case CHANNEL_VALUE_SERIAL:
        serial_dispose(value->node);
        break;
    default:
        break;
    }
    channel_value_clear(value);
}

/* Materializes a received channel value in this heap and
   releases the transit form. A transit block is adopted as
   this heap's object, charged here exactly as a fresh
   allocation of its capacity; a native leaf's reference
   moves into the handle value built around it. */
static FreyaValue channel_value_materialize(ChannelValue *value) {
    FreyaValue result;
    switch (value->kind) {
    case CHANNEL_VALUE_SCALAR:
        result = value->scalar;
        break;
    case CHANNEL_VALUE_STRING:
        result = freya_value_string_adopt(
            (FreyaString *)value->block);
        break;
    case CHANNEL_VALUE_FLAT_ARRAY:
        result = freya_value_array_adopt(
            (FreyaArray *)value->block, FREYA_TYPE_ARRAY);
        break;
    case CHANNEL_VALUE_NATIVE:
        result = native_handle_value(
            value->scalar.kind, value->native,
            value->scalar.kind == FREYA_TYPE_CHANNEL
                ? FREYA_NATIVE_CHANNEL_TAG
                : FREYA_NATIVE_JOIN_TAG);
        break;
    default:
        result = materialize_root(value->node);
        serial_clear_native(value->node);
        serial_free(value->node);
        break;
    }
    channel_value_clear(value);
    return result;
}

static FreyaValue channel_new_internal(int64_t capacity) {
    ChannelState *channel;
    channel = (ChannelState *)freya_xrealloc(NULL, sizeof *channel);
    memset(channel, 0, sizeof *channel);
    freya_mutex_init(&channel->mutex);
    freya_cond_init(&channel->not_empty);
    freya_cond_init(&channel->not_full);
    channel->capacity = capacity;
    channel->refcount = 1;
    return native_handle_value(FREYA_TYPE_CHANNEL, channel,
                               FREYA_NATIVE_CHANNEL_TAG);
}

FreyaValue freya_vm_channel_new(FreyaVm *vm, int64_t capacity,
                                FreyaSpan span) {
    if (capacity < 0) {
        freya_vm_runtime_error(vm, span,
                               FREYA_DIAG_RUNTIME_CONCURRENCY,
                               "channel capacity is negative");
        return freya_value_void();
    }
    return channel_new_internal(capacity);
}

FreyaValue freya_vm_channel_unbounded(void) {
    return channel_new_internal(-1);
}

static ChannelState *channel_of(FreyaValue channel) {
    return (ChannelState *)freya_value_as_ptr(channel.array->items[0]);
}

void *freya_vm_channel_identity(FreyaValue channel) {
    return (void *)channel_of(channel);
}

/* Wakes the VMs waiting on this channel: each registered
   reactor through uv_async, plus blocking selects parked
   on the process-wide condition (a select outside block_on_task
   has no loop). Async loops without interest on this
   channel are not woken. The locked form runs with the
   channel mutex held, where the interest list is stable;
   the plain form takes the mutex first. */
static void channel_signal_locked(ChannelState *state) {
    size_t i;
    for (i = 0; i < state->reactor_count; i++) {
        freya_vm_reactor_wake(state->reactors[i].reactor);
    }
    /* The process-wide broadcast exists for one waiter: a
       blocking select, which parks on the condition instead
       of a loop. A blocking select registers select interest
       on every case channel before it waits and removes it
       only after it stops, so a state change that could
       ready it always finds interest on this channel. With
       no select interest here, no blocking select can be
       waiting on this change and the broadcast is skipped;
       an async select still wakes through its reactor
       above. */
    if (state->select_recv_interest > 0 ||
        state->select_send_interest > 0) {
        freya_vm_reactor_signal();
    }
}

static void channel_signal(ChannelState *state) {
    freya_mutex_lock(&state->mutex);
    channel_signal_locked(state);
    freya_mutex_unlock(&state->mutex);
}

void freya_vm_channel_interest_add(void *channel,
                                   FreyaReactor *reactor) {
    ChannelState *state = (ChannelState *)channel;
    size_t i;
    if (reactor == NULL) {
        return;
    }
    freya_mutex_lock(&state->mutex);
    for (i = 0; i < state->reactor_count; i++) {
        if (state->reactors[i].reactor == reactor) {
            state->reactors[i].count++;
            freya_mutex_unlock(&state->mutex);
            return;
        }
    }
    if (state->reactor_count == state->reactor_capacity) {
        state->reactor_capacity =
            state->reactor_capacity == 0
                ? 4
                : state->reactor_capacity * 2;
        state->reactors = freya_xrealloc(
            state->reactors,
            state->reactor_capacity * sizeof *state->reactors);
    }
    freya_vm_reactor_retain(reactor);
    state->reactors[state->reactor_count].reactor = reactor;
    state->reactors[state->reactor_count].count = 1;
    state->reactor_count++;
    freya_mutex_unlock(&state->mutex);
}

void freya_vm_channel_interest_remove(void *channel,
                                      FreyaReactor *reactor) {
    ChannelState *state = (ChannelState *)channel;
    size_t i;
    int release = 0;
    if (reactor == NULL) {
        return;
    }
    freya_mutex_lock(&state->mutex);
    for (i = 0; i < state->reactor_count; i++) {
        if (state->reactors[i].reactor == reactor) {
            if (--state->reactors[i].count == 0) {
                state->reactors[i] =
                    state->reactors[--state->reactor_count];
                release = 1;
            }
            break;
        }
    }
    freya_mutex_unlock(&state->mutex);
    /* Release only when the last waiter of this reactor
       left: a remove without a matching add must not
       underflow the count or the reactor reference. */
    if (release) {
        freya_vm_reactor_release(reactor);
    }
}

/* The helpers below run with the channel mutex held. Every
   state change also signals the channel after the mutex is
   released (or, for a waiter about to sleep on the channel,
   before sleeping), so the async loops and selects waiting
   on it recheck readiness instead of polling. */

static int channel_has_space(const ChannelState *state) {
    return state->capacity < 0 ||
           (state->capacity > 0 &&
            (int64_t)state->count < state->capacity);
}

/* A rendezvous send may hand off through the queue only to a
   blocking receiver already committed to waiting in recv,
   and only in FIFO order behind older pending sends. An
   async receiver does not ready the handoff: the send parks
   as a pending send until the receiver takes it, so a
   rendezvous send completes only when a receiver takes the
   value, in that observable order. That path costs the
   same primitive polls as sender-first (begin, take, and
   the two receiver polls per transfer), so there is no
   suspend to remove without weakening the ordering. */
static int channel_rendezvous_ready(const ChannelState *state) {
    return state->capacity == 0 && state->recv_waiters > 0 &&
           state->pending_head == NULL;
}

static void channel_enqueue(ChannelState *state,
                            ChannelValue value) {
    if (state->count == state->queue_capacity) {
        size_t grown = state->queue_capacity == 0
                           ? 16
                           : state->queue_capacity * 2;
        ChannelValue *queue = (ChannelValue *)freya_xrealloc(
            NULL, grown * sizeof *queue);
        size_t i;
        for (i = 0; i < state->count; i++) {
            queue[i] = state->queue[(state->head + i) %
                                    state->queue_capacity];
        }
        free(state->queue);
        state->queue = queue;
        state->queue_capacity = grown;
        state->head = 0;
    }
    state->queue[(state->head + state->count) %
                 state->queue_capacity] = value;
    state->count++;
    freya_cond_signal(&state->not_empty);
}

static void pending_push(ChannelState *state, PendingSend *pending) {
    pending->next = NULL;
    if (state->pending_tail != NULL) {
        state->pending_tail->next = pending;
    } else {
        state->pending_head = pending;
    }
    state->pending_tail = pending;
}

static void pending_remove(ChannelState *state,
                           PendingSend *pending) {
    PendingSend **link = &state->pending_head;
    while (*link != NULL && *link != pending) {
        link = &(*link)->next;
    }
    if (*link == pending) {
        *link = pending->next;
        if (state->pending_tail == pending) {
            state->pending_tail = NULL;
            {
                PendingSend *at = state->pending_head;
                while (at != NULL) {
                    if (at->next == NULL) {
                        state->pending_tail = at;
                    }
                    at = at->next;
                }
            }
        }
    }
    pending->next = NULL;
}

/* Promotes pending sends into freed queue space, oldest
   first. A promoted send has landed: its sender reports true
   even if the channel closes before the value is received,
   exactly like a queued bounded send. */
static void channel_promote_pending(ChannelState *state) {
    int promoted = 0;
    while (state->pending_head != NULL &&
           channel_has_space(state)) {
        PendingSend *pending = state->pending_head;
        pending_remove(state, pending);
        channel_enqueue(state, pending->value);
        channel_value_clear(&pending->value);
        pending->taken = 1;
        promoted = 1;
    }
    if (promoted) {
        freya_cond_broadcast(&state->not_full);
    }
}

/* Takes the oldest value: queued first, then the oldest
   pending send (the rendezvous handoff). Returns 1 with the
   value in value_out, 0 when nothing is available;
   closed_out reports the closed flag either way. */
static int channel_pop_locked(ChannelState *state,
                              ChannelValue *value_out,
                              int *closed_out) {
    int found = 0;
    if (state->count > 0) {
        *value_out = state->queue[state->head];
        found = 1;
        state->head = (state->head + 1) % state->queue_capacity;
        state->count--;
        channel_promote_pending(state);
        freya_cond_signal(&state->not_full);
    } else if (state->pending_head != NULL) {
        PendingSend *pending = state->pending_head;
        pending_remove(state, pending);
        *value_out = pending->value;
        channel_value_clear(&pending->value);
        pending->taken = 1;
        found = 1;
        freya_cond_broadcast(&state->not_full);
    }
    *closed_out = state->closed;
    return found;
}

int freya_vm_channel_send(FreyaVm *vm, FreyaValue channel,
                          FreyaValue value, FreyaSpan span) {
    ChannelState *state = channel_of(channel);
    ChannelValue carried;
    if (!channel_value_from(vm, value, span, &carried)) {
        return 0;
    }
    freya_mutex_lock(&state->mutex);
    for (;;) {
        if (state->closed) {
            freya_mutex_unlock(&state->mutex);
            channel_value_dispose(&carried);
            return 0;
        }
        if (channel_has_space(state) ||
            channel_rendezvous_ready(state)) {
            channel_enqueue(state, carried);
            freya_mutex_unlock(&state->mutex);
            channel_signal(state);
            return 1;
        }
        if (state->capacity == 0) {
            /* Rendezvous: wait as a pending send until a
               receiver takes the value or the channel closes. */
            PendingSend pending;
            memset(&pending, 0, sizeof pending);
            pending.value = carried;
            pending.channel = state;
            pending_push(state, &pending);
            channel_signal_locked(state);
            while (!pending.taken && !pending.failed) {
                freya_cond_wait(&state->not_full, &state->mutex);
            }
            freya_mutex_unlock(&state->mutex);
            channel_signal(state);
            if (pending.taken) {
                return 1;
            }
            channel_value_dispose(&carried);
            return 0;
        }
        state->send_waiters++;
        freya_cond_wait(&state->not_full, &state->mutex);
        state->send_waiters--;
    }
}

/* Begins an async/select send: 1 landed, 0 pending (the
   pending handle is stored in pending_out), -1 closed or a
   serialization error (vm->failed distinguishes them). The
   value is prepared once, here, so a pending send retries
   with the same transit value instead of re-copying. */
static int channel_send_begin(FreyaVm *vm, FreyaValue channel,
                              FreyaValue value, FreyaSpan span,
                              void **pending_out, int eager) {
    ChannelState *state = channel_of(channel);
    ChannelValue carried;
    *pending_out = NULL;
    if (!channel_value_from(vm, value, span, &carried)) {
        return -1;
    }
    freya_mutex_lock(&state->mutex);
    if (eager && (state->pending_head != NULL ||
                  state->send_waiters > 0 ||
                  state->select_send_interest > 0)) {
        /* An earlier sender owns the next slot or handoff:
           do not begin ahead of it. The caller suspends and
           the scheduler begins this send in order. */
        freya_mutex_unlock(&state->mutex);
        channel_value_dispose(&carried);
        return -2;
    }
    if (state->closed) {
        freya_mutex_unlock(&state->mutex);
        channel_value_dispose(&carried);
        return -1;
    }
    if (channel_has_space(state) ||
        channel_rendezvous_ready(state)) {
        channel_enqueue(state, carried);
        freya_mutex_unlock(&state->mutex);
        channel_signal(state);
        return 1;
    }
    {
        PendingSend *pending =
            (PendingSend *)freya_xrealloc(NULL, sizeof *pending);
        memset(pending, 0, sizeof *pending);
        pending->value = carried;
        pending->channel = state;
        pending->heap = 1;
        pending_push(state, pending);
        *pending_out = pending;
    }
    freya_mutex_unlock(&state->mutex);
    channel_signal(state);
    return 0;
}

int freya_vm_channel_send_begin(FreyaVm *vm, FreyaValue channel,
                                FreyaValue value, FreyaSpan span,
                                void **pending_out) {
    return channel_send_begin(vm, channel, value, span,
                              pending_out, 0);
}

int freya_vm_channel_send_begin_eager(FreyaVm *vm,
                                      FreyaValue channel,
                                      FreyaValue value,
                                      FreyaSpan span,
                                      void **pending_out) {
    return channel_send_begin(vm, channel, value, span,
                              pending_out, 1);
}

/* Polls a pending send: 1 taken, 0 still waiting, -1 the
   channel closed first. A resolved poll frees the handle. */
int freya_vm_channel_send_poll(void *pending_handle) {
    PendingSend *pending = (PendingSend *)pending_handle;
    ChannelState *state = pending->channel;
    int result;
    freya_mutex_lock(&state->mutex);
    if (pending->taken) {
        result = 1;
    } else if (pending->failed) {
        result = -1;
    } else {
        result = 0;
    }
    freya_mutex_unlock(&state->mutex);
    if (result == 1) {
        free(pending);
    } else if (result == -1) {
        channel_value_dispose(&pending->value);
        free(pending);
    }
    return result;
}

/* Cancels a pending send that has not landed: unlinks it and
   drops the value, so a later receiver never sees it. A send
   that already landed reports 1; one the close already failed
   reports -1. Frees the handle either way. */
int freya_vm_channel_send_cancel(void *pending_handle) {
    PendingSend *pending = (PendingSend *)pending_handle;
    ChannelState *state = pending->channel;
    int result;
    freya_mutex_lock(&state->mutex);
    if (pending->taken) {
        result = 1;
    } else if (pending->failed) {
        result = -1;
    } else {
        pending_remove(state, pending);
        result = 0;
    }
    freya_mutex_unlock(&state->mutex);
    if (result != 1) {
        channel_value_dispose(&pending->value);
    }
    free(pending);
    channel_signal(state);
    return result;
}

FreyaValue freya_vm_channel_recv(FreyaVm *vm, FreyaValue channel,
                                 size_t enum_index, int blocking,
                                 FreyaSpan span) {
    ChannelState *state = channel_of(channel);
    int closed = 0;
    int found = 0;
    ChannelValue carried;
    (void)span;
    freya_mutex_lock(&state->mutex);
    for (;;) {
        found = channel_pop_locked(state, &carried, &closed);
        if (found || closed || !blocking) {
            break;
        }
        state->recv_waiters++;
        channel_signal_locked(state);
        freya_cond_wait(&state->not_empty, &state->mutex);
        state->recv_waiters--;
    }
    freya_mutex_unlock(&state->mutex);
    if (found) {
        channel_signal(state);
    }
    if (!found) {
        return freya_vm_option_value(vm, enum_index, 0,
                                     freya_value_void());
    }
    {
        FreyaValue value = channel_value_materialize(&carried);
        return freya_vm_option_value(vm, enum_index, 1, value);
    }
}

static int channel_try_recv(FreyaVm *vm, FreyaValue channel,
                            FreyaValue *out, int *closed,
                            int eager) {
    ChannelState *state = channel_of(channel);
    ChannelValue carried;
    int found;
    freya_mutex_lock(&state->mutex);
    if (eager && (state->recv_waiters > 0 ||
                  state->async_recv_waiters > 0 ||
                  state->select_recv_interest > 0)) {
        /* An earlier receiver owns the next value: report
           not ready without touching the queue, and without
           reporting closed, so the caller suspends and the
           scheduler serves the waiters in order. */
        freya_mutex_unlock(&state->mutex);
        *closed = 0;
        return 0;
    }
    found = channel_pop_locked(state, &carried, closed);
    freya_mutex_unlock(&state->mutex);
    (void)vm;
    if (!found) {
        return 0;
    }
    channel_signal(state);
    *out = channel_value_materialize(&carried);
    return 1;
}

int freya_vm_channel_try_recv_value(FreyaVm *vm,
                                    FreyaValue channel,
                                    FreyaValue *out,
                                    int *closed) {
    return channel_try_recv(vm, channel, out, closed, 0);
}

int freya_vm_channel_try_recv_eager(FreyaVm *vm,
                                    FreyaValue channel,
                                    FreyaValue *out,
                                    int *closed) {
    return channel_try_recv(vm, channel, out, closed, 1);
}

void freya_vm_channel_close(FreyaValue channel) {
    ChannelState *state = channel_of(channel);
    PendingSend *pending;
    freya_mutex_lock(&state->mutex);
    if (state->closed) {
        freya_mutex_unlock(&state->mutex);
        return;
    }
    state->closed = 1;
    /* Pending sends fail: their send reports false and the
       value is dropped by its owner. Queued values drain. */
    pending = state->pending_head;
    while (pending != NULL) {
        pending->failed = 1;
        pending = pending->next;
    }
    state->pending_head = NULL;
    state->pending_tail = NULL;
    freya_cond_broadcast(&state->not_empty);
    freya_cond_broadcast(&state->not_full);
    freya_mutex_unlock(&state->mutex);
    channel_signal(state);
}

int freya_vm_channel_is_closed(FreyaValue channel) {
    ChannelState *state = channel_of(channel);
    int closed;
    freya_mutex_lock(&state->mutex);
    closed = state->closed;
    freya_mutex_unlock(&state->mutex);
    return closed;
}


/* Select statement runtime. The compiler passes four
   descriptor values per case: kind (FreyaSelectKind), channel
   handle or void, send value or after duration or void, and
   the result Maybe enum index for a receive case. Creation
   evaluates the descriptors into native state: channel handles
   are retained, send values are serialized once, and after
   durations become deadlines. Interest registration tells
   counterpart selects and senders that this select is waiting,
   which is what makes a rendezvous handoff between two selects
   (or a select and an async receiver) commit instead of both
   sides waiting. A closed and drained receive case is excluded
   from the wait set: it never reports None inside a select, so
   a select cannot spin on it. When every case is such a
   receive, the select fails instead of blocking forever. */
typedef struct {
    int64_t kind;
    FreyaValue channel; /* retained handle, or void */
    ChannelValue send_value; /* send value, when owned */
    int send_value_owned;
    int64_t deadline;   /* after: absolute deadline ms */
    size_t enum_index;
} SelectCase;

typedef struct {
    SelectCase *cases;
    size_t count;
    void *pending;        /* committed send awaiting its taker */
    size_t committed;     /* case index of the pending send */
    int interest;         /* interest counts are registered */
    size_t rotation;      /* first case tried, for fairness */
    /* Reactor interest for an async select: the VM reactor
       registered on every case channel, or NULL for a
       blocking select and before the first async poll. */
    FreyaReactor *reactor;
} SelectState;

static _Thread_local size_t select_rotation_counter;

void freya_vm_channel_async_recv_interest(FreyaValue channel,
                                          int delta) {
    ChannelState *state = channel_of(channel);
    freya_mutex_lock(&state->mutex);
    if (delta > 0) {
        state->async_recv_waiters++;
    } else if (state->async_recv_waiters > 0) {
        state->async_recv_waiters--;
    }
    freya_mutex_unlock(&state->mutex);
    channel_signal(state);
}

static void select_interest(SelectState *select, int delta) {
    size_t i;
    if (delta > 0 && select->interest) {
        return;
    }
    if (delta < 0 && !select->interest) {
        return;
    }
    select->interest = delta > 0;
    for (i = 0; i < select->count; i++) {
        SelectCase *one = &select->cases[i];
        ChannelState *state;
        if (one->channel.kind != FREYA_TYPE_CHANNEL) {
            continue;
        }
        state = channel_of(one->channel);
        freya_mutex_lock(&state->mutex);
        if (one->kind == FREYA_SELECT_RECV) {
            if (delta > 0) {
                state->select_recv_interest++;
            } else if (state->select_recv_interest > 0) {
                state->select_recv_interest--;
            }
        } else if (one->kind == FREYA_SELECT_SEND) {
            if (delta > 0) {
                state->select_send_interest++;
            } else if (state->select_send_interest > 0) {
                state->select_send_interest--;
            }
        }
        freya_mutex_unlock(&state->mutex);
        channel_signal(state);
    }
}

/* Registers the VM reactor on every channel of an async
   select, so a counterpart send, receive, or close wakes
   exactly this VM through uv_async. Removal is idempotent
   and runs from select_destroy, so a select abandoned
   pending still unregisters at VM destroy. A blocking
   select never registers: it parks on the condition. */
void freya_vm_select_reactor_interest(FreyaVm *vm, void *handle,
                                      int delta) {
    SelectState *select = (SelectState *)handle;
    size_t i;
    if (delta > 0) {
        if (select->reactor != NULL) {
            return;
        }
        select->reactor = freya_vm_reactor_ensure(vm);
        if (select->reactor == NULL) {
            return;
        }
        for (i = 0; i < select->count; i++) {
            if (select->cases[i].channel.kind ==
                FREYA_TYPE_CHANNEL) {
                freya_vm_channel_interest_add(
                    channel_of(select->cases[i].channel),
                    select->reactor);
            }
        }
    } else if (select->reactor != NULL) {
        for (i = 0; i < select->count; i++) {
            if (select->cases[i].channel.kind ==
                FREYA_TYPE_CHANNEL) {
                freya_vm_channel_interest_remove(
                    channel_of(select->cases[i].channel),
                    select->reactor);
            }
        }
        select->reactor = NULL;
    }
}

void *freya_vm_select_create(FreyaVm *vm, FreyaValue *args,
                             size_t argc, FreyaSpan span) {
    SelectState *select;
    size_t i;
    int failed = 0;
    select = (SelectState *)freya_xrealloc(NULL, sizeof *select);
    memset(select, 0, sizeof *select);
    select->count = argc / 4;
    select->cases = (SelectCase *)freya_xrealloc(
        NULL, (select->count == 0 ? 1 : select->count) *
                  sizeof *select->cases);
    memset(select->cases, 0,
           (select->count == 0 ? 1 : select->count) *
               sizeof *select->cases);
    select->rotation =
        select->count == 0
            ? 0
            : select_rotation_counter++ % select->count;
    for (i = 0; i < select->count; i++) {
        SelectCase *one = &select->cases[i];
        FreyaValue kind = args[i * 4];
        FreyaValue channel = args[i * 4 + 1];
        FreyaValue value = args[i * 4 + 2];
        FreyaValue enum_index = args[i * 4 + 3];
        one->kind = kind.integer_value;
        one->channel = freya_value_void();
        one->enum_index =
            enum_index.integer_value < 0
                ? 0
                : (size_t)enum_index.integer_value;
        if (channel.kind == FREYA_TYPE_CHANNEL) {
            one->channel = freya_value_retain(channel);
        }
        if (!failed && one->kind == FREYA_SELECT_SEND) {
            if (channel_value_from(vm, value, span,
                                   &one->send_value)) {
                one->send_value_owned = 1;
            } else {
                failed = 1;
            }
        }
        if (!failed && one->kind == FREYA_SELECT_AFTER) {
            int64_t now = freya_now_ms();
            if (value.integer_value < 0) {
                freya_vm_runtime_error(
                    vm, span, FREYA_DIAG_RUNTIME_CONCURRENCY,
                    "select after duration is negative");
                failed = 1;
            } else if (value.integer_value > INT64_MAX - now) {
                one->deadline = INT64_MAX;
            } else {
                one->deadline = now + value.integer_value;
            }
        }
        freya_value_release(kind);
        freya_value_release(channel);
        freya_value_release(value);
        freya_value_release(enum_index);
    }
    if (failed) {
        freya_vm_select_destroy(select);
        return NULL;
    }
    select_interest(select, 1);
    return select;
}

void freya_vm_select_destroy(void *handle) {
    SelectState *select = (SelectState *)handle;
    size_t i;
    if (select == NULL) {
        return;
    }
    /* Reactor interest first, while the channel handles it
       registered on are still retained by the cases. The
       VM pointer is not needed: the select stored its
       reactor at registration, which is what lets VM
       destroy unregister a select abandoned pending. */
    freya_vm_select_reactor_interest(NULL, select, -1);
    select_interest(select, -1);
    if (select->pending != NULL) {
        freya_vm_channel_send_cancel(select->pending);
        select->pending = NULL;
        /* The pending send owned the committed case value. */
        select->cases[select->committed].send_value_owned = 0;
    }
    for (i = 0; i < select->count; i++) {
        SelectCase *one = &select->cases[i];
        if (one->send_value_owned) {
            channel_value_dispose(&one->send_value);
        }
        freya_value_release(one->channel);
    }
    free(select->cases);
    free(select);
}

int64_t freya_vm_select_deadline(void *handle) {
    SelectState *select = (SelectState *)handle;
    int64_t nearest = -1;
    size_t i;
    for (i = 0; i < select->count; i++) {
        if (select->cases[i].kind == FREYA_SELECT_AFTER &&
            (nearest < 0 || select->cases[i].deadline < nearest)) {
            nearest = select->cases[i].deadline;
        }
    }
    return nearest;
}

static FreyaValue select_result(size_t chosen, FreyaValue value) {
    FreyaValue result = freya_value_tuple(2);
    result.tuple_fields[0] = freya_value_integer((int64_t)chosen);
    result.tuple_fields[1] = value;
    return result;
}

/* Own interest on one channel in one direction, so a select
   never rendezvous with itself. */
static size_t select_own_interest(SelectState *select,
                                  ChannelState *state,
                                  int64_t kind) {
    size_t total = 0;
    size_t i;
    for (i = 0; i < select->count; i++) {
        SelectCase *one = &select->cases[i];
        if (one->kind == kind &&
            one->channel.kind == FREYA_TYPE_CHANNEL &&
            channel_of(one->channel) == state) {
            total++;
        }
    }
    return total;
}

/* Tries every case once. Returns 1 with the result tuple in
   result_out, 0 when the select must keep waiting, and -1
   with a static error message in error_out. */
int freya_vm_select_try(FreyaVm *vm, void *handle,
                        FreyaValue *result_out,
                        const char **error_out) {
    SelectState *select = (SelectState *)handle;
    size_t k;
    int has_live = 0;
    int has_default = 0;
    size_t default_index = 0;
    int64_t now;
    (void)vm;
    *error_out = NULL;
    if (select->pending != NULL) {
        int sent = freya_vm_channel_send_poll(select->pending);
        if (sent == 0) {
            return 0;
        }
        select->pending = NULL;
        select->cases[select->committed].send_value_owned = 0;
        *result_out = select_result(select->committed,
                                    freya_value_boolean(sent == 1));
        return 1;
    }
    for (k = 0; k < select->count; k++) {
        size_t i = (select->rotation + k) % select->count;
        SelectCase *one = &select->cases[i];
        ChannelState *state;
        if (one->kind == FREYA_SELECT_DEFAULT) {
            has_default = 1;
            default_index = i;
            continue;
        }
        if (one->kind == FREYA_SELECT_AFTER) {
            has_live = 1;
            continue;
        }
        state = channel_of(one->channel);
        if (one->kind == FREYA_SELECT_RECV) {
            ChannelValue carried;
            int closed = 0;
            int found;
            freya_mutex_lock(&state->mutex);
            found = channel_pop_locked(state, &carried,
                                       &closed);
            freya_mutex_unlock(&state->mutex);
            if (found) {
                FreyaValue value =
                    channel_value_materialize(&carried);
                FreyaValue option = freya_vm_option_value(
                    vm, one->enum_index, 1, value);
                channel_signal(state);
                *result_out = select_result(i, option);
                return 1;
            }
            if (!closed) {
                has_live = 1;
            }
            /* Closed and drained: excluded from the wait set. */
        } else if (one->kind == FREYA_SELECT_SEND) {
            int outcome = 0; /* 0 wait, 1 landed, -1 closed,
                                2 pending committed */
            freya_mutex_lock(&state->mutex);
            if (state->closed) {
                outcome = -1;
            } else if (channel_has_space(state) ||
                       channel_rendezvous_ready(state)) {
                channel_enqueue(state, one->send_value);
                one->send_value_owned = 0;
                outcome = 1;
            } else if (state->capacity == 0 &&
                       state->pending_head == NULL &&
                       (state->async_recv_waiters > 0 ||
                        state->select_recv_interest >
                            select_own_interest(
                                select, state,
                                FREYA_SELECT_RECV))) {
                /* A receiver is committed to waiting: hand off
                   as a pending send and wait for the take. */
                PendingSend *pending = (PendingSend *)
                    freya_xrealloc(NULL, sizeof *pending);
                memset(pending, 0, sizeof *pending);
                pending->value = one->send_value;
                one->send_value_owned = 0;
                pending->channel = state;
                pending->heap = 1;
                pending_push(state, pending);
                select->pending = pending;
                select->committed = i;
                outcome = 2;
            }
            freya_mutex_unlock(&state->mutex);
            if (outcome == 1) {
                channel_signal(state);
                *result_out =
                    select_result(i, freya_value_boolean(1));
                return 1;
            }
            if (outcome == -1) {
                *result_out =
                    select_result(i, freya_value_boolean(0));
                return 1;
            }
            if (outcome == 2) {
                channel_signal(state);
                return freya_vm_select_try(vm, handle, result_out,
                                           error_out);
            }
            has_live = 1;
        }
    }
    now = freya_now_ms();
    {
        int found = 0;
        size_t best = 0;
        int64_t best_deadline = 0;
        for (k = 0; k < select->count; k++) {
            SelectCase *one = &select->cases[k];
            if (one->kind == FREYA_SELECT_AFTER &&
                one->deadline <= now &&
                (!found || one->deadline < best_deadline)) {
                found = 1;
                best = k;
                best_deadline = one->deadline;
            }
        }
        if (found) {
            *result_out =
                select_result(best, freya_value_void());
            return 1;
        }
    }
    if (has_default) {
        *result_out =
            select_result(default_index, freya_value_void());
        return 1;
    }
    if (!has_live) {
        *error_out =
            "select has no live cases: every receive channel "
            "is closed and drained";
        return -1;
    }
    return 0;
}

FreyaValue freya_vm_select_blocking(FreyaVm *vm, FreyaValue *args,
                                    size_t argc, FreyaSpan span) {
    SelectState *select =
        (SelectState *)freya_vm_select_create(vm, args, argc, span);
    FreyaValue result = freya_value_void();
    if (select == NULL) {
        return result;
    }
    for (;;) {
        const char *error = NULL;
        uint64_t generation = freya_vm_reactor_generation();
        int tried =
            freya_vm_select_try(vm, select, &result, &error);
        int64_t deadline;
        int64_t wait_ms = -1;
        if (tried == 1) {
            break;
        }
        if (tried < 0) {
            freya_vm_runtime_error(vm, span,
                                   FREYA_DIAG_RUNTIME_CONCURRENCY,
                                   error);
            break;
        }
        deadline = freya_vm_select_deadline(select);
        if (deadline >= 0) {
            int64_t now = freya_now_ms();
            wait_ms = deadline > now ? deadline - now : 0;
        }
        freya_vm_reactor_wait(generation, wait_ms);
    }
    freya_vm_select_destroy(select);
    return result;
}

/* Thread entry: materialize the closure in the worker heap and
   call it through a fresh VM. */
typedef struct {
    JoinState *join;
    Serial *closure;
    FreyaArena *arena;
    const FreyaCompiledProgram *program;
    FILE *out;
    FreyaVmOptions options;
} ThreadJob;

static void *thread_main(void *argument) {
    ThreadJob *job = (ThreadJob *)argument;
    FreyaArena *diag_arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaValue closure = materialize_root(job->closure);
    size_t index = (size_t)closure.array->items[0].integer_value;
    FreyaValue result = freya_value_void();
    int status;
    freya_diag_init(&diags);
    status = freya_vm_call_closure(diag_arena, job->program, &diags,
                                   job->out, job->options, closure,
                                   &result);
    (void)index;
    freya_mutex_lock(&job->join->mutex);
    if (status == 0) {
        SerializeState state;
        memset(&state, 0, sizeof state);
        job->join->result = serialize_value(&state, result);
        free(state.memo);
        if (state.failed) {
            serial_dispose(job->join->result);
            job->join->result = NULL;
            job->join->error = (char *)freya_xrealloc(
                NULL, strlen(state.message) + 1);
            memcpy(job->join->error, state.message,
                   strlen(state.message) + 1);
        }
    } else {
        const char *message = "thread failed";
        if (diags.items.count > 0) {
            FreyaDiag *diag = (FreyaDiag *)freya_vec_get(
                &diags.items, diags.items.count - 1);
            message = diag->message;
        }
        job->join->error =
            (char *)freya_xrealloc(NULL, strlen(message) + 64);
        snprintf(job->join->error, strlen(message) + 64, "%s",
                 message);
        if (status != 1) {
            snprintf(job->join->error, strlen(message) + 64,
                     "thread exited with code %d", status);
        }
    }
    job->join->done = 1;
    freya_cond_broadcast(&job->join->done_cond);
    freya_mutex_unlock(&job->join->mutex);
    freya_value_release(result);
    freya_value_release(closure);
    freya_arena_free(diag_arena);
    /* The closure tree's channel refs moved into the worker
       value; clear before freeing. */
    serial_clear_native(job->closure);
    serial_free(job->closure);
    {
        JoinState *join = job->join;
        free(job);
        join_release(join);
    }
    freya_gc_thread_cleanup();
    freya_runtime_release_pools();
    return NULL;
}

/* String literals are the one heap object shared between thread
   VMs: they live in the compiled program's constant pool, and
   OP_CONST (and the JIT's inline retain) hands every thread the
   same FreyaString. Non-atomic retain/release from two threads
   on that shared count corrupts the heap -- a lost decrement
   frees the literal under the other thread. Immortalizing the
   pool at the first spawn makes every later retain/release a
   no-op, in the interpreter and in JIT code alike; the literals
   then live until process exit, bounded by the program's
   literal bytes. Programs that never spawn keep ordinary counts
   and free their constants with the compiled program. Later
   spawns find the counts already immortal and write nothing, so
   running workers never observe a write.

   Immortalized literals are also entered in a process-wide
   registry that holds them until exit. Without it the
   allocation is unreachable once the compiled program is
   freed -- a deliberate, bounded retention that leak
   checkers (ASan/LSan in CI) correctly report as a leak,
   failing every test that spawns a thread. The registry
   makes the retention explicit and reachable, and its lock
   serializes concurrent first spawns, which otherwise race
   the refcount writes and the registry append. */
#if defined(_WIN32)
static SRWLOCK immortal_lock = SRWLOCK_INIT;
#else
static pthread_mutex_t immortal_lock = PTHREAD_MUTEX_INITIALIZER;
#endif
static FreyaString **immortal_strings;
static size_t immortal_count;
static size_t immortal_capacity;

static void immortal_lock_acquire(void) {
#if defined(_WIN32)
    AcquireSRWLockExclusive(&immortal_lock);
#else
    pthread_mutex_lock(&immortal_lock);
#endif
}

static void immortal_lock_release(void) {
#if defined(_WIN32)
    ReleaseSRWLockExclusive(&immortal_lock);
#else
    pthread_mutex_unlock(&immortal_lock);
#endif
}

static void immortalize_program_constants(
    const FreyaCompiledProgram *program) {
    size_t i;
    size_t j;
    immortal_lock_acquire();
    for (i = 0; i < program->function_count; i++) {
        const FreyaChunk *chunk = &program->functions[i].chunk;
        for (j = 0; j < chunk->constant_count; j++) {
            FreyaValue constant = chunk->constants[j];
            if (constant.kind == FREYA_TYPE_STRING &&
                constant.string->refcount <
                    FREYA_REFCOUNT_IMMORTAL) {
                constant.string->refcount =
                    FREYA_REFCOUNT_IMMORTAL;
                if (immortal_count == immortal_capacity) {
                    immortal_capacity =
                        immortal_capacity == 0
                            ? 256
                            : immortal_capacity * 2;
                    immortal_strings = (FreyaString **)
                        freya_xrealloc(
                            immortal_strings,
                            immortal_capacity *
                                sizeof *immortal_strings);
                }
                immortal_strings[immortal_count++] =
                    constant.string;
            }
        }
    }
    immortal_lock_release();
}

FreyaValue freya_vm_thread_spawn(FreyaVm *vm, FreyaValue closure,
                                 FreyaSpan span) {
    JoinState *join;
    ThreadJob *job;
    Serial *serialized;
    if (!freya_vm_has_capability(vm, FREYA_CAP_THREAD, span,
                                 "thread_spawn")) {
        return freya_value_void();
    }
    if (closure.kind != FREYA_TYPE_FUNCTION) {
        freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_ASSERTION,
                               "thread_spawn expects a closure");
        return freya_value_void();
    }
    serialized = serialize_or_error(vm, closure, span, NULL);
    if (serialized == NULL) {
        return freya_value_void();
    }
    join = (JoinState *)freya_xrealloc(NULL, sizeof *join);
    memset(join, 0, sizeof *join);
    freya_mutex_init(&join->mutex);
    freya_cond_init(&join->done_cond);
    join->refcount = 2; /* handle value plus the worker job */
    job = (ThreadJob *)freya_xrealloc(NULL, sizeof *job);
    job->join = join;
    job->closure = serialized;
    job->arena = vm->arena;
    job->program = vm->program;
    job->out = vm->out;
    job->options = vm->options;
    immortalize_program_constants(vm->program);
    /* The worker gets a fresh instruction budget of the same
       size; memory cap applies per thread. */
    if (!freya_thread_start(&join->thread, thread_main, job)) {
        freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_CONCURRENCY,
                               "could not start an OS thread");
        join->refcount = 1;
        join_release(join);
        serial_dispose(serialized);
        free(job);
        return freya_value_void();
    }
    join->started = 1;
    return native_handle_value(FREYA_TYPE_JOIN_HANDLE, join,
                               FREYA_NATIVE_JOIN_TAG);
}

FreyaValue freya_vm_join_handle_join(FreyaVm *vm, FreyaValue handle,
                                     size_t enum_index,
                                     FreyaSpan span) {
    JoinState *join =
        (JoinState *)freya_value_as_ptr(handle.array->items[0]);
    FreyaValue result;
    (void)span;
    freya_mutex_lock(&join->mutex);
    while (!join->done) {
        freya_cond_wait(&join->done_cond, &join->mutex);
    }
    if (join->joined) {
        freya_mutex_unlock(&join->mutex);
        return freya_value_enum(
            vm->program->enums[enum_index], 1,
            freya_value_string("join handle was already joined", 30));
    }
    join->joined = 1;
    freya_mutex_unlock(&join->mutex);
    freya_thread_join(join->thread);
    if (join->error != NULL) {
        result = freya_value_enum(
            vm->program->enums[enum_index], 1,
            freya_value_string(join->error, strlen(join->error)));
    } else {
        FreyaValue value = materialize_root(join->result);
        result =
            freya_value_enum(vm->program->enums[enum_index], 0, value);
        serial_clear_native(join->result);
        serial_free(join->result);
        join->result = NULL;
    }
    return result;
}
