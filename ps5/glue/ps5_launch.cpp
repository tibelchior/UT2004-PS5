// Launch glue for the installed title. The console mounts the title folder as /app0:
//   /app0/UnrealTournament/  the PC game's files (System, Maps, Textures, Sounds, Music), read only
//   /app0/data/              everything the port writes: ini files, ut2k4.log (the one log: launcher, engine, renderer,
//                            presenter, controller, sound; the previous run is ut2k4.prev.log), saves, cache
// If /app0/data cannot be written, /data/ut99 is used instead. The engine runs with that folder's System/ as its working
// directory; its ini Paths point at the read-only game folder (see tools/container/title.sh).
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <exception>
#include <cstdlib>
#include <array>
#include <map>
#include <signal.h>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>
#include <cctype>
#include <fstream>
#include <sstream>
#include <system_error>

#include <SDL3/SDL.h>

#include <fcntl.h>
#include <pthread.h>
#include <ucontext.h>
#include <sys/stat.h>
#include <unistd.h>
#include <sys/resource.h>

extern "C" int ut2004_main(int argc, char **argv);
extern "C" void ut_ps5_present(const void *pixels, int width, int height, int pitch);
#include "glesvk.h"
extern "C" int sceSystemServiceLoadExec(const char *path, char *const argv[]);
extern "C" void ut_ps5_log(const char *text);
extern "C" void ut_ps5_input_start(void);

namespace {
std::string g_data = "/app0/data";

bool writable(const std::string &dir) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::string probe = dir + "/.write-test";
    if (FILE *f = std::fopen(probe.c_str(), "w")) {
        std::fclose(f);
        std::remove(probe.c_str());
        return true;
    }
    return false;
}


// Profiles are saved to <data>/.ut2004/Saves (../Saves from the base directory). Builds up to 1.0.0 wrote an ini that
// looked for them in the game folder: a saved profile was not loaded again, and creating it anew stopped the game.
void fix_save_path(const std::string &ini) {
    std::string text;
    if (FILE *f = std::fopen(ini.c_str(), "rb")) {
        char buf[8192];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
        std::fclose(f);
    }
    const std::string wrong = "Paths=/app0/UT2004/Saves/*.uvx", right = "Paths=../Saves/*.uvx";
    const size_t at = text.find(wrong);
    if (at == std::string::npos) return;
    text.replace(at, wrong.size(), right);
    if (FILE *f = std::fopen(ini.c_str(), "wb")) {
        std::fwrite(text.data(), 1, text.size(), f);
        std::fclose(f);
        std::fprintf(stderr, "[ps5-launch] profile folder fixed in %s\n", ini.c_str());
    }
}

// Sets key=value in [section] of an ini when the key is missing or empty (a value the player set is kept).
// Replacement game files: anything under <data>/override/<Maps|Textures|...> is used instead of the file of the same
// name in the game folder. The engine takes the first match in its Paths list, so the override folders go first.
void apply_overrides(const std::string &ini) {
    std::string text;
    if (FILE *f = std::fopen(ini.c_str(), "rb")) {
        char buf[8192];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
        std::fclose(f);
    }
    if (text.empty()) return;
    const std::string eol = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    const struct { const char *dir, *ext; } kinds[] = {{"System", "u"},        {"Maps", "ut2"},       {"Textures", "utx"},
                                                      {"Sounds", "uax"},      {"Music", "umx"},      {"StaticMeshes", "usx"},
                                                      {"Animations", "ukx"}};
    std::string wanted;
    std::error_code ec;
    for (const auto &k : kinds) {
        const std::string dir = g_data + "/override/" + k.dir;
        if (!std::filesystem::is_directory(dir, ec)) continue;
        wanted += "Paths=" + dir + "/*." + k.ext + eol;
        std::fprintf(stderr, "[ps5-launch] override folder %s\n", dir.c_str());
    }
    std::string out;
    bool inserted = false;
    for (size_t pos = 0; pos < text.size();) {
        size_t end = text.find('\n', pos);
        end = end == std::string::npos ? text.size() : end + 1;
        const std::string line = text.substr(pos, end - pos);
        pos = end;
        const bool is_path = line.rfind("Paths=", 0) == 0;
        if (is_path && line.find("/override/") != std::string::npos) continue;  // last run's lines
        if (is_path && !inserted) {
            out += wanted;
            inserted = true;
        }
        out += line;
    }
    if (out == text) return;
    if (FILE *f = std::fopen(ini.c_str(), "wb")) {
        std::fwrite(out.data(), 1, out.size(), f);
        std::fclose(f);
    }
}

