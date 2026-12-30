#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void test_spawn_join_value(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE handle: JoinHandle OF integer = thread_spawn(ANONYMOUS FUNCTION () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 40 + 2\n"
        "\tEND)\n"
        "\tMATCH handle.join():\n"
        "\t\tCASE Success(IMMUTABLE VALUE v):\n"
        "\t\t\tprint(v)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE e):\n"
        "\t\t\tprint(e)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "42\n");
}

static void test_thread_error_is_value(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE handle: JoinHandle OF integer = thread_spawn(ANONYMOUS FUNCTION () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1 END\n"
        "\t\tRETURN xs AT 7\n"
        "\tEND)\n"
        "\tMATCH handle.join():\n"
        "\t\tCASE Success(IMMUTABLE VALUE v):\n"
        "\t\t\tprint(v)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE e):\n"
        "\t\t\tprint(\"err\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMATCH handle.join():\n"
        "\t\tCASE Success(IMMUTABLE VALUE v):\n"
        "\t\t\tprint(v)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE e):\n"
        "\t\t\tprint(e)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "err\njoin handle was already joined\n");
}

static void test_channel_across_threads(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: unbounded)\n"
        "\tIMMUTABLE VALUE VARIABLE handle: JoinHandle OF integer = thread_spawn(ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE ch () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\t\tFOR IMMUTABLE VALUE i: integer IN 0..5:\n"
        "\t\t\tMATCH ch.recv():\n"
        "\t\t\t\tCASE Some(IMMUTABLE VALUE v):\n"
        "\t\t\t\t\tBIND total + v TO total\n"
        "\t\t\t\tEND\n"
        "\t\t\t\tCASE None:\n"
        "\t\t\t\t\tBIND total + 0 TO total\n"
        "\t\t\t\tEND\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tRETURN total\n"
        "\tEND)\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 1..6:\n"
        "\t\tch.send(i * 10)\n"
        "\tEND\n"
        "\tMATCH handle.join():\n"
        "\t\tCASE Success(IMMUTABLE VALUE v):\n"
        "\t\t\tprint(v)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE e):\n"
        "\t\t\tprint(e)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "150\n");
}

static void test_bounded_channel_backpressure(void) {
    /* Capacity 2 with a slow consumer: every send eventually
       lands, in order, and close drains to None. */
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: 2)\n"
        "\tIMMUTABLE VALUE VARIABLE handle: JoinHandle OF integer = thread_spawn(ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE ch () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\t\tMUTABLE VALUE VARIABLE open: boolean = TRUE\n"
        "\t\tWHILE open:\n"
        "\t\t\tMATCH ch.recv():\n"
        "\t\t\t\tCASE Some(IMMUTABLE VALUE v):\n"
        "\t\t\t\t\tBIND total + v TO total\n"
        "\t\t\t\tEND\n"
        "\t\t\t\tCASE None:\n"
        "\t\t\t\t\tBIND FALSE TO open\n"
        "\t\t\t\tEND\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tRETURN total\n"
        "\tEND)\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..100:\n"
        "\t\tch.send(i)\n"
        "\tEND\n"
        "\tch.close()\n"
        "\tprint(ch.send(1))\n"
        "\tprint(ch.is_closed())\n"
        "\tMATCH handle.join():\n"
        "\t\tCASE Success(IMMUTABLE VALUE v):\n"
        "\t\t\tprint(v)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE e):\n"
        "\t\t\tprint(e)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "false\ntrue\n4950\n");
}

