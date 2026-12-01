#ifndef PS2_VU1_DETAIL_H
#define PS2_VU1_DETAIL_H

#include <bit>
#include <cstdint>
#if defined(__SSE2__) || defined(_M_AMD64) || defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#define PS2_VU1_HAS_SSE2 1
#endif

// Instruction field extraction helpers
static inline uint8_t DEST(uint32_t i) { return (uint8_t)((i >> 21) & 0xF); }
static inline uint8_t FT(uint32_t i) { return (uint8_t)((i >> 16) & 0x1F); }
static inline uint8_t FS(uint32_t i) { return (uint8_t)((i >> 11) & 0x1F); }
static inline uint8_t FD(uint32_t i) { return (uint8_t)((i >> 6) & 0x1F); }
static inline uint8_t BC(uint32_t i) { return (uint8_t)(i & 0x3); }

// Lower instruction field helpers
static inline uint8_t LIT(uint32_t i) { return (uint8_t)((i >> 16) & 0x1F); }
static inline uint8_t LIS(uint32_t i) { return (uint8_t)((i >> 11) & 0x1F); }
static inline uint8_t LID(uint32_t i) { return (uint8_t)((i >> 6) & 0x1F); }
static inline uint8_t VIT(uint32_t i) { return (uint8_t)((i >> 16) & 0xF); }
static inline uint8_t VIS(uint32_t i) { return (uint8_t)((i >> 11) & 0xF); }
static inline uint8_t VID(uint32_t i) { return (uint8_t)((i >> 6) & 0xF); }
static inline int16_t IMM11(uint32_t i) { return (int16_t)(int32_t)((int32_t)(i << 21) >> 21); }
static inline int16_t IMM15(uint32_t i)
{
    uint32_t lo11 = i & 0x7FF;
    uint32_t hi4 = (i >> 21) & 0xF;
    uint32_t raw = (hi4 << 11) | lo11;
    return (int16_t)(int32_t)((int32_t)(raw << 17) >> 17);
}

static inline float fastNormalizeVuOperand(float value) noexcept
{
    uint32_t bits = std::bit_cast<uint32_t>(value);
    const uint32_t exponent = bits & 0x7F800000u;
    if (exponent == 0u)
        bits &= 0x80000000u;
    else if (exponent == 0x7F800000u)
        bits = (bits & 0x80000000u) | 0x7F7FFFFFu;
    else
        return value;
    return std::bit_cast<float>(bits);
}

#if defined(PS2_VU1_HAS_SSE2)
static inline __m128 normalizeVf4Vec(__m128 vraw) noexcept
{
    const __m128i v = _mm_castps_si128(vraw);
    const __m128i expMask = _mm_set1_epi32(0x7F800000);
    const __m128i signMask = _mm_set1_epi32(static_cast<int>(0x80000000u));
    const __m128i fltMax = _mm_set1_epi32(0x7F7FFFFF);
    const __m128i exp = _mm_and_si128(v, expMask);
    const __m128i isZeroExp = _mm_cmpeq_epi32(exp, _mm_setzero_si128());
    const __m128i isInfExp = _mm_cmpeq_epi32(exp, expMask);
    const __m128i sign = _mm_and_si128(v, signMask);
    const __m128i specialMask = _mm_or_si128(isZeroExp, isInfExp);
    const __m128i kept = _mm_andnot_si128(specialMask, v);
    const __m128i clampedInf = _mm_and_si128(_mm_or_si128(sign, fltMax), isInfExp);
    const __m128i signedZero = _mm_and_si128(sign, isZeroExp);
    return _mm_castsi128_ps(_mm_or_si128(kept, _mm_or_si128(clampedInf, signedZero)));
}

static inline __m128 loadNormalizedVf4Vec(const float *src) noexcept
{
    return normalizeVf4Vec(_mm_loadu_ps(src));
}
#endif

static inline void loadNormalizedVf4(const float *src, float dst[4]) noexcept
{
#if defined(PS2_VU1_HAS_SSE2)
    _mm_storeu_ps(dst, loadNormalizedVf4Vec(src));
#else
    for (int c = 0; c < 4; ++c)
        dst[c] = fastNormalizeVuOperand(src[c]);
#endif
}

#endif
