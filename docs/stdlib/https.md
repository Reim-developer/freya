# HTTP and HTTPS

The native client speaks HTTP/1.1 and returns the response
body as a `Result<string, string>`. TLS is mbedTLS, linked
through Bzlmod; it is never hand-rolled. Policy is explicit:
redirects are followed only when the caller asks with a
budget, and a proxy is used only when the caller names one or
opts into the environment.

```text
import "std/https.typed.frey" as https
```

## Functions

| Function | Type | Semantics |
| --- | --- | --- |
| `std.http_get(url)` | `Result<string, string>` | GET an `http://` or `https://` URL. Redirects are not followed and the connection is always direct. |
| `std.https_get(url)` | `Result<string, string>` | GET an `https://` URL; an `http://` URL is `Err`. Redirects are not followed. |
| `std.https_get_ca(url, ca_pem)` | `Result<string, string>` | GET an `https://` URL verified against an explicit CA bundle in PEM form. |
| `std.async_https_get(url)` | `Future<Result<string, string>>` | Async form of `std.https_get`; the fetch runs off the event loop. |
| `std.async_https_get_ca(url, ca_pem)` | `Future<Result<string, string>>` | Async form of `std.https_get_ca`. |
| `std.http_request(method, url, headers, body, max_redirects, allow_https_downgrade, ca_pem, proxy_url, proxy_username, proxy_password, use_env_proxy)` | `Result<string, string>` | One request with explicit redirect and proxy policy; see below. |
| `std.async_http_request(...)` | `Future<Result<string, string>>` | Async form of `std.http_request` with the same arguments; the whole redirect chain runs off the event loop. |

The typed import surface in `std/https.typed.frey` exposes
`get`, `get_ca`, `get_async`, and `get_ca_async` for the GET
forms, plus `request`, `request_async`, `get_follow`, and
`get_follow_async`, whose policy arguments have names and
defaults. `https.DEFAULT_MAX_REDIRECTS` is the default
redirect budget, 10.

## Certificate verification

Verification is always required. There is no insecure mode and
no flag to disable it. The trust roots are, in order:

1. The explicit CA bundle passed as `ca_pem`, for private PKI
   and local test servers. In `std.http_request` it applies to
   every `https://` hop, so a redirect may upgrade a plain
   `http://` start to a verified `https://` hop. An empty
   `ca_pem` means the system roots.
2. The file named by the `SSL_CERT_FILE` environment variable,
   when it is set.
3. The platform root store: the Windows `ROOT` certificate
   store, `/etc/ssl/cert.pem` on macOS, and the usual CA bundle
   paths on Linux.

When no roots can be loaded the request is `Err`; it never falls
back to an unverified connection. The hostname is checked
against the certificate and sent as SNI, and TLS 1.2 is the
minimum version. Through a proxy tunnel the certificate is
still verified against the origin host, never the proxy. A
verification failure is `Err` with the mbedTLS verify detail in
the message.

## Request and response semantics

- URLs must start with `http://` or `https://`; the scheme
  matches case-insensitively. Userinfo, whitespace and control
  bytes, an empty host, and a port outside 1..65535 are `Err`.
  IPv6 literal hosts use brackets, as in
  `https://[::1]:8443/`. A fragment is dropped; the query
  string is sent.
- The method must be an HTTP token. Headers are
  `"Name: value"` lines in a `string[]`; pass `[]` for none.
  The client owns `Host`, `Content-Length`, `Connection`,
  `Transfer-Encoding`, `Proxy-Authorization`, and
  `Proxy-Connection`: setting one is `Err`, so a caller header
  cannot duplicate framing or credentials. At most 128 headers
  are accepted.
- The body is sent as bytes with a `Content-Length` the client
  computes; a body over 64 MiB is `Err`.
- The status code is not part of the result. A final response
  body is `Ok` whatever the status, including 404 and a 3xx
  that is not followed. Transport failures, policy rejections,
  and malformed responses are `Err`.
- Chunked transfer encoding is decoded and `Content-Length` is
  honored. Interim 1xx responses are skipped. `HEAD`, 204, and
  304 responses have an empty body. The response is capped at
  64 MiB and the socket times out after 30 seconds of
  inactivity; both are `Err`.
- A peer that aborts mid-handshake or mid-response is `Err`,
  never a process exit.

## Redirect policy

