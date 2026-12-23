#pragma once

#include "iop_spu2.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace ps2x::iop::detail
{
    class IopMemory
    {
    public:
        static constexpr uint32_t RamSize = 2u * 1024u * 1024u;
        static constexpr uint32_t ScratchBase = 0x1F800000u;
        static constexpr uint32_t ScratchSize = 0x400u;
        static constexpr uint32_t HardwareBase = 0x1F801000u;
        static constexpr uint32_t HardwareEnd = 0x1F900000u;
        static constexpr uint32_t Spu2Base = 0x1F900000u;
        static constexpr uint32_t Spu2End = 0x1FA00000u;
        static constexpr uint32_t SifBase = 0x1D000000u;
        static constexpr uint32_t SifEnd = 0x1D001000u;
        // Patch 0057: the heap starts right above the module arena (the 14 modules of the game end at 0x9BD00, measured),
        // not at 0x120000: with that base 0x120000..0x1F0000 was full at the start-up of sndfi (0x4280 + 2 x 0x8000 refused).
        static constexpr uint32_t HeapBase = 0x000B0000u;
        static constexpr uint32_t HeapLimit = 0x001F0000u;

        struct Allocation
        {
            uint32_t address = 0;
            uint32_t size = 0;
        };

        struct DmaStart
        {
            int irq = 0;
            uint64_t delayCycles = 0;
        };

        IopMemory();

        void reset();

        [[nodiscard]] inline uint8_t read8(uint32_t address) const;
        [[nodiscard]] uint8_t read8Slow(uint32_t address) const;
        [[nodiscard]] inline uint16_t read16(uint32_t address) const;
        [[nodiscard]] uint16_t read16Slow(uint32_t address) const;
        [[nodiscard]] inline uint32_t read32(uint32_t address) const;
        [[nodiscard]] uint32_t read32Slow(uint32_t address) const;
        inline void write8(uint32_t address, uint8_t value);
        void write8Slow(uint32_t address, uint8_t value);
        inline void write16(uint32_t address, uint16_t value);
        void write16Slow(uint32_t address, uint16_t value);
        inline void write32(uint32_t address, uint32_t value);
        void write32Slow(uint32_t address, uint32_t value);

        [[nodiscard]] bool readRam(uint32_t address, void *destination, size_t size) const;
        [[nodiscard]] bool writeRam(uint32_t address, const void *source, size_t size);
        [[nodiscard]] bool zeroRam(uint32_t address, size_t size);
        [[nodiscard]] bool ownsRamRange(uint32_t address, size_t size) const;
        [[nodiscard]] bool isHardwareAddress(uint32_t address) const;
        [[nodiscard]] std::string readString(uint32_t address, size_t limit = 1024u) const;

        [[nodiscard]] uint32_t allocate(uint32_t size, uint32_t alignment = 16u, std::optional<uint32_t> fixed = std::nullopt);
        [[nodiscard]] bool freeAllocation(uint32_t address);
        [[nodiscard]] uint32_t maxFreeMemory() const;
        [[nodiscard]] uint32_t totalFreeMemory() const;
        [[nodiscard]] std::optional<Allocation> allocationContaining(uint32_t address) const;

        [[nodiscard]] uint32_t interruptStatus() const noexcept { return m_interruptStatus; }
        [[nodiscard]] uint32_t interruptMask() const noexcept { return m_interruptMask; }
        [[nodiscard]] uint32_t interruptControl() const noexcept { return m_interruptControl; }
        void setInterruptStatus(uint32_t value) noexcept { m_interruptStatus = value; }
        void setInterruptMask(uint32_t value) noexcept { m_interruptMask = value; }
        void setInterruptControl(uint32_t value) noexcept { m_interruptControl = value & 1u; }

        [[nodiscard]] std::optional<DmaStart> takeDmaStart() noexcept;
        [[nodiscard]] bool dmaStartPending() const noexcept { return m_dmaStart.has_value(); }
        void completeDma(int irq);
        void finishSpu2Dma(int core);
        [[nodiscard]] static int spu2DmaIrq(int core) noexcept;
        [[nodiscard]] Spu2 &spu2() noexcept { return m_spu2; }
        [[nodiscard]] std::span<const uint8_t> ram() const noexcept { return m_ram; }

        [[nodiscard]] static constexpr uint32_t physicalAddress(uint32_t address) noexcept { return address & 0x1FFFFFFFu; }

        struct DecodedInsn
        {
            uint32_t word = 0;
            uint16_t handler = 0;
            uint8_t rs = 0;
            uint8_t rt = 0;
            uint8_t rd = 0;
            uint8_t sa = 0;
            uint8_t funct = 0;
            uint8_t valid = 0;
        };
        [[nodiscard]] const DecodedInsn *decoded(uint32_t address);

    private:
        [[nodiscard]] uint32_t readHardware32(uint32_t address) const;
        void writeHardware32(uint32_t address, uint32_t value);
        inline void markOwned(uint32_t address, size_t size);
        [[nodiscard]] std::vector<Allocation> sortedAllocations() const;
        void reportRefusal(uint32_t size, uint32_t alignment, std::optional<uint32_t> fixed);

        std::vector<uint8_t> m_ram;
        std::vector<uint8_t> m_owned;
        std::vector<DecodedInsn> m_decoded;
        inline void invalidateDecoded(uint32_t phys, size_t size) noexcept;
        std::vector<uint8_t> m_scratch;
        std::unordered_map<uint32_t, uint32_t> m_hardware;
        std::vector<Allocation> m_allocations;
        std::unordered_map<uint32_t, uint32_t> m_refusals;
        uint32_t m_heapCursor = HeapBase;
        uint32_t m_interruptStatus = 0;
        uint32_t m_interruptMask = 0;
        uint32_t m_interruptControl = 1;
        std::optional<DmaStart> m_dmaStart;
        mutable Spu2 m_spu2;
    };

    inline void IopMemory::invalidateDecoded(uint32_t phys, size_t size) noexcept
    {
        if (size == 0u || m_decoded.empty())
            return;
        const size_t first = phys >> 2u;
        const size_t last = (static_cast<size_t>(phys) + size - 1u) >> 2u;
        for (size_t i = first; i <= last && i < m_decoded.size(); ++i)
            m_decoded[i].valid = 0;
    }

    inline void IopMemory::markOwned(uint32_t address, size_t size)
    {
        if (address > RamSize || size > RamSize - address)
            return;
        std::fill(m_owned.begin() + address, m_owned.begin() + address + size, uint8_t{1});
        invalidateDecoded(address, size);
    }

    inline uint8_t IopMemory::read8(uint32_t address) const
    {
        const uint32_t phys = physicalAddress(address);
        if (phys < RamSize)
            return m_ram[phys];
        return read8Slow(address);
    }

    inline uint16_t IopMemory::read16(uint32_t address) const
    {
        const uint32_t phys = physicalAddress(address);
        if (phys + 1u < RamSize)
        {
            uint16_t value;
            std::memcpy(&value, m_ram.data() + phys, sizeof(value));
            return value;
        }
        return read16Slow(address);
    }

    inline uint32_t IopMemory::read32(uint32_t address) const
    {
        const uint32_t phys = physicalAddress(address);
        if ((phys & 3u) == 0u && phys + 3u < RamSize)
        {
            uint32_t value;
            std::memcpy(&value, m_ram.data() + phys, sizeof(value));
            return value;
        }
        return read32Slow(address);
    }

    inline void IopMemory::write8(uint32_t address, uint8_t value)
    {
        const uint32_t phys = physicalAddress(address);
        if (phys < RamSize)
        {
            m_ram[phys] = value;
            markOwned(phys, sizeof(value));
            return;
        }
        write8Slow(address, value);
    }

    inline void IopMemory::write16(uint32_t address, uint16_t value)
    {
        const uint32_t phys = physicalAddress(address);
        if (phys + 1u < RamSize)
        {
            std::memcpy(m_ram.data() + phys, &value, sizeof(value));
            markOwned(phys, sizeof(value));
            return;
        }
        write16Slow(address, value);
    }

    inline void IopMemory::write32(uint32_t address, uint32_t value)
    {
        const uint32_t phys = physicalAddress(address);
        if ((phys & 3u) == 0u && phys + 3u < RamSize)
        {
            std::memcpy(m_ram.data() + phys, &value, sizeof(value));
            markOwned(phys, sizeof(value));
            return;
        }
        write32Slow(address, value);
    }
}
