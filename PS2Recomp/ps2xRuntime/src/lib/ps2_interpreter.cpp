#include "ps2_interpreter.h"

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "runtime/bug_catcher.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <mutex>
#include <unordered_map>
#include <vector>

extern bool g_ps2DispatchHistoryEnabled;
void ps2PushDispatchPc(uint32_t pc);
const char *ps2DispatchHistoryText();

namespace ps2_interpreter
{
    namespace
    {
        constexpr uint32_t kStepBudget = 1u << 20;

        std::atomic<uint64_t> g_interpretedInstructions{0u};
        std::atomic<uint32_t> g_unimplementedReports{0u};
        std::atomic<uint32_t> g_entryReports{0u};

        inline uint32_t physical(uint32_t address)
        {
            return address & 0x1FFFFFFFu;
        }

        inline uint32_t fetch(const uint8_t *rdram, uint32_t pc)
        {
            uint32_t word = 0u;
            std::memcpy(&word, rdram + (physical(pc) & PS2_RAM_MASK), sizeof(word));
            return word;
        }

        inline int32_t simm(uint32_t insn) { return static_cast<int16_t>(insn & 0xFFFFu); }
        inline uint32_t uimm(uint32_t insn) { return insn & 0xFFFFu; }
        inline uint32_t rsOf(uint32_t insn) { return (insn >> 21) & 0x1Fu; }
        inline uint32_t rtOf(uint32_t insn) { return (insn >> 16) & 0x1Fu; }
        inline uint32_t rdOf(uint32_t insn) { return (insn >> 11) & 0x1Fu; }
        inline uint32_t saOf(uint32_t insn) { return (insn >> 6) & 0x1Fu; }

        inline __m128i hiLoVec(uint64_t low, uint64_t high)
        {
            return _mm_set_epi64x(static_cast<int64_t>(high), static_cast<int64_t>(low));
        }

        inline uint32_t vecWord(__m128i v, int i)
        {
            alignas(16) uint32_t w[4];
            _mm_store_si128(reinterpret_cast<__m128i *>(w), v);
            return w[i];
        }

        inline __m128i vecFromWords(uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3)
        {
            return _mm_set_epi32(static_cast<int>(w3), static_cast<int>(w2), static_cast<int>(w1), static_cast<int>(w0));
        }

        void reportUnimplemented(const R5900Context *ctx, uint32_t pc, uint32_t insn, const char *what)
        {
            if (g_unimplementedReports.fetch_add(1u, std::memory_order_relaxed) < 64u)
            {
                std::cerr << "[interp] unimplemented " << what << " insn=0x" << std::hex << insn
                          << " pc=0x" << pc << " ra=0x" << GPR_U32(ctx, 31) << std::dec << std::endl;
            }
        }

        // Guest memory as seen by the interpreter: the live machine (normal fallback mode) or an
        // isolated copy-on-write overlay (verification mode, see verifyCall()).
        struct MemoryAccess
        {
            virtual ~MemoryAccess() = default;
            virtual uint8_t read8(uint32_t address) = 0;
            virtual uint16_t read16(uint32_t address) = 0;
            virtual uint32_t read32(uint32_t address) = 0;
            virtual uint64_t read64(uint32_t address) = 0;
            virtual __m128i read128(uint32_t address) = 0;
            virtual void write8(uint32_t address, uint8_t value) = 0;
            virtual void write16(uint32_t address, uint16_t value) = 0;
            virtual void write32(uint32_t address, uint32_t value) = 0;
            virtual void write64(uint32_t address, uint64_t value) = 0;
            virtual void write128(uint32_t address, __m128i value) = 0;
        };

        struct LiveMemory final : MemoryAccess
        {
            uint8_t *rdram;
            R5900Context *ctx;
            PS2Runtime *runtime;
            LiveMemory(uint8_t *r, R5900Context *c, PS2Runtime *rt) : rdram(r), ctx(c), runtime(rt) {}
            static void checkZeroPageWrite(const R5900Context *c, uint32_t a, uint32_t size, uint64_t val)
            {
                static const bool s_guard = []()
                {
                    const char *env = std::getenv("BASARA_STACK_GUARD");
                    return env != nullptr && env[0] != '\0' && env[0] != '0';
                }();
                if (!s_guard || PS2Runtime::isSpecialAddress(a))
                    return;
                const uint32_t phys = a & PS2_RAM_MASK;
                if (phys < 0x00000100u)
                {
                    static std::atomic<uint32_t> s_cnt{0u};
                    if (s_cnt.fetch_add(1u, std::memory_order_relaxed) < 16u)
                    {
                        std::cerr << "[stack-guard:interp-zero-page] pc=0x" << std::hex << (c ? c->pc : 0u)
                                  << " addr=0x" << a << " phys=0x" << phys
                                  << " sz=" << std::dec << size
                                  << " val=0x" << std::hex << val
                                  << " ra=0x" << (c ? GPR_U32(c, 31) : 0u)
                                  << " sp=0x" << (c ? GPR_U32(c, 29) : 0u)
                                  << " a0=0x" << (c ? GPR_U32(c, 4) : 0u)
                                  << " a1=0x" << (c ? GPR_U32(c, 5) : 0u)
                                  << " trace=" << ps2DispatchHistoryText()
                                  << std::dec << std::endl;
                        ps2x::bug_catcher::reportAutoAnomaly(ps2x::bug_catcher::TriggerKind::StackGuard,
                                                             static_cast<uint64_t>(c ? c->pc : 0u) ^ phys,
                                                             "interp-zero-page");
                    }
                }
            }
            uint8_t read8(uint32_t a) override { return READ8(a); }
            uint16_t read16(uint32_t a) override { return READ16(a); }
            uint32_t read32(uint32_t a) override { return READ32(a); }
            uint64_t read64(uint32_t a) override { return READ64(a); }
            __m128i read128(uint32_t a) override { return READ128(a); }
            void write8(uint32_t a, uint8_t v) override { checkZeroPageWrite(ctx, a, 1u, v); WRITE8(a, v); }
            void write16(uint32_t a, uint16_t v) override { checkZeroPageWrite(ctx, a, 2u, v); WRITE16(a, v); }
            void write32(uint32_t a, uint32_t v) override { checkZeroPageWrite(ctx, a, 4u, v); WRITE32(a, v); }
            void write64(uint32_t a, uint64_t v) override { checkZeroPageWrite(ctx, a, 8u, v); WRITE64(a, v); }
            void write128(uint32_t a, __m128i v) override { checkZeroPageWrite(ctx, a, 16u, (uint64_t)_mm_cvtsi128_si64(v)); WRITE128(a, v); }
        };

        // Copy-on-write view of RDRAM: reads see earlier overlay writes, then the real memory.
        // Any I/O (special address) access aborts the verification run.
        struct OverlayMemory final : MemoryAccess
        {
            const uint8_t *rdram;
            bool *aborted;
            std::unordered_map<uint32_t, uint8_t> bytes;
            OverlayMemory(const uint8_t *r, bool *abortFlag) : rdram(r), aborted(abortFlag) {}

            bool special(uint32_t a)
            {
                if (PS2Runtime::isSpecialAddress(a))
                {
                    *aborted = true;
                    return true;
                }
                return false;
            }
            uint8_t byteAt(uint32_t a)
            {
                const uint32_t p = a & PS2_RAM_MASK;
                const auto it = bytes.find(p);
                return it != bytes.end() ? it->second : rdram[p];
            }
            void setByte(uint32_t a, uint8_t v) { bytes[a & PS2_RAM_MASK] = v; }
            template <typename T> T readT(uint32_t a)
            {
                if (special(a))
                    return T{};
                T value{};
                uint8_t raw[sizeof(T)];
                for (size_t i = 0; i < sizeof(T); ++i)
                    raw[i] = byteAt(a + static_cast<uint32_t>(i));
                std::memcpy(&value, raw, sizeof(T));
                return value;
            }
            template <typename T> void writeT(uint32_t a, T value)
            {
                if (special(a))
                    return;
                uint8_t raw[sizeof(T)];
                std::memcpy(raw, &value, sizeof(T));
                for (size_t i = 0; i < sizeof(T); ++i)
                    setByte(a + static_cast<uint32_t>(i), raw[i]);
            }
            uint8_t read8(uint32_t a) override { return readT<uint8_t>(a); }
            uint16_t read16(uint32_t a) override { return readT<uint16_t>(a); }
            uint32_t read32(uint32_t a) override { return readT<uint32_t>(a); }
            uint64_t read64(uint32_t a) override { return readT<uint64_t>(a); }
            __m128i read128(uint32_t a) override { return readT<__m128i>(a & ~0xFu); }
            void write8(uint32_t a, uint8_t v) override { writeT(a, v); }
            void write16(uint32_t a, uint16_t v) override { writeT(a, v); }
            void write32(uint32_t a, uint32_t v) override { writeT(a, v); }
            void write64(uint32_t a, uint64_t v) override { writeT(a, v); }
            void write128(uint32_t a, __m128i v) override { writeT(a & ~0xFu, v); }
        };

        struct Interpreter
        {
            uint8_t *rdram;
            R5900Context *ctx;
            PS2Runtime *runtime;
            MemoryAccess *mem;
            // Verification mode: anything with side effects outside registers/RAM stops the run.
            bool verify = false;
            bool aborted = false;

            bool abortIfVerifying()
            {
                if (!verify)
                    return false;
                aborted = true;
                return true;
            }

            void setFpuCondition(bool value)
            {
                if (value)
                    ctx->fcr31 |= 0x00800000u;
                else
                    ctx->fcr31 &= ~0x00800000u;
            }

            bool fpuCondition() const { return (ctx->fcr31 & 0x00800000u) != 0u; }

            // Executes one non-control-transfer instruction. Returns false if the instruction
            // is a branch/jump (handled by the caller) or unknown.
            void executeSimple(uint32_t pc, uint32_t insn);
            void executeSpecial(uint32_t pc, uint32_t insn);
            void executeMmi(uint32_t pc, uint32_t insn);
            void executeCop0(uint32_t pc, uint32_t insn);
            void executeCop1(uint32_t pc, uint32_t insn);
            void executeCop2(uint32_t pc, uint32_t insn);
        };

