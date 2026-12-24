# Hippo, the web framework

Hippo is Freya's web framework: a router, handlers, and
middleware over HTTP/1.1, in the `libs/hippo` package of
the Freya repository. It is a package, not part of the
standard library, so an application depends on it
explicitly and the exact version it builds against is
locked like any other dependency.

## Depending on Hippo

Declare it in `deps.frey` as a git dependency naming the
subdirectory it lives in and the exact revision. Hippo
versions with prefixed `hippo/v<version>` tags; until the
first such tag is published, pin the revision that carries
0.1.0:

```text
import std::deps from std as deps

public function manifest(d: deps::Deps) -> deps::Manifest:
    d.package("app", version: "0.1.0")
    var hippo: deps::Dependency = d.git("hippo",
        "https://github.com/Reim-developer/freya.git",
        rev: "291879e92fdffbcf92b928ac5128e6ebd0a5deb1",
        subdir: "libs/hippo")
    return d.manifest([hippo])
end
```

`freya pkg install` clones the repository into a staging
directory inside the FreyaPackages store, checks out the
revision, installs only `libs/hippo` read-only at
`FreyaPackages/hippo@0.1.0/`, and records the pin and the
package tree hash in `freya.lock`:

```text
hippo	0.1.0	git:https://github.com/Reim-developer/freya.git@291879e92fdffbcf92b928ac5128e6ebd0a5deb1#subdir=libs/hippo	sha256:<hex>
```

