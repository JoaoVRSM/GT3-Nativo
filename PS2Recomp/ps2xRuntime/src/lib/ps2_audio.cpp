#include "runtime/ps2_audio.h"
#include "runtime/ps2_memory.h"
#include "ps2_host_backend.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>

namespace ps2_vag
{
    bool decode(const uint8_t *data, uint32_t sizeBytes,
                std::vector<int16_t> &outPcm, uint32_t &outSampleRate,
                uint16_t &outChannels);
    bool decode(const uint8_t *data, uint32_t sizeBytes,
                std::vector<int16_t> &outPcm, uint32_t &outSampleRate);
}

namespace
{
    constexpr uint32_t kSpu2RamSize = 2u * 1024u * 1024u;
    constexpr uint32_t kSpu2RamMask = kSpu2RamSize - 1u;
    constexpr uint32_t kSpu2RegBytes = 0x800u;
    constexpr uint32_t kVoicesPerCore = 24u;
    constexpr uint32_t kMaxAutoDmaFifoSamples = 48000u * 2u * 2u; // 2s stereo interleaved

    inline int16_t clamp16(int32_t v)
    {
        if (v < -32768)
            return -32768;
        if (v > 32767)
            return 32767;
        return static_cast<int16_t>(v);
    }

    inline int16_t softClipFloatToI16(float x)
    {
        if (x > 0.9f)
        {
            const float excess = x - 0.9f;
            x = 0.9f + 0.1f * std::tanh(excess * 10.0f);
        }
        else if (x < -0.9f)
        {
            const float excess = -0.9f - x;
            x = -0.9f - 0.1f * std::tanh(excess * 10.0f);
        }
        x = std::clamp(x, -1.0f, 1.0f);
        return static_cast<int16_t>(x * 32767.0f);
    }

    inline float decodeSpuVol15(uint16_t raw)
    {
        if ((raw & 0x8000u) != 0u)
        {
            // Sweep mode enabled on hardware; map magnitude into usable gain range.
            return static_cast<float>(raw & 0x3FFFu) / 16384.0f;
        }
        const int16_t signed15 = static_cast<int16_t>(raw << 1u) >> 1;
        return static_cast<float>(signed15) / 16384.0f;
    }

    inline float decodeSpuSigned16Vol(uint16_t raw)
    {
        return static_cast<float>(static_cast<int16_t>(raw)) / 32768.0f;
    }

    void decodeAdpcmBlock(const uint8_t *block,
                          int16_t &s1,
                          int16_t &s2,
                          std::array<int16_t, 28> &outSamples,
                          uint8_t &outFlags)
    {
        static constexpr std::array<int32_t, 5> kFilter0 = {0, 60, 115, 98, 122};
        static constexpr std::array<int32_t, 5> kFilter1 = {0, 0, -52, -55, -60};

        uint8_t shift = block[0] & 0x0Fu;
        if (shift > 12u)
            shift = 9u;
        uint8_t filter = (block[0] >> 4u) & 0x07u;
        if (filter > 4u)
            filter = 0u;
        outFlags = block[1];

        const int32_t c0 = kFilter0[filter];
        const int32_t c1 = kFilter1[filter];

        for (int i = 0; i < 28; ++i)
        {
            const uint8_t byte = block[2 + (i >> 1)];
            const uint8_t nib = (i & 1) ? (byte >> 4u) : (byte & 0x0Fu);
            const int32_t signedNib = (nib & 8u) ? static_cast<int32_t>(nib | 0xFFFFFFF0u) : static_cast<int32_t>(nib);
            const int32_t base = (signedNib << 12) >> shift;
            const int32_t pred = (c0 * static_cast<int32_t>(s1) + c1 * static_cast<int32_t>(s2) + 32) >> 6;
            const int16_t sample = clamp16(base + pred);
            s2 = s1;
            s1 = sample;
            outSamples[static_cast<size_t>(i)] = sample;
        }
    }

    enum class EnvPhase : uint8_t
    {
        Off = 0,
        Attack = 1,
        Decay = 2,
        Sustain = 3,
        Release = 4,
    };

    struct AdsrParams
    {
        uint32_t ticksPerStep = 1u;
        int32_t stepSize = 0;
    };

    AdsrParams computeAdsrStep(uint32_t rate7, int32_t envLevel, bool increasing, bool exponential)
    {
        if (rate7 >= 127u)
            return {1u, 0};

        const uint32_t shift = rate7 >> 2u;
        uint32_t stepShift = (shift < 11u) ? (11u - shift) : 0u;
        uint32_t ticks = (shift > 11u) ? (1u << std::min<uint32_t>(18u, shift - 11u)) : 1u;
        int32_t baseStep = static_cast<int32_t>((7u - (rate7 & 3u)) << stepShift);
        if (!increasing)
            baseStep = -baseStep;

        if (exponential)
        {
            if (increasing)
            {
                if (envLevel > 0x6000)
                    ticks = std::min<uint32_t>(ticks << 2u, 1u << 20u);
            }
            else
            {
                const int64_t scaled = (static_cast<int64_t>(baseStep) * std::max<int32_t>(envLevel, 1)) >> 15;
                baseStep = (scaled == 0) ? -1 : static_cast<int32_t>(scaled);
            }
        }
        return {std::max<uint32_t>(ticks, 1u), baseStep};
    }

    struct Spu2Voice
    {
        bool active = false;
        uint32_t currentBlockAddr = 0u;
        uint32_t loopBlockAddr = 0u;
        uint32_t ssaByteAddr = 0u;
        uint32_t lsaxByteAddr = 0u;
        uint32_t sampleIndex = 0u;
        uint32_t phaseFrac = 0u;
        int16_t prevSample = 0;
        int16_t currSample = 0;
        int16_t adpcmS1 = 0;
        int16_t adpcmS2 = 0;
        uint8_t blockFlags = 0u;
        bool endHitStop = false;
        std::array<int16_t, 28> blockPcm{};

        EnvPhase envPhase = EnvPhase::Off;
        int32_t envLevel = 0;
        uint32_t envCounter = 0u;

        uint16_t volL = 0u;
        uint16_t volR = 0u;
        uint16_t pitch = 0u;
        uint16_t adsr1 = 0u;
        uint16_t adsr2 = 0u;
    };

