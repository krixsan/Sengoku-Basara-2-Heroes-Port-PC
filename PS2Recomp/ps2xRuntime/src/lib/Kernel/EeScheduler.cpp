#include "runtime/ee_scheduler.h"

#include "../ps2_iop_host.h"
#include "ps2_log.h"
#include "ps2_interpreter.h"
#include "ps2_runtime_macros.h"
#include "runtime/ps2_guest_memory.h"
#include "runtime/ps2_mtvu.h"
#include "runtime/bug_catcher.h"
#include "runtime/basara_settings.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstring>
#include <iostream>
#include <limits>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef NOGDI
#define NOGDI
#endif
#ifndef NOUSER
#define NOUSER
#endif
#include <windows.h>
#endif

std::atomic<uint64_t> g_profEeRunUs{0};
std::atomic<uint64_t> g_profEeWaitUs{0};
std::atomic<uint64_t> g_profDmaGatherUs{0};
std::atomic<uint64_t> g_profGifArbiterUs{0};
std::atomic<uint64_t> g_profGsUploadUs{0};
std::atomic<uint64_t> g_profGsDrawUs{0};
std::atomic<uint64_t> g_profMcUs{0};
std::atomic<uint64_t> g_profVif1Us{0};
std::atomic<uint64_t> g_profVu1Us{0};
std::atomic<uint64_t> g_profVu1Kicks{0};
std::atomic<uint64_t> g_profVu1Cycles{0};
std::atomic<uint64_t> g_profVu0Us{0};
std::atomic<uint64_t> g_profXgkickUs{0};
std::atomic<uint64_t> g_profMtvuWaitUs{0};
std::atomic<uint64_t> g_profMtvuWaitCalls{0};
std::atomic<uint64_t> g_profGsRingWaitUs{0};
std::atomic<uint64_t> g_profGsWorkTotalUs{0};
std::atomic<uint64_t> g_profGsWorkSubmitUs{0};
std::atomic<uint64_t> g_profGsWorkClutUs{0};
std::atomic<uint64_t> g_profGsWorkPresUs{0};
std::atomic<uint64_t> g_profGsWorkFlushUs{0};
std::atomic<uint64_t> g_profVif1SlowUnpacks{0};
std::atomic<uint64_t> g_profVif1DirectUs{0};

namespace
{
    template <typename DeadlinesVec>
    std::chrono::steady_clock::duration pauseWhileMenuOpenLocked(std::condition_variable &cv,
                                                                 DeadlinesVec &deadlines,
                                                                 const std::atomic<bool> &stopRequested,
                                                                 std::unique_lock<std::mutex> &lock)
    {
        if (!basara::settings::isGamePaused() || stopRequested.load(std::memory_order_acquire))
            return std::chrono::steady_clock::duration::zero();
        const auto pauseStart = std::chrono::steady_clock::now();
        while (basara::settings::isGamePaused() && !stopRequested.load(std::memory_order_acquire))
        {
            cv.wait_for(lock, std::chrono::milliseconds(10), [&stopRequested]()
                        { return stopRequested.load(std::memory_order_acquire) ||
                                 !basara::settings::isGamePaused(); });
        }
        const auto pausedDur = std::chrono::steady_clock::now() - pauseStart;
        for (auto &item : deadlines)
            item.hostDeadline += pausedDur;
        return pausedDur;
    }
} // namespace
std::atomic<uint64_t> g_profVu0Kicks{0};
std::atomic<uint64_t> g_profVu0Cycles{0};
std::atomic<uint64_t> g_profGifDrainUs{0};
std::atomic<uint64_t> g_profIopWaitUs{0};
std::atomic<uint64_t> g_profMaxIopWaitUs{0};
std::atomic<uint64_t> g_profMaxVbUs{0};
std::atomic<uint64_t> g_profSnapUs{0};
std::atomic<uint64_t> g_profDueDispUs{0};

namespace
{
    bool isBasaraPerfEnabled() noexcept
    {
        static const bool s_enabled = []()
        {
            const char *env = std::getenv("BASARA_PERF");
            return env != nullptr && env[0] != '\0' && env[0] != '0';
        }();
        return s_enabled;
    }

    void updateAtomicMaxUs(std::atomic<uint64_t> &target, uint64_t val) noexcept
    {
        uint64_t cur = target.load(std::memory_order_relaxed);
        while (val > cur && !target.compare_exchange_weak(cur, val, std::memory_order_relaxed))
        {
        }
    }

    struct WorstVbStall
    {
        uint64_t vsync = 0;
        uint64_t vbUs = 0;
        uint64_t lateUs = 0;
        uint64_t slipUs = 0;
        uint64_t eeRunUs = 0;
        uint64_t eeWaitUs = 0;
        uint64_t iopWaitUs = 0;
        uint64_t snapUs = 0;
        uint64_t dueDispUs = 0;
        uint64_t gsDrawUs = 0;
        uint64_t gsUpUs = 0;
        uint64_t vu1Us = 0;
        uint64_t vif1Us = 0;
    };
    WorstVbStall g_worstVbStall{};

    template <typename Fn>
    uint64_t waitIopWorkerTimed(Fn &&fn, uint64_t /*vsyncTick*/, const char * /*where*/) noexcept
    {
        if (!isBasaraPerfEnabled())
        {
            fn();
            return 0u;
        }
        const auto t0 = std::chrono::steady_clock::now();
        fn();
        const uint64_t dtUs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
        g_profIopWaitUs.fetch_add(dtUs, std::memory_order_relaxed);
        updateAtomicMaxUs(g_profMaxIopWaitUs, dtUs);
        return dtUs;
    }

    struct EeProfScope
    {
        std::atomic<uint64_t> &accum;
        std::chrono::steady_clock::time_point start;
        bool active;
        explicit EeProfScope(std::atomic<uint64_t> &target)
            : accum(target), active(isBasaraPerfEnabled())
        {
            if (active)
            {
                start = std::chrono::steady_clock::now();
            }
        }
        ~EeProfScope()
        {
            if (!active)
            {
                return;
            }
            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                                std::chrono::steady_clock::now() - start)
                                .count();
            if (us > 0)
            {
                accum.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
            }
        }
    };
}

const char *ps2DispatchHistoryText();
void ps2CheckStackAndZeroPageGuard(const uint8_t *rdram,
                                   const R5900Context *ctx,
                                   int threadId,
                                   uint64_t vsyncTick,
                                   const char *whereTag);
void ps2SampleBasaraPeeks(const uint8_t *rdram, uint64_t tick);

namespace
{
    bool isBasaraStackGuardEnabled() noexcept
    {
        static const bool s_enabled = []()
        {
            const char *env = std::getenv("BASARA_STACK_GUARD");
            return env != nullptr && env[0] != '\0' && env[0] != '0';
        }();
        return s_enabled;
    }

#if defined(_WIN32) && defined(_M_X64)
    std::atomic<uintptr_t> g_hwWatchRdramBase{0u};
    uintptr_t g_hwWatchHostAddrs[4]{0u, 0u, 0u, 0u};
    uint32_t g_hwWatchGuestOffsets[4]{0x00u, 0x04u, 0x10u, 0x14u};
    std::atomic<uint32_t> g_hwWatchHits{0u};
    std::atomic<int> g_hwWatchCurrentTid{0};
    std::atomic<uint64_t> g_hwWatchCurrentTick{0u};
    thread_local const R5900Context *g_hwWatchActiveCtx = nullptr;
    std::mutex g_hwWatchLogMutex;

