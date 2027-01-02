#include "runtime/ps2_vu1_native.h"
#include "runtime/ps2_vu_fpbatch.h"
#include "ps2_runtime.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <chrono>
#include <filesystem>
#include <mutex>
#include <unordered_set>

#if defined(_MSC_VER)
#pragma float_control(precise, on, push)
#else
static inline unsigned char ps2VuBitScanForward(unsigned long *index, unsigned long mask) noexcept
{
    if (mask == 0ul)
        return 0;
    *index = static_cast<unsigned long>(__builtin_ctzl(mask));
    return 1;
}
#ifndef _BitScanForward
#define _BitScanForward ps2VuBitScanForward
#endif
#endif

namespace
{
    struct NativeEntry
    {
        VU1NativeFn fn = nullptr;
        uint32_t pairs = 0;
        const VU1TailDesc *tail = nullptr;
        bool readsEntryFlags = false;
        std::vector<uint8_t> cyc;
        const VU1NativeLanes *lanes = nullptr;
    };

    std::unordered_map<uint64_t, NativeEntry> &nativeRegistry()
    {
        static std::unordered_map<uint64_t, NativeEntry> reg;
        return reg;
    }

    inline bool isBranchOp(uint32_t op)
    {
        switch (op)
        {
        case 0x20:
        case 0x21:
        case 0x24:
        case 0x25:
        case 0x28:
        case 0x29:
        case 0x2C:
        case 0x2D:
        case 0x2E:
        case 0x2F:
            return true;
        default:
            return false;
        }
    }

    inline bool isBranchPair(uint32_t lower, uint32_t upper)
    {
        return !(upper >> 31) && isBranchOp(lower >> 25);
    }

    // Match tools/vu1/vu1n_gen.py & ps2_vu1_x64.inl::translate() block boundaries (1..64 pairs).
    uint32_t nativeExtent(const uint8_t *code, uint32_t codeSize, uint32_t pc, uint32_t *wordsOut)
    {
        uint32_t count = 0;
        const uint32_t pcMask = codeSize ? ((codeSize - 1u) & ~7u) : 0x3FF8u;
        uint32_t cur = pc & pcMask;
        while (count < 64u && cur + 8u <= codeSize)
        {
            uint32_t lower = 0, upper = 0;
            std::memcpy(&lower, code + cur, 4u);
            std::memcpy(&upper, code + cur + 4u, 4u);
            if (isBranchPair(lower, upper))
            {
                if (count >= 63u || cur + 16u > codeSize)
                    break;
                wordsOut[count * 2u] = lower;
                wordsOut[count * 2u + 1u] = upper;
                ++count;
                cur += 8u;
                std::memcpy(&wordsOut[count * 2u], code + cur, 4u);
                std::memcpy(&wordsOut[count * 2u + 1u], code + cur + 4u, 4u);
                ++count;
                break;
            }
            wordsOut[count * 2u] = lower;
            wordsOut[count * 2u + 1u] = upper;
            ++count;
            cur += 8u;
            if ((upper >> 30) & 1u) // E-bit + delay slot
            {
                if (count >= 64u || cur + 8u > codeSize)
                    return 0u;
                std::memcpy(&wordsOut[count * 2u], code + cur, 4u);
                std::memcpy(&wordsOut[count * 2u + 1u], code + cur + 4u, 4u);
                ++count;
                break;
            }
        }
        return count;
    }

    template <typename NS>
    bool vu1nMemoTry(const NS &ns, const typename NS::Slot &sl, uint64_t start, const uint8_t *&cyc, uint32_t &cycId)
    {
        if (!sl.memoable || !sl.memoCyc || ns.histCount == 0u)
            return false;
        const typename NS::Hist *pred = &ns.hist[(ns.histNext + NS::kHist - 1u) % NS::kHist];
        if (pred->end != start || pred->end - pred->start < ns.maxLat || ns.arraysReadyBy > start)
            return false;
        if (sl.memoPred != pred->bt || sl.memoPredId != pred->cycId)
            return false;
        cyc = sl.memoCyc;
        cycId = sl.memoId;
        return true;
    }
}

void VU1NativeAccess::initBlockTiming(VU1Interpreter &vu, VU1Interpreter::NativeState::BlockTiming &bt,
                                      const uint8_t *code, uint32_t pc, uint32_t count, std::vector<uint8_t> &idleOut,
                                      uint32_t codeSize)
{
    bt.dec.resize(count);
    bt.scalarPairs.clear();
    bt.scalarRead = 0u;
    idleOut.resize(count);

    uint64_t vfReady[32][4]{};
    uint64_t viReady[16]{};
    uint64_t accReady[4]{};
    uint64_t fdivReady = 0u;
    uint64_t efuReady[2]{};
    uint64_t efuResourceReady = 0u;
    uint64_t cyc = 0u;

    const uint32_t pcMask = codeSize ? ((codeSize - 1u) & ~7u) : 0x3FF8u;
    for (uint32_t i = 0; i < count; ++i)
    {
        const uint32_t pairPc = (pc + i * 8u) & pcMask;
        const auto &d = (bt.dec[i] = vu.decodeInstructionPair(code, pairPc));
        if (d.lowerUsage.pipeline == VU1Interpreter::PipelineFdiv ||
            d.lowerUsage.pipeline == VU1Interpreter::PipelineEfu)
        {
            bt.scalarPairs.push_back(static_cast<uint8_t>(i));
        }
        if (d.lowerUsage.waitQ || d.lowerUsage.waitP ||
            d.lowerUsage.pipeline == VU1Interpreter::PipelineFdiv ||
            d.lowerUsage.pipeline == VU1Interpreter::PipelineEfu)
        {
            bt.scalarRead = 1u;
        }

        uint64_t ready = cyc;
        auto checkRead = [&](const VU1Interpreter::InstructionUsage &u)
        {
            for (uint32_t k = 0; k < u.vfReadCount; ++k)
            {
                const auto &a = u.vfRead[k];
                for (uint32_t c = 0; c < 4u; ++c)
                    if (a.lanes & (8u >> c))
                        ready = std::max(ready, vfReady[a.reg][c]);
            }
        };
        checkRead(d.upperUsage);
        checkRead(d.lowerUsage);

        uint32_t viMask = d.lowerUsage.viRead & 0xFFFEu;
        while (viMask)
        {
            unsigned long r = 0;
            _BitScanForward(&r, viMask);
            viMask &= viMask - 1u;
            ready = std::max(ready, viReady[r]);
        }
        for (uint32_t c = 0; c < 4u; ++c)
        {
            if (d.upperUsage.accRead & (8u >> c))
                ready = std::max(ready, accReady[c]);
        }
        if (d.lowerUsage.pipeline == VU1Interpreter::PipelineFdiv || d.lowerUsage.waitQ)
            ready = std::max(ready, fdivReady);
        if (d.lowerUsage.pipeline == VU1Interpreter::PipelineEfu)
            ready = std::max(ready, efuResourceReady);
        if (d.lowerUsage.waitP)
        {
            ready = std::max(ready, efuReady[0]);
            ready = std::max(ready, efuReady[1]);
        }

        cyc = ready;
        idleOut[i] = static_cast<uint8_t>(std::min<uint64_t>(cyc, 250u));

        const auto applyWrite = [&](const VU1Interpreter::VfAccess &w, uint32_t lat)
        {
            if (w.reg == 0u || w.lanes == 0u)
                return;
            for (uint32_t c = 0; c < 4u; ++c)
                if (w.lanes & (8u >> c))
                    vfReady[w.reg][c] = cyc + lat;
        };
        if (d.lowerUsage.vfWrite.reg != 0u && d.suppressedLowerVf != d.lowerUsage.vfWrite.reg)
            applyWrite(d.lowerUsage.vfWrite, d.lowerUsage.vfLatency ? d.lowerUsage.vfLatency : d.lowerUsage.latency);
        applyWrite(d.upperUsage.vfWrite, d.upperUsage.vfLatency ? d.upperUsage.vfLatency : d.upperUsage.latency);

        uint32_t viW = d.lowerUsage.viWrite & 0xFFFEu;
        if (viW)
        {
            unsigned long r = 0;
            _BitScanForward(&r, viW);
            viReady[r] = cyc + (d.lowerUsage.viLatency ? d.lowerUsage.viLatency : d.lowerUsage.latency);
        }
        for (uint32_t c = 0; c < 4u; ++c)
            if (d.upperUsage.accWrite & (8u >> c))
                accReady[c] = cyc + VU1Interpreter::kAccForwardLatency;

        if (d.lowerUsage.pipeline == VU1Interpreter::PipelineFdiv)
            fdivReady = cyc + d.lowerUsage.latency;
        else if (d.lowerUsage.pipeline == VU1Interpreter::PipelineEfu)
        {
            const uint32_t lat = d.lowerUsage.latency;
            efuResourceReady = cyc + (lat > 0u ? lat - 1u : 0u);
            if (efuReady[0] <= cyc)
                efuReady[0] = cyc + lat;
            else
                efuReady[1] = cyc + lat;
        }
        ++cyc;
    }
}

