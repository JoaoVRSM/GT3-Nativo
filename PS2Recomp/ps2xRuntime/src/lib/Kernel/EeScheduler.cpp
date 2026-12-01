#include "runtime/ee_scheduler.h"

#include "ps2_log.h"
#include "ps2_runtime_macros.h"
#include "Syscalls/RPC.h"

#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <unordered_map>
#include <vector>

bool ps2MemoryHasPendingDmacOrIntcCompletions() noexcept;

namespace ps2_vif1_stall
{
    void setInInterruptHandler(const PS2Memory *mem, bool active) noexcept;
    bool hasDeferredVif1Resume(const PS2Memory *mem) noexcept;
}

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif


namespace
{
    constexpr int KE_OK = 0;
    constexpr int KE_ERROR = -1;
    constexpr int KE_ILLEGAL_PRIORITY = -403;
    constexpr int KE_ILLEGAL_THID = -406;
    constexpr int KE_UNKNOWN_THID = -407;
    constexpr int KE_UNKNOWN_SEMID = -408;
    constexpr int KE_UNKNOWN_EVFID = -409;
    constexpr int KE_DORMANT = -413;
    constexpr int KE_NOT_DORMANT = -414;
    constexpr int KE_NOT_SUSPEND = -415;
    constexpr int KE_NOT_WAIT = -416;
    constexpr int KE_RELEASE_WAIT = -418;
    constexpr int KE_SEMA_ZERO = -419;
    constexpr int KE_SEMA_OVF = -420;
    constexpr int KE_EVF_COND = -421;
    constexpr int KE_WAIT_DELETE = -425;

    constexpr uint32_t WEF_OR = 0x01u;
    constexpr uint32_t WEF_CLEAR = 0x10u;
    constexpr uint32_t WEF_CLEAR_ALL = 0x20u;
#ifdef _WIN32
    class WinHighResTimerGuard
    {
    public:
        explicit WinHighResTimerGuard(UINT periodMs) noexcept
            : m_periodMs(periodMs)
        {
            HMODULE winmm = LoadLibraryA("winmm.dll");
            if (winmm)
            {
                using TimePeriodFn = UINT(WINAPI *)(UINT);
                auto beginFn = reinterpret_cast<TimePeriodFn>(GetProcAddress(winmm, "timeBeginPeriod"));
                m_endFn = reinterpret_cast<TimePeriodFn>(GetProcAddress(winmm, "timeEndPeriod"));
                if (beginFn && m_endFn && beginFn(m_periodMs) == 0u)
                {
                    m_winmm = winmm;
                    m_active = true;
                    return;
                }
                FreeLibrary(winmm);
            }
        }

        ~WinHighResTimerGuard()
        {
            if (m_active && m_endFn)
            {
                m_endFn(m_periodMs);
            }
            if (m_winmm)
            {
                FreeLibrary(m_winmm);
            }
        }

        WinHighResTimerGuard(const WinHighResTimerGuard &) = delete;
        WinHighResTimerGuard &operator=(const WinHighResTimerGuard &) = delete;

    private:
        HMODULE m_winmm = nullptr;
        UINT(WINAPI *m_endFn)(UINT) = nullptr;
        UINT m_periodMs = 1u;
        bool m_active = false;
    };
#endif

    constexpr auto kVBlankPeriod = std::chrono::microseconds(16667);
    constexpr auto kVBlankDuration = std::chrono::microseconds(500);
    constexpr uint64_t kAlarmTickMicroseconds = 64u;
    constexpr uint32_t kDebugPublishDispatchInterval = 4096u;

    double configuredHostSpeedMultiplier()
    {
        static const double multiplier = []()
        {
            const char *value = std::getenv("GT3_HOST_SPEED_MULTIPLIER");
            if (!value || *value == '\0')
            {
                return 1.0;
            }
            char *end = nullptr;
            const double parsed = std::strtod(value, &end);
            if (end == value || parsed < 1.0)
            {
                return 1.0;
            }
            return std::min(parsed, 32.0);
        }();
        return multiplier;
    }

    template <typename Rep, typename Period>
    std::chrono::nanoseconds scaledHostDuration(std::chrono::duration<Rep, Period> duration, double multiplier = 1.0)
    {
        const auto nanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
        const auto scaled = static_cast<int64_t>(static_cast<double>(nanoseconds) / std::max(1.0, multiplier));
        return std::chrono::nanoseconds(std::max<int64_t>(1, scaled));
    }

    constexpr uint64_t microsecondsToEeCycles(uint64_t microseconds)
    {
        return (microseconds * EeScheduler::kEeClockHz + 999999ull) / 1000000ull;
    }

    struct SchedulerDeadlineCacheEntry
    {
        std::atomic<int64_t> minHostDeadlineNs{std::numeric_limits<int64_t>::max()};
        std::atomic<uint64_t> minCycleDeadline{0u};
        std::atomic<bool> hasDeadlines{false};
        uint64_t pendingIopEeCycles = 0u;
    };

    std::mutex g_schedDeadlineCacheMutex;
    std::unordered_map<const void *, std::unique_ptr<SchedulerDeadlineCacheEntry>> g_schedDeadlineCaches;

    SchedulerDeadlineCacheEntry *deadlineCacheFor(const void *sched)
    {
        static thread_local const void *t_lastSched = nullptr;
        static thread_local SchedulerDeadlineCacheEntry *t_lastEntry = nullptr;
        if (t_lastSched == sched && t_lastEntry != nullptr)
        {
            return t_lastEntry;
        }
        std::lock_guard<std::mutex> lock(g_schedDeadlineCacheMutex);
        auto &ptr = g_schedDeadlineCaches[sched];
        if (!ptr)
        {
            ptr = std::make_unique<SchedulerDeadlineCacheEntry>();
        }
        t_lastSched = sched;
        t_lastEntry = ptr.get();
        return t_lastEntry;
    }

    std::mutex g_invocationStackPoolMutex;
    std::unordered_map<const EeScheduler *, std::vector<uint32_t>> g_freeInvocationStacks;

    uint32_t acquireRecycledInvocationStack(const EeScheduler *self)
    {
        std::lock_guard<std::mutex> lock(g_invocationStackPoolMutex);
        auto it = g_freeInvocationStacks.find(self);
        if (it == g_freeInvocationStacks.end() || it->second.empty())
        {
            return 0u;
        }
        const uint32_t top = it->second.back();
        it->second.pop_back();
        return top;
    }

    void releaseInvocationStackSlot(const EeScheduler *self,
                                    std::unordered_map<uint64_t, uint32_t> &tops,
                                    int ownerId,
                                    size_t depth)
    {
        const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(ownerId)) << 32u) |
                             static_cast<uint32_t>(depth);
        auto it = tops.find(key);
        if (it == tops.end())
        {
            return;
        }
        const uint32_t top = it->second;
        tops.erase(it);
        if (top != 0u)
        {
            std::lock_guard<std::mutex> lock(g_invocationStackPoolMutex);
            g_freeInvocationStacks[self].push_back(top);
        }
    }

    void releaseAllThreadInvocationStacks(const EeScheduler *self,
                                          std::unordered_map<uint64_t, uint32_t> &tops,
                                          int ownerId)
    {
        const uint32_t hi = static_cast<uint32_t>(ownerId);
        std::vector<uint32_t> released;
        for (auto it = tops.begin(); it != tops.end();)
        {
            if (static_cast<uint32_t>(it->first >> 32u) == hi)
            {
                if (it->second != 0u)
                {
                    released.push_back(it->second);
                }
                it = tops.erase(it);
            }
            else
            {
                ++it;
            }
        }
        if (!released.empty())
        {
            std::lock_guard<std::mutex> lock(g_invocationStackPoolMutex);
            auto &pool = g_freeInvocationStacks[self];
            pool.insert(pool.end(), released.begin(), released.end());
        }
    }

    void clearInvocationStackPool(const EeScheduler *self)
    {
        std::lock_guard<std::mutex> lock(g_invocationStackPoolMutex);
        g_freeInvocationStacks.erase(self);
    }

    bool hasPendingInterruptInvocation(const std::deque<GuestInvocation> &pending) noexcept
    {
        for (const GuestInvocation &inv : pending)
        {
            if (inv.kind == GuestInvocationKind::Interrupt)
                return true;
        }
        return false;
    }

    std::chrono::nanoseconds eeCyclesToHostDuration(uint64_t cycles)
    {
        constexpr uint64_t kNanosecondsPerSecond = 1000000000ull;
        const uint64_t wholeSeconds = cycles / EeScheduler::kEeClockHz;
        const uint64_t remainingCycles = cycles % EeScheduler::kEeClockHz;
        const uint64_t remainingNanoseconds = (remainingCycles * kNanosecondsPerSecond + EeScheduler::kEeClockHz - 1u) / EeScheduler::kEeClockHz;
        return std::chrono::seconds(wholeSeconds) + std::chrono::nanoseconds(remainingNanoseconds);
    }

    uint64_t hostDurationToEeCycles(std::chrono::nanoseconds duration)
    {
        if (duration.count() <= 0)
            return 0u;
        constexpr uint64_t kNanosecondsPerSecond = 1000000000ull;
        const uint64_t ns = static_cast<uint64_t>(duration.count());
        const uint64_t wholeSeconds = ns / kNanosecondsPerSecond;
        const uint64_t remainingNs = ns % kNanosecondsPerSecond;
        const uint64_t cycles = (remainingNs * EeScheduler::kEeClockHz) / kNanosecondsPerSecond;
        return wholeSeconds * EeScheduler::kEeClockHz + cycles;
    }

    constexpr uint64_t kVBlankPeriodCycles = microsecondsToEeCycles(16667u);
    constexpr uint64_t kVBlankDurationCycles = microsecondsToEeCycles(500u);
    constexpr uint64_t kAlarmTickCycles = microsecondsToEeCycles(kAlarmTickMicroseconds);

    template <typename Map>
    int allocatePositiveId(int &nextId, const Map &objects)
    {
        const int first = std::max(1, nextId);
        int candidate = first;
        do
        {
            if (!objects.contains(candidate))
            {
                nextId = (candidate == std::numeric_limits<int>::max()) ? 1 : candidate + 1;
                return candidate;
            }
            candidate = (candidate == std::numeric_limits<int>::max()) ? 1 : candidate + 1;
        } while (candidate != first);
        return 0;
    }
}

EeScheduler::EeScheduler(PS2Runtime &runtime)
    : m_runtime(runtime)
{
}

EeScheduler::~EeScheduler()
{
    requestStop();
    clearInvocationStackPool(this);
}

void EeScheduler::reset(uint8_t *rdram, const R5900Context &mainContext)
{
    deadlineCacheFor(this)->pendingIopEeCycles = 0u;
    clearInvocationStackPool(this);
    m_invocationStackTops.clear();
    m_executorThread = std::this_thread::get_id();
    m_rdram = rdram;
    m_readyQueues = {};
    m_threads.clear();
    m_semaphores.clear();
    m_eventFlags.clear();
    m_alarms.clear();
    m_intcHandlers.clear();
    m_dmacHandlers.clear();
    m_nextThreadId = kFirstThreadId;
    m_nextInvocationThreadId = -1;
    m_nextSemaphoreId = 1;
    m_nextEventFlagId = 1;
    m_nextAlarmId = 1;
    m_nextIntcHandlerId = 1;
    m_nextDmacHandlerId = 1;
    m_intcHeadOrder = 0;
    m_intcTailOrder = 1000;
    m_dmacHeadOrder = 0;
    m_dmacTailOrder = 1000;
    m_enabledIntcMask = 0xFFFFFFFFu;
    m_enabledDmacMask = 0xFFFFFFFFu;
    m_currentThreadId = 0;
    m_rescheduleRequested = false;
    m_timeSliceExpired = false;
    m_insideInterrupt = false;
    m_compatTimeSlicing = (std::getenv("GT3_EE_COMPAT_TIME_SLICING") != nullptr);
    m_perfDiag = (std::getenv("GT3_EE_PERF_DIAG") != nullptr);
    m_pendingEeTimerInterrupts = 0u;
    m_eeCycle = 0u;
    m_sliceEndCycle = kDefaultTimeSliceCycles;
    m_diagTopNanos = 0u;
    m_diagWaitEventNanos = 0u;
    m_diagWaitEventCount = 0u;
    m_diagPacingWaitNanos = 0u;
    m_diagPacingWaitCount = 0u;
    m_diagVblankDeferCount = 0u;
    m_diagCatchupCycles = 0u;
    m_stopRequested.store(false, std::memory_order_release);
    m_checkpointPending.store(false, std::memory_order_release);
    m_debugPublishCountdown = 0u;
    {
        std::lock_guard lock(m_eventMutex);
        m_events.clear();
        m_deadlines.clear();
        m_pendingInvocations.clear();
    }
    m_eventSequence = 0;
    m_invocationSequence = 0;
    m_vsyncTick = 0;
    m_vsyncFlagAddress = 0;
    m_vsyncTickAddress = 0;
    m_gsVSyncCallback = 0;
    m_gsVSyncCallbackGp = 0;
    m_gsVSyncCallbackSp = 0;
    m_runtime.memory().gs().vsyncTick.store(0u, std::memory_order_release);
    m_runtime.memory().resetEeTimers();

    GuestThread main{};
    main.id = kMainThreadId;
    main.context = mainContext;
    captureSharedVu0(mainContext);
    applySharedVu0(main.context);
    main.entry = mainContext.pc;
    // $sp is live execution state, not the stable initial stack descriptor
    // returned by ReferThreadStatus. SetupThread records that metadata.
    main.stack = 0u;
    main.gp = getRegU32(&mainContext, 28);
    main.initialPriority = 0;
    main.currentPriority = 0;
    main.status = EeThreadStatus::Ready;
    m_threads.emplace(main.id, std::move(main));
    m_readyQueues[0].push_back(kMainThreadId);
    scheduleEvent(m_eeCycle + kVBlankPeriodCycles,
                  std::chrono::steady_clock::now() + kVBlankPeriod,
                  EeEvent{EeEventType::VBlankStart, 0, 0});
    if (configuredHostSpeedMultiplier() > 1.0)
    {
        std::cout << "[GT3-SCHED] movie_host_speed_multiplier=" << configuredHostSpeedMultiplier()
                  << " (armed; normal speed until movie scene)\n";
    }
    publishSnapshot();
}