    LONG CALLBACK basaraHwWatchVeh(PEXCEPTION_POINTERS info)
    {
        if (!info || !info->ExceptionRecord || !info->ContextRecord)
        {
            return EXCEPTION_CONTINUE_SEARCH;
        }
        if (info->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP)
        {
            return EXCEPTION_CONTINUE_SEARCH;
        }
        const DWORD64 dr6 = info->ContextRecord->Dr6;
        if ((dr6 & 0x0Full) == 0ull || g_hwWatchRdramBase.load(std::memory_order_relaxed) == 0u)
        {
            return EXCEPTION_CONTINUE_SEARCH;
        }

        const uint32_t hitIdx = g_hwWatchHits.fetch_add(1u, std::memory_order_relaxed);
        info->ContextRecord->Dr6 &= ~0x0Full;
        info->ContextRecord->EFlags |= 0x10000u; // X86 RF (Resume Flag): execute trapping store once
        if (hitIdx + 1u >= 8u)
        {
            info->ContextRecord->Dr7 = 0ull;
            info->ContextRecord->ContextFlags |= CONTEXT_DEBUG_REGISTERS;
        }

        if (hitIdx < 8u)
        {
            int slotHit = -1;
            for (int i = 0; i < 4; ++i)
            {
                if ((dr6 & (1ull << i)) != 0ull)
                {
                    slotHit = i;
                    break;
                }
            }
            const uintptr_t exeBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            const uintptr_t rip = static_cast<uintptr_t>(info->ContextRecord->Rip);
            const uintptr_t ripRva = (exeBase != 0u && rip >= exeBase) ? (rip - exeBase) : rip;
            const R5900Context *ctx = g_hwWatchActiveCtx;
            std::ostringstream oss;
            oss << "[stack-guard:hw-watch] hit=#" << hitIdx
                << " slot=" << slotHit
                << " guestOff=0x" << std::hex << (slotHit >= 0 ? g_hwWatchGuestOffsets[slotHit] : 0xFFFFFFFFu)
                << " ripRva=0x" << ripRva
                << " tid=" << std::dec << g_hwWatchCurrentTid.load(std::memory_order_relaxed)
                << " tick=" << g_hwWatchCurrentTick.load(std::memory_order_relaxed);
            if (ctx)
            {
                oss << std::hex
                    << " pc=0x" << ctx->pc
                    << " ra=0x" << getRegU32(ctx, 31)
                    << " sp=0x" << getRegU32(ctx, 29)
                    << " gp=0x" << getRegU32(ctx, 28)
                    << " v0=0x" << getRegU32(ctx, 2)
                    << " v1=0x" << getRegU32(ctx, 3)
                    << " a0=0x" << getRegU32(ctx, 4)
                    << " a1=0x" << getRegU32(ctx, 5)
                    << " a2=0x" << getRegU32(ctx, 6)
                    << " a3=0x" << getRegU32(ctx, 7)
                    << " t0=0x" << getRegU32(ctx, 8)
                    << " t1=0x" << getRegU32(ctx, 9)
                    << " t8=0x" << getRegU32(ctx, 24)
                    << " t9=0x" << getRegU32(ctx, 25)
                    << " s0=0x" << getRegU32(ctx, 16)
                    << " s1=0x" << getRegU32(ctx, 17)
                    << " s2=0x" << getRegU32(ctx, 18)
                    << " s3=0x" << getRegU32(ctx, 19)
                    << " s6=0x" << getRegU32(ctx, 22)
                    << " s7=0x" << getRegU32(ctx, 23)
                    << " fp=0x" << getRegU32(ctx, 30);
            }
            oss << " trace=" << ps2DispatchHistoryText() << std::dec;
            {
                std::lock_guard<std::mutex> lock(g_hwWatchLogMutex);
                std::cerr << oss.str() << std::endl;
            }
            ps2x::bug_catcher::reportAutoAnomaly(ps2x::bug_catcher::TriggerKind::StackGuard,
                                                 static_cast<uint64_t>(ctx ? ctx->pc : 0u) ^ 0x4857u,
                                                 oss.str());
        }
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    void armBasaraHwWriteWatchpointsOnCurrentThread(uint8_t *rdram)
    {
        if (!isBasaraStackGuardEnabled() || !rdram)
        {
            return;
        }
        static PVOID s_veh = AddVectoredExceptionHandler(1, &basaraHwWatchVeh);
        (void)s_veh;

        g_hwWatchGuestOffsets[0] = 0x00u;
        g_hwWatchGuestOffsets[1] = 0x04u;
        g_hwWatchGuestOffsets[2] = 0x10u;
        g_hwWatchGuestOffsets[3] = 0x14u;
        if (const char *custom = std::getenv("BASARA_WATCH_ADDR"); custom && *custom)
        {
            std::string s(custom);
            size_t pos = 0;
            int idx = 0;
            while (pos < s.size() && idx < 4)
            {
                const size_t comma = s.find(',', pos);
                const std::string tok = s.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
                pos = (comma == std::string::npos) ? s.size() : (comma + 1u);
                char *endp = nullptr;
                const uint32_t guestOff = static_cast<uint32_t>(std::strtoul(tok.c_str(), &endp, 0));
                if (endp && endp != tok.c_str())
                {
                    g_hwWatchGuestOffsets[idx++] = (guestOff & PS2_RAM_MASK) & ~3u;
                }
            }
        }
        for (int i = 0; i < 4; ++i)
        {
            g_hwWatchHostAddrs[i] = reinterpret_cast<uintptr_t>(rdram + g_hwWatchGuestOffsets[i]);
        }
        g_hwWatchHits.store(0u, std::memory_order_relaxed);
        g_hwWatchRdramBase.store(reinterpret_cast<uintptr_t>(rdram), std::memory_order_release);

        HANDLE targetThread = nullptr;
        if (DuplicateHandle(GetCurrentProcess(),
                            GetCurrentThread(),
                            GetCurrentProcess(),
                            &targetThread,
                            THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT,
                            FALSE,
                            0))
        {
            std::thread armer([targetThread]()
                              {
                                  if (SuspendThread(targetThread) != static_cast<DWORD>(-1))
                                  {
                                      CONTEXT hwCtx{};
                                      hwCtx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                                      if (GetThreadContext(targetThread, &hwCtx))
                                      {
                                          hwCtx.Dr0 = g_hwWatchHostAddrs[0];
                                          hwCtx.Dr1 = g_hwWatchHostAddrs[1];
                                          hwCtx.Dr2 = g_hwWatchHostAddrs[2];
                                          hwCtx.Dr3 = g_hwWatchHostAddrs[3];
                                          hwCtx.Dr6 = 0ull;
                                          DWORD64 dr7 = 0ull;
                                          for (int i = 0; i < 4; ++i)
                                          {
                                              if (g_hwWatchHostAddrs[i] != 0u)
                                              {
                                                  dr7 |= (1ull << (i * 2));        // L0..L3 local enable
                                                  dr7 |= (0x1ull << (16 + i * 4)); // RW=01 (data writes)
                                                  dr7 |= (0x3ull << (18 + i * 4)); // LEN=11 (4-byte aligned)
                                              }
                                          }
                                          hwCtx.Dr7 = dr7;
                                          const BOOL setOk = SetThreadContext(targetThread, &hwCtx);
                                          CONTEXT verifyCtx{};
                                          verifyCtx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                                          const BOOL getOk = GetThreadContext(targetThread, &verifyCtx);
                                          std::lock_guard<std::mutex> lock(g_hwWatchLogMutex);
                                          std::cerr << "[stack-guard] armed x64 HW write watchpoints set=" << setOk
                                                    << " get=" << getOk
                                                    << " guest=[0x" << std::hex << g_hwWatchGuestOffsets[0]
                                                    << ",0x" << g_hwWatchGuestOffsets[1]
                                                    << ",0x" << g_hwWatchGuestOffsets[2]
                                                    << ",0x" << g_hwWatchGuestOffsets[3]
                                                    << "] Dr7=0x" << verifyCtx.Dr7
                                                    << std::dec << std::endl;
                                      }
                                      ResumeThread(targetThread);
                                  }
                                  CloseHandle(targetThread);
                              });
            armer.join();
        }
    }
#endif
}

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
    constexpr auto kVBlankPeriod = std::chrono::microseconds(16667);
    constexpr auto kVBlankPeriodNtsc = std::chrono::nanoseconds(16683333);
    constexpr auto kVBlankDuration = std::chrono::microseconds(500);
    constexpr uint64_t kAlarmTickMicroseconds = 64u;
    constexpr uint32_t kDebugPublishDispatchInterval = 4096u;

