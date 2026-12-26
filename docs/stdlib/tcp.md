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
import std::tcp from std as tcp
```

| Function | Type | Semantics |
| --- | --- | --- |
| `tcp::TcpStream::connect(host, port)` | `Result<tcp::TcpStream, string>` | Connects to `host:port`. Name resolution and connection establishment together are bounded by 30 seconds. |
| `stream.read(max)` | `Result<string, string>` | Up to `max` bytes; empty at end of stream. Inactivity over 30 seconds is a `Failure`. |
| `stream.write(text)` | `Result<integer, string>` | Bytes sent. Inactivity over 30 seconds is a `Failure`. |
| `stream.read_bytes(max)` | `Result<integer[], string>` | Up to `max` bytes as values 0..255; empty at end of stream. The byte form of `read`, for binary protocols whose payload is not UTF-8 text. |
| `stream.write_bytes(bytes)` | `Result<integer, string>` | Sends byte values 0..255; `Success` is the count sent. Every value is validated before sending, so an out-of-range value is `Failure` and sends nothing, never a partial prefix. |
| `stream.close()` | `void` | Closes the socket gracefully: FIN follows queued output and pending input is drained briefly, so a response already written is not discarded by a reset. Closing twice is a no-op. |
| `tcp::TcpListener::bind(port)` | `Result<tcp::TcpListener, string>` | Listens on `port` on all interfaces. Port 0 asks the system for a free port; read it back with `local_port`. |
| `listener.local_port()` | `Result<integer, string>` | The port the listener is bound to: the assigned port when `bind` asked for port 0. |
| `listener.accept()` | `Result<tcp::TcpStream, string>` | The next connection; blocks until one arrives. |
| `listener.close()` | `void` | Closes the listener; closing twice is a no-op. |

```freya check
import std::tcp from std as tcp

private function fetch() -> Result<string, string>:
    variable stream: tcp::TcpStream = tcp::TcpStream::connect("127.0.0.1", 8080) otherwise error
    variable sent: integer = stream.write("ping") otherwise error
    print(sent)
    variable reply: string = stream.read(4096) otherwise error
    stream.close()
    return Success(reply)
end

private function main() -> void:
    print(fetch().is_success())
end
```

---

Previous: [std/crypto](crypto.md) | Next: [std/tls](tls.md)