        void Interpreter::executeSpecial(uint32_t pc, uint32_t insn)
        {
            const uint32_t rs = rsOf(insn), rt = rtOf(insn), rd = rdOf(insn), sa = saOf(insn);
            switch (insn & 0x3Fu)
            {
            case 0x00: SET_GPR_S32(ctx, rd, (int32_t)(GPR_U32(ctx, rt) << sa)); break;                       // SLL
            case 0x02: SET_GPR_S32(ctx, rd, (int32_t)(GPR_U32(ctx, rt) >> sa)); break;                       // SRL
            case 0x03: SET_GPR_S32(ctx, rd, GPR_S32(ctx, rt) >> sa); break;                                  // SRA
            case 0x04: SET_GPR_S32(ctx, rd, (int32_t)(GPR_U32(ctx, rt) << (GPR_U32(ctx, rs) & 31u))); break; // SLLV
            case 0x06: SET_GPR_S32(ctx, rd, (int32_t)(GPR_U32(ctx, rt) >> (GPR_U32(ctx, rs) & 31u))); break; // SRLV
            case 0x07: SET_GPR_S32(ctx, rd, GPR_S32(ctx, rt) >> (GPR_U32(ctx, rs) & 31u)); break;            // SRAV
            case 0x0A: if (GPR_U64(ctx, rt) == 0u) SET_GPR_U64(ctx, rd, GPR_U64(ctx, rs)); break;            // MOVZ
            case 0x0B: if (GPR_U64(ctx, rt) != 0u) SET_GPR_U64(ctx, rd, GPR_U64(ctx, rs)); break;            // MOVN
            case 0x0C:                                                                                       // SYSCALL
                ctx->pc = pc + 4u;
                if (!abortIfVerifying()) runtime->handleSyscall(rdram, ctx, (insn >> 6) & 0xFFFFFu);
                break;
            case 0x0D: ctx->pc = pc; if (!abortIfVerifying()) runtime->handleBreak(rdram, ctx); break; // BREAK
            case 0x0F: break;                                                 // SYNC
            case 0x10: SET_GPR_U64(ctx, rd, ctx->hi); break;                  // MFHI
            case 0x11: ctx->hi = GPR_U64(ctx, rs); break;                     // MTHI
            case 0x12: SET_GPR_U64(ctx, rd, ctx->lo); break;                  // MFLO
            case 0x13: ctx->lo = GPR_U64(ctx, rs); break;                     // MTLO
            case 0x14: SET_GPR_U64(ctx, rd, GPR_U64(ctx, rt) << (GPR_U32(ctx, rs) & 63u)); break;            // DSLLV
            case 0x16: SET_GPR_U64(ctx, rd, GPR_U64(ctx, rt) >> (GPR_U32(ctx, rs) & 63u)); break;            // DSRLV
            case 0x17: SET_GPR_S64(ctx, rd, GPR_S64(ctx, rt) >> (GPR_U32(ctx, rs) & 63u)); break;            // DSRAV
            case 0x18:                                                                                       // MULT
            {
                const int64_t result = (int64_t)GPR_S32(ctx, rs) * (int64_t)GPR_S32(ctx, rt);
                ctx->lo = (uint64_t)(int64_t)(int32_t)result;
                ctx->hi = (uint64_t)(int64_t)(int32_t)(result >> 32);
                SET_GPR_S32(ctx, rd, (int32_t)result);
                break;
            }
            case 0x19: // MULTU
            {
                const uint64_t result = (uint64_t)GPR_U32(ctx, rs) * (uint64_t)GPR_U32(ctx, rt);
                ctx->lo = (uint64_t)(int64_t)(int32_t)(uint32_t)result;
                ctx->hi = (uint64_t)(int64_t)(int32_t)(uint32_t)(result >> 32);
                SET_GPR_S32(ctx, rd, (int32_t)(uint32_t)result);
                break;
            }
            case 0x1A: // DIV
            {
                const int32_t divisor = GPR_S32(ctx, rt), dividend = GPR_S32(ctx, rs);
                if (divisor == 0)
                {
                    ctx->lo = (dividend < 0) ? 1ull : 0xFFFFFFFFFFFFFFFFull;
                    ctx->hi = (uint64_t)(int64_t)dividend;
                }
                else if (divisor == -1 && dividend == INT32_MIN)
                {
                    ctx->lo = (uint64_t)(int64_t)INT32_MIN;
                    ctx->hi = 0u;
                }
                else
                {
                    ctx->lo = (uint64_t)(int64_t)(dividend / divisor);
                    ctx->hi = (uint64_t)(int64_t)(dividend % divisor);
                }
                break;
            }
            case 0x1B: // DIVU
            {
                const uint32_t divisor = GPR_U32(ctx, rt), dividend = GPR_U32(ctx, rs);
                if (divisor == 0u)
                {
                    ctx->lo = 0xFFFFFFFFFFFFFFFFull;
                    ctx->hi = (uint64_t)(int64_t)(int32_t)dividend;
                }
                else
                {
                    ctx->lo = (uint64_t)(int64_t)(int32_t)(dividend / divisor);
                    ctx->hi = (uint64_t)(int64_t)(int32_t)(dividend % divisor);
                }
                break;
            }
            case 0x20: // ADD
            case 0x21: SET_GPR_S32(ctx, rd, (int32_t)ADD32(GPR_U32(ctx, rs), GPR_U32(ctx, rt))); break; // ADDU
            case 0x22: // SUB
            case 0x23: SET_GPR_S32(ctx, rd, (int32_t)(GPR_U32(ctx, rs) - GPR_U32(ctx, rt))); break; // SUBU
            case 0x24: SET_GPR_U64(ctx, rd, GPR_U64(ctx, rs) & GPR_U64(ctx, rt)); break;
            case 0x25: SET_GPR_U64(ctx, rd, GPR_U64(ctx, rs) | GPR_U64(ctx, rt)); break;
            case 0x26: SET_GPR_U64(ctx, rd, GPR_U64(ctx, rs) ^ GPR_U64(ctx, rt)); break;
            case 0x27: SET_GPR_U64(ctx, rd, ~(GPR_U64(ctx, rs) | GPR_U64(ctx, rt))); break;
            case 0x28: SET_GPR_U64(ctx, rd, ctx->sa); break;          // MFSA
            case 0x29: ctx->sa = GPR_U32(ctx, rs) & 0xFFu; break;     // MTSA
            case 0x2A: SET_GPR_U64(ctx, rd, GPR_S64(ctx, rs) < GPR_S64(ctx, rt) ? 1u : 0u); break;
            case 0x2B: SET_GPR_U64(ctx, rd, GPR_U64(ctx, rs) < GPR_U64(ctx, rt) ? 1u : 0u); break;
            case 0x2C: // DADD
            case 0x2D: SET_GPR_U64(ctx, rd, GPR_U64(ctx, rs) + GPR_U64(ctx, rt)); break; // DADDU
            case 0x2E: // DSUB
            case 0x2F: SET_GPR_U64(ctx, rd, GPR_U64(ctx, rs) - GPR_U64(ctx, rt)); break; // DSUBU
            case 0x30: if (GPR_S64(ctx, rs) >= GPR_S64(ctx, rt)) if (!abortIfVerifying()) runtime->handleTrap(rdram, ctx); break;
            case 0x31: if (GPR_U64(ctx, rs) >= GPR_U64(ctx, rt)) if (!abortIfVerifying()) runtime->handleTrap(rdram, ctx); break;
            case 0x32: if (GPR_S64(ctx, rs) < GPR_S64(ctx, rt)) if (!abortIfVerifying()) runtime->handleTrap(rdram, ctx); break;
            case 0x33: if (GPR_U64(ctx, rs) < GPR_U64(ctx, rt)) if (!abortIfVerifying()) runtime->handleTrap(rdram, ctx); break;
            case 0x34: if (GPR_U64(ctx, rs) == GPR_U64(ctx, rt)) if (!abortIfVerifying()) runtime->handleTrap(rdram, ctx); break;
            case 0x36: if (GPR_U64(ctx, rs) != GPR_U64(ctx, rt)) if (!abortIfVerifying()) runtime->handleTrap(rdram, ctx); break;
            case 0x38: SET_GPR_U64(ctx, rd, GPR_U64(ctx, rt) << sa); break;
            case 0x3A: SET_GPR_U64(ctx, rd, GPR_U64(ctx, rt) >> sa); break;
            case 0x3B: SET_GPR_S64(ctx, rd, GPR_S64(ctx, rt) >> sa); break;
            case 0x3C: SET_GPR_U64(ctx, rd, GPR_U64(ctx, rt) << (32u + sa)); break;
            case 0x3E: SET_GPR_U64(ctx, rd, GPR_U64(ctx, rt) >> (32u + sa)); break;
            case 0x3F: SET_GPR_S64(ctx, rd, GPR_S64(ctx, rt) >> (32u + sa)); break;
            default: if (!abortIfVerifying()) reportUnimplemented(ctx, pc, insn, "SPECIAL"); break;
            }
        }

