#!/usr/bin/env sh
set -eu
REPO="${1:-}"
INSTALL_DIR="${RUNEX_HOME:-$HOME/.runex/bin}"
if [ -z "$REPO" ]; then
  echo "Usage: sh install_runex.sh <github-owner/repo>"
  exit 1
fi
OS="$(uname -s)"
ARCH="$(uname -m)"
case "$OS-$ARCH" in
  Linux-x86_64)   ARCHIVE="RUNEX-Studio-linux-x64.tar.gz" ;;
  Darwin-arm64)   ARCHIVE="RUNEX-Studio-macos-arm64.tar.gz" ;;
  Darwin-x86_64)  ARCHIVE="RUNEX-Studio-macos-x64.tar.gz" ;;
  *) echo "Unsupported platform: $OS-$ARCH"; exit 1 ;;
esac
mkdir -p "$INSTALL_DIR"
TMP_TAR="$(mktemp)"
URL="https://github.com/$REPO/releases/latest/download/$ARCHIVE"
echo "[RUNEX] Downloading $URL ..."
curl -fsSL "$URL" -o "$TMP_TAR"
tar -xzf "$TMP_TAR" -C "$INSTALL_DIR"
rm -f "$TMP_TAR"
chmod +x "$INSTALL_DIR/runex" "$INSTALL_DIR/runex-lsp" "$INSTALL_DIR/RUNEX-Studio" 2>/dev/null || true
echo "[OK] Installed RUNEX into $INSTALL_DIR"
echo "Add to your shell profile: export PATH=\"$INSTALL_DIR:\$PATH\""