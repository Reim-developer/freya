# HTTP and HTTPS

The native client speaks HTTP/1.1 and HTTP/2.
`https::request` returns the response body as a
`Result OF string AND string`; `https::request_full` returns
the status, headers, body, cookies, and negotiated version
as typed values. The client engine is libcurl, linked
through Bzlmod on its mbedTLS TLS backend with HTTP/2
through nghttp2; the HTTP client is never hand-rolled.
Ownership is unambiguous: libcurl owns HTTP transfer
semantics end to end (framing, redirects, cookies, proxy
authentication, `NO_PROXY` matching, content-encoding
decoding, and URL parsing), and Freya is the thin explicit
wrapper that maps the `std/https` API and policy to
libcurl options and libcurl results back to the API.
Policy is explicit: redirects are followed
only when the caller asks with a budget, and a proxy is used
only when the caller names one or opts into the environment.

```text
FROM std IMPORT https
```

## Functions

| Function | Type | Semantics |
| --- | --- | --- |
| `https::get_any_scheme(url)` | `Result OF string AND string` | GET an `http://` or `https://` URL. Redirects are not followed and the connection is always direct. |
| `https::get(url)` | `Result OF string AND string` | GET an `https://` URL; an `http://` URL is `Failure`. Redirects are not followed. |
| `https::get_ca(url, ca_pem)` | `Result OF string AND string` | GET an `https://` URL verified against an explicit CA bundle in PEM form. |
| `https::get_asynchronous(url)` | `Future OF (Result OF string AND string)` | Asynchronous form of `https::get`; the fetch runs off the event loop. |
| `https::get_ca_asynchronous(url, ca_pem)` | `Future OF (Result OF string AND string)` | Asynchronous form of `https::get_ca`. |
| `https::request(method, url, headers, body = EMPTY STRING, max_redirects = 10, ...)` | `Result OF string AND string` | One request with explicit redirect and proxy policy; every policy argument has a name and a default, listed below. |
| `https::request_asynchronous(method, url, headers, ...)` | `Future OF (Result OF string AND string)` | Asynchronous form of `https::request` with the same arguments; the whole redirect chain runs off the event loop. |
| `https::request_full(method, url, headers, ...)` | `Result OF https::HttpResponse AND string` | The same arguments as `https::request`; `Success` carries `status`, `headers`, `body`, `cookies`, and `version` as typed fields. |
| `https::request_full_asynchronous(method, url, headers, ...)` | `Future OF (Result OF https::HttpResponse AND string)` | Asynchronous form of `https::request_full`. |
| `https::get_follow(url, max_redirects = 10, ...)` | `Result OF string AND string` | GET with the redirect and proxy policy of `https::request`. |
| `https::get_follow_asynchronous(url, ...)` | `Future OF (Result OF string AND string)` | Asynchronous form of `https::get_follow`. |

The policy arguments of `request`, `request_asynchronous`,
`get_follow`, and `get_follow_asynchronous` have names and defaults:
`body`, `max_redirects`, `allow_https_downgrade`, `ca_pem`,
`proxy_url`, `proxy_username`, `proxy_password`,
`use_env_proxy`, `connect_timeout_ms`, `read_timeout_ms`,
`total_timeout_ms`, `http_version`, `accept_encoding`,
`client_cert_pem`, `client_key_pem`, `use_cookie_jar`,
`cookie_jar`, and `allow_ntlm_proxy_auth`. `request_full` and `request_full_asynchronous` return an
`https::HttpResponse` structure with `status`, `headers`, `body`,
`cookies`, and `version` fields; `https::header(response, name)` returns the
last value of a response header as an `Maybe OF string`, and
`https::headers_all(response, name)` returns every value in
wire order. `https::DEFAULT_MAX_REDIRECTS` is the default
redirect budget, 10.

## HTTP version

