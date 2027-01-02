#include "runtime/gs/gs_frontend.h"
#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/gs_hw_backend.h"
#include "runtime/gs/gs_shared_present.h"
#include "runtime/gs/gs_dump.h"
#include "runtime/bug_catcher.h"
#include "runtime/basara_settings.h"
#include "runtime/ps2_wasapi_audio.h"
#define BASARA_PCSX2_GS_IMPL
#include "runtime/gs/basara_pcsx2_gs.h"
#include "ps2_log.h"
#include "runtime/ps2_memory.h"
#include <atomic>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <mutex>
#include <sstream>
#include <thread>
#if defined(_MSC_VER)
#include <intrin.h>
#elif defined(__x86_64__)
#include <x86intrin.h>
#endif

extern std::atomic<uint64_t> g_profGsRingWaitUs;
extern std::atomic<uint64_t> g_profGsWorkTotalUs;
extern std::atomic<uint64_t> g_profGsWorkSubmitUs;
extern std::atomic<uint64_t> g_profGsWorkClutUs;
extern std::atomic<uint64_t> g_profGsWorkPresUs;
extern std::atomic<uint64_t> g_profGsWorkFlushUs;

namespace
{
    bool isGsRingPerfEnabled() noexcept
    {
        static const bool s_enabled = []()
        {
            if (const char *env = std::getenv("BASARA_PERF"); env && *env)
                return env[0] != '0';
            return false;
        }();
        return s_enabled;
    }
    static constexpr uint32_t kHostFrameWidth = 640u;

    GSPrimReg decodePrimRegister(uint64_t value)
    {
        GSPrimReg prim{};
        prim.type = static_cast<GSPrimType>(value & 0x7u);
        prim.iip = ((value >> 3) & 1u) != 0u;
        prim.tme = ((value >> 4) & 1u) != 0u;
        prim.fge = ((value >> 5) & 1u) != 0u;
        prim.abe = ((value >> 6) & 1u) != 0u;
        prim.aa1 = ((value >> 7) & 1u) != 0u;
        prim.fst = ((value >> 8) & 1u) != 0u;
        prim.ctxt = ((value >> 9) & 1u) != 0u;
        prim.fix = ((value >> 10) & 1u) != 0u;
        return prim;
    }

    static inline uint64_t loadLE64(const uint8_t *p)
    {
        uint64_t v;
        std::memcpy(&v, p, 8);
        return v;
    }

    struct PackedGifPacketTag
    {
        uint64_t lo = 0u;
        uint64_t hi = 0u;
        uint32_t payloadOffset = 0u;
        uint32_t nloop = 0u;
        uint32_t nreg = 0u;
        uint8_t regs[16]{};
    };

    template <typename Visitor>
    bool visitPackedGifPacket(const uint8_t *data, uint32_t sizeBytes, Visitor &&visitor)
    {
        uint32_t offset = 0u;
        while (offset + 16u <= sizeBytes)
        {
            PackedGifPacketTag tag{};
            tag.lo = loadLE64(data + offset);
            tag.hi = loadLE64(data + offset + 8u);

            const uint8_t flg = static_cast<uint8_t>((tag.lo >> 58u) & 0x3u);
            if (flg != GIF_FMT_PACKED)
                return false;

            tag.nloop = static_cast<uint32_t>(tag.lo & 0x7FFFu);
            tag.nreg = static_cast<uint32_t>((tag.lo >> 60u) & 0xFu);
            if (tag.nreg == 0u)
                tag.nreg = 16u;

            const uint64_t payloadBytes64 =
                static_cast<uint64_t>(tag.nloop) * static_cast<uint64_t>(tag.nreg) * 16ull;
            if (payloadBytes64 > 0xFFFFFFFFull)
                return false;

            offset += 16u;
            const uint32_t payloadBytes = static_cast<uint32_t>(payloadBytes64);
            if (payloadBytes > sizeBytes - offset)
                return false;

            tag.payloadOffset = offset;
            for (uint32_t i = 0u; i < tag.nreg; ++i)
                tag.regs[i] = static_cast<uint8_t>((tag.hi >> (i * 4u)) & 0xFu);

            if (!visitor(tag))
                return false;

            offset += payloadBytes;
        }

        return offset == sizeBytes;
    }

    bool validatePackedGifPacket(const uint8_t *data, uint32_t sizeBytes)
    {
        return visitPackedGifPacket(data, sizeBytes, [](const PackedGifPacketTag &)
                                    { return true; });
    }

    std::atomic<uint32_t> s_debugGifPacketCount{0};
    std::atomic<uint32_t> s_debugGsRegisterCount{0};
    std::atomic<uint32_t> s_debugGsPackedVertexCount{0};
    std::atomic<uint32_t> s_debugGsVertexKickCount{0};
    std::atomic<uint32_t> s_debugCopyRegCount{0};
    std::atomic<uint32_t> s_debugTexaWriteCount{0};
    std::atomic<uint32_t> s_debugCvFontUploadCount{0};
    std::atomic<uint32_t> s_debugLocalCopyCount{0};
}


static bool sameDrawStateFast(const GSDrawState &a, const GSDrawState &b)
{
    const GSPrimReg &pa = a.prim, &pb = b.prim;
    if (pa.type != pb.type || pa.iip != pb.iip || pa.tme != pb.tme ||
        pa.fge != pb.fge || pa.abe != pb.abe || pa.aa1 != pb.aa1 ||
        pa.fst != pb.fst || pa.ctxt != pb.ctxt || pa.fix != pb.fix)
        return false;
    const GSContext &ca = a.context, &cb = b.context;
    if (ca.frame.fbp != cb.frame.fbp || ca.frame.fbw != cb.frame.fbw ||
        ca.frame.psm != cb.frame.psm || ca.frame.fbmsk != cb.frame.fbmsk)
        return false;
    if (ca.scissor.x0 != cb.scissor.x0 || ca.scissor.x1 != cb.scissor.x1 ||
        ca.scissor.y0 != cb.scissor.y0 || ca.scissor.y1 != cb.scissor.y1)
        return false;
    if (ca.xyoffset.ofx != cb.xyoffset.ofx || ca.xyoffset.ofy != cb.xyoffset.ofy)
        return false;
    if (ca.zbuf.zbp != cb.zbuf.zbp || ca.zbuf.psm != cb.zbuf.psm || ca.zbuf.zmask != cb.zbuf.zmask)
        return false;
    if (ca.test != cb.test || ca.fba != cb.fba ||
        a.scanmsk != b.scanmsk || a.dimx != b.dimx || a.dthe != b.dthe || a.colclamp != b.colclamp)
        return false;
    if (pa.tme)
    {
        if (ca.tex0.tbp0 != cb.tex0.tbp0 || ca.tex0.tbw != cb.tex0.tbw || ca.tex0.psm != cb.tex0.psm ||
            ca.tex0.tw != cb.tex0.tw || ca.tex0.th != cb.tex0.th || ca.tex0.tcc != cb.tex0.tcc ||
            ca.tex0.tfx != cb.tex0.tfx || ca.tex0.cbp != cb.tex0.cbp || ca.tex0.cpsm != cb.tex0.cpsm ||
            ca.tex0.csm != cb.tex0.csm || ca.tex0.csa != cb.tex0.csa ||
            ca.clamp != cb.clamp || a.textureWidth != b.textureWidth || a.textureHeight != b.textureHeight ||
            a.linearFilter != b.linearFilter ||
            a.texa.ta0 != b.texa.ta0 || a.texa.aem != b.texa.aem || a.texa.ta1 != b.texa.ta1 ||
            a.texclut.cbw != b.texclut.cbw || a.texclut.cou != b.texclut.cou || a.texclut.cov != b.texclut.cov)
            return false;
    }
    if (pa.abe && (ca.alpha != cb.alpha || a.pabe != b.pabe))
        return false;
    if (pa.fge && (a.fogR != b.fogR || a.fogG != b.fogG || a.fogB != b.fogB))
        return false;
    return true;
}

class ThreadedGsBackend final : public GSRasterBackend
{
public:
    static constexpr uint64_t kRingBytes = 64u << 20;
    static constexpr uint64_t kMaxQueuedBytes = 48u << 20;
    static constexpr uint32_t kInlineMax = 1u << 20;
    static constexpr uint32_t kMaxInFlightPresents = 4u;

    enum class RecOp : uint32_t
    {
        Wrap = 0,
        DrawState,
        Prim,
        PrimRun,
        LoadClut,
        BeginTransfer,
        UploadInline,
        UploadHeap,
        Flush,
        TextureFlush,
        ClearFramebuffer,
        SyncFinish,
        AsyncPresent,
    };

    struct alignas(16) RecHeader
    {
        uint32_t op;
        uint32_t size;
        uint32_t aux;
        uint32_t pad;
    };
    static_assert(sizeof(RecHeader) == 16u);

    explicit ThreadedGsBackend(std::unique_ptr<GSRasterBackend> inner)
        : m_inner(std::move(inner)),
          m_hwInner(dynamic_cast<GSHwBackend *>(m_inner.get()))
    {
        m_ring = new uint8_t[kRingBytes];
        if (const char *s = std::getenv("GOW_GS_STAGE_SPIN_US"))
            m_spinUs = static_cast<uint32_t>(std::max(0, std::atoi(s)));
    }

    ~ThreadedGsBackend() override
    {
        shutdownWorker();
        delete[] m_ring;
        m_ring = nullptr;
    }

    void Initialize(uint8_t *vram, uint32_t vramSize) override
    {
        std::lock_guard<std::mutex> lock(m_producerMutex);
        m_hasLastState = false;
        m_shadowTransfer = {};
        if (!m_started)
        {
            m_initVram = vram;
            m_initVramSize = vramSize;
            m_stop.store(false, std::memory_order_relaxed);
            m_started = true;
            m_worker = std::thread(&ThreadedGsBackend::workerMain, this);
            std::unique_lock<std::mutex> ilock(m_initMutex);
            m_initCv.wait(ilock, [this] { return m_initialized; });
            return;
        }
        runSync([this, vram, vramSize] { m_inner->Initialize(vram, vramSize); });
    }

    void Reset() override
    {
        std::lock_guard<std::mutex> lock(m_producerMutex);
        m_hasLastState = false;
        m_shadowTransfer = {};
        runSync([this] { m_inner->Reset(); });
    }

    void Submit(const GSPrimitiveBatch &batch) override
    {
        std::lock_guard<std::mutex> lock(m_producerMutex);
        if (!m_hasLastState || !sameDrawStateFast(m_lastState, batch.state))
        {
            pushRecord(RecOp::DrawState, 0u, &batch.state, sizeof(GSDrawState));
            m_lastState = batch.state;
            m_hasLastState = true;
        }
        const uint32_t vc = std::min<uint32_t>(batch.vertexCount, 3u);
        pushRecord(RecOp::Prim, vc, batch.vertices.data(), vc * static_cast<uint32_t>(sizeof(GSVertex)));
    }

    void SubmitRun(const GSDrawState &state, const GSVertex *verts, const uint8_t *counts, uint32_t primCount, uint32_t totalVerts)
    {
        (void)totalVerts;
        if (primCount == 0u || !verts || !counts)
            return;
        std::lock_guard<std::mutex> lock(m_producerMutex);
        if (!m_hasLastState || !sameDrawStateFast(m_lastState, state))
        {
            pushRecord(RecOp::DrawState, 0u, &state, sizeof(GSDrawState));
            m_lastState = state;
            m_hasLastState = true;
        }
        if (!m_started || m_stop.load(std::memory_order_relaxed))
            return;
        uint32_t primOffset = 0u;
        uint32_t vertOffset = 0u;
        while (primOffset < primCount)
        {
            uint32_t chunkPrims = 0u;
            uint32_t chunkVerts = 0u;
            while (primOffset + chunkPrims < primCount)
            {
                const uint32_t vc = std::min<uint32_t>(counts[primOffset + chunkPrims], 3u);
                const uint32_t nextPrims = chunkPrims + 1u;
                const uint32_t nextVerts = chunkVerts + vc;
                const uint32_t nextBytes = static_cast<uint32_t>(align16(nextPrims)) +
                                           nextVerts * static_cast<uint32_t>(sizeof(GSVertex));
                if (nextBytes > kInlineMax)
                    break;
                chunkPrims = nextPrims;
                chunkVerts = nextVerts;
            }
            if (chunkPrims == 0u)
                break;
            const uint32_t countsAligned = static_cast<uint32_t>(align16(chunkPrims));
            const uint32_t vertsBytes = chunkVerts * static_cast<uint32_t>(sizeof(GSVertex));
            const uint32_t payloadBytes = countsAligned + vertsBytes;
            const uint64_t recBytes = sizeof(RecHeader) + align16(payloadBytes);
            for (;;)
            {
                const uint64_t head = m_head.load(std::memory_order_relaxed);
                const uint64_t tail = m_tail.load(std::memory_order_acquire);
                const uint64_t used = head - tail;
                const uint64_t offset = head & (kRingBytes - 1u);
                const uint64_t tailSpace = kRingBytes - offset;
                if (tailSpace < recBytes)
                {
                    if (used + tailSpace <= kMaxQueuedBytes)
                    {
                        RecHeader wrap{static_cast<uint32_t>(RecOp::Wrap), 0u, 0u, 0u};
                        std::memcpy(m_ring + offset, &wrap, sizeof(wrap));
                        m_head.store(head + tailSpace, std::memory_order_release);
                        continue;
                    }
                }
                else if (used + recBytes <= kMaxQueuedBytes)
                {
                    RecHeader hdr{static_cast<uint32_t>(RecOp::PrimRun), payloadBytes, chunkPrims, chunkVerts};
                    std::memcpy(m_ring + offset, &hdr, sizeof(hdr));
                    uint8_t *dst = m_ring + offset + sizeof(RecHeader);
                    std::memcpy(dst, counts + primOffset, chunkPrims);
                    if (vertsBytes != 0u)
                        std::memcpy(dst + countsAligned, verts + vertOffset, vertsBytes);
                    m_head.store(head + recBytes, std::memory_order_release);
                    if (m_sleeping.load(std::memory_order_seq_cst))
                    {
                        std::lock_guard<std::mutex> wlock(m_waitMutex);
                        m_workCv.notify_one();
                    }
                    break;
                }
                const bool perfOn = isGsRingPerfEnabled();
                const auto waitT0 = perfOn ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                std::unique_lock<std::mutex> wlock(m_waitMutex);
                m_producerWaiting.store(true, std::memory_order_seq_cst);
                m_spaceCv.wait(wlock, [this, recBytes]
                               {
                                   if (m_stop.load(std::memory_order_relaxed))
                                       return true;
                                   const uint64_t h = m_head.load(std::memory_order_relaxed);
                                   const uint64_t t = m_tail.load(std::memory_order_acquire);
                                   return (h - t) + recBytes <= kMaxQueuedBytes;
                               });
                m_producerWaiting.store(false, std::memory_order_relaxed);
                if (perfOn)
                {
                    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                                        std::chrono::steady_clock::now() - waitT0)
                                        .count();
                    if (us > 0)
                        g_profGsRingWaitUs.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
                }
                if (m_stop.load(std::memory_order_relaxed))
                    return;
            }
            primOffset += chunkPrims;
            vertOffset += chunkVerts;
        }
    }

    void LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut) override
    {
        struct Payload { GSTex0Reg tex0; GSTexClutReg texclut; } p{tex0, texclut};
        std::lock_guard<std::mutex> lock(m_producerMutex);
        pushRecord(RecOp::LoadClut, 0u, &p, sizeof(p));
    }

    void BeginTransfer(const GSTransferCommand &command) override
    {
        std::lock_guard<std::mutex> lock(m_producerMutex);
        m_shadowTransfer.direction = command.direction;
        m_shadowTransfer.x = command.trxpos.dsax;
        m_shadowTransfer.y = command.trxpos.dsay;
        m_shadowTransfer.totalPixels = static_cast<uint32_t>(command.trxreg.rrw) * static_cast<uint32_t>(command.trxreg.rrh);
        m_shadowTransfer.copiedPixels = 0u;
        if (command.direction != 0u)
        {
            runSync([this, command] { m_inner->BeginTransfer(command); });
            return;
        }
        pushRecord(RecOp::BeginTransfer, 0u, &command, sizeof(command));
    }

    void UploadImage(const uint8_t *data, uint32_t sizeBytes) override
    {
        if (!data || sizeBytes == 0u)
            return;
        std::lock_guard<std::mutex> lock(m_producerMutex);
        if (sizeBytes <= kInlineMax)
        {
            pushRecord(RecOp::UploadInline, 0u, data, sizeBytes);
        }
        else
        {
            auto *heapVec = new std::vector<uint8_t>(data, data + sizeBytes);
            pushRecord(RecOp::UploadHeap, sizeBytes, &heapVec, sizeof(heapVec));
        }
    }

    void Flush() override
    {
        std::lock_guard<std::mutex> lock(m_producerMutex);
        pushRecord(RecOp::Flush, 0u, nullptr, 0u);
    }

    void TextureFlush() override
    {
        std::lock_guard<std::mutex> lock(m_producerMutex);
        pushRecord(RecOp::TextureFlush, 0u, nullptr, 0u);
    }

    void Sync(GSSyncReason reason) override
    {
        std::lock_guard<std::mutex> lock(m_producerMutex);
        if (reason == GSSyncReason::Finish)
        {
            pushRecord(RecOp::SyncFinish, 0u, nullptr, 0u);
            return;
        }
        runSync([this, reason] { m_inner->Sync(reason); });
    }

    PresentationFrame Present(const GSPresentationRequest &request) override
    {
        PresentationFrame frame;
        std::lock_guard<std::mutex> lock(m_producerMutex);
        runSync([this, &request, &frame]
                {
                    m_inner->Flush();
                    m_inner->Sync(GSSyncReason::Presentation);
                    frame = m_inner->Present(request);
                });
        return frame;
    }

    void EnqueueAsyncPresent(const GSPresentationRequest &request, std::function<void(PresentationFrame &&)> publishFn)
    {
        std::lock_guard<std::mutex> lock(m_producerMutex);
        {
            const bool perfOn = isGsRingPerfEnabled();
            const auto waitT0 = perfOn ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
            std::unique_lock<std::mutex> plock(m_presentMutex);
            m_presentCv.wait(plock, [this]
                             { return m_inFlightPresents.load(std::memory_order_acquire) < kMaxInFlightPresents ||
                                      m_stop.load(std::memory_order_acquire); });
            if (perfOn)
            {
                const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                                    std::chrono::steady_clock::now() - waitT0)
                                    .count();
                if (us > 0)
                    g_profGsRingWaitUs.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
            }
            if (m_stop.load(std::memory_order_acquire))
                return;
            m_inFlightPresents.fetch_add(1u, std::memory_order_acq_rel);
            m_presentQueue.push_back({request, std::move(publishFn)});
        }
        pushRecord(RecOp::AsyncPresent, 0u, nullptr, 0u);
    }

    bool ClearFramebuffer(const GSContext &context, uint32_t rgba) override
    {
        struct Payload { GSContext context; uint32_t rgba; } p{context, rgba};
        std::lock_guard<std::mutex> lock(m_producerMutex);
        pushRecord(RecOp::ClearFramebuffer, 0u, &p, sizeof(p));
        return true;
    }

    uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) override
    {
        uint32_t out = 0u;
        std::lock_guard<std::mutex> lock(m_producerMutex);
        runSync([this, dst, maxBytes, &out] { out = m_inner->ConsumeLocalToHostBytes(dst, maxBytes); });
        return out;
    }

    uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override
    {
        uint32_t out = 0u;
        std::lock_guard<std::mutex> lock(m_producerMutex);
        const_cast<ThreadedGsBackend *>(this)->runSync([this, psm, base, bw, x, y, &out]
                                                       { out = m_inner->ReadVram(psm, base, bw, x, y); });
        return out;
    }

    void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override
    {
        std::lock_guard<std::mutex> lock(m_producerMutex);
        runSync([this, psm, base, bw, x, y, value] { m_inner->WriteVram(psm, base, bw, x, y, value); });
    }

    void SnapshotVram(std::vector<uint8_t> &out) const override
    {
        std::lock_guard<std::mutex> lock(m_producerMutex);
        const_cast<ThreadedGsBackend *>(this)->runSync([this, &out] { m_inner->SnapshotVram(out); });
    }

    GSTransferSnapshot GetTransferSnapshot() const override
    {
        std::lock_guard<std::mutex> lock(m_producerMutex);
        return m_shadowTransfer;
    }

