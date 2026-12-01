// Based on Blackline Interactive implementation
#include "runtime/ps2_memory.h"
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#endif
#if defined(__SSE4_1__)
#include <smmintrin.h>
#endif
#include <cstring>
#include <cstdlib>
#include <fstream>

enum VIFCmd : uint8_t
{
    VIF_NOP = 0x00,
    VIF_STCYCL = 0x01,
    VIF_OFFSET = 0x02,
    VIF_BASE = 0x03,
    VIF_ITOP = 0x04,
    VIF_STMOD = 0x05,
    VIF_MSKPATH3 = 0x06,
    VIF_MARK = 0x07,
    VIF_FLUSHE = 0x10,
    VIF_FLUSH = 0x11,
    VIF_FLUSHA = 0x13,
    VIF_MSCAL = 0x14,
    VIF_MSCALF = 0x15,
    VIF_MSCNT = 0x17,
    VIF_STMASK = 0x20,
    VIF_STROW = 0x30,
    VIF_STCOL = 0x31,
    VIF_MPG = 0x4A,
    VIF_DIRECT = 0x50,
    VIF_DIRECTHL = 0x51,
};

namespace
{
    constexpr uint8_t kGifFmtImage = 2u;

    uint32_t pendingGifImageQwc(const uint8_t *data, uint32_t sizeBytes)
    {
        if (!data || sizeBytes < 16u)
            return 0u;

        uint32_t offset = 0u;
        while (offset + 16u <= sizeBytes)
        {
            uint64_t tagLo = 0u;
            std::memcpy(&tagLo, data + offset, sizeof(tagLo));
            offset += 16u;

            const uint32_t nloop = static_cast<uint32_t>(tagLo & 0x7FFFu);
            const uint8_t flg = static_cast<uint8_t>((tagLo >> 58) & 0x3u);
            uint32_t nreg = static_cast<uint32_t>((tagLo >> 60) & 0xFu);
            if (nreg == 0u)
                nreg = 16u;

            uint64_t payloadBytes = 0u;
            if (flg == 0u) // PACKED
            {
                payloadBytes = static_cast<uint64_t>(nloop) * nreg * 16ull;
            }
            else if (flg == 1u) // REGLIST, padded to a quadword
            {
                payloadBytes = static_cast<uint64_t>(nloop) * nreg * 8ull;
                payloadBytes = (payloadBytes + 15ull) & ~15ull;
            }
            else if (flg == kGifFmtImage)
            {
                payloadBytes = static_cast<uint64_t>(nloop) * 16ull;
                const uint64_t availableBytes = sizeBytes - offset;
                if (payloadBytes > availableBytes)
                {
                    return static_cast<uint32_t>((payloadBytes - availableBytes) / 16ull);
                }
            }
            else
            {
                return 0u;
            }

            if (payloadBytes > static_cast<uint64_t>(sizeBytes - offset))
                return 0u;
            offset += static_cast<uint32_t>(payloadBytes);
        }

        return 0u;
    }

    inline bool isValidVif1ContinuationOpcode(uint8_t op) noexcept
    {
        if (op <= 0x07u || op >= 0x60u)
            return true;
        switch (op)
        {
        case 0x10u:
        case 0x11u:
        case 0x13u:
        case 0x14u:
        case 0x15u:
        case 0x17u:
        case 0x20u:
        case 0x30u:
        case 0x31u:
        case 0x4Au:
        case 0x50u:
        case 0x51u:
            return true;
        default:
            return false;
        }
    }

    bool startsWithVifDirectContinuation(const uint8_t *data,
                                         uint32_t pos,
                                         uint32_t sizeBytes,
                                         uint32_t pendingImageQwc)
    {
        for (uint32_t wordsBefore = 0u; wordsBefore < 4u; ++wordsBefore)
        {
            const uint32_t cmdOff = pos + wordsBefore * 4u;
            if (cmdOff + 4u > sizeBytes)
                return false;

            uint32_t word = 0u;
            std::memcpy(&word, data + cmdOff, sizeof(word));
            const uint8_t op = static_cast<uint8_t>((word >> 24) & 0x7Fu);
            const uint8_t num = static_cast<uint8_t>((word >> 16) & 0xFFu);
            if (op == VIF_DIRECT || op == VIF_DIRECTHL)
            {
                if (num != 0u)
                    return false;
                const uint32_t imm = word & 0xFFFFu;
                const uint32_t directQw = (imm == 0u) ? 65536u : imm;
                const uint32_t payloadOff = cmdOff + 4u;
                const uint32_t availBytes = sizeBytes - payloadOff;
                if (availBytes < 16u)
                    return false;
                const uint64_t payloadBytes = static_cast<uint64_t>(directQw) * 16ull;
                if (payloadBytes <= availBytes)
                {
                    const uint32_t afterOff = payloadOff + static_cast<uint32_t>(payloadBytes);
                    if (afterOff == sizeBytes)
                        return true;
                    if (afterOff + 4u <= sizeBytes)
                    {
                        uint32_t nextWord = 0u;
                        std::memcpy(&nextWord, data + afterOff, sizeof(nextWord));
                        const uint8_t nextOp = static_cast<uint8_t>((nextWord >> 24) & 0x7Fu);
                        return isValidVif1ContinuationOpcode(nextOp);
                    }
                    return (sizeBytes - afterOff) < 4u;
                }
                return (directQw == pendingImageQwc || (wordsBefore == 0u && directQw <= pendingImageQwc)) &&
                       ((word & 0x80000000u) == 0u);
            }

            const bool isZeroArgWaitOrNop =
                (word == 0x00000000u) || (word == 0x10000000u) ||
                (word == 0x11000000u) || (word == 0x13000000u);
            if (!isZeroArgWaitOrNop)
                return false;
        }
        return false;
    }

    const char *const kTestVifDumpPath = std::getenv("GT3_TEST_VIF_DUMP");
}

namespace ps2_vif1_stall
{
    void recordSyncEvent(uint32_t kind, uint32_t a, uint32_t b, uint32_t c) noexcept;

    struct StallCursor
    {
        const PS2Memory *owner = nullptr;
        size_t readOffset = 0u;
        bool inPlaceResume = false;
    };

    StallCursor &cursorFor(const PS2Memory *mem) noexcept;
}

void PS2Memory::processVIF0Data(uint32_t srcPhys, uint32_t sizeBytes)
{
    if (sizeBytes == 0u || srcPhys >= PS2_RAM_SIZE)
        return;

    const uint64_t requestedEnd = static_cast<uint64_t>(srcPhys) + static_cast<uint64_t>(sizeBytes);
    if (requestedEnd > static_cast<uint64_t>(PS2_RAM_SIZE))
        sizeBytes = PS2_RAM_SIZE - srcPhys;

    processVIF0Data(m_rdram + srcPhys, sizeBytes);
}

