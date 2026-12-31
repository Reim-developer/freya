# Asynchronous and await

An `ASYNCHRONOUS FUNCTION` declares a return type of `Future OF T` and
produces a `T` from its `RETURN` statements, the same convention
generators use with `Iterator OF T`. Calling it does not run the
body; it creates a future. Inside an asynchronous function, `AWAIT`
suspends until a `Future OF T` or `Task OF T` completes and evaluates
to its `T`. Outside one, `block_on_task` drives a future to
completion and returns its value.

```freya run
FROM std IMPORT asynchronous
FROM std::asynchronous IMPORT spawn_task, block_on_task

PRIVATE ASYNCHRONOUS FUNCTION fetch(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE Future OF integer:
    AWAIT asynchronous::sleep(1)

    RETURN x * 2
END FUNCTION fetch

PRIVATE ASYNCHRONOUS FUNCTION both() RETURNS IMMUTABLE VALUE Future OF integer:
    IMMUTABLE VALUE VARIABLE a: integer = AWAIT fetch(21)
    IMMUTABLE VALUE VARIABLE task: Task OF integer = spawn_task(fetch(100))
    IMMUTABLE VALUE VARIABLE b: integer = AWAIT task

    RETURN a + b
END FUNCTION both

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(block_on_task(both()))
END FUNCTION main
```

**Results**

```text
242
```

## Spawning and the event loop

`spawn_task(future)` turns a future into a `Task OF T`: the same
computation, scheduled on the event loop. Both names are explicit
imports from `std::asynchronous`, as the example shows; neither is
a plain builtin. Tasks run only while a
`block_on_task` call is driving the loop; there is no background
thread quietly finishing work after `main` returns. A spawned
task is owned and must be consumed, as the next section
states; only an explicit `detach_task` discards one.
Awaiting a future that
was never spawned schedules it the same way.

## Task ownership

A `Task OF T` is an owned value, consumed exactly once. The
consuming forms are `AWAIT`, `detach_task(task)`, transfer to a
return value, a field, a container element, or a value
parameter, and spawning into a `TaskGroup` whose join observes
it. Discarding a spawned task, leaving a task binding
unconsumed at scope exit, overwriting it, consuming it on only
some branches, or consuming an outer task inside a loop that
may run zero or many times is a compile error naming the
binding. `task.is_done()` and `task.cancel()` borrow the task
and do not consume it: cancellation requests delivery, and
the task still needs an `AWAIT` to observe the outcome or a
`detach_task` to discard it explicitly. A reference parameter
borrows the same way, and the caller still owns the task; a
value parameter transfers ownership to the callee. Consuming
or storing through a reference parameter or capture is a
compile error, because the owner still consumes the task
exactly once. A method receiver borrows the same way:
spawning into `SELF.group` inside a method is fine, but
joining, detaching, or awaiting a task stored in `SELF`
inside the method is a compile error, and the owner of the
receiver consumes it. A task cannot cross a channel or a
thread boundary, because it names suspended execution in
one heap.

Storing a task or group in a local array, map, set, tuple,
enum payload, or struct field transfers the obligation to
that place. Scope exit, overwriting the place or its
container, clearing the container, and removing an element
without consuming each stored task are compile errors
(`E1604`) naming the place, as in `holder.task` or
`tasks AT 0`. Reading an element or field into a binding,
awaiting it, or detaching it transfers the obligation out of
the place exactly once; iterating a container with `FOR` and
consuming the loop binding consumes every stored task, and
transferring the whole container or struct (a return, a value
parameter, a field or element store, or a new binding)
transfers every obligation under it. A reference alias names
the same place as its owner: consuming through either name
marks the place consumed, borrowing through either is fine,
and use after consumption through either name is a compile
error. Stores and reads that cannot be tracked are plain
compile errors instead of silent drops: storing into a
`SHARED` container, under a dynamic map key, or through a
reference; consuming through a dynamic index, a map `get`,
a `clone()` or `share()`, an iterator adapter snapshot, or a
reference result. A container or struct received by value
must likewise be drained, consumed from its places, or
transferred onward before scope exit.

`detach_task(task)`, imported explicitly from
`std::asynchronous`, consumes the task and lets it run
unobserved while `block_on_task` drives the loop. Detaching a
settled task is a no-op. A detached task still pending when
the outermost `block_on_task` returns is cancelled, its
deferred cleanups run, and its cleanup failure or `exit` is
suppressed under the `block_on_task` result, because detach
was written. A detached failure nobody observes is suppressed
the same way. A pending task that was neither awaited,
joined, nor detached and still reaches the boundary is a
runtime error naming the pending task: it is cancelled, its
cleanups run, and a cleanup failure chains into the error,
never suppressed. Checked source cannot leave a stored task
behind, so the boundary is the backstop, not the checker.