void ini_default(const std::string &path, const char *section, const char *key, const char *value, bool force = false) {
    std::string text;
    if (FILE *f = std::fopen(path.c_str(), "rb")) {
        char buf[8192];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
        std::fclose(f);
    }
    const bool crlf = text.find("\r\n") != std::string::npos;
    std::vector<std::string> lines;
    for (size_t pos = 0; pos < text.size();) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(pos, end - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
        pos = end + 1;
    }
    const auto lower = [](std::string v) { for (char &ch : v) ch = char(std::tolower((unsigned char)ch)); return v; };
    const auto trim = [](std::string v) {
        while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.pop_back();
        size_t a = 0;
        while (a < v.size() && (v[a] == ' ' || v[a] == '\t')) a++;
        return v.substr(a);
    };
    const std::string header = lower(std::string("[") + section + "]");
    const std::string prefix = lower(std::string(key) + "=");
    const std::string entry = std::string(key) + "=" + value;
    size_t at = lines.size();
    bool changed = false;
    for (size_t i = 0; i < lines.size(); i++)
        if (lower(trim(lines[i])) == header) { at = i; break; }
    if (at == lines.size()) {
        if (!lines.empty() && !lines.back().empty()) lines.push_back("");
        lines.push_back(std::string("[") + section + "]");
        lines.push_back(entry);
        changed = true;
    } else {
        size_t j = at + 1;
        bool found = false;
        for (; j < lines.size() && trim(lines[j]).rfind("[", 0) != 0; j++) {
            const std::string t = lower(trim(lines[j]));
            if (t.rfind(prefix, 0) == 0) {
                found = true;
                if (force || trim(lines[j].substr(lines[j].find('=') + 1)).empty()) { if (lines[j] != entry) { lines[j] = entry; changed = true; } }
                break;
            }
        }
        if (!found) { lines.insert(lines.begin() + long(at) + 1, entry); changed = true; }
    }
    if (!changed) return;
    std::string out;
    for (const std::string &l : lines) out += l + (crlf ? "\r\n" : "\n");
    if (FILE *f = std::fopen(path.c_str(), "wb")) {
        std::fwrite(out.data(), 1, out.size(), f);
        std::fclose(f);
        std::fprintf(stderr, "[ps5-launch] ini: set [%s] %s\n", section, entry.c_str());
    } else {
        std::fprintf(stderr, "[ps5-launch] ERROR: cannot write %s: errno %d\n", path.c_str(), errno);
    }
}

int g_copied = 0, g_copy_failed = 0;

// Plain stdio copy: std::filesystem::copy_file needs system calls the console may not offer.
void copy_if_missing(const std::string &from, const std::string &to) {
    std::error_code ec;
    if (std::filesystem::exists(to, ec)) return;
    FILE *in = std::fopen(from.c_str(), "rb");
    if (!in) {
        std::fprintf(stderr, "[ps5-launch] ERROR: cannot read %s: errno %d\n", from.c_str(), errno);
        g_copy_failed++;
        return;
    }
    FILE *out = std::fopen(to.c_str(), "wb");
    if (!out) {
        std::fprintf(stderr, "[ps5-launch] ERROR: cannot write %s: errno %d\n", to.c_str(), errno);
        std::fclose(in);
        g_copy_failed++;
        return;
    }
    char buf[65536];
    size_t n;
    bool ok = true;
    while ((n = std::fread(buf, 1, sizeof buf, in)) > 0)
        if (std::fwrite(buf, 1, n, out) != n) { ok = false; break; }
    std::fclose(in);
    if (std::fclose(out) != 0) ok = false;
    if (ok) g_copied++;
    else {
        std::fprintf(stderr, "[ps5-launch] ERROR: copy to %s failed: errno %d\n", to.c_str(), errno);
        std::remove(to.c_str());
        g_copy_failed++;
    }
}

