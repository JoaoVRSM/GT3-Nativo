#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace ps2x::iop::detail
{
    class IopMemory
    {
    public:
        static constexpr uint32_t RamSize = 2u * 1024u * 1024u;
        static constexpr uint32_t Spu2RamSize = 2u * 1024u * 1024u;
        static constexpr uint32_t Spu2RegBytes = 0x800u;
        static constexpr uint32_t ScratchBase = 0x1F800000u;
        static constexpr uint32_t ScratchSize = 0x400u;
        static constexpr uint32_t HardwareBase = 0x1F801000u;
        static constexpr uint32_t HardwareEnd = 0x1F900000u;
        static constexpr uint32_t Spu2Base = 0x1F900000u;
        static constexpr uint32_t Spu2End = 0x1FA00000u;
        static constexpr uint32_t SifBase = 0x1D000000u;
        static constexpr uint32_t SifEnd = 0x1D001000u;
        // Local GT3 PAL build: measured end of all 15 IRX images is 0x7d600.
        // Reserve 512 KiB for modules and make the remaining real IOP RAM
        // available to stacks/buffers. The loader enforces this boundary.
        static constexpr uint32_t HeapBase = 0x00080000u;
        static constexpr uint32_t HeapLimit = 0x001F0000u;

        struct Allocation
        {
            uint32_t address = 0;
            uint32_t size = 0;
        };

        struct DmaStart
        {
            int irq = 0;
            uint64_t delayCycles = 0;
            uint32_t iopAddress = 0;
            uint32_t spuAddress = 0;
            uint32_t sizeBytes = 0;
            bool secondCore = false;
            bool toSpu = false;
            bool isAutoDma = false;
        };

        struct KeyOnEvent
        {
            uint32_t voiceMask = 0;
            bool secondCore = false;
        };

        struct KeyOffEvent
        {
            uint32_t voiceMask = 0;
            bool secondCore = false;
        };

        struct Spu2RegWrite
        {
            uint16_t offset = 0;
            uint16_t value = 0;
        };

        struct Spu2RamWrite
        {
            uint32_t spuAddress = 0;
            std::array<uint8_t, 2> data{};
        };

        struct SpuVoiceParams
        {
            uint16_t volL = 0;
            uint16_t volR = 0;
            uint16_t pitch = 0;
            uint16_t adsr1 = 0;
            uint16_t adsr2 = 0;
            uint32_t ssaByteAddr = 0;
            uint32_t lsaxByteAddr = 0;
            float volume = 0.8f;
            float pitchRatio = 1.0f;
        };

        IopMemory();

        void reset();

        [[nodiscard]] uint8_t read8(uint32_t address) const;
        [[nodiscard]] uint16_t read16(uint32_t address) const;
        [[nodiscard]] uint32_t read32(uint32_t address) const;
        void write8(uint32_t address, uint8_t value);
        void write16(uint32_t address, uint16_t value);
        void write32(uint32_t address, uint32_t value);

        [[nodiscard]] bool readRam(uint32_t address, void *destination, size_t size) const;
        [[nodiscard]] bool writeRam(uint32_t address, const void *source, size_t size);
        [[nodiscard]] bool zeroRam(uint32_t address, size_t size);
        [[nodiscard]] bool ownsRamRange(uint32_t address, size_t size) const;
        [[nodiscard]] bool isHardwareAddress(uint32_t address) const;
        [[nodiscard]] std::string readString(uint32_t address, size_t limit = 1024u) const;
        [[nodiscard]] SpuVoiceParams getSpuVoiceParams(uint32_t voice, bool secondCore) const;

        [[nodiscard]] uint32_t allocate(uint32_t size, uint32_t alignment = 16u, std::optional<uint32_t> fixed = std::nullopt);
        [[nodiscard]] bool freeAllocation(uint32_t address);
        [[nodiscard]] uint32_t maxFreeMemory() const;
        [[nodiscard]] std::optional<Allocation> allocationContaining(uint32_t address) const;

        [[nodiscard]] uint32_t interruptStatus() const noexcept { return m_interruptStatus; }
        [[nodiscard]] uint32_t interruptMask() const noexcept { return m_interruptMask; }
        [[nodiscard]] uint32_t interruptControl() const noexcept { return m_interruptControl; }
        void setInterruptStatus(uint32_t value) noexcept { m_interruptStatus = value; }
        void setInterruptMask(uint32_t value) noexcept { m_interruptMask = value; }
        void setInterruptControl(uint32_t value) noexcept { m_interruptControl = value & 1u; }

        [[nodiscard]] std::optional<DmaStart> takeDmaStart() noexcept;
        [[nodiscard]] std::optional<KeyOnEvent> takeKeyOnEvent() noexcept;
        [[nodiscard]] std::optional<KeyOffEvent> takeKeyOffEvent() noexcept;
        [[nodiscard]] std::optional<Spu2RegWrite> takeSpu2RegWrite() noexcept;
        [[nodiscard]] std::optional<Spu2RamWrite> takeSpu2RamWrite() noexcept;
        [[nodiscard]] std::span<const uint8_t> ram() const noexcept { return m_ram; }
        [[nodiscard]] std::span<const uint8_t> spu2Ram() const noexcept { return m_spu2Ram; }
        [[nodiscard]] uint16_t spu2Reg16(uint32_t regOffset) const noexcept;
        void setSpu2EndxMask(bool secondCore, uint32_t endxMask) noexcept;
        [[nodiscard]] uint32_t spu2EndxMask(bool secondCore) const noexcept;
        [[nodiscard]] bool advanceSpu2Voices(uint64_t currentCycle) noexcept;
        [[nodiscard]] uint64_t nextSpu2EventCycle(uint64_t currentCycle, uint64_t fallback) const noexcept;

        [[nodiscard]] static uint32_t physicalAddress(uint32_t address) noexcept;

    private:
        [[nodiscard]] bool isSpu2RegAddress(uint32_t physAddress) const noexcept;
        [[nodiscard]] uint16_t readSpu2Reg16(uint32_t physAddress) const;
        void writeSpu2Reg16(uint32_t physAddress, uint16_t value);
        [[nodiscard]] uint32_t spu2TsaHalfword(bool secondCore) const noexcept;
        void setSpu2TsaHalfword(bool secondCore, uint32_t halfwordAddr) noexcept;
        [[nodiscard]] uint32_t readHardware32(uint32_t address) const;
        void writeHardware32(uint32_t address, uint32_t value);
        void markOwned(uint32_t address, size_t size);

        std::vector<uint8_t> m_ram;
        std::vector<uint8_t> m_spu2Ram;
        std::vector<uint8_t> m_owned;
        std::vector<uint8_t> m_scratch;
        std::array<uint16_t, Spu2RegBytes / 2u> m_spu2Regs{};
        std::unordered_map<uint32_t, uint32_t> m_hardware;
        std::vector<Allocation> m_allocations;
        uint32_t m_heapCursor = HeapBase;
        uint32_t m_interruptStatus = 0;
        uint32_t m_interruptMask = 0;
        uint32_t m_interruptControl = 1;
        std::deque<DmaStart> m_dmaStarts;
        std::deque<KeyOnEvent> m_keyOnEvents;
        std::deque<KeyOffEvent> m_keyOffEvents;
        std::deque<Spu2RegWrite> m_spu2RegWrites;
        std::deque<Spu2RamWrite> m_spu2RamWrites;
        std::array<uint32_t, 2> m_spu2ActiveVoices{};
        std::array<std::array<uint32_t, 24>, 2> m_spu2VoiceCycleCarry{};
        uint64_t m_spu2LastCycle = 0;
    };
}
