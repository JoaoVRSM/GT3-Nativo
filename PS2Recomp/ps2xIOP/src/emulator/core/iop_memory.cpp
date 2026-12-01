#include "iop_memory.h"

#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <unordered_map>

namespace
{
}

namespace ps2x::iop::detail
{
    namespace
    {
        constexpr uint32_t kDmaSpu0Chcr = 0x1F8010C8u;
        constexpr uint32_t kDmaSpu1Chcr = 0x1F801508u;
        constexpr uint32_t kDmaStart = 1u << 24u;
        constexpr int kDmaSpu0Irq = 0x24;
        constexpr int kDmaSpu1Irq = 0x28;

        uint32_t alignUp(uint32_t value, uint32_t alignment)
        {
            return (value + alignment - 1u) & ~(alignment - 1u);
        }
    }

    IopMemory::IopMemory()
        : m_ram(RamSize), m_spu2Ram(Spu2RamSize), m_owned(RamSize), m_scratch(ScratchSize)
    {
        reset();
    }

    void IopMemory::reset()
    {
        std::fill(m_ram.begin(), m_ram.end(), uint8_t{0});
        std::fill(m_spu2Ram.begin(), m_spu2Ram.end(), uint8_t{0});
        std::fill(m_owned.begin(), m_owned.end(), uint8_t{0});
        std::fill(m_scratch.begin(), m_scratch.end(), uint8_t{0});
        m_spu2Regs.fill(uint16_t{0});
        m_hardware.clear();
        m_allocations.clear();
        m_heapCursor = HeapBase;
        m_interruptStatus = 0;
        m_interruptMask = 0;
        m_interruptControl = 1;
        m_dmaStarts.clear();
        m_keyOnEvents.clear();
        m_keyOffEvents.clear();
        m_spu2RegWrites.clear();
        m_spu2RamWrites.clear();
        m_spu2ActiveVoices = {0u, 0u};
        for (auto &coreCarry : m_spu2VoiceCycleCarry)
            coreCarry.fill(0u);
        m_spu2LastCycle = 0u;
    }

    uint32_t IopMemory::physicalAddress(uint32_t address) noexcept
    {
        return address & 0x1FFFFFFFu;
    }

    uint8_t IopMemory::read8(uint32_t address) const
    {
        const uint32_t phys = physicalAddress(address);
        if (phys < RamSize)
            return m_ram[phys];
        if (phys >= ScratchBase && phys < ScratchBase + ScratchSize)
            return m_scratch[phys - ScratchBase];
        const uint32_t value = readHardware32(phys & ~3u);
        return static_cast<uint8_t>(value >> ((phys & 3u) * 8u));
    }

    uint16_t IopMemory::read16(uint32_t address) const
    {
        const uint32_t phys = physicalAddress(address);
        if (phys + 1u < RamSize)
        {
            uint16_t value;
            std::memcpy(&value, m_ram.data() + phys, sizeof(value));
            return value;
        }
        if ((phys & 1u) == 0u && phys >= ScratchBase && phys + 1u < ScratchBase + ScratchSize)
        {
            uint16_t value;
            std::memcpy(&value, m_scratch.data() + (phys - ScratchBase), sizeof(value));
            return value;
        }
        if ((phys & 1u) == 0u && isSpu2RegAddress(phys))
            return readSpu2Reg16(phys);
        if ((phys & 1u) == 0u && isHardwareAddress(phys))
        {
            const uint32_t word = readHardware32(phys & ~3u);
            return static_cast<uint16_t>((word >> ((phys & 2u) * 8u)) & 0xFFFFu);
        }
        return static_cast<uint16_t>(read8(address) | (static_cast<uint16_t>(read8(address + 1u)) << 8u));
    }

    uint32_t IopMemory::read32(uint32_t address) const
    {
        const uint32_t phys = physicalAddress(address);
        if ((phys & 3u) == 0u && phys + 3u < RamSize)
        {
            uint32_t value;
            std::memcpy(&value, m_ram.data() + phys, sizeof(value));
            return value;
        }
        if ((phys & 3u) == 0u && phys >= ScratchBase && phys + 3u < ScratchBase + ScratchSize)
        {
            uint32_t value;
            std::memcpy(&value, m_scratch.data() + (phys - ScratchBase), sizeof(value));
            return value;
        }
        if ((phys & 3u) == 0u && isSpu2RegAddress(phys) && isSpu2RegAddress(phys + 2u))
        {
            return static_cast<uint32_t>(readSpu2Reg16(phys)) |
                   (static_cast<uint32_t>(readSpu2Reg16(phys + 2u)) << 16u);
        }
        if ((phys & 3u) == 0u && isHardwareAddress(phys))
            return readHardware32(phys);

        return static_cast<uint32_t>(read8(address)) |
               (static_cast<uint32_t>(read8(address + 1u)) << 8u) |
               (static_cast<uint32_t>(read8(address + 2u)) << 16u) |
               (static_cast<uint32_t>(read8(address + 3u)) << 24u);
    }

