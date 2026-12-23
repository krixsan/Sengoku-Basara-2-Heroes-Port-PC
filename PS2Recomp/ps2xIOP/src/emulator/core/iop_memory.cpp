#include "iop_memory.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstring>

namespace ps2x::iop::detail
{
    namespace
    {
        constexpr uint32_t kDmaSpu0Chcr = 0x1F8010C8u;
        constexpr uint32_t kDmaSpu1Chcr = 0x1F801508u;
        constexpr uint32_t kDmaStart = 1u << 24u;
        constexpr int kDmaSpu0Irq = 0x24;
        constexpr int kDmaSpu1Irq = 0x28;

        uint32_t alignUp(uint32_t value, uint32_t alignment)
        {
            return (value + alignment - 1u) & ~(alignment - 1u);
        }
    }

    IopMemory::IopMemory()
        : m_ram(RamSize), m_owned(RamSize), m_decoded(RamSize / 4u), m_scratch(ScratchSize)
    {
        reset();
    }

    void IopMemory::reset()
    {
        std::fill(m_ram.begin(), m_ram.end(), uint8_t{0});
        std::fill(m_owned.begin(), m_owned.end(), uint8_t{0});
        std::fill(m_decoded.begin(), m_decoded.end(), DecodedInsn{});
        std::fill(m_scratch.begin(), m_scratch.end(), uint8_t{0});
        m_hardware.clear();
        m_allocations.clear();
        m_refusals.clear();
        m_heapCursor = HeapBase;
        m_interruptStatus = 0;
        m_interruptMask = 0;
        m_interruptControl = 1;
        m_dmaStart.reset();
        m_spu2.reset(m_ram.data());
    }

    uint8_t IopMemory::read8Slow(uint32_t address) const
    {
        const uint32_t phys = physicalAddress(address);
        if (phys < RamSize)
            return m_ram[phys];
        if (phys >= ScratchBase && phys < ScratchBase + ScratchSize)
            return m_scratch[phys - ScratchBase];
        if (Spu2::contains(phys))
            return static_cast<uint8_t>(m_spu2.read16(phys & ~1u) >> ((phys & 1u) * 8u));
        const uint32_t value = readHardware32(phys & ~3u);
        return static_cast<uint8_t>(value >> ((phys & 3u) * 8u));
    }

    uint16_t IopMemory::read16Slow(uint32_t address) const
    {
        const uint32_t phys = physicalAddress(address);
        if (phys + 1u < RamSize)
        {
            uint16_t value;
            std::memcpy(&value, m_ram.data() + phys, sizeof(value));
            return value;
        }
        if ((phys & 1u) == 0u && Spu2::contains(phys))
            return m_spu2.read16(phys);
        return static_cast<uint16_t>(read8(address) | (static_cast<uint16_t>(read8(address + 1u)) << 8u));
    }

    uint32_t IopMemory::read32Slow(uint32_t address) const
    {
        const uint32_t phys = physicalAddress(address);
        if ((phys & 3u) == 0u && phys + 3u < RamSize)
        {
            uint32_t value;
            std::memcpy(&value, m_ram.data() + phys, sizeof(value));
            return value;
        }
        if ((phys & 3u) == 0u && phys >= ScratchBase && phys + 3u < ScratchBase + ScratchSize)
        {
            uint32_t value;
            std::memcpy(&value, m_scratch.data() + (phys - ScratchBase), sizeof(value));
            return value;
        }
        if ((phys & 3u) == 0u && isHardwareAddress(phys))
            return readHardware32(phys);

        return static_cast<uint32_t>(read8(address)) |
               (static_cast<uint32_t>(read8(address + 1u)) << 8u) |
               (static_cast<uint32_t>(read8(address + 2u)) << 16u) |
               (static_cast<uint32_t>(read8(address + 3u)) << 24u);
    }

    void IopMemory::write8Slow(uint32_t address, uint8_t value)
    {
        const uint32_t phys = physicalAddress(address);
        if (phys < RamSize)
        {
            m_ram[phys] = value;
            markOwned(phys, sizeof(value));
            return;
        }
        if (phys >= ScratchBase && phys < ScratchBase + ScratchSize)
        {
            m_scratch[phys - ScratchBase] = value;
            return;
        }
        if (Spu2::contains(phys))
        {
            const uint32_t reg = phys & ~1u;
            const uint32_t shift = (phys & 1u) * 8u;
            const uint32_t current = m_spu2.read16(reg);
            const uint32_t merged = (current & ~(0xFFu << shift)) | (static_cast<uint32_t>(value) << shift);
            m_spu2.write16(reg, static_cast<uint16_t>(merged));
            return;
        }
        const uint32_t aligned = phys & ~3u;
        uint32_t current = readHardware32(aligned);
        const uint32_t shift = (phys & 3u) * 8u;
        current = (current & ~(0xFFu << shift)) | (static_cast<uint32_t>(value) << shift);
        writeHardware32(aligned, current);
    }

