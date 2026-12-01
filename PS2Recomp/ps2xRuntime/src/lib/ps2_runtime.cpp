#include "ps2_runtime.h"
#include "ps2_log.h"
#include "ps2_stubs.h"
#include "ps2_syscalls.h"
#include "game_overrides.h"
#include "ps2_runtime_macros.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/gs/gs_gl_renderer.h"
#include "runtime/ee_scheduler.h"
#include "ThreadNaming.h"
#include "Kernel/Stubs/Audio.h"
#include "Kernel/Stubs/GS.h"
#include "Kernel/Stubs/MPEG.h"
#include "Kernel/Stubs/Pad.h"
#include "Kernel/Syscalls/RPC.h"
#include "ps2_host_backend.h"
#include "ps2_online_overlay.h"
#include "ps2_iop_host.h"
#include "ps2x/iop/iop_subsystem.h"

#include <iostream>
#include <stdexcept>
#include <fstream>
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <chrono>
#include <atomic>
#include <thread>
#include <cmath>
#include <unordered_map>
#include <sstream>
#include <cstdlib>

// The analyzer emitted these as secondary entries after a return, so the dense
// generated table has no slot for them. Keep narrow aliases in the runtime
// until the analyzer can split post-return entry points itself.
void sub_00190D80_0x190d80(uint8_t* rdram, R5900Context* ctx, PS2Runtime *runtime);
void sub_001A73D8_0x1a73d8(uint8_t* rdram, R5900Context* ctx, PS2Runtime *runtime);
void sub_0021FD10_0x21fd10(uint8_t* rdram, R5900Context* ctx, PS2Runtime *runtime);

namespace ps2_stubs
{
    void resetSifState();
}

bool ps2MemoryHasPendingCompletions(const PS2Memory &memory) noexcept;

#define ELF_MAGIC 0x464C457F // "\x7FELF" in little endian
#define ET_EXEC 2            // Executable file
#define EM_MIPS 8            // MIPS architecture
#define PT_LOAD 1            // Loadable segment

static constexpr int FB_WIDTH = 640;
static constexpr int FB_HEIGHT = 512;
static constexpr int DEFAULT_DISPLAY_HEIGHT = 448;
static constexpr uint32_t DEFAULT_FB_SIZE = FB_WIDTH * FB_HEIGHT * 4;
static constexpr uint32_t DEFAULT_FB_ADDR = (PS2_RAM_SIZE - DEFAULT_FB_SIZE - 0x10000u);
#if defined(PLATFORM_VITA)
static constexpr int HOST_WINDOW_WIDTH = 960;
static constexpr int HOST_WINDOW_HEIGHT = 544;
#else
static constexpr int HOST_WINDOW_WIDTH = FB_WIDTH;
static constexpr int HOST_WINDOW_HEIGHT = DEFAULT_DISPLAY_HEIGHT;
#endif
struct ElfHeader
{
    uint32_t magic;
    uint8_t elf_class;
    uint8_t endianness;
    uint8_t version;
    uint8_t os_abi;
    uint8_t abi_version;
    uint8_t padding[7];
    uint16_t type;
    uint16_t machine;
    uint32_t version2;
    uint32_t entry;
    uint32_t phoff;
    uint32_t shoff;
    uint32_t flags;
    uint16_t ehsize;
    uint16_t phentsize;
    uint16_t phnum;
    uint16_t shentsize;
    uint16_t shnum;
    uint16_t shstrndx;
};

struct ProgramHeader
{
    uint32_t type;
    uint32_t offset;
    uint32_t vaddr;
    uint32_t paddr;
    uint32_t filesz;
    uint32_t memsz;
    uint32_t flags;
    uint32_t align;
};


namespace
{
    constexpr uint32_t kGuestHeapDefaultBase = 0x00100000u;
    constexpr uint32_t kGuestHeapDefaultAlignment = 16u;
    constexpr uint32_t kGuestHeapSafetyPad = 0x1000u;
    constexpr uint32_t kGuestHeapHardLimit = 0x01F00000u;

    constexpr uint32_t COP0_CAUSE_EXCCODE_MASK = 0x0000007Cu;
    constexpr uint32_t COP0_CAUSE_BD = 0x80000000u;
    constexpr uint32_t COP0_STATUS_EXL = 0x00000002u;
    constexpr uint32_t COP0_STATUS_BEV = 0x00400000u;
    constexpr uint32_t EXCEPTION_VECTOR_GENERAL = 0x80000080u;
    constexpr uint32_t EXCEPTION_VECTOR_TLB_REFILL = 0x80000000u;
    constexpr uint32_t EXCEPTION_VECTOR_BOOT = 0xBFC00200u;

    struct DispatchHistory
    {
        std::array<uint32_t, 64> pcs{};
        uint32_t next = 0u;
        bool wrapped = false;
    };

    thread_local DispatchHistory g_dispatchHistory;

    bool computeFileCrc32(const std::string &path, uint32_t &crcOut)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file.is_open())
        {
            return false;
        }

        static const std::array<uint32_t, 256> table = []
        {
            std::array<uint32_t, 256> values{};
            for (uint32_t i = 0; i < values.size(); ++i)
            {
                uint32_t value = i;
                for (uint32_t bit = 0; bit < 8; ++bit)
                {
                    value = (value & 1u) ? (0xEDB88320u ^ (value >> 1u)) : (value >> 1u);
                }
                values[i] = value;
            }
            return values;
        }();

        uint32_t crc = 0xFFFFFFFFu;
        std::array<uint8_t, 16 * 1024> buffer{};
        while (file.good())
        {
            file.read(reinterpret_cast<char *>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
            const std::streamsize count = file.gcount();
            for (std::streamsize i = 0; i < count; ++i)
            {
                crc = table[(crc ^ buffer[static_cast<size_t>(i)]) & 0xFFu] ^ (crc >> 8u);
            }
        }
        if (file.bad())
        {
            return false;
        }
        crcOut = ~crc;
        return true;
    }

    void pushDispatchPc(uint32_t pc)
    {
        DispatchHistory &h = g_dispatchHistory;
        static_assert((sizeof(h.pcs) / sizeof(h.pcs[0])) == 64u, "DispatchHistory size must be power-of-two");
        h.pcs[h.next] = pc;
        h.next = (h.next + 1u) & 63u;
        if (h.next == 0u)
        {
            h.wrapped = true;
        }
    }

    std::string formatDispatchHistory()
    {
        const DispatchHistory &h = g_dispatchHistory;
        const uint32_t count = h.wrapped ? static_cast<uint32_t>(h.pcs.size()) : h.next;
        if (count == 0u)
        {
            return "(empty)";
        }

        std::ostringstream oss;
        bool first = true;
        for (uint32_t i = 0u; i < count; ++i)
        {
            const uint32_t idx = (h.next + h.pcs.size() - count + i) % static_cast<uint32_t>(h.pcs.size());
            if (!first)
            {
                oss << " -> ";
            }
            first = false;
            oss << "0x" << std::hex << h.pcs[idx];
        }
        return oss.str();
    }

    uint32_t selectExceptionVector(const R5900Context *ctx, bool tlbRefill)
    {
        if (ctx->cop0_status & COP0_STATUS_BEV)
        {
            return EXCEPTION_VECTOR_BOOT;
        }
        return tlbRefill ? EXCEPTION_VECTOR_TLB_REFILL : EXCEPTION_VECTOR_GENERAL;
    }

    void seedVu0IdleSuccess(R5900Context *ctx)
    {
        if (!ctx)
        {
            return;
        }

        ctx->vu0_clip_flags = 0;
        ctx->vu0_clip_flags2 = 0;
        ctx->vu0_mac_flags = 0;
        ctx->vu0_status = 0;
        ctx->vu0_q = 1.0f;
        ctx->vu0_r = _mm_castsi128_ps(_mm_set1_epi32(0x3F800000));
        ctx->vu0_vpu_stat = 0;
        ctx->vu0_vpu_stat2 = 0;
    }

    void copyVu0ContextToState(const R5900Context *ctx, VU1State &state)
    {
        std::memset(&state, 0, sizeof(state));

        for (uint32_t i = 0; i < 32u; ++i)
        {
            _mm_storeu_ps(state.vf[i], ctx->vu0_vf[i]);
        }
        for (uint32_t i = 0; i < 16u; ++i)
        {
            state.vi[i] = static_cast<int16_t>(ctx->vi[i]);
        }

        _mm_storeu_ps(state.acc, ctx->vu0_acc);
        state.q = ctx->vu0_q;
        state.p = ctx->vu0_p;
        state.i = ctx->vu0_i;
        alignas(16) uint32_t rWords[4]{};
        _mm_storeu_si128(reinterpret_cast<__m128i *>(rWords), _mm_castps_si128(ctx->vu0_r));
        state.r = 0x3F800000u | (rWords[0] & 0x007FFFFFu);
        state.pc = ctx->vu0_pc;
        state.mac = ctx->vu0_mac_flags;
        state.clip = ctx->vu0_clip_flags;
        state.status = ctx->vu0_status;
        state.itop = ctx->vu0_itop;
        state.dBitEnabled = (ctx->vu0_fbrst & (1u << 2)) != 0u;
        state.tBitEnabled = (ctx->vu0_fbrst & (1u << 3)) != 0u;

        state.vf[0][0] = 0.0f;
        state.vf[0][1] = 0.0f;
        state.vf[0][2] = 0.0f;
        state.vf[0][3] = 1.0f;
        state.vi[0] = 0;
    }

    void copyVu0StateToContext(const VU1State &state, R5900Context *ctx)
    {
        for (uint32_t i = 0; i < 32u; ++i)
        {
            ctx->vu0_vf[i] = _mm_loadu_ps(state.vf[i]);
        }
        for (uint32_t i = 0; i < 16u; ++i)
        {
            ctx->vi[i] = static_cast<uint16_t>(state.vi[i]);
        }

        ctx->vu0_acc = _mm_loadu_ps(state.acc);
        ctx->vu0_q = state.q;
        ctx->vu0_p = state.p;
        ctx->vu0_i = state.i;
        ctx->vu0_r = _mm_castsi128_ps(_mm_set1_epi32(static_cast<int32_t>(state.r)));
        ctx->vu0_mac_flags = state.mac;
        ctx->vu0_clip_flags = state.clip;
        ctx->vu0_clip_flags2 = state.clip;
        ctx->vu0_status = static_cast<uint16_t>(state.status);
        ctx->vu0_itop = state.itop;
        ctx->vu0_pc = state.pc;
        ctx->vu0_tpc = state.pc;
        ctx->vu0_vpu_stat = (ctx->vu0_vpu_stat & 0xFF00u) | (state.stoppedByD ? (1u << 1) : 0u) | (state.stoppedByT ? (1u << 2) : 0u);
        ctx->vu0_vpu_stat2 = 0;

        ctx->vu0_vf[0] = _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f);
        ctx->vi[0] = 0;
    }

    void raiseCop0Exception(R5900Context *ctx, uint32_t exceptionCode, bool tlbRefill = false)
    {
        if (ctx->in_delay_slot)
        {
            ctx->cop0_epc = ctx->branch_pc;
            ctx->cop0_cause = (ctx->cop0_cause & ~COP0_CAUSE_EXCCODE_MASK) |
                              ((exceptionCode << 2) & COP0_CAUSE_EXCCODE_MASK) |
                              COP0_CAUSE_BD;
        }
        else
        {
            ctx->cop0_epc = ctx->pc;
            ctx->cop0_cause = (ctx->cop0_cause & ~(COP0_CAUSE_EXCCODE_MASK | COP0_CAUSE_BD)) |
                              ((exceptionCode << 2) & COP0_CAUSE_EXCCODE_MASK);
        }

        ctx->cop0_status |= COP0_STATUS_EXL;
        ctx->pc = selectExceptionVector(ctx, tlbRefill);
        ctx->in_delay_slot = false;
    }

    std::filesystem::path normalizeAbsolutePath(const std::filesystem::path &path)
    {
        if (path.empty())
        {
            return {};
        }

#if defined(PLATFORM_VITA)
        const std::string generic = path.generic_string();
        const std::size_t colon = generic.find(':');
        if (colon != std::string::npos && colon != 0u)
        {
            const std::size_t slash = generic.find_first_of("/\\");
            if (slash == std::string::npos || colon < slash)
            {
                return path.lexically_normal();
            }
        }
#endif

        std::error_code ec;
        const std::filesystem::path absolute = std::filesystem::absolute(path, ec);
        if (ec)
        {
            return path.lexically_normal();
        }
        return absolute.lexically_normal();
    }

    PS2Runtime::IoPaths &runtimeIoPaths()
    {
        static PS2Runtime::IoPaths paths = []()
        {
            PS2Runtime::IoPaths defaults;
            std::error_code ec;
            const std::filesystem::path cwd = std::filesystem::current_path(ec);
            defaults.elfDirectory = ec ? std::filesystem::path(".") : cwd.lexically_normal();
            defaults.hostRoot = defaults.elfDirectory;
            defaults.cdRoot = defaults.elfDirectory;
            defaults.mcRoot = defaults.elfDirectory / "mc0";
            return defaults;
        }();

        return paths;
    }

    std::string readGuestPrintableString(const uint8_t *rdram, uint32_t addr, size_t maxLen)
    {
        std::string out;
        if (!rdram || maxLen == 0)
        {
            return out;
        }

        out.reserve(std::min<size_t>(maxLen, 64));
        for (size_t i = 0; i < maxLen; ++i)
        {
            const char ch = static_cast<char>(rdram[(addr + static_cast<uint32_t>(i)) & PS2_RAM_MASK]);
            if (ch == '\0')
            {
                break;
            }
            if (ch >= 0x20 && ch < 0x7F)
            {
                out.push_back(ch);
            }
            else
            {
                out.push_back('.');
            }
        }
        return out;
    }
}

static void UploadFrame(Texture2D &tex, PS2Runtime *rt, uint32_t &outWidth, uint32_t &outHeight, bool *outUsedPreferred = nullptr)
{
    static uint64_t s_lastPresentationTick = std::numeric_limits<uint64_t>::max();
    static bool s_hasLatchedInitialFrame = false;
    static uint32_t s_lastDisplayFbp = std::numeric_limits<uint32_t>::max();
    static uint32_t s_lastSourceFbp = std::numeric_limits<uint32_t>::max();
    static bool s_lastPreferred = false;
    static uint32_t s_lastWidth = 0u;
    static uint32_t s_lastHeight = 0u;
    static uint64_t s_lastUploadedHash = 0u;
    static uint64_t s_lastCopiedPresentationSeq = 0u;
    static uint64_t s_lastSeenAsyncFlipCount = 0u;
    static uint32_t s_vsyncsSinceLastFlip = 100u;
    static uint32_t s_lastUploadedWidth = 0u;
    static uint32_t s_lastUploadedHeight = 0u;
    static bool s_hasUploadedFrame = false;
    static std::vector<uint8_t> s_scratch;
    static std::vector<uint8_t> s_uploadBuffer(DEFAULT_FB_SIZE, 0u);

    const uint64_t currentTick = rt->eeScheduler().currentVSyncTick();
    // A diagnostic stop can freeze the EE tick before the final host frame is
    // latched. Force one last presentation so the screenshot observes the GS
    // state that triggered the stop instead of the previous backbuffer.
    const bool forceSyncLatch = !s_hasLatchedInitialFrame || rt->isStopRequested();
    const bool tickAdvanced = currentTick != s_lastPresentationTick;
    if (tickAdvanced)
    {
        const uint64_t flipCount = rt->gs().asyncFlipCount();
        if (flipCount != s_lastSeenAsyncFlipCount)
        {
            s_lastSeenAsyncFlipCount = flipCount;
            s_vsyncsSinceLastFlip = 0u;
        }
        else if (s_vsyncsSinceLastFlip < 1000u)
        {
            ++s_vsyncsSinceLastFlip;
        }
    }

    // When async GS is active and double-buffered DISPFB flips are occurring,
    // the async worker latches each completed frame in exact FIFO order right
    // on the DISPFB flip boundary. Avoid interrupting mid-frame to prevent
    // black-screen flashes and half-drawn tearing; only fall back to VSync
    // polling for single-buffered / static screens (4+ VSyncs without a flip).
    const bool needsLatch = forceSyncLatch ||
                            (tickAdvanced && (!rt->gs().isAsyncMode() || s_vsyncsSinceLastFlip >= 4u));
    if (needsLatch)
    {
        rt->gs().latchHostPresentationFrame(forceSyncLatch);
        s_hasLatchedInitialFrame = true;
    }
    if (tickAdvanced)
    {
        s_lastPresentationTick = currentTick;
    }

    const uint64_t latestPresentationSeq = rt->gs().hostPresentationSeq();
    if (!forceSyncLatch && s_hasUploadedFrame && latestPresentationSeq == s_lastCopiedPresentationSeq)
    {
        outWidth = (s_lastWidth != 0u) ? s_lastWidth : FB_WIDTH;
        outHeight = (s_lastHeight != 0u) ? s_lastHeight : DEFAULT_DISPLAY_HEIGHT;
        if (outUsedPreferred)
            *outUsedPreferred = s_lastPreferred;
        return;
    }

    s_scratch.clear();
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t displayFbp = 0u;
    uint32_t sourceFbp = 0u;
    bool usedPreferredDisplaySource = false;
    if (!rt->gs().copyLatchedHostPresentationFrame(s_scratch,
                                                   width,
                                                   height,
                                                   &displayFbp,
                                                   &sourceFbp,
                                                   &usedPreferredDisplaySource))
    {
        if (s_hasUploadedFrame)
        {
            outWidth = (s_lastWidth != 0u) ? s_lastWidth : FB_WIDTH;
            outHeight = (s_lastHeight != 0u) ? s_lastHeight : DEFAULT_DISPLAY_HEIGHT;
            if (outUsedPreferred)
                *outUsedPreferred = s_lastPreferred;
            return;
        }
        Image blank = GenImageColor(FB_WIDTH, FB_HEIGHT, BLACK);
        UpdateTexture(tex, blank.data);
        UnloadImage(blank);
        outWidth = FB_WIDTH;
        outHeight = DEFAULT_DISPLAY_HEIGHT;
        s_lastWidth = outWidth;
        s_lastHeight = outHeight;
        if (outUsedPreferred)
            *outUsedPreferred = false;
        s_hasUploadedFrame = true;
        return;
    }
    s_lastCopiedPresentationSeq = latestPresentationSeq;

    PS2_IF_AGRESSIVE_LOGS({
        static uint32_t s_uploadDebugCount = 0u;
        if (s_uploadDebugCount < 128u ||
            displayFbp != s_lastDisplayFbp ||
            sourceFbp != s_lastSourceFbp ||
            usedPreferredDisplaySource != s_lastPreferred ||
            width != s_lastWidth ||
            height != s_lastHeight)
        {
            std::cout << "[frame:upload] idx=" << s_uploadDebugCount
                      << " tick=" << currentTick
                      << " displayFbp=" << displayFbp
                      << " sourceFbp=" << sourceFbp
                      << " size=" << width << "x" << height
                      << " preferred=" << static_cast<uint32_t>(usedPreferredDisplaySource ? 1u : 0u)
                      << std::endl;
        }
        ++s_uploadDebugCount;
    });
    s_lastDisplayFbp = displayFbp;
    s_lastSourceFbp = sourceFbp;
    s_lastPreferred = usedPreferredDisplaySource;
    s_lastWidth = width;
    s_lastHeight = height;

    uint64_t frameHash = 14695981039346656037ull;
    if (!s_scratch.empty())
    {
        for (size_t i = 0; i < s_scratch.size(); i += 64u)
        {
            frameHash ^= s_scratch[i];
            frameHash *= 1099511628211ull;
        }
    }
    if (std::getenv("GT3_GS_PERF_DIAG") != nullptr && !s_scratch.empty())
    {
        static uint64_t s_lastScratchHash = 0u;
        static uint32_t s_uploadDiagCount = 0u;
        if (frameHash != s_lastScratchHash && (++s_uploadDiagCount <= 32u || (s_uploadDiagCount % 30u) == 0u))
        {
            std::cerr << "[GT3-host-present] chg=" << s_uploadDiagCount
                      << " tick=" << currentTick
                      << " dispFbp=" << displayFbp
                      << " srcFbp=" << sourceFbp
                      << " pref=" << (usedPreferredDisplaySource ? 1u : 0u)
                      << " hash=0x" << std::hex << frameHash << std::dec << '\n';
        }
        s_lastScratchHash = frameHash;
    }

    if (std::getenv("GT3_FRAME_INTEGRITY_DIAG") != nullptr && !s_scratch.empty() && width > 0u && height >= 4u)
    {
        static auto s_intWinStart = std::chrono::steady_clock::now();
        static auto s_intLastFrame = std::chrono::steady_clock::now();
        static bool s_intHasPrev = false;
        static uint32_t s_intFrames = 0u;
        static uint32_t s_intUnique = 0u;
        static uint64_t s_intPrevHash = 0u;
        static uint32_t s_intBlackFlashes = 0u;
        static uint32_t s_intHalfBlack = 0u;
        static uint32_t s_intStutters100ms = 0u;
        static uint32_t s_intMaxGapMs = 0u;
        static uint32_t s_intPrevNonBlackPct = 0u;
        static uint32_t s_intPrevPrevNonBlackPct = 0u;

        const auto now = std::chrono::steady_clock::now();
        if (s_intHasPrev && frameHash != s_intPrevHash)
        {
            const uint32_t gapMs = static_cast<uint32_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(now - s_intLastFrame).count());
            if (gapMs > s_intMaxGapMs)
                s_intMaxGapMs = gapMs;
            if (gapMs >= 100u && s_intPrevNonBlackPct >= 10u)
                ++s_intStutters100ms;
            s_intLastFrame = now;
        }
        else if (!s_intHasPrev)
        {
            s_intLastFrame = now;
            s_intHasPrev = true;
        }

        ++s_intFrames;
        if (frameHash != s_intPrevHash)
        {
            ++s_intUnique;
            s_intPrevHash = frameHash;

            const uint32_t halfY = height / 2u;
            uint32_t topSampled = 0u, topLit = 0u;
            uint32_t botSampled = 0u, botLit = 0u;
            for (uint32_t y = 0u; y < height; y += 8u)
            {
                const uint8_t *row = s_scratch.data() + static_cast<size_t>(y) * width * 4u;
                const bool isTop = (y < halfY);
                for (uint32_t x = 0u; x < width; x += 8u)
                {
                    const uint8_t *px = row + static_cast<size_t>(x) * 4u;
                    const bool lit = (px[0] > 4u || px[1] > 4u || px[2] > 4u);
                    if (isTop)
                    {
                        ++topSampled;
                        if (lit) ++topLit;
                    }
                    else
                    {
                        ++botSampled;
                        if (lit) ++botLit;
                    }
                }
            }
            const uint32_t topPct = topSampled ? (topLit * 100u) / topSampled : 0u;
            const uint32_t botPct = botSampled ? (botLit * 100u) / botSampled : 0u;
            const uint32_t totalPct = (topSampled + botSampled)
                                          ? ((topLit + botLit) * 100u) / (topSampled + botSampled)
                                          : 0u;

            // Sudden single-frame black flash between two lit frames
            if (s_intPrevPrevNonBlackPct >= 20u && s_intPrevNonBlackPct <= 1u && totalPct >= 20u)
                ++s_intBlackFlashes;
            // Half-screen black corruption while the other half is strongly lit
            if ((topPct >= 30u && botPct <= 1u) || (botPct >= 30u && topPct <= 1u))
            {
                if (s_intPrevNonBlackPct >= 30u)
                    ++s_intHalfBlack;
            }
            s_intPrevPrevNonBlackPct = s_intPrevNonBlackPct;
            s_intPrevNonBlackPct = totalPct;
        }

        const auto winMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - s_intWinStart).count();
        if (winMs >= 5000)
        {
            std::cerr << "[GT3-INTEGRITY] win_ms=" << winMs
                      << " frames=" << s_intFrames
                      << " unique=" << s_intUnique
                      << " black_flashes=" << s_intBlackFlashes
                      << " half_black=" << s_intHalfBlack
                      << " stutters_100ms=" << s_intStutters100ms
                      << " max_gap_ms=" << s_intMaxGapMs
                      << " tick=" << currentTick
                      << " dispFbp=" << displayFbp
                      << '\n';
            s_intWinStart = now;
            s_intFrames = 0u;
            s_intUnique = 0u;
            s_intBlackFlashes = 0u;
            s_intHalfBlack = 0u;
            s_intStutters100ms = 0u;
            s_intMaxGapMs = 0u;
        }
    }

    if (s_hasUploadedFrame && !forceSyncLatch &&
        frameHash == s_lastUploadedHash &&
        width == s_lastUploadedWidth &&
        height == s_lastUploadedHeight)
    {
        outWidth = width;
        outHeight = height;
        if (outUsedPreferred)
            *outUsedPreferred = usedPreferredDisplaySource;
        return;
    }

    if (!s_scratch.empty() && width == FB_WIDTH && height == FB_HEIGHT)
    {
        UpdateTexture(tex, s_scratch.data());
    }
    else if (!s_scratch.empty() && width == FB_WIDTH && height > 0u && height < FB_HEIGHT &&
             s_scratch.size() >= static_cast<size_t>(width) * static_cast<size_t>(height) * 4u)
    {
        UpdateTextureRec(tex,
                         Rectangle{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height)},
                         s_scratch.data());
    }
    else
    {
        std::fill(s_uploadBuffer.begin(), s_uploadBuffer.end(), 0u);
        if (!s_scratch.empty() && width != 0u && height != 0u)
        {
            const uint32_t copyWidth = std::min<uint32_t>(width, FB_WIDTH);
            const uint32_t copyHeight = std::min<uint32_t>(height, FB_HEIGHT);
            const size_t srcRowBytes = static_cast<size_t>(width) * 4u;
            const size_t dstRowBytes = static_cast<size_t>(FB_WIDTH) * 4u;
            const size_t copyRowBytes = static_cast<size_t>(copyWidth) * 4u;
            for (uint32_t y = 0; y < copyHeight; ++y)
            {
                const size_t srcOffset = static_cast<size_t>(y) * srcRowBytes;
                const size_t dstOffset = static_cast<size_t>(y) * dstRowBytes;
                if (srcOffset + copyRowBytes > s_scratch.size() ||
                    dstOffset + copyRowBytes > s_uploadBuffer.size())
                {
                    break;
                }
                std::memcpy(s_uploadBuffer.data() + dstOffset, s_scratch.data() + srcOffset, copyRowBytes);
            }
        }
        UpdateTexture(tex, s_uploadBuffer.data());
    }
    s_lastUploadedHash = frameHash;
    s_lastUploadedWidth = width;
    s_lastUploadedHeight = height;
    outWidth = width;
    outHeight = height;
    if (outUsedPreferred)
        *outUsedPreferred = usedPreferredDisplaySource;
    s_hasUploadedFrame = true;
}

PS2Runtime::PS2Runtime()
{
    m_iopHost = std::make_unique<PS2IopHostAdapter>(*this);
    m_iopSubsystem = std::make_unique<ps2x::iop::IopSubsystem>(*m_iopHost);

    m_eeScheduler = std::make_unique<EeScheduler>(*this);

    // Assign rather than memset: R5900Context's constructor zeroes itself and
    // then applies the COP0 reset values, which a memset here would discard.
    m_cpuContext = R5900Context{};

    // R0 is always zero in MIPS
    m_cpuContext.r[0] = _mm_set1_epi32(0);
    m_cpuContext.vu0_vf[0] = _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f);
    m_cpuContext.vu0_q = 1.0f;
    m_cpuContext.vu0_r = _mm_castsi128_ps(_mm_set1_epi32(0x3F800000));

    // Stack pointer (SP) and global pointer (GP) will be set by the loaded ELF

    m_loadedModules.clear();
    m_guestHeapBlocks.clear();
    m_guestHeapBase = kGuestHeapDefaultBase;
    m_guestHeapEnd = kGuestHeapDefaultBase;
    m_guestHeapLimit = std::min(kGuestHeapHardLimit, PS2_RAM_SIZE);
    m_guestHeapSuggestedBase = kGuestHeapDefaultBase;
    m_guestHeapConfigured = false;
    m_asyncCallbackStackFloor.store(std::min(kGuestHeapHardLimit, PS2_RAM_SIZE), std::memory_order_release);
    m_asyncCallbackStackTop = PS2_RAM_SIZE;
}

void PS2Runtime::setDebugUiCallbacks(DebugUiCallback initCallback,
                                     DebugUiCallback drawCallback,
                                     DebugUiCallback shutdownCallback,
                                     void *userData)
{
    if (m_debugUiInitialized && m_debugUiShutdownCallback)
    {
        m_debugUiShutdownCallback(*this, m_debugUiUserData);
        m_debugUiInitialized = false;
    }

    m_debugUiInitCallback = initCallback;
    m_debugUiDrawCallback = drawCallback;
    m_debugUiShutdownCallback = shutdownCallback;
    m_debugUiUserData = userData;
}

PS2Runtime::~PS2Runtime()
{
    try
    {
        requestStop();
        ps2_syscalls::discardPendingIopRpc(this);
        m_iopSubsystem.reset();
        m_iopHost.reset();
#if defined(PLATFORM_VITA)
        m_audioBackend.stopAll();
        m_audioBackend.setAudioReady(false);
#else
        m_audioBackend.stopAll();
        m_audioBackend.setAudioReady(false);
        if (IsAudioDeviceReady())
        {
            CloseAudioDevice();
        }
#endif
        if (m_debugUiInitialized && m_debugUiShutdownCallback)
        {
            m_debugUiShutdownCallback(*this, m_debugUiUserData);
            m_debugUiInitialized = false;
        }

        if (IsWindowReady())
        {
            CloseWindow();
        }

        m_loadedModules.clear();
    }
    catch (const std::exception &e)
    {
        std::cerr << "[~PS2Runtime] cleanup exception: " << e.what() << std::endl;
    }
    catch (...)
    {
        std::cerr << "[~PS2Runtime] cleanup exception: unknown" << std::endl;
    }
}

ps2x::iop::ModuleLoadResult PS2Runtime::loadIopModule(std::string_view path, const void *arguments, uint32_t argumentSize)
{
    auto scope = m_iopHost->enterCall(nullptr, m_memory.getRDRAM());
    return m_iopSubsystem->loadModule(path, arguments, argumentSize);
}

ps2x::iop::ModuleLoadResult PS2Runtime::loadIopModuleBuffer(uint32_t guestAddress, const void *arguments, uint32_t argumentSize)
{
    auto scope = m_iopHost->enterCall(nullptr, m_memory.getRDRAM());
    return m_iopSubsystem->loadModuleBuffer(guestAddress, arguments, argumentSize);
}

bool PS2Runtime::stopIopModule(int32_t moduleId, int32_t *result)
{
    auto scope = m_iopHost->enterCall(nullptr, m_memory.getRDRAM());
    return m_iopSubsystem->stopModule(moduleId, result);
}

ps2x::iop::RpcAbi PS2Runtime::selectIopRpcAbi(const ps2x::iop::RpcAbiRequest &request) const
{
    return m_iopSubsystem->selectRpcAbi(request);
}

bool PS2Runtime::canBindIopRpc(uint32_t sid) const noexcept
{
    return m_iopSubsystem->canBindRpc(sid);
}