    void IopMemory::write8(uint32_t address, uint8_t value)
    {
        const uint32_t phys = physicalAddress(address);
        if (phys < RamSize)
        {
            m_ram[phys] = value;
            markOwned(phys, sizeof(value));
            return;
        }
        if (phys >= ScratchBase && phys < ScratchBase + ScratchSize)
        {
            m_scratch[phys - ScratchBase] = value;
            return;
        }
        if (isSpu2RegAddress(phys))
        {
            const uint32_t aligned16 = phys & ~1u;
            uint16_t cur16 = spu2Reg16(aligned16 - Spu2Base);
            const uint32_t shift8 = (phys & 1u) * 8u;
            cur16 = static_cast<uint16_t>((cur16 & ~(0xFFu << shift8)) | (static_cast<uint32_t>(value) << shift8));
            writeSpu2Reg16(aligned16, cur16);
            return;
        }
        const uint32_t aligned = phys & ~3u;
        uint32_t current = readHardware32(aligned);
        const uint32_t shift = (phys & 3u) * 8u;
        current = (current & ~(0xFFu << shift)) | (static_cast<uint32_t>(value) << shift);
        writeHardware32(aligned, current);
    }

    void IopMemory::write16(uint32_t address, uint16_t value)
    {
        const uint32_t phys = physicalAddress(address);
        if (phys + 1u < RamSize)
        {
            std::memcpy(m_ram.data() + phys, &value, sizeof(value));
            markOwned(phys, sizeof(value));
            return;
        }
        if ((phys & 1u) == 0u && phys >= ScratchBase && phys + 1u < ScratchBase + ScratchSize)
        {
            std::memcpy(m_scratch.data() + (phys - ScratchBase), &value, sizeof(value));
            return;
        }
        if ((phys & 1u) == 0u && isSpu2RegAddress(phys))
        {
            writeSpu2Reg16(phys, value);
            return;
        }
        if ((phys & 1u) == 0u && isHardwareAddress(phys))
        {
            const uint32_t aligned = phys & ~3u;
            uint32_t current = readHardware32(aligned);
            const uint32_t shift = (phys & 2u) * 8u;
            current = (current & ~(0xFFFFu << shift)) | (static_cast<uint32_t>(value) << shift);
            writeHardware32(aligned, current);
            return;
        }
        write8(address, static_cast<uint8_t>(value));
        write8(address + 1u, static_cast<uint8_t>(value >> 8u));
    }

    void IopMemory::write32(uint32_t address, uint32_t value)
    {
        const uint32_t phys = physicalAddress(address);
        if ((phys & 3u) == 0u && phys + 3u < RamSize)
        {
            std::memcpy(m_ram.data() + phys, &value, sizeof(value));
            markOwned(phys, sizeof(value));
            return;
        }
        if ((phys & 3u) == 0u && phys >= ScratchBase && phys + 3u < ScratchBase + ScratchSize)
        {
            std::memcpy(m_scratch.data() + (phys - ScratchBase), &value, sizeof(value));
            return;
        }
        if ((phys & 3u) == 0u && isSpu2RegAddress(phys) && isSpu2RegAddress(phys + 2u))
        {
            writeSpu2Reg16(phys, static_cast<uint16_t>(value & 0xFFFFu));
            writeSpu2Reg16(phys + 2u, static_cast<uint16_t>((value >> 16u) & 0xFFFFu));
            return;
        }
        if ((phys & 3u) == 0u)
        {
            writeHardware32(phys, value);
            return;
        }
        write8(address, static_cast<uint8_t>(value));
        write8(address + 1u, static_cast<uint8_t>(value >> 8u));
        write8(address + 2u, static_cast<uint8_t>(value >> 16u));
        write8(address + 3u, static_cast<uint8_t>(value >> 24u));
    }

