#!/bin/sh
# Build the HAKAI Vault addin for Gen1 (armhf, glibc 2.31 so it loads on MPC OS 2.x and 3.x).
#   tools/build_armv7.sh [package_dir]
# Writes <package_dir>/mpc_vault_addin.so, addin.manifest and vault.conf (the settings file the
# installer puts in only when the addin folder has none). Needs Docker with arm/v7 emulation.
set -eu
OUT="${1:-build/package}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
case "$OUT" in /*) ;; *) OUT="$ROOT/$OUT" ;; esac
mkdir -p "$OUT" "$ROOT/build"
docker run --rm --platform linux/arm/v7 -u "$(id -u):$(id -g)" -v "$ROOT":/w -w /w arm32v7/gcc:11-bullseye \
  gcc -O2 -Wall -Wextra -Wno-unused-parameter -fPIC -shared -fvisibility=hidden -std=gnu11 \
      src/vault.c -lpthread -lm -Wl,--no-undefined -o /w/build/package-out.so
mv "$ROOT/build/package-out.so" "$OUT/mpc_vault_addin.so"
cp "$ROOT/addin.manifest" "$OUT/addin.manifest"
cp "$ROOT/etc/vault.conf.example" "$OUT/vault.conf"
file -b "$OUT/mpc_vault_addin.so"
echo "highest glibc: $(readelf -V "$OUT/mpc_vault_addin.so" | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1) (device has 2.39)"