    struct Spu2CoreState
    {
        std::array<Spu2Voice, kVoicesPerCore> voices{};
        uint32_t pmon = 0u;
        uint32_t non = 0u;
        uint32_t vMixL = 0x00FFFFFFu;
        uint32_t vMixR = 0x00FFFFFFu;
        uint32_t vMixEL = 0u;
        uint32_t vMixER = 0u;
        uint16_t mmix = 0x0FFCu;
        uint16_t admas = 0u;
        uint32_t endx = 0u;
        bool hasVmixWritten = false;
        bool hasMmixWritten = false;

        uint16_t mvolL = 0x3FFFu;
        uint16_t mvolR = 0x3FFFu;
        uint16_t avolL = 0x7FFFu;
        uint16_t avolR = 0x7FFFu;
        uint16_t bvolL = 0x7FFFu;
        uint16_t bvolR = 0x7FFFu;
        bool hasMvolWritten = false;
        bool hasAvolWritten = false;
        bool hasBvolWritten = false;

        // Zero-allocation circular ring buffer for AutoDMA stereo PCM (L, R interleaved).
        std::vector<int16_t> autoDmaRing;
        size_t autoDmaReadIdx = 0u;
        size_t autoDmaWriteIdx = 0u;
        size_t autoDmaCount = 0u;
        float lastAutoL = 0.0f;
        float lastAutoR = 0.0f;

        void ensureAutoDmaRing()
        {
            if (autoDmaRing.empty())
                autoDmaRing.resize(kMaxAutoDmaFifoSamples, 0);
        }

        void pushAutoDmaSample(int16_t sL, int16_t sR)
        {
            ensureAutoDmaRing();
            if (autoDmaCount + 2u > autoDmaRing.size())
            {
                // Drop oldest stereo frame if ring is full
                autoDmaReadIdx = (autoDmaReadIdx + 2u) % autoDmaRing.size();
                autoDmaCount -= 2u;
            }
            autoDmaRing[autoDmaWriteIdx] = sL;
            autoDmaRing[autoDmaWriteIdx + 1u] = sR;
            autoDmaWriteIdx = (autoDmaWriteIdx + 2u) % autoDmaRing.size();
            autoDmaCount += 2u;
        }

        bool popAutoDmaSample(int16_t &outL, int16_t &outR)
        {
            if (autoDmaCount < 2u || autoDmaRing.empty())
                return false;
            outL = autoDmaRing[autoDmaReadIdx];
            outR = autoDmaRing[autoDmaReadIdx + 1u];
            autoDmaReadIdx = (autoDmaReadIdx + 2u) % autoDmaRing.size();
            autoDmaCount -= 2u;
            return true;
        }

        void clearAutoDmaRing()
        {
            autoDmaReadIdx = 0u;
            autoDmaWriteIdx = 0u;
            autoDmaCount = 0u;
            lastAutoL = 0.0f;
            lastAutoR = 0.0f;
        }
    };

    struct LegacyVoice
    {
        std::vector<int16_t> pcm;
        uint16_t channels = 1u;
        uint32_t sampleKey = 0u;
        uint32_t voiceChannel = 0xFFFFFFFFu;
        double sampleCursor = 0.0;
        double step = 1.0;
        float volume = 1.0f;
        bool active = true;
    };

    bool statsLoggingEnabled()
    {
        static const bool enabled = (std::getenv("GT3_AUDIO_STATS") != nullptr);
        return enabled;
    }

#if !defined(PLATFORM_VITA)
    std::atomic<PS2AudioBackend *> g_activeStreamOwner{nullptr};

    void audioStreamCallback(void *bufferData, unsigned int frames)
    {
        if (!bufferData || frames == 0u)
            return;
        PS2AudioBackend *owner = g_activeStreamOwner.load(std::memory_order_acquire);
        if (!owner)
        {
            std::memset(bufferData, 0, static_cast<size_t>(frames) * 2u * sizeof(int16_t));
            return;
        }
        owner->mixFrames(static_cast<int16_t *>(bufferData), static_cast<size_t>(frames));
    }
#endif
}

struct PS2AudioBackend::Impl
{
    std::vector<uint8_t> spu2Ram;
    std::array<uint16_t, kSpu2RegBytes / 2u> spu2Regs{};
    std::array<Spu2CoreState, 2> cores{};
    std::vector<LegacyVoice> legacyVoices;
    uint32_t noiseLfsr = 1u;
    float dcPrevInL = 0.0f;
    float dcPrevOutL = 0.0f;
    float dcPrevInR = 0.0f;
    float dcPrevOutR = 0.0f;

    uint64_t framesMixed = 0u;
    uint64_t nonZeroFrames = 0u;
    uint64_t keyOnCount = 0u;
    uint64_t keyOffCount = 0u;
    uint64_t dmaBytes = 0u;
    uint64_t autoDmaBytes = 0u;
    uint32_t activeVoiceCount = 0u;
    int32_t peakAbsPcm = 0;
    double sumSquares = 0.0;
    uint64_t nextStatsPrintFrames = 240000u;

#if !defined(PLATFORM_VITA)
    AudioStream stream{};
    bool streamLoaded = false;
#endif

    Impl()
        : spu2Ram(kSpu2RamSize, uint8_t{0})
    {
    }

    void resetSpu2()
    {
        std::fill(spu2Ram.begin(), spu2Ram.end(), uint8_t{0});
        spu2Regs.fill(uint16_t{0});
        cores[0] = Spu2CoreState{};
        cores[1] = Spu2CoreState{};
        noiseLfsr = 1u;
        dcPrevInL = 0.0f;
        dcPrevOutL = 0.0f;
        dcPrevInR = 0.0f;
        dcPrevOutR = 0.0f;
    }

    void loadVoiceBlock(Spu2Voice &voice, uint32_t byteAddr)
    {
        byteAddr &= kSpu2RamMask;
        // Wrap safety when reading 16-byte block near 2 MiB boundary.
        uint8_t tmp[16]{};
        for (uint32_t i = 0u; i < 16u; ++i)
            tmp[i] = spu2Ram[(byteAddr + i) & kSpu2RamMask];

        voice.currentBlockAddr = byteAddr;
        decodeAdpcmBlock(tmp, voice.adpcmS1, voice.adpcmS2, voice.blockPcm, voice.blockFlags);
        if ((voice.blockFlags & 0x04u) != 0u)
            voice.loopBlockAddr = byteAddr;
        voice.endHitStop = ((voice.blockFlags & 0x01u) != 0u && (voice.blockFlags & 0x02u) == 0u);
    }