        void Interpreter::executeMmi(uint32_t pc, uint32_t insn)
        {
            const uint32_t rs = rsOf(insn), rt = rtOf(insn), rd = rdOf(insn), sa = saOf(insn);
            const __m128i a = GPR_VEC(ctx, rs);
            const __m128i b = GPR_VEC(ctx, rt);
            switch (insn & 0x3Fu)
            {
            case 0x00: // MADD
            case 0x20: // MADD1
            {
                const bool pipe1 = (insn & 0x3Fu) == 0x20u;
                uint64_t &hi = pipe1 ? ctx->hi1 : ctx->hi;
                uint64_t &lo = pipe1 ? ctx->lo1 : ctx->lo;
                const int64_t acc = (int64_t)(((uint64_t)(uint32_t)hi << 32) | (uint32_t)lo);
                const int64_t result = acc + (int64_t)GPR_S32(ctx, rs) * (int64_t)GPR_S32(ctx, rt);
                lo = (uint64_t)(int64_t)(int32_t)result;
                hi = (uint64_t)(int64_t)(int32_t)(result >> 32);
                SET_GPR_S32(ctx, rd, (int32_t)result);
                return;
            }
            case 0x01: // MADDU
            case 0x21: // MADDU1
            {
                const bool pipe1 = (insn & 0x3Fu) == 0x21u;
                uint64_t &hi = pipe1 ? ctx->hi1 : ctx->hi;
                uint64_t &lo = pipe1 ? ctx->lo1 : ctx->lo;
                const uint64_t acc = ((uint64_t)(uint32_t)hi << 32) | (uint32_t)lo;
                const uint64_t result = acc + (uint64_t)GPR_U32(ctx, rs) * (uint64_t)GPR_U32(ctx, rt);
                lo = (uint64_t)(int64_t)(int32_t)(uint32_t)result;
                hi = (uint64_t)(int64_t)(int32_t)(uint32_t)(result >> 32);
                SET_GPR_S32(ctx, rd, (int32_t)(uint32_t)result);
                return;
            }
            case 0x04: // PLZCW
            {
                auto lzc = [](uint32_t v) -> uint32_t
                {
                    const uint32_t x = (v & 0x80000000u) ? ~v : v;
                    uint32_t n = 0;
                    for (int bit = 31; bit >= 0 && !((x >> bit) & 1u); --bit)
                        ++n;
                    return n - 1u;
                };
                const uint64_t v = GPR_U64(ctx, rs);
                SET_GPR_U64(ctx, rd, (uint64_t)lzc((uint32_t)v) | ((uint64_t)lzc((uint32_t)(v >> 32)) << 32));
                return;
            }
            case 0x10: SET_GPR_U64(ctx, rd, ctx->hi1); return; // MFHI1
            case 0x11: ctx->hi1 = GPR_U64(ctx, rs); return;    // MTHI1
            case 0x12: SET_GPR_U64(ctx, rd, ctx->lo1); return; // MFLO1
            case 0x13: ctx->lo1 = GPR_U64(ctx, rs); return;    // MTLO1
            case 0x18:                                         // MULT1
            {
                const int64_t result = (int64_t)GPR_S32(ctx, rs) * (int64_t)GPR_S32(ctx, rt);
                ctx->lo1 = (uint64_t)(int64_t)(int32_t)result;
                ctx->hi1 = (uint64_t)(int64_t)(int32_t)(result >> 32);
                SET_GPR_S32(ctx, rd, (int32_t)result);
                return;
            }
            case 0x19: // MULTU1
            {
                const uint64_t result = (uint64_t)GPR_U32(ctx, rs) * (uint64_t)GPR_U32(ctx, rt);
                ctx->lo1 = (uint64_t)(int64_t)(int32_t)(uint32_t)result;
                ctx->hi1 = (uint64_t)(int64_t)(int32_t)(uint32_t)(result >> 32);
                SET_GPR_S32(ctx, rd, (int32_t)(uint32_t)result);
                return;
            }
            case 0x1A: // DIV1
            {
                const int32_t divisor = GPR_S32(ctx, rt), dividend = GPR_S32(ctx, rs);
                if (divisor == 0)
                {
                    ctx->lo1 = (dividend < 0) ? 1ull : 0xFFFFFFFFFFFFFFFFull;
                    ctx->hi1 = (uint64_t)(int64_t)dividend;
                }
                else if (divisor == -1 && dividend == INT32_MIN)
                {
                    ctx->lo1 = (uint64_t)(int64_t)INT32_MIN;
                    ctx->hi1 = 0u;
                }
                else
                {
                    ctx->lo1 = (uint64_t)(int64_t)(dividend / divisor);
                    ctx->hi1 = (uint64_t)(int64_t)(dividend % divisor);
                }
                return;
            }
            case 0x1B: // DIVU1
            {
                const uint32_t divisor = GPR_U32(ctx, rt), dividend = GPR_U32(ctx, rs);
                if (divisor == 0u)
                {
                    ctx->lo1 = 0xFFFFFFFFFFFFFFFFull;
                    ctx->hi1 = (uint64_t)(int64_t)(int32_t)dividend;
                }
                else
                {
                    ctx->lo1 = (uint64_t)(int64_t)(int32_t)(dividend / divisor);
                    ctx->hi1 = (uint64_t)(int64_t)(int32_t)(dividend % divisor);
                }
                return;
            }
            case 0x30: // PMFHL
            {
                const __m128i lo = hiLoVec(ctx->lo, ctx->lo1);
                const __m128i hi = hiLoVec(ctx->hi, ctx->hi1);
                if (sa == 0u) // LW
                    SET_GPR_VEC(ctx, rd, vecFromWords(vecWord(lo, 0), vecWord(hi, 0), vecWord(lo, 2), vecWord(hi, 2)));
                else if (sa == 1u) // UW
                    SET_GPR_VEC(ctx, rd, vecFromWords(vecWord(lo, 1), vecWord(hi, 1), vecWord(lo, 3), vecWord(hi, 3)));
                else
                    if (!abortIfVerifying()) reportUnimplemented(ctx, pc, insn, "PMFHL");
                return;
            }
            case 0x31: // PMTHL.LW
            {
                const uint32_t w0 = vecWord(a, 0), w1 = vecWord(a, 1), w2 = vecWord(a, 2), w3 = vecWord(a, 3);
                ctx->lo = (ctx->lo & 0xFFFFFFFF00000000ull) | w0;
                ctx->hi = (ctx->hi & 0xFFFFFFFF00000000ull) | w1;
                ctx->lo1 = (ctx->lo1 & 0xFFFFFFFF00000000ull) | w2;
                ctx->hi1 = (ctx->hi1 & 0xFFFFFFFF00000000ull) | w3;
                return;
            }
            case 0x34: SET_GPR_VEC(ctx, rd, _mm_slli_epi16(b, (int)(sa & 15u))); return; // PSLLH
            case 0x36: SET_GPR_VEC(ctx, rd, _mm_srli_epi16(b, (int)(sa & 15u))); return; // PSRLH
            case 0x37: SET_GPR_VEC(ctx, rd, _mm_srai_epi16(b, (int)(sa & 15u))); return; // PSRAH
            case 0x3C: SET_GPR_VEC(ctx, rd, _mm_slli_epi32(b, (int)sa)); return;         // PSLLW
            case 0x3E: SET_GPR_VEC(ctx, rd, _mm_srli_epi32(b, (int)sa)); return;         // PSRLW
            case 0x3F: SET_GPR_VEC(ctx, rd, _mm_srai_epi32(b, (int)sa)); return;         // PSRAW
            case 0x08: // MMI0
                switch (sa)
                {
                case 0: SET_GPR_VEC(ctx, rd, _mm_add_epi32(a, b)); return;     // PADDW
                case 1: SET_GPR_VEC(ctx, rd, _mm_sub_epi32(a, b)); return;     // PSUBW
                case 2: SET_GPR_VEC(ctx, rd, _mm_cmpgt_epi32(a, b)); return;   // PCGTW
                case 3: SET_GPR_VEC(ctx, rd, _mm_max_epi32(a, b)); return;     // PMAXW
                case 4: SET_GPR_VEC(ctx, rd, _mm_add_epi16(a, b)); return;     // PADDH
                case 5: SET_GPR_VEC(ctx, rd, _mm_sub_epi16(a, b)); return;     // PSUBH
                case 6: SET_GPR_VEC(ctx, rd, _mm_cmpgt_epi16(a, b)); return;   // PCGTH
                case 7: SET_GPR_VEC(ctx, rd, _mm_max_epi16(a, b)); return;     // PMAXH
                case 8: SET_GPR_VEC(ctx, rd, _mm_add_epi8(a, b)); return;      // PADDB
                case 9: SET_GPR_VEC(ctx, rd, _mm_sub_epi8(a, b)); return;      // PSUBB
                case 10: SET_GPR_VEC(ctx, rd, _mm_cmpgt_epi8(a, b)); return;   // PCGTB
                case 16: // PADDSW
                case 17: // PSUBSW
                {
                    uint32_t r[4];
                    for (int i = 0; i < 4; ++i)
                    {
                        const int64_t s = sa == 16
                                              ? (int64_t)(int32_t)vecWord(a, i) + (int64_t)(int32_t)vecWord(b, i)
                                              : (int64_t)(int32_t)vecWord(a, i) - (int64_t)(int32_t)vecWord(b, i);
                        const int32_t clamped = s > INT32_MAX ? INT32_MAX : (s < INT32_MIN ? INT32_MIN : (int32_t)s);
                        r[i] = (uint32_t)clamped;
                    }
                    SET_GPR_VEC(ctx, rd, vecFromWords(r[0], r[1], r[2], r[3]));
                    return;
                }
                case 18: SET_GPR_VEC(ctx, rd, _mm_unpacklo_epi32(b, a)); return; // PEXTLW
                case 19: // PPACW
                    SET_GPR_VEC(ctx, rd, vecFromWords(vecWord(b, 0), vecWord(b, 2), vecWord(a, 0), vecWord(a, 2)));
                    return;
                case 20: SET_GPR_VEC(ctx, rd, _mm_adds_epi16(a, b)); return;   // PADDSH
                case 21: SET_GPR_VEC(ctx, rd, _mm_subs_epi16(a, b)); return;   // PSUBSH
                case 22: SET_GPR_VEC(ctx, rd, _mm_unpacklo_epi16(b, a)); return; // PEXTLH
                case 23: // PPACH
                {
                    const __m128i mask = _mm_set1_epi32(0xFFFF);
                    const __m128i lo = _mm_packus_epi32(_mm_and_si128(b, mask), _mm_and_si128(a, mask));
                    SET_GPR_VEC(ctx, rd, lo);
                    return;
                }
                case 24: SET_GPR_VEC(ctx, rd, _mm_adds_epi8(a, b)); return;    // PADDSB
                case 25: SET_GPR_VEC(ctx, rd, _mm_subs_epi8(a, b)); return;    // PSUBSB
                case 26: SET_GPR_VEC(ctx, rd, _mm_unpacklo_epi8(b, a)); return; // PEXTLB
                case 27: // PPACB
                {
                    const __m128i mask = _mm_set1_epi16(0xFF);
                    SET_GPR_VEC(ctx, rd, _mm_packus_epi16(_mm_and_si128(b, mask), _mm_and_si128(a, mask)));
                    return;
                }
                default: break;
                }
                break;
            case 0x28: // MMI1
                switch (sa)
                {
                case 1: SET_GPR_VEC(ctx, rd, _mm_abs_epi32(b)); return;        // PABSW
                case 2: SET_GPR_VEC(ctx, rd, _mm_cmpeq_epi32(a, b)); return;   // PCEQW
                case 3: SET_GPR_VEC(ctx, rd, _mm_min_epi32(a, b)); return;     // PMINW
                case 5: SET_GPR_VEC(ctx, rd, _mm_abs_epi16(b)); return;        // PABSH
                case 6: SET_GPR_VEC(ctx, rd, _mm_cmpeq_epi16(a, b)); return;   // PCEQH
                case 7: SET_GPR_VEC(ctx, rd, _mm_min_epi16(a, b)); return;     // PMINH
                case 10: SET_GPR_VEC(ctx, rd, _mm_cmpeq_epi8(a, b)); return;   // PCEQB
                case 18: SET_GPR_VEC(ctx, rd, _mm_unpackhi_epi32(b, a)); return; // PEXTUW
                case 20: SET_GPR_VEC(ctx, rd, _mm_adds_epu16(a, b)); return;   // PADDUH
                case 21: SET_GPR_VEC(ctx, rd, _mm_subs_epu16(a, b)); return;   // PSUBUH
                case 22: SET_GPR_VEC(ctx, rd, _mm_unpackhi_epi16(b, a)); return; // PEXTUH
                case 24: SET_GPR_VEC(ctx, rd, _mm_adds_epu8(a, b)); return;    // PADDUB
                case 25: SET_GPR_VEC(ctx, rd, _mm_subs_epu8(a, b)); return;    // PSUBUB
                case 26: SET_GPR_VEC(ctx, rd, _mm_unpackhi_epi8(b, a)); return; // PEXTUB
                case 30: SET_GPR_VEC(ctx, rd, PS2_QFSRV(a, b, ctx->sa)); return; // QFSRV
                default: break;
                }
                break;
            case 0x09: // MMI2
                switch (sa)
                {
                case 2: // PSLLVW
                case 3: // PSRLVW
                {
                    const uint64_t r0 = sa == 2 ? (uint64_t)(int64_t)(int32_t)(vecWord(b, 0) << (vecWord(a, 0) & 31u))
                                                : (uint64_t)(int64_t)(int32_t)(vecWord(b, 0) >> (vecWord(a, 0) & 31u));
                    const uint64_t r1 = sa == 2 ? (uint64_t)(int64_t)(int32_t)(vecWord(b, 2) << (vecWord(a, 2) & 31u))
                                                : (uint64_t)(int64_t)(int32_t)(vecWord(b, 2) >> (vecWord(a, 2) & 31u));
                    SET_GPR_VEC(ctx, rd, hiLoVec(r0, r1));
                    return;
                }
                case 8: SET_GPR_VEC(ctx, rd, hiLoVec(ctx->hi, ctx->hi1)); return; // PMFHI
                case 9: SET_GPR_VEC(ctx, rd, hiLoVec(ctx->lo, ctx->lo1)); return; // PMFLO
                case 10: // PINTH
                    SET_GPR_VEC(ctx, rd, _mm_unpacklo_epi16(b, _mm_srli_si128(a, 8)));
                    return;
                case 14: SET_GPR_VEC(ctx, rd, _mm_unpacklo_epi64(b, a)); return; // PCPYLD
                case 16: // PMADDH
                case 20: // PMSUBH
                case 28: // PMULTH
                {
                    alignas(16) int16_t ah[8], bh[8];
                    _mm_store_si128(reinterpret_cast<__m128i *>(ah), a);
                    _mm_store_si128(reinterpret_cast<__m128i *>(bh), b);
                    int32_t prev[8] = {
                        (int32_t)(ctx->lo & 0xFFFFFFFFu), (int32_t)(ctx->lo >> 32),
                        (int32_t)(ctx->hi & 0xFFFFFFFFu), (int32_t)(ctx->hi >> 32),
                        (int32_t)(ctx->lo1 & 0xFFFFFFFFu), (int32_t)(ctx->lo1 >> 32),
                        (int32_t)(ctx->hi1 & 0xFFFFFFFFu), (int32_t)(ctx->hi1 >> 32)};
                    int32_t acc[8];
                    for (int i = 0; i < 8; ++i)
                    {
                        const int32_t p = (int32_t)ah[i] * (int32_t)bh[i];
                        acc[i] = (sa == 28) ? p : (sa == 16 ? (prev[i] + p) : (prev[i] - p));
                    }
                    ctx->lo = ((uint64_t)(uint32_t)acc[1] << 32) | (uint32_t)acc[0];
                    ctx->hi = ((uint64_t)(uint32_t)acc[3] << 32) | (uint32_t)acc[2];
                    ctx->lo1 = ((uint64_t)(uint32_t)acc[5] << 32) | (uint32_t)acc[4];
                    ctx->hi1 = ((uint64_t)(uint32_t)acc[7] << 32) | (uint32_t)acc[6];
                    SET_GPR_VEC(ctx, rd, vecFromWords((uint32_t)acc[0], (uint32_t)acc[2], (uint32_t)acc[4], (uint32_t)acc[6]));
                    return;
                }
                case 17: // PHMADH
                case 21: // PHMSBH
                {
                    alignas(16) int16_t ah[8], bh[8];
                    _mm_store_si128(reinterpret_cast<__m128i *>(ah), a);
                    _mm_store_si128(reinterpret_cast<__m128i *>(bh), b);
                    int32_t r[4];
                    for (int i = 0; i < 4; ++i)
                    {
                        const int32_t p0 = (int32_t)ah[i * 2] * (int32_t)bh[i * 2];
                        const int32_t p1 = (int32_t)ah[i * 2 + 1] * (int32_t)bh[i * 2 + 1];
                        r[i] = (sa == 17) ? (p1 + p0) : (p1 - p0);
                    }
                    ctx->lo = Ps2SignExt32ToU64((uint32_t)r[0]);
                    ctx->hi = Ps2SignExt32ToU64((uint32_t)r[1]);
                    ctx->lo1 = Ps2SignExt32ToU64((uint32_t)r[2]);
                    ctx->hi1 = Ps2SignExt32ToU64((uint32_t)r[3]);
                    SET_GPR_VEC(ctx, rd, vecFromWords((uint32_t)r[0], (uint32_t)r[1], (uint32_t)r[2], (uint32_t)r[3]));
                    return;
                }
                case 18: SET_GPR_VEC(ctx, rd, _mm_and_si128(a, b)); return;      // PAND
                case 19: SET_GPR_VEC(ctx, rd, _mm_xor_si128(a, b)); return;      // PXOR
                case 26: SET_GPR_VEC(ctx, rd, _mm_shufflehi_epi16(_mm_shufflelo_epi16(b, 0xC6), 0xC6)); return; // PEXEH
                case 27: SET_GPR_VEC(ctx, rd, _mm_shufflehi_epi16(_mm_shufflelo_epi16(b, 0x1B), 0x1B)); return; // PREVH
                case 30: SET_GPR_VEC(ctx, rd, _mm_shuffle_epi32(b, 0xC6)); return; // PEXEW
                case 31: SET_GPR_VEC(ctx, rd, _mm_shuffle_epi32(b, 0xC9)); return; // PROT3W
                default: break;
                }
                break;
            case 0x29: // MMI3
                switch (sa)
                {
                case 3: // PSRAVW
                {
                    const uint64_t r0 = (uint64_t)(int64_t)((int32_t)vecWord(b, 0) >> (vecWord(a, 0) & 31u));
                    const uint64_t r1 = (uint64_t)(int64_t)((int32_t)vecWord(b, 2) >> (vecWord(a, 2) & 31u));
                    SET_GPR_VEC(ctx, rd, hiLoVec(r0, r1));
                    return;
                }
                case 8: // PMTHI
                    ctx->hi = (uint64_t)_mm_cvtsi128_si64(a);
                    ctx->hi1 = (uint64_t)_mm_cvtsi128_si64(_mm_srli_si128(a, 8));
                    return;
                case 9: // PMTLO
                    ctx->lo = (uint64_t)_mm_cvtsi128_si64(a);
                    ctx->lo1 = (uint64_t)_mm_cvtsi128_si64(_mm_srli_si128(a, 8));
                    return;
                case 10: // PINTEH
                {
                    const __m128i mask = _mm_set1_epi32(0xFFFF);
                    SET_GPR_VEC(ctx, rd, _mm_or_si128(_mm_and_si128(b, mask), _mm_slli_epi32(a, 16)));
                    return;
                }
                case 14: SET_GPR_VEC(ctx, rd, _mm_unpackhi_epi64(a, b)); return;  // PCPYUD
                case 18: SET_GPR_VEC(ctx, rd, _mm_or_si128(a, b)); return;        // POR
                case 19: SET_GPR_VEC(ctx, rd, _mm_xor_si128(_mm_or_si128(a, b), _mm_set1_epi32(-1))); return; // PNOR
                case 26: SET_GPR_VEC(ctx, rd, _mm_shufflehi_epi16(_mm_shufflelo_epi16(b, 0xD8), 0xD8)); return; // PEXCH
                case 27: SET_GPR_VEC(ctx, rd, _mm_shufflehi_epi16(_mm_shufflelo_epi16(b, 0x00), 0x00)); return; // PCPYH
                case 30: SET_GPR_VEC(ctx, rd, _mm_shuffle_epi32(b, 0xD8)); return; // PEXCW
                default: break;
                }
                break;
            default:
                break;
            }
            if (!abortIfVerifying()) reportUnimplemented(ctx, pc, insn, "MMI");
        }

