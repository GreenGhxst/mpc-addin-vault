#!/bin/sh
# Build the HAKAI Vault addin for Gen2 (aarch64, MPC OS 3.x; glibc 2.39).
#   tools/build_aarch64.sh [package_dir]
# Writes <package_dir>/mpc_vault_addin.so, addin.manifest and vault.conf. Needs Docker with arm64
# emulation.
set -eu
OUT="${1:-build/package-aarch64}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
case "$OUT" in /*) ;; *) OUT="$ROOT/$OUT" ;; esac
mkdir -p "$OUT" "$ROOT/build"
docker run --rm --platform linux/arm64 -u "$(id -u):$(id -g)" -v "$ROOT":/w -w /w arm64v8/gcc:12-bookworm \
  gcc -O2 -Wall -Wextra -Wno-unused-parameter -fPIC -shared -fvisibility=hidden -std=gnu11 \
      src/vault.c -lpthread -lm -Wl,--no-undefined -o /w/build/package-out-aarch64.so
mv "$ROOT/build/package-out-aarch64.so" "$OUT/mpc_vault_addin.so"
cp "$ROOT/addin.manifest" "$OUT/addin.manifest"
cp "$ROOT/etc/vault.conf.example" "$OUT/vault.conf"
file -b "$OUT/mpc_vault_addin.so"
echo "highest glibc: $(readelf -V "$OUT/mpc_vault_addin.so" | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1) (device has 2.39)"
