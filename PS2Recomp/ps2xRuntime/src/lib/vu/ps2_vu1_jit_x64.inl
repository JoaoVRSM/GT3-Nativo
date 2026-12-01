#pragma once

#if defined(_WIN64) && (defined(__x86_64__) || defined(_M_X64)) && (defined(__SSE4_1__) || defined(__AVX__))

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

namespace ps2_vu1_jit
{
    constexpr uint32_t kMaxVu1CodePairs = 0x4000u / 8u;
    constexpr uint32_t kMaxBlockPairs = 48u;
    constexpr size_t kArenaSize = 8u * 1024u * 1024u;
    constexpr uint32_t kMaxCachedPrograms = 32u;

    struct Vu1InterpreterLayout
    {
        int32_t stateOff = 0;
        int32_t activeVuDataOff = 0;
        int32_t activeVuDataSizeOff = 0;
        int32_t cycleOff = 0;
        int32_t nextCommitCycleOff = 0;
        int32_t maxReadyBusyCycleOff = 0;
        int32_t nextWriteSequenceOff = 0;
        int32_t efuResourceReadyOff = 0;
        int32_t vfActiveMaskOff = 0;
        int32_t flagActiveMaskOff = 0;
        int32_t efuActiveMaskOff = 0;
        int32_t storeActiveMaskOff = 0;
        int32_t viActiveMaskOff = 0;
        int32_t accActiveMaskOff = 0;
        int32_t flagPipelineHasStatusOpsOff = 0;
        int32_t stopRequestedOff = 0;

        int32_t deferredFlagsActiveOff = 0;
        int32_t hasDeferredFlagsOff = 0;
        int32_t deferredLastMacOff = 0;
        int32_t deferredLastStatusOff = 0;
        int32_t deferredStickyStatusOff = 0;

        int32_t lazyFmacActiveOff = 0;
        int32_t lazyLatestReadyValidOff = 0;
        int32_t lazyFmacRingOff = 0;
        int32_t lazyFmacHeadOff = 0;
        int32_t lazyLatestReadyMacOff = 0;
        int32_t lazyLatestReadyStatusOff = 0;
        int32_t lazyStickyAccumOff = 0;

        int32_t lazyEntryStride = 0;
        int32_t lazyReadyCycleOff = 0;
        int32_t lazyIssueCycleOff = 0;
        int32_t lazyMacOff = 0;
        int32_t lazyStatusOff = 0;
        int32_t lazyStickyOff = 0;
        int32_t lazyValidOff = 0;

        int32_t fdivValidOff = 0;
        int32_t fdivReadyCycleOff = 0;
        int32_t efu0ValidOff = 0;
        int32_t efu0ReadyCycleOff = 0;
        int32_t efu0ValueOff = 0;
        int32_t efu1ValidOff = 0;
        int32_t efu1ReadyCycleOff = 0;
        int32_t efu1ValueOff = 0;

        int32_t xgkickActiveOff = 0;
        int32_t vfReadyOff = 0;
        int32_t vfAnyReadyOff = 0;
        int32_t viReadyOff = 0;
        int32_t accReadyOff = 0;
        int32_t accAnyReadyOff = 0;
        int32_t viLatestWriteOff = 0;

        int32_t viBranchBackupValueOff = 0;
        int32_t viBranchBackupRegOff = 0;
        int32_t viBranchBackupValidOff = 0;

        int32_t stateVfOff = 0;
        int32_t stateViOff = 0;
        int32_t stateAccOff = 0;
        int32_t stateQOff = 0;
        int32_t stateIOff = 0;
        int32_t statePcOff = 0;
        int32_t stateCyclesOff = 0;
        int32_t stateEbitOff = 0;
        int32_t stateTopOff = 0;
        int32_t stateItopOff = 0;
        int32_t stateBranchPendingOff = 0;
        int32_t stateBranchTargetOff = 0;
        int32_t stateBranchDelayOff = 0;

        int32_t stateClipOff = 0;
        int32_t stateMacOff = 0;
        int32_t statePOff = 0;
        int32_t stateStatusOff = 0;
        int32_t workingClipOff = 0;
        int32_t flagPipelineOff = 0;
        int32_t flagEntryStride = 0;
        int32_t flagReadyCycleOff = 0;
        int32_t flagIssueCycleOff = 0;
        int32_t flagMacOff = 0;
        int32_t flagStatusOff = 0;
        int32_t flagExtraStickyOff = 0;
        int32_t flagClipOff = 0;
        int32_t flagValidOff = 0;
        int32_t flagWritesMacOff = 0;
        int32_t flagWritesStatusOff = 0;
        int32_t flagWritesStickyOff = 0;
        int32_t flagWritesClipOff = 0;

        int32_t fdivValueOff = 0;
        int32_t fdivStatusDiOff = 0;

        int32_t viPipelineOff = 0;
        int32_t viEntryStride = 0;
        int32_t viEntryReadyCycleOff = 0;
        int32_t viEntrySeqOff = 0;
        int32_t viEntryValueOff = 0;
        int32_t viEntryRegOff = 0;
        int32_t viEntryValidOff = 0;

        bool initialized = false;
    };

    struct RawDecodedInfo;

    struct alignas(16) Vu1JitContext
    {
        // SSE constants (at fixed low offsets from RBP)
        alignas(16) uint32_t expMask[4];     // 0x7F800000
        alignas(16) uint32_t signMask[4];    // 0x80000000
        alignas(16) uint32_t absMask[4];     // 0x7FFFFFFF
        alignas(16) uint32_t fltMax[4];      // 0x7F7FFFFF
        alignas(16) uint32_t fltMaxMinus1[4]; // 0x7F7FFFFE
        alignas(16) uint32_t fltMinPlus1[4];  // 0x00800001
        alignas(16) uint32_t zeroVec[4];     // 0x00000000
        alignas(16) uint32_t minExp[4];      // 0x01000000
        alignas(16) uint32_t maxExp[4];      // 0x7E000000
        alignas(16) uint32_t cancelShift[4]; // 0x0A000000
        alignas(16) float pos2p31[4];        // 2147483648.0f
        alignas(16) float scaleInv16[4];     // 1/16
        alignas(16) float scaleInv4096[4];   // 1/4096
        alignas(16) float scaleInv32768[4];  // 1/32768
        alignas(16) float scaleMul16[4];     // 16
        alignas(16) float scaleMul4096[4];   // 4096
        alignas(16) float scaleMul32768[4];  // 32768
        alignas(16) float oneVec[4];         // 1.0f
        alignas(16) float upperShadow[4];
        alignas(16) float lowerShadow[4];
        alignas(16) float discardTmp[4];
        alignas(16) uint8_t destReverse[16];
        alignas(16) uint8_t clipPosLut[16];
        alignas(16) uint8_t bitMaskLut[16];

        // Runtime pointers and execution state
        void *self = nullptr;
        void *state = nullptr;
        void *vuData = nullptr;
        void *blockTable = nullptr;
        void *entryNativePtr = nullptr;
        void *jitPostAdvance = nullptr;
        uint64_t *trPostDiagPtr = nullptr;
        const uint8_t *vuCode = nullptr;
        uint32_t codeSize = 0;
        uint32_t codeMask = 0;
        uint32_t dataMask = 0;
        uint32_t microMask = 0;
        uint64_t budgetEnd = 0;
        uint64_t executedPairs = 0;
        uint32_t stopReason = 0; // 0 = budget, 1 = programEnded, 2 = fallback
        uint32_t lazyAllowed = 0;
        uint32_t deferFlags = 0;
        uint32_t hasStatusOps = 1;
        uint32_t savedOldVi = 0;
        uint32_t pendingTaken = 0;
        uint32_t pendingTarget = 0;
        uint32_t branchBackupPresent = 0;
        alignas(16) float vfNormShadow[32][4]{};

        // Scratch state saved across trampolines / lazy XGKICK catch-up
        uint64_t xgkickSyncedCycle = 0;
        uint64_t savedWaitTarget = 0;
        uint32_t xgkickRangeStart = 0;
        uint32_t xgkickRangeLen = 0xFFFFFFFFu;
        uint32_t savedStoreAddr = 0;
        uint32_t savedStorePad = 0;

        struct alignas(8) LazyClipEntry
        {
            uint64_t readyCycle = 0;
            uint32_t clip = 0;
            uint8_t valid = 0;
            uint8_t pad[3]{};
        };
        static_assert(sizeof(LazyClipEntry) == 16, "LazyClipEntry must be 16 bytes");
        LazyClipEntry lazyClipRing[4]{};
        uint32_t lazyClipHead = 0;
        uint32_t lazyClipActive = 0;

        // C++ trampoline pointers
        void (*trampFlushLazyClip)(void *self, void *ctxPtr) = nullptr;
        void (*trampTopCommit)(void *self, uint32_t lazyAllowed) = nullptr;
        void (*trampAdvanceTo)(void *self, uint64_t targetCycle) = nullptr;
        void (*trampPostAdvance)(void *self) = nullptr;
        void (*trampSyncXgkick)(void *self, uint64_t cycle) = nullptr;
        void (*trampWaitXgkickDone)(void *self, uint64_t curCycle, uint64_t budgetEnd) = nullptr;
        void (*trampQueueFmacFlags)(void *self, uint32_t mac, uint32_t status, uint32_t extraSticky) = nullptr;
        void (*trampExecUpperSlow)(void *self, uint32_t upper, float *vfDst, float *accDst) = nullptr;
        void (*trampExecLowerSlow)(void *self, uint32_t lower, uint32_t upper, float *vfDst) = nullptr;
        void (*trampStartXgkick)(void *self, uint32_t qwordAddress) = nullptr;
        void (*trampQueueViWrite)(void *self, uint8_t reg, int32_t value, uint32_t latency) = nullptr;
        void *(*trampCompileBlock)(Vu1JitContext *ctx, uint32_t targetPc) = nullptr;
        bool (*decodePairFn)(void *self, const uint8_t *vuCode, uint32_t pc, RawDecodedInfo *out) = nullptr;

        struct ProgramCache *programCache = nullptr;
        const Vu1InterpreterLayout *layout = nullptr;
    };

