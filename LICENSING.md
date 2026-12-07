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
