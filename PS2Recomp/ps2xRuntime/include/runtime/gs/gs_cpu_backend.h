#pragma once

#include "runtime/gs/gs_backend.h"
#include "runtime/gs/gs_texture_page_cache.h"

#include <array>
#include <memory>
#include <mutex>
#include <vector>

class GSCpuBackend final : public GSRasterBackend
{
public:
    GSCpuBackend();
    ~GSCpuBackend() override;

    void Initialize(uint8_t *vram, uint32_t vramSize) override;
    void Reset() override;

    void BeginPacket() override;
    void EndPacket() override;
    void Submit(const GSPrimitiveBatch &batch) override;
    void LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut) override;
    void BeginTransfer(const GSTransferCommand &command) override;
    void UploadImage(const uint8_t *data, uint32_t sizeBytes) override;

    void Flush() override;
    void TextureFlush() override;
    void Sync(GSSyncReason reason) override;
    PresentationFrame Present(const GSPresentationRequest &request) override;

    bool ClearFramebuffer(const GSContext &context, uint32_t rgba) override;
    uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) override;

    uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override;
    void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override;
    void SnapshotVram(std::vector<uint8_t> &out) const override;
    GSTransferSnapshot GetTransferSnapshot() const override;

private:
    void ResetUnlocked();
    void LoadClutUnlocked(const GSTex0Reg &tex0, const GSTexClutReg &texclut);
    uint32_t ReadVramUnlocked(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const;
    uint32_t ReadTextureVramUnlocked(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y);
    void WriteVramUnlocked(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value);

    void FlushDeferredUnlocked() const;
    void DrawPrimitive(const GSPrimitiveBatch &batch);
    void DrawSprite(const GSPrimitiveBatch &batch);
    void DrawTriangle(const GSPrimitiveBatch &batch);
    void DrawLine(const GSPrimitiveBatch &batch);
    void WritePixel(const GSDrawState &state, int x, int y, int z, uint8_t r, uint8_t g, uint8_t b, uint8_t a, uint8_t fog, bool alreadyTestedZ = false);
    uint32_t SampleTexture(const GSDrawState &state, float s, float t, float q, uint16_t u, uint16_t v);
    uint32_t LookupCLUT(const GSDrawState &state, uint8_t index, uint8_t cpsm, uint8_t csm, uint8_t csa, uint8_t sourcePsm);
    const uint32_t *EnsureResolvedClut(const GSDrawState &state);

    void PerformLocalToLocalTransfer();
    void PerformLocalToHostTransfer();
    PresentationFrame PresentFromLocalMemory(const GSPresentationRequest &request);
    bool CopyFrameToHostRgba(const GSFrameReg &frame,
                             uint32_t width,
                             uint32_t height,
                             std::vector<uint8_t> &outPixels,
                             bool preserveAlpha,
                             bool useLocalMemoryLayout,
                             bool frameBaseIsPages,
                             bool doubleSourceLines,
                             uint32_t sourceOriginX,
                             uint32_t sourceOriginY,
                             uint32_t sourceHeight = 0u) const;

    using WriteVramFunc = void (*)(uint8_t *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
    using ReadVramFunc = uint32_t (*)(uint8_t *, uint32_t, uint32_t, uint32_t, uint32_t);

    static constexpr size_t kPsmHandlerCount = 1u << 6u;
    mutable std::mutex m_mutex;
    uint8_t *m_vram = nullptr;
    uint32_t m_vramSize = 0;
    std::array<ReadVramFunc, kPsmHandlerCount> m_readVramFuncs{};
    std::array<WriteVramFunc, kPsmHandlerCount> m_writeVramFuncs{};
    std::array<uint16_t, 512> m_clut{};
    std::array<uint32_t, 2> m_clutCbp{};
    // Diagnostic provenance for each 16-entry temporary-CLUT bank.  The GS
    // keeps these banks alive when TEX0.CLD=0 even if their source VRAM is
    // overwritten later, so comparing a draw against current VRAM is not
    // sufficient to validate the palette it actually samples.
    std::array<uint32_t, 32> m_clutLastLoadCbp{};
    std::array<uint8_t, 32> m_clutLastLoadPsm{};
    std::array<uint64_t, 32> m_clutLastLoadHash{};
    std::array<uint64_t, 32> m_clutLastLoadGeneration{};
    uint64_t m_clutLoadGeneration = 0u;
    std::array<uint32_t, 256> m_cachedClut{};
    uint64_t m_cachedClutGeneration = ~0ull;
    uint32_t m_cachedClutStateKey = 0u;
    std::vector<uint32_t> m_l2lSnapshot;
    uint32_t m_lastSceneFbp = 0u;
    bool m_hasSceneFrame = false;
    std::vector<uint32_t> m_channelShuffleSourceSnapshot;
    uint32_t m_channelShuffleSourceFbp = 0u;
    bool m_channelShuffleSourceDirty = true;
    uint64_t m_nonShuffleDisplayDraws = 0u;
    uint64_t m_nonShuffleResolvePasses = 0u;
    mutable GSMem::TexturePageCache m_texturePageCache;
    mutable uint64_t m_flatGlobalGen = 1u;
    struct DeferredBatchState;
    mutable std::unique_ptr<DeferredBatchState> m_deferred;
    mutable uint64_t m_vramWriteGen = 1u;
    mutable uint32_t m_packetDepth = 0u;

    GSTransferCommand m_transfer{};
    GSTransferSnapshot m_transferState{};
    uint64_t m_diagTransferSequence = 0u;
    uint64_t m_diagTransferPayloadHash = 1469598103934665603ull;
    uint32_t m_diagTransferPayloadBytes = 0u;
    uint32_t m_diagTargetUploadLogCount = 0u;
    bool m_diagTargetUpload = false;
    std::vector<uint8_t> m_localToHostBuffer;
    size_t m_localToHostReadPos = 0;
};
