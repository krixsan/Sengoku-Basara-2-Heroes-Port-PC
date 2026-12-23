#pragma once

#include <cstddef>
#include <cstdint>

namespace ps2x::audio
{
    // Dedicated event-driven Win32 WASAPI 48 kHz stereo output thread with prebuffer
    // hysteresis and smooth fade-out on underrun to avoid hard zero-gap audio clicks.
    class WasapiOutput
    {
    public:
        using PullFramesFn = size_t (*)(int16_t *dst, size_t maxFrames, void *user);
        using QueuedFramesFn = size_t (*)(void *user);

        WasapiOutput() = default;
        ~WasapiOutput();
        WasapiOutput(const WasapiOutput &) = delete;
        WasapiOutput &operator=(const WasapiOutput &) = delete;

        bool start(PullFramesFn pullFn, QueuedFramesFn queuedFn, void *user);
        void stop();

    private:
        struct Impl;
        Impl *m_impl = nullptr;
    };

    // Level 0 = normal, 1 = ABOVE_NORMAL, >=2 = HIGHEST (Windows SetThreadPriority).
    void boostCurrentThreadPriority(int level);
}
