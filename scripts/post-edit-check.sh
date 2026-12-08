#!/usr/bin/env bash
set -euo pipefail

# 用法:
#   post-edit-check.sh <file>          编辑后自动格式化 + 静态快检（OMP/编辑器/手动）
#   post-edit-check.sh --check <file>  仅检查不改文件（用于 git pre-commit）
#   echo '{"tool_input":{"file_path":"..."}}' | post-edit-check.sh  （Claude Code Hook）

CHECK_ONLY=0
if [[ "${1:-}" == "--check" ]]; then
  CHECK_ONLY=1
  shift
fi

FILE="${1:-}"
if [[ -z "$FILE" ]] && ! [[ -t 0 ]]; then
  FILE="$(jq -r '.tool_input.file_path // empty' 2>/dev/null || true)"
fi
[[ -n "$FILE" && -f "$FILE" ]] || exit 0

find_node_bin() {
  local bin="$1"
  if [[ -x "./node_modules/.bin/$bin" ]]; then
    printf '%s\n' "./node_modules/.bin/$bin"
  elif command -v "$bin" >/dev/null 2>&1; then
    command -v "$bin"
  fi
}

case "$FILE" in
  *.go)
    if command -v gofmt >/dev/null 2>&1; then
      if [[ "$CHECK_ONLY" -eq 1 ]]; then
        unformatted="$(gofmt -l "$FILE")"
        if [[ -n "$unformatted" ]]; then
          echo "gofmt required: $unformatted" >&2
          exit 1
        fi
      else
        gofmt -w "$FILE"
      fi
    fi
    pkg_dir="$(dirname "$FILE")"
    [[ "$pkg_dir" == /* || "$pkg_dir" == .* ]] || pkg_dir="./$pkg_dir"
    go vet "$pkg_dir"
    ;;
  *.c|*.cc|*.cpp|*.cxx|*.h|*.hpp)
    if command -v clang-format >/dev/null 2>&1; then
      if [[ "$CHECK_ONLY" -eq 1 ]]; then
        clang-format --dry-run --Werror "$FILE"
      else
        clang-format -i "$FILE"
      fi
    fi
    for cc_dir in build-asan build out out/Default; do
      if [[ -f "$cc_dir/compile_commands.json" ]] && command -v clang-tidy >/dev/null 2>&1; then
        clang-tidy -p "$cc_dir" --quiet "$FILE"
        break
      fi
    done
    ;;
  *.rs)
    if command -v rustfmt >/dev/null 2>&1; then
      if [[ "$CHECK_ONLY" -eq 1 ]]; then
        rustfmt --check "$FILE"
      else
        rustfmt "$FILE"
      fi
    fi
    ;;
  *.py)
    if command -v ruff >/dev/null 2>&1; then
      if [[ "$CHECK_ONLY" -eq 1 ]]; then
        ruff format --check "$FILE"
      else
        ruff format "$FILE"
      fi
      ruff check "$FILE"
    fi
    ;;
  *.ts|*.tsx|*.js|*.jsx|*.mjs|*.cjs|*.vue|*.svelte|*.css|*.scss)
    BIOME="$(find_node_bin biome || true)"
    PRETTIER="$(find_node_bin prettier || true)"
    ESLINT="$(find_node_bin eslint || true)"
    if [[ -n "$BIOME" ]] && [[ -f biome.json || -f biome.jsonc || ( -z "$ESLINT" && -z "$PRETTIER" ) ]]; then
      if [[ "$CHECK_ONLY" -eq 1 ]]; then
        "$BIOME" check "$FILE"
      else
        "$BIOME" check --write "$FILE"
      fi
    else
      if [[ -n "$PRETTIER" ]]; then
        if [[ "$CHECK_ONLY" -eq 1 ]]; then
          "$PRETTIER" --check "$FILE"
        else
          "$PRETTIER" --write "$FILE"
        fi
      fi
      case "$FILE" in
        *.ts|*.tsx|*.js|*.jsx|*.mjs|*.cjs|*.vue|*.svelte)
          if [[ -n "$ESLINT" ]]; then
            "$ESLINT" "$FILE"
          fi
          ;;
      esac
    fi
    ;;
esac
