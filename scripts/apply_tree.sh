#!/usr/bin/env bash
set -euo pipefail

KERNEL_DIR="${1:?Usage: apply_tree.sh <linux-src-dir> [linux-mt6993-dir]}"
SOC_DIR="${2:-}"
REPO_DIR="$(cd "$(dirname "$0")/.." && pwd)"
TMP_SOC=""

if [ -z "$SOC_DIR" ]; then
    if [ -x "$REPO_DIR/../linux-mt6993/scripts/apply_tree.sh" ]; then
        SOC_DIR="$(cd "$REPO_DIR/../linux-mt6993" && pwd)"
    elif [ -x "$REPO_DIR/linux-mt6993/scripts/apply_tree.sh" ]; then
        SOC_DIR="$REPO_DIR/linux-mt6993"
    else
        TMP_SOC="$(mktemp -d)"
        trap 'rm -rf "$TMP_SOC"' EXIT
        echo "Cloning generic MT6993 SoC tree..."
        git clone --depth 1 --branch linux-7.3 https://github.com/EgorGDPS/linux-mt6993.git "$TMP_SOC"
        SOC_DIR="$TMP_SOC"
    fi
fi

"$SOC_DIR/scripts/apply_tree.sh" "$KERNEL_DIR"

echo "Applying vivo X300 Pro (PD2502) board files to $KERNEL_DIR..."
cp -r "$REPO_DIR/files/." "$KERNEL_DIR/"
for p in "$REPO_DIR/patches/"*.patch; do
    echo "Applying patch: $(basename "$p")"
    git -C "$KERNEL_DIR" apply "$p"
done

echo "Done."
