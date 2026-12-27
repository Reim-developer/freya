#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void test_spawn_join_value(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tvariable handle: JoinHandle<integer> = thread_spawn("
        "anonymous function () returns integer:\n"
        "\t\treturn 40 + 2\n"
        "\tend)\n"
        "\tmatch handle.join():\n"
        "\t\tcase Success(v):\n"
        "\t\t\tprint(v)\n"
        "\t\tend\n"
        "\t\tcase Failure(e):\n"
        "\t\t\tprint(e)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "42\n");
}

static void test_thread_error_is_value(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tvariable handle: JoinHandle<integer> = thread_spawn("
        "anonymous function () returns integer:\n"
        "\t\tvariable xs: integer[] = [1]\n"
        "\t\treturn xs[7]\n"
        "\tend)\n"
        "\tmatch handle.join():\n"
        "\t\tcase Success(v):\n"
        "\t\t\tprint(v)\n"
        "\t\tend\n"
        "\t\tcase Failure(e):\n"
        "\t\t\tprint(\"err\")\n"
        "\t\tend\n"
        "\tend\n"
        "\tmatch handle.join():\n"
        "\t\tcase Success(v):\n"
        "\t\t\tprint(v)\n"
        "\t\tend\n"
        "\t\tcase Failure(e):\n"
        "\t\t\tprint(e)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "err\njoin handle was already joined\n");
}

static void test_channel_across_threads(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tvariable ch: Channel<integer> = new Channel<integer>(capacity: unbounded)\n"
        "\tvariable handle: JoinHandle<integer> = thread_spawn("
        "anonymous function [capture ch] () returns integer:\n"
        "\t\tmutable variable total: integer = 0\n"
        "\t\tfor i: integer in 0..5:\n"
        "\t\t\tmatch ch.recv():\n"
        "\t\t\t\tcase Some(v):\n"
        "\t\t\t\t\ttotal += v\n"
        "\t\t\t\tend\n"
        "\t\t\t\tcase None:\n"
        "\t\t\t\t\ttotal += 0\n"
        "\t\t\t\tend\n"
        "\t\t\tend\n"
        "\t\tend\n"
        "\t\treturn total\n"
        "\tend)\n"
        "\tfor i: integer in 1..6:\n"
        "\t\tch.send(i * 10)\n"
        "\tend\n"
        "\tmatch handle.join():\n"
        "\t\tcase Success(v):\n"
        "\t\t\tprint(v)\n"
        "\t\tend\n"
        "\t\tcase Failure(e):\n"
        "\t\t\tprint(e)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "150\n");
}

static void test_bounded_channel_backpressure(void) {
    /* Capacity 2 with a slow consumer: every send eventually
       lands, in order, and close drains to None. */
    expect_output(
        "private function main() returns void:\n"
        "\tvariable ch: Channel<integer> = new Channel<integer>(capacity: 2)\n"
        "\tvariable handle: JoinHandle<integer> = thread_spawn("
        "anonymous function [capture ch] () returns integer:\n"
        "\t\tmutable variable total: integer = 0\n"
        "\t\tmutable variable open: boolean = true\n"
        "\t\twhile open:\n"
        "\t\t\tmatch ch.recv():\n"
        "\t\t\t\tcase Some(v):\n"
        "\t\t\t\t\ttotal += v\n"
        "\t\t\t\tend\n"
        "\t\t\t\tcase None:\n"
        "\t\t\t\t\topen = false\n"
        "\t\t\t\tend\n"
        "\t\t\tend\n"
        "\t\tend\n"
        "\t\treturn total\n"
        "\tend)\n"
        "\tfor i: integer in 0..100:\n"
        "\t\tch.send(i)\n"
        "\tend\n"
        "\tch.close()\n"
        "\tprint(ch.send(1))\n"
        "\tprint(ch.is_closed())\n"
        "\tmatch handle.join():\n"
        "\t\tcase Success(v):\n"
        "\t\t\tprint(v)\n"
        "\t\tend\n"
        "\t\tcase Failure(e):\n"
        "\t\t\tprint(e)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "false\ntrue\n4950\n");
}

static void test_many_producers(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tvariable ch: Channel<integer> = new Channel<integer>(capacity: 16)\n"
        "\tmutable variable handles: JoinHandle<void>[] = []\n"
        "\tfor p: integer in 0..8:\n"
        "\t\tvariable base: integer = p * 1000\n"
        "\t\thandles.push(thread_spawn(anonymous function [capture ch, base] () returns void:\n"
        "\t\t\tfor i: integer in 0..250:\n"
        "\t\t\t\tch.send(base + i)\n"
        "\t\t\tend\n"
        "\t\tend))\n"
        "\tend\n"
        "\tmutable variable total: integer = 0\n"
        "\tmutable variable count: integer = 0\n"
        "\tfor i: integer in 0..2000:\n"
        "\t\tmatch ch.recv():\n"
        "\t\t\tcase Some(v):\n"
        "\t\t\t\ttotal += v\n"
        "\t\t\t\tcount += 1\n"
        "\t\t\tend\n"
        "\t\t\tcase None:\n"
        "\t\t\t\tcount += 0\n"
        "\t\t\tend\n"
        "\t\tend\n"
        "\tend\n"
        "\tfor handle: JoinHandle<void> in handles:\n"
        "\t\thandle.join() otherwise error\n"
        "\tend\n"
        "\tprint(count)\n"
        "\tprint(total)\n"
        "end\n",
        "2000\n7249000\n");
}

static void test_deep_copy_isolation(void) {
    /* Values cross threads as deep copies: mutating the
       received array cannot touch the sender's. */
    expect_output(
        "private function main() returns void:\n"
        "\tvariable ch: Channel<integer[]> = new Channel<integer[]>(capacity: unbounded)\n"
        "\tvariable mine: integer[] = [1, 2, 3]\n"
        "\tvariable handle: JoinHandle<integer> = thread_spawn("
        "anonymous function [capture ch] () returns integer:\n"
        "\t\tmatch ch.recv():\n"
        "\t\t\tcase Some(received):\n"
        "\t\t\t\tmutable variable xs: integer[] = received\n"
        "\t\t\t\txs[0] = 99\n"
        "\t\t\t\treturn xs[0]\n"
        "\t\t\tend\n"
        "\t\t\tcase None:\n"
        "\t\t\t\treturn -1\n"
        "\t\t\tend\n"
        "\t\tend\n"
        "\tend)\n"
        "\tch.send(mine)\n"
        "\tmatch handle.join():\n"
        "\t\tcase Success(v):\n"
        "\t\t\tprint(v)\n"
        "\t\tend\n"
        "\t\tcase Failure(e):\n"
        "\t\t\tprint(e)\n"
        "\t\tend\n"
        "\tend\n"
        "\tprint(mine[0])\n"
        "end\n",
        "99\n1\n");
}

static void test_future_cannot_cross(void) {
    expect_error(
        "private asynchronous function f() returns Future<integer>:\n"
        "\treturn 1\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable ch: Channel<Future<integer>> = "
        "new Channel<Future<integer>>(capacity: unbounded)\n"
        "\tprint(ch.send(f()))\n"
        "end\n",
        "cannot");
}

static void test_try_recv_and_close(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tvariable ch: Channel<integer> = new Channel<integer>(capacity: unbounded)\n"
        "\tprint(ch.try_recv().is_some())\n"
        "\tch.send(7)\n"
        "\tprint(ch.try_recv().is_some())\n"
        "\tch.close()\n"
        "\tprint(ch.recv().is_some())\n"
        "end\n",
        "false\ntrue\nfalse\n");
}

