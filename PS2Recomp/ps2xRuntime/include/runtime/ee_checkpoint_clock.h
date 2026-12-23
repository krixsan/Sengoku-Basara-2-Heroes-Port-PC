#ifndef PS2_EE_CHECKPOINT_CLOCK_H
#define PS2_EE_CHECKPOINT_CLOCK_H

#include <atomic>
#include <cstdint>

#include "runtime/ps2_inline.h"

struct alignas(64) EeCheckpointClock
{
    uint64_t eeCycle = 0;
    uint64_t quietCycles = 0;
    uint64_t deferredCycles = 0;
    std::atomic<bool> checkpointPending{false};
    std::atomic<bool> limitsChanged{true};

    [[nodiscard]] PS2_FORCEINLINE bool advanceQuiet(uint32_t cycles) noexcept
    {
        const uint64_t elapsed = cycles > 1u ? cycles : 1u;
        if (elapsed >= quietCycles ||
            checkpointPending.load(std::memory_order_relaxed) ||
            limitsChanged.load(std::memory_order_relaxed))
        {
            return false;
        }
        quietCycles -= elapsed;
        eeCycle += elapsed;
        deferredCycles += elapsed;
        return true;
    }
};

#endif // PS2_EE_CHECKPOINT_CLOCK_H