    void IopMemory::write16Slow(uint32_t address, uint16_t value)
    {
        const uint32_t phys = physicalAddress(address);
        if (phys + 1u < RamSize)
        {
            std::memcpy(m_ram.data() + phys, &value, sizeof(value));
            markOwned(phys, sizeof(value));
            return;
        }
        if ((phys & 1u) == 0u && Spu2::contains(phys))
        {
            m_spu2.write16(phys, value);
            return;
        }
        write8(address, static_cast<uint8_t>(value));
        write8(address + 1u, static_cast<uint8_t>(value >> 8u));
    }

    void IopMemory::write32Slow(uint32_t address, uint32_t value)
    {
        const uint32_t phys = physicalAddress(address);
        if ((phys & 3u) == 0u && phys + 3u < RamSize)
        {
            std::memcpy(m_ram.data() + phys, &value, sizeof(value));
            markOwned(phys, sizeof(value));
            return;
        }
        if ((phys & 3u) == 0u && phys >= ScratchBase && phys + 3u < ScratchBase + ScratchSize)
        {
            std::memcpy(m_scratch.data() + (phys - ScratchBase), &value, sizeof(value));
            return;
        }
        if ((phys & 3u) == 0u)
        {
            writeHardware32(phys, value);
            return;
        }
        write8(address, static_cast<uint8_t>(value));
        write8(address + 1u, static_cast<uint8_t>(value >> 8u));
        write8(address + 2u, static_cast<uint8_t>(value >> 16u));
        write8(address + 3u, static_cast<uint8_t>(value >> 24u));
    }

    bool IopMemory::readRam(uint32_t address, void *destination, size_t size) const
    {
        const uint32_t phys = physicalAddress(address);
        if ((!destination && size != 0u) || phys > RamSize || size > RamSize - phys)
            return false;
        if (size != 0u)
            std::memcpy(destination, m_ram.data() + phys, size);
        return true;
    }

    bool IopMemory::writeRam(uint32_t address, const void *source, size_t size)
    {
        const uint32_t phys = physicalAddress(address);
        if ((!source && size != 0u) || phys > RamSize || size > RamSize - phys)
            return false;
        if (size != 0u)
        {
            std::memcpy(m_ram.data() + phys, source, size);
            markOwned(phys, size);
        }
        return true;
    }

    bool IopMemory::zeroRam(uint32_t address, size_t size)
    {
        const uint32_t phys = physicalAddress(address);
        if (phys > RamSize || size > RamSize - phys)
            return false;
        if (size != 0u)
        {
            std::memset(m_ram.data() + phys, 0, size);
            markOwned(phys, size);
        }
        return true;
    }

    bool IopMemory::ownsRamRange(uint32_t address, size_t size) const
    {
        const uint32_t phys = physicalAddress(address);
        if (phys > RamSize || size > RamSize - phys)
            return false;
        return std::all_of(m_owned.begin() + phys, m_owned.begin() + phys + size,
                           [](uint8_t value)
                           { return value != 0u; });
    }

    const IopMemory::DecodedInsn *IopMemory::decoded(uint32_t address)
    {
        const uint32_t phys = physicalAddress(address);
        if ((phys & 3u) != 0u || phys + 3u >= RamSize)
            return nullptr;
        DecodedInsn &d = m_decoded[phys >> 2u];
        if (d.valid == 0u)
        {
            uint32_t w;
            std::memcpy(&w, m_ram.data() + phys, sizeof(w));
            d.word = w;
            const uint32_t op = w >> 26u;
            d.rs = static_cast<uint8_t>((w >> 21u) & 31u);
            d.rt = static_cast<uint8_t>((w >> 16u) & 31u);
            d.rd = static_cast<uint8_t>((w >> 11u) & 31u);
            d.sa = static_cast<uint8_t>((w >> 6u) & 31u);
            d.funct = static_cast<uint8_t>(w & 63u);
            d.handler = static_cast<uint16_t>(op == 0u ? 64u + d.funct
                                              : op == 1u ? 128u + d.rt
                                              : op == 0x10u ? 192u + d.rs
                                                            : op);
            d.valid = 1;
        }
        return &d;
    }

    bool IopMemory::isHardwareAddress(uint32_t address) const
    {
        const uint32_t phys = physicalAddress(address);
        return (phys >= HardwareBase && phys < HardwareEnd) ||
               (phys >= Spu2Base && phys < Spu2End) ||
               (phys >= SifBase && phys < SifEnd);
    }

