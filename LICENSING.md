# Licences

The port's own code and scripts are free for anyone to use, change and share. The author claims ownership of this
work, but does not attach a licence that restricts it.

That only covers what the author wrote. Everything below belongs to its owners and stays under their terms.

**Keep this repository private.** The engine source the port builds from is not licensed.

## What this repository contains

| Path | Is | Terms |
| --- | --- | --- |
| `ps5/glue/`, `ps5/glesvk/`, `tools/`, `docker/`, `docs/`, `build.sh` | Original code of this port; parts follow the other PS5 ports using the same stack | Free to use; no restrictions from the author |
| `ps5/engine/`, `ps5/patches/*.patch` | Build files, stubs and the changes to the K-Adam/UT2004 source. The patches quote lines of that source | The author's changes are free; K-Adam's port changes are MPL 2.0; the engine code is Epic's |
| `ps5/patches/openal/apply.py` | A change to OpenAL Soft, quoting a little of it | OpenAL Soft's (LGPL) |
| `art/icon.png`, `art/wallpaper.png` | Home-screen art showing Unreal Tournament 2004's logo and artwork | Epic's artwork |
| `art/ps_logo.png` | PlayStation logo shown in place of the intro's NVIDIA seal | Sony's trademark |

## What is not here

| Part | Comes from | Licence |
| --- | --- | --- |
| The engine (Unreal Tournament 2004, build 3369) | Epic Games, through [K-Adam/UT2004](https://github.com/K-Adam/UT2004) | Epic's code is not licensed; K-Adam's changes are MPL 2.0 |
| The Vulkan driver | RADV from [PS5_Mesa](https://github.com/mihawk-99/PS5_Mesa), linked by [PS5_Vulkan](https://github.com/mihawk-99/PS5_Vulkan) | MIT (Mesa); the stack's tools GPL-3.0 |
| The platform layer and SDK | [PS5_PayloadSDK](https://github.com/mihawk-99/PS5_PayloadSDK) | GPL-3.0 |
| Game data and CD key | The player's own copy | Never part of this repository or a release |

## Mouse and keyboard (PS5_Quake3e)
`ps5/glue/ps5_kbm.cpp` follows the library loading and data layouts of `ps5/src/platform.c` in
[griches/PS5_Quake3e](https://github.com/griches/PS5_Quake3e), which that project offers under the MIT License,
Copyright (C) 2026 Mihawk:

> Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
> documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
> rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to
> permit persons to whom the Software is furnished to do so, subject to the following conditions:
>
> The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
> Software.
>
> THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO
> THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
> AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
> TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
> SOFTWARE.

## Performance panel (outrun2-decomp)

The performance panel (L3+R3), in `ps5/glesvk/perf_panel.h`, takes its look and its 10-second history from the performance overlay of
[r4dius/outrun2-decomp](https://github.com/r4dius/outrun2-decomp) (commit 260995b) by r4dius and contributors. Its
README releases it under the MIT License and asks that reuse keeps a reference to the project and its contributors.
The `LICENSE` file that README mentions was not in the repository at that commit, so the standard MIT text follows.

Copyright (c) r4dius and contributors (outrun2-decomp)

> Permission is hereby granted, free of charge, to any person obtaining a copy of this
> software and associated documentation files (the "Software"), to deal in the Software
> without restriction, including without limitation the rights to use, copy, modify,
> merge, publish, distribute, sublicense, and/or sell copies of the Software, and to
> permit persons to whom the Software is furnished to do so, subject to the following
> conditions:
>
> The above copyright notice and this permission notice shall be included in all copies
> or substantial portions of the Software.
>
> THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
> INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A
> PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT
> HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF
> CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE
> OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
