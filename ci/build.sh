#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT/.ci-ws/_work/invsort-10.8.1-fresh"
bash build.sh --package
mkdir -p "$ROOT/release"
cp dist/*.levipack "$ROOT/release/"
