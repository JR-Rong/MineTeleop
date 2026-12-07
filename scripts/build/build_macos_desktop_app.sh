#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
output_dir="${1:-$repo_root/dist}"
app_bundle="$output_dir/MineTeleop.app"
contents_dir="$app_bundle/Contents"

default_deps="/Volumes/SystemDisk/Workspace/mine-teleop-artifacts/mac-receiver-ab-20261027/deps"
gst_deps="${MINE_TELEOP_MACOS_GST_DEPS:-$default_deps}"

if [[ -z "${PKG_CONFIG_PATH:-}" ]]; then
  if [[ -d "$gst_deps/prefix/opt" ]]; then
    export PKG_CONFIG_PATH="$(find -L "$gst_deps/prefix/opt" -type d -name pkgconfig | paste -sd: -):/opt/homebrew/lib/pkgconfig"
  elif [[ -d "/Library/Frameworks/GStreamer.framework/Versions/1.0/lib/pkgconfig" ]]; then
    export PKG_CONFIG_PATH="/Library/Frameworks/GStreamer.framework/Versions/1.0/lib/pkgconfig:/opt/homebrew/lib/pkgconfig"
  elif [[ -d "/opt/homebrew/lib/pkgconfig" ]]; then
    export PKG_CONFIG_PATH="/opt/homebrew/lib/pkgconfig"
  fi
fi

build_dir="${MINE_TELEOP_DESKTOP_BUILD_DIR:-$repo_root/build}"
cmake -S "$repo_root" -B "$build_dir" \
  -DCMAKE_BUILD_TYPE=Release \
  -DMINE_TELEOP_DESKTOP_NATIVE_RECEIVER=ON \
  -DMINE_TELEOP_REQUIRE_DESKTOP_NATIVE_RECEIVER=ON \
  -DMINE_TELEOP_FETCH_MISSING_DEPS=ON

cmake --build "$build_dir" --target mine-teleop-desktop -j"${MINE_TELEOP_BUILD_JOBS:-8}"
desktop_bin="$build_dir/mine-teleop-desktop"

mkdir -p "$output_dir"
rm -rf "$app_bundle"
mkdir -p \
  "$contents_dir/MacOS" \
  "$contents_dir/Frameworks" \
  "$contents_dir/Resources/gstreamer-plugins" \
  "$contents_dir/MacOS" \
  "$contents_dir/Resources/config"

cp "$repo_root/packaging/desktop/Info.plist" "$contents_dir/Info.plist"
cp "$repo_root/packaging/desktop/MineTeleop.icns" "$contents_dir/Resources/MineTeleop.icns"
cp "$desktop_bin" "$contents_dir/MacOS/MineTeleop"
chmod 755 "$contents_dir/MacOS/MineTeleop"

cp -R "$repo_root/cpp/web/assets" "$contents_dir/Resources/assets"
config_src="${MINE_TELEOP_BUNDLE_CONFIG:-$repo_root/configs/driver-console.dev.yaml}"
cp "$config_src" "$contents_dir/Resources/config/driver-console.yaml"

if [[ -d "$gst_deps/selected-plugins" ]]; then
  cp -L "$gst_deps/selected-plugins/"*.dylib "$contents_dir/Resources/gstreamer-plugins/"
  scanner="$(find -L "$gst_deps" -name gst-plugin-scanner -type f 2>/dev/null | head -n 1 || true)"
  if [[ -n "$scanner" ]]; then
    cp -L "$scanner" "$contents_dir/MacOS/gst-plugin-scanner"
    chmod 755 "$contents_dir/MacOS/gst-plugin-scanner"
  fi
else
  gst_plugin_src=""
  for candidate in \
    "/Library/Frameworks/GStreamer.framework/Versions/1.0/lib/gstreamer-1.0" \
    "/opt/homebrew/lib/gstreamer-1.0"; do
    if [[ -d "$candidate" ]]; then
      gst_plugin_src="$candidate"
      break
    fi
  done
  if [[ -z "$gst_plugin_src" ]]; then
    echo "GStreamer plugin directory not found for bundling." >&2
    exit 1
  fi
  required_plugins=(
    libgstapp.dylib libgstapplemedia.dylib libgstcoreelements.dylib libgstdtls.dylib
    libgstnice.dylib libgstopengl.dylib libgstrtp.dylib libgstrtpmanager.dylib
    libgstsctp.dylib libgstsrtp.dylib libgsttypefindfunctions.dylib libgstudp.dylib
    libgstvideoconvertscale.dylib libgstvideoparsersbad.dylib libgstvideotestsrc.dylib libgstwebrtc.dylib
  )
  for p in "${required_plugins[@]}"; do
    found_p="$(find -L "$gst_plugin_src" /opt/homebrew/opt -name "$p" -type f 2>/dev/null | head -n 1 || true)"
    if [[ -n "$found_p" ]]; then
      cp -L "$found_p" "$contents_dir/Resources/gstreamer-plugins/$p"
    fi
  done
  scanner="$(find -L /Library/Frameworks/GStreamer.framework /opt/homebrew/opt -name gst-plugin-scanner -type f 2>/dev/null | head -n 1 || true)"
  if [[ -n "$scanner" ]]; then
    cp -L "$scanner" "$contents_dir/MacOS/gst-plugin-scanner"
    chmod 755 "$contents_dir/MacOS/gst-plugin-scanner"
  fi
fi

python3 - "$contents_dir" "$gst_deps" <<'PY'
import glob, os, shutil, subprocess, sys

contents = sys.argv[1]
gst_deps = sys.argv[2]
macos_bin = os.path.join(contents, "MacOS", "MineTeleop")
fw_dir = os.path.join(contents, "Frameworks")
plugin_dir = os.path.join(contents, "Resources", "gstreamer-plugins")
scanner_bin = os.path.join(contents, "MacOS", "gst-plugin-scanner")

