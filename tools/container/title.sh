#!/bin/bash
# Links the engine libraries, SDL3, the GLES shim, OpenAL, the PS5 glue and RADV into an installed title and writes it to /work/dist.
source "$(dirname "$0")/common.sh"
install_crt
SDK=$PS5_SDK_DIR
RADV=$VK/.deps/native/radv-release
native=$VK/tooling/native
tool=$VK/build/host/ps5-native-tool
B=$OUT/engine
GL=$OUT/glesvk
GS=$OUT/glslang
W=$OUT/title-work
GLUE=/work/ps5/glue
mkdir -p "$W/stubs" "$OUT/logs"
for f in "$RADV/lib/libvulkan_radeon.ps5.a" "$tool" "$VK/runtime/libc.prx" "$VK/tools/radv-link.sh" "$B/sdl3/libSDL3.a" "$GL/libglesvk.a"; do
    [ -e "$f" ] || { echo "missing $f: run the toolchain/glesvk/engine steps" >&2; exit 2; }
done
cc() { PS5_PAYLOAD_SDK="$SDK" sh "$VK/tooling/prospero-clang18" "$@"; }

log "glue"
for s in ps5_present ps5_launch ps5_io ps5_keyboard ps5_kbm; do
    "$SDK/bin/prospero-clang++" -std=gnu++20 -O2 -g -DNDEBUG -Wall -I"$RADV/include" -I"$B/_deps/sdl3-src/include" -I/work/ps5/glesvk -DUT_PS5=1 -c "$GLUE/$s.cpp" -o "$W/$s.o" \
        > "$OUT/logs/$s.log" 2>&1 || { cat "$OUT/logs/$s.log"; exit 1; }
done
cc -std=c++20 -O2 -fno-exceptions -fno-rtti -c "$native/app_crt.cpp" -o "$W/app_crt.o"
stub() {
    cc -std=c11 -O2 -fPIC -c "$VK/$2" -o "$W/${1}_stub.o"
    "$SDK/bin/prospero-lld" --shared -soname "${1}.prx" -o "$W/stubs/${1}.so" "$W/${1}_stub.o"
}
stub libSceAgc vendor/ps5/sdk/stubs/agc_canary_link_stub.c
stub libSceAgcDriver vendor/ps5/sdk/stubs/agc_driver_canary_link_stub.c
cc -std=c11 -O2 -fPIC -c /work/ps5/stubs/libSceMouse_stub.c -o "$W/libSceMouse_stub.o"
"$SDK/bin/prospero-lld" --shared -soname libSceMouse.prx -o "$W/stubs/libSceMouse.so" "$W/libSceMouse_stub.o"
(cd "$W" && "$SDK/bin/llvm-ar" x "$SDK/target/lib/libc.a" _setjmp.o)
"$SDK/bin/prospero-clang" -O2 -c /work/ps5/ps5_link_compat.c -o "$W/ps5_link_compat.o"
"$SDK/bin/prospero-clang" -O2 -Wall -c /work/ps5/ps5_title_compat.c -o "$W/ps5_title_compat.o"
printf '{\n    local:\n' > "$W/compat-local.map"
for name in fnmatch isatty mkstemp readlink link symlink pathconf setsid vfork getresuid getresgid execl execlp fork gethostbyname strcasestr strdup strndup vasprintf asprintf getpwuid backtrace_symbols gai_strerror __wrap_pthread_mutex_lock __wrap_getcwd; do
    printf '        %s;\n' "$name" >> "$W/compat-local.map"
done
printf '};\n' >> "$W/compat-local.map"

log "link"
source "$VK/tools/radv-link.sh"
radv_link_recipe "$VK" "$SDK" "$RADV/lib/libvulkan_radeon.ps5.a" || exit 2
# name lookup for online play: our resolver (ps5_title_compat.c) instead of the toolkit's, which refuses
for f in getaddrinfo freeaddrinfo; do
    radv_link_flags=("${radv_link_flags[@]/--defsym=$f=ps5_$f/--defsym=$f=ut_$f}")
done
# Unreal's packages register themselves with static initialisers: every package archive is linked whole.
PKGS=("$B"/Core/libCore.a "$B"/Engine/libEngine.a "$B"/Fire/libFire.a "$B"/libIpDrv.a "$B"/UWeb/libUWeb.a
    "$B"/ALAudio/libALAudio.a "$B"/SDLDrv/libSDLDrv.a "$B"/OpenGLDrv/libOpenGLDrv.a "$B"/XGame/libXGame.a
    "$B"/XInterface/libXInterface.a "$B"/Onslaught/libOnslaught.a "$B"/Editor/libEditor.a)
