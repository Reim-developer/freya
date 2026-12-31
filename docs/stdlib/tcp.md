# std/tcp

TCP sockets. A stream and a listener are distinct types with private
handles: an arbitrary `integer` is never a socket, and a listener cannot
be read from. Values copy like other class values, so a copy names the
same socket; closing twice is a no-op. Failure is a `Failure` value, never
a runtime error. The error names the operation, the target, and the OS
reason where one exists: `connect to 127.0.0.1:1 failed: Connection
refused`, `tcp listen on port 80 failed: Permission denied`. A closed or
forged handle is named as not an open stream or listener. Distinct
streams and listeners may be created, used, and closed concurrently from
several threads, as when one thread accepts while another connects;
closing a stream or listener concurrently with an operation on that same
value is the caller's synchronization.

```text
FROM std IMPORT tcp
```

| Function | Type | Semantics |
| --- | --- | --- |
| `tcp::TcpStream::connect(host, port)` | `Result OF tcp::TcpStream AND string` | Connects to `host:port`. Name resolution and connection establishment together are bounded by 30 seconds; expiry during resolution is `Failure("dns resolution timeout exceeded")` and during connection establishment `Failure("connect timeout exceeded")`. Every resolved address is tried in order. |
| `stream.read(max)` | `Result OF string AND string` | Up to `max` bytes; empty at end of stream. Inactivity over 30 seconds is a `Failure`. |
| `stream.write(text)` | `Result OF integer AND string` | Bytes sent. Inactivity over 30 seconds is a `Failure`. |
| `stream.read_bytes(max)` | `Result OF (ARRAY OF integer) AND string` | Up to `max` bytes as values 0..255; empty at end of stream. The byte form of `read`, for binary protocols whose payload is not UTF-8 text. |
| `stream.write_bytes(bytes)` | `Result OF integer AND string` | Sends byte values 0..255; `Success` is the count sent. Every value is validated before sending, so an out-of-range value is `Failure` and sends nothing, never a partial prefix. |
| `stream.close()` | `void` | Closes the socket gracefully: FIN follows queued output and pending input is drained briefly, so a response already written is not discarded by a reset. Closing twice is a no-op. |
| `tcp::TcpListener::bind(port)` | `Result OF tcp::TcpListener AND string` | Listens on `port` on all interfaces. Port 0 asks the system for a free port; read it back with `local_port`. |
| `listener.local_port()` | `Result OF integer AND string` | The port the listener is bound to: the assigned port when `bind` asked for port 0. |
| `listener.accept()` | `Result OF tcp::TcpStream AND string` | The next connection; blocks until one arrives. |
| `listener.close()` | `void` | Closes the listener; closing twice is a no-op. |
| `tcp::TcpStream::connect_asynchronous(host, port)` | `Future OF (Result OF tcp::TcpStream AND string)` | The asynchronous form of `connect`: the same 30 second budget shared by resolution and connection establishment, waited for on the event loop. |
| `stream.read_asynchronous(max)` | `Future OF (Result OF string AND string)` | The asynchronous form of `read`: up to `max` bytes, empty at end of stream, the same 30 second inactivity bound. |
| `stream.write_asynchronous(text)` | `Future OF (Result OF integer AND string)` | The asynchronous form of `write`: bytes sent, possibly fewer than the text length. |
| `stream.read_bytes_asynchronous(max)` | `Future OF (Result OF (ARRAY OF integer) AND string)` | The asynchronous form of `read_bytes`. |
| `stream.write_bytes_asynchronous(bytes)` | `Future OF (Result OF integer AND string)` | The asynchronous form of `write_bytes`; every value is validated before sending. |
| `listener.accept_asynchronous()` | `Future OF (Result OF tcp::TcpStream AND string)` | The asynchronous form of `accept`: the next connection, waited for on the event loop with no deadline. |

## Asynchronous forms

The `*_asynchronous` forms carry the synchronous contract exactly:
the same `Result` values, error text, partial read and write
counts, end-of-stream emptiness, and deadlines (30 seconds
shared by resolution and connection establishment for
`connect_asynchronous`, 30 seconds of inactivity for reads and
writes, no deadline for `accept_asynchronous`). They wait on the
libuv reactor behind `block_on_task` instead of blocking the
event loop, so other tasks keep running. A stream or
listener is the same value in both forms and moves between
them freely: a stream from `connect_asynchronous` reads
synchronously, and a stream from `accept` reads with
`read_asynchronous`. A read and a write on one stream may wait at
once; concurrent operations in the same direction on one
stream race for the bytes, as concurrent synchronous calls
do.

Cancelling the awaiting task cancels the operation: a
cancelled connect creates no stream, a cancelled accept
takes no connection, and a cancelled read or write leaves
the stream usable. Closing a stream or listener with an
operation pending fails that operation with the
closed-handle `Failure` promptly; closing twice is a
no-op. An operation still pending when the outermost
`block_on_task` returns is dropped with its task, as other
asynchronous work is.

Name resolution for `connect_asynchronous` is the c-ares
resolution below. A numeric literal resolves locally and
never touches the network or the threadpool. A name queues
resolution on the libuv threadpool (see the threadpool
section of [Asynchronous and await](../guide/asynchronous.md), including
`UV_THREADPOOL_SIZE` validation), where expiry of the
shared deadline cancels the in-flight query; connection
establishment then tries every resolved address in order
on the event loop. Cancelling during resolution completes
the future cancelled at once: queued resolution never
runs, and running resolution finishes into the discard
with no socket created.

## Name resolution

DNS resolution is c-ares. A numeric IPv4 or IPv6 literal is parsed
locally and never touches the network. Any other host is resolved
asynchronously by c-ares inside the 30 second budget; expiry cancels
the in-flight query. c-ares reads the hosts file and the system DNS
configuration (`/etc/resolv.conf` and `/etc/hosts` on POSIX, the
adapter DNS servers and the Windows hosts file on Windows) for each
resolution, so configuration changes and VPN transitions apply to
the next connect without a restart. Search domains and resolver
options from that configuration are c-ares behavior.

The boundary is deliberate and differs from the platform
`getaddrinfo`: name-service-switch sources beyond the hosts file
and DNS do not answer here. NSS modules (for example systemd,
SSSD, or winbind sources), mDNS (`.local`) names, and split-DNS or
NRPT policy that the platform resolver applies internally are
bypassed; split-DNS follows the configuration c-ares reads, which
on a VPN may not match the platform resolver's per-domain routing.
Shorthand IPv4 forms the system resolver accepted, such as `127.1`,
are treated as names, not literals. Internationalized names must
be given in punycode; no IDNA conversion is performed. Resolution
failure is `Failure` naming the host and the c-ares reason, for
example `cannot resolve host 'nope.invalid': Domain name not
found`. Name resolution for `std/https` is separate: it belongs to
libcurl, the HTTP client engine.

```freya check
FROM std IMPORT tcp

PRIVATE FUNCTION fetch() RETURNS IMMUTABLE VALUE Result OF string AND string:
    IMMUTABLE VALUE VARIABLE stream: tcp::TcpStream = tcp::TcpStream::connect("127.0.0.1", 8080) OTHERWISE ERROR
    IMMUTABLE VALUE VARIABLE sent: integer = stream.write("ping") OTHERWISE ERROR

    print(sent)

    IMMUTABLE VALUE VARIABLE reply: string = stream.read(4096) OTHERWISE ERROR

    stream.close()

    RETURN Success(reply)
END FUNCTION fetch

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(fetch().is_success())
END FUNCTION main
```

---

Previous: [std/crypto](crypto.md) | Next: [std/tls](tls.md)
