#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
default_deps="/Volumes/SystemDisk/Workspace/mine-teleop-artifacts/mac-receiver-ab-20261027/deps"
gst_deps="${MINE_TELEOP_MACOS_GST_DEPS:-$default_deps}"

if [[ -d "$gst_deps/selected-plugins" ]]; then
  export GST_PLUGIN_SYSTEM_PATH_1_0=""
  export GST_PLUGIN_PATH_1_0="$gst_deps/selected-plugins"
  scanner="$(find -L "$gst_deps" -name gst-plugin-scanner -type f 2>/dev/null | head -n 1 || true)"
  if [[ -n "$scanner" ]]; then
    export GST_PLUGIN_SCANNER="$scanner"
  fi
elif [[ -d "/Library/Frameworks/GStreamer.framework/Versions/1.0/lib/gstreamer-1.0" ]]; then
  export GST_PLUGIN_SYSTEM_PATH_1_0="/Library/Frameworks/GStreamer.framework/Versions/1.0/lib/gstreamer-1.0"
elif [[ -d "/opt/homebrew/lib/gstreamer-1.0" ]]; then
  export GST_PLUGIN_SYSTEM_PATH_1_0="/opt/homebrew/lib/gstreamer-1.0"
fi

desktop_bin="${MINE_TELEOP_DESKTOP_BIN:-}"
if [[ -z "$desktop_bin" ]]; then
  for candidate in \
    "$repo_root/build/mine-teleop-desktop" \
    "$repo_root/build-native-desktop/mine-teleop-desktop" \
    "/tmp/mine-teleop-native-desktop-build/mine-teleop-desktop"; do
    if [[ -x "$candidate" ]]; then
      desktop_bin="$candidate"
      break
    fi
  done
fi

if [[ -z "$desktop_bin" || ! -x "$desktop_bin" ]]; then
  echo "mine-teleop-desktop binary not found; build target mine-teleop-desktop first." >&2
  exit 1
fi

export NO_PROXY="${NO_PROXY:-127.0.0.1,localhost}"
export no_proxy="${no_proxy:-127.0.0.1,localhost}"
unset http_proxy https_proxy all_proxy HTTP_PROXY HTTPS_PROXY ALL_PROXY

exec "$desktop_bin" --video-backend=native "$@"
