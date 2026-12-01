#include "runtime/ps2_vu1.h"
#include "runtime/gs/ps2_gif_arbiter.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/ps2_memory.h"
#include "ps2_vu1_detail.h"

#include <algorithm>
#include <bit>
#include <cfenv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <ps2_log.h>
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <immintrin.h>
#define VU1_HAS_SSE2 1
#else
#define VU1_HAS_SSE2 0
#endif

#include "ps2_vu1_jit_x64.inl"



namespace
{
    uint32_t s_vu1DiagLastStartPc = 0xFFFFFFFFu;
    uint64_t s_vu1DiagPcSeen[2048] = {};

    uint64_t s_vu1DiagPcXgkicks[2048] = {};
    uint64_t s_vu1DiagPcAdc0[2048] = {};
    uint64_t s_vu1DiagPcAdc1[2048] = {};
    uint64_t s_vu1DiagPcOtherXgk[2048] = {};

    struct VuJitPerfCounters
    {
        uint64_t skip = 0;
        uint32_t skipMask = 0;
        uint64_t tryFalse = 0;
        uint64_t ok = 0;
        uint64_t pairs = 0;
        uint64_t stop0 = 0;
        uint64_t stop1 = 0;
        uint64_t stop2 = 0;
        uint64_t trTop = 0;
        uint64_t trAdv = 0;
        uint64_t trPost = 0;
        uint64_t trPostLeaf = 0;
        uint32_t trPostSlowMask = 0;
        uint64_t trSyncXgk = 0;
        uint64_t trWaitXgk = 0;
        uint64_t trQFlg = 0;
        uint64_t trUpSlow = 0;
        uint64_t trLoSlow = 0;
        uint64_t trQVi = 0;
        uint64_t trQViGt1 = 0;
        uint64_t trQViMask = 0;
        uint64_t trDecode = 0;
        std::array<uint64_t, 192> upSlowHist{};
        std::array<uint64_t, 384> loSlowHist{};
    };
    const bool s_vuPerfDiagEnabled = (std::getenv("GT3_VU_PERF_DIAG") != nullptr);
    thread_local VuJitPerfCounters s_jitPerf[2]{};
    thread_local uint64_t t_vu1ActiveSubmitNanos = 0u;
    thread_local const VU1Interpreter *s_activeLazyJitOwner = nullptr;
    thread_local ps2_vu1_jit::Vu1JitContext *s_activeLazyJitCtx = nullptr;

    inline uint32_t diagUpperIdx(uint32_t upper) noexcept
    {
        const uint32_t op = upper & 0x3Fu;
        return (op < 0x3Cu) ? op : (64u + ((upper & 3u) | ((upper >> 4) & 0x7Cu)));
    }

    inline uint32_t diagLowerIdx(uint32_t lower) noexcept
    {
        const uint32_t opHi = (lower >> 25) & 0x7Fu;
        if (opHi != 0x40u)
            return opHi;
        const uint32_t direct = lower & 0x3Fu;
        if (direct < 0x3Cu)
            return 128u + direct;
        return 192u + ((lower & 3u) | ((lower >> 4) & 0x7Cu));
    }

    template <typename ProgressFn>
    inline void syncLazyXgkickWith(const VU1Interpreter *self, bool xgkickActive, uint64_t targetCycle,
                                   ProgressFn &&progressFn)
    {
        if (!xgkickActive || s_activeLazyJitOwner != self || s_activeLazyJitCtx == nullptr)
            return;
        auto *ctx = s_activeLazyJitCtx;
        if (targetCycle > ctx->xgkickSyncedCycle)
        {
            const uint64_t delta = targetCycle - ctx->xgkickSyncedCycle;
            ctx->xgkickSyncedCycle = targetCycle;
            progressFn(static_cast<uint32_t>(std::min<uint64_t>(delta, 0xFFFFFFFFull)));
        }
    }

    inline uint8_t scanVuCodeFlagOps(const uint8_t *vuCode, uint32_t codeSize) noexcept
    {
        if (vuCode == nullptr || codeSize < 8u)
            return 0u;
        uint8_t mask = 0u;
        for (uint32_t off = 0u; off + 8u <= codeSize; off += 8u)
        {
            uint32_t words[2];
            std::memcpy(words, vuCode + off, sizeof(words));
            if ((words[1] & 0x80000000u) != 0u)
                continue;
            const uint8_t opHi = static_cast<uint8_t>((words[0] >> 25) & 0x7Fu);
            if (opHi == 0x14u || opHi == 0x15u || opHi == 0x16u || opHi == 0x17u)
            {
                mask |= 1u;
                if (mask == 3u)
                    return mask;
            }
            else if (opHi == 0x18u || opHi == 0x1Au || opHi == 0x1Bu)
            {
                mask |= 2u;
                if (mask == 3u)
                    return mask;
            }
        }
        return mask;
    }

    bool scanVuCodeHasMacStatusOps(const uint8_t *vuCode, uint32_t codeSize)
    {
        return scanVuCodeFlagOps(vuCode, codeSize) != 0u;
    }

    struct VuStartPcMacCache
    {
        const void *owner = nullptr;
        const uint8_t *vuCode = nullptr;
        uint32_t codeSize = 0u;
        uint64_t generation = UINT64_MAX;
        uint8_t wholeFlagMask = 0u;
        // 0 = unknown, 1..4 = (flagMask + 1): bit 0 = STATUS/indirectStatus, bit 1 = MAC/indirectMac
        std::array<uint8_t, 2048> states{};
    };

    VuStartPcMacCache g_vuStartPcMacCaches[4]{};

    inline uint8_t lowerMacStatusOpMask(uint32_t lower, uint32_t upper) noexcept
    {
        if ((upper & 0x80000000u) != 0u)
            return 0u;
        const uint8_t opHi = static_cast<uint8_t>((lower >> 25) & 0x7Fu);
        if (opHi == 0x14u || opHi == 0x15u || opHi == 0x16u || opHi == 0x17u)
            return 1u;
        if (opHi == 0x18u || opHi == 0x1Au || opHi == 0x1Bu)
            return 2u;
        return 0u;
    }

    inline bool isMacStatusLowerOp(uint32_t lower, uint32_t upper) noexcept
    {
        return lowerMacStatusOpMask(lower, upper) != 0u;
    }

    inline VuStartPcMacCache *getOrInitVuFlagCache(const void *owner,
                                                   const uint8_t *vuCode,
                                                   uint32_t codeSize,
                                                   uint64_t generation) noexcept
    {
        VuStartPcMacCache *cache = &g_vuStartPcMacCaches[0];
        for (auto &entry : g_vuStartPcMacCaches)
        {
            if (entry.owner == owner)
            {
                cache = &entry;
                break;
            }
            if (entry.owner == nullptr && cache->owner != nullptr)
                cache = &entry;
        }
        if (cache->owner != owner || cache->vuCode != vuCode ||
            cache->codeSize != codeSize || cache->generation != generation)
        {
            cache->owner = owner;
            cache->vuCode = vuCode;
            cache->codeSize = codeSize;
            cache->generation = generation;
            cache->wholeFlagMask = scanVuCodeFlagOps(vuCode, codeSize);
            cache->states.fill(0u);
        }
        return cache;
    }

    inline void submitVu1XgkickPacket(PS2Memory *mem, GS *gs, const uint8_t *data, uint32_t bytes)
    {
        if (s_vuPerfDiagEnabled)
        {
            const auto t0 = std::chrono::steady_clock::now();
            if (mem)
                mem->submitGifPacket(GifPathId::Path1, data, bytes);
            else if (gs)
                gs->processGIFPacket(data, bytes);
            const auto t1 = std::chrono::steady_clock::now();
            t_vu1ActiveSubmitNanos += static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
            return;
        }
        if (mem)
            mem->submitGifPacket(GifPathId::Path1, data, bytes);
        else if (gs)
            gs->processGIFPacket(data, bytes);
    }


    constexpr uint8_t laneForComponent(uint32_t component)
    {
        return static_cast<uint8_t>(1u << (3u - component));
    }
}

void VU1Interpreter::addVfRead(InstructionUsage &usage, uint8_t reg, uint8_t lanes)
{
    if (lanes == 0u)
        return;
    for (uint32_t index = 0; index < usage.vfReadCount; ++index)
    {
        if (usage.vfRead[index].reg == reg)
        {
            usage.vfRead[index].lanes |= lanes;
            return;
        }
    }
    if (usage.vfReadCount < usage.vfRead.size())
        usage.vfRead[usage.vfReadCount++] = {reg, lanes};
}

void VU1Interpreter::addVfWrite(InstructionUsage &usage, uint8_t reg, uint8_t lanes)
{
    if (reg == 0u || lanes == 0u)
        return;
    if (usage.vfWrite.reg == 0u)
        usage.vfWrite = {reg, lanes};
    else if (usage.vfWrite.reg == reg)
        usage.vfWrite.lanes |= lanes;
}

uint8_t VU1Interpreter::vfReadLanes(const InstructionUsage &usage, uint8_t reg)
{
    for (uint32_t index = 0; index < usage.vfReadCount; ++index)
    {
        if (usage.vfRead[index].reg == reg)
            return usage.vfRead[index].lanes;
    }
    return 0u;
}

VU1Interpreter::VU1Interpreter(Unit unit)
    : m_unit(unit)
{
    reset();
}

void VU1Interpreter::resetScheduler()
{
    const bool alreadyClean =
        (m_cycle > 0u) &&
        (m_vfActiveMask == 0u) &&
        (m_flagActiveMask == 0u) &&
        (m_efuActiveMask == 0u) &&
        (m_storeActiveMask == 0u) &&
        (m_viActiveMask == 0u) &&
        (m_accActiveMask == 0u) &&
        !m_fdiv.valid &&
        !m_efu[0].valid &&
        !m_efu[1].valid &&
        !m_xgkick.active &&
        !m_lazyLatestReadyValid &&
        !m_lazyFmacRing[0].valid &&
        !m_lazyFmacRing[1].valid &&
        !m_lazyFmacRing[2].valid &&
        !m_lazyFmacRing[3].valid &&
        (m_maxReadyBusyCycle <= m_cycle) &&
        (m_efuResourceReady <= m_cycle);

    if (!alreadyClean)
    {
        m_flagPipeline = {};
        m_fdiv = {};
        m_efu = {};
        m_storePipeline = {};
        m_vfWritePipeline = {};
        m_viWritePipeline = {};
        m_accWritePipeline = {};
        m_vfReady = {};
        m_vfAnyReady.fill(0u);
        m_viReady = {};
        m_accReady = {};
        m_accAnyReady = 0u;
        m_vfLatestWrite = {};
        m_viLatestWrite = {};
        m_accLatestWrite = {};
        m_maxReadyBusyCycle = 0;
        m_vfActiveMask = 0;
        m_flagActiveMask = 0;
        m_efuActiveMask = 0;
        m_storeActiveMask = 0;
        m_viActiveMask = 0;
        m_accActiveMask = 0;
        m_nextWriteSequence = 0;
        m_efuResourceReady = 0;
        m_lazyFmacRing = {};
    }

    m_xgkick.sourceAddress = 0u;
    m_xgkick.totalBytes = 0u;
    m_xgkick.copiedBytes = 0u;
    m_xgkick.currentTagEnd = 0u;
    m_xgkick.cycleCredit = 0u;
    m_xgkick.issueCycle = 0u;
    m_xgkick.active = false;
    m_xgkick.currentTagEop = false;

    m_nextCommitCycle = UINT64_MAX;
    m_workingClip = m_state.clip;
    m_viBranchBackupValue = 0;
    m_viBranchBackupReg = 0;
    m_viBranchBackupValid = false;
    m_stopRequested = false;
    m_pendingHaltD = false;
    m_pendingHaltT = false;
    m_deferredFlagsActive = false;
    m_hasDeferredFlags = false;
    m_deferredLastMac = 0u;
    m_deferredLastStatus = 0u;
    m_deferredStickyStatus = 0u;
    m_directVfWriteActive = false;
    m_directStoreActive = false;
    m_lazyFmacHead = 0u;
    m_lazyLatestReadyMac = 0u;
    m_lazyLatestReadyStatus = 0u;
    m_lazyStickyAccum = 0u;
    m_lazyLatestReadyValid = false;
    m_lazyFmacActive = false;
    m_flagPipelineHasStatusOps = false;
}

void VU1Interpreter::reset()
{
    std::memset(&m_state, 0, sizeof(m_state));
    m_state.vf[0][3] = 1.0f;
    m_state.q = 1.0f;
    m_state.r = 0x3F800000u;
    m_cycle = 0;
    m_decodedPairGen.fill(UINT64_MAX);
    m_decodedCodeCacheValid = false;
    if (m_xgkick.packet.capacity() > 65536u)
        std::vector<uint8_t>().swap(m_xgkick.packet);
    if (m_xgkick.packet.size() < 4096u)
        m_xgkick.packet.resize(4096u);
    ps2_vu1_jit::invalidateOwner(this);
    resetScheduler();
}

float VU1Interpreter::broadcast(const float *vf, uint8_t bc)
{
    return fastNormalizeVuOperand(vf[bc & 3u]);
}

float VU1Interpreter::normalizeOperand(float value) const
{
    return fastNormalizeVuOperand(value);
}

