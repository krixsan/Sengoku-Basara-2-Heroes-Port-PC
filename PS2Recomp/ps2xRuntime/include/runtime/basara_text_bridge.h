#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace basara::text_bridge
{
    struct DrawTextCmd
    {
        uint32_t seq = 0;         // Monotonic non-zero ID; slot = seq & 1023u
        float ps2X = 0.0f;        // Virtual 512x448 coord
        float ps2Y = 0.0f;        // Virtual 512x448 coord
        float maxPs2W = 0.0f;     // 0 = unclamped
        float maxBoxPs2H = 0.0f;  // 0 = unclamped; >0 shrinks/condenses wrapped lines to stay within vertical box
        float fontPs2H = 18.0f;   // Desired cap height in virtual 448p px (pre-metric boost applied at draw)
        float horizScale = 1.0f;  // Natural PS2 X/Y squeeze factor (<= 1.0 condenses cleanly)
        uint8_t r = 242;
        uint8_t g = 238;
        uint8_t b = 229;
        uint8_t a = 255;
        bool centered = false;
        bool rightAligned = false;
        bool respectHud43 = true;
        bool isModal = false;
        bool isHeader = false;
        bool singleLineFit = false;
        bool centerBoxV = false;
        std::string text;
    };

    struct PoolSlot
    {
        uint32_t seq = 0;
        bool consumedInGs = false;
        DrawTextCmd cmd;
    };

    struct BridgeState
    {
        static constexpr size_t kPoolSize = 1024u;
        std::mutex mutex;
        std::array<PoolSlot, kPoolSize> pool{};
        std::atomic<uint32_t> nextSeq{1u};
        std::atomic<bool> gsRendererActive{false};
        std::atomic<uint64_t> lastGsDrawFrame{0u};
        std::atomic<uint64_t> gsPresentCounter{0u};
    };

    inline BridgeState &state()
    {
        static BridgeState s;
        return s;
    }

    inline uint32_t enqueueCmd(DrawTextCmd cmd)
    {
        if (cmd.text.empty() || cmd.a == 0u)
            return 0u;
        auto &st = state();
        uint32_t seq = st.nextSeq.fetch_add(1u, std::memory_order_relaxed);
        if (seq == 0u)
            seq = st.nextSeq.fetch_add(1u, std::memory_order_relaxed);
        cmd.seq = seq;
        const size_t idx = static_cast<size_t>(seq) & (BridgeState::kPoolSize - 1u);
        std::lock_guard<std::mutex> lock(st.mutex);
        st.pool[idx].seq = seq;
        st.pool[idx].consumedInGs = false;
        st.pool[idx].cmd = std::move(cmd);
        return seq;
    }

    inline bool tryAcquireForGs(uint32_t slot, DrawTextCmd &outCmd)
    {
        auto &st = state();
        const size_t idx = static_cast<size_t>(slot) & (BridgeState::kPoolSize - 1u);
        std::lock_guard<std::mutex> lock(st.mutex);
        PoolSlot &s = st.pool[idx];
        if (s.seq == 0u || s.consumedInGs || s.cmd.text.empty())
            return false;
        s.consumedInGs = true;
        outCmd = s.cmd;
        return true;
    }

    inline void noteGsPresent(bool hasSentinelDraws) noexcept
    {
        auto &st = state();
        const uint64_t pres = st.gsPresentCounter.fetch_add(1u, std::memory_order_relaxed) + 1u;
        if (hasSentinelDraws)
        {
            st.lastGsDrawFrame.store(pres, std::memory_order_relaxed);
            st.gsRendererActive.store(true, std::memory_order_relaxed);
        }
        else if (pres > st.lastGsDrawFrame.load(std::memory_order_relaxed) + 12u)
        {
            // Keep active if OpenGL backend is alive; reset only when inactive for many frames.
        }
    }

    inline void setGsBackendReady(bool ready) noexcept
    {
        state().gsRendererActive.store(ready, std::memory_order_relaxed);
    }

    inline bool isGsRendererReady() noexcept
    {
        return state().gsRendererActive.load(std::memory_order_relaxed);
    }

    // Encode/decode 10-bit slot safely into PS2-safe [0..126] RGBA floats (never overflows 0..128 CLAMP).
    inline void encodeMarkerRgba(uint32_t seq, float outRgba[4]) noexcept
    {
        const uint32_t slot = seq & 1023u;
        const uint32_t hi = (slot >> 5u) & 31u;
        const uint32_t lo = slot & 31u;
        outRgba[0] = 122.0f;
        outRgba[1] = static_cast<float>(hi * 4u + 2u);
        outRgba[2] = static_cast<float>(lo * 4u + 2u);
        outRgba[3] = 0.0f;
    }

    inline bool tryDecodeMarkerRgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a, uint32_t &slotOut) noexcept
    {
        if (a != 0u)
            return false;
        // Support both 1:1 (122, 4k+2) and hypothetical >>1 (61, 2k+1) conversions cleanly
        if (r >= 120u && r <= 124u)
        {
            const uint32_t hi = std::min<uint32_t>(31u, static_cast<uint32_t>(g) >> 2u);
            const uint32_t lo = std::min<uint32_t>(31u, static_cast<uint32_t>(b) >> 2u);
            slotOut = (hi << 5u) | lo;
            return true;
        }
        if (r >= 60u && r <= 62u)
        {
            const uint32_t hi = std::min<uint32_t>(31u, static_cast<uint32_t>(g) >> 1u);
            const uint32_t lo = std::min<uint32_t>(31u, static_cast<uint32_t>(b) >> 1u);
            slotOut = (hi << 5u) | lo;
            return true;
        }
        return false;
    }

    inline uint32_t nextUtf8(const std::string &s, size_t &i) noexcept
    {
        if (i >= s.size())
            return 0u;
        const unsigned char c0 = static_cast<unsigned char>(s[i++]);
        if (c0 < 0x80u)
            return c0;
        if ((c0 & 0xE0u) == 0xC0u && i < s.size())
        {
            const uint32_t c1 = static_cast<unsigned char>(s[i++]) & 0x3Fu;
            return ((c0 & 0x1Fu) << 6u) | c1;
        }
        if ((c0 & 0xF0u) == 0xE0u && i + 1u < s.size())
        {
            const uint32_t c1 = static_cast<unsigned char>(s[i++]) & 0x3Fu;
            const uint32_t c2 = static_cast<unsigned char>(s[i++]) & 0x3Fu;
            return ((c0 & 0x0Fu) << 12u) | (c1 << 6u) | c2;
        }
        if ((c0 & 0xF8u) == 0xF0u && i + 2u < s.size())
        {
            const uint32_t c1 = static_cast<unsigned char>(s[i++]) & 0x3Fu;
            const uint32_t c2 = static_cast<unsigned char>(s[i++]) & 0x3Fu;
            const uint32_t c3 = static_cast<unsigned char>(s[i++]) & 0x3Fu;
            return ((c0 & 0x07u) << 18u) | (c1 << 12u) | (c2 << 6u) | c3;
        }
        return '?';
    }
} // namespace basara::text_bridge
