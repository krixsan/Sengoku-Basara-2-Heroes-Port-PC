#include "runtime/ps2_mtvu.h"

#include "runtime/gs/gs_frontend.h"
#include "runtime/gs/ps2_gif_arbiter.h"
#include "runtime/ps2_memory.h"
#include "runtime/ps2_vu1.h"
#include "runtime/ps2_vu_fpbatch.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

#if defined(_M_X64) || defined(__x86_64__)
#include <immintrin.h>
#endif

extern std::atomic<uint64_t> g_profVif1Us;
extern std::atomic<uint64_t> g_profGifArbiterUs;
extern std::atomic<uint64_t> g_profGifDrainUs;
extern std::atomic<uint64_t> g_profMtvuWaitUs;
extern std::atomic<uint64_t> g_profMtvuWaitCalls;

namespace ps2x::mtvu
{
    namespace
    {
        bool isMtvuPerfEnabled() noexcept
        {
            static const bool s_enabled = []()
            {
                if (const char *env = std::getenv("BASARA_PERF"); env && *env)
                {
                    return env[0] != '0';
                }
                return false;
            }();
            return s_enabled;
        }

        bool isMtvuEnvEnabled() noexcept
        {
            static const bool s_enabled = []()
            {
                if (const char *env = std::getenv("BASARA_MTVU"); env && *env)
                {
                    return env[0] != '0';
                }
                return true;
            }();
            return s_enabled;
        }

        uint32_t maxInFlightPresents() noexcept
        {
            static const uint32_t s_max = []() -> uint32_t
            {
                if (const char *env = std::getenv("BASARA_MTVU_MAX_INFLIGHT"); env && *env)
                {
                    return static_cast<uint32_t>(std::clamp(std::atoi(env), 1, 4));
                }
                return 4u;
            }();
            return s_max;
        }

        struct HeapPayload
        {
            std::vector<uint8_t> bytes;
        };

        enum class CmdOp : uint8_t
        {
            Wrap = 0,
            GifPath3Inline = 1,
            GifPath3Heap = 2,
            Vif1Inline = 3,
            Vif1Heap = 4,
            DrainArbiter = 5,
            LatchPresent = 6,
            GsPrivWrite = 7,
        };

        struct alignas(16) GsPrivWritePayload
        {
            uint64_t value = 0u;
            uint32_t address = 0u;
            uint32_t widthBytes = 0u;
        };
        static_assert(sizeof(GsPrivWritePayload) == 16u);

        struct alignas(16) CmdHeader
        {
            uint8_t op = 0;
            uint8_t reserved[3]{};
            uint32_t size = 0;
            uint32_t aux = 0; // vu0_fbrst snapshot for VIF1
            uint32_t pad = 0;
        };
        static_assert(sizeof(CmdHeader) == 16u);

        constexpr uint32_t align16(uint32_t v) noexcept
        {
            return (v + 15u) & ~15u;
        }

        class MtvuWorker
        {
        public:
            uint32_t readFbrstFromEe() const
            {
                return m_readFbrstFn ? m_readFbrstFn() : 0u;
            }

            static constexpr uint32_t kRingBytes = 16u << 20;   // 16 MB circular ring
            static constexpr uint32_t kInlineMax = 1u << 20;    // >1 MB falls back to heap buffer
            static constexpr uint32_t kSafetySlack = 4096u;     // PCSX2-style wraparound safety guard

            MtvuWorker(PS2Memory *memory,
                       GS *gs,
                       VU1Interpreter *vu1,
                       GifArbiter *arbiter,
                       std::function<uint32_t()> readFbrstFn,
                       std::function<void(uint32_t)> syncVpuStatFn)
                : m_memory(memory),
                  m_gs(gs),
                  m_vu1(vu1),
                  m_arbiter(arbiter),
                  m_readFbrstFn(std::move(readFbrstFn)),
                  m_syncVpuStatFn(std::move(syncVpuStatFn)),
                  m_maxInFlightPresents(maxInFlightPresents())
            {
                m_ring = new uint8_t[kRingBytes];
                m_worker = std::thread(&MtvuWorker::workerMain, this);
            }