private:
    struct PresentJob
    {
        GSPresentationRequest request;
        std::function<void(PresentationFrame &&)> publish;
    };

    struct SyncJob
    {
        std::function<void()> fn;
        bool done = false;
    };

    static constexpr uint64_t align16(uint64_t v) { return (v + 15ull) & ~15ull; }

    void pushRecord(RecOp op, uint32_t aux, const void *payload, uint32_t size)
    {
        if (!m_started || m_stop.load(std::memory_order_relaxed))
            return;
        const uint64_t recBytes = sizeof(RecHeader) + align16(size);
        for (;;)
        {
            const uint64_t head = m_head.load(std::memory_order_relaxed);
            const uint64_t tail = m_tail.load(std::memory_order_acquire);
            const uint64_t used = head - tail;
            const uint64_t offset = head & (kRingBytes - 1u);
            const uint64_t tailSpace = kRingBytes - offset;
            if (tailSpace < recBytes)
            {
                if (used + tailSpace <= kMaxQueuedBytes)
                {
                    RecHeader wrap{static_cast<uint32_t>(RecOp::Wrap), 0u, 0u, 0u};
                    std::memcpy(m_ring + offset, &wrap, sizeof(wrap));
                    m_head.store(head + tailSpace, std::memory_order_release);
                    continue;
                }
            }
            else if (used + recBytes <= kMaxQueuedBytes)
            {
                RecHeader hdr{static_cast<uint32_t>(op), size, aux, 0u};
                std::memcpy(m_ring + offset, &hdr, sizeof(hdr));
                if (size > 0u && payload)
                    std::memcpy(m_ring + offset + sizeof(RecHeader), payload, size);
                m_head.store(head + recBytes, std::memory_order_release);
                if (m_sleeping.load(std::memory_order_seq_cst))
                {
                    std::lock_guard<std::mutex> wlock(m_waitMutex);
                    m_workCv.notify_one();
                }
                return;
            }
            const bool perfOn = isGsRingPerfEnabled();
            const auto waitT0 = perfOn ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
            std::unique_lock<std::mutex> wlock(m_waitMutex);
            m_producerWaiting.store(true, std::memory_order_seq_cst);
            m_spaceCv.wait(wlock, [this, recBytes]
                           {
                               if (m_stop.load(std::memory_order_relaxed))
                                   return true;
                               const uint64_t h = m_head.load(std::memory_order_relaxed);
                               const uint64_t t = m_tail.load(std::memory_order_acquire);
                               return (h - t) + recBytes <= kMaxQueuedBytes;
                           });
            m_producerWaiting.store(false, std::memory_order_relaxed);
            if (perfOn)
            {
                const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                                    std::chrono::steady_clock::now() - waitT0)
                                    .count();
                if (us > 0)
                    g_profGsRingWaitUs.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
            }
            if (m_stop.load(std::memory_order_relaxed))
                return;
        }
    }

    template <typename Fn>
    void runSync(Fn &&fn)
    {
        if (!m_started || std::this_thread::get_id() == m_worker.get_id())
        {
            fn();
            return;
        }
        SyncJob job{std::function<void()>(std::forward<Fn>(fn)), false};
        {
            std::lock_guard<std::mutex> slock(m_syncMutex);
            m_syncQueue.push_back(&job);
        }
        if (m_sleeping.load(std::memory_order_seq_cst))
        {
            std::lock_guard<std::mutex> wlock(m_waitMutex);
            m_workCv.notify_one();
        }
        std::unique_lock<std::mutex> slock(m_syncMutex);
        m_syncCv.wait(slock, [&job, this] { return job.done || m_stop.load(std::memory_order_acquire); });
    }

    bool hasRingWork() const
    {
        return m_head.load(std::memory_order_acquire) != m_tail.load(std::memory_order_relaxed);
    }

    bool hasSyncWork()
    {
        std::lock_guard<std::mutex> slock(m_syncMutex);
        return !m_syncQueue.empty();
    }

    void processRing()
    {
        const bool perfOn = isGsRingPerfEnabled();
        const auto ringT0 = perfOn ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        const uint64_t end = m_head.load(std::memory_order_acquire);
        uint64_t tail = m_tail.load(std::memory_order_relaxed);
        uint64_t publishedTail = tail;
        uint32_t recsSincePublish = 0u;
        const auto publishTail = [&]()
        {
            if (tail == publishedTail)
                return;
            m_tail.store(tail, std::memory_order_release);
            publishedTail = tail;
            recsSincePublish = 0u;
            if (m_producerWaiting.load(std::memory_order_seq_cst))
            {
                std::lock_guard<std::mutex> wlock(m_waitMutex);
                m_spaceCv.notify_all();
            }
        };
        while (tail != end)
        {
            const uint64_t offset = tail & (kRingBytes - 1u);
            RecHeader hdr;
            std::memcpy(&hdr, m_ring + offset, sizeof(hdr));
            const RecOp op = static_cast<RecOp>(hdr.op);
            if (op == RecOp::Wrap)
            {
                tail += kRingBytes - offset;
                continue;
            }
            const uint8_t *body = m_ring + offset + sizeof(RecHeader);
            const auto opT0 = perfOn ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
            switch (op)
            {
            case RecOp::DrawState:
                std::memcpy(&m_workerBatch.state, body, sizeof(GSDrawState));
                break;
            case RecOp::Prim:
                m_workerBatch.vertexCount = static_cast<uint8_t>(hdr.aux);
                std::memcpy(m_workerBatch.vertices.data(), body, hdr.size);
                for (uint32_t i = hdr.aux; i < 3u; ++i)
                    m_workerBatch.vertices[i] = GSVertex{};
                m_inner->Submit(m_workerBatch);
                if (perfOn)
                {
                    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - opT0).count();
                    if (us > 0) g_profGsWorkSubmitUs.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
                }
                break;
            case RecOp::PrimRun:
            {
                const uint32_t primCount = hdr.aux;
                const uint32_t countsAligned = static_cast<uint32_t>(align16(primCount));
                const uint8_t *counts = body;
                const GSVertex *verts = reinterpret_cast<const GSVertex *>(body + countsAligned);
                if (m_hwInner)
                {
                    m_hwInner->SubmitRun(m_workerBatch.state, verts, counts, primCount);
                }
                else
                {
                    uint32_t vIdx = 0u;
                    for (uint32_t i = 0u; i < primCount; ++i)
                    {
                        const uint32_t vc = counts[i];
                        m_workerBatch.vertexCount = static_cast<uint8_t>(vc);
                        for (uint32_t k = 0u; k < vc; ++k)
                            m_workerBatch.vertices[k] = verts[vIdx + k];
                        vIdx += vc;
                        m_inner->Submit(m_workerBatch);
                    }
                }
                if (perfOn)
                {
                    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - opT0).count();
                    if (us > 0) g_profGsWorkSubmitUs.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
                }
                break;
            }
            case RecOp::LoadClut:
            {
                struct Payload { GSTex0Reg tex0; GSTexClutReg texclut; } p;
                std::memcpy(&p, body, sizeof(p));
                m_inner->LoadClut(p.tex0, p.texclut);
                if (perfOn)
                {
                    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - opT0).count();
                    if (us > 0) g_profGsWorkClutUs.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
                }
                break;
            }
            case RecOp::BeginTransfer:
            {
                GSTransferCommand cmd;
                std::memcpy(&cmd, body, sizeof(cmd));
                m_inner->BeginTransfer(cmd);
                break;
            }
            case RecOp::UploadInline:
                m_inner->UploadImage(body, hdr.size);
                break;
            case RecOp::UploadHeap:
            {
                std::vector<uint8_t> *vec = nullptr;
                std::memcpy(&vec, body, sizeof(vec));
                m_inner->UploadImage(vec->data(), static_cast<uint32_t>(vec->size()));
                delete vec;
                break;
            }
            case RecOp::Flush:
                m_inner->Flush();
                if (perfOn)
                {
                    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - opT0).count();
                    if (us > 0) g_profGsWorkFlushUs.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
                }
                break;
            case RecOp::TextureFlush:
                m_inner->TextureFlush();
                if (perfOn)
                {
                    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - opT0).count();
                    if (us > 0) g_profGsWorkFlushUs.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
                }
                break;
            case RecOp::ClearFramebuffer:
            {
                struct Payload { GSContext context; uint32_t rgba; } p;
                std::memcpy(&p, body, sizeof(p));
                m_inner->ClearFramebuffer(p.context, p.rgba);
                if (perfOn)
                {
                    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - opT0).count();
                    if (us > 0) g_profGsWorkFlushUs.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
                }
                break;
            }
            case RecOp::SyncFinish:
                m_inner->Flush();
                m_inner->Sync(GSSyncReason::Finish);
                if (perfOn)
                {
                    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - opT0).count();
                    if (us > 0) g_profGsWorkFlushUs.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
                }
                break;
            case RecOp::AsyncPresent:
            {
                PresentJob job;
                {
                    std::lock_guard<std::mutex> plock(m_presentMutex);
                    job = std::move(m_presentQueue.front());
                    m_presentQueue.pop_front();
                }
                m_inner->Flush();
                m_inner->Sync(GSSyncReason::Presentation);
                PresentationFrame frame = m_inner->Present(job.request);
                if (job.publish)
                    job.publish(std::move(frame));
                m_inFlightPresents.fetch_sub(1u, std::memory_order_acq_rel);
                m_presentCv.notify_all();
                if (perfOn)
                {
                    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - opT0).count();
                    if (us > 0) g_profGsWorkPresUs.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
                }
                break;
            }
            default:
                break;
            }
            tail += sizeof(RecHeader) + align16(hdr.size);
            ++recsSincePublish;
            if (recsSincePublish >= 32u || op == RecOp::AsyncPresent || op == RecOp::SyncFinish ||
                m_producerWaiting.load(std::memory_order_acquire))
            {
                publishTail();
            }
        }
        publishTail();
        if (perfOn)
        {
            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - ringT0).count();
            if (us > 0) g_profGsWorkTotalUs.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
        }
    }

    void workerMain()
    {
        ps2x::audio::boostCurrentThreadPriority(1);
        m_inner->Initialize(m_initVram, m_initVramSize);
        {
            std::lock_guard<std::mutex> ilock(m_initMutex);
            m_initialized = true;
        }
        m_initCv.notify_all();

        for (;;)
        {
            if (hasRingWork())
            {
                m_busy.store(true, std::memory_order_seq_cst);
                processRing();
                m_busy.store(false, std::memory_order_seq_cst);
                continue;
            }
            {
                std::unique_lock<std::mutex> slock(m_syncMutex);
                if (!m_syncQueue.empty())
                {
                    SyncJob *job = m_syncQueue.front();
                    m_syncQueue.pop_front();
                    slock.unlock();
                    if (!hasRingWork())
                    {
                        m_busy.store(true, std::memory_order_seq_cst);
                        job->fn();
                        m_busy.store(false, std::memory_order_seq_cst);
                    }
                    else
                    {
                        processRing();
                        job->fn();
                    }
                    slock.lock();
                    job->done = true;
                    slock.unlock();
                    m_syncCv.notify_all();
                    continue;
                }
            }
            if (m_stop.load(std::memory_order_acquire))
                break;
            if (m_spinUs != 0u)
            {
                const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(m_spinUs);
                for (uint32_t n = 1u; !hasRingWork() && !hasSyncWork() && !m_stop.load(std::memory_order_relaxed); ++n)
                {
#if defined(_M_X64) || defined(__x86_64__)
                    _mm_pause();
#else
                    std::this_thread::yield();
#endif
                    if ((n & 63u) == 0u && std::chrono::steady_clock::now() >= until)
                        break;
                }
                if (hasRingWork() || hasSyncWork() || m_stop.load(std::memory_order_relaxed))
                    continue;
            }
            std::unique_lock<std::mutex> wlock(m_waitMutex);
            m_sleeping.store(true, std::memory_order_seq_cst);
            m_workCv.wait(wlock, [this]
                          { return hasRingWork() || hasSyncWork() || m_stop.load(std::memory_order_acquire); });
            m_sleeping.store(false, std::memory_order_relaxed);
        }

        m_inner.reset();
    }

    void shutdownWorker()
    {
        if (!m_started)
        {
            m_inner.reset();
            return;
        }
        m_stop.store(true, std::memory_order_release);
        {
            std::lock_guard<std::mutex> wlock(m_waitMutex);
            m_workCv.notify_all();
            m_spaceCv.notify_all();
        }
        m_presentCv.notify_all();
        m_syncCv.notify_all();
        if (m_worker.joinable())
            m_worker.join();
        m_started = false;
    }

    std::unique_ptr<GSRasterBackend> m_inner;
    uint8_t *m_ring = nullptr;
    uint32_t m_spinUs = 50u;
    bool m_started = false;
    uint8_t *m_initVram = nullptr;
    uint32_t m_initVramSize = 0u;
    std::mutex m_initMutex;
    std::condition_variable m_initCv;
    bool m_initialized = false;
    GSHwBackend *m_hwInner = nullptr;

    mutable std::mutex m_producerMutex;
    GSDrawState m_lastState{};
    bool m_hasLastState = false;
    GSTransferSnapshot m_shadowTransfer{};
    GSPrimitiveBatch m_workerBatch{};

    alignas(64) std::atomic<uint64_t> m_head{0};
    alignas(64) std::atomic<uint64_t> m_tail{0};
    alignas(64) std::atomic<bool> m_busy{false};
    std::atomic<bool> m_sleeping{false};
    std::atomic<bool> m_producerWaiting{false};
    std::atomic<bool> m_stop{false};

    std::mutex m_waitMutex;
    std::condition_variable m_workCv;
    std::condition_variable m_spaceCv;

    std::mutex m_syncMutex;
    std::condition_variable m_syncCv;
    std::deque<SyncJob *> m_syncQueue;

    std::mutex m_presentMutex;
    std::condition_variable m_presentCv;
    std::atomic<uint32_t> m_inFlightPresents{0};
    std::deque<PresentJob> m_presentQueue;

    std::thread m_worker;
};

struct GsRunStaging
{
    static constexpr uint32_t kMaxPrims = 512u;
    const GS *owner = nullptr;
    ThreadedGsBackend *backend = nullptr;
    bool stateBuilt = false;
    GSDrawState state{};
    uint32_t primCount = 0u;
    uint32_t vertCount = 0u;
    GSVertex verts[kMaxPrims * 3u]{};
    uint8_t counts[kMaxPrims]{};
};
static thread_local GsRunStaging t_gsRun;

static inline void flushGsRun(const GS *gs)
{
    if (t_gsRun.owner == gs && t_gsRun.primCount != 0u && t_gsRun.backend)
    {
        t_gsRun.backend->SubmitRun(t_gsRun.state, t_gsRun.verts, t_gsRun.counts, t_gsRun.primCount, t_gsRun.vertCount);
        t_gsRun.primCount = 0u;
        t_gsRun.vertCount = 0u;
    }
}

struct GsRunScope
{
    const GS *gs;
    ~GsRunScope() { flushGsRun(gs); }
};

static std::unique_ptr<GSRasterBackend> createDefaultGsBackend()
{
    if (const char *sw = std::getenv("PS2X_GS_SW"); sw && *sw == '1')
    {
        std::cout << "[gs] Using software GSCpuBackend (PS2X_GS_SW=1)" << std::endl;
        return std::make_unique<GSCpuBackend>();
    }
    if (ps2x::pcsx2_gs::isRequested())
    {
        if (ps2x::pcsx2_gs::initialize())
        {
            return std::make_unique<ps2x::pcsx2_gs::GSPcsx2ProxyBackend>();
        }
        std::cerr << "[pcsx2-gs] Falling back to OpenGL GSHwBackend" << std::endl;
    }
    auto hw = std::make_unique<GSHwBackend>();
    if (ps2x::gs_dump::g_replayActive.load(std::memory_order_acquire))
    {
        std::cout << "[gs] Synchronous GSHwBackend for GS dump replay" << std::endl;
        return hw;
    }
    const char *th = std::getenv("BASARA_GS_THREAD");
    if (th && th[0] == '0')
    {
        std::cout << "[gs] Async GS render thread disabled (BASARA_GS_THREAD=0)" << std::endl;
        return hw;
    }
    return std::make_unique<ThreadedGsBackend>(std::move(hw));
}

namespace
{
    std::mutex s_gsMemBindMutex;
    std::vector<std::tuple<GS *, uint8_t *, uint32_t>> s_gsMemBindings;

    void registerGsMemoryBinding(GS *gs, uint8_t *vram, uint32_t vramSize)
    {
        std::lock_guard<std::mutex> lock(s_gsMemBindMutex);
        for (auto &entry : s_gsMemBindings)
        {
            if (std::get<0>(entry) == gs)
            {
                std::get<1>(entry) = vram;
                std::get<2>(entry) = vramSize;
                return;
            }
        }
        s_gsMemBindings.emplace_back(gs, vram, vramSize);
    }

    bool lookupGsMemoryBinding(GS *gs, uint8_t *&outVram, uint32_t &outSize)
    {
        std::lock_guard<std::mutex> lock(s_gsMemBindMutex);
        for (const auto &entry : s_gsMemBindings)
        {
            if (std::get<0>(entry) == gs)
            {
                outVram = std::get<1>(entry);
                outSize = std::get<2>(entry);
                return outVram != nullptr && outSize >= ps2x::gs_dump::kVramBytes;
            }
        }
        return false;
    }

    thread_local int t_gifRecordDepth = 0;
    thread_local bool t_skipPcsx2ResetForLoadState = false;

    struct GifRecordDepthGuard
    {
        GifRecordDepthGuard() { ++t_gifRecordDepth; }
        ~GifRecordDepthGuard() { --t_gifRecordDepth; }
    };

    struct GsDumpCaptureManager
    {
        std::mutex mutex;
        bool pending = false;
        bool active = false;
        std::ofstream file;
        std::filesystem::path targetPath;
        int requestedFrames = 3;
        int framesRemaining = 0;
        uint64_t captureAfterTick = 0;
        uint64_t packetsWritten = 0;
        uint64_t bytesWritten = 0;
        uint32_t crc = 0;
        std::string serial = "SLPM-66848";
        std::string lastSavedPath;
        std::string lastError;
        std::vector<uint8_t> scratchPacket;

        void syncFlagLocked()
        {
            ps2x::gs_dump::g_captureArmedOrActive.store(pending || active, std::memory_order_release);
        }

        void closeSuccessLocked()
        {
            if (file.is_open())
            {
                file.flush();
                file.close();
            }
            lastSavedPath = targetPath.string();
            std::fprintf(stderr, "[gs-dump] Saved %d frame(s), %llu packets (%llu bytes) -> %s\n",
                         requestedFrames,
                         static_cast<unsigned long long>(packetsWritten),
                         static_cast<unsigned long long>(bytesWritten),
                         lastSavedPath.c_str());
            pending = false;
            active = false;
            framesRemaining = 0;
            syncFlagLocked();
        }

        void failLocked(const std::string &msg)
        {
            if (file.is_open())
            {
                file.close();
            }
            lastError = msg;
            std::fprintf(stderr, "[gs-dump] Error: %s\n", msg.c_str());
            pending = false;
            active = false;
            framesRemaining = 0;
            syncFlagLocked();
        }

        void writeRawLocked(const void *ptr, size_t size)
        {
            if (!file.is_open() || size == 0u)
                return;
            file.write(reinterpret_cast<const char *>(ptr), static_cast<std::streamsize>(size));
            if (!file.good())
            {
                failLocked("Failed writing to " + targetPath.string());
                return;
            }
            bytesWritten += size;
        }

        void writeTransferLocked(ps2x::gs_dump::TransferPath pathId, const uint8_t *data, uint32_t sizeBytes)
        {
            if (!active || !data || sizeBytes < 16u)
                return;
            const uint32_t alignedSize = sizeBytes & ~15u;
            if (alignedSize == 0u)
                return;
            const uint8_t pktType = static_cast<uint8_t>(ps2x::gs_dump::PacketType::Transfer);
            const uint8_t pathByte = static_cast<uint8_t>(pathId);
            writeRawLocked(&pktType, 1u);
            writeRawLocked(&pathByte, 1u);
            writeRawLocked(&alignedSize, 4u);
            writeRawLocked(data, alignedSize);
            if (active)
                ++packetsWritten;
        }

        void startWithSnapshotLocked(const ps2x::gs_dump::FreezeStatePrefix &prefix,
                                     const std::vector<uint8_t> &vramSnap,
                                     const uint8_t privRegs[ps2x::gs_dump::kPrivRegsBytes],
                                     float suffixQ,
                                     uint64_t vsyncTick)
        {
            if (!pending || active)
                return;
            if (file.is_open())
                file.close();
            if (!targetPath.parent_path().empty())
            {
                std::error_code ec;
                std::filesystem::create_directories(targetPath.parent_path(), ec);
            }
            file.open(targetPath, std::ios::binary | std::ios::trunc);
            if (!file.is_open())
            {
                failLocked("Failed to open output GS dump file: " + targetPath.string());
                return;
            }

            const uint32_t marker = 0xFFFFFFFFu;
            const uint32_t serialBytes = static_cast<uint32_t>(serial.size());
            const uint32_t hdrSize = static_cast<uint32_t>(sizeof(ps2x::gs_dump::DumpHeader)) + serialBytes;
            ps2x::gs_dump::DumpHeader hdr{};
            hdr.stateVersion = ps2x::gs_dump::kStateVersion;
            hdr.stateSize = static_cast<uint32_t>(ps2x::gs_dump::kFreezeStateBytes);
            hdr.serialOffset = (serialBytes > 0u) ? static_cast<uint32_t>(sizeof(ps2x::gs_dump::DumpHeader)) : 0u;
            hdr.serialSize = serialBytes;
            hdr.crc = crc;

            auto blob = std::make_unique<ps2x::gs_dump::FreezeStateBlob>();
            blob->prefix = prefix;
            const size_t copyBytes = std::min<size_t>(vramSnap.size(), ps2x::gs_dump::kVramBytes);
            if (copyBytes > 0u)
                std::memcpy(blob->vram, vramSnap.data(), copyBytes);
            blob->suffix.q = suffixQ;

            packetsWritten = 0;
            bytesWritten = 0;
            active = true;

            writeRawLocked(&marker, sizeof(marker));
            writeRawLocked(&hdrSize, sizeof(hdrSize));
            writeRawLocked(&hdr, sizeof(hdr));
            if (serialBytes > 0u && active)
                writeRawLocked(serial.data(), serialBytes);
            if (active)
                writeRawLocked(blob.get(), sizeof(*blob));
            if (active)
                writeRawLocked(privRegs, ps2x::gs_dump::kPrivRegsBytes);

            if (!active)
                return;

            pending = false;
            framesRemaining = std::max(1, requestedFrames);
            syncFlagLocked();
            std::fprintf(stderr, "[gs-dump] Recording started at vsyncTick=%llu (%d frames) -> %s\n",
                         static_cast<unsigned long long>(vsyncTick),
                         framesRemaining,
                         targetPath.string().c_str());
        }

        void recordVsyncLocked(const uint8_t privRegs[ps2x::gs_dump::kPrivRegsBytes], uint8_t field)
        {
            if (!active)
                return;
            const uint8_t regId = static_cast<uint8_t>(ps2x::gs_dump::PacketType::Registers);
            writeRawLocked(&regId, 1u);
            if (active)
                writeRawLocked(privRegs, ps2x::gs_dump::kPrivRegsBytes);
            if (active)
                ++packetsWritten;

            const uint8_t vsyncId = static_cast<uint8_t>(ps2x::gs_dump::PacketType::VSync);
            writeRawLocked(&vsyncId, 1u);
            if (active)
                writeRawLocked(&field, 1u);
            if (active)
                ++packetsWritten;

            if (!active)
                return;

            --framesRemaining;
            if (framesRemaining <= 0)
            {
                closeSuccessLocked();
            }
        }
    };

    GsDumpCaptureManager g_dumpCapture;

    struct BlackBoxRingBuffer
    {
        static constexpr size_t kEpochs = 2u;
        static constexpr uint32_t kFramesPerEpoch = 3u;
        static constexpr size_t kMaxEpochPacketBytes = 48u * 1024u * 1024u;

        struct Epoch
        {
            bool initialized = false;
            bool endedAtVsync = false;
            uint32_t completedFrames = 0;
            uint64_t startVsyncTick = 0;
            uint64_t packetCount = 0;
            ps2x::gs_dump::FreezeStatePrefix prefix{};
            float suffixQ = 1.0f;
            uint8_t privRegs[ps2x::gs_dump::kPrivRegsBytes]{};
            uint8_t lastPrivRegs[ps2x::gs_dump::kPrivRegsBytes]{};
            std::vector<uint8_t> vram;
            std::vector<uint8_t> packetBuf;
        };

        std::mutex mutex;
        std::atomic<bool> enabled{false};
        std::array<Epoch, kEpochs> epochs{};
        size_t activeEpoch = 0u;
        std::string serial = "SLPM-66848";
        uint32_t crc = 0;

        void appendRawLocked(Epoch &ep, const void *ptr, size_t bytes)
        {
            if (bytes == 0u || ep.packetBuf.size() + bytes > kMaxEpochPacketBytes)
                return;
            const size_t oldSz = ep.packetBuf.size();
            ep.packetBuf.resize(oldSz + bytes);
            std::memcpy(ep.packetBuf.data() + oldSz, ptr, bytes);
        }

        void appendTransfer(ps2x::gs_dump::TransferPath pathId, const uint8_t *data, uint32_t sizeBytes)
        {
            if (!enabled.load(std::memory_order_acquire) || !data || sizeBytes < 16u)
                return;
            const uint32_t alignedSize = sizeBytes & ~15u;
            if (alignedSize == 0u)
                return;
            std::lock_guard<std::mutex> lock(mutex);
            Epoch &ep = epochs[activeEpoch];
            if (!ep.initialized)
                return;
            const uint8_t pktType = static_cast<uint8_t>(ps2x::gs_dump::PacketType::Transfer);
            const uint8_t pathByte = static_cast<uint8_t>(pathId);
            if (ep.packetBuf.size() + 6u + alignedSize > kMaxEpochPacketBytes)
                return;
            const size_t oldSz = ep.packetBuf.size();
            ep.packetBuf.resize(oldSz + 6u + alignedSize);
            uint8_t *dst = ep.packetBuf.data() + oldSz;
            dst[0] = pktType;
            dst[1] = pathByte;
            std::memcpy(dst + 2, &alignedSize, 4u);
            std::memcpy(dst + 6, data, alignedSize);
            ++ep.packetCount;
            ep.endedAtVsync = false;
        }

