# Contributing to NEXUS

Contributions, bug reports, platform ports, and benchmarks are welcome under the MIT License.

## Development Rules
1. **Zero Warnings:** All C code (`src/nexus_vm.c`, `src/nexus_cli.c`, `src/nexus_jit.h`) must compile cleanly under `-Wall -Wextra -Werror`.
2. **Test Everything:** Run `nexus test` (all 36 suites) before submitting a PR.
3. **Memory Safety:** On Linux/macOS/WSL, verify changes under `-fsanitize=address,undefined` (`ASAN_OPTIONS=detect_leaks=0`).
4. **Honest Benchmarks:** Include hardware specs, OS, and reproducible commands for any performance claims.