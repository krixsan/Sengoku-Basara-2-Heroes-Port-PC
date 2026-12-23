#include "iop_kernel.h"

#include "iop_memory.h"
#include "../iop_emulator_const.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace ps2x::iop::detail
{
    namespace
    {
        bool iopTraceEnabled()
        {
            static const bool enabled = std::getenv("BASARA_IOP_TRACE") != nullptr;
            return enabled;
        }

        uint32_t alignUp(uint32_t value, uint32_t alignment)
        {
            if (alignment <= 1u)
                return value;
            const uint32_t mask = alignment - 1u;
            return (value + mask) & ~mask;
        }
    }

    IopKernel::IopKernel(IopMemory &memory) noexcept
        : m_memory(memory)
    {
    }

    void IopKernel::reset()
    {
        m_threads.clear();
        m_semaphores.clear();
        m_eventFlags.clear();
        m_mailboxes.clear();
        m_nextThreadId = 1;
        m_nextSemaphoreId = 1;
        m_nextEventFlagId = 1;
        m_nextMailboxId = 1;
        m_currentThread = nullptr;
        m_uninterruptibleThread = 0;
        m_readyCounter = 0;
    }

    bool IopKernel::dispatchThreadImport(uint16_t ordinal, IopCpuState &cpu, uint64_t currentCycle)
    {
        const auto setV0 = [&](int32_t value)
        {
            cpu.gpr[2] = static_cast<uint32_t>(value);
        };

        switch (ordinal)
        {
        case 4: // CreateThread
        {
            const uint32_t descriptor = cpu.gpr[4];
            IopThread thread;
            thread.id = static_cast<int>(m_nextThreadId++);
            thread.attr = m_memory.read32(descriptor + 0u);
            thread.option = m_memory.read32(descriptor + 4u);
            thread.entry = m_memory.read32(descriptor + 8u);
            thread.stackSize = std::max<uint32_t>(m_memory.read32(descriptor + 12u), 0x100u);
            thread.priority = std::clamp<uint32_t>(m_memory.read32(descriptor + 16u), 1u, 126u);
            thread.initialPriority = thread.priority;
            thread.stackBase = m_memory.allocate(thread.stackSize + kStackGuardBytes, 16u);
            if (thread.stackBase == 0u)
            {
                setV0(-400);
                return true;
            }
            const int id = thread.id;
            if (iopTraceEnabled())
            {
                std::printf("[ps2xIOP THREAD] CreateThread entry=0x%x prio=%u -> id=%d\n", thread.entry, thread.priority, id);
                std::fflush(stdout);
            }
            m_threads.emplace(id, std::move(thread));
            setV0(id);
            return true;
        }
        case 5: // DeleteThread
        {
            const int id = static_cast<int>(cpu.gpr[4]);
            const auto it = m_threads.find(id);
            if (it == m_threads.end())
            {
                setV0(-1);
                return true;
            }
            if (it->second.stackBase != 0u)
                (void)m_memory.freeAllocation(it->second.stackBase);
            m_threads.erase(it);
            setV0(0);
            return true;
        }
        case 6: // StartThread
        case 7: // StartThreadArgs
        {
            const int id = static_cast<int>(cpu.gpr[4]);
            const auto it = m_threads.find(id);
            if (it == m_threads.end())
            {
                setV0(-1);
                return true;
            }
            IopThread &thread = it->second;
            thread.cpu = {};
            thread.cpu.pc = thread.entry;
            thread.cpu.gpr[4] = cpu.gpr[5];
            thread.cpu.gpr[5] = ordinal == 7 ? cpu.gpr[6] : 0u;
            thread.cpu.gpr[28] = cpu.gpr[28];
            thread.cpu.gpr[29] = alignUp(thread.stackBase + thread.stackSize, 16u) - 16u;
            thread.cpu.gpr[31] = kThreadReturnSentinel;
            makeReady(thread);
            if (iopTraceEnabled())
            {
                std::printf("[ps2xIOP THREAD] StartThread id=%d entry=0x%x\n", id, thread.entry);
                std::fflush(stdout);
            }
            setV0(0);
            return true;
        }
        case 8: // ExitThread
        case 9: // ExitDeleteThread
            if (m_currentThread != nullptr)
            {
                m_currentThread->state = ordinal == 9 ? IopThreadState::Dead : IopThreadState::Dormant;
                cpu.stopped = true;
                cpu.yielded = true;
            }
            setV0(0);
            return true;
        case 10:
        case 11: // TerminateThread
        {
            const int id = static_cast<int>(cpu.gpr[4]);
            const auto it = m_threads.find(id);
            if (it == m_threads.end())
            {
                setV0(-1);
                return true;
            }
            it->second.state = IopThreadState::Dormant;
            setV0(0);
            return true;
        }
        case 12:
        case 13:
            setV0(0);
            return true;
        case 14:
        case 15:
        {
            int id = static_cast<int>(cpu.gpr[4]);
            if (id == 0 && m_currentThread != nullptr)
                id = m_currentThread->id;
            const auto it = m_threads.find(id);
            if (it == m_threads.end())
            {
                setV0(-1);
                return true;
            }
            it->second.priority = std::clamp<uint32_t>(cpu.gpr[5], 1u, 126u);
            setV0(0);
            return true;
        }
        case 16:
        case 17:
            setV0(0);
            cpu.yielded = true;
            return true;
        case 18:
        case 19:
        {
            const int id = static_cast<int>(cpu.gpr[4]);
            const auto it = m_threads.find(id);
            if (it == m_threads.end())
            {
                setV0(-1);
                return true;
            }
            if (it->second.state == IopThreadState::Sleep ||
                it->second.state == IopThreadState::Delay ||
                it->second.state == IopThreadState::Semaphore ||
                it->second.state == IopThreadState::EventFlag)
            {
                makeReady(it->second);
            }
            setV0(0);
            return true;
        }
        case 20:
        {
            const int id = m_currentThread != nullptr ? m_currentThread->id : -100;
            setV0(id);
            return true;
        }
        case 21:
            setV0(0x1000);
            return true;
        case 22:
        case 23:
        {
            const int targetId = static_cast<int>(cpu.gpr[4]);
            const uint32_t outputAddress = cpu.gpr[5];
            const bool ok = referThreadStatus(targetId, outputAddress);
            if (iopTraceEnabled())
            {
                uint32_t st = ok ? m_memory.read32(outputAddress + 8u) : 0u;
                std::printf("[ps2xIOP THREAD] referThreadStatus(ord=%u id=%d out=0x%x) -> ok=%d (stat=0x%x)\n",
                            ordinal, targetId, outputAddress, ok ? 1 : 0, st);
                std::fflush(stdout);
            }
            setV0(ok ? 0 : -1);
            return true;
        }
        case 24: // SleepThread
            if (iopTraceEnabled() && m_currentThread != nullptr && m_currentThread->id != 11)
            {
                std::printf("[ps2xIOP THREAD] SleepThread id=%d wakeupCount=%d\n",
                            m_currentThread->id, m_currentThread->wakeupCount);
                std::fflush(stdout);
            }
            if (m_currentThread != nullptr)
            {
                if (m_currentThread->wakeupCount > 0)
                    --m_currentThread->wakeupCount;
                else
                    sleepCurrent(cpu);
            }
            setV0(0);
            return true;
        case 25:
        case 26:
        {
            const int id = static_cast<int>(cpu.gpr[4]);
            const auto it = m_threads.find(id);
            if (iopTraceEnabled() && id != 11)
            {
                std::printf("[ps2xIOP THREAD] WakeupThread(ord=%u id=%d) found=%d state=%d wakeupCount=%d\n",
                            ordinal, id, it != m_threads.end() ? 1 : 0,
                            it != m_threads.end() ? static_cast<int>(it->second.state) : -1,
                            it != m_threads.end() ? it->second.wakeupCount : -1);
                std::fflush(stdout);
            }
            if (it == m_threads.end())
            {
                setV0(-1);
                return true;
            }
            if (it->second.state == IopThreadState::Sleep)
                makeReady(it->second);
            else
                ++it->second.wakeupCount;
            setV0(0);
            return true;
        }
        case 27:
        case 28:
        {
            const int id = static_cast<int>(cpu.gpr[4]);
            const auto it = m_threads.find(id);
            if (it == m_threads.end())
            {
                setV0(-1);
                return true;
            }
            const int old = it->second.wakeupCount;
            it->second.wakeupCount = 0;
            setV0(old);
            return true;
        }
        case 29:
        case 30: // SuspendThread / iSuspendThread
        {
            const int id = static_cast<int>(cpu.gpr[4]);
            const auto it = m_threads.find(id);
            if (it == m_threads.end())
            {
                setV0(-1);
                return true;
            }
            it->second.state = IopThreadState::Suspended;
            if (m_currentThread == &it->second)
                cpu.yielded = true;
            setV0(0);
            return true;
        }
        case 31:
        case 32: // ResumeThread / iResumeThread
        {
            const int id = static_cast<int>(cpu.gpr[4]);
            const auto it = m_threads.find(id);
            if (it == m_threads.end())
            {
                setV0(-1);
                return true;
            }
            if (it->second.state == IopThreadState::Suspended)
                makeReady(it->second);
            setV0(0);
            return true;
        }
        case 33: // DelayThread
            if (m_currentThread != nullptr)
            {
                const uint64_t delayCycles = (static_cast<uint64_t>(cpu.gpr[4]) * kIopClockHz + 999'999ull) / 1'000'000ull;
                delayCurrentUntil(currentCycle + std::max<uint64_t>(delayCycles, 1u), cpu);
            }
            setV0(0);
            return true;
        case 34: // GetSystemTime
            m_memory.write32(cpu.gpr[4], static_cast<uint32_t>(currentCycle));
            m_memory.write32(cpu.gpr[4] + 4u, static_cast<uint32_t>(currentCycle >> 32u));
            setV0(0);
            return true;
        case 35:
        case 36:
        case 37:
        case 38:
            setV0(0);
            return true;
        case 39: // USec2SysClock
        {
            const uint64_t cycles = (static_cast<uint64_t>(cpu.gpr[4]) * kIopClockHz) / 1'000'000ull;
            m_memory.write32(cpu.gpr[5], static_cast<uint32_t>(cycles));
            m_memory.write32(cpu.gpr[5] + 4u, static_cast<uint32_t>(cycles >> 32u));
            setV0(0);
            return true;
        }
        case 40:
        {
            const uint64_t cycles = static_cast<uint64_t>(m_memory.read32(cpu.gpr[4])) | (static_cast<uint64_t>(m_memory.read32(cpu.gpr[4] + 4u)) << 32u);
            const uint64_t usec = (cycles * 1'000'000ull) / kIopClockHz;
            if (cpu.gpr[5] != 0u)
                m_memory.write32(cpu.gpr[5], static_cast<uint32_t>(usec / 1'000'000ull));
            if (cpu.gpr[6] != 0u)
                m_memory.write32(cpu.gpr[6], static_cast<uint32_t>(usec % 1'000'000ull));
            setV0(0);
            return true;
        }
        case 41:
            setV0(0);
            return true;
        case 43: // GetSystemTimeLow
            setV0(static_cast<int32_t>(static_cast<uint32_t>(currentCycle)));
            return true;
        case 45: // ReferThreadRunStatus(thid, buf, size)
            setV0(referThreadRunStatus(static_cast<int>(cpu.gpr[4]), cpu.gpr[5], cpu.gpr[6]) ? 0 : -407);
            return true;
        default:
            return false;
        }
    }

    bool IopKernel::referThreadStatus(int id, uint32_t outputAddress)
    {
        if (id == 0 && m_currentThread != nullptr)
            id = m_currentThread->id;
        const auto it = m_threads.find(id);
        if (it == m_threads.end() || outputAddress == 0u)
            return false;

        const IopThread &thread = it->second;
        uint32_t status = 0x10u;
        switch (thread.state)
        {
        case IopThreadState::Running:
            status = 0x01u;
            break;
        case IopThreadState::Ready:
            status = 0x02u;
            break;
        case IopThreadState::Sleep:
        case IopThreadState::Delay:
        case IopThreadState::Semaphore:
        case IopThreadState::EventFlag:
        case IopThreadState::Mailbox:
            status = 0x04u;
            break;
        case IopThreadState::Suspended:
            status = 0x08u;
            break;
        default:
            status = 0x10u;
            break;
        }

        m_memory.write32(outputAddress + 0u, thread.attr);
        m_memory.write32(outputAddress + 4u, thread.option);
        m_memory.write32(outputAddress + 8u, status);
        m_memory.write32(outputAddress + 12u, thread.entry);
        m_memory.write32(outputAddress + 16u, thread.stackBase);
        m_memory.write32(outputAddress + 20u, thread.stackSize);
        m_memory.write32(outputAddress + 24u, thread.cpu.gpr[28]);
        m_memory.write32(outputAddress + 28u, thread.initialPriority);
        m_memory.write32(outputAddress + 32u, thread.priority);
        m_memory.write32(outputAddress + 36u, thread.state == IopThreadState::Sleep     ? 1u
                                            : thread.state == IopThreadState::Delay     ? 2u
                                            : thread.state == IopThreadState::Semaphore ? 3u
                                            : thread.state == IopThreadState::EventFlag ? 4u
                                            : thread.state == IopThreadState::Mailbox   ? 5u
                                                                                        : 0u);
        m_memory.write32(outputAddress + 40u, static_cast<uint32_t>(thread.waitId));
        m_memory.write32(outputAddress + 44u, static_cast<uint32_t>(thread.wakeupCount));
        return true;
    }

    bool IopKernel::referThreadRunStatus(int id, uint32_t outputAddress, uint32_t size)
    {
        if (id == 0 && m_currentThread != nullptr)
            id = m_currentThread->id;
        const auto it = m_threads.find(id);
        if (it == m_threads.end() || outputAddress == 0u)
            return false;

        const IopThread &thread = it->second;
        uint32_t status = 0x10u;
        switch (thread.state)
        {
        case IopThreadState::Running:
            status = 0x01u;
            break;
        case IopThreadState::Ready:
            status = 0x02u;
            break;
        case IopThreadState::Sleep:
        case IopThreadState::Delay:
        case IopThreadState::Semaphore:
        case IopThreadState::EventFlag:
        case IopThreadState::Mailbox:
            status = 0x04u;
            break;
        case IopThreadState::Suspended:
            status = 0x08u;
            break;
        default:
            status = 0x10u;
            break;
        }

        const uint32_t waitType = thread.state == IopThreadState::Sleep       ? 1u
                                  : thread.state == IopThreadState::Delay     ? 2u
                                  : thread.state == IopThreadState::Semaphore ? 3u
                                  : thread.state == IopThreadState::EventFlag ? 4u
                                  : thread.state == IopThreadState::Mailbox   ? 5u
                                                                              : 0u;

        uint32_t fields[11]{};
        fields[0] = status;
        fields[1] = thread.priority;
        fields[2] = waitType;
        fields[3] = static_cast<uint32_t>(thread.waitId);
        fields[4] = static_cast<uint32_t>(thread.wakeupCount);

        const uint32_t copyBytes = std::min<uint32_t>(size == 0u ? 0x2Cu : size, 0x2Cu);
        return m_memory.writeRam(outputAddress, fields, copyBytes);
    }

    bool IopKernel::dispatchSemaphoreImport(uint16_t ordinal, IopCpuState &cpu)
    {
        const auto setV0 = [&](int32_t value)
        {
            cpu.gpr[2] = static_cast<uint32_t>(value);
        };

        switch (ordinal)
        {
        case 4:
        {
            const uint32_t descriptor = cpu.gpr[4];
            Semaphore semaphore;
            semaphore.id = static_cast<int>(m_nextSemaphoreId++);
            semaphore.attr = m_memory.read32(descriptor + 0u);
            semaphore.option = m_memory.read32(descriptor + 4u);
            semaphore.current = static_cast<int>(m_memory.read32(descriptor + 8u));
            semaphore.maximum = std::max(1, static_cast<int>(m_memory.read32(descriptor + 12u)));
            m_semaphores.emplace(semaphore.id, semaphore);
            setV0(semaphore.id);
            return true;
        }
        case 5:
            setV0(m_semaphores.erase(static_cast<int>(cpu.gpr[4])) != 0u ? 0 : -1);
            return true;
        case 6:
        case 7:
        {
            const int id = static_cast<int>(cpu.gpr[4]);
            const auto it = m_semaphores.find(id);
            if (it == m_semaphores.end())
            {
                setV0(-1);
                return true;
            }
            if (it->second.current < it->second.maximum)
                ++it->second.current;
            wakeOneSemaphore(id);
            setV0(0);
            return true;
        }
        case 8:
        case 9:
        {
            const int id = static_cast<int>(cpu.gpr[4]);
            const auto it = m_semaphores.find(id);
            if (it == m_semaphores.end())
            {
                setV0(-1);
                return true;
            }
            if (it->second.current > 0)
            {
                --it->second.current;
                setV0(0);
            }
            else if (ordinal == 9)
                setV0(-419);
            else if (m_currentThread != nullptr)
            {
                m_currentThread->state = IopThreadState::Semaphore;
                m_currentThread->waitId = id;
                cpu.yielded = true;
                setV0(0);
            }
            return true;
        }
        case 11:
        case 12:
        {
            const int id = static_cast<int>(cpu.gpr[4]);
            const auto it = m_semaphores.find(id);
            if (it == m_semaphores.end())
            {
                setV0(-1);
                return true;
            }
            const uint32_t outputAddress = cpu.gpr[5];
            if (outputAddress != 0u)
            {
                m_memory.write32(outputAddress + 0u, it->second.attr);
                m_memory.write32(outputAddress + 4u, it->second.option);
                m_memory.write32(outputAddress + 8u, 0u);
                m_memory.write32(outputAddress + 12u, static_cast<uint32_t>(it->second.maximum));
                m_memory.write32(outputAddress + 16u, static_cast<uint32_t>(it->second.current));
                uint32_t waiters = 0u;
                for (const auto &[threadId, thread] : m_threads)
                {
                    if (thread.state == IopThreadState::Semaphore && thread.waitId == id)
                        ++waiters;
                }
                m_memory.write32(outputAddress + 20u, waiters);
            }
            setV0(0);
            return true;
        }
        default:
            return false;
        }
    }

    void IopKernel::wakeOneSemaphore(int id)
    {
        IopThread *best = nullptr;
        for (auto &[threadId, thread] : m_threads)
        {
            if (thread.state != IopThreadState::Semaphore || thread.waitId != id)
                continue;
            if (best == nullptr || thread.priority < best->priority)
                best = &thread;
        }

        const auto semaphore = m_semaphores.find(id);
        if (best != nullptr && semaphore != m_semaphores.end() && semaphore->second.current > 0)
        {
            --semaphore->second.current;
            makeReady(*best);
            best->waitId = 0;
        }
    }

    bool IopKernel::wakeOneMailbox(int id, uint32_t msg)
    {
        IopThread *best = nullptr;
        for (auto &[threadId, thread] : m_threads)
        {
            if (thread.state != IopThreadState::Mailbox || thread.waitId != id)
                continue;
            if (best == nullptr || thread.priority < best->priority)
                best = &thread;
        }

        if (best != nullptr)
        {
            if (best->waitResultAddress != 0u)
                m_memory.write32(best->waitResultAddress, msg);
            best->cpu.gpr[2] = 0u;
            makeReady(*best);
            best->waitId = 0;
            best->waitResultAddress = 0;
            return true;
        }
        return false;
    }

    bool IopKernel::eventSatisfied(const EventFlag &event, uint32_t bits, uint32_t mode)
    {
        if (bits == 0u)
            return false;
        return (mode & 1u) != 0u ? (event.bits & bits) != 0u : (event.bits & bits) == bits;
    }

    void IopKernel::wakeEventWaiters(EventFlag &event)
    {
        for (auto &[threadId, thread] : m_threads)
        {
            if (thread.state != IopThreadState::EventFlag || thread.waitId != event.id)
                continue;
            if (!eventSatisfied(event, thread.waitBits, thread.waitMode))
                continue;

            if (thread.waitResultAddress != 0u)
                m_memory.write32(thread.waitResultAddress, event.bits);
            thread.cpu.gpr[2] = 0u;
            if ((thread.waitMode & 0x10u) != 0u)
                event.bits = 0u;
            makeReady(thread);
            thread.waitId = 0;
            thread.waitBits = 0;
            thread.waitMode = 0;
            thread.waitResultAddress = 0;
            if (event.bits == 0u)
                break;
        }
    }

    int IopKernel::createInternalEventFlag(uint32_t attr, uint32_t option, uint32_t bits)
    {
        EventFlag event;
        event.id = static_cast<int>(m_nextEventFlagId++);
        event.attr = attr;
        event.option = option;
        event.bits = bits;
        const int id = event.id;
        m_eventFlags.emplace(id, event);
        return id;
    }

    bool IopKernel::setInternalEventFlag(int id, uint32_t bits)
    {
        const auto event = m_eventFlags.find(id);
        if (event == m_eventFlags.end())
            return false;
        event->second.bits |= bits;
        wakeEventWaiters(event->second);
        return true;
    }

    bool IopKernel::dispatchEventImport(uint16_t ordinal, IopCpuState &cpu)
    {
        const auto setV0 = [&](int32_t value)
        {
            cpu.gpr[2] = static_cast<uint32_t>(value);
        };

        switch (ordinal)
        {
        case 4:
        {
            const uint32_t descriptor = cpu.gpr[4];
            setV0(createInternalEventFlag(m_memory.read32(descriptor + 0u),
                                          m_memory.read32(descriptor + 4u),
                                          m_memory.read32(descriptor + 8u)));
            return true;
        }
        case 5:
        {
            const int id = static_cast<int>(cpu.gpr[4]);
            if (m_eventFlags.erase(id) == 0u)
            {
                setV0(-1);
                return true;
            }
            for (auto &[threadId, thread] : m_threads)
            {
                if (thread.state == IopThreadState::EventFlag && thread.waitId == id)
                {
                    makeReady(thread);
                    thread.waitId = 0;
                    thread.cpu.gpr[2] = static_cast<uint32_t>(-1);
                }
            }
            setV0(0);
            return true;
        }
        case 6:
        case 7:
        {
            if (iopTraceEnabled() && cpu.gpr[4] != 4)
            {
                std::printf("[ps2xIOP EVENT] SetEventFlag(id=%d bits=0x%x)\n", (int)cpu.gpr[4], cpu.gpr[5]);
                std::fflush(stdout);
            }
            if (!setInternalEventFlag(static_cast<int>(cpu.gpr[4]), cpu.gpr[5]))
            {
                setV0(-1);
                return true;
            }
            setV0(0);
            return true;
        }
        case 8:
        case 9:
        {
            if (iopTraceEnabled() && cpu.gpr[4] != 4)
            {
                std::printf("[ps2xIOP EVENT] ClearEventFlag(id=%d mask=0x%x)\n", (int)cpu.gpr[4], cpu.gpr[5]);
                std::fflush(stdout);
            }
            const auto event = m_eventFlags.find(static_cast<int>(cpu.gpr[4]));
            if (event == m_eventFlags.end())
            {
                setV0(-1);
                return true;
            }
            // IOP ClearEventFlag applies a mask: callers pass ~bitsToClear.
            event->second.bits &= cpu.gpr[5];
            setV0(0);
            return true;
        }
        case 10: // WaitEventFlag
        case 11: // PollEventFlag
        {
            const auto event = m_eventFlags.find(static_cast<int>(cpu.gpr[4]));
            if (event == m_eventFlags.end())
            {
                setV0(-1);
                return true;
            }
            const uint32_t bits = cpu.gpr[5];
            const uint32_t mode = cpu.gpr[6];
            if (eventSatisfied(event->second, bits, mode))
            {
                if (cpu.gpr[7] != 0u)
                    m_memory.write32(cpu.gpr[7], event->second.bits);
                if ((mode & 0x10u) != 0u)
                    event->second.bits = 0u;
                setV0(0);
            }
            else if (ordinal == 11)
                setV0(-418);
            else if (m_currentThread != nullptr)
            {
                m_currentThread->state = IopThreadState::EventFlag;
                m_currentThread->waitId = event->second.id;
                m_currentThread->waitBits = bits;
                m_currentThread->waitMode = mode;
                m_currentThread->waitResultAddress = cpu.gpr[7];
                setV0(0);
                cpu.yielded = true;
            }
            else
                setV0(-418);
            return true;
        }
        case 13:
        case 14:
        {
            const auto event = m_eventFlags.find(static_cast<int>(cpu.gpr[4]));
            if (event == m_eventFlags.end())
            {
                setV0(-1);
                return true;
            }
            if (cpu.gpr[5] != 0u)
            {
                uint32_t waiters = 0u;
                for (const auto &[threadId, thread] : m_threads)
                {
                    if (thread.state == IopThreadState::EventFlag && thread.waitId == event->second.id)
                        ++waiters;
                }
                m_memory.write32(cpu.gpr[5] + 0u, event->second.attr);
                m_memory.write32(cpu.gpr[5] + 4u, event->second.option);
                m_memory.write32(cpu.gpr[5] + 8u, event->second.bits);
                m_memory.write32(cpu.gpr[5] + 12u, event->second.bits);
                m_memory.write32(cpu.gpr[5] + 16u, waiters);
            }
            setV0(0);
            return true;
        }
        default:
            return false;
        }
    }

    bool IopKernel::dispatchMailboxImport(uint16_t ordinal, IopCpuState &cpu)
    {
        const auto setV0 = [&](int32_t value)
        {
            cpu.gpr[2] = static_cast<uint32_t>(value);
        };

        switch (ordinal)
        {
        case 4: // CreateMbx
        {
            const uint32_t descriptor = cpu.gpr[4];
            Mailbox mb;
            mb.id = static_cast<int>(m_nextMailboxId++);
            if (descriptor != 0u)
            {
                mb.attr = m_memory.read32(descriptor + 0u);
                mb.option = m_memory.read32(descriptor + 4u);
            }
            const int id = mb.id;
            m_mailboxes.emplace(id, std::move(mb));
            setV0(id);
            return true;
        }
        case 5: // DeleteMbx
        {
            const int id = static_cast<int>(cpu.gpr[4]);
            if (m_mailboxes.erase(id) == 0u)
            {
                setV0(-1);
                return true;
            }
            for (auto &[threadId, thread] : m_threads)
            {
                if (thread.state == IopThreadState::Mailbox && thread.waitId == id)
                {
                    thread.state = IopThreadState::Ready;
                    thread.waitId = 0;
                    thread.waitResultAddress = 0;
                    thread.cpu.gpr[2] = static_cast<uint32_t>(-1);
                }
            }
            setV0(0);
            return true;
        }
        case 6: // SendMbx
        case 7: // iSendMbx
        {
            const int id = static_cast<int>(cpu.gpr[4]);
            const uint32_t msg = cpu.gpr[5];
            if (iopTraceEnabled())
            {
                std::printf("[ps2xIOP MBX] SendMbx(id=%d msg=0x%x)\n", id, msg);
                std::fflush(stdout);
            }
            const auto it = m_mailboxes.find(id);
            if (it == m_mailboxes.end())
            {
                setV0(-1);
                return true;
            }
            if (!wakeOneMailbox(id, msg))
            {
                it->second.messages.push_back(msg);
            }
            setV0(0);
            return true;
        }
        case 8: // ReceiveMbx
        case 9: // PollMbx
        case 10: // iPollMbx
        {
            const uint32_t recvAddr = cpu.gpr[4];
            const int id = static_cast<int>(cpu.gpr[5]);
            if (iopTraceEnabled())
            {
                std::printf("[ps2xIOP MBX] ReceiveMbx(ord=%u id=%d recvAddr=0x%x) curThread=%d\n",
                            ordinal, id, recvAddr, m_currentThread ? m_currentThread->id : -1);
                std::fflush(stdout);
            }
            const auto it = m_mailboxes.find(id);
            if (it == m_mailboxes.end())
            {
                setV0(-1);
                return true;
            }
            if (!it->second.messages.empty())
            {
                const uint32_t msg = it->second.messages.front();
                it->second.messages.pop_front();
                if (recvAddr != 0u)
                    m_memory.write32(recvAddr, msg);
                setV0(0);
            }
            else if (ordinal != 8) // PollMbx
            {
                setV0(-419);
            }
            else if (m_currentThread != nullptr)
            {
                m_currentThread->state = IopThreadState::Mailbox;
                m_currentThread->waitId = id;
                m_currentThread->waitResultAddress = recvAddr;
                cpu.yielded = true;
                setV0(0);
            }
            else
            {
                setV0(-418);
            }
            return true;
        }
        case 11: // ReferMbxStatus
        case 12: // iReferMbxStatus
        {
            const int id = static_cast<int>(cpu.gpr[4]);
            const auto it = m_mailboxes.find(id);
            if (it == m_mailboxes.end())
            {
                setV0(-1);
                return true;
            }
            const uint32_t outputAddress = cpu.gpr[5];
            if (outputAddress != 0u)
            {
                m_memory.write32(outputAddress + 0u, it->second.attr);
                m_memory.write32(outputAddress + 4u, it->second.option);
                m_memory.write32(outputAddress + 8u, static_cast<uint32_t>(it->second.messages.size()));
                uint32_t waiters = 0u;
                for (const auto &[threadId, thread] : m_threads)
                {
                    if (thread.state == IopThreadState::Mailbox && thread.waitId == id)
                        ++waiters;
                }
                m_memory.write32(outputAddress + 12u, waiters);
                const uint32_t top = it->second.messages.empty() ? 0u : it->second.messages.front();
                m_memory.write32(outputAddress + 16u, top);
            }
            setV0(0);
            return true;
        }
        default:
            return false;
        }
    }

    void IopKernel::sleepCurrent(IopCpuState &cpu)
    {
        if (m_currentThread == nullptr)
            return;
        m_currentThread->state = IopThreadState::Sleep;
        cpu.yielded = true;
    }

    void IopKernel::delayCurrentUntil(uint64_t wakeCycle, IopCpuState &cpu)
    {
        if (m_currentThread == nullptr)
            return;
        m_currentThread->wakeCycle = wakeCycle;
        m_currentThread->state = IopThreadState::Delay;
        cpu.yielded = true;
    }

    bool IopKernel::threadPriority(int id, uint32_t &priority) const
    {
        const auto it = m_threads.find(id);
        if (it == m_threads.end() || it->second.state == IopThreadState::Dead)
            return false;
        priority = it->second.priority;
        return true;
    }

    IopThread *IopKernel::beginNextReady(uint64_t currentCycle, uint32_t maxPriority)
    {
        for (auto &[id, thread] : m_threads)
        {
            if (thread.state == IopThreadState::Delay && thread.wakeCycle <= currentCycle)
                makeReady(thread);
        }

        IopThread *next = nullptr;
        IopThread *held_next = nullptr;
        // Patch 0062: a thread with interrupts suspended is not preempted at a slice boundary.
        if (m_uninterruptibleThread != 0)
        {
            const auto held = m_threads.find(m_uninterruptibleThread);
            if (held != m_threads.end() && held->second.state == IopThreadState::Ready &&
                !held->second.interruptsEnabled && held->second.priority <= maxPriority)
            {
                held_next = next = &held->second;
            }
        }
        for (auto &[id, thread] : m_threads)
        {
            if (held_next != nullptr)
                break;
            if (thread.state != IopThreadState::Ready || thread.priority > maxPriority)
                continue;
            if (next == nullptr || thread.priority < next->priority ||
                (thread.priority == next->priority && thread.readyOrder < next->readyOrder))
                next = &thread;
        }
        if (next == nullptr)
            return nullptr;

        m_currentThread = next;
        m_memory.setInterruptControl(next->interruptsEnabled);
        next->state = IopThreadState::Running;
        next->cpu.stopped = false;
        next->cpu.yielded = false;
        return next;
    }

    uint64_t IopKernel::nextWakeCycle(uint64_t fallback) const
    {
        uint64_t nextWake = fallback;
        for (const auto &[id, thread] : m_threads)
        {
            if (thread.state == IopThreadState::Delay)
                nextWake = std::min(nextWake, thread.wakeCycle);
        }
        return nextWake;
    }

    void IopKernel::endTimeslice(IopThread &thread, uint32_t returnSentinel)
    {
        thread.interruptsEnabled = m_memory.interruptControl();
        m_uninterruptibleThread = 0;
        if (thread.cpu.pc == returnSentinel || thread.cpu.stopped)
            thread.state = IopThreadState::Dormant;
        else if (thread.state == IopThreadState::Running)
            thread.state = IopThreadState::Ready;
        if (thread.state == IopThreadState::Ready && thread.cpu.yielded)
            makeReady(thread);
        if (thread.state == IopThreadState::Ready && !thread.cpu.yielded && !thread.interruptsEnabled)
            m_uninterruptibleThread = thread.id;
        // A thread that blocked or ended leaves the processor idle with interrupts enabled.
        if (thread.state != IopThreadState::Ready)
            m_memory.setInterruptControl(1u);
        m_currentThread = nullptr;
        cleanupDeadThreads();
    }

    void IopKernel::cleanupDeadThreads()
    {
        for (auto thread = m_threads.begin(); thread != m_threads.end();)
        {
            if (thread->second.state != IopThreadState::Dead)
            {
                ++thread;
                continue;
            }
            if (thread->second.stackBase != 0u)
                (void)m_memory.freeAllocation(thread->second.stackBase);
            thread = m_threads.erase(thread);
        }
    }

    void IopKernel::terminateThreadsInRange(uint32_t base, uint32_t size)
    {
        for (auto &[id, thread] : m_threads)
        {
            const uint32_t pc = IopMemory::physicalAddress(thread.cpu.pc);
            if (pc >= base && pc < base + size)
                thread.state = IopThreadState::Dead;
        }
    }
}