        void onVsync(const ps2x::gs_dump::FreezeStatePrefix &prefix,
                     const uint8_t privRegs[ps2x::gs_dump::kPrivRegsBytes],
                     float suffixQ,
                     const uint8_t *localVram,
                     uint32_t localVramSize,
                     uint8_t field,
                     uint64_t vsyncTick)
        {
            if (!enabled.load(std::memory_order_acquire))
                return;
            std::lock_guard<std::mutex> lock(mutex);
            Epoch &cur = epochs[activeEpoch];
            if (cur.initialized)
            {
                const uint8_t regId = static_cast<uint8_t>(ps2x::gs_dump::PacketType::Registers);
                appendRawLocked(cur, &regId, 1u);
                appendRawLocked(cur, privRegs, ps2x::gs_dump::kPrivRegsBytes);
                const uint8_t vsyncId = static_cast<uint8_t>(ps2x::gs_dump::PacketType::VSync);
                appendRawLocked(cur, &vsyncId, 1u);
                appendRawLocked(cur, &field, 1u);
                std::memcpy(cur.lastPrivRegs, privRegs, ps2x::gs_dump::kPrivRegsBytes);
                cur.packetCount += 2u;
                ++cur.completedFrames;
                cur.endedAtVsync = true;

                if (cur.completedFrames < kFramesPerEpoch)
                    return;

                activeEpoch = 1u - activeEpoch;
            }

            Epoch &next = epochs[activeEpoch];
            next.initialized = true;
            next.endedAtVsync = false;
            next.completedFrames = 0u;
            next.startVsyncTick = vsyncTick;
            next.packetCount = 0u;
            next.prefix = prefix;
            next.suffixQ = suffixQ;
            std::memcpy(next.privRegs, privRegs, ps2x::gs_dump::kPrivRegsBytes);
            std::memcpy(next.lastPrivRegs, privRegs, ps2x::gs_dump::kPrivRegsBytes);
            if (next.vram.size() != ps2x::gs_dump::kVramBytes)
                next.vram.resize(ps2x::gs_dump::kVramBytes, 0u);
            if (localVram && localVramSize > 0u)
            {
                const size_t copyBytes = std::min<size_t>(localVramSize, ps2x::gs_dump::kVramBytes);
                std::memcpy(next.vram.data(), localVram, copyBytes);
            }
            if (next.packetBuf.capacity() < 4u * 1024u * 1024u)
                next.packetBuf.reserve(4u * 1024u * 1024u);
            next.packetBuf.clear();
        }
    };

    BlackBoxRingBuffer g_blackBox;

    std::vector<uint8_t> t_nativeUploadScratch;

    void recordTransferToActiveDestinations(ps2x::gs_dump::TransferPath pathId, const uint8_t *data, uint32_t sizeBytes)
    {
        if (ps2x::pcsx2_gs::isActive())
        {
            int donPath = 3;
            if (pathId == ps2x::gs_dump::TransferPath::Path1Old ||
                pathId == ps2x::gs_dump::TransferPath::Path1New)
                donPath = 1;
            else if (pathId == ps2x::gs_dump::TransferPath::Path2)
                donPath = 2;
            ps2x::pcsx2_gs::onGifTransfer(donPath, data, sizeBytes);
        }
        if (ps2x::gs_dump::g_replayActive.load(std::memory_order_relaxed))
            return;
        if (ps2x::gs_dump::g_captureArmedOrActive.load(std::memory_order_acquire))
        {
            std::lock_guard<std::mutex> capLock(g_dumpCapture.mutex);
            g_dumpCapture.writeTransferLocked(pathId, data, sizeBytes);
        }
        g_blackBox.appendTransfer(pathId, data, sizeBytes);
    }

    struct ReplayRuntimeController
    {
        std::mutex mutex;
        ps2x::gs_dump::ReplayConfig config{};
        ps2x::gs_dump::ReplaySnapshot snapshot{};
        std::atomic<bool> paused{false};
        std::atomic<bool> loop{true};
        std::atomic<uint32_t> stepRequests{0};
        std::atomic<bool> restartRequested{false};
        std::atomic<bool> rerenderRequested{false};
    };

    ReplayRuntimeController g_replayCtrl;

    uint64_t encodePrimRegBits(const GSPrimReg &prim)
    {
        return static_cast<uint64_t>(prim.type & 0x7u) |
               (prim.iip ? (1ull << 3) : 0ull) |
               (prim.tme ? (1ull << 4) : 0ull) |
               (prim.fge ? (1ull << 5) : 0ull) |
               (prim.abe ? (1ull << 6) : 0ull) |
               (prim.aa1 ? (1ull << 7) : 0ull) |
               (prim.fst ? (1ull << 8) : 0ull) |
               (prim.ctxt ? (1ull << 9) : 0ull) |
               (prim.fix ? (1ull << 10) : 0ull);
    }

    uint64_t encodeTexClutBits(const GSTexClutReg &tc)
    {
        return static_cast<uint64_t>(tc.cbw & 0x3Fu) |
               (static_cast<uint64_t>(tc.cou & 0x3Fu) << 6) |
               (static_cast<uint64_t>(tc.cov & 0x3FFu) << 12);
    }

    uint64_t encodeTexaBits(const GSTexaReg &ta)
    {
        return static_cast<uint64_t>(ta.ta0) |
               (ta.aem ? (1ull << 15) : 0ull) |
               (static_cast<uint64_t>(ta.ta1) << 32);
    }

    uint64_t encodeBitBltBufBits(const GSBitBltBuf &b)
    {
        return static_cast<uint64_t>(b.sbp & 0x3FFFu) |
               (static_cast<uint64_t>(b.sbw & 0x3Fu) << 16) |
               (static_cast<uint64_t>(b.spsm & 0x3Fu) << 24) |
               (static_cast<uint64_t>(b.dbp & 0x3FFFu) << 32) |
               (static_cast<uint64_t>(b.dbw & 0x3Fu) << 48) |
               (static_cast<uint64_t>(b.dpsm & 0x3Fu) << 56);
    }

    uint64_t encodeTrxPosBits(const GSTrxPos &p)
    {
        return static_cast<uint64_t>(p.ssax & 0x7FFu) |
               (static_cast<uint64_t>(p.ssay & 0x7FFu) << 16) |
               (static_cast<uint64_t>(p.dsax & 0x7FFu) << 32) |
               (static_cast<uint64_t>(p.dsay & 0x7FFu) << 48) |
               (static_cast<uint64_t>(p.dir & 0x3u) << 59);
    }

    uint64_t encodeTrxRegBits(const GSTrxReg &r)
    {
        return static_cast<uint64_t>(r.rrw & 0xFFFu) |
               (static_cast<uint64_t>(r.rrh & 0xFFFu) << 32);
    }

    uint64_t encodeXYOffsetBits(const GSXYOffsetReg &xy)
    {
        return static_cast<uint64_t>(xy.ofx) |
               (static_cast<uint64_t>(xy.ofy) << 32);
    }

    uint64_t encodeTex0Bits(const GSTex0Reg &t)
    {
        return static_cast<uint64_t>(t.tbp0 & 0x3FFFu) |
               (static_cast<uint64_t>(t.tbw & 0x3Fu) << 14) |
               (static_cast<uint64_t>(t.psm & 0x3Fu) << 20) |
               (static_cast<uint64_t>(t.tw & 0xFu) << 26) |
               (static_cast<uint64_t>(t.th & 0xFu) << 30) |
               (static_cast<uint64_t>(t.tcc & 0x1u) << 34) |
               (static_cast<uint64_t>(t.tfx & 0x3u) << 35) |
               (static_cast<uint64_t>(t.cbp & 0x3FFFu) << 37) |
               (static_cast<uint64_t>(t.cpsm & 0xFu) << 51) |
               (static_cast<uint64_t>(t.csm & 0x1u) << 55) |
               (static_cast<uint64_t>(t.csa & 0x1Fu) << 56) |
               (static_cast<uint64_t>(t.cld & 0x7u) << 61);
    }

    uint64_t encodeScissorBits(const GSScissorReg &sc)
    {
        return static_cast<uint64_t>(sc.x0 & 0x7FFu) |
               (static_cast<uint64_t>(sc.x1 & 0x7FFu) << 16) |
               (static_cast<uint64_t>(sc.y0 & 0x7FFu) << 32) |
               (static_cast<uint64_t>(sc.y1 & 0x7FFu) << 48);
    }

    uint64_t encodeFrameBits(const GSFrameReg &fr)
    {
        return static_cast<uint64_t>(fr.fbp & 0x1FFu) |
               (static_cast<uint64_t>(fr.fbw & 0x3Fu) << 16) |
               (static_cast<uint64_t>(fr.psm & 0x3Fu) << 24) |
               (static_cast<uint64_t>(fr.fbmsk) << 32);
    }

    uint64_t encodeZbufBits(const GSZbufReg &zb)
    {
        return static_cast<uint64_t>(zb.zbp & 0x1FFu) |
               (static_cast<uint64_t>(zb.psm & 0x3Fu) << 24) |
               (zb.zmask ? (1ull << 32) : 0ull);
    }

    void recordExternalRegisterWrite(uint8_t regAddr, uint64_t value)
    {
        if (t_gifRecordDepth > 0 || ps2x::gs_dump::g_replayActive.load(std::memory_order_relaxed))
            return;
        if (!ps2x::gs_dump::g_captureArmedOrActive.load(std::memory_order_acquire) &&
            !g_blackBox.enabled.load(std::memory_order_relaxed) &&
            !ps2x::pcsx2_gs::isActive())
            return;
        if (regAddr > 0x62u || (regAddr >= 0x59u && regAddr <= 0x5Fu))
            return;

        uint64_t qwords[4]{};
        qwords[0] = 1ull | (1ull << 15) | (1ull << 60); // NLOOP=1, EOP=1, FLG=PACKED, NREG=1
        qwords[1] = 0x0Eull;                            // A+D
        qwords[2] = value;
        qwords[3] = static_cast<uint64_t>(regAddr);
        recordTransferToActiveDestinations(ps2x::gs_dump::TransferPath::Path3,
                                           reinterpret_cast<const uint8_t *>(qwords),
                                           sizeof(qwords));
    }

    void recordNativeUploadAsGif(uint64_t bitbltbuf,
                                 uint64_t trxpos,
                                 uint64_t trxreg,
                                 uint64_t trxdir,
                                 const uint8_t *data,
                                 uint32_t sizeBytes)
    {
        if (ps2x::gs_dump::g_replayActive.load(std::memory_order_relaxed))
            return;
        if (!ps2x::gs_dump::g_captureArmedOrActive.load(std::memory_order_acquire) &&
            !g_blackBox.enabled.load(std::memory_order_relaxed) &&
            !ps2x::pcsx2_gs::isActive())
            return;
        if (!data || sizeBytes == 0u)
            return;

        const uint32_t totalQwc = (sizeBytes + 15u) / 16u;
        const uint32_t chunkCount = (totalQwc + 0x7FFEu) / 0x7FFFu;
        const uint32_t headerBytes = 5u * 16u; // Setup GIFTag (16) + 4 A+D pairs (64)
        const uint32_t totalBytes = headerBytes + chunkCount * 16u + totalQwc * 16u;

        auto &buf = t_nativeUploadScratch;
        buf.resize(totalBytes);
        std::memset(buf.data(), 0, buf.size());

        auto writeQword = [&](size_t byteOff, uint64_t lo, uint64_t hi)
        {
            std::memcpy(buf.data() + byteOff, &lo, 8u);
            std::memcpy(buf.data() + byteOff + 8u, &hi, 8u);
        };

        // Setup GIFTag: NLOOP=4, EOP=0, FLG=PACKED(0), NREG=1, REGS=0x0E (A+D)
        writeQword(0u, 4ull | (1ull << 60), 0x0Eull);
        writeQword(16u, bitbltbuf, static_cast<uint64_t>(GS_REG_BITBLTBUF));
        writeQword(32u, trxpos, static_cast<uint64_t>(GS_REG_TRXPOS));
        writeQword(48u, trxreg, static_cast<uint64_t>(GS_REG_TRXREG));
        writeQword(64u, trxdir, static_cast<uint64_t>(GS_REG_TRXDIR));

        size_t dstOff = headerBytes;
        uint32_t qwcLeft = totalQwc;
        uint32_t srcOff = 0u;
        while (qwcLeft > 0u)
        {
            const uint32_t chunkQwc = std::min<uint32_t>(qwcLeft, 0x7FFFu);
            const bool isLast = (chunkQwc == qwcLeft);
            const uint64_t imgTagLo = static_cast<uint64_t>(chunkQwc) |
                                      (isLast ? (1ull << 15) : 0ull) |
                                      (static_cast<uint64_t>(GIF_FMT_IMAGE) << 58);
            writeQword(dstOff, imgTagLo, 0ull);
            dstOff += 16u;

            const uint32_t chunkPaddedBytes = chunkQwc * 16u;
            const uint32_t availSrc = (srcOff < sizeBytes) ? std::min(chunkPaddedBytes, sizeBytes - srcOff) : 0u;
            if (availSrc > 0u)
            {
                std::memcpy(buf.data() + dstOff, data + srcOff, availSrc);
            }
            dstOff += chunkPaddedBytes;
            srcOff += availSrc;
            qwcLeft -= chunkQwc;
        }

        recordTransferToActiveDestinations(ps2x::gs_dump::TransferPath::Path3,
                                           buf.data(),
                                           static_cast<uint32_t>(buf.size()));
    }
}

namespace ps2x::gs_dump
{
    void packPrivRegs(const GSRegisters &src, uint8_t dst[kPrivRegsBytes])
    {
        std::memset(dst, 0, kPrivRegsBytes);
        auto write64 = [&](size_t off, uint64_t v)
        {
            std::memcpy(dst + off, &v, sizeof(v));
        };
        write64(0x0000u, src.pmode);
        write64(0x0010u, src.smode1);
        write64(0x0020u, src.smode2);
        write64(0x0030u, src.srfsh);
        write64(0x0040u, src.synch1);
        write64(0x0050u, src.synch2);
        write64(0x0060u, src.syncv);
        write64(0x0070u, src.dispfb1);
        write64(0x0080u, src.display1);
        write64(0x0090u, src.dispfb2);
        write64(0x00A0u, src.display2);
        write64(0x00B0u, src.extbuf);
        write64(0x00C0u, src.extdata);
        write64(0x00D0u, src.extwrite);
        write64(0x00E0u, src.bgcolor);
        write64(0x1000u, src.csr.load(std::memory_order_acquire));
        write64(0x1010u, src.imr);
        write64(0x1040u, src.busdir);
        write64(0x1080u, src.siglblid);
    }

    void unpackPrivRegs(const uint8_t *src, size_t srcBytes, GSRegisters &dst)
    {
        if (!src || srcBytes < 0x1090u)
            return;
        auto read64 = [&](size_t off) -> uint64_t
        {
            uint64_t v = 0;
            if (off + sizeof(v) <= srcBytes)
                std::memcpy(&v, src + off, sizeof(v));
            return v;
        };
        dst.pmode = read64(0x0000u);
        dst.smode1 = read64(0x0010u);
        dst.smode2 = read64(0x0020u);
        dst.srfsh = read64(0x0030u);
        dst.synch1 = read64(0x0040u);
        dst.synch2 = read64(0x0050u);
        dst.syncv = read64(0x0060u);
        dst.dispfb1 = read64(0x0070u);
        dst.display1 = read64(0x0080u);
        dst.dispfb2 = read64(0x0090u);
        dst.display2 = read64(0x00A0u);
        dst.extbuf = read64(0x00B0u);
        dst.extdata = read64(0x00C0u);
        dst.extwrite = read64(0x00D0u);
        dst.bgcolor = read64(0x00E0u);
        dst.csr.store(read64(0x1000u), std::memory_order_release);
        dst.imr = read64(0x1010u);
        dst.busdir = read64(0x1040u);
        dst.siglblid = read64(0x1080u);
    }

    void initEnvCaptureFromConfig(const std::string &serial, uint32_t crc)
    {
        std::lock_guard<std::mutex> lock(g_dumpCapture.mutex);
        if (!serial.empty())
            g_dumpCapture.serial = serial;
        if (crc != 0u)
            g_dumpCapture.crc = crc;

        const char *envPath = std::getenv("BASARA_GS_DUMP");
        if (!envPath || !*envPath)
            return;

        int frames = 3;
        if (const char *fEnv = std::getenv("BASARA_GS_DUMP_FRAMES"); fEnv && *fEnv)
            frames = std::clamp(std::atoi(fEnv), 1, 120);

        uint64_t afterTick = 0u;
        if (const char *aEnv = std::getenv("BASARA_GS_DUMP_AFTER"); aEnv && *aEnv)
            afterTick = static_cast<uint64_t>(std::strtoull(aEnv, nullptr, 10));

        g_dumpCapture.lastError.clear();
        g_dumpCapture.targetPath = std::filesystem::path(envPath);
        g_dumpCapture.requestedFrames = frames;
        g_dumpCapture.framesRemaining = frames;
        g_dumpCapture.captureAfterTick = afterTick;
        g_dumpCapture.packetsWritten = 0;
        g_dumpCapture.bytesWritten = 0;
        g_dumpCapture.pending = true;
        g_dumpCapture.active = false;
        g_dumpCapture.syncFlagLocked();
        std::fprintf(stderr, "[gs-dump] Armed capture -> %s (frames=%d, afterTick=%llu)\n",
                     g_dumpCapture.targetPath.string().c_str(),
                     frames,
                     static_cast<unsigned long long>(afterTick));
    }

    void requestCapture(const std::filesystem::path &path, int frames, uint64_t afterVsyncTick)
    {
        std::lock_guard<std::mutex> lock(g_dumpCapture.mutex);
        if (g_dumpCapture.file.is_open())
            g_dumpCapture.file.close();
        g_dumpCapture.lastError.clear();
        g_dumpCapture.targetPath = path;
        if (g_dumpCapture.targetPath.empty())
            g_dumpCapture.targetPath = basara::recomp_launcher::dataLogDir() / "basara2_capture.gs";
        g_dumpCapture.requestedFrames = std::clamp(frames, 1, 120);
        g_dumpCapture.framesRemaining = g_dumpCapture.requestedFrames;
        g_dumpCapture.captureAfterTick = afterVsyncTick;
        g_dumpCapture.packetsWritten = 0;
        g_dumpCapture.bytesWritten = 0;
        g_dumpCapture.pending = true;
        g_dumpCapture.active = false;
        g_dumpCapture.syncFlagLocked();
    }

    void stopCapture()
    {
        std::lock_guard<std::mutex> lock(g_dumpCapture.mutex);
        if (g_dumpCapture.active)
        {
            g_dumpCapture.closeSuccessLocked();
        }
        else if (g_dumpCapture.pending)
        {
            g_dumpCapture.pending = false;
            g_dumpCapture.syncFlagLocked();
        }
    }

    CaptureStatus getCaptureStatus()
    {
        std::lock_guard<std::mutex> lock(g_dumpCapture.mutex);
        CaptureStatus st{};
        st.active = g_dumpCapture.active;
        st.pending = g_dumpCapture.pending;
        st.framesRemaining = g_dumpCapture.framesRemaining;
        st.totalFrames = g_dumpCapture.requestedFrames;
        st.captureAfterTick = g_dumpCapture.captureAfterTick;
        st.packetsWritten = g_dumpCapture.packetsWritten;
        st.bytesWritten = g_dumpCapture.bytesWritten;
        st.path = g_dumpCapture.targetPath.string();
        st.lastSavedPath = g_dumpCapture.lastSavedPath;
        st.lastError = g_dumpCapture.lastError;
        return st;
    }