ps2x::iop::RpcResult PS2Runtime::handleIopRpc(uint8_t *rdram, R5900Context *ctx, ps2x::iop::RpcRequest request)
{
    auto scope = m_iopHost->enterCall(ctx, rdram);
    request.callToken = scope.token();
    constexpr uint32_t kSidSpup = 0x53505550u;
    constexpr uint32_t kSidPbgm = 0x5042474du;
    constexpr uint32_t kSidSpuv = 0x53505556u;
    constexpr uint32_t kSidLibsd = 0x80000701u;
    if (request.sid == kSidSpup || request.sid == kSidPbgm || request.sid == kSidSpuv || request.sid == kSidLibsd)
    {
        uint8_t *sendPtr = nullptr;
        uint8_t *recvPtr = nullptr;
        if (request.send.address && request.send.size && rdram)
        {
            const uint32_t phys = request.send.address & PS2_RAM_MASK;
            if (phys + request.send.size <= PS2_RAM_SIZE)
                sendPtr = rdram + phys;
        }
        if (request.receive.address && request.receive.size && rdram)
        {
            const uint32_t phys = request.receive.address & PS2_RAM_MASK;
            if (phys + request.receive.size <= PS2_RAM_SIZE)
                recvPtr = rdram + phys;
        }
        m_audioBackend.onSoundCommand(request.sid, request.function, sendPtr, request.send.size, recvPtr, request.receive.size);
    }
    return m_iopSubsystem->handleRpc(request);
}

ps2x::iop::RpcBeginResult PS2Runtime::beginIopRpc(uint8_t *rdram, R5900Context *ctx, ps2x::iop::RpcRequest request, std::span<const uint8_t> sendSnapshot)
{
    auto scope = m_iopHost->enterCall(ctx, rdram);
    request.callToken = scope.token();
    constexpr uint32_t kSidSpup = 0x53505550u;
    constexpr uint32_t kSidPbgm = 0x5042474du;
    constexpr uint32_t kSidSpuv = 0x53505556u;
    constexpr uint32_t kSidLibsd = 0x80000701u;
    if (request.sid == kSidSpup || request.sid == kSidPbgm || request.sid == kSidSpuv || request.sid == kSidLibsd)
    {
        const uint8_t *sendData = !sendSnapshot.empty() ? sendSnapshot.data() : nullptr;
        uint8_t *recvPtr = nullptr;
        if (request.receive.address && request.receive.size && rdram)
        {
            const uint32_t phys = request.receive.address & PS2_RAM_MASK;
            if (phys + request.receive.size <= PS2_RAM_SIZE)
                recvPtr = rdram + phys;
        }
        m_audioBackend.onSoundCommand(request.sid, request.function, sendData, static_cast<uint32_t>(sendSnapshot.size()), recvPtr, request.receive.size);
    }
    return m_iopSubsystem->beginRpc(request, sendSnapshot);
}

std::vector<ps2x::iop::RpcCompletion> PS2Runtime::takeIopRpcCompletions()
{
    auto scope = m_iopHost->enterCall(nullptr, m_memory.getRDRAM());
    return m_iopSubsystem->takeRpcCompletions();
}

bool PS2Runtime::hasPendingIopRpc() const noexcept
{
    return m_iopSubsystem->hasPendingRpc();
}

void PS2Runtime::cancelIopRpc(ps2x::iop::RpcTicket ticket)
{
    m_iopSubsystem->cancelRpc(ticket);
}

void PS2Runtime::notifyIopSifTransfer(uint8_t *rdram, const ps2x::iop::SifTransfer &transfer)
{
    auto scope = m_iopHost->enterCall(nullptr, rdram);
    m_iopSubsystem->onSifTransfer(transfer);
}

void PS2Runtime::advanceIopEeCycles(uint64_t eeCycles) noexcept
{
    m_iopSubsystem->runEeCycles(eeCycles);
}

void PS2Runtime::resetIop()
{
    m_iopSubsystem->reset();
}

ps2x::iop::DebugSnapshot PS2Runtime::iopDebugSnapshot() const
{
    return m_iopSubsystem->debugSnapshot();
}

uint32_t PS2Runtime::allocateIopMemory(uint32_t size, uint32_t alignment)
{
    return m_iopSubsystem ? m_iopSubsystem->allocateMemory(size, alignment) : 0u;
}

bool PS2Runtime::freeIopMemory(uint32_t address)
{
    return m_iopSubsystem && m_iopSubsystem->freeMemory(address);
}

bool PS2Runtime::readIopMemory(uint32_t address, void *destination, size_t size) const
{
    return m_iopSubsystem && m_iopSubsystem->readMemory(address, destination, size);
}

bool PS2Runtime::writeIopMemory(uint32_t address, const void *source, size_t size)
{
    return m_iopSubsystem && m_iopSubsystem->writeMemory(address, source, size);
}

bool PS2Runtime::zeroIopMemory(uint32_t address, size_t size)
{
    return m_iopSubsystem && m_iopSubsystem->zeroMemory(address, size);
}

bool PS2Runtime::isIopMemoryRange(uint32_t address, size_t size) const
{
    return m_iopSubsystem && m_iopSubsystem->isMemoryRange(address, size);
}

bool PS2Runtime::syncCoreSubsystems()
{
    uint8_t *const rdram = m_memory.getRDRAM();
    uint8_t *const gsVram = m_memory.getGSVRAM();
    if (!rdram || !gsVram)
    {
        return false;
    }

    if (m_boundRdram == rdram && m_boundGSVram == gsVram)
    {
        return true;
    }

    m_gs.init(gsVram, static_cast<uint32_t>(PS2_GS_VRAM_SIZE), &m_memory.gs());
    if (std::getenv("GT3_GS_SYNC") == nullptr)
        m_gs.setAsyncMode(true);
    m_gifArbiter.setProcessPacketFn([this](const uint8_t *data, uint32_t size)
    {
        static const char *const path = std::getenv("GT3_TEST_GIF_DUMP");
        if (path)
        {
            static std::ofstream dump(path, std::ios::binary);
            static uint32_t packetCount = 0;
            if (packetCount++ < 128u)
            {
                const uint32_t header[3] = {size, m_debugPc.load(), m_debugRa.load()};
                dump.write(reinterpret_cast<const char *>(header), sizeof(header));
                dump.write(reinterpret_cast<const char *>(data), size);
                dump.flush();
            }
        }
        m_gs.processGIFPacket(data, size);
    });
    m_memory.setGifArbiter(&m_gifArbiter);
    m_memory.setGsPrivRegWriteCallback([this](uint32_t regOff, uint64_t newVal, uint64_t oldVal)
                                       { m_gs.enqueuePrivRegWrite(regOff, newVal, oldVal); });
    m_memory.setVu1MscalCallback([this](uint32_t startPC, uint32_t top, uint32_t itop)
                                 {
                                     static const char *const path = std::getenv("GT3_TEST_VU_DUMP");
                                     static const bool raceOnly = (std::getenv("GT3_TEST_VU_DUMP_RACE_ONLY") != nullptr);
                                     static const char *const pcFilterEnv = std::getenv("GT3_TEST_VU_DUMP_PC");
                                     static const uint32_t pcFilter = pcFilterEnv ? static_cast<uint32_t>(std::strtoul(pcFilterEnv, nullptr, 0)) : 0xFFFFFFFFu;
                                     static const char *const skipEnv = std::getenv("GT3_TEST_VU_DUMP_SKIP");
                                     static const uint64_t skipTotal = skipEnv ? std::strtoull(skipEnv, nullptr, 0) : 0ull;
                                     if (path)
                                     {
                                         bool dumpAllowed = true;
                                         uint32_t activeScene = 0u;
                                         uint32_t pendingScene = 0u;
                                         if (const uint8_t *rdram = m_memory.getRDRAM())
                                         {
                                             std::memcpy(&activeScene, rdram + 0x352490u, sizeof(activeScene));
                                             std::memcpy(&pendingScene, rdram + 0x352494u, sizeof(pendingScene));
                                         }
                                         if (raceOnly)
                                         {
                                             dumpAllowed = activeScene == 0x01FCB1A0u || pendingScene == 0x01FCB1A0u ||
                                                           activeScene == 0x01F957C0u || pendingScene == 0x01F957C0u;
                                         }
                                         static uint64_t s_totalAllowed = 0u;
                                         if (dumpAllowed)
                                         {
                                             ++s_totalAllowed;
                                             if (s_totalAllowed <= skipTotal)
                                                 dumpAllowed = false;
                                         }
                                         if (dumpAllowed && pcFilter != 0xFFFFFFFFu && startPC != pcFilter)
                                             dumpAllowed = false;
                                         static unsigned count = 0;
                                         static uint64_t s_pcSeen[2048] = {};
                                         bool milestone = true;
                                         if (dumpAllowed)
                                         {
                                             const uint32_t slot = (startPC >> 3u) & 0x7FFu;
                                             const uint64_t seen = ++s_pcSeen[slot];
                                             milestone = (seen == 1u || seen == 2u || seen == 50u || seen == 250u ||
                                                          seen == 1000u || seen == 2000u ||
                                                          (seen > 2000u && (seen % 1000u) == 0u));
                                             if (milestone && count < 64u)
                                             {
                                                 std::cerr << "[GT3-VU-DUMP] idx=" << count
                                                           << " pc=0x" << std::hex << startPC
                                                           << " scene=0x" << activeScene
                                                           << std::dec << " seen=" << seen << "\n";
                                             }
                                         }
                                         if (dumpAllowed && milestone && count < 64u)
                                         {
                                             std::ofstream dump(std::string(path) + "." + std::to_string(count++) + ".bin", std::ios::binary);
                                             const uint32_t header[] = {startPC, top, itop, sizeof(VU1State)};
                                             dump.write(reinterpret_cast<const char *>(header), sizeof(header));
                                             dump.write(reinterpret_cast<const char *>(&m_vu1.state()), sizeof(VU1State));
                                             dump.write(reinterpret_cast<const char *>(m_memory.getVU1Code()), PS2_VU1_CODE_SIZE);
                                             dump.write(reinterpret_cast<const char *>(m_memory.getVU1Data()), PS2_VU1_DATA_SIZE);
                                             std::cerr << "[GT3-vu] start=0x" << std::hex << startPC << " top=0x" << top << " itop=0x" << itop << std::dec << std::endl;
                                         }
                                     }
                                     R5900Context *cpuContext = m_eeScheduler ? m_eeScheduler->currentContext() : nullptr;
                                     if (!cpuContext)
                                     {
                                         cpuContext = &m_cpuContext;
                                     }
                                     m_vu1.state().dBitEnabled =
                                         (cpuContext->vu0_fbrst & (1u << 10)) != 0u;
                                     m_vu1.state().tBitEnabled =
                                         (cpuContext->vu0_fbrst & (1u << 11)) != 0u;
                                     m_vu1.execute(m_memory.getVU1Code(), PS2_VU1_CODE_SIZE,
                                                   m_memory.getVU1Data(), PS2_VU1_DATA_SIZE,
                                                   m_gs, &m_memory, startPC, top, itop, 65536);
                                     cpuContext->vu0_vpu_stat =
                                         (cpuContext->vu0_vpu_stat & ~0x0600u) |
                                         (m_vu1.state().stoppedByD ? 0x0200u : 0u) |
                                         (m_vu1.state().stoppedByT ? 0x0400u : 0u); });
    m_memory.setVu1MscntCallback([this](uint32_t top, uint32_t itop)
                                 {
                                     R5900Context *cpuContext = m_eeScheduler ? m_eeScheduler->currentContext() : nullptr;
                                     if (!cpuContext)
                                     {
                                         cpuContext = &m_cpuContext;
                                     }
                                     m_vu1.state().dBitEnabled =
                                         (cpuContext->vu0_fbrst & (1u << 10)) != 0u;
                                     m_vu1.state().tBitEnabled =
                                         (cpuContext->vu0_fbrst & (1u << 11)) != 0u;
                                     m_vu1.resume(m_memory.getVU1Code(), PS2_VU1_CODE_SIZE,
                                                  m_memory.getVU1Data(), PS2_VU1_DATA_SIZE,
                                                  m_gs, &m_memory, top, itop, 65536);
                                     cpuContext->vu0_vpu_stat =
                                         (cpuContext->vu0_vpu_stat & ~0x0600u) |
                                         (m_vu1.state().stoppedByD ? 0x0200u : 0u) |
                                         (m_vu1.state().stoppedByT ? 0x0400u : 0u); });
    resetIop();
    m_vu0.reset();
    m_vu1.reset();

    m_boundRdram = rdram;
    m_boundGSVram = gsVram;
    return true;
}

bool PS2Runtime::initialize(const char *title)
{
    try
    {
        if (!m_memory.initialize())
        {
            std::cerr << "Failed to initialize PS2 memory" << std::endl;
            return false;
        }

        if (!syncCoreSubsystems())
        {
            std::cerr << "Failed to bind runtime core subsystems" << std::endl;
            return false;
        }
#if defined(PLATFORM_VITA)
        InitWindow(HOST_WINDOW_WIDTH, HOST_WINDOW_HEIGHT, title); // raylib vita does not support audio
#else
        const bool isDiagnosticRun =
            (std::getenv("GT3_TEST_HIDDEN") != nullptr || std::getenv("GT3_TEST_SECONDS") != nullptr);
        int windowScale = isDiagnosticRun ? 1 : 2;
        bool hasCustomScale = false;
        if (const char *scaleEnv = std::getenv("GT3_WINDOW_SCALE"))
        {
            const int parsedScale = std::atoi(scaleEnv);
            if (parsedScale >= 1 && parsedScale <= 4)
            {
                windowScale = parsedScale;
                hasCustomScale = true;
            }
        }
        const int initWinW = (isDiagnosticRun || hasCustomScale) ? (HOST_WINDOW_WIDTH * windowScale) : 1600;
        const int initWinH = (isDiagnosticRun || hasCustomScale) ? (HOST_WINDOW_HEIGHT * windowScale) : 900;
        SetConfigFlags(FLAG_WINDOW_RESIZABLE |
                       (isDiagnosticRun ? 0 : (FLAG_VSYNC_HINT | FLAG_MSAA_4X_HINT)) |
                       (std::getenv("GT3_TEST_HIDDEN") ? FLAG_WINDOW_HIDDEN : 0));
        InitWindow(initWinW, initWinH, title);
        SetExitKey(0);
        InitAudioDevice();
        m_audioBackend.setAudioReady(IsAudioDeviceReady());
#endif
        // Keep normal interactive execution at the console's refresh rate.  The
        // hidden diagnostic runner may opt out so long boot-to-race traces do
        // not spend several real-time minutes waiting for host presentation.
        // Guest VSync still advances one tick per host loop iteration.
        SetTargetFPS(std::getenv("GT3_TEST_FAST") ? 0 : 60);
        if (m_debugUiInitCallback)
        {
            m_debugUiInitCallback(*this, m_debugUiUserData);
            m_debugUiInitialized = true;
        }

        return true;
    }
    catch (const std::exception &e)
    {
        std::cerr << "Failed to initialize PS2 runtime: " << e.what() << std::endl;
    }
    catch (...)
    {
        std::cerr << "Failed to initialize PS2 runtime: unknown exception" << std::endl;
    }

    return false;
}

bool PS2Runtime::loadELF(const std::string &elfPath)
{
    configureIoPathsFromElf(elfPath);

    std::ifstream file(elfPath, std::ios::binary);
    if (!file)
    {
        std::cerr << "Failed to open ELF file: " << elfPath << std::endl;
        return false;
    }

    file.seekg(0, std::ios::end);
    const std::streamoff fileSize = file.tellg();
    if (fileSize < static_cast<std::streamoff>(sizeof(ElfHeader)))
    {
        std::cerr << "ELF file is too small: " << elfPath << std::endl;
        return false;
    }
    file.seekg(0, std::ios::beg);

    ElfHeader header{};
    if (!file.read(reinterpret_cast<char *>(&header), sizeof(header)))
    {
        std::cerr << "Failed to read ELF header from: " << elfPath << std::endl;
        return false;
    }

    if (header.magic != ELF_MAGIC)
    {
        std::cerr << "Invalid ELF magic number" << std::endl;
        return false;
    }

    if (header.elf_class != 1u || header.endianness != 1u)
    {
        std::cerr << "Unsupported ELF format (expected 32-bit little-endian)." << std::endl;
        return false;
    }

    if (header.machine != EM_MIPS || header.type != ET_EXEC)
    {
        std::cerr << "Not a MIPS executable ELF file" << std::endl;
        return false;
    }

    if (header.phnum != 0u && header.phentsize < sizeof(ProgramHeader))
    {
        std::cerr << "Unsupported ELF program-header entry size: " << header.phentsize << std::endl;
        return false;
    }

    const uint64_t programHeaderTableEnd =
        static_cast<uint64_t>(header.phoff) +
        static_cast<uint64_t>(header.phnum) * static_cast<uint64_t>(header.phentsize);
    if (programHeaderTableEnd > static_cast<uint64_t>(fileSize))
    {
        std::cerr << "ELF program-header table is out of range." << std::endl;
        return false;
    }

    m_cpuContext.pc = header.entry;
    m_debugPc.store(m_cpuContext.pc, std::memory_order_relaxed);

    uint32_t maxLoadedRdramEnd = kGuestHeapDefaultBase;
    uint32_t moduleBase = std::numeric_limits<uint32_t>::max();
    uint32_t moduleEnd = 0u;
    bool loadedAnySegment = false;

    for (uint16_t i = 0; i < header.phnum; i++)
    {
        const uint64_t phOffset =
            static_cast<uint64_t>(header.phoff) +
            static_cast<uint64_t>(i) * static_cast<uint64_t>(header.phentsize);
        if (phOffset + sizeof(ProgramHeader) > static_cast<uint64_t>(fileSize))
        {
            std::cerr << "ELF program header " << i << " is out of range." << std::endl;
            return false;
        }

        ProgramHeader ph{};
        file.seekg(static_cast<std::streamoff>(phOffset), std::ios::beg);
        if (!file.read(reinterpret_cast<char *>(&ph), sizeof(ph)))
        {
            std::cerr << "Failed to read ELF program header " << i << std::endl;
            return false;
        }

        if (ph.type != PT_LOAD || ph.memsz == 0u)
        {
            continue;
        }

        if (ph.filesz > ph.memsz)
        {
            std::cerr << "ELF segment " << i << " has filesz > memsz." << std::endl;
            return false;
        }

        const uint64_t segmentFileEnd = static_cast<uint64_t>(ph.offset) + static_cast<uint64_t>(ph.filesz);
        if (segmentFileEnd > static_cast<uint64_t>(fileSize))
        {
            std::cerr << "ELF segment " << i << " exceeds file bounds." << std::endl;
            return false;
        }

        const bool scratch =
            ph.vaddr >= PS2_SCRATCHPAD_BASE &&
            ph.vaddr < (PS2_SCRATCHPAD_BASE + PS2_SCRATCHPAD_SIZE);

        uint32_t physAddr = 0u;
        try
        {
            physAddr = m_memory.translateAddress(ph.vaddr);
        }
        catch (const std::exception &e)
        {
            std::cerr << "Failed to translate ELF segment " << i
                      << " virtual address 0x" << std::hex << ph.vaddr
                      << std::dec << ": " << e.what() << std::endl;
            return false;
        }
        const uint64_t regionSize = scratch ? static_cast<uint64_t>(PS2_SCRATCHPAD_SIZE)
                                            : static_cast<uint64_t>(PS2_RAM_SIZE);
        const uint64_t segmentMemEnd = static_cast<uint64_t>(physAddr) + static_cast<uint64_t>(ph.memsz);
        if (segmentMemEnd > regionSize)
        {
            std::cerr << "ELF segment " << i << " exceeds "
                      << (scratch ? "scratchpad" : "RDRAM")
                      << " bounds (vaddr=0x" << std::hex << ph.vaddr
                      << " memsz=0x" << ph.memsz << std::dec << ")." << std::endl;
            return false;
        }

        uint8_t *destBase = scratch ? m_memory.getScratchpad() : m_memory.getRDRAM();
        if (!destBase)
        {
            std::cerr << "ELF segment " << i << " has no destination memory backing." << std::endl;
            return false;
        }

        uint8_t *dest = destBase + physAddr;
        if (ph.filesz > 0u)
        {
            file.seekg(static_cast<std::streamoff>(ph.offset), std::ios::beg);
            if (!file.read(reinterpret_cast<char *>(dest), ph.filesz))
            {
                std::cerr << "Failed to read ELF segment " << i << " payload." << std::endl;
                return false;
            }
        }

        if (ph.memsz > ph.filesz)
        {
            std::memset(dest + ph.filesz, 0, ph.memsz - ph.filesz);
        }

        if (!scratch && ph.memsz > 0u)
        {
            ps2TraceGuestRangeWrite(m_memory.getRDRAM(), ph.vaddr, ph.memsz,
                                    "loadELF segment", &m_cpuContext);
        }

        RUNTIME_LOG("Loading segment: 0x" << std::hex << ph.vaddr
                                          << " - 0x" << (static_cast<uint64_t>(ph.vaddr) + static_cast<uint64_t>(ph.memsz))
                                          << " (filesz: 0x" << ph.filesz
                                          << ", memsz: 0x" << ph.memsz << ")"
                                          << std::dec << std::endl);

        if (!scratch)
        {
            maxLoadedRdramEnd = std::max(maxLoadedRdramEnd, static_cast<uint32_t>(segmentMemEnd));
        }

        if (ph.flags & 0x1u) // PF_X
        {
            const uint64_t execEnd = static_cast<uint64_t>(ph.vaddr) + static_cast<uint64_t>(ph.filesz);
            if (execEnd <= std::numeric_limits<uint32_t>::max())
            {
                m_memory.registerCodeRegion(ph.vaddr, static_cast<uint32_t>(execEnd));
            }
        }

        loadedAnySegment = true;
        moduleBase = std::min(moduleBase, ph.vaddr);
        const uint64_t segmentVirtualEnd = static_cast<uint64_t>(ph.vaddr) + static_cast<uint64_t>(ph.memsz);
        const uint32_t clampedVirtualEnd =
            (segmentVirtualEnd > std::numeric_limits<uint32_t>::max())
                ? std::numeric_limits<uint32_t>::max()
                : static_cast<uint32_t>(segmentVirtualEnd);
        moduleEnd = std::max(moduleEnd, clampedVirtualEnd);
    }

    if (!loadedAnySegment)
    {
        std::cerr << "ELF contains no loadable PT_LOAD segments." << std::endl;
        return false;
    }

    if (maxLoadedRdramEnd > PS2_RAM_SIZE)
    {
        maxLoadedRdramEnd = PS2_RAM_SIZE;
    }

    const uint32_t paddedEnd = (maxLoadedRdramEnd > (PS2_RAM_SIZE - kGuestHeapSafetyPad))
                                   ? PS2_RAM_SIZE
                                   : (maxLoadedRdramEnd + kGuestHeapSafetyPad);
    const uint32_t suggestedHeapBase = alignGuestHeapValue(paddedEnd, kGuestHeapDefaultAlignment);
    {
        std::lock_guard<std::mutex> lock(m_guestHeapMutex);
        if (!m_guestHeapConfigured)
        {
            const uint32_t hardLimit = std::min(kGuestHeapHardLimit, PS2_RAM_SIZE);
            m_guestHeapSuggestedBase = std::min(suggestedHeapBase, hardLimit);
            m_guestHeapBase = m_guestHeapSuggestedBase;
            m_guestHeapEnd = m_guestHeapSuggestedBase;
            m_guestHeapLimit = hardLimit;
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_asyncCallbackStackMutex);
        const uint32_t hardLimit = std::min(kGuestHeapHardLimit, PS2_RAM_SIZE);
        m_asyncCallbackStackFloor.store(
            std::min(std::max(hardLimit, suggestedHeapBase), PS2_RAM_SIZE),
            std::memory_order_release);
        m_asyncCallbackStackTop = PS2_RAM_SIZE;
    }

    LoadedModule module;
    module.name = elfPath.substr(elfPath.find_last_of("/\\") + 1);
    module.baseAddress = (moduleBase == std::numeric_limits<uint32_t>::max()) ? 0x00100000u : moduleBase;
    module.size = (moduleEnd > module.baseAddress) ? static_cast<size_t>(moduleEnd - module.baseAddress) : 0u;
    module.active = true;

    m_loadedModules.push_back(module);

    uint32_t elfCrc32 = 0u;
    const bool elfCrc32Valid = computeFileCrc32(elfPath, elfCrc32);
    if (!elfCrc32Valid)
    {
        std::cerr << "[ps2xIOP] failed to compute ELF CRC32 for '" << elfPath << "'" << std::endl;
    }
    ps2x::iop::GameIdentity identity;
    identity.elfName = module.name;
    identity.entryPoint = m_cpuContext.pc;
    identity.crc32 = elfCrc32;
    std::string romError;
    if (!m_romDevice.configure(identity, &romError))
    {
        std::cerr << "[ROM0] failed to configure profile: " << romError << std::endl;
        return false;
    }

    m_iopSubsystem->reset();

    ps2_game_overrides::applyMatching(*this,
                                      elfPath,
                                      m_cpuContext.pc,
                                      elfCrc32,
                                      elfCrc32Valid);

    RUNTIME_LOG("ELF file loaded successfully. Entry point: 0x" << std::hex << m_cpuContext.pc << std::dec);
    return true;
}

const PS2Runtime::IoPaths &PS2Runtime::getIoPaths()
{
    return runtimeIoPaths();
}

void PS2Runtime::setIoPaths(const IoPaths &paths)
{
    IoPaths normalized = paths;
    normalized.elfPath = normalizeAbsolutePath(normalized.elfPath);
    normalized.elfDirectory = normalizeAbsolutePath(normalized.elfDirectory);
    normalized.hostRoot = normalizeAbsolutePath(normalized.hostRoot);
    normalized.cdRoot = normalizeAbsolutePath(normalized.cdRoot);
    normalized.mcRoot = normalizeAbsolutePath(normalized.mcRoot);
    normalized.cdImage = normalizeAbsolutePath(normalized.cdImage);

    if (normalized.elfDirectory.empty() && !normalized.elfPath.empty())
    {
        normalized.elfDirectory = normalized.elfPath.parent_path();
    }

    if (normalized.hostRoot.empty())
    {
        normalized.hostRoot = normalized.elfDirectory;
    }
    if (normalized.cdRoot.empty())
    {
        normalized.cdRoot = normalized.elfDirectory;
    }
    if (normalized.mcRoot.empty())
    {
        normalized.mcRoot = normalized.elfDirectory / "mc0";
    }

    runtimeIoPaths() = normalized;
}

void PS2Runtime::configureIoPathsFromElf(const std::string &elfPath)
{
    IoPaths paths = runtimeIoPaths();
    paths.elfPath = normalizeAbsolutePath(std::filesystem::path(elfPath));
    if (!paths.elfPath.empty())
    {
        paths.elfDirectory = paths.elfPath.parent_path();
    }

    if (!paths.elfDirectory.empty())
    {
        paths.hostRoot = paths.elfDirectory;
        paths.cdRoot = paths.elfDirectory;
        paths.mcRoot = paths.elfDirectory / "mc0";
    }

    setIoPaths(paths);
}

namespace
{
    bool generatedFunctionTableSlot(uint32_t address, uint32_t &slot)
    {
        if ((address & 3u) != 0u || g_ps2RecompiledFunctionTableSlotCount == 0u)
        {
            return false;
        }

        if (address < g_ps2RecompiledFunctionTableBase || address >= g_ps2RecompiledFunctionTableEnd)
        {
            return false;
        }

        const uint32_t offset = address - g_ps2RecompiledFunctionTableBase;
        slot = offset >> 2;
        return slot < g_ps2RecompiledFunctionTableSlotCount;
    }

    inline PS2Runtime::RecompiledFunction lookupFunctionIfPresent(uint32_t address) noexcept
    {
        if (address == 0x190db8u)
            return &sub_00190D80_0x190d80;
        if (address == 0x1a7400u)
            return &sub_001A73D8_0x1a73d8;
        if (address == 0x21fd88u)
            return &sub_0021FD10_0x21fd10;
        uint32_t slot = 0u;
        if (generatedFunctionTableSlot(address, slot))
            return g_ps2RecompiledFunctionTable[slot];
        return nullptr;
    }

    struct Gt3DispatchEnvFlags
    {
        bool traceWatch = std::getenv("GT3_TRACE_WATCH") != nullptr;
        bool traceLangInitPtr = std::getenv("GT3_TRACE_LANG_INIT_PTR") != nullptr;
        bool traceMgp2Ee = std::getenv("GT3_TRACE_MGP2_EE") != nullptr;
        bool traceMenuDispatch = std::getenv("GT3_TRACE_MENU_DISPATCH") != nullptr;
        bool traceMovieCallback = std::getenv("GT3_TRACE_MOVIE_CALLBACK") != nullptr;
        bool traceMatrix = std::getenv("GT3_TRACE_MATRIX") != nullptr;
        bool traceEe = std::getenv("GT3_TRACE_EE") != nullptr;
        bool skipOpeningMovie = std::getenv("GT3_SKIP_OPENING_MOVIE") != nullptr;
        bool skipTitleMovieCommand = std::getenv("GT3_SKIP_TITLE_MOVIE_COMMAND") != nullptr;
        bool traceArcadeFlow = std::getenv("GT3_TRACE_ARCADE_FLOW") != nullptr;
        bool skipTitleMovieConstructor = std::getenv("GT3_SKIP_TITLE_MOVIE_CONSTRUCTOR") != nullptr;
        bool tracePreSceneEnabled = std::getenv("GT3_TRACE_PRE_SCENE") != nullptr;
        bool raceAutopilot = std::getenv("GT3_TEST_RACE_AUTOPILOT") != nullptr;
        bool anyBeforeHook =
            traceWatch || traceLangInitPtr || traceMgp2Ee || traceMenuDispatch ||
            traceMovieCallback || traceMatrix || traceEe || skipOpeningMovie ||
            skipTitleMovieCommand || traceArcadeFlow || skipTitleMovieConstructor || raceAutopilot;
    };

    const Gt3DispatchEnvFlags kDispatchEnvFlags{};
    const bool kTraceArcadeRingEnabled = (std::getenv("GT3_TRACE_ARCADE_RING") != nullptr);
    std::atomic<uint32_t> g_gt3RaceMgrAddr{0u};
    std::atomic<uint32_t> g_gt3PhysMgrAddr{0u};
}

bool PS2Runtime::replaceFunction(uint32_t address, RecompiledFunction func)
{
    uint32_t slot = 0u;
    if (!generatedFunctionTableSlot(address, slot))
    {
        std::cerr << "[function-table] cannot replace guest PC 0x" << std::hex << address
                  << ": outside generated dense table [0x" << g_ps2RecompiledFunctionTableBase
                  << ", 0x" << g_ps2RecompiledFunctionTableEnd << ")"
                  << std::dec << std::endl;
        return false;
    }

    g_ps2RecompiledFunctionTable[slot] = func;
    return true;
}

bool PS2Runtime::registerFunction(uint32_t address, RecompiledFunction func)
{
    return replaceFunction(address, func);
}

bool PS2Runtime::hasFunction(uint32_t address) const
{
    if (address == 0x190db8u || address == 0x1a7400u || address == 0x21fd88u)
    {
        return true;
    }
    uint32_t slot = 0u;
    return generatedFunctionTableSlot(address, slot) && g_ps2RecompiledFunctionTable[slot] != nullptr;
}