        void Interpreter::executeCop0(uint32_t pc, uint32_t insn)
        {
            const uint32_t rt = rtOf(insn), rd = rdOf(insn);
            switch (rsOf(insn))
            {
            case 0x00: // MFC0
            {
                uint32_t value = 0u;
                switch (rd)
                {
                case 8: value = ctx->cop0_badvaddr; break;
                case 9: ps2UpdateCop0Count(ctx); value = ctx->cop0_count; break;
                case 11: value = ctx->cop0_compare; break;
                case 12: value = ctx->cop0_status; break;
                case 13: value = ctx->cop0_cause; break;
                case 14: value = ctx->cop0_epc; break;
                case 15: value = ctx->cop0_prid; break;
                case 16: value = ctx->cop0_config; break;
                case 30: value = ctx->cop0_errorepc; break;
                default: break;
                }
                SET_GPR_S32(ctx, rt, (int32_t)value);
                return;
            }
            case 0x04: // MTC0
            {
                const uint32_t value = GPR_U32(ctx, rt);
                switch (rd)
                {
                case 9: ctx->cop0_count = value; break;
                case 11: ctx->cop0_compare = value; break;
                case 12: ctx->cop0_status = value; break;
                case 13: ctx->cop0_cause = value; break;
                case 14: ctx->cop0_epc = value; break;
                case 30: ctx->cop0_errorepc = value; break;
                default: break;
                }
                return;
            }
            case 0x10: // C0
                switch (insn & 0x3Fu)
                {
                case 0x38: ctx->cop0_status |= 0x10000u; return;  // EI
                case 0x39: ctx->cop0_status &= ~0x10000u; return; // DI
                case 0x02: case 0x06: case 0x08: return;          // TLBWI/TLBWR/TLBP
                default: break;
                }
                break;
            default:
                break;
            }
            if (!abortIfVerifying()) reportUnimplemented(ctx, pc, insn, "COP0");
        }

        // PS2 R5900 COP1/VU0 total-order key: exponent 0 is +/-0 (key 0), and exponent 255
        // (0x7F800000..0x7FFFFFFF / 0xFF800000..0xFFFFFFFF) is an ordinary finite range above exponent 254,
        // NEVER an unordered IEEE-754 NaN.
        inline int32_t ps2FloatOrderKey(float f) noexcept
        {
            uint32_t u = 0u;
            std::memcpy(&u, &f, sizeof(u));
            if ((u & 0x7F800000u) == 0u)
                return 0;
            const int32_t mag = static_cast<int32_t>(u & 0x7FFFFFFFu);
            return (u & 0x80000000u) ? -mag : mag;
        }

        void Interpreter::executeCop1(uint32_t pc, uint32_t insn)
        {
            const uint32_t fmt = rsOf(insn);
            const uint32_t ft = rtOf(insn), fs = rdOf(insn), fd = saOf(insn);
            switch (fmt)
            {
            case 0x00: // MFC1
            {
                uint32_t bits;
                std::memcpy(&bits, &ctx->f[fs], sizeof(bits));
                SET_GPR_S32(ctx, ft, (int32_t)bits);
                return;
            }
            case 0x02: // CFC1
                SET_GPR_S32(ctx, ft, (int32_t)(fs == 31u ? ctx->fcr31 : (fs == 0u ? 0x2E00u : 0u)));
                return;
            case 0x04: // MTC1
            {
                const uint32_t bits = GPR_U32(ctx, ft);
                std::memcpy(&ctx->f[fs], &bits, sizeof(bits));
                return;
            }
            case 0x06: // CTC1
                if (fs == 31u)
                    ctx->fcr31 = GPR_U32(ctx, ft);
                return;
            case 0x10: // S
            {
                const float s = ctx->f[fs], t = ctx->f[ft];
                switch (insn & 0x3Fu)
                {
                case 0x00: ctx->f[fd] = FPU_ADD_S(s, t); return;
                case 0x01: ctx->f[fd] = FPU_SUB_S(s, t); return;
                case 0x02: ctx->f[fd] = FPU_MUL_S(s, t); return;
                case 0x03: ctx->f[fd] = FPU_DIV_S(s, t); return;
                case 0x04: ctx->f[fd] = FPU_SQRT_S(t); return;
                case 0x05:
                {
                    uint32_t u = 0u;
                    std::memcpy(&u, &s, sizeof(u));
                    u &= 0x7FFFFFFFu;
                    std::memcpy(&ctx->f[fd], &u, sizeof(u));
                    return;
                }
                case 0x06: ctx->f[fd] = s; return;
                case 0x07:
                {
                    uint32_t u = 0u;
                    std::memcpy(&u, &s, sizeof(u));
                    u ^= 0x80000000u;
                    std::memcpy(&ctx->f[fd], &u, sizeof(u));
                    return;
                }
                case 0x16: ctx->f[fd] = FPU_RSQRT_S(s, t); return; // RSQRT
                case 0x18: ctx->f_acc = FPU_ADD_S(s, t); return;  // ADDA
                case 0x19: ctx->f_acc = FPU_SUB_S(s, t); return;  // SUBA
                case 0x1A: ctx->f_acc = FPU_MUL_S(s, t); return;  // MULA
                case 0x1C: ctx->f[fd] = FPU_ADD_S(ctx->f_acc, FPU_MUL_S(s, t)); return; // MADD
                case 0x1D: ctx->f[fd] = FPU_SUB_S(ctx->f_acc, FPU_MUL_S(s, t)); return; // MSUB
                case 0x1E: ctx->f_acc = FPU_ADD_S(ctx->f_acc, FPU_MUL_S(s, t)); return; // MADDA
                case 0x1F: ctx->f_acc = FPU_SUB_S(ctx->f_acc, FPU_MUL_S(s, t)); return; // MSUBA
                case 0x24: // CVT.W.S
                {
                    const int32_t value = ps2_fpu_cvt_w_s(s);
                    std::memcpy(&ctx->f[fd], &value, sizeof(value));
                    return;
                }
                case 0x28:
                {
                    uint32_t aBits = 0u, bBits = 0u;
                    std::memcpy(&aBits, &s, sizeof(aBits));
                    std::memcpy(&bBits, &t, sizeof(bBits));
                    const uint32_t rBits = ps2_fpu_max_bits(aBits, bBits);
                    std::memcpy(&ctx->f[fd], &rBits, sizeof(rBits));
                    return; // MAX
                }
                case 0x29:
                {
                    uint32_t aBits = 0u, bBits = 0u;
                    std::memcpy(&aBits, &s, sizeof(aBits));
                    std::memcpy(&bBits, &t, sizeof(bBits));
                    const uint32_t rBits = ps2_fpu_min_bits(aBits, bBits);
                    std::memcpy(&ctx->f[fd], &rBits, sizeof(rBits));
                    return; // MIN
                }
                case 0x30: case 0x31: case 0x38: case 0x39:
                    setFpuCondition(false);
                    return; // C.F / C.UN / C.SF / C.NGLE
                case 0x32: case 0x33: case 0x3A: case 0x3B:
                    setFpuCondition(ps2FloatOrderKey(s) == ps2FloatOrderKey(t));
                    return; // C.EQ / C.UEQ / C.SEQ / C.NGL
                case 0x34: case 0x35: case 0x3C: case 0x3D:
                    setFpuCondition(ps2FloatOrderKey(s) < ps2FloatOrderKey(t));
                    return; // C.LT / C.ULT / C.OLT / C.NGE
                case 0x36: case 0x37: case 0x3E: case 0x3F:
                    setFpuCondition(ps2FloatOrderKey(s) <= ps2FloatOrderKey(t));
                    return; // C.LE / C.ULE / C.OLE / C.NGT
                default: break;
                }
                break;
            }
            case 0x14: // W
                if ((insn & 0x3Fu) == 0x20u) // CVT.S.W
                {
                    int32_t value;
                    std::memcpy(&value, &ctx->f[fs], sizeof(value));
                    ctx->f[fd] = (float)value;
                    return;
                }
                break;
            default:
                break;
            }
            if (!abortIfVerifying()) reportUnimplemented(ctx, pc, insn, "COP1");
        }