    bool loadDumpFile(const std::filesystem::path &path, DumpData &outDump, std::string &outError)
    {
        outDump = {};
        const std::string extLower = [&]()
        {
            std::string s = path.extension().string();
            for (char &c : s)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return s;
        }();
        if (extLower == ".xz" || extLower == ".zst")
        {
            outError = "Compressed .gs.xz / .gs.zst dumps are not supported (uncompressed .gs only)";
            return false;
        }

        std::ifstream in(path, std::ios::binary | std::ios::ate);
        if (!in.is_open())
        {
            outError = "Failed to open GS dump file: " + path.string();
            return false;
        }
        const std::streamoff totalSizeOff = in.tellg();
        if (totalSizeOff < 16)
        {
            outError = "GS dump file is empty or truncated";
            return false;
        }
        const size_t fileBytes = static_cast<size_t>(totalSizeOff);
        in.seekg(0, std::ios::beg);

        uint8_t magic[6]{};
        in.read(reinterpret_cast<char *>(magic), 6);
        if (in.gcount() == 6)
        {
            const bool isXz = (magic[0] == 0xFD && magic[1] == 0x37 && magic[2] == 0x7A &&
                               magic[3] == 0x58 && magic[4] == 0x5A && magic[5] == 0x00);
            const bool isZst = (magic[0] == 0x28 && magic[1] == 0xB5 && magic[2] == 0x2F && magic[3] == 0xFD);
            if (isXz || isZst)
            {
                outError = "Compressed .gs.xz / .gs.zst dumps are not supported (uncompressed .gs only)";
                return false;
            }
        }
        in.seekg(0, std::ios::beg);

        uint32_t crcOrMarker = 0;
        uint32_t ss = 0;
        if (!in.read(reinterpret_cast<char *>(&crcOrMarker), 4) ||
            !in.read(reinterpret_cast<char *>(&ss), 4))
        {
            outError = "Failed to read GS dump header";
            return false;
        }

        size_t pos = 8u;
        if (crcOrMarker == 0xFFFFFFFFu)
        {
            if (ss < sizeof(DumpHeader) || pos + ss > fileBytes)
            {
                outError = "Corrupted GS dump new header";
                return false;
            }
            std::vector<uint8_t> hdrBuf(ss);
            if (!in.read(reinterpret_cast<char *>(hdrBuf.data()), ss))
            {
                outError = "Failed to read GS dump header payload";
                return false;
            }
            pos += ss;

            DumpHeader hdr{};
            std::memcpy(&hdr, hdrBuf.data(), sizeof(hdr));
            outDump.crc = hdr.crc;
            outDump.stateVersion = hdr.stateVersion;
            if (hdr.serialSize > 0u &&
                static_cast<uint64_t>(hdr.serialOffset) + hdr.serialSize <= ss)
            {
                outDump.serial.assign(reinterpret_cast<const char *>(hdrBuf.data() + hdr.serialOffset), hdr.serialSize);
            }
            if (hdr.stateSize == 0u || pos + hdr.stateSize > fileBytes)
            {
                outError = "GS dump state block truncated or invalid";
                return false;
            }
            outDump.stateData.resize(hdr.stateSize);
            if (!in.read(reinterpret_cast<char *>(outDump.stateData.data()), hdr.stateSize))
            {
                outError = "Failed to read GS dump state data";
                return false;
            }
            pos += hdr.stateSize;
        }
        else
        {
            outDump.crc = crcOrMarker;
            if (ss == 0u || pos + ss > fileBytes)
            {
                outError = "Legacy GS dump state block truncated or invalid";
                return false;
            }
            outDump.stateData.resize(ss);
            if (!in.read(reinterpret_cast<char *>(outDump.stateData.data()), ss))
            {
                outError = "Failed to read legacy GS dump state data";
                return false;
            }
            pos += ss;
            if (outDump.stateData.size() >= 4u)
                std::memcpy(&outDump.stateVersion, outDump.stateData.data(), 4u);
        }

        if (pos + kPrivRegsBytes > fileBytes)
        {
            outError = "GS dump register snapshot truncated";
            return false;
        }
        if (!in.read(reinterpret_cast<char *>(outDump.initialRegs.data()), kPrivRegsBytes))
        {
            outError = "Failed to read GS dump initial registers";
            return false;
        }
        pos += kPrivRegsBytes;

        const size_t packetBytes = fileBytes - pos;
        outDump.packetStorage.resize(packetBytes);
        if (packetBytes > 0u && !in.read(reinterpret_cast<char *>(outDump.packetStorage.data()), packetBytes))
        {
            outError = "Failed to read GS dump packet stream";
            return false;
        }

        const uint8_t *cur = outDump.packetStorage.data();
        size_t rem = outDump.packetStorage.size();
        while (rem > 0u)
        {
            DumpPacket pkt{};
            pkt.id = static_cast<PacketType>(*cur);
            ++cur;
            --rem;

            uint32_t len = 0u;
            bool ok = true;
            switch (pkt.id)
            {
            case PacketType::Transfer:
                if (rem < 5u)
                {
                    ok = false;
                    break;
                }
                pkt.path = static_cast<TransferPath>(cur[0]);
                std::memcpy(&len, cur + 1, 4u);
                cur += 5u;
                rem -= 5u;
                break;
            case PacketType::VSync:
                len = 1u;
                break;
            case PacketType::ReadFIFO2:
                len = 4u;
                break;
            case PacketType::Registers:
                len = kPrivRegsBytes;
                break;
            default:
                outError = "Unknown GS dump packet type " + std::to_string(static_cast<uint32_t>(pkt.id));
                return false;
            }

            if (!ok || rem < len)
            {
                std::fprintf(stderr,
                             "[gs-dump] Dropping truncated trailing packet (type=%u need=%u have=%zu)\n",
                             static_cast<unsigned>(pkt.id), len, rem);
                break;
            }

            pkt.length = len;
            pkt.dataOffset = static_cast<uint32_t>(cur - outDump.packetStorage.data());
            if (pkt.id == PacketType::VSync)
            {
                pkt.vsyncField = cur[0];
            }
            else if (pkt.id == PacketType::ReadFIFO2)
            {
                std::memcpy(&pkt.readFifoSize, cur, 4u);
            }
            cur += len;
            rem -= len;

            const uint32_t pktIdx = static_cast<uint32_t>(outDump.packets.size());
            outDump.packets.push_back(pkt);
            if (pkt.id == PacketType::VSync)
            {
                outDump.frameEndPacketIndices.push_back(pktIdx);
            }
        }

        if (outDump.packets.empty())
        {
            outError = "GS dump contains zero packets";
            return false;
        }
        if (outDump.frameEndPacketIndices.empty() ||
            outDump.frameEndPacketIndices.back() + 1u < outDump.packets.size())
        {
            outDump.frameEndPacketIndices.push_back(static_cast<uint32_t>(outDump.packets.size() - 1u));
        }
        return true;
    }

    bool restoreInitialStateToGs(GS &gs, GSRegisters &regs, const DumpData &dump, std::string &outError)
    {
        uint8_t *vram = nullptr;
        uint32_t vramSize = 0u;
        if (!lookupGsMemoryBinding(&gs, vram, vramSize))
        {
            outError = "GS VRAM binding not initialized";
            return false;
        }

        if (dump.stateData.size() < 4u)
        {
            outError = "Invalid GS freeze state size";
            return false;
        }
        uint32_t ver = 0u;
        std::memcpy(&ver, dump.stateData.data(), 4u);
        if (ver < 7u || ver > kStateVersion)
        {
            outError = "Unsupported GS freeze state version: " + std::to_string(ver);
            return false;
        }

        const size_t minBeforeVram = (ver >= 9u) ? sizeof(FreezeStatePrefix) : (356u + 8u);
        const size_t minTotal = minBeforeVram + kVramBytes + sizeof(FreezeStateSuffix);
        if (dump.stateData.size() < minTotal)
        {
            outError = "GS freeze state truncated for version " + std::to_string(ver);
            return false;
        }

        FreezeStatePrefix prefix{};
        std::memcpy(&prefix, dump.stateData.data(), minBeforeVram);
        std::memcpy(vram, dump.stateData.data() + minBeforeVram, kVramBytes);

        unpackPrivRegs(dump.initialRegs.data(), dump.initialRegs.size(), regs);
        const bool skipPcsx2Reset = ps2x::pcsx2_gs::isActive() && !dump.stateData.empty();
        t_skipPcsx2ResetForLoadState = skipPcsx2Reset;
        gs.reset();
        t_skipPcsx2ResetForLoadState = false;
        if (ps2x::pcsx2_gs::isActive() && !dump.stateData.empty())
        {
            if (!ps2x::pcsx2_gs::onLoadState(dump.stateData.data(), static_cast<uint32_t>(dump.stateData.size())))
            {
                std::cerr << "[pcsx2-gs] Warning: don_gs_load_state rejected initial state (size="
                          << dump.stateData.size() << ")" << std::endl;
            }
        }

        // Restore global env registers
        gs.writeRegister(GS_REG_SCANMSK, prefix.scanmsk);
        gs.writeRegister(GS_REG_DIMX, prefix.dimx);
        gs.writeRegister(GS_REG_DTHE, prefix.dthe);
        gs.writeRegister(GS_REG_COLCLAMP, prefix.colclamp);
        gs.writeRegister(GS_REG_PABE, prefix.pabe);
        gs.writeRegister(GS_REG_FOGCOL, prefix.fogcol);
        gs.writeRegister(GS_REG_TEXA, prefix.texa);
        gs.writeRegister(GS_REG_TEXCLUT, prefix.texclut);
        gs.writeRegister(GS_REG_BITBLTBUF, prefix.bitbltbuf);
        gs.writeRegister(GS_REG_TRXPOS, prefix.trxpos);
        gs.writeRegister(GS_REG_TRXREG, prefix.trxreg);

        for (int i = 0; i < 2; ++i)
        {
            const FreezeContext &c = prefix.ctxt[i];
            const bool c2 = (i == 1);
            gs.writeRegister(c2 ? GS_REG_XYOFFSET_2 : GS_REG_XYOFFSET_1, c.xyoffset);
            gs.writeRegister(c2 ? GS_REG_TEX1_2 : GS_REG_TEX1_1, c.tex1);
            gs.writeRegister(c2 ? GS_REG_CLAMP_2 : GS_REG_CLAMP_1, c.clamp);
            gs.writeRegister(c2 ? GS_REG_MIPTBP1_2 : GS_REG_MIPTBP1_1, c.miptbp1);
            gs.writeRegister(c2 ? GS_REG_MIPTBP2_2 : GS_REG_MIPTBP2_1, c.miptbp2);
            gs.writeRegister(c2 ? GS_REG_SCISSOR_2 : GS_REG_SCISSOR_1, c.scissor);
            gs.writeRegister(c2 ? GS_REG_ALPHA_2 : GS_REG_ALPHA_1, c.alpha);
            gs.writeRegister(c2 ? GS_REG_TEST_2 : GS_REG_TEST_1, c.test);
            gs.writeRegister(c2 ? GS_REG_FBA_2 : GS_REG_FBA_1, c.fba);
            gs.writeRegister(c2 ? GS_REG_FRAME_2 : GS_REG_FRAME_1, c.frame);
            gs.writeRegister(c2 ? GS_REG_ZBUF_2 : GS_REG_ZBUF_1, c.zbuf);
            gs.writeRegister(c2 ? GS_REG_TEX0_2 : GS_REG_TEX0_1, c.tex0);
        }

        uint32_t qBits = 0, sBits = 0, tBits = 0;
        std::memcpy(&qBits, &prefix.vQ, 4u);
        std::memcpy(&sBits, &prefix.vS, 4u);
        std::memcpy(&tBits, &prefix.vT, 4u);
        const uint64_t rgbaqVal = static_cast<uint64_t>(prefix.vR) |
                                  (static_cast<uint64_t>(prefix.vG) << 8) |
                                  (static_cast<uint64_t>(prefix.vB) << 16) |
                                  (static_cast<uint64_t>(prefix.vA) << 24) |
                                  (static_cast<uint64_t>(qBits) << 32);
        gs.writeRegister(GS_REG_RGBAQ, rgbaqVal);
        gs.writeRegister(GS_REG_ST, static_cast<uint64_t>(sBits) | (static_cast<uint64_t>(tBits) << 32));
        gs.writeRegister(GS_REG_UV, prefix.vUv);
        gs.writeRegister(GS_REG_FOG, static_cast<uint64_t>(prefix.vFog & 0xFFu) << 56);

        if ((prefix.prmodecont & 1ull) == 0ull)
        {
            gs.writeRegister(GS_REG_PRMODECONT, 1ull);
            gs.writeRegister(GS_REG_PRIM, prefix.prim & 0x7FFull);
            gs.writeRegister(GS_REG_PRMODECONT, 0ull);
            gs.writeRegister(GS_REG_PRMODE, prefix.prim & 0x7FFull);
        }
        else
        {
            gs.writeRegister(GS_REG_PRMODECONT, 1ull);
            gs.writeRegister(GS_REG_PRIM, prefix.prim & 0x7FFull);
        }
        return true;
    }

    bool applyReplayPacket(GS &gs, GSRegisters &regs, const DumpData &dump, const DumpPacket &packet, uint32_t *outVSyncField)
    {
        switch (packet.id)
        {
        case PacketType::Transfer:
            if (packet.length >= 16u &&
                static_cast<size_t>(packet.dataOffset) + packet.length <= dump.packetStorage.size())
            {
                gs.processGIFPacket(dump.packetStorage.data() + packet.dataOffset, packet.length);
            }
            return true;
        case PacketType::Registers:
            if (static_cast<size_t>(packet.dataOffset) + packet.length <= dump.packetStorage.size())
            {
                unpackPrivRegs(dump.packetStorage.data() + packet.dataOffset, packet.length, regs);
            }
            return true;
        case PacketType::ReadFIFO2:
            if (packet.readFifoSize > 0u)
            {
                const uint32_t bytes = std::min<uint32_t>(packet.readFifoSize * 16u, 1u << 20);
                std::vector<uint8_t> dummy(bytes);
                gs.consumeLocalToHostBytes(dummy.data(), bytes);
            }
            return true;
        case PacketType::VSync:
        {
            const uint64_t oldCsr = regs.csr.load(std::memory_order_acquire);
            const uint64_t nextCsr = (oldCsr & ~(1ull << 13)) |
                                     (static_cast<uint64_t>(packet.vsyncField & 1u) << 13);
            regs.csr.store(nextCsr, std::memory_order_release);
            if (outVSyncField)
                *outVSyncField = packet.vsyncField;
            return true;
        }
        default:
            return false;
        }
    }

    void configureReplay(const ReplayConfig &config)
    {
        std::lock_guard<std::mutex> lock(g_replayCtrl.mutex);
        g_replayCtrl.config = config;
        g_replayCtrl.paused.store(config.startPaused, std::memory_order_release);
        g_replayCtrl.loop.store(config.loop, std::memory_order_release);
        g_replayCtrl.stepRequests.store(0u, std::memory_order_release);
        g_replayCtrl.restartRequested.store(false, std::memory_order_release);
        g_replayCtrl.rerenderRequested.store(false, std::memory_order_release);
        g_replayActive.store(config.enabled, std::memory_order_release);
    }

    ReplayConfig getReplayConfig()
    {
        std::lock_guard<std::mutex> lock(g_replayCtrl.mutex);
        return g_replayCtrl.config;
    }

    void setReplayActive(bool active)
    {
        g_replayActive.store(active, std::memory_order_release);
        std::lock_guard<std::mutex> lock(g_replayCtrl.mutex);
        g_replayCtrl.snapshot.active = active;
    }

    void setReplayPaused(bool paused)
    {
        g_replayCtrl.paused.store(paused, std::memory_order_release);
    }

    void setReplayLoop(bool loop)
    {
        g_replayCtrl.loop.store(loop, std::memory_order_release);
    }

    void requestReplayStep(uint32_t frames)
    {
        g_replayCtrl.stepRequests.fetch_add(frames, std::memory_order_acq_rel);
    }

    void requestReplayRestart()
    {
        g_replayCtrl.restartRequested.store(true, std::memory_order_release);
    }

    void requestReplayRerender()
    {
        g_replayCtrl.rerenderRequested.store(true, std::memory_order_release);
    }

    void updateReplayStats(const ReplaySnapshot &snapshot)
    {
        std::lock_guard<std::mutex> lock(g_replayCtrl.mutex);
        g_replayCtrl.snapshot = snapshot;
        g_replayCtrl.snapshot.paused = g_replayCtrl.paused.load(std::memory_order_acquire);
        g_replayCtrl.snapshot.loop = g_replayCtrl.loop.load(std::memory_order_acquire);
    }

    ReplaySnapshot getReplaySnapshot()
    {
        std::lock_guard<std::mutex> lock(g_replayCtrl.mutex);
        ReplaySnapshot snap = g_replayCtrl.snapshot;
        snap.active = g_replayActive.load(std::memory_order_acquire);
        snap.paused = g_replayCtrl.paused.load(std::memory_order_acquire);
        snap.loop = g_replayCtrl.loop.load(std::memory_order_acquire);
        return snap;
    }

    bool consumeReplayStepRequest()
    {
        uint32_t cur = g_replayCtrl.stepRequests.load(std::memory_order_acquire);
        while (cur > 0u)
        {
            if (g_replayCtrl.stepRequests.compare_exchange_weak(cur, cur - 1u, std::memory_order_acq_rel))
                return true;
        }
        return false;
    }

    bool consumeReplayRestartRequest()
    {
        return g_replayCtrl.restartRequested.exchange(false, std::memory_order_acq_rel);
    }

    bool consumeReplayRerenderRequest()
    {
        return g_replayCtrl.rerenderRequested.exchange(false, std::memory_order_acq_rel);
    }
}

namespace ps2x::bug_catcher
{
    void blackBoxSetEnabled(bool enabled)
    {
        g_blackBox.enabled.store(enabled, std::memory_order_release);
    }

    bool flushBlackBoxToGsFile(const std::filesystem::path &outPath,
                               uint32_t &outFramesWritten,
                               uint64_t &outPacketsWritten,
                               std::string &outError,
                               bool bestEffortNoLock)
    {
        outFramesWritten = 0u;
        outPacketsWritten = 0u;
        outError.clear();

        if (ps2x::gs_dump::g_replayActive.load(std::memory_order_acquire))
        {
            const auto cfg = ps2x::gs_dump::getReplayConfig();
            const auto snap = ps2x::gs_dump::getReplaySnapshot();
            if (!cfg.filePath.empty())
            {
                std::error_code ec;
                if (!outPath.parent_path().empty())
                    std::filesystem::create_directories(outPath.parent_path(), ec);
                std::filesystem::copy_file(std::filesystem::path(cfg.filePath),
                                           outPath,
                                           std::filesystem::copy_options::overwrite_existing,
                                           ec);
                if (!ec)
                {
                    outFramesWritten = snap.totalFrames;
                    outPacketsWritten = snap.totalPackets;
                    return true;
                }
                outError = ec.message();
                return false;
            }
        }

        std::unique_lock<std::mutex> lock(g_blackBox.mutex, std::defer_lock);
        if (bestEffortNoLock)
        {
            if (!lock.try_lock())
            {
                outError = "BlackBox mutex busy during emergency crash";
                return false;
            }
        }
        else
        {
            lock.lock();
        }

        std::vector<size_t> ordered;
        const size_t prevEpoch = 1u - g_blackBox.activeEpoch;
        if (g_blackBox.epochs[prevEpoch].initialized && g_blackBox.epochs[prevEpoch].completedFrames > 0u)
            ordered.push_back(prevEpoch);
        const auto &curEpoch = g_blackBox.epochs[g_blackBox.activeEpoch];
        if (curEpoch.initialized && (curEpoch.completedFrames > 0u || !curEpoch.packetBuf.empty()))
            ordered.push_back(g_blackBox.activeEpoch);

        if (ordered.empty())
        {
            outError = "BlackBox has no recorded GS frames yet";
            return false;
        }

        if (!outPath.parent_path().empty())
        {
            std::error_code ec;
            std::filesystem::create_directories(outPath.parent_path(), ec);
        }
        std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
        if (!out.is_open())
        {
            outError = "Failed to open BlackBox GS output: " + outPath.string();
            return false;
        }

        const auto &firstEpoch = g_blackBox.epochs[ordered.front()];
        const uint32_t marker = 0xFFFFFFFFu;
        const uint32_t serialBytes = static_cast<uint32_t>(g_blackBox.serial.size());
        const uint32_t hdrSize = static_cast<uint32_t>(sizeof(ps2x::gs_dump::DumpHeader)) + serialBytes;
        ps2x::gs_dump::DumpHeader hdr{};
        hdr.stateVersion = ps2x::gs_dump::kStateVersion;
        hdr.stateSize = static_cast<uint32_t>(ps2x::gs_dump::kFreezeStateBytes);
        hdr.serialOffset = (serialBytes > 0u) ? static_cast<uint32_t>(sizeof(ps2x::gs_dump::DumpHeader)) : 0u;
        hdr.serialSize = serialBytes;
        hdr.crc = g_blackBox.crc;

        auto blob = std::make_unique<ps2x::gs_dump::FreezeStateBlob>();
        blob->prefix = firstEpoch.prefix;
        if (!firstEpoch.vram.empty())
        {
            const size_t copyBytes = std::min<size_t>(firstEpoch.vram.size(), ps2x::gs_dump::kVramBytes);
            std::memcpy(blob->vram, firstEpoch.vram.data(), copyBytes);
        }
        blob->suffix.q = firstEpoch.suffixQ;

        out.write(reinterpret_cast<const char *>(&marker), sizeof(marker));
        out.write(reinterpret_cast<const char *>(&hdrSize), sizeof(hdrSize));
        out.write(reinterpret_cast<const char *>(&hdr), sizeof(hdr));
        if (serialBytes > 0u)
            out.write(g_blackBox.serial.data(), serialBytes);
        out.write(reinterpret_cast<const char *>(blob.get()), sizeof(*blob));
        out.write(reinterpret_cast<const char *>(firstEpoch.privRegs), ps2x::gs_dump::kPrivRegsBytes);

        for (size_t k = 0u; k < ordered.size(); ++k)
        {
            const auto &ep = g_blackBox.epochs[ordered[k]];
            if (!ep.packetBuf.empty())
            {
                out.write(reinterpret_cast<const char *>(ep.packetBuf.data()),
                          static_cast<std::streamsize>(ep.packetBuf.size()));
            }
            outPacketsWritten += ep.packetCount;
            outFramesWritten += ep.completedFrames;
            if (!ep.endedAtVsync && !ep.packetBuf.empty())
            {
                const uint8_t regId = static_cast<uint8_t>(ps2x::gs_dump::PacketType::Registers);
                out.write(reinterpret_cast<const char *>(&regId), 1u);
                out.write(reinterpret_cast<const char *>(ep.lastPrivRegs), ps2x::gs_dump::kPrivRegsBytes);
                const uint8_t vsyncId = static_cast<uint8_t>(ps2x::gs_dump::PacketType::VSync);
                const uint8_t field = 0u;
                out.write(reinterpret_cast<const char *>(&vsyncId), 1u);
                out.write(reinterpret_cast<const char *>(&field), 1u);
                outPacketsWritten += 2u;
                ++outFramesWritten;
            }
        }
        out.flush();
        if (!out.good())
        {
            outError = "Write failed for BlackBox GS output: " + outPath.string();
            return false;
        }
        return true;
    }

    void appendBlackBoxRecentEvents(std::vector<std::string> &outLines, size_t maxEntries)
    {
        outLines.clear();
        if (maxEntries == 0u)
            return;

        std::vector<uint8_t> pktStream;
        {
            std::unique_lock<std::mutex> lock(g_blackBox.mutex, std::try_to_lock);
            if (!lock.owns_lock())
                return;
            const size_t prevIdx = 1u - g_blackBox.activeEpoch;
            const auto &prevEp = g_blackBox.epochs[prevIdx];
            const auto &curEp = g_blackBox.epochs[g_blackBox.activeEpoch];
            pktStream.reserve(prevEp.packetBuf.size() + curEp.packetBuf.size());
            if (prevEp.initialized && !prevEp.packetBuf.empty())
                pktStream.insert(pktStream.end(), prevEp.packetBuf.begin(), prevEp.packetBuf.end());
            if (curEp.initialized && !curEp.packetBuf.empty())
                pktStream.insert(pktStream.end(), curEp.packetBuf.begin(), curEp.packetBuf.end());
        }

        std::vector<std::string> chronological;
        chronological.reserve(std::min<size_t>(maxEntries * 2u, 4096u));
        const uint8_t *cur = pktStream.data();
        size_t rem = pktStream.size();
        uint64_t seq = 1u;
        uint32_t frame = 0u;
        while (rem > 0u)
        {
            const auto id = static_cast<ps2x::gs_dump::PacketType>(*cur);
            ++cur;
            --rem;
            if (id == ps2x::gs_dump::PacketType::Transfer)
            {
                if (rem < 5u)
                    break;
                const uint8_t path = cur[0];
                uint32_t len = 0u;
                std::memcpy(&len, cur + 1, 4u);
                cur += 5u;
                rem -= 5u;
                if (rem < len)
                    break;
                if (len >= 16u)
                {
                    uint64_t lo = 0u, hi = 0u;
                    std::memcpy(&lo, cur, 8u);
                    std::memcpy(&hi, cur + 8u, 8u);
                    const uint32_t nloop = static_cast<uint32_t>(lo & 0x7FFFu);
                    const uint32_t flg = static_cast<uint32_t>((lo >> 58) & 0x3u);
                    uint32_t nreg = static_cast<uint32_t>((lo >> 60) & 0xFu);
                    if (nreg == 0u)
                        nreg = 16u;
                    char line[192]{};
                    std::snprintf(line, sizeof(line),
                                  "%llu\tf%u\tXFER\tpath=%u\tsize=%u\tnloop=%u\tflg=%u\tnreg=%u\tregs0=0x%X",
                                  static_cast<unsigned long long>(seq++),
                                  frame,
                                  static_cast<unsigned>(path),
                                  len,
                                  nloop,
                                  flg,
                                  nreg,
                                  static_cast<unsigned>(hi & 0xFu));
                    chronological.emplace_back(line);
                }
                cur += len;
                rem -= len;
            }
            else if (id == ps2x::gs_dump::PacketType::VSync)
            {
                if (rem < 1u)
                    break;
                char line[96]{};
                std::snprintf(line, sizeof(line), "%llu\tf%u\tVSYNC\tfield=%u",
                              static_cast<unsigned long long>(seq++),
                              frame,
                              static_cast<unsigned>(cur[0]));
                chronological.emplace_back(line);
                ++frame;
                ++cur;
                --rem;
            }
            else if (id == ps2x::gs_dump::PacketType::ReadFIFO2)
            {
                if (rem < 4u)
                    break;
                cur += 4u;
                rem -= 4u;
            }
            else if (id == ps2x::gs_dump::PacketType::Registers)
            {
                if (rem < ps2x::gs_dump::kPrivRegsBytes)
                    break;
                cur += ps2x::gs_dump::kPrivRegsBytes;
                rem -= ps2x::gs_dump::kPrivRegsBytes;
            }
            else
            {
                break;
            }
        }

        const size_t count = std::min(maxEntries, chronological.size());
        outLines.reserve(count);
        for (size_t i = 0u; i < count; ++i)
            outLines.push_back(std::move(chronological[chronological.size() - 1u - i]));
    }
}

