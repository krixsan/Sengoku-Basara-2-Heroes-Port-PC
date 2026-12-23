#pragma once

#include <cstddef>
#include <cstdint>

namespace ps2x::iop
{
    // 48 kHz interleaved stereo int16 samples produced by the emulated SPU2. The IOP pushes them as
    // emulated time advances; the host audio output pulls them. Returns the frames copied (the rest
    // of `dst` is left untouched).
    size_t readAudioFrames(int16_t *dst, size_t frames);
    size_t queuedAudioFrames();
}
