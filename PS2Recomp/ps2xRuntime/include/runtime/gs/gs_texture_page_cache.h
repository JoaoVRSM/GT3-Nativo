#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace GSMem
{
    class TexturePageCache
    {
    public:
        static constexpr uint32_t kPageSize = 8192u;
        static constexpr uint32_t kPageShift = 13u;
        static constexpr uint32_t kPageMask = kPageSize - 1u;
        static constexpr uint32_t kMemorySize = 4u * 1024u * 1024u;
        static constexpr uint32_t kPageCount = kMemorySize / kPageSize;

        void Invalidate() noexcept
        {
            m_valid.fill(false);
        }

        const uint8_t* ResolvePage(const uint8_t* vram, uint32_t page) noexcept
        {
            const uint32_t maskedPage = page & (kPageCount - 1u);
            const uint32_t pageBase = maskedPage << kPageShift;
            uint8_t* const cachedPage = m_bytes.data() + pageBase;
            if (!m_valid[maskedPage])
            {
                std::memcpy(cachedPage, vram + pageBase, kPageSize);
                m_valid[maskedPage] = true;
            }
            return cachedPage;
        }

        // Cache every touched page independently for the duration of one draw.
        // This preserves the source when a primitive samples the framebuffer it
        // is updating, without hiding writes from the next primitive in a
        // multi-pass channel shuffle.
        const uint8_t* Resolve(const uint8_t* vram, uint32_t byteAddress) noexcept
        {
            const uint32_t wrappedAddress = byteAddress & (kMemorySize - 1u);
            return ResolvePage(vram, wrappedAddress >> kPageShift) + (wrappedAddress & kPageMask);
        }

    private:
        alignas(64) std::array<uint8_t, kMemorySize> m_bytes{};
        std::array<bool, kMemorySize / kPageSize> m_valid{};
    };
}
