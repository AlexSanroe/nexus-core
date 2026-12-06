# NEXUS Implementation Backlog

Persistent engineering roadmap tracking completed compiler/runtime foundations and queued self-hosting, language, optimizer, standard library, and ecosystem work.

## Batch 1 — Compiler Semantics, Closures, Ownership & Unified CLI (Completed)
- **Unified Build & CLI**:
  - Updated `Makefile` to build `nexusc`, `nexus-dyn`, `nexus`, and `nexus_self` targets across `perf`/`size`/`debug`/`lowpower` modes.
  - Updated `src/nexus_cli.c` so `nexus fmt` routes `.nx`/`.nxs` files to `nexusc fmt` while retaining dynamic `.nxd` formatting, and added `nexus bench`/`deploy`/`docs` passthroughs to `nexusc`.
- **Ownership, Move Semantics & RAII Guards**:
  - Enforced single-move / use-after-move / loop-move checks in `src/sema.c` with branch/loop ownership state merging (`OWN_ALIVE`, `OWN_MOVED`, `OWN_MAYBE_MOVED`).
  - Added conditional `__nx_live_N` RAII drop guards across `src/ast.h`, `src/sema.c`, and `src/ir.c`, overwrite-drops on reassignment, reinitialization-after-move tracking, and auto-synthesized `Struct__drop` for composite owned structs.
- **True Capturing Closures (`Fn(Args) -> R`)**:
  - Added `TYPE_CLOSURE`, `EXPR_LAMBDA`, and `EXPR_FN_TO_CLOSURE` across `src/ast.h`, `src/parser.c`, `src/mono.c`, `src/tagged_union.c`, `src/sema.c`, and `src/ir.c`.
  - Supported multi-level lexical captures (up to 128-byte inline `__env: [u64; 16]`), mutable closure environments, lambda parameter/return type inference (`|x| => expr`), and automatic `fn(...) -> R` to `Fn(...) -> R` wrapper thunks compatible with all 6 compiler backends (`C`, `LLVM`, `x64`, `ELF64`, `ARM64`, `WASM`).
- **Generic Function Type Inference & Trait Bounds**:
  - Parsed `<T: Trait>` bounds in `src/parser.c`, recorded explicit checks in `src/mono.c`, unified omitted type parameters and enforced trait bounds at call sites in `src/sema.c`.
- **Verification**:
  - `tests/ownership_closures_test.nx` (closures, type inference, trait bounds, RAII conditional/overwrite/composite/closure drops).
  - `tests/bad_move.nx` & `tests/bad_trait_bound.nx` negative compiler enforcement tests.

## Batch 2 — Self-Hosting Compiler Parity (`selfhost/`) (Completed)
- **Modular Pure-NEXUS Compiler Architecture (`selfhost/`)**:
  - `selfhost/common.nx`: Growable `MemPool` arenas, `ByteBuf`, FNV-1a hashing, normalized path helpers, and `SrcRegistry` structured `file:line:col` source caret diagnostics.
  - `selfhost/lexer.nx`: Full NEXUS lexer (UTF-8 BOM, nested `/* */` comments, `r#"..."#` raw strings, `"""..."""` multi-line strings, escapes + `\xNN`, char literals, `0x`/`0b`/`0o` + `_`, scientific floats).
  - `selfhost/ast.nx` & `selfhost/parser.nx`: Arena-indexed AST & semantic type system supporting imports, structs, enums (unit + tagged unions), `trait` & `impl` blocks, generic `<T: Trait>` bounds, `ptr<T>`/`[T; N]`/`slice<T>`/`&T`/`&mut T`, `Fn(...)` closures, lambdas, unary `~`, `match`/`if` expressions, `try`, `defer`, `unsafe`.
  - `selfhost/loader.nx`: Canonical deduplicating multi-module loader with `std/` resolution.
  - `selfhost/mono.nx`: Generic struct/enum/impl/fn monomorphizer with bound-check recording and tagged-union struct lowering.
  - `selfhost/sema.nx`: Full static type checker, struct layout + cycle detection, trait/impl completeness and bound checks, arbitrary-depth `ClosureFrame` captures (128B inline limit, mutable captures, `fn -> Fn` wrapper thunks), functor `op_call`, operator overloading, `&T`/`&mut T`/`ptr`/`unsafe`/`mut` enforcement, ownership single-move + branch/loop merging, and composite `drop` synthesis.
  - `selfhost/ir.nx` & `selfhost/ir_verify.nx`: Linked-list NX-IR lowering, RAII `__nx_live_N` guard slots + conditional/overwrite drops, `defer`, `try`, slice bounds checks, dead-function pruning, and static IR verifier pass.
  - `selfhost/codegen_x64.nx`, `selfhost/codegen_elf64.nx`, `selfhost/codegen_c.nx`, `selfhost/nexus_self.nx`: Direct Win64 PE32+ (`.exe`, zero C/GCC fallback, deterministic `TimeDateStamp = 0`), direct Linux x86_64 ELF64 (`.elf`), and portable C11 emitter with legacy positional (`nexus_self <in.nx> <out> [--linux]`) and modern subcommand CLI (`build`, `run`, `check`, `--verify-ir`, `--ir`, `--tokens`, `--emit-c`, `--target x64|native|linux-x64|c`).