            ~MtvuWorker()
            {
                stop();
                delete[] m_ring;
                m_ring = nullptr;
            }

            bool isWorkerThread() const noexcept
            {
                return std::this_thread::get_id() == m_workerId.load(std::memory_order_acquire);
            }

            bool isIdle() const noexcept
            {
                return !m_busy.load(std::memory_order_acquire) &&
                       m_head.load(std::memory_order_acquire) == m_tail.load(std::memory_order_acquire);
            }

            bool workerContext(uint32_t &outFbrst) const noexcept
            {
                if (!isWorkerThread())
                {
                    return false;
                }
                outFbrst = m_workerCurrentFbrst;
                return true;
            }

            void publishWorkerVpuStat(uint32_t bits) noexcept
            {
                m_latestVpuStatBits.store(bits & 0x0600u, std::memory_order_release);
                m_hasVpuStatUpdate.store(true, std::memory_order_release);
            }

            void enqueueGifPath3(const uint8_t *data, uint32_t sizeBytes)
            {
                if (!data || sizeBytes < 16u)
                {
                    return;
                }
                if (sizeBytes <= kInlineMax)
                {
                    pushInline(CmdOp::GifPath3Inline, 0u, data, sizeBytes);
                }
                else
                {
                    pushHeap(CmdOp::GifPath3Heap, 0u, data, sizeBytes);
                }
            }

            bool enqueueGifPath3Segments(const DataSegment *segments, size_t segmentCount, uint32_t &totalBytesOut)
            {
                totalBytesOut = 0u;
                if (!segments || segmentCount == 0u)
                {
                    return true;
                }
                uint64_t total64 = 0u;
                for (size_t i = 0u; i < segmentCount; ++i)
                {
                    total64 += segments[i].size;
                }
                if (total64 > 0xFFFFFFFFull)
                {
                    return false;
                }
                const uint32_t totalBytes = static_cast<uint32_t>(total64);
                totalBytesOut = totalBytes;
                if (totalBytes < 16u)
                {
                    return true;
                }
                pushSegments(CmdOp::GifPath3Inline, CmdOp::GifPath3Heap, 0u, segments, segmentCount, totalBytes);
                return true;
            }

            void enqueueVif1(const uint8_t *data, uint32_t sizeBytes, uint32_t vu0Fbrst)
            {
                if (!data || sizeBytes == 0u)
                {
                    return;
                }
                if (sizeBytes <= kInlineMax)
                {
                    pushInline(CmdOp::Vif1Inline, vu0Fbrst, data, sizeBytes);
                }
                else
                {
                    pushHeap(CmdOp::Vif1Heap, vu0Fbrst, data, sizeBytes);
                }
            }

            bool enqueueVif1Segments(const DataSegment *segments, size_t segmentCount, uint32_t vu0Fbrst)
            {
                if (!segments || segmentCount == 0u)
                {
                    return true;
                }
                uint64_t total64 = 0u;
                for (size_t i = 0u; i < segmentCount; ++i)
                {
                    total64 += segments[i].size;
                }
                if (total64 > 0xFFFFFFFFull)
                {
                    return false;
                }
                const uint32_t totalBytes = static_cast<uint32_t>(total64);
                if (totalBytes == 0u)
                {
                    return true;
                }
                pushSegments(CmdOp::Vif1Inline, CmdOp::Vif1Heap, vu0Fbrst, segments, segmentCount, totalBytes);
                return true;
            }

            void enqueueGsPrivWrite(uint32_t address, uint64_t value, uint32_t widthBytes)
            {
                GsPrivWritePayload payload{};
                payload.value = value;
                payload.address = address;
                payload.widthBytes = widthBytes;
                pushInline(CmdOp::GsPrivWrite, 0u, reinterpret_cast<const uint8_t *>(&payload), sizeof(payload));
            }

