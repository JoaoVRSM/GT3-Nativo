#pragma once

#include "runtime/gs/gs_gl_frame_bridge.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(_WIN32)
#ifndef APIENTRY
#define APIENTRY __stdcall
#endif
#ifndef WINGDIAPI
#define WINGDIAPI __declspec(dllimport)
#endif
#include <GL/gl.h>
extern "C" void * __stdcall wglGetProcAddress(const char *name);

namespace gs_gpu
{

class GSGlRenderer
{
public:
    using HdImageLoaderFn = bool (*)(const char *path, std::vector<uint8_t> &outRgba, int &outW, int &outH);
    using HdImageDumperFn = void (*)(const char *path, const uint8_t *rgba, int w, int h);

    GSGlRenderer() = default;
    ~GSGlRenderer() { shutdown(); }

    void setRemasterCallbacks(HdImageLoaderFn loader, HdImageDumperFn dumper)
    {
        m_hdImageLoader = loader;
        m_hdImageDumper = dumper;
        scanRemasterTextures();
    }

    bool init(int scaleFactor = 3)
    {
        if (m_initialized)
            return true;
        if (!loadGlFunctions())
        {
            std::cerr << "[GT3-GPU] Failed to load OpenGL 3.3 functions; falling back to CPU.\n";
            return false;
        }
        if (!compileShaders())
        {
            std::cerr << "[GT3-GPU] Failed to compile PS2 GS OpenGL shaders; falling back to CPU.\n";
            return false;
        }

        m_glGenVertexArrays(1, &m_vao);
        m_glGenBuffers(1, &m_vbo);
        m_glBindVertexArray(m_vao);
        m_glBindBuffer(kGlArrayBuffer, m_vbo);
        m_glBufferData(kGlArrayBuffer, 64 * 1024 * sizeof(GpuVertex), nullptr, kGlStreamDraw);
        m_vboCapacity = 64 * 1024;

        // Attribute 0: vec3 pos (x, y, z)
        m_glEnableVertexAttribArray(0);
        m_glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(GpuVertex),
                                reinterpret_cast<const void *>(offsetof(GpuVertex, x)));
        // Attribute 1: vec3 stq (s, t, q)
        m_glEnableVertexAttribArray(1);
        m_glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(GpuVertex),
                                reinterpret_cast<const void *>(offsetof(GpuVertex, s)));
        // Attribute 2: vec4 rgba (normalized u8 -> 0..1)
        m_glEnableVertexAttribArray(2);
        m_glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(GpuVertex),
                                reinterpret_cast<const void *>(offsetof(GpuVertex, r)));
        // Attribute 3: float fog (normalized u8 -> 0..1)
        m_glEnableVertexAttribArray(3);
        m_glVertexAttribPointer(3, 1, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(GpuVertex),
                                reinterpret_cast<const void *>(offsetof(GpuVertex, fog)));

        m_glBindVertexArray(0);
        m_glBindBuffer(kGlArrayBuffer, 0);

        // Query max MSAA samples; default to 4x MSAA (optimal speed/quality balance with FXAA),
        // with optional override via GT3_GPU_MSAA (e.g. 8, 4, 2, 1).
        GLint maxSamples = 4;
        glGetIntegerv(kGlMaxSamples, &maxSamples);
        if (glGetError() != GL_NO_ERROR || maxSamples < 1)
            maxSamples = 4;
        int desiredMsaa = 4;
        if (const char *msaaEnv = std::getenv("GT3_GPU_MSAA"))
        {
            const int parsedMsaa = std::atoi(msaaEnv);
            if (parsedMsaa >= 1 && parsedMsaa <= 16)
                desiredMsaa = parsedMsaa;
        }
        m_msaaSamples = std::clamp(desiredMsaa, 1, static_cast<int>(maxSamples));

        m_scale = std::clamp(scaleFactor, 1, 4);
        if (!ensureFramebuffers(640u * static_cast<uint32_t>(m_scale), 448u * static_cast<uint32_t>(m_scale)))
        {
            if (m_msaaSamples > 4)
            {
                m_msaaSamples = 4;
                if (!ensureFramebuffers(640u * static_cast<uint32_t>(m_scale), 448u * static_cast<uint32_t>(m_scale)))
                {
                    shutdown();
                    return false;
                }
            }
            else
            {
                shutdown();
                return false;
            }
        }

        // Check max anisotropy supported by GPU (RTX 4060 supports 16x).
        GLfloat maxAniso = 1.0f;
        glGetFloatv(kGlMaxTextureMaxAnisotropyExt, &maxAniso);
        if (glGetError() == GL_NO_ERROR && maxAniso >= 2.0f)
            m_maxAnisotropy = std::min(maxAniso, 16.0f);

        m_initialized = true;
        scanRemasterTextures();
        std::cerr << "[GT3-GPU] OpenGL 3.3 HD renderer initialized (" << m_fboW << "x" << m_fboH
                  << ", scale=" << m_scale << "x, MSAA=" << m_msaaSamples
                  << "x, AF=" << m_maxAnisotropy << "x, hd_pack=" << m_hdTexPaths.size() << ")\n";
        return true;
    }

    void shutdown()
    {
        if (!m_initialized && m_program == 0u && m_vao == 0u)
            return;
        for (auto &kv : m_texCache)
        {
            if (kv.second.texId != 0u)
                glDeleteTextures(1, &kv.second.texId);
        }
        m_texCache.clear();
        destroyFramebuffers();
        if (m_vbo != 0u && m_glDeleteBuffers)
            m_glDeleteBuffers(1, &m_vbo);
        if (m_vao != 0u && m_glDeleteVertexArrays)
            m_glDeleteVertexArrays(1, &m_vao);
        if (m_program != 0u && m_glDeleteProgram)
            m_glDeleteProgram(m_program);
        m_vbo = 0u;
        m_vao = 0u;
        m_program = 0u;
        m_initialized = false;
    }

    bool isReady() const noexcept { return m_initialized; }
    uint32_t resolvedTextureId() const noexcept { return m_resolveColorTex; }
    uint32_t width() const noexcept { return m_fboW; }
    uint32_t height() const noexcept { return m_fboH; }

    bool renderFrame(const GpuSceneFrame &frame,
                     int desiredScale,
                     GLuint backdropTexId = 0u,
                     float backdropU1 = 1.0f,
                     float backdropV1 = 1.0f)
    {
        if (!m_initialized || (!frame.hasScene3D && !frame.isMenuScene) || frame.vertices.empty() || frame.calls.empty())
            return false;

        const int clampedScale = std::clamp(desiredScale, 1, 4);
        const uint32_t targetW = 640u * static_cast<uint32_t>(clampedScale);
        const uint32_t targetH = 448u * static_cast<uint32_t>(clampedScale);
        if (clampedScale != m_scale || targetW != m_fboW || targetH != m_fboH)
        {
            m_scale = clampedScale;
            if (!ensureFramebuffers(targetW, targetH))
                return false;
        }

        // Save OpenGL state modified during our pass so raylib is unaffected.
        GLint prevFbo = 0, prevProg = 0, prevVao = 0, prevActiveTex = 0, prevTex2D = 0;
        GLint prevViewport[4] = {};
        GLint prevScissorBox[4] = {};
        const GLboolean prevScissor = glIsEnabled(GL_SCISSOR_TEST);
        const GLboolean prevDepth = glIsEnabled(GL_DEPTH_TEST);
        const GLboolean prevBlend = glIsEnabled(GL_BLEND);
        const GLboolean prevCull = glIsEnabled(GL_CULL_FACE);
        const GLboolean prevDepthClamp = glIsEnabled(kGlDepthClamp);
        glEnable(kGlDepthClamp);
        glGetIntegerv(kGlDrawFramebufferBinding, &prevFbo);
        glGetIntegerv(kGlCurrentProgram, &prevProg);
        glGetIntegerv(kGlVertexArrayBinding, &prevVao);
        glGetIntegerv(kGlActiveTexture, &prevActiveTex);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex2D);
        glGetIntegerv(GL_VIEWPORT, prevViewport);
        glGetIntegerv(GL_SCISSOR_BOX, prevScissorBox);

        // 1. Drain any newly created/updated textures from the bridge queue so
        //    no texture upload is ever lost when a frame is overwritten.
        m_glActiveTexture(kGlTexture0);
        std::vector<GpuTexSnapshot> pendingUploads;
        GpuFrameBridge::instance().drainTextureUploads(pendingUploads);
        ++m_frameTick;
        for (const auto &snap : pendingUploads)
        {
            getOrUploadTexture(snap);
        }
        m_frameGlTex.resize(frame.textures.size());
        m_frameGlTexCachePtr.resize(frame.textures.size());
        for (size_t i = 0; i < frame.textures.size(); ++i)
        {
            const auto &snap = frame.textures[i];
            CachedGlTex *entryPtr = nullptr;
            m_frameGlTex[i] = getOrUploadTexture(snap, &entryPtr);
            m_frameGlTexCachePtr[i] = entryPtr;
        }

        // 2. Upload vertex buffer (plus optional 6 backdrop vertices for GPU HD Menu frames).
        const bool drawBackdrop = (frame.isMenuScene && backdropTexId != 0u);
        const size_t totalVerts = frame.vertices.size() + (drawBackdrop ? 6u : 0u);
        m_glBindVertexArray(m_vao);
        m_glBindBuffer(kGlArrayBuffer, m_vbo);
        if (totalVerts > m_vboCapacity)
        {
            m_vboCapacity = totalVerts + 16384u;
        }
        // VBO orphaning: allocate fresh backing store so GPU never stalls waiting on previous frame
        m_glBufferData(kGlArrayBuffer, m_vboCapacity * sizeof(GpuVertex), nullptr, kGlStreamDraw);
        m_glBufferSubData(kGlArrayBuffer, 0, frame.vertices.size() * sizeof(GpuVertex), frame.vertices.data());
        if (drawBackdrop)
        {
            const float bw = static_cast<float>(std::max<uint32_t>(1u, frame.sceneWidth));
            const float bh = static_cast<float>(std::max<uint32_t>(1u, frame.sceneHeight));
            auto mkBg = [](float x, float y, float u, float v) -> GpuVertex
            {
                GpuVertex gv{};
                gv.x = x; gv.y = y; gv.z = 0.0f;
                gv.s = u; gv.t = v; gv.q = 1.0f;
                gv.r = 0x80u; gv.g = 0x80u; gv.b = 0x80u; gv.a = 0x80u; gv.fog = 0xFFu;
                return gv;
            };
            const GpuVertex bgVerts[6] = {
                mkBg(0.0f, 0.0f, 0.0f, 0.0f),
                mkBg(bw, 0.0f, backdropU1, 0.0f),
                mkBg(bw, bh, backdropU1, backdropV1),
                mkBg(0.0f, 0.0f, 0.0f, 0.0f),
                mkBg(bw, bh, backdropU1, backdropV1),
                mkBg(0.0f, bh, 0.0f, backdropV1),
            };
            m_glBufferSubData(kGlArrayBuffer,
                              static_cast<std::ptrdiff_t>(frame.vertices.size() * sizeof(GpuVertex)),
                              static_cast<std::ptrdiff_t>(sizeof(bgVerts)),
                              bgVerts);
        }

        // 3. Bind MSAA 4x FBO and clear color + reverse-Z depth (0.0).
        m_glBindFramebuffer(kGlFramebuffer, m_msaaFbo);
        glViewport(0, 0, static_cast<GLsizei>(m_fboW), static_cast<GLsizei>(m_fboH));
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_CULL_FACE);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_TRUE);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClearDepth(0.0);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        m_glUseProgram(m_program);
        m_glActiveTexture(kGlTexture0);
        m_glUniform1i(m_uTex, 0);

        const float sceneW = static_cast<float>(std::max<uint32_t>(1u, frame.sceneWidth));
        const float sceneH = static_cast<float>(std::max<uint32_t>(1u, frame.sceneHeight));
        const float hudH = static_cast<float>(std::max<uint32_t>(1u, frame.hudHeight));

        if (drawBackdrop)
        {
            glDisable(GL_DEPTH_TEST);
            glDepthMask(GL_FALSE);
            glDisable(GL_BLEND);
            glBindTexture(GL_TEXTURE_2D, backdropTexId);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            m_glUniform2f(m_uInvTargetSize, 1.0f / sceneW, 1.0f / sceneH);
            m_glUniform1i(m_uTme, 1);
            m_glUniform1i(m_uTfx, 1); // DECAL
            m_glUniform1i(m_uTcc, 0);
            m_glUniform1i(m_uFst, 0);
            m_glUniform1i(m_uFge, 0);
            m_glUniform1i(m_uAte, 0);
            m_glUniform1i(m_uClampU, 1);
            m_glUniform1i(m_uClampV, 1);
            glDrawArrays(GL_TRIANGLES, static_cast<GLint>(frame.vertices.size()), 6);
            glDepthMask(GL_TRUE);
        }

        glEnable(GL_SCISSOR_TEST);
        glEnable(GL_DEPTH_TEST);

        bool resolved3D = false;
        GLuint boundTex = 0u;

        auto drawCall = [&](const GpuDrawCall &dc, float targetCoordH)
        {
            if (dc.vertexCount == 0u)
                return;
            if (!dc.fbwrite && !dc.zwrite)
                return;

            m_glUniform2f(m_uInvTargetSize, 1.0f / sceneW, 1.0f / targetCoordH);

            // Scissor scaled to HD FBO
            const float sxScale = static_cast<float>(m_fboW) / sceneW;
            const float syScale = static_cast<float>(m_fboH) / targetCoordH;
            const int scX0 = std::clamp(static_cast<int>(dc.scax0 * sxScale), 0, static_cast<int>(m_fboW));
            const int scX1 = std::clamp(static_cast<int>((dc.scax1 + 1) * sxScale), scX0, static_cast<int>(m_fboW));
            const int scY0 = std::clamp(static_cast<int>(dc.scay0 * syScale), 0, static_cast<int>(m_fboH));
            const int scY1 = std::clamp(static_cast<int>((dc.scay1 + 1) * syScale), scY0, static_cast<int>(m_fboH));
            // OpenGL scissor Y is bottom-up
            glScissor(scX0, static_cast<int>(m_fboH) - scY1, scX1 - scX0, scY1 - scY0);

            // Handle PS2 TEST.AFAIL semantics:
            // afail=0 (KEEP): discard both FB & Z on alpha-test fail
            // afail=1 (FB_ONLY) / afail=3 (RGB_ONLY): still write color on fail, skip Z
            // afail=2 (ZB_ONLY): skip color on fail, still write Z
            bool effFbWrite = (dc.fbwrite != 0u);
            bool effZWrite = (dc.zwrite != 0u);
            int effAte = static_cast<int>(dc.ate);
            if (dc.ate != 0u)
            {
                if (dc.atst == 0u) // NEVER
                {
                    if (dc.afail == 0u)
                        return;
                    if (dc.afail == 1u || dc.afail == 3u)
                    {
                        effAte = 0;
                        effZWrite = false;
                    }
                    else if (dc.afail == 2u)
                    {
                        effAte = 0;
                        effFbWrite = false;
                    }
                }
                else if (dc.atst >= 2u && (dc.afail == 1u || dc.afail == 3u))
                {
                    // Color is written regardless of alpha-test result
                    effAte = 0;
                }
            }
            if (!effFbWrite && !effZWrite)
                return;

            const bool rW = effFbWrite && ((dc.fbwrite & 1u) != 0u);
            const bool gW = effFbWrite && ((dc.fbwrite & 2u) != 0u);
            const bool bW = effFbWrite && ((dc.fbwrite & 4u) != 0u);
            const bool aW = effFbWrite && ((dc.fbwrite & 8u) != 0u);
            glColorMask(rW ? GL_TRUE : GL_FALSE,
                        gW ? GL_TRUE : GL_FALSE,
                        bW ? GL_TRUE : GL_FALSE,
                        aW ? GL_TRUE : GL_FALSE);
            glDepthMask(effZWrite ? GL_TRUE : GL_FALSE);

            switch (dc.ztst)
            {
            case 0u: glDepthFunc(GL_NEVER); break;
            case 1u: glDepthFunc(GL_ALWAYS); break;
            case 2u: glDepthFunc(GL_GEQUAL); break;
            case 3u: glDepthFunc(GL_GREATER); break;
            default: glDepthFunc(GL_ALWAYS); break;
            }

            // PS2 Alpha Blending: Cout = (A - B) * C + D
            if (dc.abe)
            {
                glEnable(GL_BLEND);
                const float fixAlpha = std::clamp(static_cast<float>(dc.afix) / 128.0f, 0.0f, 1.0f);
                m_glBlendColor(fixAlpha, fixAlpha, fixAlpha, fixAlpha);
                const GLenum srcFactor = (dc.csel == 2u) ? kGlConstantAlpha
                                                         : (dc.csel == 1u ? GL_DST_ALPHA : GL_SRC_ALPHA);
                const GLenum invSrcFactor = (dc.csel == 2u) ? kGlOneMinusConstantAlpha
                                                            : (dc.csel == 1u ? GL_ONE_MINUS_DST_ALPHA : GL_ONE_MINUS_SRC_ALPHA);
                if (dc.asel == 0u && dc.bsel == 1u && dc.dsel == 1u)
                {
                    // (Cs - Cd) * C + Cd = Cs * C + Cd * (1 - C)
                    m_glBlendEquation(kGlFuncAdd);
                    m_glBlendFuncSeparate(srcFactor, invSrcFactor, GL_ONE, GL_ZERO);
                }
                else if (dc.asel == 0u && dc.bsel == 2u && dc.dsel == 1u)
                {
                    // Cs * C + Cd
                    m_glBlendEquation(kGlFuncAdd);
                    m_glBlendFuncSeparate(srcFactor, GL_ONE, GL_ONE, GL_ZERO);
                }
                else if (dc.asel == 1u && dc.bsel == 0u && dc.dsel == 0u)
                {
                    // (Cd - Cs) * C + Cs = Cs * (1 - C) + Cd * C
                    m_glBlendEquation(kGlFuncAdd);
                    m_glBlendFuncSeparate(invSrcFactor, srcFactor, GL_ONE, GL_ZERO);
                }
                else if (dc.asel == 2u && dc.bsel == 0u && dc.dsel == 1u)
                {
                    // Cd - Cs * C
                    m_glBlendEquation(kGlFuncReverseSubtract);
                    m_glBlendFuncSeparate(srcFactor, GL_ONE, GL_ONE, GL_ZERO);
                }
                else if (dc.asel == 0u && dc.bsel == 2u && dc.dsel == 2u)
                {
                    // Cs * C
                    m_glBlendEquation(kGlFuncAdd);
                    m_glBlendFuncSeparate(srcFactor, GL_ZERO, GL_ONE, GL_ZERO);
                }
                else if (dc.asel == 2u && dc.bsel == 1u && dc.dsel == 1u)
                {
                    // (0 - Cd) * C + Cd = Cd * (1 - C) (PS2 shadows / darkening)
                    m_glBlendEquation(kGlFuncAdd);
                    m_glBlendFuncSeparate(GL_ZERO, invSrcFactor, GL_ONE, GL_ZERO);
                }
                else if (dc.asel == 1u && dc.bsel == 2u && dc.dsel == 0u)
                {
                    // Cd * C + Cs
                    m_glBlendEquation(kGlFuncAdd);
                    m_glBlendFuncSeparate(GL_ONE, srcFactor, GL_ONE, GL_ZERO);
                }
                else if (dc.asel == 1u && dc.bsel == 2u && dc.dsel == 2u)
                {
                    // Cd * C
                    m_glBlendEquation(kGlFuncAdd);
                    m_glBlendFuncSeparate(GL_ZERO, srcFactor, GL_ONE, GL_ZERO);
                }
                else if (dc.asel == 2u && dc.bsel == 1u && dc.dsel == 0u)
                {
                    // Cs - Cd * C
                    m_glBlendEquation(kGlFuncSubtract);
                    m_glBlendFuncSeparate(GL_ONE, srcFactor, GL_ONE, GL_ZERO);
                }
                else
                {
                    // Fallback standard blend
                    m_glBlendEquation(kGlFuncAdd);
                    m_glBlendFuncSeparate(srcFactor, invSrcFactor, GL_ONE, GL_ZERO);
                }
            }
            else
            {
                glDisable(GL_BLEND);
            }

            const bool useTex = (dc.tme != 0u && dc.texSlot >= 0 &&
                                 static_cast<size_t>(dc.texSlot) < m_frameGlTex.size() &&
                                 m_frameGlTex[static_cast<size_t>(dc.texSlot)] != 0u);
            if (useTex)
            {
                const size_t slotIdx = static_cast<size_t>(dc.texSlot);
                const GLuint tid = m_frameGlTex[slotIdx];
                if (tid != boundTex)
                {
                    glBindTexture(GL_TEXTURE_2D, tid);
                    boundTex = tid;
                }
                const bool forceSmoothMenuTex = (frame.isMenuScene || dc.isHudLayer != 0u);
                const GLint minFilter = (dc.linear || forceSmoothMenuTex)
                                            ? ((!frame.isMenuScene && dc.isHudLayer == 0u && m_glGenerateMipmap != nullptr)
                                                   ? kGlLinearMipmapLinear
                                                   : GL_LINEAR)
                                            : GL_NEAREST;
                const GLint magFilter = (dc.linear || forceSmoothMenuTex) ? GL_LINEAR : GL_NEAREST;
                const GLint wrapS = (dc.clampU == 1u) ? kGlClampToEdge : GL_REPEAT;
                const GLint wrapT = (dc.clampV == 1u) ? kGlClampToEdge : GL_REPEAT;
                CachedGlTex *entry = (slotIdx < m_frameGlTexCachePtr.size()) ? m_frameGlTexCachePtr[slotIdx] : nullptr;
                if (!entry || entry->minFilter != minFilter)
                {
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, minFilter);
                    if (entry) entry->minFilter = minFilter;
                }
                if (!entry || entry->magFilter != magFilter)
                {
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, magFilter);
                    if (entry) entry->magFilter = magFilter;
                }
                if (!entry || entry->wrapS != wrapS)
                {
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrapS);
                    if (entry) entry->wrapS = wrapS;
                }
                if (!entry || entry->wrapT != wrapT)
                {
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrapT);
                    if (entry) entry->wrapT = wrapT;
                }
            }

            m_glUniform1i(m_uSharpMenu, (frame.isMenuScene || dc.isHudLayer != 0u) ? 1 : 0);
            m_glUniform1i(m_uTme, useTex ? 1 : 0);
            m_glUniform1i(m_uTfx, static_cast<int>(dc.tfx));
            m_glUniform1i(m_uTcc, static_cast<int>(dc.tcc));
            m_glUniform1i(m_uFst, static_cast<int>(dc.fst));
            m_glUniform1i(m_uFge, static_cast<int>(dc.fge));
            m_glUniform1i(m_uAte, effAte);
            m_glUniform1i(m_uAtst, static_cast<int>(dc.atst));
            m_glUniform1i(m_uAref, static_cast<int>(dc.aref));
            m_glUniform1i(m_uClampU, static_cast<int>(dc.clampU));
            m_glUniform1i(m_uClampV, static_cast<int>(dc.clampV));
            m_glUniform2f(m_uTexSize,
                          static_cast<float>(std::max<uint16_t>(1u, dc.texW)),
                          static_cast<float>(std::max<uint16_t>(1u, dc.texH)));
            m_glUniform4f(m_uClampMinMax,
                          static_cast<float>(dc.minu),
                          static_cast<float>(dc.maxu),
                          static_cast<float>(dc.minv),
                          static_cast<float>(dc.maxv));
            m_glUniform3f(m_uFogColor,
                          static_cast<float>(dc.fogR) / 255.0f,
                          static_cast<float>(dc.fogG) / 255.0f,
                          static_cast<float>(dc.fogB) / 255.0f);

            glDrawArrays(GL_TRIANGLES, static_cast<GLint>(dc.firstVertex), static_cast<GLsizei>(dc.vertexCount));
        };

        // Pass A: 3D Scene (isHudLayer == 0)
        static bool s_dumped = false;
        const bool doDump = (!s_dumped && frame.calls.size() >= 150u && std::getenv("GT3_GPU_DUMP_FRAME") != nullptr);
        if (doDump)
        {
            s_dumped = true;
            std::fprintf(stderr, "[GT3-GPU-DUMP] frame calls=%zu verts=%zu tex=%zu scene=%ux%u hudH=%u\n",
                         frame.calls.size(), frame.vertices.size(), frame.textures.size(),
                         frame.sceneWidth, frame.sceneHeight, frame.hudHeight);
            for (size_t ci = 0; ci < frame.calls.size() && ci < 80u; ++ci)
            {
                const auto &dc = frame.calls[ci];
                float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f, minZ = 1e9f, maxZ = -1e9f;
                uint8_t r0 = 0, g0 = 0, b0 = 0, a0 = 0;
                if (dc.vertexCount > 0 && dc.firstVertex < frame.vertices.size())
                {
                    const auto &v0 = frame.vertices[dc.firstVertex];
                    r0 = v0.r; g0 = v0.g; b0 = v0.b; a0 = v0.a;
                    for (uint32_t vi = 0; vi < dc.vertexCount && (dc.firstVertex + vi) < frame.vertices.size(); ++vi)
                    {
                        const auto &v = frame.vertices[dc.firstVertex + vi];
                        if (v.x < minX) minX = v.x;
                        if (v.x > maxX) maxX = v.x;
                        if (v.y < minY) minY = v.y;
                        if (v.y > maxY) maxY = v.y;
                        if (v.z < minZ) minZ = v.z;
                        if (v.z > maxZ) maxZ = v.z;
                    }
                }
                const GLuint tid = (dc.texSlot >= 0 && static_cast<size_t>(dc.texSlot) < m_frameGlTex.size())
                                       ? m_frameGlTex[static_cast<size_t>(dc.texSlot)]
                                       : 0u;
                std::fprintf(stderr,
                             "  [%02zu] hud=%u v=%u tme=%u tfx=%u tcc=%u fst=%u abe=%u(%u,%u,%u,%u,f=%u) "
                             "ztst=%u zw=%u fbw=%u ate=%u/%u/%u/%u sc=(%d,%d-%d,%d) "
                             "xy=(%.0f..%.0f,%.0f..%.0f) z=(%.4f..%.4f) rgba=(%u,%u,%u,%u) tid=%u %ux%u\n",
                             ci, dc.isHudLayer, dc.vertexCount, dc.tme, dc.tfx, dc.tcc, dc.fst,
                             dc.abe, dc.asel, dc.bsel, dc.csel, dc.dsel, dc.afix,
                             dc.ztst, dc.zwrite, dc.fbwrite, dc.ate, dc.atst, dc.aref, dc.afail,
                             dc.scax0, dc.scay0, dc.scax1, dc.scay1,
                             minX, maxX, minY, maxY, minZ, maxZ,
                             r0, g0, b0, a0, tid, dc.texW, dc.texH);
            }
        }
        for (const auto &dc : frame.calls)
        {
            if (dc.isHudLayer == 0u)
                drawCall(dc, sceneH);
        }

        // Pass B: Render 2D HUD directly inside the MSAA 8x FBO prior to resolve so gauges,
        // needles, minimap, and lap text get full hardware 8x anti-aliasing!
        if (frame.hasHud)
        {
            glEnable(GL_SCISSOR_TEST);
            glDisable(GL_DEPTH_TEST);
            glDepthMask(GL_FALSE);
            for (const auto &dc : frame.calls)
            {
                if (dc.isHudLayer != 0u)
                    drawCall(dc, hudH);
            }
        }

        // Resolve MSAA (3D + HUD) -> single-sampled HD texture (sampled with GL_LINEAR + FXAA;
        // skipping per-frame glGenerateMipmap avoids a heavy multi-pass GPU stall every frame).
        m_glBindFramebuffer(kGlReadFramebuffer, m_msaaFbo);
        m_glBindFramebuffer(kGlDrawFramebuffer, m_resolveFbo);
        glDisable(GL_SCISSOR_TEST);
        m_glBlitFramebuffer(0, 0, static_cast<GLint>(m_fboW), static_cast<GLint>(m_fboH),
                            0, 0, static_cast<GLint>(m_fboW), static_cast<GLint>(m_fboH),
                            GL_COLOR_BUFFER_BIT, GL_LINEAR);
        resolved3D = true;

        // Prune GPU texture cache if it grows too large
        if (m_texCache.size() > 4096u)
        {
            bool evictedAny = false;
            for (auto it = m_texCache.begin(); it != m_texCache.end();)
            {
                if (m_frameTick - it->second.lastUsedTick > 240u)
                {
                    glDeleteTextures(1, &it->second.texId);
                    it = m_texCache.erase(it);
                    evictedAny = true;
                }
                else
                {
                    ++it;
                }
            }
            if (evictedAny)
                GpuFrameBridge::instance().bumpTexCacheEpoch();
        }

        // Restore OpenGL state for raylib (including standard glClearDepth(1.0) so Raylib 3D FBOs pass depth test!)
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_TRUE);
        glClearDepth(1.0);
        glDepthFunc(GL_LESS);
        m_glBlendEquation(kGlFuncAdd);
        m_glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        if (prevBlend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
        if (prevDepth) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
        if (prevScissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
        if (prevCull) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
        if (prevDepthClamp) glEnable(kGlDepthClamp); else glDisable(kGlDepthClamp);
        glScissor(prevScissorBox[0], prevScissorBox[1], prevScissorBox[2], prevScissorBox[3]);
        glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
        m_glActiveTexture(static_cast<GLenum>(prevActiveTex));
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prevTex2D));
        m_glBindVertexArray(static_cast<GLuint>(prevVao));
        m_glBindBuffer(kGlArrayBuffer, 0);
        m_glUseProgram(static_cast<GLuint>(prevProg));
        m_glBindFramebuffer(kGlFramebuffer, static_cast<GLuint>(prevFbo));

        return resolved3D;
    }

