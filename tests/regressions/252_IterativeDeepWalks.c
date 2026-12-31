#include <string.h>

#include "freya/gc.h"
#include "freya/value.h"
#include "unity.h"
#include "vm/internal.h"
#include "../test_util.h"

/* Regression: the deep walks other than teardown recursed
   once per nesting level. Retaining a struct, tuple, or
   slotted enum nested 200,000 levels deep overflowed the C
   stack copying it; comparing two such values overflowed
   in both the scalar enum/tuple walk and the contents
   walk, while assert_eq depth-capped at 64 and reported
   deep values unequal however identical; and sending a
   deep value over a channel was refused past depth 512,
   with serialize, materialize, and serialized-tree
   disposal all recursing behind that cap. Every walk now
   runs on an explicit heap worklist. The teeth are the
   depth: without the worklists the C-level chains below
   segfault on retain and on equality, the channel and
   thread programs fail with the depth error, and the
   assert program reports a false inequality. Order,
   identity, sharing, and cycles are pinned alongside:
   copied levels own fresh storage while shared children
   share, a single-word enum payload still inlines on
   retain, map equality stays order-insensitive, cyclic
   values compare coinductively, and a shared cyclic graph
   keeps its identity across a channel. */

#define CHAIN_DEPTH 200000

static void expect_both(const char *source, const char *expected) {
    size_t baseline = freya_runtime_live_objects();
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline,
                                   freya_runtime_live_objects(),
                                   "jit run leaked");
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status, vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, vm.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline,
                                   freya_runtime_live_objects(),
                                   "vm run leaked");
}

/* The thread program immortalizes its string literals at
   the first spawn, by design: they live until process exit
   and stay in the live-object count, so that case checks
   output only, not the baseline. */
static void expect_both_thread(const char *source,
                               const char *expected) {
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status, vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, vm.output);
}

#define NODE_PROGRAM \
    "PRIVATE STRUCTURE Node:\n" \
    "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n" \
    "\tPUBLIC MUTABLE VALUE FIELD value: integer\n" \
    "END STRUCTURE Node\n" \
    "PRIVATE FUNCTION build(IMMUTABLE VALUE depth: integer, IMMUTABLE VALUE deepest: integer) RETURNS IMMUTABLE VALUE Node:\n" \
    "\tMUTABLE VALUE VARIABLE head: Node = NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 0)\n" \
    "\tMUTABLE VALUE VARIABLE tail: Node = head\n" \
    "\tMUTABLE VALUE VARIABLE i: integer = 1\n" \
    "\tWHILE i LESS THAN depth:\n" \
    "\t\ttail.items.push(NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: CHOOSE i WHEN i LESS THAN depth - 1 OTHERWISE deepest))\n" \
    "\t\tBIND tail.items AT 0 TO tail\n" \
    "\t\tBIND i + 1 TO i\n" \
    "\tEND\n" \
    "\tRETURN head\n" \
    "END FUNCTION build\n"

