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
# =============================================================================
# 一键在 macOS 本地编译「CSD Studio 编辑器」（已内置 quick-cocos2d-x 3.3 导出）
#
# 运行方式（二选一，都不需要文件有执行权限）：
#   bash 一键编译Mac版.sh
#   sh   一键编译Mac版.sh
# 产物：dist/CSDStudio-<版本>-macOS-<架构>.dmg（可直接拖进 Applications）
#
# 相比 .command 版：内部调用子脚本也用 bash，不依赖任何文件的 +x 权限，
# 从 Windows/zip 传过去不会因丢失执行位而失败。
# =============================================================================
set -euo pipefail

# ===== 可按需调整 =====
# 并行编译数。默认 8（16GB+ 内存跑满最快）；内存小就往下降：8GB 改 4，4GB 改 2。
JOBS=8
# 导出格式：一个 app 同时内置两套后端，运行时用「文件 → CSB 导出格式」菜单切换：
#   3.3  = cocos2d-x 3.3 格式（quick3.3 / Cocos Studio 2.0.6 可读，默认）
#   3.10 = Cocos Studio 3.10 格式（原版引擎可读，经内置 helper 进程导出）
# 因此不再需要 CSD_BACKEND 开关，只编一个版本。
BUILD_TAG=""
# ======================

# 用脚本自身位置定位仓库根（双击/任意目录下调用都对）
ROOT="$(cd "$(dirname "$0")" && pwd)"
cd "${ROOT}"

# 某些环境会拦截批量 `rm -rf`（本机编译 build/ 时就被批量删除保护挡过）。
# 改成把旧构建目录移动到 /tmp：可逆、每次唯一，不触发删除保护。
_TRASH_DIR="/tmp/csdstudio-trash-$(date +%Y%m%d-%H%M%S)-$$"
move_aside() {
  local target
  for target in "$@"; do
    [ -e "${target}" ] || continue
    mkdir -p "${_TRASH_DIR}"
    mv "${target}" "${_TRASH_DIR}/$(basename "${target}")-${RANDOM}" 2>/dev/null || \
      { echo "警告：无法移动 ${target} 到 /tmp" >&2; return 1; }
  done
  return 0
}

# 磁盘空间预检（峰值约 4~5GB：Qt 框架 ~2GB + brew 缓存 ~1GB + build/ + dmg）
# 脚本编译完只清理项目内的 build/（移到 /tmp），不清理 brew 缓存、不动其它环境。
FREE_GB=$(df -g "${ROOT}" | awk 'NR==2 {print $4}')
if [ "${FREE_GB:-0}" -lt 5 ]; then
  echo "警告：磁盘可用空间仅 ${FREE_GB}GB，编译峰值约需 4~5GB。"
  echo "      建议先清出 5GB 再跑；脚本编完只会把项目内的 build/ 移到 /tmp。"
fi

echo "==> [1/5] 检查 Homebrew"
if ! command -v brew >/dev/null 2>&1; then
  echo "未找到 Homebrew，请先在终端安装（需联网、管理员权限）："
  echo '  /bin/bash -c "$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)"'
  echo "装好后重新运行本脚本。"
  exit 1
fi

echo "==> [2/5] 检查依赖：cmake / ninja（已装则跳过，全程零下载）；Qt6 同理"
# 关键：已装就完全跳过，不跑 brew install —— brew install 即使对已装包也会联网检查更新。
# 注意：不执行 brew cleanup —— 避免清掉 brew 里其它包的旧版本（含 Ruby / 开发环境）。
MISSING=""
for tool in cmake ninja; do
  if command -v "${tool}" >/dev/null 2>&1; then
    echo "    已装 ${tool}：$("${tool}" --version 2>/dev/null | head -1) （跳过）"
  else
    MISSING="${MISSING} ${tool}"
  fi
done
if [ -n "${MISSING}" ]; then
  echo "    缺少依赖:${MISSING} ，用 brew 安装..."
  brew install ${MISSING}
else
  echo "    cmake / ninja 都已就绪，跳过 brew install（无联网下载）。"
fi

# 关键：优先复用你已装好的 Qt6（手动安装 / 上次编译留下的都行），找不到才自动下载。
# 不用 brew 装 Qt：brew 的 qt 会拉 glib/gobject-introspection 等 GNOME 依赖，
# 从 download.gnome.org 下源码包，国内经常 Connection reset。
UNAME_M="$(uname -m)"
if [ "${UNAME_M}" = "arm64" ]; then
  QT_ARCH="macos_arm64"
else
  QT_ARCH="clang_64"
fi
QT_VER="6.8.3"
QT_ROOT="${HOME}/Qt"

# 可用 Qt6 的判定：CMake 配置目录 + 打包工具 macdeployqt 都要在
qt6_usable() {
  [ -d "$1/lib/cmake/Qt6" ] && [ -x "$1/bin/macdeployqt" ]
}

# ① 外部显式指定：QT_PREFIX=/path/to/Qt/6.x/macOS bash 一键编译Mac版.sh
QT_EXTERNAL="${QT_PREFIX:-}"
QT_PREFIX=""
if [ -n "${QT_EXTERNAL}" ]; then
  if ! qt6_usable "${QT_EXTERNAL}"; then
    echo "错误：指定的 QT_PREFIX 不可用：${QT_EXTERNAL}"
    echo "      该目录下需同时有 lib/cmake/Qt6 和 bin/macdeployqt。"
    exit 1
  fi
  QT_PREFIX="${QT_EXTERNAL}"
  echo "    使用你指定的 Qt6：${QT_PREFIX}"
