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
		"\tSELECT:\n"
		"\t\tCASE IMMUTABLE VALUE value = ch.recv():\n"
		"\t\t\tprint(value.value_or(-1))\n"
		"\t\tEND\n"
		"\t\tCASE AFTER(2000):\n"
		"\t\t\tprint(\"timeout\")\n"
		"\t\tEND\n"
		"\tEND\n"
		"\tprint(done.recv().value_or(0))\n"
		"\tprint(handle.join().value_or(-1))\n"
		"\tIMMUTABLE VALUE VARIABLE closed: Channel OF integer = NEW Channel OF integer(capacity: 1)\n"
		"\tclosed.close()\n"
		"\tMUTABLE VALUE VARIABLE spins: integer = 0\n"
		"\tFOR IMMUTABLE VALUE i: integer IN 0..3:\n"
		"\t\tSELECT:\n"
		"\t\t\tCASE IMMUTABLE VALUE value = closed.recv():\n"
		"\t\t\t\tBIND spins + 1 TO spins\n"
		"\t\t\tEND\n"
		"\t\t\tCASE AFTER(20):\n"
		"\t\t\t\tprint(\"timeout\")\n"
		"\t\t\tEND\n"
		"\t\tEND\n"
		"\tEND\n"
		"\tprint(spins)\n"
		"END FUNCTION main\n",
        "false\n9\n1\n1\ntimeout\ntimeout\ntimeout\n0\n");
}