void test_regression_252_iterative_deep_walks(void) {
    /* Deep enum, tuple, and struct chains at C level, where
       construction moves each level into the next instead
       of copying it: retain copies the whole chain,
       scalar and contents equality walk it, and a differing
       bottom is found only at the bottom. */
    {
        static FreyaIrEnumDecl enum_decl;
        static FreyaIrStructDecl struct_decl;
        size_t baseline = freya_runtime_live_objects();
        FreyaValue chain;
        FreyaValue copy;
        FreyaValue other;
        size_t i;
        memset(&enum_decl, 0, sizeof enum_decl);
        memset(&struct_decl, 0, sizeof struct_decl);
        struct_decl.fields.count = 1;

        chain = freya_value_enum(&enum_decl, 0,
                                 freya_value_integer(7));
        for (i = 0; i < CHAIN_DEPTH; i++) {
            chain = freya_value_enum(&enum_decl, 1, chain);
        }
        copy = freya_value_retain(chain);
        TEST_ASSERT_TRUE(copy.enum_payload != chain.enum_payload);
        TEST_ASSERT_TRUE(freya_vm_scalar_equal(&chain, &copy));
        TEST_ASSERT_TRUE(freya_vm_value_equal(&chain, &copy));
        other = freya_value_enum(&enum_decl, 0,
                                 freya_value_integer(8));
        for (i = 0; i < CHAIN_DEPTH; i++) {
            other = freya_value_enum(&enum_decl, 1, other);
        }
        TEST_ASSERT_FALSE(freya_vm_scalar_equal(&chain, &other));
        TEST_ASSERT_FALSE(freya_vm_value_equal(&chain, &other));
        freya_value_release(chain);
        freya_value_release(copy);
        freya_value_release(other);

        chain = freya_value_string("bottom", 6);
        for (i = 0; i < CHAIN_DEPTH; i++) {
            FreyaValue tuple = freya_value_tuple(1);
            tuple.tuple_fields[0] = chain;
            chain = tuple;
        }
        copy = freya_value_retain(chain);
        TEST_ASSERT_TRUE(copy.tuple_fields != chain.tuple_fields);
        TEST_ASSERT_TRUE(freya_vm_scalar_equal(&chain, &copy));
        TEST_ASSERT_TRUE(freya_vm_value_equal(&chain, &copy));
        freya_value_release(chain);
        freya_value_release(copy);

        chain = freya_value_integer(7);
        for (i = 0; i < CHAIN_DEPTH; i++) {
            FreyaValue structure = freya_value_struct(&struct_decl);
            structure.struct_fields[0] = chain;
            chain = structure;
        }
        copy = freya_value_retain(chain);
        TEST_ASSERT_TRUE(copy.struct_fields != chain.struct_fields);
        TEST_ASSERT_TRUE(freya_vm_value_equal(&chain, &copy));
        freya_value_release(chain);
        freya_value_release(copy);

        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "deep retain/equality leaked");
    }

    /* Retain identity at shallow depth: shared children
       share with one increment per edge, copied levels own
       fresh storage, a materialized single-word enum
       payload inlines into the copy, and a reference
       wrapper in an enum slot is shared as it stands. */
    {
        static FreyaIrEnumDecl enum_decl;
        static FreyaIrStructDecl struct_decl;
        size_t baseline = freya_runtime_live_objects();
        FreyaValue shared;
        FreyaValue structure;
        FreyaValue copy;
        FreyaValue wrapped;
        FreyaValue wrapped_copy;
        memset(&enum_decl, 0, sizeof enum_decl);
        memset(&struct_decl, 0, sizeof struct_decl);
        struct_decl.fields.count = 2;

        shared = freya_value_array(1);
        shared.array->items[0] = freya_value_string("kept", 4);
        structure = freya_value_struct(&struct_decl);
        structure.struct_fields[0] = freya_value_retain(shared);
        structure.struct_fields[1] = freya_value_retain(shared);
        copy = freya_value_retain(structure);
        TEST_ASSERT_TRUE(copy.struct_fields !=
                         structure.struct_fields);
        TEST_ASSERT_TRUE(copy.struct_fields[0].array == shared.array);
        TEST_ASSERT_TRUE(copy.struct_fields[1].array == shared.array);
        TEST_ASSERT_EQUAL_UINT(5, shared.array->refcount);
        freya_value_release(copy);
        TEST_ASSERT_EQUAL_UINT(3, shared.array->refcount);
        freya_value_release(structure);
        freya_value_release(shared);

        wrapped = freya_value_enum(&enum_decl, 0,
                                   freya_value_string("word", 4));
        freya_value_enum_materialize_payload(&wrapped);
        TEST_ASSERT_FALSE(freya_value_enum_is_inline(&wrapped));
        wrapped_copy = freya_value_retain(wrapped);
        TEST_ASSERT_TRUE(freya_value_enum_is_inline(&wrapped_copy));
        freya_value_release(wrapped);
        freya_value_release(wrapped_copy);

        {
            FreyaValue cell = freya_value_heap(FREYA_TYPE_REFERENCE, 1);
            cell.array->items[0] = freya_value_integer(9);
            wrapped = freya_value_enum(&enum_decl, 0, cell);
            wrapped_copy = freya_value_retain(wrapped);
            TEST_ASSERT_TRUE(wrapped_copy.enum_payload[0].array ==
                             cell.array);
            TEST_ASSERT_EQUAL_UINT(2, cell.array->refcount);
            freya_value_release(wrapped);
            freya_value_release(wrapped_copy);
        }
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "retain identity leaked");
    }

    /* Deep contents equality and assert_eq on both engines:
       identical chains compare equal however deep, and a
       chain differing only at the bottom compares unequal
       only after walking to it. */
    expect_both(
        NODE_PROGRAM
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tassert_eq(build(200000, 199999), build(200000, 199999))\n"
        "\tprint(\"equal\")\n"
        "\tassert_ne(build(200000, 199999), build(200000, -1))\n"
        "\tprint(\"unequal\")\n"
        "END FUNCTION main\n",
        "equal\nunequal\n");

    /* Deep channel copy: serialize on send, materialize on
       receive, serialized-tree disposal after both, with
       the received graph equal to a fresh chain. */
    expect_both(
        NODE_PROGRAM
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF Node = NEW Channel OF Node(capacity: unbounded)\n"
        "\tch.send(build(200000, 199999))\n"
        "\tprint(\"sent\")\n"
        "\tMATCH ch.recv():\n"
        "\t\tCASE Some(IMMUTABLE VALUE received):\n"
        "\t\t\tassert_eq(received, build(200000, 199999))\n"
        "\t\t\tprint(\"received-equal\")\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "sent\nreceived-equal\n");

    /* A queued deep tree nobody receives: dropping the
       channel disposes the serialized tree iteratively. */
    expect_both(
        NODE_PROGRAM
        "PRIVATE FUNCTION abandon() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF Node = NEW Channel OF Node(capacity: unbounded)\n"
        "\tch.send(build(200000, 199999))\n"
        "\tprint(\"queued\")\n"
        "END FUNCTION abandon\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tabandon()\n"
        "\tprint(\"disposed\")\n"
        "END FUNCTION main\n",
        "queued\ndisposed\n");

    /* Deep thread copy: the capture deep-copies into the
       worker heap and the join result deep-copies back. */
    expect_both_thread(
        NODE_PROGRAM
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE head: Node = build(200000, 199999)\n"
        "\tIMMUTABLE VALUE VARIABLE handle: JoinHandle OF Node = thread_spawn(ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE head () RETURNS IMMUTABLE VALUE Node:\n"
        "\t\tRETURN head\n"
        "\tEND)\n"
        "\tMATCH handle.join():\n"
        "\t\tCASE Success(IMMUTABLE VALUE received):\n"
        "\t\t\tassert_eq(received, head)\n"
        "\t\t\tprint(\"joined-equal\")\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE e):\n"
        "\t\t\tprint(e)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "joined-equal\n");

    /* Shared identity and cycles survive a channel: the
       two fields name one array after the crossing, and
       the node's items are that same array, so a push
       through one name is visible through every other. */
    expect_both(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE STRUCTURE Twin:\n"
        "\tPUBLIC MUTABLE VALUE FIELD a: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD b: SHARED ARRAY OF Node\n"
        "END STRUCTURE Twin\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE nodes: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 1) END AS SHARED ARRAY OF Node\n"
        "\tBIND nodes TO nodes AT 0.items\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF Twin = NEW Channel OF Twin(capacity: unbounded)\n"
        "\tch.send(NEW Twin(a: nodes, b: nodes))\n"
        "\tMATCH ch.recv():\n"
        "\t\tCASE Some(MUTABLE VALUE received):\n"
        "\t\t\treceived.a.push(NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 2))\n"
        "\t\t\tprint(received.b.count())\n"
        "\t\t\tprint(received.a AT 0.items.count())\n"
        "\t\t\tprint(received.b AT 1.value)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "2\n2\n2\n");

    /* Cyclic equality is coinductive and map equality is
       order-insensitive: two self-referential nodes compare
       equal, a cycle differs from a finite chain, and maps
       built in opposite orders compare equal while a
       differing value does not. */
    expect_both(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION cyclic() RETURNS IMMUTABLE VALUE Node:\n"
        "\tMUTABLE VALUE VARIABLE nodes: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 1) END AS SHARED ARRAY OF Node\n"
        "\tBIND nodes TO nodes AT 0.items\n"
        "\tRETURN nodes AT 0\n"
        "END FUNCTION cyclic\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tassert_eq(cyclic(), cyclic())\n"
        "\tprint(\"cycle-equal\")\n"
        "\tassert_ne(cyclic(), NEW Node(items: ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 1) END AS SHARED ARRAY OF Node, value: 1))\n"
        "\tprint(\"cycle-unequal\")\n"
        "\tIMMUTABLE VALUE VARIABLE left: Map OF string TO integer = Map OF string TO integer { \"a\": 1, \"b\": 2 }\n"
        "\tIMMUTABLE VALUE VARIABLE right: Map OF string TO integer = Map OF string TO integer { \"b\": 2, \"a\": 1 }\n"
        "\tprint(left EQUAL right)\n"
        "\tIMMUTABLE VALUE VARIABLE wrong: Map OF string TO integer = Map OF string TO integer { \"b\": 3, \"a\": 1 }\n"
        "\tprint(left EQUAL wrong)\n"
        "END FUNCTION main\n",
        "cycle-equal\ncycle-unequal\ntrue\nfalse\n");
}
