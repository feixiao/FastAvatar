#!/usr/bin/env bash
set -euo pipefail

# 用法:
#   verify-changed.sh           检查工作区所有未提交改动（供任意 Agent/手动调用）
#   verify-changed.sh --staged  仅检查暂存区改动（供 .githooks/pre-commit 调用）

if [[ "${1:-}" == "--staged" ]]; then
  CHANGED="$(git diff --cached --name-only --diff-filter=ACMR)"
else
  CHANGED="$(git diff --name-only HEAD; git ls-files --others --exclude-standard)"
fi
[[ -n "$CHANGED" ]] || { echo "No changed files."; exit 0; }

find_node_bin() {
  local bin="$1"
  if [[ -x "./node_modules/.bin/$bin" ]]; then
    printf '%s\n' "./node_modules/.bin/$bin"
  elif command -v "$bin" >/dev/null 2>&1; then
    command -v "$bin"
  fi
}

# 1. Go：受影响包的 race 单测 + golangci-lint
GO_PKGS="$(printf '%s\n' "$CHANGED" | awk '/\.go$/ {if (index($0, "/") == 0) print "."; else {sub(/\/[^\/]+$/, ""); print "./" $0}}' | sort -u)"
if [[ -n "$GO_PKGS" && -f go.mod ]]; then
  echo "==> go test -race on changed packages"
  # shellcheck disable=SC2086
  go test -race -count=1 $GO_PKGS
  if command -v golangci-lint >/dev/null 2>&1; then
    echo "==> golangci-lint on changed packages"
    # shellcheck disable=SC2086
    golangci-lint run $GO_PKGS
  fi
fi

# 2. C/C++：增量构建并跑测试（支持 CMake ASan/TSan 与 GN+Ninja）
CPP_FILES="$(printf '%s\n' "$CHANGED" | grep -E '\.(c|cc|cpp|cxx|h|hpp)$' || true)"
if [[ -n "$CPP_FILES" ]]; then
  for san_dir in build-asan build-tsan; do
    if [[ -d "$san_dir" ]]; then
      echo "==> cmake incremental build + ctest ($san_dir)"
      cmake --build "$san_dir" -j
      ctest --test-dir "$san_dir" --output-on-failure
    fi
  done
  for gn_dir in out/asan out/tsan out/Default; do
    if [[ -f "$gn_dir/build.ninja" ]] && command -v ninja >/dev/null 2>&1; then
      echo "==> ninja incremental build ($gn_dir)"
      ninja -C "$gn_dir"
    fi
  done
fi

# 3. Rust：clippy + cargo test
RS_FILES="$(printf '%s\n' "$CHANGED" | grep -E '\.rs$' || true)"
if [[ -n "$RS_FILES" && -f Cargo.toml ]]; then
  if cargo clippy --version >/dev/null 2>&1; then
    echo "==> cargo clippy"
    cargo clippy --all-targets -- -D warnings
  fi
  echo "==> cargo test"
  cargo test
fi

# 4. Python：ruff + 类型检查 (pyright/mypy) + 优先定向 pytest
PY_ARR=()
while IFS= read -r f; do
  [[ -n "$f" && -f "$f" ]] && PY_ARR+=("$f")
done < <(printf '%s\n' "$CHANGED" | grep -E '\.py$' | sort -u || true)

if [[ "${#PY_ARR[@]}" -gt 0 ]]; then
  if command -v ruff >/dev/null 2>&1; then
    echo "==> ruff check on changed files"
    ruff check "${PY_ARR[@]}"
  fi
  if command -v pyright >/dev/null 2>&1; then
    echo "==> pyright on changed files"
    pyright "${PY_ARR[@]}"
  elif command -v mypy >/dev/null 2>&1; then
    echo "==> mypy on changed files"
    mypy "${PY_ARR[@]}"
  fi
  if command -v pytest >/dev/null 2>&1 && [[ -d tests || -f pyproject.toml || -f pytest.ini || -f setup.cfg ]]; then
    PY_TESTS=()
    for f in "${PY_ARR[@]}"; do
      base="$(basename "$f")"
      case "$base" in
        test_*.py|*_test.py)
          PY_TESTS+=("$f")
          ;;
        *)
          stem="${base%.py}"
          if [[ -f "tests/test_${stem}.py" ]]; then
            PY_TESTS+=("tests/test_${stem}.py")
          fi
          ;;
      esac
    done
    if [[ "${#PY_TESTS[@]}" -gt 0 ]]; then
      echo "==> pytest (targeted changed tests)"
      pytest -q "${PY_TESTS[@]}"
    else
      echo "==> pytest"
      pytest -q
    fi
  fi
fi

# 5. 前端 (TS/JS/React/Vue/Svelte/CSS)：类型检查 + lint + 关联单测
FE_ARR=()
FE_CODE_ARR=()
while IFS= read -r f; do
  if [[ -n "$f" && -f "$f" ]]; then
    FE_ARR+=("$f")
    case "$f" in
      *.ts|*.tsx|*.js|*.jsx|*.mjs|*.cjs|*.vue|*.svelte)
        FE_CODE_ARR+=("$f")
        ;;
    esac
  fi
done < <(printf '%s\n' "$CHANGED" | grep -E '\.(ts|tsx|js|jsx|mjs|cjs|vue|svelte|css|scss)$' | sort -u || true)

if [[ "${#FE_ARR[@]}" -gt 0 && -f package.json ]]; then
  if [[ -f tsconfig.json ]]; then
    VUE_TSC="$(find_node_bin vue-tsc || true)"
    TSC="$(find_node_bin tsc || true)"
    if [[ -n "$VUE_TSC" ]]; then
      echo "==> vue-tsc --noEmit"
      "$VUE_TSC" --noEmit
    elif [[ -n "$TSC" ]]; then
      echo "==> tsc --noEmit"
      "$TSC" --noEmit
    fi
  fi

  BIOME="$(find_node_bin biome || true)"
  ESLINT="$(find_node_bin eslint || true)"
  if [[ -n "$BIOME" ]] && [[ -f biome.json || -f biome.jsonc || -z "$ESLINT" ]]; then
    echo "==> biome check on changed files"
    "$BIOME" check "${FE_ARR[@]}"
  elif [[ -n "$ESLINT" && "${#FE_CODE_ARR[@]}" -gt 0 ]]; then
    echo "==> eslint on changed files"
    "$ESLINT" "${FE_CODE_ARR[@]}"
  fi

  if [[ "${#FE_CODE_ARR[@]}" -gt 0 ]]; then
    VITEST="$(find_node_bin vitest || true)"
    JEST="$(find_node_bin jest || true)"
    if [[ -n "$VITEST" ]]; then
      echo "==> vitest run --related"
      "$VITEST" run --related "${FE_CODE_ARR[@]}" --passWithNoTests
    elif [[ -n "$JEST" ]]; then
      echo "==> jest --findRelatedTests"
      "$JEST" --findRelatedTests "${FE_CODE_ARR[@]}" --passWithNoTests
    fi
  fi
fi
