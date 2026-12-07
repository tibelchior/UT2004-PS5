#!/bin/bash
# Cross-compiles glslang (static) and the GLES-on-Vulkan shim (static) for Prospero.
set -euo pipefail
source /work/tools/pins.env
VOL=${VOL:-/build}; VK=$VOL/PS5_Vulkan
OUT=${OUT:-$VOL/game-ut2004}; export PS5_SDK_DIR=$VK/.deps/native/ps5-payload-sdk
RADV=$VK/.deps/native/radv-release
GLSLANG_TAG=${GLSLANG_TAG:-15.4.0}
log() { printf '\n== %s\n' "$*"; }
mkdir -p "$OUT"
if [ "$(uname -m)" != x86_64 ]; then
    lib=$VOL/crt-x86/libclang_rt.builtins-x86_64.a
    d=$(clang --print-resource-dir)/lib/linux; mkdir -p "$d" && cp "$lib" "$d/"
fi
G=$VOL/glslang-src
[ -d "$G/.git" ] || git clone -q --depth 1 --branch "$GLSLANG_TAG" https://github.com/KhronosGroup/glslang.git "$G"
log "glslang configure"
cmake -S "$G" -B "$OUT/glslang" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$PS5_SDK_DIR/toolchain/prospero.cmake" \
  -DBUILD_SHARED_LIBS=OFF -DENABLE_GLSLANG_BINARIES=OFF -DENABLE_SPVREMAPPER=OFF -DENABLE_HLSL=OFF \
  -DENABLE_OPT=OFF -DENABLE_CTEST=OFF -DBUILD_EXTERNAL=OFF -DGLSLANG_TESTS=OFF \
  > "$OUT/glslang-configure.log" 2>&1 || { tail -30 "$OUT/glslang-configure.log"; exit 1; }
log "glslang build"
cmake --build "$OUT/glslang" > "$OUT/glslang-build.log" 2>&1 || { grep -E 'error|FAILED' "$OUT/glslang-build.log" | head -30; exit 1; }
find "$OUT/glslang" -name '*.a'
command -v dnf >/dev/null && ! [ -f /usr/include/GLES3/gl3.h ] && dnf -y -q install mesa-libGLES-devel libglvnd-devel >/dev/null 2>&1 || true
[ -f /usr/include/GLES3/gl3.h ] || { echo "GLES3 headers missing"; exit 1; }
rm -rf "$OUT/gles-inc"; mkdir -p "$OUT/gles-inc"; cp -r /usr/include/GLES2 /usr/include/GLES3 /usr/include/KHR "$OUT/gles-inc/"
log "glesvk configure"
cmake -S /work/ps5/glesvk -B "$OUT/glesvk" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$PS5_SDK_DIR/toolchain/prospero.cmake" \
  -DGLSLANG_INC="$G" -DVULKAN_INC="$RADV/include" -DGLES_INC="$OUT/gles-inc" \
  > "$OUT/glesvk-configure.log" 2>&1 || { tail -30 "$OUT/glesvk-configure.log"; exit 1; }
log "glesvk build"
cmake --build "$OUT/glesvk" 2>&1 | grep -E 'error|warning: unused|FAILED' | head -30 || true
ls -la "$OUT/glesvk/libglesvk.a"
