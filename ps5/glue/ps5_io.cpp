// The console's controller and sound for the title.
//  - Controller: scePad is polled on a thread and mirrored into an SDL virtual gamepad, which the
//    game opens like any joystick (it takes the first one SDL lists).
//  - Sound: SDL's dummy audio driver (patch 0004) hands every mixed block to ut_ps5_audio_play,
//    which writes it to the console's main audio output (48 kHz, 16-bit stereo).
// No SDK header declares these calls; the declarations and the pad sample layout are the ones
// ps5_console.cpp (DiRT2-PS5) and mihawk-99/PS5_VulkanTemplate run with.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstdarg>
#include <cstring>
#include <ctime>
#include <string>

#include <pthread.h>
#include <unistd.h>

#include <SDL3/SDL.h>

extern "C" {
int sceSystemServiceHideSplashScreen(void);
int sceUserServiceInitialize(const void *params);
int sceUserServiceGetInitialUser(int32_t *user_id);
int scePadInit(void);
int scePadOpen(int32_t user_id, int32_t port_type, int32_t index, const void *params);
int scePadGetHandle(int32_t user_id, int32_t port_type, int32_t index);
int scePadRead(int32_t handle, void *samples, int32_t capacity);
int sceAudioOutInit(void);
int sceAudioOutOpen(int32_t user, int32_t type, int32_t index, uint32_t grain, uint32_t rate, uint32_t format);
int sceAudioOutOutput(int32_t port, const void *samples);
int sceKernelUsleep(uint32_t microseconds);
const char *ut_ps5_data_dir(void);
}

