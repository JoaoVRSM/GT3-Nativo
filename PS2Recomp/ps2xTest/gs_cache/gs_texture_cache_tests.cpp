#include "gs_test_support.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <memory>

using namespace GSTest;

namespace
{
    void unalignedTexture()
    {
        BackendFixture f;
        auto tex = texture(GS_PSM_CT32, 31);
        // TBP=31, CT32(8,0): block 31 + swizzled block 1 = physical page 1.
        std::memcpy(f.vram.data() + 8192u, &kRed, sizeof(kRed));
        expectEqual(f.sample(tex, 8), kRed, "non-page-aligned texture base");
    }

    void unalignedWrap()
    {
        BackendFixture f;
        auto tex = texture(GS_PSM_CT32, 16383);
        std::memcpy(f.vram.data(), &kGreen, sizeof(kGreen));
        expectEqual(f.sample(tex, 8), kGreen, "swizzle carry wraps through the 4 MiB boundary");
    }

    void staleMirror()
    {
        BackendFixture f;
        auto tex = texture();
        f.backend.WriteVram(tex.psm, tex.tbp0, tex.tbw, 0, 0, kRed);
        expectEqual(f.sample(tex), kRed, "prime the following physical page");
        f.backend.WriteVram(tex.psm, tex.tbp0, tex.tbw, 0, 0, kGreen);
        f.backend.TextureFlush();
        tex.tbp0 = 31;
        expectEqual(f.sample(tex, 8), kGreen, "TEXFLUSH must not expose stale bytes in the old mirror");
    }

    void pageAlternation()
    {
        BackendFixture f;
        auto tex = texture(GS_PSM_CT32, 31);
        f.backend.WriteVram(tex.psm, tex.tbp0, tex.tbw, 0, 0, kRed);
        f.backend.WriteVram(tex.psm, tex.tbp0, tex.tbw, 8, 0, kGreen);
        for (unsigned i = 0; i < 8; ++i)
        {
            expectEqual(f.sample(tex), kRed, "first physical page");
            expectEqual(f.sample(tex, 8), kGreen, "second physical page in the same logical page");
        }
    }

    void flushVisibility()
    {
        BackendFixture f;
        auto tex = texture();
        f.backend.WriteVram(tex.psm, tex.tbp0, tex.tbw, 0, 0, kRed);
        expectEqual(f.sample(tex), kRed, "initial cache fill");
        f.backend.WriteVram(tex.psm, tex.tbp0, tex.tbw, 0, 0, kGreen);
        expectEqual(f.backend.ReadVram(tex.psm, tex.tbp0, tex.tbw, 0, 0), kGreen, "canonical VRAM changes immediately");
        f.backend.Flush();
        f.backend.Sync(GSSyncReason::Finish);
        expectEqual(f.sample(tex), kRed, "ordinary flush and FINISH do not invalidate texels");
        f.backend.TextureFlush();
        expectEqual(f.sample(tex), kGreen, "TEXFLUSH exposes the updated texels");
    }

    void uploadVisibility()
    {
        BackendFixture f;
        auto tex = texture();
        f.backend.WriteVram(tex.psm, tex.tbp0, tex.tbw, 0, 0, kRed);
        expectEqual(f.sample(tex), kRed, "prime destination");
        GSTransferCommand transfer{};
        transfer.direction = 0;
        transfer.bitbltbuf.dbp = tex.tbp0;
        transfer.bitbltbuf.dbw = tex.tbw;
        transfer.bitbltbuf.dpsm = tex.psm;
        transfer.trxreg.rrw = transfer.trxreg.rrh = 1;
        f.backend.BeginTransfer(transfer);
        f.backend.UploadImage(reinterpret_cast<const uint8_t*>(&kGreen), sizeof(kGreen));
        expectEqual(f.sample(tex), kRed, "host upload does not implicitly flush texels");
        f.backend.TextureFlush();
        expectEqual(f.sample(tex), kGreen, "host upload visible after TEXFLUSH");
    }

