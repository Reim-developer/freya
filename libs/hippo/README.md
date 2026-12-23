# Hippo

Hippo is the Freya web framework: a router, handlers,
and middleware over HTTP/1.1, written in Freya on
`std/tcp`. It is a package in `libs/hippo` of the Freya
repository, not part of the standard library.

Depend on it explicitly from `deps.frey`, naming the
subdirectory and the exact revision. Hippo versions with
prefixed `hippo/v<version>` tags; until the first such tag
is published, pin the revision that carries 0.1.0:

```text
var hippo: deps::Dependency = d.git("hippo",
    "https://github.com/Reim-developer/freya.git",
    rev: "e069ac8db6fbc26c8d753839a868ee879a4d33c6",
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
import hippo as hippo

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

The full guide is
[docs/guide/hippo.md](../../docs/guide/hippo.md). The
runnable example is [examples/hello](examples/hello)
(`freya pkg install`, `freya build --backend native`,
`./build/hello` from that directory; plain `freya build`
only renders the default CMake project into `build/` and
produces no binary), and the native tests are
[tests/hippo_test.frey](tests/hippo_test.frey)
(`freya test libs/hippo/tests/hippo_test.frey` from the
repository root).

This slice serves HTTP/1.1, one request per connection,
with bounded headers and bodies. There is no TLS server
yet: terminate TLS in front of Hippo or serve on a
trusted network.

## License

Apache-2.0. See [LICENSE](../../LICENSE) and
[NOTICE](../../NOTICE) in the repository root.
