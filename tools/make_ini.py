#!/usr/bin/env python3
"""Writes the port's Default.ini for the console: package paths point at the read-only game folder (/app0/UT2004),
saves, cache records and the cache stay in the writable data folder (reached from <data>/System as ../).
usage: make_ini.py <K-Adam System/Default.ini> <out Default.ini>"""
import sys, re
text = open(sys.argv[1], encoding='latin-1').read()
game = '/app0/UT2004'
def fix(m):
    p = m.group(1)
    rel = re.sub(r'^(\.\./)+', '', p)  # Scripts/*.u, System/*.u, Maps/*.ut2 ...
    if rel.startswith('Saves/'):
        return m.group(0)  # profiles are written there: the data folder, not the game's
    return 'Paths=%s/%s' % (game, rel)
text = re.sub(r'(?m)^Paths=((?:\.\./)+[^\r\n]*)', fix, text)
text = text.replace('MusicPath=../Music', 'MusicPath=%s/Music' % game).replace('SpeechPath=../Speech', 'SpeechPath=%s/Speech' % game)
text = text.replace('CacheRecordPath=../../Scripts/*.ucl', 'CacheRecordPath=../Scripts/*.ucl')
# The console has one fixed 1920x1080 display: a window of that size, not desktop fullscreen
text = text.replace('WindowedViewportX=640', 'WindowedViewportX=1920').replace('WindowedViewportY=480', 'WindowedViewportY=1080').replace('StartupFullscreen=True', 'StartupFullscreen=False')
open(sys.argv[2], 'w', encoding='latin-1', newline='').write(text)