void PS2Memory::processVIF0Data(const uint8_t *data, uint32_t sizeBytes)
{
    if (sizeBytes == 0u)
        return;

    uint32_t pos = 0;
    while (pos + 4 <= sizeBytes)
    {
        uint32_t cmd = 0u;
        std::memcpy(&cmd, data + pos, sizeof(cmd));
        pos += 4u;

        const uint8_t opcode = static_cast<uint8_t>((cmd >> 24) & 0x7Fu);
        const uint16_t imm = static_cast<uint16_t>(cmd & 0xFFFFu);
        const uint8_t num = static_cast<uint8_t>((cmd >> 16) & 0xFFu);
        const bool irq = (cmd & 0x80000000u) != 0u;

        vif0_regs.code = cmd;
        vif0_regs.num = num;
        if (irq)
            vif0_regs.stat |= (1u << 11);

        if (opcode == VIF_NOP)
        {
            continue;
        }
        else if (opcode == VIF_STCYCL)
        {
            vif0_regs.cycle = imm;
            continue;
        }
        else if (opcode == VIF_ITOP)
        {
            vif0_regs.itops = imm & 0x3FFu;
            continue;
        }
        else if (opcode == VIF_STMOD)
        {
            vif0_regs.mode = imm & 3u;
            continue;
        }
        else if (opcode == VIF_MARK)
        {
            vif0_regs.mark = imm;
            vif0_regs.stat |= (1u << 6);
            continue;
        }
        else if (opcode == VIF_FLUSHE || opcode == VIF_FLUSH || opcode == VIF_FLUSHA)
        {
            continue;
        }
        else if (opcode == VIF_STMASK)
        {
            if (pos + 4u > sizeBytes)
                break;
            std::memcpy(&vif0_regs.mask, data + pos, sizeof(vif0_regs.mask));
            pos += 4u;
            continue;
        }
        else if (opcode == VIF_STROW)
        {
            if (pos + 16u > sizeBytes)
                break;
            std::memcpy(vif0_regs.row, data + pos, 16u);
            pos += 16u;
            continue;
        }
        else if (opcode == VIF_STCOL)
        {
            if (pos + 16u > sizeBytes)
                break;
            std::memcpy(vif0_regs.col, data + pos, 16u);
            pos += 16u;
            continue;
        }
        else if (opcode == VIF_MPG)
        {
            const uint32_t destAddr = static_cast<uint32_t>(imm & 0x1FFu) * 8u;
            const uint32_t instructionCount = (num == 0u) ? 256u : static_cast<uint32_t>(num);
            const uint32_t mpgBytes = instructionCount * 8u;
            uint32_t copyBytes = 0u;
            if (m_vu0Code && destAddr < PS2_VU0_CODE_SIZE && mpgBytes > 0u)
            {
                copyBytes = mpgBytes;
                if (destAddr + copyBytes > PS2_VU0_CODE_SIZE)
                    copyBytes = PS2_VU0_CODE_SIZE - destAddr;
                if (pos + copyBytes <= sizeBytes)
                {
                    std::memcpy(m_vu0Code + destAddr, data + pos, copyBytes);
                    markVU0CodeModified();
                }
            }

            pos += mpgBytes;
            if (pos > sizeBytes)
                break;
            continue;
        }
        else if ((opcode & 0x60u) == 0x60u)
        {
            const uint8_t vn = static_cast<uint8_t>((opcode >> 2) & 0x3u);
            const uint8_t vl = static_cast<uint8_t>(opcode & 0x3u);
            const int components = static_cast<int>(vn) + 1;
            int bitsPerComponent = 32;
            switch (vl)
            {
            case 0:
                bitsPerComponent = 32;
                break;
            case 1:
                bitsPerComponent = 16;
                break;
            case 2:
                bitsPerComponent = 8;
                break;
            case 3:
                bitsPerComponent = (vn == 3u) ? 4 : 16;
                break;
            default:
                break;
            }
            const int bitsPerVector = (vl == 3u && vn == 3u) ? 16 : (components * bitsPerComponent);
            uint32_t bytesPerVector = static_cast<uint32_t>((bitsPerVector + 7) / 8);
            const uint32_t writeVectorCount = (num == 0u) ? 256u : static_cast<uint32_t>(num);
            uint32_t cl = vif0_regs.cycle & 0xFFu;
            uint32_t wl = (vif0_regs.cycle >> 8) & 0xFFu;
            if (cl == 0u)
                cl = 1u;
            if (wl == 0u)
                wl = 1u;
            uint32_t sourceVectorCount = writeVectorCount;
            if (cl < wl)
            {
                const uint32_t fullBlocks = writeVectorCount / wl;
                uint32_t remainder = writeVectorCount % wl;
                if (remainder > cl)
                    remainder = cl;
                sourceVectorCount = fullBlocks * cl + remainder;
            }
            uint32_t totalBytes = sourceVectorCount * bytesPerVector;
            totalBytes = (totalBytes + 3u) & ~3u;

            if (m_vu0Data && pos + totalBytes <= sizeBytes && vl == 0u)
            {
                uint32_t vuAddr = static_cast<uint32_t>(imm & 0x3FFu);
                if ((imm & 0x8000u) != 0u)
                    vuAddr = (vuAddr + (vif0_regs.tops & 0x3FFu)) & 0x3FFu;
                const uint8_t *srcBase = data + pos;
                uint32_t srcIndex = 0u;
                for (uint32_t writeIndex = 0; writeIndex < writeVectorCount; ++writeIndex)
                {
                    const uint32_t cyclePos = writeIndex % wl;
                    const bool sourceAvailable = (cl >= wl) || (cyclePos < cl);
                    uint32_t destVec = (cl >= wl) ? ((vuAddr + (writeIndex / wl) * cl + cyclePos) & 0x3FFu)
                                                  : ((vuAddr + writeIndex) & 0x3FFu);
                    const uint32_t destOff = destVec * 16u;
                    if (destOff + 16u > PS2_VU0_DATA_SIZE)
                    {
                        if (sourceAvailable && srcIndex < sourceVectorCount)
                            ++srcIndex;
                        continue;
                    }
                    if (!sourceAvailable || srcIndex >= sourceVectorCount)
                        continue;
                    const uint8_t *srcVec = srcBase + srcIndex * bytesPerVector;
                    ++srcIndex;
                    uint32_t lanes[4] = {0u, 0u, 0u, 0u};
                    std::memcpy(lanes, m_vu0Data + destOff, sizeof(lanes));
                    const uint32_t limit = (components > 4) ? 4u : static_cast<uint32_t>(components);
                    for (uint32_t c = 0; c < limit; ++c)
                    {
                        uint32_t scalar = 0u;
                        std::memcpy(&scalar, srcVec + c * 4u, sizeof(scalar));
                        lanes[c] = scalar;
                    }
                    _mm_storeu_si128(reinterpret_cast<__m128i *>(m_vu0Data + destOff), _mm_loadu_si128(reinterpret_cast<const __m128i *>(lanes)));
                }
            }
            pos += totalBytes;
            if (pos > sizeBytes)
                break;
            continue;
        }
        else
        {
            break;
        }
    }
}

void PS2Memory::processVIF1Data(uint32_t srcPhys, uint32_t sizeBytes)
{
    if (sizeBytes == 0u || srcPhys >= PS2_RAM_SIZE)
        return;

    const uint64_t requestedEnd = static_cast<uint64_t>(srcPhys) + static_cast<uint64_t>(sizeBytes);
    if (requestedEnd > static_cast<uint64_t>(PS2_RAM_SIZE))
        sizeBytes = PS2_RAM_SIZE - srcPhys;

    processVIF1Data(m_rdram + srcPhys, sizeBytes);
}

