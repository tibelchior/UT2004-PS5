// A USB mouse and keyboard plugged into the console, handed to the game as SDL events: SDLDrv already turns
// those into the engine's keys, axes and typed text, so the game's own bindings and menus work with them.
// The engine calls ut_ps5_kbm_poll once a frame, just before it reads SDL's events (main thread).
//
// Library loading and the data layouts follow ps5/src/platform.c of griches/PS5_Quake3e (MIT licence,
// Copyright (C) 2026 Mihawk), which reports them console-tested with USB devices.
//
// Create data/no-kbm to turn this off. What is typed is never logged.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include <unistd.h>

#include <SDL3/SDL.h>

extern "C" {
int sceUserServiceGetInitialUser(int32_t *user_id);
int sceKernelLoadStartModule(const char *path, size_t argc, const void *argv, uint32_t flags, void *opt, int *res);
const char *sceKernelGetFsSandboxRandomWord(void);
int sceMouseInit(void);
int sceMouseOpen(int32_t user, int32_t type, int32_t index, const void *params);
int sceMouseRead(int32_t handle, void *samples, int32_t capacity);
int sceKeyboardInit(void);
int sceKeyboardOpen(int32_t user, int32_t type, int32_t index, const void *params);
int sceKeyboardRead(int32_t handle, void *samples, int32_t capacity);
const char *ut_ps5_data_dir(void);  // ps5_launch.cpp
}

