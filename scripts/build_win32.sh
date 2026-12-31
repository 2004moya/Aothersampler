#!/usr/bin/env bash
# Cross-compile Aothersamplerr as a self-contained 32-bit Windows UTAU resampler.
# Requirements: mingw-w64 (i686-w64-mingw32-gcc/ar/strip) and the third-party
# sources fetched by scripts/bootstrap_deps.sh (run automatically if missing).
# Usage: scripts/build_win32.sh
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
EXT=${EXT:-$ROOT/external}
BUILD=${BUILD:-$ROOT/build/win32}
DEPS=${DEPS:-$ROOT/deps-win32}
FP=${FP_TYPE:-float}

CC=${CC:-i686-w64-mingw32-gcc}
AR=${AR:-i686-w64-mingw32-ar}
STRIP=${STRIP:-i686-w64-mingw32-strip}

if [ ! -d "$EXT/ciglet" ] || [ ! -d "$EXT/libllsm2" ] || \
   [ ! -d "$EXT/libpyin" ] || [ ! -d "$EXT/libgvps" ]; then
  echo "[win32] third-party sources missing, running bootstrap_deps.sh"
  "$ROOT/scripts/bootstrap_deps.sh"
fi

rm -rf "$BUILD" "$DEPS"
mkdir -p "$BUILD/obj" "$DEPS/include/ciglet" "$DEPS/include/libgvps" \
         "$DEPS/include/libpyin" "$DEPS/include/libllsm2" \
         "$DEPS/include/libihnm" "$DEPS/lib"

cp "$EXT/ciglet/ciglet.h" "$DEPS/include/ciglet/"
cp -r "$EXT/ciglet/external" "$DEPS/include/ciglet/"
cp "$EXT/libgvps/gvps.h" "$DEPS/include/libgvps/"
cp "$EXT/libpyin/pyin.h" "$DEPS/include/libpyin/"
cp "$EXT/libllsm2/"*.h "$DEPS/include/libllsm2/"
printf '#ifndef STUB_IHNM_H\n#define STUB_IHNM_H\n#endif\n' > "$DEPS/include/libihnm/ihnm.h"

# SSE2 + explicit SSE floating point avoids x87 extended-precision rounding in
# libllsm2's order-5 Chebyshev noise filter, which can diverge on 32-bit x86.
CFLAGS="-O3 -fopenmp -msse2 -mfpmath=sse -mstackrealign -std=c99 -DFP_TYPE=$FP"
INCLUDES="-I$DEPS/include -I$DEPS/include/libllsm2"

echo "[win32] ciglet"
$CC $CFLAGS $INCLUDES -I"$EXT/ciglet/external" -c "$EXT/ciglet/ciglet.c" -o "$BUILD/obj/ciglet.o"
$CC $CFLAGS $INCLUDES -I"$EXT/ciglet/external" -c "$EXT/ciglet/external/fftsg_h.c" -o "$BUILD/obj/fftsg.o"
$CC $CFLAGS $INCLUDES -I"$EXT/ciglet/external" -c "$EXT/ciglet/external/fast_median.c" -o "$BUILD/obj/fastmedian.o"
$AR rcs "$DEPS/lib/libciglet.a" "$BUILD/obj/ciglet.o" "$BUILD/obj/fftsg.o" "$BUILD/obj/fastmedian.o"

echo "[win32] libgvps"
for f in gvps_sampled.c gvps_obsrv.c gvps_full.c gvps_variable.c; do
  $CC $CFLAGS $INCLUDES -c "$EXT/libgvps/$f" -o "$BUILD/obj/$f.o"
done
$AR rcs "$DEPS/lib/libgvps.a" "$BUILD/obj/gvps_sampled.c.o" \
  "$BUILD/obj/gvps_obsrv.c.o" "$BUILD/obj/gvps_full.c.o" \
  "$BUILD/obj/gvps_variable.c.o"

echo "[win32] libpyin"
for f in math-funcs.c yin.c pyin.c; do
  $CC $CFLAGS $INCLUDES -c "$EXT/libpyin/$f" -o "$BUILD/obj/$f.o"
done
$AR rcs "$DEPS/lib/libpyin.a" "$BUILD/obj/math-funcs.c.o" \
  "$BUILD/obj/yin.c.o" "$BUILD/obj/pyin.c.o"

echo "[win32] libllsm2"
for f in container.c frame.c dsputils.c llsmutils.c layer0.c layer1.c coder.c llsmrt.c; do
  $CC $CFLAGS $INCLUDES -c "$EXT/libllsm2/$f" -o "$BUILD/obj/llsm_$f.o"
done
$AR rcs "$DEPS/lib/libllsm2.a" "$BUILD/obj"/llsm_*.o

echo "[win32] Aothersamplerr"
for f in main.c wavio.c utau.c llsm_render.c; do
  $CC $CFLAGS $INCLUDES -I"$ROOT/src" -c "$ROOT/src/$f" -o "$BUILD/obj/app_$f.o"
done
# -municode starts at wmain() so Unicode (e.g. Japanese) paths survive.
$CC -O3 -fopenmp -msse2 -mstackrealign -municode -static -o "$ROOT/resampler.exe" \
  "$BUILD/obj"/app_*.o "$DEPS/lib/libllsm2.a" "$DEPS/lib/libpyin.a" \
  "$DEPS/lib/libgvps.a" "$DEPS/lib/libciglet.a" -lm
$STRIP "$ROOT/resampler.exe"
echo "[win32] done -> $ROOT/resampler.exe"
