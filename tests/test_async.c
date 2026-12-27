#include "freya/gc.h"
#include "freya/value.h"
#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

/* Same program on the bytecode VM and with the JIT threshold at
   one call: output and diagnostics must agree exactly. */
static void expect_differential(const char *source) {
    RunResult vm = run_source_options(source, 0, 1);
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
}

static void test_await_sleep_and_spawn(void) {
    expect_output(
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function fetch(x: integer) returns Future<integer>:\n"
        "\tawait asynchronous::sleep(5)\n"
        "\treturn x * 2\n"
        "end\n"
        "private asynchronous function both() returns Future<integer>:\n"
        "\tvariable a: integer = await fetch(21)\n"
        "\tvariable task: Task<integer> = spawn(fetch(100))\n"
        "\tvariable b: integer = await task\n"
        "\treturn a + b\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(block_on(both()))\n"
        "end\n",
        "242\n");
}

static void test_yield_interleaving(void) {
    /* Spawned tasks run only inside block_on, in FIFO order;
       a yield requeues behind the other task. */
    expect_output(
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function worker(name: string) returns Future<void>:\n"
        "\tprint(name + \"1\")\n"
        "\tawait asynchronous::yield_now()\n"
        "\tprint(name + \"2\")\n"
        "end\n"
        "private asynchronous function run() returns Future<void>:\n"
        "\tvariable a: Task<void> = spawn(worker(\"a\"))\n"
        "\tvariable b: Task<void> = spawn(worker(\"b\"))\n"
        "\tawait a\n"
        "\tawait b\n"
        "end\n"
        "private function main() returns void:\n"
        "\tblock_on(run())\n"
        "end\n",
        "a1\nb1\na2\nb2\n");
}

static void test_error_propagation(void) {
    expect_error(
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function boom() returns Future<integer>:\n"
        "\tawait asynchronous::yield_now()\n"
        "\tvariable xs: integer[] = [1]\n"
        "\treturn xs[5]\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(block_on(boom()))\n"
        "end\n",
        "out of bounds");
}

static void test_cancellation(void) {
    expect_output(
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function slow() returns Future<integer>:\n"
        "\tawait asynchronous::sleep(10000)\n"
        "\treturn 1\n"
        "end\n"
        "private asynchronous function run() returns Future<void>:\n"
        "\tvariable task: Task<integer> = spawn(slow())\n"
        "\tprint(task.cancel())\n"
        "\tprint(task.cancel())\n"
        "end\n"
        "private function main() returns void:\n"
        "\tblock_on(run())\n"
        "end\n",
        "true\nfalse\n");
    /* Awaiting a cancelled task fails at the await point. */
    expect_error(
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function slow() returns Future<integer>:\n"
        "\tawait asynchronous::sleep(10000)\n"
        "\treturn 1\n"
        "end\n"
        "private asynchronous function run() returns Future<integer>:\n"
        "\tvariable task: Task<integer> = spawn(slow())\n"
        "\ttask.cancel()\n"
        "\treturn await task\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(block_on(run()))\n"
        "end\n",
        "task cancelled");
}

static void test_deadlock_diagnostic(void) {
    /* A task awaiting itself through a captured array is a
       wait cycle with no readiness source: reported, never
       spun. The print emits its newline before the
       deadlock diagnostic, so that stdout is pinned. */
    expect_error_after_output(
        "import std::asynchronous from std as asynchronous\n"
        "private function main() returns void:\n"
        "\tmutable variable tasks: Task<integer>[] = []\n"
        "\tvariable stuck: Function() returns Future<integer> = asynchronous anonymous function [capture tasks] () returns "
        "Future<integer>:\n"
        "\t\tawait asynchronous::yield_now()\n"
        "\t\treturn await tasks[0]\n"
        "\tend\n"
        "\tvariable task: Task<integer> = spawn(stuck())\n"
        "\ttasks.push(task)\n"
        "\tprint(block_on(task))\n"
        "end\n",
        "\n",
        "deadlock");
}

static void test_await_outside_async_rejected(void) {
    expect_error(
        "private asynchronous function f() returns Future<integer>:\n"
        "\treturn 1\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(await f())\n"
        "end\n",
        "block_on");
}

static void test_block_on_inside_async_rejected(void) {
    expect_error(
        "private asynchronous function f() returns Future<integer>:\n"
        "\treturn 1\n"
        "end\n"
        "private asynchronous function g() returns Future<integer>:\n"
        "\treturn block_on(f())\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(block_on(g()))\n"
        "end\n",
        "block_on");
}

