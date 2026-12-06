#!/usr/bin/env bash
# Builds Vellora.app for Apple silicon and Intel, bundles Qt into it with
# macdeployqt, signs it ad hoc and packs it into a drag-to-Applications .dmg.
#
# Usage: installer/macos/package-dmg.sh [OUTPUT_DIR]
#   QMAKE            qmake of the Qt 6 to bundle (default: qmake6 or qmake on PATH)
#   VELLORA_VERSION  version in the file name (default: workspace version)
#   SKIP_BUILD=1     reuse an existing target/qt-macos/app build
#
# Not notarized: the first launch of a downloaded copy needs Open Anyway in
# System Settings > Privacy & Security (or right-click > Open on older macOS).
set -euo pipefail

mac_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$mac_dir/../.." && pwd)"
out_dir="${1:-$root/target/dmg}"
version="${VELLORA_VERSION:-$(tr -d '\r' <"$root/Cargo.toml" | sed -n 's/^version *= *"\(.*\)"/\1/p' | head -n1)}"
version="${version//$'\r'/}"
[[ "$version" =~ ^[0-9A-Za-z.+-]+$ ]] || { echo "Bad version: '$version'" >&2; exit 1; }
build_root="$root/target/qt-macos"

if [[ -z "${QMAKE:-}" ]]; then
  if command -v qmake6 >/dev/null 2>&1; then QMAKE="$(command -v qmake6)"
  elif command -v qmake >/dev/null 2>&1; then QMAKE="$(command -v qmake)"
  else echo "qmake6/qmake not found; install Qt 6 or set QMAKE." >&2; exit 1
  fi
fi
export QMAKE
macdeployqt="$("$QMAKE" -query QT_INSTALL_BINS)/macdeployqt"
[[ -x "$macdeployqt" ]] || { echo "macdeployqt not found beside $QMAKE" >&2; exit 1; }

if [[ "${SKIP_BUILD:-0}" != 1 ]]; then
  "$root/qt-app/build.sh" --universal --build-root "$build_root"
fi
built="$build_root/app/Vellora.app"
[[ -d "$built" ]] || { echo "Missing $built" >&2; exit 1; }

stage="$root/target/dmg-stage"
rm -rf "$stage"
mkdir -p "$stage" "$out_dir"
app="$stage/Vellora.app"
cp -R "$built" "$app"

"$macdeployqt" "$app" -verbose=1
licenses="$app/Contents/Resources/licenses"
mkdir -p "$licenses"
cp "$root/installer/assets/LICENSE.txt" "$licenses/Vellora-MIT.txt"
cp "$root/installer/qt-licenses/"* "$licenses/"

# Every binary must carry both architectures, or the app won't start on one kind of Mac.
while IFS= read -r -d '' binary; do
  if file "$binary" | grep -q 'Mach-O'; then
    archs="$(lipo -archs "$binary")"
    [[ " $archs " == *" arm64 "* && " $archs " == *" x86_64 "* ]] || {
      echo "Not universal ($archs): $binary" >&2; exit 1; }
  fi
done < <(find "$app/Contents" -type f \( -perm -u+x -o -name '*.dylib' \) -print0)

# macdeployqt rewrites the binaries, which breaks the linker's ad hoc
# signature; Apple silicon refuses to run unsigned code, so sign again.
codesign --force --deep --sign - "$app"
codesign --verify --deep --strict "$app"

ln -s /Applications "$stage/Applications"
dmg="$out_dir/Vellora-$version-macos.dmg"
rm -f "$dmg"
# hdiutil on CI runners sometimes reports "Resource busy"; try a few times.
for attempt in 1 2 3 4 5; do
  if hdiutil create -volname "Vellora $version" -srcfolder "$stage" -fs HFS+ -format UDZO -ov "$dmg"; then
    break
  fi
  [[ "$attempt" == 5 ]] && { echo "hdiutil failed" >&2; exit 1; }
  sleep 5
done
hdiutil verify "$dmg"
echo "Built: $dmg"