namespace {


// Everything goes to ut99.log while the port is brought up on hardware (create data/quiet to keep problems only).
bool log_wanted(const char *text) {
    static const bool quiet = std::getenv("UT99_QUIET") != nullptr;
    if (!quiet) return true;
    for (const char *word : {"fail", "no ", "missing", "disabled", "error", "software renderer"})
        if (std::strstr(text, word)) return true;
    return false;
}

void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void note(const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (!log_wanted(line)) return;
    std::fprintf(stderr, "[ps5-io] %s\n", line);
}

// ---- sound
constexpr int kGrain = 256;
constexpr int kAudioAlreadyInitialised = int(0x8026000e);
int32_t g_port = -1;
int g_peak = 0, g_blocks = 0, g_out_errors = 0;
bool g_audio_failed = false;

bool audio_open() {
    if (g_port >= 0) return true;
    if (g_audio_failed) return false;
    const int init = sceAudioOutInit();
    if (init < 0 && init != kAudioAlreadyInitialised) {
        note("sceAudioOutInit failed: 0x%08x", unsigned(init));
        g_audio_failed = true;
        return false;
    }
    const int32_t port = sceAudioOutOpen(0xff, 0, 0, kGrain, 48000, 1);  // system user's main port, S16 stereo
    if (port < 0) {
        note("sceAudioOutOpen failed: 0x%08x", unsigned(port));
        g_audio_failed = true;
        return false;
    }
    g_port = port;
    note("sound output open: 48 kHz stereo, port %d", int(port));
    return true;
}

// ---- controller
struct Sample {
    uint32_t buttons;
    uint8_t left_x, left_y, right_x, right_y, l2, r2;
    uint8_t reserved[66];
    int32_t connected;
    uint64_t timestamp_us;
    uint8_t extension[16];
    uint8_t connected_count;
    uint8_t remaining[15];
};
static_assert(sizeof(Sample) == 120, "the console's pad samples are 120 bytes");
static_assert(offsetof(Sample, connected) == 0x4c, "connection state sits at 0x4c");
constexpr uint32_t kIntercepted = 0x80000000u;

}  // namespace
extern "C" volatile int ut_ps5_overlay = 0;
extern "C" int ut_ps5_kb_active(void);  // ps5_keyboard.cpp
namespace {


enum : uint32_t {
    L3 = 0x2, R3 = 0x4, OPTIONS = 0x8, UP = 0x10, RIGHT = 0x20, DOWN = 0x40, LEFT = 0x80,
    L1 = 0x400, R1 = 0x800, TRIANGLE = 0x1000, CIRCLE = 0x2000, CROSS = 0x4000, SQUARE = 0x8000,
    TOUCHPAD = 0x100000,
};

SDL_Joystick *g_virtual = nullptr;

int16_t stick(uint8_t v) {
    const int s = (int(v) - 128) * 256;
    return int16_t(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
}

void *pad_main(void *) {
    (void)sceUserServiceInitialize(nullptr);
    if (scePadInit() < 0) {
        note("scePadInit failed");
        return nullptr;
    }
    int32_t handle = -1;
    static Sample samples[16];
    uint32_t last_buttons = ~0u;
    bool was_connected = false;
    unsigned tick = 0;
    int r2_peak = 0, l2_peak = 0;
    time_t window = time(nullptr);
    for (;; sceKernelUsleep(4000)) {
        if (handle < 0) {
            if (tick++ % 250 != 0) continue;  // retry about once a second
            int32_t user = -1;
            if (sceUserServiceGetInitialUser(&user) < 0) continue;
            handle = scePadOpen(user, 0, 0, nullptr);
            if (handle < 0) handle = scePadGetHandle(user, 0, 0);
            if (handle >= 0) note("controller opened for user %d", int(user));
            continue;
        }
        const int count = scePadRead(handle, samples, 16);
        if (count <= 0) continue;
        const Sample &s = samples[count - 1];
        if (s.r2 > r2_peak) r2_peak = s.r2;
        if (s.l2 > l2_peak) l2_peak = s.l2;
        if (time(nullptr) - window >= 5) {  // peak trigger values of the last 5 s, when any was used
            r2_peak = l2_peak = 0;
            window = time(nullptr);
        }
        const bool connected = s.connected != 0 && !(s.buttons & kIntercepted);
        if (connected != was_connected) {
            was_connected = connected;
            note("controller %s", connected ? "connected" : "disconnected / taken by the system");
        }
        if (!g_virtual) continue;
        uint32_t b = connected ? s.buttons : 0;
        // L3 + R3 held for a second toggles the frame rate and frame time overlay; the two buttons stay out of the game until released.
        {
            static int combo_ms = 0;
            static bool combo_fired = false;
            if ((b & (L3 | R3)) == (L3 | R3)) {
                combo_ms += 4;
                if (combo_ms >= 1000 && !combo_fired) {
                    combo_fired = true;
                    ut_ps5_overlay = !ut_ps5_overlay;
                    note("L3 + R3 held: frame overlay %s", ut_ps5_overlay ? "on" : "off");
                }
            } else {
                combo_ms = 0;
                if (!(b & (L3 | R3))) combo_fired = false;
            }
            if (combo_fired) b &= ~(L3 | R3);
        }
        // Adrenaline combos: while L1 is held the d-pad stands in for the movement keys, so the game's own sequences
        // work (up up up up = speed, ...). L1 itself (previous weapon) is sent on release, and only if no direction was
        // pressed. The on-screen keyboard keeps the pad as it is.
        bool combo_entry = false;
        int16_t combo_x = 0, combo_y = 0;
        {
            static bool l1_held = false, l1_used = false;
            static int l1_pulse = 0;  // polls left of the delayed L1 press
            if (!connected) {
                l1_held = l1_used = false;
                l1_pulse = 0;
            } else if (!ut_ps5_kb_active()) {
                const bool l1 = (b & L1) != 0;
                if (l1 && (b & (UP | DOWN | LEFT | RIGHT))) l1_used = true;
                if (l1_held && !l1 && !l1_used) l1_pulse = 25;  // about 100 ms: long enough for a slow frame to see it
                l1_held = l1;
                if (!l1) l1_used = false;
                combo_entry = l1_used;
                if (combo_entry) {
                    combo_x = (b & RIGHT) ? 32767 : (b & LEFT) ? -32768 : 0;
                    combo_y = (b & DOWN) ? 32767 : (b & UP) ? -32768 : 0;
                    b &= ~(UP | DOWN | LEFT | RIGHT);
                }
                b &= ~L1;
                if (l1_pulse > 0) {
                    --l1_pulse;
                    b |= L1;
                }
            }
        }
        const auto btn = [&](int index, bool down) { SDL_SetJoystickVirtualButton(g_virtual, index, down ? 1 : 0); };
        btn(SDL_GAMEPAD_BUTTON_SOUTH, b & CROSS);
        btn(SDL_GAMEPAD_BUTTON_EAST, b & CIRCLE);
        btn(SDL_GAMEPAD_BUTTON_WEST, b & SQUARE);
        btn(SDL_GAMEPAD_BUTTON_NORTH, b & TRIANGLE);
        btn(SDL_GAMEPAD_BUTTON_BACK, b & TOUCHPAD);
        btn(SDL_GAMEPAD_BUTTON_START, b & OPTIONS);
        btn(SDL_GAMEPAD_BUTTON_LEFT_STICK, b & L3);
        btn(SDL_GAMEPAD_BUTTON_RIGHT_STICK, b & R3);
        btn(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, b & L1);
        btn(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, b & R1);
        btn(SDL_GAMEPAD_BUTTON_DPAD_UP, b & UP);
        btn(SDL_GAMEPAD_BUTTON_DPAD_DOWN, b & DOWN);
        btn(SDL_GAMEPAD_BUTTON_DPAD_LEFT, b & LEFT);
        btn(SDL_GAMEPAD_BUTTON_DPAD_RIGHT, b & RIGHT);
        const auto axis = [&](int index, int16_t v) { SDL_SetJoystickVirtualAxis(g_virtual, index, v); };
        axis(SDL_GAMEPAD_AXIS_LEFTX, combo_entry ? combo_x : connected ? stick(s.left_x) : 0);
        axis(SDL_GAMEPAD_AXIS_LEFTY, combo_entry ? combo_y : connected ? stick(s.left_y) : 0);
        axis(SDL_GAMEPAD_AXIS_RIGHTX, connected ? stick(s.right_x) : 0);
        axis(SDL_GAMEPAD_AXIS_RIGHTY, connected ? stick(s.right_y) : 0);
        // Triggers rest at the bottom of the axis range (a released trigger is -32768).
        axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, connected ? int16_t(int(s.l2) * 65535 / 255 - 32768) : -32768);
        axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, connected ? int16_t(int(s.r2) * 65535 / 255 - 32768) : -32768);
        if (b != last_buttons) last_buttons = b;
    }
    return nullptr;
}

}  // namespace