static void test_join_handle_crosses_by_reference(void) {
    /* A join handle sent over a channel joins from the
       receiving thread; the native state is shared, the
       result still deep-copies back. */
    expect_output(
        "private function main() returns void:\n"
        "\tvariable worker: JoinHandle<integer> = thread_spawn(anonymous function () returns integer:\n"
        "\t\treturn 42\n"
        "\tend)\n"
        "\tvariable channel: Channel<JoinHandle<integer>> = new Channel<JoinHandle<integer>>(capacity: 1)\n"
        "\tprint(channel.send(worker))\n"
        "\tvariable joiner: JoinHandle<integer> = thread_spawn(anonymous function [capture channel] () returns integer:\n"
        "\t\tmatch channel.recv():\n"
        "\t\t\tcase Some(handle):\n"
        "\t\t\t\tmatch handle.join():\n"
        "\t\t\t\t\tcase Success(value):\n"
        "\t\t\t\t\t\treturn value\n"
        "\t\t\t\t\tend\n"
        "\t\t\t\t\tcase Failure(message):\n"
        "\t\t\t\t\t\treturn -1\n"
        "\t\t\t\t\tend\n"
        "\t\t\t\tend\n"
        "\t\t\tend\n"
        "\t\t\tcase None:\n"
        "\t\t\t\treturn -2\n"
        "\t\t\tend\n"
        "\t\tend\n"
        "\tend)\n"
        "\tmatch joiner.join():\n"
        "\t\tcase Success(value):\n"
        "\t\t\tprint(value)\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "true\n42\n");
}

static void test_flat_scalar_array_crossing(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tvariable channel: Channel<float[]> = new Channel<float[]>(capacity: 1)\n"
        "\tmutable variable xs: float[] = []\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < 1000:\n"
        "\t\txs.push(1.5)\n"
        "\t\ti += 1\n"
        "\tend\n"
        "\tprint(channel.send(xs))\n"
        "\tmatch channel.recv():\n"
        "\t\tcase Some(ys):\n"
        "\t\t\tprint(ys[999] + 0.5)\n"
        "\t\t\tprint(len(ys))\n"
        "\t\tend\n"
        "\t\tcase None:\n"
        "\t\t\tprint(-1)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "true\n2\n1000\n");
}

static void test_nontransferable_rejected_statically(void) {
    expect_error(
        "private asynchronous function f() returns Future<integer>:\n"
        "\treturn 1\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable ch: Channel<Future<integer>> = new Channel<Future<integer>>(capacity: unbounded)\n"
        "\tprint(ch.send(f()))\n"
        "end\n",
        "cannot carry Future values");
    expect_error(
        "import std::asynchronous from std as asynchronous\n"
        "private function main() returns void:\n"
        "\tvariable handle: JoinHandle<Future<integer>> = thread_spawn(anonymous function () returns Future<integer>:\n"
        "\t\treturn asynchronous::sleep(1)\n"
        "\tend)\n"
        "\tprint(handle.is_done())\n"
        "end\n",
        "cannot return a Future");
}

static void test_rendezvous_channel_blocks_sender(void) {
    /* Capacity 0 is rendezvous: the send does not complete
       until a receiver takes the value. The done channel is
       empty after a sleep, then the handoff completes both. */
    expect_output(
        "import std::time from std as time\n"
        "private function main() returns void:\n"
        "\tvariable ch: Channel<integer> = new Channel<integer>(capacity: 0)\n"
        "\tvariable done: Channel<integer> = new Channel<integer>(capacity: unbounded)\n"
        "\tvariable handle: JoinHandle<integer> = thread_spawn(anonymous function [capture ch, done] () returns integer:\n"
        "\t\tvariable ok: boolean = ch.send(9)\n"
        "\t\tdone.send(1)\n"
        "\t\tif ok:\n"
        "\t\t\treturn 1\n"
        "\t\tend\n"
        "\t\treturn 0\n"
        "\tend)\n"
        "\ttime::sleep_ms(100)\n"
        "\tprint(done.try_recv().is_some())\n"
        "\tprint(ch.recv().value_or(0))\n"
        "\tprint(done.recv().value_or(0))\n"
        "\tmatch handle.join():\n"
        "\t\tcase Success(v):\n"
        "\t\t\tprint(v)\n"
        "\t\tend\n"
        "\t\tcase Failure(e):\n"
        "\t\t\tprint(e)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "false\n9\n1\n1\n");
}

static void test_rendezvous_close_fails_pending_sender(void) {
    expect_output(
        "import std::time from std as time\n"
        "private function main() returns void:\n"
        "\tvariable ch: Channel<integer> = new Channel<integer>(capacity: 0)\n"
        "\tvariable handle: JoinHandle<integer> = thread_spawn(anonymous function [capture ch] () returns integer:\n"
        "\t\tif ch.send(5):\n"
        "\t\t\treturn 1\n"
        "\t\tend\n"
        "\t\treturn 0\n"
        "\tend)\n"
        "\ttime::sleep_ms(100)\n"
        "\tch.close()\n"
        "\tmatch handle.join():\n"
        "\t\tcase Success(v):\n"
        "\t\t\tprint(v)\n"
        "\t\tend\n"
        "\t\tcase Failure(e):\n"
        "\t\t\tprint(e)\n"
        "\t\tend\n"
        "\tend\n"
        "\tprint(ch.recv().is_some())\n"
        "end\n",
        "0\nfalse\n");
}

static void test_unbounded_and_explicit_capacity(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tvariable un: Channel<integer> = new Channel<integer>(capacity: unbounded)\n"
        "\tfor i: integer in 0..100:\n"
        "\t\tun.send(i)\n"
        "\tend\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..100:\n"
        "\t\ttotal += un.recv().value_or(0)\n"
        "\tend\n"
        "\tprint(total)\n"
        "\tusing jobs: Channel<integer> = new Channel<integer>(capacity: 1):\n"
        "\t\tjobs.send(3)\n"
        "\t\tprint(jobs.recv().value_or(0))\n"
        "\tend\n"
        "end\n",
        "4950\n3\n");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable ch: Channel<integer> = channel<integer>(0)\n"
        "\tprint(1)\n"
        "end\n",
        "channel is not a function");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable ch: Channel<integer> = new Channel<integer>()\n"
        "\tprint(1)\n"
        "end\n",
        "channel capacity is explicit");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable ch: Channel<integer> = new Channel<integer>(capacity: -1)\n"
        "\tprint(1)\n"
        "end\n",
        "channel capacity is negative");
}