- **Bootstrap & Test Parity Verification**:
  - `src/parser.c` fixed (`at_gt`) for nested generic closing delimiters (`Vec<ptr<u8>>`) during Stage 1 bootstrap.
  - Verified multi-stage bootstrap chain cleanly: Stage 1 (`nexusc`) builds Stage 2 (`nexus_self.exe`, both `-O3` C backend and direct Zero-GCC `--target x64`); Stage 2 compiles `selfhost/nexus_self.nx` -> Stage 3 (`nexus_self_stage3.exe`); Stage 3 compiles `selfhost/nexus_self.nx` -> Stage 4 (`nexus_self_stage4.exe`) with byte-identical SHA-256 (`Stage 3 == Stage 4` across all rebuilds).
  - Verified 21/21 non-network positive tests (`core_lang_test`, `generics_vec_test`, `gen_fn_bounds_test`, `tagged_union_global_test`, `ownership_closures_test`, `v6_lang_power_test`, `v7_sync_test`, `v72_power_test`, `v73_power_test`, `v74_power_test`, `v8_complete_test`, `v9_gc_dyn_test`, `lexer_ir_modes_test`, `ir_opt_pass_test`, `ai_compute_test`, `intmap_test`, `stdlib_power_test`, `universal_v4_test`, `deep_v6_test`, `tls_test`, `batch2_selfhost_test`) pass identically through Stage 1, Stage 2, and Stage 3 (`exit 0`), `tests/selfhost_ext_features.nx` (`&T`/`&mut T`/`~`/`r#"..."#`) passes through Stage 2 & Stage 3, `examples/selfhost_v2_demo.nx` exits `55` via Stage 2 & Stage 3, and `examples/linux_hello.nx --target linux-x64` emits SHA-256 identical `elf64-x86-64` binaries across Stage 2 & Stage 3.
  - Verified 7/7 negative tests (`bad_cycle`, `bad_move`, `bad_mut`, `bad_mut_self`, `bad_trait_bound`, `bad_unsafe`, `bad_closure_move`) fail with expected compiler diagnostics (`exit 1`) across Stage 1, Stage 2, and Stage 3.
- **Documented Bootstrap Limitations**:
  - Windows sandbox host executes PE32+ binaries natively; Linux ELF64 (`--target linux-x64`) is verified by SHA-256 identity and `objdump` ELF64 structure while runtime execution requires a Linux host, and ARM64/LLVM/WASM/DYN targets remain handled by `nexusc`/`nexus-dyn`.
  - ELF64 backend uses raw Linux syscalls (`sys_read`/`sys_write`/`sys_open`/`sys_close`/`sys_brk`/`sys_exit`) without dynamic `PT_INTERP`/libc linking.
  - Full borrow-checker lifetime/aliasing rules on `&T`/`&mut T`, `async`/`await`, `dyn Trait`, `comptime`, macros, unified `str`, and SIMD belong to Batch 3 (`src/parser.c` also defers `&T`/`~` parser parity to Batch 3 unification).

## Batch 3 — Language Completeness & Memory Safety Extensions
- Borrow checker & lifetime checks (`&T` / `&mut T` aliasing and escaping reference checks). *(VERIFIED)*
- Native `async`/`await` state machine lowering in `nexusc` and `selfhost/` backed by work-stealing `Reactor` (`std/async.nx`). *(VERIFIED)*
- Dynamic trait objects (`dyn Trait` fat-pointer vtables) and compile-time evaluation (`comptime` blocks / `const fn`). *(VERIFIED)*
- Hygenic macro expansion pass in `nexusc` and `selfhost/` (`macro` & `name!(...)` with lexical hygiene, imports, and recursion guard). *(VERIFIED)*
- Unified managed `str` type across `.nx`/`.nxd`. *(VERIFIED — `docs/STR_ABI.md`, `std/str_rt.nx`, `std/str.nx`, `src/nexus_vm.c`, Stage 1/2/3 & Stage 3 == Stage 4 SHA-256)*
- Native SIMD vector types (`f32x4`, `f32x8`, `i64x4`) lowering to AVX2/SSE2/NEON/WASM SIMD intrinsics. *(VERIFIED — `std/simd.nx`, Stage 1/2/3 C `-O3` / `--target x64` / `linux-x64` / `arm64` / `llvm` / `wasm`, 5 negative tests, Stage 3 == Stage 4 SHA-256)*

## Batch 4 — Optimizer, Native Backends & Debugging
- SSA/mem2reg, copy propagation, LICM, inlining, devirtualization, and linear-scan register allocation (`src/ir_opt.c`, `selfhost/ir_opt.nx`) + native backends (`codegen_x64.c`, `codegen_elf64.c`, `codegen_arm64.c`, `codegen_llvm.c`, `selfhost/codegen_{c,x64,elf64}.nx`). *(VERIFIED — `tests/opt_b4_test.nx`, 19/19 regressions across S1/S2/S3, C/x64/LLVM/WASM/ELF64/ARM64, Stage 3 == Stage 4 SHA-256 `DD46627B64FF91CC175CF6A7AF2EE8CA6AB7A6E458CD25B0A3BD00309EFAC1E0`)*
- Cross-platform native Mach-O / PE / ELF emission without external C compiler fallback and hardware DWARF/CodeView debug info + profiler symbols.
- Incremental artifact cache and module-level parallel compilation in `nexusc`.

## Batch 5 — Native Stdlib, Ecosystem & Tooling Unification
- Expand compiled `.nx` standard library (`std/io.nx`, `std/collections.nx`, `std/http.nx`, `std/json.nx`, `std/crypto.nx`, `std/async.nx`, `std/sql.nx`, `std/ml.nx`, `std/gfx.nx`, `std/test.nx`) backed exclusively by verified runtime primitives.
- Rewrite `tools/nexus-pkg.js`, `tools/c2nexus.js`, and `tools/lsp/nexus-lsp.js` in native NEXUS so the compiler/toolchain has zero external Node.js dependency.
- Unify `.nx` and `.nxd` compiler/VM pipelines under one language specification and add C/Rust/NEXUS comparative benchmark suites with reproducible hardware measurements.
