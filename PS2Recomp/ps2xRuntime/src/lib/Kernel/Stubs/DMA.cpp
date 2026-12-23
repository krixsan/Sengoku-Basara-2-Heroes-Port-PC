#include "Common.h"
#include "DMA.h"

namespace ps2_stubs
{
    namespace
    {
        struct SceDmaEnv
        {
            uint8_t sts = 0;
            uint8_t std = 0;
            uint8_t mfd = 0;
            uint8_t rele = 0;
            uint32_t pcr = 0;
            uint32_t sqwc = 0;
            uint32_t rbor = 0;
            uint32_t rbsr = 0;
        };

        static_assert(sizeof(SceDmaEnv) == 0x14, "sceDmaEnv must match the guest ABI");

        constexpr uint32_t DMA_REG_CTRL = 0x1000E000u;
        constexpr uint32_t DMA_REG_PCR = 0x1000E020u;
        constexpr uint32_t DMA_REG_SQWC = 0x1000E030u;
        constexpr uint32_t DMA_REG_RBSR = 0x1000E040u;
        constexpr uint32_t DMA_REG_RBOR = 0x1000E050u;
        constexpr uint32_t DMA_REG_STADR = 0x1000E060u;

        constexpr std::array<uint8_t, 10> kStsTable = {0u, 0u, 0u, 3u, 0u, 1u, 0u, 0u, 2u, 0u};
        constexpr std::array<uint8_t, 10> kStdTable = {0u, 1u, 2u, 0u, 0u, 0u, 3u, 0u, 0u, 0u};
        constexpr std::array<uint8_t, 10> kMfdTable = {0u, 2u, 3u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};

        std::mutex g_dmaEnvMutex;
        SceDmaEnv g_dmaCurrentEnv;
    }

    void DmaAddr(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnU32(ctx, getRegU32(ctx, 4));
    }

    void sceDmaCallback(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceDmaCallback", rdram, ctx, runtime);
    }

    void sceDmaDebug(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceDmaDebug", rdram, ctx, runtime);
    }

    void sceDmaGetChan(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t chanArg = getRegU32(ctx, 4);
        const uint32_t channelBase = resolveDmaChannelBase(rdram, chanArg);
        setReturnU32(ctx, channelBase);
    }

    void sceDmaGetEnv(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t envAddr = getRegU32(ctx, 4);
        if (uint8_t *dst = getMemPtr(rdram, envAddr))
        {
            std::lock_guard<std::mutex> lock(g_dmaEnvMutex);
            std::memcpy(dst, &g_dmaCurrentEnv, sizeof(g_dmaCurrentEnv));
        }
        setReturnU32(ctx, envAddr);
    }

    void sceDmaLastSyncTime(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceDmaLastSyncTime", rdram, ctx, runtime);
    }

    void sceDmaPause(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceDmaPause", rdram, ctx, runtime);
    }

    void sceDmaPutEnv(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t envAddr = getRegU32(ctx, 4);
        const uint8_t *src = getConstMemPtr(rdram, envAddr);
        if (!src || !runtime)
        {
            setReturnS32(ctx, -1);
            return;
        }

        SceDmaEnv env{};
        std::memcpy(&env, src, sizeof(env));

        if (env.sts >= kStsTable.size())
        {
            setReturnS32(ctx, -1);
            return;
        }
        if (env.std >= kStdTable.size())
        {
            setReturnS32(ctx, -2);
            return;
        }
        if (env.mfd >= kMfdTable.size())
        {
            setReturnS32(ctx, -3);
            return;
        }
        if (env.rele >= 7u)
        {
            setReturnS32(ctx, -4);
            return;
        }

        PS2Memory &mem = runtime->memory();
        uint32_t ctrl = mem.readIORegister(DMA_REG_CTRL);
        ctrl = (ctrl & 0xFFFFFFCFu) | (static_cast<uint32_t>(kStsTable[env.sts]) << 4);
        ctrl = (ctrl & 0xFFFFFF3Fu) | (static_cast<uint32_t>(kStdTable[env.std]) << 6);
        ctrl = (ctrl & 0xFFFFFFF3u) | (static_cast<uint32_t>(kMfdTable[env.mfd]) << 2);
        if (env.rele == 0u)
        {
            ctrl &= 0xFFFFFFFDu;
        }
        else
        {
            ctrl = ((ctrl | 0x2u) & 0xFFFFFCFFu) | ((static_cast<uint32_t>(env.rele - 1u) & 0x7u) << 8);
        }

        mem.writeIORegister(DMA_REG_CTRL, ctrl);
        mem.writeIORegister(DMA_REG_PCR, env.pcr);
        mem.writeIORegister(DMA_REG_SQWC, env.sqwc);
        mem.writeIORegister(DMA_REG_RBOR, env.rbor);
        mem.writeIORegister(DMA_REG_RBSR, env.rbsr);

        {
            std::lock_guard<std::mutex> lock(g_dmaEnvMutex);
            g_dmaCurrentEnv = env;
        }

        setReturnS32(ctx, 0);
    }