`http_version` is explicit policy: `"auto"`, `"1.1"`, or
`"2"`. In `AUTO`, an `https://` hop offers `h2` and
`http/1.1` through ALPN and speaks whichever the server
negotiates, and a plain `http://` hop speaks HTTP/1.1.
`"1.1"` offers only `http/1.1`. `"2"` requires HTTP/2: over
`https://` the server must negotiate `h2` through ALPN, and
over plain `http://` the client speaks h2c with prior
knowledge; a server that cannot do either is `Failure`, never a
silent downgrade. Over `https://` the mismatch is reported
after the transfer, so the request may already have been
sent when the `Failure` is returned. Through a `CONNECT` or SOCKS tunnel the
same rules apply inside the tunnel. A plain HTTP proxy
speaks HTTP/1.1 absolute-form, so `"2"` for an `http://`
target through one is `Failure`; `AUTO` uses HTTP/1.1 there.
The negotiated version is the `version` field of the full
response: `"HTTP/2"` or the HTTP/1.x status-line version.
Redirect, cookie, and content-encoding policy apply
identically on both versions, and response headers are
returned as `Name: value` lines in wire order on both
(lowercase names on HTTP/2, as sent).

## Certificate verification

Verification is always required. There is no insecure mode and
no flag to disable it. The trust roots are, in order:

1. The explicit CA bundle passed as `ca_pem`, for private PKI
   and local test servers. In `https::request` it applies to
   every TLS layer of the request: each `https://` hop and an
   `https://` proxy connection, so a redirect may upgrade a
   plain `http://` start to a verified `https://` hop. An
   empty `ca_pem` means the system roots.
2. The file named by the `SSL_CERT_FILE` environment variable,
   when it is set.
3. The platform root store: the Windows `ROOT` certificate
   store, `/etc/ssl/cert.pem` on macOS, and the usual CA bundle
   paths on Linux.

When no platform roots are installed the handshake rejects
every certificate; the request is `Failure` and never falls back
to an unverified connection. The hostname is checked
against the certificate and sent as SNI, and TLS 1.2 is the
minimum version. Through a proxy tunnel the origin certificate
is still verified against the origin host, never the proxy; an
`https://` proxy's own certificate is verified against the
proxy host. A verification failure is `Failure`.

Mutual TLS is explicit: `client_cert_pem` and
`client_key_pem` present a client certificate to the origin.
Both must be given together, a malformed certificate or key
is `Failure`, and naming a client certificate for a plain
`http://` hop is `Failure` rather than silently ignoring it. The
certificate is presented only to the origin, never to a
proxy, so the credential cannot leak to an intermediary.

## Request and response semantics

- URLs must start with `http://` or `https://`; the scheme
  matches case-insensitively. Userinfo, whitespace and control
  bytes, an empty host, and a port outside 1..65535 are `Failure`.
  IPv6 literal hosts use brackets, as in
  `https://[::1]:8443/`. A fragment is dropped; the query
  string is sent.
- The method must be an HTTP token. Headers are
  `"Name: value"` lines in a `ARRAY OF string`; pass `ARRAY END` for none.
  The client owns `Host`, `Content-Length`, `Connection`,
  `Transfer-Encoding`, `Proxy-Authorization`, and
  `Proxy-Connection`: setting one is `Failure`, so a caller header
  cannot duplicate framing or credentials. At most 128 headers
  are accepted.
- The body is sent as bytes with a `Content-Length` the client
  computes; a body over 64 MiB is `Failure`.
- A final response body is `Success` whatever the status, including
  404 and a 3xx that is not followed. `https::request`
  returns the body alone; `https::request_full` also returns
  the final status and the final response headers as
  `"Name: value"` lines in wire order, duplicates preserved.
  Transport failures, policy rejections, and malformed
  responses are `Failure`.