private:
    static constexpr GLenum kGlArrayBuffer = 0x8892;
    static constexpr GLenum kGlStreamDraw = 0x88E0;
    static constexpr GLenum kGlFragmentShader = 0x8B30;
    static constexpr GLenum kGlVertexShader = 0x8B31;
    static constexpr GLenum kGlCompileStatus = 0x8B81;
    static constexpr GLenum kGlLinkStatus = 0x8B82;
    static constexpr GLenum kGlTexture0 = 0x84C0;
    static constexpr GLenum kGlClampToEdge = 0x812F;
    static constexpr GLenum kGlFramebuffer = 0x8D40;
    static constexpr GLenum kGlReadFramebuffer = 0x8CA8;
    static constexpr GLenum kGlDrawFramebuffer = 0x8CA9;
    static constexpr GLenum kGlRenderbuffer = 0x8D41;
    static constexpr GLenum kGlColorAttachment0 = 0x8CE0;
    static constexpr GLenum kGlDepthAttachment = 0x8D00;
    static constexpr GLenum kGlDepthComponent24 = 0x81A6;
    static constexpr GLenum kGlFramebufferComplete = 0x8CD5;
    static constexpr GLenum kGlDrawFramebufferBinding = 0x8CA6;
    static constexpr GLenum kGlCurrentProgram = 0x8B8D;
    static constexpr GLenum kGlVertexArrayBinding = 0x85B5;
    static constexpr GLenum kGlActiveTexture = 0x84E0;
    static constexpr GLenum kGlFuncAdd = 0x8006;
    static constexpr GLenum kGlFuncSubtract = 0x800A;
    static constexpr GLenum kGlFuncReverseSubtract = 0x800B;
    static constexpr GLenum kGlConstantAlpha = 0x8003;
    static constexpr GLenum kGlOneMinusConstantAlpha = 0x8004;
    static constexpr GLenum kGlTextureMaxAnisotropyExt = 0x84FE;
    static constexpr GLenum kGlMaxTextureMaxAnisotropyExt = 0x84FF;
    static constexpr GLenum kGlDepthClamp = 0x864F;
    static constexpr GLenum kGlMaxSamples = 0x8D57;
    static constexpr GLint kGlLinearMipmapLinear = 0x2703;

    using PFNGLGENVERTEXARRAYS = void(APIENTRY *)(GLsizei, GLuint *);
    using PFNGLBINDVERTEXARRAY = void(APIENTRY *)(GLuint);
    using PFNGLDELETEVERTEXARRAYS = void(APIENTRY *)(GLsizei, const GLuint *);
    using PFNGLGENBUFFERS = void(APIENTRY *)(GLsizei, GLuint *);
    using PFNGLBINDBUFFER = void(APIENTRY *)(GLenum, GLuint);
    using PFNGLDELETEBUFFERS = void(APIENTRY *)(GLsizei, const GLuint *);
    using PFNGLBUFFERDATA = void(APIENTRY *)(GLenum, std::ptrdiff_t, const void *, GLenum);
    using PFNGLBUFFERSUBDATA = void(APIENTRY *)(GLenum, std::ptrdiff_t, std::ptrdiff_t, const void *);
    using PFNGLENABLEVERTEXATTRIBARRAY = void(APIENTRY *)(GLuint);
    using PFNGLVERTEXATTRIBPOINTER = void(APIENTRY *)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *);
    using PFNGLCREATESHADER = GLuint(APIENTRY *)(GLenum);
    using PFNGLSHADERSOURCE = void(APIENTRY *)(GLuint, GLsizei, const char *const *, const GLint *);
    using PFNGLCOMPILESHADER = void(APIENTRY *)(GLuint);
    using PFNGLGETSHADERIV = void(APIENTRY *)(GLuint, GLenum, GLint *);
    using PFNGLGETSHADERINFOLOG = void(APIENTRY *)(GLuint, GLsizei, GLsizei *, char *);
    using PFNGLDELETESHADER = void(APIENTRY *)(GLuint);
    using PFNGLCREATEPROGRAM = GLuint(APIENTRY *)();
    using PFNGLATTACHSHADER = void(APIENTRY *)(GLuint, GLuint);
    using PFNGLLINKPROGRAM = void(APIENTRY *)(GLuint);
    using PFNGLGETPROGRAMIV = void(APIENTRY *)(GLuint, GLenum, GLint *);
    using PFNGLGETPROGRAMINFOLOG = void(APIENTRY *)(GLuint, GLsizei, GLsizei *, char *);
    using PFNGLUSEPROGRAM = void(APIENTRY *)(GLuint);
    using PFNGLDELETEPROGRAM = void(APIENTRY *)(GLuint);
    using PFNGLGETUNIFORMLOCATION = GLint(APIENTRY *)(GLuint, const char *);
    using PFNGLUNIFORM1I = void(APIENTRY *)(GLint, GLint);
    using PFNGLUNIFORM2F = void(APIENTRY *)(GLint, GLfloat, GLfloat);
    using PFNGLUNIFORM3F = void(APIENTRY *)(GLint, GLfloat, GLfloat, GLfloat);
    using PFNGLUNIFORM4F = void(APIENTRY *)(GLint, GLfloat, GLfloat, GLfloat, GLfloat);
    using PFNGLACTIVETEXTURE = void(APIENTRY *)(GLenum);
    using PFNGLGENFRAMEBUFFERS = void(APIENTRY *)(GLsizei, GLuint *);
    using PFNGLBINDFRAMEBUFFER = void(APIENTRY *)(GLenum, GLuint);
    using PFNGLDELETEFRAMEBUFFERS = void(APIENTRY *)(GLsizei, const GLuint *);
    using PFNGLFRAMEBUFFERTEXTURE2D = void(APIENTRY *)(GLenum, GLenum, GLenum, GLuint, GLint);
    using PFNGLCHECKFRAMEBUFFERSTATUS = GLenum(APIENTRY *)(GLenum);
    using PFNGLBLITFRAMEBUFFER = void(APIENTRY *)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
    using PFNGLGENRENDERBUFFERS = void(APIENTRY *)(GLsizei, GLuint *);
    using PFNGLBINDRENDERBUFFER = void(APIENTRY *)(GLenum, GLuint);
    using PFNGLDELETERENDERBUFFERS = void(APIENTRY *)(GLsizei, const GLuint *);
    using PFNGLRENDERBUFFERSTORAGEMULTISAMPLE = void(APIENTRY *)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
    using PFNGLFRAMEBUFFERRENDERBUFFER = void(APIENTRY *)(GLenum, GLenum, GLenum, GLuint);
    using PFNGLBLENDEQUATION = void(APIENTRY *)(GLenum);
    using PFNGLBLENDFUNCSEPARATE = void(APIENTRY *)(GLenum, GLenum, GLenum, GLenum);
    using PFNGLBLENDCOLOR = void(APIENTRY *)(GLfloat, GLfloat, GLfloat, GLfloat);
    using PFNGLGENERATEMIPMAP = void(APIENTRY *)(GLenum);

    PFNGLGENVERTEXARRAYS m_glGenVertexArrays = nullptr;
    PFNGLBINDVERTEXARRAY m_glBindVertexArray = nullptr;
    PFNGLDELETEVERTEXARRAYS m_glDeleteVertexArrays = nullptr;
    PFNGLGENBUFFERS m_glGenBuffers = nullptr;
    PFNGLBINDBUFFER m_glBindBuffer = nullptr;
    PFNGLDELETEBUFFERS m_glDeleteBuffers = nullptr;
    PFNGLBUFFERDATA m_glBufferData = nullptr;
    PFNGLBUFFERSUBDATA m_glBufferSubData = nullptr;
    PFNGLENABLEVERTEXATTRIBARRAY m_glEnableVertexAttribArray = nullptr;
    PFNGLVERTEXATTRIBPOINTER m_glVertexAttribPointer = nullptr;
    PFNGLCREATESHADER m_glCreateShader = nullptr;
    PFNGLSHADERSOURCE m_glShaderSource = nullptr;
    PFNGLCOMPILESHADER m_glCompileShader = nullptr;
    PFNGLGETSHADERIV m_glGetShaderiv = nullptr;
    PFNGLGETSHADERINFOLOG m_glGetShaderInfoLog = nullptr;
    PFNGLDELETESHADER m_glDeleteShader = nullptr;
    PFNGLCREATEPROGRAM m_glCreateProgram = nullptr;
    PFNGLATTACHSHADER m_glAttachShader = nullptr;
    PFNGLLINKPROGRAM m_glLinkProgram = nullptr;
    PFNGLGETPROGRAMIV m_glGetProgramiv = nullptr;
    PFNGLGETPROGRAMINFOLOG m_glGetProgramInfoLog = nullptr;
    PFNGLUSEPROGRAM m_glUseProgram = nullptr;
    PFNGLDELETEPROGRAM m_glDeleteProgram = nullptr;
    PFNGLGETUNIFORMLOCATION m_glGetUniformLocation = nullptr;
    PFNGLUNIFORM1I m_glUniform1i = nullptr;
    PFNGLUNIFORM2F m_glUniform2f = nullptr;
    PFNGLUNIFORM3F m_glUniform3f = nullptr;
    PFNGLUNIFORM4F m_glUniform4f = nullptr;
    PFNGLACTIVETEXTURE m_glActiveTexture = nullptr;
    PFNGLGENFRAMEBUFFERS m_glGenFramebuffers = nullptr;
    PFNGLBINDFRAMEBUFFER m_glBindFramebuffer = nullptr;
    PFNGLDELETEFRAMEBUFFERS m_glDeleteFramebuffers = nullptr;
    PFNGLFRAMEBUFFERTEXTURE2D m_glFramebufferTexture2D = nullptr;
    PFNGLCHECKFRAMEBUFFERSTATUS m_glCheckFramebufferStatus = nullptr;
    PFNGLBLITFRAMEBUFFER m_glBlitFramebuffer = nullptr;
    PFNGLGENRENDERBUFFERS m_glGenRenderbuffers = nullptr;
    PFNGLBINDRENDERBUFFER m_glBindRenderbuffer = nullptr;
    PFNGLDELETERENDERBUFFERS m_glDeleteRenderbuffers = nullptr;
    PFNGLRENDERBUFFERSTORAGEMULTISAMPLE m_glRenderbufferStorageMultisample = nullptr;
    PFNGLFRAMEBUFFERRENDERBUFFER m_glFramebufferRenderbuffer = nullptr;
    PFNGLBLENDEQUATION m_glBlendEquation = nullptr;
    PFNGLBLENDFUNCSEPARATE m_glBlendFuncSeparate = nullptr;
    PFNGLBLENDCOLOR m_glBlendColor = nullptr;
    PFNGLGENERATEMIPMAP m_glGenerateMipmap = nullptr;

    struct CachedGlTex
    {
        GLuint texId = 0u;
        uint16_t width = 0u;
        uint16_t height = 0u;
        uint64_t lastUsedTick = 0u;
        GLint minFilter = 0;
        GLint magFilter = 0;
        GLint wrapS = 0;
        GLint wrapT = 0;
    };

    bool m_initialized = false;
    int m_scale = 3;
    int m_msaaSamples = 4;
    float m_maxAnisotropy = 1.0f;
    uint32_t m_fboW = 0u;
    uint32_t m_fboH = 0u;
    GLuint m_vao = 0u;
    GLuint m_vbo = 0u;
    size_t m_vboCapacity = 0u;
    GLuint m_program = 0u;
    GLuint m_msaaFbo = 0u;
    GLuint m_msaaColorRbo = 0u;
    GLuint m_msaaDepthRbo = 0u;
    GLuint m_resolveFbo = 0u;
    GLuint m_resolveColorTex = 0u;

    GLint m_uInvTargetSize = -1;
    GLint m_uTex = -1;
    GLint m_uTme = -1;
    GLint m_uTfx = -1;
    GLint m_uTcc = -1;
    GLint m_uFst = -1;
    GLint m_uFge = -1;
    GLint m_uAte = -1;
    GLint m_uAtst = -1;
    GLint m_uAref = -1;
    GLint m_uClampU = -1;
    GLint m_uClampV = -1;
    GLint m_uTexSize = -1;
    GLint m_uClampMinMax = -1;
    GLint m_uFogColor = -1;
    GLint m_uSharpMenu = -1;

    uint64_t m_frameTick = 0u;
    std::unordered_map<uint64_t, CachedGlTex> m_texCache;
    std::vector<GLuint> m_frameGlTex;
    std::vector<CachedGlTex *> m_frameGlTexCachePtr;
    HdImageLoaderFn m_hdImageLoader = nullptr;
    HdImageDumperFn m_hdImageDumper = nullptr;
    std::unordered_map<uint64_t, std::string> m_hdTexPaths;
    std::unordered_set<uint64_t> m_dumpedHashes;
    bool m_dumpTextures = false;
    std::string m_dumpDir;

    static uint64_t hashTextureContent(uint16_t w, uint16_t h, const uint32_t *pixels, size_t count)
    {
        uint64_t hash = 14695981039346656037ull;
        auto mix = [&](uint64_t v)
        {
            hash ^= v;
            hash *= 1099511628211ull;
        };
        mix(w);
        mix(h);
        const size_t step = (count > 2048u) ? (count / 2048u) : 1u;
        for (size_t i = 0u; i < count; i += step)
        {
            mix(pixels[i]);
        }
        return hash;
    }

    void scanRemasterTextures()
    {
        m_hdTexPaths.clear();
        std::error_code ec;
        std::filesystem::path baseDir;
        if (const char *envDir = std::getenv("GT3_REMASTER_DIR"); envDir && envDir[0] != '\0')
        {
            baseDir = std::filesystem::path(envDir);
        }
        else if (std::filesystem::exists("remaster", ec))
        {
            baseDir = std::filesystem::path("remaster");
        }
        else if (std::filesystem::exists("../../remaster", ec))
        {
            baseDir = std::filesystem::path("../../remaster");
        }
        else
        {
            baseDir = std::filesystem::path("remaster");
        }
        const std::filesystem::path texDir = baseDir / "textures";
        if (std::filesystem::exists(texDir, ec) && std::filesystem::is_directory(texDir, ec))
        {
            for (const auto &entry : std::filesystem::directory_iterator(texDir, ec))
            {
                if (!entry.is_regular_file(ec))
                    continue;
                const std::string ext = entry.path().extension().string();
                if (ext != ".png" && ext != ".PNG")
                    continue;
                const std::string stem = entry.path().stem().string();
                if (stem.size() < 16u)
                    continue;
                char *endPtr = nullptr;
                const uint64_t h = std::strtoull(stem.substr(0, 16).c_str(), &endPtr, 16);
                if (endPtr && (endPtr - stem.c_str()) == 16 && h != 0u)
                {
                    m_hdTexPaths[h] = entry.path().string();
                }
            }
        }
        const char *dumpEnv = std::getenv("GT3_DUMP_TEXTURES");
        m_dumpTextures = (dumpEnv != nullptr && dumpEnv[0] != '\0' && std::strcmp(dumpEnv, "0") != 0);
        if (m_dumpTextures)
        {
            const std::filesystem::path dumpPath = baseDir / "dump";
            std::filesystem::create_directories(dumpPath, ec);
            m_dumpDir = dumpPath.string();
        }
    }

    template <typename T>
    static bool loadProc(T &fn, const char *name)
    {
        fn = reinterpret_cast<T>(wglGetProcAddress(name));
        return fn != nullptr;
    }

    bool loadGlFunctions()
    {
        return loadProc(m_glGenVertexArrays, "glGenVertexArrays") &&
               loadProc(m_glBindVertexArray, "glBindVertexArray") &&
               loadProc(m_glDeleteVertexArrays, "glDeleteVertexArrays") &&
               loadProc(m_glGenBuffers, "glGenBuffers") &&
               loadProc(m_glBindBuffer, "glBindBuffer") &&
               loadProc(m_glDeleteBuffers, "glDeleteBuffers") &&
               loadProc(m_glBufferData, "glBufferData") &&
               loadProc(m_glBufferSubData, "glBufferSubData") &&
               loadProc(m_glEnableVertexAttribArray, "glEnableVertexAttribArray") &&
               loadProc(m_glVertexAttribPointer, "glVertexAttribPointer") &&
               loadProc(m_glCreateShader, "glCreateShader") &&
               loadProc(m_glShaderSource, "glShaderSource") &&
               loadProc(m_glCompileShader, "glCompileShader") &&
               loadProc(m_glGetShaderiv, "glGetShaderiv") &&
               loadProc(m_glGetShaderInfoLog, "glGetShaderInfoLog") &&
               loadProc(m_glDeleteShader, "glDeleteShader") &&
               loadProc(m_glCreateProgram, "glCreateProgram") &&
               loadProc(m_glAttachShader, "glAttachShader") &&
               loadProc(m_glLinkProgram, "glLinkProgram") &&
               loadProc(m_glGetProgramiv, "glGetProgramiv") &&
               loadProc(m_glGetProgramInfoLog, "glGetProgramInfoLog") &&
               loadProc(m_glUseProgram, "glUseProgram") &&
               loadProc(m_glDeleteProgram, "glDeleteProgram") &&
               loadProc(m_glGetUniformLocation, "glGetUniformLocation") &&
               loadProc(m_glUniform1i, "glUniform1i") &&
               loadProc(m_glUniform2f, "glUniform2f") &&
               loadProc(m_glUniform3f, "glUniform3f") &&
               loadProc(m_glUniform4f, "glUniform4f") &&
               loadProc(m_glActiveTexture, "glActiveTexture") &&
               loadProc(m_glGenFramebuffers, "glGenFramebuffers") &&
               loadProc(m_glBindFramebuffer, "glBindFramebuffer") &&
               loadProc(m_glDeleteFramebuffers, "glDeleteFramebuffers") &&
               loadProc(m_glFramebufferTexture2D, "glFramebufferTexture2D") &&
               loadProc(m_glCheckFramebufferStatus, "glCheckFramebufferStatus") &&
               loadProc(m_glBlitFramebuffer, "glBlitFramebuffer") &&
               loadProc(m_glGenRenderbuffers, "glGenRenderbuffers") &&
               loadProc(m_glBindRenderbuffer, "glBindRenderbuffer") &&
               loadProc(m_glDeleteRenderbuffers, "glDeleteRenderbuffers") &&
               loadProc(m_glRenderbufferStorageMultisample, "glRenderbufferStorageMultisample") &&
               loadProc(m_glFramebufferRenderbuffer, "glFramebufferRenderbuffer") &&
               loadProc(m_glBlendEquation, "glBlendEquation") &&
               loadProc(m_glBlendFuncSeparate, "glBlendFuncSeparate") &&
               loadProc(m_glBlendColor, "glBlendColor") &&
               loadProc(m_glGenerateMipmap, "glGenerateMipmap");
    }

    bool compileShaders()
    {
        static const char *kVertSrc = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aSTQ;
layout(location = 2) in vec4 aColor;
layout(location = 3) in float aFog;

uniform vec2 uInvTargetSize;

out vec3 vSTQ;
out vec4 vColor;
out float vFog;

void main()
{
    float ndcX = aPos.x * uInvTargetSize.x * 2.0 - 1.0;
    float ndcY = 1.0 - aPos.y * uInvTargetSize.y * 2.0;
    float ndcZ = aPos.z * 2.0 - 1.0;
    gl_Position = vec4(ndcX, ndcY, ndcZ, 1.0);
    vSTQ = aSTQ;
    vColor = aColor;
    vFog = aFog;
}
)GLSL";

        static const char *kFragSrc = R"GLSL(
