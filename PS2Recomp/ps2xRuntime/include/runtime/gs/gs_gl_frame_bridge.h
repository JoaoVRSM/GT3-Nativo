#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace gs_gpu
{

struct GpuVertex
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float s = 0.0f;
    float t = 0.0f;
    float q = 1.0f;
    uint8_t r = 0x80u;
    uint8_t g = 0x80u;
    uint8_t b = 0x80u;
    uint8_t a = 0x80u;
    uint8_t fog = 0xFFu;
    uint8_t pad0 = 0u;
    uint8_t pad1 = 0u;
    uint8_t pad2 = 0u;
};

struct GpuTexSnapshot
{
    uint64_t key = 0u;
    uint16_t width = 0u;
    uint16_t height = 0u;
    std::vector<uint32_t> pixels;
};

struct GpuDrawCall
{
    uint32_t firstVertex = 0u;
    uint32_t vertexCount = 0u;
    uint64_t texKey = 0u;
    int32_t texSlot = -1;
    uint16_t texW = 0u;
    uint16_t texH = 0u;
    uint8_t tme = 0u;
    uint8_t tfx = 0u;
    uint8_t tcc = 0u;
    uint8_t linear = 0u;
    uint8_t clampU = 0u;
    uint8_t clampV = 0u;
    uint8_t fst = 0u;
    uint8_t abe = 0u;
    uint8_t fge = 0u;
    uint8_t ate = 0u;
    uint8_t atst = 1u;
    uint8_t aref = 0u;
    uint8_t afail = 0u;
    uint8_t ztst = 1u;
    uint8_t zwrite = 0u;
    uint8_t fbwrite = 1u;
    uint8_t asel = 0u;
    uint8_t bsel = 1u;
    uint8_t csel = 0u;
    uint8_t dsel = 1u;
    uint8_t afix = 0x80u;
    uint8_t fogR = 0u;
    uint8_t fogG = 0u;
    uint8_t fogB = 0u;
    uint8_t isHudLayer = 0u;
    int16_t scax0 = 0;
    int16_t scay0 = 0;
    int16_t scax1 = 639;
    int16_t scay1 = 447;
    uint16_t minu = 0u;
    uint16_t maxu = 0u;
    uint16_t minv = 0u;
    uint16_t maxv = 0u;
};

struct GpuSceneFrame
{
    uint64_t seq = 0u;
    uint32_t sceneWidth = 640u;
    uint32_t sceneHeight = 448u;
    uint32_t hudHeight = 256u;
    uint32_t displayFbp = 0u;
    bool hasScene3D = false;
    bool hasHud = false;
    bool isMenuScene = false;
    std::vector<GpuVertex> vertices;
    std::vector<GpuDrawCall> calls;
    std::vector<GpuTexSnapshot> textures;

    void clear()
    {
        seq = 0u;
        sceneWidth = 640u;
        sceneHeight = 448u;
        hudHeight = 256u;
        displayFbp = 0u;
        hasScene3D = false;
        hasHud = false;
        isMenuScene = false;
        vertices.clear();
        calls.clear();
        textures.clear();
    }
};

class GpuFrameBridge
{
public:
    static GpuFrameBridge &instance() noexcept
    {
        static GpuFrameBridge bridge;
        return bridge;
    }

    void setEnabled(bool on) noexcept
    {
        m_enabled.store(on, std::memory_order_release);
        if (!on)
        {
            m_active3D.store(false, std::memory_order_release);
            m_activeMenu.store(false, std::memory_order_release);
        }
        else
        {
            bumpTexCacheEpoch();
        }
    }

    uint64_t texCacheEpoch() const noexcept
    {
        return m_texCacheEpoch.load(std::memory_order_acquire);
    }

    void bumpTexCacheEpoch() noexcept
    {
        m_texCacheEpoch.fetch_add(1u, std::memory_order_acq_rel);
    }

    bool isEnabled() const noexcept
    {
        return m_enabled.load(std::memory_order_acquire);
    }

    void setScaleFactor(int scale) noexcept
    {
        if (scale < 1)
            scale = 1;
        if (scale > 4)
            scale = 4;
        m_scaleFactor.store(scale, std::memory_order_release);
    }

    int scaleFactor() const noexcept
    {
        return m_scaleFactor.load(std::memory_order_acquire);
    }

    bool isActive3D() const noexcept
    {
        return m_enabled.load(std::memory_order_acquire) &&
               m_active3D.load(std::memory_order_acquire);
    }