- Chunked transfer encoding is decoded and `Content-Length` is
  honored. Interim 1xx responses are skipped, at most 16
  before the final response; a peer sending more is `Failure`
  ("too many interim responses"), so an endless
  `100 Continue` flood cannot hold a request open. `HEAD`,
  204, and 304 responses have an empty body. The response is capped at
  64 MiB. Timeouts are explicit arguments:
  `connect_timeout_ms` bounds establishing each connection,
  `read_timeout_ms` bounds inactivity while sending and
  receiving, and `total_timeout_ms` bounds the whole request
  including redirects and proxy negotiation; 0 selects the
  30 second default for connect and read and disables the
  total deadline. Name resolution shares the connect budget:
  resolving the target, the proxy, or a `socks5://` target
  locally starts that connection's budget, the connect wait
  gets whatever remains, and the total deadline caps
  resolution when it expires first. The read timeout never
  bounds resolution. A timeout is `Failure` naming which
  deadline fired: `dns resolution timeout exceeded` when the
  connect budget expires during resolution, `connect timeout
  exceeded` while connecting, `read timeout exceeded` on
  inactivity, and `total timeout exceeded` at the total
  deadline in any phase. Values are capped at 600000
  milliseconds.
- A peer that aborts mid-handshake or mid-response is `Failure`,
  never a process exit.
- Content encoding is explicit: `accept_encoding` lists the
  codings the caller accepts (`gzip`, `deflate`, `br`), the
  client sends it as `Accept-Encoding` and returns the body
  decoded through zlib and brotli. A coding outside the list,
  an unknown coding, and a corrupt or truncated body are
  `Failure`; the decoded body is capped at 64 MiB like a plain
  one. An empty `accept_encoding` sends no header and rejects
  an encoded response. A caller `Accept-Encoding` header
  overrides the argument on the wire, and decoding follows
  it. Response headers are returned as received, so
  `Content-Encoding` and `Content-Length` describe the wire
  body, not the decoded one.

## Sessions and verb helpers

`https::session(...)` builds a `Session` naming the policy
once: default headers, cookie jar, redirect budget, CA
bundle, proxy, timeouts, HTTP version, content encoding,
client certificate, and the NTLM opt-in, each an explicit
named argument
with the same defaults as `request`. Verb methods return
the full `HttpResponse` and update the session cookie jar
from every response, so a login flow is:

```freya check
FROM std IMPORT https

PRIVATE FUNCTION login(IMMUTABLE VALUE url: string,
	IMMUTABLE VALUE account_url: string,
	IMMUTABLE VALUE credentials: JsonValue) RETURNS IMMUTABLE VALUE Result OF https::HttpResponse AND string:
	MUTABLE VALUE VARIABLE session: https::Session = https::session()
	IMMUTABLE VALUE VARIABLE logged_in: https::HttpResponse =
		session.post_json(url, credentials) OTHERWISE ERROR
	IMMUTABLE VALUE VARIABLE page: https::HttpResponse =
		session.get(account_url) OTHERWISE ERROR

	RETURN Success(page)
END FUNCTION login
```

Methods are `get`, `head`, `delete`, `post`, `put`,
`patch`, `post_json`, and `put_json`, plus `request` for
any method. Per-request headers append after session
headers. `post_json` and `put_json` stringify a
`JsonValue` body and send `Content-Type: application/json`
unless the caller named a content type;
`https::response_json(response)` parses a response body as
JSON, and `https::ok(response)` checks for a 2xx status.
Module-level `https::post`, `https::put`, `https::patch`,
`https::delete`, and `https::head` run one request through a
fresh session with the named policy. `https::get` stays the
body-only https form; `session.get` returns the full
response. Nothing is persisted beyond the session value.

## Cookie jar

Cookies are explicit opt-in. With `use_cookie_jar` set, the
`cookie_jar` entries are sent where they match and
`request_full` returns the updated jar in the response
`cookies` field; the caller owns persistence, and nothing is
stored between requests implicitly. Passing entries without
the opt-in is `Failure`.

