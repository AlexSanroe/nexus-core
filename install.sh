#!/usr/bin/env bash
set -euo pipefail
mkdir -p build "$HOME/.nexus/bin" "$HOME/.nexus/std" "$HOME/.nexus/tools/lsp"
cc -O3 -std=gnu11 -Wall -Wextra -Werror -Wno-format-truncation src/nexus_vm.c -o build/nexus-dyn -lpthread -ldl -lm
cc -O3 -std=c11 -Wall -Wextra -Werror -Wno-format-truncation src/nexus_cli.c -o build/nexus
cp build/nexus build/nexus-dyn "$HOME/.nexus/bin/"
cp std/*.nxd "$HOME/.nexus/std/"
cp tools/nexus-*.nxd "$HOME/.nexus/tools/"
cp tools/lsp/nexus-lsp.js "$HOME/.nexus/tools/lsp/"
cp tools/c2nexus.js tools/nexus-pkg.js "$HOME/.nexus/tools/"
echo "NEXUS 1.0.0 installed to $HOME/.nexus/bin (add to PATH if needed)."