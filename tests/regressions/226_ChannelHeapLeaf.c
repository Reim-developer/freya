#include <string.h>

#include "freya/jit.h"
#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a heap leaf channel value (string, flat scalar
   array, channel or join handle, and the sized scalars and
   range beside integer/boolean/float/character) allocated a
   serialized tree node per transfer, copied its bytes into
   the tree, and copied them again into the receiver heap.
   Leaves now cross with no tree node (a string or flat
   array as one transit block the receiver heap adopts),
   and a value graph still serializes with sharing, cycles,
   and native references preserved. The bounds below are
   counts, not clocks: serial nodes over leaf transfers,
   and channel primitive polls over a receiver-first
   rendezvous, which costs the same polls as sender-first
   and keeps the strict order - the receiver takes the
   value before the sender completes. */

static void expect_program(const char *source, const char *output,
                           int leaf_only, size_t poll_bound) {
    size_t baseline = freya_runtime_live_objects();
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status, vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(output, jit.output);
    if (leaf_only) {
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            0, jit.stats.channel_serial_nodes,
            "leaf channel transfers allocated serial nodes");
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            0, vm.stats.channel_serial_nodes,
            "leaf channel transfers allocated serial nodes");
    } else {
        TEST_ASSERT_TRUE_MESSAGE(
            jit.stats.channel_serial_nodes > 0,
            "graph channel transfer allocated no serial nodes");
    }
    if (poll_bound > 0) {
        TEST_ASSERT_TRUE_MESSAGE(
            jit.stats.channel_primitive_polls <= poll_bound,
            "receiver-first rendezvous poll count grew");
        TEST_ASSERT_TRUE_MESSAGE(
            vm.stats.channel_primitive_polls <= poll_bound,
            "receiver-first rendezvous poll count grew");
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "channel transfers leaked heap objects");
}

