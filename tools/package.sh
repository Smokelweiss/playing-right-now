#!/usr/bin/env bash
# Playing Right Now — Linux/macOS release archive.
#
#   tools/package.sh [build-dir]
#
# Linux: dist/playing-right-now-<version>-linux-x86_64.tar.gz with
#        playing-right-now/{bin/64bit,data} (extract into
#        ~/.config/obs-studio/plugins).
# macOS: dist/playing-right-now-<version>-macos.tar.gz with
#        playing-right-now.plugin.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${1:-build}"
version="$(sed -nE 's/.*"version"\s*:\s*"([^"]*)".*/\1/p' "$root/buildspec.json" | head -n 1)"
[ -n "$version" ] || { echo "cannot read version from buildspec.json" >&2; exit 1; }

stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
mkdir -p "$root/dist"

cmake --install "$root/$build_dir" --prefix "$stage" --config RelWithDebInfo

case "$(uname -s)" in
Darwin)
    archive="$root/dist/playing-right-now-$version-macos.tar.gz"
    tar -czf "$archive" -C "$stage" playing-right-now.plugin
    ;;
Linux)
    arch="$(uname -m)"
    archive="$root/dist/playing-right-now-$version-linux-$arch.tar.gz"
    tar -czf "$archive" -C "$stage" playing-right-now
    ;;
*)
    echo "unsupported platform: $(uname -s)" >&2
    exit 1
    ;;
esac

echo "Created $archive"