        // VU0 floats never hold infinities or NaNs: overflow saturates to +/-FLT_MAX.
        inline float vuFix(float value)
        {
            if (!std::isfinite(value))
                return std::signbit(value) ? -3.4028235e38f : 3.4028235e38f;
            return value;
        }

        void Interpreter::executeCop2(uint32_t pc, uint32_t insn)
        {
            const uint32_t rt = rtOf(insn), rd = rdOf(insn);
            if ((insn & 0x02000000u) == 0u)
            {
                switch (rsOf(insn))
                {
                case 0x01: SET_GPR_VEC(ctx, rt, _mm_castps_si128(ctx->vu0_vf[rd])); return; // QMFC2
                case 0x02:                                                                     // CFC2
                {
                    uint32_t value = 0u;
                    if (rd < 16u)
                        value = ctx->vi[rd];
                    else if (rd == 16u)
                        value = ctx->vu0_status;
                    else if (rd == 17u)
                        value = ctx->vu0_mac_flags;
                    else if (rd == 18u)
                        value = ctx->vu0_clip_flags & 0xFFFFFFu;
                    else if (rd == 20u)
                    {
                        alignas(16) uint32_t rw[4];
                        _mm_store_si128(reinterpret_cast<__m128i *>(rw), _mm_castps_si128(ctx->vu0_r));
                        value = rw[0];
                    }
                    else if (rd == 21u)
                        std::memcpy(&value, &ctx->vu0_i, sizeof(value));
                    else if (rd == 22u)
                        std::memcpy(&value, &ctx->vu0_q, sizeof(value));
                    else if (rd == 27u)
                        value = ctx->vu0_cmsar0;
                    else if (abortIfVerifying())
                        return;
                    SET_GPR_S32(ctx, rt, (int32_t)value);
                    return;
                }
                case 0x05: // QMTC2
                    if (rd != 0u)
                        ctx->vu0_vf[rd] = _mm_castsi128_ps(GPR_VEC(ctx, rt));
                    return;
                case 0x06: // CTC2
                {
                    const uint32_t value = GPR_U32(ctx, rt);
                    if (rd > 0u && rd < 16u)
                        ctx->vi[rd] = (uint16_t)value;
                    else if (rd == 16u)
                        ctx->vu0_status = (uint16_t)value;
                    else if (rd == 18u)
                        ctx->vu0_clip_flags = value & 0xFFFFFFu;
                    else if (rd == 20u)
                        ctx->vu0_r = _mm_castsi128_ps(_mm_set1_epi32((int32_t)(0x3F800000u | (value & 0x007FFFFFu))));
                    else if (rd == 21u)
                        std::memcpy(&ctx->vu0_i, &value, sizeof(value));
                    else if (rd == 22u)
                        std::memcpy(&ctx->vu0_q, &value, sizeof(value));
                    else if (rd == 27u)
                        ctx->vu0_cmsar0 = value;
                    else if (rd != 0u && abortIfVerifying())
                        return;
                    return;
                }
                default:
                    break;
                }
                if (!abortIfVerifying())
                    reportUnimplemented(ctx, pc, insn, "COP2");
                return;
            }

            // ---- VU0 macro operations ----
            const uint32_t dest = (insn >> 21) & 0xFu; // bit3 = x, bit2 = y, bit1 = z, bit0 = w
            const uint32_t ft = rt, fs = rd, fd = saOf(insn);
            const uint32_t funct = insn & 0x3Fu;
            auto load = [&](uint32_t reg, float out[4])
            {
                if (reg == 0u)
                {
                    out[0] = 0.0f; out[1] = 0.0f; out[2] = 0.0f; out[3] = 1.0f;
                    return;
                }
                std::memcpy(out, &ctx->vu0_vf[reg], 16);
            };
            auto store = [&](uint32_t reg, const float in[4])
            {
                if (reg == 0u)
                    return;
                float cur[4];
                std::memcpy(cur, &ctx->vu0_vf[reg], 16);
                for (int i = 0; i < 4; ++i)
                    if ((dest >> (3 - i)) & 1u)
                        cur[i] = in[i];
                std::memcpy(&ctx->vu0_vf[reg], cur, 16);
            };
            auto storeAcc = [&](const float in[4])
            {
                float cur[4];
                std::memcpy(cur, &ctx->vu0_acc, 16);
                for (int i = 0; i < 4; ++i)
                    if ((dest >> (3 - i)) & 1u)
                        cur[i] = in[i];
                std::memcpy(&ctx->vu0_acc, cur, 16);
            };
            float s[4], t[4], acc[4], r[4];
            load(fs, s);
            load(ft, t);
            std::memcpy(acc, &ctx->vu0_acc, 16);
            const float q = ctx->vu0_q;
            const float iv = ctx->vu0_i;

            // kind: 0 add, 1 sub, 2 madd (acc + s*b), 3 msub (acc - s*b), 4 max, 5 min, 6 mul
            auto arith = [&](int kind, const float b[4], float out[4])
            {
                for (int i = 0; i < 4; ++i)
                {
                    float v = 0.0f;
                    switch (kind)
                    {
                    case 0: v = ps2_fadd(s[i], b[i]); break;
                    case 1: v = ps2_fsub(s[i], b[i]); break;
                    case 2: v = ps2_fadd(acc[i], ps2_fmul(s[i], b[i])); break;
                    case 3: v = ps2_fsub(acc[i], ps2_fmul(s[i], b[i])); break;
                    case 4:
                    {
                        uint32_t aBits = 0u, bBits = 0u;
                        std::memcpy(&aBits, &s[i], sizeof(aBits));
                        std::memcpy(&bBits, &b[i], sizeof(bBits));
                        const uint32_t rBits = ps2_fpu_max_bits(aBits, bBits);
                        std::memcpy(&v, &rBits, sizeof(rBits));
                        out[i] = v;
                        continue;
                    }
                    case 5:
                    {
                        uint32_t aBits = 0u, bBits = 0u;
                        std::memcpy(&aBits, &s[i], sizeof(aBits));
                        std::memcpy(&bBits, &b[i], sizeof(bBits));
                        const uint32_t rBits = ps2_fpu_min_bits(aBits, bBits);
                        std::memcpy(&v, &rBits, sizeof(rBits));
                        out[i] = v;
                        continue;
                    }
                    default: v = ps2_fmul(s[i], b[i]); break;
                    }
                    out[i] = v;
                }
            };
            auto splat = [](float v, float out[4]) { out[0] = out[1] = out[2] = out[3] = v; };

            if (funct < 0x3Cu)
            {
                float b[4];
                if (funct < 0x1Cu)
                {
                    splat(t[funct & 3u], b);
                    static const int kKinds[7] = {0, 1, 2, 3, 4, 5, 6};
                    arith(kKinds[funct >> 2], b, r);
                    store(fd, r);
                    return;
                }
                switch (funct)
                {
                case 0x1C: splat(q, b); arith(6, b, r); store(fd, r); return;  // VMULq
                case 0x1D: splat(iv, b); arith(4, b, r); store(fd, r); return; // VMAXi
                case 0x1E: splat(iv, b); arith(6, b, r); store(fd, r); return; // VMULi
                case 0x1F: splat(iv, b); arith(5, b, r); store(fd, r); return; // VMINIi
                case 0x20: splat(q, b); arith(0, b, r); store(fd, r); return;  // VADDq
                case 0x21: splat(q, b); arith(2, b, r); store(fd, r); return;  // VMADDq
                case 0x22: splat(iv, b); arith(0, b, r); store(fd, r); return; // VADDi
                case 0x23: splat(iv, b); arith(2, b, r); store(fd, r); return; // VMADDi
                case 0x24: splat(q, b); arith(1, b, r); store(fd, r); return;  // VSUBq
                case 0x25: splat(q, b); arith(3, b, r); store(fd, r); return;  // VMSUBq
                case 0x26: splat(iv, b); arith(1, b, r); store(fd, r); return; // VSUBi
                case 0x27: splat(iv, b); arith(3, b, r); store(fd, r); return; // VMSUBi
                case 0x28: arith(0, t, r); store(fd, r); return;               // VADD
                case 0x29: arith(2, t, r); store(fd, r); return;               // VMADD
                case 0x2A: arith(6, t, r); store(fd, r); return;               // VMUL
                case 0x2B: arith(4, t, r); store(fd, r); return;               // VMAX
                case 0x2C: arith(1, t, r); store(fd, r); return;               // VSUB
                case 0x2D: arith(3, t, r); store(fd, r); return;               // VMSUB
                case 0x2E:                                                     // VOPMSUB
                    r[0] = ps2_fsub(acc[0], ps2_fmul(s[1], t[2]));
                    r[1] = ps2_fsub(acc[1], ps2_fmul(s[2], t[0]));
                    r[2] = ps2_fsub(acc[2], ps2_fmul(s[0], t[1]));
                    r[3] = 0.0f;
                    store(fd, r);
                    return;
                case 0x2F: arith(5, t, r); store(fd, r); return; // VMINI
                case 0x30: if ((fd & 15u) != 0u) ctx->vi[fd & 15u] = (uint16_t)(ctx->vi[fs & 15u] + ctx->vi[ft & 15u]); return; // VIADD
                case 0x31: if ((fd & 15u) != 0u) ctx->vi[fd & 15u] = (uint16_t)(ctx->vi[fs & 15u] - ctx->vi[ft & 15u]); return; // VISUB
                case 0x32:                                                                                                    // VIADDI
                {
                    const int32_t imm5 = (fd & 0x10u) ? (int32_t)(fd | ~0x1Fu) : (int32_t)fd;
                    if ((ft & 15u) != 0u)
                        ctx->vi[ft & 15u] = (uint16_t)(ctx->vi[fs & 15u] + imm5);
                    return;
                }
                case 0x34: if ((fd & 15u) != 0u) ctx->vi[fd & 15u] = (uint16_t)(ctx->vi[fs & 15u] & ctx->vi[ft & 15u]); return; // VIAND
                case 0x35: if ((fd & 15u) != 0u) ctx->vi[fd & 15u] = (uint16_t)(ctx->vi[fs & 15u] | ctx->vi[ft & 15u]); return; // VIOR
                case 0x38: // VCALLMS
                    if (abortIfVerifying())
                        return;
                    runtime->vu0StartMicroProgram(rdram, ctx, ((insn >> 6) & 0x7FFFu) << 3);
                    return;
                case 0x39: // VCALLMSR
                    if (abortIfVerifying())
                        return;
                    runtime->vu0StartMicroProgram(rdram, ctx, (uint32_t)ctx->vu0_cmsar0 << 3);
                    return;
                default:
                    break;
                }
            }
            else
            {
                const uint32_t op2 = (((insn >> 6) & 0x1Fu) << 2) | (insn & 3u);
                float b[4];
                if (op2 < 0x10u || (op2 >= 0x18u && op2 < 0x1Cu))
                {
                    splat(t[op2 & 3u], b);
                    const uint32_t group = op2 >> 2; // 0 adda, 1 suba, 2 madda, 3 msuba, 6 mula
                    const int kind = group == 0u ? 0 : group == 1u ? 1 : group == 2u ? 2 : group == 3u ? 3 : 6;
                    arith(kind, b, r);
                    storeAcc(r);
                    return;
                }
                switch (op2)
                {
                case 0x10: case 0x11: case 0x12: case 0x13: // VITOF0/4/12/15
                {
                    static const float kScale[4] = {1.0f, 1.0f / 16.0f, 1.0f / 4096.0f, 1.0f / 32768.0f};
                    int32_t bits[4];
                    std::memcpy(bits, s, 16);
                    for (int i = 0; i < 4; ++i)
                        r[i] = (float)bits[i] * kScale[op2 & 3u];
                    store(ft, r);
                    return;
                }
                case 0x14: case 0x15: case 0x16: case 0x17: // VFTOI0/4/12/15
                {
                    static const float kScale[4] = {1.0f, 16.0f, 4096.0f, 32768.0f};
                    int32_t bits[4];
                    for (int i = 0; i < 4; ++i)
                    {
                        const float v = ps2_fmul(s[i], kScale[op2 & 3u]);
                        bits[i] = ps2_fpu_cvt_w_s(v);
                    }
                    std::memcpy(r, bits, 16);
                    store(ft, r);
                    return;
                }
                case 0x1C: splat(q, b); arith(6, b, r); storeAcc(r); return;     // VMULAq
                case 0x1D:
                    for (int i = 0; i < 4; ++i)
                    {
                        uint32_t u = 0u;
                        std::memcpy(&u, &s[i], sizeof(u));
                        u &= 0x7FFFFFFFu;
                        std::memcpy(&r[i], &u, sizeof(u));
                    }
                    store(ft, r);
                    return; // VABS
                case 0x1E: splat(iv, b); arith(6, b, r); storeAcc(r); return;    // VMULAi
                case 0x1F:                                                       // VCLIPw
                {
                    uint32_t wBits = 0u;
                    std::memcpy(&wBits, &t[3], sizeof(wBits));
                    wBits &= 0x7FFFFFFFu;
                    float wAbs = 0.0f;
                    std::memcpy(&wAbs, &wBits, sizeof(wAbs));
                    const int32_t wKey = ps2FloatOrderKey(wAbs);
                    uint32_t flags = 0u;
                    for (int i = 0; i < 3; ++i)
                    {
                        const int32_t sKey = ps2FloatOrderKey(s[i]);
                        if (sKey > wKey) flags |= 1u << (i * 2);
                        if (sKey < -wKey) flags |= 2u << (i * 2);
                    }
                    ctx->vu0_clip_flags = ((ctx->vu0_clip_flags << 6) | flags) & 0xFFFFFFu;
                    return;
                }
                case 0x20: splat(q, b); arith(0, b, r); storeAcc(r); return;  // VADDAq
                case 0x21: splat(q, b); arith(2, b, r); storeAcc(r); return;  // VMADDAq
                case 0x22: splat(iv, b); arith(0, b, r); storeAcc(r); return; // VADDAi
                case 0x23: splat(iv, b); arith(2, b, r); storeAcc(r); return; // VMADDAi
                case 0x24: splat(q, b); arith(1, b, r); storeAcc(r); return;  // VSUBAq
                case 0x25: splat(q, b); arith(3, b, r); storeAcc(r); return;  // VMSUBAq
                case 0x26: splat(iv, b); arith(1, b, r); storeAcc(r); return; // VSUBAi
                case 0x27: splat(iv, b); arith(3, b, r); storeAcc(r); return; // VMSUBAi
                case 0x28: arith(0, t, r); storeAcc(r); return;               // VADDA
                case 0x29: arith(2, t, r); storeAcc(r); return;               // VMADDA
                case 0x2A: arith(6, t, r); storeAcc(r); return;               // VMULA
                case 0x2C: arith(1, t, r); storeAcc(r); return;               // VSUBA
                case 0x2D: arith(3, t, r); storeAcc(r); return;               // VMSUBA
                case 0x2E:                                                    // VOPMULA
                    r[0] = ps2_fmul(s[1], t[2]);
                    r[1] = ps2_fmul(s[2], t[0]);
                    r[2] = ps2_fmul(s[0], t[1]);
                    r[3] = acc[3];
                    storeAcc(r);
                    return;
                case 0x2F: return; // VNOP
                case 0x30: store(ft, s); return; // VMOVE
                case 0x31:                       // VMR32
                    r[0] = s[1]; r[1] = s[2]; r[2] = s[3]; r[3] = s[0];
                    store(ft, r);
                    return;
                case 0x38: // VDIV Q, fs.fsf, ft.ftf
                case 0x39: // VSQRT Q, ft.ftf
                case 0x3A: // VRSQRT Q, fs.fsf, ft.ftf
                {
                    const float num = s[(insn >> 21) & 3u];
                    const float den = t[(insn >> 23) & 3u];
                    if (op2 == 0x39u)
                        ctx->vu0_q = ps2_fsqrt(den);
                    else if (op2 == 0x38u)
                        ctx->vu0_q = ps2_fdiv(num, den);
                    else
                        ctx->vu0_q = ps2_frsqrt(num, den);
                    return;
                }
                case 0x3B: return; // VWAITQ
                case 0x3C:         // VMTIR it, fs.fsf
                {
                    uint32_t bits;
                    std::memcpy(&bits, &s[(insn >> 21) & 3u], sizeof(bits));
                    if ((ft & 15u) != 0u)
                        ctx->vi[ft & 15u] = (uint16_t)bits;
                    return;
                }
                case 0x3D: // VMFIR ft, is
                {
                    const int32_t value = (int16_t)ctx->vi[fs & 15u];
                    float fv;
                    std::memcpy(&fv, &value, sizeof(fv));
                    splat(fv, r);
                    store(ft, r);
                    return;
                }
                case 0x40: // VRNEXT ft, R
                case 0x41: // VRGET ft, R
                {
                    alignas(16) uint32_t rw[4];
                    _mm_store_si128(reinterpret_cast<__m128i *>(rw), _mm_castps_si128(ctx->vu0_r));
                    uint32_t rreg = rw[0];
                    if (op2 == 0x40u)
                    {
                        const uint32_t x = (rreg >> 4) & 1u;
                        const uint32_t y = (rreg >> 22) & 1u;
                        rreg = 0x3F800000u | (((rreg << 1) ^ x ^ y) & 0x007FFFFFu);
                        ctx->vu0_r = _mm_castsi128_ps(_mm_set1_epi32((int32_t)rreg));
                    }
                    float fv;
                    std::memcpy(&fv, &rreg, sizeof(fv));
                    splat(fv, r);
                    store(ft, r);
                    return;
                }
                case 0x42: // VRINIT R, fs.fsf
                case 0x43: // VRXOR R, fs.fsf
                {
                    uint32_t bits = 0u;
                    std::memcpy(&bits, &s[(insn >> 21) & 3u], sizeof(bits));
                    alignas(16) uint32_t rw[4];
                    _mm_store_si128(reinterpret_cast<__m128i *>(rw), _mm_castps_si128(ctx->vu0_r));
                    const uint32_t rreg = (op2 == 0x42u) ? (0x3F800000u | (bits & 0x007FFFFFu))
                                                         : (0x3F800000u | ((rw[0] ^ bits) & 0x007FFFFFu));
                    ctx->vu0_r = _mm_castsi128_ps(_mm_set1_epi32((int32_t)rreg));
                    return;
                }
                default:
                    break;
                }
            }
            if (!abortIfVerifying())
                reportUnimplemented(ctx, pc, insn, "VU0 macro");
        }

