#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/gs_gl_frame_bridge.h"
#include "runtime/gs/ps2_gs_common.h"
#include "runtime/gs/ps2_gs_psmct16.h"
#include "runtime/gs/ps2_gs_psmct32.h"
#include "runtime/gs/ps2_gs_psmt4.h"
#include "runtime/gs/ps2_gs_psmt8.h"
#include "runtime/gs/ps2_gs_psmt8.h"
#include "runtime/gs/ps2_gs_memory.h"
#include "ps2_log.h"
#include <atomic>
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <thread>
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#endif
#if defined(__SSE4_1__)
#include <smmintrin.h>
#endif
#if defined(__AVX2__)
#include <immintrin.h>
#endif
#include <type_traits>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <unordered_set>
#include <iostream>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <vector>

using namespace GSInternal;

#if defined(__GNUC__) || defined(__clang__)
#define GS_FORCE_INLINE inline __attribute__((always_inline))
#elif defined(_MSC_VER)
#define GS_FORCE_INLINE __forceinline
#else
#define GS_FORCE_INLINE inline
#endif

namespace
{
    GS_FORCE_INLINE int fastFloorInt(float x) noexcept
    {
#if defined(__SSE4_1__)
        return _mm_cvttss_si32(_mm_floor_ss(_mm_setzero_ps(), _mm_set_ss(x)));
#else
        const int i = static_cast<int>(x);
        return (static_cast<float>(i) > x) ? (i - 1) : i;
#endif
    }

    GS_FORCE_INLINE float fabsQ(float q) noexcept
    {
        return (std::fabs(q) > 1.0e-8f) ? q : 1.0f;
    }

    u16 Rgba8888ToRgba5551(u32 c)
    {
        uint32_t r = ((c >> 0) & 0xFF) >> 3;
        uint32_t g = ((c >> 8) & 0xFF) >> 3;
        uint32_t b = ((c >> 16) & 0xFF) >> 3;
        uint32_t a = ((c >> 24) & 0xFF) >> 7;

        return (r | (g << 5) | (b << 10) | (a << 15));
    }

    u32 Rgba5551ToRgba8888(u16 c)
    {
        u32 r = ((c >> 0) & 0x1F) << 3;
        u32 g = ((c >> 5) & 0x1F) << 3;
        u32 b = ((c >> 10) & 0x1F) << 3;
        u32 a = ((c >> 15) & 0x01) << 7;

        return (r | (g << 8) | (b << 16) | (a << 24));
    }

    u32 pack32(u8 r, u8 g, u8 b, u8 a)
    {
        return static_cast<u32>(r) | (g << 8) | (b << 16) | (a << 24);
    }

    struct BackendVramSeqSlot
    {
        std::atomic<uint64_t> globalSeq{0u};
        std::array<std::atomic<uint64_t>, 512> pageSeq{};
    };

    inline BackendVramSeqSlot s_backendVramSeq[64]{};

    GS_FORCE_INLINE void noteBackendVramMutated(const void *backend) noexcept
    {
        const size_t slot = (reinterpret_cast<uintptr_t>(backend) >> 6u) & 63u;
        s_backendVramSeq[slot].globalSeq.fetch_add(1u, std::memory_order_release);
    }

    GS_FORCE_INLINE void noteBackendVramPages(const void *backend, uint32_t startPage, uint32_t pageCount) noexcept
    {
        if (!backend || pageCount == 0u)
            return;
        const size_t slot = (reinterpret_cast<uintptr_t>(backend) >> 6u) & 63u;
        if (pageCount >= 512u)
        {
            s_backendVramSeq[slot].globalSeq.fetch_add(1u, std::memory_order_release);
            return;
        }
        auto &pages = s_backendVramSeq[slot].pageSeq;
        for (uint32_t i = 0u; i < pageCount; ++i)
            pages[(startPage + i) & 511u].fetch_add(1u, std::memory_order_release);
    }

    GS_FORCE_INLINE uint64_t loadBackendPageRangeHash(const void *backend,
                                                      uint64_t seed,
                                                      uint32_t startPage,
                                                      uint32_t pageCount) noexcept
    {
        const size_t slot = (reinterpret_cast<uintptr_t>(backend) >> 6u) & 63u;
        const auto &pages = s_backendVramSeq[slot].pageSeq;
        uint64_t h = seed;
        const uint32_t clamped = std::min<uint32_t>(pageCount, 512u);
        for (uint32_t i = 0u; i < clamped; ++i)
        {
            const uint32_t p = (startPage + i) & 511u;
            const uint64_t s = pages[p].load(std::memory_order_acquire);
            h ^= (s + 0x9e3779b97f4a7c15ull + (static_cast<uint64_t>(p) << 32u));
            h *= 0xbf58476d1ce4e5b9ull;
            h ^= h >> 31u;
        }
        return h;
    }

    GS_FORCE_INLINE uint64_t loadBackendVramGlobalSeq(const void *backend) noexcept
    {
        const size_t slot = (reinterpret_cast<uintptr_t>(backend) >> 6u) & 63u;
        return s_backendVramSeq[slot].globalSeq.load(std::memory_order_acquire);
    }

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
    GS_FORCE_INLINE __m128i sse2Rgba5551ToRgba8888_4(uint64_t p16_4) noexcept
    {
        const __m128i vZero = _mm_setzero_si128();
        const __m128i p32 = _mm_unpacklo_epi16(_mm_cvtsi64_si128(static_cast<long long>(p16_4)), vZero);
        const __m128i m5 = _mm_set1_epi32(0x1F);
        const __m128i mA = _mm_set1_epi32(0x01);
        const __m128i r = _mm_slli_epi32(_mm_and_si128(p32, m5), 3);
        const __m128i g = _mm_slli_epi32(_mm_and_si128(_mm_srli_epi32(p32, 5), m5), 11);
        const __m128i b = _mm_slli_epi32(_mm_and_si128(_mm_srli_epi32(p32, 10), m5), 19);
        const __m128i a = _mm_slli_epi32(_mm_and_si128(_mm_srli_epi32(p32, 15), mA), 31);
        return _mm_or_si128(_mm_or_si128(r, g), _mm_or_si128(b, a));
    }

    GS_FORCE_INLINE uint64_t sse2Rgba8888ToRgba5551_4(const __m128i rgba4) noexcept
    {
        const __m128i r = _mm_srli_epi32(_mm_and_si128(rgba4, _mm_set1_epi32(0x000000F8)), 3);
        const __m128i g = _mm_srli_epi32(_mm_and_si128(rgba4, _mm_set1_epi32(0x0000F800)), 6);
        const __m128i b = _mm_srli_epi32(_mm_and_si128(rgba4, _mm_set1_epi32(0x00F80000)), 9);
        const __m128i a = _mm_srli_epi32(_mm_and_si128(rgba4, _mm_set1_epi32(static_cast<int>(0x80000000u))), 16);
        const __m128i packed32 = _mm_or_si128(_mm_or_si128(r, g), _mm_or_si128(b, a));
#if defined(__SSE4_1__)
        return static_cast<uint64_t>(_mm_cvtsi128_si64(_mm_packus_epi32(packed32, _mm_setzero_si128())));
#else
        const __m128i shifted = _mm_xor_si128(packed32, _mm_set1_epi32(0x8000));
        const __m128i p16 = _mm_packs_epi32(shifted, shifted);
        const __m128i u16 = _mm_xor_si128(p16, _mm_set1_epi16(static_cast<short>(0x8000u)));
        return static_cast<uint64_t>(_mm_cvtsi128_si64(u16));
#endif
    }
#endif

    uint32_t applyTexa(const GSTexaReg &texa, uint8_t psm, uint32_t texel)
    {
        if (psm == GS_PSM_CT32)
            return texel;

        const uint8_t r = static_cast<uint8_t>(texel & 0xFFu);
        const uint8_t g = static_cast<uint8_t>((texel >> 8) & 0xFFu);
        const uint8_t b = static_cast<uint8_t>((texel >> 16) & 0xFFu);
        const bool rgbZero = r == 0u && g == 0u && b == 0u;
        uint8_t a = static_cast<uint8_t>((texel >> 24) & 0xFFu);

        switch (psm)
        {
        case GS_PSM_CT24:
            a = (texa.aem && rgbZero) ? 0u : texa.ta0;
            break;
        case GS_PSM_CT16:
        case GS_PSM_CT16S:
            if ((a & 0x80u) != 0u)
                a = texa.ta1;
            else
                a = (texa.aem && rgbZero) ? 0u : texa.ta0;
            break;
        default:
            break;
        }

        return (texel & 0x00FFFFFFu) | (static_cast<uint32_t>(a) << 24);
    }

    uint32_t addrPSMCT16Family(uint32_t basePtr, uint32_t width, uint8_t psm, uint32_t x, uint32_t y)
    {
        switch (psm)
        {
        case GS_PSM_CT16:
            return GSPSMCT16::addrPSMCT16(basePtr, width, x, y);
        case GS_PSM_CT16S:
            return GSPSMCT16::addrPSMCT16S(basePtr, width, x, y);
        case GS_PSM_Z16:
            return GSPSMCT16::addrPSMZ16(basePtr, width, x, y);
        case GS_PSM_Z16S:
            return GSPSMCT16::addrPSMZ16S(basePtr, width, x, y);
        default:
            return 0u;
        }
    }

    std::atomic<uint32_t> s_debugPrimitiveCount{0};
    std::atomic<uint32_t> s_debugPixelCount{0};
    std::atomic<uint32_t> s_debugContext1PrimitiveCount{0};
    std::atomic<uint32_t> s_debugFbp150PixelCount{0};
    std::atomic<uint64_t> s_diagEventSequence{0};

    int wrapTextureCoordinate(int coordinate,
                              int textureSize,
                              uint8_t mode,
                              uint16_t regionMin,
                              uint16_t regionMax)
    {
        switch (mode & 0x3u)
        {
        case 0: // REPEAT
            return static_cast<int>(static_cast<uint32_t>(coordinate) & static_cast<uint32_t>(textureSize - 1));
        case 1: // CLAMP
            return clampInt(coordinate, 0, textureSize - 1);
        case 2: // REGION_CLAMP
            return std::min(std::max(coordinate, static_cast<int>(regionMin)), static_cast<int>(regionMax));
        case 3: // REGION_REPEAT
            return static_cast<int>((static_cast<uint32_t>(coordinate) & static_cast<uint32_t>(regionMin)) | static_cast<uint32_t>(regionMax));
        default:
            return coordinate;
        }
    }

    bool passesAlphaTest(uint64_t testReg, uint8_t alpha)
    {
        if ((testReg & 0x1u) == 0u)
            return true;

        const uint8_t atst = static_cast<uint8_t>((testReg >> 1) & 0x7u);
        const uint8_t aref = static_cast<uint8_t>((testReg >> 4) & 0xFFu);

        switch (atst)
        {
        case 0:
            return false;
        case 1:
            return true;
        case 2:
            return alpha < aref;
        case 3:
            return alpha <= aref;
        case 4:
            return alpha == aref;
        case 5:
            return alpha >= aref;
        case 6:
            return alpha > aref;
        case 7:
            return alpha != aref;
        default:
            return true;
        }
    }

    struct PixelWriteMask
    {
        bool writeRgb = true;
        bool writeAlpha = true;
        bool writeDepth = true;

        bool writesFramebuffer() const
        {
            return writeRgb || writeAlpha;
        }

        bool writesAnything() const
        {
            return writesFramebuffer() || writeDepth;
        }
    };

    GS_FORCE_INLINE PixelWriteMask classifyAlphaTest(uint64_t testReg, uint8_t alpha, uint8_t framePsm)
    {
        const bool pass = passesAlphaTest(testReg, alpha);
        if (pass)
            return {};

        // TEST.AFAIL controls what happens when the alpha comparison fails.
        switch (static_cast<uint8_t>((testReg >> 12) & 0x3u))
        {
        case 1: // FB_ONLY
            return {true, true, false};
        case 2: // ZB_ONLY
            return {false, false, true};
        case 3: // RGB_ONLY
            // RGB_ONLY is only distinct for RGBA32. The GS treats it as
            // FB_ONLY for RGB24 and RGBA16 framebuffers.
            if (framePsm == GS_PSM_CT32)
                return {true, false, false};
            return {true, true, false};
        case 0: // KEEP
        default:
            return {false, false, false};
        }
    }

    bool passesDestinationAlphaTest(uint64_t testReg, uint8_t framePsm, uint32_t rawFramebufferPixel)
    {
        const bool date = ((testReg >> 14) & 0x1u) != 0u;
        if (!date)
            return true;

        const bool datm = ((testReg >> 15) & 0x1u) != 0u;
        switch (framePsm)
        {
        case GS_PSM_CT32:
            return (((rawFramebufferPixel >> 31) & 0x1u) != 0u) == datm;
        case GS_PSM_CT16:
        case GS_PSM_CT16S:
            return (((rawFramebufferPixel >> 15) & 0x1u) != 0u) == datm;
        case GS_PSM_CT24:
            // RGB24 has no destination alpha, so DATE always passes.
            return true;
        default:
            return true;
        }
    }

    struct TextureCombineResult
    {
        uint8_t r;
        uint8_t g;
        uint8_t b;
        uint8_t a;
    };

    GS_FORCE_INLINE TextureCombineResult combineTexture(const GSTex0Reg &tex,
                                        uint8_t vr,
                                        uint8_t vg,
                                        uint8_t vb,
                                        uint8_t va,
                                        uint8_t tr,
                                        uint8_t tg,
                                        uint8_t tb,
                                        uint8_t ta)
    {
        const bool textureHasAlpha = tex.tcc != 0u;
        TextureCombineResult out{tr, tg, tb, textureHasAlpha ? ta : va};

        switch (tex.tfx)
        {
        case 0: // MODULATE
            out.r = clampU8((tr * vr) >> 7);
            out.g = clampU8((tg * vg) >> 7);
            out.b = clampU8((tb * vb) >> 7);
            out.a = textureHasAlpha ? clampU8((ta * va) >> 7) : va;
            break;
        case 1: // DECAL
            out.r = tr;
            out.g = tg;
            out.b = tb;
            out.a = textureHasAlpha ? ta : va;
            break;
        case 2: // HIGHLIGHT
            out.r = clampU8(((tr * vr) >> 7) + va);
            out.g = clampU8(((tg * vg) >> 7) + va);
            out.b = clampU8(((tb * vb) >> 7) + va);
            out.a = textureHasAlpha ? clampU8(ta + va) : va;
            break;
        case 3: // HIGHLIGHT2
            out.r = clampU8(((tr * vr) >> 7) + va);
            out.g = clampU8(((tg * vg) >> 7) + va);
            out.b = clampU8(((tb * vb) >> 7) + va);
            out.a = textureHasAlpha ? ta : va;
            break;
        default:
            out.r = tr;
            out.g = tg;
            out.b = tb;
            out.a = textureHasAlpha ? ta : va;
            break;
        }

        return out;
    }

    GS_FORCE_INLINE uint32_t combineTexturePacked32(const GSTex0Reg &tex,
                                                    uint32_t vrgba,
                                                    uint32_t texel) noexcept
    {
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
        if (tex.tfx == 0u)
        {
            const __m128i zero = _mm_setzero_si128();
            const __m128i vt = _mm_unpacklo_epi8(_mm_cvtsi32_si128(static_cast<int>(texel)), zero);
            const __m128i vv = _mm_unpacklo_epi8(_mm_cvtsi32_si128(static_cast<int>(vrgba)), zero);
            const __m128i prod = _mm_srli_epi16(_mm_mullo_epi16(vt, vv), 7);
            const uint32_t mod = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_packus_epi16(prod, zero)));
            return (tex.tcc != 0u) ? mod : ((mod & 0x00FFFFFFu) | (vrgba & 0xFF000000u));
        }
#endif
        const TextureCombineResult out = combineTexture(
            tex,
            static_cast<uint8_t>(vrgba & 0xFFu),
            static_cast<uint8_t>((vrgba >> 8) & 0xFFu),
            static_cast<uint8_t>((vrgba >> 16) & 0xFFu),
            static_cast<uint8_t>((vrgba >> 24) & 0xFFu),
            static_cast<uint8_t>(texel & 0xFFu),
            static_cast<uint8_t>((texel >> 8) & 0xFFu),
            static_cast<uint8_t>((texel >> 16) & 0xFFu),
            static_cast<uint8_t>((texel >> 24) & 0xFFu));
        return pack32(out.r, out.g, out.b, out.a);
    }

    uint32_t swizzleClutIndexCSM1(uint32_t index)
    {
        // CSM1 swaps address bits 3 and 4. Preserve the remaining bits:
        // 16-bit CLUTs expose a ninth address bit through CSA[4].
        return (index & ~0x18u) | ((index & 0x08u) << 1u) | ((index & 0x10u) >> 1u);
    }

    bool isFourBitIndexedPsm(uint8_t psm)
    {
        return psm == GS_PSM_T4 || psm == GS_PSM_T4HL || psm == GS_PSM_T4HH;
    }

    bool isEightBitIndexedPsm(uint8_t psm)
    {
        return psm == GS_PSM_T8 || psm == GS_PSM_T8H;
    }

    inline uint8_t lerpChannel(uint8_t c00, uint8_t c10, uint8_t c01, uint8_t c11, float fx, float fy)
    {
        const float top = static_cast<float>(c00) + (static_cast<float>(c10) - static_cast<float>(c00)) * fx;
        const float bottom = static_cast<float>(c01) + (static_cast<float>(c11) - static_cast<float>(c01)) * fx;
        return clampU8(static_cast<int>(top + (bottom - top) * fy + 0.5f));
    }

    GS_FORCE_INLINE uint32_t lerpRgba4Weights(uint32_t c00, uint32_t c10, uint32_t c01, uint32_t c11, int wfx, int wfy) noexcept
    {
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
        const __m128i zero = _mm_setzero_si128();
        const __m128i half = _mm_set1_epi16(128);
        const __m128i vInvFx = _mm_set1_epi16(static_cast<short>(256 - wfx));
        const __m128i vFx = _mm_set1_epi16(static_cast<short>(wfx));
        const __m128i row01A = _mm_unpacklo_epi32(_mm_cvtsi32_si128(static_cast<int>(c00)),
                                                  _mm_cvtsi32_si128(static_cast<int>(c01)));
        const __m128i row01B = _mm_unpacklo_epi32(_mm_cvtsi32_si128(static_cast<int>(c10)),
                                                  _mm_cvtsi32_si128(static_cast<int>(c11)));
        const __m128i a0 = _mm_unpacklo_epi8(row01A, zero);
        const __m128i a1 = _mm_unpacklo_epi8(row01B, zero);
        const __m128i horiz = _mm_srli_epi16(
            _mm_add_epi16(_mm_add_epi16(_mm_mullo_epi16(a0, vInvFx), _mm_mullo_epi16(a1, vFx)), half), 8);
        const __m128i bot = _mm_srli_si128(horiz, 8);
        const __m128i vInvFy = _mm_set1_epi16(static_cast<short>(256 - wfy));
        const __m128i vFy = _mm_set1_epi16(static_cast<short>(wfy));
        const __m128i mixed = _mm_srli_epi16(
            _mm_add_epi16(_mm_add_epi16(_mm_mullo_epi16(horiz, vInvFy), _mm_mullo_epi16(bot, vFy)), half), 8);
        return static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_packus_epi16(mixed, zero)));
#else
        const float fx = static_cast<float>(wfx) * (1.0f / 256.0f);
        const float fy = static_cast<float>(wfy) * (1.0f / 256.0f);
        const uint8_t r = lerpChannel(static_cast<uint8_t>(c00 & 0xFFu), static_cast<uint8_t>(c10 & 0xFFu),
                                      static_cast<uint8_t>(c01 & 0xFFu), static_cast<uint8_t>(c11 & 0xFFu), fx, fy);
        const uint8_t g = lerpChannel(static_cast<uint8_t>((c00 >> 8) & 0xFFu), static_cast<uint8_t>((c10 >> 8) & 0xFFu),
                                      static_cast<uint8_t>((c01 >> 8) & 0xFFu), static_cast<uint8_t>((c11 >> 8) & 0xFFu), fx, fy);
        const uint8_t b = lerpChannel(static_cast<uint8_t>((c00 >> 16) & 0xFFu), static_cast<uint8_t>((c10 >> 16) & 0xFFu),
                                      static_cast<uint8_t>((c01 >> 16) & 0xFFu), static_cast<uint8_t>((c11 >> 16) & 0xFFu), fx, fy);
        const uint8_t a = lerpChannel(static_cast<uint8_t>((c00 >> 24) & 0xFFu), static_cast<uint8_t>((c10 >> 24) & 0xFFu),
                                      static_cast<uint8_t>((c01 >> 24) & 0xFFu), static_cast<uint8_t>((c11 >> 24) & 0xFFu), fx, fy);
        return pack32(r, g, b, a);
#endif
    }

    GS_FORCE_INLINE uint32_t lerpRgba4(uint32_t c00, uint32_t c10, uint32_t c01, uint32_t c11, float fx, float fy) noexcept
    {
        const int wfx = clampInt(static_cast<int>(fx * 256.0f + 0.5f), 0, 256);
        const int wfy = clampInt(static_cast<int>(fy * 256.0f + 0.5f), 0, 256);
        return lerpRgba4Weights(c00, c10, c01, c11, wfx, wfy);
    }

    inline uint32_t loadU32(const uint8_t *p) noexcept
    {
        uint32_t v;
        std::memcpy(&v, p, sizeof(v));
        return v;
    }

    inline void storeU32(uint8_t *p, uint32_t v) noexcept
    {
        std::memcpy(p, &v, sizeof(v));
    }

    inline uint64_t loadU64(const uint8_t *p) noexcept
    {
        uint64_t v;
        std::memcpy(&v, p, sizeof(v));
        return v;
    }

    inline void storeU64(uint8_t *p, uint64_t v) noexcept
    {
        std::memcpy(p, &v, sizeof(v));
    }

    inline uint16_t loadU16(const uint8_t *p) noexcept
    {
        uint16_t v;
        std::memcpy(&v, p, sizeof(v));
        return v;
    }

    inline void storeU16(uint8_t *p, uint16_t v) noexcept
    {
        std::memcpy(p, &v, sizeof(v));
    }

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
    GS_FORCE_INLINE __m128i sse2MinEpi32(__m128i a, __m128i b) noexcept
    {
        const __m128i m = _mm_cmpgt_epi32(b, a);
        return _mm_or_si128(_mm_and_si128(m, a), _mm_andnot_si128(m, b));
    }

    GS_FORCE_INLINE __m128i sse2MaxEpi32(__m128i a, __m128i b) noexcept
    {
        const __m128i m = _mm_cmpgt_epi32(a, b);
        return _mm_or_si128(_mm_and_si128(m, a), _mm_andnot_si128(m, b));
    }
#endif

    template <uint8_t Mode>
    inline uint32_t wrapCoordFast(int coordinate,
                                  int textureSize,
                                  uint32_t textureMask,
                                  uint16_t regionMin,
                                  uint16_t regionMax) noexcept
    {
        if constexpr (Mode == 0u)
        {
            return static_cast<uint32_t>(coordinate) & textureMask;
        }
        else if constexpr (Mode == 1u)
        {
            return static_cast<uint32_t>(clampInt(coordinate, 0, textureSize - 1));
        }
        else if constexpr (Mode == 2u)
        {
            return static_cast<uint32_t>(
                std::min(std::max(coordinate, static_cast<int>(regionMin)), static_cast<int>(regionMax)));
        }
        else
        {
            return (static_cast<uint32_t>(coordinate) & static_cast<uint32_t>(regionMin)) |
                   static_cast<uint32_t>(regionMax);
        }
    }

    inline uint32_t wrapCoordRuntime(int coordinate,
                                     int textureSize,
                                     uint32_t textureMask,
                                     uint8_t mode,
                                     uint16_t regionMin,
                                     uint16_t regionMax) noexcept
    {
        switch (mode & 0x3u)
        {
        case 0u:
            return static_cast<uint32_t>(coordinate) & textureMask;
        case 1u:
            return static_cast<uint32_t>(clampInt(coordinate, 0, textureSize - 1));
        case 2u:
            return static_cast<uint32_t>(
                std::min(std::max(coordinate, static_cast<int>(regionMin)), static_cast<int>(regionMax)));
        case 3u:
            return (static_cast<uint32_t>(coordinate) & static_cast<uint32_t>(regionMin)) |
                   static_cast<uint32_t>(regionMax);
        default:
            return static_cast<uint32_t>(coordinate);
        }
    }

    struct FastTexSampler
    {
        using SampleFn = uint32_t (*)(FastTexSampler &self, int u, int v) noexcept;
        using SampleRowFn = uint32_t (*)(FastTexSampler &self, int u, uint32_t wv) noexcept;

        const uint8_t *vram = nullptr;
        GSMem::TexturePageCache *cache = nullptr;
        const uint32_t *clut = nullptr;
        uint32_t tbp0 = 0u;
        uint32_t tbw = 1u;
        uint32_t pagesPerRow = 1u;
        int texW = 1;
        int texH = 1;
        uint32_t texWMask = 0u;
        uint32_t texHMask = 0u;
        uint8_t psm = 0u;
        uint8_t wrapU = 0u;
        uint8_t wrapV = 0u;
        uint16_t minU = 0u;
        uint16_t maxU = 0u;
        uint16_t minV = 0u;
        uint16_t maxV = 0u;
        GSTexaReg texa{};
        uint32_t lastPage = 0xFFFFFFFFu;
        const uint8_t *lastPagePtr = nullptr;
        const uint32_t *flatTex = nullptr;
        uint8_t flatWShift = 0u;
        SampleFn sampleFn = nullptr;
        SampleRowFn sampleRowFn = nullptr;
    };

    GS_FORCE_INLINE const uint8_t *resolveCachedTexPage(FastTexSampler &s, uint32_t page) noexcept
    {
        const uint32_t masked = page & (GSMem::TexturePageCache::kPageCount - 1u);
        if (masked != s.lastPage)
        {
            s.lastPage = masked;
            s.lastPagePtr = s.cache->ResolvePage(s.vram, masked);
        }
        return s.lastPagePtr;
    }

    template <uint8_t Psm>
    GS_FORCE_INLINE uint32_t readWrappedTexel(FastTexSampler &s, uint32_t wu, uint32_t wv) noexcept
    {
        if constexpr (Psm == GS_PSM_T4)
        {
            const uint32_t row = (wv >> 7) * s.pagesPerRow;
            const uint32_t col = wu >> 7;
            const uint32_t blockId = GSMem::BlockTableP4[(wv >> 4) & 7u][(wu >> 5) & 3u];
            const uint32_t totalBlock = s.tbp0 + ((row + col) << 5) + blockId;
            const uint8_t *pagePtr = resolveCachedTexPage(s, totalBlock >> 5);
            const uint32_t colPix = GSMem::ColumnTable4[wv & 15u][wu & 31u];
            const uint32_t byteOff = ((totalBlock & 31u) << 8) + (colPix >> 1);
            const uint8_t idx = (pagePtr[byteOff] >> ((colPix & 1u) << 2)) & 0x0Fu;
            return s.clut[idx];
        }
        else if constexpr (Psm == GS_PSM_T8)
        {
            const uint32_t row = (wv >> 6) * s.pagesPerRow;
            const uint32_t col = wu >> 7;
            const uint32_t blockId = GSMem::BlockTableP8[(wv >> 4) & 3u][(wu >> 4) & 7u];
            const uint32_t totalBlock = s.tbp0 + ((row + col) << 5) + blockId;
            const uint8_t *pagePtr = resolveCachedTexPage(s, totalBlock >> 5);
            const uint32_t colPix = GSMem::ColumnTable8[wv & 15u][wu & 15u];
            const uint32_t byteOff = ((totalBlock & 31u) << 8) + colPix;
            return s.clut[pagePtr[byteOff]];
        }
        else if constexpr (Psm == GS_PSM_CT32 || Psm == GS_PSM_CT24 || Psm == GS_PSM_T8H || Psm == GS_PSM_T4HL || Psm == GS_PSM_T4HH)
        {
            const uint32_t row = (wv >> 5) * s.pagesPerRow;
            const uint32_t col = wu >> 6;
            const uint32_t blockId = GSMem::BlockTableC32[(wv >> 3) & 3u][(wu >> 3) & 7u];
            const uint32_t totalBlock = s.tbp0 + ((row + col) << 5) + blockId;
            const uint8_t *pagePtr = resolveCachedTexPage(s, totalBlock >> 5);
            const uint32_t colPix = GSMem::ColumnTable32[wv & 7u][wu & 7u];
            const uint32_t byteOff = ((totalBlock & 31u) << 8) + (colPix << 2);
            if constexpr (Psm == GS_PSM_CT32)
            {
                return loadU32(pagePtr + byteOff);
            }
            else if constexpr (Psm == GS_PSM_CT24)
            {
                return applyTexa(s.texa, GS_PSM_CT24, loadU32(pagePtr + byteOff) & 0x00FFFFFFu);
            }
            else if constexpr (Psm == GS_PSM_T8H)
            {
                return s.clut[pagePtr[byteOff + 3u]];
            }
            else if constexpr (Psm == GS_PSM_T4HL)
            {
                return s.clut[pagePtr[byteOff + 3u] & 0x0Fu];
            }
            else
            {
                return s.clut[pagePtr[byteOff + 3u] >> 4];
            }
        }
        else if constexpr (Psm == GS_PSM_CT16 || Psm == GS_PSM_CT16S)
        {
            const uint32_t row = (wv >> 6) * s.pagesPerRow;
            const uint32_t col = wu >> 6;
            const uint32_t blockId = (Psm == GS_PSM_CT16)
                                         ? GSMem::BlockTableC16[(wv >> 3) & 7u][(wu >> 4) & 3u]
                                         : GSMem::BlockTableC16S[(wv >> 3) & 7u][(wu >> 4) & 3u];
            const uint32_t totalBlock = s.tbp0 + ((row + col) << 5) + blockId;
            const uint8_t *pagePtr = resolveCachedTexPage(s, totalBlock >> 5);
            const uint32_t colPix = GSMem::ColumnTable16[wv & 7u][wu & 15u];
            const uint32_t byteOff = ((totalBlock & 31u) << 8) + (colPix << 1);
            return applyTexa(s.texa, Psm, Rgba5551ToRgba8888(loadU16(pagePtr + byteOff)));
        }
        else
        {
            const u32 out = GSMem::ReadTexture(*s.cache, s.vram, s.psm, s.tbp0, s.tbw, wu, wv);
            switch (s.psm)
            {
            case GS_PSM_Z32:
            case GS_PSM_Z24:
                return applyTexa(s.texa, s.psm, out);
            case GS_PSM_Z16:
            case GS_PSM_Z16S:
                return applyTexa(s.texa, s.psm, Rgba5551ToRgba8888(static_cast<u16>(out)));
            default:
                return 0xFFFF00FFu;
            }
        }
    }

    template <uint8_t Psm, uint8_t WrapTag>
    uint32_t sampleTexelImpl(FastTexSampler &s, int u, int v) noexcept
    {
        uint32_t wu, wv;
        if constexpr (WrapTag == 0u)
        {
            wu = wrapCoordFast<0u>(u, s.texW, s.texWMask, s.minU, s.maxU);
            wv = wrapCoordFast<0u>(v, s.texH, s.texHMask, s.minV, s.maxV);
        }
        else if constexpr (WrapTag == 1u)
        {
            wu = wrapCoordFast<1u>(u, s.texW, s.texWMask, s.minU, s.maxU);
            wv = wrapCoordFast<1u>(v, s.texH, s.texHMask, s.minV, s.maxV);
        }
        else
        {
            wu = wrapCoordRuntime(u, s.texW, s.texWMask, s.wrapU, s.minU, s.maxU);
            wv = wrapCoordRuntime(v, s.texH, s.texHMask, s.wrapV, s.minV, s.maxV);
        }
        return readWrappedTexel<Psm>(s, wu, wv);
    }

    template <uint8_t Psm, uint8_t WrapUTag>
    uint32_t sampleTexelRowImpl(FastTexSampler &s, int u, uint32_t wv) noexcept
    {
        uint32_t wu;
        if constexpr (WrapUTag == 0u)
            wu = wrapCoordFast<0u>(u, s.texW, s.texWMask, s.minU, s.maxU);
        else if constexpr (WrapUTag == 1u)
            wu = wrapCoordFast<1u>(u, s.texW, s.texWMask, s.minU, s.maxU);
        else
            wu = wrapCoordRuntime(u, s.texW, s.texWMask, s.wrapU, s.minU, s.maxU);
        return readWrappedTexel<Psm>(s, wu, wv);
    }

    template <uint8_t Psm>
    inline void bindSamplerPsm(FastTexSampler &s) noexcept
    {
        if (s.wrapU == 0u && s.wrapV == 0u)
            s.sampleFn = &sampleTexelImpl<Psm, 0u>;
        else if (s.wrapU == 1u && s.wrapV == 1u)
            s.sampleFn = &sampleTexelImpl<Psm, 1u>;
        else
            s.sampleFn = &sampleTexelImpl<Psm, 2u>;

        if (s.wrapU == 0u)
            s.sampleRowFn = &sampleTexelRowImpl<Psm, 0u>;
        else if (s.wrapU == 1u)
            s.sampleRowFn = &sampleTexelRowImpl<Psm, 1u>;
        else
            s.sampleRowFn = &sampleTexelRowImpl<Psm, 2u>;
    }

    GS_FORCE_INLINE uint32_t wrapFastCoordInline(int coordinate,
                                                 int textureSize,
                                                 uint32_t textureMask,
                                                 uint8_t mode,
                                                 uint16_t regionMin,
                                                 uint16_t regionMax) noexcept
    {
        if (mode == 0u)
            return static_cast<uint32_t>(coordinate) & textureMask;
        if (mode == 1u)
            return static_cast<uint32_t>(clampInt(coordinate, 0, textureSize - 1));
        return wrapCoordRuntime(coordinate, textureSize, textureMask, mode, regionMin, regionMax);
    }

    GS_FORCE_INLINE uint32_t sampleTexelInline(FastTexSampler &s, int u, int v) noexcept
    {
        const uint32_t wu = wrapFastCoordInline(u, s.texW, s.texWMask, s.wrapU, s.minU, s.maxU);
        const uint32_t wv = wrapFastCoordInline(v, s.texH, s.texHMask, s.wrapV, s.minV, s.maxV);
        if (s.flatTex && wu < static_cast<uint32_t>(s.texW) && wv < static_cast<uint32_t>(s.texH))
            return s.flatTex[(wv << s.flatWShift) | wu];
        switch (s.psm)
        {
        case GS_PSM_T4:
            return readWrappedTexel<GS_PSM_T4>(s, wu, wv);
        case GS_PSM_T8:
            return readWrappedTexel<GS_PSM_T8>(s, wu, wv);
        case GS_PSM_CT32:
            return readWrappedTexel<GS_PSM_CT32>(s, wu, wv);
        case GS_PSM_T8H:
            return readWrappedTexel<GS_PSM_T8H>(s, wu, wv);
        case GS_PSM_CT24:
            return readWrappedTexel<GS_PSM_CT24>(s, wu, wv);
        case GS_PSM_CT16:
            return readWrappedTexel<GS_PSM_CT16>(s, wu, wv);
        default:
            return s.sampleFn(s, u, v);
        }
    }

    GS_FORCE_INLINE uint32_t sampleTexelRowInline(FastTexSampler &s, int u, uint32_t wv) noexcept
    {
        const uint32_t wu = wrapFastCoordInline(u, s.texW, s.texWMask, s.wrapU, s.minU, s.maxU);
        if (s.flatTex && wu < static_cast<uint32_t>(s.texW) && wv < static_cast<uint32_t>(s.texH))
            return s.flatTex[(wv << s.flatWShift) | wu];
        switch (s.psm)
        {
        case GS_PSM_T4:
            return readWrappedTexel<GS_PSM_T4>(s, wu, wv);
        case GS_PSM_T8:
            return readWrappedTexel<GS_PSM_T8>(s, wu, wv);
        case GS_PSM_CT32:
            return readWrappedTexel<GS_PSM_CT32>(s, wu, wv);
        case GS_PSM_T8H:
            return readWrappedTexel<GS_PSM_T8H>(s, wu, wv);
        case GS_PSM_CT24:
            return readWrappedTexel<GS_PSM_CT24>(s, wu, wv);
        case GS_PSM_CT16:
            return readWrappedTexel<GS_PSM_CT16>(s, wu, wv);
        default:
            return s.sampleRowFn(s, u, wv);
        }
    }

    template <uint8_t Psm>
    GS_FORCE_INLINE void fetchBilinearCornersPsm(FastTexSampler &s,
                                                 uint32_t wu0,
                                                 uint32_t wu1,
                                                 uint32_t wv0,
                                                 uint32_t wv1,
                                                 bool shiftRight,
                                                 bool shiftLeft,
                                                 uint32_t &c00,
                                                 uint32_t &c10,
                                                 uint32_t &c01,
                                                 uint32_t &c11) noexcept
    {
        if (shiftRight)
        {
            c00 = c10;
            c01 = c11;
            c10 = readWrappedTexel<Psm>(s, wu1, wv0);
            c11 = readWrappedTexel<Psm>(s, wu1, wv1);
        }
        else if (shiftLeft)
        {
            c10 = c00;
            c11 = c01;
            c00 = readWrappedTexel<Psm>(s, wu0, wv0);
            c01 = readWrappedTexel<Psm>(s, wu0, wv1);
        }
        else
        {
            c00 = readWrappedTexel<Psm>(s, wu0, wv0);
            c10 = readWrappedTexel<Psm>(s, wu1, wv0);
            c01 = readWrappedTexel<Psm>(s, wu0, wv1);
            c11 = readWrappedTexel<Psm>(s, wu1, wv1);
        }
    }

    GS_FORCE_INLINE void sampleBilinearCornersInline(FastTexSampler &s,
                                                     int u0,
                                                     int v0i,
                                                     int &lastBiU0,
                                                     int &lastBiV0,
                                                     uint32_t &c00,
                                                     uint32_t &c10,
                                                     uint32_t &c01,
                                                     uint32_t &c11,
                                                     bool &biUniform) noexcept
    {
        const bool shiftRight = (v0i == lastBiV0 && u0 == lastBiU0 + 1);
        const bool shiftLeft = (!shiftRight && v0i == lastBiV0 && u0 == lastBiU0 - 1);
        uint32_t wu0, wu1, wv0, wv1;
        if (s.wrapU <= 1u && s.wrapV <= 1u &&
            u0 >= 0 && (u0 + 1) < s.texW &&
            v0i >= 0 && (v0i + 1) < s.texH)
        {
            wu0 = static_cast<uint32_t>(u0);
            wu1 = wu0 + 1u;
            wv0 = static_cast<uint32_t>(v0i);
            wv1 = wv0 + 1u;
        }
        else if (s.wrapU == 0u && s.wrapV == 0u)
        {
            wu0 = static_cast<uint32_t>(u0) & s.texWMask;
            wu1 = static_cast<uint32_t>(u0 + 1) & s.texWMask;
            wv0 = static_cast<uint32_t>(v0i) & s.texHMask;
            wv1 = static_cast<uint32_t>(v0i + 1) & s.texHMask;
        }
        else
        {
            wu0 = wrapFastCoordInline(u0, s.texW, s.texWMask, s.wrapU, s.minU, s.maxU);
            wu1 = wrapFastCoordInline(u0 + 1, s.texW, s.texWMask, s.wrapU, s.minU, s.maxU);
            wv0 = wrapFastCoordInline(v0i, s.texH, s.texHMask, s.wrapV, s.minV, s.maxV);
            wv1 = wrapFastCoordInline(v0i + 1, s.texH, s.texHMask, s.wrapV, s.minV, s.maxV);
        }
        if (s.flatTex &&
            wu0 < static_cast<uint32_t>(s.texW) && wu1 < static_cast<uint32_t>(s.texW) &&
            wv0 < static_cast<uint32_t>(s.texH) && wv1 < static_cast<uint32_t>(s.texH))
        {
            const uint32_t *const r0 = s.flatTex + (wv0 << s.flatWShift);
            const uint32_t *const r1 = s.flatTex + (wv1 << s.flatWShift);
            if (shiftRight)
            {
                c00 = c10;
                c01 = c11;
                c10 = r0[wu1];
                c11 = r1[wu1];
            }
            else if (shiftLeft)
            {
                c10 = c00;
                c11 = c01;
                c00 = r0[wu0];
                c01 = r1[wu0];
            }
            else
            {
                c00 = r0[wu0];
                c10 = r0[wu1];
                c01 = r1[wu0];
                c11 = r1[wu1];
            }
            lastBiU0 = u0;
            lastBiV0 = v0i;
            biUniform = (c00 == c10 && c00 == c01 && c00 == c11);
            return;
        }
        switch (s.psm)
        {
        case GS_PSM_T4:
            fetchBilinearCornersPsm<GS_PSM_T4>(s, wu0, wu1, wv0, wv1, shiftRight, shiftLeft, c00, c10, c01, c11);
            break;
        case GS_PSM_T8:
            fetchBilinearCornersPsm<GS_PSM_T8>(s, wu0, wu1, wv0, wv1, shiftRight, shiftLeft, c00, c10, c01, c11);
            break;
        case GS_PSM_CT32:
            fetchBilinearCornersPsm<GS_PSM_CT32>(s, wu0, wu1, wv0, wv1, shiftRight, shiftLeft, c00, c10, c01, c11);
            break;
        case GS_PSM_T8H:
            fetchBilinearCornersPsm<GS_PSM_T8H>(s, wu0, wu1, wv0, wv1, shiftRight, shiftLeft, c00, c10, c01, c11);
            break;
        case GS_PSM_CT24:
            fetchBilinearCornersPsm<GS_PSM_CT24>(s, wu0, wu1, wv0, wv1, shiftRight, shiftLeft, c00, c10, c01, c11);
            break;
        case GS_PSM_CT16:
            fetchBilinearCornersPsm<GS_PSM_CT16>(s, wu0, wu1, wv0, wv1, shiftRight, shiftLeft, c00, c10, c01, c11);
            break;
        default:
            if (shiftRight)
            {
                c00 = c10;
                c01 = c11;
                c10 = s.sampleFn(s, u0 + 1, v0i);
                c11 = s.sampleFn(s, u0 + 1, v0i + 1);
            }
            else if (shiftLeft)
            {
                c10 = c00;
                c11 = c01;
                c00 = s.sampleFn(s, u0, v0i);
                c01 = s.sampleFn(s, u0, v0i + 1);
            }
            else
            {
                c00 = s.sampleFn(s, u0, v0i);
                c10 = s.sampleFn(s, u0 + 1, v0i);
                c01 = s.sampleFn(s, u0, v0i + 1);
                c11 = s.sampleFn(s, u0 + 1, v0i + 1);
            }
            break;
        }
        lastBiU0 = u0;
        lastBiV0 = v0i;
        biUniform = (c00 == c10 && c00 == c01 && c00 == c11);
    }

    inline FastTexSampler makeFastTexSampler(const GSDrawState &state,
                                             const uint8_t *vram,
                                             GSMem::TexturePageCache *cache,
                                             const uint32_t *clut,
                                             const uint32_t *flatTex = nullptr,
                                             uint8_t flatWShift = 0u) noexcept
    {
        const auto &ctx = state.context;
        const auto &tex = ctx.tex0;
        const uint64_t clamp = ctx.clamp;
        FastTexSampler s{};
        s.vram = vram;
        s.cache = cache;
        s.clut = clut;
        s.flatTex = flatTex;
        s.flatWShift = flatWShift;
        s.tbp0 = tex.tbp0;
        s.tbw = tex.tbw;
        const bool widePage = (tex.psm == GS_PSM_T4 || tex.psm == GS_PSM_T8);
        s.pagesPerRow = widePage ? ((tex.tbw >= 2u) ? (static_cast<uint32_t>(tex.tbw) >> 1) : 1u)
                                 : ((tex.tbw >= 1u) ? static_cast<uint32_t>(tex.tbw) : 1u);
        s.texW = std::max<int>(1, state.textureWidth);
        s.texH = std::max<int>(1, state.textureHeight);
        s.texWMask = static_cast<uint32_t>(s.texW - 1);
        s.texHMask = static_cast<uint32_t>(s.texH - 1);
        s.psm = tex.psm;
        s.wrapU = static_cast<uint8_t>(clamp & 0x3u);
        s.wrapV = static_cast<uint8_t>((clamp >> 2) & 0x3u);
        s.minU = static_cast<uint16_t>((clamp >> 4) & 0x3FFu);
        s.maxU = static_cast<uint16_t>((clamp >> 14) & 0x3FFu);
        s.minV = static_cast<uint16_t>((clamp >> 24) & 0x3FFu);
        s.maxV = static_cast<uint16_t>((clamp >> 34) & 0x3FFu);
        s.texa = state.texa;

        switch (tex.psm)
        {
        case GS_PSM_T4:
            bindSamplerPsm<GS_PSM_T4>(s);
            break;
        case GS_PSM_T8:
            bindSamplerPsm<GS_PSM_T8>(s);
            break;
        case GS_PSM_CT32:
            bindSamplerPsm<GS_PSM_CT32>(s);
            break;
        case GS_PSM_CT24:
            bindSamplerPsm<GS_PSM_CT24>(s);
            break;
        case GS_PSM_CT16:
            bindSamplerPsm<GS_PSM_CT16>(s);
            break;
        case GS_PSM_CT16S:
            bindSamplerPsm<GS_PSM_CT16S>(s);
            break;
        case GS_PSM_T8H:
            bindSamplerPsm<GS_PSM_T8H>(s);
            break;
        case GS_PSM_T4HL:
            bindSamplerPsm<GS_PSM_T4HL>(s);
            break;
        case GS_PSM_T4HH:
            bindSamplerPsm<GS_PSM_T4HH>(s);
            break;
        default:
            bindSamplerPsm<0xFFu>(s);
            break;
        }
        return s;
    }

    struct FastTargetContext
    {
        uint8_t *vram = nullptr;
        uint32_t fbBasePage = 0u;
        uint32_t zBasePage = 0u;
        uint32_t fbw = 1u;
        uint8_t fpsm = GS_PSM_CT32;
        uint8_t zpsm = GS_PSM_Z32;
        uint32_t ztestMethod = 1u;
        bool useDirectFb = false;
        bool fbIs16 = false;
        bool fbIs24 = false;
        bool fbIsZFormat = false;
        bool fbWriteMaskedOut = false;
        bool zHasTest = false;
        bool zWriteEnabled = false;
        bool zIs16 = false;
        bool alphaTestEffective = false;
        bool alphaAlwaysFailKeep = false;
        bool canDoEarlyZ = false;
        bool dateEnabled = false;
        bool datm = false;
        bool fastOpaqueWrite = false;
        bool alphaBlendEnabled = false;
        bool pabe = false;
        bool forceFba = false;
        bool fge = false;
        bool diagPixelProbe = false;
        uint8_t fogR = 0u;
        uint8_t fogG = 0u;
        uint8_t fogB = 0u;
        uint32_t fbmsk = 0u;
        uint64_t testReg = 0ull;
        uint8_t asel = 0u;
        uint8_t bsel = 0u;
        uint8_t csel = 0u;
        uint8_t dsel = 0u;
        uint8_t alphaFix = 0u;
        const GSMem::C32PageLookupTable *tableFb32 = nullptr;
        const GSMem::C16PageLookupTable *tableFb16 = nullptr;
        const GSMem::Z32PageLookupTableT *tableZ32 = nullptr;
        const GSMem::Z16PageLookupTable *tableZ16 = nullptr;
        const GSMem::Z16SPageLookupTable *tableZ16S = nullptr;
    };

    inline uint32_t readZAtPtr(uint8_t zpsm, const uint8_t *zPx) noexcept
    {
        if (zpsm == GS_PSM_Z32)
            return loadU32(zPx);
        if (zpsm == GS_PSM_Z24)
            return loadU32(zPx) & 0x00FFFFFFu;
        return loadU16(zPx);
    }

    inline void writeZAtPtr(uint8_t zpsm, uint8_t *zPx, uint32_t iz) noexcept
    {
        if (zpsm == GS_PSM_Z32)
        {
            storeU32(zPx, iz);
        }
        else if (zpsm == GS_PSM_Z24)
        {
            const uint32_t oldZ = loadU32(zPx);
            storeU32(zPx, (oldZ & 0xFF000000u) | (iz & 0x00FFFFFFu));
        }
        else
        {
            storeU16(zPx, static_cast<uint16_t>(iz));
        }
    }

    GS_FORCE_INLINE void writeFbDirectAtPtr(const FastTargetContext &tgt,
                                            uint8_t *fbPx,
                                            uint32_t pixel,
                                            bool haveOldRaw,
                                            uint32_t oldRaw) noexcept
    {
        if (tgt.fbIs16)
        {
            storeU16(fbPx, Rgba8888ToRgba5551(pixel));
        }
        else if (!tgt.fbIs24)
        {
            storeU32(fbPx, pixel);
        }
        else
        {
            const uint32_t cur = haveOldRaw ? oldRaw : loadU32(fbPx);
            storeU32(fbPx, (cur & 0xFF000000u) | (pixel & 0x00FFFFFFu));
        }
    }

    inline uint32_t decodeZTestMethod(uint64_t testReg) noexcept
    {
        // PS2 GS treats ZTE=0 as depth test disabled (always passes).
        if ((testReg & (1ull << 16)) == 0ull)
            return 1u;
        return static_cast<uint32_t>((testReg >> 17) & 3u);
    }

    inline bool zTestPass(uint32_t ztestMethod, uint32_t iz, uint32_t storedZ) noexcept
    {
        return (ztestMethod == 2u) ? (iz >= storedZ) : (iz > storedZ);
    }

    GS_FORCE_INLINE void emitFragmentFast(const FastTargetContext &tgt,
                                 uint8_t *fbPx,
                                 uint8_t *zPx,
                                 bool zAlreadyPassed,
                                 uint8_t r,
                                 uint8_t g,
                                 uint8_t b,
                                 uint8_t a,
                                 uint32_t iz) noexcept
    {
        const PixelWriteMask writeMask = tgt.alphaTestEffective
                                             ? classifyAlphaTest(tgt.testReg, a, tgt.fpsm)
                                             : PixelWriteMask{};
        if (tgt.alphaTestEffective && !writeMask.writesAnything())
            return;

        uint32_t rawFb = 0u;
        bool haveRawFb = false;
        if (tgt.dateEnabled)
        {
            rawFb = tgt.fbIs16 ? static_cast<uint32_t>(loadU16(fbPx)) : loadU32(fbPx);
            haveRawFb = true;
            const uint32_t bitShift = tgt.fbIs16 ? 15u : 31u;
            if ((((rawFb >> bitShift) & 1u) != 0u) != tgt.datm)
                return;
        }

        if (!zAlreadyPassed && tgt.zHasTest)
        {
            const uint32_t storedZ = readZAtPtr(tgt.zpsm, zPx);
            if (!zTestPass(tgt.ztestMethod, iz, storedZ))
                return;
        }

        if (writeMask.writesFramebuffer() && !tgt.fbWriteMaskedOut)
        {
            const bool preserveDestAlpha = writeMask.writeRgb && !writeMask.writeAlpha && tgt.fpsm == GS_PSM_CT32;
            const bool needFbRead = tgt.alphaBlendEnabled || tgt.fbmsk != 0u || preserveDestAlpha || tgt.fbIs24;
            uint32_t fbrgba = 0u;
            if (needFbRead)
            {
                if (!haveRawFb)
                {
                    rawFb = tgt.fbIs16 ? static_cast<uint32_t>(loadU16(fbPx)) : loadU32(fbPx);
                    haveRawFb = true;
                }
                if (tgt.fbIs16)
                    fbrgba = Rgba5551ToRgba8888(static_cast<uint16_t>(rawFb));
                else if (tgt.fpsm == GS_PSM_CT24)
                    fbrgba = (rawFb & 0x00FFFFFFu) | 0x80000000u;
                else if (tgt.fpsm == GS_PSM_Z24)
                    fbrgba = rawFb & 0x00FFFFFFu;
                else
                    fbrgba = rawFb;
            }

            if (tgt.alphaBlendEnabled && !(tgt.pabe && (a & 0x80u) == 0u))
            {
                const int dr = static_cast<int>(fbrgba & 0xFFu);
                const int dg = static_cast<int>((fbrgba >> 8) & 0xFFu);
                const int db = static_cast<int>((fbrgba >> 16) & 0xFFu);
                const int da = static_cast<int>((fbrgba >> 24) & 0xFFu);
                const int cAlpha = (tgt.csel == 0u) ? static_cast<int>(a)
                                                    : (tgt.csel == 1u) ? da
                                                                       : static_cast<int>(tgt.alphaFix);
                auto pickRGB = [](uint8_t sel, int cs, int cd) noexcept -> int
                {
                    if (sel == 0u)
                        return cs;
                    if (sel == 1u)
                        return cd;
                    return 0;
                };
                const int sr = static_cast<int>(r);
                const int sg = static_cast<int>(g);
                const int sb = static_cast<int>(b);
                r = clampU8((((pickRGB(tgt.asel, sr, dr) - pickRGB(tgt.bsel, sr, dr)) * cAlpha) >> 7) + pickRGB(tgt.dsel, sr, dr));
                g = clampU8((((pickRGB(tgt.asel, sg, dg) - pickRGB(tgt.bsel, sg, dg)) * cAlpha) >> 7) + pickRGB(tgt.dsel, sg, dg));
                b = clampU8((((pickRGB(tgt.asel, sb, db) - pickRGB(tgt.bsel, sb, db)) * cAlpha) >> 7) + pickRGB(tgt.dsel, sb, db));
            }

            if (writeMask.writeAlpha && tgt.forceFba)
                a = static_cast<uint8_t>(a | 0x80u);

            uint32_t pixel = pack32(r, g, b, a);
            if (tgt.fbmsk != 0u)
                pixel = (pixel & ~tgt.fbmsk) | (fbrgba & tgt.fbmsk);
            if (preserveDestAlpha)
                pixel = (pixel & 0x00FFFFFFu) | (fbrgba & 0xFF000000u);

            writeFbDirectAtPtr(tgt, fbPx, pixel, haveRawFb, rawFb);
        }

        if (writeMask.writeDepth && tgt.zWriteEnabled)
        {
            writeZAtPtr(tgt.zpsm, zPx, iz);
        }
    }

    GS_FORCE_INLINE void applyFogRgb(uint8_t &r, uint8_t &g, uint8_t &b, uint8_t fog, const FastTargetContext &tgt) noexcept
    {
        const uint32_t inverseFog = 255u - fog;
        r = static_cast<uint8_t>(((static_cast<uint32_t>(fog) * r) >> 8) + ((inverseFog * tgt.fogR) >> 8));
        g = static_cast<uint8_t>(((static_cast<uint32_t>(fog) * g) >> 8) + ((inverseFog * tgt.fogG) >> 8));
        b = static_cast<uint8_t>(((static_cast<uint32_t>(fog) * b) >> 8) + ((inverseFog * tgt.fogB) >> 8));
    }

    inline FastTargetContext makeFastTargetContext(const GSDrawState &state, uint8_t *vram, bool allowDirectFb, bool diagPixelProbe) noexcept
    {
        const auto &ctx = state.context;
        FastTargetContext t{};
        t.vram = vram;
        t.fbBasePage = ctx.frame.fbp;
        t.zBasePage = ctx.zbuf.zbp;
        t.fbw = std::max<uint32_t>(ctx.frame.fbw, 1u);
        t.fpsm = ctx.frame.psm;
        t.zpsm = ctx.zbuf.psm;
        t.ztestMethod = decodeZTestMethod(ctx.test);
        t.zHasTest = (t.ztestMethod == 2u || t.ztestMethod == 3u);
        t.zWriteEnabled = !ctx.zbuf.zmask;
        t.zIs16 = (t.zpsm == GS_PSM_Z16 || t.zpsm == GS_PSM_Z16S);
        const bool zSupported = (!t.zHasTest && !t.zWriteEnabled) ||
                                (t.zpsm == GS_PSM_Z32 || t.zpsm == GS_PSM_Z24 || t.zIs16);
        t.fbIs16 = (t.fpsm == GS_PSM_CT16 || t.fpsm == GS_PSM_CT16S ||
                    t.fpsm == GS_PSM_Z16 || t.fpsm == GS_PSM_Z16S);
        t.fbIs24 = (t.fpsm == GS_PSM_CT24 || t.fpsm == GS_PSM_Z24);
        t.fbIsZFormat = (t.fpsm == GS_PSM_Z32 || t.fpsm == GS_PSM_Z24 ||
                         t.fpsm == GS_PSM_Z16 || t.fpsm == GS_PSM_Z16S);
        const bool fbSupported = (t.fpsm == GS_PSM_CT32 || t.fpsm == GS_PSM_CT24 ||
                                  t.fpsm == GS_PSM_CT16 || t.fpsm == GS_PSM_CT16S ||
                                  t.fpsm == GS_PSM_Z32 || t.fpsm == GS_PSM_Z24 ||
                                  t.fpsm == GS_PSM_Z16 || t.fpsm == GS_PSM_Z16S);
        t.diagPixelProbe = diagPixelProbe;
        t.useDirectFb = allowDirectFb && (vram != nullptr) && !t.diagPixelProbe &&
                        fbSupported && zSupported;

        const bool ate = (ctx.test & 1u) != 0u;
        const uint8_t atst = static_cast<uint8_t>((ctx.test >> 1) & 7u);
        const uint8_t afail = static_cast<uint8_t>((ctx.test >> 12) & 3u);
        t.alphaTestEffective = ate && (atst != 1u);
        t.alphaAlwaysFailKeep = ate && (atst == 0u) && (afail == 0u);
        t.canDoEarlyZ = !t.alphaTestEffective && t.zHasTest;
        t.dateEnabled = ((ctx.test >> 14) & 1u) != 0u &&
                        (t.fpsm == GS_PSM_CT32 || t.fpsm == GS_PSM_CT16 || t.fpsm == GS_PSM_CT16S);
        t.datm = ((ctx.test >> 15) & 1u) != 0u;
        t.alphaBlendEnabled = state.prim.abe;
        t.pabe = state.pabe;
        t.forceFba = (ctx.fba & 0x1ull) != 0ull && t.fpsm != GS_PSM_CT24;
        t.fge = state.prim.fge;
        t.fogR = state.fogR;
        t.fogG = state.fogG;
        t.fogB = state.fogB;
        t.fbmsk = ctx.frame.fbmsk;
        t.fbWriteMaskedOut = (t.fbmsk == 0xFFFFFFFFu) ||
                             (t.fbIs24 && (t.fbmsk & 0x00FFFFFFu) == 0x00FFFFFFu);
        t.testReg = ctx.test;
        t.asel = static_cast<uint8_t>(ctx.alpha & 3u);
        t.bsel = static_cast<uint8_t>((ctx.alpha >> 2) & 3u);
        t.csel = static_cast<uint8_t>((ctx.alpha >> 4) & 3u);
        t.dsel = static_cast<uint8_t>((ctx.alpha >> 6) & 3u);
        t.alphaFix = static_cast<uint8_t>((ctx.alpha >> 32) & 0xFFu);
        t.fastOpaqueWrite = t.useDirectFb &&
                            !t.alphaTestEffective && !t.dateEnabled && !t.alphaBlendEnabled &&
                            (t.fbmsk == 0u || t.fbWriteMaskedOut);
        t.tableFb32 = (t.fpsm == GS_PSM_Z32 || t.fpsm == GS_PSM_Z24)
                          ? &GSMem::GetPageTableZ32()
                          : &GSMem::GetPageTableC32();
        if (t.fpsm == GS_PSM_CT16)
            t.tableFb16 = &GSMem::GetPageTableC16();
        else if (t.fpsm == GS_PSM_CT16S)
            t.tableFb16 = &GSMem::GetPageTableC16S();
        else if (t.fpsm == GS_PSM_Z16)
            t.tableFb16 = &GSMem::GetPageTableZ16();
        else if (t.fpsm == GS_PSM_Z16S)
            t.tableFb16 = &GSMem::GetPageTableZ16S();
        if (t.zpsm == GS_PSM_Z32 || t.zpsm == GS_PSM_Z24)
            t.tableZ32 = &GSMem::GetPageTableZ32();
        else if (t.zpsm == GS_PSM_Z16)
            t.tableZ16 = &GSMem::GetPageTableZ16();
        else if (t.zpsm == GS_PSM_Z16S)
            t.tableZ16S = &GSMem::GetPageTableZ16S();
        return t;
    }

    inline const uint16_t *getFbRowOffsets(const FastTargetContext &tgt, int y, uint32_t &outFbPageRow) noexcept
    {
        if (tgt.fbIs16)
        {
            outFbPageRow = tgt.fbBasePage + (static_cast<uint32_t>(y) >> 6) * tgt.fbw;
            return (*tgt.tableFb16)[0][static_cast<uint32_t>(y) & 63u].data();
        }
        outFbPageRow = tgt.fbBasePage + (static_cast<uint32_t>(y) >> 5) * tgt.fbw;
        return (*tgt.tableFb32)[0][static_cast<uint32_t>(y) & 31u].data();
    }

    GS_FORCE_INLINE uint8_t *fbPxAt(uint8_t *fbPagePtr, const uint16_t *fbRowOff, int x, bool fbIs16) noexcept
    {
        const uint32_t idx = static_cast<uint32_t>(fbRowOff[static_cast<uint32_t>(x) & 63u]);
        return fbPagePtr + (fbIs16 ? (idx << 1) : (idx << 2));
    }

    inline const uint16_t *getZRowOffsets(const FastTargetContext &tgt, int y, uint32_t &outZPageRow) noexcept
    {
        if (!tgt.zHasTest && !tgt.zWriteEnabled)
        {
            outZPageRow = 0u;
            return nullptr;
        }
        if (tgt.zIs16)
        {
            outZPageRow = tgt.zBasePage + (static_cast<uint32_t>(y) >> 6) * tgt.fbw;
            return (tgt.zpsm == GS_PSM_Z16)
                       ? (*tgt.tableZ16)[0][static_cast<uint32_t>(y) & 63u].data()
                       : (*tgt.tableZ16S)[0][static_cast<uint32_t>(y) & 63u].data();
        }
        outZPageRow = tgt.zBasePage + (static_cast<uint32_t>(y) >> 5) * tgt.fbw;
        return (*tgt.tableZ32)[0][static_cast<uint32_t>(y) & 31u].data();
    }

    GS_FORCE_INLINE uint8_t *zPxAt(uint8_t *zPagePtr, const uint16_t *zRowOff, int x, bool zIs16) noexcept
    {
        const uint32_t idx = static_cast<uint32_t>(zRowOff[static_cast<uint32_t>(x) & 63u]);
        return zPagePtr + (zIs16 ? (idx << 1) : (idx << 2));
    }

    inline bool is16BitPageFormat(uint8_t psm) noexcept
    {
        return psm == GS_PSM_CT16 || psm == GS_PSM_CT16S ||
               psm == GS_PSM_Z16 || psm == GS_PSM_Z16S;
    }

    inline void computeFbPageRange(uint32_t basePage,
                                   uint32_t fbw,
                                   uint8_t psm,
                                   int minY,
                                   int maxY,
                                   uint32_t &outStart,
                                   uint32_t &outEnd) noexcept
    {
        const uint32_t effBw = std::max<uint32_t>(1u, fbw);
        const uint32_t y0 = static_cast<uint32_t>(std::max(0, minY));
        const uint32_t y1 = static_cast<uint32_t>(std::max(static_cast<int>(y0), maxY));
        const uint32_t row0 = is16BitPageFormat(psm) ? (y0 >> 6u) : (y0 >> 5u);
        const uint32_t row1 = is16BitPageFormat(psm) ? (y1 >> 6u) : (y1 >> 5u);
        outStart = basePage + row0 * effBw;
        outEnd = basePage + (row1 + 1u) * effBw;
    }

    GS_FORCE_INLINE void noteBackendVramFbRange(const void *backend,
                                                uint32_t basePage,
                                                uint32_t fbw,
                                                uint8_t psm,
                                                int minY,
                                                int maxY) noexcept
    {
        uint32_t start = 0u, end = 0u;
        computeFbPageRange(basePage, fbw, psm, minY, maxY, start, end);
        noteBackendVramPages(backend, start, (end > start) ? (end - start) : 1u);
    }

    GS_FORCE_INLINE uint64_t mixBackendFbPageSeq(const void *backend,
                                                 uint64_t seed,
                                                 uint32_t basePage,
                                                 uint32_t fbw,
                                                 uint8_t psm,
                                                 int maxY) noexcept
    {
        uint32_t start = 0u, end = 0u;
        computeFbPageRange(basePage, fbw, psm, 0, maxY, start, end);
        return loadBackendPageRangeHash(backend, seed, start, (end > start) ? (end - start) : 1u);
    }

    struct TexPageLayout
    {
        uint32_t basePage = 0u;
        uint32_t rowStridePages = 1u;
        uint32_t colsUsed = 1u;
        uint32_t rowsUsed = 1u;
    };

    inline TexPageLayout computeTexPageLayout(const GSTex0Reg &tex,
                                              int textureWidth,
                                              int textureHeight) noexcept
    {
        TexPageLayout layout{};
        layout.basePage = tex.tbp0 >> 5u;
        const uint32_t tw = static_cast<uint32_t>(std::max<int>(1, textureWidth));
        const uint32_t th = static_cast<uint32_t>(std::max<int>(1, textureHeight));
        if (tex.psm == GS_PSM_T4)
        {
            layout.rowStridePages = std::max<uint32_t>(1u, static_cast<uint32_t>(tex.tbw) >> 1u);
            layout.colsUsed = std::max<uint32_t>(1u, (tw + 127u) >> 7u);
            layout.rowsUsed = std::max<uint32_t>(1u, (th + 127u) >> 7u);
        }
        else if (tex.psm == GS_PSM_T8)
        {
            layout.rowStridePages = std::max<uint32_t>(1u, static_cast<uint32_t>(tex.tbw) >> 1u);
            layout.colsUsed = std::max<uint32_t>(1u, (tw + 127u) >> 7u);
            layout.rowsUsed = std::max<uint32_t>(1u, (th + 63u) >> 6u);
        }
        else if (is16BitPageFormat(tex.psm))
        {
            layout.rowStridePages = std::max<uint32_t>(1u, tex.tbw);
            layout.colsUsed = std::max<uint32_t>(1u, (tw + 63u) >> 6u);
            layout.rowsUsed = std::max<uint32_t>(1u, (th + 63u) >> 6u);
        }
        else
        {
            layout.rowStridePages = std::max<uint32_t>(1u, tex.tbw);
            layout.colsUsed = std::max<uint32_t>(1u, (tw + 63u) >> 6u);
            layout.rowsUsed = std::max<uint32_t>(1u, (th + 31u) >> 5u);
        }
        if ((tex.tbp0 & 31u) != 0u)
            ++layout.colsUsed;
        if (layout.rowsUsed > 1u && layout.colsUsed >= layout.rowStridePages)
        {
            layout.colsUsed = (layout.rowsUsed - 1u) * layout.rowStridePages + layout.colsUsed;
            layout.rowsUsed = 1u;
        }
        return layout;
    }

    inline void computeTexPageRange(const GSTex0Reg &tex,
                                    int textureWidth,
                                    int textureHeight,
                                    uint32_t &outStart,
                                    uint32_t &outCount) noexcept
    {
        const TexPageLayout tl = computeTexPageLayout(tex, textureWidth, textureHeight);
        outStart = tl.basePage;
        const uint32_t span = (tl.rowsUsed - 1u) * tl.rowStridePages + tl.colsUsed;
        outCount = std::min<uint32_t>(512u, std::max<uint32_t>(1u, span));
    }

    inline void computeRectPageRange(uint32_t bpBlock,
                                     uint32_t bw,
                                     uint8_t psm,
                                     uint32_t x0,
                                     uint32_t y0,
                                     uint32_t w,
                                     uint32_t h,
                                     uint32_t &outStart,
                                     uint32_t &outCount) noexcept
    {
        const uint32_t effW = std::max<uint32_t>(1u, w);
        const uint32_t effH = std::max<uint32_t>(1u, h);
        const uint32_t x1 = x0 + effW - 1u;
        const uint32_t y1 = y0 + effH - 1u;
        const uint32_t effBw = std::max<uint32_t>(1u, bw);
        uint32_t pagesPerRow, row0, row1, col0, col1;
        if (psm == GS_PSM_T4)
        {
            pagesPerRow = std::max<uint32_t>(1u, effBw >> 1u);
            row0 = y0 >> 7u;
            row1 = y1 >> 7u;
            col0 = x0 >> 7u;
            col1 = x1 >> 7u;
        }
        else if (psm == GS_PSM_T8)
        {
            pagesPerRow = std::max<uint32_t>(1u, effBw >> 1u);
            row0 = y0 >> 6u;
            row1 = y1 >> 6u;
            col0 = x0 >> 7u;
            col1 = x1 >> 7u;
        }
        else if (is16BitPageFormat(psm))
        {
            pagesPerRow = effBw;
            row0 = y0 >> 6u;
            row1 = y1 >> 6u;
            col0 = x0 >> 6u;
            col1 = x1 >> 6u;
        }
        else
        {
            pagesPerRow = effBw;
            row0 = y0 >> 5u;
            row1 = y1 >> 5u;
            col0 = x0 >> 6u;
            col1 = x1 >> 6u;
        }
        outStart = (bpBlock >> 5u) + row0 * pagesPerRow + col0;
        uint32_t span = (row1 - row0) * pagesPerRow + (col1 - col0) + 1u;
        if ((bpBlock & 31u) != 0u)
            span += pagesPerRow + 1u;
        outCount = std::min<uint32_t>(512u, std::max<uint32_t>(1u, span));
    }

    inline bool pageInWrappedRange(uint32_t page, uint32_t start, uint32_t end) noexcept
    {
        if (end <= start)
            return false;
        const uint32_t span = end - start;
        if (span >= 512u)
            return true;
        const uint32_t s = start & 511u;
        const uint32_t e = s + span;
        const uint32_t p = page & 511u;
        return (e <= 512u) ? (p >= s && p < e) : (p >= s || p < (e - 512u));
    }

    inline bool texOverlapsTargetPages(const GSDrawState &state,
                                       uint32_t fbPage,
                                       uint32_t fbw,
                                       uint8_t fpsm,
                                       bool hasFbWrite,
                                       int fbMinY,
                                       int fbMaxY,
                                       bool hasZWrite,
                                       uint32_t zPage,
                                       uint8_t zpsm,
                                       int zMinY,
                                       int zMaxY,
                                       int effTexH = -1) noexcept
    {
        if (!state.prim.tme || (!hasFbWrite && !hasZWrite))
            return false;
        uint32_t fbStart = 0u, fbEnd = 0u;
        if (hasFbWrite)
            computeFbPageRange(fbPage, fbw, fpsm, fbMinY, fbMaxY, fbStart, fbEnd);
        uint32_t zStart = 0u, zEnd = 0u;
        if (hasZWrite)
            computeFbPageRange(zPage, fbw, zpsm, zMinY, zMaxY, zStart, zEnd);

        auto rangeOverlaps = [](uint32_t rowStart, uint32_t rowEnd, uint32_t start, uint32_t end) noexcept -> bool
        {
            if (end <= start)
                return false;
            if (end - start >= 512u)
                return true;
            const uint32_t endHi = std::min<uint32_t>(end, 512u);
            if (rowStart < endHi && rowEnd > start)
                return true;
            if (end > 512u)
            {
                const uint32_t wrapEnd = end - 512u;
                if (rowStart < wrapEnd && rowEnd > 0u)
                    return true;
            }
            return false;
        };

        const int th = (effTexH > 0) ? std::min<int>(effTexH, static_cast<int>(state.textureHeight)) : static_cast<int>(state.textureHeight);
        const TexPageLayout tl = computeTexPageLayout(state.context.tex0, state.textureWidth, th);
        uint32_t visited = 0u;
        for (uint32_t py = 0u; py < tl.rowsUsed && visited < 512u; ++py)
        {
            const uint32_t rowStart = (tl.basePage + py * tl.rowStridePages) & 511u;
            const uint32_t rowSpan = std::min(tl.colsUsed, 512u - visited);
            const uint32_t rowEnd = rowStart + rowSpan;
            if (rowEnd > 512u)
            {
                const uint32_t wrapRowEnd = rowEnd - 512u;
                if ((hasFbWrite && (rangeOverlaps(rowStart, 512u, fbStart, fbEnd) || rangeOverlaps(0u, wrapRowEnd, fbStart, fbEnd))) ||
                    (hasZWrite && (rangeOverlaps(rowStart, 512u, zStart, zEnd) || rangeOverlaps(0u, wrapRowEnd, zStart, zEnd))))
                    return true;
            }
            else
            {
                if ((hasFbWrite && rangeOverlaps(rowStart, rowEnd, fbStart, fbEnd)) ||
                    (hasZWrite && rangeOverlaps(rowStart, rowEnd, zStart, zEnd)))
                    return true;
            }
            visited += rowSpan;
        }
        return false;
    }

    inline bool gsDrawStateSameForBatch(const GSDrawState &a, const GSDrawState &b) noexcept
    {
        return a.prim.type == b.prim.type &&
               a.prim.iip == b.prim.iip &&
               a.prim.tme == b.prim.tme &&
               a.prim.fge == b.prim.fge &&
               a.prim.abe == b.prim.abe &&
               a.prim.aa1 == b.prim.aa1 &&
               a.prim.fst == b.prim.fst &&
               a.prim.ctxt == b.prim.ctxt &&
               a.prim.fix == b.prim.fix &&
               a.context.frame.fbp == b.context.frame.fbp &&
               a.context.frame.fbw == b.context.frame.fbw &&
               a.context.frame.psm == b.context.frame.psm &&
               a.context.frame.fbmsk == b.context.frame.fbmsk &&
               a.context.zbuf.zbp == b.context.zbuf.zbp &&
               a.context.zbuf.psm == b.context.zbuf.psm &&
               a.context.zbuf.zmask == b.context.zbuf.zmask &&
               a.context.tex0.tbp0 == b.context.tex0.tbp0 &&
               a.context.tex0.tbw == b.context.tex0.tbw &&
               a.context.tex0.psm == b.context.tex0.psm &&
               a.context.tex0.tw == b.context.tex0.tw &&
               a.context.tex0.th == b.context.tex0.th &&
               a.context.tex0.tcc == b.context.tex0.tcc &&
               a.context.tex0.tfx == b.context.tex0.tfx &&
               a.context.tex0.cbp == b.context.tex0.cbp &&
               a.context.tex0.cpsm == b.context.tex0.cpsm &&
               a.context.tex0.csm == b.context.tex0.csm &&
               a.context.tex0.csa == b.context.tex0.csa &&
               a.context.clamp == b.context.clamp &&
               a.context.alpha == b.context.alpha &&
               a.context.test == b.context.test &&
               a.context.fba == b.context.fba &&
               a.context.xyoffset.ofx == b.context.xyoffset.ofx &&
               a.context.xyoffset.ofy == b.context.xyoffset.ofy &&
               a.context.scissor.x0 == b.context.scissor.x0 &&
               a.context.scissor.x1 == b.context.scissor.x1 &&
               a.context.scissor.y0 == b.context.scissor.y0 &&
               a.context.scissor.y1 == b.context.scissor.y1 &&
               a.texa.ta0 == b.texa.ta0 &&
               a.texa.ta1 == b.texa.ta1 &&
               a.texa.aem == b.texa.aem &&
               a.pabe == b.pabe &&
               a.fogR == b.fogR &&
               a.fogG == b.fogG &&
               a.fogB == b.fogB &&
               a.linearFilter == b.linearFilter &&
               a.textureWidth == b.textureWidth &&
               a.textureHeight == b.textureHeight;
    }
}

namespace
{
    static constexpr uint32_t kDefaultDisplayWidth = 640u;
    static constexpr uint32_t kDefaultDisplayHeight = 448u;
    static constexpr uint32_t kHostFrameWidth = 640u;
    static constexpr uint32_t kHostFrameHeight = 512u;


    struct GsEnvConfig
    {
        bool hasDisplayHeight = false;
        uint32_t displayHeight = kDefaultDisplayHeight;
        bool channelShuffleHle = true;
        bool hasRaceFrameFbp = false;
        uint32_t raceFrameFbp = 241u;
        bool hasShuffleHeight = false;
        uint32_t shuffleHeight = 256u;
        bool doubleSourceShuffle = true;
        bool clutDiag = false;
        bool clutRaw = false;
        bool passSummary = false;
        bool textureContentDiag = false;
        bool gsDiag = false;
        bool compositeDiag = false;
        bool raceDiag = false;
        uint32_t raceDiagFbp = 160u;
        bool zeroClutDirect = false;
        bool raceTopDiag = false;
        bool transferDiag = false;
        bool dumpUpload = false;
        bool raceFrameFallback = false;
        uint64_t raceMinVsync = 0u;
        bool raceSnapshotFallback = false;
        bool raceHudOverlay = false;
        bool raceHudDiag = false;
        bool raceShuffleLut = false;
        bool hasForceDisplayFbp = false;
        uint16_t forceDisplayFbp = 0u;
        bool hasForceDisplayPsm = false;
        uint8_t forceDisplayPsm = GS_PSM_CT24;
        bool hasForceDisplayFbw = false;
        uint8_t forceDisplayFbw = 10u;
        bool doubleSourcePresent = true;
        bool allowSparseContextFallback = false;
        bool preferPrecomposite = false;
        bool eagerCacheInvalidate = false;
        bool perfDiag = false;
        bool targetMaterialDiag = false;

        GsEnvConfig()
        {
            if (const char *v = std::getenv("GT3_GS_DISPLAY_HEIGHT"))
            {
                hasDisplayHeight = true;
                displayHeight = static_cast<uint32_t>(std::strtoul(v, nullptr, 0));
            }
            channelShuffleHle = (std::getenv("GT3_GS_NO_CHANNEL_SHUFFLE_HLE") == nullptr);
            if (const char *v = std::getenv("GT3_GS_RACE_FRAME_FBP"))
            {
                hasRaceFrameFbp = true;
                raceFrameFbp = static_cast<uint32_t>(std::strtoul(v, nullptr, 0));
            }
            if (const char *v = std::getenv("GT3_GS_SHUFFLE_HEIGHT"))
            {
                hasShuffleHeight = true;
                shuffleHeight = static_cast<uint32_t>(std::strtoul(v, nullptr, 0));
            }
            doubleSourceShuffle = (std::getenv("GT3_GS_NO_DOUBLE_SOURCE_LINES") == nullptr);
            clutDiag = (std::getenv("GT3_GS_CLUT_DIAG") != nullptr);
            clutRaw = (std::getenv("GT3_GS_CLUT_RAW") != nullptr);
            passSummary = (std::getenv("GT3_GS_PASS_SUMMARY") != nullptr);
            textureContentDiag = (std::getenv("GT3_GS_TEXTURE_CONTENT_DIAG") != nullptr);
            gsDiag = (std::getenv("GT3_GS_DIAG") != nullptr);
            compositeDiag = (std::getenv("GT3_GS_COMPOSITE_DIAG") != nullptr);
            raceDiag = (std::getenv("GT3_GS_RACE_DIAG") != nullptr);
            if (const char *v = std::getenv("GT3_GS_RACE_DIAG_FBP"))
                raceDiagFbp = static_cast<uint32_t>(std::strtoul(v, nullptr, 0));
            zeroClutDirect = (std::getenv("GT3_GS_ZERO_CLUT_DIRECT") != nullptr);
            raceTopDiag = (std::getenv("GT3_GS_RACE_TOP_DIAG") != nullptr);
            transferDiag = (std::getenv("GT3_GS_TRANSFER_DIAG") != nullptr);
            dumpUpload = (std::getenv("GT3_GS_DUMP_UPLOAD") != nullptr);
            raceFrameFallback = (std::getenv("GT3_GS_RACE_FRAME_FALLBACK") != nullptr);
            if (const char *v = std::getenv("GT3_GS_RACE_FBP241_MIN_VSYNC"))
                raceMinVsync = std::strtoull(v, nullptr, 0);
            raceSnapshotFallback = (std::getenv("GT3_GS_RACE_SNAPSHOT_FALLBACK") != nullptr);
            // A slot is captured before subsequent scene rendering mutates the
            // front buffer. Byte differences therefore contain both HUD writes
            // and a newer 3D frame; treating every difference as HUD corrupts
            // the lower half of the presented race. Keep this incomplete delta
            // compositor opt-in until HUD writes are tracked explicitly.
            raceHudOverlay = std::getenv("GT3_GS_RACE_HUD_OVERLAY") != nullptr &&
                             std::getenv("GT3_GS_NO_RACE_HUD_OVERLAY") == nullptr;
            raceHudDiag = std::getenv("GT3_GS_RACE_HUD_DIAG") != nullptr;
            // The fallback presents the preserved pre-shuffle FBP 241 scene.
            // Reapplying the channel-shuffle CLUT here recolors an already valid
            // scene (for example RGB 0,8,68 becomes green/purple). Keep that
            // experimental transform opt-in until the exact GT3 shuffle LUT
            // semantics are implemented.
            raceShuffleLut = std::getenv("GT3_GS_RACE_SHUFFLE_LUT") != nullptr &&
                             std::getenv("GT3_GS_NO_RACE_SHUFFLE_LUT") == nullptr;
            if (const char *v = std::getenv("GT3_GS_FORCE_DISPLAY_FBP"))
            {
                hasForceDisplayFbp = true;
                forceDisplayFbp = static_cast<uint16_t>(std::strtoul(v, nullptr, 0));
            }
            if (const char *v = std::getenv("GT3_GS_FORCE_DISPLAY_PSM"))
            {
                hasForceDisplayPsm = true;
                forceDisplayPsm = static_cast<uint8_t>(std::strtoul(v, nullptr, 0));
            }
            if (const char *v = std::getenv("GT3_GS_FORCE_DISPLAY_FBW"))
            {
                hasForceDisplayFbw = true;
                forceDisplayFbw = static_cast<uint8_t>(std::strtoul(v, nullptr, 0));
            }
            doubleSourcePresent = (std::getenv("GT3_GS_NO_DOUBLE_SOURCE_PRESENT") == nullptr);
            allowSparseContextFallback = (std::getenv("PS2_GS_ALLOW_SPARSE_CONTEXT_FALLBACK") != nullptr);
            preferPrecomposite = (std::getenv("GT3_GS_PREFER_PRECOMPOSITE") != nullptr);
            eagerCacheInvalidate = (std::getenv("GT3_GS_EAGER_CACHE_INVALIDATE") != nullptr);
            perfDiag = (std::getenv("GT3_GS_PERF_DIAG") != nullptr);
            targetMaterialDiag = (std::getenv("GT3_GS_TARGET_MATERIAL_DIAG") != nullptr);
        }
    };

    const GsEnvConfig &gsEnv()
    {
        static const GsEnvConfig s_cfg{};
        return s_cfg;
    }

    struct RaceDisplaySlot
    {
        uint32_t fbp = 0xFFFFFFFFu;
        bool valid = false;
        bool clutValid = false;
        bool sceneComplete = false;
        bool published = false;
        bool wasActiveFrontAtShuffle = false;
        uint32_t shuffleHeight = 256u;
        uint32_t sceneHeight = 512u;
        uint32_t sceneNonBlack = 0u;
        uint32_t sceneTriBatches = 0u;
        uint32_t hudDrawCount = 0u;
        uint64_t sequence = 0u;
        std::vector<uint32_t> sceneRgb;
        std::vector<uint32_t> postShuffleRgb;
        std::vector<uint32_t> hudRgb;
        std::vector<uint8_t> hudMask;
    };

    struct RaceBackendState
    {
        std::array<RaceDisplaySlot, 2> stagingSlots{};
        std::array<RaceDisplaySlot, 2> publishedSlots{};
        uint32_t activeSceneFbp = 0u;
        uint32_t activeSceneTriBatches = 0u;
        uint32_t lastPresentedTargetFbp = 0xFFFFFFFFu;
        uint64_t nonShuffleDrawsAtLastFlip = 0u;
        uint64_t nonShuffleDrawsAtLastVsync = 0u;
        uint64_t nonShuffleResolvesAtLastFlip = 0u;
        uint64_t nonShuffleResolvesAtLastVsync = 0u;
        bool seenNonShuffleResolveSinceT8h = false;
        uint64_t lastPresentVsync = ~0ull;
        uint32_t flipsWithoutShuffle = 0u;
        uint32_t singleBufferFramesWithoutShuffle = 0u;
        uint32_t vsyncsWithoutShuffle = 0u;
    };

    std::mutex s_raceBackendMutex;
    // Protected by s_raceBackendMutex. A presentation thread may outlive a
    // backend or its reset, so published generations must span both.
    uint64_t s_raceSlotGeneration = 0u;
    std::unordered_map<const GSCpuBackend *, RaceBackendState> s_raceBackendStates;

    struct GsPerfRaceCounters
    {
        std::atomic<uint64_t> shuffleCalls{0};
        std::atomic<uint64_t> shuffleComplete{0};
        std::atomic<uint64_t> shuffleSkippedNonFirst{0};
        std::atomic<uint64_t> t8hSpriteCalls{0};
        std::atomic<uint64_t> publishCalls{0};
        std::atomic<uint64_t> invalidateCalls{0};
        std::atomic<uint64_t> presentRaceHits{0};
        std::atomic<uint64_t> presentCachedHits{0};
        std::atomic<uint64_t> presentOtherHits{0};
        std::atomic<uint64_t> lastPublishedSeq{0};
        std::atomic<uint64_t> lastPresentedSeq{0};
        std::atomic<uint32_t> lastPublishedFbp{0};
        std::atomic<uint32_t> lastPublishedHudDraws{0};
        std::atomic<uint32_t> lastShuffleTriBatches{0};
        std::atomic<uint32_t> lastShuffleNonBlack{0};
        std::atomic<uint32_t> lastOtherFbp{0};
    };
    GsPerfRaceCounters g_gsPerfRaceCounters;

    void publishRaceSlotUnlocked(RaceBackendState &state, RaceDisplaySlot &candidate, const char *reason)
    {
        if (!candidate.valid || !candidate.sceneComplete)
            return;
        if (candidate.fbp != 0u && candidate.fbp != 160u)
            return;
        auto &dst = state.publishedSlots[candidate.fbp == 160u ? 1u : 0u];
        if (candidate.published && candidate.hudDrawCount == dst.hudDrawCount)
            return;
        candidate.published = true;
        dst = candidate;
        dst.published = true;
        dst.valid = true;
        dst.sequence = ++s_raceSlotGeneration;
        if (gsEnv().perfDiag)
        {
            g_gsPerfRaceCounters.publishCalls.fetch_add(1u, std::memory_order_relaxed);
            g_gsPerfRaceCounters.lastPublishedSeq.store(dst.sequence, std::memory_order_relaxed);
            g_gsPerfRaceCounters.lastPublishedFbp.store(dst.fbp, std::memory_order_relaxed);
            g_gsPerfRaceCounters.lastPublishedHudDraws.store(dst.hudDrawCount, std::memory_order_relaxed);
        }

        static uint32_t s_publishLogCount = 0u;
        if (gsEnv().raceHudDiag || gsEnv().gsDiag)
        {
            if (s_publishLogCount < 64u)
            {
                ++s_publishLogCount;
                std::cerr << "[GT3-GS-RACE-PUBLISH] seq=" << dst.sequence
                          << " reason=" << (reason ? reason : "unknown")
                          << " fbp=" << dst.fbp
                          << " triBatches=" << dst.sceneTriBatches
                          << " sceneNonBlack=" << dst.sceneNonBlack
                          << " hudDraws=" << dst.hudDrawCount << "\n";
            }
        }
    }

    void clearAllRaceSlotsUnlocked(RaceBackendState &state)
    {
        for (auto &slot : state.stagingSlots)
        {
            slot.valid = false;
            slot.sceneComplete = false;
            slot.published = false;
            slot.sequence = 0u;
        }
        for (auto &slot : state.publishedSlots)
        {
            slot.valid = false;
            slot.sceneComplete = false;
            slot.published = false;
            slot.sequence = 0u;
        }
        state.activeSceneTriBatches = 0u;
        state.nonShuffleDrawsAtLastFlip = 0u;
        state.nonShuffleDrawsAtLastVsync = 0u;
        state.nonShuffleResolvesAtLastFlip = 0u;
        state.nonShuffleResolvesAtLastVsync = 0u;
        state.seenNonShuffleResolveSinceT8h = false;
        state.flipsWithoutShuffle = 0u;
        state.singleBufferFramesWithoutShuffle = 0u;
        state.vsyncsWithoutShuffle = 0u;
    }

    void resetRaceBackendState(const GSCpuBackend *backend)
    {
        if (!gsEnv().raceFrameFallback)
            return;
        std::lock_guard<std::mutex> lock(s_raceBackendMutex);
        auto it = s_raceBackendStates.find(backend);
        if (it != s_raceBackendStates.end())
        {
            clearAllRaceSlotsUnlocked(it->second);
            it->second.activeSceneFbp = 0u;
            it->second.lastPresentedTargetFbp = 0xFFFFFFFFu;
            it->second.lastPresentVsync = ~0ull;
        }
    }

    bool invalidateRaceSlot(const GSCpuBackend *backend, uint32_t fbp)
    {
        if (!gsEnv().raceFrameFallback)
            return false;
        if (fbp != 0u && fbp != 160u)
            return false;
        std::lock_guard<std::mutex> lock(s_raceBackendMutex);
        auto it = s_raceBackendStates.find(backend);
        if (it == s_raceBackendStates.end())
            return false;
        auto &state = it->second;
        const bool hadValidState = state.publishedSlots[0].valid ||
                                   state.publishedSlots[1].valid ||
                                   state.stagingSlots[0].valid ||
                                   state.stagingSlots[1].valid;
        const size_t idx = (fbp == 160u) ? 1u : 0u;
        state.stagingSlots[idx].valid = false;
        state.stagingSlots[idx].sceneComplete = false;
        state.stagingSlots[idx].published = false;
        state.publishedSlots[idx].valid = false;
        state.publishedSlots[idx].sceneComplete = false;
        state.publishedSlots[idx].published = false;
        state.publishedSlots[idx].sequence = 0u;
        const bool allCleared = (!state.publishedSlots[0].valid && !state.publishedSlots[1].valid) ||
                                (state.lastPresentedTargetFbp == fbp);
        if (hadValidState && allCleared)
        {
            if (gsEnv().perfDiag)
            {
                g_gsPerfRaceCounters.invalidateCalls.fetch_add(1u, std::memory_order_relaxed);
                std::cerr << "[GT3-RACE-INV] fbp=" << fbp << " activeTri=" << state.activeSceneTriBatches << "\n";
            }
            clearAllRaceSlotsUnlocked(state);
            return true;
        }
        return false;
    }

    thread_local RaceDisplaySlot s_presentRaceSlot;
    thread_local bool s_presentRaceSlotValid = false;
    thread_local RaceDisplaySlot *s_activeRaceHudSlot = nullptr;
    thread_local bool s_activeRaceHudSlotModified = false;
    thread_local uint32_t s_activeRaceHudPixels = 0u;
    thread_local int s_activeRaceHudMinX = 640;
    thread_local int s_activeRaceHudMinY = 512;
    thread_local int s_activeRaceHudMaxX = -1;
    thread_local int s_activeRaceHudMaxY = -1;

    uint16_t encodeFramePixelPSMCT16(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
    {
        return static_cast<uint16_t>(((r >> 3) & 0x1Fu) |
                                     (((g >> 3) & 0x1Fu) << 5) |
                                     (((b >> 3) & 0x1Fu) << 10) |
                                     ((a >= 0x40u) ? 0x8000u : 0u));
    }

    void decodeDisplayMetrics(uint64_t display64,
                              bool interlacedFrameMode,
                              bool allowDoubleSource,
                              uint32_t &outWidth,
                              uint32_t &outHeight,
                              uint32_t &outSourceHeight)
    {
        const uint32_t dw = static_cast<uint32_t>((display64 >> 32) & 0x0FFFu);
        const uint32_t dh = static_cast<uint32_t>((display64 >> 44) & 0x07FFu);
        const uint32_t magh = static_cast<uint32_t>((display64 >> 23) & 0x0Fu);
        const uint32_t magv = static_cast<uint32_t>((display64 >> 27) & 0x03u);

        const uint32_t decodedWidth = (dw + 1u) / (magh + 1u);
        const uint32_t rawHeight = dh + 1u;
        const bool validDimensions = (decodedWidth >= 64u && rawHeight >= 64u);
        outWidth = validDimensions ? decodedWidth : kDefaultDisplayWidth;
        outHeight = validDimensions ? rawHeight : kDefaultDisplayHeight;
        outWidth = std::min<uint32_t>(outWidth, kHostFrameWidth);
        const auto &cfg = gsEnv();
        if (cfg.hasDisplayHeight)
        {
            outHeight = std::min<uint32_t>(outHeight, std::clamp<uint32_t>(cfg.displayHeight, 1u, kHostFrameHeight));
        }
        else if (outHeight > 480u)
        {
            // GT3 PAL CRT2 programs dh=511 (512 lines) over a 448-line active raster;
            // keep <=480 display heights intact while clamping >480 overscan to 448.
            outHeight = kDefaultDisplayHeight;
        }

        // In interlaced frame mode (INT=1, FFMD=1) or MAGV>0, each framebuffer
        // row feeds multiple display scanlines. Derive the source raster height
        // before vertical clamping so PAL 256->448 and NTSC 224->448 map cleanly.
        const uint32_t frameDoubler = (interlacedFrameMode && allowDoubleSource) ? 2u : 1u;
        const uint32_t verticalDivisor = (magv + 1u) * frameDoubler;
        if (verticalDivisor > 1u)
        {
            const uint32_t effectiveRawHeight = validDimensions ? rawHeight : outHeight;
            outSourceHeight = std::max<uint32_t>(1u, effectiveRawHeight / verticalDivisor);
        }
        else
        {
            outSourceHeight = outHeight;
        }
    }

    void decodeDisplaySize(uint64_t display64, uint32_t &outWidth, uint32_t &outHeight)
    {
        uint32_t ignoredSourceHeight = 0u;
        decodeDisplayMetrics(display64, false, false, outWidth, outHeight, ignoredSourceHeight);
    }

    GSFrameReg decodeDisplayFrame(uint64_t dispfb64)
    {
        GSFrameReg frame{};
        frame.fbp = static_cast<uint32_t>(dispfb64 & 0x1FFu);
        frame.fbw = static_cast<uint32_t>((dispfb64 >> 9) & 0x3Fu);
        frame.psm = static_cast<uint8_t>((dispfb64 >> 15) & 0x1Fu);
        return frame;
    }

    struct GSDisplayReadOrigin
    {
        uint32_t x = 0u;
        uint32_t y = 0u;
    };

    GSDisplayReadOrigin decodeDisplayReadOrigin(uint64_t dispfb64)
    {
        return {
            static_cast<uint32_t>((dispfb64 >> 32) & 0x7FFu),
            static_cast<uint32_t>((dispfb64 >> 43) & 0x7FFu)};
    }

    bool hasDisplaySetup(uint64_t display64, const GSFrameReg &frame)
    {
        const uint32_t dw = static_cast<uint32_t>((display64 >> 32) & 0x0FFFu);
        const uint32_t dh = static_cast<uint32_t>((display64 >> 44) & 0x07FFu);
        const uint32_t magh = static_cast<uint32_t>((display64 >> 23) & 0x0Fu);
        return frame.fbw != 0u || dw != 0u || dh != 0u || magh != 0u;
    }

    struct GSPmodeState
    {
        bool enableCrt1 = false;
        bool enableCrt2 = false;
        bool mmod = false;
        bool amod = false;
        bool slbg = false;
        uint8_t alp = 0u;
    };

    GSPmodeState decodePmode(uint64_t pmode64)
    {
        return {
            (pmode64 & 0x1ull) != 0ull,
            (pmode64 & 0x2ull) != 0ull,
            ((pmode64 >> 5) & 0x1ull) != 0ull,
            ((pmode64 >> 6) & 0x1ull) != 0ull,
            ((pmode64 >> 7) & 0x1ull) != 0ull,
            static_cast<uint8_t>((pmode64 >> 8) & 0xFFu)};
    }

    struct GSSmode2State
    {
        bool interlaced = false;
        bool frameMode = true;
    };

    GSSmode2State decodeSMode2(uint64_t smode2)
    {
        return {(smode2 & 0x1ull) != 0ull, ((smode2 >> 1) & 0x1ull) != 0ull};
    }

    void applyFieldPresentation(std::vector<uint8_t> &pixels, uint32_t width, uint32_t height, bool oddField)
    {
        if (pixels.empty() || width == 0u || height < 2u)
            return;
        const std::vector<uint8_t> source = pixels;
        if (gs_gpu::GpuFrameBridge::instance().isEnabled() && height >= 4u)
        {
            // Smooth vertical field interpolation (bob-linear) for interlaced cinematics:
            // avoids both temporal interlace combing teeth AND blocky 2x nearest-neighbor steps!
            for (uint32_t y = 0; y < height; ++y)
            {
                const bool isActiveLine = ((y & 1u) == (oddField ? 1u : 0u));
                uint8_t *dstRow = pixels.data() + y * kHostFrameWidth * 4u;
                if (isActiveLine)
                {
                    std::memcpy(dstRow, source.data() + y * kHostFrameWidth * 4u, width * 4u);
                }
                else
                {
                    const uint32_t y0 = (y > 0u) ? (y - 1u) : std::min(height - 1u, y + 1u);
                    const uint32_t y1 = (y + 1u < height) ? (y + 1u) : y0;
                    const uint8_t *r0 = source.data() + y0 * kHostFrameWidth * 4u;
                    const uint8_t *r1 = source.data() + y1 * kHostFrameWidth * 4u;
                    const size_t rowBytes = static_cast<size_t>(width) * 4u;
                    for (size_t i = 0; i < rowBytes; ++i)
                    {
                        dstRow[i] = static_cast<uint8_t>((static_cast<uint32_t>(r0[i]) + static_cast<uint32_t>(r1[i]) + 1u) >> 1u);
                    }
                }
            }
            return;
        }
        for (uint32_t y = 0; y < height; ++y)
        {
            uint32_t sourceY = ((y >> 1u) << 1u) + (oddField ? 1u : 0u);
            if (sourceY >= height)
                sourceY = height - 1u;
            std::memcpy(pixels.data() + y * kHostFrameWidth * 4u,
                        source.data() + sourceY * kHostFrameWidth * 4u,
                        width * 4u);
        }
    }

    void normalizePresentationAlpha(std::vector<uint8_t> &pixels, uint32_t width, uint32_t height)
    {
        for (uint32_t y = 0; y < height; ++y)
        {
            uint8_t *row = pixels.data() + y * kHostFrameWidth * 4u;
            for (uint32_t x = 0; x < width; ++x)
                row[x * 4u + 3u] = 255u;
        }
    }

    uint8_t blendPresentationChannel(uint8_t src, uint8_t dst, uint32_t factor)
    {
        const int delta = static_cast<int>(src) - static_cast<int>(dst);
        return GSInternal::clampU8(static_cast<int>(dst) + ((delta * static_cast<int>(factor)) / 255));
    }

    uint32_t countNonBlackPixels(const std::vector<uint8_t> &pixels, uint32_t width, uint32_t height)
    {
        uint32_t count = 0u;
        for (uint32_t y = 0; y < height; ++y)
        {
            const uint8_t *row = pixels.data() + y * kHostFrameWidth * 4u;
            for (uint32_t x = 0; x < width; ++x)
            {
                if (row[x * 4u] != 0u || row[x * 4u + 1u] != 0u || row[x * 4u + 2u] != 0u)
                    ++count;
            }
        }
        return count;
    }
}

namespace
{
    struct GsPerfTargetBucket
    {
        uint32_t key = 0u;
        uint64_t calls = 0u;
        uint64_t deferCalls = 0u;
        uint64_t directCalls = 0u;
        uint64_t nanos = 0u;
        uint64_t flushCalls = 0u;
        uint64_t flushPrims = 0u;
        uint64_t flushFlatNanos = 0u;
        uint64_t flushRastNanos = 0u;
        int32_t minY = 9999;
        int32_t maxY = -9999;
    };

    struct GsPerfFlatMissBucket
    {
        uint64_t key = 0u;
        uint64_t count = 0u;
        uint64_t pageGenMiss = 0u;
        uint64_t clutMiss = 0u;
        uint64_t coldOrEvict = 0u;
        uint32_t tbp0 = 0u;
        uint16_t texW = 0u;
        uint16_t texH = 0u;
        uint8_t psm = 0u;
    };

    struct GsPerfSpriteBucket
    {
        uint64_t key = 0u;
        uint64_t calls = 0u;
        uint64_t nanos = 0u;
        uint64_t texSetupNanos = 0u;
        uint64_t pixels = 0u;
        uint64_t subrectPixels = 0u;
        int32_t minY = 9999;
        int32_t maxY = -9999;
    };

    struct GsPerfWindow
    {
        std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
        std::array<uint64_t, 4> nanos{};
        std::array<uint64_t, 4> calls{};
        std::array<uint64_t, 512> fbpNanos{};
        std::array<GsPerfTargetBucket, 16> targetBuckets{};
        uint32_t targetBucketCount = 0u;
        uint64_t triTmeNanos = 0u, triAbeNanos = 0u, triFgeNanos = 0u, triIipNanos = 0u;
        uint64_t triTmeCalls = 0u, triAbeCalls = 0u, triFgeCalls = 0u;
        uint64_t flushCalls = 0u, flushParallelCalls = 0u;
        uint64_t flushFlatNanos = 0u, flushRasterNanos = 0u, flushTotalNanos = 0u;
        uint64_t flatStates = 0u, flatCalls = 0u, flatHits = 0u, flatBuilds = 0u;
        uint64_t sprDirectCalls = 0u, sprDirectNanos = 0u;
        uint64_t sprTexSetupNanos = 0u, sprPixelNanos = 0u;
        uint64_t sprSubrectHits = 0u, sprFlatHits = 0u, sprFlatBuilds = 0u, sprSlowSampleCalls = 0u;
        uint64_t sprTotalPixels = 0u;
        uint64_t sprFastCalls = 0u, sprFastPixels = 0u;
        uint64_t sprRejAtst = 0u, sprRejDate = 0u, sprRejZtst = 0u, sprRejFge = 0u;
        uint64_t sprRejFbmsk = 0u, sprRejPabe = 0u, sprRejWrap = 0u, sprRejTfx = 0u;
        uint64_t sprRejBound = 0u, sprRejOther = 0u;
        uint64_t sprRejOthDx = 0u, sprRejOthTex = 0u, sprRejOthUWid = 0u, sprRejOthFb = 0u, sprRejOthBlend = 0u;
        uint32_t sprRejSampleFbp = 0u, sprRejSampleFbmsk = 0u, sprRejSampleZtst = 0u;
        uint32_t sprRejSampleWrap = 0u, sprRejSampleTfx = 0u;
        uint32_t sprRejSampleFpsm = 0u, sprRejSampleTexW = 0u, sprRejSampleTexH = 0u, sprRejSampleMaxUW = 0u;
        int64_t sprRejSampleDx = 0;
        uint64_t sprRejSampleTest = 0ull;
        bool sprRejSampled = false;
        std::array<GsPerfSpriteBucket, 16> sprBuckets{};
        uint32_t sprBucketCount = 0u;
        std::array<GsPerfFlatMissBucket, 24> flatMissBuckets{};
        uint32_t flatMissBucketCount = 0u;
        uint64_t hudOverlayNanos = 0u, hudOverlayCopies = 0u, hudOverlayDraws = 0u;
        uint64_t flushReasonApi = 0u, flushReasonTarget = 0u, flushReasonOverlap = 0u, flushReasonDiag = 0u, flushReasonOther = 0u;
    };

    inline thread_local GsPerfWindow t_gsPerf{};

    inline GsPerfTargetBucket *findOrAddPerfBucket(GsPerfWindow &perf, uint32_t tKey)
    {
        for (uint32_t bi = 0u; bi < perf.targetBucketCount; ++bi)
        {
            if (perf.targetBuckets[bi].key == tKey)
                return &perf.targetBuckets[bi];
        }
        if (perf.targetBucketCount < perf.targetBuckets.size())
        {
            GsPerfTargetBucket *tb = &perf.targetBuckets[perf.targetBucketCount++];
            tb->key = tKey;
            return tb;
        }
        return nullptr;
    }

    inline GsPerfSpriteBucket *findOrAddSpriteBucket(GsPerfWindow &perf, uint64_t sKey)
    {
        for (uint32_t bi = 0u; bi < perf.sprBucketCount; ++bi)
        {
            if (perf.sprBuckets[bi].key == sKey)
                return &perf.sprBuckets[bi];
        }
        if (perf.sprBucketCount < perf.sprBuckets.size())
        {
            GsPerfSpriteBucket *sb = &perf.sprBuckets[perf.sprBucketCount++];
            sb->key = sKey;
            return sb;
        }
        return nullptr;
    }

    inline void maybePrintGsPerfWindow(GsPerfWindow &perf, const std::chrono::steady_clock::time_point &now)
    {
        const auto windowMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - perf.started).count();
        if (windowMs < 5000)
            return;
        uint32_t hotFbp = 0u;
        for (uint32_t fbp = 1u; fbp < perf.fbpNanos.size(); ++fbp)
            if (perf.fbpNanos[fbp] > perf.fbpNanos[hotFbp])
                hotFbp = fbp;
        auto ms = [](uint64_t ns) { return static_cast<double>(ns) / 1000000.0; };
        std::cerr << "[GT3-GS-PERF] window_ms=" << windowMs
                  << " sprite_ms=" << ms(perf.nanos[0]) << " sprite_calls=" << perf.calls[0]
                  << " tri_ms=" << ms(perf.nanos[1]) << " tri_calls=" << perf.calls[1]
                  << " line_ms=" << ms(perf.nanos[2]) << " line_calls=" << perf.calls[2]
                  << " other_ms=" << ms(perf.nanos[3]) << " other_calls=" << perf.calls[3]
                  << " hot_fbp=" << hotFbp << " hot_fbp_ms=" << ms(perf.fbpNanos[hotFbp])
                  << " tri_tme_ms=" << ms(perf.triTmeNanos) << " tri_abe_ms=" << ms(perf.triAbeNanos)
                  << " tri_fge_ms=" << ms(perf.triFgeNanos) << " tri_iip_ms=" << ms(perf.triIipNanos)
                  << " flushes=" << perf.flushCalls << " flushes_par=" << perf.flushParallelCalls
                  << " flush_ms=" << ms(perf.flushTotalNanos)
                  << " flat_ms=" << ms(perf.flushFlatNanos)
                  << " flat_lk=" << perf.flatCalls << "/" << perf.flatHits << "/" << perf.flatBuilds << "(st=" << perf.flatStates << ")"
                  << " rast_ms=" << ms(perf.flushRasterNanos)
                  << " t8h=" << g_gsPerfRaceCounters.t8hSpriteCalls.exchange(0u, std::memory_order_relaxed)
                  << " shuf_skip=" << g_gsPerfRaceCounters.shuffleSkippedNonFirst.exchange(0u, std::memory_order_relaxed)
                  << " shuf=" << g_gsPerfRaceCounters.shuffleCalls.exchange(0u, std::memory_order_relaxed)
                  << " shuf_ok=" << g_gsPerfRaceCounters.shuffleComplete.exchange(0u, std::memory_order_relaxed)
                  << " shuf_tri=" << g_gsPerfRaceCounters.lastShuffleTriBatches.load(std::memory_order_relaxed)
                  << " shuf_nb=" << g_gsPerfRaceCounters.lastShuffleNonBlack.load(std::memory_order_relaxed)
                  << " pub=" << g_gsPerfRaceCounters.publishCalls.exchange(0u, std::memory_order_relaxed)
                  << " inv=" << g_gsPerfRaceCounters.invalidateCalls.exchange(0u, std::memory_order_relaxed)
                  << " pub_seq=" << g_gsPerfRaceCounters.lastPublishedSeq.load(std::memory_order_relaxed)
                  << " pub_fbp=" << g_gsPerfRaceCounters.lastPublishedFbp.load(std::memory_order_relaxed)
                  << " pub_hud=" << g_gsPerfRaceCounters.lastPublishedHudDraws.load(std::memory_order_relaxed)
                  << " pres_seq=" << g_gsPerfRaceCounters.lastPresentedSeq.load(std::memory_order_relaxed)
                  << " pres_race=" << g_gsPerfRaceCounters.presentRaceHits.exchange(0u, std::memory_order_relaxed)
                  << " pres_cache=" << g_gsPerfRaceCounters.presentCachedHits.exchange(0u, std::memory_order_relaxed)
                  << " pres_other=" << g_gsPerfRaceCounters.presentOtherHits.exchange(0u, std::memory_order_relaxed)
                  << " pres_ofbp=" << g_gsPerfRaceCounters.lastOtherFbp.load(std::memory_order_relaxed)
                  << '\n';
        std::cerr << "[GT3-GS-BUCKETS]";
        for (uint32_t bi = 0u; bi < perf.targetBucketCount; ++bi)
        {
            const auto &tb = perf.targetBuckets[bi];
            const uint32_t bFbp = tb.key & 0x1ffu;
            const uint32_t bFbw = (tb.key >> 9u) & 0x3fu;
            const uint32_t bPsm = (tb.key >> 15u) & 0x3fu;
            const uint32_t bKind = (tb.key >> 21u) & 3u;
            if (tb.calls >= 20u || ms(tb.nanos) >= 5.0)
            {
                std::cerr << " [" << (bKind == 1u ? "T" : (bKind == 0u ? "S" : "O"))
                          << " fbp=" << bFbp << " fbw=" << bFbw << " psm=" << bPsm
                          << " c=" << tb.calls << "(def=" << tb.deferCalls << ",dir=" << tb.directCalls << ")"
                          << " fl=" << tb.flushCalls << "(p=" << tb.flushPrims << ",fl_ms=" << ms(tb.flushFlatNanos) << ",ra_ms=" << ms(tb.flushRastNanos) << ")"
                          << " ms=" << ms(tb.nanos)
                          << " y=" << tb.minY << ".." << tb.maxY << "]";
            }
        }
        std::cerr << '\n';
        if (perf.flatMissBucketCount > 0u || perf.hudOverlayDraws > 0u || perf.flushCalls > 0u)
        {
            std::cerr << "[GT3-GS-PROBE] flush_why(api=" << perf.flushReasonApi
                      << ",tgt=" << perf.flushReasonTarget
                      << ",ov=" << perf.flushReasonOverlap
                      << ",diag=" << perf.flushReasonDiag
                      << ",oth=" << perf.flushReasonOther << ")"
                      << " hud_ov(draws=" << perf.hudOverlayDraws
                      << ",copies=" << perf.hudOverlayCopies
                      << ",ms=" << ms(perf.hudOverlayNanos) << ")";
            for (uint32_t mi = 0u; mi < perf.flatMissBucketCount; ++mi)
            {
                const auto &mb = perf.flatMissBuckets[mi];
                if (mb.count >= 50u)
                {
                    std::cerr << " [miss tbp=" << mb.tbp0 << " p=" << (mb.tbp0 >> 5)
                              << " psm=" << static_cast<unsigned>(mb.psm)
                              << " " << mb.texW << "x" << mb.texH
                              << " n=" << mb.count
                              << "(pg=" << mb.pageGenMiss << ",cl=" << mb.clutMiss << ",ev=" << mb.coldOrEvict << ")]";
                }
            }
            std::cerr << '\n';
        }
        if (perf.sprDirectCalls > 0u)
        {
            static constexpr const char *kPathNames[4] = {"untex", "flatHit", "subrect", "direct"};
            std::cerr << "[GT3-GS-SPRITE-DIAG] calls=" << perf.sprDirectCalls
                      << " direct_ms=" << ms(perf.sprDirectNanos)
                      << " tex_setup_ms=" << ms(perf.sprTexSetupNanos)
                      << " pix_ms=" << ms(perf.sprPixelNanos)
                      << " flat_hit=" << perf.sprFlatHits
                      << " flat_build=" << perf.sprFlatBuilds
                      << " subrect=" << perf.sprSubrectHits
                      << " slow_samp=" << perf.sprSlowSampleCalls
                      << " mpix=" << (static_cast<double>(perf.sprTotalPixels) / 1000000.0)
                      << " sse_c=" << perf.sprFastCalls
                      << " sse_mpix=" << (static_cast<double>(perf.sprFastPixels) / 1000000.0)
                      << " rej(atst=" << perf.sprRejAtst
                      << ",date=" << perf.sprRejDate
                      << ",ztst=" << perf.sprRejZtst
                      << ",fge=" << perf.sprRejFge
                      << ",fbmsk=" << perf.sprRejFbmsk
                      << ",pabe=" << perf.sprRejPabe
                      << ",wrap=" << perf.sprRejWrap
                      << ",tfx=" << perf.sprRejTfx
                      << ",bnd=" << perf.sprRejBound
                      << ",oth=" << perf.sprRejOther
                      << "(dx=" << perf.sprRejOthDx
                      << ",tex=" << perf.sprRejOthTex
                      << ",uw=" << perf.sprRejOthUWid
                      << ",fb=" << perf.sprRejOthFb
                      << ",bld=" << perf.sprRejOthBlend << "))"
                      << " rej1(fbp=" << perf.sprRejSampleFbp
                      << ",fpsm=" << perf.sprRejSampleFpsm
                      << ",fbmsk=0x" << std::hex << perf.sprRejSampleFbmsk
                      << ",test=0x" << perf.sprRejSampleTest
                      << ",ztst=" << std::dec << perf.sprRejSampleZtst
                      << ",wrap=" << perf.sprRejSampleWrap
                      << ",tfx=" << perf.sprRejSampleTfx
                      << ",tex=" << perf.sprRejSampleTexW << "x" << perf.sprRejSampleTexH
                      << ",maxUW=" << perf.sprRejSampleMaxUW
                      << ",dx=" << perf.sprRejSampleDx << ")";
            for (uint32_t bi = 0u; bi < perf.sprBucketCount; ++bi)
            {
                const auto &sb = perf.sprBuckets[bi];
                if (ms(sb.nanos) < 2.0 && sb.calls < 50u)
                    continue;
                const uint32_t bFbp = static_cast<uint32_t>(sb.key & 0x1FFu);
                const uint32_t bPsm = static_cast<uint32_t>((sb.key >> 9u) & 0x3Fu);
                const uint32_t bOv = static_cast<uint32_t>((sb.key >> 15u) & 1u);
                const uint32_t bPath = static_cast<uint32_t>((sb.key >> 16u) & 3u);
                const uint32_t bAbe = static_cast<uint32_t>((sb.key >> 18u) & 1u);
                const uint32_t bLin = static_cast<uint32_t>((sb.key >> 19u) & 1u);
                const uint32_t bTbp = static_cast<uint32_t>((sb.key >> 20u) & 0x3FFFu);
                const uint32_t bTpsm = static_cast<uint32_t>((sb.key >> 34u) & 0x3Fu);
                std::cerr << " [fbp=" << bFbp << " psm=" << bPsm
                          << " ov=" << bOv << " path=" << kPathNames[bPath]
                          << " abe=" << bAbe << " lin=" << bLin
                          << " tbp=" << bTbp << " tpsm=" << bTpsm
                          << " c=" << sb.calls << " ms=" << ms(sb.nanos)
                          << " setup_ms=" << ms(sb.texSetupNanos)
                          << " kpx=" << (sb.pixels / 1000ull)
                          << " ksub=" << (sb.subrectPixels / 1000ull)
                          << " y=" << sb.minY << ".." << sb.maxY << "]";
            }
            std::cerr << '\n';
        }
        perf = GsPerfWindow{};
    }

    inline uint64_t hashClutEntries(const uint32_t *clut, uint32_t count) noexcept
    {
        if (!clut)
            return 0u;
        uint64_t h = 0x9E3779B97F4A7C15ull ^ count;
        for (uint32_t i = 0u; i + 1u < count; i += 2u)
        {
            const uint64_t pair = static_cast<uint64_t>(clut[i]) |
                                  (static_cast<uint64_t>(clut[i + 1u]) << 32u);
            h ^= pair;
            h *= 0xBF58476D1CE4E5B9ull;
        }
        h ^= (h >> 30u);
        return h;
    }

    inline bool extractTexRect(const uint8_t *vram,
                               GSMem::TexturePageCache *texCache,
                               const GSTex0Reg &tex,
                               const GSTexaReg &texa,
                               const uint32_t *clut,
                               uint32_t x0,
                               uint32_t y0,
                               uint32_t x1,
                               uint32_t y1,
                               uint32_t *dst,
                               uint32_t dstStride) noexcept
    {
        if (!vram || !dst || x0 > x1 || y0 > y1)
            return false;

        const uint32_t tbp0 = tex.tbp0;
        const bool widePage = (tex.psm == GS_PSM_T4 || tex.psm == GS_PSM_T8);
        const uint32_t pagesPerRow = widePage ? ((tex.tbw >= 2u) ? (static_cast<uint32_t>(tex.tbw) >> 1u) : 1u)
                                              : ((tex.tbw >= 1u) ? static_cast<uint32_t>(tex.tbw) : 1u);

        uint32_t lastPage = 0xFFFFFFFFu;
        const uint8_t *lastPagePtr = nullptr;
        auto markPage = [&](uint32_t page) noexcept -> const uint8_t *
        {
            const uint32_t masked = page & 511u;
            if (masked != lastPage)
            {
                lastPage = masked;
                lastPagePtr = texCache ? texCache->ResolvePage(vram, masked)
                                       : (vram + (static_cast<size_t>(masked) << 13u));
            }
            return lastPagePtr;
        };

        switch (tex.psm)
        {
        case GS_PSM_T4:
        {
            if (!clut)
                return false;
            const uint32_t bxStart = x0 & ~31u;
            for (uint32_t y = y0; y <= y1; ++y)
            {
                const uint32_t row = (y >> 7u) * pagesPerRow;
                const uint32_t blkY = (y >> 4u) & 7u;
                const auto &colRow = GSMem::ColumnTable4[y & 15u];
                uint32_t *outRow = dst + static_cast<size_t>(y - y0) * dstStride;
                for (uint32_t bx = bxStart; bx <= x1; bx += 32u)
                {
                    const uint32_t totalBlock = tbp0 + ((row + (bx >> 7u)) << 5u) + GSMem::BlockTableP4[blkY][(bx >> 5u) & 3u];
                    const uint8_t *blkPtr = markPage(totalBlock >> 5u) + ((totalBlock & 31u) << 8u);
                    const uint32_t xStart = std::max<uint32_t>(bx, x0);
                    const uint32_t xEnd = std::min<uint32_t>(bx + 32u, x1 + 1u);
                    if (xStart == bx && xEnd == bx + 32u)
                    {
                        uint32_t *const dstBlk = outRow + (bx - x0);
                        for (uint32_t i = 0u; i < 32u; i += 4u)
                        {
                            const uint32_t c0 = colRow[i + 0u];
                            const uint32_t c1 = colRow[i + 1u];
                            const uint32_t c2 = colRow[i + 2u];
                            const uint32_t c3 = colRow[i + 3u];
                            dstBlk[i + 0u] = clut[(blkPtr[c0 >> 1u] >> ((c0 & 1u) << 2u)) & 0x0Fu];
                            dstBlk[i + 1u] = clut[(blkPtr[c1 >> 1u] >> ((c1 & 1u) << 2u)) & 0x0Fu];
                            dstBlk[i + 2u] = clut[(blkPtr[c2 >> 1u] >> ((c2 & 1u) << 2u)) & 0x0Fu];
                            dstBlk[i + 3u] = clut[(blkPtr[c3 >> 1u] >> ((c3 & 1u) << 2u)) & 0x0Fu];
                        }
                    }
                    else
                    {
                        for (uint32_t x = xStart; x < xEnd; ++x)
                        {
                            const uint32_t colPix = colRow[x & 31u];
                            const uint8_t idx = (blkPtr[colPix >> 1u] >> ((colPix & 1u) << 2u)) & 0x0Fu;
                            outRow[x - x0] = clut[idx];
                        }
                    }
                }
            }
            return true;
        }
        case GS_PSM_T8:
        {
            if (!clut)
                return false;
            const uint32_t bxStart = x0 & ~15u;
            for (uint32_t y = y0; y <= y1; ++y)
            {
                const uint32_t row = (y >> 6u) * pagesPerRow;
                const uint32_t blkY = (y >> 4u) & 3u;
                const auto &colRow = GSMem::ColumnTable8[y & 15u];
                uint32_t *outRow = dst + static_cast<size_t>(y - y0) * dstStride;
                for (uint32_t bx = bxStart; bx <= x1; bx += 16u)
                {
                    const uint32_t totalBlock = tbp0 + ((row + (bx >> 7u)) << 5u) + GSMem::BlockTableP8[blkY][(bx >> 4u) & 7u];
                    const uint8_t *blkPtr = markPage(totalBlock >> 5u) + ((totalBlock & 31u) << 8u);
                    const uint32_t xStart = std::max<uint32_t>(bx, x0);
                    const uint32_t xEnd = std::min<uint32_t>(bx + 16u, x1 + 1u);
                    if (xStart == bx && xEnd == bx + 16u)
                    {
                        uint32_t *const dstBlk = outRow + (bx - x0);
                        for (uint32_t i = 0u; i < 16u; i += 4u)
                        {
                            dstBlk[i + 0u] = clut[blkPtr[colRow[i + 0u]]];
                            dstBlk[i + 1u] = clut[blkPtr[colRow[i + 1u]]];
                            dstBlk[i + 2u] = clut[blkPtr[colRow[i + 2u]]];
                            dstBlk[i + 3u] = clut[blkPtr[colRow[i + 3u]]];
                        }
                    }
                    else
                    {
                        for (uint32_t x = xStart; x < xEnd; ++x)
                            outRow[x - x0] = clut[blkPtr[colRow[x & 15u]]];
                    }
                }
            }
            return true;
        }
        case GS_PSM_CT32:
        case GS_PSM_CT24:
        case GS_PSM_T8H:
        case GS_PSM_T4HL:
        case GS_PSM_T4HH:
        {
            const bool needClut = (tex.psm != GS_PSM_CT32 && tex.psm != GS_PSM_CT24);
            if (needClut && !clut)
                return false;
            const uint32_t bxStart = x0 & ~7u;
            for (uint32_t y = y0; y <= y1; ++y)
            {
                const uint32_t row = (y >> 5u) * pagesPerRow;
                const uint32_t blkY = (y >> 3u) & 3u;
                const auto &colRow = GSMem::ColumnTable32[y & 7u];
                uint32_t *outRow = dst + static_cast<size_t>(y - y0) * dstStride;
                for (uint32_t bx = bxStart; bx <= x1; bx += 8u)
                {
                    const uint32_t totalBlock = tbp0 + ((row + (bx >> 6u)) << 5u) + GSMem::BlockTableC32[blkY][(bx >> 3u) & 7u];
                    const uint8_t *blkPtr = markPage(totalBlock >> 5u) + ((totalBlock & 31u) << 8u);
                    const uint32_t xStart = std::max<uint32_t>(bx, x0);
                    const uint32_t xEnd = std::min<uint32_t>(bx + 8u, x1 + 1u);
                    if (tex.psm == GS_PSM_CT32)
                    {
                        if (xStart == bx && xEnd == bx + 8u)
                        {
                            uint8_t *const dstBlk = reinterpret_cast<uint8_t *>(outRow + (bx - x0));
                            storeU64(dstBlk + 0u, loadU64(blkPtr + (static_cast<uint32_t>(colRow[0]) << 2u)));
                            storeU64(dstBlk + 8u, loadU64(blkPtr + (static_cast<uint32_t>(colRow[2]) << 2u)));
                            storeU64(dstBlk + 16u, loadU64(blkPtr + (static_cast<uint32_t>(colRow[4]) << 2u)));
                            storeU64(dstBlk + 24u, loadU64(blkPtr + (static_cast<uint32_t>(colRow[6]) << 2u)));
                        }
                        else
                        {
                            for (uint32_t x = xStart; x < xEnd; ++x)
                                outRow[x - x0] = loadU32(blkPtr + (static_cast<uint32_t>(colRow[x & 7u]) << 2u));
                        }
                    }
                    else if (tex.psm == GS_PSM_CT24)
                    {
                        for (uint32_t x = xStart; x < xEnd; ++x)
                            outRow[x - x0] = applyTexa(texa, GS_PSM_CT24, loadU32(blkPtr + (static_cast<uint32_t>(colRow[x & 7u]) << 2u)) & 0x00FFFFFFu);
                    }
                    else if (tex.psm == GS_PSM_T8H)
                    {
                        for (uint32_t x = xStart; x < xEnd; ++x)
                            outRow[x - x0] = clut[blkPtr[(static_cast<uint32_t>(colRow[x & 7u]) << 2u) + 3u]];
                    }
                    else if (tex.psm == GS_PSM_T4HL)
                    {
                        for (uint32_t x = xStart; x < xEnd; ++x)
                            outRow[x - x0] = clut[blkPtr[(static_cast<uint32_t>(colRow[x & 7u]) << 2u) + 3u] & 0x0Fu];
                    }
                    else
                    {
                        for (uint32_t x = xStart; x < xEnd; ++x)
                            outRow[x - x0] = clut[blkPtr[(static_cast<uint32_t>(colRow[x & 7u]) << 2u) + 3u] >> 4u];
                    }
                }
            }
            return true;
        }
        case GS_PSM_CT16:
        case GS_PSM_CT16S:
        {
            const auto &blkTable = (tex.psm == GS_PSM_CT16) ? GSMem::BlockTableC16 : GSMem::BlockTableC16S;
            const uint32_t bxStart = x0 & ~15u;
            for (uint32_t y = y0; y <= y1; ++y)
            {
                const uint32_t row = (y >> 6u) * pagesPerRow;
                const uint32_t blkY = (y >> 3u) & 7u;
                const auto &colRow = GSMem::ColumnTable16[y & 7u];
                uint32_t *outRow = dst + static_cast<size_t>(y - y0) * dstStride;
                for (uint32_t bx = bxStart; bx <= x1; bx += 16u)
                {
                    const uint32_t totalBlock = tbp0 + ((row + (bx >> 6u)) << 5u) + blkTable[blkY][(bx >> 4u) & 3u];
                    const uint8_t *blkPtr = markPage(totalBlock >> 5u) + ((totalBlock & 31u) << 8u);
                    const uint32_t xStart = std::max<uint32_t>(bx, x0);
                    const uint32_t xEnd = std::min<uint32_t>(bx + 16u, x1 + 1u);
                    for (uint32_t x = xStart; x < xEnd; ++x)
                        outRow[x - x0] = applyTexa(texa, tex.psm, Rgba5551ToRgba8888(loadU16(blkPtr + (static_cast<uint32_t>(colRow[x & 15u]) << 1u))));
                }
            }
            return true;
        }
        default:
            return false;
        }
    }

    struct FlatTexEntry
    {
        uint64_t lastUseTick = 0u;
        uint64_t batchPin = 0u;
        uint64_t pageGenSum = 0u;
        uint64_t clutHash = 0u;
        uint64_t vramHash = 0u;
        uint64_t gpuTexKey = 0u;
        const uint8_t *vramPtr = nullptr;
        uint32_t tbp0 = 0u;
        uint32_t tbw = 0u;
        uint32_t texaKey = 0u;
        int texW = 0;
        int texH = 0;
        uint8_t psm = 0u;
        uint8_t wShift = 0u;
        bool valid = false;
        std::vector<uint32_t> pixels;
    };

    struct FlatTexBuildDesc
    {
        uint64_t pageGenSum = 0u;
        uint64_t clutHash = 0u;
        uint64_t vramHash = 0u;
        uint64_t keyHash = 0u;
        const uint8_t *vram = nullptr;
        uint32_t tbp0 = 0u;
        uint32_t tbw = 0u;
        uint32_t texaKey = 0u;
        int texW = 0;
        int texH = 0;
        uint8_t psm = 0u;
        uint8_t wShift = 0u;
        bool isSmall = true;
    };

    class FlatTexCache
    {
    public:
        static constexpr uint32_t kSets = 2048u;
        static constexpr uint32_t kWays = 16u;
        static constexpr uint32_t kTotalSlots = kSets * kWays;
        static constexpr uint32_t kLargeSets = 256u;
        static constexpr uint32_t kLargeWays = 8u;
        static constexpr uint32_t kTotalLargeSlots = kLargeSets * kLargeWays;

        static uint64_t hashBlock256(uint64_t h, const uint8_t *blkPtr) noexcept
        {
            const uint64_t *w = reinterpret_cast<const uint64_t *>(blkPtr);
            uint64_t h0 = h ^ 0x9E3779B97F4A7C15ull;
            uint64_t h1 = h ^ 0xBF58476D1CE4E5B9ull;
            uint64_t h2 = h ^ 0x94D049BB133111EBull;
            uint64_t h3 = h ^ 0xD6E8FEB86659FD93ull;
            for (uint32_t i = 0u; i < 32u; i += 4u)
            {
                h0 = (h0 ^ w[i + 0u]) * 0x9E3779B97F4A7C15ull;
                h1 = (h1 ^ w[i + 1u]) * 0xBF58476D1CE4E5B9ull;
                h2 = (h2 ^ w[i + 2u]) * 0x94D049BB133111EBull;
                h3 = (h3 ^ w[i + 3u]) * 0xD6E8FEB86659FD93ull;
            }
            return (h0 ^ (h1 >> 17u) ^ (h2 << 13u) ^ (h3 >> 31u)) * 0x9E3779B97F4A7C15ull;
        }

        static uint64_t computeTexVramHash(const uint8_t *vram,
                                           const GSTex0Reg &tex,
                                           int texW,
                                           int texH) noexcept
        {
            if (!vram || texW <= 0 || texH <= 0)
                return 0u;
            const uint32_t tbp0 = tex.tbp0;
            const bool widePage = (tex.psm == GS_PSM_T8 || tex.psm == GS_PSM_T4);
            const uint32_t pagesPerRow = widePage ? ((tex.tbw >= 2u) ? (static_cast<uint32_t>(tex.tbw) >> 1u) : 1u)
                                                  : ((tex.tbw >= 1u) ? static_cast<uint32_t>(tex.tbw) : 1u);
            const uint32_t w = static_cast<uint32_t>(texW);
            const uint32_t h = static_cast<uint32_t>(texH);
            uint64_t hash = 1469598103934665603ull ^ (static_cast<uint64_t>(tbp0) << 32u) ^
                            (static_cast<uint64_t>(tex.psm) << 16u) ^ static_cast<uint64_t>((w << 8u) ^ h);
            switch (tex.psm)
            {
            case GS_PSM_T4:
                for (uint32_t by = 0u; by < h; by += 16u)
                {
                    const uint32_t row = (by >> 7u) * pagesPerRow;
                    const uint32_t blkY = (by >> 4u) & 7u;
                    for (uint32_t bx = 0u; bx < w; bx += 32u)
                    {
                        const uint32_t totalBlock = tbp0 + ((row + (bx >> 7u)) << 5u) + GSMem::BlockTableP4[blkY][(bx >> 5u) & 3u];
                        hash = hashBlock256(hash, vram + (static_cast<size_t>(totalBlock & 16383u) << 8u));
                    }
                }
                break;
            case GS_PSM_T8:
                for (uint32_t by = 0u; by < h; by += 16u)
                {
                    const uint32_t row = (by >> 6u) * pagesPerRow;
                    const uint32_t blkY = (by >> 4u) & 3u;
                    for (uint32_t bx = 0u; bx < w; bx += 16u)
                    {
                        const uint32_t totalBlock = tbp0 + ((row + (bx >> 7u)) << 5u) + GSMem::BlockTableP8[blkY][(bx >> 4u) & 7u];
                        hash = hashBlock256(hash, vram + (static_cast<size_t>(totalBlock & 16383u) << 8u));
                    }
                }
                break;
            case GS_PSM_CT16:
            case GS_PSM_CT16S:
            {
                const auto &blkTable = (tex.psm == GS_PSM_CT16) ? GSMem::BlockTableC16 : GSMem::BlockTableC16S;
                for (uint32_t by = 0u; by < h; by += 8u)
                {
                    const uint32_t row = (by >> 6u) * pagesPerRow;
                    const uint32_t blkY = (by >> 3u) & 7u;
                    for (uint32_t bx = 0u; bx < w; bx += 16u)
                    {
                        const uint32_t totalBlock = tbp0 + ((row + (bx >> 6u)) << 5u) + blkTable[blkY][(bx >> 4u) & 3u];
                        hash = hashBlock256(hash, vram + (static_cast<size_t>(totalBlock & 16383u) << 8u));
                    }
                }
                break;
            }
            default:
                for (uint32_t by = 0u; by < h; by += 8u)
                {
                    const uint32_t row = (by >> 5u) * pagesPerRow;
                    const uint32_t blkY = (by >> 3u) & 3u;
                    for (uint32_t bx = 0u; bx < w; bx += 8u)
                    {
                        const uint32_t totalBlock = tbp0 + ((row + (bx >> 6u)) << 5u) + GSMem::BlockTableC32[blkY][(bx >> 3u) & 7u];
                        hash = hashBlock256(hash, vram + (static_cast<size_t>(totalBlock & 16383u) << 8u));
                    }
                }
                break;
            }
            return hash | 1ull;
        }

        uint64_t getOrComputeVramHash(const uint8_t *vram,
                                      const GSTex0Reg &tex,
                                      int texW,
                                      int texH,
                                      uint64_t pageGenSum) noexcept
        {
            if (m_lastVramHashVal != 0u &&
                m_lastVramHashVram == vram &&
                m_lastVramHashPageGenSum == pageGenSum &&
                m_lastVramHashTbp0 == tex.tbp0 &&
                m_lastVramHashTbw == tex.tbw &&
                m_lastVramHashPsm == tex.psm &&
                m_lastVramHashW == texW &&
                m_lastVramHashH == texH)
            {
                return m_lastVramHashVal;
            }
            const uint64_t h = computeTexVramHash(vram, tex, texW, texH);
            m_lastVramHashVram = vram;
            m_lastVramHashPageGenSum = pageGenSum;
            m_lastVramHashTbp0 = tex.tbp0;
            m_lastVramHashTbw = tex.tbw;
            m_lastVramHashPsm = tex.psm;
            m_lastVramHashW = texW;
            m_lastVramHashH = texH;
            m_lastVramHashVal = h;
            return h;
        }

        static uint32_t clutCountForPsm(uint8_t psm) noexcept
        {
            switch (psm)
            {
            case GS_PSM_T4:
            case GS_PSM_T4HL:
            case GS_PSM_T4HH:
                return 16u;
            case GS_PSM_T8:
            case GS_PSM_T8H:
                return 256u;
            case GS_PSM_CT32:
            case GS_PSM_CT24:
            case GS_PSM_CT16:
            case GS_PSM_CT16S:
                return 0u;
            default:
                return ~0u;
            }
        }

        const uint32_t *lookupOrDescribeMiss(const uint8_t *vram,
                                             const GSDrawState &state,
                                             const uint32_t *clut,
                                             const std::array<uint64_t, 512> &pageGens,
                                             uint64_t epochGen,
                                             uint64_t batchPin,
                                             uint8_t &outWShift,
                                             FlatTexBuildDesc &outDesc,
                                             bool &outCanBuild,
                                             const uint64_t *precomputedClutHash = nullptr,
                                             uint8_t *outMissReason = nullptr,
                                             uint64_t *outGpuTexKey = nullptr) noexcept
        {
            outCanBuild = false;
            if (outGpuTexKey)
                *outGpuTexKey = 0u;
            if (!vram || !state.prim.tme)
                return nullptr;

            const auto &tex = state.context.tex0;
            const int texW = state.textureWidth;
            const int texH = state.textureHeight;
            const uint64_t totalTexels = static_cast<uint64_t>(texW) * static_cast<uint64_t>(texH);
            if (texW <= 0 || texH <= 0 || texW > 1024 ||
                (texW & (texW - 1)) != 0 ||
                totalTexels > 524288ull)
            {
                return nullptr;
            }

            const uint32_t clutCount = clutCountForPsm(tex.psm);
            if (clutCount == ~0u)
                return nullptr;

            if (clutCount != 0u && !clut)
                return nullptr;

            const TexPageLayout tl = computeTexPageLayout(tex, texW, texH);
            uint64_t pageGenSum = epochGen;
            uint32_t visited = 0u;
            for (uint32_t py = 0u; py < tl.rowsUsed && visited < 512u; ++py)
            {
                const uint32_t rowStart = tl.basePage + py * tl.rowStridePages;
                const uint32_t rowSpan = std::min(tl.colsUsed, 512u - visited);
                for (uint32_t px = 0u; px < rowSpan; ++px)
                    pageGenSum += pageGens[(rowStart + px) & 511u];
                visited += rowSpan;
            }

            const uint64_t clutHash = (clutCount != 0u)
                                          ? (precomputedClutHash ? *precomputedClutHash : hashClutEntries(clut, clutCount))
                                          : 0u;
            const uint32_t texaKey =
                (tex.psm == GS_PSM_CT24 || tex.psm == GS_PSM_CT16 || tex.psm == GS_PSM_CT16S)
                    ? (static_cast<uint32_t>(state.texa.ta0) |
                       (static_cast<uint32_t>(state.texa.ta1) << 8u) |
                       (state.texa.aem ? 0x10000u : 0u))
                    : 0u;

            uint64_t keyHash = static_cast<uint64_t>(tex.tbp0) * 0x9E3779B97F4A7C15ull;
            keyHash ^= static_cast<uint64_t>(tex.tbw) * 0xBF58476D1CE4E5B9ull;
            keyHash ^= (static_cast<uint64_t>(tex.psm) << 32u) ^
                       (static_cast<uint64_t>(texW) << 16u) ^
                       static_cast<uint64_t>(texH);
            keyHash ^= clutHash ^ (static_cast<uint64_t>(texaKey) * 0x94D049BB133111EBull);

            const bool isSmall = (totalTexels <= 65536ull);
            std::vector<FlatTexEntry> &slots = isSmall ? m_slots : m_largeSlots;
            const uint32_t numSets = isSmall ? kSets : kLargeSets;
            const uint32_t numWays = isSmall ? kWays : kLargeWays;
            if (slots.empty())
                slots.resize(static_cast<size_t>(numSets) * numWays);

            const uint32_t setIdx = static_cast<uint32_t>(keyHash ^ (keyHash >> 23u)) & (numSets - 1u);
            const uint32_t setBase = setIdx * numWays;
            FlatTexEntry *victim = nullptr;
            bool sawPgDiff = false;
            bool sawClutDiff = false;
            uint64_t vramHash = 0u;
            for (uint32_t w = 0u; w < numWays; ++w)
            {
                FlatTexEntry &e = slots[setBase + w];
                if (e.valid &&
                    e.vramPtr == vram &&
                    e.tbp0 == tex.tbp0 &&
                    e.tbw == tex.tbw &&
                    e.psm == tex.psm &&
                    e.texW == texW &&
                    e.texH == texH &&
                    e.texaKey == texaKey)
                {
                    if (e.clutHash == clutHash)
                    {
                        if (e.pageGenSum == pageGenSum)
                        {
                            e.lastUseTick = ++m_useTick;
                            e.batchPin = batchPin;
                            outWShift = e.wShift;
                            if (outGpuTexKey)
                                *outGpuTexKey = e.gpuTexKey;
                            return e.pixels.data();
                        }
                        if (isSmall && e.vramHash != 0u)
                        {
                            if (vramHash == 0u)
                                vramHash = getOrComputeVramHash(vram, tex, texW, texH, pageGenSum);
                            if (e.vramHash == vramHash)
                            {
                                e.pageGenSum = pageGenSum;
                                e.lastUseTick = ++m_useTick;
                                e.batchPin = batchPin;
                                outWShift = e.wShift;
                                if (outGpuTexKey)
                                    *outGpuTexKey = e.gpuTexKey;
                                return e.pixels.data();
                            }
                        }
                        sawPgDiff = true;
                    }
                    else
                    {
                        sawClutDiff = true;
                    }
                }
                if (e.batchPin != batchPin && (!victim || e.lastUseTick < victim->lastUseTick))
                    victim = &e;
            }
            if (outMissReason)
                *outMissReason = sawPgDiff ? 1u : (sawClutDiff ? 2u : 3u);

            if (!victim)
                return nullptr;

            if (isSmall && vramHash == 0u)
                vramHash = getOrComputeVramHash(vram, tex, texW, texH, pageGenSum);

            uint8_t wShift = 0u;
            while ((1 << wShift) < texW)
                ++wShift;

            outDesc.pageGenSum = pageGenSum;
            outDesc.clutHash = clutHash;
            outDesc.vramHash = vramHash;
            outDesc.keyHash = keyHash;
            outDesc.vram = vram;
            outDesc.tbp0 = tex.tbp0;
            outDesc.tbw = tex.tbw;
            outDesc.texaKey = texaKey;
            outDesc.texW = texW;
            outDesc.texH = texH;
            outDesc.psm = tex.psm;
            outDesc.wShift = wShift;
            outDesc.isSmall = isSmall;
            outCanBuild = true;
            return nullptr;
        }

        const uint32_t *commitBuilt(const FlatTexBuildDesc &desc,
                                    uint64_t batchPin,
                                    std::vector<uint32_t> &builtPixels,
                                    uint64_t *outGpuTexKey = nullptr) noexcept
        {
            if (outGpuTexKey)
                *outGpuTexKey = 0u;
            std::vector<FlatTexEntry> &slots = desc.isSmall ? m_slots : m_largeSlots;
            const uint32_t numSets = desc.isSmall ? kSets : kLargeSets;
            const uint32_t numWays = desc.isSmall ? kWays : kLargeWays;
            if (slots.empty())
                slots.resize(static_cast<size_t>(numSets) * numWays);

            const uint32_t setIdx = static_cast<uint32_t>(desc.keyHash ^ (desc.keyHash >> 23u)) & (numSets - 1u);
            const uint32_t setBase = setIdx * numWays;
            FlatTexEntry *victim = nullptr;
            FlatTexEntry *staleExact = nullptr;
            for (uint32_t w = 0u; w < numWays; ++w)
            {
                FlatTexEntry &e = slots[setBase + w];
                if (e.valid &&
                    e.vramPtr == desc.vram &&
                    e.tbp0 == desc.tbp0 &&
                    e.tbw == desc.tbw &&
                    e.psm == desc.psm &&
                    e.texW == desc.texW &&
                    e.texH == desc.texH &&
                    e.texaKey == desc.texaKey &&
                    e.clutHash == desc.clutHash)
                {
                    if (e.pageGenSum == desc.pageGenSum ||
                        (desc.vramHash != 0u && e.vramHash == desc.vramHash))
                    {
                        e.pageGenSum = desc.pageGenSum;
                        e.lastUseTick = ++m_useTick;
                        e.batchPin = batchPin;
                        if (outGpuTexKey)
                            *outGpuTexKey = e.gpuTexKey;
                        return e.pixels.data();
                    }
                    if (e.batchPin != batchPin && !staleExact)
                        staleExact = &e;
                }
                if (e.batchPin != batchPin && (!victim || e.lastUseTick < victim->lastUseTick))
                    victim = &e;
            }
            if (staleExact)
                victim = staleExact;
            if (!victim)
                return nullptr;

            victim->valid = false;
            victim->pixels.swap(builtPixels);
            victim->lastUseTick = ++m_useTick;
            victim->batchPin = batchPin;
            victim->pageGenSum = desc.pageGenSum;
            victim->clutHash = desc.clutHash;
            victim->vramHash = desc.vramHash;
            uint64_t contentHash = desc.vramHash;
            if (contentHash == 0u && !victim->pixels.empty())
            {
                uint64_t h = 14695981039346656037ull;
                const size_t n = victim->pixels.size();
                const size_t step = std::max<size_t>(1u, n >> 8u);
                for (size_t i = 0; i < n; i += step)
                    h = (h ^ victim->pixels[i]) * 1099511628211ull;
                contentHash = h | 1ull;
            }
            uint64_t gkey = desc.keyHash ^ (contentHash * 0x9E3779B97F4A7C15ull);
            if (gkey == 0u)
                gkey = 1u;
            victim->gpuTexKey = gkey;
            victim->vramPtr = desc.vram;
            victim->tbp0 = desc.tbp0;
            victim->tbw = desc.tbw;
            victim->texaKey = desc.texaKey;
            victim->texW = desc.texW;
            victim->texH = desc.texH;
            victim->psm = desc.psm;
            victim->wShift = desc.wShift;
            victim->valid = true;
            if (outGpuTexKey)
                *outGpuTexKey = gkey;
            return victim->pixels.data();
        }

        const uint32_t *lookupOrBuild(const uint8_t *vram,
                                      const GSDrawState &state,
                                      const uint32_t *clut,
                                      const std::array<uint64_t, 512> &pageGens,
                                      uint64_t epochGen,
                                      uint64_t batchPin,
                                      uint8_t &outWShift,
                                      bool allowBuild = true,
                                      bool *outBuilt = nullptr,
                                      const uint64_t *precomputedClutHash = nullptr) noexcept
        {
            if (outBuilt)
                *outBuilt = false;
            FlatTexBuildDesc desc{};
            bool canBuild = false;
            if (const uint32_t *hit = lookupOrDescribeMiss(
                    vram, state, clut, pageGens, epochGen, batchPin, outWShift, desc, canBuild, precomputedClutHash))
                return hit;

            if (!allowBuild || !canBuild)
                return nullptr;

            thread_local std::vector<uint32_t> scratch;
            scratch.resize(static_cast<size_t>(desc.texW) * static_cast<size_t>(desc.texH));
            fillPixels(vram, state.context.tex0, state.texa, clut, desc.texW, desc.texH, scratch.data());
            if (outBuilt)
                *outBuilt = true;
            outWShift = desc.wShift;
            return commitBuilt(desc, batchPin, scratch);
        }

        static void fillPixels(const uint8_t *vram,
                               const GSTex0Reg &tex,
                               const GSTexaReg &texa,
                               const uint32_t *clut,
                               int texW,
                               int texH,
                               uint32_t *dst) noexcept
        {
            extractTexRect(vram, nullptr, tex, texa, clut, 0u, 0u,
                           static_cast<uint32_t>(texW - 1),
                           static_cast<uint32_t>(texH - 1),
                           dst, static_cast<uint32_t>(texW));
        }

    private:

        std::vector<FlatTexEntry> m_slots;
        std::vector<FlatTexEntry> m_largeSlots;
        uint64_t m_useTick = 0u;
        const uint8_t *m_lastVramHashVram = nullptr;
        uint64_t m_lastVramHashPageGenSum = 0u;
        uint64_t m_lastVramHashVal = 0u;
        uint32_t m_lastVramHashTbp0 = 0u;
        uint32_t m_lastVramHashTbw = 0u;
        int m_lastVramHashW = 0;
        int m_lastVramHashH = 0;
        uint8_t m_lastVramHashPsm = 0u;
    };

    struct DeferredStateEntry
    {
        GSDrawState state{};
        FastTargetContext tgt{};
        int32_t clutIndex = -1;
        const uint32_t *flatTexPtr = nullptr;
        uint64_t gpuTexKey = 0u;
        uint8_t flatWShift = 0u;
    };

    struct DeferredTriData
    {
        GSVertex v0{};
        GSVertex v1{};
        GSVertex v2{};
        int minX = 0;
        int maxX = 0;
        int minY = 0;
        int maxY = 0;
        float base_w0 = 0.0f;
        float base_w1 = 0.0f;
        float stepX_w0 = 0.0f;
        float stepX_w1 = 0.0f;
        float stepY_w0 = 0.0f;
        float stepY_w1 = 0.0f;
    };

    struct DeferredSpriteData
    {
        GSVertex v0{};
        GSVertex v1{};
        int unclippedX0 = 0;
        int unclippedY0 = 0;
        int spanX = 1;
        int spanY = 1;
        int drawX0 = 0;
        int drawY0 = 0;
        int drawX1 = 0;
        int drawY1 = 0;
        uint32_t z1 = 0u;
        bool swapX = false;
        bool swapY = false;
    };

    struct DeferredPrimItem
    {
        bool isSprite = false;
        uint32_t stateIdx = 0u;
        int minY = 0;
        int maxY = 0;
        union
        {
            DeferredTriData tri;
            DeferredSpriteData spr;
        };
        DeferredPrimItem() noexcept : tri{} {}
    };

    GS_FORCE_INLINE uint32_t blend2dSubScanlines(uint32_t texA, uint32_t texB) noexcept
    {
        if (texA == texB)
            return texA;
        const uint32_t aA = texA >> 24u;
        const uint32_t aB = texB >> 24u;
        if (aA == 0u && aB == 0u)
            return 0u;
        uint32_t rA = texA & 0xFFu, gA = (texA >> 8u) & 0xFFu, bA = (texA >> 16u) & 0xFFu;
        uint32_t rB = texB & 0xFFu, gB = (texB >> 8u) & 0xFFu, bB = (texB >> 16u) & 0xFFu;
        if (aB > (aA << 1u))
        {
            rA = rB; gA = gB; bA = bB;
        }
        else if (aA > (aB << 1u))
        {
            rB = rA; gB = gA; bB = bA;
        }
        const uint32_t rMax = std::max(rA, rB), rMin = std::min(rA, rB);
        const uint32_t gMax = std::max(gA, gB), gMin = std::min(gA, gB);
        const uint32_t bMax = std::max(bA, bB), bMin = std::min(bA, bB);
        const uint32_t aMax = std::max(aA, aB), aMin = std::min(aA, aB);
        const uint32_t rOut = (rMax * 3u + rMin + 2u) >> 2u;
        const uint32_t gOut = (gMax * 3u + gMin + 2u) >> 2u;
        const uint32_t bOut = (bMax * 3u + bMin + 2u) >> 2u;
        const uint32_t aOut = (aMax * 3u + aMin + 2u) >> 2u;
        return rOut | (gOut << 8u) | (bOut << 16u) | (aOut << 24u);
    }

    template <bool kLinear, bool kFst>
    GS_FORCE_INLINE uint32_t sampleTriTexCoords(FastTexSampler &sampler,
                                                float coordU,
                                                float coordV,
                                                int &lastNearU,
                                                int &lastNearV,
                                                uint32_t &lastNearTexel,
                                                int &lastBiU0,
                                                int &lastBiV0,
                                                uint32_t &c00,
                                                uint32_t &c10,
                                                uint32_t &c01,
                                                uint32_t &c11,
                                                bool &biUniform) noexcept
    {
        if constexpr (kFst)
        {
            const uint16_t iu = static_cast<uint16_t>(std::max(0.0f, coordU));
            const uint16_t iv = static_cast<uint16_t>(std::max(0.0f, coordV));
            if constexpr (!kLinear)
            {
                const int su = static_cast<int>(iu >> 4);
                const int sv = static_cast<int>(iv >> 4);
                if (su != lastNearU || sv != lastNearV)
                {
                    lastNearU = su;
                    lastNearV = sv;
                    lastNearTexel = sampleTexelInline(sampler, su, sv);
                }
                return lastNearTexel;
            }
            else
            {
                const int shiftedU = static_cast<int>(iu) - 8;
                const int shiftedV = static_cast<int>(iv) - 8;
                const int u0 = (shiftedU >= 0) ? (shiftedU >> 4) : -1;
                const int v0i = (shiftedV >= 0) ? (shiftedV >> 4) : -1;
                if (u0 != lastBiU0 || v0i != lastBiV0)
                    sampleBilinearCornersInline(sampler, u0, v0i, lastBiU0, lastBiV0, c00, c10, c01, c11, biUniform);
                if (biUniform)
                    return c00;
                const int wfx = (shiftedU - (u0 << 4)) << 4;
                const int wfy = (shiftedV - (v0i << 4)) << 4;
                return lerpRgba4Weights(c00, c10, c01, c11, wfx, wfy);
            }
        }
        else
        {
            if constexpr (!kLinear)
            {
                const int su = static_cast<int>(coordU);
                const int sv = static_cast<int>(coordV);
                if (su != lastNearU || sv != lastNearV)
                {
                    lastNearU = su;
                    lastNearV = sv;
                    lastNearTexel = sampleTexelInline(sampler, su, sv);
                }
                return lastNearTexel;
            }
            else
            {
                const float sampleU = coordU - 0.5f;
                const float sampleV = coordV - 0.5f;
                const int u0 = fastFloorInt(sampleU);
                const int v0i = fastFloorInt(sampleV);
                if (u0 != lastBiU0 || v0i != lastBiV0)
                    sampleBilinearCornersInline(sampler, u0, v0i, lastBiU0, lastBiV0, c00, c10, c01, c11, biUniform);
                if (biUniform)
                    return c00;
                const float fx = sampleU - static_cast<float>(u0);
                const float fy = sampleV - static_cast<float>(v0i);
                return lerpRgba4(c00, c10, c01, c11, fx, fy);
            }
        }
    }

    template <bool kTme, bool kIip, bool kFastOpaque, bool kFge, bool kLinear, bool kFst>
    void rasterizeTriBandDirect(const DeferredTriData &td,
                                const GSDrawState &state,
                                const FastTargetContext &tgt,
                                FastTexSampler &sampler,
                                int bandY0,
                                int bandY1) noexcept
    {
        const int yStart = std::max(td.minY, bandY0);
        const int yEnd = std::min(td.maxY, bandY1);
        if (yStart > yEnd)
            return;

        if (tgt.ztestMethod == 0u || tgt.alphaAlwaysFailKeep)
            return;
        const bool needZ = (tgt.ztestMethod != 1u) || tgt.zWriteEnabled;
        const bool fbWriteEnabled = !tgt.fbWriteMaskedOut;
        if ((!needZ && !fbWriteEnabled) || (!fbWriteEnabled && !tgt.zWriteEnabled))
            return;

        const GSVertex &v0 = td.v0;
        const GSVertex &v1 = td.v1;
        const GSVertex &v2 = td.v2;
        const auto &tex = state.context.tex0;
        const float fTexW = static_cast<float>(state.textureWidth);
        const float fTexH = static_cast<float>(state.textureHeight);
        constexpr float kEdgeEpsilon = 1.0e-4f;
        const float maxDxBound = static_cast<float>(td.maxX - td.minX);
        const float skipDy = static_cast<float>(yStart - td.minY);
        float row_w0 = td.base_w0 + skipDy * td.stepY_w0;
        float row_w1 = td.base_w1 + skipDy * td.stepY_w1;
        const float stepX_w2 = -td.stepX_w0 - td.stepX_w1;

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
        __m128 v0ColorF = _mm_setzero_ps(), v1ColorF = _mm_setzero_ps(), v2ColorF = _mm_setzero_ps();
        __m128 dC0 = _mm_setzero_ps(), dC1 = _mm_setzero_ps(), dC_dx = _mm_setzero_ps();
        __m128 dC_dx2 = _mm_setzero_ps(), dC_dx3 = _mm_setzero_ps(), dC_dx4 = _mm_setzero_ps();
        if constexpr (kIip)
        {
            v0ColorF = _mm_set_ps(static_cast<float>(v0.a), static_cast<float>(v0.b), static_cast<float>(v0.g), static_cast<float>(v0.r));
            v1ColorF = _mm_set_ps(static_cast<float>(v1.a), static_cast<float>(v1.b), static_cast<float>(v1.g), static_cast<float>(v1.r));
            v2ColorF = _mm_set_ps(static_cast<float>(v2.a), static_cast<float>(v2.b), static_cast<float>(v2.g), static_cast<float>(v2.r));
            dC0 = _mm_sub_ps(v0ColorF, v2ColorF);
            dC1 = _mm_sub_ps(v1ColorF, v2ColorF);
            dC_dx = _mm_add_ps(_mm_mul_ps(dC0, _mm_set1_ps(td.stepX_w0)), _mm_mul_ps(dC1, _mm_set1_ps(td.stepX_w1)));
            dC_dx2 = _mm_mul_ps(dC_dx, _mm_set1_ps(2.0f));
            dC_dx3 = _mm_mul_ps(dC_dx, _mm_set1_ps(3.0f));
            dC_dx4 = _mm_mul_ps(dC_dx, _mm_set1_ps(4.0f));
        }
        const __m128i zeroVec = _mm_setzero_si128();
#else
        float r2f = 0.0f, dr0 = 0.0f, dr1 = 0.0f, dr_dx = 0.0f;
        float g2f = 0.0f, dg0 = 0.0f, dg1 = 0.0f, dg_dx = 0.0f;
        float b2f = 0.0f, db0 = 0.0f, db1 = 0.0f, db_dx = 0.0f;
        float a2f = 0.0f, da0 = 0.0f, da1 = 0.0f, da_dx = 0.0f;
        if constexpr (kIip)
        {
            r2f = static_cast<float>(v2.r); dr0 = static_cast<float>(v0.r) - r2f; dr1 = static_cast<float>(v1.r) - r2f;
            g2f = static_cast<float>(v2.g); dg0 = static_cast<float>(v0.g) - g2f; dg1 = static_cast<float>(v1.g) - g2f;
            b2f = static_cast<float>(v2.b); db0 = static_cast<float>(v0.b) - b2f; db1 = static_cast<float>(v1.b) - b2f;
            a2f = static_cast<float>(v2.a); da0 = static_cast<float>(v0.a) - a2f; da1 = static_cast<float>(v1.a) - a2f;
            dr_dx = dr0 * td.stepX_w0 + dr1 * td.stepX_w1;
            dg_dx = dg0 * td.stepX_w0 + dg1 * td.stepX_w1;
            db_dx = db0 * td.stepX_w0 + db1 * td.stepX_w1;
            da_dx = da0 * td.stepX_w0 + da1 * td.stepX_w1;
        }
#endif
        const uint32_t flatVertexPacked = pack32(v2.r, v2.g, v2.b, v2.a);
        const uint32_t fbaOrMask = tgt.forceFba ? 0x80000000u : 0u;

        double z2d = 0.0, dz0 = 0.0, dz1 = 0.0, dz_dx = 0.0;
        if (needZ)
        {
            z2d = static_cast<double>(v2.z);
            dz0 = static_cast<double>(v0.z) - z2d;
            dz1 = static_cast<double>(v1.z) - z2d;
            dz_dx = dz0 * static_cast<double>(td.stepX_w0) + dz1 * static_cast<double>(td.stepX_w1);
        }

        float fog2f = 0.0f, dfog0 = 0.0f, dfog1 = 0.0f, dfog_dx = 0.0f;
        if constexpr (kFge)
        {
            fog2f = static_cast<float>(v2.fog);
            dfog0 = static_cast<float>(v0.fog) - fog2f;
            dfog1 = static_cast<float>(v1.fog) - fog2f;
            dfog_dx = dfog0 * td.stepX_w0 + dfog1 * td.stepX_w1;
        }

        float u2f = 0.0f, du0 = 0.0f, du1 = 0.0f, du_dx = 0.0f;
        float v2f = 0.0f, dv0 = 0.0f, dv1 = 0.0f, dv_dx = 0.0f;
        float q2f = 1.0f, dq0 = 0.0f, dq1 = 0.0f, dq_dx = 0.0f;
        bool flatQ = true;
        float sw2 = 0.0f, dsw0 = 0.0f, dsw1 = 0.0f, dsw_dx = 0.0f;
        float th2 = 0.0f, dth0 = 0.0f, dth1 = 0.0f, dth_dx = 0.0f;
        if constexpr (kTme)
        {
            if constexpr (kFst)
            {
                u2f = static_cast<float>(v2.u);
                du0 = static_cast<float>(v0.u) - u2f;
                du1 = static_cast<float>(v1.u) - u2f;
                du_dx = du0 * td.stepX_w0 + du1 * td.stepX_w1;
                v2f = static_cast<float>(v2.v);
                dv0 = static_cast<float>(v0.v) - v2f;
                dv1 = static_cast<float>(v1.v) - v2f;
                dv_dx = dv0 * td.stepX_w0 + dv1 * td.stepX_w1;
            }
            else
            {
                q2f = v2.q;
                dq0 = v0.q - q2f;
                dq1 = v1.q - q2f;
                flatQ = (dq0 == 0.0f && dq1 == 0.0f);
                const float stScaleW = flatQ ? (fTexW / fabsQ(q2f)) : fTexW;
                const float stScaleH = flatQ ? (fTexH / fabsQ(q2f)) : fTexH;
                sw2 = v2.s * stScaleW;
                dsw0 = (v0.s - v2.s) * stScaleW;
                dsw1 = (v1.s - v2.s) * stScaleW;
                dsw_dx = dsw0 * td.stepX_w0 + dsw1 * td.stepX_w1;
                th2 = v2.t * stScaleH;
                dth0 = (v0.t - v2.t) * stScaleH;
                dth1 = (v1.t - v2.t) * stScaleH;
                dth_dx = dth0 * td.stepX_w0 + dth1 * td.stepX_w1;
                dq_dx = dq0 * td.stepX_w0 + dq1 * td.stepX_w1;
            }
        }

        int lastNearU = -0x7FFFFFFF, lastNearV = -0x7FFFFFFF;
        uint32_t lastNearTexel = 0u;
        int lastBiU0 = -0x7FFFFFFF, lastBiV0 = -0x7FFFFFFF;
        uint32_t c00 = 0u, c10 = 0u, c01 = 0u, c11 = 0u;
        bool biUniform = false;

        float du_dy_raw = 0.0f;
        float dv_dy_raw = 0.0f;
        float maxStepYTex = 0.0f;
        if constexpr (kTme)
        {
            if constexpr (kFst)
            {
                du_dy_raw = du0 * td.stepY_w0 + du1 * td.stepY_w1;
                dv_dy_raw = dv0 * td.stepY_w0 + dv1 * td.stepY_w1;
                maxStepYTex = std::max(std::fabs(du_dy_raw), std::fabs(dv_dy_raw)) * (1.0f / 16.0f);
            }
            else if (flatQ)
            {
                du_dy_raw = dsw0 * td.stepY_w0 + dsw1 * td.stepY_w1;
                dv_dy_raw = dth0 * td.stepY_w0 + dth1 * td.stepY_w1;
                maxStepYTex = std::max(std::fabs(du_dy_raw), std::fabs(dv_dy_raw));
            }
        }
        const bool uiSubScanline2x =
            kTme && flatQ && (v0.z == v1.z && v1.z == v2.z) &&
            (tgt.fbBasePage == 0u || tgt.fbBasePage == 160u) && tgt.fbw == 10u &&
            (maxStepYTex >= 1.25f && maxStepYTex <= 2.60f);

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
        const bool allowBlendSse =
            !tgt.alphaBlendEnabled || (tgt.asel <= 2u && tgt.bsel <= 2u && tgt.dsel <= 2u && tgt.csel <= 2u);
        const bool allowPsmSse =
            (!tgt.fbIsZFormat || tgt.fpsm == GS_PSM_Z24 || tgt.fpsm == GS_PSM_Z32) &&
            (!tgt.fbIs16 || tgt.fpsm == GS_PSM_CT16 || tgt.fpsm == GS_PSM_CT16S);
        const bool useTriSse4 =
            !uiSubScanline2x &&
            tgt.useDirectFb &&
            allowPsmSse &&
            !tgt.dateEnabled &&
            !tgt.pabe &&
            allowBlendSse &&
            (!kTme || (sampler.flatTex != nullptr && tex.tfx <= 1u &&
                       sampler.wrapU <= 2u && sampler.wrapV <= 2u &&
                       (sampler.wrapU != 2u || (sampler.minU <= sampler.maxU && static_cast<int>(sampler.maxU) < sampler.texW)) &&
                       (sampler.wrapV != 2u || (sampler.minV <= sampler.maxV && static_cast<int>(sampler.maxV) < sampler.texH))));

        const __m128i vAllOnes = _mm_set1_epi32(-1);
        const __m128i v255_16 = _mm_set1_epi16(255);
        const __m128i v128_16 = _mm_set1_epi16(128);
        const __m128i v256_16 = _mm_set1_epi16(256);
        const __m128i v255_32 = _mm_set1_epi32(255);
        const __m128i v256_32 = _mm_set1_epi32(256);
        const __m128i vMaskFFFF = _mm_set1_epi32(0xFFFF);
        const __m128i vMaskFFFFFF = _mm_set1_epi32(0x00FFFFFF);
        const __m128i v8_32 = _mm_set1_epi32(8);
        const __m128 v0123F = _mm_set_ps(3.0f, 2.0f, 1.0f, 0.0f);
        const __m128 vZeroF = _mm_setzero_ps();
        const __m128 vHalfF = _mm_set1_ps(0.5f);
        const __m128 vOnesF = _mm_set1_ps(1.0f);
        const __m128 v256F = _mm_set1_ps(256.0f);
        const __m128 vSignFloatMask = _mm_castsi128_ps(_mm_set1_epi32(static_cast<int>(0x80000000u)));
        const __m128 vEpsQ = _mm_set1_ps(1.0e-8f);
        const __m128d vZStep01 = _mm_set_pd(dz_dx, 0.0);
        const __m128d vZStep2 = _mm_set1_pd(2.0 * dz_dx);

        const __m128i vFlatPacked1 = _mm_cvtsi32_si128(static_cast<int>(flatVertexPacked));
        const __m128i vFlat16 = _mm_unpacklo_epi8(_mm_unpacklo_epi32(vFlatPacked1, vFlatPacked1), zeroVec);

        const uint32_t *const flatTex = sampler.flatTex;
        const uint8_t flatShift = sampler.flatWShift;
        const __m128i vTexWMask = _mm_set1_epi32(static_cast<int>(sampler.texWMask));
        const __m128i vTexHMask = _mm_set1_epi32(static_cast<int>(sampler.texHMask));
        const __m128i vTexWMax = _mm_set1_epi32(sampler.texW - 1);
        const __m128i vTexHMax = _mm_set1_epi32(sampler.texH - 1);
        const __m128i vMinU4 = _mm_set1_epi32(static_cast<int>(sampler.minU));
        const __m128i vMaxU4 = _mm_set1_epi32(static_cast<int>(sampler.maxU));
        const __m128i vMinV4 = _mm_set1_epi32(static_cast<int>(sampler.minV));
        const __m128i vMaxV4 = _mm_set1_epi32(static_cast<int>(sampler.maxV));
        const __m128i vFogRgb16 = _mm_set_epi16(
            0, static_cast<short>(tgt.fogB), static_cast<short>(tgt.fogG), static_cast<short>(tgt.fogR),
            0, static_cast<short>(tgt.fogB), static_cast<short>(tgt.fogG), static_cast<short>(tgt.fogR));
        const __m128i vRgb16Mask = _mm_set_epi16(0, -1, -1, -1, 0, -1, -1, -1);
        const bool preserveTop24 = tgt.fbIs24;
        const bool ct24BlendAlpha = (tgt.fpsm == GS_PSM_CT24);
        const uint32_t effFbmsk = preserveTop24 ? (tgt.fbmsk | 0xFF000000u) : tgt.fbmsk;
        const bool hasFbmsk = (effFbmsk != 0u);
        const bool ate = tgt.alphaTestEffective;
        const uint8_t atst = static_cast<uint8_t>((tgt.testReg >> 1) & 0x7u);
        const uint8_t aref = static_cast<uint8_t>((tgt.testReg >> 4) & 0xFFu);
        const uint8_t afail = static_cast<uint8_t>((tgt.testReg >> 12) & 0x3u);
        const bool afailRgbOnly = (ate && afail == 3u && tgt.fpsm == GS_PSM_CT32);
        const bool fbaAlpha = tgt.forceFba && !preserveTop24;
        const __m128i vRgbByteMask4 = _mm_set1_epi32(0x00FFFFFF);
        const __m128i vAlphaByteMask4 = _mm_set1_epi32(static_cast<int>(0xFF000000u));
        const __m128i vAlpha0x80Mask4 = _mm_set1_epi32(static_cast<int>(0x80000000u));
        const __m128i vFbaMask4 = _mm_set1_epi32(fbaAlpha ? static_cast<int>(0x80000000u) : 0);
        const __m128i vNotEffFbmsk4 = _mm_set1_epi32(static_cast<int>(~effFbmsk));
        const __m128i vAref4 = _mm_set1_epi32(static_cast<int>(aref));
        const __m128i vFixAlpha16 = _mm_set1_epi16(static_cast<short>(tgt.alphaFix));

        auto wrapCoord4 = [&](__m128i c4, uint8_t mode, const __m128i &vMask,
                              const __m128i &vMaxSize, const __m128i &vRMin, const __m128i &vRMax) noexcept -> __m128i
        {
            if (mode == 0u)
                return _mm_and_si128(c4, vMask);
            if (mode == 1u)
                return sse2MinEpi32(sse2MaxEpi32(c4, zeroVec), vMaxSize);
            return sse2MinEpi32(sse2MaxEpi32(c4, vRMin), vRMax);
        };

        auto loadFbRaw4 = [&](const uint8_t *fbPagePtr, const uint16_t *fbRowOff, uint32_t cxBase) noexcept -> __m128i
        {
            if (tgt.fbIs16)
            {
                const uint64_t p16 =
                    static_cast<uint64_t>(loadU16(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase + 0u]) << 1u))) |
                    (static_cast<uint64_t>(loadU16(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase + 1u]) << 1u))) << 16u) |
                    (static_cast<uint64_t>(loadU16(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase + 2u]) << 1u))) << 32u) |
                    (static_cast<uint64_t>(loadU16(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase + 3u]) << 1u))) << 48u);
                return sse2Rgba5551ToRgba8888_4(p16);
            }
            return _mm_unpacklo_epi64(
                _mm_loadl_epi64(reinterpret_cast<const __m128i *>(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase]) << 2u))),
                _mm_loadl_epi64(reinterpret_cast<const __m128i *>(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase + 2u]) << 2u))));
        };

        auto storeFbRaw4 = [&](uint8_t *fbPagePtr, const uint16_t *fbRowOff, uint32_t cxBase, const __m128i out4) noexcept
        {
            if (tgt.fbIs16)
            {
                const uint64_t p16 = sse2Rgba8888ToRgba5551_4(out4);
                storeU16(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase + 0u]) << 1u), static_cast<uint16_t>(p16));
                storeU16(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase + 1u]) << 1u), static_cast<uint16_t>(p16 >> 16u));
                storeU16(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase + 2u]) << 1u), static_cast<uint16_t>(p16 >> 32u));
                storeU16(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase + 3u]) << 1u), static_cast<uint16_t>(p16 >> 48u));
            }
            else
            {
                _mm_storel_epi64(reinterpret_cast<__m128i *>(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase]) << 2u)), out4);
                _mm_storel_epi64(reinterpret_cast<__m128i *>(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase + 2u]) << 2u)), _mm_unpackhi_epi64(out4, out4));
            }
        };

        auto loadZRaw4 = [&](const uint8_t *zPagePtr, const uint16_t *zRowOff, uint32_t cxBase) noexcept -> __m128i
        {
            if (tgt.zIs16)
            {
                return _mm_set_epi32(
                    static_cast<int>(loadU16(zPagePtr + (static_cast<uint32_t>(zRowOff[cxBase + 3u]) << 1u))),
                    static_cast<int>(loadU16(zPagePtr + (static_cast<uint32_t>(zRowOff[cxBase + 2u]) << 1u))),
                    static_cast<int>(loadU16(zPagePtr + (static_cast<uint32_t>(zRowOff[cxBase + 1u]) << 1u))),
                    static_cast<int>(loadU16(zPagePtr + (static_cast<uint32_t>(zRowOff[cxBase + 0u]) << 1u))));
            }
            return _mm_unpacklo_epi64(
                _mm_loadl_epi64(reinterpret_cast<const __m128i *>(zPagePtr + (static_cast<uint32_t>(zRowOff[cxBase]) << 2u))),
                _mm_loadl_epi64(reinterpret_cast<const __m128i *>(zPagePtr + (static_cast<uint32_t>(zRowOff[cxBase + 2u]) << 2u))));
        };

        auto storeZRaw4 = [&](uint8_t *zPagePtr, const uint16_t *zRowOff, uint32_t cxBase, const __m128i wz4) noexcept
        {
            if (tgt.zIs16)
            {
                alignas(16) uint32_t tmp[4];
                _mm_store_si128(reinterpret_cast<__m128i *>(tmp), wz4);
                storeU16(zPagePtr + (static_cast<uint32_t>(zRowOff[cxBase + 0u]) << 1u), static_cast<uint16_t>(tmp[0]));
                storeU16(zPagePtr + (static_cast<uint32_t>(zRowOff[cxBase + 1u]) << 1u), static_cast<uint16_t>(tmp[1]));
                storeU16(zPagePtr + (static_cast<uint32_t>(zRowOff[cxBase + 2u]) << 1u), static_cast<uint16_t>(tmp[2]));
                storeU16(zPagePtr + (static_cast<uint32_t>(zRowOff[cxBase + 3u]) << 1u), static_cast<uint16_t>(tmp[3]));
            }
            else
            {
                _mm_storel_epi64(reinterpret_cast<__m128i *>(zPagePtr + (static_cast<uint32_t>(zRowOff[cxBase]) << 2u)), wz4);
                _mm_storel_epi64(reinterpret_cast<__m128i *>(zPagePtr + (static_cast<uint32_t>(zRowOff[cxBase + 2u]) << 2u)), _mm_unpackhi_epi64(wz4, wz4));
            }
        };

        const bool zFitsSigned31 = !needZ ||
            (std::min({v0.z, v1.z, v2.z}) >= 0.0 && std::max({v0.z, v1.z, v2.z}) < static_cast<double>(0x7FFF0000u));

#if defined(__AVX2__)
        const __m256i v256Zero = _mm256_setzero_si256();
        const __m256i v256AllOnes = _mm256_set1_epi32(-1);
        const __m256i v256_255_16 = _mm256_set1_epi16(255);
        const __m256i v256_128_16 = _mm256_set1_epi16(128);
        const __m256i v256_256_16 = _mm256_set1_epi16(256);
        const __m256i v256_255_32 = _mm256_set1_epi32(255);
        const __m256i v256_256_32 = _mm256_set1_epi32(256);
        const __m256i v256MaskFFFF = _mm256_set1_epi32(0xFFFF);
        const __m256i v256MaskFFFFFF = _mm256_set1_epi32(0x00FFFFFF);
        const __m256i v256_8_32 = _mm256_set1_epi32(8);
        const __m256 v256_01234567F = _mm256_set_ps(7.0f, 6.0f, 5.0f, 4.0f, 3.0f, 2.0f, 1.0f, 0.0f);
        const __m256 v256ZeroF = _mm256_setzero_ps();
        const __m256 v256HalfF = _mm256_set1_ps(0.5f);
        const __m256 v256OnesF = _mm256_set1_ps(1.0f);
        const __m256 v256_256F = _mm256_set1_ps(256.0f);
        const __m256 v256SignFloatMask = _mm256_castsi256_ps(_mm256_set1_epi32(static_cast<int>(0x80000000u)));
        const __m256 v256EpsQ = _mm256_set1_ps(1.0e-8f);
        const __m256d v256ZStep0123 = _mm256_set_pd(3.0 * dz_dx, 2.0 * dz_dx, dz_dx, 0.0);
        const __m256d v256ZStep4 = _mm256_set1_pd(4.0 * dz_dx);
        const __m256i v256Flat16 = _mm256_set_m128i(vFlat16, vFlat16);
        const __m256i v256TexWMask = _mm256_set1_epi32(static_cast<int>(sampler.texWMask));
        const __m256i v256TexHMask = _mm256_set1_epi32(static_cast<int>(sampler.texHMask));
        const __m256i v256TexWMax = _mm256_set1_epi32(sampler.texW - 1);
        const __m256i v256TexHMax = _mm256_set1_epi32(sampler.texH - 1);
        const __m256i v256MinU = _mm256_set1_epi32(static_cast<int>(sampler.minU));
        const __m256i v256MaxU = _mm256_set1_epi32(static_cast<int>(sampler.maxU));
        const __m256i v256MinV = _mm256_set1_epi32(static_cast<int>(sampler.minV));
        const __m256i v256MaxV = _mm256_set1_epi32(static_cast<int>(sampler.maxV));
        const __m256i v256FogRgb16 = _mm256_set_m128i(vFogRgb16, vFogRgb16);
        const __m256i v256Rgb16Mask = _mm256_set_m128i(vRgb16Mask, vRgb16Mask);
        const __m256i v256RgbByteMask = _mm256_set1_epi32(0x00FFFFFF);
        const __m256i v256AlphaByteMask = _mm256_set1_epi32(static_cast<int>(0xFF000000u));
        const __m256i v256Alpha0x80Mask = _mm256_set1_epi32(static_cast<int>(0x80000000u));
        const __m256i v256FbaMask = _mm256_set1_epi32(fbaAlpha ? static_cast<int>(0x80000000u) : 0);
        const __m256i v256NotEffFbmsk = _mm256_set1_epi32(static_cast<int>(~effFbmsk));
        const __m256i v256Aref = _mm256_set1_epi32(static_cast<int>(aref));
        const __m256i v256FixAlpha16 = _mm256_set1_epi16(static_cast<short>(tgt.alphaFix));

        auto wrapCoord8 = [&](__m256i c8, uint8_t mode, const __m256i &vMask,
                              const __m256i &vMaxSize, const __m256i &vRMin, const __m256i &vRMax) noexcept -> __m256i
        {
            if (mode == 0u)
                return _mm256_and_si256(c8, vMask);
            if (mode == 1u)
                return _mm256_min_epi32(_mm256_max_epi32(c8, v256Zero), vMaxSize);
            return _mm256_min_epi32(_mm256_max_epi32(c8, vRMin), vRMax);
        };

        auto loadFbRaw8 = [&](const uint8_t *fbPagePtr, const uint16_t *fbRowOff, uint32_t cxBase) noexcept -> __m256i
        {
            return _mm256_set_m128i(
                loadFbRaw4(fbPagePtr, fbRowOff, cxBase + 4u),
                loadFbRaw4(fbPagePtr, fbRowOff, cxBase));
        };

        auto storeFbRaw8 = [&](uint8_t *fbPagePtr, const uint16_t *fbRowOff, uint32_t cxBase, const __m256i out8) noexcept
        {
            storeFbRaw4(fbPagePtr, fbRowOff, cxBase, _mm256_castsi256_si128(out8));
            storeFbRaw4(fbPagePtr, fbRowOff, cxBase + 4u, _mm256_extracti128_si256(out8, 1));
        };

        auto loadZRaw8 = [&](const uint8_t *zPagePtr, const uint16_t *zRowOff, uint32_t cxBase) noexcept -> __m256i
        {
            return _mm256_set_m128i(
                loadZRaw4(zPagePtr, zRowOff, cxBase + 4u),
                loadZRaw4(zPagePtr, zRowOff, cxBase));
        };

        auto storeZRaw8 = [&](uint8_t *zPagePtr, const uint16_t *zRowOff, uint32_t cxBase, const __m256i wz8) noexcept
        {
            storeZRaw4(zPagePtr, zRowOff, cxBase, _mm256_castsi256_si128(wz8));
            storeZRaw4(zPagePtr, zRowOff, cxBase + 4u, _mm256_extracti128_si256(wz8, 1));
        };
#endif
#endif

        for (int y = yStart; y <= yEnd; ++y)
        {
            float dxMin = 0.0f;
            float dxMax = maxDxBound;
            const float row_w2 = 1.0f - row_w0 - row_w1;
            auto clipEdge = [&](float wStart, float sx) noexcept -> bool
            {
                if (sx > 1.0e-9f)
                {
                    const float enter = (-kEdgeEpsilon - wStart) / sx;
                    if (enter > dxMin)
                        dxMin = enter;
                }
                else if (sx < -1.0e-9f)
                {
                    const float leave = (-kEdgeEpsilon - wStart) / sx;
                    if (leave < dxMax)
                        dxMax = leave;
                }
                else if (wStart < -kEdgeEpsilon)
                {
                    return false;
                }
                return dxMin <= dxMax;
            };

            if (!clipEdge(row_w0, td.stepX_w0) ||
                !clipEdge(row_w1, td.stepX_w1) ||
                !clipEdge(row_w2, stepX_w2))
            {
                row_w0 += td.stepY_w0;
                row_w1 += td.stepY_w1;
                continue;
            }

            const int xStart = clampInt(td.minX + static_cast<int>(std::ceil(dxMin - 1.0e-3f)), td.minX, td.maxX);
            const int xEnd = clampInt(td.minX + static_cast<int>(std::floor(dxMax + 1.0e-3f)), td.minX, td.maxX);
            if (xStart > xEnd)
            {
                row_w0 += td.stepY_w0;
                row_w1 += td.stepY_w1;
                continue;
            }

            const float skipDxL = static_cast<float>(xStart - td.minX);
            float w0L = row_w0 + skipDxL * td.stepX_w0;
            float w1L = row_w1 + skipDxL * td.stepX_w1;
            int xL = xStart;
            while (xL <= xEnd)
            {
                const float w2L = 1.0f - w0L - w1L;
                if (w0L >= -kEdgeEpsilon && w1L >= -kEdgeEpsilon && w2L >= -kEdgeEpsilon)
                    break;
                w0L += td.stepX_w0;
                w1L += td.stepX_w1;
                ++xL;
            }
            if (xL > xEnd)
            {
                row_w0 += td.stepY_w0;
                row_w1 += td.stepY_w1;
                continue;
            }

            const float skipDxR = static_cast<float>(xEnd - td.minX);
            float w0R = row_w0 + skipDxR * td.stepX_w0;
            float w1R = row_w1 + skipDxR * td.stepX_w1;
            int xR = xEnd;
            while (xR >= xL)
            {
                const float w2R = 1.0f - w0R - w1R;
                if (w0R >= -kEdgeEpsilon && w1R >= -kEdgeEpsilon && w2R >= -kEdgeEpsilon)
                    break;
                w0R -= td.stepX_w0;
                w1R -= td.stepX_w1;
                --xR;
            }
            if (xL > xR)
            {
                row_w0 += td.stepY_w0;
                row_w1 += td.stepY_w1;
                continue;
            }

            double curZ = needZ ? (z2d + static_cast<double>(w0L) * dz0 + static_cast<double>(w1L) * dz1) : 0.0;
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
            __m128 curC = _mm_setzero_ps();
            if constexpr (kIip)
                curC = _mm_add_ps(v2ColorF, _mm_add_ps(_mm_mul_ps(dC0, _mm_set1_ps(w0L)), _mm_mul_ps(dC1, _mm_set1_ps(w1L))));
#else
            float curR = 0.0f, curG = 0.0f, curB = 0.0f, curA = 0.0f;
            if constexpr (kIip)
            {
                curR = r2f + w0L * dr0 + w1L * dr1;
                curG = g2f + w0L * dg0 + w1L * dg1;
                curB = b2f + w0L * db0 + w1L * db1;
                curA = a2f + w0L * da0 + w1L * da1;
            }
#endif
            float curFog = kFge ? (fog2f + w0L * dfog0 + w1L * dfog1) : 0.0f;
            float curU = (kTme && kFst) ? (u2f + w0L * du0 + w1L * du1) : 0.0f;
            float curV = (kTme && kFst) ? (v2f + w0L * dv0 + w1L * dv1) : 0.0f;
            float curSw = (kTme && !kFst) ? (sw2 + w0L * dsw0 + w1L * dsw1) : 0.0f;
            float curTh = (kTme && !kFst) ? (th2 + w0L * dth0 + w1L * dth1) : 0.0f;
            float curQ = (kTme && !kFst && !flatQ) ? (q2f + w0L * dq0 + w1L * dq1) : 1.0f;

            uint32_t fbPageRow = 0u;
            const uint16_t *fbRowOff = (fbWriteEnabled || tgt.dateEnabled) ? getFbRowOffsets(tgt, y, fbPageRow) : nullptr;
            uint32_t zPageRow = 0u;
            const uint16_t *zRowOff = needZ ? getZRowOffsets(tgt, y, zPageRow) : nullptr;

            auto emitScalarPixel = [&](int x, uint8_t *fbPagePtr, uint8_t *zPagePtr) noexcept
            {
                uint32_t iz = 0u;
                if (needZ)
                {
                    const double zHere = curZ;
                    curZ += dz_dx;
                    iz = static_cast<uint32_t>(zHere + 0.5);
                }
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
                __m128 cfHere;
                if constexpr (kIip)
                {
                    cfHere = curC;
                    curC = _mm_add_ps(curC, dC_dx);
                }
#else
                float rHere = 0.0f, gHere = 0.0f, bHere = 0.0f, aHere = 0.0f;
                if constexpr (kIip)
                {
                    rHere = curR; curR += dr_dx;
                    gHere = curG; curG += dg_dx;
                    bHere = curB; curB += db_dx;
                    aHere = curA; curA += da_dx;
                }
#endif
                float fogHere = 0.0f;
                if constexpr (kFge)
                {
                    fogHere = curFog;
                    curFog += dfog_dx;
                }
                float uHere = 0.0f, vHere = 0.0f, swHere = 0.0f, thHere = 0.0f, qHere = 1.0f;
                if constexpr (kTme)
                {
                    if constexpr (kFst)
                    {
                        uHere = curU;
                        curU += du_dx;
                        vHere = curV;
                        curV += dv_dx;
                    }
                    else
                    {
                        swHere = curSw;
                        curSw += dsw_dx;
                        thHere = curTh;
                        curTh += dth_dx;
                        if (!flatQ)
                        {
                            qHere = curQ;
                            curQ += dq_dx;
                        }
                    }
                }

                uint8_t *const zPx = zRowOff ? zPxAt(zPagePtr, zRowOff, x, tgt.zIs16) : nullptr;
                bool earlyZPassed = false;
                if (tgt.canDoEarlyZ)
                {
                    const uint32_t storedZ = readZAtPtr(tgt.zpsm, zPx);
                    if (!zTestPass(tgt.ztestMethod, iz, storedZ))
                        return;
                    earlyZPassed = true;
                }
                else if (tgt.ztestMethod == 1u)
                {
                    earlyZPassed = true;
                }

                uint32_t outPixel;
                if constexpr (kIip)
                {
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
                    const __m128i packed = _mm_packus_epi16(_mm_packs_epi32(_mm_cvttps_epi32(cfHere), zeroVec), zeroVec);
                    outPixel = static_cast<uint32_t>(_mm_cvtsi128_si32(packed));
#else
                    outPixel = pack32(
                        clampU8(static_cast<int>(rHere)),
                        clampU8(static_cast<int>(gHere)),
                        clampU8(static_cast<int>(bHere)),
                        clampU8(static_cast<int>(aHere)));
#endif
                }
                else
                {
                    outPixel = flatVertexPacked;
                }

                if constexpr (kTme)
                {
                    uint32_t texel;
                    if constexpr (kFst)
                    {
                        if (uiSubScanline2x)
                        {
                            const uint32_t tA = sampleTriTexCoords<kLinear, true>(
                                sampler, uHere - 0.25f * du_dy_raw, vHere - 0.25f * dv_dy_raw,
                                lastNearU, lastNearV, lastNearTexel, lastBiU0, lastBiV0,
                                c00, c10, c01, c11, biUniform);
                            const uint32_t tB = sampleTriTexCoords<kLinear, true>(
                                sampler, uHere + 0.25f * du_dy_raw, vHere + 0.25f * dv_dy_raw,
                                lastNearU, lastNearV, lastNearTexel, lastBiU0, lastBiV0,
                                c00, c10, c01, c11, biUniform);
                            texel = blend2dSubScanlines(tA, tB);
                        }
                        else
                        {
                            texel = sampleTriTexCoords<kLinear, true>(
                                sampler, uHere, vHere,
                                lastNearU, lastNearV, lastNearTexel, lastBiU0, lastBiV0,
                                c00, c10, c01, c11, biUniform);
                        }
                    }
                    else
                    {
                        float texUf, texVf;
                        if (flatQ)
                        {
                            texUf = swHere;
                            texVf = thHere;
                        }
                        else
                        {
                            const float invQ = 1.0f / fabsQ(qHere);
                            texUf = swHere * invQ;
                            texVf = thHere * invQ;
                        }
                        if (uiSubScanline2x)
                        {
                            const uint32_t tA = sampleTriTexCoords<kLinear, false>(
                                sampler, texUf - 0.25f * du_dy_raw, texVf - 0.25f * dv_dy_raw,
                                lastNearU, lastNearV, lastNearTexel, lastBiU0, lastBiV0,
                                c00, c10, c01, c11, biUniform);
                            const uint32_t tB = sampleTriTexCoords<kLinear, false>(
                                sampler, texUf + 0.25f * du_dy_raw, texVf + 0.25f * dv_dy_raw,
                                lastNearU, lastNearV, lastNearTexel, lastBiU0, lastBiV0,
                                c00, c10, c01, c11, biUniform);
                            texel = blend2dSubScanlines(tA, tB);
                        }
                        else
                        {
                            texel = sampleTriTexCoords<kLinear, false>(
                                sampler, texUf, texVf,
                                lastNearU, lastNearV, lastNearTexel, lastBiU0, lastBiV0,
                                c00, c10, c01, c11, biUniform);
                        }
                    }
                    outPixel = combineTexturePacked32(tex, outPixel, texel);
                }

                if constexpr (kFge)
                {
                    uint8_t r = static_cast<uint8_t>(outPixel & 0xFFu);
                    uint8_t g = static_cast<uint8_t>((outPixel >> 8) & 0xFFu);
                    uint8_t b = static_cast<uint8_t>((outPixel >> 16) & 0xFFu);
                    const uint8_t a = static_cast<uint8_t>((outPixel >> 24) & 0xFFu);
                    const uint8_t fog = clampU8(static_cast<int>(fogHere));
                    applyFogRgb(r, g, b, fog, tgt);
                    outPixel = pack32(r, g, b, a);
                }

                uint8_t *const fbPx = fbRowOff ? fbPxAt(fbPagePtr, fbRowOff, x, tgt.fbIs16) : nullptr;
                if constexpr (kFastOpaque)
                {
                    if (fbRowOff)
                        writeFbDirectAtPtr(tgt, fbPx, outPixel | fbaOrMask, false, 0u);
                    if (tgt.zWriteEnabled)
                        writeZAtPtr(tgt.zpsm, zPx, iz);
                }
                else
                {
                    emitFragmentFast(
                        tgt, fbPx, zPx, earlyZPassed,
                        static_cast<uint8_t>(outPixel & 0xFFu),
                        static_cast<uint8_t>((outPixel >> 8) & 0xFFu),
                        static_cast<uint8_t>((outPixel >> 16) & 0xFFu),
                        static_cast<uint8_t>((outPixel >> 24) & 0xFFu),
                        iz);
                }
            };

            for (int segStart = xL; segStart <= xR;)
            {
                const uint32_t col = static_cast<uint32_t>(segStart) >> 6;
                const int segEnd = std::min(xR, (segStart & ~63) + 63);
                uint8_t *const fbPagePtr = fbRowOff ? (tgt.vram + (((fbPageRow + col) & 511u) << 13)) : nullptr;
                uint8_t *const zPagePtr = zRowOff ? (tgt.vram + (((zPageRow + col) & 511u) << 13)) : nullptr;

                int x = segStart;
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
                if (useTriSse4 && (!fbWriteEnabled || fbRowOff != nullptr) && (!needZ || zRowOff != nullptr))
                {
                    if ((x & 1) != 0 && x <= segEnd)
                        emitScalarPixel(x++, fbPagePtr, zPagePtr);

                    uint32_t cx = static_cast<uint32_t>(x) & 63u;
                    auto loadPairCols = [](const uint32_t *row, uint32_t ua, uint32_t ub) noexcept -> __m128i
                    {
                        if (ub == ua + 1u)
                            return _mm_loadl_epi64(reinterpret_cast<const __m128i *>(row + ua));
                        return _mm_unpacklo_epi32(
                            _mm_cvtsi32_si128(static_cast<int>(row[ua])),
                            _mm_cvtsi32_si128(static_cast<int>(row[ub])));
                    };

#if defined(__AVX2__)
                    if (zFitsSigned31 && x + 7 <= segEnd)
                    {
                        const __m256 v256_dC_dx1 = _mm256_insertf128_ps(_mm256_castps128_ps256(dC_dx), dC_dx, 1);
                        const __m256 v256_dC_dx2 = _mm256_insertf128_ps(_mm256_castps128_ps256(dC_dx2), dC_dx2, 1);
                        const __m256 v256_dC_dx3 = _mm256_insertf128_ps(_mm256_castps128_ps256(dC_dx3), dC_dx3, 1);
                        const __m128 dC_dx8 = _mm_add_ps(dC_dx4, dC_dx4);

                        while (x + 7 <= segEnd)
                        {
                            __m256i iz8 = v256Zero;
                            __m256i zRaw8 = v256Zero;
                            bool haveZRaw8 = false;
                            int zPassBitMask8 = 0xFF;
                            __m256i zPassMask8 = v256AllOnes;

                            if (needZ)
                            {
                                const __m256d z0123d = _mm256_add_pd(_mm256_set1_pd(curZ + 0.5), v256ZStep0123);
                                const __m256d z4567d = _mm256_add_pd(z0123d, v256ZStep4);
                                curZ += 8.0 * dz_dx;
                                iz8 = _mm256_set_m128i(_mm256_cvttpd_epi32(z4567d), _mm256_cvttpd_epi32(z0123d));

                                if (tgt.canDoEarlyZ)
                                {
                                    zRaw8 = loadZRaw8(zPagePtr, zRowOff, cx);
                                    haveZRaw8 = true;
                                    const __m256i sz8 = (tgt.zpsm == GS_PSM_Z24)
                                                            ? _mm256_and_si256(zRaw8, v256MaskFFFFFF)
                                                            : zRaw8;
                                    const __m256i izKey8 = _mm256_xor_si256(iz8, v256Alpha0x80Mask);
                                    const __m256i szKey8 = _mm256_xor_si256(sz8, v256Alpha0x80Mask);
                                    zPassMask8 = (tgt.ztestMethod == 2u)
                                                     ? _mm256_xor_si256(_mm256_cmpgt_epi32(szKey8, izKey8), v256AllOnes)
                                                     : _mm256_cmpgt_epi32(izKey8, szKey8);
                                    zPassBitMask8 = _mm256_movemask_ps(_mm256_castsi256_ps(zPassMask8));
                                    if (zPassBitMask8 == 0)
                                    {
                                        if constexpr (kIip) curC = _mm_add_ps(curC, dC_dx8);
                                        if constexpr (kFge) curFog += 8.0f * dfog_dx;
                                        if constexpr (kTme && kFst)
                                        {
                                            curU += 8.0f * du_dx;
                                            curV += 8.0f * dv_dx;
                                        }
                                        else if constexpr (kTme && !kFst)
                                        {
                                            curSw += 8.0f * dsw_dx;
                                            curTh += 8.0f * dth_dx;
                                            if (!flatQ)
                                                curQ += 8.0f * dq_dx;
                                        }
                                        x += 8;
                                        cx += 8u;
                                        continue;
                                    }
                                }
                            }

                            __m256i lo16, hi16;
                            if constexpr (kIip)
                            {
                                const __m256 c04 = _mm256_insertf128_ps(_mm256_castps128_ps256(curC), _mm_add_ps(curC, dC_dx4), 1);
                                curC = _mm_add_ps(curC, dC_dx8);
                                lo16 = _mm256_packs_epi32(
                                    _mm256_cvttps_epi32(c04),
                                    _mm256_cvttps_epi32(_mm256_add_ps(c04, v256_dC_dx1)));
                                hi16 = _mm256_packs_epi32(
                                    _mm256_cvttps_epi32(_mm256_add_ps(c04, v256_dC_dx2)),
                                    _mm256_cvttps_epi32(_mm256_add_ps(c04, v256_dC_dx3)));
                                lo16 = _mm256_min_epi16(_mm256_max_epi16(lo16, v256Zero), v256_255_16);
                                hi16 = _mm256_min_epi16(_mm256_max_epi16(hi16, v256Zero), v256_255_16);
                            }
                            else
                            {
                                lo16 = v256Flat16;
                                hi16 = v256Flat16;
                            }

                            if constexpr (kTme)
                            {
                                __m256 u8, v8;
                                if constexpr (kFst)
                                {
                                    u8 = _mm256_add_ps(_mm256_set1_ps(curU), _mm256_mul_ps(v256_01234567F, _mm256_set1_ps(du_dx)));
                                    v8 = _mm256_add_ps(_mm256_set1_ps(curV), _mm256_mul_ps(v256_01234567F, _mm256_set1_ps(dv_dx)));
                                    curU += 8.0f * du_dx;
                                    curV += 8.0f * dv_dx;
                                }
                                else
                                {
                                    const __m256 sw8 = _mm256_add_ps(_mm256_set1_ps(curSw), _mm256_mul_ps(v256_01234567F, _mm256_set1_ps(dsw_dx)));
                                    const __m256 th8 = _mm256_add_ps(_mm256_set1_ps(curTh), _mm256_mul_ps(v256_01234567F, _mm256_set1_ps(dth_dx)));
                                    curSw += 8.0f * dsw_dx;
                                    curTh += 8.0f * dth_dx;
                                    if (flatQ)
                                    {
                                        u8 = sw8;
                                        v8 = th8;
                                    }
                                    else
                                    {
                                        const __m256 q8 = _mm256_add_ps(_mm256_set1_ps(curQ), _mm256_mul_ps(v256_01234567F, _mm256_set1_ps(dq_dx)));
                                        curQ += 8.0f * dq_dx;
                                        const __m256 absQ8 = _mm256_andnot_ps(v256SignFloatMask, q8);
                                        const __m256 goodQ = _mm256_cmp_ps(absQ8, v256EpsQ, _CMP_GT_OQ);
                                        const __m256 safeQ = _mm256_or_ps(_mm256_and_ps(goodQ, q8), _mm256_andnot_ps(goodQ, v256OnesF));
                                        const __m256 invQ8 = _mm256_div_ps(v256OnesF, safeQ);
                                        u8 = _mm256_mul_ps(sw8, invQ8);
                                        v8 = _mm256_mul_ps(th8, invQ8);
                                    }
                                }

                                __m256i texLo16, texHi16;
                                if constexpr (!kLinear)
                                {
                                    __m256i su8, sv8;
                                    if constexpr (kFst)
                                    {
                                        su8 = _mm256_srli_epi32(_mm256_and_si256(_mm256_cvttps_epi32(_mm256_max_ps(u8, v256ZeroF)), v256MaskFFFF), 4);
                                        sv8 = _mm256_srli_epi32(_mm256_and_si256(_mm256_cvttps_epi32(_mm256_max_ps(v8, v256ZeroF)), v256MaskFFFF), 4);
                                    }
                                    else
                                    {
                                        su8 = _mm256_cvttps_epi32(u8);
                                        sv8 = _mm256_cvttps_epi32(v8);
                                    }
                                    const __m256i wu8 = wrapCoord8(su8, sampler.wrapU, v256TexWMask, v256TexWMax, v256MinU, v256MaxU);
                                    const __m256i wv8 = wrapCoord8(sv8, sampler.wrapV, v256TexHMask, v256TexHMax, v256MinV, v256MaxV);
                                    const __m256i idx8 = _mm256_add_epi32(_mm256_slli_epi32(wv8, flatShift), wu8);
                                    const __m256i tex8 = _mm256_i32gather_epi32(reinterpret_cast<const int *>(flatTex), idx8, 4);
                                    texLo16 = _mm256_unpacklo_epi8(tex8, v256Zero);
                                    texHi16 = _mm256_unpackhi_epi8(tex8, v256Zero);
                                }
                                else
                                {
                                    __m256i u0_8, v0_8, wfx8, wfy8;
                                    if constexpr (kFst)
                                    {
                                        const __m256i iu8 = _mm256_and_si256(_mm256_cvttps_epi32(_mm256_max_ps(u8, v256ZeroF)), v256MaskFFFF);
                                        const __m256i iv8 = _mm256_and_si256(_mm256_cvttps_epi32(_mm256_max_ps(v8, v256ZeroF)), v256MaskFFFF);
                                        const __m256i shu8 = _mm256_sub_epi32(iu8, v256_8_32);
                                        const __m256i shv8 = _mm256_sub_epi32(iv8, v256_8_32);
                                        u0_8 = _mm256_srai_epi32(shu8, 4);
                                        v0_8 = _mm256_srai_epi32(shv8, 4);
                                        wfx8 = _mm256_slli_epi32(_mm256_sub_epi32(shu8, _mm256_slli_epi32(u0_8, 4)), 4);
                                        wfy8 = _mm256_slli_epi32(_mm256_sub_epi32(shv8, _mm256_slli_epi32(v0_8, 4)), 4);
                                    }
                                    else
                                    {
                                        const __m256 su8 = _mm256_sub_ps(u8, v256HalfF);
                                        const __m256 sv8 = _mm256_sub_ps(v8, v256HalfF);
                                        const __m256i tu8 = _mm256_cvttps_epi32(su8);
                                        const __m256i tv8 = _mm256_cvttps_epi32(sv8);
                                        u0_8 = _mm256_add_epi32(tu8, _mm256_castps_si256(_mm256_cmp_ps(_mm256_cvtepi32_ps(tu8), su8, _CMP_GT_OQ)));
                                        v0_8 = _mm256_add_epi32(tv8, _mm256_castps_si256(_mm256_cmp_ps(_mm256_cvtepi32_ps(tv8), sv8, _CMP_GT_OQ)));
                                        const __m256 fx8 = _mm256_sub_ps(su8, _mm256_cvtepi32_ps(u0_8));
                                        const __m256 fy8 = _mm256_sub_ps(sv8, _mm256_cvtepi32_ps(v0_8));
                                        wfx8 = _mm256_min_epi32(_mm256_max_epi32(_mm256_cvttps_epi32(_mm256_add_ps(_mm256_mul_ps(fx8, v256_256F), v256HalfF)), v256Zero), v256_256_32);
                                        wfy8 = _mm256_min_epi32(_mm256_max_epi32(_mm256_cvttps_epi32(_mm256_add_ps(_mm256_mul_ps(fy8, v256_256F), v256HalfF)), v256Zero), v256_256_32);
                                    }
                                    const __m256i u1_8 = _mm256_sub_epi32(u0_8, v256AllOnes);
                                    const __m256i v1_8 = _mm256_sub_epi32(v0_8, v256AllOnes);
                                    const __m256i wu0_8 = wrapCoord8(u0_8, sampler.wrapU, v256TexWMask, v256TexWMax, v256MinU, v256MaxU);
                                    const __m256i wu1_8 = wrapCoord8(u1_8, sampler.wrapU, v256TexWMask, v256TexWMax, v256MinU, v256MaxU);
                                    const __m256i wv0_8 = wrapCoord8(v0_8, sampler.wrapV, v256TexHMask, v256TexHMax, v256MinV, v256MaxV);
                                    const __m256i wv1_8 = wrapCoord8(v1_8, sampler.wrapV, v256TexHMask, v256TexHMax, v256MinV, v256MaxV);

                                    alignas(32) uint32_t wu0A[8], wu1A[8], wv0A[8], wv1A[8];
                                    alignas(32) int32_t wfxA[8], wfyA[8];
                                    _mm256_store_si256(reinterpret_cast<__m256i *>(wu0A), wu0_8);
                                    _mm256_store_si256(reinterpret_cast<__m256i *>(wu1A), wu1_8);
                                    _mm256_store_si256(reinterpret_cast<__m256i *>(wv0A), wv0_8);
                                    _mm256_store_si256(reinterpret_cast<__m256i *>(wv1A), wv1_8);
                                    _mm256_store_si256(reinterpret_cast<__m256i *>(wfxA), wfx8);
                                    _mm256_store_si256(reinterpret_cast<__m256i *>(wfyA), wfy8);

                                    auto loadBiHalf = [&](int i0, int i1, __m128i &tOut, __m128i &bOut, __m128i &wxOut, __m128i &wyOut) noexcept
                                    {
                                        const uint32_t *const r0_a = flatTex + (static_cast<size_t>(wv0A[i0]) << flatShift);
                                        const uint32_t *const r1_a = flatTex + (static_cast<size_t>(wv1A[i0]) << flatShift);
                                        const uint32_t *const r0_b = flatTex + (static_cast<size_t>(wv0A[i1]) << flatShift);
                                        const uint32_t *const r1_b = flatTex + (static_cast<size_t>(wv1A[i1]) << flatShift);
                                        tOut = _mm_unpacklo_epi32(loadPairCols(r0_a, wu0A[i0], wu1A[i0]), loadPairCols(r0_b, wu0A[i1], wu1A[i1]));
                                        bOut = _mm_unpacklo_epi32(loadPairCols(r1_a, wu0A[i0], wu1A[i0]), loadPairCols(r1_b, wu0A[i1], wu1A[i1]));
                                        wxOut = _mm_unpacklo_epi64(
                                            _mm_shufflelo_epi16(_mm_cvtsi32_si128(wfxA[i0]), 0),
                                            _mm_shufflelo_epi16(_mm_cvtsi32_si128(wfxA[i1]), 0));
                                        wyOut = _mm_unpacklo_epi64(
                                            _mm_shufflelo_epi16(_mm_cvtsi32_si128(wfyA[i0]), 0),
                                            _mm_shufflelo_epi16(_mm_cvtsi32_si128(wfyA[i1]), 0));
                                    };
                                    auto biBlend8 = [&](int i0, int i1, int i4, int i5) noexcept -> __m256i
                                    {
                                        __m128i tL, bL, wxL, wyL, tH, bH, wxH, wyH;
                                        loadBiHalf(i0, i1, tL, bL, wxL, wyL);
                                        loadBiHalf(i4, i5, tH, bH, wxH, wyH);
                                        const __m256i t256 = _mm256_set_m128i(tH, tL);
                                        const __m256i b256 = _mm256_set_m128i(bH, bL);
                                        const __m256i wx256 = _mm256_set_m128i(wxH, wxL);
                                        const __m256i iwx256 = _mm256_sub_epi16(v256_256_16, wx256);
                                        const __m256i wy256 = _mm256_set_m128i(wyH, wyL);
                                        const __m256i iwy256 = _mm256_sub_epi16(v256_256_16, wy256);
                                        const __m256i hT = _mm256_srli_epi16(_mm256_add_epi16(_mm256_add_epi16(
                                            _mm256_mullo_epi16(_mm256_unpacklo_epi8(t256, v256Zero), iwx256),
                                            _mm256_mullo_epi16(_mm256_unpackhi_epi8(t256, v256Zero), wx256)), v256_128_16), 8);
                                        const __m256i hB = _mm256_srli_epi16(_mm256_add_epi16(_mm256_add_epi16(
                                            _mm256_mullo_epi16(_mm256_unpacklo_epi8(b256, v256Zero), iwx256),
                                            _mm256_mullo_epi16(_mm256_unpackhi_epi8(b256, v256Zero), wx256)), v256_128_16), 8);
                                        return _mm256_srli_epi16(_mm256_add_epi16(_mm256_add_epi16(
                                            _mm256_mullo_epi16(hT, iwy256),
                                            _mm256_mullo_epi16(hB, wy256)), v256_128_16), 8);
                                    };
                                    texLo16 = biBlend8(0, 1, 4, 5);
                                    texHi16 = biBlend8(2, 3, 6, 7);
                                }

                                if (tex.tfx == 0u)
                                {
                                    const __m256i modLo = _mm256_min_epi16(_mm256_srli_epi16(_mm256_mullo_epi16(texLo16, lo16), 7), v256_255_16);
                                    const __m256i modHi = _mm256_min_epi16(_mm256_srli_epi16(_mm256_mullo_epi16(texHi16, hi16), 7), v256_255_16);
                                    if (tex.tcc == 0u)
                                    {
                                        lo16 = _mm256_or_si256(_mm256_and_si256(modLo, v256Rgb16Mask), _mm256_andnot_si256(v256Rgb16Mask, lo16));
                                        hi16 = _mm256_or_si256(_mm256_and_si256(modHi, v256Rgb16Mask), _mm256_andnot_si256(v256Rgb16Mask, hi16));
                                    }
                                    else
                                    {
                                        lo16 = modLo;
                                        hi16 = modHi;
                                    }
                                }
                                else
                                {
                                    if (tex.tcc == 0u)
                                    {
                                        lo16 = _mm256_or_si256(_mm256_and_si256(texLo16, v256Rgb16Mask), _mm256_andnot_si256(v256Rgb16Mask, lo16));
                                        hi16 = _mm256_or_si256(_mm256_and_si256(texHi16, v256Rgb16Mask), _mm256_andnot_si256(v256Rgb16Mask, hi16));
                                    }
                                    else
                                    {
                                        lo16 = texLo16;
                                        hi16 = texHi16;
                                    }
                                }
                            }

                            if constexpr (kFge)
                            {
                                const __m256 fog8 = _mm256_add_ps(_mm256_set1_ps(curFog), _mm256_mul_ps(v256_01234567F, _mm256_set1_ps(dfog_dx)));
                                curFog += 8.0f * dfog_dx;
                                const __m256i fog8I = _mm256_min_epi32(_mm256_max_epi32(_mm256_cvttps_epi32(fog8), v256Zero), v256_255_32);
                                const __m256i ff = _mm256_or_si256(fog8I, _mm256_slli_epi32(fog8I, 16));
                                const __m256i fLo = _mm256_unpacklo_epi32(ff, ff);
                                const __m256i invFLo = _mm256_sub_epi16(v256_255_16, fLo);
                                const __m256i foggedLo = _mm256_add_epi16(
                                    _mm256_srli_epi16(_mm256_mullo_epi16(lo16, fLo), 8),
                                    _mm256_srli_epi16(_mm256_mullo_epi16(invFLo, v256FogRgb16), 8));
                                lo16 = _mm256_or_si256(_mm256_and_si256(foggedLo, v256Rgb16Mask), _mm256_andnot_si256(v256Rgb16Mask, lo16));

                                const __m256i fHi = _mm256_unpackhi_epi32(ff, ff);
                                const __m256i invFHi = _mm256_sub_epi16(v256_255_16, fHi);
                                const __m256i foggedHi = _mm256_add_epi16(
                                    _mm256_srli_epi16(_mm256_mullo_epi16(hi16, fHi), 8),
                                    _mm256_srli_epi16(_mm256_mullo_epi16(invFHi, v256FogRgb16), 8));
                                hi16 = _mm256_or_si256(_mm256_and_si256(foggedHi, v256Rgb16Mask), _mm256_andnot_si256(v256Rgb16Mask, hi16));
                            }

                            const __m256i src8 = _mm256_packus_epi16(lo16, hi16);

                            if constexpr (kFastOpaque)
                            {
                                if (zPassBitMask8 == 0xFF)
                                {
                                    if (fbRowOff)
                                    {
                                        __m256i out8 = src8;
                                        if (preserveTop24)
                                        {
                                            const __m256i fbRaw8 = loadFbRaw8(fbPagePtr, fbRowOff, cx);
                                            out8 = _mm256_or_si256(_mm256_and_si256(out8, v256RgbByteMask),
                                                                   _mm256_and_si256(fbRaw8, v256AlphaByteMask));
                                        }
                                        else if (fbaAlpha)
                                        {
                                            out8 = _mm256_or_si256(out8, v256FbaMask);
                                        }
                                        storeFbRaw8(fbPagePtr, fbRowOff, cx, out8);
                                    }
                                    if (zRowOff && tgt.zWriteEnabled)
                                    {
                                        __m256i wz8 = iz8;
                                        if (tgt.zpsm == GS_PSM_Z24)
                                        {
                                            if (!haveZRaw8)
                                            {
                                                zRaw8 = loadZRaw8(zPagePtr, zRowOff, cx);
                                                haveZRaw8 = true;
                                            }
                                            wz8 = _mm256_or_si256(_mm256_and_si256(iz8, v256MaskFFFFFF),
                                                                  _mm256_and_si256(zRaw8, v256AlphaByteMask));
                                        }
                                        storeZRaw8(zPagePtr, zRowOff, cx, wz8);
                                    }
                                    x += 8;
                                    cx += 8u;
                                    continue;
                                }
                            }

                            __m256i passMask8 = v256AllOnes;
                            int passBitMask8 = 0xFF;
                            if (ate)
                            {
                                const __m256i sa8 = _mm256_srli_epi32(src8, 24);
                                switch (atst)
                                {
                                case 0u: passMask8 = v256Zero; break;
                                case 1u: passMask8 = v256AllOnes; break;
                                case 2u: passMask8 = _mm256_cmpgt_epi32(v256Aref, sa8); break;
                                case 3u: passMask8 = _mm256_xor_si256(_mm256_cmpgt_epi32(sa8, v256Aref), v256AllOnes); break;
                                case 4u: passMask8 = _mm256_cmpeq_epi32(sa8, v256Aref); break;
                                case 5u: passMask8 = _mm256_xor_si256(_mm256_cmpgt_epi32(v256Aref, sa8), v256AllOnes); break;
                                case 6u: passMask8 = _mm256_cmpgt_epi32(sa8, v256Aref); break;
                                case 7u: passMask8 = _mm256_xor_si256(_mm256_cmpeq_epi32(sa8, v256Aref), v256AllOnes); break;
                                }
                                passBitMask8 = _mm256_movemask_ps(_mm256_castsi256_ps(passMask8));
                                if (passBitMask8 == 0 && afail == 0u)
                                {
                                    x += 8;
                                    cx += 8u;
                                    continue;
                                }

                                if (tgt.zHasTest && !tgt.canDoEarlyZ)
                                {
                                    zRaw8 = loadZRaw8(zPagePtr, zRowOff, cx);
                                    haveZRaw8 = true;
                                    const __m256i sz8 = (tgt.zpsm == GS_PSM_Z24)
                                                            ? _mm256_and_si256(zRaw8, v256MaskFFFFFF)
                                                            : zRaw8;
                                    const __m256i izKey8 = _mm256_xor_si256(iz8, v256Alpha0x80Mask);
                                    const __m256i szKey8 = _mm256_xor_si256(sz8, v256Alpha0x80Mask);
                                    zPassMask8 = (tgt.ztestMethod == 2u)
                                                     ? _mm256_xor_si256(_mm256_cmpgt_epi32(szKey8, izKey8), v256AllOnes)
                                                     : _mm256_cmpgt_epi32(izKey8, szKey8);
                                    zPassBitMask8 = _mm256_movemask_ps(_mm256_castsi256_ps(zPassMask8));
                                    if (zPassBitMask8 == 0)
                                    {
                                        x += 8;
                                        cx += 8u;
                                        continue;
                                    }
                                }
                            }

                            const int fbPassBits8 = zPassBitMask8 & ((!ate || afail == 1u || afail == 3u) ? 0xFF : passBitMask8);
                            if (fbRowOff && fbPassBits8 != 0)
                            {
                                const bool partialMask = hasFbmsk || (fbPassBits8 != 0xFF) ||
                                                         (ate && afail == 3u && afailRgbOnly && passBitMask8 != 0xFF);
                                const bool needFbRaw8 = tgt.alphaBlendEnabled || partialMask;
                                __m256i fbRaw8 = v256Zero;
                                if (needFbRaw8)
                                    fbRaw8 = loadFbRaw8(fbPagePtr, fbRowOff, cx);

                                __m256i out8;
                                if (!tgt.alphaBlendEnabled)
                                {
                                    out8 = fbaAlpha ? _mm256_or_si256(src8, v256FbaMask) : src8;
                                }
                                else
                                {
                                    const __m256i dst8 = ct24BlendAlpha
                                                             ? _mm256_or_si256(_mm256_and_si256(fbRaw8, v256RgbByteMask), v256Alpha0x80Mask)
                                                             : (preserveTop24 ? _mm256_and_si256(fbRaw8, v256RgbByteMask) : fbRaw8);
                                    const __m256i dLo16 = _mm256_unpacklo_epi8(dst8, v256Zero);
                                    const __m256i dHi16 = _mm256_unpackhi_epi8(dst8, v256Zero);

                                    const __m256i aLo = (tgt.asel == 0u) ? lo16 : ((tgt.asel == 1u) ? dLo16 : v256Zero);
                                    const __m256i aHi = (tgt.asel == 0u) ? hi16 : ((tgt.asel == 1u) ? dHi16 : v256Zero);
                                    const __m256i bLo = (tgt.bsel == 0u) ? lo16 : ((tgt.bsel == 1u) ? dLo16 : v256Zero);
                                    const __m256i bHi = (tgt.bsel == 0u) ? hi16 : ((tgt.bsel == 1u) ? dHi16 : v256Zero);
                                    const __m256i dLo = (tgt.dsel == 0u) ? lo16 : ((tgt.dsel == 1u) ? dLo16 : v256Zero);
                                    const __m256i dHi = (tgt.dsel == 0u) ? hi16 : ((tgt.dsel == 1u) ? dHi16 : v256Zero);

                                    __m256i cLo, cHi;
                                    if (tgt.csel == 0u)
                                    {
                                        cLo = _mm256_shufflehi_epi16(_mm256_shufflelo_epi16(lo16, 0xFF), 0xFF);
                                        cHi = _mm256_shufflehi_epi16(_mm256_shufflelo_epi16(hi16, 0xFF), 0xFF);
                                    }
                                    else if (tgt.csel == 1u)
                                    {
                                        cLo = _mm256_shufflehi_epi16(_mm256_shufflelo_epi16(dLo16, 0xFF), 0xFF);
                                        cHi = _mm256_shufflehi_epi16(_mm256_shufflelo_epi16(dHi16, 0xFF), 0xFF);
                                    }
                                    else
                                    {
                                        cLo = v256FixAlpha16;
                                        cHi = v256FixAlpha16;
                                    }

                                    const __m256i diffLo = _mm256_sub_epi16(aLo, bLo);
                                    const __m256i loPLo = _mm256_mullo_epi16(diffLo, cLo);
                                    const __m256i hiPLo = _mm256_mulhi_epi16(diffLo, cLo);
                                    const __m256i resLo = _mm256_add_epi16(
                                        _mm256_or_si256(_mm256_slli_epi16(hiPLo, 9), _mm256_srli_epi16(loPLo, 7)), dLo);

                                    const __m256i diffHi = _mm256_sub_epi16(aHi, bHi);
                                    const __m256i loPHi = _mm256_mullo_epi16(diffHi, cHi);
                                    const __m256i hiPHi = _mm256_mulhi_epi16(diffHi, cHi);
                                    const __m256i resHi = _mm256_add_epi16(
                                        _mm256_or_si256(_mm256_slli_epi16(hiPHi, 9), _mm256_srli_epi16(loPHi, 7)), dHi);

                                    out8 = _mm256_packus_epi16(resLo, resHi);
                                    const __m256i alphaSrc8 = fbaAlpha ? _mm256_or_si256(src8, v256FbaMask) : src8;
                                    out8 = _mm256_or_si256(_mm256_and_si256(out8, v256RgbByteMask),
                                                           _mm256_and_si256(alphaSrc8, v256AlphaByteMask));
                                }

                                if (partialMask)
                                {
                                    __m256i fbWriteMask8 = _mm256_and_si256(zPassMask8, v256NotEffFbmsk);
                                    if (ate && afail != 1u)
                                    {
                                        if (afailRgbOnly)
                                            fbWriteMask8 = _mm256_and_si256(_mm256_or_si256(passMask8, v256RgbByteMask), fbWriteMask8);
                                        else if (afail == 0u || afail == 2u)
                                            fbWriteMask8 = _mm256_and_si256(passMask8, fbWriteMask8);
                                    }
                                    out8 = _mm256_or_si256(
                                        _mm256_and_si256(out8, fbWriteMask8),
                                        _mm256_andnot_si256(fbWriteMask8, fbRaw8));
                                }
                                storeFbRaw8(fbPagePtr, fbRowOff, cx, out8);
                            }

                            if (zRowOff && tgt.zWriteEnabled)
                            {
                                const int zMaskBits8 = zPassBitMask8 & ((ate && afail != 2u) ? passBitMask8 : 0xFF);
                                if (zMaskBits8 != 0)
                                {
                                    if (!tgt.zIs16)
                                    {
                                        __m256i zWriteMask8 = zPassMask8;
                                        if (ate && afail != 2u)
                                            zWriteMask8 = _mm256_and_si256(zWriteMask8, passMask8);
                                        if ((tgt.zpsm == GS_PSM_Z24 || zMaskBits8 != 0xFF) && !haveZRaw8)
                                        {
                                            zRaw8 = loadZRaw8(zPagePtr, zRowOff, cx);
                                            haveZRaw8 = true;
                                        }
                                        __m256i wz8 = (tgt.zpsm == GS_PSM_Z24)
                                                          ? _mm256_or_si256(_mm256_and_si256(iz8, v256MaskFFFFFF),
                                                                            _mm256_and_si256(zRaw8, v256AlphaByteMask))
                                                          : iz8;
                                        if (zMaskBits8 != 0xFF)
                                        {
                                            wz8 = _mm256_or_si256(
                                                _mm256_and_si256(wz8, zWriteMask8),
                                                _mm256_andnot_si256(zWriteMask8, zRaw8));
                                        }
                                        storeZRaw8(zPagePtr, zRowOff, cx, wz8);
                                    }
                                    else
                                    {
                                        alignas(32) uint32_t izA[8];
                                        _mm256_store_si256(reinterpret_cast<__m256i *>(izA), iz8);
                                        for (int zi = 0; zi < 8; ++zi)
                                        {
                                            if ((zMaskBits8 & (1 << zi)) != 0)
                                                storeU16(zPxAt(zPagePtr, zRowOff, x + zi, true), static_cast<uint16_t>(izA[zi]));
                                        }
                                    }
                                }
                            }

                            x += 8;
                            cx += 8u;
                        }
                    }
#endif

                    while (x + 3 <= segEnd)
                    {
                        __m128i iz4 = zeroVec;
                        __m128i zRaw4 = zeroVec;
                        bool haveZRaw4 = false;
                        int zPassBitMask = 0xF;
                        __m128i zPassMask4 = vAllOnes;

                        if (needZ)
                        {
                            const __m128d z01d = _mm_add_pd(_mm_set1_pd(curZ + 0.5), vZStep01);
                            const __m128d z23d = _mm_add_pd(z01d, vZStep2);
                            curZ += 4.0 * dz_dx;
                            if (zFitsSigned31)
                            {
                                iz4 = _mm_unpacklo_epi64(_mm_cvttpd_epi32(z01d), _mm_cvttpd_epi32(z23d));
                            }
                            else
                            {
                                alignas(16) double zd[4];
                                _mm_store_pd(zd, z01d);
                                _mm_store_pd(zd + 2, z23d);
                                iz4 = _mm_set_epi32(
                                    static_cast<int>(static_cast<uint32_t>(zd[3])),
                                    static_cast<int>(static_cast<uint32_t>(zd[2])),
                                    static_cast<int>(static_cast<uint32_t>(zd[1])),
                                    static_cast<int>(static_cast<uint32_t>(zd[0])));
                            }

                            if (tgt.canDoEarlyZ)
                            {
                                zRaw4 = loadZRaw4(zPagePtr, zRowOff, cx);
                                haveZRaw4 = true;
                                const __m128i sz4 = (tgt.zpsm == GS_PSM_Z24)
                                                        ? _mm_and_si128(zRaw4, vMaskFFFFFF)
                                                        : zRaw4;
                                const __m128i izKey4 = _mm_xor_si128(iz4, vAlpha0x80Mask4);
                                const __m128i szKey4 = _mm_xor_si128(sz4, vAlpha0x80Mask4);
                                zPassMask4 = (tgt.ztestMethod == 2u)
                                                 ? _mm_xor_si128(_mm_cmpgt_epi32(szKey4, izKey4), vAllOnes)
                                                 : _mm_cmpgt_epi32(izKey4, szKey4);
                                zPassBitMask = _mm_movemask_ps(_mm_castsi128_ps(zPassMask4));
                                if (zPassBitMask == 0)
                                {
                                    if constexpr (kIip) curC = _mm_add_ps(curC, dC_dx4);
                                    if constexpr (kFge) curFog += 4.0f * dfog_dx;
                                    if constexpr (kTme && kFst)
                                    {
                                        curU += 4.0f * du_dx;
                                        curV += 4.0f * dv_dx;
                                    }
                                    else if constexpr (kTme && !kFst)
                                    {
                                        curSw += 4.0f * dsw_dx;
                                        curTh += 4.0f * dth_dx;
                                        if (!flatQ)
                                            curQ += 4.0f * dq_dx;
                                    }
                                    x += 4;
                                    cx += 4u;
                                    continue;
                                }
                            }
                        }

                        __m128i lo16, hi16;
                        if constexpr (kIip)
                        {
                            const __m128 c0 = curC;
                            const __m128 c1 = _mm_add_ps(curC, dC_dx);
                            const __m128 c2 = _mm_add_ps(curC, dC_dx2);
                            const __m128 c3 = _mm_add_ps(curC, dC_dx3);
                            curC = _mm_add_ps(curC, dC_dx4);
                            lo16 = _mm_packs_epi32(_mm_cvttps_epi32(c0), _mm_cvttps_epi32(c1));
                            hi16 = _mm_packs_epi32(_mm_cvttps_epi32(c2), _mm_cvttps_epi32(c3));
                            lo16 = _mm_min_epi16(_mm_max_epi16(lo16, zeroVec), v255_16);
                            hi16 = _mm_min_epi16(_mm_max_epi16(hi16, zeroVec), v255_16);
                        }
                        else
                        {
                            lo16 = vFlat16;
                            hi16 = vFlat16;
                        }

                        if constexpr (kTme)
                        {
                            __m128 u4, v4;
                            if constexpr (kFst)
                            {
                                u4 = _mm_add_ps(_mm_set1_ps(curU), _mm_mul_ps(v0123F, _mm_set1_ps(du_dx)));
                                v4 = _mm_add_ps(_mm_set1_ps(curV), _mm_mul_ps(v0123F, _mm_set1_ps(dv_dx)));
                                curU += 4.0f * du_dx;
                                curV += 4.0f * dv_dx;
                            }
                            else
                            {
                                const __m128 sw4 = _mm_add_ps(_mm_set1_ps(curSw), _mm_mul_ps(v0123F, _mm_set1_ps(dsw_dx)));
                                const __m128 th4 = _mm_add_ps(_mm_set1_ps(curTh), _mm_mul_ps(v0123F, _mm_set1_ps(dth_dx)));
                                curSw += 4.0f * dsw_dx;
                                curTh += 4.0f * dth_dx;
                                if (flatQ)
                                {
                                    u4 = sw4;
                                    v4 = th4;
                                }
                                else
                                {
                                    const __m128 q4 = _mm_add_ps(_mm_set1_ps(curQ), _mm_mul_ps(v0123F, _mm_set1_ps(dq_dx)));
                                    curQ += 4.0f * dq_dx;
                                    const __m128 absQ4 = _mm_andnot_ps(vSignFloatMask, q4);
                                    const __m128 goodQ = _mm_cmpgt_ps(absQ4, vEpsQ);
                                    const __m128 safeQ = _mm_or_ps(_mm_and_ps(goodQ, q4), _mm_andnot_ps(goodQ, vOnesF));
                                    const __m128 invQ4 = _mm_div_ps(vOnesF, safeQ);
                                    u4 = _mm_mul_ps(sw4, invQ4);
                                    v4 = _mm_mul_ps(th4, invQ4);
                                }
                            }

                            __m128i texLo16, texHi16;
                            if constexpr (!kLinear)
                            {
                                __m128i su4, sv4;
                                if constexpr (kFst)
                                {
                                    su4 = _mm_srli_epi32(_mm_and_si128(_mm_cvttps_epi32(_mm_max_ps(u4, vZeroF)), vMaskFFFF), 4);
                                    sv4 = _mm_srli_epi32(_mm_and_si128(_mm_cvttps_epi32(_mm_max_ps(v4, vZeroF)), vMaskFFFF), 4);
                                }
                                else
                                {
                                    su4 = _mm_cvttps_epi32(u4);
                                    sv4 = _mm_cvttps_epi32(v4);
                                }
                                const __m128i wu4 = wrapCoord4(su4, sampler.wrapU, vTexWMask, vTexWMax, vMinU4, vMaxU4);
                                const __m128i wv4 = wrapCoord4(sv4, sampler.wrapV, vTexHMask, vTexHMax, vMinV4, vMaxV4);
                                const __m128i idx4 = _mm_add_epi32(_mm_slli_epi32(wv4, flatShift), wu4);
                                alignas(16) uint32_t tidx[4];
                                _mm_store_si128(reinterpret_cast<__m128i *>(tidx), idx4);
                                const __m128i tex4 = _mm_set_epi32(
                                    static_cast<int>(flatTex[tidx[3]]), static_cast<int>(flatTex[tidx[2]]),
                                    static_cast<int>(flatTex[tidx[1]]), static_cast<int>(flatTex[tidx[0]]));
                                texLo16 = _mm_unpacklo_epi8(tex4, zeroVec);
                                texHi16 = _mm_unpackhi_epi8(tex4, zeroVec);
                            }
                            else
                            {
                                __m128i u0_4, v0_4, wfx4, wfy4;
                                if constexpr (kFst)
                                {
                                    const __m128i iu4 = _mm_and_si128(_mm_cvttps_epi32(_mm_max_ps(u4, vZeroF)), vMaskFFFF);
                                    const __m128i iv4 = _mm_and_si128(_mm_cvttps_epi32(_mm_max_ps(v4, vZeroF)), vMaskFFFF);
                                    const __m128i shu4 = _mm_sub_epi32(iu4, v8_32);
                                    const __m128i shv4 = _mm_sub_epi32(iv4, v8_32);
                                    u0_4 = _mm_srai_epi32(shu4, 4);
                                    v0_4 = _mm_srai_epi32(shv4, 4);
                                    wfx4 = _mm_slli_epi32(_mm_sub_epi32(shu4, _mm_slli_epi32(u0_4, 4)), 4);
                                    wfy4 = _mm_slli_epi32(_mm_sub_epi32(shv4, _mm_slli_epi32(v0_4, 4)), 4);
                                }
                                else
                                {
                                    const __m128 su4 = _mm_sub_ps(u4, vHalfF);
                                    const __m128 sv4 = _mm_sub_ps(v4, vHalfF);
                                    const __m128i tu4 = _mm_cvttps_epi32(su4);
                                    const __m128i tv4 = _mm_cvttps_epi32(sv4);
                                    u0_4 = _mm_add_epi32(tu4, _mm_castps_si128(_mm_cmpgt_ps(_mm_cvtepi32_ps(tu4), su4)));
                                    v0_4 = _mm_add_epi32(tv4, _mm_castps_si128(_mm_cmpgt_ps(_mm_cvtepi32_ps(tv4), sv4)));
                                    const __m128 fx4 = _mm_sub_ps(su4, _mm_cvtepi32_ps(u0_4));
                                    const __m128 fy4 = _mm_sub_ps(sv4, _mm_cvtepi32_ps(v0_4));
                                    wfx4 = sse2MinEpi32(sse2MaxEpi32(_mm_cvttps_epi32(_mm_add_ps(_mm_mul_ps(fx4, v256F), vHalfF)), zeroVec), v256_32);
                                    wfy4 = sse2MinEpi32(sse2MaxEpi32(_mm_cvttps_epi32(_mm_add_ps(_mm_mul_ps(fy4, v256F), vHalfF)), zeroVec), v256_32);
                                }
                                const __m128i u1_4 = _mm_sub_epi32(u0_4, vAllOnes);
                                const __m128i v1_4 = _mm_sub_epi32(v0_4, vAllOnes);
                                const __m128i wu0_4 = wrapCoord4(u0_4, sampler.wrapU, vTexWMask, vTexWMax, vMinU4, vMaxU4);
                                const __m128i wu1_4 = wrapCoord4(u1_4, sampler.wrapU, vTexWMask, vTexWMax, vMinU4, vMaxU4);
                                const __m128i wv0_4 = wrapCoord4(v0_4, sampler.wrapV, vTexHMask, vTexHMax, vMinV4, vMaxV4);
                                const __m128i wv1_4 = wrapCoord4(v1_4, sampler.wrapV, vTexHMask, vTexHMax, vMinV4, vMaxV4);

                                alignas(16) uint32_t wu0A[4], wu1A[4], wv0A[4], wv1A[4];
                                alignas(16) int32_t wfxA[4], wfyA[4];
                                _mm_store_si128(reinterpret_cast<__m128i *>(wu0A), wu0_4);
                                _mm_store_si128(reinterpret_cast<__m128i *>(wu1A), wu1_4);
                                _mm_store_si128(reinterpret_cast<__m128i *>(wv0A), wv0_4);
                                _mm_store_si128(reinterpret_cast<__m128i *>(wv1A), wv1_4);
                                _mm_store_si128(reinterpret_cast<__m128i *>(wfxA), wfx4);
                                _mm_store_si128(reinterpret_cast<__m128i *>(wfyA), wfy4);

                                auto biPair = [&](int ia, int ib) noexcept -> __m128i
                                {
                                    const uint32_t *const r0_a = flatTex + (static_cast<size_t>(wv0A[ia]) << flatShift);
                                    const uint32_t *const r1_a = flatTex + (static_cast<size_t>(wv1A[ia]) << flatShift);
                                    const uint32_t *const r0_b = flatTex + (static_cast<size_t>(wv0A[ib]) << flatShift);
                                    const uint32_t *const r1_b = flatTex + (static_cast<size_t>(wv1A[ib]) << flatShift);
                                    const __m128i top = _mm_unpacklo_epi32(
                                        loadPairCols(r0_a, wu0A[ia], wu1A[ia]),
                                        loadPairCols(r0_b, wu0A[ib], wu1A[ib]));
                                    const __m128i bot = _mm_unpacklo_epi32(
                                        loadPairCols(r1_a, wu0A[ia], wu1A[ia]),
                                        loadPairCols(r1_b, wu0A[ib], wu1A[ib]));
                                    const __m128i wx = _mm_unpacklo_epi64(
                                        _mm_shufflelo_epi16(_mm_cvtsi32_si128(wfxA[ia]), 0),
                                        _mm_shufflelo_epi16(_mm_cvtsi32_si128(wfxA[ib]), 0));
                                    const __m128i iwx = _mm_sub_epi16(v256_16, wx);
                                    const __m128i wy = _mm_unpacklo_epi64(
                                        _mm_shufflelo_epi16(_mm_cvtsi32_si128(wfyA[ia]), 0),
                                        _mm_shufflelo_epi16(_mm_cvtsi32_si128(wfyA[ib]), 0));
                                    const __m128i iwy = _mm_sub_epi16(v256_16, wy);
                                    const __m128i hT = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(
                                        _mm_mullo_epi16(_mm_unpacklo_epi8(top, zeroVec), iwx),
                                        _mm_mullo_epi16(_mm_unpackhi_epi8(top, zeroVec), wx)), v128_16), 8);
                                    const __m128i hB = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(
                                        _mm_mullo_epi16(_mm_unpacklo_epi8(bot, zeroVec), iwx),
                                        _mm_mullo_epi16(_mm_unpackhi_epi8(bot, zeroVec), wx)), v128_16), 8);
                                    return _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(
                                        _mm_mullo_epi16(hT, iwy),
                                        _mm_mullo_epi16(hB, wy)), v128_16), 8);
                                };
                                texLo16 = biPair(0, 1);
                                texHi16 = biPair(2, 3);
                            }

                            if (tex.tfx == 0u)
                            {
                                const __m128i modLo = _mm_min_epi16(_mm_srli_epi16(_mm_mullo_epi16(texLo16, lo16), 7), v255_16);
                                const __m128i modHi = _mm_min_epi16(_mm_srli_epi16(_mm_mullo_epi16(texHi16, hi16), 7), v255_16);
                                if (tex.tcc == 0u)
                                {
                                    lo16 = _mm_or_si128(_mm_and_si128(modLo, vRgb16Mask), _mm_andnot_si128(vRgb16Mask, lo16));
                                    hi16 = _mm_or_si128(_mm_and_si128(modHi, vRgb16Mask), _mm_andnot_si128(vRgb16Mask, hi16));
                                }
                                else
                                {
                                    lo16 = modLo;
                                    hi16 = modHi;
                                }
                            }
                            else
                            {
                                if (tex.tcc == 0u)
                                {
                                    lo16 = _mm_or_si128(_mm_and_si128(texLo16, vRgb16Mask), _mm_andnot_si128(vRgb16Mask, lo16));
                                    hi16 = _mm_or_si128(_mm_and_si128(texHi16, vRgb16Mask), _mm_andnot_si128(vRgb16Mask, hi16));
                                }
                                else
                                {
                                    lo16 = texLo16;
                                    hi16 = texHi16;
                                }
                            }
                        }

                        if constexpr (kFge)
                        {
                            const __m128 fog4 = _mm_add_ps(_mm_set1_ps(curFog), _mm_mul_ps(v0123F, _mm_set1_ps(dfog_dx)));
                            curFog += 4.0f * dfog_dx;
                            const __m128i fog4I = sse2MinEpi32(sse2MaxEpi32(_mm_cvttps_epi32(fog4), zeroVec), v255_32);
                            const __m128i ff4 = _mm_or_si128(fog4I, _mm_slli_epi32(fog4I, 16));
                            const __m128i fLo = _mm_unpacklo_epi32(ff4, ff4);
                            const __m128i invFLo = _mm_sub_epi16(v255_16, fLo);
                            const __m128i foggedLo = _mm_add_epi16(
                                _mm_srli_epi16(_mm_mullo_epi16(lo16, fLo), 8),
                                _mm_srli_epi16(_mm_mullo_epi16(invFLo, vFogRgb16), 8));
                            lo16 = _mm_or_si128(_mm_and_si128(foggedLo, vRgb16Mask), _mm_andnot_si128(vRgb16Mask, lo16));

                            const __m128i fHi = _mm_unpackhi_epi32(ff4, ff4);
                            const __m128i invFHi = _mm_sub_epi16(v255_16, fHi);
                            const __m128i foggedHi = _mm_add_epi16(
                                _mm_srli_epi16(_mm_mullo_epi16(hi16, fHi), 8),
                                _mm_srli_epi16(_mm_mullo_epi16(invFHi, vFogRgb16), 8));
                            hi16 = _mm_or_si128(_mm_and_si128(foggedHi, vRgb16Mask), _mm_andnot_si128(vRgb16Mask, hi16));
                        }

                        const __m128i src4 = _mm_packus_epi16(lo16, hi16);

                        if constexpr (kFastOpaque)
                        {
                            if (zPassBitMask == 0xF)
                            {
                                if (fbRowOff)
                                {
                                    __m128i out4 = src4;
                                    if (preserveTop24)
                                    {
                                        const __m128i fbRaw4 = loadFbRaw4(fbPagePtr, fbRowOff, cx);
                                        out4 = _mm_or_si128(_mm_and_si128(out4, vRgbByteMask4),
                                                            _mm_and_si128(fbRaw4, vAlphaByteMask4));
                                    }
                                    else if (fbaAlpha)
                                    {
                                        out4 = _mm_or_si128(out4, vFbaMask4);
                                    }
                                    storeFbRaw4(fbPagePtr, fbRowOff, cx, out4);
                                }
                                if (zRowOff && tgt.zWriteEnabled)
                                {
                                    __m128i wz4 = iz4;
                                    if (tgt.zpsm == GS_PSM_Z24)
                                    {
                                        if (!haveZRaw4)
                                        {
                                            zRaw4 = loadZRaw4(zPagePtr, zRowOff, cx);
                                            haveZRaw4 = true;
                                        }
                                        wz4 = _mm_or_si128(_mm_and_si128(iz4, vMaskFFFFFF),
                                                           _mm_and_si128(zRaw4, vAlphaByteMask4));
                                    }
                                    storeZRaw4(zPagePtr, zRowOff, cx, wz4);
                                }
                                x += 4;
                                cx += 4u;
                                continue;
                            }
                        }

                        __m128i passMask4 = vAllOnes;
                        int passBitMask = 0xF;
                        if (ate)
                        {
                            const __m128i sa4 = _mm_srli_epi32(src4, 24);
                            switch (atst)
                            {
                            case 0u: passMask4 = zeroVec; break;
                            case 1u: passMask4 = vAllOnes; break;
                            case 2u: passMask4 = _mm_cmpgt_epi32(vAref4, sa4); break;
                            case 3u: passMask4 = _mm_xor_si128(_mm_cmpgt_epi32(sa4, vAref4), vAllOnes); break;
                            case 4u: passMask4 = _mm_cmpeq_epi32(sa4, vAref4); break;
                            case 5u: passMask4 = _mm_xor_si128(_mm_cmpgt_epi32(vAref4, sa4), vAllOnes); break;
                            case 6u: passMask4 = _mm_cmpgt_epi32(sa4, vAref4); break;
                            case 7u: passMask4 = _mm_xor_si128(_mm_cmpeq_epi32(sa4, vAref4), vAllOnes); break;
                            }
                            passBitMask = _mm_movemask_ps(_mm_castsi128_ps(passMask4));
                            if (passBitMask == 0 && afail == 0u)
                            {
                                x += 4;
                                cx += 4u;
                                continue;
                            }

                            if (tgt.zHasTest && !tgt.canDoEarlyZ)
                            {
                                zRaw4 = loadZRaw4(zPagePtr, zRowOff, cx);
                                haveZRaw4 = true;
                                const __m128i sz4 = (tgt.zpsm == GS_PSM_Z24)
                                                        ? _mm_and_si128(zRaw4, vMaskFFFFFF)
                                                        : zRaw4;
                                const __m128i izKey4 = _mm_xor_si128(iz4, vAlpha0x80Mask4);
                                const __m128i szKey4 = _mm_xor_si128(sz4, vAlpha0x80Mask4);
                                zPassMask4 = (tgt.ztestMethod == 2u)
                                                 ? _mm_xor_si128(_mm_cmpgt_epi32(szKey4, izKey4), vAllOnes)
                                                 : _mm_cmpgt_epi32(izKey4, szKey4);
                                zPassBitMask = _mm_movemask_ps(_mm_castsi128_ps(zPassMask4));
                                if (zPassBitMask == 0)
                                {
                                    x += 4;
                                    cx += 4u;
                                    continue;
                                }
                            }
                        }

                        const int fbPassBits = zPassBitMask & ((!ate || afail == 1u || afail == 3u) ? 0xF : passBitMask);
                        if (fbRowOff && fbPassBits != 0)
                        {
                            const bool partialMask = hasFbmsk || (fbPassBits != 0xF) ||
                                                     (ate && afail == 3u && afailRgbOnly && passBitMask != 0xF);
                            const bool needFbRaw4 = tgt.alphaBlendEnabled || partialMask;
                            __m128i fbRaw4 = zeroVec;
                            if (needFbRaw4)
                                fbRaw4 = loadFbRaw4(fbPagePtr, fbRowOff, cx);

                            __m128i out4;
                            if (!tgt.alphaBlendEnabled)
                            {
                                out4 = fbaAlpha ? _mm_or_si128(src4, vFbaMask4) : src4;
                            }
                            else
                            {
                                const __m128i dst4 = ct24BlendAlpha
                                                         ? _mm_or_si128(_mm_and_si128(fbRaw4, vRgbByteMask4), vAlpha0x80Mask4)
                                                         : (preserveTop24 ? _mm_and_si128(fbRaw4, vRgbByteMask4) : fbRaw4);
                                const __m128i dLo16 = _mm_unpacklo_epi8(dst4, zeroVec);
                                const __m128i dHi16 = _mm_unpackhi_epi8(dst4, zeroVec);

                                const __m128i aLo = (tgt.asel == 0u) ? lo16 : ((tgt.asel == 1u) ? dLo16 : zeroVec);
                                const __m128i aHi = (tgt.asel == 0u) ? hi16 : ((tgt.asel == 1u) ? dHi16 : zeroVec);
                                const __m128i bLo = (tgt.bsel == 0u) ? lo16 : ((tgt.bsel == 1u) ? dLo16 : zeroVec);
                                const __m128i bHi = (tgt.bsel == 0u) ? hi16 : ((tgt.bsel == 1u) ? dHi16 : zeroVec);
                                const __m128i dLo = (tgt.dsel == 0u) ? lo16 : ((tgt.dsel == 1u) ? dLo16 : zeroVec);
                                const __m128i dHi = (tgt.dsel == 0u) ? hi16 : ((tgt.dsel == 1u) ? dHi16 : zeroVec);

                                __m128i cLo, cHi;
                                if (tgt.csel == 0u)
                                {
                                    cLo = _mm_shufflehi_epi16(_mm_shufflelo_epi16(lo16, 0xFF), 0xFF);
                                    cHi = _mm_shufflehi_epi16(_mm_shufflelo_epi16(hi16, 0xFF), 0xFF);
                                }
                                else if (tgt.csel == 1u)
                                {
                                    cLo = _mm_shufflehi_epi16(_mm_shufflelo_epi16(dLo16, 0xFF), 0xFF);
                                    cHi = _mm_shufflehi_epi16(_mm_shufflelo_epi16(dHi16, 0xFF), 0xFF);
                                }
                                else
                                {
                                    cLo = vFixAlpha16;
                                    cHi = vFixAlpha16;
                                }

                                const __m128i diffLo = _mm_sub_epi16(aLo, bLo);
                                const __m128i loPLo = _mm_mullo_epi16(diffLo, cLo);
                                const __m128i hiPLo = _mm_mulhi_epi16(diffLo, cLo);
                                const __m128i resLo = _mm_add_epi16(
                                    _mm_or_si128(_mm_slli_epi16(hiPLo, 9), _mm_srli_epi16(loPLo, 7)), dLo);

                                const __m128i diffHi = _mm_sub_epi16(aHi, bHi);
                                const __m128i loPHi = _mm_mullo_epi16(diffHi, cHi);
                                const __m128i hiPHi = _mm_mulhi_epi16(diffHi, cHi);
                                const __m128i resHi = _mm_add_epi16(
                                    _mm_or_si128(_mm_slli_epi16(hiPHi, 9), _mm_srli_epi16(loPHi, 7)), dHi);

                                out4 = _mm_packus_epi16(resLo, resHi);
                                const __m128i alphaSrc4 = fbaAlpha ? _mm_or_si128(src4, vFbaMask4) : src4;
                                out4 = _mm_or_si128(_mm_and_si128(out4, vRgbByteMask4),
                                                    _mm_and_si128(alphaSrc4, vAlphaByteMask4));
                            }

                            if (partialMask)
                            {
                                __m128i fbWriteMask4 = _mm_and_si128(zPassMask4, vNotEffFbmsk4);
                                if (ate && afail != 1u)
                                {
                                    if (afailRgbOnly)
                                        fbWriteMask4 = _mm_and_si128(_mm_or_si128(passMask4, vRgbByteMask4), fbWriteMask4);
                                    else if (afail == 0u || afail == 2u)
                                        fbWriteMask4 = _mm_and_si128(passMask4, fbWriteMask4);
                                }
                                out4 = _mm_or_si128(
                                    _mm_and_si128(out4, fbWriteMask4),
                                    _mm_andnot_si128(fbWriteMask4, fbRaw4));
                            }
                            storeFbRaw4(fbPagePtr, fbRowOff, cx, out4);
                        }

                        if (zRowOff && tgt.zWriteEnabled)
                        {
                            const int zMaskBits4 = zPassBitMask & ((ate && afail != 2u) ? passBitMask : 0xF);
                            if (zMaskBits4 != 0)
                            {
                                if (!tgt.zIs16)
                                {
                                    __m128i zWriteMask4 = zPassMask4;
                                    if (ate && afail != 2u)
                                        zWriteMask4 = _mm_and_si128(zWriteMask4, passMask4);
                                    if ((tgt.zpsm == GS_PSM_Z24 || zMaskBits4 != 0xF) && !haveZRaw4)
                                    {
                                        zRaw4 = loadZRaw4(zPagePtr, zRowOff, cx);
                                        haveZRaw4 = true;
                                    }
                                    __m128i wz4 = (tgt.zpsm == GS_PSM_Z24)
                                                      ? _mm_or_si128(_mm_and_si128(iz4, vMaskFFFFFF),
                                                                     _mm_and_si128(zRaw4, vAlphaByteMask4))
                                                      : iz4;
                                    if (zMaskBits4 != 0xF)
                                    {
                                        wz4 = _mm_or_si128(
                                            _mm_and_si128(wz4, zWriteMask4),
                                            _mm_andnot_si128(zWriteMask4, zRaw4));
                                    }
                                    storeZRaw4(zPagePtr, zRowOff, cx, wz4);
                                }
                                else
                                {
                                    alignas(16) uint32_t izA[4];
                                    _mm_store_si128(reinterpret_cast<__m128i *>(izA), iz4);
                                    for (int zi = 0; zi < 4; ++zi)
                                    {
                                        if ((zMaskBits4 & (1 << zi)) != 0)
                                            storeU16(zPxAt(zPagePtr, zRowOff, x + zi, true), static_cast<uint16_t>(izA[zi]));
                                    }
                                }
                            }
                        }

                        x += 4;
                        cx += 4u;
                    }
                }
#endif
                for (; x <= segEnd; ++x)
                    emitScalarPixel(x, fbPagePtr, zPagePtr);
                segStart = segEnd + 1;
            }
            row_w0 += td.stepY_w0;
            row_w1 += td.stepY_w1;
        }
    }

    template <bool kTme, bool kIip, bool kFastOpaque, bool kFge>
    inline void dispatchTriBandLinearFst(const DeferredTriData &td,
                                         const GSDrawState &state,
                                         const FastTargetContext &tgt,
                                         FastTexSampler &sampler,
                                         int bandY0,
                                         int bandY1) noexcept
    {
        if constexpr (!kTme)
        {
            rasterizeTriBandDirect<false, kIip, kFastOpaque, kFge, false, false>(
                td, state, tgt, sampler, bandY0, bandY1);
        }
        else if (state.linearFilter)
        {
            if (state.prim.fst)
                rasterizeTriBandDirect<true, kIip, kFastOpaque, kFge, true, true>(td, state, tgt, sampler, bandY0, bandY1);
            else
                rasterizeTriBandDirect<true, kIip, kFastOpaque, kFge, true, false>(td, state, tgt, sampler, bandY0, bandY1);
        }
        else
        {
            if (state.prim.fst)
                rasterizeTriBandDirect<true, kIip, kFastOpaque, kFge, false, true>(td, state, tgt, sampler, bandY0, bandY1);
            else
                rasterizeTriBandDirect<true, kIip, kFastOpaque, kFge, false, false>(td, state, tgt, sampler, bandY0, bandY1);
        }
    }

    inline void executeTriBandDirect(const DeferredTriData &td,
                                     const GSDrawState &state,
                                     const FastTargetContext &tgt,
                                     FastTexSampler &sampler,
                                     int bandY0,
                                     int bandY1) noexcept
    {
        if (state.prim.tme)
        {
            if (state.prim.iip)
            {
                if (tgt.fastOpaqueWrite)
                {
                    if (tgt.fge)
                        dispatchTriBandLinearFst<true, true, true, true>(td, state, tgt, sampler, bandY0, bandY1);
                    else
                        dispatchTriBandLinearFst<true, true, true, false>(td, state, tgt, sampler, bandY0, bandY1);
                }
                else
                {
                    if (tgt.fge)
                        dispatchTriBandLinearFst<true, true, false, true>(td, state, tgt, sampler, bandY0, bandY1);
                    else
                        dispatchTriBandLinearFst<true, true, false, false>(td, state, tgt, sampler, bandY0, bandY1);
                }
            }
            else
            {
                if (tgt.fastOpaqueWrite)
                {
                    if (tgt.fge)
                        dispatchTriBandLinearFst<true, false, true, true>(td, state, tgt, sampler, bandY0, bandY1);
                    else
                        dispatchTriBandLinearFst<true, false, true, false>(td, state, tgt, sampler, bandY0, bandY1);
                }
                else
                {
                    if (tgt.fge)
                        dispatchTriBandLinearFst<true, false, false, true>(td, state, tgt, sampler, bandY0, bandY1);
                    else
                        dispatchTriBandLinearFst<true, false, false, false>(td, state, tgt, sampler, bandY0, bandY1);
                }
            }
        }
        else
        {
            if (state.prim.iip)
            {
                if (tgt.fastOpaqueWrite)
                {
                    if (tgt.fge)
                        dispatchTriBandLinearFst<false, true, true, true>(td, state, tgt, sampler, bandY0, bandY1);
                    else
                        dispatchTriBandLinearFst<false, true, true, false>(td, state, tgt, sampler, bandY0, bandY1);
                }
                else
                {
                    if (tgt.fge)
                        dispatchTriBandLinearFst<false, true, false, true>(td, state, tgt, sampler, bandY0, bandY1);
                    else
                        dispatchTriBandLinearFst<false, true, false, false>(td, state, tgt, sampler, bandY0, bandY1);
                }
            }
            else
            {
                if (tgt.fastOpaqueWrite)
                {
                    if (tgt.fge)
                        dispatchTriBandLinearFst<false, false, true, true>(td, state, tgt, sampler, bandY0, bandY1);
                    else
                        dispatchTriBandLinearFst<false, false, true, false>(td, state, tgt, sampler, bandY0, bandY1);
                }
                else
                {
                    if (tgt.fge)
                        dispatchTriBandLinearFst<false, false, false, true>(td, state, tgt, sampler, bandY0, bandY1);
                    else
                        dispatchTriBandLinearFst<false, false, false, false>(td, state, tgt, sampler, bandY0, bandY1);
                }
            }
        }
    }

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
    GS_FORCE_INLINE __m128i spriteLoadFbRaw4(const FastTargetContext &tgt,
                                             const uint8_t *fbPagePtr,
                                             const uint16_t *fbRowOff,
                                             uint32_t cxBase) noexcept
    {
        if (tgt.fbIs16)
        {
            const uint64_t p16 =
                static_cast<uint64_t>(loadU16(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase + 0u]) << 1u))) |
                (static_cast<uint64_t>(loadU16(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase + 1u]) << 1u))) << 16u) |
                (static_cast<uint64_t>(loadU16(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase + 2u]) << 1u))) << 32u) |
                (static_cast<uint64_t>(loadU16(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase + 3u]) << 1u))) << 48u);
            return sse2Rgba5551ToRgba8888_4(p16);
        }
        return _mm_unpacklo_epi64(
            _mm_loadl_epi64(reinterpret_cast<const __m128i *>(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase]) << 2u))),
            _mm_loadl_epi64(reinterpret_cast<const __m128i *>(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase + 2u]) << 2u))));
    }

    GS_FORCE_INLINE void spriteStoreFbRaw4(const FastTargetContext &tgt,
                                           uint8_t *fbPagePtr,
                                           const uint16_t *fbRowOff,
                                           uint32_t cxBase,
                                           const __m128i out4) noexcept
    {
        if (tgt.fbIs16)
        {
            const uint64_t p16 = sse2Rgba8888ToRgba5551_4(out4);
            storeU16(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase + 0u]) << 1u), static_cast<uint16_t>(p16));
            storeU16(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase + 1u]) << 1u), static_cast<uint16_t>(p16 >> 16u));
            storeU16(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase + 2u]) << 1u), static_cast<uint16_t>(p16 >> 32u));
            storeU16(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase + 3u]) << 1u), static_cast<uint16_t>(p16 >> 48u));
        }
        else
        {
            _mm_storel_epi64(reinterpret_cast<__m128i *>(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase]) << 2u)), out4);
            _mm_storel_epi64(reinterpret_cast<__m128i *>(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cxBase + 2u]) << 2u)), _mm_unpackhi_epi64(out4, out4));
        }
    }

    GS_FORCE_INLINE __m128i spriteLoadZRaw4(const FastTargetContext &tgt,
                                            const uint8_t *zPagePtr,
                                            const uint16_t *zRowOff,
                                            uint32_t cxBase) noexcept
    {
        if (tgt.zIs16)
        {
            return _mm_set_epi32(
                static_cast<int>(loadU16(zPagePtr + (static_cast<uint32_t>(zRowOff[cxBase + 3u]) << 1u))),
                static_cast<int>(loadU16(zPagePtr + (static_cast<uint32_t>(zRowOff[cxBase + 2u]) << 1u))),
                static_cast<int>(loadU16(zPagePtr + (static_cast<uint32_t>(zRowOff[cxBase + 1u]) << 1u))),
                static_cast<int>(loadU16(zPagePtr + (static_cast<uint32_t>(zRowOff[cxBase + 0u]) << 1u))));
        }
        return _mm_unpacklo_epi64(
            _mm_loadl_epi64(reinterpret_cast<const __m128i *>(zPagePtr + (static_cast<uint32_t>(zRowOff[cxBase]) << 2u))),
            _mm_loadl_epi64(reinterpret_cast<const __m128i *>(zPagePtr + (static_cast<uint32_t>(zRowOff[cxBase + 2u]) << 2u))));
    }

    GS_FORCE_INLINE void spriteStoreConstZQuad(const FastTargetContext &tgt,
                                               uint8_t *zPagePtr,
                                               const uint16_t *zRowOff,
                                               int pxX,
                                               uint32_t cx,
                                               uint32_t z1,
                                               uint64_t z1PairBase,
                                               int zMask,
                                               __m128i zRaw4,
                                               bool haveZRaw4) noexcept
    {
        if (zMask == 0)
            return;
        if (zMask == 0xF && !tgt.zIs16)
        {
            uint64_t zRaw01 = static_cast<uint64_t>(_mm_cvtsi128_si64(zRaw4));
            uint64_t zRaw23 = static_cast<uint64_t>(_mm_cvtsi128_si64(_mm_unpackhi_epi64(zRaw4, zRaw4)));
            uint64_t wz01 = z1PairBase;
            uint64_t wz23 = z1PairBase;
            if (tgt.zpsm == GS_PSM_Z24)
            {
                if (!haveZRaw4)
                {
                    zRaw01 = loadU64(zPagePtr + (static_cast<uint32_t>(zRowOff[cx]) << 2u));
                    zRaw23 = loadU64(zPagePtr + (static_cast<uint32_t>(zRowOff[cx + 2u]) << 2u));
                }
                wz01 |= (zRaw01 & 0xFF000000FF000000ull);
                wz23 |= (zRaw23 & 0xFF000000FF000000ull);
            }
            storeU64(zPagePtr + (static_cast<uint32_t>(zRowOff[cx]) << 2u), wz01);
            storeU64(zPagePtr + (static_cast<uint32_t>(zRowOff[cx + 2u]) << 2u), wz23);
        }
        else
        {
            for (int zi = 0; zi < 4; ++zi)
            {
                if ((zMask & (1 << zi)) != 0)
                    writeZAtPtr(tgt.zpsm, zPxAt(zPagePtr, zRowOff, pxX + zi, tgt.zIs16), z1);
            }
        }
    }

#if defined(__AVX2__)
    GS_FORCE_INLINE __m256i spriteLoadFbRaw8(const FastTargetContext &tgt,
                                             const uint8_t *fbPagePtr,
                                             const uint16_t *fbRowOff,
                                             uint32_t cxBase) noexcept
    {
        return _mm256_set_m128i(
            spriteLoadFbRaw4(tgt, fbPagePtr, fbRowOff, cxBase + 4u),
            spriteLoadFbRaw4(tgt, fbPagePtr, fbRowOff, cxBase));
    }

    GS_FORCE_INLINE void spriteStoreFbRaw8(const FastTargetContext &tgt,
                                           uint8_t *fbPagePtr,
                                           const uint16_t *fbRowOff,
                                           uint32_t cxBase,
                                           const __m256i out8) noexcept
    {
        spriteStoreFbRaw4(tgt, fbPagePtr, fbRowOff, cxBase, _mm256_castsi256_si128(out8));
        spriteStoreFbRaw4(tgt, fbPagePtr, fbRowOff, cxBase + 4u, _mm256_extracti128_si256(out8, 1));
    }

    GS_FORCE_INLINE __m256i spriteLoadZRaw8(const FastTargetContext &tgt,
                                            const uint8_t *zPagePtr,
                                            const uint16_t *zRowOff,
                                            uint32_t cxBase) noexcept
    {
        return _mm256_set_m128i(
            spriteLoadZRaw4(tgt, zPagePtr, zRowOff, cxBase + 4u),
            spriteLoadZRaw4(tgt, zPagePtr, zRowOff, cxBase));
    }
#endif
#endif

    struct SpriteTexturedFastArgs
    {
        const GSDrawState &state;
        const FastTargetContext &tgt;
        const FastTexSampler &sampler;
        const uint32_t *texRectBase = nullptr;
        uint32_t texRowStride = 1u;
        uint32_t texUOrigin = 0u;
        uint32_t texVOrigin = 0u;
        uint32_t maxUWidth = 1u;
        bool usingSubrect = false;
        int drawX0 = 0;
        int drawX1 = -1;
        int yStart = 0;
        int yEnd = -1;
        int unclippedY0 = 0;
        float invSpriteH = 1.0f;
        float u0f = 0.0f;
        float v0f = 0.0f;
        float v1f = 0.0f;
        float startU = 0.0f;
        float stepU = 0.0f;
        uint32_t z1 = 0u;
        uint8_t r = 0u;
        uint8_t g = 0u;
        uint8_t b = 0u;
        uint8_t a = 0u;
        uint8_t fog = 0u;
        bool collectPerfStats = false;
    };

    template <bool kLinear, bool kFst>
    inline void executeTexturedSpriteDirectScanlines(const SpriteTexturedFastArgs &sp) noexcept
    {
        const auto &state = sp.state;
        const auto &tgt = sp.tgt;
        FastTexSampler sampler = sp.sampler;
        const auto &ctx = state.context;
        const auto &tex = ctx.tex0;
        const bool perfDiag = sp.collectPerfStats && gsEnv().perfDiag;
        const bool fbWriteEnabled = !tgt.fbWriteMaskedOut;
        const bool opaqueDirect = tgt.fastOpaqueWrite && (tgt.ztestMethod == 1u);
        const uint32_t vertPacked = pack32(sp.r, sp.g, sp.b, sp.a);
        const uint32_t fbaOrMask = tgt.forceFba ? 0x80000000u : 0u;

        const double u0d = static_cast<double>(sp.startU);
        const double stepUd = static_cast<double>(sp.stepU);
        const int64_t dxTotal = static_cast<int64_t>(sp.drawX1) - static_cast<int64_t>(sp.drawX0);

        const bool allowWrapU =
            (sampler.wrapU <= 1u) ||
            (sampler.wrapU == 2u && sampler.minU <= sampler.maxU && static_cast<int>(sampler.maxU) < sampler.texW);
        const bool allowWrapV =
            (sampler.wrapV <= 1u) ||
            (sampler.wrapV == 2u && sampler.minV <= sampler.maxV && static_cast<int>(sampler.maxV) < sampler.texH);
        const bool allowPsmSse =
            (!tgt.fbIsZFormat || tgt.fpsm == GS_PSM_Z24 || tgt.fpsm == GS_PSM_Z32) &&
            (!tgt.fbIs16 || tgt.fpsm == GS_PSM_CT16 || tgt.fpsm == GS_PSM_CT16S);
        const float dvDySpr = (sp.v1f - sp.v0f) * sp.invSpriteH;
        const float absDvDySpr = std::fabs(dvDySpr);
        const bool uiSubScanline2x =
            (tgt.fbBasePage == 0u || tgt.fbBasePage == 160u) && tgt.fbw == 10u &&
            (absDvDySpr >= 1.25f && absDvDySpr <= 2.60f) &&
            (std::fabs(sp.stepU) >= 0.45f && std::fabs(sp.stepU) <= 1.60f);

        bool canFastScanline =
            !uiSubScanline2x &&
            (dxTotal >= 3) &&
            (sp.texRectBase != nullptr) &&
            (sp.maxUWidth >= (kLinear ? 2u : 1u)) &&
            tgt.useDirectFb &&
            (fbWriteEnabled || tgt.zWriteEnabled) &&
            !tgt.dateEnabled &&
            (tgt.ztestMethod >= 1u && tgt.ztestMethod <= 3u) &&
            allowPsmSse &&
            !tgt.pabe &&
            (!tgt.alphaBlendEnabled || (tgt.asel <= 2u && tgt.bsel <= 2u && tgt.dsel <= 2u && tgt.csel <= 2u)) &&
            allowWrapU &&
            allowWrapV &&
            (tex.tfx <= 1u) &&
            std::isfinite(u0d) &&
            std::isfinite(stepUd) &&
            (std::fabs(u0d) <= 1048576.0) &&
            (std::fabs(stepUd) <= 65536.0) &&
            (std::fabs(u0d + stepUd * static_cast<double>(dxTotal)) <= 1048576.0);

        int64_t uFxAdjStart = 0;
        int64_t duFx = 0;
        int64_t uFxFastStart = 0;
        int fastX0 = sp.drawX0;
        int fastX1 = sp.drawX0 - 1;

        if (canFastScanline)
        {
            const int64_t uFxStart = std::llround(u0d * 4294967296.0);
            duFx = std::llround(stepUd * 4294967296.0);
            int64_t uAllowedLo = static_cast<int64_t>(sp.texUOrigin);
            int64_t uAllowedHi = static_cast<int64_t>(sp.texUOrigin) + static_cast<int64_t>(sp.maxUWidth) - 1;
            if (sampler.wrapU == 2u)
            {
                uAllowedLo = std::max<int64_t>(uAllowedLo, static_cast<int64_t>(sampler.minU));
                uAllowedHi = std::min<int64_t>(uAllowedHi, static_cast<int64_t>(sampler.maxU));
            }

            int64_t adjLo = 0;
            int64_t adjHi = -1;
            if constexpr (!kLinear && !kFst)
            {
                uFxAdjStart = uFxStart;
                adjLo = (uAllowedLo << 32);
                adjHi = (uAllowedLo <= uAllowedHi) ? (((uAllowedHi + 1) << 32) - 1) : -1;
            }
            else if constexpr (!kLinear && kFst)
            {
                uFxAdjStart = uFxStart + (1LL << 27);
                const int64_t effLo = std::max<int64_t>(0, uAllowedLo);
                const int64_t effHi = std::min<int64_t>(4095, uAllowedHi);
                adjLo = (effLo << 32);
                adjHi = (effLo <= effHi) ? (((effHi + 1) << 32) - 1) : -1;
            }
            else if constexpr (kLinear && kFst)
            {
                uFxAdjStart = uFxStart - (1LL << 31) + (1LL << 27);
                const int64_t effLo = std::max<int64_t>(0, uAllowedLo);
                const int64_t effHi0 = uAllowedHi - 1;
                const int64_t maxFix = std::min<int64_t>((effHi0 << 4) + 15, 0xFFF7LL);
                adjLo = (effLo << 32);
                adjHi = (effLo <= effHi0 && ((effLo << 4) <= maxFix)) ? (((maxFix + 1) << 28) - 1) : -1;
            }
            else
            {
                uFxAdjStart = uFxStart - (1LL << 31) + (1LL << 23);
                adjLo = (uAllowedLo << 32);
                adjHi = (uAllowedLo < uAllowedHi) ? ((uAllowedHi << 32) - 1) : -1;
            }

            int64_t k0 = 0;
            int64_t k1 = -1;
            if (adjLo <= adjHi)
            {
                if (duFx == 0)
                {
                    if (uFxAdjStart >= adjLo && uFxAdjStart <= adjHi)
                    {
                        k0 = 0;
                        k1 = dxTotal;
                    }
                }
                else if (duFx > 0)
                {
                    k0 = (uFxAdjStart >= adjLo) ? 0 : ((adjLo - uFxAdjStart + duFx - 1) / duFx);
                    k1 = (uFxAdjStart > adjHi) ? -1 : std::min<int64_t>(dxTotal, (adjHi - uFxAdjStart) / duFx);
                }
                else
                {
                    const int64_t negDu = -duFx;
                    k0 = (uFxAdjStart <= adjHi) ? 0 : ((uFxAdjStart - adjHi + negDu - 1) / negDu);
                    k1 = (uFxAdjStart < adjLo) ? -1 : std::min<int64_t>(dxTotal, (uFxAdjStart - adjLo) / negDu);
                }
            }

            if (k0 <= k1 && (k1 - k0) >= 3)
            {
                fastX0 = sp.drawX0 + static_cast<int>(k0);
                fastX1 = sp.drawX0 + static_cast<int>(k1);
                uFxFastStart = uFxAdjStart + k0 * duFx;
            }
            else
            {
                canFastScanline = false;
                if (perfDiag)
                    ++t_gsPerf.sprRejBound;
            }
        }
        else if (perfDiag)
        {
            if (tgt.dateEnabled) ++t_gsPerf.sprRejDate;
            if (tgt.ztestMethod == 0u || tgt.ztestMethod > 3u) ++t_gsPerf.sprRejZtst;
            if (tgt.pabe) ++t_gsPerf.sprRejPabe;
            if (!allowWrapU) ++t_gsPerf.sprRejWrap;
            if (tex.tfx > 1u) ++t_gsPerf.sprRejTfx;
            if (!tgt.dateEnabled && (tgt.ztestMethod >= 1u && tgt.ztestMethod <= 3u) &&
                !tgt.pabe && allowWrapU && tex.tfx <= 1u)
            {
                ++t_gsPerf.sprRejOther;
                if (dxTotal < 3) ++t_gsPerf.sprRejOthDx;
                if (sp.texRectBase == nullptr) ++t_gsPerf.sprRejOthTex;
                if (sp.maxUWidth < (kLinear ? 2u : 1u)) ++t_gsPerf.sprRejOthUWid;
                if (!tgt.useDirectFb || (!fbWriteEnabled && !tgt.zWriteEnabled) || !allowPsmSse) ++t_gsPerf.sprRejOthFb;
                if (tgt.alphaBlendEnabled && !(tgt.asel <= 2u && tgt.bsel <= 2u && tgt.dsel <= 2u && tgt.csel <= 2u))
                    ++t_gsPerf.sprRejOthBlend;
            }
            const uint64_t drawPixels = static_cast<uint64_t>(sp.drawX1 - sp.drawX0 + 1) *
                                        static_cast<uint64_t>(sp.yEnd - sp.yStart + 1);
            if (drawPixels >= 1024ull && !t_gsPerf.sprRejSampled)
            {
                t_gsPerf.sprRejSampleFbp = ctx.frame.fbp;
                t_gsPerf.sprRejSampleFpsm = tgt.fpsm;
                t_gsPerf.sprRejSampleFbmsk = tgt.fbmsk;
                t_gsPerf.sprRejSampleTest = ctx.test;
                t_gsPerf.sprRejSampleZtst = tgt.ztestMethod;
                t_gsPerf.sprRejSampleWrap = sampler.wrapU;
                t_gsPerf.sprRejSampleTfx = tex.tfx;
                t_gsPerf.sprRejSampleTexW = static_cast<uint32_t>(sampler.texW);
                t_gsPerf.sprRejSampleTexH = static_cast<uint32_t>(sampler.texH);
                t_gsPerf.sprRejSampleMaxUW = sp.maxUWidth;
                t_gsPerf.sprRejSampleDx = dxTotal;
                t_gsPerf.sprRejSampled = true;
            }
        }

        if (perfDiag && canFastScanline)
        {
            ++t_gsPerf.sprFastCalls;
            t_gsPerf.sprFastPixels += static_cast<uint64_t>(fastX1 - fastX0 + 1) *
                                      static_cast<uint64_t>(sp.yEnd - sp.yStart + 1);
        }

        const bool needModulate = (tex.tfx == 0u) && (vertPacked != 0x80808080u);
        const bool replaceAlphaWithVert = (tex.tcc == 0u);
        const bool fastBlend = tgt.alphaBlendEnabled;
        const bool preserveTop24 = tgt.fbIs24;
        const bool ct24BlendAlpha = (tgt.fpsm == GS_PSM_CT24);
        const uint32_t effFbmsk = preserveTop24 ? (tgt.fbmsk | 0xFF000000u) : tgt.fbmsk;
        const bool hasFbmsk = (effFbmsk != 0u);
        const bool ate = tgt.alphaTestEffective;
        const uint8_t atst = static_cast<uint8_t>((tgt.testReg >> 1) & 0x7u);
        const uint8_t aref = static_cast<uint8_t>((tgt.testReg >> 4) & 0xFFu);
        const uint8_t afail = static_cast<uint8_t>((tgt.testReg >> 12) & 0x3u);
        const bool afailRgbOnly = (ate && afail == 3u && tgt.fpsm == GS_PSM_CT32);
        const bool fbaAlpha = tgt.forceFba && !preserveTop24;
        const uint32_t fbaMask32 = fbaAlpha ? 0x80000000u : 0x00000000u;
        const int vFixAlpha = static_cast<int>(tgt.alphaFix);
        constexpr int wfMask = kFst ? 0xF0 : 0xFF;

        const uint16_t fogMul16 = static_cast<uint16_t>(sp.fog);
        const uint16_t invFog = static_cast<uint16_t>(255u - sp.fog);
        const uint16_t fogAddR16 = static_cast<uint16_t>((static_cast<uint32_t>(invFog) * tgt.fogR) >> 8);
        const uint16_t fogAddG16 = static_cast<uint16_t>((static_cast<uint32_t>(invFog) * tgt.fogG) >> 8);
        const uint16_t fogAddB16 = static_cast<uint16_t>((static_cast<uint32_t>(invFog) * tgt.fogB) >> 8);

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
        const __m128i zero = _mm_setzero_si128();
        const __m128i vAllOnes = _mm_set1_epi32(-1);
        const __m128i v128 = _mm_set1_epi16(128);
        const __m128i v255 = _mm_set1_epi16(255);
        const __m128i v256 = _mm_set1_epi16(256);
        const __m128i vPacked1 = _mm_cvtsi32_si128(static_cast<int>(vertPacked));
        const __m128i vv16 = _mm_unpacklo_epi8(_mm_unpacklo_epi32(vPacked1, vPacked1), zero);
        const __m128i vRgb16Mask = _mm_set_epi16(0, -1, -1, -1, 0, -1, -1, -1);
        const __m128i vVertA16 = _mm_set_epi16(static_cast<short>(sp.a), 0, 0, 0, static_cast<short>(sp.a), 0, 0, 0);
        const __m128i vVertA32Mask = _mm_set1_epi32(static_cast<int>(static_cast<uint32_t>(sp.a) << 24));
        const __m128i vRgbByteMask4 = _mm_set1_epi32(0x00FFFFFF);
        const __m128i vAlphaByteMask4 = _mm_set1_epi32(static_cast<int>(0xFF000000u));
        const __m128i vAlpha0x80Mask4 = _mm_set1_epi32(static_cast<int>(0x80000000u));
        const __m128i vFbaMask4 = _mm_set1_epi32(static_cast<int>(fbaMask32));
        const __m128i vNotEffFbmsk4 = _mm_set1_epi32(static_cast<int>(~effFbmsk));
        const __m128i vAref4 = _mm_set1_epi32(static_cast<int>(aref));
        const __m128i vFixAlpha16 = _mm_set1_epi16(static_cast<short>(vFixAlpha));
        const __m128i vFogMul16 = _mm_set1_epi16(static_cast<short>(fogMul16));
        const __m128i vFogAdd16 = _mm_set_epi16(
            0, static_cast<short>(fogAddB16), static_cast<short>(fogAddG16), static_cast<short>(fogAddR16),
            0, static_cast<short>(fogAddB16), static_cast<short>(fogAddG16), static_cast<short>(fogAddR16));
        const __m128i vMaskFFFFFF4 = _mm_set1_epi32(0x00FFFFFF);
        const __m128i vZ1Key4 = _mm_xor_si128(_mm_set1_epi32(static_cast<int>(sp.z1)), vAlpha0x80Mask4);

#if defined(__AVX2__)
        const __m256i v256Zero = _mm256_setzero_si256();
        const __m256i v256AllOnes = _mm256_set1_epi32(-1);
        const __m256i v256_128 = _mm256_set1_epi16(128);
        const __m256i v256_255 = _mm256_set1_epi16(255);
        const __m256i v256_256 = _mm256_set1_epi16(256);
        const __m256i v256_vv16 = _mm256_set_m128i(vv16, vv16);
        const __m256i v256Rgb16Mask = _mm256_set_m128i(vRgb16Mask, vRgb16Mask);
        const __m256i v256VertA16 = _mm256_set_m128i(vVertA16, vVertA16);
        const __m256i v256VertA32Mask = _mm256_set1_epi32(static_cast<int>(static_cast<uint32_t>(sp.a) << 24));
        const __m256i v256RgbByteMask = _mm256_set1_epi32(0x00FFFFFF);
        const __m256i v256AlphaByteMask = _mm256_set1_epi32(static_cast<int>(0xFF000000u));
        const __m256i v256Alpha0x80Mask = _mm256_set1_epi32(static_cast<int>(0x80000000u));
        const __m256i v256FbaMask = _mm256_set1_epi32(static_cast<int>(fbaMask32));
        const __m256i v256NotEffFbmsk = _mm256_set1_epi32(static_cast<int>(~effFbmsk));
        const __m256i v256Aref = _mm256_set1_epi32(static_cast<int>(aref));
        const __m256i v256FixAlpha16 = _mm256_set1_epi16(static_cast<short>(vFixAlpha));
        const __m256i v256FogMul16 = _mm256_set1_epi16(static_cast<short>(fogMul16));
        const __m256i v256FogAdd16 = _mm256_set_m128i(vFogAdd16, vFogAdd16);
        const __m256i v256MaskFFFFFF = _mm256_set1_epi32(0x00FFFFFF);
        const __m256i v256Z1Key = _mm256_xor_si256(_mm256_set1_epi32(static_cast<int>(sp.z1)), v256Alpha0x80Mask);
#endif
#endif

        int lastNearU = -0x7FFFFFFF, lastNearV = -0x7FFFFFFF;
        uint32_t lastNearTexel = 0u;
        int lastBiU0 = -0x7FFFFFFF, lastBiV0 = -0x7FFFFFFF;
        uint32_t c00 = 0u, c10 = 0u, c01 = 0u, c11 = 0u;
        bool biUniform = false;

        for (int y = sp.yStart; y <= sp.yEnd; ++y)
        {
            const float ty = (static_cast<float>(y - sp.unclippedY0) + 0.5f) * sp.invSpriteH;
            const float rowTexVf = sp.v0f + (sp.v1f - sp.v0f) * ty;
            float effVf = rowTexVf;
            int fixedVClamped = 0;
            if constexpr (kFst)
            {
                fixedVClamped = clampInt(static_cast<int>((rowTexVf * 16.0f) + 0.5f), 0, 0xFFFF);
                effVf = static_cast<float>(static_cast<uint16_t>(fixedVClamped)) * (1.0f / 16.0f);
            }

            uint32_t nearWrappedV = 0u;
            int sv = 0;
            int v0i = 0;
            uint32_t biWrappedV0 = 0u, biWrappedV1 = 0u;
            int wfy = 0;
            const uint32_t *flatNearRow = nullptr;
            const uint32_t *flatBiRow0 = nullptr;
            const uint32_t *flatBiRow1 = nullptr;

            if constexpr (!kLinear)
            {
                sv = kFst ? (fixedVClamped >> 4) : static_cast<int>(effVf);
                nearWrappedV = wrapCoordRuntime(sv, sampler.texH, sampler.texHMask, sampler.wrapV, sampler.minV, sampler.maxV);
                if (sp.texRectBase && allowWrapU && allowWrapV &&
                    nearWrappedV >= sp.texVOrigin && nearWrappedV < static_cast<uint32_t>(sampler.texH))
                    flatNearRow = sp.texRectBase + static_cast<size_t>(nearWrappedV - sp.texVOrigin) * sp.texRowStride;
            }
            else
            {
                if constexpr (kFst)
                {
                    const int shiftedV = fixedVClamped - 8;
                    v0i = (shiftedV >= 0) ? (shiftedV >> 4) : -1;
                    wfy = (shiftedV - (v0i << 4)) << 4;
                }
                else
                {
                    const float sampleV = effVf - 0.5f;
                    v0i = fastFloorInt(sampleV);
                    wfy = clampInt(static_cast<int>((sampleV - static_cast<float>(v0i)) * 256.0f + 0.5f), 0, 256);
                }
                biWrappedV0 = wrapCoordRuntime(v0i, sampler.texH, sampler.texHMask, sampler.wrapV, sampler.minV, sampler.maxV);
                biWrappedV1 = wrapCoordRuntime(v0i + 1, sampler.texH, sampler.texHMask, sampler.wrapV, sampler.minV, sampler.maxV);
                if (sp.texRectBase && allowWrapU && allowWrapV &&
                    biWrappedV0 >= sp.texVOrigin && biWrappedV0 < static_cast<uint32_t>(sampler.texH) &&
                    biWrappedV1 >= sp.texVOrigin && biWrappedV1 < static_cast<uint32_t>(sampler.texH))
                {
                    flatBiRow0 = sp.texRectBase + static_cast<size_t>(biWrappedV0 - sp.texVOrigin) * sp.texRowStride;
                    flatBiRow1 = sp.texRectBase + static_cast<size_t>(biWrappedV1 - sp.texVOrigin) * sp.texRowStride;
                }
            }

            uint32_t fbPageRow = 0u;
            const uint16_t *fbRowOff = (fbWriteEnabled || tgt.dateEnabled) ? getFbRowOffsets(tgt, y, fbPageRow) : nullptr;
            uint32_t zPageRow = 0u;
            const uint16_t *zRowOff = getZRowOffsets(tgt, y, zPageRow);

            float texUf = sp.startU;
            auto sampleSprTexel = [&]() noexcept -> uint32_t
            {
                if (uiSubScanline2x)
                {
                    const float cScale = kFst ? 16.0f : 1.0f;
                    const float uScaled = texUf * cScale;
                    const float vScaledA = (rowTexVf - 0.25f * dvDySpr) * cScale;
                    const float vScaledB = (rowTexVf + 0.25f * dvDySpr) * cScale;
                    const uint32_t tA = sampleTriTexCoords<kLinear, kFst>(
                        sampler, uScaled, vScaledA,
                        lastNearU, lastNearV, lastNearTexel, lastBiU0, lastBiV0,
                        c00, c10, c01, c11, biUniform);
                    const uint32_t tB = sampleTriTexCoords<kLinear, kFst>(
                        sampler, uScaled, vScaledB,
                        lastNearU, lastNearV, lastNearTexel, lastBiU0, lastBiV0,
                        c00, c10, c01, c11, biUniform);
                    return blend2dSubScanlines(tA, tB);
                }
                if constexpr (!kLinear)
                {
                    const int su = kFst ? (clampInt(static_cast<int>((texUf * 16.0f) + 0.5f), 0, 0xFFFF) >> 4)
                                        : static_cast<int>(texUf);
                    if (su != lastNearU || sv != lastNearV)
                    {
                        lastNearU = su;
                        lastNearV = sv;
                        if (flatNearRow)
                        {
                            const uint32_t wu = wrapFastCoordInline(su, sampler.texW, sampler.texWMask, sampler.wrapU, sampler.minU, sampler.maxU);
                            lastNearTexel = flatNearRow[wu - sp.texUOrigin];
                        }
                        else
                        {
                            lastNearTexel = sampleTexelRowInline(sampler, su, nearWrappedV);
                        }
                    }
                    return lastNearTexel;
                }
                else
                {
                    int u0;
                    int wfx;
                    if constexpr (kFst)
                    {
                        const int fixedUClamped = clampInt(static_cast<int>((texUf * 16.0f) + 0.5f), 0, 0xFFFF);
                        const int shiftedU = fixedUClamped - 8;
                        u0 = (shiftedU >= 0) ? (shiftedU >> 4) : -1;
                        wfx = (shiftedU - (u0 << 4)) << 4;
                    }
                    else
                    {
                        const float sampleU = texUf - 0.5f;
                        u0 = fastFloorInt(sampleU);
                        wfx = clampInt(static_cast<int>((sampleU - static_cast<float>(u0)) * 256.0f + 0.5f), 0, 256);
                    }
                    if (u0 != lastBiU0 || v0i != lastBiV0)
                    {
                        if (flatBiRow0)
                        {
                            if (v0i == lastBiV0 && u0 == lastBiU0 + 1)
                            {
                                c00 = c10;
                                c01 = c11;
                                const uint32_t wu1 = wrapFastCoordInline(u0 + 1, sampler.texW, sampler.texWMask, sampler.wrapU, sampler.minU, sampler.maxU);
                                c10 = flatBiRow0[wu1 - sp.texUOrigin];
                                c11 = flatBiRow1[wu1 - sp.texUOrigin];
                            }
                            else
                            {
                                const uint32_t wu0 = wrapFastCoordInline(u0, sampler.texW, sampler.texWMask, sampler.wrapU, sampler.minU, sampler.maxU);
                                const uint32_t wu1 = wrapFastCoordInline(u0 + 1, sampler.texW, sampler.texWMask, sampler.wrapU, sampler.minU, sampler.maxU);
                                c00 = flatBiRow0[wu0 - sp.texUOrigin];
                                c10 = flatBiRow0[wu1 - sp.texUOrigin];
                                c01 = flatBiRow1[wu0 - sp.texUOrigin];
                                c11 = flatBiRow1[wu1 - sp.texUOrigin];
                            }
                        }
                        else if (v0i == lastBiV0 && u0 == lastBiU0 + 1)
                        {
                            c00 = c10;
                            c01 = c11;
                            c10 = sampleTexelRowInline(sampler, u0 + 1, biWrappedV0);
                            c11 = sampleTexelRowInline(sampler, u0 + 1, biWrappedV1);
                        }
                        else
                        {
                            c00 = sampleTexelRowInline(sampler, u0, biWrappedV0);
                            c10 = sampleTexelRowInline(sampler, u0 + 1, biWrappedV0);
                            c01 = sampleTexelRowInline(sampler, u0, biWrappedV1);
                            c11 = sampleTexelRowInline(sampler, u0 + 1, biWrappedV1);
                        }
                        lastBiU0 = u0;
                        lastBiV0 = v0i;
                        biUniform = (c00 == c10 && c00 == c01 && c00 == c11);
                    }
                    return biUniform ? c00 : lerpRgba4Weights(c00, c10, c01, c11, wfx, wfy);
                }
            };

            auto runScalarRange = [&](int rangeX0, int rangeX1) noexcept
            {
                for (int segStart = rangeX0; segStart <= rangeX1;)
                {
                    const uint32_t col = static_cast<uint32_t>(segStart) >> 6;
                    const int segEnd = std::min(rangeX1, (segStart & ~63) + 63);
                    uint8_t *const fbPagePtr = fbRowOff ? (tgt.vram + (((fbPageRow + col) & 511u) << 13)) : nullptr;
                    uint8_t *const zPagePtr = zRowOff ? (tgt.vram + (((zPageRow + col) & 511u) << 13)) : nullptr;

                    for (int x = segStart; x <= segEnd; ++x)
                    {
                        const uint32_t texel = sampleSprTexel();
                        uint32_t outPixel = combineTexturePacked32(tex, vertPacked, texel);
                        if (tgt.fge)
                        {
                            uint8_t fr = static_cast<uint8_t>(outPixel & 0xFFu);
                            uint8_t fg = static_cast<uint8_t>((outPixel >> 8) & 0xFFu);
                            uint8_t fb = static_cast<uint8_t>((outPixel >> 16) & 0xFFu);
                            const uint8_t fa = static_cast<uint8_t>((outPixel >> 24) & 0xFFu);
                            applyFogRgb(fr, fg, fb, sp.fog, tgt);
                            outPixel = pack32(fr, fg, fb, fa);
                        }
                        uint8_t *fbPx = fbRowOff ? fbPxAt(fbPagePtr, fbRowOff, x, tgt.fbIs16) : nullptr;
                        uint8_t *zPx = zRowOff ? zPxAt(zPagePtr, zRowOff, x, tgt.zIs16) : nullptr;
                        if (opaqueDirect)
                        {
                            if (fbWriteEnabled)
                                writeFbDirectAtPtr(tgt, fbPx, outPixel | fbaOrMask, false, 0u);
                            if (tgt.zWriteEnabled)
                                writeZAtPtr(tgt.zpsm, zPx, sp.z1);
                        }
                        else
                        {
                            emitFragmentFast(
                                tgt, fbPx, zPx, !tgt.zHasTest,
                                static_cast<uint8_t>(outPixel & 0xFFu),
                                static_cast<uint8_t>((outPixel >> 8) & 0xFFu),
                                static_cast<uint8_t>((outPixel >> 16) & 0xFFu),
                                static_cast<uint8_t>((outPixel >> 24) & 0xFFu),
                                sp.z1);
                        }
                        texUf += sp.stepU;
                    }
                    segStart = segEnd + 1;
                }
            };

            const bool canRunFastRow =
                canFastScanline &&
                (!fbWriteEnabled || fbRowOff != nullptr) &&
                (!tgt.zHasTest || zRowOff != nullptr) &&
                (fbWriteEnabled || (tgt.zWriteEnabled && zRowOff != nullptr));

            if (!canRunFastRow)
            {
                runScalarRange(sp.drawX0, sp.drawX1);
                continue;
            }

            if (sp.drawX0 < fastX0)
                runScalarRange(sp.drawX0, fastX0 - 1);

            auto emitOneFastPixel = [&](uint8_t *fbPx, uint8_t *zPx, int64_t pxUfx) noexcept
            {
                uint32_t texel = 0u;
                if constexpr (!kLinear)
                {
                    const uint32_t idx = static_cast<uint32_t>(pxUfx >> 32) - sp.texUOrigin;
                    texel = flatNearRow[idx];
                }
                else
                {
                    const uint32_t idx = static_cast<uint32_t>(pxUfx >> 32) - sp.texUOrigin;
                    const int wfx = static_cast<int>(pxUfx >> 24) & wfMask;
                    texel = lerpRgba4Weights(flatBiRow0[idx], flatBiRow0[idx + 1u],
                                             flatBiRow1[idx], flatBiRow1[idx + 1u], wfx, wfy);
                }

                uint32_t outPixel = combineTexturePacked32(tex, vertPacked, texel);
                if (tgt.fge)
                {
                    uint8_t fr = static_cast<uint8_t>(outPixel & 0xFFu);
                    uint8_t fg = static_cast<uint8_t>((outPixel >> 8) & 0xFFu);
                    uint8_t fb = static_cast<uint8_t>((outPixel >> 16) & 0xFFu);
                    const uint8_t fa = static_cast<uint8_t>((outPixel >> 24) & 0xFFu);
                    applyFogRgb(fr, fg, fb, sp.fog, tgt);
                    outPixel = pack32(fr, fg, fb, fa);
                }
                if (opaqueDirect)
                {
                    if (fbWriteEnabled)
                        writeFbDirectAtPtr(tgt, fbPx, outPixel | fbaOrMask, false, 0u);
                    if (zRowOff && tgt.zWriteEnabled)
                        writeZAtPtr(tgt.zpsm, zPx, sp.z1);
                }
                else
                {
                    emitFragmentFast(
                        tgt, fbPx, zPx, !tgt.zHasTest,
                        static_cast<uint8_t>(outPixel & 0xFFu),
                        static_cast<uint8_t>((outPixel >> 8) & 0xFFu),
                        static_cast<uint8_t>((outPixel >> 16) & 0xFFu),
                        static_cast<uint8_t>((outPixel >> 24) & 0xFFu),
                        sp.z1);
                }
            };

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
            const __m128i vFy = _mm_set1_epi16(static_cast<short>(wfy));
            const __m128i vInvFy = _mm_set1_epi16(static_cast<short>(256 - wfy));
            const uint32_t zMask24 = (tgt.zpsm == GS_PSM_Z24) ? 0x00FFFFFFu : 0xFFFFFFFFu;
            const uint32_t z1Masked = sp.z1 & zMask24;
            const uint64_t z1PairBase =
                (static_cast<uint64_t>(z1Masked) << 32) | static_cast<uint64_t>(z1Masked);
#if defined(__AVX2__)
            const __m256i v256Fy = _mm256_set1_epi16(static_cast<short>(wfy));
            const __m256i v256InvFy = _mm256_set1_epi16(static_cast<short>(256 - wfy));
            const __m256i v256Z1Vec = _mm256_set1_epi32(static_cast<int>(sp.z1));
#endif
#endif

            int64_t uFxSeg = uFxFastStart;
            for (int segStart = fastX0; segStart <= fastX1;)
            {
                const uint32_t col = static_cast<uint32_t>(segStart) >> 6;
                const int segEnd = std::min(fastX1, (segStart & ~63) + 63);
                uint8_t *const fbPagePtr = fbRowOff ? (tgt.vram + (((fbPageRow + col) & 511u) << 13)) : nullptr;
                uint8_t *const zPagePtr = zRowOff ? (tgt.vram + (((zPageRow + col) & 511u) << 13)) : nullptr;

                int x = segStart;
                int64_t uFx = uFxSeg;
                uFxSeg += static_cast<int64_t>(segEnd - segStart + 1) * duFx;

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
                if ((x & 1) != 0 && x <= segEnd)
                {
                    uint8_t *const fbPx = fbRowOff ? fbPxAt(fbPagePtr, fbRowOff, x, tgt.fbIs16) : nullptr;
                    uint8_t *const zPx = zRowOff ? zPxAt(zPagePtr, zRowOff, x, tgt.zIs16) : nullptr;
                    emitOneFastPixel(fbPx, zPx, uFx);
                    ++x;
                    uFx += duFx;
                }

                uint32_t cx = static_cast<uint32_t>(x) & 63u;

#if defined(__AVX2__)
                while (x + 7 <= segEnd)
                {
                    __m256i zRaw8 = v256Zero;
                    bool haveZRaw8 = false;
                    int zPassBitMask8 = 0xFF;
                    __m256i zPassMask8 = v256AllOnes;
                    if (tgt.zHasTest)
                    {
                        zRaw8 = spriteLoadZRaw8(tgt, zPagePtr, zRowOff, cx);
                        haveZRaw8 = true;
                        const __m256i sz8 = (tgt.zpsm == GS_PSM_Z24)
                                                ? _mm256_and_si256(zRaw8, v256MaskFFFFFF)
                                                : zRaw8;
                        const __m256i szKey8 = _mm256_xor_si256(sz8, v256Alpha0x80Mask);
                        zPassMask8 = (tgt.ztestMethod == 2u)
                                         ? _mm256_xor_si256(_mm256_cmpgt_epi32(szKey8, v256Z1Key), v256AllOnes)
                                         : _mm256_cmpgt_epi32(v256Z1Key, szKey8);
                        zPassBitMask8 = _mm256_movemask_ps(_mm256_castsi256_ps(zPassMask8));
                        if (zPassBitMask8 == 0)
                        {
                            uFx += 8 * duFx;
                            x += 8;
                            cx += 8u;
                            continue;
                        }
                    }

                    auto writeQuadPairZ8 = [&](int zMask8) noexcept
                    {
                        if (zMask8 == 0)
                            return;
                        spriteStoreConstZQuad(tgt, zPagePtr, zRowOff, x, cx, sp.z1, z1PairBase,
                                              zMask8 & 0xF, _mm256_castsi256_si128(zRaw8), haveZRaw8);
                        spriteStoreConstZQuad(tgt, zPagePtr, zRowOff, x + 4, cx + 4u, sp.z1, z1PairBase,
                                              (zMask8 >> 4) & 0xF, _mm256_extracti128_si256(zRaw8, 1), haveZRaw8);
                    };

                    if (!fbWriteEnabled && !ate)
                    {
                        if (zRowOff && tgt.zWriteEnabled)
                            writeQuadPairZ8(zPassBitMask8);
                        uFx += 8 * duFx;
                        x += 8;
                        cx += 8u;
                        continue;
                    }

                    if constexpr (!kLinear)
                    {
                        if (fbWriteEnabled && !needModulate && !tgt.fge && !fastBlend && !ate &&
                            tgt.fbmsk == 0u && zPassBitMask8 == 0xFF)
                        {
                            const int64_t u1 = uFx + duFx;
                            const int64_t u2 = u1 + duFx;
                            const int64_t u3 = u2 + duFx;
                            const int64_t u4 = u3 + duFx;
                            const int64_t u5 = u4 + duFx;
                            const int64_t u6 = u5 + duFx;
                            const int64_t u7 = u6 + duFx;
                            __m256i out8 = _mm256_set_epi32(
                                static_cast<int>(flatNearRow[static_cast<uint32_t>(u7 >> 32) - sp.texUOrigin]),
                                static_cast<int>(flatNearRow[static_cast<uint32_t>(u6 >> 32) - sp.texUOrigin]),
                                static_cast<int>(flatNearRow[static_cast<uint32_t>(u5 >> 32) - sp.texUOrigin]),
                                static_cast<int>(flatNearRow[static_cast<uint32_t>(u4 >> 32) - sp.texUOrigin]),
                                static_cast<int>(flatNearRow[static_cast<uint32_t>(u3 >> 32) - sp.texUOrigin]),
                                static_cast<int>(flatNearRow[static_cast<uint32_t>(u2 >> 32) - sp.texUOrigin]),
                                static_cast<int>(flatNearRow[static_cast<uint32_t>(u1 >> 32) - sp.texUOrigin]),
                                static_cast<int>(flatNearRow[static_cast<uint32_t>(uFx >> 32) - sp.texUOrigin]));
                            uFx = u7 + duFx;
                            if (replaceAlphaWithVert)
                                out8 = _mm256_or_si256(_mm256_and_si256(out8, v256RgbByteMask), v256VertA32Mask);
                            if (preserveTop24)
                            {
                                const __m256i fbRaw8 = spriteLoadFbRaw8(tgt, fbPagePtr, fbRowOff, cx);
                                out8 = _mm256_or_si256(_mm256_and_si256(out8, v256RgbByteMask),
                                                       _mm256_and_si256(fbRaw8, v256AlphaByteMask));
                            }
                            else if (fbaAlpha)
                            {
                                out8 = _mm256_or_si256(out8, v256FbaMask);
                            }
                            spriteStoreFbRaw8(tgt, fbPagePtr, fbRowOff, cx, out8);
                            if (zRowOff && tgt.zWriteEnabled)
                                writeQuadPairZ8(0xFF);
                            x += 8;
                            cx += 8u;
                            continue;
                        }
                    }

                    __m256i lo16, hi16;
                    if constexpr (!kLinear)
                    {
                        const int64_t u1 = uFx + duFx;
                        const int64_t u2 = u1 + duFx;
                        const int64_t u3 = u2 + duFx;
                        const int64_t u4 = u3 + duFx;
                        const int64_t u5 = u4 + duFx;
                        const int64_t u6 = u5 + duFx;
                        const int64_t u7 = u6 + duFx;
                        const __m256i tex8 = _mm256_set_epi32(
                            static_cast<int>(flatNearRow[static_cast<uint32_t>(u7 >> 32) - sp.texUOrigin]),
                            static_cast<int>(flatNearRow[static_cast<uint32_t>(u6 >> 32) - sp.texUOrigin]),
                            static_cast<int>(flatNearRow[static_cast<uint32_t>(u5 >> 32) - sp.texUOrigin]),
                            static_cast<int>(flatNearRow[static_cast<uint32_t>(u4 >> 32) - sp.texUOrigin]),
                            static_cast<int>(flatNearRow[static_cast<uint32_t>(u3 >> 32) - sp.texUOrigin]),
                            static_cast<int>(flatNearRow[static_cast<uint32_t>(u2 >> 32) - sp.texUOrigin]),
                            static_cast<int>(flatNearRow[static_cast<uint32_t>(u1 >> 32) - sp.texUOrigin]),
                            static_cast<int>(flatNearRow[static_cast<uint32_t>(uFx >> 32) - sp.texUOrigin]));
                        uFx = u7 + duFx;
                        lo16 = _mm256_unpacklo_epi8(tex8, v256Zero);
                        hi16 = _mm256_unpackhi_epi8(tex8, v256Zero);
                    }
                    else
                    {
                        uint32_t idxA[8];
                        int32_t wfxA[8];
                        int64_t curUfx = uFx;
                        for (int k = 0; k < 8; ++k)
                        {
                            idxA[k] = static_cast<uint32_t>(curUfx >> 32) - sp.texUOrigin;
                            wfxA[k] = static_cast<int>(curUfx >> 24) & wfMask;
                            curUfx += duFx;
                        }
                        uFx = curUfx;

                        auto loadBiPair128 = [&](int i0, int i1, __m128i &tOut, __m128i &bOut, __m128i &wxOut) noexcept
                        {
                            const __m128i r0_0 = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(flatBiRow0 + idxA[i0]));
                            const __m128i r0_1 = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(flatBiRow0 + idxA[i1]));
                            const __m128i r1_0 = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(flatBiRow1 + idxA[i0]));
                            const __m128i r1_1 = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(flatBiRow1 + idxA[i1]));
                            tOut = _mm_unpacklo_epi32(r0_0, r0_1);
                            bOut = _mm_unpacklo_epi32(r1_0, r1_1);
                            wxOut = _mm_unpacklo_epi64(
                                _mm_shufflelo_epi16(_mm_cvtsi32_si128(wfxA[i0]), 0),
                                _mm_shufflelo_epi16(_mm_cvtsi32_si128(wfxA[i1]), 0));
                        };
                        auto biBlend8 = [&](int i0, int i1, int i4, int i5) noexcept -> __m256i
                        {
                            __m128i tL, bL, wxL, tH, bH, wxH;
                            loadBiPair128(i0, i1, tL, bL, wxL);
                            loadBiPair128(i4, i5, tH, bH, wxH);
                            const __m256i t256 = _mm256_set_m128i(tH, tL);
                            const __m256i b256 = _mm256_set_m128i(bH, bL);
                            const __m256i wx256 = _mm256_set_m128i(wxH, wxL);
                            const __m256i iwx256 = _mm256_sub_epi16(v256_256, wx256);
                            const __m256i hT = _mm256_srli_epi16(_mm256_add_epi16(_mm256_add_epi16(
                                _mm256_mullo_epi16(_mm256_unpacklo_epi8(t256, v256Zero), iwx256),
                                _mm256_mullo_epi16(_mm256_unpackhi_epi8(t256, v256Zero), wx256)), v256_128), 8);
                            const __m256i hB = _mm256_srli_epi16(_mm256_add_epi16(_mm256_add_epi16(
                                _mm256_mullo_epi16(_mm256_unpacklo_epi8(b256, v256Zero), iwx256),
                                _mm256_mullo_epi16(_mm256_unpackhi_epi8(b256, v256Zero), wx256)), v256_128), 8);
                            return _mm256_srli_epi16(_mm256_add_epi16(_mm256_add_epi16(
                                _mm256_mullo_epi16(hT, v256InvFy),
                                _mm256_mullo_epi16(hB, v256Fy)), v256_128), 8);
                        };
                        lo16 = biBlend8(0, 1, 4, 5);
                        hi16 = biBlend8(2, 3, 6, 7);
                    }

                    if (needModulate)
                    {
                        lo16 = _mm256_min_epi16(_mm256_srli_epi16(_mm256_mullo_epi16(lo16, v256_vv16), 7), v256_255);
                        hi16 = _mm256_min_epi16(_mm256_srli_epi16(_mm256_mullo_epi16(hi16, v256_vv16), 7), v256_255);
                    }
                    if (replaceAlphaWithVert)
                    {
                        lo16 = _mm256_or_si256(_mm256_and_si256(lo16, v256Rgb16Mask), v256VertA16);
                        hi16 = _mm256_or_si256(_mm256_and_si256(hi16, v256Rgb16Mask), v256VertA16);
                    }
                    if (tgt.fge)
                    {
                        const __m256i fogLo = _mm256_add_epi16(
                            _mm256_srli_epi16(_mm256_mullo_epi16(lo16, v256FogMul16), 8), v256FogAdd16);
                        const __m256i fogHi = _mm256_add_epi16(
                            _mm256_srli_epi16(_mm256_mullo_epi16(hi16, v256FogMul16), 8), v256FogAdd16);
                        lo16 = _mm256_or_si256(_mm256_and_si256(fogLo, v256Rgb16Mask), _mm256_andnot_si256(v256Rgb16Mask, lo16));
                        hi16 = _mm256_or_si256(_mm256_and_si256(fogHi, v256Rgb16Mask), _mm256_andnot_si256(v256Rgb16Mask, hi16));
                    }

                    const __m256i src8 = _mm256_packus_epi16(lo16, hi16);
                    __m256i passMask8 = v256AllOnes;
                    int passBitMask8 = 0xFF;
                    if (ate)
                    {
                        const __m256i sa8 = _mm256_srli_epi32(src8, 24);
                        switch (atst)
                        {
                        case 0u: passMask8 = v256Zero; break;
                        case 1u: passMask8 = v256AllOnes; break;
                        case 2u: passMask8 = _mm256_cmpgt_epi32(v256Aref, sa8); break;
                        case 3u: passMask8 = _mm256_xor_si256(_mm256_cmpgt_epi32(sa8, v256Aref), v256AllOnes); break;
                        case 4u: passMask8 = _mm256_cmpeq_epi32(sa8, v256Aref); break;
                        case 5u: passMask8 = _mm256_xor_si256(_mm256_cmpgt_epi32(v256Aref, sa8), v256AllOnes); break;
                        case 6u: passMask8 = _mm256_cmpgt_epi32(sa8, v256Aref); break;
                        case 7u: passMask8 = _mm256_xor_si256(_mm256_cmpeq_epi32(sa8, v256Aref), v256AllOnes); break;
                        }
                        passBitMask8 = _mm256_movemask_ps(_mm256_castsi256_ps(passMask8));
                        if (passBitMask8 == 0 && (afail == 0u || (!fbWriteEnabled && afail != 2u)))
                        {
                            x += 8;
                            cx += 8u;
                            continue;
                        }
                    }

                    const int fbPassBits8 = zPassBitMask8 & ((!ate || afail == 1u || afail == 3u) ? 0xFF : passBitMask8);
                    if (fbWriteEnabled && fbPassBits8 != 0)
                    {
                        const bool partialMask = hasFbmsk || (zPassBitMask8 != 0xFF) ||
                                                 (ate && afail != 1u && passBitMask8 != 0xFF && !(afail == 3u && !afailRgbOnly));
                        const bool needFbRaw8 = fastBlend || partialMask;
                        __m256i fbRaw8 = v256Zero;
                        if (needFbRaw8)
                            fbRaw8 = spriteLoadFbRaw8(tgt, fbPagePtr, fbRowOff, cx);

                        __m256i out8;
                        if (!fastBlend)
                        {
                            out8 = fbaAlpha ? _mm256_or_si256(src8, v256FbaMask) : src8;
                        }
                        else
                        {
                            const __m256i dst8 = ct24BlendAlpha
                                                     ? _mm256_or_si256(_mm256_and_si256(fbRaw8, v256RgbByteMask), v256Alpha0x80Mask)
                                                     : (preserveTop24 ? _mm256_and_si256(fbRaw8, v256RgbByteMask) : fbRaw8);
                            const __m256i dLo16 = _mm256_unpacklo_epi8(dst8, v256Zero);
                            const __m256i dHi16 = _mm256_unpackhi_epi8(dst8, v256Zero);

                            const __m256i aLo = (tgt.asel == 0u) ? lo16 : ((tgt.asel == 1u) ? dLo16 : v256Zero);
                            const __m256i aHi = (tgt.asel == 0u) ? hi16 : ((tgt.asel == 1u) ? dHi16 : v256Zero);
                            const __m256i bLo = (tgt.bsel == 0u) ? lo16 : ((tgt.bsel == 1u) ? dLo16 : v256Zero);
                            const __m256i bHi = (tgt.bsel == 0u) ? hi16 : ((tgt.bsel == 1u) ? dHi16 : v256Zero);
                            const __m256i dLo = (tgt.dsel == 0u) ? lo16 : ((tgt.dsel == 1u) ? dLo16 : v256Zero);
                            const __m256i dHi = (tgt.dsel == 0u) ? hi16 : ((tgt.dsel == 1u) ? dHi16 : v256Zero);

                            __m256i cLo, cHi;
                            if (tgt.csel == 0u)
                            {
                                cLo = _mm256_shufflehi_epi16(_mm256_shufflelo_epi16(lo16, 0xFF), 0xFF);
                                cHi = _mm256_shufflehi_epi16(_mm256_shufflelo_epi16(hi16, 0xFF), 0xFF);
                            }
                            else if (tgt.csel == 1u)
                            {
                                cLo = _mm256_shufflehi_epi16(_mm256_shufflelo_epi16(dLo16, 0xFF), 0xFF);
                                cHi = _mm256_shufflehi_epi16(_mm256_shufflelo_epi16(dHi16, 0xFF), 0xFF);
                            }
                            else
                            {
                                cLo = v256FixAlpha16;
                                cHi = v256FixAlpha16;
                            }

                            const __m256i diffLo = _mm256_sub_epi16(aLo, bLo);
                            const __m256i loPLo = _mm256_mullo_epi16(diffLo, cLo);
                            const __m256i hiPLo = _mm256_mulhi_epi16(diffLo, cLo);
                            const __m256i resLo = _mm256_add_epi16(
                                _mm256_or_si256(_mm256_slli_epi16(hiPLo, 9), _mm256_srli_epi16(loPLo, 7)), dLo);

                            const __m256i diffHi = _mm256_sub_epi16(aHi, bHi);
                            const __m256i loPHi = _mm256_mullo_epi16(diffHi, cHi);
                            const __m256i hiPHi = _mm256_mulhi_epi16(diffHi, cHi);
                            const __m256i resHi = _mm256_add_epi16(
                                _mm256_or_si256(_mm256_slli_epi16(hiPHi, 9), _mm256_srli_epi16(loPHi, 7)), dHi);

                            out8 = _mm256_packus_epi16(resLo, resHi);
                            const __m256i alphaSrc8 = fbaAlpha ? _mm256_or_si256(src8, v256FbaMask) : src8;
                            out8 = _mm256_or_si256(_mm256_and_si256(out8, v256RgbByteMask),
                                                   _mm256_and_si256(alphaSrc8, v256AlphaByteMask));
                        }

                        if (partialMask)
                        {
                            __m256i fbWriteMask8 = _mm256_and_si256(zPassMask8, v256NotEffFbmsk);
                            if (ate && afail != 1u)
                            {
                                if (afailRgbOnly)
                                    fbWriteMask8 = _mm256_and_si256(_mm256_or_si256(passMask8, v256RgbByteMask), fbWriteMask8);
                                else if (afail == 0u || afail == 2u)
                                    fbWriteMask8 = _mm256_and_si256(passMask8, fbWriteMask8);
                            }
                            out8 = _mm256_or_si256(
                                _mm256_and_si256(out8, fbWriteMask8),
                                _mm256_andnot_si256(fbWriteMask8, fbRaw8));
                        }
                        spriteStoreFbRaw8(tgt, fbPagePtr, fbRowOff, cx, out8);
                    }

                    if (zRowOff && tgt.zWriteEnabled)
                    {
                        const int zMask8 = zPassBitMask8 & ((ate && afail != 2u) ? passBitMask8 : 0xFF);
                        writeQuadPairZ8(zMask8);
                    }
                    x += 8;
                    cx += 8u;
                }
#endif

                while (x + 3 <= segEnd)
                {
                    __m128i zRaw4 = zero;
                    bool haveZRaw4 = false;
                    int zPassBitMask = 0xF;
                    __m128i zPassMask4 = vAllOnes;
                    if (tgt.zHasTest)
                    {
                        zRaw4 = spriteLoadZRaw4(tgt, zPagePtr, zRowOff, cx);
                        haveZRaw4 = true;
                        const __m128i sz4 = (tgt.zpsm == GS_PSM_Z24)
                                                ? _mm_and_si128(zRaw4, vMaskFFFFFF4)
                                                : zRaw4;
                        const __m128i szKey4 = _mm_xor_si128(sz4, vAlpha0x80Mask4);
                        zPassMask4 = (tgt.ztestMethod == 2u)
                                         ? _mm_xor_si128(_mm_cmpgt_epi32(szKey4, vZ1Key4), vAllOnes)
                                         : _mm_cmpgt_epi32(vZ1Key4, szKey4);
                        zPassBitMask = _mm_movemask_ps(_mm_castsi128_ps(zPassMask4));
                        if (zPassBitMask == 0)
                        {
                            uFx += 4 * duFx;
                            x += 4;
                            cx += 4u;
                            continue;
                        }
                    }

                    if (!fbWriteEnabled && !ate)
                    {
                        if (zRowOff && tgt.zWriteEnabled)
                            spriteStoreConstZQuad(tgt, zPagePtr, zRowOff, x, cx, sp.z1, z1PairBase, zPassBitMask, zRaw4, haveZRaw4);
                        uFx += 4 * duFx;
                        x += 4;
                        cx += 4u;
                        continue;
                    }

                    if constexpr (!kLinear)
                    {
                        if (fbWriteEnabled && !needModulate && !tgt.fge && !fastBlend && !ate &&
                            tgt.fbmsk == 0u && zPassBitMask == 0xF)
                        {
                            const uint32_t t0 = flatNearRow[static_cast<uint32_t>(uFx >> 32) - sp.texUOrigin];
                            const int64_t uFx1 = uFx + duFx;
                            const uint32_t t1 = flatNearRow[static_cast<uint32_t>(uFx1 >> 32) - sp.texUOrigin];
                            const int64_t uFx2 = uFx1 + duFx;
                            const uint32_t t2 = flatNearRow[static_cast<uint32_t>(uFx2 >> 32) - sp.texUOrigin];
                            const int64_t uFx3 = uFx2 + duFx;
                            const uint32_t t3 = flatNearRow[static_cast<uint32_t>(uFx3 >> 32) - sp.texUOrigin];
                            uFx = uFx3 + duFx;

                            __m128i out4 = _mm_set_epi32(static_cast<int>(t3), static_cast<int>(t2),
                                                         static_cast<int>(t1), static_cast<int>(t0));
                            if (replaceAlphaWithVert)
                                out4 = _mm_or_si128(_mm_and_si128(out4, vRgbByteMask4), vVertA32Mask);
                            if (preserveTop24)
                            {
                                const __m128i fbRaw4 = spriteLoadFbRaw4(tgt, fbPagePtr, fbRowOff, cx);
                                out4 = _mm_or_si128(_mm_and_si128(out4, vRgbByteMask4),
                                                    _mm_and_si128(fbRaw4, vAlphaByteMask4));
                            }
                            else if (fbaAlpha)
                            {
                                out4 = _mm_or_si128(out4, vFbaMask4);
                            }
                            spriteStoreFbRaw4(tgt, fbPagePtr, fbRowOff, cx, out4);
                            if (zRowOff && tgt.zWriteEnabled)
                                spriteStoreConstZQuad(tgt, zPagePtr, zRowOff, x, cx, sp.z1, z1PairBase, 0xF, zRaw4, haveZRaw4);
                            x += 4;
                            cx += 4u;
                            continue;
                        }
                    }

                    __m128i lo16, hi16;
                    if constexpr (!kLinear)
                    {
                        const uint32_t t0 = flatNearRow[static_cast<uint32_t>(uFx >> 32) - sp.texUOrigin];
                        const int64_t uFx1 = uFx + duFx;
                        const uint32_t t1 = flatNearRow[static_cast<uint32_t>(uFx1 >> 32) - sp.texUOrigin];
                        const int64_t uFx2 = uFx1 + duFx;
                        const uint32_t t2 = flatNearRow[static_cast<uint32_t>(uFx2 >> 32) - sp.texUOrigin];
                        const int64_t uFx3 = uFx2 + duFx;
                        const uint32_t t3 = flatNearRow[static_cast<uint32_t>(uFx3 >> 32) - sp.texUOrigin];
                        uFx = uFx3 + duFx;
                        const __m128i tex4 = _mm_set_epi32(static_cast<int>(t3), static_cast<int>(t2),
                                                           static_cast<int>(t1), static_cast<int>(t0));
                        lo16 = _mm_unpacklo_epi8(tex4, zero);
                        hi16 = _mm_unpackhi_epi8(tex4, zero);
                    }
                    else
                    {
                        const uint32_t idx0 = static_cast<uint32_t>(uFx >> 32) - sp.texUOrigin;
                        const int wfx0 = static_cast<int>(uFx >> 24) & wfMask;
                        const int64_t uFx1 = uFx + duFx;
                        const uint32_t idx1 = static_cast<uint32_t>(uFx1 >> 32) - sp.texUOrigin;
                        const int wfx1 = static_cast<int>(uFx1 >> 24) & wfMask;
                        const int64_t uFx2 = uFx1 + duFx;
                        const uint32_t idx2 = static_cast<uint32_t>(uFx2 >> 32) - sp.texUOrigin;
                        const int wfx2 = static_cast<int>(uFx2 >> 24) & wfMask;
                        const int64_t uFx3 = uFx2 + duFx;
                        const uint32_t idx3 = static_cast<uint32_t>(uFx3 >> 32) - sp.texUOrigin;
                        const int wfx3 = static_cast<int>(uFx3 >> 24) & wfMask;
                        uFx = uFx3 + duFx;

                        auto biPair = [&](uint32_t i0, int wf0, uint32_t i1, int wf1) noexcept -> __m128i
                        {
                            const __m128i r0_0 = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(flatBiRow0 + i0));
                            const __m128i r0_1 = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(flatBiRow0 + i1));
                            const __m128i r1_0 = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(flatBiRow1 + i0));
                            const __m128i r1_1 = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(flatBiRow1 + i1));
                            const __m128i top = _mm_unpacklo_epi32(r0_0, r0_1);
                            const __m128i bot = _mm_unpacklo_epi32(r1_0, r1_1);
                            const __m128i wx = _mm_unpacklo_epi64(
                                _mm_shufflelo_epi16(_mm_cvtsi32_si128(wf0), 0),
                                _mm_shufflelo_epi16(_mm_cvtsi32_si128(wf1), 0));
                            const __m128i iwx = _mm_sub_epi16(v256, wx);
                            const __m128i hT = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(
                                _mm_mullo_epi16(_mm_unpacklo_epi8(top, zero), iwx),
                                _mm_mullo_epi16(_mm_unpackhi_epi8(top, zero), wx)), v128), 8);
                            const __m128i hB = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(
                                _mm_mullo_epi16(_mm_unpacklo_epi8(bot, zero), iwx),
                                _mm_mullo_epi16(_mm_unpackhi_epi8(bot, zero), wx)), v128), 8);
                            return _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(
                                _mm_mullo_epi16(hT, vInvFy),
                                _mm_mullo_epi16(hB, vFy)), v128), 8);
                        };
                        lo16 = biPair(idx0, wfx0, idx1, wfx1);
                        hi16 = biPair(idx2, wfx2, idx3, wfx3);
                    }

                    if (needModulate)
                    {
                        lo16 = _mm_min_epi16(_mm_srli_epi16(_mm_mullo_epi16(lo16, vv16), 7), v255);
                        hi16 = _mm_min_epi16(_mm_srli_epi16(_mm_mullo_epi16(hi16, vv16), 7), v255);
                    }
                    if (replaceAlphaWithVert)
                    {
                        lo16 = _mm_or_si128(_mm_and_si128(lo16, vRgb16Mask), vVertA16);
                        hi16 = _mm_or_si128(_mm_and_si128(hi16, vRgb16Mask), vVertA16);
                    }
                    if (tgt.fge)
                    {
                        const __m128i fogLo = _mm_add_epi16(
                            _mm_srli_epi16(_mm_mullo_epi16(lo16, vFogMul16), 8), vFogAdd16);
                        const __m128i fogHi = _mm_add_epi16(
                            _mm_srli_epi16(_mm_mullo_epi16(hi16, vFogMul16), 8), vFogAdd16);
                        lo16 = _mm_or_si128(_mm_and_si128(fogLo, vRgb16Mask), _mm_andnot_si128(vRgb16Mask, lo16));
                        hi16 = _mm_or_si128(_mm_and_si128(fogHi, vRgb16Mask), _mm_andnot_si128(vRgb16Mask, hi16));
                    }

                    const __m128i src4 = _mm_packus_epi16(lo16, hi16);
                    __m128i passMask4 = vAllOnes;
                    int passBitMask = 0xF;
                    if (ate)
                    {
                        const __m128i sa4 = _mm_srli_epi32(src4, 24);
                        switch (atst)
                        {
                        case 0u: passMask4 = zero; break;
                        case 1u: passMask4 = vAllOnes; break;
                        case 2u: passMask4 = _mm_cmpgt_epi32(vAref4, sa4); break;
                        case 3u: passMask4 = _mm_xor_si128(_mm_cmpgt_epi32(sa4, vAref4), vAllOnes); break;
                        case 4u: passMask4 = _mm_cmpeq_epi32(sa4, vAref4); break;
                        case 5u: passMask4 = _mm_xor_si128(_mm_cmpgt_epi32(vAref4, sa4), vAllOnes); break;
                        case 6u: passMask4 = _mm_cmpgt_epi32(sa4, vAref4); break;
                        case 7u: passMask4 = _mm_xor_si128(_mm_cmpeq_epi32(sa4, vAref4), vAllOnes); break;
                        }
                        passBitMask = _mm_movemask_ps(_mm_castsi128_ps(passMask4));
                        if (passBitMask == 0 && (afail == 0u || (!fbWriteEnabled && afail != 2u)))
                        {
                            x += 4;
                            cx += 4u;
                            continue;
                        }
                    }

                    const int fbPassBits = zPassBitMask & ((!ate || afail == 1u || afail == 3u) ? 0xF : passBitMask);
                    if (fbWriteEnabled && fbPassBits != 0)
                    {
                        const bool partialMask = hasFbmsk || (zPassBitMask != 0xF) ||
                                                 (ate && afail != 1u && passBitMask != 0xF && !(afail == 3u && !afailRgbOnly));
                        const bool needFbRaw4 = fastBlend || partialMask;
                        __m128i fbRaw4 = zero;
                        if (needFbRaw4)
                            fbRaw4 = spriteLoadFbRaw4(tgt, fbPagePtr, fbRowOff, cx);

                        __m128i out4;
                        if (!fastBlend)
                        {
                            out4 = fbaAlpha ? _mm_or_si128(src4, vFbaMask4) : src4;
                        }
                        else
                        {
                            const __m128i dst4 = ct24BlendAlpha
                                                     ? _mm_or_si128(_mm_and_si128(fbRaw4, vRgbByteMask4), vAlpha0x80Mask4)
                                                     : (preserveTop24 ? _mm_and_si128(fbRaw4, vRgbByteMask4) : fbRaw4);
                            const __m128i dLo16 = _mm_unpacklo_epi8(dst4, zero);
                            const __m128i dHi16 = _mm_unpackhi_epi8(dst4, zero);

                            const __m128i aLo = (tgt.asel == 0u) ? lo16 : ((tgt.asel == 1u) ? dLo16 : zero);
                            const __m128i aHi = (tgt.asel == 0u) ? hi16 : ((tgt.asel == 1u) ? dHi16 : zero);
                            const __m128i bLo = (tgt.bsel == 0u) ? lo16 : ((tgt.bsel == 1u) ? dLo16 : zero);
                            const __m128i bHi = (tgt.bsel == 0u) ? hi16 : ((tgt.bsel == 1u) ? dHi16 : zero);
                            const __m128i dLo = (tgt.dsel == 0u) ? lo16 : ((tgt.dsel == 1u) ? dLo16 : zero);
                            const __m128i dHi = (tgt.dsel == 0u) ? hi16 : ((tgt.dsel == 1u) ? dHi16 : zero);

                            __m128i cLo, cHi;
                            if (tgt.csel == 0u)
                            {
                                cLo = _mm_shufflehi_epi16(_mm_shufflelo_epi16(lo16, 0xFF), 0xFF);
                                cHi = _mm_shufflehi_epi16(_mm_shufflelo_epi16(hi16, 0xFF), 0xFF);
                            }
                            else if (tgt.csel == 1u)
                            {
                                cLo = _mm_shufflehi_epi16(_mm_shufflelo_epi16(dLo16, 0xFF), 0xFF);
                                cHi = _mm_shufflehi_epi16(_mm_shufflelo_epi16(dHi16, 0xFF), 0xFF);
                            }
                            else
                            {
                                cLo = vFixAlpha16;
                                cHi = vFixAlpha16;
                            }

                            const __m128i diffLo = _mm_sub_epi16(aLo, bLo);
                            const __m128i loPLo = _mm_mullo_epi16(diffLo, cLo);
                            const __m128i hiPLo = _mm_mulhi_epi16(diffLo, cLo);
                            const __m128i resLo = _mm_add_epi16(
                                _mm_or_si128(_mm_slli_epi16(hiPLo, 9), _mm_srli_epi16(loPLo, 7)), dLo);

                            const __m128i diffHi = _mm_sub_epi16(aHi, bHi);
                            const __m128i loPHi = _mm_mullo_epi16(diffHi, cHi);
                            const __m128i hiPHi = _mm_mulhi_epi16(diffHi, cHi);
                            const __m128i resHi = _mm_add_epi16(
                                _mm_or_si128(_mm_slli_epi16(hiPHi, 9), _mm_srli_epi16(loPHi, 7)), dHi);

                            out4 = _mm_packus_epi16(resLo, resHi);
                            const __m128i alphaSrc4 = fbaAlpha ? _mm_or_si128(src4, vFbaMask4) : src4;
                            out4 = _mm_or_si128(_mm_and_si128(out4, vRgbByteMask4),
                                                _mm_and_si128(alphaSrc4, vAlphaByteMask4));
                        }

                        if (partialMask)
                        {
                            __m128i fbWriteMask4 = _mm_and_si128(zPassMask4, vNotEffFbmsk4);
                            if (ate && afail != 1u)
                            {
                                if (afailRgbOnly)
                                    fbWriteMask4 = _mm_and_si128(_mm_or_si128(passMask4, vRgbByteMask4), fbWriteMask4);
                                else if (afail == 0u || afail == 2u)
                                    fbWriteMask4 = _mm_and_si128(passMask4, fbWriteMask4);
                            }
                            out4 = _mm_or_si128(
                                _mm_and_si128(out4, fbWriteMask4),
                                _mm_andnot_si128(fbWriteMask4, fbRaw4));
                        }
                        spriteStoreFbRaw4(tgt, fbPagePtr, fbRowOff, cx, out4);
                    }

                    if (zRowOff && tgt.zWriteEnabled)
                    {
                        const int zMask = zPassBitMask & ((ate && afail != 2u) ? passBitMask : 0xF);
                        spriteStoreConstZQuad(tgt, zPagePtr, zRowOff, x, cx, sp.z1, z1PairBase, zMask, zRaw4, haveZRaw4);
                    }
                    x += 4;
                    cx += 4u;
                }
#endif
                while (x <= segEnd)
                {
                    uint8_t *const fbPx = fbRowOff ? fbPxAt(fbPagePtr, fbRowOff, x, tgt.fbIs16) : nullptr;
                    uint8_t *const zPx = zRowOff ? zPxAt(zPagePtr, zRowOff, x, tgt.zIs16) : nullptr;
                    emitOneFastPixel(fbPx, zPx, uFx);
                    ++x;
                    uFx += duFx;
                }
                segStart = segEnd + 1;
            }

            if (fastX1 < sp.drawX1)
            {
                lastNearU = -0x7FFFFFFF;
                lastBiU0 = -0x7FFFFFFF;
                texUf = static_cast<float>(u0d + static_cast<double>(fastX1 + 1 - sp.drawX0) * stepUd);
                runScalarRange(fastX1 + 1, sp.drawX1);
            }
            else if (sp.drawX0 < fastX0)
            {
                lastNearU = -0x7FFFFFFF;
                lastBiU0 = -0x7FFFFFFF;
            }
        }
    }

    inline void executeUntexturedSpriteDirectScanlines(const FastTargetContext &tgt,
                                                      int drawX0,
                                                      int drawX1,
                                                      int yStart,
                                                      int yEnd,
                                                      uint32_t z1,
                                                      uint8_t r,
                                                      uint8_t g,
                                                      uint8_t b,
                                                      uint8_t a,
                                                      uint8_t fog) noexcept
    {
        uint8_t fr = r, fg = g, fb = b, fa = a;
        if (tgt.fge)
            applyFogRgb(fr, fg, fb, fog, tgt);

        const PixelWriteMask writeMask = tgt.alphaTestEffective
                                             ? classifyAlphaTest(tgt.testReg, fa, tgt.fpsm)
                                             : PixelWriteMask{};
        if (tgt.alphaTestEffective && !writeMask.writesAnything())
            return;

        const bool preserveDestAlpha = writeMask.writeRgb && !writeMask.writeAlpha && tgt.fpsm == GS_PSM_CT32;
        const bool writeFb = writeMask.writesFramebuffer() && !tgt.fbWriteMaskedOut;
        const bool writeZ = writeMask.writeDepth && tgt.zWriteEnabled;
        const uint8_t outA = (writeMask.writeAlpha && tgt.forceFba) ? static_cast<uint8_t>(fa | 0x80u) : fa;
        const uint32_t solidPixel = pack32(fr, fg, fb, outA);
        const uint16_t solidPixel16 = tgt.fbIs16 ? Rgba8888ToRgba5551(solidPixel) : 0u;
        const uint32_t effKeepMask32 = tgt.fbmsk | (tgt.fbIs24 ? 0xFF000000u : 0u) | (preserveDestAlpha ? 0xFF000000u : 0u);
        const uint32_t effWriteBits32 = solidPixel & ~effKeepMask32;

        const bool simpleSolid = !tgt.dateEnabled && !tgt.alphaBlendEnabled && tgt.ztestMethod == 1u;
        const bool fastBlend32 =
#if defined(__SSE4_1__)
            (!tgt.dateEnabled && tgt.alphaBlendEnabled && !(tgt.pabe && (fa & 0x80u) == 0u) &&
             tgt.ztestMethod == 1u && !writeZ && writeFb && !tgt.fbIs16 &&
             tgt.fpsm != GS_PSM_Z24 && (!tgt.fbIs24 || tgt.csel != 1u));
#else
            false;
#endif

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
        const __m128i vSolid32 = _mm_set1_epi32(static_cast<int>(effWriteBits32));
        const __m128i vKeep32 = _mm_set1_epi32(static_cast<int>(effKeepMask32));
        const __m128i vZ32 = _mm_set1_epi32(static_cast<int>(z1));
        const __m128i vZ24Mask = _mm_set1_epi32(static_cast<int>(0xFF000000u));
        const __m128i vZ24Val = _mm_set1_epi32(static_cast<int>(z1 & 0x00FFFFFFu));
#endif
#if defined(__SSE4_1__)
        const __m128i vZero = _mm_setzero_si128();
        const __m128i v255 = _mm_set1_epi32(255);
        const __m128i vSr = _mm_set1_epi32(static_cast<int>(fr));
        const __m128i vSg = _mm_set1_epi32(static_cast<int>(fg));
        const __m128i vSb = _mm_set1_epi32(static_cast<int>(fb));
        const __m128i vOutAShift = _mm_set1_epi32(static_cast<int>(static_cast<uint32_t>(outA) << 24u));
        const __m128i vFixedAlpha = _mm_set1_epi32((tgt.csel == 0u) ? static_cast<int>(fa) : static_cast<int>(tgt.alphaFix));
#endif

        for (int y = yStart; y <= yEnd; ++y)
        {
            uint32_t fbPageRow = 0u;
            const uint16_t *fbRowOff = (writeFb || tgt.dateEnabled) ? getFbRowOffsets(tgt, y, fbPageRow) : nullptr;
            uint32_t zPageRow = 0u;
            const uint16_t *zRowOff = getZRowOffsets(tgt, y, zPageRow);

            int x = drawX0;
            while (x <= drawX1)
            {
                const uint32_t col = static_cast<uint32_t>(x) >> 6;
                const int segEnd = std::min(drawX1, (x & ~63) + 63);
                uint8_t *const fbPagePtr = fbRowOff ? (tgt.vram + (((fbPageRow + col) & 511u) << 13)) : nullptr;
                uint8_t *const zPagePtr = zRowOff ? (tgt.vram + (((zPageRow + col) & 511u) << 13)) : nullptr;

                if (simpleSolid)
                {
                    if (!writeFb)
                    {
                        if (writeZ)
                        {
                            int px = x;
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
                            if (tgt.zpsm == GS_PSM_Z32)
                            {
                                if ((px & 1) != 0 && px <= segEnd)
                                {
                                    writeZAtPtr(tgt.zpsm, zPxAt(zPagePtr, zRowOff, px, tgt.zIs16), z1);
                                    ++px;
                                }
                                for (; px + 1 <= segEnd; px += 2)
                                    _mm_storel_epi64(reinterpret_cast<__m128i *>(zPagePtr + (static_cast<uint32_t>(zRowOff[px & 63]) << 2)), vZ32);
                            }
                            else if (tgt.zpsm == GS_PSM_Z24)
                            {
                                if ((px & 1) != 0 && px <= segEnd)
                                {
                                    writeZAtPtr(tgt.zpsm, zPxAt(zPagePtr, zRowOff, px, tgt.zIs16), z1);
                                    ++px;
                                }
                                for (; px + 3 <= segEnd; px += 4)
                                {
                                    const uint32_t cx = static_cast<uint32_t>(px & 63);
                                    uint8_t *zp0 = zPagePtr + (static_cast<uint32_t>(zRowOff[cx]) << 2);
                                    uint8_t *zp2 = zPagePtr + (static_cast<uint32_t>(zRowOff[cx + 2u]) << 2);
                                    const __m128i old4 = _mm_unpacklo_epi64(
                                        _mm_loadl_epi64(reinterpret_cast<const __m128i *>(zp0)),
                                        _mm_loadl_epi64(reinterpret_cast<const __m128i *>(zp2)));
                                    const __m128i out4 = _mm_or_si128(_mm_and_si128(old4, vZ24Mask), vZ24Val);
                                    _mm_storel_epi64(reinterpret_cast<__m128i *>(zp0), out4);
                                    _mm_storel_epi64(reinterpret_cast<__m128i *>(zp2), _mm_unpackhi_epi64(out4, out4));
                                }
                                if (px + 1 <= segEnd)
                                {
                                    uint8_t *zp0 = zPagePtr + (static_cast<uint32_t>(zRowOff[px & 63]) << 2);
                                    const __m128i old2 = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(zp0));
                                    const __m128i out2 = _mm_or_si128(_mm_and_si128(old2, vZ24Mask), vZ24Val);
                                    _mm_storel_epi64(reinterpret_cast<__m128i *>(zp0), out2);
                                    px += 2;
                                }
                            }
#endif
                            for (; px <= segEnd; ++px)
                                writeZAtPtr(tgt.zpsm, zPxAt(zPagePtr, zRowOff, px, tgt.zIs16), z1);
                        }
                    }
                    else if (!tgt.fbIs16 && effKeepMask32 == 0u && !writeZ)
                    {
                        int px = x;
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
                        if ((px & 1) != 0 && px <= segEnd)
                        {
                            storeU32(fbPagePtr + (static_cast<uint32_t>(fbRowOff[px & 63]) << 2), effWriteBits32);
                            ++px;
                        }
                        for (; px + 3 <= segEnd; px += 4)
                        {
                            const uint32_t cx = static_cast<uint32_t>(px & 63);
                            _mm_storel_epi64(reinterpret_cast<__m128i *>(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cx]) << 2)), vSolid32);
                            _mm_storel_epi64(reinterpret_cast<__m128i *>(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cx + 2u]) << 2)), vSolid32);
                        }
                        if (px + 1 <= segEnd)
                        {
                            _mm_storel_epi64(reinterpret_cast<__m128i *>(fbPagePtr + (static_cast<uint32_t>(fbRowOff[px & 63]) << 2)), vSolid32);
                            px += 2;
                        }
#endif
                        for (; px <= segEnd; ++px)
                            storeU32(fbPagePtr + (static_cast<uint32_t>(fbRowOff[px & 63]) << 2), effWriteBits32);
                    }
                    else if (!tgt.fbIs16 && effKeepMask32 == 0u && writeZ && tgt.zpsm == GS_PSM_Z32)
                    {
                        int px = x;
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
                        if ((px & 1) != 0 && px <= segEnd)
                        {
                            storeU32(fbPagePtr + (static_cast<uint32_t>(fbRowOff[px & 63]) << 2), effWriteBits32);
                            storeU32(zPagePtr + (static_cast<uint32_t>(zRowOff[px & 63]) << 2), z1);
                            ++px;
                        }
                        for (; px + 1 <= segEnd; px += 2)
                        {
                            const uint32_t cx = static_cast<uint32_t>(px & 63);
                            _mm_storel_epi64(reinterpret_cast<__m128i *>(fbPagePtr + (static_cast<uint32_t>(fbRowOff[cx]) << 2)), vSolid32);
                            _mm_storel_epi64(reinterpret_cast<__m128i *>(zPagePtr + (static_cast<uint32_t>(zRowOff[cx]) << 2)), vZ32);
                        }
#endif
                        for (; px <= segEnd; ++px)
                        {
                            storeU32(fbPagePtr + (static_cast<uint32_t>(fbRowOff[px & 63]) << 2), effWriteBits32);
                            storeU32(zPagePtr + (static_cast<uint32_t>(zRowOff[px & 63]) << 2), z1);
                        }
                    }
                    else if (!tgt.fbIs16 && effKeepMask32 != 0u && !writeZ)
                    {
                        int px = x;
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
                        if ((px & 1) != 0 && px <= segEnd)
                        {
                            uint8_t *fbPx = fbPagePtr + (static_cast<uint32_t>(fbRowOff[px & 63]) << 2);
                            storeU32(fbPx, (loadU32(fbPx) & effKeepMask32) | effWriteBits32);
                            ++px;
                        }
                        for (; px + 3 <= segEnd; px += 4)
                        {
                            const uint32_t cx = static_cast<uint32_t>(px & 63);
                            uint8_t *p0 = fbPagePtr + (static_cast<uint32_t>(fbRowOff[cx]) << 2);
                            uint8_t *p2 = fbPagePtr + (static_cast<uint32_t>(fbRowOff[cx + 2u]) << 2);
                            const __m128i old4 = _mm_unpacklo_epi64(
                                _mm_loadl_epi64(reinterpret_cast<const __m128i *>(p0)),
                                _mm_loadl_epi64(reinterpret_cast<const __m128i *>(p2)));
                            const __m128i out4 = _mm_or_si128(_mm_and_si128(old4, vKeep32), vSolid32);
                            _mm_storel_epi64(reinterpret_cast<__m128i *>(p0), out4);
                            _mm_storel_epi64(reinterpret_cast<__m128i *>(p2), _mm_unpackhi_epi64(out4, out4));
                        }
#endif
                        for (; px <= segEnd; ++px)
                        {
                            uint8_t *fbPx = fbPagePtr + (static_cast<uint32_t>(fbRowOff[px & 63]) << 2);
                            storeU32(fbPx, (loadU32(fbPx) & effKeepMask32) | effWriteBits32);
                        }
                    }
                    else if (!tgt.fbIs16 && writeZ && (tgt.zpsm == GS_PSM_Z32 || tgt.zpsm == GS_PSM_Z24))
                    {
                        const uint32_t z24Write = z1 & 0x00FFFFFFu;
                        auto writeFbScalar = [&](int p) {
                            uint8_t *fbPx = fbPagePtr + (static_cast<uint32_t>(fbRowOff[p & 63]) << 2);
                            storeU32(fbPx, effKeepMask32 != 0u ? ((loadU32(fbPx) & effKeepMask32) | effWriteBits32) : effWriteBits32);
                        };
                        auto writeZScalar = [&](int p) {
                            uint8_t *zPx = zPagePtr + (static_cast<uint32_t>(zRowOff[p & 63]) << 2);
                            storeU32(zPx, (tgt.zpsm == GS_PSM_Z24) ? ((loadU32(zPx) & 0xFF000000u) | z24Write) : z1);
                        };
                        int px = x;
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
                        auto rmw4 = [](uint8_t *pagePtr, auto rowOff, uint32_t cx, __m128i vMask, __m128i vVal) {
                            uint8_t *p0 = pagePtr + (static_cast<uint32_t>(rowOff[cx]) << 2);
                            uint8_t *p2 = pagePtr + (static_cast<uint32_t>(rowOff[cx + 2u]) << 2);
                            const __m128i old4 = _mm_unpacklo_epi64(
                                _mm_loadl_epi64(reinterpret_cast<const __m128i *>(p0)),
                                _mm_loadl_epi64(reinterpret_cast<const __m128i *>(p2)));
                            const __m128i out4 = _mm_or_si128(_mm_and_si128(old4, vMask), vVal);
                            _mm_storel_epi64(reinterpret_cast<__m128i *>(p0), out4);
                            _mm_storel_epi64(reinterpret_cast<__m128i *>(p2), _mm_unpackhi_epi64(out4, out4));
                        };
                        auto store4 = [](uint8_t *pagePtr, auto rowOff, uint32_t cx, __m128i vVal) {
                            _mm_storel_epi64(reinterpret_cast<__m128i *>(pagePtr + (static_cast<uint32_t>(rowOff[cx]) << 2)), vVal);
                            _mm_storel_epi64(reinterpret_cast<__m128i *>(pagePtr + (static_cast<uint32_t>(rowOff[cx + 2u]) << 2)), vVal);
                        };
                        if ((px & 1) != 0 && px <= segEnd)
                        {
                            writeFbScalar(px);
                            writeZScalar(px);
                            ++px;
                        }
                        if (effKeepMask32 == 0u)
                        {
                            // GS_PSM_Z32 with effKeepMask32 == 0u is handled by the direct-store branch above.
                            for (; px + 3 <= segEnd; px += 4)
                            {
                                const uint32_t cx = static_cast<uint32_t>(px & 63);
                                store4(fbPagePtr, fbRowOff, cx, vSolid32);
                                rmw4(zPagePtr, zRowOff, cx, vZ24Mask, vZ24Val);
                            }
                        }
                        else if (tgt.zpsm == GS_PSM_Z32)
                        {
                            for (; px + 3 <= segEnd; px += 4)
                            {
                                const uint32_t cx = static_cast<uint32_t>(px & 63);
                                rmw4(fbPagePtr, fbRowOff, cx, vKeep32, vSolid32);
                                store4(zPagePtr, zRowOff, cx, vZ32);
                            }
                        }
                        else
                        {
                            for (; px + 3 <= segEnd; px += 4)
                            {
                                const uint32_t cx = static_cast<uint32_t>(px & 63);
                                rmw4(fbPagePtr, fbRowOff, cx, vKeep32, vSolid32);
                                rmw4(zPagePtr, zRowOff, cx, vZ24Mask, vZ24Val);
                            }
                        }
#endif
                        for (; px <= segEnd; ++px)
                        {
                            writeFbScalar(px);
                            writeZScalar(px);
                        }
                    }
                    else if (tgt.fbIs16 && tgt.fbmsk == 0u && !writeZ)
                    {
                        for (int px = x; px <= segEnd; ++px)
                            storeU16(fbPagePtr + (static_cast<uint32_t>(fbRowOff[px & 63]) << 1), solidPixel16);
                    }
                    else
                    {
                        for (int px = x; px <= segEnd; ++px)
                        {
                            if (!tgt.fbIs16)
                            {
                                uint8_t *fbPx = fbPagePtr + (static_cast<uint32_t>(fbRowOff[px & 63]) << 2);
                                if (effKeepMask32 == 0u)
                                    storeU32(fbPx, effWriteBits32);
                                else
                                    storeU32(fbPx, (loadU32(fbPx) & effKeepMask32) | effWriteBits32);
                            }
                            else
                            {
                                uint8_t *fbPx = fbPagePtr + (static_cast<uint32_t>(fbRowOff[px & 63]) << 1);
                                if (tgt.fbmsk == 0u)
                                {
                                    storeU16(fbPx, solidPixel16);
                                }
                                else
                                {
                                    const uint32_t fbrgba = Rgba5551ToRgba8888(loadU16(fbPx));
                                    storeU16(fbPx, Rgba8888ToRgba5551((solidPixel & ~tgt.fbmsk) | (fbrgba & tgt.fbmsk)));
                                }
                            }
                            if (writeZ)
                                writeZAtPtr(tgt.zpsm, zPxAt(zPagePtr, zRowOff, px, tgt.zIs16), z1);
                        }
                    }
                }
#if defined(__SSE4_1__)
                else if (fastBlend32)
                {
                    int px = x;
                    while ((px & 1) != 0 && px <= segEnd)
                    {
                        uint8_t *fbPx = fbPxAt(fbPagePtr, fbRowOff, px, false);
                        emitFragmentFast(tgt, fbPx, nullptr, true, fr, fg, fb, fa, z1);
                        ++px;
                    }
                    auto blendCh4 = [&](const __m128i &sVec, const __m128i &dVec, const __m128i &cAlpha) noexcept -> __m128i
                    {
                        const __m128i aTerm = (tgt.asel == 0u) ? sVec : ((tgt.asel == 1u) ? dVec : vZero);
                        const __m128i bTerm = (tgt.bsel == 0u) ? sVec : ((tgt.bsel == 1u) ? dVec : vZero);
                        const __m128i dTerm = (tgt.dsel == 0u) ? sVec : ((tgt.dsel == 1u) ? dVec : vZero);
                        const __m128i res = _mm_add_epi32(_mm_srai_epi32(_mm_mullo_epi32(_mm_sub_epi32(aTerm, bTerm), cAlpha), 7), dTerm);
                        return _mm_min_epi32(_mm_max_epi32(res, vZero), v255);
                    };
                    for (; px + 3 <= segEnd; px += 4)
                    {
                        const uint32_t cx = static_cast<uint32_t>(px & 63);
                        uint8_t *const p0 = fbPagePtr + (static_cast<uint32_t>(fbRowOff[cx]) << 2);
                        uint8_t *const p2 = fbPagePtr + (static_cast<uint32_t>(fbRowOff[cx + 2u]) << 2);
                        const __m128i fb4 = _mm_unpacklo_epi64(
                            _mm_loadl_epi64(reinterpret_cast<const __m128i *>(p0)),
                            _mm_loadl_epi64(reinterpret_cast<const __m128i *>(p2)));
                        const __m128i dr = _mm_and_si128(fb4, v255);
                        const __m128i dg = _mm_and_si128(_mm_srli_epi32(fb4, 8), v255);
                        const __m128i db = _mm_and_si128(_mm_srli_epi32(fb4, 16), v255);
                        const __m128i cAlpha = (tgt.csel == 1u) ? _mm_srli_epi32(fb4, 24) : vFixedAlpha;
                        const __m128i rr = blendCh4(vSr, dr, cAlpha);
                        const __m128i rg = blendCh4(vSg, dg, cAlpha);
                        const __m128i rb = blendCh4(vSb, db, cAlpha);
                        __m128i out4 = _mm_or_si128(
                            _mm_or_si128(rr, _mm_slli_epi32(rg, 8)),
                            _mm_or_si128(_mm_slli_epi32(rb, 16), vOutAShift));
                        if (effKeepMask32 != 0u)
                            out4 = _mm_or_si128(_mm_andnot_si128(vKeep32, out4), _mm_and_si128(fb4, vKeep32));
                        _mm_storel_epi64(reinterpret_cast<__m128i *>(p0), out4);
                        _mm_storel_epi64(reinterpret_cast<__m128i *>(p2), _mm_unpackhi_epi64(out4, out4));
                    }
                    for (; px <= segEnd; ++px)
                    {
                        uint8_t *fbPx = fbPxAt(fbPagePtr, fbRowOff, px, false);
                        emitFragmentFast(tgt, fbPx, nullptr, true, fr, fg, fb, fa, z1);
                    }
                }
#endif
#if defined(__SSE4_1__)
                else if (!tgt.dateEnabled && !tgt.alphaBlendEnabled && tgt.zHasTest && zRowOff &&
                         !tgt.fbIs16 && (!writeZ || tgt.zpsm == GS_PSM_Z32 || tgt.zpsm == GS_PSM_Z24) &&
                         (tgt.zpsm == GS_PSM_Z32 || tgt.zpsm == GS_PSM_Z24))
                {
                    int px = x;
                    while ((px & 1) != 0 && px <= segEnd)
                    {
                        uint8_t *fbPx = fbRowOff ? fbPxAt(fbPagePtr, fbRowOff, px, false) : nullptr;
                        uint8_t *zPx = zPxAt(zPagePtr, zRowOff, px, false);
                        emitFragmentFast(tgt, fbPx, zPx, false, fr, fg, fb, fa, z1);
                        ++px;
                    }
                    const __m128i vZMask24 = _mm_set1_epi32(0x00FFFFFF);
                    const __m128i vSignFlip = _mm_set1_epi32(static_cast<int>(0x80000000u));
                    const __m128i vAllOnes = _mm_set1_epi32(-1);
                    const __m128i vIz24Gt = _mm_set1_epi32(static_cast<int>(z1 & 0x00FFFFFFu));
                    const __m128i vIz24GePlus1 = _mm_set1_epi32(static_cast<int>((z1 & 0x00FFFFFFu) + 1u));
                    const __m128i vIz32Signed = _mm_set1_epi32(static_cast<int>(z1 ^ 0x80000000u));
                    for (; px + 3 <= segEnd; px += 4)
                    {
                        const uint32_t cx = static_cast<uint32_t>(px & 63);
                        uint8_t *const zp0 = zPagePtr + (static_cast<uint32_t>(zRowOff[cx]) << 2);
                        uint8_t *const zp2 = zPagePtr + (static_cast<uint32_t>(zRowOff[cx + 2u]) << 2);
                        const __m128i rawZ4 = _mm_unpacklo_epi64(
                            _mm_loadl_epi64(reinterpret_cast<const __m128i *>(zp0)),
                            _mm_loadl_epi64(reinterpret_cast<const __m128i *>(zp2)));
                        __m128i pass4;
                        if (tgt.zpsm == GS_PSM_Z24)
                        {
                            const __m128i sz = _mm_and_si128(rawZ4, vZMask24);
                            pass4 = (tgt.ztestMethod == 2u)
                                        ? _mm_cmpgt_epi32(vIz24GePlus1, sz)
                                        : _mm_cmpgt_epi32(vIz24Gt, sz);
                        }
                        else
                        {
                            const __m128i szSigned = _mm_xor_si128(rawZ4, vSignFlip);
                            pass4 = (tgt.ztestMethod == 2u)
                                        ? _mm_xor_si128(_mm_cmpgt_epi32(szSigned, vIz32Signed), vAllOnes)
                                        : _mm_cmpgt_epi32(vIz32Signed, szSigned);
                        }
                        const int passBits = _mm_movemask_ps(_mm_castsi128_ps(pass4));
                        if (passBits == 0)
                            continue;
                        if (writeFb)
                        {
                            uint8_t *const fp0 = fbPagePtr + (static_cast<uint32_t>(fbRowOff[cx]) << 2);
                            uint8_t *const fp2 = fbPagePtr + (static_cast<uint32_t>(fbRowOff[cx + 2u]) << 2);
                            if (passBits == 15 && effKeepMask32 == 0u)
                            {
                                _mm_storel_epi64(reinterpret_cast<__m128i *>(fp0), vSolid32);
                                _mm_storel_epi64(reinterpret_cast<__m128i *>(fp2), vSolid32);
                            }
                            else
                            {
                                const __m128i oldFb4 = _mm_unpacklo_epi64(
                                    _mm_loadl_epi64(reinterpret_cast<const __m128i *>(fp0)),
                                    _mm_loadl_epi64(reinterpret_cast<const __m128i *>(fp2)));
                                const __m128i wrFb4 = (effKeepMask32 != 0u)
                                                          ? _mm_or_si128(_mm_and_si128(oldFb4, vKeep32), vSolid32)
                                                          : vSolid32;
                                const __m128i outFb4 = (passBits == 15)
                                                           ? wrFb4
                                                           : _mm_blendv_epi8(oldFb4, wrFb4, pass4);
                                _mm_storel_epi64(reinterpret_cast<__m128i *>(fp0), outFb4);
                                _mm_storel_epi64(reinterpret_cast<__m128i *>(fp2), _mm_unpackhi_epi64(outFb4, outFb4));
                            }
                        }
                        if (writeZ)
                        {
                            const __m128i wrZ4 = (tgt.zpsm == GS_PSM_Z24)
                                                     ? _mm_or_si128(_mm_and_si128(rawZ4, vZ24Mask), vZ24Val)
                                                     : vZ32;
                            const __m128i outZ4 = (passBits == 15)
                                                      ? wrZ4
                                                      : _mm_blendv_epi8(rawZ4, wrZ4, pass4);
                            _mm_storel_epi64(reinterpret_cast<__m128i *>(zp0), outZ4);
                            _mm_storel_epi64(reinterpret_cast<__m128i *>(zp2), _mm_unpackhi_epi64(outZ4, outZ4));
                        }
                    }
                    for (; px <= segEnd; ++px)
                    {
                        uint8_t *fbPx = fbRowOff ? fbPxAt(fbPagePtr, fbRowOff, px, false) : nullptr;
                        uint8_t *zPx = zPxAt(zPagePtr, zRowOff, px, false);
                        emitFragmentFast(tgt, fbPx, zPx, false, fr, fg, fb, fa, z1);
                    }
                }
#endif
                else
                {
                    for (int px = x; px <= segEnd; ++px)
                    {
                        uint8_t *fbPx = fbRowOff ? fbPxAt(fbPagePtr, fbRowOff, px, tgt.fbIs16) : nullptr;
                        uint8_t *zPx = zRowOff ? zPxAt(zPagePtr, zRowOff, px, tgt.zIs16) : nullptr;
                        emitFragmentFast(tgt, fbPx, zPx, !tgt.zHasTest, fr, fg, fb, fa, z1);
                    }
                }
                x = segEnd + 1;
            }
        }
    }

    inline void executeSpriteBandDirect(const DeferredSpriteData &sd,
                                        const GSDrawState &state,
                                        const FastTargetContext &tgt,
                                        FastTexSampler &sampler,
                                        int bandY0,
                                        int bandY1) noexcept
    {
        const int yStart = std::max(sd.drawY0, bandY0);
        const int yEnd = std::min(sd.drawY1, bandY1);
        if (yStart > yEnd)
            return;

        const uint8_t r = sd.v1.r, g = sd.v1.g, b = sd.v1.b, a = sd.v1.a;
        if (!state.prim.tme)
        {
            executeUntexturedSpriteDirectScanlines(
                tgt, sd.drawX0, sd.drawX1, yStart, yEnd, sd.z1, r, g, b, a, sd.v1.fog);
            return;
        }

        float u0f, v0f, u1f, v1f;
        if (state.prim.fst)
        {
            u0f = static_cast<float>(sd.v0.u) * (1.0f / 16.0f);
            v0f = static_cast<float>(sd.v0.v) * (1.0f / 16.0f);
            u1f = static_cast<float>(sd.v1.u) * (1.0f / 16.0f);
            v1f = static_cast<float>(sd.v1.v) * (1.0f / 16.0f);
        }
        else
        {
            const float q0 = fabsQ(sd.v0.q);
            const float q1 = fabsQ(sd.v1.q);
            const float fTexW = static_cast<float>(sampler.texW);
            const float fTexH = static_cast<float>(sampler.texH);
            u0f = (sd.v0.s / q0) * fTexW;
            v0f = (sd.v0.t / q0) * fTexH;
            u1f = (sd.v1.s / q1) * fTexW;
            v1f = (sd.v1.t / q1) * fTexH;
        }
        if (sd.swapX)
            std::swap(u0f, u1f);
        if (sd.swapY)
            std::swap(v0f, v1f);

        const float invSpriteW = 1.0f / std::max(1.0f, static_cast<float>(sd.spanX));
        const float invSpriteH = 1.0f / std::max(1.0f, static_cast<float>(sd.spanY));
        const float stepU = (u1f - u0f) * invSpriteW;
        const float baseTx = (static_cast<float>(sd.drawX0 - sd.unclippedX0) + 0.5f) * invSpriteW;
        const float startU = u0f + (u1f - u0f) * baseTx;

        const SpriteTexturedFastArgs args{
            state, tgt, sampler,
            sampler.flatTex,
            1u << sampler.flatWShift,
            0u, 0u,
            static_cast<uint32_t>(sampler.texW),
            false,
            sd.drawX0, sd.drawX1,
            yStart, yEnd,
            sd.unclippedY0,
            invSpriteH,
            u0f, v0f, v1f,
            startU, stepU,
            sd.z1,
            r, g, b, a, sd.v1.fog,
            false};
        if (state.linearFilter)
        {
            if (state.prim.fst)
                executeTexturedSpriteDirectScanlines<true, true>(args);
            else
                executeTexturedSpriteDirectScanlines<true, false>(args);
        }
        else
        {
            if (state.prim.fst)
                executeTexturedSpriteDirectScanlines<false, true>(args);
            else
                executeTexturedSpriteDirectScanlines<false, false>(args);
        }
    }
}

struct GSCpuBackend::DeferredBatchState
{
    static constexpr size_t kMaxStates = 4096u;
    static constexpr size_t kMaxPrims = 32768u;
    static constexpr uint32_t kMaxBands = 128u;

    enum class WorkerJobKind : uint8_t
    {
        Bands = 0u,
        TexBuilds = 1u
    };

    struct TexBuildTask
    {
        FlatTexBuildDesc desc{};
        const GSDrawState *state = nullptr;
        const uint32_t *clut = nullptr;
        std::vector<uint32_t> pixels;
        int32_t nextInBucket = -1;
    };

    struct TexBuildSlice
    {
        uint32_t taskIdx = 0u;
        uint32_t y0 = 0u;
        uint32_t y1 = 0u;
    };

    uint32_t numTotalThreads = 1u;
    std::vector<std::thread> workers;
    std::vector<std::unique_ptr<GSMem::TexturePageCache>> texCaches;
    std::vector<uint64_t> cacheGens;

    std::mutex workMutex;
    std::condition_variable cvWork;
    std::condition_variable cvDone;
    bool workersStarted = false;
    bool stop = false;
    uint64_t jobSeq = 0u;
    uint32_t activeWorkers = 0u;
    WorkerJobKind jobKind = WorkerJobKind::Bands;
    std::vector<TexBuildTask> texBuildTasks;
    std::vector<TexBuildSlice> texBuildSlices;
    uint32_t activeTexBuildCount = 0u;
    std::atomic<uint32_t> nextTexTaskCursor{0u};
    std::vector<int32_t> missTaskForState;
    std::vector<uint8_t> missTaskIsLeader;
    std::array<int32_t, 512> texTaskBuckets{};
    std::array<uint64_t, 8> usedTexPages{};
    bool csm2Used = false;

    bool activeTargetValid = false;
    uint32_t targetFbp = 0u;
    uint32_t targetFbw = 1u;
    uint8_t targetFpsm = GS_PSM_CT32;
    bool targetHasZ = false;
    bool targetHasFbWrite = false;
    bool targetHasZWrite = false;
    uint32_t targetZbp = 0u;
    uint8_t targetZpsm = GS_PSM_Z32;
    uint32_t bandShift = 5u;
    int maxScissorY = 0;
    int targetMinY = 0;
    int targetMaxY = 0;
    int fbWriteMinY = 0;
    int fbWriteMaxY = 0;
    int zWriteMinY = 0;
    int zWriteMaxY = 0;
    uint64_t batchTexGen = 1u;
    uint64_t cacheEpochGen = 1u;
    uint64_t totalScanlineWork = 0u;
    uint64_t totalAreaWork = 0u;

    std::array<uint64_t, 512> visibleTexPageGen{};
    std::array<uint64_t, 8> dirtyPagesPendingTexFlush{};
    std::array<uint64_t, 8> lastSampledTexPages{};
    bool hasDirtyPagesPendingTexFlush = false;
    bool texFlushSawDeferred = false;

    gs_gpu::GpuSceneFrame gpuFrame{};
    std::unordered_map<uint64_t, int32_t> gpuTexIndex{};
    std::unordered_set<uint64_t> gpuUploadedKeys{};
    std::unordered_map<uint64_t, uint64_t> gpuDynamicTexGen{};
    uint64_t lastGpuTexCacheEpoch = 0u;
    uint32_t lastGpuPresentDispFbp = 0xFFFFFFFFu;
    uint64_t lastGpuPresentVsync = ~0ull;
    uint32_t gpuFlipsWithoutScene3D = 0u;
    bool gpuFrameSawResolveOrFlip = false;
    uint32_t gpuDiagCounter = 0u;
    int menuMaxScissorY = 0;
    uint32_t lastMenuSceneHeight = 256u;
    uint32_t menuTargetFbp = 0xFFFFFFFFu;
    bool lastMenuPublishedFullCover = false;
    bool gpuDisplayVramCleared = false;

    void discardGpuFrame()
    {
        gpuFrame.clear();
        gpuFrame.vertices.reserve(49152u);
        gpuFrame.calls.reserve(512u);
        gpuFrame.textures.reserve(512u);
        gpuTexIndex.clear();
        gpuFrameSawResolveOrFlip = false;
        gpuFlipsWithoutScene3D = 0u;
        menuMaxScissorY = 0;
        menuTargetFbp = 0xFFFFFFFFu;
    }

    bool publishGpuMenuFrameIfReady(bool allowSmallBatch = false)
    {
        if (gpuFrame.hasScene3D || !gpuFrame.isMenuScene || gpuFrame.vertices.empty() || gpuFrame.calls.empty())
            return false;
        if (!allowSmallBatch && gpuFrame.vertices.size() < 18u)
            return false;
        gpuFrame.sceneWidth = 640u;
        if (menuMaxScissorY >= 460)
            lastMenuSceneHeight = 512u;
        else if (menuMaxScissorY >= 300)
            lastMenuSceneHeight = 448u;
        else if (menuMaxScissorY >= 232)
            lastMenuSceneHeight = 256u;
        else if (menuMaxScissorY >= 200)
            lastMenuSceneHeight = 224u;
        gpuFrame.sceneHeight = lastMenuSceneHeight;
        lastMenuPublishedFullCover = (gpuFrame.vertices.size() >= 24u) ||
                                     (!gpuFrame.calls.empty() && gpuFrame.calls[0].texW >= 512u);
        gs_gpu::GpuFrameBridge::instance().publishMenuFrame(std::move(gpuFrame));
        discardGpuFrame();
        return true;
    }

    void appendMenuBlitQuad(uint32_t dstFbpPage,
                            uint32_t dstX,
                            uint32_t dstY,
                            uint32_t w,
                            uint32_t h,
                            const uint32_t *rgbaPixels)
    {
        if (!rgbaPixels || w < 32u || h < 16u || dstFbpPage >= 200u)
            return;
        static const bool allowGpuMenusEnv = []()
        {
            const char *env = std::getenv("GT3_GPU_MENUS");
            return !env || std::strcmp(env, "0") != 0;
        }();
        auto &bridge = gs_gpu::GpuFrameBridge::instance();
        if (!allowGpuMenusEnv || !bridge.isMenuGpuEnabled() || bridge.isActive3D() || gpuFrame.hasScene3D)
            return;

        const uint64_t curTexEpoch = bridge.texCacheEpoch();
        if (curTexEpoch != lastGpuTexCacheEpoch)
        {
            lastGpuTexCacheEpoch = curTexEpoch;
            gpuUploadedKeys.clear();
            gpuDynamicTexGen.clear();
        }

        if (gpuFrame.isMenuScene && menuTargetFbp != 0xFFFFFFFFu && dstFbpPage != menuTargetFbp)
        {
            publishGpuMenuFrameIfReady(false);
        }
        gpuFrame.isMenuScene = true;
        gpuFrame.displayFbp = dstFbpPage;
        menuTargetFbp = dstFbpPage;
        bridge.resetNonMenuStreak();
        const int endY = static_cast<int>(dstY + h) - 1;
        if (endY > menuMaxScissorY)
            menuMaxScissorY = endY;

        const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
        uint64_t tkey = 14695981039346656037ull;
        auto mix = [&](uint64_t v) { tkey = (tkey ^ v) * 1099511628211ull; };
        mix(0x4D424C54ull); // 'MBLT'
        mix(w);
        mix(h);
        const size_t step = std::max<size_t>(1u, count / 1024u);
        for (size_t i = 0u; i < count; i += step)
            mix(rgbaPixels[i]);

        int32_t texSlot = -1;
        auto it = gpuTexIndex.find(tkey);
        if (it != gpuTexIndex.end())
        {
            texSlot = it->second;
        }
        else
        {
            texSlot = static_cast<int32_t>(gpuFrame.textures.size());
            gs_gpu::GpuTexSnapshot refSnap{};
            refSnap.key = tkey;
            refSnap.width = static_cast<uint16_t>(w);
            refSnap.height = static_cast<uint16_t>(h);
            if (gpuUploadedKeys.insert(tkey).second)
            {
                gs_gpu::GpuTexSnapshot uploadSnap = refSnap;
                uploadSnap.pixels.assign(rgbaPixels, rgbaPixels + count);
                bridge.queueTextureUpload(std::move(uploadSnap));
            }
            gpuFrame.textures.push_back(std::move(refSnap));
            gpuTexIndex[tkey] = texSlot;
        }

        gs_gpu::GpuDrawCall dc{};
        dc.firstVertex = static_cast<uint32_t>(gpuFrame.vertices.size());
        dc.vertexCount = 6u;
        dc.texKey = tkey;
        dc.texSlot = texSlot;
        dc.texW = static_cast<uint16_t>(w);
        dc.texH = static_cast<uint16_t>(h);
        dc.tme = 1u;
        dc.tfx = 1u; // DECAL
        dc.tcc = 0u;
        dc.linear = 1u;
        dc.clampU = 1u;
        dc.clampV = 1u;
        dc.fst = 1u;
        dc.abe = 0u;
        dc.ztst = 1u; // ALWAYS
        dc.zwrite = 0u;
        dc.fbwrite = 0xFu;
        dc.scax0 = 0;
        dc.scay0 = 0;
        dc.scax1 = 639;
        dc.scay1 = 511;
        gpuFrame.calls.push_back(dc);

        const float x0 = static_cast<float>(dstX);
        const float y0 = static_cast<float>(dstY);
        const float x1 = static_cast<float>(dstX + w);
        const float y1 = static_cast<float>(dstY + h);
        const float u1 = static_cast<float>(w);
        const float v1 = static_cast<float>(h);
        auto mkV = [](float x, float y, float u, float v) -> gs_gpu::GpuVertex
        {
            gs_gpu::GpuVertex gv{};
            gv.x = x; gv.y = y; gv.z = 0.0f;
            gv.s = u; gv.t = v; gv.q = 1.0f;
            gv.r = 0x80u; gv.g = 0x80u; gv.b = 0x80u; gv.a = 0x80u; gv.fog = 0xFFu;
            return gv;
        };
        gpuFrame.vertices.push_back(mkV(x0, y0, 0.0f, 0.0f));
        gpuFrame.vertices.push_back(mkV(x1, y0, u1, 0.0f));
        gpuFrame.vertices.push_back(mkV(x1, y1, u1, v1));
        gpuFrame.vertices.push_back(mkV(x0, y0, 0.0f, 0.0f));
        gpuFrame.vertices.push_back(mkV(x1, y1, u1, v1));
        gpuFrame.vertices.push_back(mkV(x0, y1, 0.0f, v1));
    }

    bool publishGpuFrameIfReady(bool perfDiag, bool clearOnReject = false)
    {
        const bool alreadyActive3D = gs_gpu::GpuFrameBridge::instance().isActive3D();
        const bool shouldPublish3D = alreadyActive3D
                                         ? (gpuFrame.hasScene3D && !gpuFrame.vertices.empty())
                                         : (gpuFrame.hasScene3D &&
                                            gpuFrame.sceneHeight >= 448u &&
                                            gpuFrame.vertices.size() >= 1500u);
        if (!shouldPublish3D)
        {
            if (clearOnReject)
                discardGpuFrame();
            return false;
        }
        if (alreadyActive3D && gpuFrame.sceneHeight < 512u)
            gpuFrame.sceneHeight = 512u;
        if (perfDiag && (++gpuDiagCounter % 120u) == 1u)
        {
            std::printf("[GT3-GPU-DIAG] dispFbp=%u calls=%zu verts=%zu tex=%zu hasHud=%d scene=%ux%u\n",
                        lastGpuPresentDispFbp,
                        gpuFrame.calls.size(),
                        gpuFrame.vertices.size(),
                        gpuFrame.textures.size(),
                        gpuFrame.hasHud ? 1 : 0,
                        gpuFrame.sceneWidth,
                        gpuFrame.sceneHeight);
        }
        gs_gpu::GpuFrameBridge::instance().publishFrame(std::move(gpuFrame));
        discardGpuFrame();
        return true;
    }

    uint8_t *vram = nullptr;
    GSMem::TexturePageCache *primaryTexCache = nullptr;
    uint64_t lastClutGen = ~0ull;
    uint32_t lastClutKey = 0u;
    std::vector<std::array<uint32_t, 256>> cluts;
    std::vector<DeferredStateEntry> states;
    std::vector<DeferredPrimItem> prims;
    FlatTexCache flatTexCache;
    uint64_t batchPinTick = 1u;
    std::array<std::vector<uint32_t>, kMaxBands> bandPrims{};
    std::array<uint32_t, kMaxBands> activeBands{};
    uint32_t activeBandCount = 0u;
    std::atomic<uint32_t> nextBandCursor{0u};

    DeferredBatchState()
    {
        visibleTexPageGen.fill(1u);
        const uint32_t hw = std::thread::hardware_concurrency();
        if (std::getenv("GT3_GS_SINGLE_THREAD") != nullptr || hw <= 1u)
        {
            numTotalThreads = 1u;
        }
        else
        {
            numTotalThreads = std::clamp<uint32_t>((hw >= 8u) ? (hw / 2u) : hw, 2u, 6u);
        }
        if (const char *gsThreadsEnv = std::getenv("GT3_GS_THREADS"))
        {
            char *endp = nullptr;
            const long parsed = std::strtol(gsThreadsEnv, &endp, 10);
            if (endp != gsThreadsEnv && parsed >= 1 && parsed <= 8)
                numTotalThreads = static_cast<uint32_t>(parsed);
        }
        texCaches.resize(numTotalThreads);
        cacheGens.assign(numTotalThreads, 0u);
    }

    void markDirtyPage(uint32_t page) noexcept
    {
        const uint32_t p = page & 511u;
        dirtyPagesPendingTexFlush[p >> 6u] |= (1ull << (p & 63u));
        hasDirtyPagesPendingTexFlush = true;
    }

    void markDirtyPageRange(uint32_t startPage, uint32_t pageCount) noexcept
    {
        if (pageCount == 0u)
            return;
        if (pageCount >= 512u)
        {
            dirtyPagesPendingTexFlush.fill(~0ull);
            hasDirtyPagesPendingTexFlush = true;
            return;
        }
        for (uint32_t i = 0u; i < pageCount; ++i)
        {
            const uint32_t p = (startPage + i) & 511u;
            dirtyPagesPendingTexFlush[p >> 6u] |= (1ull << (p & 63u));
        }
        hasDirtyPagesPendingTexFlush = true;
    }

    bool consumeDirtyTexPages(GSMem::TexturePageCache &primaryCache,
                              uint64_t &vramWriteGen,
                              uint64_t &flatGlobalGen) noexcept
    {
        if (!hasDirtyPagesPendingTexFlush)
            return false;
        for (uint32_t w = 0u; w < 8u; ++w)
        {
            uint64_t bits = dirtyPagesPendingTexFlush[w];
            dirtyPagesPendingTexFlush[w] = 0ull;
            while (bits != 0ull)
            {
#if defined(__GNUC__) || defined(__clang__)
                const uint32_t bit = static_cast<uint32_t>(__builtin_ctzll(bits));
                bits &= bits - 1ull;
#else
                uint32_t bit = 0u;
                while (((bits >> bit) & 1ull) == 0ull)
                    ++bit;
                bits &= ~(1ull << bit);
#endif
                ++visibleTexPageGen[(w << 6u) | bit];
            }
        }
        hasDirtyPagesPendingTexFlush = false;
        lastSampledTexPages.fill(0ull);
        primaryCache.Invalidate();
        ++vramWriteGen;
        ++flatGlobalGen;
        return true;
    }

    bool consumeNonResidentDirtyPages(const std::array<uint64_t, 8> &residentPages,
                                      GSMem::TexturePageCache &primaryCache,
                                      uint64_t &vramWriteGen,
                                      uint64_t &flatGlobalGen) noexcept
    {
        if (!hasDirtyPagesPendingTexFlush)
            return false;
        bool evictedAny = false;
        bool remainingAny = false;
        for (uint32_t w = 0u; w < 8u; ++w)
        {
            const uint64_t dirty = dirtyPagesPendingTexFlush[w];
            if (dirty == 0ull)
                continue;
            uint64_t evict = dirty & ~residentPages[w];
            const uint64_t keep = dirty & residentPages[w];
            dirtyPagesPendingTexFlush[w] = keep;
            if (keep != 0ull)
                remainingAny = true;
            if (evict != 0ull)
            {
                evictedAny = true;
                while (evict != 0ull)
                {
#if defined(__GNUC__) || defined(__clang__)
                    const uint32_t bit = static_cast<uint32_t>(__builtin_ctzll(evict));
                    evict &= evict - 1ull;
#else
                    uint32_t bit = 0u;
                    while (((evict >> bit) & 1ull) == 0ull)
                        ++bit;
                    evict &= ~(1ull << bit);
#endif
                    ++visibleTexPageGen[(w << 6u) | bit];
                }
            }
        }
        hasDirtyPagesPendingTexFlush = remainingAny;
        if (evictedAny)
        {
            primaryCache.Invalidate();
            ++vramWriteGen;
            ++flatGlobalGen;
        }
        return evictedAny;
    }

    ~DeferredBatchState()
    {
        if (workersStarted)
        {
            {
                std::lock_guard<std::mutex> lock(workMutex);
                stop = true;
                ++jobSeq;
            }
            cvWork.notify_all();
            for (auto &t : workers)
            {
                if (t.joinable())
                    t.join();
            }
        }
    }

    GSMem::TexturePageCache *ensureThreadCache(uint32_t threadIdx)
    {
        if (threadIdx == 0u && primaryTexCache != nullptr)
            return primaryTexCache;
        auto &ptr = texCaches[threadIdx];
        if (!ptr)
        {
            ptr = std::make_unique<GSMem::TexturePageCache>();
            cacheGens[threadIdx] = ~0ull;
        }
        if (cacheGens[threadIdx] != batchTexGen)
        {
            ptr->Invalidate();
            cacheGens[threadIdx] = batchTexGen;
        }
        return ptr.get();
    }

    void runBandRange(uint32_t threadIdx, uint32_t bandIdx)
    {
        GSMem::TexturePageCache *cache = ensureThreadCache(threadIdx);
        const int bandY0 = static_cast<int>(bandIdx << bandShift);
        const int bandY1 = bandY0 + static_cast<int>(1u << bandShift) - 1;
        const auto &indices = bandPrims[bandIdx];

        uint32_t lastSamplerState = UINT32_MAX;
        FastTexSampler sampler{};

        for (const uint32_t primIndex : indices)
        {
            const DeferredPrimItem &item = prims[primIndex];
            const DeferredStateEntry &st = states[item.stateIdx];
            if (st.state.prim.tme && item.stateIdx != lastSamplerState)
            {
                lastSamplerState = item.stateIdx;
                const uint32_t *clutPtr = (st.clutIndex >= 0) ? cluts[static_cast<size_t>(st.clutIndex)].data() : nullptr;
                sampler = makeFastTexSampler(st.state, vram, cache, clutPtr, st.flatTexPtr, st.flatWShift);
            }
            if (item.isSprite)
                executeSpriteBandDirect(item.spr, st.state, st.tgt, sampler, bandY0, bandY1);
            else
                executeTriBandDirect(item.tri, st.state, st.tgt, sampler, bandY0, bandY1);
        }
    }

    void runTexBuildSlice(uint32_t sliceIdx)
    {
        const TexBuildSlice &slice = texBuildSlices[sliceIdx];
        TexBuildTask &t = texBuildTasks[slice.taskIdx];
        const uint32_t texW = static_cast<uint32_t>(t.desc.texW);
        extractTexRect(t.desc.vram, nullptr, t.state->context.tex0, t.state->texa, t.clut,
                       0u, slice.y0, texW - 1u, slice.y1,
                       t.pixels.data() + static_cast<size_t>(slice.y0) * texW, texW);
    }

    void runWorkerJobs(uint32_t threadIdx, WorkerJobKind kind)
    {
        if (kind == WorkerJobKind::Bands)
        {
            while (true)
            {
                const uint32_t slot = nextBandCursor.fetch_add(1u, std::memory_order_relaxed);
                if (slot >= activeBandCount)
                    break;
                runBandRange(threadIdx, activeBands[slot]);
            }
        }
        else
        {
            const uint32_t sliceCount = static_cast<uint32_t>(texBuildSlices.size());
            while (true)
            {
                const uint32_t slot = nextTexTaskCursor.fetch_add(1u, std::memory_order_relaxed);
                if (slot >= sliceCount)
                    break;
                runTexBuildSlice(slot);
            }
        }
    }

    void workerLoop(uint32_t threadIdx)
    {
        uint64_t seenSeq = 0u;
        while (true)
        {
            WorkerJobKind kind = WorkerJobKind::Bands;
            {
                std::unique_lock<std::mutex> lock(workMutex);
                cvWork.wait(lock, [&]() { return stop || jobSeq != seenSeq; });
                if (stop)
                    return;
                seenSeq = jobSeq;
                kind = jobKind;
            }

            runWorkerJobs(threadIdx, kind);

            {
                std::lock_guard<std::mutex> lock(workMutex);
                if (activeWorkers > 0u)
                    --activeWorkers;
                if (activeWorkers == 0u)
                    cvDone.notify_one();
            }
        }
    }

    void dispatchWorkerJobs(WorkerJobKind kind)
    {
        ensureWorkersStarted();
        if (kind == WorkerJobKind::Bands)
            nextBandCursor.store(0u, std::memory_order_relaxed);
        else
            nextTexTaskCursor.store(0u, std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> lock(workMutex);
            jobKind = kind;
            activeWorkers = static_cast<uint32_t>(workers.size());
            ++jobSeq;
        }
        cvWork.notify_all();
        runWorkerJobs(0u, kind);
        std::unique_lock<std::mutex> lock(workMutex);
        cvDone.wait(lock, [&]() { return activeWorkers == 0u; });
    }

    void ensureWorkersStarted()
    {
        if (workersStarted || numTotalThreads <= 1u)
            return;
        const uint32_t numSpawn = numTotalThreads - 1u;
        workers.reserve(numSpawn);
        for (uint32_t wi = 0u; wi < numSpawn; ++wi)
            workers.emplace_back(&DeferredBatchState::workerLoop, this, wi + 1u);
        workersStarted = true;
    }

    bool overlapsUploadPages(uint32_t upStart, uint32_t upCount) const noexcept
    {
        if (!activeTargetValid || prims.empty())
            return false;
        if (csm2Used)
            return true;
        if (upCount == 0u)
            return false;
        uint32_t fbStart = 0u, fbEnd = 0u;
        const int maxY = std::max(0, std::max(targetMaxY, maxScissorY));
        computeFbPageRange(targetFbp, targetFbw, targetFpsm, 0, maxY, fbStart, fbEnd);
        uint32_t zStart = 0u, zEnd = 0u;
        if (targetHasZ)
            computeFbPageRange(targetZbp, targetFbw, targetZpsm, 0, maxY, zStart, zEnd);
        const uint32_t span = std::min<uint32_t>(512u, upCount);
        for (uint32_t i = 0u; i < span; ++i)
        {
            const uint32_t p = (upStart + i) & 511u;
            if ((usedTexPages[p >> 6u] & (1ull << (p & 63u))) != 0ull)
                return true;
            if (pageInWrappedRange(p, fbStart, fbEnd))
                return true;
            if (targetHasZ && pageInWrappedRange(p, zStart, zEnd))
                return true;
        }
        return false;
    }

    void clearPending()
    {
        for (uint32_t i = 0u; i < activeBandCount; ++i)
            bandPrims[activeBands[i]].clear();
        activeBandCount = 0u;
        prims.clear();
        states.clear();
        cluts.clear();
        usedTexPages.fill(0ull);
        csm2Used = false;
        activeTargetValid = false;
        targetHasZ = false;
        targetHasFbWrite = false;
        targetHasZWrite = false;
        totalScanlineWork = 0u;
        totalAreaWork = 0u;
        maxScissorY = 0;
        targetMinY = 0;
        targetMaxY = 0;
        fbWriteMinY = 0;
        fbWriteMaxY = 0;
        zWriteMinY = 0;
        zWriteMaxY = 0;
        lastClutGen = ~0ull;
    }
};

GSCpuBackend::GSCpuBackend()
    : m_deferred(std::make_unique<DeferredBatchState>())
{
    using namespace GSMem;
    static std::once_flag lookupTablesOnce;
    std::call_once(lookupTablesOnce, []()
                   { InitLookupTables(); });
    for (size_t i = 0; i < kPsmHandlerCount; ++i)
    {
        switch (i)
        {
        case GS_PSM_CT32:
            m_readVramFuncs[i] = ReadCT32;
            m_writeVramFuncs[i] = WriteCT32;
            break;
        case GS_PSM_CT24:
            m_readVramFuncs[i] = ReadCT24;
            m_writeVramFuncs[i] = WriteCT24;
            break;
        case GS_PSM_CT16:
            m_readVramFuncs[i] = ReadCT16;
            m_writeVramFuncs[i] = WriteCT16;
            break;
        case GS_PSM_CT16S:
            m_readVramFuncs[i] = ReadCT16S;
            m_writeVramFuncs[i] = WriteCT16S;
            break;
        case GS_PSM_T8:
            m_readVramFuncs[i] = ReadP8;
            m_writeVramFuncs[i] = WriteP8;
            break;
        case GS_PSM_T8H:
            m_readVramFuncs[i] = ReadP8H;
            m_writeVramFuncs[i] = WriteP8H;
            break;
        case GS_PSM_T4:
            m_readVramFuncs[i] = ReadP4;
            m_writeVramFuncs[i] = WriteP4;
            break;
        case GS_PSM_T4HH:
            m_readVramFuncs[i] = ReadP4HH;
            m_writeVramFuncs[i] = WriteP4HH;
            break;
        case GS_PSM_T4HL:
            m_readVramFuncs[i] = ReadP4HL;
            m_writeVramFuncs[i] = WriteP4HL;
            break;
        case GS_PSM_Z32:
            m_readVramFuncs[i] = ReadZ32;
            m_writeVramFuncs[i] = WriteZ32;
            break;
        case GS_PSM_Z24:
            m_readVramFuncs[i] = ReadZ24;
            m_writeVramFuncs[i] = WriteZ24;
            break;
        case GS_PSM_Z16:
            m_readVramFuncs[i] = ReadZ16;
            m_writeVramFuncs[i] = WriteZ16;
            break;
        case GS_PSM_Z16S:
            m_readVramFuncs[i] = ReadZ16S;
            m_writeVramFuncs[i] = WriteZ16S;
            break;
        default:
            m_readVramFuncs[i] = ReadNull;
            m_writeVramFuncs[i] = WriteNull;
            break;
        }
    }
    Reset();
}

GSCpuBackend::~GSCpuBackend() = default;

void GSCpuBackend::Initialize(uint8_t *vram, uint32_t vramSize)
{
    if (vram && vramSize < GSMem::MEMORY_SIZE)
        throw std::invalid_argument("GS CPU backend requires at least 4 MiB of VRAM");

    std::lock_guard<std::mutex> lock(m_mutex);
    m_vram = vram;
    m_vramSize = vramSize;
    ResetUnlocked();
}

void GSCpuBackend::Reset()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    ResetUnlocked();
}

void GSCpuBackend::ResetUnlocked()
{
    m_clut.fill(0u);
    m_clutCbp.fill(0u);
    m_clutLastLoadCbp.fill(0xFFFFFFFFu);
    m_clutLastLoadPsm.fill(0xFFu);
    m_clutLastLoadHash.fill(0u);
    m_clutLastLoadGeneration.fill(0u);
    m_clutLoadGeneration = 0u;
    m_cachedClutGeneration = ~0ull;
    m_cachedClutStateKey = 0u;
    m_l2lSnapshot.clear();
    m_lastSceneFbp = 0u;
    m_hasSceneFrame = false;
    m_channelShuffleSourceSnapshot.clear();
    m_channelShuffleSourceFbp = 0u;
    m_channelShuffleSourceDirty = true;
    m_nonShuffleDisplayDraws = 0u;
    m_nonShuffleResolvePasses = 0u;
    m_texturePageCache.Invalidate();
    ++m_flatGlobalGen;
    resetRaceBackendState(this);
    m_transfer = {};
    m_transfer.direction = 3u;
    m_transferState = {};
    m_transferState.direction = 3u;
    m_diagTransferSequence = 0u;
    m_diagTransferPayloadHash = 1469598103934665603ull;
    m_diagTransferPayloadBytes = 0u;
    m_diagTargetUploadLogCount = 0u;
    m_diagTargetUpload = false;
    m_localToHostBuffer.clear();
    m_localToHostReadPos = 0u;
    if (m_deferred)
    {
        m_deferred->clearPending();
        ++m_deferred->cacheEpochGen;
        m_deferred->dirtyPagesPendingTexFlush.fill(0ull);
        m_deferred->hasDirtyPagesPendingTexFlush = false;
        m_deferred->texFlushSawDeferred = false;
    }
    m_packetDepth = 0u;
    ++m_vramWriteGen;
    noteBackendVramMutated(this);
}

void GSCpuBackend::BeginPacket()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    ++m_packetDepth;
}

void GSCpuBackend::EndPacket()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_packetDepth > 0u)
        --m_packetDepth;
}

namespace
{
    thread_local uint64_t t_gsPerfFlushNsInSubmit = 0u;
}

void GSCpuBackend::FlushDeferredUnlocked() const
{
    if (!m_deferred || m_deferred->prims.empty() || !m_vram)
        return;

    auto &d = *m_deferred;
    const auto &cfg = gsEnv();
    const auto perfStart = cfg.perfDiag ? std::chrono::steady_clock::now()
                                        : std::chrono::steady_clock::time_point{};

    d.vram = m_vram;
    d.primaryTexCache = &m_texturePageCache;
    const uint64_t pinTick = ++d.batchPinTick;
    const auto flatStart = cfg.perfDiag ? std::chrono::steady_clock::now()
                                        : std::chrono::steady_clock::time_point{};
    const bool preCheckGpuEnabled = gs_gpu::GpuFrameBridge::instance().isEnabled();
    const bool preCheckGpuActive3D = preCheckGpuEnabled && gs_gpu::GpuFrameBridge::instance().isActive3D();
    const bool preCheckIs3D = preCheckGpuEnabled &&
                              (d.targetFbp == 241u && d.targetFbw == 10u &&
                               (d.targetFpsm == GS_PSM_CT32 || d.targetFpsm == GS_PSM_CT24));
    const bool preCheckIsHud = preCheckGpuEnabled &&
                               ((d.targetFbp == 0u || d.targetFbp == 160u) &&
                                d.targetFbw == 10u && d.gpuFrame.hasScene3D);
    const bool preCheckIsScratch3D = preCheckGpuActive3D && d.gpuFrame.hasScene3D &&
                                     (d.targetFbp == 80u || d.targetFbp == 499u) && d.targetFbw == 10u &&
                                     (d.targetFpsm == GS_PSM_CT32 || d.targetFpsm == GS_PSM_CT24 ||
                                      d.targetFpsm == GS_PSM_CT16 || d.targetFpsm == GS_PSM_CT16S);
    const bool willSkipCpuRasterForGpu = preCheckGpuActive3D &&
                                         (preCheckIs3D || preCheckIsHud || preCheckIsScratch3D);
    if (!cfg.eagerCacheInvalidate && !preCheckIsScratch3D)
    {
        if (cfg.perfDiag)
            t_gsPerf.flatStates += static_cast<uint64_t>(d.states.size());
        struct CachedClutHashes
        {
            uint64_t h16 = 0u;
            uint64_t h256 = 0u;
            bool valid16 = false;
            bool valid256 = false;
        };
        thread_local std::vector<CachedClutHashes> t_batchClutHashes;
        t_batchClutHashes.assign(d.cluts.size(), CachedClutHashes{});
        d.activeTexBuildCount = 0u;
        d.missTaskForState.assign(d.states.size(), -1);
        d.missTaskIsLeader.assign(d.states.size(), 0u);
        d.texTaskBuckets.fill(-1);
        size_t totalTexBuildPixels = 0u;

        struct BatchTexMemoEntry
        {
            uint32_t tbp0 = 0xFFFFFFFFu;
            uint32_t tbw = 0u;
            uint8_t psm = 0xFFu;
            uint8_t wShift = 0u;
            int16_t texW = 0;
            int16_t texH = 0;
            int32_t clutIndex = -2;
            uint32_t texaKey = 0u;
            const uint32_t *flatTexPtr = nullptr;
            uint64_t gpuTexKey = 0u;
            int32_t missTaskIdx = -1;
        };
        std::array<BatchTexMemoEntry, 64> batchTexMemo{};

        for (size_t si = 0u; si < d.states.size(); ++si)
        {
            auto &st = d.states[si];
            if (!st.state.prim.tme)
                continue;

            const auto &stTex = st.state.context.tex0;
            if (willSkipCpuRasterForGpu)
            {
                const uint32_t tbpPage = stTex.tbp0 >> 5u;
                const bool isFbShuffleOrColor =
                    (stTex.psm == GS_PSM_CT32 || stTex.psm == GS_PSM_CT24 ||
                     stTex.psm == GS_PSM_T8H || stTex.psm == GS_PSM_T4HL || stTex.psm == GS_PSM_T4HH);
                if (isFbShuffleOrColor &&
                    ((tbpPage >= 241u && tbpPage < 401u && stTex.tbw >= 8u) ||
                     (preCheckIsHud && ((tbpPage < 240u && stTex.tbw >= 8u) || tbpPage == 499u))))
                {
                    continue;
                }
            }
            const int stTexW = st.state.textureWidth;
            const int stTexH = st.state.textureHeight;
            const uint32_t stTexaKey =
                (stTex.psm == GS_PSM_CT24 || stTex.psm == GS_PSM_CT16 || stTex.psm == GS_PSM_CT16S)
                    ? (static_cast<uint32_t>(st.state.texa.ta0) |
                       (static_cast<uint32_t>(st.state.texa.ta1) << 8u) |
                       (st.state.texa.aem ? 0x10000u : 0u))
                    : 0u;
            const uint32_t memoSlot =
                ((stTex.tbp0 * 2654435761u) ^ static_cast<uint32_t>(st.clutIndex + 1) ^ (static_cast<uint32_t>(stTex.psm) << 4u)) & 63u;
            BatchTexMemoEntry &memo = batchTexMemo[memoSlot];
            if (memo.tbp0 == stTex.tbp0 &&
                memo.tbw == stTex.tbw &&
                memo.psm == stTex.psm &&
                memo.texW == static_cast<int16_t>(stTexW) &&
                memo.texH == static_cast<int16_t>(stTexH) &&
                memo.clutIndex == st.clutIndex &&
                memo.texaKey == stTexaKey)
            {
                if (cfg.perfDiag)
                    ++t_gsPerf.flatCalls;
                if (memo.flatTexPtr)
                {
                    st.flatTexPtr = memo.flatTexPtr;
                    st.flatWShift = memo.wShift;
                    st.gpuTexKey = memo.gpuTexKey;
                    if (cfg.perfDiag)
                        ++t_gsPerf.flatHits;
                }
                else if (memo.missTaskIdx >= 0)
                {
                    d.missTaskForState[si] = memo.missTaskIdx;
                }
                continue;
            }

            const uint32_t *clutPtr = nullptr;
            const uint64_t *clutHashPtr = nullptr;
            if (st.clutIndex >= 0)
            {
                const size_t ci = static_cast<size_t>(st.clutIndex);
                clutPtr = d.cluts[ci].data();
                const uint32_t clutCount = FlatTexCache::clutCountForPsm(stTex.psm);
                if (clutCount == 16u)
                {
                    if (!t_batchClutHashes[ci].valid16)
                    {
                        t_batchClutHashes[ci].h16 = hashClutEntries(clutPtr, 16u);
                        t_batchClutHashes[ci].valid16 = true;
                    }
                    clutHashPtr = &t_batchClutHashes[ci].h16;
                }
                else if (clutCount == 256u)
                {
                    if (!t_batchClutHashes[ci].valid256)
                    {
                        t_batchClutHashes[ci].h256 = hashClutEntries(clutPtr, 256u);
                        t_batchClutHashes[ci].valid256 = true;
                    }
                    clutHashPtr = &t_batchClutHashes[ci].h256;
                }
            }

            if (cfg.perfDiag)
                ++t_gsPerf.flatCalls;

            FlatTexBuildDesc desc{};
            bool canBuild = false;
            uint8_t missReason = 0u;
            st.flatTexPtr = d.flatTexCache.lookupOrDescribeMiss(
                m_vram, st.state, clutPtr, d.visibleTexPageGen, d.cacheEpochGen, pinTick,
                st.flatWShift, desc, canBuild, clutHashPtr, cfg.perfDiag ? &missReason : nullptr, &st.gpuTexKey);
            if (st.flatTexPtr)
            {
                memo.tbp0 = stTex.tbp0;
                memo.tbw = stTex.tbw;
                memo.psm = stTex.psm;
                memo.wShift = st.flatWShift;
                memo.texW = static_cast<int16_t>(stTexW);
                memo.texH = static_cast<int16_t>(stTexH);
                memo.clutIndex = st.clutIndex;
                memo.texaKey = stTexaKey;
                memo.flatTexPtr = st.flatTexPtr;
                memo.gpuTexKey = st.gpuTexKey;
                memo.missTaskIdx = -1;
                if (cfg.perfDiag)
                    ++t_gsPerf.flatHits;
                continue;
            }
            if (!canBuild)
                continue;
            if (cfg.perfDiag)
            {
                const uint64_t mKey = (static_cast<uint64_t>(desc.tbp0 & 0x3FFFu)) |
                                      (static_cast<uint64_t>(desc.psm & 0x3Fu) << 14u) |
                                      (static_cast<uint64_t>(desc.texW & 0xFFFu) << 20u) |
                                      (static_cast<uint64_t>(desc.texH & 0xFFFu) << 32u);
                GsPerfFlatMissBucket *mb = nullptr;
                for (uint32_t mi = 0u; mi < t_gsPerf.flatMissBucketCount; ++mi)
                {
                    if (t_gsPerf.flatMissBuckets[mi].key == mKey)
                    {
                        mb = &t_gsPerf.flatMissBuckets[mi];
                        break;
                    }
                }
                if (!mb && t_gsPerf.flatMissBucketCount < t_gsPerf.flatMissBuckets.size())
                {
                    mb = &t_gsPerf.flatMissBuckets[t_gsPerf.flatMissBucketCount++];
                    mb->key = mKey;
                    mb->tbp0 = desc.tbp0;
                    mb->psm = desc.psm;
                    mb->texW = static_cast<uint16_t>(desc.texW);
                    mb->texH = static_cast<uint16_t>(desc.texH);
                }
                if (mb)
                {
                    ++mb->count;
                    if (missReason == 1u) ++mb->pageGenMiss;
                    else if (missReason == 2u) ++mb->clutMiss;
                    else ++mb->coldOrEvict;
                }
            }

            const uint32_t bucket = static_cast<uint32_t>(desc.keyHash) & 511u;
            int32_t foundTask = -1;
            for (int32_t cur = d.texTaskBuckets[bucket]; cur >= 0;)
            {
                const auto &cand = d.texBuildTasks[static_cast<size_t>(cur)];
                if (cand.desc.keyHash == desc.keyHash &&
                    cand.desc.pageGenSum == desc.pageGenSum &&
                    cand.desc.vramHash == desc.vramHash &&
                    cand.desc.clutHash == desc.clutHash &&
                    cand.desc.tbp0 == desc.tbp0 &&
                    cand.desc.tbw == desc.tbw &&
                    cand.desc.texaKey == desc.texaKey &&
                    cand.desc.texW == desc.texW &&
                    cand.desc.texH == desc.texH &&
                    cand.desc.psm == desc.psm &&
                    cand.desc.vram == desc.vram)
                {
                    foundTask = cur;
                    break;
                }
                cur = cand.nextInBucket;
            }

            int32_t assignedTaskIdx = -1;
            if (foundTask >= 0)
            {
                d.missTaskForState[si] = foundTask;
                assignedTaskIdx = foundTask;
            }
            else
            {
                const int32_t newTaskIdx = static_cast<int32_t>(d.activeTexBuildCount++);
                if (d.texBuildTasks.size() <= static_cast<size_t>(newTaskIdx))
                    d.texBuildTasks.resize(static_cast<size_t>(newTaskIdx) + 1u);
                auto &task = d.texBuildTasks[static_cast<size_t>(newTaskIdx)];
                task.desc = desc;
                task.state = &st.state;
                task.clut = clutPtr;
                task.nextInBucket = d.texTaskBuckets[bucket];
                d.texTaskBuckets[bucket] = newTaskIdx;
                d.missTaskForState[si] = newTaskIdx;
                d.missTaskIsLeader[si] = 1u;
                totalTexBuildPixels += static_cast<size_t>(desc.texW) * static_cast<size_t>(desc.texH);
                assignedTaskIdx = newTaskIdx;
            }
            memo.tbp0 = stTex.tbp0;
            memo.tbw = stTex.tbw;
            memo.psm = stTex.psm;
            memo.wShift = 0u;
            memo.texW = static_cast<int16_t>(stTexW);
            memo.texH = static_cast<int16_t>(stTexH);
            memo.clutIndex = st.clutIndex;
            memo.texaKey = stTexaKey;
            memo.flatTexPtr = nullptr;
            memo.missTaskIdx = assignedTaskIdx;
        }

        if (d.activeTexBuildCount > 0u)
        {
            const uint32_t texTaskCount = d.activeTexBuildCount;
            d.texBuildSlices.clear();
            for (uint32_t ti = 0u; ti < texTaskCount; ++ti)
            {
                auto &t = d.texBuildTasks[ti];
                const uint32_t texW = static_cast<uint32_t>(std::max(1, t.desc.texW));
                const uint32_t texH = static_cast<uint32_t>(std::max(1, t.desc.texH));
                t.pixels.resize(static_cast<size_t>(texW) * texH);
                if (static_cast<size_t>(texW) * texH >= 32768u && texH >= 64u)
                {
                    for (uint32_t y0 = 0u; y0 < texH; y0 += 64u)
                    {
                        const uint32_t y1 = std::min<uint32_t>(texH - 1u, y0 + 63u);
                        d.texBuildSlices.push_back({ti, y0, y1});
                    }
                }
                else
                {
                    d.texBuildSlices.push_back({ti, 0u, texH - 1u});
                }
            }
            const uint32_t sliceCount = static_cast<uint32_t>(d.texBuildSlices.size());
            const bool useParallelTex =
                (d.numTotalThreads > 1u) &&
                (sliceCount >= 4u) &&
                (totalTexBuildPixels >= 65536u);
            if (useParallelTex)
            {
                d.dispatchWorkerJobs(DeferredBatchState::WorkerJobKind::TexBuilds);
            }
            else
            {
                for (uint32_t si = 0u; si < sliceCount; ++si)
                    d.runTexBuildSlice(si);
            }

            thread_local std::vector<const uint32_t *> t_builtFlatPtrs;
            thread_local std::vector<uint64_t> t_builtGpuKeys;
            t_builtFlatPtrs.resize(texTaskCount);
            t_builtGpuKeys.resize(texTaskCount);
            for (size_t ti = 0u; ti < texTaskCount; ++ti)
                t_builtFlatPtrs[ti] = d.flatTexCache.commitBuilt(
                    d.texBuildTasks[ti].desc, pinTick, d.texBuildTasks[ti].pixels, &t_builtGpuKeys[ti]);

            for (size_t si = 0u; si < d.states.size(); ++si)
            {
                const int32_t taskIdx = d.missTaskForState[si];
                if (taskIdx < 0)
                    continue;
                const uint32_t *ptr = t_builtFlatPtrs[static_cast<size_t>(taskIdx)];
                auto &st = d.states[si];
                st.flatTexPtr = ptr;
                if (ptr)
                {
                    st.flatWShift = d.texBuildTasks[static_cast<size_t>(taskIdx)].desc.wShift;
                    st.gpuTexKey = t_builtGpuKeys[static_cast<size_t>(taskIdx)];
                    if (cfg.perfDiag)
                    {
                        if (d.missTaskIsLeader[si] != 0u)
                            ++t_gsPerf.flatBuilds;
                        else
                            ++t_gsPerf.flatHits;
                    }
                }
            }
            for (uint32_t ti = 0u; ti < texTaskCount; ++ti)
            {
                auto &t = d.texBuildTasks[ti];
                t.state = nullptr;
                t.clut = nullptr;
                if (t.pixels.capacity() > 1048576u)
                    std::vector<uint32_t>().swap(t.pixels);
            }
            d.texBuildSlices.clear();
            d.activeTexBuildCount = 0u;
        }
    }
    const auto afterFlat = cfg.perfDiag ? std::chrono::steady_clock::now()
                                        : std::chrono::steady_clock::time_point{};
    d.batchTexGen = m_vramWriteGen;
    bool skipCpuRasterForGpu = false;
    if (gs_gpu::GpuFrameBridge::instance().isEnabled())
    {
        const uint64_t curTexEpoch = gs_gpu::GpuFrameBridge::instance().texCacheEpoch();
        if (curTexEpoch != d.lastGpuTexCacheEpoch)
        {
            d.lastGpuTexCacheEpoch = curTexEpoch;
            d.gpuUploadedKeys.clear();
            d.gpuDynamicTexGen.clear();
        }
        const bool gpuAlreadyActive3D = gs_gpu::GpuFrameBridge::instance().isActive3D();
        const bool gpuAlreadyActiveMenu = gs_gpu::GpuFrameBridge::instance().isActiveMenu();
        const bool isGpu3DScene = (d.targetFbp == 241u && d.targetFbw == 10u &&
                                   (d.targetFpsm == GS_PSM_CT32 || d.targetFpsm == GS_PSM_CT24));
        if (isGpu3DScene && d.gpuFrame.isMenuScene)
        {
            d.discardGpuFrame();
        }
        if (isGpu3DScene && d.gpuFrame.hasScene3D && (d.gpuFrame.hasHud || d.gpuFrameSawResolveOrFlip))
        {
            // Starting the next frame's 3D pass on FBP 241 after the previous frame's
            // resolve/HUD pass on FBP 0/160 proves the previous frame (3D + 100% of HUD,
            // Minimap, and Pause Menu) is completely finished. Publish it now!
            d.publishGpuFrameIfReady(cfg.perfDiag, true);
        }
        const bool isGpuHudLayer = ((d.targetFbp == 0u || d.targetFbp == 160u) && d.targetFbw == 10u && d.gpuFrame.hasScene3D);
        static const bool allowGpuMenusEnv = []()
        {
            const char *env = std::getenv("GT3_GPU_MENUS");
            return !env || std::strcmp(env, "0") != 0;
        }();
        // Capture all GT3 menu double-buffers (FBP=0, 70, 80, 100, 140, 160 -> <200u) while keeping
        // CPU VRAM rasterization active in parallel so FlatTexCache & LOCAL->LOCAL blits never miss data!
        const bool isGpuMenuLayer = (allowGpuMenusEnv && gs_gpu::GpuFrameBridge::instance().isMenuGpuEnabled() &&
                                     !gpuAlreadyActive3D && !d.gpuFrame.hasScene3D &&
                                     d.targetFbp < 200u && d.targetFbw == 10u &&
                                     (d.targetFpsm == GS_PSM_CT32 || d.targetFpsm == GS_PSM_CT24));

        if (isGpu3DScene || isGpuHudLayer || isGpuMenuLayer)
        {
            if (isGpu3DScene)
            {
                d.gpuFrame.hasScene3D = true;
                d.gpuFrame.sceneWidth = 640u;
                if (d.maxScissorY >= 440 || gpuAlreadyActive3D)
                    d.gpuFrame.sceneHeight = 512u;
                d.gpuFlipsWithoutScene3D = 0u;
                if (gpuAlreadyActive3D)
                    skipCpuRasterForGpu = true;
            }
            else if (isGpuHudLayer)
            {
                d.gpuFrame.displayFbp = d.targetFbp;
                if (gpuAlreadyActive3D)
                    skipCpuRasterForGpu = true;
            }
            else
            {
                if (d.gpuFrame.isMenuScene && d.menuTargetFbp != 0xFFFFFFFFu && d.targetFbp != d.menuTargetFbp)
                {
                    d.publishGpuMenuFrameIfReady(false);
                }
                d.gpuFrame.isMenuScene = true;
                d.gpuFrame.displayFbp = d.targetFbp;
                d.menuTargetFbp = d.targetFbp;
                gs_gpu::GpuFrameBridge::instance().resetNonMenuStreak();
                if (d.maxScissorY > d.menuMaxScissorY)
                    d.menuMaxScissorY = d.maxScissorY;
            }

            // Pre-reserve vertex capacity once per flush to avoid reallocations inside the hot loop.
            const size_t minNeededVerts = d.gpuFrame.vertices.size() + d.prims.size() * 3u + 64u;
            if (d.gpuFrame.vertices.capacity() < minNeededVerts)
                d.gpuFrame.vertices.reserve(std::max<size_t>(minNeededVerts, d.gpuFrame.vertices.capacity() * 2u));

            uint32_t lastGpuStateIdx = 0xFFFFFFFFu;
            float curOfx = 0.0f;
            float curOfy = 0.0f;
            bool curFst = false;
            bool curIip = false;
            bool curTme = false;
            for (const DeferredPrimItem &item : d.prims)
            {
                const DeferredStateEntry &st = d.states[item.stateIdx];
                const GSDrawState &gs = st.state;
                const auto &tex0 = gs.context.tex0;

                // Skip full-screen feedback/resolve/shuffle passes sampling fbp=241 (tbw>=8),
                // offscreen resolve/display buffers fbp=0/80/160 (<240, tbw>=8), or HUD
                // post-process scratch fbp=499 when sampled as a color/shuffle buffer.
                // NEVER skip uploaded paletted (PSM_T4 / PSM_T8) HUD, Minimap, or Pause Menu
                // textures in pages 496..511 (0x3e60, 0x3ee8) or pages 241..320 (TBP 7712..8500)!
                if (gs.prim.tme)
                {
                    const uint32_t tbpPage = tex0.tbp0 >> 5u;
                    const bool isFbShuffleOrColor =
                        (tex0.psm == GS_PSM_CT32 || tex0.psm == GS_PSM_CT24 ||
                         tex0.psm == GS_PSM_T8H || tex0.psm == GS_PSM_T4HL || tex0.psm == GS_PSM_T4HH);
                    if (isFbShuffleOrColor)
                    {
                        if (!isGpuMenuLayer && tbpPage >= 241u && tbpPage < 401u && tex0.tbw >= 8u)
                            continue;
                        if (isGpuHudLayer &&
                            ((tbpPage < 240u && tex0.tbw >= 8u) ||
                             tbpPage == 499u))
                            continue;
                        if (isGpuMenuLayer && tbpPage == d.targetFbp && tex0.tbw >= 8u)
                            continue;
                    }
                }
                if (isGpuHudLayer)
                    d.gpuFrame.hasHud = true;

                if (item.stateIdx != lastGpuStateIdx || d.gpuFrame.calls.empty() ||
                    d.gpuFrame.calls.back().isHudLayer != (isGpuHudLayer ? 1u : 0u))
                {
                    gs_gpu::GpuDrawCall dc{};
                    dc.firstVertex = static_cast<uint32_t>(d.gpuFrame.vertices.size());
                    dc.vertexCount = 0u;
                    dc.tme = gs.prim.tme ? 1u : 0u;
                    dc.tfx = tex0.tfx;
                    dc.tcc = tex0.tcc;
                    dc.linear = gs.linearFilter ? 1u : 0u;
                    dc.clampU = static_cast<uint8_t>(gs.context.clamp & 3u);
                    dc.clampV = static_cast<uint8_t>((gs.context.clamp >> 2u) & 3u);
                    dc.minu = static_cast<uint16_t>((gs.context.clamp >> 4u) & 0x3FFu);
                    dc.maxu = static_cast<uint16_t>((gs.context.clamp >> 14u) & 0x3FFu);
                    dc.minv = static_cast<uint16_t>((gs.context.clamp >> 24u) & 0x3FFu);
                    dc.maxv = static_cast<uint16_t>((gs.context.clamp >> 34u) & 0x3FFu);
                    dc.fst = gs.prim.fst ? 1u : 0u;
                    dc.abe = gs.prim.abe ? 1u : 0u;
                    dc.fge = gs.prim.fge ? 1u : 0u;
                    dc.ate = (gs.context.test & 1u) ? 1u : 0u;
                    dc.atst = static_cast<uint8_t>((gs.context.test >> 1u) & 7u);
                    dc.aref = static_cast<uint8_t>((gs.context.test >> 4u) & 0xFFu);
                    dc.afail = static_cast<uint8_t>((gs.context.test >> 12u) & 3u);
                    dc.ztst = st.tgt.ztestMethod;
                    dc.zwrite = st.tgt.zWriteEnabled ? 1u : 0u;
                    const uint32_t fbmsk = gs.context.frame.fbmsk;
                    uint8_t colMask = 0u;
                    if (!st.tgt.fbWriteMaskedOut)
                    {
                        if ((fbmsk & 0x000000FFu) != 0x000000FFu) colMask |= 1u;
                        if ((fbmsk & 0x0000FF00u) != 0x0000FF00u) colMask |= 2u;
                        if ((fbmsk & 0x00FF0000u) != 0x00FF0000u) colMask |= 4u;
                        if ((fbmsk & 0xFF000000u) != 0xFF000000u && gs.context.frame.psm != GS_PSM_CT24) colMask |= 8u;
                    }
                    dc.fbwrite = colMask;
                    dc.asel = st.tgt.asel;
                    dc.bsel = st.tgt.bsel;
                    dc.csel = st.tgt.csel;
                    dc.dsel = st.tgt.dsel;
                    dc.afix = st.tgt.alphaFix;
                    dc.fogR = gs.fogR;
                    dc.fogG = gs.fogG;
                    dc.fogB = gs.fogB;
                    dc.isHudLayer = isGpuHudLayer ? 1u : 0u;
                    dc.scax0 = static_cast<int16_t>(gs.context.scissor.x0);
                    dc.scay0 = static_cast<int16_t>(gs.context.scissor.y0);
                    dc.scax1 = static_cast<int16_t>(gs.context.scissor.x1);
                    dc.scay1 = static_cast<int16_t>(gs.context.scissor.y1);
                    dc.texW = std::max<uint16_t>(1u, gs.textureWidth);
                    dc.texH = std::max<uint16_t>(1u, gs.textureHeight);

                    if (gs.prim.tme && st.flatTexPtr != nullptr && gs.textureWidth > 0 && gs.textureHeight > 0)
                    {
                        // Content-addressed key from FlatTexCache (includes tbp0, tbw, psm, W, H,
                        // texaKey, clutHash, and vramHash/pixelSampleHash). Multiple HUD/Pause/Minimap
                        // sprites streamed to the same scratch tbp0 in the same frame never collide,
                        // and unchanged textures across frames hit the GPU cache with 0 re-uploads!
                        uint64_t tkey = st.gpuTexKey;
                        if (tkey == 0u)
                        {
                            tkey = 14695981039346656037ull;
                            auto mix = [&](uint64_t v) { tkey = (tkey ^ v) * 1099511628211ull; };
                            mix(tex0.tbp0);
                            mix(tex0.psm);
                            mix(static_cast<uint64_t>(gs.textureWidth));
                            mix(static_cast<uint64_t>(gs.textureHeight));
                            mix(reinterpret_cast<uintptr_t>(st.flatTexPtr));
                        }
                        dc.texKey = tkey;

                        auto it = d.gpuTexIndex.find(tkey);
                        if (it != d.gpuTexIndex.end())
                        {
                            dc.texSlot = it->second;
                        }
                        else
                        {
                            const int32_t slot = static_cast<int32_t>(d.gpuFrame.textures.size());
                            gs_gpu::GpuTexSnapshot refSnap{};
                            refSnap.key = tkey;
                            refSnap.width = static_cast<uint16_t>(gs.textureWidth);
                            refSnap.height = static_cast<uint16_t>(gs.textureHeight);
                            if (d.gpuUploadedKeys.insert(tkey).second)
                            {
                                gs_gpu::GpuTexSnapshot uploadSnap = refSnap;
                                const size_t count = static_cast<size_t>(uploadSnap.width) * uploadSnap.height;
                                uploadSnap.pixels.assign(st.flatTexPtr, st.flatTexPtr + count);
                                gs_gpu::GpuFrameBridge::instance().queueTextureUpload(std::move(uploadSnap));
                            }
                            d.gpuFrame.textures.push_back(std::move(refSnap));
                            d.gpuTexIndex[tkey] = slot;
                            dc.texSlot = slot;
                        }
                    }

                    d.gpuFrame.calls.push_back(dc);
                    lastGpuStateIdx = item.stateIdx;
                    curOfx = static_cast<float>(gs.context.xyoffset.ofx >> 4);
                    curOfy = static_cast<float>(gs.context.xyoffset.ofy >> 4);
                    curFst = (gs.prim.fst != 0u);
                    curIip = (gs.prim.iip != 0u);
                    curTme = (gs.prim.tme != 0u);
                }

                auto &curCall = d.gpuFrame.calls.back();

                if (!item.isSprite)
                {
                    const DeferredTriData &td = item.tri;
                    const GSVertex *const verts[3] = {&td.v0, &td.v1, &td.v2};
                    const size_t baseIdx = d.gpuFrame.vertices.size();
                    d.gpuFrame.vertices.resize(baseIdx + 3u);
                    gs_gpu::GpuVertex *dst = d.gpuFrame.vertices.data() + baseIdx;
                    for (int vi = 0; vi < 3; ++vi)
                    {
                        const GSVertex &v = *verts[vi];
                        gs_gpu::GpuVertex &gv = dst[vi];
                        gv.x = static_cast<float>(v.x) - curOfx;
                        gv.y = static_cast<float>(v.y) - curOfy;
                        gv.z = static_cast<float>(static_cast<uint32_t>(v.z) & 0x00FFFFFFu) * (1.0f / 16777215.0f);
                        if (curFst)
                        {
                            gv.s = static_cast<float>(v.u) * (1.0f / 16.0f);
                            gv.t = static_cast<float>(v.v) * (1.0f / 16.0f);
                            gv.q = 1.0f;
                        }
                        else
                        {
                            gv.s = v.s;
                            gv.t = v.t;
                            gv.q = v.q;
                        }
                        const GSVertex &cv = curIip ? v : td.v2;
                        gv.r = cv.r;
                        gv.g = cv.g;
                        gv.b = cv.b;
                        gv.a = cv.a;
                        gv.fog = v.fog;
                    }
                    curCall.vertexCount += 3u;
                }
                else
                {
                    const DeferredSpriteData &sd = item.spr;
                    const float x0 = static_cast<float>(sd.unclippedX0);
                    const float y0 = static_cast<float>(sd.unclippedY0);
                    const float x1 = x0 + static_cast<float>(sd.spanX);
                    const float y1 = y0 + static_cast<float>(sd.spanY);
                    const float zf = static_cast<float>(sd.z1 & 0x00FFFFFFu) * (1.0f / 16777215.0f);
                    float u0 = 0.0f, v0 = 0.0f, u1 = 0.0f, v1 = 0.0f;
                    if (curTme)
                    {
                        if (curFst)
                        {
                            u0 = static_cast<float>(sd.v0.u) * (1.0f / 16.0f);
                            v0 = static_cast<float>(sd.v0.v) * (1.0f / 16.0f);
                            u1 = static_cast<float>(sd.v1.u) * (1.0f / 16.0f);
                            v1 = static_cast<float>(sd.v1.v) * (1.0f / 16.0f);
                        }
                        else
                        {
                            const float q0 = fabsQ(sd.v0.q);
                            const float q1 = fabsQ(sd.v1.q);
                            u0 = sd.v0.s / q0;
                            v0 = sd.v0.t / q0;
                            u1 = sd.v1.s / q1;
                            v1 = sd.v1.t / q1;
                        }
                        if (sd.swapX) std::swap(u0, u1);
                        if (sd.swapY) std::swap(v0, v1);
                    }
                    auto makeSprV = [&](float px, float py, float su, float tv) noexcept -> gs_gpu::GpuVertex
                    {
                        gs_gpu::GpuVertex gv{};
                        gv.x = px;
                        gv.y = py;
                        gv.z = zf;
                        gv.s = su;
                        gv.t = tv;
                        gv.q = 1.0f;
                        gv.r = sd.v1.r;
                        gv.g = sd.v1.g;
                        gv.b = sd.v1.b;
                        gv.a = sd.v1.a;
                        gv.fog = sd.v1.fog;
                        return gv;
                    };
                    const gs_gpu::GpuVertex tl = makeSprV(x0, y0, u0, v0);
                    const gs_gpu::GpuVertex tr = makeSprV(x1, y0, u1, v0);
                    const gs_gpu::GpuVertex br = makeSprV(x1, y1, u1, v1);
                    const gs_gpu::GpuVertex bl = makeSprV(x0, y1, u0, v1);
                    d.gpuFrame.vertices.push_back(tl);
                    d.gpuFrame.vertices.push_back(tr);
                    d.gpuFrame.vertices.push_back(br);
                    d.gpuFrame.vertices.push_back(tl);
                    d.gpuFrame.vertices.push_back(br);
                    d.gpuFrame.vertices.push_back(bl);
                    curCall.vertexCount += 6u;
                }
            }
        }
        else if (gpuAlreadyActive3D && d.gpuFrame.hasScene3D &&
                 (d.targetFbp == 80u || d.targetFbp == 499u) && d.targetFbw == 10u &&
                 (d.targetFpsm == GS_PSM_CT32 || d.targetFpsm == GS_PSM_CT24 ||
                  d.targetFpsm == GS_PSM_CT16 || d.targetFpsm == GS_PSM_CT16S))
        {
            skipCpuRasterForGpu = true;
        }
    }

    bool flushAllSprites = !d.states.empty();
    bool flushHasTexturedState = false;
    bool useParallel = false;
    if (!skipCpuRasterForGpu)
    {
        d.activeBandCount = 0u;
        std::array<bool, DeferredBatchState::kMaxBands> bandActive{};
        for (uint32_t pi = 0u; pi < static_cast<uint32_t>(d.prims.size()); ++pi)
        {
            const DeferredPrimItem &item = d.prims[pi];
            const uint32_t b0 = std::min<uint32_t>(
                DeferredBatchState::kMaxBands - 1u,
                static_cast<uint32_t>(std::max(0, item.minY)) >> d.bandShift);
            const uint32_t b1 = std::min<uint32_t>(
                DeferredBatchState::kMaxBands - 1u,
                static_cast<uint32_t>(std::max(0, item.maxY)) >> d.bandShift);
            for (uint32_t b = b0; b <= b1; ++b)
            {
                if (!bandActive[b])
                {
                    bandActive[b] = true;
                    d.activeBands[d.activeBandCount++] = b;
                }
                d.bandPrims[b].push_back(pi);
            }
        }

        for (const auto &st : d.states)
        {
            if (st.state.prim.type != GS_PRIM_SPRITE)
                flushAllSprites = false;
            if (st.state.prim.tme)
                flushHasTexturedState = true;
        }

        useParallel =
            (d.numTotalThreads > 1u) &&
            !(flushAllSprites && !flushHasTexturedState) &&
            (d.activeBandCount >= 4u) &&
            (d.prims.size() >= 48u || (d.totalScanlineWork >= 384u && d.totalAreaWork >= 49152u));

        if (!useParallel)
        {
            for (uint32_t si = 0u; si < d.activeBandCount; ++si)
                d.runBandRange(0u, d.activeBands[si]);
        }
        else
        {
            d.dispatchWorkerJobs(DeferredBatchState::WorkerJobKind::Bands);
        }
    }

    const uint32_t flushFbp = d.targetFbp;
    const uint32_t flushFbw = d.targetFbw;
    const uint8_t flushFpsm = d.targetFpsm;
    const bool flushHasFbWrite = d.targetHasFbWrite;
    const bool flushHasZWrite = d.targetHasZWrite;
    const uint32_t flushZbp = d.targetZbp;
    const uint8_t flushZpsm = d.targetZpsm;
    const int flushFbMinY = d.fbWriteMinY;
    const int flushFbMaxY = d.fbWriteMaxY;
    const int flushZMinY = d.zWriteMinY;
    const int flushZMaxY = d.zWriteMaxY;
    const std::array<uint64_t, 8> flushUsedTexPages = d.usedTexPages;
    bool flushHadTex = false;
    for (uint64_t w : flushUsedTexPages)
    {
        if (w != 0ull)
        {
            flushHadTex = true;
            break;
        }
    }
    const uint64_t flushPrimCount = static_cast<uint64_t>(d.prims.size());
    d.clearPending();

    {
        if (flushHadTex)
            d.lastSampledTexPages = flushUsedTexPages;
        if (!skipCpuRasterForGpu)
        {
            if (flushHasFbWrite)
            {
                uint32_t fbStart = 0u, fbEnd = 0u;
                computeFbPageRange(flushFbp, flushFbw, flushFpsm, flushFbMinY, flushFbMaxY, fbStart, fbEnd);
                const uint32_t fbPages = (fbEnd > fbStart) ? (fbEnd - fbStart) : 1u;
                d.markDirtyPageRange(fbStart, fbPages);
                noteBackendVramPages(this, fbStart, fbPages);
            }
            if (flushHasZWrite)
            {
                uint32_t zStart = 0u, zEnd = 0u;
                computeFbPageRange(flushZbp, flushFbw, flushZpsm, flushZMinY, flushZMaxY, zStart, zEnd);
                const uint32_t zPages = (zEnd > zStart) ? (zEnd - zStart) : 1u;
                d.markDirtyPageRange(zStart, zPages);
                noteBackendVramPages(this, zStart, zPages);
            }
        }
        if (d.texFlushSawDeferred)
        {
            d.texFlushSawDeferred = false;
            uint64_t &vramGenRef = const_cast<uint64_t &>(m_vramWriteGen);
            uint64_t &flatGenRef = const_cast<uint64_t &>(m_flatGlobalGen);
            d.consumeDirtyTexPages(const_cast<GSMem::TexturePageCache &>(m_texturePageCache), vramGenRef, flatGenRef);
        }
        else if (d.hasDirtyPagesPendingTexFlush)
        {
            // Real PS2 GS hardware only holds ~1 page (8 KiB) in its texture
            // page cache. Any dirty VRAM page that is NOT in the last sampled
            // texture working set was already evicted on hardware (e.g. GT3's
            // page-by-page PSMT8 post-process passes via fbp=499 on Trial
            // Mountain), so expose its fresh VRAM bytes to FlatTexCache now.
            uint64_t &vramGenRef = const_cast<uint64_t &>(m_vramWriteGen);
            uint64_t &flatGenRef = const_cast<uint64_t &>(m_flatGlobalGen);
            d.consumeNonResidentDirtyPages(d.lastSampledTexPages,
                                           const_cast<GSMem::TexturePageCache &>(m_texturePageCache),
                                           vramGenRef,
                                           flatGenRef);
        }
    }

    if (cfg.perfDiag)
    {
        const auto now = std::chrono::steady_clock::now();
        const uint64_t nanos = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(now - perfStart).count());
        const uint64_t flatNs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(afterFlat - flatStart).count());
        const uint64_t rastNs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(now - afterFlat).count());
        t_gsPerfFlushNsInSubmit += nanos;
        const uint32_t flushBucket = flushAllSprites ? 0u : 1u;
        t_gsPerf.nanos[flushBucket] += nanos;
        t_gsPerf.fbpNanos[flushFbp & 0x1ffu] += nanos;
        ++t_gsPerf.flushCalls;
        if (useParallel)
            ++t_gsPerf.flushParallelCalls;
        t_gsPerf.flushFlatNanos += flatNs;
        t_gsPerf.flushRasterNanos += rastNs;
        t_gsPerf.flushTotalNanos += nanos;
        const uint32_t tKey = (static_cast<uint32_t>(flushFbp & 0x1ffu)) |
                              (static_cast<uint32_t>(flushFbw & 0x3fu) << 9u) |
                              (static_cast<uint32_t>(flushFpsm & 0x3fu) << 15u) |
                              (flushBucket << 21u);
        if (GsPerfTargetBucket *tb = findOrAddPerfBucket(t_gsPerf, tKey))
        {
            tb->nanos += nanos;
            ++tb->flushCalls;
            tb->flushPrims += flushPrimCount;
            tb->flushFlatNanos += flatNs;
            tb->flushRastNanos += rastNs;
        }
        maybePrintGsPerfWindow(t_gsPerf, now);
    }
}

void GSCpuBackend::Submit(const GSPrimitiveBatch &batch)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_vram || batch.vertexCount == 0u)
        return;

    const auto &cfg = gsEnv();
    if (cfg.eagerCacheInvalidate)
    {
        if (m_deferred)
            ++m_deferred->cacheEpochGen;
        m_texturePageCache.Invalidate();
        ++m_vramWriteGen;
        ++m_flatGlobalGen;
    }

    const auto &ctx = batch.state.context;
    const auto &tex = ctx.tex0;


    struct RecentPrimitive
    {
        uint64_t sequence = 0u;
        uint8_t type = 0u;
        uint32_t fbp = 0u, fbw = 0u, psm = 0u, fbmsk = 0u;
        uint32_t texPsm = 0u, texTbp = 0u;
    };
    static std::array<RecentPrimitive, 64> s_recentPrimitives{};
    static uint64_t s_primitiveSequence = 0u;
    static std::atomic<uint32_t> s_t8hCount{0};
    uint64_t primitiveSequence = 0u;
    if (cfg.gsDiag && s_t8hCount.load(std::memory_order_relaxed) == 0u)
    {
        primitiveSequence = s_primitiveSequence++;
        s_recentPrimitives[primitiveSequence % s_recentPrimitives.size()] = {
            primitiveSequence,
            static_cast<uint8_t>(batch.state.prim.type),
            ctx.frame.fbp, ctx.frame.fbw, ctx.frame.psm, ctx.frame.fbmsk,
            tex.psm, tex.tbp0};
    }

    if (ctx.frame.fbw >= 8u && ctx.frame.fbp != 0u && ctx.frame.fbp != 160u)
    {
        if (batch.state.prim.type == GS_PRIM_TRIANGLE ||
            batch.state.prim.type == GS_PRIM_TRISTRIP ||
            batch.state.prim.type == GS_PRIM_TRIFAN)
        {
            if (ctx.frame.fbw >= 10u || !m_hasSceneFrame)
                m_lastSceneFbp = ctx.frame.fbp;
            m_hasSceneFrame = true;

            const uint32_t targetRaceFbp = cfg.hasRaceFrameFbp ? cfg.raceFrameFbp : 241u;
            if (cfg.raceFrameFallback && ctx.frame.fbw >= 10u && ctx.frame.fbp == targetRaceFbp)
            {
                std::lock_guard<std::mutex> raceLock(s_raceBackendMutex);
                auto &backendState = s_raceBackendStates[this];
                if (backendState.activeSceneFbp != ctx.frame.fbp)
                {
                    backendState.activeSceneFbp = ctx.frame.fbp;
                    backendState.activeSceneTriBatches = 0u;
                }
                if (backendState.activeSceneTriBatches == 0u)
                {
                    // Because GT3 reuses FBP 241 (TBP 7712..8500) for HUD textures
                    // during the post-shuffle HUD pass, starting 3D triangles on
                    // FBP 241 proves the preceding HUD pass on FBP 0/160 finished.
                    FlushDeferredUnlocked();
                    for (auto &slot : backendState.stagingSlots)
                    {
                        if (slot.valid && slot.sceneComplete)
                            publishRaceSlotUnlocked(backendState, slot, "next-3d-pass");
                        slot.valid = false;
                        slot.sceneComplete = false;
                    }
                }
                ++backendState.activeSceneTriBatches;
            }
        }
        if (ctx.frame.fbp == m_lastSceneFbp || ctx.frame.fbp == 241u)
            m_channelShuffleSourceDirty = true;
    }
    else if (cfg.raceFrameFallback &&
             batch.state.prim.type == GS_PRIM_SPRITE &&
             !batch.state.prim.abe &&
             ctx.frame.fbmsk == 0u &&
             (ctx.frame.fbp == 0u || ctx.frame.fbp == 160u) &&
             batch.vertexCount >= 2u &&
             !(tex.psm == GS_PSM_T8H && batch.state.prim.tme && tex.tbw == 10u))
    {
        const float spanX = std::fabs(batch.vertices[1].x - batch.vertices[0].x);
        const float spanY = std::fabs(batch.vertices[1].y - batch.vertices[0].y);
        const float minSpanX = batch.state.prim.tme ? 320.0f : 32.0f;
        if (spanX >= minSpanX && spanY >= 224.0f)
        {
            FlushDeferredUnlocked();
            if (invalidateRaceSlot(this, ctx.frame.fbp))
                m_hasSceneFrame = false;
        }
    }

    if (cfg.perfDiag && batch.state.prim.type == GS_PRIM_SPRITE)
    {
        if (tex.psm == GS_PSM_T8H)
            g_gsPerfRaceCounters.t8hSpriteCalls.fetch_add(1u, std::memory_order_relaxed);
        const uint64_t curPubSeq = g_gsPerfRaceCounters.lastPublishedSeq.load(std::memory_order_relaxed);
        if (curPubSeq >= 18000u && batch.vertexCount >= 2u)
        {
            const float sx = std::fabs(batch.vertices[1].x - batch.vertices[0].x);
            const float sy = std::fabs(batch.vertices[1].y - batch.vertices[0].y);
            static std::atomic<uint32_t> s_postT8hLogs{0};
            static std::array<std::atomic<uint64_t>, 64> s_seenNonT8hSigs{};
            const bool isT8h = (tex.psm == GS_PSM_T8H);
            const bool isTargetCopyCandidate =
                !isT8h &&
                (ctx.frame.fbp == 0u || ctx.frame.fbp == 160u || ctx.frame.fbp == 241u) &&
                sx >= 1.0f && sy >= 64.0f;
            bool shouldLog = false;
            if (isT8h && s_postT8hLogs.fetch_add(1u, std::memory_order_relaxed) < 12u)
            {
                shouldLog = true;
            }
            else if (isTargetCopyCandidate)
            {
                const uint32_t sxTag = static_cast<uint32_t>(sx) & 0x3FFu;
                const uint32_t syTag = static_cast<uint32_t>(sy) & 0x3FFu;
                const uint32_t mskHash = (ctx.frame.fbmsk ^ (ctx.frame.fbmsk >> 8) ^
                                          (ctx.frame.fbmsk >> 16) ^ (ctx.frame.fbmsk >> 24)) & 0xFFu;
                const uint64_t sig = (1ULL << 63) |
                                     (static_cast<uint64_t>(ctx.frame.fbp & 0x1FFu)) |
                                     (static_cast<uint64_t>(tex.tbp0 & 0x3FFFu) << 9) |
                                     (static_cast<uint64_t>(tex.psm & 0x3Fu) << 23) |
                                     (static_cast<uint64_t>(batch.state.prim.tme & 1u) << 29) |
                                     (static_cast<uint64_t>(batch.state.prim.abe & 1u) << 30) |
                                     (static_cast<uint64_t>(mskHash) << 31) |
                                     (static_cast<uint64_t>(sxTag) << 39) |
                                     (static_cast<uint64_t>(syTag) << 49);
                for (auto &slot : s_seenNonT8hSigs)
                {
                    uint64_t cur = slot.load(std::memory_order_relaxed);
                    if (cur == sig)
                        break;
                    if (cur == 0ULL && slot.compare_exchange_strong(cur, sig, std::memory_order_relaxed))
                    {
                        shouldLog = true;
                        break;
                    }
                }
            }
            if (shouldLog)
            {
                std::cerr << "[GT3-POST18K-SPRITE] kind=" << (isT8h ? "T8H" : "COPY")
                          << " seq=" << curPubSeq
                          << " fbp=" << ctx.frame.fbp << " fbw=" << ctx.frame.fbw << " fpsm=" << static_cast<unsigned>(ctx.frame.psm)
                          << " fbmsk=0x" << std::hex << ctx.frame.fbmsk << std::dec
                          << " tme=" << static_cast<unsigned>(batch.state.prim.tme)
                          << " abe=" << static_cast<unsigned>(batch.state.prim.abe)
                          << " fst=" << static_cast<unsigned>(batch.state.prim.fst)
                          << " tbp=" << tex.tbp0 << " tbw=" << static_cast<unsigned>(tex.tbw)
                          << " tpsm=" << static_cast<unsigned>(tex.psm) << " cpsm=" << static_cast<unsigned>(tex.cpsm)
                          << " csm=" << static_cast<unsigned>(tex.csm) << " cbp=" << tex.cbp
                          << " zbp=" << ctx.zbuf.zbp << " zmsk=" << static_cast<unsigned>(ctx.zbuf.zmask)
                          << " of=(" << (ctx.xyoffset.ofx >> 4) << "," << (ctx.xyoffset.ofy >> 4) << ")"
                          << " v0=(" << batch.vertices[0].x << "," << batch.vertices[0].y << ")"
                          << " v1=(" << batch.vertices[1].x << "," << batch.vertices[1].y << ")"
                          << " uv0=(" << batch.vertices[0].u << "," << batch.vertices[0].v << ")"
                          << " uv1=(" << batch.vertices[1].u << "," << batch.vertices[1].v << ")"
                          << " sc=(" << ctx.scissor.x0 << "," << ctx.scissor.y0 << ".." << ctx.scissor.x1 << "," << ctx.scissor.y1 << ")\n";
            }
        }
    }
    if (cfg.gsDiag && batch.state.prim.type == GS_PRIM_SPRITE && tex.psm == GS_PSM_T8H)
    {
        static std::atomic<uint32_t> s_maskRed{0}, s_maskGreen{0}, s_maskBlue{0}, s_maskOther{0};
        if (ctx.frame.fbmsk == 0xFFFFFF00u) s_maskRed.fetch_add(1u, std::memory_order_relaxed);
        else if (ctx.frame.fbmsk == 0xFFFF00FFu) s_maskGreen.fetch_add(1u, std::memory_order_relaxed);
        else if (ctx.frame.fbmsk == 0xFF00FFFFu) s_maskBlue.fetch_add(1u, std::memory_order_relaxed);
        else s_maskOther.fetch_add(1u, std::memory_order_relaxed);
        const uint32_t n = s_t8hCount.fetch_add(1u, std::memory_order_relaxed);
        if (n == 0u)
        {
            std::cerr << "[GT3-GS-RECENT] last primitives before first PSMT8H\n";
            const uint64_t begin = primitiveSequence > s_recentPrimitives.size()
                                       ? primitiveSequence - s_recentPrimitives.size()
                                       : 0u;
            for (uint64_t sequence = begin; sequence < primitiveSequence; ++sequence)
            {
                const auto &recent = s_recentPrimitives[sequence % s_recentPrimitives.size()];
                if (recent.sequence != sequence)
                    continue;
                std::cerr << "[GT3-GS-RECENT] seq=" << recent.sequence
                          << " prim=" << static_cast<unsigned>(recent.type)
                          << " fbp=" << recent.fbp << " fbw=" << recent.fbw
                          << " psm=" << recent.psm << " fbmsk=0x" << std::hex << recent.fbmsk
                          << " tex.psm=0x" << recent.texPsm << " tex.tbp=0x" << recent.texTbp
                          << std::dec << "\n";
            }
        }
        if (n < 6u || n == 100u || n == 300u || n == 500u)
        {
            std::cerr << "[GT3-GS-T8H-SPRITE] n=" << n
                      << " tbp0=" << ctx.tex0.tbp0 << " cbp=" << ctx.tex0.cbp << " cld=" << static_cast<unsigned>(ctx.tex0.cld)
                      << " frame.fbp=" << ctx.frame.fbp << " frame.fbmsk=0x" << std::hex << ctx.frame.fbmsk
                      << " masks(R/G/B/O)=" << std::dec << s_maskRed.load() << "/" << s_maskGreen.load() << "/" << s_maskBlue.load() << "/" << s_maskOther.load()
                      << "\n";
        }
    }
    const bool polyphonyRgbShuffle = cfg.channelShuffleHle &&
                                     batch.state.prim.type == GS_PRIM_SPRITE && batch.state.prim.tme &&
                                     tex.psm == GS_PSM_T8H && tex.tbw == 10u && tex.cpsm == GS_PSM_CT32 && tex.csm == 0u &&
                                     ctx.frame.psm == GS_PSM_CT24 && ctx.frame.fbw == 10u &&
                                     (ctx.frame.fbmsk == 0xFFFFFF00u || ctx.frame.fbmsk == 0xFFFF00FFu || ctx.frame.fbmsk == 0xFF00FFFFu);
    if (polyphonyRgbShuffle)
    {
        // The first strip starts a complete 640x256 RGB brightness shuffle.
        // Collapse it into one local-memory pass, then discard all page strips.
        // Reading source channels directly avoids the destructive intermediate
        // PSMT8H feedback that hardware renderers also replace with HLE.
        const int ofx = ctx.xyoffset.ofx >> 4;
        const int ofy = ctx.xyoffset.ofy >> 4;
        const int stripX = static_cast<int>(std::min(batch.vertices[0].x, batch.vertices[1].x));
        const int stripY = static_cast<int>(std::min(batch.vertices[0].y, batch.vertices[1].y));
        const bool firstStrip = ctx.frame.fbmsk == 0xFFFFFF00u &&
                                std::abs(stripX - ofx) <= 1 && std::abs(stripY - ofy) <= 1;
        if (!firstStrip && cfg.perfDiag)
        {
            g_gsPerfRaceCounters.shuffleSkippedNonFirst.fetch_add(1u, std::memory_order_relaxed);
            static std::atomic<uint32_t> s_skipFirstLogs{0};
            if (g_gsPerfRaceCounters.lastPublishedSeq.load(std::memory_order_relaxed) >= 18000u &&
                s_skipFirstLogs.fetch_add(1u, std::memory_order_relaxed) < 16u)
            {
                std::cerr << "[GT3-SHUF-SKIP-NONFIRST] fbp=" << ctx.frame.fbp
                          << " fbmsk=0x" << std::hex << ctx.frame.fbmsk << std::dec
                          << " strip=(" << stripX << "," << stripY << ") of=(" << ofx << "," << ofy << ")\n";
            }
        }
        if (firstStrip)
        {
            FlushDeferredUnlocked();
            if (m_deferred && m_deferred->gpuFrame.hasScene3D)
                m_deferred->gpuFrameSawResolveOrFlip = true;
            if (gs_gpu::GpuFrameBridge::instance().isEnabled() &&
                gs_gpu::GpuFrameBridge::instance().isActive3D() &&
                !cfg.raceFrameFallback && !cfg.raceSnapshotFallback)
            {
                if (m_vram && m_deferred && !m_deferred->gpuDisplayVramCleared &&
                    (ctx.frame.fbp == 0u || ctx.frame.fbp == 160u))
                {
                    m_deferred->gpuDisplayVramCleared = true;
                    const size_t byteEnd = std::min<size_t>(241u * 8192u, static_cast<size_t>(m_vramSize));
                    std::memset(m_vram, 0, byteEnd);
                    m_texturePageCache.Invalidate();
                    ++m_vramWriteGen;
                }
                return;
            }
            if (m_deferred && !gs_gpu::GpuFrameBridge::instance().isActive3D())
                m_deferred->gpuDisplayVramCleared = false;
            uint32_t srcFbp = (m_lastSceneFbp && m_lastSceneFbp != ctx.frame.fbp) ? m_lastSceneFbp : 241u;
            if (cfg.hasRaceFrameFbp)
                srcFbp = cfg.raceFrameFbp;
            if (srcFbp == ctx.frame.fbp)
                srcFbp = 241u;
            constexpr u32 width = 640u;
            const auto &tableC32 = GSMem::GetPageTableC32();
            const u32 vramPageCount = std::max<u32>(static_cast<u32>(m_vramSize >> 13u), 1u);
            const bool vramPow2Pages = (vramPageCount & (vramPageCount - 1u)) == 0u;
            const u32 vramPageMask = vramPageCount - 1u;
            auto vramPagePtr = [&](u32 rawPage) noexcept -> uint8_t *
            {
                const u32 wrapped = vramPow2Pages ? (rawPage & vramPageMask) : (rawPage % vramPageCount);
                return m_vram + (static_cast<size_t>(wrapped) << 13u);
            };
            // The shuffle operates on the game's 640x256 internal surface.
            const uint32_t height = cfg.hasShuffleHeight ? cfg.shuffleHeight : 256u;
            const bool doubleSource = cfg.doubleSourceShuffle;

            // Load the CLUT table from VRAM at tex.cbp (direct VRAM read so post-shuffle LUT
            // always sees the freshly uploaded brightness table even if no TEXFLUSH preceded it).
            std::array<uint32_t, 256> clutTable{};
            bool clutValid = false;
            if (tex.cbp != 0u)
            {
                for (uint32_t i = 0; i < 256u; ++i)
                {
                    const uint32_t vramIdx = swizzleClutIndexCSM1(i);
                    const uint32_t raw = GSMem::ReadCT32(m_vram, tex.cbp, 1u, vramIdx & 0x0Fu, vramIdx >> 4u);
                    clutTable[i] = raw;
                    if (raw != 0u)
                        clutValid = true;
                }
            }

            static uint32_t s_hleLogCount = 0;
            if (cfg.gsDiag && s_hleLogCount < 10u)
            {
                ++s_hleLogCount;
                std::cerr << "[GT3-GS-HLE] Polyphony RGB shuffle source=" << srcFbp << " destination="
                          << ctx.frame.fbp << " size=" << width << "x" << height
                          << " cbp=" << tex.cbp << " clutValid=" << clutValid << "\n";
            }

            auto applyShuffleLut = [&](u32 source, bool useLut) noexcept -> u32
            {
                const uint8_t sr = static_cast<uint8_t>(source);
                const uint8_t sg = static_cast<uint8_t>(source >> 8u);
                const uint8_t sb = static_cast<uint8_t>(source >> 16u);
                if (!useLut)
                    return static_cast<u32>(sr) | (static_cast<u32>(sg) << 8u) | (static_cast<u32>(sb) << 16u);

                uint8_t red = static_cast<uint8_t>(clutTable[sr] & 0xFFu);
                uint8_t green = static_cast<uint8_t>((clutTable[sg] >> 8u) & 0xFFu);
                uint8_t blue = static_cast<uint8_t>((clutTable[sb] >> 16u) & 0xFFu);
                if (green == 0u && red != 0u && (clutTable[sg] & 0xFFu) != 0u)
                    green = static_cast<uint8_t>(clutTable[sg] & 0xFFu);
                if (blue == 0u && red != 0u && (clutTable[sb] & 0xFFu) != 0u)
                    blue = static_cast<uint8_t>(clutTable[sb] & 0xFFu);
                return static_cast<u32>(red) | (static_cast<u32>(green) << 8u) | (static_cast<u32>(blue) << 16u);
            };

            const u32 shuffleSourceHeight = doubleSource ? (height * 2u) : height;
            const u32 dstFbp = ctx.frame.fbp;
            if (!cfg.raceFrameFallback && !cfg.raceSnapshotFallback)
            {
                m_channelShuffleSourceFbp = srcFbp;
                m_channelShuffleSourceDirty = false;
                if (cfg.perfDiag)
                    g_gsPerfRaceCounters.shuffleCalls.fetch_add(1u, std::memory_order_relaxed);

                const u32 srcPageSpan = ((shuffleSourceHeight + 31u) >> 5u) * 10u;
                const u32 dstPageSpan = ((height + 31u) >> 5u) * 10u;
                const bool pagesOverlap =
                    (srcFbp < dstFbp + dstPageSpan) && (dstFbp < srcFbp + srcPageSpan);
                if (pagesOverlap)
                {
                    m_channelShuffleSourceSnapshot.resize(static_cast<size_t>(width) * height);
                    for (u32 y = 0; y < height; ++y)
                    {
                        const u32 srcY = doubleSource ? (y * 2u) : y;
                        const uint16_t *srcRowOff = tableC32[0][srcY & 31u].data();
                        const u32 srcPageRow = srcFbp + (srcY >> 5u) * 10u;
                        const size_t rowBase = static_cast<size_t>(y) * width;
                        for (u32 col = 0; col < 10u; ++col)
                        {
                            const uint8_t *srcPage = vramPagePtr(srcPageRow + col);
                            const size_t xBase = rowBase + static_cast<size_t>(col) * 64u;
                            for (u32 lx = 0; lx < 64u; ++lx)
                                m_channelShuffleSourceSnapshot[xBase + lx] =
                                    loadU32(srcPage + (static_cast<size_t>(srcRowOff[lx]) << 2u));
                        }
                    }
                    for (u32 y = 0; y < height; ++y)
                    {
                        const size_t rowBase = static_cast<size_t>(y) * width;
                        const uint16_t *dstRowOff = tableC32[0][y & 31u].data();
                        const u32 dstPageRow = dstFbp + (y >> 5u) * 10u;
                        for (u32 col = 0; col < 10u; ++col)
                        {
                            uint8_t *dstPage = vramPagePtr(dstPageRow + col);
                            const size_t xBase = rowBase + static_cast<size_t>(col) * 64u;
                            for (u32 lx = 0; lx < 64u; ++lx)
                            {
                                const u32 rgb = applyShuffleLut(m_channelShuffleSourceSnapshot[xBase + lx], clutValid);
                                uint8_t *px = dstPage + (static_cast<size_t>(dstRowOff[lx]) << 2u);
                                storeU32(px, (loadU32(px) & 0xFF000000u) | (rgb & 0x00FFFFFFu));
                            }
                        }
                    }
                }
                else
                {
                    for (u32 y = 0; y < height; ++y)
                    {
                        const u32 srcY = doubleSource ? (y * 2u) : y;
                        const uint16_t *srcRowOff = tableC32[0][srcY & 31u].data();
                        const uint16_t *dstRowOff = tableC32[0][y & 31u].data();
                        const u32 srcPageRow = srcFbp + (srcY >> 5u) * 10u;
                        const u32 dstPageRow = dstFbp + (y >> 5u) * 10u;
                        for (u32 col = 0; col < 10u; ++col)
                        {
                            const uint8_t *srcPage = vramPagePtr(srcPageRow + col);
                            uint8_t *dstPage = vramPagePtr(dstPageRow + col);
                            if (clutValid)
                            {
                                for (u32 lx = 0; lx < 64u; ++lx)
                                {
                                    const u32 raw = loadU32(srcPage + (static_cast<size_t>(srcRowOff[lx]) << 2u));
                                    const u32 rgb = applyShuffleLut(raw, true);
                                    uint8_t *px = dstPage + (static_cast<size_t>(dstRowOff[lx]) << 2u);
                                    storeU32(px, (loadU32(px) & 0xFF000000u) | (rgb & 0x00FFFFFFu));
                                }
                            }
                            else
                            {
                                for (u32 lx = 0; lx < 64u; ++lx)
                                {
                                    const u32 raw = loadU32(srcPage + (static_cast<size_t>(srcRowOff[lx]) << 2u));
                                    uint8_t *px = dstPage + (static_cast<size_t>(dstRowOff[lx]) << 2u);
                                    storeU32(px, (loadU32(px) & 0xFF000000u) | (raw & 0x00FFFFFFu));
                                }
                            }
                        }
                    }
                }
                if (m_deferred)
                    m_deferred->markDirtyPageRange(dstFbp, dstPageSpan);
                noteBackendVramFbRange(this, dstFbp, 10u, GS_PSM_CT24, 0, static_cast<int>(height) - 1);
                return;
            }

            const u32 captureHeight = std::max<u32>(shuffleSourceHeight, 512u);
            m_channelShuffleSourceSnapshot.resize(static_cast<size_t>(width) * captureHeight);
            uint32_t sceneNonBlack448 = 0u;
            for (u32 y = 0; y < captureHeight; ++y)
            {
                const uint16_t *rowOff = tableC32[0][y & 31u].data();
                const u32 srcPageRow = srcFbp + (y >> 5u) * 10u;
                const size_t rowBase = static_cast<size_t>(y) * width;
                const bool countRow = y < 448u;
                for (u32 col = 0; col < 10u; ++col)
                {
                    const uint8_t *srcPage = vramPagePtr(srcPageRow + col);
                    const size_t xBase = rowBase + static_cast<size_t>(col) * 64u;
                    for (u32 lx = 0; lx < 64u; ++lx)
                    {
                        const u32 raw = loadU32(srcPage + (static_cast<size_t>(rowOff[lx]) << 2u));
                        m_channelShuffleSourceSnapshot[xBase + lx] = raw;
                        if (countRow && (raw & 0x00FFFFFFu) != 0u)
                            ++sceneNonBlack448;
                    }
                }
            }
            m_channelShuffleSourceFbp = srcFbp;
            m_channelShuffleSourceDirty = false;

            const bool recordRaceSlot = cfg.raceFrameFallback && (ctx.frame.fbp == 0u || ctx.frame.fbp == 160u);
            RaceDisplaySlot *raceSlot = nullptr;
            uint32_t completedTriBatches = 0u;
            bool isComplete3dScene = false;
            std::unique_lock<std::mutex> raceLock(s_raceBackendMutex, std::defer_lock);
            if (recordRaceSlot)
            {
                raceLock.lock();
                auto &backendState = s_raceBackendStates[this];

                // Any completed opposite staging slot from the previous frame has
                // already finished its post-shuffle HUD pass by this shuffle boundary.
                const size_t otherIdx = (ctx.frame.fbp == 160u) ? 0u : 1u;
                auto &otherSlot = backendState.stagingSlots[otherIdx];
                if (otherSlot.valid && otherSlot.sceneComplete &&
                    (!otherSlot.published ||
                     otherSlot.hudDrawCount != backendState.publishedSlots[otherIdx].hudDrawCount))
                    publishRaceSlotUnlocked(backendState, otherSlot, "next-shuffle");

                completedTriBatches = (backendState.activeSceneFbp == srcFbp)
                                          ? backendState.activeSceneTriBatches
                                          : 0u;
                backendState.activeSceneFbp = srcFbp;
                backendState.activeSceneTriBatches = 0u;

                // Reject the pre-3D bootstrap shuffle (where 0 triangles rendered to
                // FBP 241 and VRAM pages 241..265 only contain uploaded textures).
                isComplete3dScene = (completedTriBatches >= 1u) &&
                                    (sceneNonBlack448 > 0u);

                backendState.nonShuffleDrawsAtLastFlip = 0u;
                backendState.nonShuffleDrawsAtLastVsync = 0u;
                backendState.nonShuffleResolvesAtLastFlip = 0u;
                backendState.nonShuffleResolvesAtLastVsync = 0u;
                backendState.seenNonShuffleResolveSinceT8h = false;
                backendState.flipsWithoutShuffle = 0u;
                backendState.singleBufferFramesWithoutShuffle = 0u;
                backendState.vsyncsWithoutShuffle = 0u;
                m_nonShuffleDisplayDraws = 0u;
                m_nonShuffleResolvePasses = 0u;

                raceSlot = &backendState.stagingSlots[ctx.frame.fbp == 160u ? 1u : 0u];
                raceSlot->fbp = ctx.frame.fbp;
                raceSlot->clutValid = clutValid;
                raceSlot->sceneComplete = isComplete3dScene;
                raceSlot->published = false;
                raceSlot->wasActiveFrontAtShuffle = (backendState.lastPresentedTargetFbp == ctx.frame.fbp);
                raceSlot->shuffleHeight = height;
                raceSlot->sceneHeight = captureHeight;
                raceSlot->sceneNonBlack = sceneNonBlack448;
                raceSlot->sceneTriBatches = completedTriBatches;
                raceSlot->hudDrawCount = 0u;
                raceSlot->postShuffleRgb.resize(static_cast<size_t>(width) * height);
                raceSlot->hudRgb.assign(static_cast<size_t>(width) * height, 0u);
                raceSlot->hudMask.assign(static_cast<size_t>(width) * height, 0u);
                if (isComplete3dScene)
                    raceSlot->sceneRgb.resize(static_cast<size_t>(width) * captureHeight);
                else
                    raceSlot->sceneRgb.clear();
            }

            if (cfg.perfDiag)
            {
                g_gsPerfRaceCounters.shuffleCalls.fetch_add(1u, std::memory_order_relaxed);
                if (isComplete3dScene)
                    g_gsPerfRaceCounters.shuffleComplete.fetch_add(1u, std::memory_order_relaxed);
                g_gsPerfRaceCounters.lastShuffleTriBatches.store(completedTriBatches, std::memory_order_relaxed);
                g_gsPerfRaceCounters.lastShuffleNonBlack.store(sceneNonBlack448, std::memory_order_relaxed);
            }
            static uint32_t s_hleDetailLogCount = 0u;
            if ((cfg.gsDiag || cfg.raceHudDiag) && s_hleDetailLogCount < 16u)
            {
                ++s_hleDetailLogCount;
                std::cerr << "[GT3-GS-HLE-SCENE] src=" << srcFbp
                          << " dst=" << ctx.frame.fbp
                          << " triBatches=" << completedTriBatches
                          << " sceneNonBlack=" << sceneNonBlack448
                          << " complete=" << (isComplete3dScene ? 1 : 0) << "\n";
            }

            const bool useSceneLut = cfg.raceShuffleLut && clutValid;
            for (u32 y = 0; y < height; ++y)
            {
                const u32 srcY = doubleSource ? (y * 2u) : y;
                const size_t srcRowOffset = static_cast<size_t>(srcY) * width;
                const size_t dstRowOffset = static_cast<size_t>(y) * width;
                const uint16_t *rowOff = tableC32[0][y & 31u].data();
                const u32 dstPageRow = dstFbp + (y >> 5u) * 10u;
                for (u32 col = 0; col < 10u; ++col)
                {
                    uint8_t *dstPage = vramPagePtr(dstPageRow + col);
                    const size_t xBase = static_cast<size_t>(col) * 64u;
                    for (u32 lx = 0; lx < 64u; ++lx)
                    {
                        const size_t x = xBase + lx;
                        const u32 rgb = applyShuffleLut(m_channelShuffleSourceSnapshot[srcRowOffset + x], clutValid);
                        // Preserve bits 24..31 of PSMCT24 so high-plane textures (PSMT8H/PSMT4HL/PSMT4HH)
                        // stored in FBP 0 (pages 0..79) and FBP 160 (pages 160..239) are never clobbered.
                        uint8_t *px = dstPage + (static_cast<size_t>(rowOff[lx]) << 2u);
                        storeU32(px, (loadU32(px) & 0xFF000000u) | (rgb & 0x00FFFFFFu));
                        if (raceSlot)
                            raceSlot->postShuffleRgb[dstRowOffset + x] = rgb;
                    }
                }
            }

            if (raceSlot)
            {
                if (isComplete3dScene)
                {
                    const size_t totalScenePixels = static_cast<size_t>(width) * captureHeight;
                    for (size_t i = 0; i < totalScenePixels; ++i)
                    {
                        const u32 raw = m_channelShuffleSourceSnapshot[i];
                        raceSlot->sceneRgb[i] = useSceneLut ? applyShuffleLut(raw, true) : (raw & 0x00FFFFFFu);
                    }
                    raceSlot->sequence = ++s_raceSlotGeneration;
                    raceSlot->valid = true;
                    if (!cfg.raceHudOverlay)
                        publishRaceSlotUnlocked(s_raceBackendStates[this], *raceSlot, "shuffle-no-hud");
                }
                else
                {
                    raceSlot->valid = false;
                }
            }
            if (m_deferred)
                m_deferred->markDirtyPageRange(ctx.frame.fbp, ((height + 31u) >> 5u) * 10u);
            noteBackendVramFbRange(this, ctx.frame.fbp, 10u, GS_PSM_CT24, 0, static_cast<int>(height) - 1);
        }
        return;
    }

    if (cfg.raceFrameFallback && m_hasSceneFrame && (ctx.frame.fbp == 0u || ctx.frame.fbp == 160u))
    {
        ++m_nonShuffleDisplayDraws;
        if (batch.state.prim.type == GS_PRIM_SPRITE &&
            batch.state.prim.tme &&
            (tex.psm == GS_PSM_CT32 || tex.psm == GS_PSM_CT24) &&
            m_lastSceneFbp != 0u &&
            m_lastSceneFbp != ctx.frame.fbp &&
            tex.tbp0 == m_lastSceneFbp * 32u &&
            batch.vertices.size() >= 2u &&
            std::fabs(batch.vertices[1].y - batch.vertices[0].y) >= 128.0f)
        {
            ++m_nonShuffleResolvePasses;
        }
    }

    std::unique_lock<std::mutex> hudLock(s_raceBackendMutex, std::defer_lock);
    if (cfg.raceFrameFallback && cfg.raceHudOverlay && m_hasSceneFrame && (ctx.frame.fbp == 0u || ctx.frame.fbp == 160u))
    {
        bool hudClutPopulated = true;
        if (batch.state.prim.tme &&
            (isFourBitIndexedPsm(ctx.tex0.psm) || isEightBitIndexedPsm(ctx.tex0.psm)))
        {
            const bool sixteenBit = ctx.tex0.cpsm == GS_PSM_CT16 || ctx.tex0.cpsm == GS_PSM_CT16S;
            const uint32_t csaMask = sixteenBit ? 0x1Fu : 0x0Fu;
            const uint32_t clutBase = (static_cast<uint32_t>(ctx.tex0.csa) & csaMask) << 4u;
            const uint32_t entryCount = isFourBitIndexedPsm(ctx.tex0.psm) ? 16u : 256u;
            hudClutPopulated = false;
            for (uint32_t i = 0; i < entryCount; ++i)
            {
                uint32_t clutIdx = (clutBase + i) & (sixteenBit ? 0x1FFu : 0x0FFu);
                if (!sixteenBit && ctx.tex0.csm == 0u && !isFourBitIndexedPsm(ctx.tex0.psm))
                    clutIdx = std::min((i & 0xF0u) + clutBase, 240u) + (i & 0x0Fu);
                if (m_clut[clutIdx] != 0u || (!sixteenBit && m_clut[clutIdx + 256u] != 0u))
                {
                    hudClutPopulated = true;
                    break;
                }
            }
        }
        if (hudClutPopulated)
        {
            hudLock.lock();
            auto it = s_raceBackendStates.find(this);
            if (it != s_raceBackendStates.end())
            {
                auto &slot = it->second.stagingSlots[ctx.frame.fbp == 160u ? 1u : 0u];
                if (slot.valid && slot.sceneComplete && !slot.hudMask.empty())
                {
                    s_activeRaceHudSlot = &slot;
                    s_activeRaceHudSlotModified = false;
                    s_activeRaceHudPixels = 0u;
                    s_activeRaceHudMinX = 640;
                    s_activeRaceHudMinY = 512;
                    s_activeRaceHudMaxX = -1;
                    s_activeRaceHudMaxY = -1;
                }
            }
        }
    }

    const auto hudOvStart = cfg.perfDiag ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    DrawPrimitive(batch);

    if (s_activeRaceHudSlot)
    {
        if (s_activeRaceHudSlotModified)
        {
            ++s_activeRaceHudSlot->hudDrawCount;
            s_activeRaceHudSlot->sequence = ++s_raceSlotGeneration;
            if (cfg.perfDiag)
                ++t_gsPerf.hudOverlayDraws;
            static uint32_t s_hudDrawLogCount = 0u;
            if (cfg.raceHudDiag && s_hudDrawLogCount < 256u)
            {
                std::cerr << "[GT3-GS-HUD-DRAW] n=" << s_hudDrawLogCount++
                          << " fbp=" << ctx.frame.fbp
                          << " prim=" << static_cast<unsigned>(batch.state.prim.type)
                          << " tme=" << static_cast<unsigned>(batch.state.prim.tme)
                          << " abe=" << static_cast<unsigned>(batch.state.prim.abe)
                          << " tex=" << ctx.tex0.tbp0 << ':' << static_cast<unsigned>(ctx.tex0.psm)
                          << " cbp=" << ctx.tex0.cbp
                          << " fbmsk=0x" << std::hex << ctx.frame.fbmsk << std::dec
                          << " pixels=" << s_activeRaceHudPixels
                          << " bbox=" << s_activeRaceHudMinX << ',' << s_activeRaceHudMinY
                          << ".." << s_activeRaceHudMaxX << ',' << s_activeRaceHudMaxY << "\n";
            }
        }
        s_activeRaceHudSlot = nullptr;
        s_activeRaceHudSlotModified = false;
        if (cfg.perfDiag)
        {
            t_gsPerf.hudOverlayNanos += static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - hudOvStart).count());
        }
    }
}

void GSCpuBackend::LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_vram || (!isFourBitIndexedPsm(tex0.psm) && !isEightBitIndexedPsm(tex0.psm)))
        return;

    const auto &cfg = gsEnv();
    if (cfg.clutDiag)
    {
        std::cerr << "[GT3-CLUT] request tbp=" << tex0.tbp0
                  << " psm=" << static_cast<unsigned>(tex0.psm)
                  << " cbp=" << tex0.cbp
                  << " cpsm=" << static_cast<unsigned>(tex0.cpsm)
                  << " csm=" << static_cast<unsigned>(tex0.csm)
                  << " csa=" << static_cast<unsigned>(tex0.csa)
                  << " cld=" << static_cast<unsigned>(tex0.cld)
                  << " slot0=" << m_clutCbp[0]
                  << " slot1=" << m_clutCbp[1] << "\n";
    }

    switch (tex0.cld)
    {
    case 0u:
    case 6u:
    case 7u:
        return;
    case 1u:
        break;
    case 2u:
        m_clutCbp[0] = tex0.cbp;
        break;
    case 3u:
        m_clutCbp[1] = tex0.cbp;
        break;
    case 4u:
        if (m_clutCbp[0] == tex0.cbp)
            return;
        m_clutCbp[0] = tex0.cbp;
        break;
    case 5u:
        if (m_clutCbp[1] == tex0.cbp)
            return;
        m_clutCbp[1] = tex0.cbp;
        break;
    default:
        return;
    }

    if (cfg.clutDiag)
        std::cerr << "[GT3-CLUT] load psm=" << static_cast<unsigned>(tex0.psm)
                  << " cbp=" << tex0.cbp << " csa=" << static_cast<unsigned>(tex0.csa) << "\n";

    if (cfg.eagerCacheInvalidate)
        m_texturePageCache.Invalidate();
    LoadClutUnlocked(tex0, texclut);
}


void GSCpuBackend::LoadClutUnlocked(const GSTex0Reg &tex0, const GSTexClutReg &texclut)
{
    bool needFlushForClut = false;
    if (m_deferred && m_deferred->activeTargetValid)
    {
        if (tex0.csm != 0u)
        {
            needFlushForClut = true;
        }
        else
        {
            const uint32_t clutPage = tex0.cbp >> 5u;
            if (m_deferred->targetHasFbWrite)
            {
                uint32_t fbStart = 0u, fbEnd = 0u;
                computeFbPageRange(m_deferred->targetFbp, m_deferred->targetFbw, m_deferred->targetFpsm,
                                   m_deferred->fbWriteMinY, m_deferred->fbWriteMaxY, fbStart, fbEnd);
                needFlushForClut = pageInWrappedRange(clutPage, fbStart, fbEnd);
            }
            if (!needFlushForClut && m_deferred->targetHasZWrite)
            {
                uint32_t zStart = 0u, zEnd = 0u;
                computeFbPageRange(m_deferred->targetZbp, m_deferred->targetFbw, m_deferred->targetZpsm,
                                   m_deferred->zWriteMinY, m_deferred->zWriteMaxY, zStart, zEnd);
                needFlushForClut = pageInWrappedRange(clutPage, zStart, zEnd);
            }
        }
    }
    if (needFlushForClut)
        FlushDeferredUnlocked();
    const bool fourBit = isFourBitIndexedPsm(tex0.psm);
    const bool sixteenBit = tex0.cpsm == GS_PSM_CT16 || tex0.cpsm == GS_PSM_CT16S;
    const bool thirtyTwoBit = tex0.cpsm == GS_PSM_CT32 || tex0.cpsm == GS_PSM_CT24;
    if (!sixteenBit && !thirtyTwoBit)
        return;

    const auto &cfg = gsEnv();
    const uint32_t entryCount = fourBit ? 16u : 256u;
    const uint32_t csaMask = sixteenBit ? 0x1Fu : 0x0Fu;
    const uint32_t destinationBase = (static_cast<uint32_t>(tex0.csa) & csaMask) << 4u;

    // CSM1 T4 always reads the first 16 source colors and writes them into the
    // 16-entry temporary-CLUT bank selected by CSA. T8 reloads the suffix that
    // starts at CSA, matching the GS's bank-at-a-time CSM1 transfer.
    const bool loadCsm1Suffix = tex0.csm == 0u && thirtyTwoBit && !fourBit;
    const uint32_t firstEntry = loadCsm1Suffix ? destinationBase : 0u;
    const bool trackClutDiagnostics = cfg.clutDiag || cfg.textureContentDiag;
    std::array<bool, 32> touchedBanks{};

    for (uint32_t entry = firstEntry; entry < entryCount; ++entry)
    {
        uint32_t sourceX = 0u;
        uint32_t sourceY = 0u;
        uint32_t sourceWidth = 1u;

        const uint32_t vramEntry = entry;
        if (tex0.csm == 0u)
        {
            const uint32_t sourceIndex = swizzleClutIndexCSM1(vramEntry);
            sourceX = sourceIndex & 0x0Fu;
            sourceY = sourceIndex >> 4u;
        }
        else
        {
            sourceWidth = texclut.cbw != 0u ? static_cast<uint32_t>(texclut.cbw) : 1u;
            sourceX = (static_cast<uint32_t>(texclut.cou) << 4u) + vramEntry;
            sourceY = static_cast<uint32_t>(texclut.cov);
        }

        uint32_t raw = ReadTextureVramUnlocked(tex0.cpsm, tex0.cbp, sourceWidth, sourceX, sourceY);
        if (cfg.clutRaw && tex0.csm == 0u && m_vram)
        {
            const uint32_t word = fourBit ? vramEntry : swizzleClutIndexCSM1(vramEntry);
            const uint32_t bytesPer = sixteenBit ? 2u : 4u;
            const size_t offset = static_cast<size_t>(tex0.cbp) * 256u + static_cast<size_t>(word) * bytesPer;
            if (offset + bytesPer <= m_vramSize)
            {
                const uint8_t *p = reinterpret_cast<const uint8_t *>(m_vram) + offset;
                raw = sixteenBit ? static_cast<uint32_t>(p[0] | (p[1] << 8))
                                 : static_cast<uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24));
            }
        }
        const uint32_t destination = (loadCsm1Suffix ? entry : destinationBase + entry) &
                                     (sixteenBit ? 0x1FFu : 0x0FFu);
        touchedBanks[destination >> 4u] = true;
        if (sixteenBit)
        {
            m_clut[destination] = static_cast<uint16_t>(raw);
        }
        else
        {
            m_clut[destination] = static_cast<uint16_t>(raw & 0xFFFFu);
            m_clut[destination + 256u] = static_cast<uint16_t>(raw >> 16u);
        }
    }

    const uint64_t generation = ++m_clutLoadGeneration;
    if (trackClutDiagnostics)
    {
        for (uint32_t bank = 0u; bank < touchedBanks.size(); ++bank)
        {
            if (!touchedBanks[bank])
                continue;
            uint64_t hash = 1469598103934665603ull;
            for (uint32_t entry = 0u; entry < 16u; ++entry)
            {
                const uint32_t destination = ((bank << 4u) + entry) &
                                             (sixteenBit ? 0x1FFu : 0x0FFu);
                const uint32_t color = sixteenBit
                    ? static_cast<uint32_t>(m_clut[destination])
                    : static_cast<uint32_t>(m_clut[destination]) |
                          (static_cast<uint32_t>(m_clut[destination + 256u]) << 16u);
                hash ^= color;
                hash *= 1099511628211ull;
            }
            m_clutLastLoadCbp[bank] = tex0.cbp;
            m_clutLastLoadPsm[bank] = tex0.psm;
            m_clutLastLoadHash[bank] = hash;
            m_clutLastLoadGeneration[bank] = generation;

            if (cfg.clutDiag)
                std::cerr << "[GT3-CLUT] loaded bank=" << bank
                          << " source_cbp=" << tex0.cbp
                          << " source_psm=" << static_cast<unsigned>(tex0.psm)
                          << " generation=" << generation
                          << " hash=0x" << std::hex << hash << std::dec << "\n";
        }
    }
}

void GSCpuBackend::Flush()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (gsEnv().perfDiag && m_deferred && !m_deferred->prims.empty())
        ++t_gsPerf.flushReasonApi;
    FlushDeferredUnlocked();
}

void GSCpuBackend::TextureFlush()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_deferred)
    {
        m_texturePageCache.Invalidate();
        ++m_vramWriteGen;
        ++m_flatGlobalGen;
        return;
    }
    auto &d = *m_deferred;
    if (!d.prims.empty() && d.hasDirtyPagesPendingTexFlush)
    {
        bool dirtyOverlapsQueuedTex = false;
        for (size_t w = 0u; w < d.dirtyPagesPendingTexFlush.size(); ++w)
        {
            if ((d.dirtyPagesPendingTexFlush[w] & d.usedTexPages[w]) != 0ull)
            {
                dirtyOverlapsQueuedTex = true;
                break;
            }
        }
        if (dirtyOverlapsQueuedTex)
            FlushDeferredUnlocked();
    }
    d.consumeDirtyTexPages(m_texturePageCache, m_vramWriteGen, m_flatGlobalGen);
    if (!d.prims.empty())
        d.texFlushSawDeferred = true;
}

void GSCpuBackend::Sync(GSSyncReason)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (gsEnv().perfDiag && m_deferred && !m_deferred->prims.empty())
        ++t_gsPerf.flushReasonApi;
    FlushDeferredUnlocked();
}

uint32_t GSCpuBackend::ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    FlushDeferredUnlocked();
    return ReadVramUnlocked(psm, base, bw, x, y);
}

uint32_t GSCpuBackend::ReadVramUnlocked(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const
{
    if (!m_vram)
        return 0u;
    return m_readVramFuncs[psm & 0x3Fu](m_vram, base, bw, x, y);
}

uint32_t GSCpuBackend::ReadTextureVramUnlocked(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y)
{
    if (!m_vram)
        return 0u;

    return GSMem::ReadTexture(m_texturePageCache, m_vram, psm, base, bw, x, y);
}

void GSCpuBackend::WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    FlushDeferredUnlocked();
    WriteVramUnlocked(psm, base, bw, x, y, value);
    uint32_t startPage = 0u, pageCount = 0u;
    computeRectPageRange(base, bw, static_cast<uint8_t>(psm), x, y, 1u, 1u, startPage, pageCount);
    noteBackendVramPages(this, startPage, pageCount);
}

void GSCpuBackend::WriteVramUnlocked(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value)
{
    if (!m_vram)
        return;
    m_writeVramFuncs[psm & 0x3Fu](m_vram, base, bw, x, y, value);
    if (m_deferred)
    {
        uint32_t startPage = 0u, pageCount = 0u;
        computeRectPageRange(base, bw, static_cast<uint8_t>(psm), x, y, 1u, 1u, startPage, pageCount);
        m_deferred->markDirtyPageRange(startPage, pageCount);
    }
}

void GSCpuBackend::SnapshotVram(std::vector<uint8_t> &out) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    FlushDeferredUnlocked();
    if (!m_vram || m_vramSize == 0u)
    {
        out.clear();
        return;
    }
    out.resize(m_vramSize);
    std::memcpy(out.data(), m_vram, m_vramSize);
}

GSTransferSnapshot GSCpuBackend::GetTransferSnapshot() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    FlushDeferredUnlocked();
    GSTransferSnapshot result = m_transferState;
    result.localToHostPendingBytes = m_localToHostReadPos < m_localToHostBuffer.size()
                                         ? m_localToHostBuffer.size() - m_localToHostReadPos
                                         : 0u;
    return result;
}

void GSCpuBackend::DrawPrimitive(const GSPrimitiveBatch &batch)
{
    const GSDrawState &state = batch.state;
    const auto &ctx = state.context;
    const auto &cfg = gsEnv();
    if (cfg.passSummary)
    {
        static std::set<uint64_t> s_passKeys;
        const int ofx = ctx.xyoffset.ofx >> 4;
        const int ofy = ctx.xyoffset.ofy >> 4;
        int minX = 999999, minY = 999999, maxX = -999999, maxY = -999999;
        for (uint32_t i = 0; i < batch.vertexCount; ++i)
        {
            const int vx = static_cast<int>(batch.vertices[i].x) - ofx;
            const int vy = static_cast<int>(batch.vertices[i].y) - ofy;
            minX = std::min(minX, vx);
            maxX = std::max(maxX, vx);
            minY = std::min(minY, vy);
            maxY = std::max(maxY, vy);
        }
        uint64_t key = 1469598103934665603ull;
        auto mix = [&](uint64_t v) { key ^= v; key *= 1099511628211ull; };
        mix(ctx.frame.fbp);
        mix(ctx.frame.fbw);
        mix(ctx.frame.psm);
        mix(ctx.frame.fbmsk);
        mix(ctx.zbuf.zbp);
        mix(ctx.zbuf.psm);
        mix(ctx.zbuf.zmask);
        mix(state.prim.type);
        mix(state.prim.tme);
        mix(state.prim.ctxt);
        mix(ctx.scissor.x0);
        mix(ctx.scissor.y0);
        mix(ctx.scissor.x1);
        mix(ctx.scissor.y1);
        mix(ofx);
        mix(ofy);
        mix(ctx.test);
        mix(ctx.alpha);
        mix(state.colclamp);
        mix(state.dthe);
        mix(state.scanmsk);
        mix(state.prim.abe);
        mix(state.prim.tme ? ctx.tex0.psm : 0xFFu);
        if (state.prim.tme && (ctx.tex0.psm == 0u || ctx.tex0.psm == 1u || ctx.tex0.psm == 2u || ctx.tex0.psm == 27u || ctx.tex0.tbp0 < 8000u))
            mix(ctx.tex0.tbp0);
        if (s_passKeys.insert(key).second)
        {
            const uint64_t ev = s_diagEventSequence.fetch_add(1u, std::memory_order_relaxed);
            std::cerr << "[GT3-GS-PASS] ev=" << ev
                      << " ctxt=" << static_cast<unsigned>(state.prim.ctxt)
                      << " prim=" << static_cast<unsigned>(state.prim.type)
                      << " fbp=" << ctx.frame.fbp << "(blk=" << (ctx.frame.fbp * 32u) << ")"
                      << " fbw=" << static_cast<unsigned>(ctx.frame.fbw)
                      << " fpsm=" << static_cast<unsigned>(ctx.frame.psm)
                      << " fbmsk=0x" << std::hex << ctx.frame.fbmsk << std::dec
                      << " zbp=" << ctx.zbuf.zbp << "(blk=" << (ctx.zbuf.zbp * 32u) << ")"
                      << " zpsm=" << static_cast<unsigned>(ctx.zbuf.psm)
                      << " zmsk=" << static_cast<unsigned>(ctx.zbuf.zmask)
                      << " tme=" << static_cast<unsigned>(state.prim.tme)
                      << " fst=" << static_cast<unsigned>(state.prim.fst)
                      << " tex=" << ctx.tex0.tbp0 << ":" << static_cast<unsigned>(ctx.tex0.psm)
                      << " tbw=" << static_cast<unsigned>(ctx.tex0.tbw)
                      << " cbp=" << ctx.tex0.cbp << ":" << static_cast<unsigned>(ctx.tex0.cpsm)
                      << " cld=" << static_cast<unsigned>(ctx.tex0.cld)
                      << " scissor=" << ctx.scissor.x0 << "," << ctx.scissor.y0 << "-" << ctx.scissor.x1 << "," << ctx.scissor.y1
                      << " ofxy=" << ofx << "," << ofy
                      << " vbox=" << minX << "," << minY << "-" << maxX << "," << maxY
                      << " test=0x" << std::hex << ctx.test << " alpha=0x" << ctx.alpha
                      << " colclamp=0x" << state.colclamp
                      << " dthe=0x" << state.dthe
                      << " scanmsk=0x" << state.scanmsk << std::dec << "\n";
        }
        if (ctx.frame.fbp == 241u && ctx.frame.fbw == 10u)
        {
            static std::atomic<uint32_t> s_main241F1Count{0};
            static std::atomic<uint32_t> s_main241F2Count{0};
            const uint64_t curEv = s_diagEventSequence.load(std::memory_order_relaxed);
            const bool isFrame2 = curEv >= 476u;
            const uint32_t idx = isFrame2
                ? s_main241F2Count.fetch_add(1u, std::memory_order_relaxed)
                : s_main241F1Count.fetch_add(1u, std::memory_order_relaxed);
            const bool bigBox = (maxX - minX) >= 120 || (maxY - minY) >= 120;
            if (idx < 80u || (bigBox && idx < 400u))
            {
                const auto &v0 = batch.vertices[0];
                const auto &v1 = batch.vertices[1];
                const auto &v2 = batch.vertices[2];
                std::cerr << "[GT3-GS-241-MAIN] f=" << (isFrame2 ? 2 : 1) << " idx=" << idx
                          << " ev=" << curEv
                          << " prim=" << static_cast<unsigned>(state.prim.type)
                          << " tme=" << static_cast<unsigned>(state.prim.tme)
                          << " fst=" << static_cast<unsigned>(state.prim.fst)
                          << " abe=" << static_cast<unsigned>(state.prim.abe)
                          << " iip=" << static_cast<unsigned>(state.prim.iip)
                          << " fbmsk=0x" << std::hex << ctx.frame.fbmsk
                          << " test=0x" << ctx.test << " alpha=0x" << ctx.alpha
                          << " colclamp=0x" << state.colclamp
                          << " dthe=0x" << state.dthe
                          << " scanmsk=0x" << state.scanmsk << std::dec
                          << " zbp=" << ctx.zbuf.zbp << ":" << static_cast<unsigned>(ctx.zbuf.psm)
                          << " zmsk=" << static_cast<unsigned>(ctx.zbuf.zmask)
                          << " tex=" << ctx.tex0.tbp0 << ":" << static_cast<unsigned>(ctx.tex0.psm)
                          << " tbw=" << static_cast<unsigned>(ctx.tex0.tbw)
                          << " size=" << state.textureWidth << "x" << state.textureHeight
                          << " tfx=" << static_cast<unsigned>(ctx.tex0.tfx)
                          << " tcc=" << static_cast<unsigned>(ctx.tex0.tcc)
                          << " cbp=" << ctx.tex0.cbp << ":" << static_cast<unsigned>(ctx.tex0.cpsm)
                          << " csa=" << static_cast<unsigned>(ctx.tex0.csa)
                          << " cld=" << static_cast<unsigned>(ctx.tex0.cld)
                          << " vbox=" << minX << "," << minY << "-" << maxX << "," << maxY
                          << " v0=(" << (v0.x - ofx) << "," << (v0.y - ofy) << ",z=" << static_cast<uint32_t>(v0.z)
                          << ",stq=" << v0.s << "," << v0.t << "," << v0.q
                          << ",rgba=" << static_cast<unsigned>(v0.r) << "," << static_cast<unsigned>(v0.g) << "," << static_cast<unsigned>(v0.b) << "," << static_cast<unsigned>(v0.a) << ")"
                          << " v1=(" << (v1.x - ofx) << "," << (v1.y - ofy) << ",z=" << static_cast<uint32_t>(v1.z)
                          << ",stq=" << v1.s << "," << v1.t << "," << v1.q << ")"
                          << " v2=(" << (v2.x - ofx) << "," << (v2.y - ofy) << ",z=" << static_cast<uint32_t>(v2.z)
                          << ",stq=" << v2.s << "," << v2.t << "," << v2.q << ")";
                if (state.prim.tme && isFourBitIndexedPsm(ctx.tex0.psm))
                {
                    const bool sixteenBit = ctx.tex0.cpsm == GS_PSM_CT16 || ctx.tex0.cpsm == GS_PSM_CT16S;
                    const uint32_t base = (static_cast<uint32_t>(ctx.tex0.csa) & (sixteenBit ? 0x1Fu : 0x0Fu)) << 4u;
                    std::cerr << " clut4=" << std::hex;
                    for (uint32_t c = 0; c < 4u; ++c)
                    {
                        const uint32_t ci = (base + c) & (sixteenBit ? 0x1FFu : 0x0FFu);
                        const uint32_t col = sixteenBit
                            ? static_cast<uint32_t>(m_clut[ci])
                            : static_cast<uint32_t>(m_clut[ci]) | (static_cast<uint32_t>(m_clut[ci + 256u]) << 16u);
                        std::cerr << (c ? "," : "") << col;
                    }
                    std::cerr << " raw4=";
                    for (uint32_t c = 0; c < 4u; ++c)
                    {
                        const uint32_t vi = swizzleClutIndexCSM1(c);
                        const uint32_t rw = ReadVramUnlocked(ctx.tex0.cpsm, ctx.tex0.cbp, 1u, vi & 0x0Fu, vi >> 4u);
                        std::cerr << (c ? "," : "") << rw;
                    }
                    std::cerr << std::dec;
                }
                std::cerr << "\n";
            }
        }
    }
    if (cfg.textureContentDiag && ctx.frame.fbp == 241u && state.prim.tme &&
        (isFourBitIndexedPsm(ctx.tex0.psm) || isEightBitIndexedPsm(ctx.tex0.psm)))
    {
        static std::atomic<uint32_t> s_indexedCoordCount{0u};
        static std::atomic<uint32_t> s_targetIndexedCoordCount{0u};
        const int32_t coordOfx = ctx.xyoffset.ofx >> 4;
        const int32_t coordOfy = ctx.xyoffset.ofy >> 4;
        int32_t coordMinX = INT32_MAX, coordMinY = INT32_MAX;
        int32_t coordMaxX = INT32_MIN, coordMaxY = INT32_MIN;
        for (uint32_t vertex = 0u; vertex < batch.vertexCount; ++vertex)
        {
            coordMinX = std::min(coordMinX, static_cast<int32_t>(batch.vertices[vertex].x) - coordOfx);
            coordMinY = std::min(coordMinY, static_cast<int32_t>(batch.vertices[vertex].y) - coordOfy);
            coordMaxX = std::max(coordMaxX, static_cast<int32_t>(batch.vertices[vertex].x) - coordOfx);
            coordMaxY = std::max(coordMaxY, static_cast<int32_t>(batch.vertices[vertex].y) - coordOfy);
        }
        const bool largeIndexedPrimitive = (coordMaxX - coordMinX) >= 64 ||
                                           (coordMaxY - coordMinY) >= 32;
        if (largeIndexedPrimitive)
        {
            const bool targetCoordMaterial = ctx.tex0.tbp0 == 13357u ||
                                             ctx.tex0.tbp0 == 14504u ||
                                             ctx.tex0.tbp0 == 15328u;
            const uint32_t coordIndex = targetCoordMaterial
                ? s_targetIndexedCoordCount.fetch_add(1u, std::memory_order_relaxed)
                : s_indexedCoordCount.fetch_add(1u, std::memory_order_relaxed);
            const uint32_t coordLimit = targetCoordMaterial ? 192u : 512u;
            if (coordIndex < coordLimit)
            {
                const uint64_t clamp = ctx.clamp;
                const uint8_t wrapU = static_cast<uint8_t>(clamp & 0x3u);
                const uint8_t wrapV = static_cast<uint8_t>((clamp >> 2u) & 0x3u);
                const uint16_t minU = static_cast<uint16_t>((clamp >> 4u) & 0x3FFu);
                const uint16_t maxU = static_cast<uint16_t>((clamp >> 14u) & 0x3FFu);
                const uint16_t minV = static_cast<uint16_t>((clamp >> 24u) & 0x3FFu);
                const uint16_t maxV = static_cast<uint16_t>((clamp >> 34u) & 0x3FFu);
                std::cerr << "[GT3-GS-indexed-coords] target=" << static_cast<unsigned>(targetCoordMaterial)
                          << " n=" << coordIndex
                          << " tex=" << ctx.tex0.tbp0 << ':' << static_cast<unsigned>(ctx.tex0.psm)
                          << " tbw=" << static_cast<unsigned>(ctx.tex0.tbw)
                          << " size=" << state.textureWidth << 'x' << state.textureHeight
                          << " cbp=" << ctx.tex0.cbp << " fst=" << static_cast<unsigned>(state.prim.fst)
                          << " clamp=0x" << std::hex << clamp << std::dec
                          << " mode=" << static_cast<unsigned>(wrapU) << ',' << static_cast<unsigned>(wrapV)
                          << " region=" << minU << ',' << maxU << ',' << minV << ',' << maxV
                          << " box=" << coordMinX << ',' << coordMinY << '-' << coordMaxX << ',' << coordMaxY;
                const uint32_t loggedVertices = std::min<uint32_t>(batch.vertexCount, 3u);
                for (uint32_t vertex = 0u; vertex < loggedVertices; ++vertex)
                {
                    const auto &v = batch.vertices[vertex];
                    const int rawU = state.prim.fst
                        ? static_cast<int>(v.u) / 16
                        : static_cast<int>(v.s / fabsQ(v.q) * static_cast<float>(state.textureWidth));
                    const int rawV = state.prim.fst
                        ? static_cast<int>(v.v) / 16
                        : static_cast<int>(v.t / fabsQ(v.q) * static_cast<float>(state.textureHeight));
                    const int wrappedU = wrapTextureCoordinate(rawU, state.textureWidth, wrapU, minU, maxU);
                    const int wrappedV = wrapTextureCoordinate(rawV, state.textureHeight, wrapV, minV, maxV);
                    std::cerr << " v" << vertex << "=(stq=" << v.s << ',' << v.t << ',' << v.q
                              << " uv=" << v.u << ',' << v.v
                              << " raw=" << rawU << ',' << rawV
                              << " wrapped=" << wrappedU << ',' << wrappedV << ')';
                }
                std::cerr << "\n";
            }
        }

        static std::set<uint64_t> s_loggedChromaMaterials;
        const bool indexed4 = isFourBitIndexedPsm(ctx.tex0.psm);
        const uint32_t entryCount = indexed4 ? 16u : 256u;
        uint32_t paletteNonZero = 0u;
        uint32_t maxChroma = 0u;
        uint32_t maxColor = 0u;
        uint32_t maxIndex = 0u;
        uint32_t maxVertex = 0u;
        const uint32_t vertexCount = std::min<uint32_t>(batch.vertexCount, 3u);
        for (uint32_t index = 0u; index < entryCount; ++index)
        {
            const uint32_t texel = LookupCLUT(state, static_cast<uint8_t>(index),
                                              ctx.tex0.cpsm, ctx.tex0.csm,
                                              ctx.tex0.csa, ctx.tex0.psm);
            paletteNonZero += (texel & 0x00FFFFFFu) != 0u ? 1u : 0u;
            const uint8_t tr = static_cast<uint8_t>(texel & 0xFFu);
            const uint8_t tg = static_cast<uint8_t>((texel >> 8u) & 0xFFu);
            const uint8_t tb = static_cast<uint8_t>((texel >> 16u) & 0xFFu);
            const uint8_t ta = static_cast<uint8_t>(texel >> 24u);
            for (uint32_t vertex = 0u; vertex < vertexCount; ++vertex)
            {
                const auto &v = batch.vertices[vertex];
                const auto combined = combineTexture(ctx.tex0, v.r, v.g, v.b, v.a,
                                                     tr, tg, tb, ta);
                const uint32_t lo = std::min<uint32_t>({combined.r, combined.g, combined.b});
                const uint32_t hi = std::max<uint32_t>({combined.r, combined.g, combined.b});
                if (hi - lo > maxChroma)
                {
                    maxChroma = hi - lo;
                    maxColor = static_cast<uint32_t>(combined.r) |
                               (static_cast<uint32_t>(combined.g) << 8u) |
                               (static_cast<uint32_t>(combined.b) << 16u) |
                               (static_cast<uint32_t>(combined.a) << 24u);
                    maxIndex = index;
                    maxVertex = vertex;
                }
            }
        }

        uint64_t materialKey = static_cast<uint64_t>(ctx.tex0.tbp0) |
                               (static_cast<uint64_t>(ctx.tex0.cbp) << 14u) |
                               (static_cast<uint64_t>(ctx.tex0.csa) << 28u) |
                               (static_cast<uint64_t>(ctx.tex0.psm) << 34u) |
                               (static_cast<uint64_t>(ctx.tex0.tfx) << 40u);
        if (paletteNonZero != 0u && maxChroma >= 24u &&
            s_loggedChromaMaterials.insert(materialKey).second)
        {
            const int32_t ofx = ctx.xyoffset.ofx >> 4;
            const int32_t ofy = ctx.xyoffset.ofy >> 4;
            int32_t minX = INT32_MAX, minY = INT32_MAX;
            int32_t maxX = INT32_MIN, maxY = INT32_MIN;
            for (uint32_t vertex = 0u; vertex < batch.vertexCount; ++vertex)
            {
                minX = std::min(minX, static_cast<int32_t>(batch.vertices[vertex].x) - ofx);
                minY = std::min(minY, static_cast<int32_t>(batch.vertices[vertex].y) - ofy);
                maxX = std::max(maxX, static_cast<int32_t>(batch.vertices[vertex].x) - ofx);
                maxY = std::max(maxY, static_cast<int32_t>(batch.vertices[vertex].y) - ofy);
            }
            std::cerr << "[GT3-GS-chroma-material] tex=" << ctx.tex0.tbp0
                      << ':' << static_cast<unsigned>(ctx.tex0.psm)
                      << " tbw=" << static_cast<unsigned>(ctx.tex0.tbw)
                      << " size=" << state.textureWidth << 'x' << state.textureHeight
                      << " cbp=" << ctx.tex0.cbp
                      << " csa=" << static_cast<unsigned>(ctx.tex0.csa)
                      << " tfx=" << static_cast<unsigned>(ctx.tex0.tfx)
                      << " max_chroma=" << maxChroma
                      << " color=0x" << std::hex << maxColor << std::dec
                      << " index=" << maxIndex << " vertex=" << maxVertex
                      << " box=" << minX << ',' << minY << '-' << maxX << ',' << maxY;
            for (uint32_t vertex = 0u; vertex < vertexCount; ++vertex)
            {
                const auto &v = batch.vertices[vertex];
                std::cerr << " v" << vertex << "="
                          << static_cast<unsigned>(v.r) << ','
                          << static_cast<unsigned>(v.g) << ','
                          << static_cast<unsigned>(v.b) << ','
                          << static_cast<unsigned>(v.a);
            }
            std::cerr << "\n";
        }
    }
    if (cfg.textureContentDiag && ctx.frame.fbp == 241u && ctx.tex0.psm == GS_PSM_T4)
    {
        struct TargetTexture4
        {
            uint32_t tbp;
            uint32_t cbp;
            uint8_t csa;
        };
        static constexpr std::array<TargetTexture4, 5> s_targets{{
            {13494u, 13467u, 2u},
            {13579u, 13471u, 0u},
            {13701u, 13683u, 6u},
            {13782u, 13675u, 0u},
            {14022u, 14035u, 0u},
        }};
        static std::atomic<uint32_t> s_dumpedTargetTextures{0u};

        for (uint32_t target = 0u; target < s_targets.size(); ++target)
        {
            const auto &wanted = s_targets[target];
            const uint32_t targetBit = 1u << target;
            if (ctx.tex0.tbp0 != wanted.tbp || ctx.tex0.cbp != wanted.cbp ||
                ctx.tex0.csa != wanted.csa ||
                (s_dumpedTargetTextures.load(std::memory_order_relaxed) & targetBit) != 0u)
                continue;

            const bool clut16 = ctx.tex0.cpsm == GS_PSM_CT16 || ctx.tex0.cpsm == GS_PSM_CT16S;
            const uint32_t clutBase = (static_cast<uint32_t>(ctx.tex0.csa) &
                                       (clut16 ? 0x1Fu : 0x0Fu)) << 4u;
            std::array<uint32_t, 16> palette{};
            uint32_t clutNonZero = 0u;
            for (uint32_t index = 0u; index < palette.size(); ++index)
            {
                const uint32_t ci = (clutBase + index) & (clut16 ? 0x1FFu : 0x0FFu);
                const uint32_t raw = clut16
                    ? static_cast<uint32_t>(m_clut[ci])
                    : static_cast<uint32_t>(m_clut[ci]) |
                          (static_cast<uint32_t>(m_clut[ci + 256u]) << 16u);
                palette[index] = clut16 ? Rgba5551ToRgba8888(static_cast<uint16_t>(raw)) : raw;
                clutNonZero += raw != 0u ? 1u : 0u;
            }
            if (clutNonZero == 0u)
                continue;

            uint32_t textureNonZero = 0u;
            for (uint32_t y = 0u; y < state.textureHeight; ++y)
            {
                for (uint32_t x = 0u; x < state.textureWidth; ++x)
                {
                    textureNonZero += (ReadTextureVramUnlocked(
                        ctx.tex0.psm, ctx.tex0.tbp0, ctx.tex0.tbw, x, y) & 0x0Fu) != 0u ? 1u : 0u;
                }
            }
            if (textureNonZero == 0u)
                continue;

            if ((s_dumpedTargetTextures.fetch_or(targetBit, std::memory_order_relaxed) & targetBit) != 0u)
                continue;

            char filename[160];
            std::snprintf(filename, sizeof(filename),
                          "E:/GT3-Nativo/logs/texture4-%u-clut-%u-csa-%u.ppm",
                          ctx.tex0.tbp0, ctx.tex0.cbp, static_cast<unsigned>(ctx.tex0.csa));
            FILE *dump = std::fopen(filename, "wb");
            if (!dump)
                continue;
            std::fprintf(dump, "P6\n%u %u\n255\n", state.textureWidth, state.textureHeight);
            for (uint32_t y = 0u; y < state.textureHeight; ++y)
            {
                for (uint32_t x = 0u; x < state.textureWidth; ++x)
                {
                    const uint32_t index = ReadTextureVramUnlocked(
                        ctx.tex0.psm, ctx.tex0.tbp0, ctx.tex0.tbw, x, y) & 0x0Fu;
                    const uint32_t color = palette[index];
                    const uint8_t rgb[3] = {
                        static_cast<uint8_t>(color & 0xFFu),
                        static_cast<uint8_t>((color >> 8u) & 0xFFu),
                        static_cast<uint8_t>((color >> 16u) & 0xFFu),
                    };
                    std::fwrite(rgb, 1u, sizeof(rgb), dump);
                }
            }
            std::fclose(dump);
            std::cerr << "[GT3-GS-texture4-dump] path=" << filename
                      << " size=" << state.textureWidth << 'x' << state.textureHeight
                      << " texture_nonzero=" << textureNonZero
                      << " clut_nonzero=" << clutNonZero
                      << " generation=" << m_clutLastLoadGeneration[clutBase >> 4u]
                      << " tfx=" << static_cast<unsigned>(ctx.tex0.tfx)
                      << " tcc=" << static_cast<unsigned>(ctx.tex0.tcc)
                      << " fst=" << static_cast<unsigned>(state.prim.fst)
                      << " iip=" << static_cast<unsigned>(state.prim.iip)
                      << " abe=" << static_cast<unsigned>(state.prim.abe);
            const uint32_t loggedVertices = std::min<uint32_t>(batch.vertexCount, 3u);
            for (uint32_t vertex = 0u; vertex < loggedVertices; ++vertex)
            {
                const auto &v = batch.vertices[vertex];
                std::cerr << " v" << vertex << "=(rgba="
                          << static_cast<unsigned>(v.r) << ','
                          << static_cast<unsigned>(v.g) << ','
                          << static_cast<unsigned>(v.b) << ','
                          << static_cast<unsigned>(v.a)
                          << " stq=" << v.s << ',' << v.t << ',' << v.q << ')';
            }
            std::cerr << " palette=[";
            for (uint32_t pi = 0u; pi < 16u; ++pi)
                std::cerr << "0x" << std::hex << palette[pi] << std::dec << (pi + 1u < 16u ? "," : "");
            std::cerr << "]\n";
        }
    }
    if (cfg.textureContentDiag && ctx.frame.fbp == 241u && ctx.tex0.psm == GS_PSM_T8)
    {
        struct TargetTexture8
        {
            uint32_t tbp;
            uint32_t cbp;
        };
        static constexpr std::array<TargetTexture8, 3> s_targets{{
            {15328u, 15592u},
            {14504u, 14244u},
            {13357u, 13349u},
        }};
        static std::atomic<uint32_t> s_dumpedTargetTextures{0u};

        for (uint32_t target = 0u; target < s_targets.size(); ++target)
        {
            const auto &wanted = s_targets[target];
            const uint32_t targetBit = 1u << target;
            if (ctx.tex0.tbp0 != wanted.tbp || ctx.tex0.cbp != wanted.cbp ||
                (s_dumpedTargetTextures.load(std::memory_order_relaxed) & targetBit) != 0u)
                continue;

            const bool clut16 = ctx.tex0.cpsm == GS_PSM_CT16 || ctx.tex0.cpsm == GS_PSM_CT16S;
            std::array<uint32_t, 256> palette{};
            std::array<uint32_t, 256> directPalette{};
            uint32_t clutNonZero = 0u;
            uint32_t directClutNonZero = 0u;
            uint32_t clutMismatches = 0u;
            uint64_t cachedClutHash = 1469598103934665603ull;
            uint64_t directClutHash = 1469598103934665603ull;
            for (uint32_t index = 0u; index < palette.size(); ++index)
            {
                const uint32_t ci = index & (clut16 ? 0x1FFu : 0x0FFu);
                const uint32_t raw = clut16
                    ? static_cast<uint32_t>(m_clut[ci])
                    : static_cast<uint32_t>(m_clut[ci]) |
                          (static_cast<uint32_t>(m_clut[ci + 256u]) << 16u);
                const uint32_t sourceIndex = ctx.tex0.csm == 0u
                    ? swizzleClutIndexCSM1(index)
                    : index;
                const uint32_t directRaw = ReadVramUnlocked(
                    ctx.tex0.cpsm, ctx.tex0.cbp, 1u,
                    sourceIndex & 0x0Fu, sourceIndex >> 4u);
                palette[index] = clut16 ? Rgba5551ToRgba8888(static_cast<uint16_t>(raw)) : raw;
                directPalette[index] = clut16
                    ? Rgba5551ToRgba8888(static_cast<uint16_t>(directRaw))
                    : directRaw;
                clutNonZero += raw != 0u ? 1u : 0u;
                directClutNonZero += directRaw != 0u ? 1u : 0u;
                clutMismatches += raw != directRaw ? 1u : 0u;
                cachedClutHash = (cachedClutHash ^ raw) * 1099511628211ull;
                directClutHash = (directClutHash ^ directRaw) * 1099511628211ull;
            }
            if (clutNonZero == 0u)
                continue;

            uint32_t textureNonZero = 0u;
            for (uint32_t y = 0u; y < state.textureHeight; ++y)
            {
                for (uint32_t x = 0u; x < state.textureWidth; ++x)
                {
                    textureNonZero += (ReadTextureVramUnlocked(
                        ctx.tex0.psm, ctx.tex0.tbp0, ctx.tex0.tbw, x, y) & 0xFFu) != 0u ? 1u : 0u;
                }
            }
            if (textureNonZero == 0u)
                continue;

            if ((s_dumpedTargetTextures.fetch_or(targetBit, std::memory_order_relaxed) & targetBit) != 0u)
                continue;

            char filename[160];
            std::snprintf(filename, sizeof(filename),
                          "E:/GT3-Nativo/logs/texture8-%u-clut-%u.ppm",
                          ctx.tex0.tbp0, ctx.tex0.cbp);
            FILE *dump = std::fopen(filename, "wb");
            if (!dump)
                continue;
            std::fprintf(dump, "P6\n%u %u\n255\n", state.textureWidth, state.textureHeight);
            for (uint32_t y = 0u; y < state.textureHeight; ++y)
            {
                for (uint32_t x = 0u; x < state.textureWidth; ++x)
                {
                    const uint32_t index = ReadTextureVramUnlocked(
                        ctx.tex0.psm, ctx.tex0.tbp0, ctx.tex0.tbw, x, y) & 0xFFu;
                    const uint32_t color = palette[index];
                    const uint8_t rgb[3] = {
                        static_cast<uint8_t>(color & 0xFFu),
                        static_cast<uint8_t>((color >> 8u) & 0xFFu),
                        static_cast<uint8_t>((color >> 16u) & 0xFFu),
                    };
                    std::fwrite(rgb, 1u, sizeof(rgb), dump);
                }
            }
            std::fclose(dump);
            char directFilename[176];
            std::snprintf(directFilename, sizeof(directFilename),
                          "E:/GT3-Nativo/logs/texture8-%u-clut-%u-direct.ppm",
                          ctx.tex0.tbp0, ctx.tex0.cbp);
            if (FILE *directDump = std::fopen(directFilename, "wb"))
            {
                std::fprintf(directDump, "P6\n%u %u\n255\n", state.textureWidth, state.textureHeight);
                for (uint32_t y = 0u; y < state.textureHeight; ++y)
                {
                    for (uint32_t x = 0u; x < state.textureWidth; ++x)
                    {
                        const uint32_t index = ReadTextureVramUnlocked(
                            ctx.tex0.psm, ctx.tex0.tbp0, ctx.tex0.tbw, x, y) & 0xFFu;
                        const uint32_t color = directPalette[index];
                        const uint8_t rgb[3] = {
                            static_cast<uint8_t>(color & 0xFFu),
                            static_cast<uint8_t>((color >> 8u) & 0xFFu),
                            static_cast<uint8_t>((color >> 16u) & 0xFFu),
                        };
                        std::fwrite(rgb, 1u, sizeof(rgb), directDump);
                    }
                }
                std::fclose(directDump);
            }
            std::cerr << "[GT3-GS-texture8-target-dump] path=" << filename
                      << " size=" << state.textureWidth << 'x' << state.textureHeight
                      << " texture_nonzero=" << textureNonZero
                      << " clut_nonzero=" << clutNonZero
                      << " direct_clut_nonzero=" << directClutNonZero
                      << " clut_mismatch=" << clutMismatches
                      << " cached_hash=0x" << std::hex << cachedClutHash
                      << " direct_hash=0x" << directClutHash << std::dec
                      << " generation=" << m_clutLastLoadGeneration[0]
                      << " loaded_cbp=" << m_clutLastLoadCbp[0]
                      << " cld=" << static_cast<unsigned>(ctx.tex0.cld)
                      << " csm=" << static_cast<unsigned>(ctx.tex0.csm)
                      << " tfx=" << static_cast<unsigned>(ctx.tex0.tfx)
                      << " tcc=" << static_cast<unsigned>(ctx.tex0.tcc) << "\n";
        }
    }
    if (cfg.textureContentDiag && ctx.frame.fbp == 241u &&
        isFourBitIndexedPsm(ctx.tex0.psm))
    {
        static std::atomic<uint32_t> s_textureContentCount{0};
        const uint32_t n = s_textureContentCount.fetch_add(1u, std::memory_order_relaxed);
        if (n < 24u || (n < 200000u && (n % 2048u) == 0u))
        {
            const uint32_t sampleW = std::min<uint32_t>(state.textureWidth, 64u);
            const uint32_t sampleH = std::min<uint32_t>(state.textureHeight, 64u);
            uint32_t indexMask = 0u;
            uint64_t hash = 1469598103934665603ull;
            uint32_t nonZero = 0u;
            uint32_t cacheDirectMismatches = 0u;
            uint32_t manualDirectMismatches = 0u;
            for (uint32_t y = 0; y < sampleH; ++y)
            {
                for (uint32_t x = 0; x < sampleW; ++x)
                {
                    const uint32_t index = ReadTextureVramUnlocked(ctx.tex0.psm, ctx.tex0.tbp0, ctx.tex0.tbw, x, y) & 0x0Fu;
                    const uint32_t directIndex = ReadVramUnlocked(ctx.tex0.psm, ctx.tex0.tbp0,
                                                                  ctx.tex0.tbw, x, y) & 0x0Fu;
                    cacheDirectMismatches += index != directIndex ? 1u : 0u;
                    if (ctx.tex0.psm == GS_PSM_T4 && m_vram && m_vramSize != 0u)
                    {
                        const uint32_t nibbleAddress = GSPSMT4::addrPSMT4(ctx.tex0.tbp0,
                                                                         ctx.tex0.tbw, x, y);
                        const uint32_t byteAddress = (nibbleAddress >> 1u) % m_vramSize;
                        const uint32_t manualIndex =
                            (m_vram[byteAddress] >> ((nibbleAddress & 1u) * 4u)) & 0x0Fu;
                        manualDirectMismatches += directIndex != manualIndex ? 1u : 0u;
                    }
                    indexMask |= 1u << index;
                    nonZero += index != 0u ? 1u : 0u;
                    hash ^= index;
                    hash *= 1099511628211ull;
                }
            }
            const bool clut16 = ctx.tex0.cpsm == GS_PSM_CT16 || ctx.tex0.cpsm == GS_PSM_CT16S;
            const uint32_t clutBank = static_cast<uint32_t>(ctx.tex0.csa) & (clut16 ? 0x1Fu : 0x0Fu);
            const uint32_t clutBase = clutBank << 4u;
            uint32_t clutNonZero = 0u;
            uint64_t clutHash = 1469598103934665603ull;
            uint32_t sourceClutNonZero = 0u;
            uint64_t sourceClutHash = 1469598103934665603ull;
            for (uint32_t i = 0; i < 16u; ++i)
            {
                const uint32_t ci = (clutBase + i) & (clut16 ? 0x1FFu : 0x0FFu);
                const uint32_t color = clut16
                    ? static_cast<uint32_t>(m_clut[ci])
                    : static_cast<uint32_t>(m_clut[ci]) | (static_cast<uint32_t>(m_clut[ci + 256u]) << 16u);
                clutNonZero += color != 0u ? 1u : 0u;
                clutHash ^= color;
                clutHash *= 1099511628211ull;
                if (ctx.tex0.csm == 0u)
                {
                    const uint32_t vi = swizzleClutIndexCSM1(i);
                    const uint32_t sourceColor = ReadVramUnlocked(ctx.tex0.cpsm, ctx.tex0.cbp, 1u,
                                                                  vi & 0x0Fu, vi >> 4u);
                    sourceClutNonZero += sourceColor != 0u ? 1u : 0u;
                    sourceClutHash ^= sourceColor;
                    sourceClutHash *= 1099511628211ull;
                }
            }
            std::cerr << "[GT3-GS-texture] n=" << n
                      << " event=" << s_diagEventSequence.load(std::memory_order_relaxed)
                      << " tbp=" << ctx.tex0.tbp0 << " tbw=" << static_cast<unsigned>(ctx.tex0.tbw)
                      << " size=" << state.textureWidth << "x" << state.textureHeight
                      << " sample=" << sampleW << "x" << sampleH
                      << " nonzero=" << nonZero << " mask=0x" << std::hex << indexMask
                      << " hash=0x" << hash << std::dec
                      << " cache_direct_mismatch=" << cacheDirectMismatches
                      << " manual_direct_mismatch=" << manualDirectMismatches
                      << " cbp=" << ctx.tex0.cbp << " csa=" << static_cast<unsigned>(ctx.tex0.csa)
                      << " clut_nonzero=" << clutNonZero << " clut_hash=0x" << std::hex << clutHash
                      << " loaded_cbp=" << std::dec << m_clutLastLoadCbp[clutBank]
                      << " loaded_psm=" << static_cast<unsigned>(m_clutLastLoadPsm[clutBank])
                      << " loaded_generation=" << m_clutLastLoadGeneration[clutBank]
                      << " loaded_hash=0x" << std::hex << m_clutLastLoadHash[clutBank]
                      << " source_clut_nonzero=" << std::dec << sourceClutNonZero
                      << " source_clut_hash=0x" << std::hex << sourceClutHash
                      << " tex1=0x" << ctx.tex1
                      << " miptbp1=0x" << ctx.miptbp1
                      << " miptbp2=0x" << ctx.miptbp2 << std::dec << "\n";
        }
    }
    if (cfg.textureContentDiag && ctx.frame.fbp == 241u && ctx.tex0.psm == GS_PSM_T8)
    {
        static std::atomic<uint32_t> s_texture8ContentCount{0u};
        static std::atomic<uint32_t> s_targetTexture8Count{0u};
        static std::atomic<uint64_t> s_targetTexture8Generation{~0ull};
        const uint32_t n = s_texture8ContentCount.fetch_add(1u, std::memory_order_relaxed);
        const bool targetTexture = ctx.tex0.tbp0 == 13344u && ctx.tex0.cbp == 13408u;
        const uint32_t targetN = targetTexture
            ? s_targetTexture8Count.fetch_add(1u, std::memory_order_relaxed)
            : 0u;
        const uint64_t generation = m_clutLastLoadGeneration[0];
        const uint64_t previousGeneration = targetTexture
            ? s_targetTexture8Generation.exchange(generation, std::memory_order_relaxed)
            : generation;
        const bool targetTransition = targetTexture && previousGeneration != generation;
        if (n < 24u || (n < 200000u && (n % 1024u) == 0u) ||
            (targetTexture && ((targetN % 16u) == 0u || targetTransition)))
        {
            const uint32_t sampleW = std::min<uint32_t>(state.textureWidth, 64u);
            const uint32_t sampleH = std::min<uint32_t>(state.textureHeight, 64u);
            std::array<uint64_t, 4> indexMask{};
            uint64_t textureHash = 1469598103934665603ull;
            uint32_t nonZero = 0u;
            uint32_t cacheDirectMismatches = 0u;
            uint32_t manualDirectMismatches = 0u;
            for (uint32_t y = 0u; y < sampleH; ++y)
            {
                for (uint32_t x = 0u; x < sampleW; ++x)
                {
                    const uint32_t index = ReadTextureVramUnlocked(
                        ctx.tex0.psm, ctx.tex0.tbp0, ctx.tex0.tbw, x, y) & 0xFFu;
                    const uint32_t directIndex = ReadVramUnlocked(
                        ctx.tex0.psm, ctx.tex0.tbp0, ctx.tex0.tbw, x, y) & 0xFFu;
                    cacheDirectMismatches += index != directIndex ? 1u : 0u;
                    if (m_vram && m_vramSize != 0u)
                    {
                        const uint32_t byteAddress = GSPSMT8::addrPSMT8(
                            ctx.tex0.tbp0, ctx.tex0.tbw, x, y) % m_vramSize;
                        manualDirectMismatches += directIndex != m_vram[byteAddress] ? 1u : 0u;
                    }
                    indexMask[index >> 6u] |= 1ull << (index & 63u);
                    nonZero += index != 0u ? 1u : 0u;
                    textureHash ^= index;
                    textureHash *= 1099511628211ull;
                }
            }

            const bool clut16 = ctx.tex0.cpsm == GS_PSM_CT16 || ctx.tex0.cpsm == GS_PSM_CT16S;
            const uint32_t clutEntries = clut16 ? 512u : 256u;
            uint32_t clutNonZero = 0u;
            uint64_t clutHash = 1469598103934665603ull;
            for (uint32_t i = 0u; i < clutEntries; ++i)
            {
                const uint32_t color = clut16
                    ? static_cast<uint32_t>(m_clut[i])
                    : static_cast<uint32_t>(m_clut[i]) |
                          (static_cast<uint32_t>(m_clut[i + 256u]) << 16u);
                clutNonZero += color != 0u ? 1u : 0u;
                clutHash ^= color;
                clutHash *= 1099511628211ull;
            }

            if (targetTransition && nonZero != 0u && clutNonZero != 0u)
            {
                static std::atomic<bool> s_targetTexture8Dumped{false};
                bool expected = false;
                if (s_targetTexture8Dumped.compare_exchange_strong(
                        expected, true, std::memory_order_relaxed))
                {
                    FILE *dump = std::fopen(
                        "E:/GT3-Nativo/logs/texture-13344-clut-13408.ppm", "wb");
                    if (dump)
                    {
                        std::fprintf(dump, "P6\n%u %u\n255\n",
                                     state.textureWidth, state.textureHeight);
                        for (uint32_t y = 0u; y < state.textureHeight; ++y)
                        {
                            for (uint32_t x = 0u; x < state.textureWidth; ++x)
                            {
                                const uint32_t index = ReadTextureVramUnlocked(
                                    ctx.tex0.psm, ctx.tex0.tbp0, ctx.tex0.tbw, x, y) & 0xFFu;
                                const uint32_t color = static_cast<uint32_t>(m_clut[index]) |
                                    (static_cast<uint32_t>(m_clut[index + 256u]) << 16u);
                                const uint8_t rgb[3] = {
                                    static_cast<uint8_t>(color & 0xFFu),
                                    static_cast<uint8_t>((color >> 8u) & 0xFFu),
                                    static_cast<uint8_t>((color >> 16u) & 0xFFu),
                                };
                                std::fwrite(rgb, 1u, sizeof(rgb), dump);
                            }
                        }
                        std::fclose(dump);
                        std::cerr << "[GT3-GS-texture8-dump] path="
                                  << "E:/GT3-Nativo/logs/texture-13344-clut-13408.ppm"
                                  << " size=" << state.textureWidth << 'x' << state.textureHeight
                                  << " generation=" << generation << "\n";
                    }
                }
            }

            std::cerr << "[GT3-GS-texture8] n=" << n
                      << " target_n=" << targetN
                      << " target_transition=" << targetTransition
                      << " tbp=" << ctx.tex0.tbp0
                      << " tbw=" << static_cast<unsigned>(ctx.tex0.tbw)
                      << " size=" << state.textureWidth << 'x' << state.textureHeight
                      << " sample=" << sampleW << 'x' << sampleH
                      << " nonzero=" << nonZero
                      << " masks=0x" << std::hex << indexMask[0] << ',' << indexMask[1]
                      << ',' << indexMask[2] << ',' << indexMask[3]
                      << " hash=0x" << textureHash << std::dec
                      << " cache_direct_mismatch=" << cacheDirectMismatches
                      << " manual_direct_mismatch=" << manualDirectMismatches
                      << " cbp=" << ctx.tex0.cbp
                      << " csa=" << static_cast<unsigned>(ctx.tex0.csa)
                      << " clut_nonzero=" << clutNonZero
                      << " clut_hash=0x" << std::hex << clutHash << std::dec
                      << " loaded_generation0=" << m_clutLastLoadGeneration[0]
                      << " loaded_generation15=" << m_clutLastLoadGeneration[15]
                      << " tfx=" << static_cast<unsigned>(ctx.tex0.tfx)
                      << " tcc=" << static_cast<unsigned>(ctx.tex0.tcc)
                      << " prim=" << static_cast<unsigned>(state.prim.type)
                      << " fst=" << static_cast<unsigned>(state.prim.fst)
                      << " iip=" << static_cast<unsigned>(state.prim.iip)
                      << " abe=" << static_cast<unsigned>(state.prim.abe)
                      << " clamp=0x" << std::hex << ctx.clamp
                      << " test=0x" << ctx.test
                      << " alpha=0x" << ctx.alpha
                      << " tex1=0x" << ctx.tex1 << std::dec;
            const uint32_t loggedVertices = std::min<uint32_t>(batch.vertexCount, 3u);
            for (uint32_t vertex = 0u; vertex < loggedVertices; ++vertex)
            {
                const auto &v = batch.vertices[vertex];
                std::cerr << " v" << vertex << "=(rgba="
                          << static_cast<unsigned>(v.r) << ','
                          << static_cast<unsigned>(v.g) << ','
                          << static_cast<unsigned>(v.b) << ','
                          << static_cast<unsigned>(v.a)
                          << " stq=" << v.s << ',' << v.t << ',' << v.q
                          << " uv=" << v.u << ',' << v.v << ')';
            }
            std::cerr << "\n";
        }
    }
    if (cfg.gsDiag)
    {
        static std::atomic<uint32_t> s_diagCount{0};
        const uint32_t n = s_diagCount.fetch_add(1u, std::memory_order_relaxed);
        if (n < 120u)
        {
            const auto &v = batch.vertices[0];
            std::cerr << "[GT3-GS-draw] n=" << n
                      << " type=" << static_cast<unsigned>(state.prim.type)
                      << " tme=" << state.prim.tme << " abe=" << state.prim.abe
                      << " ctxt=" << state.prim.ctxt << " fbp=" << ctx.frame.fbp
                      << " fbw=" << ctx.frame.fbw << " fpsm=" << static_cast<unsigned>(ctx.frame.psm)
                      << " tex=" << ctx.tex0.tbp0 << ":" << static_cast<unsigned>(ctx.tex0.psm)
                      << " tfx=" << static_cast<unsigned>(ctx.tex0.tfx)
                      << " tcc=" << static_cast<unsigned>(ctx.tex0.tcc)
                      << " cbp=" << ctx.tex0.cbp
                      << " alpha=0x" << std::hex << ctx.alpha << " test=0x" << ctx.test << std::dec
                      << " rgba=" << static_cast<unsigned>(v.r) << "," << static_cast<unsigned>(v.g)
                      << "," << static_cast<unsigned>(v.b) << "," << static_cast<unsigned>(v.a)
                      << " xy=" << v.x << "," << v.y
                      << " xy1=" << batch.vertices[1].x << "," << batch.vertices[1].y
                      << " offset=" << (ctx.xyoffset.ofx >> 4) << "," << (ctx.xyoffset.ofy >> 4)
                      << " uv=" << (v.u >> 4) << "," << (v.v >> 4)
                      << " uv1=" << (batch.vertices[1].u >> 4) << "," << (batch.vertices[1].v >> 4)
                      << " fst=" << state.prim.fst
                      << " stq=" << v.s << "," << v.t << "," << v.q
                      << " stq1=" << batch.vertices[1].s << "," << batch.vertices[1].t << "," << batch.vertices[1].q
                      << " clut=" << static_cast<unsigned>(ctx.tex0.cpsm) << "," << static_cast<unsigned>(ctx.tex0.csm)
                      << " size=" << state.textureWidth << "x" << state.textureHeight
                      << "\n";
        }
    }
    if (cfg.compositeDiag || cfg.raceDiag)
    {
        const auto &diagA = batch.vertices[0];
        const auto &diagB = batch.vertices[1];
        const auto &diagC = batch.vertices[2];
        const bool axisAlignedComposite =
            (std::fabs(diagA.x - diagB.x) < 0.001f || std::fabs(diagA.y - diagB.y) < 0.001f) &&
            (std::fabs(diagB.x - diagC.x) < 0.001f || std::fabs(diagB.y - diagC.y) < 0.001f);
        if (cfg.compositeDiag && ctx.frame.fbp == 160u &&
            state.prim.type == GS_PRIM_SPRITE)
        {
            static std::atomic<uint32_t> s_compositeDiagCount{0};
            const uint32_t n = s_compositeDiagCount.fetch_add(1u, std::memory_order_relaxed);
            if (n < 240u)
            {
                const auto &a = batch.vertices[0];
                const auto &b = batch.vertices[1];
                std::cerr << "[GT3-GS-composite] n=" << n
                          << " vertices=" << static_cast<unsigned>(batch.vertexCount)
                          << " fbp=" << ctx.frame.fbp
                          << " fbw=" << ctx.frame.fbw
                          << " fpsm=" << static_cast<unsigned>(ctx.frame.psm)
                          << " fbmsk=0x" << std::hex << ctx.frame.fbmsk
                          << " tex=" << std::dec << ctx.tex0.tbp0 << ":" << static_cast<unsigned>(ctx.tex0.psm)
                          << " tbw=" << static_cast<unsigned>(ctx.tex0.tbw)
                          << " size=" << state.textureWidth << "x" << state.textureHeight
                          << " tfx=" << static_cast<unsigned>(ctx.tex0.tfx)
                          << " tcc=" << static_cast<unsigned>(ctx.tex0.tcc)
                          << " fst=" << state.prim.fst
                          << " abe=" << state.prim.abe
                          << " linear=" << state.linearFilter
                          << " xy=" << a.x << "," << a.y << ";" << b.x << "," << b.y
                          << " uv=" << (a.u >> 4) << "," << (a.v >> 4) << ";"
                          << (b.u >> 4) << "," << (b.v >> 4)
                          << " stq=" << a.s << "," << a.t << "," << a.q << ";"
                          << b.s << "," << b.t << "," << b.q
                          << " offset=" << (ctx.xyoffset.ofx >> 4) << "," << (ctx.xyoffset.ofy >> 4)
                          << " scissor=" << ctx.scissor.x0 << "," << ctx.scissor.y0 << "-"
                          << ctx.scissor.x1 << "," << ctx.scissor.y1
                          << " alpha=0x" << std::hex << ctx.alpha
                          << " test=0x" << ctx.test
                          << " clamp=0x" << ctx.clamp
                          << " tex1=0x" << ctx.tex1
                          << std::dec << " axis=" << axisAlignedComposite << "\n";
            }
        }
        if (cfg.raceDiag && ctx.frame.fbp == cfg.raceDiagFbp && state.prim.tme && !axisAlignedComposite)
        {
            static std::atomic<uint32_t> s_raceDiagCount{0};
            const uint32_t n = s_raceDiagCount.fetch_add(1u, std::memory_order_relaxed);
            if (n < 160u)
            {
                const auto &a = diagA;
                const auto &b = diagB;
                const auto &c = diagC;
                std::cerr << "[GT3-GS-race] n=" << n
                          << " type=" << static_cast<unsigned>(state.prim.type)
                          << " fst=" << state.prim.fst
                          << " tex=" << ctx.tex0.tbp0 << ":" << static_cast<unsigned>(ctx.tex0.psm)
                          << " tbw=" << static_cast<unsigned>(ctx.tex0.tbw)
                          << " clut=" << ctx.tex0.cbp << ":" << static_cast<unsigned>(ctx.tex0.cpsm)
                          << " csm=" << static_cast<unsigned>(ctx.tex0.csm)
                          << " csa=" << static_cast<unsigned>(ctx.tex0.csa)
                          << " cld=" << static_cast<unsigned>(ctx.tex0.cld)
                          << " size=" << state.textureWidth << "x" << state.textureHeight
                          << " xy=" << a.x << "," << a.y << ";" << b.x << "," << b.y << ";" << c.x << "," << c.y
                          << " uv=" << a.u << "," << a.v << ";" << b.u << "," << b.v << ";" << c.u << "," << c.v
                          << " stq=" << a.s << "," << a.t << "," << a.q
                          << ";" << b.s << "," << b.t << "," << b.q
                          << ";" << c.s << "," << c.t << "," << c.q << "\n";
            }
        }
    }
    PS2_IF_AGRESSIVE_LOGS({
        const uint32_t primitiveIndex = s_debugPrimitiveCount.fetch_add(1u, std::memory_order_relaxed);
        if (primitiveIndex < 64u)
        {
            std::cout << "[gs:prim] idx=" << primitiveIndex
                      << " type=" << static_cast<uint32_t>(state.prim.type)
                      << " tme=" << static_cast<uint32_t>(state.prim.tme)
                      << " abe=" << static_cast<uint32_t>(state.prim.abe)
                      << " fst=" << static_cast<uint32_t>(state.prim.fst)
                      << " ctxt=" << static_cast<uint32_t>(state.prim.ctxt)
                      << " fbp=" << ctx.frame.fbp
                      << " fbw=" << ctx.frame.fbw
                      << " psm=0x" << std::hex << static_cast<uint32_t>(ctx.frame.psm) << std::dec
                      << " tex0=("
                      << "tbp0=" << ctx.tex0.tbp0
                      << " tbw=" << static_cast<uint32_t>(ctx.tex0.tbw)
                      << " psm=0x" << std::hex << static_cast<uint32_t>(ctx.tex0.psm) << std::dec
                      << " tw=" << static_cast<uint32_t>(ctx.tex0.tw)
                      << " th=" << static_cast<uint32_t>(ctx.tex0.th)
                      << " tcc=" << static_cast<uint32_t>(ctx.tex0.tcc)
                      << " tfx=" << static_cast<uint32_t>(ctx.tex0.tfx)
                      << " cbp=" << ctx.tex0.cbp
                      << " cpsm=0x" << std::hex << static_cast<uint32_t>(ctx.tex0.cpsm) << std::dec
                      << " csm=" << static_cast<uint32_t>(ctx.tex0.csm)
                      << " csa=" << static_cast<uint32_t>(ctx.tex0.csa)
                      << ")"
                      << " texclut=("
                      << "cbw=" << static_cast<uint32_t>(state.texclut.cbw)
                      << " cou=" << static_cast<uint32_t>(state.texclut.cou)
                      << " cov=" << state.texclut.cov
                      << ")"
                      << " ofx=" << (ctx.xyoffset.ofx >> 4)
                      << " ofy=" << (ctx.xyoffset.ofy >> 4)
                      << " scissor=(" << ctx.scissor.x0
                      << "," << ctx.scissor.y0
                      << ")-(" << ctx.scissor.x1
                      << "," << ctx.scissor.y1 << ")"
                      << " test=0x" << std::hex << ctx.test
                      << " alpha=0x" << ctx.alpha
                      << std::dec
                      << " v0=(" << batch.vertices[0].x << "," << batch.vertices[0].y << ")"
                      << " uv0=(" << (batch.vertices[0].u >> 4) << "," << (batch.vertices[0].v >> 4) << ")"
                      << " stq0=(" << batch.vertices[0].s << "," << batch.vertices[0].t << "," << batch.vertices[0].q << ")"
                      << " v1=(" << batch.vertices[1].x << "," << batch.vertices[1].y << ")"
                      << " uv1=(" << (batch.vertices[1].u >> 4) << "," << (batch.vertices[1].v >> 4) << ")"
                      << " stq1=(" << batch.vertices[1].s << "," << batch.vertices[1].t << "," << batch.vertices[1].q << ")"
                      << " v2=(" << batch.vertices[2].x << "," << batch.vertices[2].y << ")"
                      << " uv2=(" << (batch.vertices[2].u >> 4) << "," << (batch.vertices[2].v >> 4) << ")"
                      << " stq2=(" << batch.vertices[2].s << "," << batch.vertices[2].t << "," << batch.vertices[2].q << ")"
                      << " rgba0=(" << static_cast<uint32_t>(batch.vertices[0].r) << ","
                      << static_cast<uint32_t>(batch.vertices[0].g) << ","
                      << static_cast<uint32_t>(batch.vertices[0].b) << ","
                      << static_cast<uint32_t>(batch.vertices[0].a) << ")"
                      << " rgba1=(" << static_cast<uint32_t>(batch.vertices[1].r) << ","
                      << static_cast<uint32_t>(batch.vertices[1].g) << ","
                      << static_cast<uint32_t>(batch.vertices[1].b) << ","
                      << static_cast<uint32_t>(batch.vertices[1].a) << ")"
                      << " rgba2=(" << static_cast<uint32_t>(batch.vertices[2].r) << ","
                      << static_cast<uint32_t>(batch.vertices[2].g) << ","
                      << static_cast<uint32_t>(batch.vertices[2].b) << ","
                      << static_cast<uint32_t>(batch.vertices[2].a) << ")"
                      << std::endl;
        }
    });

    PS2_IF_AGRESSIVE_LOGS({
        if ((state.prim.ctxt != 0u || ctx.frame.fbp == 150u) &&
            s_debugContext1PrimitiveCount.fetch_add(1u, std::memory_order_relaxed) < 32u)
        {
            std::cout << "[gs:copy-prim]"
                      << " type=" << static_cast<uint32_t>(state.prim.type)
                      << " tme=" << static_cast<uint32_t>(state.prim.tme)
                      << " abe=" << static_cast<uint32_t>(state.prim.abe)
                      << " fst=" << static_cast<uint32_t>(state.prim.fst)
                      << " ctxt=" << static_cast<uint32_t>(state.prim.ctxt)
                      << " fbp=" << ctx.frame.fbp
                      << " fbw=" << ctx.frame.fbw
                      << " psm=0x" << std::hex << static_cast<uint32_t>(ctx.frame.psm) << std::dec
                      << " tex0=("
                      << "tbp0=" << ctx.tex0.tbp0
                      << " tbw=" << static_cast<uint32_t>(ctx.tex0.tbw)
                      << " psm=0x" << std::hex << static_cast<uint32_t>(ctx.tex0.psm) << std::dec
                      << " tcc=" << static_cast<uint32_t>(ctx.tex0.tcc)
                      << " tfx=" << static_cast<uint32_t>(ctx.tex0.tfx)
                      << " cbp=" << ctx.tex0.cbp
                      << " cpsm=0x" << std::hex << static_cast<uint32_t>(ctx.tex0.cpsm) << std::dec
                      << " csm=" << static_cast<uint32_t>(ctx.tex0.csm)
                      << " csa=" << static_cast<uint32_t>(ctx.tex0.csa)
                      << ")"
                      << " texclut=("
                      << "cbw=" << static_cast<uint32_t>(state.texclut.cbw)
                      << " cou=" << static_cast<uint32_t>(state.texclut.cou)
                      << " cov=" << state.texclut.cov
                      << ")"
                      << " ofx=" << (ctx.xyoffset.ofx >> 4)
                      << " ofy=" << (ctx.xyoffset.ofy >> 4)
                      << " scissor=(" << ctx.scissor.x0
                      << "," << ctx.scissor.y0
                      << ")-(" << ctx.scissor.x1
                      << "," << ctx.scissor.y1 << ")"
                      << " test=0x" << std::hex << ctx.test
                      << " alpha=0x" << ctx.alpha
                      << std::dec << std::endl;
        }
    });

    const auto perfStart = cfg.perfDiag ? std::chrono::steady_clock::now()
                                        : std::chrono::steady_clock::time_point{};
    if (cfg.perfDiag)
        t_gsPerfFlushNsInSubmit = 0u;
    const bool isTriPrim = (state.prim.type == GS_PRIM_TRIANGLE ||
                            state.prim.type == GS_PRIM_TRISTRIP ||
                            state.prim.type == GS_PRIM_TRIFAN);
    const bool isSpritePrim = (state.prim.type == GS_PRIM_SPRITE);
    const bool diagFlagsActive =
        cfg.passSummary || cfg.targetMaterialDiag || cfg.raceTopDiag ||
        (cfg.textureContentDiag && ctx.frame.fbp == 241u) ||
        (s_activeRaceHudSlot != nullptr);

    bool handledDeferred = false;
    if (!diagFlagsActive && m_packetDepth > 0u && m_deferred && (isTriPrim || isSpritePrim) &&
        ((isTriPrim && batch.vertexCount >= 3u) || (isSpritePrim && batch.vertexCount >= 2u)))
    {
        auto &d = *m_deferred;
        const bool sameLastState =
            d.activeTargetValid && !d.states.empty() &&
            d.states.back().tgt.vram == m_vram &&
            gsDrawStateSameForBatch(d.states.back().state, state);
        const FastTargetContext candTgt = sameLastState
                                              ? d.states.back().tgt
                                              : makeFastTargetContext(state, m_vram, true, false);
        if (candTgt.useDirectFb)
        {
            if (candTgt.ztestMethod == 0u || candTgt.alphaAlwaysFailKeep)
            {
                handledDeferred = true;
            }
            else
            {
                const int ofxPre = ctx.xyoffset.ofx >> 4;
                const int ofyPre = ctx.xyoffset.ofy >> 4;
                int candMinY = 0;
                int candMaxY = -1;
                int candTexH = state.textureHeight;
                if (isTriPrim)
                {
                    const GSVertex &pv0 = batch.vertices[0];
                    const GSVertex &pv1 = batch.vertices[1];
                    const GSVertex &pv2 = batch.vertices[2];
                    const float pfx0 = pv0.x - static_cast<float>(ofxPre);
                    const float pfy0 = pv0.y - static_cast<float>(ofyPre);
                    const float pfx1 = pv1.x - static_cast<float>(ofxPre);
                    const float pfy1 = pv1.y - static_cast<float>(ofyPre);
                    const float pfx2 = pv2.x - static_cast<float>(ofxPre);
                    const float pfy2 = pv2.y - static_cast<float>(ofyPre);
                    const int pMinX = std::max(static_cast<int>(std::floor(std::min({pfx0, pfx1, pfx2}))), static_cast<int>(ctx.scissor.x0));
                    const int pMaxX = std::min(static_cast<int>(std::ceil(std::max({pfx0, pfx1, pfx2}))), static_cast<int>(ctx.scissor.x1));
                    candMinY = std::max(static_cast<int>(std::floor(std::min({pfy0, pfy1, pfy2}))), static_cast<int>(ctx.scissor.y0));
                    candMaxY = std::min(static_cast<int>(std::ceil(std::max({pfy0, pfy1, pfy2}))), static_cast<int>(ctx.scissor.y1));
                    if (pMinX > pMaxX || candMinY > candMaxY)
                        handledDeferred = true;
                }
                else
                {
                    const GSVertex &pv0 = batch.vertices[0];
                    const GSVertex &pv1 = batch.vertices[1];
                    int px0 = static_cast<int>(pv0.x) - ofxPre;
                    int py0 = static_cast<int>(pv0.y) - ofyPre;
                    int px1 = static_cast<int>(pv1.x) - ofxPre;
                    int py1 = static_cast<int>(pv1.y) - ofyPre;
                    if (px0 > px1) std::swap(px0, px1);
                    if (py0 > py1) std::swap(py0, py1);
                    const int pUnclipX1 = px0 + std::max(1, px1 - px0) - 1;
                    const int pUnclipY1 = py0 + std::max(1, py1 - py0) - 1;
                    if (pUnclipX1 < ctx.scissor.x0 || px0 > ctx.scissor.x1 ||
                        pUnclipY1 < ctx.scissor.y0 || py0 > ctx.scissor.y1)
                    {
                        handledDeferred = true;
                    }
                    else
                    {
                        candMinY = clampInt(py0, ctx.scissor.y0, ctx.scissor.y1);
                        candMaxY = clampInt(pUnclipY1, ctx.scissor.y0, ctx.scissor.y1);
                        if (state.prim.tme && state.prim.fst && ((ctx.clamp >> 2u) & 3u) <= 1u &&
                            pv0.v >= 0 && pv1.v >= 0)
                        {
                            const int maxV = ((std::max(pv0.v, pv1.v) + 15) >> 4) + 2;
                            candTexH = std::clamp<int>(maxV, 1, static_cast<int>(state.textureHeight));
                        }
                    }
                }

                if (!handledDeferred)
                {
                const bool zActive = candTgt.zHasTest || candTgt.zWriteEnabled;
                const uint32_t candFbw = std::max<uint32_t>(ctx.frame.fbw, 1u);
                const bool targetChanged =
                    !sameLastState &&
                    d.activeTargetValid &&
                    (ctx.frame.fbp != d.targetFbp ||
                     candFbw != d.targetFbw ||
                     ctx.frame.psm != d.targetFpsm ||
                     (zActive && d.targetHasZ && (ctx.zbuf.zbp != d.targetZbp || ctx.zbuf.psm != d.targetZpsm)) ||
                     (zActive && !d.targetHasZ));
                if (targetChanged)
                {
                    if (cfg.perfDiag && !d.prims.empty())
                        ++t_gsPerf.flushReasonTarget;
                    FlushDeferredUnlocked();
                }

                const bool candWritesFb = !candTgt.fbWriteMaskedOut && !candTgt.alphaAlwaysFailKeep && candTgt.ztestMethod != 0u;
                const bool candWritesZ = candTgt.zWriteEnabled && !candTgt.alphaAlwaysFailKeep && candTgt.ztestMethod != 0u;
                const bool boundsWithinBatch =
                    sameLastState && !targetChanged &&
                    candMinY >= d.targetMinY && candMaxY <= d.targetMaxY &&
                    candTexH == state.textureHeight;
                const bool checkHasFbWrite = d.activeTargetValid ? (d.targetHasFbWrite || candWritesFb) : candWritesFb;
                const bool checkHasZWrite = d.activeTargetValid ? (d.targetHasZWrite || candWritesZ) : candWritesZ;
                const uint32_t checkZbp = candWritesZ ? ctx.zbuf.zbp : d.targetZbp;
                const uint8_t checkZpsm = candWritesZ ? ctx.zbuf.psm : d.targetZpsm;
                const int checkFbMinY = (d.activeTargetValid && d.targetHasFbWrite) ? (candWritesFb ? std::min(d.fbWriteMinY, candMinY) : d.fbWriteMinY) : candMinY;
                const int checkFbMaxY = (d.activeTargetValid && d.targetHasFbWrite) ? (candWritesFb ? std::max(d.fbWriteMaxY, candMaxY) : d.fbWriteMaxY) : candMaxY;
                const int checkZMinY = (d.activeTargetValid && d.targetHasZWrite) ? (candWritesZ ? std::min(d.zWriteMinY, candMinY) : d.zWriteMinY) : candMinY;
                const int checkZMaxY = (d.activeTargetValid && d.targetHasZWrite) ? (candWritesZ ? std::max(d.zWriteMaxY, candMaxY) : d.zWriteMaxY) : candMaxY;
                const bool overlapsTex =
                    boundsWithinBatch ? false
                                      : texOverlapsTargetPages(
                                            state, ctx.frame.fbp, candFbw, ctx.frame.psm,
                                            checkHasFbWrite, checkFbMinY, checkFbMaxY,
                                            checkHasZWrite, checkZbp, checkZpsm, checkZMinY, checkZMaxY,
                                            candTexH);
                if (!overlapsTex && d.states.size() < DeferredBatchState::kMaxStates &&
                    d.prims.size() < DeferredBatchState::kMaxPrims)
                {
                    if (!d.activeTargetValid)
                    {
                        d.activeTargetValid = true;
                        d.targetFbp = ctx.frame.fbp;
                        d.targetFbw = candFbw;
                        d.targetFpsm = ctx.frame.psm;
                        d.targetHasZ = zActive;
                        d.targetHasFbWrite = candWritesFb;
                        d.targetHasZWrite = candWritesZ;
                        d.targetZbp = ctx.zbuf.zbp;
                        d.targetZpsm = ctx.zbuf.psm;
        d.bandShift = (candTgt.fbIs16 || candTgt.zIs16) ? 6u : 5u;
                        d.maxScissorY = static_cast<int>(ctx.scissor.y1);
                        d.targetMinY = candMinY;
                        d.targetMaxY = candMaxY;
                        d.fbWriteMinY = candMinY;
                        d.fbWriteMaxY = candMaxY;
                        d.zWriteMinY = candMinY;
                        d.zWriteMaxY = candMaxY;
                        d.batchTexGen = m_vramWriteGen;
                    }
                    else
                    {
                        if (!sameLastState)
                            d.maxScissorY = std::max<int>(d.maxScissorY, ctx.scissor.y1);
                        if (candMinY < d.targetMinY)
                            d.targetMinY = candMinY;
                        if (candMaxY > d.targetMaxY)
                            d.targetMaxY = candMaxY;
                        if (candWritesFb)
                        {
                            if (!d.targetHasFbWrite)
                            {
                                d.targetHasFbWrite = true;
                                d.fbWriteMinY = candMinY;
                                d.fbWriteMaxY = candMaxY;
                            }
                            else
                            {
                                if (candMinY < d.fbWriteMinY) d.fbWriteMinY = candMinY;
                                if (candMaxY > d.fbWriteMaxY) d.fbWriteMaxY = candMaxY;
                            }
                        }
                        if (candWritesZ)
                        {
                            if (!d.targetHasZWrite)
                            {
                                d.targetHasZWrite = true;
                                d.zWriteMinY = candMinY;
                                d.zWriteMaxY = candMaxY;
                            }
                            else
                            {
                                if (candMinY < d.zWriteMinY) d.zWriteMinY = candMinY;
                                if (candMaxY > d.zWriteMaxY) d.zWriteMaxY = candMaxY;
                            }
                        }
                    }

                    uint32_t stateIdx = 0u;
                    if (sameLastState && !targetChanged)
                    {
                        stateIdx = static_cast<uint32_t>(d.states.size() - 1u);
                    }
                    else if (!d.states.empty() && gsDrawStateSameForBatch(d.states.back().state, state))
                    {
                        stateIdx = static_cast<uint32_t>(d.states.size() - 1u);
                    }
                    else
                    {
                        DeferredStateEntry entry{};
                        entry.state = state;
                        entry.tgt = candTgt;
                        if (state.prim.tme)
                        {
                            const int effTexW = std::max<int>(
                                state.textureWidth,
                                ((ctx.clamp & 2u) != 0u) ? static_cast<int>((ctx.clamp >> 14u) & 0x3FFu) + 1 : 0);
                            const int effTexH = std::max<int>(
                                state.textureHeight,
                                (((ctx.clamp >> 2u) & 2u) != 0u) ? static_cast<int>((ctx.clamp >> 34u) & 0x3FFu) + 1 : 0);
                            const TexPageLayout tl = computeTexPageLayout(ctx.tex0, effTexW, effTexH);
                            uint32_t visited = 0u;
                            for (uint32_t py = 0u; py < tl.rowsUsed && visited < 512u; ++py)
                            {
                                const uint32_t rowStart = tl.basePage + py * tl.rowStridePages;
                                const uint32_t rowSpan = std::min(tl.colsUsed, 512u - visited);
                                for (uint32_t px = 0u; px < rowSpan; ++px)
                                {
                                    const uint32_t p = (rowStart + px) & 511u;
                                    d.usedTexPages[p >> 6u] |= (1ull << (p & 63u));
                                }
                                visited += rowSpan;
                            }
                            if (ctx.tex0.csm != 0u &&
                                (ctx.tex0.psm == GS_PSM_T4 || ctx.tex0.psm == GS_PSM_T8 ||
                                 ctx.tex0.psm == GS_PSM_T8H || ctx.tex0.psm == GS_PSM_T4HL || ctx.tex0.psm == GS_PSM_T4HH))
                            {
                                d.csm2Used = true;
                            }
                        }
                        if (state.prim.tme && (ctx.tex0.psm == GS_PSM_T4 || ctx.tex0.psm == GS_PSM_T8 || ctx.tex0.psm == GS_PSM_T8H || ctx.tex0.psm == GS_PSM_T4HL || ctx.tex0.psm == GS_PSM_T4HH))
                        {
                            const uint32_t *resolved = EnsureResolvedClut(state);
                            if (resolved)
                            {
                                const uint32_t cKey = (static_cast<uint32_t>(ctx.tex0.cbp) & 0x3FFFu) |
                                                      (static_cast<uint32_t>(ctx.tex0.cpsm & 0x3Fu) << 14u) |
                                                      (static_cast<uint32_t>(ctx.tex0.csm & 1u) << 20u) |
                                                      (static_cast<uint32_t>(ctx.tex0.csa & 0x1Fu) << 21u) |
                                                      (static_cast<uint32_t>(ctx.tex0.psm & 0x3Fu) << 26u);
                                if (d.cluts.empty() || d.lastClutGen != m_clutLoadGeneration || d.lastClutKey != cKey)
                                {
                                    std::array<uint32_t, 256> copy{};
                                    std::memcpy(copy.data(), resolved, sizeof(copy));
                                    d.cluts.push_back(copy);
                                    d.lastClutGen = m_clutLoadGeneration;
                                    d.lastClutKey = cKey;
                                }
                                entry.clutIndex = static_cast<int32_t>(d.cluts.size() - 1u);
                            }
                        }
                        d.states.push_back(std::move(entry));
                        stateIdx = static_cast<uint32_t>(d.states.size() - 1u);
                    }

                    const int ofx = ctx.xyoffset.ofx >> 4;
                    const int ofy = ctx.xyoffset.ofy >> 4;
                    if (isTriPrim)
                    {
                        const GSVertex &v0 = batch.vertices[0];
                        const GSVertex &v1 = batch.vertices[1];
                        const GSVertex &v2 = batch.vertices[2];
                        const float fx0 = v0.x - static_cast<float>(ofx);
                        const float fy0 = v0.y - static_cast<float>(ofy);
                        const float fx1 = v1.x - static_cast<float>(ofx);
                        const float fy1 = v1.y - static_cast<float>(ofy);
                        const float fx2 = v2.x - static_cast<float>(ofx);
                        const float fy2 = v2.y - static_cast<float>(ofy);
                        const int minX = std::max(static_cast<int>(std::floor(std::min({fx0, fx1, fx2}))), static_cast<int>(ctx.scissor.x0));
                        const int maxX = std::min(static_cast<int>(std::ceil(std::max({fx0, fx1, fx2}))), static_cast<int>(ctx.scissor.x1));
                        const int minY = std::max(static_cast<int>(std::floor(std::min({fy0, fy1, fy2}))), static_cast<int>(ctx.scissor.y0));
                        const int maxY = std::min(static_cast<int>(std::ceil(std::max({fy0, fy1, fy2}))), static_cast<int>(ctx.scissor.y1));
                        if (minX <= maxX && minY <= maxY)
                        {
                            const float denom = (fy1 - fy2) * (fx0 - fx2) + (fx2 - fx1) * (fy0 - fy2);
                            if (std::fabs(denom) >= 0.001f)
                            {
                                const float winding = (denom < 0.0f) ? -1.0f : 1.0f;
                                const float invAbsDenom = 1.0f / std::fabs(denom);
                                const float startPx = static_cast<float>(minX) + 0.5f;
                                const float startPy = static_cast<float>(minY) + 0.5f;
                                DeferredPrimItem item{};
                                item.isSprite = false;
                                item.stateIdx = stateIdx;
                                item.minY = minY;
                                item.maxY = maxY;
                                item.tri.v0 = v0;
                                item.tri.v1 = v1;
                                item.tri.v2 = v2;
                                item.tri.minX = minX;
                                item.tri.maxX = maxX;
                                item.tri.minY = minY;
                                item.tri.maxY = maxY;
                                item.tri.stepX_w0 = (fy1 - fy2) * winding * invAbsDenom;
                                item.tri.stepY_w0 = (fx2 - fx1) * winding * invAbsDenom;
                                item.tri.stepX_w1 = (fy2 - fy0) * winding * invAbsDenom;
                                item.tri.stepY_w1 = (fx0 - fx2) * winding * invAbsDenom;
                                item.tri.base_w0 = ((fy1 - fy2) * (startPx - fx2) + (fx2 - fx1) * (startPy - fy2)) * winding * invAbsDenom;
                                item.tri.base_w1 = ((fy2 - fy0) * (startPx - fx2) + (fx0 - fx2) * (startPy - fy2)) * winding * invAbsDenom;
                                const uint64_t rows = static_cast<uint64_t>(maxY - minY + 1);
                                const uint64_t cols = static_cast<uint64_t>(maxX - minX + 1);
                                d.prims.push_back(item);
                                d.totalScanlineWork += rows;
                                d.totalAreaWork += rows * cols;
                            }
                        }
                    }
                    else
                    {
                        const GSVertex &v0 = batch.vertices[0];
                        const GSVertex &v1 = batch.vertices[1];
                        int x0 = static_cast<int>(v0.x) - ofx;
                        int y0 = static_cast<int>(v0.y) - ofy;
                        int x1 = static_cast<int>(v1.x) - ofx;
                        int y1 = static_cast<int>(v1.y) - ofy;
                        const bool swapX = x0 > x1;
                        const bool swapY = y0 > y1;
                        if (swapX) std::swap(x0, x1);
                        if (swapY) std::swap(y0, y1);
                        const int spanX = std::max(1, x1 - x0);
                        const int spanY = std::max(1, y1 - y0);
                        const int unclippedX1 = x0 + spanX - 1;
                        const int unclippedY1 = y0 + spanY - 1;
                        if (unclippedX1 >= ctx.scissor.x0 && x0 <= ctx.scissor.x1 &&
                            unclippedY1 >= ctx.scissor.y0 && y0 <= ctx.scissor.y1)
                        {
                            DeferredPrimItem item{};
                            item.isSprite = true;
                            item.stateIdx = stateIdx;
                            item.spr.v0 = v0;
                            item.spr.v1 = v1;
                            item.spr.unclippedX0 = x0;
                            item.spr.unclippedY0 = y0;
                            item.spr.spanX = spanX;
                            item.spr.spanY = spanY;
                            item.spr.drawX0 = clampInt(x0, ctx.scissor.x0, ctx.scissor.x1);
                            item.spr.drawY0 = clampInt(y0, ctx.scissor.y0, ctx.scissor.y1);
                            item.spr.drawX1 = clampInt(unclippedX1, ctx.scissor.x0, ctx.scissor.x1);
                            item.spr.drawY1 = clampInt(unclippedY1, ctx.scissor.y0, ctx.scissor.y1);
                            item.spr.z1 = static_cast<uint32_t>(v1.z);
                            item.spr.swapX = swapX;
                            item.spr.swapY = swapY;
                            item.minY = item.spr.drawY0;
                            item.maxY = item.spr.drawY1;
                            const uint64_t rows = static_cast<uint64_t>(item.maxY - item.minY + 1);
                            const uint64_t cols = static_cast<uint64_t>(item.spr.drawX1 - item.spr.drawX0 + 1);
                            d.prims.push_back(item);
                            d.totalScanlineWork += rows;
                            d.totalAreaWork += rows * cols;
                        }
                    }
                    handledDeferred = true;
                }
                else
                {
                    if (cfg.perfDiag && !d.prims.empty())
                        ++t_gsPerf.flushReasonOverlap;
                    FlushDeferredUnlocked();
                }
                }
            }
        }
        else
        {
            if (cfg.perfDiag && !m_deferred->prims.empty())
                ++t_gsPerf.flushReasonOther;
            FlushDeferredUnlocked();
        }
    }
    else
    {
        if (cfg.perfDiag && m_deferred && !m_deferred->prims.empty())
        {
            if (diagFlagsActive) ++t_gsPerf.flushReasonDiag;
            else ++t_gsPerf.flushReasonOther;
        }
        FlushDeferredUnlocked();
    }

    if (!handledDeferred)
    {
        switch (state.prim.type)
        {
        case GS_PRIM_SPRITE:
            DrawSprite(batch);
            break;
        case GS_PRIM_TRIANGLE:
        case GS_PRIM_TRISTRIP:
        case GS_PRIM_TRIFAN:
            DrawTriangle(batch);
            break;
    case GS_PRIM_LINE:
    case GS_PRIM_LINESTRIP:
        DrawLine(batch);
        break;
        case GS_PRIM_POINT:
        {
            const GSVertex &v = batch.vertices[0];
            const auto &ctx = state.context;
            int px = static_cast<int>(v.x) - (ctx.xyoffset.ofx >> 4);
            int py = static_cast<int>(v.y) - (ctx.xyoffset.ofy >> 4);
            const uint32_t effBw = std::max<uint32_t>(ctx.frame.fbw, 1u);
            noteBackendVramFbRange(this, ctx.frame.fbp, effBw, ctx.frame.psm, py, py);
            const uint32_t zmethod = decodeZTestMethod(ctx.test);
            if (zmethod != 0u && !ctx.zbuf.zmask)
                noteBackendVramFbRange(this, ctx.zbuf.zbp, effBw, ctx.zbuf.psm, py, py);
            WritePixel(state, px, py, static_cast<u32>(v.z), v.r, v.g, v.b, v.a, v.fog);
            break;
        }
        default:
            break;
        }

        if (m_deferred)
        {
            const FastTargetContext nonDefTgt = makeFastTargetContext(state, m_vram, false, false);
            const uint32_t effBw = std::max<uint32_t>(ctx.frame.fbw, 1u);
            const bool writeActive = !nonDefTgt.alphaAlwaysFailKeep && nonDefTgt.ztestMethod != 0u;
            int dirtyY0 = static_cast<int>(ctx.scissor.y0);
            int dirtyY1 = static_cast<int>(ctx.scissor.y1);
            if (state.prim.type == GS_PRIM_SPRITE && batch.vertexCount >= 2u)
            {
                const int ofyNow = ctx.xyoffset.ofy >> 4;
                int sy0 = static_cast<int>(batch.vertices[0].y) - ofyNow;
                int sy1 = static_cast<int>(batch.vertices[1].y) - ofyNow;
                if (sy0 > sy1)
                    std::swap(sy0, sy1);
                const int syEnd = sy0 + std::max(1, sy1 - sy0) - 1;
                dirtyY0 = clampInt(sy0, dirtyY0, dirtyY1);
                dirtyY1 = clampInt(syEnd, dirtyY0, dirtyY1);
            }
            if (writeActive && !nonDefTgt.fbWriteMaskedOut)
            {
                uint32_t fbStart = 0u, fbEnd = 0u;
                computeFbPageRange(ctx.frame.fbp, effBw, ctx.frame.psm,
                                   dirtyY0, dirtyY1,
                                   fbStart, fbEnd);
                const uint32_t fbPages = (fbEnd > fbStart) ? (fbEnd - fbStart) : 1u;
                m_deferred->markDirtyPageRange(fbStart, fbPages);
            }
            if (writeActive && nonDefTgt.zWriteEnabled)
            {
                uint32_t zStart = 0u, zEnd = 0u;
                computeFbPageRange(ctx.zbuf.zbp, effBw, ctx.zbuf.psm,
                                   dirtyY0, dirtyY1,
                                   zStart, zEnd);
                const uint32_t zPages = (zEnd > zStart) ? (zEnd - zStart) : 1u;
                m_deferred->markDirtyPageRange(zStart, zPages);
            }
        }
    }

    if (cfg.perfDiag)
    {
        auto &perf = t_gsPerf;
        const auto now = std::chrono::steady_clock::now();
        const uint64_t rawNanos = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(now - perfStart).count());
        const uint64_t flushSub = std::min(rawNanos, t_gsPerfFlushNsInSubmit);
        t_gsPerfFlushNsInSubmit = 0u;
        const uint64_t nanos = rawNanos - flushSub;
        uint32_t bucket = 3u;
        if (state.prim.type == GS_PRIM_SPRITE)
            bucket = 0u;
        else if (isTriPrim)
        {
            bucket = 1u;
            if (state.prim.tme) { perf.triTmeNanos += nanos; ++perf.triTmeCalls; }
            if (state.prim.abe) { perf.triAbeNanos += nanos; ++perf.triAbeCalls; }
            if (state.prim.fge) { perf.triFgeNanos += nanos; ++perf.triFgeCalls; }
            if (state.prim.iip) { perf.triIipNanos += nanos; }
        }
        else if (state.prim.type == GS_PRIM_LINE || state.prim.type == GS_PRIM_LINESTRIP)
            bucket = 2u;
        perf.nanos[bucket] += nanos;
        ++perf.calls[bucket];
        perf.fbpNanos[ctx.frame.fbp & 0x1ffu] += nanos;
        const uint32_t tKey = (static_cast<uint32_t>(ctx.frame.fbp & 0x1ffu)) |
                              (static_cast<uint32_t>(ctx.frame.fbw & 0x3fu) << 9u) |
                              (static_cast<uint32_t>(ctx.frame.psm & 0x3fu) << 15u) |
                              (static_cast<uint32_t>(bucket & 3u) << 21u);
        if (GsPerfTargetBucket *tb = findOrAddPerfBucket(perf, tKey))
        {
            ++tb->calls;
            if (handledDeferred) ++tb->deferCalls;
            else ++tb->directCalls;
            tb->nanos += nanos;
            const int ofy = ctx.xyoffset.ofy >> 4;
            for (uint32_t vi = 0u; vi < std::min<uint32_t>(batch.vertexCount, 4u); ++vi)
            {
                const int vy = static_cast<int>(batch.vertices[vi].y) - ofy;
                if (vy < tb->minY) tb->minY = vy;
                if (vy > tb->maxY) tb->maxY = vy;
            }
        }
        maybePrintGsPerfWindow(perf, now);
    }
}

void GSCpuBackend::WritePixel(const GSDrawState &state, int x, int y, int z, uint8_t r, uint8_t g, uint8_t b, uint8_t a, uint8_t fog, bool alreadyTestedZ)
{
    const auto &ctx = state.context;
    if (x < ctx.scissor.x0 || x > ctx.scissor.x1 || y < ctx.scissor.y0 || y > ctx.scissor.y1)
        return;

    if (state.prim.fge)
    {
        const uint32_t inverseFog = 255u - fog;
        auto applyFog = [&](uint8_t input, uint8_t fogColor) -> uint8_t
        {
            return static_cast<uint8_t>(((static_cast<uint32_t>(fog) * input) >> 8) + ((inverseFog * fogColor) >> 8));
        };

        r = applyFog(r, state.fogR);
        g = applyFog(g, state.fogG);
        b = applyFog(b, state.fogB);
    }

    const u32 fbp = GSInternal::framePageBaseToBlock(ctx.frame.fbp);
    const u32 fbw = std::max<u32>(ctx.frame.fbw, 1u);
    const u32 fpsm = ctx.frame.psm;
    const u32 zbp = GSInternal::framePageBaseToBlock(ctx.zbuf.zbp);
    const u32 zpsm = ctx.zbuf.psm;

    const PixelWriteMask writeMask = classifyAlphaTest(ctx.test, a, static_cast<uint8_t>(fpsm));
    if (!writeMask.writesAnything())
    {
        return;
    }

    const uint32_t ztestMethod = decodeZTestMethod(ctx.test);
    const bool alphaBlendEnabled = state.prim.abe;
    const bool preserveDestinationAlpha = writeMask.writeRgb && !writeMask.writeAlpha && fpsm == GS_PSM_CT32;
    const bool destinationAlphaTestNeedsRead = ((ctx.test >> 14) & 0x1u) != 0u && (fpsm == GS_PSM_CT32 || fpsm == GS_PSM_CT16 || fpsm == GS_PSM_CT16S);

    // small optimization, avoid reading the framebuffer for simple draws
    // TODO: only one address lookup for rmw
    const bool frmw = destinationAlphaTestNeedsRead || (writeMask.writesFramebuffer() && ((ctx.frame.fbmsk != 0) || alphaBlendEnabled || preserveDestinationAlpha));

    u32 rawFramebufferPixel = 0;
    u32 fbrgba = 0;
    if (frmw)
    {
        rawFramebufferPixel = ReadVramUnlocked(fpsm, fbp, fbw, x, y);
        fbrgba = rawFramebufferPixel;

        if (bitsPerPixel(fpsm) == 16)
        {
            fbrgba = Rgba5551ToRgba8888(fbrgba);
        }
        else if (fpsm == GS_PSM_CT24)
        {
            // The GS supplies 0x80 as destination alpha for RGB24 blending.
            fbrgba |= 0x80000000u;
        }
    }

    if (!passesDestinationAlphaTest(ctx.test, static_cast<uint8_t>(fpsm), rawFramebufferPixel))
    {
        return;
    }

    bool zpass = alreadyTestedZ;
    if (!alreadyTestedZ)
    {
        switch (ztestMethod)
        {
        case 0:
            zpass = false;
            break;
        case 1:
            zpass = true;
            break;
        case 2:
            zpass = static_cast<uint32_t>(z) >= ReadVramUnlocked(zpsm, zbp, fbw, x, y);
            break;
        case 3:
            zpass = static_cast<uint32_t>(z) > ReadVramUnlocked(zpsm, zbp, fbw, x, y);
            break;
        }
    }

    if (!zpass)
    {
        return;
    }

    if (writeMask.writesFramebuffer())
    {
        const u8 srcR = r;
        const u8 srcG = g;
        const u8 srcB = b;
        const u8 srcA = a;

        if (state.prim.abe)
        {
            uint8_t dr = fbrgba & 0xFF;
            uint8_t dg = (fbrgba >> 8) & 0xFF;
            uint8_t db = (fbrgba >> 16) & 0xFF;
            uint8_t da = (fbrgba >> 24) & 0xFF;

            // PABE disables alpha blending when the source alpha MSB is clear.
            if (!(state.pabe && (a & 0x80u) == 0u))
            {
                uint64_t alphaReg = ctx.alpha;
                uint8_t asel = alphaReg & 3;
                uint8_t bsel = (alphaReg >> 2) & 3;
                uint8_t csel = (alphaReg >> 4) & 3;
                uint8_t dsel = (alphaReg >> 6) & 3;
                uint8_t fix = static_cast<uint8_t>((alphaReg >> 32) & 0xFF);

                auto pickRGB = [&](uint8_t sel, int cs, int cd) -> int
                {
                    if (sel == 0)
                        return cs;
                    if (sel == 1)
                        return cd;
                    return 0;
                };
                int cAlpha = (csel == 0) ? a : (csel == 1) ? da
                                                           : fix;

                r = clampU8(((pickRGB(asel, r, dr) - pickRGB(bsel, r, dr)) * cAlpha >> 7) + pickRGB(dsel, r, dr));
                g = clampU8(((pickRGB(asel, g, dg) - pickRGB(bsel, g, dg)) * cAlpha >> 7) + pickRGB(dsel, g, dg));
                b = clampU8(((pickRGB(asel, b, db) - pickRGB(bsel, b, db)) * cAlpha >> 7) + pickRGB(dsel, b, db));
            }
            else
            {
                r = srcR;
                g = srcG;
                b = srcB;
            }
        }

        if (writeMask.writeAlpha && (ctx.fba & 0x1ull) != 0ull && ctx.frame.psm != GS_PSM_CT24)
        {
            a = static_cast<uint8_t>(a | 0x80u);
        }

        u32 pixel = pack32(r, g, b, a);

        if (ctx.frame.fbmsk != 0)
        {
            pixel = (pixel & ~ctx.frame.fbmsk) | (fbrgba & ctx.frame.fbmsk);
        }

        if (preserveDestinationAlpha)
        {
            pixel = (pixel & 0x00FFFFFFu) | (fbrgba & 0xFF000000u);
        }

        // format conversion
        if (bitsPerPixel(fpsm) == 16)
        {
            pixel = Rgba8888ToRgba5551(pixel);
        }

        if (gsEnv().textureContentDiag && ctx.frame.fbp == 241u)
        {
            struct PixelProbe { int x; int y; };
            static constexpr std::array<PixelProbe, 5> s_probes{{
                {320, 350}, {400, 300}, {250, 300}, {320, 220}, {500, 250},
            }};
            static std::array<uint32_t, s_probes.size()> s_probeWrites{};
            for (uint32_t probe = 0u; probe < s_probes.size(); ++probe)
            {
                if (x != s_probes[probe].x || y != s_probes[probe].y || s_probeWrites[probe] >= 96u)
                    continue;
                const uint32_t oldPixel = ReadVramUnlocked(fpsm, fbp, fbw, x, y);
                std::cerr << "[GT3-GS-pixel-probe] probe=" << probe
                          << " n=" << s_probeWrites[probe]++
                          << " xy=" << x << ',' << y
                          << " tex=" << ctx.tex0.tbp0 << ':' << static_cast<unsigned>(ctx.tex0.psm)
                          << " cbp=" << ctx.tex0.cbp
                          << " tme=" << static_cast<unsigned>(state.prim.tme)
                          << " tfx=" << static_cast<unsigned>(ctx.tex0.tfx)
                          << " fst=" << static_cast<unsigned>(state.prim.fst)
                          << " abe=" << static_cast<unsigned>(state.prim.abe)
                          << " src=" << static_cast<unsigned>(srcR) << ','
                          << static_cast<unsigned>(srcG) << ',' << static_cast<unsigned>(srcB)
                          << " final=0x" << std::hex << pixel
                          << " old=0x" << oldPixel
                          << " alpha=0x" << ctx.alpha
                          << " clamp=0x" << ctx.clamp << std::dec << "\n";
            }
        }

        WriteVramUnlocked(fpsm, fbp, fbw, x, y, pixel);

        // While the opt-in HUD compositor is active, record only fragments
        // actually written by post-shuffle draws. This avoids classifying a
        // newer 3D frame as HUD merely because its bytes differ from the
        // shuffle snapshot.
        if (s_activeRaceHudSlot &&
            ctx.frame.fbp == s_activeRaceHudSlot->fbp &&
            x >= 0 && y >= 0 && x < 640 &&
            static_cast<uint32_t>(y) < s_activeRaceHudSlot->shuffleHeight)
        {
            const size_t hudIndex = static_cast<size_t>(y) * 640u + static_cast<uint32_t>(x);
            if (hudIndex < s_activeRaceHudSlot->hudMask.size() &&
                hudIndex < s_activeRaceHudSlot->hudRgb.size())
            {
                const bool applyHudBlend = state.prim.abe && !(state.pabe && (srcA & 0x80u) == 0u);
                if (!applyHudBlend && ctx.frame.fbmsk == 0u)
                {
                    s_activeRaceHudSlot->hudMask[hudIndex] = 1u;
                    s_activeRaceHudSlot->hudRgb[hudIndex] = pack32(srcR, srcG, srcB, 0u) & 0x00FFFFFFu;
                    s_activeRaceHudSlotModified = true;
                    ++s_activeRaceHudPixels;
                    s_activeRaceHudMinX = std::min(s_activeRaceHudMinX, x);
                    s_activeRaceHudMinY = std::min(s_activeRaceHudMinY, y);
                    s_activeRaceHudMaxX = std::max(s_activeRaceHudMaxX, x);
                    s_activeRaceHudMaxY = std::max(s_activeRaceHudMaxY, y);
                }
                else
                {
                    uint32_t curHudDst = 0u;
                    if (s_activeRaceHudSlot->hudMask[hudIndex] != 0u)
                    {
                        curHudDst = s_activeRaceHudSlot->hudRgb[hudIndex] & 0x00FFFFFFu;
                    }
                    else if (!s_activeRaceHudSlot->sceneRgb.empty())
                    {
                        const size_t maxSceneY = s_activeRaceHudSlot->sceneHeight > 0u
                                                     ? static_cast<size_t>(s_activeRaceHudSlot->sceneHeight - 1u)
                                                     : 0u;
                        const size_t sceneY = std::min<size_t>(static_cast<size_t>(y) * 2u, maxSceneY);
                        const size_t sceneIdx = sceneY * 640u + static_cast<size_t>(x);
                        if (sceneIdx < s_activeRaceHudSlot->sceneRgb.size())
                            curHudDst = s_activeRaceHudSlot->sceneRgb[sceneIdx] & 0x00FFFFFFu;
                    }
                    bool hudNoOp = false;
                    uint8_t hr = srcR;
                    uint8_t hg = srcG;
                    uint8_t hb = srcB;
                    if (applyHudBlend)
                    {
                        const uint64_t alphaReg = ctx.alpha;
                        const uint8_t asel = alphaReg & 3u;
                        const uint8_t bsel = (alphaReg >> 2) & 3u;
                        const uint8_t csel = (alphaReg >> 4) & 3u;
                        const uint8_t dsel = (alphaReg >> 6) & 3u;
                        const uint8_t fix = static_cast<uint8_t>((alphaReg >> 32) & 0xFFu);
                        const uint8_t da = static_cast<uint8_t>(fbrgba >> 24);
                        const int cAlpha = (csel == 0u) ? static_cast<int>(srcA)
                                                        : (csel == 1u) ? static_cast<int>(da)
                                                                       : static_cast<int>(fix);
                        const int hdr = static_cast<int>(curHudDst & 0xFFu);
                        const int hdg = static_cast<int>((curHudDst >> 8) & 0xFFu);
                        const int hdb = static_cast<int>((curHudDst >> 16) & 0xFFu);
                        auto pickHudRGB = [](uint8_t sel, int cs, int cd) noexcept -> int
                        {
                            return (sel == 0u) ? cs : ((sel == 1u) ? cd : 0);
                        };
                        const int dR = pickHudRGB(asel, srcR, hdr) - pickHudRGB(bsel, srcR, hdr);
                        const int dG = pickHudRGB(asel, srcG, hdg) - pickHudRGB(bsel, srcG, hdg);
                        const int dB = pickHudRGB(asel, srcB, hdb) - pickHudRGB(bsel, srcB, hdb);
                        if (dsel == 1u && (cAlpha == 0 || (dR == 0 && dG == 0 && dB == 0)))
                        {
                            hudNoOp = true;
                        }
                        else
                        {
                            hr = clampU8(((dR * cAlpha) >> 7) + pickHudRGB(dsel, srcR, hdr));
                            hg = clampU8(((dG * cAlpha) >> 7) + pickHudRGB(dsel, srcG, hdg));
                            hb = clampU8(((dB * cAlpha) >> 7) + pickHudRGB(dsel, srcB, hdb));
                        }
                    }
                    if (!hudNoOp)
                    {
                        uint32_t hudPixel = pack32(hr, hg, hb, 0u) & 0x00FFFFFFu;
                        if (ctx.frame.fbmsk != 0u)
                            hudPixel = (hudPixel & ~ctx.frame.fbmsk) | (curHudDst & ctx.frame.fbmsk);
                        s_activeRaceHudSlot->hudMask[hudIndex] = 1u;
                        s_activeRaceHudSlot->hudRgb[hudIndex] = hudPixel & 0x00FFFFFFu;
                        s_activeRaceHudSlotModified = true;
                        ++s_activeRaceHudPixels;
                        s_activeRaceHudMinX = std::min(s_activeRaceHudMinX, x);
                        s_activeRaceHudMinY = std::min(s_activeRaceHudMinY, y);
                        s_activeRaceHudMaxX = std::max(s_activeRaceHudMaxX, x);
                        s_activeRaceHudMaxY = std::max(s_activeRaceHudMaxY, y);
                    }
                }
            }
        }
    }

    if (writeMask.writeDepth && !ctx.zbuf.zmask)
    {
        WriteVramUnlocked(zpsm, zbp, fbw, x, y, z);
    }
}

uint32_t GSCpuBackend::LookupCLUT(const GSDrawState &state,
                                  uint8_t index,
                                  uint8_t cpsm,
                                  uint8_t csm,
                                  uint8_t csa,
                                  uint8_t sourcePsm)
{
    const bool sixteenBit = cpsm == GS_PSM_CT16 || cpsm == GS_PSM_CT16S;
    const uint32_t csaMask = sixteenBit ? 0x1Fu : 0x0Fu;
    const uint32_t clutBase = (static_cast<uint32_t>(csa) & csaMask) << 4u;
    const uint32_t sourceIndex = isFourBitIndexedPsm(sourcePsm)
                                     ? (static_cast<uint32_t>(index) & 0x0Fu)
                                     : static_cast<uint32_t>(index);

    uint32_t clutIndex = (clutBase + sourceIndex) & (sixteenBit ? 0x1FFu : 0x0FFu);
    if (!sixteenBit && csm == 0u && isEightBitIndexedPsm(sourcePsm))
    {
        const uint32_t block = std::min((sourceIndex & 0xF0u) + clutBase, 240u);
        clutIndex = block + (sourceIndex & 0x0Fu);
    }

    // Diagnostic escape hatch for GT3's race bootstrap. Some PSMT4 draws
    // arrive with CLD=0 while their selected temporary CLUT bank is entirely
    // empty.  This must not be the normal path, but directly resolving that
    // palette from CSM1 source VRAM lets us validate whether the black upper
    // geometry is caused by missing resident CLUT data. It is intentionally
    // opt-in and restricted to an all-zero 16-entry bank.
    if (gsEnv().zeroClutDirect && csm == 0u && isFourBitIndexedPsm(sourcePsm))
    {
        bool bankEmpty = true;
        for (uint32_t i = 0; i < 16u; ++i)
        {
            const uint32_t paletteIndex = (clutBase + i) & (sixteenBit ? 0x1FFu : 0x0FFu);
            if (m_clut[paletteIndex] != 0u || (!sixteenBit && m_clut[paletteIndex + 256u] != 0u))
            {
                bankEmpty = false;
                break;
            }
        }
        if (bankEmpty)
        {
            const uint32_t vramIndex = swizzleClutIndexCSM1(clutBase + sourceIndex);
            const uint32_t raw = ReadTextureVramUnlocked(cpsm, state.context.tex0.cbp, 1u,
                                                          vramIndex & 0x0Fu, vramIndex >> 4u);
            static std::atomic<uint32_t> s_zeroClutDirectCount{0u};
            const uint32_t n = s_zeroClutDirectCount.fetch_add(1u, std::memory_order_relaxed);
            if (n < 24u)
            {
                std::cerr << "[GT3-GS-zero-clut-direct] cbp=" << state.context.tex0.cbp
                          << " csa=" << static_cast<unsigned>(csa)
                          << " index=" << sourceIndex << " raw=0x" << std::hex << raw << std::dec << "\n";
            }
            if (sixteenBit)
                return applyTexa(state.texa, cpsm, Rgba5551ToRgba8888(raw));
            return applyTexa(state.texa, cpsm, cpsm == GS_PSM_CT24 ? (raw & 0x00FFFFFFu) : raw);
        }
    }

    switch (cpsm)
    {
    case GS_PSM_CT32:
    {
        const uint32_t raw = static_cast<uint32_t>(m_clut[clutIndex]) | (static_cast<uint32_t>(m_clut[clutIndex + 256u]) << 16u);
        return applyTexa(state.texa, cpsm, raw);
    }
    case GS_PSM_CT24:
    {
        const uint32_t raw = static_cast<uint32_t>(m_clut[clutIndex]) | (static_cast<uint32_t>(m_clut[clutIndex + 256u]) << 16u);
        return applyTexa(state.texa, cpsm, raw & 0x00FFFFFFu);
    }
    case GS_PSM_CT16:
    case GS_PSM_CT16S:
        return applyTexa(state.texa, cpsm, Rgba5551ToRgba8888(m_clut[clutIndex]));
    default:
        break;
    }

    return 0xFFFF00FFu;
}

const uint32_t *GSCpuBackend::EnsureResolvedClut(const GSDrawState &state)
{
    const auto &tex = state.context.tex0;
    const bool indexed4 = isFourBitIndexedPsm(tex.psm);
    const bool indexed8 = !indexed4 && isEightBitIndexedPsm(tex.psm);
    if (!indexed4 && !indexed8)
        return nullptr;

    if (gsEnv().zeroClutDirect && tex.csm == 0u && indexed4)
    {
        for (uint32_t i = 0u; i < 16u; ++i)
            m_cachedClut[i] = LookupCLUT(state, static_cast<uint8_t>(i), tex.cpsm, tex.csm, tex.csa, tex.psm);
        m_cachedClutGeneration = ~0ull;
        return m_cachedClut.data();
    }

    const uint32_t key =
        (static_cast<uint32_t>(tex.cpsm & 0x3Fu)) |
        (static_cast<uint32_t>(tex.csm & 0x01u) << 6u) |
        (static_cast<uint32_t>(tex.csa & 0x1Fu) << 7u) |
        ((indexed8 ? 1u : 0u) << 12u) |
        (static_cast<uint32_t>(state.texa.ta0) << 13u) |
        (static_cast<uint32_t>(state.texa.ta1) << 21u) |
        ((state.texa.aem ? 1u : 0u) << 29u);

    if (m_cachedClutGeneration == m_clutLoadGeneration && m_cachedClutStateKey == key)
        return m_cachedClut.data();

    const uint32_t count = indexed4 ? 16u : 256u;
    for (uint32_t i = 0u; i < count; ++i)
        m_cachedClut[i] = LookupCLUT(state, static_cast<uint8_t>(i), tex.cpsm, tex.csm, tex.csa, tex.psm);

    m_cachedClutGeneration = m_clutLoadGeneration;
    m_cachedClutStateKey = key;
    return m_cachedClut.data();
}

uint32_t GSCpuBackend::SampleTexture(const GSDrawState &state, float s, float t, float q, uint16_t u, uint16_t v)
{
    const auto &ctx = state.context;
    const auto &tex = ctx.tex0;

    const int texW = state.textureWidth;
    const int texH = state.textureHeight;
    const uint64_t clamp = ctx.clamp;
    const uint8_t wrapU = static_cast<uint8_t>(clamp & 0x3u);
    const uint8_t wrapV = static_cast<uint8_t>((clamp >> 2) & 0x3u);
    const uint16_t minU = static_cast<uint16_t>((clamp >> 4) & 0x3FFu);
    const uint16_t maxU = static_cast<uint16_t>((clamp >> 14) & 0x3FFu);
    const uint16_t minV = static_cast<uint16_t>((clamp >> 24) & 0x3FFu);
    const uint16_t maxV = static_cast<uint16_t>((clamp >> 34) & 0x3FFu);

    float texUf, texVf;
    if (state.prim.fst)
    {
        texUf = static_cast<float>(u) / 16.0f;
        texVf = static_cast<float>(v) / 16.0f;
    }
    else
    {
        const float invQ = 1.0f / fabsQ(q);
        texUf = s * invQ * static_cast<float>(texW);
        texVf = t * invQ * static_cast<float>(texH);
    }

    auto samplePoint = [&](int sampleU, int sampleV) -> uint32_t
    {
        sampleU = wrapTextureCoordinate(sampleU, texW, wrapU, minU, maxU);
        sampleV = wrapTextureCoordinate(sampleV, texH, wrapV, minV, maxV);

        u32 out = ReadTextureVramUnlocked(tex.psm, tex.tbp0, tex.tbw, sampleU, sampleV);

        switch (tex.psm)
        {
        case GS_PSM_CT32:
        case GS_PSM_Z32:
        case GS_PSM_CT24:
        case GS_PSM_Z24:
            return applyTexa(state.texa, tex.psm, out);
        case GS_PSM_CT16:
        case GS_PSM_CT16S:
        case GS_PSM_Z16:
        case GS_PSM_Z16S:
            return applyTexa(state.texa, tex.psm, Rgba5551ToRgba8888(out));
        case GS_PSM_T8:
        case GS_PSM_T8H:
        case GS_PSM_T4:
        case GS_PSM_T4HL:
        case GS_PSM_T4HH:
            return LookupCLUT(state, static_cast<u8>(out), tex.cpsm, tex.csm, tex.csa, tex.psm);
        }

        return 0xFFFF00FFu;
    };

    if (!state.linearFilter)
    {
        return samplePoint(static_cast<int>(texUf), static_cast<int>(texVf));
    }

    const float sampleU = texUf - 0.5f;
    const float sampleV = texVf - 0.5f;
    const int u0 = static_cast<int>(std::floor(sampleU));
    const int v0 = static_cast<int>(std::floor(sampleV));
    const int u1 = u0 + 1;
    const int v1 = v0 + 1;
    const float fx = sampleU - static_cast<float>(u0);
    const float fy = sampleV - static_cast<float>(v0);

    const uint32_t c00 = samplePoint(u0, v0);
    const uint32_t c10 = samplePoint(u1, v0);
    const uint32_t c01 = samplePoint(u0, v1);
    const uint32_t c11 = samplePoint(u1, v1);

    if (c00 == c10 && c00 == c01 && c00 == c11)
        return c00;

    const uint8_t r = lerpChannel(static_cast<uint8_t>(c00 & 0xFFu),
                                  static_cast<uint8_t>(c10 & 0xFFu),
                                  static_cast<uint8_t>(c01 & 0xFFu),
                                  static_cast<uint8_t>(c11 & 0xFFu),
                                  fx, fy);
    const uint8_t g = lerpChannel(static_cast<uint8_t>((c00 >> 8) & 0xFFu),
                                  static_cast<uint8_t>((c10 >> 8) & 0xFFu),
                                  static_cast<uint8_t>((c01 >> 8) & 0xFFu),
                                  static_cast<uint8_t>((c11 >> 8) & 0xFFu),
                                  fx, fy);
    const uint8_t b = lerpChannel(static_cast<uint8_t>((c00 >> 16) & 0xFFu),
                                  static_cast<uint8_t>((c10 >> 16) & 0xFFu),
                                  static_cast<uint8_t>((c01 >> 16) & 0xFFu),
                                  static_cast<uint8_t>((c11 >> 16) & 0xFFu),
                                  fx, fy);
    const uint8_t a = lerpChannel(static_cast<uint8_t>((c00 >> 24) & 0xFFu),
                                  static_cast<uint8_t>((c10 >> 24) & 0xFFu),
                                  static_cast<uint8_t>((c01 >> 24) & 0xFFu),
                                  static_cast<uint8_t>((c11 >> 24) & 0xFFu),
                                  fx, fy);

    return static_cast<uint32_t>(r) |
           (static_cast<uint32_t>(g) << 8) |
           (static_cast<uint32_t>(b) << 16) |
           (static_cast<uint32_t>(a) << 24);
}

void GSCpuBackend::DrawSprite(const GSPrimitiveBatch &batch)
{
    const GSDrawState &state = batch.state;
    const GSVertex &v0 = batch.vertices[0];
    const GSVertex &v1 = batch.vertices[1];
    const auto &ctx = state.context;


    int ofx = ctx.xyoffset.ofx >> 4;
    int ofy = ctx.xyoffset.ofy >> 4;

    int x0 = static_cast<int>(v0.x) - ofx;
    int y0 = static_cast<int>(v0.y) - ofy;
    int x1 = static_cast<int>(v1.x) - ofx;
    int y1 = static_cast<int>(v1.y) - ofy;
    u32 z1 = static_cast<u32>(v1.z);

    const bool swapX = x0 > x1;
    const bool swapY = y0 > y1;
    if (swapX)
        std::swap(x0, x1);
    if (swapY)
        std::swap(y0, y1);

    const int unclippedX0 = x0;
    const int unclippedY0 = y0;
    const int spanX = std::max(1, x1 - x0);
    const int spanY = std::max(1, y1 - y0);
    const int unclippedX1 = unclippedX0 + spanX - 1;
    const int unclippedY1 = unclippedY0 + spanY - 1;

    // If the sprite rectangle is fully outside scissor, nothing should render.
    if (unclippedX1 < ctx.scissor.x0 || unclippedX0 > ctx.scissor.x1 ||
        unclippedY1 < ctx.scissor.y0 || unclippedY0 > ctx.scissor.y1)
        return;

    const int drawX0 = clampInt(unclippedX0, ctx.scissor.x0, ctx.scissor.x1);
    const int drawY0 = clampInt(unclippedY0, ctx.scissor.y0, ctx.scissor.y1);
    const int drawX1 = clampInt(unclippedX1, ctx.scissor.x0, ctx.scissor.x1);
    const int drawY1 = clampInt(unclippedY1, ctx.scissor.y0, ctx.scissor.y1);

    if (gsEnv().passSummary &&
        (ctx.frame.fbp == 417u ||
         ((ctx.frame.fbp == 0u || ctx.frame.fbp == 160u || ctx.frame.fbp == 80u) && ctx.tex0.tbp0 == 7712u)))
    {
        static std::set<uint64_t> s_resolveKeys;
        const uint64_t curEv = s_diagEventSequence.load(std::memory_order_relaxed);
        uint64_t rkey = 1469598103934665603ull;
        auto rmix = [&](uint64_t v) { rkey ^= v; rkey *= 1099511628211ull; };
        rmix(curEv >= 476u ? 2u : 1u);
        rmix(ctx.frame.fbp);
        rmix(ctx.frame.fbmsk);
        rmix(ctx.zbuf.zbp);
        rmix(ctx.zbuf.zmask);
        rmix(state.prim.tme ? ctx.tex0.tbp0 : 0xFFFFu);
        rmix(state.prim.tme ? ctx.tex0.psm : 0xFFu);
        rmix(ctx.test);
        rmix(ctx.alpha);
        rmix(z1);
        static std::atomic<uint32_t> s_resolveSpriteCount{0};
        if (s_resolveKeys.insert(rkey).second && s_resolveSpriteCount.load(std::memory_order_relaxed) < 96u)
        {
            const uint32_t rn = s_resolveSpriteCount.fetch_add(1u, std::memory_order_relaxed);
        {
            const uint32_t zbpBlk = GSInternal::framePageBaseToBlock(ctx.zbuf.zbp);
            const uint32_t fbw = std::max<uint32_t>(ctx.frame.fbw, 1u);
            const uint32_t z00 = ReadVramUnlocked(ctx.zbuf.psm, zbpBlk, fbw, drawX0, drawY0);
            const uint32_t zMid = ReadVramUnlocked(ctx.zbuf.psm, zbpBlk, fbw, (drawX0 + drawX1) / 2, (drawY0 + drawY1) / 2);
            const uint32_t t00 = state.prim.tme
                ? ReadTextureVramUnlocked(ctx.tex0.psm, ctx.tex0.tbp0, ctx.tex0.tbw, v0.u >> 4, v0.v >> 4)
                : 0u;
            std::cerr << "[GT3-GS-RESOLVE-SPRITE] rn=" << rn
                      << " fbp=" << ctx.frame.fbp << ":" << static_cast<unsigned>(ctx.frame.psm)
                      << " zbp=" << ctx.zbuf.zbp << ":" << static_cast<unsigned>(ctx.zbuf.psm)
                      << " zmsk=" << static_cast<unsigned>(ctx.zbuf.zmask)
                      << " tex=" << ctx.tex0.tbp0 << ":" << static_cast<unsigned>(ctx.tex0.psm)
                      << " tfx=" << static_cast<unsigned>(ctx.tex0.tfx)
                      << " tcc=" << static_cast<unsigned>(ctx.tex0.tcc)
                      << " abe=" << static_cast<unsigned>(state.prim.abe)
                      << " fst=" << static_cast<unsigned>(state.prim.fst)
                      << " rect=" << drawX0 << "," << drawY0 << "-" << drawX1 << "," << drawY1
                      << " uv=" << (v0.u >> 4) << "," << (v0.v >> 4) << "-" << (v1.u >> 4) << "," << (v1.v >> 4)
                      << " rgba=" << static_cast<unsigned>(v1.r) << "," << static_cast<unsigned>(v1.g)
                      << "," << static_cast<unsigned>(v1.b) << "," << static_cast<unsigned>(v1.a)
                      << " v0z=0x" << std::hex << static_cast<uint32_t>(v0.z)
                      << " z1=0x" << z1
                      << " storedZ00=0x" << z00
                      << " storedZMid=0x" << zMid
                      << " t00=0x" << t00
                      << " test=0x" << ctx.test
                      << " alpha=0x" << ctx.alpha << std::dec
                      << " ev=" << curEv << "\n";
        }
        }
    }

    const FastTargetContext tgt = makeFastTargetContext(state, m_vram, s_activeRaceHudSlot == nullptr, gsEnv().textureContentDiag && ctx.frame.fbp == 241u);
    if (tgt.ztestMethod == 0u || tgt.alphaAlwaysFailKeep || (tgt.fbWriteMaskedOut && !tgt.zWriteEnabled))
        return;

    const bool perfDiag = gsEnv().perfDiag;
    const auto sprStart = perfDiag ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    uint64_t sprTexSetupNs = 0u;
    bool sprOverlapsTarget = false;
    uint32_t sprPathKind = 0u; // 0=untex, 1=flatHit/Build, 2=subrect, 3=directSample
    uint64_t sprSubrectPixels = 0u;
    const uint64_t drawPixels = static_cast<uint64_t>(drawX1 - drawX0 + 1) *
                                static_cast<uint64_t>(drawY1 - drawY0 + 1);

    uint8_t r = v1.r, g = v1.g, b = v1.b, a = v1.a;
    const uint32_t fbBlock = GSInternal::framePageBaseToBlock(ctx.frame.fbp);
    const uint32_t fbw = std::max<uint32_t>(ctx.frame.fbw, 1u);
    const uint32_t zBlock = GSInternal::framePageBaseToBlock(ctx.zbuf.zbp);
    if (!tgt.fbWriteMaskedOut)
        noteBackendVramFbRange(this, ctx.frame.fbp, fbw, ctx.frame.psm, drawY0, drawY1);
    if (tgt.zWriteEnabled)
        noteBackendVramFbRange(this, ctx.zbuf.zbp, fbw, ctx.zbuf.psm, drawY0, drawY1);

    if (state.prim.tme)
    {
        const auto &tex = ctx.tex0;
        const uint32_t *clut = EnsureResolvedClut(state);
        const bool zActive = tgt.zHasTest || tgt.zWriteEnabled;
        const int texW = std::max<int>(1, state.textureWidth);
        const int texH = std::max<int>(1, state.textureHeight);
        const uint64_t texPixels = static_cast<uint64_t>(texW) * static_cast<uint64_t>(texH);

        float u0f, v0f, u1f, v1f;
        if (state.prim.fst)
        {
            u0f = static_cast<float>(v0.u) * (1.0f / 16.0f);
            v0f = static_cast<float>(v0.v) * (1.0f / 16.0f);
            u1f = static_cast<float>(v1.u) * (1.0f / 16.0f);
            v1f = static_cast<float>(v1.v) * (1.0f / 16.0f);
        }
        else
        {
            const float q0 = fabsQ(v0.q);
            const float q1 = fabsQ(v1.q);
            const float fTexW = static_cast<float>(texW);
            const float fTexH = static_cast<float>(texH);
            u0f = (v0.s / q0) * fTexW;
            v0f = (v0.t / q0) * fTexH;
            u1f = (v1.s / q1) * fTexW;
            v1f = (v1.t / q1) * fTexH;
        }

        if (swapX)
            std::swap(u0f, u1f);
        if (swapY)
            std::swap(v0f, v1f);

        const float invSpriteW = 1.0f / std::max(1.0f, static_cast<float>(spanX));
        const float invSpriteH = 1.0f / std::max(1.0f, static_cast<float>(spanY));
        const float stepU = (u1f - u0f) * invSpriteW;
        const float baseTx = (static_cast<float>(drawX0 - unclippedX0) + 0.5f) * invSpriteW;
        const float startU = u0f + (u1f - u0f) * baseTx;

        const bool overlapsTarget = texOverlapsTargetPages(
            state, ctx.frame.fbp, fbw, ctx.frame.psm,
            !tgt.fbWriteMaskedOut, drawY0, drawY1,
            tgt.zWriteEnabled, ctx.zbuf.zbp, ctx.zbuf.psm, drawY0, drawY1);
        sprOverlapsTarget = overlapsTarget;

        const uint32_t *flatTexPtr = nullptr;
        uint8_t flatWShift = 0u;
        bool usingSubrect = false;
        uint32_t subU0 = 0u, subU1 = 0u, subV0 = 0u, subV1 = 0u;
        uint32_t subW = 0u, subH = 0u;
        thread_local std::vector<uint32_t> s_subrectTex;

        const bool canFlatCache = (m_deferred != nullptr && !gsEnv().eagerCacheInvalidate);
        if (!overlapsTarget && canFlatCache)
        {
            flatTexPtr = m_deferred->flatTexCache.lookupOrBuild(
                m_vram, state, clut, m_deferred->visibleTexPageGen, m_deferred->cacheEpochGen,
                ++m_deferred->batchPinTick, flatWShift, false);
            if (flatTexPtr && perfDiag)
                ++t_gsPerf.sprFlatHits;
        }

        bool subrectReady = false;
        if (!flatTexPtr &&
            std::isfinite(u0f) && std::isfinite(u1f) && std::isfinite(v0f) && std::isfinite(v1f) &&
            std::fabs(u0f) <= 16384.0f && std::fabs(u1f) <= 16384.0f &&
            std::fabs(v0f) <= 16384.0f && std::fabs(v1f) <= 16384.0f)
        {
            const uint64_t clamp = ctx.clamp;
            const uint8_t wrapU = static_cast<uint8_t>(clamp & 0x3u);
            const uint8_t wrapV = static_cast<uint8_t>((clamp >> 2u) & 0x3u);
            const uint16_t minU = static_cast<uint16_t>((clamp >> 4u) & 0x3FFu);
            const uint16_t maxU = static_cast<uint16_t>((clamp >> 14u) & 0x3FFu);
            const uint16_t minV = static_cast<uint16_t>((clamp >> 24u) & 0x3FFu);
            const uint16_t maxV = static_cast<uint16_t>((clamp >> 34u) & 0x3FFu);

            const float endUApprox = startU + stepU * static_cast<float>(drawX1 - drawX0);
            const float endUExact = u0f + (u1f - u0f) * ((static_cast<float>(drawX1 - unclippedX0) + 0.5f) * invSpriteW);
            const float uMinF = std::min({startU, endUApprox, endUExact});
            const float uMaxF = std::max({startU, endUApprox, endUExact});

            const float vStartF = v0f + (v1f - v0f) * ((static_cast<float>(drawY0 - unclippedY0) + 0.5f) * invSpriteH);
            const float vEndF = v0f + (v1f - v0f) * ((static_cast<float>(drawY1 - unclippedY0) + 0.5f) * invSpriteH);
            const float vMinF = std::min(vStartF, vEndF);
            const float vMaxF = std::max(vStartF, vEndF);

            auto computeAxisRawRange = [&](float minF, float maxF, int &outLo, int &outHi)
            {
                if (state.linearFilter)
                {
                    outLo = (minF >= 1.25f) ? std::max(0, static_cast<int>(std::floor(minF)) - 2)
                                            : (static_cast<int>(std::floor(minF)) - 2);
                    outHi = static_cast<int>(std::ceil(maxF)) + 2;
                }
                else
                {
                    outLo = (minF >= 0.25f) ? std::max(0, static_cast<int>(std::floor(minF)) - 1)
                                            : (static_cast<int>(std::floor(minF)) - 1);
                    outHi = static_cast<int>(std::ceil(maxF)) + 1;
                }
                if (state.prim.fst)
                {
                    outLo = std::max(outLo, state.linearFilter ? -1 : 0);
                    outHi = std::min(outHi, 4096);
                }
                if (outLo > outHi)
                    outLo = outHi = 0;
            };

            auto computeWrappedSubrectRange = [](int rawLo, int rawHi, int texSize,
                                                 uint8_t mode, uint16_t regMin, uint16_t regMax,
                                                 uint32_t &outLo, uint32_t &outHi) noexcept -> bool
            {
                if (texSize <= 0)
                    return false;
                switch (mode & 0x3u)
                {
                case 0u: // REPEAT
                {
                    if ((texSize & (texSize - 1)) != 0)
                        return false;
                    const uint32_t mask = static_cast<uint32_t>(texSize - 1);
                    const uint32_t loU = static_cast<uint32_t>(rawLo);
                    const uint32_t hiU = static_cast<uint32_t>(rawHi);
                    if ((loU & ~mask) != (hiU & ~mask))
                        return false;
                    outLo = loU & mask;
                    outHi = hiU & mask;
                    return outLo <= outHi;
                }
                case 1u: // CLAMP
                    outLo = static_cast<uint32_t>(clampInt(rawLo, 0, texSize - 1));
                    outHi = static_cast<uint32_t>(clampInt(rawHi, 0, texSize - 1));
                    return outLo <= outHi;
                case 2u: // REGION_CLAMP
                {
                    if (regMin > regMax || static_cast<int>(regMax) >= texSize)
                        return false;
                    outLo = static_cast<uint32_t>(std::min(std::max(rawLo, static_cast<int>(regMin)), static_cast<int>(regMax)));
                    outHi = static_cast<uint32_t>(std::min(std::max(rawHi, static_cast<int>(regMin)), static_cast<int>(regMax)));
                    return outLo <= outHi;
                }
                default:
                    return false;
                }
            };

            int rawU0 = 0, rawU1 = 0, rawV0 = 0, rawV1 = 0;
            computeAxisRawRange(uMinF, uMaxF, rawU0, rawU1);
            computeAxisRawRange(vMinF, vMaxF, rawV0, rawV1);
            if (computeWrappedSubrectRange(rawU0, rawU1, texW, wrapU, minU, maxU, subU0, subU1) &&
                computeWrappedSubrectRange(rawV0, rawV1, texH, wrapV, minV, maxV, subV0, subV1))
            {
                subW = subU1 - subU0 + 1u;
                subH = subV1 - subV0 + 1u;
                subrectReady = true;
            }
        }

        const uint64_t candidateSubPixels = subrectReady
                                                ? (static_cast<uint64_t>(subW) * static_cast<uint64_t>(subH))
                                                : 0ull;
        const bool wantSubrect =
            subrectReady &&
            candidateSubPixels <= 524288ull &&
            ((overlapsTarget &&
              candidateSubPixels <= std::max<uint64_t>(256ull, drawPixels * 16ull)) ||
             (!overlapsTarget &&
              ((texPixels >= 524288ull && candidateSubPixels * 4ull < texPixels * 3ull) ||
               (texPixels > 65536ull &&
                (candidateSubPixels * 8ull < texPixels ||
                 (drawPixels < 4096ull && candidateSubPixels * 2ull < texPixels))))));

        if (!flatTexPtr && wantSubrect)
        {
            s_subrectTex.resize(static_cast<size_t>(candidateSubPixels));
            if (extractTexRect(m_vram, &m_texturePageCache, tex, state.texa, clut,
                               subU0, subV0, subU1, subV1,
                               s_subrectTex.data(), subW))
            {
                usingSubrect = true;
                sprSubrectPixels = candidateSubPixels;
            }
        }

        if (!flatTexPtr && !usingSubrect && canFlatCache &&
            (!overlapsTarget || (texPixels > 65536ull && drawPixels >= 4096ull)))
        {
            flatTexPtr = m_deferred->flatTexCache.lookupOrBuild(
                m_vram, state, clut, m_deferred->visibleTexPageGen, m_deferred->cacheEpochGen,
                ++m_deferred->batchPinTick, flatWShift, true);
            if (flatTexPtr && perfDiag)
                ++t_gsPerf.sprFlatBuilds;
        }

        FastTexSampler sampler = makeFastTexSampler(state, m_vram, &m_texturePageCache, clut, flatTexPtr, flatWShift);

        if (perfDiag)
        {
            sprTexSetupNs = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - sprStart).count());
            if (usingSubrect)
            {
                sprPathKind = 2u;
                ++t_gsPerf.sprSubrectHits;
            }
            else if (flatTexPtr)
            {
                sprPathKind = 1u;
            }
            else
            {
                sprPathKind = 3u;
                ++t_gsPerf.sprSlowSampleCalls;
            }
        }

        const uint32_t vertPacked = pack32(r, g, b, a);
        const uint32_t *const texRectBase = usingSubrect ? s_subrectTex.data() : sampler.flatTex;
        const uint32_t texRowStride = usingSubrect ? subW : (1u << sampler.flatWShift);
        const uint32_t texUOrigin = usingSubrect ? subU0 : 0u;
        const uint32_t texVOrigin = usingSubrect ? subV0 : 0u;
        const uint32_t maxUWidth = usingSubrect ? subW : static_cast<uint32_t>(sampler.texW);

        if (tgt.useDirectFb)
        {
            const SpriteTexturedFastArgs args{
                state, tgt, sampler,
                texRectBase, texRowStride, texUOrigin, texVOrigin, maxUWidth, usingSubrect,
                drawX0, drawX1, drawY0, drawY1, unclippedY0, invSpriteH,
                u0f, v0f, v1f, startU, stepU, z1, r, g, b, a, v1.fog, perfDiag};
            if (state.linearFilter)
            {
                if (state.prim.fst)
                    executeTexturedSpriteDirectScanlines<true, true>(args);
                else
                    executeTexturedSpriteDirectScanlines<true, false>(args);
            }
            else
            {
                if (state.prim.fst)
                    executeTexturedSpriteDirectScanlines<false, true>(args);
                else
                    executeTexturedSpriteDirectScanlines<false, false>(args);
            }
        }
        else
        {
            auto runSlowWritePixelSprite = [&](auto linearTag, auto fstTag)
            {
                constexpr bool kLinear = decltype(linearTag)::value;
                constexpr bool kFst = decltype(fstTag)::value;
                int lastNearU = -0x7FFFFFFF, lastNearV = -0x7FFFFFFF;
                uint32_t lastNearTexel = 0u;
                int lastBiU0 = -0x7FFFFFFF, lastBiV0 = -0x7FFFFFFF;
                uint32_t c00 = 0u, c10 = 0u, c01 = 0u, c11 = 0u;
                bool biUniform = false;

                for (int y = drawY0; y <= drawY1; ++y)
                {
                    const float ty = (static_cast<float>(y - unclippedY0) + 0.5f) * invSpriteH;
                    const float rowTexVf = v0f + (v1f - v0f) * ty;
                    float effVf = rowTexVf;
                    int fixedVClamped = 0;
                    if constexpr (kFst)
                    {
                        fixedVClamped = clampInt(static_cast<int>((rowTexVf * 16.0f) + 0.5f), 0, 0xFFFF);
                        effVf = static_cast<float>(static_cast<uint16_t>(fixedVClamped)) * (1.0f / 16.0f);
                    }

                    uint32_t nearWrappedV = 0u;
                    int sv = 0;
                    int v0i = 0;
                    uint32_t biWrappedV0 = 0u, biWrappedV1 = 0u;
                    int wfy = 0;
                    const uint32_t *flatNearRow = nullptr;
                    const uint32_t *flatBiRow0 = nullptr;
                    const uint32_t *flatBiRow1 = nullptr;

                    if constexpr (!kLinear)
                    {
                        sv = kFst ? (fixedVClamped >> 4) : static_cast<int>(effVf);
                        nearWrappedV = wrapCoordRuntime(sv, sampler.texH, sampler.texHMask, sampler.wrapV, sampler.minV, sampler.maxV);
                        if (texRectBase)
                            flatNearRow = texRectBase + static_cast<size_t>(nearWrappedV - texVOrigin) * texRowStride;
                    }
                    else
                    {
                        if constexpr (kFst)
                        {
                            const int shiftedV = fixedVClamped - 8;
                            v0i = (shiftedV >= 0) ? (shiftedV >> 4) : -1;
                            wfy = (shiftedV - (v0i << 4)) << 4;
                        }
                        else
                        {
                            const float sampleV = effVf - 0.5f;
                            v0i = fastFloorInt(sampleV);
                            wfy = clampInt(static_cast<int>((sampleV - static_cast<float>(v0i)) * 256.0f + 0.5f), 0, 256);
                        }
                        biWrappedV0 = wrapCoordRuntime(v0i, sampler.texH, sampler.texHMask, sampler.wrapV, sampler.minV, sampler.maxV);
                        biWrappedV1 = wrapCoordRuntime(v0i + 1, sampler.texH, sampler.texHMask, sampler.wrapV, sampler.minV, sampler.maxV);
                        if (texRectBase)
                        {
                            flatBiRow0 = texRectBase + static_cast<size_t>(biWrappedV0 - texVOrigin) * texRowStride;
                            flatBiRow1 = texRectBase + static_cast<size_t>(biWrappedV1 - texVOrigin) * texRowStride;
                        }
                    }

                    float texUf = startU;
                    for (int x = drawX0; x <= drawX1; ++x)
                    {
                        uint32_t texel = 0u;
                        if constexpr (!kLinear)
                        {
                            const int su = kFst ? (clampInt(static_cast<int>((texUf * 16.0f) + 0.5f), 0, 0xFFFF) >> 4)
                                                : static_cast<int>(texUf);
                            if (su != lastNearU || sv != lastNearV)
                            {
                                lastNearU = su;
                                lastNearV = sv;
                                if (flatNearRow)
                                {
                                    const uint32_t wu = wrapFastCoordInline(su, sampler.texW, sampler.texWMask, sampler.wrapU, sampler.minU, sampler.maxU);
                                    lastNearTexel = flatNearRow[wu - texUOrigin];
                                }
                                else
                                {
                                    lastNearTexel = sampleTexelRowInline(sampler, su, nearWrappedV);
                                }
                            }
                            texel = lastNearTexel;
                        }
                        else
                        {
                            int u0;
                            int wfx;
                            if constexpr (kFst)
                            {
                                const int fixedUClamped = clampInt(static_cast<int>((texUf * 16.0f) + 0.5f), 0, 0xFFFF);
                                const int shiftedU = fixedUClamped - 8;
                                u0 = (shiftedU >= 0) ? (shiftedU >> 4) : -1;
                                wfx = (shiftedU - (u0 << 4)) << 4;
                            }
                            else
                            {
                                const float sampleU = texUf - 0.5f;
                                u0 = fastFloorInt(sampleU);
                                wfx = clampInt(static_cast<int>((sampleU - static_cast<float>(u0)) * 256.0f + 0.5f), 0, 256);
                            }
                            if (u0 != lastBiU0 || v0i != lastBiV0)
                            {
                                if (flatBiRow0)
                                {
                                    if (v0i == lastBiV0 && u0 == lastBiU0 + 1)
                                    {
                                        c00 = c10;
                                        c01 = c11;
                                        const uint32_t wu1 = wrapFastCoordInline(u0 + 1, sampler.texW, sampler.texWMask, sampler.wrapU, sampler.minU, sampler.maxU);
                                        c10 = flatBiRow0[wu1 - texUOrigin];
                                        c11 = flatBiRow1[wu1 - texUOrigin];
                                    }
                                    else
                                    {
                                        const uint32_t wu0 = wrapFastCoordInline(u0, sampler.texW, sampler.texWMask, sampler.wrapU, sampler.minU, sampler.maxU);
                                        const uint32_t wu1 = wrapFastCoordInline(u0 + 1, sampler.texW, sampler.texWMask, sampler.wrapU, sampler.minU, sampler.maxU);
                                        c00 = flatBiRow0[wu0 - texUOrigin];
                                        c10 = flatBiRow0[wu1 - texUOrigin];
                                        c01 = flatBiRow1[wu0 - texUOrigin];
                                        c11 = flatBiRow1[wu1 - texUOrigin];
                                    }
                                }
                                else if (v0i == lastBiV0 && u0 == lastBiU0 + 1)
                                {
                                    c00 = c10;
                                    c01 = c11;
                                    c10 = sampleTexelRowInline(sampler, u0 + 1, biWrappedV0);
                                    c11 = sampleTexelRowInline(sampler, u0 + 1, biWrappedV1);
                                }
                                else
                                {
                                    c00 = sampleTexelRowInline(sampler, u0, biWrappedV0);
                                    c10 = sampleTexelRowInline(sampler, u0 + 1, biWrappedV0);
                                    c01 = sampleTexelRowInline(sampler, u0, biWrappedV1);
                                    c11 = sampleTexelRowInline(sampler, u0 + 1, biWrappedV1);
                                }
                                lastBiU0 = u0;
                                lastBiV0 = v0i;
                                biUniform = (c00 == c10 && c00 == c01 && c00 == c11);
                            }
                            texel = biUniform ? c00 : lerpRgba4Weights(c00, c10, c01, c11, wfx, wfy);
                        }
                        const uint32_t outPixel = combineTexturePacked32(tex, vertPacked, texel);
                        WritePixel(
                            state, x, y, z1,
                            static_cast<uint8_t>(outPixel & 0xFFu),
                            static_cast<uint8_t>((outPixel >> 8) & 0xFFu),
                            static_cast<uint8_t>((outPixel >> 16) & 0xFFu),
                            static_cast<uint8_t>((outPixel >> 24) & 0xFFu),
                            v1.fog);
                        texUf += stepU;
                    }
                }
            };

            if (state.linearFilter)
            {
                if (state.prim.fst)
                    runSlowWritePixelSprite(std::true_type{}, std::true_type{});
                else
                    runSlowWritePixelSprite(std::true_type{}, std::false_type{});
            }
            else
            {
                if (state.prim.fst)
                    runSlowWritePixelSprite(std::false_type{}, std::true_type{});
                else
                    runSlowWritePixelSprite(std::false_type{}, std::false_type{});
            }
        }
    }
    else
    {
        if (tgt.useDirectFb)
        {
            executeUntexturedSpriteDirectScanlines(
                tgt, drawX0, drawX1, drawY0, drawY1, z1, r, g, b, a, v1.fog);
        }
        else
        {
            for (int y = drawY0; y <= drawY1; ++y)
                for (int x = drawX0; x <= drawX1; ++x)
                    WritePixel(state, x, y, z1, r, g, b, a, v1.fog);
        }
    }

    if (perfDiag)
    {
        auto &perf = t_gsPerf;
        const uint64_t totalNs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - sprStart).count());
        const uint64_t pixNs = (totalNs >= sprTexSetupNs) ? (totalNs - sprTexSetupNs) : 0u;
        ++perf.sprDirectCalls;
        perf.sprDirectNanos += totalNs;
        perf.sprTexSetupNanos += sprTexSetupNs;
        perf.sprPixelNanos += pixNs;
        perf.sprTotalPixels += drawPixels;
        const uint64_t sKey =
            (static_cast<uint64_t>(ctx.frame.fbp & 0x1FFu)) |
            (static_cast<uint64_t>(ctx.frame.psm & 0x3Fu) << 9u) |
            (static_cast<uint64_t>(sprOverlapsTarget ? 1u : 0u) << 15u) |
            (static_cast<uint64_t>(sprPathKind & 3u) << 16u) |
            (static_cast<uint64_t>(state.prim.abe ? 1u : 0u) << 18u) |
            (static_cast<uint64_t>(state.linearFilter ? 1u : 0u) << 19u) |
            (static_cast<uint64_t>(state.prim.tme ? (ctx.tex0.tbp0 & 0x3FFFu) : 0u) << 20u) |
            (static_cast<uint64_t>(state.prim.tme ? (ctx.tex0.psm & 0x3Fu) : 0u) << 34u);
        if (GsPerfSpriteBucket *sb = findOrAddSpriteBucket(perf, sKey))
        {
            ++sb->calls;
            sb->nanos += totalNs;
            sb->texSetupNanos += sprTexSetupNs;
            sb->pixels += drawPixels;
            sb->subrectPixels += sprSubrectPixels;
            if (drawY0 < sb->minY) sb->minY = drawY0;
            if (drawY1 > sb->maxY) sb->maxY = drawY1;
        }
    }
}
void GSCpuBackend::DrawTriangle(const GSPrimitiveBatch &batch)
{
    const GSDrawState &state = batch.state;
    const GSVertex &v0 = batch.vertices[0];
    const GSVertex &v1 = batch.vertices[1];
    const GSVertex &v2 = batch.vertices[2];
    const auto &ctx = state.context;

    int ofx = ctx.xyoffset.ofx >> 4;
    int ofy = ctx.xyoffset.ofy >> 4;

    float fx0 = v0.x - static_cast<float>(ofx);
    float fy0 = v0.y - static_cast<float>(ofy);
    float fx1 = v1.x - static_cast<float>(ofx);
    float fy1 = v1.y - static_cast<float>(ofy);
    float fx2 = v2.x - static_cast<float>(ofx);
    float fy2 = v2.y - static_cast<float>(ofy);

    int minX = static_cast<int>(std::floor(std::min({fx0, fx1, fx2})));
    int maxX = static_cast<int>(std::ceil(std::max({fx0, fx1, fx2})));
    int minY = static_cast<int>(std::floor(std::min({fy0, fy1, fy2})));
    int maxY = static_cast<int>(std::ceil(std::max({fy0, fy1, fy2})));


    minX = std::max(minX, static_cast<int>(ctx.scissor.x0));
    maxX = std::min(maxX, static_cast<int>(ctx.scissor.x1));
    minY = std::max(minY, static_cast<int>(ctx.scissor.y0));
    maxY = std::min(maxY, static_cast<int>(ctx.scissor.y1));

    // Keep this correlation opt-in and narrowly scoped.  These three indexed
    // materials were observed with non-zero texels and an all-zero resident
    // CLUT during GT3's interactive Super Speedway race.  Bounding their real
    // screen coverage tells us whether they are legitimate black masks or a
    // source of the visible corruption before changing any palette semantics.
    if (gsEnv().targetMaterialDiag && ctx.frame.fbp == 241u &&
        state.prim.tme && isFourBitIndexedPsm(ctx.tex0.psm))
    {
        int targetSlot = -1;
        if (ctx.tex0.tbp0 == 14144u && ctx.tex0.cbp == 14446u && ctx.tex0.csa == 4u)
            targetSlot = 0;
        else if (ctx.tex0.tbp0 == 15457u && ctx.tex0.cbp == 15509u && ctx.tex0.csa == 2u)
            targetSlot = 1;
        else if (ctx.tex0.tbp0 == 14791u && ctx.tex0.cbp == 14799u && ctx.tex0.csa == 0u)
            targetSlot = 2;

        if (targetSlot >= 0)
        {
            static std::array<std::atomic<uint32_t>, 3> s_targetCounts{};
            const uint32_t n = s_targetCounts[static_cast<size_t>(targetSlot)].fetch_add(
                1u, std::memory_order_relaxed);
            if (n < 64u)
            {
                const bool clut16 = ctx.tex0.cpsm == GS_PSM_CT16 || ctx.tex0.cpsm == GS_PSM_CT16S;
                const uint32_t clutBase = (static_cast<uint32_t>(ctx.tex0.csa) &
                                           (clut16 ? 0x1Fu : 0x0Fu)) << 4u;
                uint32_t clutNonZero = 0u;
                for (uint32_t i = 0u; i < 16u; ++i)
                {
                    const uint32_t ci = (clutBase + i) & (clut16 ? 0x1FFu : 0x0FFu);
                    const uint32_t color = clut16
                        ? static_cast<uint32_t>(m_clut[ci])
                        : static_cast<uint32_t>(m_clut[ci]) |
                              (static_cast<uint32_t>(m_clut[ci + 256u]) << 16u);
                    clutNonZero += color != 0u ? 1u : 0u;
                }
                const float twiceArea = std::fabs((fx1 - fx0) * (fy2 - fy0) -
                                                  (fy1 - fy0) * (fx2 - fx0));
                const uint64_t bboxPixels = minX <= maxX && minY <= maxY
                    ? static_cast<uint64_t>(maxX - minX + 1) *
                          static_cast<uint64_t>(maxY - minY + 1)
                    : 0u;
                std::cerr << "[GT3-GS-target-material] slot=" << targetSlot
                          << " n=" << n
                          << " tex=" << ctx.tex0.tbp0
                          << " cbp=" << ctx.tex0.cbp
                          << " csa=" << static_cast<unsigned>(ctx.tex0.csa)
                          << " box=" << minX << ',' << minY << '-' << maxX << ',' << maxY
                          << " bbox_pixels=" << bboxPixels
                          << " area=" << (twiceArea * 0.5f)
                          << " clut_nonzero=" << clutNonZero
                          << " xyz=(" << fx0 << ',' << fy0 << ";"
                          << fx1 << ',' << fy1 << ';' << fx2 << ',' << fy2 << ")\n";
            }
        }
    }

    // Race-frame diagnostic: log only geometry that can touch the upper part
    // of FBP 241.  This is where the remaining GT3 corruption is visible;
    // recording the final screen-space bounds lets us correlate it to TEX0,
    // CLUT and blend state without producing a log per rasterized pixel.
    if (gsEnv().raceTopDiag && ctx.frame.fbp == 241u &&
        maxY >= 0 && minY < 176)
    {
        static std::atomic<uint32_t> s_raceTopDiagCount{0};
        const uint32_t n = s_raceTopDiagCount.fetch_add(1u, std::memory_order_relaxed);
        if (n < 512u)
        {
            std::cerr << "[GT3-GS-race-top] n=" << n
                      << " box=" << minX << "," << minY << "-" << maxX << "," << maxY
                      << " prim=" << static_cast<unsigned>(state.prim.type)
                      << " tme=" << state.prim.tme << " fst=" << state.prim.fst
                      << " tex=" << ctx.tex0.tbp0 << ":" << static_cast<unsigned>(ctx.tex0.psm)
                      << " tbw=" << static_cast<unsigned>(ctx.tex0.tbw)
                      << " size=" << state.textureWidth << "x" << state.textureHeight
                      << " clut=" << ctx.tex0.cbp << ":" << static_cast<unsigned>(ctx.tex0.cpsm)
                      << " csm=" << static_cast<unsigned>(ctx.tex0.csm)
                      << " csa=" << static_cast<unsigned>(ctx.tex0.csa)
                      << " cld=" << static_cast<unsigned>(ctx.tex0.cld)
                      << " abe=" << state.prim.abe
                      << " alpha=0x" << std::hex << ctx.alpha
                      << " test=0x" << ctx.test << std::dec
                      << " z=" << v0.z << "," << v1.z << "," << v2.z
                      << " q=" << v0.q << "," << v1.q << "," << v2.q << "\n";
        }

        // A T4 draw resolves only 16 colors. Dump each resident bank once per
        // top-of-frame texture/palette combination so corruption can be tied
        // to the exact colors used by the rasterizer, not just its TEX0 state.
        if (state.prim.tme && isFourBitIndexedPsm(ctx.tex0.psm))
        {
            static std::set<uint64_t> s_raceTopClutKeys;
            const uint64_t key = static_cast<uint64_t>(ctx.tex0.tbp0) |
                                 (static_cast<uint64_t>(ctx.tex0.cbp) << 16u) |
                                 (static_cast<uint64_t>(ctx.tex0.cpsm) << 32u) |
                                 (static_cast<uint64_t>(ctx.tex0.csa) << 40u);
            if (s_raceTopClutKeys.insert(key).second)
            {
                const bool sixteenBit = ctx.tex0.cpsm == GS_PSM_CT16 || ctx.tex0.cpsm == GS_PSM_CT16S;
                const uint32_t base = (static_cast<uint32_t>(ctx.tex0.csa) & (sixteenBit ? 0x1Fu : 0x0Fu)) << 4u;
                const uint64_t event = s_diagEventSequence.fetch_add(1u, std::memory_order_relaxed);
                std::cerr << "[GT3-GS-race-top-clut] event=" << event
                          << " tex=" << ctx.tex0.tbp0
                          << " cbp=" << ctx.tex0.cbp << " csa=" << static_cast<unsigned>(ctx.tex0.csa)
                          << " colors=" << std::hex;
                for (uint32_t i = 0; i < 16u; ++i)
                {
                    const uint32_t index = (base + i) & (sixteenBit ? 0x1FFu : 0x0FFu);
                    const uint32_t color = sixteenBit
                        ? static_cast<uint32_t>(m_clut[index])
                        : static_cast<uint32_t>(m_clut[index]) | (static_cast<uint32_t>(m_clut[index + 256u]) << 16u);
                    std::cerr << (i == 0u ? "" : ",") << color;
                }
                if (ctx.tex0.csm == 0u)
                {
                    std::cerr << " source=";
                    for (uint32_t i = 0; i < 16u; ++i)
                    {
                        const uint32_t vramIndex = swizzleClutIndexCSM1(i);
                        const uint32_t source = ReadTextureVramUnlocked(ctx.tex0.cpsm, ctx.tex0.cbp, 1u,
                                                                         vramIndex & 0x0Fu, vramIndex >> 4u);
                        std::cerr << (i == 0u ? "" : ",") << source;
                    }
                    std::cerr << " raw=";
                    for (uint32_t i = 0; i < 16u; ++i)
                    {
                        const uint32_t vramIndex = swizzleClutIndexCSM1(i);
                        const uint32_t raw = ReadVramUnlocked(ctx.tex0.cpsm, ctx.tex0.cbp, 1u,
                                                              vramIndex & 0x0Fu, vramIndex >> 4u);
                        std::cerr << (i == 0u ? "" : ",") << raw;
                    }
                }
                std::cerr << std::dec << "\n";
            }
        }
    }

    if (minX > maxX || minY > maxY)
    {
        return;
    }

    const uint32_t ztestMethod = decodeZTestMethod(ctx.test);
    if (ztestMethod == 0u)
    {
        return;
    }

    float denom = (fy1 - fy2) * (fx0 - fx2) + (fx2 - fx1) * (fy0 - fy2);
    if (std::fabs(denom) < 0.001f)
    {
        return;
    }

    const float winding = (denom < 0.0f) ? -1.0f : 1.0f;
    const float invAbsDenom = 1.0f / std::fabs(denom);
    constexpr float kEdgeEpsilon = 1.0e-4f;

    const float stepX_w0 = (fy1 - fy2) * winding * invAbsDenom;
    const float stepY_w0 = (fx2 - fx1) * winding * invAbsDenom;
    const float stepX_w1 = (fy2 - fy0) * winding * invAbsDenom;
    const float stepY_w1 = (fx0 - fx2) * winding * invAbsDenom;
    const float stepX_w2 = -stepX_w0 - stepX_w1;

    const float startPx = static_cast<float>(minX) + 0.5f;
    const float startPy = static_cast<float>(minY) + 0.5f;
    const float base_w0 = ((fy1 - fy2) * (startPx - fx2) + (fx2 - fx1) * (startPy - fy2)) * winding * invAbsDenom;
    const float base_w1 = ((fy2 - fy0) * (startPx - fx2) + (fx0 - fx2) * (startPy - fy2)) * winding * invAbsDenom;

    const FastTargetContext tgt = makeFastTargetContext(state, m_vram, s_activeRaceHudSlot == nullptr, gsEnv().textureContentDiag && ctx.frame.fbp == 241u);
    if (tgt.alphaAlwaysFailKeep || (tgt.fbWriteMaskedOut && !tgt.zWriteEnabled))
    {
        return;
    }

    const u32 fbw = std::max<u32>(ctx.frame.fbw, 1u);
    if (!tgt.fbWriteMaskedOut)
        noteBackendVramFbRange(this, ctx.frame.fbp, fbw, ctx.frame.psm, minY, maxY);
    if (tgt.zWriteEnabled)
        noteBackendVramFbRange(this, ctx.zbuf.zbp, fbw, ctx.zbuf.psm, minY, maxY);
    const u32 zbp = GSInternal::framePageBaseToBlock(ctx.zbuf.zbp);
    const u32 zpsm = ctx.zbuf.psm;
    const ReadVramFunc readZFunc = m_readVramFuncs[zpsm & 0x3Fu];

    const auto &tex = ctx.tex0;
    const float fTexW = static_cast<float>(state.textureWidth);
    const float fTexH = static_cast<float>(state.textureHeight);
    FastTexSampler sampler{};
    if (state.prim.tme)
    {
        const uint32_t *clut = EnsureResolvedClut(state);
        const bool zActive = tgt.zHasTest || tgt.zWriteEnabled;
        const uint32_t *flatTexPtr = nullptr;
        uint8_t flatWShift = 0u;
        const uint64_t texPixels = static_cast<uint64_t>(std::max<int>(1, state.textureWidth)) *
                                   static_cast<uint64_t>(std::max<int>(1, state.textureHeight));
        const uint64_t drawPixels = static_cast<uint64_t>(std::max(1, maxX - minX + 1)) *
                                    static_cast<uint64_t>(std::max(1, maxY - minY + 1));
        const bool triWritesFb = !tgt.fbWriteMaskedOut && !tgt.alphaAlwaysFailKeep && tgt.ztestMethod != 0u;
        const bool triWritesZ = tgt.zWriteEnabled && !tgt.alphaAlwaysFailKeep && tgt.ztestMethod != 0u;
        if (m_deferred && !gsEnv().eagerCacheInvalidate &&
            (!texOverlapsTargetPages(state, ctx.frame.fbp, fbw, ctx.frame.psm,
                                     triWritesFb, minY, maxY,
                                     triWritesZ, ctx.zbuf.zbp, ctx.zbuf.psm, minY, maxY) ||
             (texPixels > 65536ull && drawPixels >= 4096ull)))
        {
            flatTexPtr = m_deferred->flatTexCache.lookupOrBuild(
                m_vram, state, clut, m_deferred->visibleTexPageGen, m_deferred->cacheEpochGen, ++m_deferred->batchPinTick, flatWShift);
        }
        sampler = makeFastTexSampler(state, m_vram, &m_texturePageCache, clut, flatTexPtr, flatWShift);
    }

    if (tgt.useDirectFb)
    {
        DeferredTriData td{};
        td.v0 = v0;
        td.v1 = v1;
        td.v2 = v2;
        td.minX = minX;
        td.maxX = maxX;
        td.minY = minY;
        td.maxY = maxY;
        td.base_w0 = base_w0;
        td.base_w1 = base_w1;
        td.stepX_w0 = stepX_w0;
        td.stepX_w1 = stepX_w1;
        td.stepY_w0 = stepY_w0;
        td.stepY_w1 = stepY_w1;
        executeTriBandDirect(td, state, tgt, sampler, minY, maxY);
        return;
    }

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
    const __m128 v0ColorF = _mm_set_ps(static_cast<float>(v0.a), static_cast<float>(v0.b), static_cast<float>(v0.g), static_cast<float>(v0.r));
    const __m128 v1ColorF = _mm_set_ps(static_cast<float>(v1.a), static_cast<float>(v1.b), static_cast<float>(v1.g), static_cast<float>(v1.r));
    const __m128 v2ColorF = _mm_set_ps(static_cast<float>(v2.a), static_cast<float>(v2.b), static_cast<float>(v2.g), static_cast<float>(v2.r));
    const __m128 dC0 = _mm_sub_ps(v0ColorF, v2ColorF);
    const __m128 dC1 = _mm_sub_ps(v1ColorF, v2ColorF);
    const __m128i zeroVec = _mm_setzero_si128();
#endif
    const bool needZ = (ztestMethod != 1u) || tgt.zWriteEnabled;
    const double z2d = static_cast<double>(v2.z);
    const double dz0 = static_cast<double>(v0.z) - z2d;
    const double dz1 = static_cast<double>(v1.z) - z2d;
    const double dz_dx = dz0 * static_cast<double>(stepX_w0) + dz1 * static_cast<double>(stepX_w1);

    int lastNearU = -0x7FFFFFFF, lastNearV = -0x7FFFFFFF;
    uint32_t lastNearTexel = 0u;
    int lastBiU0 = -0x7FFFFFFF, lastBiV0 = -0x7FFFFFFF;
    uint32_t c00 = 0u, c10 = 0u, c01 = 0u, c11 = 0u;
    bool biUniform = false;

    float row_w0 = base_w0;
    float row_w1 = base_w1;
    const float maxDxBound = static_cast<float>(maxX - minX);

    auto runScanlineLoop = [&](auto useTmeTag, auto useIipTag)
    {
        constexpr bool kTme = decltype(useTmeTag)::value;
        constexpr bool kIip = decltype(useIipTag)::value;

        for (int y = minY; y <= maxY; ++y)
        {
            float dxMin = 0.0f;
            float dxMax = maxDxBound;
            const float row_w2 = 1.0f - row_w0 - row_w1;
            auto clipEdge = [&](float wStart, float sx) -> bool
            {
                if (sx > 1.0e-9f)
                {
                    const float enter = (-kEdgeEpsilon - wStart) / sx;
                    if (enter > dxMin)
                        dxMin = enter;
                }
                else if (sx < -1.0e-9f)
                {
                    const float leave = (-kEdgeEpsilon - wStart) / sx;
                    if (leave < dxMax)
                        dxMax = leave;
                }
                else if (wStart < -kEdgeEpsilon)
                {
                    return false;
                }
                return dxMin <= dxMax;
            };

            if (!clipEdge(row_w0, stepX_w0) ||
                !clipEdge(row_w1, stepX_w1) ||
                !clipEdge(row_w2, stepX_w2))
            {
                row_w0 += stepY_w0;
                row_w1 += stepY_w1;
                continue;
            }

            const int xStart = clampInt(minX + static_cast<int>(std::ceil(dxMin - 1.0e-3f)), minX, maxX);
            const int xEnd = clampInt(minX + static_cast<int>(std::floor(dxMax + 1.0e-3f)), minX, maxX);
            if (xStart > xEnd)
            {
                row_w0 += stepY_w0;
                row_w1 += stepY_w1;
                continue;
            }
            const float skipDx = static_cast<float>(xStart - minX);
            float cur_w0 = row_w0 + skipDx * stepX_w0;
            float cur_w1 = row_w1 + skipDx * stepX_w1;
            double curZ = needZ ? (z2d + static_cast<double>(cur_w0) * dz0 + static_cast<double>(cur_w1) * dz1) : 0.0;
            bool wasInside = false;

            for (int x = xStart; x <= xEnd; ++x)
            {
                const float w0 = cur_w0;
                const float w1 = cur_w1;
                const float w2 = 1.0f - w0 - w1;
                cur_w0 += stepX_w0;
                cur_w1 += stepX_w1;
                const double zHere = curZ;
                curZ += dz_dx;

                if (w0 < -kEdgeEpsilon || w1 < -kEdgeEpsilon || w2 < -kEdgeEpsilon)
                {
                    if (wasInside)
                    {
                        if ((stepX_w0 < 0.0f && w0 < -kEdgeEpsilon) ||
                            (stepX_w1 < 0.0f && w1 < -kEdgeEpsilon) ||
                            (stepX_w2 < 0.0f && w2 < -kEdgeEpsilon))
                        {
                            break;
                        }
                    }
                    continue;
                }
                wasInside = true;

                const uint32_t iz = needZ ? static_cast<uint32_t>(zHere + 0.5) : 0u;

                bool earlyZPassed = false;
                if (tgt.canDoEarlyZ)
                {
                    const uint32_t storedZ = readZFunc(m_vram, zbp, fbw, static_cast<u32>(x), static_cast<u32>(y));
                    if (!zTestPass(ztestMethod, iz, storedZ))
                    {
                        continue;
                    }
                    earlyZPassed = true;
                }
                else if (ztestMethod == 1u)
                {
                    earlyZPassed = true;
                }

                uint8_t r, g, b, a;
                if constexpr (kIip)
                {
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
                    const __m128 cf = _mm_add_ps(
                        v2ColorF,
                        _mm_add_ps(_mm_mul_ps(dC0, _mm_set1_ps(w0)), _mm_mul_ps(dC1, _mm_set1_ps(w1))));
                    const __m128i packed = _mm_packus_epi16(_mm_packs_epi32(_mm_cvttps_epi32(cf), zeroVec), zeroVec);
                    const uint32_t packedColor = static_cast<uint32_t>(_mm_cvtsi128_si32(packed));
                    r = static_cast<uint8_t>(packedColor & 0xFFu);
                    g = static_cast<uint8_t>((packedColor >> 8) & 0xFFu);
                    b = static_cast<uint8_t>((packedColor >> 16) & 0xFFu);
                    a = static_cast<uint8_t>((packedColor >> 24) & 0xFFu);
#else
                    r = clampU8(static_cast<int>(v0.r * w0 + v1.r * w1 + v2.r * w2));
                    g = clampU8(static_cast<int>(v0.g * w0 + v1.g * w1 + v2.g * w2));
                    b = clampU8(static_cast<int>(v0.b * w0 + v1.b * w1 + v2.b * w2));
                    a = clampU8(static_cast<int>(v0.a * w0 + v1.a * w1 + v2.a * w2));
#endif
                }
                else
                {
                    r = v2.r;
                    g = v2.g;
                    b = v2.b;
                    a = v2.a;
                }

                if constexpr (kTme)
                {
                    uint32_t texel;
                    if (state.prim.fst)
                    {
                        const float fu = static_cast<float>(v2.u) +
                                         (static_cast<float>(v0.u) - static_cast<float>(v2.u)) * w0 +
                                         (static_cast<float>(v1.u) - static_cast<float>(v2.u)) * w1;
                        const float fv = static_cast<float>(v2.v) +
                                         (static_cast<float>(v0.v) - static_cast<float>(v2.v)) * w0 +
                                         (static_cast<float>(v1.v) - static_cast<float>(v2.v)) * w1;
                        const uint16_t iu = static_cast<uint16_t>(std::max(0.0f, fu));
                        const uint16_t iv = static_cast<uint16_t>(std::max(0.0f, fv));
                        if (!state.linearFilter)
                        {
                            const int su = static_cast<int>(iu >> 4);
                            const int sv = static_cast<int>(iv >> 4);
                            if (su != lastNearU || sv != lastNearV)
                            {
                                lastNearU = su;
                                lastNearV = sv;
                                lastNearTexel = sampleTexelInline(sampler, su, sv);
                            }
                            texel = lastNearTexel;
                        }
                        else
                        {
                            const int shiftedU = static_cast<int>(iu) - 8;
                            const int shiftedV = static_cast<int>(iv) - 8;
                            const int u0 = (shiftedU >= 0) ? (shiftedU >> 4) : -1;
                            const int v0i = (shiftedV >= 0) ? (shiftedV >> 4) : -1;
                            if (u0 != lastBiU0 || v0i != lastBiV0)
                            {
                                sampleBilinearCornersInline(sampler, u0, v0i, lastBiU0, lastBiV0, c00, c10, c01, c11, biUniform);
                            }
                            if (biUniform)
                            {
                                texel = c00;
                            }
                            else
                            {
                                const int wfx = (shiftedU - (u0 << 4)) << 4;
                                const int wfy = (shiftedV - (v0i << 4)) << 4;
                                texel = lerpRgba4Weights(c00, c10, c01, c11, wfx, wfy);
                            }
                        }
                    }
                    else
                    {
                        const float is = v2.s + (v0.s - v2.s) * w0 + (v1.s - v2.s) * w1;
                        const float it = v2.t + (v0.t - v2.t) * w0 + (v1.t - v2.t) * w1;
                        const float iq = v2.q + (v0.q - v2.q) * w0 + (v1.q - v2.q) * w1;
                        const float invQ = 1.0f / fabsQ(iq);
                        const float texUf = is * invQ * fTexW;
                        const float texVf = it * invQ * fTexH;
                        if (!state.linearFilter)
                        {
                            const int su = static_cast<int>(texUf);
                            const int sv = static_cast<int>(texVf);
                            if (su != lastNearU || sv != lastNearV)
                            {
                                lastNearU = su;
                                lastNearV = sv;
                                lastNearTexel = sampleTexelInline(sampler, su, sv);
                            }
                            texel = lastNearTexel;
                        }
                        else
                        {
                            const float sampleU = texUf - 0.5f;
                            const float sampleV = texVf - 0.5f;
                            const int u0 = fastFloorInt(sampleU);
                            const int v0i = fastFloorInt(sampleV);
                            if (u0 != lastBiU0 || v0i != lastBiV0)
                            {
                                sampleBilinearCornersInline(sampler, u0, v0i, lastBiU0, lastBiV0, c00, c10, c01, c11, biUniform);
                            }
                            if (biUniform)
                            {
                                texel = c00;
                            }
                            else
                            {
                                const float fx = sampleU - static_cast<float>(u0);
                                const float fy = sampleV - static_cast<float>(v0i);
                                texel = lerpRgba4(c00, c10, c01, c11, fx, fy);
                            }
                        }
                    }

                    const uint8_t tr = static_cast<uint8_t>(texel & 0xFFu);
                    const uint8_t tg = static_cast<uint8_t>((texel >> 8) & 0xFFu);
                    const uint8_t tb = static_cast<uint8_t>((texel >> 16) & 0xFFu);
                    const uint8_t ta = static_cast<uint8_t>((texel >> 24) & 0xFFu);
                    const TextureCombineResult color = combineTexture(tex, r, g, b, a, tr, tg, tb, ta);
                    r = color.r;
                    g = color.g;
                    b = color.b;
                    a = color.a;
                }

                const uint8_t fog = tgt.fge ? clampU8(static_cast<int>(v0.fog * w0 + v1.fog * w1 + v2.fog * w2)) : 0u;
                WritePixel(state, x, y, iz, r, g, b, a, fog, earlyZPassed);
            }
            row_w0 += stepY_w0;
            row_w1 += stepY_w1;
        }
    };

    const bool iip = state.prim.iip;
    const bool tme = state.prim.tme;

    if (tme)
    {
        if (iip)
            runScanlineLoop(std::true_type{}, std::true_type{});
        else
            runScanlineLoop(std::true_type{}, std::false_type{});
    }
    else
    {
        if (iip)
            runScanlineLoop(std::false_type{}, std::true_type{});
        else
            runScanlineLoop(std::false_type{}, std::false_type{});
    }
}
void GSCpuBackend::DrawLine(const GSPrimitiveBatch &batch)
{
    const GSDrawState &state = batch.state;
    const GSVertex &v0 = batch.vertices[0];
    const GSVertex &v1 = batch.vertices[1];
    const auto &ctx = state.context;

    int ofx = ctx.xyoffset.ofx >> 4;
    int ofy = ctx.xyoffset.ofy >> 4;

    int x0 = static_cast<int>(v0.x) - ofx;
    int y0 = static_cast<int>(v0.y) - ofy;
    int x1 = static_cast<int>(v1.x) - ofx;
    int y1 = static_cast<int>(v1.y) - ofy;

    int dx = std::abs(x1 - x0);
    int dy = -std::abs(y1 - y0);
    int sx = (x0 < x1) ? 1 : -1;
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx + dy;

    int totalSteps = std::max(std::abs(x1 - x0), std::abs(y1 - y0));
    if (totalSteps == 0)
        totalSteps = 1;
    int step = 0;
    {
        const int lineMinY = std::max(static_cast<int>(ctx.scissor.y0), std::min(y0, y1));
        const int lineMaxY = std::min(static_cast<int>(ctx.scissor.y1), std::max(y0, y1));
        if (lineMinY <= lineMaxY)
        {
            const uint32_t effBw = std::max<uint32_t>(ctx.frame.fbw, 1u);
            noteBackendVramFbRange(this, ctx.frame.fbp, effBw, ctx.frame.psm, lineMinY, lineMaxY);
            const uint32_t zmethod = decodeZTestMethod(ctx.test);
            if (zmethod != 0u && !ctx.zbuf.zmask)
                noteBackendVramFbRange(this, ctx.zbuf.zbp, effBw, ctx.zbuf.psm, lineMinY, lineMaxY);
        }
    }

    for (;;)
    {
        float t = static_cast<float>(step) / static_cast<float>(totalSteps);
        uint8_t r, g, b, a;
        if (state.prim.iip)
        {
            r = clampU8(static_cast<int>(v0.r + (v1.r - v0.r) * t));
            g = clampU8(static_cast<int>(v0.g + (v1.g - v0.g) * t));
            b = clampU8(static_cast<int>(v0.b + (v1.b - v0.b) * t));
            a = clampU8(static_cast<int>(v0.a + (v1.a - v0.a) * t));
        }
        else
        {
            r = v1.r;
            g = v1.g;
            b = v1.b;
            a = v1.a;
        }

        double z = (v0.z + (v1.z - v0.z) * t);
        const uint8_t fog = clampU8(static_cast<int>(v0.fog + (v1.fog - v0.fog) * t));
        WritePixel(state, x0, y0, static_cast<u32>(z), r, g, b, a, fog);

        if (x0 == x1 && y0 == y1)
            break;

        int e2 = 2 * err;
        if (e2 >= dy)
        {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx)
        {
            err += dx;
            y0 += sy;
        }
        ++step;
    }
}

void GSCpuBackend::BeginTransfer(const GSTransferCommand &command)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto &cfg = gsEnv();
    if (m_deferred && !m_deferred->prims.empty())
    {
        if (command.direction != 0u || cfg.eagerCacheInvalidate)
        {
            FlushDeferredUnlocked();
        }
        else if (command.trxreg.rrw != 0u && command.trxreg.rrh != 0u)
        {
            uint32_t upStart = 0u, upCount = 0u;
            computeRectPageRange(command.bitbltbuf.dbp,
                                 std::max<uint32_t>(command.bitbltbuf.dbw, 1u),
                                 command.bitbltbuf.dpsm,
                                 command.trxpos.dsax, command.trxpos.dsay,
                                 command.trxreg.rrw, command.trxreg.rrh,
                                 upStart, upCount);
            if (m_deferred->overlapsUploadPages(upStart, upCount))
                FlushDeferredUnlocked();
        }
    }
    m_transfer = command;
    m_transferState.x = command.trxpos.dsax;
    m_transferState.y = command.trxpos.dsay;
    m_transferState.totalPixels = static_cast<uint32_t>(command.trxreg.rrw) * static_cast<uint32_t>(command.trxreg.rrh);
    m_transferState.copiedPixels = 0u;
    m_transferState.direction = command.direction;
    m_transferState.localToHostPendingBytes = 0u;

    m_diagTargetUpload = false;
    if (cfg.transferDiag)
    {
        ++m_diagTransferSequence;
        m_diagTransferPayloadHash = 1469598103934665603ull;
        m_diagTransferPayloadBytes = 0u;
        m_diagTargetUpload = command.direction == 0u &&
                             command.bitbltbuf.dpsm == GS_PSM_CT32 &&
                             command.bitbltbuf.dbp >= 13344u &&
                             command.bitbltbuf.dbp < 13728u;
    }
    if (cfg.passSummary)
    {
        static std::set<uint64_t> s_trxKeys;
        uint64_t key = 1469598103934665603ull;
        auto mix = [&](uint64_t v) { key ^= v; key *= 1099511628211ull; };
        mix(command.direction);
        mix(command.bitbltbuf.sbp);
        mix(command.bitbltbuf.sbw);
        mix(command.bitbltbuf.spsm);
        mix(command.bitbltbuf.dbp);
        mix(command.bitbltbuf.dbw);
        mix(command.bitbltbuf.dpsm);
        mix(command.trxreg.rrw);
        mix(command.trxreg.rrh);
        if (s_trxKeys.insert(key).second)
        {
            const uint64_t ev = s_diagEventSequence.fetch_add(1u, std::memory_order_relaxed);
            std::cerr << "[GT3-GS-TRX] ev=" << ev
                      << " dir=" << static_cast<unsigned>(command.direction)
                      << " src=" << command.bitbltbuf.sbp << "(fbp=" << (command.bitbltbuf.sbp / 32u) << "):" << static_cast<unsigned>(command.bitbltbuf.spsm)
                      << " sbw=" << static_cast<unsigned>(command.bitbltbuf.sbw)
                      << " dst=" << command.bitbltbuf.dbp << "(fbp=" << (command.bitbltbuf.dbp / 32u) << "):" << static_cast<unsigned>(command.bitbltbuf.dpsm)
                      << " dbw=" << static_cast<unsigned>(command.bitbltbuf.dbw)
                      << " pos=" << command.trxpos.ssax << "," << command.trxpos.ssay << "->" << command.trxpos.dsax << "," << command.trxpos.dsay
                      << " size=" << command.trxreg.rrw << "x" << command.trxreg.rrh << "\n";
        }
    }

    if (cfg.transferDiag &&
        (command.bitbltbuf.dpsm == GS_PSM_T4 || command.bitbltbuf.spsm == GS_PSM_T4 ||
         command.bitbltbuf.dbp >= 13000u || command.bitbltbuf.sbp >= 13000u))
    {
        const uint64_t event = s_diagEventSequence.fetch_add(1u, std::memory_order_relaxed);
        std::cerr << "[GT3-GS-transfer] event=" << event
                  << " dir=" << static_cast<unsigned>(command.direction)
                  << " src=" << command.bitbltbuf.sbp << ":" << static_cast<unsigned>(command.bitbltbuf.spsm)
                  << " dst=" << command.bitbltbuf.dbp << ":" << static_cast<unsigned>(command.bitbltbuf.dpsm)
                  << " sbw=" << static_cast<unsigned>(command.bitbltbuf.sbw)
                  << " dbw=" << static_cast<unsigned>(command.bitbltbuf.dbw)
                  << " pos=" << command.trxpos.ssax << "," << command.trxpos.ssay
                  << "->" << command.trxpos.dsax << "," << command.trxpos.dsay
                  << " size=" << command.trxreg.rrw << "x" << command.trxreg.rrh << "\n";
    }

    if (command.direction == 2u)
        PerformLocalToLocalTransfer();
    else if (command.direction == 1u)
        PerformLocalToHostTransfer();
}

void GSCpuBackend::UploadImage(const uint8_t *data, uint32_t sizeBytes)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!data || sizeBytes == 0u || !m_vram || m_transferState.direction != 0u)
    {
        if (m_deferred && !m_deferred->prims.empty() && m_transferState.direction != 0u)
            FlushDeferredUnlocked();
        return;
    }
    if (m_transfer.trxreg.rrw == 0u || m_transfer.trxreg.rrh == 0u || m_transferState.totalPixels == 0u)
        return;

    const auto &cfg = gsEnv();
    const uint32_t dbp = m_transfer.bitbltbuf.dbp;
    const uint32_t dbw = std::max<uint32_t>(m_transfer.bitbltbuf.dbw, 1u);
    const uint8_t dpsm = m_transfer.bitbltbuf.dpsm;
    const uint32_t rrw = m_transfer.trxreg.rrw;
    const uint32_t dsax = m_transfer.trxpos.dsax;
    const uint32_t startingPixel = m_transferState.copiedPixels;
    uint32_t uploadStartPage = 0u, uploadPageCount = 0u;
    computeRectPageRange(dbp, dbw, dpsm, dsax, m_transfer.trxpos.dsay, rrw, m_transfer.trxreg.rrh, uploadStartPage, uploadPageCount);
    if (m_deferred && !m_deferred->prims.empty() &&
        (cfg.eagerCacheInvalidate || m_deferred->overlapsUploadPages(uploadStartPage, uploadPageCount)))
    {
        FlushDeferredUnlocked();
    }
    noteBackendVramPages(this, uploadStartPage, uploadPageCount);
    uint32_t offset = 0u;
    if (m_diagTargetUpload)
    {
        for (uint32_t i = 0u; i < sizeBytes; ++i)
        {
            m_diagTransferPayloadHash ^= data[i];
            m_diagTransferPayloadHash *= 1099511628211ull;
        }
        m_diagTransferPayloadBytes += sizeBytes;
    }
    if (cfg.dumpUpload && startingPixel == 0u)
    {
        char filename[128];
        std::snprintf(filename, sizeof(filename), "E:/GT3-Nativo/logs/upload_%u_%u.bin", dbp, sizeBytes);
        FILE *f = std::fopen(filename, "wb");
        if (f)
        {
            std::fwrite(data, 1, sizeBytes, f);
            std::fclose(f);
        }
    }

    if (cfg.transferDiag && dbp >= 13000u)
    {
        static std::atomic<uint32_t> s_uploadDiagCount{0u};
        const uint32_t n = s_uploadDiagCount.fetch_add(1u, std::memory_order_relaxed);
        if (n < 128u)
        {
            uint32_t nonZeroBytes = 0u;
            for (uint32_t i = 0u; i < sizeBytes; ++i)
                nonZeroBytes += data[i] != 0u ? 1u : 0u;
            std::cerr << "[GT3-GS-upload] n=" << n
                      << " event=" << s_diagEventSequence.load(std::memory_order_relaxed)
                      << " dst=" << dbp << ":" << static_cast<unsigned>(dpsm)
                      << " bytes=" << sizeBytes << " nonzero_bytes=" << nonZeroBytes
                      << " progress=" << m_transferState.copiedPixels << "/" << m_transferState.totalPixels
                      << "\n";
        }
    }

    auto advancePixel = [&](uint32_t count)
    {
        const uint32_t totalPixels = m_transferState.totalPixels;
        m_transferState.copiedPixels =
            std::min<uint32_t>(totalPixels, m_transferState.copiedPixels + count);

        if (m_transferState.copiedPixels >= totalPixels)
        {
            m_transferState.direction = 3u;
            m_transferState.totalPixels = 0u;
            return;
        }

        m_transferState.x = dsax + (m_transferState.copiedPixels % rrw);
        m_transferState.y = m_transfer.trxpos.dsay + (m_transferState.copiedPixels / rrw);
    };

    const auto writeFn = m_writeVramFuncs[dpsm & 0x3Fu];
    while (offset < sizeBytes && m_transferState.direction == 0u)
    {
        switch (dpsm)
        {
        case GS_PSM_CT32:
        case GS_PSM_Z32:
        {
            if (sizeBytes - offset < 4u)
                break;
            uint32_t value = 0u;
            std::memcpy(&value, data + offset, sizeof(value));
            writeFn(m_vram, dbp, dbw, m_transferState.x, m_transferState.y, value);
            offset += 4u;
            advancePixel(1u);
            break;
        }
        case GS_PSM_CT24:
        case GS_PSM_Z24:
        {
            if (sizeBytes - offset < 3u)
                break;
            const uint32_t value = static_cast<uint32_t>(data[offset]) |
                                   (static_cast<uint32_t>(data[offset + 1u]) << 8u) |
                                   (static_cast<uint32_t>(data[offset + 2u]) << 16u);
            writeFn(m_vram, dbp, dbw, m_transferState.x, m_transferState.y, value);
            offset += 3u;
            advancePixel(1u);
            break;
        }
        case GS_PSM_CT16:
        case GS_PSM_CT16S:
        case GS_PSM_Z16:
        case GS_PSM_Z16S:
        {
            if (sizeBytes - offset < 2u)
                break;
            uint16_t value = 0u;
            std::memcpy(&value, data + offset, sizeof(value));
            writeFn(m_vram, dbp, dbw, m_transferState.x, m_transferState.y, value);
            offset += 2u;
            advancePixel(1u);
            break;
        }
        case GS_PSM_T8:
        case GS_PSM_T8H:
            writeFn(m_vram, dbp, dbw, m_transferState.x, m_transferState.y, data[offset++]);
            advancePixel(1u);
            break;
        case GS_PSM_T4:
        case GS_PSM_T4HL:
        case GS_PSM_T4HH:
        {
            const uint8_t packed = data[offset++];
            const uint32_t firstPixel = m_transferState.copiedPixels;
            writeFn(m_vram, dbp, dbw,
                    dsax + (firstPixel % rrw),
                    m_transfer.trxpos.dsay + (firstPixel / rrw),
                    packed & 0x0Fu);
            if (firstPixel + 1u < m_transferState.totalPixels)
            {
                const uint32_t secondPixel = firstPixel + 1u;
                writeFn(m_vram, dbp, dbw,
                        dsax + (secondPixel % rrw),
                        m_transfer.trxpos.dsay + (secondPixel / rrw),
                        (packed >> 4u) & 0x0Fu);
            }
            advancePixel(std::min<uint32_t>(2u, m_transferState.totalPixels - firstPixel));
            break;
        }
        default:
            offset = sizeBytes;
            break;
        }
        if ((dpsm == GS_PSM_CT32 || dpsm == GS_PSM_Z32) && sizeBytes - offset < 4u && offset < sizeBytes)
            break;
        if ((dpsm == GS_PSM_CT24 || dpsm == GS_PSM_Z24) && sizeBytes - offset < 3u && offset < sizeBytes)
            break;
        if ((dpsm == GS_PSM_CT16 || dpsm == GS_PSM_CT16S || dpsm == GS_PSM_Z16 || dpsm == GS_PSM_Z16S) && sizeBytes - offset < 2u && offset < sizeBytes)
            break;
    }

    if (m_diagTargetUpload && m_transferState.direction == 3u &&
        m_diagTargetUploadLogCount < 96u)
    {
        ++m_diagTargetUploadLogCount;
        constexpr uint32_t targetTbp = 13357u;
        constexpr uint32_t targetTbw = 8u;
        constexpr uint32_t targetWidth = 512u;
        constexpr uint32_t targetHeight = 128u;
        std::array<uint64_t, 8> pageHashes{};
        pageHashes.fill(1469598103934665603ull);
        uint64_t targetHash = 1469598103934665603ull;
        uint32_t nonZero = 0u;
        std::array<uint64_t, 4> indexMask{};
        for (uint32_t y = 0u; y < targetHeight; ++y)
        {
            for (uint32_t x = 0u; x < targetWidth; ++x)
            {
                const uint8_t index = static_cast<uint8_t>(
                    ReadVramUnlocked(GS_PSM_T8, targetTbp, targetTbw, x, y));
                const uint32_t page = (y >> 6u) * 4u + (x >> 7u);
                pageHashes[page] = (pageHashes[page] ^ index) * 1099511628211ull;
                targetHash = (targetHash ^ index) * 1099511628211ull;
                nonZero += index != 0u ? 1u : 0u;
                indexMask[index >> 6u] |= 1ull << (index & 63u);
            }
        }
        std::cerr << "[GT3-GS-target-upload] id=" << m_diagTransferSequence
                  << " dbp=" << dbp << " dbw=" << dbw
                  << " pos=" << m_transfer.trxpos.dsax << ',' << m_transfer.trxpos.dsay
                  << " size=" << m_transfer.trxreg.rrw << 'x' << m_transfer.trxreg.rrh
                  << " payload_bytes=" << m_diagTransferPayloadBytes
                  << " payload_hash=0x" << std::hex << m_diagTransferPayloadHash
                  << " target_hash=0x" << targetHash
                  << " pages=";
        for (uint32_t page = 0u; page < pageHashes.size(); ++page)
            std::cerr << (page == 0u ? "" : ",") << pageHashes[page];
        std::cerr << " masks=" << indexMask[0] << ',' << indexMask[1] << ','
                  << indexMask[2] << ',' << indexMask[3]
                  << std::dec << " nonzero=" << nonZero << "\n";
        m_diagTargetUpload = false;
    }

    if (m_transferState.direction == 3u &&
        (dbp == 0u || dbp == 160u * 32u) &&
        dbw >= 8u &&
        m_transfer.trxreg.rrw >= 320u &&
        m_transfer.trxreg.rrh >= 128u &&
        (dpsm == GS_PSM_CT32 || dpsm == GS_PSM_CT24 || dpsm == GS_PSM_CT16 || dpsm == GS_PSM_CT16S))
    {
        if (invalidateRaceSlot(this, dbp / 32u))
            m_hasSceneFrame = false;
    }

    if (m_transferState.direction == 3u && m_deferred && (dbp & 31u) == 0u &&
        (dbp / 32u) < 200u && dbw == 10u &&
        m_transfer.trxreg.rrw >= 32u && m_transfer.trxreg.rrh >= 16u &&
        m_transfer.trxreg.rrw <= 640u && m_transfer.trxreg.rrh <= 512u &&
        (dpsm == GS_PSM_CT32 || dpsm == GS_PSM_CT24) &&
        gs_gpu::GpuFrameBridge::instance().isMenuGpuEnabled() &&
        !gs_gpu::GpuFrameBridge::instance().isActive3D())
    {
        const uint32_t bw = m_transfer.trxreg.rrw;
        const uint32_t bh = m_transfer.trxreg.rrh;
        const uint32_t dx = m_transfer.trxpos.dsax;
        const uint32_t dy = m_transfer.trxpos.dsay;
        const size_t pxCount = static_cast<size_t>(bw) * bh;
        if (dpsm == GS_PSM_CT32 && startingPixel == 0u && sizeBytes >= pxCount * 4u)
        {
            m_deferred->appendMenuBlitQuad(dbp / 32u, dx, dy, bw, bh,
                                           reinterpret_cast<const uint32_t *>(data));
        }
        else
        {
            thread_local std::vector<uint32_t> s_h2lMenuBuf;
            s_h2lMenuBuf.resize(pxCount);
            if (dpsm == GS_PSM_CT24 && startingPixel == 0u && sizeBytes >= pxCount * 3u)
            {
                const uint8_t *src24 = data;
                uint32_t *dst32 = s_h2lMenuBuf.data();
                for (size_t i = 0u; i < pxCount; ++i, src24 += 3u)
                {
                    dst32[i] = static_cast<uint32_t>(src24[0]) |
                               (static_cast<uint32_t>(src24[1]) << 8u) |
                               (static_cast<uint32_t>(src24[2]) << 16u) |
                               0xFF000000u;
                }
            }
            else
            {
                const ReadVramFunc rf = m_readVramFuncs[dpsm & 0x3Fu];
                const uint32_t alphaOr = (dpsm == GS_PSM_CT24) ? 0xFF000000u : 0u;
                for (uint32_t ry = 0u; ry < bh; ++ry)
                {
                    uint32_t *rowOut = s_h2lMenuBuf.data() + static_cast<size_t>(ry) * bw;
                    for (uint32_t rx = 0u; rx < bw; ++rx)
                        rowOut[rx] = rf(m_vram, dbp, dbw, dx + rx, dy + ry) | alphaOr;
                }
            }
            m_deferred->appendMenuBlitQuad(dbp / 32u, dx, dy, bw, bh, s_h2lMenuBuf.data());
        }
    }

    if (m_deferred)
        m_deferred->markDirtyPageRange(uploadStartPage, uploadPageCount);

    if (cfg.eagerCacheInvalidate)
        m_texturePageCache.Invalidate();

    if (cfg.transferDiag && dpsm == GS_PSM_CT32 &&
        startingPixel == 0u && (dbp == 13344u || dbp == 13712u))
    {
        const uint32_t clutBase = dbp == 13344u ? 13360u : 13712u;
        const uint32_t parentX = dbp == 13344u ? 32u : 0u;
        const uint64_t event = s_diagEventSequence.fetch_add(1u, std::memory_order_relaxed);
        std::cerr << "[GT3-GS-upload-clut-check] event=" << event
                  << " dst=" << dbp
                  << " cbp=" << clutBase << " payload=" << std::hex;
        for (uint32_t i = 0u; i < 16u; ++i)
        {
            uint32_t value = 0u;
            const uint32_t vramIndex = swizzleClutIndexCSM1(i);
            const uint32_t payloadPixel = (vramIndex >> 4u) * rrw + parentX + (vramIndex & 0x0Fu);
            const uint32_t byteOffset = payloadPixel * 4u;
            if (byteOffset + sizeof(value) <= sizeBytes)
                std::memcpy(&value, data + byteOffset, sizeof(value));
            std::cerr << (i == 0u ? "" : ",") << value;
        }
        std::cerr << " raw=";
        for (uint32_t i = 0u; i < 16u; ++i)
        {
            const uint32_t vramIndex = swizzleClutIndexCSM1(i);
            const uint32_t value = ReadVramUnlocked(GS_PSM_CT32, clutBase, 1u,
                                                     vramIndex & 0x0Fu, vramIndex >> 4u);
            std::cerr << (i == 0u ? "" : ",") << value;
        }
        std::cerr << std::dec << "\n";
    }
}

void GSCpuBackend::PerformLocalToLocalTransfer()
{
    FlushDeferredUnlocked();
    if (!m_vram)
        return;

    const uint32_t rrw = m_transfer.trxreg.rrw;
    const uint32_t rrh = m_transfer.trxreg.rrh;
    const uint32_t total = rrw * rrh;
    if (total == 0u)
    {
        m_transferState.direction = 3u;
        return;
    }

    // The GS samples the source rectangle before committing the destination
    // rectangle.  Reading and writing directly in one loop corrupts overlapping
    // local-to-local blits (GT3 uses these for channel/framebuffer shuffles).
    m_l2lSnapshot.resize(total);
    const uint32_t sbw = std::max<uint32_t>(m_transfer.bitbltbuf.sbw, 1u);
    const uint32_t dbw = std::max<uint32_t>(m_transfer.bitbltbuf.dbw, 1u);
    const bool flipX = (m_transfer.trxpos.dir & 0x2u) != 0u;
    const bool flipY = (m_transfer.trxpos.dir & 0x1u) != 0u;
    const ReadVramFunc readSrcFunc = m_readVramFuncs[m_transfer.bitbltbuf.spsm & 0x3Fu];
    const WriteVramFunc writeDstFunc = m_writeVramFuncs[m_transfer.bitbltbuf.dpsm & 0x3Fu];
    uint32_t *const snapPtr = m_l2lSnapshot.data();
    uint32_t idx = 0u;
    for (uint32_t row = 0u; row < rrh; ++row)
    {
        const uint32_t y = flipY ? (rrh - row - 1u) : row;
        const uint32_t sy = y + m_transfer.trxpos.ssay;
        for (uint32_t col = 0u; col < rrw; ++col)
        {
            const uint32_t x = flipX ? (rrw - col - 1u) : col;
            snapPtr[idx++] = readSrcFunc(m_vram, m_transfer.bitbltbuf.sbp, sbw, x + m_transfer.trxpos.ssax, sy);
        }
    }
    idx = 0u;
    for (uint32_t row = 0u; row < rrh; ++row)
    {
        const uint32_t y = flipY ? (rrh - row - 1u) : row;
        const uint32_t dy = y + m_transfer.trxpos.dsay;
        for (uint32_t col = 0u; col < rrw; ++col)
        {
            const uint32_t x = flipX ? (rrw - col - 1u) : col;
            writeDstFunc(m_vram, m_transfer.bitbltbuf.dbp, dbw, x + m_transfer.trxpos.dsax, dy, snapPtr[idx++]);
        }
    }

    const uint32_t l2lDbp = m_transfer.bitbltbuf.dbp;
    const uint32_t l2lDpsm = m_transfer.bitbltbuf.dpsm;
    if ((l2lDbp == 0u || l2lDbp == 160u * 32u) &&
        dbw >= 8u && rrw >= 320u && rrh >= 128u &&
        (l2lDpsm == GS_PSM_CT32 || l2lDpsm == GS_PSM_CT24 || l2lDpsm == GS_PSM_CT16 || l2lDpsm == GS_PSM_CT16S))
    {
        if (invalidateRaceSlot(this, l2lDbp / 32u))
            m_hasSceneFrame = false;
    }

    if (m_deferred && (l2lDbp & 31u) == 0u &&
        (l2lDbp / 32u) < 200u && dbw == 10u &&
        rrw >= 32u && rrh >= 16u && rrw <= 640u && rrh <= 512u &&
        (l2lDpsm == GS_PSM_CT32 || l2lDpsm == GS_PSM_CT24) &&
        gs_gpu::GpuFrameBridge::instance().isMenuGpuEnabled() &&
        !gs_gpu::GpuFrameBridge::instance().isActive3D())
    {
        const uint32_t dx = m_transfer.trxpos.dsax;
        const uint32_t dy = m_transfer.trxpos.dsay;
        if (!flipX && !flipY && m_transfer.bitbltbuf.spsm == l2lDpsm && m_l2lSnapshot.size() >= total)
        {
            if (l2lDpsm == GS_PSM_CT24)
            {
                for (uint32_t i = 0u; i < total; ++i)
                    snapPtr[i] |= 0xFF000000u;
            }
            m_deferred->appendMenuBlitQuad(l2lDbp / 32u, dx, dy, rrw, rrh, snapPtr);
        }
        else
        {
            thread_local std::vector<uint32_t> s_l2lMenuBuf;
            s_l2lMenuBuf.resize(static_cast<size_t>(rrw) * rrh);
            const ReadVramFunc rf = m_readVramFuncs[l2lDpsm & 0x3Fu];
            const uint32_t alphaOr = (l2lDpsm == GS_PSM_CT24) ? 0xFF000000u : 0u;
            for (uint32_t ry = 0u; ry < rrh; ++ry)
            {
                uint32_t *rowOut = s_l2lMenuBuf.data() + static_cast<size_t>(ry) * rrw;
                for (uint32_t rx = 0u; rx < rrw; ++rx)
                    rowOut[rx] = rf(m_vram, l2lDbp, dbw, dx + rx, dy + ry) | alphaOr;
            }
            m_deferred->appendMenuBlitQuad(l2lDbp / 32u, dx, dy, rrw, rrh, s_l2lMenuBuf.data());
        }
    }

    {
        uint32_t startPage = 0u, pageCount = 0u;
        computeRectPageRange(l2lDbp, dbw, static_cast<uint8_t>(l2lDpsm), m_transfer.trxpos.dsax, m_transfer.trxpos.dsay, rrw, rrh, startPage, pageCount);
        noteBackendVramPages(this, startPage, pageCount);
        if (m_deferred)
            m_deferred->markDirtyPageRange(startPage, pageCount);
    }

    if (gsEnv().eagerCacheInvalidate)
        m_texturePageCache.Invalidate();
    m_transferState.copiedPixels = total;
    m_transferState.direction = 3u;
}

void GSCpuBackend::PerformLocalToHostTransfer()
{
    FlushDeferredUnlocked();
    m_localToHostBuffer.clear();
    m_localToHostReadPos = 0u;
    if (!m_vram)
        return;

    const uint32_t rrw = m_transfer.trxreg.rrw;
    const uint32_t rrh = m_transfer.trxreg.rrh;
    const uint32_t sbw = std::max<uint32_t>(m_transfer.bitbltbuf.sbw, 1u);
    const uint8_t spsm = m_transfer.bitbltbuf.spsm;
    const uint32_t bpp = static_cast<uint32_t>(GSMem::BitsPerPixel(static_cast<GSMem::PixelStorageMode>(spsm)));
    const uint32_t total = rrw * rrh;
    m_localToHostBuffer.reserve((static_cast<size_t>(total) * bpp + 7u) / 8u);

    for (uint32_t pixel = 0u; pixel < total; ++pixel)
    {
        const uint32_t x = pixel % rrw;
        const uint32_t y = pixel / rrw;
        const uint32_t value = ReadVramUnlocked(spsm,
                                                m_transfer.bitbltbuf.sbp,
                                                sbw,
                                                x + m_transfer.trxpos.ssax,
                                                y + m_transfer.trxpos.ssay);
        switch (bpp)
        {
        case 32:
            m_localToHostBuffer.push_back(static_cast<uint8_t>(value));
            m_localToHostBuffer.push_back(static_cast<uint8_t>(value >> 8u));
            m_localToHostBuffer.push_back(static_cast<uint8_t>(value >> 16u));
            m_localToHostBuffer.push_back(static_cast<uint8_t>(value >> 24u));
            break;
        case 24:
            m_localToHostBuffer.push_back(static_cast<uint8_t>(value));
            m_localToHostBuffer.push_back(static_cast<uint8_t>(value >> 8u));
            m_localToHostBuffer.push_back(static_cast<uint8_t>(value >> 16u));
            break;
        case 16:
            m_localToHostBuffer.push_back(static_cast<uint8_t>(value));
            m_localToHostBuffer.push_back(static_cast<uint8_t>(value >> 8u));
            break;
        case 8:
            m_localToHostBuffer.push_back(static_cast<uint8_t>(value));
            break;
        case 4:
        {
            if ((pixel & 1u) != 0u)
                break;
            uint32_t next = 0u;
            if (pixel + 1u < total)
            {
                const uint32_t nextPixel = pixel + 1u;
                const uint32_t nextX = nextPixel % rrw;
                const uint32_t nextY = nextPixel / rrw;
                next = ReadVramUnlocked(spsm, m_transfer.bitbltbuf.sbp, sbw,
                                        nextX + m_transfer.trxpos.ssax,
                                        nextY + m_transfer.trxpos.ssay);
            }
            m_localToHostBuffer.push_back(static_cast<uint8_t>((value & 0x0Fu) | ((next & 0x0Fu) << 4u)));
            break;
        }
        default:
            break;
        }
    }

    m_transferState.copiedPixels = total;
    m_transferState.localToHostPendingBytes = m_localToHostBuffer.size();
}

uint32_t GSCpuBackend::ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!dst || maxBytes == 0u || m_localToHostReadPos >= m_localToHostBuffer.size())
        return 0u;
    const size_t count = std::min<size_t>(maxBytes, m_localToHostBuffer.size() - m_localToHostReadPos);
    std::memcpy(dst, m_localToHostBuffer.data() + m_localToHostReadPos, count);
    m_localToHostReadPos += count;
    m_transferState.localToHostPendingBytes = m_localToHostBuffer.size() - m_localToHostReadPos;
    return static_cast<uint32_t>(count);
}

bool GSCpuBackend::ClearFramebuffer(const GSContext &context, uint32_t rgba)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    FlushDeferredUnlocked();
    if (!m_vram || context.frame.fbw == 0u)
        return false;

    const uint32_t x0 = context.scissor.x0;
    const uint32_t x1 = std::max<uint32_t>(x0, context.scissor.x1);
    const uint32_t y0 = context.scissor.y0;
    const uint32_t y1 = std::max<uint32_t>(y0, context.scissor.y1);
    if ((context.frame.fbp == 0u || context.frame.fbp == 160u) &&
        context.frame.fbmsk == 0u &&
        (x1 - x0 + 1u) >= 32u && (y1 - y0 + 1u) >= 224u)
    {
        if (invalidateRaceSlot(this, context.frame.fbp))
            m_hasSceneFrame = false;
    }
    const uint32_t targetRaceFbp = gsEnv().hasRaceFrameFbp ? gsEnv().raceFrameFbp : 241u;
    if (gsEnv().raceFrameFallback &&
        context.frame.fbp == targetRaceFbp &&
        (x1 - x0 + 1u) >= 320u && (y1 - y0 + 1u) >= 224u)
    {
        std::lock_guard<std::mutex> raceLock(s_raceBackendMutex);
        auto &backendState = s_raceBackendStates[this];
        for (auto &slot : backendState.stagingSlots)
        {
            if (slot.valid && slot.sceneComplete && !slot.published &&
                (!gsEnv().raceHudOverlay || slot.hudDrawCount > 0u))
            {
                publishRaceSlotUnlocked(backendState, slot, "clear-scene-fbp");
            }
        }
        if (context.frame.fbmsk == 0u)
        {
            backendState.activeSceneFbp = context.frame.fbp;
            backendState.activeSceneTriBatches = 0u;
        }
    }
    if (context.frame.fbp == m_lastSceneFbp || context.frame.fbp == 241u)
        m_channelShuffleSourceDirty = true;

    uint8_t r = static_cast<uint8_t>(rgba);
    uint8_t g = static_cast<uint8_t>(rgba >> 8u);
    uint8_t b = static_cast<uint8_t>(rgba >> 16u);
    uint8_t a = static_cast<uint8_t>(rgba >> 24u);
    if ((context.fba & 1ull) != 0ull && context.frame.psm != GS_PSM_CT24)
        a |= 0x80u;

    const uint32_t fbp = GSInternal::framePageBaseToBlock(context.frame.fbp);
    const uint32_t fbw = std::max<uint32_t>(context.frame.fbw, 1u);
    if (context.frame.psm == GS_PSM_CT32 || context.frame.psm == GS_PSM_CT24)
    {
        uint32_t startPage = 0u, pageCount = 0u;
        computeRectPageRange(fbp, fbw, context.frame.psm, x0, y0, x1 - x0 + 1u, y1 - y0 + 1u, startPage, pageCount);
        noteBackendVramPages(this, startPage, pageCount);
        const uint32_t source = static_cast<uint32_t>(r) |
                                (static_cast<uint32_t>(g) << 8u) |
                                (static_cast<uint32_t>(b) << 16u) |
                                (static_cast<uint32_t>(a) << 24u);
        if (context.frame.fbmsk == 0u)
        {
            if (context.frame.psm == GS_PSM_CT32)
            {
                for (uint32_t y = y0; y <= y1; ++y)
                    for (uint32_t x = x0; x <= x1; ++x)
                        GSMem::WriteCT32(m_vram, fbp, fbw, x, y, source);
            }
            else
            {
                for (uint32_t y = y0; y <= y1; ++y)
                    for (uint32_t x = x0; x <= x1; ++x)
                        GSMem::WriteCT24(m_vram, fbp, fbw, x, y, source);
            }
            if (m_deferred)
                m_deferred->markDirtyPageRange(startPage, pageCount);
            return true;
        }
        for (uint32_t y = y0; y <= y1; ++y)
            for (uint32_t x = x0; x <= x1; ++x)
            {
                const uint32_t old = ReadVramUnlocked(context.frame.psm, fbp, fbw, x, y);
                const uint32_t pixel = (source & ~context.frame.fbmsk) | (old & context.frame.fbmsk);
                WriteVramUnlocked(context.frame.psm, fbp, fbw, x, y, pixel);
            }
        return true;
    }

    if (context.frame.psm == GS_PSM_CT16 || context.frame.psm == GS_PSM_CT16S)
    {
        uint32_t startPage = 0u, pageCount = 0u;
        computeRectPageRange(fbp, fbw, context.frame.psm, x0, y0, x1 - x0 + 1u, y1 - y0 + 1u, startPage, pageCount);
        noteBackendVramPages(this, startPage, pageCount);
        const uint16_t source = encodeFramePixelPSMCT16(r, g, b, a);
        const uint16_t mask = static_cast<uint16_t>(context.frame.fbmsk);
        for (uint32_t y = y0; y <= y1; ++y)
            for (uint32_t x = x0; x <= x1; ++x)
            {
                uint16_t pixel = source;
                if (mask != 0u)
                {
                    const uint16_t old = static_cast<uint16_t>(ReadVramUnlocked(context.frame.psm, fbp, fbw, x, y));
                    pixel = static_cast<uint16_t>((pixel & ~mask) | (old & mask));
                }
                WriteVramUnlocked(context.frame.psm, fbp, fbw, x, y, pixel);
            }
        return true;
    }
    return false;
}

bool GSCpuBackend::CopyFrameToHostRgba(const GSFrameReg &frame,
                                       uint32_t width,
                                       uint32_t height,
                                       std::vector<uint8_t> &outPixels,
                                       bool preserveAlpha,
                                       bool useLocalMemoryLayout,
                                       bool frameBaseIsPages,
                                       bool doubleSourceLines,
                                       uint32_t sourceOriginX,
                                       uint32_t sourceOriginY,
                                       uint32_t sourceHeight) const
{
    if (!m_vram || m_vramSize == 0u)
        return false;

    const uint32_t baseBytes = frameBaseIsPages ? frame.fbp * 8192u : frame.fbp * 256u;
    const uint32_t basePtr = frameBaseIsPages ? GSInternal::framePageBaseToBlock(frame.fbp) : frame.fbp;
    const uint32_t fbw = frame.fbw ? frame.fbw : kHostFrameWidth / 64u;
    const uint32_t bytesPerPixel = (frame.psm == GS_PSM_CT16 || frame.psm == GS_PSM_CT16S) ? 2u : 4u;
    const uint32_t stride = fbw * 64u * bytesPerPixel;

    if (useLocalMemoryLayout &&
        (frame.psm == GS_PSM_CT32 || frame.psm == GS_PSM_CT24) &&
        (basePtr & 31u) == 0u &&
        sourceOriginX == 0u &&
        width <= kHostFrameWidth &&
        height <= kHostFrameHeight &&
        m_vramSize >= 512u * 8192u)
    {
        outPixels.resize(kHostFrameWidth * kHostFrameHeight * 4u);
        const auto &tableC32 = GSMem::GetPageTableC32();
        const uint32_t fbpPages = basePtr >> 5u;
        const uint32_t vramPageCount = std::max<uint32_t>(m_vramSize >> 13u, 1u);
        const bool pow2Pages = (vramPageCount & (vramPageCount - 1u)) == 0u;
        const uint32_t pageMask = vramPageCount - 1u;
        const uint32_t alphaMask = (preserveAlpha && frame.psm != GS_PSM_CT24) ? 0u : 0xFF000000u;
        uint32_t prevSy = 0xFFFFFFFFu;
        const uint8_t *prevRow = nullptr;

        for (uint32_t y = 0u; y < height; ++y)
        {
            uint8_t *dst = outPixels.data() + static_cast<size_t>(y) * kHostFrameWidth * 4u;
            const uint32_t syOffset = (sourceHeight != 0u && sourceHeight != height)
                                          ? ((y * sourceHeight) / height)
                                          : (doubleSourceLines ? (y >> 1u) : y);
            const uint32_t sy = sourceOriginY + syOffset;
            if (sy == prevSy && prevRow != nullptr)
            {
                std::memcpy(dst, prevRow, static_cast<size_t>(width) * 4u);
            }
            else
            {
                const uint16_t *rowOff = tableC32[0][sy & 31u].data();
                const uint32_t pageRow = fbpPages + (sy >> 5u) * fbw;
                uint32_t x = 0u;
                for (uint32_t col = 0u; x < width; ++col)
                {
                    const uint32_t rawPage = pageRow + col;
                    const uint32_t wrapped = pow2Pages ? (rawPage & pageMask) : (rawPage % vramPageCount);
                    const uint8_t *pagePtr = m_vram + (static_cast<size_t>(wrapped) << 13u);
                    const uint32_t chunk = std::min<uint32_t>(64u, width - x);
                    for (uint32_t lx = 0u; lx < chunk; ++lx)
                    {
                        const uint32_t px = loadU32(pagePtr + (static_cast<size_t>(rowOff[lx]) << 2u)) | alphaMask;
                        storeU32(dst + static_cast<size_t>(x + lx) * 4u, px);
                    }
                    x += chunk;
                }
                prevSy = sy;
                prevRow = dst;
            }
            if (width < kHostFrameWidth)
                std::memset(dst + static_cast<size_t>(width) * 4u, 0, static_cast<size_t>(kHostFrameWidth - width) * 4u);
        }
        if (height < kHostFrameHeight)
        {
            std::memset(outPixels.data() + static_cast<size_t>(height) * kHostFrameWidth * 4u,
                        0,
                        static_cast<size_t>(kHostFrameHeight - height) * kHostFrameWidth * 4u);
        }
        return true;
    }

    outPixels.assign(kHostFrameWidth * kHostFrameHeight * 4u, 0u);

    for (uint32_t y = 0; y < height; ++y)
    {
        uint8_t *dst = outPixels.data() + y * kHostFrameWidth * 4u;
        const uint32_t syOffset = (sourceHeight != 0u && sourceHeight != height)
                                      ? ((y * sourceHeight) / height)
                                      : (doubleSourceLines ? (y / 2u) : y);
        const uint32_t sy = sourceOriginY + syOffset;
        for (uint32_t x = 0; x < width; ++x)
        {
            const uint32_t sx = sourceOriginX + x;
            if (frame.psm == GS_PSM_CT32 || frame.psm == GS_PSM_CT24)
            {
                uint32_t color = 0u;
                if (useLocalMemoryLayout)
                    color = ReadVramUnlocked(frame.psm, basePtr, fbw, sx, sy);
                else
                {
                    const uint32_t pixelBytes = frame.psm == GS_PSM_CT24 ? 3u : 4u;
                    const uint64_t offset = static_cast<uint64_t>(baseBytes) + static_cast<uint64_t>(sy) * stride + static_cast<uint64_t>(sx) * pixelBytes;
                    if (offset + pixelBytes > m_vramSize)
                        return false;
                    color = m_vram[offset] | (static_cast<uint32_t>(m_vram[offset + 1u]) << 8u) |
                            (static_cast<uint32_t>(m_vram[offset + 2u]) << 16u);
                    if (pixelBytes == 4u)
                        color |= static_cast<uint32_t>(m_vram[offset + 3u]) << 24u;
                }
                dst[x * 4u] = static_cast<uint8_t>(color);
                dst[x * 4u + 1u] = static_cast<uint8_t>(color >> 8u);
                dst[x * 4u + 2u] = static_cast<uint8_t>(color >> 16u);
                dst[x * 4u + 3u] = preserveAlpha && frame.psm != GS_PSM_CT24 ? static_cast<uint8_t>(color >> 24u) : 255u;
            }
            else if (frame.psm == GS_PSM_CT16 || frame.psm == GS_PSM_CT16S)
            {
                uint16_t color = 0u;
                if (useLocalMemoryLayout)
                    color = static_cast<uint16_t>(ReadVramUnlocked(frame.psm, basePtr, fbw, sx, sy));
                else
                {
                    const uint64_t offset = static_cast<uint64_t>(baseBytes) + static_cast<uint64_t>(sy) * stride + static_cast<uint64_t>(sx) * 2u;
                    if (offset + 2u > m_vramSize)
                        return false;
                    std::memcpy(&color, m_vram + offset, sizeof(color));
                }
                const uint32_t r = color & 31u;
                const uint32_t g = (color >> 5u) & 31u;
                const uint32_t b = (color >> 10u) & 31u;
                dst[x * 4u] = static_cast<uint8_t>((r << 3u) | (r >> 2u));
                dst[x * 4u + 1u] = static_cast<uint8_t>((g << 3u) | (g >> 2u));
                dst[x * 4u + 2u] = static_cast<uint8_t>((b << 3u) | (b >> 2u));
                dst[x * 4u + 3u] = preserveAlpha ? ((color & 0x8000u) ? 0x80u : 0u) : 255u;
            }
            else
            {
                outPixels.clear();
                return false;
            }
        }
    }
    return true;
}

PresentationFrame GSCpuBackend::Present(const GSPresentationRequest &request)
{
    // Snapshot local memory under the backend lock, then perform the expensive
    // display conversion without holding the producer-side raster lock.
    const auto &cfg = gsEnv();
    thread_local std::vector<uint8_t> snapshot;
    thread_local std::vector<uint32_t> channelShuffleSnapshot;

    struct PresentFrameCache
    {
        const GSCpuBackend *backend = nullptr;
        const uint8_t *vramPtr = nullptr;
        uint32_t vramSize = 0u;
        uint64_t vramSeq = 0u;
        uint64_t pmode = 0u;
        uint64_t smode2 = 0u;
        uint64_t dispfb1 = 0u;
        uint64_t dispfb2 = 0u;
        uint64_t display1 = 0u;
        uint64_t display2 = 0u;
        uint32_t bgcolor = 0u;
        bool fieldOdd = false;
        bool hasPreferredSource = false;
        uint32_t preferredDestFbp = 0u;
        uint16_t preferredFbp = 0u;
        uint8_t preferredFbw = 0u;
        uint8_t preferredPsm = 0u;
        bool raceMode = false;
        bool raceMinVsyncMet = false;
        bool raceSnapshotFallback = false;
        bool raceHudOverlay = false;
        bool channelShuffleHle = false;
        bool hasSceneFrame = false;
        uint32_t lastSceneFbp = 0u;
        uint32_t channelShuffleFbp = 0u;
        bool raceSlotValid = false;
        bool forceDisplayFbp = false;
        uint32_t forcedFbp = 0u;
        uint32_t forcedFbw = 0u;
        uint32_t forcedPsm = 0u;
        std::array<GSFrameReg, 2> contextFrames{};
        uint32_t frontNonBlack = 0u;
        PresentationFrame frame{};
        bool valid = false;

        bool raceValid = false;
        const GSCpuBackend *raceBackend = nullptr;
        uint64_t raceSeq = 0u;
        uint32_t raceHudDraws = 0u;
        uint32_t raceSceneHeight = 0u;
        uint32_t raceOutHeight = 0u;
        bool raceApplyHud = false;
        PresentationFrame raceFrame{};
    };
    thread_local PresentFrameCache s_presentCache;

    uint32_t channelShuffleFbp = 0u;
    uint32_t lastSceneFbp = 0u;
    bool hasSceneFrame = false;
    s_presentRaceSlotValid = false;
    s_presentRaceSlot.sequence = 0u;
    s_presentRaceSlot.sceneComplete = false;

    const GSPmodeState pmode = decodePmode(request.pmode);
    const GSSmode2State smode2 = decodeSMode2(request.smode2);
    const bool fieldMode = smode2.interlaced && !smode2.frameMode;
    const bool oddField = fieldMode && ((request.vsyncTick & 1ull) != 0ull);
    const GSFrameReg df1 = decodeDisplayFrame(request.dispfb1);
    const GSFrameReg df2 = decodeDisplayFrame(request.dispfb2);
    bool valid1 = pmode.enableCrt1 && hasDisplaySetup(request.display1, df1);
    bool valid2 = pmode.enableCrt2 && hasDisplaySetup(request.display2, df2);
    if (!valid1 && !valid2)
    {
        if (hasDisplaySetup(request.display1, df1))
            valid1 = true;
        else if (hasDisplaySetup(request.display2, df2))
            valid2 = true;
    }

    const uint32_t raceFallbackFbp = cfg.hasRaceFrameFbp ? cfg.raceFrameFbp : 241u;
    const bool raceMinVsyncMet = cfg.raceFrameFallback && (request.vsyncTick >= cfg.raceMinVsync);

    bool skipSnapshotCopy = false;
    uint64_t presentVramSeq = 0u;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_vram || m_vramSize == 0u)
            return {};

        if (gs_gpu::GpuFrameBridge::instance().isEnabled() && m_deferred)
        {
            const uint32_t curDispFbp = valid2 ? df2.fbp
                                               : (valid1 ? df1.fbp
                                                         : static_cast<uint32_t>(request.dispfb2 & 0x1FFu));
            const bool dispFlipped = (curDispFbp != m_deferred->lastGpuPresentDispFbp);
            const bool singleBufferTimeout = (m_deferred->lastGpuPresentVsync != ~0ull &&
                                              request.vsyncTick > m_deferred->lastGpuPresentVsync + 8u);
            if (dispFlipped || singleBufferTimeout)
            {
                m_deferred->lastGpuPresentDispFbp = curDispFbp;
                m_deferred->lastGpuPresentVsync = request.vsyncTick;
                if (!m_deferred->prims.empty())
                    FlushDeferredUnlocked();
                const bool alreadyActive3D = gs_gpu::GpuFrameBridge::instance().isActive3D();
                if (!alreadyActive3D && m_deferred->gpuFrame.hasScene3D)
                {
                    // Bootstrap first 3D frame immediately on its display flip (discarding non-3D menu batches).
                    m_deferred->publishGpuFrameIfReady(cfg.perfDiag, dispFlipped);
                }
                else if (m_deferred->gpuFrame.hasScene3D)
                {
                    const bool alreadySawFlip = m_deferred->gpuFrameSawResolveOrFlip;
                    m_deferred->gpuFrameSawResolveOrFlip = true;
                    if (singleBufferTimeout || (dispFlipped && alreadySawFlip))
                    {
                        if (m_deferred->gpuFrame.hasHud || m_deferred->gpuFrame.vertices.size() >= 300u)
                        {
                            // Publish the trailing 3D frame so gpuFrame is cleared; if no new FBP 241
                            // 3D pass arrives on subsequent flips, we will cleanly exit GPU 3D mode.
                            m_deferred->gpuFlipsWithoutScene3D = 0u;
                            m_deferred->publishGpuFrameIfReady(cfg.perfDiag, true);
                        }
                        else
                        {
                            const uint32_t misses = m_deferred->gpuFlipsWithoutScene3D + 1u;
                            m_deferred->discardGpuFrame();
                            m_deferred->gpuFlipsWithoutScene3D = misses;
                            const uint32_t exitThreshold = dispFlipped ? 2u : 4u;
                            if (m_deferred->gpuFlipsWithoutScene3D >= exitThreshold)
                            {
                                m_deferred->discardGpuFrame();
                                gs_gpu::GpuFrameBridge::instance().markNon3DFrame();
                            }
                        }
                    }
                    else
                    {
                        m_deferred->gpuFlipsWithoutScene3D = 0u;
                    }
                }
                else if (m_deferred->gpuFrame.isMenuScene)
                {
                    // Only publish here if the completed buffer is the exact buffer now being
                    // displayed (or on single-buffer timeout). Never slice an in-progress backbuffer!
                    if (singleBufferTimeout || (dispFlipped && m_deferred->menuTargetFbp == curDispFbp))
                    {
                        if (!m_deferred->publishGpuMenuFrameIfReady(singleBufferTimeout) && dispFlipped)
                        {
                            gs_gpu::GpuFrameBridge::instance().markNonMenuFrame();
                        }
                    }
                    if (alreadyActive3D)
                    {
                        ++m_deferred->gpuFlipsWithoutScene3D;
                        const uint32_t exitThreshold = dispFlipped ? 2u : 4u;
                        if (m_deferred->gpuFlipsWithoutScene3D >= exitThreshold)
                        {
                            gs_gpu::GpuFrameBridge::instance().markNon3DFrame();
                        }
                    }
                }
                else
                {
                    // Exit GPU 3D mode after 2 genuine display flips with no 3D scene (~33ms),
                    // or after 4 consecutive single-buffer timeouts (~600ms) for single-buffered
                    // 2D menus / MPEG movie backdrops (e.g., returning from Replay -> Main Menu).
                    if (dispFlipped)
                    {
                        gs_gpu::GpuFrameBridge::instance().markNonMenuFrame();
                    }
                    ++m_deferred->gpuFlipsWithoutScene3D;
                    const uint32_t exitThreshold = dispFlipped ? 2u : 4u;
                    if (m_deferred->gpuFlipsWithoutScene3D >= exitThreshold)
                    {
                        m_deferred->discardGpuFrame();
                        gs_gpu::GpuFrameBridge::instance().markNon3DFrame();
                    }
                }
            }

            // When GPU hardware 3D rendering is actively presenting to the host,
            // skip the expensive 4 MB VRAM memcpy + 640x448 CPU display conversion
            // unless frame-integrity diagnostics explicitly request CPU frames.
            static const bool forceCpuPresentForDiag = [] {
                const char *v = std::getenv("GT3_FRAME_INTEGRITY_DIAG");
                return v && v[0] == '1';
            }();
            if (!forceCpuPresentForDiag &&
                (gs_gpu::GpuFrameBridge::instance().isActive3D() ||
                 (gs_gpu::GpuFrameBridge::instance().isMenuGpuEnabled() &&
                  gs_gpu::GpuFrameBridge::instance().isActiveMenu() &&
                  m_deferred->lastMenuPublishedFullCover)))
            {
                return {};
            }
        }

        if (cfg.raceFrameFallback)
        {
            if (cfg.raceSnapshotFallback)
                channelShuffleSnapshot = m_channelShuffleSourceSnapshot;
            channelShuffleFbp = m_channelShuffleSourceFbp;
            lastSceneFbp = m_lastSceneFbp;
            hasSceneFrame = m_hasSceneFrame;

            std::lock_guard<std::mutex> raceLock(s_raceBackendMutex);
            auto it = s_raceBackendStates.find(this);
            if (it != s_raceBackendStates.end())
            {
                auto &state = it->second;
                const bool v1 = pmode.enableCrt1 && hasDisplaySetup(request.display1, df1);
                const bool v2 = pmode.enableCrt2 && hasDisplaySetup(request.display2, df2);
                uint32_t targetFbp = 0xFFFFFFFFu;
                if (v2 && (df2.fbp == 0u || df2.fbp == 160u))
                    targetFbp = df2.fbp;
                else if (v1 && (df1.fbp == 0u || df1.fbp == 160u))
                    targetFbp = df1.fbp;
                else if (!v1 && !v2)
                {
                    if (df2.fbp == 0u || df2.fbp == 160u)
                        targetFbp = df2.fbp;
                    else if (df1.fbp == 0u || df1.fbp == 160u)
                        targetFbp = df1.fbp;
                }

                const bool hasAnyValidRaceSlot =
                    m_hasSceneFrame ||
                    state.stagingSlots[0].valid || state.stagingSlots[1].valid ||
                    state.publishedSlots[0].valid || state.publishedSlots[1].valid ||
                    state.activeSceneTriBatches > 0u;

                bool expired = false;
                if ((v1 || v2) && targetFbp == 0xFFFFFFFFu && state.lastPresentedTargetFbp != 0xFFFFFFFFu)
                {
                    clearAllRaceSlotsUnlocked(state);
                    m_nonShuffleDisplayDraws = 0u;
                    m_nonShuffleResolvePasses = 0u;
                    m_hasSceneFrame = false;
                    hasSceneFrame = false;
                    state.lastPresentedTargetFbp = 0xFFFFFFFFu;
                    expired = true;
                }
                else if (!hasAnyValidRaceSlot)
                {
                    m_nonShuffleDisplayDraws = 0u;
                    m_nonShuffleResolvePasses = 0u;
                    state.lastPresentVsync = request.vsyncTick;
                    if (targetFbp == 0u || targetFbp == 160u)
                        state.lastPresentedTargetFbp = targetFbp;
                }
                else if ((targetFbp == 0u || targetFbp == 160u) && request.vsyncTick != state.lastPresentVsync)
                {
                    if (m_nonShuffleResolvePasses > 0u)
                        state.seenNonShuffleResolveSinceT8h = true;
                    if ((state.lastPresentedTargetFbp == 0u || state.lastPresentedTargetFbp == 160u) &&
                        targetFbp != state.lastPresentedTargetFbp)
                    {
                        if (m_nonShuffleDisplayDraws > state.nonShuffleDrawsAtLastFlip ||
                            m_nonShuffleResolvePasses > state.nonShuffleResolvesAtLastFlip)
                            ++state.flipsWithoutShuffle;
                        state.nonShuffleDrawsAtLastFlip = m_nonShuffleDisplayDraws;
                        state.nonShuffleResolvesAtLastFlip = m_nonShuffleResolvePasses;
                        state.singleBufferFramesWithoutShuffle = 0u;
                    }
                    else if (m_nonShuffleResolvePasses > state.nonShuffleResolvesAtLastVsync ||
                             (state.activeSceneTriBatches == 0u &&
                              m_nonShuffleDisplayDraws > state.nonShuffleDrawsAtLastVsync + 8u))
                    {
                        ++state.singleBufferFramesWithoutShuffle;
                    }
                    else if (!state.seenNonShuffleResolveSinceT8h && state.activeSceneTriBatches > 0u)
                    {
                        state.singleBufferFramesWithoutShuffle = 0u;
                    }
                    state.nonShuffleDrawsAtLastVsync = m_nonShuffleDisplayDraws;
                    state.nonShuffleResolvesAtLastVsync = m_nonShuffleResolvePasses;
                    state.lastPresentVsync = request.vsyncTick;
                    ++state.vsyncsWithoutShuffle;

                    // A slow 3D pass may span many host display flips while T8H
                    // is still active, unless live non-T8H resolves replaced it.
                    if (!state.seenNonShuffleResolveSinceT8h && state.activeSceneTriBatches > 0u)
                    {
                        state.flipsWithoutShuffle = 0u;
                        state.singleBufferFramesWithoutShuffle = 0u;
                    }

                    if ((state.seenNonShuffleResolveSinceT8h && state.flipsWithoutShuffle >= 2u) ||
                        state.flipsWithoutShuffle >= 3u ||
                        state.singleBufferFramesWithoutShuffle >= 6u ||
                        (m_nonShuffleDisplayDraws > 0u && state.vsyncsWithoutShuffle >= 180u))
                    {
                        const bool hadValidRaceSlot =
                            state.stagingSlots[0].valid || state.stagingSlots[1].valid ||
                            state.publishedSlots[0].valid || state.publishedSlots[1].valid;
                        if (cfg.perfDiag && hadValidRaceSlot)
                        {
                            g_gsPerfRaceCounters.invalidateCalls.fetch_add(1u, std::memory_order_relaxed);
                            std::cerr << "[GT3-RACE-INV] reason=t8h-stopped flips=" << state.flipsWithoutShuffle
                                      << " single=" << state.singleBufferFramesWithoutShuffle
                                      << " resolves=" << m_nonShuffleResolvePasses << "\n";
                        }
                        clearAllRaceSlotsUnlocked(state);
                        m_nonShuffleDisplayDraws = 0u;
                        m_nonShuffleResolvePasses = 0u;
                        m_hasSceneFrame = false;
                        hasSceneFrame = false;
                        state.lastPresentedTargetFbp = targetFbp;
                        expired = true;
                    }
                }

                const RaceDisplaySlot *chosen = nullptr;
                if (!expired && (targetFbp == 0u || targetFbp == 160u))
                {
                    const size_t targetIdx = (targetFbp == 160u) ? 1u : 0u;
                    auto &frontCand = state.stagingSlots[targetIdx];
                    if (frontCand.valid && frontCand.sceneComplete &&
                        (!frontCand.published || frontCand.hudDrawCount != state.publishedSlots[targetIdx].hudDrawCount) &&
                        (!cfg.raceHudOverlay || !frontCand.wasActiveFrontAtShuffle || frontCand.hudDrawCount > 0u))
                    {
                        publishRaceSlotUnlocked(state, frontCand, "dispfb-flip");
                    }
                    auto &backCand = state.stagingSlots[targetIdx ^ 1u];
                    const auto &primaryPub = state.publishedSlots[targetIdx];
                    if (backCand.valid && backCand.sceneComplete &&
                        (!backCand.published || backCand.hudDrawCount != state.publishedSlots[targetIdx ^ 1u].hudDrawCount) &&
                        (backCand.hudDrawCount >= 64u || !primaryPub.valid || !primaryPub.sceneComplete))
                    {
                        publishRaceSlotUnlocked(state, backCand, "hud-pass-complete");
                    }
                    state.lastPresentedTargetFbp = targetFbp;

                    const auto &primary = state.publishedSlots[targetIdx];
                    const auto &secondary = state.publishedSlots[targetIdx ^ 1u];
                    if (secondary.valid && secondary.sceneComplete &&
                        secondary.hudDrawCount >= 64u &&
                        (!primary.valid || !primary.sceneComplete || secondary.sequence > primary.sequence))
                    {
                        chosen = &secondary;
                    }
                    else if (primary.valid && primary.sceneComplete)
                    {
                        chosen = &primary;
                    }
                    else if (secondary.valid && secondary.sceneComplete)
                    {
                        chosen = &secondary;
                    }
                }
                else if (!expired)
                {
                    const auto &p0 = state.publishedSlots[0];
                    const auto &p1 = state.publishedSlots[1];
                    if (p0.valid && p0.sceneComplete && p1.valid && p1.sceneComplete)
                        chosen = (p1.sequence >= p0.sequence) ? &p1 : &p0;
                    else if (p0.valid && p0.sceneComplete)
                        chosen = &p0;
                    else if (p1.valid && p1.sceneComplete)
                        chosen = &p1;
                }

                if (chosen)
                {
                    // Present only generation-published end-of-pass snapshots
                    // paired with their completed post-shuffle HUD masks.
                    if (s_presentRaceSlot.sequence != chosen->sequence ||
                        s_presentRaceSlot.hudDrawCount != chosen->hudDrawCount)
                        s_presentRaceSlot = *chosen;
                    s_presentRaceSlotValid = true;
                }
                else
                {
                    s_presentRaceSlotValid = false;
                }
            }
        }

        const bool raceSlotActive =
            cfg.raceFrameFallback &&
            !cfg.hasForceDisplayFbp &&
            !cfg.raceSnapshotFallback &&
            raceMinVsyncMet &&
            hasSceneFrame &&
            (lastSceneFbp == raceFallbackFbp || channelShuffleFbp == raceFallbackFbp) &&
            s_presentRaceSlotValid &&
            s_presentRaceSlot.sceneComplete &&
            s_presentRaceSlot.sceneRgb.size() >= 640u * 448u;

        if (raceSlotActive)
        {
            const uint32_t outH = cfg.hasDisplayHeight
                                      ? std::clamp<uint32_t>(cfg.displayHeight, 1u, kHostFrameHeight)
                                      : kDefaultDisplayHeight;
            const bool rV2 = pmode.enableCrt2 && hasDisplaySetup(request.display2, df2);
            const uint64_t activeDisplay = rV2 ? request.display2 : request.display1;
            const uint32_t rawDh = static_cast<uint32_t>((activeDisplay >> 44) & 0x07FFu) + 1u;
            const uint32_t useSceneHeight =
                (rawDh >= 448u && rawDh <= s_presentRaceSlot.sceneHeight)
                    ? rawDh
                    : std::min<uint32_t>(448u, s_presentRaceSlot.sceneHeight);
            const uint32_t hudHeight = s_presentRaceSlot.shuffleHeight;
            const bool applyHud = cfg.raceHudOverlay &&
                                  (s_presentRaceSlot.fbp == 0u || s_presentRaceSlot.fbp == 160u) &&
                                  s_presentRaceSlot.hudRgb.size() >= 640u * hudHeight &&
                                  s_presentRaceSlot.hudMask.size() >= 640u * hudHeight;

            if (s_presentCache.raceValid &&
                s_presentCache.raceBackend == this &&
                s_presentCache.raceSeq == s_presentRaceSlot.sequence &&
                s_presentCache.raceHudDraws == s_presentRaceSlot.hudDrawCount &&
                s_presentCache.raceSceneHeight == useSceneHeight &&
                s_presentCache.raceOutHeight == outH &&
                s_presentCache.raceApplyHud == applyHud)
            {
                if (cfg.perfDiag)
                {
                    g_gsPerfRaceCounters.presentCachedHits.fetch_add(1u, std::memory_order_relaxed);
                    g_gsPerfRaceCounters.lastPresentedSeq.store(s_presentRaceSlot.sequence, std::memory_order_relaxed);
                }
                return s_presentCache.raceFrame;
            }

            // Probe for at least one non-black displayed pixel so visible race frames skip
            // flushing queued back-buffer draws and copying 4 MiB of VRAM cleanly.
            bool hasVisibleRacePixel = false;
            const uint32_t outW = 640u;
            auto probePixel = [&](uint32_t x, uint32_t outY) noexcept -> bool
            {
                const uint32_t sceneY = std::min<uint32_t>((outY * useSceneHeight) / outH, s_presentRaceSlot.sceneHeight - 1u);
                const uint32_t hudY = sceneY >> 1u;
                if (applyHud && hudY < hudHeight &&
                    s_presentRaceSlot.hudMask[static_cast<size_t>(hudY) * outW + x] != 0u)
                {
                    return (s_presentRaceSlot.hudRgb[static_cast<size_t>(hudY) * outW + x] & 0x00FFFFFFu) != 0u;
                }
                return (s_presentRaceSlot.sceneRgb[static_cast<size_t>(sceneY) * outW + x] & 0x00FFFFFFu) != 0u;
            };
            for (uint32_t oy = 0u; oy < outH && !hasVisibleRacePixel; oy += 16u)
            {
                for (uint32_t ox = 0u; ox < outW; ox += 16u)
                {
                    if (probePixel(ox, oy))
                    {
                        hasVisibleRacePixel = true;
                        break;
                    }
                }
            }
            if (!hasVisibleRacePixel)
            {
                for (uint32_t oy = 0u; oy < outH && !hasVisibleRacePixel; ++oy)
                {
                    for (uint32_t ox = 0u; ox < outW; ++ox)
                    {
                        if (probePixel(ox, oy))
                        {
                            hasVisibleRacePixel = true;
                            break;
                        }
                    }
                }
            }
            skipSnapshotCopy = hasVisibleRacePixel;
        }

        if (!skipSnapshotCopy && m_deferred && !m_deferred->prims.empty())
        {
            const bool checkContextFrames =
                ((valid1 && df1.fbp == 0u) || (valid2 && df2.fbp == 0u)) &&
                (!s_presentCache.valid || s_presentCache.backend != this ||
                 s_presentCache.frontNonBlack < 5000u ||
                 s_presentCache.frame.sourceFbp != s_presentCache.frame.displayFbp);
            bool touchesDisplay = false;
            for (const DeferredStateEntry &st : m_deferred->states)
            {
                const uint32_t fbp = st.state.context.frame.fbp;
                if ((cfg.hasForceDisplayFbp && fbp == cfg.forceDisplayFbp) ||
                    (valid1 && fbp == df1.fbp) ||
                    (valid2 && fbp == df2.fbp) ||
                    (request.hasPreferredSource && fbp == (request.preferredSource.fbp >> 5u) &&
                     ((valid1 && request.preferredDestFbp == df1.fbp) ||
                      (valid2 && request.preferredDestFbp == df2.fbp))) ||
                    (raceMinVsyncMet && hasSceneFrame &&
                     (!cfg.channelShuffleHle || !cfg.raceHudOverlay) &&
                     fbp == raceFallbackFbp))
                {
                    touchesDisplay = true;
                    break;
                }
                if (checkContextFrames)
                {
                    for (const GSFrameReg &c : request.contextFrames)
                    {
                        if (fbp == c.fbp)
                        {
                            touchesDisplay = true;
                            break;
                        }
                    }
                    if (touchesDisplay)
                        break;
                }
            }
            if (touchesDisplay)
                FlushDeferredUnlocked();
        }

        presentVramSeq = loadBackendVramGlobalSeq(this);
        if (!skipSnapshotCopy)
        {
            const bool interlacedFrameMode = smode2.interlaced && smode2.frameMode;
            const bool doubleSourceLines = interlacedFrameMode && cfg.doubleSourcePresent;
            uint32_t width1 = 0u, height1 = 0u, sourceHeight1 = 0u;
            uint32_t width2 = 0u, height2 = 0u, sourceHeight2 = 0u;
            if (valid1)
                decodeDisplayMetrics(request.display1, interlacedFrameMode, cfg.doubleSourcePresent, width1, height1, sourceHeight1);
            if (valid2)
                decodeDisplayMetrics(request.display2, interlacedFrameMode, cfg.doubleSourcePresent, width2, height2, sourceHeight2);

            auto computeMaxSy = [&](const GSDisplayReadOrigin &origin, uint32_t height, uint32_t sourceHeight) noexcept -> int
            {
                const uint32_t effH = std::max<uint32_t>(1u, height);
                const uint32_t yMax = effH - 1u;
                const uint32_t syOff = (sourceHeight != 0u && sourceHeight != effH)
                                           ? ((yMax * sourceHeight) / effH)
                                           : (doubleSourceLines ? (yMax / 2u) : yMax);
                return static_cast<int>(origin.y + syOff);
            };

            if (cfg.hasForceDisplayFbp)
            {
                const uint32_t fbw = cfg.hasForceDisplayFbw ? cfg.forceDisplayFbw : 10u;
                const uint8_t psm = static_cast<uint8_t>(cfg.hasForceDisplayPsm ? cfg.forceDisplayPsm : GS_PSM_CT24);
                presentVramSeq = mixBackendFbPageSeq(this, presentVramSeq, cfg.forceDisplayFbp, fbw, psm, 447);
            }
            if (raceMinVsyncMet && hasSceneFrame &&
                (lastSceneFbp == raceFallbackFbp || channelShuffleFbp == raceFallbackFbp) &&
                (!cfg.channelShuffleHle || !cfg.raceHudOverlay))
            {
                presentVramSeq = mixBackendFbPageSeq(this, presentVramSeq, raceFallbackFbp, 10u, GS_PSM_CT32, 447);
            }
            auto mixRawVramPageSample = [&](uint64_t hash, uint32_t fbp) noexcept -> uint64_t
            {
                const size_t pageOff = static_cast<size_t>(fbp) * 8192u;
                if (pageOff + 16u <= m_vramSize)
                {
                    uint64_t w0 = 0u, w1 = 0u;
                    std::memcpy(&w0, m_vram + pageOff, sizeof(w0));
                    std::memcpy(&w1, m_vram + pageOff + 8u, sizeof(w1));
                    hash = (hash ^ w0) * 1099511628211ull;
                    hash = (hash ^ w1) * 1099511628211ull;
                }
                return hash;
            };
            if (valid1)
            {
                const GSDisplayReadOrigin origin1 = decodeDisplayReadOrigin(request.dispfb1);
                const int maxY1 = computeMaxSy(origin1, height1, sourceHeight1);
                presentVramSeq = mixBackendFbPageSeq(
                    this, presentVramSeq, df1.fbp, df1.fbw ? df1.fbw : (kHostFrameWidth / 64u), df1.psm, maxY1);
                presentVramSeq = mixRawVramPageSample(presentVramSeq, df1.fbp);
            }
            if (valid2)
            {
                const GSDisplayReadOrigin origin2 = decodeDisplayReadOrigin(request.dispfb2);
                const int maxY2 = computeMaxSy(origin2, height2, sourceHeight2);
                presentVramSeq = mixBackendFbPageSeq(
                    this, presentVramSeq, df2.fbp, df2.fbw ? df2.fbw : (kHostFrameWidth / 64u), df2.psm, maxY2);
                presentVramSeq = mixRawVramPageSample(presentVramSeq, df2.fbp);
            }
            if (request.hasPreferredSource)
            {
                const int prefMaxY = std::max(
                    valid1 ? computeMaxSy(GSDisplayReadOrigin{}, height1, sourceHeight1) : 0,
                    valid2 ? computeMaxSy(GSDisplayReadOrigin{}, height2, sourceHeight2) : 0);
                presentVramSeq = mixBackendFbPageSeq(
                    this, presentVramSeq, request.preferredSource.fbp,
                    request.preferredSource.fbw ? request.preferredSource.fbw : (kHostFrameWidth / 64u),
                    request.preferredSource.psm, prefMaxY);
                presentVramSeq = mixRawVramPageSample(presentVramSeq, request.preferredSource.fbp);
            }
            const bool mayUseContextFallback =
                ((valid1 && df1.fbp == 0u) || (valid2 && df2.fbp == 0u)) &&
                (!s_presentCache.valid || s_presentCache.backend != this ||
                 s_presentCache.frontNonBlack < 5000u ||
                 s_presentCache.frame.sourceFbp != s_presentCache.frame.displayFbp);
            if (mayUseContextFallback)
            {
                const uint32_t checkW = valid1 ? width1 : width2;
                const int checkMaxY = valid1
                                          ? computeMaxSy(GSDisplayReadOrigin{}, height1, sourceHeight1)
                                          : computeMaxSy(GSDisplayReadOrigin{}, height2, sourceHeight2);
                for (const GSFrameReg &c : request.contextFrames)
                {
                    if (c.fbw != 0u && c.fbw * 64u >= checkW)
                        presentVramSeq = mixBackendFbPageSeq(this, presentVramSeq, c.fbp, c.fbw, c.psm, checkMaxY);
                }
            }

            auto contextFramesMatch = [&]() noexcept -> bool
            {
                for (size_t i = 0u; i < 2u; ++i)
                {
                    const auto &a = s_presentCache.contextFrames[i];
                    const auto &b = request.contextFrames[i];
                    if (a.fbp != b.fbp || a.fbw != b.fbw || a.psm != b.psm)
                        return false;
                }
                return true;
            };
            const bool preferredMatches =
                (s_presentCache.hasPreferredSource == request.hasPreferredSource) &&
                (!request.hasPreferredSource ||
                 (s_presentCache.preferredDestFbp == request.preferredDestFbp &&
                  s_presentCache.preferredFbp == request.preferredSource.fbp &&
                  s_presentCache.preferredFbw == request.preferredSource.fbw &&
                  s_presentCache.preferredPsm == request.preferredSource.psm));
            const bool forcedMatches =
                (s_presentCache.forceDisplayFbp == cfg.hasForceDisplayFbp) &&
                (!cfg.hasForceDisplayFbp ||
                 (s_presentCache.forcedFbp == cfg.forceDisplayFbp &&
                  s_presentCache.forcedFbw == (cfg.hasForceDisplayFbw ? cfg.forceDisplayFbw : 10u) &&
                  s_presentCache.forcedPsm == (cfg.hasForceDisplayPsm ? cfg.forceDisplayPsm : GS_PSM_CT24)));

            if (s_presentCache.valid &&
                s_presentCache.backend == this &&
                s_presentCache.vramPtr == m_vram &&
                s_presentCache.vramSize == m_vramSize &&
                s_presentCache.vramSeq == presentVramSeq &&
                s_presentCache.pmode == request.pmode &&
                s_presentCache.smode2 == request.smode2 &&
                s_presentCache.dispfb1 == request.dispfb1 &&
                s_presentCache.dispfb2 == request.dispfb2 &&
                s_presentCache.display1 == request.display1 &&
                s_presentCache.display2 == request.display2 &&
                s_presentCache.bgcolor == request.bgcolor &&
                s_presentCache.fieldOdd == oddField &&
                preferredMatches &&
                forcedMatches &&
                s_presentCache.raceMode == cfg.raceFrameFallback &&
                s_presentCache.raceMinVsyncMet == raceMinVsyncMet &&
                s_presentCache.raceSnapshotFallback == cfg.raceSnapshotFallback &&
                s_presentCache.raceHudOverlay == cfg.raceHudOverlay &&
                s_presentCache.channelShuffleHle == cfg.channelShuffleHle &&
                s_presentCache.hasSceneFrame == hasSceneFrame &&
                s_presentCache.lastSceneFbp == lastSceneFbp &&
                s_presentCache.channelShuffleFbp == channelShuffleFbp &&
                s_presentCache.raceSlotValid == s_presentRaceSlotValid &&
                contextFramesMatch())
            {
                if (cfg.perfDiag)
                {
                    g_gsPerfRaceCounters.presentOtherHits.fetch_add(1u, std::memory_order_relaxed);
                    g_gsPerfRaceCounters.lastOtherFbp.store(df2.fbp, std::memory_order_relaxed);
                }
                return s_presentCache.frame;
            }

            snapshot.resize(m_vramSize);
            if (!cfg.raceFrameFallback &&
                !cfg.hasForceDisplayFbp &&
                !request.hasPreferredSource &&
                !mayUseContextFallback &&
                m_vramSize == 512u * 8192u &&
                (valid1 || valid2))
            {
                std::array<uint64_t, 8> copyPages{};
                auto markDisplayPages = [&](uint32_t fbp, uint32_t fbw, uint8_t psm, int maxY) noexcept
                {
                    uint32_t s = 0u, e = 0u;
                    computeFbPageRange(fbp, fbw ? fbw : (kHostFrameWidth / 64u), psm, 0, std::max(0, maxY), s, e);
                    const uint32_t span = std::min<uint32_t>(512u, (e > s) ? (e - s) : 1u);
                    for (uint32_t i = 0u; i < span; ++i)
                    {
                        const uint32_t p = (s + i) & 511u;
                        copyPages[p >> 6u] |= (1ull << (p & 63u));
                    }
                };
                if (valid1)
                    markDisplayPages(df1.fbp, df1.fbw, df1.psm, computeMaxSy(decodeDisplayReadOrigin(request.dispfb1), height1, sourceHeight1));
                if (valid2)
                    markDisplayPages(df2.fbp, df2.fbw, df2.psm, computeMaxSy(decodeDisplayReadOrigin(request.dispfb2), height2, sourceHeight2));

                uint32_t p = 0u;
                while (p < 512u)
                {
                    if ((copyPages[p >> 6u] & (1ull << (p & 63u))) == 0ull)
                    {
                        ++p;
                        continue;
                    }
                    const uint32_t runStart = p;
                    while (p < 512u && (copyPages[p >> 6u] & (1ull << (p & 63u))) != 0ull)
                        ++p;
                    const size_t byteOff = static_cast<size_t>(runStart) * 8192u;
                    const size_t byteLen = static_cast<size_t>(p - runStart) * 8192u;
                    std::memcpy(snapshot.data() + byteOff, m_vram + byteOff, byteLen);
                }
            }
            else
            {
                std::memcpy(snapshot.data(), m_vram, m_vramSize);
            }
        }
    }

    if (!skipSnapshotCopy && snapshot.empty())
        return {};

    thread_local GSCpuBackend snapshotBackend;
    static thread_local bool s_snapshotBackendInitialized = false;
    if (!s_snapshotBackendInitialized)
    {
        if (snapshot.empty())
            snapshot.resize(m_vramSize, 0u);
        snapshotBackend.Initialize(snapshot.data(), static_cast<uint32_t>(snapshot.size()));
        s_snapshotBackendInitialized = true;
    }
    else
    {
        snapshotBackend.m_vram = snapshot.data();
        snapshotBackend.m_vramSize = static_cast<uint32_t>(snapshot.size());
    }
    if (cfg.raceFrameFallback)
    {
        if (cfg.raceSnapshotFallback)
            snapshotBackend.m_channelShuffleSourceSnapshot = std::move(channelShuffleSnapshot);
        snapshotBackend.m_channelShuffleSourceFbp = channelShuffleFbp;
        snapshotBackend.m_channelShuffleSourceDirty = false;
        snapshotBackend.m_lastSceneFbp = lastSceneFbp;
        snapshotBackend.m_hasSceneFrame = hasSceneFrame;
    }
    PresentationFrame result = snapshotBackend.PresentFromLocalMemory(request);
    if (skipSnapshotCopy && result.usedPreferred && result.sourceFbp == raceFallbackFbp && !result.pixels.empty())
    {
        const uint32_t outH = cfg.hasDisplayHeight
                                  ? std::clamp<uint32_t>(cfg.displayHeight, 1u, kHostFrameHeight)
                                  : kDefaultDisplayHeight;
        const bool rV2 = pmode.enableCrt2 && hasDisplaySetup(request.display2, df2);
        const uint64_t activeDisplay = rV2 ? request.display2 : request.display1;
        const uint32_t rawDh = static_cast<uint32_t>((activeDisplay >> 44) & 0x07FFu) + 1u;
        const uint32_t useSceneHeight =
            (rawDh >= 448u && rawDh <= s_presentRaceSlot.sceneHeight)
                ? rawDh
                : std::min<uint32_t>(448u, s_presentRaceSlot.sceneHeight);
        const uint32_t hudHeight = s_presentRaceSlot.shuffleHeight;
        const bool applyHud = cfg.raceHudOverlay &&
                              (s_presentRaceSlot.fbp == 0u || s_presentRaceSlot.fbp == 160u) &&
                              s_presentRaceSlot.hudRgb.size() >= 640u * hudHeight &&
                              s_presentRaceSlot.hudMask.size() >= 640u * hudHeight;
        s_presentCache.raceValid = true;
        s_presentCache.raceBackend = this;
        s_presentCache.raceSeq = s_presentRaceSlot.sequence;
        s_presentCache.raceHudDraws = s_presentRaceSlot.hudDrawCount;
        s_presentCache.raceSceneHeight = useSceneHeight;
        s_presentCache.raceOutHeight = outH;
        s_presentCache.raceApplyHud = applyHud;
        s_presentCache.raceFrame = result;
    }
    else if (!skipSnapshotCopy)
    {
        s_presentCache.valid = true;
        s_presentCache.backend = this;
        s_presentCache.vramPtr = m_vram;
        s_presentCache.vramSize = m_vramSize;
        s_presentCache.vramSeq = presentVramSeq;
        s_presentCache.pmode = request.pmode;
        s_presentCache.smode2 = request.smode2;
        s_presentCache.dispfb1 = request.dispfb1;
        s_presentCache.dispfb2 = request.dispfb2;
        s_presentCache.display1 = request.display1;
        s_presentCache.display2 = request.display2;
        s_presentCache.bgcolor = request.bgcolor;
        s_presentCache.fieldOdd = oddField;
        s_presentCache.hasPreferredSource = request.hasPreferredSource;
        s_presentCache.preferredDestFbp = request.preferredDestFbp;
        s_presentCache.preferredFbp = request.preferredSource.fbp;
        s_presentCache.preferredFbw = request.preferredSource.fbw;
        s_presentCache.preferredPsm = request.preferredSource.psm;
        s_presentCache.raceMode = cfg.raceFrameFallback;
        s_presentCache.raceMinVsyncMet = raceMinVsyncMet;
        s_presentCache.raceSnapshotFallback = cfg.raceSnapshotFallback;
        s_presentCache.raceHudOverlay = cfg.raceHudOverlay;
        s_presentCache.channelShuffleHle = cfg.channelShuffleHle;
        s_presentCache.hasSceneFrame = hasSceneFrame;
        s_presentCache.lastSceneFbp = lastSceneFbp;
        s_presentCache.channelShuffleFbp = channelShuffleFbp;
        s_presentCache.raceSlotValid = s_presentRaceSlotValid;
        s_presentCache.forceDisplayFbp = cfg.hasForceDisplayFbp;
        s_presentCache.forcedFbp = cfg.forceDisplayFbp;
        s_presentCache.forcedFbw = cfg.hasForceDisplayFbw ? cfg.forceDisplayFbw : 10u;
        s_presentCache.forcedPsm = cfg.hasForceDisplayPsm ? cfg.forceDisplayPsm : GS_PSM_CT24;
        s_presentCache.contextFrames[0] = request.contextFrames[0];
        s_presentCache.contextFrames[1] = request.contextFrames[1];
        s_presentCache.frontNonBlack =
            (!result.pixels.empty() && result.width > 0u && result.height > 0u)
                ? countNonBlackPixels(result.pixels, result.width, result.height)
                : 0u;
        s_presentCache.frame = result;
    }
    return result;
}

PresentationFrame GSCpuBackend::PresentFromLocalMemory(const GSPresentationRequest &request)
{
    Flush();
    const auto &cfg = gsEnv();
    PresentationFrame result{};
    if (cfg.hasForceDisplayFbp)
    {
        GSFrameReg forced{};
        forced.fbp = cfg.forceDisplayFbp;
        forced.fbw = cfg.hasForceDisplayFbw ? cfg.forceDisplayFbw : 10u;
        forced.psm = cfg.hasForceDisplayPsm ? cfg.forceDisplayPsm : GS_PSM_CT24;

        if (CopyFrameToHostRgba(forced, 640u, 448u, result.pixels, false, true, true, false, 0u, 0u))
        {
            result.width = 640u;
            result.height = 448u;
            result.displayFbp = forced.fbp;
            result.sourceFbp = forced.fbp;
            result.usedPreferred = true;
            return result;
        }
    }

    // GT3 renders the 3D race scene into FBP 241 (640x512 on PAL), runs the
    // Polyphony PSMT8H RGB brightness shuffle into FBP 0 / FBP 160 (640x256),
    // and then renders the 2D HUD onto FBP 0 / FBP 160.  When explicitly
    // enabled, composite the completed front-buffer 3D scene with its post-
    // shuffle 2D HUD delta into the host presentation frame.
    if (cfg.raceFrameFallback)
    {
        const uint64_t minVsync = cfg.raceMinVsync;
        const uint32_t raceFallbackFbp = cfg.hasRaceFrameFbp ? cfg.raceFrameFbp : 241u;
        if (request.vsyncTick >= minVsync && m_hasSceneFrame &&
            (m_lastSceneFbp == raceFallbackFbp || m_channelShuffleSourceFbp == raceFallbackFbp))
        {
            GSFrameReg raceFrame{};
            raceFrame.fbp = static_cast<uint16_t>(raceFallbackFbp);
            raceFrame.fbw = 10u;
            // GT3 renders 24-bit color in the low lanes of a CT32-addressed
            // surface. Read it with the CT32 page mapping (and discard alpha),
            // matching ReadVram/dump behavior; the CT24 mapping currently walks
            // different locations and produces tiled partial-frame artifacts.
            raceFrame.psm = GS_PSM_CT32;

            if (!cfg.raceSnapshotFallback &&
                s_presentRaceSlotValid &&
                s_presentRaceSlot.sceneComplete &&
                s_presentRaceSlot.sceneRgb.size() >= 640u * 448u)
            {
                const uint32_t outW = 640u;
                const uint32_t outH = cfg.hasDisplayHeight
                                          ? std::clamp<uint32_t>(cfg.displayHeight, 1u, kHostFrameHeight)
                                          : kDefaultDisplayHeight;
                const GSPmodeState rPmode = decodePmode(request.pmode);
                const GSFrameReg rDf1 = decodeDisplayFrame(request.dispfb1);
                const GSFrameReg rDf2 = decodeDisplayFrame(request.dispfb2);
                const bool rV2 = rPmode.enableCrt2 && hasDisplaySetup(request.display2, rDf2);
                const uint64_t activeDisplay = rV2 ? request.display2 : request.display1;
                const uint32_t rawDh = static_cast<uint32_t>((activeDisplay >> 44) & 0x07FFu) + 1u;
                const uint32_t useSceneHeight =
                    (rawDh >= 448u && rawDh <= s_presentRaceSlot.sceneHeight)
                        ? rawDh
                        : std::min<uint32_t>(448u, s_presentRaceSlot.sceneHeight);

                const uint32_t hudHeight = s_presentRaceSlot.shuffleHeight;
                const bool applyHud = cfg.raceHudOverlay &&
                                      (s_presentRaceSlot.fbp == 0u || s_presentRaceSlot.fbp == 160u) &&
                                      s_presentRaceSlot.hudRgb.size() >= 640u * hudHeight &&
                                      s_presentRaceSlot.hudMask.size() >= 640u * hudHeight;

                thread_local PresentationFrame previousFrame;
                thread_local uint64_t previousSequence = 0u;
                thread_local uint32_t previousHeight = 0u;
                thread_local uint32_t previousHudDraws = 0u;
                thread_local bool previousApplyHud = false;
                if (previousSequence == s_presentRaceSlot.sequence &&
                    previousHudDraws == s_presentRaceSlot.hudDrawCount &&
                    previousHeight == useSceneHeight &&
                    previousApplyHud == applyHud &&
                    previousFrame.height == outH)
                {
                    if (cfg.perfDiag)
                    {
                        g_gsPerfRaceCounters.presentCachedHits.fetch_add(1u, std::memory_order_relaxed);
                        g_gsPerfRaceCounters.lastPresentedSeq.store(s_presentRaceSlot.sequence, std::memory_order_relaxed);
                    }
                    return previousFrame;
                }

                // Compose directly from the generation-published end-of-3D-pass
                // FBP 241 snapshot (never live mid-frame FBP 241, which GT3
                // immediately reuses at TBP 7712..8500 for HUD textures and
                // next-frame rasterization), overlaying only explicit post-shuffle
                // HUD fragments.
                result.pixels.assign(kHostFrameWidth * kHostFrameHeight * 4u, 0u);
                for (uint32_t outY = 0u; outY < outH; ++outY)
                {
                    const uint32_t sceneY = std::min<uint32_t>(
                        (outY * useSceneHeight) / outH,
                        s_presentRaceSlot.sceneHeight - 1u);
                    const uint32_t hudY = sceneY >> 1u;
                    const size_t sceneRowBase = static_cast<size_t>(sceneY) * 640u;
                    const size_t hudRowBase = static_cast<size_t>(hudY) * 640u;
                    const bool rowHasHud = applyHud && (hudY < hudHeight);
                    uint8_t *dstRow = result.pixels.data() + static_cast<size_t>(outY) * kHostFrameWidth * 4u;

                    for (uint32_t x = 0u; x < outW; ++x)
                    {
                        uint32_t rgb = s_presentRaceSlot.sceneRgb[sceneRowBase + x] & 0x00FFFFFFu;
                        if (rowHasHud)
                        {
                            const size_t hudIndex = hudRowBase + x;
                            if (s_presentRaceSlot.hudMask[hudIndex] != 0u)
                                rgb = s_presentRaceSlot.hudRgb[hudIndex] & 0x00FFFFFFu;
                        }
                        dstRow[x * 4u] = static_cast<uint8_t>(rgb);
                        dstRow[x * 4u + 1u] = static_cast<uint8_t>(rgb >> 8u);
                        dstRow[x * 4u + 2u] = static_cast<uint8_t>(rgb >> 16u);
                        dstRow[x * 4u + 3u] = 255u;
                    }
                }

                const uint32_t nonBlack = countNonBlackPixels(result.pixels, outW, outH);
                if (nonBlack > 0u)
                {
                    static bool loggedRaceHudFallback = false;
                    if (!loggedRaceHudFallback)
                    {
                        loggedRaceHudFallback = true;
                        std::cerr << "[GT3-GS] race framebuffer+HUD fallback active sceneFbp=" << raceFrame.fbp
                                  << " hudFbp=" << s_presentRaceSlot.fbp
                                  << " seq=" << s_presentRaceSlot.sequence
                                  << " triBatches=" << s_presentRaceSlot.sceneTriBatches
                                  << " hudDraws=" << s_presentRaceSlot.hudDrawCount
                                  << " sceneH=" << useSceneHeight << " outH=" << outH
                                  << " nonBlack=" << nonBlack
                                  << " vsync=" << request.vsyncTick << "\n";
                    }
                    result.width = outW;
                    result.height = outH;
                    result.displayFbp = static_cast<uint16_t>(s_presentRaceSlot.fbp);
                    result.sourceFbp = raceFrame.fbp;
                    result.usedPreferred = true;
                    previousFrame = result;
                    if (cfg.perfDiag)
                    {
                        g_gsPerfRaceCounters.presentRaceHits.fetch_add(1u, std::memory_order_relaxed);
                        g_gsPerfRaceCounters.lastPresentedSeq.store(s_presentRaceSlot.sequence, std::memory_order_relaxed);
                    }
                    previousSequence = s_presentRaceSlot.sequence;
                    previousHudDraws = s_presentRaceSlot.hudDrawCount;
                    previousHeight = useSceneHeight;
                    previousApplyHud = applyHud;
                    return result;
                }
                result.pixels.clear();
            }

            if (cfg.raceSnapshotFallback &&
                m_channelShuffleSourceFbp == raceFrame.fbp &&
                m_channelShuffleSourceSnapshot.size() >= 640u * 448u)
            {
                result.pixels.assign(kHostFrameWidth * kHostFrameHeight * 4u, 0u);
                for (uint32_t y = 0; y < 448u; ++y)
                {
                    uint8_t *dstRow = result.pixels.data() + static_cast<size_t>(y) * kHostFrameWidth * 4u;
                    for (uint32_t x = 0; x < 640u; ++x)
                    {
                        const uint32_t color = m_channelShuffleSourceSnapshot[y * 640u + x];
                        dstRow[x * 4u] = static_cast<uint8_t>(color);
                        dstRow[x * 4u + 1u] = static_cast<uint8_t>(color >> 8u);
                        dstRow[x * 4u + 2u] = static_cast<uint8_t>(color >> 16u);
                        dstRow[x * 4u + 3u] = 255u;
                    }
                }
                const uint32_t nonBlack = countNonBlackPixels(result.pixels, 640u, 448u);
                if (nonBlack >= (640u * 448u) / 4u)
                {
                    result.width = 640u;
                    result.height = 448u;
                    result.displayFbp = 0u;
                    result.sourceFbp = raceFrame.fbp;
                    result.usedPreferred = true;
                    return result;
                }
                result.pixels.clear();
            }
            // With no HUD delta compositor, present the current swizzled FBP
            // through the canonical CT24 reader. The preserved sceneRgb slot
            // may describe an earlier, incomplete shuffle source and must not
            // replace the current race frame.
            if ((!cfg.channelShuffleHle || !cfg.raceHudOverlay) &&
                CopyFrameToHostRgba(raceFrame, 640u, 448u, result.pixels, false, true, true, false, 0u, 0u))
            {
                const uint32_t nonBlack = countNonBlackPixels(result.pixels, 640u, 448u);
                if (nonBlack >= (640u * 448u) / 4u)
                {
                    static bool loggedRaceFallback = false;
                    if (!loggedRaceFallback)
                    {
                        loggedRaceFallback = true;
                        std::cerr << "[GT3-GS] race framebuffer fallback active fbp=" << raceFrame.fbp
                                  << " nonBlack="
                                  << nonBlack << " vsync=" << request.vsyncTick << "\n";
                    }
                    result.width = 640u;
                    result.height = 448u;
                    result.displayFbp = 0u;
                    result.sourceFbp = raceFrame.fbp;
                    result.usedPreferred = true;
                    return result;
                }
                result.pixels.clear();
            }
        }
    }

    if (cfg.perfDiag)
    {
        g_gsPerfRaceCounters.presentOtherHits.fetch_add(1u, std::memory_order_relaxed);
        g_gsPerfRaceCounters.lastOtherFbp.store(decodeDisplayFrame(request.dispfb2).fbp, std::memory_order_relaxed);
    }
    const GSPmodeState pmode = decodePmode(request.pmode);
    const GSSmode2State smode2 = decodeSMode2(request.smode2);
    const bool fieldMode = smode2.interlaced && !smode2.frameMode;
    // In interlaced frame mode the PCRTC emits two display lines per
    // framebuffer row. Reading DH+1 rows walks into adjacent GS allocations.
    const bool interlacedFrameMode = smode2.interlaced && smode2.frameMode;
    const bool doubleSourceLines = interlacedFrameMode && cfg.doubleSourcePresent;
    const bool oddField = (request.vsyncTick & 1ull) != 0ull;
    const GSFrameReg displayFrame1 = decodeDisplayFrame(request.dispfb1);
    const GSFrameReg displayFrame2 = decodeDisplayFrame(request.dispfb2);
    const GSDisplayReadOrigin origin1 = decodeDisplayReadOrigin(request.dispfb1);
    const GSDisplayReadOrigin origin2 = decodeDisplayReadOrigin(request.dispfb2);
    uint32_t width1 = 0u, height1 = 0u, sourceHeight1 = 0u;
    uint32_t width2 = 0u, height2 = 0u, sourceHeight2 = 0u;
    decodeDisplayMetrics(request.display1, interlacedFrameMode, cfg.doubleSourcePresent, width1, height1, sourceHeight1);
    decodeDisplayMetrics(request.display2, interlacedFrameMode, cfg.doubleSourcePresent, width2, height2, sourceHeight2);
    bool valid1 = pmode.enableCrt1 && hasDisplaySetup(request.display1, displayFrame1);
    bool valid2 = pmode.enableCrt2 && hasDisplaySetup(request.display2, displayFrame2);
    if (!valid1 && !valid2)
    {
        if (hasDisplaySetup(request.display1, displayFrame1))
            valid1 = true;
        else if (hasDisplaySetup(request.display2, displayFrame2))
            valid2 = true;
        else
            return result;
    }

    auto copySource = [&](const GSFrameReg &displayFrame,
                          const GSDisplayReadOrigin &origin,
                          uint32_t width,
                          uint32_t height,
                          uint32_t sourceHeight,
                          bool allowPreferred,
                          bool preserveAlpha,
                          GSFrameReg &selected,
                          std::vector<uint8_t> &pixels,
                          bool &usedPreferred) -> bool
    {
        selected = displayFrame;
        pixels.clear();
        usedPreferred = false;
        if (allowPreferred && request.hasPreferredSource && request.preferredDestFbp == displayFrame.fbp &&
            (request.preferredSource.fbw != 0u || request.preferredSource.fbp != displayFrame.fbp) &&
            CopyFrameToHostRgba(request.preferredSource, width, height, pixels, preserveAlpha, true, false, doubleSourceLines, 0u, 0u, sourceHeight))
        {
            selected = request.preferredSource;
            usedPreferred = true;
        }
        if (pixels.empty() && !CopyFrameToHostRgba(displayFrame, width, height, pixels, preserveAlpha, true, true, doubleSourceLines, origin.x, origin.y, sourceHeight))
            return false;

        if (!usedPreferred && displayFrame.fbp == 0u)
        {
            const uint32_t currentNonBlack = countNonBlackPixels(pixels, width, height);
            // If current frame already has substantial content (e.g. gameplay or rendered scene),
            // skip iterating and de-swizzling all candidate context frames every single frame.
            if (currentNonBlack < 5000u)
            {
                static uint32_t s_logCount = 0;
                if (s_logCount < 10u)
                {
                    ++s_logCount;
                    std::cerr << "[GS-Present] displayFrame fbp=0 nonBlack=" << currentNonBlack
                              << " contextFrames=" << 2u << std::endl;
                    for (const auto &c : request.contextFrames)
                    {
                        std::vector<uint8_t> cPix;
                        CopyFrameToHostRgba(c, width, height, cPix, preserveAlpha, true, true, doubleSourceLines, 0u, 0u, sourceHeight);
                        std::cerr << "   candidate fbp=0x" << std::hex << c.fbp << " fbw=0x" << c.fbw
                                  << std::dec << " nonBlack=" << countNonBlackPixels(cPix, width, height) << std::endl;
                    }
                }

                for (const GSFrameReg &candidate : request.contextFrames)
                {
                    if (candidate.fbp == selected.fbp && candidate.fbw == selected.fbw && candidate.psm == selected.psm)
                        continue;
                    const uint32_t candidateWidth = candidate.fbw * 64u;
                    if (candidate.fbw == 0u || candidateWidth < width)
                        continue;
                    thread_local std::vector<uint8_t> s_candidatePixels;
                    s_candidatePixels.clear();
                    if (!CopyFrameToHostRgba(candidate, width, height, s_candidatePixels, preserveAlpha, true, true, doubleSourceLines, 0u, 0u, sourceHeight))
                        continue;
                    const uint32_t candidateNonBlack = countNonBlackPixels(s_candidatePixels, width, height);
                    if (candidateNonBlack == 0u)
                        continue;
                    const bool allowSparseContextFallback = cfg.allowSparseContextFallback;
                    if (currentNonBlack == 0u ||
                        (allowSparseContextFallback && candidateNonBlack > currentNonBlack * 2u &&
                         candidateNonBlack > 500u))
                    {
                        selected = candidate;
                        pixels = s_candidatePixels;
                        break;
                    }
                }
            }
        }
        return true;
    };

    if (valid1 && valid2)
    {
        GSFrameReg selected1{}, selected2{};
        thread_local std::vector<uint8_t> s_crt1, s_crt2;
        bool preferred1 = false, preferred2 = false;
        const bool allowDualPreferred = cfg.preferPrecomposite;
        if (copySource(displayFrame1, origin1, width1, height1, sourceHeight1, allowDualPreferred, true, selected1, s_crt1, preferred1) &&
            copySource(displayFrame2, origin2, width2, height2, sourceHeight2, allowDualPreferred, true, selected2, s_crt2, preferred2))
        {
            result.width = std::max(width1, width2);
            result.height = std::max(height1, height2);
            result.pixels.assign(kHostFrameWidth * kHostFrameHeight * 4u, 0u);
            const uint8_t bgR = static_cast<uint8_t>(request.bgcolor);
            const uint8_t bgG = static_cast<uint8_t>(request.bgcolor >> 8u);
            const uint8_t bgB = static_cast<uint8_t>(request.bgcolor >> 16u);
            for (uint32_t y = 0; y < result.height; ++y)
                for (uint32_t x = 0; x < result.width; ++x)
                {
                    uint8_t *dst = result.pixels.data() + (y * kHostFrameWidth + x) * 4u;
                    dst[0] = bgR;
                    dst[1] = bgG;
                    dst[2] = bgB;
                    dst[3] = pmode.alp;
                }
            if (!pmode.slbg)
                for (uint32_t y = 0; y < height2; ++y)
                    std::memcpy(result.pixels.data() + y * kHostFrameWidth * 4u, s_crt2.data() + y * kHostFrameWidth * 4u, width2 * 4u);
            for (uint32_t y = 0; y < height1; ++y)
                for (uint32_t x = 0; x < width1; ++x)
                {
                    const uint8_t *src = s_crt1.data() + (y * kHostFrameWidth + x) * 4u;
                    uint8_t *dst = result.pixels.data() + (y * kHostFrameWidth + x) * 4u;
                    const uint32_t factor = pmode.mmod ? pmode.alp : std::min<uint32_t>(255u, static_cast<uint32_t>(src[3]) * 2u);
                    dst[0] = blendPresentationChannel(src[0], dst[0], factor);
                    dst[1] = blendPresentationChannel(src[1], dst[1], factor);
                    dst[2] = blendPresentationChannel(src[2], dst[2], factor);
                    dst[3] = pmode.amod ? dst[3] : src[3];
                }
            normalizePresentationAlpha(result.pixels, result.width, result.height);
            if (fieldMode)
                applyFieldPresentation(result.pixels, result.width, result.height, oddField);
            result.displayFbp = displayFrame1.fbp;
            result.sourceFbp = selected1.fbp;
            return result;
        }
    }

    const GSFrameReg &displayFrame = valid1 ? displayFrame1 : displayFrame2;
    const GSDisplayReadOrigin &origin = valid1 ? origin1 : origin2;
    const uint32_t sourceHeight = valid1 ? sourceHeight1 : sourceHeight2;
    result.width = valid1 ? width1 : width2;
    result.height = valid1 ? height1 : height2;
    GSFrameReg selected = displayFrame;
    if (!copySource(displayFrame, origin, result.width, result.height, sourceHeight, true, false, selected, result.pixels, result.usedPreferred))
        return {};
    if (fieldMode)
        applyFieldPresentation(result.pixels, result.width, result.height, oddField);
    normalizePresentationAlpha(result.pixels, result.width, result.height);
    result.displayFbp = displayFrame.fbp;
    result.sourceFbp = selected.fbp;
    return result;
}
