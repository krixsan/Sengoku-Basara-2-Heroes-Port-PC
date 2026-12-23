#include "iop_stdio.h"

#include "../core/iop_cpu.h"
#include "../core/iop_memory.h"
#include "ps2x/iop/iop_host.h"

#include <cstdio>
#include <string>

namespace ps2x::iop::detail
{
    namespace
    {
        std::string formatIopVarargs(const IopMemory &memory, const IopCpuState &cpu, uint32_t fmtAddress)
        {
            const std::string fmt = memory.readString(fmtAddress, 2048u);
            std::string out;
            out.reserve(fmt.size() + 32u);
            uint32_t argIdx = 0u;
            const auto nextArg = [&]() -> uint32_t
            {
                const uint32_t val = argIdx == 0u   ? cpu.gpr[5]
                                   : argIdx == 1u ? cpu.gpr[6]
                                   : argIdx == 2u ? cpu.gpr[7]
                                                  : memory.read32(cpu.gpr[29] + 16u + (argIdx - 3u) * 4u);
                ++argIdx;
                return val;
            };
            for (size_t i = 0; i < fmt.size() && out.size() < 4096u; ++i)
            {
                if (fmt[i] != '%')
                {
                    out.push_back(fmt[i]);
                    continue;
                }
                if (i + 1u >= fmt.size())
                    break;
                ++i;
                if (fmt[i] == '%')
                {
                    out.push_back('%');
                    continue;
                }
                while (i < fmt.size() &&
                       (fmt[i] == '-' || fmt[i] == '+' || fmt[i] == ' ' || fmt[i] == '#' ||
                        (fmt[i] >= '0' && fmt[i] <= '9') || fmt[i] == '.' || fmt[i] == 'l' || fmt[i] == 'h'))
                {
                    ++i;
                }
                if (i >= fmt.size())
                    break;
                char buf[32];
                const char spec = fmt[i];
                if (spec == 'd' || spec == 'i')
                {
                    std::snprintf(buf, sizeof(buf), "%d", static_cast<int32_t>(nextArg()));
                    out += buf;
                }
                else if (spec == 'u')
                {
                    std::snprintf(buf, sizeof(buf), "%u", nextArg());
                    out += buf;
                }
                else if (spec == 'x')
                {
                    std::snprintf(buf, sizeof(buf), "%x", nextArg());
                    out += buf;
                }
                else if (spec == 'X' || spec == 'p')
                {
                    std::snprintf(buf, sizeof(buf), spec == 'p' ? "0x%x" : "%X", nextArg());
                    out += buf;
                }
                else if (spec == 'c')
                {
                    out.push_back(static_cast<char>(nextArg() & 0xFFu));
                }
                else if (spec == 's')
                {
                    const uint32_t strAddr = nextArg();
                    out += strAddr ? memory.readString(strAddr, 512u) : "(null)";
                }
                else
                {
                    out.push_back('%');
                    out.push_back(spec);
                }
            }
            return out;
        }
    } // namespace

    IopStdio::IopStdio(IopHost &host, IopMemory &memory) noexcept
        : m_host(host), m_memory(memory)
    {
    }

    bool IopStdio::dispatchImport(uint16_t ordinal, IopCpuState &cpu)
    {
        const uint32_t a0 = cpu.gpr[4];
        const uint32_t a1 = cpu.gpr[5];
        const auto setV0 = [&](uint32_t value)
        {
            cpu.gpr[2] = value;
        };
        const auto logString = [&](std::string_view prefix, uint32_t address, uint32_t resultBias = 0u)
        {
            const std::string text = m_memory.readString(address, 2048u);
            m_host.log(LogLevel::Info, std::string(prefix) + text);
            setV0(static_cast<uint32_t>(text.size()) + resultBias);
        };

        switch (ordinal)
        {
        case 4: // printf
        {
            const std::string text = formatIopVarargs(m_memory, cpu, a0);
            m_host.log(LogLevel::Info, std::string("[IOP printf] ") + text);
            setV0(static_cast<uint32_t>(text.size()));
            return true;
        }
        case 5: // getchar
        case 10:
            setV0(0xFFFFFFFFu);
            return true;
        case 6: // putchar
            m_host.log(LogLevel::Info, std::string("[IOP putchar] ") + static_cast<char>(a0 & 0xFFu));
            setV0(a0 & 0xFFu);
            return true;
        case 7: // puts
            logString("[IOP puts] ", a0, 1u);
            return true;
        case 8: // gets
        case 13:
            setV0(0u);
            return true;
        case 9: // fdprintf
            logString("[IOP fdprintf] ", a1);
            return true;
        case 11:
            setV0(a0 & 0xFFu);
            return true;
        case 12: // fdputs
            logString("[IOP fdputs] ", a0);
            return true;
        case 14: // vfdprintf
            logString("[IOP vfdprintf] ", a1);
            return true;
        default:
            return false;
        }
    }
}
