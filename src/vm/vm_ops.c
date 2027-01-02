#include "vm/internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/utf8.h"

/* Shared opcode semantics with compile-time-decoded operands. The VM
   dispatch loop decodes operands from bytecode and calls these; the
   general JIT calls the same functions through per-category helpers
   with operands baked into native code. One implementation, so JIT
   and VM semantics cannot drift. Every handler consumes its operands
   exactly once and pushes exactly its result (void on a recorded
   runtime error), which is the ownership contract both callers rely
   on for frame cleanup. */

/* A place slot may hold a capture cell, a reference cell, or
   both (a captured mutable reference). Traversal and ordinary
   stores dereference both; only a raw store replaces the final
   slot itself, which is how a mutable reference rebinds. */
static FreyaValue *deref_slot(FreyaValue *slot) {
    while (slot->kind == FREYA_TYPE_CELL ||
           slot->kind == FREYA_TYPE_REFERENCE) {
        slot = &slot->array->items[0];
    }
    return slot;
}

/* Value-context dereference of an owned reference cell: the
   pointee is retained and the cell released. */
static FreyaValue deref_value(FreyaValue value) {
    while (value.kind == FREYA_TYPE_REFERENCE) {
        FreyaValue pointee =
            freya_value_retain(value.array->items[0]);
        freya_value_release(value);
        value = pointee;
    }
    return value;
}

/* Method writeback, shared by the VM RETURN handler and
   the general JIT return helper so the two cannot drift.
   A plain self slot moves: the frame is about to release
   its locals, the result value is separately retained, and
   no closure can hold the slot itself (capturing self
   promotes it to a cell), so transferring the allocation
   instead of retaining a copy and then releasing the
   original changes no observable value. Reference fields
   inside the value share their cells either way, and the
   old receiver releases after the store, before the
   remaining locals, exactly as the copy ordered it. A
   self slot holding a capture cell or a reference cell
   is shared with closures or aliases that must keep
   reading the pointee after the return, so that case
   retains a copy of the pointee and leaves the cell for
   the frame release. The target writes through a capture
   or reference cell, so a closure capturing the receiver
   observes the mutation instead of a stale pointee. */
void freya_vm_writeback_self(FreyaVm *vm, FreyaValue *self_slot,
                             FreyaValue *target, FreyaSpan span) {
    FreyaValue value;
    FreyaValue old;
    if (freya_vm_sort_guard_blocks_writeback(vm, self_slot,
                                             target)) {
        /* The self copy mutated the array being sorted in
           an enclosing comparator; abandon the writeback so
           the receiver keeps its pre-sort contents. */
        freya_vm_sort_guard_error(vm, span);
        return;
    }
    while (target->kind == FREYA_TYPE_CELL ||
           target->kind == FREYA_TYPE_REFERENCE) {
        target = &target->array->items[0];
    }
    if (self_slot->kind == FREYA_TYPE_CELL ||
        self_slot->kind == FREYA_TYPE_REFERENCE) {
        value = freya_value_retain(*deref_slot(self_slot));
    } else {
        value = *self_slot;
        *self_slot = freya_value_void();
    }
    old = *target;
    *target = value;
    freya_vm_sort_guard_writeback_done(vm, target);
    freya_value_release(old);
}

/* Builds the exact place path a path opcode names: the root
   place identity (through capture and reference cells) plus
   each step with its index value from the operand stack.
   The sort guard compares this against the sorted place, so
   a bare copy at another place stands. */
static void build_place_path(FreyaVm *vm, const FreyaChunk *chunk,
                             size_t steps_offset,
                             FreyaValue *root_slot,
                             uint16_t step_count, size_t index_pos,
                             FreyaPlacePath *path) {
    uint16_t i;
    memset(path, 0, sizeof *path);
    path->has_path = 1;
    path->root = freya_vm_place_root_id(vm, root_slot);
    path->slot = path->root;
    path->step_count = step_count;
    for (i = 0; i < step_count; i++) {
        path->steps[i].kind = chunk->code[steps_offset + i * 3];
        path->steps[i].field = (uint16_t)(
            chunk->code[steps_offset + i * 3 + 1] |
            ((uint16_t)chunk->code[steps_offset + i * 3 + 2] << 8));
        if (path->steps[i].kind == 1) {
            path->steps[i].index =
                vm->stack[index_pos++].integer_value;
        }
    }
}

/* Walks path steps from a root slot to the destination slot.
   Index operands sit on the stack from index_pos in path order.
   Step kinds: 0 field/tuple, 1 array index, 2 enum payload,
   3 map entry. Returns NULL after recording a bounds or
   missing-key error. A mutating walk (a
   store, or reference promotion of the destination) first
   materializes a private payload slot when an enum step
   crosses an inline payload, so the write that follows can
   never reach a copy taken before the promotion; a
   read-only walk reconstructs an inline payload into the
   caller's inline_temp instead of allocating a slot for a
   read. The temp holds a borrowed payload the root keeps
   alive, so a later enum step may overwrite it once the
   walk has stepped into the payload object itself. When
   shared_out is given it records whether the destination
   place is shared with another owner: a capture or
   reference cell crossed on the way, an index step into
   an array object a copy would share, or an inline
   payload reconstructed into the temp. A take may move
   only an unshared destination. */
static FreyaValue *walk_path(FreyaVm *vm, const FreyaChunk *chunk,
                             size_t steps_offset, FreyaValue *slot,
                             uint16_t step_count, size_t index_pos,
                             FreyaSpan span, int mutating,
                             FreyaValue *inline_temp,
                             int *shared_out) {
    uint16_t i;
    FreyaPlacePath path;
    int guarding = mutating && vm->sort_guard != NULL;
    memset(&path, 0, sizeof path);
    if (guarding) {
        path.has_path = 1;
        path.root = freya_vm_place_root_id(vm, slot);
        path.slot = path.root;
    }
    for (i = 0; i < step_count; i++) {
        uint8_t kind = chunk->code[steps_offset + i * 3];
        uint16_t field = (uint16_t)(
            chunk->code[steps_offset + i * 3 + 1] |
            ((uint16_t)chunk->code[steps_offset + i * 3 + 2] << 8));
        if (shared_out != NULL &&
            (slot->kind == FREYA_TYPE_CELL ||
             slot->kind == FREYA_TYPE_REFERENCE)) {
            *shared_out = 1;
        }
        slot = deref_slot(slot);
        if (guarding) {
            path.steps[i].kind = kind;
            path.steps[i].field = field;
            path.steps[i].index =
                kind == 1 ? vm->stack[index_pos].integer_value : 0;
            path.step_count = i + 1;
        }
        if (kind == 1) {
            FreyaValue index;
            const FreyaValue *backing;
            if (shared_out != NULL) {
                *shared_out = 1;
            }
            if (guarding &&
                freya_vm_sort_guard_blocks_crossing(
                    vm, &path, slot,
                    vm->stack[index_pos].integer_value,
                    i + 1 < step_count)) {
                freya_vm_sort_guard_error(vm, span);
                return NULL;
            }
            if (mutating && slot->kind == FREYA_TYPE_ARRAY &&
                !freya_value_is_shared(slot) &&
                slot->array->refcount > 1) {
                /* Bare value semantics: another owner names
                   this spine (an alias binding, an iterator,
                   a temporary), so the write that follows
                   must land on a private clone stored back
                   into this place. The clone retains every
                   element; a SHARED element still aliases,
                   a bare element copy-on-writes in turn. */
                FreyaValue clone = freya_vm_container_clone(slot);
                FreyaValue old = *slot;
                *slot = clone;
                if (guarding) {
                    FreyaPlacePath array_path = path;
                    array_path.step_count = i;
                    freya_vm_sort_guard_array_cloned(
                        vm, &array_path, slot, clone);
                }
                freya_value_release(old);
            }
            index = vm->stack[index_pos++];
            backing = freya_array_backing(slot);
            if (index.integer_value < 0 ||
                (uint64_t)index.integer_value >=
                    backing->array->length) {
                char message[128];
                snprintf(message, sizeof message,
                         "array index %lld is out of bounds for "
                         "length %zu",
                         (long long)index.integer_value,
                         backing->array->length);
                freya_vm_runtime_error(vm, span,
                    FREYA_DIAG_RUNTIME_BOUNDS, message);
                return NULL;
            }
            slot = &backing->array->items[index.integer_value];
        } else if (kind == 3) {
            FreyaValue key;
            if (shared_out != NULL) {
                *shared_out = 1;
            }
            if (slot->kind != FREYA_TYPE_MAP) {
                freya_vm_runtime_error(
                    vm, span, FREYA_DIAG_RUNTIME_BOUNDS,
                    "place walk stepped into a non-map value");
                return NULL;
            }
            if (mutating && !freya_value_is_shared(slot) &&
                slot->array->refcount > 1) {
                /* Bare value semantics, as for an array
                   spine: the write that follows must land
                   on a private clone stored back into this
                   place, never in a map another owner
                   names. */
                FreyaValue clone = freya_vm_container_clone(slot);
                FreyaValue old = *slot;
                *slot = clone;
                freya_value_release(old);
            }
            key = vm->stack[index_pos++];
            slot = freya_vm_map_value_slot(vm, slot, &key, span);
            if (slot == NULL) {
                return NULL;
            }
        } else if (kind == 2) {
            if (mutating) {
                freya_value_enum_materialize_payload(slot);
                slot = slot->enum_payload;
            } else if (freya_value_enum_is_inline(slot)) {
                if (shared_out != NULL) {
                    *shared_out = 1;
                }
                *inline_temp =
                    freya_value_enum_payload_borrowed(slot);
                slot = inline_temp;
            } else {
                slot = slot->enum_payload;
            }
        } else if (slot->kind == FREYA_TYPE_TUPLE) {
            slot = &slot->tuple_fields[field];
        } else {
            slot = &slot->struct_fields[field];
        }
    }
    return slot;
}

