#pragma once

#include <array>
#include <algorithm>
#include <cstdint>
#include <cstdlib>

namespace GSGL
{
    // Caps queued GPU frames via non-blocking/bounded ARB_sync fences without glFinish().
    class FrameLatencyCap
    {
    public:
        static constexpr uint32_t kMaxSlots = 8u;
        static constexpr uint64_t kWaitTimeoutNs = 50000000ull; // 50 ms safety cap

        void initFromEnv()
        {
            if (m_initialized)
                return;
            m_initialized = true;
            m_capFrames = 2u;
            if (const char *env = std::getenv("BASARA_GS_FRAME_LATENCY"); env && *env)
            {
                const int parsed = std::atoi(env);
                m_capFrames = static_cast<uint32_t>(std::clamp(parsed, 0, 4));
            }
        }

        uint32_t capFrames()
        {
            initFromEnv();
            return m_capFrames;
        }

        template <typename ApiT>
        void beforePresent(const ApiT &g)
        {
            initFromEnv();
            if (m_capFrames == 0u || !g.ClientWaitSync || !g.DeleteSync)
                return;

            constexpr unsigned int kSyncFlushCommandsBit = 0x00000001u;
            while (m_count >= m_capFrames)
            {
                using SyncT = decltype(g.FenceSync(0u, 0u));
                SyncT oldest = reinterpret_cast<SyncT>(m_fences[m_head]);
                if (oldest)
                {
                    g.ClientWaitSync(oldest, kSyncFlushCommandsBit, kWaitTimeoutNs);
                    g.DeleteSync(oldest);
                    m_fences[m_head] = nullptr;
                }
                m_head = (m_head + 1u) % kMaxSlots;
                --m_count;
            }
        }

        template <typename ApiT>
        void afterPresent(const ApiT &g)
        {
            initFromEnv();
            if (m_capFrames == 0u || !g.FenceSync)
                return;

            constexpr unsigned int kSyncGpuCommandsComplete = 0x9117u;
            auto fence = g.FenceSync(kSyncGpuCommandsComplete, 0u);
            if (!fence)
                return;

            if (m_count >= kMaxSlots)
            {
                if (g.DeleteSync && m_fences[m_head])
                    g.DeleteSync(reinterpret_cast<decltype(fence)>(m_fences[m_head]));
                m_fences[m_head] = nullptr;
                m_head = (m_head + 1u) % kMaxSlots;
                --m_count;
            }

            m_fences[m_tail] = reinterpret_cast<void *>(fence);
            m_tail = (m_tail + 1u) % kMaxSlots;
            ++m_count;
        }

        template <typename ApiT>
        void destroy(const ApiT &g)
        {
            for (uint32_t i = 0; i < m_count; ++i)
            {
                const uint32_t idx = (m_head + i) % kMaxSlots;
                if (m_fences[idx] && g.DeleteSync)
                {
                    using SyncT = decltype(g.FenceSync(0u, 0u));
                    g.DeleteSync(reinterpret_cast<SyncT>(m_fences[idx]));
                }
                m_fences[idx] = nullptr;
            }
            resetState();
        }

        void resetState()
        {
            m_fences.fill(nullptr);
            m_head = 0u;
            m_tail = 0u;
            m_count = 0u;
        }

    private:
        std::array<void *, kMaxSlots> m_fences{};
        uint32_t m_head = 0u;
        uint32_t m_tail = 0u;
        uint32_t m_count = 0u;
        uint32_t m_capFrames = 2u;
        bool m_initialized = false;
    };
} // namespace GSGL
