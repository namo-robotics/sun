#!/usr/bin/env bash
# Check first-party sources for unused includes and using declarations.
# Example: scripts/clang-tidy.sh src/driver/
# Additional arguments are passed to run-clang-tidy-20.
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.."

if ! command -v clang-tidy-20 >/dev/null || ! command -v run-clang-tidy-20 >/dev/null; then
  echo "Install clang-tidy-20 to run this script." >&2
  exit 1
fi

jobs=$(($(nproc) / 2))
(( jobs > 0 )) || jobs=1
root_pattern="$(python3 -c 'import os, re; print(re.escape(os.getcwd()))')"
mkdir -p tmp
export TMPDIR="$PWD/tmp"

exec run-clang-tidy-20 \
  -clang-tidy-binary clang-tidy-20 \
  -p build -j "$jobs" \
  -checks='-*,misc-include-cleaner,misc-unused-using-decls' \
  -source-filter="^$root_pattern/(src|tests|scripts)/" \
  -header-filter="^$root_pattern/(include|src|tests)/" \
  "$@"