#include "ps2_vu1_x64.inl"

void vu1nRegisterBlock(uint64_t key, VU1NativeFn fn, uint32_t pairs, const VU1TailDesc *tail, const VU1NativeLanes *lanes)
{
    NativeEntry &e = nativeRegistry().try_emplace(key).first->second;
    e.fn = fn;
    e.pairs = pairs & 0xFFFFu;
    e.tail = tail;
    e.readsEntryFlags = (pairs & 0x10000u) != 0u;
    e.lanes = lanes;
}

void vu1nRegisterBlock(uint64_t key, VU1NativeFn fn, uint32_t pairs, const VU1TailDesc *tail)
{
    vu1nRegisterBlock(key, fn, pairs, tail, nullptr);
}

uint32_t VU1NativeAccess::macAt(VU1NativeCtx &n, uint8_t cycOff)
{
    VU1FlagRing &ring = *n.macRing;
    const uint64_t readCycle = n.start + cycOff;
    for (uint32_t step = 0; step < 4u; ++step)
    {
        const uint32_t slot = (ring.next + 3u - step) & 3u;
        const uint64_t iss = ring.issue[slot];
        if (iss == ~0ull)
            continue;
        if (iss + VU1Interpreter::kFmacLatency <= readCycle)
        {
            if (ring.mask[slot] != 0u)
            {
                ring.value[slot] = vu1n::macValRt(ring.raw[slot], ring.mask[slot]);
                ring.mask[slot] = 0u;
            }
            return ring.value[slot];
        }
        if (const VU1FlagTail *t = ring.tail[slot])
        {
            const VU1TailDesc *d = t->desc;
            for (int k = static_cast<int>(d->macCount) - 1; k >= 0; --k)
            {
                const uint64_t tIss = t->start + t->cyc[d->macPair[k]];
                if (tIss + VU1Interpreter::kFmacLatency <= readCycle)
                    return vu1n::macValRt(t->q[k], d->macMask[k]);
            }
        }
    }
    if (ring.mask[4] != 0u)
    {
        ring.value[4] = vu1n::macValRt(ring.raw[4], ring.mask[4]);
        ring.mask[4] = 0u;
    }
    return ring.value[4];
}

uint32_t VU1NativeAccess::clipAt(VU1NativeCtx &n, uint8_t cycOff)
{
    VU1FlagRing &ring = *n.clipRing;
    const uint64_t readCycle = n.start + cycOff;
    for (uint32_t step = 0; step < 4u; ++step)
    {
        const uint32_t slot = (ring.next + 3u - step) & 3u;
        const uint64_t iss = ring.issue[slot];
        if (iss == ~0ull)
            continue;
        if (iss + VU1Interpreter::kFmacLatency <= readCycle)
            return ring.value[slot];
        if (const VU1FlagTail *t = ring.tail[slot])
        {
            const VU1TailDesc *d = t->desc;
            for (int k = static_cast<int>(d->clipCount) - 1; k >= 0; --k)
            {
                const uint64_t tIss = t->start + t->cyc[d->clipPair[k]];
                if (tIss + VU1Interpreter::kFmacLatency <= readCycle)
                    return t->c[k];
            }
        }
    }
    return ring.value[4];
}

uint32_t VU1NativeAccess::clipChain(VU1NativeCtx &n)
{
    return n.vu->m_workingClip;
}

void VU1NativeAccess::pushMacRaw(VU1NativeCtx &n, uint8_t cycOff, __m128 q, uint32_t m, VU1FlagTail *tail)
{
    VU1FlagRing &ring = *n.macRing;
    const uint32_t idx = ring.next & 3u;
    ring.raw[4] = ring.raw[idx];
    ring.value[4] = ring.value[idx];
    ring.mask[4] = ring.mask[idx];
    ring.tail[4] = ring.tail[idx];
    ring.issue[4] = ring.issue[idx];

    ring.issue[idx] = n.start + cycOff;
    ring.raw[idx] = q;
    ring.mask[idx] = m;
    ring.tail[idx] = tail;
    ring.next = (idx + 1u) & 3u;
}

void VU1NativeAccess::pushClip(VU1NativeCtx &n, uint8_t cycOff, uint32_t clip)
{
    pushClipTail(n, cycOff, clip, nullptr);
}