    void triggerKeyOn(uint32_t coreIdx, uint32_t voiceIdx)
    {
        Spu2CoreState &core = cores[coreIdx];
        Spu2Voice &v = core.voices[voiceIdx];

        const uint32_t regBase = (coreIdx ? 0x400u : 0x000u) + voiceIdx * 16u;
        v.volL = spu2Regs[(regBase + 0u) >> 1u];
        v.volR = spu2Regs[(regBase + 2u) >> 1u];
        v.pitch = spu2Regs[(regBase + 4u) >> 1u];
        v.adsr1 = spu2Regs[(regBase + 6u) >> 1u];
        v.adsr2 = spu2Regs[(regBase + 8u) >> 1u];

        const uint32_t addrBase = (coreIdx ? 0x5C0u : 0x1C0u) + voiceIdx * 12u;
        const uint32_t ssaHalf = ((static_cast<uint32_t>(spu2Regs[(addrBase + 0u) >> 1u] & 0xFu) << 16u) |
                                  static_cast<uint32_t>(spu2Regs[(addrBase + 2u) >> 1u])) & 0xFFFFFu;
        const uint32_t lsaxHalf = ((static_cast<uint32_t>(spu2Regs[(addrBase + 4u) >> 1u] & 0xFu) << 16u) |
                                   static_cast<uint32_t>(spu2Regs[(addrBase + 6u) >> 1u])) & 0xFFFFFu;
        v.ssaByteAddr = (ssaHalf * 2u) & kSpu2RamMask;
        v.lsaxByteAddr = (lsaxHalf * 2u) & kSpu2RamMask;
        v.loopBlockAddr = (v.lsaxByteAddr != 0u) ? v.lsaxByteAddr : v.ssaByteAddr;

        v.adpcmS1 = 0;
        v.adpcmS2 = 0;
        v.phaseFrac = 0u;
        v.sampleIndex = 0u;
        // Keep previous sample on re-trigger to avoid harsh clicks/pops
        v.prevSample = v.active ? v.currSample : int16_t{0};
        v.endHitStop = false;
        v.envPhase = EnvPhase::Attack;
        v.envLevel = 0;
        v.envCounter = 0u;
        v.active = true;
        core.endx &= ~(1u << voiceIdx);

        loadVoiceBlock(v, v.ssaByteAddr);
        v.currSample = v.blockPcm[0];
        ++keyOnCount;
    }

    int16_t stepVoiceSample(uint32_t coreIdx, uint32_t voiceIdx, int16_t prevVoiceOut)
    {
        Spu2CoreState &core = cores[coreIdx];
        Spu2Voice &v = core.voices[voiceIdx];
        if (!v.active)
            return 0;

        int32_t pitchStep = std::clamp<int32_t>(static_cast<int32_t>(v.pitch), 0, 0x3FFFu);
        if (voiceIdx > 0u && (core.pmon & (1u << voiceIdx)) != 0u)
        {
            const int32_t factor = 0x8000 + static_cast<int32_t>(prevVoiceOut);
            pitchStep = std::clamp<int32_t>((pitchStep * factor) >> 15, 0, 0x3FFFu);
        }

        const uint32_t frac = v.phaseFrac & 0xFFFu;
        int32_t rawSample = ((static_cast<int32_t>(v.prevSample) * static_cast<int32_t>(4096u - frac)) +
                             (static_cast<int32_t>(v.currSample) * static_cast<int32_t>(frac))) >> 12;
        if ((core.non & (1u << voiceIdx)) != 0u)
            rawSample = static_cast<int16_t>(noiseLfsr & 0xFFFFu);

        v.phaseFrac += static_cast<uint32_t>(pitchStep);
        while (v.phaseFrac >= 4096u && v.active)
        {
            v.phaseFrac -= 4096u;
            v.prevSample = v.currSample;
            ++v.sampleIndex;
            if (v.sampleIndex >= 28u)
            {
                v.sampleIndex = 0u;
                if ((v.blockFlags & 0x01u) != 0u)
                {
                    core.endx |= (1u << voiceIdx);
                    if ((v.blockFlags & 0x02u) != 0u)
                    {
                        const uint32_t target = (v.loopBlockAddr & kSpu2RamMask);
                        loadVoiceBlock(v, target);
                    }
                    else
                    {
                        v.active = false;
                        v.envPhase = EnvPhase::Off;
                        v.envLevel = 0;
                        v.currSample = 0;
                        break;
                    }
                }
                else
                {
                    loadVoiceBlock(v, (v.currentBlockAddr + 16u) & kSpu2RamMask);
                }
            }
            v.currSample = v.blockPcm[v.sampleIndex];
        }

        // Advance ADSR envelope at 48 kHz
        ++v.envCounter;
        switch (v.envPhase)
        {
        case EnvPhase::Attack:
        {
            const uint32_t ar = (v.adsr1 >> 8u) & 0x7Fu;
            const bool exp = (v.adsr1 & 0x8000u) != 0u;
            const auto adsr = computeAdsrStep(ar, v.envLevel, true, exp);
            if ((v.envCounter % adsr.ticksPerStep) == 0u)
            {
                v.envLevel = std::min<int32_t>(0x7FFF, v.envLevel + adsr.stepSize);
                if (v.envLevel >= 0x7FFF)
                    v.envPhase = EnvPhase::Decay;
            }
            break;
        }
        case EnvPhase::Decay:
        {
            const int32_t sustainLevelBits = v.adsr1 & 0xFu;
            const int32_t sustainTarget = (sustainLevelBits == 15) ? 0x7FFF : ((sustainLevelBits + 1) << 11);
            if (v.envLevel <= sustainTarget)
            {
                v.envLevel = sustainTarget;
                v.envPhase = EnvPhase::Sustain;
                break;
            }
            const uint32_t dr = ((v.adsr1 >> 4u) & 0xFu) << 2u;
            const auto adsr = computeAdsrStep(dr, v.envLevel, false, true);
            if ((v.envCounter % adsr.ticksPerStep) == 0u)
            {
                v.envLevel = std::max<int32_t>(sustainTarget, v.envLevel + adsr.stepSize);
                if (v.envLevel <= sustainTarget)
                    v.envPhase = EnvPhase::Sustain;
            }
            break;
        }
        case EnvPhase::Sustain:
        {
            const uint32_t sr = (v.adsr2 >> 6u) & 0x7Fu;
            const bool dec = (v.adsr2 & 0x4000u) != 0u;
            const bool exp = (v.adsr2 & 0x8000u) != 0u;
            const auto adsr = computeAdsrStep(sr, v.envLevel, !dec, exp);
            if (adsr.stepSize != 0 && (v.envCounter % adsr.ticksPerStep) == 0u)
                v.envLevel = std::clamp<int32_t>(v.envLevel + adsr.stepSize, 0, 0x7FFF);
            break;
        }
        case EnvPhase::Release:
        {
            const uint32_t rrBits = v.adsr2 & 0x1Fu;
            const bool exp = (v.adsr2 & 0x20u) != 0u;
            const uint32_t rr7 = (rrBits >= 31u) ? 123u : (rrBits << 2u);
            const auto adsr = computeAdsrStep(rr7, v.envLevel, false, exp);
            if ((v.envCounter % adsr.ticksPerStep) == 0u)
            {
                v.envLevel = std::max<int32_t>(0, v.envLevel + adsr.stepSize);
                if (v.envLevel <= 0)
                {
                    v.envLevel = 0;
                    v.envPhase = EnvPhase::Off;
                    v.active = false;
                }
            }
            break;
        }
        case EnvPhase::Off:
        default:
            v.active = false;
            v.envLevel = 0;
            break;
        }

        const int32_t envSample = (rawSample * v.envLevel) >> 15;
        return clamp16(envSample);
    }

