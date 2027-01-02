#pragma once

#include <cstdint>
#include <functional>

class GS;
class GifArbiter;
class PS2Memory;
class VU1Interpreter;

namespace ps2x::mtvu
{
    void attach(PS2Memory *memory,
                GS *gs,
                VU1Interpreter *vu1,
                GifArbiter *arbiter,
                std::function<uint32_t()> readFbrstFn,
                std::function<void(uint32_t)> syncVpuStatFn);
    void detach(PS2Memory *memory);

    bool isActive(const PS2Memory *memory) noexcept;
    bool isWorkerThread(const PS2Memory *memory) noexcept;
    uint32_t readFbrst(const PS2Memory *memory);

    // Called from VU1 MSCAL/MSCNT callback on worker thread: reads snapshot fbrst & publishes D/T bits.
    bool workerContext(const PS2Memory *memory, uint32_t &outFbrst) noexcept;
    void publishWorkerVpuStat(const PS2Memory *memory, uint32_t dAndTBits) noexcept;

    struct DataSegment
    {
        const uint8_t *data = nullptr;
        uint32_t size = 0u;
    };

    // Enqueue commands onto MTVU worker (returns false if MTVU is inactive or called from worker thread).
    bool enqueueGifPath3(PS2Memory *memory, const uint8_t *data, uint32_t sizeBytes);
    bool enqueueGifPath3Segments(PS2Memory *memory, const DataSegment *segments, size_t segmentCount);
    bool enqueueVif1(PS2Memory *memory, const uint8_t *data, uint32_t sizeBytes, uint32_t vu0Fbrst);
    bool enqueueVif1Segments(PS2Memory *memory, const DataSegment *segments, size_t segmentCount, uint32_t vu0Fbrst);
    bool enqueueGsPrivWrite(PS2Memory *memory, uint32_t address, uint64_t value, uint32_t widthBytes);
    bool enqueueDrainAndKick(PS2Memory *memory);
    bool enqueuePresentLatch(PS2Memory *memory);

    // Block EE until MTVU queue is completely empty and idle; applies latest VPU-STAT D/T bits.
    void waitIdle(const PS2Memory *memory);
} // namespace ps2x::mtvu