    bool IopMemory::readRam(uint32_t address, void *destination, size_t size) const
    {
        const uint32_t phys = physicalAddress(address);
        if ((!destination && size != 0u) || phys > RamSize || size > RamSize - phys)
            return false;
        if (size != 0u)
            std::memcpy(destination, m_ram.data() + phys, size);
        return true;
    }

    bool IopMemory::writeRam(uint32_t address, const void *source, size_t size)
    {
        const uint32_t phys = physicalAddress(address);
        if ((!source && size != 0u) || phys > RamSize || size > RamSize - phys)
            return false;
        if (size != 0u)
        {
            std::memcpy(m_ram.data() + phys, source, size);
            markOwned(phys, size);
        }
        return true;
    }

    bool IopMemory::zeroRam(uint32_t address, size_t size)
    {
        const uint32_t phys = physicalAddress(address);
        if (phys > RamSize || size > RamSize - phys)
            return false;
        if (size != 0u)
        {
            std::memset(m_ram.data() + phys, 0, size);
            markOwned(phys, size);
        }
        return true;
    }

    bool IopMemory::ownsRamRange(uint32_t address, size_t size) const
    {
        const uint32_t phys = physicalAddress(address);
        if (phys > RamSize || size > RamSize - phys)
            return false;
        return std::all_of(m_owned.begin() + phys, m_owned.begin() + phys + size,
                           [](uint8_t value)
                           { return value != 0u; });
    }

    void IopMemory::markOwned(uint32_t address, size_t size)
    {
        if (address > RamSize || size > RamSize - address)
            return;
        std::fill(m_owned.begin() + address, m_owned.begin() + address + size, uint8_t{1});
    }

    bool IopMemory::isHardwareAddress(uint32_t address) const
    {
        const uint32_t phys = physicalAddress(address);
        return (phys >= HardwareBase && phys < HardwareEnd) ||
               (phys >= Spu2Base && phys < Spu2End) ||
               (phys >= SifBase && phys < SifEnd);
    }

    uint32_t IopMemory::readHardware32(uint32_t address) const
    {
        const auto value = m_hardware.find(address);
        if (value != m_hardware.end())
            return value->second;
        switch (address)
        {
        case 0x1F801070u:
            return m_interruptStatus;
        case 0x1F801074u:
            return m_interruptMask;
        case 0x1F801078u:
            return m_interruptControl;
        default:
            return 0u;
        }
    }

    void IopMemory::writeHardware32(uint32_t address, uint32_t value)
    {
        switch (address)
        {
        case 0x1F801070u:
            m_interruptStatus &= value;
            return;
        case 0x1F801074u:
            m_interruptMask = value;
            return;
        case 0x1F801078u:
            m_interruptControl = value & 1u;
            return;
        default:
            break;
        }

        m_hardware[address] = value;

        if ((address != kDmaSpu0Chcr && address != kDmaSpu1Chcr) || (value & kDmaStart) == 0u)
            return;

        const bool secondCore = address == kDmaSpu1Chcr;
        // Clear start/busy bit immediately so driver polling completes cleanly once IRQ fires.
        m_hardware[address] = value & ~kDmaStart;

        const uint32_t statusOffset = secondCore ? 0x744u : 0x344u;
        m_spu2Regs[statusOffset >> 1u] |= 0x80u;

        const uint32_t blockControlAddress = address - sizeof(uint32_t);
        uint32_t blockControl = 0u;
        if (const auto current = m_hardware.find(blockControlAddress); current != m_hardware.end())
            blockControl = current->second;
        const uint32_t wordsPerBlock = std::max<uint32_t>(blockControl & 0xFFFFu, 1u);
        const uint32_t blockCount = std::max<uint32_t>(blockControl >> 16u, 1u);
        const uint64_t transferWords = static_cast<uint64_t>(wordsPerBlock) * blockCount;

        const uint32_t memAddressReg = address - 2 * sizeof(uint32_t);
        uint32_t memAddress = 0u;
        if (const auto current = m_hardware.find(memAddressReg); current != m_hardware.end())
            memAddress = current->second;

        // PS2 IOP DMAC CHCR bit 0: 1 = IOP RAM -> Device (toSpu), 0 = Device -> IOP RAM.
        const bool toSpu = (value & 1u) != 0u;
        const uint32_t transferBytes = static_cast<uint32_t>(transferWords * sizeof(uint32_t));
        const uint16_t admas = spu2Reg16(secondCore ? 0x5B0u : 0x1B0u);
        const bool isAutoDma = toSpu && ((admas & (secondCore ? 0x0003u : 0x0001u)) != 0u);

        uint32_t spuByteAddr = 0u;
        if (!isAutoDma)
        {
            const uint32_t tsaHalf = spu2TsaHalfword(secondCore);
            spuByteAddr = (tsaHalf * 2u) % Spu2RamSize;
            const uint32_t phys = physicalAddress(memAddress);
            const uint32_t validBytes = (phys < RamSize) ? std::min<uint32_t>(transferBytes, RamSize - phys) : 0u;
            if (validBytes > 0u)
            {
                if (toSpu)
                {
                    for (uint32_t i = 0u; i < validBytes; ++i)
                        m_spu2Ram[(spuByteAddr + i) % Spu2RamSize] = m_ram[phys + i];
                }
                else
                {
                    for (uint32_t i = 0u; i < validBytes; ++i)
                        m_ram[phys + i] = m_spu2Ram[(spuByteAddr + i) % Spu2RamSize];
                    markOwned(phys, validBytes);
                }
                setSpu2TsaHalfword(secondCore, (tsaHalf + ((validBytes + 1u) >> 1u)) & 0xFFFFFu);
            }
        }

        m_dmaStarts.push_back(DmaStart{
            secondCore ? kDmaSpu1Irq : kDmaSpu0Irq,
            std::max<uint64_t>(transferWords * 2u, 64u),
            memAddress,
            spuByteAddr,
            transferBytes,
            secondCore,
            toSpu,
            isAutoDma,
        });
    }

