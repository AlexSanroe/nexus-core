# NEXUS 1.0.0 Language Specification (Frozen)

## 1. Execution Model & Architecture
NEXUS 1.0.0 provides two unified tiers under a single toolchain:
- **Dynamic Runtime (`nexus-dyn`, ~300 KB):** NaN-boxed 64-bit bytecode VM, Cycle-Safe Tracing GC, Shape-Polymorphic Inline Caching (PropIC), and a **3-Tier Native JIT** (`JIT_I64` GPR + Bitwise, `JIT_F64` SSE2, `JIT_TENSOR` 15-reg SSE2, plus native ARM64/AArch64 `JIT_I64`).
- **Static Systems Compiler (`nexusc`):** 7-target native compiler (Win64 PE, Linux ELF64, ARM64 ELF64, WASM/HTML, Native C, LLVM IR, Bare-Metal OS Kernel).

## 2. Core Types & Values
- `nil`, `bool` (`true` / `false`), `num` (IEEE-754 float64 with exact 53-bit integer fast paths)
- `str` (immutable UTF-8 strings with `${expr}` interpolation and RFC-3629 `utf8_*` operations)
- `list` (`[a, b, c]`), `map` (`{ key: val }`), `bytes` (mutable binary buffer), `tensor` (packed float64 SIMD buffer)
- `fn` / closures, `class` / instances (3-level inheritance via `extends` or `<`, `this`, `super`)

## 3. Operators & Control Flow
- Arithmetic & Bitwise: `+ - * / % & | ^ << >>`
- Comparison & Logic: `== != < <= > >= and or ! in`
- Null-Safety & Ternary: `?.` (optional chaining), `??` (null coalescing), `cond ? a : b`
- Control Flow: `if`/`else`, `while`, `for x in seq`, `for k, v in map`, `for i, x in list`, `match val { 1..5 => ..., _ => ... }`, `try`/`catch`/`throw`

## 4. Scoped Module System
- `import "path/to/mod" as alias` compiles the module inside an isolated lexical scope, caches its exports map, and hides `_`-prefixed private symbols.
- `import "pkg"` remains supported for legacy flat inlining and recursive standalone `.exe` bundling (`nexus build`).

## 5. Stability & Compatibility Guarantee
All 1.0.0 syntax, bytecode semantics, standard library signatures, and CLI commands (`run`, `build`, `test`, `fmt`, `check`, `profile`, `debug`, `lsp`, `bindgen`, `pkg`, `studio`, `repl`) are frozen for the 1.x release line.