    void maybePrintStatsUnlocked(bool force)
    {
        if (!statsLoggingEnabled())
            return;
        if (!force && framesMixed < nextStatsPrintFrames)
            return;
        nextStatsPrintFrames = framesMixed + 240000u;
        const double rms = (framesMixed > 0u)
                               ? std::sqrt(sumSquares / static_cast<double>(framesMixed * 2u))
                               : 0.0;
        std::cerr << "[GT3-AUDIO-STATS] frames=" << framesMixed
                  << " nonZeroFrames=" << nonZeroFrames
                  << " activeVoices=" << activeVoiceCount
                  << " keyOn=" << keyOnCount
                  << " keyOff=" << keyOffCount
                  << " dmaBytes=" << dmaBytes
                  << " autoDmaBytes=" << autoDmaBytes
                  << " peakAbsPcm=" << peakAbsPcm
                  << " rmsPcm=" << rms
                  << std::endl;
    }
};

PS2AudioBackend::PS2AudioBackend() : m_impl(std::make_unique<Impl>())
{
}

PS2AudioBackend::~PS2AudioBackend()
{
    setAudioReady(false);
    stopAll();
}

void PS2AudioBackend::resetSpu2State()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_impl->resetSpu2();
}

void PS2AudioBackend::writeSpu2Ram(uint32_t spuByteAddr, const uint8_t *data, uint32_t sizeBytes)
{
    if (!data || sizeBytes == 0u)
        return;
    std::lock_guard<std::mutex> lock(m_mutex);
    uint32_t dstOff = spuByteAddr & kSpu2RamMask;
    uint32_t remaining = sizeBytes;
    const uint8_t *src = data;
    while (remaining > 0u)
    {
        const uint32_t chunk = std::min<uint32_t>(remaining, kSpu2RamSize - dstOff);
        std::memcpy(m_impl->spu2Ram.data() + dstOff, src, chunk);
        dstOff = (dstOff + chunk) & kSpu2RamMask;
        src += chunk;
        remaining -= chunk;
    }
    m_impl->dmaBytes += sizeBytes;
}

void PS2AudioBackend::pushAutoDmaPcm(const uint8_t *data, uint32_t sizeBytes, bool secondCore)
{
    if (!data || sizeBytes < 4u)
        return;
    std::lock_guard<std::mutex> lock(m_mutex);
    Spu2CoreState &core = m_impl->cores[secondCore ? 1u : 0u];
    core.ensureAutoDmaRing();

    // PS2 SPU2 AutoDMA blocks are 1024 bytes: 512 bytes Left (256 samples) + 512 bytes Right (256 samples).
    if (sizeBytes >= 1024u && (sizeBytes % 1024u) == 0u)
    {
        const uint32_t blocks = sizeBytes / 1024u;
        for (uint32_t b = 0u; b < blocks; ++b)
        {
            const uint8_t *blkL = data + b * 1024u;
            const uint8_t *blkR = blkL + 512u;
            for (uint32_t i = 0u; i < 256u; ++i)
            {
                int16_t sL = 0;
                int16_t sR = 0;
                std::memcpy(&sL, blkL + i * 2u, sizeof(sL));
                std::memcpy(&sR, blkR + i * 2u, sizeof(sR));
                core.pushAutoDmaSample(sL, sR);
            }
        }
    }
    else
    {
        const uint32_t frames = sizeBytes / 4u;
        for (uint32_t i = 0u; i < frames; ++i)
        {
            int16_t sL = 0;
            int16_t sR = 0;
            std::memcpy(&sL, data + i * 4u, sizeof(sL));
            std::memcpy(&sR, data + i * 4u + 2u, sizeof(sR));
            core.pushAutoDmaSample(sL, sR);
        }
    }
    m_impl->autoDmaBytes += sizeBytes;
}