static void test_many_producers(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: 16)\n"
        "\tMUTABLE VALUE VARIABLE handles: ARRAY OF (JoinHandle OF void) = ARRAY END\n"
        "\tFOR IMMUTABLE VALUE p: integer IN 0..8:\n"
        "\t\tIMMUTABLE VALUE VARIABLE base: integer = p * 1000\n"
        "\t\thandles.push(thread_spawn(ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE ch, IMMUTABLE VALUE base () RETURNS IMMUTABLE VALUE void:\n"
        "\t\t\tFOR IMMUTABLE VALUE i: integer IN 0..250:\n"
        "\t\t\t\tch.send(base + i)\n"
        "\t\t\tEND\n"
        "\t\tEND))\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE count: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..2000:\n"
        "\t\tMATCH ch.recv():\n"
        "\t\t\tCASE Some(IMMUTABLE VALUE v):\n"
        "\t\t\t\tBIND total + v TO total\n"
        "\t\t\t\tBIND count + 1 TO count\n"
        "\t\t\tEND\n"
        "\t\t\tCASE None:\n"
        "\t\t\t\tBIND count + 0 TO count\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tFOR IMMUTABLE VALUE handle: JoinHandle OF void IN handles:\n"
        "\t\thandle.join() OTHERWISE ERROR\n"
        "\tEND\n"
        "\tprint(count)\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "2000\n7249000\n");
}

static void test_deep_copy_isolation(void) {
    /* Values cross threads as deep copies: mutating the
       received array cannot touch the sender's. */
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF (ARRAY OF integer) = NEW Channel OF (ARRAY OF integer)(capacity: unbounded)\n"
        "\tIMMUTABLE VALUE VARIABLE mine: ARRAY OF integer = ARRAY 1, 2, 3 END\n"
        "\tIMMUTABLE VALUE VARIABLE handle: JoinHandle OF integer = thread_spawn(ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE ch () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tMATCH ch.recv():\n"
        "\t\t\tCASE Some(IMMUTABLE VALUE received):\n"
        "\t\t\t\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = received\n"
        "\t\t\t\tBIND 99 TO xs AT 0\n"
        "\t\t\t\tRETURN xs AT 0\n"
        "\t\t\tEND\n"
        "\t\t\tCASE None:\n"
        "\t\t\t\tRETURN -1\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\tEND)\n"
        "\tch.send(mine)\n"
        "\tMATCH handle.join():\n"
        "\t\tCASE Success(IMMUTABLE VALUE v):\n"
        "\t\t\tprint(v)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE e):\n"
        "\t\t\tprint(e)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(mine AT 0)\n"
        "END FUNCTION main\n",
        "99\n1\n");
}

static void test_future_cannot_cross(void) {
    expect_error(
        "PRIVATE ASYNCHRONOUS FUNCTION f() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF (Future OF integer) = NEW Channel OF (Future OF integer)(capacity: unbounded)\n"
        "\tprint(ch.send(f()))\n"
        "END FUNCTION main\n",
        "cannot");
}

static void test_try_recv_and_close(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: unbounded)\n"
        "\tprint(ch.try_recv().is_some())\n"
        "\tch.send(7)\n"
        "\tprint(ch.try_recv().is_some())\n"
        "\tch.close()\n"
        "\tprint(ch.recv().is_some())\n"
        "END FUNCTION main\n",
        "false\ntrue\nfalse\n");
}

