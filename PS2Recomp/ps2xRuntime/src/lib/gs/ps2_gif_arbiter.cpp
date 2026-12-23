#include "runtime/gs/ps2_gif_arbiter.h"
#include <algorithm>
#include <cstring>
#include <vector>

namespace
{
    thread_local std::vector<std::vector<uint8_t>> s_gifPacketPool;
}

GifArbiter::GifArbiter(ProcessPacketFn processFn)
    : m_processFn(std::move(processFn))
{
}

bool GifArbiter::isImagePacket(const uint8_t *data, uint32_t sizeBytes)
{
    if (!data || sizeBytes < 16u)
        return false;

    uint64_t tagLo = 0;
    std::memcpy(&tagLo, data, sizeof(tagLo));
    const uint8_t flg = static_cast<uint8_t>((tagLo >> 58) & 0x3u);
    // FLG=3 ("disabled" in the GS manual) behaves exactly like IMAGE: NLOOP qwords of image data.
    return flg == 2u || flg == 3u;
}

void GifArbiter::submit(GifPathId pathId, const uint8_t *data, uint32_t sizeBytes, bool path2DirectHl)
{
    if (!data || sizeBytes < 16 || !m_processFn)
        return;

    GifArbiterPacket pkt;
    pkt.pathId = pathId;
    pkt.path2DirectHl = (pathId == GifPathId::Path2) && path2DirectHl;
    pkt.path3Image = (pathId == GifPathId::Path3) && isImagePacket(data, sizeBytes);
    if (!s_gifPacketPool.empty())
    {
        pkt.data = std::move(s_gifPacketPool.back());
        s_gifPacketPool.pop_back();
    }
    pkt.data.resize(sizeBytes);
    std::memcpy(pkt.data.data(), data, sizeBytes);
    m_queue.push_back(std::move(pkt));
}

void GifArbiter::submitNow(GifPathId pathId, const uint8_t *data, uint32_t sizeBytes, bool path2DirectHl)
{
    if (!m_processFn)
        return;
    if (!m_queue.empty())
    {
        submit(pathId, data, sizeBytes, path2DirectHl);
        drain();
        return;
    }
    if (!data || sizeBytes < 16)
        return;
    m_processFn(data, sizeBytes);
}

void GifArbiter::drain()
{
    if (!m_processFn)
        return;

    const auto cmp = [](const GifArbiterPacket &a, const GifArbiterPacket &b)
    {
        // DIRECTHL cannot preempt PATH3 IMAGE transfers.
        if (a.path2DirectHl != b.path2DirectHl || a.path3Image != b.path3Image)
        {
            if (a.path3Image && b.path2DirectHl)
                return true;
            if (a.path2DirectHl && b.path3Image)
                return false;
        }
        return pathPriority(a.pathId) < pathPriority(b.pathId);
    };
    if (m_queue.size() > 1u && !std::is_sorted(m_queue.begin(), m_queue.end(), cmp))
    {
        std::stable_sort(m_queue.begin(), m_queue.end(), cmp);
    }

    for (size_t i = 0; i < m_queue.size(); ++i)
    {
        auto &pkt = m_queue[i];
        if (!pkt.data.empty())
        {
            m_processFn(pkt.data.data(), static_cast<uint32_t>(pkt.data.size()));
        }
        if (s_gifPacketPool.size() < 512u && pkt.data.capacity() <= 65536u)
        {
            pkt.data.clear();
            s_gifPacketPool.push_back(std::move(pkt.data));
        }
    }
    m_queue.clear();
}

uint8_t GifArbiter::pathPriority(GifPathId id)
{
    return static_cast<uint8_t>(id);
}

#include "gpu/gs_gl.cpp"