    bool IopMemory::isSpu2RegAddress(uint32_t physAddress) const noexcept
    {
        return physAddress >= Spu2Base && physAddress < (Spu2Base + Spu2RegBytes);
    }

    uint16_t IopMemory::spu2Reg16(uint32_t regOffset) const noexcept
    {
        if (regOffset >= Spu2RegBytes)
            return 0u;
        return m_spu2Regs[regOffset >> 1u];
    }

    uint32_t IopMemory::spu2TsaHalfword(bool secondCore) const noexcept
    {
        const uint32_t hiOff = secondCore ? 0x5A8u : 0x1A8u;
        const uint32_t loOff = secondCore ? 0x5AAu : 0x1AAu;
        return ((static_cast<uint32_t>(spu2Reg16(hiOff) & 0xFu) << 16u) |
                static_cast<uint32_t>(spu2Reg16(loOff))) & 0xFFFFFu;
    }

    void IopMemory::setSpu2TsaHalfword(bool secondCore, uint32_t halfwordAddr) noexcept
    {
        const uint32_t masked = halfwordAddr & 0xFFFFFu;
        const uint32_t hiOff = secondCore ? 0x5A8u : 0x1A8u;
        const uint32_t loOff = secondCore ? 0x5AAu : 0x1AAu;
        m_spu2Regs[hiOff >> 1u] = static_cast<uint16_t>(masked >> 16u);
        m_spu2Regs[loOff >> 1u] = static_cast<uint16_t>(masked & 0xFFFFu);
    }

    void IopMemory::setSpu2EndxMask(bool secondCore, uint32_t endxMask) noexcept
    {
        const uint32_t loOff = secondCore ? 0x740u : 0x340u;
        const uint32_t hiOff = secondCore ? 0x742u : 0x342u;
        m_spu2Regs[loOff >> 1u] = static_cast<uint16_t>(endxMask & 0xFFFFu);
        m_spu2Regs[hiOff >> 1u] = static_cast<uint16_t>((endxMask >> 16u) & 0xFFu);
    }

    uint32_t IopMemory::spu2EndxMask(bool secondCore) const noexcept
    {
        const uint32_t loOff = secondCore ? 0x740u : 0x340u;
        const uint32_t hiOff = secondCore ? 0x742u : 0x342u;
        return static_cast<uint32_t>(spu2Reg16(loOff)) |
               ((static_cast<uint32_t>(spu2Reg16(hiOff)) & 0xFFu) << 16u);
    }

    uint16_t IopMemory::readSpu2Reg16(uint32_t physAddress) const
    {
        if (!isSpu2RegAddress(physAddress))
            return 0u;
        const uint32_t regOffset = physAddress - Spu2Base;
        const bool secondCore = (regOffset & 0x400u) != 0u;
        const uint32_t off = regOffset & 0x3FFu;
        if (off == 0x1ACu)
        {
            const uint32_t tsaHalf = spu2TsaHalfword(secondCore);
            const uint32_t byteAddr = (tsaHalf * 2u) % Spu2RamSize;
            const uint16_t word = static_cast<uint16_t>(m_spu2Ram[byteAddr]) |
                                  (static_cast<uint16_t>(m_spu2Ram[(byteAddr + 1u) % Spu2RamSize]) << 8u);
            const_cast<IopMemory *>(this)->setSpu2TsaHalfword(secondCore, (tsaHalf + 1u) & 0xFFFFFu);
            return word;
        }
        return m_spu2Regs[regOffset >> 1u];
    }