void PS2Memory::processVIF1Data(const uint8_t *data, uint32_t sizeBytes)
{
    if (kTestVifDumpPath)
    {
        static std::ofstream dump(kTestVifDumpPath, std::ios::binary);
        static unsigned count = 0;
        if (count++ < 32u)
        {
            dump.write(reinterpret_cast<const char *>(&sizeBytes), sizeof(sizeBytes));
            dump.write(reinterpret_cast<const char *>(data), sizeBytes);
            dump.flush();
        }
    }
    if (!data || sizeBytes == 0u)
        return;

    auto appendOrAdvanceStall = [&](uint32_t stallPos)
    {
        auto &sc = ps2_vif1_stall::cursorFor(this);
        if (sc.inPlaceResume)
        {
            sc.inPlaceResume = false;
            sc.readOffset += stallPos;
            if (sc.readOffset >= m_vif1StalledData.size())
            {
                sc.readOffset = 0u;
                m_vif1StalledData.clear();
            }
            return;
        }
        if (sc.readOffset > 0u)
        {
            if (sc.readOffset >= m_vif1StalledData.size())
            {
                m_vif1StalledData.clear();
            }
            else
            {
                const size_t unread = m_vif1StalledData.size() - sc.readOffset;
                std::memmove(m_vif1StalledData.data(), m_vif1StalledData.data() + sc.readOffset, unread);
                m_vif1StalledData.resize(unread);
            }
            sc.readOffset = 0u;
        }
        if (stallPos < sizeBytes)
            m_vif1StalledData.insert(m_vif1StalledData.end(), data + stallPos, data + sizeBytes);
    };

    if ((vif1_regs.stat & (1u << 11)) != 0u && m_vif1PendingDirectQwc == 0u)
    {
        appendOrAdvanceStall(0u);
        return;
    }

    auto submitPath2DirectBytes = [&](const uint8_t *bytes, uint32_t byteCount, bool directHl)
    {
        uint32_t offset = 0u;
        while (offset + 16u <= byteCount)
        {
            if (m_vif1PendingPath2ImageQwc != 0u)
            {
                const uint32_t availQw = (byteCount - offset) / 16u;
                const uint32_t chunkQw = std::min<uint32_t>(m_vif1PendingPath2ImageQwc, availQw);
                std::vector<uint8_t> imagePacket(16u + static_cast<size_t>(chunkQw) * 16u, 0u);
                const uint64_t imageTag =
                    static_cast<uint64_t>(chunkQw & 0x7FFFu) |
                    ((m_vif1PendingPath2ImageQwc == chunkQw) ? (1ull << 15) : 0ull) |
                    (static_cast<uint64_t>(kGifFmtImage) << 58);
                std::memcpy(imagePacket.data(), &imageTag, sizeof(imageTag));
                std::memcpy(imagePacket.data() + 16u, bytes + offset, static_cast<size_t>(chunkQw) * 16u);
                submitGifPacket(
                    GifPathId::Path2,
                    imagePacket.data(),
                    static_cast<uint32_t>(imagePacket.size()),
                    true,
                    m_vif1PendingPath2DirectHl);
                m_vif1PendingPath2ImageQwc -= chunkQw;
                if (m_vif1PendingPath2ImageQwc == 0u)
                    m_vif1PendingPath2DirectHl = false;
                offset += chunkQw * 16u;
                continue;
            }

            const uint32_t remBytes = (byteCount - offset) & ~0xFu;
            if (remBytes == 0u)
                break;
            submitGifPacket(GifPathId::Path2, bytes + offset, remBytes, true, directHl);
            m_vif1PendingPath2ImageQwc = pendingGifImageQwc(bytes + offset, remBytes);
            m_vif1PendingPath2DirectHl = (m_vif1PendingPath2ImageQwc != 0u) ? directHl : false;
            break;
        }
    };

    uint32_t pos = 0;

    if (!m_vif1PartialCmdData.empty() && m_vif1PartialCmdExpectedBytes > m_vif1PartialCmdData.size())
    {
        const uint32_t need = m_vif1PartialCmdExpectedBytes - static_cast<uint32_t>(m_vif1PartialCmdData.size());
        const uint32_t take = std::min<uint32_t>(need, sizeBytes - pos);
        m_vif1PartialCmdData.insert(m_vif1PartialCmdData.end(), data + pos, data + pos + take);
        pos += take;
        if (m_vif1PartialCmdData.size() < m_vif1PartialCmdExpectedBytes)
            return;

        std::vector<uint8_t> completedCmd = std::move(m_vif1PartialCmdData);
        m_vif1PartialCmdData.clear();
        m_vif1PartialCmdExpectedBytes = 0u;
        auto &sc = ps2_vif1_stall::cursorFor(this);
        const bool savedInPlaceResume = sc.inPlaceResume;
        sc.inPlaceResume = false;
        processVIF1Data(completedCmd.data(), static_cast<uint32_t>(completedCmd.size()));
        sc.inPlaceResume = savedInPlaceResume;
        if ((vif1_regs.stat & (1u << 11)) != 0u)
        {
            appendOrAdvanceStall(pos);
            return;
        }
    }

    while (pos < sizeBytes)
    {
        if (m_vif1PendingDirectQwc != 0u)
        {
            const size_t expectedBytes = static_cast<size_t>(m_vif1PendingDirectQwc) * 16u;
            const size_t remainingBytes =
                (expectedBytes > m_vif1PendingDirectData.size()) ? (expectedBytes - m_vif1PendingDirectData.size()) : 0u;
            const size_t chunkBytes = std::min<size_t>(remainingBytes, static_cast<size_t>(sizeBytes - pos));
            if (chunkBytes > 0u)
            {
                m_vif1PendingDirectData.insert(
                    m_vif1PendingDirectData.end(), data + pos, data + pos + chunkBytes);
                pos += static_cast<uint32_t>(chunkBytes);
            }

            if (m_vif1PendingDirectData.size() >= expectedBytes)
            {
                submitPath2DirectBytes(
                    m_vif1PendingDirectData.data(),
                    static_cast<uint32_t>(m_vif1PendingDirectData.size()),
                    m_vif1PendingDirectHl);
                m_vif1PendingDirectData.clear();
                m_vif1PendingDirectQwc = 0u;
                m_vif1PendingDirectHl = false;
            }
            continue;
        }

        if (pos + 4u > sizeBytes)
            break;

        if ((vif1_regs.stat & (1u << 11)) != 0u)
        {
            appendOrAdvanceStall(pos);
            return;
        }

        if (m_vif1PendingPath2ImageQwc != 0u &&
            !startsWithVifDirectContinuation(data, pos, sizeBytes, m_vif1PendingPath2ImageQwc))
        {
            const uint32_t availableQw = (sizeBytes - pos) / 16u;
            if (availableQw == 0u)
            {
                // Preserve any sub-qword Path2 IMAGE tail across chunk boundaries instead of dropping it.
                if (pos < sizeBytes && m_vif1PartialCmdData.empty())
                {
                    m_vif1PartialCmdData.assign(data + pos, data + sizeBytes);
                    m_vif1PartialCmdExpectedBytes = 16u;
                    pos = sizeBytes;
                }
                break;
            }

            const uint32_t chunkQw = std::min<uint32_t>(m_vif1PendingPath2ImageQwc, availableQw);
            submitPath2DirectBytes(data + pos, chunkQw * 16u, m_vif1PendingPath2DirectHl);
            pos += chunkQw * 16u;
            continue;
        }

        const uint32_t cmdStart = pos;
        uint32_t cmd;
        memcpy(&cmd, data + pos, 4);
        pos += 4;

        uint8_t opcode = (cmd >> 24) & 0x7F;
        uint16_t imm = cmd & 0xFFFF;
        uint8_t num = (cmd >> 16) & 0xFF;
        const bool irq = (cmd & 0x80000000u) != 0u;

        // Reassemble multi-word VIF1 commands (STMASK/STROW/STCOL/MPG/UNPACK) split across DMA buffers
        // so subsequent DMA packets are never desynced and parsed as bogus VIFcodes.
        uint32_t expectedPayloadBytes = 0u;
        if (opcode == VIF_STMASK)
        {
            expectedPayloadBytes = 4u;
        }
        else if (opcode == VIF_STROW || opcode == VIF_STCOL)
        {
            expectedPayloadBytes = 16u;
        }
        else if (opcode == VIF_MPG)
        {
            expectedPayloadBytes = ((num == 0u) ? 256u : static_cast<uint32_t>(num)) * 8u;
        }
        else if ((opcode & 0x60u) == 0x60u)
        {
            const uint8_t vn = (opcode >> 2) & 0x3u;
            const uint8_t vl = opcode & 0x3u;
            const int components = static_cast<int>(vn) + 1;
            int bitsPerComponent = 32;
            switch (vl)
            {
            case 0: bitsPerComponent = 32; break;
            case 1: bitsPerComponent = 16; break;
            case 2: bitsPerComponent = 8; break;
            case 3: bitsPerComponent = (vn == 3u) ? 4 : 16; break;
            default: break;
            }
            const int bitsPerVector = (vl == 3u && vn == 3u) ? 16 : (components * bitsPerComponent);
            const uint32_t bytesPerVector = static_cast<uint32_t>((bitsPerVector + 7) / 8);
            const uint32_t writeVectorCount = (num == 0u) ? 256u : static_cast<uint32_t>(num);
            uint32_t cl = vif1_regs.cycle & 0xFFu;
            uint32_t wl = (vif1_regs.cycle >> 8) & 0xFFu;
            if (cl == 0u && wl == 0u) { cl = 1u; wl = 1u; }
            else if (wl == 0u) { wl = 256u; }
            uint32_t sourceVectorCount = writeVectorCount;
            if (cl < wl)
            {
                const uint32_t fullBlocks = writeVectorCount / wl;
                uint32_t remainder = writeVectorCount % wl;
                if (remainder > cl) remainder = cl;
                sourceVectorCount = fullBlocks * cl + remainder;
            }
            expectedPayloadBytes = (sourceVectorCount * bytesPerVector + 3u) & ~3u;
        }

        if (expectedPayloadBytes > 0u && pos + expectedPayloadBytes > sizeBytes)
        {
            m_vif1PartialCmdData.assign(data + cmdStart, data + sizeBytes);
            m_vif1PartialCmdExpectedBytes = 4u + expectedPayloadBytes;
            return;
        }

        // Track most-recent command for VIFn_CODE emulation.
        struct RecentVifCmd { uint32_t cmd; uint32_t pos; uint32_t size; uint32_t cyc; uint32_t expBytes; };
        static RecentVifCmd s_recentVif[16]{};
        static uint32_t s_recentVifIdx = 0u;
        s_recentVif[s_recentVifIdx & 15u] = {cmd, cmdStart, sizeBytes, vif1_regs.cycle, expectedPayloadBytes};
        ++s_recentVifIdx;

        vif1_regs.code = cmd;
        vif1_regs.num = num;
        if (irq && (vif1_regs.err & 0x1u) == 0u)
        {
            if ((opcode & 0x60u) == 0x60u || (opcode > 0x51u && (opcode & 0x60u) == 0u))
            {
                static uint32_t s_badVifIrqCount = 0u;
                if (s_badVifIrqCount++ < 8u)
                {
                    const auto &scDiag = ps2_vif1_stall::cursorFor(this);
                    char hdrBuf[512];
                    std::snprintf(hdrBuf, sizeof(hdrBuf),
                                  "[GT3-VIF1-BAD-IRQ] #%u cmd=0x%08x op=0x%02x pos=%u/%u inPlace=%d readOff=%zu stallSz=%zu dirQwc=%u imgQwc=%u partSz=%zu cyc=0x%04x dmacPend=%d\n",
                                  s_badVifIrqCount, cmd, static_cast<unsigned>(opcode), cmdStart, sizeBytes,
                                  scDiag.inPlaceResume ? 1 : 0, scDiag.readOffset, m_vif1StalledData.size(),
                                  m_vif1PendingDirectQwc, m_vif1PendingPath2ImageQwc, m_vif1PartialCmdData.size(),
                                  vif1_regs.cycle, m_vif1DmacPendingCompletion ? 1 : 0);
                    std::fputs(hdrBuf, stderr);
                    const char *hangPath = std::getenv("GT3_HANG_LOG");
                    std::ofstream hf;
                    if (hangPath && hangPath[0] != '\0')
                        hf.open(hangPath, std::ios::app);
                    if (hf)
                        hf << hdrBuf;

                    const uint32_t dumpStart = (cmdStart >= 32u) ? (cmdStart - 32u) : 0u;
                    const uint32_t dumpEnd = std::min<uint32_t>(sizeBytes, cmdStart + 20u);
                    std::fprintf(stderr, "[GT3-VIF1-BAD-IRQ] words@%u..%u:", dumpStart, dumpEnd);
                    if (hf)
                        hf << "[GT3-VIF1-BAD-IRQ] words@" << dumpStart << ".." << dumpEnd << ":";
                    for (uint32_t off = dumpStart; off + 4u <= dumpEnd; off += 4u)
                    {
                        uint32_t w = 0u;
                        std::memcpy(&w, data + off, 4u);
                        char wbuf[32];
                        std::snprintf(wbuf, sizeof(wbuf), " %s0x%08x", (off == cmdStart ? "*" : ""), w);
                        std::fputs(wbuf, stderr);
                        if (hf)
                            hf << wbuf;
                    }
                    std::fputs("\n", stderr);
                    if (hf)
                    {
                        hf << "\n[GT3-VIF1-BAD-IRQ] recent16:";
                        const uint32_t totalRec = std::min<uint32_t>(s_recentVifIdx, 16u);
                        for (uint32_t k = 0u; k < totalRec; ++k)
                        {
                            const auto &r = s_recentVif[(s_recentVifIdx - totalRec + k) & 15u];
                            char rbuf[96];
                            std::snprintf(rbuf, sizeof(rbuf), " [%08x@%u/%u c=%04x e=%u]",
                                          r.cmd, r.pos, r.size, r.cyc, r.expBytes);
                            hf << rbuf;
                        }
                        hf << "\n";
                        hf.flush();
                    }
                }
            }
            ps2_vif1_stall::recordSyncEvent(3u, cmd, cmdStart, sizeBytes);
            vif1_regs.stat |= (1u << 11); // INT
            queueCompletedIntcCause(5u);
        }

        if (opcode == VIF_NOP)
        {
            continue;
        }
        else if (opcode == VIF_STCYCL)
        {
            vif1_regs.cycle = imm;
            continue;
        }
        else if (opcode == VIF_OFFSET)
        {
            // VIF double-buffer setup. OFFSET clears DBF and resets TOPS to BASE.
            // Do not rewrite BASE from the previous TOPS value.
            vif1_regs.ofst = imm & 0x3FFu;
            vif1_regs.tops = vif1_regs.base & 0x3FFu;
            vif1_regs.stat &= ~(1u << 7); // clear DBF
            continue;
        }
        else if (opcode == VIF_BASE)
        {
            // BASE only updates the base register. TOPS changes on OFFSET/MSCAL.
            vif1_regs.base = imm & 0x3FFu;
            continue;
        }
        else if (opcode == VIF_ITOP)
        {
            // ITOP VIFcode writes pending ITOPS; VU XITOP observes it after MSCAL/MSCNT.
            vif1_regs.itops = imm & 0x3FFu;
            continue;
        }
        else if (opcode == VIF_STMOD)
        {
            vif1_regs.mode = imm & 3u;
            continue;
        }
        else if (opcode == VIF_MSKPATH3)
        {
            // VIF command docs: MSKPATH3 uses IMMEDIATE bit 15.
            const bool wasMasked = m_path3Masked;
            m_path3Masked = (imm & 0x8000u) != 0u;
            if (wasMasked && !m_path3Masked)
                flushMaskedPath3Packets();
            continue;
        }
        else if (opcode == VIF_MARK)
        {
            vif1_regs.mark = imm;
            vif1_regs.stat |= (1u << 6); // MRK
            continue;
        }
        else if (opcode == VIF_FLUSHE || opcode == VIF_FLUSH || opcode == VIF_FLUSHA)
        {
            continue;
        }
        else if (opcode == VIF_MSCAL || opcode == VIF_MSCALF)
        {
            uint32_t startPC = (uint32_t)imm * 8u;

            const uint32_t runTop = vif1_regs.tops & 0x3FFu;
            const uint32_t runItop = vif1_regs.itops & 0x3FFu;
            vif1_regs.top = runTop;
            vif1_regs.itop = runItop;

            const bool dbf = (vif1_regs.stat & (1u << 7)) != 0u;
            if (dbf)
                vif1_regs.tops = vif1_regs.base & 0x3FFu;
            else
                vif1_regs.tops = (vif1_regs.base + vif1_regs.ofst) & 0x3FFu;
            vif1_regs.stat ^= (1u << 7); // toggle DBF

            if (m_vu1MscalCallback)
                m_vu1MscalCallback(startPC, runTop, runItop);
            continue;
        }
        else if (opcode == VIF_MSCNT)
        {
            const uint32_t runTop = vif1_regs.tops & 0x3FFu;
            const uint32_t runItop = vif1_regs.itops & 0x3FFu;
            vif1_regs.top = runTop;
            vif1_regs.itop = runItop;

            const bool dbf = (vif1_regs.stat & (1u << 7)) != 0u;
            if (dbf)
                vif1_regs.tops = vif1_regs.base & 0x3FFu;
            else
                vif1_regs.tops = (vif1_regs.base + vif1_regs.ofst) & 0x3FFu;
            vif1_regs.stat ^= (1u << 7); // toggle DBF

            if (m_vu1MscntCallback)
                m_vu1MscntCallback(runTop, runItop);
            continue;
        }
        else if (opcode == VIF_STMASK)
        {
            if (pos + 4 > sizeBytes)
                break;
            uint32_t maskValue = 0;
            std::memcpy(&maskValue, data + pos, sizeof(maskValue));
            vif1_regs.mask = maskValue;
            pos += 4;
            continue;
        }
        else if (opcode == VIF_STROW)
        {
            if (pos + 16 > sizeBytes)
                break;
            std::memcpy(vif1_regs.row, data + pos, 16);
            pos += 16;
            continue;
        }
        else if (opcode == VIF_STCOL)
        {
            if (pos + 16 > sizeBytes)
                break;
            std::memcpy(vif1_regs.col, data + pos, 16);
            pos += 16;
            continue;
        }
        else if (opcode == VIF_MPG)
        {
            uint32_t destAddr = (uint32_t)imm * 8u;
            const uint32_t instructionCount = (num == 0u) ? 256u : static_cast<uint32_t>(num);
            const uint32_t mpgBytes = instructionCount * 8u;
            if (m_vu1Code && destAddr < PS2_VU1_CODE_SIZE && mpgBytes > 0)
            {
                uint32_t copyBytes = mpgBytes;
                if (destAddr + copyBytes > PS2_VU1_CODE_SIZE)
                    copyBytes = PS2_VU1_CODE_SIZE - destAddr;
                if (pos + copyBytes <= sizeBytes)
                {
                    if (std::memcmp(m_vu1Code + destAddr, data + pos, copyBytes) != 0)
                    {
                        std::memcpy(m_vu1Code + destAddr, data + pos, copyBytes);
                        markVU1CodeModified();
                    }
                }
            }
            pos += mpgBytes;
            if (pos > sizeBytes)
                break;
            continue;
        }
        else if (opcode == VIF_DIRECT || opcode == VIF_DIRECTHL)
        {
            uint32_t requestedQw = imm;
            if (requestedQw == 0)
                requestedQw = 65536;
            const size_t requestedBytes = static_cast<size_t>(requestedQw) * 16u;
            const size_t availableBytes = static_cast<size_t>(sizeBytes - pos);
            const bool truncated = requestedBytes > availableBytes;
            const bool directHl = (opcode == VIF_DIRECTHL);

            if (truncated)
            {
                m_vif1PendingDirectData.assign(data + pos, data + sizeBytes);
                m_vif1PendingDirectQwc = requestedQw;
                m_vif1PendingDirectHl = directHl;
                pos = sizeBytes;
                break;
            }
            if (requestedBytes > 0u)
                submitPath2DirectBytes(data + pos, static_cast<uint32_t>(requestedBytes), directHl);

            pos += static_cast<uint32_t>(requestedBytes);
            continue;
        }
        else if ((opcode & 0x60) == 0x60)
        {
            uint8_t vn = (opcode >> 2) & 0x3;
            uint8_t vl = opcode & 0x3;
            const bool maskEnable = (opcode & 0x10u) != 0u;
            int components = vn + 1;
            int bitsPerComponent = 32;
            switch (vl)
            {
            case 0:
                bitsPerComponent = 32;
                break;
            case 1:
                bitsPerComponent = 16;
                break;
            case 2:
                bitsPerComponent = 8;
                break;
            case 3:
                bitsPerComponent = (vn == 3) ? 4 : 16;
                break;
            default:
                break;
            }
            int bitsPerVector = (vl == 3 && vn == 3) ? 16 : (components * bitsPerComponent);
            uint32_t bytesPerVector = (bitsPerVector + 7) / 8;
            // UNPACK semantics: NUM is 8-bit and NUM==0 means 256 vectors (writes).
            const uint32_t writeVectorCount = (num == 0u) ? 256u : static_cast<uint32_t>(num);

            // STCYCL controls write cycles for UNPACK.
            uint32_t cl = vif1_regs.cycle & 0xFFu;
            uint32_t wl = (vif1_regs.cycle >> 8) & 0xFFu;
            if (cl == 0u && wl == 0u)
            {
                // Reset/unprogrammed VIF1_CYCLE (0x0000) defaults to 1:1 sequential writes.
                cl = 1u;
                wl = 1u;
            }
            else if (wl == 0u)
            {
                // WL=0 with non-zero CL encodes a 256-vector write cycle.
                wl = 256u;
            }

            uint32_t sourceVectorCount = writeVectorCount;
            if (cl < wl)
            {
                const uint32_t fullBlocks = writeVectorCount / wl;
                uint32_t remainder = writeVectorCount % wl;
                if (remainder > cl)
                    remainder = cl;
                sourceVectorCount = fullBlocks * cl + remainder;
            }

            uint32_t totalBytes = sourceVectorCount * bytesPerVector;
            totalBytes = (totalBytes + 3) & ~3u;

            uint32_t vuAddr = (uint32_t)imm & 0x3FFu;
            if ((imm & 0x8000u) != 0u)
                vuAddr = (vuAddr + (vif1_regs.tops & 0x3FFu)) & 0x3FFu;

            const bool zeroExtend = (imm & 0x4000u) != 0u;

            if (m_vu1Data && pos + totalBytes <= sizeBytes)
            {
                const uint8_t *srcBase = data + pos;
                const uint32_t mode = vif1_regs.mode & 3u;
                bool fastUnpacked = false;
                uint32_t dstVecStride = 0u;
                if (mode == 0u && cl >= 1u && writeVectorCount >= 1u)
                {
                    if (wl == 1u)
                    {
                        dstVecStride = cl;
                    }
                    else if (cl == wl)
                    {
                        const uint32_t mask0 = vif1_regs.mask & 0xFFu;
                        const bool uniformMask =
                            !maskEnable ||
                            ((mask0 * 0x01010101u == vif1_regs.mask) &&
                             (((mask0 ^ 0xAAu) & 0xAAu) == 0xAAu ||
                              (vif1_regs.col[0] == vif1_regs.col[1] &&
                               vif1_regs.col[0] == vif1_regs.col[2] &&
                               vif1_regs.col[0] == vif1_regs.col[3])));
                        if (uniformMask)
                            dstVecStride = 1u;
                    }
                }
                if (dstVecStride > 0u &&
                    static_cast<uint64_t>(vuAddr) + static_cast<uint64_t>(writeVectorCount - 1u) * dstVecStride < (PS2_VU1_DATA_SIZE / 16u))
                {
                    uint8_t *dstBase = m_vu1Data + vuAddr * 16u;
                    const uint32_t dstWordStride = dstVecStride * 4u;
                    const uint32_t dstByteStride = dstVecStride * 16u;
                    auto extend16Fast = [&](uint16_t raw) -> uint32_t
                    {
                        return zeroExtend
                                   ? static_cast<uint32_t>(raw)
                                   : static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(raw)));
                    };
                    auto extend8Fast = [&](uint8_t raw) -> uint32_t
                    {
                        return zeroExtend
                                   ? static_cast<uint32_t>(raw)
                                   : static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(raw)));
                    };

                    if (!maskEnable)
                    {
                        if (vl == 0u && vn == 3u)
                        {
                            if (dstVecStride == 1u)
                            {
                                std::memcpy(dstBase, srcBase, writeVectorCount * 16u);
                            }
                            else
                            {
                                for (uint32_t i = 0u; i < writeVectorCount; ++i)
                                    std::memcpy(dstBase + i * dstByteStride, srcBase + i * 16u, 16u);
                            }
                            fastUnpacked = true;
                        }
                        else if (vl == 0u && vn == 0u)
                        {
                            uint32_t *dst = reinterpret_cast<uint32_t *>(dstBase);
                            for (uint32_t i = 0u; i < writeVectorCount; ++i)
                            {
                                uint32_t scalar = 0u;
                                std::memcpy(&scalar, srcBase + i * 4u, 4u);
                                dst[0] = scalar;
                                dst[1] = scalar;
                                dst[2] = scalar;
                                dst[3] = scalar;
                                dst += dstWordStride;
                            }
                            fastUnpacked = true;
                        }
                        else if (vl == 0u && (vn == 1u || vn == 2u))
                        {
                            uint32_t *dst = reinterpret_cast<uint32_t *>(dstBase);
                            const uint32_t stride = static_cast<uint32_t>(components) * 4u;
                            for (uint32_t i = 0u; i < writeVectorCount; ++i)
                            {
                                std::memcpy(dst, srcBase + i * stride, stride);
                                dst += dstWordStride;
                            }
                            fastUnpacked = true;
                        }
                        else if (vl == 1u && vn == 3u)
                        {
                            uint8_t *dst = dstBase;
#if defined(__SSE4_1__)
                            if (zeroExtend)
                            {
                                for (uint32_t i = 0u; i < writeVectorCount; ++i)
                                {
                                    const __m128i v16 = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(srcBase + i * 8u));
                                    _mm_storeu_si128(reinterpret_cast<__m128i *>(dst + i * dstByteStride), _mm_cvtepu16_epi32(v16));
                                }
                            }
                            else
                            {
                                for (uint32_t i = 0u; i < writeVectorCount; ++i)
                                {
                                    const __m128i v16 = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(srcBase + i * 8u));
                                    _mm_storeu_si128(reinterpret_cast<__m128i *>(dst + i * dstByteStride), _mm_cvtepi16_epi32(v16));
                                }
                            }
#else
                            uint32_t *dstW = reinterpret_cast<uint32_t *>(dst);
                            for (uint32_t i = 0u; i < writeVectorCount; ++i)
                            {
                                const uint8_t *s = srcBase + i * 8u;
                                uint16_t raw0, raw1, raw2, raw3;
                                std::memcpy(&raw0, s + 0u, 2u);
                                std::memcpy(&raw1, s + 2u, 2u);
                                std::memcpy(&raw2, s + 4u, 2u);
                                std::memcpy(&raw3, s + 6u, 2u);
                                dstW[0] = extend16Fast(raw0);
                                dstW[1] = extend16Fast(raw1);
                                dstW[2] = extend16Fast(raw2);
                                dstW[3] = extend16Fast(raw3);
                                dstW += dstWordStride;
                            }
#endif
                            fastUnpacked = true;
                        }
                        else if (vl == 1u && vn == 2u)
                        {
                            uint32_t *dst = reinterpret_cast<uint32_t *>(dstBase);
                            for (uint32_t i = 0u; i < writeVectorCount; ++i)
                            {
                                const uint8_t *s = srcBase + i * 6u;
                                uint16_t raw0, raw1, raw2;
                                std::memcpy(&raw0, s + 0u, 2u);
                                std::memcpy(&raw1, s + 2u, 2u);
                                std::memcpy(&raw2, s + 4u, 2u);
                                dst[0] = extend16Fast(raw0);
                                dst[1] = extend16Fast(raw1);
                                dst[2] = extend16Fast(raw2);
                                dst += dstWordStride;
                            }
                            fastUnpacked = true;
                        }
                        else if (vl == 1u && vn == 1u)
                        {
                            uint32_t *dst = reinterpret_cast<uint32_t *>(dstBase);
                            for (uint32_t i = 0u; i < writeVectorCount; ++i)
                            {
                                const uint8_t *s = srcBase + i * 4u;
                                uint16_t raw0, raw1;
                                std::memcpy(&raw0, s + 0u, 2u);
                                std::memcpy(&raw1, s + 2u, 2u);
                                dst[0] = extend16Fast(raw0);
                                dst[1] = extend16Fast(raw1);
                                dst += dstWordStride;
                            }
                            fastUnpacked = true;
                        }
                        else if (vl == 1u && vn == 0u)
                        {
                            uint32_t *dst = reinterpret_cast<uint32_t *>(dstBase);
                            for (uint32_t i = 0u; i < writeVectorCount; ++i)
                            {
                                uint16_t raw = 0u;
                                std::memcpy(&raw, srcBase + i * 2u, 2u);
                                const uint32_t v = extend16Fast(raw);
                                dst[0] = v;
                                dst[1] = v;
                                dst[2] = v;
                                dst[3] = v;
                                dst += dstWordStride;
                            }
                            fastUnpacked = true;
                        }
                        else if (vl == 2u && vn == 3u)
                        {
                            uint8_t *dst = dstBase;
#if defined(__SSE4_1__)
                            if (zeroExtend)
                            {
                                for (uint32_t i = 0u; i < writeVectorCount; ++i)
                                {
                                    uint32_t raw4 = 0u;
                                    std::memcpy(&raw4, srcBase + i * 4u, 4u);
                                    const __m128i v8 = _mm_cvtsi32_si128(static_cast<int>(raw4));
                                    _mm_storeu_si128(reinterpret_cast<__m128i *>(dst + i * dstByteStride), _mm_cvtepu8_epi32(v8));
                                }
                            }
                            else
                            {
                                for (uint32_t i = 0u; i < writeVectorCount; ++i)
                                {
                                    uint32_t raw4 = 0u;
                                    std::memcpy(&raw4, srcBase + i * 4u, 4u);
                                    const __m128i v8 = _mm_cvtsi32_si128(static_cast<int>(raw4));
                                    _mm_storeu_si128(reinterpret_cast<__m128i *>(dst + i * dstByteStride), _mm_cvtepi8_epi32(v8));
                                }
                            }
#else
                            uint32_t *dstW = reinterpret_cast<uint32_t *>(dst);
                            for (uint32_t i = 0u; i < writeVectorCount; ++i)
                            {
                                const uint8_t *s = srcBase + i * 4u;
                                dstW[0] = extend8Fast(s[0]);
                                dstW[1] = extend8Fast(s[1]);
                                dstW[2] = extend8Fast(s[2]);
                                dstW[3] = extend8Fast(s[3]);
                                dstW += dstWordStride;
                            }
#endif
                            fastUnpacked = true;
                        }
                        else if (vl == 2u && vn == 2u)
                        {
                            uint32_t *dst = reinterpret_cast<uint32_t *>(dstBase);
                            for (uint32_t i = 0u; i < writeVectorCount; ++i)
                            {
                                const uint8_t *s = srcBase + i * 3u;
                                dst[0] = extend8Fast(s[0]);
                                dst[1] = extend8Fast(s[1]);
                                dst[2] = extend8Fast(s[2]);
                                dst += dstWordStride;
                            }
                            fastUnpacked = true;
                        }
                        else if (vl == 2u && vn == 1u)
                        {
                            uint32_t *dst = reinterpret_cast<uint32_t *>(dstBase);
                            for (uint32_t i = 0u; i < writeVectorCount; ++i)
                            {
                                const uint8_t *s = srcBase + i * 2u;
                                dst[0] = extend8Fast(s[0]);
                                dst[1] = extend8Fast(s[1]);
                                dst += dstWordStride;
                            }
                            fastUnpacked = true;
                        }
                        else if (vl == 2u && vn == 0u)
                        {
                            uint32_t *dst = reinterpret_cast<uint32_t *>(dstBase);
                            for (uint32_t i = 0u; i < writeVectorCount; ++i)
                            {
                                const uint32_t v = extend8Fast(srcBase[i]);
                                dst[0] = v;
                                dst[1] = v;
                                dst[2] = v;
                                dst[3] = v;
                                dst += dstWordStride;
                            }
                            fastUnpacked = true;
                        }
                    }
                    else if (vl <= 2u)
                    {
                        uint32_t srcMask = 0u;
                        uint32_t fillMask = 0u;
                        uint32_t keepMask = 0u;
                        uint32_t fillVec[4]{};
                        uint32_t srcKeepBits[4]{};
                        uint32_t keepBits[4]{};
                        for (uint32_t f = 0u; f < 4u; ++f)
                        {
                            const uint32_t m = (vif1_regs.mask >> (f * 2u)) & 0x3u;
                            if (m == 0u && (vn == 0u || f < static_cast<uint32_t>(components)))
                            {
                                srcMask |= (1u << f);
                                srcKeepBits[f] = 0xFFFFFFFFu;
                            }
                            else if (m == 1u)
                            {
                                fillMask |= (1u << f);
                                fillVec[f] = vif1_regs.row[f];
                            }
                            else if (m == 2u)
                            {
                                fillMask |= (1u << f);
                                fillVec[f] = vif1_regs.col[0];
                            }
                            else
                            {
                                keepMask |= (1u << f);
                                keepBits[f] = 0xFFFFFFFFu;
                            }
                        }

#if defined(__SSE4_1__)
                        const __m128i vSrcKeepMask = _mm_loadu_si128(reinterpret_cast<const __m128i *>(srcKeepBits));
                        const __m128i vKeepBitMask = _mm_loadu_si128(reinterpret_cast<const __m128i *>(keepBits));
                        const __m128i vFillVec = _mm_loadu_si128(reinterpret_cast<const __m128i *>(fillVec));
                        const bool hasKeep = (keepMask != 0u);

                        auto finishMaskedVec = [&](uint32_t idx, const __m128i &vSrc)
                        {
                            __m128i vOut = _mm_or_si128(_mm_and_si128(vSrc, vSrcKeepMask), vFillVec);
                            uint8_t *dstPtr = dstBase + idx * dstByteStride;
                            if (hasKeep)
                            {
                                const __m128i vOld = _mm_loadu_si128(reinterpret_cast<const __m128i *>(dstPtr));
                                vOut = _mm_or_si128(_mm_and_si128(vOld, vKeepBitMask), vOut);
                            }
                            _mm_storeu_si128(reinterpret_cast<__m128i *>(dstPtr), vOut);
                        };

                        if (srcMask == 0u)
                        {
                            for (uint32_t i = 0u; i < writeVectorCount; ++i)
                                finishMaskedVec(i, _mm_setzero_si128());
                            fastUnpacked = true;
                        }
                        else if (vl == 0u)
                        {
                            if (vn == 3u)
                            {
                                for (uint32_t i = 0u; i < writeVectorCount; ++i)
                                    finishMaskedVec(i, _mm_loadu_si128(reinterpret_cast<const __m128i *>(srcBase + i * 16u)));
                                fastUnpacked = true;
                            }
                            else if (vn == 2u)
                            {
                                for (uint32_t i = 0u; i < writeVectorCount; ++i)
                                {
                                    const uint8_t *s = srcBase + i * 12u;
                                    uint64_t xy = 0u;
                                    uint32_t z = 0u;
                                    std::memcpy(&xy, s, 8u);
                                    std::memcpy(&z, s + 8u, 4u);
                                    const __m128i vSrc = _mm_insert_epi32(_mm_cvtsi64_si128(static_cast<long long>(xy)), static_cast<int>(z), 2);
                                    finishMaskedVec(i, vSrc);
                                }
                                fastUnpacked = true;
                            }
                            else if (vn == 1u)
                            {
                                for (uint32_t i = 0u; i < writeVectorCount; ++i)
                                {
                                    uint64_t xy = 0u;
                                    std::memcpy(&xy, srcBase + i * 8u, 8u);
                                    finishMaskedVec(i, _mm_cvtsi64_si128(static_cast<long long>(xy)));
                                }
                                fastUnpacked = true;
                            }
                            else if (vn == 0u)
                            {
                                for (uint32_t i = 0u; i < writeVectorCount; ++i)
                                {
                                    uint32_t scalar = 0u;
                                    std::memcpy(&scalar, srcBase + i * 4u, 4u);
                                    finishMaskedVec(i, _mm_set1_epi32(static_cast<int>(scalar)));
                                }
                                fastUnpacked = true;
                            }
                        }
                        else if (vl == 1u)
                        {
                            auto cvt16x4 = [&](const __m128i &v16) -> __m128i
                            {
                                return zeroExtend ? _mm_cvtepu16_epi32(v16) : _mm_cvtepi16_epi32(v16);
                            };
                            if (vn == 3u)
                            {
                                for (uint32_t i = 0u; i < writeVectorCount; ++i)
                                    finishMaskedVec(i, cvt16x4(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(srcBase + i * 8u))));
                                fastUnpacked = true;
                            }
                            else if (vn == 2u)
                            {
                                for (uint32_t i = 0u; i < writeVectorCount; ++i)
                                {
                                    const uint8_t *s = srcBase + i * 6u;
                                    uint32_t raw01 = 0u;
                                    uint16_t raw2 = 0u;
                                    std::memcpy(&raw01, s, 4u);
                                    std::memcpy(&raw2, s + 4u, 2u);
                                    const __m128i v16 = _mm_insert_epi16(_mm_cvtsi32_si128(static_cast<int>(raw01)), raw2, 2);
                                    finishMaskedVec(i, cvt16x4(v16));
                                }
                                fastUnpacked = true;
                            }
                            else if (vn == 1u)
                            {
                                for (uint32_t i = 0u; i < writeVectorCount; ++i)
                                {
                                    uint32_t raw01 = 0u;
                                    std::memcpy(&raw01, srcBase + i * 4u, 4u);
                                    finishMaskedVec(i, cvt16x4(_mm_cvtsi32_si128(static_cast<int>(raw01))));
                                }
                                fastUnpacked = true;
                            }
                            else if (vn == 0u)
                            {
                                for (uint32_t i = 0u; i < writeVectorCount; ++i)
                                {
                                    uint16_t raw = 0u;
                                    std::memcpy(&raw, srcBase + i * 2u, 2u);
                                    finishMaskedVec(i, _mm_set1_epi32(static_cast<int>(extend16Fast(raw))));
                                }
                                fastUnpacked = true;
                            }
                        }
                        else // vl == 2u
                        {
                            auto cvt8x4 = [&](uint32_t raw4) -> __m128i
                            {
                                const __m128i v8 = _mm_cvtsi32_si128(static_cast<int>(raw4));
                                return zeroExtend ? _mm_cvtepu8_epi32(v8) : _mm_cvtepi8_epi32(v8);
                            };
                            if (vn == 3u)
                            {
                                for (uint32_t i = 0u; i < writeVectorCount; ++i)
                                {
                                    uint32_t raw4 = 0u;
                                    std::memcpy(&raw4, srcBase + i * 4u, 4u);
                                    finishMaskedVec(i, cvt8x4(raw4));
                                }
                                fastUnpacked = true;
                            }
                            else if (vn == 2u)
                            {
                                for (uint32_t i = 0u; i < writeVectorCount; ++i)
                                {
                                    const uint8_t *s = srcBase + i * 3u;
                                    const uint32_t raw4 = static_cast<uint32_t>(s[0]) |
                                                          (static_cast<uint32_t>(s[1]) << 8u) |
                                                          (static_cast<uint32_t>(s[2]) << 16u);
                                    finishMaskedVec(i, cvt8x4(raw4));
                                }
                                fastUnpacked = true;
                            }
                            else if (vn == 1u)
                            {
                                for (uint32_t i = 0u; i < writeVectorCount; ++i)
                                {
                                    uint16_t raw2 = 0u;
                                    std::memcpy(&raw2, srcBase + i * 2u, 2u);
                                    finishMaskedVec(i, cvt8x4(raw2));
                                }
                                fastUnpacked = true;
                            }
                            else if (vn == 0u)
                            {
                                for (uint32_t i = 0u; i < writeVectorCount; ++i)
                                    finishMaskedVec(i, _mm_set1_epi32(static_cast<int>(extend8Fast(srcBase[i]))));
                                fastUnpacked = true;
                            }
                        }