GS::GS()
    : m_backend(createDefaultGsBackend())
{
    reset();
}

void GS::init(uint8_t *vram, uint32_t vramSize, GSRegisters *privRegs)
{
    m_localMemoryStorage = vram;
    m_localMemorySize = vramSize;
    m_privRegs = privRegs;
    registerGsMemoryBinding(this, vram, vramSize);
    if (!m_backend)
        m_backend = createDefaultGsBackend();
    m_backend->Initialize(vram, vramSize);
    reset();
}

void GS::reset()
{
    std::lock_guard<std::recursive_mutex> lock(m_stateMutex);
    std::memset(m_ctx, 0, sizeof(m_ctx));
    m_prim = {};
    m_primRegister = {};
    m_prmodeRegister = {};
    m_curR = 0x80;
    m_curG = 0x80;
    m_curB = 0x80;
    m_curA = 0x80;
    m_curQ = 1.0f;
    m_curS = 0.0f;
    m_curT = 0.0f;
    m_curU = 0;
    m_curV = 0;
    m_curFog = 0;
    m_fogR = 0;
    m_fogG = 0;
    m_fogB = 0;
    m_prmodecont = true;
    m_pabe = false;
    m_scanmsk = 0u;
    m_dimx = 0u;
    m_dthe = 0u;
    m_colclamp = 0u;
    m_texa = {0u, false, 0u};
    m_texclut = {0u, 0u, 0u};
    m_bitbltbuf = {};
    m_trxpos = {};
    m_trxreg = {};
    m_trxdir = 3;
    m_vtxCount = 0;
    m_vtxIndex = 0;
    m_preferredDisplaySourceFrame = {};
    m_preferredDisplayDestFbp = 0;
    m_hasPreferredDisplaySource = false;
    if (m_backend)
    {
        if (t_gsRun.owner == this)
        {
            flushGsRun(this);
            t_gsRun.owner = nullptr;
            t_gsRun.backend = nullptr;
            t_gsRun.stateBuilt = false;
        }
        m_backend->Flush();
        m_backend->Sync(GSSyncReason::Reset);
        if (!(t_skipPcsx2ResetForLoadState && ps2x::pcsx2_gs::isActive()))
        {
            m_backend->Reset();
        }
    }
    {
        std::lock_guard<std::mutex> presentationLock(m_presentationMutex);
        m_hostPresentationFrame.clear();
        m_hostPresentationWidth = 0u;
        m_hostPresentationHeight = 0u;
        m_hostPresentationDisplayFbp = 0u;
        m_hostPresentationSourceFbp = 0u;
        m_hostPresentationUsedPreferred = false;
        m_hasHostPresentationFrame = false;
    }

    m_debugHistoryWrite = 0;
    m_debugHistoryCount = 0;
    m_debugNextSeq = 1;
    m_debugFrameIndex = 0;
    m_debugLastVsyncTick = UINT64_MAX;

    for (int i = 0; i < 2; ++i)
    {
        m_ctx[i].frame.fbw = 10;
        m_ctx[i].scissor = {0, 639, 0, 447};
        m_ctx[i].xyoffset = {0, 0};
    }
}

GSContext &GS::activeContext()
{
    return m_ctx[m_prim.ctxt ? 1 : 0];
}

void GS::snapshotVRAM()
{
    {
        std::lock_guard<std::recursive_mutex> lock(m_stateMutex);
        flushGsRun(this);
    }
    // Presentation/debug snapshots run outside m_stateMutex so the EE can keep
    // feeding the GS while a backend performs host-side conversion. Keep the
    // selected backend alive and unswappable for the duration of the call.
    std::lock_guard<std::mutex> backendLock(m_backendLifetimeMutex);
    if (!m_backend)
        return;
    std::vector<uint8_t> snapshot;
    m_backend->Sync(GSSyncReason::DebugReadback);
    m_backend->SnapshotVram(snapshot);
    std::lock_guard<std::mutex> lock(m_snapshotMutex);
    m_displaySnapshot.swap(snapshot);
}

const uint8_t *GS::lockDisplaySnapshot(uint32_t &outSize)
{
    m_snapshotMutex.lock();
    if (m_displaySnapshot.empty())
    {
        outSize = 0;
        return nullptr;
    }

    outSize = static_cast<uint32_t>(m_displaySnapshot.size());
    return m_displaySnapshot.data();
}

GSDebugSnapshot GS::getDebugSnapshot() const
{
    std::lock_guard<std::recursive_mutex> lock(m_stateMutex);

    GSDebugSnapshot snapshot{};
    snapshot.ctx[0] = m_ctx[0];
    snapshot.ctx[1] = m_ctx[1];
    snapshot.prim = m_prim;
    snapshot.texa = m_texa;
    snapshot.texclut = m_texclut;
    snapshot.scanmsk = m_scanmsk;
    snapshot.dimx = m_dimx;
    snapshot.dthe = m_dthe;
    snapshot.colclamp = m_colclamp;
    snapshot.bitbltbuf = m_bitbltbuf;
    snapshot.trxpos = m_trxpos;
    snapshot.trxreg = m_trxreg;
    const GSTransferSnapshot transfer = m_backend ? m_backend->GetTransferSnapshot() : GSTransferSnapshot{};
    snapshot.trxdir = transfer.direction;
    snapshot.transferX = transfer.x;
    snapshot.transferY = transfer.y;
    snapshot.transferTotalPixels = transfer.totalPixels;
    snapshot.transferCopiedPixels = transfer.copiedPixels;
    snapshot.lastDisplayBaseBytes = m_lastDisplayBaseBytes;
    snapshot.preferredDisplaySourceFrame = m_preferredDisplaySourceFrame;
    snapshot.preferredDisplayDestFbp = m_preferredDisplayDestFbp;
    snapshot.hasPreferredDisplaySource = m_hasPreferredDisplaySource;
    {
        std::lock_guard<std::mutex> presentationLock(m_presentationMutex);
        snapshot.hostPresentationWidth = m_hostPresentationWidth;
        snapshot.hostPresentationHeight = m_hostPresentationHeight;
        snapshot.hostPresentationDisplayFbp = m_hostPresentationDisplayFbp;
        snapshot.hostPresentationSourceFbp = m_hostPresentationSourceFbp;
        snapshot.hostPresentationUsedPreferred = m_hostPresentationUsedPreferred;
        snapshot.hasHostPresentationFrame = m_hasHostPresentationFrame;
    }
    snapshot.localToHostPendingBytes = transfer.localToHostPendingBytes;
    return snapshot;
}

std::vector<GSDebugHistoryEntry> GS::getDebugHistory() const
{
    std::lock_guard<std::recursive_mutex> lock(m_stateMutex);

    std::vector<GSDebugHistoryEntry> out;
    out.reserve(m_debugHistoryCount);
    const size_t first = (m_debugHistoryWrite + kDebugHistoryCapacity - m_debugHistoryCount) % kDebugHistoryCapacity;
    for (size_t i = 0; i < m_debugHistoryCount; ++i)
    {
        out.push_back(m_debugHistory[(first + i) % kDebugHistoryCapacity]);
    }
    return out;
}

void GS::clearDebugHistory()
{
    std::lock_guard<std::recursive_mutex> lock(m_stateMutex);
    m_debugHistoryWrite = 0;
    m_debugHistoryCount = 0;
    m_debugNextSeq = 1;
    m_debugFrameIndex = 0;
    m_debugLastVsyncTick = UINT64_MAX;
}

bool GS::isDebugHistoryPaused() const
{
    std::lock_guard<std::recursive_mutex> lock(m_stateMutex);
    return m_debugHistoryPaused;
}

void GS::setDebugHistoryPaused(bool paused)
{
    std::lock_guard<std::recursive_mutex> lock(m_stateMutex);
    m_debugHistoryPaused = paused;
}

GSDebugHistoryEntry GS::makeDebugEventUnlocked(GSDebugEventKind kind) const
{
    GSDebugHistoryEntry entry{};
    entry.kind = kind;
    entry.prim = m_prim;
    const uint32_t ci = m_prim.ctxt ? 1u : 0u;
    entry.frame = m_ctx[ci].frame;
    entry.zbuf = m_ctx[ci].zbuf;
    entry.tex0 = m_ctx[ci].tex0;
    entry.scissor = m_ctx[ci].scissor;
    entry.test = m_ctx[ci].test;
    entry.alpha = m_ctx[ci].alpha;
    entry.bitbltbuf = m_bitbltbuf;
    entry.trxpos = m_trxpos;
    entry.trxreg = m_trxreg;
    const GSTransferSnapshot transfer = m_backend ? m_backend->GetTransferSnapshot() : GSTransferSnapshot{};
    entry.trxdir = transfer.direction;
    entry.transferPixels = transfer.totalPixels;
    return entry;
}

void GS::recordDebugEventUnlocked(GSDebugHistoryEntry entry)
{
    if (m_debugHistoryPaused)
    {
        return;
    }

    const uint64_t tick = m_privRegs ? m_privRegs->vsyncTick.load(std::memory_order_acquire) : 0u;
    if (m_debugLastVsyncTick == UINT64_MAX)
    {
        m_debugLastVsyncTick = tick;
    }
    else if (tick != m_debugLastVsyncTick)
    {
        ++m_debugFrameIndex;
        m_debugLastVsyncTick = tick;
    }

    entry.seq = m_debugNextSeq++;
    entry.vsyncTick = tick;
    entry.frameIndex = m_debugFrameIndex;

    m_debugHistory[m_debugHistoryWrite] = entry;
    m_debugHistoryWrite = (m_debugHistoryWrite + 1u) % kDebugHistoryCapacity;
    if (m_debugHistoryCount < kDebugHistoryCapacity)
    {
        ++m_debugHistoryCount;
    }
}

void GS::recordGifTagDebugEventUnlocked(uint32_t sizeBytes, uint32_t nloop, uint8_t flg, uint32_t nreg)
{
    if (m_debugHistoryPaused)
    {
        return;
    }

    GSDebugHistoryEntry entry = makeDebugEventUnlocked(GSDebugEventKind::GifTag);
    entry.gifSizeBytes = sizeBytes;
    entry.gifNloop = nloop;
    entry.gifFlg = flg;
    entry.gifNreg = static_cast<uint8_t>(std::min<uint32_t>(nreg, 16u));
    recordDebugEventUnlocked(entry);
}

void GS::recordRegisterDebugEventUnlocked(uint8_t regAddr, uint64_t value)
{
    if (m_debugHistoryPaused)
    {
        return;
    }

    switch (regAddr)
    {
    case GS_REG_PRIM:
    case GS_REG_TEX0_1:
    case GS_REG_TEX0_2:
    case GS_REG_TEX2_1:
    case GS_REG_TEX2_2:
    case GS_REG_TEXA:
    case GS_REG_TEXCLUT:
    case GS_REG_FRAME_1:
    case GS_REG_FRAME_2:
    case GS_REG_ZBUF_1:
    case GS_REG_ZBUF_2:
    case GS_REG_ALPHA_1:
    case GS_REG_ALPHA_2:
    case GS_REG_TEST_1:
    case GS_REG_TEST_2:
    case GS_REG_SCISSOR_1:
    case GS_REG_SCISSOR_2:
    case GS_REG_XYOFFSET_1:
    case GS_REG_XYOFFSET_2:
    case GS_REG_BITBLTBUF:
    case GS_REG_TRXPOS:
    case GS_REG_TRXREG:
    case GS_REG_TRXDIR:
        break;
    default:
        return;
    }

    GSDebugHistoryEntry entry = makeDebugEventUnlocked(GSDebugEventKind::Register);
    entry.reg = regAddr;
    entry.regValue = value;
    recordDebugEventUnlocked(entry);
}

void GS::recordDrawDebugEventUnlocked(int vertexCount)
{
    if (m_debugHistoryPaused)
    {
        return;
    }

    if (vertexCount <= 0)
    {
        return;
    }

    GSDebugHistoryEntry entry = makeDebugEventUnlocked(GSDebugEventKind::Draw);
    entry.vertexCount = static_cast<uint32_t>(vertexCount);

    const int count = std::min(vertexCount, kMaxVerts);
    entry.xMin = entry.xMax = m_vtxQueue[0].x;
    entry.yMin = entry.yMax = m_vtxQueue[0].y;
    entry.zMin = entry.zMax = m_vtxQueue[0].z;
    entry.aMin = entry.aMax = m_vtxQueue[0].a;

    for (int i = 1; i < count; ++i)
    {
        const GSVertex &v = m_vtxQueue[i];
        entry.xMin = std::min(entry.xMin, v.x);
        entry.xMax = std::max(entry.xMax, v.x);
        entry.yMin = std::min(entry.yMin, v.y);
        entry.yMax = std::max(entry.yMax, v.y);
        entry.zMin = std::min(entry.zMin, v.z);
        entry.zMax = std::max(entry.zMax, v.z);
        entry.aMin = std::min(entry.aMin, v.a);
        entry.aMax = std::max(entry.aMax, v.a);
    }

    recordDebugEventUnlocked(entry);
}

void GS::recordTransferDebugEventUnlocked()
{
    if (m_debugHistoryPaused)
    {
        return;
    }

    GSDebugHistoryEntry entry = makeDebugEventUnlocked(GSDebugEventKind::Transfer);
    entry.transferPixels = m_backend ? m_backend->GetTransferSnapshot().totalPixels : 0u;
    recordDebugEventUnlocked(entry);
}

void GS::recordPresentDebugEventUnlocked(uint32_t displayFbp, uint32_t sourceFbp, uint32_t width, uint32_t height, bool usedPreferred)
{
    if (m_debugHistoryPaused)
    {
        return;
    }

    GSDebugHistoryEntry entry = makeDebugEventUnlocked(GSDebugEventKind::Present);
    entry.displayFbp = displayFbp;
    entry.sourceFbp = sourceFbp;
    entry.width = width;
    entry.height = height;
    entry.usedPreferred = usedPreferred;
    recordDebugEventUnlocked(entry);
}

bool GS::getPreferredDisplaySource(GSFrameReg &outSource, uint32_t &outDestFbp) const
{
    std::lock_guard<std::recursive_mutex> lock(m_stateMutex);
    if (!m_hasPreferredDisplaySource)
    {
        outSource = {};
        outDestFbp = 0u;
        return false;
    }

    outSource = m_preferredDisplaySourceFrame;
    outDestFbp = m_preferredDisplayDestFbp;
    return true;
}

void GS::unlockDisplaySnapshot()
{
    m_snapshotMutex.unlock();
}

uint32_t GS::getLastDisplayBaseBytes() const
{
    return m_lastDisplayBaseBytes;
}

void GS::refreshDisplaySnapshot()
{
    snapshotVRAM();
}

GSPresentationRequest GS::buildPresentationRequestUnlocked() const
{
    GSPresentationRequest request{};
    if (!m_privRegs)
        return request;
    request.pmode = m_privRegs->pmode;
    request.smode2 = m_privRegs->smode2;
    request.dispfb1 = m_privRegs->dispfb1;
    request.display1 = m_privRegs->display1;
    request.dispfb2 = m_privRegs->dispfb2;
    request.display2 = m_privRegs->display2;
    request.bgcolor = m_privRegs->bgcolor;
    request.vsyncTick = m_privRegs->vsyncTick.load(std::memory_order_acquire);
    request.contextFrames[0] = m_ctx[0].frame;
    request.contextFrames[1] = m_ctx[1].frame;
    request.preferredSource = m_preferredDisplaySourceFrame;
    request.preferredDestFbp = m_preferredDisplayDestFbp;
    request.hasPreferredSource = m_hasPreferredDisplaySource;
    return request;
}

void GS::latchHostPresentationFrame()
{
    GSPresentationRequest request{};
    bool captureNeedStart = false;
    uint64_t captureVsyncTick = 0u;
    float captureSuffixQ = 1.0f;
    uint8_t capturePrivRegs[ps2x::gs_dump::kPrivRegsBytes]{};
    ps2x::gs_dump::FreezeStatePrefix capturePrefix{};
    std::vector<uint8_t> captureFallbackVram;
    {
        std::lock_guard<std::recursive_mutex> lock(m_stateMutex);
        flushGsRun(this);
        if (!m_backend || !m_privRegs)
        {
            std::lock_guard<std::mutex> presentationLock(m_presentationMutex);
            m_hostPresentationFrame.clear();
            m_hasHostPresentationFrame = false;
            m_hostPresentationWidth = m_hostPresentationHeight = 0u;
            return;
        }
        request = buildPresentationRequestUnlocked();

        const bool wantCaptureVsync = ps2x::gs_dump::g_captureArmedOrActive.load(std::memory_order_acquire);
        const bool wantBlackBoxVsync = g_blackBox.enabled.load(std::memory_order_relaxed);
        if ((wantCaptureVsync || wantBlackBoxVsync) &&
            !ps2x::gs_dump::g_replayActive.load(std::memory_order_relaxed))
        {
            captureVsyncTick = m_privRegs->vsyncTick.load(std::memory_order_acquire);
            const uint8_t field = static_cast<uint8_t>((m_privRegs->csr.load(std::memory_order_acquire) >> 13) & 1u);
            bool prefixFilled = false;
            auto ensurePrefixFilled = [&]()
            {
                if (prefixFilled)
                    return;
                prefixFilled = true;
                captureSuffixQ = m_curQ;
                capturePrefix.version = ps2x::gs_dump::kStateVersion;
                capturePrefix.prim = encodePrimRegBits(m_prim);
                capturePrefix.prmodecont = m_prmodecont ? 1ull : 0ull;
                capturePrefix.texclut = encodeTexClutBits(m_texclut);
                capturePrefix.scanmsk = m_scanmsk;
                capturePrefix.texa = encodeTexaBits(m_texa);
                capturePrefix.fogcol = static_cast<uint64_t>(m_fogR) |
                                       (static_cast<uint64_t>(m_fogG) << 8) |
                                       (static_cast<uint64_t>(m_fogB) << 16);
                capturePrefix.dimx = m_dimx;
                capturePrefix.dthe = m_dthe;
                capturePrefix.colclamp = m_colclamp;
                capturePrefix.pabe = m_pabe ? 1ull : 0ull;
                capturePrefix.bitbltbuf = encodeBitBltBufBits(m_bitbltbuf);
                capturePrefix.trxdir = m_trxdir;
                capturePrefix.trxpos = encodeTrxPosBits(m_trxpos);
                capturePrefix.trxreg = encodeTrxRegBits(m_trxreg);
                for (int ci = 0; ci < 2; ++ci)
                {
                    auto &dstCtx = capturePrefix.ctxt[ci];
                    const auto &srcCtx = m_ctx[ci];
                    dstCtx.xyoffset = encodeXYOffsetBits(srcCtx.xyoffset);
                    dstCtx.tex0 = encodeTex0Bits(srcCtx.tex0);
                    dstCtx.tex1 = srcCtx.tex1;
                    dstCtx.clamp = srcCtx.clamp;
                    dstCtx.miptbp1 = srcCtx.miptbp1;
                    dstCtx.miptbp2 = srcCtx.miptbp2;
                    dstCtx.scissor = encodeScissorBits(srcCtx.scissor);
                    dstCtx.alpha = srcCtx.alpha;
                    dstCtx.test = srcCtx.test;
                    dstCtx.fba = srcCtx.fba;
                    dstCtx.frame = encodeFrameBits(srcCtx.frame);
                    dstCtx.zbuf = encodeZbufBits(srcCtx.zbuf);
                }
                capturePrefix.vR = m_curR;
                capturePrefix.vG = m_curG;
                capturePrefix.vB = m_curB;
                capturePrefix.vA = m_curA;
                capturePrefix.vQ = m_curQ;
                capturePrefix.vS = m_curS;
                capturePrefix.vT = m_curT;
                capturePrefix.vUv = static_cast<uint32_t>(m_curU & 0xFFFFu) |
                                    (static_cast<uint32_t>(m_curV & 0xFFFFu) << 16);
                capturePrefix.vFog = m_curFog;
                ps2x::gs_dump::packPrivRegs(*m_privRegs, capturePrivRegs);
            };

            if (wantCaptureVsync)
            {
                std::lock_guard<std::mutex> capLock(g_dumpCapture.mutex);
                if (g_dumpCapture.active)
                {
                    ps2x::gs_dump::packPrivRegs(*m_privRegs, capturePrivRegs);
                    g_dumpCapture.recordVsyncLocked(capturePrivRegs, field);
                }
                else if (g_dumpCapture.pending && captureVsyncTick >= g_dumpCapture.captureAfterTick)
                {
                    captureNeedStart = true;
                    ensurePrefixFilled();
                    if (m_localMemoryStorage && m_localMemorySize >= ps2x::gs_dump::kVramBytes)
                    {
                        captureFallbackVram.assign(m_localMemoryStorage,
                                                   m_localMemoryStorage + ps2x::gs_dump::kVramBytes);
                    }
                }
            }

            if (wantBlackBoxVsync)
            {
                ensurePrefixFilled();
                g_blackBox.onVsync(capturePrefix,
                                   capturePrivRegs,
                                   captureSuffixQ,
                                   m_localMemoryStorage,
                                   m_localMemorySize,
                                   field,
                                   captureVsyncTick);
            }
        }
    }

    if (captureNeedStart)
    {
        std::vector<uint8_t> vramSnap;
        {
            std::lock_guard<std::mutex> backendLock(m_backendLifetimeMutex);
            if (m_backend)
            {
                m_backend->Flush();
                m_backend->Sync(GSSyncReason::DebugReadback);
                m_backend->SnapshotVram(vramSnap);
            }
        }
        if (vramSnap.size() < ps2x::gs_dump::kVramBytes &&
            captureFallbackVram.size() >= ps2x::gs_dump::kVramBytes)
        {
            vramSnap = std::move(captureFallbackVram);
        }
        std::lock_guard<std::mutex> capLock(g_dumpCapture.mutex);
        g_dumpCapture.startWithSnapshotLocked(capturePrefix,
                                              vramSnap,
                                              capturePrivRegs,
                                              captureSuffixQ,
                                              captureVsyncTick);
    }

    PresentationFrame frame{};
    {
        std::lock_guard<std::mutex> backendLock(m_backendLifetimeMutex);
        if (auto *threaded = dynamic_cast<ThreadedGsBackend *>(m_backend.get()))
        {
            threaded->EnqueueAsyncPresent(request, [this](PresentationFrame &&asyncFrame)
                                          {
                                              const bool hasFrame = static_cast<bool>(asyncFrame);
                                              {
                                                  std::lock_guard<std::mutex> presentationLock(m_presentationMutex);
                                                  m_hostPresentationFrame = std::move(asyncFrame.pixels);
                                                  m_hostPresentationWidth = asyncFrame.width;
                                                  m_hostPresentationHeight = asyncFrame.height;
                                                  m_hostPresentationDisplayFbp = asyncFrame.displayFbp;
                                                  m_hostPresentationSourceFbp = asyncFrame.sourceFbp;
                                                  m_hostPresentationUsedPreferred = asyncFrame.usedPreferred;
                                                  m_hasHostPresentationFrame = hasFrame;
                                              }
                                              if (hasFrame || !GSSharedPresent::Active())
                                              {
                                                  ps2x::gs_present::notifyFramePublished();
                                              }
                                          });
            return;
        }
        if (ps2x::pcsx2_gs::isActive())
        {
            const uint64_t csrVal = m_privRegs->csr.load(std::memory_order_acquire);
            const uint64_t priv19[19] = {
                m_privRegs->pmode, m_privRegs->smode1, m_privRegs->smode2, m_privRegs->srfsh,
                m_privRegs->synch1, m_privRegs->synch2, m_privRegs->syncv,
                m_privRegs->dispfb1, m_privRegs->display1, m_privRegs->dispfb2, m_privRegs->display2,
                m_privRegs->extbuf, m_privRegs->extdata, m_privRegs->extwrite, m_privRegs->bgcolor,
                csrVal, m_privRegs->imr, m_privRegs->busdir, m_privRegs->siglblid};
            const int field = static_cast<int>((csrVal >> 13) & 1ull);
            ps2x::pcsx2_gs::onVsyncAndSnapshot(
                priv19,
                field,
                basara::settings::aspectMode(),
                frame.pixels,
                frame.width,
                frame.height);
            frame.displayFbp = static_cast<uint32_t>(m_privRegs->dispfb1 & 0x1FFu);
            frame.sourceFbp = frame.displayFbp;
            frame.usedPreferred = (m_privRegs->pmode & 3ull) != 0ull;
        }
        else if (m_backend)
        {
            m_backend->Flush();
            m_backend->Sync(GSSyncReason::Presentation);
            frame = m_backend->Present(request);
        }
    }

    const bool hasFrame = static_cast<bool>(frame);
    const uint32_t displayFbp = frame.displayFbp;
    const uint32_t sourceFbp = frame.sourceFbp;
    const uint32_t width = frame.width;
    const uint32_t height = frame.height;
    const bool usedPreferred = frame.usedPreferred;
    {
        std::lock_guard<std::mutex> presentationLock(m_presentationMutex);
        m_hostPresentationFrame = std::move(frame.pixels);
        m_hostPresentationWidth = width;
        m_hostPresentationHeight = height;
        m_hostPresentationDisplayFbp = displayFbp;
        m_hostPresentationSourceFbp = sourceFbp;
        m_hostPresentationUsedPreferred = usedPreferred;
        m_hasHostPresentationFrame = hasFrame;
    }
    ps2x::gs_present::notifyFramePublished();

    if (hasFrame)
    {
        std::lock_guard<std::recursive_mutex> lock(m_stateMutex);
        recordPresentDebugEventUnlocked(displayFbp, sourceFbp, width, height, usedPreferred);
    }
}