// One log for everything. stdout and stderr (engine log lines, glue notes, library messages) are
// appended to <data>/ut2k4.log from the first instruction on; the previous run is kept as ut2k4.prev.log.
void open_log() {
    const std::string log = g_data + "/ut2k4.log";
    std::rename(log.c_str(), (g_data + "/ut2k4.prev.log").c_str());
    // A title's stderr is not a file descriptor to dup2 onto (that left the log empty): reopen the
    // streams themselves on the file, line buffered so a crash keeps everything before it.
    if (!std::freopen(log.c_str(), "a", stderr)) return;
    setvbuf(stderr, nullptr, _IOLBF, 0);
    if (std::freopen(log.c_str(), "a", stdout)) setvbuf(stdout, nullptr, _IOLBF, 0);
    setenv("UT2004_LOG_STDERR", "1", 1);
    // OpenAL Soft leaves its Null backend out of the default search, and it is the one feeding sceAudioOut.
    setenv("ALSOFT_DRIVERS", "null", 1);
    // Compiled GPU pipelines are kept between runs (glesvk_gl.cpp), so effects hitch only the first time they appear.
    setenv("GLESVK_PIPELINE_CACHE", (g_data + "/pipeline.cache").c_str(), 1);
}


// Ending the process from inside makes the console report an error; asking the system to close the title is how a
// game quits. Called on the normal return and from exit() (the engine calls it on some paths).
static void close_title(int code = 0)
{
    static bool done = false;
    if (done) return;
    done = true;
    std::fprintf(stderr, "[ps5-launch] game finished, asking the system to close the title\n");
    std::fflush(nullptr);
    usleep(500 * 1000);
    const int rc = sceSystemServiceLoadExec("exit", nullptr);
    std::fprintf(stderr, "[ps5] the system did not close the title: %d\n", rc);
    usleep(1500 * 1000);
    (void)code;
}
static void close_title() { close_title(0); }

extern "C" const char *ut_ps5_game_dir(void);


// A sampling profiler for the game thread: a helper thread signals it every millisecond and the handler notes where it was.
// The engine asks for a report with the top addresses every few hundred frames; look them up with addr2line in the linked eboot.elf.
}  // namespace
extern "C" const char *ut_ps5_game_dir(void);
namespace prof {
constexpr int kMax = 16384;
volatile unsigned long g_rip[kMax];
volatile unsigned long g_chain[kMax][5];  // return addresses found on the stack (the byte before is a call), innermost first
volatile unsigned long g_caller[kMax];  // for a sample inside a system library: the first return address in the title's code, from the stack
volatile int g_n = 0;
pthread_t g_target;
void on_signal(int, siginfo_t *, void *ctx) {
    const ucontext_t *uc = static_cast<const ucontext_t *>(ctx);
    const int i = g_n;
    if (uc && i < kMax) {
        g_rip[i] = (unsigned long)uc->uc_mcontext.mc_rip;
        unsigned long caller = 0;
        const unsigned long *sp = reinterpret_cast<const unsigned long *>(uc->uc_mcontext.mc_rsp);
        for (int k = 0; k < 64 && !caller; k++)
            if (sp[k] >= 0x400000UL && sp[k] < 0x1400000UL) caller = sp[k];
        g_caller[i] = caller;
        int found = 0;
        for (int k = 0; k < 160 && found < 5; k++) {
            const unsigned long w = sp[k];
            if (w >= 0x400010UL && w < 0x1400000UL && *reinterpret_cast<const unsigned char *>(w - 5) == 0xE8) g_chain[i][found++] = w;
        }
        while (found < 5) g_chain[i][found++] = 0;
        g_n = i + 1;
    }
}
void *sampler(void *) {
    for (;;) { usleep(1000); pthread_kill(g_target, SIGUSR2); }
    return nullptr;
}
}  // namespace prof

extern "C" void ut_ps5_prof_start(void) {
    static bool started = false;
    if (started) return;
    started = true;
    prof::g_target = pthread_self();
    struct sigaction sa = {};
    sa.sa_sigaction = prof::on_signal;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGUSR2, &sa, nullptr);
    pthread_t t;
    pthread_create(&t, nullptr, prof::sampler, nullptr);
    pthread_detach(t);
}

