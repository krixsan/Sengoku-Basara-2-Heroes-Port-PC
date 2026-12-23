#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

class PS2Runtime;

namespace ps2x::bug_catcher
{
    enum class TriggerKind : uint32_t
    {
        Manual = 0,
        Crash,
        StackGuard,
        MissingTarget,
        Cop0Exception,
        HangWatchdog,
        FrameStutter,
        AudioUnderrun,
        GsSkippedPrim,
        GsSkippedPsm,
        GsUnsupportedBlend,
        GsRingStall,
        GsOversizedBatch,
        GsShaderError,
        Count
    };

    inline const char *triggerKindTag(TriggerKind k)
    {
        switch (k)
        {
        case TriggerKind::Manual:
            return "manual";
        case TriggerKind::Crash:
            return "crash";
        case TriggerKind::StackGuard:
            return "stack_guard";
        case TriggerKind::MissingTarget:
            return "missing_target";
        case TriggerKind::Cop0Exception:
            return "cop0_exc";
        case TriggerKind::HangWatchdog:
            return "hang_watchdog";
        case TriggerKind::FrameStutter:
            return "stutter";
        case TriggerKind::AudioUnderrun:
            return "audio_underrun";
        case TriggerKind::GsSkippedPrim:
            return "gs_skipped_prim";
        case TriggerKind::GsSkippedPsm:
            return "gs_skipped_psm";
        case TriggerKind::GsUnsupportedBlend:
            return "gs_unsupported_blend";
        case TriggerKind::GsRingStall:
            return "gs_ring_stall";
        case TriggerKind::GsOversizedBatch:
            return "gs_oversized_batch";
        case TriggerKind::GsShaderError:
            return "gs_shader_error";
        default:
            return "unknown";
        }
    }

    struct GsHwTelemetrySnapshot
    {
        uint64_t draws = 0;
        uint64_t batches = 0;
        uint64_t shuffles = 0;
        uint64_t skippedPsm = 0;
        uint64_t skippedPrim = 0;
        uint64_t unsupportedBlend = 0;
        uint64_t softBlendBatches = 0;
        uint64_t ringWraps = 0;
        uint64_t ringStalls = 0;
        uint64_t oversizedBatches = 0;
        uint64_t barriers = 0;
        uint64_t zbpChanges = 0;
        uint64_t zbpFallback = 0;
        uint64_t depthTextures = 0;
        uint64_t textureBytes = 0;
        uint64_t textureEvictions = 0;
        uint64_t shaderErrors = 0;
        std::string lastSkipReason;
        std::string lastShaderError;
    };

    struct RuntimePerfTelemetrySnapshot
    {
        double fps = 0.0;
        double guestFps = 0.0;
        double lastFrameMs = 0.0;
        double worstFrameMs = 0.0;
        uint32_t consecutiveSlowFrames = 0;
        uint64_t audioUnderrunTotal = 0;
    };

    struct MipsStackFrame
    {
        uint32_t entry = 0;
        uint32_t pc = 0;
        uint32_t sp = 0;
        uint32_t ra = 0;
        int32_t stackSize = 0;
        bool guessedFromTable = false;
    };

    using EntryGuesserFn = uint32_t (*)(uint32_t pc);

    inline std::atomic<EntryGuesserFn> g_entryGuesserFn{nullptr};

    inline void registerEntryGuesser(EntryGuesserFn fn)
    {
        g_entryGuesserFn.store(fn, std::memory_order_release);
    }

    inline uint32_t guessMipsFunctionEntry(uint32_t pc)
    {
        if (EntryGuesserFn fn = g_entryGuesserFn.load(std::memory_order_acquire))
        {
            return fn(pc);
        }
        return 0xFFFFFFFFu;
    }