void VU1NativeAccess::pushClipTail(VU1NativeCtx &n, uint8_t cycOff, uint32_t clip, VU1FlagTail *tail)
{
    n.vu->m_workingClip = clip & 0xFFFFFFu;
    VU1FlagRing &ring = *n.clipRing;
    const uint32_t idx = ring.next & 3u;
    ring.raw[4] = ring.raw[idx];
    ring.value[4] = ring.value[idx];
    ring.mask[4] = ring.mask[idx];
    ring.tail[4] = ring.tail[idx];
    ring.issue[4] = ring.issue[idx];

    ring.issue[idx] = n.start + cycOff;
    ring.value[idx] = n.vu->m_workingClip;
    ring.mask[idx] = 0u;
    ring.tail[idx] = tail;
    ring.next = (idx + 1u) & 3u;
}

void VU1NativeAccess::scalarStart(VU1Interpreter &vu, uint64_t issue, uint32_t latency, bool fdiv)
{
    if (vu.m_native && vu.m_native->fastMode)
        return;
    const uint64_t ready = issue + latency;
    if (fdiv)
    {
        vu.m_fdiv.valid = true;
        vu.m_fdiv.readyCycle = ready;
        vu.m_fdiv.value = vu.m_state.q;
        vu.m_fdiv.statusDi = vu.m_state.status & 0x30u;
    }
    else
    {
        vu.m_efuResourceReady = issue + (latency > 0u ? latency - 1u : 0u);
        for (auto &e : vu.m_efu)
        {
            if (!e.valid)
            {
                e.valid = true;
                e.readyCycle = ready;
                e.value = vu.m_state.p;
                break;
            }
        }
    }
    if (vu.m_native)
        vu.m_native->nextCommitCycle = std::min(vu.m_native->nextCommitCycle, ready);
}

VU1N_INLINE void VU1NativeAccess::commitDue(VU1Interpreter &vu)
{
    uint64_t next = ~0ull;
    if (vu.m_fdiv.valid)
    {
        if (vu.m_fdiv.readyCycle <= vu.m_cycle)
        {
            vu.m_state.q = vu.m_fdiv.value;
            const uint32_t currentDi = vu.m_fdiv.statusDi & 0x30u;
            vu.m_state.status = (vu.m_state.status & 0xFCFu) | currentDi | (currentDi << 6);
            vu.m_fdiv.valid = false;
        }
        else
        {
            next = vu.m_fdiv.readyCycle;
        }
    }
    for (auto &entry : vu.m_efu)
    {
        if (!entry.valid)
            continue;
        if (entry.readyCycle <= vu.m_cycle)
        {
            vu.m_state.p = entry.value;
            entry.valid = false;
        }
        else
        {
            next = std::min(next, entry.readyCycle);
        }
    }
    if (vu.m_native)
        vu.m_native->nextCommitCycle = next;
}

const uint8_t *VU1NativeAccess::blockTiming(VU1Interpreter &vu, VU1Interpreter::NativeState::Slot &sl, uint32_t &cycId)
{
    using NS = VU1Interpreter::NativeState;
    NS &ns = *vu.m_native;
    if (ns.fastMode)
    {
        cycId = 0u;
        return sl.idle;
    }
    const uint64_t start = vu.m_cycle;
    const uint8_t *memoCyc = nullptr;
    if (vu1nMemoTry(ns, sl, start, memoCyc, cycId))
        return memoCyc;

    if (ns.histCount == 0u && ns.arraysReadyBy <= start)
    {
        cycId = 0u;
        return sl.idle;
    }

    // Walk recent history for any lane latency still in flight at `start`.
    NS::BlockTiming &bt = *sl.bt;
    uint64_t vfReady[32][4]{};
    uint64_t viReady[16]{};
    uint64_t accReady[4]{};
    uint64_t fdivReady = vu.m_fdiv.valid ? vu.m_fdiv.readyCycle : 0u;
    uint64_t efuReady[2]{
        vu.m_efu[0].valid ? vu.m_efu[0].readyCycle : 0u,
        vu.m_efu[1].valid ? vu.m_efu[1].readyCycle : 0u,
    };
    uint64_t efuResReady = vu.m_efuResourceReady;

    const uint32_t hTake = std::min<uint32_t>(ns.histCount, static_cast<uint32_t>(NS::kHist));
    for (uint32_t step = 0; step < hTake; ++step)
    {
        const NS::Hist &h = ns.hist[(ns.histNext + NS::kHist - 1u - step) % NS::kHist];
        if (h.end + NS::maxLat <= start)
            break;
        const auto &hDec = h.bt->dec;
        for (size_t i = 0; i < hDec.size(); ++i)
        {
            const uint64_t issue = h.start + h.cyc[i];
            const auto &d = hDec[i];
            auto markVf = [&](const VU1Interpreter::VfAccess &w, uint32_t lat)
            {
                if (w.reg == 0u || w.lanes == 0u)
                    return;
                const uint64_t t = issue + lat;
                if (t <= start)
                    return;
                for (uint32_t c = 0; c < 4u; ++c)
                    if (w.lanes & (8u >> c))
                        vfReady[w.reg][c] = std::max(vfReady[w.reg][c], t);
            };
            if (d.lowerUsage.vfWrite.reg != 0u && d.suppressedLowerVf != d.lowerUsage.vfWrite.reg)
                markVf(d.lowerUsage.vfWrite, d.lowerUsage.vfLatency ? d.lowerUsage.vfLatency : d.lowerUsage.latency);
            markVf(d.upperUsage.vfWrite, d.upperUsage.vfLatency ? d.upperUsage.vfLatency : d.upperUsage.latency);
            uint32_t viW = d.lowerUsage.viWrite & 0xFFFEu;
            if (viW)
            {
                unsigned long r = 0;
                _BitScanForward(&r, viW);
                const uint64_t t = issue + (d.lowerUsage.viLatency ? d.lowerUsage.viLatency : d.lowerUsage.latency);
                if (t > start)
                    viReady[r] = std::max(viReady[r], t);
            }
            for (uint32_t c = 0; c < 4u; ++c)
            {
                if (d.upperUsage.accWrite & (8u >> c))
                {
                    const uint64_t t = issue + VU1Interpreter::kAccForwardLatency;
                    if (t > start)
                        accReady[c] = std::max(accReady[c], t);
                }
            }
        }
    }

    uint64_t cyc = start;
    std::vector<uint8_t> table(bt.dec.size());
    uint64_t key = 14695981039346656037ull;
    for (size_t i = 0; i < bt.dec.size(); ++i)
    {
        const auto &d = bt.dec[i];
        uint64_t ready = cyc;
        auto checkVf = [&](const VU1Interpreter::InstructionUsage &u)
        {
            for (uint32_t k = 0; k < u.vfReadCount; ++k)
            {
                const auto &a = u.vfRead[k];
                for (uint32_t c = 0; c < 4u; ++c)
                    if (a.lanes & (8u >> c))
                        ready = std::max(ready, vfReady[a.reg][c]);
            }
        };
        checkVf(d.upperUsage);
        checkVf(d.lowerUsage);
        uint32_t viR = d.lowerUsage.viRead & 0xFFFEu;
        while (viR)
        {
            unsigned long r = 0;
            _BitScanForward(&r, viR);
            viR &= viR - 1u;
            ready = std::max(ready, viReady[r]);
        }
        for (uint32_t c = 0; c < 4u; ++c)
            if (d.upperUsage.accRead & (8u >> c))
                ready = std::max(ready, accReady[c]);
        if (d.lowerUsage.pipeline == VU1Interpreter::PipelineFdiv || d.lowerUsage.waitQ)
            ready = std::max(ready, fdivReady);
        if (d.lowerUsage.pipeline == VU1Interpreter::PipelineEfu)
            ready = std::max(ready, efuResReady);
        if (d.lowerUsage.waitP)
            ready = std::max(ready, std::max(efuReady[0], efuReady[1]));

        const uint64_t off = ready - start;
        table[i] = static_cast<uint8_t>(std::min<uint64_t>(off, 250u));
        key ^= off + 0x9e3779b97f4a7c15ull;
        key *= 1099511628211ull;

        const auto markOut = [&](const VU1Interpreter::VfAccess &w, uint32_t lat)
        {
            if (w.reg == 0u || w.lanes == 0u)
                return;
            for (uint32_t c = 0; c < 4u; ++c)
                if (w.lanes & (8u >> c))
                    vfReady[w.reg][c] = ready + lat;
        };
        if (d.lowerUsage.vfWrite.reg != 0u && d.suppressedLowerVf != d.lowerUsage.vfWrite.reg)
            markOut(d.lowerUsage.vfWrite, d.lowerUsage.vfLatency ? d.lowerUsage.vfLatency : d.lowerUsage.latency);
        markOut(d.upperUsage.vfWrite, d.upperUsage.vfLatency ? d.upperUsage.vfLatency : d.upperUsage.latency);
        uint32_t viW = d.lowerUsage.viWrite & 0xFFFEu;
        if (viW)
        {
            unsigned long r = 0;
            _BitScanForward(&r, viW);
            viReady[r] = ready + (d.lowerUsage.viLatency ? d.lowerUsage.viLatency : d.lowerUsage.latency);
        }
        for (uint32_t c = 0; c < 4u; ++c)
            if (d.upperUsage.accWrite & (8u >> c))
                accReady[c] = ready + VU1Interpreter::kAccForwardLatency;
        cyc = ready + 1u;
    }

    auto &var = bt.variants[key];
    if (var.cyc.empty())
    {
        var.id = bt.nextVariantId++;
        var.cyc = std::move(table);
    }
    cycId = var.id;

    const NS::Hist *pred = ns.histCount ? &ns.hist[(ns.histNext + NS::kHist - 1u) % NS::kHist] : nullptr;
    if (pred && sl.memoable && pred->end == start && pred->end - pred->start >= NS::maxLat && ns.arraysReadyBy <= start)
    {
        sl.memoPred = pred->bt;
        sl.memoPredId = pred->cycId;
        sl.memoCyc = var.cyc.data();
        sl.memoId = cycId;
    }
    return var.cyc.data();
}

