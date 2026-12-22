#!/usr/bin/env bash
set -euo pipefail

KERNEL_DIR="${1:?Usage: apply_tree.sh <linux-src-dir>}"
REPO_DIR="$(cd "$(dirname "$0")/.." && pwd)"

echo "Applying generic MT6993 changes to $KERNEL_DIR (pristine v7.4-rc7)..."
cp -r "$REPO_DIR/files/." "$KERNEL_DIR/"
for p in "$REPO_DIR/patches/"*.patch; do
    echo "Applying patch: $(basename "$p")"
    git -C "$KERNEL_DIR" apply "$p"
done
echo "Done."
