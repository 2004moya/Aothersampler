#!/usr/bin/env bash
# Clone and build libllsm2 + dependencies into ./external (sources) and ./deps (prefix).
# Usage: scripts/bootstrap_deps.sh
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
EXT=${EXT:-$ROOT/external}
DEPS=${DEPS:-$ROOT/deps}
FP=${FP_TYPE:-float}

mkdir -p "$EXT" "$DEPS/include/ciglet" "$DEPS/include/libgvps" "$DEPS/include/libpyin" \
         "$DEPS/include/libihnm" "$DEPS/include/libllsm2" "$DEPS/lib"

clone() {
  local name=$1 url=$2
  if [ ! -d "$EXT/$name" ]; then
    echo "[deps] cloning $name"
    git clone --depth 1 "$url" "$EXT/$name"
  else
    echo "[deps] using existing $EXT/$name"
  fi
}

clone ciglet   https://github.com/Sleepwalking/ciglet.git
clone libgvps  https://github.com/Sleepwalking/libgvps.git
clone libpyin  https://github.com/Sleepwalking/libpyin.git
clone libllsm2 https://github.com/Dreamtonics/libllsm2.git

echo "[deps] building ciglet"
make -C "$EXT/ciglet" clean >/dev/null 2>&1 || true
make -C "$EXT/ciglet" CONFIG=Release FP_TYPE=$FP libciglet.a
cp "$EXT/ciglet/ciglet.h" "$DEPS/include/ciglet/"
rm -rf "$DEPS/include/ciglet/external"
cp -r "$EXT/ciglet/external" "$DEPS/include/ciglet/external"
cp "$EXT/ciglet/libciglet.a" "$DEPS/lib/"

echo "[deps] building libgvps"
make -C "$EXT/libgvps" clean >/dev/null 2>&1 || true
make -C "$EXT/libgvps" FP_TYPE=$FP CONFIG=Release
cp "$EXT/libgvps/gvps.h" "$DEPS/include/libgvps/"
cp "$EXT/libgvps/build/libgvps.a" "$DEPS/lib/"

echo "[deps] building libpyin"
make -C "$EXT/libpyin" clean >/dev/null 2>&1 || true
make -C "$EXT/libpyin" FP_TYPE=$FP CONFIG=Release GVPS_PREFIX="$DEPS"
cp "$EXT/libpyin/pyin.h" "$DEPS/include/libpyin/"
cp "$EXT/libpyin/build/libpyin.a" "$DEPS/lib/"

# libllsm2's layer0.c includes <libihnm/ihnm.h> but uses no symbols from it.
cat > "$DEPS/include/libihnm/ihnm.h" <<'EOF'
#ifndef STUB_IHNM_H
#define STUB_IHNM_H
#endif
EOF

echo "[deps] building libllsm2"
make -C "$EXT/libllsm2" clean >/dev/null 2>&1 || true
make -C "$EXT/libllsm2" CONFIG=Release FP_TYPE=$FP \
  CIGLET_PREFIX="$DEPS" GVPS_PREFIX="$DEPS" PYIN_PREFIX="$DEPS" \
  NEBULA_PREFIX="$DEPS" IHNM_PREFIX="$DEPS"
cp "$EXT/libllsm2"/*.h "$DEPS/include/libllsm2/"
cp "$EXT/libllsm2/build/libllsm2.a" "$DEPS/lib/"

echo "[deps] done -> $DEPS"