#version 330 core
in vec3 vSTQ;
in vec4 vColor;
in float vFog;

uniform sampler2D uTex;
uniform int uTme;
uniform int uTfx;
uniform int uTcc;
uniform int uFst;
uniform int uFge;
uniform int uAte;
uniform int uAtst;
uniform int uAref;
uniform int uClampU;
uniform int uClampV;
uniform vec2 uTexSize;
uniform vec4 uClampMinMax; // (minu, maxu, minv, maxv)
uniform vec3 uFogColor;
uniform int uSharpMenu;

out vec4 fragColor;

float applyRegionClamp(float coord, float texDim, int mode, float cmin, float cmax)
{
    if (mode == 2)
    {
        // REGION_CLAMP with half-texel inset preserves true bilinear filtering without atlas bleeding
        float lo = cmin + 0.5;
        float hi = max(lo, cmax + 0.5);
        return clamp(coord * texDim, lo, hi) / texDim;
    }
    if (mode == 3)
    {
        // REGION_REPEAT: ((iu & minu) | maxu) while preserving sub-texel fractional offset for smooth bilinear filtering!
        float scaled = coord * texDim - 0.5;
        int iu0 = int(floor(scaled));
        float f = fract(scaled);
        int r0 = (iu0 & int(cmin)) | int(cmax);
        int r1 = ((iu0 + 1) & int(cmin)) | int(cmax);
        // Only interpolate across contiguous atlas texels; clamp at wrap seam to prevent bleeding
        float seamSafeF = (r1 == r0 + 1) ? f : 0.0;
        return (float(r0) + 0.5 + seamSafeF) / texDim;
    }
    return coord;
}

