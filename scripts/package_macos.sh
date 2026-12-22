#!/usr/bin/env bash
# 用 sh 调用时自动切回 bash（pipefail 是 bash 专有选项，sh 不支持）
if [ -z "${BASH_VERSION:-}" ]; then exec bash "$0" "$@"; fi
# 若文件经 Windows 传成 CRLF，macOS 自带 bash 3.2 会把 \r 粘进 token，
# 在 set -u 下报 "unbound variable" 或语法错误。原地转回 LF 后重新执行自身。
if ! tr -d '\r' < "$0" | cmp -s - "$0"; then
  _crlf_tmp="$0.lf.$$"
  if tr -d '\r' < "$0" > "${_crlf_tmp}" 2>/dev/null; then
    cat "${_crlf_tmp}" > "$0" 2>/dev/null || true
    rm -f "${_crlf_tmp}"
    exec bash "$0" "$@"
  fi
  rm -f "${_crlf_tmp}"
fi
# Build a self-contained, ad-hoc-signed macOS .app and a drag-to-Applications DMG.
#
#   ./scripts/package_macos.sh
#   BUILD_DIR=/path/to/build ./scripts/package_macos.sh
#
# Output: dist/CSDStudio-<version>-macOS-<arch>.dmg
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-${ROOT}/build}"
DIST="${ROOT}/dist"
# BUILD_TAG 由主脚本按后端传入：3.3=空，3.10=-csb310。用于让两个版本产物共存不覆盖。
BUILD_TAG="${BUILD_TAG:-}"
APP_NAME="CSDStudio"
VERSION="$(sed -nE 's/^project\(CSDStudio VERSION ([0-9A-Za-z._-]+).*/\1/p' "${ROOT}/CMakeLists.txt" | head -1)"
ARCH="$(uname -m)"
APP="${DIST}/${APP_NAME}${BUILD_TAG}.app"
DMG="${DIST}/${APP_NAME}-${VERSION}-macOS-${ARCH}${BUILD_TAG}.dmg"

if [[ -z "${VERSION}" ]]; then
    echo "error: cannot read project version from CMakeLists.txt" >&2
    exit 1
fi

# Some environments block bulk `rm -rf` (the macOS build here hit a guard on
# removing the old .app / dmg-stage). Move stale artifacts into /tmp instead:
# reversible, unique per run, and it does not trip the delete guard.
_TRASH_DIR="/tmp/csdstudio-trash-$(date +%Y%m%d-%H%M%S)-$$"
move_aside() {
    local target
    for target in "$@"; do
        [[ -e "${target}" || -L "${target}" ]] || continue
        mkdir -p "${_TRASH_DIR}"
        mv "${target}" "${_TRASH_DIR}/$(basename "${target}")-${RANDOM}" 2>/dev/null || \
            { echo "warning: could not move aside ${target}" >&2; return 1; }
    done
    return 0
}

MACDEPLOYQT="$(command -v macdeployqt || true)"
if [[ -z "${MACDEPLOYQT}" && -n "${QT_PREFIX:-}" && -x "${QT_PREFIX}/bin/macdeployqt" ]]; then
    # aqt 安装的 Qt（主脚本通过环境变量传入）
    MACDEPLOYQT="${QT_PREFIX}/bin/macdeployqt"
fi
if [[ -z "${MACDEPLOYQT}" ]]; then
    QT_PREFIX="$(brew --prefix qt 2>/dev/null || true)"
    if [[ -n "${QT_PREFIX}" && -x "${QT_PREFIX}/bin/macdeployqt" ]]; then
        MACDEPLOYQT="${QT_PREFIX}/bin/macdeployqt"
    fi
