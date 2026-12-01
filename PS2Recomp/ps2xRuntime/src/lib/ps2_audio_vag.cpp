#include "runtime/ps2_memory.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace
{
    inline int16_t clamp16(int32_t v)
    {
        if (v < -32768)
            return -32768;
        if (v > 32767)
            return 32767;
        return static_cast<int16_t>(v);
    }

    inline int8_t signExtend4(uint8_t nibble)
    {
        uint8_t s = nibble & 0x0F;
        return static_cast<int8_t>((s & 8) ? static_cast<int8_t>(s | 0xF0) : static_cast<int8_t>(s));
    }

    inline uint32_t readU32LE(const uint8_t *p)
    {
        return static_cast<uint32_t>(p[0]) |
               (static_cast<uint32_t>(p[1]) << 8) |
               (static_cast<uint32_t>(p[2]) << 16) |
               (static_cast<uint32_t>(p[3]) << 24);
    }

    inline uint32_t readU32BE(const uint8_t *p)
    {
        return (static_cast<uint32_t>(p[0]) << 24) |
               (static_cast<uint32_t>(p[1]) << 16) |
               (static_cast<uint32_t>(p[2]) << 8) |
               static_cast<uint32_t>(p[3]);
    }

    inline void decodeBlock(const uint8_t *block, int16_t &s1, int16_t &s2, std::vector<int16_t> &outSamples)
    {
        uint8_t shift = block[0] & 0x0F;
        if (shift > 12)
            shift = 9;
        uint8_t filter = (block[0] >> 4) & 0x07;
        if (filter > 4)
            filter = 0;

        for (int sampleIdx = 0; sampleIdx < 28; ++sampleIdx)
        {
            const uint8_t byte = block[2 + sampleIdx / 2];
            const uint8_t nibble = (sampleIdx & 1) ? (byte >> 4) : (byte & 0x0F);
            const int8_t rawSample = signExtend4(nibble);
            const int32_t shiftedSample = rawSample << (12 - shift);

            int32_t filteredSample;
            const int32_t old = s1;
            const int32_t older = s2;
            switch (filter)
            {
            case 0:
                filteredSample = shiftedSample;
                break;
            case 1:
                filteredSample = shiftedSample + (60 * old + 32) / 64;
                break;
            case 2:
                filteredSample = shiftedSample + (115 * old - 52 * older + 32) / 64;
                break;
            case 3:
                filteredSample = shiftedSample + (98 * old - 55 * older + 32) / 64;
                break;
            case 4:
                filteredSample = shiftedSample + (122 * old - 60 * older + 32) / 64;
                break;
            default:
                filteredSample = shiftedSample;
                break;
            }

            const int16_t clamped = clamp16(filteredSample);
            s2 = s1;
            s1 = clamped;
            outSamples.push_back(clamped);
        }
    }
}

