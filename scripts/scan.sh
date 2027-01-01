#!/usr/bin/env bash
# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT
#
# Looks for security problems in this repository, with fixed tool versions, and fails when it finds one:
#
#   secrets   passwords and keys, in the files and in the whole git history (gitleaks)
#   packages  packages with a known weakness of high or critical severity (dotnet, npm, osv-scanner)
#   code      dangerous code (semgrep)
#
#   scripts/scan.sh              all of them, side by side
#   scripts/scan.sh secrets      one of them
#
# Needs git, Docker and uv, plus .NET and Node.js where the repository has such projects. Nothing of the source leaves
# this machine: only package names and versions are looked up. .gitleaks.toml holds the exceptions for secrets, and a
# "nosemgrep" comment excepts one line of code; each says why. The same script is used in every repository.
set -uo pipefail
cd "$(dirname "$0")/.." || exit 1

GITLEAKS=zricethezav/gitleaks:v8.30.1@sha256:c00b6bd0aeb3071cbcb79009cb16a60dd9e0a7c60e2be9ab65d25e6bc8abbb7f
OSV=ghcr.io/google/osv-scanner:v2.8.1@sha256:d643fe87a1690564aad3675d994a2b602b03ac8284f54ee832b2222d0c0c2612
SEMGREP=semgrep==1.190.0

files() { git ls-files -co --exclude-standard -- "$@" | while IFS= read -r f; do [ -f "$f" ] && printf '%s\n' "$f"; done; }
mounted() { docker run --rm -v "$PWD:/src:ro" -w /src "$@"; }

secrets() {
  local bad=0
  # Only what git knows or would add: an ignored .env is where secrets belong.
  local tree
  tree=$(mktemp -d)
  files | tr '\n' '\0' | xargs -0 tar -cf - | tar -xf - -C "$tree"
  docker run --rm -v "$tree:/src:ro" "$GITLEAKS" dir /src --no-banner --redact --verbose || bad=1
  rm -rf "$tree"
  if git rev-parse -q --verify HEAD >/dev/null; then
    mounted -e GIT_CONFIG_COUNT=1 -e GIT_CONFIG_KEY_0=safe.directory -e GIT_CONFIG_VALUE_0='*' \
      "$GITLEAKS" git /src --no-banner --redact --verbose || bad=1
  fi
  return $bad
}

packages() {
  local bad=0 list p out
  # Every project, so a package that comes with another one is seen too.
  list=$(files '*.csproj')
  if [ -n "$list" ]; then
    while IFS= read -r p; do
      out=$(dotnet restore "$p" -v quiet -p:NuGetAudit=false 2>&1 && dotnet list "$p" package --vulnerable --include-transitive 2>&1) \
        || { echo "$p: the packages could not be listed"; printf '%s\n' "$out" | tail -n 5; bad=1; continue; }
      if printf '%s' "$out" | grep -E '[[:space:]](High|Critical)[[:space:]]'; then
        echo "^ $p"
        bad=1
      fi
    done <<< "$list"
  fi
  while IFS= read -r p; do
    [ -z "$p" ] || (cd "$(dirname "$p")" && npm audit --package-lock-only --audit-level=high) || bad=1
  done <<< "$(files '*package-lock.json')"
  while IFS= read -r p; do
    [ -n "$p" ] || continue
    out=$(mounted "$OSV" scan source --format json --lockfile "/src/$p" 2>/dev/null)
    # 0 = nothing known, 1 = something known; anything else means that it was not checked.
    [ $? -le 1 ] || { echo "$p could not be checked"; bad=1; continue; }
    printf '%s' "$out" | python3 -c '
import json, sys
found = [(p["package"], g) for r in json.load(sys.stdin)["results"] for p in r["packages"] for g in p.get("groups", [])]
found = [(p, g) for p, g in found if float(g.get("max_severity") or 10) >= 7]
for p, g in found: print(p["name"], p["version"], g["max_severity"], " ".join(g["ids"]))
sys.exit(bool(found))' || { echo "^ $p"; bad=1; }
  done <<< "$(files '*uv.lock' '*requirements*.txt')"
  return $bad
}

# Without the rule for JWT tokens: it takes the licenses for some, and gitleaks looks for tokens.
code() {
  uvx -q --from "$SEMGREP" semgrep scan --metrics off --disable-version-check --error --quiet --severity ERROR --severity WARNING \
    --exclude-rule generic.secrets.security.detected-jwt-token.detected-jwt-token \
    --config p/default --config p/csharp --config p/typescript --config p/c --config p/dockerfile --config p/github-actions .
}

checks=("$@")
[ $# -gt 0 ] || checks=(secrets packages code)
logs=$(mktemp -d)
trap 'rm -rf "$logs"' EXIT
pids=()
for c in "${checks[@]}"; do
  case "$c" in secrets | packages | code) ;; *) echo "usage: scripts/scan.sh [secrets] [packages] [code]" >&2; exit 2 ;; esac
  "$c" > "$logs/$c" 2>&1 &
  pids+=($!)
done
failed=0
for i in "${!checks[@]}"; do
  if wait "${pids[$i]}"; then
    echo "scan: ${checks[$i]} ok"
  else
    cat "$logs/${checks[$i]}"
    echo "scan: ${checks[$i]} found problems" >&2
    failed=1
  fi
done
exit $failed
