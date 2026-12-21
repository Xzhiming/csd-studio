#!/usr/bin/env bash
# 用 sh 调用时自动切回 bash（pipefail 是 bash 专有选项，sh 不支持）
if [ -z "${BASH_VERSION:-}" ]; then exec bash "$0" "$@"; fi
# =============================================================================
# Mac 首次运行：从你的 fork 克隆源码并一键编译，之后同步只需 git pull
# 用法：把本脚本放到任意目录，终端执行 bash 在Mac上首次运行.sh
# =============================================================================
set -euo pipefail

FORK="https://github.com/Xzhiming/csd-studio.git"
BRANCH="feature/csb33-latest"
DIR="csd-studio"

if [ -d "$DIR/.git" ]; then
  echo "== $DIR 已是 git 仓库，跳过克隆，直接编译 =="
  cd "$DIR"
else
  echo "== 首次克隆你的 fork ($BRANCH 分支) =="
  git clone -b "$BRANCH" "$FORK" "$DIR"
  cd "$DIR"
fi

echo "== 编译 =="
bash 一键编译Mac版.sh

echo ""
echo "== 完成 =="
echo "以后同步原作者更新 + 拉取改造改动，只需："
echo "  cd $DIR && git pull origin $BRANCH && bash 一键编译Mac版.sh"
