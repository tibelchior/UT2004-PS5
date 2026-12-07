#!/usr/bin/env python3
"""PS5 patch for openal-soft 1.24.x (idempotent): the Null backend renders 48 kHz S16 stereo blocks and hands them to
ut_ps5_audio_play (ps5_io.cpp -> sceAudioOut), which blocks at the console's pace."""
import sys, pathlib
p = pathlib.Path(sys.argv[1]) / "alc/backends/null.cpp"
s = p.read_text()
if "ut_ps5_audio_play" in s:
    sys.exit(0)
a = s.index("int NullBackend::mixerProc()")
b = s.index("void NullBackend::open(")
new_proc = '''extern "C" void ut_ps5_audio_play(const void *frames, int count) __attribute__((weak));

int NullBackend::mixerProc()
{
    SetRTPriority();
    althrd_setname(GetMixerThreadName());
    const uint update = mDevice->mUpdateSize;
    std::vector<int16_t> block(size_t{update} * 2);
    auto start = std::chrono::steady_clock::now();
    int64_t done{0};
    while(!mKillNow.load(std::memory_order_acquire) && mDevice->Connected.load(std::memory_order_acquire))
    {
        mDevice->renderSamples(block.data(), update, 2);
        if(ut_ps5_audio_play)
            ut_ps5_audio_play(block.data(), static_cast<int>(update));
        else
        {   /* no console output: keep real time */
            done += update;
            std::this_thread::sleep_until(start + std::chrono::nanoseconds{done*1000000000ll/mDevice->mSampleRate});
        }
    }
    return 0;
}


'''
s = s[:a] + new_proc + s[b:]
s = s.replace('''bool NullBackend::reset()
{
''', '''bool NullBackend::reset()
{
    mDevice->FmtChans = DevFmtStereo;
    mDevice->FmtType = DevFmtShort;
    mDevice->mSampleRate = 48000;
    mDevice->mUpdateSize = 1024;
    mDevice->mBufferSize = 2048;
''', 1)
s = s.replace("#include <thread>", "#include <thread>\n#include <vector>", 1)
p.write_text(s)