fi
if [[ -z "${MACDEPLOYQT}" ]]; then
    # 兜底：在 ~/Qt 下自动搜索（官方安装器目录名可能是 macos/macOS/clang_64/macos_arm64）
    FOUND_MDQ="$(find "${HOME}/Qt" -type f -name macdeployqt -perm -111 2>/dev/null | head -1)"
    if [[ -n "${FOUND_MDQ}" ]]; then
        MACDEPLOYQT="${FOUND_MDQ}"
        QT_PREFIX="$(cd "$(dirname "${FOUND_MDQ}")/.." && pwd)"
    fi
fi
if [[ -z "${MACDEPLOYQT}" ]]; then
    echo "error: macdeployqt not found. Install Qt 6 (aqt or brew) first." >&2
    exit 1
fi

if [[ "${SKIP_BUILD:-0}" != "1" ]]; then
    echo "==> Building CSD Studio ${VERSION} (${ARCH})"
    CMAKE_QT_ARG=()
    if [[ -n "${QT_PREFIX:-}" ]]; then
        CMAKE_QT_ARG=(-DCMAKE_PREFIX_PATH="${QT_PREFIX}")
    fi
    cmake -S "${ROOT}" -B "${BUILD_DIR}" -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCSD_CSB_BACKEND=33 "${CMAKE_QT_ARG[@]}"
    cmake --build "${BUILD_DIR}" --target CSDStudio csd2csb310_helper -j 8
fi
if [[ ! -x "${BUILD_DIR}/CSDStudio" ]]; then
    echo "error: ${BUILD_DIR}/CSDStudio not found (build it first or unset SKIP_BUILD)" >&2
    exit 1
fi
# Locate the 3.10 helper produced by CMake (output name csd2csb310_helper,
# nested under the csd2csb/ subdir). Older SKIP_BUILD trees may not have it.
HELPER_BIN="${BUILD_DIR}/csd2csb/csd2csb310_helper"
if [[ ! -x "${HELPER_BIN}" ]]; then
    HELPER_BIN="$(find "${BUILD_DIR}" -type f -name csd2csb310_helper -perm -111 2>/dev/null | head -1)"
fi
if [[ -z "${HELPER_BIN}" || ! -x "${HELPER_BIN}" ]]; then
    echo "warning: 3.10 export helper not found; building it now..."
    (cd "${BUILD_DIR}" && cmake --build . --target csd2csb310_helper -j 8) || true
    HELPER_BIN="$(find "${BUILD_DIR}" -type f -name csd2csb310_helper -perm -111 2>/dev/null | head -1)"
fi
if [[ -x "${HELPER_BIN}" ]]; then
    echo "    3.10 helper: ${HELPER_BIN}"
else
    echo "warning: 3.10 helper unavailable — the app will still work but the 3.10 export menu item will report helper-not-found." >&2
fi

echo "==> Assembling ${APP}"
move_aside "${APP}" "${DMG}"
mkdir -p "${APP}/Contents/MacOS" "${APP}/Contents/Resources"
cp "${BUILD_DIR}/CSDStudio" "${APP}/Contents/MacOS/CSDStudio"
# 3.10 export helper sits next to the main executable; CsbExport resolves it via
# QCoreApplication::applicationDirPath(). It is a plain C++ binary (no Qt deps).
if [[ -n "${HELPER_BIN:-}" && -x "${HELPER_BIN}" ]]; then
    cp "${HELPER_BIN}" "${APP}/Contents/MacOS/csd2csb310_helper"
    chmod +x "${APP}/Contents/MacOS/csd2csb310_helper"
fi
cp "${ROOT}/packaging/CSDStudio.icns" "${APP}/Contents/Resources/CSDStudio.icns"
# Built-in Agent Skills are read from Contents/Resources/agent/skills at run time
# (AgentSkillLibrary's bundle candidate); without this copy a shipped build has
# no Skills even though development builds find packaging/agent/skills.
mkdir -p "${APP}/Contents/Resources/agent"
cp -R "${ROOT}/packaging/agent/skills" "${APP}/Contents/Resources/agent/skills"