static void test_async_lambda_and_is_done(void) {
    expect_output(
        "import std::asynchronous from std as asynchronous\n"
        "private function main() returns void:\n"
        "\tvariable f: Function(integer) returns Future<integer> = asynchronous anonymous function (x: integer) returns "
        "Future<integer>:\n"
        "\t\tawait asynchronous::yield_now()\n"
        "\t\treturn x + 1\n"
        "\tend\n"
        "\tvariable future: Future<integer> = f(41)\n"
        "\tprint(future.is_done())\n"
        "\tprint(block_on(future))\n"
        "\tprint(future.is_done())\n"
        "end\n",
        "false\n42\ntrue\n");
}

static void test_channel_async_recv(void) {
    expect_output(
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function produce(ch: Channel<integer>) returns Future<void>:\n"
        "\tawait asynchronous::sleep(1)\n"
        "\tch.send(7)\n"
        "\tch.close()\n"
        "end\n"
        "private asynchronous function run() returns Future<void>:\n"
        "\tvariable ch: Channel<integer> = new Channel<integer>(capacity: unbounded)\n"
        "\tvariable task: Task<void> = spawn(produce(ch))\n"
        "\tmatch await asynchronous::recv<integer>(ch):\n"
        "\t\tcase Some(v):\n"
        "\t\t\tprint(v)\n"
        "\t\tend\n"
        "\t\tcase None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tend\n"
        "\tend\n"
        "\tawait task\n"
        "end\n"
        "private function main() returns void:\n"
        "\tblock_on(run())\n"
        "end\n",
        "7\n");
}

static void test_jit_differential(void) {
    expect_differential(
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function step(x: integer) returns Future<integer>:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..x:\n"
        "\t\ttotal += i\n"
        "\t\tif i % 3 == 0:\n"
        "\t\t\tawait asynchronous::yield_now()\n"
        "\t\tend\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(block_on(step(10)))\n"
        "\tprint(block_on(step(0)))\n"
        "end\n");
    expect_differential(
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function boom() returns Future<integer>:\n"
        "\tawait asynchronous::yield_now()\n"
        "\tvariable xs: integer[] = [1]\n"
        "\treturn xs[9]\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(block_on(boom()))\n"
        "end\n");
}

static void test_gc_pressure_and_cycles(void) {
    size_t baseline = freya_runtime_live_objects();
    size_t previous = freya_gc_set_root_threshold(1);
    RunResult result = run_source(
        "import std::asynchronous from std as asynchronous\n"
        "private structure Node:\n"
        "\tpublic field next: Node[]\n"
        "end\n"
        "private asynchronous function hold(n: Node) returns Future<integer>:\n"
        "\tawait asynchronous::sleep(1)\n"
        "\treturn len(n.next)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..50:\n"
        "\t\tmutable variable a: Node = new Node(next: [])\n"
        "\t\tvariable b: Node = new Node(next: [a])\n"
        "\t\ta.next = [b]\n"
        "\t\ttotal += block_on(hold(a))\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n");
    freya_gc_set_root_threshold(previous);
    freya_gc_collect();
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("50\n", result.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline,
                                   freya_runtime_live_objects(),
                                   "asynchronous heap objects leaked");
}

static void test_async_methods(void) {
    expect_output(
        "import std::asynchronous from std as asynchronous\n"
        "private structure Counter:\n"
        "\tpublic field value: integer\n"
        "end\n"
        "implement Counter:\n"
        "\tpublic asynchronous function doubled(self: Counter) returns Future<integer>:\n"
        "\t\tawait asynchronous::sleep(1)\n"
        "\t\treturn self.value * 2\n"
        "\tend\n"
        "end\n"
        "private class Greeter:\n"
        "\tprivate field name: string\n"
        "\tpublic constructor(name: string):\n"
        "\t\tself.name = name\n"
        "\tend\n"
        "\tpublic asynchronous function greet(self: Self) returns Future<string>:\n"
        "\t\tawait asynchronous::yield_now()\n"
        "\t\treturn self.name\n"
        "\tend\n"
        "end\n"
        "private asynchronous function run() returns Future<void>:\n"
        "\tvariable counter: Counter = new Counter(value: 21)\n"
        "\tprint(await counter.doubled())\n"
        "\tvariable greeter: Greeter = new Greeter(\"freya\")\n"
        "\tprint(await greeter.greet())\n"
        "end\n"
        "private function main() returns void:\n"
        "\tblock_on(run())\n"
        "end\n",
        "42\nfreya\n");
}

