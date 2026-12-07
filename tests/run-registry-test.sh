#!/usr/bin/env bash
# Build + run the station registry test (tests/registry_test.cpp, #118): local Booth station listed,
# dedup with a network copy, removed on stop, older radio_module, bad signature refused, network rules.
# Compiles station_registry.cpp + station_identity.cpp against Qt Core + secp256k1; no Basecamp load.
#
# Qt Core: nix qtbase from the store (override with QT_ROOT). secp256k1: pkg-config, or SECP_ROOT.
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
cd "$HERE"

pick() { for d in $(find /nix/store -maxdepth 1 -type d -name "$1" 2>/dev/null | sort); do if [ -e "$d/$2" ]; then echo "$d"; fi; done | tail -1; }
QT_ROOT="${QT_ROOT:-$(pick '*-qtbase-6.*' lib/libQt6Core.so)}"
QT_INC="${QT_INC:-$QT_ROOT/include}"
[ -d "$QT_INC/QtCore" ] || QT_INC="$(find /nix/store -maxdepth 1 -type d -name "$(basename "$QT_ROOT")-dev" | head -1)/include"
if [ ! -d "$QT_INC/QtCore" ]; then
  echo "ERROR: Qt6 Core headers not found. Set QT_ROOT (and QT_INC) to a qtbase prefix." >&2
  exit 2
fi
SECP_ROOT="${SECP_ROOT:-$(pick '*-secp256k1-0.*' include/secp256k1.h)}"

OUT="${TMPDIR:-/tmp}/receiver-registry-test.$$"
g++ -std=c++17 -fPIC \
  -isystem "$QT_INC" -isystem "$QT_INC/QtCore" -I "$SECP_ROOT/include" \
  tests/registry_test.cpp src/station_registry.cpp src/station_identity.cpp \
  -L "$QT_ROOT/lib" -lQt6Core -L "$SECP_ROOT/lib" -lsecp256k1 \
  -Wl,-rpath,"$QT_ROOT/lib:$SECP_ROOT/lib" \
  -o "$OUT"
echo "Built. Running..."
"$OUT"; rc=$?
rm -f "$OUT"
exit $rc