VU1N_INLINE void VU1NativeAccess::finishBlockTiming(VU1Interpreter &vu, const VU1Interpreter::NativeState::Slot &sl,
                                                    const uint8_t *cyc, uint32_t cycId, uint64_t start)
{
    using NS = VU1Interpreter::NativeState;
    NS &ns = *vu.m_native;
    const uint64_t end = start + (cyc == sl.idle ? sl.idleEnd : cyc[sl.pairs - 1u] + 1u);
    if (ns.fastMode)
    {
        if (sl.tail)
            ns.histNext = (ns.histNext + 1u) & static_cast<uint32_t>(NS::kHist - 1u);
        vu.m_cycle = end;
        return;
    }
    NS::Hist &h = ns.hist[ns.histNext];
    h.bt = sl.bt;
    h.cyc = cyc;
    h.cycId = cycId;
    h.start = start;
    h.end = end;
    ns.histNext = (ns.histNext + 1u) & static_cast<uint32_t>(NS::kHist - 1u);
    ++ns.histCount;
    vu.m_cycle = end;
    if (sl.scalarCount == 0u)
        return;
    if (sl.scalarCount != NS::kScalarMany)
    {
        for (uint32_t k = 0; k < sl.scalarCount; ++k)
            scalarStart(vu, start + cyc[sl.scalar[k].pair], sl.scalar[k].latency, sl.scalar[k].fdiv);
        return;
    }
    const NS::BlockTiming &bt = *sl.bt;
    for (uint8_t i : bt.scalarPairs)
    {
        const auto &d = bt.dec[i];
        scalarStart(vu, start + cyc[i], d.lowerUsage.latency, d.lowerUsage.pipeline == VU1Interpreter::PipelineFdiv);
    }
}

