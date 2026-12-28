# Unreal Tournament 2004 for PlayStation 5

Title ID PPSA99803. Based on [K-Adam/UT2004](https://github.com/K-Adam/UT2004) (build 3369: SDL3, OpenGL ES 3,
OpenAL, Bullet) and the UT99-PS5 / DiRT toolchain volume. Epic's engine source and game data are not included and the
source is not licensed: keep this private. Game data: your own retail copy (extracted to pc-source/UT2004/install).

## Status (2026-12-07)
Plays on the console: menus, offline matches with bots, and online play on the community servers. Mostly 60 fps at
1440p; busy views can drop lower (limited by one CPU core, which grows with the number of draw calls).

## Build
Needs Docker (image `gt4ps5-build`, toolchain volume `gt4ps5-build-data`) and the K-Adam clone at the path in
`tools/pins.env`. Run one step at a time:

```
./build.sh glesvk     # glslang and the GLES-on-Vulkan layer
./build.sh engine     # engine modules
./build.sh title      # signed dist/PPSA99803/eboot.bin
./build.sh package    # game files, port inis, intro logo override
```

Copy `dist/PPSA99803` to `/data/homebrew/PPSA99803` on the console. After a code change `eboot.bin` is usually enough.

### Release zips
```
tools/package-release.sh 1.5.0    # dist/UT2004-PS5-v1.5.0.zip: title and licences, no game data
tools/package-private.sh 1.5.0    # adds the caches from dist/PPSA99803-full-private.zip; own use only
```

### Engine patches
The engine changes live in the K-Adam clone and are saved here. On a fresh clone (commit `f3c442d`, submodule
`metoolkit-karma` at `5eca03b`):

```
git apply <port>/ps5/patches/engine-ps5.patch <port>/ps5/patches/opengldrv-glesvk.patch
git -C metoolkit-karma apply <port>/ps5/patches/karma-ps5.patch
```

After editing engine code, regenerate them (from the clone):

```
git add -N Core/Inc/Ps5Cost.h   # and any other new source file: without this the patch silently leaves it out
git diff --binary --ignore-submodules=all -- . ':(exclude)OpenGLDrv' > <port>/ps5/patches/engine-ps5.patch
git diff --binary -- OpenGLDrv > <port>/ps5/patches/opengldrv-glesvk.patch
git -C metoolkit-karma diff --binary > <port>/ps5/patches/karma-ps5.patch
```

## On the console
Everything the game writes is in `/data/homebrew/PPSA99803/data`.

| What | How |
| --- | --- |
| Log | `data/ut2k4.log` |
| Resolution | file `data/output` holding `1080`, `1440` (default) or `2160` |
| Performance panel: frame rate, CPU and GPU times and graphs (middle left) | press L3+R3 together |
| Adrenaline combos (at 100) | hold L1 and tap the d-pad, see below |
| On-screen keyboard | press A on a text field in a menu (not while a USB keyboard is in use) |
| USB mouse and keyboard | plug them in, see below |
| Replace game files without touching them | put them in `data/override/{System,Maps,Textures,Sounds,Music,StaticMeshes,Animations}` |
| CD key for online play | `data/cdkey`, see [docs/ONLINE-PLAY.md](docs/ONLINE-PLAY.md) |

### Mouse and keyboard
A USB mouse and keyboard work beside the controller, with the game's own bindings (Settings, Input, Configure
Controls). Typing uses the US layout. The console only reports a keyboard after its first key press.
To turn both off, create an empty file `data/no-kbm`. USB devices work on the console; Bluetooth ones are untested.
The reading code follows [griches/PS5_Quake3e](https://github.com/griches/PS5_Quake3e) (`ps5/src/platform.c`,
MIT, Copyright (C) 2026 Mihawk).

### Adrenaline combos
With adrenaline at 100, hold L1 and tap the d-pad quickly, then let go. A tap of L1 alone is still previous weapon.

| Combo | D-pad |
| --- | --- |
| Speed | up, up, up, up |
| Booster | down, down, down, down |
| Berserk | up, up, down, down |
| Invisible | right, right, left, left |
| Pint-sized (where the server enables it) | left, left, left, left |
| Camouflage (where the server enables it) | right, right, right, right |

The intro's NVIDIA seal is replaced by `art/ps_logo.png` (`tools/patch_logo.py`, written to `data/override` by the
package step). `art/icon.png` and `art/wallpaper.png` are used for the home screen.

## How it works
- **Renderer** (`ps5/glesvk`): OpenGLDrv stays an OpenGL ES 3.0 renderer; a thin layer implements its GL calls on
  Vulkan (RADV). GL semantics are kept (images in GL row order, only the present flips; depth remapped at the end of
  the vertex shader). `glesvk_xlate.cpp` rewrites the GLSL and compiles it with glslang (host test:
  `tools/test-xlate.sh`; host build test: `tools/build-glesvk.sh`). Pipelines are cached in `data/pipeline.cache`,
  written on a background thread. Not done: MSAA, asynchronous program linking.
- **Engine** (`ps5/engine/CMakeLists.txt`): static libraries from the engine's own module lists, plus ogg/vorbis,
  squish, speex, Bullet/Karma, SDL3 (dummy video, virtual gamepad) and OpenAL Soft feeding sceAudioOut
  (`ps5/patches/openal`). HTTP (curl) and WebRTC are stubbed (`ps5/engine/stubs`).
- **Title** (`ps5/glue`): launch and ini setup, pad, mouse and keyboard, audio, presentation, on-screen keyboard.
  `tools/container/title.sh` links it and replaces the toolkit's disabled `getaddrinfo` with a real resolver.

Console behaviour that cost time: `std::filesystem::copy_file` fails; `fcntl(O_NONBLOCK)` fails on sockets (use
`SO_NBIO`); signal-based sampling crashes the console.

## Diagnostics
The log still prints frame rate and slow tick lines (`[glesvk]`, `[ps5-engine]`). Per actor and per draw timers
(`[ps5-cost]`) are off; define `UT_PS5_COSTS` to build them in.

## Before publishing anything
- The unlicensed engine source also covers `eboot.bin`: sort that out first.
- Leave out `data/` (it can hold a CD key, logs, settings and a patched game texture) and the game files under `UT2004/`.
- Player steps for online play: [docs/ONLINE-PLAY.md](docs/ONLINE-PLAY.md).
- Untested: that OldUnreal's installer sets up a key for someone who has none (reported by ut2004serverlist.com only).