extern "C" void ut_ps5_prof_reset(void) { prof::g_n = 0; }

// Every slow tick adds its samples to running totals; the totals are printed every 12 slow ticks:
//  - by code address (32-byte buckets), where the time is spent
//  - by the innermost call site on the stack, which function is being run
//  - by the three innermost call sites together, the path to it
extern "C" void ut_ps5_prof_dump(void) {
    static std::map<unsigned long, int> byRip, byCaller;
    static std::map<std::array<unsigned long, 3>, int> byPath;
    static int total = 0, calls = 0;
    const int n = prof::g_n;
    for (int i = 0; i < n; i++) {
        const unsigned long r = prof::g_rip[i];
        const bool inTitle = r >= 0x400000UL && r < 0x1400000UL;
        byRip[inTitle ? (r & ~0x1fUL) : 1UL]++;
        // for a sample inside the title's code the innermost call site is the chain's first entry
        byCaller[(unsigned long)prof::g_chain[i][0]]++;
        byPath[{(unsigned long)prof::g_chain[i][0], (unsigned long)prof::g_chain[i][1], (unsigned long)prof::g_chain[i][2]}]++;
        total++;
    }
    if (++calls < 12) return;
    calls = 0;
    std::fprintf(stderr, "[ps5-prof] ---- %d samples in slow ticks, ref (ut_ps5_game_dir) %p\n", total, (void *)&ut_ps5_game_dir);
    auto topn = [](const auto &m, const char *tag, size_t limit, auto print) {
        std::vector<std::pair<int, typename std::decay<decltype(m.begin()->first)>::type>> v;
        for (auto &kv : m) v.push_back({kv.second, kv.first});
        std::sort(v.begin(), v.end(), [](const auto &x, const auto &y) { return x.first > y.first; });
        for (size_t i = 0; i < v.size() && i < limit; i++) print(tag, v[i].first, v[i].second);
    };
    topn(byRip, "rip", 20, [](const char *t, int c, unsigned long k) { std::fprintf(stderr, "[ps5-prof] %s %5d %lx\n", t, c, k); });
    topn(byCaller, "fn", 20, [](const char *t, int c, unsigned long k) { std::fprintf(stderr, "[ps5-prof] %s %5d %lx\n", t, c, k); });
    topn(byPath, "path", 20, [](const char *t, int c, const std::array<unsigned long, 3> &k) { std::fprintf(stderr, "[ps5-prof] %s %5d %lx %lx %lx\n", t, c, k[0], k[1], k[2]); });
    byRip.clear(); byCaller.clear(); byPath.clear(); total = 0;
}