#else
                        (void)srcMask;
                        (void)fillMask;
                        (void)keepMask;
                        (void)fillVec;
                        (void)srcKeepBits;
                        (void)keepBits;
#endif
                    }
                }
                if (!fastUnpacked)
                {
                uint32_t srcIndex = 0u;
                for (uint32_t writeIndex = 0; writeIndex < writeVectorCount; ++writeIndex)
                {
                    const uint32_t cyclePos = writeIndex % wl;
                    const bool sourceAvailable = (cl >= wl) || (cyclePos < cl);

                    uint32_t destVec = 0;
                    if (cl >= wl)
                    {
                        destVec = (vuAddr + (writeIndex / wl) * cl + cyclePos) & 0x3FFu;
                    }
                    else
                    {
                        destVec = (vuAddr + writeIndex) & 0x3FFu;
                    }

                    uint32_t destOff = destVec * 16u;
                    if (destOff + 16u > PS2_VU1_DATA_SIZE)
                    {
                        if (sourceAvailable && srcIndex < sourceVectorCount)
                            ++srcIndex;
                        continue;
                    }

                    uint32_t lanes[4] = {0u, 0u, 0u, 0u};
                    std::memcpy(lanes, m_vu1Data + destOff, sizeof(lanes));
                    uint32_t decompressed[4] = {lanes[0], lanes[1], lanes[2], lanes[3]};
                    bool decoded = false;

                    const uint8_t *srcVec = nullptr;
                    if (sourceAvailable && srcIndex < sourceVectorCount)
                    {
                        srcVec = srcBase + srcIndex * bytesPerVector;
                        ++srcIndex;
                        decoded = true;
                    }

                    auto extend16 = [&](uint16_t raw) -> uint32_t
                    {
                        if (zeroExtend)
                            return static_cast<uint32_t>(raw);
                        return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(raw)));
                    };

                    auto extend8 = [&](uint8_t raw) -> uint32_t
                    {
                        if (zeroExtend)
                            return static_cast<uint32_t>(raw);
                        return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(raw)));
                    };

                    bool handledFormat = true;
                    if (!decoded)
                    {
                        handledFormat = false;
                    }
                    else if (vl == 0u)
                    {
                        if (components == 1)
                        {
                            uint32_t scalar = 0;
                            std::memcpy(&scalar, srcVec, sizeof(scalar));
                            decompressed[0] = scalar;
                            decompressed[1] = scalar;
                            decompressed[2] = scalar;
                            decompressed[3] = scalar;
                        }
                        else
                        {
                            const uint32_t limit = (components > 4) ? 4u : static_cast<uint32_t>(components);
                            for (uint32_t c = 0; c < limit; ++c)
                            {
                                uint32_t scalar = 0;
                                std::memcpy(&scalar, srcVec + c * 4u, sizeof(scalar));
                                decompressed[c] = scalar;
                            }
                        }
                    }
                    else if (vl == 1u)
                    {
                        if (components == 1)
                        {
                            uint16_t raw = 0;
                            std::memcpy(&raw, srcVec, sizeof(raw));
                            const uint32_t scalar = extend16(raw);
                            decompressed[0] = scalar;
                            decompressed[1] = scalar;
                            decompressed[2] = scalar;
                            decompressed[3] = scalar;
                        }
                        else
                        {
                            const uint32_t limit = (components > 4) ? 4u : static_cast<uint32_t>(components);
                            for (uint32_t c = 0; c < limit; ++c)
                            {
                                uint16_t raw = 0;
                                std::memcpy(&raw, srcVec + c * 2u, sizeof(raw));
                                decompressed[c] = extend16(raw);
                            }
                        }
                    }
                    else if (vl == 2u)
                    {
                        if (components == 1)
                        {
                            const uint32_t scalar = extend8(srcVec[0]);
                            decompressed[0] = scalar;
                            decompressed[1] = scalar;
                            decompressed[2] = scalar;
                            decompressed[3] = scalar;
                        }
                        else
                        {
                            const uint32_t limit = (components > 4) ? 4u : static_cast<uint32_t>(components);
                            for (uint32_t c = 0; c < limit; ++c)
                            {
                                decompressed[c] = extend8(srcVec[c]);
                            }
                        }
                    }
                    else if (vl == 3u && vn == 3u)
                    {
                        // V4-5: packed color-like format in a single 16-bit value.
                        uint16_t packed = 0;
                        std::memcpy(&packed, srcVec, sizeof(packed));
                        decompressed[0] = packed & 0x1Fu;
                        decompressed[1] = (packed >> 5) & 0x1Fu;
                        decompressed[2] = (packed >> 10) & 0x1Fu;
                        decompressed[3] = (packed >> 15) & 0x01u;
                    }
                    else
                    {
                        handledFormat = false;
                    }

                    // Unknown compressed format fallback: preserve legacy raw-copy behavior.
                    if (!handledFormat && decoded && !maskEnable && (vif1_regs.mode == 0u || vif1_regs.mode == 3u))
                    {
                        uint32_t copyBytes = (bytesPerVector < 16u) ? bytesPerVector : 16u;
                        std::memcpy(m_vu1Data + destOff, srcVec, copyBytes);
                        continue;
                    }

                    const bool canAdd = (vl != 3u || vn != 3u);
                    const uint32_t mode = vif1_regs.mode & 3u;
                    const uint32_t colIdx = (cyclePos > 3u) ? 3u : cyclePos;
                    const uint32_t maskCycle = (cyclePos > 3u) ? 3u : cyclePos;

                    for (uint32_t field = 0u; field < 4u; ++field)
                    {
                        uint32_t maskSpec = 0u;
                        if (maskEnable)
                        {
                            const uint32_t shift = ((maskCycle * 4u) + field) * 2u;
                            maskSpec = (vif1_regs.mask >> shift) & 0x3u;
                        }

                        // In fill-write cycles with suspended source reads, treat raw-data selections as row-fill.
                        if (!decoded && maskSpec == 0u)
                            maskSpec = 1u;

                        uint32_t writeVal = lanes[field];
                        if (maskSpec == 0u)
                        {
                            if (handledFormat)
                            {
                                writeVal = decompressed[field];
                                if (canAdd && (mode == 1u || mode == 2u))
                                {
                                    writeVal = writeVal + vif1_regs.row[field];
                                    if (mode == 2u)
                                        vif1_regs.row[field] = writeVal;
                                }
                            }
                        }
                        else if (maskSpec == 1u)
                        {
                            writeVal = vif1_regs.row[field];
                        }
                        else if (maskSpec == 2u)
                        {
                            writeVal = vif1_regs.col[colIdx];
                        }
                        else
                        {
                            continue; // write-protect
                        }

                        lanes[field] = writeVal;
                    }

                    std::memcpy(m_vu1Data + destOff, lanes, sizeof(lanes));
                }
                }
            }
            pos += totalBytes;

            if (pos > sizeBytes)
                break;
            continue;
        }
        else
        {
            continue;
        }
    }
}
