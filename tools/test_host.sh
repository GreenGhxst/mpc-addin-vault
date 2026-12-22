#!/bin/sh
# Offline host test of the vault addin (x86 gcc, no device needed).
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$ROOT/build"
gcc -O2 -Wall -Wextra -Wno-unused-parameter -std=gnu11 -o "$ROOT/build/test_vault" \
  "$ROOT/tests/test_vault.c" -lpthread -lm
"$ROOT/build/test_vault"
