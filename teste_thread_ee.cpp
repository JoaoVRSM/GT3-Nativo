#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "ps2_syscalls.h"
#include "runtime/ee_scheduler.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

// A small real dispatch table avoids linking the game's generated functions.
extern const uint32_t g_ps2RecompiledFunctionTableBase = 0x00100000u;
extern const uint32_t g_ps2RecompiledFunctionTableEnd = 0x00100100u;
extern const uint32_t g_ps2RecompiledFunctionTableSlotCount = 64u;
PS2Runtime::RecompiledFunction g_ps2RecompiledFunctionTable[64]{};

namespace
{
    constexpr uint32_t kMain = 0x00100000u;
    constexpr uint32_t kWorker = 0x00100010u;
    constexpr uint32_t kArg = 0xAABBCC01u;
    constexpr uint32_t kCallerGp = 0x55667788u;
    constexpr uint32_t kCallerSp = 0x00300000u;
    constexpr uint32_t kOwnGp = 0x11223344u;
    constexpr uint32_t kOwnStack = 0x00200003u;
    constexpr uint32_t kOwnSize = 0x1000u;

    struct Seen
    {
        int id;
        uint32_t arg, sp, gp;
    };
    std::vector<Seen> seen;
    bool executingGuest = true;
    bool vectorConstantsValid = true;

    bool expect(bool value, const char *message)
    {
        if (!value) std::cerr << "FAIL: " << message << '\n';
        return value;
    }

    void mainExit(uint8_t *, R5900Context *context, PS2Runtime *)
    {
        context->pc = 0u;
    }

    void worker(uint8_t *rdram, R5900Context *context, PS2Runtime *runtime)
    {
        executingGuest &= runtime->eeScheduler().isExecutingGuest();
        std::array<float, 4u> vf0{};
        _mm_storeu_ps(vf0.data(), context->vu0_vf[0]);
        vectorConstantsValid &= vf0 == std::array<float, 4u>{0.0f, 0.0f, 0.0f, 1.0f};
        const Seen record{runtime->eeScheduler().currentThreadId(), getRegU32(context, 4),
                          getRegU32(context, 29), getRegU32(context, 28)};
        seen.push_back(record);
        // Verify actual guest dispatch also has usable EE memory.
        std::memcpy(rdram + 0x3000u + (seen.size() - 1u) * sizeof(uint32_t), &record.arg, sizeof(record.arg));
        context->pc = 0u;
        if (seen.size() == 3u) runtime->requestStop();
    }

