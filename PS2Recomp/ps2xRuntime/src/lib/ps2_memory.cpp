#include "runtime/ps2_memory.h"
#include "runtime/ps2_address.h"
#include "runtime/gs/gs_frontend.h"
#include "ps2_log.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <algorithm>
#include <string>
#include <array>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>


namespace ps2_vif1_stall
{
    struct StallCursor
    {
        const PS2Memory *owner = nullptr;
        size_t readOffset = 0u;
        bool inPlaceResume = false;
    };

    namespace
    {
        std::mutex g_stallCursorMutex;
        std::unordered_map<const PS2Memory *, std::unique_ptr<StallCursor>> g_stallCursors;
        std::unordered_map<const PS2Memory *, int> g_interruptHandlerDepth;
        std::unordered_map<const PS2Memory *, bool> g_vif1DeferredResume;
        thread_local const PS2Memory *t_lastOwner = nullptr;
        thread_local StallCursor *t_lastCursor = nullptr;
    }

    StallCursor &cursorFor(const PS2Memory *mem) noexcept
    {
        if (t_lastOwner == mem && t_lastCursor != nullptr)
            return *t_lastCursor;
        std::lock_guard<std::mutex> lock(g_stallCursorMutex);
        auto &slot = g_stallCursors[mem];
        if (!slot)
        {
            slot = std::make_unique<StallCursor>();
            slot->owner = mem;
        }
        t_lastOwner = mem;
        t_lastCursor = slot.get();
        return *t_lastCursor;
    }

    void resetFor(const PS2Memory *mem) noexcept
    {
        StallCursor &sc = cursorFor(mem);
        sc.readOffset = 0u;
        sc.inPlaceResume = false;
        std::lock_guard<std::mutex> lock(g_stallCursorMutex);
        g_interruptHandlerDepth.erase(mem);
        g_vif1DeferredResume.erase(mem);
    }

    void enterInterruptHandler(const PS2Memory *mem) noexcept
    {
        std::lock_guard<std::mutex> lock(g_stallCursorMutex);
        ++g_interruptHandlerDepth[mem];
    }

    void leaveInterruptHandler(const PS2Memory *mem) noexcept
    {
        std::lock_guard<std::mutex> lock(g_stallCursorMutex);
        auto it = g_interruptHandlerDepth.find(mem);
        if (it != g_interruptHandlerDepth.end() && it->second > 0)
            --it->second;
    }

    void setInInterruptHandler(const PS2Memory *mem, bool active) noexcept
    {
        std::lock_guard<std::mutex> lock(g_stallCursorMutex);
        if (active)
            g_interruptHandlerDepth[mem] = 1;
        else
            g_interruptHandlerDepth.erase(mem);
    }

    bool isInInterruptHandler(const PS2Memory *mem) noexcept
    {
        std::lock_guard<std::mutex> lock(g_stallCursorMutex);
        auto it = g_interruptHandlerDepth.find(mem);
        return it != g_interruptHandlerDepth.end() && it->second > 0;
    }

    void markDeferredVif1Resume(const PS2Memory *mem, bool pending) noexcept
    {
        std::lock_guard<std::mutex> lock(g_stallCursorMutex);
        if (pending)
            g_vif1DeferredResume[mem] = true;
        else
            g_vif1DeferredResume.erase(mem);
    }

    bool hasDeferredVif1Resume(const PS2Memory *mem) noexcept
    {
        std::lock_guard<std::mutex> lock(g_stallCursorMutex);
        auto it = g_vif1DeferredResume.find(mem);
        return it != g_vif1DeferredResume.end() && it->second;
    }

    struct SyncTraceEntry
    {
        uint32_t seq;
        uint32_t kind;
        uint32_t a;
        uint32_t b;
        uint32_t c;
    };
    static SyncTraceEntry g_syncTrace[32]{};
    static uint32_t g_syncTraceSeq = 0u;

    void recordSyncEvent(uint32_t kind, uint32_t a, uint32_t b, uint32_t c) noexcept
    {
        const uint32_t idx = g_syncTraceSeq++;
        g_syncTrace[idx & 31u] = {idx, kind, a, b, c};
    }

    void dumpSyncEvents(std::ostream &os)
    {
        static const char *const kNames[] = {"?", "D1_KICK", "D2_KICK", "VIF1_IRQ", "VIF1_STC", "D1_DONE", "D2_DONE", "VIF1_RES"};
        const uint32_t total = std::min<uint32_t>(g_syncTraceSeq, 32u);
        os << "[GT3-SYNC-RING] total=" << g_syncTraceSeq << "\n";
        for (uint32_t i = 0u; i < total; ++i)
        {
            const auto &e = g_syncTrace[(g_syncTraceSeq - total + i) & 31u];
            const char *nm = (e.kind < 8u) ? kNames[e.kind] : "?";
            os << "  #" << e.seq << " " << nm
               << " a=0x" << std::hex << e.a
               << " b=0x" << e.b
               << " c=0x" << e.c << std::dec << "\n";
        }
    }

    struct InterruptHandlerScope
    {
        const PS2Memory *mem;
        explicit InterruptHandlerScope(const PS2Memory *m) noexcept : mem(m)
        {
            if (mem)
                enterInterruptHandler(mem);
        }
        ~InterruptHandlerScope() noexcept
        {
            if (mem)
                leaveInterruptHandler(mem);
        }
    };

    void eraseFor(const PS2Memory *mem) noexcept
    {
        if (t_lastOwner == mem)
        {
            t_lastOwner = nullptr;
            t_lastCursor = nullptr;
        }
        std::lock_guard<std::mutex> lock(g_stallCursorMutex);
        g_stallCursors.erase(mem);
        g_interruptHandlerDepth.erase(mem);
        g_vif1DeferredResume.erase(mem);
    }
}

namespace
{
    std::mutex g_gsIrqMutex;
    std::unordered_map<const std::atomic<uint64_t> *, bool> g_gsIrqAsserted;
    std::atomic<const void *> g_lastGsIrqPtr{nullptr};
    std::atomic<bool> g_lastGsIrqAssertedBit{false};

    thread_local std::vector<std::vector<uint8_t>> t_dmacChainPool;
    constexpr size_t kMaxDmacChainPoolBuffers = 64;
    constexpr size_t kMaxDmacChainPoolBytes = 4u * 1024u * 1024u;

    inline std::vector<uint8_t> acquireDmacChainBuffer()
    {
        if (!t_dmacChainPool.empty())
        {
            std::vector<uint8_t> buf = std::move(t_dmacChainPool.back());
            t_dmacChainPool.pop_back();
            buf.clear();
            return buf;
        }
        return {};
    }

    inline void releaseDmacChainBuffer(std::vector<uint8_t> buf)
    {
        if (buf.capacity() > 0 &&
            buf.capacity() <= kMaxDmacChainPoolBytes &&
            t_dmacChainPool.size() < kMaxDmacChainPoolBuffers)
        {
            buf.clear();
            t_dmacChainPool.push_back(std::move(buf));
        }
    }

    template <typename Map>
    inline uint32_t readIoOrZero(const Map &regs, uint32_t address)
    {
        const auto it = regs.find(address);
        return (it != regs.end()) ? it->second : 0u;
    }

    template <typename MapT>
    inline uint32_t readIoRegFast(const MapT &ioRegisters, uint32_t addr)
    {
        const auto it = ioRegisters.find(addr);
        return (it != ioRegisters.end()) ? it->second : 0u;
    }

    const bool kTraceIpuBufferWrites = (std::getenv("GT3_TRACE_IPU_BUFFER_WRITES") != nullptr);
    const bool kTraceIpuBdecInput = (std::getenv("GT3_TRACE_IPU_BDEC_INPUT") != nullptr);
    const bool kTraceIpuDma3All = (std::getenv("GT3_TRACE_IPU_DMA3_ALL") != nullptr);
    const bool kTraceIpuBdecCoeffs = (std::getenv("GT3_TRACE_IPU_BDEC_COEFFICIENTS") != nullptr);
    const bool kTraceIpu = (std::getenv("GT3_TRACE_IPU") != nullptr);

    inline bool traceIpuBufferWritesEnabled() { return kTraceIpuBufferWrites; }
    inline bool traceIpuBdecInputEnabled() { return kTraceIpuBdecInput; }
    inline bool traceIpuDma3AllEnabled() { return kTraceIpuDma3All; }
    inline bool traceIpuBdecCoeffsEnabled() { return kTraceIpuBdecCoeffs; }
    inline bool traceIpuEnabled() { return kTraceIpu; }

    inline void traceScratchpadDmaWrite(uint32_t channelBase, uint32_t address, const uint8_t *data, size_t size)
    {
        if (!traceIpuBufferWritesEnabled() || !data || size == 0u)
            return;
        const uint64_t end = static_cast<uint64_t>(address) + size;
        if (address >= 0x00AC8300u || end <= 0x00AC7300u)
            return;
        static std::atomic<uint32_t> traced{0u};
        if (traced.fetch_add(1u, std::memory_order_relaxed) >= 128u)
            return;
        const uint32_t sample = address < 0x00AC7300u ? 0x00AC7300u : address;
        const size_t sampleBytes = std::min<size_t>(32u, static_cast<size_t>(end - sample));
        std::fprintf(stderr, "[GT3-IPU-SPR-DMA-WRITE] ch=0x%08x dest=0x%08x size=%zu sample=0x%08x data=",
                     channelBase, address, size, sample);
        for (size_t i = 0u; i < sampleBytes; ++i)
            std::fprintf(stderr, "%s%02x", i == 0u ? "" : ",", data[sample - address + i]);
        std::fprintf(stderr, "\n");
    }

    inline void traceIpuInputBufferWrite(uint32_t address, uint32_t physAddr, const uint8_t *data, size_t size)
    {
        if (!traceIpuBufferWritesEnabled() || physAddr < 0x00AC7300u || physAddr >= 0x00AC8300u)
            return;

        static uint32_t tracedWrites = 0u;
        if (tracedWrites >= 1024u)
            return;
        const uint32_t index = tracedWrites++;
        std::fprintf(stderr, "[GT3-IPU-BUFFER-WRITE] n=%u addr=0x%08x phys=0x%08x size=%zu data=",
                     index, address, physAddr, size);
        const size_t preview = std::min<size_t>(size, 16u);
        for (size_t i = 0u; i < preview; ++i)
            std::fprintf(stderr, "%s%02x", i == 0u ? "" : ",", data[i]);
        std::fputc('\n', stderr);
    }

    inline void traceIpuDma3OutputWrite(uint32_t address, const uint8_t *data, size_t size)
    {
        if (!traceIpuBufferWritesEnabled() || !data || size == 0u)
            return;
        const uint64_t end = static_cast<uint64_t>(address) + size;
        if (address >= 0x00AC8300u || end <= 0x00AC7300u)
            return;
        static std::atomic<uint32_t> traced{0u};
        if (traced.fetch_add(1u, std::memory_order_relaxed) >= 128u)
            return;
        const uint32_t sample = address < 0x00AC7300u ? 0x00AC7300u : address;
        const size_t sampleBytes = std::min<size_t>(32u, static_cast<size_t>(end - sample));
        std::fprintf(stderr, "[GT3-IPU-DMA3-OUTPUT-WRITE] dest=0x%08x size=%zu sample=0x%08x data=",
                     address, size, sample);
        for (size_t i = 0u; i < sampleBytes; ++i)
            std::fprintf(stderr, "%s%02x", i == 0u ? "" : ",", data[sample - address + i]);
        std::fprintf(stderr, "\n");
    }

    inline void inRange(uint32_t offset, size_t bytes, size_t regionSize, const char *op, uint32_t address)
    {
        if (static_cast<uint64_t>(offset) + static_cast<uint64_t>(bytes) > static_cast<uint64_t>(regionSize))
        {
            throw std::runtime_error(std::string(op) + " out-of-bounds at address: 0x" + std::to_string(address));
        }
    }

    template <typename T>
    inline T loadScalar(const uint8_t *base, uint32_t offset, size_t regionSize, const char *op, uint32_t address)
    {
        inRange(offset, sizeof(T), regionSize, op, address);
        T value{};
        std::memcpy(&value, base + offset, sizeof(T));
        return value;
    }

    template <typename T>
    inline void storeScalar(uint8_t *base, uint32_t offset, size_t regionSize, T value, const char *op, uint32_t address)
    {
        inRange(offset, sizeof(T), regionSize, op, address);
        std::memcpy(base + offset, &value, sizeof(T));
    }

    inline bool isGsPrivReg(uint32_t addr)
    {
        return Ps2AddressInRange(addr, PS2_GS_PRIV_REG_BASE, PS2_GS_PRIV_REG_SIZE);
    }

    inline bool isIoRegister(uint32_t addr)
    {
        return Ps2AddressInRange(addr, PS2_IO_BASE, PS2_IO_SIZE);
    }

    inline uint64_t *gsRegPtr(GSRegisters &gs, uint32_t addr)
    {
        // Support both 64-bit base offsets and +4 dword aliases.
        uint32_t off = (addr - PS2_GS_PRIV_REG_BASE) & ~0x7u;
        switch (off)
        {
        case 0x0000:
            return &gs.pmode;
        case 0x0010:
            return &gs.smode1;
        case 0x0020:
            return &gs.smode2;
        case 0x0030:
            return &gs.srfsh;
        case 0x0040:
            return &gs.synch1;
        case 0x0050:
            return &gs.synch2;
        case 0x0060:
            return &gs.syncv;
        case 0x0070:
            return &gs.dispfb1;
        case 0x0080:
            return &gs.display1;
        case 0x0090:
            return &gs.dispfb2;
        case 0x00A0:
            return &gs.display2;
        case 0x00B0:
            return &gs.extbuf;
        case 0x00C0:
            return &gs.extdata;
        case 0x00D0:
            return &gs.extwrite;
        case 0x00E0:
            return &gs.bgcolor;
        // CSR (offset 0x1000) is intentionally not handled here: it is
        // std::atomic<uint64_t> and no longer converts to uint64_t*. Callers must
        // check for offset 0x1000 themselves and go through writeCsrHalf/
        // writeCsrFull/gs.csr.load() instead of gsRegPtr().
        case 0x1010:
            return &gs.imr;
        case 0x1040:
            return &gs.busdir;
        case 0x1080:
            return &gs.siglblid;
        default:
            return nullptr;
        }
    }

    constexpr uint32_t kGsCsrRegOffset = 0x1000u;

    inline uint64_t readGsCsr(const GSRegisters &gs)
    {
        uint64_t val = gs.csr.load(std::memory_order_relaxed);
        const uint64_t field = (gs.vsyncTick.load(std::memory_order_relaxed) & 1ull);
        // On PS2 GS:
        // Bit 12: NFIELD (inverse of FIELD)
        // Bit 13: FIELD (0 = EVEN, 1 = ODD)
        // Bits 16-23: REV (0x20)
        // Bits 24-31: ID (0x54)
        val &= ~0xFFFFF000ull;
        val |= (field << 13u);
        val |= ((!field) << 12u);
        val |= 0x54200000ull;
        return val;
    }

    // Atomically apply a 32-bit write to one half (off=0 low dword, off=4 high
    // dword) of the GS CSR register. Bits 0..4 of the low dword (SIGNAL, FINISH,
    // HSINT, VSINT, EDWINT) are write-one-to-clear status bits. Bits 8..9 are
    // command bits (FLUSH, RESET). Bits 12..31 and high dword are read-only hardware
    // status and cannot be modified by guest software.
    inline void writeCsrHalf(std::atomic<uint64_t> &csr, uint32_t off, uint32_t value)
    {
        constexpr uint32_t kW1cMask = 0x1Fu;
        constexpr uint32_t kWritableCmdMask = 0x300u;
        if (off != 0u)
        {
            return;
        }
        uint64_t expected = csr.load(std::memory_order_relaxed);
        uint64_t desired;
        do
        {
            uint32_t oldLow = static_cast<uint32_t>(expected & 0xFFFFFFFFull);
            uint32_t newLow = oldLow;
            newLow &= ~(value & kW1cMask);
            newLow = (newLow & ~kWritableCmdMask) | (value & kWritableCmdMask);
            desired = (expected & 0xFFFFFFFF00000000ull) | static_cast<uint64_t>(newLow);
        } while (!csr.compare_exchange_weak(expected, desired, std::memory_order_acq_rel));
        if ((value & kW1cMask) != 0u)
        {
            std::lock_guard<std::mutex> lock(g_gsIrqMutex);
            g_gsIrqAsserted[&csr] = false;
            if (g_lastGsIrqPtr.load(std::memory_order_acquire) == &csr)
            {
                g_lastGsIrqAssertedBit.store(false, std::memory_order_release);
            }
        }
    }

    // Full 64-bit CSR write: delegates low dword to writeCsrHalf; high dword is read-only.
    inline void writeCsrFull(std::atomic<uint64_t> &csr, uint64_t value)
    {
        writeCsrHalf(csr, 0u, static_cast<uint32_t>(value & 0xFFFFFFFFull));
    }

    constexpr std::array<uint32_t, 4> kEeTimerBases = {
        0x10000000u,
        0x10000800u,
        0x10001000u,
        0x10001800u,
    };
    constexpr uint32_t kEeTimerCountOffset = 0x00u;
    constexpr uint32_t kEeTimerModeOffset = 0x10u;
    constexpr uint32_t kEeTimerCompareOffset = 0x20u;
    constexpr uint32_t kEeTimerHoldOffset = 0x30u;
    constexpr uint32_t kEeTimerModeClksMask = 0x3u;
    constexpr uint32_t kEeTimerModeConfigMask = 0x3FFu;
    constexpr uint32_t kEeTimerModeStatusMask = 0xC00u;
    constexpr uint32_t kEeTimerModeZret = 1u << 6;
    constexpr uint32_t kEeTimerModeCue = 1u << 7;
    constexpr uint32_t kEeTimerModeCmpe = 1u << 8;
    constexpr uint32_t kEeTimerModeOvfe = 1u << 9;
    constexpr uint32_t kEeTimerModeEquf = 1u << 10;
    constexpr uint32_t kEeTimerModeOvff = 1u << 11;
    constexpr uint64_t kEeClockHz = 294912000ull;
    constexpr std::array<uint64_t, 4> kEeTimerClockHz = {
        147456000ull,
        9216000ull,
        576000ull,
        15734ull,
    };

    inline bool decodeEeTimerRegister(uint32_t address, size_t &timerIndex, uint32_t &offset)
    {
        for (size_t index = 0; index < kEeTimerBases.size(); ++index)
        {
            const uint32_t candidateOffset = address - kEeTimerBases[index];
            if (candidateOffset == kEeTimerCountOffset ||
                candidateOffset == kEeTimerModeOffset ||
                candidateOffset == kEeTimerCompareOffset ||
                (index < 2u && candidateOffset == kEeTimerHoldOffset))
            {
                timerIndex = index;
                offset = candidateOffset;
                return true;
            }
        }
        return false;
    }

    constexpr uint64_t ticksUntilMatch(uint32_t count, uint32_t target)
    {
        const uint32_t distance = (target - count) & 0xFFFFu;
        return distance == 0u ? 0x10000ull : static_cast<uint64_t>(distance);
    }

    struct DmaTagView
    {
        uint16_t qwc = 0;
        uint8_t id = 0;
        bool irq = false;
        uint32_t addr = 0;
        uint32_t upper = 0;
    };

    inline DmaTagView decodeDmaTag(uint64_t tag)
    {
        DmaTagView out{};
        out.qwc = static_cast<uint16_t>(tag & 0xFFFFu);
        out.id = static_cast<uint8_t>((tag >> 28u) & 0x7u);
        out.irq = ((tag >> 31u) & 0x1ull) != 0ull;
        out.addr = static_cast<uint32_t>((tag >> 32u) & 0x7FFFFFFFu);
        out.upper = static_cast<uint32_t>((tag >> 16u) & 0xFFFFu);
        return out;
    }

    inline uint32_t gifTagNloop(uint64_t tagLo)
    {
        return static_cast<uint32_t>(tagLo & 0x7FFFu);
    }

    inline uint8_t gifTagFlg(uint64_t tagLo)
    {
        return static_cast<uint8_t>((tagLo >> 58u) & 0x3u);
    }

    inline uint32_t gifTagNreg(uint64_t tagLo)
    {
        uint32_t nreg = static_cast<uint32_t>((tagLo >> 60u) & 0xFu);
        return nreg == 0u ? 16u : nreg;
    }

    struct IpuQwRing
    {
        std::vector<std::array<uint8_t, 16>> storage;
        size_t head = 0u;
        size_t count = 0u;

        bool empty() const noexcept { return count == 0u; }
        size_t size() const noexcept { return count; }
        void clear() noexcept
        {
            head = 0u;
            count = 0u;
        }

        std::array<uint8_t, 16> &front() noexcept { return storage[head]; }
        const std::array<uint8_t, 16> &front() const noexcept { return storage[head]; }

        std::array<uint8_t, 16> &operator[](size_t i) noexcept
        {
            return storage[(head + i) & (storage.size() - 1u)];
        }
        const std::array<uint8_t, 16> &operator[](size_t i) const noexcept
        {
            return storage[(head + i) & (storage.size() - 1u)];
        }

#if defined(_MSC_VER)
        __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
        __attribute__((noinline))
#endif
        void growToFit(size_t needed)
        {
            size_t newCap = storage.empty() ? 512u : storage.size();
            while (newCap < needed)
                newCap *= 2u;
            std::vector<std::array<uint8_t, 16>> next(newCap);
            if (count > 0u)
            {
                const size_t cap = storage.size();
                const size_t first = std::min(count, cap - head);
                std::memcpy(next.data(), storage.data() + head, first * 16u);
                if (first < count)
                    std::memcpy(next.data() + first, storage.data(), (count - first) * 16u);
            }
            storage.swap(next);
            head = 0u;
        }

        inline void ensureFree(size_t extra)
        {
            if (count + extra > storage.size())
                growToFit(count + extra);
        }

        inline void push_back(const std::array<uint8_t, 16> &qw)
        {
            if (count >= storage.size())
                growToFit(count + 1u);
            storage[(head + count) & (storage.size() - 1u)] = qw;
            ++count;
        }

        inline void pushBytes(const uint8_t *src, size_t qwc)
        {
            if (qwc == 0u)
                return;
            ensureFree(qwc);
            const size_t cap = storage.size();
            const size_t mask = cap - 1u;
            const size_t tail = (head + count) & mask;
            const size_t first = std::min(qwc, cap - tail);
            std::memcpy(storage[tail].data(), src, first * 16u);
            if (first < qwc)
                std::memcpy(storage[0].data(), src + first * 16u, (qwc - first) * 16u);
            count += qwc;
        }

        inline void pop_front() noexcept
        {
            if (count == 0u)
                return;
            head = (head + 1u) & (storage.size() - 1u);
            --count;
        }

        inline void pop_front_n(size_t n) noexcept
        {
            const size_t drop = std::min(n, count);
            if (drop == 0u)
                return;
            head = (head + drop) & (storage.size() - 1u);
            count -= drop;
        }

        inline void drainBytes(uint8_t *dst, size_t qwc) noexcept
        {
            const size_t take = std::min(qwc, count);
            if (take == 0u)
                return;
            const size_t cap = storage.size();
            const size_t first = std::min(take, cap - head);
            std::memcpy(dst, storage[head].data(), first * 16u);
            if (first < take)
                std::memcpy(dst + first * 16u, storage[0].data(), (take - first) * 16u);
            pop_front_n(take);
        }
    };

    struct IpuState
    {
        IpuQwRing inFifo;
        IpuQwRing outFifo;
        uint32_t bitPos = 0;
        uint32_t ctrl = 0;
        uint32_t cmdResult = 0;
        uint32_t topResult = 0;
        uint32_t pendingCmd = 0;
        uint32_t pendingOutCommand = 0;
        uint32_t th0 = 0;
        uint32_t th1 = 0;
        bool cmdBusy = false;
        bool pendingFbApplied = false;
        bool dma4ChainNeedTag = false;
        bool regsClean = false;
        uint32_t pendingBytesDone = 0;
        uint32_t pendingMbcRemaining = 0;
        bool bdecCbpDecoded = false;
        uint32_t bdecCbp = 0x3Fu;
        uint32_t bdecBlockIdx = 0;
        bool bdecDcDecoded = false;
        uint32_t bdecCoeffIdx = 0;
        int16_t bdecDcPred[3]{};
        int16_t bdecBlocks[6][64]{};
        uint8_t iqm[2][64]{};
        uint16_t vqclut[16]{};
    };

    std::mutex g_ipuInstanceMapMutex;
    std::unordered_map<const PS2Memory *, IpuState> g_ipuStates;
    std::unordered_map<const PS2Memory *, std::vector<uint32_t>> g_intcCauseQueues;
    const PS2Memory *g_lastIpuSelf = nullptr;
    IpuState *g_lastIpuState = nullptr;

    inline IpuState &ipuFor(const PS2Memory *self)
    {
        if (g_lastIpuSelf == self && g_lastIpuState != nullptr)
        {
            return *g_lastIpuState;
        }
        std::lock_guard<std::mutex> lock(g_ipuInstanceMapMutex);
        IpuState &st = g_ipuStates[self];
        g_lastIpuSelf = self;
        g_lastIpuState = &st;
        return st;
    }

    std::atomic<uint32_t> g_pendingDmacQueueTotal{0u};
    std::atomic<uint32_t> g_pendingIntcQueueTotal{0u};
    const PS2Memory *g_lastIntcSelf = nullptr;
    std::vector<uint32_t> *g_lastIntcVec = nullptr;
    const PS2Memory *g_lastGifStatSelf = nullptr;
    uint32_t *g_lastGifStatPtr = nullptr;
    bool g_lastGifStatKnownAbsent = false;

    // Flat 64KB mirror of PS2_IO_BASE..PS2_IO_BASE+PS2_IO_SIZE kept outside PS2Memory
    // headers to avoid PCH rebuilds while replacing hash lookups on aligned MMIO regs.
    struct IoFastTable
    {
        static constexpr uint32_t kNumSlots = PS2_IO_SIZE / 4u;
        static constexpr uint32_t kPresentWords = (kNumSlots + 63u) / 64u;
        std::array<uint32_t, kNumSlots> values{};
        std::array<uint64_t, kPresentWords> present{};

        static inline bool inRange(uint32_t addr) noexcept
        {
            return ((addr - PS2_IO_BASE) < PS2_IO_SIZE) && ((addr & 3u) == 0u);
        }

        static inline uint32_t slotIndex(uint32_t addr) noexcept
        {
            return (addr - PS2_IO_BASE) >> 2u;
        }

        inline void clear() noexcept
        {
            values.fill(0u);
            present.fill(0ull);
        }

        inline uint32_t *findPtr(uint32_t addr) noexcept
        {
            if (!inRange(addr))
                return nullptr;
            const uint32_t idx = slotIndex(addr);
            if (((present[idx >> 6u] >> (idx & 63u)) & 1ull) == 0ull)
                return nullptr;
            return &values[idx];
        }

        inline uint32_t &slot(uint32_t addr) noexcept
        {
            const uint32_t idx = slotIndex(addr);
            present[idx >> 6u] |= (1ull << (idx & 63u));
            return values[idx];
        }

        inline uint32_t readOrZero(uint32_t addr) const noexcept
        {
            if (!inRange(addr))
                return 0u;
            const uint32_t idx = slotIndex(addr);
            return (((present[idx >> 6u] >> (idx & 63u)) & 1ull) != 0ull) ? values[idx] : 0u;
        }
    };

    std::unordered_map<const PS2Memory *, std::unique_ptr<IoFastTable>> g_ioTables;
    const PS2Memory *g_lastIoTableSelf = nullptr;
    IoFastTable *g_lastIoTablePtr = nullptr;

    inline IoFastTable &ioTableFor(const PS2Memory *self)
    {
        if (g_lastIoTableSelf == self && g_lastIoTablePtr != nullptr)
        {
            return *g_lastIoTablePtr;
        }
        std::lock_guard<std::mutex> lock(g_ipuInstanceMapMutex);
        auto &ptr = g_ioTables[self];
        if (!ptr)
        {
            ptr = std::make_unique<IoFastTable>();
        }
        g_lastIoTableSelf = self;
        g_lastIoTablePtr = ptr.get();
        return *ptr;
    }

    template <typename MapT>
    inline uint32_t *ioFindPtr(IoFastTable &io, MapT &fallback, uint32_t addr)
    {
        if (IoFastTable::inRange(addr))
            return io.findPtr(addr);
        auto it = fallback.find(addr);
        return (it != fallback.end()) ? &it->second : nullptr;
    }

    template <typename MapT>
    inline uint32_t &ioSlot(IoFastTable &io, MapT &fallback, uint32_t addr)
    {
        if (IoFastTable::inRange(addr))
            return io.slot(addr);
        return fallback[addr];
    }

    template <typename MapT>
    inline uint32_t ioReadOrZeroFast(const IoFastTable &io, const MapT &fallback, uint32_t addr)
    {
        if (IoFastTable::inRange(addr))
            return io.readOrZero(addr);
        return readIoOrZero(fallback, addr);
    }

#if defined(_MSC_VER)
    __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
    __attribute__((noinline))
#endif
    bool tryTranslateAddressSlow(PS2Memory *self, uint32_t virtualAddress, uint32_t &physOut) noexcept
    {
        try
        {
            physOut = self->translateAddress(virtualAddress);
            return true;
        }
        catch (const std::exception &)
        {
            return false;
        }
    }

