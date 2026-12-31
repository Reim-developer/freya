# std/fs

Filesystem access. File contents are text: `read` and `write`
move the exact string bytes with no newline translation on any
platform, and the `text` pair is the explicit translation.
Failure is a `Failure` value, never a runtime error. The error names the path and the OS reason: `Failure("path: os error")`; rename names both paths.

```text
FROM std IMPORT fs
```

| Function | Type | Semantics |
| --- | --- | --- |
| `read(path)` | `Result OF string AND string` | Whole file, exact bytes. Failure is `Failure("path: os error")`; invalid UTF-8 content is `Failure("path: invalid UTF-8")`. Files over 64 MiB are `Failure`. |
| `read_text(path)` | `Result OF string AND string` | Like `read`, then CRLF and CR line endings are normalized to LF. The only newline translation on read, explicit in the name. |
| `write(path, content)` | `Result OF integer AND string` | Creates or truncates and writes the exact string bytes; `Success` is bytes written. |
| `write_text(path, content)` | `Result OF integer AND string` | Like `write`, but LF line endings are written as CRLF, the Windows text convention, on every platform. An existing CRLF stays one CRLF and a lone CR is written as data. `Success` is the byte count on disk, after translation. |
| `exists(path)` | `boolean` | Whether the path exists. |
| `remove(path)` | `Result OF integer AND string` | Removes a file or empty directory. |
| `mkdir(path)` | `Result OF integer AND string` | Creates one directory; the parent must already exist. |
| `read_dir(path)` | `Result OF (ARRAY OF string) AND string` | Entry names, excluding dot entries. |
| `read_bytes(path)` | `Result OF (ARRAY OF integer) AND string` | Whole file as byte values 0..255, exact bytes with no UTF-8 validation. Files over 64 MiB are `Failure`. |
| `write_bytes(path, bytes)` | `Result OF integer AND string` | Creates or truncates and writes byte values 0..255; a value outside that range is `Failure`. |
| `remove_all(path)` | `Result OF integer AND string` | Removes a file or a directory tree. A missing path is `Success`. |
| `rename(from, to)` | `Result OF integer AND string` | Renames a file or directory, with platform rename semantics for an existing target. |
| `is_dir(path)` | `boolean` | Whether the path exists and is a directory. |
| `mkdir_all(path)` | `Result OF integer AND string` | Creates a directory and every missing parent. An existing directory is `Success`. |
| `modified_ms(path)` | `Result OF integer AND string` | Modification time in milliseconds since the Unix epoch. |
| `set_modified_ms(path, milliseconds)` | `Result OF integer AND string` | Sets the modification time. |
| `temp_dir(prefix)` | `Result OF string AND string` | Creates a fresh directory under the system temporary directory named `<prefix>-<random hex>`; the caller removes it, typically with `remove_all`. |
| `glob(dir, pattern)` | `Result OF (ARRAY OF string) AND string` | Entry names in `dir` matching `pattern`, where `*` matches any run of characters and `?` exactly one. Names only; the pattern never crosses a directory boundary. |
| `walk_files(dir, max_depth)` | `Result OF (ARRAY OF string) AND string` | Every non-directory entry under `dir`, recursively, as paths joined onto `dir` with `/`, visited in sorted name order depth-first. `max_depth` bounds the descent explicitly: 0 lists only entries directly in `dir`, 1 also one directory below; negative is `Failure`. Symlinked directories are followed, so the bound also limits a symlink cycle. An unreadable directory is `Failure`, never silently skipped. |
| `read_asynchronous(path)` | `Future OF (Result OF string AND string)` | Reads the whole file off the event loop; same result contract as `read`. |
| `write_asynchronous(path, content)` | `Future OF (Result OF integer AND string)` | Writes off the event loop; same result contract as `write`. |

Newline translation is never silent: the plain pair moves exact
bytes on Linux, macOS, and Windows alike, so a CRLF file read
with `read` keeps its CR bytes and a string written with
`write` lands byte for byte. A text round trip preserves LF
line endings as CRLF on disk and reads them back as LF.

```freya check
FROM std IMPORT fs

PRIVATE FUNCTION load(IMMUTABLE VALUE path: string) RETURNS IMMUTABLE VALUE Result OF string AND string:
    IMMUTABLE VALUE VARIABLE text: string = fs::read(path) OTHERWISE ERROR
    IMMUTABLE VALUE VARIABLE written: integer = fs::write(path + ".copy", text) OTHERWISE ERROR

    print(written)

    RETURN Success(text)
END FUNCTION load

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(load("notes.txt").is_success())
    print(fs::exists("notes.txt"))
END FUNCTION main
```

---

Previous: [std/time](time.md) | Next: [std/io](io.md)