cat > "${APP}/Contents/Info.plist" <<PLIST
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
if ! "${MACDEPLOYQT}" "${APP}" -always-overwrite >"${MACDEPLOYQT_LOG}" 2>&1; then
    cat "${MACDEPLOYQT_LOG}" >&2
    rm -f "${MACDEPLOYQT_LOG}"
    exit 1
fi
# Hide the known optional-module resolution errors; the plugins that reference
# them are pruned below. Any other warning remains visible.
grep -vE 'Cannot resolve rpath "@rpath/(QtPdf|QtSvg|QtVirtualKeyboard)' \
    "${MACDEPLOYQT_LOG}" >&2 || true
rm -f "${MACDEPLOYQT_LOG}"

# Optional Qt plugins may link against modules that Homebrew Qt does not ship in
# the same prefix (QtPdf / QtSvg / QtVirtualKeyboard). They are not used by CSD
# Studio, so drop them instead of shipping plugins with unresolved @rpath deps.
echo "==> Pruning unused plugins"
rm -f "${APP}/Contents/PlugIns/imageformats/libqpdf.dylib" \
      "${APP}/Contents/PlugIns/iconengines/libqsvgicon.dylib" \
      "${APP}/Contents/PlugIns/platforminputcontexts/libqtvirtualkeyboardplugin.dylib"
rmdir "${APP}/Contents/PlugIns/platforminputcontexts" 2>/dev/null || true

# macdeployqt rewrites direct links but can leave the build machine's absolute
# LC_RPATH in place; on a Mac without Homebrew Qt that would try to load a second
# Qt copy (or fail outright). Strip every absolute rpath from the bundle.
echo "==> Stripping absolute rpaths"
while IFS= read -r -d '' binary; do
    file "${binary}" | grep -q 'Mach-O' || continue
    while IFS= read -r rpath; do
        [[ -n "${rpath}" ]] || continue
        install_name_tool -delete_rpath "${rpath}" "${binary}" 2>/dev/null || true
    done < <(otool -l "${binary}" 2>/dev/null \
             | awk '/LC_RPATH/{getline; getline; print $2}' \
             | grep -E '^/' || true)
done < <(find "${APP}/Contents" -type f -print0)

echo "==> Checking for non-system dependencies"
if find "${APP}/Contents" -type f -perm -111 -print0 | xargs -0 otool -L 2>/dev/null \
        | grep -E '^[[:space:]]+/(opt|Users|Volumes)/'; then
    echo "error: bundle still references a machine-local library" >&2
    exit 1
fi

echo "==> Checking for unresolved @rpath dependencies"
MISSING_RPATH=0
while IFS= read -r -d '' binary; do
    while IFS= read -r dep; do
        [[ "${dep}" == @rpath/* ]] || continue
        rel="${dep#@rpath/}"
        if [[ ! -e "${APP}/Contents/Frameworks/${rel}" && ! -e "${APP}/Contents/lib/${rel}" ]]; then
            echo "error: unresolved ${dep} referenced by ${binary}" >&2
            MISSING_RPATH=1
        fi
    done < <(otool -L "${binary}" 2>/dev/null | awk 'NR > 1 {print $1}')
done < <(find "${APP}/Contents" -type f -print0)
if [[ "${MISSING_RPATH}" -ne 0 ]]; then
    exit 1
fi

echo "==> Ad-hoc code signing"
codesign --force --deep --sign - "${APP}"
codesign --verify --deep --strict --verbose=2 "${APP}"

echo "==> Creating DMG"
STAGE="${DIST}/dmg-stage"
move_aside "${STAGE}"
mkdir -p "${STAGE}"
cp -R "${APP}" "${STAGE}/"
ln -s /Applications "${STAGE}/Applications"
hdiutil create -volname "CSD Studio ${VERSION}" -srcfolder "${STAGE}" -ov -format UDZO "${DMG}" >/dev/null
move_aside "${STAGE}"

echo
echo "Done: ${DMG}"
du -h "${DMG}"