    // Keep SEH try/catch out of hot DMA loops; only KSEG2/3 can miss TLB and throw.
    inline bool tryTranslateAddressFast(PS2Memory *self, uint32_t virtualAddress, uint32_t &physOut) noexcept
    {
        if (ps2IsScratchpadAddress(virtualAddress))
        {
            physOut = ps2ScratchpadOffset(virtualAddress);
            return true;
        }
        if (Ps2IsUncachedRamMirrorAddress(virtualAddress))
        {
            physOut = virtualAddress & PS2_RAM_MASK;
            return true;
        }
        if (Ps2IsKseg01Address(virtualAddress))
        {
            physOut = Ps2DirectMappedPhysicalAddress(virtualAddress);
            return true;
        }
        if (virtualAddress < 0x80000000u || !Ps2IsKseg23Address(virtualAddress))
        {
            physOut = virtualAddress;
            return true;
        }
        return tryTranslateAddressSlow(self, virtualAddress, physOut);
    }

    inline bool traceGsIrqEnabled() noexcept
    {
        static const bool enabled = (std::getenv("GT3_TRACE_GS_IRQ") != nullptr);
        return enabled;
    }

    inline std::vector<uint32_t> &intcCausesFor(const PS2Memory *self)
    {
        if (g_lastIntcSelf == self && g_lastIntcVec != nullptr)
        {
            return *g_lastIntcVec;
        }
        std::lock_guard<std::mutex> lock(g_ipuInstanceMapMutex);
        auto &vec = g_intcCauseQueues[self];
        g_lastIntcSelf = self;
        g_lastIntcVec = &vec;
        return vec;
    }

    inline void eraseIpuStateForInstance(const PS2Memory *self)
    {
        std::lock_guard<std::mutex> lock(g_ipuInstanceMapMutex);
        if (g_lastIpuSelf == self)
        {
            g_lastIpuSelf = nullptr;
            g_lastIpuState = nullptr;
        }
        if (g_lastIntcSelf == self)
        {
            g_lastIntcSelf = nullptr;
            g_lastIntcVec = nullptr;
        }
        if (g_lastGifStatSelf == self)
        {
            g_lastGifStatSelf = nullptr;
            g_lastGifStatPtr = nullptr;
            g_lastGifStatKnownAbsent = false;
        }
        if (g_lastIoTableSelf == self)
        {
            g_lastIoTableSelf = nullptr;
            g_lastIoTablePtr = nullptr;
        }
        g_ipuStates.erase(self);
        g_intcCauseQueues.erase(self);
        g_ioTables.erase(self);
    }

}

bool ps2MemoryHasPendingCompletions(const PS2Memory &memory) noexcept
{
    if (traceGsIrqEnabled() ||
        g_pendingDmacQueueTotal.load(std::memory_order_acquire) != 0u ||
        g_pendingIntcQueueTotal.load(std::memory_order_acquire) != 0u)
    {
        return true;
    }
    const auto &gsRegs = memory.gs();
    const uint32_t csr = static_cast<uint32_t>(gsRegs.csr.load(std::memory_order_acquire));
    const uint32_t pending = csr & ~(static_cast<uint32_t>(gsRegs.imr) >> 8u) & 0x1Fu;
    const bool pendingNow = pending != 0u;
    return g_lastGsIrqPtr.load(std::memory_order_acquire) != &gsRegs.csr ||
           pendingNow != g_lastGsIrqAssertedBit.load(std::memory_order_acquire);
}

bool ps2MemoryHasPendingDmacOrIntcCompletions() noexcept
{
    return g_pendingDmacQueueTotal.load(std::memory_order_acquire) != 0u ||
           g_pendingIntcQueueTotal.load(std::memory_order_acquire) != 0u;
}

// Helpers for GS VRAM addressing (PSMCT32 path).
static inline uint32_t gs_vram_offset(uint32_t basePage, uint32_t x, uint32_t y, uint32_t fbw)
{
    // basePage is in 2048-byte units; fbw is in blocks of 64 pixels.
    uint32_t strideBytes = fbw * 64 * 4;
    return basePage * 2048 + y * strideBytes + x * 4;
}

PS2Memory::PS2Memory()
    : m_rdram(nullptr), m_scratchpad(nullptr), iop_ram(nullptr), m_seenGifCopy(false), m_gsVRAM(nullptr)
{
    ps2SetScratchpadHostPtr(nullptr);
}

PS2Memory::~PS2Memory()
{
    {
        std::lock_guard<std::mutex> lock(g_gsIrqMutex);
        g_gsIrqAsserted.erase(&gs_regs.csr);
        if (g_lastGsIrqPtr.load(std::memory_order_relaxed) == &gs_regs.csr)
        {
            g_lastGsIrqPtr.store(nullptr, std::memory_order_relaxed);
            g_lastGsIrqAssertedBit.store(false, std::memory_order_relaxed);
        }
    }
    if (m_rdram)
    {
        delete[] m_rdram;
        m_rdram = nullptr;
    }

    if (m_scratchpad)
    {
        ps2SetScratchpadHostPtr(nullptr);
        delete[] m_scratchpad;
        m_scratchpad = nullptr;
    }

    if (m_gsVRAM)
    {
        delete[] m_gsVRAM;
        m_gsVRAM = nullptr;
    }

    if (m_vu1Code)
    {
        delete[] m_vu1Code;
        m_vu1Code = nullptr;
    }
    if (m_vu1Data)
    {
        delete[] m_vu1Data;
        m_vu1Data = nullptr;
    }
    if (m_vu0Code)
    {
        delete[] m_vu0Code;
        m_vu0Code = nullptr;
    }
    if (m_vu0Data)
    {
        delete[] m_vu0Data;
        m_vu0Data = nullptr;
    }

    if (iop_ram)
    {
        delete[] iop_ram;
        iop_ram = nullptr;
    }
    eraseIpuStateForInstance(this);
    ps2_vif1_stall::eraseFor(this);
}

bool PS2Memory::initialize(size_t ramSize)
{
    auto cleanup = [this]()
    {
        delete[] m_rdram;
        delete[] m_scratchpad;
        delete[] iop_ram;
        delete[] m_gsVRAM;
        delete[] m_vu0Code;
        delete[] m_vu0Data;
        delete[] m_vu1Code;
        delete[] m_vu1Data;
        m_rdram = nullptr;
        m_scratchpad = nullptr;
        ps2SetScratchpadHostPtr(nullptr);
        iop_ram = nullptr;
        m_gsVRAM = nullptr;
        m_vu0Code = nullptr;
        m_vu0Data = nullptr;
        m_vu1Code = nullptr;
        m_vu1Data = nullptr;
    };

    cleanup();
    {
        std::lock_guard<std::mutex> lock(g_gsIrqMutex);
        g_gsIrqAsserted[&gs_regs.csr] = false;
        g_lastGsIrqPtr.store(&gs_regs.csr, std::memory_order_relaxed);
        g_lastGsIrqAssertedBit.store(false, std::memory_order_relaxed);
    }
    m_seenGifCopy = false;
    m_dmaStartCount.store(0, std::memory_order_relaxed);
    m_gifCopyCount.store(0, std::memory_order_relaxed);
    m_gsWriteCount.store(0, std::memory_order_relaxed);
    m_vifWriteCount.store(0, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(m_completedDmacMutex);
        if (!m_completedDmacCauses.empty())
        {
            g_pendingDmacQueueTotal.fetch_sub(static_cast<uint32_t>(m_completedDmacCauses.size()),
                                              std::memory_order_relaxed);
            m_completedDmacCauses.clear();
        }
        auto &intcVec = intcCausesFor(this);
        if (!intcVec.empty())
        {
            g_pendingIntcQueueTotal.fetch_sub(static_cast<uint32_t>(intcVec.size()),
                                              std::memory_order_relaxed);
            intcVec.clear();
        }
    }
    m_codeRegions.clear();
    m_path3Masked = false;
    m_path3MaskedFifo.clear();
    m_vif1PendingDirectQwc = 0u;
    m_vif1PendingDirectHl = false;
    m_vif1PendingDirectData.clear();
    m_vif1PendingPath2ImageQwc = 0u;
    m_vif1PendingPath2DirectHl = false;
    m_vif1PartialCmdData.clear();
    m_vif1PartialCmdExpectedBytes = 0u;
    m_vif1StalledData.clear();
    ps2_vif1_stall::resetFor(this);
    m_vif1DmacPendingCompletion = false;
    for (auto &p : m_pendingGifTransfers)
        releaseDmacChainBuffer(std::move(p.chainData));
    m_pendingGifTransfers.clear();
    m_pendingVif0Transfers.clear();
    m_pendingVif1Transfers.clear();
    resetEeTimers();
    resetIpuState();

    try
    {
        // Allocate main RAM
        m_rdram = new uint8_t[ramSize];
        std::memset(m_rdram, 0, ramSize);

        // Allocate scratchpad
        m_scratchpad = new uint8_t[PS2_SCRATCHPAD_SIZE];
        std::memset(m_scratchpad, 0, PS2_SCRATCHPAD_SIZE);
        ps2SetScratchpadHostPtr(m_scratchpad);

        // Initialize EE TLB entries (R5900 has 48 entries).
        m_tlbEntries.assign(48, TLBEntry{0, 0, 0, false});

        // Allocate IOP RAM
        iop_ram = new uint8_t[2 * 1024 * 1024]; // 2MB

        // Initialize IOP RAM with zeros
        std::memset(iop_ram, 0, 2 * 1024 * 1024);

        // Initialize I/O registers
        m_ioRegisters.clear();
        ioTableFor(this).clear();
        if (g_lastGifStatSelf == this)
        {
            g_lastGifStatSelf = nullptr;
            g_lastGifStatPtr = nullptr;
            g_lastGifStatKnownAbsent = false;
        }

        // Initialize GS registers
        memset(&gs_regs, 0, sizeof(gs_regs));
        // memset zero-fills std::atomic<uint64_t>::csr's bytes, which is not itself
        // a guaranteed-valid atomic store; make the zero-initialization explicit.
        gs_regs.csr.store(0);
        gs_regs.dispfb1 = (0ULL << 0) | (10ULL << 9) | (0ULL << 15) | (0ULL << 32) | (0ULL << 43);
        gs_regs.display1 = (0ULL << 0) | (0ULL << 12) | (0ULL << 23) | (0ULL << 27) | (639ULL << 32) | (447ULL << 44);
        gs_regs.dispfb2 = gs_regs.dispfb1;
        gs_regs.display2 = gs_regs.display1;

        // Allocate GS VRAM (4MB)
        m_gsVRAM = new uint8_t[PS2_GS_VRAM_SIZE];
        std::memset(m_gsVRAM, 0, PS2_GS_VRAM_SIZE);

        m_vu0Code = new uint8_t[PS2_VU0_CODE_SIZE];
        m_vu0Data = new uint8_t[PS2_VU0_DATA_SIZE];
        std::memset(m_vu0Code, 0, PS2_VU0_CODE_SIZE);
        std::memset(m_vu0Data, 0, PS2_VU0_DATA_SIZE);

        m_vu1Code = new uint8_t[PS2_VU1_CODE_SIZE];
        m_vu1Data = new uint8_t[PS2_VU1_DATA_SIZE];
        std::memset(m_vu1Code, 0, PS2_VU1_CODE_SIZE);
        std::memset(m_vu1Data, 0, PS2_VU1_DATA_SIZE);
        markVU0CodeModified();
        markVU1CodeModified();

        // Initialize VIF registers
        memset(&vif0_regs, 0, sizeof(vif0_regs));
        memset(&vif1_regs, 0, sizeof(vif1_regs));

        // Initialize DMA registers
        memset(dma_regs, 0, sizeof(dma_regs));

        return true;
    }
    catch (const std::exception &e)
    {
        std::cerr << "Error initializing PS2 memory: " << e.what() << std::endl;
        cleanup();
        return false;
    }
}

void PS2Memory::resetEeTimers() noexcept
{
    m_eeTimers = {};
}

uint32_t PS2Memory::advanceEeTimers(uint64_t eeCycles) noexcept
{
    if (eeCycles == 0u)
    {
        return 0u;
    }

    constexpr uint32_t kGifStat = 0x10003020u;
    constexpr uint32_t kGifFqcMask = 0x1F000000u;
    if (g_lastGifStatSelf == this && g_lastGifStatPtr != nullptr)
    {
        if ((*g_lastGifStatPtr & kGifFqcMask) != 0u)
            *g_lastGifStatPtr &= ~kGifFqcMask;
    }
    else
    {
        if (uint32_t *gifStatPtr = ioFindPtr(ioTableFor(this), m_ioRegisters, kGifStat))
        {
            g_lastGifStatSelf = this;
            g_lastGifStatPtr = gifStatPtr;
            g_lastGifStatKnownAbsent = false;
            *gifStatPtr &= ~kGifFqcMask;
        }
    }

    uint32_t interruptMask = 0u;
    const bool subSecond = eeCycles < kEeClockHz;
    const uint64_t wholeSeconds = subSecond ? 0ull : (eeCycles / kEeClockHz);
    const uint64_t remainingCycles = subSecond ? eeCycles : (eeCycles % kEeClockHz);
    for (size_t index = 0; index < m_eeTimers.size(); ++index)
    {
        EeTimer &timer = m_eeTimers[index];
        if ((timer.mode & kEeTimerModeCue) == 0u)
        {
            continue;
        }

        const uint32_t clks = timer.mode & kEeTimerModeClksMask;
        const uint64_t clockHz = kEeTimerClockHz[clks];
        uint64_t ticks = 0u;
        if (subSecond && clks == 0u)
        {
            constexpr uint64_t kBusHz = 147456000ull; // kEeClockHz / 2
            uint64_t remAfter = timer.clockRemainder;
            uint64_t remUnits = 0u;
            if (remAfter >= kBusHz)
            {
                remAfter -= kBusHz;
                remUnits = 1u;
            }
            const uint64_t totalUnits = remainingCycles + remUnits;
            ticks = totalUnits >> 1u;
            timer.clockRemainder = ((totalUnits & 1u) ? kBusHz : 0ull) + remAfter;
            if (ticks == 0u)
            {
                continue;
            }
        }
        else if (subSecond && clks < 3u)
        {
            const uint64_t unit = (clks == 1u) ? 9216000ull : 576000ull;
            const uint64_t shift = (clks == 1u) ? 5u : 9u;
            const uint64_t remUnits = (clks == 1u) ? (timer.clockRemainder / 9216000ull) : (timer.clockRemainder / 576000ull);
            const uint64_t remMod = timer.clockRemainder - remUnits * unit;
            const uint64_t totalUnits = remainingCycles + remUnits;
            const uint64_t unitTicks = totalUnits >> shift;
            const uint64_t remAfter = (totalUnits - (unitTicks << shift)) * unit + remMod;
            if (remAfter >= kEeClockHz)
            {
                ticks = unitTicks + 1u;
                timer.clockRemainder = remAfter - kEeClockHz;
            }
            else
            {
                ticks = unitTicks;
                timer.clockRemainder = remAfter;
            }
            if (ticks == 0u)
            {
                continue;
            }
        }
        else
        {
            const uint64_t scaled = remainingCycles * clockHz + timer.clockRemainder;
            if (subSecond && scaled < kEeClockHz)
            {
                timer.clockRemainder = scaled;
                continue;
            }
            ticks = wholeSeconds * clockHz + scaled / kEeClockHz;
            timer.clockRemainder = scaled % kEeClockHz;
            if (ticks == 0u)
            {
                continue;
            }
        }

        const uint32_t oldCount = timer.count & 0xFFFFu;
        const uint32_t compare = timer.compare & 0xFFFFu;
        const uint64_t compareDistance = ticksUntilMatch(oldCount, compare);
        const uint64_t overflowDistance = 0x10000ull - oldCount;
        const bool zeroReturn = (timer.mode & kEeTimerModeZret) != 0u;
        const bool compareReached = ticks >= compareDistance;
        bool overflowReached = false;

        if (zeroReturn)
        {
            overflowReached = ticks >= overflowDistance && overflowDistance <= compareDistance;
            if (compareReached)
            {
                const uint64_t remaining = ticks - compareDistance;
                timer.count = compare == 0u
                                  ? static_cast<uint32_t>(remaining & 0xFFFFu)
                                  : static_cast<uint32_t>(remaining % compare);
            }
            else
            {
                timer.count = static_cast<uint32_t>((oldCount + ticks) & 0xFFFFu);
            }
        }
        else
        {
            overflowReached = ticks >= overflowDistance;
            timer.count = static_cast<uint32_t>((oldCount + ticks) & 0xFFFFu);
        }

        if (compareReached && (timer.mode & kEeTimerModeCmpe) != 0u && (timer.mode & kEeTimerModeEquf) == 0u)
        {
            timer.mode |= kEeTimerModeEquf;
            interruptMask |= 1u << index;
        }
        if (overflowReached && (timer.mode & kEeTimerModeOvfe) != 0u && (timer.mode & kEeTimerModeOvff) == 0u)
        {
            timer.mode |= kEeTimerModeOvff;
            interruptMask |= 1u << index;
        }
    }
    return interruptMask;
}

uint64_t PS2Memory::cyclesUntilNextEeTimerInterrupt() const noexcept
{
    uint64_t nearest = std::numeric_limits<uint64_t>::max();
    for (const EeTimer &timer : m_eeTimers)
    {
        if ((timer.mode & kEeTimerModeCue) == 0u)
        {
            continue;
        }

        const uint32_t count = timer.count & 0xFFFFu;
        const uint32_t compare = timer.compare & 0xFFFFu;
        const uint64_t compareDistance = ticksUntilMatch(count, compare);
        const uint64_t overflowDistance = 0x10000ull - count;
        uint64_t eventTicks = std::numeric_limits<uint64_t>::max();

        if ((timer.mode & kEeTimerModeCmpe) != 0u &&
            (timer.mode & kEeTimerModeEquf) == 0u)
        {
            eventTicks = compareDistance;
        }
        const bool overflowCanOccur = (timer.mode & kEeTimerModeZret) == 0u ||
                                      overflowDistance <= compareDistance;
        if (overflowCanOccur &&
            (timer.mode & kEeTimerModeOvfe) != 0u &&
            (timer.mode & kEeTimerModeOvff) == 0u)
        {
            eventTicks = std::min(eventTicks, overflowDistance);
        }
        if (eventTicks == std::numeric_limits<uint64_t>::max())
        {
            continue;
        }

        const uint64_t clockHz = kEeTimerClockHz[timer.mode & kEeTimerModeClksMask];
        const uint64_t numerator = eventTicks * kEeClockHz - timer.clockRemainder;
        const uint64_t cycles = (numerator + clockHz - 1u) / clockHz;
        nearest = std::min(nearest, std::max<uint64_t>(1u, cycles));
    }
    return nearest;
}

bool PS2Memory::isScratchpad(uint32_t address) const
{
    return ps2IsScratchpadAddress(address);
}

uint8_t *PS2Memory::mapVuMemory(uint32_t physAddr, uint32_t size, uint32_t &offset, uint32_t &limit)
{
    return const_cast<uint8_t *>(static_cast<const PS2Memory *>(this)->mapVuMemory(physAddr, size, offset, limit));
}

const uint8_t *PS2Memory::mapVuMemory(uint32_t physAddr, uint32_t size, uint32_t &offset, uint32_t &limit) const
{
    auto mapRange = [&](uint32_t base, uint32_t rangeSize, const uint8_t *ptr) -> const uint8_t *
    {
        if (!ptr || physAddr < base)
        {
            return nullptr;
        }
        const uint32_t local = physAddr - base;
        if (local >= rangeSize || size > (rangeSize - local))
        {
            return nullptr;
        }
        offset = local;
        limit = rangeSize;
        return ptr;
    };

    if (const uint8_t *ptr = mapRange(PS2_VU0_CODE_BASE, PS2_VU0_CODE_SIZE, m_vu0Code))
    {
        return ptr;
    }
    if (const uint8_t *ptr = mapRange(PS2_VU0_DATA_BASE, PS2_VU0_DATA_SIZE, m_vu0Data))
    {
        return ptr;
    }
    if (const uint8_t *ptr = mapRange(PS2_VU1_CODE_BASE, PS2_VU1_CODE_SIZE, m_vu1Code))
    {
        return ptr;
    }
    return mapRange(PS2_VU1_DATA_BASE, PS2_VU1_DATA_SIZE, m_vu1Data);
}

uint32_t PS2Memory::translateAddress(uint32_t virtualAddress)
{
    if (isScratchpad(virtualAddress))
    {
        return ps2ScratchpadOffset(virtualAddress);
    }

    // EE uncached aliases of main RAM (per PS2 memory map):
    //   0x20000000-0x3FFFFFFF -> 32MB mirror of RDRAM
    // This includes the accelerated window rooted at 0x30100000.
    if (Ps2IsUncachedRamMirrorAddress(virtualAddress))
    {
        return virtualAddress & PS2_RAM_MASK;
    }

    // KSEG0/KSEG1 direct-mapped window.
    if (Ps2IsKseg01Address(virtualAddress))
    {
        return Ps2DirectMappedPhysicalAddress(virtualAddress);
    }

    // In this runtime, low segments are treated as physical-style addresses already.
    if (virtualAddress < 0x80000000)
    {
        return virtualAddress;
    }

    // KSEG2/KSEG3 are TLB mapped.
    if (Ps2IsKseg23Address(virtualAddress))
    {
        for (const auto &entry : m_tlbEntries)
        {
            if (entry.valid)
            {
                // PageMask uses bits [24:13]. Build an address-level mask (plus 4KB base page bits).
                const uint32_t mask = entry.mask & 0x01FFE000u;
                const uint32_t compareMask = ~(mask | 0xFFFu);
                if ((virtualAddress & compareMask) == (entry.vpn & compareMask))
                {
                    // TLB hit
                    const uint32_t pageOffsetMask = mask | 0xFFFu;
                    const uint32_t physBase = entry.pfn << 12;
                    return physBase | (virtualAddress & pageOffsetMask);
                }
            }
        }
        throw std::runtime_error("TLB miss for address: 0x" + std::to_string(virtualAddress));
    }

    return virtualAddress;
}

bool PS2Memory::tlbRead(uint32_t index, uint32_t &vpn, uint32_t &pfn, uint32_t &mask, bool &valid) const
{
    if (index >= m_tlbEntries.size())
    {
        return false;
    }

    const TLBEntry &entry = m_tlbEntries[index];
    vpn = entry.vpn;
    pfn = entry.pfn;
    mask = entry.mask;
    valid = entry.valid;
    return true;
}

bool PS2Memory::tlbWrite(uint32_t index, uint32_t vpn, uint32_t pfn, uint32_t mask, bool valid)
{
    if (index >= m_tlbEntries.size())
    {
        return false;
    }

    TLBEntry &entry = m_tlbEntries[index];
    entry.vpn = vpn & 0xFFFFF000u;
    entry.pfn = pfn & 0x000FFFFFu;
    entry.mask = mask & 0x01FFE000u;
    entry.valid = valid;
    return true;
}

int32_t PS2Memory::tlbProbe(uint32_t vpn) const
{
    const uint32_t normalizedVpn = vpn & 0xFFFFF000u;
    for (uint32_t i = 0; i < static_cast<uint32_t>(m_tlbEntries.size()); ++i)
    {
        const TLBEntry &entry = m_tlbEntries[i];
        if (!entry.valid)
        {
            continue;
        }

        const uint32_t mask = entry.mask & 0x01FFE000u;
        const uint32_t compareMask = ~(mask | 0xFFFu);
        if ((normalizedVpn & compareMask) == (entry.vpn & compareMask))
        {
            return static_cast<int32_t>(i);
        }
    }

    return -1;
}

uint8_t PS2Memory::read8(uint32_t address)
{
    const bool scratch = isScratchpad(address);
    uint32_t physAddr = translateAddress(address);

    if (scratch)
    {
        return m_scratchpad[physAddr];
    }
    if (physAddr < PS2_RAM_SIZE)
    {
        return m_rdram[physAddr];
    }
    uint32_t vuOffset = 0;
    uint32_t vuLimit = 0;
    if (const uint8_t *vuMem = mapVuMemory(physAddr, sizeof(uint8_t), vuOffset, vuLimit))
    {
        (void)vuLimit;
        return vuMem[vuOffset];
    }
    else if (isIoRegister(physAddr))
    {
        uint32_t regAddr = physAddr & ~0x3;
        uint32_t value = readIORegister(regAddr);
        uint32_t shift = (physAddr & 3) * 8;
        return static_cast<uint8_t>((value >> shift) & 0xFF);
    }

    return 0;
}

uint16_t PS2Memory::read16(uint32_t address)
{
    if (address & 1)
    {
        throw std::runtime_error("Unaligned 16-bit read at address: 0x" + std::to_string(address));
    }

    const bool scratch = isScratchpad(address);
    uint32_t physAddr = translateAddress(address);

    if (scratch)
    {
        return loadScalar<uint16_t>(m_scratchpad, physAddr, PS2_SCRATCHPAD_SIZE, "read16 scratchpad", address);
    }
    if (physAddr < PS2_RAM_SIZE)
    {
        return loadScalar<uint16_t>(m_rdram, physAddr, PS2_RAM_SIZE, "read16 rdram", address);
    }
    uint32_t vuOffset = 0;
    uint32_t vuLimit = 0;
    if (const uint8_t *vuMem = mapVuMemory(physAddr, sizeof(uint16_t), vuOffset, vuLimit))
    {
        return loadScalar<uint16_t>(vuMem, vuOffset, vuLimit, "read16 vu", address);
    }
    else if (isIoRegister(physAddr))
    {
        uint32_t regAddr = physAddr & ~0x3;
        uint32_t value = readIORegister(regAddr);
        uint32_t shift = (physAddr & 2) * 8;
        return static_cast<uint16_t>((value >> shift) & 0xFFFF);
    }

    return 0;
}

uint32_t PS2Memory::read32(uint32_t address)
{
    if (address & 3)
    {
        throw std::runtime_error("Unaligned 32-bit read at address: 0x" + std::to_string(address));
    }

    if (isGsPrivReg(address))
    {
        uint32_t off = address & 7;
        const uint32_t regOff = (address - PS2_GS_PRIV_REG_BASE) & ~0x7u;
        if (regOff == kGsCsrRegOffset)
        {
            uint64_t val = readGsCsr(gs_regs);
            return (uint32_t)(val >> (off * 8));
        }
        uint64_t *reg = gsRegPtr(gs_regs, address);
        if (!reg)
            return 0;
        uint64_t val = *reg;
        return (uint32_t)(val >> (off * 8));
    }

    const bool scratch = isScratchpad(address);
    uint32_t physAddr = translateAddress(address);

    if (scratch)
    {
        return loadScalar<uint32_t>(m_scratchpad, physAddr, PS2_SCRATCHPAD_SIZE, "read32 scratchpad", address);
    }
    if (physAddr < PS2_RAM_SIZE)
    {
        return loadScalar<uint32_t>(m_rdram, physAddr, PS2_RAM_SIZE, "read32 rdram", address);
    }
    uint32_t vuOffset = 0;
    uint32_t vuLimit = 0;
    if (const uint8_t *vuMem = mapVuMemory(physAddr, sizeof(uint32_t), vuOffset, vuLimit))
    {
        return loadScalar<uint32_t>(vuMem, vuOffset, vuLimit, "read32 vu", address);
    }
    else if (isIoRegister(physAddr))
    {
        return readIORegister(physAddr);
    }

    return 0;
}

uint64_t PS2Memory::read64(uint32_t address)
{
    if (address & 7)
    {
        throw std::runtime_error("Unaligned 64-bit read at address: 0x" + std::to_string(address));
    }

    if (isGsPrivReg(address))
    {
        const uint32_t regOff = (address - PS2_GS_PRIV_REG_BASE) & ~0x7u;
        if (regOff == kGsCsrRegOffset)
        {
            return readGsCsr(gs_regs);
        }
        uint64_t *reg = gsRegPtr(gs_regs, address);
        return reg ? *reg : 0;
    }

    const bool scratch = isScratchpad(address);
    uint32_t physAddr = translateAddress(address);

    if (scratch)
    {
        return loadScalar<uint64_t>(m_scratchpad, physAddr, PS2_SCRATCHPAD_SIZE, "read64 scratchpad", address);
    }
    if (physAddr < PS2_RAM_SIZE)
    {
        return loadScalar<uint64_t>(m_rdram, physAddr, PS2_RAM_SIZE, "read64 rdram", address);
    }
    uint32_t vuOffset = 0;
    uint32_t vuLimit = 0;
    if (const uint8_t *vuMem = mapVuMemory(physAddr, sizeof(uint64_t), vuOffset, vuLimit))
    {
        return loadScalar<uint64_t>(vuMem, vuOffset, vuLimit, "read64 vu", address);
    }

    // 64-bit IO read: compose from the two adjacent 32-bit IO register slots
    // to avoid any side-effects from read32 handlers.
    if (isIoRegister(physAddr))
    {
        if (physAddr >= 0x10002000u && physAddr <= 0x10002038u && !ipuFor(this).regsClean)
        {
            pumpIpu();
        }
        IoFastTable &io = ioTableFor(this);
        uint32_t lo = 0u;
        uint32_t hi = 0u;
        if (const uint32_t *ptrLo = ioFindPtr(io, m_ioRegisters, physAddr))
            lo = *ptrLo;
        if (const uint32_t *ptrHi = ioFindPtr(io, m_ioRegisters, physAddr + 4u))
            hi = *ptrHi;
        return static_cast<uint64_t>(lo) | (static_cast<uint64_t>(hi) << 32);
    }
    return (uint64_t)read32(address) | ((uint64_t)read32(address + 4) << 32);
}