float VU1Interpreter::normalizeResult(float value, uint32_t &laneFlags) const
{
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const uint32_t sign = bits & 0x80000000u;
    const uint32_t magnitude = bits & 0x7FFFFFFFu;
    const uint32_t exponent = (bits >> 23) & 0xFFu;

    laneFlags = sign != 0u ? 0x2u : 0u;
    if (magnitude == 0u)
    {
        laneFlags |= 0x1u;
    }
    else if (exponent == 0u)
    {
        laneFlags |= 0x5u;
        bits = sign;
    }
    else if (exponent == 0xFFu)
    {
        laneFlags |= 0x8u;
        bits = sign | 0x7F7FFFFFu;
    }

    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

uint32_t VU1Interpreter::microAddressMask() const
{
    return m_unit == Unit::VU1 ? 0x3FFFu : 0x0FFFu;
}

int32_t VU1Interpreter::readBranchVi(uint8_t reg) const
{
    if (reg == 0u)
        return 0;
    if (m_viBranchBackupValid &&
        m_viBranchBackupReg == reg)
    {
        return m_viBranchBackupValue;
    }
    return m_state.vi[reg];
}

void VU1Interpreter::recordViWriteForBranch(uint8_t reg, int32_t oldValue)
{
    if (reg == 0u)
        return;
    m_viBranchBackupValue = oldValue;
    m_viBranchBackupReg = reg;
    m_viBranchBackupValid = true;
}

#if VU1_HAS_SSE2
VU1_FORCE_INLINE void VU1Interpreter::applyDestVec(float *dst, __m128 val, uint8_t dest)
{
    if (dest == 0xFu)
    {
        _mm_storeu_ps(dst, val);
        return;
    }
    alignas(16) static constexpr uint32_t kLaneMask[16][4] = {
        {0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u},
        {0x00000000u, 0x00000000u, 0x00000000u, 0xFFFFFFFFu},
        {0x00000000u, 0x00000000u, 0xFFFFFFFFu, 0x00000000u},
        {0x00000000u, 0x00000000u, 0xFFFFFFFFu, 0xFFFFFFFFu},
        {0x00000000u, 0xFFFFFFFFu, 0x00000000u, 0x00000000u},
        {0x00000000u, 0xFFFFFFFFu, 0x00000000u, 0xFFFFFFFFu},
        {0x00000000u, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x00000000u},
        {0x00000000u, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu},
        {0xFFFFFFFFu, 0x00000000u, 0x00000000u, 0x00000000u},
        {0xFFFFFFFFu, 0x00000000u, 0x00000000u, 0xFFFFFFFFu},
        {0xFFFFFFFFu, 0x00000000u, 0xFFFFFFFFu, 0x00000000u},
        {0xFFFFFFFFu, 0x00000000u, 0xFFFFFFFFu, 0xFFFFFFFFu},
        {0xFFFFFFFFu, 0xFFFFFFFFu, 0x00000000u, 0x00000000u},
        {0xFFFFFFFFu, 0xFFFFFFFFu, 0x00000000u, 0xFFFFFFFFu},
        {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x00000000u},
        {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu},
    };
    const __m128 mask = _mm_load_ps(reinterpret_cast<const float *>(kLaneMask[dest & 0xFu]));
    const __m128 cur = _mm_loadu_ps(dst);
#if defined(__SSE4_1__)
    _mm_storeu_ps(dst, _mm_blendv_ps(cur, val, mask));
#else
    _mm_storeu_ps(dst, _mm_or_ps(_mm_and_ps(mask, val), _mm_andnot_ps(mask, cur)));
#endif
}
#endif

VU1_FORCE_INLINE void VU1Interpreter::applyDest(float *dst, const float *result, uint8_t dest)
{
#if VU1_HAS_SSE2
    applyDestVec(dst, _mm_loadu_ps(result), dest);
#else
    if (dest == 0xFu)
    {
        std::memcpy(dst, result, 16u);
        return;
    }
    if (dest & 0x8u)
        dst[0] = result[0];
    if (dest & 0x4u)
        dst[1] = result[1];
    if (dest & 0x2u)
        dst[2] = result[2];
    if (dest & 0x1u)
        dst[3] = result[3];
#endif
}

VU1_FORCE_INLINE void VU1Interpreter::applyDestAcc(const float *result, uint8_t dest)
{
    applyDest(m_state.acc, result, dest);
}

namespace
{
    struct VuX87TruncGuard
    {
#if defined(__GNUC__) && (defined(__x86_64__) || defined(__i386__))
        unsigned short prevCw = 0u;
        unsigned short targetCw = 0u;
        VuX87TruncGuard() noexcept
        {
            __asm__ __volatile__("fnstcw %0" : "=m"(prevCw));
            targetCw = static_cast<unsigned short>(prevCw | 0x0C00u);
            if (targetCw != prevCw)
                __asm__ __volatile__("fldcw %0" : : "m"(targetCw));
        }
        ~VuX87TruncGuard() noexcept
        {
            if (targetCw != prevCw)
                __asm__ __volatile__("fldcw %0" : : "m"(prevCw));
        }
#else
        int prevRound = -1;
        bool active = false;
        VuX87TruncGuard() noexcept
            : prevRound(std::fegetround()),
              active(std::fesetround(FE_TOWARDZERO) == 0)
        {
        }
        ~VuX87TruncGuard() noexcept
        {
            if (active && prevRound != -1)
                std::fesetround(prevRound);
        }
#endif
    };
}

void VU1Interpreter::normalizeFmacResult(float *result, uint8_t dest,
                                         uint8_t laneFlags[4])
{
    const VuX87TruncGuard x87Guard;
    for (uint32_t component = 0; component < 4u; ++component)
    {
        laneFlags[component] = 0u;
        if ((dest & laneForComponent(component)) == 0u)
            continue;

        long double exactResult = 0.0L;
        if (calculateFmacExactResult(component, exactResult))
        {
            laneFlags[component] = normalizeFmacExactResult(result[component], exactResult);
            continue;
        }

        uint32_t flags = 0u;
        result[component] = normalizeResult(result[component], flags);
        laneFlags[component] = static_cast<uint8_t>(flags);
    }
}

bool VU1Interpreter::calculateFmacExactResult(uint32_t component,
                                               long double &result) const
{
    const uint32_t upper = m_currentUpperInstruction;
    const uint8_t op = static_cast<uint8_t>(upper & 0x3Fu);
    const uint8_t special = op >= 0x3Cu
                                ? static_cast<uint8_t>((upper & 3u) | ((upper >> 4) & 0x7Cu))
                                : 0xFFu;
    const uint8_t fs = FS(upper);
    const uint8_t ft = FT(upper);

    const auto operand = [this](float value)
    {
        return static_cast<long double>(normalizeOperand(value));
    };
    const auto vs = [&](uint32_t lane)
    {
        return operand(m_state.vf[fs][lane]);
    };
    const auto vt = [&](uint32_t lane)
    {
        return operand(m_state.vf[ft][lane]);
    };
    const auto acc = [&](uint32_t lane)
    {
        return operand(m_state.acc[lane]);
    };

    const long double q = operand(m_state.q);
    const long double i = operand(m_state.i);

    if (op < 0x3Cu)
    {
        if (op <= 0x03u)
            result = vs(component) + vt(op & 3u);
        else if (op <= 0x07u)
            result = vs(component) - vt(op & 3u);
        else if (op <= 0x0Bu)
            result = acc(component) + vs(component) * vt(op & 3u);
        else if (op <= 0x0Fu)
            result = acc(component) - vs(component) * vt(op & 3u);
        else if (op >= 0x18u && op <= 0x1Bu)
            result = vs(component) * vt(op & 3u);
        else
        {
            switch (op)
            {
            case 0x1Cu:
                result = vs(component) * q;
                break;
            case 0x1Eu:
                result = vs(component) * i;
                break;
            case 0x20u:
                result = vs(component) + q;
                break;
            case 0x21u:
                result = acc(component) + vs(component) * q;
                break;
            case 0x22u:
                result = vs(component) + i;
                break;
            case 0x23u:
                result = acc(component) + vs(component) * i;
                break;
            case 0x24u:
                result = vs(component) - q;
                break;
            case 0x25u:
                result = acc(component) - vs(component) * q;
                break;
            case 0x26u:
                result = vs(component) - i;
                break;
            case 0x27u:
                result = acc(component) - vs(component) * i;
                break;
            case 0x28u:
                result = vs(component) + vt(component);
                break;
            case 0x29u:
                result = acc(component) + vs(component) * vt(component);
                break;
            case 0x2Au:
                result = vs(component) * vt(component);
                break;
            case 0x2Cu:
                result = vs(component) - vt(component);
                break;
            case 0x2Du:
                result = acc(component) - vs(component) * vt(component);
                break;
            case 0x2Eu:
            {
                static constexpr uint8_t left[4] = {1u, 2u, 0u, 3u};
                static constexpr uint8_t right[4] = {2u, 0u, 1u, 3u};
                result = component == 3u
                             ? 0.0L
                             : acc(component) - vs(left[component]) * vt(right[component]);
                break;
            }
            default:
                return false;
            }
        }
        return true;
    }

    if (special <= 0x03u)
        result = vs(component) + vt(special & 3u);
    else if (special <= 0x07u)
        result = vs(component) - vt(special & 3u);
    else if (special <= 0x0Bu)
        result = acc(component) + vs(component) * vt(special & 3u);
    else if (special <= 0x0Fu)
        result = acc(component) - vs(component) * vt(special & 3u);
    else if (special >= 0x18u && special <= 0x1Bu)
        result = vs(component) * vt(special & 3u);
    else
    {
        switch (special)
        {
        case 0x1Cu:
            result = vs(component) * q;
            break;
        case 0x1Eu:
            result = vs(component) * i;
            break;
        case 0x20u:
            result = vs(component) + q;
            break;
        case 0x21u:
            result = acc(component) + vs(component) * q;
            break;
        case 0x22u:
            result = vs(component) + i;
            break;
        case 0x23u:
            result = acc(component) + vs(component) * i;
            break;
        case 0x24u:
            result = vs(component) - q;
            break;
        case 0x25u:
            result = acc(component) - vs(component) * q;
            break;
        case 0x26u:
            result = vs(component) - i;
            break;
        case 0x27u:
            result = acc(component) - vs(component) * i;
            break;
        case 0x28u:
            result = vs(component) + vt(component);
            break;
        case 0x29u:
            result = acc(component) + vs(component) * vt(component);
            break;
        case 0x2Au:
            result = vs(component) * vt(component);
            break;
        case 0x2Cu:
            result = vs(component) - vt(component);
            break;
        case 0x2Du:
            result = acc(component) - vs(component) * vt(component);
            break;
        case 0x2Eu:
        {
            static constexpr uint8_t left[4] = {1u, 2u, 0u, 3u};
            static constexpr uint8_t right[4] = {2u, 0u, 1u, 3u};
            result = component == 3u
                         ? 0.0L
                         : vs(left[component]) * vt(right[component]);
            break;
        }
        default:
            return false;
        }
    }
    return true;
}

uint8_t VU1Interpreter::normalizeFmacExactResult(float &value,
                                                  long double exactResult) const
{
    const bool negative = std::signbit(exactResult);
    const long double magnitude = std::fabs(exactResult);
    const long double maximum = static_cast<long double>(std::numeric_limits<float>::max());
    const long double minimum = static_cast<long double>(std::numeric_limits<float>::min());
    uint8_t flags = negative ? 0x2u : 0u;

    uint32_t bits = negative ? 0x80000000u : 0u;
    if (magnitude == 0.0L)
    {
        flags |= 0x1u;
        std::memcpy(&value, &bits, sizeof(value));
    }
    else if (magnitude > maximum)
    {
        flags |= 0x8u;
        bits |= 0x7F7FFFFFu;
        std::memcpy(&value, &bits, sizeof(value));
    }
    else if (magnitude < minimum)
    {
        flags |= 0x5u;
        std::memcpy(&value, &bits, sizeof(value));
    }

    return flags;
}

uint32_t VU1Interpreter::calculateFmacProductSticky(uint8_t dest) const
{
    uint32_t extraSticky = 0u;
    const uint32_t upper = m_currentUpperInstruction;
    const uint8_t op = static_cast<uint8_t>(upper & 0x3Fu);
    const uint8_t special = op >= 0x3Cu ? static_cast<uint8_t>((upper & 3u) | ((upper >> 4) & 0x7Cu)) : 0xFFu;
    const bool productSum =
        (op >= 0x08u && op <= 0x0Fu) ||
        op == 0x21u || op == 0x23u || op == 0x25u || op == 0x27u ||
        op == 0x29u || op == 0x2Du || op == 0x2Eu ||
        (special >= 0x08u && special <= 0x0Fu) ||
        special == 0x21u || special == 0x23u || special == 0x25u ||
        special == 0x27u || special == 0x29u || special == 0x2Du;
    if (!productSum)
        return 0u;

    const double maximum = static_cast<double>(std::numeric_limits<float>::max());
    const double minimum = static_cast<double>(std::numeric_limits<float>::min());
    const uint8_t fs = FS(upper);
    const uint8_t ft = FT(upper);
    for (uint32_t component = 0; component < 4u; ++component)
    {
        if ((dest & laneForComponent(component)) == 0u)
            continue;
        static constexpr uint8_t crossLeft[4] = {1u, 2u, 0u, 3u};
        static constexpr uint8_t crossRight[4] = {2u, 0u, 1u, 3u};
        const uint8_t leftComponent = op == 0x2Eu ? crossLeft[component] : static_cast<uint8_t>(component);
        const float left = normalizeOperand(m_state.vf[fs][leftComponent]);
        float right = 0.0f;
        if ((op >= 0x08u && op <= 0x0Fu) || (special >= 0x08u && special <= 0x0Fu))
        {
            right = normalizeOperand(m_state.vf[ft][(op >= 0x08u && op <= 0x0Fu ? op : special) & 3u]);
        }
        else if (op == 0x21u || op == 0x25u || special == 0x21u || special == 0x25u)
        {
            right = normalizeOperand(m_state.q);
        }
        else if (op == 0x23u || op == 0x27u || special == 0x23u || special == 0x27u)
        {
            right = normalizeOperand(m_state.i);
        }
        else if (op == 0x2Eu)
        {
            right = normalizeOperand(m_state.vf[ft][crossRight[component]]);
        }
        else
        {
            right = normalizeOperand(m_state.vf[ft][component]);
        }

        // Exact 24x24-bit product fits in 48 bits <= 53-bit IEEE-754 double significand (SSE2, no x87).
        const double exactProduct = static_cast<double>(left) * static_cast<double>(right);
        const double magnitude = std::fabs(exactProduct);
        uint32_t productFlags = std::signbit(exactProduct) ? 0x2u : 0u;
        if (magnitude == 0.0)
            productFlags |= 0x1u;
        else if (magnitude > maximum)
            productFlags |= 0x8u;
        else if (magnitude < minimum)
            productFlags |= 0x5u;
        extraSticky |= productFlags & 0xFu;
    }
    return extraSticky;
}

VU1_FORCE_INLINE void VU1Interpreter::syncLazyFmac(uint64_t uptoCycle)
{
    if (m_lazyLatestReadyValid)
    {
        const uint32_t current = m_lazyLatestReadyStatus & 0xFu;
        m_state.mac = m_lazyLatestReadyMac;
        m_state.status = (m_state.status & 0xFF0u) | current | ((static_cast<uint32_t>(m_lazyStickyAccum) & 0xFu) << 6);
        m_lazyLatestReadyValid = false;
        m_lazyStickyAccum = 0u;
    }
    for (uint32_t k = 0u; k < 4u; ++k)
    {
        LazyFmacEntry &slot = m_lazyFmacRing[(m_lazyFmacHead + k) & 3u];
        if (slot.valid && slot.readyCycle <= uptoCycle)
        {
            const uint32_t current = slot.status & 0xFu;
            m_state.mac = slot.mac;
            m_state.status = (m_state.status & 0xFF0u) | current | ((static_cast<uint32_t>(slot.sticky) & 0xFu) << 6);
            slot.valid = false;
        }
    }
}

void VU1Interpreter::promoteLazyFmacToFlagPipeline()
{
    syncLazyFmac(m_cycle);
    for (uint32_t k = 0u; k < 4u; ++k)
    {
        LazyFmacEntry &slot = m_lazyFmacRing[(m_lazyFmacHead + k) & 3u];
        if (!slot.valid)
            continue;
        const uint32_t freeBits = static_cast<uint8_t>(~m_flagActiveMask);
        if (freeBits == 0u)
        {
            reportReservedInstruction(true, 0xFFFFFFFFu);
            slot.valid = false;
            continue;
        }
        const uint32_t idx = static_cast<uint32_t>(std::countr_zero(freeBits));
        m_flagActiveMask = static_cast<uint8_t>(m_flagActiveMask | (1u << idx));
        FlagPipelineEntry &entry = m_flagPipeline[idx];
        entry.readyCycle = slot.readyCycle;
        entry.issueCycle = slot.issueCycle;
        entry.mac = slot.mac;
        entry.status = slot.status & 0xFu;
        entry.extraSticky = slot.sticky;
        entry.clip = 0u;
        entry.valid = true;
        entry.writesMac = true;
        entry.writesStatus = true;
        entry.writesSticky = false;
        entry.writesClip = false;
        if (entry.readyCycle < m_nextCommitCycle)
            m_nextCommitCycle = entry.readyCycle;
        slot.valid = false;
    }
    m_lazyFmacActive = false;
}

VU1_FORCE_INLINE void VU1Interpreter::queueFmacFlagsFast(uint32_t mac, uint32_t status, uint32_t extraSticky)
{
    if (m_deferredFlagsActive)
    {
        m_deferredLastMac = mac;
        m_deferredLastStatus = status;
        m_deferredStickyStatus |= (status | extraSticky);
        m_hasDeferredFlags = true;
        return;
    }
    if (m_lazyFmacActive)
    {
        LazyFmacEntry &slot = m_lazyFmacRing[m_lazyFmacHead & 3u];
        if (slot.valid)
        {
            m_lazyLatestReadyMac = slot.mac;
            m_lazyLatestReadyStatus = slot.status;
            m_lazyLatestReadyValid = true;
            m_lazyStickyAccum |= slot.sticky;
        }
        slot.readyCycle = m_cycle + kFmacLatency;
        slot.issueCycle = m_cycle;
        slot.mac = mac;
        slot.status = status;
        slot.sticky = static_cast<uint8_t>((status | extraSticky) & 0xFu);
        slot.valid = true;
        ++m_lazyFmacHead;
        return;
    }
    const uint32_t freeBits = static_cast<uint8_t>(~m_flagActiveMask);
    if (freeBits == 0u)
    {
        reportReservedInstruction(true, 0xFFFFFFFFu);
        return;
    }

    const uint32_t idx = static_cast<uint32_t>(std::countr_zero(freeBits));
    m_flagActiveMask = static_cast<uint8_t>(m_flagActiveMask | (1u << idx));
    FlagPipelineEntry &entry = m_flagPipeline[idx];
    entry.readyCycle = m_cycle + kFmacLatency;
    entry.issueCycle = m_cycle;
    entry.mac = mac;
    entry.status = status;
    entry.extraSticky = extraSticky;
    entry.clip = 0u;
    entry.valid = true;
    entry.writesMac = true;
    entry.writesStatus = true;
    entry.writesSticky = false;
    entry.writesClip = false;
    if (entry.readyCycle < m_nextCommitCycle)
        m_nextCommitCycle = entry.readyCycle;
}

VU1_FORCE_INLINE void VU1Interpreter::updateFmacFlags(const uint8_t laneFlags[4], uint8_t dest,
                                     uint32_t extraSticky)
{
    if (dest == 0u)
        return;

    uint32_t mac = 0u;
    uint32_t status = 0u;
    for (uint32_t component = 0; component < 4u; ++component)
    {
        const uint8_t lane = laneForComponent(component);
        if ((dest & lane) == 0u)
            continue;

        const uint32_t flags = laneFlags[component];
        if ((flags & 0x1u) != 0u)
            mac |= lane;
        if ((flags & 0x2u) != 0u)
            mac |= static_cast<uint32_t>(lane) << 4;
        if ((flags & 0x4u) != 0u)
            mac |= static_cast<uint32_t>(lane) << 8;
        if ((flags & 0x8u) != 0u)
            mac |= static_cast<uint32_t>(lane) << 12;
        status |= flags;
    }

    queueFmacFlagsFast(mac, status, extraSticky);
}

VU1_FORCE_INLINE void VU1Interpreter::applyFmacDest(float *dst, float *result, uint8_t dest)
{
    uint8_t laneFlags[4]{};
    normalizeFmacResult(result, dest, laneFlags);
    updateFmacFlags(laneFlags, dest, calculateFmacProductSticky(dest));
    applyDest(dst, result, dest);
}

VU1_FORCE_INLINE void VU1Interpreter::applyFmacDestAcc(float *result, uint8_t dest)
{
    applyFmacDest(m_state.acc, result, dest);
}

VU1_FORCE_INLINE void VU1Interpreter::applyFmacDestAccTo(float *accDst, float *result, uint8_t dest)
{
    applyFmacDest(accDst, result, dest);
}

#if VU1_HAS_SSE2
VU1_FORCE_INLINE void VU1Interpreter::finishFmacFastVec(float *dst, __m128 vr, uint8_t dest,
                                                        FmacFastKind kind, __m128 vp, __m128 vleft, __m128 vright)
{
    if (dest == 0u)
        return;

    static constexpr uint8_t kDestToSseMask[16] = {
        0x0u, 0x8u, 0x4u, 0xCu,
        0x2u, 0xAu, 0x6u, 0xEu,
        0x1u, 0x9u, 0x5u, 0xDu,
        0x3u, 0xBu, 0x7u, 0xFu};
    const uint32_t sseMask = kDestToSseMask[dest & 0xFu];
    const __m128i rbitsVec = _mm_castps_si128(vr);
    const __m128i expMask = _mm_set1_epi32(0x7F800000);
    const __m128i rexpVec = _mm_and_si128(rbitsVec, expMask);
    const __m128i minExp = _mm_set1_epi32(0x01000000);
    const __m128i maxExp = _mm_set1_epi32(0x7E000000);
    __m128i badVec = _mm_or_si128(_mm_cmplt_epi32(rexpVec, minExp),
                                  _mm_cmpgt_epi32(rexpVec, maxExp));
    uint32_t extraStickyFast = 0u;
    uint32_t zMask = 0u;
    const __m128i absMask = _mm_set1_epi32(0x7FFFFFFF);

    if (kind == FmacFastKind::AddSub)
    {
        const __m128i absVec = _mm_and_si128(rbitsVec, absMask);
        const __m128i zeroVec = _mm_cmpeq_epi32(absVec, _mm_setzero_si128());
        zMask = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(zeroVec))) & sseMask;
        badVec = _mm_andnot_si128(zeroVec, badVec);
    }
    else if (kind == FmacFastKind::Mul)
    {
        const __m128 operandZero = _mm_or_ps(
            _mm_cmpeq_ps(vleft, _mm_setzero_ps()),
            _mm_cmpeq_ps(vright, _mm_setzero_ps()));
        const __m128i resultZero = _mm_cmpeq_epi32(
            _mm_and_si128(rbitsVec, absMask), _mm_setzero_si128());
        const __m128i exactZero = _mm_and_si128(resultZero, _mm_castps_si128(operandZero));
        zMask = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(exactZero))) & sseMask;
        badVec = _mm_andnot_si128(exactZero, badVec);
    }
    else if (kind == FmacFastKind::MaddSub)
    {
        const __m128i pexpVec = _mm_and_si128(_mm_castps_si128(vp), expMask);
        const __m128 operandZero = _mm_or_ps(
            _mm_cmpeq_ps(vleft, _mm_setzero_ps()),
            _mm_cmpeq_ps(vright, _mm_setzero_ps()));
        const __m128i productZero = _mm_cmpeq_epi32(
            _mm_and_si128(_mm_castps_si128(vp), absMask), _mm_setzero_si128());
        const __m128i exactProductZero = _mm_and_si128(productZero, _mm_castps_si128(operandZero));
        const __m128i badP = _mm_andnot_si128(exactProductZero,
            _mm_or_si128(_mm_cmplt_epi32(pexpVec, minExp), _mm_cmpgt_epi32(pexpVec, maxExp)));
        const __m128i resultZero = _mm_cmpeq_epi32(
            _mm_and_si128(rbitsVec, absMask), _mm_setzero_si128());
        const __m128i exactResultZero = _mm_and_si128(resultZero, exactProductZero);
        zMask = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(exactResultZero))) & sseMask;
        badVec = _mm_andnot_si128(exactResultZero, badVec);
        const __m128i cancelShift = _mm_sub_epi32(pexpVec, _mm_set1_epi32(0x0A000000));
        const __m128i cancel = _mm_cmpgt_epi32(cancelShift, rexpVec);
        badVec = _mm_or_si128(badVec, _mm_or_si128(badP, cancel));
        if ((static_cast<uint32_t>(_mm_movemask_ps(vp)) & sseMask) != 0u)
            extraStickyFast = 0x2u;
        if ((static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(exactProductZero))) & sseMask) != 0u)
            extraStickyFast |= 0x1u;
    }

    if ((static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(badVec))) & sseMask) == 0u) [[likely]]
    {
        const uint32_t signSse = static_cast<uint32_t>(_mm_movemask_ps(vr)) & sseMask;
        const uint32_t mac = static_cast<uint32_t>(kDestToSseMask[zMask]) |
                             (static_cast<uint32_t>(kDestToSseMask[signSse]) << 4);
        const uint32_t status = (zMask != 0u ? 0x1u : 0u) | (signSse != 0u ? 0x2u : 0u);
        queueFmacFlagsFast(mac, status, extraStickyFast);
        applyDestVec(dst, vr, dest);
        return;
    }

    alignas(16) float resTmp[4];
    alignas(16) float prodTmp[4];
    alignas(16) float leftTmp[4];
    alignas(16) float rightTmp[4];
    _mm_store_ps(resTmp, vr);
    _mm_store_ps(prodTmp, vp);
    _mm_store_ps(leftTmp, vleft);
    _mm_store_ps(rightTmp, vright);
    finishFmacSlowFallback(dst, resTmp, dest, kind, prodTmp, leftTmp, rightTmp);
}
#endif

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#elif defined(_MSC_VER)
__declspec(noinline)
#endif
void VU1Interpreter::finishFmacSlowFallback(float *dst, float *result, uint8_t dest,
                                            FmacFastKind kind, const float *prod, const float *left, const float *right)
{
    uint8_t laneFlags[4]{};
    uint32_t extraSticky = 0u;

    for (uint32_t component = 0; component < 4u; ++component)
    {
        if ((dest & laneForComponent(component)) == 0u)
            continue;

        const uint32_t rbits = std::bit_cast<uint32_t>(result[component]);
        const uint32_t rexp = rbits & 0x7F800000u;
        bool needExactRes = (rexp - 0x01000000u) >= 0x7D800000u;

        if (kind == FmacFastKind::AddSub)
        {
            if ((rbits & 0x7FFFFFFFu) == 0u)
            {
                laneFlags[component] = static_cast<uint8_t>(((rbits >> 30) & 0x2u) | 0x1u);
                needExactRes = false;
            }
        }
        else if (kind == FmacFastKind::Mul)
        {
            if ((rbits & 0x7FFFFFFFu) == 0u &&
                (left[component] == 0.0f || right[component] == 0.0f))
            {
                laneFlags[component] = static_cast<uint8_t>(((rbits >> 30) & 0x2u) | 0x1u);
                needExactRes = false;
            }
        }
        else // FmacFastKind::MaddSub
        {
            const uint32_t pbits = std::bit_cast<uint32_t>(prod[component]);
            const uint32_t pexp = pbits & 0x7F800000u;
            if ((pexp - 0x01000000u) < 0x7D800000u)
            {
                extraSticky |= (pbits >> 30) & 0x2u;
                if (!needExactRes && pexp > rexp + 0x0A000000u)
                    needExactRes = true;
            }
            else if ((pbits & 0x7FFFFFFFu) == 0u &&
                     (left[component] == 0.0f || right[component] == 0.0f))
            {
                extraSticky |= ((pbits >> 30) & 0x2u) | 0x1u;
                if ((rbits & 0x7FFFFFFFu) == 0u)
                {
                    laneFlags[component] = static_cast<uint8_t>(((rbits >> 30) & 0x2u) | 0x1u);
                    needExactRes = false;
                }
            }
            else
            {
                const long double exactProd = static_cast<long double>(left[component]) *
                                              static_cast<long double>(right[component]);
                float dummyProd = prod[component];
                extraSticky |= normalizeFmacExactResult(dummyProd, exactProd) & 0xFu;
                needExactRes = true;
            }
        }

        if (needExactRes)
        {
            long double exactResult = 0.0L;
            if (calculateFmacExactResult(component, exactResult))
            {
                laneFlags[component] = normalizeFmacExactResult(result[component], exactResult);
            }
            else
            {
                uint32_t flags = 0u;
                result[component] = normalizeResult(result[component], flags);
                laneFlags[component] = static_cast<uint8_t>(flags);
            }
        }
        else if ((rbits & 0x7FFFFFFFu) != 0u)
        {
            laneFlags[component] = static_cast<uint8_t>((rbits >> 30) & 0x2u);
        }
    }

    updateFmacFlags(laneFlags, dest, extraSticky);
    applyDest(dst, result, dest);
}

VU1_FORCE_INLINE void VU1Interpreter::finishFmacFastImpl(float *dst, float *result, uint8_t dest,
                                        FmacFastKind kind, const float *prod, const float *left, const float *right)
{
    if (dest == 0u)
        return;

#if VU1_HAS_SSE2
    const __m128 vr = _mm_loadu_ps(result);
    const __m128 vp = prod ? _mm_loadu_ps(prod) : _mm_setzero_ps();
    const __m128 vl = _mm_loadu_ps(left);
    const __m128 vright = _mm_loadu_ps(right);
    finishFmacFastVec(dst, vr, dest, kind, vp, vl, vright);
#else
    finishFmacSlowFallback(dst, result, dest, kind, prod, left, right);
#endif
}

VU1_FORCE_INLINE void VU1Interpreter::applyFmacDestFast(float *dst, float *result, uint8_t dest, FmacFastKind kind,
                                       const float *prod, const float *left, const float *right)
{
    finishFmacFastImpl(dst, result, dest, kind, prod, left, right);
}

VU1_FORCE_INLINE void VU1Interpreter::applyFmacDestAccFast(float *result, uint8_t dest, FmacFastKind kind,
                                          const float *prod, const float *left, const float *right)
{
    finishFmacFastImpl(m_state.acc, result, dest, kind, prod, left, right);
}