    void IopMemory::writeSpu2Reg16(uint32_t physAddress, uint16_t value)
    {
        if (!isSpu2RegAddress(physAddress))
            return;
        const uint32_t regOffset = physAddress - Spu2Base;
        const bool secondCore = (regOffset & 0x400u) != 0u;
        const uint32_t off = regOffset & 0x3FFu;
        const bool isCoreArea = (off < 0x360u);

        if (isCoreArea && (off == 0x1ACu || off == 0x1AEu))
        {
            m_spu2Regs[regOffset >> 1u] = value;
            if (off == 0x1ACu)
            {
                const uint32_t tsaHalf = spu2TsaHalfword(secondCore);
                const uint32_t byteAddr = (tsaHalf * 2u) % Spu2RamSize;
                const uint8_t lo = static_cast<uint8_t>(value & 0xFFu);
                const uint8_t hi = static_cast<uint8_t>(value >> 8u);
                m_spu2Ram[byteAddr] = lo;
                m_spu2Ram[(byteAddr + 1u) % Spu2RamSize] = hi;
                setSpu2TsaHalfword(secondCore, (tsaHalf + 1u) & 0xFFFFFu);
                m_spu2RamWrites.push_back(Spu2RamWrite{byteAddr, {lo, hi}});
            }
            return;
        }

        m_spu2Regs[regOffset >> 1u] = value;
        m_spu2RegWrites.push_back(Spu2RegWrite{static_cast<uint16_t>(regOffset), value});

        if (!isCoreArea)
            return;

        if (off == 0x19Au && (value & 0x0040u) == 0u)
        {
            m_spu2Regs[(secondCore ? 0x744u : 0x344u) >> 1u] &= ~0x0004u;
            m_spu2Regs[0x7C2u >> 1u] &= ~(secondCore ? 0x0008u : 0x0004u);
            return;
        }

        if (off == 0x1A0u || off == 0x1A2u)
        {
            const uint32_t mask = (off == 0x1A0u)
                                      ? static_cast<uint32_t>(value)
                                      : ((static_cast<uint32_t>(value) & 0xFFu) << 16u);
            if (mask != 0u)
            {
                setSpu2EndxMask(secondCore, spu2EndxMask(secondCore) & ~mask);
                const uint32_t coreIdx = secondCore ? 1u : 0u;
                m_spu2ActiveVoices[coreIdx] |= (mask & 0x00FFFFFFu);
                const uint32_t addrBase = secondCore ? 0x5C0u : 0x1C0u;
                for (uint32_t v = 0u; v < 24u; ++v)
                {
                    if ((mask & (1u << v)) != 0u)
                    {
                        const uint32_t vBase = addrBase + v * 12u;
                        const uint16_t ssaHi = m_spu2Regs[vBase >> 1u];
                        const uint16_t ssaLo = m_spu2Regs[(vBase + 2u) >> 1u];
                        m_spu2Regs[(vBase + 8u) >> 1u] = ssaHi;
                        m_spu2Regs[(vBase + 10u) >> 1u] = ssaLo;
                        m_spu2VoiceCycleCarry[coreIdx][v] = 0u;
                        const uint32_t ssaByte = (((static_cast<uint32_t>(ssaHi & 0xFu) << 17u) |
                                                   (static_cast<uint32_t>(ssaLo & 0xFFF8u) << 1u)) &
                                                  0x1FFFF0u);
                        if ((m_spu2Ram[(ssaByte + 1u) & 0x1FFFFFu] & 0x04u) != 0u)
                        {
                            m_spu2Regs[(vBase + 4u) >> 1u] = ssaHi;
                            m_spu2Regs[(vBase + 6u) >> 1u] = ssaLo;
                        }
                    }
                }
                m_keyOnEvents.push_back(KeyOnEvent{mask, secondCore});
            }
        }
        else if (off == 0x1A4u || off == 0x1A6u)
        {
            const uint32_t mask = (off == 0x1A4u)
                                      ? static_cast<uint32_t>(value)
                                      : ((static_cast<uint32_t>(value) & 0xFFu) << 16u);
            if (mask != 0u)
            {
                m_spu2ActiveVoices[secondCore ? 1u : 0u] &= ~mask;
                m_keyOffEvents.push_back(KeyOffEvent{mask, secondCore});
            }
        }
    }