    bool checkCallbackArena()
    {
        bool ok = true;
        {
            PS2Runtime unchanged;
            ok &= expect(unchanged.reserveAsyncCallbackStack(0x4000u) == PS2_RAM_SIZE - 16u,
                         "Default callback stack behavior changed for unconfigured titles");
        }
        PS2Runtime runtime;
        if (!expect(runtime.memory().initialize() && runtime.syncCoreSubsystems(), "Callback arena memory initialization failed")) return false;
        // A bounded temporary ELF loads [0x200000,0x201000), leaving a gap
        // before the native heap. This independently exercises the ELF guard.
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const std::filesystem::path elf = std::filesystem::path("E:/GT3-Nativo/temporarios") /
                                          ("callback-arena-" + std::to_string(stamp) + ".elf");
        struct ElfGuard
        {
            std::filesystem::path path;
            ~ElfGuard() { std::error_code ignored; std::filesystem::remove(path, ignored); }
        } elfGuard{elf};
        std::vector<uint8_t> image(0x110u, 0u);
        const auto put16 = [&](size_t offset, uint16_t value)
        { std::memcpy(image.data() + offset, &value, sizeof(value)); };
        const auto put32 = [&](size_t offset, uint32_t value)
        { std::memcpy(image.data() + offset, &value, sizeof(value)); };
        image[0] = 0x7Fu; image[1] = 'E'; image[2] = 'L'; image[3] = 'F';
        image[4] = 1u; image[5] = 1u; image[6] = 1u;
        put16(16u, 2u); put16(18u, 8u); put32(20u, 1u);
        put32(24u, 0x200000u); put32(28u, 52u); put16(40u, 52u); put16(42u, 32u); put16(44u, 1u);
        put32(52u, 1u); put32(56u, 0x100u); put32(60u, 0x200000u); put32(64u, 0x200000u);
        put32(68u, 16u); put32(72u, 0x1000u); put32(76u, 7u); put32(80u, 0x1000u);
        {
            std::ofstream output(elf, std::ios::binary);
            output.write(reinterpret_cast<const char *>(image.data()), static_cast<std::streamsize>(image.size()));
        }
        if (!expect(runtime.loadELF(elf.string()), "Synthetic ELF for callback arena bounds did not load")) return false;
        ok &= expect(!runtime.setAsyncCallbackStackArena(0x200000u, 0x201000u), "Callback arena overlapped a loaded ELF/BSS segment");
        ok &= expect(!runtime.setAsyncCallbackStackArena(0x300000u, 0x310000u), "Callback arena overlapped the native guest heap");
        uint8_t *rdram = runtime.memory().getRDRAM();
        R5900Context context{};
        context.pc = kMain;
        SET_GPR_U32(&context, 4, 0x359370u);
        SET_GPR_U32(&context, 5, 0x1F00000u);
        SET_GPR_U32(&context, 6, 0x100000u);
        runtime.eeScheduler().reset(rdram, context);
        ps2_syscalls::SetupThread(rdram, &context, &runtime);
        ok &= expect(getRegU32(&context, 2) == 0x2000000u, "GT3 main-stack setup did not reproduce RAM-top SP");
        ok &= expect(!runtime.setAsyncCallbackStackArena(0x1F00000u, 0x2000000u), "Callback arena overlapped GT3's live main stack");
        ok &= expect(!runtime.setAsyncCallbackStackArena(0x40001u, 0x100000u) &&
                     !runtime.setAsyncCallbackStackArena(0x40000u, PS2_RAM_SIZE + 16u) &&
                     !runtime.setAsyncCallbackStackArena(0u, 0x100000u), "Invalid callback arena bounds/alignment accepted");
        ok &= expect(runtime.setAsyncCallbackStackArena(0x40000u, 0x100000u), "Validated low-RAM callback arena was rejected");

        constexpr uint32_t liveMainObject = 0x1FFF1F4u;
        std::array<uint8_t, 64u> marker{}, after{};
        marker.fill(0xC7u);
        std::memcpy(rdram + liveMainObject, marker.data(), marker.size());
        unsigned reserved = 0u;
        uint32_t previousBase = 0x100000u;
        while (reserved < 128u)
        {
            const uint32_t sp = runtime.reserveAsyncCallbackStack(0x4000u);
            if (sp == 0u) break;
            const uint32_t top = sp + 16u;
            const uint32_t base = top - 0x4000u;
            ok &= expect(base >= 0x40000u && top <= previousBase && top <= 0x100000u,
                         "Callback stack escaped its arena or overlapped a previous reservation");
            if (base < 0x40000u || top > 0x100000u) return false;
            std::memset(rdram + base, 0x49, 0x4000u);
            previousBase = base;
            ++reserved;
        }
        ok &= expect(reserved > 1u && reserved < 128u, "Callback arena growth/exhaustion was not bounded");
        std::memcpy(after.data(), rdram + liveMainObject, after.size());
        ok &= expect(after == marker, "Callback stack writes corrupted the GT3 main-stack object");
        ok &= expect(!runtime.setAsyncCallbackStackArena(0x10000u, 0x40000u), "Live callback stack arena was reconfigured");
        if (ok) std::cout << "PASS: callback arena bounds, ELF/heap/main-stack guards, growth and main-object preservation\n";
        return ok;
    }
}

