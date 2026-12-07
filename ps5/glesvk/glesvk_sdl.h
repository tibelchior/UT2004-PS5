// PS5: SDL runs on its dummy video driver (no GL, no EGL); the GL context calls the engine makes go to the shim.
// Include after <SDL3/SDL.h>.
#pragma once
#ifdef UT_PS5
#include "glesvk.h"
#define SDL_WINDOW_OPENGL 0
#define SDL_GL_SetAttribute(Attr, Value) (true)
#define SDL_GL_SetSwapInterval(Interval) (true)
#define SDL_GL_CreateContext(Win) ((SDL_GLContext)(glesvk_SetWindow((void*)(Win)), (void*)1))
#define SDL_GL_DestroyContext(Ctx) (true)
#define SDL_GL_GetCurrentWindow() ((SDL_Window*)glesvk_GetWindow())
#endif