static void test_select_recv_send_default_timeout(void) {
	expect_output(
		"private function main() returns void:\n"
		"\tvariable a: Channel<integer> = new Channel<integer>(capacity: 1)\n"
		"\tvariable b: Channel<integer> = new Channel<integer>(capacity: 1)\n"
		"\ta.send(10)\n"
		"\tselect:\n"
		"\t\tcase value = a.recv():\n"
		"\t\t\tprint(value.value_or(-1))\n"
		"\t\tend\n"
		"\t\tcase value = b.recv():\n"
		"\t\t\tprint(value.value_or(-2))\n"
		"\t\tend\n"
		"\t\tdefault:\n"
		"\t\t\tprint(\"default\")\n"
		"\t\tend\n"
		"\tend\n"
		"\tselect:\n"
		"\t\tcase value = b.recv():\n"
		"\t\t\tprint(value.value_or(-2))\n"
		"\t\tend\n"
		"\t\tdefault:\n"
		"\t\t\tprint(\"default\")\n"
		"\t\tend\n"
		"\tend\n"
		"\tselect:\n"
		"\t\tcase ok = b.send(7):\n"
		"\t\t\tprint(ok)\n"
		"\t\tend\n"
		"\t\tdefault:\n"
		"\t\t\tprint(\"full\")\n"
		"\t\tend\n"
		"\tend\n"
		"\tprint(b.recv().value_or(-1))\n"
		"\tselect:\n"
		"\t\tcase value = b.recv():\n"
		"\t\t\tprint(value.value_or(-2))\n"
		"\t\tend\n"
		"\t\tcase after(20):\n"
		"\t\t\tprint(\"timeout\")\n"
		"\t\tend\n"
		"\tend\n"
		"\tselect:\n"
		"\t\tcase after(0):\n"
		"\t\t\tprint(\"after-zero\")\n"
		"\t\tend\n"
		"\t\tdefault:\n"
		"\t\t\tprint(\"default\")\n"
		"\t\tend\n"
		"\tend\n"
		"\tmutable variable total: integer = 0\n"
		"\tfor i: integer in 0..4:\n"
		"\t\ta.send(i)\n"
		"\t\tselect:\n"
		"\t\t\tcase value = a.recv():\n"
		"\t\t\t\tif value.value_or(-1) == 2:\n"
		"\t\t\t\t\tcontinue\n"
		"\t\t\t\tend\n"
		"\t\t\t\ttotal += value.value_or(0)\n"
		"\t\t\tend\n"
		"\t\t\tdefault:\n"
		"\t\t\t\ttotal += 100\n"
		"\t\t\tend\n"
		"\t\tend\n"
		"\t\ttotal += 1\n"
		"\tend\n"
		"\tprint(total)\n"
		"end\n",
		"10\ndefault\ntrue\n7\ntimeout\nafter-zero\n7\n");
}