namespace {

void crash(int sig, siginfo_t *info, void *ctx) {
    char text[256];
    const ucontext_t *uc = static_cast<const ucontext_t *>(ctx);
    // rip - base of a known function = offset to look up in the linked eboot.elf (nm / addr2line).
    const int n = std::snprintf(text, sizeof text,
        "\n[ps5-launch] CRASH: signal %d, fault address %p, code %d, rip %p, rsp %p, ref (ut_ps5_game_dir) %p\n", sig,
        info ? info->si_addr : nullptr, info ? info->si_code : 0, uc ? (void *)uc->uc_mcontext.mc_rip : nullptr,
        uc ? (void *)uc->uc_mcontext.mc_rsp : nullptr, (void *)&ut_ps5_game_dir);
    if (n > 0) (void)!write(fileno(stderr), text, size_t(n));
    // Words at the top of the stack: the return address of the bad call is among the first (look them up
    // with nm / addr2line in the linked eboot.elf; code lives at 0x400000 and up).
    if (uc) {
        const unsigned long *sp = reinterpret_cast<const unsigned long *>(uc->uc_mcontext.mc_rsp);
        for (int i = 0; i < 48; i++) {
            const int m = std::snprintf(text, sizeof text, "[ps5-launch] stack[%d] %lx\n", i, sp[i]);
            if (m > 0) (void)!write(fileno(stderr), text, size_t(m));
        }
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

void install_crash_handlers() {
    struct sigaction sa = {};
    sa.sa_sigaction = crash;
    sa.sa_flags = SA_SIGINFO;
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) sigaction(sig, &sa, nullptr);
    std::set_terminate([] {
        std::fprintf(stderr, "[ps5-launch] CRASH: uncaught C++ exception, terminating\n");
        std::abort();
    });
}
}  // namespace

// The console's getcwd() jumps to a bad address (crash at the engine's first call), and chdir() into the
// writable folder is refused. The title has no working directory to report, so the link wraps getcwd
// (--wrap=getcwd): it answers with the engine's base directory (data folder + /System).
extern "C" char *__wrap_getcwd(char *buf, size_t size) {
    std::string dir = g_data + "/.ut2004/System";
    if (!buf) {
        buf = static_cast<char *>(std::malloc(dir.size() + 1));
        if (!buf) return nullptr;
    } else if (size < dir.size() + 1) {
        errno = ERANGE;
        return nullptr;
    }
    std::memcpy(buf, dir.c_str(), dir.size() + 1);
    return buf;
}

extern "C" const char *ut_ps5_game_dir(void) { return "/app0/UT2004"; }
extern "C" const char *ut_ps5_data_dir(void) { return g_data.c_str(); }

extern "C" int ut_ps5_present_image(void *image, int width, int height, void *user);  // ps5_present.cpp

// RGBA (top row first) from the GLES shim to the presenter's XRGB8888.
static void present_frame(const void *rgba, int w, int h, int stride, void *) {
    static std::vector<uint32_t> frame;
    frame.resize(size_t(w) * h);
    for (int y = 0; y < h; ++y) {
        const uint8_t *row = static_cast<const uint8_t *>(rgba) + size_t(y) * stride;
        uint32_t *out = &frame[size_t(y) * w];
        for (int x = 0; x < w; ++x) out[x] = uint32_t(row[x * 4 + 2]) | uint32_t(row[x * 4 + 1]) << 8 | uint32_t(row[x * 4]) << 16;
    }
    ut_ps5_present(frame.data(), w, h, w * 4);
}


// The console's video profile, written once into an existing UT2004.ini (a fresh one comes from Default.ini, see
// tools/make_ini.py): the render scale back at 100% and every effect on, the console has the power for them. The video menu changes them later.
static void apply_video_profile(const std::string &ini, const std::string &marker) {
    std::error_code ec;
    if (std::filesystem::exists(marker, ec) || !std::filesystem::exists(ini, ec)) return;
    std::ifstream in(ini, std::ios::binary);
    std::stringstream buf;
    buf << in.rdbuf();
    in.close();
    static const char *const wanted[][2] = {
        {"ResolutionScale", "100"}, {"AmbientOcclusion", "True"}, {"ContactShadows", "True"}, {"ScreenSpaceReflections", "True"},
        {"DepthOfField", "True"}, {"VolumetricFog", "True"}, {"GlobalIllumination", "True"},
    };
    std::string out, line;
    bool section = false;
    int changed = 0;
    std::istringstream lines(buf.str());
    while (std::getline(lines, line)) {
        std::string body = line;
        const bool cr = !body.empty() && body.back() == '\r';
        if (cr) body.pop_back();
        if (!body.empty() && body[0] == '[') section = body == "[OpenGLDrv.OpenGLRenderDevice]";
        if (section) {
            for (const auto &w : wanted) {
                const std::string key = std::string(w[0]) + "=";
                if (body.compare(0, key.size(), key) == 0 && body != key + w[1]) {
                    body = key + w[1];
                    ++changed;
                }
            }
        }
        out += body + (cr ? "\r\n" : "\n");
    }
    std::ofstream(ini, std::ios::binary | std::ios::trunc) << out;
    std::ofstream(marker) << "1\n";
    std::fprintf(stderr, "[ps5-launch] video profile applied to UT2004.ini (%d values changed)\n", changed);
}

// The title's entry point (app_crt.cpp calls "main", the link wraps it).
extern "C" int __wrap_main(int argc, char **argv) {
    if (!writable(g_data)) g_data = "/data/ut2004";
    std::error_code ec;
    std::filesystem::create_directories(g_data, ec);
    open_log();
    install_crash_handlers();
    const std::time_t now = std::time(nullptr);
    std::fprintf(stderr, "[ps5-launch] Unreal Tournament 2004 PS5 starting, %s", std::ctime(&now));
    std::fprintf(stderr, "[ps5-launch] data folder %s, game folder %s\n", g_data.c_str(), ut_ps5_game_dir());
    if (!std::filesystem::exists("/app0/UT2004/System", ec))
        std::fprintf(stderr, "[ps5-launch] ERROR: /app0/UT2004/System is missing (game files not copied?)\n");
    for (const char *sub : {".ut2004/System", ".ut2004/Save", ".ut2004/Scripts", ".cache/ut2004"}) {
        std::filesystem::create_directories(g_data + "/" + sub, ec);
        if (ec) std::fprintf(stderr, "[ps5-launch] ERROR: cannot create %s/%s: %s\n", g_data.c_str(), sub, ec.message().c_str());
        ec.clear();
    }
    // First run: the ini the port ships (its Paths point at /app0/UT2004), then the game's small support files
    // (localisation, ...), so the working directory has everything the engine reads relative to System/.
    for (const char *ini : {"Default.ini", "DefUser.ini"})
        copy_if_missing(std::string("/app0/port/System/") + ini, g_data + "/.ut2004/System/" + ini);
    {   // Runs that failed to write (too many open files) left a short list behind; the engine then exported every map again.
        const std::string seed = "/app0/port/Scripts/CacheRecords.ucl", have = g_data + "/.ut2004/Scripts/CacheRecords.ucl";
        std::error_code e1, e2;
        const auto a = std::filesystem::file_size(seed, e1), b = std::filesystem::file_size(have, e2);
        std::fprintf(stderr, "[ps5-launch] CacheRecords.ucl: seed %llu bytes, current %llu\n", (unsigned long long)(e1 ? 0 : a), (unsigned long long)(e2 ? 0 : b));
        if (!e1 && !e2 && b < a) std::filesystem::remove(have, e2);
    }
    copy_if_missing("/app0/port/Scripts/CacheRecords.ucl", g_data + "/.ut2004/Scripts/CacheRecords.ucl");
    for (const auto &entry : std::filesystem::directory_iterator("/app0/UT2004/System", ec)) {
        const std::string ext = entry.path().extension().string();
        if (ext == ".u" || ext == ".dll" || ext == ".exe" || ext == ".so" || ext == ".ucl") continue;
        copy_if_missing(entry.path().string(), g_data + "/.ut2004/System/" + entry.path().filename().string());
    }
    // Online play: the player's own CD key, as a one-line text file "cdkey" in the data folder (never logged).
    if (std::filesystem::exists(g_data + "/cdkey", ec)) {
        // std::filesystem::copy_file fails on the console: read and write it by hand
        bool ok = false;
        if (FILE *in = std::fopen((g_data + "/cdkey").c_str(), "rb")) {
            char key[128];
            const size_t n = std::fread(key, 1, sizeof key, in);
            std::fclose(in);
            if (FILE *out = std::fopen((g_data + "/.ut2004/System/cdkey").c_str(), "wb")) {
                ok = n > 0 && std::fwrite(key, 1, n, out) == n;
                ok = std::fclose(out) == 0 && ok;
            }
        }
        std::fprintf(stderr, "[ps5-launch] CD key file %s\n", ok ? "taken from the data folder" : "could not be copied");
    } else {
        std::fprintf(stderr, "[ps5-launch] no %s/cdkey: online play needs your CD key there\n", g_data.c_str());
    }
    apply_video_profile(g_data + "/.ut2004/System/UT2004.ini", g_data + "/.ut2004/System/ps5-video-profile-2");
    apply_overrides(g_data + "/.ut2004/System/UT2004.ini");
    fix_save_path(g_data + "/.ut2004/System/UT2004.ini");
    fix_save_path(g_data + "/.ut2004/System/Default.ini");
    // Online play. Packages downloaded from servers need a cache folder, which only the Windows build sets by itself.
    std::filesystem::create_directories(g_data + "/.ut2004/Cache", ec);
    ini_default(g_data + "/.ut2004/System/UT2004.ini", "Core.System", "CachePath", (g_data + "/.ut2004/Cache").c_str(), true);
    // The engine's own language files carry texts the retail ones lack (the download progress, for one): they win.
    for (const auto &entry : std::filesystem::directory_iterator("/app0/port/System", ec)) {
        if (entry.path().extension() != ".int") continue;
        const std::string to = g_data + "/.ut2004/System/" + entry.path().filename().string();
        std::remove(to.c_str());
        copy_if_missing(entry.path().string(), to);
    }
    // Output resolution: a file "output" in the data folder holding 1080, 1440 or 2160, default 1440 (the same file picks the display mode, ps5_present.cpp).
    {
        unsigned height = 1440;
        if (FILE *f = std::fopen((g_data + "/output").c_str(), "r")) {
            unsigned v = 0;
            if (std::fscanf(f, "%u", &v) == 1 && (v == 1080 || v == 1440 || v == 2160)) height = v;
            std::fclose(f);
        }
        const std::string ini = g_data + "/.ut2004/System/UT2004.ini";
        ini_default(ini, "SDLDrv.SDLClient", "WindowedViewportX", std::to_string(height * 16 / 9).c_str(), true);
        ini_default(ini, "SDLDrv.SDLClient", "WindowedViewportY", std::to_string(height).c_str(), true);
        std::fprintf(stderr, "[ps5-launch] output resolution %ux%u\n", height * 16 / 9, height);
    }
    std::fprintf(stderr, "[ps5-launch] support files copied to %s/.ut2004/System: %d new, %d failed\n", g_data.c_str(), g_copied, g_copy_failed);
    // The console has no window system: SDL's dummy video driver; frames come from the GLES shim (glesvk) and
    // go to the presenter (ps5_present.cpp); sound goes through OpenAL's patched Null backend (ps5_io.cpp).
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    glesvk_SetPresentCallback(present_frame, nullptr);
    glesvk_SetPresentImageCallback(ut_ps5_present_image, nullptr);
    if (std::filesystem::exists(g_data + "/quiet", ec)) setenv("UT2004_QUIET", "1", 1);
    // No chdir: the console refuses it for the writable folder (EPERM). The engine's base directory comes from
    // UT2004_BASEDIR (Core/Src/UnUnix.cpp appBaseDir).
    setenv("UT2004_BASEDIR", (g_data + "/.ut2004/System/").c_str(), 1);
    setenv("HOME", g_data.c_str(), 1);
    std::fprintf(stderr, "[ps5-launch] base directory %s/.ut2004/System/\n", g_data.c_str());
    for (const char *p : {"/app0/UT2004/System/Engine.u", "/app0/UT2004/Maps/DM-Rankin.ut2"})
        std::fprintf(stderr, "[ps5-launch] %s %s\n", p, std::filesystem::exists(p, ec) ? "present" : "MISSING");
    {   // The engine keeps every loaded package open.
        struct rlimit rl;
        if (getrlimit(RLIMIT_NOFILE, &rl) == 0) {
            std::fprintf(stderr, "[ps5-launch] file limit soft %lld hard %lld\n", (long long)rl.rlim_cur, (long long)rl.rlim_max);
            rl.rlim_cur = rl.rlim_max;
            setrlimit(RLIMIT_NOFILE, &rl);
            getrlimit(RLIMIT_NOFILE, &rl);
            std::fprintf(stderr, "[ps5-launch] file limit now %lld\n", (long long)rl.rlim_cur);
        }
    }
    {   // Open the display first thing: VideoOut was refused (0x80290001) when this came after the engine had started.
        void *vi, *vp, *vd, *vq;
        unsigned fam;
        std::fprintf(stderr, "[ps5-launch] early Vulkan/display init: %d\n", glesvk_GetVulkan(&vi, &vp, &vd, &vq, &fam));
    }
    ut_ps5_input_start();
    std::fprintf(stderr, "[ps5-launch] entering the engine\n");
    // The sampling profiler is off unless <data>/profile exists: a signal every millisecond is no way to start a game.
    { std::error_code pec; if (std::filesystem::exists(g_data + "/profile", pec)) ut_ps5_prof_start(); }
    std::atexit(close_title);
    const int code = ut2004_main(argc, argv);
    std::fprintf(stderr, "[ps5-launch] engine returned %d\n", code);
    close_title(code);
    _exit(code);
}
