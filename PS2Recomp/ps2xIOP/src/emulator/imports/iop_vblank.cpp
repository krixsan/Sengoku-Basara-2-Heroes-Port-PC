#include "iop_vblank.h"

#include "../core/iop_cpu.h"
#include "../iop_emulator_const.h"
#include "../core/iop_kernel.h"

#include <cstdio>
#include <cstdlib>

namespace ps2x::iop::detail
{
    IopVblank::IopVblank(IopKernel &kernel) noexcept
        : m_kernel(kernel)
    {
    }

    bool IopVblank::dispatchImport(uint16_t ordinal, IopCpuState &cpu, uint64_t currentCycle)
    {
        switch (ordinal)
        {
        case 4: // WaitVblankStart
        case 5: // WaitVblankEnd
        case 6: // WaitVblank
        case 7: // WaitNonVblank
        {
            const bool waitForEnd = ordinal == 5u || ordinal == 7u;
            const uint64_t phase = waitForEnd ? kVblankEndPhaseCycles : 0u;
            const uint64_t fieldStart = currentCycle - (currentCycle % kVblankPeriodCycles);
            uint64_t wakeCycle = fieldStart + phase;
            if (wakeCycle <= currentCycle)
                wakeCycle += kVblankPeriodCycles;
            m_kernel.delayCurrentUntil(wakeCycle, cpu);
            cpu.gpr[2] = 0u;
            return true;
        }
        case 8: // RegisterVblankHandler
        case 9: // ReleaseVblankHandler
        {
            static const bool s_diag = []()
            {
                const char *v = std::getenv("BASARA_DIAG");
                return v != nullptr && v[0] != '\0' && v[0] != '0';
            }();
            if (s_diag)
            {
                static uint32_t s_vblLogs = 0;
                if (s_vblLogs < 20u)
                    std::fprintf(stderr, "[iop-vblank] ord=%u a0=0x%x a1=0x%x a2=0x%x a3=0x%x\n",
                                 ordinal, cpu.gpr[4], cpu.gpr[5], cpu.gpr[6], cpu.gpr[7]);
                ++s_vblLogs;
            }
            // Callback delivery is not required by the scheduler wait ABI yet.
            cpu.gpr[2] = 0u;
            return true;
        }
        default:
            return false;
        }
    }
}