int main()
{
    bool ok = checkCallbackArena();
    PS2Runtime runtime;
    if (!expect(runtime.memory().initialize() && runtime.syncCoreSubsystems(), "Core runtime memory initialization failed")) return 1;
    uint8_t *rdram = runtime.memory().getRDRAM();
    R5900Context caller{};
    caller.pc = kMain;
    SET_GPR_U32(&caller, 28, kCallerGp);
    SET_GPR_U32(&caller, 29, kCallerSp);
    ok &= expect(runtime.registerFunction(kMain, mainExit) && runtime.registerFunction(kWorker, worker),
                 "Could not register synthetic native guest functions");
    EeScheduler &scheduler = runtime.eeScheduler();
    scheduler.reset(rdram, caller);

    // Preserve the title's concrete case: StartThread must return ID 5, not zero.
    for (int n = 0; n < 3; ++n)
        ok &= expect(scheduler.createThread(EeThreadCreateParams{0u, kWorker, 0x210000u, 0x1000u, 0u, 20, 0u}) == n + 2,
                     "Unexpected reserved thread ID");
    const int id = scheduler.createThread(EeThreadCreateParams{0u, kWorker, kOwnStack, kOwnSize, kOwnGp, 20, 0u});
    ok &= expect(id == 5, "Fixture did not reproduce GT3's thread ID 5");
    const int started = scheduler.startThread(id, kArg, caller, false);
    std::cout << "StartThread(" << id << ") returned " << started << '\n';
    ok &= expect(started == id, "EE StartThread must return the started thread ID");
    const GuestThread *thread = scheduler.thread(id);
    const uint32_t expectedSp = (kOwnStack + kOwnSize) & ~0xFu;
    ok &= expect(thread && thread->status == EeThreadStatus::Ready && thread->context.pc == kWorker &&
                 getRegU32(&thread->context, 4) == kArg && getRegU32(&thread->context, 29) == expectedSp &&
                 getRegU32(&thread->context, 28) == kOwnGp && getRegU32(&thread->context, 31) == 0u,
                 "Started EE thread did not receive argument, aligned stack, GP and return state");
    ok &= expect(scheduler.startThread(id, 0xDEADBEEFu, caller, false) < 0, "Duplicate StartThread must return a negative error");
    ok &= expect(thread && getRegU32(&thread->context, 4) == kArg, "Failed duplicate start modified live thread arguments");
    ok &= expect(scheduler.startThread(9999, 0u, caller, false) < 0, "Unknown EE thread must return a negative error");

    const int inherited = scheduler.createThread(EeThreadCreateParams{0u, kWorker, 0u, 0u, 0u, 20, 0u});
    ok &= expect(scheduler.startThread(inherited, kArg + 1u, caller, false) == inherited,
                 "EE StartThread with caller stack/GP must return its thread ID");
    const GuestThread *fallback = scheduler.thread(inherited);
    ok &= expect(fallback && getRegU32(&fallback->context, 29) == kCallerSp &&
                 getRegU32(&fallback->context, 28) == kCallerGp, "EE thread failed to inherit caller stack/GP");

    const int syscallId = scheduler.createThread(EeThreadCreateParams{0u, kWorker, 0x230000u, 0x1000u, kOwnGp, 20, 0u});
    SET_GPR_U32(&caller, 4, static_cast<uint32_t>(syscallId));
    SET_GPR_U32(&caller, 5, kArg + 2u);
    ps2_syscalls::StartThread(rdram, &caller, &runtime);
    ok &= expect(static_cast<int32_t>(getRegU32(&caller, 2)) == syscallId,
                 "StartThread syscall wrapper lost the successful thread ID");

    seen.reserve(3u);
    scheduler.run();
    ok &= expect(seen.size() == 3u && executingGuest, "Started native guest workers did not dispatch exactly once");
    ok &= expect(vectorConstantsValid, "New EE worker lost the immutable VU0 VF00=(0,0,0,1) constant");
    if (seen.size() == 3u)
    {
        ok &= expect(seen[0].id == id && seen[0].arg == kArg && seen[0].sp == expectedSp && seen[0].gp == kOwnGp,
                     "Dispatched worker lost its explicit initial state");
        ok &= expect(seen[1].id == inherited && seen[1].arg == kArg + 1u && seen[1].sp == kCallerSp && seen[1].gp == kCallerGp,
                     "Dispatched worker lost its inherited state");
        ok &= expect(seen[2].id == syscallId && seen[2].arg == kArg + 2u, "Syscall-started worker did not execute");
        std::array<uint32_t, 3u> markers{};
        std::memcpy(markers.data(), rdram + 0x3000u, sizeof(markers));
        ok &= expect(markers == std::array<uint32_t, 3u>{kArg, kArg + 1u, kArg + 2u}, "Workers did not write their arguments to EE memory");
    }
    if (ok) std::cout << "PASS: EE StartThread ID contract, register state, negative errors and native worker dispatch\n";
    return ok ? 0 : 1;
}
