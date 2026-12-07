#!/bin/bash
# UT2004 for the PS5 (K-Adam/UT2004 source).
#   ./build.sh host      build the Linux host engine in Docker (pc-source/UT2004/tools/build-linux.sh)
#   ./build.sh run       run it headless on Mesa GLES (pc-source/UT2004/tools/run-linux.sh)
#   ./build.sh glesvk    cross-compile glslang and the GLES-on-Vulkan shim for Prospero
#   ./build.sh engine    cross-compile the engine modules and their libraries (static)
#   ./build.sh title     link the title (needs glesvk and engine first), writes dist/<TITLE_ID>
# Options: BUILD_VOLUME=<name> (default gt4ps5-build-data: the Prospero toolchain volume), BUILD_IMAGE (default gt4ps5-build)
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
source "$HERE/tools/pins.env"
HOST=$HERE/../../pc-source/UT2004/tools
STEP=${1:-host}
case $STEP in
    host) "$HOST/build-linux.sh"; exit ;;
    run) shift; "$HOST/run-linux.sh" "$@"; exit ;;
    glesvk|engine|title) ;;
    package)
        OUT=$HERE/dist/$TITLE_ID; GAME=$HERE/../../$UT2004_DATA_REL; SRC=$HERE/../../$UT2004_SRC_REL
        [ -f "$OUT/eboot.bin" ] || { echo "no title yet: run ./build.sh title first" >&2; exit 1; }
        echo "== game files (about 5.7 GB) into $OUT/UT2004"
        mkdir -p "$OUT/UT2004/System" "$OUT/UT2004/Scripts" "$OUT/port/System" "$OUT/port/Scripts" "$OUT/data"
        rsync -a --exclude '.DS_Store' --exclude '*.exe' --exclude '*.dll' --exclude '*.so' --exclude '*.bat' --exclude '*.url' --exclude editorres "$GAME/System/" "$OUT/UT2004/System/"
        for d in Maps Textures Sounds Music StaticMeshes Animations Help KarmaData Speech Web ForceFeedback SystemLocalized; do
            [ -d "$GAME/$d" ] && rsync -a --exclude '.DS_Store' "$GAME/$d/" "$OUT/UT2004/$d/"
        done
        rsync -a --include '*.u' --exclude '*' "$SRC/Scripts/" "$OUT/UT2004/Scripts/"
        # intro: the NVIDIA seal becomes a PlayStation logo (art/ps_logo.png). The patched copy goes to data/override,
        # which the game prefers over its own folder, so the game files stay original.
        mkdir -p "$OUT/data/override/Textures"
        cp "$GAME/Textures/NvidiaLogo_T.utx" "$OUT/data/override/Textures/NvidiaLogo_T.utx"
        python3 -I "$HERE/tools/patch_logo.py" "$OUT/data/override/Textures/NvidiaLogo_T.utx" "$HERE/art/ps_logo.png"
        python3 "$HERE/tools/make_ini.py" "$SRC/System/Default.ini" "$OUT/port/System/Default.ini"
        cp "$SRC/System/DefUser.ini" "$OUT/port/System/DefUser.ini"
        cp "$SRC/System/"*.int "$OUT/port/System/"
        cp "$SRC/System/CacheRecords.ucl" "$OUT/port/Scripts/CacheRecords.ucl"
        echo "Done: $OUT  ->  copy to /data/homebrew/$TITLE_ID on the console"; exit ;;
    *) echo "unknown step '$STEP' (host, run, glesvk, engine, title, package)" >&2; exit 1 ;;
esac
IMAGE=${BUILD_IMAGE:-gt4ps5-build} VOLUME=${BUILD_VOLUME:-gt4ps5-build-data} NAME=ut2004ps5
docker info > /dev/null 2>&1 || { echo "Docker is not running." >&2; exit 1; }
docker rm -f "$NAME" > /dev/null 2>&1 || true
mkdir -p "$HERE/dist"
docker run -d --name "$NAME" -v "$VOLUME":/build -v "$HERE":/work -v "$HERE/../../$UT2004_SRC_REL":/ut2004src "$IMAGE" sleep infinity > /dev/null
trap 'docker rm -f "$NAME" > /dev/null 2>&1 || true' EXIT
docker exec -e VOL=/build "$NAME" bash "/work/tools/container/$STEP.sh"