VU1_FORCE_INLINE void VU1Interpreter::applyFmacDestAccFastTo(float *accDst, float *result, uint8_t dest, FmacFastKind kind,
                                            const float *prod, const float *left, const float *right)
{
    finishFmacFastImpl(accDst, result, dest, kind, prod, left, right);
}

void VU1Interpreter::queueFsset(uint16_t immediate)
{
    if (m_lazyFmacActive)
        promoteLazyFmacToFlagPipeline();
    m_flagPipelineHasStatusOps = true;

    uint8_t active = m_flagActiveMask;
    while (active != 0u)
    {
        const uint32_t idx = static_cast<uint32_t>(std::countr_zero(active));
        active &= static_cast<uint8_t>(active - 1u);
        if (m_flagPipeline[idx].issueCycle == m_cycle)
            m_flagPipeline[idx].writesStatus = false;
    }

    const uint32_t freeBits = static_cast<uint8_t>(~m_flagActiveMask);
    if (freeBits == 0u)
    {
        reportReservedInstruction(false, 0xFFFFFFFEu);
        return;
    }
    const uint32_t idx = static_cast<uint32_t>(std::countr_zero(freeBits));
    m_flagActiveMask = static_cast<uint8_t>(m_flagActiveMask | (1u << idx));
    FlagPipelineEntry &entry = m_flagPipeline[idx];
    entry.valid = true;
    entry.issueCycle = m_cycle;
    entry.readyCycle = m_cycle + kFmacLatency;
    entry.mac = 0u;
    entry.status = static_cast<uint32_t>(immediate) & 0xFC0u;
    entry.extraSticky = 0u;
    entry.clip = 0u;
    entry.writesMac = false;
    entry.writesStatus = false;
    entry.writesSticky = true;
    entry.writesClip = false;
    if (entry.readyCycle < m_nextCommitCycle)
        m_nextCommitCycle = entry.readyCycle;
}

VU1_FORCE_INLINE void VU1Interpreter::queueClip(uint32_t clip)
{
    m_workingClip = ((m_workingClip << 6) | (clip & 0x3Fu)) & 0xFFFFFFu;
    const uint32_t freeBits = static_cast<uint8_t>(~m_flagActiveMask);
    if (freeBits == 0u)
    {
        reportReservedInstruction(true, 0xFFFFFFFDu);
        return;
    }
    const uint32_t idx = static_cast<uint32_t>(std::countr_zero(freeBits));
    m_flagActiveMask = static_cast<uint8_t>(m_flagActiveMask | (1u << idx));
    FlagPipelineEntry &entry = m_flagPipeline[idx];
    entry.valid = true;
    entry.issueCycle = m_cycle;
    entry.readyCycle = m_cycle + kFmacLatency;
    entry.mac = 0u;
    entry.status = 0u;
    entry.extraSticky = 0u;
    entry.clip = m_workingClip;
    entry.writesMac = false;
    entry.writesStatus = false;
    entry.writesSticky = false;
    entry.writesClip = true;
    if (entry.readyCycle < m_nextCommitCycle)
        m_nextCommitCycle = entry.readyCycle;
}

void VU1Interpreter::queueFcset(uint32_t clip)
{
    m_workingClip = clip & 0xFFFFFFu;
    uint8_t active = m_flagActiveMask;
    while (active != 0u)
    {
        const uint32_t idx = static_cast<uint32_t>(std::countr_zero(active));
        active &= static_cast<uint8_t>(active - 1u);
        if (m_flagPipeline[idx].issueCycle == m_cycle)
            m_flagPipeline[idx].writesClip = false;
    }

    const uint32_t freeBits = static_cast<uint8_t>(~m_flagActiveMask);
    if (freeBits == 0u)
    {
        reportReservedInstruction(false, 0xFFFFFFFAu);
        return;
    }
    const uint32_t idx = static_cast<uint32_t>(std::countr_zero(freeBits));
    m_flagActiveMask = static_cast<uint8_t>(m_flagActiveMask | (1u << idx));
    FlagPipelineEntry &entry = m_flagPipeline[idx];
    entry.valid = true;
    entry.issueCycle = m_cycle;
    entry.readyCycle = m_cycle + kFmacLatency;
    entry.mac = 0u;
    entry.status = 0u;
    entry.extraSticky = 0u;
    entry.clip = m_workingClip;
    entry.writesMac = false;
    entry.writesStatus = false;
    entry.writesSticky = false;
    entry.writesClip = true;
    if (entry.readyCycle < m_nextCommitCycle)
        m_nextCommitCycle = entry.readyCycle;
}

void VU1Interpreter::queueQ(float value, uint32_t latency, uint32_t statusDi)
{
    uint32_t ignoredFlags = 0u;
    value = normalizeResult(value, ignoredFlags);
    m_fdiv.valid = true;
    m_fdiv.readyCycle = m_cycle + latency;
    m_fdiv.value = value;
    m_fdiv.statusDi = statusDi & 0x30u;
    if (m_fdiv.readyCycle < m_nextCommitCycle)
        m_nextCommitCycle = m_fdiv.readyCycle;
    if (m_fdiv.readyCycle > m_maxReadyBusyCycle)
        m_maxReadyBusyCycle = m_fdiv.readyCycle;
}

void VU1Interpreter::queueP(float value, uint32_t latency)
{
    uint32_t ignoredFlags = 0u;
    value = normalizeResult(value, ignoredFlags);
    const uint32_t freeBits = static_cast<uint8_t>(~m_efuActiveMask) & 0x3u;
    if (freeBits == 0u)
    {
        reportReservedInstruction(false, 0xFFFFFFF9u);
        return;
    }
    const uint32_t idx = static_cast<uint32_t>(std::countr_zero(freeBits));
    m_efuActiveMask = static_cast<uint8_t>(m_efuActiveMask | (1u << idx));
    ScalarPipelineEntry &entry = m_efu[idx];
    entry.valid = true;
    entry.readyCycle = m_cycle + latency;
    entry.value = value;
    // EFU throughput is one cycle shorter than result visibility.
    m_efuResourceReady = m_cycle + (latency > 0u ? latency - 1u : 0u);
    if (entry.readyCycle < m_nextCommitCycle)
        m_nextCommitCycle = entry.readyCycle;
    if (entry.readyCycle > m_maxReadyBusyCycle)
        m_maxReadyBusyCycle = entry.readyCycle;
}

VU1_FORCE_INLINE void VU1Interpreter::queueStore(uint32_t address, const uint32_t words[4], uint8_t laneMask)
{
    if (m_directStoreActive && m_storeActiveMask == 0u &&
        m_activeVuData != nullptr && address + 16u <= m_activeVuDataSize)
    {
        syncLazyXgkickWith(this, m_xgkick.active, m_cycle,
                           [&](uint32_t d) { progressXgkickCycles(d); });
        if (laneMask == 0xFu)
        {
            std::memcpy(m_activeVuData + address, words, 16u);
            return;
        }
        if (laneMask & 0x8u)
            std::memcpy(m_activeVuData + address + 0u, &words[0], 4u);
        if (laneMask & 0x4u)
            std::memcpy(m_activeVuData + address + 4u, &words[1], 4u);
        if (laneMask & 0x2u)
            std::memcpy(m_activeVuData + address + 8u, &words[2], 4u);
        if (laneMask & 0x1u)
            std::memcpy(m_activeVuData + address + 12u, &words[3], 4u);
        return;
    }
    const uint32_t freeBits = static_cast<uint8_t>(~m_storeActiveMask);
    if (freeBits == 0u)
    {
        reportReservedInstruction(false, 0xFFFFFFFCu);
        return;
    }
    const uint32_t idx = static_cast<uint32_t>(std::countr_zero(freeBits));
    m_storeActiveMask = static_cast<uint8_t>(m_storeActiveMask | (1u << idx));
    PendingStore &store = m_storePipeline[idx];
    store.valid = true;
    store.readyCycle = m_cycle + 1u;
    store.address = address;
    store.laneMask = laneMask;
    std::memcpy(store.words.data(), words, 16u);
    if (store.readyCycle < m_nextCommitCycle)
        m_nextCommitCycle = store.readyCycle;
}

VU1_FORCE_INLINE int32_t VU1Interpreter::allocVfWriteSlot(uint8_t reg, uint8_t laneMask, uint32_t latency)
{
    if (m_vfActiveMask == 0xFFFFu)
        return -1;
    const uint32_t idx = static_cast<uint32_t>(std::countr_zero(static_cast<uint16_t>(~m_vfActiveMask)));
    m_vfActiveMask = static_cast<uint16_t>(m_vfActiveMask | static_cast<uint16_t>(1u << idx));
    PendingVfWrite &write = m_vfWritePipeline[idx];
    write.valid = true;
    write.readyCycle = m_cycle + latency;
    const uint64_t seq = ++m_nextWriteSequence;
    write.sequence = seq;
    write.reg = reg;
    write.laneMask = laneMask;
    if (laneMask == 0xFu)
    {
        m_vfLatestWrite[reg][0] = seq;
        m_vfLatestWrite[reg][1] = seq;
        m_vfLatestWrite[reg][2] = seq;
        m_vfLatestWrite[reg][3] = seq;
    }
    else
    {
        if (laneMask & 0x8u)
            m_vfLatestWrite[reg][0] = seq;
        if (laneMask & 0x4u)
            m_vfLatestWrite[reg][1] = seq;
        if (laneMask & 0x2u)
            m_vfLatestWrite[reg][2] = seq;
        if (laneMask & 0x1u)
            m_vfLatestWrite[reg][3] = seq;
    }
    if (write.readyCycle < m_nextCommitCycle)
        m_nextCommitCycle = write.readyCycle;
    return static_cast<int32_t>(idx);
}

void VU1Interpreter::queueVfWrite(uint8_t reg, uint8_t laneMask,
                                  const float value[4], uint32_t latency)
{
    if (reg == 0u || laneMask == 0u)
        return;
    const int32_t idx = allocVfWriteSlot(reg, laneMask, latency);
    if (idx < 0)
    {
        reportReservedInstruction(false, 0xFFFFFFF7u);
        return;
    }
    std::memcpy(m_vfWritePipeline[idx].value.data(), value, 16u);
}

VU1_FORCE_INLINE void VU1Interpreter::queueViWrite(uint8_t reg, int32_t value, uint32_t latency)
{
    if (reg == 0u)
        return;
    const uint32_t freeBits = static_cast<uint8_t>(~m_viActiveMask);
    if (freeBits == 0u)
    {
        reportReservedInstruction(false, 0xFFFFFFF6u);
        return;
    }
    const uint32_t idx = static_cast<uint32_t>(std::countr_zero(freeBits));
    m_viActiveMask = static_cast<uint8_t>(m_viActiveMask | (1u << idx));
    PendingViWrite &write = m_viWritePipeline[idx];
    write.valid = true;
    write.readyCycle = m_cycle + latency;
    write.sequence = ++m_nextWriteSequence;
    write.reg = reg;
    write.value = value;
    m_viLatestWrite[reg] = write.sequence;
    if (write.readyCycle < m_nextCommitCycle)
        m_nextCommitCycle = write.readyCycle;
}

VU1_FORCE_INLINE int32_t VU1Interpreter::allocAccWriteSlot(uint8_t laneMask, uint32_t latency)
{
    const uint32_t freeBits = static_cast<uint8_t>(~m_accActiveMask);
    if (freeBits == 0u)
        return -1;
    const uint32_t idx = static_cast<uint32_t>(std::countr_zero(freeBits));
    m_accActiveMask = static_cast<uint8_t>(m_accActiveMask | (1u << idx));
    PendingAccWrite &write = m_accWritePipeline[idx];
    write.valid = true;
    write.readyCycle = m_cycle + latency;
    const uint64_t seq = ++m_nextWriteSequence;
    write.sequence = seq;
    write.laneMask = laneMask;
    if (laneMask == 0xFu)
    {
        m_accLatestWrite[0] = seq;
        m_accLatestWrite[1] = seq;
        m_accLatestWrite[2] = seq;
        m_accLatestWrite[3] = seq;
    }
    else
    {
        if (laneMask & 0x8u)
            m_accLatestWrite[0] = seq;
        if (laneMask & 0x4u)
            m_accLatestWrite[1] = seq;
        if (laneMask & 0x2u)
            m_accLatestWrite[2] = seq;
        if (laneMask & 0x1u)
            m_accLatestWrite[3] = seq;
    }
    if (write.readyCycle < m_nextCommitCycle)
        m_nextCommitCycle = write.readyCycle;
    return static_cast<int32_t>(idx);
}

void VU1Interpreter::queueAccWrite(uint8_t laneMask, const float value[4], uint32_t latency)
{
    if (laneMask == 0u)
        return;
    const int32_t idx = allocAccWriteSlot(laneMask, latency);
    if (idx < 0)
    {
        reportReservedInstruction(true, 0xFFFFFFF5u);
        return;
    }
    std::memcpy(m_accWritePipeline[idx].value.data(), value, 16u);
}
VU1_FORCE_INLINE void VU1Interpreter::commitReadyPipelines()
{
    if (m_cycle < m_nextCommitCycle)
        return;

    uint64_t nextCommit = UINT64_MAX;

    if (m_flagActiveMask != 0u)
    {
        uint8_t active = m_flagActiveMask;
        while (active != 0u)
        {
            const uint32_t idx = static_cast<uint32_t>(std::countr_zero(active));
            active &= static_cast<uint8_t>(active - 1u);
            FlagPipelineEntry &entry = m_flagPipeline[idx];
            if (entry.readyCycle > m_cycle)
            {
                if (entry.readyCycle < nextCommit)
                    nextCommit = entry.readyCycle;
                continue;
            }

            if (entry.writesMac)
                m_state.mac = entry.mac;
            if (entry.writesStatus)
            {
                const uint32_t current = entry.status & 0xFu;
                m_state.status = (m_state.status & 0xFF0u) | current | ((current | entry.extraSticky) << 6);
            }
            if (entry.writesSticky)
            {
                m_state.status = (m_state.status & 0x03Fu) | (entry.status & 0xFC0u);
            }
            if (entry.writesClip)
                m_state.clip = entry.clip;
            m_flagActiveMask &= static_cast<uint8_t>(~(1u << idx));
        }
        if (m_flagActiveMask == 0u)
            m_flagPipelineHasStatusOps = false;
    }

    if (m_fdiv.valid)
    {
        if (m_fdiv.readyCycle <= m_cycle)
        {
            m_state.q = m_fdiv.value;
            const uint32_t currentDi = m_fdiv.statusDi & 0x30u;
            m_state.status = (m_state.status & 0xFCFu) | currentDi | (currentDi << 6);
            m_fdiv.valid = false;
        }
        else if (m_fdiv.readyCycle < nextCommit)
        {
            nextCommit = m_fdiv.readyCycle;
        }
    }

    if (m_efuActiveMask != 0u)
    {
        uint8_t active = m_efuActiveMask;
        while (active != 0u)
        {
            const uint32_t idx = static_cast<uint32_t>(std::countr_zero(active));
            active &= static_cast<uint8_t>(active - 1u);
            ScalarPipelineEntry &entry = m_efu[idx];
            if (entry.readyCycle <= m_cycle)
            {
                m_state.p = entry.value;
                m_efuActiveMask &= static_cast<uint8_t>(~(1u << idx));
            }
            else if (entry.readyCycle < nextCommit)
            {
                nextCommit = entry.readyCycle;
            }
        }
    }

    if ((m_storeActiveMask | m_vfActiveMask | m_viActiveMask | m_accActiveMask) != 0u)
    {
        if (m_storeActiveMask != 0u)
        {
            syncLazyXgkickWith(this, m_xgkick.active, (m_cycle > 0u) ? (m_cycle - 1u) : 0u,
                               [&](uint32_t d) { progressXgkickCycles(d); });
            uint8_t active = m_storeActiveMask;
            while (active != 0u)
            {
                const uint32_t idx = static_cast<uint32_t>(std::countr_zero(active));
                active &= static_cast<uint8_t>(active - 1u);
                PendingStore &store = m_storePipeline[idx];
                if (store.readyCycle > m_cycle)
                {
                    if (store.readyCycle < nextCommit)
                        nextCommit = store.readyCycle;
                    continue;
                }
                if (m_activeVuData && store.address + 16u <= m_activeVuDataSize)
                {
                    if (store.laneMask == 0xFu)
                    {
                        std::memcpy(m_activeVuData + store.address, store.words.data(), 16u);
                    }
                    else
                    {
                        uint32_t oldWords[4]{};
                        std::memcpy(oldWords, m_activeVuData + store.address, sizeof(oldWords));
                        for (uint32_t component = 0; component < 4u; ++component)
                        {
                            if ((store.laneMask & laneForComponent(component)) != 0u)
                                oldWords[component] = store.words[component];
                        }
                        std::memcpy(m_activeVuData + store.address, oldWords, sizeof(oldWords));
                    }
                }
                m_storeActiveMask &= static_cast<uint8_t>(~(1u << idx));
            }
        }

        if (m_vfActiveMask != 0u)
        {
            uint16_t active = m_vfActiveMask;
            while (active != 0u)
            {
                const uint32_t idx = static_cast<uint32_t>(std::countr_zero(active));
                active &= static_cast<uint16_t>(active - 1u);
                PendingVfWrite &write = m_vfWritePipeline[idx];
                if (write.readyCycle > m_cycle)
                {
                    if (write.readyCycle < nextCommit)
                        nextCommit = write.readyCycle;
                    continue;
                }
                const uint8_t reg = write.reg;
                const uint64_t seq = write.sequence;
                if (write.laneMask == 0xFu &&
                    m_vfLatestWrite[reg][0] == seq &&
                    m_vfLatestWrite[reg][1] == seq &&
                    m_vfLatestWrite[reg][2] == seq &&
                    m_vfLatestWrite[reg][3] == seq)
                {
                    std::memcpy(m_state.vf[reg], write.value.data(), 16u);
                }
                else
                {
                    if ((write.laneMask & 0x8u) != 0u && m_vfLatestWrite[reg][0] == seq)
                        m_state.vf[reg][0] = write.value[0];
                    if ((write.laneMask & 0x4u) != 0u && m_vfLatestWrite[reg][1] == seq)
                        m_state.vf[reg][1] = write.value[1];
                    if ((write.laneMask & 0x2u) != 0u && m_vfLatestWrite[reg][2] == seq)
                        m_state.vf[reg][2] = write.value[2];
                    if ((write.laneMask & 0x1u) != 0u && m_vfLatestWrite[reg][3] == seq)
                        m_state.vf[reg][3] = write.value[3];
                }
                m_vfActiveMask &= static_cast<uint16_t>(~(1u << idx));
            }
        }

        if (m_viActiveMask != 0u)
        {
            uint8_t active = m_viActiveMask;
            while (active != 0u)
            {
                const uint32_t idx = static_cast<uint32_t>(std::countr_zero(active));
                active &= static_cast<uint8_t>(active - 1u);
                PendingViWrite &write = m_viWritePipeline[idx];
                if (write.readyCycle > m_cycle)
                {
                    if (write.readyCycle < nextCommit)
                        nextCommit = write.readyCycle;
                    continue;
                }
                if (m_viLatestWrite[write.reg] == write.sequence)
                    m_state.vi[write.reg] = static_cast<int16_t>(write.value);
                m_viActiveMask &= static_cast<uint8_t>(~(1u << idx));
            }
        }

        if (m_accActiveMask != 0u)
        {
            uint8_t active = m_accActiveMask;
            while (active != 0u)
            {
                const uint32_t idx = static_cast<uint32_t>(std::countr_zero(active));
                active &= static_cast<uint8_t>(active - 1u);
                PendingAccWrite &write = m_accWritePipeline[idx];
                if (write.readyCycle > m_cycle)
                {
                    if (write.readyCycle < nextCommit)
                        nextCommit = write.readyCycle;
                    continue;
                }
                const uint64_t seq = write.sequence;
                if (write.laneMask == 0xFu &&
                    m_accLatestWrite[0] == seq &&
                    m_accLatestWrite[1] == seq &&
                    m_accLatestWrite[2] == seq &&
                    m_accLatestWrite[3] == seq)
                {
                    std::memcpy(m_state.acc, write.value.data(), 16u);
                }
                else
                {
                    if ((write.laneMask & 0x8u) != 0u && m_accLatestWrite[0] == seq)
                        m_state.acc[0] = write.value[0];
                    if ((write.laneMask & 0x4u) != 0u && m_accLatestWrite[1] == seq)
                        m_state.acc[1] = write.value[1];
                    if ((write.laneMask & 0x2u) != 0u && m_accLatestWrite[2] == seq)
                        m_state.acc[2] = write.value[2];
                    if ((write.laneMask & 0x1u) != 0u && m_accLatestWrite[3] == seq)
                        m_state.acc[3] = write.value[3];
                }
                m_accActiveMask &= static_cast<uint8_t>(~(1u << idx));
            }
        }
    }

    m_nextCommitCycle = nextCommit;
}