static void test_select_closed_drained_excluded(void) {
	/* A closed channel with a queued value still delivers
	   Some; once drained the receive case leaves the wait
	   set, so default and after fire instead of a None spin.
	   A send case on the closed channel binds false. */
	expect_output(
		"private function main() returns void:\n"
		"\tvariable ch: Channel<integer> = new Channel<integer>(capacity: 2)\n"
		"\tch.send(5)\n"
		"\tch.close()\n"
		"\tselect:\n"
		"\t\tcase value = ch.recv():\n"
		"\t\t\tprint(value.value_or(-1))\n"
		"\t\tend\n"
		"\t\tdefault:\n"
		"\t\t\tprint(\"default\")\n"
		"\t\tend\n"
		"\tend\n"
		"\tselect:\n"
		"\t\tcase value = ch.recv():\n"
		"\t\t\tprint(value.value_or(-1))\n"
		"\t\tend\n"
		"\t\tdefault:\n"
		"\t\t\tprint(\"drained-default\")\n"
		"\t\tend\n"
		"\tend\n"
		"\tselect:\n"
		"\t\tcase value = ch.recv():\n"
		"\t\t\tprint(value.value_or(-1))\n"
		"\t\tend\n"
		"\t\tcase after(20):\n"
		"\t\t\tprint(\"drained-timeout\")\n"
		"\t\tend\n"
		"\tend\n"
		"\tselect:\n"
		"\t\tcase ok = ch.send(1):\n"
		"\t\t\tprint(ok)\n"
		"\t\tend\n"
		"\t\tdefault:\n"
		"\t\t\tprint(\"default\")\n"
		"\t\tend\n"
		"\tend\n"
		"end\n",
		"5\ndrained-default\ndrained-timeout\nfalse\n");
	expect_error(
		"private function main() returns void:\n"
		"\tvariable ch: Channel<integer> = new Channel<integer>(capacity: unbounded)\n"
		"\tch.close()\n"
		"\tselect:\n"
		"\t\tcase value = ch.recv():\n"
		"\t\t\tprint(value.value_or(-1))\n"
		"\t\tend\n"
		"\tend\n"
		"end\n",
		"select has no live cases");
}