            void enqueueDrainAndKick()
            {
                pushInline(CmdOp::DrainArbiter, 0u, nullptr, 0u);
                kickWorker();
            }

            void enqueuePresentLatch()
            {
                // Cap frame-ahead lag so input-to-display latency stays bounded (<= maxInFlightPresents).
                if (m_pendingPresents.load(std::memory_order_acquire) >= m_maxInFlightPresents)
                {
                    std::unique_lock<std::mutex> lock(m_waitMutex);
                    m_idleCv.wait(lock, [this]()
                                  { return m_stop.load(std::memory_order_acquire) ||
                                           m_pendingPresents.load(std::memory_order_acquire) < m_maxInFlightPresents; });
                }
                m_pendingPresents.fetch_add(1u, std::memory_order_acq_rel);
                pushInline(CmdOp::LatchPresent, 0u, nullptr, 0u);
                kickWorker();
            }

            void waitIdle()
            {
                if (isWorkerThread())
                {
                    return;
                }
                if (!isIdle())
                {
                    const bool perfOn = isMtvuPerfEnabled();
                    const auto t0 = perfOn ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                    kickWorker();
                    std::unique_lock<std::mutex> lock(m_waitMutex);
                    m_idleCv.wait(lock, [this]()
                                  { return isIdle() || m_stop.load(std::memory_order_acquire); });
                    if (perfOn)
                    {
                        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                                            std::chrono::steady_clock::now() - t0)
                                            .count();
                        if (us > 0)
                            g_profMtvuWaitUs.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
                        g_profMtvuWaitCalls.fetch_add(1u, std::memory_order_relaxed);
                    }
                }
                if (m_hasVpuStatUpdate.exchange(false, std::memory_order_acq_rel) && m_syncVpuStatFn)
                {
                    m_syncVpuStatFn(m_latestVpuStatBits.load(std::memory_order_acquire));
                }
            }

            void stop()
            {
                if (!m_worker.joinable())
                {
                    return;
                }
                waitIdle();
                m_stop.store(true, std::memory_order_release);
                {
                    std::lock_guard<std::mutex> lock(m_waitMutex);
                    m_workCv.notify_all();
                    m_spaceCv.notify_all();
                    m_idleCv.notify_all();
                }
                m_worker.join();
            }

        private:
            void kickWorker()
            {
                if (m_sleeping.load(std::memory_order_acquire))
                {
                    std::lock_guard<std::mutex> lock(m_waitMutex);
                    m_workCv.notify_one();
                }
            }

            uint32_t waitForSpace(uint32_t needBytes)
            {
                uint32_t head = m_head.load(std::memory_order_relaxed);
                if (head + needBytes > kRingBytes - sizeof(CmdHeader))
                {
                    // Wait until tail clears the end before writing Wrap, and ensure tail > 0 before wrapping.
                    for (;;)
                    {
                        const uint32_t tail = m_tail.load(std::memory_order_acquire);
                        const bool canWriteWrap = (tail <= head) || (tail > head + sizeof(CmdHeader) + kSafetySlack);
                        const bool safeAfterWrap = (tail > sizeof(CmdHeader) + needBytes + kSafetySlack) || (tail == head);
                        if (canWriteWrap && safeAfterWrap)
                        {
                            break;
                        }
                        kickWorker();
                        std::unique_lock<std::mutex> lock(m_waitMutex);
                        m_producerWaiting.store(true, std::memory_order_release);
                        m_spaceCv.wait_for(lock, std::chrono::microseconds(250));
                        m_producerWaiting.store(false, std::memory_order_release);
                        if (m_stop.load(std::memory_order_acquire))
                        {
                            return head;
                        }
                    }

                    CmdHeader wrapHdr{};
                    wrapHdr.op = static_cast<uint8_t>(CmdOp::Wrap);
                    std::memcpy(m_ring + head, &wrapHdr, sizeof(wrapHdr));
                    m_head.store(0u, std::memory_order_release);
                    head = 0u;
                    kickWorker();
                }

                for (;;)
                {
                    const uint32_t tail = m_tail.load(std::memory_order_acquire);
                    if (tail <= head)
                    {
                        break; // tail is behind head (or ring empty at tail == head)
                    }
                    if (tail - head >= needBytes + kSafetySlack)
                    {
                        break;
                    }
                    kickWorker();
                    std::unique_lock<std::mutex> lock(m_waitMutex);
                    m_producerWaiting.store(true, std::memory_order_release);
                    m_spaceCv.wait_for(lock, std::chrono::microseconds(250));
                    m_producerWaiting.store(false, std::memory_order_release);
                    if (m_stop.load(std::memory_order_acquire))
                    {
                        break;
                    }
                }
                return head;
            }