void VU1Interpreter::progressXgkick()
{
    if (!m_xgkick.active || !m_activeVuData || m_activeVuDataSize == 0u)
        return;

    ++m_xgkick.cycleCredit;
    while (m_xgkick.active && m_xgkick.cycleCredit >= 2u)
    {
        m_xgkick.cycleCredit -= 2u;
        if (m_xgkick.copiedBytes > XgkickPipeline::kMaxBufferSize - 16u)
        {
            reportReservedInstruction(false, 0xFFFFFFFBu);
            m_xgkick.active = false;
            return;
        }

        const uint32_t requiredBytes = m_xgkick.copiedBytes + 16u;
        if (m_xgkick.packet.size() < requiredBytes)
        {
            const uint32_t grown = std::max<uint32_t>(requiredBytes,
                std::min<uint32_t>(XgkickPipeline::kMaxBufferSize,
                    std::max<uint32_t>(4096u, static_cast<uint32_t>(m_xgkick.packet.size()) * 2u)));
            m_xgkick.packet.resize(grown);
        }

        const uint32_t qwordOffset = m_xgkick.copiedBytes;
        if ((m_activeVuDataSize & (m_activeVuDataSize - 1u)) == 0u &&
            ((m_xgkick.sourceAddress | m_xgkick.copiedBytes) & 15u) == 0u)
        {
            const uint32_t source = (m_xgkick.sourceAddress + m_xgkick.copiedBytes) & (m_activeVuDataSize - 1u);
            std::memcpy(m_xgkick.packet.data() + m_xgkick.copiedBytes, m_activeVuData + source, 16u);
        }
        else
        {
            for (uint32_t i = 0; i < 16u; ++i)
            {
                const uint32_t source = (m_xgkick.sourceAddress + m_xgkick.copiedBytes + i) % m_activeVuDataSize;
                m_xgkick.packet[m_xgkick.copiedBytes + i] = m_activeVuData[source];
            }
        }
        m_xgkick.copiedBytes += 16u;

        if (m_xgkick.currentTagEnd == 0u)
        {
            uint64_t tagLo = 0;
            std::memcpy(&tagLo, m_xgkick.packet.data() + qwordOffset, sizeof(tagLo));
            const uint32_t nloop = static_cast<uint32_t>(tagLo & 0x7FFFu);
            const uint32_t format = static_cast<uint32_t>((tagLo >> 58) & 0x3u);
            uint32_t nreg = static_cast<uint32_t>((tagLo >> 60) & 0xFu);
            if (nreg == 0u)
                nreg = 16u;

            uint64_t tagBytes = 16u;
            if (format == 0u)
                tagBytes += static_cast<uint64_t>(nloop) * nreg * 16u;
            else if (format == 1u)
                tagBytes += ((static_cast<uint64_t>(nloop) * nreg + 1u) & ~1ull) * 8u;
            else if (format == 2u)
                tagBytes += static_cast<uint64_t>(nloop) * 16u;
            else
            {
                reportReservedInstruction(false, 0xFFFFFFF8u);
                m_xgkick.active = false;
                return;
            }

            if (tagBytes > XgkickPipeline::kMaxBufferSize - qwordOffset)
            {
                reportReservedInstruction(false, 0xFFFFFFFBu);
                m_xgkick.active = false;
                return;
            }
            m_xgkick.currentTagEnd = qwordOffset + static_cast<uint32_t>(tagBytes);
            m_xgkick.currentTagEop = ((tagLo >> 15) & 1u) != 0u;
            if (m_xgkick.currentTagEop)
                m_xgkick.totalBytes = m_xgkick.currentTagEnd;
        }

        if (m_xgkick.copiedBytes >= m_xgkick.currentTagEnd)
        {
            if (m_xgkick.currentTagEop)
                finishXgkick();
            else
            {
                // PATH1 chains can legitimately exceed the diagnostic staging
                // buffer before an EOP tag (GT3 does this for race geometry).
                // A complete GIFtag is independently consumable, so enqueue it
                // now and reuse the buffer for the following tag while keeping
                // the XGKICK stream active and ordered on PATH1.
                submitVu1XgkickPacket(m_activeMemory, m_activeGs, m_xgkick.packet.data(), m_xgkick.copiedBytes);

                m_xgkick.sourceAddress =
                    (m_xgkick.sourceAddress + m_xgkick.copiedBytes) % m_activeVuDataSize;
                m_xgkick.copiedBytes = 0u;
                m_xgkick.currentTagEnd = 0u;
                m_xgkick.currentTagEop = false;
            }
        }
    }
}

void VU1Interpreter::progressXgkickCycles(uint32_t cycles)
{
    if (!m_xgkick.active || !m_activeVuData || m_activeVuDataSize == 0u)
        return;

    m_xgkick.cycleCredit += cycles;
    while (m_xgkick.active && m_xgkick.cycleCredit >= 2u)
    {
        if (m_xgkick.currentTagEnd == 0u)
        {
            m_xgkick.cycleCredit -= 2u;
            if (m_xgkick.copiedBytes > XgkickPipeline::kMaxBufferSize - 16u)
            {
                reportReservedInstruction(false, 0xFFFFFFFBu);
                m_xgkick.active = false;
                return;
            }
            const uint32_t requiredBytes = m_xgkick.copiedBytes + 16u;
            if (m_xgkick.packet.size() < requiredBytes)
            {
                const uint32_t grown = std::max<uint32_t>(requiredBytes,
                    std::min<uint32_t>(XgkickPipeline::kMaxBufferSize,
                        std::max<uint32_t>(4096u, static_cast<uint32_t>(m_xgkick.packet.size()) * 2u)));
                m_xgkick.packet.resize(grown);
            }
            const uint32_t qwordOffset = m_xgkick.copiedBytes;
            if ((m_activeVuDataSize & (m_activeVuDataSize - 1u)) == 0u &&
                ((m_xgkick.sourceAddress | m_xgkick.copiedBytes) & 15u) == 0u)
            {
                const uint32_t source = (m_xgkick.sourceAddress + m_xgkick.copiedBytes) & (m_activeVuDataSize - 1u);
                std::memcpy(m_xgkick.packet.data() + m_xgkick.copiedBytes, m_activeVuData + source, 16u);
            }
            else
            {
                for (uint32_t i = 0; i < 16u; ++i)
                {
                    const uint32_t source = (m_xgkick.sourceAddress + m_xgkick.copiedBytes + i) % m_activeVuDataSize;
                    m_xgkick.packet[m_xgkick.copiedBytes + i] = m_activeVuData[source];
                }
            }
            m_xgkick.copiedBytes += 16u;

            uint64_t tagLo = 0;
            std::memcpy(&tagLo, m_xgkick.packet.data() + qwordOffset, sizeof(tagLo));
            const uint32_t nloop = static_cast<uint32_t>(tagLo & 0x7FFFu);
            const uint32_t format = static_cast<uint32_t>((tagLo >> 58) & 0x3u);
            uint32_t nreg = static_cast<uint32_t>((tagLo >> 60) & 0xFu);
            if (nreg == 0u)
                nreg = 16u;

            uint64_t tagBytes = 16u;
            if (format == 0u)
                tagBytes += static_cast<uint64_t>(nloop) * nreg * 16u;
            else if (format == 1u)
                tagBytes += ((static_cast<uint64_t>(nloop) * nreg + 1u) & ~1ull) * 8u;
            else if (format == 2u)
                tagBytes += static_cast<uint64_t>(nloop) * 16u;
            else
            {
                reportReservedInstruction(false, 0xFFFFFFF8u);
                m_xgkick.active = false;
                return;
            }

            if (tagBytes > XgkickPipeline::kMaxBufferSize - qwordOffset)
            {
                reportReservedInstruction(false, 0xFFFFFFFBu);
                m_xgkick.active = false;
                return;
            }
            m_xgkick.currentTagEnd = qwordOffset + static_cast<uint32_t>(tagBytes);
            m_xgkick.currentTagEop = ((tagLo >> 15) & 1u) != 0u;
            if (m_xgkick.currentTagEop)
                m_xgkick.totalBytes = m_xgkick.currentTagEnd;
        }
        else
        {
            const uint32_t availQwords = m_xgkick.cycleCredit >> 1u;
            const uint32_t remBytes = m_xgkick.currentTagEnd - m_xgkick.copiedBytes;
            const uint32_t remQwords = (remBytes + 15u) >> 4u;
            const uint32_t batchQwords = std::min(availQwords, remQwords);
            const uint32_t batchBytes = batchQwords * 16u;
            if (m_xgkick.copiedBytes > XgkickPipeline::kMaxBufferSize - batchBytes)
            {
                reportReservedInstruction(false, 0xFFFFFFFBu);
                m_xgkick.active = false;
                return;
            }
            const uint32_t requiredBytes = m_xgkick.copiedBytes + batchBytes;
            if (m_xgkick.packet.size() < requiredBytes)
            {
                uint32_t grown = std::max<uint32_t>(4096u, static_cast<uint32_t>(m_xgkick.packet.size()));
                while (grown < requiredBytes)
                    grown = std::min<uint32_t>(XgkickPipeline::kMaxBufferSize, grown * 2u);
                m_xgkick.packet.resize(grown);
            }
            if ((m_activeVuDataSize & (m_activeVuDataSize - 1u)) == 0u &&
                ((m_xgkick.sourceAddress | m_xgkick.copiedBytes) & 15u) == 0u)
            {
                const uint32_t mask = m_activeVuDataSize - 1u;
                uint32_t copied = 0u;
                uint32_t src = (m_xgkick.sourceAddress + m_xgkick.copiedBytes) & mask;
                while (copied < batchBytes)
                {
                    const uint32_t chunk = std::min(batchBytes - copied, m_activeVuDataSize - src);
                    std::memcpy(m_xgkick.packet.data() + m_xgkick.copiedBytes + copied, m_activeVuData + src, chunk);
                    copied += chunk;
                    src = (src + chunk) & mask;
                }
            }
            else
            {
                for (uint32_t i = 0; i < batchBytes; ++i)
                {
                    const uint32_t source = (m_xgkick.sourceAddress + m_xgkick.copiedBytes + i) % m_activeVuDataSize;
                    m_xgkick.packet[m_xgkick.copiedBytes + i] = m_activeVuData[source];
                }
            }
            m_xgkick.cycleCredit -= batchQwords * 2u;
            m_xgkick.copiedBytes += batchBytes;
        }

        if (m_xgkick.copiedBytes >= m_xgkick.currentTagEnd)
        {
            if (m_xgkick.currentTagEop)
                finishXgkick();
            else
            {
                submitVu1XgkickPacket(m_activeMemory, m_activeGs, m_xgkick.packet.data(), m_xgkick.copiedBytes);

                m_xgkick.sourceAddress =
                    (m_xgkick.sourceAddress + m_xgkick.copiedBytes) % m_activeVuDataSize;
                m_xgkick.copiedBytes = 0u;
                m_xgkick.currentTagEnd = 0u;
                m_xgkick.currentTagEop = false;
            }
        }
    }
}

void VU1Interpreter::finishXgkick()
{
    if (!m_xgkick.active)
        return;


    static const bool perfDiagXgk = (std::getenv("GT3_VU_PERF_DIAG") != nullptr);
    if (perfDiagXgk && m_unit == Unit::VU1 && s_vu1DiagLastStartPc != 0xFFFFFFFFu && m_xgkick.totalBytes >= 16u)
    {
        const uint32_t slot = (s_vu1DiagLastStartPc >> 3u) & 0x7FFu;
        ++s_vu1DiagPcXgkicks[slot];
        uint64_t tagLo = 0u, tagHi = 0u;
        std::memcpy(&tagLo, m_xgkick.packet.data(), 8u);
        std::memcpy(&tagHi, m_xgkick.packet.data() + 8u, 8u);
        const uint32_t nloop = static_cast<uint32_t>(tagLo & 0x7FFFu);
        const uint32_t flg = static_cast<uint32_t>((tagLo >> 58u) & 0x3u);
        uint32_t nreg = static_cast<uint32_t>((tagLo >> 60u) & 0xFu);
        if (nreg == 0u) nreg = 16u;
        const uint32_t lastReg = static_cast<uint32_t>((tagHi >> (4u * (nreg - 1u))) & 0xFu);
        if (flg == 0u && nreg == 3u && (lastReg == 4u || lastReg == 5u))
        {
            for (uint32_t k = 0u; k < nloop && (16u + (k + 1u) * 48u) <= m_xgkick.totalBytes; ++k)
            {
                const uint8_t adcByte = m_xgkick.packet[16u + k * 48u + 32u + 13u];
                if (adcByte & 0x80u)
                    ++s_vu1DiagPcAdc1[slot];
                else
                    ++s_vu1DiagPcAdc0[slot];
            }
        }
        else
        {
            ++s_vu1DiagPcOtherXgk[slot];
        }
    }
    static const char *const path = std::getenv("GT3_TEST_XGKICK_DUMP"); if (path)
    {
        static std::ofstream dump(path, std::ios::binary);
        static uint32_t dumpCount = 0u;
        const uint32_t pc = s_vu1DiagLastStartPc;
        const uint64_t seen = (pc != 0xFFFFFFFFu) ? s_vu1DiagPcSeen[(pc >> 3u) & 0x7FFu] : 0u;
        const bool match1a18 = (m_unit == Unit::VU1 && pc == 0x1a18u && (seen == 5000u || seen == 5001u || seen == 10000u));
        const bool match19f0 = (m_unit == Unit::VU1 && pc == 0x19f0u &&
                                (seen == 1u || seen == 2u || seen == 100u || seen == 101u ||
                                 seen == 500u || seen == 501u || seen == 1000u || seen == 1001u ||
                                 seen == 1500u || seen == 2000u));
        if ((match1a18 || match19f0) && dumpCount < 64u)
        {
            std::cerr << "[GT3-XGKICK-DUMP] idx=" << dumpCount
                      << " pc=0x" << std::hex << pc
                      << std::dec << " seen=" << seen
                      << " bytes=" << m_xgkick.totalBytes
                      << " src=0x" << std::hex << m_xgkick.sourceAddress << std::dec << "\n";
            ++dumpCount;
            const uint32_t header[3] = {m_xgkick.totalBytes, m_xgkick.sourceAddress, m_cycle};
            dump.write(reinterpret_cast<const char *>(header), sizeof(header));
            dump.write(reinterpret_cast<const char *>(m_xgkick.packet.data()), m_xgkick.totalBytes);
            dump.flush();
        }
    }

    submitVu1XgkickPacket(m_activeMemory, m_activeGs, m_xgkick.packet.data(), m_xgkick.totalBytes);
    m_xgkick.active = false;
}

void VU1Interpreter::startXgkick(uint32_t qwordAddress)
{
    if (m_unit != Unit::VU1 || !m_activeVuData || m_activeVuDataSize < 16u)
        return;

    const uint32_t sourceAddress = (qwordAddress * 16u) % m_activeVuDataSize;
    if (m_xgkick.packet.size() < 4096u)
        m_xgkick.packet.resize(4096u);
    m_xgkick.totalBytes = 0u;
    m_xgkick.copiedBytes = 0u;
    m_xgkick.currentTagEnd = 0u;
    m_xgkick.cycleCredit = 0u;
    m_xgkick.issueCycle = 0u;
    m_xgkick.active = false;
    m_xgkick.currentTagEop = false;
    m_xgkick.active = true;
    m_xgkick.sourceAddress = sourceAddress;
    m_xgkick.cycleCredit = 1u; // XGKICK's issue cycle counts toward PATH1.
    m_xgkick.issueCycle = m_cycle;
    if (s_activeLazyJitOwner == this && s_activeLazyJitCtx != nullptr)
    {
        s_activeLazyJitCtx->xgkickSyncedCycle = m_cycle;
        uint32_t rangeStart = 0u;
        uint32_t rangeLen = 0xFFFFFFFFu;
        if (sourceAddress + 16u <= m_activeVuDataSize)
        {
            uint64_t tagLo = 0u;
            std::memcpy(&tagLo, m_activeVuData + sourceAddress, sizeof(tagLo));
            const bool eop = ((tagLo >> 15) & 1u) != 0u;
            const uint32_t format = static_cast<uint32_t>((tagLo >> 58) & 0x3u);
            if (eop && format < 3u)
            {
                const uint32_t nloop = static_cast<uint32_t>(tagLo & 0x7FFFu);
                uint32_t nreg = static_cast<uint32_t>((tagLo >> 60) & 0xFu);
                if (nreg == 0u)
                    nreg = 16u;
                uint64_t tagBytes = 16u;
                if (format == 0u)
                    tagBytes += static_cast<uint64_t>(nloop) * nreg * 16u;
                else if (format == 1u)
                    tagBytes += ((static_cast<uint64_t>(nloop) * nreg + 1u) & ~1ull) * 8u;
                else
                    tagBytes += static_cast<uint64_t>(nloop) * 16u;
                if (tagBytes <= XgkickPipeline::kMaxBufferSize &&
                    tagBytes <= m_activeVuDataSize - sourceAddress)
                {
                    rangeStart = sourceAddress;
                    rangeLen = static_cast<uint32_t>(tagBytes);
                }
            }
        }
        s_activeLazyJitCtx->xgkickRangeStart = rangeStart;
        s_activeLazyJitCtx->xgkickRangeLen = rangeLen;
    }
}

VU1_FORCE_INLINE void VU1Interpreter::advanceOneCycle()
{
    ++m_cycle;
    m_state.cycles = m_cycle;
    // LSU commits become visible at the cycle boundary before PATH1 consumes
    // its next qword from VU memory.
    if (m_cycle >= m_nextCommitCycle)
        commitReadyPipelines();
    if (m_xgkick.active)
        progressXgkick();
}

VU1_FORCE_INLINE void VU1Interpreter::advanceTo(uint64_t targetCycle)
{
    if (!m_xgkick.active || s_activeLazyJitOwner == this)
    {
        while (m_cycle < targetCycle)
        {
            const uint64_t nextStop = std::min(targetCycle, m_nextCommitCycle);
            m_cycle = (nextStop > m_cycle) ? nextStop : (m_cycle + 1u);
            m_state.cycles = m_cycle;
            if (m_cycle >= m_nextCommitCycle)
                commitReadyPipelines();
        }
        return;
    }
    while (m_cycle < targetCycle && m_xgkick.active)
    {
        const uint64_t nextStop = std::min(targetCycle, m_nextCommitCycle);
        const uint64_t delta = (nextStop > m_cycle) ? (nextStop - m_cycle) : 1u;
        m_cycle += delta;
        m_state.cycles = m_cycle;
        if (m_cycle >= m_nextCommitCycle)
            commitReadyPipelines();
        progressXgkickCycles(static_cast<uint32_t>(delta));
    }
    while (m_cycle < targetCycle)
    {
        const uint64_t nextStop = std::min(targetCycle, m_nextCommitCycle);
        m_cycle = (nextStop > m_cycle) ? nextStop : (m_cycle + 1u);
        m_state.cycles = m_cycle;
        if (m_cycle >= m_nextCommitCycle)
            commitReadyPipelines();
    }
}

bool VU1Interpreter::pipelinesPending() const
{
    return m_fdiv.valid || m_xgkick.active || m_vfActiveMask != 0u ||
           (m_efuActiveMask | m_flagActiveMask | m_storeActiveMask | m_viActiveMask | m_accActiveMask) != 0u;
}

void VU1Interpreter::flushPipelines()
{
    uint32_t flushSteps = 0u;
    constexpr uint32_t kMaxFlushSteps = 65536u;
    while (pipelinesPending())
    {
        if (++flushSteps > kMaxFlushSteps)
        {
            std::cerr << "[VU1] flushPipelines aborted after " << kMaxFlushSteps
                      << " steps (possible non-EOP XGKICK stream)" << std::endl;
            m_xgkick.active = false;
            break;
        }
        if (!m_xgkick.active && m_nextCommitCycle != UINT64_MAX && m_nextCommitCycle > m_cycle)
        {
            m_cycle = m_nextCommitCycle;
            m_state.cycles = m_cycle;
            commitReadyPipelines();
        }
        else if (m_xgkick.active)
        {
            const uint64_t nextCommit = m_nextCommitCycle;
            const uint32_t qwordsLeft = (m_xgkick.currentTagEnd > m_xgkick.copiedBytes)
                                            ? ((m_xgkick.currentTagEnd - m_xgkick.copiedBytes + 15u) >> 4u)
                                            : 1u;
            uint64_t step = (qwordsLeft * 2u > m_xgkick.cycleCredit)
                                ? static_cast<uint64_t>(qwordsLeft * 2u - m_xgkick.cycleCredit)
                                : 1u;
            if (nextCommit > m_cycle && m_cycle + step > nextCommit)
                step = nextCommit - m_cycle;
            if (step == 0u)
                step = 1u;
            m_cycle += step;
            m_state.cycles = m_cycle;
            if (m_cycle >= m_nextCommitCycle)
                commitReadyPipelines();
            progressXgkickCycles(static_cast<uint32_t>(step));
        }
        else
        {
            advanceOneCycle();
        }
    }
    if (m_hasDeferredFlags)
    {
        const uint32_t currentZsuo = m_deferredLastStatus & 0xFu;
        m_state.mac = m_deferredLastMac;
        m_state.status = (m_state.status & 0xFF0u) | currentZsuo | ((m_deferredStickyStatus & 0xFu) << 6);
        m_hasDeferredFlags = false;
        m_deferredStickyStatus = 0u;
    }
    if (m_lazyFmacActive)
        syncLazyFmac(UINT64_MAX);
}

