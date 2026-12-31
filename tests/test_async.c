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

static void test_await_sleep_and_spawn_task(void) {
    expect_output(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION fetch(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tAWAIT asynchronous::sleep(5)\n"
        "\tRETURN x * 2\n"
        "END FUNCTION fetch\n"
        "PRIVATE ASYNCHRONOUS FUNCTION both() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tIMMUTABLE VALUE VARIABLE a: integer = AWAIT fetch(21)\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = spawn_task(fetch(100))\n"
        "\tIMMUTABLE VALUE VARIABLE b: integer = AWAIT task\n"
        "\tRETURN a + b\n"
        "END FUNCTION both\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(both()))\n"
        "END FUNCTION main\n",
        "242\n");
}

static void test_yield_interleaving(void) {
    /* Spawned tasks run only inside block_on_task, in FIFO order;
       a yield requeues behind the other task. */
    expect_output(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION worker(IMMUTABLE VALUE name: string) RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tprint(name + \"1\")\n"
        "\tAWAIT asynchronous::yield_now()\n"
        "\tprint(name + \"2\")\n"
        "END FUNCTION worker\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tIMMUTABLE VALUE VARIABLE a: Task OF void = spawn_task(worker(\"a\"))\n"
        "\tIMMUTABLE VALUE VARIABLE b: Task OF void = spawn_task(worker(\"b\"))\n"
        "\tAWAIT a\n"
        "\tAWAIT b\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tblock_on_task(run())\n"
        "END FUNCTION main\n",
        "a1\nb1\na2\nb2\n");
}

static void test_error_propagation(void) {
    expect_error(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT block_on_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION boom() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tAWAIT asynchronous::yield_now()\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1 END\n"
        "\tRETURN xs AT 5\n"
        "END FUNCTION boom\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(boom()))\n"
        "END FUNCTION main\n",
        "out of bounds");
}

static void test_cancellation(void) {
    expect_output(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION slow() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tAWAIT asynchronous::sleep(10000)\n"
        "\tRETURN 1\n"
        "END FUNCTION slow\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = spawn_task(slow())\n"
        "\tprint(task.cancel())\n"
        "\tprint(task.cancel())\n"
        "\tdetach_task(task)\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tblock_on_task(run())\n"
        "END FUNCTION main\n",
        "true\nfalse\n");
    /* Awaiting a cancelled task fails at the await point. */
    expect_error(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION slow() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tAWAIT asynchronous::sleep(10000)\n"
        "\tRETURN 1\n"
        "END FUNCTION slow\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = spawn_task(slow())\n"
        "\ttask.cancel()\n"
        "\tRETURN AWAIT task\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(run()))\n"
        "END FUNCTION main\n",
        "task cancelled");
}

static void test_deadlock_diagnostic(void) {
    /* A task awaiting itself through a captured array is a
       wait cycle with no readiness source: reported, never
       spun, and the pending owned task chains at the
       block_on_task boundary. */
    expect_error_after_output(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION drain(IMMUTABLE VALUE tasks: ARRAY OF (Task OF integer)) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE task: Task OF integer IN tasks:\n"
        "\t\tBIND total + AWAIT task TO total\n"
        "\t  END\n"
        "\tRETURN total\n"
        "END FUNCTION drain\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF (Task OF integer) = ARRAY END\n"
        "\tIMMUTABLE VALUE VARIABLE stuck: Function() RETURNS IMMUTABLE VALUE Future OF integer = ASYNCHRONOUS ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE tasks () RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\t\tAWAIT asynchronous::yield_now()\n"
        "\t\tRETURN AWAIT drain(tasks)\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = spawn_task(stuck())\n"
        "\ttasks.push(task)\n"
        "\tprint(block_on_task(tasks AT 0))\n"
        "END FUNCTION main\n",
        "",
        "deadlock");
}

static void test_await_outside_async_rejected(void) {
    expect_error(
        "PRIVATE ASYNCHRONOUS FUNCTION f() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(AWAIT f())\n"
        "END FUNCTION main\n",
        "block_on_task");
}

static void test_block_on_task_inside_async_rejected(void) {
    expect_error(
        "FROM std::asynchronous IMPORT block_on_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION f() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION f\n"
        "PRIVATE ASYNCHRONOUS FUNCTION g() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tRETURN block_on_task(f())\n"
        "END FUNCTION g\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(g()))\n"
        "END FUNCTION main\n",
        "block_on_task");
}

static void test_async_lambda_and_is_done(void) {
    expect_output(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT block_on_task\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE Future OF integer = ASYNCHRONOUS ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\t\tAWAIT asynchronous::yield_now()\n"
        "\t\tRETURN x + 1\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE future: Future OF integer = f(41)\n"
        "\tprint(future.is_done())\n"
        "\tprint(block_on_task(future))\n"
        "\tprint(future.is_done())\n"
        "END FUNCTION main\n",
        "false\n42\ntrue\n");
}

static void test_channel_async_recv(void) {
    expect_output(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION produce(IMMUTABLE VALUE ch: Channel OF integer) RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tAWAIT asynchronous::sleep(1)\n"
        "\tch.send(7)\n"
        "\tch.close()\n"
        "END FUNCTION produce\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: unbounded)\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF void = spawn_task(produce(ch))\n"
        "\tMATCH AWAIT asynchronous::recv OF integer(ch):\n"
        "\t\tCASE Some(IMMUTABLE VALUE v):\n"
        "\t\t\tprint(v)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tAWAIT task\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tblock_on_task(run())\n"
        "END FUNCTION main\n",
        "7\n");
}

static void test_jit_differential(void) {
    expect_differential(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT block_on_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION step(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..x:\n"
        "\t\tBIND total + i TO total\n"
        "\t\tIF i % 3 EQUAL 0:\n"
        "\t\t\tAWAIT asynchronous::yield_now()\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION step\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(step(10)))\n"
        "\tprint(block_on_task(step(0)))\n"
        "END FUNCTION main\n");
    expect_differential(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT block_on_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION boom() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tAWAIT asynchronous::yield_now()\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1 END\n"
        "\tRETURN xs AT 9\n"
        "END FUNCTION boom\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(boom()))\n"
        "END FUNCTION main\n");
}

static void test_gc_pressure_and_cycles(void) {
    size_t baseline = freya_runtime_live_objects();
    size_t previous = freya_gc_set_root_threshold(1);
    RunResult result = run_source(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT block_on_task\n"
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD next: SHARED ARRAY OF Node\n"
        "END STRUCTURE Node\n"
        "PRIVATE ASYNCHRONOUS FUNCTION hold(IMMUTABLE VALUE n: Node) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tAWAIT asynchronous::sleep(1)\n"
        "\tRETURN len(n.next)\n"
        "END FUNCTION hold\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..50:\n"
        "\t\tMUTABLE VALUE VARIABLE a: Node = NEW Node(next: ARRAY END AS SHARED ARRAY OF Node)\n"
        "\t\tIMMUTABLE VALUE VARIABLE b: Node = NEW Node(next: ARRAY a END AS SHARED ARRAY OF Node)\n"
        "\t\tBIND ARRAY b END AS SHARED ARRAY OF Node TO a.next\n"
        "\t\tBIND total + block_on_task(hold(a)) TO total\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n");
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
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT block_on_task\n"
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Counter\n"
        "IMPLEMENT Counter:\n"
        "\tPUBLIC ASYNCHRONOUS FUNCTION doubled(IMMUTABLE VALUE SELF: Counter) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\t\tAWAIT asynchronous::sleep(1)\n"
        "\t\tRETURN SELF.value * 2\n"
        "\tEND FUNCTION doubled\n"
        "END IMPLEMENT Counter\n"
        "PRIVATE CLASS Greeter:\n"
        "\tPRIVATE MUTABLE VALUE FIELD name: string\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE name: string):\n"
        "\t\tBIND name TO SELF.name\n"
        "\tEND CONSTRUCTOR\n"
        "\tPUBLIC ASYNCHRONOUS FUNCTION greet(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE Future OF string:\n"
        "\t\tAWAIT asynchronous::yield_now()\n"
        "\t\tRETURN SELF.name\n"
        "\tEND FUNCTION greet\n"
        "END CLASS Greeter\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tIMMUTABLE VALUE VARIABLE counter: Counter = NEW Counter(value: 21)\n"
        "\tprint(AWAIT counter.doubled())\n"
        "\tIMMUTABLE VALUE VARIABLE greeter: Greeter = NEW Greeter(\"freya\")\n"
        "\tprint(AWAIT greeter.greet())\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tblock_on_task(run())\n"
        "END FUNCTION main\n",
        "42\nfreya\n");
}

static void test_async_send_backpressure(void) {
    /* A bounded channel: the second async::send parks until a
       receive frees the slot, then completes with true. */
    expect_output(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tIMMUTABLE VALUE VARIABLE channel: Channel OF integer = NEW Channel OF integer(capacity: 1)\n"
        "\tprint(AWAIT asynchronous::send OF integer(channel, 7))\n"
        "\tIMMUTABLE VALUE VARIABLE sender: Task OF boolean = spawn_task(asynchronous::send OF integer(channel, 8))\n"
        "\tMATCH AWAIT asynchronous::recv OF integer(channel):\n"
        "\t\tCASE Some(IMMUTABLE VALUE value):\n"
        "\t\t\tprint(value)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(-1)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(AWAIT sender)\n"
        "\tMATCH AWAIT asynchronous::recv OF integer(channel):\n"
        "\t\tCASE Some(IMMUTABLE VALUE value):\n"
        "\t\t\tprint(value)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(-1)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tblock_on_task(run())\n"
        "END FUNCTION main\n",
        "true\n7\ntrue\n8\n");
    expect_error(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT block_on_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tIMMUTABLE VALUE VARIABLE channel: Channel OF integer = NEW Channel OF integer(capacity: 1)\n"
        "\tprint(AWAIT asynchronous::send OF integer(channel, \"nope\"))\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tblock_on_task(run())\n"
        "END FUNCTION main\n",
        "argument type mismatch: expected integer, found string");
}

static void test_async_write_then_read_file(void) {
    expect_output(
        "FROM std::asynchronous IMPORT block_on_task\n"
        "FROM std IMPORT fs\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tMATCH AWAIT fs::write_asynchronous(\"freya-async-test.txt\", \"hello async\"):\n"
        "\t\tCASE Success(IMMUTABLE VALUE bytes):\n"
        "\t\t\tprint(bytes)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMATCH AWAIT fs::read_asynchronous(\"freya-async-test.txt\"):\n"
        "\t\tCASE Success(IMMUTABLE VALUE text):\n"
        "\t\t\tprint(text)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tblock_on_task(run())\n"
        "END FUNCTION main\n",
        "11\nhello async\n");
    remove("freya-async-test.txt");
}

static void test_channel_wake_from_thread(void) {
    /* The parked loop wakes through its registered channel
       interest (uv_async) from the producer thread, not on
       a polling interval. */
    expect_output(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT block_on_task\n"
        "FROM std IMPORT time\n"
        "PRIVATE ASYNCHRONOUS FUNCTION waiter(IMMUTABLE VALUE channel: Channel OF integer) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tMATCH AWAIT asynchronous::recv OF integer(channel):\n"
        "\t\tCASE Some(IMMUTABLE VALUE value):\n"
        "\t\t\tRETURN value\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tRETURN -1\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION waiter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE channel: Channel OF integer = NEW Channel OF integer(capacity: unbounded)\n"
        "\tIMMUTABLE VALUE VARIABLE producer: JoinHandle OF boolean = thread_spawn(ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE channel () RETURNS IMMUTABLE VALUE boolean:\n"
        "\t\ttime::sleep_ms(50)\n"
        "\t\tRETURN channel.send(99)\n"
        "\tEND)\n"
        "\tprint(block_on_task(waiter(channel)))\n"
        "\tMATCH producer.join():\n"
        "\t\tCASE Success(IMMUTABLE VALUE sent):\n"
        "\t\t\tprint(sent)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "99\ntrue\n");
}

static void test_async_rendezvous_channel(void) {
    /* Async send on a rendezvous channel parks until an async
       receiver takes the value; neither blocks the loop. */
    expect_output(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: 0)\n"
        "\tIMMUTABLE VALUE VARIABLE sender: Task OF boolean = spawn_task(asynchronous::send OF integer(ch, 7))\n"
        "\tIMMUTABLE VALUE VARIABLE value: Maybe OF integer = AWAIT asynchronous::recv OF integer(ch)\n"
        "\tIMMUTABLE VALUE VARIABLE sent: boolean = AWAIT sender\n"
        "\tIF sent:\n"
        "\t\tRETURN value.value_or(0)\n"
        "\tEND\n"
        "\tRETURN -1\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(run()))\n"
        "END FUNCTION main\n",
        "7\n");
}

static void test_async_select_suspends_and_timeout(void) {
	/* Select inside an async function suspends the task
	   until the sender task lands the rendezvous send;
	   the after arm bounds a receive nobody sends to. */
	expect_output(
		"FROM std IMPORT asynchronous\n"
		"FROM std::asynchronous IMPORT spawn_task, block_on_task\n"
		"PRIVATE ASYNCHRONOUS FUNCTION sender(IMMUTABLE VALUE ch: Channel OF integer) RETURNS IMMUTABLE VALUE Future OF boolean:\n"
		"\tAWAIT asynchronous::sleep(20)\n"
		"\tRETURN AWAIT asynchronous::send OF integer(ch, 33)\n"
		"END FUNCTION sender\n"
		"PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF integer:\n"
		"\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: 0)\n"
		"\tIMMUTABLE VALUE VARIABLE task: Task OF boolean = spawn_task(sender(ch))\n"
		"\tMUTABLE VALUE VARIABLE got: integer = -1\n"
		"\tSELECT:\n"
		"\t\tCASE IMMUTABLE VALUE value = ch.recv():\n"
		"\t\t\tBIND value.value_or(-1) TO got\n"
		"\t\tEND\n"
		"\t\tCASE AFTER(2000):\n"
		"\t\t\tBIND -2 TO got\n"
		"\t\tEND\n"
		"\tEND\n"
		"\tIMMUTABLE VALUE VARIABLE sent: boolean = AWAIT task\n"
		"\tIF sent:\n"
		"\t\tRETURN got\n"
		"\tEND\n"
		"\tRETURN -3\n"
		"END FUNCTION run\n"
		"PRIVATE ASYNCHRONOUS FUNCTION timeout_run() RETURNS IMMUTABLE VALUE Future OF integer:\n"
		"\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: unbounded)\n"
		"\tMUTABLE VALUE VARIABLE got: integer = 0\n"
		"\tSELECT:\n"
		"\t\tCASE IMMUTABLE VALUE value = ch.recv():\n"
		"\t\t\tBIND value.value_or(-1) TO got\n"
		"\t\tEND\n"
		"\t\tCASE AFTER(20):\n"
		"\t\t\tBIND 44 TO got\n"
		"\t\tEND\n"
		"\tEND\n"
		"\tRETURN got\n"
		"END FUNCTION timeout_run\n"
		"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
		"\tprint(block_on_task(run()))\n"
		"\tprint(block_on_task(timeout_run()))\n"
		"END FUNCTION main\n",
		"33\n44\n");
}

static void test_async_select_cancellation(void) {
	/* Cancelling a task parked in a rendezvous select send
	   unlinks the pending send: a later receive sees
	   nothing and takes the default arm. */
	expect_output(
		"FROM std IMPORT asynchronous\n"
		"FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
		"PRIVATE ASYNCHRONOUS FUNCTION blocked(IMMUTABLE VALUE ch: Channel OF integer) RETURNS IMMUTABLE VALUE Future OF integer:\n"
		"\tSELECT:\n"
		"\t\tCASE IMMUTABLE VALUE ok = ch.send(99):\n"
		"\t\t\tIF ok:\n"
		"\t\t\t\tRETURN 1\n"
		"\t\t\tEND\n"
		"\t\t\tRETURN 0\n"
		"\t\tEND\n"
		"\tEND\n"
		"\tRETURN -1\n"
		"END FUNCTION blocked\n"
		"PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF integer:\n"
		"\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: 0)\n"
		"\tIMMUTABLE VALUE VARIABLE task: Task OF integer = spawn_task(blocked(ch))\n"
		"\tAWAIT asynchronous::sleep(20)\n"
		"\ttask.cancel()\n"
		"\tdetach_task(task)\n"
		"\tAWAIT asynchronous::sleep(20)\n"
		"\tSELECT:\n"
		"\t\tCASE IMMUTABLE VALUE value = ch.recv():\n"
		"\t\t\tRETURN value.value_or(-1)\n"
		"\t\tEND\n"
		"\t\tDEFAULT:\n"
		"\t\t\tRETURN 5\n"
		"\t\tEND\n"
		"\tEND\n"
		"\tRETURN -2\n"
		"END FUNCTION run\n"
		"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
		"\tprint(block_on_task(run()))\n"
		"END FUNCTION main\n",
		"5\n");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_await_sleep_and_spawn_task);
    RUN_TEST(test_yield_interleaving);
    RUN_TEST(test_error_propagation);
    RUN_TEST(test_cancellation);
    RUN_TEST(test_deadlock_diagnostic);
    RUN_TEST(test_await_outside_async_rejected);
    RUN_TEST(test_block_on_task_inside_async_rejected);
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