/* STORE_LOCAL: stack top is the value. An ordinary store
   writes through capture and reference cells while the stored
   value is not a cell of the same kind, which is how
   assignment to a promoted place or through an alias updates
   the pointee; storing a cell of the same kind replaces the
   slot, which is how a fresh binding takes a reused slot.
   STORE_RAW_LOCAL rebinds a mutable reference: it replaces
   the cell in the binding slot (inside its capture cell when
   captured), never the pointee. The new value is stored
   before the old one is released: release can collect
   synchronously, and a stale heap slot still holding the old
   value would make trial deletion subtract that edge twice.
   A store into the sorted place, or replacing an ancestor
   place so the sorted array moves, from inside its
   comparator is the sort-comparator mutation error;
   rebinding a bare copy binding or a reference to the same
   place stands. */
void freya_vm_op_store_local(FreyaVm *vm, size_t base,
                             uint16_t slot, int raw,
                             FreyaSpan span) {
    FreyaValue value = freya_vm_pop(vm);
    FreyaValue *target = &vm->stack[base + slot];
    FreyaValue old;
    FreyaPlacePath path;
    memset(&path, 0, sizeof path);
    path.has_path = 1;
    path.root = freya_vm_place_root_id(vm, target);
    path.slot = path.root;
    if (raw) {
        if (target->kind == FREYA_TYPE_CELL) {
            target = &target->array->items[0];
        }
    } else {
        while ((target->kind == FREYA_TYPE_CELL ||
                target->kind == FREYA_TYPE_REFERENCE) &&
               value.kind != target->kind) {
            target = &target->array->items[0];
        }
    }
    if (freya_vm_sort_guard_blocks_store(vm, &path, target, value,
                                         raw)) {
        freya_vm_sort_guard_error(vm, span);
        freya_value_release(value);
        return;
    }
    old = *target;
    *target = value;
    freya_value_release(old);
}

/* STORE_PATH: stack holds [value, index0, index1, ...] for the index
   steps in path order. Traverses from the root local through field
   and index steps to the destination slot, then stores value,
   releasing the old contents. The root local keeps the container
   alive throughout, and value is an owned reference distinct from
   the slot, so self-assignment and aliasing overwrites are safe.
   The new value is stored before the old one is released: release
   can collect synchronously, and the slot is a heap edge, so a
   stale slot would make trial deletion subtract the old edge
   twice and collect a cycle still live through another reference.
   An ordinary store writes through a reference cell in the final
   slot; STORE_PATH_RAW replaces the final slot itself, rebinding
   a mutable reference field. */
static void store_path(FreyaVm *vm, size_t base, const FreyaChunk *chunk,
                       size_t steps_offset, uint16_t root_slot,
                       uint16_t step_count, FreyaSpan span, int raw) {
    size_t index_count = 0;
    size_t i;
    size_t value_pos;
    FreyaValue *slot;
    for (i = 0; i < step_count; i++) {
        if (chunk->code[steps_offset + i * 3] == 1 ||
            chunk->code[steps_offset + i * 3] == 3) {
            index_count++;
        }
    }
    value_pos = vm->stack_count - 1 - index_count;
    {
        FreyaPlacePath path;
        FreyaValue inline_temp = freya_value_void();
        build_place_path(vm, chunk, steps_offset,
                         &vm->stack[base + root_slot], step_count,
                         value_pos + 1, &path);
        slot = walk_path(vm, chunk, steps_offset,
                         &vm->stack[base + root_slot], step_count,
                         value_pos + 1, span, 1, &inline_temp, NULL);
        if (slot != NULL) {
            FreyaValue value = vm->stack[value_pos];
            FreyaValue old;
            if (!raw) {
                slot = deref_slot(slot);
            }
            if (freya_vm_sort_guard_blocks_store(vm, &path, slot,
                                                 value, raw)) {
                freya_vm_sort_guard_error(vm, span);
            } else {
                old = *slot;
                *slot = value; /* ownership moves into the slot */
                vm->stack[value_pos] = freya_value_void();
                freya_value_release(old);
            }
        }
    }
    while (vm->stack_count > value_pos) {
        freya_value_release(freya_vm_pop(vm));
    }
}

void freya_vm_op_store_path(FreyaVm *vm, size_t base, const FreyaChunk *chunk,
                            size_t steps_offset, uint16_t root_slot,
                            uint16_t step_count, FreyaSpan span) {
    store_path(vm, base, chunk, steps_offset, root_slot, step_count,
               span, 0);
}

void freya_vm_op_store_path_raw(FreyaVm *vm, size_t base,
                                const FreyaChunk *chunk,
                                size_t steps_offset,
                                uint16_t root_slot,
                                uint16_t step_count,
                                FreyaSpan span) {
    store_path(vm, base, chunk, steps_offset, root_slot, step_count,
               span, 1);
}

/* LOAD_REFERENCE_PATH: stack holds the index operands in path
   order. Promotes the destination slot in place: a slot already
   holding a reference cell yields that cell; any other slot is
   wrapped in a fresh cell stored back into the slot, so every
   later access through the slot and through the alias names the
   same place. The pointee ownership moves into the cell, so
   nothing is released. Pushes a retained reference cell. */
void freya_vm_op_load_reference_path(FreyaVm *vm, size_t base,
                                     const FreyaChunk *chunk,
                                     size_t steps_offset,
                                     uint16_t root_slot,
                                     uint16_t step_count,
                                     FreyaSpan span) {
    size_t index_count = 0;
    size_t i;
    size_t index_pos;
    FreyaValue *slot;
    for (i = 0; i < step_count; i++) {
        if (chunk->code[steps_offset + i * 3] == 1 ||
            chunk->code[steps_offset + i * 3] == 3) {
            index_count++;
        }
    }
    index_pos = vm->stack_count - index_count;
    {
        FreyaPlacePath path;
        FreyaValue inline_temp = freya_value_void();
        build_place_path(vm, chunk, steps_offset,
                         &vm->stack[base + root_slot], step_count,
                         index_pos, &path);
        slot = walk_path(vm, chunk, steps_offset,
                         &vm->stack[base + root_slot], step_count,
                         index_pos, span, 1, &inline_temp, NULL);
        while (vm->stack_count > index_pos) {
            freya_value_release(freya_vm_pop(vm));
        }
        if (slot == NULL) {
            freya_vm_push(vm, freya_value_void());
            return;
        }
        if (slot->kind == FREYA_TYPE_CELL) {
            slot = &slot->array->items[0];
        }
        /* A fused enumeration promoted to a reference
           place escapes the allocation its payload slot
           is fused into - an array tail above all, which
           growth moves and release pools - so it
           materializes a private slot before the cell
           wraps it, exactly as a take materializes it
           before it escapes. */
        if (freya_value_enum_is_fused(slot)) {
            freya_value_enum_materialize_payload(slot);
        }
        if (slot->kind != FREYA_TYPE_REFERENCE) {
            FreyaValue cell =
                freya_value_heap(FREYA_TYPE_REFERENCE, 1);
            cell.array->items[0] = *slot;
            *slot = cell;
        }
        /* Promoting the sorted place or an ancestor place
           re-names it through the new cell; the guard
           follows the identity so a mutation through the
           alias still blocks. Promoting a bare copy place
           names a different place and stands. */
        freya_vm_sort_guard_promoted(vm, &path,
                                     &slot->array->items[0]);
        freya_vm_push(vm, freya_value_retain(*slot));
    }
}

/* LOAD_PATH: stack holds the index operands in path order.
   Borrows the place named by the path from the root local and
   pushes a retained copy of its final value, dereferencing a
   reference field exactly as FIELD_LOAD and INDEX_LOAD do.
   Intermediate structures, tuples, and enum payloads are never
   copied: the walk follows slot pointers through the root
   local, which keeps every intermediate alive, and only the
   final value is retained. The compiler emits this only where
   the old load-then-step sequence could not observe a
   difference: field and payload steps evaluate nothing, and an
   index step carries a literal or plain local index, so no
   side effect or error can run between the snapshot the old
   sequence took and the walk. A bounds error records the same
   diagnostic INDEX_LOAD records and pushes void. */
