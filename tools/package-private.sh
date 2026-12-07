#!/bin/bash
# Packs dist/UT2004-PS5-v<version>-private.zip: the release zip plus this console's shader caches, the files downloaded
# from online servers and the intro logo override, so that another console of yours starts without making them again.
# None of the game's folders, no CD key, settings, saves or logs. FOR YOUR OWN USE: do not share it.
#   tools/package-private.sh 1.0.0 [zip of the console's whole title folder, default dist/PPSA99803-full-private.zip]
# Run tools/package-release.sh <version> first. The backup is read directly: it can hold names that differ only in
# capitals, which this computer cannot unpack side by side.
set -euo pipefail
HERE=$(cd "$(dirname "$0")/.." && pwd)
source "$HERE/tools/pins.env"
VERSION=${1:?usage: tools/package-private.sh <version> [console backup zip]}
BACKUP=${2:-$HERE/dist/$TITLE_ID-full-private.zip}
BASE=$HERE/dist/UT2004-PS5-v$VERSION.zip
OUT=$HERE/dist/UT2004-PS5-v$VERSION-private.zip
[ -f "$BASE" ] || { echo "error: no $BASE: run tools/package-release.sh $VERSION first" >&2; exit 1; }
[ -f "$BACKUP" ] || { echo "error: no console backup at $BACKUP" >&2; exit 1; }
python3 -I - "$BASE" "$BACKUP" "$OUT" "$TITLE_ID" <<'PY'
import sys, zipfile, shutil
base, backup, out, title = sys.argv[1:]
want = ('radv-shader-cache/', 'data/pipeline.cache', 'data/.cache/ut2004/', 'data/override/')
with zipfile.ZipFile(base) as a, zipfile.ZipFile(backup) as b:
    picked = [i for i in b.infolist()
              if not i.is_dir() and i.filename.startswith(tuple(f'{title}/{w}' for w in want))
              and not i.filename.endswith('.DS_Store') and '.tmp' not in i.filename]
    for need in ('radv-shader-cache/', 'data/pipeline.cache'):
        if not any(i.filename.startswith(f'{title}/{need}') for i in picked):
            sys.exit(f'error: the backup has no {need}')
    with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as z:
        for src, items in ((a, a.infolist()), (b, picked)):
            for i in items:
                with src.open(i) as r, z.open(i, 'w') as w:
                    shutil.copyfileobj(r, w)
print(f'wrote {out} ({len(picked)} files from the backup)')
PY