// One line in the log, for the Vulkan scene renderer.
extern "C" void ut_ps5_log(const char *text) { note("%s", text); }

// Called by SDL's dummy audio driver for each mixed block; blocks at the console's pace.
extern "C" void ut_ps5_audio_play(const void *frames, int count) {
    if (!audio_open()) {
        sceKernelUsleep(uint32_t(int64_t(count) * 1000000 / 48000));  // keep the game's clock moving
        return;
    }
    alignas(64) static int16_t block[kGrain * 2];
    const int16_t *src = static_cast<const int16_t *>(frames);
    for (int done = 0; done < count; done += kGrain) {
        const int n = count - done < kGrain ? count - done : kGrain;
        std::memcpy(block, src + done * 2, size_t(n) * 4);
        if (n < kGrain) std::memset(block + n * 2, 0, size_t(kGrain - n) * 4);
        for (int i = 0; i < kGrain * 2; i++) {
            const int v = block[i] < 0 ? -block[i] : block[i];
            if (v > g_peak) g_peak = v;
        }
        const int rc = sceAudioOutOutput(g_port, block);
        if (rc < 0) {
            if (g_out_errors++ < 5) note("sceAudioOutOutput failed: 0x%08x", unsigned(rc));
            sceKernelUsleep(5000);
        }
        ++g_blocks;
    }
}

// The shell keeps the launch background over the title's frames until this is called.
extern "C" void ut_ps5_hide_splash(void) {
    static bool done = false;
    if (done) return;
    done = true;
    note("splash dismissed: %d", sceSystemServiceHideSplashScreen());
}

// Called before the game starts: creates the virtual gamepad and the thread that feeds it.
extern "C" void ut_ps5_input_start(void) {
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (!SDL_InitSubSystem(SDL_INIT_JOYSTICK)) {
        note("SDL joystick init failed: %s", SDL_GetError());
        return;
    }
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    const SDL_JoystickID index = SDL_AttachVirtualJoystick(&desc);
    if (!index) {
        note("virtual joystick failed: %s", SDL_GetError());
        return;
    }
    g_virtual = SDL_OpenJoystick(index);
    if (g_virtual) {  // triggers rest at the bottom of the axis range
        SDL_SetJoystickVirtualAxis(g_virtual, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, -32768);
        SDL_SetJoystickVirtualAxis(g_virtual, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, -32768);
    }
    note("virtual gamepad attached (id %u, %s)", unsigned(index), g_virtual ? "opened" : "not opened");
    pthread_t thread;
    if (pthread_create(&thread, nullptr, pad_main, nullptr) != 0) note("no thread for the controller");
}

// ---- cost report (Core/Inc/Ps5Cost.h): time per name, summed over frames; game thread only ----------------------
#include <algorithm>
#include <ctime>
namespace {
struct CostEntry {
    const char *group;
    char name[40];
    double total, worst;
    unsigned calls;
};
CostEntry g_costs[1024];
}  // namespace

extern "C" double ut_ps5_ms(void) {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec * 1e-6;
}

extern "C" void ut_ps5_cost(const char *group, const char *name, double ms) {
    unsigned h = 2166136261u;
    for (const char *p = group; *p; ++p) h = (h ^ (unsigned char)*p) * 16777619u;
    for (const char *p = name; *p; ++p) h = (h ^ (unsigned char)*p) * 16777619u;
    for (unsigned probe = 0; probe < 1024; ++probe) {
        CostEntry &e = g_costs[(h + probe) & 1023];
        if (!e.group) {
            e.group = group;
            std::snprintf(e.name, sizeof e.name, "%s", name);
        } else if (std::strcmp(e.group, group) || std::strncmp(e.name, name, sizeof e.name - 1)) {
            continue;
        }
        e.total += ms;
        e.worst = std::max(e.worst, ms);
        ++e.calls;
        return;
    }
}

extern "C" void ut_ps5_cost_report(int frames) {
    static const char *groups[] = {"phase", "draw", "emitter", "gl", "tick"};
    for (const char *group : groups) {
        CostEntry *list[1024];
        int n = 0;
        for (CostEntry &e : g_costs)
            if (e.group && !std::strcmp(e.group, group) && e.calls) list[n++] = &e;
        std::sort(list, list + n, [](const CostEntry *a, const CostEntry *b) { return a->total > b->total; });
        std::fprintf(stderr, "[ps5-cost] %s (ms a frame, calls a frame, worst call):", group);
        for (int i = 0; i < n && i < 10; ++i)
            std::fprintf(stderr, " %s %.2f x%.0f w%.0f;", list[i]->name, list[i]->total / frames, double(list[i]->calls) / frames, list[i]->worst);
        std::fprintf(stderr, "\n");
    }
    for (CostEntry &e : g_costs) e.total = e.worst = 0, e.calls = 0;
}
