#pragma once

// Inline fast path of PS2Runtime::dispatchGuestBranch (DON patch 0081). Included at the end of ee_scheduler.h
// where both PS2Runtime and EeScheduler are complete.
#include "ps2_runtime.h"
#include "runtime/ee_scheduler.h"

inline bool PS2Runtime::dispatchGuestBranch(uint8_t *rdram,
                                            R5900Context *ctx,
                                            uint32_t targetPc,
                                            uint32_t sourcePc,
                                            uint32_t fallthroughPc,
                                            GuestBranchKind kind,
                                            const char *debugName)
{
    ctx->pc = targetPc;
    ps2UpdateCop0Count(ctx);

    if (eeCheckpointDue(EeScheduler::kGuestDispatchCycles))
    {
        return false;
    }

    if ((kind == GuestBranchKind::DirectCall || kind == GuestBranchKind::IndirectCall) &&
        (targetPc & 3u) == 0u &&
        targetPc >= g_ps2RecompiledFunctionTableBase &&
        targetPc < g_ps2RecompiledFunctionTableEnd)
    {
        const uint32_t slot = (targetPc - g_ps2RecompiledFunctionTableBase) >> 2;
        if (slot < g_ps2RecompiledFunctionTableSlotCount)
        {
            const RecompiledFunction targetFn = g_ps2RecompiledFunctionTable[slot];
            if (targetFn != nullptr)
            {
                if (g_ps2DispatchHistoryEnabled)
                {
                    ps2PushDispatchPc(targetPc);
                }

                targetFn(rdram, ctx, this);

                if (isStopRequested() || ctx->pc == 0u)
                {
                    return false;
                }

                // Patch 0054: unwinding due to checkpoint leaves ctx->pc as resume address.
                if (m_eeScheduler && m_eeScheduler->unwinding())
                {
                    return false;
                }

                if (ctx->pc == targetPc)
                {
                    ctx->pc = fallthroughPc;
                }

                return ctx->pc == fallthroughPc;
            }
        }
    }

    return dispatchGuestBranchTail(rdram, ctx, targetPc, sourcePc, fallthroughPc, kind, debugName);
}