static void load_path(FreyaVm *vm, size_t base,
                      const FreyaChunk *chunk,
                      size_t steps_offset, uint16_t root_slot,
                      uint16_t step_count, FreyaSpan span,
                      int take) {
    size_t index_count = 0;
    size_t i;
    size_t index_pos;
    FreyaValue *slot;
    FreyaValue inline_temp = freya_value_void();
    int shared = 0;
    for (i = 0; i < step_count; i++) {
        if (chunk->code[steps_offset + i * 3] == 1 ||
            chunk->code[steps_offset + i * 3] == 3) {
            index_count++;
        }
    }
    index_pos = vm->stack_count - index_count;
    slot = walk_path(vm, chunk, steps_offset,
                     &vm->stack[base + root_slot], step_count,
                     index_pos, span, 0, &inline_temp,
                     take ? &shared : NULL);
    if (slot == NULL) {
        while (vm->stack_count > index_pos) {
            freya_value_release(freya_vm_pop(vm));
        }
        freya_vm_push(vm, freya_value_void());
        return;
    }
    if (take && !shared && slot->kind != FREYA_TYPE_CELL &&
        slot->kind != FREYA_TYPE_REFERENCE) {
        /* The destination place is private to the root
           local: move its value out and leave void, so the
           root release pools the container storage without
           releasing the moved value a second time. No
           allocation runs between the move and the push,
           so no collection can observe the value owned by
           neither slot. */
        FreyaValue value = *slot;
        *slot = freya_value_void();
        /* A fused enum escapes its containing structure
           here: materialize a private payload slot before
           the value reaches the operand stack, so the
           structure allocation tail is never pooled under
           a live enum. The tail slot still holds the
           payload while the slot allocation runs. */
        freya_value_enum_materialize_payload(&value);
        while (vm->stack_count > index_pos) {
            freya_value_release(freya_vm_pop(vm));
        }
        freya_vm_push(vm, value);
        return;
    }
    {
        /* Retain before releasing the index operands: an index
           operand cannot own the place (it is an integer), but
           retaining first keeps the ownership argument local if
           the operand set ever grows. The final slot may hold a
           capture cell only at zero steps, where LOAD_PATH is
           LOAD_LOCAL; deref_slot covers it and reference fields
           alike, and deref_value then unwraps a reference value
           stored inside a further reference, as FIELD_LOAD
           does. */
        FreyaValue value =
            freya_value_retain(*deref_slot(slot));
        while (vm->stack_count > index_pos) {
            freya_value_release(freya_vm_pop(vm));
        }
        freya_vm_push(vm, deref_value(value));
    }
}

void freya_vm_op_load_path(FreyaVm *vm, size_t base,
                           const FreyaChunk *chunk,
                           size_t steps_offset, uint16_t root_slot,
                           uint16_t step_count, FreyaSpan span) {
    load_path(vm, base, chunk, steps_offset, root_slot,
              step_count, span, 0);
}

/* TAKE_PATH: stack holds the index operands in path order.
   Like LOAD_PATH, but an unshared destination place moves
   its value out and is left void instead of retaining a
   copy. The compiler emits it only for a pattern binding
   whose place sits inside the hidden scrutinee local it
   owns outright, in an arm with no guard and with pairwise
   disjoint binding places, so voiding the place is never
   observable. A destination reached through a capture or
   reference cell, an index step, or an inline payload is
   shared, and a final slot holding a cell is a place
   another owner names: each keeps the retained copy
   LOAD_PATH makes, exactly. */
void freya_vm_op_take_path(FreyaVm *vm, size_t base,
                           const FreyaChunk *chunk,
                           size_t steps_offset, uint16_t root_slot,
                           uint16_t step_count, FreyaSpan span) {
    load_path(vm, base, chunk, steps_offset, root_slot,
              step_count, span, 1);
}

/* ENUM_TAG_PATH: stack holds the index operands in path
   order. Walks the borrowed place exactly as LOAD_PATH
   walks it and pushes the variant index of the enumeration
   there, retaining and releasing nothing: a pattern tag
   test over a wider payload no longer copies the payload
   (and its field and array storage) only to read the tag
   and release the copy. A destination that is not an
   enumeration pushes zero, so hostile bytecode reads a
   defined tag instead of a union member. A bounds error
   on an index step records the same diagnostic LOAD_PATH
   records and pushes void. */
void freya_vm_op_enum_tag_path(FreyaVm *vm, size_t base,
                               const FreyaChunk *chunk,
                               size_t steps_offset,
                               uint16_t root_slot,
                               uint16_t step_count,
                               FreyaSpan span) {
    size_t index_count = 0;
    size_t i;
    size_t index_pos;
    FreyaValue *slot;
    FreyaValue inline_temp = freya_value_void();
    int64_t tag = 0;
    for (i = 0; i < step_count; i++) {
        if (chunk->code[steps_offset + i * 3] == 1 ||
            chunk->code[steps_offset + i * 3] == 3) {
            index_count++;
        }
    }
    index_pos = vm->stack_count - index_count;
    slot = walk_path(vm, chunk, steps_offset,
                     &vm->stack[base + root_slot], step_count,
                     index_pos, span, 0, &inline_temp, NULL);
    if (slot != NULL) {
        slot = deref_slot(slot);
        if (slot->kind == FREYA_TYPE_ENUM) {
            tag = (int64_t)slot->enum_variant;
        }
    }
    while (vm->stack_count > index_pos) {
        freya_value_release(freya_vm_pop(vm));
    }
    freya_vm_push(vm, slot == NULL ? freya_value_void()
                                   : freya_value_integer(tag));
}

/* MAKE_REFERENCE: wrap the owned top value in a fresh reference
   cell. Ownership of the pointee moves into the cell. */
void freya_vm_op_make_reference(FreyaVm *vm) {
    FreyaValue value = freya_vm_pop(vm);
    FreyaValue cell = freya_value_heap(FREYA_TYPE_REFERENCE, 1);
    cell.array->items[0] = value;
    freya_vm_push(vm, cell);
}

/* DEREF_REFERENCE: value-context dereference of the owned top
   value, through every nested reference cell. */
void freya_vm_op_deref_reference(FreyaVm *vm) {
    freya_vm_push(vm, deref_value(freya_vm_pop(vm)));
}

/* EQ_IDENTITY / NE_IDENTITY: place identity. Two references are
   identical only when they name the same cell; anything else,
   including equal values in different places, is not. */
void freya_vm_op_identity(FreyaVm *vm, FreyaOpcode opcode) {
    FreyaValue right = freya_vm_pop(vm);
    FreyaValue left = freya_vm_pop(vm);
    int same = left.kind == FREYA_TYPE_REFERENCE &&
               right.kind == FREYA_TYPE_REFERENCE &&
               left.array == right.array;
    freya_value_release(left);
    freya_value_release(right);
    freya_vm_push(vm, freya_value_boolean(
                          opcode == FREYA_OPCODE_EQ_IDENTITY ? same
                                                             : !same));
}

/* Opcode handler groups. vm_execute is dispatch only; each group
   below owns one category of instruction semantics. Helpers are
   static inline so dispatch stays a single switch with no handler
   table or call overhead in optimized builds. */

/* Checked integer arithmetic for integer/i32/u32/u64. Every operation
   is checked against the operand type: overflow, division by zero,
   and out-of-range shift counts are runtime errors, never wraps.
   wrapping_add/sub/mul core methods are the explicit wrapping
   forms. i32/u32 values live in integer_value, u64 in uint_value. */
static int64_t integer_kind_min(FreyaTypeKind kind) {
    return kind == FREYA_TYPE_I32   ? INT32_MIN
           : kind == FREYA_TYPE_U32 || kind == FREYA_TYPE_U64
               ? 0
               : INT64_MIN;
}
static int64_t integer_kind_max(FreyaTypeKind kind) {
    return kind == FREYA_TYPE_I32   ? INT32_MAX
           : kind == FREYA_TYPE_U32 ? (int64_t)UINT32_MAX
                                    : INT64_MAX;
}
static uint64_t integer_kind_mask(FreyaTypeKind kind) {
    return kind == FREYA_TYPE_I32 || kind == FREYA_TYPE_U32
               ? UINT64_C(0xFFFFFFFF)
               : UINT64_MAX;
}
static unsigned integer_kind_width(FreyaTypeKind kind) {
    return kind == FREYA_TYPE_I32 || kind == FREYA_TYPE_U32 ? 32 : 64;
}
static FreyaValue make_integer_kind(FreyaTypeKind kind, int64_t value) {
    return freya_value_sized_integer(kind, value);
}
static void push_integer_result(FreyaVm *vm, FreyaTypeKind kind, int64_t value,
                            int overflow, FreyaSpan span) {
    if (overflow || value < integer_kind_min(kind) ||
        (kind != FREYA_TYPE_U64 && value > integer_kind_max(kind))) {
        freya_vm_runtime_error(vm, span,
            FREYA_DIAG_RUNTIME_ARITHMETIC, "integer overflow");
        freya_vm_push(vm, freya_value_void());
    } else {
        freya_vm_push(vm, make_integer_kind(kind, value));
    }
}