            void pushInline(CmdOp op, uint32_t aux, const uint8_t *data, uint32_t sizeBytes)
            {
                const uint32_t alignedPayload = align16(sizeBytes);
                const uint32_t totalBytes = static_cast<uint32_t>(sizeof(CmdHeader)) + alignedPayload;
                const uint32_t head = waitForSpace(totalBytes);
                if (m_stop.load(std::memory_order_acquire))
                {
                    return;
                }

                CmdHeader hdr{};
                hdr.op = static_cast<uint8_t>(op);
                hdr.size = sizeBytes;
                hdr.aux = aux;
                std::memcpy(m_ring + head, &hdr, sizeof(hdr));
                if (sizeBytes > 0u && data != nullptr)
                {
                    std::memcpy(m_ring + head + sizeof(hdr), data, sizeBytes);
                }
                m_head.store(head + totalBytes, std::memory_order_release);
            }

            void pushHeap(CmdOp op, uint32_t aux, const uint8_t *data, uint32_t sizeBytes)
            {
                auto *payload = new HeapPayload();
                payload->bytes.assign(data, data + sizeBytes);
                uint64_t ptrVal = reinterpret_cast<uint64_t>(payload);
                pushInline(op, aux, reinterpret_cast<const uint8_t *>(&ptrVal), sizeof(ptrVal));
            }

            void pushSegments(CmdOp inlineOp,
                              CmdOp heapOp,
                              uint32_t aux,
                              const DataSegment *segments,
                              size_t segmentCount,
                              uint32_t totalBytes)
            {
                if (totalBytes <= kInlineMax)
                {
                    const uint32_t alignedPayload = align16(totalBytes);
                    const uint32_t recordBytes = static_cast<uint32_t>(sizeof(CmdHeader)) + alignedPayload;
                    const uint32_t head = waitForSpace(recordBytes);
                    if (m_stop.load(std::memory_order_acquire))
                    {
                        return;
                    }

                    CmdHeader hdr{};
                    hdr.op = static_cast<uint8_t>(inlineOp);
                    hdr.size = totalBytes;
                    hdr.aux = aux;
                    std::memcpy(m_ring + head, &hdr, sizeof(hdr));
                    uint8_t *dstPtr = m_ring + head + sizeof(hdr);
                    for (size_t i = 0u; i < segmentCount; ++i)
                    {
                        const DataSegment &seg = segments[i];
#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86) || defined(__i386__)
                        if (i + 1u < segmentCount && segments[i + 1u].data != nullptr)
                            _mm_prefetch(reinterpret_cast<const char *>(segments[i + 1u].data), _MM_HINT_T0);
#endif
                        if (seg.size > 0u && seg.data != nullptr)
                        {
                            std::memcpy(dstPtr, seg.data, seg.size);
                            dstPtr += seg.size;
                        }
                    }
                    m_head.store(head + recordBytes, std::memory_order_release);
                    return;
                }

                auto *payload = new HeapPayload();
                payload->bytes.resize(totalBytes);
                uint8_t *dstPtr = payload->bytes.data();
                for (size_t i = 0u; i < segmentCount; ++i)
                {
                    const DataSegment &seg = segments[i];
#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86) || defined(__i386__)
                    if (i + 1u < segmentCount && segments[i + 1u].data != nullptr)
                        _mm_prefetch(reinterpret_cast<const char *>(segments[i + 1u].data), _MM_HINT_T0);
#endif
                    if (seg.size > 0u && seg.data != nullptr)
                    {
                        std::memcpy(dstPtr, seg.data, seg.size);
                        dstPtr += seg.size;
                    }
                }
                uint64_t ptrVal = reinterpret_cast<uint64_t>(payload);
                pushInline(heapOp, aux, reinterpret_cast<const uint8_t *>(&ptrVal), sizeof(ptrVal));
            }