bool GS::copyLatchedHostPresentationFrame(std::vector<uint8_t> &outPixels,
                                          uint32_t &outWidth,
                                          uint32_t &outHeight,
                                          uint32_t *outDisplayFbp,
                                          uint32_t *outSourceFbp,
                                          bool *outUsedPreferred) const
{
    std::lock_guard<std::mutex> lock(m_presentationMutex);
    if (!m_hasHostPresentationFrame || m_hostPresentationFrame.empty())
    {
        outPixels.clear();
        outWidth = 0u;
        outHeight = 0u;
        if (outDisplayFbp)
            *outDisplayFbp = 0u;
        if (outSourceFbp)
            *outSourceFbp = 0u;
        if (outUsedPreferred)
            *outUsedPreferred = false;
        return false;
    }

    outWidth = m_hostPresentationWidth;
    outHeight = m_hostPresentationHeight;
    if (outDisplayFbp)
        *outDisplayFbp = m_hostPresentationDisplayFbp;
    if (outSourceFbp)
        *outSourceFbp = m_hostPresentationSourceFbp;
    if (outUsedPreferred)
        *outUsedPreferred = m_hostPresentationUsedPreferred;

    const size_t packedRowBytes = static_cast<size_t>(outWidth) * 4u;
    outPixels.resize(packedRowBytes * static_cast<size_t>(outHeight));
    if (outWidth != 0u && outHeight != 0u)
    {
        if (m_hostPresentationFrame.size() == packedRowBytes * static_cast<size_t>(outHeight))
        {
            std::memcpy(outPixels.data(), m_hostPresentationFrame.data(), outPixels.size());
            return true;
        }
        const size_t sourceRowBytes = static_cast<size_t>(std::max<uint32_t>(kHostFrameWidth, outWidth)) * 4u;
        for (uint32_t y = 0; y < outHeight; ++y)
        {
            const size_t srcOffset = static_cast<size_t>(y) * sourceRowBytes;
            const size_t dstOffset = static_cast<size_t>(y) * packedRowBytes;
            if (srcOffset + packedRowBytes > m_hostPresentationFrame.size() ||
                dstOffset + packedRowBytes > outPixels.size())
            {
                outPixels.clear();
                outWidth = 0u;
                outHeight = 0u;
                if (outDisplayFbp)
                    *outDisplayFbp = 0u;
                if (outSourceFbp)
                    *outSourceFbp = 0u;
                if (outUsedPreferred)
                    *outUsedPreferred = false;
                return false;
            }

            std::memcpy(outPixels.data() + dstOffset,
                        m_hostPresentationFrame.data() + srcOffset,
                        packedRowBytes);
        }
    }
    return true;
}

void GS::processGIFPacket(const uint8_t *data, uint32_t sizeBytes)
{
    std::lock_guard<std::recursive_mutex> lock(m_stateMutex);
    if (!data || sizeBytes < 16 || !m_backend)
        return;

    GifRecordDepthGuard gifRecordGuard;
    recordTransferToActiveDestinations(ps2x::gs_dump::TransferPath::Path3, data, sizeBytes);

    // Quick header guard: image-upload setup tags are always PACKED, NREG=1 (0xE A+D), NLOOP=4.
    if (sizeBytes >= 96u &&
        (loadLE64(data) & 0xFC00000000007FFFull) == 0x1000000000000004ull &&
        (loadLE64(data + 8u) & 0xFull) == 0xEull &&
        tryProcessNativeImageUploadPacket(data, sizeBytes))
    {
        return;
    }

    PS2_IF_AGRESSIVE_LOGS({
        const uint32_t packetIndex = s_debugGifPacketCount.fetch_add(1, std::memory_order_relaxed);
        if (packetIndex < 48u)
        {
            const uint64_t tagLo = loadLE64(data);
            const uint32_t nloop = static_cast<uint32_t>(tagLo & 0x7FFFu);
            const uint8_t flg = static_cast<uint8_t>((tagLo >> 58) & 0x3u);
            uint32_t nreg = static_cast<uint32_t>((tagLo >> 60) & 0xFu);
            if (nreg == 0u)
                nreg = 16u;
            RUNTIME_LOG("[gs:gif] idx=" << packetIndex
                                        << " size=" << sizeBytes
                                        << " nloop=" << nloop
                                        << " flg=" << static_cast<uint32_t>(flg)
                                        << " nreg=" << nreg
                                        << " ctx0fbp=" << m_ctx[0].frame.fbp
                                        << " ctx1fbp=" << m_ctx[1].frame.fbp
                                        << std::endl);
        }
    });

    uint32_t offset = 0;
    while (offset + 16 <= sizeBytes)
    {
        uint64_t tagLo = loadLE64(data + offset);
        uint64_t tagHi = loadLE64(data + offset + 8);
        offset += 16;

        m_curQ = 1.0f;

        uint32_t nloop = static_cast<uint32_t>(tagLo & 0x7FFF);
        uint8_t flg = static_cast<uint8_t>((tagLo >> 58) & 0x3);
        uint32_t nreg = static_cast<uint32_t>((tagLo >> 60) & 0xF);
        if (nreg == 0)
            nreg = 16;

        recordGifTagDebugEventUnlocked(sizeBytes, nloop, flg, nreg);

        bool pre = ((tagLo >> 46) & 1) != 0;
        if (pre)
        {
            writeRegisterUnlocked(GS_REG_PRIM, (tagLo >> 47) & 0x7FF);
        }

        uint8_t regs[16];
        for (uint32_t i = 0; i < nreg; ++i)
            regs[i] = static_cast<uint8_t>((tagHi >> (i * 4)) & 0xF);

        if (flg == GIF_FMT_PACKED)
        {
            const uint64_t packBytes = static_cast<uint64_t>(nloop) * static_cast<uint64_t>(nreg) * 16ull;
            if (packBytes <= static_cast<uint64_t>(sizeBytes - offset))
            {
                const uint8_t *packPtr = data + offset;
                const bool fastStrip =
                    nloop > 0u &&
                    m_vtxCount < 3 &&
                    m_debugHistoryPaused &&
                    (m_prim.type == GS_PRIM_TRISTRIP || m_prim.type == GS_PRIM_TRIANGLE) &&
                    !ps2x::gs_dump::g_replayActive.load(std::memory_order_relaxed) &&
                    ((nreg == 3u && regs[0] == 0x02u && regs[1] == 0x01u && (regs[2] == 0x04u || regs[2] == 0x05u)) ||
                     (nreg == 2u && regs[0] == 0x01u && (regs[1] == 0x04u || regs[1] == 0x05u)));
                if (fastStrip)
                {
                    if (t_gsRun.owner != this)
                    {
                        flushGsRun(t_gsRun.owner);
                        t_gsRun.owner = this;
                        t_gsRun.backend = dynamic_cast<ThreadedGsBackend *>(m_backend.get());
                        t_gsRun.stateBuilt = false;
                        t_gsRun.primCount = 0u;
                        t_gsRun.vertCount = 0u;
                    }
                    if (t_gsRun.backend)
                    {
                        if (!t_gsRun.stateBuilt)
                        {
                            t_gsRun.state.context = m_ctx[m_prim.ctxt ? 1 : 0];
                            t_gsRun.state.prim = m_prim;
                            t_gsRun.state.texa = m_texa;
                            t_gsRun.state.texclut = m_texclut;
                            t_gsRun.state.pabe = m_pabe;
                            t_gsRun.state.scanmsk = m_scanmsk;
                            t_gsRun.state.dimx = m_dimx;
                            t_gsRun.state.dthe = m_dthe;
                            t_gsRun.state.colclamp = m_colclamp;
                            t_gsRun.state.fogR = m_fogR;
                            t_gsRun.state.fogG = m_fogG;
                            t_gsRun.state.fogB = m_fogB;
                            t_gsRun.state.textureWidth = static_cast<uint16_t>(1u << std::min<uint32_t>(t_gsRun.state.context.tex0.tw, 10u));
                            t_gsRun.state.textureHeight = static_cast<uint16_t>(1u << std::min<uint32_t>(t_gsRun.state.context.tex0.th, 10u));
                            const uint64_t tex1 = t_gsRun.state.context.tex1;
                            const uint8_t mmag = static_cast<uint8_t>((tex1 >> 5u) & 0x1u);
                            const uint8_t mmin = static_cast<uint8_t>((tex1 >> 6u) & 0x7u);
                            t_gsRun.state.linearFilter = mmag != 0u || mmin == 1u || (mmin & 0x4u) != 0u;
                            t_gsRun.stateBuilt = true;
                        }
                        if (m_hasPreferredDisplaySource && t_gsRun.state.context.frame.fbp == m_preferredDisplayDestFbp)
                            m_hasPreferredDisplaySource = false;

                        const bool hasSt = (nreg == 3u);
                        const bool isXyzf = (regs[nreg - 1u] == 0x04u);
                        const bool isStrip = (m_prim.type == GS_PRIM_TRISTRIP);
                        const uint16_t curU = m_curU;
                        const uint16_t curV = m_curV;
                        const uint8_t curFog = m_curFog;
                        float curS = m_curS;
                        float curT = m_curT;
                        float curQ = m_curQ;
                        uint8_t curR = m_curR;
                        uint8_t curG = m_curG;
                        uint8_t curB = m_curB;
                        uint8_t curA = m_curA;
                        int vtxCount = m_vtxCount;

                        for (uint32_t loop = 0u; loop < nloop; ++loop)
                        {
                            if (hasSt)
                            {
                                const uint64_t stLo = loadLE64(packPtr);
                                const uint64_t stHi = loadLE64(packPtr + 8u);
                                packPtr += 16u;
                                const uint32_t sBits = static_cast<uint32_t>(stLo);
                                const uint32_t tBits = static_cast<uint32_t>(stLo >> 32u);
                                const uint32_t qBits = static_cast<uint32_t>(stHi);
                                std::memcpy(&curS, &sBits, 4u);
                                std::memcpy(&curT, &tBits, 4u);
                                std::memcpy(&curQ, &qBits, 4u);
                                if (curQ == 0.0f)
                                    curQ = 1.0f;
                            }

                            const uint64_t colLo = loadLE64(packPtr);
                            const uint64_t colHi = loadLE64(packPtr + 8u);
                            packPtr += 16u;
                            curR = static_cast<uint8_t>(colLo & 0xFFu);
                            curG = static_cast<uint8_t>((colLo >> 32u) & 0xFFu);
                            curB = static_cast<uint8_t>(colHi & 0xFFu);
                            curA = static_cast<uint8_t>((colHi >> 32u) & 0xFFu);

                            const uint64_t xyzLo = loadLE64(packPtr);
                            const uint64_t xyzHi = loadLE64(packPtr + 8u);
                            packPtr += 16u;
                            const bool adk = ((xyzHi >> 47u) & 1u) != 0u;

                            GSVertex &vtx = m_vtxQueue[vtxCount & 3];
                            vtx.x = static_cast<float>(static_cast<uint16_t>(xyzLo & 0xFFFFu)) * 0.0625f;
                            vtx.y = static_cast<float>(static_cast<uint16_t>((xyzLo >> 32u) & 0xFFFFu)) * 0.0625f;
                            vtx.z = isXyzf
                                        ? static_cast<float>(static_cast<uint32_t>((xyzHi >> 4u) & 0xFFFFFFu))
                                        : static_cast<float>(static_cast<uint32_t>(xyzHi));
                            vtx.r = curR;
                            vtx.g = curG;
                            vtx.b = curB;
                            vtx.a = curA;
                            vtx.q = curQ;
                            vtx.s = curS;
                            vtx.t = curT;
                            vtx.u = curU;
                            vtx.v = curV;
                            vtx.fog = isXyzf ? static_cast<uint8_t>((xyzHi >> 36u) & 0xFFu) : curFog;

                            ++vtxCount;
                            ++m_vtxIndex;
                            if (vtxCount >= 3)
                            {
                                if (!adk)
                                {
                                    GSVertex *dstV = t_gsRun.verts + t_gsRun.vertCount;
                                    dstV[0] = m_vtxQueue[0];
                                    dstV[1] = m_vtxQueue[1];
                                    dstV[2] = m_vtxQueue[2];
                                    t_gsRun.vertCount += 3u;
                                    t_gsRun.counts[t_gsRun.primCount++] = 3u;
                                    if (t_gsRun.primCount == GsRunStaging::kMaxPrims)
                                        flushGsRun(this);
                                }
                                if (isStrip)
                                {
                                    m_vtxQueue[0] = m_vtxQueue[1];
                                    m_vtxQueue[1] = m_vtxQueue[2];
                                    vtxCount = 2;
                                }
                                else
                                {
                                    vtxCount = 0;
                                }
                            }
                        }

                        m_curS = curS;
                        m_curT = curT;
                        m_curQ = curQ;
                        m_curR = curR;
                        m_curG = curG;
                        m_curB = curB;
                        m_curA = curA;
                        m_vtxCount = vtxCount;
                        offset += static_cast<uint32_t>(packBytes);
                        continue;
                    }
                }
                for (uint32_t loop = 0; loop < nloop; ++loop)
                {
                    for (uint32_t r = 0; r < nreg; ++r)
                    {
                        const uint64_t lo = loadLE64(packPtr);
                        const uint64_t hi = loadLE64(packPtr + 8);
                        packPtr += 16;
                        writeRegisterPacked(regs[r], lo, hi);
                    }
                }
                offset += static_cast<uint32_t>(packBytes);
            }
            else
            {
                for (uint32_t loop = 0; loop < nloop; ++loop)
                {
                    for (uint32_t r = 0; r < nreg; ++r)
                    {
                        if (offset + 16 > sizeBytes)
                        {
                            return;
                        }
                        uint64_t lo = loadLE64(data + offset);
                        uint64_t hi = loadLE64(data + offset + 8);
                        offset += 16;
                        writeRegisterPacked(regs[r], lo, hi);
                    }
                }
            }
        }
        else if (flg == GIF_FMT_REGLIST)
        {
            for (uint32_t loop = 0; loop < nloop; ++loop)
            {
                for (uint32_t r = 0; r < nreg; ++r)
                {
                    if (offset + 8 > sizeBytes)
                    {
                        return;
                    }
                    writeRegisterUnlocked(regs[r], loadLE64(data + offset));
                    offset += 8;
                }
            }
            if ((nloop * nreg) & 1)
                offset += 8;
        }
        else if (flg == GIF_FMT_IMAGE || flg == GIF_FMT_DISABLED)
        {
            // FLG=3 ("disabled" in the GS manual) behaves exactly like IMAGE: NLOOP qwords of image data.
            uint32_t imageBytes = nloop * 16;
            if (offset + imageBytes > sizeBytes)
                imageBytes = sizeBytes - offset;
            processImageData(data + offset, imageBytes);
            offset += imageBytes;
        }
    }
}

bool GS::processNativePackedGIFPacket(const uint8_t *data, uint32_t sizeBytes)
{
    std::lock_guard<std::recursive_mutex> lock(m_stateMutex);
    if (!data || sizeBytes < 16u || !m_backend)
        return false;

    if (!validatePackedGifPacket(data, sizeBytes))
        return false;

    GifRecordDepthGuard gifRecordGuard;
    recordTransferToActiveDestinations(ps2x::gs_dump::TransferPath::Path3, data, sizeBytes);

    const bool processed = visitPackedGifPacket(data, sizeBytes, [&](const PackedGifPacketTag &tag)
                                                {
        m_curQ = 1.0f;

        recordGifTagDebugEventUnlocked(sizeBytes, tag.nloop, GIF_FMT_PACKED, tag.nreg);

        const bool pre = ((tag.lo >> 46u) & 1u) != 0u;
        if (pre)
            writeRegisterUnlocked(GS_REG_PRIM, (tag.lo >> 47u) & 0x7FFu);

        uint32_t offset = tag.payloadOffset;
        for (uint32_t loop = 0u; loop < tag.nloop; ++loop)
        {
            for (uint32_t r = 0u; r < tag.nreg; ++r)
            {
                const uint64_t lo = loadLE64(data + offset);
                const uint64_t hi = loadLE64(data + offset + 8u);
                offset += 16u;
                writeRegisterPacked(tag.regs[r], lo, hi);
            }
        }

        return true; });

    if (!processed)
        return false;

    ++m_nativePackedGIFPacketCount;
    return true;
}

void GS::uploadImageNative(uint64_t bitbltbuf,
                           uint64_t trxpos,
                           uint64_t trxreg,
                           uint64_t trxdir,
                           const uint8_t *data,
                           uint32_t sizeBytes)
{
    std::lock_guard<std::recursive_mutex> lock(m_stateMutex);
    if (data && sizeBytes > 0u && m_backend)
    {
        recordNativeUploadAsGif(bitbltbuf, trxpos, trxreg, trxdir, data, sizeBytes);
    }
    uploadImageNativeUnlocked(bitbltbuf, trxpos, trxreg, trxdir, data, sizeBytes);
}

void GS::uploadImageNativeUnlocked(uint64_t bitbltbuf,
                                   uint64_t trxpos,
                                   uint64_t trxreg,
                                   uint64_t trxdir,
                                   const uint8_t *data,
                                   uint32_t sizeBytes)
{
    flushGsRun(this);
    if (!data || sizeBytes == 0 || !m_backend)
        return;

    writeRegisterUnlocked(GS_REG_BITBLTBUF, bitbltbuf);
    writeRegisterUnlocked(GS_REG_TRXPOS, trxpos);
    writeRegisterUnlocked(GS_REG_TRXREG, trxreg);
    writeRegisterUnlocked(GS_REG_TRXDIR, trxdir);
    processImageData(data, sizeBytes);
    ++m_nativeImageUploadCount;
}

bool GS::tryProcessNativeImageUploadPacket(const uint8_t *data, uint32_t sizeBytes)
{
    constexpr uint32_t kSetupRegisters = 4u;
    constexpr uint32_t kPackedAdPayloadBytes = kSetupRegisters * 16u;
    constexpr uint64_t kPackedAdDescriptor = 0x0Eull;

    if (!data || sizeBytes < 16u + kPackedAdPayloadBytes + 16u)
        return false;

    const uint64_t setupTagLo = loadLE64(data);
    const uint64_t setupTagHi = loadLE64(data + 8u);
    const uint32_t setupNloop = static_cast<uint32_t>(setupTagLo & 0x7FFFu);
    const uint8_t setupFlg = static_cast<uint8_t>((setupTagLo >> 58u) & 0x3u);
    uint32_t setupNreg = static_cast<uint32_t>((setupTagLo >> 60u) & 0xFu);
    if (setupNreg == 0u)
        setupNreg = 16u;

    if (setupNloop != kSetupRegisters ||
        setupFlg != GIF_FMT_PACKED ||
        setupNreg != 1u ||
        (setupTagHi & 0xFull) != kPackedAdDescriptor)
    {
        return false;
    }

    uint64_t regs[kSetupRegisters] = {};
    uint32_t offset = 16u;
    constexpr uint8_t expectedRegs[kSetupRegisters] = {
        GS_REG_BITBLTBUF,
        GS_REG_TRXPOS,
        GS_REG_TRXREG,
        GS_REG_TRXDIR,
    };

    for (uint32_t i = 0; i < kSetupRegisters; ++i)
    {
        regs[i] = loadLE64(data + offset);
        const uint64_t reg = loadLE64(data + offset + 8u);
        if ((reg & 0xFFu) != expectedRegs[i])
            return false;
        offset += 16u;
    }

    const uint32_t trxdirMode = static_cast<uint32_t>(regs[3] & 0x3ull);
    const uint32_t rrw = static_cast<uint32_t>(regs[2] & 0xFFFull);
    const uint32_t rrh = static_cast<uint32_t>((regs[2] >> 32u) & 0xFFFull);
    if (trxdirMode != 0u || rrw == 0u || rrh == 0u)
        return false;

    if (offset + 16u > sizeBytes)
        return false;

    const uint64_t imageTagLo = loadLE64(data + offset);
    const uint8_t imageFlg = static_cast<uint8_t>((imageTagLo >> 58u) & 0x3u);
    const uint32_t imageNloop = static_cast<uint32_t>(imageTagLo & 0x7FFFu);
    if (imageFlg != GIF_FMT_IMAGE || imageNloop == 0u)
        return false;

    offset += 16u;
    const uint64_t imageBytes64 = static_cast<uint64_t>(imageNloop) * 16ull;
    if (imageBytes64 > 0xFFFFFFFFull)
        return false;
    const uint32_t imageBytes = static_cast<uint32_t>(imageBytes64);
    if (offset + imageBytes != sizeBytes)
        return false;

    uploadImageNativeUnlocked(regs[0], regs[1], regs[2], regs[3], data + offset, imageBytes);
    return true;
}