LAUNCH=("$B"/libut2004_launch.a)
LIBS=("$B"/libHttp.a "$B"/sdl3/libSDL3.a "$B"/openal/libopenal.a "$B"/libsquish.a "$B"/nvtristrip/libnvtristrip.a
    "$B"/_deps/speex-build/libspeex.a "$B"/libspeexdsp.a "$B"/_deps/vorbis-build/lib/libvorbisfile.a "$B"/_deps/vorbis-build/lib/libvorbis.a
    "$B"/_deps/ogg-build/libogg.a "$B"/karma/*.a "$B"/libBulletDynamics.a "$B"/libBulletCollision.a "$B"/libLinearMath.a
    "$GL"/libglesvk.a "$GS"/glslang/libglslang-default-resource-limits.a "$GS"/glslang/libglslang.a "$GS"/glslang/libMachineIndependent.a
    "$GS"/glslang/libGenericCodeGen.a "$GS"/SPIRV/libSPIRV.a "$GS"/glslang/OSDependent/Unix/libOSDependent.a)   # zlib comes with the RADV link inputs
"$SDK/bin/prospero-lld" "${radv_linker_script[@]}" --eh-frame-hdr "${radv_link_flags[@]}" \
    --wrap=fread --wrap=ftell --wrap=pthread_mutex_lock --wrap=main --wrap=getcwd \
    --version-script "$native/app-symbols.map" --version-script "$W/compat-local.map" --exclude-libs=ALL \
    -e _start -o "$W/llvm-pie.elf" \
    "$W/app_crt.o" "$W/_setjmp.o" "$W/ps5_title_compat.o" "$W/ps5_present.o" "$W/ps5_launch.o" "$W/ps5_io.o" "$W/ps5_keyboard.o" "$W/ps5_kbm.o" "$W/ps5_link_compat.o" \
    --whole-archive "${LAUNCH[@]}" "${PKGS[@]}" --no-whole-archive --start-group "${LIBS[@]}" --end-group \
    "$W/stubs/libSceAgc.so" "$W/stubs/libSceAgcDriver.so" "$W/stubs/libSceMouse.so" \
    "${radv_link_inputs[@]}" \
    --as-needed "$SDK"/target/lib/*.so > "$OUT/logs/link-title.log" 2>&1 ||
    { grep -E 'undefined|error|duplicate' "$OUT/logs/link-title.log" | sort | uniq -c | sort -rn | head -40; echo "see $OUT/logs/link-title.log" >&2; exit 1; }

log "imports no module exports"
null_imports=$(comm -23 \
    <("$SDK/bin/llvm-nm" -D --undefined-only "$W/llvm-pie.elf" | awk '$1 == "U" { sub(/@.*/, "", $2); print $2 }' | sort -u) \
    <(for library in "$SDK"/target/lib/*.so "$W"/stubs/*.so; do
        case ${library##*/} in libkernel_sys.so | libScePosixForWebKit.so) continue ;; esac
        "$SDK/bin/llvm-nm" -D --defined-only "$library" 2>/dev/null | awk '{ print $NF }'
    done | sort -u))
if [ -n "$null_imports" ]; then
    echo "imports that no module a title loads exports (null at run time): $(echo $null_imports)" >&2
    exit 1
fi

log "convert and sign"
"$tool" link --in "$W/llvm-pie.elf" --out "$W/eboot.elf" \
    --stub-dir "$SDK/target/lib" --stub "$W/stubs/libSceAgc.so" --stub "$W/stubs/libSceAgcDriver.so" --stub "$W/stubs/libSceMouse.so" \
    --module-sdk 0x02000009 --companion-sdk 0x08050001 --file-name eboot.elf > "$OUT/logs/tool-link.log" 2>&1 ||
    { tail -20 "$OUT/logs/tool-link.log"; exit 1; }
app=$W/$TITLE_ID
rm -rf "$app"; mkdir -p "$app/sce_sys" "$app/sce_module"
"$tool" self --sign --in "$W/eboot.elf" --out "$app/eboot.bin" --magic 0x1D3D154F > "$OUT/logs/tool-sign.log" 2>&1
"$tool" self --inspect --file "$app/eboot.bin" > /dev/null
cp /work/ps5/title/param.json "$app/sce_sys/param.json"
if [ -f /work/art/icon.png ] && [ -f /work/art/wallpaper.png ]; then
    (cd "$VK" && bash tools/prepare-assets.sh --icon /work/art/icon.png --background /work/art/wallpaper.png \
        --output-directory "$app/sce_sys") > "$OUT/logs/art.log" 2>&1 || { tail -20 "$OUT/logs/art.log"; exit 1; }
else
    log "placeholder artwork (add art/icon.png and art/wallpaper.png)"
    cp "$VK/sce_sys/icon0.png" "$VK/sce_sys/pic0.dds" "$VK/sce_sys/pic1.dds" "$app/sce_sys/"
fi
rm -f "$app/sce_sys/background-source.png" "$app/sce_sys/launch-background-source.png"
(cd "$VK/runtime" && sha256sum --check --strict --quiet libc.prx.sha256)
cp "$VK/runtime/libc.prx" "$app/sce_module/libc.prx"
# only the title files are replaced: game data packaged next to them (./build.sh package) stays
mkdir -p "/work/dist/$TITLE_ID" && cp -R "$app"/. "/work/dist/$TITLE_ID/"
echo "title: /work/dist/$TITLE_ID ($(stat -c %s "$app/eboot.bin") bytes)"