    uint32_t IopMemory::readHardware32(uint32_t address) const
    {
        if (Spu2::contains(address))
            return static_cast<uint32_t>(m_spu2.read16(address)) |
                   (static_cast<uint32_t>(m_spu2.read16(address + 2u)) << 16u);
        if (address == kDmaSpu0Chcr - 8u || address == kDmaSpu1Chcr - 8u)
            return m_spu2.dmaMadr(address == kDmaSpu1Chcr - 8u ? 1 : 0);
        const auto value = m_hardware.find(address);
        if (value != m_hardware.end())
            return value->second;
        switch (address)
        {
        case 0x1F801070u:
            return m_interruptStatus;
        case 0x1F801074u:
            return m_interruptMask;
        case 0x1F801078u:
            return m_interruptControl;
        default:
            return 0u;
        }
    }

    void IopMemory::writeHardware32(uint32_t address, uint32_t value)
    {
        switch (address)
        {
        case 0x1F801070u:
            m_interruptStatus &= value;
            return;
        case 0x1F801074u:
            m_interruptMask = value;
            return;
        case 0x1F801078u:
            m_interruptControl = value & 1u;
            return;
        default:
            break;
        }

        if (Spu2::contains(address))
        {
            m_spu2.write16(address, static_cast<uint16_t>(value));
            m_spu2.write16(address + 2u, static_cast<uint16_t>(value >> 16u));
            return;
        }

        m_hardware[address] = value;
        if (address == kDmaSpu0Chcr - 8u || address == kDmaSpu1Chcr - 8u)
            m_spu2.setDmaMadr(address == kDmaSpu1Chcr - 8u ? 1 : 0, physicalAddress(value));
        if ((address != kDmaSpu0Chcr && address != kDmaSpu1Chcr) || (value & kDmaStart) == 0u)
            return;

        // IOP DMA 4/7 to or from the SPU2. PCSX2's SPU2 moves the data as it would happen and
        // reports completion through Spu2::takeDmaDone(); the IOP clears CHCR's start bit and
        // raises the DMA interrupt.
        const int core = address == kDmaSpu1Chcr ? 1 : 0;
        const uint32_t blockControlAddress = address - sizeof(uint32_t);
        uint32_t blockControl = 0u;
        if (const auto current = m_hardware.find(blockControlAddress); current != m_hardware.end())
            blockControl = current->second;
        const uint32_t wordsPerBlock = std::max<uint32_t>(blockControl & 0xFFFFu, 1u);
        const uint32_t blockCount = std::max<uint32_t>(blockControl >> 16u, 1u);
        const uint64_t bytes64 = static_cast<uint64_t>(wordsPerBlock) * blockCount * 4u;

        const uint32_t madrAddress = address - 2u * sizeof(uint32_t);
        uint32_t madr = 0u;
        if (const auto current = m_hardware.find(madrAddress); current != m_hardware.end())
            madr = current->second;
        madr = physicalAddress(madr);
        if (madr >= RamSize || bytes64 > RamSize - madr)
        {
            m_hardware[address] = value & ~kDmaStart;
            m_dmaStart = DmaStart{core ? kDmaSpu1Irq : kDmaSpu0Irq, 64u};
            return;
        }
        const uint32_t bytes = static_cast<uint32_t>(bytes64);
        if ((value & 1u) != 0u)
            m_spu2.dmaWrite(core, madr, bytes);
        else
        {
            markOwned(madr, bytes);
            m_spu2.dmaRead(core, madr, bytes);
        }
    }

    void IopMemory::finishSpu2Dma(int core)
    {
        const uint32_t chcr = core ? kDmaSpu1Chcr : kDmaSpu0Chcr;
        if (const auto current = m_hardware.find(chcr); current != m_hardware.end())
            current->second &= ~kDmaStart;
    }

    int IopMemory::spu2DmaIrq(int core) noexcept
    {
        return core ? kDmaSpu1Irq : kDmaSpu0Irq;
    }

    void IopMemory::completeDma(int irq)
    {
        const bool secondCore = (irq == kDmaSpu1Irq);
        const uint32_t chcrAddr = secondCore ? kDmaSpu1Chcr : kDmaSpu0Chcr;
        if (const auto current = m_hardware.find(chcrAddr); current != m_hardware.end())
        {
            current->second &= ~kDmaStart;
        }
    }

    std::optional<IopMemory::DmaStart> IopMemory::takeDmaStart() noexcept
    {
        std::optional<DmaStart> result = m_dmaStart;
        m_dmaStart.reset();
        return result;
    }

    std::vector<IopMemory::Allocation> IopMemory::sortedAllocations() const
    {
        std::vector<Allocation> blocks = m_allocations;
        std::sort(blocks.begin(), blocks.end(),
                  [](const Allocation &a, const Allocation &b)
                  { return a.address < b.address; });
        return blocks;
    }