void PS2AudioBackend::writeSpu2Reg16(uint32_t regOffset, uint16_t value)
{
    if (regOffset >= kSpu2RegBytes)
        return;

    std::lock_guard<std::mutex> lock(m_mutex);
    m_impl->spu2Regs[regOffset >> 1u] = value;

    const uint32_t coreIdx = (regOffset >= 0x400u) ? 1u : 0u;
    const uint32_t off = regOffset & 0x3FFu;
    Spu2CoreState &core = m_impl->cores[coreIdx];

    if (off < 0x180u)
    {
        const uint32_t voiceIdx = off >> 4u;
        if (voiceIdx < kVoicesPerCore)
        {
            Spu2Voice &v = core.voices[voiceIdx];
            switch (off & 0xEu)
            {
            case 0x0u: v.volL = value; break;
            case 0x2u: v.volR = value; break;
            case 0x4u: v.pitch = value; break;
            case 0x6u: v.adsr1 = value; break;
            case 0x8u: v.adsr2 = value; break;
            default: break;
            }
        }
        return;
    }

    if (off >= 0x1C0u && off < 0x2E0u)
    {
        const uint32_t rel = off - 0x1C0u;
        const uint32_t voiceIdx = rel / 12u;
        const uint32_t field = rel % 12u;
        if (voiceIdx < kVoicesPerCore)
        {
            Spu2Voice &v = core.voices[voiceIdx];
            const uint32_t addrBase = (coreIdx ? 0x5C0u : 0x1C0u) + voiceIdx * 12u;
            if (field == 0u || field == 2u)
            {
                const uint32_t prevSsa = v.ssaByteAddr;
                const uint32_t ssaHalf = ((static_cast<uint32_t>(m_impl->spu2Regs[(addrBase + 0u) >> 1u] & 0xFu) << 16u) |
                                          static_cast<uint32_t>(m_impl->spu2Regs[(addrBase + 2u) >> 1u])) & 0xFFFFFu;
                v.ssaByteAddr = (ssaHalf * 2u) & kSpu2RamMask;
                if (v.ssaByteAddr != prevSsa && (v.loopBlockAddr == 0x5000u || v.loopBlockAddr == prevSsa))
                    v.loopBlockAddr = v.ssaByteAddr;
            }
            else if (field == 4u || field == 6u)
            {
                const uint32_t lsaxHalf = ((static_cast<uint32_t>(m_impl->spu2Regs[(addrBase + 4u) >> 1u] & 0xFu) << 16u) |
                                           static_cast<uint32_t>(m_impl->spu2Regs[(addrBase + 6u) >> 1u])) & 0xFFFFFu;
                v.lsaxByteAddr = (lsaxHalf * 2u) & kSpu2RamMask;
                v.loopBlockAddr = v.lsaxByteAddr;
            }
        }
        return;
    }

    if (off < 0x360u)
    {
        switch (off)
        {
        case 0x180u: core.pmon = (core.pmon & 0xFFFF0000u) | value; break;
        case 0x182u: core.pmon = (core.pmon & 0x0000FFFFu) | ((static_cast<uint32_t>(value) & 0xFFu) << 16u); break;
        case 0x184u: core.non = (core.non & 0xFFFF0000u) | value; break;
        case 0x186u: core.non = (core.non & 0x0000FFFFu) | ((static_cast<uint32_t>(value) & 0xFFu) << 16u); break;
        case 0x188u: core.vMixL = (core.vMixL & 0xFFFF0000u) | value; core.hasVmixWritten = true; break;
        case 0x18Au: core.vMixL = (core.vMixL & 0x0000FFFFu) | ((static_cast<uint32_t>(value) & 0xFFu) << 16u); core.hasVmixWritten = true; break;
        case 0x18Cu: core.vMixEL = (core.vMixEL & 0xFFFF0000u) | value; core.hasVmixWritten = true; break;
        case 0x18Eu: core.vMixEL = (core.vMixEL & 0x0000FFFFu) | ((static_cast<uint32_t>(value) & 0xFFu) << 16u); core.hasVmixWritten = true; break;
        case 0x190u: core.vMixR = (core.vMixR & 0xFFFF0000u) | value; core.hasVmixWritten = true; break;
        case 0x192u: core.vMixR = (core.vMixR & 0x0000FFFFu) | ((static_cast<uint32_t>(value) & 0xFFu) << 16u); core.hasVmixWritten = true; break;
        case 0x194u: core.vMixER = (core.vMixER & 0xFFFF0000u) | value; core.hasVmixWritten = true; break;
        case 0x196u: core.vMixER = (core.vMixER & 0x0000FFFFu) | ((static_cast<uint32_t>(value) & 0xFFu) << 16u); core.hasVmixWritten = true; break;
        case 0x198u: core.mmix = value; core.hasMmixWritten = true; break;
        case 0x1B0u: core.admas = value; break;
        case 0x340u: core.endx &= ~0xFFFFu; break;
        case 0x342u: core.endx &= ~0x00FF0000u; break;
        default: break;
        }
        return;
    }

    switch (regOffset)
    {
    case 0x760u: m_impl->cores[0].mvolL = value; m_impl->cores[0].hasMvolWritten = true; break;
    case 0x762u: m_impl->cores[0].mvolR = value; m_impl->cores[0].hasMvolWritten = true; break;
    case 0x768u: m_impl->cores[0].avolL = value; m_impl->cores[0].hasAvolWritten = true; break;
    case 0x76Au: m_impl->cores[0].avolR = value; m_impl->cores[0].hasAvolWritten = true; break;
    case 0x76Cu: m_impl->cores[0].bvolL = value; m_impl->cores[0].hasBvolWritten = true; break;
    case 0x76Eu: m_impl->cores[0].bvolR = value; m_impl->cores[0].hasBvolWritten = true; break;
    case 0x788u: m_impl->cores[1].mvolL = value; m_impl->cores[1].hasMvolWritten = true; break;
    case 0x78Au: m_impl->cores[1].mvolR = value; m_impl->cores[1].hasMvolWritten = true; break;
    case 0x790u: m_impl->cores[1].avolL = value; m_impl->cores[1].hasAvolWritten = true; break;
    case 0x792u: m_impl->cores[1].avolR = value; m_impl->cores[1].hasAvolWritten = true; break;
    case 0x794u: m_impl->cores[1].bvolL = value; m_impl->cores[1].hasBvolWritten = true; break;
    case 0x796u: m_impl->cores[1].bvolR = value; m_impl->cores[1].hasBvolWritten = true; break;
    default: break;
    }
}

void PS2AudioBackend::keyOnSpu2Voices(uint32_t voiceMask, bool secondCore)
{
    if ((voiceMask & 0x00FFFFFFu) == 0u)
        return;
    std::lock_guard<std::mutex> lock(m_mutex);
    const uint32_t coreIdx = secondCore ? 1u : 0u;
    for (uint32_t v = 0u; v < kVoicesPerCore; ++v)
    {
        if ((voiceMask & (1u << v)) != 0u)
            m_impl->triggerKeyOn(coreIdx, v);
    }
}

