# Hippo

Hippo is the Freya web framework: a router, handlers,
and middleware over HTTP/1.1, written in Freya on
`std/tcp`, with HTTPS serving over `std/tls` (mbedTLS).
It is a package in `libs/hippo` of the Freya repository,
not part of the standard library.

Depend on it explicitly from `deps.frey`, naming the
subdirectory and the exact revision. Hippo versions with
prefixed `hippo/v<version>` tags; until the first such tag
is published, pin the revision that carries 0.1.0:

```text
var hippo: deps::Dependency = d.git("hippo",
    "https://github.com/Reim-developer/freya.git",
    rev: "291879e92fdffbcf92b928ac5128e6ebd0a5deb1",
    subdir: "libs/hippo")
```

`freya pkg install` vendors only this directory into
`vendor/hippo` and locks the pin in `freya.lock`. Declare
the crate over the vendored package in `build.frey`:

```text
b.crate("hippo", root: "vendor/hippo/mod.frey")
```

Then import it by crate name:

```text
import hippo from hippo

private function main() -> void:
    mutable var app: hippo::App = hippo::app()
    app.middleware(hippo::header_middleware("X-Powered-By", "Hippo"))
    app.get("/", anonymous function (request: hippo::Request) -> hippo::Response =>
        hippo::text("hello, hippo"))
    app.get("/users/:id", anonymous function (request: hippo::Request) -> hippo::Response:
        return hippo::json_text("{{\"id\":\"" +
            request.param("id").unwrap_or("") + "\"}")
    end)
    app.listen(8080).expect("hippo listen on 8080")
end
```

HTTPS is the same application with an explicit
certificate: `hippo::tls_config_from_files(cert_path,
key_path)` reads the two files the caller names (an
unreadable file is an `Err` naming its path), or
`hippo::tls_config(cert_pem, key_pem)` takes PEM text
directly, and `app.listen_tls(port, config)` terminates
TLS in Hippo through `std/tls`. There is no implicit
certificate discovery and no plaintext fallback: plain
HTTP to a TLS port fails its handshake and is closed
without a response. The certificate chain (leaf first)
and key are validated before the socket binds, so an
expired certificate or a mismatched key fails at
startup with the reason. The floor is TLS 1.2, ALPN
offers only `http/1.1`, no client certificate is
requested, and session resumption is off.

The full guide is
[docs/guide/hippo.md](../../docs/guide/hippo.md). The
runnable examples are [examples/hello](examples/hello)
and [examples/https](examples/https) (`freya pkg install`,
`freya build --backend native`, then `./build/hello`, or
`CERT_PATH=cert.pem KEY_PATH=key.pem ./build/https`, from
that directory; plain `freya build` only renders the
default CMake project into `build/` and produces no
binary), and the native tests are
[tests/hippo_test.frey](tests/hippo_test.frey)
(`freya test libs/hippo/tests/hippo_test.frey` from the
repository root), including a verified HTTPS round trip
and a plain-HTTP-to-TLS-port refusal.

This slice serves HTTP/1.1, one request per connection,
with bounded headers and bodies, over plain TCP or TLS.

## License

Apache-2.0. See [LICENSE](../../LICENSE) and
[NOTICE](../../NOTICE) in the repository root.
