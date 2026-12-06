# NEXUS 1.0.0 Reproducible Cross-Language Benchmarks

Measured directly on local Windows x86_64 hardware using identical checksum-verified algorithms (primes(100,000) == 9592, 4,000,000 float64 dot product, and 512x512 float64 matrix multiply).

| Runtime | Primes(100k) | 4M Float64 Dot | 512x512 MatMul (268M FLOPs) |
| :--- | ---: | ---: | ---: |
| **NEXUS 1.0 (311.5 KB)** | 12.87 ms | 6.78 ms | 10.78 ms |
| **C (gcc -O3 -march=native, 1T)** | 12.55 ms | 4.01 ms | 11.83 ms |
| **Node.js (v24.21.0)** | 28.86 ms | 23.38 ms | 187.13 ms |
| **Python 3.11.9 + NumPy** | 162.88 ms | 92.25 ms | 73.88 ms |

## Notes
- NEXUS 	ensor_matmul runs 8-core L1-tiled 256-bit AVX2+FMA; the C baseline above is single-threaded gcc -O3 -march=native ikj loop.
- Run .\build\nexus-dyn.exe benchmarks\bench_nexus.nxd and .\build\bench_c.exe anytime to reproduce.