void PS2AudioBackend::keyOffSpu2Voices(uint32_t voiceMask, bool secondCore)
{
    if ((voiceMask & 0x00FFFFFFu) == 0u)
        return;
    std::lock_guard<std::mutex> lock(m_mutex);
    const uint32_t coreIdx = secondCore ? 1u : 0u;
    for (uint32_t v = 0u; v < kVoicesPerCore; ++v)
    {
        if ((voiceMask & (1u << v)) != 0u)
        {
            Spu2Voice &voice = m_impl->cores[coreIdx].voices[v];
            if (voice.active && voice.envPhase != EnvPhase::Off && voice.envPhase != EnvPhase::Release)
            {
                voice.envPhase = EnvPhase::Release;
                voice.envCounter = 0u;
                ++m_impl->keyOffCount;
            }
        }
    }
}

uint32_t PS2AudioBackend::spu2EndxMask(bool secondCore) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_impl->cores[secondCore ? 1u : 0u].endx & 0x00FFFFFFu;
}

void PS2AudioBackend::mixFrames(int16_t *outStereoInterleaved, size_t frameCount)
{
    if (!outStereoInterleaved || frameCount == 0u)
        return;

    std::lock_guard<std::mutex> lock(m_mutex);

    uint32_t lastActiveVoices = 0u;
    for (size_t f = 0u; f < frameCount; ++f)
    {
        // Galois LFSR noise update
        const uint32_t bit = m_impl->noiseLfsr & 1u;
        m_impl->noiseLfsr >>= 1u;
        if (bit)
            m_impl->noiseLfsr ^= 0xD0000001u;

        std::array<float, 2> coreOutL{0.0f, 0.0f};
        std::array<float, 2> coreOutR{0.0f, 0.0f};
        uint32_t frameActive = 0u;

        for (uint32_t c = 0u; c < 2u; ++c)
        {
            Spu2CoreState &core = m_impl->cores[c];
            float sumL = 0.0f;
            float sumR = 0.0f;
            int16_t prevOut = 0;

            const uint32_t mixMaskL = core.hasVmixWritten ? (core.vMixL | core.vMixEL) : 0x00FFFFFFu;
            const uint32_t mixMaskR = core.hasVmixWritten ? (core.vMixR | core.vMixER) : 0x00FFFFFFu;

            for (uint32_t v = 0u; v < kVoicesPerCore; ++v)
            {
                Spu2Voice &voice = core.voices[v];
                if (!voice.active)
                {
                    prevOut = 0;
                    continue;
                }
                ++frameActive;
                const int16_t s = m_impl->stepVoiceSample(c, v, prevOut);
                prevOut = s;
                const float sf = static_cast<float>(s) / 32768.0f;
                const uint32_t vBit = 1u << v;
                if ((mixMaskL & vBit) != 0u)
                    sumL += sf * decodeSpuVol15(voice.volL);
                if ((mixMaskR & vBit) != 0u)
                    sumR += sf * decodeSpuVol15(voice.volR);
            }

            int16_t rawAutoL = 0;
            int16_t rawAutoR = 0;
            if (core.popAutoDmaSample(rawAutoL, rawAutoR))
            {
                const float gL = core.hasBvolWritten ? decodeSpuSigned16Vol(core.bvolL) : 1.0f;
                const float gR = core.hasBvolWritten ? decodeSpuSigned16Vol(core.bvolR) : 1.0f;
                core.lastAutoL = (static_cast<float>(rawAutoL) / 32768.0f) * gL;
                core.lastAutoR = (static_cast<float>(rawAutoR) / 32768.0f) * gR;
                sumL += core.lastAutoL;
                sumR += core.lastAutoR;
            }
            else if (std::fabs(core.lastAutoL) > 1e-5f || std::fabs(core.lastAutoR) > 1e-5f)
            {
                // Smooth exponential decay on AutoDMA underrun prevents harsh clicks/pops
                core.lastAutoL *= 0.992f;
                core.lastAutoR *= 0.992f;
                sumL += core.lastAutoL;
                sumR += core.lastAutoR;
            }
            else
            {
                core.lastAutoL = 0.0f;
                core.lastAutoR = 0.0f;
            }

            const float mL = core.hasMvolWritten ? decodeSpuVol15(core.mvolL) : 1.0f;
            const float mR = core.hasMvolWritten ? decodeSpuVol15(core.mvolR) : 1.0f;
            coreOutL[c] = sumL * mL;
            coreOutR[c] = sumR * mR;
        }

        const float avL = m_impl->cores[1].hasAvolWritten ? decodeSpuSigned16Vol(m_impl->cores[1].avolL) : 1.0f;
        const float avR = m_impl->cores[1].hasAvolWritten ? decodeSpuSigned16Vol(m_impl->cores[1].avolR) : 1.0f;
        const float c1MvolL = m_impl->cores[1].hasMvolWritten ? decodeSpuVol15(m_impl->cores[1].mvolL) : 1.0f;
        const float c1MvolR = m_impl->cores[1].hasMvolWritten ? decodeSpuVol15(m_impl->cores[1].mvolR) : 1.0f;

        float totalL = coreOutL[0] * avL * c1MvolL + coreOutL[1];
        float totalR = coreOutR[0] * avR * c1MvolR + coreOutR[1];

        for (auto it = m_impl->legacyVoices.begin(); it != m_impl->legacyVoices.end();)
        {
            if (!it->active || it->pcm.empty())
            {
                it = m_impl->legacyVoices.erase(it);
                continue;
            }
            const size_t totalFrames = it->pcm.size() / std::max<uint16_t>(it->channels, 1u);
            const size_t idx0 = static_cast<size_t>(it->sampleCursor);
            if (idx0 >= totalFrames)
            {
                it = m_impl->legacyVoices.erase(it);
                continue;
            }
            const size_t idx1 = std::min(idx0 + 1u, totalFrames - 1u);
            const double alpha = it->sampleCursor - static_cast<double>(idx0);
            if (it->channels == 2u)
            {
                const float l0 = static_cast<float>(it->pcm[idx0 * 2u]);
                const float r0 = static_cast<float>(it->pcm[idx0 * 2u + 1u]);
                const float l1 = static_cast<float>(it->pcm[idx1 * 2u]);
                const float r1 = static_cast<float>(it->pcm[idx1 * 2u + 1u]);
                totalL += (static_cast<float>((1.0 - alpha) * l0 + alpha * l1) / 32768.0f) * it->volume;
                totalR += (static_cast<float>((1.0 - alpha) * r0 + alpha * r1) / 32768.0f) * it->volume;
            }
            else
            {
                const float s0 = static_cast<float>(it->pcm[idx0]);
                const float s1 = static_cast<float>(it->pcm[idx1]);
                const float mono = (static_cast<float>((1.0 - alpha) * s0 + alpha * s1) / 32768.0f) * it->volume;
                totalL += mono;
                totalR += mono;
            }
            ++frameActive;
            it->sampleCursor += it->step;
            ++it;
        }

        lastActiveVoices = frameActive;
        // 1-pole DC blocker removes DC offset thumps/clicks when multiple ADPCM voices mix
        const float cleanL = totalL - m_impl->dcPrevInL + 0.995f * m_impl->dcPrevOutL;
        const float cleanR = totalR - m_impl->dcPrevInR + 0.995f * m_impl->dcPrevOutR;
        m_impl->dcPrevInL = totalL;
        m_impl->dcPrevOutL = cleanL;
        m_impl->dcPrevInR = totalR;
        m_impl->dcPrevOutR = cleanR;

        const int16_t outL = softClipFloatToI16(cleanL);
        const int16_t outR = softClipFloatToI16(cleanR);
        outStereoInterleaved[f * 2u] = outL;
        outStereoInterleaved[f * 2u + 1u] = outR;

        if (outL != 0 || outR != 0)
            ++m_impl->nonZeroFrames;
        const int32_t absPeak = std::max(std::abs(static_cast<int32_t>(outL)),
                                         std::abs(static_cast<int32_t>(outR)));
        if (absPeak > m_impl->peakAbsPcm)
            m_impl->peakAbsPcm = absPeak;
        m_impl->sumSquares += static_cast<double>(outL) * static_cast<double>(outL) +
                              static_cast<double>(outR) * static_cast<double>(outR);
    }

    m_impl->activeVoiceCount = lastActiveVoices;
    m_impl->framesMixed += frameCount;
    m_impl->maybePrintStatsUnlocked(false);
}