void freya_vm_op_integer_arithmetic(FreyaVm *vm, FreyaOpcode opcode,
                                       FreyaSpan span) {
    if (opcode == FREYA_OPCODE_NEG_INTEGER) {
        FreyaValue operand = freya_vm_pop(vm);
        if (operand.integer_value == integer_kind_min(operand.kind)) {
            freya_vm_runtime_error(vm, span,
                FREYA_DIAG_RUNTIME_ARITHMETIC, "integer overflow");
            freya_vm_push(vm, freya_value_void());
        } else {
            freya_vm_push(vm, make_integer_kind(operand.kind,
                                            -operand.integer_value));
        }
        return;
    }
    if (opcode == FREYA_OPCODE_BIT_NOT_INTEGER) {
        FreyaValue operand = freya_vm_pop(vm);
        uint64_t bits = operand.kind == FREYA_TYPE_U64
                            ? operand.uint_value
                            : (uint64_t)operand.integer_value;
        bits = ~bits & integer_kind_mask(operand.kind);
        if (operand.kind == FREYA_TYPE_U64) {
            freya_vm_push(vm, freya_value_u64(bits));
        } else if (operand.kind == FREYA_TYPE_I32) {
            freya_vm_push(vm, make_integer_kind(
                                  operand.kind,
                                  (int64_t)(int32_t)(uint32_t)bits));
        } else {
            freya_vm_push(vm, make_integer_kind(operand.kind,
                                            (int64_t)bits));
        }
        return;
    }
    {
        FreyaValue right = freya_vm_pop(vm);
        FreyaValue left = freya_vm_pop(vm);
        FreyaTypeKind kind = left.kind;
        if (opcode == FREYA_OPCODE_SHL_INTEGER ||
            opcode == FREYA_OPCODE_SHR_INTEGER) {
            int64_t count = right.kind == FREYA_TYPE_U64
                                ? (right.uint_value > 1000000
                                       ? 1000001
                                       : (int64_t)right.uint_value)
                                : right.integer_value;
            if (count < 0 || count >= (int64_t)integer_kind_width(kind)) {
                freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_ARITHMETIC,
                                       "shift count out of range");
                freya_vm_push(vm, freya_value_void());
            } else if (kind == FREYA_TYPE_U64) {
                freya_vm_push(
                    vm, freya_value_u64(opcode == FREYA_OPCODE_SHL_INTEGER
                                            ? left.uint_value
                                                  << (unsigned)count
                                            : left.uint_value >>
                                                  (unsigned)count));
            } else if (opcode == FREYA_OPCODE_SHL_INTEGER) {
                uint64_t bits = ((uint64_t)left.integer_value &
                                 integer_kind_mask(kind))
                                << (unsigned)count;
                bits &= integer_kind_mask(kind);
                freya_vm_push(
                    vm, make_integer_kind(
                            kind, kind == FREYA_TYPE_I32
                                      ? (int64_t)(int32_t)(uint32_t)bits
                                      : (int64_t)bits));
            } else if (kind == FREYA_TYPE_U32) {
                freya_vm_push(vm, make_integer_kind(
                                      kind,
                                      (int64_t)((uint32_t)left.integer_value >>
                                                (unsigned)count)));
            } else {
                /* Arithmetic shift: sign-extend from the top. */
                uint64_t bits = (uint64_t)left.integer_value >>
                                (unsigned)count;
                if (left.integer_value < 0 && count > 0) {
                    bits |= ~(uint64_t)0 << (64 - (unsigned)count);
                }
                freya_vm_push(vm, make_integer_kind(kind, (int64_t)bits));
            }
            return;
        }
        if (kind == FREYA_TYPE_U64) {
            uint64_t a = left.uint_value;
            uint64_t b = right.uint_value;
            uint64_t result = 0;
            int overflow = 0;
            switch (opcode) {
            case FREYA_OPCODE_ADD_INTEGER:
                result = a + b;
                overflow = result < a;
                break;
            case FREYA_OPCODE_SUB_INTEGER:
                result = a - b;
                overflow = a < b;
                break;
            case FREYA_OPCODE_MUL_INTEGER:
                result = a * b;
                overflow = a != 0 && result / a != b;
                break;
            case FREYA_OPCODE_DIV_INTEGER:
            case FREYA_OPCODE_FLOOR_DIV_INTEGER:
                if (b == 0) {
                    freya_vm_runtime_error(vm, span,
                        FREYA_DIAG_RUNTIME_ARITHMETIC, "division by zero");
                    freya_vm_push(vm, freya_value_void());
                    return;
                }
                result = a / b;
                break;
            case FREYA_OPCODE_MOD_INTEGER:
                if (b == 0) {
                    freya_vm_runtime_error(vm, span,
                        FREYA_DIAG_RUNTIME_ARITHMETIC, "modulo by zero");
                    freya_vm_push(vm, freya_value_void());
                    return;
                }
                result = a % b;
                break;
            case FREYA_OPCODE_BIT_AND_INTEGER: result = a & b; break;
            case FREYA_OPCODE_BIT_OR_INTEGER: result = a | b; break;
            case FREYA_OPCODE_BIT_XOR_INTEGER: result = a ^ b; break;
            case FREYA_OPCODE_POW_INTEGER: {
                uint64_t base = a;
                uint64_t exponent = b;
                result = 1;
                while (exponent > 0 && !overflow) {
                    if (exponent & 1) {
                        uint64_t next = result * base;
                        overflow = result != 0 && next / result != base;
                        result = next;
                    }
                    exponent >>= 1;
                    if (exponent > 0 && !overflow) {
                        uint64_t next = base * base;
                        overflow = base != 0 && next / base != base;
                        base = next;
                    }
                }
                break;
            }
            default: break;
            }
            if (overflow) {
                freya_vm_runtime_error(vm, span,
                    FREYA_DIAG_RUNTIME_ARITHMETIC, "integer overflow");
                freya_vm_push(vm, freya_value_void());
            } else {
                freya_vm_push(vm, freya_value_u64(result));
            }
            return;
        }
        {
            int64_t a = left.integer_value;
            int64_t b = right.integer_value;
            int64_t computed = 0;
            int overflow = 0;
            if (opcode == FREYA_OPCODE_BIT_AND_INTEGER ||
                opcode == FREYA_OPCODE_BIT_OR_INTEGER ||
                opcode == FREYA_OPCODE_BIT_XOR_INTEGER) {
                uint64_t bits = opcode == FREYA_OPCODE_BIT_AND_INTEGER
                                    ? (uint64_t)a & (uint64_t)b
                                    : opcode == FREYA_OPCODE_BIT_OR_INTEGER
                                          ? (uint64_t)a | (uint64_t)b
                                          : (uint64_t)a ^ (uint64_t)b;
                bits &= integer_kind_mask(kind);
                freya_vm_push(
                    vm, make_integer_kind(
                            kind, kind == FREYA_TYPE_I32
                                      ? (int64_t)(int32_t)(uint32_t)bits
                                      : (int64_t)bits));
                return;
            }
            if (opcode == FREYA_OPCODE_DIV_INTEGER ||
                opcode == FREYA_OPCODE_MOD_INTEGER ||
                opcode == FREYA_OPCODE_FLOOR_DIV_INTEGER) {
                int64_t quotient;
                int64_t remainder;
                if (b == 0) {
                    freya_vm_runtime_error(
                        vm, span, FREYA_DIAG_RUNTIME_ARITHMETIC,
                        opcode == FREYA_OPCODE_MOD_INTEGER
                            ? "modulo by zero"
                            : "division by zero");
                    freya_vm_push(vm, freya_value_void());
                    return;
                }
                if (a == integer_kind_min(kind) && b == -1 &&
                    opcode != FREYA_OPCODE_MOD_INTEGER) {
                    freya_vm_runtime_error(vm, span,
                        FREYA_DIAG_RUNTIME_ARITHMETIC, "integer overflow");
                    freya_vm_push(vm, freya_value_void());
                    return;
                }
                quotient = (a == integer_kind_min(kind) && b == -1)
                               ? 0
                               : a / b;
                remainder = (a == integer_kind_min(kind) && b == -1)
                                ? 0
                                : a % b;
                if (opcode == FREYA_OPCODE_MOD_INTEGER) {
                    computed = remainder;
                } else if (opcode == FREYA_OPCODE_FLOOR_DIV_INTEGER &&
                           remainder != 0 &&
                           ((remainder < 0) != (b < 0))) {
                    computed = quotient - 1;
                } else {
                    computed = quotient;
                }
                push_integer_result(vm, kind, computed, 0, span);
                return;
            }
            if (opcode == FREYA_OPCODE_POW_INTEGER) {
                int64_t base = a;
                int64_t exponent = b;
                int64_t result = 1;
                int failed = 0;
                if (exponent < 0) {
                    freya_vm_runtime_error(
                        vm, span, FREYA_DIAG_RUNTIME_ARITHMETIC,
                        "negative exponent for integer power; use "
                        "float power for fractional results");
                    freya_vm_push(vm, freya_value_void());
                    return;
                }
                while (exponent > 0 && !failed) {
                    if (exponent & 1) {
                        int64_t next;
                        failed = freya_mul_overflows(result, base, &next) ||
                                 next < integer_kind_min(kind) ||
                                 next > integer_kind_max(kind);
                        result = next;
                    }
                    exponent >>= 1;
                    if (exponent > 0 && !failed) {
                        int64_t next;
                        failed = freya_mul_overflows(base, base, &next);
                        base = next;
                    }
                }
                push_integer_result(vm, kind, result, failed, span);
                return;
            }
            if (opcode == FREYA_OPCODE_ADD_INTEGER) {
                overflow = freya_add_overflows(a, b, &computed);
            } else if (opcode == FREYA_OPCODE_SUB_INTEGER) {
                overflow = freya_sub_overflows(a, b, &computed);
            } else {
                overflow = freya_mul_overflows(a, b, &computed);
            }
            push_integer_result(vm, kind, computed, overflow, span);
        }
    }
}