static void test_async_send_backpressure(void) {
    /* A bounded channel: the second async::send parks until a
       receive frees the slot, then completes with true. */
    expect_output(
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function run() returns Future<void>:\n"
        "\tvariable channel: Channel<integer> = new Channel<integer>(capacity: 1)\n"
        "\tprint(await asynchronous::send<integer>(channel, 7))\n"
        "\tvariable sender: Task<boolean> = spawn(asynchronous::send<integer>(channel, 8))\n"
        "\tmatch await asynchronous::recv<integer>(channel):\n"
        "\t\tcase Some(value):\n"
        "\t\t\tprint(value)\n"
        "\t\tend\n"
        "\t\tcase None:\n"
        "\t\t\tprint(-1)\n"
        "\t\tend\n"
        "\tend\n"
        "\tprint(await sender)\n"
        "\tmatch await asynchronous::recv<integer>(channel):\n"
        "\t\tcase Some(value):\n"
        "\t\t\tprint(value)\n"
        "\t\tend\n"
        "\t\tcase None:\n"
        "\t\t\tprint(-1)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tblock_on(run())\n"
        "end\n",
        "true\n7\ntrue\n8\n");
    expect_error(
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function run() returns Future<void>:\n"
        "\tvariable channel: Channel<integer> = new Channel<integer>(capacity: 1)\n"
        "\tprint(await asynchronous::send<integer>(channel, \"nope\"))\n"
        "end\n"
        "private function main() returns void:\n"
        "\tblock_on(run())\n"
        "end\n",
        "argument type mismatch: expected integer, found string");
}