    void localCopyVisibility()
    {
        BackendFixture f;
        auto tex = texture();
        f.backend.WriteVram(tex.psm, tex.tbp0, tex.tbw, 0, 0, kRed);
        f.backend.WriteVram(tex.psm, 96, tex.tbw, 0, 0, kGreen);
        expectEqual(f.sample(tex), kRed, "prime destination");
        GSTransferCommand transfer{};
        transfer.direction = 2;
        transfer.bitbltbuf.sbp = 96;
        transfer.bitbltbuf.sbw = transfer.bitbltbuf.dbw = tex.tbw;
        transfer.bitbltbuf.spsm = transfer.bitbltbuf.dpsm = tex.psm;
        transfer.bitbltbuf.dbp = tex.tbp0;
        transfer.trxreg.rrw = transfer.trxreg.rrh = 1;
        f.backend.BeginTransfer(transfer);
        expectEqual(f.sample(tex), kRed, "local copy does not implicitly flush texels");
        f.backend.TextureFlush();
        expectEqual(f.sample(tex), kGreen, "local copy visible after TEXFLUSH");
    }

    void rasterVisibility()
    {
        BackendFixture f;
        auto tex = texture();
        f.backend.WriteVram(tex.psm, tex.tbp0, tex.tbw, 0, 0, kRed);
        expectEqual(f.sample(tex), kRed, "prime render target as texture");
        auto batch = sprite(tex, 0, 0);
        batch.state.prim.tme = false;
        batch.state.context.frame.fbp = tex.tbp0 / 32;
        for (auto& vertex : batch.vertices)
        {
            vertex.r = 0;
            vertex.g = 248;
            vertex.b = 0;
        }
        f.backend.Submit(batch);
        expectEqual(f.sample(tex), kRed, "raster writes do not implicitly flush texels");
        f.backend.TextureFlush();
        expectEqual(f.sample(tex), kGreen, "render-to-texture visible after TEXFLUSH");
    }

    void resetAndRebind()
    {
        BackendFixture f;
        auto tex = texture();
        f.backend.WriteVram(tex.psm, tex.tbp0, tex.tbw, 0, 0, kRed);
        expectEqual(f.sample(tex), kRed, "prime cache");
        f.backend.WriteVram(tex.psm, tex.tbp0, tex.tbw, 0, 0, kGreen);
        f.backend.Reset();
        expectEqual(f.sample(tex), kGreen, "reset invalidates without clearing VRAM");
        std::vector<uint8_t> other(kVramSize);
        std::memcpy(other.data() + 8192u, &kBlue, sizeof(kBlue));
        f.backend.Initialize(other.data(), static_cast<uint32_t>(other.size()));
        expectEqual(f.sample(tex), kBlue, "initialize invalidates the previous VRAM allocation");
    }

    void invalidVramSize()
    {
        BackendFixture f;
        std::vector<uint8_t> shortVram(8192);
        bool rejected = false;
        try { f.backend.Initialize(shortVram.data(), static_cast<uint32_t>(shortVram.size())); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "undersized VRAM must be rejected before masked accesses can escape it");
        f.backend.WriteVram(GS_PSM_CT32, 32, 2, 0, 0, kGreen);
        expectEqual(f.sample(texture()), kGreen, "failed initialize preserves the existing backend binding");
        f.backend.Initialize(nullptr, 0);
        expectEqual(f.backend.ReadVram(GS_PSM_CT32, 32, 2, 0, 0), 0, "null binding is safe");
    }

    void reservedPsm()
    {
        BackendFixture f;
        auto tex = texture(0x3F);
        f.backend.WriteVram(GS_PSM_CT32, 32, 2, 0, 0, kGreen);
        f.backend.WriteVram(0x3F, 32, 2, 0, 0, kRed);
        expectEqual(f.backend.ReadVram(GS_PSM_CT32, 32, 2, 0, 0), kGreen, "reserved writes are no-op");
        expectEqual(f.backend.ReadVram(0x3F, 32, 2, 0, 0), 0, "reserved raw reads use null semantics");
        expectEqual(f.sample(tex), 0xFFFF00FFu, "reserved sampling preserves the existing magenta diagnostic");
    }

