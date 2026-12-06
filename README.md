# NEXUS 1.0.0

[![License: MIT](https://img.shields.io/badge/License-MIT-orange.svg)](LICENSE)

**NEXUS** is an open-source, zero-dependency programming language and toolchain that combines a **reproducible 3-stage self-hosted native compiler (`nexus_self`)**, a **multi-target C bootstrap compiler (`nexusc`)**, a **~313.5 KB NaN-boxed bytecode VM with 3-tier native JIT and 256-bit AVX2+FMA SIMD tensors (`nexus-dyn`)**, and a **unified CLI and standalone bundler (`nexus`)**.

## Toolchain Architecture

| Binary | Size (Windows x64) | Role |
| :--- | ---: | :--- |
| **`build/nexus.exe`** | 41,984 bytes | Top-level CLI, package manager, project runner, and standalone `.nxd` bundler (routes `.nx` check/run/build to `nexus_self` by default with automatic fallback to `nexusc`) |
| **`build/nexus_self.exe`** | 2,319,360 bytes | Stage-3 self-hosted NEXUS compiler (`selfhost/nexus_self.nx`), verified bit-for-bit identical across Stage 2 and Stage 3 |
| **`build/nexusc.exe`** | 755,712 bytes | C11 bootstrap compiler supporting `perf`/`size`/`debug`/`lowpower` modes and cross-targets (`x64`, `linux-x64`, `arm64`, `macho-x64`, `macho-arm64`, `wasm`, `llvm`, `c`) |
| **`build/nexus-dyn.exe`** | 321,024 bytes | Dynamic `.nxd` VM with tracing GC, x86-64 Int64/SSE2 JIT, AVX2+FMA tensors, parameterized SQL, CRC-32 WAL, HTTP/1.1, FFI, REPL, profiler, and step-through debugger |

## Verified Self-Hosting & Test Coverage

- **3-Stage Self-Hosting Fixed Point:** Stage 1 (`nexusc`) compiles `selfhost/nexus_self.nx` -> Stage 2 (`nexus_self_s1`) compiles itself -> Stage 3 (`nexus_self_s2`) compiles itself with an identical SHA-256 hash (`scripts/bootstrap_selfhost.ps1`).
- **Compiler Test Suite:** **35/35** tests passing under `nexusc` and **35/35** tests passing under Stage-3 `nexus_self` (`scripts/test_selfhost.ps1`), including ownership/borrow checks, closures, generics, traits, macros, SIMD, async/HTTP/TLS, polyglot bridges, and x64 ABI call-return extension (`tests/abi_ret_ext_test.nx`).
- **Dynamic Runtime Suite:** **24/24** JIT, GC, inline-cache, AVX2 tensor, SQL, 4-core WAL concurrency, ML/DataFrame, interop, media, and schema-validation suites passing (`nexus test`).
- **Cross-Compilation Verification:** Direct zero-GCC binary emission verified for Windows x64 PE32+, Linux x64 ELF64 (`7F 45 4C 46`), macOS x64 Mach-O 64 (`CF FA ED FE`), and Linux ARM64 ELF64 (`7F 45 4C 46`).

## Verified Head-to-Head Hardware Benchmarks (Windows x64)

Measured on local hardware using identical checksum-verified workloads (see [`docs/BENCHMARKS.md`](docs/BENCHMARKS.md) and `benchmarks/`; results vary by CPU and system load):

| Runtime | Primes(100k) | 4M Float64 Dot | 512x512 MatMul (268M FLOPs) |
| :--- | ---: | ---: | ---: |
| **NEXUS 1.0 (`nexus-dyn`)** | **12.87 ms** | **6.78 ms** | **10.78 ms** (8-core AVX2+FMA) |
| **C (`gcc -O3 -march=native`, 1T)** | 12.55 ms | 4.01 ms | 11.83 ms |
| **Node.js (v24.21.0)** | 28.86 ms | 23.38 ms | 187.13 ms |
| **Python 3.11.9 + NumPy** | 162.88 ms | 92.25 ms | 73.88 ms |

Additional observed VM metrics from `nexus test`: ~99.80% inline cache hit rate, sub-millisecond incremental GC pauses (~0.01-0.04 ms), ~0.4 ms for 200 indexed SQL lookups over 2,000 rows, and ~65-78 ms for DataFrame-to-AVX2 Adam + Softmax + Cross-Entropy 3-class neural network convergence (100% accuracy, `loss=0.00016`).

## Built-In Standard Library (`std/`)

Dynamic `.nxd` libraries (11 modules):

- **`std/web`** -- Router (`get`/`post`/`put`/`del`), `:param` routes, JSON/query parsing, CORS.
- **`std/nn`** -- Dense layers, Sequential models, SGD & Adam optimizer, Softmax + Cross-Entropy, mini-batch training, disk save/load on AVX2+FMA tensors.
- **`std/dataframe`** -- Tabular CSV/row DataFrame (`filter`, `select`, `add_col`, `sort_by`, `group_agg`, `describe_col`, `to_tensor()`).
- **`std/stats`** -- Mean, median, percentiles, variance, stddev, covariance, Pearson correlation, OLS linear regression, z-scores, normalization.
- **`std/matrix`** -- 2D linear algebra on AVX2 tensors (`matmul`, `transpose`, `hadamard`, `frobenius_norm`, Gaussian elimination `det` & `solve`).
- **`std/game`** -- 60 FPS 2D framebuffer engine (`Game`, `Entity`, AABB/circle collisions, keyboard/mouse input, 5x7 pixel HUD scoreboard).
- **`std/media`** -- 16-bit PCM WAV audio synthesizer & parser and BMP bar/line chart renderer.
- **`std/interop`** -- Polyglot bridges to Python, Node.js, native C, and OS shared libraries (`.dll`/`.so`/`.dylib`).
- **`std/types`** -- Runtime type guards and declarative `Schema` validation.
- **`std/test`** -- Native unit-testing suites, assertions, failure isolation, and micro-benchmark harness.
- **`std/collections`** -- Higher-order utilities (`map`, `filter`, `reduce`, `find`, `sort_by`, `group_by`, `join`, `parse_query`).

Systems `.nx` standard library modules under `std/` also cover memory/arenas, strings, vectors, maps, filesystems, networking, HTTP, JSON, TLS, threads, SQL, web SSR templates, dynamic values, and native polyglot FFI (`std/bridge.nx`).

## Building, Bootstrapping & Running

### Windows (PowerShell)

```powershell
# Full build (nexusc, nexus-dyn, nexus, plus 3-stage self-hosted bootstrap)
.\scripts\build_all.ps1

# Re-run 3-stage self-hosting bootstrap only (verifies Stage 2 == Stage 3 SHA-256)
.\scripts\bootstrap_selfhost.ps1

# Run full verification gate (bootstrap + 35 selfhost tests + 59 nexus tests + cross-targets + SHA256SUMS)
.\scripts\verify_all.ps1

# Package portable release zip + checksums into dist/
.\scripts\package_release.ps1
```

### Linux / macOS / MSYS2 (`Makefile`)

```bash
make            # Build build/nexusc, build/nexus-dyn, and build/nexus
make bootstrap  # Build self-hosted compiler
make test       # Run compiler and dynamic VM test suites
```

## CLI Commands (`nexus`)

```powershell
# Run, typecheck, and compile .nx systems programs (uses Stage-3 nexus_self by default)
.\build\nexus.exe check tests\abi_ret_ext_test.nx
.\build\nexus.exe run tests\abi_ret_ext_test.nx
.\build\nexus.exe build tests\abi_ret_ext_test.nx -o app.exe
.\build\nexus.exe build examples\linux_hello.nx --target linux-x64 -o hello.elf
.\build\nexus.exe build examples\linux_hello.nx --target macho-x64 -o hello.macho
.\build\nexus.exe build examples\linux_hello.nx --target arm64 -o hello_arm64.elf
.\build\nexus.exe build tests\abi_ret_ext_test.nx --use-c -o app_c.exe
.\build\nexus.exe selfhost --version

# Run and bundle .nxd dynamic programs into standalone single-file executables
.\build\nexus.exe repl
.\build\nexus.exe run apps\nexus_ai_classifier\train.nxd
.\build\nexus.exe build apps\nexus_taskboard\server.nxd -o taskboard.exe
.\build\nexus.exe fmt app.nxd
.\build\nexus.exe check app.nxd
.\build\nexus.exe profile app.nxd
.\build\nexus.exe debug app.nxd

# Run compiler (35) + dynamic VM (24) test suites
.\build\nexus.exe test

# Developer ecosystem tools
.\build\nexus.exe lsp
.\build\nexus.exe bindgen header.h libname out.nxd
.\build\nexus.exe pkg search
.\build\nexus.exe studio
```

Pure-NEXUS developer tools (`tools/nexus-fmt.nxd`, `tools/nexus-lint.nxd`, `tools/nexus-doc.nxd`, `tools/nexus-typecheck.nxd`) are also included and verified by `examples/v31_devtools_test.nxd` and `examples/v34_typecheck_schema_test.nxd`.

## Flagship Applications (`apps/`)

- **`apps/nexus_taskboard/`** -- Full-stack browser UI + `std/web` REST API + parameterized `?` SQL + crash-safe WAL audit log.
- **`apps/nexus_ai_classifier/`** -- Multi-class neural network trained on 256-bit AVX2 tensors.
- **`apps/nexus_arcade/`** -- Playable 60 FPS Breakout desktop arcade game with mouse/keyboard controls and pixel HUD.
- **`apps/nexus_vault_api/`** -- Scoped multi-file encrypted vault API with JWT auth.
- **`apps/nexus_data_pipeline/`** -- Data analytics, CSV/JSON processing, and SQL reporting pipeline.

## Documentation & Governance

- [`ARCHITECTURE.md`](ARCHITECTURE.md) | [`LANGUAGE_SPEC.md`](LANGUAGE_SPEC.md)
- [`docs/CAPABILITY-MATRIX.md`](docs/CAPABILITY-MATRIX.md) -- Domain-by-domain capability matrix & roadmap
- [`docs/BENCHMARKS.md`](docs/BENCHMARKS.md) -- Reproducible hardware benchmarks vs C, Node.js, and Python
- [`docs/SPEC-1.0.md`](docs/SPEC-1.0.md) | [`docs/STDLIB-1.0.md`](docs/STDLIB-1.0.md) | [`docs/CLI-AND-IDE.md`](docs/CLI-AND-IDE.md) | [`docs/api/`](docs/api/)
- [`SECURITY.md`](SECURITY.md) | [`CONTRIBUTING.md`](CONTRIBUTING.md) | [`LICENSE`](LICENSE) (MIT)
