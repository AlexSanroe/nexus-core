# RUNEX v5.0.0 - Compact Native Language, Multi-Core AI/Data Platform, GPU Studio, CLI & LSP

RUNEX (`Rust++ Native`) compiles concise, Python-clean `.rx` code directly into standalone native executables via Rust + LLVM, paired with a native GPU IDE (`RUNEX-Studio`), standalone CLI (`runex`), and Language Server (`runex-lsp`).

## Verified Benchmarks (Windows x64)

| Workload | RUNEX Native (`--max`) | Pure Python | Speedup |
| --- | --- | --- | --- |
| 10M sum + 200K dot + 128x128 matmul | **2.50 ms** | 966.38 ms | **~386x** compute |
| 10M sum + 200K dot + 192x192 multi-core `mat.pmul` | **3.87 ms** | 1227.51 ms | **~317x** compute |
| 2-Layer MLP XOR Backprop (2,000 epochs) | **~1.30 ms** | - | Native LLVM |
| Standalone Executable Size (`--tiny`) | **~277-345 KB** | Requires runtime | Single binary |

## 15 Built-In Zero-Dependency Native Modules

* **AI & Machine Learning (`ai.*`, `mat.*`):** `ai.mlp_train`, `ai.mlp_predict`, `ai.fit_linear`, `ai.predict_linear`, `ai.knn`, `ai.kmeans`, `ai.linear`, `ai.relu`, `ai.sigmoid`, `ai.softmax`, `ai.cosine`, `ai.argmax`, `ai.mse`, `ai.zscore`, `mat.mul`, `mat.pmul` (multi-core), `mat.t`, `mat.eye`, `mat.ones`, `mat.zeros`, `mat.scale`, `mat.add`, `mat.shape`.
* **DataFrames, Statistics & Spectral FFT (`tbl.*`, `csv.*`, `vec.*`, `stat.*`):** `tbl.filter`, `tbl.join`, `tbl.sort`, `tbl.sum`, `tbl.avg`, `tbl.count_by`, `tbl.col`, `tbl.nums`, `tbl.csv`, `stat.median`, `stat.std`, `stat.corr`, `stat.pct`, `stat.fft_mag`.
* **Networking, Persistence & Compression (`net.*`, `http.*`, `kv.*`, `zip.*`):** `net.get`, `net.post`, `net.ping`, `http.serve`, `kv.set`, `kv.get`, `kv.del`, `kv.keys`, `zip.pack`, `zip.unpack` (lossless LZ77).
* **Security, Visualization & Systems (`sec.*`, `viz.*`, `fs.*`, `env.*`, `sys.*`, `time.*`, `task.*`):** `sec.sha256`, `sec.hmac`, `sec.b64e`, `sec.b64d`, `sec.uuid`, `sec.rand_hex`, `viz.bar`, `viz.line`, `viz.report` (interactive HTML5 dashboards), `fs.exists`, `fs.mkdir`, `fs.rm`, `fs.ls`, `env.set`, `env.home`, `sys.env`, `sys.cwd`, `sys.exec`, `time.now`, `time.sleep`, `task.cores`, `task.psum`, `task.pdot`.

## CLI Quick Reference

```bash
runex init my_app --ai          # Scaffold starter project (--ai | --data | --web)
runex add rayon 1.10            # Add crates.io dependency to runex.toml
runex run app.rx                # Fast cached native run
runex watch app.rx              # Live auto-rebuild on save
runex build app.rx --tiny       # Export ~300 KB standalone native executable
runex bundle app.rx             # Export --max & --tiny binaries + API docs + SHA-256
runex bench app.rx              # Measure execution time & binary sizes
runex test app.rx               # Run built-in test/assert blocks
runex types app.rx              # Instant native type-check (no rustc needed)
runex doc app.rx                # Generate Markdown API documentation
runex fmt app.rx --check        # Canonical formatter & CI check
runex doctor                    # Verify toolchain, LSP, Studio & cache health
runex install-vscode            # Install zero-npm VS Code extension
```