void EeScheduler::run()
{
    assertExecutor();
#ifdef _WIN32
    const WinHighResTimerGuard highResTimerGuard(1u);
#endif
    m_compatTimeSlicing = (std::getenv("GT3_EE_COMPAT_TIME_SLICING") != nullptr);
    m_perfDiag = (std::getenv("GT3_EE_PERF_DIAG") != nullptr);
    m_diagTopNanos = 0u;
    m_diagWaitEventNanos = 0u;
    m_diagWaitEventCount = 0u;
    m_diagPacingWaitNanos = 0u;
    m_diagPacingWaitCount = 0u;
    m_diagVblankDeferCount = 0u;
    m_diagCatchupCycles = 0u;
    m_running.store(true, std::memory_order_release);

    {
        std::lock_guard lock(m_eventMutex);
        updateNextDeadline();
    }
    while (!m_stopRequested.load(std::memory_order_acquire))
    {
        // IOP completions are consumed only at an EE dispatch boundary.  The
        // IOP pump also runs in accountCycles while guest code is on the stack.
        const auto topStart = m_perfDiag ? std::chrono::steady_clock::now()
                                         : std::chrono::steady_clock::time_point{};
        ps2_syscalls::drainPendingIopRpc(&m_runtime);
        m_runtime.drainCompletedDmacHandlers(m_rdram);
        processPendingEvents();
        if (ps2_vif1_stall::hasDeferredVif1Resume(&m_runtime.memory()))
        {
            const GuestThread *cur = currentThread();
            const bool inActiveIrq = cur != nullptr && !cur->invocations.empty() &&
                                     cur->invocations.back().kind == GuestInvocationKind::Interrupt;
            if (!inActiveIrq &&
                !hasPendingInterruptInvocation(m_pendingInvocations) &&
                !ps2MemoryHasPendingDmacOrIntcCompletions())
            {
                ps2_vif1_stall::setInInterruptHandler(&m_runtime.memory(), false);
                m_runtime.memory().processPendingTransfers();
                m_runtime.drainCompletedDmacHandlers(m_rdram);
            }
        }
        if (m_perfDiag)
        {
            m_diagTopNanos += static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - topStart).count());
        }
        if (m_stopRequested.load(std::memory_order_acquire))
        {
            break;
        }

        if (m_currentThreadId != 0 && !m_pendingInvocations.empty() &&
            m_pendingInvocations.front().detached && currentThread()->invocations.empty() &&
            (currentThread()->activeContext().cop0_status & 0x10000u) != 0u)
        {
            enqueueReady(*currentThread(), true);
            m_currentThreadId = 0;
        }

        if (m_currentThreadId == 0)
        {
            // Detached completions must run on a private invocation thread;
            // running one in a ready guest thread would overwrite its v0.
            const bool detached = !m_pendingInvocations.empty() && m_pendingInvocations.front().detached;
            GuestThread *next = detached ? nullptr : selectReady();
            if (!next && m_pendingInvocations.empty())
            {
                if (m_runtime.hasPendingIopRpc())
                {
                    // Keep IOP timers, DMA and RPC handlers moving even when
                    // every EE thread is waiting for an external result.
                    accountCycles(1024u);
                    SchedulerDeadlineCacheEntry *const batchCache = deadlineCacheFor(this);
                    if (batchCache->pendingIopEeCycles > 0u)
                    {
                        const uint64_t flushIop = batchCache->pendingIopEeCycles;
                        batchCache->pendingIopEeCycles = 0u;
                        m_runtime.advanceIopEeCycles(flushIop);
                    }
                    continue;
                }
                copyMainContextToRuntime();
                publishIdleDebugContext();
                publishSnapshot();
                const auto waitEvStart = m_perfDiag ? std::chrono::steady_clock::now()
                                                    : std::chrono::steady_clock::time_point{};
                waitForEvent();
                if (m_perfDiag)
                {
                    m_diagWaitEventNanos += static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - waitEvStart).count());
                    ++m_diagWaitEventCount;
                }
                continue;
            }
            if (next)
            {
                makeRunning(*next);
            }
            else
            {
                GuestThread *owner = &acquireInvocationThread();
                GuestInvocation invocation = std::move(m_pendingInvocations.front());
                m_pendingInvocations.pop_front();
                owner->status = EeThreadStatus::Running;
                m_currentThreadId = owner->id;
                renewTimeSlice();
                if (invocation.detached)
                {
                    owner->context = invocation.context;
                }
                if (getRegU32(&invocation.context, 29) == 0u)
                {
                    SET_GPR_U32(&invocation.context, 29, invocationStackTop());
                }
                owner->invocations.push_back(std::move(invocation));
            }
        }

        GuestThread *running = currentThread();
        assert(running != nullptr);
        if (running->resumeCompletion)
        {
            auto completion = std::move(running->resumeCompletion);
            running->resumeCompletion = {};
            R5900Context &resumeCtx = running->activeContext();
            applySharedVu0(resumeCtx);
            try
            {
                completion(resumeCtx);
                if (GuestThread *cur = currentThread(); cur == running)
                {
                    captureSharedVu0(cur->activeContext());
                }
            }
            catch (const EeDispatcherTransfer &)
            {
            }
            if (m_currentThreadId == 0)
            {
                continue;
            }
        }
        R5900Context &context = running->activeContext();
        if (m_debugPublishCountdown == 0u)
        {
            copyMainContextToRuntime();
            publishSnapshot();
            m_debugPublishCountdown = kDebugPublishDispatchInterval - 1u;
            publishDebugContext(context);
        }
        else
        {
            --m_debugPublishCountdown;
            if ((m_debugPublishCountdown & 63u) == 0u)
            {
                publishDebugContext(context);
            }
        }

        if (context.pc == 0u)
        {
            if (!running->invocations.empty())
            {
                GuestInvocation completed = std::move(running->invocations.back());
                running->invocations.pop_back();
                releaseInvocationStackSlot(this, m_invocationStackTops, running->id, running->invocations.size());
                if (completed.onComplete)
                {
                    R5900Context &parentCtx = running->activeContext();
                    applySharedVu0(parentCtx);
                    try
                    {
                        completed.onComplete(completed.context, parentCtx);
                        if (GuestThread *cur = currentThread(); cur == running)
                        {
                            captureSharedVu0(cur->activeContext());
                        }
                    }
                    catch (const EeDispatcherTransfer &)
                    {
                    }
                }
                if (completed.kind == GuestInvocationKind::Interrupt)
                {
                    const bool stillInIrq = !running->invocations.empty() &&
                                            running->invocations.back().kind == GuestInvocationKind::Interrupt;
                    ps2_vif1_stall::setInInterruptHandler(&m_runtime.memory(), stillInIrq);
                    if (!stillInIrq &&
                        !ps2MemoryHasPendingDmacOrIntcCompletions() &&
                        !hasPendingInterruptInvocation(m_pendingInvocations))
                    {
                        m_runtime.memory().processPendingTransfers();
                    }
                }
                continue;
            }
            makeDormant(*running);
            m_currentThreadId = 0;
            copyMainContextToRuntime();
            publishIdleDebugContext();
            publishSnapshot();
            continue;
        }

        if (!m_pendingInvocations.empty() && !m_pendingInvocations.front().detached &&
            running->invocations.empty() && (context.cop0_status & 0x10000u) != 0u)
        {
            GuestInvocation invocation = std::move(m_pendingInvocations.front());
            m_pendingInvocations.pop_front();
            if (getRegU32(&invocation.context, 29) == 0u)
            {
                SET_GPR_U32(&invocation.context, 29, invocationStackTop());
            }
            running->invocations.push_back(std::move(invocation));
            continue;
        }

        if (!m_runtime.hasFunction(context.pc))
        {
            if (!running->invocations.empty())
            {
                context.pc = 0u;
            }
            else
            {
                m_runtime.reportMissingFunction(m_rdram,
                                                &context,
                                                context.pc,
                                                context.pc,
                                                PS2Runtime::GuestBranchKind::DirectJump,
                                                "EE scheduler");
                makeDormant(*running);
                m_currentThreadId = 0;
            }
            continue;
        }
        PS2Runtime::RecompiledFunction function = m_runtime.lookupFunction(context.pc);

        if (checkpointDue(kGuestDispatchCycles))
        {
            continue;
        }

        const bool perfDiag = m_perfDiag;
        const uint32_t perfPc = context.pc;
        const uint64_t perfCycleBefore = perfDiag ? m_eeCycle : 0u;
        const auto perfStart = perfDiag ? std::chrono::steady_clock::now()
                                        : std::chrono::steady_clock::time_point{};
        applySharedVu0(context);
        try
        {
            m_insideInterrupt = !running->invocations.empty() &&
                                running->invocations.back().kind == GuestInvocationKind::Interrupt;
            ps2_vif1_stall::setInInterruptHandler(&m_runtime.memory(), m_insideInterrupt);
            m_guestExecuting.store(true, std::memory_order_release);
            function(m_rdram, &context, &m_runtime);
            captureSharedVu0(context);
            m_guestExecuting.store(false, std::memory_order_release);
            m_insideInterrupt = false;
            ps2_vif1_stall::setInInterruptHandler(&m_runtime.memory(), false);
        }
        catch (const EeDispatcherTransfer &)
        {
            m_guestExecuting.store(false, std::memory_order_release);
            m_insideInterrupt = false;
            ps2_vif1_stall::setInInterruptHandler(&m_runtime.memory(), false);
        }
        catch (...)
        {
            ps2_vif1_stall::setInInterruptHandler(&m_runtime.memory(), false);
            m_guestExecuting.store(false, std::memory_order_release);
            m_running.store(false, std::memory_order_release);
            publishSnapshot();
            throw;
        }

        if (perfDiag)
        {
            struct PerfEntry { uint64_t nanos = 0u; uint64_t calls = 0u; };
            struct PerfWindow
            {
                std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
                uint64_t nanos = 0u;
                uint64_t calls = 0u;
                uint64_t guestCycles = 0u;
                uint64_t windowStartCycle = 0u;
                uint64_t windowStartVsync = 0u;
                bool initialized = false;
                std::unordered_map<uint32_t, PerfEntry> byPc;
            };
            static thread_local PerfWindow perf{};
            if (!perf.initialized)
            {
                perf.windowStartCycle = perfCycleBefore;
                perf.windowStartVsync = m_vsyncTick;
                perf.initialized = true;
            }
            const auto now = std::chrono::steady_clock::now();
            const uint64_t nanos = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(now - perfStart).count());
            perf.nanos += nanos;
            perf.guestCycles += (m_eeCycle - perfCycleBefore);
            ++perf.calls;
            PerfEntry &entry = perf.byPc[perfPc];
            entry.nanos += nanos;
            ++entry.calls;
            const auto windowMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - perf.started).count();
            if (windowMs >= 5000)
            {
                uint32_t hotPc = 0u;
                uint32_t hot2Pc = 0u;
                uint32_t hot3Pc = 0u;
                PerfEntry hot{};
                PerfEntry hot2{};
                PerfEntry hot3{};
                for (const auto &[pc, candidate] : perf.byPc)
                {
                    if (candidate.nanos > hot.nanos)
                    {
                        hot3Pc = hot2Pc;
                        hot3 = hot2;
                        hot2Pc = hotPc;
                        hot2 = hot;
                        hotPc = pc;
                        hot = candidate;
                    }
                    else if (candidate.nanos > hot2.nanos)
                    {
                        hot3Pc = hot2Pc;
                        hot3 = hot2;
                        hot2Pc = pc;
                        hot2 = candidate;
                    }
                    else if (candidate.nanos > hot3.nanos)
                    {
                        hot3Pc = pc;
                        hot3 = candidate;
                    }
                }
                std::cerr << "[GT3-EE-PERF] window_ms=" << windowMs
                          << " guest_ms=" << (static_cast<double>(perf.nanos) / 1000000.0)
                          << " top_ms=" << (static_cast<double>(m_diagTopNanos) / 1000000.0)
                          << " wait_ev_ms=" << (static_cast<double>(m_diagWaitEventNanos) / 1000000.0)
                          << " wait_ev_cnt=" << m_diagWaitEventCount
                          << " pacing_ms=" << (static_cast<double>(m_diagPacingWaitNanos) / 1000000.0)
                          << " pacing_cnt=" << m_diagPacingWaitCount
                          << " vblank_defer=" << m_diagVblankDeferCount
                          << " catchup_cyc=" << m_diagCatchupCycles
                          << " guest_cyc=" << perf.guestCycles
                          << " total_cyc=" << (m_eeCycle - perf.windowStartCycle)
                          << " vsync_delta=" << (m_vsyncTick - perf.windowStartVsync)
                          << " calls=" << perf.calls
                          << " hot_pc=0x" << std::hex << hotPc << std::dec
                          << " hot_ms=" << (static_cast<double>(hot.nanos) / 1000000.0)
                          << " hot_calls=" << hot.calls
                          << " hot2_pc=0x" << std::hex << hot2Pc << std::dec
                          << " hot2_ms=" << (static_cast<double>(hot2.nanos) / 1000000.0)
                          << " hot2_calls=" << hot2.calls
                          << " hot3_pc=0x" << std::hex << hot3Pc << std::dec
                          << " hot3_ms=" << (static_cast<double>(hot3.nanos) / 1000000.0)
                          << " hot3_calls=" << hot3.calls << '\n';
                m_diagTopNanos = 0u;
                m_diagWaitEventNanos = 0u;
                m_diagWaitEventCount = 0u;
                m_diagPacingWaitNanos = 0u;
                m_diagPacingWaitCount = 0u;
                m_diagVblankDeferCount = 0u;
                m_diagCatchupCycles = 0u;
                perf = PerfWindow{};
                perf.windowStartCycle = m_eeCycle;
                perf.windowStartVsync = m_vsyncTick;
                perf.initialized = true;
            }
        }

        processPendingEvents();
        if (m_rescheduleRequested && m_currentThreadId != 0)
        {
            GuestThread *preempted = currentThread();
            assert(preempted != nullptr);
            if ((preempted->activeContext().cop0_status & 0x10000u) != 0u)
            {
                enqueueReady(*preempted, !m_timeSliceExpired);
                m_currentThreadId = 0;
                m_rescheduleRequested = false;
                m_timeSliceExpired = false;
            }
        }
    }

    m_guestExecuting.store(false, std::memory_order_release);
    m_running.store(false, std::memory_order_release);
    if (std::getenv("GT3_TEST_RDRAM_DUMP"))
    {
        for (const auto &[id, item] : m_threads)
        {
            const auto &ctx = item.context;
            std::cerr << "[GT3-EE-REGS] id=" << id << std::hex
                      << " sp=0x" << getRegU32(&ctx, 29) << " ra=0x" << getRegU32(&ctx, 31);
            for (unsigned reg = 4u; reg <= 7u; ++reg)
                std::cerr << " a" << (reg - 4u) << "=0x" << getRegU32(&ctx, reg);
            for (unsigned reg = 16u; reg <= 23u; ++reg)
                std::cerr << " s" << (reg - 16u) << "=0x" << getRegU32(&ctx, reg);
            std::cerr << std::dec << std::endl;
        }
    }
    copyMainContextToRuntime();
    publishSnapshot();
}