    constexpr uint64_t microsecondsToEeCycles(uint64_t microseconds)
    {
        return (microseconds * EeScheduler::kEeClockHz + 999999ull) / 1000000ull;
    }

    constexpr uint64_t nanosecondsToEeCycles(uint64_t nanoseconds)
    {
        return (nanoseconds * EeScheduler::kEeClockHz + 500000000ull) / 1000000000ull;
    }

    std::chrono::nanoseconds eeCyclesToHostDuration(uint64_t cycles)
    {
        constexpr uint64_t kNanosecondsPerSecond = 1000000000ull;
        const uint64_t wholeSeconds = cycles / EeScheduler::kEeClockHz;
        const uint64_t remainingCycles = cycles % EeScheduler::kEeClockHz;
        const uint64_t remainingNanoseconds = (remainingCycles * kNanosecondsPerSecond + EeScheduler::kEeClockHz - 1u) / EeScheduler::kEeClockHz;
        return std::chrono::seconds(wholeSeconds) + std::chrono::nanoseconds(remainingNanoseconds);
    }

    constexpr uint64_t kVBlankPeriodCycles = microsecondsToEeCycles(16667u);
    constexpr uint64_t kVBlankPeriodCyclesNtsc = nanosecondsToEeCycles(16683333ull);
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
    : m_runtime(runtime), m_clock(runtime.m_eeClock)
{
    m_iopBatchEeCycles = 524288ull; // 65536 IOP cycles (~1.77 ms) per async IOP batch so VBlank/VU1 overlap before next wait.
    const char *forced = std::getenv("BASARA_IOP_BATCH_EE_CYCLES");
    if (!forced || !*forced)
    {
        forced = std::getenv("DON_IOP_BATCH_EE_CYCLES");
    }
    if (forced && *forced)
    {
        const unsigned long long val = std::strtoull(forced, nullptr, 0);
        if (val != 0ull)
        {
            m_iopBatchEeCycles = static_cast<uint64_t>(val);
        }
    }
}

EeScheduler::~EeScheduler()
{
    requestStop();
}

void EeScheduler::reset(uint8_t *rdram, const R5900Context &mainContext)
{
    m_executorThread = std::this_thread::get_id();
    m_rdram = rdram;
    m_readyQueues = {};
    m_threads.clear();
    m_currentThreadCachePtr = nullptr;
    m_currentThreadCacheId = 0;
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
    m_interruptsDeferred = false;
    m_unwinding = false;
    m_pendingEeTimerInterrupts = 0u;
    m_clock.eeCycle = 0u;
    m_iopPendingEeCycles = 0u;
    m_sliceEndCycle = kDefaultTimeSliceCycles;
    m_clock.quietCycles = 0u;
    m_clock.deferredCycles = 0u;
    m_clock.limitsChanged.store(true, std::memory_order_seq_cst);
    m_stopRequested.store(false, std::memory_order_release);
    m_clock.checkpointPending.store(false, std::memory_order_release);
    m_snapshotRequested.store(false, std::memory_order_release);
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
    main.context.vu0_vf[0] = _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f);
    main.context.vu0_r = _mm_castsi128_ps(_mm_set1_epi32(0x3F800000));
    main.context.vi[0] = 0;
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
    scheduleEvent(m_clock.eeCycle + kVBlankPeriodCycles,
                  std::chrono::steady_clock::now() + kVBlankPeriod,
                  EeEvent{EeEventType::VBlankStart, 0, 0});
    publishSnapshot();
}