const char *describeGuestBranchKind(PS2Runtime::GuestBranchKind kind)
{
    switch (kind)
    {
    case PS2Runtime::GuestBranchKind::DirectJump:
        return "DirectJump";
    case PS2Runtime::GuestBranchKind::DirectCall:
        return "DirectCall";
    case PS2Runtime::GuestBranchKind::IndirectJump:
        return "IndirectJump";
    case PS2Runtime::GuestBranchKind::IndirectCall:
        return "IndirectCall";
    case PS2Runtime::GuestBranchKind::Return:
        return "Return";
    default:
        return "Unknown";
    }
}

PS2Runtime::RecompiledFunction PS2Runtime::lookupFunction(uint32_t address)
{
    pushDispatchPc(address);

    if (address == 0x190db8u)
    {
        return &sub_00190D80_0x190d80;
    }
    if (address == 0x1a7400u)
    {
        return &sub_001A73D8_0x1a73d8;
    }
    if (address == 0x21fd88u)
    {
        return &sub_0021FD10_0x21fd10;
    }

    uint32_t slot = 0u;
    if (generatedFunctionTableSlot(address, slot))
    {
        RecompiledFunction fn = g_ps2RecompiledFunctionTable[slot];
        if (fn != nullptr)
        {
            return fn;
        }
    }

    std::cerr << "Error: No exact recompiled function for guest PC 0x" << std::hex << address
              << " tableBase=0x" << g_ps2RecompiledFunctionTableBase
              << " tableEnd=0x" << g_ps2RecompiledFunctionTableEnd
              << " codeRegion=" << (m_memory.isCodeAddress(address) ? "yes" : "no")
              << " trace=" << formatDispatchHistory()
              << std::dec << std::endl;

    static RecompiledFunction missingFunction = [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t badPc = ctx->pc;
        runtime->reportMissingFunction(rdram,
                                       ctx,
                                       badPc,
                                       0u,
                                       PS2Runtime::GuestBranchKind::IndirectJump,
                                       "dispatch");
    };

    return missingFunction;
}

void PS2Runtime::setMissingFunctionPolicy(MissingFunctionPolicy policy)
{
    m_missingFunctionPolicy.store(static_cast<uint32_t>(policy), std::memory_order_release);
}

PS2Runtime::MissingFunctionPolicy PS2Runtime::missingFunctionPolicy() const
{
    return static_cast<MissingFunctionPolicy>(m_missingFunctionPolicy.load(std::memory_order_acquire));
}

void PS2Runtime::resetMissingFunctionReportOnce()
{
    m_missingFunctionReported.store(false, std::memory_order_release);
}

void PS2Runtime::reportMissingFunction(uint8_t *rdram,
                                       R5900Context *ctx,
                                       uint32_t targetPc,
                                       uint32_t sourcePc,
                                       GuestBranchKind kind,
                                       const char *debugName)
{
    const MissingFunctionPolicy policy = missingFunctionPolicy();
    const bool firstReport = !m_missingFunctionReported.exchange(true, std::memory_order_acq_rel);

    const uint32_t pc = ctx ? ctx->pc : 0u;
    const uint32_t ra = ctx ? static_cast<uint32_t>(_mm_extract_epi32(ctx->r[31], 0)) : 0u;
    const uint32_t sp = ctx ? static_cast<uint32_t>(_mm_extract_epi32(ctx->r[29], 0)) : 0u;
    const uint32_t gp = ctx ? static_cast<uint32_t>(_mm_extract_epi32(ctx->r[28], 0)) : 0u;
    const uint32_t a0 = ctx ? static_cast<uint32_t>(_mm_extract_epi32(ctx->r[4], 0)) : 0u;
    const uint32_t a1 = ctx ? static_cast<uint32_t>(_mm_extract_epi32(ctx->r[5], 0)) : 0u;
    const uint32_t a2 = ctx ? static_cast<uint32_t>(_mm_extract_epi32(ctx->r[6], 0)) : 0u;
    const uint32_t a3 = ctx ? static_cast<uint32_t>(_mm_extract_epi32(ctx->r[7], 0)) : 0u;
    const uint32_t s0 = ctx ? static_cast<uint32_t>(_mm_extract_epi32(ctx->r[16], 0)) : 0u;
    const uint32_t s1 = ctx ? static_cast<uint32_t>(_mm_extract_epi32(ctx->r[17], 0)) : 0u;
    const uint32_t v0 = ctx ? static_cast<uint32_t>(_mm_extract_epi32(ctx->r[2], 0)) : 0u;
    const uint32_t v1 = ctx ? static_cast<uint32_t>(_mm_extract_epi32(ctx->r[3], 0)) : 0u;

    auto readGuestU32At = [rdram](uint32_t addr, uint32_t &out) -> bool
    {
        // TODO this !rdram exist only because of test fix those test later
        if (!rdram || addr > PS2_RAM_SIZE - sizeof(uint32_t))
        {
            out = 0u;
            return false;
        }

        std::memcpy(&out, rdram + addr, sizeof(uint32_t));
        return true;
    };

    auto readGuestU32Offset = [&readGuestU32At](uint32_t base, uint32_t offset, uint32_t &out) -> bool
    {
        if (base > PS2_RAM_SIZE - sizeof(uint32_t) || offset > PS2_RAM_SIZE - sizeof(uint32_t) - base)
        {
            out = 0u;
            return false;
        }

        return readGuestU32At(base + offset, out);
    };

    uint32_t a0Word0 = 0u;
    uint32_t a0Word4 = 0u;
    uint32_t a0Word8 = 0u;
    uint32_t a0WordC = 0u;
    const bool a0Readable =
        readGuestU32Offset(a0, 0x00u, a0Word0) &&
        readGuestU32Offset(a0, 0x04u, a0Word4) &&
        readGuestU32Offset(a0, 0x08u, a0Word8) &&
        readGuestU32Offset(a0, 0x0cu, a0WordC);

    uint32_t s0Word0 = 0u;
    uint32_t s0Word4 = 0u;
    uint32_t s0Word8 = 0u;
    uint32_t s0WordC = 0u;
    const bool s0Readable =
        readGuestU32Offset(s0, 0x00u, s0Word0) &&
        readGuestU32Offset(s0, 0x04u, s0Word4) &&
        readGuestU32Offset(s0, 0x08u, s0Word8) &&
        readGuestU32Offset(s0, 0x0cu, s0WordC);

    uint32_t recordWord0 = 0u;
    uint32_t recordWord4 = 0u;
    uint32_t recordWord8 = 0u;
    uint32_t recordWordC = 0u;
    const bool recordReadable =
        s0Readable && s0Word4 != 0u &&
        readGuestU32Offset(s0Word4, 0x00u, recordWord0) &&
        readGuestU32Offset(s0Word4, 0x04u, recordWord4) &&
        readGuestU32Offset(s0Word4, 0x08u, recordWord8) &&
        readGuestU32Offset(s0Word4, 0x0cu, recordWordC);

    uint32_t vtableSlot0 = 0u;
    uint32_t vtableSlot4 = 0u;
    uint32_t vtableSlot8 = 0u;
    uint32_t vtableSlotC = 0u;
    const bool vtableReadable =
        a0Readable && a0Word0 != 0u &&
        readGuestU32Offset(a0Word0, 0x00u, vtableSlot0) &&
        readGuestU32Offset(a0Word0, 0x04u, vtableSlot4) &&
        readGuestU32Offset(a0Word0, 0x08u, vtableSlot8) &&
        readGuestU32Offset(a0Word0, 0x0cu, vtableSlotC);

    if (firstReport)
    {
        std::ostringstream oss;
        oss << "[guest-branch:missing-target] kind=" << describeGuestBranchKind(kind)
            << " op=" << (debugName ? debugName : "<unknown>")
            << " source=0x" << std::hex << sourcePc
            << " target=0x" << targetPc
            << " pc=0x" << pc
            << " ra=0x" << ra
            << " sp=0x" << sp
            << " gp=0x" << gp
            << " a0=0x" << a0
            << " a1=0x" << a1
            << " a2=0x" << a2
            << " a3=0x" << a3
            << " s0=0x" << s0
            << " s1=0x" << s1
            << " v0=0x" << v0
            << " v1=0x" << v1
            << " a0Readable=" << (a0Readable ? "yes" : "no")
            << " a0[0]=0x" << a0Word0
            << " a0[4]=0x" << a0Word4
            << " a0[8]=0x" << a0Word8
            << " a0[c]=0x" << a0WordC
            << " s0Readable=" << (s0Readable ? "yes" : "no")
            << " s0[0]=0x" << s0Word0
            << " s0[4]=0x" << s0Word4
            << " s0[8]=0x" << s0Word8
            << " s0[c]=0x" << s0WordC
            << " recordReadable=" << (recordReadable ? "yes" : "no")
            << " record[0]=0x" << recordWord0
            << " record[4]=0x" << recordWord4
            << " record[8]=0x" << recordWord8
            << " record[c]=0x" << recordWordC
            << " vtableReadable=" << (vtableReadable ? "yes" : "no")
            << " vtbl[0]=0x" << vtableSlot0
            << " vtbl[4]=0x" << vtableSlot4
            << " vtbl[8]=0x" << vtableSlot8
            << " vtbl[c]=0x" << vtableSlotC
            << " codeRegion=" << (m_memory.isCodeAddress(targetPc) ? "yes" : "no")
            << " policy=" << static_cast<uint32_t>(policy)
            << " trace=" << formatDispatchHistory()
            << std::dec;

        static std::mutex s_missingFunctionLogMutex;
        {
            std::lock_guard<std::mutex> lock(s_missingFunctionLogMutex);
            std::cerr << oss.str() << std::endl;
            if (const char *crashLogPath = std::getenv("GT3_CRASH_LOG"))
            {
                std::ofstream crashFile(crashLogPath, std::ios::app);
                if (crashFile)
                {
                    crashFile << "[MISSING-FUNCTION] " << oss.str() << std::endl;
                }
            }
        }
    }

    if (firstReport && policy == MissingFunctionPolicy::BreakOnce)
    {
#if defined(_MSC_VER)
        __debugbreak();
#endif // TODO others breakpoints
    }

    if (ctx)
    {
        ctx->pc = targetPc;
    }

    if (policy == MissingFunctionPolicy::Stop)
    {
        requestStop();
    }
}

namespace
{
    thread_local bool t_guestDispatchUnwinding = false;
}

bool PS2Runtime::dispatchGuestBranch(uint8_t *rdram,
                                     R5900Context *ctx,
                                     uint32_t targetPc,
                                     uint32_t sourcePc,
                                     uint32_t fallthroughPc,
                                     GuestBranchKind kind,
                                     const char *debugName)
{
    ctx->pc = targetPc;
    const bool isCall = (kind == GuestBranchKind::DirectCall || kind == GuestBranchKind::IndirectCall);
    const auto traceGt3Watch = [&](const char *phase)
    {
        static uint32_t previous = 0u;
        if (!kDispatchEnvFlags.traceWatch || !rdram)
            return;
        uint32_t value = 0u;
        std::memcpy(&value, rdram + 0x1fff1f4u, sizeof(value));
        if (value != previous && (value == 0x49494949u || previous == 0x49494949u))
            std::cerr << "[GT3-watch] " << phase << " source=0x" << std::hex << sourcePc
                      << " target=0x" << targetPc << " previous=0x" << previous
                      << " value=0x" << value << " sp=0x" << getRegU32(ctx, 29)
                      << std::dec << std::endl;
        previous = value;
    };
    const bool traceLangInitPtr = kDispatchEnvFlags.traceLangInitPtr;
    const bool traceMgp2Ee = kDispatchEnvFlags.traceMgp2Ee;
    const bool traceMenuDispatch = kDispatchEnvFlags.traceMenuDispatch;
    const bool traceMovieCallback = kDispatchEnvFlags.traceMovieCallback;
    const bool traceMatrix = kDispatchEnvFlags.traceMatrix;
    const bool traceEe = kDispatchEnvFlags.traceEe;
    const bool skipOpeningMovie = kDispatchEnvFlags.skipOpeningMovie;
    const bool skipTitleMovieCommand = kDispatchEnvFlags.skipTitleMovieCommand;
    const bool traceArcadeFlow = kDispatchEnvFlags.traceArcadeFlow;
    const bool skipTitleMovieConstructor = kDispatchEnvFlags.skipTitleMovieConstructor;
    const bool tracePreSceneEnabled = kDispatchEnvFlags.tracePreSceneEnabled;
    if (!kDispatchEnvFlags.anyBeforeHook) [[likely]]
        goto skipPreDispatchHooks;
    if (kDispatchEnvFlags.raceAutopilot && isCall)
    {
        if (targetPc == 0x1F4900u)
            g_gt3RaceMgrAddr.store(getRegU32(ctx, 4), std::memory_order_relaxed);
        else if (targetPc == 0x1FB840u)
            g_gt3PhysMgrAddr.store(getRegU32(ctx, 4), std::memory_order_relaxed);
    }
    traceGt3Watch("before");
    if (traceLangInitPtr && rdram)
    {
        static uint32_t previousHolder = 0u;
        static uint32_t previousDescriptor = 0u;
        static uint32_t previousSource = 0u;
        static uint32_t previousTarget = 0u;
        const uint32_t slot = getRegU32(ctx, 28) - 0x6ee0u;
        uint32_t holder = 0u;
        uint32_t descriptor = 0u;
        if (slot <= PS2_RAM_SIZE - sizeof(uint32_t))
            std::memcpy(&holder, rdram + slot, sizeof(holder));
        if (holder <= PS2_RAM_SIZE - sizeof(uint32_t))
            std::memcpy(&descriptor, rdram + holder, sizeof(descriptor));
        if (holder == previousHolder && previousDescriptor != 0u && descriptor != previousDescriptor)
        {
            std::cerr << "[GT3-lang-init-change] source=0x" << std::hex << sourcePc
                      << " target=0x" << targetPc
                      << " prev_source=0x" << previousSource
                      << " prev_target=0x" << previousTarget
                      << " holder=0x" << holder
                      << " before=0x" << previousDescriptor
                      << " after=0x" << descriptor
                      << " sp=0x" << getRegU32(ctx, 29)
                      << " thread=" << std::dec << (m_eeScheduler ? m_eeScheduler->currentThreadId() : -1)
                      << std::endl;
        }
        previousHolder = holder;
        previousDescriptor = descriptor;
        previousSource = sourcePc;
        previousTarget = targetPc;
    }
    if (isCall && traceMgp2Ee &&
        (targetPc == 0x1ce0e8u || targetPc == 0x1ce438u || targetPc == 0x25e0e0u ||
         targetPc == 0x108a70u || targetPc == 0x10e328u || targetPc == 0x1146f8u ||
         targetPc == 0x115700u || targetPc == 0x119c48u || targetPc == 0x127508u ||
         targetPc == 0x128c60u || targetPc == 0x1290a0u))
    {
        std::cerr << "[GT3-MGP2-EE] source=0x" << std::hex << sourcePc
                  << " target=0x" << targetPc << " a0=0x" << getRegU32(ctx, 4)
                  << " a1=0x" << getRegU32(ctx, 5) << " ra=0x" << getRegU32(ctx, 31)
                  << " thread=" << std::dec << m_eeScheduler->currentThreadId() << std::endl;
    }
    if (traceMenuDispatch && rdram &&
        sourcePc == 0x00230C98u && kind == GuestBranchKind::IndirectCall)
    {
        static uint32_t traceCount = 0u;
        uint32_t activeScene = 0u;
        uint32_t pendingScene = 0u;
        std::memcpy(&activeScene, rdram + 0x352490u, sizeof(activeScene));
        std::memcpy(&pendingScene, rdram + 0x352494u, sizeof(pendingScene));
        if (traceCount < 128u && (activeScene == 0x0049D540u || pendingScene == 0x0049D540u))
        {
            ++traceCount;
            std::cerr << "[GT3-menu-dispatch] n=" << traceCount
                      << " target=0x" << std::hex << targetPc
                      << " a0=0x" << getRegU32(ctx, 4)
                      << " a1=0x" << getRegU32(ctx, 5)
                      << " s0=0x" << getRegU32(ctx, 16)
                      << " s1=0x" << getRegU32(ctx, 17)
                      << " s2=0x" << getRegU32(ctx, 18)
                      << " thread=" << std::dec
                      << (m_eeScheduler ? m_eeScheduler->currentThreadId() : -1)
                      << std::endl;
        }
    }
    if (traceMovieCallback &&
        (sourcePc == 0x128ea0u || sourcePc == 0x128ee0u || sourcePc == 0x1ccc54u))
    {
        static uint64_t callbackCount = 0;
        static uint64_t virtualCount = 0;
        static uint32_t previousRemaining = ~0u;
        const uint32_t object = getRegU32(ctx, 17);
        const uint32_t remainingAddress = object + 0x58u;
        uint32_t remaining = ~0u;
        if (rdram && object < PS2_RAM_SIZE && remainingAddress <= PS2_RAM_SIZE - sizeof(remaining))
            std::memcpy(&remaining, rdram + remainingAddress, sizeof(remaining));
        const bool isVirtual = sourcePc == 0x1ccc54u;
        if ((isVirtual && virtualCount < 32u) ||
            (!isVirtual && (callbackCount < 16u || remaining != previousRemaining || callbackCount % 5000u == 0u)))
        {
            std::cerr << "[GT3-movie-callback] count=" << callbackCount
                      << " source=0x" << std::hex << sourcePc
                      << " target=0x" << targetPc
                      << " object=0x" << object
                      << " remaining=0x" << remaining
                      << " a0=0x" << getRegU32(ctx, 4)
                      << " s2=0x" << getRegU32(ctx, 18)
                      << " thread=" << std::dec << (m_eeScheduler ? m_eeScheduler->currentThreadId() : -1)
                      << std::endl;
        }
        if (isVirtual)
        {
            ++virtualCount;
        }
        else
        {
            ++callbackCount;
            previousRemaining = remaining;
        }
    }
    if (traceLangInitPtr &&
        (sourcePc == 0x1014ccu || sourcePc == 0x101500u || sourcePc == 0x101520u))
    {
        const uint32_t gp = getRegU32(ctx, 28);
        const uint32_t slot = gp - 0x6ee0u;
        uint32_t holder = 0u;
        uint32_t descriptor = 0u;
        if (rdram && slot <= PS2_RAM_SIZE - sizeof(uint32_t))
            std::memcpy(&holder, rdram + slot, sizeof(holder));
        if (rdram && holder <= PS2_RAM_SIZE - sizeof(uint32_t))
            std::memcpy(&descriptor, rdram + holder, sizeof(descriptor));
        std::cerr << "[GT3-lang-init-ptr] source=0x" << std::hex << sourcePc
                  << " target=0x" << targetPc << " gp=0x" << gp
                  << " slot=0x" << slot << " holder=0x" << holder
                  << " descriptor=0x" << descriptor
                  << " a1=0x" << getRegU32(ctx, 5)
                  << " v0=0x" << getRegU32(ctx, 2)
                  << " v1=0x" << getRegU32(ctx, 3)
                  << std::dec << std::endl;
    }
    if (isCall && targetPc == 0x24f8f8u && traceMatrix)
    {
        static unsigned samples = 0;
        if (samples++ < 8u)
        {
            std::cerr << "[GT3-matrix] caller=0x" << std::hex << sourcePc << " a0=0x" << getRegU32(ctx,4)
                << " a1=0x" << getRegU32(ctx,5) << std::dec;
            for (unsigned reg : {0u,24u,25u,26u,27u,28u,29u,30u,31u})
            {
                float v[4];_mm_storeu_ps(v,ctx->vu0_vf[reg]);
                std::cerr << " vf" << reg << '=' << v[0] << ',' << v[1] << ',' << v[2] << ',' << v[3];
            }
            std::cerr << std::endl;
        }
    }
    if (isCall && targetPc == 0x26add8u && traceEe)
    {
        static unsigned samples = 0;
        if (samples++ < 24u)
            std::cerr << "[GT3-EE-yield] caller=0x" << std::hex << sourcePc
                      << " sp=0x" << getRegU32(ctx, 29)
                      << " s0=0x" << getRegU32(ctx, 16)
                      << " s1=0x" << getRegU32(ctx, 17)
                      << " s2=0x" << getRegU32(ctx, 18)
                      << " a0=0x" << getRegU32(ctx, 4) << std::dec << std::endl;
    }

    // The title background player normally calls the EE IPU decoder only after
    // PDISTR has supplied a real MPEG bitstream.  GT3_SKIP_OPENING_MOVIE
    // deliberately suppresses that stream; entering 0x266090 in that state
    // starts DMA4 with no input and waits forever for a DMA3/4 interrupt.  Treat
    // the decode callback as producing no frame, but only for the synthetic
    // movie-free canvas.  Gameplay video and every non-skip execution continue
    // through the original decoder unchanged.
    if (isCall && targetPc == 0x266090u &&
        skipOpeningMovie && rdram)
    {
        uint32_t activeScene = 0u;
        std::memcpy(&activeScene, rdram + 0x352490u, sizeof(activeScene));
        if (activeScene == 0x1fff31cu || activeScene == 0x49d540u ||
            activeScene == 0x1fc63acu)
        {
            static std::atomic<uint32_t> s_skippedEmptyTitleDecodeCount{0u};
            const uint32_t count = s_skippedEmptyTitleDecodeCount.fetch_add(1u);
            setReturnU32(ctx, 0u);
            ctx->pc = fallthroughPc;
            if (count < 8u)
            {
                std::cerr << "[GT3-movie-skip] bypassed empty title IPU decode"
                          << " source=0x" << std::hex << sourcePc
                          << " fallthrough=0x" << fallthroughPc
                          << " a0=0x" << getRegU32(ctx, 4)
                          << " a1=0x" << getRegU32(ctx, 5)
                          << std::dec << std::endl;
            }
            return true;
        }
    }

    // 0x100f9c dispatches the complete optional title-background movie command
    // and branches on its return value.  Skipping only the nested constructor
    // leaves the command reporting success with a partially initialized object,
    // which keeps the Arcade wizard in 0x49d540.  The caller treats zero as an
    // early-cleanup result and nonzero as "continue the menu state machine".
    // Preserve that successful control-flow result while omitting the movie.
    if (isCall && targetPc == 0x1166c0u && sourcePc == 0x100f9cu &&
        skipOpeningMovie && skipTitleMovieCommand)
    {
        static std::atomic<bool> s_reportedSkippedTitleMovieCommand{false};
        setReturnU32(ctx, 1u);
        ctx->pc = fallthroughPc;
        if (!s_reportedSkippedTitleMovieCommand.exchange(true))
        {
            std::cerr << "[GT3-movie-skip] suppressed complete title movie command"
                      << " source=0x" << std::hex << sourcePc
                      << " fallthrough=0x" << fallthroughPc
                      << std::dec << std::endl;
        }
        return true;
    }

    // Optional diagnostic/skip hook for the Main Menu & Arcade controller
    // constructor (sub_00114178, called from 0x115448, registers canvas base+0x28c
    // = 0x1fc63ac).  Kept strictly opt-in via GT3_SKIP_TITLE_MOVIE_CONSTRUCTOR.
    if (isCall && targetPc == 0x114178u && skipOpeningMovie)
    {
        if (traceArcadeFlow || skipTitleMovieConstructor)
        {
            static std::atomic<uint32_t> s_titleMovieConstructorCalls{0u};
            const uint32_t call = s_titleMovieConstructorCalls.fetch_add(1u);
            if (call < 16u)
            {
                std::cerr << "[GT3-movie-constructor] call=" << call
                          << " source=0x" << std::hex << sourcePc
                          << " base=0x" << getRegU32(ctx, 4)
                          << " canvas=0x" << (getRegU32(ctx, 4) + 0x28cu)
                          << std::dec << std::endl;
            }
        }
        if (sourcePc == 0x115448u && skipTitleMovieConstructor)
        {
            static std::atomic<bool> s_reportedSkippedTitleMovieConstructor{false};
            setReturnU32(ctx, 0u);
            ctx->pc = fallthroughPc;
            if (!s_reportedSkippedTitleMovieConstructor.exchange(true))
            {
                std::cerr << "[GT3-movie-skip] suppressed empty title movie constructor"
                          << " source=0x" << std::hex << sourcePc
                          << " base=0x" << getRegU32(ctx, 4)
                          << " fallthrough=0x" << fallthroughPc
                          << std::dec << std::endl;
            }
            return true;
        }
    }

skipPreDispatchHooks:
    // Every inter-function transfer is also a deterministic EE safe point.
    // Backward edges inside generated functions use eeCheckpointDue(), while
    // this charge bounds straight-line call chains that have no local loop.
    if (m_eeScheduler && m_eeScheduler->checkpointDue(EeScheduler::kGuestDispatchCycles))
    {
        t_guestDispatchUnwinding = true;
        return false;
    }


    if (!isCall)
    {
        RecompiledFunction targetFn = lookupFunctionIfPresent(targetPc);
        if (!targetFn)
        {
            reportMissingFunction(rdram, ctx, targetPc, sourcePc, kind, debugName);
            t_guestDispatchUnwinding = true;
            ctx->pc = targetPc;
            return false;
        }

        static thread_local uint32_t t_tailJumpDepth = 0u;
        if (m_eeScheduler && m_eeScheduler->isExecutingGuest() && t_tailJumpDepth < 32u)
        {
            struct TailDepthGuard
            {
                uint32_t &depth;
                explicit TailDepthGuard(uint32_t &d) noexcept : depth(d) { ++depth; }
                ~TailDepthGuard() noexcept { --depth; }
            } depthGuard(t_tailJumpDepth);

            pushDispatchPc(targetPc);
            ctx->pc = targetPc;
            targetFn(rdram, ctx, this);
            return false;
        }

        t_guestDispatchUnwinding = true;
        ctx->pc = targetPc;
        return false;
    }

    RecompiledFunction targetFn = lookupFunctionIfPresent(targetPc);
    if (!targetFn)
    {
        // Gracefully skip null guest calls (e.g. race condition during scene teardown
        // or unpopulated callback slots in guest vtables):
        if (targetPc == 0u)
        {
            static std::atomic<uint32_t> s_nullCallCount{0};
            if (s_nullCallCount.fetch_add(1) < 32u)
            {
                std::cerr << "[guest-branch:null-call] source=0x" << std::hex << sourcePc
                          << " fallthrough=0x" << fallthroughPc
                          << " ra=0x" << getRegU32(ctx, 31)
                          << " thread=" << std::dec << (m_eeScheduler ? m_eeScheduler->currentThreadId() : -1)
                          << " (skipping null indirect call)" << std::endl;
            }
            ctx->pc = fallthroughPc;
            return true;
        }

        reportMissingFunction(rdram, ctx, targetPc, sourcePc, kind, debugName);

        const MissingFunctionPolicy policy = missingFunctionPolicy();

        if (policy == MissingFunctionPolicy::SkipCallDebug && isCall)
        {
            ctx->pc = fallthroughPc;
            return true;
        }

        if (policy == MissingFunctionPolicy::ContinueToTarget)
        {
            ctx->pc = targetPc;
            // if you need the app to keep open to open debug pannel change this to false
            return false;
        }

        return false;
    }

    pushDispatchPc(targetPc);
    const uint32_t entryPc = ctx->pc;
    // Bound the trace so a stalled menu cannot generate an unbounded log.
    // Record real dispatches, including resumes, without changing guest state.
    if (traceArcadeFlow &&
        (targetPc == 0x182878u || targetPc == 0x184370u ||
         targetPc == 0x185db0u || targetPc == 0x188350u ||
         targetPc == 0x181aa0u || targetPc == 0x17dfc8u ||
         targetPc == 0x17c628u || targetPc == 0x1781f0u))
    {
        static std::atomic<uint32_t> arcadeFlowSamples{0u};
        if (arcadeFlowSamples.fetch_add(1u) < 256u)
        {
            std::cerr << "[GT3-arcade-flow] target=0x" << std::hex << targetPc
                      << " source=0x" << sourcePc
                      << " a0=0x" << getRegU32(ctx, 4)
                      << " a1=0x" << getRegU32(ctx, 5)
                      << " s2=0x" << getRegU32(ctx, 18)
                      << std::dec << std::endl;
        }
    }
    const bool tracePreScene = tracePreSceneEnabled &&
                               ((sourcePc >= 0x127bc0u && sourcePc < 0x127dc0u) ||
                                (sourcePc >= 0x1cc8f0u && sourcePc < 0x1cc980u));
    if (tracePreScene)
    {
        std::cerr << "[GT3-pre-scene] enter target=0x" << std::hex << targetPc
                  << " source=0x" << sourcePc << " fallthrough=0x" << fallthroughPc
                  << " ra=0x" << getRegU32(ctx, 31) << " sp=0x" << getRegU32(ctx, 29)
                  << " a0=0x" << getRegU32(ctx, 4) << std::dec
                  << " thread=" << (m_eeScheduler ? m_eeScheduler->currentThreadId() : -1)
                  << std::endl;
    }
    const uint32_t savedMpegPollStateAddr = (isCall && targetPc == 0x260D88u && ctx != nullptr)
                                                ? getRegU32(ctx, 4)
                                                : 0u;
    const uint32_t savedCop0Status = (isCall && targetPc == 0x25E7E8u && sourcePc == 0x242510u && ctx != nullptr)
                                         ? ctx->cop0_status
                                         : 0u;
    if (savedCop0Status != 0u)
    {
        ctx->cop0_status &= ~0x10000u;
    }
    t_guestDispatchUnwinding = false;
    targetFn(rdram, ctx, this);
    const bool unwound = t_guestDispatchUnwinding;
    if (savedCop0Status != 0u)
    {
        ctx->cop0_status |= (savedCop0Status & 0x10000u);
    }
    if (!unwound && savedMpegPollStateAddr != 0u &&
        ((savedMpegPollStateAddr <= PS2_RAM_SIZE - 0x34u) ||
         (savedMpegPollStateAddr >= PS2_SCRATCHPAD_BASE &&
          savedMpegPollStateAddr <= PS2_SCRATCHPAD_BASE + PS2_SCRATCHPAD_SIZE - 0x34u)) &&
        m_memory.read32(savedMpegPollStateAddr + 0x30u) == 0u)
    {
        if (m_eeScheduler)
        {
            (void)m_eeScheduler->checkpointDue(65536u);
        }
    }
    traceGt3Watch("after");
    if (tracePreScene)
    {
        std::cerr << "[GT3-pre-scene] leave target=0x" << std::hex << targetPc
                  << " pc=0x" << ctx->pc << " ra=0x" << getRegU32(ctx, 31)
                  << " sp=0x" << getRegU32(ctx, 29) << std::dec
                  << " thread=" << (m_eeScheduler ? m_eeScheduler->currentThreadId() : -1)
                  << std::endl;
    }

    if (unwound || isStopRequested() || ctx->pc == 0u)
    {
        return false;
    }

    if (ctx->pc == entryPc)
    {
        ctx->pc = fallthroughPc;
    }

    return ctx->pc == fallthroughPc;
}

void PS2Runtime::SignalException(R5900Context *ctx, PS2Exception exception)
{
    if (exception == EXCEPTION_INTEGER_OVERFLOW)
    {
        HandleIntegerOverflow(ctx);
        return;
    }

    raiseCop0Exception(ctx, static_cast<uint32_t>(exception),
                       exception == EXCEPTION_TLB_REFILL);
}