static void test_join_handle_crosses_by_reference(void) {
    /* A join handle sent over a channel joins from the
       receiving thread; the native state is shared, the
       result still deep-copies back. */
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE worker: JoinHandle OF integer = thread_spawn(ANONYMOUS FUNCTION () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 42\n"
        "\tEND)\n"
        "\tIMMUTABLE VALUE VARIABLE channel: Channel OF (JoinHandle OF integer) = NEW Channel OF (JoinHandle OF integer)(capacity: 1)\n"
        "\tprint(channel.send(worker))\n"
        "\tIMMUTABLE VALUE VARIABLE joiner: JoinHandle OF integer = thread_spawn(ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE channel () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tMATCH channel.recv():\n"
        "\t\t\tCASE Some(IMMUTABLE VALUE handle):\n"
        "\t\t\t\tMATCH handle.join():\n"
        "\t\t\t\t\tCASE Success(IMMUTABLE VALUE value):\n"
        "\t\t\t\t\t\tRETURN value\n"
        "\t\t\t\t\tEND\n"
        "\t\t\t\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\t\t\t\tRETURN -1\n"
        "\t\t\t\t\tEND\n"
        "\t\t\t\tEND\n"
        "\t\t\tEND\n"
        "\t\t\tCASE None:\n"
        "\t\t\t\tRETURN -2\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\tEND)\n"
        "\tMATCH joiner.join():\n"
        "\t\tCASE Success(IMMUTABLE VALUE value):\n"
        "\t\t\tprint(value)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "true\n42\n");
}

static void test_flat_scalar_array_crossing(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE channel: Channel OF (ARRAY OF float) = NEW Channel OF (ARRAY OF float)(capacity: 1)\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF float = ARRAY END\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 1000:\n"
        "\t\txs.push(1.5)\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(channel.send(xs))\n"
        "\tMATCH channel.recv():\n"
        "\t\tCASE Some(IMMUTABLE VALUE ys):\n"
        "\t\t\tprint(ys AT 999 + 0.5)\n"
        "\t\t\tprint(len(ys))\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(-1)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "true\n2\n1000\n");
}

static void test_nontransferable_rejected_statically(void) {
    expect_error(
        "PRIVATE ASYNCHRONOUS FUNCTION f() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF (Future OF integer) = NEW Channel OF (Future OF integer)(capacity: unbounded)\n"
        "\tprint(ch.send(f()))\n"
        "END FUNCTION main\n",
        "cannot carry Future values");
    expect_error(
        "FROM std IMPORT asynchronous\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE handle: JoinHandle OF (Future OF integer) = thread_spawn(ANONYMOUS FUNCTION () RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\t\tRETURN asynchronous::sleep(1)\n"
        "\tEND)\n"
        "\tprint(handle.is_done())\n"
        "END FUNCTION main\n",
        "cannot return a Future");
}

static void test_rendezvous_channel_blocks_sender(void) {
    /* Capacity 0 is rendezvous: the send does not complete
       until a receiver takes the value. The done channel is
       empty after a sleep, then the handoff completes both. */
    expect_output(
        "FROM std IMPORT time\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: 0)\n"
        "\tIMMUTABLE VALUE VARIABLE done: Channel OF integer = NEW Channel OF integer(capacity: unbounded)\n"
        "\tIMMUTABLE VALUE VARIABLE handle: JoinHandle OF integer = thread_spawn(ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE ch, IMMUTABLE VALUE done () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tIMMUTABLE VALUE VARIABLE ok: boolean = ch.send(9)\n"
        "\t\tdone.send(1)\n"
        "\t\tIF ok:\n"
        "\t\t\tRETURN 1\n"
        "\t\tEND\n"
        "\t\tRETURN 0\n"
        "\tEND)\n"
        "\ttime::sleep_ms(100)\n"
        "\tprint(done.try_recv().is_some())\n"
        "\tprint(ch.recv().value_or(0))\n"
        "\tprint(done.recv().value_or(0))\n"
        "\tMATCH handle.join():\n"
        "\t\tCASE Success(IMMUTABLE VALUE v):\n"
        "\t\t\tprint(v)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE e):\n"
        "\t\t\tprint(e)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "false\n9\n1\n1\n");
}

static void test_rendezvous_close_fails_pending_sender(void) {
    expect_output(
        "FROM std IMPORT time\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: 0)\n"
        "\tIMMUTABLE VALUE VARIABLE handle: JoinHandle OF integer = thread_spawn(ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE ch () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tIF ch.send(5):\n"
        "\t\t\tRETURN 1\n"
        "\t\tEND\n"
        "\t\tRETURN 0\n"
        "\tEND)\n"
        "\ttime::sleep_ms(100)\n"
        "\tch.close()\n"
        "\tMATCH handle.join():\n"
        "\t\tCASE Success(IMMUTABLE VALUE v):\n"
        "\t\t\tprint(v)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE e):\n"
        "\t\t\tprint(e)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(ch.recv().is_some())\n"
        "END FUNCTION main\n",
        "0\nfalse\n");
}

static void test_unbounded_and_explicit_capacity(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE un: Channel OF integer = NEW Channel OF integer(capacity: unbounded)\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..100:\n"
        "\t\tun.send(i)\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..100:\n"
        "\t\tBIND total + un.recv().value_or(0) TO total\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tUSING MUTABLE VALUE jobs: Channel OF integer = NEW Channel OF integer(capacity: 1):\n"
        "\t\tjobs.send(3)\n"
        "\t\tprint(jobs.recv().value_or(0))\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "4950\n3\n");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = channel OF integer(0)\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "channel is not a function");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer()\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "channel capacity is explicit");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: -1)\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "channel capacity is negative");
}

static void test_select_recv_send_default_timeout(void) {
	expect_output(
		"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
		"\tIMMUTABLE VALUE VARIABLE a: Channel OF integer = NEW Channel OF integer(capacity: 1)\n"
		"\tIMMUTABLE VALUE VARIABLE b: Channel OF integer = NEW Channel OF integer(capacity: 1)\n"
		"\ta.send(10)\n"
		"\tSELECT:\n"
		"\t\tCASE IMMUTABLE VALUE value = a.recv():\n"
		"\t\t\tprint(value.value_or(-1))\n"
		"\t\tEND\n"
		"\t\tCASE IMMUTABLE VALUE value = b.recv():\n"
		"\t\t\tprint(value.value_or(-2))\n"
		"\t\tEND\n"
		"\t\tDEFAULT:\n"
		"\t\t\tprint(\"default\")\n"
		"\t\tEND\n"
		"\tEND\n"
		"\tSELECT:\n"
		"\t\tCASE IMMUTABLE VALUE value = b.recv():\n"
		"\t\t\tprint(value.value_or(-2))\n"
		"\t\tEND\n"
		"\t\tDEFAULT:\n"
		"\t\t\tprint(\"default\")\n"
		"\t\tEND\n"
		"\tEND\n"
		"\tSELECT:\n"
		"\t\tCASE IMMUTABLE VALUE ok = b.send(7):\n"
		"\t\t\tprint(ok)\n"
		"\t\tEND\n"
		"\t\tDEFAULT:\n"
		"\t\t\tprint(\"full\")\n"
		"\t\tEND\n"
		"\tEND\n"
		"\tprint(b.recv().value_or(-1))\n"
		"\tSELECT:\n"
		"\t\tCASE IMMUTABLE VALUE value = b.recv():\n"
		"\t\t\tprint(value.value_or(-2))\n"
		"\t\tEND\n"
		"\t\tCASE AFTER(20):\n"
		"\t\t\tprint(\"timeout\")\n"
		"\t\tEND\n"
		"\tEND\n"
		"\tSELECT:\n"
		"\t\tCASE AFTER(0):\n"
		"\t\t\tprint(\"after-zero\")\n"
		"\t\tEND\n"
		"\t\tDEFAULT:\n"
		"\t\t\tprint(\"default\")\n"
		"\t\tEND\n"
		"\tEND\n"
		"\tMUTABLE VALUE VARIABLE total: integer = 0\n"
		"\tFOR IMMUTABLE VALUE i: integer IN 0..4:\n"
		"\t\ta.send(i)\n"
		"\t\tSELECT:\n"
		"\t\t\tCASE IMMUTABLE VALUE value = a.recv():\n"
		"\t\t\t\tIF value.value_or(-1) EQUAL 2:\n"
		"\t\t\t\t\tCONTINUE\n"
		"\t\t\t\tEND\n"
		"\t\t\t\tBIND total + value.value_or(0) TO total\n"
		"\t\t\tEND\n"
		"\t\t\tDEFAULT:\n"
		"\t\t\t\tBIND total + 100 TO total\n"
		"\t\t\tEND\n"
		"\t\tEND\n"
		"\t\tBIND total + 1 TO total\n"
		"\tEND\n"
		"\tprint(total)\n"
		"END FUNCTION main\n",
		"10\n"
		"default\n"
		"true\n"
		"7\n"
		"timeout\n"
		"after-zero\n"
		"7\n");
}

static void test_select_closed_drained_excluded(void) {
	/* A closed channel with a queued value still delivers
	   Some; once drained the receive case leaves the wait
	   set, so default and after fire instead of a None spin.
	   A send case on the closed channel binds false. */
	expect_output(
		"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
		"\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: 2)\n"
		"\tch.send(5)\n"
		"\tch.close()\n"
		"\tSELECT:\n"
		"\t\tCASE IMMUTABLE VALUE value = ch.recv():\n"
		"\t\t\tprint(value.value_or(-1))\n"
		"\t\tEND\n"
		"\t\tDEFAULT:\n"
		"\t\t\tprint(\"default\")\n"
		"\t\tEND\n"
		"\tEND\n"
		"\tSELECT:\n"
		"\t\tCASE IMMUTABLE VALUE value = ch.recv():\n"
		"\t\t\tprint(value.value_or(-1))\n"
		"\t\tEND\n"
		"\t\tDEFAULT:\n"
		"\t\t\tprint(\"drained-default\")\n"
		"\t\tEND\n"
		"\tEND\n"
		"\tSELECT:\n"
		"\t\tCASE IMMUTABLE VALUE value = ch.recv():\n"
		"\t\t\tprint(value.value_or(-1))\n"
		"\t\tEND\n"
		"\t\tCASE AFTER(20):\n"
		"\t\t\tprint(\"drained-timeout\")\n"
		"\t\tEND\n"
		"\tEND\n"
		"\tSELECT:\n"
		"\t\tCASE IMMUTABLE VALUE ok = ch.send(1):\n"
		"\t\t\tprint(ok)\n"
		"\t\tEND\n"
		"\t\tDEFAULT:\n"
		"\t\t\tprint(\"default\")\n"
		"\t\tEND\n"
		"\tEND\n"
		"END FUNCTION main\n",
		"5\ndrained-default\ndrained-timeout\nfalse\n");
	expect_error(
		"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
		"\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: unbounded)\n"
		"\tch.close()\n"
		"\tSELECT:\n"
		"\t\tCASE IMMUTABLE VALUE value = ch.recv():\n"
		"\t\t\tprint(value.value_or(-1))\n"
		"\t\tEND\n"
		"\tEND\n"
		"END FUNCTION main\n",
		"select has no live cases");
}

static void test_select_rendezvous_pair(void) {
	/* Two selects rendezvous across threads; one select
	   holding both a send and a receive case on the same
	   rendezvous channel does not hand off to itself. */
	expect_output(
		"FROM std IMPORT time\n"
		"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
		"\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: 0)\n"
		"\tIMMUTABLE VALUE VARIABLE handle: JoinHandle OF integer = thread_spawn(ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE ch () RETURNS IMMUTABLE VALUE integer:\n"
		"\t\tMUTABLE VALUE VARIABLE got: integer = -1\n"
		"\t\tSELECT:\n"
		"\t\t\tCASE IMMUTABLE VALUE value = ch.recv():\n"
		"\t\t\t\tBIND value.value_or(-1) TO got\n"
		"\t\t\tEND\n"
		"\t\t\tCASE AFTER(2000):\n"
		"\t\t\t\tBIND -2 TO got\n"
		"\t\t\tEND\n"
		"\t\tEND\n"
		"\t\tRETURN got\n"
		"\tEND)\n"
		"\ttime::sleep_ms(50)\n"
		"\tSELECT:\n"
		"\t\tCASE IMMUTABLE VALUE ok = ch.send(44):\n"
		"\t\t\tprint(ok)\n"
		"\t\tEND\n"
		"\t\tCASE AFTER(2000):\n"
		"\t\t\tprint(\"timeout\")\n"
		"\t\tEND\n"
		"\tEND\n"
		"\tMATCH handle.join():\n"
		"\t\tCASE Success(IMMUTABLE VALUE v):\n"
		"\t\t\tprint(v)\n"
		"\t\tEND\n"
		"\t\tCASE Failure(IMMUTABLE VALUE e):\n"
		"\t\t\tprint(e)\n"
		"\t\tEND\n"
		"\tEND\n"
		"\tSELECT:\n"
		"\t\tCASE IMMUTABLE VALUE _ = ch.recv():\n"
		"\t\t\tprint(\"self\")\n"
		"\t\tEND\n"
		"\t\tCASE IMMUTABLE VALUE ok = ch.send(1):\n"
		"\t\t\tprint(ok)\n"
		"\t\tEND\n"
		"\t\tDEFAULT:\n"
		"\t\t\tprint(\"self-default\")\n"
		"\t\tEND\n"
		"\tEND\n"
		"END FUNCTION main\n",
		"true\n44\nself-default\n");
}

static void test_select_diagnostics(void) {
	expect_error(
		"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
		"\tSELECT:\n"
		"\t\tDEFAULT:\n"
		"\t\t\tprint(1)\n"
		"\t\tEND\n"
		"\t\tDEFAULT:\n"
		"\t\t\tprint(2)\n"
		"\t\tEND\n"
		"\tEND\n"
		"END FUNCTION main\n",
		"at most one default");
	expect_error(
		"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
		"\tSELECT:\n"
		"\tEND\n"
		"END FUNCTION main\n",
		"needs at least one case");
	expect_error(
		"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
		"\tIMMUTABLE VALUE VARIABLE x: integer = 1\n"
		"\tSELECT:\n"
		"\t\tCASE IMMUTABLE VALUE value = x.recv():\n"
		"\t\t\tprint(1)\n"
		"\t\tEND\n"
		"\tEND\n"
		"END FUNCTION main\n",
		"needs a Channel OF T");
	expect_error(
		"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
		"\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: unbounded)\n"
		"\tSELECT:\n"
		"\t\tCASE IMMUTABLE VALUE ok = ch.send(\"s\"):\n"
		"\t\t\tprint(ok)\n"
		"\t\tEND\n"
		"\tEND\n"
		"END FUNCTION main\n",
		"select send type mismatch");
	expect_error(
		"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
		"\tSELECT:\n"
		"\t\tCASE AFTER(\"x\"):\n"
		"\t\t\tprint(1)\n"
		"\t\tEND\n"
		"\tEND\n"
		"END FUNCTION main\n",
		"after duration must be integer");
	expect_error(
		"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
		"\tSELECT:\n"
		"\t\tCASE AFTER(-1):\n"
		"\t\t\tprint(1)\n"
		"\t\tEND\n"
		"\tEND\n"
		"END FUNCTION main\n",
		"select after duration is negative");
	expect_error(
		"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
		"\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: unbounded)\n"
		"\tSELECT:\n"
		"\t\tCASE IMMUTABLE VALUE value = ch.peek():\n"
		"\t\t\tprint(1)\n"
		"\t\tEND\n"
		"\tEND\n"
		"END FUNCTION main\n",
		"a select case waits on");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_spawn_join_value);
    RUN_TEST(test_thread_error_is_value);
    RUN_TEST(test_channel_across_threads);
    RUN_TEST(test_bounded_channel_backpressure);
    RUN_TEST(test_many_producers);
    RUN_TEST(test_deep_copy_isolation);
    RUN_TEST(test_future_cannot_cross);
    RUN_TEST(test_try_recv_and_close);
    RUN_TEST(test_join_handle_crosses_by_reference);
    RUN_TEST(test_flat_scalar_array_crossing);
    RUN_TEST(test_nontransferable_rejected_statically);
    RUN_TEST(test_rendezvous_channel_blocks_sender);
    RUN_TEST(test_rendezvous_close_fails_pending_sender);
    RUN_TEST(test_unbounded_and_explicit_capacity);
    RUN_TEST(test_select_recv_send_default_timeout);
    RUN_TEST(test_select_closed_drained_excluded);
    RUN_TEST(test_select_rendezvous_pair);
    RUN_TEST(test_select_diagnostics);
    return UNITY_END();
}