        void Interpreter::executeSimple(uint32_t pc, uint32_t insn)
        {
            const uint32_t rs = rsOf(insn), rt = rtOf(insn);
            const uint32_t addr = ADD32(GPR_U32(ctx, rs), (uint32_t)simm(insn));
            switch (insn >> 26)
            {
            case 0x00: executeSpecial(pc, insn); return;
            case 0x08: // ADDI
            case 0x09: SET_GPR_S32(ctx, rt, (int32_t)ADD32(GPR_U32(ctx, rs), (uint32_t)simm(insn))); return; // ADDIU
            case 0x0A: SET_GPR_U64(ctx, rt, GPR_S64(ctx, rs) < (int64_t)simm(insn) ? 1u : 0u); return;      // SLTI
            case 0x0B: SET_GPR_U64(ctx, rt, GPR_U64(ctx, rs) < (uint64_t)(int64_t)simm(insn) ? 1u : 0u); return; // SLTIU
            case 0x0C: SET_GPR_U64(ctx, rt, GPR_U64(ctx, rs) & uimm(insn)); return;
            case 0x0D: SET_GPR_U64(ctx, rt, GPR_U64(ctx, rs) | uimm(insn)); return;
            case 0x0E: SET_GPR_U64(ctx, rt, GPR_U64(ctx, rs) ^ uimm(insn)); return;
            case 0x0F: SET_GPR_S32(ctx, rt, (int32_t)(uimm(insn) << 16)); return; // LUI
            case 0x10: executeCop0(pc, insn); return;
            case 0x11: executeCop1(pc, insn); return;
            case 0x12: executeCop2(pc, insn); return;
            case 0x18: // DADDI
            case 0x19: SET_GPR_U64(ctx, rt, GPR_U64(ctx, rs) + (uint64_t)(int64_t)simm(insn)); return; // DADDIU
            case 0x1A: // LDL
            {
                const uint32_t offset = addr & 7u;
                const uint64_t memValue = mem->read64(addr & ~7u);
                const uint32_t shift = (7u - offset) << 3;
                const uint64_t keep = shift == 0 ? 0ull : ((1ull << shift) - 1ull);
                SET_GPR_U64(ctx, rt, (GPR_U64(ctx, rt) & keep) | (memValue << shift));
                return;
            }
            case 0x1B: // LDR
            {
                const uint32_t offset = addr & 7u;
                const uint64_t memValue = mem->read64(addr & ~7u);
                const uint32_t shift = offset << 3;
                const uint64_t keep = shift == 0 ? 0ull : ~(~0ull >> shift);
                SET_GPR_U64(ctx, rt, (GPR_U64(ctx, rt) & keep) | (memValue >> shift));
                return;
            }
            case 0x1C: executeMmi(pc, insn); return;
            case 0x1E: SET_GPR_VEC(ctx, rt, mem->read128(addr & ~0xFu)); return; // LQ
            case 0x1F: mem->write128(addr & ~0xFu, GPR_VEC(ctx, rt)); return;    // SQ
            case 0x20: SET_GPR_S32(ctx, rt, (int32_t)(int8_t)mem->read8(addr)); return;
            case 0x21: SET_GPR_S32(ctx, rt, (int32_t)(int16_t)mem->read16(addr)); return;
            case 0x22: // LWL
            {
                const uint32_t offset = addr & 3u;
                const uint32_t memValue = mem->read32(addr & ~3u);
                const uint32_t shift = (3u - offset) << 3;
                const uint32_t keep = shift == 0 ? 0u : ((1u << shift) - 1u);
                SET_GPR_S32(ctx, rt, (int32_t)((GPR_U32(ctx, rt) & keep) | (memValue << shift)));
                return;
            }
            case 0x23: SET_GPR_S32(ctx, rt, (int32_t)mem->read32(addr)); return;
            case 0x24: SET_GPR_U64(ctx, rt, (uint64_t)mem->read8(addr)); return;
            case 0x25: SET_GPR_U64(ctx, rt, (uint64_t)mem->read16(addr)); return;
            case 0x26: // LWR
            {
                const uint32_t offset = addr & 3u;
                const uint32_t memValue = mem->read32(addr & ~3u);
                const uint32_t shift = offset << 3;
                const uint32_t keep = shift == 0 ? 0u : ~(0xFFFFFFFFu >> shift);
                const uint32_t merged = (GPR_U32(ctx, rt) & keep) | (memValue >> shift);
                if (offset == 0u)
                    SET_GPR_S32(ctx, rt, (int32_t)merged);
                else
                    SET_GPR_U64(ctx, rt, (GPR_U64(ctx, rt) & 0xFFFFFFFF00000000ull) | merged);
                return;
            }
            case 0x27: SET_GPR_U64(ctx, rt, (uint64_t)mem->read32(addr)); return; // LWU
            case 0x28: mem->write8(addr, (uint8_t)GPR_U32(ctx, rt)); return;
            case 0x29: mem->write16(addr, (uint16_t)GPR_U32(ctx, rt)); return;
            case 0x2A: // SWL
            {
                const uint32_t aligned = addr & ~3u, offset = addr & 3u;
                const uint32_t memValue = mem->read32(aligned);
                const uint32_t shift = (3u - offset) << 3;
                const uint32_t keep = offset == 3u ? 0u : ~(0xFFFFFFFFu >> shift);
                mem->write32(aligned, (memValue & keep) | (GPR_U32(ctx, rt) >> shift));
                return;
            }
            case 0x2B: mem->write32(addr, GPR_U32(ctx, rt)); return;
            case 0x2C: // SDL
            {
                const uint32_t aligned = addr & ~7u, offset = addr & 7u;
                const uint64_t memValue = mem->read64(aligned);
                const uint32_t shift = (7u - offset) << 3;
                const uint64_t keep = offset == 7u ? 0ull : ~(~0ull >> shift);
                mem->write64(aligned, (memValue & keep) | (GPR_U64(ctx, rt) >> shift));
                return;
            }
            case 0x2D: // SDR
            {
                const uint32_t aligned = addr & ~7u, offset = addr & 7u;
                const uint64_t memValue = mem->read64(aligned);
                const uint32_t shift = offset << 3;
                const uint64_t keep = shift == 0 ? 0ull : ((1ull << shift) - 1ull);
                mem->write64(aligned, (memValue & keep) | (GPR_U64(ctx, rt) << shift));
                return;
            }
            case 0x2E: // SWR
            {
                const uint32_t aligned = addr & ~3u, offset = addr & 3u;
                const uint32_t memValue = mem->read32(aligned);
                const uint32_t shift = offset << 3;
                const uint32_t keep = shift == 0 ? 0u : ((1u << shift) - 1u);
                mem->write32(aligned, (memValue & keep) | (GPR_U32(ctx, rt) << shift));
                return;
            }
            case 0x2F: return; // CACHE
            case 0x31:         // LWC1
            {
                const uint32_t bits = mem->read32(addr);
                std::memcpy(&ctx->f[rt], &bits, sizeof(bits));
                return;
            }
            case 0x33: return; // PREF
            case 0x36:         // LQC2
                if (rt != 0u)
                    ctx->vu0_vf[rt] = _mm_castsi128_ps(mem->read128(addr));
                return;
            case 0x37: SET_GPR_U64(ctx, rt, mem->read64(addr)); return; // LD
            case 0x39:                                            // SWC1
            {
                uint32_t bits;
                std::memcpy(&bits, &ctx->f[rt], sizeof(bits));
                mem->write32(addr, bits);
                return;
            }
            case 0x3E: mem->write128(addr, _mm_castps_si128(ctx->vu0_vf[rt])); return; // SQC2
            case 0x3F: mem->write64(addr, GPR_U64(ctx, rt)); return;                    // SD
            default:
                break;
            }
            if (!abortIfVerifying()) reportUnimplemented(ctx, pc, insn, "opcode");
        }

