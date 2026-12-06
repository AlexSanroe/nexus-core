# NEXUS Unified String (`str`) ABI Specification

`str` is the first-class managed UTF-8 string across both static `.nx` programs (`nexusc`, `nexus_self`) and the dynamic `.nxd` runtime (`nexus-dyn`).

## 1. Memory Layout (24-byte Value Descriptor + 16-byte Heap Prefix)

Static and dynamic C-ABI targets represent a `str` (`__NxStr` / `NxStrAbi`) with the identical 24-byte struct:

| Offset | Field | Type | Description |
| :--- | :--- | :--- | :--- |
| `0` | `ptr` | `ptr<u8>` (`const uint8_t*`) | NUL-terminated UTF-8 payload pointer |
| `8` | `len` | `usize` (`size_t`) | Byte length (excluding trailing NUL) |
| `16` | `cap` | `usize` (`size_t`) | `0` for static/literal strings; `>= len + 1` for heap-allocated RC strings |

When `cap > 0` and `ptr != null`, a 16-byte header sits immediately at `(ptr - 16)`:

| Offset from `ptr - 16` | Field | Type | Description |
| :--- | :--- | :--- | :--- |
| `0` | `rc` | `i64` (`int64_t`) | Strong reference count (`>= 1` while live; freed on transition to `0`) |
| `8` | `cap` | `usize` (`size_t`) | Allocated capacity of the payload buffer |

Literal coercions (`let s: str = "hello"`, `"hello" as str`) populate `{ ptr: "...", len: 5, cap: 0 }` with zero heap allocation and no-op retain/drop.

## 2. Deterministic RC Lifecycle Rules

- Every live `str` value held in a local, parameter, struct field, or expression register owns `+1` reference (or `cap == 0` for static literals).
- Loading an existing `str` binding (`EXPR_IDENT`, `EXPR_FIELD`, `EXPR_INDEX`, `*p`, capture load) emits `str__retain`.
- Parameters passed by value to a function (except `str__retain` itself) and local `str` variables run `__NxStr__drop(&slot)` at scope exit / `return` / `break` / `continue` / `defer` cleanup.
- Discarded `str` expression statements (`f();`) drop the returned value via `__NxStr__drop`.
- Reassignments (`x = rhs`, `box.field = rhs`) evaluate `rhs` first, drop the old value via `__NxStr__drop`, then store `rhs`.
- Composite structs containing `str` fields automatically receive synthesized `<Struct>__drop` destructors that drop all `str` fields cleanly.

## 3. Shared UTF-8 Semantics (`.nx` and `.nxd`)

- `s.len()` / `s.byte_len()` (`.nx`) and `len(s)` / `str_byte_len(s)` (`.nxd`) return UTF-8 byte count.
- `s.char_len()` / `s.utf8_len()` (`.nx`) and `str_char_len(s)` / `str_utf8_len(s)` (`.nxd`) return Unicode scalar/codepoint count.
- `s[i]` in both `.nx` and `.nxd` indexes by UTF-8 codepoint and yields a 1-character `str`. `s[lo..hi]` (`.nx`) / `str_utf8_slice(s, lo, hi)` (`.nxd`) slices by codepoint range.
- Index assignment `s[i] = ...`, invalid casts (e.g. `123 as str`), mixed type addition (`s + 42`), and returning `&str` to a local variable (`&local`) are rejected at compile time.
- Raw `ptr<u8> as str` and `str as ptr<u8>` require an `unsafe` block; literal `"..." as str` is safe.
- `std/str.nx` interops via `Str::from_str(s)`, `Str.to_str()`, `StrBuilder.push_managed(s)`, and `StrBuilder.build_str()`.
