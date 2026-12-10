#!/usr/bin/env bash
# Playing Right Now — build loadable browser extension folders.
#
#   tools/package-extension.sh
#
# Chrome/Firefox need manifest.json and sources in the same directory, so the
# shared src/ is copied next to each manifest.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
out="$root/dist"

mkdir -p "$out"
for target in chrome firefox; do
  dir="$out/extension-$target"
  rm -rf "$dir"
  mkdir -p "$dir/src"
  cp "$root/extension/$target/manifest.json" "$dir/manifest.json"
  cp "$root"/extension/src/* "$dir/src/"
  echo "Built $dir"
done
