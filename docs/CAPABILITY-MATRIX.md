# NEXUS Universal Capability Matrix

Tracks the verified engineering status of NEXUS across every target software domain. A capability is marked **Verified** only when it has a defined specification, working implementation, automated tests, and documentation.

**Current Verified Baseline:** NEXUS 1.0.0 (311.5 KB zero-dependency C runtime, 38 KB CLI, Windows x86_64).

## Domain Capability Matrix

| Domain | Spec | Implementation | Compiler / Runtime | Stdlib | Interop | Tests | Docs | Known Limitations |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Core Language & Syntax** | Verified | Verified | Bytecode VM + 3-tier native JIT + `nexus typecheck` | Core builtins + `std/types` | C ABI FFI | Verified (v1-v34, 44/44) | Verified | Static `.nx` compiler supports generics/tagged unions; dynamic `.nxd` enforces `@type`/`@var` via `nexus typecheck` & runtime `std/types` |
| **Memory Management & Safety** | Verified | Partial | Tracing GC + stack overflow guard | `gc_collect`, `gc_pause_ms` | Raw pointers via FFI | Verified (100k cyclic stress) | Verified | Ownership/borrow checker and explicit arena allocators not yet implemented |
| **Systems / OS / Kernels** | Partial | Partial | `nexusc` PE/ELF64/ARM64/bare-metal C & LLVM targets | Low-level bytes ops | C `.dll`/`.so` via `nexus bindgen` | Verified (20 static suites) | Partial | Static `.nx` compiler and dynamic `.nxd` VM not yet unified into one single frontend/IR |
| **Desktop Applications** | Verified | Partial | Standalone `.exe` SFX bundler + Win32 GDI | `std/game`, `gui_alert`, `win_*` | Win32 DLL FFI | Verified (Taskboard `.exe`, Breakout) | Verified | Headless BMP on Linux/macOS (no native X11/Cocoa windowing yet); no native widget toolkit |
| **Mobile (iOS / Android)** | Planned | Planned | ARM64 JIT verification exists | Planned | Planned (JNI / C-ABI) | None | None | No Android NDK/APK or iOS Xcode build target yet |
| **Web Frontend & Full-Stack** | Verified | Partial | `http_serve_async`, `ws_serve`, `nexusc` WASM/HTML | `std/web` router, JSON, CORS | Browser JS/WASM | Verified (Taskboard E2E) | Verified | No reactive DOM component framework in native NEXUS-to-WASM yet |
| **Backend Services & Cloud** | Verified | Partial | Event-loop `select()` HTTP/1.1 + WinHTTP client | `std/web`, `http_request`, JWT | Reverse-proxy TLS | Verified (E2E + 413 hardening) | Verified | `select()` caps at 256 concurrent sockets; POSIX `http_request` needs OpenSSL/curl FFI for HTTPS |
| **Games, Engines & Graphics** | Verified | Partial | Native Win32 framebuffer + WebGPU WGSL export | `std/game` (Entity, AABB, HUD) | C FFI (`bindgen` for Raylib/SDL2) | Verified (60 FPS Breakout CI) | Verified | Built-in renderer is software 2D; 3D/audio require FFI bindings |
| **AI, ML & Scientific** | Verified | Partial | 256-bit AVX2+FMA `tensor_matmul` + SSE2 JIT | `std/nn` (Adam, SGD, Softmax, Cross-Entropy, Mini-Batch), `std/stats`, `std/matrix` | C FFI (`llama.cpp` / BLAS) | Verified (v27, v30, v32: 100% acc) | Verified (`docs/api/nn.md`) | CPU-only (no CUDA/ROCm/Metal kernels yet); lacks general autograd DAG & Conv2D/Transformer layers |
| **Data Science & Analytics** | Verified | Verified | Float64 AVX2 tensors + CSV/JSON parsers | `std/collections`, `std/stats`, `std/matrix`, `std/dataframe` | SQL engine + `to_tensor()` | Verified (v19, v27, v30, v32) | Verified (`docs/api/dataframe.md`, `BENCHMARKS.md`) | In-memory DataFrame (streaming out-of-core Parquet/Arrow planned) |
| **Databases & Storage** | Verified | Verified | Embedded SQL + O(1) hash index + CRC-32 thread-safe WAL | `sql_*`, `wal_*`, `kv_*` | C FFI | Verified (SQLi `?`, 60/60 WAL, crash recovery) | Verified | No on-disk B-tree pages or native Postgres/MySQL wire drivers yet |
| **Networking & Distributed** | Verified | Partial | Raw TCP sockets, HTTP/1.1, WebSockets | `tcp_*`, `http_*`, `ws_*` | C FFI | Verified (v23, v27) | Verified | Needs UDP, async DNS, TLS wrapper, and `epoll`/`kqueue`/`IOCP` |
| **Concurrency & Parallelism** | Partial | Partial | OS threads (`spawn`/`await`), channels, 8-core MatMul | `spawn`, `await`, `chan_*` | POSIX/Win32 threads | Verified (4-core WAL, 8-core MatMul) | Partial | Global VM mutex serializes bytecode threads; needs per-isolate VM states |
| **Security & Cryptography** | Verified | Partial | ChaCha20+HMAC AEAD, SHA-256, HS256 JWT, CSPRNG | `crypto_*`, `sha256`, `jwt_*` | C FFI (OpenSSL/libsodium) | Verified (v19, v20) | Verified | Built-in crypto is not third-party audited; bind libsodium/OpenSSL for high-assurance apps |
| **Audio, Video & Multimedia** | Verified | Partial | Binary `bytes_*` ops, Win32/headless BMP | `std/media` (16-bit PCM WAV synth/parser, BMP bar & line charts) | C FFI (FFmpeg/miniaudio) | Verified (v24, v33) | Verified (`docs/api/media.md`) | Built-in WAV/BMP only; MP4/PNG/live audio playback require FFmpeg/miniaudio FFI |
| **Robotics & Embedded** | Planned | Partial | Compact C core + `nexusc` bare-metal target | None | C ABI / serial / GPIO FFI | None | None | No `no_std` MCU runtime or UART/I2C/SPI drivers yet |
| **Ecosystem Interop** | Verified | Partial | `ffi_open_lib`, `ffi_invoke`, `tools/c2nexus.js` | `std/interop` (Python, Node.js, Native C, shared libs) | C, Python & Node.js verified; JVM/.NET planned | Verified (v25, v33) | Verified (`docs/api/interop.md`) | Python/Node bridges use process JSON IPC (in-process libpython/JVM/.NET ABI planned) |
| **Tooling & Testing** | Verified | Verified | CLI (`fmt`/`lint`/`doc`), bundler, debugger, profiler, LSP, Studio IDE | `std/test` | GitHub Actions (Win/Linux/macOS + ASan) | Verified (41/41) | Verified (`docs/api/`, `BENCHMARKS.md`) | Formatter is brace/line-based (full AST pretty-printer planned) |

## Universal Expansion Chunks

1. **Chunk 1 (Done):** `docs/CAPABILITY-MATRIX.md` + `std/test.nxd` native testing & micro-benchmarking framework.
2. **Chunk 2 (Done):** `std/stats.nxd` + `std/matrix.nxd` + real cross-language benchmark suite (`benchmarks/` + `docs/BENCHMARKS.md`).
3. **Chunk 3 (Done):** Pure-NEXUS `tools/nexus-fmt.nxd`, `tools/nexus-lint.nxd`, `tools/nexus-doc.nxd` wired into `nexus` CLI + auto-generated `docs/api/*.md`.
4. **Chunk 4 (Done):** `std/nn` upgraded (Adam, Softmax, Cross-Entropy, mini-batch) + `std/dataframe.nxd` tabular engine.
5. **Chunk 5 (Done):** `std/interop.nxd` (Python + Node.js + Native C + shared-lib FFI) + `std/media.nxd` (16-bit WAV synth/parser + BMP chart renderer).
6. **Chunk 6 (Done):** `std/types.nxd` runtime schema validator + `tools/nexus-typecheck.nxd` (`nexus typecheck` CLI) + 44/44 full release sync & package.