void VU1NativeAccess::codeChanged(VU1Interpreter::NativeState &ns, const uint8_t *code, uint32_t codeSize)
{
    using NS = VU1Interpreter::NativeState;
    constexpr uint32_t kPairs = sizeof(NS::code) / 8u;
    static_assert(kPairs == std::extent_v<decltype(NS::slots)>);
    const uint32_t activeSize = std::min<uint32_t>(codeSize ? codeSize : sizeof(NS::code), sizeof(NS::code));
    const uint32_t activePairs = activeSize / 8u;
    ++ns.codeChanges;

    // Whole-program liveness scan for VU1 microprograms (conservative for VU0 where EE CFC2 can observe MAC).
    auto scanProgramFlags = [&]()
    {
        bool readsMac = (activeSize != 16384u);
        bool tightClip = (activeSize != 16384u);
        if (activeSize == 16384u)
        {
            auto isClipPair = [](uint32_t l, uint32_t u) -> bool
            {
                const bool iBit = (u >> 31) != 0u;
                const uint32_t uop = u & 0x3Fu;
                if (uop >= 0x3Cu && ((((u >> 4) & 0x7Cu) | (u & 3u)) == 0x1Fu))
                    return true;
                return !iBit && ((l >> 25) & 0x7Fu) == 0x11u;
            };
            int lastClipDist = 100;
            for (uint32_t i = 0u; i < activePairs; ++i)
            {
                uint32_t l = 0u, u = 0u;
                std::memcpy(&l, code + i * 8u, 4u);
                std::memcpy(&u, code + i * 8u + 4u, 4u);
                const bool iBit = (u >> 31) != 0u;
                const uint32_t lop = iBit ? 0u : ((l >> 25) & 0x7Fu);
                if (!iBit && (lop == 0x18u || lop == 0x1Au || lop == 0x1Bu ||
                              (lop >= 0x14u && lop <= 0x17u)))
                    readsMac = true;
                if (isClipPair(l, u))
                    lastClipDist = 0;
                else if (lastClipDist < 100)
                    ++lastClipDist;
                if (isBranchPair(l, u) || ((u >> 30) & 1u) != 0u)
                {
                    if (lastClipDist <= 3)
                        tightClip = true;
                    if (i + 1u < activePairs)
                    {
                        uint32_t nl = 0u, nu = 0u;
                        std::memcpy(&nl, code + (i + 1u) * 8u, 4u);
                        std::memcpy(&nu, code + (i + 1u) * 8u + 4u, 4u);
                        if (isClipPair(nl, nu))
                            tightClip = true;
                    }
                }
            }
        }
        const bool flagsChanged = (readsMac != ns.progReadsMac) || (tightClip != ns.progHasTightClip);
        ns.progReadsMac = readsMac;
        ns.progHasTightClip = tightClip;
        return flagsChanged;
    };

    if (!ns.codeValid)
    {
        for (NS::Slot &sl : ns.slots)
        {
            sl.known = false;
            sl.fn = nullptr;
        }
        if (activeSize < sizeof(NS::code))
            std::memset(ns.code, 0, sizeof(NS::code));
        std::memcpy(ns.code, code, activeSize);
        ns.codeValid = true;
        scanProgramFlags();
        return;
    }
    thread_local uint16_t changedBefore[kPairs + 1];
    uint32_t changed = 0;
    for (uint32_t i = 0; i < activePairs; ++i)
    {
        changedBefore[i] = static_cast<uint16_t>(changed);
        changed += (std::memcmp(ns.code + i * 8u, code + i * 8u, 8u) != 0) ? 1u : 0u;
    }
    changedBefore[activePairs] = static_cast<uint16_t>(changed);
    if (changed == 0u)
        return;
    const bool flagsChanged = scanProgramFlags();
    for (uint32_t i = 0; i < activePairs; ++i)
    {
        NS::Slot &sl = ns.slots[i];
        if (!sl.known)
            continue;
        const uint32_t end = std::min<uint32_t>(activePairs, i + sl.pairs + 1u);
        if (flagsChanged || changedBefore[end] != changedBefore[i])
        {
            sl.known = false;
            sl.fn = nullptr;
        }
    }
    std::memcpy(ns.code, code, activeSize);
}

VU1Interpreter::NativeState::Slot &VU1NativeAccess::slotFor(VU1Interpreter &vu, const uint8_t *code, uint32_t codeSize, uint32_t pc)
{
    VU1Interpreter::NativeState &ns = *vu.m_native;
    const uint32_t pcMask = codeSize ? ((codeSize - 1u) & ~7u) : 0x3FF8u;
    const uint32_t maskedPc = pc & pcMask;
    VU1Interpreter::NativeState::Slot &sl = ns.slots[maskedPc >> 3];
    if (!sl.known)
    {
        uint32_t words[128];
        ++ns.slotSetups;
        const uint32_t count = nativeExtent(code, codeSize, maskedPc, words);
        sl = {};
        sl.known = true;
        sl.pairs = static_cast<uint16_t>(count);
        if (count != 0u)
        {
            const bool trackMac = !ns.fastMode || ns.progReadsMac;
            const bool fastClip = ns.fastMode && !ns.progHasTightClip;
            const uint64_t modeSalt = ((trackMac ? 1ull : 0ull) << 62) | ((fastClip ? 1ull : 0ull) << 63);
            const uint64_t rawKey = vu1n::blockKey(maskedPc, words, count * 2u) ^ modeSalt;
            const uint64_t key = (codeSize != 16384u)
                                     ? (rawKey ^ (static_cast<uint64_t>(codeSize) << 32) ^ 0x9E3779B97F4A7C15ull)
                                     : rawKey;
            auto it = nativeRegistry().find(key);
#if VU1X_SUPPORTED
            const uint32_t workingClipOff = static_cast<uint32_t>(
                reinterpret_cast<const char *>(&vu.m_workingClip) - reinterpret_cast<const char *>(&vu));
            if (it == nativeRegistry().end() && vu1x::enabled() &&
                vu1x::compile(maskedPc, words, count, key, workingClipOff, &vu.m_state, codeSize, trackMac, fastClip))
            {
                it = nativeRegistry().find(key);
            }
#endif
            if (it != nativeRegistry().end())
            {
                VU1Interpreter::NativeState::BlockTiming &bt = ns.timings[key];
                if (bt.dec.empty() || it->second.cyc.empty())
                    VU1NativeAccess::initBlockTiming(vu, bt, code, maskedPc, count, it->second.cyc, codeSize);
                bt.readsEntryFlags = it->second.readsEntryFlags;
                sl.fn = it->second.fn;
                sl.idle = it->second.cyc.data();
                sl.idleEnd = static_cast<uint16_t>(sl.idle[count - 1u] + 1u);
                sl.bt = &bt;
                sl.readsEntryFlags = bt.readsEntryFlags;
                sl.memoable = bt.scalarRead == 0u;
                sl.tail = it->second.tail;
                sl.fastSelf = !sl.readsEntryFlags && !sl.tail && (ns.fastMode || bt.scalarPairs.empty());
                if (const VU1NativeLanes *lz = it->second.lanes)
                {
                    for (uint32_t w = 0; w < 2u; ++w)
                    {
                        sl.laneReq[w] = lz->req[w];
                        sl.laneGen[w] = lz->gen[w];
                        sl.laneKeep[w] = lz->keep[w];
                    }
                }
                if (ns.fastMode)
                {
                    sl.scalarCount = 0u;
                }
                else if (bt.scalarPairs.size() > std::size(sl.scalar))
                {
                    sl.scalarCount = VU1Interpreter::NativeState::kScalarMany;
                }
                else
                {
                    sl.scalarCount = static_cast<uint8_t>(bt.scalarPairs.size());
                    for (uint32_t k = 0; k < sl.scalarCount; ++k)
                    {
                        const uint8_t idx = bt.scalarPairs[k];
                        const auto &d = bt.dec[idx];
                        sl.scalar[k] = {idx, d.lowerUsage.latency, d.lowerUsage.pipeline == VU1Interpreter::PipelineFdiv};
                    }
                }
            }
            else
            {
                ++ns.missBlocks;
                if (ns.diag)
                {
                    ++ns.missPcs[pc];
                    ++ns.missHits[pc];
                }
            }
        }
    }
    return sl;
}