    bool IopMemory::advanceSpu2Voices(uint64_t currentCycle) noexcept
    {
        if (currentCycle <= m_spu2LastCycle)
            return false;
        const uint64_t rawDelta = currentCycle - m_spu2LastCycle;
        m_spu2LastCycle = currentCycle;
        if ((m_spu2ActiveVoices[0] | m_spu2ActiveVoices[1]) == 0u)
            return false;

        const uint64_t delta = std::min<uint64_t>(rawDelta, 36864000ull);
        bool fireIrq9 = false;

        for (uint32_t c = 0u; c < 2u; ++c)
        {
            const uint32_t active = m_spu2ActiveVoices[c];
            if (active == 0u)
                continue;
            const uint32_t coreOff = c ? 0x400u : 0u;
            const bool irqEnabled = (m_spu2Regs[(coreOff + 0x19Au) >> 1u] & 0x0040u) != 0u;
            const uint16_t irqInfoBit = c ? 0x0008u : 0x0004u;
            bool irqLatched = (m_spu2Regs[0x7C2u >> 1u] & irqInfoBit) != 0u;
            const uint32_t irqaBlock = (((static_cast<uint32_t>(m_spu2Regs[(coreOff + 0x19Cu) >> 1u] & 0xFu) << 17u) |
                                         (static_cast<uint32_t>(m_spu2Regs[(coreOff + 0x19Eu) >> 1u] & 0xFFF8u) << 1u)) &
                                        0x1FFFF0u);

            for (uint32_t v = 0u; v < 24u; ++v)
            {
                if ((active & (1u << v)) == 0u)
                    continue;
                const uint16_t vpitch = m_spu2Regs[(coreOff + v * 16u + 4u) >> 1u];
                if (vpitch == 0u)
                    continue;
                const uint32_t cyclesPerBlock = static_cast<uint32_t>(
                    std::clamp<uint64_t>((28ull * 768ull * 0x1000ull) / vpitch, 512ull, 1000000ull));
                uint64_t avail = static_cast<uint64_t>(m_spu2VoiceCycleCarry[c][v]) + delta;
                if (avail < cyclesPerBlock)
                {
                    m_spu2VoiceCycleCarry[c][v] = static_cast<uint32_t>(avail);
                    continue;
                }

                const uint32_t vBase = coreOff + 0x1C0u + v * 12u;
                uint32_t lsax = (((static_cast<uint32_t>(m_spu2Regs[(vBase + 4u) >> 1u] & 0xFu) << 17u) |
                                  (static_cast<uint32_t>(m_spu2Regs[(vBase + 6u) >> 1u] & 0xFFF8u) << 1u)) &
                                 0x1FFFF0u);
                uint32_t nax = (((static_cast<uint32_t>(m_spu2Regs[(vBase + 8u) >> 1u] & 0xFu) << 17u) |
                                 (static_cast<uint32_t>(m_spu2Regs[(vBase + 10u) >> 1u] & 0xFFF8u) << 1u)) &
                                0x1FFFF0u);

                while (avail >= cyclesPerBlock)
                {
                    avail -= cyclesPerBlock;
                    const uint8_t flags = m_spu2Ram[(nax + 1u) & 0x1FFFFFu];
                    if ((flags & 0x04u) != 0u)
                    {
                        lsax = nax;
                        m_spu2Regs[(vBase + 4u) >> 1u] = static_cast<uint16_t>((lsax >> 17u) & 0xFu);
                        m_spu2Regs[(vBase + 6u) >> 1u] = static_cast<uint16_t>((lsax >> 1u) & 0xFFF8u);
                    }
                    if ((flags & 0x01u) != 0u)
                    {
                        setSpu2EndxMask(c != 0u, spu2EndxMask(c != 0u) | (1u << v));
                        const uint32_t prevNax = nax;
                        nax = lsax;
                        if ((flags & 0x02u) == 0u && nax == prevNax)
                        {
                            m_spu2ActiveVoices[c] &= ~(1u << v);
                            avail = 0u;
                        }
                    }
                    else
                    {
                        nax = (nax + 16u) & 0x1FFFF0u;
                    }

                    if (irqEnabled && !irqLatched && nax == irqaBlock)
                    {
                        irqLatched = true;
                        m_spu2Regs[0x7C2u >> 1u] |= irqInfoBit;
                        m_spu2Regs[(coreOff + 0x344u) >> 1u] |= 0x0004u;
                        fireIrq9 = true;
                    }
                }

                m_spu2Regs[(vBase + 8u) >> 1u] = static_cast<uint16_t>((nax >> 17u) & 0xFu);
                m_spu2Regs[(vBase + 10u) >> 1u] = static_cast<uint16_t>((nax >> 1u) & 0xFFF8u);
                m_spu2VoiceCycleCarry[c][v] = static_cast<uint32_t>(avail);
            }
        }

        return fireIrq9;
    }