void freya_vm_op_float_arithmetic(FreyaVm *vm, FreyaOpcode opcode,
                                         FreyaSpan span) {
    if (opcode == FREYA_OPCODE_NEG_FLOAT) {
        FreyaValue operand = freya_vm_pop(vm);
        if (operand.kind == FREYA_TYPE_F32) {
            freya_vm_push(vm, freya_value_f32(-(float)operand.float_value));
        } else {
            freya_vm_push(vm, freya_value_float(-operand.float_value));
        }
        return;
    }
    {
        FreyaValue right = freya_vm_pop(vm);
        FreyaValue left = freya_vm_pop(vm);
        double computed = 0.0;
        int is_f32 = left.kind == FREYA_TYPE_F32;
        if ((opcode == FREYA_OPCODE_DIV_FLOAT ||
             opcode == FREYA_OPCODE_FLOOR_DIV_FLOAT) &&
            right.float_value == 0.0) {
            freya_vm_runtime_error(vm, span,
                FREYA_DIAG_RUNTIME_ARITHMETIC, "division by zero");
            freya_vm_push(vm, freya_value_void());
            return;
        }
        if (is_f32) {
            float a = (float)left.float_value;
            float b = (float)right.float_value;
            float result;
            switch (opcode) {
            case FREYA_OPCODE_ADD_FLOAT: result = a + b; break;
            case FREYA_OPCODE_SUB_FLOAT: result = a - b; break;
            case FREYA_OPCODE_MUL_FLOAT: result = a * b; break;
            case FREYA_OPCODE_POW_FLOAT: result = powf(a, b); break;
            case FREYA_OPCODE_FLOOR_DIV_FLOAT:
                result = floorf(a / b);
                break;
            default: result = a / b; break;
            }
            freya_vm_push(vm, freya_value_f32(result));
            return;
        }
        if (opcode == FREYA_OPCODE_ADD_FLOAT) {
            computed = left.float_value + right.float_value;
        } else if (opcode == FREYA_OPCODE_SUB_FLOAT) {
            computed = left.float_value - right.float_value;
        } else if (opcode == FREYA_OPCODE_MUL_FLOAT) {
            computed = left.float_value * right.float_value;
        } else if (opcode == FREYA_OPCODE_POW_FLOAT) {
            computed = pow(left.float_value, right.float_value);
        } else if (opcode == FREYA_OPCODE_FLOOR_DIV_FLOAT) {
            computed = floor(left.float_value / right.float_value);
        } else {
            computed = left.float_value / right.float_value;
        }
        freya_vm_push(vm, freya_value_float(computed));
    }
}

/* Iterative equality. Comparing two values nested 200,000
   levels deep (two linked trees built in a loop, say) used
   to recurse once per level in both the scalar walk (enum
   and tuple payloads) and the contents walk (arrays, maps,
   sets, structs, enums, tuples), overflowing the C stack
   and segfaulting. Both walks now run on explicit
   worklists - a small inline buffer per comparison, growing
   to the heap only past it and freed before returning -
   growing only through freya_vm_xrealloc, the
   fatal E1008 out-of-memory path: a comparison has no
   failure channel, so it either answers or the process
   exits out of memory, never a wrong answer. The worklists
   are plain malloc scratch, not program heap, so they are
   not charged to an embedding memory cap, matching the
   teardown and retain worklists in value.c.

   The contents walk is a frame machine that mirrors the
   recursive walk step for step, because its order is
   observable in the seen set: pairs of container identities
   already being compared are assumed equal (coinduction, so
   a cycle through shared containers terminates), pairs are
   entered when a container comparison starts and never
   removed, and a map or set entry search tries candidates
   left to right, key first and value second, short-
   circuiting exactly where the recursion did - including
   pairs entered by a candidate attempt that then failed,
   which stay entered for the rest of the comparison. The
   seen set is an open-addressing hash table keyed by the
   identity pair, so a deep comparison stays linear instead
   of rescanning every entered pair per level. Identity
   shortcuts are unchanged: the same array backing, map,
   set, or struct field array on both sides is equal
   without descending, and bare and SHARED forms compare by
   contents. No Freya code runs during a comparison, so
   nothing can mutate a value mid-walk or observe the
   worklist. */

typedef struct {
    FreyaValue left;
    FreyaValue right;
} EqualPair;

/* Follows reference wrappers to the place they name, as
   every equality reader does. A reference chain is a loop,
   not recursion, so it was already heap-bound. */
static FreyaValue equal_deref(FreyaValue value) {
    while (value.kind == FREYA_TYPE_REFERENCE) {
        value = value.array->items[0];
    }
    return value;
}

/* Leaf equality for kinds that do not descend. Enum and
   tuple are handled by the walks; every other kind that
   reaches here compares by its scalar payload or not at
   all. */
static int scalar_leaf_equal(const FreyaValue *left,
                             const FreyaValue *right) {
    switch (left->kind) {
    case FREYA_TYPE_VOID:
        return 1; /* payload-free enum variants */
    case FREYA_TYPE_INTEGER:
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
    case FREYA_TYPE_CHARACTER:
        return left->integer_value == right->integer_value;
    case FREYA_TYPE_U64:
        return left->uint_value == right->uint_value;
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_F32:
        return left->float_value == right->float_value;
    case FREYA_TYPE_BOOLEAN:
        return left->boolean_value == right->boolean_value;
    case FREYA_TYPE_STRING:
        return freya_vm_string_compare(left, right) == 0;
    case FREYA_TYPE_RANGE:
        return left->range_start == right->range_start &&
               left->range_end == right->range_end &&
               left->range_inclusive == right->range_inclusive;
    default:
        return 0;
    }
}

int freya_vm_scalar_equal(const FreyaValue *left,
                          const FreyaValue *right) {
    EqualPair inline_work[16];
    EqualPair *work = inline_work;
    size_t count = 0;
    size_t capacity = 16;
    int equal = 1;
    {
        FreyaValue a = equal_deref(*left);
        FreyaValue b = equal_deref(*right);
        if (a.kind != b.kind) {
            return 0;
        }
        if (a.kind != FREYA_TYPE_ENUM &&
            a.kind != FREYA_TYPE_TUPLE) {
            return scalar_leaf_equal(&a, &b);
        }
    }
    /* A pair stack: children push in reverse order so they
       pop and compare left to right, short-circuiting on
       the first unequal pair exactly as the recursion did.
       Only enum payloads and tuple elements descend; the
       borrowed payload copies ride in the pair itself. */
    work[count].left = *left;
    work[count].right = *right;
    count++;
    while (count > 0 && equal) {
        EqualPair pair = work[--count];
        FreyaValue a = equal_deref(pair.left);
        FreyaValue b = equal_deref(pair.right);
        if (a.kind != b.kind) {
            equal = 0;
            break;
        }
        if (a.kind == FREYA_TYPE_ENUM) {
            if (a.enum_decl != b.enum_decl ||
                a.enum_variant != b.enum_variant) {
                equal = 0;
                break;
            }
            if (count == capacity) {
                EqualPair *grown = (EqualPair *)freya_vm_xrealloc(
                    NULL, capacity * 2 * sizeof *grown);
                memcpy(grown, work, count * sizeof *grown);
                if (work != inline_work) {
                    free(work);
                }
                work = grown;
                capacity *= 2;
            }
            work[count].left =
                freya_value_enum_payload_borrowed(&a);
            work[count].right =
                freya_value_enum_payload_borrowed(&b);
            count++;
        } else if (a.kind == FREYA_TYPE_TUPLE) {
            size_t i;
            if (a.tuple_length != b.tuple_length) {
                equal = 0;
                break;
            }
            if (count + a.tuple_length > capacity) {
                EqualPair *grown;
                while (count + a.tuple_length > capacity) {
                    capacity *= 2;
                }
                grown = (EqualPair *)freya_vm_xrealloc(
                    NULL, capacity * sizeof *grown);
                memcpy(grown, work, count * sizeof *grown);
                if (work != inline_work) {
                    free(work);
                }
                work = grown;
            }
            for (i = a.tuple_length; i-- > 0;) {
                work[count].left = a.tuple_fields[i];
                work[count].right = b.tuple_fields[i];
                count++;
            }
        } else if (!scalar_leaf_equal(&a, &b)) {
            equal = 0;
        }
    }
    if (work != inline_work) {
        free(work);
    }
    return equal;
}

/* Seen identity pairs for the contents walk: an
   open-addressing hash set, linear probing, grown at half
   load. The empty slot is a NULL left identity, which no
   container comparison ever enters. */
typedef struct {
    const void *left;
    const void *right;
} SeenPair;

typedef struct {
    SeenPair *slots;
    SeenPair *inline_slots; /* caller buffer, never freed */
    size_t count;
    size_t capacity; /* power of two */
} EqualSeen;

