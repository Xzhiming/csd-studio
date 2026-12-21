#!/usr/bin/env bash
# 用 sh 调用时自动切回 bash（pipefail 是 bash 专有选项，sh 不支持）
if [ -z "${BASH_VERSION:-}" ]; then exec bash "$0" "$@"; fi
# 同步原作者(upstream)更新到自己的 fork
#
# 分支分工：
#   main                 只做原作者同步，保持干净
#   feature/csb33-latest 你的改造分支，单独跟进
#
# 用法：
#   bash scripts/sync-upstream.sh                 # 只同步 main（推荐日常用）
#   bash scripts/sync-upstream.sh --with-feature  # 同时把 main 更新合并到改造分支
#
set -euo pipefail

FEATURE_BRANCH="feature/csb33-latest"
SYNC_FEATURE=0
[ "${1:-}" = "--with-feature" ] && SYNC_FEATURE=1

# 定位到仓库根目录，脚本可在任意目录调用
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
echo "== 仓库: $ROOT =="

# 前置检查：remote 是否齐全
for r in origin fork; do
  git remote get-url "$r" >/dev/null 2>&1 || {
    echo "错误: 缺少 remote '$r'。请先执行:"
    echo "  git remote add origin https://github.com/williezou/csd-studio.git"
    echo "  git remote add fork   https://github.com/Xzhiming/csd-studio.git"
    exit 1
  }
done

# 前置检查：工作区不能有未提交的 tracked 改动（未跟踪的 build 目录不影响）
if ! git diff --quiet || ! git diff --cached --quiet; then
  echo "错误: 工作区有未提交的改动，请先提交或 stash 再同步。"
  exit 1
fi

echo "== 1/4 拉取原作者更新并快进 main =="
git checkout main
git fetch origin
# --ff-only 保证线性历史；若 fork/main 分叉会在此停下，不会误覆盖
git merge --ff-only origin/main

echo "== 2/4 推送 fork/main =="
git push fork main:main

if [ "$SYNC_FEATURE" -eq 1 ]; then
  echo "== 3/4 把 main 更新合并到改造分支 $FEATURE_BRANCH =="
  git checkout "$FEATURE_BRANCH"
  git merge --no-ff main -m "同步原作者更新到改造分支"
  echo "== 4/4 推送 fork/$FEATURE_BRANCH =="
  git push fork "$FEATURE_BRANCH:$FEATURE_BRANCH"
else
  echo "== 跳过改造分支同步（需要时加参数: --with-feature）=="
fi

echo "== 完成 =="
git log --oneline -3
