# std/tls

TLS server sockets over mbedTLS, the server mirror of
[std/tcp](tcp.md) and of the [std/https](https.md) client.
A listener is configured with an explicit certificate
chain and private key in PEM form: there is no implicit
certificate discovery, no self-signed fallback, and no
plaintext mode. The certificate and key are validated
before the socket binds - parse, the validity window of
every certificate in the chain, and key pairing - so an
expired certificate or a mismatched key is a `Failure` at
bind, with the reason, not a failure at the first client.

The floor is TLS 1.2. ALPN offers only `http/1.1`, no
client certificate is requested, and session resumption
is off: every connection handshakes in full. A stream and
a listener are distinct types with private handles, values
copy like other class values, and closing twice is a
no-op. Closing a listener never invalidates a stream it
accepted. Failure is a `Failure` value, never a runtime
error. Distinct streams and listeners may be created,
used, and closed concurrently from several threads;
closing a stream or listener concurrently with an
operation on that same value is the caller's
synchronization.

```text
FROM std IMPORT tls
```

| Function | Type | Semantics |
| --- | --- | --- |
| `tls::TlsListener::bind(port, cert_pem, key_pem)` | `Result OF tls::TlsListener AND string` | Listens on `port` on all interfaces, presenting the PEM chain `cert_pem` (leaf first, then intermediates) with the matching unencrypted PEM key `key_pem`. Empty text is `Failure`: the certificate is always explicit. Port 0 asks the system for a free port; read it back with `local_port`. |
| `listener.local_port()` | `Result OF integer AND string` | The port the listener is bound to: the assigned port when `bind` asked for port 0. |
| `listener.accept()` | `Result OF tls::TlsStream AND string` | The next connection; blocks until one arrives. The handshake is not done here. |
| `stream.read(max)` | `Result OF string AND string` | Up to `max` bytes; empty at end of stream. The first read or write completes the handshake. Inactivity over 30 seconds is a `Failure`. |
| `stream.write(text)` | `Result OF integer AND string` | Writes all of `text` or fails; `Success` is the byte count. |
| `stream.read_bytes(max)` | `Result OF (ARRAY OF integer) AND string` | Up to `max` bytes as values 0..255; empty at end of stream. The byte form of `read`, for binary protocols. Like `read`, the first call completes the handshake. |
| `stream.write_bytes(bytes)` | `Result OF integer AND string` | Sends byte values 0..255; `Success` is the count sent. Every value is validated before sending, so an out-of-range value is `Failure` and sends nothing. Like `write`, the first call completes the handshake. |
| `stream.close()` | `void` | Sends `close_notify` when the handshake completed, then closes gracefully as `std/tcp` does; closing twice is a no-op. |
| `listener.close()` | `void` | Closes the listener; closing twice is a no-op. Accepted streams keep serving. |

The handshake completes on the stream's first read or
write, in that caller's thread, so a hostile or stalled
peer blocks only its own connection, never the accept
loop. A peer that speaks plain HTTP to a TLS port, or
does not finish the handshake within 10 seconds, is an
`Failure` naming the handshake failure from that first call,
and later reads and writes on the stream return the same
diagnostic instead of retrying on a dead socket. Nothing
is ever answered in plaintext on a TLS listener.

```freya check
FROM std IMPORT fs
FROM std IMPORT tls

PRIVATE FUNCTION serve_once(IMMUTABLE VALUE port: integer) RETURNS IMMUTABLE VALUE Result OF string AND string:
    IMMUTABLE VALUE VARIABLE cert_pem: string = fs::read("cert.pem") OTHERWISE ERROR
    IMMUTABLE VALUE VARIABLE key_pem: string = fs::read("key.pem") OTHERWISE ERROR
    IMMUTABLE VALUE VARIABLE listener: tls::TlsListener =
        tls::TlsListener::bind(port, cert_pem, key_pem) OTHERWISE ERROR
    IMMUTABLE VALUE VARIABLE stream: tls::TlsStream = listener.accept() OTHERWISE ERROR
    IMMUTABLE VALUE VARIABLE request: string = stream.read(8192) OTHERWISE ERROR
    IMMUTABLE VALUE VARIABLE sent: integer = stream.write("hello over tls") OTHERWISE ERROR

    print(sent)

    stream.close()
    listener.close()

    RETURN Success(request)
END FUNCTION serve_once

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(serve_once(8443).is_success())
END FUNCTION main
```

---

Previous: [std/tcp](tcp.md) | Next: [std/typing](typing.md)