One entry is one string in `Set-Cookie` shape:
`name=value; Domain=example.com; Path=/app; Expires=1893456000;
Secure; HttpOnly; HostOnly`, where `Expires` is unix seconds
and `HostOnly` marks a cookie set without a `Domain`
attribute. Matching is libcurl's cookie engine: a `Domain` attribute
must domain-match the request host or the cookie is refused,
host-only cookies go only to the exact host, `Path` must
path-match, `Secure` cookies travel only over `https`
except to a loopback origin, which libcurl treats as a
trustworthy origin, and `Max-Age` takes precedence over
`Expires`. Expired cookies
are deleted from the jar and never sent; session cookies
stay in the returned jar until the caller drops them.
`Set-Cookie` is honored on every redirect hop, and the
`Cookie` header is recomputed per hop, so a redirect to
another origin never receives the first origin's cookies. A
caller `Cookie` header is kept and extended with matching
jar cookies, never replaced.

## Redirect policy

`https::request` follows 301, 302, 303, 307, and 308
responses that carry a `Location` header, up to
`max_redirects` hops. The budget must be between 0 and 100.
A budget of 0 disables following: the 3xx body is returned
like any other. Exceeding a positive budget is `Failure`. Other
3xx statuses, and a redirect status without `Location`, are
final responses.

- Relative `Location` values resolve against the current URL
  per RFC 3986, including scheme-relative `//host/path`,
  absolute-path, query-only, and dot-segment forms. A redirect
  to a scheme other than `http` or `https` is `Failure`.
- Method rewriting is libcurl's: 303 turns `POST` and `PUT`
  into `GET` and drops the body; 301 and 302 turn `POST`
  into `GET` and drop the body; 307 and 308 preserve the
  method and body exactly. Other methods keep their method
  on 303 while the body is dropped. Caller headers,
  including `Content-Type`, are kept when the body is
  dropped; `Content-Length` is dropped with the body.
- When a redirect changes the host, caller `Authorization`
  and `Cookie` headers are stripped before the next hop.
  Other headers are kept.
- An `https://` to `http://` redirect is `Failure` unless
  `allow_https_downgrade` is `TRUE`. The downgrade is never
  silent.
- Redirect loops are not detected separately: a loop
  follows until the redirect budget is spent, then the
  request is `Failure` ("too many redirects").

## Proxy policy

A proxy is used only when `proxy_url` is non-empty or
`use_env_proxy` is `TRUE`. Otherwise the connection is direct
and the environment is not consulted.

- The `proxy_url` scheme names the wire protocol explicitly:
  `http://` is a plain HTTP proxy, `https://` is an HTTP proxy
  reached over TLS verified against the proxy host,
  `socks5://` is SOCKS5 with the target resolved locally, and
  `socks5h://` is SOCKS5 with the hostname sent to the proxy
  for remote resolution. The DNS choice is the caller's; there
  is no defaulting between `socks5://` and `socks5h://`. A
  missing port means 8080 for `http://`, 443 for `https://`,
  and 1080 for SOCKS. A path or query is `Failure`, as is any
  other scheme.
- For an HTTP or HTTPS proxy, an `http://` target goes to the
  proxy in absolute form and an `https://` target opens a
  `CONNECT` tunnel, then TLS to the origin through it. For a
  SOCKS5 proxy, both target kinds tunnel and the request is
  origin-form. The proxy is selected once, from the
  initial URL, and kept across redirect hops; `NO_PROXY`
  matching still applies per hop inside libcurl.
- Proxy credentials are explicit: `proxy_username` and
  `proxy_password`, never userinfo in `proxy_url` (which is
  `Failure`) and never inside a tunnel where the origin could see
  them. A password without a username is `Failure`. For an HTTP
  or HTTPS proxy no credential is sent preemptively: when
  the proxy answers 407, libcurl answers the challenge,
  Digest before Basic (MD5, MD5-sess, SHA-256, and
  SHA-256-sess, with `BIND auth TO qop` or no qop, including a
  stale-nonce retry), on the plain-proxy request or the
  `CONNECT` request alike.