void VU1NativeAccess::importFlags(VU1Interpreter &vu)
{
    auto &ns = *vu.m_native;
    ns.macRing = {};
    ns.clipRing = {};
    for (uint32_t i = 0; i < 4u; ++i)
    {
        ns.macRing.issue[i] = ~0ull;
        ns.clipRing.issue[i] = ~0ull;
    }
    ns.macRing.value[4] = vu.m_state.mac;
    ns.clipRing.value[4] = vu.m_workingClip;
    ns.flagsInRings = true;
}

void VU1NativeAccess::exportFlags(VU1Interpreter &vu, bool programEnded)
{
    auto &ns = *vu.m_native;
    if (!ns.flagsInRings)
        return;

    auto resolveMac = [&](uint32_t slot) -> uint32_t
    {
        if (ns.macRing.mask[slot] != 0u)
        {
            ns.macRing.value[slot] = vu1n::macValRt(ns.macRing.raw[slot], ns.macRing.mask[slot]);
            ns.macRing.mask[slot] = 0u;
        }
        return ns.macRing.value[slot];
    };

    if (programEnded || ns.fastMode)
    {
        uint32_t mac = resolveMac(4u);
        uint64_t bestIss = 0;
        bool hasMac = false;
        for (uint32_t i = 0; i < 4u; ++i)
        {
            const uint32_t slot = (ns.macRing.next + i) & 3u;
            const uint64_t iss = ns.macRing.issue[slot];
            if (iss != ~0ull && (!hasMac || iss >= bestIss))
            {
                mac = resolveMac(slot);
                bestIss = iss;
                hasMac = true;
            }
        }
        vu.m_state.mac = mac;
        vu.m_state.clip = vu.m_workingClip;
    }
    else
    {
        VU1NativeCtx tmp{};
        tmp.start = vu.m_cycle;
        tmp.macRing = &ns.macRing;
        tmp.clipRing = &ns.clipRing;
        vu.m_state.mac = macAt(tmp, 0u);
        vu.m_state.clip = clipAt(tmp, 0u);
    }
    ns.flagsInRings = false;
}

void VU1NativeAccess::syncInflight(VU1Interpreter &vu)
{
    auto &ns = *vu.m_native;
    ns.histNext = 0u;
    ns.histCount = 0u;
    commitDue(vu);
}

VU1Interpreter::NativeState::Slot *VU1NativeAccess::chain(VU1NativeCtx &n, uint32_t next)
{
    auto execute = [&](auto detailedTag) -> VU1Interpreter::NativeState::Slot *
    {
        constexpr bool Detailed = decltype(detailedTag)::value;
        using NS = VU1Interpreter::NativeState;
        VU1Interpreter &vu = *n.vu;
        NS &ns = *vu.m_native;
        const NS::Slot &cur = *static_cast<const NS::Slot *>(n.slot);
        constexpr uint32_t kMaxDepth = kNativeMaxDepth;
        const auto &context = *static_cast<const VU1StepContext *>(n.context);
        const uint32_t pcMask = context.codeSize ? ((context.codeSize - 1u) & ~7u) : 0x3FF8u;
        const uint32_t codeMask = context.codeSize ? (context.codeSize - 1u) : 0x3FFFu;
        const uint32_t pc = next & pcMask;

        if (pc == n.pc && cur.fastSelf && n.cyc == cur.idle)
        {
            const uint64_t end = n.start + cur.idleEnd;
            NS::Hist &h = ns.hist[ns.histNext];
            h.bt = cur.bt;
            h.cyc = cur.idle;
            h.cycId = 0u;
            h.start = n.start;
            h.end = end;
            ns.histNext = (ns.histNext + 1u) & static_cast<uint32_t>(NS::kHist - 1u);
            ++ns.histCount;
            vu.m_cycle = end;
            if (end >= ns.nextCommitCycle)
                commitDue(vu);
            n.pairs += cur.pairs;
            ++n.blocks;
            if constexpr (Detailed)
            {
                if (ns.diag)
                {
                    ++ns.selfBlocks;
                    ns.selfPairs += cur.pairs;
                }
            }
            vu.m_state.pc = next & codeMask;
            if (!n.chain || n.depth >= kMaxDepth || vu.m_stopRequested || end >= context.budgetEnd)
                return nullptr;
            n.start = end;
            ++n.depth;
            return const_cast<NS::Slot *>(&cur);
        }

        finishBlockTiming(vu, cur, n.cyc, n.cycId, n.start);
        if (vu.m_cycle >= ns.nextCommitCycle)
            commitDue(vu);
        n.pairs += cur.pairs;
        ++n.blocks;
        if constexpr (Detailed)
        {
            if (ns.diag && pc == n.pc)
            {
                ++ns.selfBlocks;
                ns.selfPairs += cur.pairs;
            }
        }
        vu.m_state.pc = next & codeMask;
        if (!n.chain || n.depth >= kMaxDepth)
            return nullptr;
        if (vu.m_stopRequested || vu.m_cycle >= context.budgetEnd)
            return nullptr;
        if (pc + 8u > context.codeSize)
            return nullptr;
        NS::Slot &sl = ns.slots[pc >> 3];
        if (!sl.known || !sl.fn)
            return nullptr;
        const uint64_t need0 = sl.laneReq[0] & ~n.known0;
        const uint64_t need1 = sl.laneReq[1] & ~n.known1;
        if ((need0 | need1) != 0u)
        {
            if (!vu1n::lanesClean(vu.m_state, need0, need1))
                return nullptr;
            ++ns.laneChecks;
            n.known0 |= need0;
            n.known1 |= need1;
        }
        n.known0 = (n.known0 & sl.laneKeep[0]) | sl.laneGen[0] | 0xFu;
        n.known1 = (n.known1 & sl.laneKeep[1]) | sl.laneGen[1];

        const uint64_t start = vu.m_cycle;
        uint32_t cycId = 0u;
        const uint8_t *cyc = sl.readsEntryFlags ? blockTiming(vu, sl, cycId) : sl.idle;
        n.cyc = cyc;
        n.start = start;
        if (sl.tail)
        {
            VU1FlagTail &t = ns.hist[ns.histNext].tail;
            t.desc = sl.tail;
            t.cyc = cyc;
            t.start = start;
            n.tail = &t;
        }
        n.slot = &sl;
        n.pc = pc;
        n.cycId = cycId;
        ++n.depth;
        return &sl;
    };
    return n.vu->m_native->diag ? execute(std::true_type{}) : execute(std::false_type{});
}

