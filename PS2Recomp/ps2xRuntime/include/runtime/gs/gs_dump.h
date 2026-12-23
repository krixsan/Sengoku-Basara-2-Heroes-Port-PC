#pragma once

#include "runtime/gs/gs_types.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

class GS;
struct GSRegisters;

namespace ps2x::gs_dump
{
    inline constexpr uint32_t kStateVersion = 9u;
    inline constexpr uint32_t kVramBytes = 4u * 1024u * 1024u;
    inline constexpr uint32_t kPrivRegsBytes = 0x2000u;
    inline constexpr uint32_t kFreezeStateBytes = 4194813u;

    enum class PacketType : uint8_t
    {
        Transfer = 0,
        VSync = 1,
        ReadFIFO2 = 2,
        Registers = 3,
    };

    enum class TransferPath : uint8_t
    {
        Path1Old = 0,
        Path2 = 1,
        Path3 = 2,
        Path1New = 3,
        Dummy = 4,
    };

#pragma pack(push, 4)
    struct DumpHeader
    {
        uint32_t stateVersion = kStateVersion;
        uint32_t stateSize = 0;
        uint32_t serialOffset = 0;
        uint32_t serialSize = 0;
        uint32_t crc = 0;
        uint32_t screenshotWidth = 0;
        uint32_t screenshotHeight = 0;
        uint32_t screenshotOffset = 0;
        uint32_t screenshotSize = 0;
    };
#pragma pack(pop)
    static_assert(sizeof(DumpHeader) == 36u, "GSDumpHeader layout must match PCSX2");

#pragma pack(push, 1)
    struct FreezeContext
    {
        uint64_t xyoffset = 0;
        uint64_t tex0 = 0;
        uint64_t tex1 = 0;
        uint64_t clamp = 0;
        uint64_t miptbp1 = 0;
        uint64_t miptbp2 = 0;
        uint64_t scissor = 0;
        uint64_t alpha = 0;
        uint64_t test = 0;
        uint64_t fba = 0;
        uint64_t frame = 0;
        uint64_t zbuf = 0;
    };
    static_assert(sizeof(FreezeContext) == 96u);

    struct FreezePath
    {
        uint64_t tagLo = 0;
        uint64_t tagHi = 0;
        uint32_t reg = 0;
    };
    static_assert(sizeof(FreezePath) == 20u);

    struct FreezeStatePrefix
    {
        uint32_t version = kStateVersion;
        uint64_t prim = 0;
        uint64_t prmodecont = 1;
        uint64_t texclut = 0;
        uint64_t scanmsk = 0;
        uint64_t texa = 0;
        uint64_t fogcol = 0;
        uint64_t dimx = 0;
        uint64_t dthe = 0;
        uint64_t colclamp = 0;
        uint64_t pabe = 0;
        uint64_t bitbltbuf = 0;
        uint64_t trxdir = 3;
        uint64_t trxpos = 0;
        uint64_t trxreg = 0;
        uint64_t trxregObsolete = 0;
        FreezeContext ctxt[2]{};

        uint8_t vR = 0x80;
        uint8_t vG = 0x80;
        uint8_t vB = 0x80;
        uint8_t vA = 0x80;
        float vQ = 1.0f;
        float vS = 0.0f;
        float vT = 0.0f;
        uint32_t vUv = 0;
        uint32_t vFog = 0;
        uint16_t vX = 0;
        uint16_t vY = 0;
        uint32_t vZ = 0;
        uint64_t vObsolete = 0;

        int32_t trX = 0;
        int32_t trY = 0;
        int32_t trW = 0;
        int32_t trH = 0;
        uint64_t trBlit = 0;
        uint64_t trPos = 0;
        uint64_t trReg = 0;
        int32_t trRect[4]{};
        int32_t trTotal = 0;
        int32_t trStart = 0;
        int32_t trEnd = 0;
        uint8_t trWrite = 0;
    };
    static_assert(sizeof(FreezeStatePrefix) == 425u);