void test_regression_226_channel_heap_leaf(void) {
    /* Leaf transfers in a loop: string, flat array, and a
       channel handle. The received string is appended to
       (adopted capacity, then growth past it) and the
       received array is mutated and pushed to, while the
       sender values stay unchanged. Sized scalars and a
       range cross once each, an empty array crosses as a
       leaf whatever its element type, and a string and a
       flat array past the largest pool class cross and
       grow on the receiving side. */
    expect_program(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE strings: Channel OF string = NEW Channel OF string(capacity: 1)\n"
        "\tIMMUTABLE VALUE VARIABLE arrays: Channel OF (ARRAY OF integer) = NEW Channel OF (ARRAY OF integer)(capacity: 1)\n"
        "\tIMMUTABLE VALUE VARIABLE handles: Channel OF (Channel OF integer) = NEW Channel OF (Channel OF integer)(capacity: 1)\n"
        "\tIMMUTABLE VALUE VARIABLE inner: Channel OF integer = NEW Channel OF integer(capacity: 1)\n"
        "\tIMMUTABLE VALUE VARIABLE payload: string = \"hello rendezvous channel payload\"\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, 2, 3 END\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 200:\n"
        "\t\tstrings.send(payload)\n"
        "\t\tMUTABLE VALUE VARIABLE got: string = strings.recv().value_or(\"x\")\n"
        "\t\tBIND got + \"!\" TO got\n"
        "\t\tBIND total + got.byte_len() TO total\n"
        "\t\tarrays.send(xs)\n"
        "\t\tMUTABLE VALUE VARIABLE ys: ARRAY OF integer = arrays.recv().value_or(ARRAY END)\n"
        "\t\tBIND 99 TO ys AT 0\n"
        "\t\tys.push(4)\n"
        "\t\tBIND total + (ys AT 0) + len(ys) TO total\n"
        "\t\thandles.send(inner)\n"
        "\t\tMATCH handles.recv():\n"
        "\t\t\tCASE Some(IMMUTABLE VALUE handle):\n"
        "\t\t\t\thandle.send(7)\n"
        "\t\t\t\tBIND total + inner.recv().value_or(-1) TO total\n"
        "\t\t\tEND\n"
        "\t\t\tCASE None:\n"
        "\t\t\t\tBIND total - 1000 TO total\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(payload)\n"
        "\tprint(xs AT 0)\n"
        "\tprint(len(xs))\n"
        "\tIMMUTABLE VALUE VARIABLE u32s: Channel OF u32 = NEW Channel OF u32(capacity: 1)\n"
        "\tIMMUTABLE VALUE VARIABLE i32s: Channel OF i32 = NEW Channel OF i32(capacity: 1)\n"
        "\tIMMUTABLE VALUE VARIABLE u64s: Channel OF u64 = NEW Channel OF u64(capacity: 1)\n"
        "\tIMMUTABLE VALUE VARIABLE f32s: Channel OF f32 = NEW Channel OF f32(capacity: 1)\n"
        "\tIMMUTABLE VALUE VARIABLE ranges: Channel OF range = NEW Channel OF range(capacity: 1)\n"
        "\tu32s.send(7u32)\n"
        "\ti32s.send(-3i32)\n"
        "\tu64s.send(9u64)\n"
        "\tf32s.send(1.5f32)\n"
        "\tranges.send(1..5)\n"
        "\tprint(u32s.recv().value_or(0u32))\n"
        "\tprint(i32s.recv().value_or(0i32))\n"
        "\tprint(u64s.recv().value_or(0u64))\n"
        "\tprint(f32s.recv().value_or(0.0f32))\n"
        "\tprint(len(ranges.recv().value_or(0..0)))\n"
        "\tIMMUTABLE VALUE VARIABLE empty: Channel OF (ARRAY OF string) = NEW Channel OF (ARRAY OF string)(capacity: 1)\n"
        "\tMUTABLE VALUE VARIABLE none: ARRAY OF string = ARRAY END\n"
        "\tempty.send(none)\n"
        "\tMUTABLE VALUE VARIABLE drained: ARRAY OF string = empty.recv().value_or(ARRAY \"x\" END)\n"
        "\tprint(len(drained))\n"
        "\tdrained.push(\"y\")\n"
        "\tprint(len(drained))\n"
        "\tprint(len(none))\n"
        "\tstrings.send(\"a\\0b\")\n"
        "\tprint(strings.recv().value_or(\"x\").byte_len())\n"
        "\tMUTABLE VALUE VARIABLE big: string = \"x\"\n"
        "\tBIND 0 TO i\n"
        "\tWHILE i LESS THAN 200:\n"
        "\t\tBIND big + \"x\" TO big\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tstrings.send(big)\n"
        "\tMUTABLE VALUE VARIABLE big_got: string = strings.recv().value_or(\"x\")\n"
        "\tBIND big_got + \"y\" TO big_got\n"
        "\tprint(big_got.byte_len())\n"
        "\tprint(big.byte_len())\n"
        "\tMUTABLE VALUE VARIABLE wide: ARRAY OF integer = ARRAY END\n"
        "\tBIND 0 TO i\n"
        "\tWHILE i LESS THAN 200:\n"
        "\t\twide.push(i)\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tarrays.send(wide)\n"
        "\tMUTABLE VALUE VARIABLE wide_got: ARRAY OF integer = arrays.recv().value_or(ARRAY END)\n"
        "\twide_got.push(200)\n"
        "\tprint(len(wide_got))\n"
        "\tprint(wide_got AT 200)\n"
        "\tprint(len(wide))\n"
        "END FUNCTION main\n",
        "28600\n"
        "hello rendezvous channel payload\n"
        "1\n"
        "3\n"
        "7\n"
        "-3\n"
        "9\n"
        "1.5\n"
        "4\n"
        "0\n"
        "1\n"
        "0\n"
        "3\n"
        "202\n"
        "201\n"
        "201\n"
        "200\n"
        "200\n",
        1, 0);

    /* A value graph still serializes: a cycle through the
       channel, sharing inside one graph, a channel and a
       string nested in a structure, and sender mutation
       after send invisible to the receiver. */
    expect_program(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE STRUCTURE SharedPair:\n"
        "\tPUBLIC MUTABLE VALUE FIELD left: SHARED ARRAY OF integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD right: SHARED ARRAY OF integer\n"
        "END STRUCTURE SharedPair\n"
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD channel: Channel OF integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD name: string\n"
        "END STRUCTURE Holder\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE a: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 1) END AS SHARED ARRAY OF Node\n"
        "\tMUTABLE VALUE VARIABLE b: SHARED ARRAY OF Node = ARRAY NEW Node(items: a, value: 2) END AS SHARED ARRAY OF Node\n"
        "\tBIND b TO a AT 0.items\n"
        "\tIMMUTABLE VALUE VARIABLE nodes: Channel OF (SHARED ARRAY OF Node) = NEW Channel OF (SHARED ARRAY OF Node)(capacity: 1)\n"
        "\tnodes.send(a)\n"
        "\tBIND 99 TO a AT 0.value\n"
        "\tMATCH nodes.recv():\n"
        "\t\tCASE Some(IMMUTABLE VALUE got):\n"
        "\t\t\tprint(got AT 0.value)\n"
        "\t\t\tprint(got AT 0.items AT 0.value)\n"
        "\t\t\tprint(got AT 0.items AT 0.items AT 0.value)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(-1)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE shared: SHARED ARRAY OF integer = ARRAY 1, 2 END AS SHARED ARRAY OF integer\n"
        "\tIMMUTABLE VALUE VARIABLE pairs: Channel OF SharedPair = NEW Channel OF SharedPair(capacity: 1)\n"
        "\tpairs.send(NEW SharedPair(left: shared, right: shared))\n"
        "\tMATCH pairs.recv():\n"
        "\t\tCASE Some(MUTABLE VALUE shared_pair):\n"
        "\t\t\tBIND 99 TO shared_pair.left AT 0\n"
        "\t\t\tprint(shared_pair.right AT 0)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(-1)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(shared AT 0)\n"
        "\tIMMUTABLE VALUE VARIABLE inner: Channel OF integer = NEW Channel OF integer(capacity: 1)\n"
        "\tIMMUTABLE VALUE VARIABLE holders: Channel OF Holder = NEW Channel OF Holder(capacity: 1)\n"
        "\tholders.send(NEW Holder(channel: inner, name: \"nested\"))\n"
        "\tMATCH holders.recv():\n"
        "\t\tCASE Some(IMMUTABLE VALUE holder):\n"
        "\t\t\tprint(holder.name)\n"
        "\t\t\tholder.channel.send(5)\n"
        "\t\t\tprint(inner.recv().value_or(-1))\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(-1)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "1\n"
        "2\n"
        "1\n"
        "99\n"
        "1\n"
        "nested\n"
        "5\n",
        0, 0);

    /* Receiver-before-sender rendezvous: the consumer task
       waits first, then the sender loop parks as a pending
       send per transfer until the consumer takes it. Four
       primitive polls per transfer (send begin, send taken,
       receive wait, receive take) plus a small constant is
       the bound, the same as sender-first; completing the
       sender at the AWAIT point instead would print "sent"
       before "got" in the single transfer after the loop,
       breaking the rendezvous order. String payloads keep
       the leaf path in the same program. */
    expect_program(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION consumer(IMMUTABLE VALUE channel: Channel OF string, IMMUTABLE VALUE count: integer) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN count:\n"
        "\t\tMATCH AWAIT asynchronous::recv OF string(channel):\n"
        "\t\t\tCASE Some(IMMUTABLE VALUE value):\n"
        "\t\t\t\tBIND total + value.byte_len() TO total\n"
        "\t\t\tEND\n"
        "\t\t\tCASE None:\n"
        "\t\t\t\tRETURN -1\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION consumer\n"
        "PRIVATE ASYNCHRONOUS FUNCTION waiter_fn(IMMUTABLE VALUE channel: Channel OF string) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tIMMUTABLE VALUE VARIABLE value: Maybe OF string = AWAIT asynchronous::recv OF string(channel)\n"
        "\tprint(\"got\")\n"
        "\tRETURN value.value_or(\"x\").byte_len()\n"
        "END FUNCTION waiter_fn\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tIMMUTABLE VALUE VARIABLE channel: Channel OF string = NEW Channel OF string(capacity: 0)\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = spawn_task(consumer(channel, 200))\n"
        "\tAWAIT asynchronous::yield_now()\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 200:\n"
        "\t\tAWAIT asynchronous::send OF string(channel, \"payload\")\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE total: integer = AWAIT task\n"
        "\tIMMUTABLE VALUE VARIABLE single: Channel OF string = NEW Channel OF string(capacity: 0)\n"
        "\tIMMUTABLE VALUE VARIABLE waiter: Task OF integer = spawn_task(waiter_fn(single))\n"
        "\tAWAIT asynchronous::yield_now()\n"
        "\tAWAIT asynchronous::send OF string(single, \"payload\")\n"
        "\tprint(\"sent\")\n"
        "\tprint(AWAIT waiter)\n"
        "\tRETURN total\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(run()))\n"
        "END FUNCTION main\n",
        "got\n"
        "sent\n"
        "7\n"
        "1400\n",
        1, 4 * 201 + 16);

    /* Cancellation, close, promotion, and select disposal of
       leaf values: a cancelled rendezvous string sender
       delivers nothing, a pending sender on a full bounded
       channel promotes after a receive, closing fails a
       pending sender while queued leaves still drain, and
       a select send with no receiver takes the default and
       queues nothing. */
    expect_program(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION sender(IMMUTABLE VALUE channel: Channel OF string, IMMUTABLE VALUE value: string) RETURNS IMMUTABLE VALUE Future OF boolean:\n"
        "\tRETURN AWAIT asynchronous::send OF string(channel, value)\n"
        "END FUNCTION sender\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tIMMUTABLE VALUE VARIABLE rendezvous: Channel OF string = NEW Channel OF string(capacity: 0)\n"
        "\tIMMUTABLE VALUE VARIABLE blocked: Task OF boolean = spawn_task(sender(rendezvous, \"lost\"))\n"
        "\tAWAIT asynchronous::yield_now()\n"
        "\tprint(blocked.cancel())\n"
        "\tdetach_task(blocked)\n"
        "\tAWAIT asynchronous::yield_now()\n"
        "\tprint(rendezvous.try_recv().is_some())\n"
        "\tIMMUTABLE VALUE VARIABLE bounded: Channel OF string = NEW Channel OF string(capacity: 1)\n"
        "\tprint(bounded.send(\"first\"))\n"
        "\tIMMUTABLE VALUE VARIABLE pending: Task OF boolean = spawn_task(sender(bounded, \"second\"))\n"
        "\tAWAIT asynchronous::yield_now()\n"
        "\tprint(bounded.recv().value_or(\"x\"))\n"
        "\tprint(AWAIT pending)\n"
        "\tprint(bounded.recv().value_or(\"x\"))\n"
        "\tIMMUTABLE VALUE VARIABLE closing: Channel OF string = NEW Channel OF string(capacity: 1)\n"
        "\tprint(closing.send(\"queued\"))\n"
        "\tIMMUTABLE VALUE VARIABLE failed: Task OF boolean = spawn_task(sender(closing, \"dropped\"))\n"
        "\tAWAIT asynchronous::yield_now()\n"
        "\tclosing.close()\n"
        "\tprint(AWAIT failed)\n"
        "\tprint(closing.recv().value_or(\"x\"))\n"
        "\tprint(closing.recv().is_some())\n"
        "\tprint(closing.send(\"late\"))\n"
        "\tSELECT:\n"
        "\t\tCASE IMMUTABLE VALUE ok = rendezvous.send(\"nobody\"):\n"
        "\t\t\tprint(ok)\n"
        "\t\tEND\n"
        "\t\tDEFAULT:\n"
        "\t\t\tprint(\"default\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(rendezvous.try_recv().is_some())\n"
        "\tRETURN 3\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(run()))\n"
        "END FUNCTION main\n",
        "true\n"
        "false\n"
        "true\n"
        "first\n"
        "true\n"
        "second\n"
        "true\n"
        "false\n"
        "queued\n"
        "false\n"
        "false\n"
        "default\n"
        "false\n"
        "3\n",
        1, 0);

    /* Cross-thread leaf isolation: the worker sends a string
       and a flat array over rendezvous channels; the main
       thread appends to and mutates the received values,
       and the worker reports its own values unchanged. A
       join handle crosses as a leaf and joins on the
       receiving side. */
    {
        RunResult jit = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE strings: Channel OF string = NEW Channel OF string(capacity: 0)\n"
            "\tIMMUTABLE VALUE VARIABLE arrays: Channel OF (ARRAY OF integer) = NEW Channel OF (ARRAY OF integer)(capacity: 0)\n"
            "\tIMMUTABLE VALUE VARIABLE worker: JoinHandle OF integer = thread_spawn(ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE strings, IMMUTABLE VALUE arrays () RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tMUTABLE VALUE VARIABLE payload: string = \"from worker\"\n"
            "\t\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, 2, 3 END\n"
            "\t\tstrings.send(payload)\n"
            "\t\tarrays.send(xs)\n"
            "\t\tRETURN payload.byte_len() + (xs AT 0) + len(xs)\n"
            "\tEND)\n"
            "\tMUTABLE VALUE VARIABLE got: string = strings.recv().value_or(\"x\")\n"
            "\tBIND got + \"!\" TO got\n"
            "\tprint(got)\n"
            "\tMUTABLE VALUE VARIABLE ys: ARRAY OF integer = arrays.recv().value_or(ARRAY END)\n"
            "\tBIND 99 TO ys AT 0\n"
            "\tys.push(4)\n"
            "\tprint(ys AT 0)\n"
            "\tprint(len(ys))\n"
            "\tprint(worker.join().value_or(-1))\n"
            "\tIMMUTABLE VALUE VARIABLE inner_worker: JoinHandle OF integer = thread_spawn(ANONYMOUS FUNCTION () RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tRETURN 42\n"
            "\tEND)\n"
            "\tIMMUTABLE VALUE VARIABLE handles: Channel OF (JoinHandle OF integer) = NEW Channel OF (JoinHandle OF integer)(capacity: 1)\n"
            "\tprint(handles.send(inner_worker))\n"
            "\tMATCH handles.recv():\n"
            "\t\tCASE Some(IMMUTABLE VALUE handle):\n"
            "\t\t\tprint(handle.join().value_or(-1))\n"
            "\t\tEND\n"
            "\t\tCASE None:\n"
            "\t\t\tprint(-1)\n"
            "\t\tEND\n"
            "\tEND\n"
            "END FUNCTION main\n",
            1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                      jit.diagnostics);
        TEST_ASSERT_EQUAL_STRING(
            "from worker!\n"
            "99\n"
            "4\n"
            "15\n"
            "true\n"
            "42\n",
            jit.output);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            0, jit.stats.channel_serial_nodes,
            "cross-thread leaf transfers allocated serial nodes");
    }
}