void EeScheduler::requestStop()
{
    m_stopRequested.store(true, std::memory_order_release);
    m_checkpointPending.store(true, std::memory_order_release);
    m_eventCv.notify_all();
}

void EeScheduler::postEvent(EeEvent event)
{
    if (event.type == EeEventType::Stop)
    {
        requestStop();
        return;
    }

    {
        std::lock_guard lock(m_eventMutex);
        m_events.push_back(event);
        m_checkpointPending.store(true, std::memory_order_release);
    }
    m_eventCv.notify_one();
}

bool EeScheduler::checkpointDue(uint32_t cycles) noexcept
{
    accountCycles(cycles);

    if (m_checkpointPending.load(std::memory_order_acquire) ||
        m_stopRequested.load(std::memory_order_acquire))
    {
        return true;
    }

    const uint64_t nextEventCycle = m_nextDeadlineCycle.load(std::memory_order_acquire);
    if (nextEventCycle != 0u && m_eeCycle >= nextEventCycle)
    {
        m_checkpointPending.store(true, std::memory_order_release);
        return true;
    }

    if (m_compatTimeSlicing && m_eeCycle >= m_sliceEndCycle)
    {
        GuestThread *running = currentThread();
        if (running != nullptr &&
            (running->activeContext().cop0_status & 0x10000u) != 0u &&
            hasReadyAtOrAbovePriority(running->currentPriority))
        {
            m_rescheduleRequested = true;
            m_timeSliceExpired = true;
            return true;
        }
        renewTimeSlice();
    }

    return false;
}

void EeScheduler::accountCycles(uint32_t cycles) noexcept
{
    const uint64_t elapsed = std::max<uint64_t>(1u, cycles);
    m_eeCycle += elapsed;
    m_pendingEeTimerInterrupts |= m_runtime.memory().advanceEeTimers(elapsed);
    SchedulerDeadlineCacheEntry *const batchCache = deadlineCacheFor(this);
    const uint64_t accumulatedIop = batchCache->pendingIopEeCycles + elapsed;
    if (accumulatedIop >= 128u &&
        accumulatedIop >= (m_runtime.hasPendingIopRpc() ? 128u : 1024u))
    {
        batchCache->pendingIopEeCycles = 0u;
        m_runtime.advanceIopEeCycles(accumulatedIop);
    }
    else
    {
        batchCache->pendingIopEeCycles = accumulatedIop;
    }
    if (m_pendingEeTimerInterrupts != 0u)
    {
        m_checkpointPending.store(true, std::memory_order_release);
    }
}

bool EeScheduler::isExecutingGuest() const noexcept
{
    return m_guestExecuting.load(std::memory_order_acquire);
}

void EeScheduler::setupCurrentThread(uint32_t stack, uint32_t stackSize, uint32_t gp)
{
    assertExecutor();
    GuestThread *target = currentThread();
    if (!target)
    {
        return;
    }

    target->stack = stack;
    target->stackSize = stackSize;
    target->gp = gp;
    publishSnapshot();
}

int EeScheduler::createThread(const EeThreadCreateParams &params)
{
    assertExecutor();
    if (params.priority < 1 || params.priority >= kPriorityCount)
    {
        return KE_ILLEGAL_PRIORITY;
    }

    const int id = allocateThreadId();
    if (id == 0)
    {
        return KE_ERROR;
    }

    GuestThread thread{};
    thread.id = id;
    thread.entry = params.entry;
    thread.stack = params.stack;
    thread.stackSize = params.stackSize;
    thread.gp = params.gp;
    thread.attr = params.attr;
    thread.option = params.option;
    thread.initialPriority = params.priority;
    thread.currentPriority = params.priority;
    thread.status = EeThreadStatus::Dormant;
    m_threads.emplace(id, std::move(thread));
    publishSnapshot();
    return id;
}

int EeScheduler::deleteThread(int id, uint32_t &ownedStack)
{
    assertExecutor();
    ownedStack = 0;
    if (id <= kMainThreadId)
    {
        return KE_ILLEGAL_THID;
    }
    auto it = m_threads.find(id);
    if (it == m_threads.end())
    {
        return KE_UNKNOWN_THID;
    }
    if (it->second.status != EeThreadStatus::Dormant)
    {
        return KE_NOT_DORMANT;
    }
    if (it->second.ownsStack)
    {
        ownedStack = it->second.stack;
    }
    m_threads.erase(it);
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::startThread(int id, uint32_t arg, const R5900Context &caller, bool interruptSafe)
{
    assertExecutor();
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->status != EeThreadStatus::Dormant)
    {
        return KE_NOT_DORMANT;
    }

    if (const GuestThread *cur = currentThread(); cur != nullptr && &caller == &cur->activeContext())
    {
        captureSharedVu0(caller);
    }
    target->context = R5900Context{};
    // EE threads share one physical COP2/VU0 unit (including the VF00/VI00 hardware constants).
    applySharedVu0(target->context);
    target->context.pc = target->entry;
    target->arg = arg;
    target->suspendCount = 0;
    target->wakeupCount = 0;
    target->wait = {};
    SET_GPR_U32(&target->context, 4, arg);
    SET_GPR_U32(&target->context, 28, target->gp != 0u ? target->gp : getRegU32(&caller, 28));
    const uint32_t stackTop = target->stack != 0u
                                  ? (target->stack + target->stackSize) & ~0xFu
                                  : getRegU32(&caller, 29);
    SET_GPR_U32(&target->context, 29, stackTop);
    SET_GPR_U32(&target->context, 31, 0u);
    enqueueReady(*target);
    requestPreemptionIfHigher(*target, interruptSafe);
    publishSnapshot();
    // EE StartThread returns the started thread ID (the IOP API returns zero).
    return id;
}

[[noreturn]] void EeScheduler::exitCurrent(bool deleteThreadRecord)
{
    assertExecutor();
    GuestThread *exiting = currentThread();
    assert(exiting != nullptr);
    captureSharedVu0FromCurrent();
    const int id = exiting->id;
    const uint32_t ownedStack = deleteThreadRecord && exiting->ownsStack ? exiting->stack : 0u;
    makeDormant(*exiting);
    m_currentThreadId = 0;
    if (deleteThreadRecord && id != kMainThreadId)
    {
        m_threads.erase(id);
    }
    if (ownedStack != 0u)
    {
        m_runtime.guestFree(ownedStack);
    }
    publishSnapshot();
    throw EeDispatcherTransfer{};
}

