#!/usr/bin/env bash
# Cross-compile Aotherssample as an ARM aarch64 shared object (Aothersamplerr.so)
# for hosts that dlopen() a resampler library instead of spawning an exe.
#
# TWO toolchain variants:
#  - Desktop Linux hosts (glibc): CC=aarch64-linux-gnu-gcc (default).  Produces
#    NEEDED libc.so.6 etc.  NOT loadable on Android (bionic has no libm.so.6
#    and no GLIBC versioned symbols) -- dlopen fails with "(null)".
#  - Android hosts (bionic / OpenUtau mobile): use NDK clang, e.g.
#      PATH=<ndk>/toolchains/llvm/prebuilt/linux-x86_64/bin:$PATH \
#      CC=aarch64-linux-android21-clang AR=llvm-ar STRIP=llvm-strip \
#      bash scripts/build_so_aarch64.sh
#    Produces NEEDED libm.so/libdl.so/libc.so (bionic), zero GLIBC versioned
#    symbols, SONAME Aothersamplerr.so -- dlopen-able by Android hosts.
# Exported entry points (argv-style, all tail-calling main()):
#   aothe_main / aothe_render / resample / utau_resample
# Requirements: gcc-aarch64-linux-gnu and scripts/bootstrap_deps.sh sources.
# Usage: scripts/build_so_aarch64.sh
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
EXT=${EXT:-$ROOT/external}
BUILD=${BUILD:-$ROOT/build/aarch64}
DEPS=${DEPS:-$ROOT/deps-aarch64}
FP=${FP_TYPE:-float}

CC=${CC:-aarch64-linux-gnu-gcc}
AR=${AR:-aarch64-linux-gnu-ar}
STRIP=${STRIP:-aarch64-linux-gnu-strip}

if [ ! -d "$EXT/ciglet" ] || [ ! -d "$EXT/libllsm2" ] || \
   [ ! -d "$EXT/libpyin" ] || [ ! -d "$EXT/libgvps" ]; then
  echo "[aarch64] third-party sources missing, running bootstrap_deps.sh"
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

# No -fopenmp: only #pragma omp is used, and a non-PIC static libgomp
# cannot be linked into a .so. Single-threaded but dependency-free.
CFLAGS="-O3 -std=c99 -fPIC -DFP_TYPE=$FP -Wno-unknown-pragmas"
INCLUDES="-I$DEPS/include -I$DEPS/include/libllsm2"

echo "[aarch64] ciglet"
$CC $CFLAGS $INCLUDES -I"$EXT/ciglet/external" -c "$EXT/ciglet/ciglet.c" -o "$BUILD/obj/ciglet.o"
$CC $CFLAGS $INCLUDES -I"$EXT/ciglet/external" -c "$EXT/ciglet/external/fftsg_h.c" -o "$BUILD/obj/fftsg.o"
$CC $CFLAGS $INCLUDES -I"$EXT/ciglet/external" -c "$EXT/ciglet/external/fast_median.c" -o "$BUILD/obj/fastmedian.o"
$AR rcs "$DEPS/lib/libciglet.a" "$BUILD/obj/ciglet.o" "$BUILD/obj/fftsg.o" "$BUILD/obj/fastmedian.o"

echo "[aarch64] libgvps"
for f in gvps_sampled.c gvps_obsrv.c gvps_full.c gvps_variable.c; do
  $CC $CFLAGS $INCLUDES -c "$EXT/libgvps/$f" -o "$BUILD/obj/$f.o"
done
$AR rcs "$DEPS/lib/libgvps.a" "$BUILD/obj"/gvps_*.o

echo "[aarch64] libpyin"
for f in math-funcs.c yin.c pyin.c; do
  $CC $CFLAGS $INCLUDES -c "$EXT/libpyin/$f" -o "$BUILD/obj/$f.o"
done
$AR rcs "$DEPS/lib/libpyin.a" "$BUILD/obj/math-funcs.c.o" \
  "$BUILD/obj/yin.c.o" "$BUILD/obj/pyin.c.o"

echo "[aarch64] libllsm2"
for f in container.c frame.c dsputils.c llsmutils.c layer0.c layer1.c coder.c llsmrt.c; do
  $CC $CFLAGS $INCLUDES -c "$EXT/libllsm2/$f" -o "$BUILD/obj/llsm_$f.o"
done
$AR rcs "$DEPS/lib/libllsm2.a" "$BUILD/obj"/llsm_*.o

echo "[aarch64] Aotherssample"
for f in main.c wavio.c utau.c llsm_render.c; do
  $CC $CFLAGS $INCLUDES -I"$ROOT/src" -c "$ROOT/src/$f" -o "$BUILD/obj/app_$f.o"
done
cat > "$BUILD/so_exports.c" <<'EOF'
/* Shared-library entry points.  All four names are argv-style aliases that
   tail-call the CLI main(), matching hosts that dlopen() the library and call
   e.g. aothe_render(argc, argv) with the same arguments as the command line:
   resampler in.wav out.wav pitch velocity [flags] offset length consonant
   cutoff volume modulation !tempo pitchbend_b64 */
int main(int argc, char** argv);
int aothe_main(int argc, char** argv)    { return main(argc, argv); }
int aothe_render(int argc, char** argv)  { return main(argc, argv); }
int resample(int argc, char** argv)      { return main(argc, argv); }
int utau_resample(int argc, char** argv) { return main(argc, argv); }
EOF
$CC $CFLAGS -I"$ROOT/src" -c "$BUILD/so_exports.c" -o "$BUILD/obj/so_exports.o"

# Static libgomp inside the .so so the host device does not need libgomp.so.6.
echo "[aarch64] linking Aothersamplerr.so"
$CC -O3 -shared -fPIC -Wl,-soname,Aothersamplerr.so -o "$ROOT/Aothersamplerr.so" \
  "$BUILD/obj"/app_*.o "$BUILD/obj/so_exports.o" \
  "$DEPS/lib/libllsm2.a" "$DEPS/lib/libpyin.a" "$DEPS/lib/libgvps.a" \
  "$DEPS/lib/libciglet.a" -lm -static-libgcc
# keep symbols: user compares with their own unstripped .so
if [ "${KEEP_SYMBOLS:-0}" = "1" ]; then echo "skip strip (KEEP_SYMBOLS=1)"; else $STRIP --strip-unneeded "$ROOT/Aothersamplerr.so"; fi
echo "[aarch64] done -> $ROOT/Aothersamplerr.so"