static void test_select_rendezvous_pair(void) {
	/* Two selects rendezvous across threads; one select
	   holding both a send and a receive case on the same
	   rendezvous channel does not hand off to itself. */
	expect_output(
		"import std::time from std as time\n"
		"private function main() returns void:\n"
		"\tvariable ch: Channel<integer> = new Channel<integer>(capacity: 0)\n"
		"\tvariable handle: JoinHandle<integer> = thread_spawn(anonymous function [capture ch] () returns integer:\n"
		"\t\tmutable variable got: integer = -1\n"
		"\t\tselect:\n"
		"\t\t\tcase value = ch.recv():\n"
		"\t\t\t\tgot = value.value_or(-1)\n"
		"\t\t\tend\n"
		"\t\t\tcase after(2000):\n"
		"\t\t\t\tgot = -2\n"
		"\t\t\tend\n"
		"\t\tend\n"
		"\t\treturn got\n"
		"\tend)\n"
		"\ttime::sleep_ms(50)\n"
		"\tselect:\n"
		"\t\tcase ok = ch.send(44):\n"
		"\t\t\tprint(ok)\n"
		"\t\tend\n"
		"\t\tcase after(2000):\n"
		"\t\t\tprint(\"timeout\")\n"
		"\t\tend\n"
		"\tend\n"
		"\tmatch handle.join():\n"
		"\t\tcase Success(v):\n"
		"\t\t\tprint(v)\n"
		"\t\tend\n"
		"\t\tcase Failure(e):\n"
		"\t\t\tprint(e)\n"
		"\t\tend\n"
		"\tend\n"
		"\tselect:\n"
		"\t\tcase _ = ch.recv():\n"
		"\t\t\tprint(\"self\")\n"
		"\t\tend\n"
		"\t\tcase ok = ch.send(1):\n"
		"\t\t\tprint(ok)\n"
		"\t\tend\n"
		"\t\tdefault:\n"
		"\t\t\tprint(\"self-default\")\n"
		"\t\tend\n"
		"\tend\n"
		"end\n",
		"true\n44\nself-default\n");
}

