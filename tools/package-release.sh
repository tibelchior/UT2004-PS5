#!/bin/bash
# Packs the built title into dist/UT2004-PS5-v<version>.zip: the title and the licences, with none of the game's data
# files, no CD key, settings, logs or caches.
#   tools/package-release.sh 1.0.0
# Run ./build.sh title and ./build.sh package first. Needs Docker (the licence texts are copied from the sources the
# title was built from). The zip holds the compiled engine and its script packages: see LICENSING.md before sharing it.
set -euo pipefail
HERE=$(cd "$(dirname "$0")/.." && pwd)
source "$HERE/tools/pins.env"
VERSION=${1:?usage: tools/package-release.sh <version>}
SRC=$HERE/dist/$TITLE_ID
ENGINE=$HERE/../../$UT2004_SRC_REL
[ -f "$SRC/eboot.bin" ] || { echo "error: no title: run ./build.sh title first" >&2; exit 1; }
[ -f "$SRC/port/System/Default.ini" ] && [ -f "$SRC/UT2004/Scripts/Engine.u" ] || { echo "error: run ./build.sh package first" >&2; exit 1; }
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
T=$STAGE/$TITLE_ID
mkdir -p "$T/UT2004/Scripts" "$T/data" "$T/licenses"
cp "$SRC/eboot.bin" "$T/"
cp -R "$SRC/sce_sys" "$SRC/sce_module" "$SRC/port" "$T/"
cp "$SRC/UT2004/Scripts/"*.u "$T/UT2004/Scripts/"
cat > "$T/UT2004/PUT_THE_GAME_FILES_HERE.txt" <<'TXT'
Copy these folders from your own Unreal Tournament 2004 into this folder, keeping their names:
  Animations, ForceFeedback, Help, KarmaData, Maps, Music, Sounds, Speech, StaticMeshes, System,
  SystemLocalized, Textures, Web
Keep the Scripts folder that is already here.
TXT
cat > "$T/data/ONLINE_PLAY.txt" <<'TXT'
Online play needs your own CD key: put it in a text file named cdkey (no extension) in this folder,
one line, XXXXX-XXXXX-XXXXX-XXXXX. Offline play needs nothing here.
TXT
cp "$HERE/LICENSING.md" "$T/licenses/"
cp "$ENGINE/LICENSE" "$T/licenses/K-Adam-UT2004-MPL-2.0.txt"
cp "$ENGINE/NOTICE.md" "$T/licenses/K-Adam-UT2004-NOTICE.md"
cp "$ENGINE/System/THIRD_PARTY.md" "$T/licenses/K-Adam-UT2004-THIRD_PARTY.md"
docker run --rm -v "${BUILD_VOLUME:-gt4ps5-build-data}":/build:ro -v "$T/licenses":/out "${BUILD_IMAGE:-gt4ps5-build}" sh -c 'set -e
    D=/build/game-ut2004/engine/_deps
    cp $D/openal-src/COPYING /out/openal-soft-COPYING.txt
    cp $D/openal-src/LICENSE-pffft /out/pffft-LICENSE.txt
    cp $D/openal-src/fmt-11.1.1/LICENSE /out/fmt-LICENSE.txt
    cp $D/sdl3-src/LICENSE.txt /out/SDL3-LICENSE.txt
    cp $D/ogg-src/COPYING /out/libogg-COPYING.txt
    cp $D/vorbis-src/COPYING /out/libvorbis-COPYING.txt
    cp $D/speex-src/COPYING /out/speex-COPYING.txt
    cp $D/speexdsp-src/COPYING /out/speexdsp-COPYING.txt
    cp $D/squish-src/LICENSE.txt /out/squish-LICENSE.txt
    cp $D/bullet3-src/LICENSE.txt /out/bullet3-LICENSE.txt
    cp /build/glslang-src/LICENSE.txt /out/glslang-LICENSE.txt
    cp /build/PS5_Vulkan/.deps/work/radv-src/licenses/MIT /out/Mesa-MIT.txt
    cp /build/PS5_Vulkan/.deps/work/radv-src/docs/license.rst /out/Mesa-license.rst
    cp /build/PS5_PayloadSDK/LICENSE /out/PS5_PayloadSDK-GPL-3.0.txt'
find "$STAGE" -name .DS_Store -delete
# nothing of the game's data, of this computer's user or from a run may ship
bad=$(cd "$T" && find . -type f \( -iname '*.ut2' -o -iname '*.utx' -o -iname '*.uax' -o -iname '*.umx' -o -iname '*.usx' \
    -o -iname '*.ukx' -o -iname '*.log' -o -iname '*.exe' -o -iname 'cdkey' -o -iname '*.cache' -o -iname '*.uxx' \
    -o -path './data/*' ! -name ONLINE_PLAY.txt -o -path './radv-shader-cache/*' \))
[ -z "$bad" ] || { echo "error: files that must not ship:" >&2; echo "$bad" >&2; exit 1; }
OUT=$HERE/dist/UT2004-PS5-v$VERSION.zip
rm -f "$OUT"
(cd "$STAGE" && zip -qr "$OUT" "$TITLE_ID")
echo "wrote $OUT ($(du -h "$OUT" | cut -f1))"