            void workerMain()
            {
                m_workerId.store(std::this_thread::get_id(), std::memory_order_release);
                ps2x::vu_fpbatch::ScopedBatch workerFpBatch;

                for (;;)
                {
                    if (m_head.load(std::memory_order_acquire) != m_tail.load(std::memory_order_acquire))
                    {
                        processAvailable();
                        continue;
                    }
                    if (m_stop.load(std::memory_order_acquire))
                    {
                        break;
                    }

                    // Short spin to absorb bursty mid-frame DMAs with sub-microsecond latency before sleeping.
                    constexpr uint32_t kSpinMicros = 50u;
                    const auto spinUntil = std::chrono::steady_clock::now() + std::chrono::microseconds(kSpinMicros);
                    for (uint32_t i = 1u;
                         m_head.load(std::memory_order_acquire) == m_tail.load(std::memory_order_acquire) &&
                         !m_stop.load(std::memory_order_acquire);
                         ++i)
                    {
#if defined(_M_X64) || defined(__x86_64__)
                        _mm_pause();
#else
                        std::this_thread::yield();
#endif
                        if ((i & 63u) == 0u && std::chrono::steady_clock::now() >= spinUntil)
                        {
                            break;
                        }
                    }

                    if (m_head.load(std::memory_order_acquire) != m_tail.load(std::memory_order_acquire))
                    {
                        continue;
                    }

                    std::unique_lock<std::mutex> lock(m_waitMutex);
                    m_sleeping.store(true, std::memory_order_release);
                    m_workCv.wait(lock, [this]()
                                  { return m_head.load(std::memory_order_acquire) != m_tail.load(std::memory_order_acquire) ||
                                           m_stop.load(std::memory_order_acquire); });
                    m_sleeping.store(false, std::memory_order_release);
                }
            }

