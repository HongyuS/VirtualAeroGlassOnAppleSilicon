#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../../../.." && pwd)"
DXMT_SRC="$REPO_ROOT/Source/Build/GPU-src/dxmt"
OUT_DIR="$REPO_ROOT/Source/Build/Win7-Tests/host"
OUT_BIN="$OUT_DIR/npt_backend_test"

if [[ ! -f "$DXMT_SRC/include/native/directx/d3d11_4.h" ]]; then
  echo "ERROR: Missing native DirectX headers at $DXMT_SRC/include/native/directx" >&2
  exit 1
fi
if [[ ! -f "$DXMT_SRC/subprojects/directx-native/include/directx-native/dxn_version.h" ]]; then
  echo "ERROR: Missing directx-native headers at $DXMT_SRC/subprojects/directx-native/include" >&2
  exit 1
fi

mkdir -p "$OUT_DIR"

clang++ -arch arm64 -std=c++20 -O2 -Wall -Wextra \
  -Wno-unused-parameter -Wno-extern-c-compat -Wno-missing-field-initializers \
  -I"$DXMT_SRC/include/native/windows" \
  -I"$DXMT_SRC/include/native/directx" \
  -I"$DXMT_SRC/subprojects/directx-native/include" \
  -I"$SCRIPT_DIR" \
  "$SCRIPT_DIR/npt_backend_test.cpp" \
  -o "$OUT_BIN"

# Guard: verify pure arm64 and zero link-time dependency on dxmt or d3dmetal
if ! file "$OUT_BIN" | grep -q "arm64"; then
  echo "ERROR: $OUT_BIN is not arm64" >&2
  exit 1
fi
if otool -L "$OUT_BIN" | grep -qiE "dxmt|d3dmetal"; then
  echo "ERROR: $OUT_BIN must dlopen backends dynamically (found link-time dependency):" >&2
  otool -L "$OUT_BIN" >&2
  exit 1
fi

echo "Built $OUT_BIN ($(stat -f%z "$OUT_BIN") bytes, pure arm64, dynamic dlopen)"