void PS2Runtime::executeVU0Microprogram(uint8_t *rdram, R5900Context *ctx, uint32_t address)
{
    (void)rdram;

    uint8_t *const vu0Code = m_memory.getVU0Code();
    uint8_t *const vu0Data = m_memory.getVU0Data();
    const uint32_t startPC = address & ~0x7u;

    if (!vu0Code || !vu0Data || startPC + 8u > PS2_VU0_CODE_SIZE)
    {
        seedVu0IdleSuccess(ctx);
        return;
    }

    m_vu0.reset();
    copyVu0ContextToState(ctx, m_vu0.state());
    static const char *const vu0DumpPath = std::getenv("GT3_TEST_VU0_DUMP");
    if (const char *path = vu0DumpPath)
    {
        static unsigned count = 0;
        if (count < 16u)
        {
            std::ofstream dump(std::string(path) + "." + std::to_string(count++) + ".bin", std::ios::binary);
            const uint32_t header[] = {startPC, 0u, ctx->vu0_itop, sizeof(VU1State)};
            dump.write(reinterpret_cast<const char *>(header),sizeof(header));
            dump.write(reinterpret_cast<const char *>(&m_vu0.state()),sizeof(VU1State));
            dump.write(reinterpret_cast<const char *>(vu0Code),PS2_VU0_CODE_SIZE);
            dump.write(reinterpret_cast<const char *>(vu0Data),PS2_VU0_DATA_SIZE);
            std::cerr << "[GT3-vu0] pc=0x" << std::hex << ctx->pc << " start=0x" << startPC << std::dec << std::endl;
        }
    }
    m_vu0.execute(vu0Code, PS2_VU0_CODE_SIZE,
                  vu0Data, PS2_VU0_DATA_SIZE,
                  m_gs, &m_memory,
                  startPC, 0u, ctx->vu0_itop, 4096);
    copyVu0StateToContext(m_vu0.state(), ctx);
}

void PS2Runtime::vu0StartMicroProgram(uint8_t *rdram, R5900Context *ctx, uint32_t address)
{
    // VCALLMS and VCALLMSR both route here.
    executeVU0Microprogram(rdram, ctx, address);
}

void PS2Runtime::handleSyscall(uint8_t *rdram, R5900Context *ctx)
{
    handleSyscall(rdram, ctx, 0);
}

void PS2Runtime::handleSyscall(uint8_t *rdram, R5900Context *ctx, uint32_t encodedSyscallId)
{
    if (ctx->in_delay_slot)
    {
        throw std::runtime_error("Attempted to execute a syscall inside a branch delay slot! "
                                 "This breaks the atomic basic block model and is structurally unsupported by the emulator.");
    }

    const uint32_t syscallId = (encodedSyscallId != 0u)
                                   ? encodedSyscallId
                                   : getRegU32(ctx, 3); // $v1 / $3 is the EE kernel syscall number

    if (ps2_syscalls::dispatchNumericSyscall(syscallId, rdram, ctx, this))
    {
        return;
    }

    // God help you
    ps2_syscalls::TODO(rdram, ctx, this, encodedSyscallId);
}

void PS2Runtime::handleBreak(uint8_t *rdram, R5900Context *ctx)
{
    raiseCop0Exception(ctx, EXCEPTION_BREAKPOINT);
}

namespace ps2_vif1_stall
{
    void dumpSyncEvents(std::ostream &os);
}

void PS2Runtime::drainCompletedDmacHandlers(uint8_t *rdram)
{
    if (m_drainingCompletedIrqs || !ps2MemoryHasPendingCompletions(m_memory))
        return;

    m_drainingCompletedIrqs = true;
    struct ResetDrainingFlag
    {
        bool &flag;
        ~ResetDrainingFlag() { flag = false; }
    } resetFlag{m_drainingCompletedIrqs};

    while (true)
    {
        auto dmacCauses = m_memory.consumeCompletedDmacCauses();
        auto intcCauses = m_memory.consumeCompletedIntcCauses();
        if (dmacCauses.empty() && intcCauses.empty())
            break;

        for (uint32_t cause : dmacCauses)
        {
            ps2_syscalls::dispatchDmacHandlersForCause(rdram, this, cause);
        }

        if (m_eeScheduler)
        {
            for (uint32_t cause : intcCauses)
            {
                m_eeScheduler->dispatchIrq(false, cause);
            }
        }
    }
}

void PS2Runtime::handleTrap(uint8_t *rdram, R5900Context *ctx)
{
    raiseCop0Exception(ctx, EXCEPTION_TRAP);
}

void PS2Runtime::handleTLBR(uint8_t *rdram, R5900Context *ctx)
{
    uint32_t vpn = 0;
    uint32_t pfn = 0;
    uint32_t mask = 0;
    bool valid = false;

    const uint32_t index = ctx->cop0_index & 0x3Fu;
    if (!m_memory.tlbRead(index, vpn, pfn, mask, valid))
    {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
        return;
    }

    // Preserve low ASID bits in EntryHi.
    ctx->cop0_entryhi = (ctx->cop0_entryhi & 0x00000FFFu) | (vpn & 0xFFFFF000u);
    ctx->cop0_entrylo0 = (ctx->cop0_entrylo0 & ~0x03FFFFC2u) |
                         ((pfn & 0x000FFFFFu) << 6) |
                         (valid ? 0x2u : 0u);
    ctx->cop0_pagemask = mask & 0x01FFE000u;
}

void PS2Runtime::handleTLBWI(uint8_t *rdram, R5900Context *ctx)
{
    const uint32_t index = ctx->cop0_index & 0x3Fu;
    const uint32_t vpn = ctx->cop0_entryhi & 0xFFFFF000u;
    const uint32_t pfn = (ctx->cop0_entrylo0 >> 6) & 0x000FFFFFu;
    const uint32_t mask = ctx->cop0_pagemask & 0x01FFE000u;
    const bool valid = (ctx->cop0_entrylo0 & 0x2u) != 0u;

    if (!m_memory.tlbWrite(index, vpn, pfn, mask, valid))
    {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
    }
}

void PS2Runtime::handleTLBWR(uint8_t *rdram, R5900Context *ctx)
{
    const uint32_t entryCount = static_cast<uint32_t>(m_memory.tlbEntryCount());
    if (entryCount == 0)
    {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
        return;
    }

    const uint32_t wired = std::min(ctx->cop0_wired, entryCount - 1);
    uint32_t random = ctx->cop0_random % entryCount;
    if (random < wired)
    {
        random = wired;
    }

    const uint32_t vpn = ctx->cop0_entryhi & 0xFFFFF000u;
    const uint32_t pfn = (ctx->cop0_entrylo0 >> 6) & 0x000FFFFFu;
    const uint32_t mask = ctx->cop0_pagemask & 0x01FFE000u;
    const bool valid = (ctx->cop0_entrylo0 & 0x2u) != 0u;

    if (!m_memory.tlbWrite(random, vpn, pfn, mask, valid))
    {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
        return;
    }

    // Keep COP0 bookkeeping in sync with the selected slot.
    ctx->cop0_index = (ctx->cop0_index & ~0x3Fu) | (random & 0x3Fu);
    ctx->cop0_random = (random <= wired) ? (entryCount - 1) : (random - 1);
}

void PS2Runtime::handleTLBP(uint8_t *rdram, R5900Context *ctx)
{
    const int32_t index = m_memory.tlbProbe(ctx->cop0_entryhi & 0xFFFFF000u);
    if (index >= 0)
    {
        ctx->cop0_index = (ctx->cop0_index & ~0x8000003Fu) |
                          (static_cast<uint32_t>(index) & 0x3Fu);
    }
    else
    {
        // MIPS sets probe failure bit (P) in Index[31].
        ctx->cop0_index |= 0x80000000u;
    }
}

void PS2Runtime::clearLLBit(R5900Context *ctx)
{
    // LL/SC reservation is tracked separately from COP0 Status.
    ctx->llbit = 0;
    ctx->lladdr = 0;
}

uint32_t PS2Runtime::alignGuestHeapValue(uint32_t value, uint32_t alignment)
{
    if (alignment == 0)
    {
        return value;
    }

    const uint32_t mask = alignment - 1u;
    if (value > (std::numeric_limits<uint32_t>::max() - mask))
    {
        return std::numeric_limits<uint32_t>::max();
    }
    return (value + mask) & ~mask;
}

bool PS2Runtime::isGuestHeapAlignmentValid(uint32_t alignment)
{
    return alignment != 0u && (alignment & (alignment - 1u)) == 0u;
}

uint32_t PS2Runtime::normalizeGuestHeapAlignment(uint32_t alignment)
{
    if (!isGuestHeapAlignmentValid(alignment))
    {
        return kGuestHeapDefaultAlignment;
    }
    return std::max(alignment, kGuestHeapDefaultAlignment);
}

uint32_t PS2Runtime::clampGuestHeapBase(uint32_t guestBase) const
{
    uint32_t normalized = guestBase;
    if (normalized >= PS2_RAM_SIZE)
    {
        normalized &= PS2_RAM_MASK;
    }
    uint32_t hardLimit = std::min(kGuestHeapHardLimit, PS2_RAM_SIZE);
    const uint32_t floor = m_asyncCallbackStackFloor.load(std::memory_order_acquire);
    if (floor >= m_guestHeapSuggestedBase && floor < hardLimit)
    {
        hardLimit = floor;
    }
    return std::min(normalized, hardLimit);
}

uint32_t PS2Runtime::clampGuestHeapLimit(uint32_t guestLimit) const
{
    const uint32_t hardLimit = clampGuestHeapBase(kGuestHeapHardLimit);
    if (guestLimit == 0u || guestLimit > hardLimit)
    {
        return hardLimit;
    }
    return guestLimit;
}

void PS2Runtime::resetGuestHeapLocked(uint32_t guestBase, uint32_t guestLimit)
{
    uint32_t base = alignGuestHeapValue(clampGuestHeapBase(guestBase), kGuestHeapDefaultAlignment);
    uint32_t limit = clampGuestHeapLimit(guestLimit);
    if (base == 0u)
    {
        const uint32_t fallbackBase = (m_guestHeapSuggestedBase != 0u) ? m_guestHeapSuggestedBase : kGuestHeapDefaultBase;
        base = alignGuestHeapValue(clampGuestHeapBase(fallbackBase), kGuestHeapDefaultAlignment);
    }

    if (limit <= base)
    {
        base = alignGuestHeapValue(clampGuestHeapBase(m_guestHeapSuggestedBase), kGuestHeapDefaultAlignment);
        limit = clampGuestHeapLimit(0u);
    }

    if (limit <= base)
    {
        base = 0u;
        limit = 0u;
    }

    m_guestHeapBlocks.clear();
    if (limit > base)
    {
        m_guestHeapBlocks.push_back({base, limit - base, true});
    }

    m_guestHeapBase = base;
    m_guestHeapEnd = base;
    m_guestHeapLimit = limit;
    m_guestHeapConfigured = true;
}

void PS2Runtime::ensureGuestHeapInitializedLocked()
{
    if (m_guestHeapConfigured)
    {
        return;
    }

    const uint32_t suggested = (m_guestHeapSuggestedBase == 0u) ? kGuestHeapDefaultBase : m_guestHeapSuggestedBase;
    resetGuestHeapLocked(suggested, clampGuestHeapLimit(0u));
}

