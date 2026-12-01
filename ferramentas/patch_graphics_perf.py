import os
import sys

target_path = 'PS2Recomp/ps2xRuntime/src/lib/gs/gs_cpu_backend.cpp'
with open(target_path, 'r', encoding='utf-8') as f:
    content = f.read()

# 1. Update polyphonyRgbShuffle height and doubleSource
target1 = """            constexpr u32 width = 640u;
            const bool doubleSource = (std::getenv("GT3_GS_NO_DOUBLE_SOURCE_LINES") == nullptr);
            const u32 height = 256u;"""

replacement1 = """            constexpr u32 width = 640u;
            // The PS2 GS PCRTC displays 448 scanlines in standard interlaced frame mode.
            // GT3 submits channel shuffle sprites to copy and color-grade the 3D scene from
            // source (FBP 241) into destination (FBP 0 or 160).
            // Composing the full 640x448 frame at 1:1 scale on the first strip ensures the
            // complete display buffer is populated without vertical squashing or missing scanlines.
            // This allows the native HUD (speedometer, tachometer, lap times) to render directly
            // on top of FBP 0 / 160 at native PS2 resolution without raw buffer fallbacks.
            uint32_t height = 448u;
            if (const char *envHeight = std::getenv("GT3_GS_SHUFFLE_HEIGHT"))
                height = static_cast<uint32_t>(std::strtoul(envHeight, nullptr, 0));
            const bool doubleSource = (std::getenv("GT3_GS_DOUBLE_SOURCE_LINES") != nullptr);"""

if target1 not in content:
    print("ERROR: target1 not found!")
    sys.exit(1)

content = content.replace(target1, replacement1, 1)

# 2. Optimize rowOffset and remove duplicate WriteVramUnlocked(GS_PSM_CT24)
target2 = """            for (u32 y = 0; y < height; ++y)
            {
                for (u32 x = 0; x < width; ++x)
                {
                    const u32 srcY = doubleSource ? (y * 2u) : y;
                    const u32 source = m_channelShuffleSourceSnapshot[srcY * width + x];
                    const uint8_t sr = static_cast<uint8_t>(source);
                    const uint8_t sg = static_cast<uint8_t>(source >> 8u);
                    const uint8_t sb = static_cast<uint8_t>(source >> 16u);

                    uint8_t red = clutValid ? static_cast<uint8_t>(clutTable[sr] & 0xFFu) : sr;
                    uint8_t green = clutValid ? static_cast<uint8_t>((clutTable[sg] >> 8u) & 0xFFu) : sg;
                    uint8_t blue = clutValid ? static_cast<uint8_t>((clutTable[sb] >> 16u) & 0xFFu) : sb;
                    if (clutValid && green == 0u && red != 0u && (clutTable[sg] & 0xFFu) != 0u)
                        green = static_cast<uint8_t>(clutTable[sg] & 0xFFu);
                    if (clutValid && blue == 0u && red != 0u && (clutTable[sb] & 0xFFu) != 0u)
                        blue = static_cast<uint8_t>(clutTable[sb] & 0xFFu);

                    const u32 output = static_cast<u32>(red) |
                                       (static_cast<u32>(green) << 8u) |
                                       (static_cast<u32>(blue) << 16u) |
                                       0x80000000u;
                    WriteVramUnlocked(GS_PSM_CT32, destinationBase, 10u, x, y, output);
                    WriteVramUnlocked(GS_PSM_CT24, destinationBase, 10u, x, y, output);
                }
            }"""

replacement2 = """            for (u32 y = 0; y < height; ++y)
            {
                const u32 srcY = doubleSource ? (y * 2u) : y;
                const size_t rowOffset = static_cast<size_t>(srcY) * width;
                for (u32 x = 0; x < width; ++x)
                {
                    const u32 source = m_channelShuffleSourceSnapshot[rowOffset + x];
                    const uint8_t sr = static_cast<uint8_t>(source);
                    const uint8_t sg = static_cast<uint8_t>(source >> 8u);
                    const uint8_t sb = static_cast<uint8_t>(source >> 16u);

                    uint8_t red = clutValid ? static_cast<uint8_t>(clutTable[sr] & 0xFFu) : sr;
                    uint8_t green = clutValid ? static_cast<uint8_t>((clutTable[sg] >> 8u) & 0xFFu) : sg;
                    uint8_t blue = clutValid ? static_cast<uint8_t>((clutTable[sb] >> 16u) & 0xFFu) : sb;
                    if (clutValid && green == 0u && red != 0u && (clutTable[sg] & 0xFFu) != 0u)
                        green = static_cast<uint8_t>(clutTable[sg] & 0xFFu);
                    if (clutValid && blue == 0u && red != 0u && (clutTable[sb] & 0xFFu) != 0u)
                        blue = static_cast<uint8_t>(clutTable[sb] & 0xFFu);

                    const u32 output = static_cast<u32>(red) |
                                       (static_cast<u32>(green) << 8u) |
                                       (static_cast<u32>(blue) << 16u) |
                                       0x80000000u;
                    WriteVramUnlocked(GS_PSM_CT32, destinationBase, 10u, x, y, output);
                }
            }"""

if target2 not in content:
    print("ERROR: target2 not found!")
    sys.exit(1)

content = content.replace(target2, replacement2, 1)

