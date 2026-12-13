# RUNEX v3.0 - Ultra-Compact Native Language, GPU IDE, CLI & LSP

**RUNEX** combines fewer keystrokes than Python with native Rust + LLVM speed, zero virtual environments, true multi-core parallelism (no GIL), and sub-300 KB standalone executables (`--tiny`).

## Why RUNEX?

```runex
# One-line functions, pipe chains, K/M/B suffixes, native AI & matrix math - zero &
fn sq(x: int) = x * x

scores = [72, 95, 88, 64, 99]
top2x  = scores |> where x >= 85 |> map x * 2 |> sort
probs  = ai.linear([0.9, 0.2], [[0.8, 0.3], [-0.4, 0.9]], [0.1, 0.0]) |> relu |> softmax

par core in [1, 2, 3, 4] {
    say "Core #{core} active"
}

total = 0
for i 1..=10M { total += i }
say "Top: {top2x} | Class: {probs |> argmax} | Sum: {total}"
```

## Included Suite
* **`RUNEX-Studio.exe`** - Native GPU desktop IDE (zero browser/WebView/Electron) with clickable breakpoints, live variable debugger, Easy Blocks, LLVM assembly view, and PE/ELF/Mach-O REA inspector.
* **`runex.exe`** - Standalone CLI (`init`, `add`, `run`, `build --tiny/--max`, `test`, `types`, `ast`, `fmt`, `repl`, `emit-rust`, `emit-asm`, `rea`, `info`).
* **`runex-lsp.exe`** + **`editors/vscode-runex/`** - Type-aware Language Server (diagnostics, completions, hover types, go-to-definition, formatting) for VS Code, Zed, and Neovim.
* **Built-In Native Batteries** - `io`, `json`, `csv`, `vec`, `mat`, `ai`, `pat`, `db` (persistent on-disk database), `ui` (native Win32 desktop windows), `http`, `bytes`, and direct `crates.io` interoperability.

## Quick Start
```powershell
runex init myapp
cd myapp
runex run
runex build --tiny
```

Run the live Python vs. RUNEX benchmark arena locally:
```powershell
.\scripts\benchmark_vs_python.ps1
```