PS2AudioBackend::AudioTelemetry PS2AudioBackend::telemetry() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    AudioTelemetry t;
    t.framesMixed = m_impl->framesMixed;
    t.nonZeroFrames = m_impl->nonZeroFrames;
    t.keyOnCount = m_impl->keyOnCount;
    t.keyOffCount = m_impl->keyOffCount;
    t.dmaBytes = m_impl->dmaBytes;
    t.autoDmaBytes = m_impl->autoDmaBytes;
    t.activeVoiceCount = m_impl->activeVoiceCount;
    t.peakAbsPcm = m_impl->peakAbsPcm;
    t.rmsPcm = (m_impl->framesMixed > 0u)
                   ? std::sqrt(m_impl->sumSquares / static_cast<double>(m_impl->framesMixed * 2u))
                   : 0.0;
    return t;
}

void PS2AudioBackend::onVagTransfer(const uint8_t *rdram, uint32_t srcAddr, uint32_t sizeBytes)
{
    if (!rdram || sizeBytes < 48)
        return;

    const uint32_t physAddr = srcAddr & PS2_RAM_MASK;
    if (physAddr + sizeBytes > PS2_RAM_SIZE)
        return;

    onVagTransferFromBuffer(rdram + physAddr, sizeBytes, physAddr);
}

void PS2AudioBackend::onVagTransferFromBuffer(const uint8_t *data, uint32_t sizeBytes, uint32_t keyAddr)
{
    if (!data || sizeBytes < 48)
        return;

    std::vector<int16_t> pcm;
    uint32_t sampleRate = 44100;
    uint16_t channels = 1;
    if (!ps2_vag::decode(data, sizeBytes, pcm, sampleRate, channels))
        return;

    const uint32_t physAddr = keyAddr & PS2_RAM_MASK;
    std::lock_guard<std::mutex> lock(m_mutex);
    DecodedSample sample;
    sample.pcm = std::move(pcm);
    sample.sampleRate = sampleRate;
    sample.channels = channels;
    m_sampleBank[physAddr] = sample;
    m_mostRecentSampleKey = physAddr;
    m_loadOrderSamples.push_back(std::move(sample));
    m_loadOrderSampleKeys.push_back(physAddr);
    constexpr size_t kMaxLoadOrderSamples = 512;
    if (m_loadOrderSamples.size() > kMaxLoadOrderSamples)
    {
        m_loadOrderSamples.erase(m_loadOrderSamples.begin());
        m_loadOrderSampleKeys.erase(m_loadOrderSampleKeys.begin());
    }
}

void PS2AudioBackend::onSoundCommand(uint32_t sid, uint32_t rpcNum,
                                     const uint8_t *sendBuf, uint32_t sendSize,
                                     uint8_t *recvBuf, uint32_t recvSize)
{
    (void)recvBuf;
    (void)recvSize;
    constexpr uint32_t kLibsdCmdSetVoice = 0x8010u;
    constexpr uint32_t kSidLibsd = 0x80000701u;
    constexpr uint32_t kSidSpup = 0x53505550u;
    constexpr uint32_t kSidPbgm = 0x5042474du;
    constexpr uint32_t kSidSpuv = 0x53505556u;

    if (sid != kSidLibsd && sid != kSidSpup && sid != kSidPbgm && sid != kSidSpuv)
        return;

    if (sid == kSidLibsd && (rpcNum == kLibsdCmdSetVoice || (rpcNum & 0xFF00u) == 0x8100u) &&
        sendBuf && sendSize >= 20u)
    {
        uint32_t sampleAddr = 0u;
        uint32_t voiceIndex = 0xFFFFFFFFu;
        for (int vo = 4; vo >= 0 && voiceIndex == 0xFFFFFFFFu; vo -= 4)
        {
            if (vo < static_cast<int>(sendSize))
            {
                uint32_t v = 0u;
                std::memcpy(&v, sendBuf + vo, sizeof(v));
                if (v < 24u)
                    voiceIndex = v;
            }
        }
        constexpr uint32_t kMinPlausibleAddr = 0x1000u;
        for (int off = 12; off <= 24 && sampleAddr == 0u; off += 4)
        {
            if (sendSize >= static_cast<uint32_t>(off + 4))
            {
                uint32_t cand = 0u;
                std::memcpy(&cand, sendBuf + off, sizeof(cand));
                if (cand >= kMinPlausibleAddr && (cand <= PS2_RAM_MASK || (cand & ~PS2_RAM_MASK) == 0u))
                    sampleAddr = cand;
            }
        }
        if (sampleAddr == 0u)
            sampleAddr = m_mostRecentSampleKey;

        float pitch = 1.0f;
        if (sendSize >= 12u)
        {
            uint16_t pitchHalf = 0u;
            std::memcpy(&pitchHalf, sendBuf + 8, sizeof(pitchHalf));
            if (pitchHalf != 0u)
                pitch = 4096.0f / static_cast<float>(pitchHalf);
        }
        play(sampleAddr, pitch, 1.0f, voiceIndex);
    }
}

