# RUNEX v5.1.0 — Ultra-Clean Native Language, All-In-One GPU Studio, CLI & LSP

**RUNEX** combines cleaner, shorter syntax than Python with **Rust + LLVM** running invisibly underneath as the native compiler engine—producing standalone `~277–359 KB` executables (`--tiny`), zero virtual environments, true multi-core parallelism, and 15+ zero-dependency native modules.

## Single All-In-One Download (Windows x64)

Download one zip with **RUNEX Studio**, **CLI (`runex`)**, **LSP (`runex-lsp`)**, **VS Code extension**, **1-click upgrader**, and the **built-in portable Rust + LLVM engine** already inside:

* **All-In-One Bundle (221 MB — first-time install, offline-ready):**
  [Download RUNEX-Studio-v5.1.0-ALL-IN-ONE-windows-x64.zip](https://github.com/AlexSanroe/nexus-core/releases/download/studio-v5.1.0/RUNEX-Studio-v5.1.0-ALL-IN-ONE-windows-x64.zip)
* **Fast Built-In Upgrade (~3.3 MB — keeps built-in `toolchain/` untouched):**
  Double-click `Upgrade-RUNEX.cmd` inside your RUNEX folder, or run:

```powershell
runex upgrade
```

## Why RUNEX v5.1.0?

Universal left-to-right piping (`|>`), smart ML defaults, zero imports, and zero borrow-checker boilerplate:

```text
# 1. One-line neural network training & piped inference
xs = [[0.0, 0.0], [0.0, 1.0], [1.0, 0.0], [1.0, 1.0]]
ys = [0.0, 1.0, 1.0, 0.0]
net = ai.fit(xs, ys)
score = [1.0, 0.0] |> ai.pred(net)

# 2. Left-to-right DataFrame pipeline (zero Pandas, zero nested parentheses)
sales = csv.p("region,team,rev\napac,studio,1200\nemea,cli,800\napac,lsp,2700\napac,core,1500")
top_rev = sales |> tbl.filter("region", "apac") |> tbl.top("rev", 2) |> tbl.sum("rev")

# 3. Piped lossless LZ77 compression, SHA-256 & stats
digest = "RUNEX-5.1" |> zip.pack |> sec.sha256
med = [14.0, 50.0, 22.0, 38.0] |> stat.median
say "XOR={score} | Top-2 APAC={top_rev} | Median={med} | SHA={digest}"
```

## Verified Benchmarks (Windows x64)

| Workload | RUNEX Native (`--max`) | Pure Python | Speedup |
| --- | --- | --- | --- |
| 10M sum + 200K dot + 128x128 matmul | **2.50 ms** | 966.38 ms | **~386x** compute |
| 10M sum + 200K dot + 192x192 multi-core `mat.pmul` | **3.87 ms** | 1227.51 ms | **~317x** compute |
| 2-Layer MLP XOR Backprop (2,000 epochs) | **~1.30–1.58 ms** | — | Native LLVM |
| Standalone Executable Size (`--tiny`) | **~277–359 KB** | Requires runtime | Single binary |
| Automated Test Suite (`cargo test`) | **112 / 112 passing** | — | End-to-end verified |

## Included Suite

* **`RUNEX-Studio.exe`** — Native GPU desktop IDE (zero browser/WebView/Electron) with live debugger, symbol inspector, LLVM assembly view, and PE/ELF/Mach-O binary analyzer (`REA`).
* **`runex.exe`** — Standalone CLI (`init`, `add`, `run`, `watch`, `build --tiny/--max/--lowpower`, `bundle`, `bench`, `test`, `types`, `ast`, `doc`, `fmt`, `upgrade`, `cache prune`, `doctor`, `install-vscode`).
* **`runex-lsp.exe` + `editors/vscode-runex/`** — Native Language Server (diagnostics, hover docs, dot/pipe completions, formatting).
* **Built-In Portable `toolchain/`** — Automatically activated on startup by both `RUNEX-Studio.exe` and `runex.exe`.

## Built-In Zero-Dependency Native Modules

* **AI & Linear Algebra (`ai.*`, `mat.*`):** `ai.fit`, `ai.pred`, `ai.cluster`, `ai.mlp_train`, `ai.mlp_predict`, `ai.fit_linear`, `ai.predict_linear`, `ai.knn`, `ai.kmeans`, `ai.linear`, `ai.relu`, `ai.sigmoid`, `ai.softmax`, `ai.cosine`, `ai.argmax`, `ai.mse`, `ai.zscore`, `mat.mul`, `mat.pmul` (multi-core), `mat.t`, `mat.eye`, `mat.ones`, `mat.zeros`, `mat.scale`, `mat.add`, `mat.shape`.
* **DataFrames, Stats & Spectral FFT (`tbl.*`, `csv.*`, `vec.*`, `stat.*`):** `tbl.filter`, `tbl.top`, `tbl.join`, `tbl.sort`, `tbl.sum`, `tbl.avg`, `tbl.count_by`, `tbl.col`, `tbl.nums`, `tbl.csv`, `stat.median`, `stat.std`, `stat.corr`, `stat.pct`, `stat.fft_mag`.
* **Networking, Persistence & Compression (`net.*`, `http.*`, `kv.*`, `zip.*`, `db.*`):** `net.get`, `net.post`, `net.ping`, `http.serve`, `kv.set`, `kv.get`, `kv.del`, `kv.keys`, `zip.pack`, `zip.unpack` (lossless LZ77).
* **Security, Visualization & Systems (`sec.*`, `viz.*`, `fs.*`, `env.*`, `sys.*`, `time.*`, `task.*`, `io.*`, `json.*`, `pat.*`, `ui.*`, `bytes.*`):** `sec.sha256`, `sec.hmac`, `sec.b64e`, `sec.b64d`, `sec.uuid`, `sec.rand_hex`, `viz.bar`, `viz.line`, `viz.report` (HTML5 dashboards), `fs.*`, `env.*`, `sys.*`, `time.*`, `task.cores`, `task.psum`, `task.pdot`.

## CLI Quick Reference

```bash
runex init my_app --ai          # Scaffold starter project (--ai | --data | --web)
runex run app.rx                # Fast cached native run
runex watch app.rx              # Live auto-rebuild on save
runex build app.rx --tiny       # Export ~300 KB standalone native executable
runex bundle app.rx             # Export --max & --tiny binaries + API docs + SHA-256
runex test app.rx               # Run built-in test/assert blocks
runex types app.rx              # Instant native type-check (no rustc needed)
runex fmt app.rx --check        # Canonical formatter & CI check
runex cache prune 24            # Trim old cached binaries to stay low-storage
runex upgrade                   # Fast built-in self-upgrade (~3.3 MB; keeps toolchain)
runex doctor                    # Verify bundled engine, LSP, Studio & cache health
```

Run the local Python vs. RUNEX benchmark arena:

```powershell
.\scripts\benchmark_vs_python.ps1
```