#!/usr/bin/env bash
set -euo pipefail

# 将 solo-starter 拷贝到目标仓库根目录后，执行一次完成权限、软链与 git hook 启用
ROOT="$(git rev-parse --show-toplevel 2>/dev/null || pwd)"
cd "$ROOT"

chmod +x scripts/post-edit-check.sh scripts/verify-changed.sh .githooks/pre-commit

mkdir -p .claude
if [[ ! -e .claude/skills ]]; then
  ln -s ../.agents/skills .claude/skills
fi

if git rev-parse --git-dir >/dev/null 2>&1; then
  git config core.hooksPath .githooks
  echo "Enabled git hooksPath=.githooks and .claude/skills -> ../.agents/skills"
else
  echo "Initialized scripts and symlink (not a git repo; skipped core.hooksPath)"
fi
