# std/crypto

Cryptographic hashes and random bytes, computed by mbedTLS.
The seeded generator in [std/random](random.md) is not
cryptographic and never substitutes for `random_bytes` here.

```text
IMPORT std::crypto FROM std AS crypto
```

| Function | Type | Semantics |
| --- | --- | --- |
| `sha256(text)` | `string` | SHA-256 digest of the text as lowercase hex. |
| `sha256_file(path)` | `Result OF string AND string` | SHA-256 digest of the file's exact bytes as lowercase hex, streamed so the file is never materialized. An unreadable file is `Failure("path: os error")`. |
| `hmac_sha256(key, text)` | `string` | HMAC-SHA-256 of the text under the key, as lowercase hex. |
| `random_bytes(count)` | `string` | Cryptographic random bytes as lowercase hex, from the mbedTLS entropy source. Failure is a runtime error, never a seeded-generator fallback. |

```freya run
IMPORT std::crypto FROM std AS crypto

PRIVATE FUNCTION main() RETURNS void:
    print(len(crypto::sha256("freya")))
    print(len(crypto::hmac_sha256("key", "freya")))
    print(len(crypto::random_bytes(16)))
END FUNCTION main
```

**Results**

```text
64
64
32
```

---

Previous: [std/process](process.md) | Next: [std/tcp](tcp.md)
