#pragma once

#include <cstdint>
#include <vector>

namespace ps2x::pcsx2_gs
{
    bool isRequested();
    bool isActive();
    int activeMode();
    bool initialize();
    void shutdown();

    void onReset();
    void onGifTransfer(int path, const uint8_t *data, uint32_t bytes);
    bool onLoadState(const uint8_t *data, uint32_t bytes);
    uint32_t onReadFifo(uint8_t *dst, uint32_t maxBytes);
    void onVsyncAndSnapshot(const uint64_t privRegs[19],
                              int field,
                              int aspectMode,
                              std::vector<uint8_t> &outRgba,
                              uint32_t &outWidth,
                              uint32_t &outHeight);
} // namespace ps2x::pcsx2_gs

#ifdef BASARA_PCSX2_GS_IMPL

#include "runtime/basara_settings.h"
#include "runtime/gs/gs_backend.h"
#include "runtime/gs/gs_dump.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace ps2x::pcsx2_gs
{
    namespace
    {
        constexpr int kRendererVulkan = 0;
        constexpr int kRendererSoftware = 1;
        constexpr int kWindowNone = 0;
        constexpr int kAspect43 = 0;
        constexpr int kAspect169 = 1;
        constexpr int kTexturesLoad = 1 << 0;
        constexpr int kTexturesDump = 1 << 1;

        struct DonGsConfigAbi
        {
            int renderer;
            int upscale;
            int vsync;
            void *native_display;
            void *native_window;
            int window_type;
            int width;
            int height;
        };

        struct DonGsExtraOptionsAbi
        {
            uint32_t struct_size;
            int half_pixel_offset;
            int max_anisotropy;
            int fxaa;
            int shade_boost;
            int brightness;
            int contrast;
            int saturation;
            int gamma;
            int cas_mode;
            int cas_sharpness;
            int deinterlace;
            int blending_accuracy;
            int texture_preloading;
            int dithering;
            int round_sprite;
            int align_sprite;
            int merge_pp_sprite;
            int trilinear_filter;
        };

        inline DonGsExtraOptionsAbi buildBridgeExtraOptions()
        {
            DonGsExtraOptionsAbi ex{};
            ex.struct_size = static_cast<uint32_t>(sizeof(DonGsExtraOptionsAbi));
            ex.half_pixel_offset = basara::settings::halfPixelBloom() ? 2 : 0;
            ex.max_anisotropy = basara::settings::anisotropy();
            ex.fxaa = basara::settings::fxaa() ? 1 : 0;
            ex.shade_boost = basara::settings::shadeBoost() ? 1 : 0;
            ex.brightness = basara::settings::brightness();
            ex.contrast = basara::settings::contrast();
            ex.saturation = basara::settings::saturation();
            ex.gamma = basara::settings::gamma();
            const int casPct = static_cast<int>(std::lround(basara::settings::casSharpen() * 100.0f));
            ex.cas_mode = (casPct > 0) ? 1 : 0;
            ex.cas_sharpness = casPct;
            ex.deinterlace = 0;
            ex.blending_accuracy = basara::settings::pcsx2Blending();
            ex.texture_preloading = basara::settings::pcsx2TexPreload();
            ex.dithering = basara::settings::pcsx2Dithering();
            ex.round_sprite = basara::settings::pcsx2RoundSprite();
            ex.align_sprite = basara::settings::pcsx2AlignSprite() ? 1 : 0;
            ex.merge_pp_sprite = basara::settings::pcsx2MergePpSprite() ? 1 : 0;
            ex.trilinear_filter = basara::settings::pcsx2TrilinearFilter();
            return ex;
        }

        struct DonGsApi
        {
#ifdef _WIN32
            HMODULE module = nullptr;
#endif
            int (*version)(void) = nullptr;
            int (*open)(const DonGsConfigAbi *, char *, int) = nullptr;
            void (*close)(void) = nullptr;
            void (*reset)(void) = nullptr;
            void (*gif_transfer)(int, const uint8_t *, uint32_t) = nullptr;
            void (*vsync)(const uint64_t[19], int) = nullptr;
            void (*read_signals)(uint64_t *, uint64_t *) = nullptr;
            uint32_t (*read_fifo)(uint8_t *, uint32_t) = nullptr;
            int (*load_state)(const uint8_t *, uint32_t) = nullptr;
            int (*save_state)(uint8_t *, int) = nullptr;
            int (*snapshot_rgba)(uint8_t *, int *, int *, int) = nullptr;
            int (*device_info)(char *, int) = nullptr;
            int (*set_textures)(const char *, int) = nullptr;
            int (*set_aspect)(int) = nullptr;
            int (*set_options)(const DonGsExtraOptionsAbi *) = nullptr;
            int (*snapshot_rgba_pipelined)(uint8_t *, int *, int *, int, int) = nullptr;

            void clear()
            {
#ifdef _WIN32
                if (module)
                {
                    FreeLibrary(module);
                    module = nullptr;
                }
#endif
                version = nullptr;
                open = nullptr;
                close = nullptr;
                reset = nullptr;
                gif_transfer = nullptr;
                vsync = nullptr;
                read_signals = nullptr;
                read_fifo = nullptr;
                load_state = nullptr;
                save_state = nullptr;
                snapshot_rgba = nullptr;
                device_info = nullptr;
                set_textures = nullptr;
                set_aspect = nullptr;
                set_options = nullptr;
                snapshot_rgba_pipelined = nullptr;
            }
        };

        enum class CmdKind : uint8_t
        {
            Init = 0,
            Reset,
            GifTransfer,
            LoadState,
            ReadFifo,
            VsyncAndSnapshot,
            Shutdown
        };

        struct PendingCmd
        {
            CmdKind kind = CmdKind::GifTransfer;
            int arg0 = 0;
            int arg1 = 0;
            size_t payloadOffset = 0u;
            uint32_t payloadSize = 0u;
            uint64_t syncSeq = 0u;
            uint8_t *dstPtr = nullptr;
            uint32_t dstCap = 0u;
            uint32_t *outBytesPtr = nullptr;
            bool *outBoolPtr = nullptr;
            std::vector<uint8_t> *outRgbaPtr = nullptr;
            uint32_t *outWPtr = nullptr;
            uint32_t *outHPtr = nullptr;
        };

        class DonGsManager
        {
        public:
            ~DonGsManager()
            {
                shutdown();
            }

            bool isActive() const
            {
                return m_active.load(std::memory_order_acquire);
            }

            int activeMode() const
            {
                return m_activeMode.load(std::memory_order_acquire);
            }

            bool initialize()
            {
                std::lock_guard<std::mutex> initLock(m_lifecycleMutex);
                if (m_active.load(std::memory_order_acquire))
                    return true;

                const int reqMode = basara::settings::pcsx2GsMode();
                if (reqMode == 0)
                    return false;

                if (m_worker.joinable())
                    stopWorkerLocked();

                {
                    std::lock_guard<std::mutex> qLock(m_queueMutex);
                    m_cmds.clear();
                    m_payload.clear();
                    m_stopping = false;
                    m_nextSeq = 1u;
                    m_doneSeq = 0u;
                }

                bool initOk = false;
                m_worker = std::thread(&DonGsManager::workerMain, this);

                uint64_t seq = 0u;
                {
                    std::lock_guard<std::mutex> qLock(m_queueMutex);
                    seq = m_nextSeq++;
                    PendingCmd cmd{};
                    cmd.kind = CmdKind::Init;
                    cmd.arg0 = reqMode;
                    cmd.syncSeq = seq;
                    cmd.outBoolPtr = &initOk;
                    m_cmds.push_back(cmd);
                }
                m_cv.notify_one();
                waitSeq(seq);

                if (!initOk)
                {
                    stopWorkerLocked();
                    return false;
                }

                m_activeMode.store(reqMode, std::memory_order_release);
                m_active.store(true, std::memory_order_release);
                return true;
            }

            void shutdown()
            {
                std::lock_guard<std::mutex> initLock(m_lifecycleMutex);
                m_active.store(false, std::memory_order_release);
                m_activeMode.store(0, std::memory_order_release);
                if (m_worker.joinable())
                    stopWorkerLocked();
            }

            void onReset()
            {
                if (!isActive())
                    return;
                uint64_t seq = 0u;
                {
                    std::lock_guard<std::mutex> qLock(m_queueMutex);
                    if (m_stopping)
                        return;
                    seq = m_nextSeq++;
                    PendingCmd cmd{};
                    cmd.kind = CmdKind::Reset;
                    cmd.syncSeq = seq;
                    m_cmds.push_back(cmd);
                }
                m_cv.notify_one();
                waitSeq(seq);
            }

            void onGifTransfer(int path, const uint8_t *data, uint32_t bytes)
            {
                if (!isActive() || !data || bytes < 16u)
                    return;
                const uint32_t alignedBytes = bytes & ~15u;
                if (alignedBytes == 0u)
                    return;
                const int clampedPath = std::clamp(path, 1, 3);

                {
                    std::lock_guard<std::mutex> qLock(m_queueMutex);
                    if (m_stopping)
                        return;
                    const size_t offset = m_payload.size();
                    m_payload.resize(offset + alignedBytes);
                    std::memcpy(m_payload.data() + offset, data, alignedBytes);

                    // Coalesce contiguous GIF writes into a single batch when no barrier command sits between them.
                    if (!m_cmds.empty() && m_cmds.back().kind == CmdKind::GifTransfer)
                    {
                        m_cmds.back().payloadSize += alignedBytes;
                    }
                    else
                    {
                        PendingCmd cmd{};
                        cmd.kind = CmdKind::GifTransfer;
                        cmd.arg0 = clampedPath;
                        cmd.payloadOffset = offset;
                        cmd.payloadSize = alignedBytes;
                        m_cmds.push_back(cmd);
                    }
                }
                m_cv.notify_one();
            }

            bool onLoadState(const uint8_t *data, uint32_t bytes)
            {
                if (!isActive() || !data || bytes < 4u)
                    return false;
                bool ok = false;
                uint64_t seq = 0u;
                {
                    std::lock_guard<std::mutex> qLock(m_queueMutex);
                    if (m_stopping)
                        return false;
                    seq = m_nextSeq++;
                    const size_t offset = m_payload.size();
                    m_payload.resize(offset + bytes);
                    std::memcpy(m_payload.data() + offset, data, bytes);

                    PendingCmd cmd{};
                    cmd.kind = CmdKind::LoadState;
                    cmd.payloadOffset = offset;
                    cmd.payloadSize = bytes;
                    cmd.syncSeq = seq;
                    cmd.outBoolPtr = &ok;
                    m_cmds.push_back(cmd);
                }
                m_cv.notify_one();
                waitSeq(seq);
                return ok;
            }

            uint32_t onReadFifo(uint8_t *dst, uint32_t maxBytes)
            {
                if (!isActive() || !dst || maxBytes < 16u)
                    return 0u;
                const uint32_t alignedBytes = maxBytes & ~15u;
                if (alignedBytes == 0u)
                    return 0u;
                uint32_t bytesRead = 0u;
                uint64_t seq = 0u;
                {
                    std::lock_guard<std::mutex> qLock(m_queueMutex);
                    if (m_stopping)
                        return 0u;
                    seq = m_nextSeq++;
                    PendingCmd cmd{};
                    cmd.kind = CmdKind::ReadFifo;
                    cmd.syncSeq = seq;
                    cmd.dstPtr = dst;
                    cmd.dstCap = alignedBytes;
                    cmd.outBytesPtr = &bytesRead;
                    m_cmds.push_back(cmd);
                }
                m_cv.notify_one();
                waitSeq(seq);
                return bytesRead;
            }

            void onVsyncAndSnapshot(const uint64_t privRegs[19],
                                      int field,
                                      int aspectMode,
                                      std::vector<uint8_t> &outRgba,
                                      uint32_t &outWidth,
                                      uint32_t &outHeight)
            {
                outRgba.clear();
                outWidth = 0u;
                outHeight = 0u;
                if (!isActive() || !privRegs)
                    return;

                uint64_t seq = 0u;
                constexpr uint32_t kPrivBytes = 19u * sizeof(uint64_t);
                {
                    std::lock_guard<std::mutex> qLock(m_queueMutex);
                    if (m_stopping)
                        return;
                    seq = m_nextSeq++;
                    const size_t offset = m_payload.size();
                    m_payload.resize(offset + kPrivBytes);
                    std::memcpy(m_payload.data() + offset, privRegs, kPrivBytes);

                    PendingCmd cmd{};
                    cmd.kind = CmdKind::VsyncAndSnapshot;
                    cmd.arg0 = field & 1;
                    cmd.arg1 = aspectMode;
                    cmd.payloadOffset = offset;
                    cmd.payloadSize = kPrivBytes;
                    cmd.syncSeq = seq;
                    cmd.outRgbaPtr = &outRgba;
                    cmd.outWPtr = &outWidth;
                    cmd.outHPtr = &outHeight;
                    m_cmds.push_back(cmd);
                }
                m_cv.notify_one();
                waitSeq(seq);
            }

        private:
            static std::filesystem::path executableDirectory()
            {
#ifdef _WIN32
                wchar_t exePath[MAX_PATH]{};
                const DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
                if (len > 0 && len < MAX_PATH)
                    return std::filesystem::path(exePath).parent_path();
#endif
                return std::filesystem::current_path();
            }

            bool openBridgeSession(DonGsApi &api,
                                   int mode,
                                   int &openedAspect,
                                   std::vector<uint8_t> &snapScratch,
                                   const std::filesystem::path &exeDir,
                                   const std::filesystem::path *dllPathForLog)
            {
#ifndef _WIN32
                (void)api;
                (void)mode;
                (void)openedAspect;
                (void)snapScratch;
                (void)exeDir;
                (void)dllPathForLog;
                return false;
#else
                openedAspect = (basara::settings::aspectMode() == 1) ? kAspect169 : kAspect43;
                api.set_aspect(openedAspect);
                if (api.set_options)
                {
                    const DonGsExtraOptionsAbi extra = buildBridgeExtraOptions();
                    api.set_options(&extra);
                }

                int texFlags = 0;
                if (basara::settings::loadReplacementTextures())
                    texFlags |= kTexturesLoad;
                if (basara::settings::dumpTextures())
                    texFlags |= kTexturesDump;
                if (texFlags != 0)
                {
                    const std::string texDir = basara::recomp_launcher::hasDataDir()
                                                   ? basara::recomp_launcher::dataPath("textures").string()
                                                   : (exeDir / "textures").string();
                    api.set_textures(texDir.c_str(), texFlags);
                }
                else
                {
                    api.set_textures(nullptr, 0);
                }

                DonGsConfigAbi cfg{};
                cfg.renderer = (mode == 2) ? kRendererSoftware : kRendererVulkan;
                cfg.upscale = (cfg.renderer == kRendererSoftware)
                                  ? 1
                                  : std::clamp(static_cast<int>(std::lround(basara::settings::upscale())), 1, 8);
                cfg.vsync = 0;
                cfg.native_display = nullptr;
                cfg.native_window = nullptr;
                cfg.window_type = kWindowNone;
                cfg.width = 0;
                cfg.height = 0;

                char errBuf[512]{};
                const int rc = api.open(&cfg, errBuf, sizeof(errBuf));
                if (rc != 0)
                {
                    std::cerr << "[pcsx2-gs] don_gs_open failed (rc=" << rc << "): " << errBuf << std::endl;
                    return false;
                }

                if (snapScratch.size() < 16u * 1024u * 1024u)
                    snapScratch.resize(16u * 1024u * 1024u);

                if (dllPathForLog)
                {
                    char devBuf[1024]{};
                    std::string devLine = (cfg.renderer == kRendererSoftware) ? "software" : "vulkan";
                    if (api.device_info(devBuf, sizeof(devBuf)) == 0 && devBuf[0] != '\0')
                    {
                        std::string all(devBuf);
                        for (char &ch : all)
                        {
                            if (ch == '\n' || ch == '\r')
                                ch = ' ';
                        }
                        devLine = all;
                    }
                    std::cout << "[pcsx2-gs] Active backend: don_gs.dll v" << api.version()
                              << " renderer=" << (cfg.renderer == kRendererSoftware ? "PCSX2-SW" : "PCSX2-Vulkan")
                              << " upscale=" << cfg.upscale << "x"
                              << " path=" << dllPathForLog->string()
                              << " device={" << devLine << "}" << std::endl;
                }
                return true;
#endif
            }

            bool loadBridgeAndOpen(DonGsApi &api, int mode, int &openedAspect, std::vector<uint8_t> &snapScratch)
            {
#ifndef _WIN32
                (void)api;
                (void)mode;
                (void)openedAspect;
                (void)snapScratch;
                std::cerr << "[pcsx2-gs] don_gs.dll bridge is currently only supported on Windows" << std::endl;
                return false;
#else
                const std::filesystem::path exeDir = executableDirectory();
                std::filesystem::path dllPath = exeDir / "pcsx2_gs" / "don_gs.dll";
                if (!std::filesystem::exists(dllPath))
                {
                    dllPath = exeDir / "don_gs.dll";
                }
                if (!std::filesystem::exists(dllPath))
                {
                    std::cerr << "[pcsx2-gs] don_gs.dll not found under " << (exeDir / "pcsx2_gs").string() << std::endl;
                    return false;
                }

                api.module = LoadLibraryExW(dllPath.c_str(), nullptr,
                                            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
                if (!api.module)
                {
                    const DWORD err = GetLastError();
                    std::cerr << "[pcsx2-gs] LoadLibraryExW failed for " << dllPath.string()
                              << " (winerr=" << err << ")" << std::endl;
                    return false;
                }

                auto loadSym = [&](const char *name, auto &fn) -> bool
                {
                    using FnType = std::remove_reference_t<decltype(fn)>;
                    fn = reinterpret_cast<FnType>(GetProcAddress(api.module, name));
                    if (!fn)
                    {
                        std::cerr << "[pcsx2-gs] Missing export in don_gs.dll: " << name << std::endl;
                        return false;
                    }
                    return true;
                };

                if (!loadSym("don_gs_version", api.version) ||
                    !loadSym("don_gs_open", api.open) ||
                    !loadSym("don_gs_close", api.close) ||
                    !loadSym("don_gs_reset", api.reset) ||
                    !loadSym("don_gs_gif_transfer", api.gif_transfer) ||
                    !loadSym("don_gs_vsync", api.vsync) ||
                    !loadSym("don_gs_read_signals", api.read_signals) ||
                    !loadSym("don_gs_read_fifo", api.read_fifo) ||
                    !loadSym("don_gs_load_state", api.load_state) ||
                    !loadSym("don_gs_save_state", api.save_state) ||
                    !loadSym("don_gs_snapshot_rgba", api.snapshot_rgba) ||
                    !loadSym("don_gs_device_info", api.device_info) ||
                    !loadSym("don_gs_set_textures", api.set_textures) ||
                    !loadSym("don_gs_set_aspect", api.set_aspect))
                {
                    api.clear();
                    return false;
                }
                api.set_options = reinterpret_cast<int (*)(const DonGsExtraOptionsAbi *)>(
                    GetProcAddress(api.module, "don_gs_set_options"));
                api.snapshot_rgba_pipelined = reinterpret_cast<int (*)(uint8_t *, int *, int *, int, int)>(
                    GetProcAddress(api.module, "don_gs_snapshot_rgba_pipelined"));

                if (!openBridgeSession(api, mode, openedAspect, snapScratch, exeDir, &dllPath))
                {
                    api.clear();
                    return false;
                }
                return true;
#endif
            }

            void workerMain()
            {
                DonGsApi api{};
                bool gsOpen = false;
                int lastAspect = -1;
                DonGsExtraOptionsAbi lastExtraOpts{};
                bool hasLastExtraOpts = false;
                std::vector<uint8_t> snapScratch;

                std::vector<PendingCmd> localCmds;
                std::vector<uint8_t> localPayload;

                while (true)
                {
                    localCmds.clear();
                    localPayload.clear();

                    {
                        std::unique_lock<std::mutex> lock(m_queueMutex);
                        m_cv.wait(lock, [&]() { return m_stopping || !m_cmds.empty(); });
                        if (m_stopping && m_cmds.empty())
                            break;
                        localCmds.swap(m_cmds);
                        localPayload.swap(m_payload);
                    }

                    bool sawShutdown = false;
                    for (const PendingCmd &cmd : localCmds)
                    {
                        switch (cmd.kind)
                        {
                        case CmdKind::Init:
                        {
                            if (!gsOpen)
                            {
                                gsOpen = loadBridgeAndOpen(api, cmd.arg0, lastAspect, snapScratch);
                            }
                            if (cmd.outBoolPtr)
                                *cmd.outBoolPtr = gsOpen;
                            break;
                        }
                        case CmdKind::Reset:
                        {
                            if (gsOpen && api.reset)
                            {
                                api.reset();
                            }
                            break;
                        }
                        case CmdKind::GifTransfer:
                        {
                            if (gsOpen && api.gif_transfer && cmd.payloadSize >= 16u &&
                                cmd.payloadOffset + cmd.payloadSize <= localPayload.size())
                            {
                                api.gif_transfer(cmd.arg0,
                                                 localPayload.data() + cmd.payloadOffset,
                                                 cmd.payloadSize);
                            }
                            break;
                        }
                        case CmdKind::LoadState:
                        {
                            bool ok = false;
                            if (gsOpen && api.load_state && cmd.payloadSize >= 4u &&
                                cmd.payloadOffset + cmd.payloadSize <= localPayload.size())
                            {
                                ok = (api.load_state(localPayload.data() + cmd.payloadOffset, cmd.payloadSize) == 0);
                            }
                            if (cmd.outBoolPtr)
                                *cmd.outBoolPtr = ok;
                            break;
                        }
                        case CmdKind::ReadFifo:
                        {
                            uint32_t readBytes = 0u;
                            if (gsOpen && api.read_fifo && cmd.dstPtr && cmd.dstCap >= 16u)
                                readBytes = api.read_fifo(cmd.dstPtr, cmd.dstCap);
                            if (cmd.outBytesPtr)
                                *cmd.outBytesPtr = readBytes;
                            break;
                        }
                        case CmdKind::VsyncAndSnapshot:
                        {
                            if (gsOpen && api.vsync && api.snapshot_rgba &&
                                cmd.payloadSize == 19u * sizeof(uint64_t) &&
                                cmd.payloadOffset + cmd.payloadSize <= localPayload.size())
                            {
                                const int wantAspect = (cmd.arg1 == 1 || cmd.arg1 == 3) ? kAspect169 : kAspect43;
                                if (wantAspect != lastAspect && api.set_aspect)
                                {
                                    api.set_aspect(wantAspect);
                                    lastAspect = wantAspect;
                                }
                                if (api.set_options)
                                {
                                    const DonGsExtraOptionsAbi curOpts = buildBridgeExtraOptions();
                                    if (!hasLastExtraOpts || std::memcmp(&curOpts, &lastExtraOpts, sizeof(curOpts)) != 0)
                                    {
                                        api.set_options(&curOpts);
                                        lastExtraOpts = curOpts;
                                        hasLastExtraOpts = true;
                                    }
                                }

                                uint64_t regs[19]{};
                                std::memcpy(regs, localPayload.data() + cmd.payloadOffset, sizeof(regs));
                                // PCSX2 infers VideoMode & scanout geometry from SMODE1 + DISPLAY1/2.
                                // PS2Recomp HLE stubs leave SMODE1=0 (which PCSX2 treats as VESA, halving
                                // width 512->256 and applying DY=32-68=-36 crop) and pack DISPLAY as raw pixels.
                                if (regs[1] == 0ull)
                                {
                                    regs[1] = 0x0000000000004000ull; // SMODE1.CMOD = 2 (NTSC)
                                }
                                const bool interlaced = (regs[2] & 1ull) != 0ull;
                                const bool ffmd = ((regs[2] >> 1) & 1ull) != 0ull;
                                for (int ci = 0; ci < 2; ++ci)
                                {
                                    if ((regs[0] & (1ull << ci)) == 0ull)
                                        continue;
                                    const size_t dispSlot = (ci == 0) ? 8u : 10u;
                                    const uint64_t disp = regs[dispSlot];
                                    const uint32_t dw = static_cast<uint32_t>((disp >> 32) & 0xFFFu) + 1u;
                                    const uint32_t dh = static_cast<uint32_t>((disp >> 44) & 0x7FFu) + 1u;
                                    const uint32_t magh = static_cast<uint32_t>((disp >> 23) & 0xFu);
                                    const uint32_t magv = static_cast<uint32_t>((disp >> 27) & 0x3u);
                                    if (magh == 0u && dw >= 256u && dw <= 640u)
                                    {
                                        const uint32_t newMagh = std::clamp<uint32_t>(2560u / dw, 1u, 16u) - 1u;
                                        const uint32_t newDw = dw * (newMagh + 1u) - 1u;
                                        const uint32_t newDh = (interlaced && ffmd && magv == 0u && dh <= 256u)
                                                                   ? (dh * 2u - 1u)
                                                                   : (dh * (magv + 1u) - 1u);
                                        const uint32_t newDx = 642u;
                                        const uint32_t newDy = interlaced ? 50u : 25u;
                                        regs[dispSlot] =
                                            static_cast<uint64_t>(newDx & 0xFFFu) |
                                            (static_cast<uint64_t>(newDy & 0x7FFu) << 12) |
                                            (static_cast<uint64_t>(newMagh & 0xFu) << 23) |
                                            (static_cast<uint64_t>(newDw & 0xFFFu) << 32) |
                                            (static_cast<uint64_t>(newDh & 0x7FFu) << 44);
                                    }
                                }
                                api.vsync(regs, cmd.arg0);

                                int w = 0;
                                int h = 0;
                                const int usePipelined = ps2x::gs_dump::g_replayActive.load(std::memory_order_acquire) ? 0 : 1;
                                auto readSnap = [&](int &outW, int &outH) -> int {
                                    if (api.snapshot_rgba_pipelined)
                                        return api.snapshot_rgba_pipelined(snapScratch.data(), &outW, &outH, static_cast<int>(snapScratch.size()), usePipelined);
                                    return api.snapshot_rgba(snapScratch.data(), &outW, &outH, static_cast<int>(snapScratch.size()));
                                };
                                int rc = readSnap(w, h);
                                if (rc == -3 && w > 0 && h > 0)
                                {
                                    const size_t needBytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
                                    if (needBytes <= 128u * 1024u * 1024u)
                                    {
                                        snapScratch.resize(needBytes);
                                        rc = readSnap(w, h);
                                    }
                                }
                                if (rc == 0 && w > 0 && h > 0 && cmd.outRgbaPtr && cmd.outWPtr && cmd.outHPtr)
                                {
                                    const size_t totalBytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
                                    cmd.outRgbaPtr->resize(totalBytes);
                                    std::memcpy(cmd.outRgbaPtr->data(), snapScratch.data(), totalBytes);
                                    *cmd.outWPtr = static_cast<uint32_t>(w);
                                    *cmd.outHPtr = static_cast<uint32_t>(h);
                                }
                            }
                            break;
                        }
                        case CmdKind::Shutdown:
                        {
                            sawShutdown = true;
                            break;
                        }
                        }

                        if (cmd.syncSeq != 0u)
                        {
                            std::lock_guard<std::mutex> lock(m_queueMutex);
                            m_doneSeq = std::max(m_doneSeq, cmd.syncSeq);
                            m_doneCv.notify_all();
                        }
                    }

                    if (sawShutdown)
                        break;
                }

                if (gsOpen && api.close)
                    api.close();
                api.clear();
            }

            void waitSeq(uint64_t seq)
            {
                std::unique_lock<std::mutex> lock(m_queueMutex);
                m_doneCv.wait(lock, [&]() { return m_doneSeq >= seq || !m_worker.joinable(); });
            }

            void stopWorkerLocked()
            {
                {
                    std::lock_guard<std::mutex> qLock(m_queueMutex);
                    m_stopping = true;
                    PendingCmd cmd{};
                    cmd.kind = CmdKind::Shutdown;
                    m_cmds.push_back(cmd);
                }
                m_cv.notify_one();
                if (m_worker.joinable())
                    m_worker.join();
                std::lock_guard<std::mutex> qLock(m_queueMutex);
                m_doneSeq = m_nextSeq;
                m_doneCv.notify_all();
            }

            std::mutex m_lifecycleMutex;
            std::thread m_worker;
            std::mutex m_queueMutex;
            std::condition_variable m_cv;
            std::condition_variable m_doneCv;
            std::vector<PendingCmd> m_cmds;
            std::vector<uint8_t> m_payload;
            bool m_stopping = false;
            uint64_t m_nextSeq = 1u;
            uint64_t m_doneSeq = 0u;
            std::atomic<bool> m_active{false};
            std::atomic<int> m_activeMode{0};
        };

        DonGsManager &manager()
        {
            static DonGsManager instance;
            return instance;
        }
    } // namespace

    class GSPcsx2ProxyBackend final : public GSRasterBackend
    {
    public:
        void Initialize(uint8_t *vram, uint32_t vramSize) override
        {
            (void)vram;
            (void)vramSize;
        }
        void Reset() override { manager().onReset(); }
        void Submit(const GSPrimitiveBatch &) override {}
        void LoadClut(const GSTex0Reg &, const GSTexClutReg &) override {}
        void BeginTransfer(const GSTransferCommand &) override {}
        void UploadImage(const uint8_t *, uint32_t) override {}
        void Flush() override {}
        void TextureFlush() override {}
        void Sync(GSSyncReason) override {}
        PresentationFrame Present(const GSPresentationRequest &) override { return {}; }
        bool ClearFramebuffer(const GSContext &, uint32_t) override { return true; }
        uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) override
        {
            return manager().onReadFifo(dst, maxBytes);
        }
        uint32_t ReadVram(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) const override { return 0u; }
        void WriteVram(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
        void SnapshotVram(std::vector<uint8_t> &) const override {}
        GSTransferSnapshot GetTransferSnapshot() const override { return {}; }
    };

    bool isRequested() { return basara::settings::pcsx2GsMode() != 0; }
    bool isActive() { return manager().isActive(); }
    int activeMode() { return manager().activeMode(); }
    bool initialize() { return manager().initialize(); }
    void shutdown() { manager().shutdown(); }
    void onReset() { manager().onReset(); }
    void onGifTransfer(int path, const uint8_t *data, uint32_t bytes) { manager().onGifTransfer(path, data, bytes); }
    bool onLoadState(const uint8_t *data, uint32_t bytes) { return manager().onLoadState(data, bytes); }
    uint32_t onReadFifo(uint8_t *dst, uint32_t maxBytes) { return manager().onReadFifo(dst, maxBytes); }
    void onVsyncAndSnapshot(const uint64_t privRegs[19],
                              int field,
                              int aspectMode,
                              std::vector<uint8_t> &outRgba,
                              uint32_t &outWidth,
                              uint32_t &outHeight)
    {
        manager().onVsyncAndSnapshot(privRegs, field, aspectMode, outRgba, outWidth, outHeight);
    }
} // namespace ps2x::pcsx2_gs

#endif // BASARA_PCSX2_GS_IMPL
