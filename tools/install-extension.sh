#!/usr/bin/env bash
# Playing Right Now — register the browser extension native messaging host.
#
#   tools/install-extension.sh chrome <extension-id>
#   tools/install-extension.sh firefox
#   tools/install-extension.sh all <chrome-id> <edge-id>
#
# Chrome/Chromium/Edge need the unpacked extension id from the extensions
# page. Firefox uses a fixed id.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
name="com.smokelweiss.playing_right_now"
target="${1:-chrome}"
shift || true

os="$(uname -s)"
if [ "$os" = "Darwin" ]; then
  default_host="$HOME/Library/Application Support/obs-studio/plugins/playing-right-now.plugin/Contents/MacOS/playing-right-now-host"
  chrome_dir="$HOME/Library/Application Support/Google/Chrome/NativeMessagingHosts"
  chromium_dir="$HOME/Library/Application Support/Chromium/NativeMessagingHosts"
  edge_dir="$HOME/Library/Application Support/Microsoft Edge/NativeMessagingHosts"
  firefox_dir="$HOME/Library/Application Support/Mozilla/NativeMessagingHosts"
else
  cfg="${XDG_CONFIG_HOME:-$HOME/.config}"
  default_host="$cfg/obs-studio/plugins/playing-right-now/host/playing-right-now-host"
  chrome_dir="$cfg/google-chrome/NativeMessagingHosts"
  chromium_dir="$cfg/chromium/NativeMessagingHosts"
  edge_dir="$cfg/microsoft-edge/NativeMessagingHosts"
  firefox_dir="$HOME/.mozilla/native-messaging-hosts"
fi

host_path="${PRN_HOST_PATH:-$default_host}"
if [ ! -x "$host_path" ]; then
  echo "native host not found or not executable: $host_path" >&2
  echo "install the plugin first or set PRN_HOST_PATH" >&2
  exit 1
  fi

mkdir -p "$root/dist/native-messaging"

write_chrome_manifest() {
  local id="$1" out="$2"
  if [ -z "$id" ]; then
    echo "missing extension id for $out" >&2
    return 1
  fi
  sed -e "s|__HOST_PATH__|$host_path|g" -e "s|__EXTENSION_ID__|$id|g" \
    "$root/extension/native-messaging/chrome-host.json.in" > "$out"
}

write_firefox_manifest() {
  local out="$1"
  sed -e "s|__HOST_PATH__|$host_path|g" \
    "$root/extension/native-messaging/firefox-host.json.in" > "$out"
}

register_chrome() {
  local id="$1" dir="$2"
  mkdir -p "$dir"
  write_chrome_manifest "$id" "$dir/$name.json"
  echo "registered $dir/$name.json"
}

case "$target" in
chrome)
  register_chrome "${1:-}" "$chrome_dir"
  ;;
chromium)
  register_chrome "${1:-}" "$chromium_dir"
  ;;
edge)
  register_chrome "${1:-}" "$edge_dir"
  ;;
firefox)
  mkdir -p "$firefox_dir"
  write_firefox_manifest "$firefox_dir/$name.json"
  echo "registered $firefox_dir/$name.json"
  ;;
all)
  register_chrome "${1:-}" "$chrome_dir"
  register_chrome "${2:-}" "$edge_dir"
  mkdir -p "$firefox_dir"
  write_firefox_manifest "$firefox_dir/$name.json"
  echo "registered $firefox_dir/$name.json"
  ;;
*)
  echo "usage: $0 {chrome|chromium|edge|firefox|all} [extension-id]" >&2
  exit 2
  ;;
esac

echo ""
echo "Restart the browser, then play media in a supported page."
echo "State file:"
if [ "$os" = "Darwin" ]; then
  echo "  $HOME/Library/Application Support/playing-right-now/extension-state.json"
else
  echo "  ${XDG_STATE_HOME:-$HOME/.local/state}/playing-right-now/extension-state.json"
fi
