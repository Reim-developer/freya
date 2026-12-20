# HTTP and HTTPS

The native client fetches one URL with an HTTP/1.1 `GET` and
returns the response body as a `Result<string, string>`. TLS is
mbedTLS, linked through Bzlmod; it is never hand-rolled.

```text
import "std/https.typed.frey" as https
```

## Functions

| Function | Type | Semantics |
| --- | --- | --- |
| `std.http_get(url)` | `Result<string, string>` | GET an `http://` or `https://` URL. |
| `std.https_get(url)` | `Result<string, string>` | GET an `https://` URL; an `http://` URL is `Err`. |
| `std.https_get_ca(url, ca_pem)` | `Result<string, string>` | GET an `https://` URL verified against an explicit CA bundle in PEM form. |
| `std.async_https_get(url)` | `Future<Result<string, string>>` | Async form of `std.https_get`; the fetch runs off the event loop. |
| `std.async_https_get_ca(url, ca_pem)` | `Future<Result<string, string>>` | Async form of `std.https_get_ca`. |

The typed import surface in `std/https.typed.frey` exposes the
same operations as `get`, `get_ca`, `get_async`, and
`get_ca_async`.

## Certificate verification

Verification is always required. There is no insecure mode and
no flag to disable it. The trust roots are, in order:

1. The explicit CA bundle passed to `std.https_get_ca` or
   `std.async_https_get_ca`, for private PKI and local test
   servers.
2. The file named by the `SSL_CERT_FILE` environment variable,
   when it is set.
3. The platform root store: the Windows `ROOT` certificate
   store, `/etc/ssl/cert.pem` on macOS, and the usual CA bundle
   paths on Linux.

When no roots can be loaded the request is `Err`; it never falls
back to an unverified connection. The hostname is checked
against the certificate and sent as SNI, and TLS 1.2 is the
minimum version. A verification failure is `Err` with the
mbedTLS verify detail in the message.

## Request and response semantics

- URLs must start with `http://` or `https://`. Userinfo,
  whitespace and control bytes, an empty host, and a port
  outside 1..65535 are `Err`. IPv6 literal hosts use brackets,
  as in `https://[::1]:8443/`. A fragment is dropped; the query
  string is sent.
- The request is `GET` with `Connection: close`. Redirects are
  not followed: a 3xx body is returned like any other, so the
  caller decides what to do with it. The status code is not
  part of the result.
- Chunked transfer encoding is decoded and `Content-Length` is
  honored. The response is capped at 64 MiB and the socket
  times out after 30 seconds of inactivity; both are `Err`.
- Proxies are not consulted: the connection is always direct.
- A peer that aborts mid-handshake or mid-response is `Err`,
  never a process exit.

```freya run
async function fetch(url: string) -> Future<string>:
    let result: Result<string, string> =
        await std.async_https_get(url)
    return result.unwrap_or("fetch failed")
end

function main() -> void:
    print(std.https_get("http://example.com/").is_err())
    print(std.http_get("ftp://example.com/").is_err())
end
// output:
// true
// true
```

The example checks URL validation only, so it runs without a
network. Point `fetch` at a real `https://` endpoint and drive
it with `std.block_on` to fetch a body.

---

Previous: [std/json](json.md) | Next: [std/reflect](reflect.md)