    void raceSlotPresentation()
    {
        constexpr uint32_t scenePage = 241u;
        const auto publish = [&](BackendFixture& f, uint16_t displayPage, uint32_t oddRowColor) {
            // The scene's odd source row is not written to the half-height HUD buffer.
            f.backend.WriteVram(GS_PSM_CT32, scenePage * 32u, 10, 0, 1, oddRowColor);
            GSPrimitiveBatch triangle{};
            triangle.vertexCount = 3;
            triangle.state.prim.type = GS_PRIM_TRIANGLE;
            triangle.state.context.frame.fbw = 10;
            triangle.state.context.frame.fbp = scenePage;
            f.backend.Submit(triangle);

            auto tex = texture(GS_PSM_T8H);
            tex.tbw = 10;
            tex.cbp = 0;
            auto strip = sprite(tex, 0, 0);
            strip.state.context.frame.fbp = displayPage;
            strip.state.context.frame.psm = GS_PSM_CT24;
            strip.state.context.frame.fbw = 10;
            strip.state.context.frame.fbmsk = 0xffffff00u;
            f.backend.Submit(strip);
        };
        const auto check = [&](BackendFixture& f, uint16_t page, uint32_t expected) {
            GSPresentationRequest request{};
            request.vsyncTick = 8001;
            request.dispfb2 = page;
            const auto frame = f.backend.Present(request);
            if (!(frame && frame.usedPreferred && frame.displayFbp == page && frame.sourceFbp == scenePage)) {
                std::cerr << "DEBUG: frame=" << static_cast<bool>(frame) << " preferred=" << frame.usedPreferred
                          << " dispFbp=" << frame.displayFbp << " page=" << page
                          << " srcFbp=" << frame.sourceFbp << " scenePage=" << scenePage << std::endl;
            }
            require(frame && frame.usedPreferred && frame.displayFbp == page && frame.sourceFbp == scenePage,
                    "race slot must supply the requested display page");
            uint32_t rgba;
            std::memcpy(&rgba, frame.pixels.data() + 640u * 4u, sizeof(rgba));
            expectEqual(rgba & 0xffffffu, expected & 0xffffffu, "odd source row or live HUD");
        };
        auto f = std::make_unique<BackendFixture>();
        // A pre-3D bootstrap shuffle (0 scene triangles on FBP 241) must not publish garbage.
        f->backend.WriteVram(GS_PSM_CT32, scenePage * 32u, 10, 0, 1, kBlue);
        {
            auto bootstrapTex = texture(GS_PSM_T8H);
            bootstrapTex.tbw = 10;
            bootstrapTex.cbp = 0;
            auto bootstrapStrip = sprite(bootstrapTex, 0, 0);
            bootstrapStrip.state.context.frame.fbp = 160;
            bootstrapStrip.state.context.frame.psm = GS_PSM_CT24;
            bootstrapStrip.state.context.frame.fbw = 10;
            bootstrapStrip.state.context.frame.fbmsk = 0xffffff00u;
            f->backend.Submit(bootstrapStrip);
        }
        publish(*f, 0, kRed);
        check(*f, 0, kRed);
        check(*f, 0, kRed);
        if (std::getenv("GT3_BENCH_REPEATED_PRESENT"))
        {
            const auto start = std::chrono::steady_clock::now();
            for (int n = 0; n < 240; ++n)
                check(*f, 0, kRed);
            std::cout << "240 repeated presentations (ms): "
                      << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() << '\n';
        }
        // Raw VRAM mutations (such as mid-frame FBP 241 texture uploads or non-HUD bytes)
        // must never corrupt the published 3D snapshot or synthesize fake HUD overlays.
        f->backend.WriteVram(GS_PSM_CT24, 0, 10, 0, 0, kGreen);
        f->backend.WriteVram(GS_PSM_CT32, scenePage * 32u, 10, 0, 1, 0u);
        check(*f, 0, kRed);
        // A 100% transparent alpha-blended HUD texel (As == 0 with (Cs - Cd) * As + Cd)
        // must not set hudMask or stamp FBP 0's half-height post-shuffle pixels over odd scene rows.
        auto transparentHud = sprite(texture(), 0, 0);
        transparentHud.state.prim.tme = false;
        transparentHud.state.prim.abe = true;
        transparentHud.state.context.alpha = 0x44ull;
        transparentHud.state.context.frame.fbp = 0;
        transparentHud.state.context.frame.fbw = 10;
        transparentHud.state.context.frame.psm = GS_PSM_CT24;
        transparentHud.vertices[0].r = transparentHud.vertices[1].r = 0xF8u;
        transparentHud.vertices[0].g = transparentHud.vertices[1].g = 0xF8u;
        transparentHud.vertices[0].b = transparentHud.vertices[1].b = 0xF8u;
        transparentHud.vertices[0].a = transparentHud.vertices[1].a = 0x00u;
        f->backend.Submit(transparentHud);
        check(*f, 0, kRed);
        // An indexed HUD sprite whose CLUT bank is 100% zero (unuploaded palette)
        // must not stamp an opaque black rectangle over the 3D scene when TCC=0.
        auto zeroClutHud = sprite(texture(GS_PSM_T4, 300), 0, 0);
        zeroClutHud.state.prim.tme = true;
        zeroClutHud.state.context.tex0.tcc = 0;
        zeroClutHud.state.context.tex0.cpsm = GS_PSM_CT32;
        zeroClutHud.state.context.tex0.cbp = 310;
        zeroClutHud.state.context.tex0.cld = 1;
        zeroClutHud.state.context.frame.fbp = 0;
        zeroClutHud.state.context.frame.fbw = 10;
        zeroClutHud.state.context.frame.psm = GS_PSM_CT24;
        f->backend.LoadClut(zeroClutHud.state.context.tex0, zeroClutHud.state.texclut);
        f->backend.Submit(zeroClutHud);
        check(*f, 0, kRed);
        // Valid indexed HUD draws backed by FBP 241 pages (e.g. TBP 7712 Lap 1/2) or high VRAM
        // (e.g. TBP 16098 6th) must render once their CLUT bank is populated.
        f->backend.WriteVram(GS_PSM_CT32, 7875, 1, 1, 0, kGreen);
        f->backend.WriteVram(GS_PSM_CT32, 7712, 1, 0, 0, 0x11111111u);
        auto fbp241Hud = sprite(texture(GS_PSM_T4, 7712), 0, 0);
        fbp241Hud.state.prim.tme = true;
        fbp241Hud.state.context.tex0.tcc = 0;
        fbp241Hud.state.context.tex0.cpsm = GS_PSM_CT32;
        fbp241Hud.state.context.tex0.cbp = 7875;
        fbp241Hud.state.context.tex0.cld = 1;
        fbp241Hud.state.context.frame.fbp = 0;
        fbp241Hud.state.context.frame.fbw = 10;
        fbp241Hud.state.context.frame.psm = GS_PSM_CT24;
        f->backend.TextureFlush();
        f->backend.LoadClut(fbp241Hud.state.context.tex0, fbp241Hud.state.texclut);
        f->backend.Submit(fbp241Hud);
        check(*f, 0, kGreen);

        publish(*f, 0, kRed);
        f->backend.WriteVram(GS_PSM_CT32, 16096, 1, 1, 0, kBlue);
        f->backend.WriteVram(GS_PSM_CT32, 16098, 1, 0, 0, 0x11111111u);
        auto highVramHud = sprite(texture(GS_PSM_T4, 16098), 0, 0);
        highVramHud.state.prim.tme = true;
        highVramHud.state.context.tex0.tcc = 0;
        highVramHud.state.context.tex0.cpsm = GS_PSM_CT32;
        highVramHud.state.context.tex0.cbp = 16096;
        highVramHud.state.context.tex0.cld = 1;
        highVramHud.state.context.frame.fbp = 0;
        highVramHud.state.context.frame.fbw = 10;
        highVramHud.state.context.frame.psm = GS_PSM_CT24;
        f->backend.TextureFlush();
        f->backend.LoadClut(highVramHud.state.context.tex0, highVramHud.state.texclut);
        f->backend.Submit(highVramHud);
        check(*f, 0, kBlue);

        publish(*f, 0, kRed);
        auto hud = sprite(texture(), 0, 0);
        hud.state.prim.tme = false;
        hud.state.context.frame.fbp = 0;
        hud.state.context.frame.fbw = 10;
        hud.state.context.frame.psm = GS_PSM_CT24;
        hud.vertices[0].r = hud.vertices[1].r = static_cast<uint8_t>(kGreen & 0xFFu);
        hud.vertices[0].g = hud.vertices[1].g = static_cast<uint8_t>((kGreen >> 8) & 0xFFu);
        hud.vertices[0].b = hud.vertices[1].b = static_cast<uint8_t>((kGreen >> 16) & 0xFFu);
        hud.vertices[0].a = hud.vertices[1].a = 0x80u;
        f->backend.Submit(hud);
        check(*f, 0, kGreen);

        // Starting the next 3D pass on FBP 241 closes staging slots while keeping the published
        // slot intact; subsequent non-HUD pre-shuffle writes to FBP 0 must not corrupt hudMask.
        GSPrimitiveBatch nextTriangle{};
        nextTriangle.vertexCount = 3;
        nextTriangle.state.prim.type = GS_PRIM_TRIANGLE;
        nextTriangle.state.context.frame.fbp = scenePage;
        nextTriangle.state.context.frame.fbw = 10;
        f->backend.Submit(nextTriangle);
        f->backend.WriteVram(GS_PSM_CT32, 7712, 10, 0, 0, kBlue);
        auto preShuffleStrip = sprite(texture(GS_PSM_CT32, 7712), 0, 0);
        preShuffleStrip.state.prim.tme = true;
        preShuffleStrip.state.context.tex0.tbw = 10;
        preShuffleStrip.state.context.frame.fbp = 0;
        preShuffleStrip.state.context.frame.fbw = 10;
        preShuffleStrip.state.context.frame.psm = GS_PSM_CT24;
        f->backend.TextureFlush();
        f->backend.Submit(preShuffleStrip);
        check(*f, 0, kGreen);
        publish(*f, 160, kBlue);
        check(*f, 160, kBlue);
        check(*f, 0, kGreen);
        f->backend.Reset();
        publish(*f, 0, kBlue);
        check(*f, 0, kBlue);
        auto other = std::make_unique<BackendFixture>();
        publish(*other, 0, kRed);
        check(*other, 0, kRed);
        check(*f, 0, kBlue);

        // Stopping T8H and switching to direct menu draws across DISPFB flips
        // must expire RaceDisplaySlot cleanly and render local VRAM scaled 256->448.
        auto menuDraw = [&](uint16_t page, uint32_t color, uint64_t vsync) {
            f->backend.WriteVram(GS_PSM_CT32, page * 32u, 10, 0, 255, color);
            auto sp = sprite(texture(), 0, 0);
            sp.state.prim.tme = false;
            sp.state.context.frame.fbp = page;
            sp.state.context.frame.fbw = 10;
            sp.state.context.frame.psm = GS_PSM_CT24;
            sp.vertices[0].r = sp.vertices[1].r = static_cast<uint8_t>(color & 0xFFu);
            sp.vertices[0].g = sp.vertices[1].g = static_cast<uint8_t>((color >> 8) & 0xFFu);
            sp.vertices[0].b = sp.vertices[1].b = static_cast<uint8_t>((color >> 16) & 0xFFu);
            sp.vertices[0].a = sp.vertices[1].a = 0x80u;
            f->backend.Submit(sp);

            GSPresentationRequest req{};
            req.vsyncTick = vsync;
            req.pmode = 0x66ull;
            req.smode2 = 0x3ull;
            req.dispfb2 = page | (10ull << 9) | (static_cast<uint64_t>(GS_PSM_CT24) << 15);
            req.display2 = (2559ull << 32) | (511ull << 44) | (3ull << 23);
            return f->backend.Present(req);
        };
        const auto post0 = menuDraw(0, kGreen, 8002);
        require(post0 && post0.usedPreferred, "first direct frame before threshold may still use race slot");
        (void)menuDraw(160, kGreen, 8003);
        (void)menuDraw(0, kGreen, 8004);
        const auto expiredFrame = menuDraw(160, kGreen, 8005);
        require(expiredFrame && !expiredFrame.usedPreferred && expiredFrame.displayFbp == 160u,
                "RaceDisplaySlot must yield to local presentation once T8H stops");
        uint32_t bottomPixel = 0u;
        std::memcpy(&bottomPixel, expiredFrame.pixels.data() + (447u * 640u) * 4u, sizeof(bottomPixel));
        expectEqual(bottomPixel & 0xFFFFFFu, kGreen & 0xFFFFFFu,
                    "expired menu fallback must scale PAL 256-line framebuffer to row 447");

        // Re-entering race and explicitly clearing a buffer must invalidate even when
        // activeSceneTriBatches > 0 from residual 3D setup triangles.
        publish(*f, 0, kRed);
        GSPrimitiveBatch residualTri{};
        residualTri.vertexCount = 3;
        residualTri.state.prim.type = GS_PRIM_TRIANGLE;
        residualTri.state.context.frame.fbw = 10;
        residualTri.state.context.frame.fbp = scenePage;
        f->backend.Submit(residualTri);
        GSContext clearCtx{};
        clearCtx.frame.fbp = 0;
        clearCtx.frame.fbw = 10;
        clearCtx.frame.psm = GS_PSM_CT24;
        clearCtx.frame.fbmsk = 0u;
        clearCtx.scissor.x0 = 0;
        clearCtx.scissor.y0 = 0;
        clearCtx.scissor.x1 = 639;
        clearCtx.scissor.y1 = 255;
        require(f->backend.ClearFramebuffer(clearCtx, 0u), "ClearFramebuffer should succeed");
        f->backend.WriteVram(GS_PSM_CT32, 0u, 10, 0, 1, kGreen);
        GSPresentationRequest afterClearReq{};
        afterClearReq.vsyncTick = 8010;
        afterClearReq.pmode = 0x66ull;
        afterClearReq.smode2 = 0x3ull;
        afterClearReq.dispfb2 = 0ull | (10ull << 9) | (static_cast<uint64_t>(GS_PSM_CT24) << 15);
        afterClearReq.display2 = (2559ull << 32) | (511ull << 44) | (3ull << 23);
        const auto afterClear = f->backend.Present(afterClearReq);
        require(afterClear && !afterClear.usedPreferred,
                "ClearFramebuffer on active display buffer must invalidate RaceDisplaySlot despite residual tri batches");
    }
}

int main(int argc, char** argv)
{
    return run(argc, argv, {
        {"unaligned_texture", unalignedTexture}, {"unaligned_wrap", unalignedWrap},
        {"stale_mirror", staleMirror}, {"page_alternation", pageAlternation},
        {"flush_visibility", flushVisibility}, {"upload_visibility", uploadVisibility},
        {"local_copy_visibility", localCopyVisibility}, {"raster_visibility", rasterVisibility},
        {"reset_and_rebind", resetAndRebind}, {"invalid_vram_size", invalidVramSize},
        {"reserved_psm", reservedPsm}, {"race_slot_presentation", raceSlotPresentation}
    });
}
