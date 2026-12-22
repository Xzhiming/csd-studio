#!/usr/bin/env bash
# =============================================================================
# 本地 Debug 开发循环：改完代码直接跑，不打包、不清理、不碰 git。
#
# 用法：
#   bash 本地Debug运行.sh                 # 增量编译 Debug 版并启动
#   bash 本地Debug运行.sh --build-only    # 只编译，不启动
#   QT_PREFIX="你的Qt路径" bash 本地Debug运行.sh   # Qt 没自动认到时手动指定
#   JOBS=4 bash 本地Debug运行.sh          # 临时改并行数（默认 8）
#   BUILD_TYPE=Release bash 本地Debug运行.sh      # 临时切 Release
#
# 为什么快：用独立的 build-debug/ 目录，第一次全量编译，之后只重编改动的文件。
#           目录一直保留（不清掉），所以第二次起一般几秒。
#           跟发布用的 build/ 目录、打包流程完全隔离，互不影响。
# =============================================================================

# 被 sh 调用时自动切回 bash（避免 pipefail 报错）
if [ -z "${BASH_VERSION:-}" ]; then exec bash "$0" "$@"; fi
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
cd "${ROOT}"

BUILD_DIR="build-debug"
JOBS="${JOBS:-8}"
BUILD_TYPE="${BUILD_TYPE:-Debug}"

# --build-only：只编译不启动；其余参数原样透传给程序
RUN_APP=1
if [ "${1:-}" = "--build-only" ]; then
  RUN_APP=0
  shift
fi

# ---------- 探测 Qt6（Debug 运行只需 lib/cmake/Qt6，不要求 macdeployqt）----------
qt6_usable() { [ -d "${1}/lib/cmake/Qt6" ]; }

QT_EXTERNAL="${QT_PREFIX:-}"
QT_PREFIX=""
if [ -n "${QT_EXTERNAL}" ]; then
  if ! qt6_usable "${QT_EXTERNAL}"; then
    echo "错误：指定的 QT_PREFIX 不可用（找不到 lib/cmake/Qt6）：${QT_EXTERNAL}" >&2
    exit 1
  fi
  QT_PREFIX="${QT_EXTERNAL}"
else
  QT_ROOT="${HOME}/Qt"
  for CAND in \
    "${QT_ROOT}"/*/macOS \
    "${QT_ROOT}"/*/clang_64 \
    "${QT_ROOT}"/*/macos_arm64 \
    "${QT_ROOT}"/*/macos \
    "${QT_ROOT}"/*/*/*
  do
    if qt6_usable "${CAND}"; then QT_PREFIX="${CAND}"; break; fi
  done
fi

if [ -z "${QT_PREFIX}" ]; then
  echo "错误：没找到 Qt6。" >&2
  echo "  请显式指定：QT_PREFIX=\"你的Qt路径\" bash 本地Debug运行.sh" >&2
  echo "  （路径下需有 lib/cmake/Qt6 目录，例如 ~/Qt/6.8.3/macos）" >&2
  exit 1
fi
echo "==> Qt6: ${QT_PREFIX}"

# ---------- 首次配置（之后靠 CMakeCache 跳过；源码/CMakeLists 变化 Ninja 会自动重配）----------
if [ ! -f "${BUILD_DIR}/CMakeCache.txt" ]; then
  echo "==> 首次配置 [${BUILD_TYPE}] 构建目录 ${BUILD_DIR}/ ..."
  cmake -S . -B "${BUILD_DIR}" -G Ninja \
    -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
    -DCMAKE_PREFIX_PATH="${QT_PREFIX}"
fi

# ---------- 增量编译主程序（只编 CSDStudio，不编测试）----------
echo "==> 增量编译 [${BUILD_TYPE}]（并行 ${JOBS}）..."
cmake --build "${BUILD_DIR}" --target CSDStudio --parallel "${JOBS}"

APP="${BUILD_DIR}/CSDStudio"
if [ ! -x "${APP}" ]; then
  echo "错误：编译完成但找不到可执行文件：${APP}" >&2
  exit 1
fi

if [ "${RUN_APP}" -eq 1 ]; then
  echo "==> 启动：${APP}"
  exec "${APP}" "$@"
else
  echo "==> 编译完成（--build-only，未启动）。可执行文件：${APP}"
fi