namespace ps2_vag
{
    bool decode(const uint8_t *data, uint32_t sizeBytes,
                std::vector<int16_t> &outPcm, uint32_t &outSampleRate,
                uint16_t &outChannels)
    {
        if (!data || sizeBytes < 48)
            return false;

        outChannels = 1;
        outSampleRate = 44100;

        // 1. Check for VAGp
        const uint32_t magic = readU32BE(data);
        const uint32_t magicLE = readU32LE(data);
        if (magic == 0x56414770u || magicLE == 0x56414770u)
        {
            const bool isBigEndian = (magic == 0x56414770u);
            uint32_t dataSize = isBigEndian ? readU32BE(data + 0x0c) : readU32LE(data + 0x0c);
            uint32_t sRate = isBigEndian ? readU32BE(data + 0x10) : readU32LE(data + 0x10);
            if (sRate == 0 || sRate > 192000u)
                sRate = 44100;
            outSampleRate = sRate;

            const uint32_t maxBody = sizeBytes - 48u;
            if (dataSize > maxBody)
                dataSize = maxBody;
            const uint32_t numBlocks = (dataSize + 15u) / 16u;
            outPcm.clear();
            outPcm.reserve(static_cast<size_t>(numBlocks) * 28u);

            int16_t s1 = 0, s2 = 0;
            const uint8_t *block = data + 48;
            for (uint32_t b = 0; b < numBlocks && (block + 16) <= data + sizeBytes; ++b, block += 16)
            {
                decodeBlock(block, s1, s2, outPcm);
            }
            return true;
        }

        // 2. Check for Sony ADS SShd header
        const bool isSShd = (data[0] == 'S' && data[1] == 'S' && data[2] == 'h' && data[3] == 'd') ||
                            (data[0] == 'd' && data[1] == 'h' && data[2] == 'S' && data[3] == 'S');
        if (isSShd && sizeBytes >= 32)
        {
            uint32_t headerSize = readU32LE(data + 4);
            if (headerSize > 1024)
                headerSize = readU32BE(data + 4);
            if (headerSize < 32 || headerSize > sizeBytes)
                headerSize = 32;

            uint32_t chans = readU32LE(data + 12);
            if (chans > 8)
                chans = readU32BE(data + 12);
            if (chans != 1 && chans != 2)
                chans = 2;

            uint32_t sRate = readU32LE(data + 16);
            if (sRate > 96000 || sRate < 8000)
                sRate = readU32BE(data + 16);
            if (sRate > 96000 || sRate < 8000)
                sRate = 44100;
            outSampleRate = sRate;

            uint32_t interleave = readU32LE(data + 20);
            if (interleave > 65536u)
                interleave = readU32BE(data + 20);
            if (interleave < 16u || interleave > 65536u || (interleave % 16u) != 0u)
                interleave = 1024u;

            uint32_t bodyOffset = headerSize;
            if (bodyOffset + 8 <= sizeBytes)
            {
                const bool isSSbd = (data[bodyOffset] == 'S' && data[bodyOffset + 1] == 'S' &&
                                     data[bodyOffset + 2] == 'b' && data[bodyOffset + 3] == 'd') ||
                                    (data[bodyOffset] == 'd' && data[bodyOffset + 1] == 'b' &&
                                     data[bodyOffset + 2] == 'S' && data[bodyOffset + 3] == 'S');
                if (isSSbd)
                    bodyOffset += 8;
            }

            const uint32_t bodyBytes = (sizeBytes > bodyOffset) ? (sizeBytes - bodyOffset) : 0;
            if (bodyBytes >= 16)
            {
                if (chans == 2 && interleave >= 16)
                {
                    outChannels = 2;
                    const uint32_t groupSize = 2 * interleave;
                    const uint32_t numGroups = bodyBytes / groupSize;
                    const uint32_t blocksPerInterleave = interleave / 16;

                    outPcm.clear();
                    outPcm.reserve(numGroups * blocksPerInterleave * 28 * 2);

                    int16_t s1_L = 0, s2_L = 0;
                    int16_t s1_R = 0, s2_R = 0;
                    std::vector<int16_t> leftBuf;
                    std::vector<int16_t> rightBuf;
                    leftBuf.reserve(blocksPerInterleave * 28);
                    rightBuf.reserve(blocksPerInterleave * 28);

                    for (uint32_t g = 0; g < numGroups; ++g)
                    {
                        const uint8_t *pL = data + bodyOffset + g * groupSize;
                        const uint8_t *pR = pL + interleave;
                        leftBuf.clear();
                        rightBuf.clear();

                        for (uint32_t b = 0; b < blocksPerInterleave; ++b)
                        {
                            decodeBlock(pL + b * 16, s1_L, s2_L, leftBuf);
                            decodeBlock(pR + b * 16, s1_R, s2_R, rightBuf);
                        }

                        const size_t count = std::min(leftBuf.size(), rightBuf.size());
                        for (size_t i = 0; i < count; ++i)
                        {
                            outPcm.push_back(leftBuf[i]);
                            outPcm.push_back(rightBuf[i]);
                        }
                    }
                    return !outPcm.empty();
                }
                else
                {
                    outChannels = 1;
                    const uint32_t numBlocks = bodyBytes / 16;
                    outPcm.clear();
                    outPcm.reserve(numBlocks * 28);

                    int16_t s1 = 0, s2 = 0;
                    const uint8_t *block = data + bodyOffset;
                    for (uint32_t b = 0; b < numBlocks && (block + 16) <= data + sizeBytes; ++b, block += 16)
                    {
                        decodeBlock(block, s1, s2, outPcm);
                    }
                    return !outPcm.empty();
                }
            }
        }

        // 3. Raw SPU2 ADPCM blocks (no container header)
        if ((sizeBytes % 16) == 0 && sizeBytes >= 64)
        {
            const uint32_t numBlocks = sizeBytes / 16;
            const uint32_t checkBlocks = std::min<uint32_t>(numBlocks, 16u);
            bool looksLikeAdpcm = true;
            for (uint32_t b = 0; b < checkBlocks; ++b)
            {
                const uint8_t *blk = data + b * 16;
                const uint8_t shift = blk[0] & 0x0F;
                const uint8_t filter = (blk[0] >> 4) & 0x07;
                const uint8_t flags = blk[1];
                if (shift > 12 || filter > 4 || (flags & 0xF8) != 0)
                {
                    looksLikeAdpcm = false;
                    break;
                }
            }

            if (looksLikeAdpcm)
            {
                outChannels = 1;
                outSampleRate = 44100;
                outPcm.clear();
                outPcm.reserve(numBlocks * 28);

                int16_t s1 = 0, s2 = 0;
                const uint8_t *block = data;
                for (uint32_t b = 0; b < numBlocks; ++b, block += 16)
                {
                    decodeBlock(block, s1, s2, outPcm);
                }
                return !outPcm.empty();
            }
        }

        return false;
    }

    bool decode(const uint8_t *data, uint32_t sizeBytes,
                std::vector<int16_t> &outPcm, uint32_t &outSampleRate)
    {
        uint16_t channels = 1;
        return decode(data, sizeBytes, outPcm, outSampleRate, channels);
    }
}
