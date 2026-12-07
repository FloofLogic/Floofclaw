#!/usr/bin/env bash
# Zero-dependency C11 documentation indexer, verifier, and offline search wrapper.
#
# Usage:
#   bash scripts/docs-index.sh --write
#   bash scripts/docs-index.sh --check
#   bash scripts/docs-index.sh --search "query text" [--limit N] [--show] [--json]
#   bash scripts/docs-index.sh --toc <relative-path>
#   bash scripts/docs-index.sh --section <path>#<id> [...]
set -euo pipefail

script_dir="$(cd "$(dirname "$0")" && pwd -P)"
repo_root="$(cd "$script_dir/.." && pwd -P)"
src="$repo_root/tools/docs_index.c"
bin="$repo_root/bin/fclaw_docs_index"

if [ ! -x "$bin" ] || [ "$src" -nt "$bin" ]; then
  mkdir -p "$repo_root/bin"
  "${CC:-cc}" -std=c11 -Wall -Wextra -Wpedantic -O2 "$src" -lm -o "$bin"
fi

if [ "${1:-}" = "--root" ]; then
  exec "$bin" "$@"
fi
exec "$bin" --root "$repo_root" "$@"