void main()
{
    vec4 outC = vColor;
    if (uTme != 0)
    {
        vec2 uv = (uFst != 0)
            ? (vSTQ.xy / uTexSize)
            : (vSTQ.xy / max(abs(vSTQ.z), 1e-6));
        if (uClampU >= 2)
            uv.x = applyRegionClamp(uv.x, uTexSize.x, uClampU, uClampMinMax.x, uClampMinMax.y);
        if (uClampV >= 2)
            uv.y = applyRegionClamp(uv.y, uTexSize.y, uClampV, uClampMinMax.z, uClampMinMax.w);

        if (uSharpMenu != 0 && uTexSize.x >= 8.0 && uTexSize.y >= 8.0)
        {
            // Inigo Quilez smoothstep sub-texel curve: eliminates blocky pixels while keeping
            // menu fonts, track icons, and HUD numbers 2x crisper than plain GL_LINEAR!
            vec2 p = uv * uTexSize - 0.5;
            vec2 ip = floor(p);
            vec2 fp = fract(p);
            fp = mix(fp, fp * fp * (3.0 - 2.0 * fp), 0.52);
            uv = (ip + fp + 0.5) / uTexSize;
        }

        vec4 texC = texture(uTex, uv);
        if (uTfx == 0)
        {
            // MODULATE (PS2 2x scale: 0x80 == 1.0)
            outC.rgb = clamp(texC.rgb * vColor.rgb * (255.0 / 128.0), 0.0, 1.0);
            outC.a = (uTcc != 0) ? clamp(texC.a * vColor.a * (255.0 / 128.0), 0.0, 1.0) : vColor.a;
        }
        else if (uTfx == 1)
        {
            // DECAL
            outC.rgb = texC.rgb;
            outC.a = (uTcc != 0) ? texC.a : vColor.a;
        }
        else
        {
            // HIGHLIGHT / HIGHLIGHT2
            outC.rgb = clamp(texC.rgb * vColor.rgb * (255.0 / 128.0) + vec3(vColor.a), 0.0, 1.0);
            outC.a = (uTcc != 0) ? texC.a : vColor.a;
        }
    }

    if (uAte != 0 && uAtst != 1)
    {
        int ia = int(outC.a * 255.0 + 0.5);
        bool pass = true;
        if (uAtst == 0) pass = false;
        else if (uAtst == 2) pass = (ia < uAref);
        else if (uAtst == 3) pass = (ia <= uAref);
        else if (uAtst == 4) pass = (ia == uAref);
        else if (uAtst == 5) pass = (ia >= uAref);
        else if (uAtst == 6) pass = (ia > uAref);
        else if (uAtst == 7) pass = (ia != uAref);
        if (!pass)
            discard;
    }

    if (uFge != 0)
    {
        outC.rgb = mix(uFogColor, outC.rgb, vFog);
    }

    // Scale PS2 alpha (0x80 = 1.0) for OpenGL SRC_ALPHA blending
    float blendAlpha = clamp(outC.a * (255.0 / 128.0), 0.0, 1.0);
    fragColor = vec4(outC.rgb, blendAlpha);
}
)GLSL";

        auto compile = [&](GLenum type, const char *src) -> GLuint
        {
            GLuint s = m_glCreateShader(type);
            m_glShaderSource(s, 1, &src, nullptr);
            m_glCompileShader(s);
            GLint ok = 0;
            m_glGetShaderiv(s, kGlCompileStatus, &ok);
            if (!ok)
            {
                char log[1024] = {};
                m_glGetShaderInfoLog(s, sizeof(log) - 1, nullptr, log);
                std::cerr << "[GT3-GPU] Shader compile error: " << log << "\n";
                m_glDeleteShader(s);
                return 0u;
            }
            return s;
        };

        GLuint vs = compile(kGlVertexShader, kVertSrc);
        if (!vs)
            return false;
        GLuint fs = compile(kGlFragmentShader, kFragSrc);
        if (!fs)
        {
            m_glDeleteShader(vs);
            return false;
        }
        m_program = m_glCreateProgram();
        m_glAttachShader(m_program, vs);
        m_glAttachShader(m_program, fs);
        m_glLinkProgram(m_program);
        m_glDeleteShader(vs);
        m_glDeleteShader(fs);

        GLint linked = 0;
        m_glGetProgramiv(m_program, kGlLinkStatus, &linked);
        if (!linked)
        {
            char log[1024] = {};
            m_glGetProgramInfoLog(m_program, sizeof(log) - 1, nullptr, log);
            std::cerr << "[GT3-GPU] Program link error: " << log << "\n";
            m_glDeleteProgram(m_program);
            m_program = 0u;
            return false;
        }

        m_uInvTargetSize = m_glGetUniformLocation(m_program, "uInvTargetSize");
        m_uTex = m_glGetUniformLocation(m_program, "uTex");
        m_uTme = m_glGetUniformLocation(m_program, "uTme");
        m_uTfx = m_glGetUniformLocation(m_program, "uTfx");
        m_uTcc = m_glGetUniformLocation(m_program, "uTcc");
        m_uFst = m_glGetUniformLocation(m_program, "uFst");
        m_uFge = m_glGetUniformLocation(m_program, "uFge");
        m_uAte = m_glGetUniformLocation(m_program, "uAte");
        m_uAtst = m_glGetUniformLocation(m_program, "uAtst");
        m_uAref = m_glGetUniformLocation(m_program, "uAref");
        m_uClampU = m_glGetUniformLocation(m_program, "uClampU");
        m_uClampV = m_glGetUniformLocation(m_program, "uClampV");
        m_uTexSize = m_glGetUniformLocation(m_program, "uTexSize");
        m_uClampMinMax = m_glGetUniformLocation(m_program, "uClampMinMax");
        m_uFogColor = m_glGetUniformLocation(m_program, "uFogColor");
        m_uSharpMenu = m_glGetUniformLocation(m_program, "uSharpMenu");
        return true;
    }

    void destroyFramebuffers()
    {
        if (m_resolveColorTex != 0u)
            glDeleteTextures(1, &m_resolveColorTex);
        if (m_resolveFbo != 0u && m_glDeleteFramebuffers)
            m_glDeleteFramebuffers(1, &m_resolveFbo);
        if (m_msaaColorRbo != 0u && m_glDeleteRenderbuffers)
            m_glDeleteRenderbuffers(1, &m_msaaColorRbo);
        if (m_msaaDepthRbo != 0u && m_glDeleteRenderbuffers)
            m_glDeleteRenderbuffers(1, &m_msaaDepthRbo);
        if (m_msaaFbo != 0u && m_glDeleteFramebuffers)
            m_glDeleteFramebuffers(1, &m_msaaFbo);
        m_resolveColorTex = 0u;
        m_resolveFbo = 0u;
        m_msaaColorRbo = 0u;
        m_msaaDepthRbo = 0u;
        m_msaaFbo = 0u;
        m_fboW = 0u;
        m_fboH = 0u;
    }

    bool ensureFramebuffers(uint32_t w, uint32_t h)
    {
        destroyFramebuffers();
        m_fboW = w;
        m_fboH = h;

        // MSAA 4x FBO for 3D scene
        m_glGenFramebuffers(1, &m_msaaFbo);
        m_glBindFramebuffer(kGlFramebuffer, m_msaaFbo);

        m_glGenRenderbuffers(1, &m_msaaColorRbo);
        m_glBindRenderbuffer(kGlRenderbuffer, m_msaaColorRbo);
        m_glRenderbufferStorageMultisample(kGlRenderbuffer, m_msaaSamples, GL_RGBA8,
                                           static_cast<GLsizei>(w), static_cast<GLsizei>(h));
        m_glFramebufferRenderbuffer(kGlFramebuffer, kGlColorAttachment0, kGlRenderbuffer, m_msaaColorRbo);

        m_glGenRenderbuffers(1, &m_msaaDepthRbo);
        m_glBindRenderbuffer(kGlRenderbuffer, m_msaaDepthRbo);
        m_glRenderbufferStorageMultisample(kGlRenderbuffer, m_msaaSamples, kGlDepthComponent24,
                                           static_cast<GLsizei>(w), static_cast<GLsizei>(h));
        m_glFramebufferRenderbuffer(kGlFramebuffer, kGlDepthAttachment, kGlRenderbuffer, m_msaaDepthRbo);

        if (m_glCheckFramebufferStatus(kGlFramebuffer) != kGlFramebufferComplete)
        {
            m_glBindFramebuffer(kGlFramebuffer, 0);
            destroyFramebuffers();
            return false;
        }

        // Single-sampled resolve FBO (also receives crisp 2D HUD)
        m_glGenFramebuffers(1, &m_resolveFbo);
        m_glBindFramebuffer(kGlFramebuffer, m_resolveFbo);
        glGenTextures(1, &m_resolveColorTex);
        glBindTexture(GL_TEXTURE_2D, m_resolveColorTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(w), static_cast<GLsizei>(h),
                     0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, kGlClampToEdge);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, kGlClampToEdge);
        m_glFramebufferTexture2D(kGlFramebuffer, kGlColorAttachment0, GL_TEXTURE_2D, m_resolveColorTex, 0);

        const bool ok = (m_glCheckFramebufferStatus(kGlFramebuffer) == kGlFramebufferComplete);
        m_glBindFramebuffer(kGlFramebuffer, 0);
        if (!ok)
            destroyFramebuffers();
        return ok;
    }

    GLuint getOrUploadTexture(const GpuTexSnapshot &snap, CachedGlTex **outEntry = nullptr)
    {
        if (snap.key == 0u || snap.width == 0u || snap.height == 0u)
            return 0u;
        const bool hasPixels = snap.pixels.size() >= static_cast<size_t>(snap.width) * snap.height;
        auto it = m_texCache.find(snap.key);
        if (it != m_texCache.end() && it->second.width == snap.width && it->second.height == snap.height)
        {
            it->second.lastUsedTick = m_frameTick;
            if (outEntry)
                *outEntry = &it->second;
            return it->second.texId;
        }
        if (!hasPixels)
            return 0u;

        GLuint tid = 0u;
        if (it != m_texCache.end())
        {
            tid = it->second.texId;
        }
        else
        {
            glGenTextures(1, &tid);
        }
        glBindTexture(GL_TEXTURE_2D, tid);

        bool uploadedHd = false;
        const size_t pixelCount = static_cast<size_t>(snap.width) * static_cast<size_t>(snap.height);
        if ((!m_hdTexPaths.empty() && m_hdImageLoader != nullptr) || (m_dumpTextures && m_hdImageDumper != nullptr))
        {
            const uint64_t contentHash = hashTextureContent(snap.width, snap.height, snap.pixels.data(), pixelCount);
            if (m_hdImageLoader != nullptr)
            {
                const auto hdIt = m_hdTexPaths.find(contentHash);
                if (hdIt != m_hdTexPaths.end())
                {
                    std::vector<uint8_t> hdRgba;
                    int hdW = 0, hdH = 0;
                    if (m_hdImageLoader(hdIt->second.c_str(), hdRgba, hdW, hdH) && hdW > 0 && hdH > 0)
                    {
                        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8,
                                     static_cast<GLsizei>(hdW), static_cast<GLsizei>(hdH),
                                     0, GL_RGBA, GL_UNSIGNED_BYTE, hdRgba.data());
                        uploadedHd = true;
                    }
                }
            }
            if (!uploadedHd && m_dumpTextures && m_hdImageDumper != nullptr && snap.width >= 16u && snap.height >= 16u)
            {
                if (m_dumpedHashes.insert(contentHash).second)
                {
                    char fname[128]{};
                    std::snprintf(fname, sizeof(fname), "%016llx_%ux%u.png",
                                  static_cast<unsigned long long>(contentHash),
                                  static_cast<unsigned>(snap.width),
                                  static_cast<unsigned>(snap.height));
                    const std::string fullPath = m_dumpDir + "/" + fname;
                    m_hdImageDumper(fullPath.c_str(),
                                    reinterpret_cast<const uint8_t *>(snap.pixels.data()),
                                    static_cast<int>(snap.width),
                                    static_cast<int>(snap.height));
                }
            }
        }

        if (!uploadedHd)
        {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8,
                         static_cast<GLsizei>(snap.width), static_cast<GLsizei>(snap.height),
                         0, GL_RGBA, GL_UNSIGNED_BYTE, snap.pixels.data());
        }
        GLint initMinFilter = GL_LINEAR;
        if (m_glGenerateMipmap != nullptr)
        {
            m_glGenerateMipmap(GL_TEXTURE_2D);
            initMinFilter = kGlLinearMipmapLinear;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, initMinFilter);
        }
        else
        {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, initMinFilter);
        }
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        if (m_maxAnisotropy > 1.0f)
        {
            glTexParameterf(GL_TEXTURE_2D, kGlTextureMaxAnisotropyExt, m_maxAnisotropy);
        }

        auto &stored = m_texCache[snap.key];
        stored = CachedGlTex{tid, snap.width, snap.height, m_frameTick, initMinFilter, GL_LINEAR, 0, 0};
        if (outEntry)
            *outEntry = &stored;
        return tid;
    }
};

} // namespace gs_gpu

#endif // _WIN32