- NTLM proxy authentication is explicit opt-in:
  `allow_ntlm_proxy_auth` (default `FALSE`) permits answering
  an NTLM challenge with NTLMv2. With the opt-in set, no
  credential is sent preemptively; the challenge decides, in
  the order Digest, NTLM, then Basic. The handshake runs on
  the challenged connection for both absolute-form and
  `CONNECT` hops. `proxy_username` is `DOMAIN\user` or a UPN;
  the workstation name is never sent. libcurl answers
  NTLMv2 when the proxy offers extended session security
  and target information, as current proxies do; a proxy
  that does not offer them may be answered with NTLMv1,
  which libcurl has no option to refuse. The opt-in
  requires proxy credentials and an
  `http://` or `https://` proxy; naming it for a SOCKS5
  proxy or without credentials is `Failure`. Without the opt-in
  an NTLM-only proxy is `Failure` ("proxy authentication
  required (407)"), as is a proxy that still answers 407
  after authentication. For SOCKS5 the
  credentials are the RFC 1929 username/password
  authentication, offered as the only method, so an
  authenticated request never silently downgrades to
  no-auth; each credential is at most 255 bytes.
- With `use_env_proxy`, and only then, the environment is
  read: `HTTPS_PROXY` or `https_proxy` for `https://` targets,
  `HTTP_PROXY` or `http_proxy` for `http://` targets, then
  `ALL_PROXY` or `all_proxy` when the scheme-specific variable
  is unset, with the uppercase name checked first and an empty
  value treated as unset. Values may carry any of the four
  proxy schemes or be bare `host:port`, which means a plain
  HTTP proxy. A value with userinfo is `Failure`, for the same
  reason as `proxy_url`: credentials are passed explicitly,
  and the explicit credential arguments also apply to an
  environment-selected proxy. An explicit `proxy_url` wins over
  the environment and is never bypassed.
- `NO_PROXY` or `no_proxy` bypasses an environment-selected
  proxy. Matching is libcurl's, per redirect hop: entries
  are separated by commas or spaces and match
  case-insensitively; `*` matches every host; a domain
  entry, with or without a leading dot, matches the host
  and its subdomains; an IP literal entry matches only
  itself, by address, so `::1` matches `0:0::1` and an IP
  suffix such as `.0.0.1` does not match `127.0.0.1`; an
  IPv4 or IPv6 CIDR entry such as `127.0.0.0/8` or
  `fd00::/8` matches hosts in the range. Bracketed IPv6
  entries and `:port` entries do not match. There is no
  implicit bypass: `localhost` is proxied unless it is
  listed.

## Examples

```freya run
FROM std IMPORT https

PRIVATE ASYNCHRONOUS FUNCTION fetch(IMMUTABLE VALUE url: string) RETURNS IMMUTABLE VALUE Future OF string:
    IMMUTABLE VALUE VARIABLE result: Result OF string AND string =
        AWAIT https::get_follow_asynchronous(url)

    RETURN result.value_or("fetch failed")
END FUNCTION fetch

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(https::DEFAULT_MAX_REDIRECTS)
    print(https::get("http://example.com/").is_failure())
    print(https::get_any_scheme("ftp://example.com/").is_failure())
    print(https::request("GET", "http://example.com/", ARRAY END,
        max_redirects: -1).is_failure())
    print(https::request_full("GET", "http://example.com/", ARRAY END,
        proxy_url: "gopher://127.0.0.1:70").is_failure())
END FUNCTION main
```

**Results**

```text
10
true
true
true
true
```

The example checks policy and validation only, so it runs
without a network. Point `fetch` at a real `https://` endpoint and drive
it with `block_on_task` from `std::asynchronous` to fetch a body, following redirects
with the default budget.

---

Previous: [std/json](json.md) | Next: [std/reflect](reflect.md)