namespace {

struct MouseSample {
    uint64_t timestamp_us;
    uint8_t connected;
    uint8_t padding[3];
    uint32_t buttons;
    int32_t x, y, wheel, tilt;
    uint8_t reserved[8];
};
static_assert(sizeof(MouseSample) == 40, "the console's mouse readings are 40 bytes");

constexpr int kKeys = 16;
struct KeyboardSample {
    uint64_t timestamp_us;
    uint8_t unknown[8];
    uint8_t connected;
    uint8_t padding[3];
    uint32_t count;
    uint32_t unknown2;
    uint32_t modifiers;    // the USB boot report's bits: ctrl, shift, alt, gui, left then right
    uint16_t usages[kKeys];  // USB HID usages, which are SDL's scancodes
};
static_assert(sizeof(KeyboardSample) == 64, "the console's keyboard readings are 64 bytes");

constexpr int kMouseReadings = 64, kKeyboardReadings = 16;
constexpr uint32_t kIntercepted = 0x80000000u;  // the system's overlay has the device
constexpr uint64_t kRepeatDelay = 500, kRepeatEvery = 33;  // ms

int32_t g_mouse = -1, g_keyboard = -1;
bool g_mouse_connected = false, g_keyboard_connected = false;
uint32_t g_mouse_buttons = 0;
uint16_t g_held[kKeys];
uint8_t g_modifiers = 0;
bool g_caps = false;
uint16_t g_repeat = 0;
uint64_t g_repeat_at = 0;

int load(const char *name) {
    const char *word = sceKernelGetFsSandboxRandomWord();
    char path[128];
    std::snprintf(path, sizeof path, "/%s/common/lib/%s", word ? word : "system", name);
    const int module = sceKernelLoadStartModule(path, 0, nullptr, 0, nullptr, nullptr);
    std::fprintf(stderr, "[ps5-kbm] %s: 0x%08x\n", name, unsigned(module));
    return module;
}

void open_devices() {
    if (access((std::string(ut_ps5_data_dir()) + "/no-kbm").c_str(), F_OK) == 0) {
        std::fprintf(stderr, "[ps5-kbm] off (data/no-kbm)\n");
        return;
    }
    int32_t user = -1;
    sceUserServiceGetInitialUser(&user);
    if (load("libSceMouse.sprx") >= 0) {
        const int init = sceMouseInit();
        g_mouse = sceMouseOpen(user, 0, 0, nullptr);
        std::fprintf(stderr, "[ps5-kbm] mouse: init 0x%08x, open 0x%08x\n", unsigned(init), unsigned(g_mouse));
    }
    if (load("libSceKeyboard.sprx") >= 0) {
        const int init = sceKeyboardInit();
        g_keyboard = sceKeyboardOpen(user, 0, 0, nullptr);
        std::fprintf(stderr, "[ps5-kbm] keyboard: init 0x%08x, open 0x%08x\n", unsigned(init), unsigned(g_keyboard));
    }
}

void push_button(int button, bool down) {
    SDL_Event e{};
    e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.button = uint8_t(button);
    e.button.down = down;
    SDL_PushEvent(&e);
}

void poll_mouse() {
    static MouseSample samples[kMouseReadings];
    const int count = sceMouseRead(g_mouse, samples, kMouseReadings);
    int dx = 0, dy = 0, wheel = 0;
    uint32_t buttons = g_mouse_buttons;
    // the console's bit for each of SDL's buttons: left, middle, right, back, forward
    static const struct { uint32_t bit; int sdl; } map[] = {
        {0x01, SDL_BUTTON_LEFT}, {0x04, SDL_BUTTON_MIDDLE}, {0x02, SDL_BUTTON_RIGHT}, {0x08, SDL_BUTTON_X1}, {0x10, SDL_BUTTON_X2}};
    const auto apply = [&](uint32_t now) {  // every reading, so a click inside one frame is not lost
        for (const auto &b : map)
            if ((now ^ buttons) & b.bit) push_button(b.sdl, (now & b.bit) != 0);
        buttons = now;
    };
    for (int i = 0; i < count && i < kMouseReadings; i++) {
        const MouseSample &s = samples[i];
        if ((s.connected != 0) != g_mouse_connected) {
            g_mouse_connected = s.connected != 0;
            std::fprintf(stderr, "[ps5-kbm] mouse %s\n", g_mouse_connected ? "connected" : "disconnected");
        }
        if (!g_mouse_connected || (s.buttons & kIntercepted)) continue;
        dx += s.x;
        dy += s.y;
        wheel += s.wheel;
        apply(s.buttons);
    }
    if (!g_mouse_connected) apply(0);
    g_mouse_buttons = buttons;
    if (dx || dy) {
        SDL_Event e{};
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.xrel = float(dx);
        e.motion.yrel = float(dy);
        SDL_PushEvent(&e);
    }
    if (wheel) {
        SDL_Event e{};
        e.type = SDL_EVENT_MOUSE_WHEEL;
        e.wheel.y = float(wheel);
        SDL_PushEvent(&e);
    }
}

// The character a key types on a US keyboard, 0 for none.
char typed(uint16_t usage, bool shift, bool caps) {
    if (usage >= 0x04 && usage <= 0x1d) return char(((shift != caps) ? 'A' : 'a') + usage - 0x04);
    if (usage >= 0x1e && usage <= 0x27) return (shift ? "!@#$%^&*()" : "1234567890")[usage - 0x1e];
    if (usage >= 0x2c && usage <= 0x38) return (shift ? " _+{}||:\"~<>?" : " -=[]\\\\;'`,./")[usage - 0x2c];
    if (usage >= 0x54 && usage <= 0x57) return "/*-+"[usage - 0x54];
    if (usage >= 0x59 && usage <= 0x63) return "1234567890."[usage - 0x59];
    return 0;
}

SDL_Keymod keymod(uint8_t m) {
    int mod = SDL_KMOD_NONE;
    if (m & 0x01) mod |= SDL_KMOD_LCTRL;
    if (m & 0x02) mod |= SDL_KMOD_LSHIFT;
    if (m & 0x04) mod |= SDL_KMOD_LALT;
    if (m & 0x10) mod |= SDL_KMOD_RCTRL;
    if (m & 0x20) mod |= SDL_KMOD_RSHIFT;
    if (m & 0x40) mod |= SDL_KMOD_RALT;
    if (g_caps) mod |= SDL_KMOD_CAPS;
    return SDL_Keymod(mod);
}

void push_key(SDL_Window *window, uint16_t usage, bool down, bool repeat) {
    const SDL_Scancode scancode = SDL_Scancode(usage);
    SDL_Event e{};
    e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    e.key.scancode = scancode;
    e.key.key = SDL_GetKeyFromScancode(scancode, SDL_KMOD_NONE, true);
    e.key.mod = keymod(g_modifiers);
    // Alt+Enter is SDLDrv's fullscreen switch: the console has only the one mode.
    if (scancode == SDL_SCANCODE_RETURN) e.key.mod = SDL_Keymod(e.key.mod & ~SDL_KMOD_ALT);
    e.key.down = down;
    e.key.repeat = repeat;
    SDL_PushEvent(&e);
    // Typed text, only while a menu or the console reads it (SDLDrv turns SDL's text input on and off).
    const bool ctrl = (g_modifiers & 0x11) != 0, alt = (g_modifiers & 0x44) != 0;
    if (!down || ctrl || alt || !window || !SDL_TextInputActive(window)) return;
    const char c = typed(usage, (g_modifiers & 0x22) != 0, g_caps);
    if (!c) return;
    static char text[128][2];  // the event keeps the pointer until it is read
    char *slot = text[c & 127];
    slot[0] = c;
    SDL_Event t{};
    t.type = SDL_EVENT_TEXT_INPUT;
    t.text.text = slot;
    SDL_PushEvent(&t);
}

bool has(const uint16_t *set, uint16_t usage) {
    for (int i = 0; i < kKeys; i++)
        if (set[i] == usage) return true;
    return false;
}

// The keys that differ between the held set and this one, and the modifiers, which are keys to SDL too.
void take_keys(SDL_Window *window, const uint16_t *now, uint8_t modifiers) {
    const uint8_t changed = uint8_t(modifiers ^ g_modifiers);
    g_modifiers = modifiers;
    for (int bit = 0; bit < 8; bit++)
        if (changed >> bit & 1) push_key(window, uint16_t(0xe0 + bit), modifiers >> bit & 1, false);
    for (int i = 0; i < kKeys; i++) {
        const uint16_t u = g_held[i];
        if (u >= 0x04 && u < 0xe0 && !has(now, u)) {
            push_key(window, u, false, false);
            if (u == g_repeat) g_repeat = 0;
        }
    }
    for (int i = 0; i < kKeys; i++) {
        const uint16_t u = now[i];
        if (u >= 0x04 && u < 0xe0 && !has(g_held, u)) {
            if (u == SDL_SCANCODE_CAPSLOCK) g_caps = !g_caps;
            push_key(window, u, true, false);
            g_repeat = u;
            g_repeat_at = SDL_GetTicks() + kRepeatDelay;
        }
    }
    std::memcpy(g_held, now, sizeof g_held);
}

void poll_keyboard(SDL_Window *window) {
    static const uint16_t none[kKeys] = {};
    static KeyboardSample samples[kKeyboardReadings];
    const int count = sceKeyboardRead(g_keyboard, samples, kKeyboardReadings);
    for (int i = 0; i < count && i < kKeyboardReadings; i++) {
        const KeyboardSample &s = samples[i];
        if ((s.connected != 0) != g_keyboard_connected) {
            g_keyboard_connected = s.connected != 0;
            std::fprintf(stderr, "[ps5-kbm] keyboard %s\n", g_keyboard_connected ? "connected" : "disconnected");
        }
        const uint16_t *now = g_keyboard_connected ? s.usages : none;
        if (now[0] >= 1 && now[0] <= 3) continue;  // the keyboard's "too many keys" errors: keep the last state
        take_keys(window, now, g_keyboard_connected ? uint8_t(s.modifiers) : 0);
    }
    if (g_repeat && SDL_GetTicks() >= g_repeat_at) {
        push_key(window, g_repeat, true, true);
        g_repeat_at = SDL_GetTicks() + kRepeatEvery;
    }
}

}  // namespace

extern "C" void ut_ps5_kbm_poll(SDL_Window *window) {
    static bool opened = false;
    if (!opened) {
        opened = true;
        open_devices();
    }
    if (g_mouse >= 0) poll_mouse();
    if (g_keyboard >= 0) poll_keyboard(window);
}

// A real keyboard is there: text fields need no on-screen one.
extern "C" int ut_ps5_kbm_keyboard(void) { return g_keyboard_connected ? 1 : 0; }