void PS2AudioBackend::startLegacyVoiceUnlocked(uint32_t sampleKey, const DecodedSample &sample,
                                               float pitch, float volume, uint32_t voiceChannel)
{
    if (sample.pcm.empty())
        return;

    const double step = (static_cast<double>(sample.sampleRate) / 48000.0) *
                        static_cast<double>(std::clamp(pitch, 0.05f, 4.0f));
    const float gain = std::clamp(volume, 0.0f, 1.5f);

    if (voiceChannel != 0xFFFFFFFFu)
    {
        for (auto &lv : m_impl->legacyVoices)
        {
            if (lv.voiceChannel == voiceChannel && lv.active)
            {
                lv.step = step;
                lv.volume = gain;
                return;
            }
        }
    }

    constexpr size_t kMaxLegacyVoices = 16u;
    if (m_impl->legacyVoices.size() >= kMaxLegacyVoices)
        m_impl->legacyVoices.erase(m_impl->legacyVoices.begin());

    LegacyVoice lv;
    lv.pcm = sample.pcm;
    lv.channels = std::max<uint16_t>(sample.channels, 1u);
    lv.sampleKey = sampleKey;
    lv.voiceChannel = voiceChannel;
    lv.sampleCursor = 0.0;
    lv.step = step;
    lv.volume = gain;
    lv.active = true;
    m_impl->legacyVoices.push_back(std::move(lv));
}

void PS2AudioBackend::play(uint32_t sampleAddr, float pitch, float volume, uint32_t voiceIndex)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const DecodedSample *sampleToPlay = nullptr;
    uint32_t sampleKey = 0u;

    auto it = m_sampleBank.find(sampleAddr & PS2_RAM_MASK);
    if (it != m_sampleBank.end())
    {
        sampleToPlay = &it->second;
        sampleKey = it->first;
    }
    else if (voiceIndex != 0xFFFFFFFFu &&
             voiceIndex < m_loadOrderSamples.size() &&
             voiceIndex < m_loadOrderSampleKeys.size())
    {
        sampleToPlay = &m_loadOrderSamples[voiceIndex];
        sampleKey = m_loadOrderSampleKeys[voiceIndex];
    }
    else
    {
        it = m_sampleBank.find(m_mostRecentSampleKey);
        if (it == m_sampleBank.end())
            return;
        sampleToPlay = &it->second;
        sampleKey = it->first;
    }
    if (!sampleToPlay || sampleToPlay->pcm.empty())
        return;

    startLegacyVoiceUnlocked(sampleKey, *sampleToPlay, pitch, volume, voiceIndex);
}

void PS2AudioBackend::updateVoice(uint32_t voiceChannel, float pitch, float volume)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto &lv : m_impl->legacyVoices)
    {
        if (lv.voiceChannel == voiceChannel && lv.active)
        {
            lv.volume = std::clamp(volume, 0.0f, 1.5f);
            lv.step = std::clamp(static_cast<double>(pitch), 0.05, 4.0);
            return;
        }
    }
}

void PS2AudioBackend::stop(uint32_t voiceId)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto &lv = m_impl->legacyVoices;
    lv.erase(std::remove_if(lv.begin(), lv.end(),
                            [voiceId](const LegacyVoice &v)
                            { return v.voiceChannel == voiceId || v.sampleKey == voiceId; }),
             lv.end());
}

void PS2AudioBackend::stopAll()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_impl->legacyVoices.clear();
    for (auto &core : m_impl->cores)
    {
        for (auto &v : core.voices)
        {
            v.active = false;
            v.envPhase = EnvPhase::Off;
            v.envLevel = 0;
        }
        core.clearAutoDmaRing();
    }
}

void PS2AudioBackend::setAudioReady(bool ready)
{
#if defined(PLATFORM_VITA)
    std::lock_guard<std::mutex> lock(m_mutex);
    m_audioReady = ready;
#else
    if (ready)
    {
        bool needLoad = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_audioReady = true;
            needLoad = (!m_impl->streamLoaded && IsAudioDeviceReady());
        }
        if (needLoad)
        {
            SetAudioStreamBufferSizeDefault(2048);
            AudioStream loadedStream = LoadAudioStream(48000, 16, 2);
            if (IsAudioStreamValid(loadedStream))
            {
                bool committed = false;
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    if (m_audioReady && !m_impl->streamLoaded)
                    {
                        m_impl->stream = loadedStream;
                        m_impl->streamLoaded = true;
                        committed = true;
                    }
                }
                if (committed)
                {
                    g_activeStreamOwner.store(this, std::memory_order_release);
                    SetAudioStreamCallback(loadedStream, &audioStreamCallback);
                    PlayAudioStream(loadedStream);
                }
                else
                {
                    UnloadAudioStream(loadedStream);
                }
            }
        }
    }
    else
    {
        PS2AudioBackend *expected = this;
        g_activeStreamOwner.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);

        AudioStream streamToUnload{};
        bool needUnload = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_audioReady = false;
            m_impl->maybePrintStatsUnlocked(true);
            if (m_impl->streamLoaded)
            {
                streamToUnload = m_impl->stream;
                m_impl->stream = AudioStream{};
                m_impl->streamLoaded = false;
                needUnload = true;
            }
        }
        if (needUnload)
        {
            StopAudioStream(streamToUnload);
            UnloadAudioStream(streamToUnload);
        }
    }
#endif
}