VU1_FORCE_INLINE uint64_t VU1Interpreter::calculatePairReadyCycle(const DecodedInstructionPair &decoded) const
{
    if (m_cycle >= m_maxReadyBusyCycle &&
        (!m_xgkick.active || (decoded.resourceCheckMask & 0x10u) == 0u))
    {
        return m_cycle;
    }

    uint64_t ready = m_cycle;
    auto checkVfReads = [&](const InstructionUsage &usage) noexcept
    {
        for (uint32_t index = 0; index < usage.vfReadCount; ++index)
        {
            const VfAccess &access = usage.vfRead[index];
            if (m_vfAnyReady[access.reg] <= ready)
                continue;
            const uint64_t *rp = m_vfReady[access.reg].data();
            if (access.lanes == 0xFu)
            {
                ready = m_vfAnyReady[access.reg];
            }
            else
            {
                if ((access.lanes & 0x8u) != 0u && rp[0] > ready) ready = rp[0];
                if ((access.lanes & 0x4u) != 0u && rp[1] > ready) ready = rp[1];
                if ((access.lanes & 0x2u) != 0u && rp[2] > ready) ready = rp[2];
                if ((access.lanes & 0x1u) != 0u && rp[3] > ready) ready = rp[3];
            }
        }
    };
    if (!decoded.upperIsNop)
    {
        checkVfReads(decoded.upperUsage);
        const uint8_t accRead = decoded.upperUsage.accRead;
        if (accRead != 0u && m_accAnyReady > ready)
        {
            if (accRead == 0xFu)
            {
                const uint64_t m01 = (m_accReady[0] > m_accReady[1]) ? m_accReady[0] : m_accReady[1];
                const uint64_t m23 = (m_accReady[2] > m_accReady[3]) ? m_accReady[2] : m_accReady[3];
                const uint64_t mall = (m01 > m23) ? m01 : m23;
                if (mall > ready)
                    ready = mall;
            }
            else
            {
                if ((accRead & 0x8u) != 0u && m_accReady[0] > ready) ready = m_accReady[0];
                if ((accRead & 0x4u) != 0u && m_accReady[1] > ready) ready = m_accReady[1];
                if ((accRead & 0x2u) != 0u && m_accReady[2] > ready) ready = m_accReady[2];
                if ((accRead & 0x1u) != 0u && m_accReady[3] > ready) ready = m_accReady[3];
            }
        }
    }
    if (!decoded.lowerIsNop)
    {
        if (decoded.lowerUsage.vfReadCount != 0u)
            checkVfReads(decoded.lowerUsage);
        uint16_t viMask = static_cast<uint16_t>(decoded.lowerUsage.viRead & 0xFFFEu);
        while (viMask != 0u)
        {
            const uint32_t reg = static_cast<uint32_t>(std::countr_zero(viMask));
            viMask &= static_cast<uint16_t>(viMask - 1u);
            if (m_viReady[reg] > ready)
                ready = m_viReady[reg];
        }
    }

    if (decoded.resourceCheckMask != 0u)
    {
        const uint8_t rmask = decoded.resourceCheckMask;
        if ((rmask & 0x05u) != 0u && m_fdiv.valid && m_fdiv.readyCycle > ready)
            ready = m_fdiv.readyCycle;
        if ((rmask & 0x02u) != 0u && m_efuResourceReady > ready)
            ready = m_efuResourceReady;
        if ((rmask & 0x08u) != 0u && m_efuActiveMask != 0u)
        {
            uint8_t active = m_efuActiveMask;
            while (active != 0u)
            {
                const uint32_t idx = static_cast<uint32_t>(std::countr_zero(active));
                active &= static_cast<uint8_t>(active - 1u);
                if (m_efu[idx].readyCycle > ready)
                    ready = m_efu[idx].readyCycle;
            }
        }
        if ((rmask & 0x10u) != 0u && m_xgkick.active && m_cycle + 1u > ready)
            ready = m_cycle + 1u;
    }
    return ready;
}

VU1_FORCE_INLINE void VU1Interpreter::markPairWrites(const DecodedInstructionPair &decoded)
{
    uint64_t maxUntil = m_maxReadyBusyCycle;
    const VfAccess lowerWrite = decoded.lowerUsage.vfWrite;
    if (lowerWrite.reg != 0u &&
        decoded.suppressedLowerVf != lowerWrite.reg)
    {
        const uint32_t latency = decoded.lowerUsage.vfLatency != 0u
                                     ? decoded.lowerUsage.vfLatency
                                     : decoded.lowerUsage.latency;
        const uint64_t until = m_cycle + latency;
        uint64_t *wp = m_vfReady[lowerWrite.reg].data();
        if (lowerWrite.lanes == 0xFu)
        {
            wp[0] = until;
            wp[1] = until;
            wp[2] = until;
            wp[3] = until;
        }
        else
        {
            if ((lowerWrite.lanes & 0x8u) != 0u) wp[0] = until;
            if ((lowerWrite.lanes & 0x4u) != 0u) wp[1] = until;
            if ((lowerWrite.lanes & 0x2u) != 0u) wp[2] = until;
            if ((lowerWrite.lanes & 0x1u) != 0u) wp[3] = until;
        }
        if (until > m_vfAnyReady[lowerWrite.reg])
            m_vfAnyReady[lowerWrite.reg] = until;
        if (until > maxUntil)
            maxUntil = until;
    }

    const VfAccess upperWrite = decoded.upperUsage.vfWrite;
    if (upperWrite.reg != 0u)
    {
        const uint32_t latency = decoded.upperUsage.vfLatency != 0u
                                     ? decoded.upperUsage.vfLatency
                                     : decoded.upperUsage.latency;
        const uint64_t until = m_cycle + latency;
        uint64_t *wp = m_vfReady[upperWrite.reg].data();
        if (upperWrite.lanes == 0xFu)
        {
            wp[0] = until;
            wp[1] = until;
            wp[2] = until;
            wp[3] = until;
        }
        else
        {
            if ((upperWrite.lanes & 0x8u) != 0u) wp[0] = until;
            if ((upperWrite.lanes & 0x4u) != 0u) wp[1] = until;
            if ((upperWrite.lanes & 0x2u) != 0u) wp[2] = until;
            if ((upperWrite.lanes & 0x1u) != 0u) wp[3] = until;
        }
        if (until > m_vfAnyReady[upperWrite.reg])
            m_vfAnyReady[upperWrite.reg] = until;
        if (until > maxUntil)
            maxUntil = until;
    }

    uint16_t viMask = static_cast<uint16_t>(decoded.lowerUsage.viWrite & 0xFFFEu);
    if (viMask != 0u)
    {
        const uint32_t latency = decoded.lowerUsage.viLatency != 0u ? decoded.lowerUsage.viLatency : decoded.lowerUsage.latency;
        const uint64_t until = m_cycle + latency;
        while (viMask != 0u)
        {
            const uint32_t reg = static_cast<uint32_t>(std::countr_zero(viMask));
            viMask &= static_cast<uint16_t>(viMask - 1u);
            m_viReady[reg] = until;
        }
        if (until > maxUntil)
            maxUntil = until;
    }
    if (decoded.upperUsage.accWrite != 0u)
    {
        const uint64_t until = m_cycle + kAccForwardLatency;
        for (uint32_t component = 0; component < 4u; ++component)
        {
            if ((decoded.upperUsage.accWrite & laneForComponent(component)) != 0u)
                m_accReady[component] = until;
        }
        if (until > m_accAnyReady)
            m_accAnyReady = until;
        if (until > maxUntil)
            maxUntil = until;
    }
    m_maxReadyBusyCycle = maxUntil;
}

VU1Interpreter::InstructionUsage VU1Interpreter::decodeUpperUsage(uint32_t upper) const
{
    InstructionUsage usage;
    usage.pipeline = PipelineFmac;
    usage.latency = kFmacLatency;

    const uint8_t op = static_cast<uint8_t>(upper & 0x3Fu);
    const uint8_t dest = DEST(upper);
    const uint8_t fs = FS(upper);
    const uint8_t ft = FT(upper);
    const uint8_t fd = FD(upper);

    if (op <= 0x2Fu)
    {
        addVfRead(usage, fs, dest);
        addVfWrite(usage, fd, dest);
        if (op <= 0x1Bu)
            addVfRead(usage, ft, laneForComponent(op & 3u));
        else if (op >= 0x28u)
            addVfRead(usage, ft, op == 0x2Eu ? 0xEu : dest);
        if (op == 0x08u || op == 0x09u || op == 0x0Au || op == 0x0Bu ||
            op == 0x0Cu || op == 0x0Du || op == 0x0Eu || op == 0x0Fu ||
            op == 0x21u || op == 0x23u || op == 0x25u || op == 0x27u ||
            op == 0x29u || op == 0x2Du || op == 0x2Eu)
        {
            usage.accRead = dest;
        }
        return usage;
    }

    if (op >= 0x3Cu)
    {
        const uint8_t special = static_cast<uint8_t>((upper & 3u) | ((upper >> 4) & 0x7Cu));
        const bool writesAcc =
            special <= 0x0Fu ||
            (special >= 0x18u && special <= 0x1Cu) ||
            special == 0x1Eu ||
            (special >= 0x20u && special <= 0x2Au) ||
            (special >= 0x2Cu && special <= 0x2Eu);
        if (writesAcc)
        {
            addVfRead(usage, fs, dest);
            if (special <= 0x1Bu)
                addVfRead(usage, ft, laneForComponent(special & 3u));
            else if ((special >= 0x28u && special <= 0x2Eu))
                addVfRead(usage, ft, special == 0x2Eu ? 0xEu : dest);
            usage.accWrite = dest;
            if ((special >= 0x08u && special <= 0x0Fu) ||
                special == 0x21u || special == 0x23u || special == 0x25u ||
                special == 0x27u || special == 0x29u || special == 0x2Du)
            {
                usage.accRead = dest;
            }
        }
        else if (special >= 0x10u && special <= 0x17u)
        {
            addVfRead(usage, fs, dest);
            addVfWrite(usage, ft, dest);
        }
        else if (special == 0x1Du)
        {
            addVfRead(usage, fs, dest);
            addVfWrite(usage, ft, dest);
        }
        else if (special == 0x1Fu)
        {
            addVfRead(usage, fs, 0xEu);
            addVfRead(usage, ft, 0x1u);
            usage.writesClip = true;
        }
        else if (special != 0x2Fu && special != 0x30u)
        {
            usage.reserved = true;
        }
        return usage;
    }

    usage.reserved = true;
    return usage;
}

VU1Interpreter::InstructionUsage VU1Interpreter::decodeLowerUsage(uint32_t lower) const
{
    InstructionUsage usage;
    if (lower == 0u || lower == 0x8000033Cu)
        return usage;

    const uint8_t opHi = static_cast<uint8_t>((lower >> 25) & 0x7Fu);
    const uint8_t vfT = FT(lower);
    const uint8_t vfS = FS(lower);
    const uint8_t viT = VIT(lower);
    const uint8_t viS = VIS(lower);
    const uint8_t viD = VID(lower);
    const uint8_t dest = DEST(lower);
    auto readVi = [&](uint8_t reg)
    {
        if (reg != 0u)
            usage.viRead |= static_cast<uint16_t>(1u << reg);
    };
    auto writeVi = [&](uint8_t reg)
    {
        if (reg != 0u)
            usage.viWrite |= static_cast<uint16_t>(1u << reg);
    };

    switch (opHi)
    {
    case 0x00:
        usage.pipeline = PipelineLsu;
        usage.latency = 4u;
        readVi(viS);
        addVfWrite(usage, vfT, dest);
        return usage;
    case 0x01:
        usage.pipeline = PipelineLsu;
        usage.latency = 1u;
        readVi(viT);
        addVfRead(usage, vfS, dest);
        return usage;
    case 0x04:
        usage.pipeline = PipelineLsu;
        usage.latency = 4u;
        readVi(viS);
        writeVi(viT);
        return usage;
    case 0x05:
        usage.pipeline = PipelineLsu;
        usage.latency = 1u;
        readVi(viS);
        readVi(viT);
        return usage;
    case 0x08:
    case 0x09:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        usage.delaysNextBranchRead = true;
        readVi(viS);
        writeVi(viT);
        return usage;
    case 0x10:
    case 0x12:
    case 0x13:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        usage.readsClip = true;
        writeVi(1u);
        return usage;
    case 0x11:
        usage.pipeline = PipelineFmac;
        usage.latency = kFmacLatency;
        usage.writesClip = true;
        return usage;
    case 0x14:
    case 0x16:
    case 0x17:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        writeVi(viT);
        return usage;
    case 0x15:
        usage.pipeline = PipelineFmac;
        usage.latency = kFmacLatency;
        return usage;
    case 0x18:
    case 0x1A:
    case 0x1B:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        readVi(viS);
        writeVi(viT);
        return usage;
    case 0x1C:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        usage.readsClip = true;
        writeVi(viT);
        return usage;
    case 0x20:
        usage.pipeline = PipelineBranch;
        return usage;
    case 0x21:
        usage.pipeline = PipelineBranch;
        usage.latency = 1u;
        writeVi(viT);
        return usage;
    case 0x24:
        usage.pipeline = PipelineBranch;
        readVi(viS);
        return usage;
    case 0x25:
        usage.pipeline = PipelineBranch;
        usage.latency = 1u;
        readVi(viS);
        writeVi(viT);
        return usage;
    case 0x28:
    case 0x29:
        usage.pipeline = PipelineBranch;
        readVi(viS);
        readVi(viT);
        return usage;
    case 0x2C:
    case 0x2D:
    case 0x2E:
    case 0x2F:
        usage.pipeline = PipelineBranch;
        readVi(viS);
        return usage;
    case 0x40:
        break;
    default:
        usage.reserved = true;
        return usage;
    }

    const uint8_t direct = static_cast<uint8_t>(lower & 0x3Fu);
    if (direct == 0x30u || direct == 0x31u || direct == 0x34u || direct == 0x35u)
    {
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        usage.delaysNextBranchRead = true;
        readVi(viS);
        readVi(viT);
        writeVi(viD);
        return usage;
    }
    if (direct == 0x32u)
    {
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        usage.delaysNextBranchRead = true;
        readVi(viS);
        writeVi(viT);
        return usage;
    }
    if (direct < 0x3Cu)
    {
        usage.reserved = true;
        return usage;
    }

    const uint8_t special = static_cast<uint8_t>((lower & 3u) | ((lower >> 4) & 0x7Cu));
    switch (special)
    {
    case 0x30:
    case 0x31:
        usage.pipeline = PipelineFmac;
        usage.latency = 4u;
        addVfRead(usage, vfS, special == 0x31u ? 0xFu : dest);
        addVfWrite(usage, vfT, dest);
        break;
    case 0x34:
    case 0x36:
        usage.pipeline = PipelineLsu;
        usage.latency = 4u;
        usage.viLatency = 1u;
        usage.delaysNextBranchRead = true;
        readVi(viS);
        writeVi(viS);
        addVfWrite(usage, vfT, dest);
        break;
    case 0x35:
    case 0x37:
        usage.pipeline = PipelineLsu;
        usage.latency = 1u;
        usage.delaysNextBranchRead = true;
        readVi(viT);
        writeVi(viT);
        addVfRead(usage, vfS, dest);
        break;
    case 0x38:
        usage.pipeline = PipelineFdiv;
        usage.latency = 7u;
        addVfRead(usage, vfS, laneForComponent((lower >> 21) & 3u));
        addVfRead(usage, vfT, laneForComponent((lower >> 23) & 3u));
        break;
    case 0x39:
        usage.pipeline = PipelineFdiv;
        usage.latency = 7u;
        addVfRead(usage, vfT, laneForComponent((lower >> 23) & 3u));
        break;
    case 0x3A:
        usage.pipeline = PipelineFdiv;
        usage.latency = 13u;
        addVfRead(usage, vfS, laneForComponent((lower >> 21) & 3u));
        addVfRead(usage, vfT, laneForComponent((lower >> 23) & 3u));
        break;
    case 0x3B:
        usage.pipeline = PipelineFdiv;
        usage.waitQ = true;
        break;
    case 0x3C:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        usage.delaysNextBranchRead = true;
        addVfRead(usage, vfS, laneForComponent((lower >> 21) & 3u));
        writeVi(viT);
        break;
    case 0x3D:
        usage.pipeline = PipelineFmac;
        usage.latency = 4u;
        readVi(viS);
        addVfWrite(usage, vfT, dest);
        break;
    case 0x3E:
        usage.pipeline = PipelineLsu;
        usage.latency = 4u;
        readVi(viS);
        writeVi(viT);
        break;
    case 0x3F:
        usage.pipeline = PipelineLsu;
        usage.latency = 1u;
        readVi(viS);
        readVi(viT);
        break;
    case 0x40:
    case 0x41:
        usage.pipeline = PipelineFmac;
        usage.latency = 4u;
        addVfWrite(usage, vfT, dest);
        break;
    case 0x42:
    case 0x43:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        addVfRead(usage, vfS, laneForComponent((lower >> 21) & 3u));
        break;
    case 0x64:
        if (m_unit == Unit::VU0)
        {
            usage.reserved = true;
            break;
        }
        usage.pipeline = PipelineFmac;
        usage.latency = 4u;
        addVfWrite(usage, vfT, dest);
        break;
    case 0x68:
    case 0x69:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        writeVi(viT);
        break;
    case 0x6C:
        if (m_unit == Unit::VU0)
        {
            usage.reserved = true;
            break;
        }
        usage.pipeline = PipelineXgkick;
        usage.latency = 2u;
        readVi(viS);
        break;
    case 0x70:
    case 0x71:
    case 0x72:
    case 0x73:
    case 0x74:
    case 0x75:
    case 0x76:
    case 0x77:
    case 0x78:
    case 0x79:
    case 0x7A:
    case 0x7C:
    case 0x7D:
        if (m_unit == Unit::VU0)
        {
            usage.reserved = true;
            break;
        }
        usage.pipeline = PipelineEfu;
        switch (special)
        {
        case 0x70:
            usage.latency = 11u;
            break;
        case 0x71:
        case 0x72:
        case 0x77:
            usage.latency = 18u;
            break;
        case 0x73:
            usage.latency = 24u;
            break;
        case 0x74:
        case 0x75:
        case 0x7C:
            usage.latency = 54u;
            break;
        case 0x76:
        case 0x78:
        case 0x7A:
            usage.latency = 12u;
            break;
        case 0x79:
            usage.latency = 29u;
            break;
        case 0x7D:
            usage.latency = 44u;
            break;
        default:
            break;
        }
        if (special >= 0x70u && special <= 0x73u)
            addVfRead(usage, vfS, 0xEu);
        else if (special == 0x74u)
            addVfRead(usage, vfS, 0xCu);
        else if (special == 0x75u)
            addVfRead(usage, vfS, 0xAu);
        else if (special == 0x76u)
            addVfRead(usage, vfS, 0xFu);
        else
            addVfRead(usage, vfS, laneForComponent((lower >> 21) & 3u));
        break;
    case 0x7B:
        if (m_unit == Unit::VU0)
        {
            usage.reserved = true;
            break;
        }
        usage.pipeline = PipelineEfu;
        usage.waitP = true;
        break;
    default:
        usage.reserved = true;
        break;
    }
    return usage;
}

VU1Interpreter::DecodedInstructionPair VU1Interpreter::decodeInstructionPair(const uint8_t *vuCode, uint32_t pc) const
{
    DecodedInstructionPair decoded;
    std::memcpy(&decoded.lower, vuCode + pc, sizeof(decoded.lower));
    std::memcpy(&decoded.upper, vuCode + pc + sizeof(decoded.lower), sizeof(decoded.upper));
    decoded.iBit = (decoded.upper & 0x80000000u) != 0u;
    decoded.eBit = (decoded.upper & 0x40000000u) != 0u;
    decoded.mBit = (decoded.upper & 0x20000000u) != 0u;
    decoded.dBit = (decoded.upper & 0x10000000u) != 0u;
    decoded.tBit = (decoded.upper & 0x08000000u) != 0u;
    decoded.upperUsage = decodeUpperUsage(decoded.upper);
    {
        const uint8_t uop = static_cast<uint8_t>(decoded.upper & 0x3Fu);
        if (uop >= 0x3Cu)
        {
            const uint8_t uspec = static_cast<uint8_t>((decoded.upper & 3u) | ((decoded.upper >> 4) & 0x7Cu));
            decoded.upperIsNop = (uspec == 0x2Fu || uspec == 0x30u);
        }
    }
    if (!decoded.iBit)
    {
        decoded.lowerIsNop = (decoded.lower == 0u || decoded.lower == 0x8000033Cu);
        decoded.lowerUsage = decodeLowerUsage(decoded.lower);
    }

    const uint8_t upperWriteReg = decoded.upperUsage.vfWrite.reg;
    if (upperWriteReg != 0u && (vfReadLanes(decoded.lowerUsage, upperWriteReg) != 0u || decoded.lowerUsage.vfWrite.reg == upperWriteReg))
    {
        decoded.upperVfShadowReg = upperWriteReg;
        if (decoded.lowerUsage.vfWrite.reg == upperWriteReg)
            decoded.suppressedLowerVf = upperWriteReg;
    }
    {
        const uint8_t lowerWriteReg = decoded.lowerUsage.vfWrite.reg;
        decoded.lowerConflictsWithUpper =
            (lowerWriteReg != 0u && decoded.suppressedLowerVf != lowerWriteReg &&
             vfReadLanes(decoded.upperUsage, lowerWriteReg) != 0u);
    }
    uint8_t rmask = 0u;
    if (decoded.lowerUsage.pipeline == PipelineFdiv)
        rmask |= 0x01u;
    if (decoded.lowerUsage.pipeline == PipelineEfu)
        rmask |= 0x02u;
    if (decoded.lowerUsage.waitQ)
        rmask |= 0x04u;
    if (decoded.lowerUsage.waitP)
        rmask |= 0x08u;
    if (decoded.lowerUsage.pipeline == PipelineXgkick)
        rmask |= 0x10u;
    decoded.resourceCheckMask = rmask;
    decoded.lowerDispatch = decoded.iBit ? 1u : (decoded.lowerIsNop ? 0u : 2u);
    return decoded;
}

void VU1Interpreter::rebuildDecodedCodeCache(const uint8_t *vuCode, uint32_t codeSize,
                                             const PS2Memory *memory, uint64_t generation)
{
    const uint32_t pairCount = std::min<uint32_t>(codeSize / 8u, kMaxDecodedPairs);
    for (uint32_t i = 0; i < pairCount; ++i)
        m_decodedCodeCache[i] = decodeInstructionPair(vuCode, i * 8u);

    m_cachedVuCode = vuCode;
    m_cachedMemory = memory;
    m_cachedCodeSize = codeSize;
    m_cachedCodeGeneration = generation;
    m_decodedCodeCacheValid = true;
    bool hasMacStatus = false;
    if (vuCode != nullptr && codeSize >= 8u)
    {
        for (uint32_t off = 0u; off + 8u <= codeSize; off += 8u)
        {
            uint32_t words[2];
            std::memcpy(words, vuCode + off, sizeof(words));
            if ((words[1] & 0x80000000u) != 0u)
                continue;
            const uint8_t opHi = static_cast<uint8_t>((words[0] >> 25) & 0x7Fu);
            if (opHi == 0x14u || opHi == 0x15u || opHi == 0x16u || opHi == 0x17u ||
                opHi == 0x18u || opHi == 0x1Au || opHi == 0x1Bu)
            {
                hasMacStatus = true;
                break;
            }
        }
    }
    m_cachedCodeHasMacStatusOps = hasMacStatus;
}