void VU1NativeAccess::callUpper(VU1NativeCtx &n, uint32_t pc, uint32_t upper)
{
    VU1Interpreter &vu = *n.vu;
    vu.m_state.pc = pc;
    vu.m_currentUpperInstruction = upper;
    vu.execUpper(upper);
    if (!vu.m_native->fastMode)
    {
        const uint64_t keepCycle = vu.m_cycle;
        vu.m_cycle += 16u;
        vu.commitReadyPipelines();
        vu.m_cycle = keepCycle;
    }
}

void VU1NativeAccess::callLower(VU1NativeCtx &n, uint32_t pc, uint32_t lower, uint32_t upper)
{
    VU1Interpreter &vu = *n.vu;
    const auto &ctx = *static_cast<const VU1StepContext *>(n.context);
    vu.m_state.pc = pc;
    vu.execLower(lower, n.data, ctx.dataSize, *ctx.gs, ctx.memory, upper);
    if (!vu.m_native->fastMode)
    {
        const uint64_t keepCycle = vu.m_cycle;
        vu.m_cycle += 32u;
        vu.commitReadyPipelines();
        vu.m_cycle = keepCycle;
    }
}

void VU1NativeAccess::xgkick(VU1NativeCtx &n, uint32_t qwordAddress)
{
    extern std::atomic<uint64_t> g_profXgkickUs;
    static const bool s_perf = []()
    {
        const char *env = std::getenv("BASARA_PERF");
        return env != nullptr && env[0] != '\0' && env[0] != '0';
    }();
    const auto xgStart = s_perf ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    struct XgProfGuard
    {
        bool enabled;
        std::chrono::steady_clock::time_point t0;
        ~XgProfGuard()
        {
            if (enabled)
            {
                const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                                    std::chrono::steady_clock::now() - t0)
                                    .count();
                if (us > 0)
                    g_profXgkickUs.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
            }
        }
    } xgGuard{s_perf, xgStart};

    VU1Interpreter &vu = *n.vu;
    if (vu.m_xgkick.active)
        vu.finishXgkick();
    vu.startXgkick(qwordAddress);
    if (!vu.m_xgkick.active)
        return;

    // Contiguous fast-path when the PATH1 packet does not wrap VU data memory.
    const uint32_t size = vu.m_activeVuDataSize;
    if (vu.m_activeVuData && size >= 16u && (size & (size - 1u)) == 0u)
    {
        const uint32_t src = vu.m_xgkick.sourceAddress;
        const uint32_t cap = static_cast<uint32_t>(vu.m_xgkick.packet.size());
        uint32_t total = 0u;
        bool ok = false;
        while (total + 16u <= cap)
        {
            const uint32_t addr = (src + total) & (size - 1u);
            uint64_t tagLo = 0u;
            std::memcpy(&tagLo, vu.m_activeVuData + addr, sizeof(tagLo));
            const uint32_t nloop = static_cast<uint32_t>(tagLo & 0x7FFFu);
            const uint32_t fmt = static_cast<uint32_t>((tagLo >> 58) & 0x3u);
            uint32_t nreg = static_cast<uint32_t>((tagLo >> 60) & 0xFu);
            if (nreg == 0u)
                nreg = 16u;
            uint64_t bytes = 16u;
            if (fmt == 0u)
                bytes += static_cast<uint64_t>(nloop) * nreg * 16u;
            else if (fmt == 1u)
                bytes += ((static_cast<uint64_t>(nloop) * nreg + 1u) & ~1ull) * 8u;
            else
                bytes += static_cast<uint64_t>(nloop) * 16u;
            if (bytes > cap - total)
                break;
            total += static_cast<uint32_t>(bytes);
            if ((tagLo >> 15) & 1u)
            {
                ok = true;
                break;
            }
        }
        if (ok)
        {
            const uint32_t first = src & (size - 1u);
            const uint32_t head = std::min(total, size - first);
            vu.m_xgkick.copiedBytes = total;
            vu.m_xgkick.totalBytes = total;
            vu.m_xgkick.currentTagEnd = total;
            vu.m_xgkick.currentTagEop = true;
            vu.m_xgkick.cycleCredit = 0x40000000u - (total / 16u) * 2u + 1u;
            if (head == total)
            {
                vu.finishXgkick(vu.m_activeVuData + first);
                return;
            }
            uint8_t *dst = vu.m_xgkick.packet.data();
            std::memcpy(dst, vu.m_activeVuData + first, head);
            for (uint32_t done = head; done < total;)
            {
                const uint32_t chunk = std::min(total - done, size);
                std::memcpy(dst + done, vu.m_activeVuData, chunk);
                done += chunk;
            }
            vu.finishXgkick();
            return;
        }
    }
    vu.progressXgkick();
    if (vu.m_xgkick.active)
        vu.finishXgkick();
}

VU1Interpreter::~VU1Interpreter()
{
    delete m_native;
    m_native = nullptr;
}