    // Adapted from PCSX2 MipsStackWalk::Walk (DebugTools/MipsStackWalk.cpp) for PS2 R5900 RDRAM layout.
    inline std::vector<MipsStackFrame> walkMipsStack(const uint8_t *rdram,
                                                     uint32_t pc,
                                                     uint32_t ra,
                                                     uint32_t sp,
                                                     uint32_t threadEntry = 0u)
    {
        std::vector<MipsStackFrame> frames;
        if (!rdram)
            return frames;

        constexpr uint32_t kRdramSize = 0x02000000u;
        constexpr uint32_t kMinValidCodeAddr = 0x00010000u;
        constexpr uint32_t kInvalidTarget = 0xFFFFFFFFu;
        constexpr uint32_t kMaxFuncScanBytes = 32768u * 4u; // PCSX2 MipsStackWalk::MAX_FUNC_SIZE (128 KiB)
        constexpr size_t kMaxDepth = 64u;

        auto toPhys = [](uint32_t addr, uint32_t &outPhys) -> bool
        {
            if ((addr & 0xF0000000u) == 0x70000000u)
                return false;
            const uint32_t masked = addr & 0x1FFFFFFFu;
            if (masked + 4u > kRdramSize)
                return false;
            outPhys = masked;
            return true;
        };
        auto isValidCodeAddr = [&](uint32_t addr) -> bool
        {
            uint32_t phys = 0u;
            return (addr & 3u) == 0u && toPhys(addr, phys) && phys >= kMinValidCodeAddr;
        };
        auto isValidStackAddr = [&](uint32_t addr) -> bool
        {
            uint32_t phys = 0u;
            return (addr & 3u) == 0u && toPhys(addr, phys) && phys >= kMinValidCodeAddr;
        };
        auto readU32 = [&](uint32_t addr, uint32_t &outVal) -> bool
        {
            uint32_t phys = 0u;
            if ((addr & 3u) != 0u || !toPhys(addr, phys))
                return false;
            std::memcpy(&outVal, rdram + phys, sizeof(outVal));
            return true;
        };
        auto scanForAlloca = [&](uint32_t probePc) -> bool
        {
            const uint32_t stop = (probePc > 32u * 4u) ? (probePc - 32u * 4u) : kMinValidCodeAddr;
            for (uint32_t p = probePc; isValidCodeAddr(p) && p >= stop; p -= 4u)
            {
                uint32_t op = 0u;
                if (!readU32(p, op))
                    break;
                const uint32_t opcode = (op >> 26) & 0x3Fu;
                const uint32_t rs = (op >> 21) & 0x1Fu;
                const uint32_t rt = (op >> 16) & 0x1Fu;
                const uint32_t rd = (op >> 11) & 0x1Fu;
                const uint32_t funct = op & 0x3Fu;
                // SPECIAL ADDU / DADDU / OR rd=fp, (rs==sp && rt==0 || rs==0 && rt==sp)
                const bool isMovSp = (opcode == 0u && (funct == 0x21u || funct == 0x2Du || funct == 0x25u) &&
                                      rd == 30u && ((rs == 29u && rt == 0u) || (rs == 0u && rt == 29u)));
                // ADDIU/DADDIU fp, sp, 0
                const bool isAddiMovSp = ((opcode == 0x09u || opcode == 0x19u) &&
                                          rt == 30u && rs == 29u && (op & 0xFFFFu) == 0u);
                if (isMovSp || isAddiMovSp)
                    return true;
                if (p < 4u)
                    break;
            }
            return false;
        };

        auto scanForEntry = [&](MipsStackFrame &frame, uint32_t entryHint, uint32_t &curRa) -> bool
        {
            int32_t raOffset = -1;
            const uint32_t start = (frame.pc >= 4u) ? (frame.pc - 4u) : frame.pc;
            uint32_t stop = entryHint;
            if (entryHint == kInvalidTarget || entryHint > start || (start - entryHint) > (1024u * 1024u))
            {
                stop = (start > kMaxFuncScanBytes) ? (start - kMaxFuncScanBytes) : kMinValidCodeAddr;
            }
            if (stop < kMinValidCodeAddr)
                stop = kMinValidCodeAddr;

            for (uint32_t scanPc = start; isValidCodeAddr(scanPc) && scanPc >= stop; scanPc -= 4u)
            {
                uint32_t rawOp = 0u;
                if (!readU32(scanPc, rawOp))
                    break;

                const uint32_t opcode = (rawOp >> 26) & 0x3Fu;
                const uint32_t rs = (rawOp >> 21) & 0x1Fu;
                const uint32_t rt = (rawOp >> 16) & 0x1Fu;
                const uint32_t funct = rawOp & 0x3Fu;
                const int16_t imm16 = static_cast<int16_t>(rawOp & 0xFFFFu);

                // SW (0x2B), SD (0x3F), SQ (0x1F) saving $ra to off($sp)
                if ((opcode == 0x2Bu || opcode == 0x3Fu || opcode == 0x1Fu) && rs == 29u && rt == 31u)
                {
                    if (raOffset < 0)
                        raOffset = static_cast<int32_t>(imm16);
                }

                // JR $ra (previous function return -> leaf with no stack setup)
                if (opcode == 0u && funct == 0x08u && rs == 31u && rt == 0u)
                {
                    frame.entry = scanPc + 8u;
                    frame.stackSize = 0;
                    return true;
                }

                // ADDI (0x08), ADDIU (0x09), DADDI (0x18), DADDIU (0x19) adjusting $sp
                if ((opcode == 0x09u || opcode == 0x19u || opcode == 0x08u || opcode == 0x18u) &&
                    rs == 29u && rt == 29u)
                {
                    if (imm16 >= 0 || scanForAlloca(scanPc))
                    {
                        if (scanPc < 4u)
                            break;
                        continue;
                    }
                    frame.entry = scanPc;
                    frame.stackSize = -static_cast<int32_t>(imm16);
                    if (raOffset >= 0 && isValidStackAddr(frame.sp + static_cast<uint32_t>(raOffset)))
                    {
                        uint32_t savedRa = 0u;
                        if (readU32(frame.sp + static_cast<uint32_t>(raOffset), savedRa) && savedRa != 0u)
                        {
                            curRa = savedRa;
                        }
                    }
                    return true;
                }

                if (scanPc < 4u)
                    break;
            }
            return false;
        };

        uint32_t curPc = pc;
        uint32_t curRa = (ra != 0u) ? ra : kInvalidTarget;
        uint32_t curSp = sp;
        uint32_t prevEntry = kInvalidTarget;

        for (size_t depth = 0u; depth < kMaxDepth; ++depth)
        {
            if (!isValidCodeAddr(curPc))
                break;
            if (threadEntry != 0u && curPc == threadEntry && depth > 0u)
                break;

            MipsStackFrame frame{};
            frame.pc = curPc;
            frame.sp = curSp;
            frame.entry = kInvalidTarget;
            frame.stackSize = 0;

            const uint32_t possibleEntry = guessMipsFunctionEntry(curPc);
            bool foundEntry = scanForEntry(frame, possibleEntry, curRa);
            if (!foundEntry && curRa != kInvalidTarget && possibleEntry != kInvalidTarget)
            {
                // Leaf function or call before prologue stack setup (matches PCSX2 DetermineFrameInfo fallback).
                frame.entry = possibleEntry;
                frame.stackSize = 0;
                frame.guessedFromTable = true;
                foundEntry = true;
            }
            else if (!foundEntry)
            {
                const uint32_t upwardStop =
                    (threadEntry != 0u && curPc > threadEntry && (curPc - threadEntry) <= kMaxFuncScanBytes)
                        ? threadEntry
                        : ((curPc > kMaxFuncScanBytes) ? (curPc - kMaxFuncScanBytes) : kMinValidCodeAddr);
                foundEntry = scanForEntry(frame, upwardStop, curRa);
            }

            if (possibleEntry != kInvalidTarget &&
                (frame.entry == kInvalidTarget || frame.entry == possibleEntry))
            {
                frame.guessedFromTable = true;
            }
            if (frame.entry == kInvalidTarget)
            {
                frame.entry = (possibleEntry != kInvalidTarget) ? possibleEntry : curPc;
            }
            frame.ra = (curRa != kInvalidTarget) ? curRa : 0u;
            frames.push_back(frame);

            if (!foundEntry || (threadEntry != 0u && (frame.entry == threadEntry || possibleEntry == threadEntry)) ||
                frame.entry == prevEntry)
            {
                break;
            }
            if (curRa == kInvalidTarget || !isValidCodeAddr(curRa) || curRa == 0u)
            {
                break;
            }

            prevEntry = frame.entry;
            curPc = curRa;
            const uint64_t nextSp = static_cast<uint64_t>(curSp) + static_cast<uint64_t>(std::max<int32_t>(0, frame.stackSize));
            if (nextSp >= kRdramSize)
                break;
            curSp = static_cast<uint32_t>(nextSp);
            curRa = kInvalidTarget;
        }

        return frames;
    }

