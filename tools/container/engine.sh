#!/bin/bash
# Cross-compiles the UT2004 engine modules (static) for Prospero.
set -euo pipefail
source /work/tools/pins.env
VOL=${VOL:-/build}; VK=$VOL/PS5_Vulkan
OUT=${OUT:-$VOL/game-ut2004}; export PS5_SDK_DIR=$VK/.deps/native/ps5-payload-sdk
log() { printf '\n== %s\n' "$*"; }
if [ "$(uname -m)" != x86_64 ]; then
    d=$(clang --print-resource-dir)/lib/linux; mkdir -p "$d" && cp $VOL/crt-x86/libclang_rt.builtins-x86_64.a "$d/"
fi
# zlib for Prospero (the volume's own copy is a build-host library)
Z=$VK/.deps/native/zlib/zlib-1.3.2
export PS5_ZLIB=$OUT/zlib-ps5
if [ ! -f "$PS5_ZLIB/lib/libz.a" ]; then
    log "zlib"
    cmake -S "$Z" -B "$OUT/zlib-build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE="$PS5_SDK_DIR/toolchain/prospero.cmake" \
        -DCMAKE_INSTALL_PREFIX="$PS5_ZLIB" -DZLIB_BUILD_SHARED=OFF -DZLIB_BUILD_TESTING=OFF -DZLIB_BUILD_EXAMPLES=OFF > "$OUT/zlib.log" 2>&1 &&
    cmake --build "$OUT/zlib-build" >> "$OUT/zlib.log" 2>&1 && cmake --install "$OUT/zlib-build" >> "$OUT/zlib.log" 2>&1 || { tail -20 "$OUT/zlib.log"; exit 1; }
    ls "$PS5_ZLIB/lib"
fi
B=$OUT/engine
log "engine configure"
cmake -S /work/ps5/engine -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$PS5_SDK_DIR/toolchain/prospero.cmake" \
  -DUT_SRC=/ut2004src -DUT_GLESVK_DIR=/work/ps5/glesvk -DUT_GLESVK_LIB=$OUT/glesvk/libglesvk.a \
  -DGLES_HEADERS=$OUT/gles-inc -DZLIB_INCLUDE_DIR="$PS5_ZLIB/include" -DZLIB_LIBRARY="$PS5_ZLIB/lib/libz.a" \
  > "$OUT/engine-configure.log" 2>&1 || { tail -40 "$OUT/engine-configure.log"; exit 1; }
log "engine build"
cmake --build "$B" -- -k 0 > "$OUT/engine-build.log" 2>&1 || { grep -E 'error:|FAILED' "$OUT/engine-build.log" | sort | uniq -c | sort -rn | head -40; echo "see $OUT/engine-build.log"; exit 1; }
find "$B" -name '*.a' | sed "s|$B/||"