Inside an asynchronous function, `DEFER` may await: `DEFER
AWAIT task`, `DEFER detach_task(task)`, `DEFER
detach_group(group)`, and `DEFER AWAIT group.join()` count as
the one consumption, deferred to scope exit, and the cleanup
future is driven to completion there. Borrowing the task in
the body before exit, with `is_done` or `cancel`, is fine; a
second consumption anywhere, and a cleanup capturing an
already consumed task, are compile errors. A borrow-only
cleanup such as `DEFER print(task.is_done())` consumes
nothing, so the body still consumes the task itself.

## Task groups

`TaskGroup`, imported explicitly from `std::asynchronous`, is
structured concurrency. `group.spawn(future)` registers the
task with the group and returns its must-use `Task OF T`
handle for the result or for cancellation; awaiting the
handle consumes the handle, and the group still tracks
completion. `AWAIT group.join()` consumes the group, waits
for every spawned task to settle, and propagates the first
failure by completion order after cancelling the remaining
tasks and running their cleanups; a sibling cleanup failure
chains into the join error. Cancelling the join cancels every
child the same way. The group is owned like a task: leaving
it unjoined and undetached is a compile error.
`detach_group(group)` consumes the group and detaches every
task spawned into it. Spawning into a group after it was
joined, detached, or transferred is a compile error through
every name for the group: the binding, a reference alias, a
struct field, or a container element. A stored group spawns
and joins directly through its place, as in
`holder.group.spawn(work())`, `(groups AT 0).spawn(work())`,
or `AWAIT (by_name AT "g").join()`, with no reference alias
workaround: `spawn` and `join` take mutable variable self,
so the place must be a mutable place (a mutable or reference
root through mutable fields, tuple elements, array elements,
and map entries). Spawning or joining through a dynamic
index is a compile error, because the exact group cannot be
tracked. Groups nest, and a group may spawn inside a task.

```freya run
FROM std IMPORT asynchronous
FROM std::asynchronous IMPORT block_on_task, TaskGroup

PRIVATE ASYNCHRONOUS FUNCTION work(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE Future OF integer:
    AWAIT asynchronous::sleep(1)

    RETURN x + 1
END FUNCTION work

PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF integer:
    MUTABLE VALUE VARIABLE group: TaskGroup = NEW TaskGroup()
    IMMUTABLE VALUE VARIABLE a: Task OF integer = group.spawn(work(10))
    IMMUTABLE VALUE VARIABLE b: Task OF integer = group.spawn(work(20))
    IMMUTABLE VALUE VARIABLE total: integer = AWAIT a

    AWAIT group.join()

    RETURN total + AWAIT b
END FUNCTION run

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(block_on_task(run()))
END FUNCTION main
```

**Results**

```text
32
```

Scheduling is cooperative and single-threaded: a task runs until it
awaits something incomplete, completes, or fails. `AWAIT` on an
already-completed future does not suspend, and neither does a
channel send or receive that can proceed at once in queue order. `asynchronous::yield_now()`
completes on the next turn, which requeues the caller behind other
runnable tasks. Timers (`asynchronous::sleep(ms)`), channel receives and sends
(`asynchronous::recv OF T(channel)`, completing with `Maybe OF T`;
`asynchronous::send OF T(channel, value)`, completing with `boolean` - `FALSE` when
the channel closed before the send landed), and file reads and writes
(`fs::read_asynchronous(path)`, completing with `Result OF string AND string`;
`fs::write_asynchronous(path, text)`, completing with `Result OF integer
AND string`, the byte count), and HTTP/HTTPS fetches
(`https::get_asynchronous(url)`, `https::get_ca_asynchronous(url, ca_pem)`, and
`https::request_asynchronous(...)` with its explicit redirect and proxy policy,
completing with `Result OF string AND string`; see [HTTP and
HTTPS](../stdlib/https.md)), and TCP socket operations
(`tcp::TcpStream::connect_asynchronous(host, port)`, `stream.read_asynchronous(max)`,
`stream.write_asynchronous(text)`, the `*_bytes_asynchronous` forms, and
`listener.accept_asynchronous()`, completing with the same `Result` values as
the synchronous forms; see [std/tcp](../stdlib/tcp.md)), and child
processes (`process::Command::output_asynchronous`, `status_asynchronous`,
`spawn_asynchronous`, and `spawn_piped_asynchronous`, and the `Child`
`wait_asynchronous`, `write_stdin_asynchronous`, `read_stdout_asynchronous`, and
`read_stderr_asynchronous` forms, completing with the same `Result`
values as the synchronous forms; see
[std/process](../stdlib/process.md)) are the readiness
sources. The loop parks
in the libuv reactor until a timer fires, a channel wakes it, a socket
is ready, or queued work completes. File and TCP name-resolution work
runs on the libuv threadpool, and HTTPS transfers run on libcurl's
multi handle driven by socket readiness in the reactor, so the loop
never blocks on either. Waiting costs no polling.
An asynchronous anonymous function uses
the same capture rules as any other: `ASYNCHRONOUS ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE total (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE Future OF integer THEN x + total`, or the block form
ending with `END`. The expression body may `AWAIT`; its value is the
future's result.

