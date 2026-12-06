# NEXUS Implementation State (Permanent Checkpoint)

### Current Project State

Project: NEXUS

Current batch: Batch 4 — Optimizer, Native Backends & Debugging

Current task ID: B4-BINDBG

Current task description: Implement cross-platform native 64-bit Mach-O backend (`src/codegen_macho.c` for `--target macho-arm64` / `--target macho-x64`), PE32+ COFF/CodeView debug info & ELF64 `.symtab`/`.strtab`/DWARF `.debug_line` (`-g`, `--debug`) using `IrInst.line`, plus selfhost support.

### Verified Completed Work

- **Batch 1**: Compiler Semantics, Closures, Ownership & Unified CLI (`VERIFIED` in `docs/BACKLOG.md`).
- **Batch 2**: Self-Hosting Compiler Parity (`selfhost/`) (`VERIFIED` in `docs/BACKLOG.md`).
- **Batch 3 (`B3-BORROW`, `B3-DYN`, `B3-COMPTIME`, `B3-ASYNC`, `B3-MACRO`, `B3-STR`, `B3-SIMD`)**: ALL `VERIFIED` across C `-O3`, Win64 PE32+ (`--target x64`), Stage 1/2/3/4 bootstrap with bit-exact SHA-256 parity (`Stage 3 == Stage 4`).
- **B4-OPT**: Dominator/IDF SSA `mem2reg`, copy-prop, CSE/algebraic/strength-reduction, store-forwarding/DSE, jump-threading, LICM, devirtualization, module inlining, and linear-scan register allocation across `src/` (`src/ir_opt.c`, `src/codegen_{x64,elf64,arm64,llvm}.c`) and `selfhost/` (`selfhost/ir_opt.nx`, `selfhost/codegen_{c,x64,elf64}.nx`) (`VERIFIED`: 19/19 regressions across S1/S2/S3 C/`x64` + S1 LLVM/WASM/ELF64/ARM64; Stage 3 == Stage 4 SHA-256 `DD46627B64FF91CC175CF6A7AF2EE8CA6AB7A6E458CD25B0A3BD00309EFAC1E0`; ELF64 determinism `ELF_EQ=True`; 18/18 negative checks rejected).

### Current Incomplete Work

- **Batch 4 (`B4-BINDBG`, `B4-PARCACHE`)**: Native Mach-O + PE CodeView/COFF symbols & ELF DWARF `.debug_line`/`.symtab` (`IN PROGRESS`), incremental multi-target artifact cache & `-j` parallel build/test runner (`PENDING`).
- **Batch 5**: Native stdlib expansion, self-hosted tools (`tools/` in `.nx`), `.nx`/`.nxd` language spec unification & benchmarks (`PENDING`).

### Current Blocker

None. (Note: sandbox isolates network sockets; Linux/macOS/ARM64 executables are structurally emitted and checked on Windows host.)

### Last Successful Build

- Command: `gcc -O3 ... -o build/nexusc.exe -lm`, `build\nexusc.exe build selfhost\nexus_self.nx --no-cache -o build\nexus_self.exe`, `build\nexus_self.exe build selfhost\nexus_self.nx --verify-ir --target x64 -o build\nexus_self_stage3.exe`, `build\nexus_self_stage3.exe build selfhost\nexus_self.nx --verify-ir --target x64 -o build\nexus_self_stage4.exe`
- Compiler stage: Stage 2 (`2AA52726CED982C87D0DEFAEEF6233849A67EC94E1F63A65C30B5CE1BA59ED35`), Stage 3 & Stage 4 (`DD46627B64FF91CC175CF6A7AF2EE8CA6AB7A6E458CD25B0A3BD00309EFAC1E0`)
- Backend: C11 (`-O3`) & x64 PE32+
- Exit code: `0`
- Relevant artifact: `build/nexusc.exe`, `build/nexus-dyn.exe`, `build/nexus_self.exe`, `build/nexus_self_stage3.exe`, `build/nexus_self_stage4.exe`

### Last Successful Test

- Test name: `tests/opt_b4_test.nx`, 19 `.nx` regressions, 6 `tests/bad_*.nx` across S1/S2/S3
- Command: S1 C/x64/LLVM/WASM/ELF64/ARM64, S2 C/`x64`/`linux-x64`, S3 `x64`/`linux-x64`
- Stage: Stage 1, Stage 2, Stage 3
- Backend: All backends + native PE32+ Stage 3 self-compiled compiler execution
- Result: Exit `0` (19/19 positive regressions), Exit `1` (18/18 negative checks)

### Failed Tests

None (excluding network-isolated sandbox socket tests).

### Files Changed

- `B4-OPT` complete (`src/ir.c`, `src/ir_opt.c`, `src/codegen_x64.c`, `src/codegen_elf64.c`, `src/codegen_arm64.c`, `src/codegen_llvm.c`, `selfhost/ir.nx`, `selfhost/ir_opt.nx`, `selfhost/ir_verify.nx`, `selfhost/nexus_self.nx`, `selfhost/codegen_{c,x64,elf64}.nx`, `tests/opt_b4_test.nx`, `docs/*`).

### Next Exact Action

Implement & verify `B4-BINDBG`: create `src/codegen_macho.c` (`--target macho-arm64` / `--target macho-x64`), add PE32+ COFF/CodeView debug info (`src/codegen_x64.c`), ELF64 `.symtab`/`.strtab`/DWARF `.debug_line` (`src/codegen_elf64.c`, `src/codegen_arm64.c`) gated cleanly by `-g`/`--debug` (with function symbols always or in `-g`), and mirror in `selfhost/`.