void GS::writeRegisterPacked(uint8_t regDesc, uint64_t lo, uint64_t hi)
{
    switch (regDesc)
    {
    case 0x00:
        writeRegisterUnlocked(GS_REG_PRIM, lo & 0x7FF);
        break;
    case 0x01:
        m_curR = static_cast<uint8_t>(lo & 0xFF);
        m_curG = static_cast<uint8_t>((lo >> 32) & 0xFF);
        m_curB = static_cast<uint8_t>(hi & 0xFF);
        m_curA = static_cast<uint8_t>((hi >> 32) & 0xFF);
        break;
    case 0x02:
    {
        uint32_t sBits = static_cast<uint32_t>(lo & 0xFFFFFFFF);
        uint32_t tBits = static_cast<uint32_t>((lo >> 32) & 0xFFFFFFFF);
        uint32_t qBits = static_cast<uint32_t>(hi & 0xFFFFFFFF);
        std::memcpy(&m_curS, &sBits, 4);
        std::memcpy(&m_curT, &tBits, 4);
        std::memcpy(&m_curQ, &qBits, 4);
        if (m_curQ == 0.0f)
            m_curQ = 1.0f;
        break;
    }
    case 0x03:
        m_curU = static_cast<uint16_t>(lo & 0x3FFFu);
        m_curV = static_cast<uint16_t>((lo >> 32) & 0x3FFFu);
        break;
    case 0x04:
    {
        uint16_t x = static_cast<uint16_t>(lo & 0xFFFF);
        uint16_t y = static_cast<uint16_t>((lo >> 32) & 0xFFFF);
        uint32_t z = static_cast<uint32_t>((hi >> 4) & 0xFFFFFF);
        uint8_t f = static_cast<uint8_t>((hi >> 36) & 0xFF);
        bool adk = ((hi >> 47) & 1) != 0;
        PS2_IF_AGRESSIVE_LOGS({
            const uint32_t debugIndex = s_debugGsPackedVertexCount.fetch_add(1, std::memory_order_relaxed);
            if (debugIndex < 64u)
            {
                RUNTIME_LOG("[gs:packed-xyzf] idx=" << debugIndex
                                                    << " x=" << x
                                                    << " y=" << y
                                                    << " z=0x" << std::hex << z
                                                    << std::dec
                                                    << " fog=" << static_cast<uint32_t>(f)
                                                    << " kick=" << static_cast<uint32_t>(!adk ? 1u : 0u)
                                                    << " prim=" << static_cast<uint32_t>(m_prim.type)
                                                    << std::endl);
            }
        });
        GSVertex &vtx = m_vtxQueue[m_vtxCount % kMaxVerts];
        vtx.x = static_cast<float>(x) / 16.0f;
        vtx.y = static_cast<float>(y) / 16.0f;
        vtx.z = static_cast<float>(z);
        vtx.r = m_curR;
        vtx.g = m_curG;
        vtx.b = m_curB;
        vtx.a = m_curA;
        vtx.q = m_curQ;
        vtx.s = m_curS;
        vtx.t = m_curT;
        vtx.u = m_curU;
        vtx.v = m_curV;
        vtx.fog = f;
        vertexKick(!adk);
        break;
    }
    case 0x05:
    {
        uint16_t x = static_cast<uint16_t>(lo & 0xFFFF);
        uint16_t y = static_cast<uint16_t>((lo >> 32) & 0xFFFF);
        uint32_t z = static_cast<uint32_t>(hi & 0xFFFFFFFF);
        bool adk = ((hi >> 47) & 1) != 0;
        PS2_IF_AGRESSIVE_LOGS({
            const uint32_t debugIndex = s_debugGsPackedVertexCount.fetch_add(1, std::memory_order_relaxed);
            if (debugIndex < 64u)
            {
                RUNTIME_LOG("[gs:packed-xyz] idx=" << debugIndex
                                                   << " x=" << x
                                                   << " y=" << y
                                                   << " z=0x" << std::hex << z
                                                   << std::dec
                                                   << " kick=" << static_cast<uint32_t>(!adk ? 1u : 0u)
                                                   << " prim=" << static_cast<uint32_t>(m_prim.type)
                                                   << std::endl);
            }
        });
        GSVertex &vtx = m_vtxQueue[m_vtxCount % kMaxVerts];
        vtx.x = static_cast<float>(x) / 16.0f;
        vtx.y = static_cast<float>(y) / 16.0f;
        vtx.z = static_cast<float>(z);
        vtx.r = m_curR;
        vtx.g = m_curG;
        vtx.b = m_curB;
        vtx.a = m_curA;
        vtx.q = m_curQ;
        vtx.s = m_curS;
        vtx.t = m_curT;
        vtx.u = m_curU;
        vtx.v = m_curV;
        vtx.fog = m_curFog;
        vertexKick(!adk);
        break;
    }
    case 0x0A:
        m_curFog = static_cast<uint8_t>((hi >> 36) & 0xFF);
        break;
    case 0x0C:
    {
        PS2_IF_AGRESSIVE_LOGS({
            const uint32_t debugIndex = s_debugGsPackedVertexCount.fetch_add(1, std::memory_order_relaxed);
            if (debugIndex < 64u)
            {
                RUNTIME_LOG("[gs:packed-xyzf3] idx=" << debugIndex
                                                     << " x=" << static_cast<uint32_t>(lo & 0xFFFFu)
                                                     << " y=" << static_cast<uint32_t>((lo >> 32) & 0xFFFFu)
                                                     << " kick=0"
                                                     << " prim=" << static_cast<uint32_t>(m_prim.type)
                                                     << std::endl);
            }
        });
        GSVertex &vtx = m_vtxQueue[m_vtxCount % kMaxVerts];
        vtx.x = static_cast<float>(lo & 0xFFFF) / 16.0f;
        vtx.y = static_cast<float>((lo >> 32) & 0xFFFF) / 16.0f;
        vtx.z = static_cast<float>((hi >> 4) & 0xFFFFFF);
        vtx.r = m_curR;
        vtx.g = m_curG;
        vtx.b = m_curB;
        vtx.a = m_curA;
        vtx.q = m_curQ;
        vtx.s = m_curS;
        vtx.t = m_curT;
        vtx.u = m_curU;
        vtx.v = m_curV;
        vtx.fog = static_cast<uint8_t>((hi >> 36) & 0xFF);
        vertexKick(false);
        break;
    }
    case 0x0D:
    {
        PS2_IF_AGRESSIVE_LOGS({
            const uint32_t debugIndex = s_debugGsPackedVertexCount.fetch_add(1, std::memory_order_relaxed);
            if (debugIndex < 64u)
            {
                RUNTIME_LOG("[gs:packed-xyz3] idx=" << debugIndex
                                                    << " x=" << static_cast<uint32_t>(lo & 0xFFFFu)
                                                    << " y=" << static_cast<uint32_t>((lo >> 32) & 0xFFFFu)
                                                    << " kick=0"
                                                    << " prim=" << static_cast<uint32_t>(m_prim.type)
                                                    << std::endl);
            }
        });
        GSVertex &vtx = m_vtxQueue[m_vtxCount % kMaxVerts];
        vtx.x = static_cast<float>(lo & 0xFFFF) / 16.0f;
        vtx.y = static_cast<float>((lo >> 32) & 0xFFFF) / 16.0f;
        vtx.z = static_cast<float>(hi & 0xFFFFFFFF);
        vtx.r = m_curR;
        vtx.g = m_curG;
        vtx.b = m_curB;
        vtx.a = m_curA;
        vtx.q = m_curQ;
        vtx.s = m_curS;
        vtx.t = m_curT;
        vtx.u = m_curU;
        vtx.v = m_curV;
        vtx.fog = m_curFog;
        vertexKick(false);
        break;
    }
    case 0x0E:
    {
        uint8_t addr = static_cast<uint8_t>(hi & 0xFF);
        writeRegisterUnlocked(addr, lo);
        break;
    }
    case 0x0F:
        break;
    default:
        writeRegisterUnlocked(regDesc, lo);
        break;
    }
}

void GS::writeRegister(uint8_t regAddr, uint64_t value)
{
    std::lock_guard<std::recursive_mutex> lock(m_stateMutex);
    if (!ps2x::gs_dump::g_replayActive.load(std::memory_order_relaxed))
        recordExternalRegisterWrite(regAddr, value);
    writeRegisterUnlocked(regAddr, value);
}

void GS::writeRegisterUnlocked(uint8_t regAddr, uint64_t value)
{
    auto invalidateDrawRun = [&]()
    {
        flushGsRun(this);
        if (t_gsRun.owner == this)
            t_gsRun.stateBuilt = false;
    };
    const bool interestingReg =
        regAddr == GS_REG_PRIM ||
        regAddr == GS_REG_RGBAQ ||
        regAddr == GS_REG_ST ||
        regAddr == GS_REG_UV ||
        regAddr == GS_REG_XYZ2 ||
        regAddr == GS_REG_XYZ3 ||
        regAddr == GS_REG_XYZF2 ||
        regAddr == GS_REG_XYZF3 ||
        regAddr == GS_REG_TEX0_1 ||
        regAddr == GS_REG_TEX0_2 ||
        regAddr == GS_REG_TEX2_1 ||
        regAddr == GS_REG_TEX2_2 ||
        regAddr == GS_REG_TEXCLUT ||
        regAddr == GS_REG_TEXA ||
        regAddr == GS_REG_XYOFFSET_1 ||
        regAddr == GS_REG_XYOFFSET_2 ||
        regAddr == GS_REG_SCISSOR_1 ||
        regAddr == GS_REG_SCISSOR_2 ||
        regAddr == GS_REG_FRAME_1 ||
        regAddr == GS_REG_FRAME_2 ||
        regAddr == GS_REG_ALPHA_1 ||
        regAddr == GS_REG_ALPHA_2 ||
        regAddr == GS_REG_TEST_1 ||
        regAddr == GS_REG_TEST_2 ||
        regAddr == GS_REG_BITBLTBUF ||
        regAddr == GS_REG_TRXPOS ||
        regAddr == GS_REG_TRXREG ||
        regAddr == GS_REG_TRXDIR;

    PS2_IF_AGRESSIVE_LOGS({
        if (interestingReg)
        {
            const uint32_t debugIndex = s_debugGsRegisterCount.fetch_add(1, std::memory_order_relaxed);
            if (debugIndex < 128u)
            {
                RUNTIME_LOG("[gs:reg] idx=" << debugIndex
                                            << " reg=0x" << std::hex << static_cast<uint32_t>(regAddr)
                                            << " value=0x" << value
                                            << std::dec
                                            << std::endl);
            }
        }
    });

    const bool isCopyRelevantReg =
        regAddr == GS_REG_PRIM ||
        regAddr == GS_REG_TEX0_2 ||
        regAddr == GS_REG_TEX1_2 ||
        regAddr == GS_REG_ALPHA_2 ||
        regAddr == GS_REG_TEST_2 ||
        regAddr == GS_REG_PABE ||
        regAddr == GS_REG_FRAME_2 ||
        regAddr == GS_REG_XYOFFSET_2 ||
        regAddr == GS_REG_SCISSOR_2;
    PS2_IF_AGRESSIVE_LOGS({
        if (isCopyRelevantReg &&
            s_debugCopyRegCount.fetch_add(1u, std::memory_order_relaxed) < 64u)
        {
            RUNTIME_LOG("[gs:copy-reg] reg=0x"
                        << std::hex << static_cast<uint32_t>(regAddr)
                        << " value=0x" << value
                        << std::dec
                        << " primCtxt=" << static_cast<uint32_t>(m_prim.ctxt)
                        << " ctx0fbp=" << m_ctx[0].frame.fbp
                        << " ctx1fbp=" << m_ctx[1].frame.fbp
                        << std::endl);
        }
    });

    switch (regAddr)
    {
    case GS_REG_PRIM:
    {
        const auto nextReg = decodePrimRegister(value);
        auto nextEff = m_prmodecont ? nextReg : m_prim;
        nextEff.type = nextReg.type;
        const bool effChanged = nextEff.type != m_prim.type || nextEff.iip != m_prim.iip ||
                                nextEff.tme != m_prim.tme || nextEff.fge != m_prim.fge ||
                                nextEff.abe != m_prim.abe || nextEff.aa1 != m_prim.aa1 ||
                                nextEff.fst != m_prim.fst || nextEff.ctxt != m_prim.ctxt ||
                                nextEff.fix != m_prim.fix;
        if (effChanged)
            invalidateDrawRun();
        m_primRegister = nextReg;
        m_prim = nextEff;
        m_vtxCount = 0;
        m_vtxIndex = 0;
        break;
    }
    case GS_REG_RGBAQ:
    {
        m_curR = static_cast<uint8_t>(value & 0xFF);
        m_curG = static_cast<uint8_t>((value >> 8) & 0xFF);
        m_curB = static_cast<uint8_t>((value >> 16) & 0xFF);
        m_curA = static_cast<uint8_t>((value >> 24) & 0xFF);
        uint32_t qBits = static_cast<uint32_t>((value >> 32) & 0xFFFFFFFF);
        std::memcpy(&m_curQ, &qBits, 4);
        if (m_curQ == 0.0f)
            m_curQ = 1.0f;
        break;
    }
    case GS_REG_ST:
    {
        uint32_t sBits = static_cast<uint32_t>(value & 0xFFFFFFFF);
        uint32_t tBits = static_cast<uint32_t>((value >> 32) & 0xFFFFFFFF);
        std::memcpy(&m_curS, &sBits, 4);
        std::memcpy(&m_curT, &tBits, 4);
        break;
    }
    case GS_REG_UV:
    {
        m_curU = static_cast<uint16_t>(value & 0x3FFFu);
        m_curV = static_cast<uint16_t>((value >> 16) & 0x3FFFu);
        break;
    }
    case GS_REG_XYZF2:
    case GS_REG_XYZF3:
    {
        GSVertex &vtx = m_vtxQueue[m_vtxCount % kMaxVerts];
        vtx.x = static_cast<float>(value & 0xFFFF) / 16.0f;
        vtx.y = static_cast<float>((value >> 16) & 0xFFFF) / 16.0f;
        vtx.z = static_cast<double>((value >> 32) & 0xFFFFFF);
        vtx.fog = static_cast<uint8_t>((value >> 56) & 0xFF);
        vtx.r = m_curR;
        vtx.g = m_curG;
        vtx.b = m_curB;
        vtx.a = m_curA;
        vtx.q = m_curQ;
        vtx.s = m_curS;
        vtx.t = m_curT;
        vtx.u = m_curU;
        vtx.v = m_curV;
        vertexKick(regAddr == GS_REG_XYZF2);
        break;
    }
    case GS_REG_XYZ2:
    case GS_REG_XYZ3:
    {
        GSVertex &vtx = m_vtxQueue[m_vtxCount % kMaxVerts];
        vtx.x = static_cast<float>(value & 0xFFFF) / 16.0f;
        vtx.y = static_cast<float>((value >> 16) & 0xFFFF) / 16.0f;
        vtx.z = static_cast<double>((value >> 32) & 0xFFFFFFFF);
        vtx.r = m_curR;
        vtx.g = m_curG;
        vtx.b = m_curB;
        vtx.a = m_curA;
        vtx.q = m_curQ;
        vtx.s = m_curS;
        vtx.t = m_curT;
        vtx.u = m_curU;
        vtx.v = m_curV;
        vtx.fog = m_curFog;
        vertexKick(regAddr == GS_REG_XYZ2);
        break;
    }
    case GS_REG_TEX0_1:
    case GS_REG_TEX0_2:
    {
        int ci = (regAddr == GS_REG_TEX0_2) ? 1 : 0;
        GSTex0Reg nt{};
        nt.tbp0 = static_cast<uint32_t>(value & 0x3FFF);
        nt.tbw = static_cast<uint8_t>((value >> 14) & 0x3F);
        nt.psm = static_cast<uint8_t>((value >> 20) & 0x3F);
        nt.tw = static_cast<uint8_t>((value >> 26) & 0xF);
        nt.th = static_cast<uint8_t>((value >> 30) & 0xF);
        nt.tcc = static_cast<uint8_t>((value >> 34) & 0x1);
        nt.tfx = static_cast<uint8_t>((value >> 35) & 0x3);
        nt.cbp = static_cast<uint32_t>((value >> 37) & 0x3FFF);
        nt.cpsm = static_cast<uint8_t>((value >> 51) & 0xF);
        nt.csm = static_cast<uint8_t>((value >> 55) & 0x1);
        nt.csa = static_cast<uint8_t>((value >> 56) & 0x1F);
        nt.cld = static_cast<uint8_t>((value >> 61) & 0x7);
        const auto &cur = m_ctx[ci].tex0;
        const bool texChanged = nt.tbp0 != cur.tbp0 || nt.tbw != cur.tbw || nt.psm != cur.psm ||
                                nt.tw != cur.tw || nt.th != cur.th || nt.tcc != cur.tcc ||
                                nt.tfx != cur.tfx || nt.cbp != cur.cbp || nt.cpsm != cur.cpsm ||
                                nt.csm != cur.csm || nt.csa != cur.csa;
        const bool indexedPsm = nt.psm == GS_PSM_T8 || nt.psm == GS_PSM_T8H ||
                                nt.psm == GS_PSM_T4 || nt.psm == GS_PSM_T4HL || nt.psm == GS_PSM_T4HH;
        const bool cldLoads = indexedPsm && nt.cld >= 1u && nt.cld <= 5u;
        if (texChanged || cldLoads)
            invalidateDrawRun();
        m_ctx[ci].tex0 = nt;
        if (cldLoads && m_backend)
            m_backend->LoadClut(nt, m_texclut);
        break;
    }
    case GS_REG_CLAMP_1:
    case GS_REG_CLAMP_2:
    {
        int ci = (regAddr == GS_REG_CLAMP_2) ? 1 : 0;
        if (m_ctx[ci].clamp != value)
        {
            invalidateDrawRun();
            m_ctx[ci].clamp = value;
        }
        break;
    }
    case GS_REG_FOG:
        m_curFog = static_cast<uint8_t>((value >> 56) & 0xFF);
        break;
    case GS_REG_TEX1_1:
    case GS_REG_TEX1_2:
    {
        int ci = (regAddr == GS_REG_TEX1_2) ? 1 : 0;
        if (m_ctx[ci].tex1 != value)
        {
            invalidateDrawRun();
            m_ctx[ci].tex1 = value;
        }
        break;
    }
    case GS_REG_TEX2_1:
    case GS_REG_TEX2_2:
    {
        int ci = (regAddr == GS_REG_TEX2_2) ? 1 : 0;
        auto &t = m_ctx[ci].tex0;
        const uint8_t npsm = static_cast<uint8_t>((value >> 20) & 0x3F);
        const uint32_t ncbp = static_cast<uint32_t>((value >> 37) & 0x3FFF);
        const uint8_t ncpsm = static_cast<uint8_t>((value >> 51) & 0xF);
        const uint8_t ncsm = static_cast<uint8_t>((value >> 55) & 0x1);
        const uint8_t ncsa = static_cast<uint8_t>((value >> 56) & 0x1F);
        const uint8_t ncld = static_cast<uint8_t>((value >> 61) & 0x7);
        const bool texChanged = npsm != t.psm || ncbp != t.cbp || ncpsm != t.cpsm || ncsm != t.csm || ncsa != t.csa;
        const bool indexedPsm = npsm == GS_PSM_T8 || npsm == GS_PSM_T8H ||
                                npsm == GS_PSM_T4 || npsm == GS_PSM_T4HL || npsm == GS_PSM_T4HH;
        const bool cldLoads = indexedPsm && ncld >= 1u && ncld <= 5u;
        if (texChanged || cldLoads)
            invalidateDrawRun();
        t.psm = npsm;
        t.cbp = ncbp;
        t.cpsm = ncpsm;
        t.csm = ncsm;
        t.csa = ncsa;
        t.cld = ncld;
        if (cldLoads && m_backend)
            m_backend->LoadClut(t, m_texclut);
        break;
    }
    case GS_REG_XYOFFSET_1:
    case GS_REG_XYOFFSET_2:
    {
        int ci = (regAddr == GS_REG_XYOFFSET_2) ? 1 : 0;
        const uint16_t nofx = static_cast<uint16_t>(value & 0xFFFF);
        const uint16_t nofy = static_cast<uint16_t>((value >> 32) & 0xFFFF);
        if (m_ctx[ci].xyoffset.ofx != nofx || m_ctx[ci].xyoffset.ofy != nofy)
        {
            invalidateDrawRun();
            m_ctx[ci].xyoffset.ofx = nofx;
            m_ctx[ci].xyoffset.ofy = nofy;
        }
        break;
    }
    case GS_REG_PRMODECONT:
    {
        invalidateDrawRun();
        m_prmodecont = (value & 1) != 0;
        const GSPrimType type = m_primRegister.type;
        m_prim = m_prmodecont ? m_primRegister : m_prmodeRegister;
        m_prim.type = type;
        break;
    }
    case GS_REG_PRMODE:
    {
        invalidateDrawRun();
        m_prmodeRegister = decodePrimRegister(value);
        if (!m_prmodecont)
        {
            const GSPrimType type = m_primRegister.type;
            m_prim = m_prmodeRegister;
            m_prim.type = type;
        }
        break;
    }
    case GS_REG_TEXCLUT:
    {
        const uint8_t ncbw = static_cast<uint8_t>(value & 0x3Fu);
        const uint8_t ncou = static_cast<uint8_t>((value >> 6) & 0x3Fu);
        const uint16_t ncov = static_cast<uint16_t>((value >> 12) & 0x3FFu);
        if (m_texclut.cbw != ncbw || m_texclut.cou != ncou || m_texclut.cov != ncov)
        {
            invalidateDrawRun();
            m_texclut.cbw = ncbw;
            m_texclut.cou = ncou;
            m_texclut.cov = ncov;
        }
        break;
    }
    case GS_REG_SCISSOR_1:
    case GS_REG_SCISSOR_2:
    {
        int ci = (regAddr == GS_REG_SCISSOR_2) ? 1 : 0;
        const uint16_t nx0 = static_cast<uint16_t>(value & 0x7FF);
        const uint16_t nx1 = static_cast<uint16_t>((value >> 16) & 0x7FF);
        const uint16_t ny0 = static_cast<uint16_t>((value >> 32) & 0x7FF);
        const uint16_t ny1 = static_cast<uint16_t>((value >> 48) & 0x7FF);
        auto &sc = m_ctx[ci].scissor;
        if (sc.x0 != nx0 || sc.x1 != nx1 || sc.y0 != ny0 || sc.y1 != ny1)
        {
            invalidateDrawRun();
            sc.x0 = nx0;
            sc.x1 = nx1;
            sc.y0 = ny0;
            sc.y1 = ny1;
        }
        break;
    }
    case GS_REG_ALPHA_1:
    case GS_REG_ALPHA_2:
    {
        int ci = (regAddr == GS_REG_ALPHA_2) ? 1 : 0;
        if (m_ctx[ci].alpha != value)
        {
            invalidateDrawRun();
            m_ctx[ci].alpha = value;
        }
        break;
    }
    case GS_REG_TEST_1:
    case GS_REG_TEST_2:
    {
        int ci = (regAddr == GS_REG_TEST_2) ? 1 : 0;
        if (m_ctx[ci].test != value)
        {
            invalidateDrawRun();
            m_ctx[ci].test = value;
        }
        break;
    }
    case GS_REG_FRAME_1:
    case GS_REG_FRAME_2:
    {
        int ci = (regAddr == GS_REG_FRAME_2) ? 1 : 0;
        const uint32_t nfbp = static_cast<uint32_t>(value & 0x1FF);
        const uint32_t nfbw = static_cast<uint32_t>((value >> 16) & 0x3F);
        const uint8_t npsm = static_cast<uint8_t>((value >> 24) & 0x3F);
        const uint32_t nfbmsk = static_cast<uint32_t>((value >> 32) & 0xFFFFFFFF);
        auto &fr = m_ctx[ci].frame;
        if (fr.fbp != nfbp || fr.fbw != nfbw || fr.psm != npsm || fr.fbmsk != nfbmsk)
        {
            invalidateDrawRun();
            fr.fbp = nfbp;
            fr.fbw = nfbw;
            fr.psm = npsm;
            fr.fbmsk = nfbmsk;
        }
        break;
    }
    case GS_REG_ZBUF_1:
    case GS_REG_ZBUF_2:
    {
        int ci = (regAddr == GS_REG_ZBUF_2) ? 1 : 0;
        const uint32_t nzbp = static_cast<uint32_t>(value & 0x1FF);
        const uint8_t npsm = static_cast<uint8_t>(((value >> 24) & 0xF) | 0x30);
        const bool nzmask = ((value >> 32) & 1u) != 0u;
        auto &zb = m_ctx[ci].zbuf;
        if (zb.zbp != nzbp || zb.psm != npsm || zb.zmask != nzmask)
        {
            invalidateDrawRun();
            zb.zbp = nzbp;
            zb.psm = npsm;
            zb.zmask = nzmask;
        }
        break;
    }
    case GS_REG_FBA_1:
    case GS_REG_FBA_2:
    {
        int ci = (regAddr == GS_REG_FBA_2) ? 1 : 0;
        if (m_ctx[ci].fba != value)
        {
            invalidateDrawRun();
            m_ctx[ci].fba = value;
        }
        break;
    }
    case GS_REG_BITBLTBUF:
    {
        invalidateDrawRun();
        m_bitbltbuf.sbp = static_cast<uint32_t>(value & 0x3FFF);
        m_bitbltbuf.sbw = static_cast<uint8_t>((value >> 16) & 0x3F);
        m_bitbltbuf.spsm = static_cast<uint8_t>((value >> 24) & 0x3F);
        m_bitbltbuf.dbp = static_cast<uint32_t>((value >> 32) & 0x3FFF);
        m_bitbltbuf.dbw = static_cast<uint8_t>((value >> 48) & 0x3F);
        m_bitbltbuf.dpsm = static_cast<uint8_t>((value >> 56) & 0x3F);
        break;
    }
    case GS_REG_TRXPOS:
    {
        invalidateDrawRun();
        m_trxpos.ssax = static_cast<uint16_t>(value & 0x7FF);
        m_trxpos.ssay = static_cast<uint16_t>((value >> 16) & 0x7FF);
        m_trxpos.dsax = static_cast<uint16_t>((value >> 32) & 0x7FF);
        m_trxpos.dsay = static_cast<uint16_t>((value >> 48) & 0x7FF);
        m_trxpos.dir = static_cast<uint8_t>((value >> 59) & 0x3);
        break;
    }
    case GS_REG_TRXREG:
    {
        invalidateDrawRun();
        m_trxreg.rrw = static_cast<uint16_t>(value & 0xFFF);
        m_trxreg.rrh = static_cast<uint16_t>((value >> 32) & 0xFFF);
        break;
    }
    case GS_REG_TRXDIR:
    {
        invalidateDrawRun();
        m_trxdir = static_cast<uint32_t>(value & 0x3);

        if (m_backend)
        {
            GSTransferCommand command{};
            command.bitbltbuf = m_bitbltbuf;
            command.trxpos = m_trxpos;
            command.trxreg = m_trxreg;
            command.direction = m_trxdir;
            m_backend->BeginTransfer(command);
        }
        recordTransferDebugEventUnlocked();
        break;
    }
    case GS_REG_HWREG:
    {
        invalidateDrawRun();
        uint8_t buf[8];
        std::memcpy(buf, &value, 8);
        processImageData(buf, 8);
        break;
    }
    case GS_REG_PABE:
    {
        const bool npabe = (value & 1u) != 0u;
        if (m_pabe != npabe)
        {
            invalidateDrawRun();
            m_pabe = npabe;
        }
        break;
    }
    case GS_REG_FOGCOL:
    {
        const uint8_t nr = static_cast<uint8_t>(value & 0xFFu);
        const uint8_t ng = static_cast<uint8_t>((value >> 8) & 0xFFu);
        const uint8_t nb = static_cast<uint8_t>((value >> 16) & 0xFFu);
        if (m_fogR != nr || m_fogG != ng || m_fogB != nb)
        {
            invalidateDrawRun();
            m_fogR = nr;
            m_fogG = ng;
            m_fogB = nb;
        }
        break;
    }
    case GS_REG_TEXFLUSH:
    {
        const bool threadedHw = (t_gsRun.owner == this) ? (t_gsRun.backend != nullptr)
                                                          : (dynamic_cast<ThreadedGsBackend *>(m_backend.get()) != nullptr);
        if (!threadedHw && m_backend)
        {
            invalidateDrawRun();
            m_backend->TextureFlush();
        }
        break;
    }
    case GS_REG_SCANMSK:
        if (m_scanmsk != value)
        {
            invalidateDrawRun();
            m_scanmsk = value;
        }
        break;
    case GS_REG_DIMX:
        if (m_dimx != value)
        {
            invalidateDrawRun();
            m_dimx = value;
        }
        break;
    case GS_REG_DTHE:
        if (m_dthe != value)
        {
            invalidateDrawRun();
            m_dthe = value;
        }
        break;
    case GS_REG_COLCLAMP:
        if (m_colclamp != value)
        {
            invalidateDrawRun();
            m_colclamp = value;
        }
        break;
    case GS_REG_MIPTBP1_1:
    case GS_REG_MIPTBP1_2:
    {
        invalidateDrawRun();
        const int ci = (regAddr == GS_REG_MIPTBP1_2) ? 1 : 0;
        m_ctx[ci].miptbp1 = value;
        break;
    }
    case GS_REG_MIPTBP2_1:
    case GS_REG_MIPTBP2_2:
    {
        const int ci = (regAddr == GS_REG_MIPTBP2_2) ? 1 : 0;
        if (m_ctx[ci].miptbp2 != value)
        {
            invalidateDrawRun();
            m_ctx[ci].miptbp2 = value;
        }
        break;
    }
    case GS_REG_TEXA:
    {
        const uint8_t nta0 = static_cast<uint8_t>(value & 0xFFu);
        const bool naem = ((value >> 15) & 0x1u) != 0u;
        const uint8_t nta1 = static_cast<uint8_t>((value >> 32) & 0xFFu);
        if (m_texa.ta0 != nta0 || m_texa.aem != naem || m_texa.ta1 != nta1)
        {
            invalidateDrawRun();
            m_texa.ta0 = nta0;
            m_texa.aem = naem;
            m_texa.ta1 = nta1;
        }
        PS2_IF_AGRESSIVE_LOGS({
            const uint32_t texaIndex = s_debugTexaWriteCount.fetch_add(1u, std::memory_order_relaxed);
            if (texaIndex < 24u)
            {
                RUNTIME_LOG("[gs:texa] idx=" << texaIndex
                                             << " value=0x" << std::hex << value
                                             << " ta0=0x" << ((value >> 0) & 0xFFu)
                                             << " aem=" << ((value >> 15) & 0x1u)
                                             << " ta1=0x" << ((value >> 32) & 0xFFu)
                                             << std::dec
                                             << std::endl);
            }
        });
        break;
    }
    case GS_REG_SIGNAL:
    {
        invalidateDrawRun();
        if (m_privRegs)
        {
            uint32_t id = static_cast<uint32_t>(value & 0xFFFFFFFF);
            uint32_t mask = static_cast<uint32_t>(value >> 32);
            uint32_t lo = static_cast<uint32_t>(m_privRegs->siglblid & 0xFFFFFFFF);
            lo = (lo & ~mask) | (id & mask);
            m_privRegs->siglblid = (m_privRegs->siglblid & 0xFFFFFFFF00000000ULL) | lo;
            m_privRegs->csr.fetch_or(0x1);
        }
        break;
    }
    case GS_REG_FINISH:
    {
        invalidateDrawRun();
        if (m_backend)
        {
            m_backend->Flush();
            m_backend->Sync(GSSyncReason::Finish);
        }
        if (m_privRegs)
            m_privRegs->csr.fetch_or(0x2);
        break;
    }
    case GS_REG_LABEL:
    {
        invalidateDrawRun();
        if (m_privRegs)
        {
            uint32_t id = static_cast<uint32_t>(value & 0xFFFFFFFF);
            uint32_t mask = static_cast<uint32_t>(value >> 32);
            uint32_t hi = static_cast<uint32_t>(m_privRegs->siglblid >> 32);
            hi = (hi & ~mask) | (id & mask);
            m_privRegs->siglblid = (static_cast<uint64_t>(hi) << 32) | (m_privRegs->siglblid & 0xFFFFFFFF);
        }
        break;
    }
    case 0x59:
        if (m_privRegs)
            m_privRegs->dispfb1 = value;
        break;
    case 0x5a:
        if (m_privRegs)
            m_privRegs->display1 = value;
        break;
    case 0x5b:
        if (m_privRegs)
            m_privRegs->dispfb2 = value;
        break;
    case 0x5c:
        if (m_privRegs)
            m_privRegs->display2 = value;
        break;
    case 0x5f:
        if (m_privRegs)
            m_privRegs->bgcolor = value;
        break;
    default:
        break;
    }

    recordRegisterDebugEventUnlocked(regAddr, value);
}