    struct BugCatcherStatus
    {
        bool autoEnabled = false;
        uint32_t manualCount = 0;
        uint32_t autoCount = 0;
        uint32_t autoLimit = 5;
        std::string lastBundlePath;
        std::string lastReason;
        std::string lastError;
    };

    inline std::atomic<bool> g_manualCaptureRequested{false};
    inline std::atomic<uint64_t> g_audioUnderrunFramesTotal{0};

    // Implemented in gs_frontend.cpp (no GPU Sync/readback per frame; pure RAM ring)
    void blackBoxSetEnabled(bool enabled);
    bool flushBlackBoxToGsFile(const std::filesystem::path &outPath,
                               uint32_t &outFramesWritten,
                               uint64_t &outPacketsWritten,
                               std::string &outError,
                               bool bestEffortNoLock = false);
    void appendBlackBoxRecentEvents(std::vector<std::string> &outLines, size_t maxEntries = 512u);

    // Implemented in ps2_runtime.cpp (core telemetry & bundle serializer)
    void registerActiveRuntime(PS2Runtime *rt);
    void requestManualCapture();
    bool consumeManualCaptureRequest();

    void updateGsHwTelemetry(const GsHwTelemetrySnapshot &snap);
    GsHwTelemetrySnapshot getGsHwTelemetry();
    void reportGsAnomaly(TriggerKind kind, uint64_t dedupKey, const std::string &detail);

    void updatePerfStats(double fps, double guestFps, double lastFrameMs, double worstFrameMs, uint32_t consecutiveSlowFrames);
    RuntimePerfTelemetrySnapshot getPerfStats();
    void reportAudioUnderrunBurst(uint64_t deltaFrames, uint64_t totalFrames);

    void reportAutoAnomaly(TriggerKind kind, uint64_t dedupKey, const std::string &detail);
    std::filesystem::path prepareManualBundleDir();
    bool finalizeManualBundle(PS2Runtime &rt,
                              const std::filesystem::path &bundleDir,
                              bool screenshotSaved,
                              std::string &outError);
    bool consumePendingAutoScreenshotPath(std::filesystem::path &outPngPath, std::string &outToastText);
    void flushEmergencyCrashBundle(const char *reason, const std::string &detail);

    void setToast(const std::string &msg, double durationSec = 3.0);
    bool getActiveToast(std::string &outMsg);
    BugCatcherStatus getStatus();
}