__m128i PS2Memory::read128(uint32_t address)
{
    if (address & 15)
    {
        throw std::runtime_error("Unaligned 128-bit read at address: 0x" + std::to_string(address));
    }

    const bool scratch = isScratchpad(address);
    uint32_t physAddr = translateAddress(address);

    if (scratch)
    {
        inRange(physAddr, sizeof(__m128i), PS2_SCRATCHPAD_SIZE, "read128 scratchpad", address);
        return _mm_loadu_si128(reinterpret_cast<__m128i *>(&m_scratchpad[physAddr]));
    }
    if (physAddr < PS2_RAM_SIZE)
    {
        inRange(physAddr, sizeof(__m128i), PS2_RAM_SIZE, "read128 rdram", address);
        return _mm_loadu_si128(reinterpret_cast<__m128i *>(&m_rdram[physAddr]));
    }
    uint32_t vuOffset = 0;
    uint32_t vuLimit = 0;
    if (const uint8_t *vuMem = mapVuMemory(physAddr, sizeof(__m128i), vuOffset, vuLimit))
    {
        inRange(vuOffset, sizeof(__m128i), vuLimit, "read128 vu", address);
        return _mm_loadu_si128(reinterpret_cast<const __m128i *>(vuMem + vuOffset));
    }
    if (!scratch && physAddr == 0x10007000u) // IPU_out_FIFO
    {
        IpuState &st = ipuFor(this);
        if (!st.regsClean || st.outFifo.empty())
            pumpIpu();
        if (!st.outFifo.empty())
        {
            __m128i val = _mm_loadu_si128(reinterpret_cast<const __m128i *>(st.outFifo.front().data()));
            st.outFifo.pop_front();
            st.regsClean = false;
            syncIpuRegisters();
            return val;
        }
        return _mm_setzero_si128();
    }

    // 128-bit reads are primarily for quad-word loads in the EE, which are only valid for RAM areas
    // Return zeroes for unsupported areas
    return _mm_setzero_si128();
}

void PS2Memory::write8(uint32_t address, uint8_t value)
{
    const bool scratch = isScratchpad(address);
    uint32_t physAddr = translateAddress(address);

    if (scratch)
    {
        m_scratchpad[physAddr] = value;
    }
    else if (physAddr < PS2_RAM_SIZE)
    {
        m_rdram[physAddr] = value;
        traceIpuInputBufferWrite(address, physAddr, &m_rdram[physAddr], sizeof(value));
    }
    else
    {
        uint32_t vuOffset = 0;
        uint32_t vuLimit = 0;
        if (uint8_t *vuMem = mapVuMemory(physAddr, sizeof(uint8_t), vuOffset, vuLimit))
        {
            (void)vuLimit;
            vuMem[vuOffset] = value;
            if (vuMem == m_vu0Code)
                markVU0CodeModified();
            else if (vuMem == m_vu1Code)
                markVU1CodeModified();
            return;
        }
    }
    if (isIoRegister(physAddr))
    {
        // IO registers - handle byte writes by modifying the appropriate byte in the word
        uint32_t regAddr = physAddr & ~0x3;
        uint32_t shift = (physAddr & 3) * 8;
        uint32_t mask = ~(0xFF << shift);
        uint32_t newValue = (ioReadOrZeroFast(ioTableFor(this), m_ioRegisters, regAddr) & mask) | ((uint32_t)value << shift);
        writeIORegister(regAddr, newValue);
    }
}

void PS2Memory::write16(uint32_t address, uint16_t value)
{
    if (address & 1)
    {
        throw std::runtime_error("Unaligned 16-bit write at address: 0x" + std::to_string(address));
    }

    const bool scratch = isScratchpad(address);
    uint32_t physAddr = translateAddress(address);

    if (scratch)
    {
        storeScalar<uint16_t>(m_scratchpad, physAddr, PS2_SCRATCHPAD_SIZE, value, "write16 scratchpad", address);
    }
    else if (physAddr < PS2_RAM_SIZE)
    {
        storeScalar<uint16_t>(m_rdram, physAddr, PS2_RAM_SIZE, value, "write16 rdram", address);
        traceIpuInputBufferWrite(address, physAddr, &m_rdram[physAddr], sizeof(value));
    }
    else
    {
        uint32_t vuOffset = 0;
        uint32_t vuLimit = 0;
        if (uint8_t *vuMem = mapVuMemory(physAddr, sizeof(uint16_t), vuOffset, vuLimit))
        {
            storeScalar<uint16_t>(vuMem, vuOffset, vuLimit, value, "write16 vu", address);
            if (vuMem == m_vu0Code)
                markVU0CodeModified();
            else if (vuMem == m_vu1Code)
                markVU1CodeModified();
            return;
        }
    }
    if (isIoRegister(physAddr))
    {
        uint32_t regAddr = physAddr & ~0x3;
        uint32_t shift = (physAddr & 2) * 8;
        uint32_t mask = ~(0xFFFF << shift);
        uint32_t newValue = (ioReadOrZeroFast(ioTableFor(this), m_ioRegisters, regAddr) & mask) | ((uint32_t)value << shift);
        writeIORegister(regAddr, newValue);
    }
}

void PS2Memory::write32(uint32_t address, uint32_t value)
{
    if (address & 3)
    {
        throw std::runtime_error("Unaligned 32-bit write at address: 0x" + std::to_string(address));
    }

    if (isGsPrivReg(address))
    {
        uint32_t off = address & 7;
        const uint32_t regOff = (address - PS2_GS_PRIV_REG_BASE) & ~0x7u;
        if (regOff == kGsCsrRegOffset)
        {
            // CSR: bits 0..1 of the low dword are write-one-to-clear status bits.
            // Done as a single atomic RMW -- see writeCsrHalf's comment.
            writeCsrHalf(gs_regs.csr, off, value);
        }
        else if (uint64_t *reg = gsRegPtr(gs_regs, address))
        {
            const uint64_t oldVal = *reg;
            uint64_t mask = 0xFFFFFFFFULL << (off * 8);
            uint64_t newVal = (oldVal & ~mask) | ((uint64_t)value << (off * 8));
            if ((address & ~0x7u) == 0x12000000u && oldVal != newVal)
            {
                std::cerr << "[GT3-GS-PRIV] write32 PMODE new=0x" << std::hex << newVal << " old=0x" << oldVal << std::dec << std::endl;
            }
            *reg = newVal;
            if (m_gsPrivRegWriteCallback &&
                (regOff == 0x00u || regOff == 0x20u || regOff == 0x70u || regOff == 0x80u ||
                 regOff == 0x90u || regOff == 0xA0u || regOff == 0xE0u))
            {
                m_gsPrivRegWriteCallback(regOff, newVal, oldVal);
            }
        }
        return;
    }

    const bool scratch = isScratchpad(address);
    uint32_t physAddr = translateAddress(address);

    if (scratch)
    {
        storeScalar<uint32_t>(m_scratchpad, physAddr, PS2_SCRATCHPAD_SIZE, value, "write32 scratchpad", address);
    }
    else if (physAddr < PS2_RAM_SIZE)
    {
        // Check if this might be code modification
        markModified(address, 4);

        storeScalar<uint32_t>(m_rdram, physAddr, PS2_RAM_SIZE, value, "write32 rdram", address);
        traceIpuInputBufferWrite(address, physAddr, &m_rdram[physAddr], sizeof(value));
    }
    else
    {
        uint32_t vuOffset = 0;
        uint32_t vuLimit = 0;
        if (uint8_t *vuMem = mapVuMemory(physAddr, sizeof(uint32_t), vuOffset, vuLimit))
        {
            storeScalar<uint32_t>(vuMem, vuOffset, vuLimit, value, "write32 vu", address);
            if (vuMem == m_vu0Code)
                markVU0CodeModified();
            else if (vuMem == m_vu1Code)
                markVU1CodeModified();
            return;
        }
    }
    if (isIoRegister(physAddr))
    {
        writeIORegister(physAddr, value);
    }
}

void PS2Memory::write64(uint32_t address, uint64_t value)
{
    if (address & 7)
    {
        throw std::runtime_error("Unaligned 64-bit write at address: 0x" + std::to_string(address));
    }

    if (isGsPrivReg(address))
    {
        const uint32_t regOff = (address - PS2_GS_PRIV_REG_BASE) & ~0x7u;
        if (regOff == kGsCsrRegOffset)
        {
            // CSR: bits 0..1 are write-one-to-clear status bits. Done as a single
            // atomic RMW -- see writeCsrFull's comment.
            writeCsrFull(gs_regs.csr, value);
        }
        else if (uint64_t *reg = gsRegPtr(gs_regs, address))
        {
            const uint64_t oldVal = *reg;
            if (address == 0x12000000u && oldVal != value)
            {
                std::cerr << "[GT3-GS-PRIV] write64 PMODE new=0x" << std::hex << value << " old=0x" << oldVal << std::dec << std::endl;
            }
            *reg = value;
            if (m_gsPrivRegWriteCallback &&
                (regOff == 0x00u || regOff == 0x20u || regOff == 0x70u || regOff == 0x80u ||
                 regOff == 0x90u || regOff == 0xA0u || regOff == 0xE0u))
            {
                m_gsPrivRegWriteCallback(regOff, value, oldVal);
            }
        }
        return;
    }

    const bool scratch = isScratchpad(address);
    uint32_t physAddr = translateAddress(address);

    if (scratch)
    {
        storeScalar<uint64_t>(m_scratchpad, physAddr, PS2_SCRATCHPAD_SIZE, value, "write64 scratchpad", address);
    }
    else if (physAddr < PS2_RAM_SIZE)
    {
        markModified(address, 8);
        storeScalar<uint64_t>(m_rdram, physAddr, PS2_RAM_SIZE, value, "write64 rdram", address);
        traceIpuInputBufferWrite(address, physAddr, &m_rdram[physAddr], sizeof(value));
    }
    else
    {
        uint32_t vuOffset = 0;
        uint32_t vuLimit = 0;
        if (uint8_t *vuMem = mapVuMemory(physAddr, sizeof(uint64_t), vuOffset, vuLimit))
        {
            storeScalar<uint64_t>(vuMem, vuOffset, vuLimit, value, "write64 vu", address);
            if (vuMem == m_vu0Code)
                markVU0CodeModified();
            else if (vuMem == m_vu1Code)
                markVU1CodeModified();
            return;
        }
    }
    if (isIoRegister(physAddr))
    {
        write32(address, (uint32_t)value);
        write32(address + 4, (uint32_t)(value >> 32));
    }
}

void PS2Memory::write128(uint32_t address, __m128i value)
{
    if (address & 15)
    {
        throw std::runtime_error("Unaligned 128-bit write at address: 0x" + std::to_string(address));
    }

    const bool scratch = isScratchpad(address);
    uint32_t physAddr = translateAddress(address);

    if (!scratch && physAddr == 0x10004000u) // VIF0_FIFO
    {
        alignas(16) uint8_t fifoData[16];
        _mm_storeu_si128(reinterpret_cast<__m128i *>(fifoData), value);
        processVIF0Data(fifoData, sizeof(fifoData));
        return;
    }
    if (!scratch && physAddr == 0x10005000u) // VIF1_FIFO
    {
        alignas(16) uint8_t fifoData[16];
        _mm_storeu_si128(reinterpret_cast<__m128i *>(fifoData), value);
        processVIF1Data(fifoData, sizeof(fifoData));
        return;
    }
    if (!scratch && physAddr == 0x10007010u) // IPU_in_FIFO
    {
        std::array<uint8_t, 16> qw{};
        _mm_storeu_si128(reinterpret_cast<__m128i *>(qw.data()), value);
        IpuState &st = ipuFor(this);
        st.inFifo.push_back(qw);
        st.regsClean = false;
        pumpIpu();
        return;
    }

    if (scratch)
    {
        inRange(physAddr, sizeof(__m128i), PS2_SCRATCHPAD_SIZE, "write128 scratchpad", address);
        _mm_storeu_si128(reinterpret_cast<__m128i *>(&m_scratchpad[physAddr]), value);
    }
    else if (physAddr < PS2_RAM_SIZE)
    {
        markModified(address, 16);
        inRange(physAddr, sizeof(__m128i), PS2_RAM_SIZE, "write128 rdram", address);
        _mm_storeu_si128(reinterpret_cast<__m128i *>(&m_rdram[physAddr]), value);
        traceIpuInputBufferWrite(address, physAddr, &m_rdram[physAddr], sizeof(value));
    }
    else
    {
        uint32_t vuOffset = 0;
        uint32_t vuLimit = 0;
        if (uint8_t *vuMem = mapVuMemory(physAddr, sizeof(__m128i), vuOffset, vuLimit))
        {
            inRange(vuOffset, sizeof(__m128i), vuLimit, "write128 vu", address);
            _mm_storeu_si128(reinterpret_cast<__m128i *>(vuMem + vuOffset), value);
            if (vuMem == m_vu0Code)
                markVU0CodeModified();
            else if (vuMem == m_vu1Code)
                markVU1CodeModified();
            return;
        }
    }
    if (isIoRegister(physAddr))
    {
        // Non-RAM 128-bit stores are modeled as two 64-bit stores.
        uint64_t lo = _mm_extract_epi64(value, 0);
        uint64_t hi = _mm_extract_epi64(value, 1);

        write64(address, lo);
        write64(address + 8, hi);
    }
}