A `SELECT` statement inside an asynchronous function suspends the
task until a case is ready, its `AFTER` timeout expires, or
its `DEFAULT` arm runs, without blocking the event loop;
other tasks keep running. Cancelling the task removes a
select send that has not landed. In synchronous code the
same statement blocks the current thread. See
[Threads and channels](threads-and-channels.md#select).

## The threadpool

Asynchronous file operations and TCP name resolution queue on the libuv
threadpool instead of spawning a thread per operation. Asynchronous HTTPS
does not use the pool: transfers run on libcurl's multi handle in the
reactor, so a saturated pool cannot delay a fetch and concurrent
transfers are bounded by sockets, not by the pool size. The pool is
process-global: every event loop in the process shares it, so
at most pool-size operations run at once and the rest queue in
order. Its size is libuv's `UV_THREADPOOL_SIZE` environment
variable, default 4, read once when the pool first initializes
(at the first asynchronous file operation or TCP name resolution). Set it in the
environment that starts the process:

```sh
UV_THREADPOOL_SIZE=16 freya run main.frey
```

A set value must be decimal digits forming 1 to 1024, the
libuv maximum. Any other value - empty, zero, negative,
signed, spaced, non-numeric, trailing junk, or above 1024 -
fails the operation with a `Failure` naming the variable,
before the pool initializes; correcting the variable lets a
later operation initialize it. Freya validates the value
instead of passing it to libuv's own parsing, where 0 and
non-numeric text would silently become a pool of 1 and a
negative value would wrap to 1024. Changing the variable
after the pool has initialized has no effect, and a pool an
embedder initialized before Freya's first asynchronous
operation keeps its size: the size is fixed for the life of
the process.

Methods can be asynchronous in implement blocks, class bodies (including
`STATIC ASYNCHRONOUS FUNCTION`), and trait declarations:
`ASYNCHRONOUS FUNCTION name(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE Future OF T: ... END`.
Calling one creates the future without running the body, and
`SELF` is captured by value at the call, so the future may
outlive the receiver expression; mutations of `SELF` inside
the body do not write back to the caller.

## Errors and cancellation

A runtime error inside a task is captured into its future and
re-raised at the `AWAIT` or `block_on_task` that observes it, with
the original location. `exit` is not captured; it ends the
program.

`task.cancel()` requests cooperative cancellation and returns
whether this call made the request: `FALSE` when the task is
already done or cancellation was already requested. Cancellation
is delivered at the next await point; awaiting a cancelled task
fails with `task cancelled`. Code between await points always
runs to the next suspension, so cancellation never interrupts a
half-updated structure. Deferred cleanups (`DEFER` and `USING`)
registered by the task run when cancellation is delivered.
For asynchronous file work the distinction is queued versus running: work
still queued on the threadpool is cancelled and never runs, so a
cancelled queued write does not land; work already running is not
interrupted, completes its future as cancelled at once, and discards
its result when it finishes. For asynchronous HTTPS and TCP the operation
itself is cancelled: a cancelled fetch closes its sockets
mid-transfer, a cancelled
connect creates no stream, a cancelled accept takes no
connection, and a cancelled read or write leaves the stream
usable. For asynchronous child processes the operation itself is
cancelled the same way: a cancelled `output_asynchronous` or
`status_asynchronous` kills and discards its child, while a
cancelled `wait_asynchronous`, pipe read, or pipe write leaves
the child running and usable. Cancellation propagates through the futures a task
awaits, so cancelling a task that awaits a helper awaiting
`read_asynchronous` cancels the read; it does not cancel a spawned
task the cancelled task was awaiting, or an operation other
tasks still await.
`task.is_done()` and
`future.is_done()` report completion without suspending.

```freya run
FROM std IMPORT asynchronous
FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task

PRIVATE ASYNCHRONOUS FUNCTION slow() RETURNS IMMUTABLE VALUE Future OF integer:
    AWAIT asynchronous::sleep(10000)

    RETURN 1
END FUNCTION slow

PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF void:
    IMMUTABLE VALUE VARIABLE task: Task OF integer = spawn_task(slow())

    print(task.cancel())
    print(task.cancel())
    detach_task(task)
END FUNCTION run

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    block_on_task(run())
END FUNCTION main
```

**Results**

```text
true
false
```

A detached task still pending when the outermost
`block_on_task` returns is dropped as cancellation: its
deferred cleanups run, their failure or `exit` is suppressed
under the `block_on_task` result, and no background executor
keeps it alive for a later `block_on_task`. Awaiting it
afterwards fails with `task cancelled`. A pending owned task
at that boundary is a runtime error instead, as
[Task ownership](#task-ownership) states.

A wait cycle with no readiness source - a task awaiting itself,
directly or through others - is an `asynchronous deadlock` runtime
error, never a spin. Waiting on a channel is not a deadlock: a
send from another thread can satisfy it.

`AWAIT` outside an asynchronous function and `block_on_task` inside one
are type errors; the diagnostic names the form to use instead.
`main` cannot be asynchronous; drive the entry future with
`block_on_task`.

---

Previous: [Iterators and generators](iterators-and-generators.md) |
Next: [Threads and channels](threads-and-channels.md)