void EeScheduler::run()
{
    assertExecutor();
    _mm_setcsr((_mm_getcsr() & ~0x6000u) | 0xE040u);
#if defined(_WIN32) && defined(_M_X64)
    armBasaraHwWriteWatchpointsOnCurrentThread(m_rdram);
#endif
    m_running.store(true, std::memory_order_release);

    while (!m_stopRequested.load(std::memory_order_acquire))
    {
        if (m_clock.checkpointPending.load(std::memory_order_acquire))
        {
            processPendingEvents();
        }
        if (m_stopRequested.load(std::memory_order_acquire))
        {
            break;
        }

        if (m_currentThreadId == 0)
        {
            GuestThread *next = selectReady();
            if (!next && m_pendingInvocations.empty())
            {
                copyMainContextToRuntime();
                publishIdleDebugContext();
                publishSnapshot();
                waitForEvent();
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
            try
            {
                completion(running->activeContext());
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
        // Patch 0034 / 0084: debug context is only published when explicitly requested.
        static const bool kPublishDebugContext = []()
        {
            const char *value = std::getenv("DON_EE_DEBUG_CONTEXT");
            return value != nullptr && value[0] != '\0' && value[0] != '0';
        }();
        if (kPublishDebugContext)
        {
            publishDebugContext(context);
        }

        if (context.pc == 0u)
        {
            if (!running->invocations.empty())
            {
                GuestInvocation completed = std::move(running->invocations.back());
                running->invocations.pop_back();
                if (completed.onComplete)
                {
                    try
                    {
                        completed.onComplete(completed.context, running->activeContext());
                    }
                    catch (const EeDispatcherTransfer &)
                    {
                    }
                }
                continue;
            }
            if (running->id > 0 && isBasaraPerfEnabled())
            {
                std::cerr << "[EE:TH] Dormant(pc=0) id=" << running->id
                          << " entry=0x" << std::hex << running->entry
                          << " ra=0x" << getRegU32(&context, 31)
                          << " sp=0x" << getRegU32(&context, 29)
                          << " v0=0x" << getRegU32(&context, 2)
                          << " a0=0x" << getRegU32(&context, 4)
                          << " s0=0x" << getRegU32(&context, 16)
                          << " s1=0x" << getRegU32(&context, 17)
                          << " trace=" << ps2DispatchHistoryText()
                          << std::dec << std::endl;
            }
            makeDormant(*running);
            m_currentThreadId = 0;
            copyMainContextToRuntime();
            publishIdleDebugContext();
            publishSnapshot();
            continue;
        }

        // Patch 0041: defer hardware interrupt invocations while guest has interrupts disabled (DI ... EI).
        if (!m_pendingInvocations.empty() && running->invocations.empty() &&
            isInterruptInvocation(m_pendingInvocations.front()) && !interruptsEnabled(context))
        {
            m_interruptsDeferred = true;
        }
        else if (!m_pendingInvocations.empty() && running->invocations.empty())
        {
            m_interruptsDeferred = false;
            GuestInvocation invocation = std::move(m_pendingInvocations.front());
            m_pendingInvocations.pop_front();
            if (getRegU32(&invocation.context, 29) == 0u)
            {
                SET_GPR_U32(&invocation.context, 29, invocationStackTop());
            }
            running->invocations.push_back(std::move(invocation));
            continue;
        }

        PS2Runtime::RecompiledFunction function = nullptr;
        {
            const uint32_t pc = context.pc;
            const uint32_t slot = (pc - g_ps2RecompiledFunctionTableBase) >> 2;
            if ((pc & 3u) == 0u &&
                pc >= g_ps2RecompiledFunctionTableBase &&
                pc < g_ps2RecompiledFunctionTableEnd &&
                slot < g_ps2RecompiledFunctionTableSlotCount)
            {
                function = g_ps2RecompiledFunctionTable[slot];
                if (function != nullptr && g_ps2DispatchHistoryEnabled)
                {
                    ps2PushDispatchPc(pc);
                }
            }
        }
        if (function == nullptr && ps2_interpreter::canInterpret(context.pc))
        {
            // Fallback R5900 interpreter for dynamic overlays (e.g. SNR2) and analysis gaps.
            function = &ps2_interpreter::interpretGuest;
        }
        else if (function == nullptr)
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

        if (checkpointDue(kGuestDispatchCycles))
        {
            continue;
        }

        try
        {
            ps2UpdateCop0Count(&context);
            context.vu0_vf[0] = _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f);
            context.vi[0] = 0;
            if (_mm_movemask_ps(_mm_cmpeq_ps(context.vu0_r, _mm_setzero_ps())) == 0xF)
            {
                context.vu0_r = _mm_castsi128_ps(_mm_set1_epi32(0x3F800000));
            }
            m_insideInterrupt = !running->invocations.empty() && running->invocations.back().kind == GuestInvocationKind::Interrupt;
            m_unwinding = false; // Patch 0054: any unwinding has now reached the run loop.
            m_guestExecuting.store(true, std::memory_order_release);
            {
                EeProfScope runProf(g_profEeRunUs);
#if defined(_WIN32) && defined(_M_X64)
                if (isBasaraStackGuardEnabled())
                {
                    g_hwWatchActiveCtx = &context;
                    g_hwWatchCurrentTid.store(running->id, std::memory_order_relaxed);
                    g_hwWatchCurrentTick.store(m_vsyncTick, std::memory_order_relaxed);
                }
#endif
                const uint32_t entryPc = context.pc;
                function(m_rdram, &context, &m_runtime);
#if defined(_WIN32) && defined(_M_X64)
                if (isBasaraStackGuardEnabled())
                {
                    ps2CheckStackAndZeroPageGuard(m_rdram, &context, running->id, m_vsyncTick, "eeRunSlice");
                    g_hwWatchActiveCtx = nullptr;
                }
#endif
                if (context.pc == entryPc && !m_unwinding && ps2IsNativeFunction(entryPc))
                {
                    context.pc = getRegU32(&context, 31);
                }
            }
            m_guestExecuting.store(false, std::memory_order_release);
            m_insideInterrupt = false;
        }
        catch (const EeDispatcherTransfer &)
        {
#if defined(_WIN32) && defined(_M_X64)
            g_hwWatchActiveCtx = nullptr;
#endif
            m_guestExecuting.store(false, std::memory_order_release);
            m_insideInterrupt = false;
        }
        catch (...)
        {
#if defined(_WIN32) && defined(_M_X64)
            g_hwWatchActiveCtx = nullptr;
#endif
            m_guestExecuting.store(false, std::memory_order_release);
            m_running.store(false, std::memory_order_release);
            publishSnapshot();
            throw;
        }

        if (m_clock.checkpointPending.load(std::memory_order_acquire))
        {
            processPendingEvents();
        }
        if (m_rescheduleRequested && m_currentThreadId != 0)
        {
            GuestThread *preempted = currentThread();
            assert(preempted != nullptr);
            enqueueReady(*preempted, !m_timeSliceExpired);
            m_currentThreadId = 0;
            m_rescheduleRequested = false;
            m_timeSliceExpired = false;
        }
    }

    m_guestExecuting.store(false, std::memory_order_release);
    m_running.store(false, std::memory_order_release);
    copyMainContextToRuntime();
    publishSnapshot();
}

void EeScheduler::requestStop()
{
    m_stopRequested.store(true, std::memory_order_release);
    m_clock.checkpointPending.store(true, std::memory_order_release);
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
        m_clock.checkpointPending.store(true, std::memory_order_release);
    }
    m_eventCv.notify_one();
}

bool EeScheduler::interruptsEnabled(const R5900Context &context) noexcept
{
    // Patch 0041: EIE (bit 16), IE (bit 0), and neither EXL (bit 1) nor ERL (bit 2).
    const uint32_t status = context.cop0_status;
    return (status & 0x10000u) != 0u && (status & 0x1u) != 0u && (status & 0x6u) == 0u;
}

bool EeScheduler::isInterruptInvocation(const GuestInvocation &invocation) noexcept
{
    return invocation.kind == GuestInvocationKind::Interrupt || invocation.kind == GuestInvocationKind::Alarm ||
           invocation.kind == GuestInvocationKind::GsCallback;
}

bool EeScheduler::checkpointDue(uint32_t cycles) noexcept
{
    m_clock.limitsChanged.exchange(false, std::memory_order_seq_cst);
    const bool due = checkpointDueFull(cycles);
    m_clock.quietCycles = due ? 0u : quietCycles();
    return due;
}

uint64_t EeScheduler::quietCycles() const noexcept
{
    if (m_interruptsDeferred || m_pendingEeTimerInterrupts != 0u || m_clock.eeCycle >= m_sliceEndCycle)
    {
        return 0u;
    }
    uint64_t quiet = m_sliceEndCycle - m_clock.eeCycle;
    const uint64_t nextEventCycle = m_nextDeadlineCycle.load(std::memory_order_acquire);
    if (nextEventCycle != 0u)
    {
        quiet = nextEventCycle > m_clock.eeCycle ? std::min(quiet, nextEventCycle - m_clock.eeCycle) : 0u;
    }
    quiet = std::min(quiet, m_runtime.memory().eeTimerQuietCycles());
    const uint64_t iopQuiet = (m_iopPendingEeCycles < m_iopBatchEeCycles)
                                  ? (m_iopBatchEeCycles - m_iopPendingEeCycles)
                                  : 0u;
    return std::min(quiet, iopQuiet);
}

void EeScheduler::syncDeferredCycles(bool limitsChanged) noexcept
{
    if (m_clock.deferredCycles != 0u)
    {
        const uint64_t deferred = m_clock.deferredCycles;
        m_clock.deferredCycles = 0u;
        m_pendingEeTimerInterrupts |= m_runtime.memory().advanceEeTimers(deferred);
        m_iopPendingEeCycles += deferred;
        if (m_iopPendingEeCycles >= m_iopBatchEeCycles)
        {
            flushIopDebt();
        }
        if (m_pendingEeTimerInterrupts != 0u)
        {
            m_clock.checkpointPending.store(true, std::memory_order_release);
        }
    }
    if (limitsChanged || m_pendingEeTimerInterrupts != 0u)
    {
        m_clock.quietCycles = 0u;
    }
}

bool EeScheduler::checkpointDueFull(uint32_t cycles) noexcept
{
    accountCycles(cycles);
    const bool due = slowPathCheckpoint();
    m_unwinding = due;
    return due;
}

bool EeScheduler::slowPathCheckpoint() noexcept
{
    if (m_snapshotRequested.exchange(false, std::memory_order_acq_rel))
    {
        copyMainContextToRuntime();
        publishSnapshot();
    }

    // Patch 0041: if a hardware interrupt was deferred inside DI ... EI, wake when interrupts re-enable.
    if (m_interruptsDeferred)
    {
        const GuestThread *deferredFor = currentThread();
        if (deferredFor == nullptr || m_pendingInvocations.empty() ||
            interruptsEnabled(deferredFor->activeContext()))
        {
            m_interruptsDeferred = false;
            m_clock.checkpointPending.store(true, std::memory_order_release);
        }
    }

    if (m_clock.checkpointPending.load(std::memory_order_acquire) ||
        m_stopRequested.load(std::memory_order_acquire))
    {
        m_unwinding = true;
        return true;
    }

    const uint64_t nextEventCycle = m_nextDeadlineCycle.load(std::memory_order_acquire);
    if (nextEventCycle != 0u && m_clock.eeCycle >= nextEventCycle)
    {
        m_clock.checkpointPending.store(true, std::memory_order_release);
        m_unwinding = true;
        return true;
    }

    if (m_clock.eeCycle < m_sliceEndCycle)
    {
        return false;
    }

    const GuestThread *running = currentThread();
    // Patch 0041: do not preempt a guest thread inside a DI ... EI critical section.
    if (running != nullptr && !interruptsEnabled(running->activeContext()))
    {
        m_sliceEndCycle = m_clock.eeCycle + kInterruptRecheckCycles;
        return false;
    }
    if (running != nullptr && hasReadyAtOrAbovePriority(running->currentPriority))
    {
        m_rescheduleRequested = true;
        m_timeSliceExpired = true;
        m_clock.checkpointPending.store(true, std::memory_order_release);
        m_unwinding = true;
        return true;
    }

    renewTimeSlice();
    return false;
}

void EeScheduler::flushIopDebt() noexcept
{
    syncDeferredCycles(false);
    const uint64_t debt = m_iopPendingEeCycles;
    if (debt == 0u)
    {
        return;
    }
    assertExecutor();
    m_iopPendingEeCycles = 0u;
    if (!isBasaraPerfEnabled())
    {
        m_runtime.advanceIopEeCycles(debt);
        return;
    }
    const auto t0 = std::chrono::steady_clock::now();
    m_runtime.advanceIopEeCycles(debt);
    const auto dtUs = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
    static uint64_t s_iopUsAccum = 0u;
    static uint64_t s_iopDebtAccum = 0u;
    static uint64_t s_iopCalls = 0u;
    s_iopUsAccum += static_cast<uint64_t>(dtUs);
    s_iopDebtAccum += debt;
    ++s_iopCalls;
    static uint64_t s_lastReportTick = 0u;
    if (m_vsyncTick >= s_lastReportTick + 60u)
    {
        std::cerr << "[perf:iop] vsync=" << m_vsyncTick
                  << " iop_ms=" << (s_iopUsAccum / 1000u)
                  << " calls=" << s_iopCalls
                  << " debtEe=" << s_iopDebtAccum
                  << '\n';
        s_iopUsAccum = 0u;
        s_iopDebtAccum = 0u;
        s_iopCalls = 0u;
        s_lastReportTick = m_vsyncTick;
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
    if (isBasaraPerfEnabled())
    {
        std::cerr << "[EE:TH] Create id=" << id
                  << " entry=0x" << std::hex << params.entry
                  << " sp=0x" << (params.stack + params.stackSize)
                  << " prio=" << std::dec << params.priority << std::endl;
    }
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
    m_currentThreadCachePtr = nullptr;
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

    target->context = R5900Context{};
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
    if (isBasaraPerfEnabled())
    {
        std::cerr << "[EE:TH] Start id=" << id
                  << " entry=0x" << std::hex << target->entry
                  << " arg=0x" << arg
                  << " sp=0x" << stackTop
                  << " prio=" << std::dec << target->currentPriority << std::endl;
    }
    requestPreemptionIfHigher(*target, interruptSafe);
    publishSnapshot();
    return KE_OK;
}

[[noreturn]] void EeScheduler::exitCurrent(bool deleteThreadRecord)
{
    assertExecutor();
    GuestThread *exiting = currentThread();
    assert(exiting != nullptr);
    const int id = exiting->id;
    if (isBasaraPerfEnabled())
    {
        std::cerr << "[EE:TH] ExitCurrent id=" << id
                  << " del=" << deleteThreadRecord
                  << " entry=0x" << std::hex << exiting->entry
                  << " pc=0x" << exiting->activeContext().pc
                  << " ra=0x" << getRegU32(&exiting->activeContext(), 31)
                  << " sp=0x" << getRegU32(&exiting->activeContext(), 29)
                  << " v0=0x" << getRegU32(&exiting->activeContext(), 2)
                  << " trace=" << ps2DispatchHistoryText()
                  << std::dec << std::endl;
    }
    const uint32_t ownedStack = deleteThreadRecord && exiting->ownsStack ? exiting->stack : 0u;
    makeDormant(*exiting);
    m_currentThreadId = 0;
    if (deleteThreadRecord && id != kMainThreadId)
    {
        m_currentThreadCachePtr = nullptr;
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

    // Suspends do not nest on the console: a second SuspendThread of a suspended thread changes nothing, so one
    // ResumeThread makes it ready (the CRI server thread is suspended by two vertical-blank threads and resumed
    // once per loop, and runs once per blank: journal 034). Patch 0063.
    if (target->status == EeThreadStatus::Suspended || target->status == EeThreadStatus::WaitingSuspended)
    {
        return KE_OK;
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

// Like WakeupThread below, answers the thread id on success (the EE kernel's answer): the game's CRI library
// wakes its server thread with `if (ResumeThread(t) == t) WakeupThread(t)` (0x315940). Patch 0063.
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
        return target->id;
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
    return target->id;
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
    return target->id;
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
            for (int p = 0; p < target->currentPriority; ++p)
            {
                if (!m_readyQueues[p].empty())
                {
                    m_rescheduleRequested = true;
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
        enqueueReady(*self);
        m_currentThreadId = 0;
        m_rescheduleRequested = true;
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
    if (interruptSafe || m_insideInterrupt || !m_rescheduleRequested)
    {
        return;
    }
    if (m_currentThreadId != 0)
    {
        GuestThread *self = currentThread();
        assert(self != nullptr);
        enqueueReady(*self, true);
        m_currentThreadId = 0;
    }
    m_rescheduleRequested = false;
    m_timeSliceExpired = false;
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
    m_semaphores.emplace(id, std::move(semaphore));
    if (isBasaraPerfEnabled())
    {
        std::cout << "[EE:SEMA] Created sema id=" << id << " init=" << initCount << " max=" << maxCount << " attr=" << attr << std::endl;
    }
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
    if (id == 20 && isBasaraPerfEnabled())
    {
        static uint32_t s_sema20Log = 0u;
        if (s_sema20Log++ < 8u)
        {
            const GuestThread *self = currentThread();
            std::cerr << "[EE:SEMA20] Signal by th=" << (self ? self->id : 0)
                      << " waiters=" << object->waiters.size()
                      << " count=" << object->count
                      << " ra=0x" << std::hex << (self ? getRegU32(&self->activeContext(), 31) : 0u)
                      << std::dec << std::endl;
        }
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
    scheduleEvent(m_clock.eeCycle + tickCount * kAlarmTickCycles,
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
    m_clock.checkpointPending.store(true, std::memory_order_release);
}

[[noreturn]] void EeScheduler::invokeCurrent(GuestInvocation invocation)
{
    assertExecutor();
    GuestThread *owner = currentThread();
    assert(owner != nullptr);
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
    const uint32_t top = m_runtime.reserveAsyncCallbackStack(kInvocationStackSize, 16u);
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
    if (isBasaraPerfEnabled())
    {
        static uint32_t s_irqAddLog = 0u;
        if (s_irqAddLog++ < 12u)
        {
            std::cout << "[EE:IRQ] Added " << (dmac ? "DMAC" : "INTC")
                      << " id=" << id << " cause=" << cause
                      << " fn=0x" << std::hex << handler << std::dec
                      << " hasFn=" << (m_runtime.hasFunction(handler) ? 1 : 0)
                      << std::endl;
        }
    }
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
    const uint32_t mask = dmac ? m_enabledDmacMask : m_enabledIntcMask;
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
            (m_runtime.hasFunction(handler.handler) || ps2_interpreter::canInterpret(handler.handler)))
        {
            matching.push_back(handler);
        }
    }
    std::sort(matching.begin(), matching.end(), [](const EeIrqHandler &left, const EeIrqHandler &right)
              { return left.order < right.order; });
    for (const EeIrqHandler &handler : matching)
    {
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
    if (m_currentThreadCachePtr != nullptr && m_currentThreadCacheId == m_currentThreadId)
    {
        return m_currentThreadCachePtr;
    }
    GuestThread *found = thread(m_currentThreadId);
    m_currentThreadCachePtr = found;
    m_currentThreadCacheId = m_currentThreadId;
    return found;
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
    m_snapshotRequested.store(true, std::memory_order_release);
    m_clock.checkpointPending.store(true, std::memory_order_release);
    std::lock_guard lock(m_snapshotMutex);
    return m_snapshot;
}

void EeScheduler::publishSnapshot()
{
    EeProfScope snapProf(g_profSnapUs);
    EeKernelSnapshot next{};
    next.sequence = ++m_snapshotSequence;
    next.eeCycle = m_clock.eeCycle;
    next.sliceEndCycle = m_sliceEndCycle;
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
        m_clock.checkpointPending.store(true, std::memory_order_release);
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
    enqueueReady(*self, !m_timeSliceExpired);
    m_currentThreadId = 0;
    m_rescheduleRequested = false;
    m_timeSliceExpired = false;
}

void EeScheduler::processPendingEvents()
{
    assertExecutor();
    if (basara::settings::isGamePaused() && !m_stopRequested.load(std::memory_order_acquire))
    {
        std::unique_lock lock(m_eventMutex);
        pauseWhileMenuOpenLocked(m_eventCv, m_deadlines, m_stopRequested, lock);
    }
    syncDeferredCycles(false);
    if (!m_clock.checkpointPending.load(std::memory_order_acquire))
    {
        return;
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
    std::deque<EeEvent> pending;
    {
        std::lock_guard lock(m_eventMutex);
        pending.swap(m_events);
    }
    for (const EeEvent &event : pending)
    {
        processEvent(event);
    }

    {
        std::lock_guard lock(m_eventMutex);
        const uint64_t nextEventCycle = m_nextDeadlineCycle.load(std::memory_order_acquire);
        const bool cycleEventDue = nextEventCycle != 0u && m_clock.eeCycle >= nextEventCycle;
        const bool pendingWork = !m_events.empty() || cycleEventDue || m_stopRequested.load(std::memory_order_acquire);
        m_clock.checkpointPending.store(pendingWork, std::memory_order_release);
    }
    applyPendingPreemption();
}

void EeScheduler::processDueDeadlines()
{
    for (;;)
    {
        std::vector<ScheduledEvent> due;
        std::chrono::steady_clock::time_point pacingDeadline{};
        {
            std::unique_lock lock(m_eventMutex);
            if (basara::settings::isGamePaused() && !m_stopRequested.load(std::memory_order_acquire))
            {
                pauseWhileMenuOpenLocked(m_eventCv, m_deadlines, m_stopRequested, lock);
                continue;
            }
            const auto now = std::chrono::steady_clock::now();
            for (const ScheduledEvent &item : m_deadlines)
            {
                if (item.deadlineCycle <= m_clock.eeCycle &&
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
                const int ffScale = basara::settings::activeFastForwardScale();
                auto effectiveDeadline = pacingDeadline;
                if (ffScale > 1)
                {
                    effectiveDeadline = now + (pacingDeadline - now) / ffScale;
                }
                EeProfScope waitProf(g_profEeWaitUs);
                m_eventCv.wait_until(lock, effectiveDeadline, [this]()
                                     { return !m_events.empty() ||
                                              m_stopRequested.load(std::memory_order_acquire); });
                if (!m_events.empty() || m_stopRequested.load(std::memory_order_acquire))
                {
                    updateNextDeadline();
                    return;
                }
            }

            // Patch 0038: process every event whose emulated cycle has been reached once the host
            // has waited for the earliest pacing deadline.
            auto firstFuture = std::partition(m_deadlines.begin(), m_deadlines.end(),
                                              [this](const ScheduledEvent &item)
                                              { return item.deadlineCycle <= m_clock.eeCycle; });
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

        const auto postDispatchNow = std::chrono::steady_clock::now();
        for (ScheduledEvent &scheduled : due)
        {
            if (scheduled.event.type == EeEventType::VBlankStart)
            {
                // Rebase late host deadlines after long load/shader stalls. If the stall exceeds
                // 120 ms (boot ELF/overlay init or big MC/shader hit), re-anchor cleanly at "now"
                // so VBlankEnd doesn't fire retroactively and audio buffers can refill normally.
                const int ffScale = basara::settings::activeFastForwardScale();
                const bool ntscPacing = basara::settings::framePacing();
                const auto basePeriod = ntscPacing
                                            ? std::chrono::duration_cast<std::chrono::steady_clock::duration>(kVBlankPeriodNtsc)
                                            : std::chrono::duration_cast<std::chrono::steady_clock::duration>(kVBlankPeriod);
                const uint64_t vbPeriodCycles = ntscPacing ? kVBlankPeriodCyclesNtsc : kVBlankPeriodCycles;
                const auto hostVbPeriod = basePeriod / ffScale;
                const auto hostVbDur = kVBlankDuration / ffScale;
                const auto minAnchor = postDispatchNow - hostVbPeriod;
                const auto slip = postDispatchNow - scheduled.hostDeadline;
                const auto anchor = (slip > std::chrono::milliseconds(120))
                                        ? postDispatchNow
                                        : ((scheduled.hostDeadline < minAnchor) ? minAnchor : scheduled.hostDeadline);
                scheduleEvent(scheduled.deadlineCycle + kVBlankDurationCycles,
                              anchor + hostVbDur,
                              EeEvent{EeEventType::VBlankEnd, 0, m_vsyncTick + 1u});
                scheduleEvent(scheduled.deadlineCycle + vbPeriodCycles,
                              anchor + hostVbPeriod,
                              EeEvent{EeEventType::VBlankStart, 0, 0});
                if (isBasaraPerfEnabled())
                {
                    static auto s_prevVbStart = postDispatchNow;
                    static bool s_hasPrevVb = false;
                    static uint64_t s_prevRun = 0, s_prevWait = 0, s_prevIopWait = 0, s_prevSnap = 0, s_prevDue = 0, s_prevGsDraw = 0, s_prevGsUp = 0, s_prevVu1 = 0, s_prevVif1 = 0;
                    const uint64_t vbDeltaUs = s_hasPrevVb
                        ? static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(postDispatchNow - s_prevVbStart).count())
                        : 0u;
                    s_prevVbStart = postDispatchNow;
                    s_hasPrevVb = true;
                    updateAtomicMaxUs(g_profMaxVbUs, vbDeltaUs);

                    const uint64_t curRun = g_profEeRunUs.load(std::memory_order_relaxed);
                    const uint64_t curWait = g_profEeWaitUs.load(std::memory_order_relaxed);
                    const uint64_t curIopWait = g_profIopWaitUs.load(std::memory_order_relaxed);
                    const uint64_t curSnap = g_profSnapUs.load(std::memory_order_relaxed);
                    const uint64_t curDue = g_profDueDispUs.load(std::memory_order_relaxed);
                    const uint64_t curGsDraw = g_profGsDrawUs.load(std::memory_order_relaxed);
                    const uint64_t curGsUp = g_profGsUploadUs.load(std::memory_order_relaxed);
                    const uint64_t curVu1 = g_profVu1Us.load(std::memory_order_relaxed);
                    const uint64_t curVif1 = g_profVif1Us.load(std::memory_order_relaxed);

                    if (m_vsyncTick > 120u && vbDeltaUs > g_worstVbStall.vbUs)
                    {
                        auto deltaFn = [](uint64_t cur, uint64_t prev) noexcept { return cur >= prev ? (cur - prev) : cur; };
                        g_worstVbStall.vsync = m_vsyncTick + 1u;
                        g_worstVbStall.vbUs = vbDeltaUs;
                        g_worstVbStall.lateUs = (postDispatchNow > scheduled.hostDeadline)
                            ? static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(postDispatchNow - scheduled.hostDeadline).count())
                            : 0u;
                        g_worstVbStall.slipUs = (scheduled.hostDeadline < minAnchor)
                            ? static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(minAnchor - scheduled.hostDeadline).count())
                            : 0u;
                        g_worstVbStall.eeRunUs = deltaFn(curRun, s_prevRun);
                        g_worstVbStall.eeWaitUs = deltaFn(curWait, s_prevWait);
                        g_worstVbStall.iopWaitUs = deltaFn(curIopWait, s_prevIopWait);
                        g_worstVbStall.snapUs = deltaFn(curSnap, s_prevSnap);
                        g_worstVbStall.dueDispUs = deltaFn(curDue, s_prevDue);
                        g_worstVbStall.gsDrawUs = deltaFn(curGsDraw, s_prevGsDraw);
                        g_worstVbStall.gsUpUs = deltaFn(curGsUp, s_prevGsUp);
                        g_worstVbStall.vu1Us = deltaFn(curVu1, s_prevVu1);
                        g_worstVbStall.vif1Us = deltaFn(curVif1, s_prevVif1);
                    }
                    s_prevRun = curRun;
                    s_prevWait = curWait;
                    s_prevIopWait = curIopWait;
                    s_prevSnap = curSnap;
                    s_prevDue = curDue;
                    s_prevGsDraw = curGsDraw;
                    s_prevGsUp = curGsUp;
                    s_prevVu1 = curVu1;
                    s_prevVif1 = curVif1;
                }
            }
            {
                EeProfScope dueProf(g_profDueDispUs);
                processEvent(scheduled.event);
            }
        }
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
        // flushIopDebt() already drained slice N-1 and enqueued slice N async onto IopThread (matches 0078-iop-thread).
        flushIopDebt();
        ++m_vsyncTick;
        ps2SampleBasaraPeeks(m_rdram, m_vsyncTick);
        if (isBasaraStackGuardEnabled())
        {
            ps2CheckStackAndZeroPageGuard(m_rdram, nullptr, m_currentThreadId, m_vsyncTick, "VBlankStart");
        }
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
            }
        }
        m_vsyncFlagAddress = 0u;
        m_vsyncTickAddress = 0u;
        completeVSync(m_vsyncTick);
        if (GuestThread *main = thread(kMainThreadId))
        {
            if ((main->status == EeThreadStatus::Waiting || main->status == EeThreadStatus::WaitingSuspended) &&
                main->wait.reason == EeWaitReason::Sleep)
            {
                makeReady(*main, KE_OK, false);
            }
        }
        if (m_gsVSyncCallback != 0u &&
            (m_runtime.hasFunction(m_gsVSyncCallback) || ps2_interpreter::canInterpret(m_gsVSyncCallback)))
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
    {
        if (!isBasaraPerfEnabled())
        {
            if (!ps2x::mtvu::enqueuePresentLatch(&m_runtime.memory()))
            {
                m_runtime.gs().latchHostPresentationFrame();
            }
            dispatchIrq(false, 3u);
            break;
        }
        const auto t0 = std::chrono::steady_clock::now();
        if (!ps2x::mtvu::enqueuePresentLatch(&m_runtime.memory()))
        {
            m_runtime.gs().latchHostPresentationFrame();
        }
        const auto dtUs = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
        static uint64_t s_gsUsAccum = 0u;
        static auto s_wallStart = std::chrono::steady_clock::now();
        s_gsUsAccum += static_cast<uint64_t>(dtUs);
        if ((m_vsyncTick % 60u) == 0u && m_vsyncTick > 0u)
        {
            const auto reportNow = std::chrono::steady_clock::now();
            const auto wallUs = std::chrono::duration_cast<std::chrono::microseconds>(reportNow - s_wallStart).count();
            s_wallStart = reportNow;
            const auto wallMs = wallUs / 1000;
            const uint64_t eeRunMs = g_profEeRunUs.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t eeWaitMs = g_profEeWaitUs.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t iopWaitMs = g_profIopWaitUs.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t maxIopWaitUs = g_profMaxIopWaitUs.exchange(0u, std::memory_order_relaxed);
            const uint64_t maxVbUs = g_profMaxVbUs.exchange(0u, std::memory_order_relaxed);
            const uint64_t snapMs = g_profSnapUs.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t dispMs = g_profDueDispUs.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t dmaGatherMs = g_profDmaGatherUs.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t gifArbMs = g_profGifArbiterUs.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t gsUpMs = g_profGsUploadUs.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t gsDrawMs = g_profGsDrawUs.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t mcMs = g_profMcUs.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t vif1Ms = g_profVif1Us.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t vu1Ms = g_profVu1Us.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t vu1Kicks = g_profVu1Kicks.exchange(0u, std::memory_order_relaxed);
            const uint64_t vu1Cycles = g_profVu1Cycles.exchange(0u, std::memory_order_relaxed);
            const uint64_t vu0Ms = g_profVu0Us.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t vu0Kicks = g_profVu0Kicks.exchange(0u, std::memory_order_relaxed);
            const uint64_t vu0Cycles = g_profVu0Cycles.exchange(0u, std::memory_order_relaxed);
            const uint64_t gifDrainMs = g_profGifDrainUs.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t xgkickMs = g_profXgkickUs.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t mtvuWaitMs = g_profMtvuWaitUs.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t mtvuWaitCalls = g_profMtvuWaitCalls.exchange(0u, std::memory_order_relaxed);
            const uint64_t gsRingWaitMs = g_profGsRingWaitUs.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t gsWorkTotalMs = g_profGsWorkTotalUs.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t gsWorkSubmitMs = g_profGsWorkSubmitUs.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t gsWorkClutMs = g_profGsWorkClutUs.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t gsWorkPresMs = g_profGsWorkPresUs.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t gsWorkFlushMs = g_profGsWorkFlushUs.exchange(0u, std::memory_order_relaxed) / 1000u;
            const uint64_t vif1SlowUnpacks = g_profVif1SlowUnpacks.exchange(0u, std::memory_order_relaxed);
            const uint64_t vif1DirectMs = g_profVif1DirectUs.exchange(0u, std::memory_order_relaxed) / 1000u;
            static uint64_t s_lastInterpInsns = 0u;
            const uint64_t totalInterpInsns = ps2_interpreter::interpretedInstructionCount();
            const uint64_t deltaInterpInsns = totalInterpInsns - s_lastInterpInsns;
            s_lastInterpInsns = totalInterpInsns;

            std::ostringstream ss;
            ss << "[perf:frame] vsync=" << m_vsyncTick
               << " wall_60f_ms=" << wallMs
               << " gs_present_ms=" << (s_gsUsAccum / 1000u)
               << " max_vb_ms=" << (static_cast<double>(maxVbUs) / 1000.0)
               << " max_iop_w_ms=" << (static_cast<double>(maxIopWaitUs) / 1000.0)
               << " fps=" << (wallUs > 0 ? (60000000.0 / static_cast<double>(wallUs)) : 0.0) << '\n'
               << "[perf:detail] ee_run=" << eeRunMs << "ms"
               << " ee_wait=" << eeWaitMs << "ms"
               << " iop_wait=" << iopWaitMs << "ms"
               << " snap=" << snapMs << "ms"
               << " disp=" << dispMs << "ms"
               << " dma_gather=" << dmaGatherMs << "ms"
               << " gif_arb=" << gifArbMs << "ms"
               << " gs_up=" << gsUpMs << "ms"
               << " gs_draw=" << gsDrawMs << "ms"
               << " mc=" << mcMs << "ms\n"
               << "[perf:gfx] vif1=" << vif1Ms << "ms"
               << " vu1=" << vu1Ms << "ms"
               << " vu1_kicks=" << vu1Kicks
               << " vu1_cyc=" << vu1Cycles
               << " vu0=" << vu0Ms << "ms"
               << " vu0_kicks=" << vu0Kicks
               << " vu0_cyc=" << vu0Cycles
               << " gif_drain=" << gifDrainMs << "ms"
               << " xgkick=" << xgkickMs << "ms"
               << " gs_ring_w=" << gsRingWaitMs << "ms"
               << " mtvu_wait=" << mtvuWaitMs << "ms(" << mtvuWaitCalls << ")"
               << " vif1_slow=" << vif1SlowUnpacks
               << " vif_dir=" << vif1DirectMs << "ms"
               << " interp_insns=" << deltaInterpInsns << '\n'
               << "[perf:gs] total=" << gsWorkTotalMs << "ms"
               << " submit=" << gsWorkSubmitMs << "ms"
               << " draw=" << gsDrawMs << "ms"
               << " up=" << gsUpMs << "ms"
               << " clut=" << gsWorkClutMs << "ms"
               << " pres=" << gsWorkPresMs << "ms"
               << " flush=" << gsWorkFlushMs << "ms\n";
            if (g_worstVbStall.vbUs > 28000u)
            {
                const WorstVbStall w = g_worstVbStall;
                ss << "[perf:worst] vsync=" << w.vsync
                   << " vb_ms=" << (static_cast<double>(w.vbUs) / 1000.0)
                   << " late_ms=" << (static_cast<double>(w.lateUs) / 1000.0)
                   << " slip_ms=" << (static_cast<double>(w.slipUs) / 1000.0)
                   << " ee_run=" << (static_cast<double>(w.eeRunUs) / 1000.0) << "ms"
                   << " ee_wait=" << (static_cast<double>(w.eeWaitUs) / 1000.0) << "ms"
                   << " iop_w=" << (static_cast<double>(w.iopWaitUs) / 1000.0) << "ms"
                   << " snap=" << (static_cast<double>(w.snapUs) / 1000.0) << "ms"
                   << " disp=" << (static_cast<double>(w.dueDispUs) / 1000.0) << "ms"
                   << " gs_draw=" << (static_cast<double>(w.gsDrawUs) / 1000.0) << "ms"
                   << " gs_up=" << (static_cast<double>(w.gsUpUs) / 1000.0) << "ms"
                   << " vu1=" << (static_cast<double>(w.vu1Us) / 1000.0) << "ms"
                   << " vif1=" << (static_cast<double>(w.vif1Us) / 1000.0) << "ms\n";
            }
            g_worstVbStall = {};
            std::cerr << ss.str();
            s_gsUsAccum = 0u;
        }
        dispatchIrq(false, 3u);
        break;
    }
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
}

void EeScheduler::waitForEvent()
{
    syncDeferredCycles(false);
    flushIopDebt();
    bool hasIopWakeableWaiter = false;
    for (const auto &entry : m_threads)
    {
        const GuestThread &gt = entry.second;
        if (gt.status == EeThreadStatus::Waiting || gt.status == EeThreadStatus::WaitingSuspended)
        {
            if (gt.wait.reason == EeWaitReason::Semaphore ||
                gt.wait.reason == EeWaitReason::EventFlag ||
                gt.wait.reason == EeWaitReason::External ||
                gt.wait.reason == EeWaitReason::Mpeg)
            {
                hasIopWakeableWaiter = true;
                break;
            }
        }
    }
    if (hasIopWakeableWaiter)
    {
        waitIopWorkerTimed([this]() noexcept { m_runtime.advanceIopEeCycles(0u); }, m_vsyncTick, "iop_wait_idle");
    }
    EeProfScope waitProf(g_profEeWaitUs);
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
        // Patch 0038: choose the next idle wake candidate by emulated cycles so host speed
        // does not skip timer interrupts on stalled frames.
        const uint64_t timerDeadlineCycle = m_clock.eeCycle + timerCycles;
        if (m_deadlines.empty())
        {
            deadlineCycle = timerDeadlineCycle;
            hostDeadline = std::chrono::steady_clock::now() + eeCyclesToHostDuration(timerCycles);
        }
        else if (timerDeadlineCycle < deadlineCycle)
        {
            // Anchor timer wall deadline to the upcoming scheduled event's hostDeadline so a heavy
            // frame (e.g. 13-16 ms ee_run) never adds +12..21 ms phantom sleep past VBlankStart.
            const uint64_t cyclesBeforeNext = deadlineCycle - timerDeadlineCycle;
            const auto leadDuration = eeCyclesToHostDuration(cyclesBeforeNext);
            deadlineCycle = timerDeadlineCycle;
            hostDeadline = hostDeadline - leadDuration;
        }
    }

    auto advanceIdleCycles = [this](uint64_t elapsed) noexcept
    {
        uint64_t remaining = elapsed;
        while (remaining > 0u)
        {
            const uint32_t step = static_cast<uint32_t>(std::min<uint64_t>(remaining, std::numeric_limits<uint32_t>::max()));
            accountCycles(step);
            remaining -= step;
        }
        flushIopDebt();
        m_clock.checkpointPending.store(true, std::memory_order_release);
    };

    if (m_runtime.m_iopHost && m_runtime.m_iopHost->isWorkerEnabled() && deadlineCycle > m_clock.eeCycle)
    {
        // Overlap host idle sleep with asynchronous IopThread work (postEvent has no external non-Stop callers).
        const uint64_t elapsed = deadlineCycle - m_clock.eeCycle;
        lock.unlock();
        advanceIdleCycles(elapsed);
        lock.lock();
    }

    if (basara::settings::isGamePaused() && !m_stopRequested.load(std::memory_order_acquire))
    {
        const auto pausedDur = pauseWhileMenuOpenLocked(m_eventCv, m_deadlines, m_stopRequested, lock);
        if (hostDeadline != std::chrono::steady_clock::time_point::max())
            hostDeadline += pausedDur;
    }

    const bool signaled = m_eventCv.wait_until(lock, hostDeadline, [this]()
                                               { return !m_events.empty() ||
                                                        m_stopRequested.load(std::memory_order_acquire); });
    if (!signaled)
    {
        const uint64_t elapsed = deadlineCycle > m_clock.eeCycle ? deadlineCycle - m_clock.eeCycle : 0u;
        lock.unlock();
        if (elapsed > 0u)
        {
            advanceIdleCycles(elapsed);
        }
        else
        {
            flushIopDebt();
            m_clock.checkpointPending.store(true, std::memory_order_release);
        }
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
    m_clock.checkpointPending.store(true, std::memory_order_release);
    m_eventCv.notify_one();
}

void EeScheduler::updateNextDeadline()
{
    if (m_deadlines.empty())
    {
        m_nextDeadlineCycle.store(0u, std::memory_order_release);
        m_clock.limitsChanged.store(true, std::memory_order_seq_cst);
        return;
    }
    const auto it = std::min_element(m_deadlines.begin(), m_deadlines.end(),
                                     [](const ScheduledEvent &left, const ScheduledEvent &right)
                                     {
                                         if (left.deadlineCycle != right.deadlineCycle)
                                         {
                                             return left.deadlineCycle < right.deadlineCycle;
                                         }
                                         return left.sequence < right.sequence;
                                     });
    m_nextDeadlineCycle.store(it->deadlineCycle, std::memory_order_release);
    m_clock.limitsChanged.store(true, std::memory_order_seq_cst);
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
    m_sliceEndCycle = m_clock.eeCycle + kDefaultTimeSliceCycles;
    m_timeSliceExpired = false;
}

void EeScheduler::copyMainContextToRuntime()
{
    const GuestThread *main = thread(kMainThreadId);
    if (main)
    {
        m_runtime.m_cpuContext = main->context;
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