static size_t seen_hash(const void *left, const void *right) {
    uintptr_t a = (uintptr_t)left;
    uintptr_t b = (uintptr_t)right;
    /* SplitMix-style finalizer over both identities, so
       heap addresses that differ only in low bits (pool
       slots, say) still spread across the table. */
    uintptr_t hash = a + UINT64_C(0x9e3779b97f4a7c15);
    hash = (hash ^ (hash >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    hash ^= b + UINT64_C(0x9e3779b97f4a7c15) + (hash << 6) +
            (hash >> 2);
    hash = (hash ^ (hash >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    hash = hash ^ (hash >> 31);
    return (size_t)hash;
}

/* Enters an identity pair; returns 0 when the pair was
   already entered, which the walk reads as coinductively
   equal. */
static int equal_seen_enter(EqualSeen *seen, const void *left,
                            const void *right) {
    size_t mask;
    size_t index;
    if ((seen->count + 1) * 2 > seen->capacity) {
        size_t capacity = seen->capacity == 0 ? 16 : seen->capacity * 2;
        SeenPair *slots =
            (SeenPair *)freya_vm_xrealloc(NULL, capacity * sizeof *slots);
        size_t i;
        memset(slots, 0, capacity * sizeof *slots);
        for (i = 0; i < seen->capacity; i++) {
            if (seen->slots[i].left != NULL) {
                size_t at = seen_hash(seen->slots[i].left,
                                      seen->slots[i].right) &
                            (capacity - 1);
                while (slots[at].left != NULL) {
                    at = (at + 1) & (capacity - 1);
                }
                slots[at] = seen->slots[i];
            }
        }
        if (seen->slots != seen->inline_slots) {
            free(seen->slots);
        }
        seen->slots = slots;
        seen->capacity = capacity;
    }
    mask = seen->capacity - 1;
    index = seen_hash(left, right) & mask;
    while (seen->slots[index].left != NULL) {
        if (seen->slots[index].left == left &&
            seen->slots[index].right == right) {
            return 0;
        }
        index = (index + 1) & mask;
    }
    seen->slots[index].left = left;
    seen->slots[index].right = right;
    seen->count++;
    return 1;
}

/* One contents-comparison frame. left and right are the
   dereferenced values under comparison; i is the next child
   index (array, tuple, struct) or the map/set entry being
   matched, j the map/set candidate being tried, and stage
   records what a completed child comparison was for, so the
   frame resumes exactly where the recursion would. */
typedef struct {
    FreyaValue left;
    FreyaValue right;
    size_t i;
    size_t j;
    int stage;
    int child_result;
} EqualFrame;

enum {
    EQUAL_ENTER = 0, /* checks and seen entry not yet done */
    EQUAL_CHILD,     /* awaiting a conjunction child */
    EQUAL_MAP_KEY,   /* awaiting a candidate key comparison */
    EQUAL_MAP_VALUE  /* awaiting a candidate value comparison */
};

typedef struct {
    EqualFrame *frames;
    EqualFrame *inline_frames; /* caller buffer, never freed */
    size_t count;
    size_t capacity;
    EqualSeen seen;
} EqualWalk;

static void equal_push(EqualWalk *walk, FreyaValue left,
                       FreyaValue right) {
    EqualFrame *frame;
    if (walk->count == walk->capacity) {
        EqualFrame *grown = (EqualFrame *)freya_vm_xrealloc(
            NULL, walk->capacity * 2 * sizeof *grown);
        memcpy(grown, walk->frames, walk->count * sizeof *grown);
        if (walk->frames != walk->inline_frames) {
            free(walk->frames);
        }
        walk->frames = grown;
        walk->capacity *= 2;
    }
    frame = &walk->frames[walk->count++];
    frame->left = left;
    frame->right = right;
    frame->i = 0;
    frame->j = 0;
    frame->stage = EQUAL_ENTER;
    frame->child_result = 0;
}

int freya_vm_value_equal(const FreyaValue *left,
                         const FreyaValue *right) {
    EqualFrame inline_frames[16];
    SeenPair inline_slots[16];
    EqualWalk walk;
    int result = 0;
    memset(&walk, 0, sizeof walk);
    memset(inline_slots, 0, sizeof inline_slots);
    walk.frames = inline_frames;
    walk.inline_frames = inline_frames;
    walk.capacity = 16;
    walk.seen.slots = inline_slots;
    walk.seen.inline_slots = inline_slots;
    walk.seen.capacity = 16;
    equal_push(&walk, *left, *right);
    while (walk.count > 0) {
        EqualFrame *frame = &walk.frames[walk.count - 1];
        FreyaValue a;
        FreyaValue b;
        int done = 0;
        int outcome = 0;
        if (frame->stage == EQUAL_ENTER) {
            a = equal_deref(frame->left);
            b = equal_deref(frame->right);
            frame->left = a;
            frame->right = b;
            if (a.kind != b.kind) {
                done = 1;
                outcome = 0;
            } else if (a.kind == FREYA_TYPE_ARRAY) {
                const FreyaValue *left_backing =
                    freya_array_backing(&a);
                const FreyaValue *right_backing =
                    freya_array_backing(&b);
                if (left_backing->array == right_backing->array) {
                    done = 1;
                    outcome = 1;
                } else if (left_backing->array->length !=
                           right_backing->array->length) {
                    done = 1;
                    outcome = 0;
                } else if (!equal_seen_enter(
                               &walk.seen, left_backing->array,
                               right_backing->array)) {
                    done = 1;
                    outcome = 1;
                } else {
                    frame->stage = EQUAL_CHILD;
                }
            } else if (a.kind == FREYA_TYPE_MAP ||
                       a.kind == FREYA_TYPE_SET) {
                if (a.array == b.array) {
                    done = 1;
                    outcome = 1;
                } else if (!equal_seen_enter(&walk.seen, a.array,
                                             b.array)) {
                    done = 1;
                    outcome = 1;
                } else if (freya_vm_map_count(&a) !=
                           freya_vm_map_count(&b)) {
                    done = 1;
                    outcome = 0;
                } else {
                    frame->stage = EQUAL_MAP_KEY;
                    frame->j = SIZE_MAX; /* no candidate tried yet */
                }
            } else if (a.kind == FREYA_TYPE_ENUM) {
                if (a.enum_decl != b.enum_decl ||
                    a.enum_variant != b.enum_variant) {
                    done = 1;
                    outcome = 0;
                } else {
                    frame->stage = EQUAL_CHILD;
                    frame->i = 1; /* the payload child is out */
                    equal_push(&walk,
                               freya_value_enum_payload_borrowed(&a),
                               freya_value_enum_payload_borrowed(&b));
                    continue;
                }
            } else if (a.kind == FREYA_TYPE_TUPLE) {
                if (a.tuple_length != b.tuple_length) {
                    done = 1;
                    outcome = 0;
                } else {
                    frame->stage = EQUAL_CHILD;
                }
            } else if (a.kind == FREYA_TYPE_STRUCT) {
                if (a.struct_decl != b.struct_decl) {
                    done = 1;
                    outcome = 0;
                } else if (a.struct_fields == b.struct_fields) {
                    done = 1;
                    outcome = 1;
                } else if (!equal_seen_enter(&walk.seen,
                                             a.struct_fields,
                                             b.struct_fields)) {
                    done = 1;
                    outcome = 1;
                } else {
                    frame->stage = EQUAL_CHILD;
                }
            } else {
                done = 1;
                outcome = scalar_leaf_equal(&a, &b);
            }
            if (done) {
                walk.count--;
                if (walk.count > 0) {
                    walk.frames[walk.count - 1].child_result = outcome;
                } else {
                    result = outcome;
                }
            }
            continue;
        }
        a = frame->left;
        b = frame->right;
        if (frame->stage == EQUAL_CHILD) {
            size_t length;
            if (frame->i > 0 && !frame->child_result) {
                done = 1;
                outcome = 0;
            } else {
                if (a.kind == FREYA_TYPE_ARRAY) {
                    length = freya_array_backing(&a)->array->length;
                } else if (a.kind == FREYA_TYPE_TUPLE) {
                    length = a.tuple_length;
                } else if (a.kind == FREYA_TYPE_STRUCT) {
                    length = a.struct_decl->fields.count;
                } else {
                    length = 1; /* enum payload, pushed at enter */
                }
                if (frame->i >= length) {
                    done = 1;
                    outcome = 1;
                } else {
                    size_t index = frame->i++;
                    FreyaValue child_left;
                    FreyaValue child_right;
                    if (a.kind == FREYA_TYPE_ARRAY) {
                        child_left = freya_array_backing(&a)
                                         ->array->items[index];
                        child_right = freya_array_backing(&b)
                                          ->array->items[index];
                    } else if (a.kind == FREYA_TYPE_TUPLE) {
                        child_left = a.tuple_fields[index];
                        child_right = b.tuple_fields[index];
                    } else {
                        child_left = a.struct_fields[index];
                        child_right = b.struct_fields[index];
                    }
                    equal_push(&walk, child_left, child_right);
                    continue;
                }
            }
        } else {
            /* Map or set entry search: entry i matches the
               first candidate j whose key compares equal and,
               for a map, whose value does too. Candidates are
               tried in entry order, and a failed candidate
               leaves its entered seen pairs behind, exactly
               as the recursive search did. */
            size_t count = freya_vm_map_count(&a);
            size_t stride = a.kind == FREYA_TYPE_MAP ? 2 : 1;
            const FreyaValue *left_entries =
                freya_vm_map_entries(&a);
            const FreyaValue *right_entries =
                freya_vm_map_entries(&b);
            if (frame->stage == EQUAL_MAP_VALUE &&
                frame->child_result) {
                frame->i++;
                frame->j = SIZE_MAX;
                frame->stage = EQUAL_MAP_KEY;
            } else if (frame->stage == EQUAL_MAP_KEY &&
                       frame->j != SIZE_MAX && frame->child_result &&
                       stride == 1) {
                frame->i++;
                frame->j = SIZE_MAX;
            }
            if (frame->i >= count) {
                done = 1;
                outcome = 1;
            } else if (frame->stage == EQUAL_MAP_KEY &&
                       frame->j != SIZE_MAX && frame->child_result &&
                       stride == 2) {
                frame->stage = EQUAL_MAP_VALUE;
                equal_push(
                    &walk,
                    left_entries[frame->i * stride + 1],
                    right_entries[frame->j * stride + 1]);
                continue;
            } else {
                frame->j = frame->j == SIZE_MAX ? 0 : frame->j + 1;
                if (frame->j >= count) {
                    done = 1;
                    outcome = 0;
                } else {
                    frame->stage = EQUAL_MAP_KEY;
                    equal_push(&walk,
                               left_entries[frame->i * stride],
                               right_entries[frame->j * stride]);
                    continue;
                }
            }
        }
        if (done) {
            walk.count--;
            if (walk.count > 0) {
                walk.frames[walk.count - 1].child_result = outcome;
            } else {
                result = outcome;
            }
        }
    }
    if (walk.frames != walk.inline_frames) {
        free(walk.frames);
    }
    if (walk.seen.slots != walk.seen.inline_slots) {
        free(walk.seen.slots);
    }
    return result;
}

void freya_vm_op_comparison(FreyaVm *vm, FreyaOpcode opcode) {
    FreyaValue right = freya_vm_pop(vm);
    FreyaValue left = freya_vm_pop(vm);
    int outcome;
    if (opcode == FREYA_OPCODE_EQ_ENUM ||
        opcode == FREYA_OPCODE_NE_ENUM ||
        opcode == FREYA_OPCODE_EQ_RANGE ||
        opcode == FREYA_OPCODE_NE_RANGE ||
        opcode == FREYA_OPCODE_EQ_TUPLE ||
        opcode == FREYA_OPCODE_NE_TUPLE) {
        int equal = freya_vm_scalar_equal(&left, &right);
        outcome = (opcode == FREYA_OPCODE_EQ_ENUM ||
                   opcode == FREYA_OPCODE_EQ_RANGE ||
                   opcode == FREYA_OPCODE_EQ_TUPLE)
                      ? equal
                      : !equal;
        freya_value_release(left);
        freya_value_release(right);
        freya_vm_push(vm, freya_value_boolean(outcome));
        return;
    }
    if (opcode == FREYA_OPCODE_EQ_STRING ||
        opcode == FREYA_OPCODE_NE_STRING ||
        opcode == FREYA_OPCODE_LT_STRING ||
        opcode == FREYA_OPCODE_LE_STRING ||
        opcode == FREYA_OPCODE_GT_STRING ||
        opcode == FREYA_OPCODE_GE_STRING) {
        int comparison = freya_vm_string_compare(&left, &right);
        freya_value_release(left);
        freya_value_release(right);
        switch (opcode) {
        case FREYA_OPCODE_EQ_STRING: outcome = comparison == 0; break;
        case FREYA_OPCODE_NE_STRING: outcome = comparison != 0; break;
        case FREYA_OPCODE_LT_STRING: outcome = comparison < 0; break;
        case FREYA_OPCODE_LE_STRING: outcome = comparison <= 0; break;
        case FREYA_OPCODE_GT_STRING: outcome = comparison > 0; break;
        default: outcome = comparison >= 0; break;
        }
    } else if (opcode == FREYA_OPCODE_EQ_BOOLEAN ||
               opcode == FREYA_OPCODE_NE_BOOLEAN) {
        int equal = left.boolean_value == right.boolean_value;
        outcome = opcode == FREYA_OPCODE_EQ_BOOLEAN ? equal : !equal;
    } else if (opcode == FREYA_OPCODE_EQ_FLOAT ||
               opcode == FREYA_OPCODE_NE_FLOAT ||
               opcode == FREYA_OPCODE_LT_FLOAT ||
               opcode == FREYA_OPCODE_LE_FLOAT ||
               opcode == FREYA_OPCODE_GT_FLOAT ||
               opcode == FREYA_OPCODE_GE_FLOAT) {
        switch (opcode) {
        case FREYA_OPCODE_EQ_FLOAT:
            outcome = left.float_value == right.float_value;
            break;
        case FREYA_OPCODE_NE_FLOAT:
            outcome = left.float_value != right.float_value;
            break;
        case FREYA_OPCODE_LT_FLOAT:
            outcome = left.float_value < right.float_value;
            break;
        case FREYA_OPCODE_LE_FLOAT:
            outcome = left.float_value <= right.float_value;
            break;
        case FREYA_OPCODE_GT_FLOAT:
            outcome = left.float_value > right.float_value;
            break;
        default:
            outcome = left.float_value >= right.float_value;
            break;
        }
    } else {
        int comparison =
            left.kind == FREYA_TYPE_U64
                ? (left.uint_value < right.uint_value   ? -1
                   : left.uint_value > right.uint_value ? 1
                                                        : 0)
                : (left.integer_value < right.integer_value   ? -1
                   : left.integer_value > right.integer_value ? 1
                                                      : 0);
        switch (opcode) {
        case FREYA_OPCODE_EQ_INTEGER: outcome = comparison == 0; break;
        case FREYA_OPCODE_NE_INTEGER: outcome = comparison != 0; break;
        case FREYA_OPCODE_LT_INTEGER: outcome = comparison < 0; break;
        case FREYA_OPCODE_LE_INTEGER: outcome = comparison <= 0; break;
        case FREYA_OPCODE_GT_INTEGER: outcome = comparison > 0; break;
        default: outcome = comparison >= 0; break;
        }
    }
    freya_vm_push(vm, freya_value_boolean(outcome));
}

void freya_vm_op_build_array(FreyaVm *vm, uint16_t count) {
            FreyaValue array = freya_value_array(count);
            memcpy(array.array->items,
                   vm->stack + vm->stack_count - count,
                   count * sizeof *array.array->items);
            vm->stack_count -= count;
            freya_vm_push(vm, array);
}

void freya_vm_op_build_struct(FreyaVm *vm, const FreyaChunk *chunk,
                              size_t fields_offset, uint16_t index,
                              uint16_t count) {
            FreyaValue value =
                freya_value_struct(vm->program->structs[index]);
            size_t i;
            for (i = 0; i < count; i++) {
                uint16_t field = freya_bytecode_read_u16(chunk, fields_offset + i * 2);
                value.struct_fields[field] =
                    vm->stack[vm->stack_count - count + i];
            }
            vm->stack_count -= count;
            freya_vm_push(vm, value);
}

void freya_vm_op_build_struct_fused(FreyaVm *vm,
                                    const FreyaChunk *chunk,
                                    size_t fields_offset,
                                    uint16_t index, uint16_t count) {
    FreyaValue value = freya_value_struct_fused(
        vm->program->structs[index],
        (const FreyaIrEnumDecl *const *)vm->program->enums,
        vm->program->enum_count,
        vm->stack + vm->stack_count - count,
        chunk->code + fields_offset, count);
    vm->stack_count -= count;
    freya_vm_push(vm, value);
}

void freya_vm_op_build_tuple(FreyaVm *vm, uint16_t count) {
    FreyaValue tuple = freya_value_tuple(count);
    memcpy(tuple.tuple_fields, vm->stack + vm->stack_count - count,
           count * sizeof *tuple.tuple_fields);
    vm->stack_count -= count;
    freya_vm_push(vm, tuple);
}

void freya_vm_op_build_array_fused(FreyaVm *vm,
                                   const FreyaChunk *chunk,
                                   size_t operands_offset,
                                   uint16_t count) {
    FreyaValue array = freya_value_array_fused(
        (const FreyaIrEnumDecl *const *)vm->program->enums,
        vm->program->enum_count,
        vm->stack + vm->stack_count - count,
        chunk->code + operands_offset, count);
    vm->stack_count -= count;
    freya_vm_push(vm, array);
}

void freya_vm_op_build_tuple_fused(FreyaVm *vm,
                                   const FreyaChunk *chunk,
                                   size_t operands_offset,
                                   uint16_t count) {
    FreyaValue tuple = freya_value_tuple_fused(
        (const FreyaIrEnumDecl *const *)vm->program->enums,
        vm->program->enum_count,
        vm->stack + vm->stack_count - count,
        chunk->code + operands_offset, count);
    vm->stack_count -= count;
    freya_vm_push(vm, tuple);
}

/* operands_offset names the payload structure index
   operand, 0xFFFF for a tuple payload; the count and
   the fused operand list follow it, with the field
   indexes of a structure payload between the count
   and the fused list. */
void freya_vm_op_build_enum_fused(FreyaVm *vm,
                                  const FreyaChunk *chunk,
                                  size_t operands_offset,
                                  uint16_t index,
                                  uint16_t variant) {
    uint16_t struct_index =
        freya_bytecode_read_u16(chunk, operands_offset);
    uint16_t count =
        freya_bytecode_read_u16(chunk, operands_offset + 2);
    FreyaValue value = freya_value_enum_fused(
        vm->program->enums[index], variant,
        struct_index == 0xFFFFu
            ? NULL
            : vm->program->structs[struct_index],
        (const FreyaIrEnumDecl *const *)vm->program->enums,
        vm->program->enum_count,
        vm->stack + vm->stack_count - count,
        chunk->code + operands_offset + 4, count);
    vm->stack_count -= count;
    freya_vm_push(vm, value);
}

void freya_vm_op_index_load(FreyaVm *vm, FreyaSpan span) {
            FreyaValue index = freya_vm_pop(vm);
            FreyaValue base = freya_vm_pop(vm);
            if (base.kind == FREYA_TYPE_MAP) {
                freya_vm_push(vm, freya_vm_collection_index(
                                      vm, base, index, span));
                return;
            }
            if (base.kind == FREYA_TYPE_STRING) {
                /* Codepoint indexing: s[i] is the i-th character. This
                   scans from the start, so it is O(n); iteration
                   and characters() are the linear paths. */
                size_t offset = index.integer_value < 0
                                    ? (size_t)-1
                                    : freya_utf8_offset(
                                          base.string->data,
                                          base.string->length,
                                          (size_t)index.integer_value);
                if (offset == (size_t)-1 ||
                    offset >= base.string->length) {
                    char message[128];
                    snprintf(message, sizeof message,
                             "string index %lld is out of bounds for "
                             "length %zu",
                             (long long)index.integer_value,
                             freya_utf8_count(base.string->data,
                                              base.string->length));
                    freya_vm_runtime_error(vm, span,
                        FREYA_DIAG_RUNTIME_BOUNDS, message);
                    freya_value_release(base);
                    freya_vm_push(vm, freya_value_void());
                } else {
                    uint32_t codepoint = 0;
                    freya_utf8_decode(base.string->data + offset,
                                      base.string->length - offset,
                                      &codepoint);
                    freya_value_release(base);
                    freya_vm_push(vm, freya_value_character(codepoint));
                }
                return;
            }
            if (index.integer_value < 0 ||
                (uint64_t)index.integer_value >=
                    freya_array_length(&base)) {
                char message[128];
                snprintf(message, sizeof message,
                         "array index %lld is out of bounds for length %zu",
                         (long long)index.integer_value,
                         freya_array_length(&base));
                freya_vm_runtime_error(vm, span,
                    FREYA_DIAG_RUNTIME_BOUNDS, message);
                freya_value_release(base);
                freya_vm_push(vm, freya_value_void());
            } else {
                FreyaValue element = freya_value_retain(
                    freya_array_items(&base)[index.integer_value]);
                freya_value_release(base);
                freya_vm_push(vm, deref_value(element));
            }
}

void freya_vm_op_map_get_or_probe(FreyaVm *vm) {
    FreyaValue key = freya_vm_pop(vm);
    FreyaValue base = freya_vm_pop(vm);
    freya_vm_push(vm, freya_vm_map_get_or_probe(base, key));
}

void freya_vm_op_map_get_or_select(FreyaVm *vm) {
    FreyaValue fallback = freya_vm_pop(vm);
    FreyaValue probed = freya_vm_pop(vm);
    if (probed.kind != FREYA_TYPE_VOID) {
        freya_value_release(fallback);
        freya_vm_push(vm, probed);
    } else {
        freya_vm_push(vm, fallback);
    }
}

void freya_vm_op_field_load(FreyaVm *vm, uint16_t field) {
            FreyaValue base = deref_value(freya_vm_pop(vm));
            FreyaValue value = freya_value_retain(
                base.kind == FREYA_TYPE_TUPLE ? base.tuple_fields[field]
                                              : base.struct_fields[field]);
            freya_value_release(base);
            freya_vm_push(vm, deref_value(value));
}




void freya_vm_op_repeat_string(FreyaVm *vm, FreyaSpan span) {
    FreyaValue right = freya_vm_pop(vm);
    FreyaValue left = freya_vm_pop(vm);
    const FreyaValue *string_value =
        left.kind == FREYA_TYPE_STRING ? &left : &right;
    int64_t count = left.kind == FREYA_TYPE_STRING ? right.integer_value
                                                   : left.integer_value;
    size_t length;
    size_t i;
    FreyaValue result;
    if (count < 0) {
        freya_vm_runtime_error(vm, span,
            FREYA_DIAG_RUNTIME_ARITHMETIC, "string repeat count is negative");
        freya_value_release(left);
        freya_value_release(right);
        freya_vm_push(vm, freya_value_void());
        return;
    }
    if (string_value->string->length > 0 &&
        (uint64_t)count >
            (uint64_t)(64u * 1024u * 1024u) /
                string_value->string->length) {
        freya_vm_runtime_error(vm, span,
            FREYA_DIAG_RUNTIME_RESOURCE, "string repeat result is too large");
        freya_value_release(left);
        freya_value_release(right);
        freya_vm_push(vm, freya_value_void());
        return;
    }
    length = string_value->string->length * (size_t)count;
    result = freya_value_string("", 0);
    /* Rebuild at the exact size through concat-free allocation:
       freya_value_string copies, so build in a scratch buffer. */
    freya_value_release(result);
    {
        char *buffer = (char *)freya_vm_xrealloc(NULL, length == 0 ? 1 : length);
        for (i = 0; i < (size_t)count; i++) {
            memcpy(buffer + i * string_value->string->length,
                   string_value->string->data,
                   string_value->string->length);
        }
        result = freya_value_string(buffer, length);
        free(buffer);
    }
    freya_value_release(left);
    freya_value_release(right);
    freya_vm_push(vm, result);
}

void freya_vm_op_contains(FreyaVm *vm, FreyaOpcode opcode) {
    FreyaValue right = freya_vm_pop(vm);
    FreyaValue left = freya_vm_pop(vm);
    int found = 0;
    size_t i;
    if (opcode == FREYA_OPCODE_SUBSTRING) {
        size_t at;
        found = freya_vm_find_substring(
            right.string->data, right.string->length,
            left.string->data, left.string->length, 0, &at);
    } else if (opcode == FREYA_OPCODE_IN_RANGE) {
        int64_t value = left.integer_value;
        found = value >= right.range_start &&
                (right.range_inclusive ? value <= right.range_end
                                       : value < right.range_end);
    } else {
        for (i = 0; i < freya_array_length(&right) && !found; i++) {
            found = freya_vm_value_equal(
                &left, &freya_array_items(&right)[i]);
        }
    }
    freya_value_release(left);
    freya_value_release(right);
    freya_vm_push(vm, freya_value_boolean(found));
}

void freya_vm_op_slice(FreyaVm *vm, uint8_t flags, FreyaSpan span,
                       int is_string) {
    FreyaValue end_value = freya_vm_pop(vm);
    FreyaValue start_value = freya_vm_pop(vm);
    FreyaValue base = freya_vm_pop(vm);
    int64_t length = is_string
                         ? (int64_t)freya_utf8_count(base.string->data,
                                                     base.string->length)
                         : (int64_t)freya_array_length(&base);
    int64_t start = (flags & 1) ? start_value.integer_value : 0;
    int64_t end = (flags & 2) ? end_value.integer_value : length;
    if (start < 0 || end < start || end > length) {
        char message[160];
        snprintf(message, sizeof message,
                 "slice bounds %lld..%lld are out of range for "
                 "length %lld",
                 (long long)start, (long long)end, (long long)length);
        freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_BOUNDS, message);
        freya_value_release(base);
        freya_vm_push(vm, freya_value_void());
        return;
    }
    if (is_string) {
        size_t start_byte = freya_utf8_offset(base.string->data,
                                              base.string->length,
                                              (size_t)start);
        size_t end_byte = freya_utf8_offset(base.string->data,
                                            base.string->length,
                                            (size_t)end);
        FreyaValue result = freya_value_string(
            base.string->data + start_byte, end_byte - start_byte);
        freya_value_release(base);
        freya_vm_push(vm, result);
    } else {
        FreyaValue result = freya_value_array((size_t)(end - start));
        int64_t i;
        for (i = start; i < end; i++) {
            result.array->items[i - start] =
                freya_value_retain(freya_array_items(&base)[i]);
        }
        freya_value_release(base);
        freya_vm_push(vm, result);
    }
}

void freya_vm_op_build_enum(FreyaVm *vm, uint16_t index, uint16_t variant) {
    FreyaValue payload = freya_vm_pop(vm);
    freya_vm_push(vm, freya_value_enum(vm->program->enums[index], variant,
                              payload));
}

void freya_vm_op_concat(FreyaVm *vm) {
    FreyaValue right = freya_vm_pop(vm);
    FreyaValue left = freya_vm_pop(vm);
    /* Append consumes both: a uniquely owned left temporary
       (refcount 1, e.g. the result of a previous concat) grows
       in place; a shared left is copied, never mutated. The
       s += x shape reaches refcount 1 through the writeback
       peek in the CONCAT case of freya_vm_execute. */
    freya_vm_push(vm, freya_value_string_append(left, right));
}

void freya_vm_op_enum_tag(FreyaVm *vm) {
    FreyaValue value = freya_vm_pop(vm);
    int64_t tag = (int64_t)value.enum_variant;
    freya_value_release(value);
    freya_vm_push(vm, freya_value_integer(tag));
}

void freya_vm_op_enum_payload(FreyaVm *vm) {
    FreyaValue value = deref_value(freya_vm_pop(vm));
    FreyaValue payload = freya_value_enum_payload_retained(&value);
    freya_value_release(value);
    freya_vm_push(vm, deref_value(payload));
}

void freya_vm_op_collection_compare(FreyaVm *vm, FreyaOpcode opcode) {
    FreyaValue right = freya_vm_pop(vm);
    FreyaValue left = freya_vm_pop(vm);
    int outcome = opcode == FREYA_OPCODE_EQ_COLLECTION
                      ? freya_vm_value_equal(&left, &right)
                      : freya_vm_collection_contains(&right, &left);
    freya_value_release(left);
    freya_value_release(right);
    freya_vm_push(vm, freya_value_boolean(outcome));
}