search_dirs = []
if os.path.isdir(os.path.join(gst_deps, "bottles")):
    for root, dirs, _ in os.walk(os.path.join(gst_deps, "bottles")):
        if os.path.basename(root) == "lib":
            search_dirs.append(root)
for extra in ["/opt/homebrew/lib", "/Library/Frameworks/GStreamer.framework/Versions/1.0/lib"]:
    if os.path.isdir(extra):
        search_dirs.append(extra)

def is_system_lib(dep: str) -> bool:
    return dep.startswith("/System/") or dep.startswith("/usr/lib/")

def otool_deps(path: str):
    out = subprocess.check_output(["otool", "-L", path], text=True)
    deps = []
    for line in out.splitlines()[1:]:
        line = line.strip()
        if line:
            deps.append(line.split(" (", 1)[0].strip())
    return deps

def resolve_dep(dep: str, referrer: str) -> str:
    if os.path.isfile(dep):
        return os.path.realpath(dep)
    base = os.path.basename(dep)
    ref_dir = os.path.dirname(os.path.realpath(referrer))
    cand = os.path.join(ref_dir, base)
    if os.path.isfile(cand):
        return os.path.realpath(cand)
    for d in search_dirs:
        c = os.path.join(d, base)
        if os.path.isfile(c):
            return os.path.realpath(c)
    raise FileNotFoundError(f"Cannot resolve dylib {dep} (referenced by {referrer})")

roots = [macos_bin] + sorted(glob.glob(os.path.join(plugin_dir, "*.dylib")))
if os.path.isfile(scanner_bin):
    roots.append(scanner_bin)

bundled_by_name = {}
orig_source_by_dest = {r: r for r in roots}
queue = list(roots)

while queue:
    target = queue.pop(0)
    src_for_lookup = orig_source_by_dest.get(target, target)
    deps = otool_deps(target)
    for idx, dep in enumerate(deps):
        if is_system_lib(dep) or dep.startswith("@executable_path/") or dep.startswith("@loader_path/"):
            continue
        base = os.path.basename(dep)
        if idx == 0 and os.path.basename(target) == base and target not in (macos_bin, scanner_bin):
            continue
        resolved = resolve_dep(dep, src_for_lookup)
        dest_fw = os.path.join(fw_dir, base)
        if base not in bundled_by_name:
            shutil.copy2(resolved, dest_fw)
            os.chmod(dest_fw, 0o755)
            bundled_by_name[base] = dest_fw
            orig_source_by_dest[dest_fw] = resolved
            queue.append(dest_fw)

def rewrite_macho(path: str, kind: str):
    os.chmod(path, 0o755)
    if kind in ("framework", "plugin"):
        subprocess.check_call(["install_name_tool", "-id", f"@loader_path/{os.path.basename(path)}", path])
    deps = otool_deps(path)
    for idx, dep in enumerate(deps):
        if is_system_lib(dep):
            continue
        base = os.path.basename(dep)
        if idx == 0 and kind in ("framework", "plugin") and base == os.path.basename(path):
            continue
        if base not in bundled_by_name:
            continue
        if kind in ("exe", "helper"):
            new_ref = f"@executable_path/../Frameworks/{base}"
        elif kind == "framework":
            new_ref = f"@loader_path/{base}"
        elif kind == "plugin":
            new_ref = f"@loader_path/../../Frameworks/{base}"
        else:
            raise ValueError(kind)
        if dep != new_ref:
            subprocess.check_call(["install_name_tool", "-change", dep, new_ref, path])

rewrite_macho(macos_bin, "exe")
if os.path.isfile(scanner_bin):
    rewrite_macho(scanner_bin, "helper")
for fw in sorted(bundled_by_name.values()):
    rewrite_macho(fw, "framework")
for pl in sorted(glob.glob(os.path.join(plugin_dir, "*.dylib"))):
    rewrite_macho(pl, "plugin")

all_bins = [macos_bin] + list(bundled_by_name.values()) + sorted(glob.glob(os.path.join(plugin_dir, "*.dylib")))
if os.path.isfile(scanner_bin):
    all_bins.append(scanner_bin)
leaks = []
for b in all_bins:
    for dep in otool_deps(b):
        if not (is_system_lib(dep) or dep.startswith("@executable_path/") or dep.startswith("@loader_path/")):
            leaks.append((b, dep))
if leaks:
    raise RuntimeError(f"External dylib references leaked into bundle: {leaks[:5]}")
print(f"Bundled {len(bundled_by_name)} Frameworks and {len(glob.glob(os.path.join(plugin_dir, '*.dylib')))} GStreamer plugins cleanly.")
PY

for dylib in "$contents_dir/Frameworks/"*.dylib "$contents_dir/Resources/gstreamer-plugins/"*.dylib; do
  codesign --force --sign - "$dylib"
done
if [[ -f "$contents_dir/MacOS/gst-plugin-scanner" ]]; then
  codesign --force --sign - "$contents_dir/MacOS/gst-plugin-scanner"
fi
codesign --force --sign - "$contents_dir/MacOS/MineTeleop"
codesign --force --sign - "$app_bundle"
codesign --verify --deep --strict "$app_bundle"

smoke_out="$(cd / && env -i HOME="$HOME" PATH="/usr/bin:/bin:/usr/sbin:/sbin" "$contents_dir/MacOS/MineTeleop" --smoke-test --video-backend=native)"
echo "$smoke_out"
if [[ "$smoke_out" != *'"event":"desktop_smoke_passed"'* ]]; then
  echo "Standalone MineTeleop.app smoke test failed!" >&2
  exit 1
fi

echo "Standalone macOS app bundle ready: $app_bundle"