void GS::vertexKick(bool drawing)
{
    ++m_vtxCount;
    ++m_vtxIndex;

    PS2_IF_AGRESSIVE_LOGS({
        const uint32_t debugIndex = s_debugGsVertexKickCount.fetch_add(1, std::memory_order_relaxed);
        if (debugIndex < 96u)
        {
            RUNTIME_LOG("[gs:kick] idx=" << debugIndex
                                         << " drawing=" << static_cast<uint32_t>(drawing ? 1u : 0u)
                                         << " prim=" << static_cast<uint32_t>(m_prim.type)
                                         << " vtxCount=" << m_vtxCount
                                         << std::endl);
        }
    });

    int needed = 0;
    switch (m_prim.type)
    {
    case GS_PRIM_POINT:
        needed = 1;
        break;
    case GS_PRIM_LINE:
        needed = 2;
        break;
    case GS_PRIM_LINESTRIP:
        needed = 2;
        break;
    case GS_PRIM_TRIANGLE:
        needed = 3;
        break;
    case GS_PRIM_TRISTRIP:
        needed = 3;
        break;
    case GS_PRIM_TRIFAN:
        needed = 3;
        break;
    case GS_PRIM_SPRITE:
        needed = 2;
        break;
    default:
        return;
    }

    if (m_vtxCount < needed)
        return;

    if (drawing && m_backend)
    {
        if (ps2x::gs_dump::g_replayActive.load(std::memory_order_relaxed) &&
            (m_prim.type == GS_PRIM_TRIANGLE ||
             m_prim.type == GS_PRIM_TRISTRIP ||
             m_prim.type == GS_PRIM_TRIFAN) &&
            (!m_prim.fst || m_prim.fge || std::fabs(m_curQ - 1.0f) > 1e-4f))
        {
            basara::settings::note3dMatrixCall();
        }
        if (t_gsRun.owner != this)
        {
            flushGsRun(t_gsRun.owner);
            t_gsRun.owner = this;
            t_gsRun.backend = dynamic_cast<ThreadedGsBackend *>(m_backend.get());
            t_gsRun.stateBuilt = false;
            t_gsRun.primCount = 0u;
            t_gsRun.vertCount = 0u;
        }
        if (t_gsRun.backend)
        {
            if (!t_gsRun.stateBuilt)
            {
                t_gsRun.state.context = m_ctx[m_prim.ctxt ? 1 : 0];
                t_gsRun.state.prim = m_prim;
                t_gsRun.state.texa = m_texa;
                t_gsRun.state.texclut = m_texclut;
                t_gsRun.state.pabe = m_pabe;
                t_gsRun.state.scanmsk = m_scanmsk;
                t_gsRun.state.dimx = m_dimx;
                t_gsRun.state.dthe = m_dthe;
                t_gsRun.state.colclamp = m_colclamp;
                t_gsRun.state.fogR = m_fogR;
                t_gsRun.state.fogG = m_fogG;
                t_gsRun.state.fogB = m_fogB;
                t_gsRun.state.textureWidth = static_cast<uint16_t>(1u << std::min<uint32_t>(t_gsRun.state.context.tex0.tw, 10u));
                t_gsRun.state.textureHeight = static_cast<uint16_t>(1u << std::min<uint32_t>(t_gsRun.state.context.tex0.th, 10u));
                const uint64_t tex1 = t_gsRun.state.context.tex1;
                const uint8_t mmag = static_cast<uint8_t>((tex1 >> 5u) & 0x1u);
                const uint8_t mmin = static_cast<uint8_t>((tex1 >> 6u) & 0x7u);
                t_gsRun.state.linearFilter = mmag != 0u || mmin == 1u || (mmin & 0x4u) != 0u;
                t_gsRun.stateBuilt = true;
            }
            if (m_hasPreferredDisplaySource && t_gsRun.state.context.frame.fbp == m_preferredDisplayDestFbp)
                m_hasPreferredDisplaySource = false;
            const int vc = std::min(needed, 3);
            if (m_prim.type == GS_PRIM_SPRITE && vc >= 2)
            {
                GSPrimitiveBatch spriteBatch{};
                spriteBatch.vertexCount = static_cast<uint8_t>(vc);
                for (int i = 0; i < vc; ++i)
                    spriteBatch.vertices[static_cast<size_t>(i)] = m_vtxQueue[i];
                spriteBatch.state = t_gsRun.state;
                updatePreferredDisplaySourceForDraw(spriteBatch);
            }
            const uint32_t vcU = static_cast<uint32_t>(vc);
            for (uint32_t i = 0u; i < vcU; ++i)
                t_gsRun.verts[t_gsRun.vertCount + i] = m_vtxQueue[i];
            t_gsRun.vertCount += vcU;
            t_gsRun.counts[t_gsRun.primCount++] = static_cast<uint8_t>(vcU);
            if (t_gsRun.primCount == GsRunStaging::kMaxPrims)
                flushGsRun(this);
            recordDrawDebugEventUnlocked(needed);
        }
        else
        {
            GSPrimitiveBatch batch = buildDrawBatch(needed);
            updatePreferredDisplaySourceForDraw(batch);
            m_backend->Submit(batch);
            recordDrawDebugEventUnlocked(needed);
        }
    }

    switch (m_prim.type)
    {
    case GS_PRIM_LINE:
    case GS_PRIM_TRIANGLE:
    case GS_PRIM_SPRITE:
    case GS_PRIM_POINT:
        m_vtxCount = 0;
        break;
    case GS_PRIM_LINESTRIP:
        m_vtxQueue[0] = m_vtxQueue[1];
        m_vtxCount = 1;
        break;
    case GS_PRIM_TRISTRIP:
        m_vtxQueue[0] = m_vtxQueue[1];
        m_vtxQueue[1] = m_vtxQueue[2];
        m_vtxCount = 2;
        break;
    case GS_PRIM_TRIFAN:
        m_vtxQueue[1] = m_vtxQueue[2];
        m_vtxCount = 2;
        break;
    default:
        m_vtxCount = 0;
        break;
    }
}

void GS::processImageData(const uint8_t *data, uint32_t sizeBytes)
{
    if (m_backend)
    {
        flushGsRun(this);
        m_backend->UploadImage(data, sizeBytes);
    }
}


bool GS::clearFramebufferContext(uint32_t contextIndex, uint32_t rgba)
{
    std::lock_guard<std::recursive_mutex> lock(m_stateMutex);
    flushGsRun(this);
    return m_backend && m_backend->ClearFramebuffer(m_ctx[(contextIndex != 0u) ? 1 : 0], rgba);
}

bool GS::clearActiveFramebuffer(uint32_t rgba)
{
    std::lock_guard<std::recursive_mutex> lock(m_stateMutex);
    flushGsRun(this);
    return m_backend && m_backend->ClearFramebuffer(activeContext(), rgba);
}

uint32_t GS::consumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes)
{
    std::lock_guard<std::recursive_mutex> lock(m_stateMutex);
    flushGsRun(this);
    return m_backend ? m_backend->ConsumeLocalToHostBytes(dst, maxBytes) : 0u;
}

void GS::setRasterBackend(std::unique_ptr<GSRasterBackend> backend)
{
    if (!backend)
        backend = std::make_unique<GSCpuBackend>();

    std::lock_guard<std::recursive_mutex> lock(m_stateMutex);
    if (t_gsRun.owner == this)
    {
        flushGsRun(this);
        t_gsRun.owner = nullptr;
        t_gsRun.backend = nullptr;
        t_gsRun.stateBuilt = false;
    }
    std::lock_guard<std::mutex> backendLock(m_backendLifetimeMutex);
    if (m_backend)
    {
        m_backend->Flush();
        m_backend->Sync(GSSyncReason::Reset);

        // The external 4 MiB GS allocation is the backend hand-off format.
        // This keeps hot backend replacement deterministic even when a future
        // GPU backend keeps a private/mirrored local-memory representation.
        if (m_localMemoryStorage && m_localMemorySize != 0u)
        {
            std::vector<uint8_t> localMemory;
            m_backend->SnapshotVram(localMemory);
            const size_t bytes = std::min<size_t>(localMemory.size(), m_localMemorySize);
            if (bytes != 0u)
                std::memcpy(m_localMemoryStorage, localMemory.data(), bytes);
        }
    }

    m_backend = std::move(backend);
    m_backend->Initialize(m_localMemoryStorage, m_localMemorySize);
}

uint32_t GS::ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const
{
    std::lock_guard<std::recursive_mutex> lock(m_stateMutex);
    flushGsRun(this);
    return m_backend ? m_backend->ReadVram(psm, base, bw, x, y) : 0u;
}

void GS::WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value)
{
    std::lock_guard<std::recursive_mutex> lock(m_stateMutex);
    flushGsRun(this);
    if (m_backend)
        m_backend->WriteVram(psm, base, bw, x, y, value);
}

GSPrimitiveBatch GS::buildDrawBatch(int vertexCount) const
{
    GSPrimitiveBatch batch{};
    batch.vertexCount = static_cast<uint8_t>(std::min(vertexCount, 3));
    for (int i = 0; i < batch.vertexCount; ++i)
        batch.vertices[static_cast<size_t>(i)] = m_vtxQueue[i];
    batch.state.context = m_ctx[m_prim.ctxt ? 1 : 0];
    batch.state.prim = m_prim;
    batch.state.texa = m_texa;
    batch.state.texclut = m_texclut;
    batch.state.pabe = m_pabe;
    batch.state.scanmsk = m_scanmsk;
    batch.state.dimx = m_dimx;
    batch.state.dthe = m_dthe;
    batch.state.colclamp = m_colclamp;
    batch.state.fogR = m_fogR;
    batch.state.fogG = m_fogG;
    batch.state.fogB = m_fogB;
    batch.state.textureWidth = static_cast<uint16_t>(1u << std::min<uint32_t>(batch.state.context.tex0.tw, 10u));
    batch.state.textureHeight = static_cast<uint16_t>(1u << std::min<uint32_t>(batch.state.context.tex0.th, 10u));
    const uint64_t tex1 = batch.state.context.tex1;
    const uint8_t mmag = static_cast<uint8_t>((tex1 >> 5u) & 0x1u);
    const uint8_t mmin = static_cast<uint8_t>((tex1 >> 6u) & 0x7u);
    batch.state.linearFilter = mmag != 0u || mmin == 1u || (mmin & 0x4u) != 0u;
    return batch;
}

void GS::updatePreferredDisplaySourceForDraw(const GSPrimitiveBatch &batch)
{
    const GSDrawState &state = batch.state;
    const GSContext &ctx = state.context;
    if (m_hasPreferredDisplaySource && ctx.frame.fbp == m_preferredDisplayDestFbp)
        m_hasPreferredDisplaySource = false;
    if (state.prim.type != GS_PRIM_SPRITE || batch.vertexCount < 2u)
        return;

    const GSVertex &v0 = batch.vertices[0];
    const GSVertex &v1 = batch.vertices[1];
    int x0 = static_cast<int>(v0.x) - (ctx.xyoffset.ofx >> 4);
    int y0 = static_cast<int>(v0.y) - (ctx.xyoffset.ofy >> 4);
    int x1 = static_cast<int>(v1.x) - (ctx.xyoffset.ofx >> 4);
    int y1 = static_cast<int>(v1.y) - (ctx.xyoffset.ofy >> 4);
    if (x0 > x1) std::swap(x0, x1);
    if (y0 > y1) std::swap(y0, y1);
    const int xEnd = x0 + std::max(1, x1 - x0) - 1;
    const int yEnd = y0 + std::max(1, y1 - y0) - 1;
    const uint8_t alphaMode = static_cast<uint8_t>(ctx.alpha & 0xFFu);
    const uint8_t alphaFix = static_cast<uint8_t>((ctx.alpha >> 32u) & 0xFFu);
    const bool displayCopy = state.prim.tme && state.prim.abe && state.prim.fst && state.prim.ctxt &&
                             ctx.frame.fbp != ctx.tex0.tbp0 && alphaMode == 0x64u &&
                             (alphaFix == 0x60u || alphaFix == 0x80u) &&
                             x0 <= 0 && y0 <= 0 && xEnd >= 639 && yEnd >= 447;
    if (displayCopy)
    {
        m_preferredDisplaySourceFrame = {ctx.tex0.tbp0, ctx.tex0.tbw, ctx.tex0.psm, 0u};
        m_preferredDisplayDestFbp = ctx.frame.fbp;
        m_hasPreferredDisplaySource = true;
    }
}

#include "gpu/gs_hw_backend.cpp"
