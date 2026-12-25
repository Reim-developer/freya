# std/fs

Filesystem access. File contents are text: `read` and `write`
move the exact string bytes with no newline translation on any
platform, and the `text` pair is the explicit translation.
Failure is an `Err` value, never a runtime error. The error names the path and the OS reason: `Err("path: os error")`; rename names both paths.

```text
import std::fs from std as fs
```

| Function | Type | Semantics |
| --- | --- | --- |
| `read(path)` | `Result<string, string>` | Whole file, exact bytes. Failure is `Err("path: os error")`; invalid UTF-8 content is `Err("path: invalid UTF-8")`. Files over 64 MiB are `Err`. |
| `read_text(path)` | `Result<string, string>` | Like `read`, then CRLF and CR line endings are normalized to LF. The only newline translation on read, explicit in the name. |
| `write(path, content)` | `Result<int, string>` | Creates or truncates and writes the exact string bytes; `Ok` is bytes written. |
| `write_text(path, content)` | `Result<int, string>` | Like `write`, but LF line endings are written as CRLF, the Windows text convention, on every platform. An existing CRLF stays one CRLF and a lone CR is written as data. `Ok` is the byte count on disk, after translation. |
| `exists(path)` | `bool` | Whether the path exists. |
| `remove(path)` | `Result<int, string>` | Removes a file or empty directory. |
| `mkdir(path)` | `Result<int, string>` | Creates one directory; the parent must already exist. |
| `read_dir(path)` | `Result<string[], string>` | Entry names, excluding dot entries. |
| `read_bytes(path)` | `Result<int[], string>` | Whole file as byte values 0..255, exact bytes with no UTF-8 validation. Files over 64 MiB are `Err`. |
| `write_bytes(path, bytes)` | `Result<int, string>` | Creates or truncates and writes byte values 0..255; a value outside that range is `Err`. |
| `remove_all(path)` | `Result<int, string>` | Removes a file or a directory tree. A missing path is `Ok`. |
| `rename(from, to)` | `Result<int, string>` | Renames a file or directory, with platform rename semantics for an existing target. |
| `is_dir(path)` | `bool` | Whether the path exists and is a directory. |
| `mkdir_all(path)` | `Result<int, string>` | Creates a directory and every missing parent. An existing directory is `Ok`. |
| `modified_ms(path)` | `Result<int, string>` | Modification time in milliseconds since the Unix epoch. |
| `set_modified_ms(path, milliseconds)` | `Result<int, string>` | Sets the modification time. |
| `temp_dir(prefix)` | `Result<string, string>` | Creates a fresh directory under the system temporary directory named `<prefix>-<random hex>`; the caller removes it, typically with `remove_all`. |
| `glob(dir, pattern)` | `Result<string[], string>` | Entry names in `dir` matching `pattern`, where `*` matches any run of characters and `?` exactly one. Names only; the pattern never crosses a directory boundary. |
| `walk_files(dir, max_depth)` | `Result<string[], string>` | Every non-directory entry under `dir`, recursively, as paths joined onto `dir` with `/`, visited in sorted name order depth-first. `max_depth` bounds the descent explicitly: 0 lists only entries directly in `dir`, 1 also one directory below; negative is `Err`. Symlinked directories are followed, so the bound also limits a symlink cycle. An unreadable directory is `Err`, never silently skipped. |
| `read_async(path)` | `Future<Result<string, string>>` | Reads the whole file off the event loop; same result contract as `read`. |
| `write_async(path, content)` | `Future<Result<int, string>>` | Writes off the event loop; same result contract as `write`. |

Newline translation is never silent: the plain pair moves exact
bytes on Linux, macOS, and Windows alike, so a CRLF file read
with `read` keeps its CR bytes and a string written with
`write` lands byte for byte. A text round trip preserves LF
line endings as CRLF on disk and reads them back as LF.

```freya check
import std::fs from std as fs

private function load(path: string) -> Result<string, string>:
    var text: string = fs::read(path)?
    var written: int = fs::write(path + ".copy", text)?
    print(written)
    return Ok(text)
end

private function main() -> void:
    print(load("notes.txt").is_ok())
    print(fs::exists("notes.txt"))
end
```

---

Previous: [std/time](time.md) | Next: [std/io](io.md)