static void test_select_diagnostics(void) {
	expect_error(
		"private function main() returns void:\n"
		"\tselect:\n"
		"\t\tdefault:\n"
		"\t\t\tprint(1)\n"
		"\t\tend\n"
		"\t\tdefault:\n"
		"\t\t\tprint(2)\n"
		"\t\tend\n"
		"\tend\n"
		"end\n",
		"at most one default");
	expect_error(
		"private function main() returns void:\n"
		"\tselect:\n"
		"\tend\n"
		"end\n",
		"needs at least one case");
	expect_error(
		"private function main() returns void:\n"
		"\tvariable x: integer = 1\n"
		"\tselect:\n"
		"\t\tcase value = x.recv():\n"
		"\t\t\tprint(1)\n"
		"\t\tend\n"
		"\tend\n"
		"end\n",
		"needs a Channel<T>");
	expect_error(
		"private function main() returns void:\n"
		"\tvariable ch: Channel<integer> = new Channel<integer>(capacity: unbounded)\n"
		"\tselect:\n"
		"\t\tcase ok = ch.send(\"s\"):\n"
		"\t\t\tprint(ok)\n"
		"\t\tend\n"
		"\tend\n"
		"end\n",
		"select send type mismatch");
	expect_error(
		"private function main() returns void:\n"
		"\tselect:\n"
		"\t\tcase after(\"x\"):\n"
		"\t\t\tprint(1)\n"
		"\t\tend\n"
		"\tend\n"
		"end\n",
		"after duration must be integer");
	expect_error(
		"private function main() returns void:\n"
		"\tselect:\n"
		"\t\tcase after(-1):\n"
		"\t\t\tprint(1)\n"
		"\t\tend\n"
		"\tend\n"
		"end\n",
		"select after duration is negative");
	expect_error(
		"private function main() returns void:\n"
		"\tvariable ch: Channel<integer> = new Channel<integer>(capacity: unbounded)\n"
		"\tselect:\n"
		"\t\tcase value = ch.peek():\n"
		"\t\t\tprint(1)\n"
		"\t\tend\n"
		"\tend\n"
		"end\n",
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
