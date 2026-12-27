#!/usr/bin/env bash
# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT
#
# Checks the format and common mistakes of every source file, with fixed tool versions:
#
#   scripts/lint.sh          report problems, change nothing
#   scripts/lint.sh --fix    fix what the tools can fix, then report the rest
#
# C and C++: clang-format. C#: dotnet format. TypeScript, JavaScript, HTML and CSS: prettier. Python: ruff.
# Shell: shellcheck. Workflows: actionlint. Needs uv, plus .NET and Node.js where the repository has such files.
# Vendored and generated files are left alone.
set -uo pipefail
cd "$(dirname "$0")/.." || exit 1

CLANG_FORMAT=clang-format==21.1.8
RUFF=ruff==0.17.8
SHELLCHECK=shellcheck-py==0.12.0.1
ACTIONLINT=actionlint-py==1.7.12.25
PRETTIER=prettier@3.10.1

fix=0
case "${1:-}" in
  "") ;;
  --fix) fix=1 ;;
  *) echo "usage: scripts/lint.sh [--fix]" >&2; exit 2 ;;
esac

skip='(^|/)(third_party|vendor|generated|Migrations|node_modules|testdata)/|\.generated\.'
failed=0

# The repository's files of these patterns that exist, tracked or new, one per line.
files() {
  git ls-files -co --exclude-standard -- "$@" | grep -vE "$skip" | sort -u | while IFS= read -r f; do
    [ -f "$f" ] && printf '%s\n' "$f"
  done
}

# run <name> <files> <command...>: runs the command on the files.
run() {
  local name="$1" list="$2"
  shift 2
  if ! printf '%s\n' "$list" | tr '\n' '\0' | xargs -0 "$@"; then
    echo "lint: $name found problems" >&2
    failed=1
  fi
}

need() {
  command -v "$1" >/dev/null 2>&1 || { echo "lint: $1 is needed; install it first" >&2; exit 1; }
}
need uv

cpp="$(files '*.c' '*.cc' '*.cpp' '*.h' '*.hpp')"
if [ -n "$cpp" ]; then
  if [ $fix = 1 ]; then
    run clang-format "$cpp" uvx -q --from "$CLANG_FORMAT" clang-format -i --style=file
  else
    run clang-format "$cpp" uvx -q --from "$CLANG_FORMAT" clang-format --dry-run --Werror --style=file
  fi
fi

cs="$(files '*.cs')"
if [ -n "$cs" ]; then
  need dotnet
  if [ $fix = 1 ]; then
    run "dotnet format" "$cs" dotnet format whitespace . --folder --include
  else
    run "dotnet format" "$cs" dotnet format whitespace . --folder --verify-no-changes --include
  fi
fi

web="$(files '*.ts' '*.js' '*.mjs' '*.html' '*.css' '*.scss')"
if [ -n "$web" ]; then
  need npx
  if [ $fix = 1 ]; then
    run prettier "$web" npx --yes "$PRETTIER" --log-level warn --write
  else
    run prettier "$web" npx --yes "$PRETTIER" --log-level warn --check
  fi
fi

py="$(files '*.py')"
if [ -n "$py" ]; then
  if [ $fix = 1 ]; then
    run "ruff check" "$py" uvx -q "$RUFF" check -q --fix
    run "ruff format" "$py" uvx -q "$RUFF" format -q
  else
    run "ruff check" "$py" uvx -q "$RUFF" check -q
    run "ruff format" "$py" uvx -q "$RUFF" format -q --check
  fi
fi

# Only warnings and errors count, not style notes. -x also reads the scripts a script includes.
export SHELLCHECK_OPTS="-x -S warning"
sh="$(files '*.sh' '.githooks/*')"
if [ -n "$sh" ]; then
  run shellcheck "$sh" uvx -q --from "$SHELLCHECK" shellcheck
fi

workflows="$(files '.github/workflows/*.yml')"
if [ -n "$workflows" ]; then
  # actionlint checks the scripts inside workflows with the shellcheck it finds.
  run actionlint "$workflows" uvx -q --from "$ACTIONLINT" --with "$SHELLCHECK" actionlint
fi

if [ $failed = 1 ]; then
  [ $fix = 1 ] || echo "lint: run scripts/lint.sh --fix, then fix by hand what it still reports" >&2
  exit 1
fi
echo "lint: ok"