    uint64_t IopMemory::nextSpu2EventCycle(uint64_t currentCycle, uint64_t fallback) const noexcept
    {
        const bool core0Armed = (m_spu2ActiveVoices[0] != 0u) &&
                                ((m_spu2Regs[0x19Au >> 1u] & 0x0040u) != 0u) &&
                                ((m_spu2Regs[0x7C2u >> 1u] & 0x0004u) == 0u);
        const bool core1Armed = (m_spu2ActiveVoices[1] != 0u) &&
                                ((m_spu2Regs[0x59Au >> 1u] & 0x0040u) != 0u) &&
                                ((m_spu2Regs[0x7C2u >> 1u] & 0x0008u) == 0u);
        if (!core0Armed && !core1Armed)
            return fallback;
        return std::min<uint64_t>(fallback, currentCycle + 21504ull);
    }

    std::optional<IopMemory::DmaStart> IopMemory::takeDmaStart() noexcept
    {
        if (m_dmaStarts.empty())
            return std::nullopt;
        DmaStart result = m_dmaStarts.front();
        m_dmaStarts.pop_front();
        return result;
    }

    std::optional<IopMemory::KeyOnEvent> IopMemory::takeKeyOnEvent() noexcept
    {
        if (m_keyOnEvents.empty())
            return std::nullopt;
        KeyOnEvent result = m_keyOnEvents.front();
        m_keyOnEvents.pop_front();
        return result;
    }

    std::optional<IopMemory::KeyOffEvent> IopMemory::takeKeyOffEvent() noexcept
    {
        if (m_keyOffEvents.empty())
            return std::nullopt;
        KeyOffEvent result = m_keyOffEvents.front();
        m_keyOffEvents.pop_front();
        return result;
    }

    std::optional<IopMemory::Spu2RegWrite> IopMemory::takeSpu2RegWrite() noexcept
    {
        if (m_spu2RegWrites.empty())
            return std::nullopt;
        Spu2RegWrite result = m_spu2RegWrites.front();
        m_spu2RegWrites.pop_front();
        return result;
    }

    std::optional<IopMemory::Spu2RamWrite> IopMemory::takeSpu2RamWrite() noexcept
    {
        if (m_spu2RamWrites.empty())
            return std::nullopt;
        Spu2RamWrite result = m_spu2RamWrites.front();
        m_spu2RamWrites.pop_front();
        return result;
    }

    uint32_t IopMemory::allocate(uint32_t size, uint32_t alignment, std::optional<uint32_t> fixed)
    {
        if (size > HeapLimit - HeapBase)
            return 0u;
        size = alignUp(std::max(size, 1u), 16u);
        alignment = std::max<uint32_t>(alignment, 4u);
        if (fixed)
        {
            const uint32_t address = *fixed;
            if (address < HeapBase || address > HeapLimit || size > HeapLimit - address)
                return 0u;
            for (const auto &block : m_allocations)
                if (address < block.address + block.size && block.address < address + size)
                    return 0u;
            m_allocations.push_back({address, size});
            markOwned(address, size);
            return address;
        }

        // Freed blocks must be reusable. GT3 allocates and releases the IOP
        // heap before loading drivers; a monotonic cursor exhausted it forever.
        uint32_t candidate = alignUp(HeapBase, alignment);
        for (;;)
        {
            bool overlap = false;
            for (const auto &block : m_allocations)
            {
                if (candidate < block.address + block.size && block.address < candidate + size)
                {
                    candidate = alignUp(block.address + block.size, alignment);
                    overlap = true;
                    break;
                }
            }
            if (!overlap)
                break;
        }
        if (candidate > HeapLimit || size > HeapLimit - candidate)
        {
            static const bool testSeconds = (std::getenv("GT3_TEST_SECONDS") != nullptr);
            if (testSeconds)
            {
                static unsigned reported = 0;
                if (reported++ < 5)
                    std::cerr << "[GT3-IOP-heap] requested=" << size
                              << " largest_free=" << maxFreeMemory()
                              << " allocations=" << m_allocations.size() << std::endl;
            }
            return 0u;
        }
        m_allocations.push_back({candidate, size});
        markOwned(candidate, size);
        m_heapCursor = std::max(m_heapCursor, candidate + size);
        return candidate;
    }

