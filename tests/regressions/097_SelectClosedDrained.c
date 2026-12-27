#include "../test_util.h"
#include "unity.h"

/* Regression: capacity 0 meant unbounded in the code while the
   reference said rendezvous, and there was no select, so the
   only way to wait on several channels was a try_recv loop
   that spun on None once a channel closed and drained.
   Capacity is now explicit (0 rendezvous, unbounded only via
   capacity: unbounded), and select excludes a closed and
   drained receive case from its wait set so the timeout arm
   fires instead of spinning. */

void test_regression_097_select_closed_drained(void) {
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
		"\tselect:\n"
		"\t\tcase value = ch.recv():\n"
		"\t\t\tprint(value.value_or(-1))\n"
		"\t\tend\n"
		"\t\tcase after(2000):\n"
		"\t\t\tprint(\"timeout\")\n"
		"\t\tend\n"
		"\tend\n"
		"\tprint(done.recv().value_or(0))\n"
		"\tprint(handle.join().value_or(-1))\n"
		"\tvariable closed: Channel<integer> = new Channel<integer>(capacity: 1)\n"
		"\tclosed.close()\n"
		"\tmutable variable spins: integer = 0\n"
		"\tfor i: integer in 0..3:\n"
		"\t\tselect:\n"
		"\t\t\tcase value = closed.recv():\n"
		"\t\t\t\tspins += 1\n"
		"\t\t\tend\n"
		"\t\t\tcase after(20):\n"
		"\t\t\t\tprint(\"timeout\")\n"
		"\t\t\tend\n"
		"\t\tend\n"
		"\tend\n"
		"\tprint(spins)\n"
		"end\n",
        "false\n9\n1\n1\ntimeout\ntimeout\ntimeout\n0\n");
}
