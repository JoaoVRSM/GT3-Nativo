#include "runtime/gs/ps2_gif_arbiter.h"
#include <algorithm>
#include <cstring>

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
    return flg == 2u;
}

namespace
{
    thread_local std::vector<std::vector<uint8_t>> t_gifPacketPool;

    inline std::vector<uint8_t> acquireGifPacketBuffer(uint32_t sizeBytes)
    {
        if (!t_gifPacketPool.empty())
        {
            std::vector<uint8_t> buf = std::move(t_gifPacketPool.back());
            t_gifPacketPool.pop_back();
            buf.resize(sizeBytes);
            return buf;
        }
        std::vector<uint8_t> buf;
        buf.resize(sizeBytes);
        return buf;
    }

    inline void releaseGifPacketBuffer(std::vector<uint8_t> &buf)
    {
        if (buf.capacity() > 0u && buf.capacity() <= (1u << 20u) && t_gifPacketPool.size() < 256u)
        {
            buf.clear();
            t_gifPacketPool.push_back(std::move(buf));
        }
    }
}

void GifArbiter::submit(GifPathId pathId, const uint8_t *data, uint32_t sizeBytes, bool path2DirectHl)
{
    if (!data || sizeBytes < 16 || !m_processFn)
        return;

    GifArbiterPacket pkt;
    pkt.pathId = pathId;
    pkt.path2DirectHl = (pathId == GifPathId::Path2) && path2DirectHl;
    pkt.path3Image = (pathId == GifPathId::Path3) && isImagePacket(data, sizeBytes);
    pkt.data = acquireGifPacketBuffer(sizeBytes);
    std::memcpy(pkt.data.data(), data, sizeBytes);
    m_queue.push_back(std::move(pkt));
}

void GifArbiter::submitAndDrain(GifPathId pathId, const uint8_t *data, uint32_t sizeBytes, bool path2DirectHl)
{
    if (!data || sizeBytes < 16 || !m_processFn)
        return;

    if (m_queue.empty())
    {
        m_processFn(data, sizeBytes);
        return;
    }

    submit(pathId, data, sizeBytes, path2DirectHl);
    drain();
}

void GifArbiter::drain()
{
    if (!m_processFn || m_queue.empty())
        return;

    if (m_queue.size() > 1u)
    {
        auto rank = [](const GifArbiterPacket &p) -> int
        {
            switch (p.pathId)
            {
            case GifPathId::Path1: return 0;
            case GifPathId::Path2: return p.path2DirectHl ? 3 : 1;
            case GifPathId::Path3: return p.path3Image ? 2 : 4;
            default: return 5;
            }
        };
        auto cmp = [&](const GifArbiterPacket &a, const GifArbiterPacket &b)
        {
            return rank(a) < rank(b);
        };
        if (!std::is_sorted(m_queue.begin(), m_queue.end(), cmp))
            std::stable_sort(m_queue.begin(), m_queue.end(), cmp);
    }

    for (size_t i = 0; i < m_queue.size(); ++i)
    {
        auto &pkt = m_queue[i];
        if (!pkt.data.empty())
        {
            m_processFn(pkt.data.data(), static_cast<uint32_t>(pkt.data.size()));
            releaseGifPacketBuffer(pkt.data);
        }
    }
    m_queue.clear();
}

uint8_t GifArbiter::pathPriority(GifPathId id)
{
    return static_cast<uint8_t>(id);
}