            void processAvailable()
            {
                m_busy.store(true, std::memory_order_seq_cst);
                uint32_t tail = m_tail.load(std::memory_order_relaxed);

                for (;;)
                {
                    const uint32_t head = m_head.load(std::memory_order_acquire);
                    if (tail == head)
                    {
                        break;
                    }

                    CmdHeader hdr{};
                    std::memcpy(&hdr, m_ring + tail, sizeof(hdr));
                    const CmdOp op = static_cast<CmdOp>(hdr.op);
                    if (op == CmdOp::Wrap)
                    {
                        tail = 0u;
                        m_tail.store(0u, std::memory_order_release);
                        if (m_producerWaiting.load(std::memory_order_acquire))
                        {
                            std::lock_guard<std::mutex> lock(m_waitMutex);
                            m_spaceCv.notify_all();
                        }
                        continue;
                    }

                    const uint32_t payloadOffset = tail + static_cast<uint32_t>(sizeof(CmdHeader));
                    const uint32_t totalBytes = static_cast<uint32_t>(sizeof(CmdHeader)) + align16(hdr.size);
                    const uint8_t *payload = m_ring + payloadOffset;
                    const bool perfOn = isMtvuPerfEnabled();

                    switch (op)
                    {
                    case CmdOp::GifPath3Inline:
                    {
                        if (perfOn)
                        {
                            const auto t0 = std::chrono::steady_clock::now();
                            m_memory->submitGifPacket(GifPathId::Path3, payload, hdr.size, false);
                            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                                                std::chrono::steady_clock::now() - t0)
                                                .count();
                            if (us > 0)
                            {
                                g_profGifArbiterUs.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
                            }
                        }
                        else
                        {
                            m_memory->submitGifPacket(GifPathId::Path3, payload, hdr.size, false);
                        }
                        break;
                    }
                    case CmdOp::GifPath3Heap:
                    {
                        uint64_t ptrVal = 0u;
                        std::memcpy(&ptrVal, payload, sizeof(ptrVal));
                        std::unique_ptr<HeapPayload> hp(reinterpret_cast<HeapPayload *>(ptrVal));
                        if (perfOn)
                        {
                            const auto t0 = std::chrono::steady_clock::now();
                            m_memory->submitGifPacket(GifPathId::Path3, hp->bytes.data(),
                                                      static_cast<uint32_t>(hp->bytes.size()), false);
                            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                                                std::chrono::steady_clock::now() - t0)
                                                .count();
                            if (us > 0)
                            {
                                g_profGifArbiterUs.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
                            }
                        }
                        else
                        {
                            m_memory->submitGifPacket(GifPathId::Path3, hp->bytes.data(),
                                                      static_cast<uint32_t>(hp->bytes.size()), false);
                        }
                        break;
                    }
                    case CmdOp::Vif1Inline:
                    {
                        m_workerCurrentFbrst = hdr.aux;
                        if (perfOn)
                        {
                            const auto t0 = std::chrono::steady_clock::now();
                            m_memory->processVIF1Data(payload, hdr.size);
                            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                                                std::chrono::steady_clock::now() - t0)
                                                .count();
                            if (us > 0)
                            {
                                g_profVif1Us.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
                            }
                        }
                        else
                        {
                            m_memory->processVIF1Data(payload, hdr.size);
                        }
                        break;
                    }
                    case CmdOp::Vif1Heap:
                    {
                        uint64_t ptrVal = 0u;
                        std::memcpy(&ptrVal, payload, sizeof(ptrVal));
                        std::unique_ptr<HeapPayload> hp(reinterpret_cast<HeapPayload *>(ptrVal));
                        m_workerCurrentFbrst = hdr.aux;
                        if (perfOn)
                        {
                            const auto t0 = std::chrono::steady_clock::now();
                            m_memory->processVIF1Data(hp->bytes.data(), static_cast<uint32_t>(hp->bytes.size()));
                            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                                                std::chrono::steady_clock::now() - t0)
                                                .count();
                            if (us > 0)
                            {
                                g_profVif1Us.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
                            }
                        }
                        else
                        {
                            m_memory->processVIF1Data(hp->bytes.data(), static_cast<uint32_t>(hp->bytes.size()));
                        }
                        break;
                    }
                    case CmdOp::DrainArbiter:
                    {
                        if (m_arbiter)
                        {
                            if (perfOn)
                            {
                                const auto t0 = std::chrono::steady_clock::now();
                                m_arbiter->drain();
                                const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                                                    std::chrono::steady_clock::now() - t0)
                                                    .count();
                                if (us > 0)
                                {
                                    g_profGifDrainUs.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
                                }
                            }
                            else
                            {
                                m_arbiter->drain();
                            }
                        }
                        break;
                    }
                    case CmdOp::LatchPresent:
                    {
                        if (m_gs)
                        {
                            m_gs->latchHostPresentationFrame();
                        }
                        m_pendingPresents.fetch_sub(1u, std::memory_order_acq_rel);
                        {
                            std::lock_guard<std::mutex> lock(m_waitMutex);
                            m_idleCv.notify_all();
                        }
                        break;
                    }
                    case CmdOp::GsPrivWrite:
                    {
                        GsPrivWritePayload pw{};
                        std::memcpy(&pw, payload, sizeof(pw));
                        if (pw.widthBytes == 8u)
                            m_memory->write64(pw.address, pw.value);
                        else
                            m_memory->write32(pw.address, static_cast<uint32_t>(pw.value));
                        break;
                    }
                    case CmdOp::Wrap:
                        break;
                    }

                    tail += totalBytes;
                    m_tail.store(tail, std::memory_order_release);
                    if (m_producerWaiting.load(std::memory_order_acquire))
                    {
                        std::lock_guard<std::mutex> lock(m_waitMutex);
                        m_spaceCv.notify_all();
                    }
                }

                m_busy.store(false, std::memory_order_seq_cst);
                {
                    std::lock_guard<std::mutex> lock(m_waitMutex);
                    m_idleCv.notify_all();
                }
            }

            PS2Memory *m_memory = nullptr;
            GS *m_gs = nullptr;
            VU1Interpreter *m_vu1 = nullptr;
            GifArbiter *m_arbiter = nullptr;
            std::function<uint32_t()> m_readFbrstFn;
            std::function<void(uint32_t)> m_syncVpuStatFn;
            uint32_t m_maxInFlightPresents = 2u;

            uint8_t *m_ring = nullptr;
            alignas(64) std::atomic<uint32_t> m_head{0};
            alignas(64) std::atomic<uint32_t> m_tail{0};
            alignas(64) std::atomic<bool> m_busy{false};
            std::atomic<bool> m_sleeping{false};
            std::atomic<bool> m_producerWaiting{false};
            std::atomic<bool> m_stop{false};
            std::atomic<uint32_t> m_pendingPresents{0};

            std::atomic<std::thread::id> m_workerId{};
            uint32_t m_workerCurrentFbrst = 0u;
            std::atomic<uint32_t> m_latestVpuStatBits{0};
            std::atomic<bool> m_hasVpuStatUpdate{false};

            std::mutex m_waitMutex;
            std::condition_variable m_workCv;
            std::condition_variable m_spaceCv;
            std::condition_variable m_idleCv;
            std::thread m_worker;
        };

        std::mutex g_registryMutex;
        std::atomic<uint32_t> g_workerCount{0u};
        std::unordered_map<const PS2Memory *, std::unique_ptr<MtvuWorker>> g_workers;

        MtvuWorker *findWorker(const PS2Memory *memory)
        {
            if (!memory || !isMtvuEnvEnabled() || g_workerCount.load(std::memory_order_acquire) == 0u)
            {
                return nullptr;
            }
            std::lock_guard<std::mutex> lock(g_registryMutex);
            auto it = g_workers.find(memory);
            return it != g_workers.end() ? it->second.get() : nullptr;
        }
    } // namespace

    void attach(PS2Memory *memory,
                GS *gs,
                VU1Interpreter *vu1,
                GifArbiter *arbiter,
                std::function<uint32_t()> readFbrstFn,
                std::function<void(uint32_t)> syncVpuStatFn)
    {
        if (!memory || !isMtvuEnvEnabled())
        {
            return;
        }
        std::unique_ptr<MtvuWorker> oldWorker;
        {
            std::lock_guard<std::mutex> lock(g_registryMutex);
            auto it = g_workers.find(memory);
            if (it != g_workers.end())
            {
                oldWorker = std::move(it->second);
                g_workers.erase(it);
                g_workerCount.store(static_cast<uint32_t>(g_workers.size()), std::memory_order_release);
            }
        }
        oldWorker.reset();

        auto worker = std::make_unique<MtvuWorker>(
            memory, gs, vu1, arbiter, std::move(readFbrstFn), std::move(syncVpuStatFn));
        std::lock_guard<std::mutex> lock(g_registryMutex);
        g_workers[memory] = std::move(worker);
        g_workerCount.store(static_cast<uint32_t>(g_workers.size()), std::memory_order_release);
    }

    void detach(PS2Memory *memory)
    {
        if (!memory)
        {
            return;
        }
        std::unique_ptr<MtvuWorker> oldWorker;
        {
            std::lock_guard<std::mutex> lock(g_registryMutex);
            auto it = g_workers.find(memory);
            if (it != g_workers.end())
            {
                oldWorker = std::move(it->second);
                g_workers.erase(it);
                g_workerCount.store(static_cast<uint32_t>(g_workers.size()), std::memory_order_release);
            }
        }
        oldWorker.reset();
    }

    bool isActive(const PS2Memory *memory) noexcept
    {
        return findWorker(memory) != nullptr;
    }

    bool isWorkerThread(const PS2Memory *memory) noexcept
    {
        MtvuWorker *w = findWorker(memory);
        return w != nullptr && w->isWorkerThread();
    }

    uint32_t readFbrst(const PS2Memory *memory)
    {
        MtvuWorker *w = findWorker(memory);
        return w ? w->readFbrstFromEe() : 0u;
    }

    bool workerContext(const PS2Memory *memory, uint32_t &outFbrst) noexcept
    {
        MtvuWorker *w = findWorker(memory);
        return w != nullptr && w->workerContext(outFbrst);
    }

    void publishWorkerVpuStat(const PS2Memory *memory, uint32_t dAndTBits) noexcept
    {
        if (MtvuWorker *w = findWorker(memory))
        {
            w->publishWorkerVpuStat(dAndTBits);
        }
    }

    bool enqueueGifPath3(PS2Memory *memory, const uint8_t *data, uint32_t sizeBytes)
    {
        MtvuWorker *w = findWorker(memory);
        if (!w || w->isWorkerThread())
        {
            return false;
        }
        w->enqueueGifPath3(data, sizeBytes);
        return true;
    }

    bool enqueueGifPath3Segments(PS2Memory *memory, const DataSegment *segments, size_t segmentCount)
    {
        MtvuWorker *w = findWorker(memory);
        if (!w || w->isWorkerThread())
        {
            return false;
        }
        uint32_t totalBytes = 0u;
        return w->enqueueGifPath3Segments(segments, segmentCount, totalBytes);
    }

    bool enqueueVif1(PS2Memory *memory, const uint8_t *data, uint32_t sizeBytes, uint32_t vu0Fbrst)
    {
        MtvuWorker *w = findWorker(memory);
        if (!w || w->isWorkerThread())
        {
            return false;
        }
        w->enqueueVif1(data, sizeBytes, vu0Fbrst);
        return true;
    }

    bool enqueueVif1Segments(PS2Memory *memory, const DataSegment *segments, size_t segmentCount, uint32_t vu0Fbrst)
    {
        MtvuWorker *w = findWorker(memory);
        if (!w || w->isWorkerThread())
        {
            return false;
        }
        return w->enqueueVif1Segments(segments, segmentCount, vu0Fbrst);
    }

    bool enqueueGsPrivWrite(PS2Memory *memory, uint32_t address, uint64_t value, uint32_t widthBytes)
    {
        MtvuWorker *w = findWorker(memory);
        if (!w || w->isWorkerThread())
        {
            return false;
        }
        w->enqueueGsPrivWrite(address, value, widthBytes);
        return true;
    }

    bool enqueueDrainAndKick(PS2Memory *memory)
    {
        MtvuWorker *w = findWorker(memory);
        if (!w || w->isWorkerThread())
        {
            return false;
        }
        w->enqueueDrainAndKick();
        return true;
    }

    bool enqueuePresentLatch(PS2Memory *memory)
    {
        MtvuWorker *w = findWorker(memory);
        if (!w || w->isWorkerThread())
        {
            return false;
        }
        w->enqueuePresentLatch();
        return true;
    }

    void waitIdle(const PS2Memory *memory)
    {
        if (MtvuWorker *w = findWorker(memory))
        {
            w->waitIdle();
        }
    }
} // namespace ps2x::mtvu