    bool IopMemory::freeAllocation(uint32_t address)
    {
        const auto block = std::find_if(m_allocations.begin(), m_allocations.end(),
                                        [&](const Allocation &candidate)
                                        { return candidate.address == address; });
        if (block == m_allocations.end())
            return false;
        std::fill(m_owned.begin() + block->address,
                  m_owned.begin() + block->address + block->size,
                  uint8_t{0});
        m_allocations.erase(block);
        return true;
    }

    uint32_t IopMemory::maxFreeMemory() const
    {
        auto blocks = m_allocations;
        std::sort(blocks.begin(), blocks.end(), [](const Allocation &a, const Allocation &b) {
            return a.address < b.address;
        });
        uint32_t cursor = HeapBase;
        uint32_t largest = 0u;
        for (const auto &block : blocks)
        {
            if (block.address > cursor)
                largest = std::max(largest, block.address - cursor);
            cursor = std::max(cursor, block.address + block.size);
        }
        return std::max(largest, cursor < HeapLimit ? HeapLimit - cursor : 0u);
    }

    std::optional<IopMemory::Allocation> IopMemory::allocationContaining(uint32_t address) const
    {
        const auto block = std::find_if(m_allocations.begin(), m_allocations.end(),
                                        [&](const Allocation &candidate)
                                        {
                                            return address >= candidate.address &&
                                                   address < candidate.address + candidate.size;
                                        });
        if (block == m_allocations.end())
            return std::nullopt;
        return *block;
    }

    std::string IopMemory::readString(uint32_t address, size_t limit) const
    {
        std::string result;
        result.reserve(std::min<size_t>(limit, 64u));
        for (size_t i = 0; i < limit; ++i)
        {
            const char ch = static_cast<char>(read8(address + static_cast<uint32_t>(i)));
            if (ch == '\0')
                break;
            result.push_back(ch);
        }
        return result;
    }
    IopMemory::SpuVoiceParams IopMemory::getSpuVoiceParams(uint32_t voice, bool secondCore) const
    {
        SpuVoiceParams params{};
        if (voice >= 24u)
            return params;
        const uint32_t regBase = (secondCore ? 0x400u : 0x000u) + voice * 16u;
        params.volL = spu2Reg16(regBase + 0u);
        params.volR = spu2Reg16(regBase + 2u);
        params.pitch = spu2Reg16(regBase + 4u);
        params.adsr1 = spu2Reg16(regBase + 6u);
        params.adsr2 = spu2Reg16(regBase + 8u);
        const uint32_t addrBase = (secondCore ? 0x5C0u : 0x1C0u) + voice * 12u;
        const uint32_t ssaHalf = ((static_cast<uint32_t>(spu2Reg16(addrBase + 0u) & 0xFu) << 16u) |
                                  static_cast<uint32_t>(spu2Reg16(addrBase + 2u))) & 0xFFFFFu;
        const uint32_t lsaxHalf = ((static_cast<uint32_t>(spu2Reg16(addrBase + 4u) & 0xFu) << 16u) |
                                   static_cast<uint32_t>(spu2Reg16(addrBase + 6u))) & 0xFFFFFu;
        params.ssaByteAddr = ssaHalf * 2u;
        params.lsaxByteAddr = lsaxHalf * 2u;

        const uint16_t ampL = params.volL & 0x7FFFu;
        const uint16_t ampR = params.volR & 0x7FFFu;
        const uint16_t maxAmp = std::max(ampL, ampR);
        if (maxAmp > 0u)
        {
            const float normVol = static_cast<float>(maxAmp) / (maxAmp > 0x3FFFu ? 32767.0f : 16384.0f);
            params.volume = std::clamp(normVol, 0.05f, 1.0f);
        }
        else
        {
            params.volume = 0.8f;
        }

        if (params.pitch > 0u)
        {
            const float normPitch = static_cast<float>(params.pitch) / 4096.0f;
            params.pitchRatio = std::clamp(normPitch, 0.25f, 4.0f);
        }
        else
        {
            params.pitchRatio = 1.0f;
        }

        return params;
    }
}