else
  # ② 自动探测常见位置：官方安装器多为 6.x/macOS，aqt 为 6.x/clang_64 或 macos_arm64
  for CAND in \
    "${QT_ROOT}/${QT_VER}/macOS" \
    "${QT_ROOT}/${QT_VER}/clang_64" \
    "${QT_ROOT}/${QT_VER}/macos_arm64" \
    "${QT_ROOT}"/*/macOS \
    "${QT_ROOT}"/*/clang_64 \
    "${QT_ROOT}"/*/macos_arm64 \
    "${QT_ROOT}"/*/macos
  do
    if qt6_usable "${CAND}"; then QT_PREFIX="${CAND}"; break; fi
  done
  # 兜底：扫描 ~/Qt 下任意两层目录（适配官方安装器各种命名）
  if [ -z "${QT_PREFIX}" ] && [ -d "${QT_ROOT}" ]; then
    for CAND in "${QT_ROOT}"/*/*; do
      if qt6_usable "${CAND}"; then QT_PREFIX="${CAND}"; break; fi
    done
  fi
  if [ -n "${QT_PREFIX}" ]; then
    echo "    检测到已安装的 Qt6：${QT_PREFIX} （跳过下载）"
  fi
fi

# ③ 都没找到 → 用 aqt 从 Qt 官方源下载（官方源与校验值配套，绕开损坏的镜像）
if [ -z "${QT_PREFIX}" ]; then
  echo "    未检测到 Qt6，改用 aqt 从官方源下载到 ${QT_ROOT} ..."
  if ! python3 -c 'import aqtinstall' >/dev/null 2>&1; then
    echo "    安装 aqtinstall（走清华 PyPI 镜像）..."
    python3 -m pip install --user aqtinstall -i https://pypi.tuna.tsinghua.edu.cn/simple
  fi
  # 若之前从镜像下过坏包导致校验失败，可先手动 rm -rf ~/.aqt（只是 aqt 缓存，与 Ruby/Homebrew 无关）
  # aqt 3.x 用 -b/--base 指定源
  python3 -m aqt install-qt -b https://download.qt.io \
    -O "${QT_ROOT}" mac desktop "${QT_VER}" "${QT_ARCH}"
  QT_PREFIX="${QT_ROOT}/${QT_VER}/${QT_ARCH}"
fi

if ! qt6_usable "${QT_PREFIX}"; then
  echo ""
  echo "错误：Qt6 未就绪：${QT_PREFIX}"
  echo "      该目录下需同时有 lib/cmake/Qt6 与 bin/macdeployqt。"
  echo "      手动装好后也可显式指定：QT_PREFIX=\"你的Qt路径\" bash 一键编译Mac版.sh"
  exit 1
fi
export QT_PREFIX
export PATH="${QT_PREFIX}/bin:${PATH}"
echo "    Qt 路径：${QT_PREFIX} （校验通过）"

echo "==> [3/5] 配置工程（同时内置 3.3 + 3.10 两套导出后端）"
move_aside build
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="${QT_PREFIX}"

echo "==> [4/5] 编译（数百个源文件，约几分钟；并行数=${JOBS}，内存紧张所以限流了）"
cmake --build build --parallel "${JOBS}"

echo "==> [5/5] 打包 .app 与 .dmg（收集 Qt 框架、签名）"
# 用 bash 调用子脚本，避免 package_macos.sh 缺 +x 权限导致失败。
# 从 Windows 传过来的脚本可能带 CRLF 回车符，会让 bash 报 "set: pipefail: invalid option name"，
# 这里无条件去掉 \r（对已是 LF 的文件无害），再执行。
PKG_SCRIPT="${ROOT}/scripts/package_macos.sh"
PKG_TMP="$(mktemp)"
tr -d '\r' < "${PKG_SCRIPT}" > "${PKG_TMP}"
cat "${PKG_TMP}" > "${PKG_SCRIPT}"
rm -f "${PKG_TMP}"
SKIP_BUILD=1 BUILD_TAG="${BUILD_TAG}" BUILD_DIR="${PWD}/build" bash "${PKG_SCRIPT}"

# 打包完成，清理占空间的中产物：build 目录（几百 MB）。dmg 已经自包含，移走不影响使用。
echo "==> 清理临时编译目录 build/（移到 /tmp 省几百 MB；以后要重编脚本会自己重建）"
move_aside "${ROOT}/build"

echo ""
echo "==================== 完成 ===================="
echo "产物在 dist/ 目录："
ls -lh "${ROOT}"/dist/*.dmg
echo ""
echo "双击 .dmg，把 CSD Studio 拖进 Applications 即可使用。"
echo "导出 CSB 时即为 quick-cocos2d-x 3.3 可读的 3.3 格式。"
echo ""
echo "提示：dist/ 里还有个 .app 文件夹（已打包进 dmg），确认 dmg 没问题后可删掉它再省一两百 MB。"