namespace
{
    uint8_t traceEntryFlagOpsMask(const void *owner,
                                  const uint8_t *vuCode,
                                  uint32_t codeSize,
                                  uint32_t addrMask,
                                  uint64_t generation,
                                  uint8_t wholeBufferFlagMask,
                                  uint32_t startPc,
                                  uint16_t (*getViWrite)(const void *, uint32_t))
    {
        if (wholeBufferFlagMask == 0u)
            return 0u;
        if (vuCode == nullptr || codeSize < 8u)
            return wholeBufferFlagMask;

        const uint32_t maskedStart = startPc & addrMask & ~7u;
        const uint32_t startIdx = (maskedStart >> 3u) & 0x7FFu;
        if (maskedStart + 8u > codeSize || (maskedStart >> 3u) >= 2048u)
            return wholeBufferFlagMask;

        VuStartPcMacCache *cache = getOrInitVuFlagCache(owner, vuCode, codeSize, generation);
        if (cache->states[startIdx] != 0u)
            return static_cast<uint8_t>(cache->states[startIdx] - 1u);

        std::array<uint8_t, 2048> seen{};
        std::array<uint16_t, 2048> accUndef{};
        struct WorkItem
        {
            uint16_t idx;
            uint16_t undef;
        };
        std::array<WorkItem, 4096> queue{};
        uint32_t qHead = 0u;
        uint32_t qTail = 0u;

        struct BalTargets
        {
            uint16_t targets[64]{};
            uint8_t count = 0u;
        };
        std::array<BalTargets, 16> balTargets{};
        balTargets[0].targets[0] = 0u;
        balTargets[0].count = 1u;

        struct JrSite
        {
            uint8_t reg = 0u;
            uint16_t undef = 0u;
        };
        std::array<JrSite, 64> jrSites{};
        uint32_t jrSiteCount = 0u;

        auto pushIdx = [&](uint32_t targetOff, uint16_t inUndef) -> bool
        {
            const uint32_t off = targetOff & addrMask & ~7u;
            const uint32_t idx = off >> 3u;
            if (off + 8u > codeSize || idx >= 2048u)
                return false;
            inUndef &= 0xFFFEu;
            if (seen[idx] != 0u && (inUndef & ~accUndef[idx]) == 0u)
                return true;
            if (seen[idx] == 0u)
            {
                seen[idx] = 1u;
                accUndef[idx] = inUndef;
            }
            else
            {
                accUndef[idx] |= inUndef;
            }
            if (qTail >= queue.size())
                return false;
            queue[qTail++] = WorkItem{static_cast<uint16_t>(idx), accUndef[idx]};
            return true;
        };

        auto addBalTarget = [&](uint8_t reg, uint32_t retOff) -> bool
        {
            if (reg == 0u)
                return true;
            const uint32_t maskedRet = retOff & addrMask & ~7u;
            const uint32_t retIdx = maskedRet >> 3u;
            if (maskedRet + 8u > codeSize || retIdx >= 2048u)
                return false;
            BalTargets &bt = balTargets[reg];
            for (uint8_t i = 0u; i < bt.count; ++i)
            {
                if (bt.targets[i] == static_cast<uint16_t>(retIdx))
                    return true;
            }
            if (bt.count >= 64u)
                return false;
            bt.targets[bt.count++] = static_cast<uint16_t>(retIdx);
            for (uint32_t j = 0u; j < jrSiteCount; ++j)
            {
                if (jrSites[j].reg == reg && !pushIdx(maskedRet, jrSites[j].undef))
                    return false;
            }
            return true;
        };

        pushIdx(maskedStart, 0xFFFEu);
        uint8_t foundMask = 0u;
        const char *diagReason = nullptr;
        uint32_t diagOff = 0u;
        uint32_t diagW0 = 0u;
        uint32_t diagW1 = 0u;
        auto markOp = [&](uint8_t maskBits, const char *reason, uint32_t tOff, uint32_t w0, uint32_t w1)
        {
            foundMask |= maskBits;
            if (s_vuPerfDiagEnabled && !diagReason)
            {
                diagReason = reason;
                diagOff = tOff;
                diagW0 = w0;
                diagW1 = w1;
            }
        };
        auto markIndirect = [&](const char *reason, uint32_t tOff, uint32_t w0, uint32_t w1)
        {
            foundMask |= wholeBufferFlagMask;
            if (s_vuPerfDiagEnabled && !diagReason)
            {
                diagReason = reason;
                diagOff = tOff;
                diagW0 = w0;
                diagW1 = w1;
            }
        };
        while (qHead < qTail && foundMask != wholeBufferFlagMask)
        {
            const WorkItem item = queue[qHead++];
            uint32_t off = static_cast<uint32_t>(item.idx) << 3u;
            uint16_t undef = item.undef;
            while (off + 8u <= codeSize && foundMask != wholeBufferFlagMask)
            {
                uint32_t words[2];
                std::memcpy(words, vuCode + off, sizeof(words));
                const uint32_t lower = words[0];
                const uint32_t upper = words[1];
                if (const uint8_t m = lowerMacStatusOpMask(lower, upper))
                {
                    markOp(m, "mac_op", off, lower, upper);
                    if (foundMask == wholeBufferFlagMask)
                        break;
                }

                const uint32_t nextOff = (off + 8u) & addrMask & ~7u;
                const bool eBit = (upper & 0x40000000u) != 0u;
                const bool iBit = (upper & 0x80000000u) != 0u;

                if (eBit)
                {
                    if (nextOff + 8u <= codeSize)
                    {
                        uint32_t delayWords[2];
                        std::memcpy(delayWords, vuCode + nextOff, sizeof(delayWords));
                        if (const uint8_t m = lowerMacStatusOpMask(delayWords[0], delayWords[1]))
                            markOp(m, "ebit_mac_op", nextOff, delayWords[0], delayWords[1]);
                    }
                    break;
                }

                uint16_t afterInstrUndef = undef;
                bool isBranch = false;
                bool isIndirect = false;
                bool isCond = false;
                uint8_t branchSrcVi = 0u;
                uint32_t directTarget = 0u;

                if (!iBit)
                {
                    const uint8_t opHi = static_cast<uint8_t>((lower >> 25) & 0x7Fu);
                    if (opHi == 0x20u) // B
                    {
                        isBranch = true;
                        const int32_t imm = IMM11(lower);
                        directTarget = (off + 8u + static_cast<uint32_t>(imm * 8)) & addrMask & ~7u;
                    }
                    else if (opHi == 0x21u) // BAL
                    {
                        isBranch = true;
                        const int32_t imm = IMM11(lower);
                        directTarget = (off + 8u + static_cast<uint32_t>(imm * 8)) & addrMask & ~7u;
                        const uint8_t it = VIT(lower);
                        if (!addBalTarget(it, off + 16u))
                        {
                            markIndirect("bal_ovf", off, lower, upper);
                            break;
                        }
                        afterInstrUndef = static_cast<uint16_t>(undef & ~(1u << it));
                    }
                    else if (opHi == 0x24u || opHi == 0x25u) // JR / JALR
                    {
                        isBranch = true;
                        isIndirect = true;
                        branchSrcVi = VIS(lower);
                        if ((undef & (1u << branchSrcVi)) != 0u)
                        {
                            markIndirect("jr_undef", off, lower, upper);
                            break;
                        }
                        if (opHi == 0x25u)
                        {
                            const uint8_t it = VIT(lower);
                            if (!addBalTarget(it, off + 16u))
                            {
                                markIndirect("jalr_ovf", off, lower, upper);
                                break;
                            }
                            afterInstrUndef = static_cast<uint16_t>(undef & ~(1u << it));
                        }
                    }
                    else if (opHi == 0x28u || opHi == 0x29u || (opHi >= 0x2Cu && opHi <= 0x2Fu))
                    {
                        isBranch = true;
                        isCond = true;
                        const int32_t imm = IMM11(lower);
                        directTarget = (off + 8u + static_cast<uint32_t>(imm * 8)) & addrMask & ~7u;
                    }
                    else
                    {
                        afterInstrUndef = static_cast<uint16_t>((undef | getViWrite(owner, lower)) & 0xFFFEu);
                    }
                }

                if (isBranch)
                {
                    if (nextOff + 8u > codeSize)
                    {
                        markIndirect("branch_oob", off, lower, upper);
                        break;
                    }
                    uint32_t delayWords[2];
                    std::memcpy(delayWords, vuCode + nextOff, sizeof(delayWords));
                    if (const uint8_t m = lowerMacStatusOpMask(delayWords[0], delayWords[1]))
                    {
                        markOp(m, "delay_mac_op", nextOff, delayWords[0], delayWords[1]);
                        if (foundMask == wholeBufferFlagMask)
                            break;
                    }
                    uint16_t postDelayUndef = afterInstrUndef;
                    if ((delayWords[1] & 0x80000000u) == 0u)
                    {
                        postDelayUndef = static_cast<uint16_t>((afterInstrUndef | getViWrite(owner, delayWords[0])) & 0xFFFEu);
                    }
                    if (isIndirect)
                    {
                        const BalTargets &bt = balTargets[branchSrcVi];
                        bool merged = false;
                        for (uint32_t j = 0u; j < jrSiteCount; ++j)
                        {
                            if (jrSites[j].reg == branchSrcVi)
                            {
                                jrSites[j].undef |= postDelayUndef;
                                merged = true;
                                break;
                            }
                        }
                        if (!merged)
                        {
                            if (jrSiteCount >= jrSites.size())
                            {
                                markIndirect("jr_sites_ovf", off, lower, upper);
                                break;
                            }
                            jrSites[jrSiteCount++] = JrSite{branchSrcVi, postDelayUndef};
                        }
                        for (uint8_t k = 0u; k < bt.count; ++k)
                        {
                            if (!pushIdx(static_cast<uint32_t>(bt.targets[k]) << 3u, postDelayUndef))
                            {
                                markIndirect("jr_target_ovf", off, lower, upper);
                                break;
                            }
                        }
                    }
                    else
                    {
                        if (!pushIdx(directTarget, postDelayUndef))
                        {
                            markIndirect("branch_target_ovf", off, lower, upper);
                            break;
                        }
                        if (isCond && !pushIdx(off + 16u, postDelayUndef))
                        {
                            markIndirect("branch_fall_ovf", off, lower, upper);
                            break;
                        }
                    }
                    break;
                }

                const uint32_t nextIdx = nextOff >> 3u;
                if (nextOff + 8u > codeSize || nextIdx >= 2048u)
                {
                    markIndirect("fall_oob", off, lower, upper);
                    break;
                }
                undef = afterInstrUndef & 0xFFFEu;
                if (seen[nextIdx] != 0u && (undef & ~accUndef[nextIdx]) == 0u)
                    break;
                if (seen[nextIdx] == 0u)
                    seen[nextIdx] = 1u;
                accUndef[nextIdx] |= undef;
                undef = accUndef[nextIdx];
                off = nextOff;
            }
        }

        if (s_vuPerfDiagEnabled && foundMask != 0u && diagReason)
        {
            static uint32_t s_macTrigSeen[16]{};
            static uint32_t s_macTrigCount = 0u;
            bool already = false;
            for (uint32_t i = 0u; i < s_macTrigCount; ++i)
            {
                if (s_macTrigSeen[i] == maskedStart)
                {
                    already = true;
                    break;
                }
            }
            if (!already && s_macTrigCount < 16u)
            {
                s_macTrigSeen[s_macTrigCount++] = maskedStart;
                std::fprintf(stderr,
                             "[GT3-VU-MAC-TRIG] start=0x%x reason=%s mask=%u whole=%u at=0x%x lower=0x%08x upper=0x%08x\n",
                             maskedStart, diagReason, foundMask, wholeBufferFlagMask, diagOff, diagW0, diagW1);
            }
        }
        cache->states[startIdx] = static_cast<uint8_t>(foundMask + 1u);
        return foundMask;
    }
}

bool VU1Interpreter::traceEntryHasMacStatusOps(const uint8_t *vuCode,
                                               uint32_t codeSize,
                                               uint32_t addrMask,
                                               uint64_t generation,
                                               bool wholeBufferHasMacOps,
                                               uint32_t startPc) const
{
    if (!wholeBufferHasMacOps)
        return false;
    const uint8_t wholeMask = scanVuCodeFlagOps(vuCode, codeSize);
    auto getViWrite = +[](const void *self, uint32_t lower) -> uint16_t
    {
        return static_cast<const VU1Interpreter *>(self)->decodeLowerUsage(lower).viWrite;
    };
    return traceEntryFlagOpsMask(this, vuCode, codeSize, addrMask, generation, wholeMask, startPc, getViWrite) != 0u;
}

VU1Interpreter::DecodedInstructionPair VU1Interpreter::getDecodedInstructionPairForPc(
    const uint8_t *vuCode, uint32_t codeSize, PS2Memory *memory, uint32_t pc)
{
    if ((pc & 7u) != 0u)
        return decodeInstructionPair(vuCode, pc);

    const bool trackedVu1Code = memory != nullptr &&
                                ((m_unit == Unit::VU1 && vuCode == memory->getVU1Code()) ||
                                 (m_unit == Unit::VU0 && vuCode == memory->getVU0Code()));
    if (!trackedVu1Code)
        return decodeInstructionPair(vuCode, pc);

    const uint64_t generation = m_unit == Unit::VU1 ? memory->getVU1CodeGeneration() : memory->getVU0CodeGeneration();
    if (!m_decodedCodeCacheValid ||
        m_cachedVuCode != vuCode ||
        m_cachedMemory != memory ||
        m_cachedCodeSize != codeSize ||
        m_cachedCodeGeneration != generation)
    {
        rebuildDecodedCodeCache(vuCode, codeSize, memory, generation);
    }
    const uint32_t pairIndex = pc / 8u;
    if (pairIndex >= kMaxDecodedPairs)
        return decodeInstructionPair(vuCode, pc);
    return m_decodedCodeCache[pairIndex];
}

void VU1Interpreter::reportReservedInstruction(bool upper, uint32_t instruction)
{
    RUNTIME_ERROR(
        "[VU" << (m_unit == Unit::VU1 ? "1" : "0")
              << " reserved " << (upper ? "upper" : "lower")
              << "] cycle=" << m_cycle
              << " pc=0x" << std::hex << m_state.pc
              << " instruction=0x" << instruction
              << std::dec << '\n');
    m_stopRequested = true;
}

void VU1Interpreter::execute(uint8_t *vuCode, uint32_t codeSize,
                             uint8_t *vuData, uint32_t dataSize,
                             GS &gs, PS2Memory *memory,
                             uint32_t startPC, uint32_t top, uint32_t itop,
                             uint32_t maxCycles)
{
    resetScheduler();
    m_state.pc = startPC & microAddressMask();
    if (m_unit == Unit::VU1)
    {
        s_vu1DiagLastStartPc = m_state.pc;
        ++s_vu1DiagPcSeen[(m_state.pc >> 3u) & 0x7FFu];
    }
    m_state.ebit = false;
    m_state.haltAfterDelaySlot = false;
    m_state.stoppedByD = false;
    m_state.stoppedByT = false;
    m_state.top = top;
    m_state.itop = itop;
    m_state.branchPending = false;
    m_state.branchTarget = 0;
    m_state.branchDelay = 0;
    m_state.vf[0][0] = 0.0f;
    m_state.vf[0][1] = 0.0f;
    m_state.vf[0][2] = 0.0f;
    m_state.vf[0][3] = 1.0f;
    run(vuCode, codeSize, vuData, dataSize, gs, memory, maxCycles);
}

void VU1Interpreter::resume(uint8_t *vuCode, uint32_t codeSize,
                            uint8_t *vuData, uint32_t dataSize,
                            GS &gs, PS2Memory *memory,
                            uint32_t top, uint32_t itop, uint32_t maxCycles)
{
    m_state.top = top;
    m_state.itop = itop;
    m_state.stoppedByD = false;
    m_state.stoppedByT = false;
    run(vuCode, codeSize, vuData, dataSize, gs, memory, maxCycles);
}

#include "ps2_vu1_upper_body.inl"
#include "ps2_vu1_lower_body.inl"

void VU1Interpreter::execUpper(uint32_t instr)
{
    execUpperImpl(instr, nullptr, nullptr);
}

void VU1Interpreter::execLower(uint32_t instr, uint8_t *vuData, uint32_t dataSize, GS &gs, PS2Memory *memory, uint32_t upperInstr)
{
    execLowerImpl(instr, vuData, dataSize, gs, memory, upperInstr, nullptr);
}