int EeScheduler::terminateThread(int id, uint32_t &ownedStack, bool interruptSafe)
{
    assertExecutor();
    ownedStack = 0;
    if (id == 0 || id == m_currentThreadId)
    {
        return KE_ILLEGAL_THID;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->status == EeThreadStatus::Dormant)
    {
        return KE_DORMANT;
    }
    if (target->ownsStack)
    {
        ownedStack = target->stack;
        target->ownsStack = false;
    }
    makeDormant(*target);
    (void)interruptSafe;
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::suspendThread(int id, bool interruptSafe)
{
    assertExecutor();
    if (id == 0)
    {
        id = m_currentThreadId;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->status == EeThreadStatus::Dormant)
    {
        return KE_DORMANT;
    }

    ++target->suspendCount;
    switch (target->status)
    {
    case EeThreadStatus::Running:
        target->status = EeThreadStatus::Suspended;
        m_currentThreadId = 0;
        m_rescheduleRequested = true;
        break;
    case EeThreadStatus::Ready:
        removeReady(*target);
        target->status = EeThreadStatus::Suspended;
        break;
    case EeThreadStatus::Waiting:
        target->status = EeThreadStatus::WaitingSuspended;
        break;
    case EeThreadStatus::WaitingSuspended:
    case EeThreadStatus::Suspended:
        break;
    case EeThreadStatus::Dormant:
        break;
    }
    if (interruptSafe && m_insideInterrupt)
    {
        m_rescheduleRequested = true;
    }
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::resumeThread(int id, bool interruptSafe)
{
    assertExecutor();
    if (id == 0)
    {
        return KE_ILLEGAL_THID;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->suspendCount == 0)
    {
        return KE_NOT_SUSPEND;
    }
    --target->suspendCount;
    if (target->suspendCount != 0)
    {
        return KE_OK;
    }
    if (target->status == EeThreadStatus::WaitingSuspended)
    {
        target->status = EeThreadStatus::Waiting;
    }
    else if (target->status == EeThreadStatus::Suspended)
    {
        enqueueReady(*target);
        requestPreemptionIfHigher(*target, interruptSafe);
    }
    publishSnapshot();
    return KE_OK;
}

void EeScheduler::sleepCurrent()
{
    assertExecutor();
    GuestThread *self = currentThread();
    assert(self != nullptr);
    if (self->wakeupCount != 0u)
    {
        --self->wakeupCount;
        setReturnS32(&self->activeContext(), KE_OK);
        return;
    }
    blockCurrent(EeWaitState{EeWaitReason::Sleep, std::monostate{}});
}

int EeScheduler::wakeupThread(int id, bool interruptSafe)
{
    assertExecutor();
    static const bool traceWakeup = std::getenv("GT3_TRACE_WAKEUP") != nullptr;
    if (traceWakeup)
    {
        static uint64_t count = 0u;
        ++count;
        if (count <= 64u || count % 1000u == 0u || id == m_currentThreadId)
            std::cerr << "[GT3-WAKEUP] n=" << count << " caller=" << m_currentThreadId
                      << " target=" << id << " irqSafe=" << interruptSafe
                      << " inIrq=" << m_insideInterrupt << std::endl;
    }
    if (id == 0 || (!interruptSafe && !m_insideInterrupt && id == m_currentThreadId))
    {
        return KE_ILLEGAL_THID;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->status == EeThreadStatus::Dormant)
    {
        return KE_DORMANT;
    }
    if ((target->status == EeThreadStatus::Waiting || target->status == EeThreadStatus::WaitingSuspended) &&
        target->wait.reason == EeWaitReason::Sleep)
    {
        makeReady(*target, KE_OK, interruptSafe);
    }
    else
    {
        ++target->wakeupCount;
    }
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::cancelWakeup(int id)
{
    assertExecutor();
    if (id == 0)
    {
        id = m_currentThreadId;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    const int old = static_cast<int>(target->wakeupCount);
    target->wakeupCount = 0;
    publishSnapshot();
    return old;
}

int EeScheduler::changePriority(int id, int priority, bool interruptSafe, int &oldPriority)
{
    assertExecutor();
    if (priority < 1 || priority >= kPriorityCount)
    {
        return KE_ILLEGAL_PRIORITY;
    }
    if (id == 0)
    {
        id = m_currentThreadId;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    oldPriority = target->currentPriority;
    if (target->status == EeThreadStatus::Ready)
    {
        removeReady(*target);
        target->currentPriority = priority;
        enqueueReady(*target);
        requestPreemptionIfHigher(*target, interruptSafe);
    }
    else
    {
        target->currentPriority = priority;
        if (target->status == EeThreadStatus::Running)
        {
            if (target->id == 9 && oldPriority == 7 && priority == 1 && m_rdram != nullptr)
            {
                bool hasLowerReady = false;
                for (int p = 8; p < kPriorityCount; ++p)
                {
                    if (!m_readyQueues[p].empty())
                    {
                        hasLowerReady = true;
                        break;
                    }
                }
                if (hasLowerReady)
                {
                    if (m_perfDiag) { ++m_diagVblankDeferCount; }
                    uint64_t currVb = 0, prevVb = 0;
                    std::memcpy(&currVb, m_rdram + 0x4A8380u, sizeof(uint64_t));
                    std::memcpy(&prevVb, m_rdram + 0x4A8388u, sizeof(uint64_t));
                    if (currVb > prevVb)
                    {
                        std::memcpy(m_rdram + 0x4A8388u, &currVb, sizeof(uint64_t));
                    }
                    std::lock_guard lock(m_eventMutex);
                    const uint64_t minCycle = m_eeCycle + (kVBlankPeriodCycles / 2u);
                    const auto minHost = std::chrono::steady_clock::now() + std::chrono::milliseconds(5);
                    for (ScheduledEvent &ev : m_deadlines)
                    {
                        if (ev.event.type == EeEventType::VBlankStart)
                        {
                            if (ev.deadlineCycle < minCycle)
                            {
                                ev.deadlineCycle = minCycle;
                            }
                            if (ev.hostDeadline < minHost)
                            {
                                ev.hostDeadline = minHost;
                            }
                        }
                    }
                    updateNextDeadline();
                }
            }
            for (int p = 0; p < target->currentPriority; ++p)
            {
                if (!m_readyQueues[p].empty())
                {
                    m_rescheduleRequested = true;
                    if (interruptSafe || m_insideInterrupt) { m_checkpointPending.store(true, std::memory_order_release); }
                    break;
                }
            }
        }
    }
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::rotateReadyQueue(int priority, bool interruptSafe)
{
    assertExecutor();
    if (priority == 0)
    {
        const GuestThread *self = currentThread();
        priority = self ? self->currentPriority : 0;
    }
    if (priority < 0 || priority >= kPriorityCount)
    {
        return KE_ILLEGAL_PRIORITY;
    }

    GuestThread *self = currentThread();
    if (self && self->currentPriority == priority)
    {
        if (interruptSafe || m_insideInterrupt)
        {
            m_rescheduleRequested = true;
            m_timeSliceExpired = true;
            m_checkpointPending.store(true, std::memory_order_release);
        }
        else
        {
            enqueueReady(*self);
            m_currentThreadId = 0;
            m_rescheduleRequested = true;
        }
    }
    else
    {
        auto &queue = m_readyQueues[priority];
        if (queue.size() > 1u)
        {
            const int head = queue.front();
            queue.pop_front();
            queue.push_back(head);
        }
    }
    (void)interruptSafe;
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::releaseWait(int id, bool interruptSafe)
{
    assertExecutor();
    if (id == 0)
    {
        return KE_ILLEGAL_THID;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->status != EeThreadStatus::Waiting && target->status != EeThreadStatus::WaitingSuspended)
    {
        return KE_NOT_WAIT;
    }
    removeFromWaitObject(*target);
    makeReady(*target, KE_RELEASE_WAIT, interruptSafe);
    publishSnapshot();
    return KE_OK;
}

void EeScheduler::transferIfRequested(bool interruptSafe)
{
    assertExecutor();
    if (((interruptSafe || m_insideInterrupt) && m_currentThreadId != 0) || !m_rescheduleRequested)
    {
        return;
    }
    if (m_currentThreadId != 0)
    {
        GuestThread *self = currentThread();
        assert(self != nullptr);
        if ((self->activeContext().cop0_status & 0x10000u) == 0u)
        {
            return;
        }
        captureSharedVu0FromCurrent();
        enqueueReady(*self, true);
        m_currentThreadId = 0;
    }
    m_rescheduleRequested = false;
    publishSnapshot();
    throw EeDispatcherTransfer{};
}

int EeScheduler::createSemaphore(int initCount, int maxCount, uint32_t attr, uint32_t option)
{
    assertExecutor();
    if (maxCount <= 0 || initCount < 0 || initCount > maxCount)
    {
        return KE_ERROR;
    }
    const int id = allocatePositiveId(m_nextSemaphoreId, m_semaphores);
    if (id == 0)
    {
        return KE_ERROR;
    }
    EeSemaphore semaphore{};
    semaphore.id = id;
    semaphore.count = initCount;
    semaphore.maxCount = maxCount;
    semaphore.initCount = initCount;
    semaphore.attr = attr;
    semaphore.option = option;
    static const bool traceSema41 = (std::getenv("GT3_TRACE_SEMA41") != nullptr);
    if (traceSema41 && (id == 41 || maxCount == 2))
    {
        std::cerr << "[SEMA-CREATE] id=" << id << " init=" << initCount
                  << " max=" << maxCount << " attr=" << attr << " opt=" << option << std::endl;
    }
    m_semaphores.emplace(id, std::move(semaphore));
    publishSnapshot();
    return id;
}

int EeScheduler::deleteSemaphore(int id, bool interruptSafe)
{
    assertExecutor();
    auto it = m_semaphores.find(id);
    if (it == m_semaphores.end())
    {
        return KE_UNKNOWN_SEMID;
    }
    std::deque<int> waiters = std::move(it->second.waiters);
    m_semaphores.erase(it);
    for (const int threadId : waiters)
    {
        if (GuestThread *waiter = thread(threadId))
        {
            makeReady(*waiter, KE_WAIT_DELETE, interruptSafe);
        }
    }
    publishSnapshot();
    return id;
}

int EeScheduler::signalSemaphore(int id, bool interruptSafe)
{
    assertExecutor();
    EeSemaphore *object = semaphore(id);
    if (!object)
    {
        return KE_UNKNOWN_SEMID;
    }
    static const bool traceSema41 = (std::getenv("GT3_TRACE_SEMA41") != nullptr);
    if (traceSema41 && id == 41)
    {
        std::cerr << "[SEMA-41] signal count_before=" << object->count
                  << " waiters=" << object->waiters.size() << std::endl;
    }
    if (!object->waiters.empty())
    {
        const int waiterId = object->waiters.front();
        object->waiters.pop_front();
        GuestThread *waiter = thread(waiterId);
        assert(waiter != nullptr);
        makeReady(*waiter, id, interruptSafe);
        publishSnapshot();
        return id;
    }
    if (object->count == object->maxCount)
    {
        return KE_SEMA_OVF;
    }
    ++object->count;
    publishSnapshot();
    return id;
}

int EeScheduler::pollSemaphore(int id)
{
    assertExecutor();
    EeSemaphore *object = semaphore(id);
    if (!object)
    {
        return KE_UNKNOWN_SEMID;
    }
    if (object->count == 0)
    {
        return KE_SEMA_ZERO;
    }
    --object->count;
    publishSnapshot();
    return id;
}

void EeScheduler::waitSemaphore(int id)
{
    assertExecutor();
    EeSemaphore *object = semaphore(id);
    if (!object)
    {
        GuestThread *self = currentThread();
        assert(self != nullptr);
        setReturnS32(&self->activeContext(), KE_UNKNOWN_SEMID);
        return;
    }
    static const bool traceSema41 = (std::getenv("GT3_TRACE_SEMA41") != nullptr);
    if (traceSema41 && id == 41)
    {
        GuestThread *self = currentThread();
        std::cerr << "[SEMA-41] wait thread=" << (self ? self->id : 0)
                  << " count_before=" << object->count
                  << " waiters=" << object->waiters.size() << std::endl;
    }
    if (object->count != 0)
    {
        --object->count;
        GuestThread *self = currentThread();
        assert(self != nullptr);
        setReturnS32(&self->activeContext(), id);
        publishSnapshot();
        return;
    }
    GuestThread *self = currentThread();
    assert(self != nullptr);
    object->waiters.push_back(self->id);
    blockCurrent(EeWaitState{EeWaitReason::Semaphore, EeSemaphoreWait{id}});
}

int EeScheduler::createEventFlag(uint32_t initialBits, uint32_t attr, uint32_t option)
{
    assertExecutor();
    const int id = allocatePositiveId(m_nextEventFlagId, m_eventFlags);
    if (id == 0)
    {
        return KE_ERROR;
    }
    EeEventFlag flag{};
    flag.id = id;
    flag.attr = attr;
    flag.option = option;
    flag.initBits = initialBits;
    flag.bits = initialBits;
    m_eventFlags.emplace(id, std::move(flag));
    publishSnapshot();
    return id;
}

int EeScheduler::deleteEventFlag(int id, bool interruptSafe)
{
    assertExecutor();
    auto it = m_eventFlags.find(id);
    if (it == m_eventFlags.end())
    {
        return KE_UNKNOWN_EVFID;
    }
    std::deque<int> waiters = std::move(it->second.waiters);
    m_eventFlags.erase(it);
    for (const int threadId : waiters)
    {
        if (GuestThread *waiter = thread(threadId))
        {
            makeReady(*waiter, KE_WAIT_DELETE, interruptSafe);
        }
    }
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::setEventFlag(int id, uint32_t bits, bool interruptSafe)
{
    assertExecutor();
    EeEventFlag *flag = eventFlag(id);
    if (!flag)
    {
        return KE_UNKNOWN_EVFID;
    }
    flag->bits |= bits;
    finishEventWaiters(*flag, interruptSafe);
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::clearEventFlag(int id, uint32_t mask)
{
    assertExecutor();
    EeEventFlag *flag = eventFlag(id);
    if (!flag)
    {
        return KE_UNKNOWN_EVFID;
    }
    flag->bits &= mask;
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::pollEventFlag(int id, uint32_t bits, uint32_t mode, uint32_t &observedBits)
{
    assertExecutor();
    EeEventFlag *flag = eventFlag(id);
    if (!flag)
    {
        return KE_UNKNOWN_EVFID;
    }
    if (!eventCondition(flag->bits, bits, mode))
    {
        return KE_EVF_COND;
    }
    observedBits = flag->bits;
    if ((mode & WEF_CLEAR_ALL) != 0u)
    {
        flag->bits = 0;
    }
    else if ((mode & WEF_CLEAR) != 0u)
    {
        flag->bits &= ~bits;
    }
    publishSnapshot();
    return KE_OK;
}

void EeScheduler::waitEventFlag(int id, uint32_t bits, uint32_t mode, uint32_t resultAddress)
{
    assertExecutor();
    EeEventFlag *flag = eventFlag(id);
    GuestThread *self = currentThread();
    assert(self != nullptr);
    if (!flag)
    {
        setReturnS32(&self->activeContext(), KE_UNKNOWN_EVFID);
        return;
    }
    if (eventCondition(flag->bits, bits, mode))
    {
        const uint32_t observed = flag->bits;
        writeGuestU32(resultAddress, observed);
        if ((mode & WEF_CLEAR_ALL) != 0u)
        {
            flag->bits = 0;
        }
        else if ((mode & WEF_CLEAR) != 0u)
        {
            flag->bits &= ~bits;
        }
        setReturnS32(&self->activeContext(), KE_OK);
        publishSnapshot();
        return;
    }
    flag->waiters.push_back(self->id);
    blockCurrent(EeWaitState{EeWaitReason::EventFlag,
                             EeEventFlagWait{id, bits, mode, resultAddress}});
}

int EeScheduler::setAlarm(uint16_t ticks,
                          uint32_t handler,
                          uint32_t argument,
                          uint32_t gp,
                          uint32_t sp)
{
    assertExecutor();
    if (handler == 0u || !m_runtime.hasFunction(handler))
    {
        return KE_ERROR;
    }
    const int id = allocatePositiveId(m_nextAlarmId, m_alarms);
    if (id == 0)
    {
        return KE_ERROR;
    }
    m_alarms.emplace(id, EeAlarm{id, ticks, handler, argument, gp, sp});
    const uint64_t tickCount = ticks == 0u ? 1u : static_cast<uint64_t>(ticks);
    scheduleEvent(m_eeCycle + tickCount * kAlarmTickCycles,
                  std::chrono::steady_clock::now() + std::chrono::microseconds(tickCount * kAlarmTickMicroseconds),
                  EeEvent{EeEventType::Alarm, static_cast<uint32_t>(id), 0});
    return id;
}

int EeScheduler::cancelAlarm(int id)
{
    assertExecutor();
    if (m_alarms.erase(id) == 0u)
    {
        return KE_ERROR;
    }
    {
        std::lock_guard lock(m_eventMutex);
        std::erase_if(m_deadlines, [id](const ScheduledEvent &scheduled)
                      { return scheduled.event.type == EeEventType::Alarm &&
                               scheduled.event.id == static_cast<uint32_t>(id); });
        updateNextDeadline();
    }
    return KE_OK;
}

void EeScheduler::queueInvocation(GuestInvocation invocation)
{
    assertExecutor();
    invocation.sequence = ++m_invocationSequence;
    m_pendingInvocations.push_back(std::move(invocation));
    m_checkpointPending.store(true, std::memory_order_release);
}

[[noreturn]] void EeScheduler::invokeCurrent(GuestInvocation invocation)
{
    assertExecutor();
    GuestThread *owner = currentThread();
    assert(owner != nullptr);
    captureSharedVu0FromCurrent();
    if (getRegU32(&invocation.context, 29) == 0u)
    {
        SET_GPR_U32(&invocation.context, 29, invocationStackTop());
    }
    invocation.sequence = ++m_invocationSequence;
    owner->invocations.push_back(std::move(invocation));
    publishSnapshot();
    throw EeDispatcherTransfer{};
}

[[noreturn]] void EeScheduler::invokeCurrentSequence(std::vector<GuestInvocation> invocations)
{
    assertExecutor();
    GuestThread *owner = currentThread();
    assert(owner != nullptr);
    assert(!invocations.empty());
    captureSharedVu0FromCurrent();
    for (auto it = invocations.rbegin(); it != invocations.rend(); ++it)
    {
        if (getRegU32(&it->context, 29) == 0u)
        {
            SET_GPR_U32(&it->context, 29, invocationStackTop());
        }
        it->sequence = ++m_invocationSequence;
        owner->invocations.push_back(std::move(*it));
    }
    publishSnapshot();
    throw EeDispatcherTransfer{};
}

bool EeScheduler::hasInvocation(GuestInvocationKind kind, uint64_t tag) const
{
    const GuestThread *owner = currentThread();
    if (!owner)
    {
        return false;
    }
    return std::any_of(owner->invocations.begin(), owner->invocations.end(),
                       [kind, tag](const GuestInvocation &invocation)
                       {
                           return invocation.kind == kind && invocation.tag == tag;
                       });
}

uint32_t EeScheduler::invocationStackTop()
{
    assertExecutor();
    const GuestThread *owner = currentThread();
    if (!owner)
    {
        throw std::logic_error("EE invocation stack requested without a current guest context");
    }
    const size_t depth = owner ? owner->invocations.size() : 0u;
    const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(owner->id)) << 32u) |
                         static_cast<uint32_t>(depth);
    const auto existing = m_invocationStackTops.find(key);
    if (existing != m_invocationStackTops.end())
    {
        return existing->second;
    }
    constexpr uint32_t kInvocationStackSize = 0x4000u;
    uint32_t top = acquireRecycledInvocationStack(this);
    if (top == 0u)
    {
        top = m_runtime.reserveAsyncCallbackStack(kInvocationStackSize, 16u);
    }
    if (top == 0u)
    {
        throw std::runtime_error("EE invocation stack space exhausted");
    }
    m_invocationStackTops.emplace(key, top);
    return top;
}

int EeScheduler::addIrqHandler(bool dmac,
                               uint32_t cause,
                               uint32_t handler,
                               bool append,
                               uint32_t argument,
                               uint32_t gp,
                               uint32_t sp)
{
    assertExecutor();
    auto &handlers = dmac ? m_dmacHandlers : m_intcHandlers;
    int &nextId = dmac ? m_nextDmacHandlerId : m_nextIntcHandlerId;
    const int id = allocatePositiveId(nextId, handlers);
    if (id == 0)
    {
        return KE_ERROR;
    }
    int &head = dmac ? m_dmacHeadOrder : m_intcHeadOrder;
    int &tail = dmac ? m_dmacTailOrder : m_intcTailOrder;
    handlers.emplace(id,
                     EeIrqHandler{id,
                                  cause,
                                  handler,
                                  argument,
                                  gp,
                                  sp,
                                  true,
                                  append ? ++tail : --head});
    return id;
}

int EeScheduler::removeIrqHandler(bool dmac, uint32_t cause, int id)
{
    assertExecutor();
    auto &handlers = dmac ? m_dmacHandlers : m_intcHandlers;
    auto it = handlers.find(id);
    if (it != handlers.end() && it->second.cause == cause)
    {
        handlers.erase(it);
    }
    return KE_OK;
}

int EeScheduler::setIrqHandlerEnabled(bool dmac, int id, bool enabled)
{
    assertExecutor();
    auto &handlers = dmac ? m_dmacHandlers : m_intcHandlers;
    auto it = handlers.find(id);
    if (it != handlers.end())
    {
        it->second.enabled = enabled;
    }
    return KE_OK;
}

int EeScheduler::setIrqCauseEnabled(bool dmac, uint32_t cause, bool enabled)
{
    assertExecutor();
    if (cause < 32u)
    {
        uint32_t &mask = dmac ? m_enabledDmacMask : m_enabledIntcMask;
        if (enabled)
        {
            mask |= 1u << cause;
        }
        else
        {
            mask &= ~(1u << cause);
        }
    }
    return KE_OK;
}

void EeScheduler::dispatchIrq(bool dmac, uint32_t cause)
{
    assertExecutor();
    uint32_t mask = dmac ? m_enabledDmacMask : m_enabledIntcMask;
    if (dmac)
    {
        const uint32_t dstat = m_runtime.memory().readIORegister(0x1000E010u);
        mask |= (dstat >> 16u) & 0x3FFu;
    }
    if (cause < 32u && (mask & (1u << cause)) == 0u)
    {
        return;
    }
    const auto &handlers = dmac ? m_dmacHandlers : m_intcHandlers;
    std::vector<EeIrqHandler> matching;
    for (const auto &[id, handler] : handlers)
    {
        (void)id;
        if (handler.enabled && handler.cause == cause && handler.handler != 0u &&
            m_runtime.hasFunction(handler.handler))
        {
            matching.push_back(handler);
        }
    }
    std::sort(matching.begin(), matching.end(), [](const EeIrqHandler &left, const EeIrqHandler &right)
              { return left.order < right.order; });
    static const bool traceIpu = (std::getenv("GT3_TRACE_IPU") != nullptr);
    static const bool traceIrq = (std::getenv("GT3_TRACE_IRQ") != nullptr);
    if (traceIpu && dmac && (cause == 3u || cause == 4u))
    {
        std::fprintf(stderr, "[GT3-DMAC-DISPATCH] cause=%u matching=%zu total=%zu\n", cause, matching.size(),
                     handlers.size());
        for (const auto &[hid, h] : handlers)
            std::fprintf(stderr, "   id=%d cause=%u handler=0x%08x enabled=%d has=%d\n", hid, h.cause, h.handler,
                         h.enabled ? 1 : 0, m_runtime.hasFunction(h.handler) ? 1 : 0);
    }
    for (const EeIrqHandler &handler : matching)
    {
        static uint64_t s_irqLogCount = 0;
        if (traceIrq && (++s_irqLogCount <= 30 || (s_irqLogCount % 500 == 0)))
        {
            std::printf("[GT3-IRQ] dmac=%d cause=%u handler=0x%08x arg=0x%08x\n",
                        dmac ? 1 : 0, cause, handler.handler, handler.argument);
        }
        GuestInvocation invocation{};
        invocation.kind = GuestInvocationKind::Interrupt;
        invocation.context.pc = handler.handler;
        SET_GPR_U32(&invocation.context, 4, cause);
        SET_GPR_U32(&invocation.context, 5, handler.argument);
        SET_GPR_U32(&invocation.context, 28, handler.gp);
        SET_GPR_U32(&invocation.context, 29, 0u);
        SET_GPR_U32(&invocation.context, 31, 0u);
        queueInvocation(std::move(invocation));
    }
}

void EeScheduler::setVSyncFlag(uint32_t flagAddress, uint32_t tickAddress)
{
    assertExecutor();
    m_vsyncFlagAddress = flagAddress;
    m_vsyncTickAddress = tickAddress;
    writeGuestU32(flagAddress, 0u);
    if (tickAddress != 0u)
    {
        const uint32_t physical = tickAddress & 0x1FFFFFFFu;
        if (m_rdram && physical <= PS2_RAM_SIZE - sizeof(uint64_t))
        {
            const uint64_t zero = 0u;
            std::memcpy(m_rdram + physical, &zero, sizeof(zero));
            ps2TraceGuestRangeWrite(m_rdram, tickAddress, sizeof(zero), "scheduler VSync tick init", nullptr);
        }
    }
}

uint64_t EeScheduler::currentVSyncTick() const noexcept
{
    return m_vsyncTick;
}

uint32_t EeScheduler::setGsVSyncCallback(uint32_t callback, uint32_t gp, uint32_t sp)
{
    assertExecutor();
    (void)sp;
    const uint32_t previous = m_gsVSyncCallback;
    m_gsVSyncCallback = callback;
    m_gsVSyncCallbackGp = gp;
    m_gsVSyncCallbackSp = 0u;
    return previous;
}

[[noreturn]] void EeScheduler::waitVSync(uint64_t afterTick, int fixedResult, std::function<void(R5900Context &)> completion)
{
    blockCurrent(EeWaitState{
        EeWaitReason::VSync,
        EeVSyncWait{afterTick, fixedResult},
        std::move(completion)});
}

void EeScheduler::completeVSync(uint64_t tick)
{
    assertExecutor();
    std::vector<int> completed;
    for (const auto &[id, candidate] : m_threads)
    {
        if ((candidate.status == EeThreadStatus::Waiting || candidate.status == EeThreadStatus::WaitingSuspended) &&
            candidate.wait.reason == EeWaitReason::VSync &&
            std::get<EeVSyncWait>(candidate.wait.payload).afterTick < tick)
        {
            completed.push_back(id);
        }
    }
    std::sort(completed.begin(), completed.end());
    for (const int id : completed)
    {
        GuestThread *waiter = thread(id);
        assert(waiter != nullptr);
        const EeVSyncWait wait = std::get<EeVSyncWait>(waiter->wait.payload);
        const int result = wait.fixedResult >= 0
                               ? wait.fixedResult
                               : static_cast<int>((tick - 1u) & 1u);
        makeReady(*waiter, result, false);
    }
    publishSnapshot();
}

void EeScheduler::completeExternalWait(uint32_t type, uint64_t token, int result)
{
    assertExecutor();
    std::vector<int> completed;
    for (const auto &[id, candidate] : m_threads)
    {
        if ((candidate.status != EeThreadStatus::Waiting && candidate.status != EeThreadStatus::WaitingSuspended) ||
            (candidate.wait.reason != EeWaitReason::External &&
             candidate.wait.reason != EeWaitReason::Mpeg))
        {
            continue;
        }
        const auto &external = std::get<EeExternalWait>(candidate.wait.payload);
        if (external.type == type && external.token == token)
        {
            completed.push_back(id);
        }
    }
    std::sort(completed.begin(), completed.end());
    for (const int id : completed)
    {
        GuestThread *waiter = thread(id);
        assert(waiter != nullptr);
        makeReady(*waiter, result, false);
    }
    publishSnapshot();
}

void EeScheduler::completeAllMpegWaits(int result)
{
    assertExecutor();
    std::vector<int> completed;
    for (const auto &[id, candidate] : m_threads)
    {
        if ((candidate.status == EeThreadStatus::Waiting || candidate.status == EeThreadStatus::WaitingSuspended) &&
            candidate.wait.reason == EeWaitReason::Mpeg)
        {
            completed.push_back(id);
        }
    }
    std::sort(completed.begin(), completed.end());
    for (const int id : completed)
    {
        GuestThread *waiter = thread(id);
        assert(waiter != nullptr);
        makeReady(*waiter, result, false);
    }
    if (!completed.empty())
    {
        std::cout << "[GT3-MPEG] EOF woke " << completed.size() << " MPEG waiter(s)\n";
    }
    publishSnapshot();
}

[[noreturn]] void EeScheduler::waitExternal(EeWaitReason reason,
                                            uint32_t type,
                                            uint64_t token,
                                            std::function<void(R5900Context &)> completion)
{
    EeWaitState wait{reason, EeExternalWait{type, token}, std::move(completion)};
    blockCurrent(std::move(wait));
}

GuestThread *EeScheduler::thread(int id)
{
    auto it = m_threads.find(id);
    return it == m_threads.end() ? nullptr : &it->second;
}

const GuestThread *EeScheduler::thread(int id) const
{
    auto it = m_threads.find(id);
    return it == m_threads.end() ? nullptr : &it->second;
}

EeSemaphore *EeScheduler::semaphore(int id)
{
    auto it = m_semaphores.find(id);
    return it == m_semaphores.end() ? nullptr : &it->second;
}

const EeSemaphore *EeScheduler::semaphore(int id) const
{
    auto it = m_semaphores.find(id);
    return it == m_semaphores.end() ? nullptr : &it->second;
}

EeEventFlag *EeScheduler::eventFlag(int id)
{
    auto it = m_eventFlags.find(id);
    return it == m_eventFlags.end() ? nullptr : &it->second;
}

const EeEventFlag *EeScheduler::eventFlag(int id) const
{
    auto it = m_eventFlags.find(id);
    return it == m_eventFlags.end() ? nullptr : &it->second;
}

GuestThread *EeScheduler::currentThread()
{
    return thread(m_currentThreadId);
}

const GuestThread *EeScheduler::currentThread() const
{
    return thread(m_currentThreadId);
}

int EeScheduler::currentThreadId() const noexcept
{
    return m_currentThreadId;
}

R5900Context *EeScheduler::currentContext()
{
    GuestThread *self = currentThread();
    return self ? &self->activeContext() : nullptr;
}

uint8_t *EeScheduler::rdram() const noexcept
{
    return m_rdram;
}

void EeScheduler::bindMainContextForSyscall(R5900Context &ctx, uint8_t *rdram)
{
    if (m_executorThread == std::thread::id{})
    {
        reset(rdram, ctx);
        GuestThread *main = selectReady();
        assert(main != nullptr);
        makeRunning(*main);
        return;
    }
    assertExecutor();
    m_rdram = rdram;
    if (m_currentThreadId == 0)
    {
        GuestThread *main = thread(kMainThreadId);
        assert(main != nullptr);
        assert(main->status == EeThreadStatus::Ready);
        removeReady(*main);
        makeRunning(*main);
    }
}

EeKernelSnapshot EeScheduler::snapshot() const
{
    std::lock_guard lock(m_snapshotMutex);
    return m_snapshot;
}

void EeScheduler::publishSnapshot()
{
    EeKernelSnapshot next{};
    next.sequence = ++m_snapshotSequence;
    next.eeCycle = m_eeCycle;
    next.nextEventCycle = m_nextDeadlineCycle.load(std::memory_order_acquire);
    next.runningThreadId = m_currentThreadId;
    next.threads.reserve(m_threads.size());
    for (const auto &[id, item] : m_threads)
    {
        if (id < 0)
        {
            continue;
        }
        EeThreadSnapshot snapshot{};
        snapshot.id = id;
        const R5900Context &context = item.activeContext();
        snapshot.pc = context.pc;
        snapshot.ra = getRegU32(&context, 31);
        snapshot.sp = getRegU32(&context, 29);
        snapshot.contextGp = getRegU32(&context, 28);
        snapshot.entry = item.entry;
        snapshot.stack = item.stack;
        snapshot.stackSize = item.stackSize;
        snapshot.gp = item.gp;
        snapshot.initialPriority = item.initialPriority;
        snapshot.currentPriority = item.currentPriority;
        snapshot.status = item.status;
        snapshot.waitReason = item.wait.reason;
        snapshot.waitId = waitObjectId(item.wait);
        if ((item.wait.reason == EeWaitReason::External ||
             item.wait.reason == EeWaitReason::Mpeg) &&
            std::holds_alternative<EeExternalWait>(item.wait.payload))
        {
            const EeExternalWait &external = std::get<EeExternalWait>(item.wait.payload);
            snapshot.externalWaitType = external.type;
            snapshot.externalWaitToken = external.token;
        }
        snapshot.suspendCount = item.suspendCount;
        snapshot.wakeupCount = item.wakeupCount;
        snapshot.invocationDepth = static_cast<uint32_t>(item.invocations.size());
        next.threads.push_back(snapshot);
    }
    std::sort(next.threads.begin(), next.threads.end(), [](const auto &left, const auto &right)
              { return left.id < right.id; });
    next.semaphores.reserve(m_semaphores.size());
    for (const auto &[id, item] : m_semaphores)
    {
        next.semaphores.push_back(EeSemaphoreSnapshot{id,
                                                      item.count,
                                                      item.maxCount,
                                                      static_cast<uint32_t>(item.waiters.size())});
    }
    std::sort(next.semaphores.begin(), next.semaphores.end(), [](const auto &left, const auto &right)
              { return left.id < right.id; });
    next.eventFlags.reserve(m_eventFlags.size());
    for (const auto &[id, item] : m_eventFlags)
    {
        next.eventFlags.push_back(EeEventFlagSnapshot{id,
                                                      item.bits,
                                                      item.initBits,
                                                      item.attr,
                                                      static_cast<uint32_t>(item.waiters.size())});
    }
    std::sort(next.eventFlags.begin(), next.eventFlags.end(), [](const auto &left, const auto &right)
              { return left.id < right.id; });
    {
        std::lock_guard lock(m_snapshotMutex);
        m_snapshot = std::move(next);
    }
}

void EeScheduler::assertExecutor() const
{
    assert(m_executorThread == std::this_thread::get_id());
}

int EeScheduler::allocateThreadId()
{
    for (int attempts = 0; attempts <= kLastThreadId - kFirstThreadId; ++attempts)
    {
        const int candidate = m_nextThreadId;
        m_nextThreadId = candidate == kLastThreadId ? kFirstThreadId : candidate + 1;
        if (!m_threads.contains(candidate))
        {
            return candidate;
        }
    }
    return 0;
}

GuestThread &EeScheduler::acquireInvocationThread()
{
    for (auto &[id, candidate] : m_threads)
    {
        if (id < 0 && candidate.status == EeThreadStatus::Dormant && candidate.invocations.empty())
        {
            return candidate;
        }
    }

    GuestThread dispatcher{};
    dispatcher.id = m_nextInvocationThreadId--;
    dispatcher.initialPriority = 0;
    dispatcher.currentPriority = 0;
    dispatcher.status = EeThreadStatus::Dormant;
    return m_threads.emplace(dispatcher.id, std::move(dispatcher)).first->second;
}

void EeScheduler::enqueueReady(GuestThread &item, bool front)
{
    assert(item.currentPriority >= 0 && item.currentPriority < kPriorityCount);
    item.status = EeThreadStatus::Ready;
    auto &queue = m_readyQueues[item.currentPriority];
    if (front)
    {
        queue.push_front(item.id);
    }
    else
    {
        queue.push_back(item.id);
    }
}

void EeScheduler::removeReady(GuestThread &item)
{
    if (item.status != EeThreadStatus::Ready)
    {
        return;
    }
    auto &queue = m_readyQueues[item.currentPriority];
    auto it = std::find(queue.begin(), queue.end(), item.id);
    assert(it != queue.end());
    queue.erase(it);
}

GuestThread *EeScheduler::selectReady()
{
    for (auto &queue : m_readyQueues)
    {
        if (queue.empty())
        {
            continue;
        }
        const int id = queue.front();
        queue.pop_front();
        GuestThread *selected = thread(id);
        assert(selected != nullptr);
        assert(selected->status == EeThreadStatus::Ready);
        return selected;
    }
    return nullptr;
}

void EeScheduler::makeRunning(GuestThread &item)
{
    assert(m_currentThreadId == 0);
    assert(item.status == EeThreadStatus::Ready);
    item.status = EeThreadStatus::Running;
    m_currentThreadId = item.id;
    renewTimeSlice();
}

void EeScheduler::makeDormant(GuestThread &item)
{
    removeReady(item);
    removeFromWaitObject(item);
    item.status = EeThreadStatus::Dormant;
    item.wait = {};
    item.resumeCompletion = {};
    item.suspendCount = 0;
    item.wakeupCount = 0;
    item.invocations.clear();
    releaseAllThreadInvocationStacks(this, m_invocationStackTops, item.id);
}

void EeScheduler::removeFromWaitObject(GuestThread &item)
{
    const int id = item.id;
    if (item.wait.reason == EeWaitReason::Semaphore)
    {
        const int objectId = std::get<EeSemaphoreWait>(item.wait.payload).id;
        if (EeSemaphore *object = semaphore(objectId))
        {
            auto it = std::find(object->waiters.begin(), object->waiters.end(), id);
            if (it != object->waiters.end())
            {
                object->waiters.erase(it);
            }
        }
    }
    else if (item.wait.reason == EeWaitReason::EventFlag)
    {
        const int objectId = std::get<EeEventFlagWait>(item.wait.payload).id;
        if (EeEventFlag *object = eventFlag(objectId))
        {
            auto it = std::find(object->waiters.begin(), object->waiters.end(), id);
            if (it != object->waiters.end())
            {
                object->waiters.erase(it);
            }
        }
    }
    item.wait = {};
}

void EeScheduler::blockCurrent(EeWaitState wait)
{
    GuestThread *self = currentThread();
    assert(self != nullptr);
    captureSharedVu0FromCurrent();
    self->wait = std::move(wait);
    self->status = self->suspendCount == 0 ? EeThreadStatus::Waiting : EeThreadStatus::WaitingSuspended;
    m_currentThreadId = 0;
    publishSnapshot();
    throw EeDispatcherTransfer{};
}

void EeScheduler::makeReady(GuestThread &item, int result, bool interruptSafe)
{
    auto completion = std::move(item.wait.completion);
    item.wait = {};
    setReturnS32(&item.activeContext(), result);
    item.resumeCompletion = std::move(completion);
    if (item.suspendCount != 0)
    {
        item.status = EeThreadStatus::Suspended;
        return;
    }
    enqueueReady(item);
    requestPreemptionIfHigher(item, interruptSafe);
}

void EeScheduler::requestPreemptionIfHigher(const GuestThread &readyThread, bool interruptSafe)
{
    const GuestThread *running = currentThread();
    if (!running || readyThread.currentPriority >= running->currentPriority)
    {
        return;
    }
    m_rescheduleRequested = true;
    if (interruptSafe || m_insideInterrupt)
    {
        m_checkpointPending.store(true, std::memory_order_release);
    }
}

void EeScheduler::applyPendingPreemption()
{
    if (!m_rescheduleRequested)
    {
        return;
    }
    if (m_currentThreadId == 0)
    {
        m_rescheduleRequested = false;
        m_timeSliceExpired = false;
        return;
    }
    GuestThread *self = currentThread();
    assert(self != nullptr);
    if ((self->activeContext().cop0_status & 0x10000u) == 0u)
    {
        return;
    }
    enqueueReady(*self, !m_timeSliceExpired);
    m_currentThreadId = 0;
    m_rescheduleRequested = false;
    m_timeSliceExpired = false;
}

void EeScheduler::processPendingEvents()
{
    assertExecutor();
    SchedulerDeadlineCacheEntry *const batchCache = deadlineCacheFor(this);
    if (batchCache->pendingIopEeCycles > 0u)
    {
        const uint64_t flushIop = batchCache->pendingIopEeCycles;
        batchCache->pendingIopEeCycles = 0u;
        m_runtime.advanceIopEeCycles(flushIop);
    }
    processDueDeadlines();
    const uint32_t timerInterrupts = m_pendingEeTimerInterrupts;
    m_pendingEeTimerInterrupts = 0u;
    for (uint32_t timer = 0u; timer < 4u; ++timer)
    {
        if ((timerInterrupts & (1u << timer)) != 0u)
        {
            dispatchIrq(false, 9u + timer);
        }
    }
    static thread_local std::deque<EeEvent> pending;
    pending.clear();
    if (m_checkpointPending.load(std::memory_order_acquire))
    {
        std::lock_guard lock(m_eventMutex);
        if (!m_events.empty())
        {
            pending.swap(m_events);
        }
        const uint64_t nextEventCycle = m_nextDeadlineCycle.load(std::memory_order_acquire);
        const bool cycleEventDue = nextEventCycle != 0u && m_eeCycle >= nextEventCycle;
        const bool pendingWork = !m_events.empty() || cycleEventDue || m_stopRequested.load(std::memory_order_acquire);
        m_checkpointPending.store(pendingWork, std::memory_order_release);
    }
    for (const EeEvent &event : pending)
    {
        processEvent(event);
    }
    applyPendingPreemption();
}

void EeScheduler::processDueDeadlines()
{
    SchedulerDeadlineCacheEntry *const deadlineCache = deadlineCacheFor(this);
    if (!deadlineCache->hasDeadlines.load(std::memory_order_acquire))
    {
        return;
    }
    const uint64_t minCycle = deadlineCache->minCycleDeadline.load(std::memory_order_acquire);
    if (m_eeCycle < minCycle)
    {
        const int64_t minHostNs = deadlineCache->minHostDeadlineNs.load(std::memory_order_acquire);
        if (minHostNs == std::numeric_limits<int64_t>::max())
        {
            return;
        }
        if (std::chrono::steady_clock::now().time_since_epoch().count() < minHostNs)
        {
            return;
        }
    }

    static thread_local std::vector<ScheduledEvent> due;
    for (;;)
    {
        due.clear();
        std::chrono::steady_clock::time_point pacingDeadline{};
        {
            std::unique_lock lock(m_eventMutex);
            const auto now = std::chrono::steady_clock::now();
            for (const ScheduledEvent &item : m_deadlines)
            {
                if ((item.deadlineCycle <= m_eeCycle || item.hostDeadline <= now) &&
                    (pacingDeadline == std::chrono::steady_clock::time_point{} ||
                     item.hostDeadline < pacingDeadline))
                {
                    pacingDeadline = item.hostDeadline;
                }
            }

            if (pacingDeadline == std::chrono::steady_clock::time_point{})
            {
                updateNextDeadline();
                return;
            }

            if (now < pacingDeadline)
            {
                const auto waitStart = std::chrono::steady_clock::now();
                m_eventCv.wait_until(lock, pacingDeadline, [this]()
                                     { return !m_events.empty() ||
                                              m_stopRequested.load(std::memory_order_acquire); });
                const auto waitEnd = std::chrono::steady_clock::now();
                if (m_perfDiag)
                {
                    m_diagPacingWaitNanos += static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(waitEnd - waitStart).count());
                    ++m_diagPacingWaitCount;
                }
                // Host pacing sleep throttles fast EE execution down to real time;
                // do not advance m_eeCycle/IOP cycles during this sleep or frame cycles double-count.
                if (!m_events.empty() || m_stopRequested.load(std::memory_order_acquire))
                {
                    updateNextDeadline();
                    return;
                }
            }

            const auto pacedNow = std::chrono::steady_clock::now();
            auto firstFuture = std::partition(m_deadlines.begin(), m_deadlines.end(),
                                              [this, pacedNow](const ScheduledEvent &item)
                                              { return item.deadlineCycle <= m_eeCycle ||
                                                       item.hostDeadline <= pacedNow; });
            due.insert(due.end(),
                       std::make_move_iterator(m_deadlines.begin()),
                       std::make_move_iterator(firstFuture));
            m_deadlines.erase(m_deadlines.begin(), firstFuture);
            updateNextDeadline();
        }

        std::sort(due.begin(), due.end(), [](const ScheduledEvent &left, const ScheduledEvent &right)
                  {
                      if (left.deadlineCycle != right.deadlineCycle)
                      {
                          return left.deadlineCycle < right.deadlineCycle;
                      }
                      if (left.event.type != right.event.type)
                      {
                          return left.event.type < right.event.type;
                      }
                      if (left.event.id != right.event.id)
                      {
                          return left.event.id < right.event.id;
                      }
                      return left.sequence < right.sequence; });

        if (due.empty())
        {
            return;
        }

        for (ScheduledEvent &scheduled : due)
        {
            if (m_eeCycle < scheduled.deadlineCycle)
            {
                const uint64_t catchUp = scheduled.deadlineCycle - m_eeCycle;
                if (m_perfDiag) { m_diagCatchupCycles += catchUp; }
                const bool hasRunnableGuestWork = (m_currentThreadId != 0) ||
                                                  !m_pendingInvocations.empty() ||
                                                  hasReadyAtOrAbovePriority(kPriorityCount - 1);
                if (hasRunnableGuestWork)
                {
                    // Advance the EE cycle clock and EE timers to the due host deadline,
                    // but do not synthetically step IOP cycles while Ready EE threads
                    // are waiting to execute: IOP progress must stay proportional to
                    // actual EE thread execution when the EE is not idle.
                    m_eeCycle += catchUp;
                    m_pendingEeTimerInterrupts |= m_runtime.memory().advanceEeTimers(catchUp);
                    if (m_pendingEeTimerInterrupts != 0u)
                    {
                        m_checkpointPending.store(true, std::memory_order_release);
                    }
                }
                else
                {
                    uint64_t remaining = catchUp;
                    while (remaining > 0u)
                    {
                        const uint32_t step = static_cast<uint32_t>(std::min<uint64_t>(remaining, 500000u));
                        accountCycles(step);
                        remaining -= step;
                    }
                }
            }
            if (scheduled.event.type == EeEventType::VBlankStart)
            {
                double vblankHostSpeed = 1.0;
                if (configuredHostSpeedMultiplier() > 1.0 && m_rdram)
                {
                    uint32_t activeScene = 0u;
                    uint32_t pendingScene = 0u;
                    std::memcpy(&activeScene, m_rdram + 0x352490u, sizeof(activeScene));
                    std::memcpy(&pendingScene, m_rdram + 0x352494u, sizeof(pendingScene));
                    if (activeScene == 0x01FFFD5Cu || pendingScene == 0x01FFFD5Cu)
                    {
                        vblankHostSpeed = configuredHostSpeedMultiplier();
                        static bool loggedMovieFastForward = false;
                        if (!loggedMovieFastForward)
                        {
                            std::cout << "[GT3-SCHED] movie fast-forward active at scene=0x"
                                      << std::hex << (activeScene ? activeScene : pendingScene)
                                      << std::dec << " multiplier=" << vblankHostSpeed << '\n';
                            loggedMovieFastForward = true;
                        }
                    }
                }
                const auto now = std::chrono::steady_clock::now();
                const auto vblankDurationHost = scaledHostDuration(kVBlankDuration, vblankHostSpeed);
                const auto vblankPeriodHost = scaledHostDuration(kVBlankPeriod, vblankHostSpeed);
                auto nextEndHost = scheduled.hostDeadline + vblankDurationHost;
                if (nextEndHost <= now)
                {
                    nextEndHost = now + vblankDurationHost;
                }
                auto nextStartHost = scheduled.hostDeadline + vblankPeriodHost;
                if (nextStartHost <= now)
                {
                    // Keep VBlank phase locked across minor host timer jitter instead of drifting
                    // forward from `now` on every slightly late wakeup; only re-anchor on large stalls.
                    const auto catchupWindow = vblankPeriodHost * 3;
                    if (nextStartHost + catchupWindow > now)
                    {
                        do
                        {
                            nextStartHost += vblankPeriodHost;
                        } while (nextStartHost <= now);
                    }
                    else
                    {
                        nextStartHost = now + vblankPeriodHost;
                    }
                }
                scheduleEvent(scheduled.deadlineCycle + kVBlankDurationCycles,
                              nextEndHost,
                              EeEvent{EeEventType::VBlankEnd, 0, m_vsyncTick + 1u});
                scheduleEvent(scheduled.deadlineCycle + kVBlankPeriodCycles,
                              nextStartHost,
                              EeEvent{EeEventType::VBlankStart, 0, 0});
            }
            processEvent(scheduled.event);
        }
        return;
    }
}

void EeScheduler::processEvent(const EeEvent &event)
{
    switch (event.type)
    {
    case EeEventType::Stop:
        requestStop();
        break;
    case EeEventType::VBlankStart:
        ++m_vsyncTick;
        m_runtime.memory().gs().vsyncTick.store(m_vsyncTick, std::memory_order_release);
        if ((m_vsyncTick & 1u) != 0u)
        {
            m_runtime.memory().gs().csr.fetch_or(0x2000ull, std::memory_order_acq_rel);
        }
        else
        {
            m_runtime.memory().gs().csr.fetch_and(~0x2000ull, std::memory_order_acq_rel);
        }
        writeGuestU32(m_vsyncFlagAddress, 1u);
        if (m_vsyncTickAddress != 0u)
        {
            const uint32_t physical = m_vsyncTickAddress & 0x1FFFFFFFu;
            if (m_rdram && physical <= PS2_RAM_SIZE - sizeof(uint64_t))
            {
                std::memcpy(m_rdram + physical, &m_vsyncTick, sizeof(m_vsyncTick));
                ps2TraceGuestRangeWrite(m_rdram, m_vsyncTickAddress, sizeof(m_vsyncTick),
                                        "scheduler VSync tick", nullptr);
            }
        }
        m_vsyncFlagAddress = 0u;
        m_vsyncTickAddress = 0u;
        completeVSync(m_vsyncTick);
        if (m_gsVSyncCallback != 0u && m_runtime.hasFunction(m_gsVSyncCallback))
        {
            GuestInvocation invocation{};
            invocation.kind = GuestInvocationKind::GsCallback;
            invocation.context.pc = m_gsVSyncCallback;
            SET_GPR_U32(&invocation.context, 4, static_cast<uint32_t>(m_vsyncTick));
            SET_GPR_U32(&invocation.context, 28, m_gsVSyncCallbackGp);
            SET_GPR_U32(&invocation.context, 29, m_gsVSyncCallbackSp);
            SET_GPR_U32(&invocation.context, 31, 0u);
            queueInvocation(std::move(invocation));
        }
        dispatchIrq(false, 2u);
        break;
    case EeEventType::ExternalWake:
        completeExternalWait(event.id, event.value, KE_OK);
        break;
    case EeEventType::VBlankEnd:
        dispatchIrq(false, 3u);
        break;
    case EeEventType::Dmac:
        break;
    case EeEventType::Alarm:
    {
        auto it = m_alarms.find(static_cast<int>(event.id));
        if (it == m_alarms.end())
        {
            break;
        }
        const EeAlarm alarm = it->second;
        m_alarms.erase(it);
        GuestInvocation invocation{};
        invocation.kind = GuestInvocationKind::Alarm;
        invocation.context.pc = alarm.handler;
        SET_GPR_U32(&invocation.context, 4, static_cast<uint32_t>(alarm.id));
        SET_GPR_U32(&invocation.context, 5, static_cast<uint32_t>(alarm.ticks));
        SET_GPR_U32(&invocation.context, 6, alarm.argument);
        SET_GPR_U32(&invocation.context, 28, alarm.gp);
        SET_GPR_U32(&invocation.context, 29, 0u);
        SET_GPR_U32(&invocation.context, 31, 0u);
        queueInvocation(std::move(invocation));
        break;
    }
    }
}

void EeScheduler::finishEventWaiters(EeEventFlag &flag, bool interruptSafe)
{
    for (auto it = flag.waiters.begin(); it != flag.waiters.end();)
    {
        GuestThread *waiter = thread(*it);
        assert(waiter != nullptr);
        const EeEventFlagWait wait = std::get<EeEventFlagWait>(waiter->wait.payload);
        if (!eventCondition(flag.bits, wait.bits, wait.mode))
        {
            ++it;
            continue;
        }
        const uint32_t observed = flag.bits;
        writeGuestU32(wait.resultAddress, observed);
        if ((wait.mode & WEF_CLEAR_ALL) != 0u)
        {
            flag.bits = 0;
        }
        else if ((wait.mode & WEF_CLEAR) != 0u)
        {
            flag.bits &= ~wait.bits;
        }
        it = flag.waiters.erase(it);
        makeReady(*waiter, KE_OK, interruptSafe);
    }
}

bool EeScheduler::eventCondition(uint32_t current, uint32_t requested, uint32_t mode)
{
    return (mode & WEF_OR) != 0u ? (current & requested) != 0u
                                 : (current & requested) == requested;
}

int EeScheduler::waitObjectId(const EeWaitState &wait)
{
    switch (wait.reason)
    {
    case EeWaitReason::Semaphore:
        return std::get<EeSemaphoreWait>(wait.payload).id;
    case EeWaitReason::EventFlag:
        return std::get<EeEventFlagWait>(wait.payload).id;
    default:
        return 0;
    }
}

void EeScheduler::writeGuestU32(uint32_t address, uint32_t value)
{
    if (address == 0u)
    {
        return;
    }
    const uint32_t physical = address & 0x1FFFFFFFu;
    if (!m_rdram || physical > PS2_RAM_SIZE - sizeof(value))
    {
        return;
    }
    std::memcpy(m_rdram + physical, &value, sizeof(value));
    ps2TraceGuestRangeWrite(m_rdram, address, sizeof(value), "scheduler guest word", nullptr);
}

void EeScheduler::waitForEvent()
{
    SchedulerDeadlineCacheEntry *const batchCache = deadlineCacheFor(this);
    if (batchCache->pendingIopEeCycles > 0u)
    {
        const uint64_t flushIop = batchCache->pendingIopEeCycles;
        batchCache->pendingIopEeCycles = 0u;
        m_runtime.advanceIopEeCycles(flushIop);
    }
    std::unique_lock lock(m_eventMutex);
    if (!m_events.empty() || m_stopRequested.load(std::memory_order_acquire))
    {
        return;
    }
    const uint64_t timerCycles = m_runtime.memory().cyclesUntilNextEeTimerInterrupt();
    const bool hasTimerDeadline = timerCycles != std::numeric_limits<uint64_t>::max();
    if (m_deadlines.empty() && !hasTimerDeadline)
    {
        m_eventCv.wait(lock, [this]()
                       { return !m_events.empty() || m_stopRequested.load(std::memory_order_acquire); });
        return;
    }

    uint64_t deadlineCycle = 0u;
    auto hostDeadline = std::chrono::steady_clock::time_point::max();
    if (!m_deadlines.empty())
    {
        const auto next = std::min_element(m_deadlines.begin(), m_deadlines.end(),
                                           [](const ScheduledEvent &left, const ScheduledEvent &right)
                                           {
                                               if (left.deadlineCycle != right.deadlineCycle)
                                               {
                                                   return left.deadlineCycle < right.deadlineCycle;
                                               }
                                               return left.sequence < right.sequence;
                                           });
        deadlineCycle = next->deadlineCycle;
        hostDeadline = next->hostDeadline;
    }
    if (hasTimerDeadline)
    {
        const auto timerHostDeadline = std::chrono::steady_clock::now() + eeCyclesToHostDuration(timerCycles);
        if (timerHostDeadline < hostDeadline)
        {
            deadlineCycle = m_eeCycle + timerCycles;
            hostDeadline = timerHostDeadline;
        }
    }

    const auto waitStart = std::chrono::steady_clock::now();
    const bool signaled = m_eventCv.wait_until(lock, hostDeadline, [this]()
                                               { return !m_events.empty() ||
                                                        m_stopRequested.load(std::memory_order_acquire); });
    const auto waitEnd = std::chrono::steady_clock::now();
    uint64_t elapsed = 0u;
    const uint64_t targetDelta = deadlineCycle > m_eeCycle ? deadlineCycle - m_eeCycle : 0u;
    const uint64_t timeDelta = hostDurationToEeCycles(waitEnd - waitStart);
    if (!signaled)
    {
        elapsed = targetDelta;
    }
    else
    {
        elapsed = std::min(targetDelta, timeDelta);
    }
    if (elapsed > 0u)
    {
        lock.unlock();
        uint64_t remaining = elapsed;
        while (remaining > 0u)
        {
            const uint32_t step = static_cast<uint32_t>(std::min<uint64_t>(remaining, 500000u));
            accountCycles(step);
            remaining -= step;
        }
        m_checkpointPending.store(true, std::memory_order_release);
    }
}

void EeScheduler::scheduleEvent(uint64_t deadlineCycle,
                                std::chrono::steady_clock::time_point hostDeadline,
                                EeEvent event)
{
    {
        std::lock_guard lock(m_eventMutex);
        m_deadlines.push_back(ScheduledEvent{deadlineCycle, hostDeadline, event, ++m_eventSequence});
        updateNextDeadline();
    }
    m_eventCv.notify_one();
}

void EeScheduler::updateNextDeadline()
{
    SchedulerDeadlineCacheEntry *const deadlineCache = deadlineCacheFor(this);
    if (m_deadlines.empty())
    {
        deadlineCache->hasDeadlines.store(false, std::memory_order_release);
        deadlineCache->minCycleDeadline.store(0u, std::memory_order_release);
        deadlineCache->minHostDeadlineNs.store(std::numeric_limits<int64_t>::max(), std::memory_order_release);
        m_nextDeadlineCycle.store(0u, std::memory_order_release);
        return;
    }
    auto it = m_deadlines.begin();
    int64_t minHostNs = it->hostDeadline.time_since_epoch().count();
    for (auto cur = std::next(it); cur != m_deadlines.end(); ++cur)
    {
        if (cur->deadlineCycle < it->deadlineCycle ||
            (cur->deadlineCycle == it->deadlineCycle && cur->sequence < it->sequence))
        {
            it = cur;
        }
        const int64_t curHostNs = cur->hostDeadline.time_since_epoch().count();
        if (curHostNs < minHostNs)
        {
            minHostNs = curHostNs;
        }
    }
    deadlineCache->minCycleDeadline.store(it->deadlineCycle, std::memory_order_release);
    deadlineCache->minHostDeadlineNs.store(minHostNs, std::memory_order_release);
    deadlineCache->hasDeadlines.store(true, std::memory_order_release);
    m_nextDeadlineCycle.store(it->deadlineCycle, std::memory_order_release);
}

bool EeScheduler::hasReadyAtOrAbovePriority(int priority) const
{
    const int last = std::clamp(priority, 0, kPriorityCount - 1);
    for (int p = 0; p <= last; ++p)
    {
        if (!m_readyQueues[static_cast<size_t>(p)].empty())
        {
            return true;
        }
    }
    return false;
}

void EeScheduler::renewTimeSlice()
{
    m_sliceEndCycle = m_eeCycle + kDefaultTimeSliceCycles;
    m_timeSliceExpired = false;
}

namespace
{
    template <typename Dst, typename Src>
    void copyVu0Cop2State(Dst &dst, const Src &src) noexcept
    {
        std::memcpy(dst.vu0_vf, src.vu0_vf, sizeof(dst.vu0_vf));
        std::memcpy(dst.vi, src.vi, sizeof(dst.vi));
        dst.vu0_q = src.vu0_q;
        dst.vu0_p = src.vu0_p;
        dst.vu0_i = src.vu0_i;
        dst.vu0_r = src.vu0_r;
        dst.vu0_acc = src.vu0_acc;
        dst.vu0_status = src.vu0_status;
        dst.vu0_mac_flags = src.vu0_mac_flags;
        dst.vu0_clip_flags = src.vu0_clip_flags;
        dst.vu0_clip_flags2 = src.vu0_clip_flags2;
        dst.vu0_cmsar0 = src.vu0_cmsar0;
        dst.vu0_cmsar1 = src.vu0_cmsar1;
        dst.vu0_cmsar2 = src.vu0_cmsar2;
        dst.vu0_cmsar3 = src.vu0_cmsar3;
        dst.vu0_vpu_stat = src.vu0_vpu_stat;
        dst.vu0_vpu_stat2 = src.vu0_vpu_stat2;
        dst.vu0_vpu_stat3 = src.vu0_vpu_stat3;
        dst.vu0_vpu_stat4 = src.vu0_vpu_stat4;
        dst.vu0_tpc = src.vu0_tpc;
        dst.vu0_tpc2 = src.vu0_tpc2;
        dst.vu0_fbrst = src.vu0_fbrst;
        dst.vu0_fbrst2 = src.vu0_fbrst2;
        dst.vu0_fbrst3 = src.vu0_fbrst3;
        dst.vu0_fbrst4 = src.vu0_fbrst4;
        dst.vu0_itop = src.vu0_itop;
        dst.vu0_top = src.vu0_top;
        dst.vu0_info = src.vu0_info;
        dst.vu0_xitop = src.vu0_xitop;
        dst.vu0_pc = src.vu0_pc;
        std::memcpy(dst.vu0_cf, src.vu0_cf, sizeof(dst.vu0_cf));
        std::memcpy(dst.cop2_ccr, src.cop2_ccr, sizeof(dst.cop2_ccr));
        dst.vu0_vf[0] = _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f);
        dst.vi[0] = 0u;
    }
}

void EeScheduler::captureSharedVu0(const R5900Context &context) noexcept
{
    copyVu0Cop2State(m_sharedVu0, context);
}

void EeScheduler::captureSharedVu0FromCurrent() noexcept
{
    if (GuestThread *cur = currentThread())
    {
        captureSharedVu0(cur->activeContext());
    }
}

void EeScheduler::applySharedVu0(R5900Context &context) const noexcept
{
    copyVu0Cop2State(context, m_sharedVu0);
}

void EeScheduler::copyMainContextToRuntime()
{
    const GuestThread *main = thread(kMainThreadId);
    if (main)
    {
        m_runtime.m_cpuContext = main->context;
        applySharedVu0(m_runtime.m_cpuContext);
    }
}

void EeScheduler::publishDebugContext(const R5900Context &context)
{
    m_runtime.m_debugPc.store(context.pc, std::memory_order_relaxed);
    m_runtime.m_debugRa.store(getRegU32(&context, 31), std::memory_order_relaxed);
    m_runtime.m_debugSp.store(getRegU32(&context, 29), std::memory_order_relaxed);
    m_runtime.m_debugGp.store(getRegU32(&context, 28), std::memory_order_relaxed);
}

void EeScheduler::publishIdleDebugContext()
{
    // Temporary IRQ/RPC/alarm invocations deliberately return to PC=0. Once
    // the scheduler is idle, show a real EE thread context instead of leaving
    // the debugger pinned to that completed dispatcher frame.
    const GuestThread *selected = thread(kMainThreadId);
    if (!selected)
    {
        for (const auto &[id, candidate] : m_threads)
        {
            if (id > 0 && candidate.status != EeThreadStatus::Dormant)
            {
                selected = &candidate;
                break;
            }
        }
    }

    if (selected)
    {
        publishDebugContext(selected->activeContext());
    }
}