    void sceDmaPutStallAddr(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t newAddr = getRegU32(ctx, 4);
        uint32_t oldAddr = 0;
        if (runtime)
        {
            PS2Memory &mem = runtime->memory();
            oldAddr = mem.readIORegister(DMA_REG_STADR);
            if (newAddr != 0xFFFFFFFFu)
            {
                mem.writeIORegister(DMA_REG_STADR, newAddr);
            }
        }
        setReturnU32(ctx, oldAddr);
    }

    namespace
    {
        void completeStubDmaChannel(PS2Memory &mem, uint32_t channelBase)
        {
            mem.writeIORegister(channelBase + 0x00u, 0u);
            mem.writeIORegister(channelBase + 0x20u, 0u);

            uint32_t cause = 0xFFFFFFFFu;
            switch (channelBase)
            {
            case 0x10008000u: cause = 0u; break;
            case 0x10009000u: cause = 1u; break;
            case 0x1000A000u: cause = 2u; break;
            case 0x1000B000u: cause = 3u; break;
            case 0x1000C000u: cause = 4u; break;
            case 0x1000C400u: cause = 5u; break;
            case 0x1000C800u: cause = 6u; break;
            case 0x1000D000u: cause = 8u; break;
            case 0x1000D400u: cause = 9u; break;
            default: return;
            }

            mem.raiseDmacCause(cause);
        }

        int32_t submitDmaRecv(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (!runtime)
            {
                return -1;
            }

            const uint32_t chanArg = getRegU32(ctx, 4);
            const uint32_t payloadArg = getRegU32(ctx, 5);
            const uint32_t countArg = getRegU32(ctx, 6);
            const uint32_t flags = getRegU32(ctx, 7);
            const uint32_t channelBase = resolveDmaChannelBase(rdram, chanArg);
            if (channelBase == 0)
            {
                return -1;
            }

            PS2Memory &mem = runtime->memory();
            const uint32_t payloadPhys = toDmaPhys(payloadArg);
            const uint32_t qwc = normalizeQwcFromArg(countArg);

            // The IOP-side DMA peer is not emulated. Complete the channel
            // immediately so the guest's sceDmaSync() loop can progress.
            completeStubDmaChannel(mem, channelBase);

            {
                std::lock_guard<std::mutex> lock(g_dmaStubMutex);
                g_dmaPendingPolls.erase(channelBase);
            }

            if (g_dmaStubLogCount < kMaxDmaStubLogs)
            {
                uint64_t tagLo = 0u;
                if (const uint8_t *tagPtr = getConstMemPtr(rdram, payloadPhys))
                {
                    std::memcpy(&tagLo, tagPtr, sizeof(tagLo));
                }
                RUNTIME_LOG("[sceDmaRecvN] ch=0x" << std::hex << channelBase
                                                   << " addr=0x" << payloadPhys
                                                   << " qwc=0x" << qwc
                                                   << " flags=0x" << flags
                                                   << " tagQwc=0x" << static_cast<uint32_t>(tagLo & 0xFFFFu)
                                                   << " tagId=0x" << static_cast<uint32_t>((tagLo >> 28u) & 0x7u)
                                                   << " tagAddr=0x" << static_cast<uint32_t>((tagLo >> 32u) & 0x7FFFFFFFu)
                                                   << std::dec << std::endl);
                ++g_dmaStubLogCount;
            }

            return 0;
        }
    }

    void sceDmaRecv(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, submitDmaRecv(rdram, ctx, runtime));
    }

    void sceDmaRecvI(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, submitDmaRecv(rdram, ctx, runtime));
    }

    void sceDmaRecvN(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, submitDmaRecv(rdram, ctx, runtime));
    }

    void sceDmaReset(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (runtime)
        {
            PS2Memory &mem = runtime->memory();

            // libdma reset leaves the controller runnable; DMAE must be re-enabled or chain submissions will be accepted but never execute.
            mem.writeIORegister(DMA_REG_CTRL, 0u);
            mem.writeIORegister(DMA_REG_PCR, 0u);
            mem.writeIORegister(DMA_REG_SQWC, 0u);
            mem.writeIORegister(DMA_REG_RBOR, 0u);
            mem.writeIORegister(DMA_REG_RBSR, 0u);
            mem.writeIORegister(DMA_REG_STADR, 0u);
            mem.writeIORegister(DMA_REG_CTRL, 1u);
        }

        {
            std::lock_guard<std::mutex> lock(g_dmaEnvMutex);
            g_dmaCurrentEnv = {};
        }

        setReturnS32(ctx, 0);
    }

    void sceDmaRestart(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceDmaRestart", rdram, ctx, runtime);
    }

    void sceDmaSend(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, submitDmaSend(rdram, ctx, runtime, false));
    }

    void sceDmaSendI(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, submitDmaSend(rdram, ctx, runtime, false));
    }

    void sceDmaSendM(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, submitDmaSend(rdram, ctx, runtime, false));
    }

    void sceDmaSendN(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, submitDmaSend(rdram, ctx, runtime, true));
    }

    void sceDmaSync(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, submitDmaSync(rdram, ctx, runtime));
    }

    void sceDmaSyncN(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, submitDmaSync(rdram, ctx, runtime));
    }

    void sceDmaWatch(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceDmaWatch", rdram, ctx, runtime);
    }
}