`std.http_request` follows 301, 302, 303, 307, and 308
responses that carry a `Location` header, up to
`max_redirects` hops. The budget must be between 0 and 100.
A budget of 0 disables following: the 3xx body is returned
like any other. Exceeding a positive budget is `Err`. Other
3xx statuses, and a redirect status without `Location`, are
final responses.

- Relative `Location` values resolve against the current URL
  per RFC 3986, including scheme-relative `//host/path`,
  absolute-path, query-only, and dot-segment forms. A redirect
  to a scheme other than `http` or `https` is `Err`.
- Method rewriting follows RFC 9110: 303 turns any method
  except `HEAD` into `GET` and drops the body; 301 and 302
  turn `POST` into `GET` and drop the body; 307 and 308
  preserve the method and body exactly. A dropped body also
  drops the caller's `Content-*` headers.
- When a redirect changes the origin (scheme, host, or port),
  `Authorization`, `Cookie`, and `Cookie2` headers are
  stripped before the next hop. Other headers are kept.
- An `https://` to `http://` redirect is `Err` unless
  `allow_https_downgrade` is `true`. The downgrade is never
  silent.
- A redirect that would revisit the same method and URL is
  `Err` ("redirect loop detected") before the repeated request
  is sent. A 303 from `POST /submit` to `GET /submit` is a
  different method and is followed.

## Proxy policy

A proxy is used only when `proxy_url` is non-empty or
`use_env_proxy` is `true`. Otherwise the connection is direct
and the environment is not consulted.

- `proxy_url` is an `http://` URL for the proxy itself, such as
  `http://127.0.0.1:8080`. A missing port means 8080. A path or
  query is `Err`. An `https://` proxy URL is `Err`: the
  connection to the proxy is plain HTTP, and an `https://`
  target is protected by a `CONNECT` tunnel plus TLS to the
  origin.
- For an `http://` target the request goes to the proxy in
  absolute form. For an `https://` target the client opens a
  `CONNECT` tunnel and then runs TLS to the origin through it.
  Proxy selection is re-evaluated on every redirect hop, so a
  chain may move between direct, plain-proxy, and tunnel hops.
- Proxy credentials are explicit: `proxy_username` and
  `proxy_password` are sent as HTTP Basic
  `Proxy-Authorization`, on the plain-proxy request or the
  `CONNECT` request, never inside the tunnel where the origin
  could see them. Userinfo in `proxy_url` is `Err`; a password
  without a username is `Err`. There is no Digest or NTLM
  support: a proxy that still answers 407 is `Err`
  ("proxy authentication required (407)").
- With `use_env_proxy`, and only then, the environment is
  read: `HTTPS_PROXY` or `https_proxy` for `https://` targets,
  `HTTP_PROXY` or `http_proxy` for `http://` targets, with the
  uppercase name checked first and an empty value treated as
  unset. Values may be `http://host:port` or bare `host:port`.
  A value with userinfo is `Err`, for the same reason as
  `proxy_url`: credentials are passed explicitly, and the
  explicit credential arguments also apply to an
  environment-selected proxy. An explicit `proxy_url` wins over
  the environment and is never bypassed.
- `NO_PROXY` or `no_proxy` bypasses an environment-selected
  proxy. Entries are separated by commas or spaces and match
  case-insensitively: `*` matches every host; a domain entry,
  with or without a leading dot, matches the host and its
  subdomains; an IP literal entry matches only itself; an IPv4
  CIDR entry such as `127.0.0.0/8` matches hosts in the range;
  and an entry with `:port` matches only that port. There is no
  implicit bypass: `localhost` is proxied unless it is listed.

## Examples

```freya run
import "std/https.typed.frey" as https

async function fetch(url: string) -> Future<string>:
    let result: Result<string, string> =
        await https.get_follow_async(url)
    return result.unwrap_or("fetch failed")
end

function main() -> void:
    print(https.DEFAULT_MAX_REDIRECTS)
    print(std.https_get("http://example.com/").is_err())
    print(std.http_get("ftp://example.com/").is_err())
    print(https.request("GET", "http://example.com/", [],
        max_redirects: -1).is_err())
end
// output:
// 10
// true
// true
// true
```

The example checks policy and validation only, so it runs
without a network. Point `fetch` at a real `https://` endpoint and drive
it with `std.block_on` to fetch a body, following redirects
with the default budget.

---

Previous: [std/json](json.md) | Next: [std/reflect](reflect.md)
