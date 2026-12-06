# NEXUS Verification Matrix

Status legend: `PASS` = built & executed cleanly with expected result, `FAIL` = observed failure, `UNTESTED` = not yet executed in this environment, `N/A` = unsupported/out-of-scope for backend/stage.

| Feature | C Backend | x64 PE | ELF64 | ARM64 | WASM | Stage 1 | Stage 2 | Stage 3 | Stage 4 | Positive Tests | Negative Tests | Runtime Tests |
|---------|-----------|--------|-------|-------|------|---------|---------|---------|---------|----------------|----------------|---------------|
| Batch 1 (Ownership, Closures, Generics, CLI) | PASS | PASS | PASS (asm/emit) | PASS (emit) | PASS (emit) | PASS | PASS | PASS | PASS | `ownership_closures_test.nx` | `bad_move.nx`, `bad_trait_bound.nx` | PASS |
| Batch 2 (Self-Hosting Parity) | PASS | PASS | PASS (SHA-256 & objdump) | N/A | N/A | PASS | PASS | PASS | PASS | 22/22 suite + `selfhost_ext_features.nx` | 7/7 suite (`bad_*`) | PASS (PE32+) |
| B3-BORROW (`&T`/`&mut T` borrow & escape) | PASS | PASS | UNTESTED | UNTESTED | UNTESTED | PASS | PASS | PASS | PASS (build) | `borrow_safety_test.nx` | 4 (`bad_borrow_*.nx`) | PASS |
| B3-DYN (`dyn Trait` vtables) | PASS | PASS | UNTESTED | UNTESTED | UNTESTED | PASS | PASS | PASS | PASS (build) | `dyn_trait_test.nx` | `bad_dyn_impl.nx`, `bad_dyn_mut.nx` | PASS |
| B3-COMPTIME (`comptime` & `const fn`) | PASS | PASS | UNTESTED | UNTESTED | UNTESTED | PASS | PASS | PASS | PASS (build) | `comptime_test.nx` | 3 (`bad_comptime_*.nx`) | PASS |
| B3-ASYNC (`async`/`await` + Reactor) | PASS | PASS | UNTESTED | UNTESTED | UNTESTED | PASS | PASS | PASS | PASS (build) | `async_await_test.nx`, `async_reactor_test.nx` | 3 (`bad_async_*.nx`) | PASS |
| B3-MACRO (Hygienic macros) | PASS | PASS | UNTESTED | UNTESTED | UNTESTED | PASS | PASS | PASS | PASS (build) | `macro_test.nx`, `macro_lib.nx` | 4 (`bad_macro_*.nx`) | PASS |
| B3-STR (Unified managed `str`) | PASS | PASS | PASS (emit) | N/A (needs libc malloc) | PASS (emit) | PASS | PASS | PASS | PASS (build) | `str_unified_test.nx`, `str_unified_vm_test.nxd` | 4 (`bad_str_*.nx`) | PASS |
| B3-SIMD (`f32x4`, `f32x8`, `i64x4`) | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | `tests/simd_test.nx`, `tests/simd_bare_test.nx`, 5 `bad_simd_*.nx` | Stage 3 == Stage 4 SHA-256 `C6A5A35A217E88289F3BEE5120DB5F29257E9E38BDF9ADEF903C618CAA599C87` | All 7 backends (`C -O3`/AVX2, `x64`, `llvm`+`clang`, `wasm`+`node`, `linux-x64`, `arm64`, `--freestanding`) & 17 `.nx` + 5 `.nxd` regressions exit `0` |
| B4-OPT (`mem2reg`, copy-prop, LICM, inline, devirt, regalloc) | PASS | PASS | PASS (SHA-256) | PASS (emit) | PASS (`node` run) | PASS | PASS | PASS | PASS | `tests/opt_b4_test.nx` + 19/19 suite | 6 `bad_*.nx` x S1/S2/S3 (18/18) | Stage 3 == Stage 4 SHA-256 (`DD46627B64FF91CC175CF6A7AF2EE8CA6AB7A6E458CD25B0A3BD00309EFAC1E0`); S1 C/x64/LLVM/WASM/ELF64/ARM64 & S2/S3 C/x64 all exit `0` |
| B4-BINDBG (Mach-O 64 + CodeView/DWARF/symbols) | IN PROGRESS | IN PROGRESS | IN PROGRESS | IN PROGRESS | N/A | IN PROGRESS | PENDING | PENDING | PENDING | - | - | - |