bool VU1Interpreter::runNative(uint8_t *vuCode, uint32_t codeSize,
                               uint8_t *vuData, uint32_t dataSize,
                               GS &gs, PS2Memory *memory, uint32_t maxCycles, uint64_t generation)
{
    if (!m_native)
        m_native = new NativeState();
    NativeState &ns = *m_native;
    if (!ns.enabled || m_state.branchPending || m_state.ebit || m_state.haltAfterDelaySlot || m_stopRequested)
        return false;

    static const bool envExact = []()
    {
        const char *v = std::getenv("BASARA_VU1_EXACT");
        return v && v[0] == '1';
    }();
    ns.fastMode = !envExact;
    if (!ns.fastMode && pipelinesPending())
        return false;

    if (generation != ns.generation)
    {
        ns.generation = generation;
        VU1NativeAccess::codeChanged(ns, vuCode, codeSize);
    }

    VU1StepContext stepCtx{vuCode, codeSize, vuData, dataSize, &gs, memory, m_cycle + maxCycles, false};
    const bool fpAlreadyBatched = ps2x::vu_fpbatch::isActive();
    const uint64_t savedFpMode = fpAlreadyBatched ? 0u : vu_fpmode::get();
    const uint64_t wantFpMode = fpAlreadyBatched ? 0u : ((savedFpMode & ~vu_fpmode::kRoundMask) | vu_fpmode::kRoundZero | vu_fpmode::kFlushZero);
    const bool needFpSwitch = !fpAlreadyBatched && (wantFpMode != savedFpMode);
    bool armed = false;
    bool programEnded = false;

    VU1NativeCtx ctx{};
    ctx.s = &m_state;
    ctx.data = vuData;
    ctx.vu = this;
    ctx.context = &stepCtx;
    ctx.mask = dataSize ? (dataSize - 1u) : 0u;
    ctx.macRing = &ns.macRing;
    ctx.clipRing = &ns.clipRing;
    ctx.chain = ns.chain;
    ctx.known0 = 0xFu;
    ctx.known1 = 0u;

    for (;;)
    {
        if (m_stopRequested || m_cycle >= stepCtx.budgetEnd)
            break;
        if (m_state.pc + 8u > codeSize)
            break;
        const uint32_t pcMask = codeSize ? ((codeSize - 1u) & ~7u) : 0x3FF8u;
        const uint32_t pc = m_state.pc & pcMask;
        NativeState::Slot &sl = VU1NativeAccess::slotFor(*this, vuCode, codeSize, pc);
        if (!sl.fn)
            break;

        if (!armed)
        {
            if (!ns.fastMode || ns.progReadsMac || ns.progHasTightClip)
                VU1NativeAccess::importFlags(*this);
            ns.histNext = 0u;
            ns.histCount = 0u;
            ns.arraysReadyBy = m_cycle;
            ns.nextCommitCycle = ~0ull;
            ++ns.nativeRuns;
            if (needFpSwitch)
                vu_fpmode::set(wantFpMode);
            armed = true;
        }

        const uint64_t need0 = sl.laneReq[0] & ~ctx.known0;
        const uint64_t need1 = sl.laneReq[1] & ~ctx.known1;
        if ((need0 | need1) != 0u)
        {
            ++ns.laneChecks;
            if (!vu1n::lanesClean(m_state, need0, need1))
            {
                ++ns.laneFails;
#if VU1X_SUPPORTED
                if (vu1x::despeculate(reinterpret_cast<const void *>(sl.fn)))
                {
                    sl.known = false;
                    sl.fn = nullptr;
                    continue;
                }
#endif
                break;
            }
            ctx.known0 |= need0;
            ctx.known1 |= need1;
        }
        ctx.known0 = (ctx.known0 & sl.laneKeep[0]) | sl.laneGen[0] | 0xFu;
        ctx.known1 = (ctx.known1 & sl.laneKeep[1]) | sl.laneGen[1];

        const uint64_t start = m_cycle;
        uint32_t cycId = 0u;
        const uint8_t *cyc = sl.readsEntryFlags ? VU1NativeAccess::blockTiming(*this, sl, cycId) : sl.idle;
        ctx.cyc = cyc;
        ctx.start = start;
        if (sl.tail)
        {
            VU1FlagTail &t = ns.hist[ns.histNext].tail;
            t.desc = sl.tail;
            t.cyc = cyc;
            t.start = start;
            ctx.tail = &t;
        }
        ctx.slot = &sl;
        ctx.pc = pc;
        ctx.cycId = cycId;
        ctx.depth = 0u;

        const uint32_t result = sl.fn(ctx);
        if (result & kVu1nDone)
            continue;

        const NativeState::Slot &last = *static_cast<const NativeState::Slot *>(ctx.slot);
        VU1NativeAccess::finishBlockTiming(*this, last, ctx.cyc, ctx.cycId, ctx.start);
        if (m_cycle >= ns.nextCommitCycle)
            VU1NativeAccess::commitDue(*this);
        ctx.pairs += last.pairs;
        ++ctx.blocks;
        const uint32_t codeMask = codeSize ? (codeSize - 1u) : 0x3FFFu;
        if (ns.diag && (result & pcMask) == ctx.pc)
        {
            ++ns.selfBlocks;
            ns.selfPairs += last.pairs;
        }
        m_state.pc = result & codeMask;
        if (result & kVu1nEnded)
        {
            programEnded = true;
            break;
        }
        if (result & kVu1nBail)
            break;
    }

    ns.nativePairs += ctx.pairs;
    ns.nativeBlocks += ctx.blocks;
    m_state.cycles = m_cycle;
    if (armed)
    {
        if (ns.fastMode && !ns.progReadsMac && !ns.progHasTightClip)
        {
            m_state.clip = m_workingClip;
        }
        else
        {
            VU1NativeAccess::syncInflight(*this);
            VU1NativeAccess::exportFlags(*this, programEnded);
        }
        ns.exitCycle = m_cycle;
    }
    if (needFpSwitch)
        vu_fpmode::set(savedFpMode);

    static const bool s_vu1Perf = []()
    {
        const char *env = std::getenv("BASARA_PERF");
        return env != nullptr && env[0] != '\0' && env[0] != '0';
    }();
    if (ns.diag || s_vu1Perf)
    {
        static uint32_t s_vu1StatsTick = 0u;
        if ((++s_vu1StatsTick & 4095u) == 0u)
        {
            static auto last = std::chrono::steady_clock::now();
            if (std::chrono::steady_clock::now() - last > std::chrono::seconds(5))
            {
                last = std::chrono::steady_clock::now();
                std::fprintf(stderr,
                             "[vu1n] nativePairs=%llu nativeBlocks=%llu missBlocks=%llu nativeEntries=%llu "
                             "distinctMissPcs=%zu codeChanges=%llu slotSetups=%llu laneChecks=%llu laneFails=%llu "
                             "selfBlocks=%llu selfPairs=%llu\n",
                             ns.nativePairs, ns.nativeBlocks, ns.missBlocks, ns.nativeRuns, ns.missPcs.size(),
                             ns.codeChanges, ns.slotSetups, ns.laneChecks, ns.laneFails, ns.selfBlocks, ns.selfPairs);
#if VU1X_SUPPORTED
                if (vu1x::enabled())
                {
                    unsigned long long compiled = 0, unsupported = 0, bytes = 0, nanos = 0;
                    vu1xStats(compiled, unsupported, bytes, nanos);
                    std::fprintf(stderr, "[vu1x] compiled=%llu unsupported=%llu codeKB=%llu avgCompileUs=%.1f despec=%llu\n",
                                 compiled, unsupported, bytes / 1024u, compiled ? nanos / 1000.0 / compiled : 0.0,
                                 vu1xDespeculated());
                }
#endif
                ns.nativePairs = ns.nativeBlocks = ns.missBlocks = ns.nativeRuns = 0;
                ns.codeChanges = ns.slotSetups = ns.laneChecks = ns.laneFails = 0;
                ns.selfBlocks = ns.selfPairs = 0;
            }
        }
    }

    const bool finishedRun = programEnded || m_stopRequested || m_cycle >= stepCtx.budgetEnd || m_state.pc + 8u > codeSize;
    if (finishedRun && m_xgkick.active)
        finishXgkick();
    if (programEnded)
    {
        m_state.ebit = false;
        m_state.haltAfterDelaySlot = false;
        m_pendingHaltD = false;
        m_pendingHaltT = false;
    }
    return armed && finishedRun;
}

#if defined(_MSC_VER)
#pragma float_control(pop)
#endif
