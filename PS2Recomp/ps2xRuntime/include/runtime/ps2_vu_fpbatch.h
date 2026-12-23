#pragma once

#include <cstdint>
#include <xmmintrin.h>

namespace ps2x::vu_fpbatch
{
    inline thread_local uint32_t t_depth = 0u;
    inline thread_local uint64_t t_savedCsr = 0u;
    inline thread_local bool t_changedCsr = false;

    inline bool isActive() noexcept
    {
        return t_depth != 0u;
    }

    struct ScopedBatch
    {
        ScopedBatch() noexcept
        {
            if (t_depth++ == 0u)
            {
                constexpr uint64_t kRoundMask = 0x6000u;
                constexpr uint64_t kRoundZero = 0x6000u;
                constexpr uint64_t kFlushZero = 0x8040u;
                const uint64_t cur = static_cast<uint64_t>(_mm_getcsr());
                const uint64_t want = (cur & ~kRoundMask) | kRoundZero | kFlushZero;
                t_savedCsr = cur;
                t_changedCsr = (want != cur);
                if (t_changedCsr)
                {
                    _mm_setcsr(static_cast<unsigned int>(want));
                }
            }
        }

        ~ScopedBatch() noexcept
        {
            if (t_depth > 0u && --t_depth == 0u)
            {
                if (t_changedCsr)
                {
                    _mm_setcsr(static_cast<unsigned int>(t_savedCsr));
                    t_changedCsr = false;
                }
            }
        }

        ScopedBatch(const ScopedBatch &) = delete;
        ScopedBatch &operator=(const ScopedBatch &) = delete;
    };
} // namespace ps2x::vu_fpbatch
