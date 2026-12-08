#!/usr/bin/env bash
# Build a self-contained, ad-hoc-signed macOS .app and a drag-to-Applications DMG.
#
#   ./scripts/package_macos.sh
#   BUILD_DIR=/path/to/build ./scripts/package_macos.sh
#
# Output: dist/CSDStudio-<version>-macOS-<arch>.dmg
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build}"
DIST="$ROOT/dist"
APP_NAME="CSDStudio"
VERSION="$(sed -nE 's/^project\(CSDStudio VERSION ([0-9A-Za-z._-]+).*/\1/p' "$ROOT/CMakeLists.txt" | head -1)"
ARCH="$(uname -m)"
APP="$DIST/$APP_NAME.app"
DMG="$DIST/${APP_NAME}-${VERSION}-macOS-${ARCH}.dmg"

if [[ -z "$VERSION" ]]; then
    echo "error: cannot read project version from CMakeLists.txt" >&2
    exit 1
fi

MACDEPLOYQT="$(command -v macdeployqt || true)"
if [[ -z "$MACDEPLOYQT" ]]; then
    QT_PREFIX="$(brew --prefix qt 2>/dev/null || true)"
    if [[ -n "$QT_PREFIX" && -x "$QT_PREFIX/bin/macdeployqt" ]]; then
        MACDEPLOYQT="$QT_PREFIX/bin/macdeployqt"
    fi
fi
if [[ -z "$MACDEPLOYQT" ]]; then
    echo "error: macdeployqt not found. Install Qt 6 (brew install qt) first." >&2
    exit 1
fi

if [[ "${SKIP_BUILD:-0}" != "1" ]]; then
    echo "==> Building CSD Studio $VERSION ($ARCH)"
    cmake -S "$ROOT" -B "$BUILD_DIR" -G Ninja -DCMAKE_BUILD_TYPE=Release
    cmake --build "$BUILD_DIR" --target CSDStudio -j 8
fi
if [[ ! -x "$BUILD_DIR/CSDStudio" ]]; then
    echo "error: $BUILD_DIR/CSDStudio not found (build it first or unset SKIP_BUILD)" >&2
    exit 1
fi

echo "==> Assembling $APP"
rm -rf "$APP" "$DMG"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
cp "$BUILD_DIR/CSDStudio" "$APP/Contents/MacOS/CSDStudio"
cp "$ROOT/packaging/CSDStudio.icns" "$APP/Contents/Resources/CSDStudio.icns"
# Built-in Agent Skills are read from Contents/Resources/agent/skills at run time
# (AgentSkillLibrary's bundle candidate); without this copy a shipped build has
# no Skills even though development builds find packaging/agent/skills.
mkdir -p "$APP/Contents/Resources/agent"
cp -R "$ROOT/packaging/agent/skills" "$APP/Contents/Resources/agent/skills"

cat > "$APP/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key><string>zh_CN</string>
    <key>CFBundleExecutable</key><string>CSDStudio</string>
    <key>CFBundleIconFile</key><string>CSDStudio</string>
    <key>CFBundleIdentifier</key><string>com.csdstudio.CSDStudio</string>
    <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
    <key>CFBundleName</key><string>CSD Studio</string>
    <key>CFBundleDisplayName</key><string>CSD Studio</string>
    <key>CFBundlePackageType</key><string>APPL</string>
    <key>CFBundleShortVersionString</key><string>${VERSION}</string>
    <key>CFBundleVersion</key><string>${VERSION}</string>
    <key>LSMinimumSystemVersion</key><string>12.0</string>
    <key>NSHighResolutionCapable</key><true/>
    <key>NSHumanReadableCopyright</key><string>Copyright © 2026 Willie Zou</string>
</dict>
</plist>
PLIST

echo "==> Deploying Qt frameworks"
MACDEPLOYQT_LOG="$(mktemp -t csdstudio-macdeployqt)"
if ! "$MACDEPLOYQT" "$APP" -always-overwrite >"$MACDEPLOYQT_LOG" 2>&1; then
    cat "$MACDEPLOYQT_LOG" >&2
    rm -f "$MACDEPLOYQT_LOG"
    exit 1
fi
# Hide the known optional-module resolution errors; the plugins that reference
# them are pruned below. Any other warning remains visible.
grep -vE 'Cannot resolve rpath "@rpath/(QtPdf|QtSvg|QtVirtualKeyboard)' \
    "$MACDEPLOYQT_LOG" >&2 || true
rm -f "$MACDEPLOYQT_LOG"

# Optional Qt plugins may link against modules that Homebrew Qt does not ship in
# the same prefix (QtPdf / QtSvg / QtVirtualKeyboard). They are not used by CSD
# Studio, so drop them instead of shipping plugins with unresolved @rpath deps.
echo "==> Pruning unused plugins"
rm -f "$APP/Contents/PlugIns/imageformats/libqpdf.dylib" \
      "$APP/Contents/PlugIns/iconengines/libqsvgicon.dylib" \
      "$APP/Contents/PlugIns/platforminputcontexts/libqtvirtualkeyboardplugin.dylib"
rmdir "$APP/Contents/PlugIns/platforminputcontexts" 2>/dev/null || true

# macdeployqt rewrites direct links but can leave the build machine's absolute
# LC_RPATH in place; on a Mac without Homebrew Qt that would try to load a second
# Qt copy (or fail outright). Strip every absolute rpath from the bundle.
echo "==> Stripping absolute rpaths"
while IFS= read -r -d '' binary; do
    file "$binary" | grep -q 'Mach-O' || continue
    while IFS= read -r rpath; do
        [[ -n "$rpath" ]] || continue
        install_name_tool -delete_rpath "$rpath" "$binary" 2>/dev/null || true
    done < <(otool -l "$binary" 2>/dev/null \
             | awk '/LC_RPATH/{getline; getline; print $2}' \
             | grep -E '^/' || true)
done < <(find "$APP/Contents" -type f -print0)

echo "==> Checking for non-system dependencies"
if find "$APP/Contents" -type f -perm -111 -print0 | xargs -0 otool -L 2>/dev/null \
        | grep -E '^[[:space:]]+/(opt|Users|Volumes)/'; then
    echo "error: bundle still references a machine-local library" >&2
    exit 1
fi

echo "==> Checking for unresolved @rpath dependencies"
MISSING_RPATH=0
while IFS= read -r -d '' binary; do
    while IFS= read -r dep; do
        [[ "$dep" == @rpath/* ]] || continue
        rel="${dep#@rpath/}"
        if [[ ! -e "$APP/Contents/Frameworks/$rel" && ! -e "$APP/Contents/lib/$rel" ]]; then
            echo "error: unresolved $dep referenced by $binary" >&2
            MISSING_RPATH=1
        fi
    done < <(otool -L "$binary" 2>/dev/null | awk 'NR > 1 {print $1}')
done < <(find "$APP/Contents" -type f -print0)
if [[ "$MISSING_RPATH" -ne 0 ]]; then
    exit 1
fi

echo "==> Ad-hoc code signing"
codesign --force --deep --sign - "$APP"
codesign --verify --deep --strict --verbose=2 "$APP"

echo "==> Creating DMG"
STAGE="$DIST/dmg-stage"
rm -rf "$STAGE"
mkdir -p "$STAGE"
cp -R "$APP" "$STAGE/"
ln -s /Applications "$STAGE/Applications"
hdiutil create -volname "CSD Studio $VERSION" -srcfolder "$STAGE" -ov -format UDZO "$DMG" >/dev/null
rm -rf "$STAGE"

echo
echo "Done: $DMG"
du -h "$DMG"