    void setMenuGpuEnabled(bool on) noexcept
    {
        m_menuGpuEnabled.store(on, std::memory_order_release);
        if (!on)
        {
            m_activeMenu.store(false, std::memory_order_release);
        }
    }

    bool isMenuGpuEnabled() const noexcept
    {
        return m_enabled.load(std::memory_order_acquire) &&
               m_menuGpuEnabled.load(std::memory_order_acquire);
    }

    bool isActiveMenu() const noexcept
    {
        return isMenuGpuEnabled() &&
               m_activeMenu.load(std::memory_order_acquire);
    }

    bool isActiveAny() const noexcept
    {
        return m_enabled.load(std::memory_order_acquire) &&
               (m_active3D.load(std::memory_order_acquire) || m_activeMenu.load(std::memory_order_acquire));
    }

    void markNon3DFrame() noexcept
    {
        const uint32_t count = m_non3DStreak.fetch_add(1u, std::memory_order_acq_rel) + 1u;
        if (count >= 2u)
        {
            m_active3D.store(false, std::memory_order_release);
        }
    }

    void markNonMenuFrame() noexcept
    {
        const uint32_t count = m_nonMenuStreak.fetch_add(1u, std::memory_order_acq_rel) + 1u;
        if (count >= 4u)
        {
            m_activeMenu.store(false, std::memory_order_release);
        }
    }

    void resetNonMenuStreak() noexcept
    {
        m_nonMenuStreak.store(0u, std::memory_order_release);
    }

    void queueTextureUpload(GpuTexSnapshot &&snap)
    {
        std::lock_guard<std::mutex> lock(m_texMutex);
        auto it = m_pendingTexIndex.find(snap.key);
        if (it != m_pendingTexIndex.end())
        {
            m_pendingTexUploads[it->second] = std::move(snap);
        }
        else
        {
            m_pendingTexIndex.emplace(snap.key, m_pendingTexUploads.size());
            m_pendingTexUploads.push_back(std::move(snap));
        }
    }

    void drainTextureUploads(std::vector<GpuTexSnapshot> &out)
    {
        std::lock_guard<std::mutex> lock(m_texMutex);
        if (!m_pendingTexUploads.empty())
        {
            out.swap(m_pendingTexUploads);
            m_pendingTexIndex.clear();
        }
    }

    void publishFrame(GpuSceneFrame &&frame)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const uint64_t nextSeq = m_seq.fetch_add(1u, std::memory_order_acq_rel) + 1u;
        frame.seq = nextSeq;
        m_latest = std::move(frame);
        m_non3DStreak.store(0u, std::memory_order_release);
        m_active3D.store(m_latest.hasScene3D, std::memory_order_release);
        m_activeMenu.store(false, std::memory_order_release);
    }

    void publishMenuFrame(GpuSceneFrame &&frame)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const uint64_t nextSeq = m_seq.fetch_add(1u, std::memory_order_acq_rel) + 1u;
        frame.seq = nextSeq;
        frame.isMenuScene = true;
        m_latest = std::move(frame);
        m_nonMenuStreak.store(0u, std::memory_order_release);
        m_activeMenu.store(!m_latest.vertices.empty(), std::memory_order_release);
    }

    bool acquireLatest(uint64_t &inOutLastSeq, GpuSceneFrame &outFrame)
    {
        const uint64_t curSeq = m_seq.load(std::memory_order_acquire);
        if (curSeq == 0u || curSeq == inOutLastSeq)
            return false;
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_latest.seq == inOutLastSeq || (!m_latest.hasScene3D && !m_latest.isMenuScene))
            return false;
        outFrame = m_latest;
        inOutLastSeq = m_latest.seq;
        return true;
    }

    uint64_t latestSeq() const noexcept
    {
        return m_seq.load(std::memory_order_acquire);
    }

private:
    std::atomic<bool> m_enabled{false};
    std::atomic<bool> m_active3D{false};
    std::atomic<bool> m_activeMenu{false};
    std::atomic<bool> m_menuGpuEnabled{false};
    std::atomic<int> m_scaleFactor{4};
    std::atomic<uint64_t> m_seq{0u};
    std::atomic<uint32_t> m_non3DStreak{0u};
    std::atomic<uint32_t> m_nonMenuStreak{0u};
    std::atomic<uint64_t> m_texCacheEpoch{1u};
    std::mutex m_mutex;
    GpuSceneFrame m_latest{};
    std::mutex m_texMutex;
    std::vector<GpuTexSnapshot> m_pendingTexUploads;
    std::unordered_map<uint64_t, size_t> m_pendingTexIndex;
};

} // namespace gs_gpu