bool PS2Memory::writeIORegister(uint32_t address, uint32_t value)
{
    if ((address >= 0x10002000u && address <= 0x10002038u) ||
        (address >= 0x1000B000u && address <= 0x1000B4FFu) ||
        address == 0x1000E000u || address == 0x1000F520u || address == 0x1000F590u)
    {
        ipuFor(this).regsClean = false;
    }

    size_t timerIndex = 0u;
    uint32_t timerOffset = 0u;
    if (decodeEeTimerRegister(address, timerIndex, timerOffset))
    {
        EeTimer &timer = m_eeTimers[timerIndex];
        switch (timerOffset)
        {
        case kEeTimerCountOffset:
            timer.count = value & 0xFFFFu;
            timer.clockRemainder = 0u;
            break;
        case kEeTimerModeOffset:
        {
            const uint32_t previousMode = timer.mode;
            const uint32_t status = (previousMode & kEeTimerModeStatusMask) & ~(value & kEeTimerModeStatusMask);
            timer.mode = (value & kEeTimerModeConfigMask) | status;
            if (((previousMode ^ timer.mode) & (kEeTimerModeClksMask | kEeTimerModeCue)) != 0u)
            {
                timer.clockRemainder = 0u;
            }
            break;
        }
        case kEeTimerCompareOffset:
            timer.compare = value & 0xFFFFu;
            break;
        case kEeTimerHoldOffset:
            timer.hold = value & 0xFFFFu;
            break;
        default:
            return false;
        }
        return true;
    }

    if (isGsPrivReg(address))
    {
        // NB: unreachable from write8/16/32/64 today since those all funnel IO
        // register writes through addresses in PS2_IO_BASE's range, which is
        // disjoint from PS2_GS_PRIV_REG_BASE; kept correct for direct callers.
        ioSlot(ioTableFor(this), m_ioRegisters, address) = value;
        const uint32_t off = address & 7u;
        const uint32_t regOff = (address - PS2_GS_PRIV_REG_BASE) & ~0x7u;
        if (regOff == kGsCsrRegOffset)
        {
            writeCsrHalf(gs_regs.csr, off, value);
        }
        else if (uint64_t *reg = gsRegPtr(gs_regs, address))
        {
            const uint64_t oldVal = *reg;
            const uint64_t mask = 0xFFFFFFFFull << (off * 8u);
            const uint64_t newVal = (oldVal & ~mask) | (static_cast<uint64_t>(value) << (off * 8u));
            *reg = newVal;
            if (m_gsPrivRegWriteCallback &&
                (regOff == 0x00u || regOff == 0x20u || regOff == 0x70u || regOff == 0x80u ||
                 regOff == 0x90u || regOff == 0xA0u || regOff == 0xE0u))
            {
                m_gsPrivRegWriteCallback(regOff, newVal, oldVal);
            }
        }
        m_gsWriteCount.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    IoFastTable &io = ioTableFor(this);

    if (address >= 0x10002000u && address <= 0x10002038u)
    {
        if (address == 0x10002010u)
        {
            if ((value & (1u << 30u)) != 0u)
            {
                // IPU_CTRL.RST resets FIFOs, decoder state, and status flags,
                // while preserving IQM, VQCLUT, and TH0/TH1 (as relied upon by sceIpuInit).
                IpuState &st = ipuFor(this);
                st.inFifo.clear();
                st.outFifo.clear();
                st.bitPos = 0u;
                st.ctrl = 0u;
                st.cmdResult = 0u;
                st.topResult = 0u;
                st.pendingCmd = 0u;
                st.pendingOutCommand = 0u;
                st.cmdBusy = false;
                st.pendingFbApplied = false;
                st.dma4ChainNeedTag = false;
                st.pendingBytesDone = 0u;
                st.pendingMbcRemaining = 0u;
                st.bdecCbpDecoded = false;
                st.bdecCbp = 0x3Fu;
                st.bdecBlockIdx = 0u;
                st.bdecDcDecoded = false;
                st.bdecCoeffIdx = 0u;
                std::memset(st.bdecDcPred, 0, sizeof(st.bdecDcPred));
                std::memset(st.bdecBlocks, 0, sizeof(st.bdecBlocks));
            }
            // Editable control bits: [26:16] (IDP, AS, IVF, QST, MP1, PCT)
            constexpr uint32_t kIpuCtrlConfigMask = 0x07FF0000u;
            ipuFor(this).ctrl = (ipuFor(this).ctrl & ~kIpuCtrlConfigMask) | (value & kIpuCtrlConfigMask);
            syncIpuRegisters();
        }
        else if (address == 0x10002000u)
        {
            executeIpuCommand(value);
        }
        else
        {
            ioSlot(io, m_ioRegisters, address) = value;
        }
        return true;
    }

    if (address == 0x1000F590u) // D_ENABLEW mirrors to D_ENABLER (0x1000F520)
    {
        io.slot(0x1000F590u) = value;
        io.slot(0x1000F520u) = value;
        if ((value & 0x10000u) == 0u)
        {
            pumpIpu();
        }
        return true;
    }

    if (address == 0x1000E010u)
    {
        uint32_t &regSlot = io.slot(0x1000E010u);
        const uint32_t current = regSlot;
        uint32_t status = current & 0x3FFu;
        uint32_t mask = (current >> 16) & 0x3FFu;

        // D_STAT low bits are W1C status, high bits [16..25] toggle masks on write-one.
        status &= ~(value & 0x3FFu);
        mask ^= ((value >> 16) & 0x3FFu);

        uint32_t next = (current & ~((0x3FFu) | (0x3FFu << 16) | (1u << 31)));
        next |= status | (mask << 16);
        if ((status & mask) != 0u)
            next |= (1u << 31);
        regSlot = next;
        return true;
    }

    if (address >= 0x10008000u && address < 0x1000F000u && (address & 0xFFu) == 0x00u)
    {
        uint32_t &regSlot = ioSlot(io, m_ioRegisters, address);
        if ((value & 0xFFFF0000u) == 0u)
        {
            value = (regSlot & 0xFFFF0000u) | (value & 0x0000FFFFu);
        }
        regSlot = value;
    }
    else
    {
        ioSlot(io, m_ioRegisters, address) = value;
    }

    if (address >= 0x10003C00u && address < 0x10003E00u)
    {
        m_vifWriteCount.fetch_add(1, std::memory_order_relaxed);

        switch (address)
        {
        case 0x10003C10u:     // VIF1_FBRST
            if (value & 0x1u) // RST
            {
                const bool wasPath3Masked = m_path3Masked;
                std::memset(&vif1_regs, 0, sizeof(vif1_regs));
                m_vif1PendingDirectQwc = 0u;
                m_vif1PendingDirectHl = false;
                m_vif1PendingDirectData.clear();
                m_vif1PendingPath2ImageQwc = 0u;
                m_vif1PendingPath2DirectHl = false;
                m_vif1PartialCmdData.clear();
                m_vif1PartialCmdExpectedBytes = 0u;
                m_vif1StalledData.clear();
                ps2_vif1_stall::resetFor(this);
                m_vif1DmacPendingCompletion = false;
                m_path3Masked = false;
                if (wasPath3Masked)
                    flushMaskedPath3Packets();
            }
            if (value & 0x8u) // STC
            {
                const bool inIrq = ps2_vif1_stall::isInInterruptHandler(this);
                ps2_vif1_stall::recordSyncEvent(4u, vif1_regs.code, static_cast<uint32_t>(m_vif1StalledData.size()),
                                                (inIrq ? 1u : 0u) | (m_vif1DmacPendingCompletion ? 2u : 0u));
                vif1_regs.stat &= ~((1u << 8) | (1u << 9) | (1u << 10) | (1u << 11) | (1u << 12) | (1u << 13));
                if (inIrq)
                {
                    ps2_vif1_stall::markDeferredVif1Resume(this, true);
                }
                else
                {
                    if (!m_vif1StalledData.empty() || !m_pendingVif1Transfers.empty() ||
                        !m_pendingGifTransfers.empty() || m_vif1DmacPendingCompletion)
                    {
                        processPendingTransfers();
                    }
                    else if (m_gifArbiter)
                    {
                        m_gifArbiter->drain();
                    }
                }
            }
            break;
        case 0x10003C20u:
            vif1_regs.err = value & 0x7u;
            break;
        case 0x10003C30u:
            vif1_regs.mark = value & 0xFFFFu;
            vif1_regs.stat &= ~(1u << 6); // clear MRK flag on CPU write
            break;
        case 0x10003C40u:
            vif1_regs.cycle = value & 0xFFFFu;
            break;
        case 0x10003C50u:
            vif1_regs.mode = value & 0x3u;
            break;
        case 0x10003C60u:
            vif1_regs.num = value & 0xFFu;
            break;
        case 0x10003C70u:
            vif1_regs.mask = value;
            break;
        case 0x10003C80u:
            vif1_regs.code = value;
            break;
        case 0x10003C90u:
            vif1_regs.itops = value & 0x3FFu;
            break;
        case 0x10003CA0u:
            vif1_regs.base = value & 0x3FFu;
            break;
        case 0x10003CB0u:
            vif1_regs.ofst = value & 0x3FFu;
            break;
        case 0x10003CC0u:
            vif1_regs.tops = value & 0x3FFu;
            break;
        case 0x10003CD0u:
            vif1_regs.itop = value & 0x3FFu;
            break;
        case 0x10003CE0u:
            vif1_regs.top = value & 0x3FFu;
            break;
        default:
            break;
        }

        return true;
    }

    if (address >= 0x10003800u && address < 0x10003A00u)
    {
        m_vifWriteCount.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    if (address >= 0x10008000 && address < 0x1000F000)
    {
        if ((address & 0xFF) == 0x00 && (value & 0x100))
        {
            const uint32_t *dctrlPtr = io.findPtr(0x1000E000u);
            const bool dmacEnabled = (dctrlPtr == nullptr) || ((*dctrlPtr & 0x1u) != 0u);
            if (!dmacEnabled)
            {
                return true;
            }

            const uint32_t channelBase = address & 0xFFFFFF00;
            const uint32_t qwc = io.readOrZero(channelBase + 0x20u);
            m_dmaStartCount.fetch_add(1, std::memory_order_relaxed);

            if (channelBase == 0x1000B400u) // DMA4 toIPU
            {
                if ((qwc & 0xFFFFu) == 0u && ((value >> 2u) & 0x3u) == 1u)
                {
                    ipuFor(this).dma4ChainNeedTag = true;
                }
                pumpIpu();
                return true;
            }

            if (channelBase == 0x1000B000u) // DMA3 fromIPU
            {
                pumpIpu();
                return true;
            }

            if (tryProcessScratchpadDma(channelBase, value))
            {
                return true;
            }

            if ((channelBase == 0x1000A000u || channelBase == 0x10009000u || channelBase == 0x10008000u) && (m_gsVRAM || channelBase == 0x10008000u))
            {
                auto enqueueTransfer = [&](uint32_t srcAddr, uint32_t qwCount)
                {
                    if (qwCount == 0)
                        return;
                    const bool scratch = isScratchpad(srcAddr);
                    PendingTransfer pt;
                    pt.fromScratchpad = scratch;
                    pt.srcAddr = srcAddr;
                    pt.qwc = qwCount;
                    if (channelBase == 0x1000A000u)
                        m_pendingGifTransfers.push_back(pt);
                    else if (channelBase == 0x10009000u)
                        m_pendingVif1Transfers.push_back(pt);
                    else if (channelBase == 0x10008000u)
                        m_pendingVif0Transfers.push_back(pt);
                };

                uint32_t chcr = value;
                uint32_t mode = (chcr >> 2) & 0x3;

                if (mode == 0 && channelBase == 0x10009000u && (chcr & 0x1u) == 0u)
                {
                    // VIF1 -> Memory (Local -> Host readback via VIF1 FIFO when DIR=0 / VIF1_STAT.FDR=1, e.g. sub_0025B950).
                    // Do not feed destination RDRAM into processVIF1Data; complete the D1 channel transfer cleanly.
                    const uint32_t madr = io.readOrZero(channelBase + 0x10u);
                    io.slot(channelBase + 0x10u) = madr + qwc * 16u;
                    io.slot(channelBase + 0x20u) = 0u;
                    completeDmacChannel(channelBase, 1u);
                    return true;
                }

                if (mode == 0 && qwc > 0)
                {
                    enqueueTransfer(io.readOrZero(channelBase + 0x10u), qwc);
                }
                else if (mode == 1)
                {
                    uint32_t tagAddr = io.slot(channelBase + 0x30u);
                    uint32_t asr0 = io.slot(channelBase + 0x40u);
                    uint32_t asr1 = io.slot(channelBase + 0x50u);
                    uint32_t asp = (chcr >> 4) & 0x3u;
                    const bool tieEnabled = (chcr & (1u << 7)) != 0u;
                    const int kMaxChainTags = 262144;
                    std::vector<uint8_t> chainBuf = acquireDmacChainBuffer();

                    auto appendData = [&](uint32_t srcAddr, uint32_t qwCount)
                    {
                        const uint64_t bytes64 = static_cast<uint64_t>(qwCount) * 16ull;
                        uint32_t bytes = (bytes64 > 0xFFFFFFFFull) ? 0xFFFFFFFFu : static_cast<uint32_t>(bytes64);
                        const bool scratch = isScratchpad(srcAddr);
                        uint32_t src = 0;
                        src = translateAddress(srcAddr);
                        const uint8_t *base2;
                        uint32_t maxSz2;
                        if (scratch)
                        {
                            base2 = m_scratchpad;
                            maxSz2 = PS2_SCRATCHPAD_SIZE;
                        }
                        else
                        {
                            base2 = m_rdram;
                            maxSz2 = PS2_RAM_SIZE;
                        }

                        while (bytes > 0)
                        {
                            if (src >= maxSz2)
                                src = 0;
                            uint32_t chunk = bytes;
                            if (src + chunk > maxSz2)
                                chunk = maxSz2 - src;
                            if (chunk == 0)
                                break;
                            chainBuf.insert(chainBuf.end(), base2 + src, base2 + src + chunk);
                            bytes -= chunk;
                            src += chunk;
                        }
                    };

                    auto appendVifTagData = [&](uint32_t localTagAddr)
                    {
                        uint32_t tagPhys = 0u;
                        const bool tagScratch = isScratchpad(localTagAddr);
                        tagPhys = translateAddress(localTagAddr);

                        const uint8_t *localBase = tagScratch ? m_scratchpad : m_rdram;
                        const uint32_t localMax = tagScratch ? PS2_SCRATCHPAD_SIZE : PS2_RAM_SIZE;
                        if (tagPhys + 16u > localMax)
                            return;

                        // CHCR.TTE sends the DMAtag's upper 64 bits to the channel before
                        // the tag payload. VIF chains use those bytes for two VIFcodes.
                        chainBuf.insert(chainBuf.end(), localBase + tagPhys + 8u, localBase + tagPhys + 16u);
                    };

                    const bool isVifChannel =
                        channelBase == 0x10009000u || channelBase == 0x10008000u;
                    const bool transferTagData = isVifChannel && (chcr & 0x40u) != 0u;

                    int tagsProcessed = 0;
                    uint32_t lastTagUpper = (chcr >> 16) & 0xFFFFu;

                    while (tagsProcessed < kMaxChainTags)
                    {
                        const uint32_t currentTagAddr = tagAddr;
                        const bool tagInSPR = isScratchpad(tagAddr);
                        uint32_t physTag = 0;
                        if (!tryTranslateAddressFast(this, tagAddr, physTag))
                        {
                            break;
                        }
                        const uint8_t *tagBase;
                        uint32_t tagMax;
                        if (tagInSPR)
                        {
                            tagBase = m_scratchpad;
                            tagMax = PS2_SCRATCHPAD_SIZE;
                        }
                        else
                        {
                            tagBase = m_rdram;
                            tagMax = PS2_RAM_SIZE;
                        }
                        if (physTag + 16 > tagMax)
                            break;

                        const uint8_t *tp = tagBase + physTag;
                        uint64_t tag = loadScalar<uint64_t>(tp, 0, 16, "dma chain tag", tagAddr);
                        uint16_t tagQwc = static_cast<uint16_t>(tag & 0xFFFF);
                        uint32_t id = static_cast<uint32_t>((tag >> 28) & 0x7);
                        const bool irq = ((tag >> 31) & 0x1ull) != 0ull;
                        uint32_t addr = static_cast<uint32_t>((tag >> 32) & 0x7FFFFFFF);
                        if (((tag >> 63) & 0x1ull) != 0ull && addr < PS2_SCRATCHPAD_SIZE)
                        {
                            addr = PS2_SCRATCHPAD_BASE | (addr & (PS2_SCRATCHPAD_SIZE - 1u));
                        }
                        lastTagUpper = static_cast<uint32_t>((tag >> 16) & 0xFFFFu);
                        ++tagsProcessed;

                        uint32_t dataAddr = 0;
                        bool hasPayload = (tagQwc > 0);
                        bool endChain = false;

                        switch (id)
                        {
                        case 0:
                            dataAddr = addr;
                            tagAddr = tagAddr + 16;
                            endChain = true;
                            break;
                        case 1:
                            dataAddr = tagAddr + 16;
                            tagAddr = dataAddr + static_cast<uint32_t>(tagQwc) * 16u;
                            break;
                        case 2:
                            dataAddr = tagAddr + 16;
                            tagAddr = addr;
                            break;
                        case 3:
                        case 4:
                            dataAddr = addr;
                            tagAddr = tagAddr + 16;
                            break;
                        case 5:
                            dataAddr = tagAddr + 16;
                            {
                                const uint32_t retAddr = dataAddr + static_cast<uint32_t>(tagQwc) * 16u;
                                if (asp == 0u)
                                {
                                    asr0 = retAddr;
                                    asp = 1u;
                                }
                                else if (asp == 1u)
                                {
                                    asr1 = retAddr;
                                    asp = 2u;
                                }
                            }
                            tagAddr = addr;
                            break;
                        case 6:
                            dataAddr = tagAddr + 16;
                            if (asp == 2u)
                            {
                                tagAddr = asr1;
                                asp = 1u;
                            }
                            else if (asp == 1u)
                            {
                                tagAddr = asr0;
                                asp = 0u;
                            }
                            else
                            {
                                endChain = true;
                            }
                            break;
                        case 7:
                            dataAddr = tagAddr + 16;
                            endChain = true;
                            break;
                        default:
                            hasPayload = false;
                            endChain = true;
                            break;
                        }

                        if (transferTagData)
                            appendVifTagData(currentTagAddr);

                        if (hasPayload)
                            appendData(dataAddr, tagQwc);
                        if (irq && tieEnabled)
                            endChain = true;
                        if (endChain)
                            break;
                    }
                    if (tagsProcessed >= kMaxChainTags)
                    {
                        lastTagUpper = 0x7000u;
                    }

                    io.slot(channelBase + 0x30u) = tagAddr;
                    io.slot(channelBase + 0x40u) = asr0;
                    io.slot(channelBase + 0x50u) = asr1;
                    chcr = (chcr & ~(0x3u << 4)) | ((asp & 0x3u) << 4);
                    chcr = (chcr & 0x0000FFFFu) | (lastTagUpper << 16);
                    io.slot(channelBase + 0x00u) = chcr;

                    {
                        PendingTransfer pt;
                        pt.fromScratchpad = false;
                        pt.srcAddr = 0;
                        pt.qwc = 0;
                        pt.chainData = std::move(chainBuf);
                        if (channelBase == 0x1000A000)
                        {
                            ps2_vif1_stall::recordSyncEvent(2u, chcr, tagAddr, static_cast<uint32_t>(pt.chainData.size()));
                            m_pendingGifTransfers.push_back(std::move(pt));
                        }
                        else if (channelBase == 0x10009000u)
                        {
                            ps2_vif1_stall::recordSyncEvent(1u, chcr, tagAddr, static_cast<uint32_t>(pt.chainData.size()));
                            m_pendingVif1Transfers.push_back(std::move(pt));
                        }
                        else if (channelBase == 0x10008000u)
                        {
                            m_pendingVif0Transfers.push_back(std::move(pt));
                        }
                    }
                    // else if (channelBase == 0x10009000u)
                    // {

                    // }
                }
                else if (qwc > 0)
                {
                    enqueueTransfer(io.readOrZero(channelBase + 0x10u), qwc);
                }

                const bool autoProcessTransfers =
                    (channelBase == 0x1000A000u) ? (m_gifPacketCallback || m_gifArbiter != nullptr) : true;
                if (autoProcessTransfers)
                {
                    processPendingTransfers();
                }
            }
        }
        return true;
    }

    if (address >= 0x10000000 && address < 0x10010000)
    {
        if (address >= 0x10000200 && address < 0x10000300)
        {
            return true;
        }
        if (address >= 0x10000000 && address < 0x10000100)
        {
            return true;
        }
    }

    return false;
}

namespace
{
    struct VlcEntry
    {
        uint16_t code;
        uint8_t len;
        int16_t val;
    };

    // ISO/IEC 13818-2 Table B.1 - macroblock_address_increment
    constexpr VlcEntry kMpegMbaiTable[] = {
        {0x1, 1, 1},
        {0x3, 3, 2},   {0x2, 3, 3},
        {0x3, 4, 4},   {0x2, 4, 5},
        {0x3, 5, 6},   {0x2, 5, 7},
        {0x7, 7, 8},   {0x6, 7, 9},
        {0xB, 8, 10},  {0xA, 8, 11},  {0x9, 8, 12},  {0x8, 8, 13},  {0x7, 8, 14},  {0x6, 8, 15},
        {0x17, 10, 16},{0x16, 10, 17},{0x15, 10, 18},{0x14, 10, 19},{0x13, 10, 20},{0x12, 10, 21},
        {0x23, 11, 22},{0x22, 11, 23},{0x21, 11, 24},{0x20, 11, 25},{0x1F, 11, 26},{0x1E, 11, 27},
        {0x1D, 11, 28},{0x1C, 11, 29},{0x1B, 11, 30},{0x1A, 11, 31},{0x19, 11, 32},{0x18, 11, 33},
        {0x0F, 11, 34}, // macroblock_stuffing
        {0x08, 11, 35}, // macroblock_escape
    };

    // ISO/IEC 13818-2 Table B.2..B.4 - macroblock_type (I=1, P=2, B=4, F=8, Q=16)
    constexpr VlcEntry kMpegMbTypeI[] = {
        {0x1, 1, 0x01},
        {0x1, 2, 0x11},
    };
    constexpr VlcEntry kMpegMbTypeP[] = {
        {0x1, 1, 0x0A},
        {0x1, 2, 0x02},
        {0x1, 3, 0x08},
        {0x3, 5, 0x01},
        {0x2, 5, 0x1A},
        {0x1, 5, 0x12},
        {0x1, 6, 0x11},
    };
    constexpr VlcEntry kMpegMbTypeB[] = {
        {0x2, 2, 0x0C},
        {0x3, 2, 0x0E},
        {0x2, 3, 0x04},
        {0x3, 3, 0x06},
        {0x2, 4, 0x08},
        {0x3, 4, 0x0A},
        {0x3, 5, 0x01},
        {0x2, 5, 0x1E},
        {0x3, 6, 0x1A},
        {0x2, 6, 0x16},
        {0x1, 6, 0x11},
    };

    // Complete 64-entry ISO/IEC 13818-2 Table B.9 - coded_block_pattern
    constexpr VlcEntry kMpegCbpTable[] = {
        {0b111, 3, 60},
        {0b1101, 4, 4},     {0b1100, 4, 8},     {0b1011, 4, 16},    {0b1010, 4, 32},
        {0b10011, 5, 12},   {0b10010, 5, 48},   {0b10001, 5, 20},   {0b10000, 5, 40},
        {0b01111, 5, 28},   {0b01110, 5, 44},   {0b01101, 5, 52},   {0b01100, 5, 56},
        {0b01011, 5, 1},    {0b01010, 5, 61},   {0b01001, 5, 2},    {0b01000, 5, 62},
        {0b001111, 6, 24},  {0b001110, 6, 36},  {0b001101, 6, 3},   {0b001100, 6, 63},
        {0b0010111, 7, 5},  {0b0010110, 7, 9},  {0b0010101, 7, 17}, {0b0010100, 7, 33},
        {0b0010011, 7, 6},  {0b0010010, 7, 10}, {0b0010001, 7, 18}, {0b0010000, 7, 34},
        {0b00011111, 8, 7}, {0b00011110, 8, 11},{0b00011101, 8, 19},{0b00011100, 8, 35},
        {0b00011011, 8, 13},{0b00011010, 8, 49},{0b00011001, 8, 21},{0b00011000, 8, 41},
        {0b00010111, 8, 14},{0b00010110, 8, 50},{0b00010101, 8, 22},{0b00010100, 8, 42},
        {0b00010011, 8, 15},{0b00010010, 8, 51},{0b00010001, 8, 23},{0b00010000, 8, 43},
        {0b00001111, 8, 25},{0b00001110, 8, 37},{0b00001101, 8, 26},{0b00001100, 8, 38},
        {0b00001011, 8, 29},{0b00001010, 8, 45},{0b00001001, 8, 53},{0b00001000, 8, 57},
        {0b00000111, 8, 30},{0b00000110, 8, 46},{0b00000101, 8, 54},{0b00000100, 8, 58},
        {0b000000111, 9, 31},{0b000000110, 9, 47},{0b000000101, 9, 55},{0b000000100, 9, 59},
        {0b000000011, 9, 27},{0b000000010, 9, 39},{0b000000001, 9, 0},
    };

    // ISO/IEC 13818-2 Table B.10 - motion_code (without sign bit)
    constexpr VlcEntry kMpegMotionTable[] = {
        {0b01, 2, 1},
        {0b001, 3, 2},
        {0b0001, 4, 3},
        {0b000011, 6, 4},
        {0b0000101, 7, 5},
        {0b0000100, 7, 6},
        {0b0000011, 7, 7},
        {0b000001011, 9, 8},
        {0b000001010, 9, 9},
        {0b000001001, 9, 10},
        {0b0000010001, 10, 11},
        {0b0000010000, 10, 12},
        {0b0000001111, 10, 13},
        {0b0000001110, 10, 14},
        {0b0000001101, 10, 15},
        {0b0000001100, 10, 16},
    };

    // ISO/IEC 13818-2 Table B.12 - dct_dc_size_luminance
    constexpr VlcEntry kMpegDcLumTable[] = {
        {0b100, 3, 0},
        {0b00, 2, 1},
        {0b01, 2, 2},
        {0b101, 3, 3},
        {0b110, 3, 4},
        {0b1110, 4, 5},
        {0b11110, 5, 6},
        {0b111110, 6, 7},
        {0b1111110, 7, 8},
        {0b11111110, 8, 9},
        {0b111111110, 9, 10},
        {0b111111111, 9, 11},
    };

    // ISO/IEC 13818-2 Table B.13 - dct_dc_size_chrominance
    constexpr VlcEntry kMpegDcChromTable[] = {
        {0b00, 2, 0},
        {0b01, 2, 1},
        {0b10, 2, 2},
        {0b110, 3, 3},
        {0b1110, 4, 4},
        {0b11110, 5, 5},
        {0b111110, 6, 6},
        {0b1111110, 7, 7},
        {0b11111110, 8, 8},
        {0b111111110, 9, 9},
        {0b1111111110, 10, 10},
        {0b1111111111, 10, 11},
    };

    struct DctVlcEntry
    {
        uint16_t code; // code WITHOUT sign bit
        uint8_t len;   // length WITHOUT sign bit
        uint8_t run;
        uint8_t level;
    };

    // ISO/IEC 13818-2 Table B.14 - DCT coefficients Table Zero (len excludes sign bit)
    constexpr DctVlcEntry kMpegDctTable0[] = {
        {0b11, 2, 0, 1}, {0b011, 3, 1, 1}, {0b0100, 4, 0, 2}, {0b0101, 4, 2, 1}, {0b00101, 5, 0, 3},
        {0b00111, 5, 3, 1}, {0b00110, 5, 4, 1}, {0b000110, 6, 1, 2}, {0b000111, 6, 5, 1}, {0b000101, 6, 6, 1},
        {0b000100, 6, 7, 1}, {0b0000110, 7, 0, 4}, {0b0000100, 7, 2, 2}, {0b0000111, 7, 8, 1},
        {0b0000101, 7, 9, 1}, {0b00100110, 8, 0, 5}, {0b00100001, 8, 0, 6}, {0b00100101, 8, 1, 3},
        {0b00100100, 8, 3, 2}, {0b00100111, 8, 10, 1}, {0b00100011, 8, 11, 1}, {0b00100010, 8, 12, 1},
        {0b00100000, 8, 13, 1}, {0b0000001010, 10, 0, 7}, {0b0000001100, 10, 1, 4}, {0b0000001011, 10, 2, 3},
        {0b0000001111, 10, 4, 2}, {0b0000001001, 10, 5, 2}, {0b0000001110, 10, 14, 1},
        {0b0000001101, 10, 15, 1}, {0b0000001000, 10, 16, 1}, {0b000000011101, 12, 0, 8},
        {0b000000011000, 12, 0, 9}, {0b000000010011, 12, 0, 10}, {0b000000010000, 12, 0, 11},
        {0b000000011011, 12, 1, 5}, {0b000000010100, 12, 2, 4}, {0b000000011100, 12, 3, 3},
        {0b000000010010, 12, 4, 3}, {0b000000011110, 12, 6, 2}, {0b000000010101, 12, 7, 2},
        {0b000000010001, 12, 8, 2}, {0b000000011111, 12, 17, 1}, {0b000000011010, 12, 18, 1},
        {0b000000011001, 12, 19, 1}, {0b000000010111, 12, 20, 1}, {0b000000010110, 12, 21, 1},
        {0b0000000011010, 13, 0, 12}, {0b0000000011001, 13, 0, 13}, {0b0000000011000, 13, 0, 14},
        {0b0000000010111, 13, 0, 15}, {0b0000000010110, 13, 1, 6}, {0b0000000010101, 13, 1, 7},
        {0b0000000010100, 13, 2, 5}, {0b0000000010011, 13, 3, 4}, {0b0000000010010, 13, 5, 3},
        {0b0000000010001, 13, 9, 2}, {0b0000000010000, 13, 10, 2}, {0b0000000011111, 13, 22, 1},
        {0b0000000011110, 13, 23, 1}, {0b0000000011101, 13, 24, 1}, {0b0000000011100, 13, 25, 1},
        {0b0000000011011, 13, 26, 1}, {0b00000000011111, 14, 0, 16}, {0b00000000011110, 14, 0, 17},
        {0b00000000011101, 14, 0, 18}, {0b00000000011100, 14, 0, 19}, {0b00000000011011, 14, 0, 20},
        {0b00000000011010, 14, 0, 21}, {0b00000000011001, 14, 0, 22}, {0b00000000011000, 14, 0, 23},
        {0b00000000010111, 14, 0, 24}, {0b00000000010110, 14, 0, 25}, {0b00000000010101, 14, 0, 26},
        {0b00000000010100, 14, 0, 27}, {0b00000000010011, 14, 0, 28}, {0b00000000010010, 14, 0, 29},
        {0b00000000010001, 14, 0, 30}, {0b00000000010000, 14, 0, 31}, {0b000000000011000, 15, 0, 32},
        {0b000000000010111, 15, 0, 33}, {0b000000000010110, 15, 0, 34}, {0b000000000010101, 15, 0, 35},
        {0b000000000010100, 15, 0, 36}, {0b000000000010011, 15, 0, 37}, {0b000000000010010, 15, 0, 38},
        {0b000000000010001, 15, 0, 39}, {0b000000000010000, 15, 0, 40}, {0b000000000011111, 15, 1, 8},
        {0b000000000011110, 15, 1, 9}, {0b000000000011101, 15, 1, 10}, {0b000000000011100, 15, 1, 11},
        {0b000000000011011, 15, 1, 12}, {0b000000000011010, 15, 1, 13}, {0b000000000011001, 15, 1, 14},
        {0b0000000000010011, 16, 1, 15}, {0b0000000000010010, 16, 1, 16}, {0b0000000000010001, 16, 1, 17},
        {0b0000000000010000, 16, 1, 18}, {0b0000000000010100, 16, 6, 3}, {0b0000000000011010, 16, 11, 2},
        {0b0000000000011001, 16, 12, 2}, {0b0000000000011000, 16, 13, 2}, {0b0000000000010111, 16, 14, 2},
        {0b0000000000010110, 16, 15, 2}, {0b0000000000010101, 16, 16, 2}, {0b0000000000011111, 16, 27, 1},
        {0b0000000000011110, 16, 28, 1}, {0b0000000000011101, 16, 29, 1}, {0b0000000000011100, 16, 30, 1},
        {0b0000000000011011, 16, 31, 1},
    };

    // ISO/IEC 13818-2 Table B.15 - DCT coefficients Table One (ivf == 1, len excludes sign bit)
    constexpr DctVlcEntry kMpegDctTable1Exact[] = {
        {0b10, 2, 0, 1}, {0b110, 3, 0, 2}, {0b010, 3, 1, 1}, {0b0111, 4, 0, 3}, {0b11100, 5, 0, 4},
        {0b11101, 5, 0, 5}, {0b00110, 5, 1, 2}, {0b00101, 5, 2, 1}, {0b00111, 5, 3, 1}, {0b000101, 6, 0, 6},
        {0b000100, 6, 0, 7}, {0b000110, 6, 4, 1}, {0b000111, 6, 5, 1}, {0b1111011, 7, 0, 8},
        {0b1111100, 7, 0, 9}, {0b1111001, 7, 1, 3}, {0b0000111, 7, 2, 2}, {0b0000110, 7, 6, 1},
        {0b0000100, 7, 7, 1}, {0b0000101, 7, 8, 1}, {0b1111000, 7, 9, 1}, {0b1111010, 7, 10, 1},
        {0b00100011, 8, 0, 10}, {0b00100010, 8, 0, 11}, {0b11111010, 8, 0, 12}, {0b11111011, 8, 0, 13},
        {0b11111110, 8, 0, 14}, {0b11111111, 8, 0, 15}, {0b00100111, 8, 1, 4}, {0b00100000, 8, 1, 5},
        {0b11111100, 8, 2, 3}, {0b00100110, 8, 3, 2}, {0b11111101, 8, 4, 2}, {0b00100001, 8, 11, 1},
        {0b00100101, 8, 12, 1}, {0b00100100, 8, 13, 1}, {0b000000100, 9, 5, 2}, {0b000000101, 9, 14, 1},
        {0b000000111, 9, 15, 1}, {0b0000001100, 10, 2, 4}, {0b0000001101, 10, 16, 1},
        {0b000000011100, 12, 3, 3}, {0b000000010010, 12, 4, 3}, {0b000000011110, 12, 6, 2},
        {0b000000010101, 12, 7, 2}, {0b000000010001, 12, 8, 2}, {0b000000011111, 12, 17, 1},
        {0b000000011010, 12, 18, 1}, {0b000000011001, 12, 19, 1}, {0b000000010111, 12, 20, 1},
        {0b000000010110, 12, 21, 1}, {0b0000000010110, 13, 1, 6}, {0b0000000010101, 13, 1, 7},
        {0b0000000010100, 13, 2, 5}, {0b0000000010011, 13, 3, 4}, {0b0000000010010, 13, 5, 3},
        {0b0000000010001, 13, 9, 2}, {0b0000000010000, 13, 10, 2}, {0b0000000011111, 13, 22, 1},
        {0b0000000011110, 13, 23, 1}, {0b0000000011101, 13, 24, 1}, {0b0000000011100, 13, 25, 1},
        {0b0000000011011, 13, 26, 1}, {0b00000000011111, 14, 0, 16}, {0b00000000011110, 14, 0, 17},
        {0b00000000011101, 14, 0, 18}, {0b00000000011100, 14, 0, 19}, {0b00000000011011, 14, 0, 20},
        {0b00000000011010, 14, 0, 21}, {0b00000000011001, 14, 0, 22}, {0b00000000011000, 14, 0, 23},
        {0b00000000010111, 14, 0, 24}, {0b00000000010110, 14, 0, 25}, {0b00000000010101, 14, 0, 26},
        {0b00000000010100, 14, 0, 27}, {0b00000000010011, 14, 0, 28}, {0b00000000010010, 14, 0, 29},
        {0b00000000010001, 14, 0, 30}, {0b00000000010000, 14, 0, 31}, {0b000000000011000, 15, 0, 32},
        {0b000000000010111, 15, 0, 33}, {0b000000000010110, 15, 0, 34}, {0b000000000010101, 15, 0, 35},
        {0b000000000010100, 15, 0, 36}, {0b000000000010011, 15, 0, 37}, {0b000000000010010, 15, 0, 38},
        {0b000000000010001, 15, 0, 39}, {0b000000000010000, 15, 0, 40}, {0b000000000011111, 15, 1, 8},
        {0b000000000011110, 15, 1, 9}, {0b000000000011101, 15, 1, 10}, {0b000000000011100, 15, 1, 11},
        {0b000000000011011, 15, 1, 12}, {0b000000000011010, 15, 1, 13}, {0b000000000011001, 15, 1, 14},
        {0b0000000000010011, 16, 1, 15}, {0b0000000000010010, 16, 1, 16}, {0b0000000000010001, 16, 1, 17},
        {0b0000000000010000, 16, 1, 18}, {0b0000000000010100, 16, 6, 3}, {0b0000000000011010, 16, 11, 2},
        {0b0000000000011001, 16, 12, 2}, {0b0000000000011000, 16, 13, 2}, {0b0000000000010111, 16, 14, 2},
        {0b0000000000010110, 16, 15, 2}, {0b0000000000010101, 16, 16, 2}, {0b0000000000011111, 16, 27, 1},
        {0b0000000000011110, 16, 28, 1}, {0b0000000000011101, 16, 29, 1}, {0b0000000000011100, 16, 30, 1},
        {0b0000000000011011, 16, 31, 1},
    };

    struct DctFastLutEntry
    {
        uint8_t totalLen; // includes sign bit for flags==1/2
        uint8_t run;
        int8_t signedLevel; // signed for flags==1, positive magnitude for flags==2
        uint8_t flags;      // 0=invalid, 1=vlc<=16bits, 2=vlc17bits(sign at bit 15 of peek32), 3=EOB, 4=ESC(24b)
    };

    inline const std::array<DctFastLutEntry, 65536> &getDctFastLut(bool useTable1)
    {
        static const auto build = [](const DctVlcEntry *entries, size_t count, bool isTable1) {
            std::array<DctFastLutEntry, 65536> lut{};
            // EOB
            const uint32_t eobCode = isTable1 ? 0b0110u : 0b10u;
            const uint8_t eobLen = isTable1 ? 4u : 2u;
            const uint32_t eobShift = 16u - eobLen;
            for (uint32_t lo = 0u; lo < (1u << eobShift); ++lo)
                lut[(eobCode << eobShift) | lo] = DctFastLutEntry{eobLen, 0u, 0, 3u};

            // Escape (000001, 6 bits + 6-bit run + 12-bit signed level = 24 bits)
            for (uint32_t lo = 0u; lo < (1u << 10u); ++lo)
                lut[(0b000001u << 10u) | lo] = DctFastLutEntry{24u, 0u, 0, 4u};

            // 111 VLC entries
            for (size_t i = 0u; i < count; ++i)
            {
                const auto &e = entries[i];
                if (e.len <= 15u)
                {
                    const uint8_t tot = static_cast<uint8_t>(e.len + 1u);
                    const uint32_t sh = 16u - tot;
                    for (uint32_t s = 0u; s < 2u; ++s)
                    {
                        const uint32_t prefix = ((static_cast<uint32_t>(e.code) << 1u) | s) << sh;
                        const int8_t slv = s ? static_cast<int8_t>(-static_cast<int>(e.level))
                                             : static_cast<int8_t>(e.level);
                        for (uint32_t lo = 0u; lo < (1u << sh); ++lo)
                            lut[prefix | lo] = DctFastLutEntry{tot, e.run, slv, 1u};
                    }
                }
                else if (e.len == 16u)
                {
                    lut[e.code] = DctFastLutEntry{17u, e.run, static_cast<int8_t>(e.level), 2u};
                }
            }
            return lut;
        };
        static const std::array<DctFastLutEntry, 65536> s_lut0 =
            build(kMpegDctTable0, std::size(kMpegDctTable0), false);
        static const std::array<DctFastLutEntry, 65536> s_lut1 =
            build(kMpegDctTable1Exact, std::size(kMpegDctTable1Exact), true);
        return useTable1 ? s_lut1 : s_lut0;
    }

    constexpr uint8_t kMpegZigZag[2][64] = {
        {
            0,  1,  8, 16,  9,  2,  3, 10,
           17, 24, 32, 25, 18, 11,  4,  5,
           12, 19, 26, 33, 40, 48, 41, 34,
           27, 20, 13,  6,  7, 14, 21, 28,
           35, 42, 49, 56, 57, 50, 43, 36,
           29, 22, 15, 23, 30, 37, 44, 51,
           58, 59, 52, 45, 38, 31, 39, 46,
           53, 60, 61, 54, 47, 55, 62, 63
        },
        {
            0,  8, 16, 24,  1,  9,  2, 10,
           17, 25, 32, 40, 48, 56, 57, 49,
           41, 33, 26, 18,  3, 11,  4, 12,
           19, 27, 34, 42, 50, 58, 35, 43,
           51, 59, 20, 28,  5, 13,  6, 14,
           21, 29, 36, 44, 52, 60, 37, 45,
           53, 61, 22, 30,  7, 15, 23, 31,
           38, 46, 54, 62, 39, 47, 55, 63
        }
    };

    constexpr uint8_t kMpegQuantScaleNonLinear[32] = {
        0, 1, 2, 3, 4, 5, 6, 7,
        8, 10, 12, 14, 16, 18, 20, 22,
        24, 28, 32, 36, 40, 44, 48, 52,
        56, 64, 72, 80, 88, 96, 104, 112
    };

    constexpr uint8_t kDefaultIntraIqm[64] = {
         8, 16, 19, 22, 26, 27, 29, 34,
        16, 16, 22, 24, 27, 29, 34, 37,
        19, 22, 26, 27, 29, 34, 34, 38,
        22, 22, 26, 27, 29, 34, 37, 40,
        22, 26, 27, 29, 32, 35, 40, 48,
        26, 27, 29, 32, 35, 40, 48, 58,
        26, 27, 29, 34, 38, 46, 56, 69,
        27, 29, 35, 38, 46, 56, 69, 83
    };

    template <size_t N>
    inline bool matchVlcTable(const VlcEntry (&table)[N], uint32_t peek32, uint32_t availBits, uint8_t &outLen, int16_t &outVal)
    {
        for (const auto &entry : table)
        {
            if (availBits >= entry.len)
            {
                const uint32_t top = peek32 >> (32u - entry.len);
                if (top == entry.code)
                {
                    outLen = entry.len;
                    outVal = entry.val;
                    return true;
                }
            }
        }
        return false;
    }

    inline void idct8x8(int16_t block[64])
    {
        // Fast integer 2D IDCT (or DC-only shortcut when AC=0)
        bool anyAc = false;
        for (int i = 1; i < 64; ++i)
        {
            if (block[i] != 0)
            {
                anyAc = true;
                break;
            }
        }
        if (!anyAc)
        {
            const int16_t dc = static_cast<int16_t>((block[0] + 4) >> 3);
            for (int i = 0; i < 64; ++i)
                block[i] = dc;
            return;
        }

        static constexpr int32_t kCos[8][8] = {
            { 1024,  1024,  1024,  1024,  1024,  1024,  1024,  1024},
            { 1420,  1204,   804,   283,  -283,  -804, -1204, -1420},
            { 1338,   554,  -554, -1338, -1338,  -554,   554,  1338},
            { 1204,  -283, -1420,  -804,   804,  1420,   283, -1204},
            { 1024, -1024, -1024,  1024,  1024, -1024, -1024,  1024},
            {  804, -1420,   283,  1204, -1204,  -283,  1420,  -804},
            {  554, -1338,  1338,  -554,  -554,  1338, -1338,   554},
            {  283,  -804,  1204, -1420,  1420, -1204,   804,  -283}
        };

        int32_t tmp[64];
        for (int y = 0; y < 8; ++y)
        {
            const int16_t *row = &block[y * 8];
            const int16_t acOr = static_cast<int16_t>(row[1] | row[2] | row[3] | row[4] | row[5] | row[6] | row[7]);
            if (acOr == 0)
            {
                const int32_t dcVal = static_cast<int32_t>(row[0]);
                for (int x = 0; x < 8; ++x)
                    tmp[y * 8 + x] = dcVal;
                continue;
            }
            for (int x = 0; x < 8; ++x)
            {
                int32_t sum = 0;
                for (int u = 0; u < 8; ++u)
                    sum += static_cast<int32_t>(row[u]) * kCos[u][x];
                tmp[y * 8 + x] = (sum + 512) >> 10;
            }
        }
        for (int x = 0; x < 8; ++x)
        {
            for (int y = 0; y < 8; ++y)
            {
                int32_t sum = 0;
                for (int v = 0; v < 8; ++v)
                    sum += tmp[v * 8 + x] * kCos[v][y];
                int32_t val = (sum + (1 << 12)) >> 13;
                val = std::clamp(val, -256, 255);
                block[y * 8 + x] = static_cast<int16_t>(val);
            }
        }
    }

    inline void convertMacroblockYCbCrToRgba32(
        const uint8_t *mb384,
        uint32_t th0,
        uint32_t th1,
        IpuQwRing &outFifo)
    {
        // Input: 24 QWs (384 bytes):
        //   0..255: 16x16 Y (row-major, 16 bytes per row)
        //   256..319: 8x8 Cb (row-major, 8 bytes per row)
        //   320..383: 8x8 Cr (row-major, 8 bytes per row)
        // Output: 64 QWs (1024 bytes): 16x16 RGBA32 pixels (row-major, 4 pixels per QW)
        const uint8_t *lum = mb384;
        const uint8_t *cbPlane = mb384 + 256;
        const uint8_t *crPlane = mb384 + 320;

        for (uint32_t y = 0; y < 16u; ++y)
        {
            for (uint32_t xGroup = 0; xGroup < 4u; ++xGroup)
            {
                std::array<uint8_t, 16> qw{};
                for (uint32_t p = 0; p < 4u; ++p)
                {
                    const uint32_t x = xGroup * 4u + p;
                    const int32_t Y = lum[y * 16u + x];
                    const int32_t Cb = static_cast<int32_t>(cbPlane[(y >> 1u) * 8u + (x >> 1u)]) - 128;
                    const int32_t Cr = static_cast<int32_t>(crPlane[(y >> 1u) * 8u + (x >> 1u)]) - 128;

                    int32_t r = Y + ((359 * Cr + 128) >> 8);
                    int32_t g = Y - ((88 * Cb + 183 * Cr + 128) >> 8);
                    int32_t b = Y + ((454 * Cb + 128) >> 8);

                    const uint8_t ru = static_cast<uint8_t>(std::clamp(r, 0, 255));
                    const uint8_t gu = static_cast<uint8_t>(std::clamp(g, 0, 255));
                    const uint8_t bu = static_cast<uint8_t>(std::clamp(b, 0, 255));

                    uint8_t alpha = 0x80u;
                    const uint32_t maxRgb = std::max({static_cast<uint32_t>(ru), static_cast<uint32_t>(gu), static_cast<uint32_t>(bu)});
                    if (th0 > 0u && maxRgb < th0)
                        alpha = 0x00u;
                    else if (th1 > 0u && maxRgb < th1)
                        alpha = 0x40u;

                    qw[p * 4u + 0u] = ru;
                    qw[p * 4u + 1u] = gu;
                    qw[p * 4u + 2u] = bu;
                    qw[p * 4u + 3u] = alpha;
                }
                outFifo.push_back(qw);
            }
        }
    }
}

void PS2Memory::resetIpuState()
{
    IpuState &st = ipuFor(this);
    auto savedIn = std::move(st.inFifo.storage);
    auto savedOut = std::move(st.outFifo.storage);
    st = IpuState{};
    st.inFifo.storage = std::move(savedIn);
    st.outFifo.storage = std::move(savedOut);
    st.inFifo.clear();
    st.outFifo.clear();
    std::memcpy(st.iqm[0], kDefaultIntraIqm, 64);
    std::memset(st.iqm[1], 16, 64);
    syncIpuRegisters();
}

void PS2Memory::syncIpuRegisters()
{
    const uint32_t totalInQwc = static_cast<uint32_t>(ipuFor(this).inFifo.size());
    const uint32_t fp = std::min<uint32_t>(totalInQwc, 2u);
    const uint32_t ifc = (totalInQwc > 2u) ? std::min<uint32_t>(totalInQwc - 2u, 8u) : 0u;
    const uint32_t ofc = std::min<uint32_t>(static_cast<uint32_t>(ipuFor(this).outFifo.size()), 8u);
    const uint32_t bp = ipuFor(this).bitPos & 0x7Fu;
    const uint32_t busyBit = ipuFor(this).cmdBusy ? 0x80000000u : 0u;

    const uint32_t ctrlVal =
        (ipuFor(this).ctrl & 0x3FFFFF00u) |
        (ifc & 0xFu) |
        ((ofc & 0xFu) << 4u) |
        busyBit;

    const uint32_t bpVal =
        bp |
        ((ifc & 0xFu) << 8u) |
        ((fp & 0x3u) << 16u);

    IoFastTable &io = ioTableFor(this);
    io.slot(0x10002000u) = ipuFor(this).cmdResult;
    io.slot(0x10002004u) = busyBit;
    io.slot(0x10002010u) = ctrlVal;
    io.slot(0x10002014u) = 0u;
    io.slot(0x10002020u) = bpVal;
    io.slot(0x10002024u) = 0u;
    io.slot(0x10002030u) = ipuFor(this).topResult;
    io.slot(0x10002034u) = busyBit;
}

bool PS2Memory::resolveDmaAddress(uint32_t dmaAddr, uint8_t *&basePtr, uint32_t &offset, uint32_t &limit, bool &inScratchpad)
{
    if (isScratchpad(dmaAddr) || ((dmaAddr & 0x80000000u) != 0u && (dmaAddr & 0x7FFFFFFFu) < PS2_SCRATCHPAD_SIZE))
    {
        if (!m_scratchpad)
            return false;
        inScratchpad = true;
        basePtr = m_scratchpad;
        offset = dmaAddr & (PS2_SCRATCHPAD_SIZE - 1u);
        limit = PS2_SCRATCHPAD_SIZE;
        return true;
    }

    if (!m_rdram)
        return false;
    if (!tryTranslateAddressFast(this, dmaAddr & 0x7FFFFFFFu, offset))
    {
        return false;
    }
    if (offset >= PS2_RAM_SIZE)
        offset &= PS2_RAM_MASK;
    inScratchpad = false;
    basePtr = m_rdram;
    limit = PS2_RAM_SIZE;
    return true;
}

void PS2Memory::refillIpuInFifo()
{
    IpuState &st = ipuFor(this);
    if (st.inFifo.size() >= 10u)
        return;

    static constexpr uint32_t kDma4Base = 0x1000B400u;
    IoFastTable &io = ioTableFor(this);
    if ((io.readOrZero(kDma4Base) & 0x100u) == 0u)
        return;

    const uint32_t *dctrlPtr = io.findPtr(0x1000E000u);
    const bool dmacEnabled = (dctrlPtr == nullptr) || ((*dctrlPtr & 0x1u) != 0u);
    if (!dmacEnabled)
        return;

    const uint32_t *enablerPtr = io.findPtr(0x1000F520u);
    if (enablerPtr != nullptr && (*enablerPtr & 0x10000u) != 0u)
        return;

    int safetyTags = 0;
    while (st.inFifo.size() < 10u)
    {
        uint32_t chcr = io.readOrZero(kDma4Base);
        if ((chcr & 0x100u) == 0u)
            break;

        const uint32_t mode = (chcr >> 2u) & 0x3u;
        uint32_t madr = io.slot(kDma4Base + 0x10u);
        uint32_t qwc = io.slot(kDma4Base + 0x20u) & 0xFFFFu;
        uint32_t tadr = io.slot(kDma4Base + 0x30u);
        uint32_t asr0 = io.slot(kDma4Base + 0x40u);
        uint32_t asr1 = io.slot(kDma4Base + 0x50u);
        uint32_t asp = (chcr >> 4u) & 0x3u;
        const bool tieEnabled = (chcr & (1u << 7u)) != 0u;

        if (qwc == 0u)
        {
            if (mode == 0u)
            {
                completeDmacChannel(kDma4Base, 4u);
                break;
            }
            if (mode != 1u)
            {
                completeDmacChannel(kDma4Base, 4u);
                break;
            }

            if (!st.dma4ChainNeedTag)
            {
                const uint32_t prevTagId = (chcr >> 28u) & 0x7u;
                const bool prevTagIrq = ((chcr >> 31u) & 0x1u) != 0u;
                const bool prevEnd = (prevTagId == 0u) || (prevTagId == 7u) ||
                                     (prevTagId == 6u && asp == 0u) ||
                                     (prevTagIrq && tieEnabled);
                if (prevEnd)
                {
                    completeDmacChannel(kDma4Base, 4u);
                    break;
                }
            }

            if (++safetyTags > 4096)
            {
                completeDmacChannel(kDma4Base, 4u);
                break;
            }

            uint8_t *tagBase = nullptr;
            uint32_t tagOffset = 0u;
            uint32_t tagLimit = 0u;
            bool tagInSpr = false;
            if (!resolveDmaAddress(tadr, tagBase, tagOffset, tagLimit, tagInSpr) || tagOffset + 16u > tagLimit)
            {
                completeDmacChannel(kDma4Base, 4u);
                break;
            }

            const DmaTagView tag = decodeDmaTag(loadScalar<uint64_t>(tagBase, tagOffset, tagLimit, "dma4 chain tag", tadr));
            ipuFor(this).dma4ChainNeedTag = false;

            uint32_t dataAddr = madr;
            bool endImmediatelyIfZero = false;
            switch (tag.id)
            {
            case 0: // refe
                dataAddr = tag.addr;
                tadr += 16u;
                endImmediatelyIfZero = true;
                break;
            case 1: // cnt
                dataAddr = tadr + 16u;
                tadr = dataAddr + static_cast<uint32_t>(tag.qwc) * 16u;
                break;
            case 2: // next
                dataAddr = tadr + 16u;
                tadr = tag.addr;
                break;
            case 3: // ref
            case 4: // refs
                dataAddr = tag.addr;
                tadr += 16u;
                break;
            case 5: // call
                dataAddr = tadr + 16u;
                {
                    const uint32_t retAddr = dataAddr + static_cast<uint32_t>(tag.qwc) * 16u;
                    if (asp == 0u)
                    {
                        asr0 = retAddr;
                        asp = 1u;
                    }
                    else if (asp == 1u)
                    {
                        asr1 = retAddr;
                        asp = 2u;
                    }
                }
                tadr = tag.addr;
                break;
            case 6: // ret
                dataAddr = tadr + 16u;
                if (asp == 2u)
                {
                    tadr = asr1;
                    asp = 1u;
                }
                else if (asp == 1u)
                {
                    tadr = asr0;
                    asp = 0u;
                }
                else
                {
                    endImmediatelyIfZero = true;
                }
                break;
            case 7: // end
            default:
                dataAddr = tadr + 16u;
                endImmediatelyIfZero = true;
                break;
            }

            if (tag.irq && tieEnabled)
                endImmediatelyIfZero = true;

            madr = dataAddr;
            qwc = tag.qwc;
            chcr = (chcr & 0x0000FFFFu) | (tag.upper << 16u);
            chcr = (chcr & ~(0x3u << 4u)) | ((asp & 0x3u) << 4u);

            io.slot(kDma4Base + 0x00u) = chcr;
            io.slot(kDma4Base + 0x10u) = madr;
            io.slot(kDma4Base + 0x20u) = qwc;
            io.slot(kDma4Base + 0x30u) = tadr;
            io.slot(kDma4Base + 0x40u) = asr0;
            io.slot(kDma4Base + 0x50u) = asr1;

            if (qwc == 0u && endImmediatelyIfZero)
            {
                completeDmacChannel(kDma4Base, 4u);
                break;
            }
            continue;
        }

        // Transfer 1 quadword from madr into ipuFor(this).inFifo
        uint8_t *srcBase = nullptr;
        uint32_t srcOffset = 0u;
        uint32_t srcLimit = 0u;
        bool srcInSpr = false;
        if (!resolveDmaAddress(madr, srcBase, srcOffset, srcLimit, srcInSpr) || srcOffset + 16u > srcLimit)
        {
            completeDmacChannel(kDma4Base, 4u);
            break;
        }

        if (!traceIpuBufferWritesEnabled() && !traceIpuBdecInputEnabled())
        {
            const uint32_t room = 10u - static_cast<uint32_t>(st.inFifo.size());
            const uint32_t availContigQwc = (srcLimit - srcOffset) >> 4u;
            const uint32_t chunk = std::min<uint32_t>(qwc, std::min(room, availContigQwc));
            st.inFifo.pushBytes(srcBase + srcOffset, chunk);
            madr += chunk * 16u;
            qwc -= chunk;
        }
        else
        {
            std::array<uint8_t, 16> qw{};
            std::memcpy(qw.data(), srcBase + srcOffset, 16u);
            if (traceIpuBufferWritesEnabled() && madr >= 0x00AC7300u && madr < 0x00AC8300u)
            {
                static uint32_t bufferSnapshots = 0u;
                if (bufferSnapshots < 32u)
                {
                    std::fprintf(stderr,
                                 "[GT3-IPU-DMA4-BUFFER-SNAPSHOT] n=%u madr=0x%08x host=%p qwc=%u fifo=%zu data=",
                                 bufferSnapshots++, madr, static_cast<void *>(srcBase + srcOffset),
                                 qwc, st.inFifo.size());
                    const size_t preview = std::min<size_t>(64u, srcLimit - srcOffset);
                    for (size_t byte = 0u; byte < preview; ++byte)
                        std::fprintf(stderr, "%s%02x", byte == 0u ? "" : ",", srcBase[srcOffset + byte]);
                    std::fprintf(stderr, "\n");
                }
            }
            if (traceIpuBdecInputEnabled())
            {
                static uint32_t tracedDmaQw = 0u;
                const uint32_t index = tracedDmaQw++;
                if (index < 64u || index % 1024u == 0u)
                    std::fprintf(stderr, "[GT3-IPU-DMA4-INPUT] qw=%u madr=0x%08x data=%02x,%02x,%02x,%02x\n",
                                 index, madr, qw[0], qw[1], qw[2], qw[3]);
            }
            st.inFifo.push_back(qw);

            madr += 16u;
            qwc -= 1u;
        }
        io.slot(kDma4Base + 0x10u) = madr;
        io.slot(kDma4Base + 0x20u) = qwc;

        if (qwc == 0u)
        {
            if (mode == 0u)
            {
                completeDmacChannel(kDma4Base, 4u);
                break;
            }
            else if (mode == 1u)
            {
                const uint32_t curTagId = (chcr >> 28u) & 0x7u;
                const bool curTagIrq = ((chcr >> 31u) & 0x1u) != 0u;
                const bool curEnd = (curTagId == 0u) || (curTagId == 7u) ||
                                    (curTagId == 6u && asp == 0u) ||
                                    (curTagIrq && tieEnabled);
                if (curEnd)
                {
                    completeDmacChannel(kDma4Base, 4u);
                    break;
                }
            }
        }
    }
}

void PS2Memory::drainIpuOutFifo()
{
    IpuState &st = ipuFor(this);
    if (st.outFifo.empty())
        return;

    static constexpr uint32_t kDma3Base = 0x1000B000u;
    IoFastTable &io = ioTableFor(this);
    uint32_t chcr = io.readOrZero(kDma3Base);
    if ((chcr & 0x100u) == 0u)
        return;

    const uint32_t *dctrlPtr = io.findPtr(0x1000E000u);
    const bool dmacEnabled = (dctrlPtr == nullptr) || ((*dctrlPtr & 0x1u) != 0u);
    if (!dmacEnabled)
        return;

    const uint32_t *enablerPtr = io.findPtr(0x1000F520u);
    if (enablerPtr != nullptr && (*enablerPtr & 0x10000u) != 0u)
        return;

    uint32_t madr = io.slot(kDma3Base + 0x10u);
    uint32_t qwc = io.slot(kDma3Base + 0x20u) & 0xFFFFu;
    uint32_t sadr = io.slot(kDma3Base + 0x80u) & 0x3FF0u;

    const bool traceOut = traceIpuDma3AllEnabled() || traceIpuBufferWritesEnabled();
    while (!st.outFifo.empty() && qwc > 0u)
    {
        uint8_t *dstBase = nullptr;
        uint32_t dstOffset = 0u;
        uint32_t dstLimit = 0u;
        bool dstInSpr = false;
        if (!resolveDmaAddress(madr, dstBase, dstOffset, dstLimit, dstInSpr) || dstOffset + 16u > dstLimit)
        {
            break;
        }

        if (!traceOut)
        {
            const uint32_t availContigQwc = (dstLimit - dstOffset) >> 4u;
            const uint32_t chunk = std::min<uint32_t>(qwc, std::min<uint32_t>(static_cast<uint32_t>(st.outFifo.size()), availContigQwc));
            st.outFifo.drainBytes(dstBase + dstOffset, chunk);
            if (!dstInSpr)
                markModified(dstOffset, chunk * 16u);
            const uint32_t byteStep = chunk * 16u;
            madr = (madr & 0x80000000u) | ((madr + byteStep) & 0x7FFFFFF0u);
            sadr = (sadr + byteStep) & 0x3FF0u;
            qwc -= chunk;
            continue;
        }

        const auto &qw = st.outFifo.front();
        std::memcpy(dstBase + dstOffset, qw.data(), 16u);
        if (traceIpuDma3AllEnabled())
        {
            static uint32_t tracedDma3Writes = 0u;
            if (tracedDma3Writes < 64u)
            {
                std::fprintf(stderr,
                             "[GT3-IPU-DMA3-ALL] n=%u madr=0x%08x spr=%u qwc=%u host=%p data=",
                             tracedDma3Writes++, madr, dstInSpr ? 1u : 0u, qwc,
                             static_cast<void *>(dstBase + dstOffset));
                for (size_t byte = 0u; byte < qw.size(); ++byte)
                    std::fprintf(stderr, "%s%02x", byte == 0u ? "" : ",", qw[byte]);
                std::fprintf(stderr, "\n");
            }
        }
        if (!dstInSpr)
        {
            traceIpuDma3OutputWrite(dstOffset, qw.data(), 16u);
            markModified(dstOffset, 16u);
        }

        st.outFifo.pop_front();
        madr = (madr & 0x80000000u) | ((madr + 16u) & 0x7FFFFFF0u);
        sadr = (sadr + 16u) & 0x3FF0u;
        qwc -= 1u;
    }

    io.slot(kDma3Base + 0x10u) = madr;
    io.slot(kDma3Base + 0x20u) = qwc;
    io.slot(kDma3Base + 0x80u) = sadr;

    if (qwc == 0u)
    {
        completeDmacChannel(kDma3Base, 3u);
    }

    if (st.outFifo.empty() && st.pendingOutCommand != 0u)
    {
        const uint32_t finishedOp = st.pendingOutCommand;
        st.pendingOutCommand = 0u;
        // BDEC also completes with an IPU interrupt once its output is drained.
        if (!st.cmdBusy && (finishedOp == 1u || finishedOp == 2u || finishedOp == 7u || finishedOp == 8u))
        {
            queueCompletedIntcCause(8u);
        }
    }
}

uint32_t PS2Memory::ipuAvailableBits() const
{
    const IpuState &st = ipuFor(this);
    if (st.inFifo.empty())
        return 0u;
    const uint32_t totalBits = static_cast<uint32_t>(st.inFifo.size()) * 128u;
    return (totalBits > st.bitPos) ? (totalBits - st.bitPos) : 0u;
}

uint32_t PS2Memory::ipuPeekBits(uint32_t count) const
{
    if (count == 0u)
        return 0u;
    if (count > 32u)
        count = 32u;

    const IpuState &st = ipuFor(this);
    const uint32_t curBit = st.bitPos;
    const uint32_t maxBits = static_cast<uint32_t>(st.inFifo.size()) * 128u;
    if (curBit >= maxBits)
        return 0u;

    const uint32_t avail = maxBits - curBit;
    const uint32_t n = (count < avail) ? count : avail;

    const uint32_t startByte = curBit >> 3u;
    const uint32_t bitOffset = curBit & 7u;
    const uint32_t qwIdx = startByte >> 4u;
    const uint32_t byteIdx = startByte & 0xFu;

    if (byteIdx <= 8u)
    {
        uint64_t raw64 = 0u;
        std::memcpy(&raw64, &st.inFifo[qwIdx][byteIdx], sizeof(raw64));
#if defined(_MSC_VER)
        const uint64_t be = _byteswap_uint64(raw64);
#else
        const uint64_t be = __builtin_bswap64(raw64);
#endif
        const uint32_t extracted = static_cast<uint32_t>((be << bitOffset) >> (64u - n));
        return extracted << (count - n);
    }

    const uint32_t numBytes = (bitOffset + n + 7u) >> 3u;
    uint64_t val = 0u;
    for (uint32_t b = 0u; b < numBytes; ++b)
    {
        const uint32_t totalByte = startByte + b;
        val = (val << 8u) | st.inFifo[totalByte >> 4u][totalByte & 0xFu];
    }

    const uint32_t shift = (numBytes * 8u) - bitOffset - n;
    const uint64_t mask = (n == 32u) ? 0xFFFFFFFFu : ((1ull << n) - 1ull);
    const uint32_t extracted = static_cast<uint32_t>((val >> shift) & mask);
    return extracted << (count - n);
}

bool PS2Memory::ipuAdvanceBits(uint32_t count)
{
    if (count == 0u)
        return true;
    IpuState &st = ipuFor(this);
    auto availNow = [&]() noexcept -> uint32_t {
        const uint32_t totalBits = static_cast<uint32_t>(st.inFifo.size()) * 128u;
        return (totalBits > st.bitPos) ? (totalBits - st.bitPos) : 0u;
    };
    if (availNow() < count)
    {
        refillIpuInFifo();
        if (availNow() < count)
            return false;
    }

    st.bitPos += count;
    const uint32_t qwsDone = st.bitPos >> 7u;
    if (qwsDone > 0u && !st.inFifo.empty())
    {
        st.inFifo.pop_front_n(qwsDone);
        st.bitPos = st.inFifo.empty() ? 0u : (st.bitPos & 127u);
    }
    if (st.inFifo.size() < 3u && (ioTableFor(this).readOrZero(0x1000B400u) & 0x100u) != 0u)
    {
        refillIpuInFifo();
    }
    return true;
}

void PS2Memory::executeIpuCommand(uint32_t cmd)
{
    if (traceIpuEnabled())
        std::fprintf(stderr, "[GT3-IPU-CMD] cmd=0x%08x inFifo=%zu\n", cmd, ipuFor(this).inFifo.size());
    IpuState &st = ipuFor(this);
    st.regsClean = false;
    st.pendingCmd = cmd;
    st.pendingFbApplied = false;
    st.pendingBytesDone = 0u;
    st.cmdBusy = true;

    const uint32_t op = (cmd >> 28u) & 0xFu;
    if (op == 0x4u && !traceIpuEnabled()) // FDEC fast path when bits are buffered and output is idle
    {
        const uint32_t fb = cmd & 0x3Fu;
        const uint32_t totalBits = static_cast<uint32_t>(st.inFifo.size()) * 128u;
        const uint32_t avail = (totalBits > st.bitPos) ? (totalBits - st.bitPos) : 0u;
        if (avail >= fb + 32u && st.outFifo.empty())
        {
            const uint32_t nextBitPos = st.bitPos + fb;
            const uint32_t qwsDone = nextBitPos >> 7u;
            const size_t remainQwc = (qwsDone > 0u) ? (st.inFifo.size() - std::min<size_t>(qwsDone, st.inFifo.size())) : st.inFifo.size();
            const bool dma4Running = (ioTableFor(this).readOrZero(0x1000B400u) & 0x100u) != 0u;
            if (!dma4Running || remainQwc >= 10u)
            {
                if (qwsDone > 0u)
                {
                    st.inFifo.pop_front_n(qwsDone);
                    st.bitPos = st.inFifo.empty() ? 0u : (nextBitPos & 127u);
                }
                else
                {
                    st.bitPos = nextBitPos;
                }
                const uint32_t val = ipuPeekBits(32u);
                st.pendingFbApplied = true;
                st.cmdResult = val;
                st.topResult = val;
                st.cmdBusy = false;
                syncIpuRegisters();
                st.regsClean = (st.pendingOutCommand == 0u);
                return;
            }
        }
    }
    if (op == 0x1u) // IDEC initialization
    {
        const auto initialDc = static_cast<int16_t>(128u << ((st.ctrl >> 16u) & 0x3u));
        st.bdecDcPred[0] = initialDc;
        st.bdecDcPred[1] = initialDc;
        st.bdecDcPred[2] = initialDc;
        st.ctrl &= ~(0x8000u | 0x4000u | 0x3F00u); // Clear SCD, ECD, CBP
    }
    else if (op == 0x2u) // BDEC initialization
    {
        st.bdecCbpDecoded = false;
        st.bdecCbp = 0x3Fu;
        st.bdecBlockIdx = 0u;
        st.bdecDcDecoded = false;
        st.bdecCoeffIdx = 0u;
        std::memset(st.bdecBlocks, 0, sizeof(st.bdecBlocks));
        if ((cmd & (1u << 26u)) != 0u) // DCR: reset DC prediction
        {
            const auto initialDc = static_cast<int16_t>(128u << ((st.ctrl >> 16u) & 0x3u));
            st.bdecDcPred[0] = initialDc;
            st.bdecDcPred[1] = initialDc;
            st.bdecDcPred[2] = initialDc;
        }
        st.ctrl &= ~(0x8000u | 0x4000u | 0x3F00u); // Clear SCD, ECD, CBP
    }
    else if (op == 0x7u || op == 0x8u) // CSC / PACK
    {
        st.pendingMbcRemaining = cmd & 0x7FFu;
    }

    pumpIpu();
}

void PS2Memory::pumpIpu()
{
    IpuState &st = ipuFor(this);
    refillIpuInFifo();
    drainIpuOutFifo();

    auto updateCleanFlag = [&]() noexcept {
        if (st.cmdBusy)
        {
            st.regsClean = false;
            return;
        }
        const IoFastTable &io = ioTableFor(this);
        const bool dma3Running = (io.readOrZero(0x1000B000u) & 0x100u) != 0u;
        const bool dma4Running = (io.readOrZero(0x1000B400u) & 0x100u) != 0u;
        st.regsClean = !(st.pendingOutCommand != 0u && st.outFifo.empty()) &&
                       (st.outFifo.empty() || !dma3Running) &&
                       (st.inFifo.size() >= 10u || !dma4Running);
    };

    if (!st.cmdBusy)
    {
        if (ipuAvailableBits() >= 32u)
        {
            st.topResult = ipuPeekBits(32u);
        }
        syncIpuRegisters();
        updateCleanFlag();
        return;
    }

    const uint32_t cmd = ipuFor(this).pendingCmd;
    const uint32_t op = (cmd >> 28u) & 0xFu;

    switch (op)
    {
    case 0x0u: // BCLR
    {
        ipuFor(this).inFifo.clear();
        ipuFor(this).outFifo.clear();
        ipuFor(this).pendingOutCommand = 0u;
        ipuFor(this).bitPos = cmd & 0x7Fu;
        ipuFor(this).ctrl &= ~(0x8000u | 0x4000u);
        ipuFor(this).cmdBusy = false;
        refillIpuInFifo();
        if (ipuAvailableBits() >= 32u)
        {
            ipuFor(this).topResult = ipuPeekBits(32u);
        }
        break;
    }
    case 0x4u: // FDEC
    {
        const uint32_t fb = cmd & 0x3Fu;
        if (!ipuFor(this).pendingFbApplied)
        {
            if (!ipuAdvanceBits(fb))
                break;
            ipuFor(this).pendingFbApplied = true;
        }
        if (ipuAvailableBits() < 32u)
        {
            refillIpuInFifo();
            if (ipuAvailableBits() < 32u)
                break;
        }

        const uint32_t val = ipuPeekBits(32u);
        ipuFor(this).cmdResult = val;
        ipuFor(this).topResult = val;
        ipuFor(this).cmdBusy = false;
        break;
    }
    case 0x3u: // VDEC
    {
        const uint32_t fb = cmd & 0x3Fu;
        if (!ipuFor(this).pendingFbApplied)
        {
            if (!ipuAdvanceBits(fb))
                break;
            ipuFor(this).pendingFbApplied = true;
        }
        uint32_t avail = ipuAvailableBits();
        if (avail < 32u)
        {
            refillIpuInFifo();
            avail = ipuAvailableBits();
        }
        if (avail == 0u)
            break;

        const uint32_t tbl = (cmd >> 26u) & 0x3u;
        const uint32_t peek32 = ipuPeekBits(std::min<uint32_t>(avail, 32u)) << (avail < 32u ? (32u - avail) : 0u);
        uint8_t vlcLen = 0u;
        int16_t vlcVal = 0;
        bool matched = false;

        if (tbl == 0u) // MBAI
        {
            matched = matchVlcTable(kMpegMbaiTable, peek32, avail, vlcLen, vlcVal);
            if (!matched && avail < 11u)
                break;
        }
        else if (tbl == 1u) // MBType
        {
            const uint32_t pct = (ipuFor(this).ctrl >> 24u) & 0x7u;
            if (pct == 1u)
                matched = matchVlcTable(kMpegMbTypeI, peek32, avail, vlcLen, vlcVal);
            else if (pct == 2u)
                matched = matchVlcTable(kMpegMbTypeP, peek32, avail, vlcLen, vlcVal);
            else if (pct == 3u)
                matched = matchVlcTable(kMpegMbTypeB, peek32, avail, vlcLen, vlcVal);
            else
            {
                vlcLen = 1u;
                vlcVal = 0x01;
                matched = true;
            }
            if (!matched && avail < 6u)
                break;
        }
        else if (tbl == 2u) // MotionCode
        {
            if ((peek32 >> 31u) == 1u)
            {
                vlcLen = 1u;
                vlcVal = 0;
                matched = true;
            }
            else
            {
                for (const auto &entry : kMpegMotionTable)
                {
                    if (avail >= static_cast<uint32_t>(entry.len + 1u))
                    {
                        const uint32_t top = peek32 >> (32u - entry.len);
                        if (top == entry.code)
                        {
                            const uint32_t sign = (peek32 >> (32u - entry.len - 1u)) & 0x1u;
                            vlcLen = entry.len + 1u;
                            vlcVal = sign ? static_cast<int16_t>(-entry.val) : entry.val;
                            matched = true;
                            break;
                        }
                    }
                }
                if (!matched && avail < 11u)
                    break;
            }
        }
        else if (tbl == 3u) // DMVector
        {
            if ((peek32 >> 31u) == 0u)
            {
                vlcLen = 1u;
                vlcVal = 0;
                matched = true;
            }
            else if (avail >= 2u)
            {
                const uint32_t top2 = peek32 >> 30u;
                vlcLen = 2u;
                vlcVal = (top2 == 2u) ? 1 : -1;
                matched = true;
            }
            else
            {
                break;
            }
        }

        if (!matched)
        {
            ipuFor(this).ctrl |= 0x4000u; // ECD
            vlcLen = 1u;
            vlcVal = 0;
        }

        ipuAdvanceBits(vlcLen);
        ipuFor(this).cmdResult = (static_cast<uint32_t>(vlcLen) << 16u) | (static_cast<uint32_t>( static_cast<uint16_t>(vlcVal) ));
        if (ipuAvailableBits() >= 32u)
            ipuFor(this).topResult = ipuPeekBits(32u);
        ipuFor(this).cmdBusy = false;
        break;
    }
    case 0x5u: // SETIQ
    {
        const uint32_t fb = cmd & 0x3Fu;
        const uint32_t iqmIdx = (cmd >> 27u) & 0x1u;
        if (!ipuFor(this).pendingFbApplied)
        {
            if (!ipuAdvanceBits(fb))
                break;
            ipuFor(this).pendingFbApplied = true;
        }
        while (ipuFor(this).pendingBytesDone < 64u)
        {
            if (ipuAvailableBits() < 8u)
                break;
            // Quantizer matrices in MPEG-2 / PS2 IPU SETIQ arrive in standard zig-zag order (scan[0]);
            // store in raster order to match kDefaultIntraIqm and BDEC's pos = kMpegZigZag[as][idx].
            const uint8_t rasterPos = kMpegZigZag[0][ipuFor(this).pendingBytesDone];
            ipuFor(this).iqm[iqmIdx][rasterPos] = static_cast<uint8_t>(ipuPeekBits(8u));
            ipuAdvanceBits(8u);
            ++ipuFor(this).pendingBytesDone;
        }
        if (ipuFor(this).pendingBytesDone >= 64u)
        {
            ipuFor(this).cmdBusy = false;
        }
        break;
    }
    case 0x6u: // SETVQ
    {
        while (ipuFor(this).pendingBytesDone < 16u)
        {
            if (ipuAvailableBits() < 16u)
                break;
            ipuFor(this).vqclut[ipuFor(this).pendingBytesDone] = static_cast<uint16_t>(ipuPeekBits(16u));
            ipuAdvanceBits(16u);
            ++ipuFor(this).pendingBytesDone;
        }
        if (ipuFor(this).pendingBytesDone >= 16u)
        {
            ipuFor(this).cmdBusy = false;
        }
        break;
    }
    case 0x9u: // SETTH
    {
        ipuFor(this).th0 = cmd & 0x1FFu;
        ipuFor(this).th1 = (cmd >> 16u) & 0x1FFu;
        ipuFor(this).cmdBusy = false;
        break;
    }
    case 0x2u: // BDEC
    {
        const uint32_t fb = cmd & 0x3Fu;
        const bool mbi = ((cmd >> 27u) & 0x1u) != 0u;
        const bool dcr = ((cmd >> 26u) & 0x1u) != 0u;
        const bool dt = ((cmd >> 25u) & 0x1u) != 0u;
        const uint32_t qsc = (cmd >> 16u) & 0x1Fu;
        (void)dcr;

        if (traceIpuBdecInputEnabled() && !ipuFor(this).pendingFbApplied)
        {
            static uint32_t tracedBdec = 0u;
            const uint32_t index = tracedBdec++;
            if (index < 4u || index % 128u == 0u)
                std::fprintf(stderr, "[GT3-IPU-BDEC-INPUT] mb=%u cmd=0x%08x ctrl=0x%08x ivf=%u bits=%u top=0x%08x fifo=%zu\n",
                             index, cmd, ipuFor(this).ctrl,
                             (ipuFor(this).ctrl >> 21u) & 1u,
                             ipuAvailableBits(), ipuPeekBits(32u), ipuFor(this).inFifo.size());
        }

        if (!ipuFor(this).pendingFbApplied)
        {
            if (!ipuAdvanceBits(fb))
                break;
            ipuFor(this).pendingFbApplied = true;
        }

        if (!ipuFor(this).bdecCbpDecoded)
        {
            if (mbi)
            {
                ipuFor(this).bdecCbp = 0x3Fu;
                ipuFor(this).bdecCbpDecoded = true;
            }
            else
            {
                const uint32_t avail = ipuAvailableBits();
                if (avail == 0u)
                    break;
                const uint32_t peek32 = ipuPeekBits(std::min<uint32_t>(avail, 32u)) << (avail < 32u ? (32u - avail) : 0u);
                uint8_t cbpLen = 0u;
                int16_t cbpVal = 0;
                if (matchVlcTable(kMpegCbpTable, peek32, avail, cbpLen, cbpVal))
                {
                    ipuAdvanceBits(cbpLen);
                    ipuFor(this).bdecCbp = static_cast<uint32_t>(cbpVal) & 0x3Fu;
                    ipuFor(this).bdecCbpDecoded = true;
                }
                else if (avail < 9u)
                {
                    break;
                }
                else
                {
                    ipuFor(this).ctrl |= 0x4000u; // ECD
                    ipuFor(this).bdecCbp = 0u;
                    ipuFor(this).bdecCbpDecoded = true;
                }
            }
        }

        const bool mp1 = ((ipuFor(this).ctrl >> 23u) & 0x1u) != 0u;
        const bool qst = ((ipuFor(this).ctrl >> 22u) & 0x1u) != 0u;
        const bool ivf = ((ipuFor(this).ctrl >> 21u) & 0x1u) != 0u;
        const bool as = ((ipuFor(this).ctrl >> 20u) & 0x1u) != 0u;
        const uint32_t idp = (ipuFor(this).ctrl >> 16u) & 0x3u;
        const int32_t dcMult = (idp == 0u) ? 8 : (idp == 1u ? 4 : (idp == 2u ? 2 : 1));
        const int32_t quantScale = qst ? static_cast<int32_t>(kMpegQuantScaleNonLinear[qsc]) : static_cast<int32_t>(qsc * 2u);
        const bool useTable1 = mbi && ivf;
        const auto &dctLut = getDctFastLut(useTable1);
        const uint8_t *zigZag = kMpegZigZag[as ? 1 : 0];
        const uint8_t *iqm = ipuFor(this).iqm[mbi ? 0 : 1];

        bool needMoreBits = false;
        while (ipuFor(this).bdecBlockIdx < 6u && (ipuFor(this).ctrl & (0x8000u | 0x4000u)) == 0u)
        {
            const uint32_t blk = ipuFor(this).bdecBlockIdx;
            if ((ipuFor(this).bdecCbp & (1u << (5u - blk))) == 0u)
            {
                ++ipuFor(this).bdecBlockIdx;
                ipuFor(this).bdecDcDecoded = false;
                ipuFor(this).bdecCoeffIdx = 0u;
                continue;
            }

            if (mbi && !ipuFor(this).bdecDcDecoded)
            {
                uint32_t avail = ipuAvailableBits();
                if (avail < 32u)
                {
                    refillIpuInFifo();
                    avail = ipuAvailableBits();
                }
                if (avail == 0u)
                {
                    needMoreBits = true;
                    break;
                }
                const uint32_t peek32 = ipuPeekBits(std::min<uint32_t>(avail, 32u)) << (avail < 32u ? (32u - avail) : 0u);
                uint8_t sizeLen = 0u;
                int16_t dcSize = 0;
                const bool matchedDc = (blk < 4u)
                                           ? matchVlcTable(kMpegDcLumTable, peek32, avail, sizeLen, dcSize)
                                           : matchVlcTable(kMpegDcChromTable, peek32, avail, sizeLen, dcSize);
                if (!matchedDc)
                {
                    if (avail < 10u)
                    {
                        needMoreBits = true;
                        break;
                    }
                    ipuFor(this).ctrl |= 0x4000u; // ECD
                    break;
                }
                if (avail < static_cast<uint32_t>(sizeLen + dcSize))
                {
                    needMoreBits = true;
                    break;
                }
                ipuAdvanceBits(sizeLen);
                int32_t dcDiff = 0;
                if (dcSize > 0)
                {
                    const uint32_t rawDiff = ipuPeekBits(static_cast<uint32_t>(dcSize));
                    ipuAdvanceBits(static_cast<uint32_t>(dcSize));
                    if ((rawDiff & (1u << (dcSize - 1))) == 0u)
                        dcDiff = static_cast<int32_t>(rawDiff) - ((1 << dcSize) - 1);
                    else
                        dcDiff = static_cast<int32_t>(rawDiff);
                }
                const uint32_t cc = (blk < 4u) ? 0u : (blk == 4u ? 1u : 2u);
                ipuFor(this).bdecDcPred[cc] = static_cast<int16_t>(ipuFor(this).bdecDcPred[cc] + dcDiff);
                ipuFor(this).bdecBlocks[blk][0] =
                    static_cast<int16_t>(std::clamp<int32_t>(static_cast<int32_t>(ipuFor(this).bdecDcPred[cc]) * dcMult, -2048, 2047));
                ipuFor(this).bdecDcDecoded = true;
                ipuFor(this).bdecCoeffIdx = 1u;
                if (traceIpuBdecCoeffsEnabled())
                {
                    static uint32_t tracedDcBlocks = 0u;
                    const uint32_t index = tracedDcBlocks++;
                    if (index < 24u)
                        std::fprintf(stderr,
                                     "[GT3-IPU-BDEC-AFTER-DC] block=%u mb_block=%u dc=%d bits=%u next=0x%04x ivf=%u\n",
                                     index, blk, ipuFor(this).bdecBlocks[blk][0], ipuAvailableBits(),
                                     ipuPeekBits(16u), ivf ? 1u : 0u);
                }
            }

            // Decode DCT coefficients until EOB
            bool blockDone = false;
            while (!blockDone)
            {
                uint32_t avail = ipuAvailableBits();
                if (avail < 24u)
                {
                    refillIpuInFifo();
                    avail = ipuAvailableBits();
                }
                if (avail < 2u)
                {
                    needMoreBits = true;
                    break;
                }
                const uint32_t peek32 = (avail >= 32u)
                                            ? ipuPeekBits(32u)
                                            : (ipuPeekBits(avail) << (32u - avail));

                // First coefficient of Non-Intra block: '1s' (2 bits) is run=0, level=1 (NOT EOB)
                if (!mbi && ipuFor(this).bdecCoeffIdx == 0u && ((peek32 >> 31u) == 1u))
                {
                    const uint32_t sign = (peek32 >> 30u) & 0x1u;
                    ipuAdvanceBits(2u);
                    const uint8_t pos = zigZag[0];
                    int32_t val = (3 * quantScale * static_cast<int32_t>(iqm[pos])) >> 5;
                    if (mp1 && (val & 1) == 0 && val > 0)
                        val -= 1;
                    int32_t sval = sign ? -val : val;
                    sval = std::clamp<int32_t>(sval, -2048, 2047);
                    ipuFor(this).bdecBlocks[blk][pos] = static_cast<int16_t>(sval);
                    ipuFor(this).bdecCoeffIdx = 1u;
                    continue;
                }

                const DctFastLutEntry ent = dctLut[peek32 >> 16u];
                if (ent.flags == 3u) // EOB
                {
                    if (avail < ent.totalLen)
                    {
                        needMoreBits = true;
                        break;
                    }
                    ipuAdvanceBits(ent.totalLen);
                    blockDone = true;
                    break;
                }
                if (ent.flags == 4u) // Escape (24 bits)
                {
                    if (avail < 24u)
                    {
                        needMoreBits = true;
                        break;
                    }
                    const uint32_t esc = peek32 >> 8u;
                    ipuAdvanceBits(24u);
                    const uint32_t run = (esc >> 12u) & 0x3Fu;
                    int32_t signedLevel = static_cast<int32_t>(esc & 0xFFFu);
                    if ((signedLevel & 0x800) != 0)
                        signedLevel -= 0x1000;
                    const uint32_t idx = ipuFor(this).bdecCoeffIdx + run;
                    if (idx < 64u && signedLevel != 0)
                    {
                        const uint8_t pos = zigZag[idx];
                        const int32_t absLevel = std::abs(signedLevel);
                        int32_t val = mbi
                                          ? ((2 * absLevel * quantScale * static_cast<int32_t>(iqm[pos])) >> 5)
                                          : (((2 * absLevel + 1) * quantScale * static_cast<int32_t>(iqm[pos])) >> 5);
                        if (mp1 && !mbi && (val & 1) == 0 && val > 0)
                            val -= 1;
                        int32_t sval = (signedLevel < 0) ? -val : val;
                        sval = std::clamp<int32_t>(sval, -2048, 2047);
                        ipuFor(this).bdecBlocks[blk][pos] = static_cast<int16_t>(sval);
                    }
                    ipuFor(this).bdecCoeffIdx = idx + 1u;
                    continue;
                }
                if (ent.flags == 1u || ent.flags == 2u)
                {
                    if (avail < ent.totalLen)
                    {
                        needMoreBits = true;
                        break;
                    }
                    int32_t signedLevel = static_cast<int32_t>(ent.signedLevel);
                    if (ent.flags == 2u)
                    {
                        const uint32_t sign = (peek32 >> 15u) & 0x1u;
                        if (sign != 0u)
                            signedLevel = -signedLevel;
                    }
                    ipuAdvanceBits(ent.totalLen);
                    const uint32_t idx = ipuFor(this).bdecCoeffIdx + ent.run;
                    if (idx < 64u)
                    {
                        const uint8_t pos = zigZag[idx];
                        const int32_t absLevel = std::abs(signedLevel);
                        int32_t val = mbi
                                          ? ((2 * absLevel * quantScale * static_cast<int32_t>(iqm[pos])) >> 5)
                                          : (((2 * absLevel + 1) * quantScale * static_cast<int32_t>(iqm[pos])) >> 5);
                        if (mp1 && !mbi && (val & 1) == 0 && val > 0)
                            val -= 1;
                        int32_t sval = (signedLevel < 0) ? -val : val;
                        sval = std::clamp<int32_t>(sval, -2048, 2047);
                        ipuFor(this).bdecBlocks[blk][pos] = static_cast<int16_t>(sval);
                    }
                    ipuFor(this).bdecCoeffIdx = idx + 1u;
                    continue;
                }

                // Invalid VLC code or Start Code
                if (avail < 17u)
                {
                    needMoreBits = true;
                    break;
                }
                if (avail >= 24u && (peek32 >> 8u) == 0x000001u)
                {
                    ipuFor(this).ctrl |= 0x8000u; // SCD
                }
                else
                {
                    ipuFor(this).ctrl |= 0x4000u; // ECD
                }
                blockDone = true;
                break;
            }

            if (needMoreBits)
                break;

            if ((ipuFor(this).ctrl & (0x8000u | 0x4000u)) == 0u)
            {
                if (!mp1)
                {
                    // ISO/IEC 13818-2 Section 7.4.4 mismatch control (oddification)
                    int16_t *blkData = ipuFor(this).bdecBlocks[blk];
                    int32_t sum = 0;
                    for (int i = 0; i < 64; ++i)
                        sum += blkData[i];
                    if ((sum & 1) == 0)
                        blkData[63] ^= 1;
                }
                if (traceIpuBdecCoeffsEnabled())
                {
                    static uint32_t tracedBlocks = 0u;
                    const uint32_t index = tracedBlocks++;
                    if (index < 24u || index % 7680u == 0u)
                    {
                        const int16_t *block = ipuFor(this).bdecBlocks[blk];
                        const auto range = std::minmax_element(block, block + 64u);
                        const auto acCount = std::count_if(block + 1u, block + 64u,
                                                           [](int16_t value) { return value != 0; });
                        std::fprintf(stderr,
                                     "[GT3-IPU-BDEC-COEFF] block=%u mb_block=%u dc=%d ac=%zu range=%d..%d first=%d,%d,%d,%d qsc=%u qscale=%d ivf=%u\n",
                                     index, blk, block[0], static_cast<size_t>(acCount),
                                     *range.first, *range.second, block[1], block[2], block[3], block[4],
                                     qsc, quantScale, ivf ? 1u : 0u);
                    }
                }
                idct8x8(ipuFor(this).bdecBlocks[blk]);
                ++ipuFor(this).bdecBlockIdx;
                ipuFor(this).bdecDcDecoded = false;
                ipuFor(this).bdecCoeffIdx = 0u;
            }
        }

        if (needMoreBits)
            break;

        // BDEC exposes six IDCT blocks as a 16-bit macroblock (48 QWs):
        // 16x16 Y followed by 8x8 Cb and 8x8 Cr planes. The blocks are
        // ordered Y(0..3), Cb(4), Cr(5), tiled into planar order (honoring DT Field/Frame DCT).
        static const bool traceIpuBdecOut = (std::getenv("GT3_TRACE_IPU_BDEC_OUTPUT") != nullptr);
        if (traceIpuBdecOut)
        {
            static uint32_t tracedMacroblocks = 0u;
                const uint32_t index = tracedMacroblocks++;
                if (index < 4u || index % 128u == 0u || index == 1279u)
            {
                const int16_t *samples = &ipuFor(this).bdecBlocks[0][0];
                const auto range = std::minmax_element(samples, samples + 384u);
                const auto nonzero = std::count_if(samples, samples + 384u,
                                                   [](int16_t value) { return value != 0; });
                std::fprintf(stderr,
                             "[GT3-IPU-BDEC-OUTPUT] mb=%u min=%d max=%d nonzero=%zu first=%d,%d,%d,%d ecd=%u scd=%u\n",
                             index, *range.first, *range.second,
                             static_cast<size_t>(nonzero), samples[0], samples[1], samples[2], samples[3],
                             (ipuFor(this).ctrl & 0x4000u) != 0u,
                             (ipuFor(this).ctrl & 0x8000u) != 0u);
            }
        }
        ipuFor(this).ctrl = (ipuFor(this).ctrl & ~0x3F00u) | ((ipuFor(this).bdecCbp & 0x3Fu) << 8u);
        std::array<int16_t, 384> macroblock{};
        auto copyLumBlock = [&](uint32_t blockIndex, uint32_t blockX, uint32_t blockY)
        {
            const uint32_t fieldParity = blockIndex >> 1u;
            for (uint32_t y = 0u; y < 8u; ++y)
            {
                const uint32_t dstY = dt ? (y * 2u + fieldParity) : (blockY + y);
                for (uint32_t x = 0u; x < 8u; ++x)
                {
                    macroblock[dstY * 16u + blockX + x] = ipuFor(this).bdecBlocks[blockIndex][y * 8u + x];
                }
            }
        };
        auto copyChromaBlock = [&](uint32_t blockIndex, uint32_t planeOffset)
        {
            for (uint32_t y = 0u; y < 8u; ++y)
            {
                for (uint32_t x = 0u; x < 8u; ++x)
                {
                    macroblock[planeOffset + y * 8u + x] = ipuFor(this).bdecBlocks[blockIndex][y * 8u + x];
                }
            }
        };
        copyLumBlock(0u, 0u, 0u);
        copyLumBlock(1u, 8u, 0u);
        copyLumBlock(2u, 0u, 8u);
        copyLumBlock(3u, 8u, 8u);
        copyChromaBlock(4u, 256u);
        copyChromaBlock(5u, 320u);
        const uint8_t *macroblockBytes = reinterpret_cast<const uint8_t *>(macroblock.data());
        for (uint32_t q = 0u; q < 48u; ++q)
        {
            std::array<uint8_t, 16> qw{};
            std::memcpy(qw.data(), macroblockBytes + q * 16u, 16u);
            ipuFor(this).outFifo.push_back(qw);
        }
        ipuFor(this).pendingOutCommand = 2u;
        ipuFor(this).cmdBusy = false;
        drainIpuOutFifo();
        if (traceIpuDma3AllEnabled())
        {
            static uint32_t tracedBdecDma3State = 0u;
            const uint32_t index = tracedBdecDma3State++;
            if (index < 8u || index % 128u == 0u)
            {
                static constexpr uint32_t kDma3Base = 0x1000B000u;
                const auto reg = [&](uint32_t offset) -> uint32_t
                {
                    return ioReadOrZeroFast(ioTableFor(this), m_ioRegisters, kDma3Base + offset);
                };
                std::fprintf(stderr,
                             "[GT3-IPU-DMA3-STATE] mb=%u chcr=0x%08x madr=0x%08x qwc=%u out_fifo=%zu busy=%u pending=%u\n",
                             index, reg(0u), reg(0x10u), reg(0x20u) & 0xFFFFu,
                             ipuFor(this).outFifo.size(), ipuFor(this).cmdBusy ? 1u : 0u,
                             ipuFor(this).pendingOutCommand);
            }
        }
        if (ipuAvailableBits() >= 32u)
            ipuFor(this).topResult = ipuPeekBits(32u);
        break;
    }
    case 0x7u: // CSC
    {
        // Accumulate macroblocks of 384 bytes (24 QWs) from inFifo into a local buffer
        static thread_local uint8_t s_cscMbBuf[384];
        while (ipuFor(this).pendingMbcRemaining > 0u)
        {
            while (ipuFor(this).pendingBytesDone < 384u)
            {
                refillIpuInFifo();
                if (ipuFor(this).inFifo.empty())
                    break;
                std::memcpy(s_cscMbBuf + ipuFor(this).pendingBytesDone, ipuFor(this).inFifo.front().data(), 16u);
                ipuFor(this).inFifo.pop_front();
                ipuFor(this).pendingBytesDone += 16u;
            }
            if (ipuFor(this).pendingBytesDone < 384u)
                break;

            static const bool traceIpuCscIn = (std::getenv("GT3_TRACE_IPU_CSC_INPUT") != nullptr);
            if (traceIpuCscIn)
            {
                static uint32_t tracedMacroblocks = 0u;
                const uint32_t index = tracedMacroblocks++;
                if (index < 4u || index % 128u == 0u || index == 1279u)
                {
                    const auto y = std::minmax_element(s_cscMbBuf, s_cscMbBuf + 256u);
                    const auto cb = std::minmax_element(s_cscMbBuf + 256u, s_cscMbBuf + 320u);
                    const auto cr = std::minmax_element(s_cscMbBuf + 320u, s_cscMbBuf + 384u);
                    std::fprintf(stderr,
                                 "[GT3-IPU-CSC-INPUT] mb=%u y=%u..%u cb=%u..%u cr=%u..%u first=%02x,%02x,%02x,%02x\n",
                                 index,
                                 static_cast<unsigned>(*y.first), static_cast<unsigned>(*y.second),
                                 static_cast<unsigned>(*cb.first), static_cast<unsigned>(*cb.second),
                                 static_cast<unsigned>(*cr.first), static_cast<unsigned>(*cr.second),
                                 s_cscMbBuf[0], s_cscMbBuf[1], s_cscMbBuf[2], s_cscMbBuf[3]);
                }
            }
            convertMacroblockYCbCrToRgba32(s_cscMbBuf, ipuFor(this).th0, ipuFor(this).th1, ipuFor(this).outFifo);
            ipuFor(this).pendingBytesDone = 0u;
            ipuFor(this).pendingMbcRemaining -= 1u;
            ipuFor(this).pendingOutCommand = 7u;
            drainIpuOutFifo();
        }
        if (ipuFor(this).pendingMbcRemaining == 0u)
        {
            ipuFor(this).cmdBusy = false;
            const size_t intcBefore = intcCausesFor(this).size();
            drainIpuOutFifo();
            // drainIpuOutFifo ja enfileira a causa 8 quando consegue; so completa se nao enfileirou
            // (o dreno final pode ter ocorrido com cmdBusy ainda true, zerando pendingOutCommand).
            if (ipuFor(this).outFifo.empty() && intcCausesFor(this).size() == intcBefore &&
                (ipuFor(this).pendingOutCommand == 7u || ipuFor(this).pendingOutCommand == 0u))
            {
                ipuFor(this).pendingOutCommand = 0u;
                queueCompletedIntcCause(8u);
            }
        }
        break;
    }
    case 0x1u: // IDEC
    {
        const uint32_t fb = cmd & 0x3Fu;
        if (!ipuFor(this).pendingFbApplied)
        {
            if (!ipuAdvanceBits(fb))
                break;
            ipuFor(this).pendingFbApplied = true;
        }

        const bool ofmRgb16 = ((cmd >> 27u) & 0x1u) != 0u;
        const bool sgn = ((cmd >> 25u) & 0x1u) != 0u;
        const bool dtd = ((cmd >> 24u) & 0x1u) != 0u;
        uint32_t curQsc = (cmd >> 16u) & 0x1Fu;

        const bool mp1 = ((ipuFor(this).ctrl >> 23u) & 0x1u) != 0u;
        const bool qst = ((ipuFor(this).ctrl >> 22u) & 0x1u) != 0u;
        const bool ivf = ((ipuFor(this).ctrl >> 21u) & 0x1u) != 0u;
        const bool as = ((ipuFor(this).ctrl >> 20u) & 0x1u) != 0u;
        const uint32_t idp = (ipuFor(this).ctrl >> 16u) & 0x3u;
        const int32_t dcMult = (idp == 0u) ? 8 : (idp == 1u ? 4 : (idp == 2u ? 2 : 1));
        const auto initialDc = static_cast<int16_t>(128u << idp);
        const auto &dctLut = getDctFastLut(ivf);
        const uint8_t *zigZag = kMpegZigZag[as ? 1 : 0];
        const uint8_t *iqm = ipuFor(this).iqm[0];

        static constexpr uint32_t kDma3Base = 0x1000B000u;
        const uint32_t initialD3Qwc = ioTableFor(this).readOrZero(kDma3Base + 0x20u) & 0xFFFFu;
        uint32_t decodedMbs = 0u;

        // Decode entire Intra slice (.IPU frame) until start code or input exhaustion.
        // Per PS2 EE Users Manual 4.4.2 (IDEC flowchart), macroblock 0 starts directly at
        // macroblock_type (no MBAI before the first macroblock); after each macroblock, IDEC
        // checks for a byte-aligned start code and otherwise decodes MBAI for the next MB.
        while (decodedMbs < 8192u && (ipuFor(this).ctrl & (0x8000u | 0x4000u)) == 0u)
        {
            if (ipuAvailableBits() < 32u)
                refillIpuInFifo();
            uint32_t avail = ipuAvailableBits();
            if (avail == 0u)
                break;

            if (decodedMbs > 0u)
            {
                // Check for byte-aligned start code (8+ leading zero bits cannot match any MBAI VLC)
                if (avail >= 8u && ipuPeekBits(8u) == 0u)
                {
                    const uint32_t remBits = ipuFor(this).bitPos & 7u;
                    if (remBits != 0u)
                        ipuAdvanceBits(8u - remBits);
                    for (uint32_t z = 0u; z < 32u; ++z)
                    {
                        if (ipuAvailableBits() < 24u)
                            refillIpuInFifo();
                        if (ipuAvailableBits() < 24u || ipuPeekBits(24u) == 0x000001u)
                            break;
                        if (ipuPeekBits(8u) == 0u)
                            ipuAdvanceBits(8u);
                        else
                            break;
                    }
                    ipuFor(this).ctrl |= 0x8000u; // SCD
                    break;
                }

                // 1. Decode macroblock_address_increment (MBAI) between macroblocks
                uint32_t mbInc = 0u;
                bool mbaiOk = false;
                for (uint32_t escLoop = 0u; escLoop < 16u; ++escLoop)
                {
                    if (ipuAvailableBits() < 16u)
                        refillIpuInFifo();
                    avail = ipuAvailableBits();
                    if (avail == 0u)
                        break;
                    const uint32_t peek32 = (avail >= 32u) ? ipuPeekBits(32u) : (ipuPeekBits(avail) << (32u - avail));
                    uint8_t mbaiLen = 0u;
                    int16_t mbaiVal = 0;
                    if (!matchVlcTable(kMpegMbaiTable, peek32, avail, mbaiLen, mbaiVal))
                        break;
                    ipuAdvanceBits(mbaiLen);
                    if (mbaiVal == 34) // macroblock_stuffing
                        continue;
                    if (mbaiVal == 35) // macroblock_escape
                    {
                        mbInc += 33u;
                        continue;
                    }
                    mbInc += static_cast<uint32_t>(mbaiVal);
                    mbaiOk = true;
                    break;
                }
                if (!mbaiOk)
                {
                    ipuFor(this).ctrl |= 0x4000u; // ECD
                    break;
                }
                if (mbInc > 1u)
                {
                    ipuFor(this).bdecDcPred[0] = initialDc;
                    ipuFor(this).bdecDcPred[1] = initialDc;
                    ipuFor(this).bdecDcPred[2] = initialDc;
                }
            }

            // 2. Decode macroblock_type (I-picture: '1' -> 0x01, '01' -> 0x11 with 5-bit QSC)
            if (ipuAvailableBits() < 16u)
                refillIpuInFifo();
            avail = ipuAvailableBits();
            if (avail == 0u)
            {
                ipuFor(this).ctrl |= 0x4000u;
                break;
            }
            {
                const uint32_t peek32 = (avail >= 32u) ? ipuPeekBits(32u) : (ipuPeekBits(avail) << (32u - avail));
                uint8_t mbtLen = 0u;
                int16_t mbtVal = 0;
                if (!matchVlcTable(kMpegMbTypeI, peek32, avail, mbtLen, mbtVal))
                {
                    ipuFor(this).ctrl |= 0x4000u;
                    break;
                }
                ipuAdvanceBits(mbtLen);
                if ((mbtVal & 0x10) != 0)
                {
                    if (ipuAvailableBits() < 5u)
                        refillIpuInFifo();
                    if (ipuAvailableBits() < 5u)
                    {
                        ipuFor(this).ctrl |= 0x4000u;
                        break;
                    }
                    curQsc = ipuPeekBits(5u);
                    ipuAdvanceBits(5u);
                }
            }

            // 3. Optional 1-bit dct_type when DTD == 1
            bool dt = false;
            if (dtd)
            {
                if (ipuAvailableBits() < 1u)
                    refillIpuInFifo();
                if (ipuAvailableBits() < 1u)
                {
                    ipuFor(this).ctrl |= 0x4000u;
                    break;
                }
                dt = (ipuPeekBits(1u) != 0u);
                ipuAdvanceBits(1u);
            }

            const int32_t quantScale = qst
                                           ? static_cast<int32_t>(kMpegQuantScaleNonLinear[curQsc & 0x1Fu])
                                           : static_cast<int32_t>((curQsc & 0x1Fu) * 2u);

            // 4. Decode 6 Intra 8x8 blocks (4 Y + Cb + Cr)
            std::memset(ipuFor(this).bdecBlocks, 0, sizeof(ipuFor(this).bdecBlocks));
            bool mbOk = true;
            for (uint32_t blk = 0u; blk < 6u; ++blk)
            {
                if (ipuAvailableBits() < 32u)
                    refillIpuInFifo();
                avail = ipuAvailableBits();
                if (avail == 0u)
                {
                    mbOk = false;
                    ipuFor(this).ctrl |= 0x4000u;
                    break;
                }
                const uint32_t dcPeek32 = (avail >= 32u) ? ipuPeekBits(32u) : (ipuPeekBits(avail) << (32u - avail));
                uint8_t sizeLen = 0u;
                int16_t dcSize = 0;
                const bool matchedDc = (blk < 4u)
                                           ? matchVlcTable(kMpegDcLumTable, dcPeek32, avail, sizeLen, dcSize)
                                           : matchVlcTable(kMpegDcChromTable, dcPeek32, avail, sizeLen, dcSize);
                if (!matchedDc || avail < static_cast<uint32_t>(sizeLen + dcSize))
                {
                    mbOk = false;
                    ipuFor(this).ctrl |= 0x4000u;
                    break;
                }
                ipuAdvanceBits(sizeLen);
                int32_t dcDiff = 0;
                if (dcSize > 0)
                {
                    const uint32_t rawDiff = ipuPeekBits(static_cast<uint32_t>(dcSize));
                    ipuAdvanceBits(static_cast<uint32_t>(dcSize));
                    if ((rawDiff & (1u << (dcSize - 1))) == 0u)
                        dcDiff = static_cast<int32_t>(rawDiff) - ((1 << dcSize) - 1);
                    else
                        dcDiff = static_cast<int32_t>(rawDiff);
                }
                const uint32_t cc = (blk < 4u) ? 0u : (blk == 4u ? 1u : 2u);
                ipuFor(this).bdecDcPred[cc] = static_cast<int16_t>(ipuFor(this).bdecDcPred[cc] + dcDiff);
                ipuFor(this).bdecBlocks[blk][0] =
                    static_cast<int16_t>(std::clamp<int32_t>(static_cast<int32_t>(ipuFor(this).bdecDcPred[cc]) * dcMult, -2048, 2047));

                uint32_t coeffIdx = 1u;
                bool blockDone = false;
                while (!blockDone)
                {
                    if (ipuAvailableBits() < 24u)
                        refillIpuInFifo();
                    avail = ipuAvailableBits();
                    if (avail < 2u)
                    {
                        mbOk = false;
                        ipuFor(this).ctrl |= 0x4000u;
                        break;
                    }
                    const uint32_t acPeek32 = (avail >= 32u) ? ipuPeekBits(32u) : (ipuPeekBits(avail) << (32u - avail));
                    const DctFastLutEntry ent = dctLut[acPeek32 >> 16u];
                    if (ent.flags == 3u) // EOB
                    {
                        if (avail < ent.totalLen)
                        {
                            mbOk = false;
                            ipuFor(this).ctrl |= 0x4000u;
                            break;
                        }
                        ipuAdvanceBits(ent.totalLen);
                        blockDone = true;
                        break;
                    }
                    if (ent.flags == 4u) // Escape (24 bits)
                    {
                        if (avail < 24u)
                        {
                            mbOk = false;
                            ipuFor(this).ctrl |= 0x4000u;
                            break;
                        }
                        const uint32_t esc = acPeek32 >> 8u;
                        ipuAdvanceBits(24u);
                        const uint32_t run = (esc >> 12u) & 0x3Fu;
                        int32_t signedLevel = static_cast<int32_t>(esc & 0xFFFu);
                        if ((signedLevel & 0x800) != 0)
                            signedLevel -= 0x1000;
                        const uint32_t idx = coeffIdx + run;
                        if (idx < 64u && signedLevel != 0)
                        {
                            const uint8_t pos = zigZag[idx];
                            const int32_t absLevel = std::abs(signedLevel);
                            const int32_t val = (2 * absLevel * quantScale * static_cast<int32_t>(iqm[pos])) >> 5;
                            const int32_t sval = std::clamp<int32_t>((signedLevel < 0) ? -val : val, -2048, 2047);
                            ipuFor(this).bdecBlocks[blk][pos] = static_cast<int16_t>(sval);
                        }
                        coeffIdx = idx + 1u;
                        continue;
                    }
                    if (ent.flags == 1u || ent.flags == 2u)
                    {
                        if (avail < ent.totalLen)
                        {
                            mbOk = false;
                            ipuFor(this).ctrl |= 0x4000u;
                            break;
                        }
                        int32_t signedLevel = static_cast<int32_t>(ent.signedLevel);
                        if (ent.flags == 2u && ((acPeek32 >> 15u) & 0x1u) != 0u)
                            signedLevel = -signedLevel;
                        ipuAdvanceBits(ent.totalLen);
                        const uint32_t idx = coeffIdx + ent.run;
                        if (idx < 64u)
                        {
                            const uint8_t pos = zigZag[idx];
                            const int32_t absLevel = std::abs(signedLevel);
                            const int32_t val = (2 * absLevel * quantScale * static_cast<int32_t>(iqm[pos])) >> 5;
                            const int32_t sval = std::clamp<int32_t>((signedLevel < 0) ? -val : val, -2048, 2047);
                            ipuFor(this).bdecBlocks[blk][pos] = static_cast<int16_t>(sval);
                        }
                        coeffIdx = idx + 1u;
                        continue;
                    }
                    mbOk = false;
                    ipuFor(this).ctrl |= 0x4000u;
                    break;
                }
                if (!mbOk)
                    break;

                if (!mp1)
                {
                    int16_t *blkData = ipuFor(this).bdecBlocks[blk];
                    int32_t sum = 0;
                    for (int i = 0; i < 64; ++i)
                        sum += blkData[i];
                    if ((sum & 1) == 0)
                        blkData[63] ^= 1;
                }
                idct8x8(ipuFor(this).bdecBlocks[blk]);
            }
            if (!mbOk)
                break;

            // 5. Tile Y/Cb/Cr planes and convert to RGBA32 (OFM=0) or RGB16 (OFM=1)
            uint8_t mb384[384];
            auto copyLum8 = [&](uint32_t blockIndex, uint32_t blockX, uint32_t blockY)
            {
                const uint32_t fieldParity = blockIndex >> 1u;
                for (uint32_t y = 0u; y < 8u; ++y)
                {
                    const uint32_t dstY = dt ? (y * 2u + fieldParity) : (blockY + y);
                    for (uint32_t x = 0u; x < 8u; ++x)
                    {
                        mb384[dstY * 16u + blockX + x] =
                            static_cast<uint8_t>(std::clamp<int32_t>(ipuFor(this).bdecBlocks[blockIndex][y * 8u + x], 0, 255));
                    }
                }
            };
            auto copyChroma8 = [&](uint32_t blockIndex, uint32_t planeOffset)
            {
                for (uint32_t y = 0u; y < 8u; ++y)
                {
                    for (uint32_t x = 0u; x < 8u; ++x)
                    {
                        mb384[planeOffset + y * 8u + x] =
                            static_cast<uint8_t>(std::clamp<int32_t>(ipuFor(this).bdecBlocks[blockIndex][y * 8u + x], 0, 255));
                    }
                }
            };
            copyLum8(0u, 0u, 0u);
            copyLum8(1u, 8u, 0u);
            copyLum8(2u, 0u, 8u);
            copyLum8(3u, 8u, 8u);
            copyChroma8(4u, 256u);
            copyChroma8(5u, 320u);

            if (!ofmRgb16)
            {
                const size_t beforeOut = ipuFor(this).outFifo.size();
                convertMacroblockYCbCrToRgba32(mb384, ipuFor(this).th0, ipuFor(this).th1, ipuFor(this).outFifo);
                if (sgn)
                {
                    for (size_t qi = beforeOut; qi < ipuFor(this).outFifo.size(); ++qi)
                    {
                        for (uint32_t p = 0u; p < 4u; ++p)
                        {
                            ipuFor(this).outFifo[qi][p * 4u + 0u] ^= 0x80u;
                            ipuFor(this).outFifo[qi][p * 4u + 1u] ^= 0x80u;
                            ipuFor(this).outFifo[qi][p * 4u + 2u] ^= 0x80u;
                        }
                    }
                }
            }
            else
            {
                const uint8_t *lum = mb384;
                const uint8_t *cbPlane = mb384 + 256u;
                const uint8_t *crPlane = mb384 + 320u;
                for (uint32_t y = 0u; y < 16u; ++y)
                {
                    for (uint32_t xGroup = 0u; xGroup < 2u; ++xGroup)
                    {
                        std::array<uint8_t, 16> qw{};
                        for (uint32_t p = 0u; p < 8u; ++p)
                        {
                            const uint32_t x = xGroup * 8u + p;
                            const int32_t Y = lum[y * 16u + x];
                            const int32_t Cb = static_cast<int32_t>(cbPlane[(y >> 1u) * 8u + (x >> 1u)]) - 128;
                            const int32_t Cr = static_cast<int32_t>(crPlane[(y >> 1u) * 8u + (x >> 1u)]) - 128;
                            uint8_t ru = static_cast<uint8_t>(std::clamp(Y + ((359 * Cr + 128) >> 8), 0, 255));
                            uint8_t gu = static_cast<uint8_t>(std::clamp(Y - ((88 * Cb + 183 * Cr + 128) >> 8), 0, 255));
                            uint8_t bu = static_cast<uint8_t>(std::clamp(Y + ((454 * Cb + 128) >> 8), 0, 255));
                            if (sgn)
                            {
                                ru ^= 0x80u;
                                gu ^= 0x80u;
                                bu ^= 0x80u;
                            }
                            const uint32_t maxRgb = std::max({static_cast<uint32_t>(ru), static_cast<uint32_t>(gu), static_cast<uint32_t>(bu)});
                            const uint16_t a1 = (ipuFor(this).th0 > 0u && maxRgb < ipuFor(this).th0) ? 0u : 1u;
                            const uint16_t pix = static_cast<uint16_t>((a1 << 15u) | ((bu >> 3u) << 10u) | ((gu >> 3u) << 5u) | (ru >> 3u));
                            qw[p * 2u + 0u] = static_cast<uint8_t>(pix & 0xFFu);
                            qw[p * 2u + 1u] = static_cast<uint8_t>(pix >> 8u);
                        }
                        ipuFor(this).outFifo.push_back(qw);
                    }
                }
            }
            ++decodedMbs;
        }

        // Fallback for synthetic callers that invoke IDEC with empty/zeroed DMA4 buffers
        if (decodedMbs == 0u && initialD3Qwc > 0u)
        {
            for (uint32_t q = 0u; q < initialD3Qwc; ++q)
            {
                std::array<uint8_t, 16> qw{};
                ipuFor(this).outFifo.push_back(qw);
            }
        }

        ipuFor(this).pendingOutCommand = 0u;
        ipuFor(this).cmdBusy = false;
        drainIpuOutFifo();
        if (ipuAvailableBits() >= 32u)
            ipuFor(this).topResult = ipuPeekBits(32u);
        queueCompletedIntcCause(8u);
        break;
    }
    case 0x8u: // PACK
    default:
    {
        st.cmdBusy = false;
        break;
    }
    }

    syncIpuRegisters();
    updateCleanFlag();
}

bool PS2Memory::tryProcessScratchpadDma(uint32_t channelBase, uint32_t chcr)
{
    static constexpr uint32_t kSprFromChannel = 0x1000D000u;
    static constexpr uint32_t kSprToChannel = 0x1000D400u;
    if (channelBase != kSprFromChannel && channelBase != kSprToChannel)
        return false;

    const uint32_t mode = (chcr >> 2u) & 0x3u;
    if (mode != 0u && mode != 2u)
        return false;

    IoFastTable &io = ioTableFor(this);
    const uint32_t qwc = io.slot(channelBase + 0x20u) & 0xFFFFu;
    const uint32_t originalMadr = io.slot(channelBase + 0x10u) & 0x7FFFFFF0u;
    const uint32_t originalSadr = io.slot(channelBase + 0x80u) & 0x3FF0u;
    const bool fromScratchpad = channelBase == kSprFromChannel;

    if (mode == 0u)
    {
        const uint32_t byteCount = qwc * 16u;
        uint32_t mainOffset = 0u;
        if (!tryTranslateAddressFast(this, originalMadr, mainOffset))
        {
            return false;
        }

        if (mainOffset > PS2_RAM_SIZE || byteCount > PS2_RAM_SIZE - mainOffset)
            return false;

        uint32_t scratchOffset = originalSadr;
        uint32_t bytesLeft = byteCount;
        uint32_t copied = 0u;
        while (bytesLeft != 0u)
        {
            const uint32_t scratchChunk = PS2_SCRATCHPAD_SIZE - scratchOffset;
            const uint32_t chunk = std::min(bytesLeft, scratchChunk);
            if (fromScratchpad)
            {
                std::memcpy(m_rdram + mainOffset + copied, m_scratchpad + scratchOffset, chunk);
                traceScratchpadDmaWrite(channelBase, mainOffset + copied, m_rdram + mainOffset + copied, chunk);
                markModified(mainOffset + copied, chunk);
            }
            else
            {
                std::memcpy(m_scratchpad + scratchOffset, m_rdram + mainOffset + copied, chunk);
            }

            copied += chunk;
            bytesLeft -= chunk;
            scratchOffset = (scratchOffset + chunk) & (PS2_SCRATCHPAD_SIZE - 1u);
        }

        io.slot(channelBase + 0x10u) = (originalMadr + byteCount) & 0x7FFFFFF0u;
        io.slot(channelBase + 0x20u) = 0u;
        io.slot(channelBase + 0x80u) = (originalSadr + byteCount) & 0x3FF0u;
        completeDmacChannel(channelBase, fromScratchpad ? 8u : 9u);
        return true;
    }

    // Interleave mode (MOD == 2): uses D_SQWC (0x1000E030)
    const uint32_t dsqwc = io.readOrZero(0x1000E030u);
    const uint32_t sqwc = dsqwc & 0xFFu;
    uint32_t tqwc = (dsqwc >> 16u) & 0xFFu;
    if (tqwc == 0u)
        tqwc = std::max<uint32_t>(1u, qwc);

    uint32_t curMadr = originalMadr;
    uint32_t curSadr = originalSadr;
    uint32_t remainingQwc = qwc;

    while (remainingQwc > 0u)
    {
        const uint32_t sliceQwc = std::min(remainingQwc, tqwc);
        const uint32_t sliceBytes = sliceQwc * 16u;

        uint32_t mainOffset = 0u;
        if (!tryTranslateAddressFast(this, curMadr, mainOffset))
        {
            return false;
        }
        if (mainOffset > PS2_RAM_SIZE || sliceBytes > PS2_RAM_SIZE - mainOffset)
            return false;

        uint32_t bytesLeft = sliceBytes;
        uint32_t copied = 0u;
        while (bytesLeft != 0u)
        {
            const uint32_t scratchChunk = PS2_SCRATCHPAD_SIZE - curSadr;
            const uint32_t chunk = std::min(bytesLeft, scratchChunk);
            if (fromScratchpad)
            {
                std::memcpy(m_rdram + mainOffset + copied, m_scratchpad + curSadr, chunk);
                traceScratchpadDmaWrite(channelBase, mainOffset + copied, m_rdram + mainOffset + copied, chunk);
                markModified(mainOffset + copied, chunk);
            }
            else
            {
                std::memcpy(m_scratchpad + curSadr, m_rdram + mainOffset + copied, chunk);
            }
            copied += chunk;
            bytesLeft -= chunk;
            curSadr = (curSadr + chunk) & (PS2_SCRATCHPAD_SIZE - 1u);
        }

        curMadr = (curMadr + sliceBytes + sqwc * 16u) & 0x7FFFFFF0u;
        remainingQwc -= sliceQwc;
    }

    io.slot(channelBase + 0x10u) = curMadr;
    io.slot(channelBase + 0x20u) = 0u;
    io.slot(channelBase + 0x80u) = curSadr & 0x3FF0u;
    completeDmacChannel(channelBase, fromScratchpad ? 8u : 9u);
    return true;
}

void PS2Memory::completeDmacChannel(uint32_t channelBase, uint32_t cause)
{
    static constexpr uint32_t kDStat = 0x1000E010u;
    IoFastTable &io = ioTableFor(this);
    if (traceIpuEnabled())
        std::fprintf(stderr, "[GT3-DMAC-COMPLETE] ch=0x%08x cause=%u dstat=0x%08x\n", channelBase, cause,
                     io.readOrZero(kDStat));
    ioSlot(io, m_ioRegisters, channelBase) &= ~0x100u;

    uint32_t dstat = io.readOrZero(kDStat);
    dstat |= 1u << cause;
    const uint32_t status = dstat & 0x3FFu;
    const uint32_t mask = (dstat >> 16u) & 0x3FFu;
    if ((status & mask) != 0u)
        dstat |= 1u << 31u;
    else
        dstat &= ~(1u << 31u);
    io.slot(kDStat) = dstat;

    // For IPU and Scratchpad DMA channels (3, 4, 8, 9), only dispatch EE DMAC IRQ
    // handlers when the corresponding channel interrupt mask bit (CIM) is enabled in D_STAT.
    if (cause == 3u || cause == 4u || cause == 8u || cause == 9u)
    {
        if ((mask & (1u << cause)) != 0u)
        {
            queueCompletedDmacCause(cause);
        }
        return;
    }
    queueCompletedDmacCause(cause);
}


void PS2Memory::processPendingTransfers()
{
    const bool hadGif = !m_pendingGifTransfers.empty();
    uint32_t observedGifQwc = 0u;
    for (const auto &transfer : m_pendingGifTransfers)
    {
        const uint64_t transferQwc = !transfer.chainData.empty()
                                         ? (transfer.chainData.size() / 16u)
                                         : transfer.qwc;
        observedGifQwc = static_cast<uint32_t>(std::min<uint64_t>(16u, static_cast<uint64_t>(observedGifQwc) + transferQwc));
    }
    IoFastTable &io = ioTableFor(this);
    if (observedGifQwc != 0u)
    {
        constexpr uint32_t kGifStat = 0x10003020u;
        constexpr uint32_t kGifFqcMask = 0x1F000000u;
        uint32_t &gifStat = io.slot(kGifStat);
        gifStat = (gifStat & ~kGifFqcMask) | (observedGifQwc << 24u);
    }

    for (size_t idx = 0; idx < m_pendingGifTransfers.size(); ++idx)
    {
        auto &p = m_pendingGifTransfers[idx];
        if (!p.chainData.empty())
        {
            m_seenGifCopy = true;
            m_gifCopyCount.fetch_add(1, std::memory_order_relaxed);
            submitGifPacket(GifPathId::Path3, p.chainData.data(), static_cast<uint32_t>(p.chainData.size()), false);
        }
        else if (p.qwc > 0)
        {
            const uint64_t bytes64 = static_cast<uint64_t>(p.qwc) * 16ull;
            uint32_t sizeBytes = (bytes64 > 0xFFFFFFFFull) ? 0xFFFFFFFFu : static_cast<uint32_t>(bytes64);
            uint32_t srcPhys = 0;
            if (!tryTranslateAddressFast(this, p.srcAddr, srcPhys))
            {
                continue;
            }
            if (p.fromScratchpad)
            {
                uint32_t bytesLeft = sizeBytes;
                while (bytesLeft >= 16)
                {
                    if (srcPhys >= PS2_SCRATCHPAD_SIZE)
                        srcPhys = 0;
                    uint32_t chunk = bytesLeft;
                    if (srcPhys + chunk > PS2_SCRATCHPAD_SIZE)
                        chunk = PS2_SCRATCHPAD_SIZE - srcPhys;
                    if (chunk == 0)
                        break;
                    m_seenGifCopy = true;
                    m_gifCopyCount.fetch_add(1, std::memory_order_relaxed);
                    submitGifPacket(GifPathId::Path3, m_scratchpad + srcPhys, chunk, false);
                    bytesLeft -= chunk;
                    srcPhys += chunk;
                }
            }
            else
            {
                uint32_t bytesLeft = sizeBytes;
                while (bytesLeft >= 16)
                {
                    if (srcPhys >= PS2_RAM_SIZE)
                        srcPhys = 0;
                    uint32_t chunk = bytesLeft;
                    if (srcPhys + chunk > PS2_RAM_SIZE)
                        chunk = PS2_RAM_SIZE - srcPhys;
                    if (chunk == 0)
                        break;
                    m_seenGifCopy = true;
                    m_gifCopyCount.fetch_add(1, std::memory_order_relaxed);
                    submitGifPacket(GifPathId::Path3, m_rdram + srcPhys, chunk, false);
                    bytesLeft -= chunk;
                    srcPhys += chunk;
                }
            }
        }
    }
    for (auto &p : m_pendingGifTransfers)
        releaseDmacChainBuffer(std::move(p.chainData));
    m_pendingGifTransfers.clear();

    const bool hadVif0 = !m_pendingVif0Transfers.empty();
    for (auto &p : m_pendingVif0Transfers)
    {
        if (!p.chainData.empty())
        {
            processVIF0Data(p.chainData.data(), static_cast<uint32_t>(p.chainData.size()));
        }
        else if (p.qwc > 0)
        {
            uint32_t srcPhys = 0;
            const uint64_t bytes64 = static_cast<uint64_t>(p.qwc) * 16ull;
            uint32_t sizeBytes = (bytes64 > 0xFFFFFFFFull) ? 0xFFFFFFFFu : static_cast<uint32_t>(bytes64);
            if (!tryTranslateAddressFast(this, p.srcAddr, srcPhys))
            {
                continue;
            }
            if (p.fromScratchpad)
            {
                uint32_t bytesLeft = sizeBytes;
                while (bytesLeft > 0)
                {
                    if (srcPhys >= PS2_SCRATCHPAD_SIZE)
                        srcPhys = 0;
                    uint32_t chunk = bytesLeft;
                    if (srcPhys + chunk > PS2_SCRATCHPAD_SIZE)
                        chunk = PS2_SCRATCHPAD_SIZE - srcPhys;
                    if (chunk == 0)
                        break;
                    processVIF0Data(m_scratchpad + srcPhys, chunk);
                    bytesLeft -= chunk;
                    srcPhys += chunk;
                }
            }
            else
            {
                uint32_t bytesLeft = sizeBytes;
                while (bytesLeft > 0)
                {
                    if (srcPhys >= PS2_RAM_SIZE)
                        srcPhys = 0;
                    uint32_t chunk = bytesLeft;
                    if (srcPhys + chunk > PS2_RAM_SIZE)
                        chunk = PS2_RAM_SIZE - srcPhys;
                    if (chunk == 0)
                        break;
                    processVIF0Data(srcPhys, chunk);
                    bytesLeft -= chunk;
                    srcPhys += chunk;
                }
            }
        }
    }
    for (auto &p : m_pendingVif0Transfers)
        releaseDmacChainBuffer(std::move(p.chainData));
    m_pendingVif0Transfers.clear();

    const bool vif1DeferredInHandler = ps2_vif1_stall::isInInterruptHandler(this);
    if (vif1DeferredInHandler)
    {
        if (!m_vif1StalledData.empty() || !m_pendingVif1Transfers.empty() || m_vif1DmacPendingCompletion)
            ps2_vif1_stall::markDeferredVif1Resume(this, true);
    }
    else
    {
        ps2_vif1_stall::markDeferredVif1Resume(this, false);
    }
    if (!vif1DeferredInHandler && !m_vif1StalledData.empty() && (vif1_regs.stat & (1u << 11)) == 0u)
    {
        auto &sc = ps2_vif1_stall::cursorFor(this);
        if (sc.readOffset < m_vif1StalledData.size())
        {
            const size_t startOff = sc.readOffset;
            const uint32_t remBytes = static_cast<uint32_t>(m_vif1StalledData.size() - startOff);
            sc.inPlaceResume = true;
            processVIF1Data(m_vif1StalledData.data() + startOff, remBytes);
            if (sc.inPlaceResume)
            {
                sc.inPlaceResume = false;
                sc.readOffset = 0u;
                m_vif1StalledData.clear();
            }
        }
        else
        {
            sc.readOffset = 0u;
            sc.inPlaceResume = false;
            m_vif1StalledData.clear();
        }
    }

    const bool hadVif1 = !m_pendingVif1Transfers.empty();
    size_t vif1Processed = 0u;
    for (; !vif1DeferredInHandler && vif1Processed < m_pendingVif1Transfers.size(); ++vif1Processed)
    {
        if (!m_vif1StalledData.empty() ||
            ((vif1_regs.stat & (1u << 11)) != 0u && m_vif1PendingDirectQwc == 0u))
        {
            break;
        }
        auto &p = m_pendingVif1Transfers[vif1Processed];
        if (!p.chainData.empty())
        {
            if (m_vif1StalledData.empty() && ((vif1_regs.stat & (1u << 11)) == 0u || m_vif1PendingDirectQwc != 0u))
            {
                std::vector<uint8_t> recycledStallBuf;
                recycledStallBuf.swap(m_vif1StalledData);
                m_vif1StalledData.swap(p.chainData);
                p.chainData.swap(recycledStallBuf);

                auto &sc = ps2_vif1_stall::cursorFor(this);
                sc.readOffset = 0u;
                sc.inPlaceResume = true;
                processVIF1Data(m_vif1StalledData.data(), static_cast<uint32_t>(m_vif1StalledData.size()));
                if (sc.inPlaceResume)
                {
                    sc.inPlaceResume = false;
                    sc.readOffset = 0u;
                    m_vif1StalledData.clear();
                }
            }
            else
            {
                break;
            }
        }
        else if (p.qwc > 0)
        {
            uint32_t srcPhys = 0;
            const uint64_t bytes64 = static_cast<uint64_t>(p.qwc) * 16ull;
            uint32_t sizeBytes = (bytes64 > 0xFFFFFFFFull) ? 0xFFFFFFFFu : static_cast<uint32_t>(bytes64);
            if (!tryTranslateAddressFast(this, p.srcAddr, srcPhys))
            {
                continue;
            }
            if (p.fromScratchpad)
            {
                uint32_t bytesLeft = sizeBytes;
                while (bytesLeft > 0)
                {
                    if (srcPhys >= PS2_SCRATCHPAD_SIZE)
                        srcPhys = 0;
                    uint32_t chunk = bytesLeft;
                    if (srcPhys + chunk > PS2_SCRATCHPAD_SIZE)
                        chunk = PS2_SCRATCHPAD_SIZE - srcPhys;
                    if (chunk == 0)
                        break;
                    processVIF1Data(m_scratchpad + srcPhys, chunk);
                    bytesLeft -= chunk;
                    srcPhys += chunk;
                }
            }
            else
            {
                uint32_t bytesLeft = sizeBytes;
                while (bytesLeft > 0)
                {
                    if (srcPhys >= PS2_RAM_SIZE)
                        srcPhys = 0;
                    uint32_t chunk = bytesLeft;
                    if (srcPhys + chunk > PS2_RAM_SIZE)
                        chunk = PS2_RAM_SIZE - srcPhys;
                    if (chunk == 0)
                        break;
                    processVIF1Data(srcPhys, chunk);
                    bytesLeft -= chunk;
                    srcPhys += chunk;
                }
            }
        }

        if ((vif1_regs.stat & (1u << 11)) != 0u &&
            (!m_vif1StalledData.empty() || (vif1Processed + 1u) < m_pendingVif1Transfers.size()))
        {
            ++vif1Processed;
            break;
        }
    }
    const size_t vif1ReleaseCount =
        (vif1Processed < m_pendingVif1Transfers.size()) ? vif1Processed : m_pendingVif1Transfers.size();
    for (size_t i = 0; i < vif1ReleaseCount; ++i)
        releaseDmacChainBuffer(std::move(m_pendingVif1Transfers[i].chainData));
    if (vif1Processed >= m_pendingVif1Transfers.size())
    {
        m_pendingVif1Transfers.clear();
    }
    else if (vif1Processed > 0u)
    {
        m_pendingVif1Transfers.erase(
            m_pendingVif1Transfers.begin(),
            m_pendingVif1Transfers.begin() + static_cast<std::ptrdiff_t>(vif1Processed));
    }

    if (m_gifArbiter)
        m_gifArbiter->drain();

    static constexpr uint32_t GIF_CHANNEL = 0x1000A000;
    static constexpr uint32_t VIF0_CHANNEL = 0x10008000;
    static constexpr uint32_t VIF1_CHANNEL = 0x10009000;
    static constexpr uint32_t D_STAT = 0x1000E010u;

    auto raiseDStatChannel = [&](uint32_t channelBit)
    {
        uint32_t &dstatRef = io.slot(D_STAT);
        uint32_t dstat = dstatRef | (1u << channelBit);

        const uint32_t status = dstat & 0x3FFu;
        const uint32_t mask = (dstat >> 16) & 0x3FFu;
        if ((status & mask) != 0u)
            dstat |= (1u << 31);
        else
            dstat &= ~(1u << 31);

        dstatRef = dstat;
    };

    if (hadGif)
    {
        raiseDStatChannel(2u); // GIF channel
        queueCompletedDmacCause(2u);
        io.slot(GIF_CHANNEL + 0x00) &= ~0x100u;
        io.slot(GIF_CHANNEL + 0x20) = 0;
        ps2_vif1_stall::recordSyncEvent(6u, io.slot(GIF_CHANNEL + 0x00), io.slot(GIF_CHANNEL + 0x30), vif1_regs.stat);
    }
    if (hadVif0)
    {
        raiseDStatChannel(0u); // VIF0 channel
        queueCompletedDmacCause(0u);
        io.slot(VIF0_CHANNEL + 0x00) &= ~0x100u;
        io.slot(VIF0_CHANNEL + 0x20) = 0;
    }
    const bool vif1StillStalled = !m_vif1StalledData.empty() ||
                                  !m_pendingVif1Transfers.empty() ||
                                  ((vif1_regs.stat & (1u << 11)) != 0u);
    if (hadVif1 || m_vif1DmacPendingCompletion)
    {
        if (vif1StillStalled)
        {
            m_vif1DmacPendingCompletion = true;
        }
        else
        {
            m_vif1DmacPendingCompletion = false;
            raiseDStatChannel(1u); // VIF1 channel
            queueCompletedDmacCause(1u);
            io.slot(VIF1_CHANNEL + 0x00) &= ~0x100u;
            io.slot(VIF1_CHANNEL + 0x20) = 0;
            ps2_vif1_stall::recordSyncEvent(5u, io.slot(VIF1_CHANNEL + 0x00), io.slot(VIF1_CHANNEL + 0x30), vif1_regs.stat);
        }
    }
}

void PS2Memory::queueCompletedDmacCause(uint32_t cause)
{
    std::lock_guard<std::mutex> lock(m_completedDmacMutex);
    m_completedDmacCauses.push_back(cause);
    g_pendingDmacQueueTotal.fetch_add(1u, std::memory_order_release);
}

std::vector<uint32_t> PS2Memory::consumeCompletedDmacCauses()
{
    std::vector<uint32_t> causes;
    if (g_pendingDmacQueueTotal.load(std::memory_order_acquire) == 0u)
        return causes;
    std::lock_guard<std::mutex> lock(m_completedDmacMutex);
    if (!m_completedDmacCauses.empty())
    {
        causes.swap(m_completedDmacCauses);
        g_pendingDmacQueueTotal.fetch_sub(static_cast<uint32_t>(causes.size()), std::memory_order_release);
    }
    return causes;
}

void PS2Memory::queueCompletedIntcCause(uint32_t cause)
{
    std::lock_guard<std::mutex> lock(m_completedDmacMutex);
    intcCausesFor(this).push_back(cause);
    g_pendingIntcQueueTotal.fetch_add(1u, std::memory_order_release);
}

std::vector<uint32_t> PS2Memory::consumeCompletedIntcCauses()
{
    std::vector<uint32_t> causes;
    const bool traceIrq = traceGsIrqEnabled();
    if (traceIrq || g_pendingIntcQueueTotal.load(std::memory_order_acquire) != 0u)
    {
        std::lock_guard<std::mutex> lock(m_completedDmacMutex);
        if (traceIrq)
        {
            static thread_local uint64_t pollCount = 0u;
            static thread_local auto lastTrace = std::chrono::steady_clock::now();
            if ((++pollCount & 1023u) == 0u)
            {
                const auto now = std::chrono::steady_clock::now();
                if (now - lastTrace >= std::chrono::seconds(2))
                {
                    lastTrace = now;
                    std::fprintf(stderr, "[GT3-GIF-QUEUE] vif_stat=0x%x vif_pending=%zu vif_stalled=%zu direct_qwc=%u dma_completion=%d path3_mask=%d path3_pending=%zu arbiter_empty=%d csr=0x%llx\n",
                                 vif1_regs.stat, m_pendingVif1Transfers.size(), m_vif1StalledData.size(),
                                 m_vif1PendingDirectQwc, m_vif1DmacPendingCompletion,
                                 m_path3Masked, m_path3MaskedFifo.size(),
                                 !m_gifArbiter || m_gifArbiter->empty(),
                                 static_cast<unsigned long long>(gs_regs.csr.load(std::memory_order_acquire)));
                }
            }
        }
        auto &intcVec = intcCausesFor(this);
        if (!intcVec.empty())
        {
            causes.swap(intcVec);
            g_pendingIntcQueueTotal.fetch_sub(static_cast<uint32_t>(causes.size()), std::memory_order_release);
        }
    }
    // GS CSR event bits 0..4 drive INTC_GS when their IMR masks 8..12
    // are clear. Keep a level latch until acknowledgement so polling the
    // scheduler does not enqueue the same interrupt repeatedly.
    const uint32_t csr = static_cast<uint32_t>(gs_regs.csr.load(std::memory_order_acquire));
    const uint32_t pending = csr & ~(static_cast<uint32_t>(gs_regs.imr) >> 8u) & 0x1Fu;
    const bool pendingNow = pending != 0u;
    if (g_lastGsIrqPtr.load(std::memory_order_relaxed) != &gs_regs.csr ||
        pendingNow != g_lastGsIrqAssertedBit.load(std::memory_order_relaxed))
    {
        std::lock_guard<std::mutex> gsLock(g_gsIrqMutex);
        bool &asserted = g_gsIrqAsserted[&gs_regs.csr];
        if (pendingNow && !asserted)
        {
            if (std::find(causes.begin(), causes.end(), 0u) == causes.end())
                causes.push_back(0u);
            if (traceIrq)
                std::fprintf(stderr, "[GT3-GS-IRQ] csr=0x%x imr=0x%llx pending=0x%x\n",
                             csr, static_cast<unsigned long long>(gs_regs.imr), pending);
        }
        asserted = pendingNow;
        g_lastGsIrqPtr.store(&gs_regs.csr, std::memory_order_relaxed);
        g_lastGsIrqAssertedBit.store(pendingNow, std::memory_order_relaxed);
    }
    return causes;
}

void PS2Memory::flushMaskedPath3Packets(bool drainImmediately)
{
    if (m_path3Masked || m_path3MaskedFifo.empty())
        return;

    auto emit = [&](const uint8_t *packetData, uint32_t packetSize)
    {
        if (m_gifArbiter)
            m_gifArbiter->submit(GifPathId::Path3, packetData, packetSize, false);
        else if (m_gifPacketCallback)
            m_gifPacketCallback(packetData, packetSize);
    };

    for (const auto &packet : m_path3MaskedFifo)
    {
        if (packet.size() >= 16u)
            emit(packet.data(), static_cast<uint32_t>(packet.size()));
    }
    m_path3MaskedFifo.clear();

    if (m_gifArbiter && drainImmediately)
        m_gifArbiter->drain();
}

void PS2Memory::submitGifPacket(GifPathId pathId, const uint8_t *data, uint32_t sizeBytes, bool drainImmediately, bool path2DirectHl)
{
    if (!data || sizeBytes < 16)
        return;

    if (pathId == GifPathId::Path3)
    {
        if (m_path3Masked)
        {
            m_path3MaskedFifo.emplace_back(data, data + sizeBytes);
            return;
        }
        flushMaskedPath3Packets(false);
    }

    if (m_gifArbiter)
    {
        if (drainImmediately)
            m_gifArbiter->submitAndDrain(pathId, data, sizeBytes, path2DirectHl);
        else
            m_gifArbiter->submit(pathId, data, sizeBytes, path2DirectHl);
    }
    else if (m_gifPacketCallback)
    {
        m_gifPacketCallback(data, sizeBytes);
    }
}

void PS2Memory::processGIFPacket(uint32_t srcPhysAddr, uint32_t qwCount)
{
    if (!m_rdram || qwCount == 0)
        return;
    const uint64_t bytes64 = static_cast<uint64_t>(qwCount) * 16ull;
    uint32_t sizeBytes = (bytes64 > 0xFFFFFFFFull) ? 0xFFFFFFFFu : static_cast<uint32_t>(bytes64);
    uint32_t bytesLeft = sizeBytes;
    while (bytesLeft >= 16)
    {
        if (srcPhysAddr >= PS2_RAM_SIZE)
            srcPhysAddr = 0;
        uint32_t chunk = bytesLeft;
        if (srcPhysAddr + chunk > PS2_RAM_SIZE)
            chunk = PS2_RAM_SIZE - srcPhysAddr;
        if (chunk == 0)
            break;

        m_seenGifCopy = true;
        m_gifCopyCount.fetch_add(1, std::memory_order_relaxed);
        submitGifPacket(GifPathId::Path3, m_rdram + srcPhysAddr, chunk);

        bytesLeft -= chunk;
        srcPhysAddr += chunk;
    }
}

void PS2Memory::processGIFPacket(const uint8_t *data, uint32_t sizeBytes)
{
    if (m_gifArbiter)
        submitGifPacket(GifPathId::Path3, data, sizeBytes);
    else if (m_gifPacketCallback && data && sizeBytes >= 16)
        m_gifPacketCallback(data, sizeBytes);
}

bool PS2Memory::tryProcessNativeGifImageUploadChain(GS &gs, uint32_t tadr, uint32_t chcr)
{
    static constexpr uint32_t GIF_CHANNEL = 0x1000A000u;
    static constexpr uint32_t D_STAT = 0x1000E010u;
    static constexpr uint32_t D_CTRL = 0x1000E000u;

    if (!m_rdram || !m_gsVRAM || m_path3Masked)
        return false;
    if (m_gifArbiter && !m_gifArbiter->empty())
        return false;
    if ((chcr & 0x100u) == 0u || ((chcr >> 2u) & 0x3u) != 1u)
        return false;
    if ((chcr & (1u << 7u)) != 0u || ((chcr >> 4u) & 0x3u) != 0u)
        return false;

    IoFastTable &io = ioTableFor(this);
    const uint32_t *dctrlPtr = io.findPtr(D_CTRL);
    if (dctrlPtr != nullptr && ((*dctrlPtr & 0x1u) == 0u))
        return false;

    auto resolveContiguous = [&](uint32_t guestAddr, uint32_t bytes, const uint8_t *&out) -> bool
    {
        const bool scratch = isScratchpad(guestAddr);
        uint32_t phys = 0u;
        if (!tryTranslateAddressFast(this, guestAddr, phys))
            return false;
        const uint8_t *base = scratch ? m_scratchpad : m_rdram;
        const uint32_t limit = scratch ? PS2_SCRATCHPAD_SIZE : PS2_RAM_SIZE;
        if (!base || phys > limit || bytes > limit - phys)
            return false;
        out = base + phys;
        return true;
    };

    auto loadDmaTagAt = [&](uint32_t guestAddr, DmaTagView &out) -> bool
    {
        const uint8_t *ptr = nullptr;
        if (!resolveContiguous(guestAddr, 16u, ptr))
            return false;
        out = decodeDmaTag(loadScalar<uint64_t>(ptr, 0u, 16u, "native gif dma tag", guestAddr));
        return true;
    };

    auto decodeSetupPayload = [&](const uint8_t *payload, uint64_t (&regs)[4]) -> bool
    {
        const uint64_t tagLo = loadScalar<uint64_t>(payload, 0u, 80u, "native gif setup tag", 0u);
        const uint64_t tagHi = loadScalar<uint64_t>(payload, 8u, 80u, "native gif setup regs", 0u);
        if (gifTagNloop(tagLo) != 4u ||
            gifTagFlg(tagLo) != GIF_FMT_PACKED ||
            gifTagNreg(tagLo) != 1u ||
            (tagHi & 0xFull) != 0x0Eull)
        {
            return false;
        }

        static constexpr uint8_t kExpectedRegs[4] = {
            GS_REG_BITBLTBUF,
            GS_REG_TRXPOS,
            GS_REG_TRXREG,
            GS_REG_TRXDIR,
        };

        uint32_t offset = 16u;
        for (uint32_t i = 0; i < 4u; ++i)
        {
            regs[i] = loadScalar<uint64_t>(payload, offset, 80u, "native gif setup value", 0u);
            const uint64_t reg = loadScalar<uint64_t>(payload, offset + 8u, 80u, "native gif setup register", 0u);
            if ((reg & 0xFFu) != kExpectedRegs[i])
                return false;
            offset += 16u;
        }

        const uint32_t trxdirMode = static_cast<uint32_t>(regs[3] & 0x3ull);
        const uint32_t rrw = static_cast<uint32_t>(regs[2] & 0xFFFull);
        const uint32_t rrh = static_cast<uint32_t>((regs[2] >> 32u) & 0xFFFull);
        return trxdirMode == 0u && rrw != 0u && rrh != 0u;
    };

    DmaTagView setupTag{};
    if (!loadDmaTagAt(tadr, setupTag) ||
        setupTag.id != 1u ||
        setupTag.qwc != 5u ||
        setupTag.irq)
    {
        return false;
    }

    const uint8_t *setupPayload = nullptr;
    const uint32_t setupPayloadAddr = tadr + 16u;
    if (!resolveContiguous(setupPayloadAddr, 5u * 16u, setupPayload))
        return false;

    uint64_t setupRegs[4] = {};
    if (!decodeSetupPayload(setupPayload, setupRegs))
        return false;

    uint32_t imageTagDmaAddr = setupPayloadAddr + 5u * 16u;
    DmaTagView imageTagDma{};
    if (!loadDmaTagAt(imageTagDmaAddr, imageTagDma) ||
        imageTagDma.id != 1u ||
        imageTagDma.qwc != 1u ||
        imageTagDma.irq)
    {
        return false;
    }

    const uint8_t *imageGifTag = nullptr;
    if (!resolveContiguous(imageTagDmaAddr + 16u, 16u, imageGifTag))
        return false;

    const uint64_t imageTagLo = loadScalar<uint64_t>(imageGifTag, 0u, 16u, "native gif image tag", imageTagDmaAddr + 16u);
    if (gifTagFlg(imageTagLo) != GIF_FMT_IMAGE)
        return false;

    const uint32_t imageQwc = gifTagNloop(imageTagLo);
    if (imageQwc == 0u)
        return false;

    const uint64_t imageBytes64 = static_cast<uint64_t>(imageQwc) * 16ull;
    if (imageBytes64 > 0xFFFFFFFFull)
        return false;
    const uint32_t imageBytes = static_cast<uint32_t>(imageBytes64);

    const uint32_t payloadTagAddr = imageTagDmaAddr + 32u;
    DmaTagView payloadTag{};
    if (!loadDmaTagAt(payloadTagAddr, payloadTag) ||
        payloadTag.qwc != imageQwc ||
        payloadTag.irq)
    {
        return false;
    }

    uint32_t imageDataAddr = 0u;
    uint32_t finalTadr = payloadTagAddr;
    uint32_t lastTagUpper = payloadTag.upper;
    if (payloadTag.id == 3u || payloadTag.id == 4u)
    {
        imageDataAddr = payloadTag.addr;
        const uint32_t terminalTagAddr = payloadTagAddr + 16u;
        DmaTagView terminalTag{};
        if (!loadDmaTagAt(terminalTagAddr, terminalTag) ||
            terminalTag.qwc != 0u ||
            terminalTag.irq ||
            (terminalTag.id != 0u && terminalTag.id != 7u))
        {
            return false;
        }
        finalTadr = (terminalTag.id == 0u) ? (terminalTagAddr + 16u) : terminalTagAddr;
        lastTagUpper = terminalTag.upper;
    }
    else if (payloadTag.id == 7u)
    {
        imageDataAddr = payloadTagAddr + 16u;
        finalTadr = payloadTagAddr;
    }
    else
    {
        return false;
    }

    const uint8_t *imageData = nullptr;
    if (!resolveContiguous(imageDataAddr, imageBytes, imageData))
        return false;

    m_dmaStartCount.fetch_add(1, std::memory_order_relaxed);
    m_seenGifCopy = true;
    m_gifCopyCount.fetch_add(1, std::memory_order_relaxed);
    gs.uploadImageNative(setupRegs[0], setupRegs[1], setupRegs[2], setupRegs[3], imageData, imageBytes);

    io.slot(GIF_CHANNEL + 0x30u) = finalTadr;
    io.slot(GIF_CHANNEL + 0x40u) = 0u;
    io.slot(GIF_CHANNEL + 0x50u) = 0u;
    io.slot(GIF_CHANNEL + 0x00u) = ((chcr & 0x0000FFFFu) | (lastTagUpper << 16u)) & ~0x100u;
    io.slot(GIF_CHANNEL + 0x20u) = 0u;

    uint32_t &dstatRef = io.slot(D_STAT);
    uint32_t dstat = dstatRef | (1u << 2u);
    const uint32_t status = dstat & 0x3FFu;
    const uint32_t mask = (dstat >> 16u) & 0x3FFu;
    if ((status & mask) != 0u)
        dstat |= (1u << 31u);
    else
        dstat &= ~(1u << 31u);
    dstatRef = dstat;
    queueCompletedDmacCause(2u);
    return true;
}

bool PS2Memory::tryProcessNativeGifPackedChain(GS &gs, uint32_t tadr, uint32_t chcr)
{
    static constexpr uint32_t GIF_CHANNEL = 0x1000A000u;
    static constexpr uint32_t D_STAT = 0x1000E010u;
    static constexpr uint32_t D_CTRL = 0x1000E000u;

    if (!m_rdram || !m_gsVRAM || m_path3Masked)
        return false;
    if (m_gifArbiter && !m_gifArbiter->empty())
        return false;
    if ((chcr & 0x100u) == 0u || ((chcr >> 2u) & 0x3u) != 1u)
        return false;
    if ((chcr & (1u << 7u)) != 0u || ((chcr >> 4u) & 0x3u) != 0u)
        return false;

    IoFastTable &io = ioTableFor(this);
    const uint32_t *dctrlPtr = io.findPtr(D_CTRL);
    if (dctrlPtr != nullptr && ((*dctrlPtr & 0x1u) == 0u))
        return false;

    auto resolveContiguous = [&](uint32_t guestAddr, uint32_t bytes, const uint8_t *&out) -> bool
    {
        const bool scratch = isScratchpad(guestAddr);
        uint32_t phys = 0u;
        if (!tryTranslateAddressFast(this, guestAddr, phys))
            return false;
        const uint8_t *base = scratch ? m_scratchpad : m_rdram;
        const uint32_t limit = scratch ? PS2_SCRATCHPAD_SIZE : PS2_RAM_SIZE;
        if (!base || phys > limit || bytes > limit - phys)
            return false;
        out = base + phys;
        return true;
    };

    const uint8_t *tagPtr = nullptr;
    if (!resolveContiguous(tadr, 16u, tagPtr))
        return false;

    const DmaTagView tag = decodeDmaTag(loadScalar<uint64_t>(tagPtr, 0u, 16u, "native packed gif dma tag", tadr));
    if (tag.id != 7u || tag.qwc == 0u || tag.irq)
        return false;

    const uint64_t payloadBytes64 = static_cast<uint64_t>(tag.qwc) * 16ull;
    if (payloadBytes64 > 0xFFFFFFFFull)
        return false;
    const uint32_t payloadBytes = static_cast<uint32_t>(payloadBytes64);

    const uint8_t *payload = nullptr;
    if (!resolveContiguous(tadr + 16u, payloadBytes, payload))
        return false;
    if (!gs.processNativePackedGIFPacket(payload, payloadBytes))
        return false;

    m_dmaStartCount.fetch_add(1, std::memory_order_relaxed);
    m_seenGifCopy = true;
    m_gifCopyCount.fetch_add(1, std::memory_order_relaxed);

    io.slot(GIF_CHANNEL + 0x30u) = tadr;
    io.slot(GIF_CHANNEL + 0x40u) = 0u;
    io.slot(GIF_CHANNEL + 0x50u) = 0u;
    io.slot(GIF_CHANNEL + 0x00u) = ((chcr & 0x0000FFFFu) | (tag.upper << 16u)) & ~0x100u;
    io.slot(GIF_CHANNEL + 0x20u) = 0u;

    uint32_t &dstatRef = io.slot(D_STAT);
    uint32_t dstat = dstatRef | (1u << 2u);
    const uint32_t status = dstat & 0x3FFu;
    const uint32_t mask = (dstat >> 16u) & 0x3FFu;
    if ((status & mask) != 0u)
        dstat |= (1u << 31u);
    else
        dstat &= ~(1u << 31u);
    dstatRef = dstat;
    queueCompletedDmacCause(2u);
    return true;
}

int PS2Memory::pollDmaRegisters()
{
    return 0;
}

uint32_t PS2Memory::readIORegister(uint32_t address)
{
    size_t timerIndex = 0u;
    uint32_t timerOffset = 0u;
    if (decodeEeTimerRegister(address, timerIndex, timerOffset))
    {
        const EeTimer &timer = m_eeTimers[timerIndex];
        switch (timerOffset)
        {
        case kEeTimerCountOffset:
            return timer.count & 0xFFFFu;
        case kEeTimerModeOffset:
            return timer.mode & (kEeTimerModeConfigMask | kEeTimerModeStatusMask);
        case kEeTimerCompareOffset:
            return timer.compare & 0xFFFFu;
        case kEeTimerHoldOffset:
            return timer.hold & 0xFFFFu;
        default:
            return 0u;
        }
    }

    if (isGsPrivReg(address))
    {
        // NB: unreachable from read8/16/32/64 today, same reasoning as the write
        // path above; kept correct for direct callers.
        const uint32_t off = address & 7u;
        const uint32_t regOff = (address - PS2_GS_PRIV_REG_BASE) & ~0x7u;
        if (regOff == kGsCsrRegOffset)
        {
            return static_cast<uint32_t>((readGsCsr(gs_regs) >> (off * 8u)) & 0xFFFFFFFFull);
        }
        if (uint64_t *reg = gsRegPtr(gs_regs, address))
        {
            return static_cast<uint32_t>((*reg >> (off * 8u)) & 0xFFFFFFFFull);
        }
        return 0u;
    }

    if (address >= 0x10002000u && address <= 0x10002038u)
    {
        if (!ipuFor(this).regsClean)
            pumpIpu();
        return ioReadOrZeroFast(ioTableFor(this), m_ioRegisters, address);
    }

    if (address == 0x10003020u) // GIF_STAT
    {
        const IoFastTable &io = ioTableFor(this);
        uint32_t stat = io.readOrZero(address);
        const uint32_t mode = io.readOrZero(0x10003010u);
        const uint32_t ctrl = io.readOrZero(0x10003000u);

        // M3R and IMT mirror GIF_MODE, PSE mirrors GIF_CTRL, and M3P is the
        // effective PATH3 mask controlled by the VIF1 MSKPATH3 command.
        stat = (stat & ~0xFu) |
               (mode & 0x1u) |
               (m_path3Masked ? 0x2u : 0u) |
               (mode & 0x4u) |
               (ctrl & 0x8u);
        return stat;
    }

    if (address >= 0x10003C00u && address < 0x10003E00u)
    {
        switch (address)
        {
        case 0x10003C00u:
            return vif1_regs.stat;
        case 0x10003C10u:
            return 0u;
        case 0x10003C20u:
            return vif1_regs.err;
        case 0x10003C30u:
            return vif1_regs.mark;
        case 0x10003C40u:
            return vif1_regs.cycle;
        case 0x10003C50u:
            return vif1_regs.mode;
        case 0x10003C60u:
            return vif1_regs.num;
        case 0x10003C70u:
            return vif1_regs.mask;
        case 0x10003C80u:
            return vif1_regs.code;
        case 0x10003C90u:
            return vif1_regs.itops;
        case 0x10003CA0u:
            return vif1_regs.base;
        case 0x10003CB0u:
            return vif1_regs.ofst;
        case 0x10003CC0u:
            return vif1_regs.tops;
        case 0x10003CD0u:
            return vif1_regs.itop;
        case 0x10003CE0u:
            return vif1_regs.top;
        case 0x10003D00u:
            return vif1_regs.row[0];
        case 0x10003D10u:
            return vif1_regs.row[1];
        case 0x10003D20u:
            return vif1_regs.row[2];
        case 0x10003D30u:
            return vif1_regs.row[3];
        case 0x10003D40u:
            return vif1_regs.col[0];
        case 0x10003D50u:
            return vif1_regs.col[1];
        case 0x10003D60u:
            return vif1_regs.col[2];
        case 0x10003D70u:
            return vif1_regs.col[3];
        default:
            return 0u;
        }
    }

    if (address >= 0x10000000 && address < 0x10010000)
    {
        if (address >= 0x10008000 && address < 0x1000F000)
        {
            if ((address & 0xFF) == 0x00)
            {
                if (address == 0x1000B000u || address == 0x1000B400u)
                {
                    if (!ipuFor(this).regsClean)
                        pumpIpu();
                    return ioTableFor(this).readOrZero(address);
                }
                if (address == 0x10009000u &&
                    (m_vif1DmacPendingCompletion || !m_vif1StalledData.empty() || !m_pendingVif1Transfers.empty()))
                {
                    return ioTableFor(this).readOrZero(address);
                }
                uint32_t *slotPtr = ioFindPtr(ioTableFor(this), m_ioRegisters, address);
                if (slotPtr == nullptr)
                    return 0u;
                const uint32_t channelStatus = *slotPtr & ~0x100u;
                if (*slotPtr != channelStatus)
                    *slotPtr = channelStatus;
                return channelStatus;
            }
        }

        if (address >= 0x10000200 && address < 0x10000300)
        {
            return 0;
        }

        if (address >= 0x1000F200 && address <= 0x1000F260)
        {
            if (address == 0x1000F230)
            {
                return 0x60000;
            }
            if (address == 0x1000F240)
            {
                return 0xF0000002;
            }
            return 0;
        }
    }

    return ioReadOrZeroFast(ioTableFor(this), m_ioRegisters, address);
}

void PS2Memory::registerCodeRegion(uint32_t start, uint32_t end)
{
    if (end <= start)
    {
        std::cerr << "Ignoring invalid code region: start=0x" << std::hex << start
                  << " end=0x" << end << std::dec << std::endl;
        return;
    }

    if ((end - start) > PS2_RAM_SIZE)
    {
        std::cerr << "Ignoring oversized code region: start=0x" << std::hex << start
                  << " end=0x" << end << std::dec << std::endl;
        return;
    }

    for (const auto &existing : m_codeRegions)
    {
        if (existing.start == start && existing.end == end)
        {
            return;
        }
    }

    CodeRegion region;
    region.start = start;
    region.end = end;

    size_t sizeInWords = (end - start + 3u) / 4u;
    region.modified.resize(sizeInWords, false);

    m_codeRegions.push_back(region);
    RUNTIME_LOG("Registered code region: " << std::hex << start << " - " << end << std::dec);
}

bool PS2Memory::isAddressInRegion(uint32_t address, const CodeRegion &region)
{
    return (address >= region.start && address < region.end);
}

bool PS2Memory::isCodeAddress(uint32_t address) const
{
    for (const auto &region : m_codeRegions)
    {
        if (address >= region.start && address < region.end)
        {
            return true;
        }
    }
    return false;
}

void PS2Memory::markModified(uint32_t address, uint32_t size)
{
    if (size == 0 || m_codeRegions.empty())
    {
        return;
    }

    const uint64_t writeStart = static_cast<uint64_t>(address);
    const uint64_t writeEnd = writeStart + static_cast<uint64_t>(size);
    if (m_codeRegions.size() == 1)
    {
        const auto &r0 = m_codeRegions[0];
        if (writeEnd <= r0.start || writeStart >= r0.end)
            return;
    }

    for (auto &region : m_codeRegions)
    {
        const uint64_t regionStart = region.start;
        const uint64_t regionEnd = region.end;
        if (writeEnd <= regionStart || static_cast<uint64_t>(address) >= regionEnd)
        {
            continue;
        }

        uint32_t overlapStart = static_cast<uint32_t>(std::max<uint64_t>(address, regionStart));
        uint32_t overlapEnd = static_cast<uint32_t>(std::min<uint64_t>(writeEnd, regionEnd));

        for (uint32_t addr = overlapStart; addr < overlapEnd; addr += 4)
        {
            size_t bitIndex = (addr - region.start) / 4;
            if (bitIndex < region.modified.size())
            {
                region.modified[bitIndex] = true;
                RUNTIME_LOG("Marked code at " << std::hex << addr << std::dec << " as modified");
            }
        }
    }
}

bool PS2Memory::isCodeModified(uint32_t address, uint32_t size)
{
    if (size == 0)
    {
        return false;
    }

    const uint64_t writeEnd = static_cast<uint64_t>(address) + static_cast<uint64_t>(size);
    for (const auto &region : m_codeRegions)
    {
        const uint64_t regionStart = region.start;
        const uint64_t regionEnd = region.end;
        if (writeEnd <= regionStart || static_cast<uint64_t>(address) >= regionEnd)
        {
            continue;
        }

        uint32_t overlapStart = static_cast<uint32_t>(std::max<uint64_t>(address, regionStart));
        uint32_t overlapEnd = static_cast<uint32_t>(std::min<uint64_t>(writeEnd, regionEnd));

        for (uint32_t addr = overlapStart; addr < overlapEnd; addr += 4)
        {
            size_t bitIndex = (addr - region.start) / 4;
            if (bitIndex < region.modified.size() && region.modified[bitIndex])
            {
                return true; // Found modified code
            }
        }
    }

    return false; // No modifications found
}

void PS2Memory::clearModifiedFlag(uint32_t address, uint32_t size)
{
    if (size == 0)
    {
        return;
    }

    const uint64_t writeEnd = static_cast<uint64_t>(address) + static_cast<uint64_t>(size);
    for (auto &region : m_codeRegions)
    {
        const uint64_t regionStart = region.start;
        const uint64_t regionEnd = region.end;
        if (writeEnd <= regionStart || static_cast<uint64_t>(address) >= regionEnd)
        {
            continue;
        }

        uint32_t overlapStart = static_cast<uint32_t>(std::max<uint64_t>(address, regionStart));
        uint32_t overlapEnd = static_cast<uint32_t>(std::min<uint64_t>(writeEnd, regionEnd));

        for (uint32_t addr = overlapStart; addr < overlapEnd; addr += 4)
        {
            size_t bitIndex = (addr - region.start) / 4;
            if (bitIndex < region.modified.size())
            {
                region.modified[bitIndex] = false;
            }
        }
    }
}
