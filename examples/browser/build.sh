#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"

cd "$REPO_ROOT"

if [ ! -f quickjs-ng/quickjs.c ]; then
  git submodule update --init --recursive
fi

if ! make check-wasi-sdk >/dev/null 2>&1; then
  make setup
fi

pnpm run build