static void test_async_write_then_read_file(void) {
    expect_output(
        "import std::fs from std as fs\n"
        "private asynchronous function run() returns Future<void>:\n"
        "\tmatch await fs::write_asynchronous(\"freya-async-test.txt\", \"hello async\"):\n"
        "\t\tcase Success(bytes):\n"
        "\t\t\tprint(bytes)\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "\tmatch await fs::read_asynchronous(\"freya-async-test.txt\"):\n"
        "\t\tcase Success(text):\n"
        "\t\t\tprint(text)\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tblock_on(run())\n"
        "end\n",
        "11\nhello async\n");
    remove("freya-async-test.txt");
}

static void test_channel_wake_from_thread(void) {
    /* The parked loop wakes through its registered channel
       interest (uv_async) from the producer thread, not on
       a polling interval. */
    expect_output(
        "import std::asynchronous from std as asynchronous\n"
        "import std::time from std as time\n"
        "private asynchronous function waiter(channel: Channel<integer>) returns Future<integer>:\n"
        "\tmatch await asynchronous::recv<integer>(channel):\n"
        "\t\tcase Some(value):\n"
        "\t\t\treturn value\n"
        "\t\tend\n"
        "\t\tcase None:\n"
        "\t\t\treturn -1\n"
        "\t\tend\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable channel: Channel<integer> = new Channel<integer>(capacity: unbounded)\n"
        "\tvariable producer: JoinHandle<boolean> = thread_spawn(anonymous function [capture channel] () returns boolean:\n"
        "\t\ttime::sleep_ms(50)\n"
        "\t\treturn channel.send(99)\n"
        "\tend)\n"
        "\tprint(block_on(waiter(channel)))\n"
        "\tmatch producer.join():\n"
        "\t\tcase Success(sent):\n"
        "\t\t\tprint(sent)\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "99\ntrue\n");
}

static void test_async_rendezvous_channel(void) {
    /* Async send on a rendezvous channel parks until an async
       receiver takes the value; neither blocks the loop. */
    expect_output(
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function run() returns Future<integer>:\n"
        "\tvariable ch: Channel<integer> = new Channel<integer>(capacity: 0)\n"
        "\tvariable sender: Task<boolean> = spawn(asynchronous::send<integer>(ch, 7))\n"
        "\tvariable value: Option<integer> = await asynchronous::recv<integer>(ch)\n"
        "\tvariable sent: boolean = await sender\n"
        "\tif sent:\n"
        "\t\treturn value.value_or(0)\n"
        "\tend\n"
        "\treturn -1\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(block_on(run()))\n"
        "end\n",
        "7\n");
}

static void test_async_select_suspends_and_timeout(void) {
	/* Select inside an async function suspends the task
	   until the sender task lands the rendezvous send;
	   the after arm bounds a receive nobody sends to. */
	expect_output(
		"import std::asynchronous from std as asynchronous\n"
		"private asynchronous function sender(ch: Channel<integer>) returns Future<boolean>:\n"
		"\tawait asynchronous::sleep(20)\n"
		"\treturn await asynchronous::send<integer>(ch, 33)\n"
		"end\n"
		"private asynchronous function run() returns Future<integer>:\n"
		"\tvariable ch: Channel<integer> = new Channel<integer>(capacity: 0)\n"
		"\tvariable task: Task<boolean> = spawn(sender(ch))\n"
		"\tmutable variable got: integer = -1\n"
		"\tselect:\n"
		"\t\tcase value = ch.recv():\n"
		"\t\t\tgot = value.value_or(-1)\n"
		"\t\tend\n"
		"\t\tcase after(2000):\n"
		"\t\t\tgot = -2\n"
		"\t\tend\n"
		"\tend\n"
		"\tvariable sent: boolean = await task\n"
		"\tif sent:\n"
		"\t\treturn got\n"
		"\tend\n"
		"\treturn -3\n"
		"end\n"
		"private asynchronous function timeout_run() returns Future<integer>:\n"
		"\tvariable ch: Channel<integer> = new Channel<integer>(capacity: unbounded)\n"
		"\tmutable variable got: integer = 0\n"
		"\tselect:\n"
		"\t\tcase value = ch.recv():\n"
		"\t\t\tgot = value.value_or(-1)\n"
		"\t\tend\n"
		"\t\tcase after(20):\n"
		"\t\t\tgot = 44\n"
		"\t\tend\n"
		"\tend\n"
		"\treturn got\n"
		"end\n"
		"private function main() returns void:\n"
		"\tprint(block_on(run()))\n"
		"\tprint(block_on(timeout_run()))\n"
		"end\n",
		"33\n44\n");
}

static void test_async_select_cancellation(void) {
	/* Cancelling a task parked in a rendezvous select send
	   unlinks the pending send: a later receive sees
	   nothing and takes the default arm. */
	expect_output(
		"import std::asynchronous from std as asynchronous\n"
		"private asynchronous function blocked(ch: Channel<integer>) returns Future<integer>:\n"
		"\tselect:\n"
		"\t\tcase ok = ch.send(99):\n"
		"\t\t\tif ok:\n"
		"\t\t\t\treturn 1\n"
		"\t\t\tend\n"
		"\t\t\treturn 0\n"
		"\t\tend\n"
		"\tend\n"
		"\treturn -1\n"
		"end\n"
		"private asynchronous function run() returns Future<integer>:\n"
		"\tvariable ch: Channel<integer> = new Channel<integer>(capacity: 0)\n"
		"\tvariable task: Task<integer> = spawn(blocked(ch))\n"
		"\tawait asynchronous::sleep(20)\n"
		"\ttask.cancel()\n"
		"\tawait asynchronous::sleep(20)\n"
		"\tselect:\n"
		"\t\tcase value = ch.recv():\n"
		"\t\t\treturn value.value_or(-1)\n"
		"\t\tend\n"
		"\t\tdefault:\n"
		"\t\t\treturn 5\n"
		"\t\tend\n"
		"\tend\n"
		"\treturn -2\n"
		"end\n"
		"private function main() returns void:\n"
		"\tprint(block_on(run()))\n"
		"end\n",
		"5\n");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_await_sleep_and_spawn);
    RUN_TEST(test_yield_interleaving);
    RUN_TEST(test_error_propagation);
    RUN_TEST(test_cancellation);
    RUN_TEST(test_deadlock_diagnostic);
    RUN_TEST(test_await_outside_async_rejected);
    RUN_TEST(test_block_on_inside_async_rejected);
    RUN_TEST(test_async_lambda_and_is_done);
    RUN_TEST(test_channel_async_recv);
    RUN_TEST(test_jit_differential);
    RUN_TEST(test_gc_pressure_and_cycles);
    RUN_TEST(test_async_methods);
    RUN_TEST(test_async_send_backpressure);
    RUN_TEST(test_async_write_then_read_file);
    RUN_TEST(test_channel_wake_from_thread);
    RUN_TEST(test_async_rendezvous_channel);
    RUN_TEST(test_async_select_suspends_and_timeout);
    RUN_TEST(test_async_select_cancellation);
    return UNITY_END();
}