    inline void initContextConstants(Vu1JitContext &ctx) noexcept
    {
        for (int i = 0; i < 4; ++i)
        {
            ctx.expMask[i] = 0x7F800000u;
            ctx.signMask[i] = 0x80000000u;
            ctx.absMask[i] = 0x7FFFFFFFu;
            ctx.fltMax[i] = 0x7F7FFFFFu;
            ctx.fltMaxMinus1[i] = 0x7F7FFFFEu;
            ctx.fltMinPlus1[i] = 0x00800001u;
            ctx.zeroVec[i] = 0u;
            ctx.minExp[i] = 0x01000000u;
            ctx.maxExp[i] = 0x7E000000u;
            ctx.cancelShift[i] = 0x0A000000u;
            ctx.pos2p31[i] = 2147483648.0f;
            ctx.scaleInv16[i] = 1.0f / 16.0f;
            ctx.scaleInv4096[i] = 1.0f / 4096.0f;
            ctx.scaleInv32768[i] = 1.0f / 32768.0f;
            ctx.scaleMul16[i] = 16.0f;
            ctx.scaleMul4096[i] = 4096.0f;
            ctx.scaleMul32768[i] = 32768.0f;
            ctx.oneVec[i] = 1.0f;
        }
        static constexpr uint8_t kDestRev[16] = {
            0x0u, 0x8u, 0x4u, 0xCu,
            0x2u, 0xAu, 0x6u, 0xEu,
            0x1u, 0x9u, 0x5u, 0xDu,
            0x3u, 0xBu, 0x7u, 0xFu};
        std::memcpy(ctx.destReverse, kDestRev, 16u);
        static constexpr uint8_t kClipPos[16] = {
            0u, 1u, 4u, 5u, 16u, 17u, 20u, 21u,
            0u, 1u, 4u, 5u, 16u, 17u, 20u, 21u};
        std::memcpy(ctx.clipPosLut, kClipPos, 16u);
        static constexpr uint8_t kBitMasks[16] = {
            1u, 2u, 4u, 8u, 16u, 32u, 64u, 128u,
            0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
        std::memcpy(ctx.bitMaskLut, kBitMasks, 16u);
    }

    inline bool isFloatBitsNormInvariant(uint32_t bits) noexcept
    {
        const uint32_t exp = bits & 0x7F800000u;
        return ((bits & 0x7FFFFFFFu) == 0u) || (exp != 0u && exp != 0x7F800000u);
    }

    struct ProgramKey
    {
        void *owner = nullptr;
        const uint8_t *vuCode = nullptr;
        uint32_t codeSize = 0;
        uint64_t codeGen = 0;
        uint64_t contentHash = 0;
        bool tracked = false;
        bool deferFlags = false;
        bool lazyAllowed = false;
        bool hasStatusOps = true;
        bool allMiscClean = false;

        bool operator==(const ProgramKey &rhs) const noexcept
        {
            return owner == rhs.owner &&
                   vuCode == rhs.vuCode &&
                   codeSize == rhs.codeSize &&
                   codeGen == rhs.codeGen &&
                   contentHash == rhs.contentHash &&
                   tracked == rhs.tracked &&
                   deferFlags == rhs.deferFlags &&
                   lazyAllowed == rhs.lazyAllowed &&
                   hasStatusOps == rhs.hasStatusOps &&
                   allMiscClean == rhs.allMiscClean;
        }
    };

    struct ProgramCache
    {
        ProgramKey key{};
        uint64_t lastUseSeq = 0;
        uint32_t arenaEpoch = 0;
        bool valid = false;
        std::array<void *, kMaxVu1CodePairs> blockTable{};
    };

    // Lightweight x86-64 + SSE4.1 assembler
    struct X64Asm
    {
        enum Reg : uint8_t
        {
            RAX = 0, RCX = 1, RDX = 2, RBX = 3, RSP = 4, RBP = 5, RSI = 6, RDI = 7,
            R8 = 8, R9 = 9, R10 = 10, R11 = 11, R12 = 12, R13 = 13, R14 = 14, R15 = 15
        };
        enum Xmm : uint8_t
        {
            XMM0 = 0, XMM1 = 1, XMM2 = 2, XMM3 = 3, XMM4 = 4, XMM5 = 5
        };

        struct Label
        {
            int32_t targetOffset = -1;
            std::vector<int32_t> fixups;
        };

        struct ArenaReloc
        {
            size_t immOff = 0;
            void *target = nullptr;
        };

        std::vector<uint8_t> code;
        std::vector<ArenaReloc> arenaRelocs;

        void reserve(size_t n) { code.reserve(n); }
        size_t size() const noexcept { return code.size(); }

        void emit8(uint8_t b) { code.push_back(b); }
        void emit16(uint16_t w)
        {
            emit8(static_cast<uint8_t>(w & 0xFFu));
            emit8(static_cast<uint8_t>((w >> 8) & 0xFFu));
        }
        void emit32(uint32_t d)
        {
            emit8(static_cast<uint8_t>(d & 0xFFu));
            emit8(static_cast<uint8_t>((d >> 8) & 0xFFu));
            emit8(static_cast<uint8_t>((d >> 16) & 0xFFu));
            emit8(static_cast<uint8_t>((d >> 24) & 0xFFu));
        }
        void emit64(uint64_t q)
        {
            emit32(static_cast<uint32_t>(q & 0xFFFFFFFFu));
            emit32(static_cast<uint32_t>((q >> 32) & 0xFFFFFFFFu));
        }

        void emitRex(bool w, uint8_t r, uint8_t x, uint8_t b, bool forceRex = false)
        {
            const uint8_t rex = static_cast<uint8_t>(
                0x40u | (w ? 0x08u : 0u) | ((r & 8u) ? 0x04u : 0u) | ((x & 8u) ? 0x02u : 0u) | ((b & 8u) ? 0x01u : 0u));
            if (forceRex || rex != 0x40u)
                emit8(rex);
        }

        void emitModRM(uint8_t mod, uint8_t reg, uint8_t rm)
        {
            emit8(static_cast<uint8_t>(((mod & 3u) << 6) | ((reg & 7u) << 3) | (rm & 7u)));
        }

        void emitSIB(uint8_t scaleBits, uint8_t index, uint8_t base)
        {
            emit8(static_cast<uint8_t>(((scaleBits & 3u) << 6) | ((index & 7u) << 3) | (base & 7u)));
        }

        void emitMemDisp(uint8_t reg, uint8_t base, int32_t disp)
        {
            const bool needSib = ((base & 7u) == 4u);
            if (disp == 0 && (base & 7u) != 5u)
            {
                emitModRM(0, reg, base);
                if (needSib)
                    emitSIB(0, 4, base);
            }
            else if (disp >= -128 && disp <= 127)
            {
                emitModRM(1, reg, base);
                if (needSib)
                    emitSIB(0, 4, base);
                emit8(static_cast<uint8_t>(static_cast<int8_t>(disp)));
            }
            else
            {
                emitModRM(2, reg, base);
                if (needSib)
                    emitSIB(0, 4, base);
                emit32(static_cast<uint32_t>(disp));
            }
        }

        void emitMemIdx(uint8_t reg, uint8_t base, uint8_t idx, uint8_t scaleBits, int32_t disp)
        {
            if (disp == 0 && (base & 7u) != 5u)
            {
                emitModRM(0, reg, 4);
                emitSIB(scaleBits, idx, base);
            }
            else if (disp >= -128 && disp <= 127)
            {
                emitModRM(1, reg, 4);
                emitSIB(scaleBits, idx, base);
                emit8(static_cast<uint8_t>(static_cast<int8_t>(disp)));
            }
            else
            {
                emitModRM(2, reg, 4);
                emitSIB(scaleBits, idx, base);
                emit32(static_cast<uint32_t>(disp));
            }
        }

        void bind(Label &lbl)
        {
            lbl.targetOffset = static_cast<int32_t>(code.size());
            for (int32_t patchOff : lbl.fixups)
            {
                const int32_t rel = lbl.targetOffset - (patchOff + 4);
                std::memcpy(code.data() + patchOff, &rel, 4u);
            }
            lbl.fixups.clear();
        }

        void push(uint8_t r)
        {
            emitRex(false, 0, 0, r);
            emit8(static_cast<uint8_t>(0x50u | (r & 7u)));
        }
        void pop(uint8_t r)
        {
            emitRex(false, 0, 0, r);
            emit8(static_cast<uint8_t>(0x58u | (r & 7u)));
        }
        void ret() { emit8(0xC3u); }

        // Moves (64-bit / 32-bit GPR)
        void movRR64(uint8_t dst, uint8_t src)
        {
            emitRex(true, src, 0, dst);
            emit8(0x89u);
            emitModRM(3, src, dst);
        }
        void movRR32(uint8_t dst, uint8_t src)
        {
            emitRex(false, src, 0, dst);
            emit8(0x89u);
            emitModRM(3, src, dst);
        }
        void movRI32(uint8_t dst, uint32_t imm)
        {
            if (imm == 0u)
            {
                xorRR32(dst, dst);
                return;
            }
            emitRex(false, 0, 0, dst);
            emit8(static_cast<uint8_t>(0xB8u | (dst & 7u)));
            emit32(imm);
        }
        void movRI64(uint8_t dst, uint64_t imm)
        {
            emitRex(true, 0, 0, dst);
            emit8(static_cast<uint8_t>(0xB8u | (dst & 7u)));
            emit64(imm);
        }
        void movRM64(uint8_t dst, uint8_t base, int32_t disp = 0)
        {
            emitRex(true, dst, 0, base);
            emit8(0x8Bu);
            emitMemDisp(dst, base, disp);
        }
        void movRM32(uint8_t dst, uint8_t base, int32_t disp = 0)
        {
            emitRex(false, dst, 0, base);
            emit8(0x8Bu);
            emitMemDisp(dst, base, disp);
        }
        void movsxR32M16(uint8_t dst, uint8_t base, int32_t disp = 0)
        {
            emitRex(false, dst, 0, base);
            emit8(0x0Fu);
            emit8(0xBFu);
            emitMemDisp(dst, base, disp);
        }
        void movsxR32R16(uint8_t dst, uint8_t src)
        {
            emitRex(false, dst, 0, src);
            emit8(0x0Fu);
            emit8(0xBFu);
            emitModRM(3, dst, src);
        }
        void movzxR32M16(uint8_t dst, uint8_t base, int32_t disp = 0)
        {
            emitRex(false, dst, 0, base);
            emit8(0x0Fu);
            emit8(0xB7u);
            emitMemDisp(dst, base, disp);
        }
        void movzxR32M8(uint8_t dst, uint8_t base, int32_t disp = 0)
        {
            emitRex(false, dst, 0, base);
            emit8(0x0Fu);
            emit8(0xB6u);
            emitMemDisp(dst, base, disp);
        }
        void movzxR32Idx8(uint8_t dst, uint8_t base, uint8_t idx, int32_t disp = 0)
        {
            emitRex(false, dst, idx, base);
            emit8(0x0Fu);
            emit8(0xB6u);
            emitMemIdx(dst, base, idx, 0, disp);
        }
        void movRM64Idx8(uint8_t dst, uint8_t base, uint8_t idx, int32_t disp = 0)
        {
            emitRex(true, dst, idx, base);
            emit8(0x8Bu);
            emitMemIdx(dst, base, idx, 3, disp);
        }
        void movMR64(uint8_t base, int32_t disp, uint8_t src)
        {
            emitRex(true, src, 0, base);
            emit8(0x89u);
            emitMemDisp(src, base, disp);
        }
        void movMR32(uint8_t base, int32_t disp, uint8_t src)
        {
            emitRex(false, src, 0, base);
            emit8(0x89u);
            emitMemDisp(src, base, disp);
        }
        void movMI32(uint8_t base, int32_t disp, uint32_t imm)
        {
            emitRex(false, 0, 0, base);
            emit8(0xC7u);
            emitMemDisp(0, base, disp);
            emit32(imm);
        }
        void movMI8(uint8_t base, int32_t disp, uint8_t imm)
        {
            emitRex(false, 0, 0, base);
            emit8(0xC6u);
            emitMemDisp(0, base, disp);
            emit8(imm);
        }
        void leaRM64(uint8_t dst, uint8_t base, int32_t disp)
        {
            emitRex(true, dst, 0, base);
            emit8(0x8Du);
            emitMemDisp(dst, base, disp);
        }
        void leaRM64Idx(uint8_t dst, uint8_t base, uint8_t idx, int32_t disp = 0)
        {
            emitRex(true, dst, idx, base);
            emit8(0x8Du);
            emitMemIdx(dst, base, idx, 0, disp);
        }

        // Integer ALU / Control flow
        void addRI64(uint8_t dst, int32_t imm)
        {
            emitRex(true, 0, 0, dst);
            if (imm >= -128 && imm <= 127)
            {
                emit8(0x83u);
                emitModRM(3, 0, dst);
                emit8(static_cast<uint8_t>(static_cast<int8_t>(imm)));
            }
            else
            {
                emit8(0x81u);
                emitModRM(3, 0, dst);
                emit32(static_cast<uint32_t>(imm));
            }
        }
        void subRI64(uint8_t dst, int32_t imm)
        {
            emitRex(true, 0, 0, dst);
            if (imm >= -128 && imm <= 127)
            {
                emit8(0x83u);
                emitModRM(3, 5, dst);
                emit8(static_cast<uint8_t>(static_cast<int8_t>(imm)));
            }
            else
            {
                emit8(0x81u);
                emitModRM(3, 5, dst);
                emit32(static_cast<uint32_t>(imm));
            }
        }
        void leaAdd64(uint8_t dst, uint8_t base, int32_t imm)
        {
            leaRM64(dst, base, imm);
        }
        void incR64(uint8_t r)
        {
            emitRex(true, 0, 0, r);
            emit8(0xFFu);
            emitModRM(3, 0, r);
        }
        void addRR32(uint8_t dst, uint8_t src)
        {
            emitRex(false, src, 0, dst);
            emit8(0x01u);
            emitModRM(3, src, dst);
        }
        void subRR32(uint8_t dst, uint8_t src)
        {
            emitRex(false, src, 0, dst);
            emit8(0x29u);
            emitModRM(3, src, dst);
        }
        void addRI32(uint8_t dst, int32_t imm)
        {
            emitRex(false, 0, 0, dst);
            if (imm >= -128 && imm <= 127)
            {
                emit8(0x83u);
                emitModRM(3, 0, dst);
                emit8(static_cast<uint8_t>(static_cast<int8_t>(imm)));
            }
            else
            {
                emit8(0x81u);
                emitModRM(3, 0, dst);
                emit32(static_cast<uint32_t>(imm));
            }
        }
        void andRR32(uint8_t dst, uint8_t src)
        {
            emitRex(false, src, 0, dst);
            emit8(0x21u);
            emitModRM(3, src, dst);
        }
        void andRI32(uint8_t dst, uint32_t imm)
        {
            emitRex(false, 0, 0, dst);
            emit8(0x81u);
            emitModRM(3, 4, dst);
            emit32(imm);
        }
        void orRR32(uint8_t dst, uint8_t src)
        {
            emitRex(false, src, 0, dst);
            emit8(0x09u);
            emitModRM(3, src, dst);
        }
        void orMR32(uint8_t base, int32_t disp, uint8_t src)
        {
            emitRex(false, src, 0, base);
            emit8(0x09u);
            emitMemDisp(src, base, disp);
        }
        void orMR8(uint8_t base, int32_t disp, uint8_t src)
        {
            emitRex(false, src, 0, base, src >= 4 && src <= 7);
            emit8(0x08u);
            emitMemDisp(src, base, disp);
        }
        void movMR8(uint8_t base, int32_t disp, uint8_t src)
        {
            emitRex(false, src, 0, base, src >= 4 && src <= 7);
            emit8(0x88u);
            emitMemDisp(src, base, disp);
        }
        void xorRR32(uint8_t dst, uint8_t src)
        {
            emitRex(false, src, 0, dst);
            emit8(0x31u);
            emitModRM(3, src, dst);
        }
        void shlRI32(uint8_t dst, uint8_t imm)
        {
            emitRex(false, 0, 0, dst);
            emit8(0xC1u);
            emitModRM(3, 4, dst);
            emit8(imm);
        }
        void shrRI32(uint8_t dst, uint8_t imm)
        {
            emitRex(false, 0, 0, dst);
            emit8(0xC1u);
            emitModRM(3, 5, dst);
            emit8(imm);
        }
        void cmpRR64(uint8_t lhs, uint8_t rhs)
        {
            emitRex(true, rhs, 0, lhs);
            emit8(0x39u);
            emitModRM(3, rhs, lhs);
        }
        void cmpRM64(uint8_t lhs, uint8_t base, int32_t disp)
        {
            emitRex(true, lhs, 0, base);
            emit8(0x3Bu);
            emitMemDisp(lhs, base, disp);
        }
        void cmpRM32(uint8_t lhs, uint8_t base, int32_t disp)
        {
            emitRex(false, lhs, 0, base);
            emit8(0x3Bu);
            emitMemDisp(lhs, base, disp);
        }
        void cmovbRM64(uint8_t dst, uint8_t base, int32_t disp)
        {
            emitRex(true, dst, 0, base);
            emit8(0x0Fu);
            emit8(0x42u);
            emitMemDisp(dst, base, disp);
        }
        void cmovbRR64(uint8_t dst, uint8_t src)
        {
            emitRex(true, dst, 0, src);
            emit8(0x0Fu);
            emit8(0x42u);
            emitModRM(3, dst, src);
        }
        void cmoveRR32(uint8_t dst, uint8_t src)
        {
            emitRex(false, dst, 0, src);
            emit8(0x0Fu);
            emit8(0x44u);
            emitModRM(3, dst, src);
        }
        void imulRI32(uint8_t dst, uint8_t src, int32_t imm)
        {
            emitRex(false, dst, 0, src);
            if (imm >= -128 && imm <= 127)
            {
                emit8(0x6Bu);
                emitModRM(3, dst, src);
                emit8(static_cast<uint8_t>(static_cast<int8_t>(imm)));
            }
            else
            {
                emit8(0x69u);
                emitModRM(3, dst, src);
                emit32(static_cast<uint32_t>(imm));
            }
        }
        void xorRI32(uint8_t dst, uint32_t imm)
        {
            emitRex(false, 0, 0, dst);
            emit8(0x81u);
            emitModRM(3, 6, dst);
            emit32(imm);
        }
        void bsfRR32(uint8_t dst, uint8_t src)
        {
            emitRex(false, dst, 0, src);
            emit8(0x0Fu);
            emit8(0xBCu);
            emitModRM(3, dst, src);
        }
        void seteR8(uint8_t dst)
        {
            emitRex(false, 0, 0, dst, dst >= 4 && dst <= 7);
            emit8(0x0Fu);
            emit8(0x94u);
            emitModRM(3, 0, dst);
        }
        void setneR8(uint8_t dst)
        {
            emitRex(false, 0, 0, dst, dst >= 4 && dst <= 7);
            emit8(0x0Fu);
            emit8(0x95u);
            emitModRM(3, 0, dst);
        }
        void movzxR32R8(uint8_t dst, uint8_t src)
        {
            emitRex(false, dst, 0, src, src >= 4 && src <= 7);
            emit8(0x0Fu);
            emit8(0xB6u);
            emitModRM(3, dst, src);
        }
        void cmpRR32(uint8_t lhs, uint8_t rhs)
        {
            emitRex(false, rhs, 0, lhs);
            emit8(0x39u);
            emitModRM(3, rhs, lhs);
        }
        void cmpRI32(uint8_t lhs, int32_t imm)
        {
            emitRex(false, 0, 0, lhs);
            if (imm >= -128 && imm <= 127)
            {
                emit8(0x83u);
                emitModRM(3, 7, lhs);
                emit8(static_cast<uint8_t>(static_cast<int8_t>(imm)));
            }
            else
            {
                emit8(0x81u);
                emitModRM(3, 7, lhs);
                emit32(static_cast<uint32_t>(imm));
            }
        }
        void cmpMI8(uint8_t base, int32_t disp, uint8_t imm)
        {
            emitRex(false, 0, 0, base);
            emit8(0x80u);
            emitMemDisp(7, base, disp);
            emit8(imm);
        }
        void cmpMI32(uint8_t base, int32_t disp, uint32_t imm)
        {
            emitRex(false, 0, 0, base);
            emit8(0x81u);
            emitMemDisp(7, base, disp);
            emit32(imm);
        }
        void testRR64(uint8_t lhs, uint8_t rhs)
        {
            emitRex(true, rhs, 0, lhs);
            emit8(0x85u);
            emitModRM(3, rhs, lhs);
        }
        void testRR32(uint8_t lhs, uint8_t rhs)
        {
            emitRex(false, rhs, 0, lhs);
            emit8(0x85u);
            emitModRM(3, rhs, lhs);
        }
        void testRI32(uint8_t r, uint32_t imm)
        {
            emitRex(false, 0, 0, r);
            emit8(0xF7u);
            emitModRM(3, 0, r);
            emit32(imm);
        }
        void jmpR64(uint8_t r)
        {
            emitRex(false, 0, 0, r);
            emit8(0xFFu);
            emitModRM(3, 4, r);
        }
        void callR64(uint8_t r)
        {
            emitRex(false, 0, 0, r);
            emit8(0xFFu);
            emitModRM(3, 2, r);
        }
        void jmp32(Label &lbl)
        {
            emit8(0xE9u);
            if (lbl.targetOffset >= 0)
            {
                const int32_t rel = lbl.targetOffset - static_cast<int32_t>(code.size() + 4);
                emit32(static_cast<uint32_t>(rel));
            }
            else
            {
                lbl.fixups.push_back(static_cast<int32_t>(code.size()));
                emit32(0u);
            }
        }
        void callAbs32(void *target)
        {
            emit8(0xE8u);
            arenaRelocs.push_back({code.size(), target});
            emit32(0u);
        }
        void jmpAbs32(void *target)
        {
            emit8(0xE9u);
            arenaRelocs.push_back({code.size(), target});
            emit32(0u);
        }
        void jcc32(uint8_t cc, Label &lbl)
        {
            emit8(0x0Fu);
            emit8(cc);
            if (lbl.targetOffset >= 0)
            {
                const int32_t rel = lbl.targetOffset - static_cast<int32_t>(code.size() + 4);
                emit32(static_cast<uint32_t>(rel));
            }
            else
            {
                lbl.fixups.push_back(static_cast<int32_t>(code.size()));
                emit32(0u);
            }
        }
        // Conditional jump codes (0F 8x)
        static constexpr uint8_t CC_B = 0x82u;
        static constexpr uint8_t CC_AE = 0x83u;
        static constexpr uint8_t CC_E = 0x84u;
        static constexpr uint8_t CC_NE = 0x85u;
        static constexpr uint8_t CC_BE = 0x86u;
        static constexpr uint8_t CC_A = 0x87u;
        static constexpr uint8_t CC_L = 0x8Cu;
        static constexpr uint8_t CC_GE = 0x8Du;
        static constexpr uint8_t CC_LE = 0x8Eu;
        static constexpr uint8_t CC_G = 0x8Fu;

        void je(Label &l) { jcc32(CC_E, l); }
        void jne(Label &l) { jcc32(CC_NE, l); }
        void jb(Label &l) { jcc32(CC_B, l); }
        void jae(Label &l) { jcc32(CC_AE, l); }
        void jbe(Label &l) { jcc32(CC_BE, l); }
        void ja(Label &l) { jcc32(CC_A, l); }
        void jl(Label &l) { jcc32(CC_L, l); }
        void jge(Label &l) { jcc32(CC_GE, l); }
        void jle(Label &l) { jcc32(CC_LE, l); }
        void jg(Label &l) { jcc32(CC_G, l); }

        // SSE / SSE4.1 instructions
        void movupsXM(uint8_t xmm, uint8_t base, int32_t disp = 0)
        {
            emitRex(false, xmm, 0, base);
            emit8(0x0Fu);
            emit8(0x10u);
            emitMemDisp(xmm, base, disp);
        }
        void movupsXMIdx(uint8_t xmm, uint8_t base, uint8_t idx, int32_t disp = 0)
        {
            emitRex(false, xmm, idx, base);
            emit8(0x0Fu);
            emit8(0x10u);
            emitMemIdx(xmm, base, idx, 0, disp);
        }
        void movupsMX(uint8_t base, int32_t disp, uint8_t xmm)
        {
            emitRex(false, xmm, 0, base);
            emit8(0x0Fu);
            emit8(0x11u);
            emitMemDisp(xmm, base, disp);
        }
        void movupsMXIdx(uint8_t base, uint8_t idx, uint8_t xmm, int32_t disp = 0)
        {
            emitRex(false, xmm, idx, base);
            emit8(0x0Fu);
            emit8(0x11u);
            emitMemIdx(xmm, base, idx, 0, disp);
        }
        void movapsXX(uint8_t dst, uint8_t src)
        {
            emitRex(false, dst, 0, src);
            emit8(0x0Fu);
            emit8(0x28u);
            emitModRM(3, dst, src);
        }
        void movssXM(uint8_t xmm, uint8_t base, int32_t disp = 0)
        {
            emit8(0xF3u);
            emitRex(false, xmm, 0, base);
            emit8(0x0Fu);
            emit8(0x10u);
            emitMemDisp(xmm, base, disp);
        }
        void movssMX(uint8_t base, int32_t disp, uint8_t xmm)
        {
            emit8(0xF3u);
            emitRex(false, xmm, 0, base);
            emit8(0x0Fu);
            emit8(0x11u);
            emitMemDisp(xmm, base, disp);
        }
        void movdXR32(uint8_t xmm, uint8_t r32)
        {
            emit8(0x66u);
            emitRex(false, xmm, 0, r32);
            emit8(0x0Fu);
            emit8(0x6Eu);
            emitModRM(3, xmm, r32);
        }
        void movdRX32(uint8_t r32, uint8_t xmm)
        {
            emit8(0x66u);
            emitRex(false, xmm, 0, r32);
            emit8(0x0Fu);
            emit8(0x7Eu);
            emitModRM(3, xmm, r32);
        }
        void divssXX(uint8_t dst, uint8_t src)
        {
            emit8(0xF3u);
            emitRex(false, dst, 0, src);
            emit8(0x0Fu);
            emit8(0x5Eu);
            emitModRM(3, dst, src);
        }
        void sqrtssXX(uint8_t dst, uint8_t src)
        {
            emit8(0xF3u);
            emitRex(false, dst, 0, src);
            emit8(0x0Fu);
            emit8(0x51u);
            emitModRM(3, dst, src);
        }

        void addssXX(uint8_t dst, uint8_t src)
        {
            emit8(0xF3u);
            emitRex(false, dst, 0, src);
            emit8(0x0Fu);
            emit8(0x58u);
            emitModRM(3, dst, src);
        }
        void movqXR64(uint8_t xmm, uint8_t r64)
        {
            emit8(0x66u);
            emitRex(true, xmm, 0, r64);
            emit8(0x0Fu);
            emit8(0x6Eu);
            emitModRM(3, xmm, r64);
        }
        void punpcklqdqXX(uint8_t dst, uint8_t src)
        {
            emit8(0x66u);
            emitRex(false, dst, 0, src);
            emit8(0x0Fu);
            emit8(0x6Cu);
            emitModRM(3, dst, src);
        }
        void movdqaMX(uint8_t base, int32_t disp, uint8_t xmm)
        {
            emit8(0x66u);
            emitRex(false, xmm, 0, base);
            emit8(0x0Fu);
            emit8(0x7Fu);
            emitMemDisp(xmm, base, disp);
        }
        void movdquMX(uint8_t base, int32_t disp, uint8_t xmm)
        {
            emit8(0xF3u);
            emitRex(false, xmm, 0, base);
            emit8(0x0Fu);
            emit8(0x7Fu);
            emitMemDisp(xmm, base, disp);
        }
        void pshufdXX(uint8_t dst, uint8_t src, uint8_t imm)
        {
            emit8(0x66u);
            emitRex(false, dst, 0, src);
            emit8(0x0Fu);
            emit8(0x70u);
            emitModRM(3, dst, src);
            emit8(imm);
        }
        void pshufdXM(uint8_t dst, uint8_t base, int32_t disp, uint8_t imm)
        {
            emit8(0x66u);
            emitRex(false, dst, 0, base);
            emit8(0x0Fu);
            emit8(0x70u);
            emitMemDisp(dst, base, disp);
            emit8(imm);
        }
        void blendpsXX(uint8_t dst, uint8_t src, uint8_t imm)
        {
            emit8(0x66u);
            emitRex(false, dst, 0, src);
            emit8(0x0Fu);
            emit8(0x3Au);
            emit8(0x0Cu);
            emitModRM(3, dst, src);
            emit8(imm);
        }
        void ssePsXX(uint8_t op, uint8_t dst, uint8_t src)
        {
            emitRex(false, dst, 0, src);
            emit8(0x0Fu);
            emit8(op);
            emitModRM(3, dst, src);
        }
        void ssePsXM(uint8_t op, uint8_t dst, uint8_t base, int32_t disp)
        {
            emitRex(false, dst, 0, base);
            emit8(0x0Fu);
            emit8(op);
            emitMemDisp(dst, base, disp);
        }
        void addpsXX(uint8_t d, uint8_t s) { ssePsXX(0x58u, d, s); }
        void subpsXX(uint8_t d, uint8_t s) { ssePsXX(0x5Cu, d, s); }
        void mulpsXX(uint8_t d, uint8_t s) { ssePsXX(0x59u, d, s); }
        void maxpsXX(uint8_t d, uint8_t s) { ssePsXX(0x5Fu, d, s); }
        void minpsXX(uint8_t d, uint8_t s) { ssePsXX(0x5Du, d, s); }
        void mulpsXM(uint8_t d, uint8_t b, int32_t disp) { ssePsXM(0x59u, d, b, disp); }
        void andpsXM(uint8_t d, uint8_t b, int32_t disp) { ssePsXM(0x54u, d, b, disp); }
        void cmppsXX(uint8_t d, uint8_t s, uint8_t imm)
        {
            ssePsXX(0xC2u, d, s);
            emit8(imm);
        }
        void cmppsXM(uint8_t d, uint8_t b, int32_t disp, uint8_t imm)
        {
            ssePsXM(0xC2u, d, b, disp);
            emit8(imm);
        }
        void cmpeqpsXM(uint8_t d, uint8_t b, int32_t disp) { cmppsXM(d, b, disp, 0u); }
        void cmpnltpsXM(uint8_t d, uint8_t b, int32_t disp) { cmppsXM(d, b, disp, 5u); }

        void sse66XX(uint8_t op, uint8_t dst, uint8_t src)
        {
            emit8(0x66u);
            emitRex(false, dst, 0, src);
            emit8(0x0Fu);
            emit8(op);
            emitModRM(3, dst, src);
        }
        void sse66XM(uint8_t op, uint8_t dst, uint8_t base, int32_t disp)
        {
            emit8(0x66u);
            emitRex(false, dst, 0, base);
            emit8(0x0Fu);
            emit8(op);
            emitMemDisp(dst, base, disp);
        }
        void pandXX(uint8_t d, uint8_t s) { sse66XX(0xDBu, d, s); }
        void pandXM(uint8_t d, uint8_t b, int32_t disp) { sse66XM(0xDBu, d, b, disp); }
        void pandnXX(uint8_t d, uint8_t s) { sse66XX(0xDFu, d, s); }
        void porXX(uint8_t d, uint8_t s) { sse66XX(0xEBu, d, s); }
        void pxorXX(uint8_t d, uint8_t s) { sse66XX(0xEFu, d, s); }
        void pxorXM(uint8_t d, uint8_t b, int32_t disp) { sse66XM(0xEFu, d, b, disp); }
        void pcmpeqdXX(uint8_t d, uint8_t s) { sse66XX(0x76u, d, s); }
        void pcmpeqdXM(uint8_t d, uint8_t b, int32_t disp) { sse66XM(0x76u, d, b, disp); }
        void pcmpgtdXX(uint8_t d, uint8_t s) { sse66XX(0x66u, d, s); }
        void pcmpgtdXM(uint8_t d, uint8_t b, int32_t disp) { sse66XM(0x66u, d, b, disp); }
        void psubdXM(uint8_t d, uint8_t b, int32_t disp) { sse66XM(0xFAu, d, b, disp); }
        void cvtdq2psXM(uint8_t dst, uint8_t base, int32_t disp)
        {
            emitRex(false, dst, 0, base);
            emit8(0x0Fu);
            emit8(0x5Bu);
            emitMemDisp(dst, base, disp);
        }
        void cvttps2dqXX(uint8_t dst, uint8_t src)
        {
            emit8(0xF3u);
            emitRex(false, dst, 0, src);
            emit8(0x0Fu);
            emit8(0x5Bu);
            emitModRM(3, dst, src);
        }
        void movmskpsRX(uint8_t r32, uint8_t xmm)
        {
            emitRex(false, r32, 0, xmm);
            emit8(0x0Fu);
            emit8(0x50u);
            emitModRM(3, r32, xmm);
        }
    };

    struct Vu1JitManager
    {
        std::mutex mutex;
        uint8_t *arena = nullptr;
        size_t arenaUsed = 0;
        size_t stubReserve = 0;
        uint32_t arenaEpoch = 1u;
        std::atomic<uint64_t> cacheEpoch{1u};
        uint64_t useSeq = 0;
        void *prologueEntry = nullptr;
        void *epilogueExit = nullptr;
        void *sharedDispatch = nullptr;
        void *sharedPostAdvance = nullptr;
        std::array<ProgramCache, kMaxCachedPrograms> programs{};
        ProgramCache *lastProgram = nullptr;
        Vu1InterpreterLayout layout{};

        ~Vu1JitManager()
        {
            if (arena)
            {
                VirtualFree(arena, 0, MEM_RELEASE);
                arena = nullptr;
            }
        }
    };

    inline Vu1JitManager &jitManager()
    {
        static Vu1JitManager mgr;
        return mgr;
    }

    inline uint64_t hashCodeBuffer(const uint8_t *code, uint32_t size) noexcept
    {
        uint64_t h = 14695981039346656037ull;
        for (uint32_t i = 0; i < size; ++i)
        {
            h ^= code[i];
            h *= 1099511628211ull;
        }
        return h;
    }

    inline uint8_t sseMaskFromVuDest(uint8_t dest) noexcept
    {
        static constexpr uint8_t kTable[16] = {
            0x0u, 0x8u, 0x4u, 0xCu,
            0x2u, 0xAu, 0x6u, 0xEu,
            0x1u, 0x9u, 0x5u, 0xDu,
            0x3u, 0xBu, 0x7u, 0xFu};
        return kTable[dest & 0xFu];
    }

    inline bool initArenaLocked(Vu1JitManager &mgr, const Vu1InterpreterLayout &L)
    {
        if (mgr.arena && mgr.prologueEntry)
            return true;
        if (!mgr.arena)
        {
            mgr.arena = static_cast<uint8_t *>(VirtualAlloc(nullptr, kArenaSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
            if (!mgr.arena)
                return false;
        }
        mgr.arenaUsed = 0;
        mgr.layout = L;

        X64Asm a;
        X64Asm::Label lblEpilogue;
        X64Asm::Label lblDispatchExit;

        const size_t offPrologue = a.size();
        // uint64_t entry(Vu1JitContext *ctx in RCX)
        a.push(X64Asm::RBX);
        a.push(X64Asm::RBP);
        a.push(X64Asm::RDI);
        a.push(X64Asm::RSI);
        a.push(X64Asm::R12);
        a.push(X64Asm::R13);
        a.push(X64Asm::R14);
        a.push(X64Asm::R15);
        a.subRI64(X64Asm::RSP, 0x38); // aligned 16 + 32 shadow + 24 extra

        a.movRR64(X64Asm::RBP, X64Asm::RCX);
        a.movRM64(X64Asm::RBX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, state)));
        a.movRM64(X64Asm::R14, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, self)));
        a.movRM64(X64Asm::R15, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, vuData)));
        a.movRM64(X64Asm::R12, X64Asm::R14, L.cycleOff);
        a.movRM64(X64Asm::R13, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, budgetEnd)));
        a.movRM64(X64Asm::RSI, X64Asm::R14, L.nextCommitCycleOff);
        a.xorRR32(X64Asm::RDI, X64Asm::RDI);
        a.movRM64(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, entryNativePtr)));
        a.jmpR64(X64Asm::RAX);

        a.bind(lblEpilogue);
        const size_t offEpilogue = a.size();
        a.movMR64(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, executedPairs)), X64Asm::RDI);
        a.movMR64(X64Asm::R14, L.cycleOff, X64Asm::R12);
        a.movMR64(X64Asm::RBX, L.stateCyclesOff, X64Asm::R12);
        a.movRR64(X64Asm::RAX, X64Asm::RDI);
        a.addRI64(X64Asm::RSP, 0x38);
        a.pop(X64Asm::R15);
        a.pop(X64Asm::R14);
        a.pop(X64Asm::R13);
        a.pop(X64Asm::R12);
        a.pop(X64Asm::RSI);
        a.pop(X64Asm::RDI);
        a.pop(X64Asm::RBP);
        a.pop(X64Asm::RBX);
        a.ret();

        const size_t offDispatch = a.size();
        // Input: ECX = targetPc
        a.movRR32(X64Asm::RDX, X64Asm::RCX);
        a.movMR32(X64Asm::RBX, L.statePcOff, X64Asm::RDX);
        a.movMR64(X64Asm::R14, L.cycleOff, X64Asm::R12);
        a.movRR64(X64Asm::RCX, X64Asm::RBP);
        a.movRM64(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, trampCompileBlock)));
        a.callR64(X64Asm::RAX);
        a.testRR64(X64Asm::RAX, X64Asm::RAX);
        a.je(lblDispatchExit);
        a.jmpR64(X64Asm::RAX);

        a.bind(lblDispatchExit);
        a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, stopReason)), 2u);
        a.jmp32(lblEpilogue);

        const size_t offPostAdvance = a.size();
        {
            // Fast-path leaf post-advance handler when only FDIV/EFU/VI pipelines may commit.
            // Preserves RBX, RBP, RDI, R12..R15 and all XMM registers; updates RSI & nextCommitCycle.
            X64Asm::Label lblSlow, lblAfterFlag, lblFlagLoop, lblFlagNoMac, lblFlagNoStatus, lblFlagNoSticky, lblFlagPending, lblFlagNext;
            X64Asm::Label lblAfterFdiv, lblFdivPending;
            X64Asm::Label lblAfterEfu, lblEfu0Done, lblEfu1Check, lblEfu1Pending, lblWriteEfuMask;
            X64Asm::Label lblAfterVi, lblViLoop, lblViSkipWrite, lblViPending, lblViNext;
            X64Asm::Label lblSkipDiag;

            a.movzxR32M8(X64Asm::RAX, X64Asm::R14, L.storeActiveMaskOff);
            a.movzxR32M8(X64Asm::RCX, X64Asm::R14, L.accActiveMaskOff);
            a.orRR32(X64Asm::RAX, X64Asm::RCX);
            a.movzxR32M16(X64Asm::RCX, X64Asm::R14, L.vfActiveMaskOff);
            a.orRR32(X64Asm::RAX, X64Asm::RCX);
            a.jne(lblSlow);

            // Optional diag counter increment (only when enabled)
            a.movRM64(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, trPostDiagPtr)));
            a.testRR64(X64Asm::RAX, X64Asm::RAX);
            a.je(lblSkipDiag);
            a.movRM64(X64Asm::RCX, X64Asm::RAX, 0);
            a.addRI64(X64Asm::RCX, 1);
            a.movMR64(X64Asm::RAX, 0, X64Asm::RCX);
            a.bind(lblSkipDiag);

            a.movRI64(X64Asm::RDX, UINT64_MAX); // nextCommit = UINT64_MAX

            // 0) Flag pipeline (slots in order matching std::countr_zero)
            a.movzxR32M8(X64Asm::R8, X64Asm::R14, L.flagActiveMaskOff);
            a.testRR32(X64Asm::R8, X64Asm::R8);
            a.je(lblAfterFlag);
            a.movRR32(X64Asm::R9, X64Asm::R8);

            a.bind(lblFlagLoop);
            a.bsfRR32(X64Asm::RCX, X64Asm::R8);
            a.movRR32(X64Asm::RAX, X64Asm::R8);
            a.addRI32(X64Asm::RAX, -1);
            a.andRR32(X64Asm::R8, X64Asm::RAX);
            a.imulRI32(X64Asm::R11, X64Asm::RCX, L.flagEntryStride);
            a.leaRM64Idx(X64Asm::R11, X64Asm::R14, X64Asm::R11, L.flagPipelineOff);
            a.movRM64(X64Asm::RAX, X64Asm::R11, L.flagReadyCycleOff);
            a.cmpRR64(X64Asm::R12, X64Asm::RAX);
            a.jb(lblFlagPending);

            a.movzxR32Idx8(X64Asm::RCX, X64Asm::RBP, X64Asm::RCX, static_cast<int32_t>(offsetof(Vu1JitContext, bitMaskLut)));
            a.xorRR32(X64Asm::R9, X64Asm::RCX);

            a.cmpMI8(X64Asm::R11, L.flagWritesMacOff, 0u);
            a.je(lblFlagNoMac);
            a.movRM32(X64Asm::RAX, X64Asm::R11, L.flagMacOff);
            a.movMR32(X64Asm::RBX, L.stateMacOff, X64Asm::RAX);
            a.bind(lblFlagNoMac);

            a.cmpMI8(X64Asm::R11, L.flagWritesStatusOff, 0u);
            a.je(lblFlagNoStatus);
            a.movRM32(X64Asm::R10, X64Asm::R11, L.flagStatusOff);
            a.andRI32(X64Asm::R10, 0xFu);
            a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateStatusOff);
            a.andRI32(X64Asm::RAX, 0xFF0u);
            a.orRR32(X64Asm::RAX, X64Asm::R10);
            a.movRM32(X64Asm::RCX, X64Asm::R11, L.flagExtraStickyOff);
            a.orRR32(X64Asm::RCX, X64Asm::R10);
            a.shlRI32(X64Asm::RCX, 6u);
            a.orRR32(X64Asm::RAX, X64Asm::RCX);
            a.movMR32(X64Asm::RBX, L.stateStatusOff, X64Asm::RAX);
            a.bind(lblFlagNoStatus);

            a.cmpMI8(X64Asm::R11, L.flagWritesStickyOff, 0u);
            a.je(lblFlagNoSticky);
            a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateStatusOff);
            a.andRI32(X64Asm::RAX, 0x03Fu);
            a.movRM32(X64Asm::RCX, X64Asm::R11, L.flagStatusOff);
            a.andRI32(X64Asm::RCX, 0xFC0u);
            a.orRR32(X64Asm::RAX, X64Asm::RCX);
            a.movMR32(X64Asm::RBX, L.stateStatusOff, X64Asm::RAX);
            a.bind(lblFlagNoSticky);

            a.cmpMI8(X64Asm::R11, L.flagWritesClipOff, 0u);
            a.je(lblFlagNext);
            a.movRM32(X64Asm::RAX, X64Asm::R11, L.flagClipOff);
            a.movMR32(X64Asm::RBX, L.stateClipOff, X64Asm::RAX);
            a.jmp32(lblFlagNext);

            a.bind(lblFlagPending);
            a.cmpRR64(X64Asm::RAX, X64Asm::RDX);
            a.cmovbRR64(X64Asm::RDX, X64Asm::RAX);

            a.bind(lblFlagNext);
            a.testRR32(X64Asm::R8, X64Asm::R8);
            a.jne(lblFlagLoop);
            a.movMR8(X64Asm::R14, L.flagActiveMaskOff, X64Asm::R9);
            a.testRR32(X64Asm::R9, X64Asm::R9);
            a.jne(lblAfterFlag);
            a.movMI8(X64Asm::R14, L.flagPipelineHasStatusOpsOff, 0u);
            a.bind(lblAfterFlag);

            // 1) FDIV
            a.cmpMI8(X64Asm::R14, L.fdivValidOff, 0u);
            a.je(lblAfterFdiv);
            a.movRM64(X64Asm::RAX, X64Asm::R14, L.fdivReadyCycleOff);
            a.cmpRR64(X64Asm::R12, X64Asm::RAX);
            a.jb(lblFdivPending);
            a.movRM32(X64Asm::RAX, X64Asm::R14, L.fdivValueOff);
            a.movMR32(X64Asm::RBX, L.stateQOff, X64Asm::RAX);
            a.movRM32(X64Asm::RCX, X64Asm::R14, L.fdivStatusDiOff);
            a.andRI32(X64Asm::RCX, 0x30u);
            a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateStatusOff);
            a.andRI32(X64Asm::RAX, 0xFCFu);
            a.orRR32(X64Asm::RAX, X64Asm::RCX);
            a.shlRI32(X64Asm::RCX, 6u);
            a.orRR32(X64Asm::RAX, X64Asm::RCX);
            a.movMR32(X64Asm::RBX, L.stateStatusOff, X64Asm::RAX);
            a.movMI8(X64Asm::R14, L.fdivValidOff, 0u);
            a.jmp32(lblAfterFdiv);
            a.bind(lblFdivPending);
            a.cmpRR64(X64Asm::RAX, X64Asm::RDX);
            a.cmovbRR64(X64Asm::RDX, X64Asm::RAX);
            a.bind(lblAfterFdiv);

            // 2) EFU (slots 0 and 1 in order matching std::countr_zero)
            a.movzxR32M8(X64Asm::RCX, X64Asm::R14, L.efuActiveMaskOff);
            a.testRR32(X64Asm::RCX, X64Asm::RCX);
            a.je(lblAfterEfu);
            a.movRR32(X64Asm::R9, X64Asm::RCX);

            a.testRI32(X64Asm::RCX, 1u);
            a.je(lblEfu1Check);
            a.movRM64(X64Asm::RAX, X64Asm::R14, L.efu0ReadyCycleOff);
            a.cmpRR64(X64Asm::R12, X64Asm::RAX);
            a.jae(lblEfu0Done);
            a.cmpRR64(X64Asm::RAX, X64Asm::RDX);
            a.cmovbRR64(X64Asm::RDX, X64Asm::RAX);
            a.jmp32(lblEfu1Check);
            a.bind(lblEfu0Done);
            a.movRM32(X64Asm::R8, X64Asm::R14, L.efu0ValueOff);
            a.movMR32(X64Asm::RBX, L.statePOff, X64Asm::R8);
            a.movMI8(X64Asm::R14, L.efu0ValidOff, 0u);
            a.andRI32(X64Asm::R9, 0xFEu);

            a.bind(lblEfu1Check);
            a.testRI32(X64Asm::RCX, 2u);
            a.je(lblWriteEfuMask);
            a.movRM64(X64Asm::RAX, X64Asm::R14, L.efu1ReadyCycleOff);
            a.cmpRR64(X64Asm::R12, X64Asm::RAX);
            a.jb(lblEfu1Pending);
            a.movRM32(X64Asm::R8, X64Asm::R14, L.efu1ValueOff);
            a.movMR32(X64Asm::RBX, L.statePOff, X64Asm::R8);
            a.movMI8(X64Asm::R14, L.efu1ValidOff, 0u);
            a.andRI32(X64Asm::R9, 0xFDu);
            a.jmp32(lblWriteEfuMask);
            a.bind(lblEfu1Pending);
            a.cmpRR64(X64Asm::RAX, X64Asm::RDX);
            a.cmovbRR64(X64Asm::RDX, X64Asm::RAX);

            a.bind(lblWriteEfuMask);
            a.movMR8(X64Asm::R14, L.efuActiveMaskOff, X64Asm::R9);
            a.bind(lblAfterEfu);

            // 3) VI delayed write pipeline
            a.movzxR32M8(X64Asm::R8, X64Asm::R14, L.viActiveMaskOff);
            a.testRR32(X64Asm::R8, X64Asm::R8);
            a.je(lblAfterVi);
            a.movRR32(X64Asm::R9, X64Asm::R8);

            a.bind(lblViLoop);
            a.bsfRR32(X64Asm::RCX, X64Asm::R8);
            a.movRR32(X64Asm::RAX, X64Asm::R8);
            a.addRI32(X64Asm::RAX, -1);
            a.andRR32(X64Asm::R8, X64Asm::RAX);
            a.imulRI32(X64Asm::R11, X64Asm::RCX, L.viEntryStride);
            a.leaRM64Idx(X64Asm::R11, X64Asm::R14, X64Asm::R11, L.viPipelineOff);
            a.movRM64(X64Asm::RAX, X64Asm::R11, L.viEntryReadyCycleOff);
            a.cmpRR64(X64Asm::R12, X64Asm::RAX);
            a.jb(lblViPending);

            a.movzxR32M8(X64Asm::RAX, X64Asm::R11, L.viEntryRegOff);
            a.movRM64Idx8(X64Asm::R10, X64Asm::R14, X64Asm::RAX, L.viLatestWriteOff);
            a.cmpRM64(X64Asm::R10, X64Asm::R11, L.viEntrySeqOff);
            a.jne(lblViSkipWrite);
            a.movsxR32M16(X64Asm::R10, X64Asm::R11, L.viEntryValueOff);
            a.shlRI32(X64Asm::RAX, 2u);
            a.leaRM64Idx(X64Asm::RAX, X64Asm::RBX, X64Asm::RAX, L.stateViOff);
            a.movMR32(X64Asm::RAX, 0, X64Asm::R10);
            a.bind(lblViSkipWrite);
            a.movMI8(X64Asm::R11, L.viEntryValidOff, 0u);
            a.movzxR32Idx8(X64Asm::RCX, X64Asm::RBP, X64Asm::RCX, static_cast<int32_t>(offsetof(Vu1JitContext, bitMaskLut)));
            a.xorRR32(X64Asm::R9, X64Asm::RCX);
            a.jmp32(lblViNext);

            a.bind(lblViPending);
            a.cmpRR64(X64Asm::RAX, X64Asm::RDX);
            a.cmovbRR64(X64Asm::RDX, X64Asm::RAX);

            a.bind(lblViNext);
            a.testRR32(X64Asm::R8, X64Asm::R8);
            a.jne(lblViLoop);
            a.movMR8(X64Asm::R14, L.viActiveMaskOff, X64Asm::R9);
            a.bind(lblAfterVi);

            a.movRR64(X64Asm::RSI, X64Asm::RDX);
            a.movMR64(X64Asm::R14, L.nextCommitCycleOff, X64Asm::RSI);
            a.ret();

            a.bind(lblSlow);
            a.movMR64(X64Asm::R14, L.cycleOff, X64Asm::R12);
            a.movMR64(X64Asm::RBX, L.stateCyclesOff, X64Asm::R12);
            a.subRI64(X64Asm::RSP, 0x28);
            a.movRR64(X64Asm::RCX, X64Asm::R14);
            a.movRM64(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, trampPostAdvance)));
            a.callR64(X64Asm::RAX);
            a.addRI64(X64Asm::RSP, 0x28);
            a.movRM64(X64Asm::RSI, X64Asm::R14, L.nextCommitCycleOff);
            a.ret();
        }

        if (a.size() >= 4096u)
            return false;
        std::memcpy(mgr.arena, a.code.data(), a.size());
        mgr.prologueEntry = mgr.arena + offPrologue;
        mgr.epilogueExit = mgr.arena + offEpilogue;
        mgr.sharedDispatch = mgr.arena + offDispatch;
        mgr.sharedPostAdvance = mgr.arena + offPostAdvance;
        mgr.arenaUsed = (a.size() + 15u) & ~size_t(15u);
        mgr.stubReserve = mgr.arenaUsed;
        return true;
    }

    inline void resetArenaCodeLocked(Vu1JitManager &mgr)
    {
        mgr.arenaUsed = mgr.stubReserve;
        ++mgr.arenaEpoch;
        mgr.cacheEpoch.fetch_add(1u, std::memory_order_release);
        mgr.lastProgram = nullptr;
        for (auto &p : mgr.programs)
        {
            p.valid = false;
            p.blockTable.fill(nullptr);
        }
    }

    inline void invalidateOwner(void *owner)
    {
        Vu1JitManager &mgr = jitManager();
        std::lock_guard<std::mutex> lock(mgr.mutex);
        mgr.cacheEpoch.fetch_add(1u, std::memory_order_release);
        if (mgr.lastProgram && mgr.lastProgram->key.owner == owner)
            mgr.lastProgram = nullptr;
        for (auto &p : mgr.programs)
        {
            if (p.valid && p.key.owner == owner)
            {
                p.valid = false;
                p.blockTable.fill(nullptr);
            }
        }
    }

    // Normalize XMM reg in place using t1, t2, t3 (volatile scratch XMMs)
    inline void emitNormalizeVec(X64Asm &a, uint8_t v, uint8_t t1, uint8_t t2, uint8_t t3)
    {
        a.movapsXX(t1, v);
        a.pandXM(t1, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, expMask)));
        a.movapsXX(t2, t1);
        a.pcmpeqdXM(t2, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, zeroVec))); // isZeroExp
        a.pcmpeqdXM(t1, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, expMask))); // isInfExp
        a.porXX(t2, t1); // specialMask
        a.pandXM(t1, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, fltMax))); // isInfExp & fltMax
        a.movapsXX(t3, t2);
        a.pandnXX(t3, v); // kept = ~specialMask & v
        a.pandXM(v, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, signMask))); // sign
        a.pandXX(t2, v); // specialMask & sign
        a.porXX(t1, t2); // (specialMask & sign) | (isInfExp & fltMax)
        a.movapsXX(v, t3);
        a.porXX(v, t1);
    }

    inline void emitLoadNormBroadcastMem(X64Asm &a, uint8_t dstXmm, uint8_t base, int32_t memOff,
                                         uint8_t t1, uint8_t t2, uint8_t t3, bool alreadyNorm = false)
    {
        a.movssXM(dstXmm, base, memOff);
        a.pshufdXX(dstXmm, dstXmm, 0x00u);
        if (!alreadyNorm)
            emitNormalizeVec(a, dstXmm, t1, t2, t3);
    }

    inline void emitStoreApplyDest(X64Asm &a, uint8_t srcXmm, uint8_t dstBase, int32_t dstOff,
                                   uint8_t vuDest, uint8_t tmpXmm)
    {
        const uint8_t d = vuDest & 0xFu;
        if (d == 0u)
            return;
        if (d == 0xFu)
        {
            a.movupsMX(dstBase, dstOff, srcXmm);
            return;
        }
        const uint8_t sseMask = sseMaskFromVuDest(d);
        a.movupsXM(tmpXmm, dstBase, dstOff);
        a.blendpsXX(tmpXmm, srcXmm, sseMask);
        a.movupsMX(dstBase, dstOff, tmpXmm);
    }

    struct RawDecodedInfo
    {
        uint32_t lower = 0;
        uint32_t upper = 0;
        bool iBit = false;
        bool eBit = false;
        bool dBit = false;
        bool tBit = false;
        bool upperIsNop = false;
        bool lowerIsNop = false;
        bool upperReserved = false;
        bool lowerReserved = false;
        uint8_t upperVfWriteReg = 0;
        uint8_t upperVfWriteLanes = 0;
        uint8_t upperVfLatency = 0;
        uint8_t upperAccRead = 0;
        uint8_t upperAccWrite = 0;
        uint8_t upperVfReadReg[2]{};
        uint8_t upperVfReadLanes[2]{};
        uint8_t upperVfReadCount = 0;

        uint8_t lowerVfWriteReg = 0;
        uint8_t lowerVfWriteLanes = 0;
        uint8_t lowerVfLatency = 0;
        uint8_t lowerVfReadReg[2]{};
        uint8_t lowerVfReadLanes[2]{};
        uint8_t lowerVfReadCount = 0;
        uint16_t lowerViRead = 0;
        uint16_t lowerViWrite = 0;
        uint8_t lowerViLatency = 0;
        bool delaysNextBranchRead = false;
        bool isBranch = false;
        uint8_t upperVfShadowReg = 0;
        uint8_t suppressedLowerVf = 0;
        bool lowerConflictsWithUpper = false;
        uint8_t resourceCheckMask = 0;
    };

    struct Vu1JitNormState
    {
        uint32_t vfMask = 1u;          // bit r == 1 => all 4 lanes of state->vf[r] are guaranteed normalized
        uint32_t vfShadowMask = 0u;    // bit r == 1 => ctx->vfNormShadow[r] holds normalized state->vf[r]
        uint32_t multiReadVfMask = 0u; // bit r == 1 => reg is read >=2x cross-block without intervening write
        bool acc = false;
        bool iReg = false;
        bool qReg = false;

        bool hasVf(uint8_t reg) const noexcept
        {
            return (vfMask & (1u << (reg & 31u))) != 0u;
        }

        bool hasShadow(uint8_t reg) const noexcept
        {
            return (vfShadowMask & (1u << (reg & 31u))) != 0u;
        }
    };

    inline void emitLoadNormVf(X64Asm &a, uint8_t dstXmm, uint8_t vfReg, int32_t stateVfOff,
                               uint8_t t1, uint8_t t2, uint8_t t3, Vu1JitNormState &normState)
    {
        if (normState.hasVf(vfReg))
        {
            a.movupsXM(dstXmm, X64Asm::RBX, stateVfOff + static_cast<int32_t>(vfReg) * 16);
            return;
        }
        const int32_t shadowOff = static_cast<int32_t>(offsetof(Vu1JitContext, vfNormShadow)) + static_cast<int32_t>(vfReg) * 16;
        if (normState.hasShadow(vfReg))
        {
            a.movupsXM(dstXmm, X64Asm::RBP, shadowOff);
            return;
        }
        a.movupsXM(dstXmm, X64Asm::RBX, stateVfOff + static_cast<int32_t>(vfReg) * 16);
        emitNormalizeVec(a, dstXmm, t1, t2, t3);
        const uint32_t bit = 1u << (vfReg & 31u);
        if ((normState.multiReadVfMask & bit) != 0u)
        {
            a.movupsMX(X64Asm::RBP, shadowOff, dstXmm);
            normState.vfShadowMask |= bit;
        }
    }

    inline void emitLoadNormVfBroadcast(X64Asm &a, uint8_t dstXmm, uint8_t vfReg, uint8_t comp,
                                        int32_t stateVfOff,
                                        uint8_t t1, uint8_t t2, uint8_t t3,
                                        Vu1JitNormState &normState,
                                        bool broadcast = true)
    {
        const int32_t elemOff = static_cast<int32_t>(comp & 3u) * 4;
        if (normState.hasVf(vfReg))
        {
            a.movssXM(dstXmm, X64Asm::RBX, stateVfOff + static_cast<int32_t>(vfReg) * 16 + elemOff);
            if (broadcast)
                a.pshufdXX(dstXmm, dstXmm, 0x00u);
            return;
        }
        const int32_t shadowOff = static_cast<int32_t>(offsetof(Vu1JitContext, vfNormShadow)) + static_cast<int32_t>(vfReg) * 16;
        if (normState.hasShadow(vfReg))
        {
            a.movssXM(dstXmm, X64Asm::RBP, shadowOff + elemOff);
            if (broadcast)
                a.pshufdXX(dstXmm, dstXmm, 0x00u);
            return;
        }
        const uint32_t bit = 1u << (vfReg & 31u);
        a.movupsXM(dstXmm, X64Asm::RBX, stateVfOff + static_cast<int32_t>(vfReg) * 16);
        emitNormalizeVec(a, dstXmm, t1, t2, t3);
        if ((normState.multiReadVfMask & bit) != 0u)
        {
            a.movupsMX(X64Asm::RBP, shadowOff, dstXmm);
            normState.vfShadowMask |= bit;
        }
        if (broadcast || comp != 0u)
            a.pshufdXX(dstXmm, dstXmm, static_cast<uint8_t>((comp & 3u) * 0x55u));
    }

    struct JitColdStubs
    {
        struct BudgetExit
        {
            X64Asm::Label lbl;
            uint32_t pairPc = 0;
            bool inBranchDelay = false;
            uint8_t stopReason = 0;
        };
        struct TopCommitCall
        {
            X64Asm::Label lblCold;
            X64Asm::Label lblResume;
        };
        struct WaitStallStub
        {
            X64Asm::Label lblStall;
            X64Asm::Label lblDone;
            X64Asm::Label lblWaitCheck;
            uint32_t pairPc = 0;
            bool inBranchDelay = false;
            int32_t singleMemOff = 0;
        };
        struct DirectJumpMiss
        {
            X64Asm::Label lblNeedCompile;
            uint32_t targetPc = 0;
        };
        std::vector<BudgetExit> budgetExits;
        std::vector<TopCommitCall> topCommits;
        std::vector<WaitStallStub> waitStalls;
        std::vector<DirectJumpMiss> jumpMisses;
    };

    inline void applyVfNormWrite(uint32_t &mask, uint8_t reg, uint8_t lanes, bool srcNormalized) noexcept
    {
        if (reg == 0u || (lanes & 0xFu) == 0u)
            return;
        const uint32_t bit = 1u << (reg & 31u);
        if (srcNormalized && ((lanes & 0xFu) == 0xFu || (mask & bit) != 0u))
            mask |= bit;
        else
            mask &= ~bit;
    }

    inline Vu1JitNormState computePostPairNormState(const RawDecodedInfo &p, const Vu1JitNormState &pre) noexcept
    {
        Vu1JitNormState post = pre;

        if (!p.upperIsNop)
        {
            const uint32_t instr = p.upper;
            const uint8_t op = static_cast<uint8_t>(instr & 0x3Fu);
            if (p.upperVfWriteReg != 0u)
                post.vfShadowMask &= ~(1u << (p.upperVfWriteReg & 31u));
            if (op <= 0x2Fu)
            {
                const bool isAddSub = (op <= 0x07u) || op == 0x20u || op == 0x22u || op == 0x24u || op == 0x26u || op == 0x28u || op == 0x2Cu;
                const bool isMul = (op >= 0x18u && op <= 0x1Cu) || op == 0x1Eu || op == 0x2Au;
                const bool isMaddSub = (op >= 0x08u && op <= 0x0Fu) || op == 0x21u || op == 0x23u || op == 0x25u || op == 0x27u || op == 0x29u || op == 0x2Du;
                const bool isMax = (op >= 0x10u && op <= 0x13u) || op == 0x1Du || op == 0x2Bu;
                const bool isMin = (op >= 0x14u && op <= 0x17u) || op == 0x1Fu || op == 0x2Fu;
                if (op == 0x2Eu || isAddSub || isMul || isMaddSub || isMax || isMin)
                {
                    applyVfNormWrite(post.vfMask, p.upperVfWriteReg, p.upperVfWriteLanes, true);
                }
                else
                {
                    post.vfMask = 1u;
                    post.vfShadowMask = 0u;
                    post.acc = false;
                }
            }
            else if (op >= 0x3Cu)
            {
                const uint8_t spec = static_cast<uint8_t>((instr & 3u) | ((instr >> 4) & 0x7Cu));
                const bool isAddSubA = (spec <= 0x07u) || spec == 0x20u || spec == 0x22u || spec == 0x24u || spec == 0x26u || spec == 0x28u || spec == 0x2Cu;
                const bool isMulA = (spec >= 0x18u && spec <= 0x1Cu) || spec == 0x1Eu || spec == 0x2Au;
                const bool isMaddSubA = (spec >= 0x08u && spec <= 0x0Fu) || spec == 0x21u || spec == 0x23u || spec == 0x25u || spec == 0x27u || spec == 0x29u || spec == 0x2Du;
                if (spec == 0x2Fu || spec == 0x30u || spec == 0x1Fu)
                {
                    // NOP / CLIP: no VF or ACC writes
                }
                else if (spec == 0x2Eu || isAddSubA || isMulA || isMaddSubA)
                {
                    if (p.upperAccWrite != 0u)
                        post.acc = ((p.upperAccWrite & 0xFu) == 0xFu) || pre.acc;
                }
                else if ((spec >= 0x10u && spec <= 0x13u) || spec == 0x1Du)
                {
                    applyVfNormWrite(post.vfMask, p.upperVfWriteReg, p.upperVfWriteLanes, true);
                }
                else if (spec >= 0x14u && spec <= 0x17u)
                {
                    applyVfNormWrite(post.vfMask, p.upperVfWriteReg, p.upperVfWriteLanes, false);
                }
                else
                {
                    post.vfMask = 1u;
                    post.vfShadowMask = 0u;
                    post.acc = false;
                }
            }
            else
            {
                post.vfMask = 1u;
                post.vfShadowMask = 0u;
                post.acc = false;
            }
        }

        if (p.iBit)
        {
            post.iReg = true;
        }
        else if (!p.lowerIsNop)
        {
            const bool hasLowerWrite = (p.lowerVfWriteReg != 0u && p.suppressedLowerVf != p.lowerVfWriteReg);
            if (hasLowerWrite)
            {
                post.vfShadowMask &= ~(1u << (p.lowerVfWriteReg & 31u));
                const uint32_t instr = p.lower;
                const uint8_t opHi = static_cast<uint8_t>((instr >> 25) & 0x7Fu);
                bool lowerOutNorm = false;
                if (opHi == 0x40u && ((instr & 0x3Cu) == 0x3Cu))
                {
                    const uint8_t funct2 = static_cast<uint8_t>((instr & 3u) | ((instr >> 4) & 0x7Cu));
                    if (funct2 == 0x30u || funct2 == 0x31u)
                        lowerOutNorm = pre.hasVf(FS(instr));
                }
                applyVfNormWrite(post.vfMask, p.lowerVfWriteReg, p.lowerVfWriteLanes, lowerOutNorm);
            }
        }

        post.vfMask |= 1u;
        post.vfShadowMask &= ~post.vfMask;
        return post;
    }

    inline bool isBranchLowerOp(uint32_t lower, bool iBit, bool lowerIsNop) noexcept
    {
        if (iBit || lowerIsNop)
            return false;
        const uint8_t opHi = static_cast<uint8_t>((lower >> 25) & 0x7Fu);
        return opHi == 0x20u || opHi == 0x21u || opHi == 0x24u || opHi == 0x25u ||
               opHi == 0x28u || opHi == 0x29u || (opHi >= 0x2Cu && opHi <= 0x2Fu);
    }

    inline void emitDirectJumpToTarget(X64Asm &a, const Vu1JitContext *ctx,
                                       uint32_t targetPc, uint32_t blockStartPc,
                                       X64Asm::Label &lblBlockTop, void *sharedDispatch,
                                       JitColdStubs *cold = nullptr)
    {
        if (targetPc == blockStartPc)
        {
            a.jmp32(lblBlockTop);
            return;
        }
        (void)ctx;
        if (cold)
        {
            cold->jumpMisses.push_back({X64Asm::Label{}, targetPc});
            a.movRM64(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, blockTable)));
            a.movRM64(X64Asm::RAX, X64Asm::RAX, static_cast<int32_t>(targetPc)); // (targetPc >> 3) * 8 == targetPc!
            a.testRR64(X64Asm::RAX, X64Asm::RAX);
            a.je(cold->jumpMisses.back().lblNeedCompile);
            a.jmpR64(X64Asm::RAX);
            return;
        }
        X64Asm::Label lblNeedCompile;
        a.movRM64(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, blockTable)));
        a.movRM64(X64Asm::RAX, X64Asm::RAX, static_cast<int32_t>(targetPc)); // (targetPc >> 3) * 8 == targetPc!
        a.testRR64(X64Asm::RAX, X64Asm::RAX);
        a.je(lblNeedCompile);
        a.jmpR64(X64Asm::RAX);

        a.bind(lblNeedCompile);
        a.movRI32(X64Asm::RCX, targetPc);
        a.jmpAbs32(sharedDispatch);
    }

    inline void emitDynamicJumpFromEcx(X64Asm &a, void *sharedDispatch)
    {
        X64Asm::Label lblNeedCompile;
        // ECX holds byte targetPc (multiple of 8, masked by microMask)
        a.movRM64(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, blockTable)));
        a.movRR32(X64Asm::RDX, X64Asm::RCX);
        a.andRI32(X64Asm::RDX, 0x3FF8u);
        a.leaRM64Idx(X64Asm::RAX, X64Asm::RAX, X64Asm::RDX, 0);
        a.movRM64(X64Asm::RAX, X64Asm::RAX, 0);
        a.testRR64(X64Asm::RAX, X64Asm::RAX);
        a.je(lblNeedCompile);
        a.jmpR64(X64Asm::RAX);

        a.bind(lblNeedCompile);
        a.jmpAbs32(sharedDispatch);
    }

    // Read VI register for branch condition, respecting m_viBranchBackupValid if needed
    inline void emitReadBranchVi(X64Asm &a, uint8_t reg, uint8_t dstGpr,
                                 const Vu1InterpreterLayout &L, bool checkBackup)
    {
        if (reg == 0u)
        {
            a.xorRR32(dstGpr, dstGpr);
            return;
        }
        if (!checkBackup)
        {
            a.movsxR32M16(dstGpr, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(reg) * 4);
            return;
        }
        X64Asm::Label lblNormal, lblDone;
        a.cmpMI8(X64Asm::R14, L.viBranchBackupValidOff, 0u);
        a.je(lblNormal);
        a.cmpMI8(X64Asm::R14, L.viBranchBackupRegOff, reg);
        a.jne(lblNormal);
        a.movsxR32M16(dstGpr, X64Asm::R14, L.viBranchBackupValueOff);
        a.jmp32(lblDone);
        a.bind(lblNormal);
        a.movsxR32M16(dstGpr, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(reg) * 4);
        a.bind(lblDone);
    }

    inline void emitCallTramp1(X64Asm &a, int32_t trampCtxOff)
    {
        a.movRR64(X64Asm::RCX, X64Asm::R14);
        a.movRM64(X64Asm::RAX, X64Asm::RBP, trampCtxOff);
        a.callR64(X64Asm::RAX);
    }

    inline void emitFlushLazyClipIfActive(X64Asm &a, const Vu1InterpreterLayout &L)
    {
        X64Asm::Label lNoLazyClip;
        a.cmpMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, lazyClipActive)), 0u);
        a.je(lNoLazyClip);
        a.movMR64(X64Asm::R14, L.cycleOff, X64Asm::R12);
        a.movRR64(X64Asm::RCX, X64Asm::R14);
        a.movRR64(X64Asm::RDX, X64Asm::RBP);
        a.movRM64(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, trampFlushLazyClip)));
        a.callR64(X64Asm::RAX);
        a.movRM64(X64Asm::RSI, X64Asm::R14, L.nextCommitCycleOff);
        a.bind(lNoLazyClip);
    }

    inline void emitSyncLazyClipInline(X64Asm &a, const Vu1InterpreterLayout &L)
    {
        X64Asm::Label lSkipLazyClip, lLoop, lNextSlot;
        a.cmpMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, lazyClipActive)), 0u);
        a.je(lSkipLazyClip);
        a.movRM32(X64Asm::R8, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, lazyClipHead)));
        a.movRI32(X64Asm::R9, 4u);
        a.bind(lLoop);
        a.movRR32(X64Asm::RAX, X64Asm::R8);
        a.andRI32(X64Asm::RAX, 3u);
        a.shlRI32(X64Asm::RAX, 4u);
        a.leaRM64Idx(X64Asm::RDX, X64Asm::RBP, X64Asm::RAX,
                     static_cast<int32_t>(offsetof(Vu1JitContext, lazyClipRing)));
        a.cmpMI8(X64Asm::RDX, static_cast<int32_t>(offsetof(Vu1JitContext::LazyClipEntry, valid)), 0u);
        a.je(lNextSlot);
        a.movRM64(X64Asm::RAX, X64Asm::RDX,
                  static_cast<int32_t>(offsetof(Vu1JitContext::LazyClipEntry, readyCycle)));
        a.cmpRR64(X64Asm::RAX, X64Asm::R12);
        a.ja(lNextSlot);
        a.movRM32(X64Asm::RAX, X64Asm::RDX,
                  static_cast<int32_t>(offsetof(Vu1JitContext::LazyClipEntry, clip)));
        a.movMR32(X64Asm::RBX, L.stateClipOff, X64Asm::RAX);
        a.movMI8(X64Asm::RDX, static_cast<int32_t>(offsetof(Vu1JitContext::LazyClipEntry, valid)), 0u);
        a.bind(lNextSlot);
        a.addRI32(X64Asm::R8, 1);
        a.addRI32(X64Asm::R9, -1);
        a.jne(lLoop);
        a.bind(lSkipLazyClip);
    }

    inline void emitCallTrampAdvanceTo(X64Asm &a, uint8_t targetGpr)
    {
        a.movRR64(X64Asm::RDX, targetGpr);
        a.movRR64(X64Asm::RCX, X64Asm::R14);
        a.movRM64(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, trampAdvanceTo)));
        a.callR64(X64Asm::RAX);
    }

    // Emit Fmac Flag commit for normalized vr (XMM0) with badVec check.
    // kind: 0 = AddSub, 1 = Mul, 2 = MaddSub.
    // flagMode: 0 = full, 1 = deferFlags, 2 = macOnlyNoStatus, 3 = deadAllFlags.
    // On entry: XMM0 = vr, XMM1 = vright, XMM2 = vleft, XMM3 = vp (only if kind==2).
    // Jumps to lblSlow if any enabled lane triggers badVec.
    inline void emitFmacFastFlagsAndStore(X64Asm &a,
                                          uint8_t kind,
                                          uint8_t dest,
                                          uint8_t flagMode,
                                          uint8_t dstBase, int32_t dstOff,
                                          const Vu1InterpreterLayout &L,
                                          X64Asm::Label &lblSlow,
                                          void *epilogueExit)
    {
        if (dest == 0u)
            return;
        const uint8_t sseMask = sseMaskFromVuDest(dest);

        // XMM0 = vr, XMM1 = vright, XMM2 = vleft, XMM3 = vp (only if kind==2)
        if (kind == 0u)
        {
            if (flagMode == 3u)
            {
                emitStoreApplyDest(a, X64Asm::XMM0, dstBase, dstOff, dest, X64Asm::XMM5);
                return;
            }
            if (flagMode == 2u)
            {
                a.movapsXX(X64Asm::XMM5, X64Asm::XMM0);
                a.pandXM(X64Asm::XMM5, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, absMask)));
                a.pcmpeqdXM(X64Asm::XMM5, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, zeroVec)));
                a.movmskpsRX(X64Asm::RAX, X64Asm::XMM5);
                a.andRI32(X64Asm::RAX, sseMask);
            }
            else
            {
                // Inputs vleft/vright are pre-normalized (0 or [FLT_MIN, FLT_MAX]).
                // Any finite add/sub result vr with |vr| == 0 or |vr| in (FLT_MIN, FLT_MAX)
                // cannot cross rounding boundaries, so only send non-zero values outside
                // [0x00800001, 0x7F7FFFFE] (<= FLT_MIN or >= FLT_MAX / Inf / NaN) to slow.
                a.movapsXX(X64Asm::XMM5, X64Asm::XMM0);
                a.pandXM(X64Asm::XMM5, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, absMask)));
                a.movapsXX(X64Asm::XMM4, X64Asm::XMM5);
                a.pcmpgtdXM(X64Asm::XMM4, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, fltMaxMinus1)));
                a.movupsXM(X64Asm::XMM1, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, fltMinPlus1)));
                a.pcmpgtdXX(X64Asm::XMM1, X64Asm::XMM5);
                a.porXX(X64Asm::XMM4, X64Asm::XMM1);
                a.pcmpeqdXM(X64Asm::XMM5, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, zeroVec)));
                a.movapsXX(X64Asm::XMM1, X64Asm::XMM5);
                a.pandnXX(X64Asm::XMM1, X64Asm::XMM4);
                a.movmskpsRX(X64Asm::RAX, X64Asm::XMM1);
                a.testRI32(X64Asm::RAX, sseMask);
                a.jne(lblSlow);
                a.movmskpsRX(X64Asm::RAX, X64Asm::XMM5);
                a.andRI32(X64Asm::RAX, sseMask);
                a.xorRR32(X64Asm::R9, X64Asm::R9);
            }
        }
        else if (kind == 1u)
        {
            if (flagMode == 3u)
            {
                emitStoreApplyDest(a, X64Asm::XMM0, dstBase, dstOff, dest, X64Asm::XMM5);
                return;
            }
            if (flagMode == 2u)
            {
                a.movapsXX(X64Asm::XMM5, X64Asm::XMM0);
                a.pandXM(X64Asm::XMM5, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, absMask)));
                a.pcmpeqdXM(X64Asm::XMM5, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, zeroVec)));
                a.movmskpsRX(X64Asm::RAX, X64Asm::XMM5);
                a.andRI32(X64Asm::RAX, sseMask);
            }
            else
            {
                a.movapsXX(X64Asm::XMM5, X64Asm::XMM2);
                a.cmpeqpsXM(X64Asm::XMM5, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, zeroVec)));
                a.movapsXX(X64Asm::XMM4, X64Asm::XMM1);
                a.cmpeqpsXM(X64Asm::XMM4, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, zeroVec)));
                a.porXX(X64Asm::XMM5, X64Asm::XMM4);

                a.movapsXX(X64Asm::XMM3, X64Asm::XMM0);
                a.pandXM(X64Asm::XMM3, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, absMask)));
                a.pcmpeqdXM(X64Asm::XMM3, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, zeroVec)));
                a.pandXX(X64Asm::XMM5, X64Asm::XMM3);

                a.movapsXX(X64Asm::XMM3, X64Asm::XMM0);
                a.pandXM(X64Asm::XMM3, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, expMask)));
                a.movapsXX(X64Asm::XMM4, X64Asm::XMM3);
                a.pcmpgtdXM(X64Asm::XMM4, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, maxExp)));
                a.movupsXM(X64Asm::XMM1, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, minExp)));
                a.pcmpgtdXX(X64Asm::XMM1, X64Asm::XMM3);
                a.porXX(X64Asm::XMM4, X64Asm::XMM1);

                a.movapsXX(X64Asm::XMM1, X64Asm::XMM5);
                a.pandnXX(X64Asm::XMM1, X64Asm::XMM4);
                a.movmskpsRX(X64Asm::RAX, X64Asm::XMM1);
                a.testRI32(X64Asm::RAX, sseMask);
                a.jne(lblSlow);
                a.movmskpsRX(X64Asm::RAX, X64Asm::XMM5);
                a.andRI32(X64Asm::RAX, sseMask);
                a.xorRR32(X64Asm::R9, X64Asm::R9);
            }
        }
        else // MaddSub: XMM0=vr, XMM1=vright, XMM2=vleft, XMM3=vp
        {
            if (flagMode == 3u)
            {
                emitStoreApplyDest(a, X64Asm::XMM0, dstBase, dstOff, dest, X64Asm::XMM5);
                return;
            }
            if (flagMode == 2u)
            {
                a.movapsXX(X64Asm::XMM5, X64Asm::XMM0);
                a.pandXM(X64Asm::XMM5, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, absMask)));
                a.pcmpeqdXM(X64Asm::XMM5, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, zeroVec)));
                a.movmskpsRX(X64Asm::RAX, X64Asm::XMM5);
                a.andRI32(X64Asm::RAX, sseMask);
            }
            else
            {
                a.movapsXX(X64Asm::XMM5, X64Asm::XMM2);
                a.cmpeqpsXM(X64Asm::XMM5, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, zeroVec)));
                a.movapsXX(X64Asm::XMM4, X64Asm::XMM1);
                a.cmpeqpsXM(X64Asm::XMM4, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, zeroVec)));
                a.porXX(X64Asm::XMM5, X64Asm::XMM4);

                a.movapsXX(X64Asm::XMM1, X64Asm::XMM3);
                a.pandXM(X64Asm::XMM1, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, absMask)));
                a.pcmpeqdXM(X64Asm::XMM1, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, zeroVec)));
                a.pandXX(X64Asm::XMM5, X64Asm::XMM1); // exactProductZero

                a.xorRR32(X64Asm::R9, X64Asm::R9);
                a.movmskpsRX(X64Asm::RCX, X64Asm::XMM3);
                a.testRI32(X64Asm::RCX, sseMask);
                {
                    X64Asm::Label lNoNegP;
                    a.je(lNoNegP);
                    a.addRI32(X64Asm::R9, 2);
                    a.bind(lNoNegP);
                }
                a.movmskpsRX(X64Asm::RCX, X64Asm::XMM5);
                a.testRI32(X64Asm::RCX, sseMask);
                {
                    X64Asm::Label lNoZeroP;
                    a.je(lNoZeroP);
                    a.addRI32(X64Asm::R9, 1);
                    a.bind(lNoZeroP);
                }

                a.pandXM(X64Asm::XMM3, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, expMask)));
                a.movapsXX(X64Asm::XMM4, X64Asm::XMM3);
                a.pcmpgtdXM(X64Asm::XMM4, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, maxExp)));
                a.movupsXM(X64Asm::XMM1, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, minExp)));
                a.pcmpgtdXX(X64Asm::XMM1, X64Asm::XMM3);
                a.porXX(X64Asm::XMM4, X64Asm::XMM1);
                a.movapsXX(X64Asm::XMM1, X64Asm::XMM5);
                a.pandnXX(X64Asm::XMM1, X64Asm::XMM4); // XMM1 = badP

                a.movapsXX(X64Asm::XMM2, X64Asm::XMM0);
                a.pandXM(X64Asm::XMM2, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, absMask)));
                a.pcmpeqdXM(X64Asm::XMM2, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, zeroVec)));
                a.pandXX(X64Asm::XMM5, X64Asm::XMM2); // XMM5 = exactResultZero

                a.movapsXX(X64Asm::XMM2, X64Asm::XMM0);
                a.pandXM(X64Asm::XMM2, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, expMask)));
                a.movapsXX(X64Asm::XMM4, X64Asm::XMM2);
                a.pcmpgtdXM(X64Asm::XMM4, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, maxExp)));

                a.psubdXM(X64Asm::XMM3, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, cancelShift)));
                a.pcmpgtdXX(X64Asm::XMM3, X64Asm::XMM2); // XMM3 = cancel
                a.porXX(X64Asm::XMM1, X64Asm::XMM3); // badP | cancel
                a.movupsXM(X64Asm::XMM3, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, minExp)));
                a.pcmpgtdXX(X64Asm::XMM3, X64Asm::XMM2);
                a.porXX(X64Asm::XMM4, X64Asm::XMM3);
                a.movapsXX(X64Asm::XMM3, X64Asm::XMM5);
                a.pandnXX(X64Asm::XMM3, X64Asm::XMM4);
                a.porXX(X64Asm::XMM3, X64Asm::XMM1);

                a.movmskpsRX(X64Asm::RAX, X64Asm::XMM3);
                a.testRI32(X64Asm::RAX, sseMask);
                a.jne(lblSlow);
                a.movmskpsRX(X64Asm::RAX, X64Asm::XMM5);
                a.andRI32(X64Asm::RAX, sseMask);
            }
        }

        if (flagMode == 3u)
        {
            emitStoreApplyDest(a, X64Asm::XMM0, dstBase, dstOff, dest, X64Asm::XMM5);
            return;
        }

        a.movmskpsRX(X64Asm::RCX, X64Asm::XMM0);
        a.andRI32(X64Asm::RCX, sseMask);

        if (flagMode <= 1u)
        {
            a.xorRR32(X64Asm::RDX, X64Asm::RDX);
            a.testRR32(X64Asm::RAX, X64Asm::RAX);
            {
                X64Asm::Label lZ0;
                a.je(lZ0);
                a.addRI32(X64Asm::RDX, 1);
                a.bind(lZ0);
            }
            a.testRR32(X64Asm::RCX, X64Asm::RCX);
            {
                X64Asm::Label lS0;
                a.je(lS0);
                a.addRI32(X64Asm::RDX, 2);
                a.bind(lS0);
            }
        }
        else
        {
            a.xorRR32(X64Asm::RDX, X64Asm::RDX);
            a.xorRR32(X64Asm::R9, X64Asm::R9);
        }

        a.movzxR32Idx8(X64Asm::R8, X64Asm::RBP, X64Asm::RAX, static_cast<int32_t>(offsetof(Vu1JitContext, destReverse)));
        a.movzxR32Idx8(X64Asm::RCX, X64Asm::RBP, X64Asm::RCX, static_cast<int32_t>(offsetof(Vu1JitContext, destReverse)));
        a.shlRI32(X64Asm::RCX, 4u);
        a.orRR32(X64Asm::R8, X64Asm::RCX);

        emitStoreApplyDest(a, X64Asm::XMM0, dstBase, dstOff, dest, X64Asm::XMM5);

        if (flagMode == 1u)
        {
            a.movMR32(X64Asm::R14, L.deferredLastMacOff, X64Asm::R8);
            a.movMR32(X64Asm::R14, L.deferredLastStatusOff, X64Asm::RDX);
            a.orRR32(X64Asm::RDX, X64Asm::R9);
            a.orMR32(X64Asm::R14, L.deferredStickyStatusOff, X64Asm::RDX);
            a.movMI8(X64Asm::R14, L.hasDeferredFlagsOff, 1u);
        }
        else
        {
            X64Asm::Label lblNonLazy, lblFlagsDone, lblNoEvict, lblNotStopped;
            a.cmpMI8(X64Asm::R14, L.lazyFmacActiveOff, 0u);
            a.je(lblNonLazy);

            a.movRM32(X64Asm::RAX, X64Asm::R14, L.lazyFmacHeadOff);
            a.movRR32(X64Asm::RCX, X64Asm::RAX);
            a.addRI32(X64Asm::RCX, 1);
            a.movMR32(X64Asm::R14, L.lazyFmacHeadOff, X64Asm::RCX);
            a.andRI32(X64Asm::RAX, 3u);
            if (L.lazyEntryStride == 32)
            {
                a.shlRI32(X64Asm::RAX, 5u);
            }
            else if (L.lazyEntryStride == 24)
            {
                a.movRR32(X64Asm::RCX, X64Asm::RAX);
                a.shlRI32(X64Asm::RAX, 4u);
                a.shlRI32(X64Asm::RCX, 3u);
                a.addRR32(X64Asm::RAX, X64Asm::RCX);
            }
            else
            {
                a.jmp32(lblNonLazy);
            }
            a.leaRM64Idx(X64Asm::RCX, X64Asm::R14, X64Asm::RAX, L.lazyFmacRingOff);

            a.cmpMI8(X64Asm::RCX, L.lazyValidOff, 0u);
            a.je(lblNoEvict);
            a.movRM32(X64Asm::RAX, X64Asm::RCX, L.lazyMacOff);
            a.movMR32(X64Asm::R14, L.lazyLatestReadyMacOff, X64Asm::RAX);
            if (flagMode == 0u)
            {
                a.movRM32(X64Asm::RAX, X64Asm::RCX, L.lazyStatusOff);
                a.movMR32(X64Asm::R14, L.lazyLatestReadyStatusOff, X64Asm::RAX);
                a.movzxR32M8(X64Asm::RAX, X64Asm::RCX, L.lazyStickyOff);
                a.orMR8(X64Asm::R14, L.lazyStickyAccumOff, X64Asm::RAX);
            }
            else
            {
                a.movMI32(X64Asm::R14, L.lazyLatestReadyStatusOff, 0u);
            }
            a.movMI8(X64Asm::R14, L.lazyLatestReadyValidOff, 1u);
            a.bind(lblNoEvict);

            a.leaAdd64(X64Asm::RAX, X64Asm::R12, 4);
            a.movMR64(X64Asm::RCX, L.lazyReadyCycleOff, X64Asm::RAX);
            a.movMR64(X64Asm::RCX, L.lazyIssueCycleOff, X64Asm::R12);
            a.movMR32(X64Asm::RCX, L.lazyMacOff, X64Asm::R8);
            if (flagMode == 0u)
            {
                a.movMR32(X64Asm::RCX, L.lazyStatusOff, X64Asm::RDX);
                a.orRR32(X64Asm::RDX, X64Asm::R9);
                a.andRI32(X64Asm::RDX, 0xFu);
                a.movMR8(X64Asm::RCX, L.lazyStickyOff, X64Asm::RDX);
            }
            else
            {
                a.movMR32(X64Asm::RCX, L.lazyStatusOff, X64Asm::RDX);
                a.movMR8(X64Asm::RCX, L.lazyStickyOff, X64Asm::RDX);
            }
            a.movMI8(X64Asm::RCX, L.lazyValidOff, 1u);
            a.jmp32(lblFlagsDone);

            a.bind(lblNonLazy);
            a.movMR64(X64Asm::R14, L.cycleOff, X64Asm::R12);
            a.movRR64(X64Asm::RCX, X64Asm::R14);
            a.movRR32(X64Asm::RAX, X64Asm::RDX);
            a.movRR32(X64Asm::RDX, X64Asm::R8);
            a.movRR32(X64Asm::R8, X64Asm::RAX);
            a.movRM64(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, trampQueueFmacFlags)));
            a.callR64(X64Asm::RAX);
            a.movRM64(X64Asm::RSI, X64Asm::R14, L.nextCommitCycleOff);
            a.cmpMI8(X64Asm::R14, L.stopRequestedOff, 0u);
            a.je(lblNotStopped);
            a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, stopReason)), 2u);
            a.movRI64(X64Asm::RAX, reinterpret_cast<uint64_t>(epilogueExit));
            a.jmpR64(X64Asm::RAX);
            a.bind(lblNotStopped);

            a.bind(lblFlagsDone);
        }
    }

    inline void emitUpper(X64Asm &a, const RawDecodedInfo &p,
                          uint8_t dstBase, int32_t dstOff,
                          uint8_t accBase, int32_t accOff,
                          uint8_t flagMode, const Vu1InterpreterLayout &L,
                          void *epilogueExit, Vu1JitNormState &normState)
    {
        if (p.upperIsNop)
            return;

        const uint32_t instr = p.upper;
        const uint8_t op = static_cast<uint8_t>(instr & 0x3Fu);
        const uint8_t dest = DEST(instr);
        const uint8_t fs = FS(instr);
        const uint8_t ft = FT(instr);

        auto emitSlowUpper = [&]()
        {
            X64Asm::Label lOk;
            a.movMR64(X64Asm::R14, L.cycleOff, X64Asm::R12);
            a.movRR64(X64Asm::RCX, X64Asm::R14);
            a.movRI32(X64Asm::RDX, instr);
            a.leaRM64(X64Asm::R8, dstBase, dstOff);
            a.leaRM64(X64Asm::R9, accBase, accOff);
            a.movRM64(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, trampExecUpperSlow)));
            a.callR64(X64Asm::RAX);
            a.movRM64(X64Asm::RSI, X64Asm::R14, L.nextCommitCycleOff);
            a.cmpMI8(X64Asm::R14, L.stopRequestedOff, 0u);
            a.je(lOk);
            a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, stopReason)), 2u);
            a.movRI64(X64Asm::RAX, reinterpret_cast<uint64_t>(epilogueExit));
            a.jmpR64(X64Asm::RAX);
            a.bind(lOk);
        };

        if (op <= 0x2Fu)
        {
            if (op == 0x2Eu) // OPMSUB
            {
                if (dest == 0u)
                    return;
                if ((dest & 0x1u) != 0u && flagMode < 2u)
                {
                    emitSlowUpper();
                    return;
                }
                X64Asm::Label lblSlow, lblDone;
                emitLoadNormVf(a, X64Asm::XMM2, fs, L.stateVfOff, X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5, normState);
                emitLoadNormVf(a, X64Asm::XMM1, ft, L.stateVfOff, X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5, normState);
                a.pshufdXX(X64Asm::XMM2, X64Asm::XMM2, 0xC9u);
                a.pshufdXX(X64Asm::XMM1, X64Asm::XMM1, 0xD2u);
                a.movupsXM(X64Asm::XMM0, X64Asm::RBX, L.stateAccOff);
                if (!normState.acc)
                    emitNormalizeVec(a, X64Asm::XMM0, X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5);
                if ((dest & 0x1u) != 0u)
                {
                    a.pxorXX(X64Asm::XMM4, X64Asm::XMM4);
                    a.blendpsXX(X64Asm::XMM2, X64Asm::XMM4, 0x8u);
                    a.blendpsXX(X64Asm::XMM1, X64Asm::XMM4, 0x8u);
                    a.blendpsXX(X64Asm::XMM0, X64Asm::XMM4, 0x8u);
                }
                a.movapsXX(X64Asm::XMM3, X64Asm::XMM2);
                a.mulpsXX(X64Asm::XMM3, X64Asm::XMM1);
                a.subpsXX(X64Asm::XMM0, X64Asm::XMM3);
                emitFmacFastFlagsAndStore(a, 2u, dest, flagMode, dstBase, dstOff, L, lblSlow, epilogueExit);
                a.jmp32(lblDone);
                a.bind(lblSlow);
                emitSlowUpper();
                a.bind(lblDone);
                return;
            }

            const bool isAddSub = (op <= 0x07u) || op == 0x20u || op == 0x22u || op == 0x24u || op == 0x26u || op == 0x28u || op == 0x2Cu;
            const bool isMul = (op >= 0x18u && op <= 0x1Cu) || op == 0x1Eu || op == 0x2Au;
            const bool isMaddSub = (op >= 0x08u && op <= 0x0Fu) || op == 0x21u || op == 0x23u || op == 0x25u || op == 0x27u || op == 0x29u || op == 0x2Du;
            const bool isMax = (op >= 0x10u && op <= 0x13u) || op == 0x1Du || op == 0x2Bu;
            const bool isMin = (op >= 0x14u && op <= 0x17u) || op == 0x1Fu || op == 0x2Fu;
            const bool isSub = (op >= 0x04u && op <= 0x07u) || (op >= 0x0Cu && op <= 0x0Fu) ||
                               op == 0x24u || op == 0x25u || op == 0x26u || op == 0x27u || op == 0x2Cu || op == 0x2Du;

            if (!isAddSub && !isMul && !isMaddSub && !isMax && !isMin)
            {
                emitSlowUpper();
                return;
            }

            auto loadRight = [&]()
            {
                if (op <= 0x1Bu)
                    emitLoadNormVfBroadcast(a, X64Asm::XMM1, ft, static_cast<uint8_t>(op & 3u),
                                            L.stateVfOff,
                                            X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5, normState);
                else if (op == 0x1Cu || op == 0x20u || op == 0x21u || op == 0x24u || op == 0x25u)
                    emitLoadNormBroadcastMem(a, X64Asm::XMM1, X64Asm::RBX, L.stateQOff, X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5, normState.qReg);
                else if (op == 0x1Du || op == 0x1Eu || op == 0x1Fu || op == 0x22u || op == 0x23u || op == 0x26u || op == 0x27u)
                    emitLoadNormBroadcastMem(a, X64Asm::XMM1, X64Asm::RBX, L.stateIOff, X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5, normState.iReg);
                else
                    emitLoadNormVf(a, X64Asm::XMM1, ft, L.stateVfOff, X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5, normState);
            };

            if (dest == 0u)
                return;

            // Load vleft in XMM2, vright in XMM1
            emitLoadNormVf(a, X64Asm::XMM2, fs, L.stateVfOff, X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5, normState);
            loadRight();

            if (isMax || isMin)
            {
                a.movapsXX(X64Asm::XMM0, X64Asm::XMM2);
                if (isMax)
                    a.maxpsXX(X64Asm::XMM0, X64Asm::XMM1);
                else
                    a.minpsXX(X64Asm::XMM0, X64Asm::XMM1);
                emitStoreApplyDest(a, X64Asm::XMM0, dstBase, dstOff, dest, X64Asm::XMM5);
                return;
            }

            X64Asm::Label lblSlow, lblDone;
            uint8_t kind = 0u;
            if (isAddSub)
            {
                kind = 0u;
                a.movapsXX(X64Asm::XMM0, X64Asm::XMM2);
                if (isSub)
                    a.subpsXX(X64Asm::XMM0, X64Asm::XMM1);
                else
                    a.addpsXX(X64Asm::XMM0, X64Asm::XMM1);
            }
            else if (isMul)
            {
                kind = 1u;
                a.movapsXX(X64Asm::XMM0, X64Asm::XMM2);
                a.mulpsXX(X64Asm::XMM0, X64Asm::XMM1);
            }
            else // MaddSub
            {
                kind = 2u;
                a.movupsXM(X64Asm::XMM0, X64Asm::RBX, L.stateAccOff);
                if (!normState.acc)
                    emitNormalizeVec(a, X64Asm::XMM0, X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5);
                a.movapsXX(X64Asm::XMM3, X64Asm::XMM2);
                a.mulpsXX(X64Asm::XMM3, X64Asm::XMM1);
                if (isSub)
                    a.subpsXX(X64Asm::XMM0, X64Asm::XMM3);
                else
                    a.addpsXX(X64Asm::XMM0, X64Asm::XMM3);
            }

            emitFmacFastFlagsAndStore(a, kind, dest, flagMode, dstBase, dstOff, L, lblSlow, epilogueExit);
            a.jmp32(lblDone);

            a.bind(lblSlow);
            emitSlowUpper();

            a.bind(lblDone);
            return;
        }

        // Special group (op >= 0x3C)
        const uint8_t spec = static_cast<uint8_t>((instr & 3u) | ((instr >> 4) & 0x7Cu));
        if (spec == 0x2Fu || spec == 0x30u)
            return;
        if (spec == 0x2Eu) // OPMULA
        {
            if (dest == 0u)
                return;
            X64Asm::Label lblSlow, lblDone;
            emitLoadNormVf(a, X64Asm::XMM2, fs, L.stateVfOff, X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5, normState);
            emitLoadNormVf(a, X64Asm::XMM1, ft, L.stateVfOff, X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5, normState);
            a.pshufdXX(X64Asm::XMM2, X64Asm::XMM2, 0xC9u);
            a.pshufdXX(X64Asm::XMM1, X64Asm::XMM1, 0xD2u);
            if ((dest & 0x1u) != 0u)
            {
                a.pxorXX(X64Asm::XMM4, X64Asm::XMM4);
                a.blendpsXX(X64Asm::XMM2, X64Asm::XMM4, 0x8u);
                a.blendpsXX(X64Asm::XMM1, X64Asm::XMM4, 0x8u);
            }
            a.movapsXX(X64Asm::XMM0, X64Asm::XMM2);
            a.mulpsXX(X64Asm::XMM0, X64Asm::XMM1);
            emitFmacFastFlagsAndStore(a, 1u, dest, flagMode, accBase, accOff, L, lblSlow, epilogueExit);
            a.jmp32(lblDone);
            a.bind(lblSlow);
            emitSlowUpper();
            a.bind(lblDone);
            return;
        }
        if (spec >= 0x10u && spec <= 0x13u) // ITOF0,4,12,15 -> dst (vt)
        {
            a.cvtdq2psXM(X64Asm::XMM0, X64Asm::RBX, L.stateVfOff + static_cast<int32_t>(fs) * 16);
            if (spec == 0x11u)
                a.mulpsXM(X64Asm::XMM0, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, scaleInv16)));
            else if (spec == 0x12u)
                a.mulpsXM(X64Asm::XMM0, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, scaleInv4096)));
            else if (spec == 0x13u)
                a.mulpsXM(X64Asm::XMM0, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, scaleInv32768)));
            emitStoreApplyDest(a, X64Asm::XMM0, dstBase, dstOff, dest, X64Asm::XMM5);
            return;
        }
        if (spec >= 0x14u && spec <= 0x17u) // FTOI0,4,12,15 -> dst (vt)
        {
            emitLoadNormVf(a, X64Asm::XMM0, fs, L.stateVfOff, X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5, normState);
            if (spec == 0x15u)
                a.mulpsXM(X64Asm::XMM0, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, scaleMul16)));
            else if (spec == 0x16u)
                a.mulpsXM(X64Asm::XMM0, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, scaleMul4096)));
            else if (spec == 0x17u)
                a.mulpsXM(X64Asm::XMM0, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, scaleMul32768)));
            a.movapsXX(X64Asm::XMM1, X64Asm::XMM0);
            a.cmpnltpsXM(X64Asm::XMM1, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pos2p31)));
            a.cvttps2dqXX(X64Asm::XMM0, X64Asm::XMM0);
            a.pxorXX(X64Asm::XMM0, X64Asm::XMM1);
            emitStoreApplyDest(a, X64Asm::XMM0, dstBase, dstOff, dest, X64Asm::XMM5);
            return;
        }
        if (spec == 0x1Du) // ABS -> dst (vt)
        {
            emitLoadNormVf(a, X64Asm::XMM0, fs, L.stateVfOff, X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5, normState);
            a.andpsXM(X64Asm::XMM0, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, absMask)));
            emitStoreApplyDest(a, X64Asm::XMM0, dstBase, dstOff, dest, X64Asm::XMM5);
            return;
        }
        if (spec == 0x1Fu) // CLIP
        {
            X64Asm::Label lPreCheckFlag, lPreCheckDone, lFlagPipelineClip, lSlowClip, lSlotReadyDone, lDoneClip, lNoCommit;
            a.cmpMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, lazyClipActive)), 0u);
            a.je(lPreCheckFlag);
            a.movRM32(X64Asm::R8, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, lazyClipHead)));
            a.andRI32(X64Asm::R8, 3u);
            a.shlRI32(X64Asm::R8, 4u);
            a.leaRM64Idx(X64Asm::RCX, X64Asm::RBP, X64Asm::R8,
                         static_cast<int32_t>(offsetof(Vu1JitContext, lazyClipRing)));
            a.cmpMI8(X64Asm::RCX, static_cast<int32_t>(offsetof(Vu1JitContext::LazyClipEntry, valid)), 0u);
            a.je(lPreCheckDone);
            a.movRM64(X64Asm::RDX, X64Asm::RCX,
                      static_cast<int32_t>(offsetof(Vu1JitContext::LazyClipEntry, readyCycle)));
            a.cmpRR64(X64Asm::RDX, X64Asm::R12);
            a.ja(lSlowClip);
            a.jmp32(lPreCheckDone);

            a.bind(lPreCheckFlag);
            a.cmpMI8(X64Asm::R14, L.flagActiveMaskOff, 0xFFu);
            a.je(lSlowClip);

            a.bind(lPreCheckDone);
            a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateVfOff + static_cast<int32_t>(ft) * 16 + 12);
            a.movRR32(X64Asm::RCX, X64Asm::RAX);
            a.andRI32(X64Asm::RCX, 0x7F800000u);
            a.andRI32(X64Asm::RAX, 0x7FFFFFFFu);
            a.movRI32(X64Asm::RDX, 0x007FFFFFu);
            a.testRR32(X64Asm::RCX, X64Asm::RCX);
            a.cmoveRR32(X64Asm::RAX, X64Asm::RDX);
            a.movdXR32(X64Asm::XMM1, X64Asm::RAX);
            a.pshufdXX(X64Asm::XMM1, X64Asm::XMM1, 0x00u);

            a.movupsXM(X64Asm::XMM0, X64Asm::RBX, L.stateVfOff + static_cast<int32_t>(fs) * 16);
            a.movapsXX(X64Asm::XMM2, X64Asm::XMM0);
            a.pcmpgtdXX(X64Asm::XMM2, X64Asm::XMM1);
            a.movmskpsRX(X64Asm::RAX, X64Asm::XMM2);

            a.movapsXX(X64Asm::XMM2, X64Asm::XMM0);
            a.pxorXM(X64Asm::XMM2, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, signMask)));
            a.pcmpgtdXX(X64Asm::XMM2, X64Asm::XMM1);
            a.movmskpsRX(X64Asm::RCX, X64Asm::XMM2);

            a.andRI32(X64Asm::RAX, 7u);
            a.andRI32(X64Asm::RCX, 7u);
            a.movzxR32Idx8(X64Asm::R8, X64Asm::RBP, X64Asm::RAX, static_cast<int32_t>(offsetof(Vu1JitContext, clipPosLut)));
            a.movzxR32Idx8(X64Asm::RDX, X64Asm::RBP, X64Asm::RCX, static_cast<int32_t>(offsetof(Vu1JitContext, clipPosLut)));
            a.shlRI32(X64Asm::RDX, 1u);
            a.orRR32(X64Asm::RDX, X64Asm::R8);

            a.movRM32(X64Asm::RAX, X64Asm::R14, L.workingClipOff);
            a.shlRI32(X64Asm::RAX, 6u);
            a.orRR32(X64Asm::RAX, X64Asm::RDX);
            a.andRI32(X64Asm::RAX, 0x00FFFFFFu);
            a.movMR32(X64Asm::R14, L.workingClipOff, X64Asm::RAX);

            a.cmpMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, lazyClipActive)), 0u);
            a.je(lFlagPipelineClip);

            a.movRM32(X64Asm::R8, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, lazyClipHead)));
            a.movRR32(X64Asm::RCX, X64Asm::R8);
            a.andRI32(X64Asm::RCX, 3u);
            a.shlRI32(X64Asm::RCX, 4u);
            a.leaRM64Idx(X64Asm::RCX, X64Asm::RBP, X64Asm::RCX,
                         static_cast<int32_t>(offsetof(Vu1JitContext, lazyClipRing)));
            a.cmpMI8(X64Asm::RCX, static_cast<int32_t>(offsetof(Vu1JitContext::LazyClipEntry, valid)), 0u);
            a.je(lSlotReadyDone);
            a.movRM32(X64Asm::RDX, X64Asm::RCX,
                      static_cast<int32_t>(offsetof(Vu1JitContext::LazyClipEntry, clip)));
            a.movMR32(X64Asm::RBX, L.stateClipOff, X64Asm::RDX);
            a.bind(lSlotReadyDone);
            a.leaAdd64(X64Asm::RDX, X64Asm::R12, 4);
            a.movMR64(X64Asm::RCX,
                      static_cast<int32_t>(offsetof(Vu1JitContext::LazyClipEntry, readyCycle)),
                      X64Asm::RDX);
            a.movMR32(X64Asm::RCX,
                      static_cast<int32_t>(offsetof(Vu1JitContext::LazyClipEntry, clip)),
                      X64Asm::RAX);
            a.movMI8(X64Asm::RCX, static_cast<int32_t>(offsetof(Vu1JitContext::LazyClipEntry, valid)), 1u);
            a.addRI32(X64Asm::R8, 1);
            a.movMR32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, lazyClipHead)), X64Asm::R8);
            a.jmp32(lDoneClip);

            a.bind(lFlagPipelineClip);
            a.movzxR32M8(X64Asm::RCX, X64Asm::R14, L.flagActiveMaskOff);
            a.xorRI32(X64Asm::RCX, 0xFFu);
            a.bsfRR32(X64Asm::R8, X64Asm::RCX);
            a.movzxR32Idx8(X64Asm::RDX, X64Asm::RBP, X64Asm::R8, static_cast<int32_t>(offsetof(Vu1JitContext, bitMaskLut)));
            a.orMR8(X64Asm::R14, L.flagActiveMaskOff, X64Asm::RDX);

            a.imulRI32(X64Asm::R8, X64Asm::R8, L.flagEntryStride);
            a.leaRM64Idx(X64Asm::RCX, X64Asm::R14, X64Asm::R8, L.flagPipelineOff);
            a.movMI8(X64Asm::RCX, L.flagValidOff, 1u);
            a.movMR64(X64Asm::RCX, L.flagIssueCycleOff, X64Asm::R12);
            a.leaAdd64(X64Asm::RDX, X64Asm::R12, 4);
            a.movMR64(X64Asm::RCX, L.flagReadyCycleOff, X64Asm::RDX);
            a.movMR32(X64Asm::RCX, L.flagClipOff, X64Asm::RAX);
            a.movMI8(X64Asm::RCX, L.flagWritesMacOff, 0u);
            a.movMI8(X64Asm::RCX, L.flagWritesStatusOff, 0u);
            a.movMI8(X64Asm::RCX, L.flagWritesStickyOff, 0u);
            a.movMI8(X64Asm::RCX, L.flagWritesClipOff, 1u);

            a.cmpRR64(X64Asm::RDX, X64Asm::RSI);
            a.jae(lNoCommit);
            a.movRR64(X64Asm::RSI, X64Asm::RDX);
            a.movMR64(X64Asm::R14, L.nextCommitCycleOff, X64Asm::RSI);
            a.bind(lNoCommit);
            a.jmp32(lDoneClip);

            a.bind(lSlowClip);
            emitFlushLazyClipIfActive(a, L);
            emitSlowUpper();
            a.bind(lDoneClip);
            return;
        }

        const bool isAddSubA = (spec <= 0x07u) || spec == 0x20u || spec == 0x22u || spec == 0x24u || spec == 0x26u || spec == 0x28u || spec == 0x2Cu;
        const bool isMulA = (spec >= 0x18u && spec <= 0x1Cu) || spec == 0x1Eu || spec == 0x2Au;
        const bool isMaddSubA = (spec >= 0x08u && spec <= 0x0Fu) || spec == 0x21u || spec == 0x23u || spec == 0x25u || spec == 0x27u || spec == 0x29u || spec == 0x2Du;
        const bool isSubA = (spec >= 0x04u && spec <= 0x07u) || (spec >= 0x0Cu && spec <= 0x0Fu) ||
                            spec == 0x24u || spec == 0x25u || spec == 0x26u || spec == 0x27u || spec == 0x2Cu || spec == 0x2Du;

        if (!isAddSubA && !isMulA && !isMaddSubA)
        {
            emitSlowUpper();
            return;
        }

        emitLoadNormVf(a, X64Asm::XMM2, fs, L.stateVfOff, X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5, normState);
        if (spec <= 0x1Bu)
            emitLoadNormVfBroadcast(a, X64Asm::XMM1, ft, static_cast<uint8_t>(spec & 3u),
                                    L.stateVfOff,
                                    X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5, normState);
        else if (spec == 0x1Cu || spec == 0x20u || spec == 0x21u || spec == 0x24u || spec == 0x25u)
            emitLoadNormBroadcastMem(a, X64Asm::XMM1, X64Asm::RBX, L.stateQOff, X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5, normState.qReg);
        else if (spec == 0x1Eu || spec == 0x22u || spec == 0x23u || spec == 0x26u || spec == 0x27u)
            emitLoadNormBroadcastMem(a, X64Asm::XMM1, X64Asm::RBX, L.stateIOff, X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5, normState.iReg);
        else
            emitLoadNormVf(a, X64Asm::XMM1, ft, L.stateVfOff, X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5, normState);

        if (dest == 0u)
            return;

        X64Asm::Label lblSlow, lblDone;
        uint8_t kind = 0u;
        if (isAddSubA)
        {
            kind = 0u;
            a.movapsXX(X64Asm::XMM0, X64Asm::XMM2);
            if (isSubA)
                a.subpsXX(X64Asm::XMM0, X64Asm::XMM1);
            else
                a.addpsXX(X64Asm::XMM0, X64Asm::XMM1);
        }
        else if (isMulA)
        {
            kind = 1u;
            a.movapsXX(X64Asm::XMM0, X64Asm::XMM2);
            a.mulpsXX(X64Asm::XMM0, X64Asm::XMM1);
        }
        else
        {
            kind = 2u;
            a.movupsXM(X64Asm::XMM0, X64Asm::RBX, L.stateAccOff);
            if (!normState.acc)
                emitNormalizeVec(a, X64Asm::XMM0, X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5);
            a.movapsXX(X64Asm::XMM3, X64Asm::XMM2);
            a.mulpsXX(X64Asm::XMM3, X64Asm::XMM1);
            if (isSubA)
                a.subpsXX(X64Asm::XMM0, X64Asm::XMM3);
            else
                a.addpsXX(X64Asm::XMM0, X64Asm::XMM3);
        }

        emitFmacFastFlagsAndStore(a, kind, dest, flagMode, accBase, accOff, L, lblSlow, epilogueExit);
        a.jmp32(lblDone);

        a.bind(lblSlow);
        emitSlowUpper();

        a.bind(lblDone);
    }

    struct StaticReadyFilter
    {
        uint8_t upperVfMask[2]{0xFu, 0xFu};
        uint8_t lowerVfMask[2]{0xFu, 0xFu};
        uint8_t accMask = 0xFu;
        uint16_t viMask = 0xFFFEu;
    };

    inline void emitWaitForReady(X64Asm &a, const RawDecodedInfo &p, const Vu1InterpreterLayout &L,
                                 uint32_t pairPc, bool inBranchDelay, void *epilogueExit,
                                 const StaticReadyFilter *readyFilter = nullptr,
                                 JitColdStubs *cold = nullptr)
    {
        const uint8_t upVfMask0 = static_cast<uint8_t>(p.upperVfReadLanes[0] & (readyFilter ? readyFilter->upperVfMask[0] : 0xFu));
        const uint8_t upVfMask1 = static_cast<uint8_t>(p.upperVfReadLanes[1] & (readyFilter ? readyFilter->upperVfMask[1] : 0xFu));
        const uint8_t loVfMask0 = static_cast<uint8_t>(p.lowerVfReadLanes[0] & (readyFilter ? readyFilter->lowerVfMask[0] : 0xFu));
        const uint8_t loVfMask1 = static_cast<uint8_t>(p.lowerVfReadLanes[1] & (readyFilter ? readyFilter->lowerVfMask[1] : 0xFu));
        const uint8_t accMask = static_cast<uint8_t>(p.upperAccRead & (readyFilter ? readyFilter->accMask : 0xFu));
        uint16_t viMask = static_cast<uint16_t>(p.lowerViRead & 0xFFFEu & (readyFilter ? readyFilter->viMask : 0xFFFEu));

        uint8_t vfNeedMask[32]{};
        uint8_t vfUniqueRegs[4]{};
        uint8_t vfUniqueCount = 0u;
        auto addVfCheck = [&](uint8_t reg, uint8_t lanes)
        {
            if (reg == 0u || lanes == 0u)
                return;
            if (vfNeedMask[reg] == 0u)
                vfUniqueRegs[vfUniqueCount++] = reg;
            vfNeedMask[reg] |= lanes;
        };
        for (uint8_t i = 0; i < p.upperVfReadCount; ++i)
            addVfCheck(p.upperVfReadReg[i], i == 0u ? upVfMask0 : upVfMask1);
        for (uint8_t i = 0; i < p.lowerVfReadCount; ++i)
            addVfCheck(p.lowerVfReadReg[i], i == 0u ? loVfMask0 : loVfMask1);

        const bool hasRegReads = (vfUniqueCount > 0u || accMask != 0u || viMask != 0u);
        const bool hasRes = (p.resourceCheckMask != 0u);
        if (!hasRegReads && !hasRes)
            return;

        if (cold && !hasRes && accMask == 0u)
        {
            const uint32_t viCnt = static_cast<uint32_t>(std::popcount(viMask));
            if ((vfUniqueCount == 1u && viCnt == 0u && vfNeedMask[vfUniqueRegs[0]] == 0xFu) ||
                (vfUniqueCount == 0u && viCnt == 1u))
            {
                const int32_t memOff = (vfUniqueCount == 1u)
                    ? (L.vfAnyReadyOff + static_cast<int32_t>(vfUniqueRegs[0]) * 8)
                    : (L.viReadyOff + static_cast<int32_t>(std::countr_zero(viMask)) * 8);
                cold->waitStalls.emplace_back();
                auto &ws = cold->waitStalls.back();
                ws.pairPc = pairPc;
                ws.inBranchDelay = inBranchDelay;
                ws.singleMemOff = memOff;
                a.bind(ws.lblWaitCheck);
                a.cmpRM64(X64Asm::R12, X64Asm::R14, memOff);
                a.jb(ws.lblStall);
                a.bind(ws.lblDone);
                return;
            }
        }

        X64Asm::Label lblDone, lblWaitCheck;
        if (!hasRes)
        {
            a.cmpRM64(X64Asm::R12, X64Asm::R14, L.maxReadyBusyCycleOff);
            a.jae(lblDone);
        }

        a.bind(lblWaitCheck);
        a.movRR64(X64Asm::RAX, X64Asm::R12);

        auto emitCheckVf = [&](uint8_t reg, uint8_t lanes)
        {
            if (reg == 0u || lanes == 0u)
                return;
            if (lanes == 0xFu)
            {
                a.cmpRM64(X64Asm::RAX, X64Asm::R14, L.vfAnyReadyOff + static_cast<int32_t>(reg) * 8);
                a.cmovbRM64(X64Asm::RAX, X64Asm::R14, L.vfAnyReadyOff + static_cast<int32_t>(reg) * 8);
            }
            else
            {
                X64Asm::Label lSkip;
                a.cmpRM64(X64Asm::RAX, X64Asm::R14, L.vfAnyReadyOff + static_cast<int32_t>(reg) * 8);
                a.jae(lSkip);
                for (int c = 0; c < 4; ++c)
                {
                    if ((lanes & (8u >> c)) != 0u)
                    {
                        const int32_t off = L.vfReadyOff + static_cast<int32_t>(reg) * 32 + c * 8;
                        a.cmpRM64(X64Asm::RAX, X64Asm::R14, off);
                        a.cmovbRM64(X64Asm::RAX, X64Asm::R14, off);
                    }
                }
                a.bind(lSkip);
            }
        };

        for (uint8_t u = 0; u < vfUniqueCount; ++u)
            emitCheckVf(vfUniqueRegs[u], vfNeedMask[vfUniqueRegs[u]]);

        if (accMask != 0u)
        {
            X64Asm::Label lSkipAcc;
            a.cmpRM64(X64Asm::RAX, X64Asm::R14, L.accAnyReadyOff);
            a.jae(lSkipAcc);
            for (int c = 0; c < 4; ++c)
            {
                if ((accMask & (8u >> c)) != 0u)
                {
                    const int32_t off = L.accReadyOff + c * 8;
                    a.cmpRM64(X64Asm::RAX, X64Asm::R14, off);
                    a.cmovbRM64(X64Asm::RAX, X64Asm::R14, off);
                }
            }
            a.bind(lSkipAcc);
        }

        while (viMask != 0u)
        {
            const uint32_t reg = static_cast<uint32_t>(std::countr_zero(viMask));
            viMask &= static_cast<uint16_t>(viMask - 1u);
            const int32_t off = L.viReadyOff + static_cast<int32_t>(reg) * 8;
            a.cmpRM64(X64Asm::RAX, X64Asm::R14, off);
            a.cmovbRM64(X64Asm::RAX, X64Asm::R14, off);
        }

        const uint8_t rmask = p.resourceCheckMask;
        if ((rmask & 0x05u) != 0u)
        {
            X64Asm::Label lNoFdiv;
            a.cmpMI8(X64Asm::R14, L.fdivValidOff, 0u);
            a.je(lNoFdiv);
            a.cmpRM64(X64Asm::RAX, X64Asm::R14, L.fdivReadyCycleOff);
            a.cmovbRM64(X64Asm::RAX, X64Asm::R14, L.fdivReadyCycleOff);
            a.bind(lNoFdiv);
        }
        if ((rmask & 0x02u) != 0u)
        {
            a.cmpRM64(X64Asm::RAX, X64Asm::R14, L.efuResourceReadyOff);
            a.cmovbRM64(X64Asm::RAX, X64Asm::R14, L.efuResourceReadyOff);
        }
        if ((rmask & 0x08u) != 0u)
        {
            X64Asm::Label lNoEfu, lNoEfu0, lNoEfu1;
            a.movzxR32M8(X64Asm::RCX, X64Asm::R14, L.efuActiveMaskOff);
            a.testRI32(X64Asm::RCX, 3u);
            a.je(lNoEfu);
            a.testRI32(X64Asm::RCX, 1u);
            a.je(lNoEfu0);
            a.cmpRM64(X64Asm::RAX, X64Asm::R14, L.efu0ReadyCycleOff);
            a.cmovbRM64(X64Asm::RAX, X64Asm::R14, L.efu0ReadyCycleOff);
            a.bind(lNoEfu0);
            a.testRI32(X64Asm::RCX, 2u);
            a.je(lNoEfu1);
            a.cmpRM64(X64Asm::RAX, X64Asm::R14, L.efu1ReadyCycleOff);
            a.cmovbRM64(X64Asm::RAX, X64Asm::R14, L.efu1ReadyCycleOff);
            a.bind(lNoEfu1);
            a.bind(lNoEfu);
        }
        if ((rmask & 0x10u) != 0u)
        {
            X64Asm::Label lNoXgk;
            a.cmpMI8(X64Asm::R14, L.xgkickActiveOff, 0u);
            a.je(lNoXgk);
            a.movMR64(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, savedWaitTarget)), X64Asm::RAX);
            a.movMR64(X64Asm::R14, L.cycleOff, X64Asm::R12);
            a.movMR64(X64Asm::RBX, L.stateCyclesOff, X64Asm::R12);
            a.movRR64(X64Asm::RCX, X64Asm::R14);
            a.movRR64(X64Asm::RDX, X64Asm::R12);
            a.movRR64(X64Asm::R8, X64Asm::R13);
            a.movRM64(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, trampWaitXgkickDone)));
            a.callR64(X64Asm::RAX);
            a.movRM64(X64Asm::R12, X64Asm::R14, L.cycleOff);
            a.movRM64(X64Asm::RSI, X64Asm::R14, L.nextCommitCycleOff);
            a.movRM64(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, savedWaitTarget)));
            a.cmpMI8(X64Asm::R14, L.xgkickActiveOff, 0u);
            a.je(lNoXgk);
            a.leaAdd64(X64Asm::RCX, X64Asm::R12, 1);
            a.cmpRR64(X64Asm::RAX, X64Asm::RCX);
            a.cmovbRR64(X64Asm::RAX, X64Asm::RCX);
            a.bind(lNoXgk);
        }

        if (cold)
        {
            cold->waitStalls.emplace_back();
            auto &ws = cold->waitStalls.back();
            ws.pairPc = pairPc;
            ws.inBranchDelay = inBranchDelay;
            ws.singleMemOff = 0;
            a.cmpRR64(X64Asm::RAX, X64Asm::R12);
            a.ja(ws.lblStall);
            a.bind(lblDone);
            ws.lblWaitCheck = lblWaitCheck;
            ws.lblDone = lblDone;
            return;
        }

        X64Asm::Label lblSlowAdv, lblHitBudget;
        a.cmpRR64(X64Asm::RAX, X64Asm::R12);
        a.jbe(lblDone);
        a.cmpRR64(X64Asm::RAX, X64Asm::R13);
        a.jae(lblHitBudget);

        a.cmpRR64(X64Asm::RAX, X64Asm::RSI);
        a.jae(lblSlowAdv);
        a.movRR64(X64Asm::R12, X64Asm::RAX);
        a.jmp32(lblDone);

        a.bind(lblSlowAdv);
        a.movMR64(X64Asm::R14, L.cycleOff, X64Asm::R12);
        emitCallTrampAdvanceTo(a, X64Asm::RAX);
        a.movRM64(X64Asm::R12, X64Asm::R14, L.cycleOff);
        a.movRM64(X64Asm::RSI, X64Asm::R14, L.nextCommitCycleOff);
        a.jmp32(lblWaitCheck);

        a.bind(lblHitBudget);
        a.movMR64(X64Asm::R14, L.cycleOff, X64Asm::R12);
        emitCallTrampAdvanceTo(a, X64Asm::R13);
        a.movRM64(X64Asm::R12, X64Asm::R14, L.cycleOff);
        a.movRM64(X64Asm::RSI, X64Asm::R14, L.nextCommitCycleOff);
        if (inBranchDelay)
        {
            X64Asm::Label lNoBranch;
            a.cmpMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTaken)), 0u);
            a.je(lNoBranch);
            a.movMI8(X64Asm::RBX, L.stateBranchPendingOff, 1u);
            a.movMI32(X64Asm::RBX, L.stateBranchDelayOff, 0u);
            a.movRM32(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTarget)));
            a.movMR32(X64Asm::RBX, L.stateBranchTargetOff, X64Asm::RAX);
            a.bind(lNoBranch);
        }
        a.movMI32(X64Asm::RBX, L.statePcOff, pairPc);
        a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, stopReason)), 0u);
        a.movRI64(X64Asm::RAX, reinterpret_cast<uint64_t>(epilogueExit));
        a.jmpR64(X64Asm::RAX);

        a.bind(lblDone);
    }

    inline void emitLowerOrBranch(X64Asm &a, const RawDecodedInfo &p,
                                  uint32_t pairPc, uint32_t microMask,
                                  uint8_t lowerDstBase, int32_t lowerDstOff,
                                  const Vu1InterpreterLayout &L,
                                  bool checkBackupForBranch,
                                  void *epilogueExit, Vu1JitNormState &normState)
    {
        if (p.iBit)
        {
            const float normI = fastNormalizeVuOperand(std::bit_cast<float>(p.lower));
            a.movMI32(X64Asm::RBX, L.stateIOff, std::bit_cast<uint32_t>(normI));
            return;
        }
        if (p.lowerIsNop)
            return;

        const uint32_t instr = p.lower;
        const uint8_t opHi = static_cast<uint8_t>((instr >> 25) & 0x7Fu);
        const uint8_t dest = static_cast<uint8_t>((instr >> 21) & 0xFu);
        const uint8_t vfT = FT(instr);
        const uint8_t vfS = FS(instr);
        const uint8_t viT = VIT(instr);
        const uint8_t viS = VIS(instr);
        const uint8_t viD = VID(instr);

        auto emitSlowLower = [&]()
        {
            X64Asm::Label lOk;
            a.movMR64(X64Asm::R14, L.cycleOff, X64Asm::R12);
            a.movMI32(X64Asm::RBX, L.statePcOff, pairPc);
            emitFlushLazyClipIfActive(a, L);
            a.movRR64(X64Asm::RCX, X64Asm::R14);
            a.movRI32(X64Asm::RDX, instr);
            a.movRI32(X64Asm::R8, p.upper);
            a.leaRM64(X64Asm::R9, lowerDstBase, lowerDstOff);
            a.movRM64(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, trampExecLowerSlow)));
            a.callR64(X64Asm::RAX);
            a.movRM64(X64Asm::RSI, X64Asm::R14, L.nextCommitCycleOff);
            a.cmpMI8(X64Asm::R14, L.stopRequestedOff, 0u);
            a.je(lOk);
            a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, stopReason)), 2u);
            a.movRI64(X64Asm::RAX, reinterpret_cast<uint64_t>(epilogueExit));
            a.jmpR64(X64Asm::RAX);
            a.bind(lOk);
        };

        auto emitSignExtendWriteVi = [&](uint8_t reg, uint8_t valReg)
        {
            if (reg == 0u)
                return;
            a.movsxR32R16(valReg, valReg);
            a.movMR32(X64Asm::RBX, L.stateViOff + static_cast<int32_t>(reg) * 4, valReg);
        };

        auto emitSyncLazyFmacInline = [&]()
        {
            X64Asm::Label lSkipLazy, lNoLatest, lLoop, lNextSlot;
            a.cmpMI8(X64Asm::R14, L.lazyFmacActiveOff, 0u);
            a.je(lSkipLazy);

            a.cmpMI8(X64Asm::R14, L.lazyLatestReadyValidOff, 0u);
            a.je(lNoLatest);
            a.movRM32(X64Asm::RAX, X64Asm::R14, L.lazyLatestReadyMacOff);
            a.movMR32(X64Asm::RBX, L.stateMacOff, X64Asm::RAX);
            a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateStatusOff);
            a.andRI32(X64Asm::RAX, 0xFF0u);
            a.movRM32(X64Asm::RCX, X64Asm::R14, L.lazyLatestReadyStatusOff);
            a.andRI32(X64Asm::RCX, 0xFu);
            a.orRR32(X64Asm::RAX, X64Asm::RCX);
            a.movzxR32M8(X64Asm::RCX, X64Asm::R14, L.lazyStickyAccumOff);
            a.andRI32(X64Asm::RCX, 0xFu);
            a.shlRI32(X64Asm::RCX, 6u);
            a.orRR32(X64Asm::RAX, X64Asm::RCX);
            a.movMR32(X64Asm::RBX, L.stateStatusOff, X64Asm::RAX);
            a.movMI8(X64Asm::R14, L.lazyLatestReadyValidOff, 0u);
            a.movMI8(X64Asm::R14, L.lazyStickyAccumOff, 0u);
            a.bind(lNoLatest);

            a.movRM32(X64Asm::R8, X64Asm::R14, L.lazyFmacHeadOff);
            a.movRI32(X64Asm::R9, 4u);
            a.bind(lLoop);
            a.movRR32(X64Asm::RAX, X64Asm::R8);
            a.andRI32(X64Asm::RAX, 3u);
            if (L.lazyEntryStride == 32)
            {
                a.shlRI32(X64Asm::RAX, 5u);
            }
            else if (L.lazyEntryStride == 24)
            {
                a.movRR32(X64Asm::RCX, X64Asm::RAX);
                a.shlRI32(X64Asm::RAX, 4u);
                a.shlRI32(X64Asm::RCX, 3u);
                a.addRR32(X64Asm::RAX, X64Asm::RCX);
            }
            else
            {
                a.imulRI32(X64Asm::RAX, X64Asm::RAX, L.lazyEntryStride);
            }
            a.leaRM64Idx(X64Asm::RDX, X64Asm::R14, X64Asm::RAX, L.lazyFmacRingOff);
            a.cmpMI8(X64Asm::RDX, L.lazyValidOff, 0u);
            a.je(lNextSlot);
            a.movRM64(X64Asm::RAX, X64Asm::RDX, L.lazyReadyCycleOff);
            a.cmpRR64(X64Asm::RAX, X64Asm::R12);
            a.ja(lNextSlot);
            a.movRM32(X64Asm::RAX, X64Asm::RDX, L.lazyMacOff);
            a.movMR32(X64Asm::RBX, L.stateMacOff, X64Asm::RAX);
            a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateStatusOff);
            a.andRI32(X64Asm::RAX, 0xFF0u);
            a.movRM32(X64Asm::RCX, X64Asm::RDX, L.lazyStatusOff);
            a.andRI32(X64Asm::RCX, 0xFu);
            a.orRR32(X64Asm::RAX, X64Asm::RCX);
            a.movzxR32M8(X64Asm::RCX, X64Asm::RDX, L.lazyStickyOff);
            a.andRI32(X64Asm::RCX, 0xFu);
            a.shlRI32(X64Asm::RCX, 6u);
            a.orRR32(X64Asm::RAX, X64Asm::RCX);
            a.movMR32(X64Asm::RBX, L.stateStatusOff, X64Asm::RAX);
            a.movMI8(X64Asm::RDX, L.lazyValidOff, 0u);
            a.bind(lNextSlot);
            a.addRI32(X64Asm::R8, 1);
            a.addRI32(X64Asm::R9, -1);
            a.jne(lLoop);
            a.bind(lSkipLazy);
        };

        // Branch instructions
        if (p.isBranch)
        {
            const int16_t imm11 = IMM11(instr);
            const uint32_t staticTarget = static_cast<uint32_t>(static_cast<int32_t>(pairPc) + 8 + static_cast<int32_t>(imm11) * 8) & microMask;
            const uint32_t retAddr = (pairPc + 16u) / 8u;
            switch (opHi)
            {
            case 0x20u: // B
                a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTaken)), 1u);
                a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTarget)), staticTarget);
                return;
            case 0x21u: // BAL
                if (viT != 0u)
                    a.movMI32(X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viT) * 4, retAddr);
                a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTaken)), 1u);
                a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTarget)), staticTarget);
                return;
            case 0x24u: // JR
                emitReadBranchVi(a, viS, X64Asm::RAX, L, checkBackupForBranch);
                a.andRI32(X64Asm::RAX, 0xFFFFu);
                a.shlRI32(X64Asm::RAX, 3u);
                a.andRI32(X64Asm::RAX, microMask);
                a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTaken)), 1u);
                a.movMR32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTarget)), X64Asm::RAX);
                return;
            case 0x25u: // JALR
                emitReadBranchVi(a, viS, X64Asm::RAX, L, checkBackupForBranch);
                a.andRI32(X64Asm::RAX, 0xFFFFu);
                a.shlRI32(X64Asm::RAX, 3u);
                a.andRI32(X64Asm::RAX, microMask);
                if (viT != 0u)
                    a.movMI32(X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viT) * 4, retAddr);
                a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTaken)), 1u);
                a.movMR32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTarget)), X64Asm::RAX);
                return;
            case 0x28u: // IBEQ
            case 0x29u: // IBNE
            {
                X64Asm::Label lTaken, lDone;
                emitReadBranchVi(a, viS, X64Asm::RAX, L, checkBackupForBranch);
                emitReadBranchVi(a, viT, X64Asm::RCX, L, checkBackupForBranch);
                a.cmpRR32(X64Asm::RAX, X64Asm::RCX);
                if (opHi == 0x28u)
                    a.je(lTaken);
                else
                    a.jne(lTaken);
                a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTaken)), 0u);
                a.jmp32(lDone);
                a.bind(lTaken);
                a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTaken)), 1u);
                a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTarget)), staticTarget);
                a.bind(lDone);
                return;
            }
            case 0x2Cu: // IBLTZ
            case 0x2Du: // IBGTZ
            case 0x2Eu: // IBLEZ
            case 0x2Fu: // IBGEZ
            {
                X64Asm::Label lTaken, lDone;
                emitReadBranchVi(a, viS, X64Asm::RAX, L, checkBackupForBranch);
                a.cmpRI32(X64Asm::RAX, 0);
                if (opHi == 0x2Cu)
                    a.jl(lTaken);
                else if (opHi == 0x2Du)
                    a.jg(lTaken);
                else if (opHi == 0x2Eu)
                    a.jle(lTaken);
                else
                    a.jge(lTaken);
                a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTaken)), 0u);
                a.jmp32(lDone);
                a.bind(lTaken);
                a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTaken)), 1u);
                a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTarget)), staticTarget);
                a.bind(lDone);
                return;
            }
            default:
                break;
            }
        }

        auto emitSyncXgkickBeforeStoreAtRax = [&]()
        {
            X64Asm::Label lNoXgkSync;
            a.cmpMI8(X64Asm::R14, L.xgkickActiveOff, 0u);
            a.je(lNoXgkSync);
            a.movRR32(X64Asm::RDX, X64Asm::RAX);
            a.movRM32(X64Asm::RCX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, xgkickRangeStart)));
            a.subRR32(X64Asm::RDX, X64Asm::RCX);
            a.cmpRM32(X64Asm::RDX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, xgkickRangeLen)));
            a.jae(lNoXgkSync);
            a.cmpRM64(X64Asm::R12, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, xgkickSyncedCycle)));
            a.jbe(lNoXgkSync);
            a.movMR32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, savedStoreAddr)), X64Asm::RAX);
            a.movMR64(X64Asm::R14, L.cycleOff, X64Asm::R12);
            a.movMR64(X64Asm::RBX, L.stateCyclesOff, X64Asm::R12);
            a.movRR64(X64Asm::RCX, X64Asm::R14);
            a.movRR64(X64Asm::RDX, X64Asm::R12);
            a.movRM64(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, trampSyncXgkick)));
            a.callR64(X64Asm::RAX);
            a.movRM32(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, savedStoreAddr)));
            a.bind(lNoXgkSync);
        };

        auto emitStoreViScalar = [&](int32_t imm, bool unsignedBase)
        {
            if (dest == 0u)
                return;
            X64Asm::Label lSlow, lDone;
            a.cmpMI8(X64Asm::R14, L.storeActiveMaskOff, 0u);
            a.jne(lSlow);
            if (viS == 0u)
            {
                if (unsignedBase && imm == 0)
                    a.xorRR32(X64Asm::RAX, X64Asm::RAX);
                else
                    a.movRI32(X64Asm::RAX, static_cast<uint32_t>(imm));
            }
            else
            {
                if (unsignedBase)
                    a.movzxR32M16(X64Asm::RAX, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viS) * 4);
                else
                    a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viS) * 4);
                if (imm != 0)
                    a.addRI32(X64Asm::RAX, imm);
            }
            if (!unsignedBase || viS != 0u || imm != 0)
            {
                a.shlRI32(X64Asm::RAX, 4u);
                a.movRM32(X64Asm::RCX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, dataMask)));
                a.andRR32(X64Asm::RAX, X64Asm::RCX);
            }
            emitSyncXgkickBeforeStoreAtRax();
            a.leaRM64Idx(X64Asm::RAX, X64Asm::R15, X64Asm::RAX, 0);
            if (viT == 0u)
                a.xorRR32(X64Asm::RCX, X64Asm::RCX);
            else
                a.movzxR32M16(X64Asm::RCX, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viT) * 4);
            for (int c = 0; c < 4; ++c)
            {
                if ((dest & (8u >> c)) != 0u)
                    a.movMR32(X64Asm::RAX, c * 4, X64Asm::RCX);
            }
            a.jmp32(lDone);
            a.bind(lSlow);
            emitSlowLower();
            a.bind(lDone);
        };

        // Non-branch lower ops
        switch (opHi)
        {
        case 0x00u: // LQ
        {
            const int32_t imm = static_cast<int32_t>(IMM11(instr));
            if (viS == 0u)
                a.movRI32(X64Asm::RAX, static_cast<uint32_t>(imm * 16));
            else
            {
                a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viS) * 4);
                if (imm != 0)
                    a.addRI32(X64Asm::RAX, imm);
                a.shlRI32(X64Asm::RAX, 4u);
            }
            a.andRR32(X64Asm::RAX, X64Asm::RAX); // zero-op, mask below:
            a.movRM32(X64Asm::RCX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, dataMask)));
            a.andRR32(X64Asm::RAX, X64Asm::RCX);
            a.movupsXMIdx(X64Asm::XMM0, X64Asm::R15, X64Asm::RAX, 0);
            emitStoreApplyDest(a, X64Asm::XMM0, lowerDstBase, lowerDstOff, dest, X64Asm::XMM5);
            return;
        }
        case 0x01u: // SQ
        {
            X64Asm::Label lSlow, lDone;
            a.cmpMI8(X64Asm::R14, L.storeActiveMaskOff, 0u);
            a.jne(lSlow);
            const int32_t imm = static_cast<int32_t>(IMM11(instr));
            if (viT == 0u)
                a.movRI32(X64Asm::RAX, static_cast<uint32_t>(imm * 16));
            else
            {
                a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viT) * 4);
                if (imm != 0)
                    a.addRI32(X64Asm::RAX, imm);
                a.shlRI32(X64Asm::RAX, 4u);
            }
            a.movRM32(X64Asm::RCX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, dataMask)));
            a.andRR32(X64Asm::RAX, X64Asm::RCX);
            if (dest != 0u)
                emitSyncXgkickBeforeStoreAtRax();
            a.movupsXM(X64Asm::XMM0, X64Asm::RBX, L.stateVfOff + static_cast<int32_t>(vfS) * 16);
            if (dest == 0xFu)
            {
                a.movupsMXIdx(X64Asm::R15, X64Asm::RAX, X64Asm::XMM0, 0);
            }
            else if (dest != 0u)
            {
                a.movupsXMIdx(X64Asm::XMM5, X64Asm::R15, X64Asm::RAX, 0);
                a.blendpsXX(X64Asm::XMM5, X64Asm::XMM0, sseMaskFromVuDest(dest));
                a.movupsMXIdx(X64Asm::R15, X64Asm::RAX, X64Asm::XMM5, 0);
            }
            a.jmp32(lDone);
            a.bind(lSlow);
            emitSlowLower();
            a.bind(lDone);
            return;
        }
        case 0x04u: // ILW
        {
            if (dest == 0u)
            {
                emitSlowLower();
                return;
            }
            if (viT == 0u)
                return;
            const int32_t imm = IMM11(instr);
            const uint32_t comp = (dest & 8u) ? 0u : (dest & 4u) ? 1u : (dest & 2u) ? 2u : 3u;
            if (viS == 0u)
            {
                a.movRI32(X64Asm::RAX, static_cast<uint32_t>(imm));
            }
            else
            {
                a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viS) * 4);
                if (imm != 0)
                    a.addRI32(X64Asm::RAX, imm);
            }
            a.shlRI32(X64Asm::RAX, 4u);
            a.movRM32(X64Asm::RCX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, dataMask)));
            a.andRR32(X64Asm::RAX, X64Asm::RCX);
            a.leaRM64Idx(X64Asm::RAX, X64Asm::R15, X64Asm::RAX, 0);
            a.movsxR32M16(X64Asm::RAX, X64Asm::RAX, static_cast<int32_t>(comp) * 4);
            a.movMR32(X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viT) * 4, X64Asm::RAX);
            return;
        }
        case 0x05u: // ISW
        {
            emitStoreViScalar(IMM11(instr), false);
            return;
        }
        case 0x12u: // FCAND
        {
            emitSyncLazyClipInline(a, L);
            const uint32_t imm24 = instr & 0xFFFFFFu;
            a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateClipOff);
            a.testRI32(X64Asm::RAX, imm24);
            a.setneR8(X64Asm::RAX);
            a.movzxR32R8(X64Asm::RAX, X64Asm::RAX);
            a.movMR32(X64Asm::RBX, L.stateViOff + 4, X64Asm::RAX);
            return;
        }
        case 0x13u: // FCOR
        {
            emitSyncLazyClipInline(a, L);
            const uint32_t imm24 = instr & 0xFFFFFFu;
            a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateClipOff);
            a.andRI32(X64Asm::RAX, 0x00FFFFFFu);
            a.movRI32(X64Asm::RCX, imm24);
            a.orRR32(X64Asm::RAX, X64Asm::RCX);
            a.cmpRI32(X64Asm::RAX, 0x00FFFFFF);
            a.seteR8(X64Asm::RAX);
            a.movzxR32R8(X64Asm::RAX, X64Asm::RAX);
            a.movMR32(X64Asm::RBX, L.stateViOff + 4, X64Asm::RAX);
            return;
        }
        case 0x14u: // FSEQ
        case 0x16u: // FSAND
        case 0x17u: // FSOR
        {
            emitSyncLazyFmacInline();
            if (viT != 0u)
            {
                const uint32_t imm12 = (((instr >> 21) & 0x1u) << 11) | (instr & 0x7FFu);
                a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateStatusOff);
                a.andRI32(X64Asm::RAX, 0xFFFu);
                if (opHi == 0x14u)
                {
                    a.cmpRI32(X64Asm::RAX, static_cast<int32_t>(imm12));
                    a.seteR8(X64Asm::RAX);
                    a.movzxR32R8(X64Asm::RAX, X64Asm::RAX);
                }
                else if (opHi == 0x16u)
                {
                    a.andRI32(X64Asm::RAX, imm12);
                }
                else
                {
                    a.movRI32(X64Asm::RCX, imm12);
                    a.orRR32(X64Asm::RAX, X64Asm::RCX);
                }
                a.movMR32(X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viT) * 4, X64Asm::RAX);
            }
            return;
        }
        case 0x18u: // FMEQ
        case 0x1Au: // FMAND
        case 0x1Bu: // FMOR
        {
            emitSyncLazyFmacInline();
            if (viT != 0u)
            {
                a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateMacOff);
                if (viS == 0u)
                    a.xorRR32(X64Asm::RCX, X64Asm::RCX);
                else
                    a.movzxR32M16(X64Asm::RCX, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viS) * 4);
                if (opHi == 0x18u)
                {
                    a.andRI32(X64Asm::RAX, 0xFFFFu);
                    a.cmpRR32(X64Asm::RAX, X64Asm::RCX);
                    a.seteR8(X64Asm::RAX);
                    a.movzxR32R8(X64Asm::RAX, X64Asm::RAX);
                }
                else if (opHi == 0x1Au)
                {
                    a.andRR32(X64Asm::RAX, X64Asm::RCX);
                }
                else
                {
                    a.orRR32(X64Asm::RAX, X64Asm::RCX);
                }
                a.movMR32(X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viT) * 4, X64Asm::RAX);
            }
            return;
        }
        case 0x1Cu: // FCGET
        {
            if (viT != 0u)
            {
                emitSyncLazyClipInline(a, L);
                a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateClipOff);
                a.andRI32(X64Asm::RAX, 0x0FFFu);
                a.movMR32(X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viT) * 4, X64Asm::RAX);
            }
            return;
        }
        case 0x08u: // IADDIU
        case 0x09u: // ISUBIU
        {
            if (viT == 0u)
                return;
            const int32_t imm = static_cast<int32_t>((instr & 0x7FFu) | ((instr >> 10) & 0x7800u));
            const int32_t signedDelta = (opHi == 0x08u) ? imm : -imm;
            if (viS == 0u)
                a.movRI32(X64Asm::RAX, static_cast<uint32_t>(signedDelta));
            else
            {
                a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viS) * 4);
                if (signedDelta != 0)
                    a.addRI32(X64Asm::RAX, signedDelta);
            }
            emitSignExtendWriteVi(viT, X64Asm::RAX);
            return;
        }
        case 0x40u:
        {
            const uint8_t funct = static_cast<uint8_t>(instr & 0x3Fu);
            switch (funct)
            {
            case 0x30u: // IADD
            case 0x31u: // ISUB
            case 0x34u: // IAND
            case 0x35u: // IOR
            {
                if (viD == 0u)
                    return;
                if (viS == 0u)
                    a.xorRR32(X64Asm::RAX, X64Asm::RAX);
                else
                    a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viS) * 4);
                if (viT == 0u)
                    a.xorRR32(X64Asm::RCX, X64Asm::RCX);
                else
                    a.movRM32(X64Asm::RCX, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viT) * 4);

                if (funct == 0x30u)
                {
                    a.addRR32(X64Asm::RAX, X64Asm::RCX);
                    emitSignExtendWriteVi(viD, X64Asm::RAX);
                }
                else if (funct == 0x31u)
                {
                    a.subRR32(X64Asm::RAX, X64Asm::RCX);
                    emitSignExtendWriteVi(viD, X64Asm::RAX);
                }
                else if (funct == 0x34u)
                {
                    a.andRR32(X64Asm::RAX, X64Asm::RCX);
                    a.movMR32(X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viD) * 4, X64Asm::RAX);
                }
                else
                {
                    a.orRR32(X64Asm::RAX, X64Asm::RCX);
                    a.movMR32(X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viD) * 4, X64Asm::RAX);
                }
                return;
            }
            case 0x32u: // IADDI
            {
                if (viT == 0u)
                    return;
                const int32_t imm5 = static_cast<int32_t>(static_cast<int16_t>(static_cast<int32_t>((instr >> 6) & 0x1Fu) << 27 >> 27));
                if (viS == 0u)
                    a.movRI32(X64Asm::RAX, static_cast<uint32_t>(imm5));
                else
                {
                    a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viS) * 4);
                    if (imm5 != 0)
                        a.addRI32(X64Asm::RAX, imm5);
                }
                emitSignExtendWriteVi(viT, X64Asm::RAX);
                return;
            }
            case 0x3Cu:
            case 0x3Du:
            case 0x3Eu:
            case 0x3Fu:
            {
                const uint8_t funct2 = static_cast<uint8_t>((instr & 3u) | ((instr >> 4) & 0x7Cu));
                switch (funct2)
                {
                case 0x30u: // MOVE
                    a.movupsXM(X64Asm::XMM0, X64Asm::RBX, L.stateVfOff + static_cast<int32_t>(vfS) * 16);
                    emitStoreApplyDest(a, X64Asm::XMM0, lowerDstBase, lowerDstOff, dest, X64Asm::XMM5);
                    return;
                case 0x31u: // MR32
                    a.pshufdXM(X64Asm::XMM0, X64Asm::RBX, L.stateVfOff + static_cast<int32_t>(vfS) * 16, 0x39u);
                    emitStoreApplyDest(a, X64Asm::XMM0, lowerDstBase, lowerDstOff, dest, X64Asm::XMM5);
                    return;
                case 0x34u: // LQI
                    if (viS == 0u)
                        a.xorRR32(X64Asm::RAX, X64Asm::RAX);
                    else
                    {
                        a.movzxR32M16(X64Asm::RAX, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viS) * 4);
                        a.shlRI32(X64Asm::RAX, 4u);
                        a.movRM32(X64Asm::RCX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, dataMask)));
                        a.andRR32(X64Asm::RAX, X64Asm::RCX);
                    }
                    a.movupsXMIdx(X64Asm::XMM0, X64Asm::R15, X64Asm::RAX, 0);
                    emitStoreApplyDest(a, X64Asm::XMM0, lowerDstBase, lowerDstOff, dest, X64Asm::XMM5);
                    if (viS != 0u)
                    {
                        a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viS) * 4);
                        a.addRI32(X64Asm::RAX, 1);
                        emitSignExtendWriteVi(viS, X64Asm::RAX);
                    }
                    return;
                case 0x35u: // SQI
                {
                    X64Asm::Label lSlow, lDone;
                    a.cmpMI8(X64Asm::R14, L.storeActiveMaskOff, 0u);
                    a.jne(lSlow);
                    if (viT == 0u)
                        a.xorRR32(X64Asm::RAX, X64Asm::RAX);
                    else
                    {
                        a.movzxR32M16(X64Asm::RAX, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viT) * 4);
                        a.shlRI32(X64Asm::RAX, 4u);
                        a.movRM32(X64Asm::RCX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, dataMask)));
                        a.andRR32(X64Asm::RAX, X64Asm::RCX);
                    }
                    if (dest != 0u)
                        emitSyncXgkickBeforeStoreAtRax();
                    a.movupsXM(X64Asm::XMM0, X64Asm::RBX, L.stateVfOff + static_cast<int32_t>(vfS) * 16);
                    if (dest == 0xFu)
                    {
                        a.movupsMXIdx(X64Asm::R15, X64Asm::RAX, X64Asm::XMM0, 0);
                    }
                    else if (dest != 0u)
                    {
                        a.movupsXMIdx(X64Asm::XMM5, X64Asm::R15, X64Asm::RAX, 0);
                        a.blendpsXX(X64Asm::XMM5, X64Asm::XMM0, sseMaskFromVuDest(dest));
                        a.movupsMXIdx(X64Asm::R15, X64Asm::RAX, X64Asm::XMM5, 0);
                    }
                    if (viT != 0u)
                    {
                        a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viT) * 4);
                        a.addRI32(X64Asm::RAX, 1);
                        emitSignExtendWriteVi(viT, X64Asm::RAX);
                    }
                    a.jmp32(lDone);
                    a.bind(lSlow);
                    emitSlowLower();
                    a.bind(lDone);
                    return;
                }
                case 0x36u: // LQD
                    if (viS == 0u)
                        a.xorRR32(X64Asm::RAX, X64Asm::RAX);
                    else
                    {
                        a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viS) * 4);
                        a.addRI32(X64Asm::RAX, -1);
                        emitSignExtendWriteVi(viS, X64Asm::RAX);
                        a.andRI32(X64Asm::RAX, 0xFFFFu);
                        a.shlRI32(X64Asm::RAX, 4u);
                        a.movRM32(X64Asm::RCX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, dataMask)));
                        a.andRR32(X64Asm::RAX, X64Asm::RCX);
                    }
                    a.movupsXMIdx(X64Asm::XMM0, X64Asm::R15, X64Asm::RAX, 0);
                    emitStoreApplyDest(a, X64Asm::XMM0, lowerDstBase, lowerDstOff, dest, X64Asm::XMM5);
                    return;
                case 0x37u: // SQD
                {
                    X64Asm::Label lSlow, lDone;
                    a.cmpMI8(X64Asm::R14, L.storeActiveMaskOff, 0u);
                    a.jne(lSlow);
                    if (viT == 0u)
                        a.xorRR32(X64Asm::RAX, X64Asm::RAX);
                    else
                    {
                        a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viT) * 4);
                        a.addRI32(X64Asm::RAX, -1);
                        emitSignExtendWriteVi(viT, X64Asm::RAX);
                        a.andRI32(X64Asm::RAX, 0xFFFFu);
                        a.shlRI32(X64Asm::RAX, 4u);
                        a.movRM32(X64Asm::RCX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, dataMask)));
                        a.andRR32(X64Asm::RAX, X64Asm::RCX);
                    }
                    if (dest != 0u)
                        emitSyncXgkickBeforeStoreAtRax();
                    a.movupsXM(X64Asm::XMM0, X64Asm::RBX, L.stateVfOff + static_cast<int32_t>(vfS) * 16);
                    if (dest == 0xFu)
                    {
                        a.movupsMXIdx(X64Asm::R15, X64Asm::RAX, X64Asm::XMM0, 0);
                    }
                    else if (dest != 0u)
                    {
                        a.movupsXMIdx(X64Asm::XMM5, X64Asm::R15, X64Asm::RAX, 0);
                        a.blendpsXX(X64Asm::XMM5, X64Asm::XMM0, sseMaskFromVuDest(dest));
                        a.movupsMXIdx(X64Asm::R15, X64Asm::RAX, X64Asm::XMM5, 0);
                    }
                    a.jmp32(lDone);
                    a.bind(lSlow);
                    emitSlowLower();
                    a.bind(lDone);
                    return;
                }
                case 0x3Cu: // MTIR
                {
                    if (viT == 0u)
                        return;
                    const uint32_t comp = (instr >> 21) & 3u;
                    a.movsxR32M16(X64Asm::RAX, X64Asm::RBX,
                                  L.stateVfOff + static_cast<int32_t>(vfS) * 16 + static_cast<int32_t>(comp) * 4);
                    a.movMR32(X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viT) * 4, X64Asm::RAX);
                    return;
                }
                case 0x3Du: // MFIR
                    if (dest == 0u)
                        return;
                    if (viS == 0u)
                        a.xorRR32(X64Asm::RAX, X64Asm::RAX);
                    else
                        a.movsxR32M16(X64Asm::RAX, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viS) * 4);
                    a.movdXR32(X64Asm::XMM0, X64Asm::RAX);
                    a.pshufdXX(X64Asm::XMM0, X64Asm::XMM0, 0x00u);
                    emitStoreApplyDest(a, X64Asm::XMM0, lowerDstBase, lowerDstOff, dest, X64Asm::XMM5);
                    return;
                case 0x68u: // XTOP
                    if (viT == 0u)
                        return;
                    a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateTopOff);
                    a.andRI32(X64Asm::RAX, 0x3FFu);
                    a.movMR32(X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viT) * 4, X64Asm::RAX);
                    return;
                case 0x69u: // XITOP
                    if (viT == 0u)
                        return;
                    a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateItopOff);
                    a.andRI32(X64Asm::RAX, 0x3FFu);
                    a.movMR32(X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viT) * 4, X64Asm::RAX);
                    return;
                case 0x38u: // DIV
                case 0x3Au: // RSQRT
                {
                    const bool isRsqrt = (funct2 == 0x3Au);
                    const uint8_t fsf = static_cast<uint8_t>((instr >> 21) & 3u);
                    const uint8_t ftf = static_cast<uint8_t>((instr >> 23) & 3u);
                    X64Asm::Label lSlow, lDone, lNoCommit, lNoMax;
                    emitLoadNormVfBroadcast(a, X64Asm::XMM0, vfS, fsf, L.stateVfOff,
                                            X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5, normState, false);
                    emitLoadNormVfBroadcast(a, X64Asm::XMM1, vfT, ftf, L.stateVfOff,
                                            X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5, normState, false);
                    a.movdRX32(X64Asm::RAX, X64Asm::XMM1);
                    if (isRsqrt)
                    {
                        a.testRR32(X64Asm::RAX, X64Asm::RAX);
                        a.jle(lSlow);
                        a.sqrtssXX(X64Asm::XMM1, X64Asm::XMM1);
                    }
                    else
                    {
                        a.andRI32(X64Asm::RAX, 0x7FFFFFFFu);
                        a.je(lSlow);
                    }
                    a.divssXX(X64Asm::XMM0, X64Asm::XMM1);
                    emitNormalizeVec(a, X64Asm::XMM0, X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5);
                    a.movssMX(X64Asm::R14, L.fdivValueOff, X64Asm::XMM0);
                    a.movMI32(X64Asm::R14, L.fdivStatusDiOff, 0u);
                    a.movMI8(X64Asm::R14, L.fdivValidOff, 1u);
                    a.leaAdd64(X64Asm::RAX, X64Asm::R12, isRsqrt ? 13 : 7);
                    a.movMR64(X64Asm::R14, L.fdivReadyCycleOff, X64Asm::RAX);
                    a.cmpRR64(X64Asm::RAX, X64Asm::RSI);
                    a.jae(lNoCommit);
                    a.movRR64(X64Asm::RSI, X64Asm::RAX);
                    a.movMR64(X64Asm::R14, L.nextCommitCycleOff, X64Asm::RSI);
                    a.bind(lNoCommit);
                    a.cmpRM64(X64Asm::RAX, X64Asm::R14, L.maxReadyBusyCycleOff);
                    a.jbe(lNoMax);
                    a.movMR64(X64Asm::R14, L.maxReadyBusyCycleOff, X64Asm::RAX);
                    a.bind(lNoMax);
                    a.jmp32(lDone);
                    a.bind(lSlow);
                    emitSlowLower();
                    a.bind(lDone);
                    return;
                }
                case 0x3Bu: // WAITQ
                    return;
                case 0x3Eu: // ILWR
                {
                    if (dest == 0u)
                    {
                        emitSlowLower();
                        return;
                    }
                    if (viT == 0u)
                        return;
                    const uint32_t comp = (dest & 8u) ? 0u : (dest & 4u) ? 1u : (dest & 2u) ? 2u : 3u;
                    if (viS == 0u)
                    {
                        a.xorRR32(X64Asm::RAX, X64Asm::RAX);
                    }
                    else
                    {
                        a.movzxR32M16(X64Asm::RAX, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viS) * 4);
                        a.shlRI32(X64Asm::RAX, 4u);
                        a.movRM32(X64Asm::RCX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, dataMask)));
                        a.andRR32(X64Asm::RAX, X64Asm::RCX);
                    }
                    a.leaRM64Idx(X64Asm::RAX, X64Asm::R15, X64Asm::RAX, 0);
                    a.movsxR32M16(X64Asm::RAX, X64Asm::RAX, static_cast<int32_t>(comp) * 4);
                    a.movMR32(X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viT) * 4, X64Asm::RAX);
                    return;
                }
                case 0x3Fu: // ISWR
                {
                    emitStoreViScalar(0, true);
                    return;
                }
                case 0x64u: // MFP
                {
                    a.movssXM(X64Asm::XMM0, X64Asm::RBX, L.statePOff);
                    a.pshufdXX(X64Asm::XMM0, X64Asm::XMM0, 0x00u);
                    emitStoreApplyDest(a, X64Asm::XMM0, lowerDstBase, lowerDstOff, dest, X64Asm::XMM5);
                    return;
                }
                case 0x72u: // ELENG
                case 0x73u: // ERLENG
                {
                    const bool isRecip = (funct2 == 0x73u);
                    const int32_t latency = isRecip ? 24 : 18;
                    X64Asm::Label lSlow, lSlot0, lWriteSlot, lNoCommit, lNoMax, lDone;
                    a.movzxR32M8(X64Asm::RCX, X64Asm::R14, L.efuActiveMaskOff);
                    a.andRI32(X64Asm::RCX, 3u);
                    a.cmpRI32(X64Asm::RCX, 3);
                    a.je(lSlow);

                    emitLoadNormVf(a, X64Asm::XMM0, vfS, L.stateVfOff, X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5, normState);
                    a.mulpsXX(X64Asm::XMM0, X64Asm::XMM0);
                    a.pshufdXX(X64Asm::XMM1, X64Asm::XMM0, 0x55u);
                    a.pshufdXX(X64Asm::XMM2, X64Asm::XMM0, 0xAAu);
                    a.addssXX(X64Asm::XMM0, X64Asm::XMM1);
                    a.addssXX(X64Asm::XMM0, X64Asm::XMM2);
                    a.sqrtssXX(X64Asm::XMM0, X64Asm::XMM0);
                    if (isRecip)
                    {
                        X64Asm::Label lZeroLen;
                        a.movdRX32(X64Asm::RAX, X64Asm::XMM0);
                        a.andRI32(X64Asm::RAX, 0x7FFFFFFFu);
                        a.je(lZeroLen);
                        a.movssXM(X64Asm::XMM1, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, oneVec)));
                        a.divssXX(X64Asm::XMM1, X64Asm::XMM0);
                        a.movapsXX(X64Asm::XMM0, X64Asm::XMM1);
                        a.bind(lZeroLen);
                    }
                    emitNormalizeVec(a, X64Asm::XMM0, X64Asm::XMM3, X64Asm::XMM4, X64Asm::XMM5);

                    a.testRI32(X64Asm::RCX, 1u);
                    a.je(lSlot0);

                    // Slot 1 free
                    a.movRI32(X64Asm::RCX, 2u);
                    a.orMR8(X64Asm::R14, L.efuActiveMaskOff, X64Asm::RCX);
                    a.movssMX(X64Asm::R14, L.efu1ValueOff, X64Asm::XMM0);
                    a.movMI8(X64Asm::R14, L.efu1ValidOff, 1u);
                    a.leaAdd64(X64Asm::RAX, X64Asm::R12, latency);
                    a.movMR64(X64Asm::R14, L.efu1ReadyCycleOff, X64Asm::RAX);
                    a.jmp32(lWriteSlot);

                    // Slot 0 free
                    a.bind(lSlot0);
                    a.movRI32(X64Asm::RCX, 1u);
                    a.orMR8(X64Asm::R14, L.efuActiveMaskOff, X64Asm::RCX);
                    a.movssMX(X64Asm::R14, L.efu0ValueOff, X64Asm::XMM0);
                    a.movMI8(X64Asm::R14, L.efu0ValidOff, 1u);
                    a.leaAdd64(X64Asm::RAX, X64Asm::R12, latency);
                    a.movMR64(X64Asm::R14, L.efu0ReadyCycleOff, X64Asm::RAX);

                    a.bind(lWriteSlot);
                    a.leaAdd64(X64Asm::RDX, X64Asm::R12, latency - 1);
                    a.movMR64(X64Asm::R14, L.efuResourceReadyOff, X64Asm::RDX);
                    a.cmpRR64(X64Asm::RAX, X64Asm::RSI);
                    a.jae(lNoCommit);
                    a.movRR64(X64Asm::RSI, X64Asm::RAX);
                    a.movMR64(X64Asm::R14, L.nextCommitCycleOff, X64Asm::RSI);
                    a.bind(lNoCommit);
                    a.cmpRM64(X64Asm::RAX, X64Asm::R14, L.maxReadyBusyCycleOff);
                    a.jbe(lNoMax);
                    a.movMR64(X64Asm::R14, L.maxReadyBusyCycleOff, X64Asm::RAX);
                    a.bind(lNoMax);
                    a.jmp32(lDone);
                    a.bind(lSlow);
                    emitSlowLower();
                    a.bind(lDone);
                    return;
                }
                case 0x6Cu: // XGKICK
                {
                    a.movMR64(X64Asm::R14, L.cycleOff, X64Asm::R12);
                    a.movRR64(X64Asm::RCX, X64Asm::R14);
                    if (viS == 0u)
                        a.xorRR32(X64Asm::RDX, X64Asm::RDX);
                    else
                        a.movzxR32M16(X64Asm::RDX, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(viS) * 4);
                    a.movRM64(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, trampStartXgkick)));
                    a.callR64(X64Asm::RAX);
                    return;
                }
                case 0x7Bu: // WAITP
                    return;
                default:
                    break;
                }
                break;
            }
            default:
                break;
            }
            break;
        }
        default:
            break;
        }

        // Everything else (DIV, SQRT, RSQRT, WAITQ, XGKICK, ILW, ISW, ILWR, ISWR, EFU, WAITP, RNG, Flags, MFP)
        emitSlowLower();
    }

    inline void emitMarkPairWrites(X64Asm &a, const RawDecodedInfo &p, const Vu1InterpreterLayout &L)
    {
        const bool hasLowerVf = (p.lowerVfWriteReg != 0u && p.suppressedLowerVf != p.lowerVfWriteReg);
        const bool hasUpperVf = (p.upperVfWriteReg != 0u);
        const uint16_t viMask = static_cast<uint16_t>(p.lowerViWrite & 0xFFFEu);
        const uint8_t writtenVi = viMask != 0u ? static_cast<uint8_t>(std::countr_zero(viMask)) : 0u;
        const bool hasAcc = (p.upperAccWrite != 0u);
        if (!hasLowerVf && !hasUpperVf && writtenVi == 0u && !hasAcc)
            return;

        uint32_t maxLat = 0u;
        if (hasLowerVf)
            maxLat = std::max<uint32_t>(maxLat, p.lowerVfLatency);
        if (hasUpperVf)
            maxLat = std::max<uint32_t>(maxLat, p.upperVfLatency);
        if (writtenVi != 0u)
            maxLat = std::max<uint32_t>(maxLat, p.lowerViLatency);
        if (hasAcc)
            maxLat = std::max<uint32_t>(maxLat, 1u);

        uint32_t rcxLat = UINT32_MAX;
        auto writeVfReady = [&](uint8_t reg, uint8_t lanes, uint32_t lat)
        {
            a.leaAdd64(X64Asm::RCX, X64Asm::R12, static_cast<int32_t>(lat));
            rcxLat = lat;
            if (lanes == 0xFu)
            {
                a.movqXR64(X64Asm::XMM0, X64Asm::RCX);
                a.punpcklqdqXX(X64Asm::XMM0, X64Asm::XMM0);
                a.movdquMX(X64Asm::R14, L.vfReadyOff + static_cast<int32_t>(reg) * 32, X64Asm::XMM0);
                a.movdquMX(X64Asm::R14, L.vfReadyOff + static_cast<int32_t>(reg) * 32 + 16, X64Asm::XMM0);
                if (lat == 4u)
                {
                    a.movMR64(X64Asm::R14, L.vfAnyReadyOff + static_cast<int32_t>(reg) * 8, X64Asm::RCX);
                    return;
                }
            }
            else
            {
                for (int c = 0; c < 4; ++c)
                {
                    if ((lanes & (8u >> c)) != 0u)
                        a.movMR64(X64Asm::R14, L.vfReadyOff + static_cast<int32_t>(reg) * 32 + c * 8, X64Asm::RCX);
                }
            }
            X64Asm::Label lSkipAny;
            a.cmpRM64(X64Asm::RCX, X64Asm::R14, L.vfAnyReadyOff + static_cast<int32_t>(reg) * 8);
            a.jbe(lSkipAny);
            a.movMR64(X64Asm::R14, L.vfAnyReadyOff + static_cast<int32_t>(reg) * 8, X64Asm::RCX);
            a.bind(lSkipAny);
        };

        if (hasLowerVf)
            writeVfReady(p.lowerVfWriteReg, p.lowerVfWriteLanes, p.lowerVfLatency);
        if (hasUpperVf)
            writeVfReady(p.upperVfWriteReg, p.upperVfWriteLanes, p.upperVfLatency);

        if (writtenVi != 0u)
        {
            a.leaAdd64(X64Asm::RCX, X64Asm::R12, static_cast<int32_t>(p.lowerViLatency));
            rcxLat = p.lowerViLatency;
            a.movMR64(X64Asm::R14, L.viReadyOff + static_cast<int32_t>(writtenVi) * 8, X64Asm::RCX);
        }

        if (hasAcc)
        {
            a.leaAdd64(X64Asm::RCX, X64Asm::R12, 1);
            rcxLat = 1u;
            for (int c = 0; c < 4; ++c)
            {
                if ((p.upperAccWrite & (8u >> c)) != 0u)
                    a.movMR64(X64Asm::R14, L.accReadyOff + c * 8, X64Asm::RCX);
            }
            X64Asm::Label lSkipAccAny;
            a.cmpRM64(X64Asm::RCX, X64Asm::R14, L.accAnyReadyOff);
            a.jbe(lSkipAccAny);
            a.movMR64(X64Asm::R14, L.accAnyReadyOff, X64Asm::RCX);
            a.bind(lSkipAccAny);
        }

        if (maxLat != 0u)
        {
            X64Asm::Label lSkipMaxBusy;
            const uint8_t regBusy = (rcxLat == maxLat) ? X64Asm::RCX : X64Asm::RDX;
            if (regBusy == X64Asm::RDX)
                a.leaAdd64(X64Asm::RDX, X64Asm::R12, static_cast<int32_t>(maxLat));
            a.cmpRM64(regBusy, X64Asm::R14, L.maxReadyBusyCycleOff);
            a.jbe(lSkipMaxBusy);
            a.movMR64(X64Asm::R14, L.maxReadyBusyCycleOff, regBusy);
            a.bind(lSkipMaxBusy);
        }
    }

    inline void emitAdvanceOneCycle(X64Asm &a, const Vu1InterpreterLayout &L, int32_t postPc, void *sharedPostAdvance)
    {
        (void)L;
        (void)postPc;
        X64Asm::Label lAfter;
        a.incR64(X64Asm::R12);
        a.cmpRR64(X64Asm::R12, X64Asm::RSI);
        a.jb(lAfter);
        if (sharedPostAdvance)
        {
            a.callAbs32(sharedPostAdvance);
        }
        else
        {
            a.movRM64(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, jitPostAdvance)));
            a.callR64(X64Asm::RAX);
        }
        a.bind(lAfter);
    }

    inline void emitExecutePairBody(X64Asm &a, const RawDecodedInfo &p,
                                    uint32_t pairPc, const Vu1JitContext *ctx,
                                    const Vu1InterpreterLayout &L,
                                    bool prevHadViBackup, bool inBranchDelay,
                                    void *epilogueExit, Vu1JitNormState &normState,
                                    uint8_t flagMode,
                                    const StaticReadyFilter *readyFilter = nullptr,
                                    bool checkTopCommit = true,
                                    JitColdStubs *cold = nullptr)
    {
        if (cold)
        {
            cold->budgetExits.push_back({X64Asm::Label{}, pairPc, inBranchDelay, 0u});
            a.cmpRR64(X64Asm::R12, X64Asm::R13);
            a.jae(cold->budgetExits.back().lbl);
        }
        else
        {
            X64Asm::Label lBudgetOk;
            a.cmpRR64(X64Asm::R12, X64Asm::R13);
            a.jb(lBudgetOk);
            if (inBranchDelay)
            {
                X64Asm::Label lNoPend;
                a.cmpMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTaken)), 0u);
                a.je(lNoPend);
                a.movMI8(X64Asm::RBX, L.stateBranchPendingOff, 1u);
                a.movMI32(X64Asm::RBX, L.stateBranchDelayOff, 0u);
                a.movRM32(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTarget)));
                a.movMR32(X64Asm::RBX, L.stateBranchTargetOff, X64Asm::RAX);
                a.bind(lNoPend);
            }
            a.movMI32(X64Asm::RBX, L.statePcOff, pairPc);
            a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, stopReason)), 0u);
            a.movRI64(X64Asm::RAX, reinterpret_cast<uint64_t>(epilogueExit));
            a.jmpR64(X64Asm::RAX);
            a.bind(lBudgetOk);
        }

        if (checkTopCommit)
        {
            if (cold)
            {
                cold->topCommits.emplace_back();
                auto &tc = cold->topCommits.back();
                a.cmpRR64(X64Asm::R12, X64Asm::RSI);
                a.jae(tc.lblCold);
                a.bind(tc.lblResume);
            }
            else
            {
                X64Asm::Label lNoTopCommit;
                a.cmpRR64(X64Asm::R12, X64Asm::RSI);
                a.jb(lNoTopCommit);
                a.movMR64(X64Asm::R14, L.cycleOff, X64Asm::R12);
                a.movRR64(X64Asm::RCX, X64Asm::R14);
                a.movRM32(X64Asm::RDX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, lazyAllowed)));
                a.movRM64(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, trampTopCommit)));
                a.callR64(X64Asm::RAX);
                a.movRM64(X64Asm::RSI, X64Asm::R14, L.nextCommitCycleOff);
                a.bind(lNoTopCommit);
            }
        }

        emitWaitForReady(a, p, L, pairPc, inBranchDelay, epilogueExit, readyFilter, cold);

        // Increment executed pair counter after readiness check passes (identical to C++ line 3173)
        a.incR64(X64Asm::RDI);

        const uint16_t viWriteMask = static_cast<uint16_t>(p.lowerViWrite & 0xFFFEu);
        const uint8_t writtenVi = viWriteMask != 0u ? static_cast<uint8_t>(std::countr_zero(viWriteMask)) : 0u;
        if (writtenVi != 0u)
        {
            a.movRM32(X64Asm::RAX, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(writtenVi) * 4);
            a.movMR32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, savedOldVi)), X64Asm::RAX);
        }

        const bool hasUpperWrite = (p.upperVfWriteReg != 0u);
        const bool hasLowerWrite = (p.lowerVfWriteReg != 0u && p.suppressedLowerVf != p.lowerVfWriteReg);
        const bool hasDistinctLowerWrite = hasLowerWrite && (!hasUpperWrite || p.lowerVfWriteReg != p.upperVfWriteReg);

        uint8_t upperDstBase = X64Asm::RBP;
        int32_t upperDstOff = static_cast<int32_t>(offsetof(Vu1JitContext, discardTmp));
        if (hasUpperWrite)
        {
            if (p.upperVfShadowReg != 0u)
                upperDstOff = static_cast<int32_t>(offsetof(Vu1JitContext, upperShadow));
            else
            {
                upperDstBase = X64Asm::RBX;
                upperDstOff = L.stateVfOff + static_cast<int32_t>(p.upperVfWriteReg) * 16;
            }
        }

        uint8_t lowerDstBase = X64Asm::RBP;
        int32_t lowerDstOff = static_cast<int32_t>(offsetof(Vu1JitContext, discardTmp));
        if (hasDistinctLowerWrite)
        {
            if (p.lowerConflictsWithUpper)
                lowerDstOff = static_cast<int32_t>(offsetof(Vu1JitContext, lowerShadow));
            else
            {
                lowerDstBase = X64Asm::RBX;
                lowerDstOff = L.stateVfOff + static_cast<int32_t>(p.lowerVfWriteReg) * 16;
            }
        }

        uint8_t accDstBase = X64Asm::RBP;
        int32_t accDstOff = static_cast<int32_t>(offsetof(Vu1JitContext, discardTmp));
        if (p.upperAccWrite != 0u)
        {
            accDstBase = X64Asm::RBX;
            accDstOff = L.stateAccOff;
        }

        emitUpper(a, p, upperDstBase, upperDstOff, accDstBase, accDstOff, flagMode, L, epilogueExit, normState);
        emitLowerOrBranch(a, p, pairPc, ctx->microMask, lowerDstBase, lowerDstOff, L, prevHadViBackup, epilogueExit, normState);

        if (hasUpperWrite && p.upperVfShadowReg != 0u)
        {
            a.movupsXM(X64Asm::XMM0, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, upperShadow)));
            emitStoreApplyDest(a, X64Asm::XMM0, X64Asm::RBX,
                               L.stateVfOff + static_cast<int32_t>(p.upperVfWriteReg) * 16,
                               p.upperVfWriteLanes, X64Asm::XMM5);
        }
        if (hasDistinctLowerWrite && p.lowerConflictsWithUpper)
        {
            a.movupsXM(X64Asm::XMM0, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, lowerShadow)));
            emitStoreApplyDest(a, X64Asm::XMM0, X64Asm::RBX,
                               L.stateVfOff + static_cast<int32_t>(p.lowerVfWriteReg) * 16,
                               p.lowerVfWriteLanes, X64Asm::XMM5);
        }

        if (prevHadViBackup)
            a.movMI8(X64Asm::R14, L.viBranchBackupValidOff, 0u);

        if (writtenVi != 0u)
        {
            if (p.lowerViLatency > 1u)
            {
                X64Asm::Label lSlowQueueVi, lDoneQueueVi, lNoCommitVi, lOkQueueVi;
                a.movRM32(X64Asm::R8, X64Asm::RBX, L.stateViOff + static_cast<int32_t>(writtenVi) * 4);
                a.movRM32(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, savedOldVi)));
                a.movMR32(X64Asm::RBX, L.stateViOff + static_cast<int32_t>(writtenVi) * 4, X64Asm::RAX);

                a.movzxR32M8(X64Asm::RCX, X64Asm::R14, L.viActiveMaskOff);
                a.xorRI32(X64Asm::RCX, 0xFFu);
                a.je(lSlowQueueVi);

                a.bsfRR32(X64Asm::RAX, X64Asm::RCX);
                a.movzxR32Idx8(X64Asm::RDX, X64Asm::RBP, X64Asm::RAX, static_cast<int32_t>(offsetof(Vu1JitContext, bitMaskLut)));
                a.orMR8(X64Asm::R14, L.viActiveMaskOff, X64Asm::RDX);
                a.imulRI32(X64Asm::RCX, X64Asm::RAX, L.viEntryStride);
                a.leaRM64Idx(X64Asm::RCX, X64Asm::R14, X64Asm::RCX, L.viPipelineOff);
                a.movMI8(X64Asm::RCX, L.viEntryValidOff, 1u);
                a.leaAdd64(X64Asm::RDX, X64Asm::R12, static_cast<int32_t>(p.lowerViLatency));
                a.movMR64(X64Asm::RCX, L.viEntryReadyCycleOff, X64Asm::RDX);

                a.movRM64(X64Asm::R9, X64Asm::R14, L.nextWriteSequenceOff);
                a.incR64(X64Asm::R9);
                a.movMR64(X64Asm::R14, L.nextWriteSequenceOff, X64Asm::R9);
                a.movMR64(X64Asm::RCX, L.viEntrySeqOff, X64Asm::R9);
                a.movMR64(X64Asm::R14, L.viLatestWriteOff + static_cast<int32_t>(writtenVi) * 8, X64Asm::R9);
                a.movMI8(X64Asm::RCX, L.viEntryRegOff, writtenVi);
                a.movMR32(X64Asm::RCX, L.viEntryValueOff, X64Asm::R8);

                a.cmpRR64(X64Asm::RDX, X64Asm::RSI);
                a.jae(lNoCommitVi);
                a.movRR64(X64Asm::RSI, X64Asm::RDX);
                a.movMR64(X64Asm::R14, L.nextCommitCycleOff, X64Asm::RSI);
                a.bind(lNoCommitVi);
                a.jmp32(lDoneQueueVi);

                a.bind(lSlowQueueVi);
                a.movMR64(X64Asm::R14, L.cycleOff, X64Asm::R12);
                a.movRR64(X64Asm::RCX, X64Asm::R14);
                a.movRI32(X64Asm::RDX, writtenVi);
                a.movRI32(X64Asm::R9, p.lowerViLatency);
                a.movRM64(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, trampQueueViWrite)));
                a.callR64(X64Asm::RAX);
                a.movRM64(X64Asm::RSI, X64Asm::R14, L.nextCommitCycleOff);
                a.cmpMI8(X64Asm::R14, L.stopRequestedOff, 0u);
                a.je(lOkQueueVi);
                a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, stopReason)), 2u);
                a.movRI64(X64Asm::RAX, reinterpret_cast<uint64_t>(epilogueExit));
                a.jmpR64(X64Asm::RAX);
                a.bind(lOkQueueVi);
                a.bind(lDoneQueueVi);
            }
            else
            {
                X64Asm::Label lSkipSeq;
                a.cmpMI8(X64Asm::R14, L.viActiveMaskOff, 0u);
                a.je(lSkipSeq);
                a.movRM64(X64Asm::RAX, X64Asm::R14, L.nextWriteSequenceOff);
                a.incR64(X64Asm::RAX);
                a.movMR64(X64Asm::R14, L.nextWriteSequenceOff, X64Asm::RAX);
                a.movMR64(X64Asm::R14, L.viLatestWriteOff + static_cast<int32_t>(writtenVi) * 8, X64Asm::RAX);
                a.bind(lSkipSeq);
            }
        }

        emitMarkPairWrites(a, p, L);

        if (writtenVi != 0u && p.delaysNextBranchRead)
        {
            a.movRM32(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, savedOldVi)));
            a.movMR32(X64Asm::R14, L.viBranchBackupValueOff, X64Asm::RAX);
            a.movMI8(X64Asm::R14, L.viBranchBackupRegOff, writtenVi);
            a.movMI8(X64Asm::R14, L.viBranchBackupValidOff, 1u);
        }
    }

    inline bool isUpperGuaranteedFmacOp(uint32_t instr) noexcept
    {
        const uint8_t dest = DEST(instr);
        if (dest == 0u)
            return false;
        const uint8_t op = static_cast<uint8_t>(instr & 0x3Fu);
        if (op <= 0x2Fu)
        {
            if (op == 0x2Eu)
                return true;
            const bool isAddSub = (op <= 0x07u) || op == 0x20u || op == 0x22u || op == 0x24u || op == 0x26u || op == 0x28u || op == 0x2Cu;
            const bool isMul = (op >= 0x18u && op <= 0x1Cu) || op == 0x1Eu || op == 0x2Au;
            const bool isMaddSub = (op >= 0x08u && op <= 0x0Fu) || op == 0x21u || op == 0x23u || op == 0x25u || op == 0x27u || op == 0x29u || op == 0x2Du;
            return isAddSub || isMul || isMaddSub;
        }
        const uint8_t spec = static_cast<uint8_t>((instr & 3u) | ((instr >> 4) & 0x7Cu));
        if (spec == 0x2Eu)
            return true;
        if (spec == 0x2Fu || spec == 0x30u || spec == 0x1Fu)
            return false;
        const bool isAddSubA = (spec <= 0x07u) || spec == 0x20u || spec == 0x22u || spec == 0x24u || spec == 0x26u || spec == 0x28u || spec == 0x2Cu;
        const bool isMulA = (spec >= 0x18u && spec <= 0x1Cu) || spec == 0x1Eu || spec == 0x2Au;
        const bool isMaddSubA = (spec >= 0x08u && spec <= 0x0Fu) || spec == 0x21u || spec == 0x23u || spec == 0x25u || spec == 0x27u || spec == 0x29u || spec == 0x2Du;
        return isAddSubA || isMulA || isMaddSubA;
    }

    inline uint8_t getLowerFlagReadMask(uint32_t lower, bool iBit, bool lowerIsNop) noexcept
    {
        if (iBit || lowerIsNop)
            return 0u;
        const uint8_t opHi = static_cast<uint8_t>((lower >> 25) & 0x7Fu);
        if (opHi == 0x14u || opHi == 0x15u || opHi == 0x16u || opHi == 0x17u)
            return 1u;
        if (opHi == 0x18u || opHi == 0x1Au || opHi == 0x1Bu)
            return 2u;
        return 0u;
    }

    inline void *compileBlockLocked(Vu1JitManager &mgr, Vu1JitContext *ctx, uint32_t startPc)
    {
        if (!ctx || !ctx->programCache || !ctx->programCache->valid ||
            ctx->programCache->arenaEpoch != mgr.arenaEpoch)
            return nullptr;
        if (startPc + 8u > ctx->codeSize || (startPc & 7u) != 0u)
            return nullptr;
        const uint32_t pairIdx = startPc >> 3u;
        if (pairIdx >= kMaxVu1CodePairs)
            return nullptr;
        if (ctx->programCache->blockTable[pairIdx] != nullptr)
            return ctx->programCache->blockTable[pairIdx];

        struct TracedPair
        {
            RawDecodedInfo info{};
            uint32_t pc = 0u;
            uint32_t nextPc = 0u;
            bool inBranchDelay = false;
            bool prevHadViBackup = true;
            uint8_t flagMode = 0u;
            StaticReadyFilter readyFilter{};
        };

        std::array<TracedPair, kMaxBlockPairs + 2u> trace{};
        uint32_t traceCount = 0u;
        bool hasTailJump = false;
        uint32_t tailJumpPc = 0u;

        // Pass 1: Decode trace pairs
        {
            uint32_t curPc = startPc;
            bool prevHadViBackup = true; // conservative at block entry
            uint32_t emittedPairs = 0u;

            while (emittedPairs < kMaxBlockPairs)
            {
                if (curPc + 8u > ctx->codeSize)
                    break;

                RawDecodedInfo d0{};
                if (!ctx->decodePairFn(ctx->self, ctx->vuCode, curPc, &d0))
                    return nullptr;

                if (d0.upperReserved || d0.lowerReserved)
                {
                    if (emittedPairs == 0u)
                        return nullptr;
                    hasTailJump = true;
                    tailJumpPc = curPc;
                    break;
                }

                const uint32_t nextPc = (curPc + 8u < ctx->codeSize) ? (curPc + 8u) : 0u;
                TracedPair &tp0 = trace[traceCount++];
                tp0.info = d0;
                tp0.pc = curPc;
                tp0.nextPc = nextPc;
                tp0.inBranchDelay = false;
                tp0.prevHadViBackup = prevHadViBackup;

                if (d0.eBit || d0.isBranch)
                {
                    RawDecodedInfo d1{};
                    const bool d1Ok = ctx->decodePairFn(ctx->self, ctx->vuCode, nextPc, &d1) &&
                                      !d1.upperReserved && !d1.lowerReserved && !d1.isBranch &&
                                      (d0.eBit || !d1.eBit);
                    if (d1Ok)
                    {
                        const uint32_t nextPc2 = (nextPc + 8u < ctx->codeSize) ? (nextPc + 8u) : 0u;
                        TracedPair &tp1 = trace[traceCount++];
                        tp1.info = d1;
                        tp1.pc = nextPc;
                        tp1.nextPc = nextPc2;
                        tp1.inBranchDelay = d0.isBranch;
                        tp1.prevHadViBackup = (d0.lowerViWrite & 0xFFFEu) != 0u && d0.delaysNextBranchRead;
                    }
                    break;
                }

                prevHadViBackup = (d0.lowerViWrite & 0xFFFEu) != 0u && d0.delaysNextBranchRead;
                curPc = nextPc;
                ++emittedPairs;

                if (curPc == 0u || emittedPairs >= kMaxBlockPairs)
                {
                    hasTailJump = true;
                    tailJumpPc = curPc;
                    break;
                }
            }
        }

        if (traceCount == 0u)
            return nullptr;

        // Pass 1B: Dead-FMAC flag analysis (when !hasStatusOps) and static RAW readiness analysis
        {
            const uint8_t baseFlagMode =
                (ctx->deferFlags != 0u) ? 1u : ((ctx->hasStatusOps == 0u) ? 2u : 0u);

            int32_t vfWritePair[32][4];
            uint8_t vfWriteLat[32][4]{};
            for (int r = 0; r < 32; ++r)
                for (int c = 0; c < 4; ++c)
                    vfWritePair[r][c] = -1;
            int32_t accWritePair[4] = {-1, -1, -1, -1};
            int32_t viWritePair[16];
            uint8_t viWriteLat[16]{};
            for (int r = 0; r < 16; ++r)
                viWritePair[r] = -1;

            for (uint32_t i = 0u; i < traceCount; ++i)
            {
                const RawDecodedInfo &p = trace[i].info;

                uint8_t fm = baseFlagMode;
                if (ctx->hasStatusOps == 0u &&
                    !p.upperIsNop && !p.eBit &&
                    isUpperGuaranteedFmacOp(p.upper))
                {
                    auto stepKillPair = [&](const RawDecodedInfo &pj, bool &seenOv, uint32_t &afterOv, bool &doneKilled) -> bool
                    {
                        if (pj.upperReserved || pj.lowerReserved)
                            return false;
                        if (getLowerFlagReadMask(pj.lower, pj.iBit, pj.lowerIsNop) != 0u)
                        {
                            if (seenOv && afterOv >= 4u)
                            {
                                doneKilled = true;
                                return true;
                            }
                            return false;
                        }
                        if (pj.eBit)
                            return false;
                        if (seenOv)
                        {
                            ++afterOv;
                            if (afterOv >= 4u)
                            {
                                doneKilled = true;
                                return true;
                            }
                        }
                        else if (!pj.upperIsNop && isUpperGuaranteedFmacOp(pj.upper))
                        {
                            seenOv = true;
                            afterOv = 0u;
                        }
                        return true;
                    };

                    auto checkOutPc = [&](auto &selfFn, uint32_t pc, bool sOv, uint32_t aOv, uint32_t depthLeft) -> bool
                    {
                        while (depthLeft > 0u)
                        {
                            if (pc + 8u > ctx->codeSize || (pc & 7u) != 0u)
                                return false;
                            RawDecodedInfo d0{};
                            if (!ctx->decodePairFn(ctx->self, ctx->vuCode, pc, &d0))
                                return false;
                            --depthLeft;
                            bool doneKilled = false;
                            if (!stepKillPair(d0, sOv, aOv, doneKilled))
                                return false;
                            if (doneKilled)
                                return true;

                            const uint32_t nextPc = (pc + 8u < ctx->codeSize) ? (pc + 8u) : 0u;
                            if (d0.isBranch)
                            {
                                if (depthLeft == 0u || nextPc + 8u > ctx->codeSize)
                                    return false;
                                RawDecodedInfo d1{};
                                if (!ctx->decodePairFn(ctx->self, ctx->vuCode, nextPc, &d1) || d1.isBranch)
                                    return false;
                                --depthLeft;
                                if (!stepKillPair(d1, sOv, aOv, doneKilled))
                                    return false;
                                if (doneKilled)
                                    return true;

                                const uint8_t bOp = static_cast<uint8_t>((d0.lower >> 25) & 0x7Fu);
                                if (bOp == 0x24u || bOp == 0x25u)
                                    return false;
                                const uint32_t tgt = static_cast<uint32_t>(
                                    static_cast<int32_t>(pc) + 8 + static_cast<int32_t>(IMM11(d0.lower)) * 8) & ctx->microMask;
                                if (bOp == 0x20u || bOp == 0x21u)
                                    return selfFn(selfFn, tgt, sOv, aOv, depthLeft);
                                const uint32_t fall = (nextPc + 8u < ctx->codeSize) ? (nextPc + 8u) : 0u;
                                return selfFn(selfFn, tgt, sOv, aOv, depthLeft) &&
                                       selfFn(selfFn, fall, sOv, aOv, depthLeft);
                            }
                            pc = nextPc;
                        }
                        return false;
                    };

                    bool seenOv = false;
                    uint32_t afterOv = 0u;
                    bool killed = false;
                    bool blocked = false;
                    for (uint32_t j = i + 1u; j < traceCount; ++j)
                    {
                        if (!stepKillPair(trace[j].info, seenOv, afterOv, killed))
                        {
                            blocked = true;
                            break;
                        }
                        if (killed)
                            break;
                    }
                    if (!killed && !blocked)
                    {
                        if (hasTailJump)
                        {
                            killed = checkOutPc(checkOutPc, tailJumpPc, seenOv, afterOv, 10u);
                        }
                        else if (traceCount >= 2u &&
                                 trace[traceCount - 2u].info.isBranch &&
                                 trace[traceCount - 1u].inBranchDelay &&
                                 !trace[traceCount - 2u].info.eBit)
                        {
                            const TracedPair &brPair = trace[traceCount - 2u];
                            const TracedPair &delayPair = trace[traceCount - 1u];
                            const uint8_t bOp = static_cast<uint8_t>((brPair.info.lower >> 25) & 0x7Fu);
                            if (bOp != 0x24u && bOp != 0x25u)
                            {
                                const uint32_t tgt = static_cast<uint32_t>(
                                    static_cast<int32_t>(brPair.pc) + 8 + static_cast<int32_t>(IMM11(brPair.info.lower)) * 8) & ctx->microMask;
                                if (bOp == 0x20u || bOp == 0x21u)
                                {
                                    killed = checkOutPc(checkOutPc, tgt, seenOv, afterOv, 10u);
                                }
                                else
                                {
                                    killed = checkOutPc(checkOutPc, tgt, seenOv, afterOv, 10u) &&
                                             checkOutPc(checkOutPc, delayPair.nextPc, seenOv, afterOv, 10u);
                                }
                            }
                        }
                    }
                    if (killed)
                        fm = 3u;
                }
                trace[i].flagMode = fm;

                StaticReadyFilter &rf = trace[i].readyFilter;
                auto needVfLanes = [&](uint8_t reg, uint8_t lanes) -> uint8_t
                {
                    if (reg == 0u || lanes == 0u)
                        return 0u;
                    uint8_t need = 0u;
                    for (int c = 0; c < 4; ++c)
                    {
                        const uint8_t bit = static_cast<uint8_t>(8u >> c);
                        if ((lanes & bit) == 0u)
                            continue;
                        const int32_t wp = vfWritePair[reg & 31u][c];
                        const uint32_t dist = (wp < 0) ? i : (i - static_cast<uint32_t>(wp));
                        const uint32_t lat = (wp < 0) ? 4u : static_cast<uint32_t>(vfWriteLat[reg & 31u][c]);
                        if (dist < lat)
                            need |= bit;
                    }
                    return need;
                };
                for (uint8_t r = 0u; r < p.upperVfReadCount && r < 2u; ++r)
                    rf.upperVfMask[r] = needVfLanes(p.upperVfReadReg[r], p.upperVfReadLanes[r]);
                for (uint8_t r = 0u; r < p.lowerVfReadCount && r < 2u; ++r)
                    rf.lowerVfMask[r] = needVfLanes(p.lowerVfReadReg[r], p.lowerVfReadLanes[r]);

                uint8_t needAcc = 0u;
                if (p.upperAccRead != 0u)
                {
                    for (int c = 0; c < 4; ++c)
                    {
                        const uint8_t bit = static_cast<uint8_t>(8u >> c);
                        if ((p.upperAccRead & bit) == 0u)
                            continue;
                        const int32_t wp = accWritePair[c];
                        const uint32_t dist = (wp < 0) ? i : (i - static_cast<uint32_t>(wp));
                        if (dist < 1u)
                            needAcc |= bit;
                    }
                }
                rf.accMask = needAcc;

                uint16_t needVi = 0u;
                uint16_t viRd = static_cast<uint16_t>(p.lowerViRead & 0xFFFEu);
                while (viRd != 0u)
                {
                    const uint32_t reg = static_cast<uint32_t>(std::countr_zero(viRd));
                    viRd &= static_cast<uint16_t>(viRd - 1u);
                    const int32_t wp = viWritePair[reg & 15u];
                    const uint32_t dist = (wp < 0) ? i : (i - static_cast<uint32_t>(wp));
                    const uint32_t lat = (wp < 0) ? 4u : static_cast<uint32_t>(viWriteLat[reg & 15u]);
                    if (dist < lat)
                        needVi |= static_cast<uint16_t>(1u << reg);
                }
                rf.viMask = needVi;

                const bool hasLowerVf = (p.lowerVfWriteReg != 0u && p.suppressedLowerVf != p.lowerVfWriteReg);
                const bool hasUpperVf = (p.upperVfWriteReg != 0u);
                if (hasLowerVf)
                {
                    for (int c = 0; c < 4; ++c)
                    {
                        if ((p.lowerVfWriteLanes & (8u >> c)) != 0u)
                        {
                            vfWritePair[p.lowerVfWriteReg & 31u][c] = static_cast<int32_t>(i);
                            vfWriteLat[p.lowerVfWriteReg & 31u][c] = p.lowerVfLatency;
                        }
                    }
                }
                if (hasUpperVf)
                {
                    for (int c = 0; c < 4; ++c)
                    {
                        if ((p.upperVfWriteLanes & (8u >> c)) != 0u)
                        {
                            vfWritePair[p.upperVfWriteReg & 31u][c] = static_cast<int32_t>(i);
                            vfWriteLat[p.upperVfWriteReg & 31u][c] = p.upperVfLatency;
                        }
                    }
                }
                const uint16_t viWrMask = static_cast<uint16_t>(p.lowerViWrite & 0xFFFEu);
                if (viWrMask != 0u)
                {
                    const uint32_t writtenVi = static_cast<uint32_t>(std::countr_zero(viWrMask));
                    viWritePair[writtenVi & 15u] = static_cast<int32_t>(i);
                    viWriteLat[writtenVi & 15u] = p.lowerViLatency;
                }
                if (p.upperAccWrite != 0u)
                {
                    for (int c = 0; c < 4; ++c)
                    {
                        if ((p.upperAccWrite & (8u >> c)) != 0u)
                            accWritePair[c] = static_cast<int32_t>(i);
                    }
                }
            }
        }

        uint32_t multiReadVfMask = 0u;
        {
            Vu1JitNormState simNorm{};
            if (ctx->programCache && ctx->programCache->key.allMiscClean)
            {
                simNorm.acc = true;
                simNorm.iReg = true;
                simNorm.qReg = true;
            }
            uint8_t unnormReadCount[32]{};
            for (uint32_t i = 0u; i < traceCount; ++i)
            {
                const RawDecodedInfo &p = trace[i].info;
                auto countRead = [&](uint8_t reg, uint8_t lanes)
                {
                    if (reg == 0u || lanes == 0u || simNorm.hasVf(reg))
                        return;
                    if (++unnormReadCount[reg & 31u] >= 2u)
                        multiReadVfMask |= (1u << (reg & 31u));
                };
                for (uint8_t r = 0u; r < p.upperVfReadCount && r < 2u; ++r)
                    countRead(p.upperVfReadReg[r], p.upperVfReadLanes[r]);
                for (uint8_t r = 0u; r < p.lowerVfReadCount && r < 2u; ++r)
                    countRead(p.lowerVfReadReg[r], p.lowerVfReadLanes[r]);
                simNorm = computePostPairNormState(p, simNorm);
                if (p.upperVfWriteReg != 0u)
                    unnormReadCount[p.upperVfWriteReg & 31u] = 0u;
                if (p.lowerVfWriteReg != 0u && p.suppressedLowerVf != p.lowerVfWriteReg)
                    unnormReadCount[p.lowerVfWriteReg & 31u] = 0u;
            }
        }

        const Vu1InterpreterLayout &L = mgr.layout;
        X64Asm a;
        a.reserve(2048);
        X64Asm::Label lblBlockTop;
        a.bind(lblBlockTop);

        Vu1JitNormState normState{};
        normState.multiReadVfMask = multiReadVfMask;
        if (ctx->programCache && ctx->programCache->key.allMiscClean)
        {
            normState.acc = true;
            normState.iReg = true;
            normState.qReg = true;
        }
        JitColdStubs cold;
        uint32_t tIdx = 0u;

        // Pass 2: Code emission
        while (tIdx < traceCount)
        {
            const bool isFirstPair = (tIdx == 0u);
            const TracedPair &tp0 = trace[tIdx++];
            const RawDecodedInfo &d0 = tp0.info;
            const uint32_t curPc = tp0.pc;
            const uint32_t nextPc = tp0.nextPc;

            if (d0.eBit)
            {
                emitExecutePairBody(a, d0, curPc, ctx, L, tp0.prevHadViBackup, false, mgr.epilogueExit, normState, tp0.flagMode, &tp0.readyFilter, isFirstPair, &cold);
                normState = computePostPairNormState(d0, normState);
                a.movMI8(X64Asm::RBX, L.stateEbitOff, 1u);
                a.movMI32(X64Asm::RBX, L.statePcOff, nextPc);
                emitAdvanceOneCycle(a, L, -1, mgr.sharedPostAdvance);

                if (tIdx >= traceCount)
                {
                    if (d0.isBranch)
                    {
                        X64Asm::Label lNoPend;
                        a.cmpMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTaken)), 0u);
                        a.je(lNoPend);
                        a.movMI8(X64Asm::RBX, L.stateBranchPendingOff, 1u);
                        a.movMI32(X64Asm::RBX, L.stateBranchDelayOff, 0u);
                        a.movRM32(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTarget)));
                        a.movMR32(X64Asm::RBX, L.stateBranchTargetOff, X64Asm::RAX);
                        a.bind(lNoPend);
                    }
                    a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, stopReason)), 2u);
                    a.jmpAbs32(mgr.epilogueExit);
                    break;
                }

                const TracedPair &tp1 = trace[tIdx++];
                emitExecutePairBody(a, tp1.info, tp1.pc, ctx, L, tp1.prevHadViBackup, tp1.inBranchDelay, mgr.epilogueExit, normState, tp1.flagMode, &tp1.readyFilter, false, &cold);

                const uint32_t nextPc2 = tp1.nextPc;
                if (d0.isBranch)
                {
                    X64Asm::Label lNotTaken, lPcSet;
                    a.cmpMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTaken)), 0u);
                    a.je(lNotTaken);
                    a.movRM32(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTarget)));
                    a.movMR32(X64Asm::RBX, L.statePcOff, X64Asm::RAX);
                    a.jmp32(lPcSet);
                    a.bind(lNotTaken);
                    a.movMI32(X64Asm::RBX, L.statePcOff, nextPc2);
                    a.bind(lPcSet);
                }
                else
                {
                    a.movMI32(X64Asm::RBX, L.statePcOff, nextPc2);
                }

                emitAdvanceOneCycle(a, L, -1, mgr.sharedPostAdvance);
                a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, stopReason)), 1u);
                a.jmpAbs32(mgr.epilogueExit);
                break;
            }

            if (d0.isBranch)
            {
                emitExecutePairBody(a, d0, curPc, ctx, L, tp0.prevHadViBackup, false, mgr.epilogueExit, normState, tp0.flagMode, &tp0.readyFilter, isFirstPair, &cold);
                normState = computePostPairNormState(d0, normState);
                a.movMI32(X64Asm::RBX, L.statePcOff, nextPc);
                emitAdvanceOneCycle(a, L, -1, mgr.sharedPostAdvance);

                if (tIdx >= traceCount)
                {
                    X64Asm::Label lNoPend;
                    a.cmpMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTaken)), 0u);
                    a.je(lNoPend);
                    a.movMI8(X64Asm::RBX, L.stateBranchPendingOff, 1u);
                    a.movMI32(X64Asm::RBX, L.stateBranchDelayOff, 0u);
                    a.movRM32(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTarget)));
                    a.movMR32(X64Asm::RBX, L.stateBranchTargetOff, X64Asm::RAX);
                    a.bind(lNoPend);
                    a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, stopReason)), 2u);
                    a.jmpAbs32(mgr.epilogueExit);
                    break;
                }

                const TracedPair &tp1 = trace[tIdx++];
                emitExecutePairBody(a, tp1.info, tp1.pc, ctx, L, tp1.prevHadViBackup, true, mgr.epilogueExit, normState, tp1.flagMode, &tp1.readyFilter, false, &cold);
                emitAdvanceOneCycle(a, L, static_cast<int32_t>(tp1.pc), mgr.sharedPostAdvance);

                const uint32_t nextPc2 = tp1.nextPc;
                const uint8_t brOp = static_cast<uint8_t>((d0.lower >> 25) & 0x7Fu);
                if (brOp == 0x20u || brOp == 0x21u) // Unconditional B / BAL
                {
                    const uint32_t target = static_cast<uint32_t>(
                        static_cast<int32_t>(curPc) + 8 + static_cast<int32_t>(IMM11(d0.lower)) * 8) & ctx->microMask;
                    a.movMI32(X64Asm::RBX, L.statePcOff, target);
                    if (target + 8u > ctx->codeSize)
                    {
                        a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, stopReason)), 2u);
                        a.jmpAbs32(mgr.epilogueExit);
                    }
                    else
                    {
                        emitDirectJumpToTarget(a, ctx, target, startPc, lblBlockTop, mgr.sharedDispatch, &cold);
                    }
                }
                else if (brOp == 0x24u || brOp == 0x25u) // Dynamic JR / JALR
                {
                    X64Asm::Label lOob;
                    a.movRM32(X64Asm::RCX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTarget)));
                    a.movMR32(X64Asm::RBX, L.statePcOff, X64Asm::RCX);
                    a.leaAdd64(X64Asm::RAX, X64Asm::RCX, 8);
                    a.cmpRM32(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, codeSize)));
                    a.ja(lOob);
                    emitDynamicJumpFromEcx(a, mgr.sharedDispatch);
                    a.bind(lOob);
                    a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, stopReason)), 2u);
                    a.jmpAbs32(mgr.epilogueExit);
                }
                else // Conditional IB*
                {
                    const uint32_t target = static_cast<uint32_t>(
                        static_cast<int32_t>(curPc) + 8 + static_cast<int32_t>(IMM11(d0.lower)) * 8) & ctx->microMask;
                    X64Asm::Label lNotTaken;
                    a.cmpMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTaken)), 0u);
                    a.je(lNotTaken);
                    a.movMI32(X64Asm::RBX, L.statePcOff, target);
                    if (target + 8u > ctx->codeSize)
                    {
                        a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, stopReason)), 2u);
                        a.jmpAbs32(mgr.epilogueExit);
                    }
                    else
                    {
                        emitDirectJumpToTarget(a, ctx, target, startPc, lblBlockTop, mgr.sharedDispatch, &cold);
                    }
                    a.bind(lNotTaken);
                    a.movMI32(X64Asm::RBX, L.statePcOff, nextPc2);
                    emitDirectJumpToTarget(a, ctx, nextPc2, startPc, lblBlockTop, mgr.sharedDispatch, &cold);
                }
                break;
            }

            // Regular straight-line pair
            emitExecutePairBody(a, d0, curPc, ctx, L, tp0.prevHadViBackup, false, mgr.epilogueExit, normState, tp0.flagMode, &tp0.readyFilter, isFirstPair, &cold);
            normState = computePostPairNormState(d0, normState);
            emitAdvanceOneCycle(a, L, static_cast<int32_t>(nextPc), mgr.sharedPostAdvance);
        }

        if (hasTailJump)
        {
            a.movMI32(X64Asm::RBX, L.statePcOff, tailJumpPc);
            emitDirectJumpToTarget(a, ctx, tailJumpPc, startPc, lblBlockTop, mgr.sharedDispatch, &cold);
        }

        // Cold stubs tail (kept out of hot L1I instruction cache path)
        for (auto &be : cold.budgetExits)
        {
            a.bind(be.lbl);
            if (be.inBranchDelay)
            {
                X64Asm::Label lNoPend;
                a.cmpMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTaken)), 0u);
                a.je(lNoPend);
                a.movMI8(X64Asm::RBX, L.stateBranchPendingOff, 1u);
                a.movMI32(X64Asm::RBX, L.stateBranchDelayOff, 0u);
                a.movRM32(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTarget)));
                a.movMR32(X64Asm::RBX, L.stateBranchTargetOff, X64Asm::RAX);
                a.bind(lNoPend);
            }
            a.movMI32(X64Asm::RBX, L.statePcOff, be.pairPc);
            a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, stopReason)), static_cast<uint32_t>(be.stopReason));
            a.jmpAbs32(mgr.epilogueExit);
        }

        for (auto &tc : cold.topCommits)
        {
            a.bind(tc.lblCold);
            a.movMR64(X64Asm::R14, L.cycleOff, X64Asm::R12);
            a.movRR64(X64Asm::RCX, X64Asm::R14);
            a.movRM32(X64Asm::RDX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, lazyAllowed)));
            a.movRM64(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, trampTopCommit)));
            a.callR64(X64Asm::RAX);
            a.movRM64(X64Asm::RSI, X64Asm::R14, L.nextCommitCycleOff);
            a.jmp32(tc.lblResume);
        }

        for (auto &ws : cold.waitStalls)
        {
            a.bind(ws.lblStall);
            if (ws.singleMemOff != 0)
                a.movRM64(X64Asm::RAX, X64Asm::R14, ws.singleMemOff);
            X64Asm::Label lblSlowAdv, lblHitBudget;
            a.cmpRR64(X64Asm::RAX, X64Asm::R13);
            a.jae(lblHitBudget);

            a.cmpRR64(X64Asm::RAX, X64Asm::RSI);
            a.jae(lblSlowAdv);
            a.movRR64(X64Asm::R12, X64Asm::RAX);
            a.jmp32(ws.lblDone);

            a.bind(lblSlowAdv);
            a.movMR64(X64Asm::R14, L.cycleOff, X64Asm::R12);
            emitCallTrampAdvanceTo(a, X64Asm::RAX);
            a.movRM64(X64Asm::R12, X64Asm::R14, L.cycleOff);
            a.movRM64(X64Asm::RSI, X64Asm::R14, L.nextCommitCycleOff);
            a.jmp32(ws.lblWaitCheck);

            a.bind(lblHitBudget);
            a.movMR64(X64Asm::R14, L.cycleOff, X64Asm::R12);
            emitCallTrampAdvanceTo(a, X64Asm::R13);
            a.movRM64(X64Asm::R12, X64Asm::R14, L.cycleOff);
            a.movRM64(X64Asm::RSI, X64Asm::R14, L.nextCommitCycleOff);
            if (ws.inBranchDelay)
            {
                X64Asm::Label lNoBranch;
                a.cmpMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTaken)), 0u);
                a.je(lNoBranch);
                a.movMI8(X64Asm::RBX, L.stateBranchPendingOff, 1u);
                a.movMI32(X64Asm::RBX, L.stateBranchDelayOff, 0u);
                a.movRM32(X64Asm::RAX, X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, pendingTarget)));
                a.movMR32(X64Asm::RBX, L.stateBranchTargetOff, X64Asm::RAX);
                a.bind(lNoBranch);
            }
            a.movMI32(X64Asm::RBX, L.statePcOff, ws.pairPc);
            a.movMI32(X64Asm::RBP, static_cast<int32_t>(offsetof(Vu1JitContext, stopReason)), 0u);
            a.jmpAbs32(mgr.epilogueExit);
        }

        for (auto &jm : cold.jumpMisses)
        {
            a.bind(jm.lblNeedCompile);
            a.movRI32(X64Asm::RCX, jm.targetPc);
            a.jmpAbs32(mgr.sharedDispatch);
        }

        const size_t codeLen = a.size();
        const size_t alignedOff = (mgr.arenaUsed + 15u) & ~size_t(15u);
        if (alignedOff + codeLen > kArenaSize)
        {
            resetArenaCodeLocked(mgr);
            return nullptr;
        }
        uint8_t *dst = mgr.arena + alignedOff;
        std::memcpy(dst, a.code.data(), codeLen);
        for (const auto &rel : a.arenaRelocs)
        {
            const intptr_t diff = static_cast<const uint8_t *>(rel.target) - (dst + rel.immOff + 4u);
            const int32_t disp = static_cast<int32_t>(diff);
            std::memcpy(dst + rel.immOff, &disp, sizeof(disp));
        }
        mgr.arenaUsed = alignedOff + codeLen;
        ctx->programCache->blockTable[pairIdx] = dst;
        return dst;
    }

    inline void *trampCompileBlockCallback(Vu1JitContext *ctx, uint32_t targetPc)
    {
        Vu1JitManager &mgr = jitManager();
        std::lock_guard<std::mutex> lock(mgr.mutex);
        return compileBlockLocked(mgr, ctx, targetPc);
    }

    inline bool tryRunJit(Vu1JitContext &ctx,
                          void *owner,
                          const uint8_t *vuCode,
                          uint32_t codeSize,
                          uint32_t dataSize,
                          uint64_t codeGen,
                          bool trackedCode,
                          bool deferFlags,
                          bool lazyAllowed,
                          bool hasStatusOps,
                          uint32_t entryPc,
                          const Vu1InterpreterLayout &L,
                          uint64_t &outPairs,
                          bool &outProgramEnded)
    {
        static const bool jitEnabled = []()
        {
            const char *v = std::getenv("GT3_VU1_JIT");
            return !v || v[0] != '0';
        }();
        if (!jitEnabled)
            return false;

        if (!vuCode || codeSize < 8u || codeSize > 0x4000u || (codeSize & (codeSize - 1u)) != 0u)
            return false;
        if (!ctx.vuData || dataSize < 16u || (dataSize & (dataSize - 1u)) != 0u)
            return false;
        if (entryPc + 8u > codeSize || (entryPc & 7u) != 0u)
            return false;

        const uint64_t contentHash = trackedCode ? 0ull : hashCodeBuffer(vuCode, codeSize);
        bool allMiscClean = false;
        if (ctx.state && ctx.self)
        {
            const uint8_t *stateBytes = static_cast<const uint8_t *>(ctx.state);
            const uint8_t *selfBytes = static_cast<const uint8_t *>(ctx.self);
            uint32_t qBits = 0u, iBits = 0u, fdivBits = 0u;
            std::memcpy(&qBits, stateBytes + L.stateQOff, sizeof(qBits));
            std::memcpy(&iBits, stateBytes + L.stateIOff, sizeof(iBits));
            std::memcpy(&fdivBits, selfBytes + L.fdivValueOff, sizeof(fdivBits));
            if (isFloatBitsNormInvariant(qBits) && isFloatBitsNormInvariant(iBits) && isFloatBitsNormInvariant(fdivBits))
            {
                uint32_t accBits[4]{};
                std::memcpy(accBits, stateBytes + L.stateAccOff, sizeof(accBits));
                allMiscClean = isFloatBitsNormInvariant(accBits[0]) &&
                               isFloatBitsNormInvariant(accBits[1]) &&
                               isFloatBitsNormInvariant(accBits[2]) &&
                               isFloatBitsNormInvariant(accBits[3]);
            }
        }
        const ProgramKey key{owner, vuCode, codeSize, trackedCode ? codeGen : 0ull, contentHash, trackedCode, deferFlags, lazyAllowed, hasStatusOps, allMiscClean};

        ctx.trampCompileBlock = &trampCompileBlockCallback;
        ctx.layout = &L;
        ctx.vuCode = vuCode;
        ctx.codeSize = codeSize;
        ctx.codeMask = codeSize - 1u;
        ctx.dataMask = dataSize - 1u;
        ctx.deferFlags = deferFlags ? 1u : 0u;
        ctx.lazyAllowed = lazyAllowed ? 1u : 0u;
        ctx.hasStatusOps = hasStatusOps ? 1u : 0u;
        ctx.stopReason = 2u;
        ctx.executedPairs = 0u;
        ctx.pendingTaken = 0u;
        ctx.pendingTarget = 0u;
        if (ctx.lazyClipHead != 0u ||
            ctx.lazyClipRing[0].valid || ctx.lazyClipRing[1].valid ||
            ctx.lazyClipRing[2].valid || ctx.lazyClipRing[3].valid)
        {
            for (auto &e : ctx.lazyClipRing)
                e = {};
            ctx.lazyClipHead = 0u;
        }

        struct ThreadJitEntryCache
        {
            uint64_t epoch = 0u;
            ProgramCache *prog = nullptr;
            ProgramKey key{};
            void *prologueEntry = nullptr;
            void *sharedPostAdvance = nullptr;
        };
        static thread_local ThreadJitEntryCache t_fastJit{};

        Vu1JitManager &mgr = jitManager();
        void *prologuePtr = nullptr;
        const uint64_t curEpoch = mgr.cacheEpoch.load(std::memory_order_acquire);
        if (t_fastJit.epoch == curEpoch && t_fastJit.prog != nullptr && t_fastJit.key == key)
        {
            void *fastNative = t_fastJit.prog->blockTable[entryPc >> 3u];
            if (fastNative != nullptr)
            {
                ctx.programCache = t_fastJit.prog;
                ctx.blockTable = t_fastJit.prog->blockTable.data();
                ctx.entryNativePtr = fastNative;
                ctx.jitPostAdvance = t_fastJit.sharedPostAdvance;
                prologuePtr = t_fastJit.prologueEntry;
            }
        }

        if (prologuePtr == nullptr)
        {
            std::lock_guard<std::mutex> lock(mgr.mutex);
            if (!initArenaLocked(mgr, L))
                return false;

            ProgramCache *match = nullptr;
            if (mgr.lastProgram && mgr.lastProgram->valid && mgr.lastProgram->key == key)
            {
                match = mgr.lastProgram;
            }
            else
            {
                ProgramCache *victim = &mgr.programs[0];
                for (auto &slot : mgr.programs)
                {
                    if (slot.valid && slot.key == key)
                    {
                        match = &slot;
                        break;
                    }
                    if (!slot.valid && victim->valid)
                        victim = &slot;
                    else if (slot.valid == victim->valid && slot.lastUseSeq < victim->lastUseSeq)
                        victim = &slot;
                }
                if (!match)
                {
                    match = victim;
                    mgr.cacheEpoch.fetch_add(1u, std::memory_order_release);
                    match->key = key;
                    match->valid = true;
                    match->arenaEpoch = mgr.arenaEpoch;
                    match->blockTable.fill(nullptr);
                }
            }
            mgr.lastProgram = match;
            match->lastUseSeq = ++mgr.useSeq;

            ctx.programCache = match;
            ctx.blockTable = match->blockTable.data();
            void *entryNative = compileBlockLocked(mgr, &ctx, entryPc);
            if (!entryNative)
                return false;
            ctx.entryNativePtr = entryNative;
            ctx.jitPostAdvance = mgr.sharedPostAdvance;
            prologuePtr = mgr.prologueEntry;

            t_fastJit.epoch = mgr.cacheEpoch.load(std::memory_order_relaxed);
            t_fastJit.prog = match;
            t_fastJit.key = key;
            t_fastJit.prologueEntry = mgr.prologueEntry;
            t_fastJit.sharedPostAdvance = mgr.sharedPostAdvance;
        }

        using EntryFn = uint64_t (*)(Vu1JitContext *);
        auto fn = reinterpret_cast<EntryFn>(prologuePtr);
        outPairs = fn(&ctx);
        if (ctx.lazyClipActive != 0u && ctx.trampFlushLazyClip != nullptr)
            ctx.trampFlushLazyClip(ctx.self, &ctx);
        outProgramEnded = (ctx.stopReason == 1u);
        return true;
    }
}
#else
namespace ps2_vu1_jit
{
    inline void invalidateOwner(void *) {}
}
#endif