The same declaration from the command line is
`freya pkg add hippo --git https://github.com/Reim-developer/freya.git --rev 291879e92fdffbcf92b928ac5128e6ebd0a5deb1 --subdir libs/hippo`.
No crate declaration in `build.frey` is needed: the
`deps.frey` declaration and the lock pin are the whole
declaration, and the application imports it by crate
name, `import hippo from hippo`. See
[Packages](packages.md#the-freyapackages-store) for the
store location and the `FREYA_PACKAGES` override.
Build and run the application with the native backend,
which executes the graph and places the binary at
`build/<target>`:

```sh
freya pkg install
freya build --backend native
./build/app
```

Plain `freya build` selects the default CMake backend and
only renders the generated project into `build/`; it
produces no binary until `--build` also runs CMake, which
places the binary under `build/build/`. See
[Build system](build-system.md).

## An application

```text
import hippo from hippo

private function main() -> void:
    mutable var app: hippo::App = hippo::app()
    app.middleware(hippo::header_middleware("X-Powered-By", "Hippo"))
    app.middleware(hippo::cors_middleware("*"))
    app.get("/", anonymous function (request: hippo::Request) -> hippo::Response =>
        hippo::text("hello, hippo"))
    app.get("/users/:id", anonymous function (request: hippo::Request) -> hippo::Response:
        return hippo::json_text("{{\"id\":\"" +
            request.param("id").unwrap_or("") + "\"}")
    end)
    app.post("/echo", anonymous function (request: hippo::Request) -> hippo::Response:
        match request.json():
            Ok(value):
                return hippo::json_value(value, status: 201)
            end
            Err(message):
                return hippo::text("not json: " + message, status: 400)
            end
        end
    end)
    app.listen(8080).expect("hippo listen on 8080")
end
```

The runnable form is
[`libs/hippo/examples/hello`](../../libs/hippo/examples/hello),
which depends on Hippo by path so it runs inside the
repository; its `deps.frey` shows the git form above.
From that directory, `freya pkg install`,
`freya build --backend native`, and `./build/hello` serve
it on port 8080.
[`libs/hippo/examples/https`](../../libs/hippo/examples/https)
is the same application over TLS, run the same way with
`CERT_PATH=cert.pem KEY_PATH=key.pem ./build/https`.

## Routing

`app.get`, `post`, `put`, `patch`, `delete`, and `head`
register a handler for a pattern; `app.route(method,
pattern, handler)` is the general form. A pattern is
`/`-separated segments: a literal matches itself,
`:name` captures one segment into `request.param("name")`,
and a trailing `*` captures the remaining path as
`request.param("*")`. The first matching route in
registration order wins. A path with no route is 404; a
path routed only under other methods is 405 with an
`Allow` header. `HEAD` falls back to the `GET` route and
the body is stripped on the wire.

## Requests and responses

A handler is a `hippo::Handler`,
`Function(hippo::Request) -> hippo::Response`. The
request carries the upper-case `method`, the
percent-decoded `path`, the raw `query`, `headers` as
`"Name: value"` lines, the text `body`, and the captured
`params`; `request.header(name)`,
`request.query_param(name)`, and `request.json()` read
them without reparsing by hand.

Responses are values built by `hippo::text`,
`hippo::html`, `hippo::json_text`, `hippo::json_value`,
`hippo::empty`, and `hippo::redirect`, each taking an
explicit `status:` when it is not the default.
`response.with_header(name, value)` returns a copy with
one header appended. `Content-Length` and `Connection`
are written by the framework exactly once; declaring
them in a response replaces, never duplicates.

## Middleware

A middleware is a `hippo::Middleware`,
`Function(hippo::Request, hippo::Handler) -> hippo::Response`:
it receives the request and the rest of the chain as
`next`, and may answer itself, pass a changed request
on, or change the response on the way back. Middleware
registered first runs outermost, and it wraps routing
itself, so its headers land on 404 and 405 responses
too. `hippo::header_middleware(name, value)` stamps one
header on every response; `hippo::cors_middleware(origin)`
answers CORS preflights and stamps
`Access-Control-Allow-Origin` on the rest. The origin is
explicit: `"*"` only when any origin may read responses.

## Serving and testing

`app.listen(port)` serves on all interfaces until the
process ends; bind and accept failures are `Err` values.
Each connection runs on its own thread, answers one
HTTP/1.1 request, and closes (`Connection: close`).
Header blocks over `hippo::MAX_HEADER_BYTES` are answered
431 and bodies over `hippo::MAX_BODY_BYTES` 413, before
any handler runs; chunked request bodies are refused
400.

## Serving HTTPS

`app.listen_tls(port, config)` serves the same
application over TLS, terminating it in Hippo through
[`std/tls`](../stdlib/tls.md) (mbedTLS) instead of
requiring a proxy in front. The certificate is explicit:
`config` is a `hippo::TlsConfig` holding the certificate
chain and private key in PEM form, built from text the
application holds with `hippo::tls_config(cert_pem,
key_pem)`, or from files it names with
`hippo::tls_config_from_files(cert_path, key_path)`,
whose `Err` names the file that could not be read.
Nothing is discovered from a default location or the
environment, and there is no plaintext fallback: a peer
that speaks plain HTTP to a TLS port fails its handshake,
is closed without a response, and the server keeps
serving.

```text
var config: hippo::TlsConfig =
    hippo::tls_config_from_files("cert.pem", "key.pem")
        .expect("read the named TLS files")
app.listen_tls(8443, config).expect("hippo listen_tls")
```

The chain is leaf first, then any intermediates, and the
key is the matching unencrypted PEM private key. Both
are validated before the socket binds - parse, the
validity window of every certificate in the chain, and
key pairing - so an expired certificate or a mismatched
key is an `Err` at startup naming the reason, not a
failure at the first client. The floor is TLS 1.2, ALPN
offers only `http/1.1`, no client certificate is
requested, and session resumption is off.
`app.serve_tls(port, max_requests, config)` and
`app.serve_tls_listener(listener, max_requests)` are the
bounded and already-bound forms, mirroring `serve` and
`serve_listener`; the bound counts every accepted
connection, including one whose handshake then fails.

`app.handle(request)` answers a request through the
same middleware and routing without a socket, and
`hippo::request(method, target, headers:, body:)`
builds the request value, which is how the framework's
own tests drive it
([`libs/hippo/tests/hippo_test.frey`](../../libs/hippo/tests/hippo_test.frey)).
`app.serve(port, max_requests)` and
`app.serve_listener(listener, max_requests)` bound the
number of connections for tests and socket activation.
A bounded serve returns only after its connections are
fully handled and closed; the unbounded `listen` and
`listen_tls` forms serve until an accept failure;
`hippo::parse_request` and `hippo::render_response` are
the exact wire forms the server speaks.

---

Previous: [Packages](packages.md) |
Next: [Build system](build-system.md)