        enum class Flow
        {
            None,      // not a control transfer
            Branch,    // conditional branch / jump: target in 'target', 'taken' set
        };

        struct Decoded
        {
            Flow flow = Flow::None;
            bool taken = false;
            bool likely = false;
            uint32_t target = 0u;
            int linkReg = -1;
        };

        inline bool isPotentialControlFlow(uint32_t insn) noexcept
        {
            const uint32_t op = insn >> 26;
            if (op == 0x00u)
            {
                const uint32_t fn = insn & 0x3Fu;
                return fn == 0x08u || fn == 0x09u; // JR / JALR
            }
            return op <= 0x07u || op == 0x11u || (op >= 0x14u && op <= 0x17u);
        }

        Decoded decodeControl(const R5900Context *ctx, uint32_t pc, uint32_t insn)
        {
            Decoded d;
            const uint32_t op = insn >> 26;
            const uint32_t rs = rsOf(insn), rt = rtOf(insn);
            const uint32_t branchTarget = pc + 4u + ((uint32_t)simm(insn) << 2);
            auto branch = [&](bool cond, bool likely, int link = -1)
            {
                d.flow = Flow::Branch;
                d.taken = cond;
                d.likely = likely;
                d.target = branchTarget;
                d.linkReg = link;
            };
            switch (op)
            {
            case 0x00:
                if ((insn & 0x3Fu) == 0x08u) // JR
                {
                    d.flow = Flow::Branch;
                    d.taken = true;
                    d.target = GPR_U32(ctx, rs);
                }
                else if ((insn & 0x3Fu) == 0x09u) // JALR
                {
                    d.flow = Flow::Branch;
                    d.taken = true;
                    d.target = GPR_U32(ctx, rs);
                    d.linkReg = (int)rdOf(insn);
                }
                break;
            case 0x01:
                switch (rt)
                {
                case 0x00: branch(GPR_S64(ctx, rs) < 0, false); break;
                case 0x01: branch(GPR_S64(ctx, rs) >= 0, false); break;
                case 0x02: branch(GPR_S64(ctx, rs) < 0, true); break;
                case 0x03: branch(GPR_S64(ctx, rs) >= 0, true); break;
                case 0x10: branch(GPR_S64(ctx, rs) < 0, false, 31); break;
                case 0x11: branch(GPR_S64(ctx, rs) >= 0, false, 31); break;
                case 0x12: branch(GPR_S64(ctx, rs) < 0, true, 31); break;
                case 0x13: branch(GPR_S64(ctx, rs) >= 0, true, 31); break;
                default: break;
                }
                break;
            case 0x02: // J
            case 0x03: // JAL
                d.flow = Flow::Branch;
                d.taken = true;
                d.target = ((pc + 4u) & 0xF0000000u) | ((insn & 0x03FFFFFFu) << 2);
                d.linkReg = op == 0x03 ? 31 : -1;
                break;
            case 0x04: branch(GPR_U64(ctx, rs) == GPR_U64(ctx, rt), false); break;
            case 0x05: branch(GPR_U64(ctx, rs) != GPR_U64(ctx, rt), false); break;
            case 0x06: branch(GPR_S64(ctx, rs) <= 0, false); break;
            case 0x07: branch(GPR_S64(ctx, rs) > 0, false); break;
            case 0x14: branch(GPR_U64(ctx, rs) == GPR_U64(ctx, rt), true); break;
            case 0x15: branch(GPR_U64(ctx, rs) != GPR_U64(ctx, rt), true); break;
            case 0x16: branch(GPR_S64(ctx, rs) <= 0, true); break;
            case 0x17: branch(GPR_S64(ctx, rs) > 0, true); break;
            case 0x11: // BC1x
                if (rs == 0x08u)
                {
                    const bool cond = (ctx->fcr31 & 0x00800000u) != 0u;
                    switch (rt & 3u)
                    {
                    case 0: branch(!cond, false); break;
                    case 1: branch(cond, false); break;
                    case 2: branch(!cond, true); break;
                    case 3: branch(cond, true); break;
                    }
                }
                break;
            default:
                break;
            }
            return d;
        }
    }

    bool canInterpret(uint32_t pc)
    {
        if (pc == 0u || (pc & 3u) != 0u)
            return false;
        const uint32_t phys = physical(pc);
        return phys >= 0x00001000u && phys < PS2_RAM_SIZE;
    }

    uint64_t interpretedInstructionCount()
    {
        return g_interpretedInstructions.load(std::memory_order_relaxed);
    }

    bool verifyCall(uint8_t *rdram, const R5900Context &entry, PS2Runtime *runtime, uint32_t returnPc,
                    R5900Context &outContext, std::vector<std::pair<uint32_t, uint8_t>> &outWrites)
    {
        outContext = entry;
        outWrites.clear();
        bool memoryAborted = false;
        OverlayMemory overlay(rdram, &memoryAborted);
        Interpreter interp{rdram, &outContext, runtime, &overlay};
        interp.verify = true;
        R5900Context *ctx = &outContext;
        constexpr uint32_t kVerifyBudget = 4u << 20;
        for (uint32_t step = 0; step < kVerifyBudget; ++step)
        {
            const uint32_t pc = ctx->pc;
            // A recursive callee can pass through returnPc at a deeper level; the call is
            // over only once its stack frame is gone.
            if (pc == returnPc && step != 0u &&
                static_cast<uint32_t>(_mm_cvtsi128_si32(ctx->r[29])) >= static_cast<uint32_t>(_mm_cvtsi128_si32(entry.r[29])))
            {
                outWrites.reserve(overlay.bytes.size());
                for (const auto &entryByte : overlay.bytes)
                    outWrites.emplace_back(entryByte.first, entryByte.second);
                return true;
            }
            if (!canInterpret(pc))
                return false;

            const uint32_t insn = fetch(rdram, pc);
            const Decoded control = decodeControl(ctx, pc, insn);
            if (control.flow == Flow::None)
            {
                ctx->pc = pc;
                interp.executeSimple(pc, insn);
                if (interp.aborted || memoryAborted)
                    return false;
                ctx->pc = pc + 4u;
                continue;
            }
            if (control.linkReg >= 0)
                SET_GPR_U32(ctx, control.linkReg, pc + 8u);
            if (control.likely && !control.taken)
            {
                ctx->pc = pc + 8u;
                continue;
            }
            const uint32_t slot = fetch(rdram, pc + 4u);
            ctx->pc = pc + 4u;
            interp.executeSimple(pc + 4u, slot);
            if (interp.aborted || memoryAborted)
                return false;
            ctx->pc = control.taken ? control.target : pc + 8u;
        }
        return false;
    }

