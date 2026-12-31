#ifndef FREYA_CHECKER_OWNERSHIP_INTERNAL_H
#define FREYA_CHECKER_OWNERSHIP_INTERNAL_H

#include "checker/internal.h"

/* Shared state of the explicit task ownership pass, split
   by responsibility:
     checker_ownership.c       entry points, parameters,
                               and the entry state
     checker_ownership_expr.c  expressions and method calls
     checker_ownership_stmt.c  statements, places, and
                               patterns
   Only the functions one module calls from another are
   declared here; everything else stays static to its
   module. */

enum {
    OWN_TASK = 1,
    OWN_GROUP = 2,
    OWN_HOLDER = 3,
    OWN_ALIAS = 4
};

enum {
    ST_LIVE = 0,
    ST_CONSUMED = 1,
    ST_MAYBE = 2,
    /* Consumed inside a loop body on a path that may exit
       the loop (return or break) before another iteration:
       definite for that exit, indefinite if the iteration
       falls through to a next one. */
    ST_LOOP_CONSUMED = 3,
    /* Consumed by a DEFER cleanup at the exit of the block
       at defer_depth: borrowing before that exit is fine,
       any other consumption is a second consumption. */
    ST_DEFERRED = 4
};

enum {
    CTX_CONSUME = 0,
    CTX_BORROW = 1,
    CTX_DISCARD = 2
};

enum {
    EXIT_FALL = 1,
    EXIT_RETURN = 2,
    EXIT_BREAK = 4,
    EXIT_CONTINUE = 8
};

typedef struct {
    const char *name; /* binding name or place path */
    FreyaSpan span;
    int kind;
    int state;
    int depth;
    int reported;
    int held;         /* live obligations at/under this entry */
    int held_unknown; /* held is a lower bound; more may live */
    int length;       /* container length, -1 when unknown */
    int owner;        /* OWN_ALIAS: entry it names, else -1 */
    int root;         /* root binding entry index */
    int parent;       /* container entry a slot belongs to */
    int borrowed;     /* reference param/capture or SELF in a
                         method: borrow only, never consume
                         or store through it */
    int report_exit;  /* root bindings report at scope exit */
    int is_place;
    int defer_depth;  /* block depth of the DEFER, else -1 */
    int keys_known;   /* map keys are exactly the slot keys */
    const FreyaType *type;
} OwnBinding;

typedef struct {
    FreyaChecker *checker;
    OwnBinding *items;
    size_t count;
    size_t capacity;
    int depth;
    int loop_depth;
    int loop_base_depth;
    int in_defer;
    int is_constructor;
    int transferring; /* whole-holder transfer: keep places */
} Own;

/* Snapshot of the first count entries. */
typedef struct {
    OwnBinding *entries;
    size_t count;
} OwnSnapshot;

/* Entry state (checker_ownership.c). */
void own_diag(Own *own, FreyaSpan span, const char *format,
              ...);
int own_kind_of(Own *own, const FreyaType *type);
const char *own_kind_name(int kind);
int own_type_contains(Own *own, const FreyaType *type,
                      const FreyaType *subst_decl,
                      const FreyaType *subst_args,
                      const char **seen, size_t seen_count);
int own_contains(Own *own, const FreyaType *type);
int own_entry_kind(Own *own, const FreyaType *type);
int own_fresh_held(Own *own, const FreyaType *type);
int own_push(Own *own, const char *name, FreyaSpan span,
             int kind, const FreyaType *type);
int own_lookup_raw(Own *own, const char *name);
int own_resolve(Own *own, int index);
int own_lookup(Own *own, const char *name);
char *own_place_key(Own *own, const char *base,
                    const char *suffix);
int own_place(Own *own, int root, int parent, const char *key,
              FreyaSpan span, const FreyaType *type,
              int initial_held);
int own_place_existing(Own *own, int root, const char *key);
void own_adjust_held(Own *own, int index, int delta,
                     int unknown);
void own_root_recheck(Own *own, int root);
int own_entry_live(Own *own, int index);
void own_report_unconsumed(Own *own, int index,
                           const char *where);
void own_consume_entry(Own *own, int index, FreyaSpan span);
void own_borrow_check(Own *own, int index, FreyaSpan span);
OwnSnapshot own_snapshot(Own *own);
void own_restore(Own *own, const OwnSnapshot *snap);
void own_merge(Own *own, const OwnSnapshot *snaps,
               size_t snap_count, size_t binding_count);

/* Expressions and method calls
   (checker_ownership_expr.c). */
int own_expr(Own *own, FreyaExpr *expr, int ctx);
int own_can_store(Own *own, int entry,
                  const FreyaType *receiver_type,
                  FreyaSpan span, int arg_held);
void own_invalidate_slots(Own *own, int container);
int own_receiver_entry(Own *own, FreyaExpr *receiver);
void own_store_reject(Own *own, FreyaSpan span,
                      const char *what);

/* Statements, places, and patterns
   (checker_ownership_stmt.c). */
int own_block(Own *own, const FreyaVec *body);
int own_resolve_place(Own *own, FreyaExpr *expr,
                      int initial_held);
int own_is_place_expr(FreyaExpr *expr);
int own_match_arms(Own *own, FreyaExpr *scrutinee,
                   const FreyaVec *arms, int value_ctx,
                   int is_expr, int *held_out);

#endif
