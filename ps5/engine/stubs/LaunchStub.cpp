// PS5: no downloads (the game data is packaged with the title) and no crash report upload.
#include <SDL3/SDL.h>
#include "SDLLaunchContent.h"
bool PostReport(const char*, const char*) { return false; }
bool InstallFull(FInstall& I) { return I.Fail("downloads are not available on this platform"); }