# 3. Optimize Present() snapshot copy: only copy channelShuffleSnapshot if fallback is enabled
target3 = """        snapshot.resize(m_vramSize);
        std::memcpy(snapshot.data(), m_vram, m_vramSize);
        channelShuffleSnapshot = m_channelShuffleSourceSnapshot;
        channelShuffleFbp = m_channelShuffleSourceFbp;
    }
    if (snapshot.empty())
        return {};

    thread_local GSCpuBackend snapshotBackend;
    snapshotBackend.Initialize(snapshot.data(), static_cast<uint32_t>(snapshot.size()));
    snapshotBackend.m_channelShuffleSourceSnapshot = std::move(channelShuffleSnapshot);
    snapshotBackend.m_channelShuffleSourceFbp = channelShuffleFbp;
    snapshotBackend.m_channelShuffleSourceDirty = false;
    return snapshotBackend.PresentFromLocalMemory(request);"""

replacement3 = """        snapshot.resize(m_vramSize);
        std::memcpy(snapshot.data(), m_vram, m_vramSize);
        if (std::getenv("GT3_GS_RACE_FRAME_FALLBACK"))
        {
            channelShuffleSnapshot = m_channelShuffleSourceSnapshot;
            channelShuffleFbp = m_channelShuffleSourceFbp;
        }
    }
    if (snapshot.empty())
        return {};

    thread_local GSCpuBackend snapshotBackend;
    static thread_local bool s_snapshotBackendInitialized = false;
    if (!s_snapshotBackendInitialized)
    {
        snapshotBackend.Initialize(snapshot.data(), static_cast<uint32_t>(snapshot.size()));
        s_snapshotBackendInitialized = true;
    }
    else
    {
        snapshotBackend.m_vram = snapshot.data();
        snapshotBackend.m_vramSize = static_cast<uint32_t>(snapshot.size());
    }
    if (std::getenv("GT3_GS_RACE_FRAME_FALLBACK"))
    {
        snapshotBackend.m_channelShuffleSourceSnapshot = std::move(channelShuffleSnapshot);
        snapshotBackend.m_channelShuffleSourceFbp = channelShuffleFbp;
        snapshotBackend.m_channelShuffleSourceDirty = false;
    }
    return snapshotBackend.PresentFromLocalMemory(request);"""

if target3 not in content:
    print("ERROR: target3 not found!")
    sys.exit(1)

content = content.replace(target3, replacement3, 1)

# 4. In PresentFromLocalMemory: default doubleSourceLines to false (only enable if GT3_GS_DOUBLE_SOURCE_LINES is set)
target4 = """    const bool doubleSourceLines = smode2.interlaced && smode2.frameMode && (std::getenv("GT3_GS_NO_DOUBLE_SOURCE_LINES") == nullptr);"""
replacement4 = """    const bool doubleSourceLines = smode2.interlaced && smode2.frameMode && (std::getenv("GT3_GS_DOUBLE_SOURCE_LINES") != nullptr);"""

if target4 not in content:
    print("ERROR: target4 not found!")
    sys.exit(1)

content = content.replace(target4, replacement4, 1)

# 5. In PresentFromLocalMemory: optimize candidate checking so it skips redundant de-swizzle when frame already has content
target5 = """        if (!usedPreferred && displayFrame.fbp == 0u)
        {
            const uint32_t currentNonBlack = countNonBlackPixels(pixels, width, height);
            static uint32_t s_logCount = 0;
            if (s_logCount < 10u)
            {
                ++s_logCount;
                std::cerr << "[GS-Present] displayFrame fbp=0 nonBlack=" << currentNonBlack
                          << " contextFrames=2" << std::endl;
                for (const auto &c : request.contextFrames)
                {
                    std::vector<uint8_t> cPix;
                    CopyFrameToHostRgba(c, width, height, cPix, preserveAlpha, true, true, doubleSourceLines, 0u, 0u);
                    std::cerr << "   candidate fbp=0x" << std::hex << c.fbp << " fbw=0x" << c.fbw
                              << std::dec << " nonBlack=" << countNonBlackPixels(cPix, width, height) << std::endl;
                }
            }

            for (const GSFrameReg &candidate : request.contextFrames)"""

replacement5 = """        if (!usedPreferred && displayFrame.fbp == 0u)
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
                              << " contextFrames=" << request.contextFrames.size() << std::endl;
                    for (const auto &c : request.contextFrames)
                    {
                        std::vector<uint8_t> cPix;
                        CopyFrameToHostRgba(c, width, height, cPix, preserveAlpha, true, true, doubleSourceLines, 0u, 0u);
                        std::cerr << "   candidate fbp=0x" << std::hex << c.fbp << " fbw=0x" << c.fbw
                                  << std::dec << " nonBlack=" << countNonBlackPixels(cPix, width, height) << std::endl;
                    }
                }

                for (const GSFrameReg &candidate : request.contextFrames)"""

if target5 not in content:
    print("ERROR: target5 not found!")
    sys.exit(1)

content = content.replace(target5, replacement5, 1)

# Close the candidate if-block
target6 = """                if (currentNonBlack == 0u || (candidateNonBlack > currentNonBlack * 2u && candidateNonBlack > 500u))
                {
                    selected = candidate;
                    pixels = s_candidatePixels;
                    break;
                }
            }
        }
        return true;"""

replacement6 = """                if (currentNonBlack == 0u || (candidateNonBlack > currentNonBlack * 2u && candidateNonBlack > 500u))
                {
                    selected = candidate;
                    pixels = s_candidatePixels;
                    break;
                }
            }
            }
        }
        return true;"""

if target6 not in content:
    print("ERROR: target6 not found!")
    sys.exit(1)

content = content.replace(target6, replacement6, 1)

with open(target_path, 'w', encoding='utf-8') as f:
    f.write(content)

print("SUCCESS: All 6 patches applied successfully!")