    // Patch 0058: refused requests are logged instead of failing silently.
    void IopMemory::reportRefusal(uint32_t size, uint32_t alignment, std::optional<uint32_t> fixed)
    {
        const uint32_t count = ++m_refusals[size];
        if (count > 4u && count % 100u != 0u)
            return;
        std::fprintf(stderr,
                     "[ps2xIOP] heap request refused (#%" PRIu32 " of this size): size=%#" PRIx32 " alignment=%" PRIu32
                     " fixed=%#" PRIx32 " largest free gap=%#" PRIx32 " total free=%#" PRIx32 "\n",
                     count, size, alignment, fixed ? *fixed : 0u, maxFreeMemory(), totalFreeMemory());
    }

    uint32_t IopMemory::allocate(uint32_t size, uint32_t alignment, std::optional<uint32_t> fixed)
    {
        size = alignUp(std::max(size, 1u), 16u);
        alignment = std::max<uint32_t>(alignment, 4u);
        if (fixed)
        {
            const uint32_t address = *fixed;
            bool ok = address >= HeapBase && address + size <= HeapLimit;
            for (const auto &block : m_allocations)
                if (ok && address < block.address + block.size && block.address < address + size)
                    ok = false;
            if (!ok)
            {
                reportRefusal(size, alignment, fixed);
                return 0u;
            }
            m_allocations.push_back({address, size});
            markOwned(address, size);
            return address;
        }

        // First fit, from the heap's base: freed space is offered again (Patch 0058).
        uint32_t found = 0u;
        uint32_t cursor = HeapBase;
        for (const auto &block : sortedAllocations())
        {
            const uint32_t candidate = alignUp(cursor, alignment);
            if (candidate <= block.address && size <= block.address - candidate)
            {
                found = candidate;
                break;
            }
            cursor = std::max(cursor, block.address + block.size);
        }
        if (found == 0u)
        {
            const uint32_t candidate = alignUp(cursor, alignment);
            if (candidate <= HeapLimit && size <= HeapLimit - candidate)
                found = candidate;
        }
        if (found == 0u)
        {
            reportRefusal(size, alignment, fixed);
            return 0u;
        }
        m_allocations.push_back({found, size});
        markOwned(found, size);
        m_heapCursor = std::max(m_heapCursor, found + size);
        return found;
    }

    bool IopMemory::freeAllocation(uint32_t address)
    {
        const auto block = std::find_if(m_allocations.begin(), m_allocations.end(),
                                        [&](const Allocation &candidate)
                                        { return candidate.address == address; });
        if (block == m_allocations.end())
            return false;
        std::fill(m_owned.begin() + block->address,
                  m_owned.begin() + block->address + block->size,
                  uint8_t{0});
        m_allocations.erase(block);
        return true;
    }

    uint32_t IopMemory::maxFreeMemory() const
    {
        uint32_t largest = 0u;
        uint32_t cursor = HeapBase;
        for (const auto &block : sortedAllocations())
        {
            if (block.address + block.size <= HeapBase || block.address >= HeapLimit)
                continue;
            if (block.address > cursor)
                largest = std::max(largest, block.address - cursor);
            cursor = std::max(cursor, block.address + block.size);
        }
        if (HeapLimit > cursor)
            largest = std::max(largest, HeapLimit - cursor);
        return largest;
    }

    uint32_t IopMemory::totalFreeMemory() const
    {
        uint32_t total = 0u;
        uint32_t cursor = HeapBase;
        for (const auto &block : sortedAllocations())
        {
            if (block.address + block.size <= HeapBase || block.address >= HeapLimit)
                continue;
            if (block.address > cursor)
                total += block.address - cursor;
            cursor = std::max(cursor, block.address + block.size);
        }
        if (HeapLimit > cursor)
            total += HeapLimit - cursor;
        return total;
    }

    std::optional<IopMemory::Allocation> IopMemory::allocationContaining(uint32_t address) const
    {
        const auto block = std::find_if(m_allocations.begin(), m_allocations.end(),
                                        [&](const Allocation &candidate)
                                        {
                                            return address >= candidate.address &&
                                                   address < candidate.address + candidate.size;
                                        });
        if (block == m_allocations.end())
            return std::nullopt;
        return *block;
    }

    std::string IopMemory::readString(uint32_t address, size_t limit) const
    {
        std::string result;
        result.reserve(std::min<size_t>(limit, 64u));
        for (size_t i = 0; i < limit; ++i)
        {
            const char ch = static_cast<char>(read8(address + static_cast<uint32_t>(i)));
            if (ch == '\0')
                break;
            result.push_back(ch);
        }
        return result;
    }
}