    struct FreezeStateSuffix
    {
        FreezePath paths[4]{};
        float q = 1.0f;
    };
    static_assert(sizeof(FreezeStateSuffix) == 84u);

    struct FreezeStateBlob
    {
        FreezeStatePrefix prefix{};
        uint8_t vram[kVramBytes]{};
        FreezeStateSuffix suffix{};
    };
    static_assert(sizeof(FreezeStateBlob) == kFreezeStateBytes, "FreezeStateBlob size must match PCSX2 STATE_VERSION=9");
#pragma pack(pop)

    struct DumpPacket
    {
        PacketType id = PacketType::Transfer;
        TransferPath path = TransferPath::Dummy;
        uint32_t dataOffset = 0;
        uint32_t length = 0;
        uint32_t readFifoSize = 0;
        uint8_t vsyncField = 0;
    };

    struct DumpData
    {
        std::string serial;
        uint32_t crc = 0;
        uint32_t stateVersion = 0;
        std::vector<uint8_t> stateData;
        std::array<uint8_t, kPrivRegsBytes> initialRegs{};
        std::vector<uint8_t> packetStorage;
        std::vector<DumpPacket> packets;
        std::vector<uint32_t> frameEndPacketIndices; // packet index (inclusive) ending each VSync frame
    };

    struct CaptureStatus
    {
        bool active = false;
        bool pending = false;
        int framesRemaining = 0;
        int totalFrames = 0;
        uint64_t captureAfterTick = 0;
        uint64_t packetsWritten = 0;
        uint64_t bytesWritten = 0;
        std::string path;
        std::string lastSavedPath;
        std::string lastError;
    };

    struct ReplayConfig
    {
        bool enabled = false;
        std::string filePath;
        bool loop = true;
        bool startPaused = false;
        uint32_t exitAfterFrames = 0;
    };

    struct ReplaySnapshot
    {
        bool active = false;
        bool paused = false;
        bool loop = true;
        uint32_t currentFrame = 0;
        uint32_t totalFrames = 0;
        uint32_t currentPacket = 0;
        uint32_t totalPackets = 0;
        uint64_t totalRenderedFrames = 0;
        uint32_t crc = 0;
        std::string serial;
        std::string filePath;
    };

    inline std::atomic<bool> g_captureArmedOrActive{false};
    inline std::atomic<bool> g_replayActive{false};

    // Capture control (implemented in gs_frontend.cpp)
    void initEnvCaptureFromConfig(const std::string &serial, uint32_t crc);
    void requestCapture(const std::filesystem::path &path, int frames = 3, uint64_t afterVsyncTick = 0);
    void stopCapture();
    CaptureStatus getCaptureStatus();

    // Freeze / Defrost / PrivReg serialization (implemented in gs_frontend.cpp)
    void packPrivRegs(const GSRegisters &src, uint8_t dst[kPrivRegsBytes]);
    void unpackPrivRegs(const uint8_t *src, size_t srcBytes, GSRegisters &dst);
    bool loadDumpFile(const std::filesystem::path &path, DumpData &outDump, std::string &outError);
    bool restoreInitialStateToGs(GS &gs, GSRegisters &regs, const DumpData &dump, std::string &outError);
    bool applyReplayPacket(GS &gs, GSRegisters &regs, const DumpData &dump, const DumpPacket &packet, uint32_t *outVSyncField = nullptr);

    // Replay configuration & live UI controls (implemented in gs_frontend.cpp)
    void configureReplay(const ReplayConfig &config);
    ReplayConfig getReplayConfig();
    void setReplayActive(bool active);
    void setReplayPaused(bool paused);
    void setReplayLoop(bool loop);
    void requestReplayStep(uint32_t frames = 1u);
    void requestReplayRestart();
    void requestReplayRerender();
    void updateReplayStats(const ReplaySnapshot &snapshot);
    ReplaySnapshot getReplaySnapshot();
    bool consumeReplayStepRequest();
    bool consumeReplayRestartRequest();
    bool consumeReplayRerenderRequest();
}