int32_t PS2Runtime::findGuestHeapBlockIndexLocked(uint32_t guestAddr) const
{
    const uint32_t normalizedAddr = guestAddr & PS2_RAM_MASK;
    for (size_t i = 0; i < m_guestHeapBlocks.size(); ++i)
    {
        const GuestHeapBlock &block = m_guestHeapBlocks[i];
        if (!block.free && block.addr == normalizedAddr)
        {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

uint32_t PS2Runtime::allocateGuestBlockLocked(uint32_t size, uint32_t alignment)
{
    if (size == 0u)
    {
        return 0u;
    }

    const uint32_t normalizedAlignment = normalizeGuestHeapAlignment(alignment);
    if (size > (std::numeric_limits<uint32_t>::max() - (kGuestHeapDefaultAlignment - 1u)))
    {
        return 0u;
    }

    const uint32_t allocSize = alignGuestHeapValue(size, kGuestHeapDefaultAlignment);
    if (allocSize == 0u)
    {
        return 0u;
    }

    for (size_t i = 0; i < m_guestHeapBlocks.size(); ++i)
    {
        const GuestHeapBlock block = m_guestHeapBlocks[i];
        if (!block.free)
        {
            continue;
        }

        const uint64_t blockStart = block.addr;
        const uint64_t blockEnd = blockStart + static_cast<uint64_t>(block.size);
        const uint32_t alignedAddr = alignGuestHeapValue(block.addr, normalizedAlignment);
        if (alignedAddr < block.addr)
        {
            continue;
        }

        const uint64_t alignedStart = alignedAddr;
        if (alignedStart > blockEnd)
        {
            continue;
        }

        const uint64_t allocEnd = alignedStart + static_cast<uint64_t>(allocSize);
        if (allocEnd > blockEnd)
        {
            continue;
        }

        const uint32_t prefixSize = static_cast<uint32_t>(alignedStart - blockStart);
        const uint32_t suffixSize = static_cast<uint32_t>(blockEnd - allocEnd);

        std::vector<GuestHeapBlock> replacement;
        replacement.reserve(3);
        if (prefixSize > 0u)
        {
            replacement.push_back({block.addr, prefixSize, true});
        }
        replacement.push_back({alignedAddr, allocSize, false});
        if (suffixSize > 0u)
        {
            replacement.push_back({static_cast<uint32_t>(allocEnd), suffixSize, true});
        }

        m_guestHeapBlocks.erase(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(i));
        m_guestHeapBlocks.insert(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(i),
                                 replacement.begin(),
                                 replacement.end());

        m_guestHeapEnd = std::max(m_guestHeapEnd, static_cast<uint32_t>(allocEnd));
        return alignedAddr;
    }

    return 0u;
}

void PS2Runtime::coalesceGuestHeapLocked()
{
    if (m_guestHeapBlocks.empty())
    {
        return;
    }

    size_t i = 1;
    while (i < m_guestHeapBlocks.size())
    {
        GuestHeapBlock &prev = m_guestHeapBlocks[i - 1];
        GuestHeapBlock &curr = m_guestHeapBlocks[i];
        const uint64_t prevEnd = static_cast<uint64_t>(prev.addr) + static_cast<uint64_t>(prev.size);
        if (prev.free && curr.free && prevEnd == curr.addr)
        {
            prev.size += curr.size;
            m_guestHeapBlocks.erase(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
}

void PS2Runtime::freeGuestBlockLocked(uint32_t guestAddr)
{
    const int32_t index = findGuestHeapBlockIndexLocked(guestAddr);
    if (index < 0)
    {
        return;
    }

    m_guestHeapBlocks[static_cast<size_t>(index)].free = true;
    coalesceGuestHeapLocked();
}

void PS2Runtime::configureGuestHeap(uint32_t guestBase, uint32_t guestLimit)
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    uint32_t normalizedBase = alignGuestHeapValue(clampGuestHeapBase(guestBase), kGuestHeapDefaultAlignment);
    if (normalizedBase == 0u)
    {
        normalizedBase = (m_guestHeapSuggestedBase != 0u) ? m_guestHeapSuggestedBase : kGuestHeapDefaultBase;
    }
    m_guestHeapSuggestedBase = normalizedBase;
    resetGuestHeapLocked(normalizedBase, guestLimit);
}

uint32_t PS2Runtime::guestMalloc(uint32_t size, uint32_t alignment)
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    ensureGuestHeapInitializedLocked();
    return allocateGuestBlockLocked(size, alignment);
}

uint32_t PS2Runtime::guestCalloc(uint32_t count, uint32_t size, uint32_t alignment)
{
    if (count == 0u || size == 0u)
    {
        return 0u;
    }
    if (count > (std::numeric_limits<uint32_t>::max() / size))
    {
        return 0u;
    }

    const uint32_t totalSize = count * size;
    const uint32_t guestAddr = guestMalloc(totalSize, alignment);
    if (guestAddr != 0u)
    {
        uint8_t *rdram = m_memory.getRDRAM();
        if (rdram)
        {
            uint32_t physAddr = guestAddr & PS2_RAM_MASK;
            if (physAddr + totalSize <= PS2_RAM_SIZE)
            {
                std::memset(rdram + physAddr, 0, totalSize);
                ps2TraceGuestRangeWrite(rdram, guestAddr, totalSize, "guestCalloc", nullptr);
            }
        }
    }

    return guestAddr;
}

uint32_t PS2Runtime::guestRealloc(uint32_t guestAddr, uint32_t newSize, uint32_t alignment)
{
    if (guestAddr == 0u)
    {
        return guestMalloc(newSize, alignment);
    }
    if (newSize == 0u)
    {
        guestFree(guestAddr);
        return 0u;
    }

    if (newSize > (std::numeric_limits<uint32_t>::max() - (kGuestHeapDefaultAlignment - 1u)))
    {
        return 0u;
    }

    const uint32_t normalizedAlignment = normalizeGuestHeapAlignment(alignment);
    const uint32_t requestedSize = alignGuestHeapValue(newSize, kGuestHeapDefaultAlignment);

    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    ensureGuestHeapInitializedLocked();

    const int32_t index = findGuestHeapBlockIndexLocked(guestAddr);
    if (index < 0)
    {
        return 0u;
    }

    const size_t blockIndex = static_cast<size_t>(index);
    const uint32_t oldAddr = m_guestHeapBlocks[blockIndex].addr;
    const uint32_t oldSize = m_guestHeapBlocks[blockIndex].size;

    if (requestedSize <= oldSize)
    {
        if (requestedSize < oldSize)
        {
            const uint32_t tailAddr = oldAddr + requestedSize;
            const uint32_t tailSize = oldSize - requestedSize;
            m_guestHeapBlocks[blockIndex].size = requestedSize;
            m_guestHeapBlocks.insert(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(blockIndex + 1u),
                                     GuestHeapBlock{tailAddr, tailSize, true});
            coalesceGuestHeapLocked();
        }
        return oldAddr;
    }

    if (blockIndex + 1u < m_guestHeapBlocks.size())
    {
        GuestHeapBlock &next = m_guestHeapBlocks[blockIndex + 1u];
        const uint64_t blockEnd = static_cast<uint64_t>(m_guestHeapBlocks[blockIndex].addr) +
                                  static_cast<uint64_t>(m_guestHeapBlocks[blockIndex].size);
        if (next.free && blockEnd == next.addr)
        {
            const uint64_t combined = static_cast<uint64_t>(m_guestHeapBlocks[blockIndex].size) +
                                      static_cast<uint64_t>(next.size);
            if (combined >= requestedSize)
            {
                const uint32_t extraNeeded = requestedSize - m_guestHeapBlocks[blockIndex].size;
                m_guestHeapBlocks[blockIndex].size = requestedSize;
                if (next.size == extraNeeded)
                {
                    m_guestHeapBlocks.erase(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(blockIndex + 1u));
                }
                else
                {
                    next.addr += extraNeeded;
                    next.size -= extraNeeded;
                }
                m_guestHeapEnd = std::max(m_guestHeapEnd, oldAddr + requestedSize);
                return oldAddr;
            }
        }
    }

    const uint32_t newAddr = allocateGuestBlockLocked(newSize, normalizedAlignment);
    if (newAddr == 0u)
    {
        return 0u;
    }

    uint8_t *rdram = m_memory.getRDRAM();
    if (rdram)
    {
        const uint32_t copyBytes = std::min(oldSize, newSize);
        uint32_t dstPhys = newAddr & PS2_RAM_MASK;
        uint32_t srcPhys = oldAddr & PS2_RAM_MASK;
        if (dstPhys + copyBytes <= PS2_RAM_SIZE && srcPhys + copyBytes <= PS2_RAM_SIZE)
        {
            std::memmove(rdram + dstPhys, rdram + srcPhys, copyBytes);
            ps2TraceGuestRangeWrite(rdram, newAddr, copyBytes, "guestRealloc", nullptr);
        }
    }

    freeGuestBlockLocked(oldAddr);
    return newAddr;
}

void PS2Runtime::guestFree(uint32_t guestAddr)
{
    if (guestAddr == 0u)
    {
        return;
    }

    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    ensureGuestHeapInitializedLocked();
    freeGuestBlockLocked(guestAddr);
}

uint32_t PS2Runtime::guestHeapBase() const
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    return m_guestHeapConfigured ? m_guestHeapBase : m_guestHeapSuggestedBase;
}

uint32_t PS2Runtime::guestHeapEnd() const
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    return m_guestHeapConfigured ? m_guestHeapEnd : m_guestHeapSuggestedBase;
}

uint32_t PS2Runtime::guestHeapLimit() const
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    return m_guestHeapConfigured ? m_guestHeapLimit : m_guestHeapSuggestedBase;
}

bool PS2Runtime::setAsyncCallbackStackArena(uint32_t base, uint32_t limit)
{
    if (base == 0u || base >= limit || limit > PS2_RAM_SIZE ||
        (base & 0xFu) != 0u || (limit & 0xFu) != 0u || limit - base < 32u)
    {
        return false;
    }
    const auto overlaps = [base, limit](uint64_t otherBase, uint64_t otherSize)
    {
        return otherSize != 0u && otherBase < limit &&
               static_cast<uint64_t>(base) < otherBase + otherSize;
    };
    std::scoped_lock lock(m_asyncCallbackStackMutex, m_guestHeapMutex);
    // The existing cursor starts at RAM end. Any lower value means a stack was
    // already reserved, or a smaller explicit arena was already selected. Never
    // invalidate a live/cached callback stack by reconfiguring its arena.
    if (m_asyncCallbackStackTop != PS2_RAM_SIZE)
    {
        return false;
    }
    for (const LoadedModule &module : m_loadedModules)
    {
        if (!module.active || (module.baseAddress >= 0x70000000u && module.baseAddress < 0x70004000u))
            continue;
        const uint32_t physical = module.baseAddress & PS2_RAM_MASK;
        if (overlaps(physical, module.size))
            return false;
    }
    if (m_guestHeapConfigured)
    {
        if (m_guestHeapLimit > m_guestHeapBase && overlaps(m_guestHeapBase, m_guestHeapLimit - m_guestHeapBase))
            return false;
    }
    else if (limit > m_guestHeapSuggestedBase && base < m_guestHeapSuggestedBase)
    {
        return false;
    }
    if (m_eeScheduler)
    {
        const GuestThread *main = m_eeScheduler->thread(EeScheduler::kMainThreadId);
        if (main && main->stack != 0u && overlaps(main->stack, main->stackSize))
            return false;
    }
    if (!m_guestHeapConfigured && base >= m_guestHeapSuggestedBase)
    {
        const uint32_t cappedLimit = std::min(kGuestHeapHardLimit, std::min(base, PS2_RAM_SIZE));
        if (m_guestHeapLimit > cappedLimit)
        {
            m_guestHeapLimit = cappedLimit;
        }
    }
    m_asyncCallbackStackFloor.store(base, std::memory_order_release);
    m_asyncCallbackStackTop = limit;
    return true;
}

uint32_t PS2Runtime::asyncCallbackStackFloor() const
{
    return m_asyncCallbackStackFloor.load(std::memory_order_acquire);
}

uint32_t PS2Runtime::reserveAsyncCallbackStack(uint32_t size, uint32_t alignment)
{
    if (size == 0u)
    {
        return 0u;
    }

    const uint32_t normalizedAlignment = normalizeGuestHeapAlignment(alignment);
    const uint32_t allocSize = alignGuestHeapValue(size, kGuestHeapDefaultAlignment);
    if (allocSize == 0u)
    {
        return 0u;
    }

    std::lock_guard<std::mutex> lock(m_asyncCallbackStackMutex);
    uint32_t top = m_asyncCallbackStackTop;
    if (top > PS2_RAM_SIZE)
    {
        top = PS2_RAM_SIZE;
    }
    top &= ~(kGuestHeapDefaultAlignment - 1u);

    if (top <= allocSize)
    {
        return 0u;
    }

    uint32_t base = top - allocSize;
    base &= ~(normalizedAlignment - 1u);
    const uint32_t floor = m_asyncCallbackStackFloor.load(std::memory_order_acquire);
    if (base < floor || base >= top)
    {
        return 0u;
    }

    m_asyncCallbackStackTop = base;
    return top - 0x10u;
}

uint8_t PS2Runtime::Load8(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    try
    {
        return m_memory.read8(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

uint16_t PS2Runtime::Load16(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    try
    {
        return m_memory.read16(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

uint32_t PS2Runtime::Load32(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    try
    {
        return m_memory.read32(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

uint64_t PS2Runtime::Load64(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    try
    {
        return m_memory.read64(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

__m128i PS2Runtime::Load128(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    try
    {
        return m_memory.read128(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return _mm_setzero_si128();
    }
}

void PS2Runtime::Store8(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, uint8_t value)
{
    ps2TraceGuestWrite(rdram, vaddr, 1u, value, 0u, "WRITE8", ctx);
    try
    {
        m_memory.write8(vaddr, value);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store16(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, uint16_t value)
{
    ps2TraceGuestWrite(rdram, vaddr, 2u, value, 0u, "WRITE16", ctx);
    try
    {
        m_memory.write16(vaddr, value);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store32(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, uint32_t value)
{
    ps2TraceGuestWrite(rdram, vaddr, 4u, value, 0u, "WRITE32", ctx);
    try
    {
        const bool traceArcadeRing = kTraceArcadeRingEnabled && vaddr == 0x70002350u;
        const uint32_t oldRingPtr = traceArcadeRing ? m_memory.read32(vaddr) : 0u;
        m_memory.write32(vaddr, value);
        if (traceArcadeRing)
        {
            static std::atomic<uint32_t> ringWrites{0u};
            if (ringWrites.fetch_add(1u) < 64u)
            {
                auto readField = [this](uint32_t base, uint32_t offset) -> uint32_t {
                    if (base == 0u || base >= PS2_RAM_SIZE)
                        return 0xffffffffu;
                    try { return m_memory.read32(base + offset); }
                    catch (...) { return 0xffffffffu; }
                };
                std::cerr << "[GT3-arcade-ring-write] pc=0x" << std::hex
                          << (ctx ? ctx->pc : 0u)
                          << " old=0x" << oldRingPtr << " new=0x" << value
                          << " f0=0x" << readField(value, 0u)
                          << " f8=0x" << readField(value, 8u)
                          << " f14=0x" << readField(value, 0x14u)
                          << " f18=0x" << readField(value, 0x18u)
                          << " f1c=0x" << readField(value, 0x1cu)
                          << std::dec << " thread="
                          << (m_eeScheduler ? m_eeScheduler->currentThreadId() : -1)
                          << std::endl;
            }
        }
        drainCompletedDmacHandlers(rdram);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store64(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, uint64_t value)
{
    ps2TraceGuestWrite(rdram, vaddr, 8u, value, 0u, "WRITE64", ctx);
    try
    {
        m_memory.write64(vaddr, value);
        drainCompletedDmacHandlers(rdram);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store128(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, __m128i value)
{
    alignas(16) uint64_t _parts[2];
    _mm_storeu_si128(reinterpret_cast<__m128i *>(_parts), value);
    ps2TraceGuestWrite(rdram, vaddr, 16u, _parts[0], _parts[1], "WRITE128", ctx);
    try
    {
        m_memory.write128(vaddr, value);
        drainCompletedDmacHandlers(rdram);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::kickGifDmaChainFromMMIO(uint8_t *rdram,
                                         R5900Context *ctx,
                                         uint32_t dPcrValue,
                                         uint32_t dStatValue,
                                         uint32_t tadr,
                                         uint32_t chcr)
{
    constexpr uint32_t D_PCR = 0x1000E020u;
    constexpr uint32_t D_STAT = 0x1000E010u;
    constexpr uint32_t GIF_TADR = 0x1000A030u;
    constexpr uint32_t GIF_CHCR = 0x1000A000u;

    ps2TraceGuestWrite(rdram, D_PCR, 4u, dPcrValue, 0u, "WRITE32", ctx);
    m_memory.writeIORegister(D_PCR, dPcrValue);
    ps2TraceGuestWrite(rdram, D_STAT, 4u, dStatValue, 0u, "WRITE32", ctx);
    m_memory.writeIORegister(D_STAT, dStatValue);
    ps2TraceGuestWrite(rdram, GIF_TADR, 4u, tadr, 0u, "WRITE32", ctx);
    m_memory.writeIORegister(GIF_TADR, tadr);
    ps2TraceGuestWrite(rdram, GIF_CHCR, 4u, chcr, 0u, "WRITE32", ctx);
    if (m_memory.tryProcessNativeGifImageUploadChain(m_gs, tadr, chcr))
    {
        drainCompletedDmacHandlers(rdram);
        return;
    }
    if (m_memory.tryProcessNativeGifPackedChain(m_gs, tadr, chcr))
    {
        drainCompletedDmacHandlers(rdram);
        return;
    }
    m_memory.writeIORegister(GIF_CHCR, chcr);
    m_memory.processPendingTransfers();
    drainCompletedDmacHandlers(rdram);
}

void PS2Runtime::requestStop()
{
    m_stopRequested.store(true, std::memory_order_relaxed);
    if (m_eeScheduler)
    {
        m_eeScheduler->requestStop();
    }
}

bool PS2Runtime::isStopRequested() const
{
    return m_stopRequested.load(std::memory_order_relaxed);
}

EeScheduler &PS2Runtime::eeScheduler()
{
    return *m_eeScheduler;
}

const EeScheduler &PS2Runtime::eeScheduler() const
{
    return *m_eeScheduler;
}

void PS2Runtime::postEeEvent(EeEvent event)
{
    m_eeScheduler->postEvent(event);
}

bool PS2Runtime::eeCheckpointDue(uint32_t cycles) noexcept
{
    const bool due = m_eeScheduler->checkpointDue(cycles);
    if (due)
    {
        t_guestDispatchUnwinding = true;
    }
    return due;
}

[[noreturn]] void PS2Runtime::eeWaitVSyncTicks(uint32_t ticks, uint32_t resumePc)
{
    const uint64_t currentTick = m_eeScheduler->currentVSyncTick();
    const uint64_t waitTicks = std::max<uint64_t>(1u, ticks);
    m_eeScheduler->waitVSync(currentTick + waitTicks - 1u,
                             0,
                             [resumePc](R5900Context &context)
                             {
                                 context.pc = resumePc;
                             });
}

void PS2Runtime::addEeExitHandler(int threadId, uint32_t function, uint32_t argument)
{
    std::lock_guard lock(m_eeKernelStateMutex);
    m_eeExitHandlers[threadId].push_back({function, argument});
}

std::vector<PS2Runtime::EeExitHandlerRegistration> PS2Runtime::takeEeExitHandlers(int threadId)
{
    std::lock_guard lock(m_eeKernelStateMutex);
    auto it = m_eeExitHandlers.find(threadId);
    if (it == m_eeExitHandlers.end())
    {
        return {};
    }
    auto handlers = std::move(it->second);
    m_eeExitHandlers.erase(it);
    return handlers;
}

void PS2Runtime::removeEeExitHandlers(int threadId)
{
    std::lock_guard lock(m_eeKernelStateMutex);
    m_eeExitHandlers.erase(threadId);
}

bool PS2Runtime::findEeSyscallOverride(uint32_t syscallNumber, uint32_t &handler) const
{
    std::lock_guard lock(m_eeKernelStateMutex);
    const auto it = m_eeSyscallOverrides.find(syscallNumber);
    if (it == m_eeSyscallOverrides.end())
    {
        return false;
    }
    handler = it->second;
    return true;
}

void PS2Runtime::setEeSyscallOverride(uint8_t *rdram, uint32_t syscallNumber, uint32_t handler)
{
    constexpr uint32_t kTableBase = 0x80011F80u & 0x1FFFFFFFu;
    constexpr uint32_t kMirrorLimit = 0x00080000u;
    const int64_t offset = static_cast<int64_t>(static_cast<int32_t>(syscallNumber)) * 4;
    const int64_t address = static_cast<int64_t>(kTableBase) + offset;

    std::lock_guard lock(m_eeKernelStateMutex);
    if (handler == 0u)
    {
        m_eeSyscallOverrides.erase(syscallNumber);
    }
    else
    {
        m_eeSyscallOverrides[syscallNumber] = handler;
    }
    if (!rdram || address < 0 || address + 4 > kMirrorLimit)
    {
        return;
    }
    const uint32_t guestAddress = static_cast<uint32_t>(address);
    std::memcpy(rdram + guestAddress, &handler, sizeof(handler));
    if (handler == 0u)
    {
        m_eeSyscallMirrorAddresses.erase(guestAddress);
    }
    else
    {
        m_eeSyscallMirrorAddresses.insert(guestAddress);
    }
}

void PS2Runtime::initializeEeKernelState(uint8_t *rdram)
{
    if (!rdram)
    {
        return;
    }
    constexpr uint32_t kTableGuestBase = 0x80011F80u;
    constexpr uint32_t kTableBase = kTableGuestBase & 0x1FFFFFFFu;
    constexpr uint32_t kMirrorLimit = 0x00080000u;
    constexpr uint32_t kProbeBase = 0x000002F0u;

    std::lock_guard lock(m_eeKernelStateMutex);
    for (const uint32_t address : m_eeSyscallMirrorAddresses)
    {
        const uint32_t zero = 0u;
        std::memcpy(rdram + address, &zero, sizeof(zero));
    }
    m_eeSyscallMirrorAddresses.clear();
    const uint32_t high = kTableGuestBase >> 16;
    const uint32_t low = kTableGuestBase & 0xFFFFu;
    std::memcpy(rdram + kProbeBase, &high, sizeof(high));
    std::memcpy(rdram + kProbeBase + 8u, &low, sizeof(low));
    m_eeSyscallMirrorAddresses.insert(kProbeBase);
    m_eeSyscallMirrorAddresses.insert(kProbeBase + 8u);

    for (const auto &[syscallNumber, handler] : m_eeSyscallOverrides)
    {
        const int64_t offset = static_cast<int64_t>(static_cast<int32_t>(syscallNumber)) * 4;
        const int64_t address = static_cast<int64_t>(kTableBase) + offset;
        if (address < 0 || address + 4 > kMirrorLimit)
        {
            continue;
        }
        const uint32_t guestAddress = static_cast<uint32_t>(address);
        std::memcpy(rdram + guestAddress, &handler, sizeof(handler));
        m_eeSyscallMirrorAddresses.insert(guestAddress);
    }
}

void PS2Runtime::HandleIntegerOverflow(R5900Context *ctx)
{
    raiseCop0Exception(ctx, EXCEPTION_INTEGER_OVERFLOW);
}

void PS2Runtime::run()
{
    m_stopRequested.store(false, std::memory_order_relaxed);
    ps2_stubs::resetSifState();
    resetIop();
    ps2_stubs::resetAudioStubState();
    ps2_stubs::resetMpegStubState();
    initializeEeKernelState(m_memory.getRDRAM());
    m_cpuContext.r[4] = _mm_setzero_si128();
    m_cpuContext.r[5] = _mm_setzero_si128();
    m_cpuContext.r[29] = _mm_set_epi64x(0, static_cast<int64_t>(PS2_RAM_SIZE - 0x10u));
    m_debugPc.store(m_cpuContext.pc, std::memory_order_relaxed);
    m_debugRa.store(static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[31], 0)), std::memory_order_relaxed);
    m_debugSp.store(static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[29], 0)), std::memory_order_relaxed);
    m_debugGp.store(static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[28], 0)), std::memory_order_relaxed);

    RUNTIME_LOG("Starting execution at address 0x" << std::hex << m_cpuContext.pc << std::dec);

    // A blank image to use as a framebuffer
    Image blank = GenImageColor(FB_WIDTH, FB_HEIGHT, BLANK);
    Texture2D frameTex = LoadTextureFromImage(blank);
    UnloadImage(blank);
    const bool isDiagnosticRunForFilter =
        (std::getenv("GT3_TEST_HIDDEN") != nullptr || std::getenv("GT3_TEST_SECONDS") != nullptr);
    const char *bilinearEnv = std::getenv("GT3_BILINEAR_FILTER");
    // 0 = Ultra Nitidez (Lanczos-2 + FidelityFX CAS), 1 = Suave (FXAA + Bicubic), 2 = Original (Pixel 1:1)
    int videoFilterMode = (bilinearEnv && std::strcmp(bilinearEnv, "0") == 0)
                              ? 2
                              : (bilinearEnv && std::strcmp(bilinearEnv, "1") == 0)
                                    ? 1
                                    : (bilinearEnv && std::strcmp(bilinearEnv, "2") == 0)
                                          ? 0
                                          : (isDiagnosticRunForFilter ? 2 : 0);
    SetTextureFilter(frameTex, videoFilterMode == 2 ? TEXTURE_FILTER_POINT : TEXTURE_FILTER_BILINEAR);

    static const char *kFxaaDeBlockFragShader = R"GLSL(
#version 330
in vec2 fragTexCoord;
in vec4 fragColor;
uniform sampler2D texture0;
uniform vec4 colDiffuse;
uniform vec2 uTexelSize;
out vec4 finalColor;

float luma(vec3 rgb)
{
    return dot(rgb, vec3(0.299, 0.587, 0.114));
}

void main()
{
    vec2 uv = fragTexCoord;
    vec3 rgbM  = texture(texture0, uv).rgb;
    vec3 rgbN  = texture(texture0, uv + vec2(0.0, -uTexelSize.y)).rgb;
    vec3 rgbS  = texture(texture0, uv + vec2(0.0,  uTexelSize.y)).rgb;

    // Smooth vertical line-doubling artifacts (256->448 nearest row duplication)
    // without blurring crisp 1-pixel horizontal lines.
    float dN = length(rgbM - rgbN);
    float dS = length(rgbM - rgbS);
    if (dN < 0.005 && dS > 0.015)
    {
        rgbM = mix(rgbM, rgbS, 0.25);
    }
    else if (dS < 0.005 && dN > 0.015)
    {
        rgbM = mix(rgbM, rgbN, 0.25);
    }

    vec3 rgbNW = texture(texture0, uv + vec2(-uTexelSize.x, -uTexelSize.y)).rgb;
    vec3 rgbNE = texture(texture0, uv + vec2( uTexelSize.x, -uTexelSize.y)).rgb;
    vec3 rgbSW = texture(texture0, uv + vec2(-uTexelSize.x,  uTexelSize.y)).rgb;
    vec3 rgbSE = texture(texture0, uv + vec2( uTexelSize.x,  uTexelSize.y)).rgb;

    float lumaNW = luma(rgbNW);
    float lumaNE = luma(rgbNE);
    float lumaSW = luma(rgbSW);
    float lumaSE = luma(rgbSE);
    float lumaM  = luma(rgbM);

    float lumaMin = min(lumaM, min(min(lumaNW, lumaNE), min(lumaSW, lumaSE)));
    float lumaMax = max(lumaM, max(max(lumaNW, lumaNE), max(lumaSW, lumaSE)));
    float lumaRange = lumaMax - lumaMin;

    if (lumaRange < max(0.0312, lumaMax * 0.125))
    {
        finalColor = vec4(rgbM, 1.0) * colDiffuse * fragColor;
        return;
    }

    vec2 dir;
    dir.x = -((lumaNW + lumaNE) - (lumaSW + lumaSE));
    dir.y =  ((lumaNW + lumaSW) - (lumaNE + lumaSE));

    float dirReduce = max((lumaNW + lumaNE + lumaSW + lumaSE) * (0.25 * (1.0 / 8.0)), 1.0 / 128.0);
    float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);
    dir = clamp(dir * rcpDirMin, vec2(-8.0), vec2(8.0)) * uTexelSize;

    vec3 rgbA = 0.5 * (
        texture(texture0, uv + dir * (1.0 / 3.0 - 0.5)).rgb +
        texture(texture0, uv + dir * (2.0 / 3.0 - 0.5)).rgb);
    vec3 rgbB = rgbA * 0.5 + 0.25 * (
        texture(texture0, uv + dir * -0.5).rgb +
        texture(texture0, uv + dir *  0.5).rgb);

    float lumaB = luma(rgbB);
    vec3 outRgb = (lumaB < lumaMin || lumaB > lumaMax) ? rgbA : rgbB;
    finalColor = vec4(clamp(outRgb, 0.0, 1.0), 1.0) * colDiffuse * fragColor;
}
)GLSL";

    static const char *kBicubicUpscaleFragShader = R"GLSL(
#version 330
in vec2 fragTexCoord;
in vec4 fragColor;
uniform sampler2D texture0;
uniform vec4 colDiffuse;
uniform vec2 uTexSize;
uniform vec2 uTexelSize;
out vec4 finalColor;

vec4 cubicWeights(float x)
{
    float x2 = x * x;
    float x3 = x2 * x;
    // Catmull-Rom spline (B=0, C=0.5)
    return vec4(
        -0.5 * x3 + x2 - 0.5 * x,
         1.5 * x3 - 2.5 * x2 + 1.0,
        -1.5 * x3 + 2.0 * x2 + 0.5 * x,
         0.5 * x3 - 0.5 * x2
    );
}

void main()
{
    vec2 texPos = fragTexCoord * uTexSize - 0.5;
    vec2 f = fract(texPos);
    vec2 base = (floor(texPos) + 0.5) * uTexelSize;

    vec4 wx = cubicWeights(f.x);
    vec4 wy = cubicWeights(f.y);

    vec3 sum = vec3(0.0);
    vec3 mn2 = vec3(1e9);
    vec3 mx2 = vec3(-1e9);

    for (int j = -1; j <= 2; ++j)
    {
        float wj = wy[j + 1];
        vec3 rowSum = vec3(0.0);
        for (int i = -1; i <= 2; ++i)
        {
            vec3 s = texture(texture0, base + vec2(float(i), float(j)) * uTexelSize).rgb;
            rowSum += s * wx[i + 1];
            if ((i == 0 || i == 1) && (j == 0 || j == 1))
            {
                mn2 = min(mn2, s);
                mx2 = max(mx2, s);
            }
        }
        sum += rowSum * wj;
    }

    // Anti-ringing clamp to the 2x2 neighborhood keeps edges silky smooth
    // with zero halos around HUD text or specular highlights.
    vec3 cubicRgb = clamp(sum, mn2, mx2);

    // Subtle local detail clarity after bicubic smoothing.
    vec3 n = texture(texture0, fragTexCoord + vec2(0.0, -uTexelSize.y)).rgb;
    vec3 s = texture(texture0, fragTexCoord + vec2(0.0,  uTexelSize.y)).rgb;
    vec3 w = texture(texture0, fragTexCoord + vec2(-uTexelSize.x, 0.0)).rgb;
    vec3 e = texture(texture0, fragTexCoord + vec2( uTexelSize.x, 0.0)).rgb;
    vec3 localAvg = 0.25 * (n + s + w + e);
    vec3 outRgb = clamp(cubicRgb + (cubicRgb - localAvg) * 0.20, mn2, mx2);

    finalColor = vec4(clamp(outRgb, 0.0, 1.0), 1.0) * colDiffuse * fragColor;
}
)GLSL";

    // Pass 1 for 2D menus / Hub (Remaster 4K): Edge-Directed Reconstruction (EASU/NEDI-style)
    // operating directly on the true PS2 framebuffer grid (640x256 / 640x448) -> 2560x2048.
    // Reconstructs smooth diagonals & curves on italic text, arcs, icons, and 3D showroom cars
    // while keeping background .PSS videos natural and artifact-free.
    static const char *kCrispMenuUpscaleFragShader = R"GLSL(
#version 330
in vec2 fragTexCoord;
in vec4 fragColor;
uniform sampler2D texture0;
uniform vec4 colDiffuse;
uniform vec2 uTexSize;
uniform vec2 uTexelSize;
uniform vec2 uActiveSize;
uniform float uSourceHeight;
out vec4 finalColor;

float luma(vec3 c)
{
    return dot(c, vec3(0.299, 0.587, 0.114));
}

vec4 cubicWeights(float x)
{
    float x2 = x * x;
    float x3 = x2 * x;
    // Mitchell-Netravali spline (B=1/3, C=1/3): cinema-grade smooth bicubic with non-negative
    // weights that never blows out MPEG-2 macroblocks or low-bit-depth PS2 gradients!
    return vec4(
        (-7.0 * x3 + 15.0 * x2 - 9.0 * x + 1.0) / 18.0,
        (21.0 * x3 - 36.0 * x2 + 16.0) / 18.0,
        (-21.0 * x3 + 27.0 * x2 + 9.0 * x + 1.0) / 18.0,
        (7.0 * x3 - 6.0 * x2) / 18.0
    );
}

int mapSourceY(int sy, int activeH, int srcH)
{
    return (srcH < activeH) ? ((sy * activeH + srcH - 1) / srcH) : sy;
}

vec3 fetchSource(int sx, int sy, int maxX, int maxY, int activeH, int srcH)
{
    int cx = clamp(sx, 0, maxX);
    int cy = clamp(sy, 0, maxY);
    int ty = clamp(mapSourceY(cy, activeH, srcH), 0, activeH - 1);
    return texelFetch(texture0, ivec2(cx, ty), 0).rgb;
}

// Gentle edge-aligned diagonal interpolation (eliminates 640x256 stair-steps without harsh facets)
vec3 edgeDirectedInterp(vec3 a, vec3 b, vec3 c, vec3 d, vec2 f, vec3 cubicRgb)
{
    float diffAD = length(a - d);
    float diffBC = length(b - c);
    float maxDiff = max(max(length(a - b), length(c - d)), max(length(a - c), length(b - d)));

    if (maxDiff < 0.055)
        return cubicRgb;

    float diagBalance = abs(diffAD - diffBC) / (diffAD + diffBC + 0.001);
    if (diagBalance < 0.22)
        return cubicRgb;

    vec3 diagRgb;
    if (diffAD < diffBC)
    {
        float t = f.x - f.y;
        vec3 along = mix(a, d, 0.5 * (f.x + f.y));
        diagRgb = (t >= 0.0) ? mix(along, b, smoothstep(0.0, 0.95, t))
                             : mix(along, c, smoothstep(0.0, 0.95, -t));
    }
    else
    {
        float t = (f.x + f.y) - 1.0;
        vec3 along = mix(c, b, 0.5 * (f.x + (1.0 - f.y)));
        diagRgb = (t >= 0.0) ? mix(along, d, smoothstep(0.0, 0.95, t))
                             : mix(along, a, smoothstep(0.0, 0.95, -t));
    }

    float blend = clamp((diagBalance - 0.22) * 1.15, 0.0, 0.72) * smoothstep(0.055, 0.18, maxDiff);
    return mix(cubicRgb, diagRgb, blend);
}

void main()
{
    int activeW = max(1, int(uActiveSize.x + 0.5));
    int activeH = max(1, int(uActiveSize.y + 0.5));
    int srcH = (uSourceHeight > 1.0) ? max(1, int(uSourceHeight + 0.5)) : activeH;

    vec2 rawPos = fragTexCoord * uTexSize;
    vec2 texPos = vec2(rawPos.x, rawPos.y * (float(srcH) / float(activeH))) - vec2(0.5);
    ivec2 baseI = ivec2(floor(texPos));
    vec2 f = fract(texPos);
    int maxX = activeW - 1;
    int maxY = srcH - 1;

    vec3 p[16];
    for (int j = 0; j < 4; ++j)
    {
        int sy = baseI.y + (j - 1);
        for (int i = 0; i < 4; ++i)
        {
            int sx = baseI.x + (i - 1);
            p[j * 4 + i] = fetchSource(sx, sy, maxX, maxY, activeH, srcH);
        }
    }

    vec4 wx = cubicWeights(f.x);
    vec4 wy = cubicWeights(f.y);

    vec3 sum = vec3(0.0);
    for (int j = 0; j < 4; ++j)
    {
        vec3 rowCubic = p[j * 4 + 0] * wx.x + p[j * 4 + 1] * wx.y + p[j * 4 + 2] * wx.z + p[j * 4 + 3] * wx.w;
        sum += rowCubic * wy[j];
    }

    vec3 a = p[5];
    vec3 b = p[6];
    vec3 c = p[9];
    vec3 d = p[10];
    vec3 mn2 = min(min(a, b), min(c, d));
    vec3 mx2 = max(max(a, b), max(c, d));

    vec3 cubicRgb = clamp(sum, mn2, mx2);
    vec3 outRgb = clamp(edgeDirectedInterp(a, b, c, d, f, cubicRgb), mn2, mx2);

    finalColor = vec4(clamp(outRgb, 0.0, 1.0), 1.0) * colDiffuse * fragColor;
}
)GLSL";

    // Pass 2 for 2D menus & cinematics: Clean 4K Cinema FXAA (melts jagged stair-steps without
    // harsh sharpening or contrast clipping that would blow out MPEG-2 compression blocks).
    static const char *kMenuHdAaCasFragShader = R"GLSL(
#version 330
in vec2 fragTexCoord;
in vec4 fragColor;
uniform sampler2D texture0;
uniform vec4 colDiffuse;
uniform vec2 uTexelSize;
uniform vec2 uStepScale;
out vec4 finalColor;

float luma(vec3 rgb)
{
    return dot(rgb, vec3(0.299, 0.587, 0.114));
}

void main()
{
    vec2 uv = fragTexCoord;
    vec3 rgbM = texture(texture0, uv).rgb;

    vec2 stepOff = uTexelSize * uStepScale;
    vec3 rgbNW = texture(texture0, uv + vec2(-stepOff.x, -stepOff.y)).rgb;
    vec3 rgbNE = texture(texture0, uv + vec2( stepOff.x, -stepOff.y)).rgb;
    vec3 rgbSW = texture(texture0, uv + vec2(-stepOff.x,  stepOff.y)).rgb;
    vec3 rgbSE = texture(texture0, uv + vec2( stepOff.x,  stepOff.y)).rgb;

    float lumaNW = luma(rgbNW);
    float lumaNE = luma(rgbNE);
    float lumaSW = luma(rgbSW);
    float lumaSE = luma(rgbSE);
    float lumaM  = luma(rgbM);

    float lumaMin = min(lumaM, min(min(lumaNW, lumaNE), min(lumaSW, lumaSE)));
    float lumaMax = max(lumaM, max(max(lumaNW, lumaNE), max(lumaSW, lumaSE)));
    float lumaRange = lumaMax - lumaMin;

    vec3 aaRgb = rgbM;
    if (lumaRange >= max(0.0312, lumaMax * 0.08))
    {
        vec2 dir;
        dir.x = -((lumaNW + lumaNE) - (lumaSW + lumaSE));
        dir.y =  ((lumaNW + lumaSW) - (lumaNE + lumaSE));

        float dirReduce = max((lumaNW + lumaNE + lumaSW + lumaSE) * (0.25 * (1.0 / 8.0)), 1.0 / 128.0);
        float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);
        dir = clamp(dir * rcpDirMin, vec2(-16.0), vec2(16.0)) * uTexelSize;

        vec3 rgbA = 0.5 * (
            texture(texture0, uv + dir * (1.0 / 3.0 - 0.5)).rgb +
            texture(texture0, uv + dir * (2.0 / 3.0 - 0.5)).rgb);
        vec3 rgbB = rgbA * 0.5 + 0.25 * (
            texture(texture0, uv + dir * -0.5).rgb +
            texture(texture0, uv + dir *  0.5).rgb);

        float lumaB = luma(rgbB);
        aaRgb = (lumaB < lumaMin || lumaB > lumaMax) ? rgbA : rgbB;
    }

    finalColor = vec4(clamp(aaRgb, 0.0, 1.0), 1.0) * colDiffuse * fragColor;
}
)GLSL";

    // Post-process pass for GPU 4K 3D races: Clean FXAA smoothing alpha-tested foliage/fences/curbs
    // without over-sharpening or clipping highlights!
    static const char *kGpuHdRemasterFragShader = R"GLSL(
#version 330
in vec2 fragTexCoord;
in vec4 fragColor;
uniform sampler2D texture0;
uniform vec4 colDiffuse;
uniform vec2 uTexelSize;
out vec4 finalColor;

float luma(vec3 rgb)
{
    return dot(rgb, vec3(0.299, 0.587, 0.114));
}

void main()
{
    vec2 uv = fragTexCoord;
    vec3 rgbM  = texture(texture0, uv).rgb;
    vec3 rgbNW = texture(texture0, uv + vec2(-uTexelSize.x, -uTexelSize.y)).rgb;
    vec3 rgbNE = texture(texture0, uv + vec2( uTexelSize.x, -uTexelSize.y)).rgb;
    vec3 rgbSW = texture(texture0, uv + vec2(-uTexelSize.x,  uTexelSize.y)).rgb;
    vec3 rgbSE = texture(texture0, uv + vec2( uTexelSize.x,  uTexelSize.y)).rgb;

    float lumaNW = luma(rgbNW);
    float lumaNE = luma(rgbNE);
    float lumaSW = luma(rgbSW);
    float lumaSE = luma(rgbSE);
    float lumaM  = luma(rgbM);

    float lumaMin = min(lumaM, min(min(lumaNW, lumaNE), min(lumaSW, lumaSE)));
    float lumaMax = max(lumaM, max(max(lumaNW, lumaNE), max(lumaSW, lumaSE)));
    float lumaRange = lumaMax - lumaMin;

    vec3 outRgb = rgbM;
    if (lumaRange >= max(0.0312, lumaMax * 0.08))
    {
        vec2 dir;
        dir.x = -((lumaNW + lumaNE) - (lumaSW + lumaSE));
        dir.y =  ((lumaNW + lumaSW) - (lumaNE + lumaSE));

        float dirReduce = max((lumaNW + lumaNE + lumaSW + lumaSE) * (0.25 * (1.0 / 8.0)), 1.0 / 128.0);
        float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);
        dir = clamp(dir * rcpDirMin, vec2(-8.0), vec2(8.0)) * uTexelSize;

        vec3 rgbA = 0.5 * (
            texture(texture0, uv + dir * (1.0 / 3.0 - 0.5)).rgb +
            texture(texture0, uv + dir * (2.0 / 3.0 - 0.5)).rgb);
        vec3 rgbB = rgbA * 0.5 + 0.25 * (
            texture(texture0, uv + dir * -0.5).rgb +
            texture(texture0, uv + dir *  0.5).rgb);

        float lumaB = luma(rgbB);
        outRgb = (lumaB < lumaMin || lumaB > lumaMax) ? rgbA : rgbB;
    }

    finalColor = vec4(clamp(outRgb, 0.0, 1.0), 1.0) * colDiffuse * fragColor;
}
)GLSL";

    RenderTexture2D fxaaTarget = LoadRenderTexture(FB_WIDTH, FB_HEIGHT);
    const bool fxaaTargetReady = (fxaaTarget.id != 0u);
    if (fxaaTargetReady)
    {
        SetTextureFilter(fxaaTarget.texture, TEXTURE_FILTER_BILINEAR);
        SetTextureWrap(fxaaTarget.texture, TEXTURE_WRAP_CLAMP);
    }

    Shader fxaaShader = LoadShaderFromMemory(nullptr, kFxaaDeBlockFragShader);
    const bool fxaaShaderReady = IsShaderValid(fxaaShader);
    if (fxaaShaderReady)
    {
        const float texelSize[2] = {1.0f / static_cast<float>(FB_WIDTH), 1.0f / static_cast<float>(FB_HEIGHT)};
        const int loc = GetShaderLocation(fxaaShader, "uTexelSize");
        if (loc >= 0)
            SetShaderValue(fxaaShader, loc, texelSize, SHADER_UNIFORM_VEC2);
    }

    Shader bicubicShader = LoadShaderFromMemory(nullptr, kBicubicUpscaleFragShader);
    const bool bicubicShaderReady = IsShaderValid(bicubicShader);
    if (bicubicShaderReady)
    {
        const float texSize[2] = {static_cast<float>(FB_WIDTH), static_cast<float>(FB_HEIGHT)};
        const float texelSize[2] = {1.0f / static_cast<float>(FB_WIDTH), 1.0f / static_cast<float>(FB_HEIGHT)};
        const int sizeLoc = GetShaderLocation(bicubicShader, "uTexSize");
        const int texelLoc = GetShaderLocation(bicubicShader, "uTexelSize");
        if (sizeLoc >= 0)
            SetShaderValue(bicubicShader, sizeLoc, texSize, SHADER_UNIFORM_VEC2);
        if (texelLoc >= 0)
            SetShaderValue(bicubicShader, texelLoc, texelSize, SHADER_UNIFORM_VEC2);
    }

    Shader crispMenuShader = LoadShaderFromMemory(nullptr, kCrispMenuUpscaleFragShader);
    const bool crispMenuShaderReady = IsShaderValid(crispMenuShader);
    const int crispActiveSizeLoc = crispMenuShaderReady ? GetShaderLocation(crispMenuShader, "uActiveSize") : -1;
    const int crispSourceHeightLoc = crispMenuShaderReady ? GetShaderLocation(crispMenuShader, "uSourceHeight") : -1;
    if (crispMenuShaderReady)
    {
        const float texSize[2] = {static_cast<float>(FB_WIDTH), static_cast<float>(FB_HEIGHT)};
        const float texelSize[2] = {1.0f / static_cast<float>(FB_WIDTH), 1.0f / static_cast<float>(FB_HEIGHT)};
        const float defaultSrcH = static_cast<float>(DEFAULT_DISPLAY_HEIGHT);
        const int sizeLoc = GetShaderLocation(crispMenuShader, "uTexSize");
        const int texelLoc = GetShaderLocation(crispMenuShader, "uTexelSize");
        if (sizeLoc >= 0)
            SetShaderValue(crispMenuShader, sizeLoc, texSize, SHADER_UNIFORM_VEC2);
        if (texelLoc >= 0)
            SetShaderValue(crispMenuShader, texelLoc, texelSize, SHADER_UNIFORM_VEC2);
        if (crispActiveSizeLoc >= 0)
            SetShaderValue(crispMenuShader, crispActiveSizeLoc, texSize, SHADER_UNIFORM_VEC2);
        if (crispSourceHeightLoc >= 0)
            SetShaderValue(crispMenuShader, crispSourceHeightLoc, &defaultSrcH, SHADER_UNIFORM_FLOAT);
    }
    const bool ultraHdReady = fxaaTargetReady && fxaaShaderReady && bicubicShaderReady;

    Shader gpuHdShader = LoadShaderFromMemory(nullptr, kGpuHdRemasterFragShader);
    const bool gpuHdShaderReady = IsShaderValid(gpuHdShader);
    const int gpuHdTexelLoc = gpuHdShaderReady ? GetShaderLocation(gpuHdShader, "uTexelSize") : -1;

    static constexpr int kHdMenuScale = 4;
    RenderTexture2D hdMenuTarget = isDiagnosticRunForFilter
                                       ? RenderTexture2D{}
                                       : LoadRenderTexture(FB_WIDTH * kHdMenuScale, FB_HEIGHT * kHdMenuScale);
    const bool hdMenuTargetReady = (hdMenuTarget.id != 0u);
    if (hdMenuTargetReady)
    {
        SetTextureFilter(hdMenuTarget.texture, TEXTURE_FILTER_BILINEAR);
        SetTextureWrap(hdMenuTarget.texture, TEXTURE_WRAP_CLAMP);
    }
    Shader menuHdAaShader = LoadShaderFromMemory(nullptr, kMenuHdAaCasFragShader);
    const bool menuHdAaShaderReady = IsShaderValid(menuHdAaShader);
    const int menuHdStepScaleLoc = menuHdAaShaderReady ? GetShaderLocation(menuHdAaShader, "uStepScale") : -1;
    if (menuHdAaShaderReady)
    {
        const float hdTexelSize[2] = {
            1.0f / static_cast<float>(FB_WIDTH * kHdMenuScale),
            1.0f / static_cast<float>(FB_HEIGHT * kHdMenuScale)};
        const int loc = GetShaderLocation(menuHdAaShader, "uTexelSize");
        if (loc >= 0)
            SetShaderValue(menuHdAaShader, loc, hdTexelSize, SHADER_UNIFORM_VEC2);
        const float defaultStep[2] = {1.5f, 1.5f};
        if (menuHdStepScaleLoc >= 0)
            SetShaderValue(menuHdAaShader, menuHdStepScaleLoc, defaultStep, SHADER_UNIFORM_VEC2);
    }
    const bool menuHd2PassReady = crispMenuShaderReady && hdMenuTargetReady && menuHdAaShaderReady;

#if defined(_WIN32)
    gs_gpu::GSGlRenderer gpuRenderer;
    gpuRenderer.setRemasterCallbacks(
        [](const char *path, std::vector<uint8_t> &outRgba, int &outW, int &outH) -> bool
        {
            Image img = LoadImage(path);
            if (!img.data || img.width <= 0 || img.height <= 0)
                return false;
            ImageFormat(&img, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
            const size_t bytes = static_cast<size_t>(img.width) * static_cast<size_t>(img.height) * 4u;
            outRgba.assign(static_cast<const uint8_t *>(img.data), static_cast<const uint8_t *>(img.data) + bytes);
            outW = img.width;
            outH = img.height;
            UnloadImage(img);
            return true;
        },
        [](const char *path, const uint8_t *rgba, int w, int h)
        {
            if (!rgba || w <= 0 || h <= 0)
                return;
            Image img{};
            img.data = const_cast<uint8_t *>(rgba);
            img.width = w;
            img.height = h;
            img.mipmaps = 1;
            img.format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8;
            ExportImage(img, path);
        });
    const char *gpuEnv = std::getenv("GT3_GPU_RENDER");
    const bool wantGpuRender = gpuEnv ? (std::strcmp(gpuEnv, "0") != 0) : !isDiagnosticRunForFilter;
    int gpuScale = 3; // Default 3x HD (1920x1344 MSAA 4x + AF 16x): 3.5x faster fill-rate than 4x MSAA 8x!
    if (const char *scaleEnv = std::getenv("GT3_GPU_SCALE"))
    {
        const int parsed = std::atoi(scaleEnv);
        if (parsed >= 1 && parsed <= 4)
            gpuScale = parsed;
    }
    const bool gpuRendererReady = wantGpuRender && gpuRenderer.init(gpuScale);
    gs_gpu::GpuFrameBridge::instance().setScaleFactor(gpuScale);
    gs_gpu::GpuFrameBridge::instance().setMenuGpuEnabled(videoFilterMode == 0);
    gs_gpu::GpuFrameBridge::instance().setEnabled(gpuRendererReady);
    uint64_t lastRenderedGpuSeq = 0u;
    bool gpuHasRenderedFrame = false;
    gs_gpu::GpuSceneFrame activeGpuFrame{};
#endif

    std::ofstream diagnosticGsTrace;
    uint64_t diagnosticGsSequence = 0;
    if (const char *path = std::getenv("GT3_TEST_GS_TRACE"))
    {
        diagnosticGsTrace.open(path);
        diagnosticGsTrace << "seq,kind,reg,value,gif_size,gif_nloop,gif_flg,gif_nreg,frame_fbp,frame_fbw,frame_psm,texture_tbp,texture_psm,transfer_width,transfer_height,transfer_psm,vertices,vsync,prim,ctxt,xmin,xmax,ymin,ymax,display_fbp,source_fbp,sbp,dbp,dbw,dsax,dsay,trxdir\n";
        m_gs.clearDebugHistory();
        m_gs.setDebugHistoryPaused(false);
    }
    const auto drainGsTrace = [&]()
    {
        if (!diagnosticGsTrace.is_open()) return;
        for (const auto &event : m_gs.getDebugHistory())
        {
            if (event.seq <= diagnosticGsSequence) continue;
            diagnosticGsTrace << event.seq << ',' << static_cast<unsigned>(event.kind) << ','
                << static_cast<unsigned>(event.reg) << ',' << event.regValue << ','
                << event.gifSizeBytes << ',' << event.gifNloop << ',' << static_cast<unsigned>(event.gifFlg) << ','
                << static_cast<unsigned>(event.gifNreg) << ','
                << event.frame.fbp << ',' << event.frame.fbw << ',' << static_cast<unsigned>(event.frame.psm) << ','
                << event.tex0.tbp0 << ',' << static_cast<unsigned>(event.tex0.psm) << ','
                << event.trxreg.rrw << ',' << event.trxreg.rrh << ',' << static_cast<unsigned>(event.bitbltbuf.dpsm) << ','
                << event.vertexCount << ',' << event.vsyncTick << ',' << static_cast<unsigned>(event.prim.type) << ','
                << static_cast<unsigned>(event.prim.ctxt) << ',' << event.xMin << ',' << event.xMax << ','
                << event.yMin << ',' << event.yMax << ',' << event.displayFbp << ',' << event.sourceFbp << ','
                << event.bitbltbuf.sbp << ',' << event.bitbltbuf.dbp << ',' << static_cast<unsigned>(event.bitbltbuf.dbw) << ','
                << event.trxpos.dsax << ',' << event.trxpos.dsay << ',' << event.trxdir << '\n';
            diagnosticGsSequence = event.seq;
        }
    };
    std::atomic<bool> gameThreadFinished{false};

    std::thread gameThread([&]()
                           {
        ThreadNaming::SetCurrentThreadName("GameThread");
        try
        {
            m_eeScheduler->reset(m_memory.getRDRAM(), m_cpuContext);
            m_eeScheduler->run();
            uint32_t pc = m_debugPc.load(std::memory_order_relaxed);
            RUNTIME_LOG("Game thread returned. PC=0x" << std::hex << pc
                      << " RA=0x" << static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[31], 0)) << std::dec << std::endl);
        }
        catch (const std::exception &e)
        {
            std::cerr << "Error during program execution: " << e.what() << std::endl;
            if (const char *crashLogPath = std::getenv("GT3_CRASH_LOG"))
            {
                std::ofstream crashFile(crashLogPath, std::ios::app);
                if (crashFile)
                    crashFile << "[GAME-THREAD-EXCEPTION] " << e.what()
                              << " pc=0x" << std::hex << m_debugPc.load() << " ra=0x" << m_debugRa.load() << std::dec << std::endl;
            }
        }
        catch (...)
        {
            std::cerr << "Error during program execution: unknown exception" << std::endl;
            if (const char *crashLogPath = std::getenv("GT3_CRASH_LOG"))
            {
                std::ofstream crashFile(crashLogPath, std::ios::app);
                if (crashFile)
                    crashFile << "[GAME-THREAD-EXCEPTION] unknown"
                              << " pc=0x" << std::hex << m_debugPc.load() << " ra=0x" << m_debugRa.load() << std::dec << std::endl;
            }
        }
        gameThreadFinished.store(true, std::memory_order_release); });

    struct GameThreadGuard
    {
        std::thread &t;
        PS2Runtime &rt;
        ~GameThreadGuard()
        {
            rt.requestStop();
            if (t.joinable())
            {
                t.join();
            }
        }
    } gameThreadGuard{gameThread, *this};

    const auto diagnosticStart = std::chrono::steady_clock::now();
    const char *diagnosticLimitEnv = std::getenv("GT3_TEST_SECONDS");
    const double diagnosticLimit = diagnosticLimitEnv ? std::atof(diagnosticLimitEnv) : 0.0;
    const bool diagnosticFast = diagnosticLimit > 0.0 && std::getenv("GT3_TEST_FAST") != nullptr;
    const char *diagnosticStopSceneEnv = diagnosticLimit > 0.0 ? std::getenv("GT3_TEST_STOP_SCENE") : nullptr;
    const uint32_t diagnosticStopScene = diagnosticStopSceneEnv
        ? static_cast<uint32_t>(std::strtoul(diagnosticStopSceneEnv, nullptr, 0)) : 0u;
    const char *diagnosticStopDelayEnv = diagnosticStopScene ? std::getenv("GT3_TEST_STOP_SCENE_DELAY") : nullptr;
    const double diagnosticStopDelay = diagnosticStopDelayEnv ? std::max(0.0, std::atof(diagnosticStopDelayEnv)) : 3.0;
    double diagnosticStopSceneStartedAt = -1.0;
    double diagnosticIntervalSceneStartedAt = -1.0;
    // Parada deterministica opcional: em vez de segundos de relogio, captura apos N
    // ticks de VSync guest contados a partir da chegada na cena (GT3_TEST_STOP_SCENE_VSYNC).
    const char *diagnosticStopVsyncEnv = diagnosticStopScene ? std::getenv("GT3_TEST_STOP_SCENE_VSYNC") : nullptr;
    const uint64_t diagnosticStopVsync = diagnosticStopVsyncEnv
        ? static_cast<uint64_t>(std::strtoull(diagnosticStopVsyncEnv, nullptr, 0)) : 0u;
    uint64_t diagnosticStopSceneVsyncStart = 0u;
    const char *quickStartEnv = std::getenv("GT3_ARCADE_QUICK_START");
    const bool quickStart = quickStartEnv && std::strcmp(quickStartEnv, "1") == 0;
    bool playerHasControl = false;
    const bool diagnosticPad = quickStart || (diagnosticLimit > 0.0 &&
        (std::getenv("GT3_TEST_PAD") != nullptr || std::getenv("GT3_AUTO_TRANSITION_RACE") != nullptr));
    const char *diagnosticPadHoldEnv = diagnosticPad ? std::getenv("GT3_TEST_PAD_HOLD") : nullptr;
    const char *diagnosticPadConfirmAtEnv = diagnosticPad ? std::getenv("GT3_TEST_PAD_CONFIRM_AT") : nullptr;
    const double diagnosticPadConfirmAt = diagnosticPadConfirmAtEnv ? std::atof(diagnosticPadConfirmAtEnv) : 0.0;
    const char *diagnosticPadStartAtEnv = diagnosticPad ? std::getenv("GT3_TEST_PAD_START_AT") : nullptr;
    const double diagnosticPadStartAt = diagnosticPadStartAtEnv ? std::atof(diagnosticPadStartAtEnv) : 0.0;
    const char *diagnosticPadConfirmRepeatEnv = diagnosticPad ? std::getenv("GT3_TEST_PAD_CONFIRM_REPEAT") : nullptr;
    const double diagnosticPadConfirmRepeat = diagnosticPadConfirmRepeatEnv ? std::atof(diagnosticPadConfirmRepeatEnv) : 0.0;
    const char *diagnosticPadConfirmSceneEnv = diagnosticPad ? std::getenv("GT3_TEST_PAD_CONFIRM_SCENE") : nullptr;
    const bool diagnosticPadBootSequence = diagnosticPad &&
        std::getenv("GT3_TEST_PAD_NO_BOOT_SEQUENCE") == nullptr &&
        std::getenv("GT3_TEST_PAD_SCRIPT") == nullptr;
    const uint32_t diagnosticPadConfirmScene = diagnosticPadConfirmSceneEnv
        ? static_cast<uint32_t>(std::strtoul(diagnosticPadConfirmSceneEnv, nullptr, 0)) : 0u;
    double diagnosticPadSceneConfirmStartedAt = -1.0;
    uint32_t diagnosticAutoMenuScene = 0u;
    double diagnosticAutoMenuSceneStartedAt = -1.0;
    double diagnosticAutoMenuInputAdvancedAt = -1.0;
    double diagnosticAutoMenuInputObservedAt = -1.0;
    uint8_t diagnosticAutoMenuInputPhase = 0u;
    bool diagnosticTitleMovieForced = false;
    bool diagnosticArcadeMovieForced = false;
    uint32_t diagnosticWizardMovieClearCount = 0u;
    const bool diagnosticPadPulseOnce = diagnosticPad && std::getenv("GT3_TEST_PAD_PULSE_ONCE") != nullptr;
    const uint16_t diagnosticPadHoldButtons = diagnosticPadHoldEnv
        ? static_cast<uint16_t>(std::strtoul(diagnosticPadHoldEnv, nullptr, 0)) : 0xffffu;
    uint16_t diagnosticPadButtons = 0xffffu;
    if (diagnosticPad) ps2_stubs::setPadOverrideState(0xffffu, 0x80u, 0x80u, 0x80u, 0x80u);
    const bool loopAutoTransitionRace = (std::getenv("GT3_AUTO_TRANSITION_RACE") != nullptr);
    const bool loopSkipOpeningMovie = (std::getenv("GT3_SKIP_OPENING_MOVIE") != nullptr);
    const bool loopTestRaceAccel = (std::getenv("GT3_TEST_RACE_ACCEL") != nullptr);
    const char *const loopTestRaceSteer = std::getenv("GT3_TEST_RACE_STEER");
    const char *const loopTestRaceAutopilotEnv = std::getenv("GT3_TEST_RACE_AUTOPILOT");
    const bool loopTestRaceAutopilot = (loopTestRaceAutopilotEnv != nullptr && loopTestRaceAutopilotEnv[0] != '\0');
    const bool loopTestRaceAutopilotProbe = (loopTestRaceAutopilot && std::strcmp(loopTestRaceAutopilotEnv, "probe") == 0);
    double autopilotLastLogAt = -1.0;
    double autopilotSteerTestStart = -1.0;
    struct AutopilotPt { float x; float y; };
    std::vector<AutopilotPt> autopilotTrail;
    bool autopilotTrailClosed = false;
    double autopilotMinCloseDist = 1e9;
    bool autopilotHasPrevYaw = false;
    float autopilotPrevYaw = 0.0f;
    double autopilotPrevYawTime = 0.0;
    float autopilotYawRate = 0.0f;
    struct RacePadPulse { double start; uint16_t mask; double dur; double triggeredAt = -1.0; };
    struct TimedPadScript { std::vector<RacePadPulse> pulses; double lastEndedAt = -1.0; };
    auto parsePadPulses = [](const char *scriptEnv) -> TimedPadScript
    {
        TimedPadScript script;
        if (!scriptEnv)
            return script;
        std::stringstream ss(scriptEnv);
        std::string item;
        while (std::getline(ss, item, ','))
        {
            double tStart = 0.0, dur = 0.25;
            unsigned mask = 0xffffu;
            if (std::sscanf(item.c_str(), "%lf:%x:%lf", &tStart, &mask, &dur) >= 2)
                script.pulses.push_back({tStart, static_cast<uint16_t>(mask), dur});
        }
        return script;
    };
    TimedPadScript raceScriptPulses =
        diagnosticPad ? parsePadPulses(std::getenv("GT3_TEST_PAD_RACE_SCRIPT")) : TimedPadScript{};
    TimedPadScript globalScriptPulses =
        diagnosticPad ? parsePadPulses(std::getenv("GT3_TEST_PAD_SCRIPT")) : TimedPadScript{};
    double raceScriptStartAt = -1.0;
    double raceDriveSceneStartedAt = -1.0;
    bool raceExitedToMenu = false;
    const char *const loopIntervalEnv = std::getenv("GT3_TEST_SCENE_INTERVAL_DUMP");
    const char *const loopScreenshotEnv = std::getenv("GT3_TEST_SCREENSHOT");
    const char *const loopDumpFbpEnv = std::getenv("GT3_TEST_DUMP_FBP");
    auto nextDiagnostic = diagnosticStart;
    uint64_t tick = 0;
    uint64_t diagnosticFastFrameCounter = 0;
    bool screenshotTaken = false;
    std::string pendingScreenshotPath;
    try
    {
        while (!isStopRequested() && !gameThreadFinished.load(std::memory_order_acquire))
        {
            const auto now = std::chrono::steady_clock::now();
            const double elapsed = std::chrono::duration<double>(now - diagnosticStart).count();
            if (quickStart && !playerHasControl && IsKeyPressed(KEY_F8))
            {
                ps2_stubs::clearPadOverrideState();
                playerHasControl = true;
                std::cerr << "[GT3-arcade] Navegacao manual ativada." << std::endl;
            }
            if (!diagnosticPad)
            {
                uint32_t nonDiagScene = 0u;
                try { nonDiagScene = m_memory.read32(0x352490u); } catch (...) {}
                if (nonDiagScene != 0u && nonDiagScene != 0x1fff34cu &&
                    ps2_stubs::getPadDebugSnapshot().overrideEnabled)
                {
                    ps2_stubs::clearPadOverrideState();
                }
            }
            if (diagnosticPad && !playerHasControl)
            {
                // Real input pulses through the existing host controller backend.
                uint16_t buttons = 0xffffu;
                if (diagnosticPadHoldEnv)
                {
                    buttons = (elapsed >= 5.0 && elapsed < 9.0 ? diagnosticPadHoldButtons : 0xffffu);
                }
                else
                {
                    // Boot sequence matching proven diag_boot + language select confirmation:
                    if (diagnosticPadBootSequence && ((elapsed >= 6.0 && elapsed < 7.5) ||
                        (elapsed >= 10.5 && elapsed < 12.0) ||
                        (elapsed >= 18.0 && elapsed < 19.5) ||
                        (elapsed >= 32.0 && elapsed < 33.5) ||
                        (elapsed >= 35.0 && elapsed < 36.5) ||
                        (elapsed >= 38.0 && elapsed < 39.5) ||
                        (elapsed >= 42.0 && elapsed < 43.5) ||
                        (elapsed >= 46.0 && elapsed < 47.5)))
                    {
                        buttons = 0xbfffu; // Cross (X)
                    }
                    else if (diagnosticPadBootSequence && ((elapsed >= 14.5 && elapsed < 16.0) ||
                             (elapsed >= 40.0 && elapsed < 41.5)))
                    {
                        buttons = 0xfff7u; // Start
                    }
                    else
                    {
                        buttons = 0xffffu; // Released (clean quiet period for dialog init)
                    }
                }
                const double confirmElapsed = elapsed - diagnosticPadConfirmAt;
                const bool confirmPulse = diagnosticPadConfirmAt > 0.0 && confirmElapsed >= 0.0 &&
                    (diagnosticPadConfirmRepeat > 1.5
                        ? std::fmod(confirmElapsed, diagnosticPadConfirmRepeat) < 1.5
                        : confirmElapsed < 1.5);
                if (!diagnosticPadHoldEnv && confirmPulse)
                    buttons = 0xbfffu; // Confirm after the normal boot sequence.
                if (!diagnosticPadHoldEnv && diagnosticPadConfirmScene != 0u)
                {
                    if (diagnosticPadSceneConfirmStartedAt < 0.0 &&
                        m_memory.read32(0x352490u) == diagnosticPadConfirmScene)
                    {
                        diagnosticPadSceneConfirmStartedAt = elapsed;
                        std::cerr << "[GT3-pad-scene-confirm] seconds=" << elapsed
                                  << " scene=0x" << std::hex << diagnosticPadConfirmScene << std::dec << std::endl;
                    }
                    if (diagnosticPadSceneConfirmStartedAt >= 0.0 &&
                        elapsed - diagnosticPadSceneConfirmStartedAt < 4.0)
                        buttons = 0xbfffu;
                }
                if (!diagnosticPadHoldEnv && diagnosticPadStartAt > 0.0 &&
                    elapsed >= diagnosticPadStartAt && elapsed - diagnosticPadStartAt < 4.0)
                    buttons = 0xfff7u; // Timed Start pulse, e.g. skip the opening movie.
                uint8_t lx = 0x80u;
                const bool globalScriptDone = globalScriptPulses.pulses.empty() ||
                    (globalScriptPulses.pulses.back().triggeredAt >= 0.0 &&
                     elapsed >= globalScriptPulses.pulses.back().triggeredAt + globalScriptPulses.pulses.back().dur + 0.5);
                const bool racePostFinishScriptActive =
                    raceScriptStartAt >= 0.0 && !raceScriptPulses.pulses.empty() &&
                    (elapsed - raceScriptStartAt) >= raceScriptPulses.pulses.front().start;
                if (!diagnosticPadHoldEnv &&
                    (quickStart || loopAutoTransitionRace || loopTestRaceAccel || loopTestRaceSteer != nullptr || loopTestRaceAutopilot))
                {
                    uint32_t curScene = 0u;
                    try { curScene = m_memory.read32(0x352490u); } catch (...) {}
                    const bool isRaceScene =
                        (curScene == 0x1f957c0u || curScene == 0x1fcb1a0u ||
                         curScene == 0x1f978e0u || curScene == 0x1fc41f0u);
                    if (!isRaceScene)
                        raceDriveSceneStartedAt = -1.0;
                    if (curScene != diagnosticAutoMenuScene)
                    {
                        diagnosticAutoMenuScene = curScene;
                        diagnosticAutoMenuSceneStartedAt = elapsed;
                        diagnosticAutoMenuInputAdvancedAt = elapsed;
                        diagnosticAutoMenuInputObservedAt = -1.0;
                        diagnosticAutoMenuInputPhase = 0u;
                        if (curScene == 0x1fff31cu)
                            diagnosticTitleMovieForced = false;
                        if (curScene == 0x1fc63acu)
                            diagnosticWizardMovieClearCount = 0u;
                        std::cerr << "[GT3-auto-menu] scene=0x" << std::hex << curScene
                                  << std::dec << " seconds=" << elapsed << std::endl;
                    }
                    const uint16_t observedButtons =
                        ps2_stubs::getPadDebugSnapshot().ports[0][0].lastButtons;
                    auto driveObservedSequence = [&](const std::array<uint16_t, 5> &sequence,
                                                     double holdPressedSec,
                                                     double holdNeutralSec) -> uint16_t
                    {
                        uint8_t phase = std::min<uint8_t>(diagnosticAutoMenuInputPhase, 4u);
                        const uint16_t target = sequence[phase];
                        if (observedButtons == target)
                        {
                            if (diagnosticAutoMenuInputObservedAt < 0.0)
                                diagnosticAutoMenuInputObservedAt = elapsed;
                            const double requiredHold = (target == 0xffffu) ? holdNeutralSec : holdPressedSec;
                            if (elapsed - diagnosticAutoMenuInputObservedAt >= requiredHold)
                            {
                                phase = static_cast<uint8_t>((phase + 1u) % sequence.size());
                                if (phase == 0u)
                                    phase = 1u; // Phase 4 already observed and held neutral.
                                diagnosticAutoMenuInputPhase = phase;
                                diagnosticAutoMenuInputObservedAt = -1.0;
                                diagnosticAutoMenuInputAdvancedAt = elapsed;
                                std::cerr << "[GT3-auto-menu-input] scene=0x" << std::hex << curScene
                                          << " observed=0x" << observedButtons << std::dec
                                          << " next_phase=" << static_cast<unsigned>(phase)
                                          << " seconds=" << elapsed << std::endl;
                            }
                        }
                        else if (elapsed - diagnosticAutoMenuInputAdvancedAt > 2.5)
                        {
                            // Target button was not observed within 2.5s; release to neutral so buttons don't get stuck
                            diagnosticAutoMenuInputPhase = 0u;
                            diagnosticAutoMenuInputObservedAt = -1.0;
                            diagnosticAutoMenuInputAdvancedAt = elapsed;
                            std::cerr << "[GT3-auto-menu-input] scene=0x" << std::hex << curScene
                                      << " timeout waiting for 0x" << std::hex << target << ", releasing to neutral"
                                      << std::dec << " seconds=" << elapsed << std::endl;
                            return 0xffffu;
                        }
                        return sequence[diagnosticAutoMenuInputPhase];
                    };
                    const double sceneElapsed = diagnosticAutoMenuSceneStartedAt >= 0.0
                        ? elapsed - diagnosticAutoMenuSceneStartedAt : 0.0;
                    const bool autoDriveMenus = (quickStart || loopAutoTransitionRace);
                    if (autoDriveMenus && curScene == 0x1fffd5cu)
                    {
                        // Initial boot scene (PAL language selection followed by opening FMV):
                        // keep a quiet period during early init, then alternate observed Cross
                        // (0xbfff, confirms language) and Start (0xfff7, skips opening FMV).
                        buttons = (sceneElapsed >= 4.5)
                            ? driveObservedSequence(
                                  {0xffffu, 0xbfffu, 0xffffu, 0xfff7u, 0xffffu}, 0.55, 0.75)
                            : 0xffffu;
                    }
                    else if (autoDriveMenus && curScene == 0x1fcf99cu)
                    {
                        buttons = (sceneElapsed >= 1.5)
                            ? driveObservedSequence(
                                  {0xffffu, 0xbfffu, 0xffffu, 0xfff7u, 0xffffu}, 0.45, 0.75)
                            : 0xffffu;
                    }
                    else if (autoDriveMenus && curScene == 0x1fff31cu)
                    {
                        // Title Screen (sub_00119C48): clear any stale opening-movie flag and
                        // drive debounced Start / Cross pulses so we enter Main Menu well
                        // before the ~15s attract-replay timeout.
                        if (!diagnosticTitleMovieForced &&
                            loopSkipOpeningMovie &&
                            m_memory.read32(0x354CC8u) != 0u)
                        {
                            m_memory.write32(0x354ABCu, 1u);
                            ps2_stubs::forceMpegEndForSkip(this);
                            diagnosticTitleMovieForced = true;
                            std::cerr << "[GT3-auto-menu] forced stale title movie end" << std::endl;
                        }
                        buttons = (sceneElapsed >= 1.5)
                            ? driveObservedSequence(
                                  {0xffffu, 0xfff7u, 0xffffu, 0xbfffu, 0xffffu}, 0.45, 0.55)
                            : 0xffffu;
                    }
                    else if (autoDriveMenus && (raceExitedToMenu || (raceScriptStartAt >= 0.0 && (curScene == 0x1fc63acu || curScene == 0x49d540u))))
                    {
                        if (!raceExitedToMenu)
                        {
                            raceExitedToMenu = true;
                            std::cerr << "[GT3-TEST] race-returned-to-menu scene=0x" << std::hex << curScene
                                      << std::dec << " seconds=" << elapsed << std::endl;
                        }
                        buttons = 0xffffu;
                    }
                    else if (autoDriveMenus && curScene == 0x1fc63acu)
                    {
                        // Main Menu (sub_00113628) & Arcade Mode 4-step Wizard (sub_00114CE0:
                        // Single Race -> Area/Track -> Class -> Car/Transmission/Tire).
                        // Every step starts on a valid default option and confirms with Cross
                        // (0xbfff); never send Up (0xffef), which wraps the Main Menu spinner
                        // away from Arcade Mode, and never send Circle/Triangle, which cancels.
                        if (loopSkipOpeningMovie &&
                            m_memory.read32(0x354CC8u) != 0u &&
                            m_memory.read32(0x354ABCu) == 0u)
                        {
                            m_memory.write32(0x354ABCu, 1u);
                            ps2_stubs::forceMpegEndForSkip(this);
                            if (diagnosticWizardMovieClearCount++ < 8u)
                            {
                                std::cerr << "[GT3-auto-menu] cleared menu background movie flag" << std::endl;
                            }
                        }
                        buttons = driveObservedSequence(
                            {0xffffu, 0xbfffu, 0xffffu, 0xbfffu, 0xffffu}, 0.45, 0.60);
                    }
                    else if (autoDriveMenus && (curScene == 0x49d540u || curScene == 0x1f95110u || curScene == 0x1fcae30u))
                    {
                        // Loading / transition backdrop (sub_00102308) or arcade pre-race selection menus.
                        // Drive debounced Cross-only edges so menus advance cleanly to race.
                        if (!diagnosticArcadeMovieForced && sceneElapsed >= 1.0 &&
                            loopSkipOpeningMovie &&
                            m_memory.read32(0x354CC8u) != 0u)
                        {
                            m_memory.write32(0x354ABCu, 1u);
                            ps2_stubs::forceMpegEndForSkip(this);
                            diagnosticArcadeMovieForced = true;
                            std::cerr << "[GT3-auto-menu] cleared stale movie after title handoff" << std::endl;
                        }
                        buttons = (sceneElapsed >= 2.0)
                            ? driveObservedSequence(
                                  {0xffffu, 0xbfffu, 0xffffu, 0xbfffu, 0xffffu}, 0.45, 0.75)
                            : 0xffffu;
                    }
                    else if (quickStart && isRaceScene)
                    {
                        ps2_stubs::clearPadOverrideState();
                        playerHasControl = true;
                        std::fprintf(stderr, "[GT3-arcade] Controle do jogador liberado na corrida, reads=%u\n",
                                     static_cast<unsigned>(ps2_stubs::getPadDebugSnapshot().ports[0][0].readCount));
                    }
                    else if (!quickStart && isRaceScene && globalScriptDone && !racePostFinishScriptActive)
                    {
                        if (raceDriveSceneStartedAt < 0.0)
                            raceDriveSceneStartedAt = elapsed;
                        const double sceneElapsed = elapsed - raceDriveSceneStartedAt;
                        // Accelerate in race: hold Cross (X) after 2 seconds
                        if (loopTestRaceAccel)
                        {
                            buttons = (sceneElapsed >= 2.0) ? 0xbfffu : 0xffffu;
                        }
                        if (const char *steerEnv = loopTestRaceSteer)
                        {
                            if (std::strcmp(steerEnv, "left") == 0)
                                lx = 0x00u;
                            else if (std::strcmp(steerEnv, "right") == 0)
                                lx = 0xFFu;
                            else if (std::strcmp(steerEnv, "slalom") == 0)
                            {
                                const double steerPhase = std::fmod(sceneElapsed, 4.0);
                                lx = (steerPhase < 2.0) ? 0x20u : 0xE0u;
                            }
                            if (lx < 0x60u) buttons &= ~0x0080u; // D-Pad Left
                            else if (lx > 0xA0u) buttons &= ~0x0020u; // D-Pad Right
                        }
                        if (loopTestRaceAutopilot)
                        {
                            if (sceneElapsed < 1.5)
                                buttons = 0xffffu;
                            else if (sceneElapsed < 2.0)
                                buttons = 0xbfffu;
                            else if (sceneElapsed < 2.5)
                                buttons = 0xffffu;
                            else
                                buttons = 0xbfffu;
                            lx = 0x80u;

                            const uint32_t rawMgr = g_gt3PhysMgrAddr.load(std::memory_order_relaxed);
                            const uint32_t rawRaceMgr = g_gt3RaceMgrAddr.load(std::memory_order_relaxed);
                            const uint32_t physMgr = rawMgr & 0x01FFFFFFu;
                            const uint8_t *rd = m_memory.getRDRAM();
                            if (rd && physMgr != 0u && (physMgr + 0xCu + 6u * 0x4F0u) <= PS2_RAM_SIZE)
                            {
                                uint32_t bodyCount = 0u;
                                std::memcpy(&bodyCount, rd + physMgr + 4u, sizeof(bodyCount));
                                const uint32_t nBodies = (bodyCount > 0u && bodyCount <= 16u) ? bodyCount : 6u;
                                auto readBodyF = [&](uint32_t idx, uint32_t off) -> float {
                                    float v = 0.0f;
                                    const uint32_t a = physMgr + 0xCu + idx * 0x4F0u + off;
                                    if (a + 4u <= PS2_RAM_SIZE)
                                        std::memcpy(&v, rd + a, sizeof(v));
                                    return v;
                                };
                                const float px0 = readBodyF(0u, 0x390u);
                                const float py0 = readBodyF(0u, 0x394u);
                                const float pz0 = readBodyF(0u, 0x398u);
                                const float vx0 = readBodyF(0u, 0x3C4u);
                                const float vy0 = readBodyF(0u, 0x3C8u);
                                const float vz0 = readBodyF(0u, 0x3CCu);
                                const float qx0 = readBodyF(0u, 0x18u);
                                const float qy0 = readBodyF(0u, 0x1Cu);
                                const float qz0 = readBodyF(0u, 0x20u);
                                const float spd0 = std::sqrt(vx0 * vx0 + vy0 * vy0 + vz0 * vz0);

                                if (loopTestRaceAutopilotProbe)
                                {
                                    if ((spd0 > 1.0f || sceneElapsed >= 45.0) && autopilotSteerTestStart < 0.0)
                                        autopilotSteerTestStart = sceneElapsed;
                                    if (autopilotSteerTestStart >= 0.0)
                                    {
                                        const double dt = sceneElapsed - autopilotSteerTestStart;
                                        if (dt < 2.5)
                                        {
                                            lx = 0x20u; // Analog stick Left ONLY
                                        }
                                        else if (dt < 5.0)
                                        {
                                            lx = 0x20u;
                                            buttons &= ~0x0080u; // Analog + D-Pad Left
                                        }
                                    }
                                    const double logPeriod = (autopilotSteerTestStart >= 0.0) ? 0.5 : 1.0;
                                    if (autopilotLastLogAt < 0.0 || (sceneElapsed - autopilotLastLogAt) >= logPeriod)
                                    {
                                        autopilotLastLogAt = sceneElapsed;
                                        std::cerr << "[GT3-autopilot-probe] t=" << sceneElapsed
                                                  << " physMgr=0x" << std::hex << rawMgr
                                                  << " raceMgr=0x" << rawRaceMgr << std::dec
                                                  << " n=" << bodyCount
                                                  << " p0=(" << px0 << "," << py0 << "," << pz0 << ")"
                                                  << " v0=(" << vx0 << "," << vy0 << "," << vz0 << ")"
                                                  << " q0=(" << qx0 << "," << qy0 << "," << qz0 << ")"
                                                  << " spd=" << spd0
                                                  << " lx=0x" << std::hex << static_cast<unsigned>(lx)
                                                  << " btn=0x" << buttons << std::dec << std::endl;
                                        for (uint32_t ci = 1u; ci < std::min(nBodies, 6u); ++ci)
                                        {
                                            std::cerr << "  body[" << ci << "] p=("
                                                      << readBodyF(ci, 0x390u) << ","
                                                      << readBodyF(ci, 0x394u) << ","
                                                      << readBodyF(ci, 0x398u) << ") v=("
                                                      << readBodyF(ci, 0x3C4u) << ","
                                                      << readBodyF(ci, 0x3C8u) << ","
                                                      << readBodyF(ci, 0x3CCu) << ")" << std::endl;
                                        }
                                    }
                                }
                                else if (nBodies >= 2u && std::isfinite(px0) && std::isfinite(py0) &&
                                         std::isfinite(vx0) && std::isfinite(vy0))
                                {
                                    const float p1x = readBodyF(1u, 0x390u);
                                    const float p1y = readBodyF(1u, 0x394u);
                                    const float v1x = readBodyF(1u, 0x3C4u);
                                    const float v1y = readBodyF(1u, 0x3C8u);
                                    const float spd1 = std::hypot(v1x, v1y);
                                    const float hSpd0 = std::hypot(vx0, vy0);

                                    if (!autopilotTrailClosed && std::isfinite(p1x) && std::isfinite(p1y))
                                    {
                                        if (autopilotTrail.empty())
                                        {
                                            if (spd1 > 0.5f)
                                                autopilotTrail.push_back({p1x, p1y});
                                        }
                                        else if (autopilotTrail.size() < 1500u)
                                        {
                                            const float dxB = p1x - autopilotTrail.back().x;
                                            const float dyB = p1y - autopilotTrail.back().y;
                                            const float dLast = std::hypot(dxB, dyB);
                                            if (dLast >= 80.0f)
                                            {
                                                autopilotTrail.clear();
                                                autopilotTrailClosed = false;
                                                autopilotMinCloseDist = 1e9;
                                            }
                                            else if (dLast >= 6.0f)
                                                autopilotTrail.push_back({p1x, p1y});
                                        }
                                        if (autopilotTrail.size() >= 200u)
                                        {
                                            const float d0 = std::hypot(p1x - autopilotTrail.front().x,
                                                                        p1y - autopilotTrail.front().y);
                                            if (d0 < 28.0f)
                                            {
                                                if (d0 < autopilotMinCloseDist)
                                                    autopilotMinCloseDist = d0;
                                                else if (d0 > autopilotMinCloseDist + 1.0f || d0 < 10.0f)
                                                {
                                                    autopilotTrailClosed = true;
                                                    std::cerr << "[GT3-autopilot] loop closed at t=" << sceneElapsed
                                                              << " pts=" << autopilotTrail.size()
                                                              << " d0=" << d0 << '\n';
                                                }
                                            }
                                        }
                                    }

                                    float tgtX = p1x;
                                    float tgtY = p1y;
                                    if (!autopilotTrail.empty())
                                    {
                                        size_t bestIdx = 0u;
                                        float bestD2 = std::numeric_limits<float>::max();
                                        for (size_t i = 0u; i < autopilotTrail.size(); ++i)
                                        {
                                            const float dx = autopilotTrail[i].x - px0;
                                            const float dy = autopilotTrail[i].y - py0;
                                            const float d2 = dx * dx + dy * dy;
                                            if (d2 < bestD2)
                                            {
                                                bestD2 = d2;
                                                bestIdx = i;
                                            }
                                        }
                                        const float lookahead = std::clamp(26.0f + hSpd0 * 0.75f, 26.0f, 55.0f);
                                        size_t tgtIdx = bestIdx;
                                        if (autopilotTrailClosed)
                                        {
                                            const size_t nPts = autopilotTrail.size();
                                            for (size_t step = 0u; step < nPts; ++step)
                                            {
                                                const size_t idx = (bestIdx + step) % nPts;
                                                const float d = std::hypot(autopilotTrail[idx].x - px0,
                                                                           autopilotTrail[idx].y - py0);
                                                tgtIdx = idx;
                                                if (d >= lookahead)
                                                    break;
                                            }
                                            tgtX = autopilotTrail[tgtIdx].x;
                                            tgtY = autopilotTrail[tgtIdx].y;
                                        }
                                        else
                                        {
                                            for (size_t idx = bestIdx; idx < autopilotTrail.size(); ++idx)
                                            {
                                                const float d = std::hypot(autopilotTrail[idx].x - px0,
                                                                           autopilotTrail[idx].y - py0);
                                                tgtIdx = idx;
                                                if (d >= lookahead)
                                                    break;
                                            }
                                            tgtX = autopilotTrail[tgtIdx].x;
                                            tgtY = autopilotTrail[tgtIdx].y;
                                            if (tgtIdx + 1u >= autopilotTrail.size() &&
                                                std::hypot(tgtX - px0, tgtY - py0) < lookahead &&
                                                spd1 > 1.0f)
                                            {
                                                tgtX = p1x + (v1x / spd1) * 18.0f;
                                                tgtY = p1y + (v1y / spd1) * 18.0f;
                                            }
                                        }
                                    }

                                    // Compute heading (left = +cross in (x,y) plane)
                                    float fx = (spd1 > 1.0f) ? (v1x / spd1) : 0.0f;
                                    float fy = (spd1 > 1.0f) ? (v1y / spd1) : 1.0f;
                                    if (hSpd0 > 2.0f)
                                    {
                                        fx = vx0 / hSpd0;
                                        fy = vy0 / hSpd0;
                                    }

                                    // Gentle lateral avoidance for slower AI cars directly ahead
                                    if (hSpd0 > 3.0f)
                                    {
                                        const uint32_t maxAi = std::min(nBodies, 6u);
                                        for (uint32_t ci = 1u; ci < maxAi; ++ci)
                                        {
                                            const float cx = readBodyF(ci, 0x390u);
                                            const float cy = readBodyF(ci, 0x394u);
                                            const float ox = cx - px0;
                                            const float oy = cy - py0;
                                            const float fwdD = ox * fx + oy * fy;
                                            const float latD = -ox * fy + oy * fx;
                                            if (fwdD > 0.5f && fwdD < 15.0f && std::fabs(latD) < 2.8f)
                                            {
                                                const float push = (latD >= 0.0f) ? -3.0f : 3.0f;
                                                tgtX += -fy * push;
                                                tgtY += fx * push;
                                                break;
                                            }
                                        }
                                    }

                                    float sinErr = 0.0f;
                                    float steerCmd = 0.0f;
                                    if (hSpd0 > 2.5f && !autopilotTrail.empty())
                                    {
                                        const float yawNow = std::atan2(vy0, vx0);
                                        if (!autopilotHasPrevYaw)
                                        {
                                            autopilotPrevYaw = yawNow;
                                            autopilotPrevYawTime = sceneElapsed;
                                            autopilotHasPrevYaw = true;
                                        }
                                        else
                                        {
                                            const double dtYaw = sceneElapsed - autopilotPrevYawTime;
                                            if (dtYaw >= 0.04 && dtYaw < 0.5)
                                            {
                                                float dYaw = yawNow - autopilotPrevYaw;
                                                constexpr float kPi = 3.14159265358979323846f;
                                                while (dYaw > kPi) dYaw -= 2.0f * kPi;
                                                while (dYaw < -kPi) dYaw += 2.0f * kPi;
                                                const float instRate = dYaw / static_cast<float>(dtYaw);
                                                autopilotYawRate = 0.65f * autopilotYawRate + 0.35f * instRate;
                                                autopilotPrevYaw = yawNow;
                                                autopilotPrevYawTime = sceneElapsed;
                                            }
                                            else if (dtYaw >= 0.5)
                                            {
                                                autopilotPrevYaw = yawNow;
                                                autopilotPrevYawTime = sceneElapsed;
                                            }
                                        }

                                        const float dx = tgtX - px0;
                                        const float dy = tgtY - py0;
                                        const float dist = std::hypot(dx, dy);
                                        if (dist > 1.0f)
                                        {
                                            sinErr = (fx * dy - fy * dx) / dist;
                                            const float cosErr = (fx * dx + fy * dy) / dist;
                                            if (cosErr < 0.0f)
                                                sinErr = (sinErr >= 0.0f) ? 1.0f : -1.0f;
                                            steerCmd = std::clamp(sinErr * 1.9f - autopilotYawRate * 0.35f, -0.85f, 0.85f);
                                            if (std::fabs(steerCmd) < 0.07f)
                                                steerCmd = 0.0f;
                                        }
                                        constexpr double kPwmPeriod = 0.24;
                                        const double phase = std::fmod(sceneElapsed, kPwmPeriod) / kPwmPeriod;
                                        if (steerCmd != 0.0f && phase < static_cast<double>(std::fabs(steerCmd)))
                                        {
                                            if (steerCmd > 0.0f)
                                            {
                                                lx = 0x00u;
                                                buttons &= ~0x0080u; // Left
                                            }
                                            else
                                            {
                                                lx = 0xFFu;
                                                buttons &= ~0x0020u; // Right
                                            }
                                        }
                                    }

                                    // Lap 1 pacing behind lead AI so trail closes full oval; Lap 2 full throttle
                                    if (sceneElapsed >= 28.0 && hSpd0 > 10.0f)
                                    {
                                        if (!autopilotTrailClosed)
                                        {
                                            const float distToLead = std::hypot(p1x - px0, p1y - py0);
                                            const float leadAheadDot = (p1x - px0) * v1x + (p1y - py0) * v1y;
                                            if (leadAheadDot < 0.0f ||
                                                distToLead < 15.0f ||
                                                (distToLead < 24.0f && hSpd0 > spd1 * 0.99f))
                                            {
                                                buttons |= 0x4000u; // lift Cross
                                            }
                                        }
                                        if (hSpd0 > 50.0f && std::fabs(sinErr) > 0.30f)
                                            buttons |= 0x4000u; // safety lift on steep heading error
                                    }

                                    if (autopilotLastLogAt < 0.0 || (sceneElapsed - autopilotLastLogAt) >= 10.0)
                                    {
                                        autopilotLastLogAt = sceneElapsed;
                                        std::cerr << "[GT3-autopilot] t=" << sceneElapsed
                                                  << " p0=(" << px0 << "," << py0 << ")"
                                                  << " spd=" << hSpd0
                                                  << " yawR=" << autopilotYawRate
                                                  << " sinErr=" << sinErr
                                                  << " steer=" << steerCmd
                                                  << " btn=0x" << std::hex << buttons << std::dec
                                                  << " pts=" << autopilotTrail.size()
                                                  << " closed=" << autopilotTrailClosed << '\n';
                                    }
                                }
                            }
                            else if (loopTestRaceAutopilotProbe &&
                                     (autopilotLastLogAt < 0.0 || (sceneElapsed - autopilotLastLogAt) >= 2.0))
                            {
                                autopilotLastLogAt = sceneElapsed;
                                std::cerr << "[GT3-autopilot-probe] t=" << sceneElapsed
                                          << " waiting physMgr=0x" << std::hex << rawMgr
                                          << " raceMgr=0x" << rawRaceMgr << std::dec << std::endl;
                            }
                        }
                    }
                }
                static uint8_t s_lastLx = 0x80u;
                uint32_t curSceneNow = 0u;
                try { curSceneNow = m_memory.read32(0x352490u); } catch (...) {}
                const bool allowAutoOverrideNow = diagnosticPadHoldEnv || (curSceneNow != 0x1fff34cu);
                auto applyTimedPadPulses = [&](TimedPadScript &script, double relTime)
                {
                    if (script.pulses.empty())
                        return;
                    bool matched = false;
                    for (auto &p : script.pulses)
                    {
                        if (p.triggeredAt >= 0.0 && (relTime - p.triggeredAt) < p.dur)
                        {
                            buttons = p.mask;
                            lx = 0x80u;
                            matched = true;
                            break;
                        }
                        if (p.triggeredAt >= 0.0 && p.triggeredAt + p.dur > script.lastEndedAt &&
                            relTime >= p.triggeredAt + p.dur)
                        {
                            script.lastEndedAt = relTime;
                        }
                    }
                    if (!matched && (script.lastEndedAt < 0.0 || relTime >= script.lastEndedAt + 0.12))
                    {
                        for (auto &p : script.pulses)
                        {
                            if (p.triggeredAt < 0.0 && relTime >= p.start)
                            {
                                p.triggeredAt = relTime;
                                buttons = p.mask;
                                lx = 0x80u;
                                matched = true;
                                break;
                            }
                        }
                    }
                    const bool allTriggered = !script.pulses.empty() &&
                        script.pulses.back().triggeredAt >= 0.0 &&
                        relTime >= (script.pulses.back().triggeredAt + script.pulses.back().dur + 0.5);
                    if (!matched && relTime >= script.pulses.front().start && !allTriggered)
                    {
                        buttons = 0xffffu;
                        lx = 0x80u;
                    }
                };
                if (!diagnosticPadHoldEnv && !quickStart && !globalScriptPulses.pulses.empty())
                {
                    applyTimedPadPulses(globalScriptPulses, elapsed);
                }
                const bool isRaceSceneNow =
                    (curSceneNow == 0x1f957c0u || curSceneNow == 0x1fcb1a0u ||
                     curSceneNow == 0x1f978e0u || curSceneNow == 0x1fc41f0u);
                if (!diagnosticPadHoldEnv && !quickStart && !raceScriptPulses.pulses.empty() && !raceExitedToMenu)
                {
                    if (raceScriptStartAt < 0.0 && isRaceSceneNow && globalScriptDone)
                    {
                        raceScriptStartAt = elapsed;
                        std::cerr << "[GT3-TEST] race-script-start seconds=" << elapsed << std::endl;
                    }
                    if (raceScriptStartAt >= 0.0 && curSceneNow != 0x1fc63acu && curSceneNow != 0x49d540u)
                    {
                        applyTimedPadPulses(raceScriptPulses, elapsed - raceScriptStartAt);
                    }
                }
                const auto padSnap = ps2_stubs::getPadDebugSnapshot();
                const uint8_t ry = ((buttons & 0x4000u) == 0u) ? 0x00u : (((buttons & 0x8000u) == 0u) ? 0xFFu : 0x80u);
                if (!playerHasControl && allowAutoOverrideNow &&
                    (!padSnap.overrideEnabled ||
                     buttons != padSnap.overrideButtons ||
                     lx != padSnap.overrideLx ||
                     ry != padSnap.overrideRy ||
                     buttons != diagnosticPadButtons ||
                     lx != s_lastLx))
                {
                    diagnosticPadButtons = buttons;
                    s_lastLx = lx;
                    ps2_stubs::setPadOverrideState(buttons, lx, 0x80u, 0x80u, ry);
                    std::cerr << "[GT3-pad-test] seconds=" << elapsed << " buttons=0x" << std::hex << buttons << " lx=0x" << static_cast<unsigned>(lx) << " ry=0x" << static_cast<unsigned>(ry) << std::dec << std::endl;
                }
            }
        if (diagnosticLimit > 0.0)
        {
            drainGsTrace();
            if (now >= nextDiagnostic)
            {
                auto r8 = [&](uint32_t a) -> uint32_t {
                    try { return m_memory.read8(a); } catch (...) { return 0xff; }
                };
                auto r32 = [&](uint32_t a) -> uint32_t {
                    try { return m_memory.read32(a); } catch (...) { return 0xffffffff; }
                };
                uint32_t ringPtr = r32(0x70002350u);
                uint32_t queued = ringPtr ? r32(ringPtr + 0x14u) : 0;
                uint32_t t1_pc = 0;
                uint32_t t9_pc = 0;
                int t1_st = -1;
                int t9_st = -1;
                if (m_eeScheduler)
                {
                    const auto snap = m_eeScheduler->snapshot();
                    for (const auto &th : snap.threads)
                    {
                        if (th.id == 1) { t1_pc = th.pc; t1_st = static_cast<int>(th.status); }
                        else if (th.id == 9) { t9_pc = th.pc; t9_st = static_cast<int>(th.status); }
                    }
                }
                std::cerr << "[GT3-test] pc=0x" << std::hex << m_debugPc.load()
                          << " t1=[0x" << t1_pc << ",st=" << std::dec << t1_st << "]"
                          << " t9=[0x" << std::hex << t9_pc << ",st=" << std::dec << t9_st << "]"
                          << " ra=0x" << std::hex << m_debugRa.load() << std::dec
                          << " gs_writes=" << m_memory.gsWriteCount()
                          << " vsync=" << m_eeScheduler->currentVSyncTick()
                          << " fld14=" << r8(0x4a8394u)
                          << " fldSP=" << r8(0x700031bcu)
                          << " ffmode=" << r8(0x4a841bu)
                          << " ring_q=" << queued
                          << " mov_ready=" << r32(0x354ab4u)
                          << " mov_act=" << r32(0x354cc8u)
                          << " act_sc=0x" << std::hex << r32(0x352490u)
                          << " pend_sc=0x" << r32(0x352494u) << std::dec
                          << std::endl;
                nextDiagnostic = now + std::chrono::milliseconds(500);
            }
            auto safeRead32 = [&](uint32_t a) -> uint32_t {
                uint32_t v = 0;
                if (m_memory.getRDRAM() && (a + 4u) <= PS2_RAM_SIZE)
                    std::memcpy(&v, m_memory.getRDRAM() + a, 4);
                return v;
            };
            const uint32_t currentActiveScene = safeRead32(0x352490u);
            const bool stopSceneMatched =
                currentActiveScene == diagnosticStopScene ||
                (diagnosticStopScene == 0x1fcb1a0u && currentActiveScene == 0x1f957c0u) ||
                (diagnosticStopScene == 0x1fcae30u && currentActiveScene == 0x1f95110u);
            if (diagnosticStopScene && diagnosticStopSceneStartedAt < 0.0 && stopSceneMatched)
            {
                diagnosticStopSceneStartedAt = elapsed;
                if (m_eeScheduler)
                    diagnosticStopSceneVsyncStart = static_cast<uint64_t>(m_eeScheduler->currentVSyncTick());
                std::cerr << "[GT3-test-stop-scene] reached=0x" << std::hex << currentActiveScene
                          << " requested=0x" << diagnosticStopScene
                          << std::dec << " seconds=" << elapsed << std::endl;
            }
            if (loopIntervalEnv && !diagnosticStopScene &&
                diagnosticIntervalSceneStartedAt < 0.0 &&
                (currentActiveScene == 0x1f957c0u || currentActiveScene == 0x1fcb1a0u ||
                 currentActiveScene == 0x1f978e0u || currentActiveScene == 0x1fc41f0u) &&
                (globalScriptPulses.pulses.empty() ||
                 (globalScriptPulses.pulses.back().triggeredAt >= 0.0 &&
                  elapsed >= globalScriptPulses.pulses.back().triggeredAt + globalScriptPulses.pulses.back().dur + 0.5)))
            {
                diagnosticIntervalSceneStartedAt = elapsed;
            }
            const double intervalSceneStartedAt = diagnosticStopSceneStartedAt >= 0.0
                ? diagnosticStopSceneStartedAt : diagnosticIntervalSceneStartedAt;
            if (intervalSceneStartedAt >= 0.0)
            {
                static int s_lastDumpSecond = -1;
                const int currentSceneSecond = static_cast<int>(elapsed - intervalSceneStartedAt);
                if (const char *intervalEnv = loopIntervalEnv)
                {
                    const int interval = std::atoi(intervalEnv);
                    if (interval > 0 && currentSceneSecond > 0 && (currentSceneSecond % interval) == 0 && currentSceneSecond != s_lastDumpSecond)
                    {
                        s_lastDumpSecond = currentSceneSecond;
                        std::string stem = loopScreenshotEnv ? loopScreenshotEnv : "teste-frame.png";
                        if (stem.size() > 4 && stem.compare(stem.size() - 4, 4, ".png") == 0)
                            stem.resize(stem.size() - 4);
                        const std::string out = stem + "-t" + std::to_string(currentSceneSecond) + ".png";
                        TakeScreenshot(out.c_str());
                        std::cerr << "[GT3-test-interval-dump] file=" << out << " sceneSecond=" << currentSceneSecond << std::endl;
                        {
                            std::vector<uint8_t> latchedPx;
                            uint32_t lw = 0u, lh = 0u, ldf = 0u, lsf = 0u;
                            bool lpref = false;
                            if (m_gs.copyLatchedHostPresentationFrame(latchedPx, lw, lh, &ldf, &lsf, &lpref) &&
                                !latchedPx.empty() && lw > 0u && lh > 0u)
                            {
                                Image limg{latchedPx.data(), static_cast<int>(lw), static_cast<int>(lh), 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
                                const std::string lout = stem + "-t" + std::to_string(currentSceneSecond) + "-latched.png";
                                ExportImage(limg, lout.c_str());
                                uint64_t lhsh = 14695981039346656037ull;
                                for (size_t i = 0; i < latchedPx.size(); i += 64u)
                                {
                                    lhsh ^= latchedPx[i];
                                    lhsh *= 1099511628211ull;
                                }
                                std::cerr << "[GT3-test-interval-latched] file=" << lout
                                          << " dfbp=" << ldf << " sfbp=" << lsf << " pref=" << (lpref ? 1 : 0)
                                          << " hash=0x" << std::hex << lhsh << std::dec << std::endl;
                            }
                        }
                        if (const char *dumpFbpEnv = loopDumpFbpEnv)
                        {
                            std::string list(dumpFbpEnv);
                            size_t pos = 0;
                            while (pos < list.size())
                            {
                                size_t next = list.find(',', pos);
                                if (next == std::string::npos)
                                    next = list.size();
                                const uint32_t fbp = static_cast<uint32_t>(std::strtoul(list.substr(pos, next - pos).c_str(), nullptr, 0));
                                pos = next + 1;
                                const int w = 640, h = 448;
                                std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4u);
                                for (int y = 0; y < h; ++y)
                                {
                                    for (int x = 0; x < w; ++x)
                                    {
                                        const uint32_t px = m_gs.ReadVram(0u, fbp * 32u, 10u, static_cast<uint32_t>(x), static_cast<uint32_t>(y));
                                        uint8_t *o = &rgba[(static_cast<size_t>(y) * w + x) * 4u];
                                        o[0] = static_cast<uint8_t>(px);
                                        o[1] = static_cast<uint8_t>(px >> 8);
                                        o[2] = static_cast<uint8_t>(px >> 16);
                                        o[3] = 255u;
                                    }
                                }
                                Image img{rgba.data(), w, h, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
                                const std::string fbpOut = stem + "-t" + std::to_string(currentSceneSecond) + "-fbp" + std::to_string(fbp) + ".png";
                                ExportImage(img, fbpOut.c_str());
                            }
                        }
                    }
                }
            }
            const bool sceneStop = diagnosticStopSceneStartedAt >= 0.0 &&
                (diagnosticStopVsync != 0u
                     ? (m_eeScheduler &&
                        static_cast<uint64_t>(m_eeScheduler->currentVSyncTick()) - diagnosticStopSceneVsyncStart >= diagnosticStopVsync)
                     : elapsed - diagnosticStopSceneStartedAt >= diagnosticStopDelay);
            if (sceneStop || elapsed >= diagnosticLimit)
            {
                // Captura de framebuffer FIXO da VRAM (GT3_TEST_DUMP_FBP="241,160"), independente de qual
                // buffer esta em exibicao. Cada FBP e lido como PSMCT32 640x448 (bw=10) e salvo em
                // <GT3_TEST_SCREENSHOT sem .png>-fbp<N>.png.
                if (const char *dumpFbpEnv = loopDumpFbpEnv)
                {
                    std::string list(dumpFbpEnv);
                    std::string stem = loopScreenshotEnv ? loopScreenshotEnv : "teste-frame.png";
                    if (stem.size() > 4 && stem.compare(stem.size() - 4, 4, ".png") == 0)
                        stem.resize(stem.size() - 4);
                    size_t pos = 0;
                    while (pos < list.size())
                    {
                        size_t next = list.find(',', pos);
                        if (next == std::string::npos)
                            next = list.size();
                        const uint32_t fbp = static_cast<uint32_t>(std::strtoul(list.substr(pos, next - pos).c_str(), nullptr, 0));
                        pos = next + 1;
                        const int w = 640, h = 448;
                        std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4u);
                        for (int y = 0; y < h; ++y)
                        {
                            for (int x = 0; x < w; ++x)
                            {
                                const uint32_t px = m_gs.ReadVram(0u, fbp * 32u, 10u, static_cast<uint32_t>(x), static_cast<uint32_t>(y));
                                uint8_t *o = &rgba[(static_cast<size_t>(y) * w + x) * 4u];
                                o[0] = static_cast<uint8_t>(px);
                                o[1] = static_cast<uint8_t>(px >> 8);
                                o[2] = static_cast<uint8_t>(px >> 16);
                                o[3] = 255u;
                            }
                        }
                        Image img{rgba.data(), w, h, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
                        const std::string out = stem + "-fbp" + std::to_string(fbp) + ".png";
                        ExportImage(img, out.c_str());
                        std::cerr << "[GT3-test] fbp-dump=" << out << std::endl;
                    }
                }
                if (sceneStop)
                    std::cerr << "[GT3-test-stop-scene] capture seconds=" << elapsed << std::endl;
                // Defer the screenshot until after this loop has latched and drawn
                // the final GS frame. TakeScreenshot is immediate in raylib; calling
                // it here captures the previous backbuffer.
                if (const char *capturePath = loopScreenshotEnv)
                {
                    pendingScreenshotPath = capturePath;
                    std::cerr << "[GT3-test] screenshot-pending=" << capturePath << std::endl;
                }
                requestStop();
            }
        }
        PS2_IF_AGRESSIVE_LOGS({
            tick++;
            if ((tick % 120) == 0)
            {
                uint64_t curDma = m_memory.dmaStartCount();
                uint64_t curGif = m_memory.gifCopyCount();
                uint64_t curGs = m_memory.gsWriteCount();
                uint64_t curVif = m_memory.vifWriteCount();
                const GSRegisters &gs = m_memory.gs();
                const uint32_t dbgPc = m_debugPc.load(std::memory_order_relaxed);
                const uint32_t dbgRa = m_debugRa.load(std::memory_order_relaxed);
                const uint32_t dbgSp = m_debugSp.load(std::memory_order_relaxed);
                const uint32_t dbgGp = m_debugGp.load(std::memory_order_relaxed);
                const auto eeSnapshot = m_eeScheduler->snapshot();

                RUNTIME_LOG("[run:tick] tick=" << tick
                                               << " pc=0x" << std::hex << dbgPc
                                               << " ra=0x" << dbgRa
                                               << " sp=0x" << dbgSp
                                               << " gp=0x" << dbgGp
                                               << " dispfb1=0x" << gs.dispfb1
                                               << " display1=0x" << gs.display1
                                               << std::dec
                                               << " activeThreads=" << eeSnapshot.threads.size()
                                               << " dma=" << curDma
                                               << " gif=" << curGif
                                               << " gsw=" << curGs
                                               << " vif=" << curVif
                                               << std::endl);

            }
        });
        // Host presentation is expensive but does not define EE/VSync ordering.
        // During a hidden diagnostic trace, present sparsely and always once
        // after a requested stop so TakeScreenshot still captures the final GS
        // state.  Normal interactive runs retain the frame-by-frame path.
        const bool presentThisLoop = !diagnosticFast || isStopRequested() ||
                                     (((++diagnosticFastFrameCounter % 120u) == 0u) && diagnosticPadButtons == 0xffffu);
        if (presentThisLoop)
        {
            uint32_t presentWidth = FB_WIDTH;
            uint32_t presentHeight = DEFAULT_DISPLAY_HEIGHT;
            bool presentUsedPreferred = false;

            static const bool forceCpuUploadForDiag = [] {
                const char *v = std::getenv("GT3_FRAME_INTEGRITY_DIAG");
                return v && v[0] == '1';
            }();
            bool uploadedCpuFrame = false;
            bool drawGpuHd = false;
#if defined(_WIN32)
            static uint64_t s_lastGpuFrameVsync = 0u;
            const bool gpuActive3D = gpuRendererReady && gs_gpu::GpuFrameBridge::instance().isActive3D();
            const bool gpuActiveMenu = gpuRendererReady && !gpuActive3D &&
                                       (videoFilterMode == 0) &&
                                       gs_gpu::GpuFrameBridge::instance().isActiveMenu();
            if (gpuActive3D || gpuActiveMenu)
            {
                const int wantScale = gs_gpu::GpuFrameBridge::instance().scaleFactor();
                const bool gotNewGpuFrame = gs_gpu::GpuFrameBridge::instance().acquireLatest(lastRenderedGpuSeq, activeGpuFrame);
                const uint64_t curVsync = m_eeScheduler->currentVSyncTick();
                if (gotNewGpuFrame || s_lastGpuFrameVsync == 0u)
                {
                    s_lastGpuFrameVsync = curVsync;
                }
                else if (gpuActive3D && curVsync > s_lastGpuFrameVsync + 12u)
                {
                    s_lastGpuFrameVsync = curVsync;
                    m_gs.latchHostPresentationFrame(false);
                }
                const bool scaleChanged = gpuHasRenderedFrame &&
                                          (gpuRenderer.width() != 640u * static_cast<uint32_t>(wantScale));
                if (gotNewGpuFrame || scaleChanged)
                {
                    // All menu HOST->LOCAL & LOCAL->LOCAL blits are now captured directly inside
                    // activeGpuFrame in exact GS draw order, eliminating stale 256p backdrop ghosts!
                    const bool needsFallbackBg =
                        (activeGpuFrame.isMenuScene &&
                         activeGpuFrame.vertices.size() < 24u &&
                         (activeGpuFrame.calls.empty() || activeGpuFrame.calls[0].texW < 512u));
                    if (needsFallbackBg && !uploadedCpuFrame)
                    {
                        UploadFrame(frameTex, this, presentWidth, presentHeight, &presentUsedPreferred);
                        uploadedCpuFrame = true;
                    }
                    const GLuint bgTex = needsFallbackBg ? static_cast<GLuint>(frameTex.id) : 0u;
                    const float bgU1 = static_cast<float>(std::max<uint32_t>(1u, presentWidth)) / static_cast<float>(FB_WIDTH);
                    const float bgV1 = static_cast<float>(std::max<uint32_t>(1u, presentHeight)) / static_cast<float>(FB_HEIGHT);
                    if (gpuRenderer.renderFrame(activeGpuFrame, wantScale, bgTex, bgU1, bgV1))
                        gpuHasRenderedFrame = true;
                }
                drawGpuHd = gpuHasRenderedFrame && (gpuRenderer.resolvedTextureId() != 0u) &&
                            (gpuActive3D || gpuActiveMenu);
            }
            else
            {
                gpuHasRenderedFrame = false;
                s_lastGpuFrameVsync = 0u;
            }
#endif
            if (!uploadedCpuFrame && (!drawGpuHd || forceCpuUploadForDiag))
            {
                UploadFrame(frameTex, this, presentWidth, presentHeight, &presentUsedPreferred);
            }

            const float srcWidth = static_cast<float>(std::max<uint32_t>(1u, presentWidth));
            const float srcHeight = static_cast<float>(std::max<uint32_t>(1u, presentHeight));
            const Rectangle srcRect{0.0f, 0.0f, srcWidth, srcHeight};

            const bool useCrispMenu = (!drawGpuHd && videoFilterMode == 0 && crispMenuShaderReady);
            const bool useSmoothFxaa = (!drawGpuHd && videoFilterMode == 1 && ultraHdReady);
            const bool useMenuHd2Pass = (useCrispMenu && menuHd2PassReady);
            if (useMenuHd2Pass)
            {
                if (crispActiveSizeLoc >= 0)
                {
                    const float activeSize[2] = {srcWidth, srcHeight};
                    SetShaderValue(crispMenuShader, crispActiveSizeLoc, activeSize, SHADER_UNIFORM_VEC2);
                }
                if (crispSourceHeightLoc >= 0)
                {
                    float sourceHeightF = srcHeight;
                    {
                        const auto &gsRegs = m_memory.gs();
                        // Interlaced Frame Mode (menus: 640x256->448) duplicates scanlines in frameTex,
                        // whereas Field Mode cinematics now preserve full 448p progressive lines!
                        const bool interlacedFrame = ((gsRegs.smode2 & 1ull) != 0ull) &&
                                                     (((gsRegs.smode2 >> 1) & 1ull) != 0ull);
                        const uint64_t disp64 = ((gsRegs.pmode & 2ull) != 0ull) ? gsRegs.display2 : gsRegs.display1;
                        const uint32_t rawDh = static_cast<uint32_t>((disp64 >> 44) & 0x07FFu) + 1u;
                        const uint32_t magv = static_cast<uint32_t>((disp64 >> 27) & 0x03u);
                        const uint32_t vertDiv = (magv + 1u) * (interlacedFrame ? 2u : 1u);
                        if (vertDiv > 1u && rawDh >= 64u)
                        {
                            const uint32_t sh = std::max<uint32_t>(1u, rawDh / vertDiv);
                            if (sh < presentHeight)
                                sourceHeightF = static_cast<float>(sh);
                        }
                    }
                    SetShaderValue(crispMenuShader, crispSourceHeightLoc, &sourceHeightF, SHADER_UNIFORM_FLOAT);
                    if (menuHdStepScaleLoc >= 0)
                    {
                        const float stepY = (sourceHeightF < srcHeight - 1.0f) ? 4.0f : 2.5f;
                        const float stepScale[2] = {2.5f, stepY};
                        SetShaderValue(menuHdAaShader, menuHdStepScaleLoc, stepScale, SHADER_UNIFORM_VEC2);
                    }
                }
                const Rectangle hdDstRect{0.0f, 0.0f, srcWidth * static_cast<float>(kHdMenuScale), srcHeight * static_cast<float>(kHdMenuScale)};
                BeginTextureMode(hdMenuTarget);
                ClearBackground(BLACK);
                BeginShaderMode(crispMenuShader);
                DrawTexturePro(frameTex, srcRect, hdDstRect, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
                EndShaderMode();
                EndTextureMode();
            }
            else if (useSmoothFxaa)
            {
                BeginTextureMode(fxaaTarget);
                ClearBackground(BLACK);
                BeginShaderMode(fxaaShader);
                DrawTexturePro(frameTex, srcRect, srcRect, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
                EndShaderMode();
                EndTextureMode();
            }

            BeginDrawing();
            ClearBackground(BLACK);
            const float screenWidth = static_cast<float>(GetScreenWidth());
            const float screenHeight = static_cast<float>(GetScreenHeight());
            static bool s_widescreenFill = (std::getenv("GT3_FORCE_4_3") == nullptr);
            static const bool s_autoWideModeAllowed = (std::getenv("GT3_NO_AUTO_WIDEMODE") == nullptr);
            if (!isDiagnosticRunForFilter && IsKeyPressed(KEY_F7))
            {
                s_widescreenFill = !s_widescreenFill;
                std::cerr << "[GT3-video] Proporcao de tela: "
                          << (s_widescreenFill ? "Widescreen 16:9 Nativo (Sem Barras)" : "4:3 Original") << std::endl;
            }
            const bool fillFullScreen = (!isDiagnosticRunForFilter && s_widescreenFill);
            // Sync GT3 PAL (SCES_502.94) native 16:9 widescreen camera & HUD (0x002F587C + GameWork+0x2FF38)
            // so 3D cars, wheels, track, and tachometer/speedometer gauges have true 16:9 proportions!
            if (!isDiagnosticRunForFilter && s_autoWideModeAllowed)
            {
                if (uint8_t *rdram = m_memory.getRDRAM())
                {
                    uint32_t sigInst = 0u;
                    std::memcpy(&sigInst, rdram + 0x0018B864u, sizeof(sigInst));
                    if (sigInst == 0x8C62587Cu) // lw $v0, 0x587c($v1) in GT3 PAL aspect ratio getter
                    {
                        const uint32_t wantWide = fillFullScreen ? 1u : 0u;
                        uint32_t curWide = 0u;
                        std::memcpy(&curWide, rdram + 0x002F587Cu, sizeof(curWide));
                        if (curWide != wantWide)
                        {
                            std::memcpy(rdram + 0x002F587Cu, &wantWide, sizeof(wantWide));
                        }
                        static int s_lastSyncedWideOption = -1;
                        static uint32_t s_lastSyncedGameWork = 0u;
                        uint32_t gameWorkPtr = 0u;
                        std::memcpy(&gameWorkPtr, rdram + 0x0035442Cu, sizeof(gameWorkPtr));
                        const uint32_t gwPhys = gameWorkPtr & PS2_RAM_MASK;
                        if (gwPhys >= 0x00100000u && (gwPhys + 0x0002FF3Cu) <= PS2_RAM_SIZE)
                        {
                            if (s_lastSyncedWideOption != static_cast<int>(wantWide) ||
                                s_lastSyncedGameWork != gwPhys)
                            {
                                std::memcpy(rdram + gwPhys + 0x0002FF38u, &wantWide, sizeof(wantWide));
                                s_lastSyncedWideOption = static_cast<int>(wantWide);
                                s_lastSyncedGameWork = gwPhys;
                            }
                        }
                    }
                }
            }
            const float scale = std::min(screenWidth / srcWidth, screenHeight / srcHeight);
            const float dstWidth = fillFullScreen ? screenWidth : (srcWidth * scale);
            const float dstHeight = fillFullScreen ? screenHeight : (srcHeight * scale);
            const Rectangle dstRect{
                fillFullScreen ? 0.0f : (screenWidth - dstWidth) * 0.5f,
                fillFullScreen ? 0.0f : (screenHeight - dstHeight) * 0.5f,
                dstWidth,
                dstHeight};
#if defined(_WIN32)
            if (drawGpuHd)
            {
                Texture2D gpuTex{};
                gpuTex.id = gpuRenderer.resolvedTextureId();
                gpuTex.width = static_cast<int>(gpuRenderer.width());
                gpuTex.height = static_cast<int>(gpuRenderer.height());
                gpuTex.mipmaps = 1;
                gpuTex.format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8;
                const Rectangle gpuSrcRect{
                    0.0f,
                    0.0f,
                    static_cast<float>(gpuTex.width),
                    -static_cast<float>(gpuTex.height)};
                if (videoFilterMode == 0 && gpuHdShaderReady && gpuTex.width > 0 && gpuTex.height > 0)
                {
                    if (gpuHdTexelLoc >= 0)
                    {
                        const float ts[2] = {1.0f / static_cast<float>(gpuTex.width), 1.0f / static_cast<float>(gpuTex.height)};
                        SetShaderValue(gpuHdShader, gpuHdTexelLoc, ts, SHADER_UNIFORM_VEC2);
                    }
                    BeginShaderMode(gpuHdShader);
                    DrawTexturePro(gpuTex, gpuSrcRect, dstRect, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
                    EndShaderMode();
                }
                else
                {
                    DrawTexturePro(gpuTex, gpuSrcRect, dstRect, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
                }
            }
            else
#endif
            if (useMenuHd2Pass)
            {
                const float hdW = srcWidth * static_cast<float>(kHdMenuScale);
                const float hdH = srcHeight * static_cast<float>(kHdMenuScale);
                const Rectangle hdSrcRect{
                    0.0f,
                    static_cast<float>(FB_HEIGHT * kHdMenuScale) - hdH,
                    hdW,
                    -hdH};
                BeginShaderMode(menuHdAaShader);
                DrawTexturePro(hdMenuTarget.texture, hdSrcRect, dstRect, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
                EndShaderMode();
            }
            else if (useCrispMenu)
            {
                if (crispActiveSizeLoc >= 0)
                {
                    const float activeSize[2] = {srcWidth, srcHeight};
                    SetShaderValue(crispMenuShader, crispActiveSizeLoc, activeSize, SHADER_UNIFORM_VEC2);
                }
                if (crispSourceHeightLoc >= 0)
                {
                    float sourceHeightF = srcHeight;
                    {
                        const auto &gsRegs = m_memory.gs();
                        // Interlaced Frame Mode (menus: 640x256->448) duplicates scanlines in frameTex,
                        // whereas Field Mode cinematics now preserve full 448p progressive lines!
                        const bool interlacedFrame = ((gsRegs.smode2 & 1ull) != 0ull) &&
                                                     (((gsRegs.smode2 >> 1) & 1ull) != 0ull);
                        const uint64_t disp64 = ((gsRegs.pmode & 2ull) != 0ull) ? gsRegs.display2 : gsRegs.display1;
                        const uint32_t rawDh = static_cast<uint32_t>((disp64 >> 44) & 0x07FFu) + 1u;
                        const uint32_t magv = static_cast<uint32_t>((disp64 >> 27) & 0x03u);
                        const uint32_t vertDiv = (magv + 1u) * (interlacedFrame ? 2u : 1u);
                        if (vertDiv > 1u && rawDh >= 64u)
                        {
                            const uint32_t sh = std::max<uint32_t>(1u, rawDh / vertDiv);
                            if (sh < presentHeight)
                                sourceHeightF = static_cast<float>(sh);
                        }
                    }
                    SetShaderValue(crispMenuShader, crispSourceHeightLoc, &sourceHeightF, SHADER_UNIFORM_FLOAT);
                    if (menuHdStepScaleLoc >= 0)
                    {
                        const float stepY = (sourceHeightF < srcHeight - 1.0f) ? 4.0f : 2.5f;
                        const float stepScale[2] = {2.5f, stepY};
                        SetShaderValue(menuHdAaShader, menuHdStepScaleLoc, stepScale, SHADER_UNIFORM_VEC2);
                    }
                }
                BeginShaderMode(crispMenuShader);
                DrawTexturePro(frameTex, srcRect, dstRect, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
                EndShaderMode();
            }
            else if (useSmoothFxaa)
            {
                const Rectangle fxaaSrcRect{
                    0.0f,
                    static_cast<float>(FB_HEIGHT) - srcHeight,
                    srcWidth,
                    -srcHeight};
                BeginShaderMode(bicubicShader);
                DrawTexturePro(fxaaTarget.texture, fxaaSrcRect, dstRect, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
                EndShaderMode();
            }
            else
            {
                DrawTexturePro(frameTex, srcRect, dstRect, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
            }
            if (m_debugUiInitialized && m_debugUiDrawCallback)
            {
                m_debugUiDrawCallback(*this, m_debugUiUserData);
            }
            ps2_online_overlay::drawOverlay();
            EndDrawing();
            if (!pendingScreenshotPath.empty())
            {
                // raylib reads the front buffer. EndDrawing swaps the freshly
                // rendered back buffer to the front, so capture only afterward.
                TakeScreenshot(pendingScreenshotPath.c_str());
                {
                    std::vector<uint8_t> latchedPx;
                    uint32_t lw = 0u, lh = 0u, ldf = 0u, lsf = 0u;
                    bool lpref = false;
                    if (m_gs.copyLatchedHostPresentationFrame(latchedPx, lw, lh, &ldf, &lsf, &lpref) &&
                        !latchedPx.empty() && lw > 0u && lh > 0u)
                    {
                        std::string lout = pendingScreenshotPath;
                        if (lout.size() > 4 && lout.compare(lout.size() - 4, 4, ".png") == 0)
                            lout.resize(lout.size() - 4);
                        lout += "-latched.png";
                        Image limg{latchedPx.data(), static_cast<int>(lw), static_cast<int>(lh), 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
                        ExportImage(limg, lout.c_str());
                        uint64_t lhsh = 14695981039346656037ull;
                        for (size_t i = 0; i < latchedPx.size(); i += 64u)
                        {
                            lhsh ^= latchedPx[i];
                            lhsh *= 1099511628211ull;
                        }
                        std::cerr << "[GT3-test] latched-captured=" << lout
                                  << " dfbp=" << ldf << " sfbp=" << lsf << " pref=" << (lpref ? 1 : 0)
                                  << " hash=0x" << std::hex << lhsh << std::dec << std::endl;
                    }
                }
                screenshotTaken = true;
                std::cerr << "[GT3-test] screenshot-captured=" << pendingScreenshotPath << std::endl;
                pendingScreenshotPath.clear();
            }

            if (IsKeyPressed(KEY_F9))
            {
                videoFilterMode = (videoFilterMode + 1) % 3;
                SetTextureFilter(frameTex, videoFilterMode == 2 ? TEXTURE_FILTER_POINT : TEXTURE_FILTER_BILINEAR);
#if defined(_WIN32)
                gs_gpu::GpuFrameBridge::instance().setMenuGpuEnabled(videoFilterMode == 0);
#endif
                const char *modeName = (videoFilterMode == 0 && crispMenuShaderReady)
                                           ? "Ultra Nitidez (Lanczos-2 + FidelityFX CAS)"
                                           : (videoFilterMode == 1 && ultraHdReady
                                                  ? "Suave (FXAA + Bicubic)"
                                                  : (videoFilterMode == 2 ? "Original (Pixel 1:1)" : "Suave (Bilinear)"));
                std::cerr << "[GT3-video] Filtro de imagem: " << modeName << std::endl;
            }

#if defined(_WIN32)
            if (gpuRendererReady && IsKeyPressed(KEY_F10))
            {
                auto &bridge = gs_gpu::GpuFrameBridge::instance();
                if (!bridge.isEnabled())
                {
                    bridge.setScaleFactor(3);
                    bridge.setEnabled(true);
                    std::cerr << "[GT3-GPU] Renderizador: GPU 3x HD (1920x1344, MSAA 4x, AF 16x)\n";
                }
                else if (bridge.scaleFactor() == 3)
                {
                    bridge.setScaleFactor(4);
                    std::cerr << "[GT3-GPU] Renderizador: GPU 4x Ultra (2560x1792, MSAA 4x, AF 16x)\n";
                }
                else if (bridge.scaleFactor() == 4)
                {
                    bridge.setScaleFactor(2);
                    std::cerr << "[GT3-GPU] Renderizador: GPU 2x HD (1280x896, MSAA 4x, AF 16x)\n";
                }
                else
                {
                    bridge.setEnabled(false);
                    std::cerr << "[GT3-GPU] Renderizador: CPU Nativo (640x448 + FXAA/Bicubic)\n";
                }
            }
#endif

            if (IsKeyPressed(KEY_F11) || ((IsKeyDown(KEY_LEFT_ALT) || IsKeyDown(KEY_RIGHT_ALT)) && IsKeyPressed(KEY_ENTER)))
            {
                ToggleFullscreen();
            }

            {
                static const char *const hangLogPath = std::getenv("GT3_HANG_LOG");
                static uint64_t s_lastHangGif = 0u;
                static uint64_t s_lastHangSync = 0u;
                static double s_lastGifAdvanceAt = 0.0;
                static double s_lastSyncAdvanceAt = 0.0;
                static double s_vifIntStuckSince = -1.0;
                static double s_lastHangDumpAt = -100.0;
                static double s_lastHangPollAt = -1.0;
                const bool manualHangDump = IsKeyPressed(KEY_F12);
                if (manualHangDump || (hangLogPath && hangLogPath[0] != '\0' && (elapsed - s_lastHangPollAt) >= 1.0))
                {
                    s_lastHangPollAt = elapsed;
                    const uint64_t curGif = m_memory.gifCopyCount();
                    const uint32_t curVifStat = m_memory.readIORegister(0x10003c00u);
                    if ((curVifStat & (1u << 11)) != 0u)
                    {
                        if (s_vifIntStuckSince < 0.0)
                            s_vifIntStuckSince = elapsed;
                    }
                    else
                    {
                        s_vifIntStuckSince = -1.0;
                    }
                    uint64_t curSync = 0u;
                    uint32_t curActSc = 0u;
                    uint32_t curPendSc = 0u;
                    if (m_memory.getRDRAM())
                    {
                        std::memcpy(&curSync, m_memory.getRDRAM() + 0x4a8380u, sizeof(curSync));
                        std::memcpy(&curActSc, m_memory.getRDRAM() + 0x352490u, sizeof(curActSc));
                        std::memcpy(&curPendSc, m_memory.getRDRAM() + 0x352494u, sizeof(curPendSc));
                    }
                    if (curGif != s_lastHangGif || s_lastGifAdvanceAt == 0.0)
                    {
                        s_lastHangGif = curGif;
                        s_lastGifAdvanceAt = elapsed;
                    }
                    if (curSync != s_lastHangSync || s_lastSyncAdvanceAt == 0.0)
                    {
                        s_lastHangSync = curSync;
                        s_lastSyncAdvanceAt = elapsed;
                    }
                    const bool gifStalled = (curActSc != 0u && curGif > 100u && (elapsed - s_lastGifAdvanceAt) >= 6.0);
                    const bool syncStalled = (curActSc != 0u && curSync > 100u && (elapsed - s_lastSyncAdvanceAt) >= 6.0);
                    const bool vifStalled = (curActSc != 0u && s_vifIntStuckSince >= 0.0 && (elapsed - s_vifIntStuckSince) >= 6.0);
                    if (manualHangDump || ((gifStalled || syncStalled || vifStalled) && (elapsed - s_lastHangDumpAt) >= 15.0))
                    {
                        s_lastHangDumpAt = elapsed;
                        const char *reason = manualHangDump ? "f12" : (vifStalled ? "vif1_int_stall" : (gifStalled ? "gif_stall" : "sync_stall"));
                        const char *outPath = (hangLogPath && hangLogPath[0] != '\0') ? hangLogPath : "ultimo_hang.log";
                        std::ofstream hf(outPath, std::ios::app);
                        if (hf)
                        {
                            auto r32s = [&](uint32_t a) -> uint32_t {
                                uint32_t v = 0u;
                                if (m_memory.getRDRAM() && a + 4u <= PS2_RAM_SIZE)
                                    std::memcpy(&v, m_memory.getRDRAM() + a, 4u);
                                return v;
                            };
                            hf << "=== [GT3-HANG] reason=" << reason
                               << " elapsed=" << elapsed
                               << " gif_copies=" << curGif
                               << " vsync=" << (m_eeScheduler ? m_eeScheduler->currentVSyncTick() : 0ull)
                               << " sync_counter=" << curSync
                               << " active_scene=0x" << std::hex << curActSc
                               << " pending_scene=0x" << curPendSc
                               << " bgm_state=" << r32s(0x4A8CA0u)
                               << " bgm_cmd=" << std::dec << r32s(0x4A8CB4u)
                               << " mov_act=" << r32s(0x354CC8u)
                               << " pending_rpc=" << (hasPendingIopRpc() ? 1 : 0)
                               << " ===\n";
                            hf << "[GT3-VIF1-STATE] stat=0x" << std::hex << m_memory.readIORegister(0x10003c00u)
                               << " code=0x" << m_memory.readIORegister(0x10003c80u)
                               << " err=0x" << m_memory.readIORegister(0x10003c20u)
                               << " d1_chcr=0x" << m_memory.readIORegister(0x10009000u)
                               << " d1_qwc=0x" << m_memory.readIORegister(0x10009020u)
                               << " d2_chcr=0x" << m_memory.readIORegister(0x1000a000u)
                               << " d2_qwc=0x" << m_memory.readIORegister(0x1000a020u)
                               << " dstat=0x" << m_memory.readIORegister(0x1000e010u)
                               << " intc_stat=0x" << m_memory.readIORegister(0x1000f000u)
                               << " intc_mask=0x" << m_memory.readIORegister(0x1000f010u)
                               << std::dec << "\n";
                            if (m_eeScheduler)
                            {
                                const auto eeSnap = m_eeScheduler->snapshot();
                                hf << "[GT3-EE] cycles=" << eeSnap.eeCycle
                                   << " running=" << eeSnap.runningThreadId
                                   << " debug_pc=0x" << std::hex << m_debugPc.load()
                                   << " debug_ra=0x" << m_debugRa.load() << std::dec << "\n";
                                for (const auto &th : eeSnap.threads)
                                {
                                    hf << "[GT3-EE-thread] id=" << th.id
                                       << " status=" << static_cast<int>(th.status)
                                       << " wait=" << static_cast<int>(th.waitReason) << ':' << th.waitId
                                       << " ext=0x" << std::hex << th.externalWaitType << ':' << th.externalWaitToken
                                       << std::dec << " prio=" << th.currentPriority
                                       << " pc=0x" << std::hex << th.pc
                                       << " ra=0x" << th.ra
                                       << std::dec << " inv=" << th.invocationDepth << "\n";
                                }
                            }
                            ps2_vif1_stall::dumpSyncEvents(hf);
                            hf.flush();
                        }
                        ps2_syscalls::logPendingIopRpc(this);
                        std::cerr << "[GT3-HANG] snapshot gravado em " << outPath << " (" << reason << ")\n";
                    }
                }
            }

            if (WindowShouldClose())
            {
                RUNTIME_LOG("[run] window close requested, breaking out of loop");
                requestStop();
                break;
            }
        }
    }
    }
    catch (const std::exception &e)
    {
        std::cerr << "[host-loop] exception caught: " << e.what() << std::endl;
        requestStop();
    }
    catch (...)
    {
        std::cerr << "[host-loop] unknown exception caught" << std::endl;
        requestStop();
    }

    requestStop();
    if (gameThread.joinable())
    {
        gameThread.join();
    }
    drainGsTrace();
    if (const char *dumpFbpEnv = std::getenv("GT3_TEST_DUMP_FBP"))
    {
        std::string list(dumpFbpEnv);
        std::string stem = std::getenv("GT3_TEST_SCREENSHOT") ? std::getenv("GT3_TEST_SCREENSHOT") : "teste-frame.png";
        if (stem.size() > 4 && stem.compare(stem.size() - 4, 4, ".png") == 0)
            stem.resize(stem.size() - 4);
        size_t pos = 0;
        while (pos < list.size())
        {
            size_t next = list.find(',', pos);
            if (next == std::string::npos)
                next = list.size();
            const uint32_t fbp = static_cast<uint32_t>(std::strtoul(list.substr(pos, next - pos).c_str(), nullptr, 0));
            pos = next + 1;
            const int w = 640, h = 448;
            std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4u);
            for (int y = 0; y < h; ++y)
            {
                for (int x = 0; x < w; ++x)
                {
                    const uint32_t px = m_gs.ReadVram(0u, fbp * 32u, 10u, static_cast<uint32_t>(x), static_cast<uint32_t>(y));
                    uint8_t *o = &rgba[(static_cast<size_t>(y) * w + x) * 4u];
                    o[0] = static_cast<uint8_t>(px);
                    o[1] = static_cast<uint8_t>(px >> 8);
                    o[2] = static_cast<uint8_t>(px >> 16);
                    o[3] = 255u;
                }
            }
            Image img{rgba.data(), w, h, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
            const std::string out = stem + "-fbp" + std::to_string(fbp) + ".png";
            ExportImage(img, out.c_str());
            std::cerr << "[GT3-test] fbp-dump-postjoin=" << out << std::endl;
        }
    }
    if (diagnosticPad)
    {
        const auto pad = ps2_stubs::getPadDebugSnapshot();
        for (size_t port = 0; port < ps2_stubs::kPadDebugPortCount; ++port)
            std::cerr << "[GT3-pad-test] port=" << port << " open=" << pad.ports[port][0].open
                << " reads=" << pad.ports[port][0].readCount << " override=" << pad.ports[port][0].lastUsedOverride << std::endl;
        ps2_stubs::clearPadOverrideState();
    }

    if (diagnosticLimit > 0.0)
    {
        const auto snapshot = iopDebugSnapshot();
        std::cerr << "[GT3-IOP] cycles=" << snapshot.emulatorCycles
                  << " instructions=" << snapshot.emulatorInstructions
                  << " modules=" << snapshot.emulatorLoadedModules
                  << " threads=" << snapshot.emulatorThreads
                  << " rpc_servers=" << snapshot.emulatorRpcServers << std::endl;
        for (const auto &message : snapshot.diagnostics)
            std::cerr << "[GT3-IOP] " << message << std::endl;
        const auto ee = m_eeScheduler->snapshot();
        std::cerr << "[GT3-VIF1-STATE] stat=0x" << std::hex << m_memory.readIORegister(0x10003c00u)
                  << " code=0x" << m_memory.readIORegister(0x10003c80u)
                  << " err=0x" << m_memory.readIORegister(0x10003c20u)
                  << " mark=0x" << m_memory.readIORegister(0x10003c30u)
                  << " top=0x" << m_memory.readIORegister(0x10003ce0u)
                  << " tops=0x" << m_memory.readIORegister(0x10003cc0u)
                  << " chcr=0x" << m_memory.readIORegister(0x10009000u)
                  << " qwc=0x" << m_memory.readIORegister(0x10009020u)
                  << " dstat=0x" << m_memory.readIORegister(0x1000e010u)
                  << " intc_stat=0x" << m_memory.readIORegister(0x1000f000u)
                  << " intc_mask=0x" << m_memory.readIORegister(0x1000f010u)
                  << std::dec << std::endl;
        if (const char *dumpPath = std::getenv("GT3_TEST_RDRAM_DUMP"))
        {
            std::ofstream dump(dumpPath, std::ios::binary);
            dump.write(reinterpret_cast<const char *>(m_memory.getRDRAM()), PS2_RAM_SIZE);
            std::cerr << "[GT3-RDRAM-DUMP] path=" << dumpPath << " ok=" << static_cast<bool>(dump) << std::endl;
        }
        const auto gsDiagnostic = m_gs.getDebugSnapshot();
        const auto &gsRegisters = m_memory.gs();
        std::cerr << "[GT3-GS] native_images=" << m_gs.nativeImageUploadCount()
                  << " native_packets=" << m_gs.nativePackedGIFPacketCount()
                  << " gif_copies=" << m_memory.gifCopyCount()
                  << " vsync=" << m_eeScheduler->currentVSyncTick()
                  << " frame=" << gsDiagnostic.hostPresentationWidth << 'x' << gsDiagnostic.hostPresentationHeight
                  << " dispfb1=0x" << std::hex << gsRegisters.dispfb1
                  << " display1=0x" << gsRegisters.display1
                  << " frame0_fbp=0x" << gsDiagnostic.ctx[0].frame.fbp
                  << " frame0_psm=0x" << static_cast<unsigned>(gsDiagnostic.ctx[0].frame.psm)
                  << " frame0_fbw=0x" << gsDiagnostic.ctx[0].frame.fbw
                  << " pmode=0x" << gsRegisters.pmode << " smode2=0x" << gsRegisters.smode2
                  << " dispfb2=0x" << gsRegisters.dispfb2 << " display2=0x" << gsRegisters.display2
                  << " tex0_psm=0x" << static_cast<unsigned>(gsDiagnostic.ctx[0].tex0.psm)
                  << " tex0_tbp=0x" << gsDiagnostic.ctx[0].tex0.tbp0
                  << " tex0_cbp=0x" << gsDiagnostic.ctx[0].tex0.cbp
                  << " tex0_cpsm=0x" << static_cast<unsigned>(gsDiagnostic.ctx[0].tex0.cpsm)
                  << " tex0_csm=0x" << static_cast<unsigned>(gsDiagnostic.ctx[0].tex0.csm)
                  << " preferred=" << gsDiagnostic.hostPresentationUsedPreferred
                  << " display_fbp=0x" << gsDiagnostic.hostPresentationDisplayFbp
                  << " source_fbp=0x" << gsDiagnostic.hostPresentationSourceFbp
                  << " transfer_dbp=0x" << gsDiagnostic.bitbltbuf.dbp
                  << " transfer_psm=0x" << static_cast<unsigned>(gsDiagnostic.bitbltbuf.dpsm)
                  << " transfer_pixels=0x" << gsDiagnostic.transferCopiedPixels << "/0x" << gsDiagnostic.transferTotalPixels
                  << std::dec << std::endl;
        uint64_t syncCounter = 0;
        std::memcpy(&syncCounter, m_memory.getRDRAM() + 0x4a8380u, sizeof(syncCounter));
        std::cerr << "[GT3-EE] cycles=" << ee.eeCycle << " running=" << ee.runningThreadId
                  << " sync_counter=" << syncCounter << std::endl;
        {
            auto w = [&](uint32_t a) { uint32_t v = 0; std::memcpy(&v, m_memory.getRDRAM() + a, 4); return v; };
            auto r8 = [&](uint32_t a) -> uint32_t {
                try { return m_memory.read8(a); } catch (...) { return 0xff; }
            };
            std::cerr << "[GT3-MOVIE] 4A9018=" << w(0x4A9018u)
                      << " first_frame_flag(354AB4)=" << w(0x354AB4u)
                      << " stop_flag(354ABC)=" << w(0x354ABCu)
                      << " act_flag(354CC8)=" << w(0x354CC8u)
                      << " ffmode=" << r8(0x4A841Bu)
                      << " fld14=" << r8(0x4A8394u)
                      << " fldSP=" << r8(0x700031BCu)
                      << std::endl;
            std::cerr << "[GT3-SCENE-STATE] gp_4e80=" << w(0x3544F0u)
                      << " active_scene=0x" << std::hex << w(0x352490u)
                      << " pending_scene=0x" << w(0x352494u)
                      << " thid=" << std::dec << w(0x352498u)
                      << " ring_4a8910=0x" << std::hex << w(0x4A8910u)
                      << " bgm_state=" << w(0x4A8CA0u)
                      << " bgm_paddr=" << w(0x4A8CA4u)
                      << " bgm_cmd=" << std::dec << w(0x4A8CA4u + 0x10u)
                      << " bgm_serve=0x" << std::hex << w(0x4A8CA4u + 0x24u)
                      << " fldSP=" << std::dec << r8(0x700031BCu)
                      << " fld14=" << r8(0x4A8394u)
                      << std::dec << std::endl;
            try
            {
                uint32_t ringBufPtr = m_memory.read32(0x70002350u);
                std::cerr << "[GT3-RING] ringPtr=0x" << std::hex << ringBufPtr;
                if (ringBufPtr != 0)
                {
                    std::cerr << " cap=" << std::dec << m_memory.read32(ringBufPtr + 0x0Cu)
                              << " rindex=" << m_memory.read32(ringBufPtr + 0x10u)
                              << " queued=" << m_memory.read32(ringBufPtr + 0x14u)
                              << " sema_free=" << m_memory.read32(ringBufPtr + 0x18u)
                              << " sema_mtx=" << m_memory.read32(ringBufPtr + 0x1Cu);
                }
                std::cerr << std::dec << std::endl;
            }
            catch (...) {}
        }
        for (const auto &thread : ee.threads)
            std::cerr << "[GT3-EE-thread] id=" << thread.id
                      << " status=" << static_cast<int>(thread.status)
                      << " wait=" << static_cast<int>(thread.waitReason) << ':' << thread.waitId
                      << " external=0x" << std::hex << thread.externalWaitType
                      << ':' << thread.externalWaitToken << std::dec
                      << " priority=" << thread.currentPriority << " pc=0x" << std::hex << thread.pc
                      << " ra=0x" << thread.ra << " entry=0x" << thread.entry
                      << " stack=0x" << thread.stack << "+0x" << thread.stackSize
                      << std::dec << " invocations=" << thread.invocationDepth << std::endl;
        ps2_syscalls::logPendingIopRpc(this);
    }

    if (m_debugUiInitialized && m_debugUiShutdownCallback)
    {
        m_debugUiShutdownCallback(*this, m_debugUiUserData);
        m_debugUiInitialized = false;
    }
    if (!screenshotTaken)
    {
        if (const char *capturePath = std::getenv("GT3_TEST_SCREENSHOT"))
        {
            TakeScreenshot(capturePath);
        }
    }
#if defined(_WIN32)
    gs_gpu::GpuFrameBridge::instance().setEnabled(false);
    gpuRenderer.shutdown();
#endif
    if (menuHdAaShaderReady)
    {
        UnloadShader(menuHdAaShader);
    }
    if (hdMenuTargetReady)
    {
        UnloadRenderTexture(hdMenuTarget);
    }
    if (gpuHdShaderReady)
    {
        UnloadShader(gpuHdShader);
    }
    if (crispMenuShaderReady)
    {
        UnloadShader(crispMenuShader);
    }
    if (bicubicShaderReady)
    {
        UnloadShader(bicubicShader);
    }
    if (fxaaShaderReady)
    {
        UnloadShader(fxaaShader);
    }
    if (fxaaTargetReady)
    {
        UnloadRenderTexture(fxaaTarget);
    }
    UnloadTexture(frameTex);
    CloseWindow();

    RUNTIME_LOG("[run] exiting loop");
}