void VU1Interpreter::run(uint8_t *vuCode, uint32_t codeSize,
                         uint8_t *vuData, uint32_t dataSize,
                         GS &gs, PS2Memory *memory, uint32_t maxCycles)
{

    static const bool perfDiag = (std::getenv("GT3_VU_PERF_DIAG") != nullptr);
    const auto perfStart = perfDiag ? std::chrono::steady_clock::now()
                                    : std::chrono::steady_clock::time_point{};
    const uint64_t perfStartSubmitNanos = perfDiag ? t_vu1ActiveSubmitNanos : 0u;
    const uint32_t perfStartPc = m_state.pc;
    const uint64_t perfStartCycle = m_cycle;
    m_activeVuData = vuData;
    m_activeVuDataSize = dataSize;
    m_activeGs = &gs;
    m_activeMemory = memory;


#if VU1_HAS_SSE2
    const uint32_t prevMxcsr = _mm_getcsr();
    const uint32_t vuMxcsr = (prevMxcsr & ~0x6000u) | 0xE040u;
    if (vuMxcsr != prevMxcsr)
        _mm_setcsr(vuMxcsr);
#else
    const int previousRoundingMode = std::fegetround();
    const bool useVuRounding = std::fesetround(FE_TOWARDZERO) == 0;
#endif
    const uint64_t budgetEnd = m_cycle + maxCycles;
    bool programEnded = false;
    const bool trackedCode = memory != nullptr &&
                             ((m_unit == Unit::VU1 && vuCode == memory->getVU1Code()) ||
                              (m_unit == Unit::VU0 && vuCode == memory->getVU0Code()));
    uint64_t codeGen = 0u;
    if (trackedCode)
    {
        codeGen = m_unit == Unit::VU1 ? memory->getVU1CodeGeneration() : memory->getVU0CodeGeneration();
        if (!m_decodedCodeCacheValid ||
            m_cachedVuCode != vuCode ||
            m_cachedMemory != memory ||
            m_cachedCodeSize != codeSize ||
            codeGen == UINT64_MAX)
        {
            m_decodedPairGen.fill(codeGen == UINT64_MAX ? 0u : UINT64_MAX);
            m_cachedVuCode = vuCode;
            m_cachedMemory = memory;
            m_cachedCodeSize = codeSize;
            m_cachedCodeGeneration = codeGen;
            m_decodedCodeCacheValid = true;
            if (codeGen == UINT64_MAX)
                ps2_vu1_jit::invalidateOwner(this);
        }
        else if (m_cachedCodeGeneration != codeGen)
        {
            m_cachedCodeGeneration = codeGen;
        }
    }
    else
    {
        m_decodedCodeCacheValid = false;
        m_cachedVuCode = nullptr;
        m_cachedMemory = nullptr;
        m_cachedCodeSize = 0u;
        m_cachedCodeGeneration = UINT64_MAX;
        m_cachedCodeHasMacStatusOps = false;
    }

    const bool fastRunAllowed =
        (m_unit == Unit::VU1 && !m_state.dBitEnabled && !m_state.tBitEnabled &&
         maxCycles >= 4096u && m_vfActiveMask == 0u && m_accActiveMask == 0u);
    m_directVfWriteActive = fastRunAllowed;
    bool deferFlags = false;
    bool entryHasStatusOps = true;
    if (fastRunAllowed && m_flagActiveMask == 0u)
    {
        if (trackedCode)
        {
            const uint8_t wholeMask =
                (codeGen == UINT64_MAX)
                    ? scanVuCodeFlagOps(vuCode, codeSize)
                    : getOrInitVuFlagCache(this, vuCode, codeSize, codeGen)->wholeFlagMask;
            m_cachedCodeHasMacStatusOps = (wholeMask != 0u);
            if (wholeMask == 0u)
            {
                deferFlags = true;
                entryHasStatusOps = false;
            }
            else if (codeGen != UINT64_MAX)
            {
                auto getViWrite = +[](const void *self, uint32_t lower) -> uint16_t
                {
                    return static_cast<const VU1Interpreter *>(self)->decodeLowerUsage(lower).viWrite;
                };
                const uint8_t entryMask = traceEntryFlagOpsMask(
                    this, vuCode, codeSize, microAddressMask(), codeGen, wholeMask, m_state.pc, getViWrite);
                deferFlags = (entryMask == 0u);
                entryHasStatusOps = ((entryMask & 1u) != 0u);
            }
            else
            {
                deferFlags = false;
                entryHasStatusOps = ((wholeMask & 1u) != 0u);
            }
        }
        else
        {
            const uint8_t wholeMask = scanVuCodeFlagOps(vuCode, codeSize);
            deferFlags = (wholeMask == 0u);
            entryHasStatusOps = ((wholeMask & 1u) != 0u);
        }
    }
    const bool jitHasStatusOps = entryHasStatusOps || m_flagPipelineHasStatusOps;
    m_deferredFlagsActive = deferFlags;
    m_hasDeferredFlags = false;
    m_deferredStickyStatus = 0u;
    static const char *const vuTracePath = std::getenv("GT3_TEST_VU_TRACE");
    m_directStoreActive = fastRunAllowed && (vuTracePath == nullptr);
    const bool lazyFmacAllowed = fastRunAllowed && !deferFlags && (vuTracePath == nullptr);
    m_lazyFmacActive = lazyFmacAllowed && !m_flagPipelineHasStatusOps;

    m_state.vf[0][0] = 0.0f;
    m_state.vf[0][1] = 0.0f;
    m_state.vf[0][2] = 0.0f;
    m_state.vf[0][3] = 1.0f;
    m_state.vi[0] = 0;
    uint32_t recentCount = 0u;
#if defined(_WIN64) && (defined(__x86_64__) || defined(_M_X64)) && (defined(__SSE4_1__) || defined(__AVX__))
    const uint32_t jitIdx = (m_unit == Unit::VU1 ? 1u : 0u);
    if (m_cycle < budgetEnd && !m_stopRequested &&
        m_directVfWriteActive && m_directStoreActive && vuTracePath == nullptr &&
        !m_state.ebit && !m_state.haltAfterDelaySlot && !m_state.branchPending &&
        !m_viBranchBackupValid && !m_xgkick.active &&
        m_vfActiveMask == 0u && m_accActiveMask == 0u && m_storeActiveMask == 0u)
    {
        const auto relOff = [this](const void *ptr) noexcept -> int32_t
        {
            return static_cast<int32_t>(
                reinterpret_cast<const uint8_t *>(ptr) - reinterpret_cast<const uint8_t *>(this));
        };
        const auto stateOff = [this](const void *ptr) noexcept -> int32_t
        {
            return static_cast<int32_t>(
                reinterpret_cast<const uint8_t *>(ptr) - reinterpret_cast<const uint8_t *>(&m_state));
        };
        static const ps2_vu1_jit::Vu1InterpreterLayout jitLayout = [&]()
        {
            ps2_vu1_jit::Vu1InterpreterLayout L{};
            L.stateOff = relOff(&m_state);
            L.activeVuDataOff = relOff(&m_activeVuData);
            L.activeVuDataSizeOff = relOff(&m_activeVuDataSize);
            L.cycleOff = relOff(&m_cycle);
            L.nextCommitCycleOff = relOff(&m_nextCommitCycle);
            L.maxReadyBusyCycleOff = relOff(&m_maxReadyBusyCycle);
            L.nextWriteSequenceOff = relOff(&m_nextWriteSequence);
            L.efuResourceReadyOff = relOff(&m_efuResourceReady);
            L.vfActiveMaskOff = relOff(&m_vfActiveMask);
            L.flagActiveMaskOff = relOff(&m_flagActiveMask);
            L.efuActiveMaskOff = relOff(&m_efuActiveMask);
            L.storeActiveMaskOff = relOff(&m_storeActiveMask);
            L.viActiveMaskOff = relOff(&m_viActiveMask);
            L.accActiveMaskOff = relOff(&m_accActiveMask);
            L.flagPipelineHasStatusOpsOff = relOff(&m_flagPipelineHasStatusOps);
            L.stopRequestedOff = relOff(&m_stopRequested);

            L.deferredFlagsActiveOff = relOff(&m_deferredFlagsActive);
            L.hasDeferredFlagsOff = relOff(&m_hasDeferredFlags);
            L.deferredLastMacOff = relOff(&m_deferredLastMac);
            L.deferredLastStatusOff = relOff(&m_deferredLastStatus);
            L.deferredStickyStatusOff = relOff(&m_deferredStickyStatus);

            L.lazyFmacActiveOff = relOff(&m_lazyFmacActive);
            L.lazyLatestReadyValidOff = relOff(&m_lazyLatestReadyValid);
            L.lazyFmacRingOff = relOff(&m_lazyFmacRing);
            L.lazyFmacHeadOff = relOff(&m_lazyFmacHead);
            L.lazyLatestReadyMacOff = relOff(&m_lazyLatestReadyMac);
            L.lazyLatestReadyStatusOff = relOff(&m_lazyLatestReadyStatus);
            L.lazyStickyAccumOff = relOff(&m_lazyStickyAccum);

            L.lazyEntryStride = static_cast<int32_t>(sizeof(LazyFmacEntry));
            const int32_t ringBase = relOff(&m_lazyFmacRing[0]);
            L.lazyReadyCycleOff = relOff(&m_lazyFmacRing[0].readyCycle) - ringBase;
            L.lazyIssueCycleOff = relOff(&m_lazyFmacRing[0].issueCycle) - ringBase;
            L.lazyMacOff = relOff(&m_lazyFmacRing[0].mac) - ringBase;
            L.lazyStatusOff = relOff(&m_lazyFmacRing[0].status) - ringBase;
            L.lazyStickyOff = relOff(&m_lazyFmacRing[0].sticky) - ringBase;
            L.lazyValidOff = relOff(&m_lazyFmacRing[0].valid) - ringBase;

            L.fdivValidOff = relOff(&m_fdiv.valid);
            L.fdivReadyCycleOff = relOff(&m_fdiv.readyCycle);
            L.efu0ValidOff = relOff(&m_efu[0].valid);
            L.efu0ReadyCycleOff = relOff(&m_efu[0].readyCycle);
            L.efu0ValueOff = relOff(&m_efu[0].value);
            L.efu1ValidOff = relOff(&m_efu[1].valid);
            L.efu1ReadyCycleOff = relOff(&m_efu[1].readyCycle);
            L.efu1ValueOff = relOff(&m_efu[1].value);

            L.xgkickActiveOff = relOff(&m_xgkick.active);
            L.vfReadyOff = relOff(&m_vfReady);
            L.vfAnyReadyOff = relOff(&m_vfAnyReady);
            L.viReadyOff = relOff(&m_viReady);
            L.accReadyOff = relOff(&m_accReady);
            L.accAnyReadyOff = relOff(&m_accAnyReady);
            L.viLatestWriteOff = relOff(&m_viLatestWrite);

            L.viBranchBackupValueOff = relOff(&m_viBranchBackupValue);
            L.viBranchBackupRegOff = relOff(&m_viBranchBackupReg);
            L.viBranchBackupValidOff = relOff(&m_viBranchBackupValid);

            L.stateVfOff = stateOff(&m_state.vf);
            L.stateViOff = stateOff(&m_state.vi);
            L.stateAccOff = stateOff(&m_state.acc);
            L.stateQOff = stateOff(&m_state.q);
            L.stateIOff = stateOff(&m_state.i);
            L.statePcOff = stateOff(&m_state.pc);
            L.stateCyclesOff = stateOff(&m_state.cycles);
            L.stateEbitOff = stateOff(&m_state.ebit);
            L.stateTopOff = stateOff(&m_state.top);
            L.stateItopOff = stateOff(&m_state.itop);
            L.stateBranchPendingOff = stateOff(&m_state.branchPending);
            L.stateBranchTargetOff = stateOff(&m_state.branchTarget);
            L.stateBranchDelayOff = stateOff(&m_state.branchDelay);

            L.stateClipOff = stateOff(&m_state.clip);
            L.stateMacOff = stateOff(&m_state.mac);
            L.statePOff = stateOff(&m_state.p);
            L.stateStatusOff = stateOff(&m_state.status);
            L.workingClipOff = relOff(&m_workingClip);
            L.flagPipelineOff = relOff(&m_flagPipeline[0]);
            L.flagEntryStride = static_cast<int32_t>(sizeof(FlagPipelineEntry));
            const int32_t flagBase = L.flagPipelineOff;
            L.flagReadyCycleOff = relOff(&m_flagPipeline[0].readyCycle) - flagBase;
            L.flagIssueCycleOff = relOff(&m_flagPipeline[0].issueCycle) - flagBase;
            L.flagMacOff = relOff(&m_flagPipeline[0].mac) - flagBase;
            L.flagStatusOff = relOff(&m_flagPipeline[0].status) - flagBase;
            L.flagExtraStickyOff = relOff(&m_flagPipeline[0].extraSticky) - flagBase;
            L.flagClipOff = relOff(&m_flagPipeline[0].clip) - flagBase;
            L.flagValidOff = relOff(&m_flagPipeline[0].valid) - flagBase;
            L.flagWritesMacOff = relOff(&m_flagPipeline[0].writesMac) - flagBase;
            L.flagWritesStatusOff = relOff(&m_flagPipeline[0].writesStatus) - flagBase;
            L.flagWritesStickyOff = relOff(&m_flagPipeline[0].writesSticky) - flagBase;
            L.flagWritesClipOff = relOff(&m_flagPipeline[0].writesClip) - flagBase;

            L.fdivValueOff = relOff(&m_fdiv.value);
            L.fdivStatusDiOff = relOff(&m_fdiv.statusDi);

            L.viPipelineOff = relOff(&m_viWritePipeline[0]);
            L.viEntryStride = static_cast<int32_t>(sizeof(PendingViWrite));
            const int32_t viBase = L.viPipelineOff;
            L.viEntryReadyCycleOff = relOff(&m_viWritePipeline[0].readyCycle) - viBase;
            L.viEntrySeqOff = relOff(&m_viWritePipeline[0].sequence) - viBase;
            L.viEntryValueOff = relOff(&m_viWritePipeline[0].value) - viBase;
            L.viEntryRegOff = relOff(&m_viWritePipeline[0].reg) - viBase;
            L.viEntryValidOff = relOff(&m_viWritePipeline[0].valid) - viBase;

            L.initialized = true;
            return L;
        }();

        static const ps2_vu1_jit::Vu1JitContext kJitProto = []()
        {
            ps2_vu1_jit::Vu1JitContext proto{};
            ps2_vu1_jit::initContextConstants(proto);
            proto.trampTopCommit = +[](void *s, uint32_t lazyAllowedArg)
            {
                auto *self = static_cast<VU1Interpreter *>(s);
                if (s_vuPerfDiagEnabled)
                    ++s_jitPerf[self->m_unit == Unit::VU1 ? 1u : 0u].trTop;
                self->commitReadyPipelines();
                if (lazyAllowedArg != 0u && !self->m_flagPipelineHasStatusOps)
                    self->m_lazyFmacActive = true;
            };
            proto.trampAdvanceTo = +[](void *s, uint64_t targetCycle)
            {
                auto *self = static_cast<VU1Interpreter *>(s);
                if (s_vuPerfDiagEnabled)
                    ++s_jitPerf[self->m_unit == Unit::VU1 ? 1u : 0u].trAdv;
                // In tryRunJit, XGKICK is always advanced lazily (s_activeLazyJitOwner == self).
                while (self->m_cycle < targetCycle)
                {
                    const uint64_t nextStop = std::min(targetCycle, self->m_nextCommitCycle);
                    self->m_cycle = (nextStop > self->m_cycle) ? nextStop : (self->m_cycle + 1u);
                    self->m_state.cycles = self->m_cycle;
                    if (self->m_cycle >= self->m_nextCommitCycle)
                        self->commitReadyPipelines();
                }
            };
            proto.trampPostAdvance = +[](void *s)
            {
                auto *self = static_cast<VU1Interpreter *>(s);
                if (s_vuPerfDiagEnabled)
                {
                    auto &jp = s_jitPerf[self->m_unit == Unit::VU1 ? 1u : 0u];
                    ++jp.trPost;
                    if (self->m_flagActiveMask) jp.trPostSlowMask |= 1u;
                    if (self->m_storeActiveMask) jp.trPostSlowMask |= 2u;
                    if (self->m_accActiveMask) jp.trPostSlowMask |= 4u;
                    if (self->m_vfActiveMask) jp.trPostSlowMask |= 8u;
                    if (self->m_lazyFmacActive) jp.trPostSlowMask |= 16u;
                }
                if (self->m_cycle >= self->m_nextCommitCycle)
                    self->commitReadyPipelines();
            };
            proto.trampSyncXgkick = +[](void *s, uint64_t targetCycle)
            {
                auto *self = static_cast<VU1Interpreter *>(s);
                if (s_vuPerfDiagEnabled)
                    ++s_jitPerf[self->m_unit == Unit::VU1 ? 1u : 0u].trSyncXgk;
                if (targetCycle > self->m_cycle)
                {
                    self->m_cycle = targetCycle;
                    self->m_state.cycles = targetCycle;
                }
                syncLazyXgkickWith(self, self->m_xgkick.active, targetCycle,
                                   [&](uint32_t d) { self->progressXgkickCycles(d); });
            };
            proto.trampWaitXgkickDone = +[](void *s, uint64_t curCycle, uint64_t budgetEnd)
            {
                auto *self = static_cast<VU1Interpreter *>(s);
                if (s_vuPerfDiagEnabled)
                    ++s_jitPerf[self->m_unit == Unit::VU1 ? 1u : 0u].trWaitXgk;
                if (curCycle > self->m_cycle)
                {
                    self->m_cycle = curCycle;
                    self->m_state.cycles = curCycle;
                }
                syncLazyXgkickWith(self, self->m_xgkick.active, self->m_cycle,
                                   [&](uint32_t d) { self->progressXgkickCycles(d); });
                while (self->m_xgkick.active && self->m_cycle < budgetEnd)
                {
                    uint32_t qwordsLeft = 1u;
                    if (self->m_xgkick.currentTagEnd > self->m_xgkick.copiedBytes)
                        qwordsLeft = (self->m_xgkick.currentTagEnd - self->m_xgkick.copiedBytes + 15u) >> 4u;
                    const uint32_t needed = (qwordsLeft * 2u > self->m_xgkick.cycleCredit)
                                              ? (qwordsLeft * 2u - self->m_xgkick.cycleCredit)
                                              : 2u;
                    uint64_t nextCycle = self->m_cycle + needed;
                    if (self->m_nextCommitCycle > self->m_cycle && nextCycle > self->m_nextCommitCycle)
                        nextCycle = self->m_nextCommitCycle;
                    if (nextCycle > budgetEnd)
                        nextCycle = budgetEnd;
                    const uint64_t delta = (nextCycle > self->m_cycle) ? (nextCycle - self->m_cycle) : 1u;
                    self->m_cycle += delta;
                    self->m_state.cycles = self->m_cycle;
                    if (self->m_cycle >= self->m_nextCommitCycle)
                        self->commitReadyPipelines();
                    syncLazyXgkickWith(self, self->m_xgkick.active, self->m_cycle,
                                       [&](uint32_t d) { self->progressXgkickCycles(d); });
                }
            };
            proto.trampFlushLazyClip = +[](void *s, void *ctxPtr)
            {
                auto *self = static_cast<VU1Interpreter *>(s);
                auto *ctx = static_cast<ps2_vu1_jit::Vu1JitContext *>(ctxPtr);
                if (!ctx || ctx->lazyClipActive == 0u)
                    return;
                bool pushedPending = false;
                const uint32_t head = ctx->lazyClipHead;
                for (uint32_t i = 0u; i < 4u; ++i)
                {
                    auto &slot = ctx->lazyClipRing[(head + i) & 3u];
                    if (slot.valid == 0u)
                        continue;
                    slot.valid = 0u;
                    if (slot.readyCycle <= self->m_cycle)
                    {
                        self->m_state.clip = slot.clip;
                        continue;
                    }
                    const uint32_t freeBits = static_cast<uint32_t>(~self->m_flagActiveMask) & 0xFFu;
                    if (freeBits == 0u)
                    {
                        self->m_state.clip = slot.clip;
                        continue;
                    }
                    const uint32_t idx = static_cast<uint32_t>(std::countr_zero(freeBits));
                    self->m_flagActiveMask = static_cast<uint8_t>(self->m_flagActiveMask | (1u << idx));
                    FlagPipelineEntry &entry = self->m_flagPipeline[idx];
                    entry = {};
                    entry.valid = true;
                    entry.issueCycle = (slot.readyCycle >= 4u) ? (slot.readyCycle - 4u) : 0u;
                    entry.readyCycle = slot.readyCycle;
                    entry.clip = slot.clip;
                    entry.writesClip = true;
                    if (slot.readyCycle < self->m_nextCommitCycle)
                        self->m_nextCommitCycle = slot.readyCycle;
                    pushedPending = true;
                }
                if (pushedPending)
                    ctx->lazyClipActive = 0u;
            };
            proto.trampQueueFmacFlags = +[](void *s, uint32_t mac, uint32_t status, uint32_t extraSticky)
            {
                auto *self = static_cast<VU1Interpreter *>(s);
                if (s_vuPerfDiagEnabled)
                    ++s_jitPerf[self->m_unit == Unit::VU1 ? 1u : 0u].trQFlg;
                self->queueFmacFlagsFast(mac, status, extraSticky);
            };
            proto.trampExecUpperSlow = +[](void *s, uint32_t upper, float *vfDst, float *accDst)
            {
                auto *self = static_cast<VU1Interpreter *>(s);
                if (s_vuPerfDiagEnabled)
                {
                    auto &jd = s_jitPerf[self->m_unit == Unit::VU1 ? 1u : 0u];
                    ++jd.trUpSlow;
                    ++jd.upSlowHist[diagUpperIdx(upper)];
                    static uint32_t s_upSlowSamples = 0u;
                    if (s_upSlowSamples < 12u)
                    {
                        const uint32_t sample = s_upSlowSamples++;
                        const uint32_t op = upper & 0x3Fu;
                        const uint32_t dest = (upper >> 21u) & 0xFu;
                        const uint32_t fs = (upper >> 11u) & 0x1Fu;
                        const uint32_t ft = (upper >> 16u) & 0x1Fu;
                        uint32_t fsBits[4]{}, ftBits[4]{}, accBits[4]{}, outBits[4]{};
                        std::memcpy(fsBits, self->m_state.vf[fs], 16u);
                        std::memcpy(ftBits, self->m_state.vf[ft], 16u);
                        std::memcpy(accBits, self->m_state.acc, 16u);
                        self->execUpperImpl(upper, vfDst, accDst);
                        const float *dst = vfDst ? vfDst : accDst;
                        if (dst)
                            std::memcpy(outBits, dst, 16u);
                        std::fprintf(stderr,
                                     "[GT3-VU-UPSLOW-SAMPLE] #%u vu=%u upper=0x%08x op=0x%02x dest=0x%x fs=%u ft=%u "
                                     "vfs=%08x.%08x.%08x.%08x vft=%08x.%08x.%08x.%08x "
                                     "acc=%08x.%08x.%08x.%08x out=%08x.%08x.%08x.%08x\n",
                                     sample, self->m_unit == Unit::VU1 ? 1u : 0u, upper, op, dest, fs, ft,
                                     fsBits[0], fsBits[1], fsBits[2], fsBits[3],
                                     ftBits[0], ftBits[1], ftBits[2], ftBits[3],
                                     accBits[0], accBits[1], accBits[2], accBits[3],
                                     outBits[0], outBits[1], outBits[2], outBits[3]);
                        return;
                    }
                }
                self->execUpperImpl(upper, vfDst, accDst);
            };
            proto.trampExecLowerSlow = +[](void *s, uint32_t lower, uint32_t upper, float *vfDst)
            {
                auto *self = static_cast<VU1Interpreter *>(s);
                if (s_vuPerfDiagEnabled)
                {
                    auto &jd = s_jitPerf[self->m_unit == Unit::VU1 ? 1u : 0u];
                    ++jd.trLoSlow;
                    ++jd.loSlowHist[diagLowerIdx(lower)];
                }
                self->execLowerImpl(lower, self->m_activeVuData, self->m_activeVuDataSize,
                                    *self->m_activeGs, self->m_activeMemory, upper, vfDst);
            };
            proto.trampStartXgkick = +[](void *s, uint32_t qwordAddress)
            {
                static_cast<VU1Interpreter *>(s)->startXgkick(qwordAddress);
            };
            proto.trampQueueViWrite = +[](void *s, uint8_t reg, int32_t value, uint32_t latency)
            {
                auto *self = static_cast<VU1Interpreter *>(s);
                if (s_vuPerfDiagEnabled)
                {
                    auto &jd = s_jitPerf[self->m_unit == Unit::VU1 ? 1u : 0u];
                    ++jd.trQVi;
                    if (latency > 1u)
                        ++jd.trQViGt1;
                    else
                        ++jd.trQViMask;
                }
                self->queueViWrite(reg, value, latency);
            };
            proto.decodePairFn = +[](void *s, const uint8_t *code, uint32_t pc, ps2_vu1_jit::RawDecodedInfo *out) -> bool
            {
                auto *self = static_cast<VU1Interpreter *>(s);
                if (s_vuPerfDiagEnabled)
                    ++s_jitPerf[self->m_unit == Unit::VU1 ? 1u : 0u].trDecode;
                const DecodedInstructionPair d = self->decodeInstructionPair(code, pc);
                out->lower = d.lower;
                out->upper = d.upper;
                out->iBit = d.iBit;
                out->eBit = d.eBit;
                out->dBit = d.dBit;
                out->tBit = d.tBit;
                out->upperIsNop = d.upperIsNop;
                out->lowerIsNop = d.lowerIsNop;
                out->upperReserved = d.upperUsage.reserved;
                out->lowerReserved = d.lowerUsage.reserved;
                out->upperVfWriteReg = d.upperUsage.vfWrite.reg;
                out->upperVfWriteLanes = d.upperUsage.vfWrite.lanes;
                out->upperVfLatency = d.upperUsage.vfLatency ? d.upperUsage.vfLatency : d.upperUsage.latency;
                out->upperAccRead = d.upperUsage.accRead;
                out->upperAccWrite = d.upperUsage.accWrite;
                out->upperVfReadReg[0] = d.upperUsage.vfRead[0].reg;
                out->upperVfReadReg[1] = d.upperUsage.vfRead[1].reg;
                out->upperVfReadLanes[0] = d.upperUsage.vfRead[0].lanes;
                out->upperVfReadLanes[1] = d.upperUsage.vfRead[1].lanes;
                out->upperVfReadCount = d.upperUsage.vfReadCount;
                out->lowerVfWriteReg = d.lowerUsage.vfWrite.reg;
                out->lowerVfWriteLanes = d.lowerUsage.vfWrite.lanes;
                out->lowerVfLatency = d.lowerUsage.vfLatency ? d.lowerUsage.vfLatency : d.lowerUsage.latency;
                out->lowerVfReadReg[0] = d.lowerUsage.vfRead[0].reg;
                out->lowerVfReadReg[1] = d.lowerUsage.vfRead[1].reg;
                out->lowerVfReadLanes[0] = d.lowerUsage.vfRead[0].lanes;
                out->lowerVfReadLanes[1] = d.lowerUsage.vfRead[1].lanes;
                out->lowerVfReadCount = d.lowerUsage.vfReadCount;
                out->lowerViRead = d.lowerUsage.viRead;
                out->lowerViWrite = d.lowerUsage.viWrite;
                out->lowerViLatency = d.lowerUsage.viLatency ? d.lowerUsage.viLatency : d.lowerUsage.latency;
                out->delaysNextBranchRead = d.lowerUsage.delaysNextBranchRead;
                out->isBranch = ps2_vu1_jit::isBranchLowerOp(d.lower, d.iBit, d.lowerIsNop);
                out->upperVfShadowReg = d.upperVfShadowReg;
                out->suppressedLowerVf = d.suppressedLowerVf;
                out->lowerConflictsWithUpper = d.lowerConflictsWithUpper;
                out->resourceCheckMask = d.resourceCheckMask;
                return true;
            };
            return proto;
        }();

        const VU1Interpreter *prevLazyOwner = s_activeLazyJitOwner;
        ps2_vu1_jit::Vu1JitContext *prevLazyCtx = s_activeLazyJitCtx;
        static thread_local ps2_vu1_jit::Vu1JitContext t_rootJitCtx = kJitProto;
        ps2_vu1_jit::Vu1JitContext nestedJitCtx;
        ps2_vu1_jit::Vu1JitContext &jitCtx =
            (prevLazyOwner == nullptr) ? t_rootJitCtx : (nestedJitCtx = kJitProto);
        jitCtx.self = this;
        jitCtx.state = &m_state;
        jitCtx.vuData = vuData;
        jitCtx.microMask = microAddressMask();
        jitCtx.budgetEnd = budgetEnd;
        jitCtx.xgkickSyncedCycle = m_cycle;
        jitCtx.xgkickRangeStart = 0u;
        jitCtx.xgkickRangeLen = 0xFFFFFFFFu;
        jitCtx.trPostDiagPtr = s_vuPerfDiagEnabled ? &s_jitPerf[m_unit == Unit::VU1 ? 1u : 0u].trPostLeaf : nullptr;
        bool hasPendingClipWrite = false;
        for (uint8_t active = m_flagActiveMask; active != 0u;)
        {
            const uint32_t bit = static_cast<uint32_t>(std::countr_zero(active));
            active &= static_cast<uint8_t>(active - 1u);
            if (m_flagPipeline[bit].writesClip)
            {
                hasPendingClipWrite = true;
                break;
            }
        }
        jitCtx.lazyClipActive = (vuTracePath == nullptr && !hasPendingClipWrite) ? 1u : 0u;

        s_activeLazyJitOwner = this;
        s_activeLazyJitCtx = &jitCtx;

        uint64_t jitPairs = 0u;
        bool jitProgramEnded = false;
        const bool jitRan = ps2_vu1_jit::tryRunJit(
            jitCtx, this, vuCode, codeSize, dataSize, codeGen,
            trackedCode, deferFlags, lazyFmacAllowed, jitHasStatusOps, m_state.pc,
            jitLayout, jitPairs, jitProgramEnded);
        syncLazyXgkickWith(this, m_xgkick.active, m_cycle,
                           [&](uint32_t d) { progressXgkickCycles(d); });
        s_activeLazyJitOwner = prevLazyOwner;
        s_activeLazyJitCtx = prevLazyCtx;

        if (jitRan)
        {
            recentCount += static_cast<uint32_t>(jitPairs);
            if (jitProgramEnded)
                programEnded = true;
            ++s_jitPerf[jitIdx].ok;
            s_jitPerf[jitIdx].pairs += jitPairs;
            if (jitCtx.stopReason == 0u) ++s_jitPerf[jitIdx].stop0;
            else if (jitCtx.stopReason == 1u) ++s_jitPerf[jitIdx].stop1;
            else ++s_jitPerf[jitIdx].stop2;
        }
        else
        {
            ++s_jitPerf[jitIdx].tryFalse;
        }
    }
    else
    {
        ++s_jitPerf[jitIdx].skip;
        uint32_t m = 0u;
        if (!m_directVfWriteActive) m |= 1u;
        if (!m_directStoreActive) m |= 2u;
        if (m_state.ebit) m |= 4u;
        if (m_state.haltAfterDelaySlot) m |= 8u;
        if (m_state.branchPending) m |= 16u;
        if (m_viBranchBackupValid) m |= 32u;
        if (m_xgkick.active) m |= 64u;
        if (m_vfActiveMask != 0u) m |= 128u;
        if (m_accActiveMask != 0u) m |= 256u;
        if (m_storeActiveMask != 0u) m |= 512u;
        s_jitPerf[jitIdx].skipMask |= m;
    }
#endif
    if (!programEnded)
    while (m_cycle < budgetEnd && !m_stopRequested)
    {
        if (m_cycle >= m_nextCommitCycle)
        {
            commitReadyPipelines();
            if (lazyFmacAllowed && !m_flagPipelineHasStatusOps)
                m_lazyFmacActive = true;
        }
        if (m_state.pc + 8u > codeSize)
            break;

        const DecodedInstructionPair *decodedPtr = nullptr;
        DecodedInstructionPair uncachedPair;
        if (trackedCode && (m_state.pc & 7u) == 0u)
        {
            const uint32_t pairIndex = m_state.pc >> 3u;
            if (pairIndex < kMaxDecodedPairs)
            {
                if (m_decodedPairGen[pairIndex] != codeGen)
                {
                    m_decodedCodeCache[pairIndex] = decodeInstructionPair(vuCode, m_state.pc);
                    m_decodedPairGen[pairIndex] = codeGen;
                }
                decodedPtr = &m_decodedCodeCache[pairIndex];
            }
        }
        if (!decodedPtr)
        {
            uncachedPair = decodeInstructionPair(vuCode, m_state.pc);
            decodedPtr = &uncachedPair;
        }
        const DecodedInstructionPair &decoded = *decodedPtr;
        if (decoded.upperUsage.reserved || decoded.lowerUsage.reserved)
        {
            std::cerr << "[VU" << (m_unit == Unit::VU1 ? "1" : "0")
                      << " reserved-context] current_pc=0x" << std::hex << m_state.pc
                      << " lower=0x" << decoded.lower << " upper=0x" << decoded.upper
                      << " executed=" << std::dec << recentCount;
            std::cerr << std::dec << '\n';
            reportReservedInstruction(decoded.upperUsage.reserved, decoded.upperUsage.reserved ? decoded.upper : decoded.lower);
            break;
        }

        ++recentCount;

        uint64_t readyCycle = calculatePairReadyCycle(decoded);
        while (readyCycle > m_cycle)
        {
            if (readyCycle >= budgetEnd)
            {
                advanceTo(budgetEnd);
                break;
            }
            advanceTo(readyCycle);
            readyCycle = calculatePairReadyCycle(decoded);
        }
        if (m_cycle >= budgetEnd)
            break;

        if (vuTracePath)
        {
            static std::ofstream trace(vuTracePath, std::ios::binary);
            static unsigned traceCount = 0;
            if (traceCount++ < 8192u)
            {
                const uint32_t words[] = {decoded.lower, decoded.upper};
                trace.write(reinterpret_cast<const char *>(words), sizeof(words));
                trace.write(reinterpret_cast<const char *>(&m_state), sizeof(m_state));
            }
        }

        const uint16_t viWriteMask = static_cast<uint16_t>(decoded.lowerUsage.viWrite & 0xFFFEu);
        const uint8_t writtenVi = viWriteMask != 0u ? static_cast<uint8_t>(std::countr_zero(viWriteMask)) : 0u;
        const int32_t oldVi = writtenVi != 0u ? m_state.vi[writtenVi] : 0;

        const VfAccess upperWrite = decoded.upperUsage.vfWrite;
        const VfAccess lowerWrite = decoded.lowerUsage.vfWrite;
        const bool hasUpperWrite = upperWrite.reg != 0u;
        const bool hasLowerWrite = lowerWrite.reg != 0u && decoded.suppressedLowerVf != lowerWrite.reg;
        const bool hasDistinctLowerWrite = hasLowerWrite && (!hasUpperWrite || lowerWrite.reg != upperWrite.reg);

        alignas(16) float discardVf[4];
        alignas(16) float discardAcc[4];
        alignas(16) float upperShadowVf[4];
        alignas(16) float lowerShadowVf[4];
        float *upperVfDst = discardVf;
        float *lowerVfDst = discardVf;
        float *accDst = discardAcc;

        if (m_directVfWriteActive)
        {
            if (hasUpperWrite)
                upperVfDst = (decoded.upperVfShadowReg != 0u) ? upperShadowVf : m_state.vf[upperWrite.reg];
            if (hasDistinctLowerWrite)
                lowerVfDst = decoded.lowerConflictsWithUpper ? lowerShadowVf : m_state.vf[lowerWrite.reg];
            if (decoded.upperUsage.accWrite != 0u)
                accDst = m_state.acc;
        }
        else
        {
            if (hasUpperWrite)
            {
                const uint32_t latency =
                    decoded.upperUsage.vfLatency != 0u
                        ? decoded.upperUsage.vfLatency
                        : decoded.upperUsage.latency;
                const int32_t slot = allocVfWriteSlot(upperWrite.reg, upperWrite.lanes, latency);
                if (slot >= 0)
                    upperVfDst = m_vfWritePipeline[slot].value.data();
                else
                    reportReservedInstruction(false, 0xFFFFFFF7u);
            }
            if (hasDistinctLowerWrite)
            {
                const uint32_t latency = decoded.lowerUsage.vfLatency != 0u
                                             ? decoded.lowerUsage.vfLatency
                                             : decoded.lowerUsage.latency;
                const int32_t slot = allocVfWriteSlot(lowerWrite.reg, lowerWrite.lanes, latency);
                if (slot >= 0)
                    lowerVfDst = m_vfWritePipeline[slot].value.data();
                else
                    reportReservedInstruction(false, 0xFFFFFFF7u);
            }
            if (decoded.upperUsage.accWrite != 0u)
            {
                // ACC is forwarded to the next upper instruction. Its arithmetic
                // flags still use the normal four-cycle FMAC timeline.
                const int32_t slot = allocAccWriteSlot(decoded.upperUsage.accWrite, kAccForwardLatency);
                if (slot >= 0)
                    accDst = m_accWritePipeline[slot].value.data();
                else
                    reportReservedInstruction(true, 0xFFFFFFF5u);
            }
        }

        if (!decoded.upperIsNop)
            execUpperImpl(decoded.upper, upperVfDst, accDst);
        if (decoded.lowerDispatch == 1u)
            m_state.i = fastNormalizeVuOperand(std::bit_cast<float>(decoded.lower));
        else if (decoded.lowerDispatch == 2u)
            execLowerImpl(decoded.lower, vuData, dataSize, gs, memory, decoded.upper, lowerVfDst);

        if (m_directVfWriteActive)
        {
            if (hasUpperWrite && decoded.upperVfShadowReg != 0u)
#if VU1_HAS_SSE2
                applyDestVec(m_state.vf[upperWrite.reg], _mm_load_ps(upperShadowVf), upperWrite.lanes);
#else
                applyDest(m_state.vf[upperWrite.reg], upperShadowVf, upperWrite.lanes);
#endif
            if (hasDistinctLowerWrite && decoded.lowerConflictsWithUpper)
#if VU1_HAS_SSE2
                applyDestVec(m_state.vf[lowerWrite.reg], _mm_load_ps(lowerShadowVf), lowerWrite.lanes);
#else
                applyDest(m_state.vf[lowerWrite.reg], lowerShadowVf, lowerWrite.lanes);
#endif
        }

        m_viBranchBackupValid = false;

        if (writtenVi != 0u)
        {
            const uint32_t latency =
                decoded.lowerUsage.viLatency != 0u
                    ? decoded.lowerUsage.viLatency
                    : decoded.lowerUsage.latency;
            if (!m_directStoreActive || latency > 1u || m_viActiveMask != 0u)
            {
                const int32_t newVi = m_state.vi[writtenVi];
                m_state.vi[writtenVi] = oldVi;
                queueViWrite(writtenVi, newVi, latency);
            }
            else
            {
                m_viLatestWrite[writtenVi] = ++m_nextWriteSequence;
            }
        }

        markPairWrites(decoded);
        if (writtenVi != 0u && decoded.lowerUsage.delaysNextBranchRead)
            recordViWriteForBranch(writtenVi, oldVi);

        m_state.vi[0] = 0;

        uint32_t nextPc = m_state.pc + 8u;
        if (nextPc >= codeSize)
            nextPc = 0u;
        m_state.pc = nextPc;

        if (m_state.branchPending)
        {
            if (m_state.branchDelay == 0u)
            {
                m_state.pc = m_state.branchTarget & microAddressMask();
                m_state.branchPending = false;
            }
            else
            {
                --m_state.branchDelay;
            }
        }

        const bool dHalt = decoded.dBit && m_state.dBitEnabled;
        const bool tHalt = decoded.tBit && m_state.tBitEnabled;
        const bool haltBit = dHalt || tHalt;
        const bool haltBranch = haltBit && decoded.lowerUsage.pipeline == PipelineBranch;

        if (m_state.haltAfterDelaySlot)
        {
            m_state.stoppedByD = m_pendingHaltD;
            m_state.stoppedByT = m_pendingHaltT;
            programEnded = true;
        }
        else if (m_state.ebit)
            programEnded = true;
        else if (haltBit && !haltBranch)
        {
            m_state.stoppedByD = dHalt;
            m_state.stoppedByT = tHalt;
            programEnded = true;
        }
        else if (decoded.eBit)
            m_state.ebit = true;
        else if (haltBranch)
        {
            m_state.haltAfterDelaySlot = true;
            m_pendingHaltD = dHalt;
            m_pendingHaltT = tHalt;
        }

        advanceOneCycle();
        if (programEnded)
            break;
    }

    if (programEnded)
    {
        flushPipelines();
        m_state.ebit = false;
        m_state.haltAfterDelaySlot = false;
        m_pendingHaltD = false;
        m_pendingHaltT = false;
    }
    else if (m_lazyFmacActive)
    {
        promoteLazyFmacToFlagPipeline();
    }
    m_lazyFmacActive = false;
    if (m_hasDeferredFlags)
    {
        const uint32_t currentZsuo = m_deferredLastStatus & 0xFu;
        m_state.mac = m_deferredLastMac;
        m_state.status = (m_state.status & 0xFF0u) | currentZsuo | ((m_deferredStickyStatus & 0xFu) << 6);
        m_hasDeferredFlags = false;
        m_deferredStickyStatus = 0u;
    }
    const bool usedDirectVf = m_directVfWriteActive;
    const bool usedDeferFlags = m_deferredFlagsActive;
    m_deferredFlagsActive = false;
    m_directVfWriteActive = false;
    m_directStoreActive = false;
    m_state.cycles = m_cycle;
#if VU1_HAS_SSE2
    if (vuMxcsr != prevMxcsr)
        _mm_setcsr(prevMxcsr);
#else
    if (useVuRounding && previousRoundingMode != -1)
        std::fesetround(previousRoundingMode);
#endif

    if (perfDiag)
    {
        struct PerfWindow
        {
            std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
            uint64_t nanos = 0u;
            uint64_t submitNanos = 0u;
            uint64_t calls = 0u;
            uint64_t cycles = 0u;
            uint64_t pairs = 0u;
            uint64_t directVfCalls = 0u;
            uint64_t deferFlagsCalls = 0u;
            std::array<uint64_t, 2048> pcNanos{};
            std::array<uint64_t, 2048> pcCalls{};
            std::array<uint64_t, 2048> pcCycles{};
        };
        static thread_local PerfWindow perfPerUnit[2]{};
        auto &perf = perfPerUnit[m_unit == Unit::VU1 ? 1u : 0u];
        const auto now = std::chrono::steady_clock::now();
        const uint64_t nanos = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(now - perfStart).count());
        const uint64_t executedCycles = m_cycle - perfStartCycle;
        const uint32_t pcSlot = (perfStartPc >> 3u) & 0x7ffu;
        const uint64_t submitNanos = t_vu1ActiveSubmitNanos - perfStartSubmitNanos;
        perf.nanos += nanos;
        perf.submitNanos += submitNanos;
        ++perf.calls;
        perf.cycles += executedCycles;
        perf.pairs += recentCount;
        if (usedDirectVf)
            ++perf.directVfCalls;
        if (usedDeferFlags)
            ++perf.deferFlagsCalls;
        perf.pcNanos[pcSlot] += nanos;
        ++perf.pcCalls[pcSlot];
        perf.pcCycles[pcSlot] += executedCycles;
        const auto windowMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - perf.started).count();
        if (windowMs >= 2000)
        {
            uint32_t hotSlot = 0u;
            for (uint32_t slot = 1u; slot < perf.pcNanos.size(); ++slot)
                if (perf.pcNanos[slot] > perf.pcNanos[hotSlot])
                    hotSlot = slot;
            std::cerr << "[GT3-VU-PERF] unit=" << (m_unit == Unit::VU1 ? 1 : 0)
                      << " window_ms=" << windowMs
                      << " run_ms=" << (static_cast<double>(perf.nanos) / 1000000.0)
                      << " calls=" << perf.calls
                      << " cycles=" << perf.cycles
                      << " pairs=" << perf.pairs
                      << " hot_pc=0x" << std::hex << (hotSlot << 3u) << std::dec
                      << " submit_ms=" << (static_cast<double>(perf.submitNanos) / 1000000.0)
                      << " pure_ms=" << (static_cast<double>(perf.nanos - perf.submitNanos) / 1000000.0)
                      << " direct_vf=" << perf.directVfCalls << "/" << perf.calls
                      << " defer_flg=" << perf.deferFlagsCalls << "/" << perf.calls
                      << " hot_ms=" << (static_cast<double>(perf.pcNanos[hotSlot]) / 1000000.0)
                      << " hot_calls=" << perf.pcCalls[hotSlot] << '\n';
            {
                auto &jd = s_jitPerf[m_unit == Unit::VU1 ? 1u : 0u];
                if (m_unit == Unit::VU1)
                {
                    std::cerr << "[GT3-VU-JIT-DIAG] ok=" << jd.ok
                              << " skip=" << jd.skip << "(0x" << std::hex << jd.skipMask << std::dec << ")"
                              << " tf=" << jd.tryFalse
                              << " pairs=" << jd.pairs
                              << " stop=" << jd.stop0 << "/" << jd.stop1 << "/" << jd.stop2
                              << " dec=" << jd.trDecode
                              << " top=" << jd.trTop
                              << " adv=" << jd.trAdv
                              << " post=" << jd.trPost
                              << " postLeaf=" << jd.trPostLeaf
                              << " postMask=0x" << std::hex << jd.trPostSlowMask << std::dec
                              << " wxgk=" << jd.trWaitXgk
                              << " sxgk=" << jd.trSyncXgk
                              << " qflg=" << jd.trQFlg
                              << " upS=" << jd.trUpSlow
                              << " loS=" << jd.trLoSlow
                              << " qvi=" << jd.trQVi
                              << "(" << jd.trQViGt1 << "/" << jd.trQViMask << ")\n";
                    auto printTop = [](const char *label, const auto &hist, size_t maxShow)
                    {
                        std::cerr << label;
                        std::array<uint32_t, 384> order{};
                        const size_t n = hist.size();
                        for (size_t i = 0; i < n; ++i)
                            order[i] = static_cast<uint32_t>(i);
                        std::partial_sort(order.begin(), order.begin() + maxShow, order.begin() + n,
                                          [&](uint32_t a, uint32_t b) { return hist[a] > hist[b]; });
                        for (size_t i = 0; i < maxShow && hist[order[i]] > 0; ++i)
                        {
                            const uint32_t idx = order[i];
                            std::cerr << " ";
                            if (hist.size() == 192u)
                            {
                                if (idx < 64u)
                                    std::cerr << "op0x" << std::hex << idx;
                                else
                                    std::cerr << "sp0x" << std::hex << (idx - 64u);
                            }
                            else
                            {
                                if (idx < 128u)
                                    std::cerr << "op0x" << std::hex << idx;
                                else if (idx < 192u)
                                    std::cerr << "dir0x" << std::hex << (idx - 128u);
                                else
                                    std::cerr << "ls0x" << std::hex << (idx - 192u);
                            }
                            std::cerr << std::dec << "=" << hist[idx];
                        }
                    };
                    if (jd.trUpSlow > 0 || jd.trLoSlow > 0)
                    {
                        printTop("[GT3-VU-SLOW] UP:", jd.upSlowHist, 5);
                        printTop(" | LO:", jd.loSlowHist, 8);
                        std::cerr << '\n';
                    }
                }
                jd = VuJitPerfCounters{};
            }
            if (m_unit == Unit::VU1)
            {
                std::cerr << "[GT3-VU-PCS]";
                for (uint32_t slot = 0u; slot < perf.pcCalls.size(); ++slot)
                {
                    if (perf.pcCalls[slot] == 0u)
                        continue;
                    std::cerr << " 0x" << std::hex << (slot << 3u) << std::dec
                              << ":" << perf.pcCalls[slot]
                              << "/c" << perf.pcCycles[slot]
                              << "/x" << s_vu1DiagPcXgkicks[slot]
                              << "/d" << s_vu1DiagPcAdc0[slot]
                              << "/a" << s_vu1DiagPcAdc1[slot]
                              << "/o" << s_vu1DiagPcOtherXgk[slot];
                    s_vu1DiagPcXgkicks[slot] = 0u;
                    s_vu1DiagPcAdc0[slot] = 0u;
                    s_vu1DiagPcAdc1[slot] = 0u;
                    s_vu1DiagPcOtherXgk[slot] = 0u;
                }
                std::cerr << '\n';
            }
            perf = PerfWindow{};
        }
    }
}
