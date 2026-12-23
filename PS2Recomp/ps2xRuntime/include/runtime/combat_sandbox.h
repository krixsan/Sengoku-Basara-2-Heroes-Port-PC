#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>

namespace basara::sandbox
{
    inline std::atomic<bool> g_enabled{false};
    inline std::atomic<bool> g_infiniteHp{false};
    inline std::atomic<bool> g_fullBasara{false};
    inline std::atomic<bool> g_infiniteDrive{false};
    inline std::atomic<bool> g_showHud{false};

    inline bool enabled() { return g_enabled.load(std::memory_order_relaxed); }
    inline void setEnabled(bool v) { g_enabled.store(v, std::memory_order_relaxed); }
    inline bool infiniteHp() { return g_infiniteHp.load(std::memory_order_relaxed); }
    inline void setInfiniteHp(bool v) { g_infiniteHp.store(v, std::memory_order_relaxed); }
    inline bool fullBasara() { return g_fullBasara.load(std::memory_order_relaxed); }
    inline void setFullBasara(bool v) { g_fullBasara.store(v, std::memory_order_relaxed); }
    inline bool infiniteDrive() { return g_infiniteDrive.load(std::memory_order_relaxed); }
    inline void setInfiniteDrive(bool v) { g_infiniteDrive.store(v, std::memory_order_relaxed); }
    inline bool showHud() { return g_showHud.load(std::memory_order_relaxed); }
    inline void setShowHud(bool v) { g_showHud.store(v, std::memory_order_relaxed); }

    struct LiveTelemetry
    {
        bool inBattle = false;
        int32_t hp = 0;
        int32_t maxHp = 0;
        int32_t basara = 0;
        int32_t maxBasara = 0;
        uint8_t driveOrbs = 0u;
    };

    inline LiveTelemetry tickAndRead(uint8_t *rdram, uint32_t rdramBytes)
    {
        LiveTelemetry t{};
        if (!rdram || rdramBytes < 0x00600000u)
            return t;

        uint32_t pPlayer = 0u;
        std::memcpy(&pPlayer, rdram + 0x0052C960u, 4u);
        if (pPlayer < 0x00100000u || static_cast<uint64_t>(pPlayer) + 0xB00ull > rdramBytes)
            return t;

        t.inBattle = true;
        std::memcpy(&t.hp, rdram + pPlayer + 0x4F8u, 4u);
        std::memcpy(&t.maxHp, rdram + pPlayer + 0x564u, 4u);
        std::memcpy(&t.basara, rdram + pPlayer + 0x9B4u, 4u);
        std::memcpy(&t.maxBasara, rdram + pPlayer + 0x9BCu, 4u);
        t.driveOrbs = rdram[pPlayer + 0xA3Du];

        if (!enabled())
            return t;

        if (infiniteHp() && t.maxHp > 0 && t.maxHp <= 300000 && t.hp > 0)
        {
            std::memcpy(rdram + pPlayer + 0x4F8u, &t.maxHp, 4u);
            t.hp = t.maxHp;
        }
        if (fullBasara() && t.maxBasara > 0 && t.maxBasara <= 300000)
        {
            std::memcpy(rdram + pPlayer + 0x9B4u, &t.maxBasara, 4u);
            t.basara = t.maxBasara;
        }
        if (infiniteDrive())
        {
            rdram[pPlayer + 0xA3Du] = 3u;
            t.driveOrbs = 3u;
            if (rdram[pPlayer + 0xA3Fu] > 0u)
            {
                const float keepTimer = 300.0f;
                std::memcpy(rdram + pPlayer + 0xA40u, &keepTimer, 4u);
            }
        }
        return t;
    }
} // namespace basara::sandbox