    void interpretGuest(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ctx->vu0_vf[0] = _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f);
        ctx->vi[0] = 0;
        LiveMemory live(rdram, ctx, runtime);
        Interpreter interp{rdram, ctx, runtime, &live};
        const uint32_t entryPc = ctx->pc;
        const uint32_t entryRa = GPR_U32(ctx, 31);
        if (g_ps2DispatchHistoryEnabled)
        {
            ps2PushDispatchPc(entryPc);
        }
        static const bool s_perfLog = []()
        {
            const char *env = std::getenv("BASARA_PERF");
            return env != nullptr && env[0] != '\0' && env[0] != '0';
        }();
        const auto interpT0 = s_perfLog ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        const bool logThis = s_perfLog && (g_entryReports.fetch_add(1u, std::memory_order_relaxed) < 32u);
        if (logThis)
        {
            std::cerr << "[interp] entering interpreter at pc=0x" << std::hex << entryPc
                      << " ra=0x" << entryRa << std::dec << std::endl;
        }

        uint64_t executed = 0u;
        const char *exitReason = "budget";
        const uint32_t fnBase = g_ps2RecompiledFunctionTableBase;
        const uint32_t fnEnd = g_ps2RecompiledFunctionTableEnd;
        const uint32_t fnSlots = g_ps2RecompiledFunctionTableSlotCount;
        for (uint32_t step = 0; step < kStepBudget; ++step)
        {
            const uint32_t pc = ctx->pc;
            if (step != 0u && pc >= fnBase && pc < fnEnd && (pc & 3u) == 0u)
            {
                const uint32_t slot = (pc - fnBase) >> 2;
                if (slot < fnSlots && g_ps2RecompiledFunctionTable[slot] != nullptr)
                {
                    exitReason = "aot";
                    break;
                }
            }
            if (!canInterpret(pc))
            {
                exitReason = "non-interp";
                break;
            }

            const uint32_t insn = fetch(rdram, pc);
            if (!isPotentialControlFlow(insn))
            {
                ++executed;
                ctx->pc = pc;
                const uint32_t op = insn >> 26;
                switch (op)
                {
                case 0x00u: // SPECIAL (non-JR/JALR)
                {
                    const uint32_t fn = insn & 0x3Fu;
                    if (fn == 0x00u)
                    {
                        if (insn != 0u)
                            SET_GPR_S32(ctx, rdOf(insn), (int32_t)(GPR_U32(ctx, rtOf(insn)) << saOf(insn)));
                    }
                    else if (fn == 0x02u)
                    {
                        SET_GPR_S32(ctx, rdOf(insn), (int32_t)(GPR_U32(ctx, rtOf(insn)) >> saOf(insn)));
                    }
                    else if (fn == 0x21u)
                    {
                        SET_GPR_S32(ctx, rdOf(insn), (int32_t)ADD32(GPR_U32(ctx, rsOf(insn)), GPR_U32(ctx, rtOf(insn))));
                    }
                    else if (fn == 0x23u)
                    {
                        SET_GPR_S32(ctx, rdOf(insn), (int32_t)(GPR_U32(ctx, rsOf(insn)) - GPR_U32(ctx, rtOf(insn))));
                    }
                    else if (fn == 0x25u)
                    {
                        SET_GPR_U64(ctx, rdOf(insn), GPR_U64(ctx, rsOf(insn)) | GPR_U64(ctx, rtOf(insn)));
                    }
                    else
                    {
                        interp.executeSpecial(pc, insn);
                    }
                    break;
                }
                case 0x09u: // ADDIU
                    SET_GPR_S32(ctx, rtOf(insn), (int32_t)ADD32(GPR_U32(ctx, rsOf(insn)), (uint32_t)simm(insn)));
                    break;
                case 0x0Du: // ORI
                    SET_GPR_U64(ctx, rtOf(insn), GPR_U64(ctx, rsOf(insn)) | uimm(insn));
                    break;
                case 0x0Fu: // LUI
                    SET_GPR_S32(ctx, rtOf(insn), (int32_t)(uimm(insn) << 16));
                    break;
                case 0x23u: // LW
                {
                    const uint32_t addr = ADD32(GPR_U32(ctx, rsOf(insn)), (uint32_t)simm(insn));
                    if (addr >= 0x00000100u && addr < PS2_RAM_SIZE && (addr & 3u) == 0u)
                    {
                        uint32_t val = 0u;
                        std::memcpy(&val, rdram + addr, sizeof(val));
                        SET_GPR_S32(ctx, rtOf(insn), (int32_t)val);
                    }
                    else
                    {
                        interp.executeSimple(pc, insn);
                    }
                    break;
                }
                case 0x2Bu: // SW
                {
                    const uint32_t addr = ADD32(GPR_U32(ctx, rsOf(insn)), (uint32_t)simm(insn));
                    if (addr >= 0x00000100u && addr < PS2_RAM_SIZE && (addr & 3u) == 0u)
                    {
                        const uint32_t val = GPR_U32(ctx, rtOf(insn));
                        std::memcpy(rdram + addr, &val, sizeof(val));
                    }
                    else
                    {
                        interp.executeSimple(pc, insn);
                    }
                    break;
                }
                case 0x31u: // LWC1
                {
                    const uint32_t addr = ADD32(GPR_U32(ctx, rsOf(insn)), (uint32_t)simm(insn));
                    if (addr >= 0x00000100u && addr < PS2_RAM_SIZE && (addr & 3u) == 0u)
                    {
                        std::memcpy(&ctx->f[rtOf(insn)], rdram + addr, sizeof(uint32_t));
                    }
                    else
                    {
                        interp.executeSimple(pc, insn);
                    }
                    break;
                }
                case 0x39u: // SWC1
                {
                    const uint32_t addr = ADD32(GPR_U32(ctx, rsOf(insn)), (uint32_t)simm(insn));
                    if (addr >= 0x00000100u && addr < PS2_RAM_SIZE && (addr & 3u) == 0u)
                    {
                        std::memcpy(rdram + addr, &ctx->f[rtOf(insn)], sizeof(uint32_t));
                    }
                    else
                    {
                        interp.executeSimple(pc, insn);
                    }
                    break;
                }
                default:
                    interp.executeSimple(pc, insn);
                    break;
                }
                ctx->pc = pc + 4u;
                continue;
            }

            const Decoded control = decodeControl(ctx, pc, insn);
            ++executed;

            if (control.flow == Flow::None)
            {
                ctx->pc = pc;
                interp.executeSimple(pc, insn);
                ctx->pc = pc + 4u;
                continue;
            }

            if (control.linkReg >= 0)
                SET_GPR_U32(ctx, control.linkReg, pc + 8u);

            if (control.likely && !control.taken)
            {
                ctx->pc = pc + 8u; // likely branch not taken: delay slot annulled
                continue;
            }

            // Delay slot.
            const uint32_t slot = fetch(rdram, pc + 4u);
            ctx->pc = pc + 4u;
            ctx->in_delay_slot = true;
            ctx->branch_pc = pc;
            interp.executeSimple(pc + 4u, slot);
            ctx->in_delay_slot = false;
            ++executed;

            if (!control.taken)
            {
                ctx->pc = pc + 8u;
                continue;
            }

            ctx->pc = control.target;
            if (control.target <= pc && runtime->eeCheckpointDue())
            {
                exitReason = "checkpoint";
                break;
            }
        }
        g_interpretedInstructions.fetch_add(executed, std::memory_order_relaxed);
        if (s_perfLog)
        {
            // M9-1: SNR2 overlay / SMC telemetry under BASARA_PERF=1 (zero overhead when off).
            const uint64_t dtNs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                            std::chrono::steady_clock::now() - interpT0)
                                                            .count());
            struct InterpTelemetry
            {
                std::mutex mutex;
                uint64_t calls = 0;
                uint64_t insns = 0;
                uint64_t ns = 0;
                uint64_t snrLoInsns = 0;   // 0x01060000 - 0x01200000 (player/stage SNR2)
                uint64_t snrHiInsns = 0;   // 0x01D00000 - 0x01E00000 (mission/task SNR2)
                uint64_t elfSmcInsns = 0;  // < 0x00600000 (SMC ELF)
                uint64_t otherInsns = 0;
                uint64_t maxCallSteps = 0;
                uint32_t maxCallPc = 0;
                std::unordered_map<uint32_t, std::pair<uint64_t, uint64_t>> byEntry; // entryPc -> (insns, calls)
                std::chrono::steady_clock::time_point lastReport = std::chrono::steady_clock::now();
            };
            static InterpTelemetry s_tel;
            std::lock_guard<std::mutex> lock(s_tel.mutex);
            ++s_tel.calls;
            s_tel.insns += executed;
            s_tel.ns += dtNs;
            if (entryPc >= 0x01060000u && entryPc < 0x01200000u)
                s_tel.snrLoInsns += executed;
            else if (entryPc >= 0x01D00000u && entryPc < 0x01E00000u)
                s_tel.snrHiInsns += executed;
            else if (entryPc < 0x00600000u)
                s_tel.elfSmcInsns += executed;
            else
                s_tel.otherInsns += executed;
            if (executed > s_tel.maxCallSteps)
            {
                s_tel.maxCallSteps = executed;
                s_tel.maxCallPc = entryPc;
            }
            auto &entryStat = s_tel.byEntry[entryPc];
            entryStat.first += executed;
            entryStat.second += 1u;

            const auto now = std::chrono::steady_clock::now();
            if (now - s_tel.lastReport >= std::chrono::seconds(5))
            {
                std::vector<std::pair<uint32_t, std::pair<uint64_t, uint64_t>>> top(
                    s_tel.byEntry.begin(), s_tel.byEntry.end());
                std::sort(top.begin(), top.end(),
                          [](const auto &a, const auto &b)
                          { return a.second.first > b.second.first; });
                std::fprintf(stderr,
                             "[perf:interp] calls=%llu insns=%llu time_ms=%.2f snrLo=%llu snrHi=%llu elfSmc=%llu other=%llu maxSteps=%llu@0x%x top=",
                             static_cast<unsigned long long>(s_tel.calls),
                             static_cast<unsigned long long>(s_tel.insns),
                             static_cast<double>(s_tel.ns) / 1e6,
                             static_cast<unsigned long long>(s_tel.snrLoInsns),
                             static_cast<unsigned long long>(s_tel.snrHiInsns),
                             static_cast<unsigned long long>(s_tel.elfSmcInsns),
                             static_cast<unsigned long long>(s_tel.otherInsns),
                             static_cast<unsigned long long>(s_tel.maxCallSteps),
                             s_tel.maxCallPc);
                const size_t limit = std::min<size_t>(top.size(), 5u);
                for (size_t i = 0; i < limit; ++i)
                {
                    std::fprintf(stderr, "%s0x%x:%llu(%llu)",
                                 i ? "," : "",
                                 top[i].first,
                                 static_cast<unsigned long long>(top[i].second.first),
                                 static_cast<unsigned long long>(top[i].second.second));
                }
                std::fprintf(stderr, "\n");
                s_tel.calls = s_tel.insns = s_tel.ns = 0u;
                s_tel.snrLoInsns = s_tel.snrHiInsns = s_tel.elfSmcInsns = s_tel.otherInsns = 0u;
                s_tel.maxCallSteps = 0u;
                s_tel.maxCallPc = 0u;
                s_tel.byEntry.clear();
                s_tel.lastReport = now;
            }
        }
        if (logThis || !canInterpret(ctx->pc) && !runtime->hasFunction(ctx->pc))
        {
            std::cerr << "[interp] exit entry=0x" << std::hex << entryPc
                      << " endPc=0x" << ctx->pc
                      << " ra=0x" << GPR_U32(ctx, 31)
                      << " sp=0x" << GPR_U32(ctx, 29)
                      << " v0=0x" << GPR_U32(ctx, 2)
                      << " steps=" << std::dec << executed
                      << " reason=" << exitReason << std::endl;
        }
    }
}
